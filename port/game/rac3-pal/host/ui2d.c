/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: the 2D layer's draw routines, wrapped (libraries.tsv, port = wrap): what each
 * would draw goes to the window through the frame recorder (openrac/frame.h), placed by the
 * display list's cursor with nothing written into the list. Text goes through the shared 2D layer
 * (openrac/ui.h, ui_adapter.c): a glyph of a font's print is its cell of the font page as the game
 * keeps it in its font header, no word of the console's graphics chip, drawn from the page's
 * distance field, sharp at any size.
 *
 * The routines were paired with Going Commando's instruction by instruction (their opcode
 * sequences against the boot program's functions): the flat box (func_0038B310, rac2's
 * func_0027DE50), the glyph quad (func_0038B8B0, func_0027E018), the turned sprite
 * (func_0038C0B8, func_0027E4A8), the ring segment (func_0038C518, func_0027E920) and the shaded
 * box (func_0038C628, func_0027EA28) are the same routines at other addresses. Up Your Arsenal's
 * font builds its glyphs with routines of its own, float corners and the glyph's cell as a region
 * clamp: one colour (func_0038BA50), a colour a corner (func_0038BC30), and a glyph with its drop
 * shadow (func_0038BE10); func_0038B500 is a turned glyph quad. Its prints mark what they draw as
 * glyphs: func_0038EBC8, which the menus call, and func_0038F458, the same print with a colour a
 * corner (four RGBAQ doublewords in place of the colour), which no code of the boot program or of
 * frontbin calls (frontbin's twin is func_0038F078) but which is wrapped as its twin is, so that
 * nothing of the font is drawn from the game's packets.
 *
 * The darkening over the main menu's background picture and the fade between screens
 * (func_0038B200, a colour over the picture as sixteen 32-pixel sprites of a fixed packet,
 * D_00141850) is a fill of the whole window.
 *
 * The menus' frames and art (the help boxes' frames too, func_003AC9F0) are Widget3D sprites: a
 * small animated mesh of quads that func_003AA780 poses (its bones through func_003AA168, its
 * vertices to the scratchpad through func_003A08E8 or func_003A0A28) and sends one quad at a time.
 * Its wrapper draws those quads from the posed vertices and the mesh's own quad list and textures
 * (widget_sprite), and takes what the routine sent back out of the list unread.
 *
 * The other textured routines (glyph quads outside a print, turned glyph quads, turned sprites,
 * ring segments, the turned HUD quad) are given their texture as the handle a texture getter
 * returned; the handle names the image the game's tables hold (rac3_texture_image, textures.c).
 *
 * Every level's program carries its own copy of all of these (rac3-decomp's catalogue folds them
 * with frontbin's, and hostgen names them after Veldin's places, func_L01_...): the same
 * instructions as the boot program's, writing to the level's display list (Veldin's cursor
 * 0x001E1068 for the boot program's 0x001DA050) and reading the level's HUD texture tables. The
 * level's copies are wrapped the same way, through the same code (a Ui2d says whose copy), so the
 * HUD, the pause menu and every page drawn in a level are records too. The HUD's own sprites, which
 * the boot program has no use for, are Going Commando's (func_0028E868, func_0028ECD8,
 * func_0028F078 and func_0028EA58, paired with Veldin's copies instruction by instruction: hud.c).
 */
#include "ui2d.h"

#include <math.h>
#include <rac3_version.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../common/lib/ui_quad.h"
#include "../../common/lib/ui_state.h"
#include "effect_state.h"
#include "exec.h"
#include "game_protos.h"
#include "menu_texts.h"
#include "mp/game_protos.h"
#include "mp_ping.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "openrac/ui.h"
#include "rac3_screen.h"
#include "scope_sides.h"
#include "split_view.h"
#include "textures.h"
#include "ui_adapter.h"

/* The offset the game adds to every 2D position (12.4): the running program's (rac3_ui_offset). */
#define SCREEN_OFX GREF(int32_t, rac3_ui_offset())
#define SCREEN_OFY GREF(int32_t, rac3_ui_offset() + 4u)

/* The boot program's copy: its display list's cursor, and its HUD textures: by a texture's number,
 * a 4-byte entry at *D_001D9EA8 whose halfword at +2 indexes the 8-byte entries at *D_001D9EAC, +6
 * and +7 the log2 width and height. */
static const Rac3Ui2d kBoot =
    {RAC3_ADDR(0x001DA050u), RAC3_ADDR(0x001D9EA8u), RAC3_ADDR(0x001D9EACu)};

/* The multiplayer core's copy. */
static const Rac3Ui2d kMpCore =
    {RAC3_MADDR(0x002446A8u), RAC3_MADDR(0x00244428u), RAC3_MADDR(0x0024442Cu)};

Rac3Ui2d rac3_ui2d_boot(void) {
    return kBoot;
}

/* The loaded level's copy, at Veldin's addresses (OPENRAC_LDATA): the cursor and the HUD texture
 * tables. */
Rac3Ui2d rac3_ui2d_level(void) {
    const Rac3Ui2d u = {
        OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E1068u)),
        OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DFD20u)),
        OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DFD24u)),
    };

    return u;
}

/* Inside a font print: the quads drawn are glyphs of text. */
static int g_glyphs = 0;

/* Returns 12.4 x `sixteenths` on the chip's screen: the game's offset added, half a pixel taken. */
static int to_screen_x(int sixteenths) {
    return sixteenths + SCREEN_OFX - 8;
}

/* Returns 12.4 y `sixteenths` as the chip's screen place, as to_screen_x does for x. */
static int to_screen_y(int sixteenths) {
    return sixteenths + SCREEN_OFY - 8;
}

int rac3_ui2d_screen_x(int sixteenths) {
    return to_screen_x(sixteenths);
}

int rac3_ui2d_screen_y(int sixteenths) {
    return to_screen_y(sixteenths);
}

/* The whole screen's top left in the chip's 12.4 (rac3_ui_origin): a native quad's corners are
 * taken from it, so what a split-screen view draws lands in its view of the screen. */
static void origin(float* x, float* y) {
    int ox, oy;
    rac3_ui_origin(&ox, &oy);
    *x = (float)ox;
    *y = (float)oy;
}

/* A HUD texture's size: 1 << its entry's +6/+7 log2 sizes. */
void rac3_ui2d_hud_size(const Rac3Ui2d* u, int tex, int* tw, int* th) {
    const gaddr entry = GREF(gaddr, u->hud_entries) + 4u * (gaddr)tex;
    const gaddr image = GREF(gaddr, u->hud_images) + 8u * (gaddr)GREF(int16_t, entry + 2u);

    *tw = 1 << GREF(uint8_t, image + 6u);
    *th = 1 << GREF(uint8_t, image + 7u);
}

/* How far right and down the maps' prints move (rac3_ui2d_text_shift). */
static float text_shift, text_drop;

void rac3_ui2d_text_shift(float x, float y) {
    text_shift = x;
    text_drop = y;
}

/* The picture that slides, in the game's 2D pixels (rac3_ui2d_slide): 0 wide for none. */
static float slide_left;
static float slide_width;

void rac3_ui2d_slide(float left, float width) {
    slide_left = left;
    slide_width = width;
}

/* Whether the quad the game puts at `x`, `w` wide, is the sliding picture cut to whole pixels. */
static int is_slide(int x, int w) {
    return slide_width > 0.0f && fabsf((float)x - slide_left) <= 1.0f
           && fabsf((float)w - slide_width) <= 1.0f;
}

/* Whether the split screen's own frame is being drawn (rac3_ui2d_split_frame). */
static int split_frame;

void rac3_ui2d_split_frame(int on) {
    split_frame = on;
}

int rac3_ui2d_draw_quad(openrac_ui_quad* quad) {
    /* Left out: the port's views leave no room round them. */
    return split_frame ? 1 : openrac_ui_draw_quad(quad);
}

/* Whether a glyph lies outside the chip's used window, whose sides go out with a line that is moved
 * into a wide picture's margin. */
static int glyph_outside(int x0, int y0, int x1, int y1) {
    Rac3SplitCanvas view;

    /* A split-screen view reaches past the screen, and the layer cuts what it draws to the view. */
    if (rac3_split_canvas(&view)) {
        return 0;
    }

    return openrac_ui_glyph_outside((const int[4]){x0, y0, x1, y1}, (int)(text_shift * 16.0f));
}

/* A glyph's screen corners as the font's builders work them out: the left and top edges at
 * x * 16 + offset - 8, the right and bottom ones a sixteenth less; with snap, on pixel centres.
 * False when the glyph is off the chip's used 4096 x 4096 window, which the game leaves out. */
static int glyph_corners(float x, float y, float w, float h, int snap, int out[4]) {
    int x0 = (int)(x * 16.0f) + SCREEN_OFX - 8;
    int x1 = (int)((x + w) * 16.0f) + SCREEN_OFX - 9;
    int y0 = (int)(y * 16.0f) + SCREEN_OFY - 8;
    int y1 = (int)((y + h) * 16.0f) + SCREEN_OFY - 9;

    /* A glyph off the chip's used window is left out, as the game does. */
    if (glyph_outside(x0, y0, x1, y1)) {
        return 0;
    }

    /* Snapped corners sit on pixel centres. */
    if (snap) {
        x0 = (x0 & 0xFFF0) + 8;
        x1 = (x1 & 0xFFF0) + 8;
        y0 = (y0 & 0xFFF0) + 8;
        y1 = (y1 & 0xFFF0) + 8;
    }

    out[0] = x0, out[1] = y0, out[2] = x1, out[3] = y1;

    return 1;
}

/* A program's copy of the font's handle tables: the words holding its pointers to the current
 * font's table of page handles and of palette handles (what FontSelect sets: the boot program's
 * and frontbin's D_001D5B38 and D_001D5B3C, a level's own). A glyph's builder is given its page as
 * the handles the font's print looked up there; the page's image itself is the font header's
 * (rac3_ui_font_page). */
typedef struct FontTables {
    gaddr pages;
    gaddr palettes;
} FontTables;

static const FontTables kBootFonts = {RAC3_ADDR(0x001D5B38u), RAC3_ADDR(0x001D5B3Cu)};
/* The multiplayer core's, and level 39's (which the maps' copies share). */
static const FontTables kMpCoreFonts = {RAC3_MADDR(0x00241CE8u), RAC3_MADDR(0x00241CECu)};
static const FontTables kMpMenuFonts = {RAC3_MADDR(0x00242820u), RAC3_MADDR(0x00242824u)};

/* Returns the loaded level's font handle tables, at Veldin's places relocated to the level's. */
static FontTables level_fonts(void) {
    const FontTables f = {
        OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001D64F0u)),
        OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001D64F4u)),
    };

    return f;
}

/* The print being drawn: where the list had got to when it started (its glyphs go there, before
 * what it sends itself), whose font tables it reads (none: a copy whose tables are not known yet), and how many of its glyphs were drawn
 * natively and how many the game sent itself. */
static struct {
    gaddr cursor;
    gaddr anchor;
    FontTables fonts;
    int fonts_known;
    int native;
    int sent;
} g_print;

/* Where the window places what is recorded now: inside a print, at the print's start; else at the
 * list's cursor (the word at `cursor`). Nothing is written into the list. */
static void anchor_at(gaddr cursor) {
    const gaddr at = g_glyphs > 0 ? g_print.anchor : GREF(gaddr, cursor);

    openrac_frame_anchor(at < 0x02000000u ? at : 0);
}

/* A quad the game draws in flat colour (boxes, the darkening, the letterbox's bars): through the
 * shared 2D layer as colour alone, its corners (the chip's 12.4 with the game's offset, as the
 * game computes them) in the game's 2D pixels, a colour each corner, shaded or not as the record
 * says. */
static int send_flat(const openrac_game_ui_rect* q, gaddr cursor) {
    openrac_ui_quad quad;

    memset(&quad, 0, sizeof(quad));
    float ofx, ofy;
    origin(&ofx, &ofy);

    /* Each corner goes from the chip's 12.4 to the game's 2D pixels, from the screen's origin. */
    for (int i = 0; i < 4; ++i) {
        quad.x[i] = ((float)(int)q->x[i] - ofx) / 16.0f;
        quad.y[i] = ((float)(int)q->y[i] - ofy) / 16.0f;
        quad.rgba[i] = (q->flags & 4u) != 0 ? q->corners[i] : q->rgba;
    }

    quad.flags = OPENRAC_UI_FLAT | ((q->flags & 32u) != 0 ? OPENRAC_UI_SHADED : 0u);
    rac3_menu_box(quad.x, quad.y);
    rac3_ui_adapter_install();
    anchor_at(cursor);

    return rac3_ui2d_draw_quad(&quad);
}

/* The HUD bank whose handles a quad drawn on the list at `cursor` may hold: the bank of the program
 * whose list it is. */
static gaddr hud_tables_of(gaddr cursor) {
    /* The multiplayer executable's: its core's, or the menus' and the maps'. */
    if (rac3_exec_program() == RAC3_EXEC_MULTIPLAYER) {
        return cursor == kMpCore.cursor ? kMpCore.hud_entries : rac3_ui2d_mp_level().hud_entries;
    }

    return cursor == kBoot.cursor ? kBoot.hud_entries : rac3_ui2d_level().hud_entries;
}

/* A textured quad through the shared 2D layer, its image the one its handle names
 * (rac3_texture_image: HUD, effect and picture textures by their tables): its corners (12.4 with the
 * game's offset) and texels (12.4) in the game's pixels and the image's, a colour each corner,
 * shaded or not, the image repeated when the record's wrap says so; `how` more OPENRAC_UI_* flags.
 * False when no image is known for the handle, or the window does not draw it. */
static int send_textured(const openrac_game_ui_rect* q, gaddr cursor, uint32_t how) {
    openrac_ui_quad quad;

    memset(&quad, 0, sizeof(quad));

    /* An unnamed handle has no image. */
    if (!rac3_texture_image(q->tex0, hud_tables_of(cursor), &quad.image)) {
        return 0;
    }

    float ofx, ofy;
    origin(&ofx, &ofy);

    /* Each corner's place and texel go from 12.4 to pixels and texels. */
    for (int i = 0; i < 4; ++i) {
        quad.x[i] = ((float)(int)q->x[i] - ofx) / 16.0f;
        quad.y[i] = ((float)(int)q->y[i] - ofy) / 16.0f;
        quad.u[i] = (float)(int32_t)q->u[i] / 16.0f;
        quad.v[i] = (float)(int32_t)q->v[i] / 16.0f;
        quad.rgba[i] = (q->flags & 4u) != 0 ? q->corners[i] : q->rgba;
    }

    quad.flags = how | ((q->flags & 32u) != 0 ? OPENRAC_UI_SHADED : 0u)
                 | ((q->flags & 16u) != 0 && (q->clamp & 3u) == 0 ? OPENRAC_UI_REPEAT : 0u);
    rac3_ui_adapter_install();
    anchor_at(cursor);

    return rac3_ui2d_draw_quad(&quad);
}

/* A quad to the window through the shared 2D layer, placed by the list's cursor: in flat colour
 * (every program's scissor is followed: SetScissor), or textured. False when the window does not draw
 * it. */
static int send_quad(const openrac_game_ui_rect* q, gaddr cursor) {
    return (q->flags & 8u) != 0 ? send_flat(q, cursor) : send_textured(q, cursor, 0);
}

/* Draws a sprite a page of the game writes into the list itself, when it is the last thing in the
 * list: a tag and DIRECT, then a GIF tag of PRIM, TEX0, RGBAQ and two corners. */
static void draw_written_sprite(void) {
    const gaddr cursor = rac3_ui2d_level().cursor;
    const gaddr packet = GREF(gaddr, cursor) - 0x50u;

    /* The GIF tag and its registers. */
    if (GREF(uint64_t, packet) != 0x7400000000008001ull
        || GREF(uint64_t, packet + 0x08u) != 0x5353106u) {
        return;
    }

    const uint64_t uv0 = GREF(uint64_t, packet + 0x28u), xyz0 = GREF(uint64_t, packet + 0x30u);
    const uint64_t uv1 = GREF(uint64_t, packet + 0x38u), xyz1 = GREF(uint64_t, packet + 0x40u);
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* The sprite's corners in strip order: x and u change every corner, y and v every second. */
    for (int i = 0; i < 4; ++i) {
        const uint64_t across = (i & 1) != 0 ? xyz1 : xyz0, down = (i & 2) != 0 ? xyz1 : xyz0;
        const uint64_t u = (i & 1) != 0 ? uv1 : uv0, v = (i & 2) != 0 ? uv1 : uv0;

        q.x[i] = (uint32_t)(across & 0xFFFFu);
        q.y[i] = (uint32_t)(down >> 16) & 0xFFFFu;
        q.u[i] = (uint32_t)(u & 0xFFFFu);
        q.v[i] = (uint32_t)(v >> 16) & 0xFFFFu;
    }

    q.rgba = GREF(uint32_t, packet + 0x20u);
    q.tex0 = GREF(uint64_t, packet + 0x10u);
    q.flags = 16u; /* repeated: the picture around the map is */
    send_quad(&q, cursor);
}

/* The page of the game that is drawing with packets of its own, which its next setting ends. */
static enum {
    PAGE_NONE,
    PAGE_MAP,
    PAGE_WHITE
} s_page;

void rac3_ui2d_setting(int reg, uint64_t value) {
    /* The map's page sends its two sprites, each followed by a setting. */
    if (s_page == PAGE_MAP) {
        draw_written_sprite();
    }

    /* The white page sets its colour, then sends a fixed packet of sprites over the screen. */
    if (s_page == PAGE_WHITE && reg == 1) {
        anchor_at(rac3_ui2d_level().cursor);
        openrac_frame_fill(NULL, (uint32_t)value, OPENRAC_BLEND_MIX | OPENRAC_PICTURE_WHOLE);
    }
}

