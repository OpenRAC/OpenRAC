/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal's images, identified by the game's own tables rather than by where the console's
 * graphics chip kept them (docs/port/TEXTURES.md).
 *
 * The HUD bank (the boot program's header at *0x001D9EA0, its tables at *0x001D9EA8 entries,
 * *0x001D9EAC images and *0x001D9EB0 palettes; Veldin's at *0x001DFD18..) keeps each image as {data,
 * u16 chip address, u8 log2 width, u8 log2 height}. Group 0 of the bank is sent once, when the bank
 * is loaded (func_00393548, frontbin's func_00393168, the levels' func_L01_0041C648), each image by
 * SendImage (func_00397D60, frontbin's func_00397980, the levels' func_L01_004215C0): (data, chip
 * address, format, log2 width, log2 height, at once). The boot program decompresses that group into
 * a buffer it reuses (0x00227580's +0x10, plus 0x30000), so once it is sent the table's pointers hold
 * whatever comes next (the menus' corner ornaments at 0x005F1D00 read back as one colour).
 *
 * The port keeps what SendImage was given, as it was then (openrac_game_image_keep): an image the
 * 2D layer draws from that address is what the game sent. SendImage itself still runs for the
 * routines that hand the window TEX0 records, until they are native. A menu unpacks its groups again
 * (func_L01_0041C170), at a place of its level's own, and draws from there without a SendImage: they
 * are kept then too, over what an earlier level's menu had at the same places. The multiplayer executable's
 * banks are the same (the table pointers of its core's at 0x00244428, level 39's at 0x0024BD00, a
 * map's at its own place of level 39's), sent by its own copies of SendImage. What was kept, and
 * the handles' images below, go when another executable starts over the game's memory
 * (rac3_textures_forget).
 */
#include "textures.h"

#include <stdint.h>
#include <string.h>

#include "exec.h"
#include "game/common/lib/effect_texture.h"
#include "game/common/lib/strip_state.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"

int rac3_hud_image(gaddr tables, int n, openrac_game_ui_image* out) {
    /* Only a bank and a number the u16 entries can hold have an image. */
    if (tables == 0 || n < 0 || n > 0xFFFF) {
        return 0;
    }

    const gaddr entries = GREF(gaddr, tables);
    const gaddr images = GREF(gaddr, tables + 4u);
    const gaddr palettes = GREF(gaddr, tables + 8u);

    /* A bank not loaded yet has no tables. */
    if (entries == 0 || images == 0 || palettes == 0) {
        return 0;
    }

    const gaddr entry = entries + 4u * (gaddr)n;
    const gaddr image = images + 8u * (gaddr)GREF(uint16_t, entry + 2u);
    const gaddr palette = palettes + 8u * (gaddr)GREF(uint16_t, entry);
    const unsigned log2_width = GREF(uint8_t, image + 6u);
    const unsigned log2_height = GREF(uint8_t, image + 7u);
    const gaddr pixels = GREF(gaddr, image);
    const gaddr colours = GREF(gaddr, palette);

    /* An entry with no data, or sides past the GS's 1024, names no image. */
    if (pixels == 0 || colours == 0 || log2_width > 10 || log2_height > 10) {
        return 0;
    }

    out->pixels = pixels;
    out->palette = colours;
    out->width = (uint16_t)(1u << log2_width);
    out->height = (uint16_t)(1u << log2_height);
    out->bits = 8;
    out->swizzled = 1;
    out->reserved[0] = out->reserved[1] = 0;

    return 1;
}

/* The game's own copies of SendImage, which the wrappers below run after keeping the image. */
void func_00397D60__game(
    int data, int address, int format, int log2_width, int log2_height, int now
);
void func_00397980__frontbin__game(
    int data, int address, int format, int log2_width, int log2_height, int now
);
int func_L01_004215C0__game(
    int data, int address, int format, int log2_width, int log2_height, int now
);

/* Bits a pixel of SendImage's formats: 32-bit, 24-bit, 16-bit colours; 8-bit indices (also the
 * ones kept in the top byte of 32-bit words); 4-bit indices (likewise in bits 24-27, 28-31). */
static uint32_t bits_of(int format) {
    /* The bits each format's pixel takes; a format not listed is not kept. */
    switch (format) {
        case 0x00:
            return 32;
        case 0x01:
            return 24;
        case 0x02:
        case 0x0A:
            return 16;
        case 0x13:
        case 0x1B:
            return 8;
        case 0x14:
        case 0x24:
        case 0x2C:
            return 4;
        default:
            return 0;
    }
}

/* Keeps the image SendImage is about to send: (1 << log2_width) x (1 << log2_height) pixels. */
static void keep_sent_image(int data, int format, int log2_width, int log2_height) {
    const uint32_t bits = bits_of(format);

    /* Nothing is kept without data, a known format, and sides from 1 to 1024. */
    if (data == 0 || bits == 0 || log2_width < 0 || log2_width > 10 || log2_height < 0
        || log2_height > 10) {
        return;
    }

    const uint32_t pixels = (1u << log2_width) << log2_height;

    openrac_game_image_keep((gaddr)data, pixels * bits / 8u);
}

/* Keeps the image the boot program's SendImage is given, then sends it as the game does. */
void func_00397D60(int data, int address, int format, int log2_width, int log2_height, int now) {
    keep_sent_image(data, format, log2_width, log2_height);
    func_00397D60__game(data, address, format, log2_width, log2_height, now);
}

/* Keeps the image frontbin's SendImage is given, then sends it as the game does. */
void func_00397980__frontbin(
    int data, int address, int format, int log2_width, int log2_height, int now
) {
    keep_sent_image(data, format, log2_width, log2_height);
    func_00397980__frontbin__game(data, address, format, log2_width, log2_height, now);
}

/* Keeps the image the levels' SendImage is given, then sends it as the game does. */
int func_L01_004215C0(int data, int address, int format, int log2_width, int log2_height, int now) {
    keep_sent_image(data, format, log2_width, log2_height);
    return func_L01_004215C0__game(data, address, format, log2_width, log2_height, now);
}

/* The multiplayer executable's copies of SendImage: its core's (0x00285660), level 39's
 * (0x0059D6B0) and each map's (mp/maps.py CARRIED_HUD), func_00397D60's instructions, each called
 * only by its program's HUD bank's group upload (the core's 0x002849D8, level 39's 0x0059C088, the
 * maps' copies), which sends group 0 from a buffer it reuses as the boot program's does (seen in
 * game code). */
int mp_func_00285660__game(
    int data, int address, int format, int log2_width, int log2_height, int now
);
int mp_func_L39_0059D6B0__game(
    int data, int address, int format, int log2_width, int log2_height, int now
);

/* Keeps the image the multiplayer core's SendImage is given, then sends it as the game does. */
int mp_func_00285660(int data, int address, int format, int log2_width, int log2_height, int now) {
    keep_sent_image(data, format, log2_width, log2_height);
    return mp_func_00285660__game(data, address, format, log2_width, log2_height, now);
}

/* Keeps the image level 39's SendImage is given, then sends it as the game does. */
int mp_func_L39_0059D6B0(
    int data, int address, int format, int log2_width, int log2_height, int now
) {
    keep_sent_image(data, format, log2_width, log2_height);
    return mp_func_L39_0059D6B0__game(data, address, format, log2_width, log2_height, now);
}

#define MP_MAP_HUD(                                                                                \
    m, sprite, gradient, tex0, send_image, picture, screens, element, kills, leavers               \
)                                                                                                  \
    int mp_func_L##m##_##send_image##__game(                                                       \
        int data, int address, int format, int log2_width, int log2_height, int now                \
    );                                                                                             \
    int mp_func_L##m##_##send_image(                                                               \
        int data, int address, int format, int log2_width, int log2_height, int now                \
    ) {                                                                                            \
        keep_sent_image(data, format, log2_width, log2_height);                                    \
        return mp_func_L##m##_##send_image##__game(                                                \
            data, address, format, log2_width, log2_height, now                                    \
        );                                                                                         \
    }
