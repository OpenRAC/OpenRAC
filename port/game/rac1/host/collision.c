/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: the collision queries, the game's hand-written EE + VU0 kernels, as the port's
 * own C on the game's memory (hostgen.json, "host_functions"):
 *
 * | kernel | PAL | here |
 * |---|---|---|
 * | CollLine_Fix, segment query | level func_L00_001EFFF0 (and the pieces after it), boot func_001EFE10 | coll_line |
 * | sphere query | func_L00_001F10E0 | coll_volume (no height) |
 * | vertical capsule (the hero's body) | func_L00_001F1D20 | coll_volume (height) |
 * | sphere against mobys only | func_L00_001F2BE8 | func_L00_001F2BE8 |
 * | sphere against the hero-only groups | func_L00_001F34F0 | func_L00_001F34F0 |
 *
 * Adapted from ReRAC (crates/rc-game/src/collision_query.rs and collision_query/mobys.rs, its
 * docs/plan/collision_queries.md; ISC License, Copyright (c) 2026 ReRAC contributors), which ported
 * the same kernels of the US release operation by operation. What differs here: the kernels read the
 * level's collision tree, the moby grid, the moby records and their class collision blobs straight from
 * the game's memory (PAL addresses below, read from the PAL kernels), write CollOutput, the moby query
 * stamp (+0x9C), the hit records and coll_sphere_mobys's list as the game does, and do their float work
 * in the units' arithmetic (openrac/ps2float.h: rounded toward zero, every add through the
 * adder that cuts the smaller operand to one bit below the larger one's last place first),
 * reading the moby fields in the kernels' order (a moby the kernel leaves out has nothing more
 * read).
 *
 * The joint primitives of posed classes (kinds 2 and 4: a sphere on a joint, a capsule between two;
 * most creatures are made of them) take their joints through the kernels' 8-entry pose cache at
 * CollOutput +4/+8/+0xC, as retail does; a miss calls func_L00_00254218 to pose the moby into the
 * cache, as retail does (the port's is host/render_native.c's, its own evaluator). The scratchpad
 * copies the kernels leave behind are not made.
 *
 * The kernels keep the hit in vector registers and store them whole, w lanes included; the lanes
 * no kernel computes hold what the vector unit had, and are written as such: g_vf, the registers
 * as the kernels leave them (the hit triangle's carry over from one query to the next, as a
 * primitive hit leaves them untouched). The port has no vector unit, so they hold what the
 * kernels left there (other code using VU0 in between is not modelled).
 */
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "collision_check.h"
#include "collision_notes.h"
#include "openrac/ee.h"
#include "openrac/game_host.h"
#include "openrac/host_env.h"
#include "openrac/ps2float.h"
#include "rac1.h"

#pragma STDC FENV_ACCESS ON

/* ---- Where each program keeps what the kernels read (from the PAL kernels' code) ---- */

typedef struct {
    gaddr
        out; /* CollOutput: +0 the level's collision tree, +0x10 query stamp, +0x14 hit log index */
    gaddr mobys; /* the word holding the moby array's address */
    gaddr grid;  /* retail: 64x64 {u16 block, s8 count, u8 capacity}, lists at +0x4000 */
    gaddr hits;  /* the moby hit log, 64 records of 0x40 */
    gaddr list;  /* coll_sphere_mobys's list of mobys */
    gaddr hero;  /* the word holding the hero-collision section's address */
} Ctx;

/* Level 0's program (the level kernels name D_L00_00173F40, gp-0x6C68, D_L00_0019BB60, D_L00_00178200,
 * D_L00_00178000 and gp-0x7608; $gp is 0x166D00); in another level, that level's copies of them
 * (OPENRAC_LDATA, guest.h). */
static const Ctx LEVEL0 =
    {RAC1_LADDR(00, 0x00173F40u),
     RAC1_LADDR(00, 0x00160098u),
     RAC1_LADDR(00, 0x0019BB60u),
     RAC1_LADDR(00, 0x00178200u),
     RAC1_LADDR(00, 0x00178000u),
     RAC1_LADDR(00, 0x0015F6F8u)};
/* The executable's own copy of the line query (D_00194200, gp-0x6CE8, D_001B7A60, D_001984C0). */
static const Ctx BOOT =
    {RAC1_ADDR(0x00194200u),
     RAC1_ADDR(0x00160018u),
     RAC1_ADDR(0x001B7A60u),
     RAC1_ADDR(0x001984C0u),
     0,
     0};

#define U8(a) GREF(uint8_t, (a))
#define S8(a) GREF(int8_t, (a))
#define U16(a) GREF(uint16_t, (a))
#define S16(a) GREF(int16_t, (a))
#define U32(a) GREF(uint32_t, (a))
#define S32(a) GREF(int32_t, (a))
#define F32(a) GREF(float, (a))

/* ---- The VU's arithmetic on host floats ---- */

static inline uint32_t fb(float f) {
    uint32_t u;

    memcpy(&u, &f, 4);
    return u;
}

static inline float fbits(uint32_t u) {
    float f;

    memcpy(&f, &u, 4);
    return f;
}

/* The units' add, subtract and multiply: openrac/ps2float.h's (the model of assets/ps2_float.h):
 * the adder cuts the smaller operand to one bit below the larger one's last place (25 or more
 * places below, it is dropped whole) and every result is cut to 24 bits; an exponent of 0 is zero,
 * one of 255 an ordinary number, an overflow saturates. */
static inline float fadd(float a, float b) {
    return openrac_ps2_add(a, b);
}

static inline float fsub(float a, float b) {
    return openrac_ps2_sub(a, b);
}

static inline float fmul(float a, float b) {
    return openrac_ps2_mul(a, b);
}

/* The sign bit, which the kernels test (bltz after qmfc2): -0 counts as negative. */
static inline int neg(float f) {
    return (fb(f) >> 31) != 0;
}

/* The bits as a signed integer above zero (bgtz on the word): positive and not +0. */
static inline int gtz(float f) {
    return (int32_t)fb(f) > 0;
}

/* vmini / vmax compare sign and magnitude. */
static inline int32_t fkey(float f) {
    const uint32_t u = fb(f);

    return (u >> 31) ? -(int32_t)(u & 0x7FFFFFFFu) : (int32_t)u;
}

static inline float fmin2(float a, float b) {
    return fkey(b) < fkey(a) ? b : a;
}

static inline float fmax2(float a, float b) {
    return fkey(b) > fkey(a) ? b : a;
}

/* vdiv: the truncated quotient; a zero divisor gives the largest number of the quotient's sign. */
static inline float fdiv(float a, float b) {
    return openrac_ps2_div(a, b);
}

/* vsqrt: the root of the magnitude, truncated (host/hand.c's, as the hand-written vector
 * routines'). */
float game_openrac_sqrt(float x);

static inline float fsqrt(float a) {
    return game_openrac_sqrt(a);
}

/* vftoi0: truncation toward zero, saturating by the sign (an exponent of 255 too), as the FPU's
 * cvt.w.s. */
static inline int32_t ftoi0(float f) {
    return openrac_ps2_ftoi(f);
}

typedef struct {
    float v[3];
} V3;

static inline V3 v3(float x, float y, float z) {
    V3 r = {{x, y, z}};

    return r;
}

static inline V3 vld(gaddr a) {
    return v3(F32(a), F32(a + 4), F32(a + 8));
}

static inline V3 vadd(V3 a, V3 b) {
    return v3(fadd(a.v[0], b.v[0]), fadd(a.v[1], b.v[1]), fadd(a.v[2], b.v[2]));
}

static inline V3 vsub(V3 a, V3 b) {
    return v3(fsub(a.v[0], b.v[0]), fsub(a.v[1], b.v[1]), fsub(a.v[2], b.v[2]));
}

static inline V3 vmul(V3 a, V3 b) {
    return v3(fmul(a.v[0], b.v[0]), fmul(a.v[1], b.v[1]), fmul(a.v[2], b.v[2]));
}

static inline V3 vmuls(V3 a, float s) {
    return v3(fmul(a.v[0], s), fmul(a.v[1], s), fmul(a.v[2], s));
}

/* a + b * s per lane, the product rounded first. */
static inline V3 vmadds(V3 a, V3 b, float s) {
    return v3(
        fadd(a.v[0], fmul(b.v[0], s)), fadd(a.v[1], fmul(b.v[1], s)), fadd(a.v[2], fmul(b.v[2], s))
    );
}

/* vopmula / vopmsub: a x b, both products rounded before the subtraction. */
static inline V3 cross(V3 a, V3 b) {
    return v3(
        fsub(fmul(a.v[1], b.v[2]), fmul(b.v[1], a.v[2])),
        fsub(fmul(a.v[2], b.v[0]), fmul(b.v[2], a.v[0])),
        fsub(fmul(a.v[0], b.v[1]), fmul(b.v[0], a.v[1]))
    );
}

/* (x + y) + z of the products. */
static inline float dot(V3 a, V3 b) {
    const V3 p = vmul(a, b);

    return fadd(fadd(p.v[0], p.v[1]), p.v[2]);
}

static inline V3 vzero(void) {
    return v3(0.0f, 0.0f, 0.0f);
}

#define K1024 1024.0f
#define INV1024 (1.0f / 1024.0f)

/* 0x3F7FDF3B: the sphere and capsule "best distance" shrink. */
static float best_shrink(void) {
    const uint32_t u = 0x3F7FDF3Bu;
    float f;

    memcpy(&f, &u, 4);
    return f;
}

/* ---- The level's collision tree ---- */

/* The cell lookup (func_001EFD70 and its level copy): the leaf word of cell (x, y, z), 0 for none. */
static uint32_t cell_word(gaddr mesh, int x, int y, int z) {
    int i = z - U16(mesh);

    if (i < 0 || (int)U16(mesh + 2) - i <= 0) {
        return 0;
    }

    const uint16_t root_entry = U16(mesh + 4 + 2 * i);
    gaddr slab;

    if (root_entry != 0 && openrac_guest_ram_size > GUEST_RAM_SIZE && mesh >= 0x40
        && U32(mesh - 0x40 + 16) == 0x54434C52u) {
        const gaddr block = mesh - 0x40;
        const uint32_t table_at = U32(block + 20);
        const gaddr block_ram = openrac_guest_ram_address(block);

        if (block_ram > openrac_guest_ram_size || table_at > openrac_guest_ram_size - block_ram
            || openrac_guest_ram_size - block_ram - table_at < 4) {
            return 0;
        }

        const gaddr table = block + table_at;
        const uint32_t count = U32(table);

        if (count != U16(mesh + 2) || root_entry > count
            || 4u + 4u * (uint64_t)count > openrac_guest_ram_size - (block_ram + table_at)) {
            return 0;
        }

        slab = U32(table + 4u * root_entry);
        const uint32_t hero_at = U32(block + 4);
        const gaddr mesh_ram = openrac_guest_ram_address(mesh);

        if (slab == 0 || mesh_ram > openrac_guest_ram_size
            || slab > openrac_guest_ram_size - mesh_ram
            || openrac_guest_ram_size - mesh_ram - slab < 4
            || (hero_at != 0 && (hero_at < 0x40u || slab >= hero_at - 0x40u))) {
            return 0;
        }
    } else {
        slab = (gaddr)root_entry * 4;
    }

    if (slab == 0) {
        return 0;
    }

    slab += mesh;
    i = y - U16(slab);

    if (i < 0 || (int)U16(slab + 2) - i <= 0) {
        return 0;
    }

    gaddr row = U32(slab + 4 + 4 * i);

    if (row == 0) {
        return 0;
    }

    row += mesh;
    i = x - U16(row);

    if (i < 0 || (int)U16(row + 2) - i <= 0) {
        return 0;
    }

    return U32(row + 4 + 4 * i);
}

static int collision_has_extended_tree(gaddr mesh) {
    return openrac_guest_ram_size > GUEST_RAM_SIZE && mesh >= 0x40
           && (U32(mesh - 0x40 + 8) == 0x49434C52u || U32(mesh - 0x40 + 16) == 0x54434C52u);
}

typedef struct {
    gaddr leaf;
    gaddr vertices;
    gaddr faces;
    int nv;    /* vertices (byte +2) */
    int nf;    /* faces (halfword +0) */
    int nq;    /* quads (byte +3) */
    gaddr qv3; /* the quads' fourth indices */
    int extended;
} Cell;

/* A cell to test: the leaf of a non-zero word with vertices. */
static int cell_open(gaddr mesh, uint32_t word, Cell* c) {
    if (word == 0) {
        return 0;
    }

    c->extended = 0;

    if (openrac_guest_ram_size > GUEST_RAM_SIZE && mesh >= 0x40) {
        uint32_t leaf_offset = word >> 8;
        const gaddr block = mesh - 0x40;
        const int indexed = U32(block + 8) == 0x49434C52u;

        if (indexed) {
            const uint32_t table_at = U32(block + 12);
            const gaddr block_ram = openrac_guest_ram_address(block);

            if (block_ram > openrac_guest_ram_size || table_at > openrac_guest_ram_size - block_ram
                || openrac_guest_ram_size - block_ram - table_at < 4) {
                return 0;
            }

            const gaddr table = block + table_at;
            const uint32_t count = U32(table);
            const uint32_t index = word >> 8;
            const uint64_t table_bytes = 4u + 4u * (uint64_t)count;

            if (count > 0xffffffu || index == 0 || index > count
                || table_bytes > openrac_guest_ram_size - (block_ram + table_at)) {
                return 0;
            }

            leaf_offset = U32(table + 4u * index);
        }

        if ((word & 0xff) != 0) {
            c->leaf = mesh + (indexed ? leaf_offset : word >> 8);
            c->nv = U8(c->leaf + 2);
            c->nf = U16(c->leaf);
            c->nq = U8(c->leaf + 3);
            c->vertices = c->leaf + 4;
            c->faces = c->vertices + 4 * (gaddr)c->nv;
            c->qv3 = c->faces + 4 * (gaddr)c->nf;
            return c->nv != 0;
        }

        const uint32_t hero_at = U32(block + 4);

        if (hero_at != 0 && (hero_at < 0x40u || leaf_offset >= hero_at - 0x40u)) {
            return 0;
        }

        const gaddr mesh_ram = openrac_guest_ram_address(mesh);

        if (mesh_ram > openrac_guest_ram_size || leaf_offset > openrac_guest_ram_size - mesh_ram
            || openrac_guest_ram_size - mesh_ram - leaf_offset < 16) {
            return 0;
        }

        c->leaf = mesh + leaf_offset;

        if (U32(c->leaf) != 0x58434C52u) {
            return 0;
        }

        const uint32_t bytes = U32(c->leaf + 4);
        const uint32_t nv = U32(c->leaf + 8);
        const uint32_t nf = U32(c->leaf + 12);
        const uint64_t needed = 16u + 4u * (uint64_t)nv + 16u * (uint64_t)nf;
        const gaddr leaf_ram = openrac_guest_ram_address(c->leaf);

        if (bytes < 16 || (bytes & 15) != 0 || needed > bytes || nv > INT32_MAX || nf > INT32_MAX
            || leaf_ram > openrac_guest_ram_size || bytes > openrac_guest_ram_size - leaf_ram) {
            return 0;
        }

        if (hero_at != 0 && bytes > hero_at - 0x40u - leaf_offset) {
            return 0;
        }

        c->nv = (int)nv;
        c->nf = (int)nf;
        c->nq = 0;
        c->vertices = c->leaf + 16;
        c->faces = c->vertices + 4u * nv;
        c->qv3 = 0;
        c->extended = 1;
        return c->nv != 0;
    }

    c->leaf = mesh + (word >> 8);
    c->nv = U8(c->leaf + 2);

    if (c->nv == 0) {
        return 0;
    }
    /* The leaf stores a halfword face count. Retail's vector loop walks its low byte (lbu), and
     * its quads' fourth indices follow every face (the halfword): kept so in the console's arena.
     * An expanded (modded) arena walks the whole halfword, so an edited cell may exceed 255 faces. */
    c->nf = openrac_guest_ram_size > GUEST_RAM_SIZE ? U16(c->leaf) : U8(c->leaf);
    c->nq = U8(c->leaf + 3);
    c->vertices = c->leaf + 4;
    c->faces = c->vertices + 4 * (gaddr)c->nv;
    c->qv3 = c->faces + 4 * (gaddr)U16(c->leaf);

    return 1;
}

