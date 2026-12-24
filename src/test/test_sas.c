#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "../readstat.h"
#include "../sas/ieee.h"

#include "test_buffer.h"
#include "test_buffer_io.h"
#include "test_readstat.h"
#include "test_sas.h"

/* Needs more than 15 bits as a length */
#define RT_SAS7BCAT_LONG_STRING_LEN  33000
/* Three such label sets fill most of a 64 KiB catalog page */
#define RT_SAS7BCAT_SET_LABELS_COUNT   340

typedef enum rt_sas7bcat_case_e {
    RT_SAS7BCAT_LABEL_SETS_PAST_32K,
    RT_SAS7BCAT_LONG_LABEL,
    RT_SAS7BCAT_LONG_STRING_VALUE,
    RT_SAS7BCAT_CASES_COUNT
} rt_sas7bcat_case_t;

typedef struct rt_sas7bcat_ctx_s {
    rt_sas7bcat_case_t  test_case;
    const char         *long_string;
    long                labels_count;
    long                errors_count;
} rt_sas7bcat_ctx_t;

long sas_file_format_version(long format_code) {
    if ((format_code & RT_FORMAT_XPORT_5))
        return 5;

    if ((format_code & RT_FORMAT_XPORT_8))
        return 8;

    if ((format_code & RT_FORMAT_SAS7BDAT_32BIT))
        return 8;

    return 9;
}

static ssize_t sas7bcat_write_data(const void *bytes, size_t len, void *ctx) {
    rt_buffer_t *buffer = (rt_buffer_t *)ctx;
    buffer_grow(buffer, len);
    if (buffer->bytes == NULL) {
        return -1;
    }
    memcpy(buffer->bytes + buffer->used, bytes, len);
    buffer->used += len;
    return len;
}

static void sas7bcat_add_label_sets(readstat_writer_t *writer, rt_sas7bcat_ctx_t *rt_ctx) {
    readstat_label_set_t *label_set = NULL;
    char name[16];
    char label[32];
    int i, j;

    if (rt_ctx->test_case == RT_SAS7BCAT_LABEL_SETS_PAST_32K) {
        for (i=0; i<3; i++) {
            snprintf(name, sizeof(name), "SET%c", 'A' + i);
            label_set = readstat_add_label_set(writer, READSTAT_TYPE_DOUBLE, name);
            for (j=0; j<RT_SAS7BCAT_SET_LABELS_COUNT; j++) {
                snprintf(label, sizeof(label), "Label %d of set %c", j, 'A' + i);
                readstat_label_double_value(label_set, j, label);
            }
        }
    } else if (rt_ctx->test_case == RT_SAS7BCAT_LONG_LABEL) {
        label_set = readstat_add_label_set(writer, READSTAT_TYPE_DOUBLE, "LONGLBL");
        readstat_label_double_value(label_set, 1, rt_ctx->long_string);
        readstat_label_double_value(label_set, 2, "Two");
    } else if (rt_ctx->test_case == RT_SAS7BCAT_LONG_STRING_VALUE) {
        label_set = readstat_add_label_set(writer, READSTAT_TYPE_STRING, "$LONGVAL");
        readstat_label_string_value(label_set, rt_ctx->long_string, "Long");
        readstat_label_string_value(label_set, "b", "Short");
    }
}

static long sas7bcat_expected_labels_count(rt_sas7bcat_case_t test_case) {
    if (test_case == RT_SAS7BCAT_LABEL_SETS_PAST_32K)
        return 3 * RT_SAS7BCAT_SET_LABELS_COUNT;

    return 2;
}

static int sas7bcat_handle_value_label(const char *val_labels, readstat_value_t value,
        const char *label, void *ctx) {
    rt_sas7bcat_ctx_t *rt_ctx = (rt_sas7bcat_ctx_t *)ctx;
    const char *expected_label = NULL;
    char expected[32];
    char set;
    int name_len = 0;

    if (rt_ctx->test_case == RT_SAS7BCAT_LABEL_SETS_PAST_32K) {
        if (sscanf(val_labels, "SET%c.%n", &set, &name_len) == 1 && name_len && !val_labels[name_len]) {
            snprintf(expected, sizeof(expected), "Label %d of set %c",
                    (int)readstat_double_value(value), set);
            expected_label = expected;
        }
    } else if (rt_ctx->test_case == RT_SAS7BCAT_LONG_LABEL) {
        if (readstat_double_value(value) == 1) {
            expected_label = rt_ctx->long_string;
        } else if (readstat_double_value(value) == 2) {
            expected_label = "Two";
        }
    } else if (rt_ctx->test_case == RT_SAS7BCAT_LONG_STRING_VALUE) {
        const char *string_value = readstat_string_value(value);
        if (string_value && strcmp(string_value, rt_ctx->long_string) == 0) {
            expected_label = "Long";
        } else if (string_value && strcmp(string_value, "b") == 0) {
            expected_label = "Short";
        }
    }

    if (expected_label == NULL || strcmp(label, expected_label) != 0)
        rt_ctx->errors_count++;

    rt_ctx->labels_count++;

    return READSTAT_HANDLER_OK;
}

