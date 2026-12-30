/* A data writer that fails must never go unnoticed: for every format, fail each
 * of the writes in turn and expect READSTAT_ERROR_WRITE */
#include <stdio.h>
#include <string.h>

#include "../readstat.h"
#include "test_write_errors.h"

#define ROWS 2
#define LONG_STRING_WIDTH 600

typedef enum { FAIL_NEGATIVE, FAIL_SHORT } failure_t;

typedef struct sink_s {
    int       calls;
    int       fail_at; /* index of the write which fails, -1 for none */
    int       failed;
    failure_t failure;
} sink_t;

typedef struct format_s {
    const char *name;
    readstat_error_t (*begin)(readstat_writer_t *, void *, long);
    uint8_t version;
    int is_64bit;
    readstat_compress_t compression;
} format_t;

static readstat_error_t begin_catalog(readstat_writer_t *writer, void *ctx, long rows) {
    return readstat_begin_writing_sas7bcat(writer, ctx);
}

static const format_t formats[] = {
    { "dta104", &readstat_begin_writing_dta, 104, 0, READSTAT_COMPRESS_NONE },
    { "dta105", &readstat_begin_writing_dta, 105, 0, READSTAT_COMPRESS_NONE },
    { "dta108", &readstat_begin_writing_dta, 108, 0, READSTAT_COMPRESS_NONE },
    { "dta110", &readstat_begin_writing_dta, 110, 0, READSTAT_COMPRESS_NONE },
    { "dta111", &readstat_begin_writing_dta, 111, 0, READSTAT_COMPRESS_NONE },
    { "dta114", &readstat_begin_writing_dta, 114, 0, READSTAT_COMPRESS_NONE },
    { "dta117", &readstat_begin_writing_dta, 117, 0, READSTAT_COMPRESS_NONE },
    { "dta118", &readstat_begin_writing_dta, 118, 0, READSTAT_COMPRESS_NONE },
    { "sav", &readstat_begin_writing_sav, 2, 0, READSTAT_COMPRESS_NONE },
    { "sav, row compression", &readstat_begin_writing_sav, 2, 0, READSTAT_COMPRESS_ROWS },
    { "zsav", &readstat_begin_writing_sav, 3, 0, READSTAT_COMPRESS_BINARY },
    { "por", &readstat_begin_writing_por, 0, 0, READSTAT_COMPRESS_NONE },
    { "sas7bdat", &readstat_begin_writing_sas7bdat, 9, 0, READSTAT_COMPRESS_NONE },
    { "sas7bdat, 64-bit", &readstat_begin_writing_sas7bdat, 9, 1, READSTAT_COMPRESS_NONE },
    { "sas7bdat, row compression", &readstat_begin_writing_sas7bdat, 9, 0, READSTAT_COMPRESS_ROWS },
    { "sas7bcat", &begin_catalog, 9, 0, READSTAT_COMPRESS_NONE },
    { "xport5", &readstat_begin_writing_xport, 5, 0, READSTAT_COMPRESS_NONE },
    { "xport8", &readstat_begin_writing_xport, 8, 0, READSTAT_COMPRESS_NONE }
};

static ssize_t write_data(const void *bytes, size_t len, void *ctx) {
    sink_t *sink = (sink_t *)ctx;
    if (sink->calls++ != sink->fail_at)
        return len;

    if (sink->failure == FAIL_NEGATIVE) {
        sink->failed = 1;
        return -1;
    }
    if (len == 0)
        return 0;
    sink->failed = 1;
    return len - 1;
}

/* Writes a small data set and returns the first error */
static readstat_error_t write_file(const format_t *format, sink_t *sink) {
    readstat_error_t error = READSTAT_OK;
    int is_catalog = (format->begin == &begin_catalog);
    char long_string[LONG_STRING_WIDTH];
    int i;

    memset(long_string, 'a', sizeof(long_string) - 1);
    long_string[sizeof(long_string) - 1] = '\0';

    readstat_writer_t *writer = readstat_writer_init();
    readstat_set_data_writer(writer, &write_data);
    readstat_writer_set_file_label(writer, "Label");
    readstat_writer_set_compression(writer, format->compression);
    if (format->version)
        readstat_writer_set_file_format_version(writer, format->version);
    readstat_writer_set_file_format_is_64bit(writer, format->is_64bit);
    readstat_add_note(writer, "A note");

    readstat_label_set_t *label_set = readstat_add_label_set(writer, READSTAT_TYPE_DOUBLE, "LAB");
    readstat_label_double_value(label_set, 1.0, "One");

    /* a catalog holds only the label sets */
    readstat_variable_t *number = NULL, *string = NULL;
    if (!is_catalog) {
        /* DTA versions before 117, POR and XPORT 5 have shorter strings */
        int width = (format->begin == &readstat_begin_writing_dta) ? 80 :
            (format->begin == &readstat_begin_writing_por) ? 255 :
            (format->begin == &readstat_begin_writing_xport && format->version == 5) ? 200 :
            LONG_STRING_WIDTH;
        long_string[width - 1] = '\0';

        number = readstat_add_variable(writer, "NUM", READSTAT_TYPE_DOUBLE, 0);
        readstat_variable_set_label(number, "Number");
        readstat_variable_set_label_set(number, label_set);
        string = readstat_add_variable(writer, "STR", READSTAT_TYPE_STRING, width);
    }

    error = format->begin(writer, sink, ROWS);

    for (i=0; error == READSTAT_OK && !is_catalog && i<ROWS; i++) {
        if ((error = readstat_begin_row(writer)) != READSTAT_OK)
            break;
        if ((error = readstat_insert_double_value(writer, number, 1.0)) != READSTAT_OK)
            break;
        if ((error = readstat_insert_string_value(writer, string, long_string)) != READSTAT_OK)
            break;
        error = readstat_end_row(writer);
    }

    if (error == READSTAT_OK)
        error = readstat_end_writing(writer);

    readstat_writer_free(writer);

    return error;
}

int run_write_error_tests(void) {
    int failures = 0;
    int f, i;
    failure_t failure;

    for (f=0; f<sizeof(formats)/sizeof(formats[0]); f++) {
        const format_t *format = &formats[f];
        sink_t sink = { .fail_at = -1 };
        readstat_error_t error = write_file(format, &sink);
        int writes = sink.calls;

        if (error == READSTAT_ERROR_UNSUPPORTED_COMPRESSION)
            continue; /* built without zlib */

        if (error != READSTAT_OK) {
            printf("%s: cannot write the file: %s\n", format->name, readstat_error_message(error));
            failures++;
            continue;
        }

        for (failure=FAIL_NEGATIVE; failure<=FAIL_SHORT; failure++) {
            int unnoticed = 0, first = -1;
            for (i=0; i<writes; i++) {
                sink_t failing_sink = { .fail_at = i, .failure = failure };
                error = write_file(format, &failing_sink);
                if (failing_sink.failed && error != READSTAT_ERROR_WRITE) {
                    if (first == -1)
                        first = i;
                    unnoticed++;
                }
            }
            if (unnoticed) {
                printf("%s: %d of %d writes can %s without an error (first: write %d)\n",
                        format->name, unnoticed, writes,
                        failure == FAIL_NEGATIVE ? "return -1" : "fall short", first);
                failures++;
            }
        }
    }

    return failures;
}
