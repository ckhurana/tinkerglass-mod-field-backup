// SPDX-License-Identifier: AGPL-3.0-or-later
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _GNU_SOURCE
#endif

#include "copy.h"
#include "manifest.h"
#include "source.h"
#include "tg_contract.h"
#include "tg_field_backup_contract.h"
#include "tg_status.h"

#ifndef OTG_NO_UI
#include "tg_ui.h"
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    char dest_folder[128];
    int device_subfolder;
    int naming_mode;
    int include_srt;
    int verify_sha256;
    int confirm_delete;
} app_cfg_t;

static int kv_get(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *l = text; l && *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            size_t len = strcspn(l + kl + 1, "\r\n");
            if (len >= n) len = n - 1;
            memcpy(out, l + kl + 1, len);
            out[len] = '\0';
            return 1;
        }
        const char *nl = strchr(l, '\n');
        if (!nl) break;
        l = nl + 1;
    }
    return 0;
}

static void cfg_load(const char *path, app_cfg_t *cfg) {
    memset(cfg, 0, sizeof *cfg);
    snprintf(cfg->dest_folder, sizeof cfg->dest_folder, "%s", TG_FIELD_BACKUP_DEFAULT_DEST);
    cfg->naming_mode = OTG_NAME_ORIGINAL;
    cfg->include_srt = 1;
    cfg->verify_sha256 = 0;
    cfg->confirm_delete = 0;

    if (!path || !*path) return;
    char buf[4096];
    if (tg_status_read(path, buf, sizeof buf) < 0) return;

    char val[128];
    if (kv_get(buf, "dest_folder", val, sizeof val) && val[0] &&
        !strchr(val, '/') && !strchr(val, '\\') && strcmp(val, ".") && strcmp(val, "..")) {
        snprintf(cfg->dest_folder, sizeof cfg->dest_folder, "%s", val);
    }
    if (kv_get(buf, "device_subfolder", val, sizeof val))
        cfg->device_subfolder = (!strcmp(val, "1") || !strcmp(val, "true"));
    if (kv_get(buf, "naming", val, sizeof val)) cfg->naming_mode = otg_naming_parse(val);
    if (kv_get(buf, "include_srt", val, sizeof val))
        cfg->include_srt = (!strcmp(val, "1") || !strcmp(val, "true"));
    if (kv_get(buf, "verify", val, sizeof val))
        cfg->verify_sha256 = !strcmp(val, "SHA-256");
    if (kv_get(buf, "confirm_delete", val, sizeof val))
        cfg->confirm_delete = (!strcmp(val, "1") || !strcmp(val, "true"));
}

static void ensure_dir(const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0) return;
    mkdir(dir, 0755);
}

#ifndef OTG_NO_UI
static void write_status(const char *run_dir, const char *tone, const char *val, const char *detail) {
    if (!run_dir || !*run_dir) return;
    char path[600], buf[512];
    snprintf(path, sizeof path, "%s/status", run_dir);
    snprintf(buf, sizeof buf, "tone=%s\nvalue=%s\ndetail=%s\n", tone, val, detail);
    (void)tg_status_store(path, buf);
}
#endif

static void build_dest_dir(const char *sdcard_dir, const char *dest_folder,
                           const char *sub, char *out, size_t n) {
    if (sub && sub[0]) snprintf(out, n, "%s/DCIM/%s/%s", sdcard_dir, dest_folder, sub);
    else snprintf(out, n, "%s/DCIM/%s", sdcard_dir, dest_folder);
}

static int run_cli(const char *src_dir, const char *dest_dir, const char *data_dir,
                   const char *mode, const app_cfg_t *cfg, int do_delete) {
    otg_file_t *files = calloc(TG_FIELD_BACKUP_MAX_FILES, sizeof *files);
    int *verified = calloc(TG_FIELD_BACKUP_MAX_FILES, sizeof *verified);
    if (!files || !verified) { free(files); free(verified); return 1; }

    otg_manifest_t manifest;
    otg_manifest_init(&manifest);
    char mpath[600];
    snprintf(mpath, sizeof mpath, "%s/%s", data_dir, TG_FIELD_BACKUP_MANIFEST_FILE);
    ensure_dir(data_dir);
    (void)otg_manifest_load(&manifest, mpath);

    int truncated = 0;
    int count = otg_source_scan(src_dir, cfg->include_srt, files, TG_FIELD_BACKUP_MAX_FILES, &truncated);
    if (count < 0) {
        fprintf(stderr, "field_backup: cannot scan %s\n", src_dir);
        otg_manifest_free(&manifest); free(files); free(verified);
        return 1;
    }
    if (truncated) {
        fprintf(stderr, "field_backup: warning: scan limit reached (%d files)\n", TG_FIELD_BACKUP_MAX_FILES);
    }

    int all = (mode && !strcmp(mode, "all"));
    int selected = 0;
    for (int i = 0; i < count; i++) {
        files[i].backed_up = otg_manifest_has(&manifest, &files[i]);
        files[i].selected = all ? 1 : !files[i].backed_up;
        if (files[i].selected) selected++;
    }

    otg_copy_result_t res;
    int rc = otg_copy_batch(files, count, verified, dest_dir, cfg->naming_mode,
                            cfg->verify_sha256, &manifest, mpath, NULL, NULL, &res);

    int deleted = 0;
    if (rc == 0 && do_delete && cfg->confirm_delete) {
        deleted = otg_delete_verified(files, verified, count);
    }
    printf("scanned=%d selected=%d copied=%d skipped=%d failed=%d deleted=%d bytes=%llu\n",
           count, selected, res.copied, res.skipped, res.failed, deleted,
           (unsigned long long)res.bytes_copied);
    if (res.error[0]) fprintf(stderr, "field_backup: %s\n", res.error);

    otg_manifest_free(&manifest);
    free(files);
    free(verified);
    return rc == 0 ? 0 : 1;
}

