/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * An added planet's own picture and caption on the flight there. The flight's lump (the transition
 * WAD, which initialize_level_runtime decompresses and uploads) holds one planet picture per level
 * and one caption per language and level, found through its texture table. On the flight to an
 * added destination, the template level's entries point at the destination's own images instead,
 * built after the lump's end in the lump's own format; the game reads them as it reads its own.
 * The disc's captions are the planet's name in the game's large font. Without a caption PNG, an
 * added planet's caption is made the same way from its name: that font, the same blue and size.
 * A mod's caption for a disc's level (openrac_api.text_table, OPENRAC_TEXT_CAPTION) is made so too
 * and takes the place of that level's caption in every language; so are a mod's story captions
 * (story_pictures), in the place of the disc's. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "rac1.h"

#define PICTURE_SIZE 128
#define CAPTION_WIDTH 256
#define CAPTION_HEIGHT 32
#define PALETTE_BYTES 0x400
#define FIRST_CAPTION 0x14 /* the table's first caption: after its count and 19 pictures */
#define LEVELS 19
#define PSM_8BIT 0x13
/* The story's captions (story_pictures): their lump's entries, the captions in it, their size, and
 * the key of the first (OPENRAC_TEXT_CAPTION). */
#define STORY_ENTRIES 18
#define STORY_CAPTIONS 17
#define STORY_WIDTH 512
#define STORY_HEIGHT 64
#define STORY_KEY 0x100u
#define STORY_BYTES (TEXTURE_HEAD + PALETTE_BYTES + STORY_WIDTH * STORY_HEIGHT)
/* The level the game loads (g_current_level_index): the flight's destination. */
#define CURRENT_LEVEL RAC1_ADDR(0x0015EE84u)

/* A texture of the lump (upload_mip_texture's MipTexture): 8 bytes of tag, width, height, pixel
 * format, palette format, a word, the level count, then the palette and the pixels. */
#define TEXTURE_HEAD 0x20

/* Returns whether the texture at `at` is an 8-bit texture of `width` by `height` with one level. */
static int is_texture(gaddr at, int width, int height) {
    return GREF(int, at + 8) == width && GREF(int, at + 12) == height
           && GREF(int, at + 16) == PSM_8BIT && GREF(int, at + 20) == 0 && GREF(int, at + 28) == 1;
}

/* The CLUT's place for colour index i: the GS reads an 8-bit texture's 256 colours with entries
 * 8 to 15 and 16 to 23 of each 32 swapped. */
