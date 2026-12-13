/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: the collision queries checked against the kernels' own instructions
 * (OPENRAC_COLL_CHECK, a developer's switch).
 *
 * The kernels are Insomniac's hand-written EE and VU0 code: both decompilations keep them as
 * assembly, and collision.c is the port's C for them. hostgen also translates that assembly
 * (asmc.py, from the player's disc, hostgen.json "asm" "shadows") into openrac_shadow_<kind>, which
 * the game never calls. With the switch on, each query runs both ways from the same state:
 *
 * 1. the translation first: every block of game memory it reads or writes (16 bytes each) is kept
 *    as it was before its first touch (openrac_shadow_ptr, which its loads and stores go through),
 *    and so are the CollOutput's pose cache, the scratchpad and VU0;
 * 2. what it left is kept, then everything is put back (collision.c's own state too);
 * 3. collision.c runs, and the result, those blocks, the pose cache and the hit registers are
 *    compared with the translation's. The game goes on with collision.c's.
 *
 * OPENRAC_COLL_CHECK=N also compares all of main memory every Nth query (the slow way, for writes
 * outside the translation's blocks). Differences go to stderr, "[coll-check]", with a tally.
 */
#include "collision_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/ee.h"
#include "openrac/host_env.h"

/* hostgen's translations, 0 where it had no assembly (asm_shadows.c). */
extern void* const openrac_shadow_coll_line_fn;
extern void* const openrac_shadow_coll_line_boot_fn;
extern void* const openrac_shadow_coll_sphere_fn;
extern void* const openrac_shadow_coll_capsule_fn;
extern void* const openrac_shadow_coll_sphere_mobys_fn;
extern void* const openrac_shadow_coll_hero_groups_fn;

/* The translations' C types, one for each form of query. */
typedef int (*LineFn)(uint32_t, uint32_t, int, int, int);
typedef int (*SphereFn)(float, uint32_t, int, uint32_t);
typedef int (*CapsuleFn)(float, float, uint32_t, int, int);
typedef int (*MobysFn)(float, uint32_t, int, uint32_t, uint32_t);
typedef int (*GroupsFn)(float, uint32_t);

/* The kinds' names in the log, by RAC_COLL_* index. */
static const char* const NAMES[RAC_COLL_KINDS] =
    {"line", "sphere", "capsule", "sphere-mobys", "hero-groups", "boot line"};

/* The translation of query `kind`, 0 where hostgen had none. */
static void* shadow_of(int kind) {
    /* Each kind has its own translation; an unknown kind has none. */
    switch (kind) {
        case RAC_COLL_LINE:
            return openrac_shadow_coll_line_fn;
        case RAC_COLL_LINE_BOOT:
            return openrac_shadow_coll_line_boot_fn;
        case RAC_COLL_SPHERE:
            return openrac_shadow_coll_sphere_fn;
        case RAC_COLL_CAPSULE:
            return openrac_shadow_coll_capsule_fn;
        case RAC_COLL_SPHERE_MOBYS:
            return openrac_shadow_coll_sphere_mobys_fn;
        case RAC_COLL_HERO_GROUPS:
            return openrac_shadow_coll_hero_groups_fn;
        default:
            return NULL;
    }
}

/* Runs the translation of query `kind` with the query's arguments, called through its C type. */
static int run_shadow(int kind, const RacCollArgs* a) {
    void* fn = shadow_of(kind);

    /* Each kind takes its arguments in its own order; the two line queries share a form. */
    switch (kind) {
        case RAC_COLL_LINE:
        case RAC_COLL_LINE_BOOT:
            return ((LineFn)fn)(a->u[0], a->u[1], (int)a->u[2], (int)a->u[3], (int)a->u[4]);
        case RAC_COLL_SPHERE:
            return ((SphereFn)fn)(a->f[0], a->u[0], (int)a->u[1], a->u[2]);
        case RAC_COLL_CAPSULE:
            return ((CapsuleFn)fn)(a->f[0], a->f[1], a->u[0], (int)a->u[1], (int)a->u[2]);
        case RAC_COLL_SPHERE_MOBYS:
            return ((MobysFn)fn)(a->f[0], a->u[0], (int)a->u[1], a->u[2], a->u[3]);
        case RAC_COLL_HERO_GROUPS:
            return ((GroupsFn)fn)(a->f[0], a->u[0]);
        default:
            return 0;
    }
}

/* ---- The blocks the translation touches ---- */

/* One 16-byte block of game memory the translation touched: as it was before, and as it left it. */
typedef struct {
    gaddr at;
    uint8_t before[16];
    uint8_t after[16];
} Block;

/* The translation's run: whether its accesses are logged, which blocks it touched (a bit each)
 * and their contents. Only the game thread uses them. */
static int g_logging;
static uint8_t* g_seen; /* a bit for each 16-byte block of main memory */
static Block* g_blocks;
static size_t g_count, g_cap;

/* ---- The scratchpad's DMA ----
 *
 * The line and volume kernels bring the collision tree's cells into the scratchpad by DMA (to SPR,
 * channel 9: CHCR 0x1000D400, MADR +0x10, QWC +0x20, SADR +0x80) and wait for the start bit to
 * clear. The port has no DMA controller, so a transfer started here finishes at the translation's
 * next access to memory, before it can look. (collision.c reads the tree where it is.) */
#define DMA_TO_SPR 0x1000D400u
#define DMA_FROM_SPR 0x1000D000u

/* Finishes a transfer the translation started on DMA channel `ch`: to the scratchpad with
 * `to_spr`, else from it. */
static void dma_channel(gaddr ch, int to_spr) {
    uint32_t* chcr = &GREF(uint32_t, ch);

    /* A channel whose start bit is clear has nothing in flight. */
    if (!(*chcr & 0x100u)) {
        return;
    }

    /* A chained transfer (mode bits) is not modelled; it is said once. */
    if ((*chcr >> 2 & 3u) != 0) {
        static int said;

        /* Said once a session. */
        if (!said++) {
            fprintf(stderr, "[coll-check] a chained DMA to the scratchpad: not modelled\n");
        }
    }

    uint32_t qwc = GREF(uint32_t, ch + 0x20) & 0xFFFFu;
    uint32_t madr = GREF(uint32_t, ch + 0x10) & 0x01FFFFF0u;
    uint32_t sadr = GREF(uint32_t, ch + 0x80) & 0x3FF0u;

    /* Copy the transfer a quadword at a time; the scratchpad address wraps at 16 KB. */
    for (; qwc > 0; --qwc, madr += 16, sadr = (sadr + 16) & 0x3FF0u) {
        /* The channel decides the direction. */
        if (to_spr) {
            memcpy(G(GUEST_SCRATCHPAD + sadr), G(madr), 16);
        } else {
            memcpy(G(madr), G(GUEST_SCRATCHPAD + sadr), 16);
        }
    }

    GREF(uint32_t, ch + 0x10) = madr;
    GREF(uint32_t, ch + 0x80) = sadr;
    GREF(uint32_t, ch + 0x20) = 0;
    *chcr &= ~0x100u;
}

/* asm_shadows.c reaches game memory through this (its OPENRAC_EE_PTR). */
void* openrac_shadow_ptr(gaddr a) {
    /* Transfers finish before the translation's next access. */
    if (g_logging) {
        dma_channel(DMA_TO_SPR, 1);
        dma_channel(DMA_FROM_SPR, 0);
    }

    /* Only main memory is logged; the first touch of each block keeps it as it was. */
    if (g_logging && a < GUEST_RAM_SIZE) {
        const gaddr b = a >> 4;

        /* A block not yet touched. */
        if (!(g_seen[b >> 3] & (1u << (b & 7)))) {
            g_seen[b >> 3] |= (uint8_t)(1u << (b & 7));

            /* The block list is full: double it. */
            if (g_count == g_cap) {
                g_cap = g_cap ? 2 * g_cap : 4096;
                g_blocks = realloc(g_blocks, g_cap * sizeof *g_blocks);
            }

            Block* k = &g_blocks[g_count++];

            k->at = b << 4;
            memcpy(k->before, G(k->at), 16);
        }
    }

    return G(a);
}

/* ---- Regions written outside the translation's own stores (its callees') ---- */

/* How many regions a check keeps whole. */
enum {
    REGIONS = 5
};

/* A region a check keeps whole: where it is, how big, and its bytes before and after the
 * translation. */
typedef struct {
    const char* name;
    gaddr at;
    uint32_t size;
    uint8_t* before;
    uint8_t* after;
} Region;

/* The regions of the query being checked. Only the game thread uses them. */
static Region g_regions[REGIONS];

/* Points the regions at the query's CollOutput, pose cache, DMA channels and scratchpad, and
 * keeps each as it is before the run. */
static void regions_set(int kind) {
    const gaddr out = rac1_coll_output(kind == RAC_COLL_LINE_BOOT);

    const gaddr spec[REGIONS][2] = {
        {out, 0x80},                          /* CollOutput */
        {GREF(uint32_t, out + 8), 0x40},      /* the pose cache's entries */
        {GREF(uint32_t, out + 4), 8 * 0x800}, /* their joints */
        {0x1000D000u, 0x500},                 /* the scratchpad's DMA channels */
        {GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE},
    };
    static const char* const names[REGIONS] =
        {"output", "pose tags", "pose joints", "dma", "scratchpad"};

    /* Each region: its place, its size (none for a pose cache not set up) and its bytes now. */
    for (int r = 0; r < REGIONS; ++r) {
        Region* g = &g_regions[r];

        g->name = names[r];
        g->at = spec[r][0];
        g->size = spec[r][0] != 0 ? spec[r][1] : 0;

        /* The copies are made once, at the scratchpad's size, the largest region's. */
        if (g->before == NULL) {
            g->before = malloc(GUEST_SCRATCHPAD_SIZE);
            g->after = malloc(GUEST_SCRATCHPAD_SIZE);
        }

        memcpy(g->before, G(g->at), g->size);
    }
}

/* A pose cache entry's second word: the kernel's $7 when it stores it, which after a pose is what
 * the pose routine (C here) left in that register: known to neither side. No code reads it. */
static int unknown_word(gaddr a) {
    const gaddr tags = g_regions[1].at;

    return g_regions[1].size != 0 && a >= tags && a < tags + 0x40 && (a - tags) % 8 == 4;
}

/* ---- The tally ---- */

/* The tally: checked, differing and unchecked queries per kind, what differed, and how much is
 * printed. Only the game thread uses them. */
static unsigned long g_calls[RAC_COLL_KINDS], g_bad[RAC_COLL_KINDS], g_unchecked[RAC_COLL_KINDS];
static unsigned long g_why[8];
static const char* const WHY[8] =
    {"result", "memory", "output", "pose tags", "pose joints", "scratchpad", "registers", "deep"};
static unsigned long g_printed[RAC_COLL_KINDS], g_total;
static unsigned long g_deep_every;
static unsigned long g_print_max = 400;

/* Prints the tally: each kind's differing and checked queries, then what differed. */
static void tally(void) {
    fprintf(stderr, "[coll-check] tally:");

    /* Each kind: differing out of checked. */
    for (int k = 0; k < RAC_COLL_KINDS; ++k) {
        fprintf(stderr, " %s %lu/%lu", NAMES[k], g_bad[k], g_calls[k]);

        /* A kind some of whose queries could not be checked. */
        if (g_unchecked[k]) {
            fprintf(stderr, " (%lu unchecked)", g_unchecked[k]);
        }
    }

    fprintf(stderr, "; differing in:");

    /* Each part that ever differed, with its count. */
    for (int w = 0; w < 8; ++w) {
        /* A part that never differed is not named. */
        if (g_why[w]) {
            fprintf(stderr, " %s %lu", WHY[w], g_why[w]);
        }
    }

    fprintf(stderr, "\n");
}

int rac1_coll_check_on(void) {
    const char* v = openrac_env_string("OPENRAC_COLL_CHECK");

    /* Unset, empty or 0: the check is off. */
    if (v == NULL || *v == '\0' || strcmp(v, "0") == 0) {
        return 0;
    }

    g_deep_every = strtoul(v, NULL, 10);

    /* 1 turns the check on without the deep comparison. */
    if (g_deep_every == 1) {
        g_deep_every = 0; /* "1" is on, without the deep comparison */
    }

    const char* m = openrac_env_string("OPENRAC_COLL_CHECK_PRINT");

    /* OPENRAC_COLL_CHECK_PRINT caps how many differences are printed. */
    if (m != NULL) {
        g_print_max = strtoul(m, NULL, 10);
    }

    g_seen = calloc(GUEST_RAM_SIZE / 16 / 8, 1);
    atexit(tally);
    fprintf(
        stderr,
        "[coll-check] on: collision.c against the kernels' translations (%s)%s\n",
        openrac_shadow_coll_capsule_fn != NULL ? "built from the disc" : "none built: no assembly",
        g_deep_every ? ", all memory every few queries" : ""
    );

    return 1;
}

/* Prints the arguments of query `kind`, at the head of its differences. */
static void say_args(int kind, const RacCollArgs* a) {
    fprintf(stderr, "[coll-check]   %s #%lu", NAMES[kind], g_calls[kind]);

    /* Each kind's arguments in its own form. */
    switch (kind) {
        case RAC_COLL_LINE:
        case RAC_COLL_LINE_BOOT:
            fprintf(
                stderr,
                " a (%.4f %.4f %.4f) b (%.4f %.4f %.4f) flags %#x ignore %#x template %#x\n",
                (double)GREF(float, a->u[0]),
                (double)GREF(float, a->u[0] + 4),
                (double)GREF(float, a->u[0] + 8),
                (double)GREF(float, a->u[1]),
                (double)GREF(float, a->u[1] + 4),
                (double)GREF(float, a->u[1] + 8),
                a->u[2],
                a->u[3],
                a->u[4]
            );
            break;
        /* The volume queries: radius, height, centre and their other words. */
        default: {
            const gaddr c = a->u[0];
            fprintf(
                stderr,
                " r %.4f h %.4f at (%.4f %.4f %.4f) words %#x %#x %#x\n",
                (double)a->f[0],
                (double)a->f[1],
                (double)GREF(float, c),
                (double)GREF(float, c + 4),
                (double)GREF(float, c + 8),
                a->u[1],
                a->u[2],
                a->u[3]
            );
            break;
        }
    }
}

/* One difference, said (up to the print limit) and counted once per query and kind of place. */
static int differ(int kind, const RacCollArgs* a, int* said, int why, const char* fmt, ...)
    __attribute__((format(printf, 5, 6)));

#include <stdarg.h>

static int differ(int kind, const RacCollArgs* a, int* said, int why, const char* fmt, ...) {
    /* Each part is counted once a query. */
    if (!(said[0] & (1 << why))) {
        said[0] |= 1 << why;
        g_why[why]++;
    }

    /* At most 6 lines a query, and the print limit a kind. */
    if (g_printed[kind] < g_print_max && said[1] < 6) {
        /* The first line of a query's report gives its arguments. */
        if (said[1] == 0) {
            say_args(kind, a);
        }

        said[1]++;
        g_printed[kind]++;
        va_list ap;

        va_start(ap, fmt);
        fprintf(stderr, "[coll-check]     ");
        vfprintf(stderr, fmt, ap);
        fprintf(stderr, "\n");
        va_end(ap);
    }

    return 1;
}

/* Reports each word of `size` bytes at `at` where the kernel's (`want`) and the port's (`got`)
 * differ, but the pose cache's unknown words. */
static void compare_bytes(
    int kind,
    const RacCollArgs* a,
    int* said,
    int why,
    const char* what,
    gaddr at,
    const uint8_t* want,
    const uint8_t* got,
    uint32_t size
) {
    /* Word by word. */
    for (uint32_t o = 0; o < size; o += 4) {
        uint32_t w, g;
        memcpy(&w, want + o, 4);
        memcpy(&g, got + o, 4);

        /* A differing word, unless neither side can know it. */
        if (w != g && !unknown_word(at + o)) {
            float wf, gf;
            memcpy(&wf, &w, 4);
            memcpy(&gf, &g, 4);
            differ(
                kind,
                a,
                said,
                why,
                "%s %#x: kernel %08x (%g), port %08x (%g)",
                what,
                at + o,
                w,
                (double)wf,
                g,
                (double)gf
            );
        }
    }
}

int rac1_coll_check(int kind, const RacCollArgs* a) {
    g_calls[kind]++;
    g_total++;

    /* A kind with no translation runs the port's query alone. */
    if (shadow_of(kind) == NULL) {
        g_unchecked[kind]++;
        return rac1_coll_host(kind, a);
    }

    size_t state_size;

    rac1_coll_state(NULL, NULL, &state_size);
    uint8_t state[1024];

    /* State larger than the buffer kept for it: not checked. */
    if (state_size > sizeof state) {
        g_unchecked[kind]++;
        return rac1_coll_host(kind, a);
    }

    rac1_coll_state(state, NULL, &state_size);
    const openrac_vu0_state vu_before = openrac_vu0;

    regions_set(kind);
    const int deep = g_deep_every && g_total % g_deep_every == 0;

    static uint8_t *ram_before, *ram_kernel;

    /* The deep comparison's copies of main memory are made once, at the first deep query. */
    if (deep && ram_before == NULL) {
        ram_before = malloc(GUEST_RAM_SIZE);
        ram_kernel = malloc(GUEST_RAM_SIZE);
    }

    /* Keep all of main memory before the translation runs. */
    if (deep) {
        memcpy(ram_before, G(0), GUEST_RAM_SIZE);
    }

    /* The kernel's own instructions. A start bit the port's other code left set (nothing clears it
     * there) is no transfer of this kernel's: cleared (the channels are put back after). */
    GREF(uint32_t, DMA_TO_SPR) &= ~0x100u;
    GREF(uint32_t, DMA_FROM_SPR) &= ~0x100u;
    g_count = 0;
    g_logging = 1;
    const int want = run_shadow(kind, a);

    g_logging = 0;
    const openrac_vu0_state vu_kernel = openrac_vu0;

    /* Keep each touched block as the translation left it. */
    for (size_t i = 0; i < g_count; ++i) {
        memcpy(g_blocks[i].after, G(g_blocks[i].at), 16);
    }

    /* Keep each region as the translation left it. */
    for (int r = 0; r < REGIONS; ++r) {
        memcpy(g_regions[r].after, G(g_regions[r].at), g_regions[r].size);
    }

    /* Keep all of main memory as the translation left it. */
    if (deep) {
        memcpy(ram_kernel, G(0), GUEST_RAM_SIZE);
    }

    /* Put back, newest first (a region can hold a block). */
    for (int r = REGIONS - 1; r >= 0; --r) {
        memcpy(G(g_regions[r].at), g_regions[r].before, g_regions[r].size);
    }

    /* Put each touched block back, newest first, and forget it was touched. */
    for (size_t i = g_count; i-- > 0;) {
        memcpy(G(g_blocks[i].at), g_blocks[i].before, 16);
        const gaddr b = g_blocks[i].at >> 4;

        g_seen[b >> 3] &= (uint8_t)~(1u << (b & 7));
    }

    /* Put all of main memory back. */
    if (deep) {
        memcpy(G(0), ram_before, GUEST_RAM_SIZE);
    }

    openrac_vu0 = vu_before;
    rac1_coll_state(NULL, state, &state_size);

    /* The port's. */
    const int got = rac1_coll_host(kind, a);

    int said[2] = {0, 0};

    /* The two runs returned different results. */
    if (want != got) {
        differ(kind, a, said, 0, "result: kernel %d, port %d", want, got);
    }

    /* Each block the translation touched, as each run left it. */
    for (size_t i = 0; i < g_count; ++i) {
        compare_bytes(
            kind, a, said, 1, "memory", g_blocks[i].at, g_blocks[i].after, G(g_blocks[i].at), 16
        );
    }

    /* The scratchpad is the kernels' working space; the port does not keep it (collision.c). */
    for (int r = 0; r < REGIONS - 2; ++r) {
        compare_bytes(
            kind,
            a,
            said,
            2 + r,
            g_regions[r].name,
            g_regions[r].at,
            g_regions[r].after,
            G(g_regions[r].at),
            g_regions[r].size
        );
    }
    /* The hit registers the port keeps: vf25..vf29 whole, and vf2's w. */
    const uint32_t (*vf)[4] = rac1_coll_vf();

    /* vf2 and vf25 to vf29: the registers the port keeps. */
    for (int r = 2; r < 30; ++r) {
        /* vf3 to vf24 are the kernels' working registers. */
        if (r > 2 && r < 25) {
            continue;
        }

        /* vf2's w only; the hit registers' four lanes. */
        for (int l = r == 2 ? 3 : 0; l < 4; ++l) {
            uint32_t k;

            memcpy(&k, &vu_kernel.vf[r][l], 4);

            /* The lane differs. */
            if (k != vf[r][l]) {
                differ(
                    kind, a, said, 6, "vf%d.%c: kernel %08x, port %08x", r, "xyzw"[l], k, vf[r][l]
                );
            }
        }
    }

    /* The deep comparison: all of main memory, as each run left it. */
    if (deep) {
        const uint8_t* now = G(0);

        /* Word by word, reported only where they differ. */
        for (uint32_t o = 0; o < GUEST_RAM_SIZE; o += 4) {
            /* A word that differs. */
            if (memcmp(now + o, ram_kernel + o, 4) != 0) {
                compare_bytes(kind, a, said, 7, "all memory", o, ram_kernel + o, now + o, 4);
            }
        }
    }

    /* A query with any difference counts as bad. */
    if (said[0]) {
        g_bad[kind]++;
    }

    /* The tally every 5000 queries, as well as at exit. */
    if (g_total % 5000 == 0) {
        tally();
    }

    return got;
}
