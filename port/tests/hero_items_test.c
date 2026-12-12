/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The hand creation of the hero's items (func_L00_0020F118, rac1-pal hand C) against fakes of
 * the spawns and requests it makes: which items it picks, the mobys it sets up, and its guards.
 * The item data is made up for the test; the expected ids follow the routine's own rules. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac1-pal/hand/level_hero_items.c"
/* Stops the test with the failed line and condition when `c` is false. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
/* On a 32-bit build the hand C's records have the EE's layout. */
#if __SIZEOF_POINTER__ == 4
_Static_assert(sizeof(HeroCreateSlot) == 0x50, "EE slot size");
_Static_assert(sizeof(HeroItemDefinition) == 0x4C, "EE definition size");
_Static_assert(offsetof(HeroItems, slots) == 0x1090, "EE slots");
_Static_assert(offsetof(HeroItems, scratch) == 0x18F0, "EE scratch");
_Static_assert(offsetof(HeroItems, hero) == 0x2080, "EE hero pointer");
_Static_assert(offsetof(HeroItems, selector) == 0x20AB, "EE selector");
_Static_assert(offsetof(HeroItems, state) == 0x20B8, "EE state");
_Static_assert(offsetof(HeroItems, primary_override) == 0x20D4, "EE override");
_Static_assert(offsetof(HeroItems, hidden) == 0x22D8, "EE hidden flag");
_Static_assert(offsetof(HeroItemMoby, distance) == 0x32, "EE distance");
_Static_assert(offsetof(HeroItemMoby, lighting) == 0x38, "EE lighting");
_Static_assert(offsetof(HeroItemMoby, joints) == 0x73, "EE joints");
_Static_assert(offsetof(HeroItemMoby, auxiliary) == 0x74, "EE auxiliary");
#endif

/* The game data the hand routine reads: hero state, options, the save, owned items, the clock
 * and the item definitions. */
unsigned char hero_items_state[0x5000], hero_items_options[16], hero_items_saved[0x60];
unsigned char hero_items_owned[3];
int hero_items_clock;
HeroItemDefinition hero_items_definitions[36];
/* The hero's item state inside hero_items_state. */
static HeroItems* g;
/* The hero, the mobys spawn hands out, and a moby that marks a slot as taken. */
static HeroItemMoby hero, pool[32], occupied;
/* The model every spawned moby gets; byte 6 decides whether its joints are read. */
static unsigned char model[8];
/* What the fakes saw: spawns, requests, clears, animations, back parts and the last request. */
static int spawned, requested, cleared, animated, back_parts, requested_id;
/* The item id of each spawn, in order. */
static int spawn_ids[32];
/* Spawns whose bit is set here fail and return NULL. */
static unsigned fail_mask;

/* Records a request for item `id`; the routine always passes -1 as `flag`. */
void hero_items_request(int id, int flag) {
    CHECK(flag == -1);
    ++requested;
    requested_id = id;
}

/* Clears one of the three scratch blocks, which must come in order and be 0xB0 bytes. */
void hero_items_clear(void* p, int value, int count) {
    CHECK(cleared < 3 && p == g->scratch[cleared]);
    CHECK(value == 0 && count == 0xB0);
    memset(p, value, (size_t)count);
    ++cleared;
}

/* Hands out the next pool moby for item `id`, or NULL when `fail_mask` says this spawn fails. */
HeroItemMoby* hero_items_spawn(int id) {
    HeroItemMoby* m;

    CHECK(spawned < 32);
    spawn_ids[spawned] = id;
    m = &pool[spawned++];

    /* A spawn picked to fail gives no moby. */
    if (fail_mask & (1u << (spawned - 1))) {
        return NULL;
    }

    memset(m, 0x55, sizeof(*m));
    m->model = model;

    /* The last two special models do not inspect a class/joint field. */
    if (id == 1034 || id == 1035) {
        m->model = NULL;
    }

    m->flags = 0x100;

    return m;
}

/* Checks that only the first slot's primary item is animated, with sequence 1. */
void hero_items_animate(void* p, int sequence, int a, int b) {
    CHECK(p == g->slots[0].primary && sequence == 1 && a == 0 && b == 1);
    ++animated;
}

/* Checks the back parts are asked for in order; returns none. */
void* hero_items_back_part(int i) {
    CHECK(i == back_parts);
    ++back_parts;
    return NULL;
}

