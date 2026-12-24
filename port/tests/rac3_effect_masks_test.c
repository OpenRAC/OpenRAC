/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's alpha-fail masks through the levels' own host C (port/game/rac3-pal/host:
 * render.c, textures.c, effect_state.c) on a synthetic level in test memory: DrawFrame's wrap
 * opens the capture, EffectTex0's wrap keeps the image of the mask's texture, VU1_addGSregister's
 * wrap appends the caller's TEST_1 0x31001 and DrawWorldQuad draws the record. Without the switch
 * the quad goes to openrac_game_material_effect_quad; with OPENRAC_UI_SKIP naming
 * rac3_effect_masks, through openrac_game_effect_quad and its marker, while the capture runs on.
 * The game's own routines (the __game bodies) are the test's: VU1_addGSregister's appends its
 * 48-byte packet, EffectTex0's hands out a handle. The levels' MobyProc runs on a short moby list
 * too: the world's pass reports the mobys their mode hides. Every multiplayer map's own copies of
 * these routines draw a strip natively as well (mp_maps.h). No disc data is used.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "effect_state.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* Prints the line of a failed check and ends the test with 1. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* Veldin's places the host C reads (render.c, textures.c; the level loaded is Veldin, so its
 * addresses are its own): the list pointer, the effect table, its count and base. */
#define LIST_POINTER 0x001E1068u
#define EFFECTS 0x001E7C80u
#define EFFECT_COUNT 0x001DF980u
#define LIST 0x00100000u
#define RECORD 0x00200000u
#define TEXELS 0x00210000u

/* The mask's effect texture (EffectTex0's n) and the handle the game's EffectTex0 hands out. */
#define MASK_TEXTURE 0x3B
#define MASK_HANDLE 0x0000001400004321ull

/* The refraction mask's TEST_1, the draw callbacks' (DrawFrame's 0x5360B), the record's words. */
#define MASK_TEST 0x31001ull
#define FRAME_TEST 0x5360Bull
#define MASK_ALPHA 0x800000004Aull
#define LINEAR 0xFF9000000260ull

/* The GS's TEST_1 register, and where the hand-built strip's positions, texture coordinates and
 * colours sit. */
#define TEST_1 0x47
#define STRIP_POS 0x00220000u
#define STRIP_ST 0x00221000u
#define STRIP_COL 0x00222000u

/* The short moby list MobyProc runs on: where it sits, a record's size, and the record's state
 * byte and mode bits. */
#define MOBYS 0x00300000u
#define MOBY_SIZE 0x100u
#define MOBY_STATE 0x20u
#define MOBY_MODE 0x34u

/* The test's guest memory, 4 MiB. */
uint8_t* openrac_guest_base;

/* What reached the window: native materials, older quads, their markers and anchors. */
static int s_materials, s_quads, s_marked;
static openrac_game_material_quad s_material;
static openrac_game_quad s_quad;
static gaddr s_anchor;
static const char* s_skip;
/* The strips the window took, the game's own routine's runs, whether the window refuses. */
static int s_strips, s_game_strips, s_strip_refused, s_strip_scene;
static openrac_frame_strip_desc s_strip;

/* The level's draw callbacks: what DrawFrame's body (the test's) runs, and the TEST each sets. */
static uint64_t s_test;
static int s_quads_per_frame;
static const char* s_skip_after_first;

/* The draw callback running now, as render.c notes it. */
gaddr rac3_draw_owner;
gaddr rac3_draw_callback;
unsigned rac3_draw_ordinal;

/* Returns -1: the test's level is played, not flown to (tools.c gives 0 in a flight). */
int rac3_level_flight(void) {
    return -1;
}

/* Returns `address`: the level's data is not moved. */
gaddr openrac_relocate_level_data(int from, gaddr address) {
    (void)from;
    return address;
}

/* Gives OPENRAC_UI_SKIP the value the test set, and no other variable. */
const char* openrac_env_string(const char* name) {
    return strcmp(name, "OPENRAC_UI_SKIP") == 0 ? s_skip : NULL;
}

