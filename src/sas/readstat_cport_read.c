/* Reader for SAS CPORT transport files (PROC CPORT).
 *
 * The format is undocumented. A file is a stream of 80-byte records,
 * optionally compressed (see cport_read_record):
 *
 *   LIB CONTROL ...               library record
 *   per member (datasets D<d>01, catalogs C<d>01):
 *     D<d>01<libref:8><member:32>VC<variables> RC<observations> RL<row length>
 *     header record 2 (label length at offset 17, encoding at offset 64)
 *     2 blank records, ceil(label length / 80) label records
 *     SPAN CONTROL <type> <length> <records> ... records, each followed by
 *     <records> payload records: -1 per variable, 0 per observation,
 *     others (indexes, sort information) are skipped
 *     End of Data
 *
 * Observations use the XPORT layout: IBM floating point numbers and blank
 * padded strings, at the offsets given by the variable descriptors. Only
 * the first dataset member is read; catalogs are skipped.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/types.h>
#include <math.h>

#include "../readstat.h"
#include "../readstat_iconv.h"
#include "../readstat_convert.h"
#include "../readstat_malloc.h"
#include "readstat_sas.h"
#include "readstat_xport.h"
#include "readstat_cport.h"
#include "ieee.h"

#define CPORT_COMPRESSED_SIGNATURE   "**COMPRESSED** **COMPRESSED** "
#define CPORT_LIBRARY_SIGNATURE      "LIB CONTROL "
#define CPORT_SPAN_SIGNATURE         "SPAN CONTROL "
#define CPORT_END_OF_DATA            "End of Data"

#define CPORT_ESCAPE                 0xBC
#define CPORT_BUFFER_SIZE            4096

#define CPORT_SPAN_VARIABLE          -1
#define CPORT_SPAN_OBSERVATION       0

/* Fixed part of a variable descriptor (SPAN -1) before the name */
#define CPORT_VARIABLE_HEADER_LEN    72

typedef struct cport_span_s {
    int            type;
    size_t         length;
    size_t         records;
} cport_span_t;

typedef struct cport_charset_entry_s {
    const char    *sas_name;
    const char    *iconv_name;
} cport_charset_entry_t;

/* SAS short encoding names as found in header record 2. Only names seen
 * in real files are listed; others need an explicit input encoding. */
static cport_charset_entry_t _cport_charset_table[] = {
    { .sas_name = "utf8",    .iconv_name = "UTF-8" },
    { .sas_name = "wlt1",    .iconv_name = "WINDOWS-1252" }
};

typedef struct cport_ctx_s {
    readstat_callbacks_t handle;
    size_t         file_size;
    void          *user_ctx;
    const char    *input_encoding;
    const char    *output_encoding;
    iconv_t        converter;

    readstat_io_t *io;

    int            compressed;
    unsigned char  buffer[CPORT_BUFFER_SIZE];
    size_t         buffer_len;
    size_t         buffer_pos;
    size_t         run_len;
    char           run_byte;

    char          *span_data;
    size_t         span_data_len;

    long           obs_count;
    int            var_count;
    int            var_parsed_count;
    size_t         row_length;
    long           row_limit;
    long           row_offset;
    long           parsed_row_count;
    char           file_label[256*4+1];
    char           table_name[32*4+1];
    char           encoding[9];
    char           error_buf[2048];

    readstat_variable_t **variables;
} cport_ctx_t;

int cport_has_signature(const char *record, size_t record_len) {
    return ((record_len >= sizeof(CPORT_COMPRESSED_SIGNATURE)-1 &&
                memcmp(record, CPORT_COMPRESSED_SIGNATURE, sizeof(CPORT_COMPRESSED_SIGNATURE)-1) == 0) ||
            (record_len >= sizeof(CPORT_LIBRARY_SIGNATURE)-1 &&
             memcmp(record, CPORT_LIBRARY_SIGNATURE, sizeof(CPORT_LIBRARY_SIGNATURE)-1) == 0));
}