/* Clears the game data and sets 36 item definitions, each with its own ids and selector. */
static void reset(void) {
    int i;

    memset(hero_items_state, 0, sizeof(hero_items_state));
    memset(hero_items_options, 0, sizeof(hero_items_options));
    memset(hero_items_saved, 0, sizeof(hero_items_saved));
    memset(hero_items_owned, 0, sizeof(hero_items_owned));
    memset(hero_items_definitions, 0, sizeof(hero_items_definitions));
    g = (HeroItems*)(hero_items_state + 0xE1D);
    g->hero = &hero;
    hero.lighting[0] = 0x12345678;
    hero.lighting[1] = 0xABCD9876;
    memset(g->scratch, 0x33, sizeof(g->scratch));
    memset(g->pad1270, 0x44, sizeof(g->pad1270));
    memset(g->pad1B00, 0x66, sizeof(g->pad1B00));
    model[6] = 1;
    hero_items_clock = 1;
    spawned = requested = cleared = animated = back_parts = 0;
    fail_mask = 0;

    /* Item i is 1000 + i, its second moby 2000 + i, its selector 80 + i. */
    for (i = 0; i < 36; ++i) {
        hero_items_definitions[i].primary = 1000 + i;
        hero_items_definitions[i].secondary = 2000 + i;
        hero_items_definitions[i].selector = (unsigned char)(i + 80);
    }
}

/* Checks a spawned moby was set up like the hero, with joints read when `joints` is set. */
static void check_model(HeroItemMoby* m, int joints) {
    CHECK(m && m->distance == 0x20 && m->draw == 1);
    CHECK(memcmp(m->lighting, hero.lighting, 8) == 0);
    CHECK(m->joints == (joints ? 0x18 : 0x55));
}

/* Checks the default items, a second run that changes nothing, and each guard that stops it. */
static void defaults_and_guards(void) {
    int i, j;
    reset();
    func_L00_0020F118();
    CHECK(spawned == 3 && requested == 1 && requested_id == 1008 && animated == 1);
    CHECK(spawn_ids[0] == 1008 && spawn_ids[1] == 1002 && spawn_ids[2] == 1001);
    CHECK(g->slots[0].primary == &pool[0] && g->slots[0].status == 2);
    CHECK(g->slots[0].flags == 0x80 && g->slots[0].item == 8 && g->selector == 88);
    CHECK(g->slots[3].primary == &pool[1] && g->slots[3].secondary == &pool[2]);
    CHECK(g->slots[3].status == 2 && g->slots[3].item == 2);

    /* The three spawned mobys and their scratch blocks. */
    for (i = 0; i < 3; ++i) {
        check_model(&pool[i], 1);

        /* Each scratch block is cleared but for two bytes set to 255. */
        for (j = 0; j < 0xB0; ++j) {
            CHECK(g->scratch[i][j] == (j == 0xA0 || j == 0xA1 ? 255 : 0));
        }
    }

    CHECK(cleared == 3 && g->pad1270[sizeof(g->pad1270) - 1] == 0x44 && g->pad1B00[0] == 0x66);
    func_L00_0020F118();
    CHECK(spawned == 3 && requested == 1); /* existing slots are untouched */

    /* A taken slot, an item still busy, and a hero in another state each stop the request. */
    for (i = 0; i < 3; ++i) {
        reset();

        /* The first slot already has a moby. */
        if (i == 0) {
            g->slots[0].primary = &occupied;
        }

        /* The first slot's item is not available yet. */
        if (i == 1) {
            g->slots[0].available = hero_items_clock;
        }

        /* The hero is in a state that takes no items. */
        if (i == 2) {
            g->state = 1;
        }

        func_L00_0020F118();
        CHECK(requested == 0 && cleared == 0 && spawned == 2);
    }

    reset();
    g->state = 0x24;
    model[6] = 0;
    func_L00_0020F118();
    CHECK(requested == 1);
    check_model(&pool[0], 0);
}