#include "mp_maps.h"

/*
 * Texture handles back to images (rac3_texture_image). The getters, per program copy (rac3-decomp
 * src/boot_elf/text/render/get_texture_tex0.c, 396E18.c; IDENTIFIED.tsv):
 *
 * - HudTextureTex0 (0x00396E18, frontbin's 0x00396A38, the levels' func_L01_00420080): HUD texture n
 *   of the HUD bank (rac3_hud_image). Its handle holds the image entry's and the palette entry's
 *   stored places (the u16 at +4 of each), which the reverse lookup matches.
 * - EffectTex0 (0x00389978, frontbin's 0x00389598, the levels' func_L01_00404040): effect texture n
 *   of the scene's table (0x00226000, Veldin's 0x001E7C80: 16 bytes each, +8 the pixels' and +0xA
 *   the palette's offsets in 64-byte units from the word at 0x001D9C04 (Veldin's 0x001DF984), +0xC
 *   and +0xD the log2 width and height, +0xE the format: 0x13 8-bit indices with a 256-colour
 *   palette in the stored order, 0x14 4-bit with 16 colours), the count at 0x001D9C00. Its negative
 *   numbers are the frame buffer's, no image.
 * - PictureTex0 (0x0039B088, frontbin's 0x0039ACA8, the levels' func_L01_0042D898): a picture by its
 *   header (+8 width, +0xC height, +0x20 the 256-colour palette, +0x420 the 8-bit pixels). The
 *   multiplayer executable's are its core's 0x00287A18, level 39's 0x005A4ED8 and the maps' copies.
 *
 * A handle is a new allocation each pass (the getters' allocator starts again at 0x00389620), so the
 * last image kept for a handle is the one it names now. Kept by the handle's fields that place and
 * size it (its low 34 bits but for the row width and its palette's place): what the draw routines
 * are given back.
 */