static uint16_t cport_read2(const char *data) {
    const unsigned char *bytes = (const unsigned char *)data;
    return (bytes[0] << 8) | bytes[1];
}

static uint32_t cport_read4(const char *data) {
    const unsigned char *bytes = (const unsigned char *)data;
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | (bytes[2] << 8) | bytes[3];
}

static cport_ctx_t *cport_ctx_init(void) {
    cport_ctx_t *ctx = calloc(1, sizeof(cport_ctx_t));
    return ctx;
}

static void cport_ctx_free(cport_ctx_t *ctx) {
    if (ctx->variables) {
        int i;
        for (i=0; i<ctx->var_count; i++) {
            if (ctx->variables[i])
                free(ctx->variables[i]);
        }
        free(ctx->variables);
    }
    if (ctx->converter) {
        iconv_close(ctx->converter);
    }
    free(ctx->span_data);

    free(ctx);
}

static readstat_error_t cport_update_progress(cport_ctx_t *ctx) {
    readstat_io_t *io = ctx->io;
    return io->update(ctx->file_size, ctx->handle.progress, ctx->user_ctx, io->io_ctx);
}

static readstat_error_t cport_read_byte(cport_ctx_t *ctx, unsigned char *byte) {
    if (ctx->buffer_pos == ctx->buffer_len) {
        readstat_io_t *io = ctx->io;
        ssize_t bytes_read = io->read(ctx->buffer, sizeof(ctx->buffer), io->io_ctx);
        if (bytes_read <= 0)
            return READSTAT_ERROR_READ;

        ctx->buffer_len = bytes_read;
        ctx->buffer_pos = 0;
    }
    *byte = ctx->buffer[ctx->buffer_pos++];
    return READSTAT_OK;
}

/* Compressed files start with an 80-byte banner, then the records are
 * compressed as a byte stream:
 *   BC 00          a literal 0xBC byte
 *   BC n           n+2 NUL bytes (n = 01-7F)
 *   BC 80+n        n+2 blanks
 * Runs may continue into the next record. */
static readstat_error_t cport_read_record(cport_ctx_t *ctx, char *record) {
    readstat_error_t retval = READSTAT_OK;
    size_t len = 0;
    unsigned char byte = 0;

    while (len < CPORT_RECORD_LEN) {
        if (ctx->run_len) {
            size_t run_len = ctx->run_len;
            if (run_len > CPORT_RECORD_LEN - len)
                run_len = CPORT_RECORD_LEN - len;

            memset(&record[len], ctx->run_byte, run_len);
            len += run_len;
            ctx->run_len -= run_len;
            continue;
        }

        if ((retval = cport_read_byte(ctx, &byte)) != READSTAT_OK)
            goto cleanup;

        if (!ctx->compressed || byte != CPORT_ESCAPE) {
            record[len++] = byte;
            continue;
        }

        if ((retval = cport_read_byte(ctx, &byte)) != READSTAT_OK)
            goto cleanup;

        if (byte == 0x00) {
            record[len++] = (char)CPORT_ESCAPE;
        } else {
            ctx->run_byte = (byte & 0x80) ? ' ' : '\0';
            ctx->run_len = (byte & 0x7F) + 2;
        }
    }

cleanup:
    return retval;
}

static int cport_record_starts_with(const char *record, const char *prefix) {
    return strncmp(record, prefix, strlen(prefix)) == 0;
}

static int cport_is_member_record(const char *record, char member_type) {
    return (record[0] == member_type && record[1] >= '0' && record[1] <= '9' &&
            record[2] == '0' && record[3] == '1');
}

