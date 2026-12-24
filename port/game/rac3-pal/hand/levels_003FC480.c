/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The hand-written VU0 routine func_L01_003FC480 in C: an upright capsule (radius, height) pushed out
 * of the world's triangles and of the mobys' collision shapes (triangle meshes, spheres, capsules).
 * Each touch moves the reported nearest distance down; the nearest one is left in the collision
 * globals with the position the capsule is pushed to.
 * The w lanes (and, for a touch of a moby's shape alone, the corners) the disc takes from the
 * caller's VU0 registers are zero here. */
#include "common.h"

extern u8 D_L01_001EAA00[]; /* the collision globals and the cache of posed moby vertices */
extern u8 D_L01_00201D60[]; /* the moby grid: 64 columns of {u16 list, u8 count}, lists at +0x4000 */
extern u8 *D_L01_001E001C;  /* the moby array, 0x100 bytes each */
extern void func_L01_0043F128(u8 *moby, s32 verts, u8 *out); /* poses a moby's collision vertices */

typedef struct {
    f32 x, y, z, w;
} __attribute__((aligned(16))) Vec;

typedef union {
    f32 f;
    s32 i;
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

/* VU0's reciprocal square root: a / sqrt|x|. */
static f32 over_root(f32 a, f32 x) {
    return a / root(x);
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

/* The cross product a x b. */
static Vec vcross(Vec a, Vec b) {
    Vec r;

    r.x = a.y * b.z - b.y * a.z;
    r.y = a.z * b.x - b.z * a.x;
    r.z = a.x * b.y - b.x * a.y;
    r.w = 0.0f;
    return r;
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


#define SPR(off) ((u8 *)(0x70000000 + (off)))
#define VERTS ((Vert *)0x70002000)
#define K(off) (*(u32 *)(D_L01_001EAA00 + (off)))

typedef struct {
    f32 x, y, z;
    u32 w; /* the box sides it lies outside, a byte per axis */
} __attribute__((aligned(16))) Vert;

/* The capsule and the nearest touch so far. */
typedef struct {
    Vec pos;    /* 1/1024 units */
    f32 r, h;
    u32 flags;
    f32 best2;  /* squared distance a touch has to beat */
    Vec hit, n, a, b, c;
    u8 *obj;    /* the grid or moby touched */
    s32 kind;   /* face type + 0x1000, or minus the shape's address; 0: nothing */
    f32 last_w; /* what VU0's vf2 holds in w: it ends in the push position */
    u32 spare;  /* goes into the moby cache's second tag word */
} Capsule;

/* The triangles of one cell or moby. */
typedef struct {
    u32 *face, *end;
    Vec rel;    /* the capsule's foot from the origin of the vertices */
    Vec origin;
} Mesh;

/* sum of the components, x + y first */
static f32 xyz(Vec p) {
    f32 sum = p.x + p.y;

    return sum + 1.0f * p.z;
}

/* sum of the components, y + x first */
static f32 yxz(Vec p) {
    f32 sum = p.y + p.x;

    return sum + 1.0f * p.z;
}

static Vec vzero(void) {
    Vec r = {0.0f, 0.0f, 0.0f, 0.0f};

    return r;
}

static f32 clamp(f32 t, f32 top) {
    return vmin(vmax(t, 0.0f), top);
}

/* The point of the edge of triangle (0, e1, e2) facing the edge function that failed, nearest to p. */
static Vec on_edge(Vec p, Vec e1, Vec e2, f32 s0, f32 s1) {
    Vec start, end, along;
    f32 t;

    if (bits(s0) < 0) {
        start = vzero();
        end = vadd(e1, vzero());
    } else if (bits(s1) < 0) {
        start = vadd(e2, vzero());
        end = vzero();
    } else {
        start = vadd(e1, vzero());
        end = vadd(e2, vzero());
    }
    along = vsub(end, start);
    t = xyz(vmul(vsub(p, start), along)) / xyz(vmul(along, along));
    t = clamp(0.0f + t, 1.0f);
    return vadd(vadd(start, vzero()), vscale(along, t));
}

/* Tests the capsule against a mesh's faces. In the world, a cell's quads keep their fourth corners
 * in bytes after the faces: a second pass rewrites the faces into their other halves. */
static void faces(Capsule *s, Mesh *m, u8 *cell, u8 *obj) {
    u32 *first = m->face, *f = m->face, *end = m->end;
    u32 word = *f;

    for (;;) {
        while (f != end) {
            Vert *va = &VERTS[word & 0xFF], *vb = &VERTS[(word >> 8) & 0xFF];
            Vert *vc = &VERTS[(word >> 16) & 0xFF];
            u32 type = word >> 24;
            Vec v0, e1, e2, low, high, n, a, axis, to_n, foot, gap;
            f32 d_low, d_high, hn, nz, s0, s1, s2, d2, nn, q, t, level;

            f++;
            word = *f;
            s->spare = vb->w;
            if ((s32)(va->w & vb->w & vc->w) > 0) {
                continue;
            }
            v0 = *(Vec *)va;
            e1 = *(Vec *)vb;
            s->last_w = e1.w;
            if ((s32)(s->flags & 0x80 & type) > 0) {
                continue;
            }
            e2 = *(Vec *)vc;
            e1 = vsub(e1, v0);
            e2 = vsub(e2, v0);
            high = vsub(m->rel, v0);
            low = high;
            n = vcross(e2, e1);
            s->spare = ((s->flags >> 8) ^ type) & 0x1F;
            if ((s->flags & 0x20) && s->spare == 0) {
                continue;
            }
            high.z = high.z + s->h;
            d_low = xyz(vmul(low, n));
            d_high = xyz(vmul(high, n));
            hn = s->h * n.z;
            nz = __builtin_fabsf(n.z);
            if (!(s->flags & 0x10)) {
                s->spare = bits(d_high);
                if (bits(d_low) < 0 && bits(d_high) < 0) {
                    continue;
                }
            }
            if (bits(nz) - 0x3F800000 >= 0) {
                /* the face is not upright: where the capsule's axis crosses its plane */
                f32 z1 = low.z - e1.z, z2 = low.z - e2.z;
                f32 y1 = high.z - e1.z, y2 = high.z - e2.z;
                Vec p, b, c;

                q = d_low / hn;
                if ((bits(low.z) | bits(z1) | bits(z2)) >= 0) {
                    /* wholly above */
                    nn = xyz(vmul(n, n));
                    q = d_low / nn;
                    axis = low;
                } else if ((bits(high.z) & bits(y1) & bits(y2)) < 0) {
                    /* wholly below */
                    nn = xyz(vmul(n, n));
                    q = d_high / nn;
                    axis = high;
                } else {
                    p.x = low.x;
                    p.y = low.y;
                    p.z = low.z - s->h * q;
                    p.w = 0.0f;
                    a = vmul(vcross(p, e1), n);
                    b = vmul(vcross(e2, p), n);
                    c = vmul(vcross(vsub(p, e1), vsub(e2, e1)), n);
                    s0 = yxz(a);
                    s1 = yxz(b);
                    s2 = yxz(c);
                    if (bits(s0) < 0 || bits(s1) < 0 || bits(s2) < 0) {
                        p = on_edge(p, e1, e2, s0, s1);
                    }
                    level = p.z;
                    goto nearest_on_axis;
                }
            } else {
                /* an upright face: the point of the axis nearest to the height of its first corner
                 * (a crossed face comes here too, with the height of the crossing) */
                level = 0.0f;
            nearest_on_axis:
                axis.x = low.x;
                axis.y = low.y;
                t = level - low.z;
                t = vmax(vmin(t, s->h), 0.0f);
                axis.z = t + low.z;
                nn = xyz(vmul(n, n));
                q = xyz(vmul(axis, n)) / nn;
            }
            to_n = vscale(n, q);
            foot = vsub(axis, to_n);
            d2 = xyz(vmul(to_n, to_n));
            s->spare = 0;
            if (bits(s->best2 - d2) < 0) {
                continue;
            }
            a = vmul(vcross(foot, e1), n);
            s->spare = bits(a.x);
            s0 = yxz(a);
            s1 = yxz(vmul(vcross(e2, foot), n));
            s2 = yxz(vmul(vcross(vsub(foot, e1), vsub(e2, e1)), n));
            if (bits(s0) < 0 || bits(s1) < 0 || bits(s2) < 0) {
                foot = on_edge(foot, e1, e2, s0, s1);
                gap = vsub(foot, axis);
                d2 = xyz(vmul(gap, gap));
                if (bits(s->best2 - d2) < 0) {
                    continue;
                }
            }
            v0 = vadd(v0, m->origin);
            s->obj = obj;
            s->kind = type + 0x1000;
            s->best2 = d2 * float_of(0x3F7FDF3Bu);
            s->n = vadd(n, vzero());
            s->hit = vadd(foot, v0);
            s->a = vadd(vzero(), v0);
            s->b = vadd(e1, v0);
            s->c = vadd(e2, v0);
        }
        if (cell == 0 || first == 0) {
            return;
        }
        {
            u8 *tri = (u8 *)first, *extra = (u8 *)end;
            s32 quads = cell[3], i;

            if (quads == 0) {
                return;
            }
            for (i = 0; i < quads; i++) {
                tri[4 * i + 1] = tri[4 * i + 2];
                tri[4 * i + 2] = extra[i];
            }
            f = first;
            end = first + quads;
            word = *f;
            first = 0;
        }
    }
}

/* The scratchpad's DMA from main memory: word holds the quadwords and the offset in the grid. */
static void fetch(u8 *dst, u8 *grid, u32 word) {
    u64 *to = (u64 *)dst;
    u64 *from = (u64 *)(grid + (word >> 8));
    s32 n = (word & 0xFF) * 2;

    while (n-- > 0) {
        *to++ = *from++;
    }
}

/* The octree-like lookup of the world cell (x, y, z): its packed data word, or 0. */
static u32 cell_word(const u8 *grid, s32 x, s32 y, s32 z) {
    const u16 *h = (const u16 *)grid;
    const u8 *node;
    u32 off;

    z -= h[0];
    if (z < 0 || h[1] - z <= 0) {
        return 0;
    }
    off = h[2 + z] * 4;
    if (off == 0) {
        return 0;
    }
    node = grid + off;
    y -= ((const u16 *)node)[0];
    if (y < 0 || ((const u16 *)node)[1] - y <= 0) {
        return 0;
    }
    off = *(const u32 *)(node + 4 + 4 * y);
    if (off == 0) {
        return 0;
    }
    node = grid + off;
    x -= ((const u16 *)node)[0];
    if (x < 0 || ((const u16 *)node)[1] - x <= 0) {
        return 0;
    }
    return *(const u32 *)(node + 4 + 4 * x);
}

/* A world vertex, packed 10:10:12, as the cell's signed halfwords. */
static void unpack(u32 v, s16 *h) {
    h[0] = (s16)((v & 0x3FF) << 6);
    h[1] = (s16)(((v >> 10) & 0x3FF) << 6);
    h[2] = (s16)((v >> 20) << 4);
}

/* The box sides a vertex lies outside (16-bit differences). */
static u32 sides(const s16 *v, const s16 *lo, const s16 *hi) {
    u32 out = 0;
    s32 i;

    for (i = 0; i < 3; i++) {
        if ((s16)(v[i] - lo[i]) < 0) {
            out |= 1 << (8 * i);
        }
        if ((s16)(hi[i] - v[i]) < 0) {
            out |= 2 << (8 * i);
        }
    }
    return out;
}

/* Gathers the world cells the capsule's box reaches and tests their triangles. */
static void world(Capsule *s, Vec lo, Vec hi, const s32 *ilo, const s32 *ihi) {
    u8 *grid = *(u8 **)D_L01_001EAA00;
    Vec *list = (Vec *)SPR(0x3800);
    s32 cmin[3], cmax[3], x, y, z, i, first = 0;
    Vec *e;
    u8 *buf = SPR(0x1000);

    *(u64 *)SPR(0) = 0;
    for (i = 0; i < 3; i++) {
        cmin[i] = (u32)ilo[i] >> 2;
        cmax[i] = (u32)ihi[i] >> 2;
    }
    for (z = cmin[2]; z != cmax[2] + 1; z++) {
        for (y = cmin[1]; y != cmax[1] + 1; y++) {
            for (x = cmin[0]; x != cmax[0] + 1; x++) {
                Vec origin, center, near, d;
                f32 d2;
                u32 word;

                origin.x = (f32)(x << 12);
                origin.y = (f32)(y << 12);
                origin.z = (f32)(z << 12);
                near.x = vmin(vmax(origin.x, s->pos.x), origin.x + 4096.0f);
                near.y = vmin(vmax(origin.y, s->pos.y), origin.y + 4096.0f);
                near.z = vmin(vmax(origin.z, s->pos.z), origin.z + 4096.0f);
                center.x = origin.x + 2048.0f;
                center.y = origin.y + 2048.0f;
                center.z = origin.z + 2048.0f;
                center.w = 0.0f;
                d.x = near.x - s->pos.x;
                d.y = near.y - s->pos.y;
                d.z = near.z - vmax(s->pos.z, near.z);
                d2 = (0.0f - s->r * s->r) + d.x * d.x;
                d2 = d2 + 1.0f * (d.y * d.y);
                d2 = d2 + 1.0f * (d.z * d.z);
                if (bits(d2) >= 0) {
                    continue;
                }
                word = cell_word(grid, x, y, z);
                *list = center;
                *(u32 *)&list->w = word;
                if (word != 0) {
                    if (!first) {
                        fetch(SPR(0), grid, word);
                        first = 1;
                    }
                    list++;
                }
            }
        }
    }
    *(u32 *)&list->w = 0;

    for (e = (Vec *)SPR(0x3800); *(u32 *)&e->w != 0;) {
        u32 next = *(u32 *)&e[1].w;
        Vec center = *e;
        s16 tlo[3], thi[3];
        u8 *data;
        Mesh m;
        s32 left;

        buf = (u8 *)((u32)buf ^ 0x1000);
        e++;
        if (next != 0) {
            u8 *other = (u8 *)((u32)buf ^ 0x1000);

            *(u64 *)other = 0;
            fetch(other, grid, next);
        }
        left = buf[2];
        tlo[0] = (s16)(s32)(lo.x - center.x);
        tlo[1] = (s16)(s32)(lo.y - center.y);
        tlo[2] = (s16)(s32)(lo.z - center.z);
        thi[0] = (s16)(s32)(hi.x - center.x);
        thi[1] = (s16)(s32)(hi.y - center.y);
        thi[2] = (s16)(s32)(hi.z - center.z);
        if (left == 0) {
            continue;
        }
        m.rel = vsub(s->pos, center);
        m.origin = center;
        data = buf + 4;
        {
            Vert *out = VERTS;

            do {
                u32 packed[2];
                s32 k;

                packed[0] = *(u32 *)data;
                packed[1] = *(u32 *)(data + 4);
                data += 8;
                for (k = 0; k < 2; k++) {
                    s16 h[3];

                    unpack(packed[k], h);
                    out[k].x = (f32)h[0];
                    out[k].y = (f32)h[1];
                    out[k].z = (f32)h[2];
                    out[k].w = sides(h, tlo, thi);
                }
                s->last_w = 0.0f;
                out += 2;
                left -= 2;
            } while (left > 0);
        }
        m.face = (u32 *)(buf + 4 + buf[2] * 4);
        m.end = m.face + buf[0];
        faces(s, &m, buf, grid);
    }
}

/* Poses the moby's vertices if needed and returns where they are; the cache holds eight mobys. */
static u8 *posed(u8 *moby, s32 verts, u32 spare) {
    u32 key = *(u32 *)(moby + 0xAC);
    u8 *buf = *(u8 **)(D_L01_001EAA00 + 4);
    u32 *table = *(u32 **)(D_L01_001EAA00 + 8);
    s32 i;
    u32 slot;

    for (i = 0; i < 8; i++) {
        if (table[2 * i] == key) {
            return buf;
        }
        buf += 0x800;
    }
    slot = K(0xC);
    K(0xC) = (slot + 1) & 7;
    table[2 * slot] = key;
    table[2 * slot + 1] = spare;
    func_L01_0043F128(moby, verts, *(u8 **)(D_L01_001EAA00 + 4) + (slot << 11));
    return SPR(0);
}

/* A model vertex through the moby's rows. */
static Vec place(const Vec *row, f32 x, f32 y, f32 z) {
    Vec r;

    r.x = row[0].x * x + row[1].x * y + row[2].x * z;
    r.y = row[0].y * x + row[1].y * y + row[2].y * z;
    r.z = row[0].z * x + row[1].z * y + row[2].z * z;
    r.w = 0.0f;
    return r;
}

/* A moby's collision mesh. */
static void moby_mesh(Capsule *s, u8 *moby, u8 *coll, Vec mpos, f32 scale) {
    const Vec *m = (const Vec *)(moby + 0xC0);
    Vec row[3], lo, hi;
    s32 left = *(s32 *)(coll + 0xC);
    u32 off = *(u32 *)(coll + 4) + 0x10;
    s16 *src = (s16 *)(coll + off);
    Vert *out = VERTS;
    Mesh mesh;
    s32 i;

    for (i = 0; i < 3; i++) {
        row[i] = vscale(m[i], scale);
    }
    mesh.rel = vsub(s->pos, mpos);
    mesh.origin = mpos;
    lo.x = mesh.rel.x - s->r;
    lo.y = mesh.rel.y - s->r;
    lo.z = mesh.rel.z - s->r;
    hi.x = mesh.rel.x + s->r;
    hi.y = mesh.rel.y + s->r;
    hi.z = mesh.rel.z + s->r;
    hi.z = hi.z + s->h;

    do {
        s16 v[8];
        s32 k;

        for (i = 0; i < 8; i++) {
            v[i] = src[i];
        }
        for (k = 0; k < 2; k++) {
            s16 *q = v + 4 * k;
            Vec p = place(row, (f32)q[0], (f32)q[1], (f32)q[2]);
            Vec below = vsub(p, lo), above = vsub(hi, p);
            u32 flags = 0;

            flags |= bits(below.x) < 0 ? 1 : 0;
            flags |= bits(below.y) < 0 ? 0x100 : 0;
            flags |= bits(below.z) < 0 ? 0x10000 : 0;
            flags |= bits(above.x) < 0 ? 2 : 0;
            flags |= bits(above.y) < 0 ? 0x200 : 0;
            flags |= bits(above.z) < 0 ? 0x20000 : 0;
            out[k].x = p.x;
            out[k].y = p.y;
            out[k].z = p.z;
            out[k].w = flags;
        }
        s->spare = bits(hi.x - out[0].x) < 0 ? 2 : 0;
        src += 8;
        /* the loop has loaded the next pair already: vf2 keeps its second vertex's fourth halfword */
        s->last_w = float_of((u32)(s32)src[7]);
        out += 2;
        left -= 0x10;
    } while (left > 0);

    mesh.face = (u32 *)(coll + off + *(u32 *)(coll + 0xC));
    mesh.end = (u32 *)((u8 *)mesh.face + *(u32 *)(coll + 8));
    faces(s, &mesh, 0, moby);
}

/* The capsule against one sphere (w: radius), pushing the touch point out of it. */
static void sphere(Capsule *s, Vec c, u8 *moby, u8 *shape) {
    Vec axis, d, push;
    f32 dz, reach, d2, dist, depth;

    dz = vmax(vmin(c.z - s->pos.z, s->h), 0.0f);
    axis.x = s->pos.x;
    axis.y = s->pos.y;
    axis.z = s->pos.z + dz;
    reach = s->r + c.w;
    d = vsub(c, axis);
    d2 = xyz(vmul(d, d));
    if (bits(reach * reach - d2) < 0) {
        return;
    }
    dist = root(d2);
    dist = 0.0f + dist;
    depth = vmin(dist * 1.0f, c.w);
    push = vsub(axis, c);
    push = vscale(push, 1.0f / dist);
    push = vscale(push, depth);
    c.x = c.x + push.x;
    c.y = c.y + push.y;
    c.z = c.z + push.z;
    d = vsub(c, axis);
    d2 = xyz(vmul(d, d));
    if (bits(s->best2 - d2) < 0) {
        return;
    }
    s->obj = moby;
    s->kind = -(s32)shape;
    s->best2 = d2 * 1.0f;
    s->hit = vadd(vzero(), c);
    s->n = vadd(vzero(), push);
}

/* The sphere nearest the capsule on the segment from a along e. */
static void segment(Capsule *s, Vec a, Vec e, f32 radius, u8 *moby, u8 *shape) {
    Vec d = vsub(s->pos, a);
    f32 len2 = e.x * e.x + e.y * e.y;
    f32 q = (d.x * e.x + d.y * e.y) / len2;

    s->spare = 0;
    if (bits(1.0f - __builtin_fabsf(len2)) < 0) {
        f32 t = clamp(0.0f + q, 1.0f);

        a = vadd(vadd(a, vzero()), vscale(e, t));
    } else {
        /* an upright segment: its point at the capsule's foot */
        e = vadd(e, a);
        a.z = vmin(e.z, vmax(a.z, s->pos.z));
    }
    a.w = radius;
    sphere(s, a, moby, shape);
}

/* A moby's list of spheres and capsules. */
static void moby_shapes(Capsule *s, u8 *moby, u8 *coll, u8 *verts, Vec mpos, f32 scale) {
    const Vec *m = (const Vec *)(moby + 0xC0);
    u8 *shape = coll + 0x10;
    u32 mask = *(u32 *)(moby + 0x9C);
    s32 want = (s->flags & 4) ? 1 : 2;
    s32 flags = 0;

    if ((s->flags & 2) || *(s32 *)(coll + 4) == 0) {
        return;
    }
    while (flags >= 0) {
        s32 skip = mask & 1;
        s32 type;
        u8 *rec;
        Vec p, e, v;
        f32 radius;

        mask >>= 1;
        flags = *(s16 *)(shape + 2);
        type = *(s8 *)shape;
        rec = shape;
        shape += 0x20;
        if (skip || !(want & flags)) {
            continue;
        }
        if (type == 1) {
            v = *(Vec *)(rec + 0x10);
            v.x = v.x * scale;
            v.y = v.y * scale;
            v.z = v.z * scale;
            v.w = v.w * scale;
            p = vadd(place(m, v.x, v.y, v.z), vscale(mpos, 1.0f));
            p.w = v.w;
            sphere(s, p, moby, rec);
        } else if (type == 2) {
            Vec ofs = *(Vec *)(rec + 0x10), own = *(Vec *)rec;

            v = *(Vec *)(verts + (*(s32 *)(rec + 4) << 4));
            s->last_w = own.w;
            v.w = own.w;
            v.x = v.x + ofs.x;
            v.y = v.y + ofs.y;
            v.z = v.z + ofs.z;
            v.x = v.x * scale;
            v.y = v.y * scale;
            v.z = v.z * scale;
            v.w = v.w * scale;
            p = vadd(place(m, v.x, v.y, v.z), vscale(mpos, 1.0f));
            p.w = v.w;
            sphere(s, p, moby, rec);
        } else if (type == 3) {
            Vec own = *(Vec *)rec;

            v = *(Vec *)(rec + 0x10);
            v.x = v.x * scale;
            v.y = v.y * scale;
            v.z = v.z * scale;
            v.w = v.w * scale;
            s->last_w = own.w;
            own.y = own.y * scale;
            p = vadd(place(m, v.x, v.y, v.z), mpos);
            e = vscale(m[2], own.y);
            segment(s, p, e, v.w, moby, rec);
        } else {
            Vec b;

            p = *(Vec *)(verts + (*(s16 *)(rec + 4) << 4));
            b = *(Vec *)(verts + (*(s16 *)(rec + 6) << 4));
            s->last_w = b.w;
            radius = (*(Vec *)rec).w * scale;
            p = vscale(p, scale);
            b = vscale(b, scale);
            p = vadd(place(m, p.x, p.y, p.z), vscale(mpos, 1.0f));
            b = vadd(place(m, b.x, b.y, b.z), vscale(mpos, 1.0f));
            segment(s, p, vsub(b, p), radius, moby, rec);
        }
    }
}

/* One moby of a grid cell's list. */
static void one_moby(Capsule *s, u8 *moby, const s32 *stamp, u8 **verts) {
    Vec sphere_ = *(Vec *)moby, mpos;
    f32 reach = s->r + sphere_.w, dx, dy, d2, below, above, scale;
    u8 *coll = *(u8 **)(moby + 0x98);
    s32 meshed, count;

    dx = sphere_.x - s->pos.x;
    dy = sphere_.y - s->pos.y;
    below = (sphere_.z - reach) - s->pos.z;
    above = (sphere_.z + reach) - s->pos.z;
    d2 = dx * dx - reach * reach;
    d2 = d2 + 1.0f * (dy * dy);
    below = below - s->h;
    if (*(s32 *)(moby + 0xA0) == *stamp || coll == 0 || bits(d2) > 0 || bits(above) <= 0 ||
        bits(below) >= 0) {
        return;
    }
    count = *(u16 *)(coll + ((s->flags & 4) ? 0 : 2));
    meshed = *(s32 *)(coll + 0xC);
    *(s32 *)(moby + 0xA0) = *stamp;
    if (count != 0) {
        if (((s->flags & 2) == 0) == meshed) {
            return;
        }
        *verts = posed(moby, count, s->spare);
    }
    mpos = vscale(*(Vec *)(moby + 0x10), 1024.0f);
    scale = *(f32 *)(moby + 0x2C);
    if (*(s32 *)(coll + 0xC) != 0 && *(s32 *)(moby + 0x9C) >= 0) {
        moby_mesh(s, moby, coll, mpos, scale);
    }
    moby_shapes(s, moby, coll, *verts, mpos, scale);
}

/* Lists the mobys of the grid cells under the box and tests each once. */
static void mobys(Capsule *s, Vec lo, Vec hi, u8 *ignore, const s32 *stamp) {
    s32 x0 = (u32)(s32)lo.x >> 14, y0 = (u32)(s32)lo.y >> 14;
    s32 x1 = (u32)(s32)hi.x >> 14, y1 = (u32)(s32)hi.y >> 14;
    u8 *base = D_L01_001E001C, *verts = SPR(0);
    u32 *out = (u32 *)SPR(0x3800);
    s32 x, y;

    for (y = y0; y != y1 + 1; y++) {
        for (x = x0; x != x1 + 1; x++) {
            u8 *cell = D_L01_00201D60 + 4 * x + (y << 8);
            u32 start = (u32)D_L01_00201D60 + 0x4000 + (*(u16 *)cell << 5);

            out[0] = start;
            out[1] = start + (cell[2] << 1);
            out += 2;
        }
    }
    *(u64 *)out = 0;

    s->obj = 0; /* a touch in the world reports no object */
    s->spare = (u32)D_L01_00201D60;
    for (out = (u32 *)SPR(0x3800); out[0] != 0; out += 2) {
        u16 *p = (u16 *)out[0];

        for (;;) {
            u32 index = *p;
            u8 *moby;

            if ((u32)p == out[1]) {
                break;
            }
            p++;
            moby = base + (index << 8);
            if (moby != ignore) {
                one_moby(s, moby, stamp, &verts);
            }
        }
    }
}

/* Keeps the nearest touch in the collision globals; returns 0 when there is none. */
static s32 keep(Capsule *s) {
    Vec *g = (Vec *)D_L01_001EAA00;
    Vec push;
    f32 q, down, k = 1.0f / 1024.0f;

    if (s->kind == 0) {
        return 0;
    }
    q = over_root(s->r, s->best2);
    push = vsub(s->pos, s->hit);
    down = vmax(vmin(s->hit.z - s->pos.z, s->h), 0.0f);
    s->hit = vscale(s->hit, k);
    s->a = vscale(s->a, k);
    s->b = vscale(s->b, k);
    s->c = vscale(s->c, k);
    g[2] = s->hit;
    g[4] = s->n;
    g[5] = s->a;
    g[6] = s->b;
    g[7] = s->c;
    K(0x18) = (u32)s->obj;
    K(0x1C) = s->kind;
    push.z = push.z + down;
    push = vscale(push, q);
    push.z = push.z - down;
    push = vscale(push, k);
    push = vadd(push, s->hit);
    push.w = s->last_w;
    g[3] = push;
    return 1;
}

/* The capsule at pos against the world (unless flags & 1) and the mobys, ignoring one of them. */
s32 func_L01_003FC480(f32 *pos, u32 flags, u8 *ignore, f32 radius, f32 height) {
    Capsule s;
    Vec lo, hi;
    s32 ilo[3], ihi[3], stamp, i;

    lo.x = pos[0] - radius;
    lo.y = pos[1] - radius;
    lo.z = pos[2] - radius;
    lo.w = 0.0f;
    hi.x = pos[0] + radius;
    hi.y = pos[1] + radius;
    hi.z = pos[2] + radius;
    hi.z = hi.z + height;
    hi.w = 0.0f;
    s.pos.x = pos[0] * 1024.0f;
    s.pos.y = pos[1] * 1024.0f;
    s.pos.z = pos[2] * 1024.0f;
    s.pos.w = pos[3];
    s.r = radius * 1024.0f;
    s.h = height * 1024.0f;
    s.flags = flags;
    s.kind = 0;
    s.obj = 0;
    s.last_w = 0.0f;
    s.spare = 0;
    s.hit = s.n = s.a = s.b = s.c = vzero();

    stamp = K(0x10);
    if (stamp < 0) {
        return 0;
    }
    stamp++;
    K(0x10) = stamp;
    if (bits(lo.x) < 0 || bits(lo.y) < 0 || bits(lo.z) < 0) {
        return 0;
    }
    for (i = 0; i < 3; i++) {
        ilo[i] = (s32)((f32 *)&lo)[i];
        ihi[i] = (s32)((f32 *)&hi)[i];
    }
    if (bits(radius) <= 0 || !(bits(hi.x - 1024.0f) < 0 && bits(hi.y - 1024.0f) < 0 &&
                               bits(hi.z - 1024.0f) < 0) ||
        bits(height) <= 0) {
        return 0;
    }
    lo = vscale(lo, 1024.0f);
    hi = vscale(hi, 1024.0f);
    s.best2 = s.r * s.r * float_of(0x3F7FDF3Bu);
    if (!(flags & 1)) {
        world(&s, lo, hi, ilo, ihi);
    }
    mobys(&s, lo, hi, ignore, &stamp);
    return keep(&s);
}