/* Draws the pause menu's map: the picture around it, and the map over it. */
void func_L01_0042EBF0(int flag) {
    s_page = PAGE_MAP;
    func_L01_0042EBF0__game(flag);
    s_page = PAGE_NONE;
}

/* Fades Zeldrin Starport's end to white: `fading` frames whose white grows, then `white` ones. */
void func_L10_003B4350(int fading, int white) {
    s_page = PAGE_WHITE;
    func_L10_003B4350__game(fading, white);
    s_page = PAGE_NONE;
}

/* The image of the glyph page a glyph is drawn from, given the TEX0 the font's getter returned for
 * it: the image FontTex0 kept against that handle (the font page its own tables named). Else, for
 * a print whose getter is not wrapped (the multiplayer executable's), the page whose table words
 * hold the handle's TBP and CBP fields, from the current font's header. */
static int glyph_page(unsigned long long tex0, openrac_game_ui_image* out) {
    /* A wrapped getter kept the page against the handle; the multiplayer one is not wrapped. */
    if (rac3_exec_program() != RAC3_EXEC_MULTIPLAYER && rac3_texture_image(tex0, 0, out)) {
        return 1;
    }

    /* A copy whose font tables are not known has no page to find. */
    if (!g_print.fonts_known) {
        return 0;
    }

    const gaddr pages = GREF(gaddr, g_print.fonts.pages);
    const gaddr palettes = GREF(gaddr, g_print.fonts.palettes);

    /* No font selected yet means no page tables to search. */
    if (pages == 0 || palettes == 0) {
        return 0;
    }

    const int font = rac3_ui_font_index();

    const int page = rac3_ui_font_page_of(
        font,
        (uint32_t)(tex0 & 0x3FFFu),
        (uint32_t)((tex0 >> 37) & 0x3FFFu),
        0x3FFFu,
        pages,
        palettes
    );

    return page >= 0 && rac3_ui_font_page(font, page, out);
}

/* FontTex0 (boot func_0038A0E0, frontbin's func_00389D00, the levels' func_L01_004047A8): the TEX0
 * of a font page, made of the words the print looked up in the font's tables (`page_word` in the
 * table of pages, `palette_word` in the palettes'). Run as the game's; the font page those words
 * name in the font's header is kept against the handle it returned (textures.c), so the glyphs
 * drawn from the handle read that image. */
static unsigned long long font_tex0_kept(
    unsigned long long handle, const FontTables* fonts, int page_word, int palette_word
) {
    const gaddr pages = GREF(gaddr, fonts->pages);
    const gaddr palettes = GREF(gaddr, fonts->palettes);
    openrac_game_ui_image image;

    /* Without a selected font's tables there is no page to keep. */
    if (pages != 0 && palettes != 0) {
        const int font = rac3_ui_font_index();

        const int page = rac3_ui_font_page_of(
            font, (uint32_t)page_word, (uint32_t)palette_word, 0xFFFFFFFFu, pages, palettes
        );

        /* Only a page found in the font's header is kept against the handle. */
        if (page >= 0 && rac3_ui_font_page(font, page, &image)) {
            rac3_texture_keep_font(handle, &image);
        }
    }

    return handle;
}

unsigned long long func_0038A0E0__game(int a, int b, int c, int d, int e);
unsigned long long func_00389D00__frontbin__game(int a, int b, int c, int d, int e);
unsigned long long func_L01_004047A8__game(int a, int b, int c, int d, int e);

/* Runs the boot program's FontTex0 and keeps the page it names against the handle. */
unsigned long long func_0038A0E0(int a, int b, int c, int d, int e) {
    return font_tex0_kept(func_0038A0E0__game(a, b, c, d, e), &kBootFonts, a, b);
}

/* Runs frontbin's FontTex0 and keeps the page it names against the handle. */
unsigned long long func_00389D00__frontbin(int a, int b, int c, int d, int e) {
    return font_tex0_kept(func_00389D00__frontbin__game(a, b, c, d, e), &kBootFonts, a, b);
}

/* Runs the level's FontTex0 and keeps the page it names against the handle. */
unsigned long long func_L01_004047A8(int a, int b, int c, int d, int e) {
    const FontTables fonts = level_fonts();

    return font_tex0_kept(func_L01_004047A8__game(a, b, c, d, e), &fonts, a, b);
}

/* The cut recorded last (record_scissor): left, top, right and bottom, past the last pixel kept. */
static float s_cut[4];

/* The 2D layer's scissor (SetScissor: the boot program's func_003A98B8, frontbin's func_003A9500,
 * the levels' copy func_L01_004C5C50, the multiplayer executable's): what the game cuts its 2D to,
 * x0 to x1 and y0 to y1 inclusive in the whole screen's pixels, kept within its screen (the size at
 * +0x150 and +0x152 of the program's frame block, rac3_ui_frame). Natively drawn quads are cut to
 * the same, placed where the game's own scissor goes in its list; the game's is still sent, for
 * what the list draws itself. */
static void record_scissor(gaddr cursor, int x0, int x1, int y0, int y1) {
    const int w = GREF(int16_t, rac3_ui_frame() + 0x150u) - 1;
    const int h = GREF(int16_t, rac3_ui_frame() + 0x152u) - 1;

    Rac3SplitCanvas view;

    /* A split-screen view reaches past what the game cuts it to: a cut that stops there is open on
     * that side. The layer cuts everything to the view itself. */
    if (rac3_split_canvas(&view)) {
        const float open = 4096.0f;
        const float cut[4] =
            {(float)x0 <= view.cut[0] ? -open : (float)x0,
             (float)y0 <= view.cut[1] ? -open : (float)y0,
             (float)(x1 + 1) >= view.cut[2] ? open : (float)(x1 + 1),
             (float)(y1 + 1) >= view.cut[3] ? open : (float)(y1 + 1)};

        rac3_ui_adapter_install();
        anchor_at(cursor);
        memcpy(s_cut, cut, sizeof(s_cut));
        openrac_ui_scissor(cut);
        return;
    }

    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = w < x1 ? w : x1;
    y1 = h < y1 ? h : y1;
    const float rect[4] = {(float)x0, (float)y0, (float)(x1 + 1), (float)(y1 + 1)};

    rac3_ui_adapter_install();
    anchor_at(cursor);
    memcpy(s_cut, rect, sizeof(s_cut));
    openrac_ui_scissor(rect);
}

/* Records the boot program's scissor, then sets the game's. */
void func_003A98B8(int x0, int x1, int y0, int y1) {
    record_scissor(kBoot.cursor, x0, x1, y0, y1);
    func_003A98B8__game(x0, x1, y0, y1);
}

/* Records frontbin's scissor, then sets the game's. */
void func_003A9500__frontbin(int x0, int x1, int y0, int y1) {
    record_scissor(kBoot.cursor, x0, x1, y0, y1);
    func_003A9500__frontbin__game(x0, x1, y0, y1);
}

/* Lines the level's scissor reaches further down than the game asks. */
static int s_scissor_down;

/* Draws the armour vendor's strip. Its scissor ends 176 lines below a place scaled to the picture's
 * height, those 176 unscaled: at 448 lines it cuts off the bottom of the chosen item's frame. They
 * are scaled here too (differences.json, armour-frame). */
void func_L01_004C3EB8(void) {
#ifndef RAC3_NTSC
    s_scissor_down = 176 * 448 / 416 - 176;
#endif /* RAC3_NTSC */
    func_L01_004C3EB8__game();
    s_scissor_down = 0;
}

/* Records the level's scissor, then sets the game's; returns the game's result. */
int func_L01_004C5C50(int x0, int x1, int y0, int y1) {
    y1 += s_scissor_down;
    record_scissor(rac3_ui2d_level().cursor, x0, x1, y0, y1);
    return func_L01_004C5C50__game(x0, x1, y0, y1);
}

/* OPENRAC_UI_LOG: how the prints' glyphs went to the window, now and then in the log. */
static void note_glyph(int from_page) {
    static int log = -1;
    static unsigned pages = 0, older = 0;

    /* The setting is read on the first call only. */
    if (log < 0) {
        log = openrac_env_string("OPENRAC_UI_LOG") != NULL;
    }

    /* Without OPENRAC_UI_LOG nothing is counted or logged. */
    if (!log) {
        return;
    }

    from_page ? ++pages : ++older;

    /* One line every 2000 glyphs keeps the log short. */
    if ((pages + older) % 2000 == 1) {
        fprintf(
            stderr, "ui2d: glyphs from their font page %u, from their texture %u\n", pages, older
        );
    }
}

/* A glyph: the cell (u, v) to (u + w, v + h) texels of tex0's page at the corners c (12.4, with the
 * game's offset), in rgba, or with a colour a corner (corners, else NULL; each triangle in its last
 * corner's, as the packet's PRIM 0x154 is unshaded). From the font's own page image when the
 * print's copy is known, else from the image the texture's handle names. False when the window does
 * not draw it, and the caller sends the game's packet. */
static int record_glyph_corners(
    const int c[4],
    int u,
    int v,
    int w,
    int h,
    uint32_t rgba,
    unsigned long long tex0,
    const uint32_t* corners
) {
    openrac_ui_glyph glyph;
    const int from_page = glyph_page(tex0, &glyph.page);
    float ofx, ofy;

    origin(&ofx, &ofy);
    glyph.rect[0] = ((float)c[0] - ofx) / 16.0f;
    glyph.rect[1] = ((float)c[1] - ofy) / 16.0f;
    glyph.rect[2] = ((float)c[2] - ofx) / 16.0f;
    glyph.rect[3] = ((float)c[3] - ofy) / 16.0f;
    note_glyph(from_page);
    rac3_menu_text_glyph(u, v, glyph.rect);

    /* A glyph of a known page draws from the page's distance field. */
    if (from_page) {
        glyph.cell[0] = (float)u;
        glyph.cell[1] = (float)v;
        glyph.cell[2] = (float)(u + w);
        glyph.cell[3] = (float)(v + h);

        /* A colour a corner when the print gave four, else the one colour. */
        for (int i = 0; i < 4; ++i) {
            glyph.rgba[i] = corners != NULL ? corners[i] : rgba;
        }

        anchor_at(0);

        /* A glyph the window does not draw is counted, and the caller sends the game's packet. */
        if (!openrac_ui_draw_glyph(&glyph)) {
            ++g_print.sent;
            return 0;
        }

        ++g_print.native;
        return 1;
    }

    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(&q, c[0], c[1], c[2], c[3], u * 16, v * 16, (u + w) * 16, (v + h) * 16);
    q.rgba = rgba;
    q.tex0 = tex0;

    /* Corner colours go with the record's corner flag. */
    if (corners != NULL) {
        memcpy(q.corners, corners, sizeof(q.corners));
        q.flags |= 4u;
    }

    /* A quad the window does not take is counted as the game's. */
    if (!send_quad(&q, g_print.cursor)) {
        ++g_print.sent;
        return 0;
    }

    ++g_print.native;

    return 1;
}

/* Records a glyph in one colour: record_glyph_corners with no corner colours. */
static int record_glyph(
    const int c[4], int u, int v, int w, int h, uint32_t rgba, unsigned long long tex0
) {
    return record_glyph_corners(c, u, v, w, h, rgba, tex0, NULL);
}

/* After a print whose glyphs were all drawn natively: its packet's header (a cnt tag and VIF
 * DIRECT of 6n + 1 quadwords, then the GIF tag), which the print writes last where the glyphs'
 * loops, none of them written, would have followed it, is taken out; what followed it (the
 * register the print restores) moves up in its place. */
static void drop_print_header(gaddr cursor, gaddr start) {
    const gaddr end = GREF(gaddr, cursor);
    gaddr h = start;

    /* Search the list from the print's start for its packet's header. */
    while (h + 32 <= end) {
        const uint32_t tag = GREF(uint32_t, h), direct = GREF(uint32_t, h + 12);
        const uint32_t qwc = tag & 0xFFFFu;

        /* A cnt tag with a VIF DIRECT of 6n + 1 quadwords is the print's header. */
        if ((tag & 0xFFFF0000u) == 0x10000000u && direct == (0x50000000u | qwc) && qwc % 6 == 1) {
            break;
        }

        h += 16;
    }

    /* No header found, or too much after it, means the list is not the print's packet. */
    if (h + 32 > end || end - (h + 32) > 256) {
        return; /* not the packet the print writes */
    }

    const uint32_t rest = end - (h + 32);

    memmove(G(h), G(h + 32), rest);
    GREF(gaddr, cursor) = h + rest;
}

/* A print starts: its glyphs are recorded from here on, read with `fonts` (NULL: as older
 * records). */
typedef struct Print {
    gaddr start;
} Print;

/* Starts recording a print at the list's cursor; returns where its packet starts. */
static Print print_begin(gaddr cursor, const FontTables* fonts) {
    const Print p = {GREF(gaddr, cursor)};

    g_print.cursor = cursor;
    g_print.anchor = p.start;
    g_print.fonts_known = fonts != NULL;

    /* A print without known tables keeps the last tables, which it does not read. */
    if (fonts != NULL) {
        g_print.fonts = *fonts;
    }

    g_print.native = 0;
    g_print.sent = 0;
    ++g_glyphs;
    rac3_ui_adapter_install();
    openrac_ui_line_begin();

    return p;
}

/* Ends a print, taking its unused header out when every glyph was drawn natively. */
static void print_end(gaddr cursor, Print p) {
    --g_glyphs;
    openrac_ui_line_end();
    rac3_menu_text_end();

    /* Only a print drawn wholly natively has its unused header taken out. */
    if (g_print.native > 0 && g_print.sent == 0) {
        drop_print_header(cursor, p.start);
    }
}

void rac3_menu_log_text(float x, float y, gaddr text, int length); /* menu_log.c */

/* A print of `text` at (`x`, `y`) starts: for the menu log and for the mouse in the menus. */
static void note_text(float x, float y, gaddr text, int length) {
    rac3_menu_log_text(x, y, text, length);
    rac3_menu_text_begin(text, length);
}

/* Begins a print of `text` at (`x`, `y`) with the level's fonts at the display list `cursor`. */
static Print level_print_begin(gaddr cursor, float x, float y, gaddr text, int length) {
    const FontTables fonts = level_fonts();

    note_text(x, y, text, length);
    return print_begin(cursor, &fonts);
}