static readstat_error_t cport_parse_span_record(const char *record, cport_span_t *span) {
    char line[CPORT_RECORD_LEN+1];
    long length = 0, records = 0, last_record_length = 0;
    int type = 0;

    memcpy(line, record, CPORT_RECORD_LEN);
    line[CPORT_RECORD_LEN] = '\0';

    if (sscanf(&line[sizeof(CPORT_SPAN_SIGNATURE)-1], "%d %ld %ld %ld",
                &type, &length, &records, &last_record_length) != 4)
        return READSTAT_ERROR_PARSE;

    if (length < 0 || length > INT32_MAX ||
            records != (length + CPORT_RECORD_LEN - 1) / CPORT_RECORD_LEN)
        return READSTAT_ERROR_PARSE;

    span->type = type;
    span->length = length;
    span->records = records;

    return READSTAT_OK;
}

static readstat_error_t cport_read_span_data(cport_ctx_t *ctx, cport_span_t *span) {
    readstat_error_t retval = READSTAT_OK;
    size_t data_len = span->records * CPORT_RECORD_LEN;
    size_t i;

    if (data_len > ctx->span_data_len) {
        if ((ctx->span_data = readstat_realloc(ctx->span_data, data_len)) == NULL) {
            ctx->span_data_len = 0;
            retval = READSTAT_ERROR_MALLOC;
            goto cleanup;
        }
        ctx->span_data_len = data_len;
    }

    for (i=0; i<span->records; i++) {
        if ((retval = cport_read_record(ctx, &ctx->span_data[i * CPORT_RECORD_LEN])) != READSTAT_OK)
            goto cleanup;
    }

cleanup:
    return retval;
}

static readstat_error_t cport_skip_span_data(cport_ctx_t *ctx, cport_span_t *span) {
    readstat_error_t retval = READSTAT_OK;
    char record[CPORT_RECORD_LEN];
    size_t i;

    for (i=0; i<span->records; i++) {
        if ((retval = cport_read_record(ctx, record)) != READSTAT_OK)
            break;
    }

    return retval;
}

static readstat_error_t cport_construct_format(char *dst, size_t dst_len,
        const char *src, size_t src_len, int width, int decimals) {
    readstat_error_t retval = READSTAT_OK;
    char name[32*4+1];

    if ((retval = readstat_convert(name, sizeof(name), src, src_len, NULL)) != READSTAT_OK)
        return retval;

    if (width && decimals) {
        snprintf(dst, dst_len, "%s%d.%d", name, width, decimals);
    } else if (width) {
        snprintf(dst, dst_len, "%s%d.", name, width);
    } else if (decimals) {
        snprintf(dst, dst_len, "%s.%d", name, decimals);
    } else {
        snprintf(dst, dst_len, "%s", name);
    }

    return retval;
}

/* Variable descriptor (SPAN -1), big-endian:
 *   20 u16 format width        22 u16 format decimals
 *   24 u16 informat width      26 u16 informat decimals
 *   40 u32 offset in row       44 u32 length
 *   52 u16 name length         54 u16 label length
 *   56 u8  type (1 numeric, 2 character)
 *   72     name, then label
 * then, at s = 72 + name length + label length:
 *   s     u32 variable number (1-based)
 *   s+32  u16 format name length, format name
 *   then  u16 informat name length, informat name
 * Unused bytes may hold stale data and are ignored. */
