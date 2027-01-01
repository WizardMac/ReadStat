#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../readstat.h"
#include "../bin/extract_metadata.h"
#include "../bin/read_csv/jsmn.h"
#include "../bin/read_csv/json_metadata.h"
#include "../bin/read_csv/read_module.h"
#include "../bin/read_csv/csv_metadata.h"
#include "../bin/read_csv/mod_sav.h"
#include "../bin/write/module.h"
#include "../bin/write/mod_readstat.h"

#define MAX_TOKENS 64
#define OUTPUT_FILE "tmp.test_sav_format.sav"

static int check_format(int index, readstat_variable_t *variable,
        const char *val_labels, void *ctx) {
    const char *expected = (const char *)ctx;
    const char *format = readstat_variable_get_format(variable);
    if (format == NULL || strcmp(format, expected) != 0) {
        fprintf(stderr, "%s:%d SAV file has format %s, expected %s\n", __FILE__,
                __LINE__, format ? format : "(null)", expected);
        exit(EXIT_FAILURE);
    }
    return READSTAT_HANDLER_OK;
}

/* Writes a one-value SAV file the way the readstat tool does */
static void expect_written(readstat_variable_t *variable, const char *expected) {
    readstat_metadata_t metadata = { .row_count = 1, .var_count = 1 };
    readstat_value_t value = { .type = variable->type };
    if (variable->type == READSTAT_TYPE_STRING)
        value.v.string_value = "a";

    printf("%s:%d Expecting format \"%s\" to be written as %s ... \n", __FILE__,
            __LINE__, variable->format, expected);

    void *ctx = rs_mod_readstat.init(OUTPUT_FILE);
    if (ctx == NULL)
        exit(EXIT_FAILURE);
    if (rs_mod_readstat.handle.metadata(&metadata, ctx) != READSTAT_HANDLER_OK ||
            rs_mod_readstat.handle.variable(0, variable, NULL, ctx) != READSTAT_HANDLER_OK ||
            rs_mod_readstat.handle.value(0, variable, value, ctx) != READSTAT_HANDLER_OK) {
        fprintf(stderr, "%s:%d could not write %s\n", __FILE__, __LINE__, OUTPUT_FILE);
        exit(EXIT_FAILURE);
    }
    rs_mod_readstat.finish(ctx);

    readstat_parser_t *parser = readstat_parser_init();
    readstat_set_variable_handler(parser, &check_format);
    readstat_error_t error = readstat_parse_sav(parser, OUTPUT_FILE, (void *)expected);
    readstat_parser_free(parser);
    remove(OUTPUT_FILE);
    if (error != READSTAT_OK) {
        fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, readstat_error_message(error));
        exit(EXIT_FAILURE);
    }
}

/* The "decimals" property of the JSON metadata that goes with a CSV file */
static void expect_decimals(const char *properties, const char *expected) {
    char js[256];
    jsmntok_t tokens[MAX_TOKENS];
    jsmn_parser parser;
    snprintf(js, sizeof(js), "{\"type\":\"SPSS\",\"variables\":["
            "{\"type\":\"NUMERIC\",\"name\":\"v\"%s}]}", properties);
    jsmn_init(&parser);
    if (jsmn_parse(&parser, js, strlen(js), tokens, MAX_TOKENS) < 1) {
        fprintf(stderr, "%s:%d could not parse %s\n", __FILE__, __LINE__, js);
        exit(EXIT_FAILURE);
    }

    struct json_metadata json_md = { .js = js, .tok = tokens };
    struct csv_metadata csv_md = { .json_md = &json_md };
    readstat_variable_t variable = { .name = "v" };
    rs_read_mod_sav.header(&csv_md, "v", &variable);
    expect_written(&variable, expected);
}

static void expect_format(readstat_type_t type, const char *format, const char *expected) {
    readstat_variable_t variable = { .type = type, .name = "v", .storage_width = 8 };
    snprintf(variable.format, sizeof(variable.format), "%s", format);
    expect_written(&variable, expected);
}

int main(int argc, char *argv[]) {
    expect_decimals("", "F8.0");
    expect_decimals(",\"decimals\":0", "F8.0");
    expect_decimals(",\"decimals\":5", "F8.5");
    expect_decimals(",\"decimals\":7", "F9.7");
    expect_decimals(",\"format\":\"NUMBER\",\"decimals\":16", "F18.16");

    /* Formats of other file types, or that SPSS does not allow, are dropped */
    expect_format(READSTAT_TYPE_DOUBLE, "%9.3f", "F8.2");
    expect_format(READSTAT_TYPE_DOUBLE, "BEST12.", "F8.2");
    expect_format(READSTAT_TYPE_DOUBLE, "F12.", "F8.2");
    expect_format(READSTAT_TYPE_DOUBLE, "F12.3X", "F8.2");
    expect_format(READSTAT_TYPE_DOUBLE, "F41.3", "F8.2");
    expect_format(READSTAT_TYPE_DOUBLE, "F32.17", "F8.2");
    expect_format(READSTAT_TYPE_DOUBLE, "F8.-1", "F8.2");
    expect_format(READSTAT_TYPE_DOUBLE, "F8.8", "F8.2");
    expect_format(READSTAT_TYPE_STRING, "F12.3", "A8");

    printf("%s:%d OK\n", __FILE__, __LINE__);
    return 0;
}
