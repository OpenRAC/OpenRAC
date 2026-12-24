/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The hand-written VU0 routine func_L01_003FB640 of src/levels/shared/L01_003FB640.c, in C: a sphere
 * against the level's collision cells (4 units each) and then against the mobys near it (their static
 * meshes and their sphere, box-less capsule and cylinder primitives). Lengths are in 1/1024 units.
 * flags: 1 skips the level, 2 skips the mobys' primitives (and the skinned
 * mobys without a mesh), 4 picks the mobys' second
 * primitive set, 0x10 two-sided faces, 0x20 ignores the faces of kind flags>>8, 0x40 collects every
 * touch into D_L01_001DFC08 (returns the count) instead of keeping the nearest in D_L01_001EAA00,
 * 0x80 ignores faces of kind bit 0x80.
 * The w lanes (and, for a touch of a primitive alone, the face vectors) the disc takes from the
 * caller's VU0 registers are zero here. */
#include "common.h"

extern u8 *D_L01_001DFC08; /* the collected touches, 0x40 bytes each */
extern u8 *D_L01_001E001C; /* the mobys, 0x100 bytes each */
extern u8 D_L01_001EAA00[];
extern u8 D_L01_00201D60[]; /* 64x64 cells of 16 units: {u16 offset; u8 count}; lists at +0x4000 */

extern void func_L01_0043F128(u8 *moby, u32 count, u8 *dest); /* skins a moby's vertices */
extern void func_L01_0043B980(u8 *moby);

typedef struct {
    f32 x, y, z, w;
} __attribute__((aligned(16))) Vec;

typedef union {
    f32 f;
    u32 i;
} Bits;

/* The bits of a float as a signed word (the routines test signs this way). */
static s32 bits(f32 f) {
    Bits b;

    b.f = f;
    return b.i;
}

/* The float with the bits x. */
static f32 float_of(u32 x) {
    Bits b;

    b.i = x;
    return b.f;
}

/* VU0's square root (of the magnitude). */
static f32 root(f32 x) {
    return __builtin_sqrtf(__builtin_fabsf(x));
}

/* Component-wise a - b (w is left zero). */
static Vec vsub(Vec a, Vec b) {
    Vec r;

    r.x = a.x - b.x;
    r.y = a.y - b.y;
    r.z = a.z - b.z;
    r.w = 0.0f;
    return r;
}

/* Component-wise a + b (w is left zero). */
static Vec vadd(Vec a, Vec b) {
    Vec r;

    r.x = a.x + b.x;
    r.y = a.y + b.y;
    r.z = a.z + b.z;
    r.w = 0.0f;
    return r;
}

/* Component-wise a * b (w is left zero). */
static Vec vmul(Vec a, Vec b) {
    Vec r;

    r.x = a.x * b.x;
    r.y = a.y * b.y;
    r.z = a.z * b.z;
    r.w = 0.0f;
    return r;
}

/* a scaled by s (w is left zero). */
static Vec vscale(Vec a, f32 s) {
    Vec r;

    r.x = a.x * s;
    r.y = a.y * s;
    r.z = a.z * s;
    r.w = 0.0f;
    return r;
}

/* a + b * s. */
static Vec vmadd(Vec a, Vec b, f32 s) {
    return vadd(a, vscale(b, s));
}

/* The cross product a x b. */
static Vec vcross(Vec a, Vec b) {
    Vec r;

    r.x = a.y * b.z - b.y * a.z;
    r.y = a.z * b.x - b.z * a.x;
    r.z = a.x * b.y - b.x * a.y;
    r.w = 0.0f;
    return r;
}

/* The dot product, x + y first. */
static f32 dot(Vec a, Vec b) {
    Vec p = vmul(a, b);
    f32 sum = p.x + p.y;

    return sum + 1.0f * p.z;
}

/* VU0's max: compares the words as sign and magnitude. */
static f32 vmax(f32 a, f32 b) {
    s32 x = bits(a), y = bits(b);

    if (x < 0) {
        x ^= 0x7FFFFFFF;
    }
    if (y < 0) {
        y ^= 0x7FFFFFFF;
    }
    return x > y ? a : b;
}

