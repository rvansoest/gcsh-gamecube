#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct { uint32_t h[8]; uint8_t buf[64]; size_t n; uint64_t len; } sha256_t;
void sha256_init(sha256_t *);
void sha256_update(sha256_t *, const void *, size_t);
void sha256_final(sha256_t *, uint8_t out[32]);
