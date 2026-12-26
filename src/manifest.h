// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef OTG_BACKUP_MANIFEST_H
#define OTG_BACKUP_MANIFEST_H

#include "source.h"

#include <stddef.h>
#include <stdint.h>

enum {
    OTG_NAME_ORIGINAL = 0,
    OTG_NAME_DATE_PREFIX = 1,
    OTG_NAME_BACKUP_PREFIX = 2
};

typedef struct {
    char rel_path[320];
    uint64_t size;
    time_t mtime;
} otg_entry_t;

typedef struct {
    otg_entry_t *entries;
    int count;
    int cap;
} otg_manifest_t;

void otg_manifest_init(otg_manifest_t *m);
void otg_manifest_free(otg_manifest_t *m);
int otg_manifest_load(otg_manifest_t *m, const char *path);
int otg_manifest_save(const otg_manifest_t *m, const char *path);

int otg_manifest_has(const otg_manifest_t *m, const otg_file_t *f);
int otg_manifest_mark(otg_manifest_t *m, const otg_file_t *f);

int otg_naming_parse(const char *s);
void otg_dest_filename(const otg_file_t *f, int naming_mode, char *out, size_t n);

#endif