#define HANDLE_KEY_MASK (0x3FFFull | (0x3Full << 20) | (0xFFull << 26) | (0x3FFFull << 37))
#define HANDLE_LOW_MASK (0x3FFFull | (0x3Full << 20) | (0x3Full << 26))
#define KEPT_HANDLES 512

/* The images kept against handles, the oldest overwritten first when all KEPT_HANDLES are used. */
static struct {
    /* The handle's fields that place and size the image (HANDLE_KEY_MASK); 0 for a free slot. */
    unsigned long long key;
    /* The image the getter named for the handle. */
    openrac_game_ui_image image;
    /* 1 when EffectTex0 handed the handle out (rac3_effect_image). */
    int effect;
} s_handles[KEPT_HANDLES];

/* The slot the next new handle goes into, round the table. */
static int s_next_handle;

/* Keeps `image` against `handle`, over what was kept for it before, or in the next slot. `effect`
 * is 1 for EffectTex0's. */
static void keep_handle(unsigned long long handle, const openrac_game_ui_image* image, int effect) {
    const unsigned long long key = handle & HANDLE_KEY_MASK;

    /* A handle with none of the key's fields set names no image. */
    if (key == 0) {
        return;
    }

    /* A handle kept before takes the new image: the last one kept is what it names now. */
    for (int i = 0; i < KEPT_HANDLES; ++i) {
        /* The slot kept for the same handle. */
        if (s_handles[i].key == key) {
            s_handles[i].image = *image;
            s_handles[i].effect = effect;
            return;
        }
    }

    s_handles[s_next_handle].key = key;
    s_handles[s_next_handle].image = *image;
    s_handles[s_next_handle].effect = effect;
    s_next_handle = (s_next_handle + 1) % KEPT_HANDLES;
}

/* The HUD bank's entry whose stored places are the handle's (the image's at its +4, the palette's
 * at its +4): the bank's header (8 bytes before `tables`) counts its palettes at +0x24 and its images
 * at +0x44. */
