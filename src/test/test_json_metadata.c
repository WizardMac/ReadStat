#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bin/read_csv/jsmn.h"
#include "../bin/read_csv/json_metadata.h"

#define MAX_TOKENS 64

static jsmntok_t _tokens[MAX_TOKENS];
static int _token_count;

static jsmntok_t *parse(const char *js) {
    jsmn_parser parser;
    jsmn_init(&parser);
    _token_count = jsmn_parse(&parser, js, strlen(js), _tokens, MAX_TOKENS);
    if (_token_count < 1) {
        fprintf(stderr, "%s:%d jsmn_parse(%s) returned %d\n", __FILE__, __LINE__,
                js, _token_count);
        exit(EXIT_FAILURE);
    }
    return _tokens;
}

/* find_object_property() returns the token holding the property's value, so
 * whatever it hands back has to be a token jsmn parsed. */
static void check_in_range(const char *js, const char *propname, jsmntok_t *tok) {
    if (tok == NULL)
        return;
    if (tok < _tokens || tok >= _tokens + _token_count) {
        fprintf(stderr, "%s:%d %s in %s resolved to token %ld of %d\n", __FILE__,
                __LINE__, propname, js, (long)(tok - _tokens), _token_count);
        exit(EXIT_FAILURE);
    }
}

static void expect_missing(const char *js, const char *propname) {
    jsmntok_t *root = parse(js);
    jsmntok_t *tok = find_object_property(js, root, propname);
    printf("%s:%d Expecting no %s property in %s ... \n", __FILE__, __LINE__,
            propname, js);
    check_in_range(js, propname, tok);
    if (tok != NULL) {
        fprintf(stderr, "%s:%d found %s in %s, expected none\n", __FILE__,
                __LINE__, propname, js);
        exit(EXIT_FAILURE);
    }
}

static void expect_value(const char *js, const char *propname, const char *value) {
    jsmntok_t *root = parse(js);
    jsmntok_t *tok = find_object_property(js, root, propname);
    printf("%s:%d Expecting %s of %s to be %s ... \n", __FILE__, __LINE__,
            propname, js, value);
    check_in_range(js, propname, tok);
    if (tok == NULL) {
        fprintf(stderr, "%s:%d %s not found in %s\n", __FILE__, __LINE__,
                propname, js);
        exit(EXIT_FAILURE);
    }
    if ((size_t)(tok->end - tok->start) != strlen(value) ||
            0 != strncmp(js + tok->start, value, strlen(value))) {
        fprintf(stderr, "%s:%d %s in %s is %.*s, expected %s\n", __FILE__,
                __LINE__, propname, js, tok->end - tok->start, js + tok->start,
                value);
        exit(EXIT_FAILURE);
    }
}

/* A key without a value, which jsmn accepts outside strict mode, used to
 * resolve to the token just past the ones jsmn parsed. */
static void test_valueless_key(void) {
    expect_missing("{\"missing\"}", "missing");
    expect_missing("{\"name\":\"v\",\"missing\"}", "missing");
    expect_missing("{\"variables\":[{\"name\":\"v\"}],\"missing\"}", "missing");
}

/* Array elements have no value either, and read_csv looks properties up in
 * whatever the metadata puts under "missing". */
static void test_array_element(void) {
    const char *js = "{\"missing\":[\"values\"]}";
    jsmntok_t *root = parse(js);
    jsmntok_t *missing = find_object_property(js, root, "missing");
    printf("%s:%d Expecting no values property in %s ... \n", __FILE__, __LINE__, js);
    check_in_range(js, "missing", missing);
    if (missing == NULL || missing->type != JSMN_ARRAY) {
        fprintf(stderr, "%s:%d missing array not found in %s\n", __FILE__,
                __LINE__, js);
        exit(EXIT_FAILURE);
    }
    jsmntok_t *values = find_object_property(js, missing, "values");
    check_in_range(js, "values", values);
    if (values != NULL) {
        fprintf(stderr, "%s:%d found values in %s, expected none\n", __FILE__,
                __LINE__, js);
        exit(EXIT_FAILURE);
    }
}

static void test_well_formed_metadata(void) {
    expect_value("{\"type\":\"SPSS\",\"separator\":\",\"}", "type", "SPSS");
    expect_value("{\"name\":\"v\",\"decimals\":2}", "decimals", "2");
    expect_value("{\"variables\":[{\"name\":\"v\"}],\"type\":\"STATA\"}", "type", "STATA");
}

int main(int argc, char *argv[]) {
    test_valueless_key();
    test_array_element();
    test_well_formed_metadata();
    printf("%s:%d OK\n", __FILE__, __LINE__);
    return 0;
}
