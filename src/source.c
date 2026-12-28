// SPDX-License-Identifier: AGPL-3.0-or-later
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _GNU_SOURCE
#endif

#include "source.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#ifdef __linux__
#include <sys/mount.h>
#endif
#include <unistd.h>

static int is_media_ext(const char *name, int include_srt) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    if (!strcasecmp(dot, ".mp4") || !strcasecmp(dot, ".mov") || !strcasecmp(dot, ".m4v")) return 1;
    if (include_srt && (!strcasecmp(dot, ".srt") || !strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg"))) return 1;
    return 0;
}

static int cmp_file(const void *a, const void *b) {
    const otg_file_t *x = (const otg_file_t *)a;
    const otg_file_t *y = (const otg_file_t *)b;
    if (x->mtime != y->mtime) return (y->mtime > x->mtime) ? 1 : -1;
    return strcasecmp(x->rel_path, y->rel_path);
}

int otg_source_detect(const char *media_root, const char *sdcard_dir, const char *internal_dir,
                      char *out_dir, size_t out_n) {
    out_dir[0] = '\0';
    DIR *d = opendir(media_root);
    if (!d) return 0;

    struct statvfs root_fs;
    int have_root_fs = (statvfs(media_root, &root_fs) == 0);

    struct dirent *e;
    int found = 0;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char cand[512];
        if (snprintf(cand, sizeof cand, "%s/%s", media_root, e->d_name) >= (int)sizeof cand) continue;
        if (!strcmp(cand, sdcard_dir) || !strcmp(cand, internal_dir)) continue;
        if (!strncmp(e->d_name, "sdcard", 6) || !strcmp(e->d_name, "emulated")) continue;

        struct stat st;
        if (lstat(cand, &st) < 0 || !S_ISDIR(st.st_mode)) continue;
        struct statvfs fs;
        if (statvfs(cand, &fs) < 0 || fs.f_blocks == 0) continue;
        if (have_root_fs && fs.f_fsid == root_fs.f_fsid) continue; /* unmounted empty dir */

        snprintf(out_dir, out_n, "%s", cand);
        found = 1;
        break;
    }
    closedir(d);
    return found;
}

#ifdef __linux__
static int is_sd_block_name(const char *name, int want_part) {
    if (name[0] != 's' || name[1] != 'd' || name[2] < 'a' || name[2] > 'z') return 0;
    if (!want_part) return name[3] == '\0';
    if (name[3] < '0' || name[3] > '9') return 0;
    for (int i = 4; name[i]; i++) {
        if (name[i] < '0' || name[i] > '9') return 0;
    }
    return 1;
}

static int cmp_vol_desc(const void *a, const void *b) {
    const otg_volume_t *va = (const otg_volume_t *)a;
    const otg_volume_t *vb = (const otg_volume_t *)b;
    if (va->size_bytes != vb->size_bytes) return (vb->size_bytes > va->size_bytes) ? 1 : -1;
    return strcmp(va->label, vb->label);
}

static uint64_t read_block_size(const char *name) {
    char path[96];
    snprintf(path, sizeof path, "/sys/class/block/%.31s/size", name);
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    unsigned long long sectors = 0;
    int ok = (fscanf(fp, "%llu", &sectors) == 1);
    fclose(fp);
    return ok ? (uint64_t)sectors * 512ULL : 0;
}

static int has_partition_for(char parts[][32], int n_part, const char *disk) {
    for (int i = 0; i < n_part; i++) {
        if (parts[i][0] == disk[0] && parts[i][1] == disk[1] && parts[i][2] == disk[2]) return 1;
    }
    return 0;
}

static int is_usb_block_dev(const char *name) {
    char sys_link[64], resolved[PATH_MAX];
    snprintf(sys_link, sizeof sys_link, "/sys/class/block/%.31s", name);
    if (!realpath(sys_link, resolved)) return 0;
    return strstr(resolved, "/usb") != NULL;
}