/* The font's prints: a string, glyph by glyph. */
void func_0038EBC8(
    float a0,
    float a1,
    float a2,
    float a3,
    unsigned long long a4,
    gaddr a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a10,
    float a11
) {
    note_text(a0, a1, (gaddr)a5, a6); /* x, y, the text, its length (-1: to its end) */
    const Print p = print_begin(kBoot.cursor, &kBootFonts);

    func_0038EBC8__game(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
    print_end(kBoot.cursor, p);
}

/* The shaded print: func_0038EBC8's with a colour for each glyph's corner (colours: four RGBAQ
 * doublewords, the corners in the strip's order), its glyphs through func_0038BC30, the same
 * packet. Its prototype is its C's (rac3-decomp): the colours' address first ($a0), then
 * func_0038EBC8's integer arguments, then its floats. */
void func_0038F458(
    gaddr colours,
    gaddr a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a0,
    float a1,
    float a2,
    float a3,
    float a10,
    float a11
) {
    note_text(a0, a1, (gaddr)a5, a6);
    const Print p = print_begin(kBoot.cursor, &kBootFonts);

    func_0038F458__game(colours, a5, a6, a7, a8, a9, a0, a1, a2, a3, a10, a11);
    print_end(kBoot.cursor, p);
}

/* The level's copies of the two prints (Veldin's 0x00410208 and 0x00410A98). */
void func_L01_00410208(
    float a0,
    float a1,
    float a2,
    float a3,
    int a4,
    int a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a10,
    float a11
) {
    const gaddr cursor = rac3_ui2d_level().cursor;

    const Print p = level_print_begin(cursor, a0, a1, (gaddr)a5, a6);

    func_L01_00410208__game(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
    print_end(cursor, p);
}

/* Wraps the level's shaded print, recording its glyphs as func_0038F458 does. */
void func_L01_00410A98(
    float a0,
    float a1,
    float a2,
    float a3,
    int colours,
    int a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a10,
    float a11
) {
    const gaddr cursor = rac3_ui2d_level().cursor;

    const Print p = level_print_begin(cursor, a0, a1, (gaddr)a5, a6);

    func_L01_00410A98__game(a0, a1, a2, a3, colours, a5, a6, a7, a8, a9, a10, a11);
    print_end(cursor, p);
}

/* A glyph in one colour: the cell (u, v), w x h texels, at (x, y), fw x fh pixels. -1: not drawn natively (the caller runs the game's). */
static int glyph(
    int u,
    int v,
    int w,
    int h,
    long long t0,
    long long t1,
    int flag,
    float x,
    float y,
    float fw,
    float fh
) {
    int c[4];

    /* The game draws these in its prints alone. */
    if (g_glyphs <= 0) {
        return -1;
    }

    /* A glyph off the chip's used window is left out, as the game does. */
    if (!glyph_corners(x, y, fw, fh, flag, c)) {
        return 0;
    }

    return record_glyph(c, u, v, w, h, (uint32_t)t0, (unsigned long long)t1) ? 1 : -1;
}

/* Wraps the boot program's one-colour glyph: natively inside a print, else the game's. */
int func_0038BA50(
    int u,
    int v,
    int w,
    int h,
    long long t0,
    long long t1,
    int flag,
    float x,
    float y,
    float fw,
    float fh
) {
    const int r = glyph(u, v, w, h, t0, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : func_0038BA50__game(u, v, w, h, t0, t1, flag, x, y, fw, fh);
}

/* Wraps the level's one-colour glyph, as func_0038BA50. */
int func_L01_004064A8(
    int u,
    int v,
    int w,
    int h,
    long long t0,
    long long t1,
    int flag,
    float x,
    float y,
    float fw,
    float fh
) {
    const int r = glyph(u, v, w, h, t0, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : func_L01_004064A8__game(u, v, w, h, t0, t1, flag, x, y, fw, fh);
}

/* func_0038BA50 with a colour a corner (colours: four RGBAQ doublewords): natively for a glyph,
 * its corners each in their colour (the shaded print's). */
static int glyph_shaded(
    int u,
    int v,
    int w,
    int h,
    gaddr colours,
    long long t1,
    int flag,
    float x,
    float y,
    float fw,
    float fh
) {
    int c[4];

    /* The game draws these in its prints alone. */
    if (g_glyphs <= 0) {
        return -1;
    }

    const uint32_t corners[4] = {
        GREF(uint32_t, colours),
        GREF(uint32_t, colours + 8),
        GREF(uint32_t, colours + 16),
        GREF(uint32_t, colours + 24),
    };
    const int same =
        corners[1] == corners[0] && corners[2] == corners[0] && corners[3] == corners[0];

    /* A glyph off the chip's used window is left out, as the game does. */
    if (!glyph_corners(x, y, fw, fh, flag, c)) {
        return 0;
    }

    return record_glyph_corners(
               c, u, v, w, h, corners[0], (unsigned long long)t1, same ? NULL : corners
           )
               ? 1
               : -1;
}

/* Wraps the boot program's glyph with a colour a corner: natively in a print, else the game's. */
int func_0038BC30(
    float x,
    float y,
    float fw,
    float fh,
    int u,
    int v,
    int w,
    int h,
    gaddr colours,
    long long t1,
    int flag
) {
    const int r = glyph_shaded(u, v, w, h, colours, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : func_0038BC30__game(x, y, fw, fh, u, v, w, h, colours, t1, flag);
}

/* Wraps the level's glyph with a colour a corner, as func_0038BC30. */
int func_L01_00406688(
    int u,
    int v,
    int w,
    int h,
    gaddr colours,
    long long t1,
    int flag,
    float x,
    float y,
    float fw,
    float fh
) {
    const int r = glyph_shaded(u, v, w, h, colours, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : func_L01_00406688__game(u, v, w, h, colours, t1, flag, x, y, fw, fh);
}

/* A glyph with its drop shadow: the shadow first, in t1, moved by (dx, dy) pixels, then the glyph
 * in t0, both of the cell (x, y), w x h texels, of the texture t2. */
static int glyph_shadowed(
    int x,
    int y,
    int w,
    int h,
    long long t0,
    long long t1,
    long long t2,
    int snap,
    float sx,
    float sy,
    float sw,
    float sh,
    float dx,
    float dy
) {
    int c[4];

    /* The game draws these in its prints alone. */
    if (g_glyphs <= 0) {
        return -1;
    }
    /* The game tests the glyph's own corners and moves the shadow's by whole sixteenths. */
    int x0 = (int)(sx * 16.0f) + SCREEN_OFX - 8;
    int x1 = (int)((sx + sw) * 16.0f) + SCREEN_OFX - 8;
    int y0 = (int)(sy * 16.0f) + SCREEN_OFY - 8;
    int y1 = (int)((sy + sh) * 16.0f) + SCREEN_OFY - 8;

    /* A glyph off the chip's used window is left out with its shadow, as the game does. */
    if (glyph_outside(x0, y0, x1, y1)) {
        return 0;
    }

    const int ddx = (int)(dx * 16.0f), ddy = (int)(dy * 16.0f);
    int shadow[4] = {x0 + ddx, y0 + ddy, x1 + ddx, y1 + ddy};

    /* Snapped corners sit on pixel centres, the shadow's too. */
    if (snap) {
        /* Snap each of the shadow's corners. */
        for (int i = 0; i < 4; ++i) {
            shadow[i] = (shadow[i] & 0xFFF0) + 8;
        }

        x0 = (x0 & 0xFFF0) + 8, x1 = (x1 & 0xFFF0) + 8;
        y0 = (y0 & 0xFFF0) + 8, y1 = (y1 & 0xFFF0) + 8;
    }

    c[0] = x0, c[1] = y0, c[2] = x1, c[3] = y1;

    /* A shadow the window does not draw leaves the whole glyph to the game. */
    if (!record_glyph(shadow, x, y, w, h, (uint32_t)t1, (unsigned long long)t2)) {
        return -1;
    }

    record_glyph(c, x, y, w, h, (uint32_t)t0, (unsigned long long)t2);

    return 1;
}

/* Wraps the boot program's glyph with its drop shadow: natively inside a print, else the game's. */
int func_0038BE10(
    float sx,
    float sy,
    float sw,
    float sh,
    float dx,
    float dy,
    int x,
    int y,
    int w,
    int h,
    long long t0,
    long long t1,
    long long t2,
    int snap
) {
    const int r = glyph_shadowed(x, y, w, h, t0, t1, t2, snap, sx, sy, sw, sh, dx, dy);

    return r >= 0 ? r : func_0038BE10__game(sx, sy, sw, sh, dx, dy, x, y, w, h, t0, t1, t2, snap);
}

/* Wraps the level's shadowed glyph, as func_0038BE10. */
int func_L01_00406868(
    int x,
    int y,
    int w,
    int h,
    long long t0,
    long long t1,
    long long t2,
    int snap,
    float sx,
    float sy,
    float sw,
    float sh,
    float dx,
    float dy
) {
    const int r = glyph_shadowed(x, y, w, h, t0, t1, t2, snap, sx, sy, sw, sh, dx, dy);

    return r >= 0 ? r
                  : func_L01_00406868__game(x, y, w, h, t0, t1, t2, snap, sx, sy, sw, sh, dx, dy);
}

/* Sets `q` to a w x h screen rectangle at (x, y) in `rgba`, with the uw x vh texels at (u, v) of the
 * texture `tex0` over it. */
static void textured_rect(
    openrac_game_ui_rect* q,
    int x,
    int y,
    int w,
    int h,
    int u,
    int v,
    int uw,
    int vh,
    uint32_t rgba,
    unsigned long long tex0
) {
    memset(q, 0, sizeof(*q));
    openrac_ui_rect(
        q,
        to_screen_x(x * 16),
        to_screen_y(y * 16),
        to_screen_x((x + w) * 16),
        to_screen_y((y + h) * 16),
        u * 16,
        v * 16,
        (u + uw) * 16,
        (v + vh) * 16
    );
    q->rgba = rgba;
    q->tex0 = tex0;
}

/* Set while the Flux Rifle's scope is drawn and its sides are to be covered (scope_begin, below). */
static int g_scope;
/* The quarters the scope has drawn, 0 outside it: four that darken, then four of its mask. */
static int g_scope_quarters = -1;

/* Draws a quarter of the scope, carried on to the side of a view wider than the game's: past the
 * game's screen, so neither the picture's sides nor a split-screen view's scissor cuts the two, which
 * meet half a pixel outside them. False when the window does not draw it. */
static int scope_quarter(const openrac_game_ui_rect* quarter, gaddr cursor, uint32_t how) {
    openrac_game_ui_rect strip;
    float left, right, ofx, ofy;

    rac3_view_sides(&left, &right);
    origin(&ofx, &ofy);

    const int from = (int)(ofx + left * 16.0f), to = (int)(ofx + right * 16.0f);

    if (!g_scope || !rac3_scope_side(quarter, from, to, &strip)) {
        return send_textured(quarter, cursor, how);
    }

    /* No cut recorded yet is none. */
    const int cut = s_cut[2] > s_cut[0];
    const float width = (float)GREF(int16_t, rac3_ui_frame() + 0x150u);
    const float rows[4] = {0.0f, s_cut[1], width, s_cut[3]};

    anchor_at(cursor);
    openrac_ui_scissor(cut ? rows : NULL);
    openrac_frame_unclipped(1);

    const int drawn = send_textured(quarter, cursor, how) && send_textured(&strip, cursor, how);

    openrac_frame_unclipped(0);
    openrac_ui_scissor(cut ? s_cut : NULL);

    return drawn;
}

/* The width of the scope's lens for its height: the game's whole screen, 512 by 448. */
#define SCOPE_SHAPE (512.0f / 448.0f)

/* Draws a quarter of the scope in a split-screen view, which has another shape than the screen: the
 * lens keeps its own in the middle of the view, and its outer edge goes on to the view's edges. `w`
 * and `h` are the game's: they run from the outer corner in. False when the window does not draw
 * it. */
static int scope_view_quarter(
    const Rac3SplitCanvas* view,
    gaddr cursor,
    int w,
    int h,
    const int texels[4],
    uint32_t rgba,
    unsigned long long tex0
) {
    float left, right;

    rac3_view_sides(&left, &right);

    /* The view's half and the lens's, in the canvas's pixels. */
    const float half_w = (right - left) * 0.5f / view->scale;
    const float half_h = view->height * 0.5f + view->down;
    const float lens_h = fminf(half_h, half_w / SCOPE_SHAPE);
    const float lens_w = lens_h * SCOPE_SHAPE;
    const int from_x = w > 0 ? -1 : 1, from_y = h > 0 ? -1 : 1;
    const int x = (int)(view->width * 0.5f), y = (int)(view->height * 0.5f);
    const int lens_x = x + from_x * (int)lens_w, lens_y = y + from_y * (int)lens_h;
    const int edge_x = x + from_x * (int)(half_w + 1.0f),
              edge_y = y + from_y * (int)(half_h + 1.0f);
    const int u = texels[0], v = texels[1], uw = texels[2], vh = texels[3];
    openrac_game_ui_rect q;

    anchor_at(cursor);
    textured_rect(&q, lens_x, lens_y, x - lens_x, y - lens_y, u, v, uw, vh, rgba, tex0);
    int drawn = send_textured(&q, cursor, 0);

    /* Beside the lens, the texels of its side edge. */
    textured_rect(&q, edge_x, lens_y, lens_x - edge_x, y - lens_y, u, v, 0, vh, rgba, tex0);
    drawn = drawn && send_textured(&q, cursor, 0);

    /* Above or below it, those of its corner, where a tall view goes on. */
    if (half_h - lens_h > 1.0f) {
        textured_rect(&q, edge_x, edge_y, x - edge_x, lens_y - edge_y, u, v, 0, 0, rgba, tex0);
        drawn = drawn && send_textured(&q, cursor, 0);
    }

    return drawn;
}

/* The lines of the buffer the scope reads the frame from: PAL's shows its 448 lines on 512. */
#ifdef RAC3_NTSC
#define SCOPE_LINES 448.0f
#else
#define SCOPE_LINES 512.0f
#endif /* RAC3_NTSC */

/* A quad of the scope, in the glyph quad's arguments: a quarter that darkens, a quarter of its mask,
 * whose ALPHA_1 keeps the colours and writes the alpha alone, or the frame over itself by that mask.
 * False when the window does not draw it. */
static int scope_quad(
    gaddr cursor,
    int x,
    int y,
    int w,
    int h,
    int u,
    int v,
    int uw,
    int vh,
    uint32_t rgba,
    unsigned long long tex0
) {
    /* The game's own images have a palette (TEX0's format 0x13 or 0x14): any other is the frame. */
    if (((tex0 >> 20) & 0x3Fu) >= 0x13u) {
        const uint32_t how = g_scope_quarters++ < 4 ? 0u : OPENRAC_UI_MASK;
        openrac_game_ui_rect q;
        Rac3SplitCanvas view;

        /* One of two players' views draws the first four only. */
        if (rac3_split_canvas(&view)) {
            const int texels[4] = {u, v, uw, vh};

            return scope_view_quarter(&view, cursor, w, h, texels, rgba, tex0);
        }

        textured_rect(&q, x, y, w, h, u, v, uw, vh, rgba, tex0);
        return scope_quarter(&q, cursor, how);
    }

    /* Without native frames the game's packet draws the frame. */
    if (!openrac_frame_native()) {
        return 0;
    }

    /* The texture is the frame itself, 512 texels wide, or its copy, 256 each way. */
    const float width = (float)(1u << ((tex0 >> 26) & 0xFu));
    const float lines = width < 512.0f ? width : SCOPE_LINES;
    const float part[4] =
        {(float)u / width, (float)v / lines, (float)(u + uw) / width, (float)(v + vh) / lines};

    anchor_at(cursor);
    openrac_frame_zoom(part, rgba);

    return 1;
}

/* The glyph quad: a w x h screen rectangle at (x, y) textured from (u, v) .. (u + uw, v + vh) of
 * the texture a9 in colour a8. */
static int glyph_quad(
    gaddr cursor,
    int x,
    int y,
    int w,
    int h,
    int u,
    int v,
    int uw,
    int vh,
    long long a8,
    long long a9
) {
    /* Inside a print, a glyph of the font's page (the button icons in a text): from the page. */
    openrac_ui_glyph glyph;

    /* A glyph of a print whose page is known draws from the page. */
    if (g_glyphs > 0 && glyph_page((unsigned long long)a9, &glyph.page)) {
        float vx, vy;
        rac3_ui_view_corner(&vx, &vy);
        glyph.cell[0] = (float)u;
        glyph.cell[1] = (float)v;
        glyph.cell[2] = (float)(u + uw);
        glyph.cell[3] = (float)(v + vh);
        glyph.rect[0] = (float)x - 0.5f + vx;
        glyph.rect[1] = (float)y - 0.5f + vy;
        glyph.rect[2] = (float)(x + w) - 0.5f + vx;
        glyph.rect[3] = (float)(y + h) - 0.5f + vy;

        /* The glyph quad has one colour for every corner. */
        for (int i = 0; i < 4; ++i) {
            glyph.rgba[i] = (uint32_t)a8;
        }

        anchor_at(cursor);
        return openrac_ui_draw_glyph(&glyph);
    }

    /* The scope's quads are its own. */
    if (g_scope_quarters >= 0) {
        return scope_quad(cursor, x, y, w, h, u, v, uw, vh, (uint32_t)a8, (unsigned long long)a9);
    }

    openrac_game_ui_rect q;

    textured_rect(&q, x, y, w, h, u, v, uw, vh, (uint32_t)a8, (unsigned long long)a9);

    return send_quad(&q, cursor);
}

/* Wraps the boot program's glyph quad: through the window, else the game's packet. */
void func_0038B8B0(
    int x, int y, int w, int h, int u, int v, int uw, int vh, long long a8, long long a9
) {
    /* A quad the window does not draw goes out as the game's packet. */
    if (!glyph_quad(kBoot.cursor, x, y, w, h, u, v, uw, vh, a8, a9)) {
        func_0038B8B0__game(x, y, w, h, u, v, uw, vh, a8, a9);
    }
}

/* Set while a screen warp runs, whose quads are its own (warp_begin, below). */
static int g_warp;

/* A quad of a screen warp (below), in the glyph quad's arguments: a quarter of its mask, or the
 * frame over itself by that mask. False when the window does not draw it. */
static int warp_quad(
    int x, int y, int w, int h, int u, int v, int uw, int vh, uint32_t rgba, unsigned long long tex0
) {
    /* The game's own images have a palette (TEX0's format 0x13 or 0x14): any other is the frame. */
    if (((tex0 >> 20) & 0x3Fu) >= 0x13u) {
        openrac_game_ui_rect q;

        textured_rect(&q, x, y, w, h, u, v, uw, vh, rgba, tex0);
        return send_textured(&q, rac3_ui2d_level().cursor, OPENRAC_UI_MASK);
    }

    /* Without native frames the game's packet draws the frame. */
    if (!openrac_frame_native()) {
        return 0;
    }

    /* The texture is the frame itself, 512 texels wide, or its half-size copy. */
    const float width = (float)(1u << ((tex0 >> 26) & 0xFu));
    const float height = (float)GREF(int16_t, rac3_ui_frame() + 0x152u) * width / 512.0f;

    const float part[4] =
        {(float)u / width, (float)v / height, (float)(u + uw) / width, (float)(v + vh) / height};

    anchor_at(rac3_ui2d_level().cursor);
    openrac_frame_zoom(part, rgba);

    return 1;
}

/* Wraps the level's glyph quad, as func_0038B8B0. */
void func_L01_00406078(
    int x, int y, int w, int h, int u, int v, int uw, int vh, long long a8, long long a9
) {
    const int drawn =
        g_warp ? warp_quad(x, y, w, h, u, v, uw, vh, (uint32_t)a8, (unsigned long long)a9)
               : glyph_quad(rac3_ui2d_level().cursor, x, y, w, h, u, v, uw, vh, a8, a9);

    /* A quad the window does not draw goes out as the game's packet. */
    if (!drawn) {
        func_L01_00406078__game(x, y, w, h, u, v, uw, vh, a8, a9);
    }
}

/* A picture w x h at (x, y) in fractions of a pixel, from (u, v), tw x th texels of `tex0`, a colour
 * a corner (four RGBA words), shaded: a letter of the vendor's own text (func_L01_004BE6B8). The corners are a glyph's
 * (glyph_corners); 0 when off the chip's used window, else 1, as the game returns. */
int func_L01_00406210(
    float x, float y, float w, float h, int u, int v, int tw, int th, gaddr colours, long long tex0
) {
    openrac_game_ui_rect q;
    int c[4];

    /* A picture off the chip's used window is left out, as the game does. */
    if (!glyph_corners(x, y, w, h, 0, c)) {
        return 0;
    }

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(&q, c[0], c[1], c[2], c[3], u * 16, v * 16, (u + tw) * 16, (v + th) * 16);
    q.tex0 = (uint64_t)tex0;
    q.flags = 4u | 32u;

    /* Each corner takes its own colour word. */
    for (int i = 0; i < 4; ++i) {
        q.corners[i] = GREF(uint32_t, colours + 4u * (gaddr)i);
    }

    /* A picture the window does not draw goes out as the game's packet. */
    return send_quad(&q, rac3_ui2d_level().cursor)
               ? 1
               : func_L01_00406210__game(x, y, w, h, u, v, tw, th, colours, tex0);
}

/* DrawFramebufferRect: a box of plain colour, its alpha not read, in a buffer of w x h pixels. The
 * game's C runs for the settings it leaves. */
void func_L01_00415A58(int x0, int y0, int x1, int y1, int w, int h, unsigned int rgba) {
    const int left = 0x8000 - w * 8, top = 0x8000 - h * 8;
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(&q, left + x0 * 16, top + y0 * 16, left + x1 * 16, top + y1 * 16, 0, 0, 0, 0);
    q.rgba = (rgba & 0xFFFFFFu) | 0x80000000u;
    q.flags = 8u;
    send_quad(&q, rac3_ui2d_level().cursor);
    func_L01_00415A58__game(x0, y0, x1, y1, w, h, rgba);
}

/* A box of flat colour, mixed by its alpha: its corners in pixels, or in sixteenths of one. */
void func_L01_00421738(int x0, int y0, int x1, int y1, long long rgba, int sixteenths) {
    /* Pixels are taken from their middle's left: half a pixel more than the other routines. */
    const int scale = sixteenths ? 1 : 16, back = sixteenths ? 0 : 8;
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(
        &q,
        to_screen_x(x0 * scale - back),
        to_screen_y(y0 * scale - back),
        to_screen_x(x1 * scale - back),
        to_screen_y(y1 * scale - back),
        0,
        0,
        0,
        0
    );
    q.rgba = (uint32_t)rgba;
    q.flags = 8u;

    /* A box the window does not draw goes out as the game's packet. */
    if (!send_quad(&q, rac3_ui2d_level().cursor)) {
        func_L01_00421738__game(x0, y0, x1, y1, rgba, sixteenths);
    }
}

/* A picture turned by `angle` about (x, y), in 16ths of a pixel, its u x v texels with a colour a
 * corner (four RGBA words), shaded: the hero's arrow on the map. With `half` it reaches from its
 * middle to one side alone. */
void func_L01_00420E80(
    int u,
    int v,
    long long tex0,
    int half,
    gaddr colours,
    float x,
    float y,
    float w,
    float h,
    float angle
) {
    const float s = func_L01_0040E910(angle), c = func_L01_0040E8F8(angle);
    const float ax = h * s, ay = h * c;
    const float bx = -w * c, by = w * s;
    /* How far each corner goes along a and b, in the packet's order. */
    const float far = half ? 0.0f : 1.0f;
    const float along_a[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
    const float along_b[4] = {far, -1.0f, far, -1.0f};
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner is 12.4 already, so it only takes the game's offset. */
    for (int i = 0; i < 4; ++i) {
        q.x[i] = (uint32_t)to_screen_x((int)(x + along_a[i] * ax + along_b[i] * bx));
        q.y[i] = (uint32_t)to_screen_y((int)(y + along_a[i] * ay + along_b[i] * by));
        q.u[i] = (i & 1) != 0 ? (uint32_t)u * 16u : 0u;
        q.v[i] = (i & 2) != 0 ? (uint32_t)v * 16u : 0u;
        q.corners[i] = GREF(uint32_t, colours + 4u * (gaddr)i);
    }

    q.tex0 = (unsigned long long)tex0;
    q.flags = 4u | 32u;

    /* A picture the window does not draw goes out as the game's packet. */
    if (!send_quad(&q, rac3_ui2d_level().cursor)) {
        func_L01_00420E80__game(u, v, tex0, half, colours, x, y, w, h, angle);
    }
}

/* func_0038B8B0 turned by ang (its sine s, cosine c, the program's own) about its centre: the
 * corners centre +- a +- b, a = h/2 (sin, cos), b = w/2 (-cos, sin), as the game sums them. The
 * picture that slides keeps its sides, which the game cuts to whole pixels. */
static int turned_glyph_quad(
    gaddr cursor,
    int x,
    int y,
    int w,
    int h,
    int u,
    int v,
    int du,
    int dv,
    float s,
    float c,
    long long col,
    long long tex
) {
    const int hw = w >> 1, hh = h >> 1;
    const float cx = (float)(x + hw), cy = (float)(y + hh);
    const float ax = (float)hh * s, ay = (float)hh * c;
    const float bx = (float)-hw * c, by = (float)hw * s;
    const float px[4] = {(cx - ax) + bx, (cx - ax) - bx, (cx + ax) + bx, (cx + ax) - bx};
    const float py[4] = {(cy - ay) + by, (cy - ay) - by, (cy + ay) + by, (cy + ay) - by};
    const int us[4] = {u << 4, (u + du) << 4, u << 4, (u + du) << 4};
    const int vs[4] = {v << 4, v << 4, (v + dv) << 4, (v + dv) << 4};
    const int slides = is_slide(x, w);
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner goes to the chip's 12.4 with the game's offset, cut to 16 bits. */
    for (int i = 0; i < 4; ++i) {
        const float side = slide_left + ((i & 1) != 0 ? slide_width : 0.0f);
        const int across = slides ? (int)lrintf(side * 16.0f) : (int)px[i] << 4;

        q.x[i] = (uint32_t)to_screen_x(across) & 0xFFFFu;
        q.y[i] = (uint32_t)to_screen_y((int)py[i] << 4) & 0xFFFFu;
        q.u[i] = (uint32_t)us[i];
        q.v[i] = (uint32_t)vs[i];
    }

    q.rgba = (uint32_t)col;
    q.tex0 = (unsigned long long)tex;

    return send_quad(&q, cursor);
}

/* Wraps the boot program's turned glyph quad, turned by the program's own sine and cosine. */
void func_0038B500(
    int x,
    int y,
    int w,
    int h,
    int u,
    int v,
    int du,
    int dv,
    float ang,
    long long col,
    long long tex
) {
    const float s = func_0038D490(ang), c = func_0038D478(ang);

    /* A quad the window does not draw goes out as the game's packet. */
    if (!turned_glyph_quad(kBoot.cursor, x, y, w, h, u, v, du, dv, s, c, col, tex)) {
        func_0038B500__game(x, y, w, h, u, v, du, dv, ang, col, tex);
    }
}

/* Wraps the level's turned glyph quad, as func_0038B500. */
void func_L01_00405CC8(
    int x,
    int y,
    int w,
    int h,
    int u,
    int v,
    int du,
    int dv,
    float ang,
    long long col,
    long long tex
) {
    const float s = func_L01_0040E910(ang), c = func_L01_0040E8F8(ang);

    /* A quad the window does not draw goes out as the game's packet. */
    if (!turned_glyph_quad(rac3_ui2d_level().cursor, x, y, w, h, u, v, du, dv, s, c, col, tex)) {
        func_L01_00405CC8__game(x, y, w, h, u, v, du, dv, ang, col, tex);
    }
}

/* A quad of tex centred on (px, py), sx by sy, turned by ang (its sine s and cosine c) about the
 * pivot (ax, ay: 0 to 1 of the quad), its w x h texels mirrored by fx, fy, in one colour:
 * Going Commando's func_0027E4A8, the corners as the game works them out. */
static int rotated_sprite(
    gaddr cursor,
    float px,
    float py,
    float sx,
    float sy,
    float s,
    float c,
    int w,
    int h,
    long long tex,
    int rgba,
    int fx,
    int fy,
    float ax,
    float ay
) {
    const float vx = sy * s, vy = sy * c;
    const float hx = sx * c, hy = -sx * s;
    const float iu = 1.0f - ax, iv = 1.0f - ay;

    const float cx[4] =
        {(px + vx * iv) - hx * iu,
         (px + vx * iv) + hx * ax,
         (px - vx * ay) - hx * iu,
         (px - vx * ay) + hx * ax};
    const float cy[4] =
        {(py + vy * iv) - hy * iu,
         (py + vy * iv) + hy * ax,
         (py - vy * ay) - hy * iu,
         (py - vy * ay) + hy * ax};
    const int left = (uint8_t)fx ? w << 4 : 0x10, right = (uint8_t)fx ? 0x10 : w << 4;
    const int top = (uint8_t)fy ? h << 4 : 0x10, bottom = (uint8_t)fy ? 0x10 : h << 4;
    const int us[4] = {left, right, left, right}, vs[4] = {top, top, bottom, bottom};
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner goes to the chip's 12.4 with the game's offset, cut to 16 bits. */
    for (int i = 0; i < 4; ++i) {
        q.x[i] = (uint32_t)to_screen_x((int)(cx[i] * 16.0f)) & 0xFFFFu;
        q.y[i] = (uint32_t)to_screen_y((int)(cy[i] * 16.0f)) & 0xFFFFu;
        q.u[i] = (uint32_t)us[i];
        q.v[i] = (uint32_t)vs[i];
    }

    q.rgba = (uint32_t)rgba;
    q.tex0 = (unsigned long long)tex;

    return send_quad(&q, cursor);
}

/* Wraps the boot program's turned sprite: through the window, else the game's packet. */
void func_0038C0B8(
    float px,
    float py,
    float sx,
    float sy,
    float ang,
    int w,
    int h,
    long long tex,
    int z,
    int rgba,
    int fx,
    int fy,
    float ax,
    float ay
) {
    const float s = func_0038D490(ang), c = func_0038D478(ang);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!rotated_sprite(kBoot.cursor, px, py, sx, sy, s, c, w, h, tex, rgba, fx, fy, ax, ay)) {
        func_0038C0B8__game(px, py, sx, sy, ang, w, h, tex, z, rgba, fx, fy, ax, ay);
    }
}

/* Wraps the level's turned sprite, as func_0038C0B8. */
void func_L01_00406B10(
    float px,
    float py,
    float sx,
    float sy,
    float ang,
    int w,
    int h,
    long long tex,
    int z,
    int rgba,
    int fx,
    int fy,
    float ax,
    float ay
) {
    const float s = func_L01_0040E910(ang), c = func_L01_0040E8F8(ang);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!rotated_sprite(
            rac3_ui2d_level().cursor, px, py, sx, sy, s, c, w, h, tex, rgba, fx, fy, ax, ay
        )) {
        func_L01_00406B10__game(px, py, sx, sy, ang, w, h, tex, z, rgba, fx, fy, ax, ay);
    }
}

/* A ring's segment: four XYZ2 doublewords, UV words and colours (each triangle in its last
 * corner's colour: the packet's PRIM is unshaded), the texture, and its wrap, clamped when
 * `clamped` (CLAMP_1 5) else repeated: Going Commando's func_0027E920. */
static int ring_segment(
    gaddr cursor, gaddr xyz, gaddr uv, gaddr colours, long long tex0, int clamped
) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner's XYZ2, UV word and colour unpack into the record. */
    for (int i = 0; i < 4; ++i) {
        const uint64_t w = GREF(uint64_t, xyz + 8u * (gaddr)i);
        const uint32_t t = GREF(uint32_t, uv + 4u * (gaddr)i);

        q.x[i] = (uint32_t)(w & 0xFFFFu);
        q.y[i] = (uint32_t)((w >> 16) & 0xFFFFu);
        q.u[i] = t & 0x3FFFu;
        q.v[i] = (t >> 16) & 0x3FFFu;
        q.corners[i] = GREF(uint32_t, colours + 4u * (gaddr)i);
    }

    q.tex0 = (unsigned long long)tex0;
    q.flags = 4u | 16u;
    q.clamp = clamped ? 5u : 0u;

    return send_quad(&q, cursor);
}

/* Wraps the boot program's ring segment: through the window, else the game's packet. */
void func_0038C518(gaddr xyz, gaddr uv, gaddr colours, long long tex0, int clamped) {
    /* A segment the window does not draw goes out as the game's packet. */
    if (!ring_segment(kBoot.cursor, xyz, uv, colours, tex0, clamped)) {
        func_0038C518__game(xyz, uv, colours, tex0, clamped);
    }
}

/* Wraps the level's ring segment, as func_0038C518. */
void func_L01_00406F70(gaddr xyz, gaddr uv, gaddr colours, long long tex0, int clamped) {
    /* A segment the window does not draw goes out as the game's packet. */
    if (!ring_segment(rac3_ui2d_level().cursor, xyz, uv, colours, tex0, clamped)) {
        func_L01_00406F70__game(xyz, uv, colours, tex0, clamped);
    }
}

/* A box shaded from one colour on its left to another on its right (func_0038C6F0's: the menus'
 * separators and the highlighted row): four XYZ2 doublewords, sent in the strip order 0, 2, 1, 3,
 * and two colours, the first for corners 0 and 2, untextured: Going Commando's func_0027EA28.
 * `down` moves it down the screen, in sixteenths of a line. */
static int shaded_box_down(gaddr cursor, gaddr xyz, gaddr colours, uint32_t down) {
    static const int order[4] = {0, 2, 1, 3};
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Corners go in strip order; the first two take the left colour. */
    for (int i = 0; i < 4; ++i) {
        const uint64_t w = GREF(uint64_t, xyz + 8u * (gaddr)order[i]);

        q.x[i] = (uint32_t)(w & 0xFFFFu);
        q.y[i] = (uint32_t)((w >> 16) & 0xFFFFu) + down;
        q.corners[i] = GREF(uint32_t, colours + 4u * (i < 2 ? 0u : 1u));
    }

    q.flags = 4u | 8u | 32u;

    return send_quad(&q, cursor);
}

/* The same box where the game puts it. */
static int shaded_box(gaddr cursor, gaddr xyz, gaddr colours) {
    return shaded_box_down(cursor, xyz, colours, 0);
}

/* Wraps the boot program's shaded box: through the window, else the game's packet. */
void func_0038C628(gaddr xyz, gaddr colours) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!shaded_box(kBoot.cursor, xyz, colours)) {
        func_0038C628__game(xyz, colours);
    }
}

/* How far down the HUD bar being drawn goes, in sixteenths of a line; 0 outside one. */
static uint32_t s_bar_down;

#ifndef RAC3_NTSC
/* What a bar whose top is at line `top` lost: the game cuts its place to whole lines and
 * func_0038C310 takes half a line more, in sixteenths of a line. */
static uint32_t bar_lost(float top) {
    return 8u + (uint32_t)((top - floorf(top)) * 16.0f);
}
#endif /* RAC3_NTSC */

/* Draws a HUD bar's box and its fill (frontbin's func_003AB570): the bar in the middle of the quick
 * select. The game cuts the bar's place, while the frame around it keeps its exact place, so the
 * fill sat above the middle of its slot, on the console too. Here the bar gets back what it lost
 * (differences.json, "centred-bars"). */
int func_L01_004CCE80(int widget) {
#ifndef RAC3_NTSC
    s_bar_down = bar_lost(GREF(float, GREF(gaddr, (gaddr)widget) + 4u));
#endif /* RAC3_NTSC */

    const int result = func_L01_004CCE80__game(widget);

    s_bar_down = 0;

    return result;
}

/* Draws a box of the GUI's screens, whose place (+0x10 x, +0x14 y of its middle, +0x18 width, +0x1C
 * height) is in parts of the screen. One of them is the fill of the EXP bar under the health, told
 * by its layout's own height and line: it gets back what it lost, as the bar above. The other boxes
 * (the health's, the ammunition's, the menus') stay where the game puts them. */
float func_L01_0051F100(int box, int state) {
#ifndef RAC3_NTSC
    const float y = GREF(float, (gaddr)box + 0x14u);
    const float height = GREF(float, (gaddr)box + 0x1Cu);

    /* The screen's lines are the port's 448. */
    if (y == 0.13f && height == 0.009f) {
        s_bar_down = bar_lost((y - height * 0.5f) * 448.0f);
    }
#endif /* RAC3_NTSC */

    const float result = func_L01_0051F100__game(box, state);

    s_bar_down = 0;

    return result;
}

/* Wraps the level's shaded box, as func_0038C628. */
void func_L01_00407080(gaddr xyz, gaddr colours) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!shaded_box_down(rac3_ui2d_level().cursor, xyz, colours, s_bar_down)) {
        func_L01_00407080__game(xyz, colours);
    }
}

