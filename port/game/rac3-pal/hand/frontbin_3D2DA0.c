/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's textured quad drawing of frontbin, in C: hand-written VU0 assembly in the
 * decompilation. The quad is moved into the camera's view and left out when all four corners are
 * beyond one side or any is beyond the far plane. A quad inside the guard volume becomes a packet
 * of its own; any other is given to the clipper as two triangles.
 * The clipper (func_003D3420) cuts a triangle by the six planes of the guard volume, turns the
 * polygon it gets (adding a vertex where the triangle's first corner projects on an edge near it)
 * and writes it as a fan. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} Vec;

typedef struct {
    u64 lo, hi;
} Quad;

/* A clipper's vertex: the position, then the texture coordinates and the colour. */
typedef struct {
    Vec position;
    u64 st;
    u32 colour, zero;
} Vertex;

#define VEC(at) (*(Vec *)((u32)(at) & ~15u))
#define QUAD(at) (*(Quad *)((u32)(at) & ~15u))
#define D(at) (*(u64 *)((u32)(at) & ~7u))
#define W(at) (*(u32 *)((u32)(at) & ~3u))

#define PACKET (*(u32 *)0x001DA050)
#define VIEW_SCALE VEC(0x001D7B00) /* y widens the guard volume, z scales the camera's space */
#define DEPTH_SCALE VEC(0x001D7B10)
#define CAMERA_MATRIX 0x00222300
#define CAMERA_POSITION VEC(0x00222400)
#define VIEWPORT 0x00225900
#define TRIANGLES 0x70001C40

/* matrix * (x, y, z, w) */
static Vec transform(const Vec *m, Vec v, f32 w) {
    Vec out;

    out.x = m[0].x * v.x + m[1].x * v.y + m[2].x * v.z + m[3].x * w;
    out.y = m[0].y * v.x + m[1].y * v.y + m[2].y * v.z + m[3].y * w;
    out.z = m[0].z * v.x + m[1].z * v.y + m[2].z * v.z + m[3].z * w;
    out.w = m[0].w * v.x + m[1].w * v.y + m[2].w * v.z + m[3].w * w;
    return out;
}

static Vec scaled(Vec v, Vec by) {
    v.x = v.x * by.x;
    v.y = v.y * by.y;
    v.z = v.z * by.z;
    v.w = v.w * by.w;
    return v;
}

/* The CLIP instruction's six flags: +x, -x, +y, -y, +z, -z beyond |w|. */
static u32 outside(Vec v) {
    union {
        f32 f;
        u32 u;
    } w;
    f32 limit;

    w.f = v.w;
    w.u &= 0x7FFFFFFFu;
    limit = w.f;
    return (v.x > limit) | (v.x < -limit) << 1 | (v.y > limit) << 2 | (v.y < -limit) << 3 |
           (v.z > limit) << 4 | (v.z < -limit) << 5;
}

static s32 negative(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value;
    return (bits.u >> 31) != 0;
}

/* Whether the quad can be seen. A corner behind the eye, other than the first, counts as beyond
 * both sides of an axis it is inside of. */
static s32 visible(const Vec *corner) {
    u32 common = 0x3F;
    s32 i;

    for (i = 0; i < 4; i++) {
        if (outside(corner[i]) & 0x10) {
            return 0;
        }
    }
    for (i = 0; i < 4; i++) {
        u32 flags = outside(corner[i]);

        if (i != 0 && negative(corner[i].w)) {
            if ((flags & 3) == 0) {
                flags |= 3;
            }
            if ((flags & 0xC) == 0) {
                flags |= 0xC;
            }
        }
        common &= flags;
    }
    return common == 0;
}

/* A new source chain entry of `count` quadwords sent directly to the GS. Returns its body. */
static u32 packet(u32 count) {
    u32 at = PACKET;
    u32 tag = 0x10000000u | count;

    QUAD(at).lo = 0;
    QUAD(at).hi = 0;
    W(at) = tag;
    W(at + 0xC) = tag | 0x40000000u;
    PACKET = at + count * 16 + 0x10;
    return at + 0x10;
}

static void put_quad(u32 at, u64 lo, u64 hi) {
    QUAD(at).lo = lo;
    QUAD(at).hi = hi;
}

/* The quad's drawing state, ahead of the clipper's triangles. */
static void state_packet(u32 prim) {
    u32 at = packet(5);

    put_quad(at + 0x10, D(prim + 0x70), D(prim + 0x78));
    put_quad(at, 0x2400000000000001ull, 0x68);
    put_quad(at + 0x30, D(prim + 0x80), 0x14);
    put_quad(at + 0x20, 0x2000000000008001ull, 0xEE);
    put_quad(at + 0x40, D(prim + 0x88), 0x42);
}

