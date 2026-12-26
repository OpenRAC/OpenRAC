/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Team markers in the active map's reticle pass. Draw directly with the
 * game's marker and label routines, leaving its fourteen owner slots alone. */
#include <math.h>
#include <rac3_version.h>
#include <stdlib.h>
#include <string.h>

#include "../../common/lib/ui_state.h"
#include "mp_hud_panel.h"
#include "mp_ping.h"
#include "mp_text.h"
#include "mp_wide.h"
#include "mpui/words.h"
#include "openrac/ee.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/mp_badges.h"
#include "rac3_screen.h"
#include "split_view.h"
#include "ui_adapter.h"

/* The height of the game's own view of two players, which its HUD keeps. */
#define SPLIT_HUD_HEIGHT 224.0f

#define PING_HIT RAC3_LADDR(39, 0x0025F740u)
#define PING_MOBYS RAC3_LADDR(39, 0x0024BF5Cu)
#define PING_FONT RAC3_MADDR(0x00241470u)
#define PING_ROWS RAC3_LADDR(39, 0x0024DE20u)
#define PING_VIEW RAC3_LADDR(39, 0x0025D6C0u)

static float dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static int unit(const float v[3]) {
    const float norm = dot(v, v);
    return norm > 0.98f && norm < 1.02f;
}

/* Even a dead player and a spectator have a scissor. Chat needs neither
 * the ray nor a valid aim, hero, team or ping capability. */
int mp_hud_size(float* w, float* h) {
    Rac3SplitCanvas split;

    /* A split-screen view's 2D has a canvas of its own (split_view.h). */
    if (rac3_split_canvas(&split)) {
        *w = split.width;
        *h = split.height;
        return 1;
    }

    const gaddr view = OPENRAC_LDATA(39, PING_VIEW);
    if (!view || view > GUEST_RAM_SIZE - 0x250u) {
        return 0;
    }
    const gaddr frame = rac3_ui_frame();
    const int width = GREF(int16_t, frame + 0x150), height = GREF(int16_t, frame + 0x152);
    *w = (float)GREF(int, view + 0x244) - (float)GREF(int, view + 0x240) + 1;
    *h = (float)GREF(int, view + 0x24C) - (float)GREF(int, view + 0x248) + 1;
    if (*w < 128 || *w > width || width > 1024 || *h < 96 || *h > height || height > 1024) {
        return 0;
    }

    return 1;
}

float mp_hud_side(float width) {
    Rac3SplitCanvas split;

    /* A split-screen view goes on past its canvas on both sides. */
    if (rac3_split_canvas(&split)) {
        return split.side;
    }

    return width == 512 ? (float)openrac_game_hud_side() : 0;
}

/* The team flag belongs to the current map's settings, as in mp_score_read. */
static int team_hud(void) {
    if (!openrac_online.active || !openrac_online.match || !openrac_online.hud.visible) {
        return 0;
    }
    const gaddr gs = GREF(gaddr, RAC3_MADDR(0x00241640u));
    return gs && gs <= GUEST_RAM_SIZE - 0x19Eu && GREF(uint8_t, gs + 0x19Du);
}

/* The current GUI page's table, as in frontbin func_003E66A0. Only read visible elements. */
uint32_t mp_hud_element(uint32_t page, uint32_t id) {
    const unsigned count = 0x400;
    const gaddr table = 0x1CCu;
    if (!page || page > GUEST_RAM_SIZE - table - count * 8u || (page & 3u)) {
        return 0;
    }
    for (unsigned n = 0; n < count; ++n) {
        const unsigned place = (id + (id % (count - 1) + 1) * n) % count;
        const gaddr entry = page + table + 8 * place;
        const gaddr item = GREF(gaddr, entry + 4);
        if (!item) {
            break;
        }
        if (GREF(uint32_t, entry) == id) {
            /* func_003EDC80 skips elements without the visible flag. */
            if (item > GUEST_RAM_SIZE - 0x54u || (item & 3u) || !(GREF(uint32_t, item + 12) & 1u)) {
                return 0;
            }
            return item;
        }
    }
    return 0;
}

/* Match the map's palette regardless of the current fade. */
static int team_tint(const MpHud* hud, int team, uint32_t ink) {
    return (ink >> 24) && (unsigned)team < 8 && !(((uint32_t)hud->team(team) ^ ink) & 0xFFFFFFu);
}