typedef struct {
    V3 p;          /* offset from the cell centre, x1024 */
    uint32_t code; /* per axis: bit 0 below the query box, bit 1 above */
} Vert;

static Vert g_verts_small[2048];
static Vert* g_verts = g_verts_small;
static Vert* g_verts_allocated;
static size_t g_verts_capacity = 2048;

static int ensure_verts(size_t count, int allow_growth) {
    if (count <= g_verts_capacity) {
        return 1;
    }

    /* Grow scratch only for expanded sessions; the format and query loops use signed int indices. */
    if ((!allow_growth && openrac_guest_ram_size <= GUEST_RAM_SIZE) || count > INT32_MAX
        || count > SIZE_MAX / sizeof(*g_verts)) {
        return 0;
    }

    size_t capacity = g_verts_capacity * 2;

    if (capacity < count) {
        capacity = count;
    }

    if (capacity > INT32_MAX) {
        capacity = count;
    }

    if (capacity > SIZE_MAX / sizeof(*g_verts)) {
        capacity = count;
    }

    if (capacity > SIZE_MAX / sizeof(*g_verts)) {
        return 0;
    }

    Vert* grown = realloc(g_verts_allocated, capacity * sizeof(*grown));

    if (grown == NULL) {
        return 0;
    }

    g_verts_allocated = grown;
    g_verts = grown;
    g_verts_capacity = capacity;

    return 1;
}

/* ---- What the kernels leave in vector registers they do not compute ----
 *
 * g_vf: VU0's vf registers as bits, as far as the kernels' stores take lanes they do not compute:
 * vf2's w and vf25..vf29 (the hit registers, below). The sphere, capsule and hero-group kernels
 * store the push-out from vf2, whose w lane is the w of the last quadword loaded into vf2 whole: a
 * decoded mesh vertex (its fourth halfword), a face's second vertex (the outcode word the kernel
 * keeps in its w; the line query's too), a primitive record's +0xC or a joint's w; the line
 * query's cell walk turns it into the start's z x1024 (vmr32 three times); the sphere-moby and
 * hero-group kernels start by moving a whole GPR into vf2, whose upper half (w) no code here knows:
 * taken as 0. The port follows those loads (g_vf2w) where the kernels make them. These are the
 * program's own VU0 registers, so the code after a query sees what the kernel left there. */
#define g_vf ((uint32_t (*)[4])openrac_vu0.vf)
#define g_vf2w (g_vf[2][3])

/* What the sphere and capsule kernels' register $7 holds when a pose-cache miss stores it (the
 * entry's second word): the moby grid's address from the start of the moby pass, then, for each
 * moby with a mesh, the vertex pass's last "above in x" bit (0 or 2, the first vertex of the last
 * pair) and the face pass's last step: a face's second vertex's outcode word, its surface test
 * ((flags >> 8 ^ type) & 0x1F), the capsule's top's plane distance (without flag 0x10), 0 past it
 * (the sphere) or past the plane point (the capsule: the low word of a shifted register), and the x
 * product of its first edge test (cross(p, e1).x * n.x) past the distance test; the capsule's test
 * of a primitive between two joints leaves 0. After a pose (func_L00_00254218) it holds that
 * routine's leftover, a halfword of the moby's animation key as it unpacks it: taken as 0, what it
 * mostly is. */
static uint32_t g_r7;

/* xyz of a vec4 in game memory, and its w. */
static void vstw(gaddr a, V3 v, uint32_t w) {
    F32(a) = v.v[0];
    F32(a + 4) = v.v[1];
    F32(a + 8) = v.v[2];
    U32(a + 0xC) = w;
}

/* The cell's vertices as halfwords (x << 6, y << 6, z << 4) and their outcodes against [lo, hi]
 * with 16-bit wrapping compares (psubh). The decode loads two vertices at a time into vf1 / vf2, w
 * zero. */
static int decode_vertices(const Cell* c, const int16_t lo[3], const int16_t hi[3]) {
    if (!ensure_verts((size_t)c->nv, openrac_guest_ram_size > GUEST_RAM_SIZE)) {
        return 0;
    }

    g_vf2w = 0;

    for (int i = 0; i < c->nv; ++i) {
        const uint32_t w = U32(c->vertices + 4 * (gaddr)i);

        const int32_t f[3] =
            {((int32_t)(w << 22)) >> 22, ((int32_t)(w << 12)) >> 22, ((int32_t)w) >> 20};
        const int16_t h[3] = {(int16_t)(f[0] << 6), (int16_t)(f[1] << 6), (int16_t)(f[2] << 4)};
        uint32_t code = 0;

        for (int k = 0; k < 3; ++k) {
            const int below = (int16_t)(h[k] - lo[k]) < 0;
            const int above = (int16_t)(hi[k] - h[k]) < 0;

            code |= (uint32_t)(below | (above << 1)) << (8 * k);
        }

        g_verts[i].p = v3((float)h[0], (float)h[1], (float)h[2]);
        g_verts[i].code = code;
    }

    return 1;
}

/* Triangle j of the cell walk: the faces as (v0, v1, v2), then the first nq again as (v0, v2, v3). */
static int cell_triangle(const Cell* c, int j, int v[3], int* type) {
    const gaddr faces = c->faces;

    if (j < c->nf) {
        if (c->extended) {
            const gaddr f = faces + 16 * (gaddr)j;

            v[0] = (int)U32(f);
            v[1] = (int)U32(f + 4);
            v[2] = (int)U32(f + 8);
            *type = U8(f + 12);

            if (v[0] < 0 || v[1] < 0 || v[2] < 0 || v[0] >= c->nv || v[1] >= c->nv
                || v[2] >= c->nv) {
                return 0;
            }
        } else {
            const gaddr f = faces + 4 * (gaddr)j;

            v[0] = U8(f);
            v[1] = U8(f + 1);
            v[2] = U8(f + 2);
            *type = U8(f + 3);
        }

        return 1;
    }

    j -= c->nf;

    if (j < c->nq) {
        const gaddr f = faces + 4 * (gaddr)j;

        v[0] = U8(f);
        v[1] = U8(f + 2);
        v[2] = U8(c->qv3 + (gaddr)j);
        *type = U8(f + 3);
        return 1;
    }

    return 0;
}

/* A moby whose bounding sphere is not finite (its update produced a NaN, which the console's floats
 * cannot hold: they saturate) is in no query, rather than in every one (a NaN never compares as
 * outside), as the follow camera's line would otherwise be blocked by it everywhere. */
static int unbounded(gaddr m) {
    return !isfinite(F32(m)) || !isfinite(F32(m + 4)) || !isfinite(F32(m + 8))
           || !isfinite(F32(m + 0xC));
}

/* Logs the first deleted moby (state 0x80 and up) a query meets on the grid. DeleteMoby takes a
 * moby off the grid at once, so this should never happen; once it did in expanded RAM, and dead
 * enemies stayed solid. Like retail, the query still reads the moby. */
static void warn_if_deleted(gaddr m) {
    static int warned;

    /* A live moby, or one warning a session is already out. */
    if (U8(m + 0x20) < 0x80 || warned) {
        return;
    }

    char line[128];

    warned = 1;
    snprintf(
        line,
        sizeof line,
        "deleted moby left on the collision grid: class %d, state 0x%02x",
        GREF(int16_t, m + 0xA6),
        U8(m + 0x20)
    );
    openrac_game_warn(line);
}

/* Query flags 0x80 (type bit 7) and 0x20 (surface id == (flags >> 8) & 0x1F) leave a face out. */
static inline int face_excluded(uint32_t fl, int ty) {
    return (fl & 0x80 & (uint32_t)ty) != 0
           || ((fl & 0x20) != 0 && (((fl >> 8) ^ (uint32_t)ty) & 0x1F) == 0);
}

/* ---- The running best hit ---- */

/* The hit registers: vf25 the point, vf26 the normal, vf27..vf29 the hit triangle (g_vf). The
 * kernels set the triangle's on a face hit only and scale them in place when they store a hit, and
 * they keep their values from one kernel to the next as the vector unit's registers do: a primitive
 * hit stores the triangle the last stored hit left there, scaled once more (the line query loads
 * its endpoints into vf28 / vf29 first, their w lanes cleared, then their integers). No kernel
 * computes their w lanes. */
static void vf_set(int r, V3 v) {
    for (int k = 0; k < 3; ++k) {
        g_vf[r][k] = fb(v.v[k]);
    }
}

typedef struct {
    int have;
    int32_t kind; /* 0x1000 | face type, or -(primitive record address) */
    V3 point, normal;
    uint32_t tri[3][3]; /* vf27..vf29's xyz: the registers as the query starts, until a face hit */
    gaddr moby;
} Best;

static void best_start(Best* b) {
    memset(b, 0, sizeof *b);

    for (int i = 0; i < 3; ++i) {
        memcpy(b->tri[i], g_vf[27 + i], sizeof b->tri[i]);
    }
}

static void record(
    Best* b, int ty, V3 point, V3 normal, V3 v0, V3 e1, V3 e2, V3 centre, gaddr moby
) {
    const V3 v0abs = vadd(v0, centre);

    b->have = 1;
    b->kind = 0x1000 + ty;
    b->point = vadd(point, v0abs);
    b->normal = vadd(normal, vzero()); /* moved in as n + vf0: a -0 lane becomes +0 */
    const V3 tri[3] = {v0abs, vadd(e1, v0abs), vadd(e2, v0abs)};

    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 3; ++k) {
            b->tri[i][k] = fb(tri[i].v[k]);
        }
    }

    b->moby = moby;
}

/* CollOutput from the hit registers vf25..vf29, stored whole (sqc2): the point and the triangle
 * times 2^-shift (vmulx.xyz; the triangle's registers keep it so scaled), the w lanes as the
 * registers hold them. */
static void write_out(gaddr out, const Best* b, int shift) {
    const float k = ldexpf(1.0f, -shift);

    vf_set(25, vmuls(b->point, k));
    vf_set(26, b->normal);

    for (int i = 0; i < 3; ++i) {
        for (int l = 0; l < 3; ++l) {
            g_vf[27 + i][l] = fb(fmul(fbits(b->tri[i][l]), k));
        }
    }

    static const gaddr at[5] = {0x20, 0x40, 0x50, 0x60, 0x70};

    for (int r = 0; r < 5; ++r) {
        for (int l = 0; l < 4; ++l) {
            U32(out + at[r] + 4 * (gaddr)l) = g_vf[25 + r][l];
        }
    }

    U32(out + 0x18) = b->moby;
    S32(out + 0x1C) = b->kind;
}

/* The stamp of a new query (CollOutput +0x10): -1 when it has run out (the kernel returns 0). */
static int64_t new_stamp(gaddr out) {
    const int32_t s = S32(out + 0x10);

    if (s < 0) {
        return -1;
    }

    S32(out + 0x10) = s + 1;

    return s + 1;
}

/* ---- Mobys ---- */

static inline gaddr moby_at(const Ctx* x, unsigned idx) {
    return U32(x->mobys) + idx * 0x100u;
}

/* Cell (gx, gy) of the moby grid: its moby indices and how many. */
static gaddr grid_cell(const Ctx* x, unsigned gx, unsigned gy, int* count) {
    if (openrac_guest_ram_size > GUEST_RAM_SIZE) {
        return rac1_expanded_grid_cell(gx, gy, count);
    }

    const gaddr cell = x->grid + gx * 4 + gy * 0x100;

    *count = S8(cell + 2);

    return x->grid + 0x4000 + (gaddr)U16(cell) * 32;
}

typedef struct {
    gaddr m, blob;
    int joints;               /* the joint count the query takes (+0 with flag 0x4, else +2) */
    int32_t vb;               /* the mesh's vertex bytes (+0xC) */
    uint32_t primitive_bytes; /* low 31 bits are the size; high bit selects OpenRAC's u16 indices */
    int extended_indices;
    V3 pos;     /* +0x10 x1024 */
    V3 rows[3]; /* +0xC0, +0xD0, +0xE0 */
    float s;    /* +0x2C */
    int nverts, nfaces;
    gaddr verts, faces;
} MobyColl;

/* What the kernels read of a moby that passed the bounding-sphere test, first: the class blob's
 * joint count for the query and its mesh's vertex bytes. A posed class (joints) is left out, before
 * anything else of it is read, when its vertex bytes equal the "no flag 0x2" bit (`beq`: 0 with
 * flag 0x2, a mesh-only query and no mesh). */
static int moby_head(gaddr m, uint32_t fl, MobyColl* c) {
    c->m = m;
    c->blob = U32(m + 0x94);
    c->joints = U16(c->blob + ((fl & 0x4) ? 0 : 2));
    c->primitive_bytes = U32(c->blob + 4);
    c->extended_indices = (c->primitive_bytes & 0x80000000u) != 0;
    c->primitive_bytes &= 0x7fffffffu;
    c->vb = S32(c->blob + 0xC);

    return c->joints == 0 || c->vb != ((fl & 0x2) == 0 ? 1 : 0);
}

/* Then, past the pose cache: the moby's position, rows and scale. */
static void moby_pose(MobyColl* c) {
    const gaddr m = c->m;

    c->pos = vmuls(vld(m + 0x10), K1024);
    c->rows[0] = vld(m + 0xC0);
    c->rows[1] = vld(m + 0xD0);
    c->rows[2] = vld(m + 0xE0);
    c->s = F32(m + 0x2C);
}

/* With a mesh (vb != 0): where its vertices and faces are (the primitives' bytes, +4, before them;
 * the face bytes, +8, after them). */
static void moby_mesh(MobyColl* c) {
    c->nverts = c->vb / 8;
    c->verts = c->blob + 0x10 + (gaddr)c->primitive_bytes;
    c->faces = c->verts + (gaddr)c->vb;
    c->nfaces = S32(c->blob + 8) / (c->extended_indices ? 8 : 4);
}

/* All of it in the order coll_sphere_mobys reads it. */
static void moby_coll(gaddr m, uint32_t fl, MobyColl* c) {
    moby_head(m, fl, c);
    moby_pose(c);
    c->nverts = c->nfaces = 0;

    if (c->vb != 0) {
        moby_mesh(c);
    }
}