/* One XYZF2 register: the screen position in sixteenths, the depth and the fog. */
static void put_position(u32 at, Vec v) {
    s32 x = (s32)(v.x * 16.0f);
    s32 y = (s32)(v.y * 16.0f);
    s32 z = (s32)(v.z * 16.0f) >> 4;
    s32 fog = (s32)(v.w * 16.0f) >> 4;

    W(at) = (x & 0xFFFF) | ((u32)y << 16);
    W(at + 4) = z;
    if (fog > 0xFF) {
        fog = 0xFF;
    }
    if (fog < 0) {
        fog = 0;
    }
    *(u8 *)(at + 7) = fog;
}

static u32 float_bits(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value;
    return bits.u;
}

static u64 pair(f32 s, f32 t) {
    union {
        f32 f[2];
        u64 d;
    } both;

    both.f[0] = s;
    both.f[1] = t;
    return both.d;
}

/* The packet of a quad that needs no clipping: a strip of four vertices (ST, RGBAQ, XYZF2).
 * `prim` is read while the packet is written, and the first vertex's ST stands in the later ones'
 * places until theirs is written: both show only if the quad lies in the packet. */
static void draw_quad(u32 prim, const Vec *corner) {
    Vec offset = VEC(VIEWPORT + 0x1A0);
    f32 scale = DEPTH_SCALE.x;
    Vec first = VEC(prim + 0x50); /* the first two vertices' texture coordinates */
    Vec second;                   /* the last two's */
    Vec screen[4];
    f32 q[4];
    u64 st0, gs, alpha, state_lo, state_hi;
    u32 at = packet(0xC);
    u32 colour[4];
    s32 i;

    for (i = 0; i < 4; i++) {
        q[i] = scale / corner[i].w;
        screen[i].x = offset.x * 1.0f + corner[i].x * q[i];
        screen[i].y = offset.y * 1.0f + corner[i].y * q[i];
        screen[i].z = offset.z * 1.0f + corner[i].z * q[i];
        screen[i].w = offset.w * 1.0f + corner[i].w * q[i];
    }
    st0 = pair(first.x * q[0], first.y * q[0]);

    gs = D(prim + 0x80);
    D(at + 0x58) = st0;
    put_quad(at, 0x2000000000000001ull, 0xEE);
    put_quad(at + 0x10, gs, 0x14);
    put_position(at + 0x68, screen[0]);
    put_quad(at + 0x30, 0xF400000000008001ull, 0x0412412412412068ull);
    D(at + 0xB8) = 0;

    D(at + 0x70) = st0;
    put_position(at + 0x80, screen[1]);
    D(at + 0x58) = st0;
    D(at + 0x70) = pair(first.z * q[1], first.w * q[1]);

    second = VEC(prim + 0x60);
    D(at + 0x88) = st0;
    put_position(at + 0x98, screen[2]);
    alpha = D(prim + 0x88);
    state_lo = D(prim + 0x70);
    D(at + 0x50) = 0x7C;
    state_hi = D(prim + 0x78);
    put_quad(at + 0x20, alpha, 0x42);
    put_quad(at + 0x40, state_lo, state_hi);

    D(at + 0xA0) = st0;
    put_position(at + 0xB0, screen[3]);
    D(at + 0x88) = pair(second.x * q[2], second.y * q[2]);
    D(at + 0xA0) = pair(second.z * q[3], second.w * q[3]);

    for (i = 0; i < 4; i++) {
        colour[i] = W((prim + 0x40 & ~15u) + i * 4);
    }
    for (i = 0; i < 4; i++) {
        D(at + 0x60 + i * 0x18) = colour[i] | (u64)float_bits(q[i]) << 32;
    }
}

static void put_vertex(Vertex *to, Vec position, u64 st, u32 colour) {
    to->position = position;
    to->st = st;
    to->colour = colour;
    to->zero = 0;
}

/* The clipper's two polygon buffers (each closed by a copy of its first vertex) and work space. */
#define SECOND_BUFFER (TRIANGLES + 0x120)
#define SPOTS 0x70001EA0 /* each vertex's position, weighted for measuring; the anchor before them */
#define FEET 0x70001FE0

static void copy_vertex(u32 to, u32 from) {
    u64 a = QUAD(from).lo, b = QUAD(from).hi, c = QUAD(from + 0x10).lo, d = QUAD(from + 0x10).hi;

    put_quad(to, a, b);
    put_quad(to + 0x10, c, d);
}