#ifndef OTG_NO_UI

typedef struct {
    tg_ui *ui;
    const tg_ui_tab *tabs;
    int ntabs;
    const char *src_dir;
    const char *dest_dir;
    long long start_ms;
    int last_draw_ms;
    int cancelled;
} ui_prog_ctx_t;

static long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static int on_ui_progress(const otg_progress_t *p, void *arg) {
    ui_prog_ctx_t *pc = (ui_prog_ctx_t *)arg;
    int k = tg_ui_key(pc->ui, 0);
    if (k == TG_UI_BACK || k == TG_UI_EXIT) {
        pc->cancelled = 1;
        return 1;
    }
    int now = (int)(mono_ms() - pc->start_ms);
    if (now - pc->last_draw_ms < 150 && p->done_bytes < p->total_bytes) return 0;
    pc->last_draw_ms = now;

    int pct = p->total_bytes ? (int)((p->done_bytes * 1000ULL) / p->total_bytes) : 0;
    double elapsed_s = now > 0 ? (double)now / 1000.0 : 0.001;
    double mbps = ((double)p->done_bytes / (1024.0 * 1024.0)) / elapsed_s;
    char done_s[32], tot_s[32], detail[96], speed_s[48], count_s[64];
    otg_fmt_bytes(p->done_bytes, done_s, sizeof done_s);
    otg_fmt_bytes(p->total_bytes, tot_s, sizeof tot_s);
    snprintf(count_s, sizeof count_s, "File %d of %d", p->file_idx, p->file_count);
    snprintf(detail, sizeof detail, "%s / %s", done_s, tot_s);
    snprintf(speed_s, sizeof speed_s, "%.1f MB/s", mbps);

    tg_ui_item items[3] = {
        { .label = p->current_name ? p->current_name : "Copying…",
          .value = count_s, .detail = detail,
          .kind = TG_ITEM_METER, .pos = pct, .min = 0, .max = 1000,
          .icon = TG_ICON_DEVICES, .dot = TG_UI_DOT_BLUE },
        { .label = "Transfer speed", .value = speed_s,
          .kind = TG_ITEM_LIVE, .icon = TG_ICON_SIGNAL, .dot = TG_UI_DOT_BLUE },
        { .label = "Press BACK to cancel safely", .kind = TG_ITEM_NOTE }
    };
    tg_ui_screen sc = {
        .tabs = pc->tabs, .ntabs = pc->ntabs, .tab = 0, .focus = 1, .dim_rail = 1,
        .head = { .title = "Backing up…", .status = count_s },
        .items = items, .n = 3, .sel = -1, .hint = "BACK  cancel"
    };
    tg_ui_pane(pc->ui, &sc);
    tg_ui_present(pc->ui);
    return 0;
}

