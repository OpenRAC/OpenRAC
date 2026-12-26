/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Exercise the actual HUD and read-only line query on a synthetic map. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/ee.h"
#include "openrac/guest.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static _Alignas(16) uint8_t ram[0x400000], scratch[GUEST_SCRATCHPAD_SIZE];
static uint8_t before[sizeof ram], saved_scratch[sizeof scratch];
openrac_vu0_state openrac_vu0;
gaddr openrac_guest_sp = sizeof ram;
OPENRAC_GUEST_GLOBAL uint32_t openrac_guest_ram_size = GUEST_RAM_SIZE;

static void* test_addr(gaddr address) {
    if (address >= GUEST_SCRATCHPAD) {
        CHECK(address - GUEST_SCRATCHPAD < sizeof scratch);
        return scratch + (address - GUEST_SCRATCHPAD);
    }
    CHECK(address < sizeof ram);
    return ram + address;
}

#undef G
#define G(a) test_addr((gaddr)(a))
#include "../game/rac3-pal/host/mp_ping_hud.c"
#include "../game/rac3-pal/host/mp_ray.c"

gaddr openrac_guest_frame(uint32_t size) {
    openrac_guest_sp -= size;
    return openrac_guest_sp;
}

gaddr openrac_relocate_level_data(int from, gaddr address) {
    CHECK(from == 39);
    return address + 0x1000;
}

gaddr rac3_ui_frame(void) {
    return 0x4000;
}

float openrac_game_view_opened(void) {
    return 1;
}

/* The view's corner as the test's scissor gives it. */
void rac3_ui_view_corner(float* x, float* y) {
    const gaddr view = OPENRAC_LDATA(39, 0x0025D6C0u);

    *x = (float)GREF(int, view + 0x240);
    *y = (float)GREF(int, view + 0x248);
}

/* The whole screen the test's views are of. */
void rac3_ui_screen(float* width, float* height) {
    *width = 512;
    *height = 448;
}

/* The split-screen canvas the port drew in, none while its width is 0. */
static Rac3SplitCanvas split_canvas;

int rac3_split_canvas(Rac3SplitCanvas* out) {
    *out = split_canvas;
    return split_canvas.width > 0;
}

/* A view the width of a 16:9 picture. */
void rac3_view_sides(float* left, float* right) {
    *left = -85;
    *right = 597;
}

/* How far the HUD's sides lie outside a view of the whole picture. */
static int hud_side;

int openrac_game_hud_side(void) {
    return hud_side;
}

/* The 2D layer's text window; its strips are not drawn here. */
void openrac_strip_state_set(uint32_t name, uint64_t word) {
    (void)name, (void)word;
}

void openrac_strip_state_picture(gaddr pixels) {
    (void)pixels;
}

void openrac_strip_state_view(gaddr block) {
    (void)block;
}

#include "../game/common/lib/ui_state.c"

enum {
    FIRST = 0x10000,
    LAST = FIRST + 0x300,
    CACHE = 0x20000,
    TAGS = 0x30000
};

static int calls, hit_result;
static float hit_point[] = {512.125f, 0, 1024};

static int overwrite(int from, int to, int flags, int moby, int damage) {
    CHECK(flags == 0x82 && moby == 37 && !damage);
    CHECK(from % 16 == 0 && to == from + 16 && GREF(float, from + 12) == 1);
    CHECK(GREF(float, from) == 512 && GREF(float, to) < 1024 && GREF(float, to) > 1023);
    const gaddr hit = OPENRAC_LDATA(39, LINE_HIT);
    memset(G(hit), 0xAB, 128);
    memcpy(G(hit + 0x20), hit_point, sizeof hit_point);
    memset(G(CACHE), 0xBC, 0x4000);
    memset(G(TAGS), 0xCD, 64);
    memset(scratch, 0xDE, sizeof scratch);
    memset(&openrac_vu0, 0xEF, sizeof openrac_vu0);
    for (gaddr m = FIRST; m <= LAST; m += 256) {
        GREF(int, m + 0xA0) = 91;
    }
    ++calls;
    return hit_result;
}