static int test_sas7bcat_round_trip(rt_buffer_ctx_t *buffer_ctx, rt_sas7bcat_ctx_t *rt_ctx,
        int is_64bit) {
    readstat_error_t error = READSTAT_OK;
    readstat_writer_t *writer = readstat_writer_init();
    readstat_parser_t *parser = NULL;

    buffer_ctx_reset(buffer_ctx);
    readstat_set_data_writer(writer, &sas7bcat_write_data);
    readstat_writer_set_file_format_is_64bit(writer, is_64bit);
    sas7bcat_add_label_sets(writer, rt_ctx);

    error = readstat_begin_writing_sas7bcat(writer, buffer_ctx->buffer);
    if (error == READSTAT_OK)
        error = readstat_end_writing(writer);
    readstat_writer_free(writer);
    if (error != READSTAT_OK)
        goto cleanup;

    parser = readstat_parser_init();
    readstat_set_open_handler(parser, rt_open_handler);
    readstat_set_close_handler(parser, rt_close_handler);
    readstat_set_seek_handler(parser, rt_seek_handler);
    readstat_set_read_handler(parser, rt_read_handler);
    readstat_set_update_handler(parser, rt_update_handler);
    readstat_set_io_ctx(parser, buffer_ctx);
    readstat_set_value_label_handler(parser, &sas7bcat_handle_value_label);

    error = readstat_parse_sas7bcat(parser, NULL, rt_ctx);
    readstat_parser_free(parser);

cleanup:
    if (error != READSTAT_OK) {
        printf("Error running SAS7BCAT test %d (64-bit=%d): %s\n",
                rt_ctx->test_case, is_64bit, readstat_error_message(error));
        return 1;
    }
    if (rt_ctx->errors_count ||
            rt_ctx->labels_count != sas7bcat_expected_labels_count(rt_ctx->test_case)) {
        printf("Error running SAS7BCAT test %d (64-bit=%d): read %ld of %ld labels, %ld wrong\n",
                rt_ctx->test_case, is_64bit, rt_ctx->labels_count,
                sas7bcat_expected_labels_count(rt_ctx->test_case), rt_ctx->errors_count);
        return 1;
    }
    return 0;
}

/* Catalogs whose blocks, labels or string values need more than 15 bits as
 * an offset or length */
int test_sas7bcat_large_label_sets(void) {
    rt_buffer_t *buffer = buffer_init();
    rt_buffer_ctx_t *buffer_ctx = buffer_ctx_init(buffer);
    char *long_string = malloc(RT_SAS7BCAT_LONG_STRING_LEN + 1);
    int failed = 0;
    int test_case, is_64bit;

    memset(long_string, 'x', RT_SAS7BCAT_LONG_STRING_LEN);
    long_string[RT_SAS7BCAT_LONG_STRING_LEN] = '\0';

    for (test_case=0; test_case<RT_SAS7BCAT_CASES_COUNT; test_case++) {
        for (is_64bit=0; is_64bit<=1; is_64bit++) {
            rt_sas7bcat_ctx_t rt_ctx = {
                .test_case = test_case,
                .long_string = long_string
            };
            failed |= test_sas7bcat_round_trip(buffer_ctx, &rt_ctx, is_64bit);
        }
    }

    free(long_string);
    free(buffer_ctx);
    buffer_free(buffer);
    return failed;
}

/* SAS CPORT files, read through readstat_parse_xport(). Real files from SAS
 * live in resources/; more cases are built in memory following the layout
 * described in src/sas/readstat_cport_read.c */

#define RT_CPORT_MAX_COLUMNS    9
#define RT_CPORT_MAX_ROWS       10
#define RT_CPORT_RECORD_LEN     80
#define RT_CPORT_MAX_ERRORS     10

typedef struct rt_cport_value_s {
    char                missing;    /* 0 for a value, '.' when system missing, else the tag */
    double              d;
    const char         *s;          /* expected string (UTF-8) */
    const char         *raw;        /* bytes in a built file, if they differ from s */
} rt_cport_value_t;

typedef struct rt_cport_column_s {
    const char         *name;
    const char         *label;
    readstat_type_t     type;
    size_t              width;
    const char         *format;
    const char         *informat;
    rt_cport_value_t    values[RT_CPORT_MAX_ROWS];
} rt_cport_column_t;

typedef struct rt_cport_file_s {
    const char         *table_name;
    const char         *label;
    const char         *encoding;       /* reported encoding */
    const char         *sas_encoding;   /* encoding name written into built files */
    readstat_compress_t compression;
    long                rows;
    int                 columns_count;
    const rt_cport_column_t *columns;
} rt_cport_file_t;

typedef struct rt_cport_build_s {
    int                 compress;       /* 0 none, 1 runs end with each record (as SAS does), 2 runs cross records */
    int                 catalog_first;
    int                 catalog_only;
    int                 extra_spans;    /* index and sort information */
    int                 bad_name_length;
} rt_cport_build_t;

typedef struct rt_cport_ctx_s {
    const rt_cport_file_t *file;        /* NULL: don't check anything */
    const char         *test_name;
    long                row_offset;
    long                rows;
    long                values_count;
    int                 errors_count;
} rt_cport_ctx_t;

#define RT_CPORT_D(x)   { .d = (x) }
#define RT_CPORT_MISSING { .missing = '.' }
#define RT_CPORT_TAG(t) { .missing = (t) }
#define RT_CPORT_S(x)   { .s = (x) }