static int hud_image_of(unsigned long long handle, gaddr tables, openrac_game_ui_image* out) {
    /* With no bank given there is nothing to look in. */
    if (tables == 0) {
        return 0;
    }

    const gaddr header = GREF(gaddr, tables - 8u);
    const gaddr images = GREF(gaddr, tables + 4u);
    const gaddr palettes = GREF(gaddr, tables + 8u);

    /* A bank not loaded yet has no header or tables. */
    if (header == 0 || images == 0 || palettes == 0) {
        return 0;
    }

    const unsigned image_count = GREF(uint16_t, header + 0x44u);
    const unsigned palette_count = GREF(uint16_t, header + 0x24u);
    const unsigned tbp = (unsigned)(handle & 0x3FFFu);
    const unsigned cbp = (unsigned)((handle >> 37) & 0x3FFFu);

    const int cut = (handle >> 32) == 0; /* cut to its low word: no palette's place */
    gaddr image = 0;

    /* The image entry stored at the handle's TBP; 4096 caps a junk count. */
    for (unsigned i = 0; i < image_count && i < 4096u; ++i) {
        const gaddr e = images + 8u * i;

        /* An entry stored at the handle's TBP; place 0 is no stored place. */
        if (GREF(uint16_t, e + 4u) == tbp && tbp != 0) {
            image = e;
            break;
        }
    }

    gaddr palette = 0;

    /* Then the palette entry at the handle's CBP, which a handle cut to its low word has lost. */
    for (unsigned i = 0; image != 0 && !cut && i < palette_count && i < 4096u; ++i) {
        const gaddr e = palettes + 8u * i;

        /* A palette stored at the handle's CBP. */
        if (GREF(uint16_t, e + 4u) == cbp) {
            palette = e;
            break;
        }
    }

    /* Both entries are needed to name an image. */
    if (image == 0 || palette == 0) {
        return 0;
    }

    const unsigned log2_width = GREF(uint8_t, image + 6u);
    const unsigned log2_height = GREF(uint8_t, image + 7u);

    /* An entry with no data, or sides past the GS's 1024, names no image. */
    if (GREF(gaddr, image) == 0 || GREF(gaddr, palette) == 0 || log2_width > 10
        || log2_height > 10) {
        return 0;
    }

    out->pixels = GREF(gaddr, image);
    out->palette = GREF(gaddr, palette);
    out->width = (uint16_t)(1u << log2_width);
    out->height = (uint16_t)(1u << log2_height);
    out->bits = 8;
    out->swizzled = 1;
    out->reserved[0] = out->reserved[1] = 0;

    return 1;
}

/* The pause menu's map (func_L01_0042D9C0): its pixels, the place it was sent to (0 before the first
 * one) and its log2 sides. */
static struct {
    gaddr pixels;
    unsigned tbp;
    unsigned log2_width;
    unsigned log2_height;
} s_map;

/* The map's picture by its handle: the pixels the map page sent, the palette the HUD bank's at the
 * handle's CBP. */
static int map_image_of(unsigned long long handle, gaddr tables, openrac_game_ui_image* out) {
    /* Only the map's own place and sides name it. */
    if (tables == 0 || s_map.tbp == 0 || (handle & 0x3FFFu) != s_map.tbp
        || ((handle >> 26) & 0xFu) != s_map.log2_width
        || ((handle >> 30) & 0xFu) != s_map.log2_height) {
        return 0;
    }

    const gaddr header = GREF(gaddr, tables - 8u);
    const gaddr palettes = GREF(gaddr, tables + 8u);

    /* A bank not loaded yet has no palettes. */
    if (header == 0 || palettes == 0) {
        return 0;
    }

    const unsigned count = GREF(uint16_t, header + 0x24u);
    const unsigned cbp = (unsigned)((handle >> 37) & 0x3FFFu);

    /* The bank's palette stored at the handle's CBP; 4096 caps a junk count. */
    for (unsigned i = 0; i < count && i < 4096u; ++i) {
        const gaddr e = palettes + 8u * i;

        /* The first one stored there, with data. */
        if (GREF(uint16_t, e + 4u) == cbp && GREF(gaddr, e) != 0) {
            out->pixels = s_map.pixels;
            out->palette = GREF(gaddr, e);
            out->width = (uint16_t)(1u << s_map.log2_width);
            out->height = (uint16_t)(1u << s_map.log2_height);
            out->bits = 8;
            out->swizzled = 1;
            out->reserved[0] = out->reserved[1] = 0;

            return 1;
        }
    }

    return 0;
}