/* Keeps the native material quad and counts it. */
int openrac_game_material_effect_quad(const openrac_game_material_quad* quad) {
    s_material = *quad;
    ++s_materials;
    return 1;
}

/* Keeps the older quad and counts it. */
void openrac_game_effect_quad(const openrac_game_quad* quad) {
    s_quad = *quad;
    ++s_quads;
}

/* Returns the older quad's marker, 5. */
uint32_t openrac_game_effect_quad_marker(void) {
    return 0x5u;
}

/* Keeps the list place a marker is anchored at. */
void openrac_frame_anchor(gaddr list_cursor) {
    s_anchor = list_cursor;
}

/* Counts the markers of the older quads. */
void openrac_frame_effect_quad(uint32_t marker) {
    s_marked += marker == 0x5u;
}

/* The wrapped host C's entries the test calls (render.c, textures.c). */
void func_L01_004C5B90(int reg, unsigned long long value);
void func_L01_00403440(int view);
long long func_L01_00404040(int n);
int func_L01_00407E28(int a0, int a1);
int func_L01_00441B78(int a0, int a1, int a2, int a3);

/* The game's VU1_addGSregister: its packet (CNT, DIRECT, GIF tag, the A+D pair) at the list
 * pointer, which moves past it. */
void func_L01_004C5B90__game(int reg, unsigned long long value) {
    const gaddr at = GREF(gaddr, LIST_POINTER);

    memset(G(at), 0, 48);
    memcpy(G(at + 32), &value, 8);
    GREF(uint32_t, at + 40) = (uint32_t)reg;
    GREF(gaddr, LIST_POINTER) = at + 48;
}

/* The game's EffectTex0: the handle of effect texture n (the frame buffer's for -1). */
long long func_L01_00404040__game(int n) {
    return n == MASK_TEXTURE ? (long long)MASK_HANDLE : 0x0000001400005000ll;
}

/* A mask's draw callback as func_L01_00332160 draws one: its record from EffectTex0's handle (as
 * func_003D93B0 fills it), its own TEST_1 set (when `own_test`), then DrawWorldQuad with nothing
 * between. */
static void draw_mask(int own_test) {
    uint8_t* r = G(RECORD);

    memset(r, 0, 0x90);

    /* The four corners of a unit square, grey and half bright. */
    for (int k = 0; k < 4; ++k) {
        float corner[4] = {(float)(k & 1), (float)(k >> 1), 0.0f, 1.0f};

        memcpy(r + 16 * k, corner, sizeof corner);
        GREF(uint32_t, RECORD + 0x40u + 4u * (gaddr)k) = 0x80808080u;
    }

    const unsigned long long tex0 = (unsigned long long)func_L01_00404040(MASK_TEXTURE);
    const unsigned long long tex1 = LINEAR, alpha = MASK_ALPHA, clamp = 0;
    memcpy(r + 0x70, &clamp, 8);
    memcpy(r + 0x78, &tex0, 8);
    memcpy(r + 0x80, &tex1, 8);
    memcpy(r + 0x88, &alpha, 8);

    /* The first quad of a callback sets its own TEST_1. */
    if (own_test) {
        func_L01_004C5B90(TEST_1, s_test);
    }

    func_L01_00407E28((int)RECORD, 0);
}

/* The game's DrawFrame: the frame's first packet (the capture does not see it), then the draw
 * callback's quads, the first after its TEST_1 set, the others under the same TEST. */
