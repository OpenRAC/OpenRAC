/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The level's world under the pause menu (rac1/host/world.c, PAL's table): while the menu's moby
 * context is up (select_moby_context(1), its array in the level's pointers), a moby the mods make
 * (a co-op figure) is made among the level's mobys and one they delete is deleted there, its
 * deletion noted as a mod's; the camera they are given is the level's, not the menu's at
 * 256,256,64; and the level's mobys query collision with it on, though the menu turned it off. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Prints the line of a failed check and ends the test with 1. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include "../game/rac1/host/world.c"

/* Guest memory: the first 4 MB and the scratchpad, at their addresses. */
enum {
    RAM = 0x400000
};

/* The runtime's guest memory and map, which world.c reads. */
uint8_t* openrac_guest_base;
uint32_t openrac_guest_ram_size = GUEST_RAM_SIZE; /* the console's 32 MiB arena */
const struct openrac_map_config* openrac_game_map;

/* Reserves the guest's address space and makes its first RAM bytes and the scratchpad usable. */
static void map_guest(void) {
    const size_t span = GUEST_SCRATCHPAD + GUEST_SCRATCHPAD_SIZE;
#ifdef _WIN32
    uint8_t* p = VirtualAlloc(NULL, span, MEM_RESERVE, PAGE_NOACCESS);

    CHECK(p != NULL);
    CHECK(VirtualAlloc(p, RAM, MEM_COMMIT, PAGE_READWRITE) != NULL);
    CHECK(
        VirtualAlloc(p + GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE, MEM_COMMIT, PAGE_READWRITE)
        != NULL
    );
#else
    uint8_t* p = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);

    CHECK(p != MAP_FAILED);
    CHECK(mprotect(p, RAM, PROT_READ | PROT_WRITE) == 0);
    CHECK(mprotect(p + GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE, PROT_READ | PROT_WRITE) == 0);
#endif
    openrac_guest_base = p;
}

/* No relocation, and a guest stack under the top of the mapped RAM. */
gaddr openrac_relocate_low = 0, openrac_relocate_high = 0;
uint32_t openrac_guest_sp = 0x3F0000u;

/* Returns `a`: the test's data is at the addresses the game names. */
gaddr openrac_relocate_data(gaddr a) {
    return a;
}

/* Returns `a`: the level's data is not moved either. */
gaddr openrac_relocate_level_data(int from, gaddr a) {
    (void)from;
    return a;
}

/* Takes `size` bytes off the guest stack, kept 16-byte aligned as the EE's. */
gaddr openrac_guest_frame(uint32_t size) {
    openrac_guest_sp -= (size + 15u) & ~15u;
    return openrac_guest_sp;
}

/* The two moby arrays: the level's and the pause menu's own. */
#define LEVEL_ARRAY 0x200000u
#define MENU_ARRAY 0x300000u

/* select_moby_context: the menu's array put in the level's pointers, the level's in the alt_
 * ones; and back. */
void func_L00_00235FF8(int context) {
    /* The context asked for is up already. */
    if (context == GREF(int, CONTEXT)) {
        return;
    }

    const gaddr array = GREF(gaddr, MOBY_ARRAY);
    const gaddr end = GREF(gaddr, MOBY_PLACED_END);

    GREF(gaddr, MOBY_ARRAY) = GREF(gaddr, ALT_ARRAY);
    GREF(gaddr, MOBY_PLACED_END) = GREF(gaddr, ALT_PLACED_END);
    GREF(gaddr, ALT_ARRAY) = array;
    GREF(gaddr, ALT_PLACED_END) = end;
    GREF(int, CONTEXT) = context;
}

/* CreateMoby: the next slot of the current array; DeleteMoby: the state the game gives. */
static gaddr created_in;

/* The zone trigger's tests (world.c): no class 258 here. */
int func_00215570(gaddr point, int volume) {
    (void)point;
    (void)volume;
    return 0;
}

/* The zone trigger's polygon test: no point is inside here. */
int func_L00_0025A778(gaddr point, gaddr polygon, int count) {
    (void)point;
    (void)polygon;
    (void)count;
    return 0;
}

/* CreateMoby: notes the array it was made in and returns slot 300 of it, cleared, of `oclass`. */
gaddr func_0020D348(int oclass) {
    const gaddr base = GREF(gaddr, MOBY_ARRAY);

    created_in = base;
    const gaddr m = base + 300u * MOBY_SIZE;

    memset(G(m), 0, MOBY_SIZE);
    GREF(int16_t, m + MOBY_OCLASS) = (int16_t)oclass;
    /* A class the level has (a bolt's) has its class header. */
    GREF(gaddr, m + MOBY_CLASS) = oclass == 13 ? 0x00300000u : 0u;

    return m;
}

