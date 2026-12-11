/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the level's mobys for the mods' world calls (game_host.h, openrac_game_play;
 * interface 1.9: a multiplayer mod shares the world, one game running it and the others showing
 * it). play.c puts these in its table.
 *
 * Slots and keys. A moby's slot is its index in the level's moby array (D_00160018, the level's
 * copy). A placed moby's key is its record in the level's gameplay file: LoadLevelGameplay skips
 * the records of killed or collected mobys and packs the rest, keeping each record's slot in
 * moby_index_by_file_order (D_L00_001ACB00, an s16 a record, -1 for one skipped), so the same
 * record has the same key on every machine whatever was killed. The placed mobys are the slots
 * below level_mobys_end (D_0016001C); the rest are spawned (CreateMoby) and have no key. The keys
 * are read once a moby array (boot.c's generation): a respawn rebuilds it, and the slots move.
 *
 * The gate. UpdateMobys (crash_state.c) asks rac1_moby_gate before and after each moby's update;
 * the mods' loader answers (openrac_game_moby_update). Before an update, a mod may have the hero
 * stand in elsewhere for it (stand_in): his position (Hero.motion.pos at +0x80, the ground point
 * at +0xC0 and the body's centre at +0xD0 moved by the same step) and his moby (+0x2080) are
 * another player's for that update, and put back after it, with the bolts it gave (gBolts): an
 * enemy then chases, aims at and hits that player's figure, and a bolt flies to it. Whatever else
 * the update does to the hero stays off this game's (hero_grab.c).
 *
 * Hits. The game posts a hit to a moby in a ring of 64 records (D_L00_00178200, 0x40 bytes: the
 * position, the velocity, the attacker at +0x20, the mask at +0x24, the damage at +0x2C, the victim
 * at +0x34), the victim keeping the record's index at +0xA4 (0xFF none), through PostHitMessage
 * (func_L00_0025AC00) and record_moby_hit (func_L00_0025AAC0), which hand over here (libraries.tsv,
 * wrap). A record written is told to the mods (openrac_game_moby_hit), which may take it back:
 * the victim's index cleared, so MobyGetHitMessage finds nothing. post_hit posts one through the
 * game's own PostHitMessage, unwatched.
 *
 * Eyes. The tick's run list (moby_pool.c) runs a moby near the camera (its update distance at
 * +0x30); the eyes set here count as the camera too, so the mobys near another player run in the
 * game that runs the world.
 */
#include <math.h>
#include <string.h>

#include "camera_script.h"
#include "rac1.h"

/* The moby array and the end of its placed part (each level's copy), the file-order table. */
#define MOBY_ARRAY RAC1_ADDR(0x00160018u)
#define MOBY_PLACED_END RAC1_ADDR(0x0016001Cu)
#define FILE_ORDER OPENRAC_LDATA(0, RAC1_LADDR(00, 0x001ACB00u))
/* The moby context (select_moby_context, func_L00_00235FF8): 0 the level's mobys, 1 the pause
 * menu's own, whose array then sits in the level's pointers while the level's wait in the alt_
 * ones. */
#define CONTEXT OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015F808u))
#define ALT_ARRAY OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015FB28u))
#define ALT_PLACED_END OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015FB2Cu))
/* The hit ring. */
#define HIT_RING OPENRAC_LDATA(0, RAC1_LADDR(00, 0x00178200u))
/* The hero (play.c): his motion's position, ground point and body centre, his moby; the bolts. */
#define HERO RAC1_ADDR(0x0013F450u)
#define HERO_MOBY (HERO + 0x2080u)
#define HERO_STATE (HERO + 0x2084u)
#define HERO_HEALTH (HERO + 0x22A8u)
/* His item slots (figure_items.h): each a piece's moby and a second part's. */
#define HERO_PIECES (HERO + 0x1090u)
#define HERO_PIECE_SIZE 0x50u
#define HERO_PIECE_SLOTS 7
#define BOLTS RAC1_ADDR(0x0015EE98u)
/* The camera's position (the renderer's, render_native.c). */
#define CAMERA_POSITION RAC1_ADDR(0x00187180u)

/* A moby's fields (include/moby.h), its class's type, and a hit record's fields (above). */
enum {
    MOBY_POS = 0x10,
    MOBY_PVARS = 0x78,
    MOBY_STATE = 0x20,
    MOBY_ALPHA = 0x23,
    MOBY_CLASS = 0x24,
    MOBY_SCALE = 0x2C,
    MOBY_DIST = 0x30,
    MOBY_DRAWN = 0x31,
    MOBY_DRAW_DIST = 0x32,
    MOBY_MODE = 0x34,
    MOBY_OCCLUSION = 0x36,
    MOBY_ROT = 0x40,
    MOBY_FRAME = 0x50,
    MOBY_NEXT_FRAME = 0x51,
    MOBY_SEQ = 0x52,
    MOBY_TARGET_SEQ = 0x53,
    MOBY_ANIM_TIME = 0x54,
    MOBY_ANIM_SPEED = 0x58,
    MOBY_UPDATE = 0x74,
    MOBY_COLLISION_OFF = 0x98,
    MOBY_HIT = 0xA4,
    MOBY_OCLASS = 0xA6,
    MOBY_MISSION = 0xB0,
    MOBY_UID = 0xB2, /* u16 save_id: the record's spawn id (uid) */
    MOBY_SIZE = 0x100,
    CLASS_TYPE = 0x46,
    HIT_SIZE = 0x40,
    HIT_ATTACKER = 0x20,
    HIT_MASK = 0x24,
    HIT_DAMAGE = 0x2C,
    HIT_VICTIM = 0x34
};

/* A class whose type is a creature (enemies, people: moby.h). */
#define TYPE_CREATURE 5
/* openrac_moby's flags (openrac_mod.h). */
#define FLAG_UPDATES 0x1u
#define FLAG_PLACED 0x4u
#define FLAG_CREATURE 0x8u
#define FLAG_DEAD 0x10u
#define FLAG_SCENE 0x20u
#define FLAG_HIDDEN 0x40u
#define FLAG_DRAWN 0x80u
/* The mode bits that keep a moby from being drawn (MobyProc: render_native.c). */
#define MODE_HIDDEN 0x81u
/* A placed moby deleted (DeleteMoby): its slot is never used again in the level load. */
#define STATE_DELETED 0xFDu
/* The most records a level's file has that the keys follow, and eyes. */
#define KEYS_MAX 32768
#define EYES_MAX 8

static int16_t key_of[KEYS_MAX];  /* by slot: its key, -1 none */
static int16_t slot_of[KEYS_MAX]; /* by key: its slot, -1 none */
/* The moby generation the keys were read for, and the array base and generation the slot count
 * was measured for, with that count (array_slots). Game thread only. */
static uint32_t keys_load = 0xFFFFFFFFu;
static uint32_t array_load = 0xFFFFFFFFu;
static gaddr array_limit_base;
static int32_t array_limit_slots;

/* The last deletion seen of each slot (DeleteMoby, below): whose update did it, or a mod. */
static struct {
    int32_t by;       /* The slot whose update deleted it, or -1. */
    int32_t by_class; /* That moby's class, or -1. */
    int16_t oclass;   /* The deleted moby's class. */
    uint8_t by_mod;   /* Whether a mod's kill deleted it. */
    uint8_t seen;     /* Whether a deletion was seen in this load. */
    uint32_t loads;   /* The moby generation the record is of. */
} deletions[KEYS_MAX];

static int killing; /* rac1_world_moby_kill's DeleteMoby under way */

/* The eyes a mod set (x, y, z each) and how many: other players the run list counts as cameras. */
static float eyes_xyz[EYES_MAX * 3];
static int eyes_count;

/* The stand-in: whether one is on, and what it put aside; the figure made solid for it. */
static struct {
    int on;                /* Whether a stand-in is on. */
    uint8_t motion[3][16]; /* The hero's position, ground point and body centre put aside. */
    gaddr moby;            /* The hero's moby put aside. */
    int32_t state;         /* The hero's state put aside. */
    gaddr solid;           /* The figure whose collision was turned on, or 0. */
} stand;

/* Returns 1 while a level runs (rac1_level_running). */
static int in_level(void) {
    return rac1_level_running();
}

/* Whether the level's mobys are the game's current ones (not the pause menu's). */
static int main_context(void) {
    return GREF(int, CONTEXT) == 0;
}

/* The level's moby array and the end of its placed part, whichever context is up. */
static gaddr array_base(void) {
    /* Under the pause menu the level's array waits in the alt_ pointers. */
    return main_context() ? GREF(gaddr, OPENRAC_DATA(MOBY_ARRAY)) : GREF(gaddr, ALT_ARRAY);
}

/* Returns how many placed mobys the level's array has, whichever context is up; 0 with none. */
static int32_t placed_count(void) {
    const gaddr base = array_base();

    /* Under the pause menu the level's end waits in the alt_ pointer. */
    const gaddr end =
        main_context() ? GREF(gaddr, OPENRAC_DATA(MOBY_PLACED_END)) : GREF(gaddr, ALT_PLACED_END);

    /* No array, or an end before it: no placed mobys. */
    return base != 0 && end > base ? (int32_t)((end - base) / MOBY_SIZE) : 0;
}

/* Cache the active context's actual moby-array length. The end marker is a state byte of 0xFF;
 * keeping this bound prevents host APIs from treating memory after a short level/pause array as
 * additional mobys when expanded mode raises the public slot ceiling. */
static int32_t array_slots(void) {
    /* The console's arena: the fixed 4096 slots as before, the mobys the game spawns past the end
     * marker included. */
    if (openrac_guest_ram_size <= GUEST_RAM_SIZE) {
        return 4096;
    }

    const gaddr base = array_base();
    const uint32_t load = rac1_moby_generation();

    /* Measured again only for another array or another load. */
    if (base != array_limit_base || load != array_load) {
        array_limit_base = base;
        array_load = load;
        array_limit_slots = 0;

        /* No array has no slots. */
        if (base != 0) {
            /* Up to the 0xFF end marker, at most KEYS_MAX slots. */
            while (array_limit_slots < KEYS_MAX
                   && GREF(uint8_t, base + (gaddr)array_limit_slots * MOBY_SIZE + MOBY_STATE)
                          != 0xFF) {
                ++array_limit_slots;
            }
        }
    }

    return array_limit_slots;
}

/* The game's moby calls (CreateMoby, DeleteMoby) work on the current context: the level's is put
 * up for them while the pause menu's is (and put back after). */
static int enter_level_context(void) {
    /* The level's context is up already: nothing to put back after. */
    if (main_context()) {
        return 0;
    }

    func_L00_00235FF8(0);

    return 1;
}

/* Puts the pause menu's context back when enter_level_context put the level's up (`entered`). */
static void leave_level_context(int entered) {
    /* Only what enter_level_context changed is changed back. */
    if (entered) {
        func_L00_00235FF8(1);
    }
}

/* The slots' keys for the level loaded now, read once a load. */
static void read_keys(void) {
    /* Read already for this load, or no array to read. */
    if (keys_load == rac1_moby_generation() || array_base() == 0) {
        return;
    }

    keys_load = rac1_moby_generation();
    memset(key_of, 0xFF, sizeof key_of);
    memset(slot_of, 0xFF, sizeof slot_of);
    const int32_t placed = placed_count();
    int32_t found = 0;

    /* Every placed moby has its record; the table runs on past the last for none. */
    for (int32_t record = 0; record < KEYS_MAX && found < placed; ++record) {
        const int16_t slot = GREF(int16_t, FILE_ORDER + 2u * (unsigned)record);

        /* -1 is a record skipped (killed or collected); others name a placed slot. */
        if (slot >= 0 && slot < placed) {
            key_of[slot] = (int16_t)record;
            slot_of[record] = slot;
            ++found;
        }
    }
}

/* Returns the slot of `moby` in the level's array, or -1 for an address that is not a slot's. */
int32_t rac1_moby_slot(gaddr moby) {
    const gaddr base = array_base();

    /* Before the array, no array, or not on a moby's start: no slot. */
    if (moby < base || base == 0 || (moby - base) % MOBY_SIZE != 0) {
        return -1;
    }

    const int32_t slot = (int32_t)((moby - base) / MOBY_SIZE);

    /* Past the array's slots is not one of its mobys. */
    return slot < array_slots() ? slot : -1;
}

/* Returns the live moby in `slot` of the level's array, or 0 for none. */
gaddr rac1_world_moby_at(int32_t slot) {
    /* Outside a level, or a slot outside the array: none. */
    if (!in_level() || slot < 0 || slot >= array_slots()) {
        return 0;
    }

    const gaddr base = array_base();
    const gaddr m = base + (gaddr)slot * MOBY_SIZE;

    /* Gone or free. */
    if (GREF(uint8_t, m + MOBY_STATE) >= 0x80) {
        return 0;
    }

    /* Past the array's end, which is the first 0xFF: a respawn leaves the spawned mobys of before
     * there as they were, looking alive, their grid cells cleared under them (DeleteMoby traps). */
    for (int32_t s = placed_count(); s < slot; ++s) {
        /* The end marker before the slot puts the slot past the array. */
        if (GREF(uint8_t, base + (gaddr)s * MOBY_SIZE + MOBY_STATE) == 0xFF) {
            return 0;
        }
    }

    return m;
}

/* Lists the level's mobys into `out` (at most `max`) and returns how many there are, which may be
 * more than `max`. */
int rac1_world_mobys(openrac_game_moby_state* out, int max) {
    /* Outside a level there are no mobys to list. */
    if (!in_level()) {
        return 0;
    }

    read_keys();
    const gaddr base = array_base();
    const int32_t placed = placed_count();
    const int32_t slots = array_slots();
    int n = 0;

    /* Slot by slot, to the end marker. */
    for (int32_t slot = 0; slot < slots; ++slot) {
        const gaddr m = base + (gaddr)slot * MOBY_SIZE;
        const uint8_t state = GREF(uint8_t, m + MOBY_STATE);

        /* 0xFF ends the array; other states past 0x80 are free or dead slots, of which a placed
         * one deleted is listed (dead: the mods learn of a kill from it, never from an absence). */
        if (state == 0xFF) {
            break;
        }

        /* Other free or dead slots are passed over. */
        if (state >= 0x80 && !(state == STATE_DELETED && slot < placed)) {
            continue;
        }

        /* Past `max` the mobys are counted but not written. */
        if (n < max) {
            openrac_game_moby_state* s = &out[n];
            const gaddr cls = GREF(gaddr, m + MOBY_CLASS);

            s->slot = slot;
            /* Only a placed moby has a key. */
            s->key = slot < placed ? key_of[slot] : -1;
            s->oclass = GREF(int16_t, m + MOBY_OCLASS);
            /* Each flag from its field; hidden by a mode bit or by an alpha of 0. */
            s->flags =
                (GREF(gaddr, m + MOBY_UPDATE) != 0 ? FLAG_UPDATES : 0u)
                | (slot < placed ? FLAG_PLACED : 0u) | (state >= 0x80 ? FLAG_DEAD : 0u)
                | (cls != 0 && GREF(uint16_t, cls + CLASS_TYPE) == TYPE_CREATURE ? FLAG_CREATURE
                                                                                 : 0u)
                | (rac1_scene_actor(m) ? FLAG_SCENE : 0u)
                | ((GREF(uint16_t, m + MOBY_MODE) & MODE_HIDDEN) != 0
                           || GREF(uint8_t, m + MOBY_ALPHA) == 0
                       ? FLAG_HIDDEN
                       : 0u)
                | (state < 0x80 && GREF(uint8_t, m + MOBY_DRAWN) != 0 ? FLAG_DRAWN : 0u);
            s->state = state;

            /* x, y and z of each. */
            for (unsigned i = 0; i < 3; ++i) {
                s->position[i] = GREF(float, m + MOBY_POS + 4u * i);
                s->rotation[i] = GREF(float, m + MOBY_ROT + 4u * i);
            }

            s->scale = GREF(float, m + MOBY_SCALE);
            /* As the hero's pose: a blend's target seq and the key it arrives at. */
            const uint8_t seq = GREF(uint8_t, m + MOBY_SEQ);
            const uint8_t target = GREF(uint8_t, m + MOBY_TARGET_SEQ);

            s->seq = target;
            s->next_frame = GREF(uint8_t, m + MOBY_NEXT_FRAME);
            /* While a blend is under way the frame is the key it arrives at, at time 0. */
            s->frame = seq != target ? s->next_frame : GREF(uint8_t, m + MOBY_FRAME);
            s->anim_time = seq != target ? 0.0f : GREF(float, m + MOBY_ANIM_TIME);
            s->anim_speed = GREF(float, m + MOBY_ANIM_SPEED);
        }

        ++n;
    }

    return n;
}

/* Returns the key of placed moby `moby`, or -1 for a spawned one or none. */
int32_t rac1_world_moby_key(gaddr moby) {
    /* Outside a level no address is a slot. */
    const int32_t slot = in_level() ? rac1_moby_slot(moby) : -1;

    /* Only a slot the key table covers has a key. */
    if (slot < 0 || slot >= KEYS_MAX) {
        return -1;
    }

    read_keys();

    return key_of[slot];
}

/* The spawn id (the record's uid, the game's save_id) of a placed moby of the level, -1 for
 * none. */
int32_t rac1_world_moby_uid(int32_t slot) {
    /* Only a placed slot in a running level has a record. */
    if (!in_level() || slot < 0 || slot >= placed_count()) {
        return -1;
    }

    const uint16_t uid = GREF(uint16_t, array_base() + (gaddr)slot * MOBY_SIZE + MOBY_UID);

    /* 0xFFFF is the record's "no uid". */
    return uid != 0xFFFFu ? uid : -1;
}

/* The mission a live moby of the level goes with (its byte at +0xB0), -1 for none. */
int32_t rac1_world_moby_mission(int32_t slot) {
    /* Only a slot of the array in a running level. */
    if (!in_level() || slot < 0 || slot >= array_slots()) {
        return -1;
    }

    const uint8_t mission = GREF(uint8_t, array_base() + (gaddr)slot * MOBY_SIZE + MOBY_MISSION);

    /* 0xFF is "no mission". */
    return mission != 0xFFu ? mission : -1;
}

/* The class of the moby at `moby` (its class field, +0xA6), whether or not the level's list
 * holds it: -1 outside a level, for 0, for an address whose field is past the game's RAM, or for
 * a class below 0. */
int32_t rac1_world_moby_class(gaddr moby) {
    /* No address, or one whose class field would be past the game's RAM. */
    if (!in_level() || moby == 0 || moby > openrac_guest_ram_size - (MOBY_OCLASS + 2u)) {
        return -1;
    }

    const int32_t oclass = GREF(int16_t, moby + MOBY_OCLASS);

    /* A negative class is none. */
    return oclass >= 0 ? oclass : -1;
}

/* Returns the slot of the live placed moby with `key`, or -1 for none. */
int32_t rac1_world_moby_slot(int32_t key) {
    /* Only a key the table covers, in a running level. */
    if (!in_level() || key < 0 || key >= KEYS_MAX) {
        return -1;
    }

    read_keys();
    const int32_t slot = slot_of[key];

    /* A key whose moby is gone names no slot. */
    return slot >= 0 && rac1_world_moby_at(slot) != 0 ? slot : -1;
}

/* Deletes `moby` through the game's DeleteMoby among the level's mobys, noted as a mod's kill. */
void rac1_world_moby_kill(gaddr moby) {
    /* A moby already dead or free is not deleted again. */
    if (moby != 0 && GREF(uint8_t, moby + MOBY_STATE) < 0x80) {
        const int entered = enter_level_context();

        killing = 1;
        func_0020D678(moby);
        killing = 0;
        leave_level_context(entered);
    }
}

/* The pieces in the hero's item slots a mod hid, by slot and part (0: none), and the load they are
 * of. update_hero_item_moby_flags shows every piece of his each tick, before the draw, and hides
 * the hand's only for the game's own reasons; the wrap below hides these again after it. */
static gaddr held_hidden[HERO_PIECE_SLOTS * 2];
static int16_t held_hidden_class[HERO_PIECE_SLOTS * 2]; /* its class then */
static uint32_t held_hidden_load;

/* Returns the piece index (slot * 2 + part) of `moby` in the hero's item slots, or -1. */
static int held_piece(gaddr moby) {
    /* Each slot's two parts. */
    for (int i = 0; i < HERO_PIECE_SLOTS * 2; ++i) {
        /* The part whose moby this is. */
        if (GREF(gaddr, HERO_PIECES + HERO_PIECE_SIZE * (uint32_t)(i / 2) + 4u * (uint32_t)(i % 2))
            == moby) {
            return i;
        }
    }

    return -1;
}

/* Hides or shows `moby` by its mode bits, and keeps it hidden in the hero's hand when it is one of
 * his pieces. Showing clears both hiding bits, hiding sets only bit 0x1. */
void rac1_world_moby_hide(gaddr moby, int hidden) {
    /* No moby to hide. */
    if (moby == 0) {
        return;
    }

    /* Showing forgets the piece; hiding records it below. */
    if (!hidden) {
        /* Shown again: forgotten wherever it was hidden, held now or not (a piece put away before
         * the mod showed it again, whose address the next piece in its slot may take). */
        for (int i = 0; i < HERO_PIECE_SLOTS * 2; ++i) {
            /* Every place it was kept hidden. */
            if (held_hidden[i] == moby) {
                held_hidden[i] = 0;
            }
        }
    }

    /* A dead or free moby is left alone. */
    if (GREF(uint8_t, moby + MOBY_STATE) >= 0x80) {
        return;
    }

    const uint16_t mode = GREF(uint16_t, moby + MOBY_MODE);

    GREF(uint16_t, moby + MOBY_MODE) =
        (uint16_t)(hidden ? mode | 0x1u : mode & (uint16_t)~MODE_HIDDEN);
    /* Only the level's own mobys, in a running level, can be the hero's pieces. */
    const int piece = in_level() && main_context() ? held_piece(moby) : -1;

    /* One of the hero's pieces: the wrap below keeps it hidden after the game shows it. */
    if (piece >= 0) {
        /* A new load forgets what an old one hid. */
        if (held_hidden_load != rac1_moby_generation()) {
            memset(held_hidden, 0, sizeof held_hidden);
            held_hidden_load = rac1_moby_generation();
        }

        held_hidden[piece] = hidden ? moby : 0;
        held_hidden_class[piece] = GREF(int16_t, moby + MOBY_OCLASS);
    }
}

/* update_hero_item_moby_flags (libraries.tsv, wrap): the game's, then the pieces a mod hid
 * hidden again, while each is still in the slot it was hidden in. One that left its slot (put
 * away, gone, or another item's piece made at its address) is forgotten: the game makes the next
 * item's pieces at the same addresses, which stayed hidden (the wrench, then every weapon,
 * flickering) until the mod showed the old piece again. A piece taken out again is shown, unless
 * the mod hides it again. */
void func_L00_00233950(void) {
    func_L00_00233950__game();

    /* What was hidden in an earlier load is not this load's. */
    if (held_hidden_load != rac1_moby_generation()) {
        return;
    }

    /* Each piece a mod hid. */
    for (int i = 0; i < HERO_PIECE_SLOTS * 2; ++i) {
        const gaddr m = held_hidden[i];

        /* Nothing hidden in this place. */
        if (m == 0) {
            continue;
        }

        /* Out of its slot, dead, or another class at its address: forgotten. */
        if (held_piece(m) != i || GREF(uint8_t, m + MOBY_STATE) >= 0x80
            || GREF(int16_t, m + MOBY_OCLASS) != held_hidden_class[i]) {
            held_hidden[i] = 0;
            continue;
        }

        GREF(uint16_t, m + MOBY_MODE) |= 0x1u;
    }
}

/* DeleteMoby: the game's, its slot's deletion noted first (whose update deletes it, or a mod), for
 * a mod that wants to know why a moby left the level (interface 1.9, moby_deletion). */
void func_0020D678(gaddr moby) {
    /* Only the level's own mobys are noted, not the pause menu's. */
    const int32_t slot = in_level() && main_context() ? rac1_moby_slot(moby) : -1;

    /* A live moby of the level's array: its deletion is noted. */
    if (slot >= 0 && slot < KEYS_MAX && GREF(uint8_t, moby + MOBY_STATE) < 0x80) {
        const gaddr by = rac1_updating_moby();
        /* Deleted outside any moby's update: by no slot. */
        const int32_t by_slot = by != 0 ? rac1_moby_slot(by) : -1;

        deletions[slot].by = by_slot;
        /* No updating moby has no class. */
        deletions[slot].by_class = by_slot >= 0 ? GREF(int16_t, by + MOBY_OCLASS) : -1;
        deletions[slot].oclass = GREF(int16_t, moby + MOBY_OCLASS);
        deletions[slot].by_mod = (uint8_t)killing;
        deletions[slot].seen = 1;
        deletions[slot].loads = rac1_moby_generation();
    }

    func_0020D678__game(moby);
}

/* Puts the last deletion of `slot` in this load in `out`; 0 when none was seen. */
int rac1_world_moby_deletion(int32_t slot, openrac_game_moby_deletion* out) {
    /* A slot past the table, never deleted, or deleted in an earlier load: none. */
    if (slot < 0 || slot >= KEYS_MAX || !deletions[slot].seen
        || deletions[slot].loads != rac1_moby_generation()) {
        return 0;
    }

    out->by = deletions[slot].by;
    out->by_class = deletions[slot].by_class;
    out->by_mod = deletions[slot].by_mod;
    out->oclass = deletions[slot].oclass;
    out->loads = deletions[slot].loads;

    return 1;
}

/* Makes a moby of `oclass` among the level's mobys (CreateMoby); 0 outside a level or with no
 * room. */
gaddr rac1_world_create_moby(int32_t oclass) {
    /* Outside a level, or no class: nothing made. */
    if (!in_level() || oclass < 0) {
        return 0;
    }

    const int entered = enter_level_context();
    const gaddr m = func_0020D348(oclass);

    leave_level_context(entered);

    return m;
}

/* Makes a mod's moby of `oclass` among the level's mobys, set to be drawn and run; returns its
 * slot, or -1 when there is no room or the level has not loaded the class. */
int32_t rac1_world_moby_spawn(int32_t oclass) {
    /* Outside a level, or no class: nothing made. */
    if (!in_level() || oclass < 0) {
        return -1;
    }

    const int entered = enter_level_context();
    const gaddr m = func_0020D348(oclass);

    /* No room, or a class the level has not loaded (InitMobyInstance leaves it undrawn). */
    if (m != 0 && GREF(gaddr, m + MOBY_CLASS) == 0) {
        func_0020D678(m);
        leave_level_context(entered);
        return -1;
    }

    /* CreateMoby leaves the distances it is updated and drawn within at 0 (never in range): the
     * game's spawners set them (spawn_bolt_by_value 0x40, others 0xFF), its visible byte and its
     * occlusion bits. A mod's moby gets what the spawners give where CreateMoby left nothing: a
     * driven one is drawn, one let go runs (its update's own first state may set them again). */
    if (m != 0) {
        /* An update distance of 0 is never in range: 0xFF runs it everywhere. */
        if (GREF(uint8_t, m + MOBY_DIST) == 0) {
            GREF(uint8_t, m + MOBY_DIST) = 0xFFu;
        }

        /* A draw distance of 0 is never drawn: 0xFF as the spawners give. */
        if (GREF(int16_t, m + MOBY_DRAW_DIST) == 0) {
            GREF(int16_t, m + MOBY_DRAW_DIST) = 0xFF;
        }

        /* No occlusion bits hides it from every group: 0x7F80 as the spawners give (assumed). */
        if (GREF(uint16_t, m + MOBY_OCCLUSION) == 0) {
            GREF(uint16_t, m + MOBY_OCCLUSION) = 0x7F80u;
        }

        GREF(uint8_t, m + MOBY_DRAWN) = 1;
        /* Some classes come out of CreateMoby left out of the moby loop (mode 0x2 not run, 0x4
         * matrix kept, 0x40 animation not advanced: Clank's, class 10, which the game's scenes
         * then pose and build themselves). A mod's moby is run as a figure is: its animation
         * moves on and its matrix and sphere are built, so it is drawn where it stands (with no
         * sphere the draw test took it as a point at the level's origin, and close views lost
         * it). */
        GREF(uint16_t, m + MOBY_MODE) = (uint16_t)(GREF(uint16_t, m + MOBY_MODE) & ~0x46u);
    }

    leave_level_context(entered);

    /* No room in the pool: no slot. */
    return m != 0 ? rac1_moby_slot(m) : -1;
}

/* Returns the hero's moby's slot, or -1 outside a level. */
int32_t rac1_world_hero_slot(void) {
    /* Outside a level the hero's word is not his. */
    return in_level() ? rac1_moby_slot(GREF(gaddr, HERO_MOBY)) : -1;
}

/* Puts the hero at `position` with `moby` as his moby for the next update (the file comment's
 * stand-in); rac1_stand_in_end puts him back. Does nothing while one is on. */
void rac1_world_stand_in(const float position[3], gaddr moby) {
    /* One stand-in at a time, and only among the level's own mobys. */
    if (stand.on || !in_level() || !main_context()) {
        return;
    }

    stand.on = 1;
    /* The position, the ground point and the body's centre, moved by the same step. */
    static const unsigned offsets[3] = {0x80u, 0xC0u, 0xD0u};
    float step[3];

    /* The step from his position to the one asked for. */
    for (unsigned c = 0; c < 3; ++c) {
        step[c] = position[c] - GREF(float, HERO + 0x80u + 4u * c);
    }

    /* Each of the three points kept, then moved. */
    for (unsigned i = 0; i < 3; ++i) {
        memcpy(stand.motion[i], G(HERO + offsets[i]), 16);

        /* x, y and z. */
        for (unsigned c = 0; c < 3; ++c) {
            GREF(float, HERO + offsets[i] + 4u * c) += step[c];
        }
    }

    stand.moby = GREF(gaddr, HERO_MOBY);
    stand.state = GREF(int32_t, HERO_STATE);

    /* No moby given: his own stays. */
    if (moby != 0) {
        GREF(gaddr, HERO_MOBY) = moby;

        /* A figure is solid only for this update, as the hero is: an enemy's beam, shot or blast
         * (the collision queries, which look for the hero's moby where it stands) finds it. Not for
         * a player's own shots, which would stop at the figure (play.c: it is solid for nothing
         * else). */
        if (rac1_figure_alive(moby) && !rac1_player_shot(rac1_updating_moby())) {
            stand.solid = moby;
            GREF(int32_t, moby + MOBY_COLLISION_OFF) =
                GREF(int32_t, stand.moby + MOBY_COLLISION_OFF);
        }
    }

    rac1_hero_guard_begin();
}

/* rac1_world_stand_in, with the hero's state, health and flags shown as the player's while the
 * guard is up. */
void rac1_world_stand_in_as(
    const float position[3], gaddr moby, int32_t state, int32_t health, uint32_t flags
) {
    rac1_world_stand_in(position, moby);

    /* Only a guarded update shows another player's state. */
    if (rac1_hero_guarded()) {
        rac1_hero_guard_show(state, health, flags);
    }
}

/* Ends the stand-in after moby `updated`'s update: the hero's points and moby put back, the figure
 * made unfindable again. Does nothing when none is on. */
void rac1_stand_in_end(gaddr updated) {
    /* No stand-in to end. */
    if (!stand.on) {
        return;
    }

    rac1_hero_guard_end(updated);
    static const unsigned offsets[3] = {0x80u, 0xC0u, 0xD0u};

    /* The three points as they were. */
    for (unsigned i = 0; i < 3; ++i) {
        memcpy(G(HERO + offsets[i]), stand.motion[i], 16);
    }

    GREF(gaddr, HERO_MOBY) = stand.moby;

    /* A figure made solid for the update has every primitive off again. */
    if (stand.solid != 0) {
        GREF(int32_t, stand.solid + MOBY_COLLISION_OFF) = -1;
        stand.solid = 0;
    }

    stand.on = 0;
    /* A script's hold that was for the player standing in: this game's hero goes on. Not a hero at
     * no health, whom the game keeps down (a dying state refuses a new one, hero_down.c): nothing
     * here may stand him up. */
    const int32_t state = GREF(int32_t, HERO_STATE);

    /* The update put him in a camera script's hold, and he still has health. */
    if (state != stand.state && rac1_camera_hold_state(state) && GREF(int32_t, HERO_HEALTH) > 0) {
        rac1_camera_script_free_hero();
    }
}

/* Returns 1 while a stand-in is on. */
int rac1_stand_in_on(void) {
    return stand.on;
}

/* The player's bolts after adding `add` (a mod moves the bolts a stand-in's update gave to the
 * player who stood in). */
int32_t rac1_world_bolts(int32_t add) {
    GREF(int32_t, BOLTS) += add;
    return GREF(int32_t, BOLTS);
}

/* update_moby_spatial_trigger (class 258, nine levels' copies of one function): it wakes and
 * puts to sleep whole groups of mobys, the sharks of Umbris among them, by whether one place is
 * in its zone: the hero, or the level's camera (use_alt_target). A party's world runs here, so
 * the zone counts as entered when any player is in it: with this game's own place outside and an
 * eye inside, that eye is the trigger's place for its update, and only for that. */
/* The trigger's class and its vars: the path index, the radius, the volumes and the camera
 * switch. */
enum {
    TRIGGER_CLASS = 258,
    TRIGGER_PATH = 0x0,
    TRIGGER_RADIUS = 0x4,
    TRIGGER_VOLUMES = 0x8,
    TRIGGER_VOLUME_COUNT = 6,
    TRIGGER_USE_CAMERA = 0x7E
};

/* The level camera's place the trigger reads, and the table of paths (level 5's addresses,
 * relocated). */
#define TRIGGER_CAMERA OPENRAC_LDATA(5, RAC1_LADDR(05, 0x001672C0u))
#define TRIGGER_PATHS OPENRAC_LDATA(5, RAC1_LADDR(05, 0x001B0CB0u))

/* Whether `point` is in volume `volume`, and in the polygon of `count` points (the game's). */
int func_00215570(gaddr point, int volume);
int func_L00_0025A778(gaddr point, gaddr polygon, int count);

/* Whether the camera's place was moved to an eye for the trigger's update, and its words kept. */
static struct {
    int moved;          /* Whether the camera's place holds an eye now. */
    uint32_t camera[4]; /* The camera's place as it was. */
} trigger;

/* Returns 1 when `place` is in the zone of trigger `moby` (vars `vars`): within its radius, or in
 * its path's polygon, or in one of its volumes, as the game's own test (assumed). */
static int in_trigger_zone(gaddr moby, gaddr vars, const float place[3]) {
    const float radius = GREF(float, vars + TRIGGER_RADIUS);

    /* A radius of 0 or less: no sphere to test. */
    if (radius > 0.0f) {
        float d2 = 0.0f;

        /* Squared distance, x, y and z. */
        for (unsigned c = 0; c < 3; ++c) {
            const float d = GREF(float, moby + MOBY_POS + 4u * c) - place[c];

            d2 += d * d;
        }

        /* Within the radius, compared squared. */
        if (d2 < radius * radius) {
            return 1;
        }
    }

    GFRAME(point, 16);

    /* The place as a guest point, w 1. */
    for (unsigned c = 0; c < 3; ++c) {
        GREF(float, point + 4u * c) = place[c];
    }

    GREF(float, point + 12u) = 1.0f;
    const int32_t path = GREF(int32_t, vars + TRIGGER_PATH);

    /* A path of -1 is none. */
    if (path != -1) {
        const gaddr polygon = GREF(gaddr, TRIGGER_PATHS + 4u * (uint32_t)path);

        /* The polygon's point count, then its points from +0x10. */
        if (func_L00_0025A778(point, polygon + 0x10u, GREF(int32_t, polygon)) != 0) {
            return 1;
        }
    }

    /* Any one of its volumes is enough. */
    for (unsigned i = 0; i < TRIGGER_VOLUME_COUNT; ++i) {
        const int32_t volume = GREF(int32_t, vars + TRIGGER_VOLUMES + 4u * i);

        /* A volume of -1 is none. */
        if (volume != -1 && func_00215570(point, volume) != 0) {
            return 1;
        }
    }

    return 0;
}

/* Before trigger `moby`'s update: when its own place is outside its zone and an eye is inside, the
 * eye is put where the trigger looks, the camera's place or the hero's (a stand-in). */
static void trigger_sees_the_party(gaddr moby) {
    const gaddr vars = GREF(gaddr, moby + MOBY_PVARS);

    /* No eyes, no vars, or a trigger in state 0 (assumed: not yet set up): nothing to move. */
    if (eyes_count == 0 || vars == 0 || GREF(uint8_t, moby + MOBY_STATE) == 0) {
        return;
    }

    const int use_camera = GREF(int8_t, vars + TRIGGER_USE_CAMERA) != 0;
    /* The place it tests: the level's camera or the hero's position. */
    const gaddr own = use_camera ? TRIGGER_CAMERA : HERO + 0x80u;
    float place[3];

    memcpy(place, G(own), sizeof place);

    /* This game's own place is inside: the trigger sees it already. */
    if (in_trigger_zone(moby, vars, place)) {
        return;
    }

    /* The first eye inside is the one the trigger sees. */
    for (int i = 0; i < eyes_count; ++i) {
        const float* eye = eyes_xyz + 3 * i;

        /* An eye outside the zone changes nothing. */
        if (!in_trigger_zone(moby, vars, eye)) {
            continue;
        }

        /* The camera's place is kept and put back after; the hero's is a stand-in. */
        if (use_camera) {
            memcpy(trigger.camera, G(TRIGGER_CAMERA), sizeof trigger.camera);
            memcpy(G(TRIGGER_CAMERA), eye, 3 * sizeof(float));
            trigger.moved = 1;
        } else {
            rac1_world_stand_in(eye, 0);
        }

        return;
    }
}

/* Puts the camera's place back after a trigger's update, when an eye was put there. */
static void trigger_done(void) {
    /* Only what trigger_sees_the_party moved. */
    if (trigger.moved) {
        memcpy(G(TRIGGER_CAMERA), trigger.camera, sizeof trigger.camera);
        trigger.moved = 0;
    }
}

/* Asks the mods about `moby`'s update: before it (`phase` 0) and after; returns 1 to skip it. */
int rac1_moby_gate(gaddr moby, int phase) {
    /* The pause menu's own mobys are none of the mods'. */
    if (openrac_game_moby_update == NULL || !main_context()) {
        return 0;
    }

    /* After the update: put back what was moved for it, then ask. */
    if (phase != 0) {
        trigger_done();
        return openrac_game_moby_update(rac1_moby_slot(moby), phase);
    }

    rac1_metal_detect(moby);

    /* A spatial trigger may see a party's eye. */
    if (GREF(int16_t, moby + MOBY_OCLASS) == TRIGGER_CLASS) {
        trigger_sees_the_party(moby);
    }

    const int skip = openrac_game_moby_update(rac1_moby_slot(moby), phase);

    /* A skipped update has no after: put things back now. */
    if (skip) {
        trigger_done();
        rac1_stand_in_end(moby);
    }

    return skip;
}

/* Sets the eyes (`count` points of x, y, z from `xyz`, at most EYES_MAX) the run list counts. */
void rac1_world_eyes(const float* xyz, int count) {
    /* The count clamped to 0 .. EYES_MAX. */
    eyes_count = count < 0 ? 0 : count > EYES_MAX ? EYES_MAX : count;

    /* No eyes: nothing to copy. */
    if (eyes_count > 0) {
        memcpy(eyes_xyz, xyz, sizeof(float) * 3u * (unsigned)eyes_count);
    }
}

/* Puts the eyes in `xyz` and returns how many, 0 outside a level. */
int rac1_moby_eyes(const float** xyz) {
    *xyz = eyes_xyz;
    /* Outside a level no eye counts. */
    return in_level() ? eyes_count : 0;
}

/* Tells the mods of hit record `record` on `victim`; declared here for hit_written. */
static void hit_tell(gaddr victim, gaddr record);

/* A hit record written to `victim` by the call just made (its index set, the record new or
 * changed), told to the mods; taken back when they say so. */
static void hit_written(gaddr victim, uint8_t before, const uint8_t* old) {
    const uint8_t index = GREF(uint8_t, victim + MOBY_HIT);

    /* No record, one outside the ring, or the pause menu's mobys: nothing to tell. */
    if (index == 0xFF || index >= 64 || !main_context()) {
        return;
    }

    const gaddr record = HIT_RING + (gaddr)index * HIT_SIZE;

    /* The same record, unchanged: the call wrote nothing. */
    if (index == before && memcmp(old, G(record), HIT_SIZE) == 0) {
        return; /* refused: a fresher hit stands */
    }

    hit_tell(victim, record);
}

/* A hit record the collision queries wrote to `victim` (collision.c: a line's or a sphere's
 * template), told to the mods as a posted one is. */
void rac1_world_hit_recorded(gaddr victim) {
    const uint8_t index = GREF(uint8_t, victim + MOBY_HIT);

    /* No record, one outside the ring, or the pause menu's mobys: nothing to tell. */
    if (index == 0xFF || index >= 64 || !main_context()) {
        return;
    }

    hit_tell(victim, HIT_RING + (gaddr)index * HIT_SIZE);
}

static void hit_tell(gaddr victim, gaddr record) {
    /* A figure's shot hits nothing here: the shooter's game tells its hits (figure_items.c). */
    if (rac1_figure_owned(rac1_updating_moby())
        || rac1_figure_owned(GREF(gaddr, record + HIT_ATTACKER))) {
        GREF(uint8_t, victim + MOBY_HIT) = 0xFF;
        rac1_figure_hit_dropped("hit");
        return;
    }

    /* No mod listens for hits. */
    if (openrac_game_moby_hit == NULL) {
        return;
    }

    float position[3], velocity[3];

    /* x, y and z of each. */
    for (unsigned c = 0; c < 3; ++c) {
        position[c] = GREF(float, record + 4u * c);
        velocity[c] = GREF(float, record + 0x10u + 4u * c);
    }

    const gaddr attacker = GREF(gaddr, record + HIT_ATTACKER);

    /* A mod that takes the hit back clears the victim's index, so the game finds nothing. */
    if (openrac_game_moby_hit(
            rac1_moby_slot(victim),
            /* No attacker: slot -1. */
            attacker != 0 ? rac1_moby_slot(attacker) : -1,
            GREF(uint32_t, record + HIT_MASK),
            GREF(float, record + HIT_DAMAGE),
            position,
            velocity
        )) {
        GREF(uint8_t, victim + MOBY_HIT) = 0xFF;
    }
}

/* What a hit call's victim had before it: its index and that record. */
static uint8_t hit_before(gaddr victim, uint8_t old[HIT_SIZE]) {
    const uint8_t index = GREF(uint8_t, victim + MOBY_HIT);

    /* 0xFF (none) has no record to keep. */
    if (index < 64) {
        memcpy(old, G(HIT_RING + (gaddr)index * HIT_SIZE), HIT_SIZE);
    }

    return index;
}

/* PostHitMessage: the game's, then the mods told. The two discs order its arguments apart
 * (RAC1_POST_HIT_DAMAGE_LAST: the US C has the damage last). */
#ifdef RAC1_POST_HIT_DAMAGE_LAST
void func_L00_0025AC00(gaddr victim, int attacker, int mask, gaddr pos, gaddr vel, float damage) {
    uint8_t old[HIT_SIZE];
    const uint8_t before = hit_before(victim, old);

    func_L00_0025AC00__game(victim, attacker, mask, pos, vel, damage);
    hit_written(victim, before, old);
}
#else
void func_L00_0025AC00(gaddr victim, float damage, int attacker, int mask, gaddr pos, gaddr vel) {
    uint8_t old[HIT_SIZE];
    const uint8_t before = hit_before(victim, old);

    func_L00_0025AC00__game(victim, damage, attacker, mask, pos, vel);
    hit_written(victim, before, old);
}
#endif

/* record_moby_hit: the same for a hit copied from a record (explosions, contact). */
void func_L00_0025AAC0(gaddr victim, gaddr source) {
    uint8_t old[HIT_SIZE];
    const uint8_t before = hit_before(victim, old);

    func_L00_0025AAC0__game(victim, source);
    hit_written(victim, before, old);
}

/* Posts a hit on `victim` through the game's own PostHitMessage, with no mod told of it. */
void rac1_world_post_hit(
    gaddr victim,
    gaddr attacker,
    uint32_t mask,
    float damage,
    const float position[3],
    const float velocity[3]
) {
    /* No victim, or no level to post in. */
    if (victim == 0 || !in_level()) {
        return;
    }

    GFRAME(vectors, 32);

    /* Position and velocity as guest vectors: w 1 for the point, 0 for the velocity. */
    for (unsigned c = 0; c < 4; ++c) {
        GREF(float, vectors + 4u * c) = c < 3 ? position[c] : 1.0f;
        GREF(float, vectors + 0x10u + 4u * c) = c < 3 ? velocity[c] : 0.0f;
    }
#ifdef RAC1_POST_HIT_DAMAGE_LAST
    func_L00_0025AC00__game(victim, (int)attacker, (int)mask, vectors, vectors + 0x10u, damage);
#else
    func_L00_0025AC00__game(victim, damage, (int)attacker, (int)mask, vectors, vectors + 0x10u);
#endif
}

/* The world going on under a menu (interface 1.9, play_overlay_pause): while a mod asks for it, the
 * level's mobys are updated each tick under the pause menu (its update, func_L00_00277A88) and
 * under a freeze dialog (update_mode_freeze, func_001FD3E8), both wrapped (libraries.tsv), in the
 * level's own moby context; the hero and the camera stay as the menu left them. A game in a party
 * then never stops the others' world while its player looks at a menu.
 *
 * Under the pause menu the level's camera is put up around that update too, and the level is drawn.
 * The menu puts a camera of its own in the camera block for its frame objects (at (256, 256, 64)):
 * the run list (moby_pool.c) and the mobys' own updates measured their distances from it, so the
 * mobys around the player stopped as out of reach, and those that leave when the camera is far went
 * away, in the game that runs them and so in the others'. The menu also draws over a picture of the
 * frame it opened on (transfer_draw_buffer_chunks, which the window answers with its last world)
 * and runs no world renderer, so the paused player saw the world stand still. Each of its ticks,
 * before its own update and drawing, the world renderers run here with the level's camera:
 * TfragProc puts the world's marker in the display list (the menu's 2D goes over it) and has the
 * window take this tick's world camera and the level's mobys (openrac_game_world_under_menu); the
 * other layers are flagged as DrawWorld would, and PartProc hands over the particles. The window
 * draws the menu's picture of the frame from that live world (frontend scene_hud.cpp). The menu's
 * own camera, fog and mobys are put back after: its frame objects are drawn with them as before.
 *
 * The level's camera: the camera block (D_00187040 up to +0x400: MobyProc's rows at +0, the
 * matrices, the position at +0x140 the run list reads, the view's rows at +0x350 the window reads)
 * and the view context (D_0018CE00: the tangents, focal lengths and fog), as they are on the menu's
 * first tick, before initialize_pause_menu puts its own there; swapped with the menu's, so what the
 * level's update writes there is kept for the next tick.
 *
 * The level's collision: initialize_pause_menu turns the collision queries off while the menu is
 * open (bit 31 of the query stamp, CollOutput +0x10, D_L00_00173F40; a query whose stamp is
 * negative hits nothing, collision.c's new_stamp) and close_pause_menu turns them back on.
 * Nothing ran under the menu in the game, but the level's mobys do here: with every query
 * missing, the creatures that stand on the ground (Veldin's class 749) found none and were put
 * at height 0, under the level, where they stayed after the menu closed. The queries are put
 * back on around the level's update and off again after it, under the pause menu and under a
 * freeze dialog (which the pause menu can open). */
static int keep_running;

/* Sets whether the world keeps running under the pause menu and a freeze dialog. */
void rac1_world_keep_running(int on) {
    keep_running = on != 0;
}

/* Whether the world keeps being drawn under the pause menu (interface 1.14, play_live_picture).
 * Off, the menu's picture of the frame stands as it opened on, and the mobys still go on. */
static int live_picture = 1;

/* Sets whether the world keeps being drawn under the pause menu. */
void rac1_world_live_picture(int on) {
    live_picture = on != 0;
}

/* The collision queries' stamp (CollOutput +0x10) and its bit for "off". */
#define COLL_STAMP (OPENRAC_LDATA(0, RAC1_LADDR(00, 0x00173F40u)) + 0x10u)
#define COLL_OFF 0x80000000u

/* The camera block and the view context (the section's comment above), and the bytes of each
 * kept. */
#define CAMERA_BLOCK RAC1_ADDR(0x00187040u)
#define VIEW_CONTEXT RAC1_ADDR(0x0018CE00u)

enum {
    CAMERA_BYTES = 0x400,
    VIEW_BYTES = 0x240
};

/* TfragProc and PartProc (render_native.c), run under the pause menu to draw the level. */
void func_002352C8(void);
void func_00218B10(void);

/* The level's camera and view kept while the pause menu's are up. */
static struct {
    uint32_t load; /* the level load it was saved in; ~0 none */
    uint8_t camera[CAMERA_BYTES];
    uint8_t view[VIEW_BYTES];
} level_view = {0xFFFFFFFFu, {0}, {0}};

/* Swaps the camera block and the view context with the kept ones (level's for menu's or back). */
static void swap_view(void) {
    uint8_t held[CAMERA_BYTES];

    memcpy(held, G(OPENRAC_DATA(CAMERA_BLOCK)), CAMERA_BYTES);
    memcpy(G(OPENRAC_DATA(CAMERA_BLOCK)), level_view.camera, CAMERA_BYTES);
    memcpy(level_view.camera, held, CAMERA_BYTES);
    memcpy(held, G(OPENRAC_DATA(VIEW_CONTEXT)), VIEW_BYTES);
    memcpy(G(OPENRAC_DATA(VIEW_CONTEXT)), level_view.view, VIEW_BYTES);
    memcpy(level_view.view, held, VIEW_BYTES);
}

/* What the menu updates of this level load did with the world, for moby_run (interface 1.9):
 * how many, and the last one's OPENRAC_RUN_MENU_* value. */
static struct {
    uint32_t load;  /* The moby generation the count is of. */
    uint32_t ticks; /* The menu ticks seen in it. */
    int32_t last;   /* The last tick's OPENRAC_RUN_MENU_* value. */
} menu_runs = {0xFFFFFFFFu, 0, 0};

/* Counts a menu tick of this load and notes what it did (`how`). */
static void note_menu_run(int32_t how) {
    const uint32_t load = rac1_moby_generation();

    /* A new load starts the count again. */
    if (menu_runs.load != load) {
        menu_runs.load = load;
        menu_runs.ticks = 0;
    }

    ++menu_runs.ticks;
    menu_runs.last = how;
}

/* The frame's draw lists start empty (ResetDrawGlobals). Under a menu the game's own frame does
 * not clear them, and retail runs no moby there: each update adds its callbacks again, every one
 * of them is drawn again each frame, and the frame's packets run over the level's data. */
static void draw_lists_start(void) {
    GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F564u))) = 0;
    GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F568u))) = 0;
    GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F56Cu))) = 0;
    GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F570u))) = 0;
    GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F574u))) = 0;
}

