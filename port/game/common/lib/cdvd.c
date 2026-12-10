/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The disc library (libcdvd). The game reads its data by absolute sector
 * from the disc (docs/port/RAC1_PAL_SURVEY.md, section 6), so the port reads
 * the same sectors from the files the extractor wrote, through its sector map
 * (iso_data/<game>/sectors.tsv, lib/disc_files.cpp): no disc image is opened.
 * A read completes before the call returns, so the game's polling (sceCdSync)
 * finds it done. */
#define _FILE_OFFSET_BITS 64
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/host_env.h"

/* The size of one disc sector in bytes; the game reads whole sectors. */
#define SECTOR 2048

/* A run of sectors read from a file of its own instead of the disc. */
typedef struct {
    /* The run's first sector and how many sectors it holds. */
    unsigned first, count;
    /* The file the run is read from, owned (freed by clear_sector_files). */
    char* path;
} sector_file;

/* Moves `file` to byte `offset`, past 2 GiB too. 0 on success, as fseek. */
static int seek_file(FILE* file, uint64_t offset) {
#if defined(_WIN32)
    return _fseeki64(file, (long long)offset, SEEK_SET);
#else
    return fseeko(file, (off_t)offset, SEEK_SET);
#endif
}

/* Adds a run to the growing array `*entries`, with its own copy of `path`. 0 on
 * success, -1 when memory runs out (the array is unchanged then). */
static int append_sector_file(
    sector_file** entries,
    size_t* count,
    size_t* capacity,
    unsigned first,
    unsigned sectors,
    const char* path
) {
    size_t path_size = strlen(path) + 1;
    char* copy = (char*)malloc(path_size);

    /* No memory for the path: the run cannot be kept. */
    if (copy == NULL) {
        return -1;
    }

    memcpy(copy, path, path_size);

    /* The array is full, so it doubles (16 entries to start). */
    if (*count == *capacity) {
        size_t next = *capacity == 0 ? 16 : *capacity * 2;
        sector_file* grown;

        /* The doubled size would overflow size_t: give up rather than wrap. */
        if (next < *capacity || next > SIZE_MAX / sizeof(**entries)) {
            free(copy);
            return -1;
        }

        grown = (sector_file*)realloc(*entries, next * sizeof(**entries));

        /* realloc failed and left the old array in place; only the path copy is dropped. */
        if (grown == NULL) {
            free(copy);
            return -1;
        }

        *entries = grown;
        *capacity = next;
    }

    (*entries)[*count].first = first;
    (*entries)[*count].count = sectors;
    (*entries)[*count].path = copy;
    ++*count;

    return 0;
}

/* Frees every run's path and the array, and leaves it empty. */
static void clear_sector_files(sector_file** entries, size_t* count, size_t* capacity) {
    size_t i;

    /* Each run owns its path copy. */
    for (i = 0; i < *count; ++i) {
        free((*entries)[i].path);
    }

    free(*entries);
    *entries = NULL;
    *count = 0;
    *capacity = 0;
}

/* Returns the open file of run `index`, opening it in place of the one open before. NULL when it
 * cannot be opened; the run is still remembered as tried, so it is not opened again until another
 * run is. */
static FILE* select_sector_file(
    sector_file* entries, size_t index, FILE** active, size_t* active_index, int* active_valid
) {
    /* Only one file of a list stays open; another run's file replaces it. */
    if (!*active_valid || *active_index != index) {
        /* The previous run's file is closed before the next opens. */
        if (*active != NULL) {
            fclose(*active);
        }

        *active = fopen(entries[index].path, "rb");
        *active_index = index;
        *active_valid = 1;
    }

    return *active;
}

/* The error of the last read, as sceCdGetError returns it: 0 when it succeeded. */
static int last_error;

/* Edited levels (--mods): runs of sectors read from a file instead of the
 * disc. patches.tsv has one per line, "first sector<TAB>sectors<TAB>file",
 * the file beside the list; lines starting with # are skipped. */
static sector_file* patches;
static size_t patch_count, patch_capacity;
static int patches_loaded;
static unsigned patch_generation;
static FILE* active_patch_file;
static size_t active_patch_index;
static int active_patch_valid;

/* Expanded mod-owned streams, outside the disc's LBA space. virtual.tsv has
 * first sector, sector count, file. With no such rows a read is one read of
 * the disc's files. */