static int clut_place(int i) {
    return (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
}

/* PNG at PATH as the palette and pixels of a texture of WIDTH x HEIGHT at AT (its head left as it
 * is): at most 256 colours, fewer bits per channel until they fit. Returns 1, or 0 when the file
 * is missing or another size. */
static int fill(const char* path, int width, int height, gaddr at, const char* keeps) {
    int w = 0, h = 0;
    unsigned char* rgba = openrac_game_load_png(path, &w, &h);

    /* A missing or unreadable PNG leaves the template's texture. */
    if (rgba == NULL) {
        return 0;
    }

    /* A PNG of another size leaves the template's texture and says so. */
    if (w != width || h != height) {
        fprintf(
            stderr,
            "[warning] %s is %dx%d, not %dx%d: the %s keeps the template's\n",
            path,
            w,
            h,
            width,
            height,
            keeps
        );
        openrac_game_free_png(rgba);
        return 0;
    }

    const int count = width * height;
    uint32_t palette[256];
    int colours = 0;

    /* Each pass drops one more low bit of each channel, until the colours fit in 256. */
    for (int shift = 0; shift < 8; ++shift) {
        const unsigned mask = (0xFFu << shift) & 0xFFu;

        colours = 0;
        int i = 0;

        /* Each pixel's colour is found in the palette, or added to it. */
        for (; i < count; ++i) {
            const unsigned char* p = rgba + i * 4;

            const uint32_t c = (p[0] & mask) | (p[1] & mask) << 8 | (p[2] & mask) << 16
                               | (uint32_t)((p[3] * 128 + 127) / 255) << 24;
            int k = 0;

            /* The colour's index in the palette so far. */
            while (k < colours && palette[k] != c) {
                ++k;
            }

            /* A colour not in the palette is added, while there is room. */
            if (k == colours) {
                /* A 257th colour ends this pass; the next one drops a bit. */
                if (colours == 256) {
                    break;
                }

                palette[colours++] = c;
            }

            GREF(unsigned char, at + TEXTURE_HEAD + PALETTE_BYTES + i) = (unsigned char)k;
        }

        /* Every pixel fitted, so this palette is the one. */
        if (i == count) {
            break;
        }
    }

    openrac_game_free_png(rgba);

    /* The palette goes into the CLUT in the GS's order, unused entries black and clear. */
    for (int i = 0; i < 256; ++i) {
        GREF(uint32_t, at + TEXTURE_HEAD + clut_place(i) * 4) = i < colours ? palette[i] : 0;
    }

    return 1;
}

/* PNG at PATH as a texture of WIDTH x HEIGHT at AT, in the lump's format (TAG its first 8 bytes).
 * Returns its size, 0 when the file is missing or another size. */
static int build(const char* path, int width, int height, gaddr tag, gaddr at) {
    /* A missing or wrong-sized PNG builds nothing. */
    if (!fill(path, width, height, at, "flight")) {
        return 0;
    }

    memcpy(G(at), G(tag), 8);
    GREF(int, at + 8) = width;
    GREF(int, at + 12) = height;
    GREF(int, at + 16) = PSM_8BIT;
    GREF(int, at + 20) = 0;
    GREF(int, at + 24) = 0;
    GREF(int, at + 28) = 1;

    return (TEXTURE_HEAD + PALETTE_BYTES + width * height + 15) & ~15;
}

/* The large font: its glyphs (normal_font_metrics, {u, v, top, advance}, a 16-pixel cell each) and
 * its texture, effect texture 1 (effect_texture_definitions, 16 bytes each: TEX0, the texels' and
 * the CLUT's offsets in quadwords from level_texture_payload_address, log2 of width and height).
 * The texture is 8-bit, grey, its alpha the glyph's cover. It sits in the level's data, which a
 * level's load writes over before the flight's lump, so it is copied while a level is played: once
 * a level, after FONT_SETTLE frames of play (a mod's own letters painted into it by then). */
#define LARGE_FONT RAC1_ADDR(0x001DF3D0u)
#define EFFECT_TEXTURES RAC1_ADDR(0x0018D540u)
#define TEXTURE_PAYLOAD RAC1_ADDR(0x0015F560u)
#define FONT_TEXTURE 1
#define FONT_CELL 16
#define FONT_MAX 256
#define FONT_SETTLE 120
/* The game's mode (g_game_mode): 0 while a level is played. */
#define GAME_MODE RAC1_ADDR(0x0015F6E8u)
#define PLAYING 0

/* The disc's flight captions are in this blue (R, G, B). */
#define CAPTION_WEIGHT 1.5f /* a little thinner, as their strokes are */
static const unsigned char caption_blue[3] = {29, 123, 211};

static unsigned char font_texels[FONT_MAX * FONT_MAX]; /* each texel's alpha, 0 to 0x80 */
/* The large font's glyph records, as copied from the level. */
static unsigned char font_glyphs[256 * 4];
/* The font texture's size in texels; 0 until a font is copied. */
static int font_width, font_height;

/* Each glyph fades from its own top down, and glyphs that share texture rows start at different
 * rows (a "p" sits higher in its cell than an "o"), so the fade is evened out per glyph: each row of
 * the cell at (U, V) by its strongest texel. A row's strongest texel is at least 0.8 of the row
 * above's, so a partly covered tail (the foot of a "p") keeps its soft edge. */
static void even_out_glyph(const unsigned char* faded, int u, int v) {
    unsigned fade = 0;

    /* Each row of the glyph's cell is evened out in turn. */
    for (int y = v; y < v + FONT_CELL && y < font_height; ++y) {
        unsigned strongest = 0;

        /* The row's strongest texel. */
        for (int x = u; x < u + FONT_CELL && x < font_width; ++x) {
            strongest =
                faded[y * font_width + x] > strongest ? faded[y * font_width + x] : strongest;
        }

        fade = strongest > fade * 4 / 5 ? strongest : fade * 4 / 5;

        /* Each texel of the row is scaled so the row's strongest reaches full cover. */
        for (int x = u; x < u + FONT_CELL && x < font_width && fade > 0; ++x) {
            const unsigned even = (faded[y * font_width + x] * 0x80u + fade / 2) / fade;

            font_texels[y * font_width + x] = (unsigned char)(even > 0x80 ? 0x80 : even);
        }
    }
}

/* What the font has at byte C, as the game's print draws it: nothing (a space, a control or colour
 * byte), a glyph, or a letter with its accent (0x80 to 0xA7: the letter, then the accent at C + 0x40
 * in the same place). */
enum {
    NO_GLYPH,
    GLYPH,
    ACCENTED
};

#define ACCENTED_FIRST 0x80
#define ACCENTED_END 0xA8
#define ACCENT_STEP 0x40

/* Returns what the font draws for byte `c`: NO_GLYPH, GLYPH or ACCENTED. */
static int glyph_kind(int c) {
    /* 0x80 to 0xA7: a letter and its accent. */
    if (c >= ACCENTED_FIRST && c < ACCENTED_END) {
        return ACCENTED;
    }

    /* The printable ASCII, and the font's other glyphs from 0xA8 on. */
    return (c > ' ' && c < 127) || c >= ACCENTED_END ? GLYPH : NO_GLYPH;
}

/* Copies the large font of the level being played, once a level, after FONT_SETTLE frames of play.
 * Called every frame. */
void rac1_flight_font_capture(void) {
    static int copied_level = -1, played = 0;
    const int level = GREF(int, OPENRAC_DATA(CURRENT_LEVEL));

    /* Out of play, or this level's font already copied: the count starts again. */
    if (GREF(int, OPENRAC_DATA(GAME_MODE)) != PLAYING || level == copied_level) {
        played = 0;
        return;
    }

    /* Not yet FONT_SETTLE frames of play: a mod may still be painting its letters. */
    if (++played < FONT_SETTLE) {
        return;
    }

    copied_level = level;
    const gaddr definition = OPENRAC_DATA(EFFECT_TEXTURES) + FONT_TEXTURE * 16u;
    const int width_log2 = GREF(int16_t, definition + 12);
    const int height_log2 = GREF(int16_t, definition + 14);
    const gaddr payload = GREF(gaddr, OPENRAC_DATA(TEXTURE_PAYLOAD));

    /* Only the font's own size: 256 x 128 (the flight's lump has other textures in this slot). */
    if (width_log2 != 8 || height_log2 != 7 || payload == 0) {
        return;
    }

    const int width = 1 << width_log2, height = 1 << height_log2;
    const gaddr texels = payload + GREF(uint16_t, definition + 8) * 16u;
    const gaddr clut = payload + GREF(uint16_t, definition + 10) * 16u;

    /* A texture whose texels or CLUT lie past the guest's RAM is not read. */
    if (texels > openrac_guest_ram_size - (uint32_t)(width * height)
        || clut > openrac_guest_ram_size - PALETTE_BYTES) {
        return;
    }

    static unsigned char faded[FONT_MAX * FONT_MAX];

    /* Each texel's cover is its CLUT entry's alpha, capped at 0x80. */
    for (int i = 0; i < width * height; ++i) {
        const unsigned index = GREF(uint8_t, texels + i);
        const unsigned alpha = GREF(uint32_t, clut + clut_place((int)index) * 4u) >> 24;

        faded[i] = (unsigned char)(alpha > 0x80 ? 0x80 : alpha);
    }

    memcpy(font_glyphs, G(OPENRAC_DATA(LARGE_FONT)), sizeof(font_glyphs));
    memset(font_texels, 0, sizeof(font_texels));
    font_width = width;
    font_height = height;

    /* Only the bytes with a glyph are evened out. */
    for (int c = 33; c < 256; ++c) {
        /* A space, control or colour byte has no cell. */
        if (glyph_kind(c) != NO_GLYPH) {
            even_out_glyph(faded, font_glyphs[c * 4], font_glyphs[c * 4 + 1]);
        }
    }
}

/* A glyph's cover at (x, y) in font texels, between texel centres. */
static float cover(float x, float y) {
    const int x0 = (int)floorf(x - 0.5f), y0 = (int)floorf(y - 0.5f);
    const float fx = x - 0.5f - x0, fy = y - 0.5f - y0;
    float sum = 0.0f;

    /* The four texels around the point are blended by their distance. */
    for (int dy = 0; dy < 2; ++dy) {
        /* One column of the pair. */
        for (int dx = 0; dx < 2; ++dx) {
            const int tx = x0 + dx, ty = y0 + dy;

            /* A texel outside the font texture adds nothing. */
            if (tx >= 0 && ty >= 0 && tx < font_width && ty < font_height) {
                sum += font_texels[ty * font_width + tx] * (dx ? fx : 1.0f - fx)
                       * (dy ? fy : 1.0f - fy);
            }
        }
    }

    return sum;
}

/* The rows of the cell where the capitals stand (an "H"), for the size and the line's place. */
static void cap_rows(float* top, float* height) {
    const unsigned char* h = font_glyphs + 'H' * 4;
    int first = -1, last = -1;

    /* Each texel of the "H" cell is checked for cover. */
    for (int y = 0; y < FONT_CELL; ++y) {
        /* One column of the row. */
        for (int x = 0; x < FONT_CELL; ++x) {
            /* A texel at least half covered (0x40) is part of the capital. */
            if (h[1] + y < font_height && font_texels[(h[1] + y) * font_width + h[0] + x] >= 0x40) {
                first = first < 0 ? y : first;
                last = y;
            }
        }
    }

    *top = first < 0 ? 2.0f : (float)first + (int8_t)h[2];
    *height = first < 0 ? 11.0f : (float)(last - first + 1);
}

/* Where a picture's text goes: the picture's size, the capitals' height and the top of the last
 * line's capitals (the lines above it LINE_PITCH apart), and the margin either side. */
typedef struct {
    int width, height;
    float cap_height, cap_top, line_pitch;
    int margin;
} TextLayout;

/* The disc's flight captions: one line, cap height 13 pixels, caps from row 9. */
static const TextLayout flight_caption = {CAPTION_WIDTH, CAPTION_HEIGHT, 13.0f, 9.0f, 0.0f, 4};
/* The story's captions: cap height 11, the last line's caps from row 30, a first line's from 2. */
static const TextLayout story_caption = {STORY_WIDTH, STORY_HEIGHT, 11.0f, 30.0f, 28.0f, 8};

/* Glyph G of the font onto PIXELS (laid out as L), its pen at PEN and its line's top at LINE_TOP,
 * scaled by SCALE: each pixel takes the glyph's cover, added to what is there. */
static void draw_glyph(
    gaddr pixels,
    const TextLayout* l,
    const unsigned char* glyph,
    float pen,
    float line_top,
    float scale
) {
    const float top = line_top + (int8_t)glyph[2] * scale;
    const int x0 = (int)floorf(pen), x1 = (int)ceilf(pen + FONT_CELL * scale);
    const int y0 = (int)floorf(top), y1 = (int)ceilf(top + FONT_CELL * scale);

    /* Each pixel of the picture under the glyph's scaled cell. */
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < l->height; ++y) {
        /* One column of the cell, clipped to the picture. */
        for (int x = x0 < 0 ? 0 : x0; x < x1 && x < l->width; ++x) {
            const float u = (x + 0.5f - pen) / scale, v = (y + 0.5f - top) / scale;

            /* A pixel past the glyph's cell gets nothing from it. */
            if (u < 0.0f || v < 0.0f || u >= FONT_CELL || v >= FONT_CELL) {
                continue;
            }

            const float sum =
                GREF(uint8_t, pixels + y * l->width + x)
                + 0x80 * powf(cover(glyph[0] + u, glyph[1] + v) / 0x80, CAPTION_WEIGHT);

            GREF(uint8_t, pixels + y * l->width + x) =
                (unsigned char)(sum > 0x80 ? 0x80 : sum + 0.5f);
        }
    }
}