/* The "basic" dataset written by SAS 9.4 (Windows) and SAS Viya 4 */
static const rt_cport_column_t _cport_basic_columns[] = {
    { .name = "id", .label = "Row id", .type = READSTAT_TYPE_DOUBLE, .width = 8, .format = "8.",
        .values = { RT_CPORT_D(1.0), RT_CPORT_D(2.0), RT_CPORT_D(3.0), RT_CPORT_D(4.0), RT_CPORT_D(5.0),
            RT_CPORT_D(6.0), RT_CPORT_D(7.0), RT_CPORT_D(8.0), RT_CPORT_D(9.0), RT_CPORT_D(10.0) } },
    { .name = "name", .label = "First name", .type = READSTAT_TYPE_STRING, .width = 12, .informat = "$CHAR12.",
        .values = { RT_CPORT_S("Alice"), RT_CPORT_S("Bob"), RT_CPORT_S(""), RT_CPORT_S("Dora"), RT_CPORT_S("Eve"),
            RT_CPORT_S("Frank"), RT_CPORT_S("Grace"), RT_CPORT_S("Heidi"), RT_CPORT_S("Ivan"), RT_CPORT_S("Judy") } },
    { .name = "amount", .label = "Amount", .type = READSTAT_TYPE_DOUBLE, .width = 8,
        .format = "DOLLAR12.2", .informat = "COMMA12.2",
        .values = { RT_CPORT_D(1234.5), RT_CPORT_D(-0.01), RT_CPORT_MISSING, RT_CPORT_D(0.0), RT_CPORT_D(99999999.99),
            RT_CPORT_D(1.0), RT_CPORT_D(2.5), RT_CPORT_D(1000000.0), RT_CPORT_D(-42.0), RT_CPORT_D(0.125) } },
    { .name = "visitdt", .label = "Visit date", .type = READSTAT_TYPE_DOUBLE, .width = 8,
        .format = "DATE9.", .informat = "ANYDTDTE10.",
        .values = { RT_CPORT_D(23435.0), RT_CPORT_D(0.0), RT_CPORT_D(-1.0), RT_CPORT_MISSING, RT_CPORT_D(-137774.0),
            RT_CPORT_D(2936549.0), RT_CPORT_D(14610.0), RT_CPORT_D(14609.0), RT_CPORT_D(28508.0), RT_CPORT_D(3653.0) } },
    { .name = "visitts", .label = "Visit timestamp", .type = READSTAT_TYPE_DOUBLE, .width = 8,
        .format = "DATETIME22.1",
        .values = { RT_CPORT_D(2024833530.0), RT_CPORT_D(0.0), RT_CPORT_D(-1.0), RT_CPORT_MISSING,
            RT_CPORT_D(315619200.0), RT_CPORT_D(2463102848.0), RT_CPORT_D(1262390399.0),
            RT_CPORT_D(-1893326400.0), RT_CPORT_D(2051222401.0), RT_CPORT_D(2065595400.5) } },
    { .name = "visittm", .label = "Visit time", .type = READSTAT_TYPE_DOUBLE, .width = 8, .format = "TIME8.",
        .values = { RT_CPORT_D(0.0), RT_CPORT_D(86399.0), RT_CPORT_D(43200.0), RT_CPORT_MISSING, RT_CPORT_D(3723.0),
            RT_CPORT_D(23400.0), RT_CPORT_D(65745.0), RT_CPORT_D(1.0), RT_CPORT_D(32949.0), RT_CPORT_D(80542.0) } },
    { .name = "flag", .label = "Yes/No flag", .type = READSTAT_TYPE_STRING, .width = 1, .format = "$YN",
        .values = { RT_CPORT_S("Y"), RT_CPORT_S("N"), RT_CPORT_S("Y"), RT_CPORT_S(""), RT_CPORT_S("N"),
            RT_CPORT_S("Y"), RT_CPORT_S("N"), RT_CPORT_S("Y"), RT_CPORT_S("N"), RT_CPORT_S("Y") } },
    { .name = "age", .label = "Age in years", .type = READSTAT_TYPE_DOUBLE, .width = 8, .format = "AGEGRP",
        .values = { RT_CPORT_D(5.0), RT_CPORT_D(17.0), RT_CPORT_D(18.0), RT_CPORT_D(64.0), RT_CPORT_D(65.0),
            RT_CPORT_D(99.0), RT_CPORT_MISSING, RT_CPORT_D(30.0), RT_CPORT_D(0.0), RT_CPORT_D(120.0) } },
    { .name = "score", .label = "Score with special missings", .type = READSTAT_TYPE_DOUBLE, .width = 8,
        .values = { RT_CPORT_D(1.5), RT_CPORT_MISSING, RT_CPORT_TAG('A'), RT_CPORT_TAG('B'), RT_CPORT_TAG('Z'),
            RT_CPORT_D(2.0), RT_CPORT_TAG('_'), RT_CPORT_D(3.25), RT_CPORT_TAG('C'), RT_CPORT_D(4.0) } }
};