/* Effect texture n of the table at `table`, its count and base at `count` and `count + 4`. */
static int effect_image(gaddr table, gaddr count, int n, openrac_game_ui_image* out) {
    const int32_t entries = GREF(int32_t, count);

    /* A number past the table's count (when it has one) or past 4095 names no texture. */
    if (n < 0 || (entries > 0 && n >= entries) || n > 4095) {
        return 0;
    }

    const gaddr e = table + 16u * (gaddr)n;
    const gaddr base = GREF(gaddr, count + 4u);
    const unsigned log2_width = GREF(uint8_t, e + 0xCu);
    const unsigned log2_height = GREF(uint8_t, e + 0xDu);
    const int format = GREF(int16_t, e + 0xEu);

    /* Only formats 0x13 and 0x14 are effect textures; a base of 0 means no table is loaded. */
    if (base == 0 || log2_width > 10 || log2_height > 10 || (format != 0x13 && format != 0x14)) {
        return 0;
    }

    out->pixels = base + 64u * (gaddr)GREF(uint16_t, e + 8u);
    out->palette = base + 64u * (gaddr)GREF(uint16_t, e + 0xAu);
    out->width = (uint16_t)(1u << log2_width);
    out->height = (uint16_t)(1u << log2_height);
    out->bits = format == 0x14 ? 4 : 8;
    out->swizzled = format == 0x14 ? 0 : 1;
    out->reserved[0] = out->reserved[1] = 0;

    return 1;
}

/* The multiplayer menus' and maps' effect textures, level 39's relocated to the program loaded. */
#define MP_EFFECTS OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0025DDC0u))
#define MP_EFFECT_COUNT OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024BA00u))

/* The effect texture whose handle the running multiplayer program's table keeps: its getters
 * (func_L39_00589890 and the maps' copies) are not wrapped. */
static int mp_effect_image_of(unsigned long long handle, openrac_game_ui_image* out) {
    /* The other programs' getters are wrapped. */
    if (rac3_exec_program() != RAC3_EXEC_MULTIPLAYER) {
        return 0;
    }

    const gaddr table = MP_EFFECTS;
    const int32_t entries = GREF(int32_t, MP_EFFECT_COUNT);

    /* The entry that handed the handle out. */
    for (int n = 0; handle != 0 && n < entries && n < 4096; ++n) {
        /* Its handle is its first word. */
        if (GREF(unsigned long long, table + 16u * (gaddr)n) == handle) {
            return effect_image(table, MP_EFFECT_COUNT, n, out);
        }
    }

    return 0;
}

int rac3_texture_image(unsigned long long handle, gaddr hud_tables, openrac_game_ui_image* out) {
    const unsigned long long key = handle & HANDLE_KEY_MASK;

    /* A handle the getters kept is found by its key before the HUD bank is searched. */
    if (key != 0) {
        /* The exact key first. */
        for (int i = 0; i < KEPT_HANDLES; ++i) {
            /* The slot kept for the same handle. */
            if (s_handles[i].key == key) {
                *out = s_handles[i].image;
                return 1;
            }
        }

        /* A handle with no high word was cut by a caller declared 32-bit. */
        if ((handle >> 32) == 0) {
            /* Cut to its low word: matched by that, when one image alone has it. */
            int found = -1;

            /* Look for one kept handle alone with the same low fields. */
            for (int i = 0; i < KEPT_HANDLES; ++i) {
                /* A kept handle whose low fields are the cut handle's. */
                if (s_handles[i].key != 0
                    && (s_handles[i].key & HANDLE_LOW_MASK) == (key & HANDLE_LOW_MASK)) {
                    /* A second match leaves the low word ambiguous, so neither image is used. */
                    if (found >= 0) {
                        found = -2;
                        break;
                    }

                    found = i;
                }
            }

            /* One match alone names the image. */
            if (found >= 0) {
                *out = s_handles[found].image;
                return 1;
            }
        }
    }

    return hud_image_of(handle, hud_tables, out) || map_image_of(handle, hud_tables, out)
           || mp_effect_image_of(handle, out);
}

int rac3_effect_image(unsigned long long handle, openrac_game_ui_image* out) {
    const unsigned long long key = handle & HANDLE_KEY_MASK;

    /* The slot kept for the handle, if any. */
    for (int i = 0; key != 0 && i < KEPT_HANDLES; ++i) {
        /* The slot kept for the same handle. */
        if (s_handles[i].key == key) {
            /* Another getter handed the handle out last, so it names no effect image. */
            if (!s_handles[i].effect) {
                return 0;
            }

            *out = s_handles[i].image;
            return 1;
        }
    }

    return 0;
}

