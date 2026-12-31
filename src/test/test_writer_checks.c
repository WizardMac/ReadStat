/* Calls that used to crash a writer and now return an error or succeed */
#include <stdio.h>
#include <stdlib.h>

#include "../readstat.h"

typedef readstat_error_t (*begin_fn)(readstat_writer_t *, void *, long);

static const struct {
    const char *name;
    begin_fn begin;
} formats[] = {
    { "dta", &readstat_begin_writing_dta },
    { "sav", &readstat_begin_writing_sav },
    { "por", &readstat_begin_writing_por },
    { "sas7bdat", &readstat_begin_writing_sas7bdat },
    { "xport", &readstat_begin_writing_xport }
};

static int failures;

static void check(const char *format, const char *what, int ok) {
    if (!ok) {
        fprintf(stderr, "FAIL %s: %s\n", format, what);
        failures++;
    }
}

static ssize_t discard(const void *bytes, size_t len, void *ctx) {
    return len;
}

static ssize_t count(const void *bytes, size_t len, void *ctx) {
    *(size_t *)ctx += len;
    return len;
}

/* bytes written when the only row is begun `times` times */
static size_t file_size(begin_fn begin, int times) {
    size_t size = 0;
    readstat_writer_t *writer = readstat_writer_init();
    readstat_set_data_writer(writer, &count);
    readstat_variable_t *variable = readstat_add_variable(writer, "X", READSTAT_TYPE_DOUBLE, 0);
    if (begin(writer, &size, 1) != READSTAT_OK)
        times = 0;
    while (times-- > 0)
        readstat_begin_row(writer);
    readstat_insert_double_value(writer, variable, 1.0);
    readstat_end_row(writer);
    readstat_end_writing(writer);
    readstat_writer_free(writer);
    return size;
}

/* a full disk */
static ssize_t fail(const void *bytes, size_t len, void *ctx) {
    return 0;
}

static readstat_writer_t *new_writer(void) {
    readstat_writer_t *writer = readstat_writer_init();
    readstat_set_data_writer(writer, &discard);
    return writer;
}

int main(void) {
    int i;
    for (i=0; i<sizeof(formats)/sizeof(formats[0]); i++) {
        const char *format = formats[i].name;
        readstat_writer_t *writer;
        readstat_variable_t *variable;
        readstat_error_t error;

        /* a variable with an empty name */
        writer = new_writer();
        readstat_add_variable(writer, "", READSTAT_TYPE_DOUBLE, 0);
        readstat_add_variable(writer, "X", READSTAT_TYPE_DOUBLE, 0);
        error = formats[i].begin(writer, NULL, 1);
        if (error == READSTAT_OK)
            error = readstat_begin_row(writer);
        check(format, "empty variable name is refused", error != READSTAT_OK);
        readstat_writer_free(writer);

        check(format, "beginning the first row twice writes the headers once",
                file_size(formats[i].begin, 2) == file_size(formats[i].begin, 1));

        /* the headers cannot be written, and the caller carries on */
        writer = new_writer();
        readstat_set_data_writer(writer, &fail);
        readstat_add_variable(writer, "X", READSTAT_TYPE_DOUBLE, 0);
        error = formats[i].begin(writer, NULL, 1);
        if (error == READSTAT_OK)
            error = readstat_begin_row(writer);
        check(format, "write error is reported", error == READSTAT_ERROR_WRITE);
        check(format, "no row after a write error", readstat_end_row(writer) != READSTAT_OK);
        readstat_writer_free(writer);

        /* a writer freed before readstat_end_writing (a leak checker sees this) */
        writer = new_writer();
        readstat_add_variable(writer, "X", READSTAT_TYPE_DOUBLE, 0);
        check(format, "begin", formats[i].begin(writer, NULL, 1) == READSTAT_OK);
        check(format, "begin row", readstat_begin_row(writer) == READSTAT_OK);
        readstat_writer_free(writer);

        /* NULL string value, and a tagged missing value in a string column */
        writer = new_writer();
        variable = readstat_add_variable(writer, "S", READSTAT_TYPE_STRING, 200);
        check(format, "begin", formats[i].begin(writer, NULL, 1) == READSTAT_OK);
        check(format, "begin row", readstat_begin_row(writer) == READSTAT_OK);
        check(format, "NULL string is accepted",
                readstat_insert_string_value(writer, variable, NULL) == READSTAT_OK);
        check(format, "tagged missing string is refused",
                readstat_insert_tagged_missing_value(writer, variable, 'a') == READSTAT_ERROR_VALUE_TYPE_MISMATCH);
        check(format, "end row", readstat_end_row(writer) == READSTAT_OK);
        check(format, "end writing", readstat_end_writing(writer) == READSTAT_OK);
        readstat_writer_free(writer);
    }

    /* a catalog writer which was also given variables */
    {
        readstat_writer_t *writer = new_writer();
        readstat_add_variable(writer, "X", READSTAT_TYPE_DOUBLE, 0);
        check("sas7bcat", "begin", readstat_begin_writing_sas7bcat(writer, NULL) == READSTAT_OK);
        check("sas7bcat", "end writing", readstat_end_writing(writer) == READSTAT_OK);
        readstat_writer_free(writer);
    }

    /* no weight variable */
    {
        readstat_writer_t *writer = new_writer();
        check("any", "NULL weight variable is accepted",
                readstat_writer_set_fweight_variable(writer, NULL) == READSTAT_OK);
        readstat_writer_free(writer);
    }

    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