/* Checks the saved choice, the options, the overrides, and the back item and its parts. */
static void choices(void) {
    int i;

    reset();
    *(int*)(hero_items_saved + 0x45) = 6;
    func_L00_0020F118();
    CHECK(requested_id == 1006 && spawn_ids[0] == 1006 && animated == 0);
    CHECK(g->slots[0].flags == 0x20 && g->selector == 86);
    reset();
    *(int*)(hero_items_saved + 0x45) = 6;
    *(int*)(hero_items_options + 8) = 1;
    func_L00_0020F118();
    CHECK(requested_id == 1008);
    reset();
    g->primary_override = 7;
    *(int*)(hero_items_saved + 0x45) = 6;
    *(int*)(hero_items_options + 8) = 1;
    func_L00_0020F118();
    CHECK(requested_id == 1007);
    reset();
    g->primary_override = 6;
    hero_items_definitions[6].slot = 1;
    g->slots[1].item = 7;
    func_L00_0020F118();
    CHECK(requested_id == 1006 && spawn_ids[0] == 1007);
    CHECK(g->slots[0].primary == NULL && g->slots[1].primary == &pool[0]);
    CHECK(g->slots[1].flags == 0x20 && g->selector == 87);

    /* No saved back item, a saved one, an override, and the hero hidden. */
    for (i = 0; i < 4; ++i) {
        reset();
        *(int*)(hero_items_options + 0xC) = 1;

        /* From the second case on the save names back item 4. */
        if (i >= 1) {
            *(int*)(hero_items_saved + 0x51) = 4;
        }

        /* From the third case on the override names back item 3. */
        if (i >= 2) {
            g->back_override = 3;
        }

        /* The last case hides the hero. */
        if (i == 3) {
            g->hidden = 1;
        }

        func_L00_0020F118();
        CHECK(spawn_ids[1] == (i == 1 ? 1004 : 1003));
        CHECK(back_parts == (i == 0 || i == 2 ? 2 : 0));
        CHECK(pool[1].flags == (i == 3 ? 0x141 : 0x100));
        CHECK(pool[2].flags == (i == 3 ? 0x141 : 0x100));
    }
}

/* Gives the save every item, so the optional slots are filled. */
static void all_items(void) {
    *(int*)(hero_items_saved + 0x4D) = 5;
    *(int*)(hero_items_saved + 0x49) = 9;
    memset(hero_items_owned, 1, sizeof(hero_items_owned));
}

/* Checks the optional items, all spawns failing then a rerun, and the guards after a failure. */
static void optional_and_failure(void) {
    int i;

    reset();
    all_items();
    g->optional_override = 6;
    func_L00_0020F118();
    CHECK(spawned == 9 && spawn_ids[3] == 1006);
    CHECK(pool[3].flags == 0x902 && pool[3].auxiliary == 0);
    CHECK(spawn_ids[4] == 1009 && spawn_ids[5] == 2009);
    CHECK(spawn_ids[6] == 1033 && spawn_ids[7] == 1034 && spawn_ids[8] == 1035);
    CHECK(g->slots[4].item == 34 && g->slots[5].item == 35);

    /* The optional mobys; only the first four have joints to read. */
    for (i = 3; i < 9; ++i) {
        check_model(&pool[i], i < 7);
    }

    reset();
    all_items();
    fail_mask = ~0u;
    func_L00_0020F118();
    CHECK(spawned == 9 && spawn_ids[3] == 1005 && animated == 0 && back_parts == 0);

    /* With every spawn failed no slot keeps a moby. */
    for (i = 0; i < 6; ++i) {
        CHECK(g->slots[i].status == 0 && !g->slots[i].primary && !g->slots[i].secondary);
    }

    CHECK(g->selector == 0 && g->slots[4].item == 34 && g->slots[5].item == 35);
    fail_mask = 0;
    cleared = 0;
    func_L00_0020F118();
    CHECK(spawned == 18 && requested == 2 && g->slots[0].primary == &pool[9]);
    reset();
    all_items();
    fail_mask = 1u << 4;
    g->slots[1].secondary = &occupied;
    func_L00_0020F118();
    CHECK(!g->slots[1].primary && g->slots[1].secondary == &pool[5]);
    CHECK(g->slots[1].status == 2); /* secondary still attempted after failure */
    reset();
    all_items();
    g->slots[1].primary = &occupied;
    func_L00_0020F118();
    CHECK(spawned == 7 && g->slots[1].secondary == NULL); /* retail primary guard */
}

/* Runs the three groups of checks. */
int main(void) {
    defaults_and_guards();
    choices();
    optional_and_failure();
    puts("hero item creation tests passed");

    return 0;
}
