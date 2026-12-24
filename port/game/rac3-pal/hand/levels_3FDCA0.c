/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The hand-written VU0 routines of src/levels/shared/L01_003FDCA0.c, in C: a sphere against a list
 * of mesh groups (collecting or keeping the triangles it touches) and sweeps against triangles. */
#include "common.h"

extern u8 *D_L01_001DFC00; /* the mesh list of func_L01_003FDCA0 */
extern u8 *D_L01_001DFC04; /* the mesh list of func_L01_003FE1D8 */
extern u8 *D_L01_001DFC08; /* the collected triangles, 0x40 bytes each */
extern u8 D_L01_001EAA00[];

/* The disc stores the caller's VU0 w lanes of vf25-vf29 in the results' w fields. The C keeps those
 * five words itself: the collision routines only write the lane of vf26. */
static f32 *vf_w(void) {
    static f32 w[5];

    return w;
}
#define VF_W(n) (vf_w()[(n) - 25])

typedef struct {
    f32 x, y, z, w;
} __attribute__((aligned(16))) Vec;

/* A collected triangle: corners and normal; w of a holds the face's kind, w of n the normal's
 * squared length. */
typedef struct {
    Vec a, b, c, n;
} Tri;

/* A mesh group, one entry of a list's table; its first four halfwords are its sphere. */
typedef struct {
    u8 pad0[8];
    u8 faces;
    u8 pad9;
    u16 verts;
    u8 *data;
} Group;

/* A transformed vertex in the scratchpad: position and the box sides it lies outside. */
typedef struct {
    f32 x, y, z;
    u32 out;
} __attribute__((aligned(16))) Vert;

typedef union {
    f32 f;
    s32 i;
} Bits;

#define CANDIDATES ((u32 *)0x70000000)
#define VERTS ((Vert *)0x70002000)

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