/* A box of flat colour, rows y0 to y1 and columns x0 to x1 in screen pixels:
 * Going Commando's func_0027DE50. */
static int flat_box(gaddr cursor, int y0, int y1, int x0, int x1, unsigned long long c) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(
        &q,
        to_screen_x(x0 * 16),
        to_screen_y(y0 * 16),
        to_screen_x(x1 * 16),
        to_screen_y(y1 * 16),
        0,
        0,
        0,
        0
    );
    q.rgba = (uint32_t)c;
    q.flags = 8u;

    return send_quad(&q, cursor);
}

/* Wraps the boot program's flat box: through the window, else the game's packet. */
void func_0038B310(int y0, int y1, int x0, int x1, unsigned long long c) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!flat_box(kBoot.cursor, y0, y1, x0, x1, c)) {
        func_0038B310__game(y0, y1, x0, x1, c);
    }
}

/* Whether a box covers the whole canvas of the split-screen view being drawn. */
static int split_covered(int x0, int y0, int x1, int y1) {
    Rac3SplitCanvas view;

    return rac3_split_canvas(&view) && x0 <= 0 && y0 <= 0 && (float)x1 >= view.width
           && (float)y1 >= view.height;
}

/* Fills the whole window with `rgba`, or in a split screen the view being drawn: one player's flash
 * or fade is not the other's. */
static void fill_all(uint32_t rgba, int blend) {
    float left, right;
    Rac3SplitCanvas view;

    /* Outside a view the whole window is filled, past the picture's sides too. */
    if (!rac3_split_canvas(&view)) {
        openrac_frame_fill(NULL, rgba, blend | OPENRAC_PICTURE_WHOLE);
        return;
    }

    /* The view's height is its canvas's with what lies above and below it. */
    const float half = (view.height * 0.5f + view.down) * view.scale;

    rac3_view_sides(&left, &right);
    const float rect[4] = {left, view.middle_y - half, right, view.middle_y + half};

    openrac_frame_fill(rect, rgba, blend);
}

