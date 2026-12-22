/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Imported moby classes on Up Your Arsenal's multiplayer maps: a class of another map placed on
 * this one by OpenRAC Editor (openrac/tools/foreign_maps.py). Its data comes from its own map's
 * core; its update is its own map's code, so it runs in that map's program, swapped in over this
 * one's for the call (openrac_guest_foreign_enter, openrac/foreign.h), as rac1's do
 * (game/rac1/host/foreign_class.c).
 *
 * The pack lists the classes in <mods>/level_NN/classes.tsv, one "class<TAB>map" a line, and puts
 * each class's data in classes/<class>.bin. Once the map's core load has registered the map's own
 * classes, before it makes its mobys (mp/maps.py CARRIED_CLASSES), each imported one is registered
 * after them with the map's own moby_class_register, and its update slot is set to the stand-in's
 * address: the stand-in enters the class's map, runs its update and leaves. A map with no
 * classes.tsv runs as before.
 *
 * Every map's program is its data and then its code, the code last; every map's data ends below
 * every map's program end, so a class of any map runs on any other. */
#include <stdio.h>
#include <string.h>

#include "openrac/foreign.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"

/* NTSC-U: no map has its table yet (k_maps), so its maps import nothing. */
#if RAC3_PAL

#define FOREIGN_MAX 32
/* The stand-in's code address: past the game's 32 MiB, where no program has code. */
#define FOREIGN_UPDATE 0x0FF00000u
/* A moby's class (s16). */
#define MOBY_CLASS 0xAAu
/* The imported classes' data, which moby_class_register relocates in place. */
#define FOREIGN_BLOBS GUEST_PORT_LOW
#define FOREIGN_BLOBS_SIZE GUEST_PORT_LOW_SIZE
/* The class slots: moby_class_register's tables hold 240. */
#define CLASS_SLOTS 240u
/* A class's texture map (moby_class_relocate): 16 bytes a class, all texture 0 here; the port
 * draws the class's own model. */
#define TEXTURE_MAP_SIZE 256u

/* The engine's class tables, as level 39 (the menus) has them; each map has its copy, paired with
 * level 39's (OPENRAC_LDATA). Found in level 39's moby_class_register (0x005A0330) and
 * moby_class_update_set (0x005C0F30). */
#define L39_CLASS_OBJECTS 0x00271B40u     /* the class's data, by slot */
#define L39_CLASS_UPDATES 0x00271F00u     /* the update, by slot */
#define L39_CLASS_AUX 0x002722C0u         /* the update row's index (a byte), by slot */
#define L39_CLASS_BY_SLOT 0x002723B0u     /* the class, by slot (s16) */
#define L39_SLOT_BY_CLASS 0x00272590u     /* the slot, by class (a byte, 0xFF: none) */
#define L39_MODELLESS_UPDATES 0x00274590u /* a class with no data: its update */
#define L39_MODELLESS_AUX 0x00274790u     /* and its row's index */
#define L39_CLASS_SCALES 0x00275030u      /* the class's word +0x2D shifted, by slot */
#define L39_CLASS_COUNT 0x0024BF40u       /* the classes with data */
#define L39_MODELLESS_COUNT 0x0024BF44u   /* the classes with none */
/* This screen's players (func_L39_0061BED0 returns one). */
#define L39_PLAYERS 0x002FB000u
#define PLAYERS 4u
#define PLAYER_SIZE 0x4500u
#define PLAYERS_SIZE (PLAYERS * PLAYER_SIZE)
/* A player's state now and before, one byte each: its value's place in L39_POOL_255. */
#define PLAYER_STATES 0x19E4u
#define PLAYER_STATE_COUNT 6u
/* The pools the multiplayer code scrambles a player's state and health into (decomp
 * docs/game/protected-values.md): filled as the map runs, eight bytes a value. */
#define L39_POOL_255 0x004997E0u
#define L39_POOL_209 0x00483A00u
#define L39_POOL_193 0x00480760u
#define L39_POOL_193_2 0x0049AAC0u
#define L39_POOL_129 0x0049C340u

/* Each program's moby_class_register, its class table (rows {class, update, aux pointer} ended by
 * -1) and the aux rows (36 bytes each) the update row's index counts: read from each map's own
 * moby_class_update_set (a lui and lw for the table, a lui and addiu for the rows) and its core
 * load's calls. The catalogue has no place of either for maps 51 to 53. */
