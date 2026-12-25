/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The lobby's own pictures for the online front end: each map's photo and plan and the art of the
 * menu's commands, read from the player's disc when a screen first shows one.
 *
 * The program's table of contents places them (seen in game code: func_L39_0069A540 and its
 * callers): the sector they start at, then for each its first sector and how many it has. A picture
 * is a header of 32 bytes, 256 colours and a byte for each pixel.
 *
 * LOADING's weapon symbols are textures of the lobby's level instead, in its own table (seen in
 * game code: func_L39_00589890). They are copied when first shown, since the map is read over them
 * while LOADING stands. */
#include <rac3_version.h>
#include <string.h>

#include "mp_front.h"
#include "mp_map_store.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/mp_front.h"

/* The multiplayer program's table of contents, and the pictures' part of it. */
#define TABLE_OF_CONTENTS RAC3_MADDR(0x001F0A00u)
#define PICTURES_START 0x4954u
#define PICTURES_ENTRIES 0x4958u
#define PICTURES 0x4A
#define SECTOR 2048u

/* The lobby level's textures: their table, and the data its places count from. */
#define TEXTURES OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0025DDC0u))
#define TEXTURE_DATA OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024BA04u))
#define TEXTURE_UNIT 64u
#define TEXTURE_COUNT 0x80

typedef struct lobby_texture {
    uint64_t tex0;
    uint16_t image; /* both in TEXTURE_UNIT bytes */
    uint16_t palette;
    uint8_t width; /* both as powers of two */
    uint8_t height;
    int16_t format;
} lobby_texture;

#define HEADER_BYTES 0x20u
#define PALETTE_BYTES 0x400u
#define PIXELS_AT (HEADER_BYTES + PALETTE_BYTES)
/* 8 bits a pixel, by the header's format word. */
#define FORMAT_256_COLOURS 0x13u
/* The largest is a map's plan. */
#define SIDE_MOST_LOG 8u
#define SIDE_MOST (1u << SIDE_MOST_LOG)
#define PICTURE_BYTES (PALETTE_BYTES + SIDE_MOST * SIDE_MOST)
#define FILE_BYTES ((PIXELS_AT + SIDE_MOST * SIDE_MOST + SECTOR - 1u) / SECTOR * SECTOR)

/* What is held at once: no screen shows more pictures, or more of the lobby's textures. The one
 * shown longest ago makes room for the next. */
#define HELD_PICTURES 9
#define HELD_TEXTURES 8
#define HELD (HELD_PICTURES + HELD_TEXTURES)
#define TEXTURE_SIDE_MOST_LOG 6u
#define TEXTURE_BYTES (PALETTE_BYTES + (1u << 2u * TEXTURE_SIDE_MOST_LOG))
#define HELD_BYTES (HELD_PICTURES * PICTURE_BYTES + HELD_TEXTURES * TEXTURE_BYTES)
/* The frame's own texture comes after them (rac3_front_keep_image). */
#define KEPT_SIDE_MOST 128u
#define KEPT_BYTES (PALETTE_BYTES + KEPT_SIDE_MOST * KEPT_SIDE_MOST)

typedef struct held_picture {
    openrac_game_ui_image image;
    int id;        /* 0 for none */
    uint32_t used; /* when it was shown last */
} held_picture;

static held_picture g_held[HELD];
static uint32_t g_clock;
/* The pictures the disc could not give: not asked for again until the program changes. */
static uint8_t g_missing[PICTURES + 1];
static uint8_t g_missing_texture[TEXTURE_COUNT];
/* The room's own map whose pictures are held (rac3_map_store_serial). */
static uint32_t g_own_map;

/* Reads picture `id` into `out`, its bytes to `at`. Returns 0 when the disc does not have it. */
static int read_picture(int id, uint32_t at, openrac_game_ui_image* out) {
    static uint8_t file[FILE_BYTES];
    const gaddr entry = TABLE_OF_CONTENTS + PICTURES_ENTRIES + 8u * (gaddr)(id - 1);
    const uint32_t start = GREF(uint32_t, TABLE_OF_CONTENTS + PICTURES_START);
    const uint32_t sector = GREF(uint32_t, entry);
    const uint32_t bytes = GREF(uint32_t, entry + 4u) * SECTOR;
    uint32_t width;
    uint32_t height;
    uint32_t format;

    if (bytes < PIXELS_AT || bytes > sizeof file
        || !openrac_disc_read((uint64_t)(start + sector) * SECTOR, file, bytes)) {
        return 0;
    }

    memcpy(&width, file + 8, 4);
    memcpy(&height, file + 12, 4);
    memcpy(&format, file + 16, 4);

    if (memcmp(file, "2FIP", 4) != 0 || format != FORMAT_256_COLOURS || width == 0 || height == 0
        || width > SIDE_MOST || height > SIDE_MOST || width * height > bytes - PIXELS_AT) {
        return 0;
    }

    /* Each part by itself: the 2D layer finds an image's bytes by the address they start at. */
    openrac_front_hand_over(at, file + HEADER_BYTES, PALETTE_BYTES);
    openrac_front_hand_over(at + PALETTE_BYTES, file + PIXELS_AT, width * height);
    memset(out, 0, sizeof *out);
    out->palette = at;
    out->pixels = at + PALETTE_BYTES;
    out->width = (uint16_t)width;
    out->height = (uint16_t)height;
    out->bits = 8;
    out->swizzled = 1;

    return 1;
}

/* Copies texture `index` of the lobby's level into `out`, its bytes to `at`. Returns 0 when the
 * lobby is not loaded. */
