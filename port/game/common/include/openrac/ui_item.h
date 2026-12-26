/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The 2D layer's quads as the game's data alone (text, HUD, menus): what a wrapped 2D routine
 * hands the window in place of drawing. No record carries a word of the console's graphics chip:
 * corners are the game's screen pixels, the texture is an image as the game keeps it in its own
 * memory (a font page, a HUD picture), the colour is the game's. The window decodes each image to
 * RGBA once per content and draws the quads in the order they come (docs/port/FRAME_RECORDER.md).
 */
#ifndef OPENRAC_UI_ITEM_H
#define OPENRAC_UI_ITEM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* openrac_game_ui_image::swizzled, what the game keeps in the order of the console's chip: the entries
 * of a 256-colour palette; the pixels of a 4 or 8 bit image (Size Matters sends its pictures so, 8
 * bits as 32-bit pixels and 4 bits as 16-bit ones), with which an 8 bit image has its palette so too. */
#define OPENRAC_UI_SWIZZLED_PALETTE 1u
#define OPENRAC_UI_SWIZZLED_PIXELS 2u

/* An image of the 2D layer in game memory: `pixels` and `palette` are game addresses (palette 0
 * for 32-bit pixels), `bits` 4, 8 or 32 per pixel in rows top first (4: the low nibble first), the
 * palette 16 or 256 32-bit colours (RGBA, alpha 0x80 opaque); `swizzled`: a 256-colour palette in
 * the game's stored order, whose entries 8 to 15 and 16 to 23 of each 32 trade places (1), and
 * pixels that are not in rows (OPENRAC_UI_SWIZZLED_PIXELS).
 * For a glyph only, zero bits names a host picture set by openrac_frame_picture_set in pixels. */
typedef struct openrac_game_ui_image {
    uint32_t pixels;
    uint32_t palette;
    uint16_t width;
    uint16_t height;
    uint8_t bits;
    uint8_t swizzled;
    uint8_t reserved[2];
} openrac_game_ui_image;

/* openrac_game_ui_item::flags: a glyph of text, drawn from the page's distance field, sharp; no
 * image, the colours alone; shaded between the corners' colours, else each triangle flat in the
 * colour of its last corner (2, then 3); cut to `clip`; the image sampled texel by texel, not
 * filtered; the image repeated past its edges (texel coordinates wrap), else held at them. */
#define OPENRAC_UI_GLYPH 1u
#define OPENRAC_UI_FLAT 2u
#define OPENRAC_UI_SHADED 4u
#define OPENRAC_UI_CLIP 8u
#define OPENRAC_UI_NEAREST 16u
#define OPENRAC_UI_REPEAT 32u
/* The quad's alpha alone replaces the target's; its colour is not drawn (a mask for what is drawn
 * after by the target's alpha: openrac_frame_zoom). */
#define OPENRAC_UI_MASK 64u
/* The quad belongs to one view of a split screen (`view`), which may reach past the screen's sides
 * in a wider picture: it is cut to the view, and placed within it. */
#define OPENRAC_UI_VIEW 128u
/* The quad's colour times its alpha is added to the target, rather than mixed with it (light). */
#define OPENRAC_UI_ADD 256u

/* A quad of the 2D layer: four corners in strip order (0-1-2, 1-2-3) in the game's screen pixels,
 * from the top left of the screen the game draws its 2D in (`screen_width` x `screen_height`: 512 x
 * 448 on PAL); each corner's texel of `image` (in its pixels) and colour (0xAABBGGRR, 0x80 full, as
 * the game keeps it); `clip` x0, y0, x1, y1 in the same pixels (with OPENRAC_UI_CLIP). */
typedef struct openrac_game_ui_item {
    float x[4], y[4];
    float u[4], v[4];
    uint32_t rgba[4];
    float clip[4];
    float screen_width;
    float screen_height;
    uint32_t flags;
    openrac_game_ui_image image;
    /* The HUD's placement, when the item is part of it (place nonzero): the items of one placement
     * (the same `place`) that overlap are one element, and an element whose middle lies past the
     * middle third of the screen goes out `side` pixels to that side (the HUD at the sides of a
     * wider picture). 0: drawn where it is. */
    float side;
    uint32_t place;
    /* With OPENRAC_UI_VIEW: the view's x0, y0, x1, y1 in the screen's pixels. An element of a
     * placement then goes out from the view's middle third, `side` across and `down` up or down. */
    float view[4];
    float down;
    /* The line of text the item is part of, 0 for none: the items of one line in a placement are one
     * element, however far apart its words are. */
    uint32_t line;
} openrac_game_ui_item;

#ifdef __cplusplus
}
#endif

#endif
