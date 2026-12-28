// SPDX-License-Identifier: AGPL-3.0-or-later
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _GNU_SOURCE
#endif

#include "copy.h"
#include "sha256.h"
#include "tg_field_backup_contract.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int mkdir_p(const char *path) {
    char tmp[768];
    if (snprintf(tmp, sizeof tmp, "%s", path) >= (int)sizeof tmp) return -1;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) < 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    return (mkdir(tmp, 0755) == 0 || errno == EEXIST) ? 0 : -1;
}

static int file_exists_same_size(const char *path, uint64_t size) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size == size;
}

static int copy_one(const otg_file_t *f, const char *dest_path, int verify_sha256,
                    uint64_t *done_bytes, uint64_t total_bytes, int idx, int count,
                    otg_progress_cb cb, void *ctx, int *cancelled, char *err, size_t err_n) {
    otg_disk_t dk;
    char parent[1100];
    snprintf(parent, sizeof parent, "%s", dest_path);
    char *sl = strrchr(parent, '/');
    if (sl) *sl = '\0';
    otg_disk_stats(parent, &dk);
    if (dk.available && dk.free_bytes < f->size + (uint64_t)TG_FIELD_BACKUP_MIN_FREE_BYTES) {
        snprintf(err, err_n, "Not enough space on SD card");
        return -1;
    }

    char part_path[1120];
    if (snprintf(part_path, sizeof part_path, "%s.partial", dest_path) >= (int)sizeof part_path) {
        snprintf(err, err_n, "Destination path too long");
        return -1;
    }

    int in_fd = open(f->abs_path, O_RDONLY);
    if (in_fd < 0) {
        snprintf(err, err_n, "Cannot read %.180s: %.64s", f->name, strerror(errno));
        return -1;
    }
    int out_fd = open(part_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        snprintf(err, err_n, "Cannot write %.180s: %.64s", f->name, strerror(errno));
        close(in_fd);
        return -1;
    }

    uint8_t *buf = malloc(TG_FIELD_BACKUP_CHUNK_BYTES);
    if (!buf) {
        close(in_fd);
        close(out_fd);
        unlink(part_path);
        snprintf(err, err_n, "Out of memory");
        return -1;
    }

    otg_sha256_t src_sha;
    if (verify_sha256) otg_sha256_init(&src_sha);

    uint64_t written = 0;
    int ok = 1;
    while (written < f->size) {
        ssize_t r = read(in_fd, buf, TG_FIELD_BACKUP_CHUNK_BYTES);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            snprintf(err, err_n, "Read failed on %.180s", f->name);
            ok = 0;
            break;
        }
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(out_fd, buf + off, (size_t)r - off);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) {
                snprintf(err, err_n, "Write failed: %s", strerror(errno));
                ok = 0;
                break;
            }
            off += (size_t)w;
        }
        if (!ok) break;
        if (verify_sha256) otg_sha256_update(&src_sha, buf, (size_t)r);
        written += (uint64_t)r;
        *done_bytes += (uint64_t)r;

        if (cb) {
            otg_progress_t p = {
                .file_idx = idx,
                .file_count = count,
                .done_bytes = *done_bytes,
                .total_bytes = total_bytes,
                .current_name = f->name
            };
            if (cb(&p, ctx)) {
                *cancelled = 1;
                ok = 0;
                break;
            }
        }
    }
    free(buf);
    close(in_fd);

    if (ok && fsync(out_fd) < 0) {
        snprintf(err, err_n, "fsync failed: %s", strerror(errno));
        ok = 0;
    }
    if (close(out_fd) < 0 && ok) {
        snprintf(err, err_n, "close failed: %s", strerror(errno));
        ok = 0;
    }

    if (ok && written != f->size) {
        snprintf(err, err_n, "Size mismatch on %.180s", f->name);
        ok = 0;
    }

    if (ok && verify_sha256) {
        uint8_t sd[32];
        char src_hex[65], dst_hex[65];
        otg_sha256_final(&src_sha, sd);
        otg_sha256_hex(sd, src_hex);
        if (otg_sha256_file(part_path, dst_hex) < 0 || strcmp(src_hex, dst_hex) != 0) {
            snprintf(err, err_n, "SHA-256 mismatch on %.180s", f->name);
            ok = 0;
        }
    }

    if (!ok) {
        unlink(part_path);
        return -1;
    }

    if (rename(part_path, dest_path) < 0) {
        unlink(part_path);
        snprintf(err, err_n, "Rename failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

int otg_copy_batch(otg_file_t *files, int n, int *verified_flags,
                   const char *dest_dir, int naming_mode, int verify_sha256,
                   otg_manifest_t *manifest, const char *manifest_path,
                   otg_progress_cb cb, void *ctx,
                   otg_copy_result_t *res) {
    memset(res, 0, sizeof *res);
    if (verified_flags) memset(verified_flags, 0, (size_t)n * sizeof(int));

    if (mkdir_p(dest_dir) < 0) {
        snprintf(res->error, sizeof res->error, "Cannot create %.180s: %.64s", dest_dir, strerror(errno));
        return -1;
    }

    uint64_t total_bytes = 0;
    int total_count = 0;
    for (int i = 0; i < n; i++) {
        if (files[i].selected) {
            total_bytes += files[i].size;
            total_count++;
        }
    }
    if (total_count == 0) return 0;

    uint64_t done_bytes = 0;
    int idx = 0;
    for (int i = 0; i < n; i++) {
        if (!files[i].selected) continue;
        idx++;

        char dest_name[320], dest_path[1100];
        otg_dest_filename(&files[i], naming_mode, dest_name, sizeof dest_name);
        if (snprintf(dest_path, sizeof dest_path, "%s/%s", dest_dir, dest_name) >= (int)sizeof dest_path) {
            res->failed++;
            snprintf(res->error, sizeof res->error, "Destination path too long");
            continue;
        }

        if (file_exists_same_size(dest_path, files[i].size)) {
            res->skipped++;
            done_bytes += files[i].size;
            files[i].backed_up = 1;
            int content_ok = 0;
            if (verify_sha256) {
                char src_hex[65], dst_hex[65];
                if (otg_sha256_file(files[i].abs_path, src_hex) == 0 &&
                    otg_sha256_file(dest_path, dst_hex) == 0 &&
                    strcmp(src_hex, dst_hex) == 0) {
                    content_ok = 1;
                }
            }
            if (verified_flags) verified_flags[i] = content_ok;
            if (manifest) otg_manifest_mark(manifest, &files[i]);
            continue;
        }

        if (copy_one(&files[i], dest_path, verify_sha256, &done_bytes, total_bytes,
                     idx, total_count, cb, ctx, &res->cancelled,
                     res->error, sizeof res->error) == 0) {
            res->copied++;
            res->bytes_copied += files[i].size;
            files[i].backed_up = 1;
            if (verified_flags) verified_flags[i] = 1;
            if (manifest) {
                otg_manifest_mark(manifest, &files[i]);
                if (manifest_path) (void)otg_manifest_save(manifest, manifest_path);
            }
        } else {
            if (res->cancelled) break;
            res->failed++;
            break;
        }
    }
    if (manifest && manifest_path) (void)otg_manifest_save(manifest, manifest_path);
    return res->failed ? -1 : 0;
}

int otg_delete_verified(const otg_file_t *files, const int *verified_flags, int n) {
    if (!verified_flags) return 0;
    int deleted = 0;
    for (int i = 0; i < n; i++) {
        if (verified_flags[i] && unlink(files[i].abs_path) == 0) deleted++;
    }
    return deleted;
}
