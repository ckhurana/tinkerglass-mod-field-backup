// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef OTG_BACKUP_SOURCE_H
#define OTG_BACKUP_SOURCE_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    char rel_path[320];  /* relative to source DCIM (or source root) */
    char abs_path[768];
    char name[256];
    uint64_t size;
    time_t mtime;
    int selected;
    int backed_up;
} otg_file_t;

typedef struct {
    uint64_t total_bytes;
    uint64_t free_bytes;
    int available;
} otg_disk_t;

typedef struct {
    int ok;
    int width;
    int height;
    double duration_s;
} otg_media_info_t;

/* Find an external USB mass-storage mount under media_root, skipping sdcard_dir/internal_dir.
 * Returns 1 if found (copied into out_dir), 0 if none connected. */
int otg_source_detect(const char *media_root, const char *sdcard_dir, const char *internal_dir,
                      char *out_dir, size_t out_n);

/* On Linux/Android where vold does not auto-mount USB mass-storage disks (e.g. DJI Goggles 3
 * with O4 Air Unit Lite enumerating as raw /dev/block/sda), mount the first removable
 * /dev/block/sd* partition or whole-disk superfloppy at mount_dir.
 * Uses MS_RDONLY when read_write is 0 (falls back to MS_RDONLY if rw fails).
 * Returns 1 on success, 0 if no mountable USB block device is present. */
int otg_source_mount_block(const char *mount_dir, int read_write,
                           char *out_dir, size_t out_n,
                           char *out_dev, size_t dev_n,
                           char *out_fs, size_t fs_n,
                           int *out_rw);

/* Detach-unmount a path previously mounted by otg_source_mount_block(). */
void otg_source_unmount(const char *mount_dir);

/* Read and sanitize the USB product string for a block device (e.g. /dev/block/sda ->
 * "O4-DKKKP6F001027Z"). Returns 1 if a non-empty name was written to out, 0 otherwise. */
int otg_block_usb_label(const char *dev_path, char *out, size_t out_n);

/* Scan source_dir (preferring source_dir/DCIM if present) for video/media files.
 * Returns number of files found (capped at max_files), or -1 on error. */
int otg_source_scan(const char *source_dir, int include_srt, otg_file_t *files, int max_files);

void otg_disk_stats(const char *path, otg_disk_t *out);

/* Lightweight MP4/MOV header probe (moov -> mvhd/tkhd) for preview details. */
void otg_mp4_probe(const char *path, otg_media_info_t *out);

void otg_fmt_bytes(uint64_t bytes, char *out, size_t n);
void otg_fmt_duration(double secs, char *out, size_t n);

#endif