/* The array a moby was deleted in. */
static gaddr deleted_in;

/* DeleteMoby: notes the array it was deleted in and marks the moby deleted. */
void func_0020D678__game(gaddr moby) {
    deleted_in = GREF(gaddr, MOBY_ARRAY);
    GREF(uint8_t, moby + MOBY_STATE) = STATE_DELETED;
}

/* The menu's own update: what it does to the camera block (initialize_pause_menu's camera). */
static void put_menu_camera(void) {
    const float menu[3] = {256.0f, 256.0f, 64.0f};

    memcpy(G(OPENRAC_DATA(CAMERA_POSITION)), menu, sizeof menu);
}

/* The menu's update: on its first tick (initialize_pause_menu) its camera, the collision queries
 * turned off (the stamp's bit 31), and its mobys. */
void func_L00_00277A88__game(void) {
    /* The first tick: the level's context is still up. */
    if (GREF(int, CONTEXT) == 0) {
        GREF(uint32_t, COLL_STAMP) |= COLL_OFF;
    }

    put_menu_camera();
    func_L00_00235FF8(1);
}

/* The freeze dialog's update under the mods' hook (update_mode_freeze): nothing here. */
void func_001FD3E8__hooked(void) {}

/* The hero's held pieces shown again each tick (update_hero_item_moby_flags, wrapped by world.c):
 * no hero here. */
void func_L00_00233950__game(void) {}

/* The level's update: its mobys' collision queries, each a new stamp; how many found the queries
 * off (a creature finding no ground). */
static int level_updates, queries_off;

/* The draw list word the level's update found; -1 until it runs. */
static int draw_list_seen = -1;

/* The level's update: counts its runs, notes the draw list, and makes a query or finds them off. */
void func_00213C78(void) {
    ++level_updates;
    draw_list_seen = GREF(int, OPENRAC_DATA(0x0015F564u));

    /* Bit 31 of the stamp turns the queries off. */
    if ((int32_t)GREF(uint32_t, COLL_STAMP) < 0) {
        ++queries_off;
    } else {
        GREF(uint32_t, COLL_STAMP) += 3u;
    }
}

/* Two of the level's draws under the menu (world.c): nothing to draw here. */
void func_00218B10(void) {}

/* The second of those draws: nothing here either. */
void func_002352C8(void) {}

/* The game's record_moby_hit: no hit is recorded here. */
void func_L00_0025AAC0__game(gaddr a0, gaddr a1) {
    (void)a0;
    (void)a1;
}

/* The game's PostHitMessage: no hit is posted here. */
void func_L00_0025AC00__game(gaddr a0, float a1, int a2, int a3, gaddr a4, gaddr a5) {
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    (void)a5;
}

/* The renderer's draw of `layers`: nothing is drawn here. */
void openrac_game_draw(unsigned layers) {
    (void)layers;
}

/* How often the world was drawn under the menu. */
static int worlds_drawn;

/* Counts a draw of the world under the menu. */
void openrac_game_world_under_menu(void) {
    ++worlds_drawn;
}

/* No mod hooks the moby loop here. */
int (*openrac_game_moby_update)(int32_t slot, int phase);
int (*openrac_game_moby_hit)(
    int32_t victim,
    int32_t attacker,
    uint32_t mask,
    float damage,
    const float position[3],
    const float velocity[3]
);

/* Whether a stand-in's update is kept from this game's hero (hero_grab.c): never here. */
int rac1_hero_guarded(void) {
    return 0;
}

/* Starts keeping the update from the hero: nothing to keep here. */
void rac1_hero_guard_begin(void) {}

/* Shows the update the other player's state: nothing to show here. */
void rac1_hero_guard_show(int32_t state, int32_t health, uint32_t flags) {
    (void)state;
    (void)health;
    (void)flags;
}

/* Stops keeping the update from the hero: nothing to stop here. */
void rac1_hero_guard_end(gaddr moby) {
    (void)moby;
}

/* Notes a co-op figure's hit that was dropped: none here. */
void rac1_figure_hit_dropped(const char* what) {
    (void)what;
}

/* Returns whether `moby` is a co-op figure: none here. */
int rac1_figure_owned(gaddr moby) {
    (void)moby;
    return 0;
}

/* Returns whether `moby` is a live co-op figure: none here. */
int rac1_figure_alive(gaddr moby) {
    (void)moby;
    return 0;
}