/* A flat box over the whole screen, drawn after the game set ALPHA_1 to add, subtract or darken
 * (rac3_flat_box_blend), such as the Nitro blast's flash (grey 0x80 added at alpha 0x80). It is
 * drawn as a fill of the whole window with that blend, so the picture gets brighter as on the
 * console, not hidden under flat grey. False for any other box. */
static int blended_box(gaddr cursor, int y0, int y1, int x0, int x1, unsigned long long c) {
    const int blend = rac3_flat_box_blend();

    /* Only a box drawn after a blend change, in a native frame, is a blended fill. */
    if (blend < 0 || !openrac_frame_native()) {
        return 0;
    }

    const int w = GREF(int16_t, rac3_ui_frame() + 0x150u);
    const int h = GREF(int16_t, rac3_ui_frame() + 0x152u);

    /* Only a box over the whole screen is a fill. */
    if (!split_covered(x0, y0, x1, y1) && (x0 > 0 || y0 > 0 || x1 < w || y1 < h)) {
        return 0;
    }

    anchor_at(cursor);
    fill_all((uint32_t)c, blend);

    return 1;
}

/* Wraps the level's flat box: a blended fill over the whole screen, else as func_0038B310. */
void func_L01_00405AD8(int y0, int y1, int x0, int x1, unsigned long long c) {
    /* A whole-screen blended box is the fill alone. */
    if (blended_box(rac3_ui2d_level().cursor, y0, y1, x0, x1, c)) {
        return;
    }

    /* A box the window does not draw goes out as the game's packet. */
    if (!flat_box(rac3_ui2d_level().cursor, y0, y1, x0, x1, c)) {
        func_L01_00405AD8__game(y0, y1, x0, x1, c);
    }
}

/* The fixed packet func_0038B200 sends (a ref tag of 0x14 quadwords): an A+D tag, TEST_1 and PRIM
 * (an untextured, blended sprite), then a tag of sixteen sprites (two XYZ2 each, from +0x40), the
 * picture in 32-pixel columns, their corners as the front end's start-up set them. The core's: the
 * level's copy (Veldin's 0x004059C8) sends the same. */
#define DARKEN_PACKET RAC3_ADDR(0x00141850u)

/* The picture darkened: (r, g, b, a) over the whole of it (the routine's sixteen sprites span the
 * game's screen), as a fill of the whole window, so a wider window darkens to its sides: the main
 * menu's 0x60 of black over its background, the pause menu's over the world, and the fade between
 * the boot program's screens (func_003BCC10's, black at the fade's level 0x001D8CF0 times 128). No
 * packet of the game's is read. `packet` is the routine's (its sprites' place), unused natively.
 * False when the window does not draw it (the caller runs the game's). */
static int darken(gaddr cursor, gaddr packet, int r, int g, int b, int a) {
    (void)packet;

    /* Without native frames the game's packet draws the darkening. */
    if (!openrac_frame_native()) {
        return 0;
    }

    const uint32_t rgba = ((uint32_t)r & 0xFFu) | (((uint32_t)g & 0xFFu) << 8)
                          | (((uint32_t)b & 0xFFu) << 16) | (((uint32_t)a & 0xFFu) << 24);
    anchor_at(cursor);
    fill_all(rgba, OPENRAC_BLEND_MIX);

    return 1;
}

/* Wraps the boot program's darkening: a fill of the window, else the game's packet. */
void func_0038B200(int r, int g, int b, int a) {
    /* A darkening the window does not draw goes out as the game's packet. */
    if (!darken(kBoot.cursor, DARKEN_PACKET, r, g, b, a)) {
        func_0038B200__game(r, g, b, a);
    }
}

/*
 * The screen warps (rac3-decomp's screen_warp_draw, func_L01_0036DB78, and its copies): a texture
 * in four quarters of the screen into the frame's alpha, then the frame drawn again over the whole
 * screen through that alpha, offset and tinted, the flash that comes with the Shock Blaster's charge
 * (func_L01_0036DB20 calls it with texture 66), the Shock Cannon's shot (func_L01_00389810), the
 * Nitro Eruptor's blast (func_L01_0038CE18), the RY3NO's (func_L01_00382578) and level 20's
 * (func_L20_003D7220, the same steps). Every quad is drawn in the game's 2D pixels, a quarter or
 * the whole of its screen, which the window keeps at its shape in the picture's middle: on a
 * wider window the warp and its flash stopped at the 4:3 sides. Drawn inside openrac_frame_wide,
 * its quads cover the whole window, as the darkening's fill and the flashes' (blended_box) do.
 *
 * The quarters are drawn with ALPHA_1 0x6A, which keeps the picture's colours and writes its alpha
 * alone (OPENRAC_UI_MASK); the frame then goes over by that alpha (0x54, openrac_frame_zoom).
 */
static void warp_begin(void) {
    anchor_at(rac3_ui2d_level().cursor);
    openrac_frame_wide(1);
    g_warp = 1;
}

/* Ends a warp's drawing: back to the screen's 2D pixels. */
static void warp_end(void) {
    g_warp = 0;
    anchor_at(rac3_ui2d_level().cursor);
    openrac_frame_wide(0);
}

/* Wraps screen_warp_draw, the Shock Blaster's flash, drawn over the whole window. */
void func_L01_0036DB78(gaddr buf, int tex, int alpha, float a, float b, float c, float d) {
    warp_begin();
    func_L01_0036DB78__game(buf, tex, alpha, a, b, c, d);
    warp_end();
}

/* Wraps the Shock Cannon's shot's warp, drawn over the whole window. */
void func_L01_00389810(gaddr position, int tex, int alpha, float a, float b, float c, float d) {
    warp_begin();
    func_L01_00389810__game(position, tex, alpha, a, b, c, d);
    warp_end();
}

/* Wraps the Nitro Eruptor's blast's warp, drawn over the whole window. */
void func_L01_0038CE18(gaddr position, int tex, int alpha, float a, float b, float c, float d) {
    warp_begin();
    func_L01_0038CE18__game(position, tex, alpha, a, b, c, d);
    warp_end();
}

/* Wraps the RY3NO's warp, drawn over the whole window. */
void func_L01_00382578(int a0, int a1, int alpha) {
    warp_begin();
    func_L01_00382578__game(a0, a1, alpha);
    warp_end();
}

/* Wraps level 20's copy of the warp, drawn over the whole window. */
void func_L20_003D7220(gaddr position, int tex, int alpha, float a, float b, float c, float d) {
    warp_begin();
    func_L20_003D7220__game(position, tex, alpha, a, b, c, d);
    warp_end();
}

void func_L01_003EB750__game(void);
void func_L01_003ECB58__game(void);

/* Wraps the warp of the view through an enemy's eyes, as Tyhrranosis's boss comes in and chases. */
void func_L01_003EB750(void) {
    warp_begin();
    func_L01_003EB750__game();
    warp_end();
}

/* Wraps the second camera's copy of it. */
void func_L01_003ECB58(void) {
    warp_begin();
    func_L01_003ECB58__game();
    warp_end();
}

/*
 * The Flux Rifle's scope (rac3-decomp's flux_scope_draw, func_L01_00346668; a match's
 * scope_overlay_draw_mp, func_L39_0054FE80): a texture drawn in four mirrored quarters of the screen,
 * dark round the lens. Outside a split screen a second one follows, into the frame's alpha alone, and
 * then the frame over itself by that alpha, a little larger, as a screen warp's (above). The quarters
 * keep their shape in the middle of a wider picture, so that the lens stays round, and left the world
 * bright at its sides: with the game fix fix_wide_scope each is carried on to the side (scope_quarter).
 */
static void scope_begin(void) {
    static const unsigned char* fix;

    /* The fix's switch is looked up once and read on every call. */
    if (!fix) {
        fix = openrac_game_fix("fix_wide_scope");
    }

    g_scope = *fix;
    g_scope_quarters = 0;
}

/* Ends the scope's drawing. */
static void scope_end(void) {
    g_scope = 0;
    g_scope_quarters = -1;
}

/* Wraps the scope's draw, whose sides a wide picture covers. */
void func_L01_00346668(gaddr position, float a, float b, float c, float d) {
    scope_begin();
    func_L01_00346668__game(position, a, b, c, d);
    scope_end();
}

/* Set from the start of a frame routine that clears to black and draws the mobys alone, until that
 * clear (func_L01_004CA8C8 and func_L01_00403C48, below). */
static int g_frame_clear;

/* Wraps the level's darkening, as func_0038B200, leaving out the clear of a frame of mobys. */
void func_L01_004059C8(int r, int g, int b, int a) {
    /* The black at full strength is the frame's clear, not a fill (below). Only the first: a fill
     * the frame's own callbacks draw later goes over its picture. */
    if (g_frame_clear && (r | g | b) == 0 && a >= 0x80) {
        g_frame_clear = 0;
        return;
    }

    /* A darkening the window does not draw goes out as the game's packet. */
    if (!darken(rac3_ui2d_level().cursor, DARKEN_PACKET, r, g, b, a)) {
        func_L01_004059C8__game(r, g, b, a);
    }
}

/* The weapon upgrade's frame (func_L01_004CA8C8, Going Commando's gfx_reset_screen_overlay, run
 * each tick of the upgrade sequence func_L01_004C99F8): the picture darkened to black at full
 * strength (0x80), then DrawFrame with the mobys and effects alone (layer mask 0x70: the weapon,
 * its glow and its lightning) or, while its word 0x001E110E is set, the whole level. On the console
 * that black only clears the buffer the weapon is drawn into. Sent as a record of the 2D layer it
 * is a fill of its own, which the window put over the weapon, its glow and its lightning: the
 * screen was blank for the whole upgrade. The window already clears a tick that drew mobys alone
 * to black (frontend/tick_picture.h, kLevelLayers), and the level covers the picture when it is
 * drawn, so the black is left out, as Going Commando's GIF fills there are (polaris/features/direct/
 * direct.cpp, emit_sprite: "fills in a tick of mobys alone are clears"). A fade at less than full
 * strength is still drawn. */
void func_L01_004CA8C8(void) {
    g_frame_clear = 1;
    func_L01_004CA8C8__game();
    g_frame_clear = 0;
}

/* The frame of a moby's own screen (game mode 7: the Hacker's puzzle, class 0x1AE0): black at full
 * strength, then DrawFrame with the mobys and effects alone (layer mask 0xF0). The puzzle's tunnel,
 * its targets and its beam are those mobys and effects; the black sent as a fill went over them,
 * and only the puzzle's panels, drawn later, were seen. Left out as the upgrade's above. */
void func_L01_00403C48__game(void);

void func_L01_00403C48(void) {
    g_frame_clear = 1;
    func_L01_00403C48__game();
    g_frame_clear = 0;
}

/*
 * The fade to black the front end runs as a level starts and ends (the boot program's func_0038A618,
 * frontbin's func_0038A238, the levels' func_L01_00404D80, each given the number of frames): a loop
 * that, a frame at a time, sends the draw environment without a clear and then a fixed packet of
 * sixteen 32-pixel sprites (0x00141990, the darkening's packet: black, z writes masked, blended by
 * the RGBAQ alpha it set before) with an alpha that climbs from 0x80 - (n - 1) * 128 / n to 0x80,
 * and waits for the frame. The loop is the game's instructions; the packet is a flat black fill of
 * the whole picture at that alpha, recorded at the list's place as the darkening is, and no
 * packet of the game's is sent (the draw environment and the register writes stay). When the window
 * does not draw it (no recording) the game's packet goes out as before.
 */
#define FADE_PACKET 0x00141990u
#define FADE_TAG 0x30000014u
#define FADE_CODE 0x50000014u

/* Draws one step of the fade at `alpha`, else writes the game's ref tag to its fixed packet. */
static void fade_black(gaddr cursor, int alpha) {
    /* A fade step the window draws sends nothing of the game's. */
    if (darken(cursor, FADE_PACKET, 0, 0, 0, alpha)) {
        /* A vertical blank with no new list keeps the previous picture without closing the
         * recording. End this step here so the next buffer gets its own fade fill. */
        openrac_frame_end();
        return;
    }

    const gaddr at = GREF(gaddr, cursor);

    GREF(uint32_t, at) = FADE_TAG;
    GREF(uint32_t, at + 4u) = FADE_PACKET;
    GREF(uint32_t, at + 8u) = 0;
    GREF(uint32_t, at + 12u) = FADE_CODE;
    GREF(gaddr, cursor) = at + 16u;
}

/* The alpha of the step `i` counts down from (the game's `0x80 - (i << 7) / (i + 1)`). */
static int fade_alpha(int i) {
    return 0x80 - (i << 7) / (i + 1);
}

#define FADE_COUNTER_BOOT RAC3_ADDR(0x001D9BC8u)

/* Runs the boot program's fade to black over `frames` frames, each step's packet as a fill. */
void func_0038A618(int frames) {
    int i = frames - 1;

    func_003A96A8(1);
    func_0012C908(0);
    GREF(int32_t, FADE_COUNTER_BOOT) += 1;
    func_003A94C0();

    /* Count `i` down to 0, one frame of the fade each pass. */
    while (i >= 0) {
        func_00392698();
        func_00392730(1);
        func_003927B0();
        func_003A97F8(0x42, 0x8000000044ULL);
        const int alpha = fade_alpha(i);

        i--;
        func_003A97F8(1, (unsigned long long)alpha << 24);
        fade_black(kBoot.cursor, alpha);
        func_003A96A8(1);
        func_0012C908(0);
        GREF(int32_t, FADE_COUNTER_BOOT) += 1;
        func_003A9588();
        func_003A9508();
    }

    func_003A96A8(1);
    func_0012C908(0);
    GREF(int32_t, FADE_COUNTER_BOOT) += 1;
    func_003A94C0();
    func_00392698();
    func_00392730(1);
}

/* frontbin's copy (the same loop, its own helpers; the boot program's globals). */
void func_0038A238__frontbin(int frames) {
    int i = frames - 1;

    func_003A92F0__frontbin(1);
    func_0012C908(0);
    GREF(int32_t, FADE_COUNTER_BOOT) += 1;
    func_003A9108__frontbin();

    /* Count `i` down to 0, one frame of the fade each pass. */
    while (i >= 0) {
        func_003922B8__frontbin();
        func_00392350__frontbin(1);
        func_003923D0__frontbin();
        func_003A9440__frontbin(0x42, 0x8000000044ULL);
        const int alpha = fade_alpha(i);

        i--;
        func_003A9440__frontbin(1, (unsigned long long)alpha << 24);
        fade_black(kBoot.cursor, alpha);
        func_003A92F0__frontbin(1);
        func_0012C908(0);
        GREF(int32_t, FADE_COUNTER_BOOT) += 1;
        func_003A91D0__frontbin();
        func_003A9150__frontbin();
    }

    func_003A92F0__frontbin(1);
    func_0012C908(0);
    GREF(int32_t, FADE_COUNTER_BOOT) += 1;
    func_003A9108__frontbin();
    func_003922B8__frontbin();
    func_00392350__frontbin(1);
}

/* The levels' copy (its frame counter D_001DF948 and display list cursor D_001E1068 are Veldin's
 * places; each level has the copy at its own). */
#define FADE_COUNTER_LEVEL OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DF948u))

/* Runs the levels' fade to black, as func_0038A618, on the level's counter and list. */
int func_L01_00404D80(int frames) {
    int i = frames - 1;

    func_L01_004C59F8(1);
    func_0012C908(0);
    GREF(int32_t, FADE_COUNTER_LEVEL) += 1;
    func_L01_004C5810();

    /* Count `i` down to 0, one frame of the fade each pass. */
    while (i >= 0) {
        func_L01_004152F8();
        func_L01_00415390(1);
        func_L01_00415410();
        func_L01_004C5B90(0x42, 0x8000000044ULL);
        const int alpha = fade_alpha(i);

        i--;
        func_L01_004C5B90(1, (unsigned long long)alpha << 24);
        fade_black(rac3_ui2d_level().cursor, alpha);
        func_L01_004C59F8(1);
        func_0012C908(0);
        GREF(int32_t, FADE_COUNTER_LEVEL) += 1;
        func_L01_004C58D8();
        func_L01_004C5858();
    }

    func_L01_004C59F8(1);
    func_0012C908(0);
    GREF(int32_t, FADE_COUNTER_LEVEL) += 1;
    func_L01_004C5810();
    func_L01_004152F8();
    func_L01_00415390(1);

    return 0;
}

/*
 * The frame's copy onto itself (the boot program's func_00392AC8, frontbin's func_003926E8__frontbin, the levels' func_L01_00415728): each frame, after the world and before
 * its 2D, a ref tag to the fixed packet 0x001D0070 (thirty-eight quadwords: a register setup and
 * sixteen 32-pixel sprites that sample the frame's own block through a plain copy, no blend). It
 * writes what the frame already holds, back to the same place: the hand-over of the console's
 * buffers. The window keeps no buffer of the frame's, so there is nothing to hand over: while it
 * draws the frame from records the packet is left out and the routine sends nothing. Otherwise
 * (no recording) the game's routine runs.
 */
void func_00392AC8(void) {
    /* While the window draws from records the copy has nothing to hand over. */
    if (!openrac_frame_native()) {
        func_00392AC8__game();
    }
}

/* Wraps frontbin's copy of the frame, as func_00392AC8. */
void func_003926E8__frontbin(void) {
    /* While the window draws from records the copy has nothing to hand over. */
    if (!openrac_frame_native()) {
        func_003926E8__frontbin__game();
    }
}

/* Wraps the levels' copy of the frame, as func_00392AC8. */
void func_L01_00415728(void) {
    /* While the window draws from records the copy has nothing to hand over. */
    if (!openrac_frame_native()) {
        func_L01_00415728__game();
    }
}