static int read_texture(int index, uint32_t at, openrac_game_ui_image* out) {
    const gaddr data = GREF(gaddr, TEXTURE_DATA);
    lobby_texture entry;

    if (openrac_game_loaded_overlay() != 39 || data == 0) {
        return 0;
    }

    memcpy(&entry, G(TEXTURES + (gaddr)index * sizeof entry), sizeof entry);

    if (entry.format != FORMAT_256_COLOURS || entry.width > TEXTURE_SIDE_MOST_LOG
        || entry.height > TEXTURE_SIDE_MOST_LOG) {
        return 0;
    }

    openrac_front_hand_over(at, G(data + entry.palette * TEXTURE_UNIT), PALETTE_BYTES);
    openrac_front_hand_over(
        at + PALETTE_BYTES, G(data + entry.image * TEXTURE_UNIT), 1u << (entry.width + entry.height)
    );
    memset(out, 0, sizeof *out);
    out->palette = at;
    out->pixels = at + PALETTE_BYTES;
    out->width = (uint16_t)(1u << entry.width);
    out->height = (uint16_t)(1u << entry.height);
    out->bits = 8;
    out->swizzled = 1;

    return 1;
}

/* Where a picture that could not be read is remembered. */
static uint8_t* missing(int id) {
    return id >= RAC3_FRONT_TEXTURE ? &g_missing_texture[id - RAC3_FRONT_TEXTURE] : &g_missing[id];
}

/* Reads the photo or the plan of the room's own map into `out`, its bytes to `at`. Returns 0 while the
 * map is not here, or has none. */
static int read_own(int plan, uint32_t at, openrac_game_ui_image* out) {
    static uint8_t picture[PICTURE_BYTES];
    const uint32_t width = 256;
    const uint32_t height = plan ? 256 : 128;

    if (!rac3_map_store_picture(plan, picture)) {
        return 0;
    }

    openrac_front_hand_over(at, picture, PALETTE_BYTES);
    openrac_front_hand_over(at + PALETTE_BYTES, picture + PALETTE_BYTES, width * height);
    memset(out, 0, sizeof *out);
    out->palette = at;
    out->pixels = at + PALETTE_BYTES;
    out->width = (uint16_t)width;
    out->height = (uint16_t)height;
    out->bits = 8;

    return 1;
}

/* Returns whether picture `id` is the room's own map's. Those of the last map are let go. */
static int is_own(int id) {
    const uint32_t map = rac3_map_store_serial();

    if (id != RAC3_FRONT_CUSTOM_PHOTO && id != RAC3_FRONT_CUSTOM_PLAN) {
        return 0;
    }

    for (int n = 0; g_own_map != map && n < HELD_PICTURES; n++) {
        if (g_held[n].id == RAC3_FRONT_CUSTOM_PHOTO || g_held[n].id == RAC3_FRONT_CUSTOM_PLAN) {
            memset(&g_held[n], 0, sizeof g_held[n]);
        }
    }

    g_own_map = map;

    return 1;
}

int rac3_front_picture(int id, openrac_game_ui_image* out) {
    uint32_t room;
    uint32_t at = openrac_front_image_room(&room);
    const int texture = id - RAC3_FRONT_TEXTURE;
    const int is_texture = texture >= 0 && texture < TEXTURE_COUNT;
    const int own = is_own(id);
    const int first = is_texture ? HELD_PICTURES : 0;
    const int end = is_texture ? HELD : HELD_PICTURES;
    held_picture* free_place = &g_held[first];

    if (id < 1 || (id > PICTURES && !is_texture && !own) || room < HELD_BYTES + KEPT_BYTES) {
        return 0;
    }

    g_clock++;

    for (int n = first; n < end; n++) {
        held_picture* held = &g_held[n];

        if (held->id == id) {
            held->used = g_clock;
            *out = held->image;
            return 1;
        }

        if (held->used < free_place->used) {
            free_place = held;
        }
    }

    /* The own map's come when it is ready, so one that is not there is asked for again. */
    if (!own && *missing(id)) {
        return 0;
    }

    const uint32_t place = (uint32_t)(free_place - g_held);
    openrac_game_ui_image image;

    at += is_texture ? HELD_PICTURES * PICTURE_BYTES + (place - HELD_PICTURES) * TEXTURE_BYTES
                     : place * PICTURE_BYTES;

    if (own) {
        if (!read_own(id == RAC3_FRONT_CUSTOM_PLAN, at, &image)) {
            return 0;
        }
    } else if (!(is_texture ? read_texture(texture, at, &image) : read_picture(id, at, &image))) {
        *missing(id) = 1;
        return 0;
    }

    *free_place = (held_picture){image, id, g_clock};
    *out = image;

    return 1;
}

int rac3_front_keep_image(const openrac_game_ui_image* from, openrac_game_ui_image* out) {
    uint32_t room;
    const uint32_t at = openrac_front_image_room(&room) + HELD_BYTES;
    const uint32_t bytes = (uint32_t)from->width * from->height;

    if (from->bits != 8 || bytes > KEPT_BYTES - PALETTE_BYTES || room < HELD_BYTES + KEPT_BYTES) {
        return 0;
    }

    openrac_front_hand_over(at, G(from->palette), PALETTE_BYTES);
    openrac_front_hand_over(at + PALETTE_BYTES, G(from->pixels), bytes);
    *out = *from;
    out->palette = at;
    out->pixels = at + PALETTE_BYTES;

    return 1;
}

void rac3_front_pictures_reset(void) {
    memset(g_held, 0, sizeof g_held);
    memset(g_missing, 0, sizeof g_missing);
    memset(g_missing_texture, 0, sizeof g_missing_texture);
    g_clock = 0;
}