/* Latin-1 text; the UTF-8 bytes C3 BC of u-umlaut need the escape for a literal 0xBC */
static const rt_cport_column_t _cport_encoding_columns[] = {
    { .name = "row", .label = "Row", .type = READSTAT_TYPE_DOUBLE, .width = 8,
        .values = { RT_CPORT_D(1.0), RT_CPORT_D(2.0), RT_CPORT_D(3.0), RT_CPORT_D(4.0), RT_CPORT_D(5.0),
            RT_CPORT_D(6.0), RT_CPORT_D(7.0), RT_CPORT_D(8.0), RT_CPORT_D(9.0) } },
    { .name = "text", .label = "Accented text", .type = READSTAT_TYPE_STRING, .width = 40,
        .values = { RT_CPORT_S("caf\xc3\xa9"), RT_CPORT_S("M\xc3\xbc" "ller"), RT_CPORT_S("Stra\xc3\x9f" "e"),
            RT_CPORT_S("na\xc3\xaf" "ve"), RT_CPORT_S("\xc3\x85" "ngstr\xc3\xb6" "m"),
            RT_CPORT_S("\xc2\xa9\xc2\xae\xc2\xb1\xc2\xb5"),
            RT_CPORT_S("\xc3\xa0\xc3\xa1\xc3\xa2\xc3\xa3\xc3\xa4\xc3\xa5\xc3\xa6\xc3\xa7\xc3\xa8\xc3\xa9\xc3\xaa\xc3\xab"),
            RT_CPORT_S("plain ascii"), RT_CPORT_S("") } }
};

#define RT_CPORT_A10 "AAAAAAAAAA"

/* Built in memory: short numerics, a string spanning several records and,
 * with WLATIN1, a literal 0xBC byte (one quarter sign) */
static const rt_cport_column_t _cport_built_columns[] = {
    { .name = "x", .label = "Amount", .type = READSTAT_TYPE_DOUBLE, .width = 8,
        .format = "DOLLAR12.2", .informat = "COMMA12.2",
        .values = { RT_CPORT_D(1.5), RT_CPORT_MISSING, RT_CPORT_D(-2.0), RT_CPORT_D(0.0) } },
    { .name = "short", .label = "", .type = READSTAT_TYPE_DOUBLE, .width = 3,
        .values = { RT_CPORT_D(42.0), RT_CPORT_TAG('A'), RT_CPORT_TAG('_'), RT_CPORT_D(0.0) } },
    { .name = "a_variable_name_of_32_characters", .label = "Name", .type = READSTAT_TYPE_STRING, .width = 200,
        .format = "$CHAR20.",
        .values = { RT_CPORT_S("  Alice"), RT_CPORT_S(""), { .s = "Gr\xc2\xbc", .raw = "Gr\xbc" },
            RT_CPORT_S(RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10
                RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10
                RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10 RT_CPORT_A10) } }
};

static const rt_cport_file_t _cport_basic_win94 = {
    .table_name = "BASIC", .label = "Basic SAS types", .encoding = "WINDOWS-1252",
    .compression = READSTAT_COMPRESS_ROWS, .rows = 10, .columns_count = 9, .columns = _cport_basic_columns
};

static const rt_cport_file_t _cport_basic_viya = {
    .table_name = "BASIC", .label = "Basic SAS types", .encoding = "UTF-8",
    .compression = READSTAT_COMPRESS_NONE, .rows = 10, .columns_count = 9, .columns = _cport_basic_columns
};

static const rt_cport_file_t _cport_encoding_viya = {
    .table_name = "ENCODING", .label = "Non-ASCII text (Latin-1 range)", .encoding = "UTF-8",
    .compression = READSTAT_COMPRESS_ROWS, .rows = 9, .columns_count = 2, .columns = _cport_encoding_columns
};

static const rt_cport_file_t _cport_built = {
    .table_name = "BUILT",
    .label = "A dataset label longer than one record of eighty bytes, so that it continues on a second record",
    .encoding = "WINDOWS-1252", .sas_encoding = "wlt1",
    .compression = READSTAT_COMPRESS_NONE, .rows = 4, .columns_count = 3, .columns = _cport_built_columns
};

static void rt_cport_error(rt_cport_ctx_t *ctx, const char *fmt, ...) {
    if (ctx->errors_count++ < RT_CPORT_MAX_ERRORS) {
        va_list args;
        va_start(args, fmt);
        printf("CPORT test %s: ", ctx->test_name);
        vprintf(fmt, args);
        printf("\n");
        va_end(args);
    }
}

static void rt_cport_check_string(rt_cport_ctx_t *ctx, const char *what,
        const char *expected, const char *received) {
    if (strcmp(expected ? expected : "", received ? received : "") != 0)
        rt_cport_error(ctx, "%s: expected \"%s\", got \"%s\"", what, expected ? expected : "", received ? received : "");
}

static int rt_cport_handle_metadata(readstat_metadata_t *metadata, void *ctx_) {
    rt_cport_ctx_t *ctx = (rt_cport_ctx_t *)ctx_;
    const rt_cport_file_t *file = ctx->file;
    if (file == NULL)
        return READSTAT_HANDLER_OK;

    if (readstat_get_row_count(metadata) != ctx->rows)
        rt_cport_error(ctx, "row count %d, expected %ld", readstat_get_row_count(metadata), ctx->rows);
    if (readstat_get_var_count(metadata) != file->columns_count)
        rt_cport_error(ctx, "variable count %d, expected %d", readstat_get_var_count(metadata), file->columns_count);
    if (readstat_get_compression(metadata) != file->compression)
        rt_cport_error(ctx, "compression %d, expected %d", readstat_get_compression(metadata), file->compression);
    rt_cport_check_string(ctx, "table name", file->table_name, readstat_get_table_name(metadata));
    rt_cport_check_string(ctx, "file label", file->label, readstat_get_file_label(metadata));
    rt_cport_check_string(ctx, "file encoding", file->encoding, readstat_get_file_encoding(metadata));

    return READSTAT_HANDLER_OK;
}