static int is_dev_mounted(const char *dev_path) {
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) return 0;
    char line[512];
    size_t dl = strlen(dev_path);
    int mounted = 0;
    while (fgets(line, sizeof line, fp)) {
        if (!strncmp(line, dev_path, dl) && (line[dl] == ' ' || line[dl] == '\t')) {
            mounted = 1;
            break;
        }
    }
    fclose(fp);
    return mounted;
}

int otg_source_list_blocks(otg_volume_t *vols, int max_vols) {
    if (!vols || max_vols <= 0) return 0;
    static const char *const block_dir = "/dev/block";
    DIR *d = opendir(block_dir);
    if (!d) return 0;

    char parts[32][32], disks[16][32];
    int n_part = 0, n_disk = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strlen(e->d_name) >= sizeof parts[0]) continue;
        if (!is_usb_block_dev(e->d_name)) continue;
        if (is_sd_block_name(e->d_name, 1) && n_part < 32) {
            snprintf(parts[n_part++], sizeof parts[0], "%.31s", e->d_name);
        } else if (is_sd_block_name(e->d_name, 0) && n_disk < 16) {
            snprintf(disks[n_disk++], sizeof disks[0], "%.31s", e->d_name);
        }
    }
    closedir(d);

    int n = 0;
    for (int i = 0; i < n_part && n < max_vols; i++) {
        char dev[64];
        snprintf(dev, sizeof dev, "%s/%.31s", block_dir, parts[i]);
        if (is_dev_mounted(dev)) continue;
        snprintf(vols[n].label, sizeof vols[n].label, "%.31s", parts[i]);
        snprintf(vols[n].dev, sizeof vols[n].dev, "%s", dev);
        vols[n].size_bytes = read_block_size(parts[i]);
        n++;
    }
    for (int i = 0; i < n_disk && n < max_vols; i++) {
        if (has_partition_for(parts, n_part, disks[i])) continue;
        char dev[64];
        snprintf(dev, sizeof dev, "%s/%.31s", block_dir, disks[i]);
        if (is_dev_mounted(dev)) continue;
        snprintf(vols[n].label, sizeof vols[n].label, "%.31s", disks[i]);
        snprintf(vols[n].dev, sizeof vols[n].dev, "%s", dev);
        vols[n].size_bytes = read_block_size(disks[i]);
        n++;
    }
    if (n > 1) qsort(vols, (size_t)n, sizeof vols[0], cmp_vol_desc);
    return n;
}

static int try_mount_dev(const char *dev, const char *mount_dir, int read_write,
                         const char **out_fstype, int *out_rw) {
    static const char *const fstypes[] = { "exfat", "vfat", "msdos" };
    unsigned long base_flags = MS_NOATIME | MS_NODEV | MS_NOSUID | MS_NOEXEC;
    for (size_t i = 0; i < sizeof fstypes / sizeof fstypes[0]; i++) {
        if (read_write) {
            if (mount(dev, mount_dir, fstypes[i], base_flags, NULL) == 0) {
                if (out_fstype) *out_fstype = fstypes[i];
                if (out_rw) *out_rw = 1;
                return 1;
            }
        }
        if (mount(dev, mount_dir, fstypes[i], base_flags | MS_RDONLY, NULL) == 0) {
            if (out_fstype) *out_fstype = fstypes[i];
            if (out_rw) *out_rw = 0;
            return 1;
        }
    }
    return 0;
}

int otg_source_mount_dev(const char *dev_path, const char *mount_dir, int read_write,
                         char *out_dir, size_t out_n,
                         char *out_fs, size_t fs_n,
                         int *out_rw) {
    if (out_dir && out_n) out_dir[0] = '\0';
    if (out_fs && fs_n) out_fs[0] = '\0';
    if (out_rw) *out_rw = 0;
    if (!dev_path || !*dev_path || !mount_dir || !*mount_dir) return 0;

    (void)mkdir(mount_dir, 0755);
    (void)umount2(mount_dir, MNT_DETACH);

    const char *fstype = NULL;
    int rw = 0;
    if (!try_mount_dev(dev_path, mount_dir, read_write, &fstype, &rw)) return 0;
    if (out_dir && out_n) snprintf(out_dir, out_n, "%s", mount_dir);
    if (out_fs && fs_n && fstype) snprintf(out_fs, fs_n, "%s", fstype);
    if (out_rw) *out_rw = rw;
    return 1;
}