/* The letterbox (func_0038AD28, the levels' func_L01_004054F0): while its word is set its height
 * climbs a line a frame to 52 (down again when cleared), and it sends two black bars that tall
 * over the screen's top and bottom. The game's routine runs (it keeps the height), and the bars go to
 * the window through the shared 2D layer as colour alone, from the game's own data: the height (the boot program's 0x001D9BE0, a level's own) and
 * the screen's edges the routine draws them to (0x001D4BD0 left and top, 0x001D4BD8 right and
 * bottom, 12.4, with the game's 2D offset). */
#define LETTERBOX_BYTES 0x80u
#define SCREEN_EDGES RAC3_ADDR(0x001D4BD0u)

/* The bars' height once they are fully in (seen in game code: func_0038AD28). */
#define LETTERBOX_ROWS 52

/* Draws the two bars of the packet the letterbox sent, from `start` in the list. `height`: the bars' height, after the word that asks for them. While cutscenes keep their 16:9
 * frame (docs/port/WIDE_SCENES.md) the window crops the bars' rows instead, and only a picture
 * narrower than 16:9 has bars, for what is past it. */
static void letterbox_bars(gaddr cursor, gaddr start, gaddr height) {
    const int32_t rows = GREF(int32_t, height);
    const int sent = GREF(gaddr, cursor) - start == LETTERBOX_BYTES;
    const int framed = openrac_game_cutscenes_framed();
    float n = (float)rows;

    /* With the game's own 16:9 option on it sends no bars, and its view is not cropped. */
    openrac_game_scene_crop(framed && GREF(int32_t, height - 4u) != 0 && (sent || rows <= 0));

    /* No bars sent, or a packet of another size. */
    if (!sent || rows <= 0) {
        return; /* nothing sent (no bars, or the cutscene setting's off) */
    }

    const float ofx = (float)(rac3_ui2d_screen_x(0) + 8);
    const float ofy = (float)(rac3_ui2d_screen_y(0) + 8);
    const float left = ((float)GREF(int32_t, SCREEN_EDGES) - ofx) / 16.0f;
    const float top = ((float)GREF(int32_t, SCREEN_EDGES + 4u) - ofy) / 16.0f;
    const float right = ((float)GREF(int32_t, SCREEN_EDGES + 8u) - ofx) / 16.0f;
    const float bottom = ((float)GREF(int32_t, SCREEN_EDGES + 12u) - ofy) / 16.0f;

    /* The rows past 16:9, sliding as the game's do: 3/4 is 4:3 over 16:9. */
    if (framed) {
        const float past = 1.0f - openrac_game_picture_wider() * 0.75f;

        n = past * 0.5f * (bottom - top) * n / LETTERBOX_ROWS;
    }

    const float bars[2][4] = {{left, top, right, top + n}, {left, bottom - n, right, bottom}};
    const uint32_t black[4] = {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};

    /* A picture of 16:9 or wider needs no bars. */
    if (n <= 0.0f) {
        return;
    }

    rac3_ui_adapter_install();

    /* Draw the top bar, then the bottom one. */
    for (int i = 0; i < 2; ++i) {
        anchor_at(cursor);
        openrac_ui_draw_rect(NULL, bars[i], NULL, black, OPENRAC_UI_FLAT);
    }
}

/* Wraps the boot program's letterbox: the game keeps the height, the window draws the bars. */
void func_0038AD28(void) {
    const gaddr start = GREF(gaddr, kBoot.cursor);

    func_0038AD28__game();
    letterbox_bars(kBoot.cursor, start, RAC3_ADDR(0x001D9BE0u));
}

/* Wraps the levels' letterbox, as func_0038AD28; returns the game's result. */
int func_L01_004054F0(void) {
    const gaddr cursor = rac3_ui2d_level().cursor;
    const gaddr start = GREF(gaddr, cursor);
    const int result = func_L01_004054F0__game();

    letterbox_bars(cursor, start, OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DF960u)));

    return result;
}

/*
 * A Widget3D sprite from its posed mesh (func_003AA780, frontbin's func_003AA3C8, the levels'
 * func_L01_004CBC60). The game's routine runs: it sets its textures' places, poses the mesh's bones
 * (func_003AA168) and its vertices onto the screen (func_003A08E8, or func_003A0A28 for a packed
 * mesh), each to the scratchpad's 32 bytes from 0x70000000: +0 the colour (the vertex's times the
 * sprite's), +8 and +0xC its S and T (of the texture's size, Q 1), +0x10 its X and Y (12.4, with the
 * game's 2D offset). Its quads are then the mesh's own list: the mesh (+0x2 its quads, +0x6 its
 * textures, +0x14 the list, +0x18 the texture table, +0x1C the textures' data) lists u32 entries, a
 * texture's choice (the top 24 bits all set, the low byte its index) or a quad's four vertices (a
 * byte each, drawn in the order 0, 1, 3, 2); a mesh of no textures starts one entry later and is
 * drawn in its colours alone. A texture (16 bytes: +8 its pixels' and +0xA its palette's offsets in
 * quadwords from the data, +0xC and +0xE its log2 width and height) is 8-bit with a 256-colour
 * palette in the stored order, repeated past its edges. Each quad goes to the window through the
 * shared 2D layer, shaded between its corners, from that data alone.
 */
#define WIDGET_VERTICES 0x70000000u

/* Sets corner `i` of `quad` from a posed vertex: its place on the whole screen (the game posed it in
 * the view being drawn), texels and colour. */
static void widget_corner(gaddr mesh_vertex, float tw, float th, openrac_ui_quad* quad, int i) {
    float s, t;
    memcpy(&s, G(mesh_vertex + 8u), 4);
    memcpy(&t, G(mesh_vertex + 0xCu), 4);
    rac3_ui_from_chip(GREF(uint32_t, mesh_vertex + 0x10u), &quad->x[i], &quad->y[i]);
    quad->u[i] = s * tw;
    quad->v[i] = t * th;
    quad->rgba[i] = GREF(uint32_t, mesh_vertex);
}

/* Draws a Widget3D sprite's quads from the posed mesh. `start`: the list's cursor before it. */
static void widget_sprite(gaddr cursor, gaddr start, gaddr mesh) {
    /* Nothing sent, no mesh, or the game's packets are replayed. */
    if (GREF(gaddr, cursor) == start || mesh == 0 || !openrac_frame_native()) {
        return; /* nothing drawn (no colour), or the game's packets are replayed */
    }

    const int vertices = GREF(int16_t, mesh + 0x0u);
    const int quads = GREF(int16_t, mesh + 0x2u);
    const int textures = GREF(int16_t, mesh + 0x6u);
    gaddr list = GREF(gaddr, mesh + 0x14u);
    const gaddr table = GREF(gaddr, mesh + 0x18u);
    const gaddr data = GREF(gaddr, mesh + 0x1Cu);

    /* A mesh whose counts look wrong is not read. */
    if (list == 0 || vertices <= 0 || vertices > 256 || quads <= 0 || quads > 4096) {
        return;
    }

    /* A mesh of no textures starts its list one entry later. */
    if (textures == 0) {
        list += 4u;
    }

    rac3_ui_adapter_install();
    openrac_ui_quad quad;

    memset(&quad, 0, sizeof(quad));
    int texture = -1;
    float tw = 1.0f, th = 1.0f;
    static const int order[4] = {0, 1, 3, 2};

    /* Read the list until `quads` quads are drawn; texture choices do not count. */
    for (int n = 0; n < quads; list += 4u) {
        const uint32_t w = GREF(uint32_t, list);

        /* An entry with its top 24 bits set chooses a texture by its low byte. */
        if (textures != 0 && ((int32_t)w >> 8) == -1) {
            const int index = (int)(w & 0xFFu);

            texture = index < textures ? index : -1;

            /* A valid index sets the image the next quads read. */
            if (texture >= 0) {
                const gaddr e = table + 16u * (gaddr)texture;
                const int log2_width = GREF(int16_t, e + 0xCu);
                const int log2_height = GREF(int16_t, e + 0xEu);

                /* A log2 size past 10 is not a texture, so the next quads are skipped. */
                if (log2_width < 0 || log2_width > 10 || log2_height < 0 || log2_height > 10) {
                    texture = -1;
                    continue;
                }

                quad.image.pixels = data + 16u * (gaddr)GREF(uint16_t, e + 8u);
                quad.image.palette = data + 16u * (gaddr)GREF(uint16_t, e + 0xAu);
                quad.image.width = (uint16_t)(1u << log2_width);
                quad.image.height = (uint16_t)(1u << log2_height);
                quad.image.bits = 8;
                quad.image.swizzled = 1;
                tw = (float)quad.image.width;
                th = (float)quad.image.height;
            }

            continue;
        }

        ++n;

        /* Quads before a texture is chosen are the game's placeholder. */
        if (textures != 0 && texture < 0) {
            continue; /* no texture chosen yet: the game's placeholder, nothing of the mesh's */
        }

        /* The corners are drawn in the order 0, 1, 3, 2 of the quad's vertex bytes. */
        for (int i = 0; i < 4; ++i) {
            const unsigned v = (w >> (8 * order[i])) & 0xFFu;

            widget_corner(WIDGET_VERTICES + 32u * v, tw, th, &quad, i);
        }

        quad.flags = OPENRAC_UI_SHADED | (textures == 0 ? OPENRAC_UI_FLAT : OPENRAC_UI_REPEAT);
        anchor_at(cursor);
        rac3_ui2d_draw_quad(&quad);
    }
}

/* A Widget3D sprite: the game poses it, and its quads go to the window from the posed mesh. */
void func_003AA780(gaddr a0, float a1, float a2, int a3, float a4, gaddr a5) {
    const gaddr start = GREF(gaddr, kBoot.cursor);

    func_003AA780__game(a0, a1, a2, a3, a4, a5);
    widget_sprite(kBoot.cursor, start, a0);
}

/* Wraps the levels' Widget3D sprite, as func_003AA780. */
void func_L01_004CBC60(gaddr a0, float a1, float a2, int a3, float a4, gaddr a5) {
    const gaddr cursor = rac3_ui2d_level().cursor;
    const gaddr start = GREF(gaddr, cursor);

    func_L01_004CBC60__game(a0, a1, a2, a3, a4, a5);
    widget_sprite(cursor, start, a0);
}

/* A HUD texture (by its number, tex0 its TEX0) as a quad centred on (x, y), w and h its half
 * sizes, turned by ang (its sine s and cosine c), a colour a corner (colours: four RGBA words),
 * its whole texture in texels (the packet's PRIM 0x15C: shaded, blended, UV): the
 * menus' corner ornaments. The corners as the game works them out (the VU0's sums: c - a + b,
 * c - a - b, c + a + b, c + a - b with a = h (sin, cos), b = w (-cos, sin)), cut to whole pixels,
 * then 12.4 with the 2D offset. */
static int hud_sprite_turned(
    const Rac3Ui2d* u,
    int tex,
    unsigned long long tex0,
    gaddr colours,
    float x,
    float y,
    float w,
    float h,
    float s,
    float c
) {
    int tw, th;
    rac3_ui2d_hud_size(u, tex, &tw, &th);
    const float ax = h * s, ay = h * c;
    const float bx = -w * c, by = w * s;
    const float px[4] = {(x - ax) + bx, (x - ax) - bx, (x + ax) + bx, (x + ax) - bx};
    const float py[4] = {(y - ay) + by, (y - ay) - by, (y + ay) + by, (y + ay) - by};
    const int us[4] = {0, tw << 4, 0, tw << 4}, vs[4] = {0, 0, th << 4, th << 4};
    /* The image by the HUD bank's own tables (rac3_hud_image), as the game sent it (every program's
     * SendImage keeps it, textures.c): no TEX0. Its corners in the whole screen's pixels. */
    openrac_game_ui_image image;

    /* A HUD image its bank names draws through the 2D layer with no TEX0. */
    if (rac3_hud_image(u->hud_entries, tex, &image)) {
        float vx, vy;
        rac3_ui_view_corner(&vx, &vy);
        openrac_ui_quad quad;

        memset(&quad, 0, sizeof(quad));
        quad.image = image;

        /* Corners cut to whole pixels in the whole screen's place; texels span the image. */
        for (int i = 0; i < 4; ++i) {
            quad.x[i] = (float)(int)px[i] - 0.5f + vx;
            quad.y[i] = (float)(int)py[i] - 0.5f + vy;
            quad.u[i] = (float)(us[i] >> 4);
            quad.v[i] = (float)(vs[i] >> 4);
            quad.rgba[i] = GREF(uint32_t, colours + 4u * (gaddr)i);
        }

        quad.flags = OPENRAC_UI_SHADED;
        rac3_ui_adapter_install();
        anchor_at(u->cursor);

        /* A quad the window does not draw falls back to a record with the TEX0. */
        if (rac3_ui2d_draw_quad(&quad)) {
            return 1;
        }
    }

    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner goes to the chip's 12.4 with the game's offset, cut to 16 bits. */
    for (int i = 0; i < 4; ++i) {
        q.x[i] = (uint32_t)to_screen_x((int)px[i] << 4) & 0xFFFFu;
        q.y[i] = (uint32_t)to_screen_y((int)py[i] << 4) & 0xFFFFu;
        q.u[i] = (uint32_t)us[i];
        q.v[i] = (uint32_t)vs[i];
        q.corners[i] = GREF(uint32_t, colours + 4u * (gaddr)i);
    }

    q.rgba = q.corners[3];
    q.tex0 = tex0;
    q.flags = 4u | 32u; /* a colour a corner, shaded */

    return send_quad(&q, u->cursor);
}

/* Wraps the boot program's turned HUD sprite with a colour a corner. */
void func_00397680(int tex, float x, float y, float w, float h, gaddr colours, float ang) {
    const float s = func_0038D490(ang), c = func_0038D478(ang);

    const unsigned long long tex0 = (unsigned long long)func_00396E18(tex);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!hud_sprite_turned(&kBoot, tex, tex0, colours, x, y, w, h, s, c)) {
        func_00397680__game(tex, x, y, w, h, colours, ang);
    }
}

/* Wraps the level's turned HUD sprite, as func_00397680. */
void func_L01_00420AE8(int tex, gaddr colours, float x, float y, float w, float h, float ang) {
    const Rac3Ui2d u = rac3_ui2d_level();
    const float s = func_L01_0040E910(ang), c = func_L01_0040E8F8(ang);

    const unsigned long long tex0 = (unsigned long long)func_L01_00420080(tex);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!hud_sprite_turned(&u, tex, tex0, colours, x, y, w, h, s, c)) {
        func_L01_00420AE8__game(tex, colours, x, y, w, h, ang);
    }
}

/* A HUD texture's quad turned about its centre (x, y), w and h its half sizes in 12.4 pixels, ang
 * its turn (its sine s and cosine c), tw x th texels of tex0 mirrored left to right, in grey 0x7F: the boot program's 0x00397A18 (frontbin's func_00397638, whose matched C
 * builds the same packet: TEX0, PRIM 0x154, one colour, four corners of UV and XYZ2, a strip).
 * The corners as the VU0 sums them, c + a - b, c + a + b, c - a - b, c - a + b, with a = h (sin,
 * cos) and b = w (-cos, sin), cut to whole sixteenths. The saving prompt's turning icon in a level
 * (func_L01_003EB9C8: HUD texture 0x755D's second frame over its first, the card) is one. */
static int hud_quad_turned(
    gaddr cursor,
    float x,
    float y,
    float w,
    float h,
    float s,
    float c,
    int tw,
    int th,
    unsigned long long tex0
) {
    const float ax = h * s, ay = h * c;
    const float bx = -w * c, by = w * s;
    const float px[4] = {(x + ax) - bx, (x + ax) + bx, (x - ax) - bx, (x - ax) + bx};
    const float py[4] = {(y + ay) - by, (y + ay) + by, (y - ay) - by, (y - ay) + by};
    const int us[4] = {tw << 4, tw << 4, 0, 0}, vs[4] = {0, th << 4, 0, th << 4};
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner is 12.4 already, so it only takes the game's offset. */
    for (int i = 0; i < 4; ++i) {
        q.x[i] = (uint32_t)to_screen_x((int)px[i]) & 0xFFFFu;
        q.y[i] = (uint32_t)to_screen_y((int)py[i]) & 0xFFFFu;
        q.u[i] = (uint32_t)us[i];
        q.v[i] = (uint32_t)vs[i];
    }

    q.rgba = 0x807F7F7Fu;
    q.tex0 = tex0;

    return send_quad(&q, cursor);
}

/* Wraps the boot program's turned HUD quad. */
void func_00397A18(
    float x, float y, float w, float h, float ang, int tw, int th, unsigned long long tex0
) {
    const float s = func_0038D490(ang), c = func_0038D478(ang);

    /* A quad the window does not draw goes out as the game's packet. */
    if (!hud_quad_turned(kBoot.cursor, x, y, w, h, s, c, tw, th, tex0)) {
        func_00397A18__game(x, y, w, h, ang, tw, th, tex0);
    }
}

/* The levels' copy (frontbin's catalogue row func_00397638). The TEX0 is the caller's whole 64-bit
 * register, as the console passes it on (asm.signatures; the callers' func_L01_00420080 is
 * "returns_64"): read as an int, its upper word (TH's high bits, CBP) was the sign of the lower
 * one, the icon was sampled from a 64 x 16384 texture of no palette, and the saving prompt showed
 * no turning icon. Its float result is the sine it last asked for, which the callers' $f0 holds. */
float func_L01_00421278(
    int tw, int th, long long tex0, float x, float y, float w, float h, float ang
) {
    const Rac3Ui2d u = rac3_ui2d_level();
    const float s = func_L01_0040E910(ang), c = func_L01_0040E8F8(ang);

    /* A quad the window does not draw goes out as the game's packet. */
    if (!hud_quad_turned(u.cursor, x, y, w, h, s, c, tw, th, (unsigned long long)tex0)) {
        return func_L01_00421278__game(tw, th, tex0, x, y, w, h, ang);
    }

    return s;
}