/* The dot product, y + x first. */
static f32 dot_yx(Vec a, Vec b) {
    Vec p = vmul(a, b);
    f32 sum = p.y + p.x;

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

/* |v| with the most negative word saturated. */
static s32 sat_abs(s32 v) {
    if (v == (s32)0x80000000) {
        return 0x7FFFFFFF;
    }
    return v < 0 ? -v : v;
}

/* The squared value of the low halfword of d >> 1. */
static u32 half_square(s32 d) {
    s32 h = (s16)(d >> 1);

    return (u32)(h * h);
}

/* Lists in the scratchpad the list's entries whose sphere touches the sphere p (in 1/64 units,
 * radius in -p[3]); returns how many. */
static s32 cull(u8 *list, const s32 *p) {
    s32 count = *(s32 *)list;
    u16 *h = (u16 *)(list + 0x10);
    s32 n = 0;

    while (count > 0) {
        s32 d[4];
        s32 i;

        for (i = 0; i < 4; i++) {
            d[i] = (s32)((u32)h[i] - (u32)p[i]);
        }
        h += 8;
        count--;
        if (sat_abs(d[3]) - sat_abs(d[0]) < 0 || sat_abs(d[3]) - sat_abs(d[1]) < 0 ||
            sat_abs(d[3]) - sat_abs(d[2]) < 0) {
            continue;
        }
        CANDIDATES[n & 0x3FF] = (u32)(h - 8);
        if ((s32)(half_square(d[3]) - half_square(d[0]) - half_square(d[1]) - half_square(d[2])) >= 0) {
            n++;
        }
    }
    return n & 0x3FF;
}

/* Moves a group's vertices into the scratchpad and marks the box sides each lies outside; returns
 * the last vertex's fourth halfword. */
static u32 load_verts(const Group *g, const u16 *lo, const u16 *hi) {
    u16 *src = (u16 *)g->data;
    Vert *dst = VERTS;
    s32 left = g->verts;
    u32 last = 0;

    do {
        u16 v[8];
        s32 i, k;

        for (i = 0; i < 8; i++) {
            v[i] = src[i];
        }
        for (k = 0; k < 2; k++) {
            u16 *q = v + 4 * k;
            u32 out = 0;

            for (i = 0; i < 3; i++) {
                if ((s16)(q[i] - lo[i]) < 0) {
                    out |= 1 << (8 * i);
                }
                if ((s16)(hi[i] - q[i]) < 0) {
                    out |= 2 << (8 * i);
                }
            }
            dst[k].x = (f32)(s32)q[0];
            dst[k].y = (f32)(s32)q[1];
            dst[k].z = (f32)(s32)q[2];
            dst[k].out = out;
        }
        last = v[7];
        src += 8;
        dst += 2;
        left -= 2;
    } while (left > 0);
    return last;
}

/* The sphere (pos, radius) against a list: with `out`, writes the touched triangles downwards from
 * it and returns their count; without, keeps the nearest in the collision globals and returns 1. */
static s32 collide(f32 *pos, u8 *out, f32 radius, u8 *list) {
    Vec center, lo, hi, v0, e1, e2, rel, n, hit;
    Vec best_hit, best_n, best_a, best_b, best_c;
    s32 p[4];
    u16 lo16[3], hi16[3];
    f32 r64, near_w, best2, last_w;
    u8 *o = out;
    s32 found = 0;
    u32 *cand, *end;
    Vec one64;

    if (list == 0) {
        return 0;
    }
    r64 = radius * 64.0f;
    center.x = pos[0] * 64.0f;
    center.y = pos[1] * 64.0f;
    center.z = pos[2] * 64.0f;
    center.w = (0.0f - 1.0f * radius) * 64.0f;
    lo.x = center.x - r64;
    lo.y = center.y - r64;
    lo.z = center.z - r64;
    hi.x = center.x + r64;
    hi.y = center.y + r64;
    hi.z = center.z + r64;
    near_w = 1.0f * float_of(0x3F7FDF3Bu);
    best2 = r64 * r64;
    p[0] = (s32)center.x;
    p[1] = (s32)center.y;
    p[2] = (s32)center.z;
    p[3] = (s32)center.w;
    end = CANDIDATES + cull(list, p);
    best_hit = best_n = best_a = best_b = best_c = center;
    last_w = 0.0f;

    for (cand = CANDIDATES; cand != end; cand++) {
        Group *g = (Group *)*cand;
        u8 *face, *face_end;
        u32 word;

        lo16[0] = (u16)(s32)lo.x;
        lo16[1] = (u16)(s32)lo.y;
        lo16[2] = (u16)(s32)lo.z;
        hi16[0] = (u16)(s32)hi.x;
        hi16[1] = (u16)(s32)hi.y;
        hi16[2] = (u16)(s32)hi.z;
        last_w = float_of(load_verts(g, lo16, hi16));
        face = g->data + g->verts * 8;
        face_end = face + g->faces * 4;
        word = *(u32 *)face;
        while (face != face_end) {
            Vert *a = &VERTS[word & 0xFF];
            Vert *b = &VERTS[(word >> 8) & 0xFF];
            Vert *c = &VERTS[(word >> 16) & 0xFF];
            u32 kind = word >> 24;
            Vec ab, to_hit, edge, from, d;
            f32 q, plane, dist2, t;

            face += 4;
            word = *(u32 *)face;
            if ((s32)(a->out & b->out & c->out) > 0) {
                continue;
            }
            v0 = *(Vec *)a;
            e1 = vsub(*(Vec *)b, v0);
            e2 = vsub(*(Vec *)c, v0);
            last_w = float_of(b->out);
            rel = vsub(center, v0);
            n = vcross(e2, e1);
            plane = dot(rel, n);
            q = plane / dot(n, n);
            if (bits(plane) < 0) {
                continue;
            }
            d.x = 0.0f - n.x;
            d.y = 0.0f - n.y;
            d.z = 0.0f - n.z;
            d.w = 0.0f;
            {
                Vec zero = {0.0f, 0.0f, 0.0f, 0.0f};

                hit = vmadd(vadd(rel, zero), d, q);
                to_hit = vscale(n, q);
                dist2 = dot(to_hit, to_hit);
                ab = vsub(e2, e1);
                edge = vsub(hit, e1);
                from = vcross(e2, hit);
                edge = vcross(edge, ab);
                to_hit = vcross(hit, e1);
                if (bits(best2 - dist2) < 0) {
                    continue;
                }
                to_hit = vmul(to_hit, n);
                from = vmul(from, n);
                edge = vmul(edge, n);
                {
                    f32 s0 = to_hit.y + to_hit.x;
                    f32 s1 = from.y + from.x;
                    f32 s2 = edge.y + edge.x;
                    Vec start, along;

                    s0 = s0 + 1.0f * to_hit.z;
                    s1 = s1 + 1.0f * from.z;
                    s2 = s2 + 1.0f * edge.z;
                    if (bits(s0) >= 0 && bits(s1) >= 0 && bits(s2) >= 0) {
                        goto accept;
                    }
                    if (bits(s0) < 0) {
                        start = vadd(zero, zero);
                        along = vadd(e1, zero);
                    } else if (bits(s1) < 0) {
                        start = vadd(e2, zero);
                        along = vadd(zero, zero);
                    } else {
                        start = vadd(e1, zero);
                        along = vadd(e2, zero);
                    }
                    along = vsub(along, start);
                    t = dot(vsub(hit, start), along) / dot(along, along);
                    t = vmin(vmax(0.0f + t, 0.0f), 1.0f);
                    hit = vmadd(vadd(start, zero), along, t);
                    {
                        Vec gap = vsub(center, v0);

                        gap = vsub(hit, gap);
                        dist2 = dot(gap, gap);
                        if (bits(best2 - dist2) < 0) {
                            continue;
                        }
                    }
                }
            }
        accept:
            found = kind + 0x1000;
            best2 = dist2 * near_w;
            best_n = vadd(n, (Vec){0.0f, 0.0f, 0.0f, 0.0f});
            best_hit = vadd(hit, v0);
            best_a = vadd((Vec){0.0f, 0.0f, 0.0f, 0.0f}, v0);
            best_b = vadd(e1, v0);
            best_c = vadd(e2, v0);
            if (out != 0) {
                Vec sq, va, vb, vc, vn;
                f32 len2;

                sq = vmul(best_n, best_n);
                best2 = r64 * r64;
                if (o == out - 0x1000) {
                    continue;
                }
                len2 = sq.x + sq.y;
                o -= 0x40;
                len2 = len2 + 1.0f * sq.z;
                va = vscale(best_a, float_of(0x3C800000u));
                vb = vscale(best_b, float_of(0x3C800000u));
                vc = vscale(best_c, float_of(0x3C800000u));
                vn = best_n;
                VF_W(26) = 1.0f * len2;
                vn.w = VF_W(26);
                vc.w = float_of(c->out);
                ((Tri *)o)->a = va;
                ((Tri *)o)->b = vb;
                ((Tri *)o)->c = vc;
                ((Tri *)o)->n = vn;
                *(u32 *)(o + 0xC) = found;
                *(u32 *)(o + 0x1C) = 0;
            }
        }
    }

    if (out != 0) {
        return (u32)(out - o) >> 6;
    }
    if (found == 0) {
        return 0;
    }
    {
        f32 q = over_root(r64, best2);
        f32 k = float_of(0x3C800000u);
        Vec push = vsub(center, best_hit);
        Vec *g = (Vec *)D_L01_001EAA00;

        best_hit = vscale(best_hit, k);
        best_a = vscale(best_a, k);
        best_b = vscale(best_b, k);
        best_c = vscale(best_c, k);
        best_hit.w = VF_W(25);
        best_n.w = VF_W(26);
        best_a.w = VF_W(27);
        best_b.w = VF_W(28);
        best_c.w = VF_W(29);
        g[2] = best_hit;
        g[4] = best_n;
        g[5] = best_a;
        g[6] = best_b;
        g[7] = best_c;
        *(u32 *)(D_L01_001EAA00 + 0x18) = 0;
        *(u32 *)(D_L01_001EAA00 + 0x1C) = found;
        push = vscale(push, q);
        push = vscale(push, k);
        push = vadd(push, best_hit);
        push.w = last_w;
        g[3] = push;
    }
    return 1;
}

/* The sphere against the first mesh list. */
s32 func_L01_003FDCA0(f32 *pos, u8 *out, f32 radius) {
    return collide(pos, out, radius, D_L01_001DFC00);
}

/* The sphere against the second mesh list. */
s32 func_L01_003FE1D8(f32 *pos, u8 *out, f32 radius) {
    return collide(pos, out, radius, D_L01_001DFC04);
}

/* The nearest crossing so far of a segment through triangles, from the front. */
typedef struct {
    f32 t;
    Vec hit, n, a, b, c;
    u8 *tri;
} Cross;

/* Tests the segment from..to (dir = to - from) against the triangle v0, v0+e1, v0+e2. */
static void cross_tri(Cross *best, u8 *tri, Vec from, Vec to, Vec dir, Vec v0, Vec e1, Vec e2, Vec n) {
    Vec zero = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec hit, a, b, c;
    f32 da = dot(vsub(v0, from), n);
    f32 db = dot(vsub(v0, to), n);
    f32 t = da / dot(dir, n);

    if (bits(da) >= 0 || bits(db) <= 0) {
        return;
    }
    hit = vmadd(vscale(vsub(from, v0), 1.0f), dir, t);
    a = vcross(hit, e1);
    b = vcross(e2, hit);
    c = vcross(vsub(hit, e1), vsub(e2, e1));
    a = vmul(a, n);
    b = vmul(b, n);
    c = vmul(c, n);
    {
        f32 s0 = a.x + a.y, s1 = b.x + b.y, s2 = c.x + c.y;

        s0 = s0 + 1.0f * a.z;
        s1 = s1 + 1.0f * b.z;
        s2 = s2 + 1.0f * c.z;
        if (bits(s0) < 0 || bits(s1) < 0 || bits(s2) < 0 || bits(best->t - t) <= 0) {
            return;
        }
    }
    best->t = 0.0f + t;
    best->hit = vadd(hit, v0);
    best->n = vadd(n, zero);
    best->a = vadd(zero, v0);
    best->b = vadd(e1, v0);
    best->c = vadd(e2, v0);
    best->tri = tri;
}

/* Writes a crossing to the collision globals; returns 0 when there is none. */
static s32 keep_cross(Cross *best, u32 face) {
    Vec *g = (Vec *)D_L01_001EAA00;

    if (best->tri == 0) {
        return 0;
    }
    best->hit.w = VF_W(25);
    best->n.w = VF_W(26);
    best->a.w = VF_W(27);
    best->b.w = VF_W(28);
    best->c.w = VF_W(29);
    g[2] = best->hit;
    g[4] = best->n;
    g[5] = best->a;
    g[6] = best->b;
    g[7] = best->c;
    *(u32 *)(D_L01_001EAA00 + 0x18) = face;
    *(u32 *)(D_L01_001EAA00 + 0x1C) = (u32)best->tri;
    return 1;
}

/* The first of `count` collected triangles the segment from..to crosses from the front. */
s32 func_L01_003FE1E8(Vec *from, Vec *to, s32 count) {
    Tri *tri = (Tri *)D_L01_001DFC08;
    Tri *end = (Tri *)((u8 *)tri + (count << 6));
    Vec a = *from, b = *to, dir = vsub(b, a);
    Cross best;

    best.t = 0.0f + 1.0f;
    best.tri = 0;
    for (; tri != end; tri++) {
        cross_tri(&best, (u8 *)tri, a, b, dir, tri->a, vsub(tri->b, tri->a), vsub(tri->c, tri->a), tri->n);
    }
    return keep_cross(&best, 0);
}

/* The same with each triangle moved out along its normal by `radius`. */
s32 func_L01_003FE378(Vec *from, Vec *to, f32 radius, s32 count) {
    Tri *tri = (Tri *)D_L01_001DFC08;
    Tri *end = (Tri *)((u8 *)tri + (count << 6));
    Vec a = *from, b = *to, dir = vsub(b, a);
    u32 face = 0;
    Cross best;

    best.t = 0.0f + 1.0f;
    best.tri = 0;
    for (; tri != end; tri++) {
        Vec n = tri->n;
        f32 q = over_root(radius, n.w);
        Vec zero = {0.0f, 0.0f, 0.0f, 0.0f};
        Vec v0;
        u8 *before;

        if (bits(dot(dir, n)) >= 0 || bits(n.w) == 0) {
            continue;
        }
        v0 = vmadd(vadd(tri->a, zero), n, q);
        before = best.tri;
        cross_tri(&best, (u8 *)tri, a, b, dir, v0, vsub(tri->b, tri->a), vsub(tri->c, tri->a), n);
        if (best.tri != before) {
            face = *(u32 *)((u8 *)tri + 0x1C);
        }
    }
    return keep_cross(&best, face);
}

/* Sweeps a sphere of `radius` from..to against one collected triangle, up to fraction `limit`;
 * on a touch keeps the centre there and the offset from the contact, and returns 1. */
s32 func_L01_003FE540(Vec *from, Vec *to, f32 radius, f32 limit, Tri *tri) {
    Vec *pad = (Vec *)0x70000000;
    Vec p = *from, q = *to, d, n, pt, c_hit, c_off;
    Vec zero = {0.0f, 0.0f, 0.0f, 0.0f};
    f32 rw, rr, neg_rr, best_t = limit;
    s32 found = 0;
    Vec *edge = pad, *end;

    n = tri->n;
    VF_W(26) = n.w;
    rw = 1.0f * radius;
    rr = radius * radius;
    neg_rr = 0.0f - rr;
    d = vsub(q, p);
    c_hit = c_off = zero;

    if (bits(n.w) != 0) {
        Vec v0 = tri->a, v1 = tri->b, v2 = tri->c;
        f32 facing = dot(d, n);

        pad[0] = v0;
        pad[1] = v1;
        pad[2] = v1;
        pad[3] = v2;
        pad[4] = v2;
        pad[5] = v0;
        if (bits(facing) >= 0) {
            return 0;
        }
        end = pad + 6;
    } else if (*(u64 *)&tri->b != 0) {
        Vec v0 = tri->a, v1 = tri->b;

        rw = rw + v0.w;
        pad[0] = v0;
        pad[1] = v1;
        rr = (0.0f + rw) * (0.0f + rw);
        neg_rr = 0.0f - rr;
        end = pad + 2;
    } else {
        pt = tri->a;
        pt.w = pt.w + rw;
        end = pad;
        goto sweep;
    }

    for (;;) {
        Vec a, b, e, ed, de, ua, ub, pa, ap, on_edge, on_ray, gap, m;
        f32 len2, s, u, dist2, cosine, k, t, denom, along, side;

        if (edge == end) {
            break;
        }
        a = edge[0];
        b = edge[1];
        edge += 2;
        e = vsub(b, a);
        ed = vcross(e, d);
        de = vcross(d, e);
        ua = vcross(d, ed);
        ub = vcross(e, de);
        pa = vsub(p, a);
        ap = vsub(a, p);
        len2 = dot(ed, ed);
        s = dot(ua, pa) / len2;
        on_edge = vmadd(vadd(a, zero), e, s);
        u = dot(ub, ap) / len2;
        on_ray = vmadd(vadd(p, zero), d, u);
        along = dot(e, e);
        side = dot(d, d);
        gap = vsub(on_ray, on_edge);
        gap = vmul(gap, gap);
        dist2 = neg_rr + gap.x;
        dist2 = dist2 + 1.0f * gap.y;
        dist2 = dist2 + 1.0f * gap.z;
        if (bits(dist2) >= 0) {
            continue;
        }
        dist2 = 0.0f - dist2;
        ua = vscale(e, over_root(float_of(0x3F800000u), along));
        ub = vscale(d, over_root(float_of(0x3F800000u), side));
        cosine = dot(ua, ub);
        cosine = cosine * cosine;
        cosine = 1.0f - cosine;
        k = vmax(0.0f + dist2 / cosine, 0.0f);
        on_edge = vsub(on_ray, vscale(ub, root(k)));
        if (bits(dot(vsub(on_edge, p), d)) < 0) {
            on_edge = p;
        }
        m = vsub(on_edge, a);
        t = dot(m, e) / dot(e, e);
        t = vmin(vmax(0.0f + t, 0.0f), 1.0f);
        pt = vadd(a, vscale(e, t));
        pt.w = rw + 0.0f;

    sweep:
        {
            Vec dd, cp, near;
            f32 dd2, cd, cc, ww, rest, two_b, c_term, disc;

            dd = vsub(q, p);
            cp = vsub(pt, p);
            dd2 = dot(dd, dd);
            cd = dot(cp, dd);
            cc = dot(cp, cp);
            ww = pt.w * pt.w;
            t = vmin(vmax(0.0f + cd / dd2, 0.0f), 1.0f);
            near = vsub(vmadd(vadd(p, zero), dd, t), pt);
            near = vmul(near, near);
            rest = near.x - ww;
            rest = rest + 1.0f * near.y;
            rest = rest + 1.0f * near.z;
            if (bits(rest) > 0) {
                continue;
            }
            two_b = cd + cd;
            c_term = cc - ww;
            disc = two_b * two_b - 4.0f * dd2 * c_term;
            disc = vmax(disc, 0.0f);
            two_b = (0.0f - two_b) + root(disc);
            denom = dd2 + dd2;
            t = 0.0f - two_b / denom;
            t = vmin(vmax(t, 0.0f), 1.0f);
            near = vmadd(vadd(p, zero), dd, t);
            if (bits(best_t - t) <= 0) {
                continue;
            }
            best_t = 0.0f + t;
            c_hit = vadd(zero, near);
            c_off = vadd(zero, vsub(near, pt));
            found = 1;
        }
    }

    if (found == 0) {
        return 0;
    }
    {
        u32 kind = *(u32 *)((u8 *)tri + 0xC);
        u32 face = *(u32 *)((u8 *)tri + 0x1C);
        Vec *g = (Vec *)D_L01_001EAA00;

        c_hit.w = VF_W(25);
        c_off.w = VF_W(26);
        g[2] = c_hit;
        g[4] = c_off;
        *(u32 *)(D_L01_001EAA00 + 0x18) = face;
        *(u32 *)(D_L01_001EAA00 + 0x1C) = kind;
    }
    return 1;
}
