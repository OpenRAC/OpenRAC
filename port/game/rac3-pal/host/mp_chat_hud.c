/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The lobby program is gone during a match. Use the resident copies of
 * FontPrint and DrawFlatBox in each player's reticle pass, alongside the
 * game's own kill and departure lines, and the map's own panels
 * (mp_hud_panel.c): the pause menu's frame for Players, the network-error
 * box for notices and the composer. */
#include <math.h>
#include <rac3_version.h>
#include <stdio.h>
#include <string.h>

#include "mp_card.h"
#include "mp_hud_panel.h"
#include "mp_ping.h"
#include "mp_text.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

#define HUD_FONT RAC3_MADDR(0x00241470u)
#define GOLD MP_PANEL_NORMAL
#define WHITE 0x80FFFFFFu
#define SELECTED MP_PANEL_SELECTED
#define FOCUS 0x402299DEu    /* the pause menu's highlight (func_L39_005E3C18) */
#define KILL_INK 0x90FFFFFFu /* func_L39_0066FC08's kill lines */
#define LEFT_INK 0xB080FFFFu /* func_L39_006702A0's departure lines */

typedef struct {
    const MpHud* game;
    struct openrac_chat_editor* edit;
    struct openrac_chat_hit* hits;
    int local, views;
    float w, h, scale;
} View;

static int setting(const char* name, int initial, int lo, int hi) {
    const int v = openrac_game_option(name, initial);
    return v < lo ? lo : v > hi ? hi : v;
}

static void convert(char out[129], const char* utf8) {
    mp_text_hud(out, 129, utf8, openrac_online.hud.glyphs);
}

/* FontPrint uses the selected font's kerning. Keep the natural height when
 * a long localised caption must fit a key or the right edge of a view. */
static float hud_label(
    const View* v,
    const char* text,
    float x,
    float y,
    float limit,
    float scale,
    uint32_t colour,
    int centre
) {
    if (!*text || limit <= 0) {
        return 0;
    }
    GFRAME(str, 256);
    const size_t n = strlen(text);
    if (n >= 256) {
        return 0;
    }
    memcpy(G(str), text, n + 1);
    const float width = (float)v->game->width((int)str, (int)n, scale);
    const float sx = width > limit ? scale * limit / width : scale;
    const float used = fminf(width, limit);
    const unsigned shadow = colour & 0xFF000000u;
    v->game->print(
        centre ? x : x + used * 0.5f,
        y,
        sx,
        scale * 1.0769231f,
        (int)colour,
        (int)str,
        (int)n,
        1,
        1,
        shadow,
        1,
        1
    );
    return used;
}

static void strip(const View* v, float x, float y, float w, float h, unsigned colour) {
    v->game->box(
        (int)(y - h * 0.5f), (int)(y + h * 0.5f), (int)(x - w * 0.5f), (int)(x + w * 0.5f), colour
    );
}

/* Publish the same geometry SDL will test. Player two's y is relative to
 * their half until this point, as it is for every draw in func_L39_00588CE0. */
static void hit(const View* v, int action, float x, float y, float w, float h) {
    const float height = v->views * v->h;
    v->hits[action] = (struct openrac_chat_hit){x / v->w,
                                                (y + v->local * v->h) / height,
                                                w / (2 * v->w),
                                                h / (2 * height)};
}

static void button(
    const View* v, int action, const char* text, float x, float y, float w, float h, int selected
) {
    hit(v, action, x, y, w, h);
    if (selected) {
        strip(v, x, y, w - 1, h - 1, FOCUS);
    }
    hud_label(v, text, x, y, w - 4, 0.68f * v->scale, selected ? SELECTED : GOLD, 1);
}

/* FontPrint as func_L39_006702A0 calls it: left-aligned from the top, with
 * the game's shadow. A row wider than `limit` is narrowed to fit. */