static sector_file* virtuals;
static size_t virtual_count, virtual_capacity;
static int virtuals_loaded;
static unsigned virtual_generation;
static FILE* active_virtual_file;
static size_t active_virtual_index;
static int active_virtual_valid;

/* Reads virtual.tsv from the mods folder into `virtuals`; a missing list leaves it empty. */
static void load_virtuals(void) {
    char path[4096], line[4096], name[2048];
    FILE* list;

    virtual_count = 0;
    virtuals_loaded = 1;

    /* Without --mods there are no virtual sectors. */
    if (openrac_game_mods_dir == NULL) {
        return;
    }

    snprintf(path, sizeof path, "%s/virtual.tsv", openrac_game_mods_dir);
    list = fopen(path, "r");

    /* A mods folder with no virtual.tsv adds no virtual sectors. */
    if (list == NULL) {
        return;
    }

    /* One run per line, until the end of the list. */
    while (fgets(line, sizeof line, list) != NULL) {
        unsigned first, count;

        /* Comments, malformed lines and empty runs are skipped. */
        if (line[0] == '#' || sscanf(line, "%u\t%u\t%2047[^\t\r\n]", &first, &count, name) != 3
            || count == 0) {
            continue;
        }

        snprintf(path, sizeof path, "%s/%s", openrac_game_mods_dir, name);

        /* Out of memory: the rest of the list is dropped. */
        if (append_sector_file(&virtuals, &virtual_count, &virtual_capacity, first, count, path)
            != 0) {
            fprintf(stderr, "[error] cannot allocate virtual sector mapping\n");
            break;
        }
    }

    fclose(list);
}

/* Reloads the virtual sectors when the mods changed since they were read, and loads them once. */
static void refresh_virtuals(void) {
    /* The mods changed (a new generation): the list read before is stale. */
    if (virtual_generation != openrac_game_mods_generation) {
        /* The open file may belong to a run that is gone. */
        if (active_virtual_file != NULL) {
            fclose(active_virtual_file);
        }

        active_virtual_file = NULL;
        active_virtual_valid = 0;
        clear_sector_files(&virtuals, &virtual_count, &virtual_capacity);
        virtuals_loaded = 0;
        virtual_generation = openrac_game_mods_generation;
    }

    /* The list is read on first use and after each change of the mods. */
    if (!virtuals_loaded) {
        load_virtuals();
    }
}

/* Reads virtual sector `sector` into `out` (one sector). 1 when a run holds it, 0 when none does
 * (the disc has it), -1 when its file cannot be read. */
static int virtual_sector(unsigned sector, unsigned char* out) {
    size_t i;

    refresh_virtuals();

    /* The first run that holds the sector wins. */
    for (i = 0; i < virtual_count; ++i) {
        /* The subtraction form keeps the test right near the top of the unsigned range. */
        if (sector >= virtuals[i].first && sector - virtuals[i].first < virtuals[i].count) {
            const unsigned offset = sector - virtuals[i].first;

            FILE* file = select_sector_file(
                virtuals, i, &active_virtual_file, &active_virtual_index, &active_virtual_valid
            );

            /* A file that cannot be opened, or is shorter than its run, fails the read. */
            if (file == NULL || seek_file(file, (uint64_t)offset * SECTOR) != 0
                || fread(out, 1, SECTOR, file) != SECTOR) {
                return -1;
            }

            return 1;
        }
    }

    return 0;
}

/* Reads patches.tsv from the mods folder into `patches`, logging each run it takes. */
static void load_patches(void) {
    char path[4096], line[4096], name[2048];
    FILE* list;

    patch_count = 0;
    patches_loaded = 1;

    /* Without --mods no level is edited. */
    if (openrac_game_mods_dir == NULL) {
        return;
    }

    snprintf(path, sizeof path, "%s/patches.tsv", openrac_game_mods_dir);
    list = fopen(path, "r");

    /* --mods was given, so a missing list is an error worth a line in the log. */
    if (list == NULL) {
        fprintf(stderr, "[error] no list of edited levels at %s\n", path);
        return;
    }

    /* One run per line, until the end of the list. */
    while (fgets(line, sizeof line, list) != NULL) {
        unsigned first, count;

        /* Comments and malformed lines are skipped; unlike virtual.tsv, an empty run is kept. */
        if (line[0] == '#' || sscanf(line, "%u\t%u\t%2047[^\r\n]", &first, &count, name) != 3) {
            continue;
        }

        snprintf(path, sizeof path, "%s/%s", openrac_game_mods_dir, name);

        /* Out of memory: the rest of the list is dropped. */
        if (append_sector_file(&patches, &patch_count, &patch_capacity, first, count, path) != 0) {
            fprintf(stderr, "[error] cannot allocate edited-level mapping\n");
            break;
        }

        fprintf(stderr, "[info] sectors %u to %u come from %s\n", first, first + count - 1, path);
    }

    fclose(list);
}