/* vmulax ACC, r0, v; vmadday ACC, r1, v; vmaddz d, r2, v. */
static inline V3 rot(const V3 r[3], V3 v) {
    V3 o;

    for (int l = 0; l < 3; ++l) {
        o.v[l] =
            fadd(fadd(fmul(r[0].v[l], v.v[0]), fmul(r[1].v[l], v.v[1])), fmul(r[2].v[l], v.v[2]));
    }

    return o;
}

/* The blob's mesh vertices relative to the moby's position, outcodes against [lo, hi] by sign. The
 * kernels transform two at a time and load the next pair ahead (vf2 the second, its fourth halfword
 * as w): after the last pair, the pair past it. */
static int moby_mesh_verts(const MobyColl* c, V3 lo, V3 hi) {
    V3 rs[3];

    for (int r = 0; r < 3; ++r) {
        rs[r] = vmuls(c->rows[r], c->s);
    }
    /* The console's arena reads at most 2048 vertices (the retail buffer); an expanded one all. */
    const int expanded = c->extended_indices || openrac_guest_ram_size > GUEST_RAM_SIZE;
    const int n = expanded || c->nverts < 2048 ? c->nverts : 2048;

    if (n < 0 || !ensure_verts((size_t)n, expanded)) {
        return 0;
    }

    for (int i = 0; i < n; ++i) {
        const gaddr v = c->verts + 8 * (gaddr)i;
        const V3 p = rot(rs, v3((float)S16(v), (float)S16(v + 2), (float)S16(v + 4)));
        uint32_t code = 0;

        for (int k = 0; k < 3; ++k) {
            const int below = neg(fsub(p.v[k], lo.v[k]));
            const int above = neg(fsub(hi.v[k], p.v[k]));

            code |= (uint32_t)(below | (above << 1)) << (8 * k);
        }

        g_verts[i].p = p;
        g_verts[i].code = code;
    }

    if (c->nverts > 0 && n > 0) {
        g_vf2w = (uint32_t)(int32_t)S16(c->verts + 16 * (gaddr)((c->nverts + 1) / 2) + 14);
        g_r7 = g_verts[2 * ((n + 1) / 2 - 1)].code & 2;
    }

    return n;
}

/* Face i of the blob, unless culled by its outcodes or the flags (face_excluded, step by step: one
 * past the outcodes has its vertices loaded). */
static int moby_face(const MobyColl* c, int n, int i, uint32_t fl, Vert* v, int* ty) {
    const gaddr f = c->faces + (c->extended_indices ? 8u : 4u) * (gaddr)i;
    const int a = c->extended_indices ? U16(f) : U8(f);
    const int b = c->extended_indices ? U16(f + 2) : U8(f + 1);
    const int d = c->extended_indices ? U16(f + 4) : U8(f + 2);

    *ty = U8(f + (c->extended_indices ? 6u : 3u));

    if (a >= n || b >= n || d >= n) {
        return 0;
    }

    v[0] = g_verts[a];
    v[1] = g_verts[b];
    v[2] = g_verts[d];
    g_r7 = v[1].code;

    if ((v[0].code & v[1].code & v[2].code) != 0) {
        return 0;
    }

    g_vf2w = v[1].code;

    if ((fl & 0x80 & (uint32_t)*ty) != 0) {
        return 0;
    }

    g_r7 = ((fl >> 8) ^ (uint32_t)*ty) & 0x1F;

    return (fl & 0x20) == 0 || g_r7 != 0;
}

/* The primitives a query tests (none with flag 0x2 or without primitive bytes, +4): the records
 * from the blob's +0x10 on, up to the one that ends the list (mask bit 15), each unless moby +0x98
 * disables it (bit i, the first 32) or its mask lacks the query's bit (bit 0 with flag 0x4, bit 1
 * without). Returns the next record to test from *i (0 to start), 0 past the last. */
#define PRIMS_MAX 0x400

static gaddr next_prim(const MobyColl* c, uint32_t fl, int* i, int* last) {
    if (*i == 0 && ((fl & 0x2) != 0 || c->primitive_bytes == 0)) {
        return 0;
    }

    const uint32_t disable = U32(c->m + 0x98);
    const int sel = (fl & 0x4) ? 1 : 2;
    /* The console's arena walks up to PRIMS_MAX records, to the one that ends the list; an
     * expanded one to the end of the blob's records. */
    const int expanded = c->extended_indices || openrac_guest_ram_size > GUEST_RAM_SIZE;
    const uint32_t primitive_count = expanded ? c->primitive_bytes / 0x20u : PRIMS_MAX;

    while (!*last && (uint32_t)*i < primitive_count) {
        const int k = (*i)++;
        const gaddr p = c->blob + 0x10 + 0x20 * (gaddr)k;
        const int16_t mask = S16(p + 2);

        *last = mask < 0;

        if ((k < 32 && ((disable >> k) & 1) != 0) || (sel & mask) == 0) {
            continue;
        }

        return p;
    }

    return 0;
}

/* ---- Joints: the kernels' pose cache ----
 *
 * The joints of posed classes come through 8 entries in CollOutput: +4 their buffers (0x800 bytes,
 * a joint's position in 0x10, model units), +8 the entries ({key, word}), +0xC the entry the next
 * miss fills. The key is the moby's +0xA8, which its matrix rebuild bumps, so a moby whose matrix
 * is not rebuilt is tested in the pose it was cached in. A miss poses the moby's first `count`
 * joints into the entry's buffer (func_L00_00254218 with it); the entry's second word is whatever
 * the kernel's register $7 holds: the line query's stamp, in the sphere and capsule kernels g_r7.
 */
#define JOINT_MAX 0x7F
#define JOINT_SLOT 0x800
/* The buffer the kernel reads joints from (its $16): the last moby's with joints, none (zeros)
 * before. */
static gaddr g_joints;

/* Poses the first `count` joints of moby m into dest: the kernels' call of func_L00_00254218 (moby,
 * count, the entry's buffer), which leaves each joint's position in the scratchpad and in dest,
 * 0x10 bytes a joint (the port's: host/render_native.c, the chain evaluator); the kernel then reads
 * them there, the same as in dest. The scratchpad is put back as it was (the kernels' scratchpad
 * copies are not made). */
static void pose_into(gaddr m, int count, gaddr dest) {
    static uint8_t kept[JOINT_MAX * 0x40];

    if (count > JOINT_MAX) {
        count = JOINT_MAX;
    }

    const gaddr spr = 0x70000000u;

    memcpy(kept, G(spr), (size_t)count * 0x40);
    func_L00_00254218(m, count, (int)dest);
    memcpy(G(spr), kept, (size_t)count * 0x40);
}

/* The moby's joints for a query that tests `count` of them (none: the buffer stays the last one's).
 */
static void moby_joints(const Ctx* x, const MobyColl* c, int count, uint32_t word) {
    if (count == 0) {
        return;
    }

    const uint32_t key = U32(c->m + 0xA8);
    const gaddr tags = U32(x->out + 8), data = U32(x->out + 4);

    for (gaddr e = 0; e < 8; ++e) {
        if (U32(tags + 8 * e) == key) {
            g_joints = data + JOINT_SLOT * e;
            return;
        }
    }

    const uint32_t e = U32(x->out + 0xC);

    U32(x->out + 0xC) = (e + 1) & 7;
    U32(tags + 8 * e) = key;
    U32(tags + 8 * e + 4) = word;
    g_joints = data + JOINT_SLOT * e;
    pose_into(c->m, count, g_joints);
    g_r7 = 0;
}

/* Joint j of the buffer (an index past it reads as zeros, where the kernel would read on). */
static inline gaddr joint_addr(int j) {
    return g_joints != 0 && j >= 0 && j < JOINT_SLOT / 0x10 ? g_joints + 0x10 * (gaddr)j : 0;
}

static inline V3 joint_at(int j) {
    const gaddr a = joint_addr(j);

    return a != 0 ? vld(a) : v3(0.0f, 0.0f, 0.0f);
}

static inline uint32_t joint_w(int j) {
    const gaddr a = joint_addr(j);

    return a != 0 ? U32(a + 0xC) : 0;
}

/* The sphere / capsule kernels' primitive point nearest the query point (a capsule's base) and its
 * radius: kind 1 a sphere, 2 a sphere on a joint, 3 a vertical cylinder, any other a capsule
 * between two joints. All but kind 1 load vf2 whole: the record's first quadword, the capsule its
 * second joint. */
static int vol_prim(const MobyColl* c, gaddr p, V3 cq, int capsule, V3* cc, float* rad) {
    const int kind = S8(p);
    const float s = c->s;

    if (kind == 1) {
        const V3 q = vld(p + 0x10);

        *cc = vadd(rot(c->rows, vmuls(q, s)), c->pos);
        *rad = fmul(F32(p + 0x1C), s);
        return 1;
    }

    g_vf2w = (kind == 2 || kind == 3) ? U32(p + 0xC) : joint_w(S16(p + 6));

    if (kind == 2) {
        const V3 v = vadd(joint_at(S32(p + 4)), vld(p + 0x10));

        *cc = vadd(rot(c->rows, vmuls(v, s)), c->pos);
        *rad = fmul(F32(p + 0xC), s);
        return 1;
    }

    if (kind == 3) {
        const V3 q = vld(p + 0x10);
        V3 o = vadd(rot(c->rows, vmuls(q, s)), c->pos);
        const float top = fadd(o.v[2], fmul(F32(p + 4), s));

        o.v[2] = fmin2(top, fmax2(o.v[2], cq.v[2]));
        *cc = o;
        *rad = fmul(F32(p + 0x1C), s);
        return 1;
    }

    const V3 a = vadd(rot(c->rows, vmuls(joint_at(S16(p + 4)), s)), c->pos);
    const V3 b = vadd(rot(c->rows, vmuls(joint_at(S16(p + 6)), s)), c->pos);
    const V3 e = vsub(b, a);
    const V3 w = vsub(cq, a);

    *rad = fmul(F32(p + 0xC), s);

    if (!capsule) {
        const float t = fmin2(fmax2(fadd(0.0f, fdiv(dot(w, e), dot(e, e))), 0.0f), 1.0f);

        *cc = vadd(a, vmuls(e, t));
        return 1;
    }
    /* A capsule query: the closest point in x/y, or the base's height clamped to the segment when
     * the segment is upright (|e.xy|^2 <= 1), the top taken again as e + a. */
    g_r7 = 0; /* qmfc2 of the upright test, shifted up a word */
    const float wd = fadd(fmul(w.v[0], e.v[0]), fmul(w.v[1], e.v[1]));
    const float ee = fadd(fmul(e.v[0], e.v[0]), fmul(e.v[1], e.v[1]));

    if (!neg(fsub(1.0f, fabsf(ee)))) {
        V3 o = a;

        o.v[2] = fmin2(fadd(e.v[2], a.v[2]), fmax2(a.v[2], cq.v[2]));
        *cc = o;
    } else {
        const float t = fmin2(fmax2(fadd(0.0f, fdiv(wd, ee)), 0.0f), 1.0f);

        *cc = vmadds(a, e, t);
    }

    return 1;
}

/* The closest point of the primitive sphere (cc, rad) to c, its offset from cc and d^2, when r + rad
 * reaches c and d^2 <= best. */
static int vol_prim_test(
    V3 c, float r, V3 cc, float rad, float best, V3* pt, V3* off, float* d2out
) {
    const float rr = fadd(r, rad);
    V3 e = vsub(cc, c);
    const float rr2 = fmul(rr, rr);
    const float d2 = dot(e, e);
    const float s = fsub(rr2, d2);
    const float dist = fadd(0.0f, fsqrt(d2));

    if (neg(s)) {
        return 0;
    }

    const float q = fadd(0.0f, fdiv(1.0f, dist));
    const float k = fmin2(fmul(dist, 1.0f), rad);
    const V3 o = vmuls(vmuls(vsub(c, cc), q), k);
    const V3 p = vadd(cc, o);

    e = vsub(p, c);
    const float dd = dot(e, e);

    if (neg(fsub(best, dd))) {
        return 0;
    }

    *pt = p;
    *off = o;
    *d2out = dd;

    return 1;
}

static void prim_best(Best* b, gaddr prim, V3 point, V3 normal, gaddr moby) {
    b->have = 1;
    b->kind = -(int32_t)prim;
    b->point = vadd(point, vzero()); /* moved in as vf0 + x: a -0 lane becomes +0 */
    b->normal = vadd(normal, vzero());
    b->moby = moby; /* the triangle (+0x50..+0x70) stays as the previous hit left it */
}

/* ---- Triangle tests ---- */

/* Line against one triangle: (t, P - v0, N, e1, e2) when the segment crosses it strictly before best. */
static int line_tri(
    uint32_t fl,
    V3 d,
    V3 a_rel,
    V3 b_rel,
    V3 v0,
    V3 v1,
    V3 v2,
    float best_t,
    float* tq,
    V3* pp,
    V3* nn,
    V3* e1o,
    V3* e2o
) {
    const V3 e1 = vsub(v1, v0);
    const V3 e2 = vsub(v2, v0);
    const V3 n = cross(e2, e1);
    const float dn = dot(d, n);
    const float s0 = dot(vsub(v0, a_rel), n);
    const float s1 = dot(vsub(v0, b_rel), n);
    const float q = fdiv(s0, dn);

    if ((fl & 0x10) == 0 && (!neg(s0) || !gtz(s1))) {
        return 0;
    }

    if (neg(s0) == neg(s1)) {
        return 0;
    }

    const V3 p = vmadds(vsub(a_rel, v0), d, q);
    const float c0 = dot(cross(p, e1), n);
    const float c1 = dot(cross(e2, p), n);
    const float c2 = dot(cross(vsub(p, e1), vsub(e2, e1)), n);
    const float margin = fsub(best_t, q);

    if (neg(c0) || neg(c1) || neg(c2) || !gtz(margin)) {
        return 0;
    }

    *tq = q;
    *pp = p;
    *nn = n;
    *e1o = e1;
    *e2o = e2;

    return 1;
}

/* Closest point on edge A -> B to p: t = ((p - A).(B - A)) / |B - A|^2 clamped to [0, 1]. */
static V3 edge_point(V3 p, V3 a, V3 b) {
    const V3 ba = vsub(b, a);
    float t = fdiv(dot(vsub(p, a), ba), dot(ba, ba));

    t = fmin2(fmax2(fadd(0.0f, t), 0.0f), 1.0f);
    return vmadds(a, ba, t);
}

/* The sphere / capsule triangle tail: p is the plane projection with squared plane distance d2; the
 * first failing edge test moves it to the closest point of that edge, measured again from `from`. */
static int closest_on_triangle(
    V3 p, float d2, V3 from, V3 e1, V3 e2, V3 n, float best, V3* out, float* d2o
) {
    if (neg(fsub(best, d2))) {
        return 0;
    }

    const float c0 = dot(cross(p, e1), n);
    const float c1 = dot(cross(e2, p), n);
    const float c2 = dot(cross(vsub(p, e1), vsub(e2, e1)), n);

    V3 a, b;

    if (neg(c0)) {
        a = vzero();
        b = e1;
    } else if (neg(c1)) {
        a = e2;
        b = vzero();
    } else if (!neg(c2)) {
        *out = p;
        *d2o = d2;
        return 1;
    } else {
        a = e1;
        b = e2;
    }

    const V3 q = edge_point(p, a, b);
    const V3 diff = vsub(q, from);
    const float dd = dot(diff, diff);

    if (neg(fsub(best, dd))) {
        return 0;
    }

    *out = q;
    *d2o = dd;

    return 1;
}