int rac3_strip_image(uint64_t handle, openrac_game_ui_image* out) {
    /* The game's copy of the frame: the window's own picture. */
    if (openrac_effect_frame_copy(handle)) {
        return OPENRAC_STRIP_PICTURE;
    }

    return rac3_effect_image(handle, out) ? OPENRAC_STRIP_IMAGE : OPENRAC_STRIP_NO_IMAGE;
}

/* A picture by its header, its sides powers of two (as the getter's sizes are). */
static int picture_image(gaddr header, openrac_game_ui_image* out) {
    /* A header outside the 32 MiB of guest memory is not a picture. */
    if (header == 0 || header >= 0x02000000u) {
        return 0;
    }

    const uint32_t width = GREF(uint32_t, header + 8u);
    const uint32_t height = GREF(uint32_t, header + 0xCu);

    /* A picture's sides are powers of two up to 1024, as the getter's sizes are. */
    if (width == 0 || height == 0 || width > 1024 || height > 1024 || (width & (width - 1)) != 0
        || (height & (height - 1)) != 0) {
        return 0;
    }

    out->pixels = header + 0x420u;
    out->palette = header + 0x20u;
    out->width = (uint16_t)width;
    out->height = (uint16_t)height;
    out->bits = 8;
    out->swizzled = 1;
    out->reserved[0] = out->reserved[1] = 0;

    return 1;
}

/* Keeps HUD texture `n` of the bank at `tables` against `handle`, when the bank names one. */
static void keep_hud(unsigned long long handle, gaddr tables, int n) {
    openrac_game_ui_image image;

    /* Only a texture the bank names is kept. */
    if (rac3_hud_image(tables, n, &image)) {
        keep_handle(handle, &image, 0);
    }
}

/* A handle EffectTex0 gives for no image (the frame buffer's numbers) is a new allocation too: an
 * effect image kept for the same fields before is not what it names now (rac3_effect_image). */
static void forget_effect(unsigned long long handle) {
    const unsigned long long key = handle & HANDLE_KEY_MASK;

    /* Every slot kept for the handle loses its effect mark. */
    for (int i = 0; key != 0 && i < KEPT_HANDLES; ++i) {
        /* The slot kept for the same handle. */
        if (s_handles[i].key == key) {
            s_handles[i].effect = 0;
        }
    }
}

/* Keeps effect texture `n` against `handle`, or clears the handle's effect mark when it names none.
 */
static void keep_effect(unsigned long long handle, gaddr table, gaddr count, int n) {
    openrac_game_ui_image image;

    /* A real effect texture is kept; a frame buffer number clears what the handle named before. */
    if (effect_image(table, count, n, &image)) {
        keep_handle(handle, &image, 1);
    } else {
        forget_effect(handle);
    }
}

/* Keeps the picture at `header` against `handle`, when it reads as one. */
static void keep_picture(unsigned long long handle, gaddr header) {
    openrac_game_ui_image image;

    /* Only a header that reads as a picture is kept. */
    if (picture_image(header, &image)) {
        keep_handle(handle, &image, 0);
    }
}

/* The getters' tables: the boot program's, which frontbin shares, and the levels' at Veldin's
 * places. */
#define BOOT_HUD_TABLES RAC3_ADDR(0x001D9EA8u)
#define BOOT_EFFECTS RAC3_ADDR(0x00226000u)
#define BOOT_EFFECT_COUNT RAC3_ADDR(0x001D9C00u)
#define LEVEL_HUD_TABLES OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DFD20u))
#define LEVEL_EFFECTS OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E7C80u))
#define LEVEL_EFFECT_COUNT OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DF980u))

/* The multiplayer maps', at level 39's places (seen in game code: its GetEffectTex
 * func_L39_00589890 forms them where Veldin's 0x00404040 forms the levels'). */
#define MAP_EFFECTS OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0025DDC0u))
#define MAP_EFFECT_COUNT OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024BA00u))

int rac3_effect_image_of_map(int n, openrac_game_ui_image* out) {
    return effect_image(MAP_EFFECTS, MAP_EFFECT_COUNT, n, out);
}