static const struct {
    int map;
    gaddr register_fn, table, aux_rows;
} k_maps[] = {
    {39, 0x005A0330u, 0x004B2500u, 0x004B2920u},
    {40, 0x0046CAE0u, 0x003C3F00u, 0x003C4560u},
    {41, 0x0046E690u, 0x003C3580u, 0x003C3BE0u},
    {42, 0x00465490u, 0x003BB480u, 0x003BBAE0u},
    {43, 0x00463020u, 0x003BB200u, 0x003BB860u},
    {44, 0x00462360u, 0x003BAF80u, 0x003BB5E0u},
    {45, 0x0045FB90u, 0x003BB200u, 0x003BB860u},
    {46, 0x00460488u, 0x003CB780u, 0x003CBDE0u},
    {47, 0x00462D08u, 0x003CBB80u, 0x003CC1E0u},
    {48, 0x00462008u, 0x003CC300u, 0x003CC960u},
    {49, 0x00461988u, 0x003CB880u, 0x003CBEE0u},
    {50, 0x0047DAE0u, 0x003D4F00u, 0x003D5560u},
    {51, 0x0047F690u, 0x003D4580u, 0x003D4BE0u},
    {52, 0x00476490u, 0x003CC480u, 0x003CCAE0u},
    {53, 0x00474020u, 0x003CC200u, 0x003CC860u},
};

/* An imported class: its class, its map, its update there, and whether its first run was said. */
typedef struct {
    int oclass;
    int map;
    gaddr update; /* in that map's program; 0 until registered */
    int said;
} Foreign;

/* The imported classes of the map loaded, read when its core loads; game thread only. */
static Foreign s_foreign[FOREIGN_MAX];
static int s_foreign_count;
/* The stand-in is registered with the guest once. */
static int s_registered;

/* Returns map `map`'s row of k_maps, or -1. */
static int map_row(int map) {
    for (size_t i = 0; i < sizeof(k_maps) / sizeof(k_maps[0]); ++i) {
        /* The row of the map. */
        if (k_maps[i].map == map) {
            return (int)i;
        }
    }

    return -1;
}

/* Says `text` about `oclass` once, through the game's warnings. */
static void say(Foreign* f, const char* text) {
    /* Each class says its first run or failure once. */
    if (f->said) {
        return;
    }

    char message[200];

    f->said = 1;
    snprintf(
        message, sizeof(message), "imported moby class %d of map %d %s", f->oclass, f->map, text
    );
    openrac_game_warn(message);
}

/* Moves the players' scrambled states from array `from` to array `to`. A state is XOR-ed with the
 * address of its byte, and each map keeps its players elsewhere. */
static void move_player_states(gaddr players, gaddr pool, gaddr from, gaddr to) {
    /* Each state of each player. */
    for (uint32_t i = 0; i < PLAYERS * PLAYER_STATE_COUNT; ++i) {
        const uint32_t at =
            i / PLAYER_STATE_COUNT * PLAYER_SIZE + PLAYER_STATES + i % PLAYER_STATE_COUNT;
        const uint32_t place = GREF(uint8_t, players + at);
        const uint32_t change = (from + at) ^ (to + at);

        /* A state never set has no value. */
        if (place == 0) {
            continue;
        }

        /* The value's first word, its bytes spread over the pool as the game does. */
        for (uint32_t b = 0; b < 4; ++b) {
            const uint32_t row = (players + at - place + b * 5u) & 7u;

            GREF(uint8_t, pool + place + 1u + row * 255u) ^= (uint8_t)(change >> (b * 8u));
        }
    }
}

/* The stand-in update of every imported class: runs the update of `moby`'s class in the class's own
 * map's program, then comes back. */
static void foreign_update(gaddr moby) {
    const int oclass = GREF(int16_t, moby + MOBY_CLASS);
    Foreign* f = NULL;

    /* The moby's class among the imported ones. */
    for (int k = 0; k < s_foreign_count; ++k) {
        f = s_foreign[k].oclass == oclass ? &s_foreign[k] : f;
    }

    /* A class with no update runs nothing. */
    if (f == NULL || f->update == 0) {
        return;
    }

    const int loaded = openrac_game_loaded_overlay();
    const gaddr own_players = OPENRAC_LDATA(39, L39_PLAYERS);

    /* A map whose program cannot be swapped in leaves the class still. */
    if (openrac_guest_foreign_enter(f->map, loaded) != 0) {
        say(f, "does not run: its map's program is missing or too big");
        return;
    }

    say(f, "runs");
    openrac_game_restore_overlay(f->map);

    const gaddr players = OPENRAC_LDATA(39, L39_PLAYERS);
    const gaddr pool = OPENRAC_LDATA(39, L39_POOL_255);

    move_player_states(players, pool, own_players, players);
    openrac_guest_call_a0(f->update, moby);
    move_player_states(players, pool, players, own_players);
    openrac_guest_foreign_leave();
    openrac_game_restore_overlay(loaded);
}