/* Sphere against one triangle: closest point - v0, d^2, N, e1, e2 when d^2 <= best. */
static int sphere_tri(
    uint32_t fl,
    V3 c_rel,
    V3 v0,
    V3 v1,
    V3 v2,
    float best,
    V3* pt,
    float* d2o,
    V3* no,
    V3* e1o,
    V3* e2o
) {
    const V3 e1 = vsub(v1, v0);
    const V3 e2 = vsub(v2, v0);
    const V3 w = vsub(c_rel, v0);
    const V3 n = cross(e2, e1);
    const float s = dot(w, n);
    const float nn = dot(n, n);
    const float q = fdiv(s, nn);

    g_r7 = 0;

    if ((fl & 0x10) == 0 && neg(s)) {
        return 0;
    }

    const V3 nq = vmuls(n, q);
    const V3 p = vmadds(w, vsub(vzero(), n), q);
    const V3 sq = vmul(nq, nq);
    const float d2 = fadd(fadd(sq.v[0], sq.v[1]), sq.v[2]);

    if (!neg(fsub(best, d2))) {
        g_r7 = fb(fmul(cross(p, e1).v[0], n.v[0]));
    }

    if (!closest_on_triangle(p, d2, w, e1, e2, n, best, pt, d2o)) {
        return 0;
    }

    *no = n;
    *e1o = e1;
    *e2o = e2;

    return 1;
}

/* Capsule (base c_rel, height h, x1024) against one triangle. */
static int capsule_tri(
    uint32_t fl,
    V3 c_rel,
    float h,
    V3 v0,
    V3 v1,
    V3 v2,
    float best,
    V3* pt,
    float* d2o,
    V3* no,
    V3* e1o,
    V3* e2o
) {
    const V3 e1 = vsub(v1, v0);
    const V3 e2 = vsub(v2, v0);
    const V3 bot = vsub(c_rel, v0);
    V3 top = bot;

    top.v[2] = fadd(top.v[2], h);
    const V3 n = cross(e2, e1);
    const float sb = dot(bot, n);
    const float st = dot(top, n);

    if ((fl & 0x10) == 0) {
        g_r7 = fb(st);

        if (neg(sb) && neg(st)) {
            return 0;
        }
    }

    const float nn = dot(n, n);

    V3 axis, nq;
    float pz = 0.0f;
    int from_pz = 0;

    if ((int32_t)((fb(n.v[2]) & 0x7FFFFFFFu) - 0x3F800000u) < 0) {
        pz = 0.0f; /* a vertical face: the height of v0 */
        from_pz = 1;
    } else {
        const float q = fdiv(sb, fmul(h, n.v[2]));
        const float b1z = fsub(bot.v[2], e1.v[2]);
        const float b2z = fsub(bot.v[2], e2.v[2]);
        const float t1z = fsub(top.v[2], e1.v[2]);
        const float t2z = fsub(top.v[2], e2.v[2]);

        if (!neg(bot.v[2]) && !neg(b1z) && !neg(b2z)) {
            axis = bot;
            nq = vmuls(n, fdiv(sb, nn));
        } else if (neg(top.v[2]) && neg(t1z) && neg(t2z)) {
            axis = top;
            nq = vmuls(n, fdiv(st, nn));
        } else {
            /* The axis meets the plane at X = (base.xy, base.z - h Q). */
            const V3 x = v3(bot.v[0], bot.v[1], fsub(bot.v[2], fmul(h, q)));
            const float c0 = dot(cross(x, e1), n);
            const float c1 = dot(cross(e2, x), n);
            const float c2 = dot(cross(vsub(x, e1), vsub(e2, e1)), n);
            V3 p;

            if (neg(c0)) {
                p = edge_point(x, vzero(), e1);
            } else if (neg(c1)) {
                p = edge_point(x, e2, vzero());
            } else if (neg(c2)) {
                p = edge_point(x, e1, e2);
            } else {
                p = x;
            }

            pz = p.v[2];
            from_pz = 1;
        }
    }

    if (from_pz) {
        const float k = fmax2(fmin2(fsub(pz, bot.v[2]), h), 0.0f);

        axis = v3(bot.v[0], bot.v[1], fadd(k, bot.v[2]));
        nq = vmuls(n, fdiv(dot(axis, n), nn));
    }

    const V3 sq = vmul(nq, nq);
    const float d2 = fadd(fadd(sq.v[0], sq.v[1]), sq.v[2]);
    const V3 p = vsub(axis, nq);

    g_r7 = neg(fsub(best, d2)) ? 0 : fb(fmul(cross(p, e1).v[0], n.v[0]));

    if (!closest_on_triangle(p, d2, axis, e1, e2, n, best, pt, d2o)) {
        return 0;
    }

    *no = n;
    *e1o = e1;
    *e2o = e2;

    return 1;
}

/* ---- CollLine_Fix ---- */

typedef struct {
    float t;  /* entry parameter */
    int c[3]; /* cell */
} LineCell;

#define DDA_MAX 256
#define EXTENDED_DDA_MAX 32768
static LineCell g_list[3 * EXTENDED_DDA_MAX + 2];

/* `vmini`/`vmax` of the endpoints and the [0, 1024)^3 test from the MAC sign flags, in two steps:
 * the low corner not below 0, the high corner below 1024. */
static int in_world_lo(V3 a, V3 b) {
    for (int k = 0; k < 3; ++k) {
        if (neg(fsub(fmin2(a.v[k], b.v[k]), 0.0f))) {
            return 0;
        }
    }

    return 1;
}

static int in_world_hi(V3 a, V3 b, int extended) {
    const float limit = extended ? 131072.0f : K1024;

    for (int k = 0; k < 3; ++k) {
        if (!neg(fsub(fmax2(a.v[k], b.v[k]), limit))) {
            return 0;
        }
    }

    return 1;
}

/* vftoi0.xyzw into register r: its lanes' integers, kept as bits (w: 0 x1024). */
static void vf_int(int r, V3 v) {
    for (int k = 0; k < 3; ++k) {
        g_vf[r][k] = (uint32_t)ftoi0(v.v[k]);
    }

    g_vf[r][3] = 0;
}

/* The DDA cell list: entries (t, cell) in walk order, without the 1.0 terminator; -1 for a zero-length
 * segment (the query then returns no hit and skips the moby pass). */
static int line_cell_list(V3 a1024, V3 b1024) {
    int ia[3], ib[3], s[3], e[3];

    for (int k = 0; k < 3; ++k) {
        ia[k] = ftoi0(a1024.v[k]);
        ib[k] = ftoi0(b1024.v[k]);
        s[k] = (int)((uint32_t)ia[k] >> 12);
        e[k] = (int)((uint32_t)ib[k] >> 12);
    }

    g_list[0].t = 0.0f;
    memcpy(g_list[0].c, s, sizeof s);

    if (s[0] == e[0] && s[1] == e[1] && s[2] == e[2]) {
        if (ia[0] == ib[0] && ia[1] == ib[1] && ia[2] == ib[2]) {
            return -1;
        }

        return 1;
    }
    /* the walk keeps the start in vf2 (vmove.xyz) and turns it once per axis (vmr32): its w ends as
     * z */
    g_vf2w = fb(a1024.v[2]);
    static int32_t lists[3][EXTENDED_DDA_MAX + 1];
    const int max_steps = openrac_guest_ram_size > GUEST_RAM_SIZE ? EXTENDED_DDA_MAX : DDA_MAX;
    int len[3] = {0, 0, 0}, dir[3];
    const V3 d = vsub(b1024, a1024);

    for (int k = 0; k < 3; ++k) {
        const float q = fdiv(1.0f, d.v[k]);

        int at, end, step;

        if (e[k] - s[k] >= 0) {
            at = s[k];
            end = e[k];
            step = 1;
        } else {
            at = s[k] + 1;
            end = e[k] + 1;
            step = -1;
        }

        dir[k] = step;

        while (at != end && len[k] < max_steps) {
            at += step;
            const float t = fmul(fsub((float)(at << 12), a1024.v[k]), q);
            int32_t bits = (int32_t)fb(t);

            bits = bits < 0x3F800000 ? bits : 0x3F800000;
            bits = bits > 0 ? bits : 0;
            lists[k][len[k]++] = bits;
        }
    }

    const int total = len[0] + len[1] + len[2];
    int n = 1, idx[3] = {0, 0, 0};
    int cell[3] = {s[0], s[1], s[2]};

    for (int i = 0; i < total; ++i) {
        int32_t v[3];

        for (int k = 0; k < 3; ++k) {
            v[k] = idx[k] < len[k] ? lists[k][idx[k]] : 0x50000000;
        }

        const int k = (v[1] - v[0] < 0) ? ((v[2] - v[1] < 0) ? 2 : 1) : ((v[2] - v[0] < 0) ? 2 : 0);

        cell[k] += dir[k];
        g_list[n].t = fbits((uint32_t)v[k]);
        memcpy(g_list[n].c, cell, sizeof cell);
        ++n;
        idx[k] += 1;
    }

    return n;
}

static void line_world(
    gaddr mesh, uint32_t fl, V3 a1024, V3 b1024, V3 d, int n, float* best_t, Best* best
) {
    for (int i = 0; i < n; ++i) {
        const float t_enter = g_list[i].t;
        const float t_next = i + 1 < n ? g_list[i + 1].t : 1.0f;

        if (fb(t_enter) == 0x3F800000u) {
            break;
        }

        if (best->have && (int32_t)fb(*best_t) - (int32_t)fb(t_enter) <= 0) {
            break;
        }

        const int* c = g_list[i].c;
        Cell cell;

        if (!cell_open(mesh, cell_word(mesh, c[0], c[1], c[2]), &cell)) {
            continue;
        }

        int ci[3];

        int16_t lo[3], hi[3];
        const V3 pe = vmadds(a1024, d, t_enter);
        const V3 pn = vmadds(a1024, d, t_next);

        for (int k = 0; k < 3; ++k) {
            ci[k] = (c[k] << 12) + 2048;
            const int32_t ee = (int32_t)((uint32_t)ftoi0(pe.v[k]) - (uint32_t)ci[k]);
            const int32_t nx = (int32_t)((uint32_t)ftoi0(pn.v[k]) - (uint32_t)ci[k]);

            lo[k] = (int16_t)((ee < nx ? ee : nx) - 1);
            hi[k] = (int16_t)((ee > nx ? ee : nx) + 1);
        }

        const V3 centre = v3((float)ci[0], (float)ci[1], (float)ci[2]);
        const V3 a_rel = vsub(a1024, centre);
        const V3 b_rel = vsub(b1024, centre);

        if (!decode_vertices(&cell, lo, hi)) {
            continue;
        }

        int vi[3], ty;

        for (int j = 0; cell_triangle(&cell, j, vi, &ty); ++j) {
            const Vert* v0 = &g_verts[vi[0]];
            const Vert* v1 = &g_verts[vi[1]];
            const Vert* v2 = &g_verts[vi[2]];

            if ((v0->code & v1->code & v2->code) != 0) {
                continue;
            }

            g_vf2w = v1->code; /* the face's vertices are loaded past the outcodes, vf2 whole */

            if (face_excluded(fl, ty)) {
                continue;
            }

            float q;

            V3 p, nrm, e1, e2;

            if (!line_tri(
                    fl, d, a_rel, b_rel, v0->p, v1->p, v2->p, *best_t, &q, &p, &nrm, &e1, &e2
                )) {
                continue;
            }

            *best_t = q;
            record(best, ty, p, nrm, v0->p, e1, e2, centre, 0);
        }
    }
}

/* The segment's entry into a sphere (or, in x/y, a cylinder), clamped to [0, 1]. */
static float entry_root(float wd, float ww, float dd, float rr) {
    const float k = fadd(wd, wd);
    const float wr = fsub(ww, rr);
    const float disc = fmax2(fsub(fmul(k, k), fmul(fmul(4.0f, dd), wr)), 0.0f);
    const float root = fsqrt(disc);
    const float q = fdiv(fadd(fsub(0.0f, k), root), fadd(dd, dd));

    return fmin2(fmax2(fsub(0.0f, q), 0.0f), 1.0f);
}