static readstat_error_t cport_read_variable(cport_ctx_t *ctx, const char *data, size_t data_len) {
    readstat_error_t retval = READSTAT_OK;
    readstat_variable_t *variable = NULL;

    if (data_len < CPORT_VARIABLE_HEADER_LEN) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    size_t name_len = cport_read2(&data[52]);
    size_t label_len = cport_read2(&data[54]);
    size_t end = CPORT_VARIABLE_HEADER_LEN + name_len + label_len;
    if (end + 36 > data_len) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    size_t format_len = cport_read2(&data[end+32]);
    if (end + 36 + format_len > data_len) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    size_t informat_len = cport_read2(&data[end+34+format_len]);
    if (end + 36 + format_len + informat_len > data_len) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    uint32_t var_number = cport_read4(&data[end]);
    if (var_number < 1 || var_number > (uint32_t)ctx->var_count || ctx->variables[var_number-1]) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    uint32_t offset = cport_read4(&data[40]);
    uint32_t storage_width = cport_read4(&data[44]);
    if (storage_width == 0 || offset > ctx->row_length || storage_width > ctx->row_length - offset) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    if (data[56] != SAS_COLUMN_TYPE_NUM && data[56] != SAS_COLUMN_TYPE_CHR) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    if ((variable = calloc(1, sizeof(readstat_variable_t))) == NULL) {
        retval = READSTAT_ERROR_MALLOC;
        goto cleanup;
    }

    variable->index = var_number - 1;
    variable->type = data[56] == SAS_COLUMN_TYPE_CHR ? READSTAT_TYPE_STRING : READSTAT_TYPE_DOUBLE;
    variable->offset = offset;
    variable->storage_width = storage_width;
    variable->display_width = cport_read2(&data[20]);
    variable->decimals = cport_read2(&data[22]);

    retval = readstat_convert(variable->name, sizeof(variable->name),
            &data[CPORT_VARIABLE_HEADER_LEN], name_len, ctx->converter);
    if (retval != READSTAT_OK)
        goto cleanup;

    retval = readstat_convert(variable->label, sizeof(variable->label),
            &data[CPORT_VARIABLE_HEADER_LEN+name_len], label_len, ctx->converter);
    if (retval != READSTAT_OK)
        goto cleanup;

    retval = cport_construct_format(variable->format, sizeof(variable->format),
            &data[end+34], format_len, cport_read2(&data[20]), cport_read2(&data[22]));
    if (retval != READSTAT_OK)
        goto cleanup;

    retval = cport_construct_format(variable->informat, sizeof(variable->informat),
            &data[end+36+format_len], informat_len, cport_read2(&data[24]), cport_read2(&data[26]));
    if (retval != READSTAT_OK)
        goto cleanup;

    ctx->variables[var_number-1] = variable;
    variable = NULL;
    ctx->var_parsed_count++;

cleanup:
    free(variable);
    return retval;
}

static readstat_error_t cport_handle_variables(cport_ctx_t *ctx) {
    readstat_error_t retval = READSTAT_OK;
    int index_after_skipping = 0;
    int i;

    if (ctx->var_parsed_count != ctx->var_count) {
        retval = READSTAT_ERROR_COLUMN_COUNT_MISMATCH;
        goto cleanup;
    }

    for (i=0; i<ctx->var_count; i++) {
        readstat_variable_t *variable = ctx->variables[i];
        variable->index_after_skipping = index_after_skipping;

        int cb_retval = READSTAT_HANDLER_OK;
        if (ctx->handle.variable) {
            cb_retval = ctx->handle.variable(i, variable, variable->format, ctx->user_ctx);
        }
        if (cb_retval == READSTAT_HANDLER_ABORT) {
            retval = READSTAT_ERROR_USER_ABORT;
            goto cleanup;
        }
        if (cb_retval == READSTAT_HANDLER_SKIP_VARIABLE) {
            variable->skip = 1;
        } else {
            index_after_skipping++;
        }
    }

cleanup:
    return retval;
}