/* VU0's min. */
static f32 vmin(f32 a, f32 b) {
    s32 x = bits(a), y = bits(b);

    if (x < 0) {
        x ^= 0x7FFFFFFF;
    }
    if (y < 0) {
        y ^= 0x7FFFFFFF;
    }
    return x < y ? a : b;
}

static f32 dot_yx(Vec a, Vec b) {
    Vec p = vmul(a, b);
    f32 sum = p.y + p.x;

    return sum + 1.0f * p.z;
}

/* v * s on x, y and z, keeping w. */
static void scale3(Vec *v, f32 s) {
    v->x = v->x * s;
    v->y = v->y * s;
    v->z = v->z * s;
}

/* r0 * v.x + r1 * v.y + r2 * v.z + t * k, keeping v's w. */
static void place(Vec *v, const Vec *r, const Vec *t) {
    Vec a = *v;

    v->x = r[0].x * a.x + r[1].x * a.y + r[2].x * a.z + t->x * 1.0f;
    v->y = r[0].y * a.x + r[1].y * a.y + r[2].y * a.z + t->y * 1.0f;
    v->z = r[0].z * a.x + r[1].z * a.y + r[2].z * a.z + t->z * 1.0f;
}

/* The list of the cell (x, y, z) in the level's collision tree (func_L01_003FA550). */
static u32 level_cell(const u8 *tree, s32 x, s32 y, s32 z) {
    const u8 *node;
    s32 i;
    u32 off;

    i = z - *(const u16 *)tree;
    if (i < 0 || *(const u16 *)(tree + 2) - i <= 0) {
        return 0;
    }
    off = (u32)*(const u16 *)(tree + 4 + i * 2) << 2;
    if (off == 0) {
        return 0;
    }
    node = tree + off;
    i = y - *(const u16 *)node;
    if (i < 0 || *(const u16 *)(node + 2) - i <= 0) {
        return 0;
    }
    off = *(const u32 *)(node + 4 + i * 4);
    if (off == 0) {
        return 0;
    }
    node = tree + off;
    i = x - *(const u16 *)node;
    if (i < 0 || *(const u16 *)(node + 2) - i <= 0) {
        return 0;
    }
    return *(const u32 *)(node + 4 + i * 4);
}

/* The scratchpad's DMA: `what` is (main memory offset << 8) | quadwords. */
static void fetch(u8 *to, const u8 *base, u32 what) {
    const u8 *from = base + (what >> 8);
    u32 n = (what & 0xFF) * 4;
    u32 i;

    for (i = 0; i < n; i++) {
        ((u32 *)to)[i] = ((const u32 *)from)[i];
    }
}

#define VERTS ((Vec *)0x70002000)
#define CELLS 0x70003800

/* Everything one query carries from test to test. */
typedef struct {
    u32 flags;
    Vec center, rel, origin; /* the sphere; the same from origin; the current cell or moby */
    f32 r, best2;
    Vec hit, n, a, b, c; /* the nearest touch */
    Vec lo, hi;          /* the ends of the last capsule or box */
    u8 *owner;
    u32 kind;
    u8 *out;
    s32 room;
    u32 w2, w3; /* w lanes left by the last loads */
    u32 spill;  /* the w lane a collected face's third corner takes: left by the mesh or primitive test */
    u32 spare;  /* goes into the skin cache's second tag word */
    u8 *ignore;
} Query;

/* Room for one more collected touch, or 0 when the buffer is full. */
static u8 *take(Query *q) {
    u8 *at = q->out;

    if (q->room == 0) {
        return 0;
    }
    q->room -= 0x40;
    q->out += 0x40;
    return at;
}