static void trace_test(PingCamera camera) {
    const gaddr hit = OPENRAC_LDATA(39, LINE_HIT);
    const gaddr pool = OPENRAC_LDATA(39, MOBY_TABLE);
    GREF(gaddr, hit) = 0x1000;
    GREF(gaddr, hit + 4) = CACHE;
    GREF(gaddr, hit + 8) = TAGS;
    GREF(gaddr, pool) = FIRST;
    GREF(gaddr, pool + 8) = LAST;
    memset(scratch, 0x41, sizeof scratch);
    memset(&openrac_vu0, 0x42, sizeof openrac_vu0);
    memcpy(before, ram, sizeof ram);
    memcpy(saved_scratch, scratch, sizeof scratch);
    const openrac_vu0_state vu = openrac_vu0;
    PingPoint result;
    for (hit_result = 0; hit_result < 2; hit_result++) {
        CHECK(mp_ping_trace(&camera, overwrite, 37, &result) == hit_result);
        CHECK(!memcmp(before, ram, sizeof ram) && !memcmp(saved_scratch, scratch, sizeof scratch));
        CHECK(!memcmp(&vu, &openrac_vu0, sizeof vu) && openrac_guest_sp == sizeof ram);
    }
    CHECK(result.xyz[0] == 16388 && !result.xyz[1] && result.xyz[2] == 32768);
    hit_result = 1;
    hit_point[2] = NAN;
    CHECK(!mp_ping_trace(&camera, overwrite, 37, &result));
    CHECK(!memcmp(before, ram, sizeof ram));
    hit_point[2] = 1024.1f;
    CHECK(!mp_ping_trace(&camera, overwrite, 37, &result));
    GREF(gaddr, pool + 8)++;
    CHECK(!mp_ping_trace(&camera, overwrite, 37, &result));
    GREF(gaddr, pool + 8)--;
    camera.eye[1] = -1;
    CHECK(!mp_ping_trace(&camera, overwrite, 37, &result));
    camera.eye[1] = INFINITY;
    CHECK(!mp_ping_trace(&camera, overwrite, 37, &result));
    camera.eye[1] = 0;
    camera.forward[2] = NAN;
    CHECK(!mp_ping_trace(&camera, overwrite, 37, &result));
    CHECK(calls == 4);
}

static int icons, labels;
static int badges[MPUI_BADGES];
static Reticle records[9];
static float px[9], py[9];
static const char* expected_label;
static int expected_id;
static int measure(int str, int n, float scale);

static int ping_text(int id) {
    CHECK(id == expected_id);
    return 0x7100;
}

static void marker(int address, float x, float y) {
    CHECK(icons < 9);
    memcpy(records + icons, G(address), sizeof(Reticle));
    CHECK(records[icons].kind == 2 && !records[icons].owner);
    px[icons] = x;
    py[icons++] = y;
}

static int select_font(int id) {
    GREF(int, PING_FONT) = id;
    return id;
}

static void print(
    float x,
    float y,
    float sx,
    float sy,
    int colour,
    int text,
    int len,
    int ax,
    int ay,
    unsigned long long shadow,
    float a,
    float b
) {
    CHECK(x > 0 && x < 512 && y > 0 && y < 448 && sx > 0 && sy > 0 && colour);
    CHECK(GREF(int, PING_FONT) == 1 && shadow == 0x80000000ull);
    CHECK(ax == 1 && ay == 1 && a == b && len == (int)strlen(G(text)));
    if (strstr(G(text), "release")) {
        CHECK(strstr(
            G(text),
            openrac_online.input == 5   ? "Swipe"
            : openrac_online.input == 4 ? "Arrows"
                                        : "Right stick"
        ));
        return;
    }
    CHECK(!strcmp(G(text), expected_label));
    if (a != 1) {
        CHECK(a == 1.5f && (uint32_t)colour == 0x8066CCFFu);
        CHECK(x == 129 * 0.75f && y == 100 + 77 * 0.75f);
        CHECK(len * 12 * sx < 61);
    }
    ++labels;
}

/* Hide one overlay at a time, leaving controls and unrelated feedback visible. */
static const char* hidden_option;