void func_003A7EF8__game(gaddr a0) {
    (void)a0;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
void func_003A6B90__game(gaddr a0) {
    (void)a0;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
void func_L01_004AD768__game(gaddr a0) {
    (void)a0;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
void func_L01_004B04D8__game(gaddr a0) {
    (void)a0;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
void func_003D98C0__game(gaddr a0, int a1, int a2, int a3, float a4, float a5, float a6) {
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    (void)a5;
    (void)a6;
}

/* The multiplayer maps' image upload body: nothing here. */
int mp_func_00285660__game(
    int data, int address, int format, int log2_width, int log2_height, int now
) {
    (void)data;
    (void)address;
    (void)format;
    (void)log2_width;
    (void)log2_height;
    (void)now;

    return 0;
}

/* The multiplayer maps' places the host C reads, level 39's (the test moves none): the list
 * pointer, the effect table and its count. */
#define MAP_LIST_POINTER 0x0024CAD0u
#define MAP_EFFECTS 0x0025DDC0u
#define MAP_EFFECT_COUNT 0x0024BA00u

/* What each map's DrawFrame draws, and the game's own strips a map's routine ran. */
static void map_scene(int map);
static int s_map_game_strips;

/* The game's bodies each map's draw wrappers run (mp/maps.py CARRIED_DRAW): the frame's draw is the
 * test's scene, the register's packet, the strip's setup and the routine append as the levels'. */
#define MP_MAP_DRAW(m, frame, effect_tex0, reg_set, setup, strip)                                  \
    void mp_func_L##m##_##frame##__game(int view) {                                                \
        (void)view;                                                                                \
        map_scene(m);                                                                              \
    }                                                                                              \
    long long mp_func_L##m##_##effect_tex0##__game(int n) {                                        \
        return n == MASK_TEXTURE ? (long long)MASK_HANDLE : 0x0000001400005000ll;                  \
    }                                                                                              \
    void mp_func_L##m##_##reg_set##__game(int reg, unsigned long long value) {                     \
        (void)reg, (void)value;                                                                    \
        GREF(gaddr, MAP_LIST_POINTER) += 48;                                                       \
    }                                                                                              \
    void mp_func_L##m##_##setup##__game(void) {                                                    \
        GREF(gaddr, MAP_LIST_POINTER) += 32;                                                       \
    }                                                                                              \
    void mp_func_L##m##_##strip##__game(int n, int pos, int col, int st, int flag) {               \
        (void)n, (void)pos, (void)col, (void)st, (void)flag;                                       \
        GREF(gaddr, MAP_LIST_POINTER) += 16;                                                       \
        ++s_map_game_strips;                                                                       \
    }
#include "../game/rac3-pal/host/mp_maps.h"

/* The wrappers of each map, by the map's number. */
typedef struct {
    int map;
    void (*frame)(int view);
    long long (*effect_tex0)(int n);
    void (*reg_set)(int reg, unsigned long long value);
    void (*setup)(void);
    void (*strip)(int count, int positions, int colours, int uvs, int flag);
} MapDraw;

#define MP_MAP_DRAW(m, frame, effect_tex0, reg_set, setup, strip)                                  \
    void mp_func_L##m##_##frame(int view);                                                         \
    long long mp_func_L##m##_##effect_tex0(int n);                                                 \
    void mp_func_L##m##_##reg_set(int reg, unsigned long long value);                              \
    void mp_func_L##m##_##setup(void);                                                             \
    void mp_func_L##m##_##strip(int count, int positions, int colours, int uvs, int flag);
#include "../game/rac3-pal/host/mp_maps.h"

