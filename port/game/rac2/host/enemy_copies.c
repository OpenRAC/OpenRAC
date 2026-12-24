/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando: copies of a level's placed enemies for a mod (openrac_api moby_copy_check and
 * moby_copy, interface 1.25; play.c hands them to the mods). Everything here is read from the
 * game's own data, as the level's load leaves it (rac2-decomp: LoadLevelData, func_L00_00300618 in
 * src/levels/shared/system/load_level_data.c; CreateMoby, func_0029EFD0 in src/game/ui/menus/menu_are_both_status_flags_set.c;
 * SetDeathBits, func_002A6C58 in src/game/moby/moby_mark_table_entry_flagged.c).
 *
 * Which mobys. A copy is of a moby the level placed (its record in the gameplay file) whose class is
 * of the kind the bestiary counts (the class header's s16 at +0x46 is 5: SetDeathBits counts a kill
 * and the kill streak for that kind only), and that nothing of the level's own needs alone:
 *
 *   - its record names no slot of the level's table of mobys the scripts look up (the record's last
 *     word, +0x84, not -1: LoadLevelData hands it to level_store_value_in_table_slot);
 *   - it is in no set piece: a moby group (section 0x50) of anything but enemies of one class
 *     (the waves, the arenas, the doors that open when a group is defeated count their group's
 *     members; a squad of one class, which nearly every enemy is in, wakes and fights together,
 *     and a copy fights with it);
 *   - no other moby's, camera's or sound's data names it, and its own names no other (section 0x58,
 *     the fields LoadLevelData turns into moby indices: a copy would name the same one);
 *   - its class is not in rac2_copy_never (bosses, turrets, spawners and the crystals' creatures of
 *     Tabora and Grelbin: the table says how each was found);
 *   - it gives a reward (a save id, +0xB2, and +0xB1's 0x80 clear: SetDeathBits gives nothing
 *     otherwise, so a copy would drop nothing either).
 *
 * The level's file is read as LoadLevelData returns (it decompressed it at g_level_load_context
 * +0x0C; the wrap below): what follows in the load reuses that memory on some levels (Tabora's).
 * Its pvar table (section 0x5C) has each block's address in the level's heap by then: a placed
 * moby's pvars are the block its record names. The scan holds only when that holds for each placed
 * enemy; a file found otherwise lets no moby be copied.
 *
 * A copy. CreateMoby gives a slot of the pool past the placed mobys, the class's update and 0x80
 * bytes of pvars of its own. The copy takes the original's record but what is its slot's own (its
 * pvars' address, its sound, its spawn frame and its cells, its slot index), its place, and the
 * original's pvars: in its own 0x80 bytes, or in room the port keeps for larger ones; the pointers
 * into the block (section 0x64) point into the copy's. It keeps the original's save id and bolts
 * (+0xB2, +0xB4), so its death drops bolts and counts as the original's would, through the same
 * SetDeathBits and moby_spawn_bolt_pickups; SetDeathBits also marks the save id killed and counts
 * the kill toward the id's falloff (the nibble table and the two collection tables), which the wrap
 * below puts back for a copy, so the level's own record of the original never changes. A copy dies
 * once: a class that runs its death again pays nothing more.
 *
 * Awake. A copy is put in the moby cells at its place (MobyUpdateCell, as the game's spawners do)
 * and on its squad's group list (moved to room of the port's, the copy after the members): a
 * squad's members sleep until it is woken and alerted through that list, so a copy left off it
 * never woke, was never drawn and could not be hit (0.4.1's copies: in hidden runs of every planet
 * none of the copies past the first of a squad woke; now they wake with their originals).
 *
 * Parts. A moby whose pvars hold a spawned moby of its own (a part it made as it started: Dobbo's
 * and Yeedil's Megacorp Troopers are legs whose pvars hold their torso and two arms) gets copies of
 * those parts too, so it drives its own and not its original's (a copy driving the original's
 * parts, which the original frees as it dies, hung or faulted in Todano's and Dobbo's guards). A
 * part is a live spawned moby the original's pvars name, or a part's do, that no other moby's pvars
 * name; in the copies every word naming the original or a part names the copy or its part, and
 * every word pointing into their pvars points into the copies' (the lists the game keeps there: a
 * shared joint-modifier node made a loop the renderer walked for ever). A moby
 * that names a spawned moby other mobys share is not copied; one naming a placed moby (whose slot
 * the game never gives out again) is, and its copy names the same one.
 *
 * Where. On the original's floor (the ground under the spot within a unit of the ground under the
 * original), in the open (no wall on the line from the original), 2.5 to 4 units away, at the
 * original's height over its floor, and no nearer than 2 units to a moby of its class; when every
 * spot that near is taken (a pack: Barlow's hounds), in the rings farther out, up to 8.5 units, and
 * then 1.25 to 1.75 units away, a unit from the others (a guard in a narrow cell), and last at its
 * side, 0.6 units away (a guard walled in on a ledge). The
 * turn around the original follows the copy's index, so each copy of one moby finds its own spot.
 *
 * Moving platforms. A moby that carries what stands on it (moby_get_private_value_2,
 * func_002AD0B0: flag 0x20 of its +0x34 and the third word of its pvars, the motion that
 * moby_transform_point_and_rotation_by_parent, func_002AD0E0, moves a rider by) is no floor for a
 * copy: an enemy standing on one (the ground under it found as Siberius's riders look for their
 * cart, from 2 units above to 3 below: entity_ride_platform_snap_height, func_L07_003EB838) is not
 * copied, and a copy of one on the ground never stands on one. Siberius's cart riders and shooters
 * (classes 3369 and 3370) are not copied at all (rac2_copy_never): copies of them on and beside the
 * cart, as 0.6.17 made them, went invisible when killed by any weapon, their claws left showing,
 * until a second hit finished them. A rider finds its platform itself and keeps its place on it in
 * its pvars (the shooters at +0x314 and +0x2F0; their squads at +0x260 and +0x220), so an original
 * whose pvars name a platform is not copied either.
 *
 * Room: the pool keeps RESERVE free slots for what the level spawns, and a slot more for each
 * part. */
#include "enemy_copies.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "death_trace.h"
#include "game_protos.h"
#include "moby_pool.h"
#include "rac2.h"

/* ---- The game's data ---- */

/* g_level_load_context (D_L00_001BF140): +0x0C the gameplay file LoadLevelData read. */
#define LOAD_CONTEXT OPENRAC_LDATA(0, RAC2_LADDR(00, 0x001BF140u))
#define CONTEXT_FILE 0x0Cu

/* The gameplay file's sections: each a word of its header, the section's offset in the file. */
#define SECTION_MOBYS 0x4Cu
#define SECTION_GROUPS 0x50u
#define SECTION_REFS 0x58u
#define SECTION_BLOBS 0x5Cu
#define SECTION_INNER 0x64u

/* A moby record of section 0x4C (LoadLevelData's reads): its size (the first word, in bytes), its
 * save id, its pvar block, its slot in the scripts' table (-1 none). The records start 0x10 in. */
#define RECORDS_FIRST 0x10u
#define RECORD_SIZE 0x00u
#define RECORD_UID 0x10u
#define RECORD_PVARS 0x68u
#define RECORD_SCRIPT_SLOT 0x84u
#define RECORD_MIN 0x88u

/* The pvar table: per block, its address (the level's heap once loaded) and its size. */
#define BLOB_BYTES 8u

/* A moby (InitMobyFromClass's layout, func_0029F0C8; SetDeathBits's RewardMoby). */
#define MOBY_SPHERE 0x00u /* its bounding sphere: centre and radius */
#define MOBY_POS 0x10u
#define MOBY_STATE 0x20u /* 0x80 and over: dead or free; 0xFE a free slot */
#define MOBY_CLASS 0x24u
#define MOBY_PVARS 0x68u
#define MOBY_SOUND 0x6Cu   /* its sound and voice, 0xFF each for none */
#define MOBY_SPAWNED 0xA0u /* the frame its slot may be taken again, then its cells (empty) */
#define MOBY_OCLASS 0xAAu
#define MOBY_SLOT 0xACu   /* its slot's index << 16 */
#define MOBY_REWARD 0xB1u /* 0x80: no reward (a record with no flags) */
#define MOBY_UID 0xB2u
#define MOBY_SIZE 0x100u
#define CLASS_KIND 0x46u
#define KIND_ENEMY 5
#define STATE_FREE 0xFEu
#define STATE_UNUSED 0xFFu
/* What CreateMoby gives a moby of the pool of pvars. */
#define SLOT_PVARS 0x80u

/* SetDeathBits's marks for a save id: its kill count, 3 bits a nibble by id in the map's 1024 bytes
 * (g_moby_nibble_table, D_0019B4A8, by g_current_map_index, the save block's first word), and its
 * byte in the collection table and its checkpoint copy (g_bolt_collection_table, D_00210D40, and
 * g_bolt_collection_checkpoint, D_002119B0, each +0x464 by id). */
#define NIBBLES RAC2_ADDR(0x0019B4A8u)
#define NIBBLE_MAP_BYTES 0x400u
#define COLLECTED OPENRAC_DATA(RAC2_ADDR(0x00210D40u))
#define COLLECTED_CHECKPOINT OPENRAC_DATA(RAC2_ADDR(0x002119B0u))
#define COLLECTED_FIRST 0x464u
#define MAP_INDEX RAC2_g_playerProgress
#define UID_COUNT 2048 /* the nibble table's ids: 1024 bytes of two */

/* ---- What a copy may be ---- */

/* The largest pvars a copy takes, the room for those over SLOT_PVARS (Barlow's hounds take 832
 * bytes each, and a later challenge mode's Swarm three copies of each: 192 KB ran out there), the
 * pool's slots kept free, the copies of one load at most. */
#define PVARS_MAX 0x800u
#define ROOM_BYTES 0x80000u
#define RESERVE 128
#define COPIES_MAX 1024
/* The records and blocks a file is believed to have at most, the entries of a list. */
#define RECORDS_MAX 4096
#define BLOBS_MAX 8192
#define LIST_MAX 65536
/* Placed mobys this file tracks (slots). */
#define PLACED_MAX 4096
/* The pointers into blocks the scan keeps. */
#define INNER_MAX 8192
/* g_frame_l00_counter (D_L00_001B19C8): the level loop's ticks, which LoadLevelArchiveResources
 * counts from; a scan that found the file gone is tried again a tick later at most. */
#define TICKS OPENRAC_LDATA(0, RAC2_LADDR(00, 0x001B19C8u))

/* The spot: the tries around each ring and the rings (each SPOT_RANGE farther out), the turn between them, the jitter, the distances, the floor's tolerance, the
 * line's height over the floor, the gap to the class's others. */
#define SPOT_TRIES 8
#define SPOT_RINGS 4
#define SPOT_COPY_STRIDE 3
#define SPOT_STEP 0.78539816f
#define SPOT_JITTER 0.4f
#define SPOT_NEAR 2.5f
#define SPOT_RANGE 1.5f
#define SPOT_FLOOR_TOLERANCE 1.0f
#define SPOT_LINE_HEIGHT 1.0f
#define SPOT_PROBE_HEIGHT 0.5f
#define SPOT_BELOW_FLOOR (-0.5f)
#define SPOT_GAP 2.0f
/* The close ring, where no ring out has a spot: its distance, its spread and the gap it keeps. */
#define SPOT_CLOSE 1.25f
#define SPOT_CLOSE_RANGE 0.5f
#define SPOT_CLOSE_GAP 1.0f
/* The last spot's distance, at the original's side. */
#define SPOT_SIDE 0.6f

/* The classes never copied, whatever their records say. Found in rac2-decomp: the classes
 * docs/game/moby-dispatch.tsv labels a turret or a spawner, the bosses (NG++'s kBossClasses, in
 * openrac-mods ng-plus-plus/src/tiers.h, with the labels where the table has one), and the creatures
 * of Tabora's and Grelbin's crystal fields, whose deaths make the crystals and moonstones the
 * collectors buy. */
const rac2_copy_class rac2_copy_never[] = {
    {3098, "Spawner (moby-dispatch.tsv): makes the level's waves"},
    {3104, "Turret (moby-dispatch.tsv): fixed in its place"},
    /* Siberius's cart: the riders thrown onto it (each with two claws of class 2722, pvars +0x330
     * and +0x334) and the shooters. Their copies, on the cart or beside it, went invisible when
     * killed, their claws left showing, until a second hit finished them. */
    {3369, "Siberius's cart rider: UpdateSiberiusEntityActions (func_L07_003E61E0) rides the cart"},
    {3370, "Siberius's cart shooter: func_L07_003EA900 rides the cart"},
    /* Tabora's crystal field: the creatures whose death makes the crystals the collector buys
     * (class 2244, whose pickup marks its maker's save id killed: func_L08_003CC750). A copy's
     * crystals would mark its original and pay the collector twice. */
    {2410,
     "Desert Crystal Shell, Tabora: crystal_shell_update_damage (func_L08_003D2F50) makes "
     "crystals"},
    {4098, "Desert Dune Monster, Tabora: dune_monster_update (func_L08_00426730) makes crystals"},
    /* Grelbin's moonstones: the creatures and the breakable crystals that drop them (class 4710,
     * marking the dropper's save id: func_L19_004160A0, func_L19_004203F0). */
    {3927, "Arctic Leviathan, Grelbin (moby-dispatch.tsv): its death drops moonstones"},
    {4551,
     "Grelbin's breakable moonstone crystal: UpdateBreakablePickupSpawner (func_L19_004203F0)"},
    /* Squads a controller holds back and lets out (a spawner of the level's, not one of the
     * group): their copies would come out at once. */
    {4304, "Y.E.T.I., Grelbin: yeti_group_spawner_update (func_L19_0041EE60) lets them out"},
    /* The bosses. */
    {2644, "Swamp Monster II, Oozla (moby-dispatch.tsv)"},
    {2701, "Swamp Monster I Arm, Oozla (moby-dispatch.tsv)"},
    {2702, "Swamp Monster I Eye, Oozla (moby-dispatch.tsv)"},
    {2552, "Chainblade, Maktar's arena (moby-dispatch.tsv)"},
    {2628, "B2 Brawler Legs, Maktar's arena (moby-dispatch.tsv)"},
    {2635, "B2 Brawler Head, Maktar's arena (moby-dispatch.tsv)"},
    {3210, "Endako's boss"},
    {3679, "Siberius's boss"},
    {3973, "Hrugis's boss"},
    {4785, "Todano's boss"},
    {3961, "Snivelak's boss"},
    {2874, "Arachnoid, Joba's arena (moby-dispatch.tsv)"},
    {3402, "Joba's arena boss"},
    {3145, "the Thugs-4-Less leader"},
    {3806, "the Thugs-4-Less leader's mech, Damosel"},
    {3967, "Mothership Boss Part, Damosel's orbit (moby-dispatch.tsv)"},
    {4623, "the mothership, Damosel's orbit"},
    {4576, "the mutated Protopet, the last boss"},
};
const unsigned rac2_copy_never_count = sizeof rac2_copy_never / sizeof rac2_copy_never[0];

/* ---- The scan of a load ---- */

/* What the scan keeps of the file for the copies (the file's memory is the level's to reuse once
 * it has loaded): each placed moby's answer, why a scripted one is, its pvars' size and block, and
 * the pointers into the blocks. It holds for the program's load and the loads of the same level
 * after a death, which lay the level out alike. */
static struct {
    int valid; /* 1 the scan holds, -1 it found the file gone (tried again a tick later) */
    /* The program load and tick of the scan, and the table's bounds and file it read. */
    uint32_t loads;
    uint32_t tick;
    gaddr base;
    gaddr dynamic;
    gaddr file;
    int8_t verdict[PLACED_MAX];
    uint8_t detail[PLACED_MAX];
    int16_t blob[PLACED_MAX];
    uint16_t size[PLACED_MAX];
    /* The pointers into blocks kept, each by its block and its offset in it. */
    int inner_count;
    int16_t inner_blob[INNER_MAX];
    uint16_t inner_offset[INNER_MAX];
} scan;

/* The copies of this load, and the room their larger pvars take. */
static struct {
    /* The program load the copies belong to, and how many there are. */
    uint32_t loads;
    int count;
    gaddr moby[COPIES_MAX];
    gaddr orig[COPIES_MAX];
    int16_t uid[COPIES_MAX];
    int16_t oclass[COPIES_MAX];
    uint8_t died[COPIES_MAX];
    /* Its pvars as made (in its slot's 0x80 bytes or the port's room) and their size. */
    gaddr pvars[COPIES_MAX];
    uint32_t bytes[COPIES_MAX];
    gaddr room;
    uint32_t room_used;
} made;

/* The marks of the file's records, by save id and by record. */
static int16_t record_of_uid[UID_COUNT];
static gaddr record_at[UID_COUNT];
static int16_t uid_of_record[RECORDS_MAX];
static uint8_t uid_marks[UID_COUNT];
static uint8_t names_moby[BLOBS_MAX / 8];
static uint8_t named[PLACED_MAX / 8];
/* The marks of a save id: its record names a script slot, or it is in a set piece. */
#define MARK_SCRIPT RAC2_COPY_WHY_SCRIPT
#define MARK_GROUP RAC2_COPY_WHY_GROUP

/* Returns whether `bytes` from `a` lie in the game's RAM, above its first 1 MB (assumed). */
static int in_ram(gaddr a, uint32_t bytes) {
    return a >= 0x00100000u && a < openrac_guest_ram_size && bytes <= openrac_guest_ram_size - a;
}

/* Returns the count of program loads, which tells one level load from the next. */
static uint32_t this_load(void) {
    return rac2_program_loads();
}

/* Returns the level loop's tick count. */
static uint32_t this_tick(void) {
    return GREF(uint32_t, TICKS);
}

/* Returns whether `oclass` is in rac2_copy_never. */
static int listed(int16_t oclass) {
    /* The table is short, so it is looked over in full. */
    for (unsigned i = 0; i < rac2_copy_never_count; ++i) {
        /* A match means the class is never copied. */
        if (rac2_copy_never[i].oclass == oclass) {
            return 1;
        }
    }

    return 0;
}

/* Returns the file's section whose offset is the header word at `which`, 0 when bad. */
static gaddr section(gaddr file, uint32_t which) {
    const int32_t off = GREF(int32_t, file + which);

    return off > 0 && in_ram(file + (uint32_t)off, 16) ? file + (uint32_t)off : 0;
}

/* Returns bit `i` of the bit set `bits`. */
static int bit(const uint8_t* bits, uint32_t i) {
    return (bits[i >> 3] >> (i & 7)) & 1;
}

/* Sets bit `i` of the bit set `bits`. */
static void set_bit(uint8_t* bits, uint32_t i) {
    bits[i >> 3] |= (uint8_t)(1u << (i & 7));
}

/* The records: each one's save id, its script slot. 0 when the section is not as expected. */
static int read_records(gaddr file, int32_t* count) {
    const gaddr s = section(file, SECTION_MOBYS);

    /* A file without a moby section has no records to read. */
    if (s == 0) {
        return 0;
    }

    const int32_t n = GREF(int32_t, s);

    /* A count past what a file is believed to hold means the file is not as expected. */
    if (n <= 0 || n > RECORDS_MAX) {
        return 0;
    }

    gaddr p = s + RECORDS_FIRST;

    /* Records vary in size: each one's first word gives the step to the next. */
    for (int32_t i = 0; i < n; ++i) {
        const uint32_t size = GREF(uint32_t, p + RECORD_SIZE) & ~3u;

        /* A record too small for its fields, or past RAM, means the file is not as expected. */
        if (size < RECORD_MIN || !in_ram(p, size)) {
            return 0;
        }

        const int32_t uid = GREF(int32_t, p + RECORD_UID);

        uid_of_record[i] = uid >= 0 && uid < UID_COUNT ? (int16_t)uid : -1;

        /* Only save ids inside the nibble table's range are tracked. */
        if (uid >= 0 && uid < UID_COUNT) {
            record_of_uid[uid] = (int16_t)i;
            record_at[uid] = p;

            /* A record with a slot in the scripts' table is one the level's scripts look up. */
            if (GREF(int32_t, p + RECORD_SCRIPT_SLOT) != -1) {
                uid_marks[uid] |= MARK_SCRIPT;
            }
        }

        p += size;
    }

    *count = n;

    return 1;
}

/* The placed moby of a save id, 0 for none (one the load left out). */
static gaddr moby_of_uid(const rac2_moby_table* t, int16_t uid) {
    /* Only the placed mobys, before the first one the game made, have a record. */
    for (gaddr m = t->base; m < t->dynamic; m += MOBY_SIZE) {
        /* A live moby with this save id is the one the record placed. */
        if (GREF(uint8_t, m + MOBY_STATE) < 0x80 && GREF(int16_t, m + MOBY_UID) == uid) {
            return m;
        }
    }

    return 0;
}

/* The groups (section 0x50): each a list of record indices (low 15 bits), the last with 0x8000.
 * Going Commando puts nearly every enemy in one: a squad of one class, which wakes and fights
 * together (moby +0x21 is its group). A squad's copy fights beside it and is copied. A group of
 * anything else (enemies of several classes, or enemies with a door, a crate, a prop or a moby of
 * no class loaded) is a set piece a controller of the level runs: its enemies are not copied. */
static void read_groups(const rac2_moby_table* t, gaddr file, int32_t records) {
    const gaddr s = section(file, SECTION_GROUPS);

    /* A file without a group section has no set pieces. */
    if (s == 0) {
        return;
    }

    const int32_t n = GREF(int32_t, s);

    /* A count past what a file is believed to hold means the section is not as expected. */
    if (n <= 0 || n > RECORDS_MAX) {
        return;
    }

    const gaddr offs = s + 0x10u;
    const gaddr data = offs + 4u * (uint32_t)n;

    /* Each group is judged a squad or a set piece by its members. */
    for (int32_t g = 0; g < n; ++g) {
        const int32_t off = GREF(int32_t, offs + 4u * (uint32_t)g);

        /* A negative offset is a group with no list. */
        if (off < 0) {
            continue;
        }
        /* A squad: every member the load placed an enemy of one class. */
        int squad = 1;
        int16_t oclass = -1;
        gaddr e = data + (uint32_t)off;

        /* The list ends at the entry with 0x8000, or at LIST_MAX as a guard. */
        for (int k = 0; k < LIST_MAX && in_ram(e, 2); ++k, e += 2) {
            const uint16_t v = GREF(uint16_t, e);
            const int32_t id = v & 0x7FFF;

            const gaddr m =
                id < records && uid_of_record[id] >= 0 ? moby_of_uid(t, uid_of_record[id]) : 0;

            /* A member the load left out says nothing of the group. */
            if (m != 0) {
                const gaddr cls = GREF(gaddr, m + MOBY_CLASS);
                const int16_t c = GREF(int16_t, m + MOBY_OCLASS);

                /* A member that is no enemy, or of another class, makes it a set piece. */
                if (cls == 0 || !in_ram(cls, CLASS_KIND + 2)
                    || GREF(int16_t, cls + CLASS_KIND) != KIND_ENEMY
                    || (oclass >= 0 && c != oclass)) {
                    squad = 0;
                }

                oclass = c;
            }

            /* 0x8000 marks the group's last entry. */
            if ((v & 0x8000u) != 0) {
                break;
            }
        }

        /* A squad's members may be copied: nothing to mark. */
        if (squad) {
            continue;
        }

        e = data + (uint32_t)off;

        /* Every member of a set piece is marked, so none is copied. */
        for (int k = 0; k < LIST_MAX && in_ram(e, 2); ++k, e += 2) {
            const uint16_t v = GREF(uint16_t, e);
            const int32_t id = v & 0x7FFF;

            /* Only members with a tracked save id can be marked. */
            if (id < records && uid_of_record[id] >= 0) {
                uid_marks[uid_of_record[id]] |= MARK_GROUP;
            }

            /* 0x8000 marks the group's last entry. */
            if ((v & 0x8000u) != 0) {
                break;
            }
        }
    }
}

/* The fields that name a moby (section 0x58): (block, offset) pairs to a negative block. Each names
 * the moby of its value's index, -1 none. */
static void read_refs(gaddr file, gaddr blobs, gaddr base, gaddr dynamic) {
    const gaddr s = section(file, SECTION_REFS);

    /* A file without a reference section has no moby named by another. */
    if (s == 0) {
        return;
    }

    const uint32_t placed = (dynamic - base) / MOBY_SIZE;

    /* The pairs end at the first negative block, or at LIST_MAX as a guard. */
    for (gaddr q = s; in_ram(q, 8) && GREF(int32_t, q) >= 0 && q < s + 8u * LIST_MAX; q += 8) {
        const int32_t k = GREF(int32_t, q);
        const int32_t off = GREF(int32_t, q + 4);

        /* A block past the table, or a negative offset, is not one the scan tracks. */
        if (k >= BLOBS_MAX || off < 0) {
            continue;
        }

        const gaddr x = GREF(gaddr, blobs + BLOB_BYTES * (uint32_t)k);

        /* A field outside RAM can't be read. */
        if (!in_ram(x + (uint32_t)off, 4)) {
            continue;
        }

        const int32_t v = GREF(int32_t, x + (uint32_t)off);

        /* A field of -1 names no moby; any other value names the moby of that index. */
        if (v >= 0) {
            set_bit(names_moby, (uint32_t)k);

            /* Only a placed moby's index can be marked as named. */
            if ((uint32_t)v < placed && (uint32_t)v < PLACED_MAX) {
                set_bit(named, (uint32_t)v);
            }
        }
    }
}

/* Returns the answer (RAC2_COPY_*) for the placed moby `m` in slot `slot`, and its pvar block,
 * the block's size and why it is scripted. Sets *stale when the file is no longer the one
 * the level was laid out from. */
static int8_t judge(
    gaddr m,
    uint32_t slot,
    gaddr blobs,
    int16_t* blob,
    uint16_t* size_out,
    uint8_t* detail,
    int* stale
) {
    *blob = -1;
    *size_out = 0;
    *detail = 0;

    /* A dead or freed slot is no placed moby to copy. */
    if (GREF(uint8_t, m + MOBY_STATE) >= 0x80) {
        return RAC2_COPY_NOT_PLACED;
    }

    const gaddr cls = GREF(gaddr, m + MOBY_CLASS);

    /* Only the kind the bestiary counts is copied. */
    if (cls == 0 || !in_ram(cls, CLASS_KIND + 2) || GREF(int16_t, cls + CLASS_KIND) != KIND_ENEMY) {
        return RAC2_COPY_NOT_ENEMY;
    }

    const int16_t uid = GREF(int16_t, m + MOBY_UID);

    /* Without a tracked save id, a reward or a record the copy would drop or count nothing. */
    if (uid < 0 || uid >= UID_COUNT || (GREF(uint8_t, m + MOBY_REWARD) & 0x80u) != 0
        || record_of_uid[uid] < 0) {
        return RAC2_COPY_NOT_PLACED;
    }
    /* The record's block is the moby's pvars while the file is the one loaded. */
    const int32_t k = GREF(int32_t, record_at[uid] + RECORD_PVARS);
    const gaddr pvars = GREF(gaddr, m + MOBY_PVARS);
    uint32_t size = 0;

    /* A record with a block: the moby's pvars must be that block, or the file has changed. */
    if (k >= 0 && k < BLOBS_MAX) {
        /* Another address means the file in memory is not the one the level came from. */
        if (GREF(gaddr, blobs + BLOB_BYTES * (uint32_t)k) != pvars) {
            *stale = 1;
            return RAC2_COPY_UNKNOWN;
        }

        size = GREF(uint32_t, blobs + BLOB_BYTES * (uint32_t)k + 4u);
        *blob = (int16_t)k;
    } else if (pvars != 0) {
        /* No block in the record, yet the moby has pvars: the file has changed. */
        *stale = 1;
        return RAC2_COPY_UNKNOWN;
    }

    /* The port's table of classes never copied wins over the record. */
    if (listed(GREF(int16_t, m + MOBY_OCLASS))) {
        return RAC2_COPY_LISTED;
    }

    *detail =
        (uint8_t)(uid_marks[uid] | (bit(named, slot) ? RAC2_COPY_WHY_NAMED : 0u)
                  | (*blob >= 0 && bit(names_moby, (uint32_t)*blob) ? RAC2_COPY_WHY_NAMES : 0u));

    /* Any script, group or name mark makes it scripted. */
    if (*detail != 0) {
        return RAC2_COPY_SCRIPTED;
    }

    *size_out = (uint16_t)(size <= PVARS_MAX ? size : 0);

    return size > PVARS_MAX ? RAC2_COPY_NO_ROOM : RAC2_COPY_OK;
}

/* The scan for this load, made at the first ask. 0 when the file is not the level's now. */
static int scanned(const rac2_moby_table* t) {
    const gaddr ctx = LOAD_CONTEXT;
    const gaddr file = in_ram(ctx, 16) ? GREF(gaddr, ctx + CONTEXT_FILE) : 0;

    /* A scan of this load, table and file is reused; a failed one is tried again a tick later. */
    if (scan.valid != 0 && scan.loads == this_load() && scan.base == t->base
        && scan.dynamic == t->dynamic && scan.file == file
        && (scan.valid > 0 || scan.tick == this_tick())) {
        return scan.valid > 0;
    }

    memset(&scan, 0, sizeof scan);
    scan.loads = this_load();
    scan.tick = this_tick();
    scan.base = t->base;
    scan.dynamic = t->dynamic;
    scan.file = file;
    scan.valid = -1;
    const uint32_t placed = (t->dynamic - t->base) / MOBY_SIZE;

    /* No file, or more placed mobys than tracked: nothing can be judged. */
    if (file == 0 || !in_ram(file, 0xC0) || placed > PLACED_MAX) {
        return 0;
    }

    const gaddr blobs = section(file, SECTION_BLOBS);
    const gaddr inner = section(file, SECTION_INNER);

    memset(record_of_uid, 0xFF, sizeof record_of_uid);
    memset(record_at, 0, sizeof record_at);
    memset(uid_of_record, 0xFF, sizeof uid_of_record);
    memset(uid_marks, 0, sizeof uid_marks);
    memset(names_moby, 0, sizeof names_moby);
    memset(named, 0, sizeof named);
    int32_t records = 0;

    /* Without the pvar table or readable records the scan does not hold. */
    if (blobs == 0 || !read_records(file, &records)) {
        return 0;
    }

    read_groups(t, file, records);
    read_refs(file, blobs, t->base, t->dynamic);
    int stale = 0;

    /* Each placed slot is judged until one shows the file has changed. */
    for (uint32_t s = 0; s < placed && !stale; ++s) {
        scan.verdict[s] = judge(
            t->base + s * MOBY_SIZE, s, blobs, &scan.blob[s], &scan.size[s], &scan.detail[s], &stale
        );
    }

    /* The pointers into blocks (section 0x64: block, offset pairs to a negative block). */
    /* Each pair ends at the first negative block, at LIST_MAX, or when INNER_MAX are kept. */
    for (gaddr q = inner; q != 0 && in_ram(q, 8) && GREF(int32_t, q) >= 0
                          && q < inner + 8u * LIST_MAX && scan.inner_count < INNER_MAX;
         q += 8) {
        const int32_t k = GREF(int32_t, q), off = GREF(int32_t, q + 4);

        /* Only pointers into a tracked block within a copy's largest pvars are kept. */
        if (k < BLOBS_MAX && off >= 0 && off < (int32_t)PVARS_MAX) {
            scan.inner_blob[scan.inner_count] = (int16_t)k;
            scan.inner_offset[scan.inner_count] = (uint16_t)off;
            ++scan.inner_count;
        }
    }

    scan.valid = stale ? -1 : 1;

    return !stale;
}

int rac2_copy_check(const rac2_moby_table* t, gaddr moby) {
    /* A moby outside the table, or not on a slot's start, is not a moby of this level. */
    if (t == NULL || moby < t->base || moby >= t->end || (moby - t->base) % MOBY_SIZE != 0) {
        return RAC2_COPY_UNKNOWN;
    }

    /* Past the placed mobys every moby is one the game made. */
    if (moby >= t->dynamic) {
        return RAC2_COPY_NOT_PLACED;
    }

    /* Without a scan that holds nothing is known of the moby. */
    if (!scanned(t)) {
        return RAC2_COPY_UNKNOWN;
    }

    return scan.verdict[(moby - t->base) / MOBY_SIZE];
}

int rac2_copy_detail(const rac2_moby_table* t, gaddr moby) {
    return rac2_copy_check(t, moby) == RAC2_COPY_SCRIPTED
               ? scan.detail[(moby - t->base) / MOBY_SIZE]
               : 0;
}

/* The level's mobys as LoadLevelData leaves them (the boot program's words, the level's copy):
 * the first, the first past the placed ones, the end. */
#define TABLE_BASE OPENRAC_DATA(RAC2_g_mobyTableBase)
#define TABLE_DYNAMIC OPENRAC_DATA(RAC2_g_mobyTableBase + 4u)
#define TABLE_END OPENRAC_DATA(RAC2_g_mobyTableEnd)

/* LoadLevelData (func_L00_00300618; a level's own load, and its load again after a death): the
 * level's file read for the copies as the game has laid the level out from it. */
gaddr func_L00_00300618(int reload) {
    /* The level's gameplay file may get spare mobys beyond the disc's as it is decompressed. */
    rac2_pool_loading();
    gaddr heap = func_L00_00300618__game(reload);

    /* A raise past the room above the level: laid out again with the raise that fits. */
    if (rac2_pool_loaded(heap)) {
        rac2_pool_restore();
        rac2_pool_loading();
        heap = func_L00_00300618__game(reload);
        (void)rac2_pool_loaded(heap);
    }

    const rac2_moby_table t =
        {GREF(gaddr, TABLE_BASE), GREF(gaddr, TABLE_DYNAMIC), GREF(gaddr, TABLE_END)};

    /* Only a sane table is scanned; a forced rescan reads the file before the level reuses it. */
    if (t.base != 0 && t.dynamic >= t.base && t.end >= t.dynamic
        && (t.end - t.base) % MOBY_SIZE == 0) {
        scan.valid = 0;
        (void)scanned(&t);
    }

    return heap;
}

/* ---- The copies ---- */

/* The level's moby groups at run time (LoadLevelData lays them out from section 0x50): per group a
 * list of pool indices (from g_moby_pool_start, the table's base), the last with 0x8000, and the
 * highest group (GetFirstMobyInGroup, GetNextMobyInGroup, moby_count_group_not_in_state in
 * src/game/moby/moby_set_state.c). A squad's controller wakes, alerts and counts its members through the list,
 * so a copy that is not on it sleeps forever (0.4.1's copies: never drawn, never run). */
#define GROUP_LISTS OPENRAC_DATA(RAC2_ADDR(0x001EE5A0u))
#define GROUP_COUNT OPENRAC_DATA(RAC2_ADDR(0x001B1B78u))
#define MOBY_GROUP 0x21u
#define GROUP_NONE 0xFFu
#define GROUP_LAST 0x8000u
#define GROUP_MEMBERS_MAX 1024
#define GROUP_ROOM_BYTES 0x40000u

/* The lists the copies' groups were moved to, in room of the port's (one load's). */
static struct {
    /* The program load the moved lists belong to, their room, and the bytes of it taken. */
    uint32_t loads;
    gaddr room;
    uint32_t used;
} lists;

/* Puts copy `m` on its group's list, after the members: the list moved to the port's room with one
 * more entry. 0 when it has no group, or no room. */
static int join_group(const rac2_moby_table* t, gaddr m) {
    const uint32_t group = GREF(uint8_t, m + MOBY_GROUP);

    /* A moby with no group, or a group past the level's highest, has no list to join. */
    if (group == GROUP_NONE || (int32_t)group > GREF(int32_t, GROUP_COUNT)) {
        return 0;
    }

    /* A new load starts the room over: its lists are laid out again. */
    if (lists.loads != this_load()) {
        lists.loads = this_load();
        lists.used = 0;
    }

    const gaddr at = GROUP_LISTS + 4u * group;
    const gaddr list = GREF(gaddr, at);
    /* The level's own list, or one of ours (the port's room is past the game's RAM). */
    const int ours = lists.room != 0 && list >= lists.room && list < lists.room + GROUP_ROOM_BYTES;

    /* A list neither in RAM nor in the port's room can't be read. */
    if (list == 0 || (!ours && !in_ram(list, 2))) {
        return 0;
    }

    int n = 0;

    /* Count the members up to the one with the end mark. */
    while (n < GROUP_MEMBERS_MAX && (GREF(uint16_t, list + 2u * (uint32_t)n) & GROUP_LAST) == 0) {
        ++n;
    }

    /* No end mark within GROUP_MEMBERS_MAX: the list is not one to extend. */
    if (n >= GROUP_MEMBERS_MAX) {
        return 0;
    }

    ++n; /* the last, with its mark */
    const uint32_t bytes = ((uint32_t)(n + 1) * 2u + 15u) & ~15u;

    /* The room is taken on the first join of the program. */
    if (lists.room == 0) {
        /* Taken once for the program: the statics are never given back, and each level load asks again. */
        static gaddr block;

        /* The block is asked for once and kept for every load after. */
        if (block == 0) {
            block = openrac_guest_static(GROUP_ROOM_BYTES);
        }

        lists.room = block;
    }

    /* No room left: the copy stays off the list. */
    if (lists.room == 0 || lists.used + bytes > GROUP_ROOM_BYTES) {
        return 0;
    }

    const gaddr moved = lists.room + lists.used;

    lists.used += bytes;
    memmove(G(moved), G(list), 2u * (uint32_t)n);
    GREF(uint16_t, moved + 2u * (uint32_t)(n - 1)) &= (uint16_t)~GROUP_LAST;
    GREF(uint16_t, moved + 2u * (uint32_t)n) = (uint16_t)(((m - t->base) / MOBY_SIZE) | GROUP_LAST);
    GREF(gaddr, at) = moved;

    return 1;
}

/* Takes the moby of pool index `id` off every list moved to the port's room that names it (the last
 * left keeps the end mark); `why` is logged once a load. Only those lists have copies on them. */
static void drop_index(uint32_t id, const char* why) {
    const int32_t groups = GREF(int32_t, GROUP_COUNT);

    /* Every group's list is looked at; 0x1000 bounds a broken group count (assumed). */
    for (int32_t g = 0; g <= groups && g < 0x1000; ++g) {
        const gaddr list = GREF(gaddr, GROUP_LISTS + 4u * (uint32_t)g);

        /* Only lists moved to the port's room can hold a copy. */
        if (list < lists.room || list >= lists.room + lists.used) {
            continue;
        }

        int n = 0;

        /* Count the members up to the one with the end mark. */
        while (n < GROUP_MEMBERS_MAX + 1
               && (GREF(uint16_t, list + 2u * (uint32_t)n) & GROUP_LAST) == 0) {
            ++n;
        }

        /* No end mark found: the list is not one to change. */
        if (n >= GROUP_MEMBERS_MAX + 1) {
            continue;
        }

        ++n; /* the last, with its mark */

        /* The index is taken out wherever it is, but the list keeps at least one entry. */
        for (int j = 0; j < n && n > 1;) {
            const uint16_t e = GREF(uint16_t, list + 2u * (uint32_t)j);

            /* Another moby's entry stays. */
            if ((uint32_t)(e & ~GROUP_LAST) != id) {
                ++j;
                continue;
            }

            memmove(
                G(list + 2u * (uint32_t)j),
                G(list + 2u * (uint32_t)(j + 1)),
                2u * (uint32_t)(n - j - 1)
            );
            --n;
            GREF(uint16_t, list + 2u * (uint32_t)(n - 1)) |= (uint16_t)GROUP_LAST;
            static uint32_t told;

            /* One log line a load is enough to show the drop happens. */
            if (told != this_load()) {
                told = this_load();
                fprintf(
                    stderr,
                    "[info] moby groups: slot %u %s, off group %d's list\n",
                    (unsigned)id,
                    why,
                    (int)g
                );
            }
        }
    }
}

/* Whether the lists moved to the port's room are this load's and hold anything. */
static int lists_held(void) {
    return lists.room != 0 && lists.used != 0 && lists.loads == this_load();
}

/* The pool index of the slot `m`, or -1 when it is no slot of the table. */
static int32_t pool_index(gaddr m) {
    const gaddr base = GREF(gaddr, TABLE_BASE);

    /* No table, or an address not on a slot's start, has no pool index. */
    if (base == 0 || m < base || (m - base) % MOBY_SIZE != 0) {
        return -1;
    }

    return (int32_t)((m - base) / MOBY_SIZE);
}

/* A slot CreateMoby has given out (rac2_copy_slot_taken): a dead copy's index left on its
 * group's list named the new moby. The game never takes a moby off a list (its lists hold only
 * placed mobys, whose slots are never given out again), so it took the new one for a member of
 * the squad: the moby loop (BuildActiveMobyChain, func_002A08A0) chained it a second time, which
 * cut the mobys chained between the two out of that frame's updates (bolts and enemies frozen),
 * and the squad's controller ran its member code on it, writing an enemy's floats into a bolt's
 * pvars, whose update then read one as a pointer (Boldan, a crash at 0xBCF5FF88). Only the lists
 * moved to the port's room have copies; the copy's own entry, if it is one, is added after. */
void rac2_copy_slot_taken(gaddr m) {
    const int32_t id = pool_index(m);

    /* Without moved lists no copy's index can be left on one. */
    if (!lists_held() || id < 0) {
        return;
    }

    drop_index((uint32_t)id, "given out again");
}

/* Returns whether the `i`-th copy is still alive: live, with the save id it was made with. */
static int copy_alive(int i) {
    const gaddr m = made.moby[i];

    return GREF(uint8_t, m + MOBY_STATE) < 0x80 && GREF(int16_t, m + MOBY_UID) == made.uid[i];
}

/* Another program forgets the copies; so does a load of the same level after a death, which
 * leaves none of them (the pool laid out again): their room is free again. */
static void forget_old(void) {
    int alive = made.loads == this_load() ? 0 : -1;

    /* The copies are looked at only while this load may still have a live one. */
    for (int i = 0; alive == 0 && i < made.count; ++i) {
        alive = copy_alive(i);
    }

    /* A live copy, or a load with none made yet, keeps what is made. */
    if (alive > 0 || (alive == 0 && made.count == 0)) {
        return;
    }

    made.loads = this_load();
    made.count = 0;
    made.room_used = 0;
}

int rac2_copy_count(void) {
    forget_old();
    return made.count;
}

gaddr rac2_copy_at(int i, gaddr* orig) {
    forget_old();

    /* An index past the copies has none. */
    if (i < 0 || i >= made.count) {
        return 0;
    }

    /* The caller may not want the original. */
    if (orig != NULL) {
        *orig = made.orig[i];
    }

    return made.moby[i];
}

/* The index of the live copy at `moby` in this load's, -1 for none. */
static int copy_index(gaddr moby) {
    forget_old();

    /* Copies are few, so the record of this load is looked over in full. */
    for (int i = 0; i < made.count; ++i) {
        /* The slot was a copy; it counts only while that copy is alive. */
        if (made.moby[i] == moby) {
            return copy_alive(i) ? i : -1;
        }
    }

    return -1;
}

int rac2_copy_is(gaddr moby) {
    return copy_index(moby) >= 0;
}

/* Whether the spawned slot `m` on a list is still the copy that joined it: a live copy of this load,
 * of the class it was made of (a slot given out again to another class is not). */
static int member_ok(gaddr m) {
    /* Copies are few, so the record of this load is looked over in full. */
    for (int i = 0; i < made.count; ++i) {
        /* A slot given out again to another class is no longer the copy. */
        if (made.moby[i] == m) {
            return copy_alive(i) && GREF(int16_t, m + MOBY_OCLASS) == made.oclass[i];
        }
    }

    return 0;
}

void rac2_copy_groups_tidy(void) {
    /* Without moved lists there is nothing to tidy. */
    if (!lists_held()) {
        return;
    }

    forget_old();
    const gaddr base = GREF(gaddr, TABLE_BASE);
    const gaddr dynamic = GREF(gaddr, TABLE_DYNAMIC);

    /* No table, or a broken one, means no level to tidy. */
    if (base == 0 || dynamic < base) {
        return;
    }

    const int32_t groups = GREF(int32_t, GROUP_COUNT);

    /* Every group's list is looked at; 0x1000 bounds a broken group count (assumed). */
    for (int32_t g = 0; g <= groups && g < 0x1000; ++g) {
        const gaddr list = GREF(gaddr, GROUP_LISTS + 4u * (uint32_t)g);

        /* Only lists moved to the port's room can hold a copy. */
        if (list < lists.room || list >= lists.room + lists.used) {
            continue;
        }

        /* Each entry past the placed mobys must be its copy still. One that is not is taken off
         * (drop_index walks every list) and the walk starts again; a list of one entry is left
         * whole, as drop_index leaves it. Each drop shrinks the list, so the walk ends. */
        for (int n = 0; n < GROUP_MEMBERS_MAX + 1; ++n) {
            const uint16_t e = GREF(uint16_t, list + 2u * (uint32_t)n);
            const uint32_t id = e & ~GROUP_LAST;
            const gaddr m = base + id * MOBY_SIZE;

            /* A spawned entry that is no live copy is dropped, unless it is the only entry. */
            if (m >= dynamic && !member_ok(m) && !(n == 0 && (e & GROUP_LAST) != 0)) {
                drop_index(id, GREF(uint8_t, m + MOBY_STATE) >= 0x80 ? "dead" : "of another moby");
                n = -1;
                continue;
            }

            /* The end mark is the list's last entry. */
            if ((e & GROUP_LAST) != 0) {
                break;
            }
        }
    }
}

void rac2_copy_gone(gaddr m) {
    const int32_t id = pool_index(m);

    /* Only a moby that has left the live states, with moved lists to clear, is looked at. */
    if (!lists_held() || id < 0 || GREF(uint8_t, m + MOBY_STATE) < 0x80) {
        return;
    }

    /* Only this load's copies were put on a list. */
    for (int i = 0; i < made.count; ++i) {
        /* The moby is one of this load's copies: its index leaves every moved list. */
        if (made.moby[i] == m && made.loads == this_load()) {
            drop_index((uint32_t)id, "dead");
            return;
        }
    }
}

gaddr rac2_copy_pvars(gaddr moby, uint32_t* bytes) {
    const int i = copy_index(moby);

    /* A slot that is no longer the copy, or a copy without its own pvars, has none to give. */
    if (i < 0 || GREF(int16_t, moby + MOBY_OCLASS) != made.oclass[i]
        || GREF(gaddr, moby + MOBY_PVARS) != made.pvars[i] || made.pvars[i] == 0) {
        return 0;
    }

    /* The caller may not want the size. */
    if (bytes != NULL) {
        *bytes = made.bytes[i];
    }

    return made.pvars[i];
}

/* The pool's free slots: each one given back (0xFE), and every one from the first never used on
 * (0xFF: CreateMoby moves that mark up as it takes one). */
static int free_slots(const rac2_moby_table* t) {
    int n = 0;

    /* Free slots are counted from the first slot past the placed mobys. */
    for (gaddr m = t->dynamic; m < t->end; m += MOBY_SIZE) {
        const uint8_t state = GREF(uint8_t, m + MOBY_STATE);

        /* From the first never used slot on, every slot is free. */
        if (state == STATE_UNUSED) {
            return n + (int)((t->end - m) / MOBY_SIZE);
        }

        n += state == STATE_FREE;
    }

    return n;
}

/* The ground under the point (x, y, z): its height, or 0 for none (coll_probe_ground_height_below,
 * func_002A89A8, from `over` above the point). */
static float ground(float x, float y, float z, float over) {
    GFRAME(point, 16);
    GREF(float, point) = x;
    GREF(float, point + 4u) = y;
    GREF(float, point + 8u) = z;
    GREF(float, point + 12u) = 0.0f;

    return func_002A89A8(point, 0, over);
}

/* CollLine's result (D_001BAF80): +0x18 the moby it hit (0 for the level), +0x20 the hit point. */
#define COLL_RESULT OPENRAC_DATA(RAC2_ADDR(0x001BAF80u))
#define COLL_HIT_MOBY 0x18u
#define COLL_HIT_POINT 0x20u
/* The mobys a line is tried past before it counts as blocked, and how far past each hit it goes on. */
#define LINE_PAST_MOBYS 8
#define LINE_NUDGE 0.05f

/* Whether a wall of the level stands on the line between two points (CollLine, func_002761F8; the
 * moby `ignore` passed over). A moby on the line is passed over too, a few (the original's own
 * parts stand around it: a trooper's torso blocked every line from its legs). */
static int blocked(const float a[3], const float b[3], gaddr ignore) {
    GFRAME(line, 32);

    /* The line's two points, each a padded vector of four floats. */
    for (unsigned c = 0; c < 3; ++c) {
        GREF(float, line + 4u * c) = a[c];
        GREF(float, line + 16u + 4u * c) = b[c];
    }

    GREF(float, line + 12u) = 0.0f;
    GREF(float, line + 28u) = 0.0f;

    /* A line is tried past a few mobys; past LINE_PAST_MOBYS it counts as blocked. */
    for (int tries = 0; tries <= LINE_PAST_MOBYS; ++tries) {
        /* Nothing on the line: it is open. */
        if (func_002761F8(line, line + 16u, 0, ignore, 0) == 0) {
            return 0;
        }

        const gaddr hit = GREF(gaddr, COLL_RESULT + COLL_HIT_MOBY);

        /* The level's own geometry, or the moby passed over, blocks the line. */
        if (hit == 0 || hit == ignore) {
            return 1;
        }
        /* On from a little past the hit, past the moby it hit. */
        ignore = hit;
        float step[3], length = 0.0f;

        /* The line's direction and length, to step a little past the hit. */
        for (unsigned c = 0; c < 3; ++c) {
            step[c] = b[c] - a[c];
            length += step[c] * step[c];
        }

        length = sqrtf(length);

        /* The next try starts LINE_NUDGE past the hit point, along the line. */
        for (unsigned c = 0; c < 3; ++c) {
            const float on = length > 0.0f ? step[c] / length * LINE_NUDGE : 0.0f;

            GREF(float, line + 4u * c) = GREF(float, COLL_RESULT + COLL_HIT_POINT + 4u * c) + on;
        }
    }

    return 1;
}

/* A moby that carries what stands on it (the header's moving platforms): flag 0x20 of its +0x34
 * and a motion record, its pvars' third word (moby_get_private_value_2, func_002AD0B0). */
#define MOBY_FLAGS 0x34u
#define FLAG_CARRIES 0x20u
#define CARRIER_MOTION 0x08u
/* The rider's probe for its platform: from this far above the point to this far below. */
#define RIDE_PROBE_ABOVE 2.0f
#define RIDE_PROBE_BELOW 3.0f

/* Returns whether `m` is a live moby that carries what stands on it, with a motion record. */
static int carrier(gaddr m) {
    /* Only a live moby flagged as a carrier, with a motion record, carries riders. */
    if (m == 0 || !in_ram(m, MOBY_SIZE) || GREF(uint8_t, m + MOBY_STATE) >= 0x80
        || (GREF(uint16_t, m + MOBY_FLAGS) & FLAG_CARRIES) == 0) {
        return 0;
    }

    const gaddr pvars = GREF(gaddr, m + MOBY_PVARS);

    return pvars != 0 && in_ram(pvars, CARRIER_MOTION + 4u)
           && GREF(gaddr, pvars + CARRIER_MOTION) != 0;
}

/* The moving platform under the point (x, y, z), 0 for the level's ground or none (CollLine down,
 * as the riders probe: entity_ride_platform_snap_height). `ignore` and a few other mobys on the
 * way down are passed over (an original's own parts, a neighbour), as blocked() passes them. */
static gaddr platform_under(float x, float y, float z, gaddr ignore) {
    GFRAME(line, 32);
    GREF(float, line) = x;
    GREF(float, line + 4u) = y;
    GREF(float, line + 8u) = z + RIDE_PROBE_ABOVE;
    GREF(float, line + 12u) = 0.0f;
    GREF(float, line + 16u) = x;
    GREF(float, line + 20u) = y;
    GREF(float, line + 24u) = z - RIDE_PROBE_BELOW;
    GREF(float, line + 28u) = 0.0f;

    /* The probe goes on down past a few mobys; past LINE_PAST_MOBYS no platform is found. */
    for (int tries = 0; tries <= LINE_PAST_MOBYS; ++tries) {
        /* Nothing under the point within the probe: no platform. */
        if (func_002761F8(line, line + 16u, 0, ignore, 0) == 0) {
            return 0;
        }

        const gaddr hit = GREF(gaddr, COLL_RESULT + COLL_HIT_MOBY);

        /* The level's own ground, or the moby passed over, is no platform. */
        if (hit == 0 || hit == ignore) {
            return 0;
        }

        /* A moby that carries its riders is the platform. */
        if (carrier(hit)) {
            return hit;
        }
        /* On down from a little under the hit, past the moby it hit. */
        ignore = hit;
        const float below = GREF(float, COLL_RESULT + COLL_HIT_POINT + 8u) - LINE_NUDGE;

        /* Past the probe's bottom there is nothing more to find. */
        if (!(below > z - RIDE_PROBE_BELOW)) {
            return 0;
        }

        GREF(float, line + 8u) = below;
    }

    return 0;
}

/* Whether the `size` bytes of pvars at `pvars` name a moving platform: a rider that has found its
 * own and keeps its place on it there. */
static int rides(const rac2_moby_table* t, gaddr pvars, uint32_t size) {
    /* Pvars outside RAM name nothing. */
    if (pvars == 0 || !in_ram(pvars, size)) {
        return 0;
    }

    /* Every word of the pvars is tried as a moby's address. */
    for (uint32_t off = 0; off + 4u <= size; off += 4u) {
        const gaddr v = GREF(gaddr, pvars + off);

        /* A word naming a slot of the table that carries riders is a platform the rider keeps. */
        if (v >= t->base && v < t->end && (v - t->base) % MOBY_SIZE == 0 && carrier(v)) {
            return 1;
        }
    }

    return 0;
}

/* A number in [0, 1) from three, the same on every machine. */
static float unit_hash(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h =
        a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u ^ (c + 0x165667B1u) * 0xC2B2AE3Du;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;

    return (float)(h >> 8) / 16777216.0f;
}

/* Returns whether a live moby of class `oclass` stands within `gap` of `at`. */
static int crowded(const rac2_moby_table* t, int16_t oclass, const float at[3], float gap) {
    /* Every slot is looked at, placed and spawned alike. */
    for (gaddr m = t->base; m < t->end; m += MOBY_SIZE) {
        /* Only live mobys of the same class keep a copy away. */
        if (GREF(uint8_t, m + MOBY_STATE) >= 0x80 || GREF(int16_t, m + MOBY_OCLASS) != oclass) {
            continue;
        }

        const float dx = at[0] - GREF(float, m + MOBY_POS);
        const float dy = at[1] - GREF(float, m + MOBY_POS + 4u);
        const float dz = at[2] - GREF(float, m + MOBY_POS + 8u);

        /* Within `gap` across and up or down, the spot is taken. */
        if (dx * dx + dy * dy < gap * gap && fabsf(dz) < gap) {
            return 1;
        }
    }

    return 0;
}

/* A clear spot for copy `index` of `orig` (the header's rules), into `out`: 1, or 0 for none. */
static int find_spot(const rac2_moby_table* t, gaddr orig, int index, float out[3]) {
    const float x = GREF(float, orig + MOBY_POS), y = GREF(float, orig + MOBY_POS + 4u),
                z = GREF(float, orig + MOBY_POS + 8u);
    const float floor0 = ground(x, y, z, 1.0f);

    /* No ground under the original, or one far below its feet, gives no floor to copy onto. */
    if (!(floor0 > 0.0f) || z - floor0 < SPOT_BELOW_FLOOR) {
        return 0;
    }

    const float over = z - floor0;
    /* One on a moving platform is not copied; the copy of one on the ground stands on none. */
    const gaddr platform = platform_under(x, y, z, orig);

    /* An original on a moving platform is not copied. */
    if (platform != 0) {
        return 0;
    }

    const uint32_t uid = (uint16_t)GREF(int16_t, orig + MOBY_UID);

    /* The rings out from SPOT_NEAR, then the close one (a guard in a narrow cell), then the last
     * one at its side, apart from none (a guard walled in on a ledge). */
    /* SPOT_TRIES tries a ring, over SPOT_RINGS rings out and the close and side rings. */
    for (int attempt = 0; attempt < SPOT_TRIES * (SPOT_RINGS + 2); ++attempt) {
        const int ring = attempt / SPOT_TRIES;
        const int tight = ring >= SPOT_RINGS;
        const int last = ring == SPOT_RINGS + 1;

        const float angle = (float)(index * SPOT_COPY_STRIDE + attempt) * SPOT_STEP
                            + unit_hash(uid, (uint32_t)index, (uint32_t)attempt) * SPOT_JITTER;
        const float spread = unit_hash(uid, (uint32_t)index, 100u + (uint32_t)attempt);

        const float r = last    ? SPOT_SIDE
                        : tight ? SPOT_CLOSE + spread * SPOT_CLOSE_RANGE
                                : SPOT_NEAR + (float)ring * SPOT_RANGE + spread * SPOT_RANGE;
        const float cx = x + r * cosf(angle), cy = y + r * sinf(angle);
        const float from[3] = {x, y, floor0 + SPOT_LINE_HEIGHT};
        const float to[3] = {cx, cy, floor0 + SPOT_LINE_HEIGHT};

        /* A wall between the original and the spot: try the next one. */
        if (blocked(from, to, orig)) {
            continue;
        }

        const float floor = ground(cx, cy, floor0 + SPOT_PROBE_HEIGHT, 1.0f);

        /* No floor there, or one too far above or below the original's: try the next one. */
        if (!(floor > 0.0f) || fabsf(floor - floor0) > SPOT_FLOOR_TOLERANCE) {
            continue;
        }

        const float at[3] = {cx, cy, floor + over};

        /* A moving platform under the spot: try the next one. */
        if (platform_under(at[0], at[1], at[2], orig) != platform) {
            continue;
        }

        const float gap = tight ? SPOT_CLOSE_GAP : SPOT_GAP;

        /* Too near a moby of its class, except at the last ring: try the next one. */
        if (!last && crowded(t, GREF(int16_t, orig + MOBY_OCLASS), at, gap)) {
            continue;
        }

        memcpy(out, at, sizeof at);
        return 1;
    }

    return 0;
}

/* The fields a copy keeps of its own slot: offset and bytes. */
static const struct {
    uint32_t at, bytes;
} own_fields[] = {
    {MOBY_PVARS, 4},
    {MOBY_SOUND, 2},
    {MOBY_SPAWNED, 8},
    {MOBY_SLOT, 4},
};

/* The most parts a copied moby may have. */
#define PARTS_MAX 6

/* Whether `m` is a live moby of the table's. */
static int live_moby(const rac2_moby_table* t, gaddr m) {
    return m >= t->base && m < t->end && (m - t->base) % MOBY_SIZE == 0
           && GREF(uint8_t, m + MOBY_STATE) < 0x80;
}

/* The bytes of pvars at a moby of the table's: a placed one's from the scan, a spawned one's its
 * slot's. */
static uint32_t pvars_size(const rac2_moby_table* t, gaddr m) {
    /* A spawned moby's pvars are the 0x80 bytes CreateMoby gives its slot. */
    if (m >= t->dynamic) {
        return SLOT_PVARS;
    }

    const uint32_t i = (m - t->base) / MOBY_SIZE;

    return i < PLACED_MAX ? scan.size[i] : 0;
}

/* Whether the pvars of the moby at `m` name `who`. */
static int names(const rac2_moby_table* t, gaddr m, gaddr who) {
    const gaddr pvars = GREF(gaddr, m + MOBY_PVARS);
    const uint32_t size = pvars_size(t, m);

    /* Pvars outside RAM name nothing. */
    if (pvars == 0 || !in_ram(pvars, size)) {
        return 0;
    }

    /* Every word of the pvars is tried against `who`. */
    for (uint32_t off = 0; off + 4u <= size; off += 4u) {
        /* Any word equal to `who` names it. */
        if (GREF(gaddr, pvars + off) == who) {
            return 1;
        }
    }

    return 0;
}

/* The parts of `orig` (the header's rules) into `parts`: their count, or -1 when it may not be
 * copied (it names a spawned moby another moby names too, or more than PARTS_MAX). */
static int parts_of(const rac2_moby_table* t, gaddr orig, gaddr parts[PARTS_MAX]) {
    const gaddr hero = GREF(gaddr, OPENRAC_DATA(RAC2_g_pHeroMoby));
    int n = 0;

    /* The original's and then each part's pvars, for the spawned mobys they name. */
    for (int at = -1; at < n; ++at) {
        const gaddr owner = at < 0 ? orig : parts[at];
        const gaddr pvars = GREF(gaddr, owner + MOBY_PVARS);
        const uint32_t size = pvars_size(t, owner);

        /* Pvars outside RAM name no part. */
        if (pvars == 0 || !in_ram(pvars, size)) {
            continue;
        }

        /* Every word of the pvars is tried as a part's address. */
        for (uint32_t off = 0; off + 4u <= size; off += 4u) {
            const gaddr v = GREF(gaddr, pvars + off);

            /* Only a live spawned moby, not the hero or the original, can be a part. */
            if (v < t->dynamic || v == hero || v == orig || !live_moby(t, v)) {
                continue;
            }

            int known = 0;

            /* A part named twice is kept once. */
            for (int j = 0; j < n; ++j) {
                known |= parts[j] == v;
            }

            /* Already a part: look at the next word. */
            if (known) {
                continue;
            }

            /* More parts than PARTS_MAX: the moby is not copied. */
            if (n >= PARTS_MAX) {
                return -1;
            }

            parts[n++] = v;
        }
    }

    /* Each one the original's own: no other moby's pvars name it. */
    /* Every other live moby is checked for naming a part. */
    for (gaddr m = t->base; n > 0 && m < t->end; m += MOBY_SIZE) {
        int ours = m == orig;

        /* The original and its parts may name each other. */
        for (int j = 0; j < n; ++j) {
            ours |= parts[j] == m;
        }

        /* The original, a part, or a dead moby does not count. */
        if (ours || GREF(uint8_t, m + MOBY_STATE) >= 0x80) {
            continue;
        }

        /* A part another moby names is shared, so the original is not copied. */
        for (int j = 0; j < n; ++j) {
            /* A part named by this moby is shared. */
            if (names(t, m, parts[j])) {
                return -1;
            }
        }
    }

    return n;
}

/* Whether `off` is one of the fields a copy keeps of its own slot. */
static int own_field(uint32_t off) {
    /* The list of own fields is short, so it is looked over in full. */
    for (unsigned i = 0; i < sizeof own_fields / sizeof own_fields[0]; ++i) {
        /* An offset inside one of the fields is the slot's own. */
        if (off >= own_fields[i].at && off < own_fields[i].at + own_fields[i].bytes) {
            return 1;
        }
    }

    return 0;
}

/* What a copy and its parts were taken from and are: each moby, and its pvars and their bytes. */
typedef struct {
    /* How many mobys the set holds: the original first, then its parts. */
    int n;
    gaddr from[1 + PARTS_MAX], to[1 + PARTS_MAX];
    gaddr pvars_from[1 + PARTS_MAX], pvars_to[1 + PARTS_MAX];
    uint32_t pvars_bytes[1 + PARTS_MAX];
} copy_set;

/* The words of `bytes` at `at` (a record when `record`, its slot's own fields left alone) that name
 * one of the set's originals name its copy, and those that point into an original's pvars (the
 * game keeps lists in them: a joint modifier's node, which the record's list at +0x64 names, and
 * which a copy linking the original's node into its own list made a loop of) point into the
 * copy's. */
static void rename_mobys(gaddr at, uint32_t bytes, int record, const copy_set* set) {
    /* Every word of the block is looked at. */
    for (uint32_t off = 0; at != 0 && off + 4u <= bytes; off += 4u) {
        /* A record's own slot fields keep their values. */
        if (record && own_field(off)) {
            continue;
        }

        const gaddr v = GREF(gaddr, at + off);

        /* A word may name an original of the set, or point into one's pvars. */
        for (int j = 0; j < set->n; ++j) {
            /* A word naming an original names its copy. */
            if (v == set->from[j]) {
                GREF(gaddr, at + off) = set->to[j];
                break;
            }

            const gaddr pv = set->pvars_from[j];

            /* A word pointing into an original's pvars points into the copy's. */
            if (pv != 0 && set->pvars_to[j] != 0 && v >= pv && v < pv + set->pvars_bytes[j]) {
                GREF(gaddr, at + off) = v - pv + set->pvars_to[j];
                break;
            }
        }
    }
}

/* Takes the original's record into the slot at `m`, but what is its slot's own, moved by `delta`. */
static void take_record(gaddr m, gaddr orig, const float delta[3]) {
    uint8_t own[MOBY_SIZE];

    memcpy(own, G(m), MOBY_SIZE);
    memcpy(G(m), G(orig), MOBY_SIZE);

    /* The slot's own fields get back what CreateMoby gave them. */
    for (unsigned i = 0; i < sizeof own_fields / sizeof own_fields[0]; ++i) {
        memcpy(G(m + own_fields[i].at), own + own_fields[i].at, own_fields[i].bytes);
    }

    /* The position, and the bounding sphere's centre when it has a radius, move by `delta`. */
    for (unsigned c = 0; c < 3; ++c) {
        GREF(float, m + MOBY_POS + 4u * c) += delta[c];

        /* A sphere with no radius has no centre to move (assumed). */
        if (GREF(float, m + MOBY_SPHERE + 12u) > 0.0f) {
            GREF(float, m + MOBY_SPHERE + 4u * c) += delta[c];
        }
    }
}

/* A new slot of the class of the moby at `like`: 0 for none, or one left with no class. */
static gaddr new_slot(gaddr like) {
    const gaddr m = func_0029EFD0(GREF(int16_t, like + MOBY_OCLASS));

    /* No free slot in the pool. */
    if (m == 0) {
        return 0;
    }

    /* A class the level has not loaded: InitMobyFromClass leaves it with no class. */
    if (GREF(gaddr, m + MOBY_CLASS) == 0) {
        func_0029F338(m);
        return 0;
    }

    return m;
}

gaddr rac2_copy_make(const rac2_moby_table* t, gaddr orig, int index) {
    /* A bad index or a moby that may not be copied gets no copy. */
    if (index < 0 || rac2_copy_check(t, orig) != RAC2_COPY_OK) {
        return 0;
    }

    forget_old();
    gaddr parts[PARTS_MAX];
    const int nparts = parts_of(t, orig, parts);

    /* Shared parts, too many copies, or too few free slots past RESERVE: no copy. */
    if (nparts < 0 || made.count >= COPIES_MAX || free_slots(t) <= RESERVE + nparts) {
        return 0;
    }

    const int16_t k = scan.blob[(orig - t->base) / MOBY_SIZE];
    const uint32_t size = scan.size[(orig - t->base) / MOBY_SIZE];

    /* A rider that has found its platform: a copy would take its place on it. */
    if (rides(t, GREF(gaddr, orig + MOBY_PVARS), size)) {
        return 0;
    }

    const uint32_t room_need = size > SLOT_PVARS ? (size + 15u) & ~15u : 0;

    /* Pvars over a slot's 0x80 bytes need room of the port's. */
    if (room_need > 0) {
        /* The room is taken on the first copy of the program that needs it. */
        if (made.room == 0) {
            /* Taken once for the program, as the groups' room is. */
            static gaddr block;

            /* The block is asked for once and kept for every load after. */
            if (block == 0) {
                block = openrac_guest_static(ROOM_BYTES);
            }

            made.room = block;
        }

        /* No room left for these pvars: no copy. */
        if (made.room == 0 || made.room_used + room_need > ROOM_BYTES) {
            return 0;
        }
    }

    float spot[3];

    /* No clear spot near the original: no copy. */
    if (!find_spot(t, orig, index, spot)) {
        return 0;
    }
    /* The copy's slot and its parts', all or none. */
    gaddr from_mobys[1 + PARTS_MAX], to_mobys[1 + PARTS_MAX];
    from_mobys[0] = orig;

    /* The original's slot first, then one for each part. */
    for (int i = 0; i <= nparts; ++i) {
        /* Index 0 is the original; the rest are its parts. */
        if (i > 0) {
            from_mobys[i] = parts[i - 1];
        }

        to_mobys[i] = new_slot(from_mobys[i]);

        /* No slot for one of them: the slots taken so far are given back. */
        if (to_mobys[i] == 0) {
            /* Each slot taken so far is freed, last first. */
            while (--i >= 0) {
                func_0029F338(to_mobys[i]);
            }

            return 0;
        }
    }

    const gaddr m = to_mobys[0];
    float delta[3];

    /* How far the copy moves from the original, to move its parts the same way. */
    for (unsigned c = 0; c < 3; ++c) {
        delta[c] = spot[c] - GREF(float, orig + MOBY_POS + 4u * c);
    }

    /* Each slot takes its original's record, moved to the spot. */
    for (int i = 0; i <= nparts; ++i) {
        take_record(to_mobys[i], from_mobys[i], delta);
    }

    /* The copy stands on the spot itself. */
    for (unsigned c = 0; c < 3; ++c) {
        GREF(float, m + MOBY_POS + 4u * c) = spot[c];
    }

    const gaddr from = GREF(gaddr, orig + MOBY_PVARS);
    gaddr to = GREF(gaddr, m + MOBY_PVARS);

    /* Larger pvars go in the port's room, and the copy's pvars word names them. */
    if (room_need > 0) {
        to = made.room + made.room_used;
        made.room_used += room_need;
        GREF(gaddr, m + MOBY_PVARS) = to;
    }

    /* An original with pvars has them copied, then its inner pointers moved to the copy's. */
    if (from != 0 && to != 0 && size > 0) {
        memmove(G(to), G(from), size);

        /* The pointers into the block (section 0x64) point into the copy's. */
        /* Each pointer the file marks inside this block. */
        for (int i = 0; i < scan.inner_count; ++i) {
            const uint32_t off = scan.inner_offset[i];

            /* A pointer of another block, or past these pvars, is not this copy's. */
            if (scan.inner_blob[i] != k || off + 4u > size) {
                continue;
            }

            const gaddr v = GREF(gaddr, to + off);

            /* Only a pointer still inside the original's pvars is moved. */
            if (v >= from && v < from + size) {
                GREF(gaddr, to + off) = v - from + to;
            }
        }
    }

    /* The parts' pvars, in their slots' own 0x80 bytes; then the copy and its parts name each
     * other where the original and its parts did. */
    for (int i = 1; i <= nparts; ++i) {
        const gaddr part_from = GREF(gaddr, from_mobys[i] + MOBY_PVARS);
        const gaddr part_to = GREF(gaddr, to_mobys[i] + MOBY_PVARS);

        /* A part with no pvars, or a slot with none, has nothing to copy. */
        if (part_from != 0 && part_to != 0) {
            memmove(G(part_to), G(part_from), SLOT_PVARS);
        }
    }

    copy_set set;

    set.n = 1 + nparts;

    /* The set pairs each original with its copy, and their pvars. */
    for (int i = 0; i <= nparts; ++i) {
        set.from[i] = from_mobys[i];
        set.to[i] = to_mobys[i];
        set.pvars_from[i] = GREF(gaddr, from_mobys[i] + MOBY_PVARS);
        set.pvars_to[i] = GREF(gaddr, to_mobys[i] + MOBY_PVARS);
        set.pvars_bytes[i] = i == 0 ? size : SLOT_PVARS;
    }

    /* Each copy's record and pvars name the copies, not the originals. */
    for (int i = 0; i <= nparts; ++i) {
        rename_mobys(to_mobys[i], MOBY_SIZE, 1, &set);
        rename_mobys(set.pvars_to[i], set.pvars_bytes[i], 0, &set);
    }

    /* In the moby cells at its place, as a spawned moby is once placed (func_002A0F48 after the
     * place, as the game's spawners do): the cells near the hero are where the moby loop wakes a
     * sleeping enemy, so one in no cell sleeps forever. */
    /* Parts first, the copy last, each put in its cell. */
    for (int i = nparts; i >= 0; --i) {
        func_002A0F48(to_mobys[i]);
    }

    (void)join_group(t, m);
    made.moby[made.count] = m;
    made.orig[made.count] = orig;
    made.died[made.count] = 0;
    made.uid[made.count] = GREF(int16_t, m + MOBY_UID);
    made.oclass[made.count] = GREF(int16_t, m + MOBY_OCLASS);
    made.pvars[made.count] = to;
    made.bytes[made.count] = room_need > 0 ? room_need : SLOT_PVARS;
    ++made.count;

    return m;
}

/* ---- A copy's death ---- */

/* SetDeathBits (func_002A6C58; a mod's rac2.moby.record_death runs within, as
 * func_002A6C58__hooked): for a copy, the marks it leaves on the save id are put back after, so the
 * original's record is the level's own; its bolts, its experience and the kill streak are the
 * game's. */
int rac2_copy_trace;

void func_002A6C58(gaddr moby, int flags, int arg) {
    rac2_death_trace_death(moby, flags, arg);
    const int index = copy_index(moby);

    /* An original, or any moby that is no live copy: the game's death as it is. */
    if (index < 0) {
        /* The trace logs an original's death, to tell it from a copy's. */
        if (rac2_copy_trace) {
            fprintf(
                stderr,
                "PTRACE orig death 0x%X uid %d class %d\n",
                (unsigned)moby,
                (int)GREF(int16_t, moby + MOBY_UID),
                (int)GREF(int16_t, moby + MOBY_OCLASS)
            );
        }

        func_002A6C58__hooked(moby, flags, arg);
        return;
    }

    /* A copy dies once: a class that runs its death again (the save id's marks put back read to
     * it as alive) drops nothing more and counts no second kill. */
    if (made.died[index]) {
        return;
    }

    made.died[index] = 1;
    const int16_t uid = GREF(int16_t, moby + MOBY_UID);
    const int32_t map = GREF(int32_t, MAP_INDEX);
    const int known = uid >= 0 && uid < UID_COUNT && map >= 0 && map < 32;

    const gaddr nibble =
        known ? NIBBLES + (uint32_t)(uid >> 1) + NIBBLE_MAP_BYTES * (uint32_t)map : 0;
    const gaddr collected = known ? COLLECTED + COLLECTED_FIRST + (uint32_t)uid : 0;
    const gaddr checkpoint = known ? COLLECTED_CHECKPOINT + COLLECTED_FIRST + (uint32_t)uid : 0;

    const uint8_t kept[3] = {
        known ? GREF(uint8_t, nibble) : 0,
        known ? GREF(uint8_t, collected) : 0,
        known ? GREF(uint8_t, checkpoint) : 0,
    };
    const int32_t word_before = GREF(int32_t, RAC2_g_playerProgress + 0x1Cu);

    func_002A6C58__hooked(moby, flags, arg);

    /* The trace logs a copy's death, its bolts and the progress word before and after. */
    if (rac2_copy_trace) {
        fprintf(
            stderr,
            "PTRACE copy death 0x%X uid %d bolts %d word %d->%d\n",
            (unsigned)moby,
            (int)uid,
            (int)GREF(int16_t, moby + 0xB4u),
            (int)word_before,
            (int)GREF(int32_t, RAC2_g_playerProgress + 0x1Cu)
        );
    }

    /* A known save id gets its marks back, so the original's record stays the level's own. */
    if (known) {
        GREF(uint8_t, nibble) = kept[0];
        GREF(uint8_t, collected) = kept[1];
        GREF(uint8_t, checkpoint) = kept[2];
    }
}