/* Each multiplayer map's EffectTex0: the image kept against its handle, as the levels' below. */
#define MP_MAP_DRAW(m, frame, effect_tex0, ...)                                                    \
    long long mp_func_L##m##_##effect_tex0##__game(int n);                                         \
    long long mp_func_L##m##_##effect_tex0(int n) {                                                \
        const long long handle = mp_func_L##m##_##effect_tex0##__game(n);                          \
        keep_effect((unsigned long long)handle, MAP_EFFECTS, MAP_EFFECT_COUNT, n);                 \
        return handle;                                                                             \
    }
#include "mp_maps.h"

/* The game's own getters, which the wrappers below run before keeping what they named. */
unsigned long long func_00396E18__game(int n);
unsigned long long func_00396A38__frontbin__game(int n);
unsigned long long func_L01_00420080__game(int n);
long long func_00389978__game(int n);
long long func_00389598__frontbin__game(int n);
long long func_L01_00404040__game(int n);
unsigned long long func_0039B088__game(int header);
long long func_0039ACA8__frontbin__game(gaddr header);
unsigned long long func_L01_0042D898__game(int header);

/* Returns HudTextureTex0's handle for HUD texture `n` and keeps its image: the boot program's copy.
 */
unsigned long long func_00396E18(int n) {
    const unsigned long long handle = func_00396E18__game(n);
    keep_hud(handle, BOOT_HUD_TABLES, n);
    return handle;
}

/* Returns HudTextureTex0's handle for HUD texture `n` and keeps its image: frontbin's copy. */
unsigned long long func_00396A38__frontbin(int n) {
    const unsigned long long handle = func_00396A38__frontbin__game(n);
    keep_hud(handle, BOOT_HUD_TABLES, n);
    return handle;
}

/* Returns HudTextureTex0's handle for HUD texture `n` and keeps its image: the levels' copy. */
unsigned long long func_L01_00420080(int n) {
    const unsigned long long handle = func_L01_00420080__game(n);
    keep_hud(handle, LEVEL_HUD_TABLES, n);
    return handle;
}

/* Returns EffectTex0's handle for effect texture `n` and keeps its image: the boot program's copy.
 */
long long func_00389978(int n) {
    const long long handle = func_00389978__game(n);
    keep_effect((unsigned long long)handle, BOOT_EFFECTS, BOOT_EFFECT_COUNT, n);
    return handle;
}

/* Returns EffectTex0's handle for effect texture `n` and keeps its image: frontbin's copy. */
long long func_00389598__frontbin(int n) {
    const long long handle = func_00389598__frontbin__game(n);
    keep_effect((unsigned long long)handle, BOOT_EFFECTS, BOOT_EFFECT_COUNT, n);
    return handle;
}

/* Returns EffectTex0's handle for effect texture `n` and keeps its image: the levels' copy. */
long long func_L01_00404040(int n) {
    const long long handle = func_L01_00404040__game(n);
    keep_effect((unsigned long long)handle, LEVEL_EFFECTS, LEVEL_EFFECT_COUNT, n);
    return handle;
}

/* Returns PictureTex0's handle for the picture at `header` and keeps it: the boot program's copy.
 */
unsigned long long func_0039B088(int header) {
    const unsigned long long handle = func_0039B088__game(header);
    keep_picture(handle, (gaddr)header);
    return handle;
}

/* Returns PictureTex0's handle for the picture at `header` and keeps it: frontbin's copy. */
long long func_0039ACA8__frontbin(gaddr header) {
    const long long handle = func_0039ACA8__frontbin__game(header);
    keep_picture((unsigned long long)handle, header);
    return handle;
}

/* Returns PictureTex0's handle for the picture at `header` and keeps it: the levels' copy. */
unsigned long long func_L01_0042D898(int header) {
    const unsigned long long handle = func_L01_0042D898__game(header);
    keep_picture(handle, (gaddr)header);
    return handle;
}

/* The multiplayer executable's copies: its core's, level 39's and each map's. */
long long mp_func_00287A18__game(gaddr header);
unsigned long long mp_func_L39_005A4ED8__game(int header);

/* Returns PictureTex0's handle for the picture at `header` and keeps it: the core's copy. */
long long mp_func_00287A18(gaddr header) {
    const long long handle = mp_func_00287A18__game(header);
    keep_picture((unsigned long long)handle, header);
    return handle;
}