#define MP_MAP_DRAW(m, frame, effect_tex0, reg_set, setup, strip)                                  \
    {m,                                                                                            \
     mp_func_L##m##_##frame,                                                                       \
     mp_func_L##m##_##effect_tex0,                                                                 \
     mp_func_L##m##_##reg_set,                                                                     \
     mp_func_L##m##_##setup,                                                                       \
     mp_func_L##m##_##strip},
static const MapDraw kMapDraws[] = {
#include "../game/rac3-pal/host/mp_maps.h"
};

/* A map's DrawFrame: the frame's first packet, then a hand-built strip as the water's callback
 * draws one, all through the map's own copies. */
static void map_scene(int map) {
    GREF(gaddr, MAP_LIST_POINTER) += 0x130;

    /* The map whose frame this is. */
    for (size_t i = 0; i < sizeof kMapDraws / sizeof kMapDraws[0]; ++i) {
        const MapDraw* d = &kMapDraws[i];

        /* Another map's copies are not called. */
        if (d->map != map) {
            continue;
        }

        d->reg_set(0x06, (unsigned long long)d->effect_tex0(MASK_TEXTURE));
        d->reg_set(0x08, 0);
        d->reg_set(0x14, LINEAR);
        d->reg_set(0x42, 0x8000000044ull);
        d->reg_set(0x47, 0x5360Bull);
        d->setup();
        d->strip(4, STRIP_POS, STRIP_COL, STRIP_ST, 1);
    }
}

/* Every map's strip is drawn natively, with the map's own effect image, and the console's routine
 * never runs (it draws nothing here). */
static void map_strips(void) {
    GREF(int32_t, MAP_EFFECT_COUNT) = 0x60;
    GREF(gaddr, MAP_EFFECT_COUNT + 4u) = TEXELS + 0x4000u;
    const gaddr entry = MAP_EFFECTS + 16u * MASK_TEXTURE;

    GREF(uint16_t, entry + 8u) = 0x20;
    GREF(uint16_t, entry + 0xAu) = 0x60;
    GREF(uint8_t, entry + 0xCu) = 5;
    GREF(uint8_t, entry + 0xDu) = 5;
    GREF(int16_t, entry + 0xEu) = 0x13;
    CHECK(sizeof kMapDraws / sizeof kMapDraws[0] == 14);

    /* Each map in turn, as if it were the one loaded. */
    for (size_t i = 0; i < sizeof kMapDraws / sizeof kMapDraws[0]; ++i) {
        GREF(gaddr, MAP_LIST_POINTER) = LIST;
        s_strips = s_map_game_strips = 0;
        kMapDraws[i].frame(0);
        CHECK(s_strips == 1 && s_map_game_strips == 0);
        CHECK(s_strip.count == 4 && s_strip.image.width == 32);
        CHECK(s_strip.image.pixels == TEXELS + 0x4000u + 64u * 0x20);
    }
}

/* Each map's SendImage body, from the same generated header. */
#define MP_MAP_HUD(m, sprite, gradient, tex0, send_image, ...)                                     \
    int mp_func_L##m##_##send_image##__game(int a0, int a1, int a2, int a3, int a4, int a5) {      \
        (void)a0, (void)a1, (void)a2, (void)a3, (void)a4, (void)a5;                                \
        return 0;                                                                                  \
    }
#include "../game/rac3-pal/host/mp_maps.h"

/* Map 39's SendImage body, which the generated header leaves out: nothing here. */
int mp_func_L39_0059D6B0__game(int a0, int a1, int a2, int a3, int a4, int a5) {
    (void)a0, (void)a1, (void)a2, (void)a3, (void)a4, (void)a5;
    return 0;
}

/* The console's 32 MiB arena. */
uint32_t openrac_guest_ram_size = 0x02000000u;

/* Forgets the kept images: none here. */
void openrac_game_images_forget(void) {}

/* render.c's routines the levels never run report themselves: none may run here. */
void openrac_guest_reach_first(openrac_reach_site* site) {
    fprintf(stderr, "%s ran\n", site->name);
    exit(1);
}

/* No load is running. */
gaddr rac3_loading_state(void) {
    return 0;
}

/* The strip routine and its setup (the game's bodies append 16 bytes; the window takes strips). */
void func_L01_00408AAC(int count, int positions, int colours, int uvs, int flag);
void func_L01_00407588(void);

/* The game's strip routine: appends its 16 bytes and counts the run. */
void func_L01_00408AAC__game(int count, int positions, int colours, int uvs, int flag) {
    (void)count, (void)positions, (void)colours, (void)uvs, (void)flag;
    GREF(gaddr, LIST_POINTER) += 16;
    ++s_game_strips;
}

/* The game's strip setup: appends its 32 bytes. */
void func_L01_00407588__game(void) {
    GREF(gaddr, LIST_POINTER) += 32;
}

/* The window draws natively. */
int openrac_frame_native(void) {
    return 1;
}

