/* Reads the input with each reader and feeds it to a writer through the same
 * callbacks as `readstat in out`. The last two bytes select the two formats,
 * so the files of the other fuzz targets work as seeds. */
#include <stdlib.h>

#include "../bin/write/mod_readstat.c"
#include "../test/test_types.h"
#include "../test/test_buffer.h"
#include "../test/test_buffer_io.h"

#include "fuzz_format.h"

#define MAX_VARS 1000
#define MAX_ROWS 1000

typedef readstat_error_t (*parse_fn)(readstat_parser_t *, const char *, void *);

static int handle_bounded_metadata(readstat_metadata_t *metadata, void *ctx) {
    /* large data sets only repeat the same code paths, slowly */
    if (readstat_get_var_count(metadata) > MAX_VARS || readstat_get_row_count(metadata) > MAX_ROWS)
        return READSTAT_HANDLER_ABORT;

    return handle_metadata(metadata, ctx);
}

int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size) {
    static const parse_fn readers[] = { readstat_parse_dta, readstat_parse_sav,
        readstat_parse_por, readstat_parse_sas7bdat, readstat_parse_xport };
    if (Size < 2)
        return 0;

    int input = Data[Size-1] % 5;
    int output = Data[Size-2] % 6;

    rt_buffer_t buffer = { .bytes = (char *)Data, .size = Size, .used = Size };
    rt_buffer_ctx_t buffer_ctx = { .buffer = &buffer };

    mod_readstat_ctx_t *mod_ctx = ctx_init("/dev/null");
    if (mod_ctx == NULL)
        return 0;

    mod_ctx->is_dta = (output == 0);
    mod_ctx->is_sav = (output == 1);
    mod_ctx->is_zsav = (output == 2);
    mod_ctx->is_por = (output == 3);
    mod_ctx->is_sas7bdat = (output == 4);
    mod_ctx->is_xport = (output == 5);

    /* Pass 1 - value labels */
    readstat_parser_t *parser = fuzzer_parser_init(Data, Size);
    readstat_set_io_ctx(parser, &buffer_ctx);
    readstat_set_metadata_handler(parser, NULL);
    readstat_set_note_handler(parser, NULL);
    readstat_set_variable_handler(parser, NULL);
    readstat_set_fweight_handler(parser, NULL);
    readstat_set_value_handler(parser, NULL);
    readstat_set_value_label_handler(parser, &handle_value_label);
    readstat_error_t error = readers[input](parser, NULL, mod_ctx);
    readstat_parser_free(parser);

    /* Pass 2 - everything else */
    if (error == READSTAT_OK) {
        buffer_ctx.pos = 0;
        parser = fuzzer_parser_init(Data, Size);
        readstat_set_io_ctx(parser, &buffer_ctx);
        readstat_set_value_label_handler(parser, NULL);
        readstat_set_metadata_handler(parser, &handle_bounded_metadata);
        readstat_set_note_handler(parser, &handle_note);
        readstat_set_variable_handler(parser, &handle_variable);
        readstat_set_fweight_handler(parser, &handle_fweight);
        readstat_set_value_handler(parser, &handle_value);
        readers[input](parser, NULL, mod_ctx);
        readstat_parser_free(parser);
    }

    finish_file(mod_ctx);
    return 0;
}