static f32 channel(u32 colour, s32 i) {
    return (f32)(s32)((colour >> (i * 8)) & 0xFF);
}

static u32 rounded_channel(f32 value) {
    return (((((u32)(s32)(value * 16.0f)) & 0xFFFF) + 2) & 0xFFFF) >> 4 & 0xFF;
}

/* Where the edge from `a` to `b` crosses a plane (0: x = w, 1: x = -w, and so on for y and z). */
static void cross(u32 to, u32 a, u32 b, u32 plane) {
    const Vertex *va = (const Vertex *)a, *vb = (const Vertex *)b;
    Vec pa = va->position, pb = vb->position, p;
    u32 colour_a = va->colour, colour_b = vb->colour, colour = 0;
    f32 s = *(f32 *)(a + 0x10), t = *(f32 *)(a + 0x14);
    f32 ds = *(f32 *)(b + 0x10) - s, dt;
    union {
        f32 f;
        u32 u;
    } here, there;
    f32 range, along;
    s32 i;

    here.f = (&pa.x)[plane >> 1];
    here.u ^= plane << 31;
    there.f = (&pb.x)[plane >> 1];
    there.u ^= plane << 31;
    range = pb.w - pa.w;
    along = here.f - pa.w;
    range = range + (here.f - there.f);
    along = along / range;
    dt = *(f32 *)(b + 0x14) - t;
    *(f32 *)(to + 0x10) = ds * along + s;
    *(f32 *)(to + 0x14) = dt * along + t;
    for (i = 0; i < 4; i++) {
        f32 ca = channel(colour_a, i);

        colour |= rounded_channel(ca * 1.0f + channel(colour_b, i) * along - ca * along) << (i * 8);
        (&p.x)[i] = (&pa.x)[i] * 1.0f + (&pb.x)[i] * along - (&pa.x)[i] * along;
    }
    VEC(to) = p;
    W(to + 0x18) = colour;
}

/* The vertex `t` of the way from `a` to `b`. */
static void between(u32 to, u32 a, u32 b, f32 t) {
    const Vertex *va = (const Vertex *)a, *vb = (const Vertex *)b;
    Vec pa = va->position, pb = vb->position, p;
    u32 colour_a = va->colour, colour_b = vb->colour, colour = 0;
    f32 keep = 1.0f - t;
    f32 s = *(f32 *)(a + 0x10) * keep + *(f32 *)(b + 0x10) * t;
    f32 v = *(f32 *)(a + 0x14) * keep + *(f32 *)(b + 0x14) * t;
    u64 rest = D(a + 0x18);
    s32 i;

    for (i = 0; i < 4; i++) {
        colour |= rounded_channel(channel(colour_a, i) * keep + channel(colour_b, i) * t) << (i * 8);
        (&p.x)[i] = (&pa.x)[i] * keep + (&pb.x)[i] * t;
    }
    *(f32 *)(to + 0x10) = s;
    *(f32 *)(to + 0x14) = v;
    D(to + 0x18) = rest;
    VEC(to) = p;
    W(to + 0x18) = colour;
}

/* The point of the line from `p` towards `a` nearest to `anchor`, kept between the two, written to
 * `to`. Returns how far along it is before it is kept there. */
static f32 foot(u32 to, u32 p, u32 a, u32 anchor) {
    Vec from = VEC(p), end = VEC(a), target = VEC(anchor);
    f32 ex = end.x - from.x, ey = end.y - from.y, ez = end.z - from.z;
    f32 tx = target.x - from.x, ty = target.y - from.y, tz = target.z - from.z;
    f32 along = (ex * tx + ey * ty + 1.0f * (ez * tz)) / (ex * ex + ey * ey + 1.0f * (ez * ez));
    f32 kept = along;

    if (negative(kept)) {
        kept = 0.0f;
    } else if (kept > 1.0f) {
        kept = 1.0f;
    }
    from.x = ex * kept + from.x * 1.0f;
    from.y = ey * kept + from.y * 1.0f;
    from.z = ez * kept + from.z * 1.0f;
    VEC(to) = from;
    return along;
}

static f32 distance(u32 point, Vec anchor) {
    Vec v = VEC(point);

    v.x = v.x - anchor.x;
    v.y = v.y - anchor.y;
    v.z = v.z - anchor.z;
    return __builtin_sqrtf(v.x * v.x + v.y * v.y + 1.0f * (v.z * v.z));
}

static u32 other_buffer(u32 buffer) {
    return buffer == TRIANGLES ? SECOND_BUFFER : TRIANGLES;
}

