/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sky shell drawing: hand-written VU0 assembly (ASM_FUNC in src/boot_elf/text/3CEB38.c), in C.
 * On the disc the setup routine leaves the matrix, screen scale and packet headers in VU0's registers,
 * which the transform and the two packet writers read; here they are a struct shared by this file. */
#include "common.h"
#include "vu0.h"

extern u8 D_002223C0[]; /* view matrix */
extern u8 D_001DA610[]; /* projection matrix */
extern u8 D_00225900[];
extern u8 D_001D9260[]; /* the packet's four header quadwords */
extern u8 *D_001DA050;  /* the end of the packet being built */
extern u8 *D_001DA5F0;  /* the sky being drawn */
extern u32 D_001D4BB0;  /* next free texture memory */
extern s32 D_001D9BFC;  /* queued texture uploads */
extern u8 D_00225C00[];

typedef union {
    u64 d[2];
    u32 w[4];
    s32 i[4];
    s16 h[8];
    vu0_v4 v;
} Quad;

typedef struct {
    Quad at;  /* sphere: centre and radius */
    u8 pad[0x10];
} SkyEntry;

/* What the disc keeps in VU0's registers between these routines. */
typedef struct {
    vu0_v4 view[4];       /* view-projection matrix (vf20-23) */
    vu0_v4 scale, offset; /* screen scale and offset (vf26, vf27) */
    vu0_v4 head[4];       /* packet header quadwords (vf28-31) */
    Quad tex;             /* the current texture register value (vf24) */
} SkyRegs;

static SkyRegs *sky_regs(void) {
    static SkyRegs regs;

    return &regs;
}

#define Q(p) (*(Quad *)((u32)(p) & ~15))

/* a x + b y + c z + d w, all four components. */
static vu0_v4 combine4(vu0_v4 a, vu0_v4 b, vu0_v4 c, vu0_v4 d, vu0_v4 s) {
    vu0_v4 r;

    r.x = a.x * s.x + b.x * s.y + c.x * s.z + d.x * s.w;
    r.y = a.y * s.x + b.y * s.y + c.y * s.z + d.y * s.w;
    r.z = a.z * s.x + b.z * s.y + c.z * s.z + d.z * s.w;
    r.w = a.w * s.x + b.w * s.y + c.w * s.z + d.w * s.w;

    return r;
}

/* Loads the drawing state: the view-projection matrix, the screen scale and offset, the packet headers,
 * and no current texture. */
void func_003CEB38(void) {
    SkyRegs *regs = sky_regs();
    vu0_v4 m[4];
    vu0_v4 aspect;
    s32 i;

    for (i = 0; i < 4; i++) m[i] = Q(D_002223C0 + 0x100 + i * 16).v;
    for (i = 0; i < 4; i++) regs->view[i] = combine4(m[0], m[1], m[2], m[3], Q(D_001DA610 + i * 16).v);
    aspect = Q(D_00225900 + 0x1D0).v;
    regs->scale = Q(D_00225900 + 0x190).v;
    regs->offset = Q(D_00225900 + 0x1A0).v;
    regs->scale.x = regs->scale.x * aspect.x;
    regs->scale.y = regs->scale.y * aspect.y;
    for (i = 0; i < 4; i++) regs->head[i] = Q(D_001D9260 + i * 16).v;
    regs->tex.d[0] = 0;
}

/* The VU's clip judgment of x, y and z against |w| (bits +x -x +y -y +z -z). */
static s32 clip_flags(vu0_v4 p) {
    f32 w = fabs_asm(p.w);
    s32 f = 0;

    if (p.x > w) f |= 1;
    if (p.x < -w) f |= 2;
    if (p.y > w) f |= 4;
    if (p.y < -w) f |= 8;
    if (p.z > w) f |= 16;
    if (p.z < -w) f |= 32;

    return f;
}

/* A float as the VU's integer with four fraction bits. */
static s32 ftoi4(f32 x) {
    union {
        f32 f;
        s32 i;
    } u;

    u.f = cvtws_asm(x * 16.0f);

    return u.i;
}