static readstat_error_t cport_process_row(cport_ctx_t *ctx, const char *row) {
    readstat_error_t retval = READSTAT_OK;
    char *string = NULL;
    int i;

    if (ctx->row_offset) {
        ctx->row_offset--;
        goto cleanup;
    }

    for (i=0; i<ctx->var_count; i++) {
        readstat_variable_t *variable = ctx->variables[i];
        readstat_value_t value = { .type = variable->type };
        const char *field = &row[variable->offset];

        if (variable->skip)
            continue;

        if (variable->type == READSTAT_TYPE_STRING) {
            string = readstat_realloc(string, 4*variable->storage_width+1);
            if (string == NULL) {
                retval = READSTAT_ERROR_MALLOC;
                goto cleanup;
            }
            retval = readstat_convert(string, 4*variable->storage_width+1,
                    field, variable->storage_width, ctx->converter);
            if (retval != READSTAT_OK)
                goto cleanup;

            value.v.string_value = string;
        } else {
            double dval = NAN;
            if (variable->storage_width <= XPORT_MAX_DOUBLE_SIZE &&
                    variable->storage_width >= XPORT_MIN_DOUBLE_SIZE) {
                char full_value[8] = { 0 };
                if (memcmp(&full_value[1], &field[1], variable->storage_width - 1) == 0 &&
                        (field[0] == '.' || sas_validate_tag(field[0]) == READSTAT_OK)) {
                    if (field[0] == '.') {
                        value.is_system_missing = 1;
                    } else {
                        value.tag = field[0];
                        value.is_tagged_missing = 1;
                    }
                } else {
                    memcpy(full_value, field, variable->storage_width);
                    int rc = cnxptiee(full_value, CN_TYPE_XPORT, &dval, CN_TYPE_NATIVE);
                    if (rc != 0) {
                        retval = READSTAT_ERROR_CONVERT;
                        goto cleanup;
                    }
                }
            }

            value.v.double_value = dval;
        }

        if (ctx->handle.value(ctx->parsed_row_count, variable, value, ctx->user_ctx) != READSTAT_HANDLER_OK) {
            retval = READSTAT_ERROR_USER_ABORT;
            goto cleanup;
        }
    }
    ctx->parsed_row_count++;

cleanup:
    free(string);
    return retval;
}

static readstat_error_t cport_open_converter(cport_ctx_t *ctx) {
    readstat_error_t retval = READSTAT_OK;
    const char *input_encoding = ctx->input_encoding;
    size_t i;

    if (input_encoding == NULL) {
        if (ctx->encoding[0] == '\0') {
            input_encoding = SAS_DEFAULT_STRING_ENCODING;
        } else {
            for (i=0; i<sizeof(_cport_charset_table)/sizeof(_cport_charset_table[0]); i++) {
                if (strcmp(ctx->encoding, _cport_charset_table[i].sas_name) == 0) {
                    input_encoding = _cport_charset_table[i].iconv_name;
                    break;
                }
            }
        }
        if (input_encoding == NULL) {
            retval = READSTAT_ERROR_UNSUPPORTED_CHARSET;
            if (ctx->handle.error) {
                snprintf(ctx->error_buf, sizeof(ctx->error_buf),
                        "Unsupported character set: %s", ctx->encoding);
                ctx->handle.error(ctx->error_buf, ctx->user_ctx);
            }
            goto cleanup;
        }
        ctx->input_encoding = input_encoding;
    }

    if (ctx->output_encoding && strcmp(input_encoding, ctx->output_encoding) != 0) {
        iconv_t converter = iconv_open(ctx->output_encoding, input_encoding);
        if (converter == (iconv_t)-1) {
            retval = READSTAT_ERROR_UNSUPPORTED_CHARSET;
            goto cleanup;
        }
        ctx->converter = converter;
    }

cleanup:
    return retval;
}