/* One primitive against the segment: (t, hit, hit - C). */
static int line_prim(
    const MobyColl* c, gaddr p, V3 a, V3 b, float best_t, float* to, V3* hit, V3* nrm
) {
    const int kind = S8(p);
    const float s = c->s;
    V3 cc;
    float rad;

    if (kind == 1) {
        cc = vadd(rot(c->rows, vmuls(vld(p + 0x10), s)), c->pos);
        rad = fmul(F32(p + 0x1C), s);
    } else if (kind == 3) {
        cc = vadd(rot(c->rows, vmuls(vld(p + 0x10), s)), c->pos);
        rad = fmul(F32(p + 0x1C), s);
        const V3 d2 = vsub(b, a);
        const V3 w = vsub(cc, a);

        const float dd =
            fmax2(fadd(fmul(d2.v[0], d2.v[0]), fmul(d2.v[1], d2.v[1])), fbits(0x3C800000u));
        const float wd = fadd(fmul(w.v[0], d2.v[0]), fmul(w.v[1], d2.v[1]));
        const float ww = fadd(fmul(w.v[0], w.v[0]), fmul(w.v[1], w.v[1]));
        const float q = fdiv(wd, dd);
        const float rr = fmul(rad, rad);
        const float t = fmin2(fmax2(fadd(0.0f, q), 0.0f), 1.0f);
        const float ex = fsub(fadd(a.v[0], fmul(d2.v[0], t)), cc.v[0]);
        const float ey = fsub(fadd(a.v[1], fmul(d2.v[1], t)), cc.v[1]);
        const float v = fadd(fsub(fmul(ex, ex), rr), fmul(ey, ey));

        if (gtz(v)) {
            return 0;
        }

        const float te = entry_root(wd, ww, dd, rr);
        const V3 p6 = vmadds(a, d2, te);
        const float top = fadd(cc.v[2], fmul(F32(p + 4), s));

        cc.v[2] = fmin2(fmax2(cc.v[2], p6.v[2]), top);
    } else if (kind == 2) {
        g_vf2w = U32(p + 0xC); /* vf2: the record's first quadword, whole */
        const V3 v = vadd(joint_at(S32(p + 4)), vld(p + 0x10));

        cc = vadd(rot(c->rows, vmuls(v, s)), c->pos);
        rad = fmul(F32(p + 0xC), s);
    } else {
        /* A capsule between two joints: where the segment enters the capsule's infinite axis line (the
         * segment's start when they are parallel), brought back onto the axis between the joints. */
        g_vf2w = joint_w(S16(p + 6)); /* vf2: the second joint, whole */
        const V3 a0 = rot(c->rows, vmuls(joint_at(S16(p + 4)), s));
        const V3 b0 = rot(c->rows, vmuls(joint_at(S16(p + 6)), s));

        rad = fmul(F32(p + 0xC), s);
        const float rr = fmul(rad, rad);
        const V3 d = vsub(b, a);
        const V3 e = vsub(b0, a0);
        const V3 pa = vadd(a0, c->pos);
        const V3 n3 = cross(e, d);
        const V3 n4 = cross(d, e);
        const V3 n3sq = vmul(n3, n3);
        const V3 n7 = cross(d, n3);
        const V3 n8 = cross(e, n4);

        const int parallel =
            neg(fsub(n3sq.v[0], 1.0f)) && neg(fsub(n3sq.v[1], 1.0f)) && neg(fsub(n3sq.v[2], 1.0f));
        V3 x = a;

        if (!parallel) {
            const float nn = fadd(fadd(n3sq.v[0], n3sq.v[1]), n3sq.v[2]);
            const float s7 = dot(n7, vsub(a, pa));
            const float s8 = dot(n8, vsub(pa, a));

            const V3 c3 =
                vmadds(pa, e, fdiv(s7, nn)); /* the axis line's point nearest the segment's line */
            const V3 c4 =
                vmadds(a, d, fdiv(s8, nn)); /* the segment's line's point nearest the axis */
            const V3 g = vsub(c4, c3);
            const V3 gs = vmul(g, g);
            const float v = fadd(fadd(fadd(fsub(0.0f, rr), gs.v[0]), gs.v[1]), gs.v[2]);

            if (!neg(v)) {
                return 0;
            }

            const V3 eh = vmuls(e, fdiv(1.0f, fsqrt(dot(e, e))));
            const V3 dh = vmuls(d, fdiv(1.0f, fsqrt(dot(d, d))));
            const float cs = dot(eh, dh);
            const float k = fmax2(fadd(0.0f, fdiv(fsub(0.0f, v), fsub(1.0f, fmul(cs, cs)))), 0.0f);
            const V3 entry = vsub(c4, vmuls(dh, fsqrt(k)));

            if (!neg(dot(vsub(entry, a), d))) {
                x = entry;
            }
        }

        const float t = fmin2(fmax2(fadd(0.0f, fdiv(dot(vsub(x, pa), e), dot(e, e))), 0.0f), 1.0f);

        cc = vadd(pa, vmuls(e, t));
    }

    const V3 d2 = vsub(b, a);
    const V3 w = vsub(cc, a);
    const float dd = dot(d2, d2);
    const float wd = dot(w, d2);
    const float ww = dot(w, w);
    const float rr = fmul(rad, rad);
    const float t0 = fmin2(fmax2(fadd(0.0f, fdiv(wd, dd)), 0.0f), 1.0f);
    const V3 e = vsub(vmadds(a, d2, t0), cc);
    const V3 sq = vmul(e, e);
    const float v = fadd(fadd(fsub(sq.v[0], rr), sq.v[1]), sq.v[2]);

    if (gtz(v)) {
        return 0;
    }

    const float t = entry_root(wd, ww, dd, rr);
    const V3 h = vmadds(a, d2, t);

    if (!gtz(fsub(best_t, t))) {
        return 0;
    }

    *to = t;
    *hit = h;
    *nrm = vsub(h, cc);

    return 1;
}

/* The moby pass of CollLine_Fix: the grid cells under the DDA list, (x >> 2, y >> 2) without repeats. */
/* A moby the line query also passes through, while a figure's shot is made (figure_shots.c). */
static gaddr line_also_ignores;

void rac1_coll_line_also_ignore(gaddr moby) {
    line_also_ignores = moby;
}

static void line_mobys(
    const Ctx* x,
    uint32_t stamp,
    uint32_t fl,
    V3 a,
    V3 b,
    V3 d,
    int n,
    gaddr ignore,
    float* best_t,
    Best* best
) {
    static unsigned cells[3 * EXTENDED_DDA_MAX + 2][2];
    int nc = 0;

    for (int i = 0; i < n; ++i) {
        if (i > 0 && fb(g_list[i].t) == 0x3F800000u) {
            break;
        }

        unsigned gx, gy;

        if (openrac_guest_ram_size > GUEST_RAM_SIZE) {
            if (g_list[i].c[0] < 0 || g_list[i].c[0] >= 32768 || g_list[i].c[1] < 0
                || g_list[i].c[1] >= 32768) {
                continue;
            }

            gx = (unsigned)g_list[i].c[0] >> 2;
            gy = (unsigned)g_list[i].c[1] >> 2;
        } else {
            gx = (unsigned)(g_list[i].c[0] & 0xFF) >> 2;
            gy = (unsigned)(g_list[i].c[1] & 0xFF) >> 2;
        }

        if (nc == 0 || cells[nc - 1][0] != gx || cells[nc - 1][1] != gy) {
            cells[nc][0] = gx;
            cells[nc][1] = gy;
            ++nc;
        }
    }

    const V3 dn = vmuls(d, fdiv(1.0f, dot(d, d)));

    for (int ci = 0; ci < nc; ++ci) {
        int count;
        const gaddr list = grid_cell(x, cells[ci][0], cells[ci][1], &count);

        for (int li = 0; li < count; ++li) {
            const gaddr m = moby_at(x, U16(list + 2 * (gaddr)li));

            if (m == ignore || (line_also_ignores != 0 && m == line_also_ignores)) {
                continue;
            }

            if ((fl & 0x9) != 0 && (U16(m + 0x34) & 0x4000) == 0) {
                continue;
            }

            const V3 bc = vld(m);
            const float br = F32(m + 0xC);
            const float t = fmin2(fmax2(dot(vsub(bc, a), dn), 0.0f), *best_t);
            const V3 e = vsub(vmadds(a, d, t), bc);
            const V3 sq = vmul(e, e);
            const float v = fadd(fadd(fsub(sq.v[0], fmul(br, br)), sq.v[1]), sq.v[2]);

            if (U32(m + 0x94) == 0 || gtz(v) || U32(m + 0x9C) == stamp || unbounded(m)) {
                continue;
            }

            warn_if_deleted(m);
            U32(m + 0x9C) = stamp;
            MobyColl c;

            if (!moby_head(m, fl, &c)) {
                continue;
            }

            moby_joints(x, &c, c.joints, stamp);
            moby_pose(&c);

            if (c.vb != 0) {
                moby_mesh(&c);
                const V3 a_rel = vsub(a, c.pos);
                const V3 b_rel = vsub(b, c.pos);

                V3 lo, hi;

                for (int k = 0; k < 3; ++k) {
                    lo.v[k] = fmin2(a_rel.v[k], b_rel.v[k]);
                    hi.v[k] = fmax2(a_rel.v[k], b_rel.v[k]);
                }

                const int nv = moby_mesh_verts(&c, lo, hi);

                for (int fi = 0; fi < c.nfaces; ++fi) {
                    Vert v[3];
                    int ty;

                    if (!moby_face(&c, nv, fi, fl, v, &ty)) {
                        continue;
                    }

                    float q;

                    V3 p, nrm, e1, e2;

                    if (!line_tri(
                            fl,
                            d,
                            a_rel,
                            b_rel,
                            v[0].p,
                            v[1].p,
                            v[2].p,
                            *best_t,
                            &q,
                            &p,
                            &nrm,
                            &e1,
                            &e2
                        )) {
                        continue;
                    }

                    *best_t = q;
                    record(best, ty, p, nrm, v[0].p, e1, e2, c.pos, m);
                }
            }

            int i = 0, last = 0;

            for (gaddr p; (p = next_prim(&c, fl, &i, &last)) != 0;) {
                float t2;

                V3 hit, nrm;

                if (line_prim(&c, p, a, b, *best_t, &t2, &hit, &nrm)) {
                    *best_t = fadd(0.0f, t2);
                    prim_best(best, p, hit, nrm, m);
                }
            }
        }
    }
}

/* The mobys a query wrote a hit record to, told to the mods once it is done (world.c): the kernels
 * write the records themselves, never through PostHitMessage or record_moby_hit, so a mod would
 * not hear of a weapon's or an attack's hit otherwise. Noted only while a mod listens. */
#define HIT_NOTES 64
static gaddr g_hit_notes[HIT_NOTES];
static int g_hit_note_count;

static void note_hit(gaddr moby) {
    if (openrac_game_moby_hit == NULL) {
        return;
    }

    for (int i = 0; i < g_hit_note_count; ++i) {
        if (g_hit_notes[i] == moby) {
            return;
        }
    }

    if (g_hit_note_count < HIT_NOTES) {
        g_hit_notes[g_hit_note_count++] = moby;
    }
}

/* A hit record for the moby a line with a template hit (moby +0xA4 indexes the record), unless the
 * record it has for it already carries more damage. The point is the hit register, w zero. */
static void hit_record(const Ctx* x, gaddr moby, gaddr tmpl, V3 point, int32_t index) {
    const int8_t old = S8(moby + 0xA4);

    if (old >= 0) {
        const gaddr r = x->hits + (gaddr)old * 64;

        if (U32(r + 0x34) == moby && (int32_t)(U32(r + 0x2C) - U32(tmpl + 0x1C)) > 0) {
            return;
        }
    }

    const uint32_t i = U32(x->out + 0x14);

    U32(x->out + 0x14) = (i + 1) & 0x3F;
    S8(moby + 0xA4) = (int8_t)i;
    const gaddr r = x->hits + (i & 0x3F) * 64; /* the kernel does not mask the index it stores at */
    vstw(r, point, 0);
    memmove(G(r + 0x10), G(tmpl), 0x24);
    U32(r + 0x34) = moby;
    S32(r + 0x38) = index;
    note_hit(moby);
}

static int coll_line(const Ctx* x, gaddr pa, gaddr pb, uint32_t fl, gaddr ignore, gaddr tmpl) {
    /* The endpoints go to vf28 / vf29, then, past the stamp and each half of the world test, their
     * integers x1024 (the triangle registers), their w lanes cleared first. */
    const V3 a = vld(pa), b = vld(pb);

    vf_set(28, a);
    vf_set(29, b);
    g_vf[28][3] = g_vf[29][3] = 0;
    const int64_t stamp = new_stamp(x->out);

    if (stamp < 0) {
        return 0;
    }

    const V3 a1024 = vmuls(a, K1024);
    const V3 b1024 = vmuls(b, K1024);

    vf_int(28, a1024);

    if (!in_world_lo(a, b)) {
        return 0;
    }

    vf_int(29, b1024);

    if (!in_world_hi(a, b, collision_has_extended_tree(U32(x->out)))) {
        return 0;
    }

    const int n = line_cell_list(a1024, b1024);

    if (n < 0) {
        return 0;
    }

    const V3 d = vsub(b1024, a1024);
    float best_t = 1.0f;
    Best best;

    best_start(&best);
    g_joints = 0;

    if ((fl & 0x1) == 0) {
        line_world(U32(x->out), fl, a1024, b1024, d, n, &best_t, &best);
    }

    line_mobys(x, (uint32_t)stamp, fl, a1024, b1024, d, n, ignore, &best_t, &best);

    if (!best.have) {
        return 0;
    }

    write_out(x->out, &best, 10);

    if (best.moby != 0 && tmpl != 0 && (U16(best.moby + 0x34) & 0x4000) != 0) {
        const int32_t index =
            best.kind < 0 ? (int32_t)(((uint32_t)(-best.kind) - U32(best.moby + 0x94)) >> 5) : -1;
        hit_record(x, best.moby, tmpl, vmuls(best.point, INV1024), index);
    }

    return 1;
}

/* ---- Sphere and capsule ---- */

typedef struct {
    V3 c1024, lo, hi, lo1024, hi1024;
    float r1024, h1024, rr;
    int capsule;
} Volume;

static int volume_new(
    Volume* v, gaddr centre, float radius, float height, int capsule, int extended
) {
    const V3 c = vld(centre);

    v->capsule = capsule;

    for (int k = 0; k < 3; ++k) {
        v->lo.v[k] = fsub(c.v[k], radius);
        v->hi.v[k] = fadd(c.v[k], radius);
    }

    if (capsule) {
        v->hi.v[2] = fadd(v->hi.v[2], height);
    }

    v->r1024 = fmul(radius, K1024);

    for (int k = 0; k < 3; ++k) {
        if (neg(fsub(v->lo.v[k], 0.0f))) {
            return 0;
        }
    }

    if (!gtz(radius)) {
        return 0;
    }

    for (int k = 0; k < 3; ++k) {
        if (!neg(fsub(v->hi.v[k], extended ? 131072.0f : K1024))) {
            return 0;
        }
    }

    if (capsule && !gtz(height)) {
        return 0;
    }

    v->c1024 = vmuls(c, K1024);
    v->lo1024 = vmuls(v->lo, K1024);
    v->hi1024 = vmuls(v->hi, K1024);
    v->h1024 = capsule ? fmul(height, K1024) : 0.0f;
    v->rr = fmul(v->r1024, v->r1024);

    return 1;
}

/* The push-out: Q = r / sqrt(best); the centre (capsule: base) moved to touch the hit. */
static V3 volume_pushed(const Volume* v, const Best* b, float best) {
    const float q = fdiv(v->r1024, fsqrt(best));
    V3 w = vsub(v->c1024, b->point);
    float k = 0.0f;

    if (v->capsule) {
        const float up = fsub(b->point.v[2], v->c1024.v[2]);

        k = fmax2(fmin2(up, v->h1024), 0.0f);
        w.v[2] = fadd(w.v[2], k);
    }

    w = vmuls(w, q);

    if (v->capsule) {
        w.v[2] = fsub(w.v[2], k);
    }

    return vadd(vmuls(w, INV1024), vmuls(b->point, INV1024));
}

