/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The vendor's reflective mesh (rac1-pal/hand/level_vendor_draw.c, PAL 002D2E60): the 74 quads it
 * submits with their texture, blend, colour, corners and ST; the far path that saves the UVs and
 * starts the countdown; the near path's sphere map, faded by the countdown, against a reference in
 * double precision; and a negative blend word. The game's helpers are stand-ins that compute the
 * same; the other expected values are worked out by hand from the hand file.
 */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac1-pal/hand/level_vendor_draw.c"
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
_Static_assert(sizeof(VendorQuad) == 0x90, "complete retail draw record");
_Static_assert(offsetof(VendorQuad, st) == 0x50, "ST offset");
_Static_assert(offsetof(VendorQuad, texture) == 0x78, "64-bit TEX0 offset");
/* The game's data the routine reads, at the names the hand file gives their addresses: the blend
 * words, the camera, the mesh's 103 vertices with their normals, world positions and UVs, and the
 * 74 quads' corner indices. */
int vendor_blend[7];
float vendor_camera[0x54], vendor_vertices[103][4], vendor_normals[103][4];
float vendor_world[103][4], vendor_uv[103][2], vendor_saved_uv[103][2];
short vendor_indices[74][4][3];
static unsigned char moby[0x100]; /* The vendor moby: position at +0x10, its data at +0x78. */
static float data[20];            /* The moby's data: a matrix, then the countdown at +64. */
static VendorQuad draws[74];      /* The quads submitted, in order. */
static int count, transforms, countdowns; /* Quads, vertex transforms and countdown steps. */
/* The TEX0 the texture lookup gives, every bit pattern different. */
static const unsigned long long tex = 0xFEDCBA9876543210ULL;

/* The texture lookup: the vendor's texture is 17. */
unsigned long long vendor_texture(int id) {
    CHECK(id == 17);
    return tex;
}

/* The game's maths helpers, as the C library computes them. */
float vendor_abs(float v) {
    return fabsf(v);
}

float vendor_sqrt(float v) {
    return sqrtf(v);
}

/* The ticks of 60 frames: 72 here, so the countdown's start shows. */
int vendor_ticks(int n) {
    CHECK(n == 60);
    return 72;
}

float vendor_float(int n) {
    return (float)n;
}

/* Counts `n` down to zero, counted. */
int vendor_countdown(int* n) {
    ++countdowns;

    /* A finished countdown stays at zero. */
    if (*n != 0) {
        *n = *n > 1 ? *n - 1 : 0;
    }

    return 0;
}

/* Transforms `v` by the moby's matrix, counted. */
void vendor_transform(float* out, float* v, float* m) {
    float r[4];

    CHECK(m == data);
    ++transforms;

    /* Each output element, row vector times the matrix. */
    for (int i = 0; i < 4; ++i) {
        r[i] = v[0] * m[i] + v[1] * m[i + 4] + v[2] * m[i + 8] + v[3] * m[i + 12];
    }

    memcpy(out, r, sizeof(r));
}

/* Subtracts x, y and z; w is the first's. */
void vendor_sub(float* out, float* a, float* b) {
    /* x, y and z. */
    for (int i = 0; i < 3; ++i) {
        out[i] = a[i] - b[i];
    }

    out[3] = a[3];
}

/* Scales x, y and z to `length`; w is kept. */
void vendor_normalize(float* out, float* a, float length) {
    float scale = length / sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);

    /* x, y and z. */
    for (int i = 0; i < 3; ++i) {
        out[i] = a[i] * scale;
    }

    out[3] = a[3];
}