/* Transforms packed 16-bit vertices (x, y, z, w) to screen quadwords whose w keeps the vertex's w and,
 * in the top byte, its clip flags. Returns the flags all the vertices share (bit 4 left out). */
s32 func_003CEBE0(u8 *src, u8 *dst, s32 count) {
    SkyRegs *regs = sky_regs();
    Quad *out = (Quad *)((u32)dst & ~15);
    s32 all = 0x2F;
    s16 *in = (s16 *)src;
    s16 next[4];
    vu0_v4 clip, screen;
    Quad store;
    f32 q;
    s32 flags, w, k;
    vu0_v4 v;

    for (k = 0; k < 4; k++) next[k] = in[k];
    v.x = (f32)next[0];
    v.y = (f32)next[1];
    v.z = (f32)next[2];
    w = next[3];
    for (k = 0; k < 4; k++) next[k] = in[4 + k];
    in += 4;
    v.w = 1.0f;
    clip = combine4(regs->view[0], regs->view[1], regs->view[2], regs->view[3], v);
    q = 1.0f / clip.w;
    flags = clip_flags(clip);

    do {
        s32 cur_w = w;
        vu0_v4 p;

        v.x = (f32)next[0];
        v.y = (f32)next[1];
        v.z = (f32)next[2];
        w = next[3];
        for (k = 0; k < 4; k++) next[k] = in[4 + k];
        in += 4;

        p.x = clip.x * q;
        p.y = clip.y * q;
        p.z = clip.z * q;
        screen.x = p.x * regs->scale.x + regs->offset.x;
        screen.y = p.y * regs->scale.y + regs->offset.y;
        screen.z = p.z * regs->scale.z + regs->offset.z;
        screen.w = 0.0f;
        count--;

        flags &= 0x2F;
        all &= flags;
        store.i[0] = ftoi4(screen.x);
        store.i[1] = ftoi4(screen.y);
        store.i[2] = ftoi4(screen.z);
        store.w[3] = ((u32)flags << 24) | (u32)cur_w;

        clip = combine4(regs->view[0], regs->view[1], regs->view[2], regs->view[3], v);
        q = 1.0f / clip.w;
        flags = clip_flags(clip);

        *out++ = store;
    } while (count > 0);

    return all;
}

/* Offsets of a triangle's three vertices in the transformed array, from its packed indices. */
static void triangle(u32 idx, u32 *o) {
    o[0] = (idx << 4) & 0xFF0;
    o[1] = (idx >> 4) & 0xFF0;
    o[2] = (idx >> 12) & 0xFF0;
}

/* A screen vertex's x and y packed as the GS's XYZ2 register takes them (the low halfwords of the
 * first two words). */
static u64 xy16(u64 xy) {
    return (u64)((u32)(xy & 0xFFFF) | ((u32)(xy >> 32) << 16));
}

/* Writes the untextured triangles of a shell to the packet, leaving out those off one side. */
void func_003CECD8(s32 count, u8 *indices, u8 *colours, u8 *verts) {
    SkyRegs *regs = sky_regs();
    u8 *p = D_001DA050;
    u32 *idx = (u32 *)indices;
    u32 cur = *idx;
    u8 *out;
    s32 n = 0;

    Q(p).v = regs->head[0];
    Q(p + 16).v = regs->head[1];
    out = p + 0x20;

    while (count > 0) {
        u32 o[3];
        u8 *v[3];
        u64 c[3], xy[3];
        u8 hit;
        s32 k;

        triangle(cur, o);
        for (k = 0; k < 3; k++) v[k] = verts + o[k];
        hit = v[0][15] & v[1][15] & v[2][15];
        count--;
        cur = *++idx;
        if (hit > 0) continue;

        for (k = 0; k < 3; k++) c[k] = *(u32 *)(colours + (o[k] >> 2));
        for (k = 0; k < 3; k++) xy[k] = *(u64 *)v[k];
        for (k = 0; k < 3; k++) {
            *(u64 *)(out + k * 16) = c[k];
            *(u64 *)(out + k * 16 + 8) = xy16(xy[k]);
        }
        out += 0x30;
        n += 3;
    }

    if (n != 0) {
        *(u16 *)p = n + 1;
        *(u16 *)(p + 12) = n + 1;
        *(u32 *)(p + 16) = n | 0x8000;
        D_001DA050 = out;
    }
}