/* Keeps and counts the strip, unless the test has the window refuse it. */
int openrac_frame_strip(const openrac_frame_strip_desc* strip) {
    /* The test asks for the game's routine to run. */
    if (s_strip_refused) {
        return 0;
    }

    s_strip = *strip;
    ++s_strips;

    return 1;
}

/* A hand-built strip as the levels draw one: its registers, the setup, the routine. */
static void draw_strip(void) {
    const unsigned long long tex0 = (unsigned long long)func_L01_00404040(MASK_TEXTURE);
    func_L01_004C5B90(0x06, tex0);
    func_L01_004C5B90(0x08, 0);
    func_L01_004C5B90(0x14, LINEAR);
    func_L01_004C5B90(0x42, 0x8000000044ull);
    func_L01_004C5B90(0x47, 0x5360Bull);
    func_L01_00407588();

    /* Four vertices along x, their texture coordinates along s. */
    for (int k = 0; k < 4; ++k) {
        const float pos[3] = {(float)k, 1.0f, 2.0f};
        const float st[2] = {0.25f * (float)k, 0.5f};

        memcpy(G(STRIP_POS + 12u * (gaddr)k), pos, sizeof pos);
        memcpy(G(STRIP_ST + 8u * (gaddr)k), st, sizeof st);
        GREF(uint32_t, STRIP_COL + 4u * (gaddr)k) = 0x80402010u;
    }

    func_L01_00408AAC(4, STRIP_POS, STRIP_COL, STRIP_ST, 1);
}

/* A full-screen flash's draw callback (the Nitro blast's func_L01_00360A00): its ALPHA_1 set, then
 * the blend a flat box drawn now gets (rac3_flat_box_blend); with `gap`, something the capture did
 * not see appended between. */
static uint64_t s_flash_alpha;
static int s_flash_gap, s_flash_blend;

/* Draws the flash's callback with the test's ALPHA_1 and gap, and keeps the blend it gets. */
static void draw_flash(void) {
    func_L01_004C5B90(0x42, s_flash_alpha);

    /* Bytes the capture did not see. */
    if (s_flash_gap) {
        GREF(gaddr, LIST_POINTER) += 16;
    }

    s_flash_blend = rac3_flat_box_blend();
}

/* The game's DrawFrame (the test's): the frame's first packet, then the scene the test set. */
void func_L01_00403440__game(int view) {
    (void)view;
    GREF(gaddr, LIST_POINTER) += 0x130;

    /* A flash scene. */
    if (s_flash_alpha != 0) {
        draw_flash();
        return;
    }

    /* A strip scene. */
    if (s_strip_scene) {
        draw_strip();
        return;
    }

    /* Otherwise the masks, the first with its own TEST_1. */
    for (int i = 0; i < s_quads_per_frame; ++i) {
        draw_mask(i == 0);

        /* From the second quad on, the switch as the test says. */
        if (s_skip_after_first != NULL) {
            s_skip = s_skip_after_first;
        }
    }
}

/* What the host C reaches that this test does not run: the other renderers' window calls and the
 * other getters' game bodies. */
/* Draws the world: nothing here. */
void openrac_frame_world(unsigned layers) {
    (void)layers;
}

/* Draws the world's mobys: nothing here. */
void openrac_frame_world_mobys(void) {}

/* The mobys the world's moby pass reported hidden (the first 8), and how many such reports came. */
#define HIDDEN_KEPT 8
static gaddr s_hidden[HIDDEN_KEPT];
static int s_hidden_count, s_hidden_reports;

/* Keeps the world's hidden mobys and counts the report. */
void openrac_frame_world_hidden(const gaddr* mobys, int count) {
    ++s_hidden_reports;
    s_hidden_count = count;

    /* The first of them, as many as the test keeps. */
    for (int i = 0; i < count && i < HIDDEN_KEPT; ++i) {
        s_hidden[i] = mobys[i];
    }
}