/* Tests one face of the vertices in the scratchpad; returns 0 when the buffer overflows. */
static s32 face_test(Query *q, u32 face, u8 *owner) {
    Vec *va = &VERTS[face & 0xFF];
    Vec *vb = &VERTS[(face >> 8) & 0xFF];
    Vec *vc = &VERTS[(face >> 16) & 0xFF];
    u32 kind = face >> 24;
    Vec zero = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec a, b, c, e1, e2, rel, n, m, hit, s_a, s_b, s_c;
    f32 plane, t, dist2;

    q->spare = bits(vb->w);
    if ((s32)(bits(va->w) & bits(vb->w) & bits(vc->w)) > 0) {
        return 1;
    }
    a = *va;
    b = *vb;
    c = *vc;
    q->w2 = bits(b.w);
    q->w3 = bits(c.w);
    if (q->flags & 0x80 & kind) {
        return 1;
    }
    e1 = vsub(b, a);
    e2 = vsub(c, a);
    rel = vsub(q->rel, a);
    q->spare = ((q->flags >> 8) ^ kind) & 0x1F;
    if ((q->flags & 0x20) && q->spare == 0) {
        return 1;
    }
    n = vcross(e2, e1);
    plane = dot(rel, n);
    t = plane / dot(n, n);
    q->spare = 0;
    if (!(q->flags & 0x10) && (s32)bits(plane) < 0) {
        return 1;
    }
    m = vscale(n, t);
    hit = vmadd(vadd(rel, zero), vsub(zero, n), t);
    dist2 = dot(m, m);
    s_a = vcross(hit, e1);
    s_b = vcross(e2, hit);
    s_c = vcross(vsub(hit, e1), vsub(e2, e1));
    if ((s32)bits(q->best2 - dist2) < 0) {
        return 1;
    }
    q->spare = bits(s_a.x * n.x);
    {
        f32 i = dot_yx(s_a, n);
        f32 j = dot_yx(s_b, n);
        f32 k = dot_yx(s_c, n);

        if ((s32)bits(i) < 0 || (s32)bits(j) < 0 || (s32)bits(k) < 0) {
            /* outside: the nearest point of the edge it is beyond */
            Vec start, end, along, gap;
            f32 s;

            if ((s32)bits(i) < 0) {
                start = vadd(zero, zero);
                end = vadd(e1, zero);
            } else if ((s32)bits(j) < 0) {
                start = vadd(e2, zero);
                end = vadd(zero, zero);
            } else {
                start = vadd(e1, zero);
                end = vadd(e2, zero);
            }
            gap = vsub(hit, start);
            along = vsub(end, start);
            s = dot(gap, along) / dot(along, along);
            s = vmin(vmax(s + 0.0f, 0.0f), 1.0f);
            hit = vmadd(vadd(start, zero), along, s);
            gap = vsub(hit, vsub(q->rel, a));
            dist2 = dot(gap, gap);
            if ((s32)bits(q->best2 - dist2) < 0) {
                return 1;
            }
        }
    }
    q->owner = owner;
    a = vadd(a, q->origin);
    q->kind = kind + 0x1000;
    q->best2 = dist2 * float_of(0x3F7FDF3Bu);
    q->n = vadd(n, zero);
    q->a = vadd(zero, a);
    q->b = vadd(e1, a);
    q->c = vadd(e2, a);
    if (q->flags & 0x40) {
        Vec sq = vmul(q->n, q->n);
        f32 k = float_of(0x3A800000u);
        Vec *at;

        q->best2 = q->r * q->r;
        q->w3 = 0;
        at = (Vec *)take(q);
        if (at == 0) {
            return 0;
        }
        at[0] = vscale(q->a, k);
        at[1] = vscale(q->b, k);
        at[2] = vscale(q->c, k);
        at[2].w = float_of(q->spill);
        at[3] = q->n;
        at[3].w = 1.0f * (sq.x + sq.y + 1.0f * sq.z);
        *(u32 *)&at[0].w = q->kind;
        *(u32 *)&at[1].w = (u32)q->owner;
    } else {
        q->hit = vadd(hit, a);
    }
    return 1;
}

/* Runs the faces of a list, then its first `quads` faces again as their second triangles, whose
 * fourth corners follow the list. */
static s32 faces(Query *q, u8 *list, u8 *end, s32 quads, u8 *owner) {
    u8 *f;

    for (;;) {
        for (f = list; f != end; f += 4) {
            if (!face_test(q, *(u32 *)f, owner)) {
                return 0;
            }
        }
        if (quads == 0) {
            return 1;
        }
        {
            u8 *fourth = end;
            s32 i;

            for (i = 0; i < quads; i++) {
                list[i * 4 + 1] = list[i * 4 + 2];
                list[i * 4 + 2] = *fourth++;
            }
        }
        end = list + quads * 4;
        quads = 0;
    }
}