/* The multiplayer executable's 2D layer (I5BOOTN.ELF, mp.c): its own program's (0x0027xxxx, which
 * its loading screen draws with) and level 39's, the multiplayer menus' (frontbin's routines at the
 * catalogue's level 39 places), each paired with the boot program's instruction by instruction
 * (mp/libraries.tsv), drawn as the boot program's are. The core's display list cursor and darkening
 * packet are 0x002446A8 and 0x001A3800, level 39's cursor 0x0024CAD0. */
#define MP_CURSOR kMpCore.cursor
#define MP_MENUS_CURSOR RAC3_LADDR(39, 0x0024CAD0u)
#define MP_DARKEN_PACKET RAC3_MADDR(0x001A3800u)

/* The multiplayer executable's SetScissor, its core's and level 39's (each map's below): the
 * screen's size at +0x150 of its frame block 0x00228580 (rac3_ui_frame), which each reads (seen in
 * game code). The split-screen maps' view layout calls it with each view's rectangle. */
void mp_func_00299218(int x0, int x1, int y0, int y1) {
    record_scissor(MP_CURSOR, x0, x1, y0, y1);
    return mp_func_00299218__game(x0, x1, y0, y1);
}

/* Records level 39's scissor, then sets the game's; returns the game's result. */
int mp_func_L39_005FD128(int x0, int x1, int y0, int y1) {
    record_scissor(MP_MENUS_CURSOR, x0, x1, y0, y1);
    return mp_func_L39_005FD128__game(x0, x1, y0, y1);
}

/* Wraps the multiplayer core's print, recording its glyphs with the core's font tables. */
void mp_func_00281240(
    float a0,
    float a1,
    float a2,
    float a3,
    unsigned long long a4,
    gaddr a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a10,
    float a11
) {
    note_text(a0, a1, (gaddr)a5, a6);
    const Print p = print_begin(MP_CURSOR, &kMpCoreFonts);

    mp_func_00281240__game(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
    print_end(MP_CURSOR, p);
}

/* Wraps level 39's print, recording its glyphs with the menus' font tables. */
void mp_func_L39_00592238(
    float a0,
    float a1,
    float a2,
    float a3,
    int a4,
    int a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a10,
    float a11
) {
    note_text(a0, a1, (gaddr)a5, a6);
    const Print p = print_begin(MP_MENUS_CURSOR, &kMpMenuFonts);

    mp_func_L39_00592238__game(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
    print_end(MP_MENUS_CURSOR, p);
}

#define MP_GLYPH(name)                                                                             \
    int name(                                                                                      \
        int u,                                                                                     \
        int v,                                                                                     \
        int w,                                                                                     \
        int h,                                                                                     \
        long long t0,                                                                              \
        long long t1,                                                                              \
        int flag,                                                                                  \
        float x,                                                                                   \
        float y,                                                                                   \
        float fw,                                                                                  \
        float fh                                                                                   \
    ) {                                                                                            \
        const int r = glyph(u, v, w, h, t0, t1, flag, x, y, fw, fh);                               \
        return r >= 0 ? r : name##__game(u, v, w, h, t0, t1, flag, x, y, fw, fh);                  \
    }
MP_GLYPH(mp_func_0027F7A0)

/* Wraps the multiplayer core's glyph with a colour a corner, as func_0038BC30. */
/* Its C names the floats first (rac3-decomp's mp_core/font/glyph_draw.c). */
int mp_func_0027F980(
    float x,
    float y,
    float fw,
    float fh,
    int u,
    int v,
    int w,
    int h,
    gaddr colours,
    long long t1,
    int flag
) {
    const int r = glyph_shaded(u, v, w, h, colours, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : mp_func_0027F980__game(x, y, fw, fh, u, v, w, h, colours, t1, flag);
}

/* Wraps level 39's glyph with a colour a corner, as func_0038BC30. */
int mp_func_L39_0058BD90(
    int u,
    int v,
    int w,
    int h,
    gaddr colours,
    long long t1,
    int flag,
    float x,
    float y,
    float fw,
    float fh
) {
    const int r = glyph_shaded(u, v, w, h, colours, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : mp_func_L39_0058BD90__game(u, v, w, h, colours, t1, flag, x, y, fw, fh);
}

/* Wraps level 39's shaded print, recording its glyphs with the menus' font tables. */
void mp_func_L39_00592AC8(
    float a0,
    float a1,
    float a2,
    float a3,
    int colours,
    int a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a10,
    float a11
) {
    note_text(a0, a1, (gaddr)a5, a6);
    const Print p = print_begin(MP_MENUS_CURSOR, &kMpMenuFonts);

    mp_func_L39_00592AC8__game(a0, a1, a2, a3, colours, a5, a6, a7, a8, a9, a10, a11);
    print_end(MP_MENUS_CURSOR, p);
}

#define MP_GLYPH_SHADOWED(name)                                                                    \
    int name(                                                                                      \
        int x,                                                                                     \
        int y,                                                                                     \
        int w,                                                                                     \
        int h,                                                                                     \
        long long t0,                                                                              \
        long long t1,                                                                              \
        long long t2,                                                                              \
        int snap,                                                                                  \
        float sx,                                                                                  \
        float sy,                                                                                  \
        float sw,                                                                                  \
        float sh,                                                                                  \
        float dx,                                                                                  \
        float dy                                                                                   \
    ) {                                                                                            \
        const int r = glyph_shadowed(x, y, w, h, t0, t1, t2, snap, sx, sy, sw, sh, dx, dy);        \
        return r >= 0 ? r : name##__game(x, y, w, h, t0, t1, t2, snap, sx, sy, sw, sh, dx, dy);    \
    }

/* The core's and level 39's are the game's C, which names the floats first (rac3-decomp's
 * mp_core/font/glyph_draw.c). */
#define MP_GLYPH_SHADOWED_C(name)                                                                  \
    int name(                                                                                      \
        float sx,                                                                                  \
        float sy,                                                                                  \
        float sw,                                                                                  \
        float sh,                                                                                  \
        float dx,                                                                                  \
        float dy,                                                                                  \
        int x,                                                                                     \
        int y,                                                                                     \
        int w,                                                                                     \
        int h,                                                                                     \
        long long t0,                                                                              \
        long long t1,                                                                              \
        long long t2,                                                                              \
        int snap                                                                                   \
    ) {                                                                                            \
        const int r = glyph_shadowed(x, y, w, h, t0, t1, t2, snap, sx, sy, sw, sh, dx, dy);        \
        return r >= 0 ? r : name##__game(sx, sy, sw, sh, dx, dy, x, y, w, h, t0, t1, t2, snap);    \
    }

MP_GLYPH_SHADOWED_C(mp_func_0027FB60)

#define MP_GLYPH_QUAD(name, cursor)                                                                \
    void name(                                                                                     \
        int x, int y, int w, int h, int u, int v, int uw, int vh, long long a8, long long a9       \
    ) {                                                                                            \
        if (!glyph_quad(cursor, x, y, w, h, u, v, uw, vh, a8, a9)) {                               \
            name##__game(x, y, w, h, u, v, uw, vh, a8, a9);                                        \
        }                                                                                          \
    }
MP_GLYPH_QUAD(mp_func_0027F458, MP_CURSOR)
MP_GLYPH_QUAD(mp_func_L39_0058B868, MP_MENUS_CURSOR)

/* The multiplayer executable's own glyph quad with its place in floats (the core's 0x0027F5E8,
 * level 39's 0x0058B9F8, the maps' copies; the boot program has none): the texels (u, v) and their
 * size, the colour and the TEX0, then x, y, w and h in pixels, scaled by 16 and cut to whole
 * sixteenths as glyph_quad's are. It draws the map loading screen's weapon icons; from the game's
 * packets they drew with no texture. */
#define MP_FLOAT_GLYPH_QUAD(name, cursor, word)                                                    \
    void name(                                                                                     \
        int u, int v, int uw, int vh, word rgba, word tex0, float x, float y, float w, float h     \
    ) {                                                                                            \
        openrac_game_ui_rect q;                                                                    \
        memset(&q, 0, sizeof(q));                                                                  \
        openrac_ui_rect(                                                                           \
            &q,                                                                                    \
            to_screen_x((int)(x * 16.0f)),                                                         \
            to_screen_y((int)(y * 16.0f)),                                                         \
            to_screen_x((int)((x + w) * 16.0f)),                                                   \
            to_screen_y((int)((y + h) * 16.0f)),                                                   \
            u * 16,                                                                                \
            v * 16,                                                                                \
            (u + uw) * 16,                                                                         \
            (v + vh) * 16                                                                          \
        );                                                                                         \
        q.rgba = (uint32_t)rgba;                                                                   \
        q.tex0 = (unsigned long long)tex0;                                                         \
        if (!send_quad(&q, cursor)) {                                                              \
            name##__game(u, v, uw, vh, rgba, tex0, x, y, w, h);                                    \
        }                                                                                          \
    }
/* The core's and level 39's have C, whose words are unsigned; the maps' copies keep the
 * assembly's. */
MP_FLOAT_GLYPH_QUAD(mp_func_0027F5E8, MP_CURSOR, unsigned long long)
MP_FLOAT_GLYPH_QUAD(mp_func_L39_0058B9F8, MP_MENUS_CURSOR, unsigned long long)

#define MP_TURNED_GLYPH_QUAD(name, cursor, sine, cosine)                                           \
    void name(                                                                                     \
        int x,                                                                                     \
        int y,                                                                                     \
        int w,                                                                                     \
        int h,                                                                                     \
        int u,                                                                                     \
        int v,                                                                                     \
        int du,                                                                                    \
        int dv,                                                                                    \
        float ang,                                                                                 \
        long long col,                                                                             \
        long long tex                                                                              \
    ) {                                                                                            \
        const float s = sine(ang), c = cosine(ang);                                                \
        if (!turned_glyph_quad(cursor, x, y, w, h, u, v, du, dv, s, c, col, tex)) {                \
            name##__game(x, y, w, h, u, v, du, dv, ang, col, tex);                                 \
        }                                                                                          \
    }
MP_TURNED_GLYPH_QUAD(mp_func_0027F0A8, MP_CURSOR, mp_func_002804B0, mp_func_00280498)
MP_TURNED_GLYPH_QUAD(
    mp_func_L39_0058B4B8, MP_MENUS_CURSOR, mp_func_L39_00590A80, mp_func_L39_00590A68
)

/* Wraps the multiplayer core's shaded box, as func_0038C628. */
void mp_func_0027FE08(gaddr xyz, gaddr colours) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!shaded_box(MP_CURSOR, xyz, colours)) {
        mp_func_0027FE08__game(xyz, colours);
    }
}

/* Wraps level 39's shaded box, as func_0038C628. */
void mp_func_L39_0058C678(gaddr xyz, gaddr colours) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!shaded_box(MP_MENUS_CURSOR, xyz, colours)) {
        mp_func_L39_0058C678__game(xyz, colours);
    }
}

/* Wraps the multiplayer core's flat box, as func_0038B310. */
void mp_func_0027EEB8(int y0, int y1, int x0, int x1, unsigned long long c) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!flat_box(MP_CURSOR, y0, y1, x0, x1, c)) {
        mp_func_0027EEB8__game(y0, y1, x0, x1, c);
    }
}

/* Wraps level 39's flat box, as func_0038B310. */
void mp_func_L39_0058B2C8(int y0, int y1, int x0, int x1, unsigned long long c) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!flat_box(MP_MENUS_CURSOR, y0, y1, x0, x1, c)) {
        mp_func_L39_0058B2C8__game(y0, y1, x0, x1, c);
    }
}

/* Wraps the multiplayer core's darkening, as func_0038B200. */
void mp_func_0027EDA8(int r, int g, int b, int a) {
    /* A darkening the window does not draw goes out as the game's packet. */
    if (!darken(MP_CURSOR, MP_DARKEN_PACKET, r, g, b, a)) {
        mp_func_0027EDA8__game(r, g, b, a);
    }
}

/* Wraps level 39's darkening, as func_0038B200. */
void mp_func_L39_0058B1B8(int r, int g, int b, int a) {
    /* A darkening the window does not draw goes out as the game's packet. */
    if (!darken(MP_MENUS_CURSOR, MP_DARKEN_PACKET, r, g, b, a)) {
        mp_func_L39_0058B1B8__game(r, g, b, a);
    }
}

/* The turned HUD sprite with a colour a corner: the core's (0x00284F80) and level 39's
 * (0x0059CFD0) are the boot program's func_00397680 instruction for instruction, their own HUD
 * texture tables aside. */
static const Rac3Ui2d kMpMenus =
    {MP_MENUS_CURSOR, RAC3_LADDR(39, 0x0024BD00u), RAC3_LADDR(39, 0x0024BD04u)};

/* Wraps the multiplayer core's turned HUD sprite, as func_00397680. */
void mp_func_00284F80(int tex, gaddr colours, float x, float y, float w, float h, float ang) {
    const float s = mp_func_002804B0(ang), c = mp_func_00280498(ang);

    const unsigned long long tex0 = mp_func_00284D30(tex);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!hud_sprite_turned(&kMpCore, tex, tex0, colours, x, y, w, h, s, c)) {
        mp_func_00284F80__game(tex, colours, x, y, w, h, ang);
    }
}

/* Wraps level 39's turned HUD sprite, as func_00397680. */
void mp_func_L39_0059CFD0(int tex, gaddr colours, float x, float y, float w, float h, float ang) {
    const float s = mp_func_L39_00590A80(ang), c = mp_func_L39_00590A68(ang);

    const unsigned long long tex0 = mp_func_L39_0059C910(tex);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!hud_sprite_turned(&kMpMenus, tex, tex0, colours, x, y, w, h, s, c)) {
        mp_func_L39_0059CFD0__game(tex, colours, x, y, w, h, ang);
    }
}

/* The core's turned HUD quad (0x00285318, the boot program's func_00397A18 instruction for
 * instruction): the map loading screen's weapon icons, which the game's packets drew with no texture. */
/* Its C names the integers first. */
void mp_func_00285318(
    int tw, int th, unsigned long long tex0, float x, float y, float w, float h, float ang
) {
    const float s = mp_func_002804B0(ang), c = mp_func_00280498(ang);

    /* A quad the window does not draw goes out as the game's packet. */
    if (!hud_quad_turned(MP_CURSOR, x, y, w, h, s, c, tw, th, (unsigned long long)tex0)) {
        mp_func_00285318__game(tw, th, tex0, x, y, w, h, ang);
    }
}

/* The Widget3D sprite's other copies (func_003AA780, above): the game poses it, and its quads go to
 * the window from the posed mesh. The core's and level 39's draw the menus' frames, the maps' the
 * frames of a match's HUD. */
#define MP_WIDGET_SPRITE(name, cursor)                                                             \
    void name(gaddr a0, float a1, float a2, int a3, float a4, gaddr a5) {                          \
        const gaddr start = GREF(gaddr, cursor);                                                   \
        name##__game(a0, a1, a2, a3, a4, a5);                                                      \
        widget_sprite(cursor, start, a0);                                                          \
    }

MP_WIDGET_SPRITE(mp_func_L39_006005E8, MP_MENUS_CURSOR)

/* Level 39's one-colour and shadowed glyphs, inside its prints. */
MP_GLYPH(mp_func_L39_0058BBB0)
MP_GLYPH_SHADOWED_C(mp_func_L39_0058BF70)

/* The multiplayer maps' copies of level 39's 2D layer (mp/maps.py, host/mp_maps.h: each map's place
 * of each), drawn as level 39's: its cursor and HUD tables relocated to the map's (OPENRAC_LDATA(39,
 * ...): the programs the next-program hook keeps). */
#define MP_MAP_CURSOR OPENRAC_LDATA(39, MP_MENUS_CURSOR)

Rac3Ui2d rac3_ui2d_mp_level(void) {
    const Rac3Ui2d u = {
        MP_MAP_CURSOR,
        OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024BD00u)),
        OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024BD04u)),
    };

    return u;
}

/* The turned sprite and the turned HUD quad of level 39's copy (the boot program's func_0038C0B8
 * and func_00397A18, as the single-player levels' func_L01_00406B10 and func_L01_00421278). */
#define MP_ROTATED_SPRITE(name, sine, cosine)                                                      \
    void name(                                                                                     \
        float px,                                                                                  \
        float py,                                                                                  \
        float sx,                                                                                  \
        float sy,                                                                                  \
        float ang,                                                                                 \
        int w,                                                                                     \
        int h,                                                                                     \
        long long tex,                                                                             \
        int z,                                                                                     \
        int rgba,                                                                                  \
        int fx,                                                                                    \
        int fy,                                                                                    \
        float ax,                                                                                  \
        float ay                                                                                   \
    ) {                                                                                            \
        const float s = sine(ang), c = cosine(ang);                                                \
        if (!rotated_sprite(                                                                       \
                MP_MAP_CURSOR, px, py, sx, sy, s, c, w, h, tex, rgba, fx, fy, ax, ay               \
            )) {                                                                                   \
            name##__game(px, py, sx, sy, ang, w, h, tex, z, rgba, fx, fy, ax, ay);                 \
        }                                                                                          \
    }
#define MP_HUD_QUAD_TURNED(name, sine, cosine)                                                     \
    float name(int tw, int th, long long tex0, float x, float y, float w, float h, float ang) {    \
        const Rac3Ui2d u = rac3_ui2d_mp_level();                                                   \
        const float s = sine(ang), c = cosine(ang);                                                \
        if (!hud_quad_turned(u.cursor, x, y, w, h, s, c, tw, th, (unsigned long long)tex0)) {      \
            return name##__game(tw, th, tex0, x, y, w, h, ang);                                    \
        }                                                                                          \
        return s;                                                                                  \
    }