/* The line after LINE's line break, or NULL for the last line. */
static const char* next_line(const char* line) {
    const char* end = strchr(line, '\n');

    return end != NULL ? end + 1 : NULL;
}

/* The advance of line TEXT up to its end or a line break, in font pixels. */
static int line_advance(const char* text) {
    int advance = 0;

    /* The sum of the advances of the line's spaces and glyphs. */
    for (const char* c = text; *c != '\0' && *c != '\n'; ++c) {
        const unsigned char ch = (unsigned char)*c;

        /* A control or colour byte has no advance. */
        if (ch == ' ' || glyph_kind(ch) != NO_GLYPH) {
            advance += (int8_t)font_glyphs[ch * 4 + 3];
        }
    }

    return advance;
}

/* TEXT (the game's bytes, lines split by a line break) onto PIXELS laid out as L, each pixel the
 * cover 0 to 0x80: its characters in the large font as the game prints them (an accented letter
 * as its letter and its accent), scaled to L's cap height (all lines smaller when one would not
 * fit), each line centred, the last at L's place and the ones before it above. Returns 0 when no
 * font was copied. */
static int draw_text(gaddr pixels, const TextLayout* l, const char* text) {
    /* Without the font, no text can be drawn. */
    if (font_width == 0) {
        return 0;
    }

    float cap_top, cap_height;

    cap_rows(&cap_top, &cap_height);
    float scale = l->cap_height / cap_height;
    int lines = 1, widest = 0;

    /* One line more for each line break. */
    for (const char* c = text; *c != '\0'; ++c) {
        lines += *c == '\n';
    }

    /* The widest line sets the scale for all of them. */
    for (const char* line = text; line != NULL; line = next_line(line)) {
        const int advance = line_advance(line);

        widest = advance > widest ? advance : widest;
    }

    const float room = (float)(l->width - 2 * l->margin);

    /* A text too wide for the picture is scaled down to fit. */
    if (widest * scale > room) {
        scale = room / (float)widest;
    }

    memset(G(pixels), 0, (size_t)(l->width * l->height));
    int index = 0;

    /* Each line centred, the last at the layout's place and the ones before it above. */
    for (const char* line = text; line != NULL; line = next_line(line)) {
        const float caps = l->cap_top - (float)(lines - 1 - index++) * l->line_pitch;
        const float line_top = caps + (l->cap_height - cap_height * scale) / 2.0f - cap_top * scale;
        float pen = ((float)l->width - line_advance(line) * scale) / 2.0f;

        /* Each character is drawn at the pen and the pen moves on. */
        for (const char* c = line; *c != '\0' && *c != '\n'; ++c) {
            const unsigned char ch = (unsigned char)*c;
            const int kind = glyph_kind(ch);

            /* A control or colour byte is skipped. */
            if (ch != ' ' && kind == NO_GLYPH) {
                continue;
            }

            /* As the game's print: the space only moves on. */
            if (kind != NO_GLYPH) {
                draw_glyph(pixels, l, font_glyphs + ch * 4, pen, line_top, scale);
            }

            /* An accented letter's accent goes over it, in the same place. */
            if (kind == ACCENTED) {
                draw_glyph(pixels, l, font_glyphs + (ch + ACCENT_STEP) * 4, pen, line_top, scale);
            }

            pen += (int8_t)font_glyphs[ch * 4 + 3] * scale;
        }
    }

    return 1;
}