static void hud_test(PingCamera camera) {
    PingMarker markers[PING_SLOTS * PING_LIMIT] =
        {{{{18000, 16384, 16384}}, 1, 1, 0, 6000},
         {{{16300, 16384, 16384}}, 2, 2, 1, 500},
         {{{18000, 0, 16384}}, 2, 3, 2, 6000},
         {{{18000, 16384, 16384}}, 1, 4, 3, 0}};
    select_font(7);
    const MpHud hud = {
        .marker = marker, .font = select_font, .print = print, .width = measure, .text = ping_text
    };
    expected_label = "Go here";
    expected_id = 0x10FC;
    strcpy(G(0x7100), "Paradox ERR");
    openrac_online.seats[0] = (struct openrac_online_seat){1, 0, 7};
    hidden_option = "game_ping_markers";
    mp_ping_draw(&camera, markers, 0, 0, 0, &hud);
    CHECK(!icons && !labels);
    hidden_option = NULL;
    mp_ping_draw(&camera, markers, 0, 0, 0, &hud);
    CHECK(badges[MPUI_TEAM + 7] == 1);
    openrac_online.seats[0].session = 0;
    CHECK(icons == 3 && labels == 1 && GREF(int, PING_FONT) == 7);
    CHECK(px[0] == 256 && py[0] == 224 && records[0].texture == 0x26);
    CHECK(px[1] == 256 && py[1] == 432 && (records[1].colour >> 24) == 85);
    CHECK(px[2] == 496 && py[2] == 224);
    icons = labels = 0;
    mp_ping_draw(&camera, markers, 2000, 0, 0, &hud);
    CHECK(icons == 2 && labels == 0);
    /* Widening the HUD moves the clamp, leaving a visible world point fixed. */
    float x, y;
    const PingPoint visible = {{18000, 15576, 16384}};
    CHECK(!project(&camera, visible, 16, &x, &y) && x == 384);
    camera.side = camera.out = 85;
    CHECK(!project(&camera, visible, 16, &x, &y) && x == 384);
    CHECK(project(&camera, markers[2].point, 16, &x, &y) && x == 581);
    /* The second view has its own camera and scissor. */
    const gaddr view = OPENRAC_LDATA(39, PING_VIEW);
    const gaddr rows = OPENRAC_LDATA(39, PING_ROWS);
    GREF(int, view + 0x248) = 224;
    GREF(float, rows - 0x20) = 600;
    split_canvas = (Rac3SplitCanvas){.player = 1, .width = 512, .height = 224, .scale = 1};
    CHECK(mp_ping_camera(&camera) && camera.height == 224 && camera.eye[0] == 600);
    CHECK(camera.ty == 1 && camera.tx == 8.0f / 3.0f);
    /* The same angle occupies 3/8 as many horizontal pixels in this half-height
     * viewport. Its unclipped centre is local to the second view. */
    CHECK(!project(&camera, (PingPoint){{20816, 15576, 16384}}, 12, &x, &y));
    CHECK(fabsf(x - 304) < 0.001f && y == 112);
    const int texts[] = {0x10FC, 0x117, 0x106, 0x105};
    const int textures[] = {0x26, 0x21, 0x24, 0x23};
    expected_label = "Emplacement";
    strcpy(G(0x7100), expected_label);
    for (int selected = 0; selected < 4; ++selected) {
        expected_id = texts[selected];
        icons = labels = 0;
        openrac_online.input = selected == 0 ? 5 : selected == 1 ? 4 : 0;
        mp_ping_draw(&camera, markers, 6000, selected + 1, 1, &hud);
        CHECK(icons == 9 && labels == 1 && GREF(int, PING_FONT) == 7);
        for (int i = 0; i < 4; ++i) {
            const int face = 2 + 2 * i;
            CHECK(records[face].texture == textures[i] && py[face] < 224);
            CHECK(px[face - 1] == px[face] + 1.5f && py[face - 1] == py[face] + 1.5f);
            CHECK(records[face].scale == 0.5625f);
            CHECK((records[face].colour >> 24) == (i == selected ? 0x70 : 0x40));
        }
        CHECK(px[2] == 96.75f && py[2] == 67.75f && px[4] == 129 && py[4] == 100);
        CHECK(py[6] == 132.25f && px[8] == 64.5f);
    }
    CHECK(openrac_guest_sp == sizeof ram);
    GREF(float, rows - 0x20) = NAN;
    CHECK(!mp_ping_camera(&camera));
    split_canvas.width = 0;
}

/* Two players' view goes on past the canvas the HUD is laid out on: a point of the world is found
 * where the whole view shows it, and a marker stays at the view's own edge. */
static void split_test(void) {
    PingCamera camera;
    float x, y;

    split_canvas = (Rac3SplitCanvas){.width = 341, .height = 224, .scale = 1, .side = 170.5f};
    CHECK(mp_ping_camera(&camera) && camera.split && camera.width == 341 && camera.height == 224);
    CHECK(camera.out == 170.5f && camera.ty == 1);
    CHECK(fabsf(camera.tx - (4.0f / 3.0f) * (341.0f / 512.0f) * 2) < 0.001f);
    /* Two units ahead for each one to the right: past the canvas's middle by half a tangent. */
    CHECK(!project(&camera, (PingPoint){{18000, 15576, 16384}}, 12, &x, &y));
    CHECK(fabsf(x - (170.5f + 170.5f * 0.5f / camera.tx)) < 0.01f && y == 112);
    CHECK(project(&camera, (PingPoint){{16400, 8000, 16384}}, 12, &x, &y) && fabsf(x - 500) < 1);
    split_canvas.width = 0;
}

