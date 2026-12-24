/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's "which objects touch this sphere" of the boot program, in C: hand-written EE and VU0
 * assembly in the decompilation (ASM_FUNC; the twin of frontbin_3D4D00.c).
 *
 * The world's 64 x 64 grid of 16-unit cells names the objects near the sphere. Each is tried once:
 * first its bounding sphere, then the triangles of its collision mesh (their corners moved by the
 * object's matrix into the scratchpad), then its list of spheres and capsules, some fixed to the
 * joints of its pose. The pose's joints come from func_003C9BA8, kept in eight buffers. The objects
 * touched are listed, and those that take damage are given the caller's damage record.
 * Lengths inside are in 1024ths of a unit. */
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

#define QUERY 0x00227640          /* the query's shared state */
#define KEY_TABLE W(QUERY + 4)    /* see cache: the joint buffers */
#define KEYS W(QUERY + 8)         /* their keys, 8 bytes each */
#define NEXT_SLOT W(QUERY + 0xC)
#define STAMP W(QUERY + 0x10)     /* this query's number; negative stops queries */
#define NEXT_RECORD W(QUERY + 0x14)
#define FIRST_HIT W(QUERY + 0x18)
#define HIT_PART W(QUERY + 0x1C)
#define HIT_OFFSET QUERY + 0x20
#define OBJECTS W(0x001DC8B0 - 0x2414) /* the objects, 0x100 bytes each */
#define HITS 0x0022B6C0                /* the objects touched, closed by a zero */
#define RECORDS 0x0022B8C0             /* 64 damage records of 0x40 bytes */
#define GRID 0x002DF320                /* a cell: u16 list's place / 32, u8 length */
#define GRID_LISTS (GRID + 0x4000)
#define RUNS 0x70003800                /* the cells' lists: start and end of each */
#define JOINTS 0x70000000
#define CORNERS 0x70002000

extern void func_003C9BA8(u32 object, s32 joints, u32 buffer);

static s32 negative(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value;
    return (bits.u >> 31) != 0;
}

static u32 float_bits(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value;
    return bits.u;
}

static f32 dot(Vec a, Vec b) {
    return a.x * b.x + a.y * b.y + 1.0f * (a.z * b.z);
}

static Vec difference(Vec a, Vec b) {
    a.x = a.x - b.x;
    a.y = a.y - b.y;
    a.z = a.z - b.z;
    return a;
}

/* rows * v, without a translation */
static Vec turned(const Vec *row, Vec v) {
    Vec out;

    out.x = row[0].x * v.x + row[1].x * v.y + row[2].x * v.z;
    out.y = row[0].y * v.x + row[1].y * v.y + row[2].y * v.z;
    out.z = row[0].z * v.x + row[1].z * v.y + row[2].z * v.z;
    out.w = v.w;
    return out;
}

/* rows * v + origin * k */
static Vec placed(const Vec *row, Vec origin, f32 k, Vec v) {
    Vec out = turned(row, v);

    out.x = out.x + origin.x * k;
    out.y = out.y + origin.y * k;
    out.z = out.z + origin.z * k;
    return out;
}

static Vec sized(Vec v, f32 by) {
    v.x = v.x * by;
    v.y = v.y * by;
    v.z = v.z * by;
    v.w = v.w * by;
    return v;
}

static Vec cross(Vec a, Vec b) {
    Vec out;

    out.x = a.y * b.z - b.y * a.z;
    out.y = a.z * b.x - b.z * a.x;
    out.z = a.x * b.y - b.x * a.y;
    out.w = 0.0f;
    return out;
}

/* How far along `axis` the point at `rel` is, from 0 to 1. */
static f32 along_segment(Vec rel, Vec axis) {
    f32 t = dot(rel, axis) / dot(axis, axis);

    if (negative(t)) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    return t;
}

/* Lists the grid cells under the box in the scratchpad. */
static void list_cells(u32 x0, u32 y0, u32 x1, u32 y1) {
    u32 to = RUNS;
    u32 x, y;

    y = y0;
    do {
        x = x0;
        do {
            u32 cell = GRID + x * 4 + (y << 8);
            u32 start = GRID_LISTS + H(cell) * 32;

            W(to) = start;
            W(to + 4) = start + B(cell + 2) * 2;
            to += 8;
        } while (x++ != x1);
    } while (y++ != y1);
    D(to) = 0;
}

/* The object's joints: from its buffer when one of the eight has them, else computed into the
 * scratchpad (and the oldest buffer). `scrap` is what the disc leaves beside the new key. */
static u32 joints_of(u32 object, s32 count, u32 scrap) {
    u32 key = W(object + 0xAC);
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
    W(at + 4) = scrap;
    func_003C9BA8(object, count, buffer + (slot << 11));
    return JOINTS;
}

/* The corners of the mesh, turned and sized, each with the sides of the query's box it is beyond:
 * a byte for each axis, 1 below and 2 above. */
static void place_corners(u32 from, s32 bytes, const Vec *row, Vec low, Vec high, u32 *scrap) {
    u32 to = CORNERS;
    s32 i, k;

    do {
        for (i = 0; i < 2; i++) {
            u32 at = from + i * 8;
            Vec v;
            u32 code = 0;

            v.x = (f32)(s16)H(at);
            v.y = (f32)(s16)H(at + 2);
            v.z = (f32)(s16)H(at + 4);
            v.w = 0.0f;
            v = turned(row, v);
            for (k = 0; k < 3; k++) {
                u32 below = float_bits((&v.x)[k] - (&low.x)[k]) >> 31;
                u32 above = float_bits((&high.x)[k] - (&v.x)[k]) >> 31;

                code |= (below | above << 1) << (k * 8);
            }
            VEC(to + i * 16) = v;
            W(to + i * 16 + 0xC) = code;
        }
        *scrap = (float_bits(high.x - VEC(to).x) >> 31) << 1;
        from += 0x10;
        to += 0x20;
        bytes -= 0x10;
    } while (bytes > 0);
}

/* Whether the sphere at `point` (relative to the object) touches the triangle of the face word
 * `face`, one of its three corner indices a byte and its flags above them. */
static s32 touches_face(u32 face, u32 flags, Vec point, f32 reach, u32 *scrap) {
    u32 a = CORNERS + (face & 0xFF) * 16;
    u32 b = CORNERS + (face >> 8 & 0xFF) * 16;
    u32 c = CORNERS + (face >> 16 & 0xFF) * 16;
    u32 kind = face >> 24;
    Vec origin, e1, e2, d, n, on, from, edge, near, first, second, third, off;
    f32 height, q, t;
    u32 wanted;

    *scrap = W(b + 0xC);
    if ((s32)(W(a + 0xC) & W(b + 0xC) & W(c + 0xC)) > 0) {
        return 0;
    }
    if ((flags & 0x80 & kind) != 0) {
        return 0;
    }
    origin = VEC(a);
    e1 = difference(VEC(b), origin);
    e2 = difference(VEC(c), origin);
    d = difference(point, origin);
    wanted = ((flags >> 8) ^ kind) & 0x1F;
    *scrap = wanted;
    n = cross(e2, e1);
    if ((flags & 0x20) != 0 && wanted == 0) {
        return 0;
    }
    height = dot(d, n);
    q = height / dot(n, n);
    *scrap = 0;
    if ((flags & 0x10) == 0 && negative(height)) {
        return 0;
    }
    off.x = n.x * q;
    off.y = n.y * q;
    off.z = n.z * q;
    on.x = d.x + (0.0f - n.x) * q;
    on.y = d.y + (0.0f - n.y) * q;
    on.z = d.z + (0.0f - n.z) * q;
    first = cross(on, e1);
    second = cross(e2, on);
    third = cross(difference(on, e1), difference(e2, e1));
    if (negative(reach - dot(off, off))) {
        return 0;
    }
    first.x = first.x * n.x;
    second.x = second.x * n.x;
    third.x = third.x * n.x;
    *scrap = float_bits(first.x);

    from.x = from.y = from.z = 0.0f;
    if (negative(first.y * n.y + first.x + 1.0f * (first.z * n.z))) {
        edge = e1;
    } else if (negative(second.y * n.y + second.x + 1.0f * (second.z * n.z))) {
        from = e2;
        edge.x = edge.y = edge.z = 0.0f;
    } else if (negative(third.y * n.y + third.x + 1.0f * (third.z * n.z))) {
        from = e1;
        edge = e2;
    } else {
        return 1;
    }
    near = difference(on, from);
    edge = difference(edge, from);
    t = along_segment(near, edge);
    near.x = from.x + edge.x * t;
    near.y = from.y + edge.y * t;
    near.z = from.z + edge.z * t;
    off = difference(near, difference(point, origin));
    return !negative(reach - dot(off, off));
}

/* Whether the sphere touches the sphere or capsule `part`. */
static s32 touches_part(u32 part, u32 joints, const Vec *row, Vec origin, f32 scale, Vec point,
                        f32 radius, f32 reach) {
    Vec body, axis, rel, out;
    f32 wide, d, inverse, near;
    s32 type = (s8)B(part);

    if (type == 1) {
        body = placed(row, origin, 1.0f, sized(VEC(part + 0x10), scale));
    } else if (type == 2) {
        Vec offset = VEC(part + 0x10);

        body = VEC(joints + W(part + 4) * 16);
        body.w = VEC(part).w;
        body.x = body.x + offset.x;
        body.y = body.y + offset.y;
        body.z = body.z + offset.z;
        body = placed(row, origin, 1.0f, sized(body, scale));
    } else {
        if (type == 3) {
            f32 height;

            body = sized(VEC(part + 0x10), scale);
            height = VEC(part).y * scale;
            body = placed(row, origin, 1.0f, body);
            axis.x = row[2].x * height;
            axis.y = row[2].y * height;
            axis.z = row[2].z * height;
            wide = body.w;
        } else {
            Vec a = VEC(joints + (s16)H(part + 4) * 16);
            Vec b = VEC(joints + (s16)H(part + 6) * 16);

            wide = VEC(part).w * scale;
            a.x = a.x * scale;
            a.y = a.y * scale;
            a.z = a.z * scale;
            b.x = b.x * scale;
            b.y = b.y * scale;
            b.z = b.z * scale;
            body = placed(row, origin, 1.0f, a);
            axis = difference(placed(row, origin, 1.0f, b), body);
        }
        rel = difference(point, body);
        d = along_segment(rel, axis);
        body.x = body.x + axis.x * d;
        body.y = body.y + axis.y * d;
        body.z = body.z + axis.z * d;
        body.w = wide;
    }

    out = difference(body, point);
    wide = radius + body.w;
    d = dot(out, out);
    if (negative(wide * wide - d)) {
        return 0;
    }
    /* The point of the part's surface towards the sphere, or its centre. */
    d = __builtin_sqrtf(d);
    inverse = 1.0f / d;
    near = d < body.w ? d : body.w;
    rel = difference(point, body);
    body.x = body.x + rel.x * inverse * near;
    body.y = body.y + rel.y * inverse * near;
    body.z = body.z + rel.z * inverse * near;
    out = difference(body, point);
    return !negative(reach - dot(out, out));
}

/* The damage records of the objects listed that take damage. */
static void give_damage(u32 end, u32 damage) {
    u32 at = HITS;
    u32 next = NEXT_RECORD;
    Quad first = QUAD(damage), second = QUAD(damage + 0x10);
    u64 third = D(damage + 0x20);

    while (at != end) {
        u32 object = W(at);
        u32 record = RECORDS + (next << 6);
        u32 old = 0, flags;
        s32 held;

        at += 4;
        if ((H(object + 0x34) & 0x4000) == 0) {
            continue;
        }
        held = (s8)B(object + 0xA8);
        flags = W(damage + 0x14);
        if (held >= 0) {
            u32 had = RECORDS + (held << 6);

            if (W(had + 0x38) == object) {
                s32 spare = (s32)W(had + 0x2C) - (s32)W(damage + 0x1C);

                old = W(had + 0x24);
                if (spare >= 0) {
                    W(had + 0x24) = old | W(damage + 0x14);
                    continue;
                }
            }
        }
        VEC(record).x = 0.0f;
        VEC(record).y = 0.0f;
        VEC(record).z = 0.0f;
        VEC(record).w = 1.0f;
        QUAD(record + 0x10) = first;
        QUAD(record + 0x20) = second;
        D(record + 0x30) = third;
        W(record + 0x24) = flags | old;
        W(record + 0x38) = object;
        B(object + 0xA8) = (u8)next;
        next = (next + 1) & 0x3F;
    }
    NEXT_RECORD = next;
}

/* `flags`: 4 the smaller joint set and the other parts, 0x10 both sides of a face, 0x20 leave out
 * the faces of kind `flags >> 8`, 0x80 leave out faces so marked. Returns how many objects the
 * sphere at `point` touches, leaving out `ignore`; `damage`, if any, is the record to give them. */
s32 func_003D50B8(Vec *point, u32 flags, u32 ignore, u32 damage, f32 radius) {
    Vec centre = VEC(point), low, high;
    f32 reach, wide;
    u32 joints = JOINTS;
    u32 scrap = GRID;
    u32 hits = HITS;
    u32 run, base;
    s32 stamp = (s32)STAMP;

    if (stamp < 0) {
        return 0;
    }
    low.x = centre.x - radius;
    low.y = centre.y - radius;
    low.z = centre.z - radius;
    high.x = centre.x + radius;
    high.y = centre.y + radius;
    high.z = centre.z + radius;
    stamp += 1;
    STAMP = stamp;
    if (negative(low.x) || negative(low.y) || negative(low.z)) {
        return 0;
    }
    if ((s32)float_bits(radius) <= 0) {
        return 0;
    }
    if (!negative(high.x - 1024.0f) || !negative(high.y - 1024.0f) || !negative(high.z - 1024.0f)) {
        return 0;
    }
    centre.x = centre.x * 1024.0f;
    centre.y = centre.y * 1024.0f;
    centre.z = centre.z * 1024.0f;
    wide = radius * 1024.0f;
    reach = wide * wide;

    base = OBJECTS;
    list_cells((u32)(s32)low.x >> 4, (u32)(s32)low.y >> 4, (u32)(s32)high.x >> 4, (u32)(s32)high.y >> 4);

    for (run = RUNS; W(run) != 0; run += 8) {
        u32 at;

        for (at = W(run); at != W(run + 4); at += 2) {
            u32 object = base + (H(at) << 8);
            Vec bound = VEC(object), away, origin, row[3], sized_row[3];
            u32 shape, part;
            s32 count, mask, hit = 0;
            u32 parts_mask, wanted;
            s32 tags;
            f32 sum, scale;

            if (object == ignore) {
                continue;
            }
            away = difference(bound, centre);
            sum = wide + bound.w;
            shape = W(object + 0x98);
            sum = away.x * away.x - sum * sum + away.y * away.y + 1.0f * (away.z * away.z);
            if ((s32)W(object + 0xA0) == stamp || shape == 0 || (s32)float_bits(sum) > 0) {
                continue;
            }
            count = H(shape + ((flags & 4) == 0) * 2);
            W(object + 0xA0) = stamp;
            if (count != 0) {
                joints = joints_of(object, count, scrap);
            }

            origin = VEC(object + 0x10);
            row[0] = VEC(object + 0xC0);
            row[1] = VEC(object + 0xD0);
            row[2] = VEC(object + 0xE0);
            {
                union {
                    u32 u;
                    f32 f;
                } bits;

                bits.u = W(object + 0x2C);
                scale = bits.f;
            }
            mask = (s32)W(object + 0x9C);
            origin.x = origin.x * 1024.0f;
            origin.y = origin.y * 1024.0f;
            origin.z = origin.z * 1024.0f;

            if (W(shape + 0xC) != 0 && mask >= 0) {
                s32 bytes = (s32)W(shape + 0xC);
                u32 corners, face, end;
                Vec rel, from, to;
                s32 i;

                for (i = 0; i < 3; i++) {
                    sized_row[i].x = row[i].x * scale;
                    sized_row[i].y = row[i].y * scale;
                    sized_row[i].z = row[i].z * scale;
                }
                rel = difference(centre, origin);
                from.x = rel.x - wide;
                from.y = rel.y - wide;
                from.z = rel.z - wide;
                to.x = rel.x + wide;
                to.y = rel.y + wide;
                to.z = rel.z + wide;
                corners = shape + W(shape + 4) + 0x10;
                place_corners(corners, bytes, sized_row, from, to, &scrap);
                face = corners + W(shape + 0xC);
                end = face + W(shape + 8);
                for (; face != end; face += 4) {
                    if (touches_face(W(face), flags, rel, reach, &scrap)) {
                        hit = 1;
                        break;
                    }
                }
            }

            if (!hit && W(shape + 4) != 0) {
                parts_mask = (u32)mask;
                wanted = ((flags & 4) == 0) + 1;
                tags = 0;
                part = shape + 0x10;
                while (tags >= 0) {
                    u32 off = parts_mask & 1;
                    u32 now = part;

                    parts_mask >>= 1;
                    tags = (s16)H(now + 2);
                    part += 0x20;
                    if (off == 0 && (wanted & (u32)tags) != 0 &&
                        touches_part(now, joints, row, origin, scale, centre, wide, reach)) {
                        hit = 1;
                        break;
                    }
                }
            }

            if (hit) {
                W(hits) = object;
                hits += 4;
            }
        }
    }

    W(hits) = 0;
    FIRST_HIT = W(HITS);
    VEC(HIT_OFFSET).x = 0.0f;
    VEC(HIT_OFFSET).y = 0.0f;
    VEC(HIT_OFFSET).z = 0.0f;
    VEC(HIT_OFFSET).w = 1.0f;
    HIT_PART = 0x3F;
    if (damage != 0 && hits != HITS) {
        give_damage(hits, damage);
    }
    return (s32)((hits - HITS) >> 2);
}
