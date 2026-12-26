/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The way from a match's pause menu to the multiplayer settings, in local play and online: a line at
 * the foot of the paused player's view names the button, which opens the port's menu there. The game
 * darkens a paused view after its HUD, so the line is drawn after that (ui2d.c). The pause menu
 * itself has no use for Square (seen in game code: func_L39_005E4150). */
#include <math.h>
#include <rac3_version.h>
#include <string.h>

#include "mp_hud_panel.h"
#include "mp_ping.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* The font the map prints with (mp_chat_hud.c). */
#define HUD_FONT RAC3_MADDR(0x00241470u)

/* In a pad's record: the buttons that went down in this update. */
#define PAD_PRESSED 0x1C4u
#define PAD_SQUARE 0x80u
/* Square's icon in the game's fonts. */
#define SQUARE_ICON 0x13

#define TEXT_BYTES 128

/* The view whose pause menu is up, kept until the game has darkened it. */
static struct {
    int waits;
    MpHud hud;
    float w, h;
} g_line;

/* Bit k: local player k has pressed Square since its last picture. A slow machine runs more than
 * one update for a picture, so a press seen only while drawing would be lost. */
static unsigned g_pressed;

void mp_pause_pads(void) {
    for (int local = 0; local < 2; local++) {
        const gaddr pad = rac3_mp_paused_pad(local);

        if (pad != 0 && (GREF(uint32_t, pad + PAD_PRESSED) & PAD_SQUARE)) {
            g_pressed |= 1u << local;
        }
    }
}

void mp_pause_view(int local, const MpHud* hud) {
    const unsigned bit = 1u << local;
    const int pressed = (g_pressed & bit) != 0;

    g_pressed &= ~bit;
    g_line.waits = rac3_mp_paused_pad(local) != 0 && mp_hud_size(&g_line.w, &g_line.h);

    if (!g_line.waits) {
        return;
    }

    g_line.hud = *hud;

    if (pressed) {
        mp_panel_sound(4);
        openrac_game_multiplayer_menu();
    }
}

int mp_pause_waits(void) {
    return g_line.waits;
}

void mp_pause_draw(void) {
    const MpHud* hud = &g_line.hud;

    g_line.waits = 0;

    GFRAME(text, TEXT_BYTES);
    char* line = (char*)G(text);

    line[0] = SQUARE_ICON;
    line[1] = ' ';
    mp_text_hud(
        line + 2, TEXT_BYTES - 2, openrac_say("MULTIPLAYER SETTINGS"), openrac_online.hud.glyphs
    );

    const int saved = GREF(int, HUD_FONT);

    hud->font(1);

    /* A long text, or a view half as wide, narrows the letters. */
    const int length = (int)strlen(line);
    const float size = 0.7f;
    const float wide = (float)hud->width((int)text, length, size);
    const float across = size * fminf(1.0f, g_line.w * 0.9f / fmaxf(wide, 1.0f));

    hud->print(
        g_line.w * 0.5f,
        g_line.h * 0.93f,
        across,
        size,
        (int)MP_PANEL_NORMAL,
        (int)text,
        length,
        4, /* centred both ways */
        1,
        0x80000000u,
        1,
        1
    );
    hud->font(saved);
}