/* The level's part: every cell the sphere's box meets. */
static void level_part(Query *q, const Vec *lo, const Vec *hi) {
    u8 *tree = *(u8 **)D_L01_001EAA00;
    Vec one = {4096.0f, 4096.0f, 4096.0f, 0.0f};
    s32 x0 = (u32)(s32)lo->x >> 2, y0 = (u32)(s32)lo->y >> 2, z0 = (u32)(s32)lo->z >> 2;
    s32 x1 = (u32)(s32)hi->x >> 2, y1 = (u32)(s32)hi->y >> 2, z1 = (u32)(s32)hi->z >> 2;
    f32 far2 = 0.0f - q->r * q->r;
    Vec *cell = (Vec *)CELLS;
    s32 first = 1;
    s32 x, y, z;

    q->lo.x = (f32)(s32)((u32)x0 << 12);
    q->lo.y = (f32)(s32)((u32)y0 << 12);
    q->lo.z = (f32)(s32)((u32)z0 << 12);
    q->hi.x = 2048.0f;
    *(u64 *)0x70000000 = 0;
    for (z = z0;; z++) {
        for (y = y0;; y++) {
            for (x = x0;; x++) {
                Vec o, top, p, mid;
                f32 d;

                o.x = (f32)(s32)((u32)x << 12);
                o.y = (f32)(s32)((u32)y << 12);
                o.z = (f32)(s32)((u32)z << 12);
                o.w = 0.0f;
                top = vadd(o, one);
                p.x = vmin(vmax(o.x, q->center.x), top.x);
                p.y = vmin(vmax(o.y, q->center.y), top.y);
                p.z = vmin(vmax(o.z, q->center.z), top.z);
                p = vsub(p, q->center);
                p = vmul(p, p);
                d = far2 + p.x;
                d = d + 1.0f * p.y;
                d = d + 1.0f * p.z;
                if ((s32)bits(d) < 0) {
                    u32 what;

                    mid.x = o.x + 2048.0f;
                    mid.y = o.y + 2048.0f;
                    mid.z = o.z + 2048.0f;
                    mid.w = 0.0f;
                    what = level_cell(tree, x, y, z);
                    *cell = mid;
                    *(u32 *)&cell->w = what;
                    if (what != 0) {
                        cell++;
                        if (first) {
                            first = 0;
                            fetch((u8 *)0x70000000, tree, what);
                        }
                    }
                }
                if (x == x1) {
                    break;
                }
            }
            if (y == y1) {
                break;
            }
        }
        if (z == z1) {
            break;
        }
    }
    *(u32 *)&cell->w = 0;
}

/* The faces of the cells level_part listed; 0 when the buffer overflows. */
static s32 level_faces(Query *q, const Vec *blo, const Vec *bhi) {
    u8 *tree = *(u8 **)D_L01_001EAA00;
    Vec *cell = (Vec *)CELLS;
    u8 *buf = (u8 *)0x70001000;
    Vec lo, hi;

    for (;; cell++) {
        u32 next;
        u8 *list, *packed;
        s32 count, i, k;
        s16 lim_lo[3], lim_hi[3];

        if (bits(cell->w) == 0) {
            return 1;
        }
        next = bits(cell[1].w);
        q->origin = *cell;
        buf = (u8 *)((u32)buf ^ 0x1000);
        if (next != 0) {
            u8 *other = (u8 *)((u32)buf ^ 0x1000);

            *(u64 *)other = 0;
            fetch(other, tree, next);
        }
        count = buf[2];
        lo = vsub(*blo, q->origin);
        hi = vsub(*bhi, q->origin);
        q->spare = 0xFFC00;
        q->rel = vsub(q->center, q->origin);
        if (count == 0) {
            continue;
        }
        lim_lo[0] = (s16)(s32)lo.x;
        lim_lo[1] = (s16)(s32)lo.y;
        lim_lo[2] = (s16)(s32)lo.z;
        lim_hi[0] = (s16)(s32)hi.x;
        lim_hi[1] = (s16)(s32)hi.y;
        lim_hi[2] = (s16)(s32)hi.z;
        packed = buf + 4;
        q->w2 = 0; /* the unpacking goes through the register w2 follows */
        for (i = 0; i < count; i += 2) {
            u32 pair[2];

            pair[0] = *(u32 *)(packed + i * 4);
            pair[1] = *(u32 *)(packed + i * 4 + 4);
            for (k = 0; k < 2; k++) {
                u32 w = pair[k];
                s16 v[3];
                u32 out = 0;
                s32 j;
                Vec *d = &VERTS[i + k];

                v[0] = (s16)((w & 0x3FF) << 6);
                v[1] = (s16)(((w >> 10) & 0x3FF) << 6);
                v[2] = (s16)((w >> 20) << 4);
                for (j = 0; j < 3; j++) {
                    if ((s16)(v[j] - lim_lo[j]) < 0) {
                        out |= 1u << (8 * j);
                    }
                    if ((s16)(lim_hi[j] - v[j]) < 0) {
                        out |= 2u << (8 * j);
                    }
                }
                d->x = (f32)v[0];
                d->y = (f32)v[1];
                d->z = (f32)v[2];
                d->w = float_of(out);
            }
        }
        list = buf + 4 + count * 4;
        if (!faces(q, list, list + buf[0] * 4, buf[3], tree)) {
            return 0;
        }
    }
}