struct openrac_online_session openrac_online;

/* The map's GUI is the game's; record what the HUD hands it. */
#include "../game/rac3-pal/host/mp_hud_panel.h"
static int view_w = 512, view_h = 224;
static int panel_shown, panel_hidden, panel_boxes, panel_cursor;
static char panel_title[160], panel_rows[MP_PANEL_ROWS][64];
static uint32_t panel_colours[MP_PANEL_ROWS];

int mp_panel_players(
    int local,
    const char* title,
    uint32_t title_colour,
    const char* const rows[MP_PANEL_ROWS],
    const uint32_t colours[MP_PANEL_ROWS],
    int cursor
) {
    CHECK(local == 1 && title_colour);
    snprintf(panel_title, sizeof panel_title, "%s", title);
    for (int i = 0; i < MP_PANEL_ROWS; ++i) {
        snprintf(panel_rows[i], sizeof panel_rows[i], "%s", rows[i]);
        panel_colours[i] = colours[i];
    }
    panel_cursor = cursor;
    panel_shown++;
    return 1;
}

void mp_panel_players_hide(int local) {
    CHECK(local == 0 || local == 1);
    panel_hidden++;
}

float mp_panel_row_y(int row) {
    return 0.475f + 0.062f * (float)row;
}

float mp_panel_title_y(void) {
    return 0.405f;
}

float mp_panel_highlight_y(int row, int views) {
    return mp_panel_row_y(row) + (views >= 2 ? 0.02f : 0.0f);
}

float mp_panel_highlight_h(int views) {
    return views >= 2 ? 0.07f : 0.05f;
}

/* The map's HUD for each player: 1 shown, 0 stepped aside for the composer. */
static int hud_shown[2] = {1, 1};

void mp_panel_hud(int local, int shown) {
    CHECK(local == 0 || local == 1);
    hud_shown[local] = shown;
}

void mp_panel_box(const MpHud* hud, int top, int bottom, int left, int right) {
    CHECK(
        hud && top >= 0 && top < bottom && bottom < view_h && left >= 0 && left < right
        && right < view_w
    );
    panel_boxes++;
}

void mp_panel_sound(int id) {
    CHECK(id == 3 || id == 4);
}

void mp_panel_feed(int* kills, int* departures) {
    *kills = *departures = 0;
}

int mp_panel_lost_connection(void) {
    return 0;
}

#include "../game/rac3-pal/host/mp_chat_hud.c"
#include "../game/rac3-pal/host/mp_score_hud.c"

int openrac_game_loaded_overlay(void) {
    return 39;
}

static int board_slots, faded;

/* This map already has a visible feed. Netcore exercises queueing during a load. */
int mp_chat_present(int64_t now) {
    return now == openrac_online.now() && openrac_online.hud.visible;
}

/* Separate synthetic GUI pages for each player. */
uint32_t mp_panel_page(int local) {
    return 0x50000u + (unsigned)local * 0x4000u;
}

int mp_panel_scores(int local) {
    return board_slots && local == 0;
}

const struct openrac_input* openrac_mp_ui_input(void) {
    return NULL;
}

int rac3_mp_wide_slots(void) {
    return board_slots;
}

gaddr rac3_mp_wide_player(int slot) {
    return 0x90000 + (unsigned)slot * 0x3000;
}

gaddr rac3_mp_wide_settings(uint32_t offset, int slot) {
    return 0x80000 + offset + (unsigned)slot * 16;
}

int rac3_mp_wide_mode_copy(uint32_t offset, int first, int count, uint8_t* bytes, int out) {
    CHECK(out && count == 1 && first >= 0 && first < board_slots);
    bytes[0] = (uint8_t)(offset == 0x198 ? 0 : first);
    return 1;
}

/* The right edge of the last picture. */
static float badge_right;

int openrac_ui_draw_glyph(const openrac_ui_glyph* glyph) {
    const int icon =
        (int)glyph->cell[0] / MPUI_CELL + MPUI_ACROSS * ((int)glyph->cell[1] / MPUI_CELL);
    CHECK(icon >= 0 && icon < MPUI_BADGES);
    CHECK(glyph->rect[0] >= -hud_side && glyph->rect[2] <= view_w + hud_side);
    badge_right = glyph->rect[2];
    CHECK(glyph->rect[1] >= 0 && glyph->rect[3] <= 448);
    badges[icon]++;
    faded += (glyph->rgba[0] >> 24) < 128;
    return 1;
}