/* Overwrites the sectors of a finished disc read that an edited level replaces. */
static void apply_patches(unsigned sector, unsigned count, unsigned char* out) {
    size_t p;
    unsigned i;

    /* The mods changed (a new generation): the list read before is stale. */
    if (patch_generation != openrac_game_mods_generation) {
        /* The open file may belong to a run that is gone. */
        if (active_patch_file != NULL) {
            fclose(active_patch_file);
        }

        active_patch_file = NULL;
        active_patch_valid = 0;
        clear_sector_files(&patches, &patch_count, &patch_capacity);
        patches_loaded = 0;
        patch_generation = openrac_game_mods_generation;
    }

    /* The list is read on first use and after each change of the mods. */
    if (!patches_loaded) {
        load_patches();
    }

    /* Every run is checked against every sector read, so a later run overwrites an earlier one. */
    for (p = 0; p < patch_count; p++) {
        /* Each sector of the read is checked on its own. */
        for (i = 0; i < count; i++) {
            unsigned s = sector + i;

            /* Sectors outside this run keep what the disc gave. */
            if (s < patches[p].first || s - patches[p].first >= patches[p].count) {
                continue;
            }

            FILE* file = select_sector_file(
                patches, p, &active_patch_file, &active_patch_index, &active_patch_valid
            );

            /* A short or missing file leaves the disc's bytes in that sector and logs it. */
            if (file == NULL || seek_file(file, (uint64_t)(s - patches[p].first) * SECTOR) != 0
                || fread(out + (size_t)i * SECTOR, 1, SECTOR, file) != SECTOR) {
                fprintf(stderr, "[error] the edited level is too short for sector %u\n", s);
            }
        }
    }
}

/* sceCdInit */
int openrac_lib_sceCdInit(int mode) {
    (void)mode;
    return openrac_disc_available();
}

/* sceCdDiskReady: 2 is "ready". */
int openrac_lib_sceCdDiskReady(int mode) {
    (void)mode;
    return openrac_disc_available() ? 2 : 6;
}

/* sceCdMmode: the media type (DVD); nothing to set. */
int openrac_lib_sceCdMmode(int media) {
    (void)media;
    return 1;
}

/* Told of every read when set (program/interface_runs.cpp, during an interface run). */
void (*openrac_cdvd_read_hook)(unsigned int sector, unsigned int count) = NULL;

/* sceCdRead(sector, count, buffer, mode) */
int openrac_lib_sceCdRead(unsigned int sector, unsigned int count, gaddr buffer, gaddr mode) {
    (void)mode;

    /* An interface run watches which sectors the game reads. */
    if (openrac_cdvd_read_hook != NULL) {
        openrac_cdvd_read_hook(sector, count);
    }

    /* OPENRAC_TRACE_CD=1: each read, to see where the game's data lands. */
    if (openrac_env_string("OPENRAC_TRACE_CD") != NULL) {
        fprintf(
            stderr, "[debug] CD read %u sectors at %u -> %08x\n", count, sector, (unsigned)buffer
        );
    }

    /* With no extracted disc the read fails, and the game keeps retrying. */
    if (!openrac_disc_available()) {
        last_error = 0x01; /* any non-zero error: the game retries */
        return 0;
    }

    refresh_virtuals();

    /* With no virtual sectors the whole read is one read of the disc's files. */
    if (virtual_count == 0) {
        /* A sector the extracted files do not cover fails the read. */
        if (!openrac_disc_read((uint64_t)sector * SECTOR, G(buffer), (uint64_t)count * SECTOR)) {
            fprintf(stderr, "[error] disc read of %u sectors at %u failed\n", count, sector);
            last_error = 0x32;
            return 0;
        }

        apply_patches(sector, count, (unsigned char*)G(buffer));
        last_error = 0;
        return 1;
    }

    /* Reads may cross from the disc's sectors into mod-owned virtual sectors.
     * Resolve sector by sector so mixed reads preserve the disc bytes too. */
    for (unsigned i = 0; i < count; ++i) {
        unsigned char* dst = (unsigned char*)G(buffer) + (size_t)i * SECTOR;
        int mapped = virtual_sector(sector + i, dst);

        /* A virtual run's file failed: the read fails as a disc error would. */
        if (mapped < 0) {
            last_error = 0x32;
            return 0;
        }

        /* A virtual run held the sector, so the disc is not read for it. */
        if (mapped > 0) {
            continue;
        }

        /* A sector the extracted files do not cover fails the read. */
        if (!openrac_disc_read((uint64_t)(sector + i) * SECTOR, dst, SECTOR)) {
            fprintf(stderr, "[error] disc read of sector %u failed\n", sector + i);
            last_error = 0x32;
            return 0;
        }
    }

    apply_patches(sector, count, (unsigned char*)G(buffer));
    last_error = 0;

    return 1;
}