/* Runs the level's mobys for one tick under a menu, while a mod keeps the world running.
 * `pause_menu`: under the pause menu (the level's camera put up, the level drawn), else under a
 * freeze dialog, which keeps the level's camera and draws the level itself. */
static void run_world_under_menu(int pause_menu) {
    /* Not asked for, or no level: the world holds, as on a console. */
    if (!keep_running || !in_level()) {
        note_menu_run(1); /* OPENRAC_RUN_MENU_HELD */
        return;
    }
    /* The menu's first tick (it sets itself up in this update): the camera is still the level's. */
    const int first = main_context();
    const uint32_t load = rac1_moby_generation();
    int swapped = 0;

    /* The pause menu's first tick keeps the level's view; later ticks swap it in, for this load. */
    if (pause_menu && first) {
        memcpy(level_view.camera, G(OPENRAC_DATA(CAMERA_BLOCK)), CAMERA_BYTES);
        memcpy(level_view.view, G(OPENRAC_DATA(VIEW_CONTEXT)), VIEW_BYTES);
        level_view.load = load;
    } else if (pause_menu && level_view.load == load) {
        swap_view();
        swapped = 1;
    }
    /* OPENRAC_RUN_MENU_FIRST, _LEVEL_CAMERA, _OWN_CAMERA, _FREEZE */
    note_menu_run(!pause_menu ? 5 : first ? 2 : swapped ? 3 : 4);
    const int entered = enter_level_context();
    const uint32_t coll_off = GREF(uint32_t, COLL_STAMP) & COLL_OFF;

    GREF(uint32_t, COLL_STAMP) &= ~COLL_OFF;
    draw_lists_start();
    func_00213C78();
    GREF(uint32_t, COLL_STAMP) |= coll_off;

    /* The level is drawn only under the pause menu, with the level's camera up. */
    if (pause_menu && live_picture && (first || swapped)) {
        openrac_game_world_under_menu();
        openrac_game_draw(OPENRAC_DRAW_SKY);
        func_002352C8();
        openrac_game_draw(OPENRAC_DRAW_TIES | OPENRAC_DRAW_SHRUBS | OPENRAC_DRAW_MOBYS);
        func_00218B10();
    }

    leave_level_context(entered);

    /* The menu's camera back for its own drawing; the level's kept for the next tick. */
    if (swapped) {
        swap_view();
    }
}