/* NAME (the game's bytes) as a flight caption at AT, in the lump's format (TAG its first 8 bytes):
 * the text in the disc's captions' blue, index i the blue at cover i. Returns its size, 0 when no
 * font was copied. */
static int write_caption(const char* name, gaddr tag, gaddr at) {
    memset(G(at), 0, TEXTURE_HEAD + PALETTE_BYTES);

    /* Without the font, no caption can be written. */
    if (!draw_text(at + TEXTURE_HEAD + PALETTE_BYTES, &flight_caption, name)) {
        return 0;
    }

    memcpy(G(at), G(tag), 8);
    GREF(int, at + 8) = CAPTION_WIDTH;
    GREF(int, at + 12) = CAPTION_HEIGHT;
    GREF(int, at + 16) = PSM_8BIT;
    GREF(int, at + 28) = 1;

    /* Index i of the palette is the caption blue at cover i. */
    for (int i = 0; i <= 0x80; ++i) {
        GREF(uint32_t, at + TEXTURE_HEAD + clut_place(i) * 4) =
            caption_blue[0] | caption_blue[1] << 8 | caption_blue[2] << 16 | (uint32_t)i << 24;
    }

    return (TEXTURE_HEAD + PALETTE_BYTES + CAPTION_WIDTH * CAPTION_HEIGHT + 15) & ~15;
}