/* Returns whether `moby` is a player's shot: none here. */
int rac1_player_shot(gaddr moby) {
    (void)moby;
    return 0;
}

/* The metal detector's word: nothing digs here. */
void rac1_metal_detect(gaddr moby) {
    (void)moby;
}

/* The hero let go of a hold a stand-in's script put on him. */
static int heroes_freed;

/* Counts the hero let go. */
void rac1_camera_script_free_hero(void) {
    ++heroes_freed;
}

/* A level runs throughout the test. */
int rac1_level_running(void) {
    return 1;
}

/* No moby of slot `slot` runs a script here: no runs, the camera at 0, -1. */
int rac1_moby_run(int32_t slot, uint32_t* runs, float camera[3]) {
    (void)slot;
    *runs = 0;
    memset(camera, 0, 3 * sizeof(float));
    return -1;
}

/* One load of the level's program. */
uint32_t rac1_program_loads(void) {
    return 1;
}

/* A new moby array comes with a load here (world.c reads the keys once one). */
uint32_t rac1_moby_generation(void) {
    return rac1_program_loads();
}

/* Returns whether `moby` is a scene's actor: none here. */
int rac1_scene_actor(gaddr moby) {
    (void)moby;
    return 0;
}

/* No moby is updating. */
gaddr rac1_updating_moby(void) {
    return 0;
}