/* Header records of a dataset member, up to the first SPAN record */
static readstat_error_t cport_read_member_header(cport_ctx_t *ctx, const char *member_record) {
    readstat_error_t retval = READSTAT_OK;
    char line[CPORT_RECORD_LEN+1];
    char *label = NULL;
    long var_count = 0, obs_count = 0, row_length = 0;
    size_t label_len = 0;
    size_t i;

    memcpy(line, member_record, CPORT_RECORD_LEN);
    line[CPORT_RECORD_LEN] = '\0';
    if (sscanf(&line[44], "VC%ld RC%ld RL%ld", &var_count, &obs_count, &row_length) != 3 ||
            var_count < 0 || var_count > INT32_MAX || obs_count < 0 || row_length < 0) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }
    ctx->var_count = var_count;
    ctx->obs_count = obs_count;
    ctx->row_length = row_length;

    if ((retval = cport_read_record(ctx, line)) != READSTAT_OK)
        goto cleanup;

    for (i=17; i<20 && line[i] >= '0' && line[i] <= '9'; i++) {
        label_len = 10 * label_len + (line[i] - '0');
    }
    retval = readstat_convert(ctx->encoding, sizeof(ctx->encoding), &line[64], 8, NULL);
    if (retval != READSTAT_OK)
        goto cleanup;

    if ((retval = cport_open_converter(ctx)) != READSTAT_OK)
        goto cleanup;

    retval = readstat_convert(ctx->table_name, sizeof(ctx->table_name),
            &member_record[12], 32, ctx->converter);
    if (retval != READSTAT_OK)
        goto cleanup;

    /* two blank records */
    for (i=0; i<2; i++) {
        if ((retval = cport_read_record(ctx, line)) != READSTAT_OK)
            goto cleanup;
    }

    if (label_len) {
        size_t records = (label_len + CPORT_RECORD_LEN - 1) / CPORT_RECORD_LEN;
        if ((label = readstat_malloc(records * CPORT_RECORD_LEN)) == NULL) {
            retval = READSTAT_ERROR_MALLOC;
            goto cleanup;
        }
        for (i=0; i<records; i++) {
            if ((retval = cport_read_record(ctx, &label[i * CPORT_RECORD_LEN])) != READSTAT_OK)
                goto cleanup;
        }
        retval = readstat_convert(ctx->file_label, sizeof(ctx->file_label),
                label, label_len, ctx->converter);
        if (retval != READSTAT_OK)
            goto cleanup;
    }

    if (ctx->var_count) {
        if ((ctx->variables = readstat_calloc(ctx->var_count, sizeof(readstat_variable_t *))) == NULL) {
            retval = READSTAT_ERROR_MALLOC;
            goto cleanup;
        }
    }

    if (ctx->obs_count > ctx->row_offset) {
        ctx->obs_count -= ctx->row_offset;
    } else {
        ctx->row_offset = ctx->obs_count;
        ctx->obs_count = 0;
    }
    if (ctx->row_limit > 0 && ctx->row_limit < ctx->obs_count)
        ctx->obs_count = ctx->row_limit;

    if (ctx->handle.metadata) {
        readstat_metadata_t metadata = {
            .row_count = ctx->obs_count,
            .var_count = ctx->var_count,
            .file_label = ctx->file_label,
            .table_name = ctx->table_name,
            .file_encoding = ctx->input_encoding,
            .compression = ctx->compressed ? READSTAT_COMPRESS_ROWS : READSTAT_COMPRESS_NONE
        };
        if (ctx->handle.metadata(&metadata, ctx->user_ctx) != READSTAT_HANDLER_OK) {
            retval = READSTAT_ERROR_USER_ABORT;
            goto cleanup;
        }
    }

cleanup:
    free(label);
    return retval;
}

