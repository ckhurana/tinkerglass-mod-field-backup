// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef OTG_BACKUP_SHA256_H
#define OTG_BACKUP_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} otg_sha256_t;

void otg_sha256_init(otg_sha256_t *ctx);
void otg_sha256_update(otg_sha256_t *ctx, const void *data, size_t len);
void otg_sha256_final(otg_sha256_t *ctx, uint8_t digest[32]);
void otg_sha256_hex(const uint8_t digest[32], char out[65]);
int otg_sha256_file(const char *path, char hex_out[65]);

#endif