/* Opens the mod's file `name` of map `map` (<mods>/level_NN/<name>), or returns NULL. */
static FILE* open_map_file(int map, const char* name) {
    char path[1024];

    snprintf(path, sizeof(path), "%s/level_%02d/%s", openrac_game_mods_dir, map, name);
    return fopen(path, "rb");
}

/* Reads <mods>/level_NN/classes.tsv of map `map`: the classes it imports and their maps. */
static void read_classes(int map) {
    FILE* file = open_map_file(map, "classes.tsv");

    /* A map with no classes.tsv imports nothing. */
    if (file == NULL) {
        return;
    }

    char line[128];
    int skipped = 0;

    /* Each line is a class and its map; a line that starts with no number is a comment or blank. */
    while (fgets(line, sizeof(line), file) != NULL) {
        int oclass = -1, from = -1;
        const int read = sscanf(line, "%d\t%d", &oclass, &from);

        if (read < 1) {
            continue;
        }

        int bad = read != 2 || oclass < 0 || from == map || map_row(from) < 0
                  || s_foreign_count == FOREIGN_MAX;

        /* A class listed twice counts once. */
        for (int k = 0; !bad && k < s_foreign_count; ++k) {
            bad = s_foreign[k].oclass == oclass;
        }

        /* A bad or repeated line, or one too many, is skipped and counted. */
        if (bad) {
            ++skipped;
            continue;
        }

        s_foreign[s_foreign_count++] = (Foreign){oclass, from, 0, 0};
    }

    fclose(file);

    /* The skipped lines are said once. */
    if (skipped > 0) {
        char message[200];

        snprintf(
            message,
            sizeof(message),
            "map %d: skipped %d line(s) of classes.tsv (bad, repeated, own map, or over %d)",
            map,
            skipped,
            FOREIGN_MAX
        );
        openrac_game_warn(message);
    }
}

/* Returns class `f`'s update and its row's index in its own map's class table (0: none). */
static gaddr own_update(const Foreign* f, uint32_t* aux) {
    const int row = map_row(f->map);

    /* The table's rows, until -1. */
    for (uint32_t i = 0; row >= 0 && i < CLASS_SLOTS * 2u; ++i) {
        const gaddr at = k_maps[row].table + i * 12u;
        const int32_t key = (int32_t)openrac_guest_level_word(f->map, at);

        /* The table's end. */
        if (key == -1) {
            break;
        }

        /* The class's row: its update, and its aux row counted as the game counts it. */
        if (key == f->oclass) {
            const gaddr rows = openrac_guest_level_word(f->map, at + 8u);

            *aux = (rows - k_maps[row].aux_rows) / 36u;
            return openrac_guest_level_word(f->map, at + 4u);
        }
    }

    return 0;
}

/* Returns the size of <mods>/level_NN/classes/<class>.bin read to `at` (at most `room` bytes),
 * or -1 when it is missing, too small or too big. */
static long read_blob(int map, int oclass, gaddr at, uint32_t room) {
    char name[32];

    snprintf(name, sizeof(name), "classes/%d.bin", oclass);
    FILE* file = open_map_file(map, name);

    /* A class with no data file is left out. */
    if (file == NULL) {
        return -1;
    }

    fseek(file, 0, SEEK_END);
    const long size = ftell(file);

    fseek(file, 0, SEEK_SET);

    /* An empty file is a class with no data (a controller with no model). */
    const int fits = size == 0 || (size >= 0x50 && (uint32_t)size <= room);
    const long read = fits && size > 0 ? (long)fread(G(at), 1, (size_t)size, file) : 0;

    fclose(file);
    return fits && read == size ? size : -1;
}