static void show_preview(tg_ui *ui, const otg_file_t *f, int naming_mode) {
    otg_media_info_t info;
    otg_mp4_probe(f->abs_path, &info);
    char size_s[32], dur_s[32], dest_name[320], date_s[32], text[1024];
    otg_fmt_bytes(f->size, size_s, sizeof size_s);
    otg_fmt_duration(info.duration_s, dur_s, sizeof dur_s);
    otg_dest_filename(f, naming_mode, dest_name, sizeof dest_name);
    struct tm tm;
    gmtime_r(&f->mtime, &tm);
    strftime(date_s, sizeof date_s, "%Y-%m-%d %H:%M UTC", &tm);

    if (info.ok && info.width > 0 && info.height > 0) {
        snprintf(text, sizeof text,
                 "File: %s\nSaved as: %s\nSize: %s\nDate: %s\nVideo: %dx%d  ·  %s\nStatus: %s",
                 f->rel_path, dest_name, size_s, date_s, info.width, info.height, dur_s,
                 f->backed_up ? "Already backed up" : "Not backed up yet");
    } else if (info.ok && info.duration_s > 0.0) {
        snprintf(text, sizeof text,
                 "File: %s\nSaved as: %s\nSize: %s\nDate: %s\nDuration: %s\nStatus: %s",
                 f->rel_path, dest_name, size_s, date_s, dur_s,
                 f->backed_up ? "Already backed up" : "Not backed up yet");
    } else {
        snprintf(text, sizeof text,
                 "File: %s\nSaved as: %s\nSize: %s\nDate: %s\nStatus: %s",
                 f->rel_path, dest_name, size_s, date_s,
                 f->backed_up ? "Already backed up" : "Not backed up yet");
    }
    (void)tg_ui_detail(ui, f->name, text, 0);
}

