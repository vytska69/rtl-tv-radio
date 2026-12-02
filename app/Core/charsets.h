#ifndef CHARSETS_H
#define CHARSETS_H
#include <stddef.h>
/* iso_part: 1..16 for ISO-8859-x; ucs2be / utf8 select those encodings instead */
size_t charset_to_utf8(int iso_part, int ucs2be, int utf8, const unsigned char *in, size_t n, char *out, size_t osz);
#endif