/* Registers map `map`'s imported classes after its own, with its moby_class_register. */
static void register_classes(int map) {
    static gaddr texture_map;
    const int row = map_row(map);

    /* A map the table lacks imports nothing. */
    if (row < 0) {
        return;
    }

    /* All of a class's textures map to texture 0. */
    if (texture_map == 0) {
        texture_map = openrac_guest_static(TEXTURE_MAP_SIZE);
        memset(G(texture_map), 0, TEXTURE_MAP_SIZE);
    }

    const gaddr count = OPENRAC_LDATA(39, L39_CLASS_COUNT);
    const gaddr modelless = OPENRAC_LDATA(39, L39_MODELLESS_COUNT);
    const gaddr slot_by_class = OPENRAC_LDATA(39, L39_SLOT_BY_CLASS);
    gaddr at = FOREIGN_BLOBS;
    int registered = 0;

    /* Each imported class after the map's own. */
    for (int k = 0; k < s_foreign_count; ++k) {
        Foreign* f = &s_foreign[k];
        uint32_t aux = 0;
        const gaddr update = own_update(f, &aux);

        /* A class of the map's own, or one past the slots, is left out. */
        if (f->oclass >= 0x2000 || GREF(uint8_t, slot_by_class + (gaddr)f->oclass) != 0xFFu
            || GREF(uint32_t, count) >= CLASS_SLOTS) {
            say(f, "is left out: the map has it already, or its class slots are full");
            continue;
        }

        const long size = read_blob(map, f->oclass, at, FOREIGN_BLOBS + FOREIGN_BLOBS_SIZE - at);

        /* A class with no usable data file is left out. */
        if (size < 0) {
            say(f, "is left out: its data file is missing, too small or too big");
            continue;
        }

        GFN(void (*)(gaddr, gaddr, gaddr, int),
            k_maps[row].register_fn)(size > 0 ? at : 0, 0, texture_map, f->oclass);

        at = (at + (gaddr)size + 15u) & ~15u;
        ++registered;

        /* A class with no update on its map is only its model, here too. */
        if (update == 0) {
            continue;
        }

        /* The slot it took gets the stand-in, and the class's own map's row index. */
        const int with_data = size > 0;
        const uint32_t slot = GREF(uint32_t, with_data ? count : modelless) - 1u;
        const gaddr updates =
            OPENRAC_LDATA(39, with_data ? L39_CLASS_UPDATES : L39_MODELLESS_UPDATES);
        const gaddr aux_by_slot = OPENRAC_LDATA(39, with_data ? L39_CLASS_AUX : L39_MODELLESS_AUX);

        GREF(uint32_t, updates + slot * 4u) = FOREIGN_UPDATE;
        GREF(uint8_t, aux_by_slot + slot) = (uint8_t)aux;
        f->update = update;
    }

    char message[160];

    snprintf(
        message, sizeof(message), "map %d: %d imported moby class(es) registered", map, registered
    );
    openrac_game_warn(message);
}

/* Once map `map`'s own classes are registered (mp_maps.c's MP_MAP_CLASSES): its imported ones. */
void rac3_mp_foreign_classes_load(int map);

void rac3_mp_foreign_classes_load(int map) {
    s_foreign_count = 0;
    openrac_guest_forget_foreign();

    /* No mods folder imports nothing. */
    if (openrac_game_mods_dir == NULL || openrac_game_mods_dir[0] == '\0') {
        return;
    }

    read_classes(map);

    /* A map that imports nothing is left as it is. */
    if (s_foreign_count == 0) {
        return;
    }

    /* The stand-in is registered at the first map that needs it. */
    if (!s_registered) {
        const openrac_fn_entry entry =
            {FOREIGN_UPDATE, (openrac_host_fn)foreign_update, "foreign_class_update"};

        openrac_guest_register(OPENRAC_OVERLAY_EXE, &entry, 1);
        s_registered = 1;
    }

    /* The class tables a foreign update reads past their first words (a moby it spawns: its
     * class's slot, data and update are this map's), the players and the pools: without this
     * map's own, a jump pad never sees that a player jumps. */
    static const struct {
        gaddr address;
        uint32_t size;
    } k_whole[] = {
        {L39_CLASS_OBJECTS, CLASS_SLOTS * 4u},
        {L39_CLASS_UPDATES, CLASS_SLOTS * 4u},
        {L39_CLASS_AUX, CLASS_SLOTS},
        {L39_CLASS_BY_SLOT, CLASS_SLOTS * 2u},
        {L39_SLOT_BY_CLASS, 0x2000u},
        {L39_MODELLESS_UPDATES, 0x200u},
        {L39_MODELLESS_AUX, 0x80u},
        {L39_CLASS_SCALES, CLASS_SLOTS * 4u},
        {L39_PLAYERS, PLAYERS_SIZE},
        {L39_POOL_255, 255u * 8u},
        {L39_POOL_209, 209u * 8u},
        {L39_POOL_193, 193u * 8u},
        {L39_POOL_193_2, 193u * 8u},
        {L39_POOL_129, 129u * 8u},
    };

    /* Each table goes in and out whole. */
    for (size_t i = 0; i < sizeof(k_whole) / sizeof(k_whole[0]); ++i) {
        openrac_guest_foreign_carry_whole(39, k_whole[i].address, k_whole[i].size);
    }

    register_classes(map);
}

#endif