/* Cuts the closed triangle in the buffer `at`. Returns the number of vertices left and, in `at`,
 * the buffer that has them. */
static u32 cut(u32 *at) {
    u32 from = *at, to = other_buffer(from);
    u32 count = 3;
    s32 plane;

    for (plane = 5; plane >= 0; plane--) {
        u32 kept = 0, i, swap;

        for (i = 0; i < count; i++) {
            u32 a = from + i * 32, b = a + 32;
            u32 a_out = outside(VEC(a)) >> plane & 1;
            u32 b_out = outside(VEC(b)) >> plane & 1;

            copy_vertex(to + kept * 32, a);
            if (!a_out) {
                kept++;
            }
            if (a_out != b_out) {
                cross(to + kept * 32, a, b, (u32)plane);
                kept++;
            }
        }
        swap = from;
        from = to;
        to = swap;
        count = kept;
        copy_vertex(from + count * 32, from);
        if (count == 0) {
            break;
        }
    }
    *at = from;
    return count;
}

/* For a polygon of more than three vertices: picks where the fan starts, by the vertex nearest to
 * `anchor` and the anchor's foot on the two edges there. May add a vertex. */
static u32 turn(u32 *at, u32 count, Vec anchor, Vec weight) {
    u32 from = *at, to = other_buffer(from);
    u32 nearest = 0, start, total = count, i, next, previous;
    f32 best, along_next, along_previous, difference, limit;
    f32 squared[9];
    u64 past, order, under_one, along;
    u32 head = 0;

    for (i = 0; i < count; i++) {
        Vec v = VEC(from + i * 32);

        v.x = v.x * weight.x;
        v.y = v.y * weight.y;
        v.z = v.z * weight.z;
        VEC(SPOTS + i * 32) = v;
        if (i == 0) {
            VEC(SPOTS + count * 32) = v;
        }
        v.x = v.x - anchor.x;
        v.y = v.y - anchor.y;
        v.z = v.z - anchor.z;
        squared[i] = v.y * v.y + v.x * v.x + 1.0f * (v.z * v.z);
    }
    best = squared[0];
    for (i = count - 1; i >= 1; i--) {
        if (negative(squared[i] - best)) {
            best = squared[i];
            nearest = i;
        }
    }
    VEC(SPOTS - 0x20) = anchor;
    next = SPOTS + nearest * 32 + 32;
    previous = nearest != 0 ? SPOTS + nearest * 32 - 32 : SPOTS + (count - 1) * 32;
    along_next = foot(FEET, SPOTS + nearest * 32, next, SPOTS - 0x20);
    along_previous = foot(FEET + 0x10, SPOTS + nearest * 32, previous, SPOTS - 0x20);
    difference = distance(FEET, anchor);
    {
        Vec v = VEC(FEET + 0x10);
        f32 x = v.x - anchor.x, y = v.y - anchor.y, z = v.z - anchor.z;
        f32 sum = x * x + y * y + 1.0f * (z * z);

        difference = difference - __builtin_sqrtf(sum);
        order = (u64)float_bits(difference) << 32 | float_bits(sum);
    }
    limit = VIEW_SCALE.x;
    past = (u64)float_bits(along_next - limit) << 32 | float_bits(along_previous - limit);
    under_one = (u64)float_bits(along_next - 1.0f) << 32 | float_bits(along_previous - 1.0f);
    along = (u64)float_bits(along_next) << 32 | float_bits(along_previous);

    if ((s64)past <= 0 && (s32)past <= 0) {
        start = nearest;
    } else if ((s64)order <= 0 && (s64)under_one >= 0) {
        start = nearest + 1 == count ? 0 : nearest + 1;
    } else if ((s64)order >= 0 && (s32)under_one >= 0) {
        /* When both past are positive the disc copies an address' worth of vertices here, which
         * stops the console. That needs a nearer vertex than the nearest, so it is not kept. */
        start = nearest != 0 ? nearest - 1 : count - 1;
    } else if ((s64)order <= 0 && (s64)along > 0) {
        between(to, from + nearest * 32, from + nearest * 32 + 32, along_next);
        head = 1;
        start = nearest + 1 == count ? 0 : nearest + 1;
    } else if ((s64)order >= 0 && (s32)along > 0) {
        between(to, from + nearest * 32,
                nearest != 0 ? from + nearest * 32 - 32 : from + (count - 1) * 32, along_previous);
        head = 1;
        start = nearest;
    } else {
        return count;
    }
    total = count + head;
    for (i = 0; i < count; i++) {
        u32 n = start + i;

        copy_vertex(to + (head + i) * 32, from + (n >= count ? n - count : n) * 32);
    }
    *at = to;
    return total;
}