/* The same for the copy `name`: the menus' (their backdrop and the maps' pictures) and the maps'. */
#define MP_PICTURE(name)                                                                           \
    unsigned long long name(int header) {                                                          \
        const unsigned long long handle = name##__game(header);                                    \
        keep_picture(handle, (gaddr)header);                                                       \
        return handle;                                                                             \
    }
MP_PICTURE(mp_func_L39_005A4ED8)

#define MP_MAP_HUD(                                                                                \
    m, sprite, gradient, tex0, send_image, picture, screens, element, kills, leavers               \
)                                                                                                  \
    unsigned long long mp_func_L##m##_##picture##__game(int header);                               \
    MP_PICTURE(mp_func_L##m##_##picture)
#include "mp_maps.h"

/* The game's own, which the two wrappers below run. */
unsigned long long func_L01_0042D9C0__game(
    int log2_width,
    int log2_height,
    unsigned int palette,
    unsigned int pixels,
    int palette_place,
    int place
);
void func_L01_0041C170__game(int kind, gaddr to, gaddr work);

/* Lists one of the map page's images for sending and returns its handle: the page's three 128 x 128
 * textures, kept against it, and the map, listed with its pixels for a palette (it is drawn with one
 * of the HUD bank's, by a handle the page makes itself). */
unsigned long long func_L01_0042D9C0(
    int log2_width,
    int log2_height,
    unsigned int palette,
    unsigned int pixels,
    int palette_place,
    int place
) {
    const unsigned long long handle =
        func_L01_0042D9C0__game(log2_width, log2_height, palette, pixels, palette_place, place);

    /* Sides past the GS's 1024 or no pixels name no image. */
    if (pixels == 0 || log2_width < 0 || log2_width > 10 || log2_height < 0 || log2_height > 10) {
        return handle;
    }

    /* The map has no palette of its own. */
    if (palette == pixels) {
        s_map.pixels = pixels;
        s_map.tbp = ((unsigned)place >> 8) & 0x3FFFu;
        s_map.log2_width = (unsigned)log2_width;
        s_map.log2_height = (unsigned)log2_height;
        return handle;
    }

    const openrac_game_ui_image image = {
        .pixels = pixels,
        .palette = palette,
        .width = (uint16_t)(1u << log2_width),
        .height = (uint16_t)(1u << log2_height),
        .bits = 8,
        .swizzled = 1,
    };

    keep_handle(handle, &image, 0);

    return handle;
}

/* Keeps group `n` of the bank at `tables` as it is in memory now, when it is loaded. */
static void keep_group(gaddr tables, unsigned n) {
    const gaddr header = GREF(gaddr, tables - 8u);
    const gaddr images = GREF(gaddr, tables + 4u);

    /* The header holds where each group is loaded at +0x74 (0 for not) and its images' end at
     * +0x34. */
    if (header == 0 || images == 0 || GREF(gaddr, header + 0x74u + 4u * n) == 0) {
        return;
    }

    const int32_t end = GREF(int32_t, header + 0x34u + 4u * n);

    /* Each image of the group, one byte a pixel; 4096 caps a junk count. */
    for (int32_t i = n != 0 ? GREF(int32_t, header + 0x30u + 4u * n) : 0; i < end && i < 4096;
         ++i) {
        const gaddr e = images + 8u * (gaddr)i;

        keep_sent_image((int)GREF(gaddr, e), 0x13, GREF(uint8_t, e + 6u), GREF(uint8_t, e + 7u));
    }
}

/* Unpacks the HUD bank's groups for a menu (all but group 1, which stays loaded) and keeps them. */
void func_L01_0041C170(int kind, gaddr to, gaddr work) {
    func_L01_0041C170__game(kind, to, work);
    keep_group(LEVEL_HUD_TABLES, 0);

    /* Groups 2 to 4, those the menu loaded. */
    for (unsigned n = 2; n <= 4; ++n) {
        keep_group(LEVEL_HUD_TABLES, n);
    }
}

void rac3_texture_keep_font(unsigned long long handle, const openrac_game_ui_image* image) {
    keep_handle(handle, image, 0);
}

void rac3_textures_forget(void) {
    memset(s_handles, 0, sizeof s_handles);
    s_next_handle = 0;
    memset(&s_map, 0, sizeof s_map);
    openrac_game_images_forget();
}