typedef struct {
    u64 tex0;    /* 0 until the texture has a place */
    s16 data;    /* in 16-byte units */
    s16 clut;
    s16 log_w, log_h;
} SkyTexture;

typedef struct {
    u32 data;
    u16 zero;
    u16 tbp;
    u32 clut;
    u8 log_w, log_h;
    u16 cbp;
} Upload;

/* The texture register value of the sky's texture `n`, giving it room in texture memory and queuing its
 * upload the first time. */
static u64 sky_texture(u32 n, s32 *placed) {
    SkyRegs *regs = sky_regs();
    u8 *sky = D_001DA5F0;
    SkyTexture *t = (SkyTexture *)(*(u8 **)(sky + 0x10) + (n << 4));
    u64 tex0 = t->tex0;
    u8 *base;
    Upload *up;
    u32 at, cbp, tbp;
    s32 small;

    regs->tex.d[0] = tex0;
    *placed = tex0 != 0;
    if (tex0 != 0) return tex0;

    at = D_001D4BB0;
    cbp = at >> 8;
    at += 0x400;
    tbp = at >> 8;
    at += 1 << ((t->log_w + t->log_h) & 31);
    D_001D4BB0 = at;
    small = t->log_w - 6;
    if (small < 0) small = 0;
    tex0 = (u64)(s64)(s32)tbp + ((u64)(s64)(1 << (small & 31)) << 14) + ((u64)(s64)t->log_w << 26) +
           ((u64)(s64)t->log_h << 30) + ((u64)0x13 << 20) + ((u64)1 << 34) + ((u64)cbp << 37) +
           ((u64)4 << 61);
    t->tex0 = tex0;
    regs->tex.d[0] = tex0;

    base = *(u8 **)(sky + 0x14);
    up = (Upload *)(D_00225C00 + (D_001D9BFC << 4));
    D_001D9BFC++;
    {
        s32 clut = t->clut;
        s32 data = t->data;

        up->tbp = cbp;
        up->cbp = tbp;
        up->data = (u32)(base + (clut << 4));
        up->zero = 0;
        up->clut = (u32)(base + (data << 4));
    }
    up->log_w = *(u8 *)&t->log_w;
    up->log_h = *(u8 *)&t->log_h;

    return tex0;
}

/* Two 12-bit fixed-point texture coordinates as a pair of floats. */
static u64 st_floats(u32 st) {
    union {
        f32 f[2];
        u64 d;
    } u;

    u.f[0] = (f32)(st & 0xFFFF) / 4096.0f;
    u.f[1] = (f32)(st >> 16) / 4096.0f;

    return u.d;
}

/* Writes the textured triangles of a shell, setting the texture when it changes from `prev`. Returns
 * the last texture used. */