static int rt_cport_handle_variable(int index, readstat_variable_t *variable,
        const char *val_labels, void *ctx_) {
    rt_cport_ctx_t *ctx = (rt_cport_ctx_t *)ctx_;
    if (ctx->file == NULL)
        return READSTAT_HANDLER_OK;

    if (index >= ctx->file->columns_count) {
        rt_cport_error(ctx, "unexpected variable %d", index);
        return READSTAT_HANDLER_ABORT;
    }
    const rt_cport_column_t *column = &ctx->file->columns[index];

    rt_cport_check_string(ctx, "variable name", column->name, readstat_variable_get_name(variable));
    rt_cport_check_string(ctx, "variable label", column->label, readstat_variable_get_label(variable));
    rt_cport_check_string(ctx, "variable format", column->format, readstat_variable_get_format(variable));
    rt_cport_check_string(ctx, "variable informat", column->informat, readstat_variable_get_informat(variable));
    if (readstat_variable_get_type(variable) != column->type)
        rt_cport_error(ctx, "variable %s: type %d, expected %d", column->name,
                readstat_variable_get_type(variable), column->type);
    if (readstat_variable_get_storage_width(variable) != column->width)
        rt_cport_error(ctx, "variable %s: width %zu, expected %zu", column->name,
                readstat_variable_get_storage_width(variable), column->width);

    return READSTAT_HANDLER_OK;
}

static int rt_cport_handle_value(int obs_index, readstat_variable_t *variable,
        readstat_value_t value, void *ctx_) {
    rt_cport_ctx_t *ctx = (rt_cport_ctx_t *)ctx_;
    if (ctx->file == NULL)
        return READSTAT_HANDLER_OK;

    const rt_cport_column_t *column = &ctx->file->columns[readstat_variable_get_index(variable)];
    ctx->values_count++;

    if (obs_index >= ctx->rows) {
        rt_cport_error(ctx, "unexpected row %d", obs_index);
        return READSTAT_HANDLER_ABORT;
    }
    const rt_cport_value_t *expected = &column->values[obs_index + ctx->row_offset];

    if (column->type == READSTAT_TYPE_STRING) {
        rt_cport_check_string(ctx, column->name, expected->s, readstat_string_value(value));
    } else if (expected->missing == '.') {
        if (!readstat_value_is_system_missing(value))
            rt_cport_error(ctx, "%s row %d: expected a system missing value", column->name, obs_index);
    } else if (expected->missing) {
        if (!readstat_value_is_tagged_missing(value) || readstat_value_tag(value) != expected->missing)
            rt_cport_error(ctx, "%s row %d: expected .%c", column->name, obs_index, expected->missing);
    } else if (readstat_value_is_missing(value, variable) || readstat_double_value(value) != expected->d) {
        rt_cport_error(ctx, "%s row %d: expected %.17g, got %.17g", column->name, obs_index,
                expected->d, readstat_double_value(value));
    }

    return READSTAT_HANDLER_OK;
}

static readstat_error_t rt_cport_parse(rt_buffer_t *buffer, rt_cport_ctx_t *ctx,
        long row_offset, long row_limit) {
    rt_buffer_ctx_t buffer_ctx = { .buffer = buffer };
    readstat_error_t error = READSTAT_OK;

    ctx->row_offset = row_offset;
    if (ctx->file) {
        ctx->rows = ctx->file->rows > row_offset ? ctx->file->rows - row_offset : 0;
        if (row_limit && row_limit < ctx->rows)
            ctx->rows = row_limit;
    }

    readstat_parser_t *parser = readstat_parser_init();
    readstat_set_open_handler(parser, rt_open_handler);
    readstat_set_close_handler(parser, rt_close_handler);
    readstat_set_seek_handler(parser, rt_seek_handler);
    readstat_set_read_handler(parser, rt_read_handler);
    readstat_set_update_handler(parser, rt_update_handler);
    readstat_set_io_ctx(parser, &buffer_ctx);
    readstat_set_metadata_handler(parser, &rt_cport_handle_metadata);
    readstat_set_variable_handler(parser, &rt_cport_handle_variable);
    readstat_set_value_handler(parser, &rt_cport_handle_value);
    readstat_set_row_offset(parser, row_offset);
    readstat_set_row_limit(parser, row_limit);

    error = readstat_parse_xport(parser, NULL, ctx);

    readstat_parser_free(parser);
    return error;
}

static int rt_cport_check(rt_buffer_t *buffer, const rt_cport_file_t *file, const char *test_name,
        long row_offset, long row_limit) {
    rt_cport_ctx_t ctx = { .file = file, .test_name = test_name };

    readstat_error_t error = rt_cport_parse(buffer, &ctx, row_offset, row_limit);
    if (error != READSTAT_OK) {
        rt_cport_error(&ctx, "%s (row offset %ld, row limit %ld)", readstat_error_message(error),
                row_offset, row_limit);
    } else if (ctx.values_count != ctx.rows * file->columns_count) {
        rt_cport_error(&ctx, "%ld values, expected %ld (row offset %ld, row limit %ld)", ctx.values_count,
                ctx.rows * file->columns_count, row_offset, row_limit);
    }
    return ctx.errors_count != 0;
}