static int run_ui(const char *opt_src, const char *opt_sdcard, const char *data_dir,
                  const char *run_dir, const app_cfg_t *cfg) {
    tg_ui *ui = tg_ui_open_popup("field_backup");
    if (!ui) return 1;
    tg_ui_load_palette(ui);
    tg_ui_key_sounds(ui);
    tg_ui_pointer(ui, 1);

    otg_file_t *files = calloc(TG_FIELD_BACKUP_MAX_FILES, sizeof *files);
    int *verified = calloc(TG_FIELD_BACKUP_MAX_FILES, sizeof *verified);
    char (*file_detail)[64] = calloc(TG_FIELD_BACKUP_MAX_FILES, sizeof *file_detail);
    if (!files || !verified || !file_detail) {
        free(files); free(verified); free(file_detail); tg_ui_close(ui); return 1;
    }

    otg_manifest_t manifest;
    otg_manifest_init(&manifest);
    char mpath[832], dest_dir[768], dest_label[192], src_dir[640], mnt_dir[600];
    char mounted_dev[64], mounted_fs[16], usb_label[64], ejected_dev[64], wanted_dev[64];
    otg_volume_t vols[16];
    int nvols = 0;
    ensure_dir(data_dir);
    mounted_dev[0] = '\0';
    mounted_fs[0] = '\0';
    usb_label[0] = '\0';
    ejected_dev[0] = '\0';
    wanted_dev[0] = '\0';
    build_dest_dir(opt_sdcard, cfg->dest_folder, NULL, dest_dir, sizeof dest_dir);
    snprintf(dest_label, sizeof dest_label, "%s", cfg->dest_folder);
    snprintf(mpath, sizeof mpath, "%s/%s", dest_dir, TG_FIELD_BACKUP_MANIFEST_FILE);
    /* Prefer mounting outside tgd's run/data dirs so a stale mount cannot affect cleanup. */
    if (mkdir("/tmp/tg_field_backup_usb", 0755) == 0 || errno == EEXIST) {
        snprintf(mnt_dir, sizeof mnt_dir, "/tmp/tg_field_backup_usb");
    } else {
        snprintf(mnt_dir, sizeof mnt_dir, "%.512s/usb_mnt", (run_dir && *run_dir) ? run_dir : data_dir);
    }
    (void)otg_manifest_load(&manifest, mpath);

    int have_src = 0, nfiles = 0, scan_truncated = 0, did_mount = 0, mounted_rw = 0, ejected = 0;
    int tab = 0, focus = 0, sel = 0;
    char note[128] = "";
    int note_failed = 0;

    static const tg_ui_tab tabs[3] = {
        { .label = "Backup", .icon = TG_ICON_DEVICES },
        { .label = "Select", .icon = TG_ICON_SETTINGS },
        { .label = "Status", .icon = TG_ICON_SIGNAL },
    };

    int need_rescan = 1;
    for (;;) {
        if (need_rescan) {
            need_rescan = 0;
            src_dir[0] = '\0';
            if (opt_src && *opt_src) {
                struct stat st;
                have_src = (stat(opt_src, &st) == 0 && S_ISDIR(st.st_mode));
                if (have_src) snprintf(src_dir, sizeof src_dir, "%s", opt_src);
            } else {
                /* Clear manual eject flag once the device is physically unplugged. */
                if (ejected && ejected_dev[0]) {
                    struct stat st;
                    if (stat(ejected_dev, &st) != 0) {
                        ejected = 0;
                        ejected_dev[0] = '\0';
                    }
                }
                /* If our self-mounted device was unplugged, detach the stale mount. */
                if (did_mount) {
                    struct stat st;
                    if (!mounted_dev[0] || stat(mounted_dev, &st) != 0) {
                        otg_source_unmount(mnt_dir);
                        did_mount = 0;
                        mounted_dev[0] = '\0';
                        mounted_fs[0] = '\0';
                        usb_label[0] = '\0';
                        mounted_rw = 0;
                    } else {
                        have_src = 1;
                        snprintf(src_dir, sizeof src_dir, "%s", mnt_dir);
                    }
                }
                if (!did_mount && !ejected) {
                    have_src = otg_source_detect(TG_FIELD_BACKUP_MEDIA_ROOT,
                                                 TG_FIELD_BACKUP_SDCARD_DIR,
                                                 TG_FIELD_BACKUP_INTERNAL_DIR,
                                                 src_dir, sizeof src_dir);
                    if (!have_src) {
                        nvols = otg_source_list_blocks(vols, 16);
                        if (wanted_dev[0]) {
                            have_src = otg_source_mount_dev(wanted_dev, mnt_dir, cfg->confirm_delete,
                                                            src_dir, sizeof src_dir,
                                                            mounted_fs, sizeof mounted_fs,
                                                            &mounted_rw);
                            if (have_src) {
                                snprintf(mounted_dev, sizeof mounted_dev, "%s", wanted_dev);
                            } else {
                                const char *wn = strrchr(wanted_dev, '/');
                                snprintf(note, sizeof note, "Cannot mount %s (not exFAT/FAT)",
                                         wn ? wn + 1 : wanted_dev);
                                note_failed = 1;
                                wanted_dev[0] = '\0';
                            }
                        }
                        if (!have_src) {
                            have_src = otg_source_mount_block(mnt_dir, cfg->confirm_delete,
                                                              src_dir, sizeof src_dir,
                                                              mounted_dev, sizeof mounted_dev,
                                                              mounted_fs, sizeof mounted_fs,
                                                              &mounted_rw);
                        }
                        did_mount = have_src;
                        if (did_mount) {
                            (void)otg_block_usb_label(mounted_dev, usb_label, sizeof usb_label);
                        }
                    }
                } else if (did_mount) {
                    nvols = otg_source_list_blocks(vols, 16);
                }
            }
            const char *sub = (cfg->device_subfolder && usb_label[0]) ? usb_label : NULL;
            build_dest_dir(opt_sdcard, cfg->dest_folder, sub, dest_dir, sizeof dest_dir);
            if (sub) snprintf(dest_label, sizeof dest_label, "%.127s/%.63s", cfg->dest_folder, sub);
            else snprintf(dest_label, sizeof dest_label, "%s", cfg->dest_folder);
            snprintf(mpath, sizeof mpath, "%s/%s", dest_dir, TG_FIELD_BACKUP_MANIFEST_FILE);
            (void)otg_manifest_load(&manifest, mpath);
            scan_truncated = 0;
            nfiles = have_src ? otg_source_scan(src_dir, cfg->include_srt, files, TG_FIELD_BACKUP_MAX_FILES, &scan_truncated) : 0;
            if (nfiles < 0) nfiles = 0;
            if (scan_truncated && !note[0]) {
                snprintf(note, sizeof note, "Showing first %d files", TG_FIELD_BACKUP_MAX_FILES);
                note_failed = 1;
            }
            for (int i = 0; i < nfiles; i++) {
                files[i].backed_up = otg_manifest_has(&manifest, &files[i]);
                files[i].selected = !files[i].backed_up;
            }
        }

        int new_count = 0, sel_count = 0;
        uint64_t new_bytes = 0, sel_bytes = 0;
        for (int i = 0; i < nfiles; i++) {
            if (!files[i].backed_up) { new_count++; new_bytes += files[i].size; }
            if (files[i].selected) { sel_count++; sel_bytes += files[i].size; }
        }

        otg_disk_t sd_dk, src_dk;
        otg_disk_stats(opt_sdcard, &sd_dk);
        otg_disk_stats(have_src ? src_dir : NULL, &src_dk);

        char sd_val[32], sd_detail[80], src_val[32], src_detail[96], new_s[64], sel_s[64];
        if (sd_dk.available) {
            char fr[24], used_s[24], tot_s[24];
            uint64_t used_b = sd_dk.total_bytes >= sd_dk.free_bytes ? sd_dk.total_bytes - sd_dk.free_bytes : 0;
            otg_fmt_bytes(sd_dk.free_bytes, fr, sizeof fr);
            otg_fmt_bytes(used_b, used_s, sizeof used_s);
            otg_fmt_bytes(sd_dk.total_bytes, tot_s, sizeof tot_s);
            snprintf(sd_val, sizeof sd_val, "%s free", fr);
            snprintf(sd_detail, sizeof sd_detail, "of %s · %s used", tot_s, used_s);
        } else {
            snprintf(sd_val, sizeof sd_val, "Missing");
            sd_detail[0] = '\0';
        }

        if (have_src && src_dk.available) {
            char fr[24], tot_s[24];
            otg_fmt_bytes(src_dk.free_bytes, fr, sizeof fr);
            otg_fmt_bytes(src_dk.total_bytes, tot_s, sizeof tot_s);
            snprintf(src_val, sizeof src_val, "%s free", fr);
            snprintf(src_detail, sizeof src_detail, "%d file%s · of %s",
                     nfiles, nfiles == 1 ? "" : "s", tot_s);
        } else if (ejected) {
            snprintf(src_val, sizeof src_val, "Ejected");
            snprintf(src_detail, sizeof src_detail, "Safe to unplug USB");
        } else {
            snprintf(src_val, sizeof src_val, "Not connected");
            src_detail[0] = '\0';
        }

        char usb_dev_s[128], usb_space_s[80], usb_files_s[64], all_detail[48], vol_detail[112];
        if (have_src && did_mount && mounted_dev[0]) {
            snprintf(usb_dev_s, sizeof usb_dev_s, "%.63s (%.15s, %s)",
                     mounted_dev, mounted_fs[0] ? mounted_fs : "usb", mounted_rw ? "rw" : "ro");
        } else if (have_src) {
            snprintf(usb_dev_s, sizeof usb_dev_s, "Auto-mounted");
        } else {
            snprintf(usb_dev_s, sizeof usb_dev_s, "—");
        }
        if (have_src && src_dk.available) {
            char fr[24], tot_s[24];
            otg_fmt_bytes(src_dk.free_bytes, fr, sizeof fr);
            otg_fmt_bytes(src_dk.total_bytes, tot_s, sizeof tot_s);
            snprintf(usb_space_s, sizeof usb_space_s, "%s free / %s", fr, tot_s);
            snprintf(usb_files_s, sizeof usb_files_s, "%d file%s (%d new)",
                     nfiles, nfiles == 1 ? "" : "s", new_count);
        } else {
            snprintf(usb_space_s, sizeof usb_space_s, "—");
            snprintf(usb_files_s, sizeof usb_files_s, "—");
        }

        { char b[32]; otg_fmt_bytes(new_bytes, b, sizeof b); snprintf(new_s, sizeof new_s, "%d new (%s)", new_count, b); }
        { char b[32]; otg_fmt_bytes(sel_bytes, b, sizeof b); snprintf(sel_s, sizeof sel_s, "%d selected (%s)", sel_count, b); }

        tg_ui_item items[TG_FIELD_BACKUP_MAX_FILES + 12];
        int nitems = 0;
        if (tab == 0) {
            items[nitems++] = (tg_ui_item){
                .label = "USB Storage", .value = src_val,
                .detail = src_detail[0] ? src_detail : NULL,
                .kind = TG_ITEM_METER,
                .pos = src_dk.available && src_dk.total_bytes ? (int)(((src_dk.total_bytes - src_dk.free_bytes) * 1000ULL) / src_dk.total_bytes) : 0,
                .min = 0, .max = src_dk.available ? 1000 : 0,
                .icon = TG_ICON_DEVICES, .dot = have_src ? TG_UI_DOT_GREEN : TG_UI_DOT_AMBER
            };
            items[nitems++] = (tg_ui_item){ .label = "DESTINATION", .kind = TG_ITEM_HEADER };
            items[nitems++] = (tg_ui_item){
                .label = "Goggles SD Card", .value = sd_val,
                .detail = sd_detail[0] ? sd_detail : NULL,
                .kind = TG_ITEM_METER,
                .pos = sd_dk.available && sd_dk.total_bytes ? (int)(((sd_dk.total_bytes - sd_dk.free_bytes) * 1000ULL) / sd_dk.total_bytes) : 0,
                .min = 0, .max = sd_dk.available ? 1000 : 0,
                .icon = TG_ICON_DEVICES, .dot = sd_dk.available ? TG_UI_DOT_GREEN : TG_UI_DOT_RED
            };
            items[nitems++] = (tg_ui_item){ .label = "New since last backup", .detail = new_s, .kind = TG_ITEM_ACTION };
            items[nitems++] = (tg_ui_item){ .label = "Backup all files", .detail = have_src ? "Copies all media under DCIM/" : "Connect drone first", .kind = TG_ITEM_ACTION };
            items[nitems++] = (tg_ui_item){ .label = "Eject USB", .detail = did_mount ? "Unmount safely before unplugging" : (ejected ? "Already ejected — safe to unplug" : "No USB drive mounted"), .kind = TG_ITEM_ACTION };
            items[nitems++] = (tg_ui_item){ .label = "Rescan USB-C", .kind = TG_ITEM_ACTION };
            if (nvols > 1) {
                const char *cur = strrchr(mounted_dev, '/');
                snprintf(vol_detail, sizeof vol_detail, "%s · %d volumes found",
                         cur ? cur + 1 : (mounted_dev[0] ? mounted_dev : "none"), nvols);
                items[nitems++] = (tg_ui_item){ .label = "Switch USB volume", .detail = vol_detail, .kind = TG_ITEM_ACTION };
            }
        } else if (tab == 1) {
            if (!have_src || nfiles == 0) {
                items[nitems++] = (tg_ui_item){ .label = have_src ? "No media files found" : "Connect drone via USB-C", .kind = TG_ITEM_NOTE };
            } else {
                snprintf(all_detail, sizeof all_detail, "%d of %d selected", sel_count, nfiles);
                items[nitems++] = (tg_ui_item){ .label = "Start selected backup", .detail = sel_s, .kind = TG_ITEM_ACTION };
                items[nitems++] = (tg_ui_item){
                    .label = (sel_count == nfiles) ? "Deselect all" : "Select all",
                    .detail = all_detail,
                    .value = (sel_count == nfiles) ? "1" : "0",
                    .kind = TG_ITEM_TOGGLE,
                };
                items[nitems++] = (tg_ui_item){ .label = "Preview highlighted file", .detail = "Press RIGHT on a file below", .kind = TG_ITEM_NOTE };
                for (int i = 0; i < nfiles; i++) {
                    char sz[24];
                    otg_fmt_bytes(files[i].size, sz, sizeof sz);
                    snprintf(file_detail[i], sizeof file_detail[i], "%s · %s",
                             sz, files[i].backed_up ? "Backed up" : "New");
                    items[nitems++] = (tg_ui_item){
                        .label = files[i].name,
                        .detail = file_detail[i],
                        .value = files[i].selected ? "1" : "0",
                        .kind = TG_ITEM_TOGGLE,
                    };
                }
            }
        } else {
            items[nitems++] = (tg_ui_item){
                .label = "USB state",
                .value = have_src ? "Mounted" : (ejected ? "Ejected" : "Not connected"),
                .kind = TG_ITEM_ROW
            };
            items[nitems++] = (tg_ui_item){ .label = "USB device", .value = usb_dev_s, .kind = TG_ITEM_ROW };
            items[nitems++] = (tg_ui_item){ .label = "USB capacity", .value = usb_space_s, .kind = TG_ITEM_ROW };
            items[nitems++] = (tg_ui_item){ .label = "Media files", .value = usb_files_s, .kind = TG_ITEM_ROW };
            items[nitems++] = (tg_ui_item){ .label = "Destination", .value = dest_label, .kind = TG_ITEM_ROW };
            items[nitems++] = (tg_ui_item){
                .label = "File naming",
                .value = cfg->naming_mode == OTG_NAME_DATE_PREFIX ? "Date prefix" :
                         cfg->naming_mode == OTG_NAME_BACKUP_PREFIX ? "Backup prefix" : "Original",
                .kind = TG_ITEM_ROW
            };
            items[nitems++] = (tg_ui_item){ .label = "Verify copy", .value = cfg->verify_sha256 ? "SHA-256" : "Size", .kind = TG_ITEM_ROW };
            items[nitems++] = (tg_ui_item){ .label = "Offer delete", .value = cfg->confirm_delete ? "On" : "Off", .kind = TG_ITEM_ROW };
            items[nitems++] = (tg_ui_item){ .label = "Eject USB", .detail = did_mount ? "Unmount safely before unplugging" : "No USB drive mounted", .kind = TG_ITEM_ACTION };
            items[nitems++] = (tg_ui_item){ .label = "Rescan USB-C", .kind = TG_ITEM_ACTION };
            items[nitems++] = (tg_ui_item){ .label = "Reset backup history", .detail = "Clears backed_up.idx on goggles SD", .kind = TG_ITEM_ACTION };
        }

        if (sel >= nitems) sel = nitems > 0 ? nitems - 1 : 0;
        tg_ui_screen sc = {
            .tabs = tabs, .ntabs = 3, .tab = tab, .focus = focus,
            .head = { .title = tabs[tab].label, .note = note[0] ? note : NULL, .note_failed = note_failed },
            .items = items, .n = nitems, .sel = focus ? sel : 0,
            .hint = focus ? "BACK  rail  ·  OK  select" : "BACK  close"
        };
        tg_ui_pane(ui, &sc);
        tg_ui_present(ui);

        int k = tg_ui_key(ui, 1500);
        if (k == TG_UI_NONE) {
            if (!have_src) need_rescan = 1;
            continue;
        }
        if (k == TG_UI_EXIT) break;
        if (k == TG_UI_POINT) continue;
        if (k == TG_UI_CLICK) {
            tg_ui_target ht = tg_ui_hit(ui);
            if (ht.zone == TG_UI_NOWHERE) break;
            if (ht.zone == TG_UI_TAB && ht.index >= 0 && ht.index < 3) { tab = ht.index; focus = 0; sel = 0; continue; }
            if (ht.zone == TG_UI_ITEM && ht.index >= 0 && ht.index < nitems) { focus = 1; sel = ht.index; k = TG_UI_OK; }
        }

        if (!focus) {
            if (k == TG_UI_BACK) break;
            else if (k == TG_UI_UP && tab > 0) tab--;
            else if (k == TG_UI_DOWN && tab < 2) tab++;
            else if (k == TG_UI_RIGHT || k == TG_UI_OK) { focus = 1; sel = tg_ui_move(items, nitems, -1, 1); }
            continue;
        }

        if (k == TG_UI_BACK || k == TG_UI_LEFT) { focus = 0; continue; }
        if (k == TG_UI_UP) { sel = tg_ui_move(items, nitems, sel, -1); continue; }
        if (k == TG_UI_DOWN) { sel = tg_ui_move(items, nitems, sel, 1); continue; }
        if (k == TG_UI_RIGHT && tab == 1 && sel >= 3 && sel - 3 < nfiles) {
            show_preview(ui, &files[sel - 3], cfg->naming_mode);
            continue;
        }

        if (k == TG_UI_OK) {
            if ((tab == 0 && sel == 5) || (tab == 2 && sel == 8)) {
                if (did_mount) {
                    snprintf(ejected_dev, sizeof ejected_dev, "%s", mounted_dev);
                    otg_source_unmount(mnt_dir);
                    did_mount = 0;
                    mounted_dev[0] = '\0';
                    mounted_fs[0] = '\0';
                    usb_label[0] = '\0';
                    mounted_rw = 0;
                    have_src = 0;
                    nfiles = 0;
                    ejected = 1;
                    snprintf(note, sizeof note, "Safe to unplug USB");
                    note_failed = 0;
                } else {
                    snprintf(note, sizeof note, ejected ? "Already ejected" : "No USB drive mounted");
                    note_failed = 0;
                }
                continue;
            }
            if ((tab == 0 && sel == 6) || (tab == 2 && sel == 9)) {
                ejected = 0;
                ejected_dev[0] = '\0';
                wanted_dev[0] = '\0';
                need_rescan = 1;
                snprintf(note, sizeof note, "Rescanned");
                note_failed = 0;
                continue;
            }
            if (tab == 0 && sel == 7 && nvols > 1) {
                char opt_buf[16][64];
                const char *opts[16];
                int cur = 0;
                for (int i = 0; i < nvols; i++) {
                    char sz[24];
                    otg_fmt_bytes(vols[i].size_bytes, sz, sizeof sz);
                    snprintf(opt_buf[i], sizeof opt_buf[i], "%s (%s)", vols[i].label, sz);
                    opts[i] = opt_buf[i];
                    if (mounted_dev[0] && !strcmp(vols[i].dev, mounted_dev)) cur = i;
                }
                int pick = tg_ui_dropdown(ui, "Choose USB volume", opts, nvols, cur);
                if (pick >= 0 && pick < nvols && strcmp(vols[pick].dev, mounted_dev) != 0) {
                    if (did_mount) otg_source_unmount(mnt_dir);
                    did_mount = 0;
                    mounted_dev[0] = '\0';
                    mounted_fs[0] = '\0';
                    usb_label[0] = '\0';
                    ejected = 0;
                    snprintf(wanted_dev, sizeof wanted_dev, "%s", vols[pick].dev);
                    need_rescan = 1;
                    snprintf(note, sizeof note, "Switched to %s", vols[pick].label);
                    note_failed = 0;
                }
                continue;
            }
            if (tab == 2 && sel == 10) {
                if (tg_ui_dialog(ui, "Reset backup history?",
                                 "This clears backed_up.idx on the goggles SD card so all drone files will be treated as new.",
                                 "Reset", "Cancel", 1) == 1) {
                    otg_manifest_free(&manifest);
                    otg_manifest_init(&manifest);
                    (void)unlink(mpath);
                    need_rescan = 1;
                    snprintf(note, sizeof note, "Backup history cleared");
                    note_failed = 0;
                }
                continue;
            }
            if (tab == 1 && sel == 1 && nfiles > 0) {
                int next_sel = (sel_count == nfiles) ? 0 : 1;
                for (int i = 0; i < nfiles; i++) files[i].selected = next_sel;
                continue;
            }
            if (tab == 1 && sel >= 3 && sel - 3 < nfiles) {
                files[sel - 3].selected = !files[sel - 3].selected;
                continue;
            }
            int start_mode = -1; /* 0 = new, 1 = all, 2 = selected */
            if (tab == 0 && sel == 3) start_mode = 0;
            else if (tab == 0 && sel == 4) start_mode = 1;
            else if (tab == 1 && sel == 0) start_mode = 2;
            if (start_mode < 0) continue;

            if (!have_src || nfiles == 0) {
                snprintf(note, sizeof note, "Connect drone first");
                note_failed = 1;
                continue;
            }
            if (start_mode == 0) {
                for (int i = 0; i < nfiles; i++) files[i].selected = !files[i].backed_up;
            } else if (start_mode == 1) {
                for (int i = 0; i < nfiles; i++) files[i].selected = 1;
            }

            ui_prog_ctx_t pc = { .ui = ui, .tabs = tabs, .ntabs = 3, .src_dir = src_dir,
                                 .dest_dir = dest_dir, .start_ms = mono_ms(), .last_draw_ms = -1000 };
            otg_copy_result_t res;
            int rc = otg_copy_batch(files, nfiles, verified, dest_dir, cfg->naming_mode,
                                    cfg->verify_sha256, &manifest, mpath, on_ui_progress, &pc, &res);
            if (res.cancelled) {
                snprintf(note, sizeof note, "Cancelled (%d copied)", res.copied);
                note_failed = 1;
            } else if (rc != 0) {
                snprintf(note, sizeof note, "%.127s", res.error[0] ? res.error : "Copy failed");
                note_failed = 1;
            } else {
                if (res.skipped > 0) {
                    snprintf(note, sizeof note, "Done: %d copied, %d already on SD", res.copied, res.skipped);
                } else {
                    snprintf(note, sizeof note, "Done: %d copied", res.copied);
                }
                note_failed = 0;
                write_status(run_dir, "green", "Backed up", note);
                if (cfg->confirm_delete && (res.copied + res.skipped) > 0) {
                    char msg[192];
                    snprintf(msg, sizeof msg, "Delete %d verified file(s) from the drone?",
                             res.copied + res.skipped);
                    if (tg_ui_dialog(ui, "Delete from drone?", msg, "Delete", "Keep", 1) == 1) {
                        int del = otg_delete_verified(files, verified, nfiles);
                        snprintf(note, sizeof note, "Copied %d, deleted %d", res.copied, del);
                        need_rescan = 1;
                    }
                }
            }
        }
    }

    if (did_mount) otg_source_unmount(mnt_dir);
    otg_manifest_free(&manifest);
    free(files);
    free(verified);
    free(file_detail);
    tg_ui_close(ui);
    return 0;
}
#endif