MP_ROTATED_SPRITE(mp_func_L39_0058C218, mp_func_L39_00590A80, mp_func_L39_00590A68)
MP_HUD_QUAD_TURNED(mp_func_L39_0059D368, mp_func_L39_00590A80, mp_func_L39_00590A68)

/* Chat, pings and scores already draw their own team marks. */
static int port_labels;

#define MP_MAP_UI(                                                                                 \
    m,                                                                                             \
    reticles,                                                                                      \
    marker,                                                                                        \
    select_font,                                                                                   \
    text_width,                                                                                    \
    text_get,                                                                                      \
    team_colour,                                                                                   \
    font_print,                                                                                    \
    font_print_shaded,                                                                             \
    glyph_one,                                                                                     \
    glyph_shaded_one,                                                                              \
    glyph_shadowed_one,                                                                            \
    glyph_quad_one,                                                                                \
    turned_glyph_quad_one,                                                                         \
    shaded_box_one,                                                                                \
    darken_one,                                                                                    \
    flat_box_one,                                                                                  \
    hud_sprite_shaded,                                                                             \
    sine,                                                                                          \
    cosine,                                                                                        \
    hud_tex0,                                                                                      \
    rotated_sprite_one,                                                                            \
    hud_quad_turned_one,                                                                           \
    float_glyph_quad_one,                                                                          \
    scissor,                                                                                       \
    widget_sprite_one,                                                                             \
    scope                                                                                          \
)                                                                                                  \
    void mp_func_L##m##_##reticles(int local) {                                                    \
        mp_func_L##m##_##reticles##__game(local);                                                  \
        const MpHud hud =                                                                          \
            {mp_func_L##m##_##marker,                                                              \
             mp_func_L##m##_##select_font,                                                         \
             mp_func_L##m##_##font_print,                                                          \
             mp_func_L##m##_##text_width,                                                          \
             mp_func_L##m##_##text_get,                                                            \
             mp_func_L##m##_##team_colour,                                                         \
             mp_func_L##m##_##flat_box_one};                                                       \
        port_labels = 1;                                                                           \
        rac3_split_part(RAC3_SPLIT_PANELS);                                                        \
        mp_ping_view(m, local, &hud);                                                              \
        mp_chat_view(local, &hud);                                                                 \
        mp_pause_view(local, &hud);                                                                \
        rac3_split_part(RAC3_SPLIT_HUD);                                                           \
        port_labels = 0;                                                                           \
    }                                                                                              \
    int mp_func_L##m##_##scissor(int x0, int x1, int y0, int y1) {                                 \
        record_scissor(MP_MAP_CURSOR, x0, x1, y0, y1);                                             \
        return mp_func_L##m##_##scissor##__game(x0, x1, y0, y1);                                   \
    }                                                                                              \
    MP_FLOAT_GLYPH_QUAD(mp_func_L##m##_##float_glyph_quad_one, MP_MAP_CURSOR, long long)           \
    MP_ROTATED_SPRITE(                                                                             \
        mp_func_L##m##_##rotated_sprite_one, mp_func_L##m##_##sine, mp_func_L##m##_##cosine        \
    )                                                                                              \
    MP_HUD_QUAD_TURNED(                                                                            \
        mp_func_L##m##_##hud_quad_turned_one, mp_func_L##m##_##sine, mp_func_L##m##_##cosine       \
    )                                                                                              \
    void mp_func_L##m##_##font_print(                                                              \
        float a0,                                                                                  \
        float a1,                                                                                  \
        float a2,                                                                                  \
        float a3,                                                                                  \
        int a4,                                                                                    \
        int a5,                                                                                    \
        int a6,                                                                                    \
        int a7,                                                                                    \
        int a8,                                                                                    \
        unsigned long long a9,                                                                     \
        float a10,                                                                                 \
        float a11                                                                                  \
    ) {                                                                                            \
        a0 += text_shift;                                                                          \
        a1 += text_drop;                                                                           \
        note_text(a0, a1, (gaddr)a5, a6);                                                          \
        const gaddr cursor = MP_MAP_CURSOR;                                                        \
        const Print p = print_begin(cursor, &kMpMenuFonts);                                        \
        mp_func_L##m##_##font_print##__game(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);     \
        print_end(cursor, p);                                                                      \
        if (!port_labels) {                                                                        \
            const MpHud hud =                                                                      \
                {.width = mp_func_L##m##_##text_width, .team = mp_func_L##m##_##team_colour};      \
            mp_hud_name(&hud, a0, a1, a2, (uint32_t)a4, (gaddr)a5, a6, a7);                        \
        }                                                                                          \
    }                                                                                              \
    void mp_func_L##m##_##font_print_shaded(                                                       \
        float a0,                                                                                  \
        float a1,                                                                                  \
        float a2,                                                                                  \
        float a3,                                                                                  \
        int colours,                                                                               \
        int a5,                                                                                    \
        int a6,                                                                                    \
        int a7,                                                                                    \
        int a8,                                                                                    \
        unsigned long long a9,                                                                     \
        float a10,                                                                                 \
        float a11                                                                                  \
    ) {                                                                                            \
        a0 += text_shift;                                                                          \
        a1 += text_drop;                                                                           \
        note_text(a0, a1, (gaddr)a5, a6);                                                          \
        const gaddr cursor = MP_MAP_CURSOR;                                                        \
        const Print p = print_begin(cursor, &kMpMenuFonts);                                        \
        mp_func_L##m##_##font_print_shaded##__game(                                                \
            a0, a1, a2, a3, colours, a5, a6, a7, a8, a9, a10, a11                                  \
        );                                                                                         \
        print_end(cursor, p);                                                                      \
        if (!port_labels && colours > 0 && (gaddr)colours <= GUEST_RAM_SIZE - 4                    \
            && !(colours & 3)) {                                                                   \
            const MpHud hud =                                                                      \
                {.width = mp_func_L##m##_##text_width, .team = mp_func_L##m##_##team_colour};      \
            mp_hud_name(&hud, a0, a1, a2, GREF(uint32_t, (gaddr)colours), (gaddr)a5, a6, a7);      \
        }                                                                                          \
    }                                                                                              \
    MP_GLYPH(mp_func_L##m##_##glyph_one)                                                           \
    int mp_func_L##m##_##glyph_shaded_one(                                                         \
        int u,                                                                                     \
        int v,                                                                                     \
        int w,                                                                                     \
        int h,                                                                                     \
        gaddr colours,                                                                             \
        long long t1,                                                                              \
        int flag,                                                                                  \
        float x,                                                                                   \
        float y,                                                                                   \
        float fw,                                                                                  \
        float fh                                                                                   \
    ) {                                                                                            \
        const int r = glyph_shaded(u, v, w, h, colours, t1, flag, x, y, fw, fh);                   \
        return r >= 0 ? r                                                                          \
                      : mp_func_L##m##_##glyph_shaded_one##__game(                                 \
                            u, v, w, h, colours, t1, flag, x, y, fw, fh                            \
                        );                                                                         \
    }                                                                                              \
    MP_GLYPH_SHADOWED(mp_func_L##m##_##glyph_shadowed_one)                                         \
    MP_GLYPH_QUAD(mp_func_L##m##_##glyph_quad_one, MP_MAP_CURSOR)                                  \
    MP_TURNED_GLYPH_QUAD(                                                                          \
        mp_func_L##m##_##turned_glyph_quad_one,                                                    \
        MP_MAP_CURSOR,                                                                             \
        mp_func_L##m##_##sine,                                                                     \
        mp_func_L##m##_##cosine                                                                    \
    )                                                                                              \
    void mp_func_L##m##_##shaded_box_one(gaddr xyz, gaddr colours) {                               \
        if (!shaded_box(MP_MAP_CURSOR, xyz, colours)) {                                            \
            mp_func_L##m##_##shaded_box_one##__game(xyz, colours);                                 \
        }                                                                                          \
    }                                                                                              \
    void mp_func_L##m##_##darken_one(int r, int g, int b, int a) {                                 \
        if (!darken(MP_MAP_CURSOR, MP_DARKEN_PACKET, r, g, b, a)) {                                \
            mp_func_L##m##_##darken_one##__game(r, g, b, a);                                       \
        }                                                                                          \
        /* The paused view is dark now. */                                                         \
        if (mp_pause_waits()) {                                                                    \
            port_labels = 1;                                                                       \
            rac3_split_part(RAC3_SPLIT_PANELS);                                                    \
            mp_pause_draw();                                                                       \
            rac3_split_part(RAC3_SPLIT_HUD);                                                       \
            port_labels = 0;                                                                       \
        }                                                                                          \
    }                                                                                              \
    void mp_func_L##m##_##flat_box_one(int y0, int y1, int x0, int x1, unsigned long long c) {     \
        if (!flat_box(MP_MAP_CURSOR, y0, y1, x0, x1, c)) {                                         \
            mp_func_L##m##_##flat_box_one##__game(y0, y1, x0, x1, c);                              \
        }                                                                                          \
    }                                                                                              \
    void mp_func_L##m##_##hud_sprite_shaded(                                                       \
        int tex, gaddr colours, float x, float y, float w, float h, float ang                      \
    ) {                                                                                            \
        const float s = mp_func_L##m##_##sine(ang), c = mp_func_L##m##_##cosine(ang);              \
        const unsigned long long tex0 = mp_func_L##m##_##hud_tex0(tex);                            \
        const Rac3Ui2d u = rac3_ui2d_mp_level();                                                   \
        if (!hud_sprite_turned(&u, tex, tex0, colours, x, y, w, h, s, c)) {                        \
            mp_func_L##m##_##hud_sprite_shaded##__game(tex, colours, x, y, w, h, ang);             \
        }                                                                                          \
    }                                                                                              \
    void mp_func_L##m##_##scope(int position, int unused, float a, float b, float c, float d) {    \
        scope_begin();                                                                             \
        mp_func_L##m##_##scope##__game(position, unused, a, b, c, d);                              \
        scope_end();                                                                               \
    }                                                                                              \
    MP_WIDGET_SPRITE(mp_func_L##m##_##widget_sprite_one, MP_MAP_CURSOR)

#include "mp_maps.h"

/* frontbin's copies of the 2D layer (the program the front end runs after a level: Quit Game, a
 * level's exit to the menus), wrapped as the boot program's and the levels' are. Its globals are the
 * boot program's (the list's cursor 0x001DA050, the HUD tables 0x001D9EA8/0x001D9EAC: kBoot); its
 * routines are at its own addresses, the catalogue's frontbin rows of the levels' copies. Unwrapped,
 * the menus after Quit Game drew their frames and boxes from the game's packets and no text. */
void func_0038AE20__frontbin(int r, int g, int b, int a) {
    /* A darkening the window does not draw goes out as the game's packet. */
    if (!darken(kBoot.cursor, DARKEN_PACKET, r, g, b, a)) {
        func_0038AE20__frontbin__game(r, g, b, a);
    }
}

/* Wraps frontbin's flat box, as func_0038B310. */
void func_0038AF30__frontbin(int y0, int y1, int x0, int x1, unsigned long long c) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!flat_box(kBoot.cursor, y0, y1, x0, x1, c)) {
        func_0038AF30__frontbin__game(y0, y1, x0, x1, c);
    }
}

/* Wraps frontbin's turned glyph quad, as func_0038B500. */
void func_0038B120__frontbin(
    int x,
    int y,
    int w,
    int h,
    int u,
    int v,
    int du,
    int dv,
    float ang,
    long long col,
    long long tex
) {
    const float s = func_0038D0B0__frontbin(ang), c = func_0038D098__frontbin(ang);

    /* A quad the window does not draw goes out as the game's packet. */
    if (!turned_glyph_quad(kBoot.cursor, x, y, w, h, u, v, du, dv, s, c, col, tex)) {
        func_0038B120__frontbin__game(x, y, w, h, u, v, du, dv, ang, col, tex);
    }
}

/* Wraps frontbin's glyph quad, as func_0038B8B0. */
void func_0038B4D0__frontbin(
    int x, int y, int w, int h, int u, int v, int uw, int vh, long long a8, long long a9
) {
    /* A quad the window does not draw goes out as the game's packet. */
    if (!glyph_quad(kBoot.cursor, x, y, w, h, u, v, uw, vh, a8, a9)) {
        func_0038B4D0__frontbin__game(x, y, w, h, u, v, uw, vh, a8, a9);
    }
}

/* Wraps frontbin's one-colour glyph, as func_0038BA50. */
int func_0038B670__frontbin(
    int u,
    int v,
    int w,
    int h,
    long long t0,
    long long t1,
    int flag,
    float x,
    float y,
    float fw,
    float fh
) {
    const int r = glyph(u, v, w, h, t0, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : func_0038B670__frontbin__game(u, v, w, h, t0, t1, flag, x, y, fw, fh);
}

/* Wraps frontbin's glyph with a colour a corner, as func_0038BC30. */
int func_0038B850__frontbin(
    float x,
    float y,
    float fw,
    float fh,
    int u,
    int v,
    int w,
    int h,
    gaddr colours,
    long long t1,
    int flag
) {
    const int r = glyph_shaded(u, v, w, h, colours, t1, flag, x, y, fw, fh);

    return r >= 0 ? r : func_0038B850__frontbin__game(x, y, fw, fh, u, v, w, h, colours, t1, flag);
}

/* Wraps frontbin's shadowed glyph, as func_0038BE10. */
int func_0038BA30__frontbin(
    float sx,
    float sy,
    float sw,
    float sh,
    float dx,
    float dy,
    int x,
    int y,
    int w,
    int h,
    long long t0,
    long long t1,
    long long t2,
    int snap
) {
    const int r = glyph_shadowed(x, y, w, h, t0, t1, t2, snap, sx, sy, sw, sh, dx, dy);

    return r >= 0 ? r
                  : func_0038BA30__frontbin__game(
                        sx, sy, sw, sh, dx, dy, x, y, w, h, t0, t1, t2, snap
                    );
}

/* Wraps frontbin's turned sprite, as func_0038C0B8. */
void func_0038BCD8__frontbin(
    float px,
    float py,
    float sx,
    float sy,
    float ang,
    int w,
    int h,
    long long tex,
    int z,
    int rgba,
    int fx,
    int fy,
    float ax,
    float ay
) {
    const float s = func_0038D0B0__frontbin(ang), c = func_0038D098__frontbin(ang);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!rotated_sprite(kBoot.cursor, px, py, sx, sy, s, c, w, h, tex, rgba, fx, fy, ax, ay)) {
        func_0038BCD8__frontbin__game(px, py, sx, sy, ang, w, h, tex, z, rgba, fx, fy, ax, ay);
    }
}

/* Wraps frontbin's ring segment, as func_0038C518. */
void func_0038C138__frontbin(gaddr xyz, gaddr uv, gaddr colours, long long tex0, int clamped) {
    /* A segment the window does not draw goes out as the game's packet. */
    if (!ring_segment(kBoot.cursor, xyz, uv, colours, tex0, clamped)) {
        func_0038C138__frontbin__game(xyz, uv, colours, tex0, clamped);
    }
}

/* Wraps frontbin's shaded box, as func_0038C628. */
void func_0038C248__frontbin(gaddr xyz, gaddr colours) {
    /* A box the window does not draw goes out as the game's packet. */
    if (!shaded_box(kBoot.cursor, xyz, colours)) {
        func_0038C248__frontbin__game(xyz, colours);
    }
}

/* Wraps frontbin's print, as func_0038EBC8. */
void func_0038E7E8__frontbin(
    float a0,
    float a1,
    float a2,
    float a3,
    unsigned long long a4,
    gaddr a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a10,
    float a11
) {
    const gaddr cursor = kBoot.cursor;

    note_text(a0, a1, (gaddr)a5, a6);
    const Print p = print_begin(cursor, &kBootFonts);

    func_0038E7E8__frontbin__game(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
    print_end(cursor, p);
}

/* Wraps frontbin's shaded print, as func_0038F458. */
void func_0038F078__frontbin(
    gaddr colours,
    gaddr a5,
    int a6,
    int a7,
    int a8,
    unsigned long long a9,
    float a0,
    float a1,
    float a2,
    float a3,
    float a10,
    float a11
) {
    const gaddr cursor = kBoot.cursor;

    note_text(a0, a1, (gaddr)a5, a6);
    const Print p = print_begin(cursor, &kBootFonts);

    func_0038F078__frontbin__game(colours, a5, a6, a7, a8, a9, a0, a1, a2, a3, a10, a11);
    print_end(cursor, p);
}

/* Wraps frontbin's turned HUD sprite, as func_00397680. */
void func_003972A0__frontbin(
    int tex, float x, float y, float w, float h, gaddr colours, float ang
) {
    const Rac3Ui2d u = kBoot;
    const float s = func_0038D0B0__frontbin(ang), c = func_0038D098__frontbin(ang);

    const unsigned long long tex0 = (unsigned long long)func_00396A38__frontbin(tex);

    /* A sprite the window does not draw goes out as the game's packet. */
    if (!hud_sprite_turned(&u, tex, tex0, colours, x, y, w, h, s, c)) {
        func_003972A0__frontbin__game(tex, x, y, w, h, colours, ang);
    }
}

#ifndef RAC3_NTSC
/* NTSC-U leaves this wrap out (rac3-ntsc release.json libraries_left_out): its release view
 * names the frontbin function without the __frontbin suffix. */
void func_003AA3C8__frontbin(gaddr a0, float a1, float a2, int a3, float a4, gaddr a5) {
    const gaddr cursor = kBoot.cursor;
    const gaddr start = GREF(gaddr, cursor);

    func_003AA3C8__frontbin__game(a0, a1, a2, a3, a4, a5);
    widget_sprite(cursor, start, a0);
}
#endif /* RAC3_NTSC */