/* The story's captions ("Approaching Planet Veldin..."): a lump of their own, its first word the
 * count of its entries (STORY_ENTRIES), then each entry's offset; entry 0 is another picture,
 * entries 1 to 17 the captions, 512x64 masks: black, the background opaque and the letters
 * clear. A mod's caption k (OPENRAC_TEXT_CAPTION, STORY_KEY + k) is drawn in the place of caption
 * k, as such a mask: index i is black at 0x80 - cover i. Returns 1 for that lump. */
static int story_pictures(gaddr to, uint32_t made) {
    /* Too small, or another count of entries: not the story's lump. */
    if (made < STORY_ENTRIES * 4u || GREF(int, to) != STORY_ENTRIES) {
        return 0;
    }

    /* Every caption entry must point inside the lump at an 8-bit texture of the right size. */
    for (int k = 0; k < STORY_CAPTIONS; ++k) {
        const uint32_t at = GREF(uint32_t, to + 8 + k * 4);

        /* An entry outside the lump, or of another kind: not the story's lump. */
        if (at < STORY_ENTRIES * 4u || at > made - STORY_BYTES
            || !is_texture(to + at, STORY_WIDTH, STORY_HEIGHT)) {
            return 0;
        }
    }

    /* Each caption a mod gives is drawn over the disc's. */
    for (int k = 0; k < STORY_CAPTIONS; ++k) {
        const gaddr at = to + GREF(uint32_t, to + 8 + k * 4);

        const gaddr text =
            openrac_game_mod_text(OPENRAC_GAME_TEXT_CAPTION, STORY_KEY + (uint32_t)k);
        const gaddr pixels = at + TEXTURE_HEAD + PALETTE_BYTES;

        /* No mod's caption, or no font yet: the disc's stays. */
        if (text == 0 || !draw_text(pixels, &story_caption, (const char*)G(text))) {
            continue;
        }

        /* Index i of the palette is black, clear in proportion to cover i. */
        for (int i = 0; i < 256; ++i) {
            const uint32_t clear = i <= 0x80 ? 0x80u - (uint32_t)i : 0u;

            GREF(uint32_t, at + TEXTURE_HEAD + clut_place(i) * 4) = clear << 24;
        }
    }

    return 1;
}