/* A moby's static mesh into the scratchpad, turned and scaled; 0 when the buffer overflows. */
static s32 mesh_part(Query *q, u8 *moby, u8 *mesh, const Vec *row, f32 scale) {
    Vec turn[3], lo, hi;
    u32 start = *(u32 *)(mesh + 4) + 0x10;
    s32 left = *(s32 *)(mesh + 0xC);
    s16 *src = (s16 *)(mesh + start);
    Vec *dst = VERTS;
    u8 *list;
    s32 i, k;

    for (i = 0; i < 3; i++) {
        turn[i] = vscale(row[i], scale);
    }
    q->rel = vsub(q->center, q->origin);
    lo.x = q->rel.x - q->r;
    lo.y = q->rel.y - q->r;
    lo.z = q->rel.z - q->r;
    hi.x = q->rel.x + q->r;
    hi.y = q->rel.y + q->r;
    hi.z = q->rel.z + q->r;
    lo.w = hi.w = 0.0f;
    q->lo = lo;
    q->hi = hi;
    do {
        for (k = 0; k < 2; k++) {
            Vec v, p;
            u32 out = 0;

            v.x = (f32)src[k * 4];
            v.y = (f32)src[k * 4 + 1];
            v.z = (f32)src[k * 4 + 2];
            p.x = turn[0].x * v.x + turn[1].x * v.y + turn[2].x * v.z;
            p.y = turn[0].y * v.x + turn[1].y * v.y + turn[2].y * v.z;
            p.z = turn[0].z * v.x + turn[1].z * v.y + turn[2].z * v.z;
            if ((s32)bits(p.x - lo.x) < 0) {
                out |= 1;
            }
            if ((s32)bits(p.y - lo.y) < 0) {
                out |= 0x100;
            }
            if ((s32)bits(p.z - lo.z) < 0) {
                out |= 0x10000;
            }
            if ((s32)bits(hi.x - p.x) < 0) {
                out |= 2;
            }
            if ((s32)bits(hi.y - p.y) < 0) {
                out |= 0x200;
            }
            if ((s32)bits(hi.z - p.z) < 0) {
                out |= 0x20000;
            }
            p.w = float_of(out);
            dst[k] = p;
        }
        q->w2 = (u32)(s32)src[15];
        q->spill = q->w2;
        q->spare = (s32)bits(hi.x - dst[0].x) < 0 ? 2 : 0;
        src += 8;
        dst += 2;
        left -= 0x10;
    } while (left > 0);
    list = mesh + start + *(u32 *)(mesh + 0xC);
    return faces(q, list, list + *(u32 *)(mesh + 8), 0, moby);
}

/* The nearest point of the segment a..a+d to the sphere's centre, with radius w. */
static Vec on_segment(Query *q, Vec a, Vec d, f32 w) {
    Vec p;
    f32 t = dot(vsub(q->center, a), d) / dot(d, d);

    t = vmin(vmax(t + 0.0f, 0.0f), 1.0f);
    q->lo = a;
    q->lo.w = w;
    q->hi.x = a.x + d.x;
    q->hi.y = a.y + d.y;
    q->hi.z = a.z + d.z;
    p = vadd(a, vscale(d, t));
    p.w = w;
    return p;
}

