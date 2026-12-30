
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <errno.h>
#if !defined(_MSC_VER)
#   include <sys/time.h>
#endif

#include "../readstat.h"
#include "../readstat_iconv.h"

#include "../stata/readstat_dta.h"

#include "test_buffer.h"
#include "test_buffer_io.h"
#include "test_types.h"
#include "test_error.h"
#include "test_readstat.h"
#include "test_read.h"
#include "test_sas.h"
#include "test_write.h"
#include "test_list.h"

static rt_test_args_t _test_args[] = {
    {
        .row_limit = 0,
        .row_offset = 0,
    },
    {
        .row_limit = 1,
        .row_offset = 1,
    },
    {
        /* For resources/datetime.sas7bdat, this offset lands between the
         * live row count and the physical row count, exercising the
         * deleted-row arithmetic */
        .row_limit = 0,
        .row_offset = 4,
    }
};

static int test_txt_schema_bounds(void) {
    char data[] = "hello\nworld\n";
    rt_buffer_t buffer = { .bytes = data, .size = sizeof(data)-1, .used = sizeof(data)-1 };
    rt_buffer_ctx_t buffer_ctx = { .buffer = &buffer };
    readstat_schema_entry_t entry = { .row = 1, .col = 0, .len = 5 };
    readstat_schema_t schema = { .rows_per_observation = 1, .entry_count = 1, .entries = &entry };
    readstat_error_t error = READSTAT_OK;

    readstat_parser_t *parser = readstat_parser_init();
    readstat_set_open_handler(parser, rt_open_handler);
    readstat_set_close_handler(parser, rt_close_handler);
    readstat_set_seek_handler(parser, rt_seek_handler);
    readstat_set_read_handler(parser, rt_read_handler);
    readstat_set_update_handler(parser, rt_update_handler);
    readstat_set_io_ctx(parser, &buffer_ctx);

    /* Row past the declared number of lines per observation */
    error = readstat_parse_txt(parser, NULL, &schema, NULL);
    if (error != READSTAT_ERROR_PARSE) {
        printf("Expected a parse error for an out-of-range row, got: %s\n",
                readstat_error_message(error));
        readstat_parser_free(parser);
        return 1;
    }

    /* Column whose end does not fit in 32 bits */
    entry.row = 0;
    entry.col = UINT32_MAX;
    buffer_ctx.pos = 0;
    error = readstat_parse_txt(parser, NULL, &schema, NULL);
    if (error != READSTAT_ERROR_PARSE) {
        printf("Expected a parse error for an out-of-range column, got: %s\n",
                readstat_error_message(error));
        readstat_parser_free(parser);
        return 1;
    }

    readstat_parser_free(parser);
    return 0;
}

typedef struct test_txt_values_s {
    int rows;
    char seen[256];
} test_txt_values_t;

static int test_txt_value(int obs_index, readstat_variable_t *variable,
        readstat_value_t value, void *ctx) {
    test_txt_values_t *values = (test_txt_values_t *)ctx;
    const char *string = readstat_string_value(value);
    size_t used = strlen(values->seen);
    snprintf(values->seen + used, sizeof(values->seen) - used, "[%s]", string ? string : "");
    values->rows = obs_index + 1;
    return READSTAT_HANDLER_OK;
}