/* Draws a list of mobys: none drawn here. */
int openrac_frame_mobys(gaddr list, int count) {
    (void)list;
    (void)count;
    return 0;
}

/* Draws the game's layers: nothing here. */
void openrac_game_draw(unsigned layers) {
    (void)layers;
}

/* Every fix is off. */
const unsigned char* openrac_game_fix(const char* key) {
    static const unsigned char off = 0;

    (void)key;
    return &off;
}

/* Keeps an image: nothing kept here. */
void openrac_game_image_keep(gaddr data, uint32_t bytes) {
    (void)data;
    (void)bytes;
}

/* Notes a moby's chain: nothing here. */
void openrac_game_moby_chain(gaddr moby, gaddr marks) {
    (void)moby;
    (void)marks;
}

/* Draws a particle: nothing here. */
void openrac_game_particle(
    const uint8_t* record, uint32_t pixels, uint32_t clut, int log2_side, uint32_t id
) {
    (void)record;
    (void)pixels;
    (void)clut;
    (void)log2_side;
    (void)id;
}

/* The picture is not widened. */
float rac3_view_wider(void) {
    return 1.0f;
}

/* Draws a sky shell: nothing here. */
void openrac_game_sky_shell(int shell, const float* matrix) {
    (void)shell;
    (void)matrix;
}

/* The view is fully open. */
float openrac_game_view_opened(void) {
    return 1.0f;
}

/* Sets the world's view: nothing here. */
void openrac_game_world_view(void) {}