void mp_hud_radar(int local, const MpHud* hud) {
    float w, h;
    if ((unsigned)local >= 2 || !team_hud() || !mp_hud_size(&w, &h)) {
        return;
    }
    const gaddr page = mp_panel_page(local);
    if (!page) {
        return;
    }
    uint32_t palette[8];
    int ready = 0;
    Rac3SplitCanvas split;
    const int views = rac3_split_canvas(&split) ? 2 : 1;
    const float size = views == 2 ? 11 : 15;
    float corner_x, corner_y;
    rac3_ui_view_corner(&corner_x, &corner_y);
    /* The radar goes out to the right with the rest of the HUD (hud.c). */
    const float side = mp_hud_side(w);
    /* RADAR_LABEL in mp_wide.c advances once for each visible direction, not for every slot. */
    for (unsigned id = 0x30004u; id <= 0x3000Bu; ++id) {
        const gaddr item = mp_hud_element(page, id);
        if (!item) {
            continue;
        }
        /* func_003EDB68 uses fractions of the local view. Keep the arrow tip clear. */
        const float x = GREF(float, item + 0x10u) * w;
        float y = GREF(float, item + 0x14u) * h;
        /* In a split screen the HUD is as high as the game's own view, at the view's bottom. */
        if (views == 2) {
            y = h - (1 - GREF(float, item + 0x14u)) * SPLIT_HUD_HEIGHT;
        }
        if (!(x >= 0 && x <= w && y >= 0 && y <= h)) {
            continue;
        }
        /* Fetch the palette once per view, only when a direction is on screen. */
        if (!ready) {
            for (int i = 0; i < 8; ++i) {
                palette[i] = (uint32_t)hud->team(i) & 0xFFFFFFu;
            }
            ready = 1;
        }
        /* The first sprite corner (func_003EF288) or the model tint (func_003EFF18). */
        const uint32_t sprite = GREF(uint32_t, item + 0x38u);
        const uint32_t model = GREF(uint32_t, item + 0x50u);
        for (int team = 0; team < 8; ++team) {
            const uint32_t ink = (sprite & 0xFFFFFFu) == palette[team] ? sprite : model;
            if ((ink >> 24) && (ink & 0xFFFFFFu) == palette[team]) {
                const float bx = fminf(w - size, fmaxf(size, x + (x < w / 2 ? size : -size)));
                const float by = fminf(h - size, fmaxf(size, y));
                openrac_mp_badge(MPUI_TEAM + team, corner_x + bx + side, corner_y + by, size, ink);
                break;
            }
        }
    }
}

/* Names are sixteen-byte fields in the map settings. A matching tint disambiguates namesakes. */
static int printed_team(const MpHud* hud, gaddr text, int length, uint32_t ink) {
    const int slots = rac3_mp_wide_slots();
    for (int slot = 0; slot < slots && slot < PING_SLOTS; ++slot) {
        const gaddr name = rac3_mp_wide_settings(0, slot);
        if (!name || name > GUEST_RAM_SIZE - 16 || strnlen(G(name), 16) != (size_t)length
            || memcmp(G(name), G(text), (size_t)length)) {
            continue;
        }
        const gaddr hero = rac3_mp_wide_player(slot);
        if (hero && hero <= GUEST_RAM_SIZE - 0x254Cu && !(hero & 3u)) {
            const int team = GREF(int, hero + 0x2548u);
            if (team_tint(hud, team, ink)) {
                return team;
            }
        }
    }
    return -1;
}