/* The last line of a delimited file need not end with a newline */
static int test_txt_delimited_last_line(void) {
    static const struct {
        const char *data;
        int rows;
        const char *seen;
    } cases[] = {
        { "ab,cd\nef,gh\n",     2, "[ab][cd][ef][gh]" },
        { "ab,cd\nef,gh",       2, "[ab][cd][ef][gh]" },
        { "ab,cd\r\nef,gh\r\n", 2, "[ab][cd][ef][gh]" },
        { "ab,cd\r\nef,gh",     2, "[ab][cd][ef][gh]" },
        { "ab,cd\nef,\n",       2, "[ab][cd][ef][]" },
        { "ab,cd\nef,",         2, "[ab][cd][ef][]" },
        { "ab,cd\n",            1, "[ab][cd]" },
        { "ab,cd\nef\n",        2, "[ab][cd][ef]" }
    };
    size_t i;

    for (i=0; i<sizeof(cases)/sizeof(cases[0]); i++) {
        char data[64];
        size_t len = strlen(cases[i].data);
        memcpy(data, cases[i].data, len);
        rt_buffer_t buffer = { .bytes = data, .size = len, .used = len };
        rt_buffer_ctx_t buffer_ctx = { .buffer = &buffer };
        readstat_schema_entry_t entries[2] = {
            { .variable = { .type = READSTAT_TYPE_STRING } },
            { .variable = { .type = READSTAT_TYPE_STRING } }
        };
        readstat_schema_t schema = { .rows_per_observation = 1, .field_delimiter = ',',
            .entry_count = 2, .entries = entries };
        test_txt_values_t values = { 0 };

        readstat_parser_t *parser = readstat_parser_init();
        readstat_set_open_handler(parser, rt_open_handler);
        readstat_set_close_handler(parser, rt_close_handler);
        readstat_set_seek_handler(parser, rt_seek_handler);
        readstat_set_read_handler(parser, rt_read_handler);
        readstat_set_update_handler(parser, rt_update_handler);
        readstat_set_value_handler(parser, test_txt_value);
        readstat_set_io_ctx(parser, &buffer_ctx);

        readstat_error_t error = readstat_parse_txt(parser, NULL, &schema, &values);
        readstat_parser_free(parser);

        if (error != READSTAT_OK || values.rows != cases[i].rows ||
                strcmp(values.seen, cases[i].seen) != 0) {
            printf("Delimited text case %d: expected %d rows %s, got %d rows %s (%s)\n",
                    (int)i, cases[i].rows, cases[i].seen, values.rows, values.seen,
                    readstat_error_message(error));
            return 1;
        }
    }
    return 0;
}

static ssize_t test_write_data(const void *bytes, size_t len, void *ctx) {
    rt_buffer_t *buffer = (rt_buffer_t *)ctx;
    buffer_grow(buffer, len);
    if (buffer->bytes == NULL)
        return -1;
    memcpy(buffer->bytes + buffer->used, bytes, len);
    buffer->used += len;
    return len;
}

/* A row after the declared row count, e.g. from a reader whose row count was
 * truncated, must be refused rather than reach a module context that
 * readstat_end_writing has already freed */
static int test_write_row_after_end(void) {
    rt_buffer_t *buffer = buffer_init();
    readstat_writer_t *writer = readstat_writer_init();
    readstat_error_t error = READSTAT_OK;
    int failed = 0;

    readstat_set_data_writer(writer, &test_write_data);
    readstat_variable_t *variable = readstat_add_variable(writer, "VAR1", READSTAT_TYPE_STRING, 8);

    if ((error = readstat_begin_writing_por(writer, buffer, 1)) != READSTAT_OK ||
            (error = readstat_begin_row(writer)) != READSTAT_OK ||
            (error = readstat_insert_string_value(writer, variable, "abc")) != READSTAT_OK ||
            (error = readstat_end_row(writer)) != READSTAT_OK ||
            (error = readstat_end_writing(writer)) != READSTAT_OK) {
        printf("Error writing POR file: %s\n", readstat_error_message(error));
        failed = 1;
        goto cleanup;
    }

    readstat_begin_row(writer);
    readstat_insert_string_value(writer, variable, "def");
    error = readstat_end_row(writer);
    if (error != READSTAT_ERROR_ROW_COUNT_MISMATCH) {
        printf("Expected a row count error for a row after the end, got: %s\n",
                readstat_error_message(error));
        failed = 1;
    }

cleanup:
    readstat_writer_free(writer);
    buffer_free(buffer);
    return failed;
}

static void sav_append_int32(rt_buffer_t *buffer, int32_t value) {
    buffer_grow(buffer, sizeof(int32_t));
    memcpy(buffer->bytes + buffer->used, &value, sizeof(int32_t));
    buffer->used += sizeof(int32_t);
}

/* Parses a SAV file whose only extension record is a multiple response set
 * record holding the given text */