/* A moby's primitives. Returns 0 to go on, 1 when the query is over (result in *done). */
static s32 prim_part(Query *q, u8 *moby, u8 *mesh, const Vec *row, f32 scale, const u8 *skin, s32 *done) {
    u8 *prim = mesh + 0x10;
    u32 set, off;
    s16 flags = 0;

    if ((q->flags & 2) || *(u32 *)(mesh + 4) == 0) {
        return 0;
    }
    set = (q->flags & 4) ? 1 : 2;
    off = *(u32 *)(moby + 0x9C);
    while (flags >= 0) {
        u32 disabled = off & 1;
        s32 type;
        u8 *p = prim;
        Vec c, gap, push, near;
        f32 reach, d2, d, inv, k;
        u32 bits2;

        off >>= 1;
        flags = *(s16 *)(p + 2);
        type = *(s8 *)p;
        prim += 0x20;
        if (disabled || !(set & flags)) {
            continue;
        }
        if (type == 1) {
            c = vscale(*(Vec *)(p + 0x10), scale);
            c.w = ((Vec *)(p + 0x10))->w * scale;
            place(&c, row, &q->origin);
        } else if (type == 2) {
            Vec head = *(Vec *)p, shift = *(Vec *)(p + 0x10);

            q->w2 = bits(head.w);
            q->w3 = bits(shift.w);
            c = *(const Vec *)(skin + (*(s32 *)(p + 4) << 4));
            c.w = head.w;
            c.x = c.x + shift.x;
            c.y = c.y + shift.y;
            c.z = c.z + shift.z;
            scale3(&c, scale);
            c.w = c.w * scale;
            place(&c, row, &q->origin);
        } else if (type == 3) {
            Vec head = *(Vec *)p, axis;

            c = *(Vec *)(p + 0x10);
            scale3(&c, scale);
            c.w = c.w * scale;
            place(&c, row, &q->origin);
            q->w2 = bits(head.w);
            q->w3 = bits(c.w);
            axis = vscale(row[2], head.y * scale);
            c = on_segment(q, c, axis, c.w);
        } else {
            Vec a = *(const Vec *)(skin + (*(s16 *)(p + 4) << 4));
            Vec b = *(const Vec *)(skin + (*(s16 *)(p + 6) << 4));
            Vec head = *(Vec *)p;

            q->w2 = bits(b.w);
            scale3(&a, scale);
            scale3(&b, scale);
            head.w = head.w * scale;
            q->w3 = bits(head.w);
            place(&a, row, &q->origin);
            place(&b, row, &q->origin);
            c = on_segment(q, a, vsub(b, a), head.w);
        }
        reach = q->r + c.w;
        reach = reach * reach;
        gap = vsub(c, q->center);
        d2 = dot(gap, gap);
        if ((s32)bits(reach - d2) < 0) {
            continue;
        }
        d = root(d2);
        inv = 1.0f / (d + 0.0f);
        d = d * 1.0f;
        k = vmin(d, c.w);
        push = vscale(vscale(vsub(q->center, c), inv + 0.0f), k);
        near = vadd(c, push);
        gap = vsub(near, q->center);
        d2 = dot(gap, gap);
        q->spill = q->w2;
        if ((s32)bits(q->best2 - d2) < 0) {
            continue;
        }
        bits2 = bits(d2);
        if (q->flags & 0x40) {
            f32 s = float_of(0x3A800000u);
            Vec *at = (Vec *)take(q);

            q->w3 = 0;
            q->kind = (u32)p;
            if (at == 0) {
                func_L01_0043B980(q->ignore);
                *done = 0;
                return 1;
            }
            at[0] = vscale(c, s);
            at[0].w = c.w * s;
            at[1] = (Vec){0.0f, 0.0f, 0.0f, 0.0f};
            at[2] = at[1];
            at[3] = at[1];
            if (type > 2) {
                scale3(&q->lo, s);
                q->lo.w = q->lo.w * s;
                scale3(&q->hi, s);
                at[0] = q->lo;
                at[1] = q->hi;
            }
            *(u32 *)&at[1].w = (u32)moby;
            continue;
        }
        q->owner = moby;
        q->kind = 0u - (u32)p;
        if ((s32)(bits2 - 0x3E000000u) < 0) {
            /* the centre is on the surface: push out along the line between the centres */
            Vec *g = (Vec *)D_L01_001EAA00;
            Vec out = vsub(q->center, c), surface, tip;
            f32 s = float_of(0x3A800000u);
            f32 len = dot(out, out);
            f32 total;

            total = (c.w + q->r) * s;
            out = vscale(out, 1.0f / root(len));
            surface = vadd(vscale(out, c.w * s), vscale(c, s));
            surface.w = float_of(q->w3);
            tip = vadd(vscale(out, total), vscale(c, s));
            out.w = total;
            g[5] = g[6] = g[7] = (Vec){0.0f, 0.0f, 0.0f, 1.0f};
            *(u32 *)(D_L01_001EAA00 + 0x18) = (u32)q->owner;
            *(u32 *)(D_L01_001EAA00 + 0x1C) = q->kind;
            g[4] = out;
            g[2] = surface;
            g[3] = tip;
            *done = 1;
            return 1;
        }
        q->best2 = d2 * 1.0f;
        q->hit = vadd((Vec){0.0f, 0.0f, 0.0f, 0.0f}, near);
        q->n = vadd((Vec){0.0f, 0.0f, 0.0f, 0.0f}, push);
    }
    return 0;
}