static int rt_cport_expect_error(rt_buffer_t *buffer, const char *test_name, readstat_error_t expected) {
    rt_cport_ctx_t ctx = { .test_name = test_name };

    readstat_error_t error = rt_cport_parse(buffer, &ctx, 0, 0);
    if (error != expected) {
        rt_cport_error(&ctx, "expected \"%s\", got \"%s\"", readstat_error_message(expected),
                readstat_error_message(error));
    }
    return ctx.errors_count != 0;
}

static void rt_cport_append(rt_buffer_t *buffer, const void *bytes, size_t len) {
    buffer_grow(buffer, len);
    memcpy(buffer->bytes + buffer->used, bytes, len);
    buffer->used += len;
}

static void rt_cport_append_record(rt_buffer_t *buffer, const char *data, size_t len, char pad) {
    char record[RT_CPORT_RECORD_LEN];
    memset(record, pad, sizeof(record));
    memcpy(record, data, len < sizeof(record) ? len : sizeof(record));
    rt_cport_append(buffer, record, sizeof(record));
}

static void rt_cport_append_text(rt_buffer_t *buffer, const char *text) {
    rt_cport_append_record(buffer, text, strlen(text), ' ');
}

static void rt_cport_append_span(rt_buffer_t *buffer, int type, const char *data, size_t len) {
    char header[RT_CPORT_RECORD_LEN+1];
    size_t records = (len + RT_CPORT_RECORD_LEN - 1) / RT_CPORT_RECORD_LEN;
    size_t i;

    snprintf(header, sizeof(header), "SPAN CONTROL %-5d%-9lu%-9lu%-9luL %lu", type, (unsigned long)len,
            (unsigned long)records, (unsigned long)(len - (records - 1) * RT_CPORT_RECORD_LEN), (unsigned long)len);
    rt_cport_append_text(buffer, header);
    for (i=0; i<records; i++) {
        size_t chunk = len - i * RT_CPORT_RECORD_LEN;
        rt_cport_append_record(buffer, &data[i * RT_CPORT_RECORD_LEN],
                chunk < RT_CPORT_RECORD_LEN ? chunk : RT_CPORT_RECORD_LEN, '\0');
    }
}

static void rt_cport_put2(char *dst, unsigned int value) {
    dst[0] = (value >> 8) & 0xFF;
    dst[1] = value & 0xFF;
}

static void rt_cport_put4(char *dst, unsigned long value) {
    rt_cport_put2(&dst[0], (value >> 16) & 0xFFFF);
    rt_cport_put2(&dst[2], value & 0xFFFF);
}

/* "DOLLAR12.2" -> "DOLLAR", 12, 2 */
static void rt_cport_split_format(const char *format, char *name, size_t name_len, int *width, int *decimals) {
    size_t len = 0;
    const char *dot = NULL;
    if (format == NULL)
        format = "";
    while (format[len] && !(format[len] >= '0' && format[len] <= '9') && format[len] != '.')
        len++;
    snprintf(name, name_len, "%.*s", (int)len, format);
    *width = atoi(&format[len]);
    dot = strchr(&format[len], '.');
    *decimals = dot ? atoi(dot + 1) : 0;
}

static size_t rt_cport_variable(char *dst, const rt_cport_column_t *column, int var_number,
        size_t offset, int bad_name_length) {
    char format[32], informat[32];
    int format_width, format_decimals, informat_width, informat_decimals;

    rt_cport_split_format(column->format, format, sizeof(format), &format_width, &format_decimals);
    rt_cport_split_format(column->informat, informat, sizeof(informat), &informat_width, &informat_decimals);

    size_t name_len = strlen(column->name), label_len = strlen(column->label);
    size_t format_len = strlen(format), informat_len = strlen(informat);
    size_t end = 72 + name_len + label_len;
    size_t len = end + 36 + format_len + informat_len + 6;

    memset(dst, 0, len);
    memcpy(dst, "NAME", 4);
    rt_cport_put2(&dst[20], format_width);
    rt_cport_put2(&dst[22], format_decimals);
    rt_cport_put2(&dst[24], informat_width);
    rt_cport_put2(&dst[26], informat_decimals);
    dst[36] = 0x21;
    dst[37] = (char)0xC0;
    rt_cport_put4(&dst[40], offset);
    rt_cport_put4(&dst[44], column->width);
    rt_cport_put4(&dst[48], column->width);
    rt_cport_put2(&dst[52], bad_name_length ? 1000 : name_len);
    rt_cport_put2(&dst[54], label_len);
    dst[56] = column->type == READSTAT_TYPE_STRING ? 2 : 1;
    dst[71] = 2;
    memcpy(&dst[72], column->name, name_len);
    memcpy(&dst[72 + name_len], column->label, label_len);
    rt_cport_put4(&dst[end], var_number);
    dst[end + 31] = dst[56];
    rt_cport_put2(&dst[end + 32], format_len);
    memcpy(&dst[end + 34], format, format_len);
    rt_cport_put2(&dst[end + 34 + format_len], informat_len);
    memcpy(&dst[end + 36 + format_len], informat, informat_len);

    return len;
}