static readstat_error_t parse_sav_with_mr_record(const char *mr_text, size_t mr_len) {
    rt_buffer_t *buffer = buffer_init();
    rt_buffer_ctx_t buffer_ctx = { .buffer = buffer };
    char header[176] = "$FL2";
    int32_t layout_code = 2, ncases = 0;
    double bias = 100.0;
    readstat_error_t error = READSTAT_OK;

    memcpy(&header[64], &layout_code, sizeof(int32_t));
    memcpy(&header[80], &ncases, sizeof(int32_t));
    memcpy(&header[84], &bias, sizeof(double));
    buffer_grow(buffer, sizeof(header));
    memcpy(buffer->bytes, header, sizeof(header));
    buffer->used = sizeof(header);

    sav_append_int32(buffer, 7); /* extension record */
    sav_append_int32(buffer, 7); /* multiple response sets */
    sav_append_int32(buffer, 1);
    sav_append_int32(buffer, mr_len);
    buffer_grow(buffer, mr_len);
    memcpy(buffer->bytes + buffer->used, mr_text, mr_len);
    buffer->used += mr_len;
    sav_append_int32(buffer, 999); /* dictionary termination */
    sav_append_int32(buffer, 0);

    readstat_parser_t *parser = readstat_parser_init();
    readstat_set_open_handler(parser, rt_open_handler);
    readstat_set_close_handler(parser, rt_close_handler);
    readstat_set_seek_handler(parser, rt_seek_handler);
    readstat_set_read_handler(parser, rt_read_handler);
    readstat_set_update_handler(parser, rt_update_handler);
    readstat_set_io_ctx(parser, &buffer_ctx);

    error = readstat_parse_sav(parser, NULL, NULL);

    readstat_parser_free(parser);
    buffer_free(buffer);
    return error;
}

/* readstat_realloc frees the old block when it refuses a size above its
 * 16 MiB cap, so a multiple response set record with more sets or more
 * variables than fit must fail cleanly instead of freeing them twice */
static int test_sav_mr_sets_too_many(void) {
    size_t max_malloc_size = 0x1000000;
    size_t count, i;
    char *text = NULL;
    readstat_error_t error = READSTAT_OK;
    int failed = 0;

    /* One set with too many variables: "$a=C 0 b b b ..." */
    count = max_malloc_size / sizeof(char *) + 1;
    if ((text = malloc(7 + 2 * count)) == NULL)
        return 1;
    memcpy(text, "$a=C 0 ", 7);
    for (i=0; i<count; i++) {
        text[7 + 2*i] = 'b';
        text[7 + 2*i + 1] = ' ';
    }
    error = parse_sav_with_mr_record(text, 7 + 2 * count);
    if (error != READSTAT_ERROR_MALLOC) {
        printf("Expected a malloc error for too many MR set variables, got: %s\n",
                readstat_error_message(error));
        failed = 1;
    }
    free(text);

    /* Too many sets: "$a=C 0 \n" repeated */
    count = max_malloc_size / sizeof(mr_set_t) + 1;
    if ((text = malloc(8 * count)) == NULL)
        return 1;
    for (i=0; i<count; i++) {
        memcpy(&text[8*i], "$a=C 0 \n", 8);
    }
    error = parse_sav_with_mr_record(text, 8 * count);
    if (error != READSTAT_ERROR_MALLOC) {
        printf("Expected a malloc error for too many MR sets, got: %s\n",
                readstat_error_message(error));
        failed = 1;
    }
    free(text);

    return failed;
}

static void dump_buffer(rt_buffer_t *buffer, long format) {
    char filename[128];
#if !defined _MSC_VER
    snprintf(filename, sizeof(filename), "/tmp/test_readstat.%s", file_extension(format));
#else
    snprintf(filename, sizeof(filename), "test_readstat.%s", file_extension(format));
#endif
#if DEBUG
    printf("Writing file buffer to %s\n", filename);
    FILE *file = fopen(filename, "wb");
    int bytes_written = fwrite(buffer->bytes, 1, buffer->used, file);
    if (bytes_written != buffer->used)
        printf("Failed to write file!\n");
    fclose(file);
#endif
}