int main(int argc, char **argv) {
    const char *opt_src = NULL;
    const char *opt_dest = NULL;
    const char *opt_data = getenv("TG_DATA_DIR");
#ifndef OTG_NO_UI
    const char *opt_run = getenv("TG_RUN_DIR");
#endif
    const char *opt_cfg = getenv("TG_CONFIG_FILE");
    const char *opt_mode = NULL;
    int opt_cli = 0, opt_delete = 0, opt_verify_sha = -1;
    int opt_naming = -1;

    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "--src=", 6)) opt_src = argv[i] + 6;
        else if (!strncmp(argv[i], "--dest=", 7)) opt_dest = argv[i] + 7;
        else if (!strncmp(argv[i], "--data=", 7)) opt_data = argv[i] + 7;
        else if (!strncmp(argv[i], "--mode=", 7)) opt_mode = argv[i] + 7;
        else if (!strncmp(argv[i], "--naming=", 9)) opt_naming = otg_naming_parse(argv[i] + 9);
        else if (!strcmp(argv[i], "--sha256")) opt_verify_sha = 1;
        else if (!strcmp(argv[i], "--delete")) opt_delete = 1;
        else if (!strcmp(argv[i], "--cli")) opt_cli = 1;
    }

    app_cfg_t cfg;
    cfg_load(opt_cfg, &cfg);
    if (opt_verify_sha >= 0) cfg.verify_sha256 = opt_verify_sha;
    if (opt_naming >= 0) cfg.naming_mode = opt_naming;
    if (!opt_data || !*opt_data) opt_data = "/tmp/field_backup_data";

    if (opt_cli) {
        char dest_dir[768];
        if (opt_dest && *opt_dest) snprintf(dest_dir, sizeof dest_dir, "%s", opt_dest);
        else build_dest_dir(TG_FIELD_BACKUP_SDCARD_DIR, cfg.dest_folder, NULL, dest_dir, sizeof dest_dir);
        return run_cli(opt_src ? opt_src : "", dest_dir, opt_data, opt_mode, &cfg, opt_delete);
    }

#ifdef OTG_NO_UI
    fprintf(stderr, "field_backup: built without UI (pass --cli)\n");
    return 2;
#else
    return run_ui(opt_src, opt_dest ? opt_dest : TG_FIELD_BACKUP_SDCARD_DIR, opt_data, opt_run, &cfg);
#endif
}