/* The pause menu's update: the world first, then the game's. */
void func_L00_00277A88(void) {
    run_world_under_menu(1);
    func_L00_00277A88__game();
}

/* update_mode_freeze: the world first, then the game's (or a mod's). */
void func_001FD3E8(void) {
    run_world_under_menu(0);
    /* The mods' hook point (rac1.freeze.update) sits under this, as func_001FD3E8__hooked. */
    func_001FD3E8__hooked();
}

/* The camera: the level's, also while the pause menu's is up (its camera at 256,256,64 is no
 * place in the level), as the run list and the drawing take it under the menu. */
int rac1_world_camera_position(float out[3]) {
    /* Outside a level there is no camera to give. */
    if (!in_level()) {
        return 0;
    }

    /* Under the pause menu the level's camera is the one kept. */
    if (!main_context() && level_view.load == rac1_moby_generation()) {
        memcpy(out, level_view.camera + 0x140, 3 * sizeof(float));
    } else {
        memcpy(out, G(OPENRAC_DATA(CAMERA_POSITION)), 3 * sizeof(float));
    }

    return 1;
}

/* Returns 1 when the level's mobys are the game's current ones (not the pause menu's). */
int rac1_level_mobys_current(void) {
    return main_context();
}

/* The level's game mode (play.c's), for moby_run. */
#define LEVEL_MODE OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015F6A8u))