int main(int argc, char *argv[]) {
    rt_buffer_t *buffer = buffer_init();
    readstat_error_t error = READSTAT_OK;

    int g, t, a, f;

    for (g=0; g<sizeof(_test_groups)/sizeof(_test_groups[0]); g++) {
        for (t=0; t<MAX_TESTS_PER_GROUP; t++) {
            rt_test_file_t *file = &_test_groups[g].tests[t];
            if (!(file->label[0] || file->resource_name[0]))
                break;

            for (a=0; a<sizeof(_test_args)/sizeof(_test_args[0]); a++) {
                rt_test_args_t *args = &_test_args[a];
                rt_parse_ctx_t *parse_ctx = parse_ctx_init(buffer, file, args);

                for (f=RT_FORMAT_DTA_104; f<RT_FORMAT_ALL; f*=2) {
                    if (!(file->test_formats & f))
                        continue;

                    int old_errors_count = parse_ctx->errors_count;
                    parse_ctx_reset(parse_ctx, f);

                    if (file->resource_name[0] == '\0') {
                        error = write_file_to_buffer(file, buffer, f);
                        if (error != file->write_error) {
                            push_error_if_codes_differ(parse_ctx, file->write_error, error);
                            error = READSTAT_OK;
                            continue;
                        }
                        if (error != READSTAT_OK) {
                            error = READSTAT_OK;
                            continue;
                        }
                        if (file->unknown_row_count && (f & RT_FORMAT_SAV) && buffer->used >= 84) {
                            int32_t unknown = -1;
                            memcpy(&buffer->bytes[80], &unknown, sizeof(unknown));
                        }
                        if (file->append_xport_member) {
                            /* Older V8 writers leave the observation count blank. */
                            if (f == RT_FORMAT_XPORT_8) {
                                for (size_t offset=0; offset<buffer->used; offset+=80) {
                                    if (memcmp(buffer->bytes + offset + 20, "OBSV8   ", 8) == 0) {
                                        memset(buffer->bytes + offset + 48, ' ', 15);
                                        break;
                                    }
                                }
                            }
                            /* Repeat the member, leaving out the three library records. */
                            size_t member_size = buffer->used - 3 * 80;
                            buffer_grow(buffer, member_size);
                            if (!buffer->bytes) {
                                error = READSTAT_ERROR_MALLOC;
                                goto cleanup;
                            }
                            memcpy(buffer->bytes + buffer->used, buffer->bytes + 3 * 80, member_size);
                            buffer->used += member_size;
                        }
                    } else {
                        error = buffer_read_from_resource(buffer, file->resource_name);
                        if (error != READSTAT_OK)
                            break;
                    }

                    error = read_file(parse_ctx, f);
                    if (error != READSTAT_OK)
                        break;

                    if (old_errors_count != parse_ctx->errors_count)
                        dump_buffer(buffer, f);
                }

                if (parse_ctx->errors_count) {
                    int i;
                    for (i=0; i<parse_ctx->errors_count; i++) {
                        print_error(&parse_ctx->errors[i]);
                    }
                    parse_ctx_free(parse_ctx);
                    buffer_free(buffer);
                    return 1;
                }

                parse_ctx_free(parse_ctx);

                if (error != READSTAT_OK)
                    goto cleanup;
            }
        }
    }

cleanup:
    if (error != READSTAT_OK) {
        dump_buffer(buffer, f);
        rt_test_file_t *file = &_test_groups[g].tests[t];
        char *test_name = file->label[0] ? file->label : file->resource_name;
        printf("Error running test \"%s\" (format=%s): %s\n", 
                test_name, file_extension(f), readstat_error_message(error));
        buffer_free(buffer);
        return 1;
    }
    buffer_free(buffer);

    if (test_sas7bcat_large_label_sets() != 0)
        return 1;

    if (test_txt_schema_bounds() != 0)
        return 1;

    if (test_txt_delimited_last_line() != 0)
        return 1;

    if (test_write_row_after_end() != 0)
        return 1;

    if (test_sav_mr_sets_too_many() != 0)
        return 1;

    return 0;
}
