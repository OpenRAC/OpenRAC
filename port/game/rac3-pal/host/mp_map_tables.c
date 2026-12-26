/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The addresses of mp_map_tables.h, one row a map for each disc. */
#include "mp_map_tables.h"

#include <stddef.h>
#include <stdint.h>

#include "openrac/game_host.h"
#include "rac3_version.h"

#ifdef RAC3_PAL
/* map, unit table, guber used lists, vehicle table, vehicle count: PAL, one row a map, written by
 * the harness' probe_addrs.py from each map's own copy of the functions named above. */
/* clang-format off */
static const struct mp_map_tables map_tables[] = {
    {40, 0x0033F2E0u, 0x00249350u, 0x0033BE40u, 0x002461F8u},
    {41, 0x0033F420u, 0x00249550u, 0x0033BF80u, 0x002461F8u},
    {42, 0x00337320u, 0x00249440u, 0x00333E80u, 0x002461F8u},
    {43, 0x003371A0u, 0x002492C0u, 0x00333D00u, 0x002461F8u},
    {44, 0x003371E0u, 0x00249340u, 0x00333D40u, 0x002461F8u},
    {45, 0x003371A0u, 0x002492C0u, 0x00333D00u, 0x002461F8u},
    {46, 0x00347D60u, 0x00248EC0u, 0x003448C0u, 0x002461F8u},
    {47, 0x00347EA0u, 0x00248FC0u, 0x00344A00u, 0x002461F8u},
    {48, 0x00347EE0u, 0x00248FC0u, 0x00344A40u, 0x002461F8u},
    {49, 0x00347E60u, 0x00248FC0u, 0x003449C0u, 0x002461F8u},
    {50, 0x003502E0u, 0x00249350u, 0x0034CE40u, 0x002461F8u},
    {51, 0x00350420u, 0x00249550u, 0x0034CF80u, 0x002461F8u},
    {52, 0x00348320u, 0x00249440u, 0x00344E80u, 0x002461F8u},
    {53, 0x003481A0u, 0x002492C0u, 0x00344D00u, 0x002461F8u},
};
/* clang-format on */
#else
/* NTSC-U's rows: the same functions' NTSC-U copies (paired by their catalogue fingerprint, twins by
 * their order in level 39) in rac3-ntsc's generated maps. */
/* clang-format off */
static const struct mp_map_tables map_tables[] = {
    {40, 0x0033F460u, 0x002494D0u, 0x0033BFC0u, 0x00246378u},
    {41, 0x0033F5A0u, 0x002496D0u, 0x0033C100u, 0x00246378u},
    {42, 0x003374A0u, 0x002495C0u, 0x00334000u, 0x00246378u},
    {43, 0x00337320u, 0x00249440u, 0x00333E80u, 0x00246378u},
    {44, 0x00337360u, 0x002494C0u, 0x00333EC0u, 0x00246378u},
    {45, 0x00337320u, 0x00249440u, 0x00333E80u, 0x00246378u},
    {46, 0x00347EE0u, 0x00249040u, 0x00344A40u, 0x00246378u},
    {47, 0x00348020u, 0x00249140u, 0x00344B80u, 0x00246378u},
    {48, 0x00348060u, 0x00249140u, 0x00344BC0u, 0x00246378u},
    {49, 0x00347FE0u, 0x00249140u, 0x00344B40u, 0x00246378u},
    {50, 0x00350460u, 0x002494D0u, 0x0034CFC0u, 0x00246378u},
    {51, 0x003505A0u, 0x002496D0u, 0x0034D100u, 0x00246378u},
    {52, 0x003484A0u, 0x002495C0u, 0x00345000u, 0x00246378u},
    {53, 0x00348320u, 0x00249440u, 0x00344E80u, 0x00246378u},
    {54, 0x00348360u, 0x002494C0u, 0x00344EC0u, 0x00246378u},
    {55, 0x00348320u, 0x00249440u, 0x00344E80u, 0x00246378u},
};
/* clang-format on */
#endif

/* The overlays with a map: 40 to 55. */
#define MAP_FIRST 40
#define MAP_LAST 55

/* Where a moby keeps its class (seen in game code: func_L39_006779A8). */
#define MOBY_CLASS 0xAAu

/* func_L39_006779A8 loads the base through gp. func_L39_00573580
 * uses the exclusive end two words later. The gp offsets come from the
 * load at +0x20 on each retail overlay, identical across regions. */
static const uint16_t moby_offsets[16] =
    {0x49c,
     0x69c,
     0x59c,
     0x41c,
     0x49c,
     0x41c,
     0x1c,
     0x11c,
     0x11c,
     0x11c,
     0x49c,
     0x69c,
     0x59c,
     0x41c,
     0x49c,
     0x41c};

const struct mp_map_tables* mp_map_tables_of(int map) {
    /* The rows are few, so they are searched in order. */
    for (size_t i = 0; i < sizeof map_tables / sizeof map_tables[0]; i++) {
        /* A map with no addresses yet counts as one with no row. */
        if (map_tables[i].map == map && map_tables[i].units != 0) {
            return &map_tables[i];
        }
    }

    return NULL;
}

/* Reads the moby table of overlay `map` into `first`. Returns how many mobys it holds, 0 when the
 * map has none. */
static unsigned moby_table(int map, gaddr* first) {
    /* Only the maps have the words that name the table. */
    if (map < MAP_FIRST || map > MAP_LAST) {
        return 0;
    }

    const gaddr at = RAC3_MADDR(0x00241640u) + 0x6980u + moby_offsets[map - MAP_FIRST];
    const gaddr end = GREF(gaddr, at + 8);

    *first = GREF(gaddr, at);

    return *first && end > *first ? (end - *first) / MP_MOBY_BYTES : 0;
}

gaddr mp_map_moby(int map, unsigned index, int cls) {
    gaddr first = 0;

    /* A message can name any number, also one past the table. */
    if (index >= moby_table(map, &first)) {
        return 0;
    }

    const gaddr moby = first + index * MP_MOBY_BYTES;

    return !cls || GREF(uint16_t, moby + MOBY_CLASS) == cls ? moby : 0;
}

int mp_map_moby_index(int map, gaddr moby) {
    gaddr first = 0;
    const unsigned count = moby_table(map, &first);

    /* A moby the game made during play has no fixed place that other consoles know. */
    if (!count || moby < first || (moby - first) / MP_MOBY_BYTES >= count) {
        return -1;
    }

    return (int)((moby - first) / MP_MOBY_BYTES);
}