/* Sets up the level's and the menu's arrays and camera, then runs the menu over the level. */
int main(void) {
    map_guest();
    GREF(gaddr, MOBY_ARRAY) = LEVEL_ARRAY;
    GREF(gaddr, MOBY_PLACED_END) = LEVEL_ARRAY + 298u * MOBY_SIZE;
    GREF(gaddr, ALT_ARRAY) = MENU_ARRAY;
    GREF(gaddr, ALT_PLACED_END) = MENU_ARRAY + 4u * MOBY_SIZE;
    GREF(int, CONTEXT) = 0;
    const float level[3] = {132.3f, 112.4f, 34.6f};

    memcpy(G(OPENRAC_DATA(CAMERA_POSITION)), level, sizeof level);
    GREF(uint32_t, COLL_STAMP) = 1000u;

    /* Alone, the pause menu runs no level: the collision queries stay off as it turned them. */
    func_L00_00277A88();
    CHECK(level_updates == 0);
    CHECK(GREF(uint32_t, COLL_STAMP) == (1000u | COLL_OFF));
    func_L00_00235FF8(0);
    GREF(uint32_t, COLL_STAMP) &= ~COLL_OFF; /* close_pause_menu */
    memcpy(G(OPENRAC_DATA(CAMERA_POSITION)), level, sizeof level);
    rac1_world_keep_running(1);

    /* In play: the level's camera. */
    float at[3];

    CHECK(rac1_world_camera_position(at));
    CHECK(memcmp(at, level, sizeof at) == 0);

    /* The menu's first tick saves the level's camera, then puts up its own and its mobys. */
    func_L00_00277A88();
    CHECK(GREF(int, CONTEXT) == 1);
    CHECK(GREF(float, OPENRAC_DATA(CAMERA_POSITION)) == 256.0f);
    CHECK(rac1_world_camera_position(at));
    CHECK(memcmp(at, level, sizeof at) == 0);

    CHECK(GREF(uint32_t, COLL_STAMP) == (1003u | COLL_OFF));

    /* Its later ticks (the level's camera swapped in for the world's run and back): still; the
     * level's mobys query collision with it on, the menu's off again after, the stamp counted on. */
    for (int tick = 0; tick < 264; ++tick) { /* 4.4 s */
        func_L00_00277A88();
        CHECK(GREF(int, CONTEXT) == 1);
        CHECK(GREF(float, OPENRAC_DATA(CAMERA_POSITION)) == 256.0f);
        CHECK(rac1_world_camera_position(at));
        CHECK(memcmp(at, level, sizeof at) == 0);
        CHECK(GREF(uint32_t, COLL_STAMP) == ((1006u + 3u * (uint32_t)tick) | COLL_OFF));
    }

    CHECK(level_updates == 265 && queries_off == 0);

    /* The world was drawn under the menu each tick: the live picture behind it. */
    CHECK(worlds_drawn == 265);

    /* A mod that wants the picture to stand: not drawn, and the mobys go on all the same, under
     * the level's camera. On again, it is drawn again. */
    rac1_world_live_picture(0);
    func_L00_00277A88();
    CHECK(worlds_drawn == 265 && level_updates == 266);
    CHECK(GREF(float, OPENRAC_DATA(CAMERA_POSITION)) == 256.0f);
    rac1_world_live_picture(1);
    func_L00_00277A88();
    CHECK(worlds_drawn == 266 && level_updates == 267);
    level_updates = 265;

    /* A freeze dialog the menu opens: the same. */
    func_001FD3E8();
    CHECK(level_updates == 266 && queries_off == 0);
    CHECK((GREF(uint32_t, COLL_STAMP) & COLL_OFF) != 0);

    /* A figure made under the menu is the level's, the menu's context left up. */
    const gaddr figure = rac1_world_create_moby(0);

    CHECK(figure == LEVEL_ARRAY + 300u * MOBY_SIZE);
    CHECK(created_in == LEVEL_ARRAY);
    CHECK(GREF(int, CONTEXT) == 1 && GREF(gaddr, MOBY_ARRAY) == MENU_ARRAY);

    /* Deleted under the menu: among the level's mobys, noted as a mod's. */
    rac1_world_moby_kill(figure);
    CHECK(deleted_in == LEVEL_ARRAY);
    CHECK(GREF(uint8_t, figure + MOBY_STATE) == STATE_DELETED);
    CHECK(GREF(int, CONTEXT) == 1 && GREF(gaddr, MOBY_ARRAY) == MENU_ARRAY);
    openrac_game_moby_deletion d;

    CHECK(rac1_world_moby_deletion(300, &d));
    CHECK(d.by_mod == 1 && d.by == -1 && d.oclass == 0);

    /* Out of the menu (close_pause_menu): the camera block's own again, the queries on. */
    func_L00_00235FF8(0);
    GREF(uint32_t, COLL_STAMP) &= ~COLL_OFF;
    func_001FD3E8();
    CHECK(queries_off == 0 && (GREF(uint32_t, COLL_STAMP) & COLL_OFF) == 0);
    memcpy(G(OPENRAC_DATA(CAMERA_POSITION)), level, sizeof level);
    CHECK(rac1_world_camera_position(at));
    CHECK(memcmp(at, level, sizeof at) == 0);

    /* A moby a mod makes (a host's bolt in a member's game): updated and drawn in range as the
     * game's spawners make theirs, not left at CreateMoby's 0 distances. */
    const int32_t bolt = rac1_world_moby_spawn(13);
    const gaddr made = LEVEL_ARRAY + 300u * MOBY_SIZE;

    CHECK(bolt >= 0);
    CHECK(GREF(uint8_t, made + MOBY_DIST) == 0xFFu && GREF(int16_t, made + MOBY_DRAW_DIST) == 0xFF);
    CHECK(
        GREF(uint8_t, made + MOBY_DRAWN) == 1 && GREF(uint16_t, made + MOBY_OCCLUSION) == 0x7F80u
    );
    /* A class the level has not: none. */
    CHECK(rac1_world_moby_spawn(14) == -1);

    /* A script's hold put on the hero for a player standing in: let go when the stand-in ends. The
     * hero who was held already keeps it (his own script's), a state that is no hold is left alone,
     * and a hero at no health stays down whatever was asked of him. */
    GREF(int, CONTEXT) = 0;
    const float there[3] = {1.0f, 2.0f, 3.0f};

    GREF(int32_t, HERO_HEALTH) = 8;
    GREF(int32_t, HERO_STATE) = 0;
    rac1_world_stand_in(there, 0);
    CHECK(rac1_stand_in_on());
    GREF(int32_t, HERO_STATE) = 0x72;
    rac1_stand_in_end(0);
    CHECK(!rac1_stand_in_on());
    CHECK(heroes_freed == 1);
    rac1_world_stand_in(there, 0);
    rac1_stand_in_end(0); /* held before it, and still */
    CHECK(heroes_freed == 1);
    GREF(int32_t, HERO_STATE) = 3;
    rac1_world_stand_in(there, 0);
    GREF(int32_t, HERO_STATE) = 0x3D;
    rac1_stand_in_end(0);
    CHECK(heroes_freed == 1);
    GREF(int32_t, HERO_HEALTH) = 0;
    rac1_world_stand_in(there, 0);
    GREF(int32_t, HERO_STATE) = 0x72;
    rac1_stand_in_end(0);
    CHECK(heroes_freed == 1);

    /* Under the game's freeze the update adds its draw callbacks again: the lists start empty. */
    rac1_world_keep_running(1);
    GREF(int, OPENRAC_DATA(0x0015F564u)) = 5;
    func_001FD3E8();
    CHECK(draw_list_seen == 0);
    rac1_world_keep_running(0);

    printf("world_menu ok\n");

    return 0;
}
