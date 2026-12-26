// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef OTG_BACKUP_COPY_H
#define OTG_BACKUP_COPY_H

#include "manifest.h"
#include "source.h"

#include <stdint.h>

typedef struct {
    int copied;
    int skipped;
    int failed;
    int cancelled;
    uint64_t bytes_copied;
    char error[192];
} otg_copy_result_t;

typedef struct {
    int file_idx;
    int file_count;
    uint64_t done_bytes;
    uint64_t total_bytes;
    const char *current_name;
} otg_progress_t;

/* Return non-zero from should_cancel to abort copy cleanly. */
typedef int (*otg_progress_cb)(const otg_progress_t *p, void *ctx);

/* Copy selected files from `files[0..n-1]` into `dest_dir`, verifying by size or SHA-256.
 * Marks verified files in `manifest` and saves `manifest_path`.
 * Records verified source paths (indices) in `verified_flags[i] = 1` if non-NULL. */
int otg_copy_batch(otg_file_t *files, int n, int *verified_flags,
                   const char *dest_dir, int naming_mode, int verify_sha256,
                   otg_manifest_t *manifest, const char *manifest_path,
                   otg_progress_cb cb, void *ctx,
                   otg_copy_result_t *res);

/* Delete only source files marked verified_flags[i] == 1. Returns number deleted. */
int otg_delete_verified(const otg_file_t *files, const int *verified_flags, int n);

#endif