/* The moby pass of the sphere and capsule kernels. */
static void volume_mobys(
    const Ctx* x,
    uint32_t stamp,
    uint32_t fl,
    const Volume* vol,
    gaddr ignore,
    float* best_d,
    Best* best
) {
    const V3 c = vol->c1024;
    const float r = vol->r1024;
    const float h = vol->h1024;
    const float shrink = best_shrink();

    g_r7 = x->grid;
    unsigned lo[2], hi[2];

    for (int k = 0; k < 2; ++k) {
        lo[k] = (uint32_t)ftoi0(vol->lo1024.v[k]) >> 14;
        hi[k] = (uint32_t)ftoi0(vol->hi1024.v[k]) >> 14;
    }

    if (openrac_guest_ram_size > GUEST_RAM_SIZE) {
        if (lo[0] >= 8192 || lo[1] >= 8192 || lo[0] > hi[0] || lo[1] > hi[1]) {
            return;
        }

        if (hi[0] >= 8192) {
            hi[0] = 8191;
        }

        if (hi[1] >= 8192) {
            hi[1] = 8191;
        }
    }

    for (unsigned gy = lo[1]; gy <= hi[1]; ++gy) {
        for (unsigned gx = lo[0]; gx <= hi[0]; ++gx) {
            int count;
            const gaddr list = grid_cell(x, gx, gy, &count);

            for (int li = 0; li < count; ++li) {
                const gaddr m = moby_at(x, U16(list + 2 * (gaddr)li));

                if (m == ignore || U32(m + 0x9C) == stamp || U32(m + 0x94) == 0 || unbounded(m)) {
                    continue;
                }

                warn_if_deleted(m);
                const V3 bs = vld(m);
                const float rr = fadd(r, F32(m + 0xC));

                if (!vol->capsule) {
                    const V3 e = vsub(bs, c);
                    const V3 sq = vmul(e, e);
                    const float v = fadd(fadd(fsub(sq.v[0], fmul(rr, rr)), sq.v[1]), sq.v[2]);

                    if (gtz(v)) {
                        continue;
                    }
                } else {
                    const float ex = fsub(bs.v[0], c.v[0]), ey = fsub(bs.v[1], c.v[1]);
                    const float z4 = fsub(fsub(fsub(bs.v[2], rr), c.v[2]), h);
                    const float z5 = fsub(fadd(bs.v[2], rr), c.v[2]);
                    const float v = fadd(fsub(fmul(ex, ex), fmul(rr, rr)), fmul(ey, ey));

                    if (gtz(v) || !gtz(z5) || !neg(z4)) {
                        continue;
                    }
                }

                U32(m + 0x9C) = stamp;
                MobyColl mc;

                if (!moby_head(m, fl, &mc)) {
                    continue;
                }

                moby_joints(x, &mc, mc.joints, g_r7);
                moby_pose(&mc);

                if (mc.vb != 0) {
                    moby_mesh(&mc);
                    const V3 c_rel = vsub(c, mc.pos);

                    V3 vlo, vhi;

                    for (int k = 0; k < 3; ++k) {
                        vlo.v[k] = fsub(c_rel.v[k], r);
                        vhi.v[k] = fadd(c_rel.v[k], r);
                    }

                    if (vol->capsule) {
                        vhi.v[2] = fadd(vhi.v[2], h);
                    }

                    const int nv = moby_mesh_verts(&mc, vlo, vhi);

                    for (int fi = 0; fi < mc.nfaces; ++fi) {
                        Vert v[3];
                        int ty;

                        if (!moby_face(&mc, nv, fi, fl, v, &ty)) {
                            continue;
                        }

                        V3 pt, nrm, e1, e2;
                        float d2;

                        const int hit = vol->capsule ? capsule_tri(
                                                           fl,
                                                           c_rel,
                                                           h,
                                                           v[0].p,
                                                           v[1].p,
                                                           v[2].p,
                                                           *best_d,
                                                           &pt,
                                                           &d2,
                                                           &nrm,
                                                           &e1,
                                                           &e2
                                                       )
                                                     : sphere_tri(
                                                           fl,
                                                           c_rel,
                                                           v[0].p,
                                                           v[1].p,
                                                           v[2].p,
                                                           *best_d,
                                                           &pt,
                                                           &d2,
                                                           &nrm,
                                                           &e1,
                                                           &e2
                                                       );

                        if (!hit) {
                            continue;
                        }

                        *best_d = fmul(d2, shrink);
                        record(best, ty, pt, nrm, v[0].p, e1, e2, mc.pos, m);
                    }
                }

                int i = 0, last = 0;

                for (gaddr p; (p = next_prim(&mc, fl, &i, &last)) != 0;) {
                    V3 cc, pt, off;
                    float rad, d2;

                    if (vol_prim(&mc, p, c, vol->capsule, &cc, &rad)) {
                        V3 from = c;

                        if (vol->capsule) {
                            from.v[2] = fadd(c.v[2], fmax2(fmin2(fsub(cc.v[2], c.v[2]), h), 0.0f));
                        }

                        if (vol_prim_test(from, r, cc, rad, *best_d, &pt, &off, &d2)) {
                            *best_d = fmul(d2, 1.0f);
                            prim_best(best, p, pt, off, m);
                        }
                    }
                }
            }
        }
    }
}

static int coll_volume(
    const Ctx* x, float radius, float height, gaddr centre, uint32_t fl, gaddr ignore, int capsule
) {
    const int64_t stamp = new_stamp(x->out);

    if (stamp < 0) {
        return 0;
    }

    Volume vol;
    const gaddr mesh = U32(x->out);

    if (!volume_new(&vol, centre, radius, height, capsule, collision_has_extended_tree(mesh))) {
        return 0;
    }

    const float shrink = best_shrink();
    float best_d = fmul(vol.rr, shrink);
    Best best;

    best_start(&best);
    g_joints = 0;

    if ((fl & 0x1) == 0) {
        int lo[3], hi[3];

        for (int k = 0; k < 3; ++k) {
            lo[k] = (int)((uint32_t)ftoi0(vol.lo.v[k]) >> 2);
            hi[k] = (int)((uint32_t)ftoi0(vol.hi.v[k]) >> 2);
        }

        const float nrr = fsub(0.0f, vol.rr);

        for (int z = lo[2]; z <= hi[2]; ++z) {
            for (int y = lo[1]; y <= hi[1]; ++y) {
                for (int xx = lo[0]; xx <= hi[0]; ++xx) {
                    const int cxyz[3] = {xx, y, z};
                    float sq[3];

                    for (int k = 0; k < 3; ++k) {
                        const float cmin = (float)(cxyz[k] << 12);
                        const float cmax = fadd(cmin, 4096.0f);
                        const float p = fmin2(fmax2(cmin, vol.c1024.v[k]), cmax);
                        const float e = fsub(p, vol.c1024.v[k]);

                        sq[k] = fmul(e, e);
                    }

                    if (!neg(fadd(fadd(fadd(nrr, sq[0]), sq[1]), sq[2]))) {
                        continue;
                    }

                    Cell cell;

                    if (!cell_open(mesh, cell_word(mesh, xx, y, z), &cell)) {
                        continue;
                    }

                    const V3 cen =
                        v3((float)(xx << 12) + 2048.0f,
                           (float)(y << 12) + 2048.0f,
                           (float)(z << 12) + 2048.0f);
                    int16_t blo[3], bhi[3];

                    for (int k = 0; k < 3; ++k) {
                        blo[k] = (int16_t)ftoi0(fsub(vol.lo1024.v[k], cen.v[k]));
                        bhi[k] = (int16_t)ftoi0(fsub(vol.hi1024.v[k], cen.v[k]));
                    }

                    const V3 c_rel = vsub(vol.c1024, cen);

                    if (!decode_vertices(&cell, blo, bhi)) {
                        continue;
                    }

                    int vi[3], ty;

                    for (int j = 0; cell_triangle(&cell, j, vi, &ty); ++j) {
                        const Vert* v0 = &g_verts[vi[0]];
                        const Vert* v1 = &g_verts[vi[1]];
                        const Vert* v2 = &g_verts[vi[2]];

                        if ((v0->code & v1->code & v2->code) != 0) {
                            continue;
                        }
                        /* the face's vertices are loaded once past the outcodes */
                        g_vf2w = v1->code;

                        if (face_excluded(fl, ty)) {
                            continue;
                        }

                        V3 pt, nrm, e1, e2;
                        float d2;

                        const int hit = capsule ? capsule_tri(
                                                      fl,
                                                      c_rel,
                                                      vol.h1024,
                                                      v0->p,
                                                      v1->p,
                                                      v2->p,
                                                      best_d,
                                                      &pt,
                                                      &d2,
                                                      &nrm,
                                                      &e1,
                                                      &e2
                                                  )
                                                : sphere_tri(
                                                      fl,
                                                      c_rel,
                                                      v0->p,
                                                      v1->p,
                                                      v2->p,
                                                      best_d,
                                                      &pt,
                                                      &d2,
                                                      &nrm,
                                                      &e1,
                                                      &e2
                                                  );

                        if (!hit) {
                            continue;
                        }

                        best_d = fmul(d2, shrink);
                        record(&best, ty, pt, nrm, v0->p, e1, e2, cen, 0);
                    }
                }
            }
        }
    }

    volume_mobys(x, (uint32_t)stamp, fl, &vol, ignore, &best_d, &best);

    if (!best.have) {
        return 0;
    }

    write_out(x->out, &best, 10);
    vstw(x->out + 0x30, volume_pushed(&vol, &best, best_d), g_vf2w);

    return 1;
}

/* ---- A count of queries and hits (OPENRAC_COLL_TRACE: logged every 2000 queries) ---- */

static void trace(int kind, int hit) {
    static int on = -1;

    static unsigned long calls[6], hits[6], total;
    static const char* names[6] =
        {"line", "sphere", "capsule", "sphere-mobys", "hero-groups", "boot line"};

    if (on < 0) {
        on = openrac_env_string("OPENRAC_COLL_TRACE") != NULL;
    }

    if (!on) {
        return;
    }

    calls[kind]++;
    hits[kind] += hit != 0;

    if (++total % 2000 == 0) {
        fprintf(stderr, "[debug] collision:");

        for (int k = 0; k < 6; ++k) {
            fprintf(stderr, " %s %lu/%lu", names[k], hits[k], calls[k]);
        }

        fprintf(stderr, "\n");
    }
}

/* ---- The entry points ---- */

/* Developer tools: a query that starts near the watched point (collision_notes.h) is noted. */
static OpenracCollWatch g_watch;

/* Whether a recording watches the queries. Hands the watch to the profile first, which turns it
 * on. */
static inline int watching(void) {
    openrac_game_diagnostics = &g_watch;
    return g_watch.rr > 0.0f;
}

static void note(
    uint32_t entry,
    const Ctx* x,
    const float a[3],
    const float b[3],
    uint32_t fl,
    gaddr ignore,
    gaddr tmpl,
    int r
) {
    OpenracCollWatch* w = &g_watch;

    w->calls++;
    w->hits += r != 0;
    const float dx = a[0] - w->point[0], dy = a[1] - w->point[1], dz = a[2] - w->point[2];

    if (!(dx * dx + dy * dy + dz * dz < w->rr) || w->count >= 16) {
        return;
    }

    OpenracCollNote* n = &w->notes[w->count++];

    n->entry = entry;
    n->flags = fl;
    n->ignore = ignore;
    n->ignore_word = ignore != 0 ? U32(ignore) : 0;
    n->tmpl = tmpl;
    n->result = (uint32_t)r;
    n->out = x->out;
    memcpy(n->a, a, sizeof n->a);
    memcpy(n->b, b, sizeof n->b);
    memcpy(n->output, G(x->out + 0x18), sizeof n->output);
}

static void note_line(
    uint32_t entry, const Ctx* x, gaddr pa, gaddr pb, int fl, int ignore, int tmpl, int r
) {
    if (!watching()) {
        return;
    }

    float a[3], b[3];
    memcpy(a, G(pa), sizeof a);
    memcpy(b, G(pb), sizeof b);
    note(entry, x, a, b, (uint32_t)fl, (gaddr)ignore, (gaddr)tmpl, r);
}

static void note_volume(
    uint32_t entry,
    const Ctx* x,
    gaddr centre,
    float radius,
    float height,
    int fl,
    gaddr ignore,
    int r
) {
    if (!watching()) {
        return;
    }

    float a[3];
    const float b[3] = {radius, height, 0.0f};

    memcpy(a, G(centre), sizeof a);
    note(entry, x, a, b, (uint32_t)fl, ignore, 0, r);
}

/* The globals of the level program loaded: level 0's addresses moved to the loaded level's. */
static const Ctx* level_ctx(void) {
    static Ctx x;

    x.out = OPENRAC_LDATA(0, LEVEL0.out);
    x.mobys = OPENRAC_LDATA(0, LEVEL0.mobys);
    x.grid = OPENRAC_LDATA(0, LEVEL0.grid);
    x.hits = OPENRAC_LDATA(0, LEVEL0.hits);
    x.list = OPENRAC_LDATA(0, LEVEL0.list);
    x.hero = OPENRAC_LDATA(0, LEVEL0.hero);

    return &x;
}

/* The queries as this port computes them (the entry points are at the end). */
static int host_line_boot(gaddr a0, gaddr a1, int a2, int a3, int a4) {
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    const Ctx* x = openrac_game_loaded_overlay() >= 0 ? level_ctx() : &BOOT;
    const int r = coll_line(x, a0, a1, (uint32_t)a2, (gaddr)a3, (gaddr)a4);

    trace(5, r);
    note_line(5, x, a0, a1, a2, a3, a4, r);
    fesetround(fr);

    return r;
}

static int host_line(gaddr a0, gaddr a1, int a2, int a3, int a4) {
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    const Ctx* x = level_ctx();
    const int r = coll_line(x, a0, a1, (uint32_t)a2, (gaddr)a3, (gaddr)a4);

    trace(0, r);
    note_line(0, x, a0, a1, a2, a3, a4, r);
    fesetround(fr);

    return r;
}

/* Whether the level's own walls and ground stand between two points (openrac_api.level_line): the
 * line query's world pass and nothing of its moby pass, for a mod's question, not the game's. The
 * game sees no query: no stamp, no CollOutput, no hit record, and the vector registers as they were. */
int rac1_level_line(const float from[3], const float to[3], int* blocked) {
    const gaddr mesh = openrac_game_loaded_overlay() >= 0 ? U32(level_ctx()->out) : 0;

    if (mesh == 0) {
        return 0;
    }

    uint32_t kept[32][4];
    memcpy(kept, g_vf, sizeof kept);
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    const V3 a = v3(from[0], from[1], from[2]);
    const V3 b = v3(to[0], to[1], to[2]);

    *blocked = 0;

    if (in_world_lo(a, b) && in_world_hi(a, b, collision_has_extended_tree(mesh))) {
        const V3 a1024 = vmuls(a, K1024);
        const V3 b1024 = vmuls(b, K1024);
        const int n = line_cell_list(a1024, b1024);

        if (n >= 0) {
            float best_t = 1.0f;
            Best best;

            best_start(&best);
            line_world(mesh, 0, a1024, b1024, vsub(b1024, a1024), n, &best_t, &best);
            *blocked = best.have;
        }
    }

    fesetround(fr);
    memcpy(g_vf, kept, sizeof kept);

    return 1;
}

/* The game's own segment query for a mod (openrac_api.collision_line): the nearest of the level's
 * faces (with `level`) and of the mobys' meshes and creatures' joint shapes (with `mobys`, all but
 * `ignore`) on the line, as coll_line finds it for the game's own shots. The game sees nothing of
 * it: no CollOutput written but the query stamp, no hit record, the vector registers as they were.
 * The stamp moves on as for any query (the mobys it tested carry it), and a creature posed for its
 * joints stays in the pose cache, as after the game's own. The game asks it only of short lines
 * inside its world's box ([0, 1024) a side, or the extended tree's); a mod's may be long and leave
 * it (a look down past the level's floor), so the line is cut to the box first, as much of it as
 * lies inside. 1 for a hit (its point, its face's normal, the face's surface type or -1 for a
 * creature's joint shape, the moby or 0), 0 for none or outside a level. */
