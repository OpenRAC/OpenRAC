/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: the level HUD in a picture wider than the game's.
 *
 * The HUD is 13 slots of 0x90 bytes (D_00199C60), each an element with a place on the game's
 * 512-pixel screen (+0x50 x, +0x54 y), anchor flags (+0x60: bit 0 top, bit 1 bottom, bit 2 left,
 * bit 3 right; neither of a pair is centred) and a draw callback (+0x18), which func_001FFFB8 calls
 * for each slot once a frame. Every element draws from its +0x50: the bolt counter and the
 * nanotech straight from it, the meters through func_L00_00236400, which turns it into a corner by
 * the flags.
 *
 * With the player's HUD setting on "Edges" (openrac_game_hud_side), the elements anchored to the
 * screen's left or right are drawn further out by the width the picture gained on that side, so
 * the weapon, the bolts and the meters sit at the picture's sides as they sat at the television's;
 * centred ones stay in the middle. The place is moved only around the game's own draw and put back
 * after it (by the same amount, so whatever the draw itself did to it stays): nothing else in the
 * game sees another HUD.
 *
 * The weapon's panel is the exception: the game draws its dark strip from its place to the place
 * again plus the frame's width (draw_weapon_ammo_hud_panel's `wd = x + width`), so moved left it
 * came out shorter by the move and its right end twice as far in. That one is drawn at its own
 * place with the whole screen moved instead (the screen's left, which every 2D draw adds), so it
 * moves as one piece.
 *
 * The idea is ReRAC's, which moves the same anchors out by the same flags
 * (crates/rc-game/src/hud.rs, `anchor`, and crates/rc-engine/src/display.rs, `side_extra`; ISC
 * License, Copyright (c) 2026 ReRAC contributors); no code of it is used.
 */
#include "../../common/lib/ui_quad.h"
#include "openrac/frame.h"
#include "rac1.h"

/* The HUD's slot table (the file comment) and the anchor flags it moves by. */
enum {
    SLOTS = 13,
    SLOT_BYTES = 0x90,
    SLOT_X = 0x50,
    SLOT_HANDLE = 0x64,
    SLOT_FLAGS = 0x60,
    ANCHOR_LEFT = 4,
    ANCHOR_RIGHT = 8
};

/* The screen's left in 16ths of a pixel (screen_extent.left), added to every 2D draw's x. */
#define SCREEN_LEFT GREF(int, RAC1_ADDR(0x0013E610u))
#define SCREEN_TOP GREF(int, RAC1_ADDR(0x0013E614u))

/* How far each slot is moved while func_001FFFB8 draws them, else all 0. */
static int moved[SLOTS];

/* The mods' lines of text (mod interface 1.12, openrac_game_hud_texts), after the game's elements:
 * glyph by glyph from the game's own font table and texture, as save_marks.c draws its badge, so a
 * line can be any size. A glyph is {u, v, top, advance} in the table; the fonts are 16 pixels. */
#define LARGE_FONT RAC1_ADDR(0x001DF3D0u)   /* normal_font_metrics */
#define SMALL_FONT RAC1_ADDR(0x001DF770u)   /* small_font_metrics */
#define SCREEN_LINES RAC1_ADDR(0x0013E604u) /* the screen's height in lines */
#define FONT_PIXELS 16

/* A character a line may have: the printable ones, and the pad's button tokens (interface 1.31:
 * 0x10 to 0x19, OPENRAC_UI_CROSS ... OPENRAC_UI_RIGHT_STICK), the font's icon cells of row 96,
 * which the keyboard and mouse paint with the player's keys (key_prompts.h) as they do the game's
 * own prompts. */
static int drawable(char c) {
    return (c >= 32 && c <= 126) || (c >= 0x10 && c <= 0x19);
}

/* Draws one mod line centred on its place, moved by `dx` and `dy` pixels, in the GS colour
 * `colour`. */
static void draw_line(
    const openrac_game_hud_text* line, int dx, int dy, unsigned long long colour
) {
    const int small = (line->flags & 1u) != 0;
    const gaddr table = OPENRAC_DATA(small ? SMALL_FONT : LARGE_FONT);

    const unsigned long long texture = func_001F4868(small ? 2 : 1);
    const float scale = line->scale;
    const int size = (int)(FONT_PIXELS * scale + 0.5f);
    int width = 0;

    /* The line's width first, so it is centred on its place. */
    for (const char* c = line->text; *c != '\0'; ++c) {
        /* Characters the font has no cell for take no room. */
        if (drawable(*c)) {
            width += (int)(GREF(int8_t, table + 4u * (unsigned char)*c + 3u) * scale + 0.5f);
        }
    }

    const int lines = GREF(int32_t, OPENRAC_DATA(SCREEN_LINES));
    int x = (int)(line->x * 512.0f) - width / 2 + dx;
    const int y = (int)(line->y * (float)(lines > 0 ? lines : 448)) - size / 2 + dy;

    /* Then each glyph, from the left edge the width gave. */
    for (const char* c = line->text; *c != '\0'; ++c) {
        /* Characters the font has no cell for are skipped. */
        if (!drawable(*c)) {
            continue;
        }
        /* As the game's own print does: no glyph without an advance, and the space only moves
         * on. */
        const gaddr glyph = table + 4u * (unsigned char)*c;

        /* A glyph with no advance is not in the font. */
        if (GREF(int8_t, glyph + 3u) == 0) {
            continue;
        }

        /* The space only moves on; every other glyph is drawn. */
        if (*c != ' ') {
            func_001F5800(
                x,
                y + (int)(GREF(int8_t, glyph + 2u) * scale),
                size,
                size,
                GREF(uint8_t, glyph),
                GREF(uint8_t, glyph + 1u),
                FONT_PIXELS,
                FONT_PIXELS,
                colour,
                texture
            );
        }

        x += (int)(GREF(int8_t, glyph + 3u) * scale + 0.5f);
    }
}

/* The GS's colour (0xAABBGGRR): the colour channels as they come (128 the font's own shade, 255
 * about twice it, as the game's own HUD colours go), the opacity's 0 to 255 to its 0 to 128. */
static unsigned long long gs_colour(uint32_t rgba) {
    const uint32_t alpha = (((rgba >> 24) & 0xFFu) * 128u + 127u) / 255u;

    return (unsigned long long)(((rgba << 8) >> 8) | (alpha << 24));
}

/* Draws the mods' lines, at most 16, each over its shadow when it asks for one. */
static void draw_mod_texts(void) {
    openrac_game_hud_text lines[16];
    int n = openrac_game_hud_texts(lines, 16);

    n = n < 16 ? n : 16;

    /* The lines in the order the mods gave them, so a later one draws over an earlier one. */
    for (int i = 0; i < n; i++) {
        const uint32_t alpha = lines[i].rgba & 0xFF000000u;

        /* Flag bit 1 asks for a shadow: the line in black at its opacity, a pixel down and
         * right. */
        if ((lines[i].flags & 2u) != 0) {
            draw_line(&lines[i], 1, 1, gs_colour(alpha));
        }

        draw_line(&lines[i], 0, 0, gs_colour(lines[i].rgba));
    }
}

/*
 * Aridia's counters (draw_hud_counter, func_L02_0023D6E0: the bottom corners' sand sharks and
 * the like) keep only the side of their place and are drawn at that side's fixed x instead
 * (D_L02_0015FA1C left, D_L02_0015FA20 right), so moving the place did not move them. With
 * "HUD: Edges" those two are moved out with the others while the HUD is drawn, and put back.
 */
#define CURRENT_LEVEL RAC1_ADDR(0x0015EE84u)
#define ARIDIA 2

/* Moves Aridia's two counters' fixed x out by `by` pixels (in with a negative `by`). */
static void aridia_counters_out(int by) {
#if !RAC1_OMIT(func_L02_0023D6E0)
    /* Nothing to move with the HUD in the middle, or on another level. */
    if (by == 0 || GREF(int, OPENRAC_DATA(CURRENT_LEVEL)) != ARIDIA) {
        return;
    }

    GREF(int, OPENRAC_LDATA(2, RAC1_LADDR(02, 0x0015FA1Cu))) -= by;
    GREF(int, OPENRAC_LDATA(2, RAC1_LADDR(02, 0x0015FA20u))) += by;
#else
    (void)by;
#endif
}

/* The HUD's draw: each slot moved out by its anchor, drawn, and put back; then the mods' lines. */
void func_001FFFB8(void) {
    const int side = openrac_game_hud_side();
    const gaddr slots = OPENRAC_DATA(RAC1_ADDR(0x00199C60u));

    /* Each slot's move is kept so the same amount is taken back after the draw. */
    for (int i = 0; i < SLOTS; i++) {
        const gaddr slot = slots + (gaddr)i * SLOT_BYTES;
        const int flags = GREF(int, slot + SLOT_FLAGS);

        /* Left anchors go left and right ones right; centred ones, and the 4:3 setting, stay. */
        moved[i] = side == 0                     ? 0
                   : (flags & ANCHOR_LEFT) != 0  ? -side
                   : (flags & ANCHOR_RIGHT) != 0 ? side
                                                 : 0;
        GREF(int, slot + SLOT_X) += moved[i];
    }

    aridia_counters_out(side);

    /* A mod's scene may hide the HUD (openrac_api.hud_hide): its elements' draws are skipped, their
     * updates still run, and the mods' own lines below stay. */
    if (!openrac_game_hud_hidden()) {
        func_001FFFB8__game();
    }

    aridia_counters_out(-side);

    /* Every slot back where the game had it, whatever its draw did to it. */
    for (int i = 0; i < SLOTS; i++) {
        GREF(int, slots + (gaddr)i * SLOT_BYTES + SLOT_X) -= moved[i];
        moved[i] = 0;
    }

    draw_mod_texts();
}

/*
 * draw_weapon_ammo_hud_panel(element): put back at its own place, with the screen moved instead.
 * The panel draws at a fixed y, so a mod's offset for it (rac1_ammo_panel_offset) moves the
 * screen for this draw only.
 */
int func_L00_0023B140(gaddr element) {
    const gaddr slots = OPENRAC_DATA(RAC1_ADDR(0x00199C60u));
    const gaddr offset = element - slots;
    const int slot_ok = offset < SLOTS * SLOT_BYTES && offset % SLOT_BYTES == 0;
    /* A slot not in the table (an element of no slot) is not moved. */
    const int by = slot_ok ? moved[offset / SLOT_BYTES] : 0;
    int across = 0;
    int down = 0;

    /* Only a slot's element has a handle the mods can offset. */
    if (slot_ok) {
        (void)openrac_game_ammo_panel_offset(GREF(int, element + SLOT_HANDLE), &across, &down);
    }

    const int native_icon = slot_ok ? GREF(int, element) : 0;
    const int icon = slot_ok ? openrac_game_rac1_weapon_hud_icon(native_icon) : 0;

    /* A weapon's icon key is a stand-in until its native records are patched in. Do not pass
     * that key to the stock draw path: it indexes native icon data and can show a black
     * placeholder. The panel returns on the next bound frame through the same function. */
    if ((native_icon == 60001 || native_icon == 60036) && icon == 0) {
        return 0;
    }

    /* Nothing moved and no icon of a mod: the game's draw as it is. */
    if (by == 0 && across == 0 && down == 0 && icon == 0) {
        return func_L00_0023B140__game(element);
    }

    /* A mod weapon's icon is put in for the draw only. */
    if (icon != 0) {
        GREF(int, element) = icon;
    }

    GREF(int, element + SLOT_X) -= by;
    SCREEN_LEFT += (by + across) * 16;
    SCREEN_TOP += down * 16;
    const int result = func_L00_0023B140__game(element);

    SCREEN_TOP -= down * 16;
    SCREEN_LEFT -= (by + across) * 16;
    GREF(int, element + SLOT_X) += by;

    /* The element gets its native icon back after the draw. */
    if (icon != 0) {
        GREF(int, element) = native_icon;
    }

    return result;
}

/*
 * The menus' panels (draw_pause_menu_pages in a level, render_level_effects_and_screen_sprites
 * between levels):
 * the game parks the panels of the pages not shown past its screen's left side and still draws
 * their dark fill. The television never showed them. With "HUD: Edges" the picture's sides are
 * drawn, so the frame recorder is told (openrac_frame_picture_band) to keep what the menu draws
 * inside the picture.
 */

/* The frame recorder's place for what follows: the 2D list's write pointer, as ui2d.c's quads take
 * it. Nothing is written into the list. */
static void anchor(void) {
    openrac_frame_anchor_at(OPENRAC_DATA(RAC1_ADDR(0x00161000u)));
}

/* Turns the recorder's picture band on (`on` 1) or off at the 2D list's place. */
static void picture_band(int on) {
    anchor();
    openrac_frame_picture_band(on);
}

/* render_level_effects_and_screen_sprites, drawn inside the picture band with "HUD: Edges". */
void func_0021A610(void) {
    const int side = openrac_game_hud_side();

    /* The band only matters when the HUD goes to the picture's sides. */
    if (side != 0) {
        picture_band(1);
    }

    func_0021A610__game();

    /* The band only matters when the HUD goes to the picture's sides. */
    if (side != 0) {
        picture_band(0);
    }
}

/* draw_pause_menu_pages, drawn inside the picture band with "HUD: Edges". */
void func_L00_002781D8(int transfer_only) {
    const int side = openrac_game_hud_side();

    /* The band only matters when the HUD goes to the picture's sides. */
    if (side != 0) {
        picture_band(1);
    }

    func_L00_002781D8__game(transfer_only);

    /* The band only matters when the HUD goes to the picture's sides. */
    if (side != 0) {
        picture_band(0);
    }
}

/* The Visibomb's out-of-range static is a full-screen effect made of 32-pixel
 * textured tiles. Unlike HUD textures, the entire grid must cover the target,
 * including its widescreen sides. The whole target is this draw's only
 * (openrac_frame_wide), for both native UI quads and replayed GS packets. */
void func_L01_00303810(gaddr moby) {
    anchor();
    openrac_frame_wide(1);
    func_L01_00303810__game(moby);
    anchor();
    openrac_frame_wide(0);
}

/*
 * Pokitaru's ship HUD (draw_ship_hud): the radar at the bottom right and the missile pips at the
 * left are screen elements; the reticle and the lock-on boxes after them follow the world. With
 * "HUD: Edges" the radar and the pips go out to the picture's sides; the side ends at the reticle,
 * the first draw to ask for the reticle's texture (0x11).
 */
/* The side the ship HUD is drawn out by while it draws, 0 none; the game's thread only. */
static int ship_hud_side;

/* Ends the ship HUD's side, if one is on. */
static void ship_hud_end(void) {
    /* The side is ended once; the reticle and the end of the draw both call this. */
    if (ship_hud_side != 0) {
        anchor();
        openrac_frame_hud_side(0, 0);
        ship_hud_side = 0;
    }
}

/* Starts the ship HUD's side at the player's HUD setting. */
static void ship_hud_begin(void) {
    ship_hud_side = openrac_game_hud_side();

    /* With the HUD in the middle there is no side to start. */
    if (ship_hud_side != 0) {
        anchor();
        openrac_frame_hud_side(ship_hud_side, 0);
    }
}

/* draw_ship_hud, with its screen elements out at the picture's sides. */
void func_L11_00313218(gaddr moby) {
    ship_hud_begin();
    func_L11_00313218__game(moby);
    ship_hud_end();
}

/*
 * Drek's Fleet's ship HUD (draw_fighter_jet_hud): the radar at the top right and the missile pips
 * at the left go out to the picture's sides, as Pokitaru's. The lock marker drawn between them and
 * the reticle after them follow the world: the side pauses for the marker and ends at the reticle.
 */
void func_L17_002ED498(gaddr moby) {
    ship_hud_begin();
    func_L17_002ED498__game(moby);
    ship_hud_end();
}

/* The lock marker's arguments in the order this version's program takes them (rac1_version.h). */
#ifdef RAC1_LOCK_MARKER_FLOATS_FIRST
#define LOCK_MARKER_PARAMS                                                                         \
    float x, float y, float scale, float turn, unsigned char r, unsigned char g, unsigned char b,  \
        unsigned char a
#define LOCK_MARKER_ARGS x, y, scale, turn, r, g, b, a
#else
#define LOCK_MARKER_PARAMS                                                                         \
    unsigned char r, unsigned char g, unsigned char b, unsigned char a, float x, float y,          \
        float scale, float turn
#define LOCK_MARKER_ARGS r, g, b, a, x, y, scale, turn
#endif

/* The lock marker follows the world: the side pauses for it and comes back after. */
void func_L17_002EBF08(LOCK_MARKER_PARAMS) {
    const int side = ship_hud_side;

    ship_hud_end();
    func_L17_002EBF08__game(LOCK_MARKER_ARGS);

    /* The side comes back only if it was on before the marker. */
    if (side != 0) {
        anchor();
        openrac_frame_hud_side(side, 0);
        ship_hud_side = side;
    }
}

/* The texture of an effect; asking for the reticle's ends the ship HUD's side. */
unsigned long long func_001F4868(int effect) {
    enum {
        RETICLE = 0x11
    };

    /* The reticle is the first world-following draw of both ship HUDs. */
    if (effect == RETICLE) {
        ship_hud_end();
    }

    return func_001F4868__game(effect);
}

/* The direct renderer's unclipped marker (GifInterpreter::kUnclippedMarker), its value in the
 * top 16 bits of the NOP write. */
#define UNCLIPPED_MARKER 0x5543ull

/* Writes the unclipped marker, `on` or off, at the 2D list's cursor (0x161000, seen in game code:
 * draw_projected_fading_quad's packets go there). 0 when the cursor is not in game memory with room
 * for it: then nothing is written and the sprite is drawn as before. */
static int unclipped_marker(int on) {
    const gaddr cursor = OPENRAC_DATA(RAC1_ADDR(0x00161000u));
    const gaddr list = GREF(gaddr, cursor);
    const gaddr at = openrac_frame_ram_cursor(list);

    /* A marker is 48 bytes; a cursor outside game memory is the game's to keep. */
    if (at == UINT32_MAX || openrac_guest_ram_size - at < 48u) {
        return 0;
    }

    /* The cursor keeps the game's own address form (it may name RAM through an alias). */
    const gaddr after = openrac_list_marker(at, (UNCLIPPED_MARKER << 48) | (on != 0 ? 1u : 0u));

    GREF(gaddr, cursor) = list + (after - at);

    return 1;
}

/* The timed sprite effect's draw (class 1898, draw_projected_fading_quad, Blarg Station's and
 * Veldin's levels): a 2D sprite at its moby's place on the screen that grows and fades (seen in
 * game code). Veldin's Deplanetizer blast is one larger than the screen, which the television's
 * edge cut; in the middle of a wider target it showed as a 4:3 block. Between unclipped markers in
 * the 2D list, it keeps its place and shape (stretched across the whole target, it would move off
 * its moby) and goes out to the target's sides. */
void func_L06_0030D3E8(gaddr moby) {
    const int marked = unclipped_marker(1);

    func_L06_0030D3E8__game(moby);

    /* The closing marker only when the opening one was written. */
    if (marked) {
        unclipped_marker(0);
    }
}