static float line_print(
    const View* v, const char* text, float x, float y, float limit, float scale, uint32_t colour
) {
    const size_t n = strlen(text);
    if (!n || n >= 256 || limit <= 0) {
        return 0;
    }
    GFRAME(str, 256);
    memcpy(G(str), text, n + 1);
    const float width = (float)v->game->width((int)str, (int)n, scale);
    const float sx = width > limit ? scale * limit / width : scale;
    v->game->print(x, y, sx, scale, (int)colour, (int)str, (int)n, 0, 0, 0x80000000u, 0, 0);
    return fminf(width, limit);
}

/* The map's kill lines (func_L39_0066FC08: x 15 from y 390, 15 apart at
 * scale 1; 162, 12 and 0.68 in a split view) and departure lines
 * (func_L39_006702A0) stack up from the same place. Chat continues the
 * same rows upward, in the same font, size and shadow, without a box:
 * the sender in their team's colour, the text in the kill lines' white and
 * the port's own notices in the departure lines' gold. `last` is the top of
 * the lowest row. History is indexed by message, including a long message's
 * continuation. */
static void feed(const View* v, float last, float top) {
    struct openrac_chat_editor* c = v->edit;
    const int only = openrac_game_option("game_quick_only", 0);
    const int duration = setting("game_chat_seconds", 8, 2, 30) * 1000;
    const int64_t now = openrac_online.now();
    const float size = setting("game_chat_size", 100, 75, 160) / 100.0f;
    const float pitch = (v->views == 2 ? 12 : 15) * size;
    const float scale = (v->views == 2 ? 0.68f : 1.0f) * size;
    const float left = c->open ? v->w * 0.1f : 15;
    const float width = !c->open && openrac_online.hud.voice ? v->w * 0.64f : v->w - 2 * left;
    const int limit = c->open ? 64 : setting("game_chat_lines", 5, 1, 10);
    const int bg = setting("game_chat_background", 0, 0, 100);
    int count = 0, indices[64];
    for (int i = openrac_online.lines - 1; i >= 0 && count < limit; --i) {
        const struct openrac_chat_line* line = openrac_online.history + i;
        if (!c->open && now - line->time >= duration) {
            break;
        }
        if (!only || !line->sender || line->quick >= 0) {
            indices[count++] = i;
        }
    }
    if (c->offset >= count) {
        c->offset = count ? count - 1 : 0;
    }
    float y = last;
    for (int i = c->offset; i < count && y >= top; ++i) {
        const struct openrac_chat_line* line = openrac_online.history + indices[i];
        const int64_t left_ms = duration - (now - line->time);
        const unsigned fade = c->open || left_ms >= 1000 ? 256 : (unsigned)left_ms * 256 / 1000;
        char body[129], name[129], prefix[192];
        convert(body, line->text);
        convert(name, line->name);
        const int team = (unsigned)line->team < 8;
        const unsigned ink = team ? (unsigned)v->game->team(line->team) : GOLD;
        snprintf(
            prefix,
            sizeof prefix,
            "%s%s%s: ",
            line->channel == 2 ? mp_hud_caption(v->game, 0x1631, "TEAM") : "",
            line->channel == 2 ? " " : "",
            name
        );
        const unsigned body_ink = line->sender ? KILL_INK : LEFT_INK;
        const unsigned body_alpha = ((body_ink >> 24) * fade / 256) << 24;
        const unsigned name_alpha = ((ink >> 24) * fade / 256) << 24;

        /* Split long lines at a printable boundary, keeping two-byte letters
         * together. A single history item is always readable in its entirety. */
        const int length = (int)strlen(body);
        const int per_row = (int)(width / (9 * scale));
        int last_at = length;
        while (last_at > per_row && y - pitch >= top) {
            int at = 0;
            while (at < last_at - per_row) {
                at += (unsigned char)body[at] >= 128 ? 2 : 1;
            }
            if (!c->open && bg) {
                strip(
                    v,
                    left + width / 2,
                    y + pitch / 2,
                    width,
                    pitch,
                    (fade * bg / 400 << 24) | 0x241810u
                );
            }
            line_print(
                v, body + at, left + 10, y, width - 10, scale, body_alpha | (body_ink & 0xFFFFFF)
            );
            body[at] = 0;
            last_at = at;
            y -= pitch;
        }
        if (!c->open && bg) {
            strip(
                v,
                left + width / 2,
                y + pitch / 2,
                width,
                pitch,
                (fade * bg / 400 << 24) | 0x241810u
            );
        }
        const float used =
            line->sender
                ? line_print(v, prefix, left, y, width * 0.4f, scale, name_alpha | (ink & 0xFFFFFF))
                : 0;
        line_print(
            v, body, left + used, y, width - used, scale, body_alpha | (body_ink & 0xFFFFFF)
        );
        y -= pitch;
    }
}