#include "../game/rac3-pal/host/mp_text.c"

static int64_t clock_ms;
static int warnings, speakers, chat_off, player_buttons;
static int waiting_rows;
static int words, teams, buttons, printed_quick, printed_chat, printed_draft, quick_only;

static int64_t hud_now(void) {
    return clock_ms;
}

int openrac_game_option(const char* key, int initial) {
    if (hidden_option && !strcmp(key, hidden_option)) {
        return 0;
    }

    if (!strcmp(key, "game_chat")) {
        return !chat_off;
    }
    return !strcmp(key, "game_quick_only") ? quick_only : initial;
}

static int lookup(int id) {
    return id == 0xF86 ? 0x7000 : 0;
}

static int colour(int team) {
    CHECK(team == 2);
    return 0x8066CCFF;
}

static int measure(int str, int n, float scale) {
    CHECK(n == (int)strlen(G(str)));
    return (int)(n * scale * 12);
}

static void box(int y0, int y1, int x0, int x1, unsigned long long tint) {
    CHECK(y0 >= 0 && y0 < y1 && y1 < view_h && x0 >= -hud_side && x0 < x1 && tint);
    CHECK(x1 < view_w + hud_side);
    buttons++;
}

static void hud_print(
    float x,
    float y,
    float sx,
    float sy,
    int ink,
    int str,
    int len,
    int align,
    int shaded,
    unsigned long long shadow,
    float dx,
    float dy
) {
    CHECK(x > -hud_side && x < view_w + hud_side && y > 0 && y < view_h && sx > 0 && sy > 0);
    /* Labels centred both ways (4), or chat rows as the map's departure lines print them. */
    CHECK(ink && shadow);
    CHECK((align == 4 && shaded == 1 && dx == 1 && dy == 1) || (!align && !shaded && !dx && !dy));
    CHECK(GREF(int, HUD_FONT) == 1 && len == (int)strlen(G(str)));
    const char* text = G(str);
    if (hud_side) {
        /* Neither end of a line may be past what the 2D layer draws. */
        const float width = (float)len * sx * 12, left = align == 4 ? x - width / 2 : x;
        const int first = 0x7000 + (int)(left * 16), last = first + (int)(width * 16);
        CHECK(!openrac_ui_glyph_outside((const int[4]){first, 0x8000, first, 0x8000}, 0));
        CHECK(!openrac_ui_glyph_outside((const int[4]){last, 0x8000, last, 0x8000}, 0));
    }
    if (!strcmp(text, "TEAM player: ")) {
        /* A name stands clear of the pictures before it. */
        CHECK(x >= badge_right + 2);
    }
    player_buttons += !strcmp(text, "PLAYERS");
    warnings += !strcmp(text, "Listen only");
    speakers += !strcmp(text, "Speaker");
    if (!strcmp(text, "Waiting")) {
        CHECK((uint32_t)ink == MP_PANEL_DISABLED);
        ++waiting_rows;
    }
    words += !strcmp(text, "hello");
    teams += !strcmp(text, "TEAM player: ");
    printed_chat += !strcmp(text, "DISC");
    printed_quick += !strcmp(text, "N   On my way");
    printed_draft += !strcmp(text, "caf\x80\x66");
}

/* Draws `player`'s chat: in their half of the screen while the views are half as high as it. */
static void chat_view(int player, const MpHud* hud) {
    split_canvas = (Rac3SplitCanvas){.player = player,
                                     .width = view_h == 224 ? 512 : 0,
                                     .height = 224,
                                     .scale = 1,
                                     .match = 52,
                                     .middle_x = 256,
                                     .middle_y = player == 0 ? 112 : 336};
    mp_chat_view(player, hud);
    split_canvas.width = 0;
}