void mp_hud_name(
    const MpHud* hud,
    float x,
    float y,
    float scale,
    uint32_t ink,
    uint32_t text,
    int length,
    int align
) {
    float w, h;
    if (!team_hud() || !text || text > GUEST_RAM_SIZE - 17 || !(ink >> 24)
        || !(scale > 0 && scale <= 4) || (unsigned)align > 8 || !mp_hud_size(&w, &h)) {
        return;
    }
    Rac3SplitCanvas split;
    const int views = rac3_split_canvas(&split) ? 2 : 1;
    const int local = views == 2 ? split.player : 0;
    float corner_x, corner_y;
    rac3_ui_view_corner(&corner_x, &corner_y);
    const struct openrac_match_hud* overlay = &openrac_online.hud;
    if (overlay->editor[local].open || overlay->scores[local]
        || openrac_online.ping.selection[local]) {
        return;
    }
    const int n = (int)strnlen(G(text), length >= 0 && length <= 16 ? (size_t)length : 17);
    if (!n || n > 16) {
        return;
    }
    const int team = printed_team(hud, text, n, ink);
    if (team < 0) {
        return;
    }
    /* FontPrint (func_0038E7E8) has three columns of alignment for each vertical anchor. */
    const float width = (float)hud->width((int)text, n, scale);
    const float size = views == 2 ? 11 : 15;
    const float left = x - (align % 3) * width * 0.5f;
    const float cy = y + (1 - align / 3) * size * 0.5f;
    const float cx = left >= size ? left - size * 0.5f : left + width + size * 0.5f;
    /* A line of the HUD may stand out beside a split-screen view's canvas. */
    const float out = views == 2 ? split.side : 0, below = views == 2 ? split.down : 0;
    if (width > 0 && cx >= size / 2 - out && cx <= w - size / 2 + out && cy >= size / 2
        && cy <= h - size / 2 + below) {
        openrac_mp_badge(MPUI_TEAM + team, corner_x + cx, corner_y + cy, size, ink);
    }
}

/* BuildViewMatrices and func_L39_005872D8 leave the eye, camera rows and
 * lens read by profile.cpp. The next local view will replace all three. */
int mp_ping_camera(PingCamera* c) {
    const gaddr rows = OPENRAC_LDATA(39, PING_ROWS);
    const gaddr view = OPENRAC_LDATA(39, PING_VIEW);
    if (rows < 0x20u || rows > GUEST_RAM_SIZE - 0x30u || !view || view > GUEST_RAM_SIZE - 0x250u) {
        return 0;
    }
    memcpy(c->eye, G(rows - 0x20u), sizeof c->eye);
    for (int i = 0; i < 3; i++) {
        if (!(c->eye[i] >= 0 && c->eye[i] < 1024)) {
            return 0;
        }
        c->forward[i] = GREF(float, rows + 4u * i);
        c->left[i] = GREF(float, rows + 0x10u + 4u * i);
        c->up[i] = GREF(float, rows + 0x20u + 4u * i);
    }
    rac3_ui_view_corner(&c->corner_x, &c->corner_y);
    if (!mp_hud_size(&c->width, &c->height)) {
        return 0;
    }
    const gaddr frame = rac3_ui_frame();
    const int width = GREF(int16_t, frame + 0x150), height = GREF(int16_t, frame + 0x152);

    /* As in split_views.cpp's view_camera, a split view keeps the vertical
     * tangent. Its horizontal angle follows the view's share of the picture.
     * Widescreen exposes more native pixels either side of the 4:3 centre. */
    c->ty = GREF(float, view + 0xB4);
    Rac3SplitCanvas split;
    c->split = rac3_split_canvas(&split);
    if (c->split) {
        float left, right;
        rac3_view_sides(&left, &right);
        /* The angle across the canvas alone, of a view that goes on beside it. */
        c->tx = c->ty * (4.0f / 3.0f) * (c->width / width)
                / ((c->height / 2 + split.down) * 2 / height);
        c->out = (right - left) / split.scale / 2 - c->width / 2;
    } else if (c->height != height || c->width != width) {
        c->tx = c->ty * (4.0f / 3.0f) * (c->width / width) / (c->height / height);
    } else {
        const float opened = openrac_game_view_opened();
        c->tx = GREF(float, view + 0xB0) * opened;
        c->ty *= opened;
    }
    c->side = mp_hud_side(c->width);
    if (!c->split) {
        c->out = c->side;
    }
    return unit(c->forward) && unit(c->left) && unit(c->up) && c->tx > 0.01f && c->tx < 20
           && c->ty > 0.01f && c->ty < 20;
}

/* coll_line rejects either endpoint outside the 1024-unit collision cube.
 * A 512-unit ray crosses at most 222 cells, including a diagonal. */
static int ray_end(const PingCamera* c, float end[4]) {
    float length = 512;
    if (!unit(c->forward)) {
        return 0;
    }
    for (int i = 0; i < 3; i++) {
        const float p = c->eye[i], d = c->forward[i];
        if (!(p >= 0 && p < 1024)) {
            return 0;
        }
        if (fabsf(d) > 0.00001f) {
            length = fminf(length, ((d > 0 ? 1023.99f : 0.01f) - p) / d);
        }
    }
    for (int i = 0; i < 3; i++) {
        end[i] = c->eye[i] + c->forward[i] * length;
    }
    end[3] = 1;
    return length > 0.01f;
}