/* Gives the flight's lump at `to` (`made` bytes) its added planet's picture and caption, or a mod's
 * caption for a disc's level, and the story's lump its mods' captions. Returns the bytes added past
 * the lump. */
int rac1_flight_pictures(gaddr to, uint32_t made) {
    /* The story's lump gets its captions in place, adding nothing. */
    if (story_pictures(to, made)) {
        return 0;
    }

    /* An added destination's flight, else the flight to the level the game loads. */
    int d = openrac_game_active_destination;

    /* A destination index outside the list is no added destination. */
    if (d < 0 || (unsigned)d >= openrac_game_destination_count) {
        d = -1;
    }

    const int level =
        d >= 0 ? openrac_game_destinations[d].level : GREF(int, OPENRAC_DATA(CURRENT_LEVEL));

    /* A level outside the game's, or a lump too small to have a header, gets none. */
    if (level < 0 || level >= LEVELS || made < 0x80) {
        return 0;
    }
    /* The flight's lump, and no other WAD: its texture table (header +0x4C, from the data at
     * header +4) counts its entries first, and the template's picture and caption are the lump's
     * 128x128 and 256x32 textures. */
    const uint32_t data = GREF(uint32_t, to + 4);
    const uint32_t table_at = data + GREF(uint32_t, to + 0x4C);

    /* A table outside what was decompressed is not this lump. */
    if (data >= made || table_at >= made - 4) {
        return 0;
    }

    const gaddr table = to + table_at;
    const int entries = GREF(int, table);

    /* A table too short to hold this level's caption, or not fitting the data, is not this lump. */
    if (entries < FIRST_CAPTION + level || entries > 1000 || table_at + 4u * (entries + 1) > made) {
        return 0;
    }

    const gaddr picture = table + GREF(int, table + (level + 1) * 4);
    const gaddr caption = table + GREF(int, table + (FIRST_CAPTION + level) * 4);

    /* The entries must point inside the lump at an 8-bit texture of the right size. */
    if (picture <= table || picture >= to + made || caption <= table || caption >= to + made
        || !is_texture(picture, PICTURE_SIZE, PICTURE_SIZE)
        || !is_texture(caption, CAPTION_WIDTH, CAPTION_HEIGHT)) {
        return 0;
    }

    const gaddr start = (to + made + 15) & ~15u;

    /* A disc's level: only its caption, when a mod gives one. */
    if (d < 0) {
        const gaddr text = openrac_game_mod_text(OPENRAC_GAME_TEXT_CAPTION, (uint32_t)level);
        const uint32_t room = CAPTION_WIDTH * CAPTION_HEIGHT + TEXTURE_HEAD + PALETTE_BYTES + 16;

        /* No mod's caption, or no room past the lump: the disc's stays. */
        if (text == 0 || start + room > openrac_guest_ram_size) {
            return 0;
        }

        const int size = write_caption((const char*)G(text), caption, start);

        /* No font yet: the disc's stays. */
        if (size == 0) {
            return 0;
        }

        /* One caption for every language the lump has. */
        for (int index = FIRST_CAPTION + level; index <= entries; index += LEVELS) {
            GREF(int, table + index * 4) = (int)(start - table);
        }

        return (int)(start + size - (to + made));
    }

    /* Only a flight to an added destination with a mods folder gets its pictures. */
    if (openrac_game_mods_dir == NULL) {
        return 0;
    }

    const uint32_t room = PICTURE_SIZE * PICTURE_SIZE + CAPTION_WIDTH * CAPTION_HEIGHT
                          + 2 * (TEXTURE_HEAD + PALETTE_BYTES) + 32;

    /* The new textures must fit in the guest's RAM past the lump. */
    if (start + room > openrac_guest_ram_size) {
        return 0;
    }

    char path[1024];
    gaddr at = start;

    snprintf(
        path,
        sizeof(path),
        "%s/level_%02d/textures/flight_picture.png",
        openrac_game_mods_dir,
        level
    );
    int size = build(path, PICTURE_SIZE, PICTURE_SIZE, picture, at);

    /* A built picture takes the level's entry. */
    if (size != 0) {
        GREF(int, table + (level + 1) * 4) = (int)(at - table);
        at += size;
    }

    snprintf(
        path,
        sizeof(path),
        "%s/level_%02d/textures/flight_caption.png",
        openrac_game_mods_dir,
        level
    );
    size = build(path, CAPTION_WIDTH, CAPTION_HEIGHT, caption, at);
    const char* name = openrac_game_destinations[d].name;

    /* Without a caption PNG, the destination's name is drawn as one. */
    if (size == 0 && name != NULL && name[0] != '\0') {
        size = write_caption(name, caption, at);
    }

    /* A caption built or written takes every language's entry. */
    if (size != 0) {
        /* One caption for every language the lump has. */
        for (int index = FIRST_CAPTION + level; index <= entries; index += LEVELS) {
            GREF(int, table + index * 4) = (int)(at - table);
        }

        at += size;
    }

    return (int)(at - (to + made));
}