int otg_source_mount_block(const char *mount_dir, int read_write,
                           char *out_dir, size_t out_n,
                           char *out_dev, size_t dev_n,
                           char *out_fs, size_t fs_n,
                           int *out_rw) {
    if (out_dir && out_n) out_dir[0] = '\0';
    if (out_dev && dev_n) out_dev[0] = '\0';
    if (out_fs && fs_n) out_fs[0] = '\0';
    if (out_rw) *out_rw = 0;
    if (!mount_dir || !*mount_dir) return 0;

    otg_volume_t vols[32];
    int n = otg_source_list_blocks(vols, 32);
    for (int i = 0; i < n; i++) {
        if (otg_source_mount_dev(vols[i].dev, mount_dir, read_write,
                                 out_dir, out_n, out_fs, fs_n, out_rw)) {
            if (out_dev && dev_n) snprintf(out_dev, dev_n, "%s", vols[i].dev);
            return 1;
        }
    }
    return 0;
}

void otg_source_unmount(const char *mount_dir) {
    if (!mount_dir || !*mount_dir) return;
    sync();
    (void)umount2(mount_dir, MNT_DETACH);
}

static void sanitize_label(const char *in, char *out, size_t out_n) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < out_n && j < 48; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == '\r' || c == '\n') break;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out[j++] = (char)c;
        } else if (c == ' ' || c == '.') {
            if (j > 0 && out[j - 1] != '_') out[j++] = '_';
        }
    }
    while (j > 0 && (out[j - 1] == '_' || out[j - 1] == '-')) j--;
    out[j] = '\0';
}

int otg_block_usb_label(const char *dev_path, char *out, size_t out_n) {
    if (!out || out_n == 0) return 0;
    out[0] = '\0';
    if (!dev_path || !*dev_path) return 0;

    const char *base = strrchr(dev_path, '/');
    base = base ? base + 1 : dev_path;
    if (!*base || strlen(base) > 31) return 0;

    char sys_link[64], cur[PATH_MAX];
    snprintf(sys_link, sizeof sys_link, "/sys/class/block/%.31s", base);
    if (!realpath(sys_link, cur)) return 0;

    /* Walk up sysfs from the block device to find the USB device's "product" file. */
    for (int depth = 0; depth < 10; depth++) {
        char prod_path[PATH_MAX + 16];
        if (snprintf(prod_path, sizeof prod_path, "%s/product", cur) < (int)sizeof prod_path) {
            FILE *fp = fopen(prod_path, "r");
            if (fp) {
                char buf[96];
                size_t r = fread(buf, 1, sizeof buf - 1, fp);
                fclose(fp);
                buf[r] = '\0';
                sanitize_label(buf, out, out_n);
                if (out[0]) return 1;
            }
        }
        char *sl = strrchr(cur, '/');
        if (!sl || sl == cur) break;
        *sl = '\0';
    }
    return 0;
}
#else
int otg_source_list_blocks(otg_volume_t *vols, int max_vols) {
    (void)vols; (void)max_vols;
    return 0;
}

int otg_source_mount_dev(const char *dev_path, const char *mount_dir, int read_write,
                         char *out_dir, size_t out_n,
                         char *out_fs, size_t fs_n,
                         int *out_rw) {
    (void)dev_path; (void)mount_dir; (void)read_write;
    if (out_dir && out_n) out_dir[0] = '\0';
    if (out_fs && fs_n) out_fs[0] = '\0';
    if (out_rw) *out_rw = 0;
    return 0;
}

int otg_source_mount_block(const char *mount_dir, int read_write,
                           char *out_dir, size_t out_n,
                           char *out_dev, size_t dev_n,
                           char *out_fs, size_t fs_n,
                           int *out_rw) {
    (void)mount_dir; (void)read_write;
    if (out_dir && out_n) out_dir[0] = '\0';
    if (out_dev && dev_n) out_dev[0] = '\0';
    if (out_fs && fs_n) out_fs[0] = '\0';
    if (out_rw) *out_rw = 0;
    return 0;
}