static int quantize(const float position[3], PingPoint* point) {
    for (int i = 0; i < 3; i++) {
        if (!(position[i] >= 0 && position[i] <= 1024)) {
            return 0;
        }
        point->xyz[i] = (uint16_t)(position[i] * PING_SCALE + 0.5f);
    }
    return 1;
}

/* func_L39_005A12B8 installs the eight 2 KiB collision entries and their
 * tags at hit+4/+8. Even a miss advances hit+0x10 and stamps moby+0xA0.
 * Save every write made by func_003D3CB0 and its animated collision helper.
 * As in func_L39_00635270, no damage record is supplied, so there is no
 * contact publication or write to the moby's damage index. */
int mp_ping_trace(const PingCamera* camera, rac3_coll_line_fn line, int skip, PingPoint* point) {
    float end[4];
    if (!ray_end(camera, end)) {
        return 0;
    }
    const gaddr hit = OPENRAC_LDATA(39, PING_HIT);
    const gaddr pool = OPENRAC_LDATA(39, PING_MOBYS);
    if (!hit || hit > GUEST_RAM_SIZE - 0x80 || !pool || pool > GUEST_RAM_SIZE - 12) {
        return 0;
    }
    const gaddr first = GREF(gaddr, pool), last = GREF(gaddr, pool + 8);
    const gaddr cache = GREF(gaddr, hit + 4), tags = GREF(gaddr, hit + 8);
    if (!first || first > last || last > GUEST_RAM_SIZE - 256 || (last - first) % 256 || !cache
        || cache > GUEST_RAM_SIZE - 0x4000 || !tags || tags > GUEST_RAM_SIZE - 64
        || GREF(unsigned, hit + 12) >= 8 || !GREF(gaddr, hit)) {
        return 0;
    }

    /* Only the game thread runs a view. Keep the large save off the thread stack. */
    static struct {
        uint8_t scratch[GUEST_SCRATCHPAD_SIZE], result[128], cache[0x4000], tags[64];
        openrac_vu0_state vu;
    } saved;

    const unsigned count = (last - first) / 256 + 1;
    uint32_t* stamps = malloc(count * sizeof *stamps);
    if (!stamps) {
        return 0;
    }
    GFRAME(ray, 32);
    uint8_t arguments[32];
    memcpy(arguments, G(ray), sizeof arguments);
    memcpy(G(ray), camera->eye, 12);
    GREF(float, ray + 12) = 1;
    memcpy(G(ray + 16), end, sizeof end);
    memcpy(saved.scratch, G(GUEST_SCRATCHPAD), sizeof saved.scratch);
    memcpy(saved.result, G(hit), sizeof saved.result);
    memcpy(saved.cache, G(cache), sizeof saved.cache);
    memcpy(saved.tags, G(tags), sizeof saved.tags);
    saved.vu = openrac_vu0;
    for (unsigned i = 0; i < count; i++) {
        stamps[i] = GREF(uint32_t, first + 256 * i + 0xA0);
    }

    const int found = line((int)ray, (int)(ray + 16), 0x82, skip, 0);
    float position[3];
    memcpy(position, G(hit + 0x20), sizeof position);

    for (unsigned i = 0; i < count; i++) {
        GREF(uint32_t, first + 256 * i + 0xA0) = stamps[i];
    }
    free(stamps);
    openrac_vu0 = saved.vu;
    memcpy(G(tags), saved.tags, sizeof saved.tags);
    memcpy(G(cache), saved.cache, sizeof saved.cache);
    memcpy(G(hit), saved.result, sizeof saved.result);
    memcpy(G(GUEST_SCRATCHPAD), saved.scratch, sizeof saved.scratch);
    memcpy(G(ray), arguments, sizeof arguments);
    return found && quantize(position, point);
}

/* The centred, single-sprite form of func_L01_003F6F20's 0x40-byte marker.
 * func_00385398 obtains its texture from the map and calls DrawRotatedSprite. */
typedef struct {
    float point[4], scale;
    uint32_t colour;
    int texture;
    float angle;
    int owner, flags;
    float step;
    int kind;
    float sx, sy, width, height;
} Reticle;