static void chat_test(void) {
    const MpHud hud = {marker, select_font, hud_print, measure, lookup, colour, box};
    struct openrac_match_hud* view = &openrac_online.hud;
    const gaddr camera = OPENRAC_LDATA(39, PING_VIEW);
    GREF(int, camera + 0x248) = 0;
    GREF(int, camera + 0x24C) = 223;
    strcpy(G(0x7000), "DISC");
    select_font(7);
    view->visible = view->touch = 1;
    openrac_online.now = hud_now;
    openrac_online.match = openrac_online.active = 1;
    openrac_online.lines = 6;
    for (int i = 0; i < 6; ++i) {
        openrac_online.history[i] = (struct openrac_chat_line){
            .sender = 7, .team = 2, .channel = 2, .quick = -1, .name = "player", .text = "hello"
        };
    }
    chat_view(0, &hud);
    CHECK(words == 5 && teams == 5 && !buttons && printed_chat == 1);
    CHECK(view->hit[0][OPENRAC_CHAT_OPEN].half_w > 0 && view->views == 2);
    quick_only = 1;
    openrac_online.extended = 1;
    chat_view(1, &hud);
    CHECK(view->hit[1][OPENRAC_CHAT_OPEN].y > 0.5f && words == 5);
    quick_only = 0;
    clock_ms = 8000;
    chat_view(1, &hud);
    CHECK(words == 5);
    view->glyphs[233] = 0x8066;
    view->editor[1].open = 1;
    view->editor[1].offset = 5;
    strcpy(view->editor[1].text, "café");
    chat_view(1, &hud);
    CHECK(words == 6 && teams == 6 && printed_draft == 1);
    CHECK(!hud_shown[1] && hud_shown[0]);
    CHECK(view->hit[1][OPENRAC_CHAT_DONE].y > 0.5f && !view->hit[0][OPENRAC_CHAT_DONE].half_w);
    for (int i = 0; i < 8; ++i) {
        openrac_online.quick[i] = mp_text_quick(1, i);
        view->editor[1].order[i] = 7 - i;
    }
    view->editor[1].quick = 1;
    chat_view(1, &hud);
    CHECK(printed_quick == 1 && !view->hit[1][OPENRAC_CHAT_DONE].half_w);
    view->editor[1].player = 9;
    view->editor[1].account = 42;
    openrac_online.count = 2;
    openrac_online.members[1] =
        (struct openrac_chat_member){.session = 9,
                                     .account = 42,
                                     .team = 2,
                                     .card = {.visibility = 2, .platform = 1, .input = 1}};
    openrac_online.results[4].session = 9;
    openrac_online.results[4].account = 42;
    openrac_online.seats[4].session = 10;
    CHECK(mp_score_player(4) == &openrac_online.members[1]);
    view->editor[1].choice = OPENRAC_ROSTER_CANCEL;
    chat_view(1, &hud);
    CHECK(panel_shown == 1 && strstr(panel_title, "\x14") && panel_cursor == OPENRAC_ROSTER_CANCEL);
    CHECK(hud_shown[1]);
    CHECK(!strcmp(panel_rows[0], "MUTE CHAT") && !strcmp(panel_rows[2], "CANCEL"));
    CHECK(panel_colours[0] == MP_PANEL_DISABLED && panel_colours[1] == MP_PANEL_DISABLED);
    CHECK(panel_colours[2] == MP_PANEL_SELECTED && view->hit[1][OPENRAC_CHAT_MUTE].half_w > 0);
    openrac_online.members[0] = openrac_online.members[1];
    openrac_online.members[0].card.visibility = 1;
    openrac_online.members[1].session = 10;
    CHECK(mp_score_player(4) == &openrac_online.members[0]);
    /* Another account took the session: the slot's player has left. */
    openrac_online.members[0].account++;
    CHECK(!mp_score_player(4));
    chat_view(1, &hud);
    CHECK(panel_shown == 2 && !strcmp(panel_title, "Player left"));
    icons = 0;
    view->voice = view->talk = 1;
    view->warning = "Listen only";
    chat_view(0, &hud);
    CHECK(warnings == 1);
    openrac_online.members[0].speaking = 1;
    openrac_online.members[0].team = 2;
    strcpy(openrac_online.members[0].name, "Speaker");
    chat_view(0, &hud);
    chat_view(1, &hud);
    CHECK(badges[MPUI_TALKING] == 1 && warnings == 1 && speakers == 1 && panel_boxes);
    CHECK(view->hit[0][OPENRAC_CHAT_TALK].half_w && !view->hit[1][OPENRAC_CHAT_TALK].half_w);
    view->editor[1].open = 0;
    chat_off = 1;
    player_buttons = 0;
    chat_view(1, &hud);
    CHECK(player_buttons == 1 && view->hit[1][OPENRAC_CHAT_OPEN].half_w && panel_hidden);
    CHECK(badges[MPUI_TALKING] == 2 && speakers == 2 && view->hit[1][OPENRAC_CHAT_TALK].y > 0.5f);
    CHECK(badges[MPUI_HIDDEN] && badges[MPUI_TEAM + 2]);
    hidden_option = "game_voice_overlay";
    chat_view(1, &hud);
    CHECK(speakers == 2 && view->hit[1][OPENRAC_CHAT_TALK].y > 0.5f);
    hidden_option = NULL;
    chat_off = 0;
    clock_ms = 7800;
    chat_view(0, &hud);
    CHECK(faded);
    GREF(gaddr, SCORE_SETTINGS) = 0x80000;
    GREF(uint8_t, 0x8019D) = 1;
    openrac_online.session = 10;
    for (int i = 0; i < 16; ++i) {
        GREF(int, rac3_mp_wide_player(i) + 0x2548) = 2;
        strcpy(G(rac3_mp_wide_settings(0, i)), "Tester");
    }
    strcpy(G(rac3_mp_wide_settings(0, 0)), "Łódź");
    const int strokes = badges[MPUI_ACCENT + MP_STROKE - 1];
    board_slots = 8;
    chat_view(0, &hud);
    CHECK(badges[MPUI_ACCENT + MP_STROKE - 1] > strokes);
    CHECK(badges[MPUI_SELF] && badges[MPUI_COMPUTER] && badges[MPUI_PAD]);
    CHECK(!hud_shown[0] && view->score_pages == 1);
    const int computers = badges[MPUI_COMPUTER];
    hidden_option = "game_score_badges";
    chat_view(0, &hud);
    CHECK(badges[MPUI_COMPUTER] == computers && view->score_pages == 1);
    hidden_option = NULL;
    clock_ms = 8000;
    board_slots = 16;
    GREF(int, 0x80180) = 1;
    chat_view(0, &hud);
    CHECK(view->score_pages == 2);
    view->page_turn = 1;
    MpBoard board = {0};
    CHECK(mp_score_read(0, &board) && board.page == 1 && board.flags);
    CHECK(board.rows.players[0].slot == 7);
    clock_ms += 4000;
    CHECK(mp_score_read(0, &board) && board.page == 0);
    board_slots = 0;
    chat_view(0, &hud);
    CHECK(hud_shown[0]);
    /* A full-height view at 4:3 and an expanded 16:9 picture. Exercise the largest roster
     * and long player text with the HUD's box, text and atlas bounds checks still enabled. */
    view_h = 448;
    for (int wide = 0; wide < 2; ++wide) {
        view_w = wide ? 682 : 512;
        GREF(int16_t, rac3_ui_frame() + 0x150) = (int16_t)view_w;
        GREF(int, camera + 0x244) = view_w - 1;
        GREF(int, camera + 0x24C) = view_h - 1;
        board_slots = 16;
        chat_view(0, &hud);
        CHECK(view->views == 1 && !hud_shown[0]);
        board_slots = 0;
        openrac_online.lines = 1;
        openrac_online.history[0].time = clock_ms;
        memset(openrac_online.history[0].text, 'w', 128);
        openrac_online.history[0].text[128] = 0;
        view->levels[0] = .55f;
        chat_view(0, &hud);
        CHECK(hud_shown[0]);
        view->editor[0].open = 1;
        strcpy(view->editor[0].text, "Łódź");
        for (int type = 0; type < 6; ++type) {
            openrac_online.input = type;
            chat_view(0, &hud);
        }
        CHECK(!hud_shown[0]);
        view->editor[0].open = 0;
    }
    CHECK(badges[MPUI_ACCENT + MP_STROKE - 1] >= 12);
    /* Four active talkers and one local console waiting for its turn. */
    openrac_online.count = 5;
    for (int i = 0; i < 5; ++i) {
        openrac_online.members[i].speaking = i != 4;
        openrac_online.members[i].session = 6 + i;
        openrac_online.members[i].team = 2;
        strcpy(openrac_online.members[i].name, "Speaker");
        view->levels[i] = (float)i * .25f;
    }
    view->waiting = 1;
    const int prior_speakers = speakers;
    chat_view(0, &hud);
    CHECK(waiting_rows == 1 && speakers == prior_speakers + 5);
    CHECK(GREF(int, HUD_FONT) == 7 && openrac_guest_sp == sizeof ram);

    /* The HUD out in a 16:9 picture's margins: the chat's names and the voice list's are whole. */
    view_w = 512;
    hud_side = 85;
    GREF(int16_t, rac3_ui_frame() + 0x150) = 512;
    GREF(int, camera + 0x244) = 511;
    openrac_online.lines = 2;
    for (int i = 0; i < 2; ++i) {
        openrac_online.history[i] = (struct openrac_chat_line){
            .sender = 7, .team = 2, .channel = 2, .quick = -1, .name = "player", .text = "hello"
        };
        openrac_online.history[i].shown = clock_ms;
    }
    const int prior_teams = teams;
    chat_view(0, &hud);
    CHECK(teams == prior_teams + 2 && speakers == prior_speakers + 10);

    /* The room is given back: the game's own text keeps its window. */
    CHECK(openrac_ui_glyph_outside((const int[4]){0x6F00, 0x8000, 0x6F80, 0x8080}, 0));
    CHECK(!openrac_ui_glyph_outside((const int[4]){0x6F00, 0x8000, 0x6F80, 0x8080}, -0x100));
    hud_side = 0;
    openrac_online.lines = 0;
}