/* sceCdSync: 0 is "done" (every read is). */
int openrac_lib_sceCdSync(int mode) {
    (void)mode;
    return 0;
}

/* sceCdGetError */
int openrac_lib_sceCdGetError(void) {
    return last_error;
}

/* sceCdBreak */
int openrac_lib_sceCdBreak(void) {
    return 1;
}

/* Returns `v` (0 to 99) in binary-coded decimal, a digit per nibble, as the console's clock
 * gives it. */
static uint8_t bcd(int v) {
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

/* The time the clock reads, pinned: OPENRAC_CLOCK's "YYYY-MM-DD hh:mm:ss" (a T between the date
 * and the time also reads), or 2000-01-01 00:00:00 in a run that records or replays its pad; zero
 * when the host's own time is read. The game stamps saves and its progress records in RAM
 * (rac2's g_saveClock, 0x1A7360, at every level load) with it, so a host clock made two runs of
 * the same inputs differ in memory from the first load on. */
/* Fills `out` with the pinned time. 1 when the time is pinned, 0 when the host's time is used. */
static int pinned_clock(struct tm* out) {
    const char* text = openrac_env_string("OPENRAC_CLOCK");
    int year = 2000, month = 1, day = 1, hour = 0, minute = 0, second = 0;

    /* OPENRAC_CLOCK, when set, gives the time; otherwise recording or replaying pins it to 2000. */
    if (text != NULL && *text != '\0') {
        char between = 0;

        /* Seven fields with a space or a T between date and time, or the variable is ignored. */
        if (sscanf(
                text, "%d-%d-%d%c%d:%d:%d", &year, &month, &day, &between, &hour, &minute, &second
            ) != 7
            || (between != ' ' && between != 'T')) {
            /* Set once a malformed OPENRAC_CLOCK has been reported: once a run. */
            static int warned = 0;

            /* The clock is read often; the warning goes to the log only once. */
            if (!warned) {
                warned = 1;
                fprintf(
                    stderr,
                    "OPENRAC_CLOCK: \"%s\" is not YYYY-MM-DD hh:mm:ss; the host's time is used\n",
                    text
                );
            }

            return 0;
        }
    } else if (openrac_env_string("OPENRAC_RECORD") == NULL
               && openrac_env_string("OPENRAC_REPLAY") == NULL) {
        return 0;
    }

    memset(out, 0, sizeof *out);
    out->tm_year = year - 1900;
    out->tm_mon = month - 1;
    out->tm_mday = day;
    out->tm_hour = hour;
    out->tm_min = minute;
    out->tm_sec = second;

    return 1;
}

/* sceCdReadClock: the console's clock, in BCD: status, second, minute, hour,
 * a pad byte, day, month, year (two digits). The host's local time, unless pinned_clock pins it. */
int openrac_lib_sceCdReadClock(gaddr clock) {
    struct tm local;

    /* Without a pinned time the clock is the host's local time. */
    if (!pinned_clock(&local)) {
        time_t now = time(NULL);
#if defined(_WIN32)
        localtime_s(&local, &now);
#else
        localtime_r(&now, &local);
#endif
    }

    uint8_t* c = (uint8_t*)G(clock);

    c[0] = 0;
    c[1] = bcd(local.tm_sec);
    c[2] = bcd(local.tm_min);
    c[3] = bcd(local.tm_hour);
    c[4] = 0;
    c[5] = bcd(local.tm_mday);
    c[6] = bcd(local.tm_mon + 1);
    c[7] = bcd(local.tm_year % 100);

    return 1;
}