_Static_assert(sizeof(Reticle) == 64, "reticle record size");

/* func_00381FF0 returns the disc's own string in the active language.
 * Its missing-text sentinel is printable but never a useful caption. */
const char* mp_hud_caption(const MpHud* hud, int id, const char* fallback) {
    const gaddr at = (gaddr)hud->text(id);
    if (!at || at > GUEST_RAM_SIZE - 128 || !GREF(uint8_t, at)) {
        return fallback;
    }
    const char* text = G(at);
    return memchr(text, 0, 128) && strcmp(text, "Paradox ERR") ? text : fallback;
}

typedef struct {
    int texture;
    uint32_t rgb;
    int message;
    const char* fallback;
} PingStyle;

/* Location, Enemies, Help and Items are short disc captions. Only the
 * presentation changes. Keep the original four ids and target textures. */
static const PingStyle styles[] = {
    {0x26, 0x66CCFF, 0x10FC, "Go here"},
    {0x21, 0x0F0FFF, 0x0117, "Enemy here"},
    {0x24, 0xFF0000, 0x0106, "Need help"},
    {0x23, 0x0FFF0F, 0x0105, "Item here"},
};

typedef struct {
    const MpHud* game;
    float scale;
} PingHud;

/* Direct draw in the active scissor, without consuming a slot in the
 * game's shared reticle queue. The maps supply their own texture lookup. */
void mp_hud_icon(mp_ping_marker draw, int texture, uint32_t colour, float x, float y, float size) {
    GFRAME(record, sizeof(Reticle));
    const Reticle marker =
        {.scale = size / 40.0f,
         .colour = colour,
         .texture = texture,
         .kind = 2,
         .width = 40,
         .height = 40};
    memcpy(G(record), &marker, sizeof marker);
    draw((int)record, x, y);
}

static void icon(const PingHud* hud, int kind, float x, float y, float size, int alpha) {
    const PingStyle* style = &styles[kind];
    mp_hud_icon(
        hud->game->marker,
        style->texture,
        style->rgb | ((uint32_t)alpha << 24),
        x,
        y,
        size * hud->scale
    );
}

/* The player name font from func_L39_00635270. As in the weapon
 * selector (func_00394620), shrink the selected name to 80 pixels,
 * print it in gold and use a two-pixel shadow. */
static void label(const PingHud* hud, int kind, float x, float y, int alpha, int wheel) {
    const PingStyle* style = &styles[kind];
    const char* line = mp_hud_caption(hud->game, style->message, style->fallback);
    GFRAME(text, 128);
    const int n = (int)strlen(line);
    memcpy(G(text), line, (size_t)n + 1);
    const float size = (wheel ? 0.8f : 0.55f) * hud->scale;
    const float width = (float)hud->game->width((int)text, n, size);
    const float max_w = 80 * hud->scale;
    const float shadow = wheel ? 2 * hud->scale : 1.0f;
    const uint32_t opacity = (uint32_t)alpha << 24;
    hud->game->print(
        x,
        y,
        width > max_w ? size * max_w / width : size,
        size * 1.0769231f,
        (int)((wheel ? 0x66CCFFu : style->rgb) | opacity),
        (int)text,
        n,
        1,
        1,
        opacity,
        shadow,
        shadow
    );
}

/* The four-way quick-select draw (func_00395478) centres the 30-pixel
 * sprites on (129, 208), 43 pixels apart from the centre. Keep its left
 * anchor so the player can still aim. The caption sits at y = 285. */