/* The four rows from func_L39_006AA0F0 and the six captions from
 * func_L39_006AB098. The map uses the console's cached keys, including
 * alternate character pages. */
static void keyboard(const View* v, float y, float pitch) {
    const struct openrac_chat_editor* c = v->edit;
    const float mid = v->w / 2, w = v->w * 0.8f;
    static const int counts[] = {12, 12, 11, 10};
    int k = 0;
    for (int row = 0; row < 4; row++) {
        const float step = w / 12;
        for (int i = 0; i < counts[row]; ++i, ++k) {
            char key[129];
            convert(key, openrac_online.hud.keys[c->page][k]);
            button(
                v,
                k,
                key,
                mid + (i - (counts[row] - 1) * 0.5f) * step,
                y + row * pitch,
                step,
                pitch,
                c->choice == k
            );
        }
    }
    static const int ids[] = {0x11C4, 0x11C3, 0x11C2, 0x1397, 0x1396, 0x1398};
    static const char* const captions[] = {"SHIFT", "CAPS", "SPACE", "DONE", "DEL", "CANCEL"};
    for (int i = 0; i < 6; i++) {
        const int id = OPENRAC_CHAT_SHIFT + i;
        button(
            v,
            id,
            mp_hud_caption(v->game, ids[i], captions[i]),
            mid + (i - 2.5f) * w / 6,
            y + 4 * pitch,
            w / 6,
            pitch,
            c->choice == id
        );
    }
}

/* Screen 37 is lobby-only. Give the eight saved commands the same
 * single selection and gold rows in the map's HUD. */