void otg_source_unmount(const char *mount_dir) {
    (void)mount_dir;
}

int otg_block_usb_label(const char *dev_path, char *out, size_t out_n) {
    (void)dev_path;
    if (out && out_n) out[0] = '\0';
    return 0;
}
#endif

static void scan_dir(const char *base, const char *rel, int depth, int include_srt,
                     otg_file_t *files, int *count, int max_files, int *truncated) {
    if (depth > 3) return;
    char full[768];
    if (!rel[0]) snprintf(full, sizeof full, "%s", base);
    else if (snprintf(full, sizeof full, "%s/%s", base, rel) >= (int)sizeof full) return;

    DIR *d = opendir(full);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char child_rel[320], child_abs[768];
        if (!rel[0]) {
            if (snprintf(child_rel, sizeof child_rel, "%s", e->d_name) >= (int)sizeof child_rel) continue;
        } else {
            if (snprintf(child_rel, sizeof child_rel, "%s/%s", rel, e->d_name) >= (int)sizeof child_rel) continue;
        }
        if (snprintf(child_abs, sizeof child_abs, "%s/%s", base, child_rel) >= (int)sizeof child_abs) continue;

        struct stat st;
        if (lstat(child_abs, &st) < 0) continue; /* skip symlinks or unreadable */
        if (S_ISDIR(st.st_mode)) {
            scan_dir(base, child_rel, depth + 1, include_srt, files, count, max_files, truncated);
        } else if (S_ISREG(st.st_mode) && is_media_ext(e->d_name, include_srt)) {
            if (*count >= max_files) {
                if (truncated) *truncated = 1;
                break;
            }
            otg_file_t *f = &files[(*count)++];
            memset(f, 0, sizeof *f);
            snprintf(f->rel_path, sizeof f->rel_path, "%s", child_rel);
            snprintf(f->abs_path, sizeof f->abs_path, "%s", child_abs);
            snprintf(f->name, sizeof f->name, "%s", e->d_name);
            f->size = (uint64_t)st.st_size;
            f->mtime = st.st_mtime;
        }
    }
    closedir(d);
}

int otg_source_scan(const char *source_dir, int include_srt, otg_file_t *files, int max_files,
                    int *out_truncated) {
    char dcim[768];
    struct stat st;
    const char *base = source_dir;
    if (snprintf(dcim, sizeof dcim, "%s/DCIM", source_dir) < (int)sizeof dcim &&
        stat(dcim, &st) == 0 && S_ISDIR(st.st_mode)) {
        base = dcim;
    }
    int count = 0, truncated = 0;
    scan_dir(base, "", 0, include_srt, files, &count, max_files, &truncated);
    if (out_truncated) *out_truncated = truncated;
    if (count > 1) qsort(files, (size_t)count, sizeof *files, cmp_file);
    return count;
}