int rac1_collision_line(
    const float from[3],
    const float to[3],
    int level,
    int mobys,
    uint32_t ignore,
    float point[3],
    float normal[3],
    int32_t* surface,
    uint32_t* moby
) {
    if (openrac_game_loaded_overlay() < 0 || U32(level_ctx()->out) == 0) {
        return 0;
    }

    const Ctx* x = level_ctx();

    uint32_t kept[32][4];
    memcpy(kept, g_vf, sizeof kept);
    const gaddr kept_joints = g_joints;
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    /* The part of the line inside the world's box, a little within its sides. */
    const float limit = collision_has_extended_tree(U32(x->out)) ? 131072.0f : K1024;
    const float margin = 1.0f / 64.0f;
    float t0 = 0.0f, t1 = 1.0f;

    for (int k = 0; k < 3 && t0 <= t1; ++k) {
        const float d = to[k] - from[k];
        const float lo = margin, hi = limit - margin;

        if (d == 0.0f) {
            if (from[k] < lo || from[k] > hi) {
                t1 = -1.0f;
            }

            continue;
        }

        float ta = (lo - from[k]) / d, tb = (hi - from[k]) / d;

        if (ta > tb) {
            const float swap = ta;

            ta = tb;
            tb = swap;
        }

        t0 = ta > t0 ? ta : t0;
        t1 = tb < t1 ? tb : t1;
    }

    if (t0 > t1) {
        return 0;
    }

    float cut_from[3], cut_to[3];

    for (int k = 0; k < 3; ++k) {
        cut_from[k] = from[k] + (to[k] - from[k]) * t0;
        cut_to[k] = from[k] + (to[k] - from[k]) * t1;
    }

    const V3 a = v3(cut_from[0], cut_from[1], cut_from[2]);
    const V3 b = v3(cut_to[0], cut_to[1], cut_to[2]);
    Best best;

    best_start(&best);
    int found = 0;
    const int64_t stamp = new_stamp(x->out);

    if (stamp >= 0 && in_world_lo(a, b)
        && in_world_hi(a, b, collision_has_extended_tree(U32(x->out)))) {
        const V3 a1024 = vmuls(a, K1024);
        const V3 b1024 = vmuls(b, K1024);
        const int n = line_cell_list(a1024, b1024);

        if (n >= 0) {
            const V3 d = vsub(b1024, a1024);
            float best_t = 1.0f;

            g_joints = 0;

            if (level) {
                line_world(U32(x->out), 0, a1024, b1024, d, n, &best_t, &best);
            }

            if (mobys) {
                line_mobys(x, (uint32_t)stamp, 0, a1024, b1024, d, n, ignore, &best_t, &best);
            }

            found = best.have;
        }
    }

    if (found) {
        const V3 p = vmuls(best.point, INV1024);

        for (int k = 0; k < 3; ++k) {
            point[k] = p.v[k];
            normal[k] = best.normal.v[k];
        }

        *surface = best.kind >= 0x1000 ? best.kind - 0x1000 : -1;
        *moby = best.moby;
    }

    fesetround(fr);
    g_joints = kept_joints;
    memcpy(g_vf, kept, sizeof kept);

    return found;
}

/* The sphere query (radius, centre, flags, ignore): the closest face within the radius, the centre
 * pushed out to touch it (+0x30). */
static int host_sphere(float a0, gaddr a1, int a2, gaddr a3) {
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    const Ctx* x = level_ctx();
    const int r = coll_volume(x, a0, 0.0f, a1, (uint32_t)a2, a3, 0);

    trace(1, r);
    note_volume(1, x, a1, a0, 0.0f, a2, a3, r);
    fesetround(fr);

    return r;
}

static int host_capsule(float a0, float a1, gaddr a2, int a3, int a4) {
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    const Ctx* x = level_ctx();
    const int r = coll_volume(x, a0, a1, a2, (uint32_t)a3, (gaddr)a4, 1);

    trace(2, r);
    note_volume(2, x, a2, a0, a1, a3, (gaddr)a4, r);
    fesetround(fr);

    return r;
}

static int host_sphere_mobys(float a0, gaddr a1, int a2, gaddr a3, gaddr a4) {
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    const Ctx* x = level_ctx();
    const uint32_t fl = (uint32_t)a2;
    int result = 0;
    const int64_t stamp = new_stamp(x->out);
    Volume vol;

    g_joints = 0;
    g_r7 = x->grid;
    g_vf2w = 0; /* vf2 takes 1024.0 from $2 whole (qmtc2): w its upper half, unknown, taken as 0 */

    if (stamp >= 0 && volume_new(&vol, a1, a0, 0.0f, 0, openrac_guest_ram_size > GUEST_RAM_SIZE)) {
        const V3 c = vol.c1024;
        const float r = vol.r1024;
        const float best = vol.rr;
        gaddr cursor = x->list;

        unsigned lo[2], hi[2];

        for (int k = 0; k < 2; ++k) {
            lo[k] = (uint32_t)ftoi0(vol.lo.v[k]) >> 4;
            hi[k] = (uint32_t)ftoi0(vol.hi.v[k]) >> 4;
        }

        if (openrac_guest_ram_size > GUEST_RAM_SIZE) {
            if (lo[0] >= 8192 || lo[1] >= 8192 || lo[0] > hi[0] || lo[1] > hi[1]) {
                /* Keep the retail output/list finalization below, but visit no grid cells. */
                lo[1] = 1;
                hi[1] = 0;
            }

            if (hi[0] >= 8192) {
                hi[0] = 8191;
            }

            if (hi[1] >= 8192) {
                hi[1] = 8191;
            }
        }

        for (unsigned gy = lo[1]; gy <= hi[1]; ++gy) {
            for (unsigned gx = lo[0]; gx <= hi[0]; ++gx) {
                int count;
                const gaddr list = grid_cell(x, gx, gy, &count);

                for (int li = 0; li < count; ++li) {
                    const gaddr m = moby_at(x, U16(list + 2 * (gaddr)li));

                    if (m == a3 || U32(m + 0x9C) == (uint32_t)stamp || U32(m + 0x94) == 0
                        || unbounded(m)) {
                        continue;
                    }

                    warn_if_deleted(m);
                    const V3 bs = vld(m);
                    const float rr = fadd(r, F32(m + 0xC));
                    const V3 e = vsub(bs, c);
                    const V3 sq = vmul(e, e);

                    if (gtz(fadd(fadd(fsub(sq.v[0], fmul(rr, rr)), sq.v[1]), sq.v[2]))) {
                        continue;
                    }

                    U32(m + 0x9C) = (uint32_t)stamp;
                    MobyColl mc;

                    moby_coll(m, fl, &mc);
                    moby_joints(x, &mc, mc.joints, g_r7);
                    int hit = 0;

                    if (mc.nverts != 0) {
                        const V3 c_rel = vsub(c, mc.pos);

                        V3 vlo, vhi;

                        for (int k = 0; k < 3; ++k) {
                            vlo.v[k] = fsub(c_rel.v[k], r);
                            vhi.v[k] = fadd(c_rel.v[k], r);
                        }

                        const int nv = moby_mesh_verts(&mc, vlo, vhi);

                        for (int fi = 0; fi < mc.nfaces && !hit; ++fi) {
                            Vert v[3];
                            int ty;

                            V3 pt, nrm, e1, e2;
                            float d2;

                            if (moby_face(&mc, nv, fi, fl, v, &ty)
                                && sphere_tri(
                                    fl,
                                    c_rel,
                                    v[0].p,
                                    v[1].p,
                                    v[2].p,
                                    best,
                                    &pt,
                                    &d2,
                                    &nrm,
                                    &e1,
                                    &e2
                                )) {
                                hit = 1;
                            }
                        }
                    }

                    int i = 0, last = 0;

                    for (gaddr p; !hit && (p = next_prim(&mc, fl & ~0x2u, &i, &last)) != 0;) {
                        V3 cc, pt, off;
                        float rad, d2;

                        if (vol_prim(&mc, p, c, 0, &cc, &rad)
                            && vol_prim_test(c, r, cc, rad, best, &pt, &off, &d2)) {
                            hit = 1;
                        }
                    }

                    if (hit) {
                        U32(cursor) = m;
                        cursor += 4;
                    }
                }
            }
        }

        U32(cursor) = 0;
        const gaddr out = x->out;

        F32(out + 0x20) = 0.0f;
        F32(out + 0x24) = 0.0f;
        F32(out + 0x28) = 0.0f;
        F32(out + 0x2C) = 1.0f;
        S32(out + 0x1C) = 0x3F;
        U32(out + 0x18) = U32(x->list);

        if (a4 != 0) {
            /* OPENRAC_HIT_LOG: each sphere with a template and the mobys it listed, on stderr. */
            static int hit_log = -1;

            if (hit_log < 0) {
                hit_log = openrac_env_string("OPENRAC_HIT_LOG") != NULL;
            }

            if (hit_log) {
                fprintf(
                    stderr,
                    "[debug] hit sphere r %.2f at %.2f %.2f %.2f flags %#x damage %.2f by class "
                    "%d: %d listed",
                    (double)a0,
                    (double)F32(a1),
                    (double)F32(a1 + 4),
                    (double)F32(a1 + 8),
                    U32(a4 + 0x14),
                    (double)F32(a4 + 0x1C),
                    a3 != 0 ? S16(a3 + 0xA6) : -1,
                    (int)((cursor - x->list) >> 2)
                );

                for (gaddr at = x->list; at != cursor; at += 4) {
                    fprintf(
                        stderr,
                        " %d%s",
                        S16(U32(at) + 0xA6),
                        (U16(U32(at) + 0x34) & 0x4000) ? "" : "(no hits)"
                    );
                }

                fprintf(stderr, "\n");
            }

            for (gaddr at = x->list; at != cursor; at += 4) {
                const gaddr m = U32(at);

                if ((U16(m + 0x34) & 0x4000) == 0) {
                    continue;
                }

                const int8_t old = S8(m + 0xA4);

                if (old >= 0) {
                    const gaddr rec = x->hits + (gaddr)old * 64;

                    if (U32(rec + 0x34) == m && (int32_t)(U32(rec + 0x2C) - U32(a4 + 0x1C)) > 0) {
                        continue;
                    }
                }

                const uint32_t i = U32(out + 0x14);
                const gaddr rec = x->hits + i * 64;

                F32(rec) = 0.0f;
                F32(rec + 4) = 0.0f;
                F32(rec + 8) = 0.0f;
                F32(rec + 0xC) = 1.0f;
                S32(rec + 0x38) = 0;
                memmove(G(rec + 0x10), G(a4), 0x24);
                U32(rec + 0x34) = m;
                S8(m + 0xA4) = (int8_t)i;
                U32(out + 0x14) = (i + 1) & 0x3F;
                note_hit(m);
            }
        }

        result = (int)((cursor - x->list) >> 2);
    }

    trace(3, result);
    fesetround(fr);

    return result;
}

static int host_hero_groups(float a0, gaddr a1) {
    const int fr = fegetround();

    fesetround(FE_TOWARDZERO);
    const Ctx* x = level_ctx();
    const gaddr hero = U32(x->hero);
    int result = 0;

    if (hero != 0) {
        /* vf2 takes a constant from $1 whole (qmtc2): w is the register's upper half, which no
         * code here sets; taken as 0. */
        g_vf2w = 0;
        const float shrink = best_shrink();
        const float r64 = fmul(a0, 64.0f);
        const V3 c64 = vmuls(vld(a1), 64.0f);
        float best_d = fmul(r64, r64);

        int16_t lo16[3], hi16[3];

        for (int k = 0; k < 3; ++k) {
            lo16[k] = (int16_t)ftoi0(fsub(c64.v[k], r64));
            hi16[k] = (int16_t)ftoi0(fadd(c64.v[k], r64));
        }

        Best best;

        best_start(&best);
        const int groups = S32(hero);

        for (int g = 0; g < groups; ++g) {
            const gaddr h = hero + 0x10 + 0x10 * (gaddr)g;
            const V3 s = v3((float)U16(h), (float)U16(h + 2), (float)U16(h + 4));
            const float rr = fadd(r64, (float)U16(h + 6));
            const V3 dd = vsub(s, c64);
            const V3 sq = vmul(dd, dd);
            const float v = fadd(fadd(fsub(sq.v[1], fmul(rr, rr)), sq.v[0]), sq.v[2]);

            if (!neg(v) && !(fb(v) == 0 && fb(sq.v[0]) == 0)) {
                continue;
            }

            const int nv = U16(h + 0xA);
            const int nt = U8(h + 8);
            const gaddr data = U32(h + 0xC);

            /* Decoded two at a time (at least once), vf2 the second, w its fourth halfword. */
            g_vf2w = U16(data + 16 * (gaddr)(nv > 0 ? (nv + 1) / 2 : 1) - 2);

            for (int i = 0; i < nv && i < 2048; ++i) {
                const gaddr vp = data + 8 * (gaddr)i;

                const int16_t hv[3] =
                    {(int16_t)U16(vp), (int16_t)U16(vp + 2), (int16_t)U16(vp + 4)};
                uint32_t code = 0;

                for (int k = 0; k < 3; ++k) {
                    const int below = (int16_t)(hv[k] - lo16[k]) < 0;
                    const int above = (int16_t)(hi16[k] - hv[k]) < 0;

                    code |= (uint32_t)(below | (above << 1)) << (8 * k);
                }

                g_verts[i].p = v3((float)U16(vp), (float)U16(vp + 2), (float)U16(vp + 4));
                g_verts[i].code = code;
            }

            const gaddr tris = data + 8 * (gaddr)nv;

            for (int t = 0; t < nt; ++t) {
                const gaddr tp = tris + 4 * (gaddr)t;
                const int i0 = U8(tp), i1 = U8(tp + 1), i2 = U8(tp + 2);

                if (i0 >= nv || i1 >= nv || i2 >= nv) {
                    continue;
                }

                const Vert* v0 = &g_verts[i0];
                const Vert* v1 = &g_verts[i1];
                const Vert* v2 = &g_verts[i2];

                if ((v0->code & v1->code & v2->code) != 0) {
                    continue;
                }

                g_vf2w = v1->code;
                V3 pt, nrm, e1, e2;
                float d2;

                if (!sphere_tri(0, c64, v0->p, v1->p, v2->p, best_d, &pt, &d2, &nrm, &e1, &e2)) {
                    continue;
                }

                best_d = fmul(d2, shrink);
                record(&best, U8(tp + 3), pt, nrm, v0->p, e1, e2, vzero(), 0);
            }
        }

        if (best.have) {
            const float q = fdiv(r64, fsqrt(best_d));
            const float k = 1.0f / 64.0f;
            const V3 w = vmuls(vmuls(vsub(c64, best.point), q), k);

            write_out(x->out, &best, 6);
            vstw(x->out + 0x30, vadd(w, vmuls(best.point, k)), g_vf2w);
            result = 1;
        }
    }

    trace(4, result);
    fesetround(fr);

    return result;
}

/* ---- The entry points, and the check against the retail kernels ----
 *
 * With OPENRAC_COLL_CHECK set, each query also runs the kernel's own instructions (hostgen's
 * translation of its assembly from the player's disc, hostgen.json "asm" "shadows") on the same
 * state, and collision_check.c says where the two differ. The game goes on with this file's result.
 */

/* What a check puts back between the two runs: the kernels' state kept here between calls. */
void rac1_coll_state(void* to, const void* from, size_t* size) {
    struct {
        uint32_t r7;
        gaddr joints;
    } st;

    *size = sizeof st;

    if (to != NULL) {
        st.r7 = g_r7;
        st.joints = g_joints;
        memcpy(to, &st, sizeof st);
    }

    if (from != NULL) {
        memcpy(&st, from, sizeof st);
        g_r7 = st.r7;
        g_joints = st.joints;
    }
}