/* ---- The ship's planet list ---- */

/* The list shows the planet under the cursor in a picture streamed from the disc by its level
 * (update_menu_stream_image, a stream screen with flags 2), and a destination's row is its
 * template's level. So when the row changes between a template and a destination the picture is
 * read again, and a destination's row then shows its own level_NN/textures/ship_picture.png (the
 * streamed picture's size, PNG) over the template's. */
#define STREAM_FLAGS 0x34
#define STREAM_STATE 0x44
#define STREAM_BUFFER 0x48
#define STREAM_LOADED 0x50
#define STREAM_FIXED 0x1                     /* flags: one fixed entry */
#define STREAM_LEVEL 0x2                     /* flags: the selected level's entry */
#define MAP_SELECTION RAC1_ADDR(0x001A01F0u) /* level_map_selection */
#define MAP_CLUT_VRAM 0x244
#define MAP_TEX0_VRAM 0x248
#define MAP_TEX0 0x258

/* The stream screen the list's picture was last read for; game thread only. */
static gaddr pictured_screen;
static int pictured = -1; /* the destination the stream's picture is of, -1 the template's */

/* Returns the smallest power of two exponent at least `size`, up to 16. */
static int log2_size(int size) {
    int n = 0;

    /* The exponent grows until its power reaches the size. */
    while ((1 << n) < size && n < 16) {
        ++n;
    }

    return n;
}