/* Puts what the run lists and menu ticks did with `slot` in `out`, and the moby's distances when
 * it is live; 0 outside a level. */
int rac1_world_moby_run(int32_t slot, openrac_game_moby_run* out) {
    /* Outside a level there is nothing to say. */
    if (!in_level()) {
        return 0;
    }

    out->ran = rac1_moby_run(slot, &out->runs, out->camera);
    const uint32_t load = rac1_moby_generation();

    /* Menu counts of an earlier load are not this one's. */
    out->menu_ticks = menu_runs.load == load ? menu_runs.ticks : 0;
    out->menu = menu_runs.load == load ? menu_runs.last : 0;

    /* The level's camera kept under the pause menu, when it is this load's. */
    if (level_view.load == load) {
        memcpy(out->level_camera, level_view.camera + 0x140, sizeof out->level_camera);
    }

    out->level_mode = GREF(int, LEVEL_MODE);
    /* 0 the level's mobys, 1 the pause menu's. */
    out->context = main_context() ? 0 : 1;
    const gaddr base = array_base();

    /* A slot outside the array has no moby to describe. */
    if (slot < 0 || slot >= KEYS_MAX || base == 0) {
        return 1;
    }

    const gaddr m = base + (gaddr)slot * MOBY_SIZE;

    /* A free or dead slot, or the array's end (a slot moby_list gave is read, never one past). */
    if (GREF(uint8_t, m + MOBY_STATE) >= 0x80) {
        return 1;
    }

    out->update_dist = GREF(uint8_t, m + MOBY_DIST);
    out->draw_dist = GREF(int16_t, m + MOBY_DRAW_DIST);
    out->drawn = GREF(uint8_t, m + MOBY_DRAWN);
    float sum = 0.0f;

    /* Distance from the camera, x, y and z. */
    for (unsigned i = 0; i < 3; ++i) {
        const float d = GREF(float, m + MOBY_POS + 4u * i) - out->camera[i];

        sum += d * d;
    }

    out->distance = sqrtf(sum);

    return 1;
}