static void wheel(const PingHud* hud, const PingCamera* camera, int selection, int64_t now) {
    static const int offsets[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
    const float s = hud->scale;
    const float cx = 129 * s - camera->side, cy = camera->height / 2 - 16 * s;
    for (int i = 0; i < 4; ++i) {
        const float x = cx + offsets[i][0] * 43 * s, y = cy + offsets[i][1] * 43 * s;
        const PingStyle* style = &styles[i];
        const int focused = selection == i;
        const uint32_t colour =
            focused ? (((now / 267) & 1) ? 0x80FFFFFFu : 0x706EC8FFu) : style->rgb | 0x40000000u;
        mp_hud_icon(hud->game->marker, style->texture, 0x50000000u, x + 2 * s, y + 2 * s, 30 * s);
        mp_hud_icon(hud->game->marker, style->texture, colour, x, y, 30 * s);
    }
    label(hud, selection, cx, cy + 77 * s, 128, 1);
    const char* prompt = openrac_online.input == 5   ? "Swipe and release"
                         : openrac_online.input == 4 ? "Arrows then release"
                                                     : "Right stick then release";
    GFRAME(text, 128);
    mp_text_hud((char*)G(text), 128, openrac_say(prompt), openrac_online.hud.glyphs);
    const int n = (int)strlen((const char*)G(text));
    const float size = .59f * s;
    const float width = (float)hud->game->width((int)text, n, size);
    const float sx = width > 168 * s ? size * 168 * s / width : size;
    hud->game
        ->print(cx, cy + 95 * s, sx, size, (int)0x8066CCFFu, (int)text, n, 1, 1, 0x80000000u, 1, 1);
}

/* Project against this player's optical axis. Behind the eye, keep the
 * bearing instead of mirroring it. An exactly rearward point goes below. */
static int project(const PingCamera* c, PingPoint point, float margin, float* x, float* y) {
    float delta[3];
    for (int i = 0; i < 3; i++) {
        delta[i] = point.xyz[i] / (float)PING_SCALE - c->eye[i];
    }
    const float depth = dot(c->forward, delta);
    const float half_w = c->width / 2, half_h = c->height / 2;
    const float dx = -dot(c->left, delta) * half_w / c->tx;
    float dy = -dot(c->up, delta) * half_h / c->ty;
    if (depth <= 0 && fabsf(dx) + fabsf(dy) < 0.001f) {
        dy = 1;
    }
    const float edge = fmaxf(fabsf(dx) / (half_w + c->out - margin), fabsf(dy) / (half_h - margin));
    const float divisor = fmaxf(fmaxf(depth, edge), 0.00001f);
    *x = half_w + dx / divisor;
    *y = half_h + dy / divisor;
    return depth <= edge;
}

void mp_ping_draw(
    const PingCamera* camera,
    const PingMarker* markers,
    int64_t now,
    int selection,
    int touch,
    const MpHud* game
) {
    const float w = camera->width, h = camera->height;
    const PingHud hud = {game, camera->split ? 0.75f : 1.0f};
    const int saved = GREF(int, PING_FONT);
    int labels = 0;

    openrac_ui_room(camera->out);

    /* Hiding markers leaves the ping wheel and touch control available. */
    const int count = openrac_game_option("game_ping_markers", 1) ? PING_SLOTS * PING_LIMIT : 0;
    for (int i = 0; i < count; i++) {
        const PingMarker* m = markers + i;
        if (!m->id || m->expires <= now) {
            continue;
        }
        const int64_t left = m->expires - now;
        const int alpha = left >= 750 ? 128 : (int)(left * 128 / 750);
        float x, y;
        const int edge = project(camera, m->point, 16 * hud.scale, &x, &y);
        icon(&hud, m->kind, x, y, edge ? 21 : 28, alpha);
        const struct openrac_online_seat* seat = &openrac_online.seats[i / PING_LIMIT];
        if (seat->session && seat->session == m->session && (unsigned)seat->team < 8) {
            const float offset = (x < w / 2 ? 17 : -17) * hud.scale;
            const unsigned ink = (mpui_team_ink(seat->team) & 0xFFFFFFu) | ((unsigned)alpha << 24);
            openrac_mp_badge(
                MPUI_TEAM + seat->team,
                camera->corner_x + x + offset,
                camera->corner_y + y,
                13 * hud.scale,
                ink
            );
        }
        if (!edge && !selection && left > PING_LIFE_MS - 2000) {
            if (!labels++) {
                game->font(1);
            }
            x = fminf(w + camera->out - 46 * hud.scale, fmaxf(46 * hud.scale - camera->out, x));
            label(&hud, m->kind, x, y + (y < 40 ? 16 : -26) * hud.scale, alpha, 0);
        }
    }
    if (touch) {
        icon(&hud, 0, w * 0.32f, h * 0.09f, 36, 112);
    }
    if (selection > 0 && selection <= 4) {
        if (!labels++) {
            game->font(1);
        }
        wheel(&hud, camera, selection - 1, now);
    }
    if (labels) {
        game->font(saved);
    }
    openrac_ui_room(0);
}