/* The decoded picture at the stream's buffer, replaced by destination D's own and sent again. */
static void ship_picture(gaddr screen, int d) {
    const char* folder = openrac_game_destination_dir(d);
    const gaddr image = (gaddr)GREF(int, screen + STREAM_BUFFER);

    /* A destination with no folder, or a stream with no picture, keeps the template's. */
    if (folder == NULL || image == 0) {
        return;
    }

    const int width = GREF(int, image + 8), height = GREF(int, image + 12);

    /* A picture of no size, or over 1024, is not the stream's. */
    if (width <= 0 || height <= 0 || width > 1024 || height > 1024) {
        return;
    }

    char path[1024];

    snprintf(
        path,
        sizeof(path),
        "%s/level_%02d/textures/ship_picture.png",
        folder,
        openrac_game_destinations[d].level
    );

    /* A missing or wrong-sized PNG keeps the template's picture. */
    if (!fill(path, width, height, image, "ship's list")) {
        return;
    }

    const gaddr map = MAP_SELECTION;

    GREF(uint64_t, map + MAP_TEX0) = (uint64_t)func_00205660(
        log2_size(width),
        log2_size(height),
        image + TEXTURE_HEAD,
        image + TEXTURE_HEAD + PALETTE_BYTES,
        GREF(int, map + MAP_CLUT_VRAM),
        GREF(int, map + MAP_TEX0_VRAM)
    );
    func_0020C2F8();
}

/* The list's stream update (seen in game code: update_menu_stream_image): a destination's row
 * reads its picture again and shows its own. */
int func_002209A0(gaddr screen) {
    const int flags = GREF(int, screen + STREAM_FLAGS);

    /* A stream of a fixed entry, or with no added destinations, is the game's as it is. */
    if (openrac_game_destination_count == 0
        || (flags & (STREAM_FIXED | STREAM_LEVEL)) != STREAM_LEVEL) {
        return func_002209A0__game(screen);
    }

    const int d = rac1_ship_destination_shown();

    /* A new screen or a new row makes the stream read its picture again. */
    if (screen != pictured_screen || d != pictured) {
        GREF(int, screen + STREAM_LOADED) = -1; /* read the level's picture again */
        pictured_screen = screen;
        pictured = d;
    }

    const int before = GREF(int, screen + STREAM_STATE);
    const int result = func_002209A0__game(screen);

    /* Once the stream has decoded its picture (state 1 or 3 to 2), a destination's own replaces
     * it. */
    if ((before == 1 || before == 3) && GREF(int, screen + STREAM_STATE) == 2 && d >= 0) {
        ship_picture(screen, d);
    }

    return result;
}