/* The mobys listed in the cells of 16 units that the box meets. Returns as prim_part. */
static s32 moby_part(Query *q, const Vec *lo, const Vec *hi, u32 frame, s32 *done) {
    u8 *mobys = D_L01_001E001C;
    s32 x0 = (u32)(s32)lo->x >> 14, y0 = (u32)(s32)lo->y >> 14;
    s32 x1 = (u32)(s32)hi->x >> 14, y1 = (u32)(s32)hi->y >> 14;
    u8 **pair = (u8 **)CELLS;
    u8 *skin = (u8 *)0x70000000;
    u8 *ignore = q->ignore;
    s32 x, y;

    for (y = y0;; y++) {
        for (x = x0;; x++) {
            u8 *entry = D_L01_00201D60 + x * 4 + y * 256;
            u8 *list = D_L01_00201D60 + 0x4000 + (*(u16 *)entry << 5);

            pair[0] = list;
            pair[1] = list + entry[2] * 2;
            pair += 2;
            if (x == x1) {
                break;
            }
        }
        if (y == y1) {
            break;
        }
    }
    *(u64 *)pair = 0;

    for (pair = (u8 **)CELLS; pair[0] != 0; pair += 2) {
        u8 *at;

        for (at = pair[0]; at != pair[1]; at += 2) {
            u8 *moby = mobys + (*(u16 *)at << 8);
            Vec ball = *(Vec *)moby, gap;
            u8 *mesh;
            f32 reach, scale, d;
            u32 stamp, count;
            Vec row[3];

            q->spill = 0;
            if (moby == ignore) {
                continue;
            }
            reach = q->r + ball.w;
            gap = vsub(ball, q->center);
            mesh = *(u8 **)(moby + 0x98);
            reach = reach * reach;
            gap = vmul(gap, gap);
            d = gap.x - reach;
            d = d + 1.0f * gap.y;
            d = d + 1.0f * gap.z;
            stamp = *(u32 *)(moby + 0xA0);
            if (stamp == frame || mesh == 0 || (s32)bits(d) > 0) {
                continue;
            }
            count = *(u16 *)(mesh + ((q->flags & 4) ? 0 : 2));
            *(u32 *)(moby + 0xA0) = frame;
            if (count != 0) {
                u32 key = *(u32 *)(moby + 0xAC);
                u32 *tags;
                s32 i;

                if (*(u32 *)(mesh + 0xC) == (u32)!(q->flags & 2)) {
                    continue;
                }
                tags = *(u32 **)(D_L01_001EAA00 + 8);
                skin = *(u8 **)(D_L01_001EAA00 + 4);
                for (i = 0; i < 8; i++) {
                    if (tags[i * 2] == key) {
                        break;
                    }
                    skin += 0x800;
                }
                if (i == 8) {
                    u32 slot = *(u32 *)(D_L01_001EAA00 + 0xC);

                    *(u32 *)(D_L01_001EAA00 + 0xC) = (slot + 1) & 7;
                    tags = *(u32 **)(D_L01_001EAA00 + 8);
                    tags[slot * 2] = key;
                    tags[slot * 2 + 1] = q->spare;
                    func_L01_0043F128(moby, count, *(u8 **)(D_L01_001EAA00 + 4) + (slot << 11));
                    skin = (u8 *)0x70000000;
                }
            }
            q->origin = vscale(*(Vec *)(moby + 0x10), 1024.0f);
            row[0] = *(Vec *)(moby + 0xC0);
            row[1] = *(Vec *)(moby + 0xD0);
            row[2] = *(Vec *)(moby + 0xE0);
            scale = *(f32 *)(moby + 0x2C);
            if (*(u32 *)(mesh + 0xC) != 0 && *(s32 *)(moby + 0x9C) >= 0) {
                if (!mesh_part(q, moby, mesh, row, scale)) {
                    func_L01_0043B980(ignore);
                    *done = 0;
                    return 1;
                }
            }
            if (prim_part(q, moby, mesh, row, scale, skin, done)) {
                return 1;
            }
        }
    }
    return 0;
}

