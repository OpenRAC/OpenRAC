/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Team markers in the active map's reticle pass. Draw directly with the
 * game's marker and label routines, leaving its fourteen owner slots alone. */
#include <math.h>
#include <rac3_version.h>
#include <stdlib.h>
#include <string.h>

#include "mp_ping.h"
#include "openrac/ee.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "ui_adapter.h"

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
    if (!mp_hud_size(&c->width, &c->height)) {
        return 0;
    }
    const gaddr frame = rac3_ui_frame();
    const int width = GREF(int16_t, frame + 0x150), height = GREF(int16_t, frame + 0x152);

    /* As in split_views.cpp's view_camera, a split view keeps the vertical
     * tangent. Its horizontal angle follows the view's share of the picture.
     * Widescreen exposes more native pixels either side of the 4:3 centre. */
    c->ty = GREF(float, view + 0xB4);
    if (c->height != height || c->width != width) {
        c->tx = c->ty * (4.0f / 3.0f) * (c->width / width) / (c->height / height);
    } else {
        const float opened = openrac_game_view_opened();
        c->tx = GREF(float, view + 0xB0) * opened;
        c->ty *= opened;
    }
    c->side = c->width == 512 ? (float)openrac_game_hud_side() : 0;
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
    const float edge =
        fmaxf(fabsf(dx) / (half_w + c->side - margin), fabsf(dy) / (half_h - margin));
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
    const PingHud hud = {game, h < 300 ? 0.75f : 1.0f};
    const int saved = GREF(int, PING_FONT);
    int labels = 0;
    for (int i = 0; i < PING_SLOTS * PING_LIMIT; i++) {
        const PingMarker* m = markers + i;
        if (!m->id || m->expires <= now) {
            continue;
        }
        const int64_t left = m->expires - now;
        const int alpha = left >= 750 ? 128 : (int)(left * 128 / 750);
        float x, y;
        const int edge = project(camera, m->point, 16 * hud.scale, &x, &y);
        icon(&hud, m->kind, x, y, edge ? 21 : 28, alpha);
        if (!edge && !selection && left > PING_LIFE_MS - 2000) {
            if (!labels++) {
                game->font(1);
            }
            x = fminf(w + camera->side - 46 * hud.scale, fmaxf(46 * hud.scale - camera->side, x));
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
}
