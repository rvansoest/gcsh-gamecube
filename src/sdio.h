/* SD reads and writes through a 32-byte aligned buffer. The SD driver transfers whole sectors straight to and
 * from the caller's memory; with an unaligned one (a network packet, a malloc block) parts of files got corrupted. */
#ifndef SDIO_H
#define SDIO_H
#include <stdio.h>
size_t sd_fread(void *dst, size_t n, FILE *f);        /* like fread(dst, 1, n, f) */
size_t sd_fwrite(const void *src, size_t n, FILE *f); /* like fwrite(src, 1, n, f) */
#endif