/* Compressed: banner, then runs of 3+ NULs or blanks as BC n / BC 80+n
 * (n+2 bytes), a literal 0xBC as BC 00, padded to 80 bytes with blanks */
static void rt_cport_compress(rt_buffer_t *dst, const rt_buffer_t *src, int runs_cross_records) {
    const char banner[] = "**COMPRESSED** **COMPRESSED** **COMPRESSED** **COMPRESSED** **COMPRESSED********";
    size_t i = 0;

    rt_cport_append(dst, banner, RT_CPORT_RECORD_LEN);
    while (i < src->used) {
        unsigned char byte = src->bytes[i];
        size_t limit = runs_cross_records ? src->used : (i / RT_CPORT_RECORD_LEN + 1) * RT_CPORT_RECORD_LEN;
        size_t run = 1;
        if (byte == ' ' || byte == '\0') {
            while (i + run < limit && run < 129 && (unsigned char)src->bytes[i + run] == byte)
                run++;
        }
        if (run >= 3) {
            char code[2] = { (char)0xBC, (char)((byte == ' ' ? 0x80 : 0x00) | (run - 2)) };
            rt_cport_append(dst, code, sizeof(code));
            i += run;
        } else if (byte == 0xBC) {
            char code[2] = { (char)0xBC, 0x00 };
            rt_cport_append(dst, code, sizeof(code));
            i++;
        } else {
            rt_cport_append(dst, &src->bytes[i], 1);
            i++;
        }
    }
    while (dst->used % RT_CPORT_RECORD_LEN)
        rt_cport_append(dst, " ", 1);
}

static void rt_cport_build(rt_buffer_t *buffer, const rt_cport_file_t *file, const rt_cport_build_t *build) {
    rt_buffer_t *plain = buffer_init();
    char record[RT_CPORT_RECORD_LEN+1];
    char data[1024];
    size_t offsets[RT_CPORT_MAX_COLUMNS];
    size_t row_length = 0;
    size_t len, i;
    int j;

    memset(record, ' ', RT_CPORT_RECORD_LEN);
    memcpy(record, "LIB CONTROL X64_SRV1", 20);
    memset(&record[20], '\0', 8);
    memcpy(&record[28], " SAS9.4     I", 13);
    rt_cport_append(plain, record, RT_CPORT_RECORD_LEN);

    if (build->catalog_first || build->catalog_only) {
        rt_cport_append_text(plain, "C901SMP     FORMATS                         OC0  2         MAX LRECL =152");
        rt_cport_append_text(plain, "OBJECT CONTROL AGEGRP                           FORMAT                         1");
        /* looks like a dataset member, but is the payload of a span */
        memset(data, ' ', 120);
        memcpy(data, "D901SMP     FAKE", 16);
        rt_cport_append_span(plain, 3, data, 120);
        rt_cport_append_text(plain, "End of Object");
    }

    if (!build->catalog_only) {
        /* numerics first, then strings, as SAS stores them */
        for (j=0; j<file->columns_count; j++) {
            if (file->columns[j].type != READSTAT_TYPE_STRING) {
                offsets[j] = row_length;
                row_length += file->columns[j].width;
            }
        }
        for (j=0; j<file->columns_count; j++) {
            if (file->columns[j].type == READSTAT_TYPE_STRING) {
                offsets[j] = row_length;
                row_length += file->columns[j].width;
            }
        }
        row_length = (row_length + 7) / 8 * 8;

        char member[256];
        snprintf(member, sizeof(member), "D901SMP     %-32sVC%-5dRC%-12ldRL%-12lu1",
                file->table_name, file->columns_count, file->rows, (unsigned long)row_length);
        rt_cport_append_text(plain, member);

        size_t label_len = strlen(file->label);
        char label_len_text[32];
        snprintf(label_len_text, sizeof(label_len_text), "%-3lu", (unsigned long)label_len);
        memset(record, ' ', RT_CPORT_RECORD_LEN);
        record[9] = 'S';
        record[11] = '0';
        record[14] = '0';
        memcpy(&record[17], label_len_text, 3);
        memcpy(&record[20], "NO", 2);
        record[28] = '0';
        record[40] = '1';
        memcpy(&record[64], file->sas_encoding, strlen(file->sas_encoding));
        memset(&record[72], '\0', 4);
        rt_cport_append(plain, record, RT_CPORT_RECORD_LEN);
        rt_cport_append_text(plain, "");
        rt_cport_append_text(plain, "");
        for (i=0; i<label_len; i+=RT_CPORT_RECORD_LEN) {
            rt_cport_append_record(plain, &file->label[i],
                    label_len - i < RT_CPORT_RECORD_LEN ? label_len - i : RT_CPORT_RECORD_LEN, ' ');
        }

        memset(data, '\0', 40);
        rt_cport_append_span(plain, -7, data, 40);
        if (build->extra_spans) {
            memset(data, '\0', 46);
            memcpy(data, "\0\002id", 4);
            rt_cport_append_span(plain, -2, data, 46);
        }
        for (j=0; j<file->columns_count; j++) {
            len = rt_cport_variable(data, &file->columns[j], j + 1, offsets[j], build->bad_name_length && j == 0);
            rt_cport_append_span(plain, -1, data, len);
        }
        if (build->extra_spans) {
            memset(data, ' ', 8);
            memset(&data[8], '\0', 20);
            rt_cport_append_span(plain, -3, data, 28);
        } else {
            memset(data, '\0', 20);
            rt_cport_append_span(plain, -3, data, 20);
        }

        for (i=0; i<file->rows; i++) {
            memset(data, 'Z', row_length);  /* padding bytes hold stale data in real files */
            for (j=0; j<file->columns_count; j++) {
                const rt_cport_column_t *column = &file->columns[j];
                const rt_cport_value_t *value = &column->values[i];
                char *field = &data[offsets[j]];
                if (column->type == READSTAT_TYPE_STRING) {
                    const char *bytes = value->raw ? value->raw : value->s;
                    memset(field, ' ', column->width);
                    memcpy(field, bytes, strlen(bytes));
                } else if (value->missing) {
                    memset(field, '\0', column->width);
                    field[0] = value->missing;
                } else {
                    char ibm[8];
                    cnxptiee(&value->d, CN_TYPE_NATIVE, ibm, CN_TYPE_XPORT);
                    memcpy(field, ibm, column->width);
                }
            }
            rt_cport_append_span(plain, 0, data, row_length);
        }
        rt_cport_append_text(plain, "End of Data");
    }

    buffer_reset(buffer);
    if (build->compress) {
        rt_cport_compress(buffer, plain, build->compress == 2);
    } else {
        rt_cport_append(buffer, plain->bytes, plain->used);
    }
    buffer_free(plain);
}