static void commands(const View* v, float y, float pitch) {
    static const char* const directions[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    const struct openrac_chat_editor* c = v->edit;
    for (int i = 0; i < 8; i++) {
        char body[129], item[144];
        convert(body, openrac_online.quick[c->order[i]]);
        snprintf(item, sizeof item, "%s   %s", directions[i], body);
        button(
            v,
            i,
            item,
            v->w * (i % 2 ? 0.7f : 0.3f),
            y + (i / 2) * pitch,
            v->w * 0.39f,
            pitch,
            c->choice == i
        );
    }
    button(
        v,
        OPENRAC_CHAT_CANCEL,
        mp_hud_caption(v->game, 0x1398, "CANCEL"),
        v->w / 2,
        y + 4 * pitch,
        v->w * 0.3f,
        pitch,
        0
    );
}

/* Players, during a match. Player Details (27) belongs to level 39, so the
 * map's own pause menu takes its place: the same frame, highlight, entry
 * colours, cursor and sounds (func_L39_005E3C18, func_L39_005E4150), with
 * the shown player as its first line and L1 / R1 to step between players.
 * An entry that does not apply is greyed and the cursor passes over it.
 * Platform, version and mods have no field in any of the game's in-match
 * screens; they stay on the port's Multiplayer page. */
static void roster(const View* v) {
    const struct openrac_chat_editor* c = v->edit;
    const struct openrac_chat_member* player = mp_card_player(c->player);
    if (player && player->account != c->account) {
        player = NULL;
    }
    char name[129], title[160], rows[MP_PANEL_ROWS][64];
    uint32_t title_colour = GOLD, colours[MP_PANEL_ROWS];
    if (player) {
        convert(name, player->name);
        const int more = openrac_online.count > 1;
        snprintf(title, sizeof title, more ? "\x14  %s  \x15" : "%s", name);
        if ((unsigned)player->team < 8) {
            title_colour = (unsigned)v->game->team(player->team);
        }
    } else {
        snprintf(title, sizeof title, "%s", "Player left");
    }
    snprintf(rows[0], 64, "%s", player && player->muted ? "UNMUTE CHAT" : "MUTE CHAT");
    const int voice_muted = openrac_roster_row(player, OPENRAC_ROSTER_MUTE_VOICE)
                            && openrac_online.voice_mute(player, 0);
    snprintf(rows[1], 64, "%s", voice_muted ? "UNMUTE VOICE" : "MUTE VOICE");
    snprintf(rows[2], 64, "%s", mp_hud_caption(v->game, 0x1398, "CANCEL"));
    const char* const texts[MP_PANEL_ROWS] = {rows[0], rows[1], rows[2]};
    static const int actions[MP_PANEL_ROWS] =
        {OPENRAC_CHAT_MUTE, OPENRAC_CHAT_MUTE_VOICE, OPENRAC_CHAT_CANCEL};
    for (int i = 0; i < MP_PANEL_ROWS; ++i) {
        colours[i] = !openrac_roster_row(player, i) ? MP_PANEL_DISABLED
                     : i == c->choice               ? MP_PANEL_SELECTED
                                                    : MP_PANEL_NORMAL;
        hit(v,
            actions[i],
            MP_PANEL_X * v->w,
            mp_panel_highlight_y(i, v->views) * v->h,
            MP_PANEL_W * v->w,
            mp_panel_highlight_h(v->views) * v->h);
    }
    if (openrac_online.count > 1) {
        hit(v,
            OPENRAC_CHAT_OLDER,
            0.31f * v->w,
            mp_panel_title_y() * v->h,
            0.1f * v->w,
            mp_panel_highlight_h(v->views) * v->h);
        hit(v,
            OPENRAC_CHAT_NEWER,
            0.69f * v->w,
            mp_panel_title_y() * v->h,
            0.1f * v->w,
            mp_panel_highlight_h(v->views) * v->h);
    }
    if (mp_panel_players(v->local, title, title_colour, texts, colours, c->choice)) {
        return;
    }

    /* No GUI to reach: the same places in the network-error box's frame. */
    mp_panel_box(
        v->game, (int)(v->h * 0.37f), (int)(v->h * 0.632f), (int)(v->w * 0.27f), (int)(v->w * 0.73f)
    );
    hud_label(
        v, title, v->w / 2, mp_panel_title_y() * v->h, v->w * 0.42f, v->scale, title_colour, 1
    );
    for (int i = 0; i < MP_PANEL_ROWS; ++i) {
        const float y = mp_panel_row_y(i) * v->h;
        if (i == c->choice) {
            strip(
                v,
                MP_PANEL_X * v->w,
                mp_panel_highlight_y(i, v->views) * v->h,
                MP_PANEL_W * v->w,
                mp_panel_highlight_h(v->views) * v->h,
                FOCUS
            );
        }
        hud_label(v, texts[i], v->w / 2, y, v->w * 0.42f, v->scale, colours[i], 1);
    }
}

/* Match hud_label's centred, width-limited run. A UTF-8 character can
 * disappear or become a two-byte disc glyph. Measure converted prefixes
 * with the map's font so pointers and the pad share one insertion point. */
static void draft_selection(const View* v, const char* draft, float y, float pitch) {
    struct openrac_chat_editor* c = v->edit;
    const float scale = 0.72f * v->scale;
    GFRAME(str, 144);
    memcpy(G(str), draft, strlen(draft) + 1);
    const float width = *draft ? (float)v->game->width((int)str, (int)strlen(draft), scale) : 0;
    const float used = fminf(width, v->w * 0.76f);
    const float left = (v->w - used) * 0.5f;
    const float height = v->h * v->views;
    c->edit_y = (v->local * v->h + y) / height;
    c->edit_half_h = pitch * 0.5f / height;
    c->edit_x[0] = left / v->w;
    char prefix[129], encoded[129];
    for (int at = 1; c->text[at - 1] && width > 0; ++at) {
        if (((unsigned char)c->text[at] & 0xC0) == 0x80) {
            continue;
        }
        memcpy(prefix, c->text, (size_t)at);
        prefix[at] = 0;
        convert(encoded, prefix);
        const int n = (int)strlen(encoded);
        memcpy(G(str), encoded, (size_t)n + 1);
        const float x = n ? (float)v->game->width((int)str, n, scale) : 0;
        c->edit_x[at] = (left + x * used / width) / v->w;
    }
    if (width > 0 && c->caret >= 0 && c->caret <= 128 && c->anchor >= 0 && c->anchor <= 128) {
        const float x = c->edit_x[c->caret] * v->w, anchor = c->edit_x[c->anchor] * v->w;
        if (x != anchor) {
            strip(v, (x + anchor) * 0.5f, y, fabsf(x - anchor), pitch - 2, FOCUS);
        }
        strip(v, x, y, 2, pitch * 0.8f, GOLD);
    }
}

/* The composer sits in one of the network-error box's panels
 * (func_L39_00634F80: the chamfered body and the HUD's gold frame), the
 * draft in a smaller one inside it, as Player Details nests its fields. */
static void composer(const View* v) {
    const struct openrac_chat_editor* c = v->edit;
    if (c->player) {
        roster(v);
        return;
    }
    const float mid = v->w * 0.5f;
    const float pitch = fminf(v->h * 0.081f, 25 * v->scale);
    const float top = v->h * 0.105f;
    const float start = v->h * 0.89f - pitch * 4.5f;
    const float bar = start - pitch;
    mp_panel_box(
        v->game,
        (int)(top - pitch * 0.35f),
        (int)(start + pitch * 4.85f),
        (int)(v->w * 0.07f),
        (int)(v->w * 0.93f)
    );
    if (openrac_online.count) {
        button(
            v,
            OPENRAC_CHAT_PLAYERS,
            mp_hud_caption(v->game, 0x1005, "PLAYERS"),
            v->w * 0.58f,
            top + pitch / 2,
            v->w * 0.18f,
            pitch,
            0
        );
    }
    button(v, OPENRAC_CHAT_OLDER, "<<", v->w * 0.74f, top + pitch / 2, v->w * 0.1f, pitch, 0);
    button(v, OPENRAC_CHAT_NEWER, ">>", v->w * 0.85f, top + pitch / 2, v->w * 0.1f, pitch, 0);
    button(
        v,
        OPENRAC_CHAT_CHANNEL,
        c->team ? mp_hud_caption(v->game, 0x1631, "TEAM") : mp_hud_caption(v->game, 0x1178, "All"),
        v->w * 0.16f,
        top + pitch / 2,
        v->w * 0.14f,
        pitch,
        c->team
    );
    if (openrac_online.extended && !openrac_game_option("game_quick_only", 0)) {
        button(
            v,
            OPENRAC_CHAT_SWITCH,
            c->quick ? mp_hud_caption(v->game, 0xFDF, "KEYBOARD")
                     : mp_hud_caption(v->game, 0xFD3, "Message List"),
            v->w * 0.36f,
            top + pitch / 2,
            v->w * 0.24f,
            pitch,
            0
        );
    }
    const float size = setting("game_chat_size", 100, 75, 160) / 100.0f;
    feed(v, bar - pitch / 2 - (v->views == 2 ? 12 : 15) * size - 2, top + pitch);
    mp_panel_box(
        v->game,
        (int)(bar - pitch * 0.45f),
        (int)(bar + pitch * 0.45f),
        (int)(v->w * 0.11f),
        (int)(v->w * 0.89f)
    );
    char draft[129];
    convert(draft, c->text);
    if (!c->quick && !c->rejected) {
        draft_selection(v, draft, bar, pitch);
    }
    const char* text = c->rejected ? mp_hud_caption(v->game, 0x130C, "Not sent")
                       : c->quick  ? mp_hud_caption(v->game, 0xFD3, "Message List")
                       : *draft    ? draft
                                   : mp_hud_caption(v->game, 0xF84, "Chat Message");
    hud_label(
        v, text, mid, bar, v->w * 0.76f, 0.72f * v->scale, c->rejected ? 0x806060FF : WHITE, 1
    );
    if (c->quick) {
        commands(v, start, pitch);
    } else {
        keyboard(v, start, pitch);
    }
}

/* func_L39_00635270 selects font 1 and team-colours the player names.
 * Keep the radio beside the name inside each scissor. A console has one
 * microphone even when its second character occupies a different slot.
 * The lobby radio widget is absent on maps, so use their gold HUD marker. */
static void radio(const View* v) {
    const struct openrac_match_hud* hud = &openrac_online.hud;
    const float scale = v->scale;
    if (hud->talk) {
        const float x = v->w * 0.72f, y = v->h * 0.09f;
        const unsigned ink = hud->held ? WHITE : GOLD;
        button(
            v,
            OPENRAC_CHAT_TALK,
            hud->held ? "Talking" : "Hold to talk",
            x,
            y,
            110 * scale,
            36 * scale,
            hud->held
        );
        mp_hud_icon(v->game->marker, 0x26, ink, x - 48 * scale, y, 16 * scale);
    }
    float y = v->h * 0.27f;
    const float x = v->w * 0.73f;
    int title = 0;
    for (int i = 0; i < openrac_online.count && y < v->h * 0.82f; ++i) {
        const struct openrac_chat_member* p = openrac_online.members + i;
        if (!p->speaking) {
            continue;
        }
        if (!title) {
            hud_label(
                v,
                mp_hud_caption(v->game, 0x18D, "VOICE"),
                x,
                y - 15 * scale,
                v->w * 0.24f,
                0.56f * scale,
                GOLD,
                0
            );
            title = 1;
        }
        char name[129];
        convert(name, p->name);
        const unsigned ink = p->session == openrac_online.session && hud->waiting ? 0x50808080u
                             : (unsigned)p->team < 8 ? (unsigned)v->game->team(p->team)
                                                     : WHITE;
        mp_hud_icon(v->game->marker, 0x26, ink, x - 11 * scale, y, 15 * scale);
        hud_label(v, name, x, y, v->w * 0.24f, 0.68f * scale, ink, 0);
        y += 17 * scale;
    }
}

/* A voice notice ("Listen only ...") in the game's own notice box: the
 * network-error box's place, frame and gold text (func_L39_00634F80), sized
 * to its lines. It shows for 8 s when the notice changes and while a talk
 * control is held, and never over the lost-connection box, which owns that place. */
static struct {
    const char* text;
    int64_t since;
} notice_state;

static void notice(const View* v) {
    const struct openrac_match_hud* hud = &openrac_online.hud;
    const int64_t now = openrac_online.now();
    if (hud->warning != notice_state.text) {
        notice_state.text = hud->warning;
        notice_state.since = now;
    }
    if (!hud->warning || (now - notice_state.since > 8000 && !hud->pressed)
        || mp_panel_lost_connection()) {
        return;
    }
    const int split = v->views == 2;
    const float cx = v->w * (split ? 0.47f : 0.465f), cy = v->h * (split ? 0.81f : 0.825f);
    const float hx = v->w * (split ? 0.255f : 0.25f), line = split ? 14 : 16;
    const float scale = split ? 0.85f : 1.0f;
    char text[129], lines[4][129];
    convert(text, hud->warning);

    /* Break at spaces to the box's width, as its layout box does. */
    GFRAME(str, 136);
    int count = 0;
    const char* at = text;
    while (*at && count < 4) {
        int fit = 0, end = 0;
        while (at[end]) {
            ++end;
            if (at[end] == ' ' || !at[end]) {
                memcpy(G(str), at, (size_t)end);
                GREF(char, str + (unsigned)end) = 0;
                if (fit && v->game->width((int)str, end, scale) > 2 * hx - 2 * line) {
                    break;
                }
                fit = end;
            }
        }
        if (!fit) {
            fit = end;
        }
        memcpy(lines[count], at, (size_t)fit);
        lines[count++][fit] = 0;
        at += fit;
        while (*at == ' ') {
            ++at;
        }
    }
    const float hy = fmaxf(v->h * 0.06f, count * line * 0.5f + line * 0.6f);
    mp_panel_box(v->game, (int)(cy - hy), (int)(cy + hy), (int)(cx - hx), (int)(cx + hx));
    for (int i = 0; i < count; ++i) {
        const float y = cy + (i - (count - 1) * 0.5f) * line;
        hud_label(v, lines[i], cx, y, 2 * hx - line, scale, GOLD, 1);
    }
}

/* The top of the row above the map's own lines. With one player on the
 * console, func_L39_0066FC08 writes its kills down from y 360 (162 with
 * two) and func_L39_006702A0 its departures up from 390, past the kills. */
static float feed_bottom(const View* v) {
    int kills, departures;
    mp_panel_feed(&kills, &departures);
    if (v->views == 2) {
        return kills ? 162 - 12 : 162;
    }
    float y = 390;
    if (kills) {
        y = 360 - 15;
    }
    if (departures) {
        y = fminf(y, 390.0f - 15.0f * (float)(kills + departures));
    }
    return y;
}

void mp_chat_view(int local, const MpHud* game) {
    struct openrac_match_hud* hud = &openrac_online.hud;
    if ((unsigned)local >= 2 || !openrac_online.active || !openrac_online.match) {
        return;
    }
    View v = {.game = game, .local = local, .edit = hud->editor + local, .hits = hud->hit[local]};
    memset(v.hits, 0, sizeof hud->hit[local]);
    v.edit->edit_half_h = 0;
    if (!mp_hud_size(&v.w, &v.h)) {
        return;
    }
    hud->views = v.views = v.h < 300 ? 2 : 1;
    v.scale = v.views == 2 ? 0.75f : 1.0f;
    if (v.edit->sound) {
        mp_panel_sound(v.edit->sound);
        v.edit->sound = 0;
    }
    if (!hud->visible || !v.edit->open || !v.edit->player) {
        mp_panel_players_hide(local);
    }
    /* The composer is a full page: the map's GUI, which draws its slots (the HUD's panels and
     * texts) after this pass, leaves that player's slots empty while it is up. The Players panel
     * is the pause menu's size, made of the same GUI, and leaves them. */
    mp_panel_hud(local, !hud->visible || !v.edit->open || v.edit->player);
    if (!hud->visible) {
        return;
    }
    const int saved = GREF(int, HUD_FONT);
    game->font(1);
    if (hud->voice && !v.edit->open) {
        radio(&v);
        notice(&v);
    }
    if (v.edit->open) {
        composer(&v);
    } else if (!openrac_online.ping.selection[local]) {
        const int chat = openrac_game_option("game_chat", 1)
                         && (openrac_online.extended || !openrac_game_option("game_quick_only", 0));
        if (chat) {
            feed(&v, feed_bottom(&v), v.h * 0.18f);
        }
        if (hud->touch && (chat || openrac_online.count)) {
            button(
                &v,
                OPENRAC_CHAT_OPEN,
                chat ? mp_hud_caption(game, 0xF86, "Chat")
                     : mp_hud_caption(game, 0x1005, "PLAYERS"),
                v.w / 2,
                v.h * 0.09f,
                72,
                36 * v.scale,
                0
            );
        }
    }
    game->font(saved);
}
