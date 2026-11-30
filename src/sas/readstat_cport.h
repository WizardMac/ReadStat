
/* SAS CPORT transport files (PROC CPORT), often named .xpt like XPORT
 * files. They are read through readstat_parse_xport(). */

#define CPORT_RECORD_LEN    80

int cport_has_signature(const char *record, size_t record_len);
readstat_error_t cport_parse(readstat_parser_t *parser, size_t file_size, void *user_ctx);
