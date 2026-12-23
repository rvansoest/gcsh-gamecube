#include <stdint.h>
#include <string.h>
#include "sdio.h"

static uint8_t bounce[32768] __attribute__((aligned(32)));

size_t sd_fread(void *dst, size_t n, FILE *f) {
    size_t done = 0;
    while (done < n) {
        size_t k = n - done < sizeof bounce ? n - done : sizeof bounce, got = fread(bounce, 1, k, f);
        memcpy((uint8_t *)dst + done, bounce, got);
        done += got;
        if (got < k) break;
    }
    return done;
}

size_t sd_fwrite(const void *src, size_t n, FILE *f) {
    size_t done = 0;
    while (done < n) {
        size_t k = n - done < sizeof bounce ? n - done : sizeof bounce;
        memcpy(bounce, (const uint8_t *)src + done, k);
        size_t put = fwrite(bounce, 1, k, f);
        done += put;
        if (put < k) break;
    }
    return done;
}