/* One of the game's image uploads the host C wraps: nothing here. */
void func_00397D60__game(
    int data, int address, int format, int log2_width, int log2_height, int now
) {
    (void)data, (void)address, (void)format, (void)log2_width, (void)log2_height, (void)now;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
void func_00397980__frontbin__game(
    int data, int address, int format, int log2_width, int log2_height, int now
) {
    (void)data, (void)address, (void)format, (void)log2_width, (void)log2_height, (void)now;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
int func_L01_004215C0__game(
    int data, int address, int format, int log2_width, int log2_height, int now
) {
    (void)data, (void)address, (void)format, (void)log2_width, (void)log2_height, (void)now;
    return 0;
}

/* The other getters' game bodies give back their argument. */
unsigned long long func_00396E18__game(int n) {
    return (unsigned long long)n;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
unsigned long long func_00396A38__frontbin__game(int n) {
    return (unsigned long long)n;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
unsigned long long func_L01_00420080__game(int n) {
    return (unsigned long long)n;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
long long func_00389978__game(int n) {
    return n;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
long long func_00389598__frontbin__game(int n) {
    return n;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
unsigned long long func_0039B088__game(int header) {
    return (unsigned long long)header;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
long long func_0039ACA8__frontbin__game(gaddr header) {
    return (long long)header;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
unsigned long long func_L01_0042D898__game(int header) {
    return (unsigned long long)header;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
unsigned long long func_L01_0042D9C0__game(
    int log2_width,
    int log2_height,
    unsigned int palette,
    unsigned int pixels,
    int palette_place,
    int place
) {
    (void)log2_width, (void)log2_height, (void)palette, (void)pixels, (void)palette_place;
    return (unsigned long long)place;
}

/* Another game body the host C reaches that the test does not run: nothing here. */
void func_L01_0041C170__game(int kind, gaddr to, gaddr work) {
    (void)kind, (void)to, (void)work;
}

/* The 2D layer's map quad (ui2d.c): no map is drawn here. */
void rac3_ui2d_map_packet(void) {}

/* One DrawFrame drawing `quads` quads under `test`, OPENRAC_UI_SKIP `skip` (from the second quad
 * on `later`, when given). */
static void frame(uint64_t test, int quads, const char* skip, const char* later) {
    s_materials = s_quads = s_marked = 0;
    s_anchor = 0;
    s_test = test;
    s_quads_per_frame = quads;
    s_skip = skip;
    s_skip_after_first = later;
    GREF(gaddr, LIST_POINTER) = LIST;
    func_L01_00403440(0);
}

/* Builds Veldin's effect table and runs DrawFrame with each switch, strip and flash. */
int main(void) {
    openrac_guest_base = calloc(1, 0x00400000u);
    CHECK(openrac_guest_base != NULL);

    /* Veldin's effect table: entry 0x3B an 8-bit 64 x 64 image, its pixels and palette 0x10 and
     * 0x50 64-byte units past the table's base. */
    GREF(int32_t, EFFECT_COUNT) = 0x60;
    GREF(gaddr, EFFECT_COUNT + 4u) = TEXELS;
    const gaddr entry = EFFECTS + 16u * MASK_TEXTURE;

    GREF(uint16_t, entry + 8u) = 0x10;
    GREF(uint16_t, entry + 0xAu) = 0x50;
    GREF(uint8_t, entry + 0xCu) = 6;
    GREF(uint8_t, entry + 0xDu) = 6;
    GREF(int16_t, entry + 0xEu) = 0x13;

    /* Without the switch: the native material, no older quad, no marker. */
    frame(MASK_TEST, 1, NULL, NULL);
    CHECK(s_materials == 1 && s_quads == 0 && s_marked == 0);
    const openrac_material* m = &s_material.material;

    CHECK(
        m->alpha_test == OPENRAC_MATERIAL_TEST_NEVER
        && m->alpha_fail == OPENRAC_MATERIAL_FAIL_COLOUR
    );
    CHECK(
        m->depth_test == OPENRAC_MATERIAL_DEPTH_ALWAYS
        && (m->flags & OPENRAC_MATERIAL_DEPTH_WRITE) == 0
    );
    CHECK(m->source_k == 0 && m->source_m == 0 && m->dest_k == 0 && m->dest_m == 1);
    CHECK(
        s_material.image.pixels == TEXELS + 64u * 0x10
        && s_material.image.palette == TEXELS + 64u * 0x50
    );
    CHECK(
        s_material.image.width == 64 && s_material.image.height == 64 && s_material.image.bits == 8
    );
    CHECK(s_material.rgba[0] == 0x80808080u && s_material.corner[3][1] == 1.0f);

    /* With the switch: the older call with the record's words, and its marker anchored where the
     * mask's TEST packet ends. */
    frame(MASK_TEST, 1, "rac3_effect_masks", NULL);
    CHECK(s_materials == 0 && s_quads == 1 && s_marked == 1);
    CHECK(s_anchor == LIST + 0x130u + 48u);
    CHECK(s_quad.tex0 == MASK_HANDLE && s_quad.alpha == MASK_ALPHA && s_quad.tex1 == LINEAR);

    /* Among other names, as the 2D routines' are listed; another name alone leaves the masks. */
    frame(MASK_TEST, 1, "func_001F5800,rac3_effect_masks", NULL);
    CHECK(s_materials == 0 && s_quads == 1 && s_marked == 1);
    frame(MASK_TEST, 1, "func_001F5800", NULL);
    CHECK(s_materials == 1 && s_quads == 0 && s_marked == 0);

    /* The capture runs on under the switch: the first quad the older way, the switch then off,
     * and the next quad under the same TEST is native. */
    frame(MASK_TEST, 2, "rac3_effect_masks", "");
    CHECK(s_quads == 1 && s_marked == 1 && s_materials == 1);

    /* A quad that is not a mask (the draw callbacks' TEST) keeps its older way without the switch,
     * and so does a mask drawn outside DrawFrame. */
    frame(FRAME_TEST, 1, NULL, NULL);
    CHECK(s_materials == 0 && s_quads == 1 && s_marked == 1);
    s_materials = s_quads = s_marked = 0;
    s_skip = NULL;
    s_test = MASK_TEST;
    draw_mask(1);
    CHECK(s_materials == 0 && s_quads == 1 && s_marked == 1);

    /* A hand-built strip whose registers the capture saw: recorded natively from the routine's own
     * arrays, nothing for the game's routine, the view context's (zero here) fog. */
    s_strip_scene = 1;
    s_strips = s_game_strips = 0;
    frame(MASK_TEST, 1, NULL, NULL);
    CHECK(s_strips == 1 && s_game_strips == 0);
    CHECK(s_strip.count == 4 && s_strip.rgba[3] == 0x80402010u && s_strip.st[2] == 0.25f);
    CHECK(
        (s_strip.flags & OPENRAC_STRIP_CHAIN_DEPTH) != 0 && (s_strip.flags & OPENRAC_STRIP_FOG) != 0
    );
    CHECK(s_strip.image.width == 64 && (s_strip.material.flags & OPENRAC_MATERIAL_BLEND) != 0);
    CHECK(
        s_strip.material.dest_m == 1
        && s_strip.material.weight == OPENRAC_MATERIAL_WEIGHT_SOURCE_ALPHA
    );
    /* The window refuses it: the game's routine runs. */
    s_strip_refused = 1;
    s_strips = s_game_strips = 0;
    frame(MASK_TEST, 1, NULL, NULL);
    CHECK(s_strips == 0 && s_game_strips == 1);

    /* A flat box after ALPHA_1 (Cs - 0) As + Cd (the Nitro blast's flash, 0x48) is added; after
     * (0 - Cs) As + Cd taken away, after (0 - Cd) As + Cd darkening. The 2D layer's own mix (0x44),
     * nothing added (0x4A), a FIX weight, a gap in the list, or no DrawFrame open leave the box to the 2D layer. */
    s_strip_scene = 0;
    s_strip_refused = 0;

    const struct {
        uint64_t alpha; /* The flash's ALPHA_1. */
        int gap, blend; /* Whether a gap is appended, and the blend expected. */
    } flashes[] = {
        {0x48, 0, OPENRAC_BLEND_ADD},
        {0x42, 0, OPENRAC_BLEND_SUBTRACT},
        {0x46, 0, OPENRAC_BLEND_MULTIPLY},
        {0x44, 0, -1},
        {0x4A, 0, -1},
        {0x68 | 0x8000000000ull, 0, -1},
        {0x48, 1, -1},
    };

    /* Each flash in its own frame. */
    for (size_t i = 0; i < sizeof flashes / sizeof flashes[0]; ++i) {
        s_flash_alpha = flashes[i].alpha;
        s_flash_gap = flashes[i].gap;
        s_flash_blend = 99;
        frame(MASK_TEST, 0, NULL, NULL);
        CHECK(s_flash_blend == flashes[i].blend);
    }

    s_flash_alpha = 0;
    CHECK(rac3_flat_box_blend() == -1);

    /* The world's moby pass (MobyProc over the whole list) reports the mobys its mode bits hide as
     * it finds them, as Aquatos's hook leaves the Hacker Skidd holds (bit 0x01); a dead record and
     * the list's end (state -1) are not mobys, and a list of the game's own reports nothing. */
    const struct {
        int8_t state;
        uint16_t mode;
    } list[] = {{0, 0x0001}, {0, 0x0000}, {-2, 0x0080}, {0, 0x0080}, {0, 0x0016}, {-1, 0x0001}};

    /* Each record's state and mode. */
    for (size_t i = 0; i < sizeof list / sizeof list[0]; ++i) {
        GREF(int8_t, MOBYS + MOBY_SIZE * i + MOBY_STATE) = list[i].state;
        GREF(uint16_t, MOBYS + MOBY_SIZE * i + MOBY_MODE) = list[i].mode;
    }

    s_hidden_reports = 0;
    func_L01_00441B78((int)MOBYS, 0, -1, 0);
    CHECK(s_hidden_reports == 1 && s_hidden_count == 2);
    CHECK(s_hidden[0] == MOBYS && s_hidden[1] == MOBYS + 3u * MOBY_SIZE);
    func_L01_00441B78((int)MOBYS, 0, 2, 0);
    CHECK(s_hidden_reports == 1);

    map_strips();

    free(openrac_guest_base);
    puts("rac3_effect_masks: ok");

    return 0;
}