s32 func_003CEDD8(s32 count, u8 *indices, u8 *coords, u8 *verts, s32 prev) {
    SkyRegs *regs = sky_regs();
    u8 *p = D_001DA050;
    u32 *idx = (u32 *)indices;
    u32 cur = *idx;
    s64 tex = prev;
    u64 colour;
    u8 *out;
    s32 n = 0;

    Q(p).v = regs->head[0];
    Q(p + 16).v = regs->head[2];
    colour = *(u64 *)&regs->head[3];
    out = p + 0x20;

    while (count > 0) {
        u32 o[3];
        u8 *v[3];
        u32 st[3];
        u64 a[3], xy[3], reg;
        u8 hit;
        u32 t;
        s32 placed;
        u32 leak = 0;
        s32 k;

        triangle(cur, o);
        for (k = 0; k < 3; k++) v[k] = verts + o[k];
        hit = v[0][15] & v[1][15] & v[2][15];
        count--;
        t = cur >> 24;
        cur = idx[1];
        idx++;
        if (hit > 0) continue;

        reg = regs->tex.d[0];
        if ((s64)t != tex) {
            tex = t;
            reg = sky_texture(t, &placed);
            /* The disc's bug: for a texture already placed, the second vertex's pointer is left in
             * the upper half of its register and lands in the second word of its position. */
            if (placed) leak = (u32)v[1] & 0xFFFF;
        }
        *(u64 *)out = reg;
        n++;
        for (k = 0; k < 3; k++) {
            a[k] = v[k][12];
            xy[k] = *(u64 *)v[k];
        }
        for (k = 0; k < 3; k++) st[k] = *(u32 *)(coords + (o[k] >> 2));
        for (k = 0; k < 3; k++) *(u64 *)(out + 0x18 + k * 0x18) = xy16(xy[k]);
        *(u32 *)(out + 0x34) = leak;
        for (k = 0; k < 3; k++) *(u64 *)(out + 8 + k * 0x18) = (a[k] << 24) | colour;
        for (k = 0; k < 3; k++) *(u64 *)(out + 0x10 + k * 0x18) = st_floats(st[k]);
        out += 0x50;
    }

    if (n != 0) {
        u32 qwc = (u32)(out - p) >> 4;

        D_001DA050 = out;
        *(u32 *)(p + 16) = n | 0x8000;
        *(u16 *)p = qwc - 1;
        *(u16 *)(p + 12) = qwc - 1;
    }

    return (s32)tex;
}

/* xyz of a x + b y + c z + d. */
static vu0_v4 transform(vu0_v4 a, vu0_v4 b, vu0_v4 c, vu0_v4 d, vu0_v4 p) {
    vu0_v4 r;

    r.x = a.x * p.x + b.x * p.y + c.x * p.z + d.x;
    r.y = a.y * p.x + b.y * p.y + c.y * p.z + d.y;
    r.z = a.z * p.x + b.z * p.y + c.z * p.z + d.z;
    r.w = 0.0f;

    return r;
}

/* Marks each shell's bounding sphere: 1 in `out` when it is off the screen to a side. */
void func_003CF0C0(SkyEntry *entries, s32 count, u8 *out) {
    vu0_v4 v6 = Q(D_00225900 + 0x280).v;
    vu0_v4 v7 = Q(D_00225900 + 0x290).v;
    vu0_v4 v8 = Q(D_00225900 + 0x2A0).v;
    vu0_v4 scale = Q(D_00225900 + 0x2C0).v;
    vu0_v4 slope = Q(D_00225900 + 0x2E0).v;
    vu0_v4 m[4];
    vu0_v4 sphere;
    s32 i;

    for (i = 0; i < 4; i++) {
        vu0_v4 row = Q(D_001DA610 + i * 16).v;

        m[i].x = v6.x * row.x + v7.x * row.y + v8.x * row.z;
        m[i].y = v6.y * row.x + v7.y * row.y + v8.y * row.z;
        m[i].z = v6.z * row.x + v7.z * row.y + v8.z * row.z;
    }

    sphere = Q(entries).v;
    i = 0;
    do {
        vu0_v4 c = transform(m[0], m[1], m[2], m[3], sphere);
        f32 x, y;

        x = scale.x * c.z - (fabs_asm(c.x) - slope.x * sphere.w);
        y = scale.y * c.z - (fabs_asm(c.y) - slope.y * sphere.w);
        entries++;
        sphere = Q(entries).v;
        count--;
        {
            union {
                f32 f;
                u32 u;
            } ux, uy;

            ux.f = x;
            uy.f = y;
            out[i] = (ux.u >> 31) | (uy.u >> 31);
        }
        i++;
    } while (count != 0);
}