void otg_disk_stats(const char *path, otg_disk_t *out) {
    memset(out, 0, sizeof *out);
    struct statvfs fs;
    if (!path || !*path || statvfs(path, &fs) < 0 || fs.f_blocks == 0) return;
    out->total_bytes = (uint64_t)fs.f_blocks * (uint64_t)fs.f_frsize;
    out->free_bytes = (uint64_t)fs.f_bavail * (uint64_t)fs.f_frsize;
    out->available = 1;
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t be64(const uint8_t *p) {
    return ((uint64_t)be32(p) << 32) | (uint64_t)be32(p + 4);
}

static int read_atom_hdr(int fd, uint64_t end, uint64_t *size, uint32_t *type, uint64_t *hdr_len) {
    uint8_t h[8];
    off_t pos = lseek(fd, 0, SEEK_CUR);
    if (pos < 0 || (uint64_t)pos + 8 > end) return 0;
    if (read(fd, h, 8) != 8) return 0;
    *size = be32(h);
    *type = be32(h + 4);
    *hdr_len = 8;
    if (*size == 1) {
        uint8_t ext[8];
        if ((uint64_t)pos + 16 > end || read(fd, ext, 8) != 8) return 0;
        *size = be64(ext);
        *hdr_len = 16;
    } else if (*size == 0) {
        *size = end - (uint64_t)pos;
    }
    return *size >= *hdr_len && (uint64_t)pos + *size <= end;
}

static void parse_moov(int fd, uint64_t moov_end, otg_media_info_t *out, int depth) {
    if (depth > 4) return;
    for (int iter = 0; iter < 64; iter++) {
        off_t start = lseek(fd, 0, SEEK_CUR);
        uint64_t sz = 0, hl = 0;
        uint32_t ty = 0;
        if (!read_atom_hdr(fd, moov_end, &sz, &ty, &hl)) break;
        uint64_t next = (uint64_t)start + sz;

        if (ty == 0x6d766864u) { /* 'mvhd' */
            uint8_t buf[32];
            if (sz - hl >= 20 && read(fd, buf, sz - hl >= 32 ? 32 : 20) >= 20) {
                if (buf[0] == 1 && sz - hl >= 32) {
                    uint32_t ts = be32(buf + 20);
                    uint64_t dur = be64(buf + 24);
                    if (ts > 0) { out->duration_s = (double)dur / (double)ts; out->ok = 1; }
                } else if (buf[0] == 0) {
                    uint32_t ts = be32(buf + 12);
                    uint32_t dur = be32(buf + 16);
                    if (ts > 0) { out->duration_s = (double)dur / (double)ts; out->ok = 1; }
                }
            }
        } else if (ty == 0x7472616bu) { /* 'trak' */
            parse_moov(fd, next, out, depth + 1);
        } else if (ty == 0x746b6864u) { /* 'tkhd' */
            uint8_t buf[96];
            size_t want = sz - hl > sizeof buf ? sizeof buf : (size_t)(sz - hl);
            if (want >= 84 && read(fd, buf, want) == (ssize_t)want) {
                size_t off = (buf[0] == 1) ? 88 : 76;
                if (off + 8 <= want) {
                    int w = (int)(be32(buf + off) >> 16);
                    int h = (int)(be32(buf + off + 4) >> 16);
                    if (w > 0 && h > 0 && w >= out->width) {
                        out->width = w;
                        out->height = h;
                        out->ok = 1;
                    }
                }
            }
        }
        if (lseek(fd, (off_t)next, SEEK_SET) < 0) break;
    }
}

void otg_mp4_probe(const char *path, otg_media_info_t *out) {
    memset(out, 0, sizeof *out);
    const char *dot = strrchr(path, '.');
    if (!dot || (strcasecmp(dot, ".mp4") && strcasecmp(dot, ".mov") && strcasecmp(dot, ".m4v"))) return;

    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 16) {
        uint64_t end = (uint64_t)st.st_size;
        for (int i = 0; i < 64; i++) {
            off_t pos = lseek(fd, 0, SEEK_CUR);
            uint64_t sz = 0, hl = 0;
            uint32_t ty = 0;
            if (!read_atom_hdr(fd, end, &sz, &ty, &hl)) break;
            if (ty == 0x6d6f6f76u) { /* 'moov' */
                parse_moov(fd, (uint64_t)pos + sz, out, 0);
                break;
            }
            if (lseek(fd, (off_t)((uint64_t)pos + sz), SEEK_SET) < 0) break;
        }
    }
    close(fd);
}

void otg_fmt_bytes(uint64_t bytes, char *out, size_t n) {
    static const char *const u[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    if (i == 0) snprintf(out, n, "%llu B", (unsigned long long)bytes);
    else snprintf(out, n, "%.1f %s", v, u[i]);
}

void otg_fmt_duration(double secs, char *out, size_t n) {
    if (secs <= 0.0) { snprintf(out, n, "—"); return; }
    long total = (long)(secs + 0.5);
    long h = total / 3600, m = (total % 3600) / 60, s = total % 60;
    if (h > 0) snprintf(out, n, "%ld:%02ld:%02ld", h, m, s);
    else snprintf(out, n, "%02ld:%02ld", m, s);
}