int test_xport_cport(void) {
    rt_buffer_t *buffer = buffer_init();
    long limits[][2] = { { 0, 0 }, { 1, 1 }, { 3, 4 }, { 20, 0 } };
    struct {
        const char            *resource_name;
        const rt_cport_file_t *file;
    } resources[] = {
        { "cport_basic_win94.xpt", &_cport_basic_win94 },
        { "cport_basic_viya_nocompress.xpt", &_cport_basic_viya },
        { "cport_encoding_viya.xpt", &_cport_encoding_viya }
    };
    rt_cport_build_t builds[] = {
        { .compress = 0 },
        { .compress = 1 },
        { .compress = 2 },
        { .compress = 1, .catalog_first = 1 },
        { .compress = 0, .extra_spans = 1 },
        { .compress = 2, .catalog_first = 1, .extra_spans = 1 }
    };
    rt_cport_file_t unknown_encoding = _cport_built;
    unknown_encoding.sas_encoding = "xyz1";
    char test_name[128];
    int failed = 0;
    size_t i, j, cut;

    /* Files written by SAS */
    for (i=0; i<sizeof(resources)/sizeof(resources[0]); i++) {
        readstat_error_t error = buffer_read_from_resource(buffer, (char *)resources[i].resource_name);
        if (error != READSTAT_OK) {
            printf("CPORT test: cannot read resource %s: %s\n", resources[i].resource_name,
                    readstat_error_message(error));
            failed = 1;
            continue;
        }
        for (j=0; j<sizeof(limits)/sizeof(limits[0]); j++) {
            failed |= rt_cport_check(buffer, resources[i].file, resources[i].resource_name,
                    limits[j][0], limits[j][1]);
        }
    }

    /* Built in memory */
    for (i=0; i<sizeof(builds)/sizeof(builds[0]); i++) {
        rt_cport_file_t file = _cport_built;
        if (builds[i].compress)
            file.compression = READSTAT_COMPRESS_ROWS;
        snprintf(test_name, sizeof(test_name), "built (compress=%d, catalog=%d, extra spans=%d)",
                builds[i].compress, builds[i].catalog_first, builds[i].extra_spans);
        rt_cport_build(buffer, &file, &builds[i]);
        for (j=0; j<sizeof(limits)/sizeof(limits[0]); j++) {
            failed |= rt_cport_check(buffer, &file, test_name, limits[j][0], limits[j][1]);
        }
    }

    /* Errors */
    rt_cport_build(buffer, &_cport_built, &(rt_cport_build_t){ .catalog_only = 1 });
    failed |= rt_cport_expect_error(buffer, "catalog only", READSTAT_ERROR_PARSE);

    rt_cport_build(buffer, &_cport_built, &(rt_cport_build_t){ .bad_name_length = 1 });
    failed |= rt_cport_expect_error(buffer, "name longer than its descriptor", READSTAT_ERROR_PARSE);

    rt_cport_build(buffer, &unknown_encoding, &(rt_cport_build_t){ .compress = 1 });
    failed |= rt_cport_expect_error(buffer, "unknown encoding", READSTAT_ERROR_UNSUPPORTED_CHARSET);

    /* Truncated files fail cleanly; End of Data is the last record */
    for (i=0; i<2; i++) {
        rt_cport_build(buffer, &_cport_built, &(rt_cport_build_t){ .compress = (int)i * 2, .catalog_first = 1 });
        size_t used = buffer->used;
        size_t end = i ? used - RT_CPORT_RECORD_LEN : used;
        for (cut=0; cut<end; cut++) {
            rt_cport_ctx_t ctx = { .test_name = "truncated" };
            buffer->used = cut;
            if (rt_cport_parse(buffer, &ctx, 0, 0) == READSTAT_OK) {
                printf("CPORT test truncated: no error for a %s file cut after %lu of %lu bytes\n",
                        i ? "compressed" : "plain", (unsigned long)cut, (unsigned long)used);
                failed = 1;
                break;
            }
        }
    }

    buffer_free(buffer);
    return failed;
}