/* The hit registers as this file leaves them (vf25..vf29, vf2's w), for the check to compare. */
const uint32_t (*rac1_coll_vf(void))[4] {
    return (const uint32_t (*)[4])g_vf;
}

/* The CollOutput the queries of the loaded program write. */
gaddr rac1_coll_output(int boot) {
    return boot && openrac_game_loaded_overlay() < 0 ? BOOT.out : level_ctx()->out;
}

int rac1_coll_host(int kind, const RacCollArgs* a) {
    switch (kind) {
        case RAC_COLL_LINE:
            return host_line(a->u[0], a->u[1], (int)a->u[2], (int)a->u[3], (int)a->u[4]);
        case RAC_COLL_LINE_BOOT:
            return host_line_boot(a->u[0], a->u[1], (int)a->u[2], (int)a->u[3], (int)a->u[4]);
        case RAC_COLL_SPHERE:
            return host_sphere(a->f[0], a->u[0], (int)a->u[1], a->u[2]);
        case RAC_COLL_CAPSULE:
            return host_capsule(a->f[0], a->f[1], a->u[0], (int)a->u[1], (int)a->u[2]);
        case RAC_COLL_SPHERE_MOBYS:
            return host_sphere_mobys(a->f[0], a->u[0], (int)a->u[1], a->u[2], a->u[3]);
        case RAC_COLL_HERO_GROUPS:
            return host_hero_groups(a->f[0], a->u[0]);
        default:
            return 0;
    }
}

static inline int coll_run(int kind, const RacCollArgs* a) {
    g_hit_note_count = 0;
    const int result = rac1_coll_checking() ? rac1_coll_check(kind, a) : rac1_coll_host(kind, a);

    /* After the query (and its check), so a hit a mod takes back is not a difference. */
    if (g_hit_note_count > 0) {
        gaddr notes[HIT_NOTES];
        const int count = g_hit_note_count;

        memcpy(notes, g_hit_notes, sizeof(gaddr) * (size_t)count);
        g_hit_note_count = 0;

        for (int i = 0; i < count; ++i) {
            rac1_world_hit_recorded(notes[i]);
        }
    }

    return result;
}

/* The executable's line query: its own globals, or with a level loaded (where retail runs the level's
 * copy of this kernel) the level's. */
int func_001EFE10(gaddr a0, gaddr a1, int a2, int a3, int a4) {
    const RacCollArgs a = {{0.0f, 0.0f}, {a0, a1, (uint32_t)a2, (uint32_t)a3, (uint32_t)a4}};

    return coll_run(RAC_COLL_LINE_BOOT, &a);
}

/* CollLine_Fix(a, b, flags, ignore, hit template): the hit nearest a on the segment a -> b, world mesh
 * then mobys; 1 with CollOutput filled, else 0. */
int func_L00_001EFFF0(gaddr a0, gaddr a1, int a2, int a3, int a4) {
    /* A figure's shot posts no hit records (figure_items.c). */
    if (a4 != 0 && rac1_figure_owned(rac1_updating_moby())) {
        a4 = 0;
        rac1_figure_hit_dropped("line hit template");
    }

    const RacCollArgs a = {{0.0f, 0.0f}, {a0, a1, (uint32_t)a2, (uint32_t)a3, (uint32_t)a4}};

    return coll_run(RAC_COLL_LINE, &a);
}

/* The sphere query (radius, centre, flags, ignore): the closest face within the radius, the centre
 * pushed out to touch it (+0x30). */
int func_L00_001F10E0(float a0, gaddr a1, int a2, gaddr a3) {
    const RacCollArgs a = {{a0, 0.0f}, {a1, (uint32_t)a2, a3, 0, 0}};

    return coll_run(RAC_COLL_SPHERE, &a);
}

/* The vertical capsule query (radius, height, base, flags, ignore): the hero's body. */
int func_L00_001F1D20(float a0, float a1, gaddr a2, int a3, RAC1_COLL_CAPSULE_IGNORE a4) {
    const RacCollArgs a = {{a0, a1}, {a2, (uint32_t)a3, (uint32_t)a4, 0, 0}};

    return coll_run(RAC_COLL_CAPSULE, &a);
}

/* coll_sphere_mobys(radius, centre, flags, ignore, hit template): every moby the sphere touches, in
 * grid order, listed (0-terminated) at the list address; returns how many. CollOutput gets +0x18 = the
 * first, +0x1C = 0x3F, +0x20 = (0, 0, 0, 1); with a template each listed moby with mode bit 0x4000 gets
 * a hit record. */
int func_L00_001F2BE8(float a0, gaddr a1, int a2, gaddr a3, gaddr a4) {
    if (a4 != 0 && rac1_figure_owned(rac1_updating_moby())) {
        a4 = 0;
        rac1_figure_hit_dropped("sphere hit template");
    }

    const RacCollArgs a = {{a0, 0.0f}, {a1, (uint32_t)a2, a3, a4, 0}};

    return coll_run(RAC_COLL_SPHERE_MOBYS, &a);
}

/* Sphere against the hero-only collision groups (radius, centre), after each capsule pass of the hero:
 * everything at x64, groups culled by their bounding sphere, vertices unsigned and absolute. */
int func_L00_001F34F0(float a0, gaddr a1) {
    const RacCollArgs a = {{a0, 0.0f}, {a1, 0, 0, 0, 0}};

    return coll_run(RAC_COLL_HERO_GROUPS, &a);
}

/* ---- The collision triangles in a box, for the mods (interface 1.12) ----
 *
 * What the queries above test, read out as triangles for a mod's own physics (a hoverboard's): the
 * level's cells and the collision meshes of the mobys on the moby grid, decoded as the kernels
 * decode them, in world units. Nothing here is a query of the game's: no stamp, no hit log, no
 * vector register and no scratch the kernels use is touched, so the game's next query sees what it
 * would have seen. Host floats throughout: the triangles are for the mod, not for the game. */

typedef struct {
    float corners[3][3];
    float normal[3];
    uint32_t type;
    int32_t moby;
} CollTriangle; /* openrac_collision_triangle's layout */

typedef struct {
    float lo[3], hi[3];
    CollTriangle* out;
    int max;
    int count;
} TriangleSink;

/* Adds the triangle when its bounds meet the box; its normal from its corners, unit length (0 for
 * a degenerate one). */
static void sink_triangle(TriangleSink* s, const float p[3][3], uint32_t type, int32_t moby) {
    for (int k = 0; k < 3; ++k) {
        const float lo = fminf(p[0][k], fminf(p[1][k], p[2][k]));
        const float hi = fmaxf(p[0][k], fmaxf(p[1][k], p[2][k]));

        if (hi < s->lo[k] || lo > s->hi[k]) {
            return;
        }
    }

    if (s->count < s->max) {
        CollTriangle* t = &s->out[s->count];

        float e1[3], e2[3];

        for (int k = 0; k < 3; ++k) {
            for (int c = 0; c < 3; ++c) {
                t->corners[c][k] = p[c][k];
            }

            e1[k] = p[1][k] - p[0][k];
            e2[k] = p[2][k] - p[0][k];
        }

        const float n[3] =
            {e1[1] * e2[2] - e1[2] * e2[1],
             e1[2] * e2[0] - e1[0] * e2[2],
             e1[0] * e2[1] - e1[1] * e2[0]};
        const float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

        for (int k = 0; k < 3; ++k) {
            t->normal[k] = len > 0.0f ? n[k] / len : 0.0f;
        }

        t->type = type;
        t->moby = moby;
    }

    ++s->count;
}

/* A cell's vertex as decode_vertices reads it (x << 6, y << 6, z << 4, in 1/1024 of a unit from
 * the cell's centre), in world units. */
static void cell_vertex(const Cell* c, int i, const float centre[3], float out[3]) {
    const uint32_t w = U32(c->vertices + 4 * (gaddr)i);

    const int32_t f[3] =
        {((int32_t)(w << 22)) >> 22, ((int32_t)(w << 12)) >> 22, ((int32_t)w) >> 20};
    const int16_t h[3] = {(int16_t)(f[0] << 6), (int16_t)(f[1] << 6), (int16_t)(f[2] << 4)};

    for (int k = 0; k < 3; ++k) {
        out[k] = centre[k] + (float)h[k] / 1024.0f;
    }
}

/* The cells of a box are at most this many each way (a cell is 4 units): a box larger than 1024
 * units is cut to its low corner's 1024. */
#define TRIANGLE_CELLS_MAX 256

static void level_triangles(gaddr mesh, TriangleSink* s) {
    const int extended = collision_has_extended_tree(mesh);
    const int top = (extended ? 131072 : 1024) / 4 - 1;

    int lo[3], hi[3];

    for (int k = 0; k < 3; ++k) {
        lo[k] = s->lo[k] <= 0.0f ? 0 : (int)(s->lo[k] / 4.0f);
        hi[k] = s->hi[k] <= 0.0f ? -1 : (int)(s->hi[k] / 4.0f);

        if (hi[k] > top) {
            hi[k] = top;
        }

        if (hi[k] - lo[k] >= TRIANGLE_CELLS_MAX) {
            hi[k] = lo[k] + TRIANGLE_CELLS_MAX - 1;
        }
    }

    for (int z = lo[2]; z <= hi[2]; ++z) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            for (int x = lo[0]; x <= hi[0]; ++x) {
                Cell cell;

                if (!cell_open(mesh, cell_word(mesh, x, y, z), &cell)) {
                    continue;
                }

                const float centre[3] =
                    {(float)(x * 4) + 2.0f, (float)(y * 4) + 2.0f, (float)(z * 4) + 2.0f};
                int vi[3], ty;

                for (int j = 0; cell_triangle(&cell, j, vi, &ty); ++j) {
                    if (vi[0] >= cell.nv || vi[1] >= cell.nv || vi[2] >= cell.nv) {
                        continue;
                    }

                    float p[3][3];

                    for (int c = 0; c < 3; ++c) {
                        cell_vertex(&cell, vi[c], centre, p[c]);
                    }

                    sink_triangle(s, p, (uint32_t)ty, -1);
                }
            }
        }
    }
}

static int slot_order(const void* a, const void* b) {
    const uint16_t x = *(const uint16_t*)a, y = *(const uint16_t*)b;

    return (x > y) - (x < y);
}

/* The mobys with collision on the grid's cells under the box, each once, by slot; their meshes as
 * moby_mesh_verts places them (the rows times the scale, from the moby's position). */
static void moby_triangles(const Ctx* x, TriangleSink* s) {
    const int expanded = openrac_guest_ram_size > GUEST_RAM_SIZE;
    const int top = expanded ? 8191 : 63;

    int lo[2], hi[2];

    for (int k = 0; k < 2; ++k) {
        lo[k] = s->lo[k] <= 0.0f ? 0 : (int)(s->lo[k] / 16.0f);
        hi[k] = s->hi[k] <= 0.0f ? -1 : (int)(s->hi[k] / 16.0f);

        if (hi[k] > top) {
            hi[k] = top;
        }

        if (hi[k] - lo[k] >= TRIANGLE_CELLS_MAX / 4) {
            hi[k] = lo[k] + TRIANGLE_CELLS_MAX / 4 - 1;
        }
    }

    static uint16_t slots[4096];
    int n = 0;

    for (int gy = lo[1]; gy <= hi[1]; ++gy) {
        for (int gx = lo[0]; gx <= hi[0]; ++gx) {
            int count;
            const gaddr list = grid_cell(x, (unsigned)gx, (unsigned)gy, &count);

            for (int i = 0; i < count && n < (int)(sizeof slots / sizeof slots[0]); ++i) {
                slots[n++] = U16(list + 2 * (gaddr)i);
            }
        }
    }

    qsort(slots, (size_t)n, sizeof slots[0], slot_order);

    for (int i = 0; i < n; ++i) {
        if (i > 0 && slots[i] == slots[i - 1]) {
            continue;
        }

        const gaddr m = moby_at(x, slots[i]);

        if (U8(m + 0x20) >= 0x80 || U32(m + 0x94) == 0 || unbounded(m)) {
            continue;
        }
        /* Its bounding sphere (+0, radius +0xC) against the box. The sphere is in the kernels'
         * units, 1024 to the game's (moby_pose scales the position as they do). */
        float d2 = 0.0f;

        for (int k = 0; k < 3; ++k) {
            const float c = F32(m + 4 * (gaddr)k) / 1024.0f;
            const float e = c < s->lo[k] ? s->lo[k] - c : (c > s->hi[k] ? c - s->hi[k] : 0.0f);

            d2 += e * e;
        }

        const float radius = F32(m + 0xC) / 1024.0f;

        if (d2 > radius * radius) {
            continue;
        }

        MobyColl mc;

        moby_head(m, 0, &mc);

        if (mc.vb <= 0) {
            continue;
        }

        moby_mesh(&mc);
        float rows[3][3];

        for (int r = 0; r < 3; ++r) {
            for (int k = 0; k < 3; ++k) {
                rows[r][k] = F32(m + 0xC0 + 0x10 * (gaddr)r + 4 * (gaddr)k) * F32(m + 0x2C);
            }
        }

        const float pos[3] = {F32(m + 0x10), F32(m + 0x14), F32(m + 0x18)};

        for (int fi = 0; fi < mc.nfaces; ++fi) {
            const gaddr f = mc.faces + (mc.extended_indices ? 8u : 4u) * (gaddr)fi;

            const int vi[3] = {
                mc.extended_indices ? U16(f) : U8(f),
                mc.extended_indices ? U16(f + 2) : U8(f + 1),
                mc.extended_indices ? U16(f + 4) : U8(f + 2),
            };
            const uint32_t ty = U8(f + (mc.extended_indices ? 6u : 3u));

            float p[3][3];
            int ok = 1;

            for (int c = 0; c < 3 && ok; ++c) {
                ok = vi[c] < mc.nverts;

                if (!ok) {
                    break;
                }

                const gaddr v = mc.verts + 8 * (gaddr)vi[c];
                const float l[3] = {(float)S16(v), (float)S16(v + 2), (float)S16(v + 4)};

                for (int k = 0; k < 3; ++k) {
                    p[c][k] =
                        pos[k]
                        + (rows[0][k] * l[0] + rows[1][k] * l[1] + rows[2][k] * l[2]) / 1024.0f;
                }
            }

            if (ok) {
                sink_triangle(s, p, ty, (int32_t)slots[i]);
            }
        }
    }
}

int rac1_collision_triangles(const float lo[3], const float hi[3], void* out, int max) {
    if (lo == NULL || hi == NULL || !rac1_level_running()) {
        return 0;
    }

    TriangleSink s;

    for (int k = 0; k < 3; ++k) {
        if (!isfinite(lo[k]) || !isfinite(hi[k]) || hi[k] < lo[k]) {
            return 0;
        }

        s.lo[k] = lo[k];
        s.hi[k] = hi[k];
    }

    s.out = (CollTriangle*)out;
    s.max = out != NULL && max > 0 ? max : 0;
    s.count = 0;
    const Ctx* x = level_ctx();
    const gaddr mesh = U32(x->out);

    if (mesh != 0) {
        level_triangles(mesh, &s);
    }

    if (U32(x->mobys) != 0) {
        moby_triangles(x, &s);
    }

    return s.count;
}