/* Use the game's page layout, but with a known palette and one visible direction. */
static int test_ink(int team) {
    CHECK((unsigned)team < 8);
    return (int)mpui_team_ink(team);
}

/* No badge for a hidden direction, a partial name, a different team or a free-for-all. */
static void team_marks_test(void) {
    const MpHud hud = {.width = measure, .team = test_ink};
    const gaddr page = mp_panel_page(1);
    const gaddr widget = 0x5F000;
    const uint32_t id = 0x3000B;
    const gaddr entry = page + 0x1CCu + (id % 0x400u) * 8;
    GREF(uint32_t, entry) = id;
    GREF(gaddr, entry + 4) = widget;
    GREF(float, widget + 0x10) = 0.9f;
    GREF(float, widget + 0x14) = 0.1f;
    GREF(gaddr, SCORE_SETTINGS) = 0x80000;
    GREF(uint8_t, 0x8019D) = 1;
    openrac_online.match = openrac_online.active = 1;
    const gaddr name = rac3_mp_wide_settings(0, 0);
    strcpy(G(name), "Tester");
    board_slots = 1;
    const gaddr camera = OPENRAC_LDATA(39, PING_VIEW);
    GREF(int, camera + 0x248) = 224;
    GREF(int, camera + 0x24C) = 447;
    split_canvas = (Rac3SplitCanvas){.player = 1, .width = 512, .height = 224, .scale = 1};
    memset(&openrac_online.hud, 0, sizeof openrac_online.hud);
    openrac_online.hud.visible = 1;
    for (int team = 0; team < 8; ++team) {
        const uint32_t ink = mpui_team_ink(team);
        const int before_count = badges[MPUI_TEAM + team];
        GREF(int, rac3_mp_wide_player(0) + 0x2548) = team;
        GREF(uint32_t, widget + 0x38) = ink;
        GREF(uint32_t, widget + 12) = 0;
        mp_hud_radar(1, &hud);
        GREF(uint32_t, widget + 12) = 1;
        mp_hud_radar(0, &hud);
        mp_hud_name(&hud, 100, 60, 1, ink, name, 3, 1);
        mp_hud_name(&hud, 100, 60, 1, ink, GUEST_RAM_SIZE - 1, -1, 1);
        mp_hud_name(&hud, 100, 60, 1, mpui_team_ink((team + 1) % 8), name, -1, 1);
        CHECK(badges[MPUI_TEAM + team] == before_count);
        mp_hud_radar(1, &hud);
        CHECK(badges[MPUI_TEAM + team] == before_count + 1);
        mp_hud_name(&hud, 100, 60, 1, ink, name, -1, 1);
        CHECK(badges[MPUI_TEAM + team] == before_count + 2);
        GREF(uint8_t, 0x8019D) = 0;
        mp_hud_radar(1, &hud);
        mp_hud_name(&hud, 100, 60, 1, ink, name, 6, 1);
        CHECK(badges[MPUI_TEAM + team] == before_count + 2);
        GREF(uint8_t, 0x8019D) = 1;
    }
}

int main(void) {
    PingCamera camera;
    CHECK(!mp_ping_camera(&camera));
    const gaddr view = OPENRAC_LDATA(39, PING_VIEW);
    const gaddr rows = OPENRAC_LDATA(39, PING_ROWS);
    for (int i = 0; i < 3; ++i) {
        GREF(float, rows - 0x20 + 4 * i) = 512;
    }
    GREF(float, rows) = 1;
    GREF(float, rows + 0x14) = 1;
    GREF(float, rows + 0x28) = 1;
    GREF(int16_t, rac3_ui_frame() + 0x150) = 512;
    GREF(int16_t, rac3_ui_frame() + 0x152) = 448;
    GREF(float, view + 0xB0) = GREF(float, view + 0xB4) = 1;
    GREF(int, view + 0x244) = 511;
    GREF(int, view + 0x24C) = 447;
    CHECK(mp_ping_camera(&camera) && camera.width == 512 && camera.height == 448);
    trace_test(camera);
    split_test();
    hud_test(camera);
    chat_test();
    team_marks_test();
    return 0;
}