/* The dot product of x, y and z. */
float vendor_dot(float* a, float* b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* Scales x, y and z by `s`; w is kept. */
void vendor_scale(float* out, float* a, float s) {
    /* x, y and z. */
    for (int i = 0; i < 3; ++i) {
        out[i] = a[i] * s;
    }

    out[3] = a[3];
}

/* Keeps each quad submitted. */
void vendor_draw(VendorQuad* q, void* matrix, int flags) {
    CHECK(!matrix && !flags && count < 74);
    draws[count++] = *q;
}

/* Places the vendor at the origin with an identity matrix, far from the camera, with a mesh along x
 * at z = 4 facing +z and quads that reach every vertex but the last. */
static void reset(void) {
    memset(moby, 0, sizeof(moby));
    memset(data, 0, sizeof(data));
    memset(vendor_camera, 0, sizeof(vendor_camera));
    data[0] = data[5] = data[10] = data[15] = 1;
    *(float**)(moby + 0x78) = data;
    moby[0x20] = 2;
    moby[0xBC] = 0;
    vendor_blend[0] = 1;
    vendor_blend[1] = 2;
    vendor_blend[2] = 0;
    vendor_blend[3] = 1;
    vendor_blend[4] = 0x80;
    vendor_blend[5] = 17;
    vendor_blend[6] = (int)0x87654321u;

    /* Each vertex a little further along x; world positions and saved UVs filled with markers. */
    for (int i = 0; i < 103; ++i) {
        vendor_vertices[i][0] = 3.0f + (float)i / 100;
        vendor_vertices[i][1] = 0;
        vendor_vertices[i][2] = 4;
        vendor_vertices[i][3] = 1;
        vendor_normals[i][0] = vendor_normals[i][1] = vendor_normals[i][3] = 0;
        vendor_normals[i][2] = 1;

        /* A marker that shows a world position not written. */
        for (int j = 0; j < 4; ++j) {
            vendor_world[i][j] = -123;
        }

        vendor_uv[i][0] = (float)i;
        vendor_uv[i][1] = -(float)i;
        vendor_saved_uv[i][0] = 0.25f;
        vendor_saved_uv[i][1] = 0.75f;
    }

    /* Each quad's corners walk down the first 102 vertices; the other two indices are out of range
     * and must not be read. */
    for (int i = 0; i < 74; ++i) {
        /* Each corner. */
        for (int j = 0; j < 4; ++j) {
            vendor_indices[i][j][0] = (short)((101 - i * 3 - j + 306) % 102);
            vendor_indices[i][j][1] = -300;
            vendor_indices[i][j][2] = 300;
        }
    }

    count = transforms = countdowns = 0;
}

/* Checks the 74 quads: their GS words, colour, and each corner's world position and UV; and that
 * the unused last vertex was not touched. */
static void packets(unsigned long long alpha) {
    CHECK(count == 74);

    /* Each quad. */
    for (int i = 0; i < 74; ++i) {
        CHECK(draws[i].texture == tex && draws[i].alpha == alpha);
        CHECK(draws[i].clamp == 0 && draws[i].filter == 0xFF9000000260ULL);

        /* Each corner reads its vertex's values. */
        for (int j = 0; j < 4; ++j) {
            int k = vendor_indices[i][j][0];

            CHECK(draws[i].color[j] == 0x87654321u);
            CHECK(!memcmp(draws[i].corner[j], vendor_world[k], 16));
            CHECK(!memcmp(draws[i].st[j], vendor_uv[k], 8));
        }
    }

    CHECK(vendor_world[102][0] == -123 && vendor_world[102][3] == -123);
    CHECK(vendor_uv[102][0] == 102 && vendor_uv[102][1] == -102);
    CHECK(vendor_saved_uv[102][0] == 0.25f && vendor_saved_uv[102][1] == 0.75f);
}

/* Independent double-precision reflection/sphere-map reference for the
 * synthetic identity transform, eye at zero and z-axis normal. */
static void reflection(float ratio) {
    /* Each vertex the quads use. */
    for (int i = 0; i < 102; ++i) {
        double x = vendor_vertices[i][0], z = 4.0, length = sqrt(x * x + z * z);

        x /= length;
        z = z / length * 0.98;
        length = sqrt(x * x + z * z);
        x /= length;
        z /= length;
        double u = x / (2 * sqrt(2 * (z + 1))) + 0.5;

        CHECK(fabs(vendor_uv[i][0] - (u + (0.25 - u) * ratio)) < 0.000002);
        CHECK(fabs(vendor_uv[i][1] - (0.5 + 0.25 * ratio)) < 0.000002);
    }
}

/* Runs the far path, the near paths with and without the countdown, and a negative blend word. */
int main(void) {
    const unsigned long long alpha = 0x8000000049ULL;
    /* Far (16 away in x) after a near frame: the UVs are saved and the countdown starts at 72. */
    reset();
    *(float*)(moby + 0x10) = 16;
    moby[0xBC] = 1;
    data[12] = 7;
    func_L00_002D2E60(moby);
    CHECK(!moby[0xBC] && transforms == 102 && !countdowns && *(int*)(data + 16) == 72);

    /* The UVs saved, and the world positions moved by the matrix's x. */
    for (int i = 0; i < 102; ++i) {
        CHECK(vendor_saved_uv[i][0] == (float)i && vendor_saved_uv[i][1] == -(float)i);
        CHECK(vendor_world[i][0] == vendor_vertices[i][0] + 7);
    }

    packets(alpha);
    /* Far in y, in state 2: the saved UVs are kept. */
    reset();
    *(float*)(moby + 0x14) = -16;
    moby[0xBC] = 2;
    func_L00_002D2E60(moby);
    CHECK(moby[0xBC] == 2 && !countdowns && transforms == 102);
    CHECK(vendor_saved_uv[0][0] == 0.25f);
    packets(alpha);
    /* State 1 counts as near: the sphere map unfaded, the countdown steps, the state becomes 2. */
    reset();
    moby[0x20] = 1;
    *(float*)(moby + 0x10) = 100;
    *(int*)(data + 16) = 37;
    func_L00_002D2E60(moby);
    CHECK(moby[0x20] == 2 && moby[0xBC] == 1);
    CHECK(*(int*)(data + 16) == 36 && countdowns == 1 && transforms == 204);
    reflection(0);
    packets(alpha);
    /* Near, half way through the countdown: halfway to the saved UVs. */
    reset();
    *(int*)(data + 16) = 37;
    func_L00_002D2E60(moby);
    reflection(0.5f);
    packets(alpha);
    /* The countdown's last step. */
    reset();
    *(int*)(data + 16) = 1;
    func_L00_002D2E60(moby);
    CHECK(*(int*)(data + 16) == 0);
    reflection(0);
    packets(alpha);
    /* A negative blend word fills the whole ALPHA register by sign extension. */
    reset();
    vendor_blend[0] = -1;
    func_L00_002D2E60(moby);
    reflection(0);
    packets(~0ULL);
    puts("vendor draw: OK");

    return 0;
}