static readstat_error_t cport_read_member(cport_ctx_t *ctx, const char *member_record) {
    readstat_error_t retval = READSTAT_OK;
    char record[CPORT_RECORD_LEN];
    int variables_handled = 0;

    if ((retval = cport_read_member_header(ctx, member_record)) != READSTAT_OK)
        goto cleanup;

    while (1) {
        cport_span_t span = { 0 };

        if ((retval = cport_read_record(ctx, record)) != READSTAT_OK)
            goto cleanup;

        if (cport_record_starts_with(record, CPORT_END_OF_DATA))
            break;

        if (!cport_record_starts_with(record, CPORT_SPAN_SIGNATURE)) {
            retval = READSTAT_ERROR_PARSE;
            goto cleanup;
        }

        if ((retval = cport_parse_span_record(record, &span)) != READSTAT_OK)
            goto cleanup;

        if (span.type == CPORT_SPAN_VARIABLE && !variables_handled) {
            if ((retval = cport_read_span_data(ctx, &span)) != READSTAT_OK)
                goto cleanup;

            if ((retval = cport_read_variable(ctx, ctx->span_data, span.length)) != READSTAT_OK)
                goto cleanup;
        } else if (span.type == CPORT_SPAN_OBSERVATION) {
            if (!variables_handled) {
                if ((retval = cport_handle_variables(ctx)) != READSTAT_OK)
                    goto cleanup;
                variables_handled = 1;
                if (!ctx->handle.value)
                    goto cleanup;
            }
            if (span.length != ctx->row_length) {
                retval = READSTAT_ERROR_ROW_WIDTH_MISMATCH;
                goto cleanup;
            }
            if ((retval = cport_read_span_data(ctx, &span)) != READSTAT_OK)
                goto cleanup;

            if ((retval = cport_process_row(ctx, ctx->span_data)) != READSTAT_OK)
                goto cleanup;

            if (ctx->row_limit > 0 && ctx->parsed_row_count == ctx->row_limit)
                goto cleanup;

            if ((retval = cport_update_progress(ctx)) != READSTAT_OK)
                goto cleanup;
        } else {
            if ((retval = cport_skip_span_data(ctx, &span)) != READSTAT_OK)
                goto cleanup;
        }
    }

    if (!variables_handled) {
        if ((retval = cport_handle_variables(ctx)) != READSTAT_OK)
            goto cleanup;
    }

    if (ctx->parsed_row_count != ctx->obs_count) {
        retval = READSTAT_ERROR_ROW_COUNT_MISMATCH;
        goto cleanup;
    }

cleanup:
    return retval;
}

readstat_error_t cport_parse(readstat_parser_t *parser, size_t file_size, void *user_ctx) {
    readstat_error_t retval = READSTAT_OK;
    char record[CPORT_RECORD_LEN];
    cport_ctx_t *ctx = NULL;

    if ((ctx = cport_ctx_init()) == NULL) {
        retval = READSTAT_ERROR_MALLOC;
        goto cleanup;
    }

    ctx->handle = parser->handlers;
    ctx->input_encoding = parser->input_encoding;
    ctx->output_encoding = parser->output_encoding;
    ctx->user_ctx = user_ctx;
    ctx->io = parser->io;
    ctx->file_size = file_size;
    ctx->row_limit = parser->row_limit;
    if (parser->row_offset > 0)
        ctx->row_offset = parser->row_offset;

    if ((retval = cport_read_record(ctx, record)) != READSTAT_OK)
        goto cleanup;

    if (memcmp(record, CPORT_COMPRESSED_SIGNATURE, sizeof(CPORT_COMPRESSED_SIGNATURE)-1) == 0) {
        ctx->compressed = 1;
        if ((retval = cport_read_record(ctx, record)) != READSTAT_OK)
            goto cleanup;
    }

    if (!cport_record_starts_with(record, CPORT_LIBRARY_SIGNATURE)) {
        retval = READSTAT_ERROR_PARSE;
        goto cleanup;
    }

    /* Skip catalog members up to the first dataset member */
    while (1) {
        if ((retval = cport_read_record(ctx, record)) != READSTAT_OK) {
            /* a file without a dataset member ends here */
            if (retval == READSTAT_ERROR_READ)
                retval = READSTAT_ERROR_PARSE;
            goto cleanup;
        }

        if (cport_is_member_record(record, 'D')) {
            retval = cport_read_member(ctx, record);
            goto cleanup;
        }

        if (cport_record_starts_with(record, CPORT_SPAN_SIGNATURE)) {
            cport_span_t span = { 0 };
            if ((retval = cport_parse_span_record(record, &span)) != READSTAT_OK)
                goto cleanup;
            if ((retval = cport_skip_span_data(ctx, &span)) != READSTAT_OK)
                goto cleanup;
        }
    }

cleanup:
    if (ctx)
        cport_ctx_free(ctx);

    return retval;
}
