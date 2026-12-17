/* Minimal portable SHA-256 implementation (FIPS 180-4) with zero external dependencies. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  data[64];
    size_t   datalen;
} Sha256Ctx;

void sha256_init(Sha256Ctx *ctx);
void sha256_update(Sha256Ctx *ctx, const uint8_t *data, size_t len);
void sha256_final(Sha256Ctx *ctx, uint8_t hash[32]);
void sha256_hex_upper(const uint8_t hash[32], char out[65]);

#ifdef __cplusplus
}
#endif
