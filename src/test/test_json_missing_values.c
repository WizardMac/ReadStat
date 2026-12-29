#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../readstat.h"
#include "../bin/extract_metadata.h"
#include "../bin/write/json/write_missing_values.h"

#define OUT_PATH "output.json_missing_values"

static void emit_missing_values(readstat_variable_t *variable, char *out, size_t out_len) {
    context ctx;
    long len;

    memset(&ctx, 0, sizeof(context));
    ctx.fp = fopen(OUT_PATH, "w+b");
    if (ctx.fp == NULL) {
        fprintf(stderr, "%s:%d could not open %s for writing\n", __FILE__, __LINE__, OUT_PATH);
        exit(EXIT_FAILURE);
    }

    add_missing_values(&ctx, variable);

    len = ftell(ctx.fp);
    if (len < 0 || (size_t)len + 1 > out_len) {
        fprintf(stderr, "%s:%d unexpected output length %ld\n", __FILE__, __LINE__, len);
        exit(EXIT_FAILURE);
    }
    rewind(ctx.fp);
    if (fread(out, 1, (size_t)len, ctx.fp) != (size_t)len) {
        fprintf(stderr, "%s:%d could not read back %s\n", __FILE__, __LINE__, OUT_PATH);
        exit(EXIT_FAILURE);
    }
    out[len] = '\0';
    fclose(ctx.fp);
    remove(OUT_PATH);
}

static void expect_output(readstat_variable_t *variable, const char *expected) {
    char out[512];
    printf("%s:%d Expecting %s ... \n", __FILE__, __LINE__, expected);
    emit_missing_values(variable, out, sizeof(out));
    if (strcmp(out, expected) != 0) {
        fprintf(stderr, "%s:%d got %s\n", __FILE__, __LINE__, out);
        exit(EXIT_FAILURE);
    }
    printf("%s:%d OK\n", __FILE__, __LINE__);
}

int main(int argc, char *argv[]) {
    readstat_variable_t variable;

    /* A string missing value carries whatever bytes the input file had in it,
     * so a double quote in one has to come back escaped rather than closing
     * the JSON string it is written into */
    memset(&variable, 0, sizeof(readstat_variable_t));
    variable.type = READSTAT_TYPE_STRING;
    snprintf(variable.name, sizeof(variable.name), "svar");
    readstat_variable_add_missing_string_value(&variable, "a\", \"b");
    expect_output(&variable,
            ", \"missing\": { \"type\": \"DISCRETE\", \"values\": [\"a\\\", \\\"b\"]} ");

    memset(&variable, 0, sizeof(readstat_variable_t));
    variable.type = READSTAT_TYPE_STRING;
    snprintf(variable.name, sizeof(variable.name), "tvar");
    readstat_variable_add_missing_string_range(&variable, "lo\"", "hi\\");
    expect_output(&variable,
            ", \"missing\": { \"type\": \"RANGE\", \"low\": \"lo\\\"\", \"high\": \"hi\\\\\"} ");

    return 0;
}
