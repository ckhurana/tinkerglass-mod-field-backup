// SPDX-License-Identifier: AGPL-3.0-or-later
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _GNU_SOURCE
#endif

#include "manifest.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void otg_manifest_init(otg_manifest_t *m) {
    memset(m, 0, sizeof *m);
}

void otg_manifest_free(otg_manifest_t *m) {
    free(m->entries);
    memset(m, 0, sizeof *m);
}

static int push_entry(otg_manifest_t *m, const char *rel, uint64_t size, time_t mtime) {
    if (m->count == m->cap) {
        int ncap = m->cap ? m->cap * 2 : 64;
        otg_entry_t *nb = realloc(m->entries, (size_t)ncap * sizeof *nb);
        if (!nb) return -1;
        m->entries = nb;
        m->cap = ncap;
    }
    otg_entry_t *e = &m->entries[m->count++];
    snprintf(e->rel_path, sizeof e->rel_path, "%s", rel);
    e->size = size;
    e->mtime = mtime;
    return 0;
}

int otg_manifest_load(otg_manifest_t *m, const char *path) {
    otg_manifest_free(m);
    FILE *fp = fopen(path, "r");
    if (!fp) return errno == ENOENT ? 0 : -1;

    char line[512];
    while (fgets(line, sizeof line, fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1++ = '\0';
        char *t2 = strchr(t1, '\t');
        if (!t2) continue;
        *t2++ = '\0';
        if (!t2[0]) continue;
        uint64_t sz = strtoull(line, NULL, 10);
        time_t mt = (time_t)strtoll(t1, NULL, 10);
        (void)push_entry(m, t2, sz, mt);
    }
    fclose(fp);
    return 0;
}

int otg_manifest_save(const otg_manifest_t *m, const char *path) {
    char tmp[640];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -1;
    FILE *fp = fopen(tmp, "w");
    if (!fp) return -1;
    for (int i = 0; i < m->count; i++) {
        fprintf(fp, "%llu\t%lld\t%s\n",
                (unsigned long long)m->entries[i].size,
                (long long)m->entries[i].mtime,
                m->entries[i].rel_path);
    }
    int ok = (fflush(fp) == 0 && fsync(fileno(fp)) == 0);
    if (fclose(fp) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int otg_manifest_has(const otg_manifest_t *m, const otg_file_t *f) {
    for (int i = 0; i < m->count; i++) {
        if (m->entries[i].size == f->size &&
            m->entries[i].mtime == f->mtime &&
            !strcmp(m->entries[i].rel_path, f->rel_path)) {
            return 1;
        }
    }
    return 0;
}

int otg_manifest_mark(otg_manifest_t *m, const otg_file_t *f) {
    if (otg_manifest_has(m, f)) return 0;
    return push_entry(m, f->rel_path, f->size, f->mtime);
}

int otg_naming_parse(const char *s) {
    if (!s) return OTG_NAME_ORIGINAL;
    if (!strcmp(s, "Date prefix")) return OTG_NAME_DATE_PREFIX;
    if (!strcmp(s, "Backup prefix")) return OTG_NAME_BACKUP_PREFIX;
    return OTG_NAME_ORIGINAL;
}

void otg_dest_filename(const otg_file_t *f, int naming_mode, char *out, size_t n) {
    if (naming_mode == OTG_NAME_DATE_PREFIX) {
        struct tm tm;
        gmtime_r(&f->mtime, &tm);
        char ds[16];
        strftime(ds, sizeof ds, "%Y-%m-%d", &tm);
        snprintf(out, n, "%s_%s", ds, f->name);
    } else if (naming_mode == OTG_NAME_BACKUP_PREFIX) {
        snprintf(out, n, "BK_%s", f->name);
    } else {
        snprintf(out, n, "%s", f->name);
    }
}