/* The sphere (pos, radius, at most 10) against the level and the mobys but `ignore`. */
s32 func_L01_003FB640(Vec *pos, u32 flags, u8 *ignore, f32 radius) {
    Vec zero = {0.0f, 0.0f, 0.0f, 0.0f};
    Query q;
    Vec lo, hi, p = *pos;
    u32 frame = *(u32 *)(D_L01_001EAA00 + 0x10);
    u32 rbits = bits(radius);
    f32 r;
    s32 done;

    if ((s32)frame < 0) {
        return 0;
    }
    if ((s32)rbits > 0x41200000) {
        rbits = 0x41200000;
    }
    r = float_of(rbits);
    lo.x = p.x - r;
    lo.y = p.y - r;
    lo.z = p.z - r;
    hi.x = p.x + r;
    hi.y = p.y + r;
    hi.z = p.z + r;
    lo.w = hi.w = 0.0f;
    frame++;
    *(u32 *)(D_L01_001EAA00 + 0x10) = frame;
    if ((s32)bits(lo.x) < 0 || (s32)bits(lo.y) < 0 || (s32)bits(lo.z) < 0 || (s32)bits(hi.x - 1024.0f) >= 0 ||
        (s32)bits(hi.y - 1024.0f) >= 0 || (s32)bits(hi.z - 1024.0f) >= 0 || (s32)rbits <= 0) {
        return 0;
    }
    q.flags = flags;
    q.center = vscale(p, 1024.0f);
    q.r = r * 1024.0f;
    q.best2 = q.r * q.r;
    q.best2 = q.best2 * float_of(0x3F7FDF3Bu);
    q.hit = q.n = q.a = q.b = q.c = q.lo = q.hi = q.rel = q.origin = zero;
    q.owner = 0;
    q.kind = 0;
    q.out = D_L01_001DFC08;
    q.room = 0x8000;
    q.w2 = q.w3 = q.spill = 0;
    q.spare = (u32)D_L01_00201D60;
    q.ignore = ignore;

    {
        Vec blo = vscale(lo, 1024.0f), bhi = vscale(hi, 1024.0f);

        if (!(flags & 1)) {
            level_part(&q, &lo, &hi);
            if (!level_faces(&q, &blo, &bhi)) {
                func_L01_0043B980(ignore);
                return 0;
            }
        }
        q.spare = (u32)D_L01_00201D60;
        q.owner = 0; /* a touch of the level names no moby */
        if (moby_part(&q, &blo, &bhi, frame, &done)) {
            return done;
        }
    }
    if (q.kind == 0) {
        return 0;
    }
    if (flags & 0x40) {
        return (u32)(q.out - D_L01_001DFC08) >> 6;
    }
    {
        Vec *g = (Vec *)D_L01_001EAA00;
        f32 s = float_of(0x3A800000u);
        f32 k = q.r / root(q.best2);
        Vec push = vsub(q.center, q.hit);
        Vec hit = vscale(q.hit, s);

        g[2] = hit;
        g[4] = q.n;
        g[5] = vscale(q.a, s);
        g[6] = vscale(q.b, s);
        g[7] = vscale(q.c, s);
        *(u32 *)(D_L01_001EAA00 + 0x18) = (u32)q.owner;
        *(u32 *)(D_L01_001EAA00 + 0x1C) = q.kind;
        push = vscale(push, k);
        push = vscale(push, s);
        push = vadd(push, hit);
        push.w = float_of(q.w2);
        g[3] = push;
    }
    return 1;
}
