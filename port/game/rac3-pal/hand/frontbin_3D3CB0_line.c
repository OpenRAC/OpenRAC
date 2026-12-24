/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The hand-written VU0 routine coll_line in C: the first touch of the line from `from` to `to` with
 * the level's collision grid (unless flags & 1) and with the mobys' collision shapes (triangle
 * meshes, spheres, capsules). The grid's cells are walked along the line. A touch is left in the
 * collision globals (point, normal, corners, moby, face kind), and a moby that takes damage gets
 * the caller's damage record. Lengths inside are in 1024ths of a unit.
 * Flags: 1 no grid, 2 no moby shapes, 4 the smaller joint set and the other parts, 1 or 8 only the
 * mobys that take damage, 0x10 both sides of a face, 0x20 leave out the faces of kind flags >> 8,
 * 0x80 leave out faces so marked.
 * The w lanes (and, for a touch of a moby's shape alone, the first corner) the disc takes from the
 * caller's VU0 registers are zero here. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} Vec;

typedef struct {
    u64 lo, hi;
} Quad;

#define VEC(at) (*(Vec *)((u32)(at) & ~15u))
#define QUAD(at) (*(Quad *)((u32)(at) & ~15u))
#define D(at) (*(u64 *)((u32)(at) & ~7u))
#define W(at) (*(u32 *)((u32)(at) & ~3u))
#define H(at) (*(u16 *)((u32)(at) & ~1u))
#define B(at) (*(u8 *)(u32)(at))

#define QUERY 0x00227640       /* the query's shared state */
#define GRID_DATA W(QUERY)     /* the level's collision cells */
#define KEY_TABLE W(QUERY + 4) /* the eight joint buffers */
#define KEYS W(QUERY + 8)      /* their keys, 8 bytes each */
#define NEXT_SLOT W(QUERY + 0xC)
#define STAMP W(QUERY + 0x10)  /* this query's number; negative stops queries */
#define NEXT_RECORD W(QUERY + 0x14)
#define HIT_MOBY W(QUERY + 0x18)
#define HIT_KIND W(QUERY + 0x1C) /* face kind + 0x1000, or minus the shape's address */
#define HIT_POINT (QUERY + 0x20)
#define HIT_NORMAL (QUERY + 0x40)
#define HIT_CORNERS (QUERY + 0x50)
#define OBJECTS W(0x001DC8B0 - 0x2414) /* the mobys, 0x100 bytes each */
#define RECORDS 0x0022B8C0             /* 64 damage records of 0x40 bytes */
#define GRID 0x002DF320                /* the moby grid: u16 list's place / 32, u8 length */
#define GRID_LISTS (GRID + 0x4000)
#define JOINTS 0x70000000
#define CORNERS 0x70002000
#define CROSSINGS 0x70003000 /* one list for each axis, 0x200 bytes apart */
#define CELLS 0x70003800     /* {t, cell} entries; later the 16-unit cells of the mobys */
#define STEPS 0x70003FFC

extern void func_003C97F0(u32 object, s32 joints, u32 buffer);

/* What the line has and the nearest touch so far. */
typedef struct {
    Vec from, to, dir; /* 1024ths of a unit */
    f32 best;          /* how far along the line the touch is, 0 to 1 */
    Vec hit, n, a, b, c;
    u32 flags;
    u32 moby;
    s32 kind; /* 0: nothing */
} Line;

static u32 float_bits(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value;
    return bits.u;
}

static f32 float_of(u32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.u = value;
    return bits.f;
}

static s32 negative(f32 value) {
    return (float_bits(value) >> 31) != 0;
}

/* VU0's max and min: compare the words as sign and magnitude. */
static s32 order(f32 value) {
    s32 x = (s32)float_bits(value);

    return x < 0 ? x ^ 0x7FFFFFFF : x;
}

static f32 vmax(f32 a, f32 b) {
    return order(a) > order(b) ? a : b;
}

static f32 vmin(f32 a, f32 b) {
    return order(a) < order(b) ? a : b;
}

static f32 clamp01(f32 t) {
    return vmin(vmax(t, 0.0f), 1.0f);
}

static Vec vec(f32 x, f32 y, f32 z) {
    Vec r;

    r.x = x;
    r.y = y;
    r.z = z;
    r.w = 0.0f;
    return r;
}

static Vec vadd(Vec a, Vec b) {
    return vec(a.x + b.x, a.y + b.y, a.z + b.z);
}

static Vec vsub(Vec a, Vec b) {
    return vec(a.x - b.x, a.y - b.y, a.z - b.z);
}

static Vec vmul(Vec a, Vec b) {
    return vec(a.x * b.x, a.y * b.y, a.z * b.z);
}

static Vec vscale(Vec a, f32 s) {
    return vec(a.x * s, a.y * s, a.z * s);
}

/* a + b * s */
static Vec along(Vec a, Vec b, f32 s) {
    return vec(a.x + b.x * s, a.y + b.y * s, a.z + b.z * s);
}

static Vec vcross(Vec a, Vec b) {
    return vec(a.y * b.z - b.y * a.z, a.z * b.x - b.z * a.x, a.x * b.y - b.x * a.y);
}

static f32 sum(Vec p) {
    f32 xy = p.x + p.y;

    return xy + 1.0f * p.z;
}

static f32 dot(Vec a, Vec b) {
    return sum(vmul(a, b));
}

/* rows * v, without a translation */
static Vec turned(const Vec *row, Vec v) {
    return vec(row[0].x * v.x + row[1].x * v.y + row[2].x * v.z,
               row[0].y * v.x + row[1].y * v.y + row[2].y * v.z,
               row[0].z * v.x + row[1].z * v.y + row[2].z * v.z);
}

/* The word of the grid's cell (x, y, z): its triangles' place and size, or 0. */
static u32 cell_word(u32 grid, u32 x, u32 y, u32 z) {
    s32 i = (s32)(z - H(grid));
    u32 node, off;

    if (i < 0 || (s32)(H(grid + 2) - (u32)i) <= 0) {
        return 0;
    }
    off = H(grid + 4 + i * 2) * 4;
    if (off == 0) {
        return 0;
    }
    node = grid + off;
    i = (s32)(y - H(node));
    if (i < 0 || (s32)(H(node + 2) - (u32)i) <= 0) {
        return 0;
    }
    off = W(node + 4 + i * 4);
    if (off == 0) {
        return 0;
    }
    node = grid + off;
    i = (s32)(x - H(node));
    if (i < 0 || (s32)(H(node + 2) - (u32)i) <= 0) {
        return 0;
    }
    return W(node + 4 + i * 4);
}

/* The scratchpad's DMA from main memory: word holds the quadwords and the place in the grid. */
static void fetch(u32 to, u32 grid, u32 word) {
    u32 from = grid + (word >> 8);
    s32 n = (word & 0xFF) * 2;

    while (n-- > 0) {
        D(to) = D(from);
        to += 8;
        from += 8;
    }
}

/* One crossing for every boundary between two cells on an axis: how far along the line it is.
 * Returns the step (1 or -1) and counts the crossings. */
static s32 crossings(u32 list, s32 cell, s32 last, f32 from, f32 length, s32 *count) {
    f32 inverse = 1.0f / length;
    s32 step = 1;
    s32 done;

    if (last - cell < 0) {
        cell++;
        last++;
        step = -1;
    }
    done = cell == last;
    cell += step;
    while (!done) {
        f32 t = (f32)(cell << 12);
        s32 bits;

        t = (t - from) * inverse;
        bits = (s32)float_bits(t);
        bits = bits < 0x3F800000 ? bits : 0x3F800000;
        W(list) = bits > 0 ? bits : 0;
        list += 4;
        (*count)++;
        done = cell == last;
        cell += step;
    }
    W(list) = 0x50000000;
    return step;
}

/* Lists the cells the line goes through, in order, and where along it each begins. */
static void walk(const Line *l, const s32 *cell, const s32 *last) {
    u32 start = (cell[0] & 0xFF) | (cell[1] & 0xFF) << 8 | (cell[2] & 0xFF) << 16;
    u32 to = CELLS;
    s32 count = 0;
    u32 lx = CROSSINGS, ly = CROSSINGS + 0x200, lz = CROSSINGS + 0x400;
    s32 sx, sy, sz;

    B(STEPS) = crossings(lx, cell[0], last[0], l->from.x, l->dir.x, &count);
    B(STEPS + 1) = crossings(ly, cell[1], last[1], l->from.y, l->dir.y, &count);
    B(STEPS + 2) = crossings(lz, cell[2], last[2], l->from.z, l->dir.z, &count);
    sx = (s8)B(STEPS);
    sy = (s32)((u32)(s32)(s8)B(STEPS + 1) << 8);
    sz = (s32)((u32)(s32)(s8)B(STEPS + 2) << 16);
    while (count > 0) {
        s32 x = (s32)W(lx), y = (s32)W(ly), z = (s32)W(lz);

        to += 8;
        count--;
        if (y - x >= 0 && z - x >= 0) {
            W(to) = x;
            start += sx;
            lx += 4;
        } else if (y - x < 0 && z - y >= 0) {
            W(to) = y;
            start += sy;
            ly += 4;
        } else {
            W(to) = z;
            start += sz;
            lz += 4;
        }
        W(to + 4) = start;
    }
    D(to + 8) = 0x3F800000;
}

/* The line against the triangles of the face words from `face` to `end`, whose corners are at
 * CORNERS relative to `origin`; from and to are the line's ends relative to it. */
static void faces(Line *l, u32 face, u32 end, Vec from, Vec to, Vec origin, u32 moby) {
    for (; face != end; face += 4) {
        u32 word = W(face);
        u32 pa = CORNERS + (word & 0xFF) * 16;
        u32 pb = CORNERS + (word >> 8 & 0xFF) * 16;
        u32 pc = CORNERS + (word >> 16 & 0xFF) * 16;
        u32 kind = word >> 24;
        Vec a, e1, e2, n, p, third;
        f32 above, below, t, spare;

        if ((s32)(W(pa + 0xC) & W(pb + 0xC) & W(pc + 0xC)) > 0) {
            continue;
        }
        if ((l->flags & 0x80 & kind) != 0) {
            continue;
        }
        a = VEC(pa);
        e1 = vsub(VEC(pb), a);
        e2 = vsub(VEC(pc), a);
        n = vcross(e2, e1);
        if ((l->flags & 0x20) != 0 && (((l->flags >> 8) ^ kind) & 0x1F) == 0) {
            continue;
        }
        above = dot(vsub(a, from), n);
        below = dot(vsub(a, to), n);
        t = above / dot(l->dir, n);
        if ((l->flags & 0x10) == 0 && (!negative(above) || (s32)float_bits(below) <= 0)) {
            continue;
        }
        if ((s32)(float_bits(above) ^ float_bits(below)) >= 0) {
            continue;
        }
        p.x = (from.x - a.x) * 1.0f + l->dir.x * t;
        p.y = (from.y - a.y) * 1.0f + l->dir.y * t;
        p.z = (from.z - a.z) * 1.0f + l->dir.z * t;
        a = vadd(a, origin);
        third = vcross(vsub(p, e1), vsub(e2, e1));
        spare = l->best - t;
        if (negative(sum(vmul(vcross(p, e1), n))) || negative(sum(vmul(vcross(e2, p), n))) ||
            negative(sum(vmul(third, n))) || (s32)float_bits(spare) <= 0) {
            continue;
        }
        l->kind = kind + 0x1000;
        l->moby = moby;
        l->best = 0.0f + t;
        l->hit = vadd(p, a);
        l->n = vadd(n, vec(0.0f, 0.0f, 0.0f));
        l->a = vadd(vec(0.0f, 0.0f, 0.0f), a);
        l->b = vadd(e1, a);
        l->c = vadd(e2, a);
    }
}

/* The sides of the line's box a packed vertex is beyond, a byte for each axis: 1 below, 2 above
 * (16-bit differences). */
static u32 sides(const s16 *v, const s16 *low, const s16 *high) {
    u32 code = 0;
    s32 k;

    for (k = 0; k < 3; k++) {
        u32 below = (u16)(v[k] - low[k]) >> 15;
        u32 over = (u16)(high[k] - v[k]) >> 15;

        code |= (below | over << 1) << (k * 8);
    }
    return code;
}

/* One cell's triangles in the scratchpad at buf: u8 faces, pad, u8 vertices, u8 quads; the packed
 * vertices, the faces, the quads' fourth corners. */
static void cell(Line *l, u32 buf, u32 at, f32 in, f32 out) {
    u32 grid = GRID_DATA;
    s32 left = B(buf + 2);
    s32 p0[3], p1[3], mid[3], k;
    s16 low[3], high[3];
    Vec enter, leave, centre, from, to;
    u32 data = buf + 4;
    u32 corner = CORNERS;
    u32 face, end;
    s32 quads, i;

    enter.x = l->dir.x * in + l->from.x * 1.0f;
    enter.y = l->dir.y * in + l->from.y * 1.0f;
    enter.z = l->dir.z * in + l->from.z * 1.0f;
    leave.x = l->dir.x * out + l->from.x * 1.0f;
    leave.y = l->dir.y * out + l->from.y * 1.0f;
    leave.z = l->dir.z * out + l->from.z * 1.0f;
    if (left == 0) {
        return;
    }
    p0[0] = (s32)enter.x;
    p0[1] = (s32)enter.y;
    p0[2] = (s32)enter.z;
    p1[0] = (s32)leave.x;
    p1[1] = (s32)leave.y;
    p1[2] = (s32)leave.z;
    for (k = 0; k < 3; k++) {
        s32 a, b;

        mid[k] = ((at >> (8 * k) & 0xFF) << 12) + 0x800;
        a = p0[k] - mid[k];
        b = p1[k] - mid[k];
        low[k] = (s16)((a < b ? a : b) - 1);
        high[k] = (s16)((a > b ? a : b) + 1);
    }
    centre = vec((f32)mid[0], (f32)mid[1], (f32)mid[2]);
    from = vsub(l->from, centre);
    to = vsub(l->to, centre);

    do {
        u32 packed[2];

        packed[0] = W(data);
        packed[1] = W(data + 4);
        data += 8;
        for (i = 0; i < 2; i++) {
            u32 v = packed[i];
            s16 h[3];
            Vec p;

            h[0] = (s16)((v & 0x3FF) << 6);
            h[1] = (s16)((v >> 10 & 0x3FF) << 6);
            h[2] = (s16)((v >> 20) << 4);
            p = vec((f32)h[0], (f32)h[1], (f32)h[2]);
            p.w = float_of(sides(h, low, high));
            VEC(corner) = p;
            corner += 16;
        }
        left -= 2;
    } while (left > 0);

    face = buf + 4 + B(buf + 2) * 4;
    end = face + B(buf) * 4;
    faces(l, face, end, from, to, centre, grid);

    /* a second pass over the quads' other halves */
    quads = B(buf + 3);
    if (quads == 0) {
        return;
    }
    for (i = 0; i < quads; i++) {
        u8 second = B(face + 4 * i + 2);
        u8 fourth = B(end + i);

        B(face + 4 * i + 1) = second;
        B(face + 4 * i + 2) = fourth;
    }
    faces(l, face, face + quads * 4, from, to, centre, grid);
}

/* The level's collision grid along the line, a cell at a time, until the touch found lies before
 * the next cell. */
static void world(Line *l) {
    u32 grid = GRID_DATA;
    u32 entry = CELLS;
    u32 buf = JOINTS + 0x1000;

    while (W(entry) != 0x3F800000) {
        u32 in = W(entry), out = W(entry + 8), at = W(entry + 4);

        if (l->kind != 0 && (s64)(s32)float_bits(l->best) - (s64)(s32)in <= 0) {
            break;
        }
        buf ^= 0x1000;
        if (out != 0x3F800000) {
            u32 next = W(entry + 0xC);
            u32 word = cell_word(grid, next & 0xFF, next >> 8 & 0xFF, next >> 16);
            u32 other = buf ^ 0x1000;

            D(other) = 0;
            if (word != 0) {
                fetch(other, grid, word);
            }
        }
        entry += 8;
        cell(l, buf, at, float_of(in), float_of(out));
    }
}

/* A moby's collision mesh, turned and sized, against the line. */
static void mesh(Line *l, u32 moby, u32 shape, const Vec *row, Vec origin, f32 scale) {
    Vec from = vsub(l->from, origin), to = vsub(l->to, origin);
    Vec sized[3], low, high;
    u32 at = shape + W(shape + 4) + 0x10;
    u32 corner = CORNERS;
    s32 bytes = (s32)W(shape + 0xC);
    u32 face;
    s32 i, k;

    for (i = 0; i < 3; i++) {
        sized[i] = vscale(row[i], scale);
    }
    low = vec(vmin(from.x, to.x), vmin(from.y, to.y), vmin(from.z, to.z));
    high = vec(vmax(from.x, to.x), vmax(from.y, to.y), vmax(from.z, to.z));
    face = at + W(shape + 0xC);
    do {
        u64 pair[2];

        pair[0] = D(at);
        pair[1] = D(at + 8);
        for (i = 0; i < 2; i++) {
            Vec v = vec((f32)(s16)pair[i], (f32)(s16)(pair[i] >> 16), (f32)(s16)(pair[i] >> 32));
            u32 code = 0;

            v = turned(sized, v);
            for (k = 0; k < 3; k++) {
                u32 below = float_bits((&v.x)[k] - (&low.x)[k]) >> 31;
                u32 over = float_bits((&high.x)[k] - (&v.x)[k]) >> 31;

                code |= (below | over << 1) << (k * 8);
            }
            v.w = float_of(code);
            VEC(corner) = v;
            corner += 16;
        }
        at += 0x10;
        bytes -= 0x10;
    } while (bytes > 0);
    faces(l, face, face + W(shape + 8), from, to, origin, moby);
}

/* The line against a sphere (w: its radius). */
static void sphere(Line *l, Vec centre, u32 moby, u32 part) {
    Vec dir = vsub(l->to, l->from);
    Vec rel = vsub(centre, l->from);
    f32 a = dot(dir, dir);
    f32 along_dir = dot(rel, dir);
    f32 apart = dot(rel, rel);
    f32 radius2 = centre.w * centre.w;
    f32 t, b, c, disc, miss;
    Vec near, gap;

    t = along_dir / a;
    t = clamp01(0.0f + t);
    near = along(vadd(l->from, vec(0.0f, 0.0f, 0.0f)), dir, t);
    gap = vsub(near, centre);
    miss = gap.x * gap.x - radius2;
    miss = miss + 1.0f * (gap.y * gap.y);
    miss = miss + 1.0f * (gap.z * gap.z);
    if ((s32)float_bits(miss) > 0) {
        return;
    }
    b = along_dir + along_dir;
    c = apart - radius2;
    disc = b * b - 4.0f * a * c;
    disc = vmax(disc, 0.0f);
    disc = __builtin_sqrtf(__builtin_fabsf(disc));
    t = (0.0f - b) + disc;
    t = t / (a + a);
    t = 0.0f - t;
    t = vmin(vmax(t, 0.0f), 1.0f);
    near = along(vadd(l->from, vec(0.0f, 0.0f, 0.0f)), dir, t);
    if ((s32)float_bits(l->best - t) <= 0) {
        return;
    }
    l->moby = moby;
    l->kind = -(s32)part;
    l->best = 0.0f + t;
    l->hit = vadd(vec(0.0f, 0.0f, 0.0f), near);
    l->n = vadd(vec(0.0f, 0.0f, 0.0f), vsub(near, centre));
}

/* The line against the capsule from `base` along `axis`: the sphere of it that the line comes to
 * first is tried. */
static void capsule(Line *l, Vec base, Vec axis, f32 radius, u32 moby, u32 part) {
    Vec d = l->dir;
    Vec zero = vec(0.0f, 0.0f, 0.0f);
    f32 radius2 = (0.0f + radius) * (0.0f + radius);
    Vec normal = vcross(axis, d);
    Vec size = vmul(normal, normal);
    Vec point;
    f32 t;

    if (negative(size.x - 1.0f) && negative(size.y - 1.0f) && negative(size.z - 1.0f)) {
        /* the line runs along the axis */
        point = l->from;
    } else {
        Vec by_line = vcross(d, normal);
        Vec by_axis = vcross(axis, vcross(d, axis));
        f32 length = sum(size);
        f32 s = dot(by_line, vsub(l->from, base)) / length;
        f32 u = dot(by_axis, vsub(base, l->from)) / length;
        Vec on_axis = along(vadd(base, zero), axis, s);
        Vec on_line = along(vadd(l->from, zero), d, u);
        Vec gap = vsub(on_line, on_axis);
        Vec unit_axis, unit_line;
        f32 over, cosine, h;

        gap = vmul(gap, gap);
        over = (0.0f - radius2) + gap.x;
        over = over + 1.0f * gap.y;
        over = over + 1.0f * gap.z;
        if (!negative(over)) {
            return;
        }
        over = 0.0f - over;
        unit_axis = vscale(axis, 1.0f / __builtin_sqrtf(__builtin_fabsf(dot(axis, axis))));
        unit_line = vscale(d, 1.0f / __builtin_sqrtf(__builtin_fabsf(dot(d, d))));
        cosine = dot(unit_axis, unit_line);
        h = over / (1.0f - cosine * cosine);
        h = vmax(0.0f + h, 0.0f);
        h = __builtin_sqrtf(__builtin_fabsf(h));
        point = vsub(on_line, vscale(unit_line, h));
        if (negative(dot(vsub(point, l->from), d))) {
            point = l->from;
        }
    }
    t = dot(vsub(point, base), axis) / dot(axis, axis);
    t = clamp01(0.0f + t);
    base = vadd(base, vscale(axis, t));
    base.w = radius + 0.0f;
    sphere(l, base, moby, part);
}

/* A moby's list of spheres and capsules. */
static void parts(Line *l, u32 moby, u32 shape, u32 joints, const Vec *row, Vec origin, f32 scale) {
    u32 part = shape + 0x10;
    u32 mask = W(moby + 0x9C);
    u32 wanted = ((l->flags & 4) == 0) + 1;
    s32 tags = 0;

    while (tags >= 0) {
        u32 off = mask & 1;
        u32 now = part;
        s32 type;

        mask >>= 1;
        tags = (s16)H(now + 2);
        type = (s8)B(now);
        part += 0x20;
        if (off != 0 || (wanted & (u32)tags) == 0) {
            continue;
        }
        if (type == 1) {
            Vec v = VEC(now + 0x10);
            Vec p = vadd(turned(row, vscale(v, scale)), origin);

            p.w = v.w * scale;
            sphere(l, p, moby, now);
        } else if (type == 2) {
            Vec v = VEC(joints + W(now + 4) * 16);
            Vec ofs = VEC(now + 0x10);
            f32 w = VEC(now).w * scale;
            Vec p = vadd(turned(row, vscale(vadd(v, ofs), scale)), origin);

            p.w = w;
            sphere(l, p, moby, now);
        } else if (type == 3) {
            Vec v = VEC(now + 0x10);
            f32 height = VEC(now).y * scale;
            Vec base = turned(row, vscale(v, scale));

            base = vec(base.x + origin.x * 1.0f, base.y + origin.y * 1.0f, base.z + origin.z * 1.0f);
            capsule(l, base, vscale(row[2], height), v.w * scale, moby, now);
        } else {
            Vec p = vscale(VEC(joints + (s16)H(now + 4) * 16), scale);
            Vec q = vscale(VEC(joints + (s16)H(now + 6) * 16), scale);
            f32 radius = VEC(now).w * scale;

            p = turned(row, p);
            q = turned(row, q);
            capsule(l, vadd(p, origin), vsub(q, p), radius, moby, now);
        }
    }
}

/* The joints of a moby: from its buffer when one of the eight has them, else computed into the
 * oldest buffer, and then read from the scratchpad. */
static u32 joints_of(u32 moby, s32 count, u32 stamp) {
    u32 key = W(moby + 0xAC);
    u32 at = KEYS;
    u32 buffer = KEY_TABLE;
    u32 slot;
    s32 i;

    for (i = 0; i < 8; i++) {
        if (W(at + i * 8) == key) {
            return buffer;
        }
        buffer += 0x800;
    }
    slot = NEXT_SLOT;
    buffer = KEY_TABLE;
    at = KEYS;
    NEXT_SLOT = (slot + 1) & 7;
    at += slot << 3;
    W(at) = key;
    W(at + 4) = stamp;
    func_003C97F0(moby, count, buffer + (slot << 11));
    return JOINTS;
}

/* The mobys of the 16-unit cells the line goes through. */
static void mobys(Line *l, u32 ignore, u32 stamp) {
    Vec unit = vscale(l->dir, 1.0f / dot(l->dir, l->dir));
    u32 entry = CELLS + 8;
    u32 to = CELLS + 4;
    u32 joints = JOINTS;
    u32 last, at;

    last = (u32)(B(CELLS + 4) >> 2) | (u32)(B(CELLS + 5) >> 2) << 16;
    W(CELLS) = last;
    while (W(entry) != 0x3F800000) {
        u32 here = (u32)(B(entry + 4) >> 2) | (u32)(B(entry + 5) >> 2) << 16;

        entry += 8;
        if (here != last) {
            W(to) = here;
            last = here;
            to += 4;
        }
    }
    W(to) = 0xFFFFFFFF;

    for (at = CELLS; (s32)W(at) >= 0; at += 4) {
        u32 word = W(at);
        u32 cell_at = GRID + (word >> 8) + (word & 0xFFFF) * 4;
        u32 run = GRID_LISTS + H(cell_at) * 32;
        u32 base = OBJECTS;

        W(at) = run + B(cell_at + 2) * 2;
        for (; run != W(at); run += 2) {
            u32 moby = base + (H(run) << 8);
            Vec bound = VEC(moby), away, near, row[3], origin;
            f32 t, miss, scale;
            u32 shape;
            s32 count;

            if (moby == ignore) {
                continue;
            }
            if ((l->flags & 9) != 0 && (H(moby + 0x34) & 0x4000) == 0) {
                continue;
            }
            shape = W(moby + 0x98);
            away = vsub(bound, l->from);
            t = dot(away, unit);
            t = vmin(vmax(t, 0.0f), l->best);
            near = along(vadd(l->from, vec(0.0f, 0.0f, 0.0f)), l->dir, t);
            near = vsub(near, bound);
            near = vmul(near, near);
            miss = near.x - bound.w * bound.w;
            miss = miss + 1.0f * near.y;
            miss = miss + 1.0f * near.z;
            if ((s32)float_bits(miss) > 0 || shape == 0) {
                continue;
            }
            if (W(moby + 0xA0) == stamp) {
                continue;
            }
            W(moby + 0xA0) = stamp;
            count = H(shape + ((l->flags & 4) == 0) * 2);
            if (count != 0) {
                if ((u32)((l->flags & 2) == 0) == W(shape + 0xC)) {
                    continue;
                }
                joints = joints_of(moby, count, stamp);
            }

            origin = VEC(moby + 0x10);
            origin = vec(origin.x * 1024.0f, origin.y * 1024.0f, origin.z * 1024.0f);
            row[0] = VEC(moby + 0xC0);
            row[1] = VEC(moby + 0xD0);
            row[2] = VEC(moby + 0xE0);
            scale = float_of(W(moby + 0x2C));
            if (W(shape + 0xC) != 0 && (s32)W(moby + 0x9C) >= 0) {
                mesh(l, moby, shape, row, origin, scale);
            }
            if ((l->flags & 2) == 0 && W(shape + 4) != 0) {
                parts(l, moby, shape, joints, row, origin, scale);
            }
        }
    }
}

/* The damage record of the moby touched, from the caller's. */
static void give_damage(u32 moby, u32 damage) {
    u32 next = NEXT_RECORD;
    u32 record = RECORDS + (next << 6);
    u32 old = 0;
    Quad first, second;
    u64 third;
    s32 held;

    if ((H(moby + 0x34) & 0x4000) == 0) {
        return;
    }
    held = (s8)B(moby + 0xA8);
    if (held >= 0) {
        u32 had = RECORDS + (held << 6);

        if (W(had + 0x38) == moby) {
            s32 spare = (s32)W(had + 0x2C) - (s32)W(damage + 0x1C);

            old = W(had + 0x24);
            if (spare >= 0) {
                W(had + 0x24) = old | W(damage + 0x14);
                return;
            }
        }
    }
    NEXT_RECORD = (next + 1) & 0x3F;
    B(moby + 0xA8) = (u8)next;
    first = QUAD(damage);
    second = QUAD(damage + 0x10);
    third = D(damage + 0x20);
    old |= W(damage + 0x14);
    QUAD(record) = QUAD(HIT_POINT);
    QUAD(record + 0x10) = first;
    QUAD(record + 0x20) = second;
    D(record + 0x30) = third;
    W(record + 0x24) = old;
    W(record + 0x38) = moby;
    W(record + 0x3C) = W(damage + 0x28);
}

/* Returns 1 when the line touches something, leaving `ignore` out; `damage`, if any, is the record
 * to give the moby touched. */
s32 func_003D3CB0(Vec *from, Vec *to, u32 flags, u32 ignore, u32 damage) {
    Line l;
    Vec a = VEC(from), b = VEC(to);
    s32 first[3], last[3];
    s32 stamp = (s32)STAMP;
    s32 i;

    if (stamp < 0) {
        return 0;
    }
    l.from = vec(a.x * 1024.0f, a.y * 1024.0f, a.z * 1024.0f);
    l.to = vec(b.x * 1024.0f, b.y * 1024.0f, b.z * 1024.0f);
    stamp += 1;
    STAMP = stamp;
    if (negative(vmin(a.x, b.x) - 0.0f) || negative(vmin(a.y, b.y) - 0.0f) ||
        negative(vmin(a.z, b.z) - 0.0f)) {
        return 0;
    }
    if (!negative(vmax(a.x, b.x) - 1024.0f) || !negative(vmax(a.y, b.y) - 1024.0f) ||
        !negative(vmax(a.z, b.z) - 1024.0f)) {
        return 0;
    }
    l.dir = vsub(l.to, l.from);
    l.flags = flags;
    l.best = 1.0f;
    l.moby = 0;
    l.kind = 0;
    l.hit = l.n = l.a = l.b = l.c = vec(0.0f, 0.0f, 0.0f);

    for (i = 0; i < 3; i++) {
        first[i] = (u32)(s32)(&l.from.x)[i] >> 12;
        last[i] = (u32)(s32)(&l.to.x)[i] >> 12;
    }
    W(CELLS) = 0;
    W(CELLS + 4) = (first[0] & 0xFF) | (first[1] & 0xFF) << 8 | (first[2] & 0xFF) << 16;
    if ((flags & 1) == 0) {
        u32 grid = GRID_DATA;
        u32 word = cell_word(grid, first[0] & 0xFFFF, first[1], first[2]);

        D(JOINTS) = 0;
        if (word != 0) {
            fetch(JOINTS, grid, word);
        }
    }

    if ((u16)(first[0] - last[0]) != 0 || (u16)(first[1] - last[1]) != 0 ||
        (u16)(first[2] - last[2]) != 0) {
        walk(&l, first, last);
    } else {
        if ((s32)l.from.x == (s32)l.to.x && (s32)l.from.y == (s32)l.to.y &&
            (s32)l.from.z == (s32)l.to.z) {
            return 0;
        }
        D(CELLS + 8) = 0x3F800000;
    }
    if ((flags & 1) == 0) {
        world(&l);
    }
    l.moby = 0; /* a touch in the grid reports no moby */
    mobys(&l, ignore, (u32)stamp);

    if (l.kind == 0) {
        return 0;
    }
    l.hit = vscale(l.hit, 1.0f / 1024.0f);
    l.a = vscale(l.a, 1.0f / 1024.0f);
    l.b = vscale(l.b, 1.0f / 1024.0f);
    l.c = vscale(l.c, 1.0f / 1024.0f);
    VEC(HIT_POINT) = l.hit;
    VEC(HIT_NORMAL) = l.n;
    VEC(HIT_CORNERS) = l.a;
    VEC(HIT_CORNERS + 0x10) = l.b;
    VEC(HIT_CORNERS + 0x20) = l.c;
    HIT_MOBY = l.moby;
    HIT_KIND = l.kind;
    if (l.moby != 0 && damage != 0) {
        give_damage(l.moby, damage);
    }
    return 1;
}