/* The fan of the cut polygon: ST, RGBAQ and XYZF2 per vertex. */
static void draw_fan(u32 from, u32 count) {
    Vec size = VEC(VIEWPORT + 0x190), offset = VEC(VIEWPORT + 0x1A0);
    f32 scale = DEPTH_SCALE.x;
    u32 body = packet((3 * count >> 1) + 3);
    u32 to = body + 0x18;
    u32 i;

    W(body + 4) = 0x44000000u;
    W(body) = 1;
    D(body + 8) = 0x4120;
    D(body + 0x10) = 0x7D;
    D(body + 0x38) = 0x412;
    W(body + 0x34) = 0x34000000u;
    W(body + 0x30) = (count | 0x8000) - 1;
    for (i = 0; i < count; i++) {
        u32 vertex = from + i * 32;
        Vec v = scaled(VEC(vertex), size);
        f32 q = scale / v.w;
        f32 s = *(f32 *)(vertex + 0x10) * q;
        f32 t = *(f32 *)(vertex + 0x14) * q;
        u32 colour = W(vertex + 0x18);

        v.x = v.x * q + offset.x;
        v.y = v.y * q + offset.y;
        v.z = v.z * q + offset.z;
        v.w = v.w * q + offset.w;
        D(to) = pair(s, t);
        D(to + 8) = colour | (u64)float_bits(1.0f * q) << 32;
        put_position(to + 0x10, v);
        to += i == 0 ? 0x28 : 0x18;
    }
}

/* Cuts and draws the triangle waiting in the buffer `at`. Returns the buffer the next one goes
 * into: the two change places with every cut. */
static u32 clip(u32 at, Vec anchor) {
    u32 count = cut(&at);

    if (count == 0) {
        return at;
    }
    if (count > 3) {
        Vec weight = VEC(VIEWPORT + 0x1B0);

        count = turn(&at, count, anchor, weight);
    }
    draw_fan(at, count);
    return at;
}

/* Gives the clipper corners `first` to `first + 2` as a closed triangle. */
static void clip_triangle(u32 *buffer, u32 prim, const Vec *corner, s32 first) {
    Vertex *out = (Vertex *)*buffer;
    s32 i;

    for (i = 0; i < 4; i++) {
        s32 n = first + i % 3;

        put_vertex(&out[i], corner[n], D(prim + 0x50 + n * 8), W((prim + 0x40 & ~15u) + n * 4));
    }
    *buffer = clip(*buffer, scaled(corner[first], VEC(VIEWPORT + 0x1B0)));
}

/* `prim` holds four corners, four colours at 0x40, four pairs of texture coordinates at 0x50 and
 * the GS registers' values from 0x70. `matrix`, if given, places the corners first. */
void func_003D2DA0(u32 prim, Vec *matrix) {
    Vec camera = CAMERA_POSITION;
    Vec view = VIEW_SCALE;
    Vec guard = VEC(VIEWPORT + 0x180);
    Vec place[4], world[4], corner[4], wide, drawn[4];
    u32 flags, buffer;
    s32 i;

    for (i = 0; i < 4; i++) {
        world[i] = VEC(prim + i * 16);
    }
    if (matrix != 0) {
        for (i = 0; i < 4; i++) {
            place[i] = VEC((u32)matrix + i * 16);
        }
        for (i = 0; i < 4; i++) {
            world[i] = transform(place, world[i], world[i].w);
        }
    }
    for (i = 0; i < 4; i++) {
        place[i] = VEC(CAMERA_MATRIX + i * 16);
    }
    wide.x = guard.x * view.y;
    wide.y = guard.y * view.y;
    wide.z = guard.z;
    wide.w = guard.w;
    for (i = 0; i < 4; i++) {
        world[i].x = (world[i].x - camera.x) * view.z;
        world[i].y = (world[i].y - camera.y) * view.z;
        world[i].z = (world[i].z - camera.z) * view.z;
        corner[i] = transform(place, world[i], 1.0f);
        drawn[i] = scaled(corner[i], wide);
    }
    if (!visible(drawn)) {
        return;
    }
    flags = 0;
    for (i = 0; i < 4; i++) {
        drawn[i] = scaled(corner[i], guard);
        flags |= outside(drawn[i]);
    }
    if (flags == 0) {
        draw_quad(prim, corner);
        return;
    }
    state_packet(prim);
    buffer = TRIANGLES;
    clip_triangle(&buffer, prim, drawn, 0);
    clip_triangle(&buffer, prim, drawn, 1);
}
