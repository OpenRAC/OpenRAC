/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A mod for mod_loader_test.cpp, built as mods are (a shared library against
 * sdk/include/openrac/openrac_mod.h alone), twice: as test-a and test-b (TEST_MOD_ID). Its
 * settings say what it does: "behaviour" (ok, fail, unknown_hook, bad_signature, input, views) and
 * "tag", a number it adds to what it returns and reports through the test's function
 * "Test_Record". With "input" it also takes the keyboard, asks for the cursor captured, and writes
 * into its pad reports whether W is held and how far the mouse moved (interface 1.2). With "views"
 * it asks for one view a frame and makes the Vulkan device, and reports each frame's end through
 * Test_Record (2000 + the views ended so far) and its closing (4000) (interface 1.4). With "menu"
 * it adds a front-end menu entry whose page draws a rectangle and a line of text each frame and
 * closes on Cross, and draws outside its page too (ignored), and asks for an entry after load
 * (refused): Test_Record gets 1100 + that refusal (interface 1.5). With "savestate" it takes the
 * tick boundary and, in it, reports the tick (3000 + it), the snapshot's size (3100 + it) and a
 * refused save and load (3200 and 3300 + the refusal), and asks for the boundary after load
 * (refused: 1200 + that) and a save outside it (refused: 1300 + that) (interface 1.6). With
 * "game_ui" it makes two pages of the game's own menus (the second asking before going back), puts
 * the first in the main menu after Load Game with a button, a line and a choice on it, and reports
 * each event (5000 + 100 * page + 10 * kind + item + 1); Cross on the first item opens the second
 * page, which asks a question when it shows and plays a sound, and an answer is 6000 + 10 * yes +
 * the tag; a page and an item after load are refused (1400 and 1500 + that) (interface 1.7). With
 * "play" it uses the play calls on the test's game, a step a frame (play_frame: 7000s), and
 * starts a game with save 0 and later travels (interface 1.8). With "world" it takes the gate and
 * the hit watcher and uses the world calls on the test's fake level (world_frame: 8000s, and the
 * gate's and the watcher's 8700s and 8800s) (interface 1.9). With "hoverboard" it uses the calls of
 * a mod that moves the hero (motion_frame: 9500s): his pose set, the collision triangles, a prop
 * and a sound (interface 1.12). With "cutscene" it uses what a scene needs (cutscene_frame:
 * 9800s): the camera's field of view, the HUD hidden, the music ducked, a moby's joints, a joint's
 * place, a moby's sound, the scene's air, slow motion and a hidden tie. It reports the interface it is
 * built for
 * (OPENRAC_MOD_TARGET_MINOR): test-old is built for 1.5. */
#include <math.h>
#include <stddef.h>
#include <string.h>

#ifndef TEST_MOD_ID
#define TEST_MOD_ID "test-a"
#endif

#include "openrac/openrac_mod.h"

/* What the mod keeps between calls; the game's thread only. */
static const openrac_api* s_api; /* The host's api. */
static openrac_mod* s_mod;       /* This mod's handle. */
static int (*s_add)(int);        /* The game's Test_Add, under the hook. */
static void (*s_record)(int);    /* The test's Test_Record, or none. */
static int s_tag;                /* The "tag" setting. */
static int s_frames;             /* Frames since load. */
static int s_input;              /* The input behaviour. */
static int s_views;              /* The views behaviour. */

static int s_ended;          /* Views ended so far. */
static int s_menu;           /* The menu behaviour. */
static int s_savestate;      /* The savestate behaviour. */
static int s_developer_menu; /* The developer_menu behaviour. */
static int s_ui;             /* The game_ui behaviour. */
static int s_ui_second = -1; /* The second page's id. */
static int s_play;           /* The play behaviour. */
static int s_world;          /* The world behaviour. */

static int s_motion;      /* The hoverboard behaviour. */
static int s_cutscene;    /* The cutscene behaviour. */
static int s_prop = -1;   /* The prop made, or -1. */
static int s_model = -1;  /* The model loaded, or -1. */
static int s_figure = -1; /* The figure made, or -1. */

/* The menu page: a white rectangle and "HELLO" each frame; Cross closes it. */
static int menu_page(void* user, const openrac_menu_frame* frame) {
    (void)user;
    s_api->menu_rect(s_mod, 10, 20, 30, 40, OPENRAC_RGBA(255, 255, 255, 255));
    s_api->menu_text(
        s_mod, 1, 2, 3, OPENRAC_RGBA(255, 0, 0, 255), frame->opened ? "HELLO" : "AGAIN"
    );

    return (frame->pressed & OPENRAC_PAD_CROSS) != 0 ? OPENRAC_MENU_CLOSE : OPENRAC_MENU_STAY;
}

/* The pages of the game's own menus: each event reported; the first page's first item opens the
 * second, which asks when it shows; its second opens the first itself (the main menu's item's page,
 * interface 1.9). */
static void ui_page(void* user, int page, const openrac_ui_event* event) {
    (void)user;
    s_record(5000 + 100 * page + 10 * (int)event->kind + event->item + 1);

    /* A choice on item 0 opens the second page, on item 1 the first; the second page asks when
     * shown. */
    if (event->kind == OPENRAC_UI_CHOOSE && event->item == 0) {
        s_record(5900 + -s_api->ui_open(s_mod, s_ui_second));
    } else if (event->kind == OPENRAC_UI_CHOOSE && event->item == 1) {
        s_record(5800 + -s_api->ui_open(s_mod, 0));
    } else if (event->kind == OPENRAC_UI_SHOW && page == s_ui_second) {
        s_api->ui_confirm(s_mod, page, "Leave the party?", 7);
        s_api->ui_sound(s_mod, OPENRAC_UI_SOUND_SELECT);
    } else if (event->kind == OPENRAC_UI_ANSWER) {
        s_record(6000 + 10 * event->value + (int)event->tag);
    }
}

/* Tells the loader the interface the mod is built for, its id and its version. */
OPENRAC_MOD_EXPORT void openrac_mod_query(openrac_mod_info* info) {
    info->api_major = OPENRAC_MOD_API_MAJOR;
    info->api_minor = OPENRAC_MOD_TARGET_MINOR;
    info->id = TEST_MOD_ID;
    info->version = "1.0.0";
}

/* Interface 1.42: the service "<id>/adder" a "service_provider" offers (version 2, its add gives x
 * plus the tag), and what a "service_user" finds of test-a's once every mod has loaded
 * (services_ready: 15100s to 15250s). */
typedef struct test_adder {
    uint32_t size;     /* The table's size, for the finder to check. */
    int (*add)(int x); /* Returns `x` plus the offering mod's tag. */
} test_adder;

/* The service's add: `x` plus this mod's tag. */
static int adder_add(int x) {
    return x + s_tag;
}

static const test_adder s_adder = {sizeof(test_adder), adder_add};

/* Called once every mod has loaded: looks for test-a's service and reports what it finds. */
static void services_ready(void* user) {
    openrac_service found;

    (void)user;
    memset(&found, 0, sizeof found);
    found.size = sizeof found;

    /* Found, and of the size this mod knows: its add is called; otherwise 15199. */
    if (s_api->service_find(s_mod, "test-a/adder", 1, &found) == OPENRAC_OK
        && found.table_size == sizeof(test_adder)) {
        s_record(15100 + ((const test_adder*)found.table)->add(10));
    } else {
        s_record(15199);
    }

    s_record(15200 + -s_api->service_find(s_mod, "test-a/adder", 3, &found));
    s_record(15210 + (int)found.version + (found.table == NULL ? 5 : 0));
    s_record(15220 + -s_api->service_find(s_mod, "test-a/none", 1, &found));
    s_record(15230 + s_api->mod_count());
    s_record(
        15240 + -s_api->service_provide(s_mod, TEST_MOD_ID "/late", 1, &s_adder, sizeof s_adder)
    );
    s_record(15250 + -s_api->on_mods_loaded(s_mod, services_ready, NULL));
}

/* The hook on Test_Add: the game's result times 10, plus the tag. */
static int add(int x) {
    return s_add(x) * 10 + s_tag;
}

/* The tick boundary: the snapshot calls are taken here, and the test's game has no snapshot. */
static void on_tick_boundary(void* user, uint32_t tick) {
    (void)user;

    /* With the developer menu the boundary only reads the menu's actions; no snapshot is asked
     * for. */
    if (s_developer_menu) {
        const uint32_t action = s_api->take_developer_menu_action(s_mod);

        /* An action the player took in the menu since the last boundary. */
        if (action != 0) {
            s_record(9000 + (int)action);
            s_record(9100 + s_api->developer_menu_set_label(s_mod, action, "Saved: Veldin"));
            /* Interface 1.19: the state the menu left the switch or the choice in. */
            s_record(9200 + s_api->developer_menu_value(s_mod, action));
            /* The mod sets its own switch here, as it changed elsewhere. */
            s_record(9300 + -s_api->developer_menu_switch(s_mod, 3, 0));
        }

        return;
    }

    char bytes[16] = {0};

    s_record(3000 + (int)tick);
    s_record(3100 + (int)s_api->savestate_size());
    s_record(3200 + -s_api->savestate_save(bytes, sizeof bytes));
    s_record(3300 + -s_api->savestate_load(bytes, sizeof bytes));
}

/* Play (interface 1.8), a step a frame: in the front end (frame 1) the status, a figure refused,
 * save 0 read and started with (twice: the second waits for the first); in a level (frame 2) a
 * figure made and posed, the hero's pose, what he holds and his shots (1.9), a travel and a level's
 * name; after a new load (frame 3) the figure is gone. */
static void play_frame(void) {
    openrac_play_status status = {sizeof status, 0, 0, 0, 0};
    openrac_pose pose = {0};
    openrac_save_info info = {sizeof info, 0, 0, 0, 0};
    openrac_held held;
    openrac_shot shots[4];
    unsigned char save[16];
    size_t size;

    pose.size = sizeof pose;
    memset(&held, 0, sizeof held);
    held.size = sizeof held;
    memset(shots, 0, sizeof shots);
    s_record(7000 + 10 * -s_api->play_status(&status) + status.phase);

    /* Frame 1: the front end. Frame 2: a level. Frame 3: after a new load. Frame 4: a travel. */
    if (s_frames == 1) {
        s_record(7100 + -s_api->figure_create(s_mod));
        s_record(7200 + 10 * s_api->save_slot(0, &info) + info.level);
        s_record(7200 + 10 * (s_api->save_slot(9, &info) + 2));
        size = s_api->save_read(0, save, sizeof save);
        s_record(7300 + (int)size);
        s_record(7400 + -s_api->play_start(s_mod, -1, save, size));
        s_record(7400 + -s_api->play_start(s_mod, 2, NULL, 0));
        s_record(7400 + -s_api->play_travel(s_mod, 2));

        /* The save slot and data folder calls exist from interface 1.11. */
        if (s_api->api_minor >= 11) {
            /* 1.11: the slot the game saves into, and the mod's own folder (named for its id). */
            const char* dir = s_api->data_dir(s_mod);
            const size_t n = dir != NULL ? strlen(dir) : 0;

            s_record(7500 + s_api->save_slot_current());
            s_record(7600 + (n >= 6 && strcmp(dir + n - 6, "test-a") == 0));
        }
    } else if (s_frames == 2) {
        s_figure = s_api->figure_create(s_mod);
        s_record(7500 + s_figure);
        s_record(7600 + -s_api->figure_pose(s_mod, s_figure + 1, &pose));
        pose.state = 42;
        s_record(7600 + -s_api->figure_pose(s_mod, s_figure, &pose));
        s_record(7700 + -s_api->hero_pose(&pose) + pose.state);
        /* Interface 1.9: what the hero holds, a figure made to hold it (not another's id), the
         * hero's shots, a figure firing one (a weapon the game cannot fire for it refused). */
        s_record(7720 + -s_api->hero_held(&held) + held.count);
        s_record(7730 + -s_api->figure_held(s_mod, s_figure, &held));
        s_record(7730 + -s_api->figure_held(s_mod, s_figure + 1, &held));
        s_record(7740 + s_api->hero_shots(shots, 4) + 2 * shots[0].item);
        s_record(7760 + -s_api->figure_shot(s_mod, s_figure, &shots[0]));
        shots[0].item = 3;
        s_record(7760 + -s_api->figure_shot(s_mod, s_figure, &shots[0]));
        s_record(7800 + -s_api->play_travel(s_mod, 4));
        s_record(
            7900 + (s_api->level_name(1) != NULL && s_api->level_name(1)[0] == 'N')
            + 2 * (s_api->level_name(99) == NULL)
        );

        /* The game data folder call exists from interface 1.33. */
        if (s_api->api_minor >= 32) {
            /* Interface 1.33: a game the manifest does not declare is refused (-6), an id that is not a
             * game's is 0. */
            char folder[512];

            s_record(7970 + -s_api->game_data_dir(s_mod, "rac2", folder, sizeof folder));
            s_record(7980 + -s_api->game_data_dir(s_mod, "../up", folder, sizeof folder));
        }
    } else if (s_frames == 3) {
        s_record(7600 + -s_api->figure_pose(s_mod, s_figure, &pose));
        s_record(7730 + -s_api->figure_held(s_mod, s_figure, &held));
        s_record(7600 + -s_api->figure_remove(s_mod, s_figure));
    } else if (s_frames == 4) {
        /* Interface 1.9: a travel from the level's menu (a party's member taken along). */
        s_record(7810 + -s_api->play_travel(s_mod, 3));
    }
}

/* The gate (interface 1.9): around an update it reports the slot (8700 + slot before, 8720 + slot
 * after); before one it has the hero stand in elsewhere (8710 + the refusal, 0 accepted) and skips
 * the update of slot 2. */
static int world_gate(void* user, int slot, int phase) {
    const float where[3] = {1.0f, 2.0f, 3.0f};

    (void)user;

    /* After the update only the slot is reported. */
    if (phase == OPENRAC_MOBY_AFTER) {
        s_record(8720 + slot);
        return 0;
    }

    s_record(8700 + slot);
    s_record(8710 + -s_api->hero_stand_in(s_mod, where, -1));

    return slot == 2;
}

/* The hit watcher: reports victim and attacker (8800 + 10 * victim + attacker + 1) and takes back
 * what hurts more than 5. */
static int world_hit(void* user, const openrac_hit* hit) {
    (void)user;
    s_record(8800 + 10 * hit->victim + hit->attacker + 1);
    return hit->damage > 5.0f;
}

/* Interface 1.9, on the test's fake level (3 live mobys, slots 0 to 2, keys 0, 1 and none), a step
 * a frame (8000s). Frame 1: the list (count, keys, flags, a short buffer), slots by key, drives
 * (a dead slot refused, the flag shown), poses, kills, a spawn (driven), the hero's slot, eyes,
 * bolts, a stand-in outside the gate, a hit posted, and the gate and the watcher asked for after
 * load (refused); the level's scenes (none playing, one started and then playing with its frames,
 * a request dropped). Frame 2 (the level loaded again): no drive left. */
static void world_frame(void) {
    openrac_moby list[8];
    openrac_moby_deletion deletion = {sizeof deletion, 0, 0, 0, 0, 0};
    float camera[3] = {0};
    openrac_moby pose = {0};
    openrac_hit hit = {sizeof hit, 1, 0, 4, 3.0f, {1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    const float eyes[24] = {0};
    const float where[3] = {0};

    int i, n, frame = -1;

    /* Each entry tells the call its size. */
    for (i = 0; i < 8; i++) {
        list[i].size = sizeof list[i];
    }

    pose.size = sizeof pose;

    /* Frame 1 asks everything; frame 2, after the level loaded again, only the drives. */
    if (s_frames == 1) {
        n = s_api->moby_list(list, 8);
        s_record(8000 + n);

        /* Each live moby's key and flags. */
        for (i = 0; i < n; i++) {
            s_record(8010 + list[i].key + 1);
            s_record(8020 + (int)list[i].flags);
        }

        s_record(8030 + s_api->moby_list(list, 2));
        s_record(8040 + s_api->moby_slot(1));
        s_record(8050 + s_api->moby_slot(7) + 1);
        s_record(8055 + (s_api->moby_uid(1) == 1006) + (s_api->moby_uid(5) == -1));
        s_record(8060 + -s_api->moby_drive(s_mod, 0, 1));
        s_record(8060 + -s_api->moby_drive(s_mod, 0, 0));
        s_record(8060 + -s_api->moby_drive(s_mod, 1, 1));
        s_record(8070 + -s_api->moby_drive(s_mod, 5, 1));
        s_api->moby_list(list, 8);
        s_record(
            8080 + (int)(list[0].flags & OPENRAC_MOBY_DRIVEN)
            + (int)(list[1].flags & OPENRAC_MOBY_DRIVEN)
        );
        pose.position[0] = 4.0f;
        pose.scale = 2.0f;
        s_record(8100 + -s_api->moby_pose(s_mod, 1, &pose));
        s_record(8110 + -s_api->moby_pose(s_mod, 5, &pose));
        s_record(8120 + -s_api->moby_kill(s_mod, 2));
        s_record(8130 + -s_api->moby_kill(s_mod, 5));
        s_record(8140 + s_api->moby_spawn(s_mod, 77, &pose));
        n = s_api->moby_list(list, 8);
        s_record(8160 + n);
        s_record(8170 + (int)(list[n - 1].flags & OPENRAC_MOBY_DRIVEN));
        /* Copies (1.25): slot 1 may be copied, slot 0 is listed; a copy of 1, none of a dead slot. */
        s_record(8150 + s_api->moby_copy_check(s_mod, 1));
        s_record(8155 + s_api->moby_copy_check(s_mod, 0));
        s_record(8250 + s_api->moby_copy(s_mod, 1, 2));
        s_record(8260 + s_api->moby_copy(s_mod, 7, 0));
        s_record(8180 + s_api->figure_slot(s_mod, -1));
        s_record(8190 + s_api->figure_slot(s_mod, 0) + 1);
        s_record(8200 + -s_api->play_eyes(s_mod, eyes, 2));
        s_record(8210 + -s_api->play_eyes(s_mod, eyes, 20));
        s_record(8220 + -s_api->play_eyes(s_mod, NULL, 0));
        s_record(8300 + s_api->bolts(5) - 100);
        s_record(8320 + -s_api->play_overlay_pause(s_mod, 1));
        s_record(8330 + -s_api->play_skip(s_mod));
        s_record(8340 + -s_api->play_notice(s_mod, "Waiting for the other players to arrive"));
        s_record(8350 + s_api->scene_playing(&frame) + 1 + frame);
        s_record(8360 + -s_api->play_scene(s_mod, 3));
        s_record(8370 + s_api->scene_playing(&frame));
        s_record(8380 + (frame == 42));
        s_record(8390 + -s_api->play_scene(s_mod, -1));
        s_record(8600 + -s_api->moby_hide(s_mod, 1, 1));
        s_record(8610 + -s_api->moby_hide(s_mod, 5, 1));
        s_record(8620 + -s_api->moby_deletion(2, &deletion));
        s_record(8630 + deletion.by);
        s_record(8640 + deletion.by_mod);
        s_record(8650 + -s_api->moby_deletion(1, &deletion));
        s_record(8660 + -s_api->camera_position(camera));
        s_record(8670 + (int)camera[0]);
        s_record(8400 + -s_api->hero_stand_in(s_mod, where, -1));
        s_record(8500 + -s_api->moby_hit(s_mod, &hit));
        hit.victim = 5;
        s_record(8500 + -s_api->moby_hit(s_mod, &hit));
        s_record(8900 + -s_api->on_moby_update(s_mod, world_gate, NULL));
        s_record(8910 + -s_api->on_moby_hit(s_mod, world_hit, NULL));
    } else if (s_frames == 2) {
        n = s_api->moby_list(list, 8);
        s_record(8600 + n);
        s_record(8610 + (int)(list[1].flags & OPENRAC_MOBY_DRIVEN));
    }
}

/* Interface 1.12, a step a frame. Frame 1 (in a level): the hero's pose set (the test's game
 * names Test_Add, which the mod holds, as the hero's update), the collision triangles (3, two
 * read), a prop made (one outside the mod's folder and one missing refused) and posed at (1, 2, 3)
 * at scale 2, a second prop of it fixed to joint 5 of the moby in slot 3, then to the hero's attach
 * point 1 (interface 1.18; no moby in slot 4 and no attach point 2 refused), a sound loaded (a
 * missing one refused) and played, its voice changed and stopped.
 * Frame 2 (another hook point named, the level loaded again): the pose refused, the prop gone, the
 * same mesh asked for again. */
static void motion_frame(void) {
    openrac_pose pose;
    openrac_collision_triangle tris[2];
    openrac_prop_pose where;

    float skin[32] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
                      1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3, 0, 0, 1};
    float bad[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    openrac_moby_model mm;
    volatile float zero = 0.0f;
    const float lo[3] = {0.0f, 0.0f, 0.0f};
    const float hi[3] = {8.0f, 8.0f, 8.0f};
    uint32_t voice;
    int sound;

    memset(&pose, 0, sizeof pose);
    pose.size = sizeof pose;
    memset(tris, 0, sizeof tris);
    memset(&where, 0, sizeof where);
    where.size = sizeof where;
    where.position[0] = 1.0f;
    where.position[1] = 2.0f;
    where.position[2] = 3.0f;
    where.rotation[3] = 1.0f;
    where.scale = 2.0f;

    /* Frame 1 sets the pose and makes the prop; later frames move and remove it. */
    if (s_frames == 1) {
        pose.position[0] = 5.0f;
        s_record(9500 + -s_api->hero_set_pose(s_mod, &pose));
        s_record(9510 + s_api->collision_triangles(lo, hi, tris, 2) + 10 * (int)tris[1].type);
        s_prop = s_api->prop_create(s_mod, "board.glb");
        s_record(9540 + s_prop);
        s_record(9540 + -s_api->prop_create(s_mod, "../test-b/board.glb"));
        s_record(9540 + -s_api->prop_create(s_mod, "missing.glb"));
        s_record(9550 + -s_api->prop_pose(s_mod, s_prop, &where));
        s_record(9550 + -s_api->prop_pose(s_mod, s_prop + 1, &where));
        s_api->prop_animate(s_mod, s_prop, 2, 1.5f, 1);
        {
            const float offset[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.5f, 0, 0, 1};
            const int held = s_api->prop_create(s_mod, "board.glb");
            s_record(9660 + -s_api->prop_attach(s_mod, held, 3, 5, 0, offset));
            s_record(9660 + -s_api->prop_attach(s_mod, held, 4, 5, 0, NULL));
            s_record(9670 + -s_api->prop_attach(s_mod, held, 3, 1, OPENRAC_ATTACH_HELD, offset));
            s_record(9670 + -s_api->prop_attach(s_mod, held, 3, 2, OPENRAC_ATTACH_HELD, NULL));
            {
                /* Where they were drawn: the posed one at its pose; the fixed one not drawn on
                 * its joint yet; another mod's not ours. */
                float at[16];
                memset(at, 0, sizeof at);
                s_record(9680 + -s_api->prop_frame(s_mod, s_prop, at) + (at[12] == 1.0f ? 0 : 5));
                s_record(9680 + -s_api->prop_frame(s_mod, held, at));
                s_record(9680 + -s_api->prop_frame(s_mod, s_prop + 2, at));
            }
        }
        /* Interface 1.33: the prop's skin (two joints: the bind pose, and 3 along x), the refusals
         * (a prop that is not there, a value that is not a number, too many joints, no matrices),
         * the skin taken off and put on again. */
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop, skin, 2));
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop + 2, skin, 2));
        bad[0] = 0.0f / zero;
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop, bad, 1));
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop, skin, OPENRAC_PROP_JOINTS_MAX + 1));
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop, NULL, 2));
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop, NULL, 0));
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop, skin, 2));
        sound = s_api->sound_load(s_mod, "beep.wav");
        s_record(9560 + sound);
        s_record(9560 + -s_api->sound_load(s_mod, "missing.wav"));
        voice = s_api->sound_play(s_mod, sound, 0.5f, 2.0f, 1);
        s_record(9570 + (int)voice);
        s_record(9580 + -s_api->sound_set(NULL, voice, 1.0f, 1.0f)); /* not the mod's voice */
        s_record(9580 + -s_api->sound_set(s_mod, voice, 1.0f, 1.0f));
        s_api->sound_stop(s_mod, voice);
        s_record(9580 + -s_api->sound_set(s_mod, voice, 1.0f, 1.0f));
        {
            openrac_haze haze[2];
            openrac_camera cam;
            memset(haze, 0, sizeof haze);
            haze[0].position[0] = 4.0f;
            haze[0].radius = 1.0f;
            haze[0].strength = 0.5f;
            haze[1].radius = -1.0f;
            s_record(9590 + -s_api->haze_set(s_mod, haze, 2)); /* a radius below 0 */
            haze[1].radius = 0.0f;
            s_record(9590 + -s_api->haze_set(s_mod, haze, 2));
            memset(&cam, 0, sizeof cam);
            cam.size = sizeof cam;
            cam.eye[0] = 6.0f;
            s_record(9590 + -s_api->camera_set(s_mod, &cam)); /* rows not unit vectors */
            cam.forward[0] = 1.0f;
            cam.left[0] = 1.0f;
            cam.up[2] = 1.0f;
            s_record(9590 + -s_api->camera_set(s_mod, &cam)); /* rows not at right angles */
            cam.left[0] = 0.0f;
            cam.left[1] = 1.0f;
            s_record(9590 + -s_api->camera_set(s_mod, &cam));
            memset(&cam, 0, sizeof cam);
            cam.size = sizeof cam;
            s_record(9600 + -s_api->camera_view(&cam) + (int)cam.eye[0]);
            /* Interface 1.33: a bad channel, amplitude or count is refused (-1) and never reaches the
             * host; a good one is handed on (0). */
            s_record(9670 + -s_api->camera_shake(s_mod, 2, 0.1f, 10));
            s_record(9670 + -s_api->camera_shake(s_mod, 0, 1.5f, 10));
            s_record(9670 + -s_api->camera_shake(s_mod, 1, 0.1f, 601));
            s_record(9670 + -s_api->camera_shake(s_mod, 0, 0.15f, 30));
        }

        /* The culling bypass exists from interface 1.33. */
        if (s_api->api_minor >= 32) {
            /* Interface 1.33: the culling bypass. A value other than 0 or 1 is refused (-1), 1 is taken
             * in a level in play (0), 0 gives it back, and 1 again leaves it on for the host to read. */
            s_record(9820 + -s_api->camera_visibility_bypass(s_mod, 2));
            s_record(9820 + -s_api->camera_visibility_bypass(s_mod, 1));
            s_record(9820 + -s_api->camera_visibility_bypass(s_mod, 0));
            s_record(9820 + -s_api->camera_visibility_bypass(s_mod, 1));
        }

        /* The item ID calls exist from interface 1.33. */
        if (s_api->api_minor >= 32) {
            /* Interface 1.33. The test game is not Ratchet & Clank, so reserving item IDs is unknown
             * (-1). An ammo panel offset past the range is refused (-1), one in range is taken (0) and
             * zero gives it back (0). A weapon the mod never registered is not granted (-6). */
            const uint32_t item = 36;

            s_record(9830 + -s_api->rac1_reserve_item_ids(s_mod, &item, 1));
            s_record(9840 + -s_api->rac1_ammo_panel_offset(s_mod, 3, 2000, 0));
            s_record(9840 + -s_api->rac1_ammo_panel_offset(s_mod, 3, 10, -20));
            s_record(9840 + -s_api->rac1_ammo_panel_offset(s_mod, 3, 0, 0));
            s_record(9850 + -s_api->rac1_weapon_grant(s_mod, 36));
        }

        {
            openrac_hud_text line;
            memset(&line, 0, sizeof line);
            strcpy(line.text, "KICKFLIP");
            line.x = 0.5f;
            line.y = 0.8f;
            line.scale = 0.1f;
            s_record(9610 + -s_api->hud_text_set(s_mod, &line, 1)); /* a scale too small */
            line.scale = 1.0f;
            s_record(9610 + -s_api->hud_text_set(s_mod, &line, 1));
        }
        s_record(9620 + s_api->hero_sound_play(s_mod, 26, 0));
        s_record(9630 + s_api->hero_sound_play(s_mod, 0, 1));
        /* Interface 1.33: a model of the mod's board.glb (asked for twice: the same handle; a path
         * outside the mod's folder and a missing file refused), the moby in slot 1 drawn with it,
         * and the refusals (a slot with no moby, a model that is not the mod's, unknown flags, a
         * short size, a value that is not a number, no struct); a handle that is not the mod's
         * finds the slot taken; cleared, cleared again, and set again with the game's joints. */
        s_model = s_api->model_create(s_mod, "board.glb");
        s_record(9700 + s_model);
        s_record(9710 + s_api->model_create(s_mod, "board.glb"));
        s_record(9720 + -s_api->model_create(s_mod, "../test-b/board.glb"));
        s_record(9720 + -s_api->model_create(s_mod, "missing.glb"));
        memset(&mm, 0, sizeof mm);
        mm.size = sizeof mm;
        mm.model = s_model;
        mm.matrix[0] = mm.matrix[5] = mm.matrix[10] = mm.matrix[15] = 1.0f;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        s_record(9730 + -s_api->moby_model_slot(s_mod, 5, &mm));
        mm.model = s_model + 5;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        mm.model = s_model;
        mm.flags = 2;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        mm.flags = 0;
        mm.size = 8;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        mm.size = sizeof mm;
        mm.matrix[1] = 0.0f / zero;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        mm.matrix[1] = 0.0f;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, NULL));
        s_record(9730 + -s_api->moby_model_slot((openrac_mod*)&s_model, 1, &mm));
        mm.model = -1;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        mm.model = s_model;
        mm.flags = 0;
        mm.matrix[12] = 2.0f;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        /* Interface 1.33: the mobys of class 511 in both scopes (the refusals: no scope, a scope
         * that is none of the port's, a class below 0, a model that is not the mod's, unknown
         * flags, no struct); another mod's handle finds the class taken in either scope while the
         * mod holds one; the menu scope given up, free for anyone. */
        mm.flags = 0;
        mm.matrix[12] = 0.0f;
        mm.matrix[13] = 3.0f;
        s_record(
            9740
            + -s_api->moby_model_class(s_mod, 511, OPENRAC_MODEL_WORLD | OPENRAC_MODEL_MENU, &mm)
        );
        s_record(9740 + -s_api->moby_model_class(s_mod, 511, 0, &mm));
        s_record(9740 + -s_api->moby_model_class(s_mod, 511, 4, &mm));
        s_record(9740 + -s_api->moby_model_class(s_mod, -1, OPENRAC_MODEL_WORLD, &mm));
        mm.model = s_model + 5;
        s_record(9740 + -s_api->moby_model_class(s_mod, 511, OPENRAC_MODEL_WORLD, &mm));
        mm.model = s_model;
        mm.flags = 2;
        s_record(9740 + -s_api->moby_model_class(s_mod, 511, OPENRAC_MODEL_WORLD, &mm));
        mm.flags = 0;
        s_record(9740 + -s_api->moby_model_class(s_mod, 511, OPENRAC_MODEL_WORLD, NULL));
        mm.model = -1;
        s_record(
            9740 + -s_api->moby_model_class((openrac_mod*)&s_model, 511, OPENRAC_MODEL_WORLD, &mm)
        );
        s_record(9740 + -s_api->moby_model_class(s_mod, 511, OPENRAC_MODEL_MENU, &mm));
        s_record(
            9740 + -s_api->moby_model_class((openrac_mod*)&s_model, 511, OPENRAC_MODEL_MENU, &mm)
        );
        s_record(
            9740
            + -s_api->moby_model_class(
                (openrac_mod*)&s_model, 511, OPENRAC_MODEL_WORLD | OPENRAC_MODEL_MENU, &mm
            )
        );
        /* Interface 1.33: the smoke with the game's texture 1 and blend 0x44 is made; a texture past
         * one byte, a spin rate past 1, a flag the port does not know and a null spawn are refused. */
        {
            static const float at[3] = {1.0f, 2.0f, 3.0f};
            static const float go[3] = {0.0f, 0.0f, 4.0f};
            openrac_particle_spawn sp = {0};
            sp.size = sizeof sp;
            sp.kind = OPENRAC_PARTICLE_SMOKE;
            sp.position[0] = at[0];
            sp.position[1] = at[1];
            sp.position[2] = at[2];
            sp.velocity[2] = go[2];
            sp.particle_size = 40000.0f;
            sp.life_ticks = 60;
            sp.color = 0x7F606060u;
            sp.texture = 1;
            sp.blend = 0x44;
            sp.rot = -0.0002f;
            s_record(9760 + -s_api->particle_spawn_ex(s_mod, &sp));
            sp.texture = 256;
            s_record(9760 + -s_api->particle_spawn_ex(s_mod, &sp));
            sp.texture = 1;
            sp.rot = 2.0f;
            s_record(9760 + -s_api->particle_spawn_ex(s_mod, &sp));
            sp.rot = -0.0002f;
            sp.flags = 2u;
            s_record(9760 + -s_api->particle_spawn_ex(s_mod, &sp));
            sp.flags = 0u;
            s_record(9760 + -s_api->particle_spawn_ex(s_mod, NULL));
        }
        /* Interface 1.33: the moby at 0x3F00 (class 511 to the test's game, not in the level's list) is drawn
         * with the model; the refusals: no moby there (0x4000, class -1), address 0, a model that is not the
         * mod's, unknown flags, a matrix value that is not a number and no struct. */
        {
            memset(&mm, 0, sizeof mm);
            mm.size = sizeof mm;
            mm.model = s_model;
            mm.matrix[0] = mm.matrix[5] = mm.matrix[10] = mm.matrix[15] = 1.0f;
            s_record(9770 + -s_api->moby_model_at(s_mod, 0x3F00, &mm));
            s_record(9770 + -s_api->moby_model_at(s_mod, 0x4000, &mm));
            s_record(9770 + -s_api->moby_model_at(s_mod, 0, &mm));
            mm.model = s_model + 5;
            s_record(9770 + -s_api->moby_model_at(s_mod, 0x3F00, &mm));
            mm.model = s_model;
            mm.flags = 2;
            s_record(9770 + -s_api->moby_model_at(s_mod, 0x3F00, &mm));
            mm.flags = 0;
            mm.matrix[1] = 0.0f / zero;
            s_record(9770 + -s_api->moby_model_at(s_mod, 0x3F00, &mm));
            mm.matrix[1] = 0.0f;
            s_record(9770 + -s_api->moby_model_at(s_mod, 0x3F00, NULL));

            /* Hiding the native model exists from interface 1.33. */
            if (s_api->api_minor >= 32) {
                mm.model = -1;
                mm.flags = OPENRAC_MODEL_HIDE_NATIVE;
                s_record(9770 + -s_api->moby_model_at(s_mod, 0x3F00, &mm));
            }
        }

        /* Interface 1.33: a texture of the game's format is registered and gets id 128; the same content
         * gets 128 again, other content 129; a null texture and a size too small are refused. Recorded as
         * 9790 + (id - 128) for an id, 9800 + -answer for a refusal. */
        if (s_api->api_minor >= 32) {
            static openrac_particle_texture pt;
            int id;

            memset(&pt, 0, sizeof pt);
            pt.size = sizeof pt;
            pt.indices[0] = 1;
            pt.clut[0] = 0x10;
            id = s_api->particle_texture_register(s_mod, &pt);
            s_record(
                id >= OPENRAC_PARTICLE_TEXTURE_FIRST ? 9790 + (id - OPENRAC_PARTICLE_TEXTURE_FIRST)
                                                     : 9800 + -id
            );
            id = s_api->particle_texture_register(s_mod, &pt);
            s_record(
                id >= OPENRAC_PARTICLE_TEXTURE_FIRST ? 9790 + (id - OPENRAC_PARTICLE_TEXTURE_FIRST)
                                                     : 9800 + -id
            );
            pt.indices[0] = 2;
            id = s_api->particle_texture_register(s_mod, &pt);
            s_record(
                id >= OPENRAC_PARTICLE_TEXTURE_FIRST ? 9790 + (id - OPENRAC_PARTICLE_TEXTURE_FIRST)
                                                     : 9800 + -id
            );
            pt.size = 4;
            s_record(9800 + -s_api->particle_texture_register(s_mod, &pt));
            pt.size = sizeof pt;
            s_record(9800 + -s_api->particle_texture_register(s_mod, NULL));
        }
    } else if (s_frames == 2) {
        openrac_joint_offset joints[2];

        s_record(9500 + -s_api->hero_set_pose(s_mod, &pose));
        s_record(9550 + -s_api->prop_pose(s_mod, s_prop, &where));
        /* The prop went with its level, and its skin with it. */
        s_record(9660 + -s_api->prop_set_skin(s_mod, s_prop, skin, 2));
        /* The joints, from a mod that no longer holds the hero's update: taken all the same. */
        memset(joints, 0, sizeof joints);
        joints[0].joint = 1;
        joints[0].rotation[3] = 1.0f;
        joints[1].joint = 2;
        joints[1].rotation[3] = 1.0f;
        s_record(9640 + -s_api->hero_set_joints(s_mod, joints, 2));
        s_record(9640 + -s_api->hero_set_joints(s_mod, joints, OPENRAC_JOINT_OFFSETS_MAX + 1));
        s_record(9650 + -s_api->hero_set_joints(s_mod, NULL, 0));
        /* The level was loaded again: the meshes of the last load's props are not this one's, so
         * the same mesh is asked for again (the port's list of them started again). */
        s_record(9660 + s_api->prop_create(s_mod, "board.glb"));
        /* The model went with its level too. */
        memset(&mm, 0, sizeof mm);
        mm.size = sizeof mm;
        mm.model = s_model;
        s_record(9730 + -s_api->moby_model_slot(s_mod, 1, &mm));
        s_record(9740 + -s_api->moby_model_class(s_mod, 511, OPENRAC_MODEL_WORLD, &mm));
    }
}

/* What a scene needs, on frame 1 in a level: the field of view refused without the camera and out
 * of range, taken with it; the HUD hidden; the music ducked (a gain past 1 refused); joints on the
 * moby in slot 1 (none on a slot with no moby, nor too many); joint 3's place; a looping sound on
 * the moby, stopped (none on a slot with no moby). */
static void cutscene_frame(void) {
    openrac_camera cam;
    openrac_joint_offset joint;
    float at[3] = {0.0f, 0.0f, 0.0f};
    float frame[12] = {0.0f};
    int voice;
    openrac_air air;

    /* The scene's calls run once, on the first frame. */
    if (s_frames != 1) {
        return;
    }

    s_record(9800 + -s_api->camera_fov(s_mod, 40.0f));
    memset(&cam, 0, sizeof cam);
    cam.size = sizeof cam;
    cam.forward[0] = 1.0f;
    cam.left[1] = 1.0f;
    cam.up[2] = 1.0f;
    s_record(9800 + -s_api->camera_set(s_mod, &cam));
    s_record(9810 + -s_api->camera_fov(s_mod, 200.0f));
    s_record(9810 + -s_api->camera_fov(s_mod, 0.5f));
    s_record(9810 + -s_api->camera_fov(s_mod, 40.0f));
    s_record(9820 + -s_api->hud_hide(s_mod, 1));
    s_record(9820 + -s_api->menu_option_set(s_mod, "rumble_strength", OPENRAC_MENU_OPTION_ON));
    s_record(9820 + -s_api->menu_option_set(s_mod, "vsync", 7));
    s_record(9830 + -s_api->music_volume(s_mod, 2.0f));
    s_record(9830 + -s_api->music_volume(s_mod, 0.25f));
    memset(&joint, 0, sizeof joint);
    joint.joint = 3;
    joint.rotation[3] = 1.0f;
    s_record(9840 + -s_api->moby_set_joints(s_mod, 1, &joint, 1));
    s_record(9840 + -s_api->moby_set_joints(s_mod, 6, &joint, 1));
    s_record(9840 + -s_api->moby_set_joints(s_mod, 1, &joint, OPENRAC_JOINT_OFFSETS_MAX + 1));
    joint.joint = 4;
    s_record(9840 + -s_api->moby_set_joint_poses(s_mod, 1, &joint, 1));
    joint.joint = 0x80000004u;
    s_record(9840 + -s_api->moby_set_joint_poses(s_mod, 1, &joint, 1));
    joint.joint = 3;
    s_record(9840 + -s_api->moby_set_joints(s_mod, 1, &joint, 1));
    s_record(9850 + -s_api->moby_joint_position(1, 3, at));
    s_record((int)at[0]);
    s_record(9850 + -s_api->moby_joint_position(6, 3, at));
    s_record(9850 + -s_api->moby_joint_frame(1, 3, frame));
    s_record((int)frame[0]);
    voice = s_api->moby_sound_play(s_mod, 1, 12, 1);
    s_record(9860 + voice);
    s_record(9870 + s_api->moby_sound_play(s_mod, 6, 12, 0));
    s_api->moby_sound_stop(s_mod, voice);
    memset(&air, 0, sizeof air);
    air.size = sizeof air;
    air.flags = OPENRAC_AIR_FOG | OPENRAC_AIR_BACKGROUND;
    air.fog_near = 10.0f;
    air.fog_far = 5.0f; /* nearer than it starts: refused */
    s_record(9880 + -s_api->scene_air(s_mod, &air));
    air.fog_far = 50.0f;
    air.fog_thickness = 0.5f;
    air.background[0] = 1.0f;
    air.weight = 1.0f;
    s_record(9880 + -s_api->scene_air(s_mod, &air));
    s_record(9890 + -s_api->time_stretch(s_mod, 9.0f));
    s_record(9890 + -s_api->time_stretch(s_mod, 2.0f));
    s_record(9900 + -s_api->tie_hide(s_mod, -1, 1));
    s_record(9900 + -s_api->tie_hide(s_mod, 7, 1));
    s_record(9900 + -s_api->tie_hide(s_mod, 3, 1));
}

/* Called each frame on the game's thread: runs the behaviour's step. */
static void on_frame(void* user) {
    (void)user;
    s_frames++;

    /* Each behaviour that steps a frame at a time runs its own step and nothing else. */
    if (s_cutscene && s_record != NULL) {
        cutscene_frame();
        return;
    }

    /* The world behaviour's step. */
    if (s_world && s_record != NULL) {
        world_frame();
        return;
    }

    /* The play behaviour's step. */
    if (s_play && s_record != NULL) {
        play_frame();
        return;
    }

    /* The hoverboard behaviour's step. */
    if (s_motion && s_record != NULL) {
        motion_frame();
        return;
    }

    /* The other behaviours report their tag each frame, and on the first the calls refused after
     * load. */
    if (s_record != NULL) {
        s_record(s_tag);

        /* A hook point taken after load is refused. */
        if (s_frames == 1) {
            void* original = NULL;

            s_record(1000 + -s_api->hook(s_mod, "Test_Add", "i32(i32)", (void*)add, &original));

            /* Interface 1.5: an entry after load is refused, and drawing outside the page is not
             * drawn. */
            if (s_menu) {
                s_record(1100 + -s_api->menu_entry(s_mod, "Late", menu_page, NULL));
                s_api->menu_text(s_mod, 0, 0, 1, 0, "OUTSIDE");
            }

            /* Interface 1.7: a page and a main-menu item after load are refused. */
            if (s_ui) {
                s_record(1400 + -s_api->ui_page(s_mod, 0, ui_page, NULL));
                s_record(1500 + -s_api->ui_main_item(s_mod, OPENRAC_UI_OPTIONS, "Late", 0));
                s_record(1600 + -s_api->ui_pause_item(s_mod, "Late", 0));
                s_record(1700 + -s_api->ui_specials_item(s_mod, "Late", 2));
            }

            /* Interface 1.6: the tick boundary after load is refused. */
            if (s_savestate) {
                char bytes[16] = {0};

                s_record(1200 + -s_api->on_tick_boundary(s_mod, on_tick_boundary, NULL));
                /* And a snapshot outside the boundary. */
                s_record(1300 + -s_api->savestate_save(bytes, sizeof bytes));
            }

            /* Interface 1.10: the developer menu's calls after load. */
            if (s_developer_menu) {
                s_record(1600 + (s_api->take_developer_menu_action(s_mod) == 0));
                s_record(
                    1700
                    + (s_api->developer_menu_set_label(s_mod, 1, "Too late")
                       == OPENRAC_HOOK_TOO_LATE)
                );
                /* Interface 1.19: a switch is set while loading or at the tick boundary only. */
                s_record(
                    1800 + (s_api->developer_menu_switch(s_mod, 3, 0) == OPENRAC_HOOK_TOO_LATE)
                );
            }
        }
    }
}

/* One view a frame: the game's camera, 64 by 48. */
static int views_begin(void* user, openrac_view* views, int max) {
    (void)user;

    /* No room for a view. */
    if (max < 1) {
        return 0;
    }

    views[0].kind = OPENRAC_VIEW_FULL;
    views[0].width = 64;
    views[0].height = 48;
    views[0].orientation[3] = 1.0f;

    return 1;
}

/* Counts the views ended and reports the total. */
static void views_end(void* user, const openrac_view* views, int count) {
    (void)user;
    (void)views;
    s_ended += count;

    /* The test reads the views ended through Test_Record, when it gave one. */
    if (s_record != NULL) {
        s_record(2000 + s_ended);
    }
}

/* Reports that the views are closing. */
static void views_closing(void* user) {
    (void)user;

    /* The test reads the closing through Test_Record, when it gave one. */
    if (s_record != NULL) {
        s_record(4000);
    }
}

/* Never called by the loader's test (no window); refuses, as a runtime without a headset would. */
static int32_t vk_create_instance(
    void* user, void* get_instance_proc_addr, const void* create_info, void** instance
) {
    (void)user;
    (void)get_instance_proc_addr;
    (void)create_info;
    (void)instance;
    return -3; /* VK_ERROR_INITIALIZATION_FAILED */
}

/* Called with each pad's report before the game reads it. */
static void on_pad(void* user, int port, uint8_t* report, int size) {
    (void)user;

    /* Port 0's first byte carries the tag, so the test sees each mod's change. */
    if (port == 0 && size > 0) {
        report[0] = (uint8_t)(report[0] + s_tag);
    }

    /* The input behaviour writes W and the mouse into the next two bytes. */
    if (s_input && size >= 3) {
        const openrac_input* in = s_api->input();

        report[1] = (uint8_t)((in->keys[26] & OPENRAC_KEY_HELD) ? 0x57 : 0); /* W */
        report[2] = (uint8_t)(in->mouse_dx + 0.5f);
        s_api->capture_mouse(s_mod, in->overlay ? 0 : 1);
    }
}

/* The host's rules heard (interface 1.14): its bytes as a number, 0 for none any more. */
static char s_big[OPENRAC_PARTY_RULES_MAX + 1];

/* The launcher changed the mod's settings (interface 1.15): its tag as it reads now. */
static void on_settings(void* user) {
    (void)user;
    s_record(12100 + (int)s_api->setting_int(s_mod, "tag"));
}

#if OPENRAC_MOD_TARGET_MINOR >= 43
/* A setting of a loaded mod changed (interface 1.43): the mod's number and the setting's. */
static void on_mod_setting(void* user, int index, int setting) {
    (void)user;
    s_record(16000 + 10 * index + setting);
}
#endif

/* The game in progress changed (interface 1.16): its data's size, and its first byte. */
static void on_save_data(void* user) {
    unsigned char first = 0;
    const uint32_t size = s_api->save_data_get(s_mod, NULL, 0);

    (void)user;

    /* The data is read only when there is some. */
    if (size > 0) {
        unsigned char bytes[16];

        s_record(
            13300
            + (int)(size <= sizeof bytes
                    && s_api->save_data_get(s_mod, bytes, sizeof bytes) == size)
        );
        first = bytes[0];
    }

    s_record(13100 + (int)size);
    s_record(13200 + first);
}

/* Reports the party's rules: their size and first letter, or 7000 when there are none. */
static void on_party_rules(void* user, const void* data, uint32_t size) {
    (void)user;
    s_record(data == NULL ? 7000 : 7000 + (int)size * 10 + ((const char*)data)[0] - 'a');
}

/* Over the game: a rectangle where the middle of the level's camera is, with its user data seen. */
static int overlay_user = 7;

/* Draws the rectangle where the camera's middle is. */
static void on_overlay(void* user, const openrac_overlay* overlay) {
    const float world[3] = {1.0f, 2.0f, 3.0f};
    float x = 0.0f;
    float y = 0.0f;

    /* The rectangle is drawn only for this mod's user data, a new enough overlay, and a visible
     * point. */
    if (user == &overlay_user && overlay->size >= sizeof(openrac_overlay)
        && overlay->project(overlay->context, world, &x, &y)) {
        overlay->rect(
            overlay->context,
            x,
            y,
            overlay->text_width(overlay->context, 8.0f, "A"),
            8.0f,
            0xFF0000FFu
        );
    }
}

/* A camera script watcher that is never called: its mod failed to load. */
static void failed_camera(void* user, int id, int started) {
    (void)user;
    (void)id;
    (void)started;
    s_record(9901);
}

/* A metal detector watcher that is never called: its mod failed to load. */
static int failed_metal(void* user, int slot, int key) {
    (void)user;
    (void)slot;
    (void)key;
    s_record(9902);

    return 0;
}

/* Loads the mod with the behaviour its settings name; 0 when loaded, another number says where it
 * stopped. */
OPENRAC_MOD_EXPORT int openrac_mod_load(const openrac_api* api, openrac_mod* mod) {
    s_api = api;
    s_frames = 0;
    s_mod = mod;
    s_input = 0;
    s_views = 0;
    s_ended = 0;
    s_menu = 0;
    s_savestate = 0;
    s_developer_menu = 0;
    s_ui = 0;
    s_play = 0;
    s_world = 0;
    s_figure = -1;
    s_tag = (int)api->setting_int(mod, "tag");
    s_record = (void (*)(int))api->function("Test_Record");
    const char* behaviour = api->setting_string(mod, "behaviour");

    api->log(mod, OPENRAC_LOG_INFO, behaviour);

    /* "native_handles": reports whether the Vulkan handles came with the device (14000s). */
    if (strcmp(behaviour, "native_handles") == 0) {
        const openrac_graphics* graphics = api->graphics();

        /* Not a Vulkan device: the load fails with 1. */
        if (graphics->backend != OPENRAC_GRAPHICS_VULKAN) {
            return 1;
        }

        const int has_handles = graphics->vk_device != NULL;

        /* The queue and its index are given exactly when the device is. */
        if ((graphics->vk_queue != NULL) != has_handles
            || (graphics->vk_queue_index != 0) != has_handles) {
            return 2;
        }

        s_record(14000 + has_handles);
        return 0;
    }

    /* "service_provider": offers "<id>/adder" (1.42). */
    if (strcmp(behaviour, "service_provider") == 0) {
        /* Services exist from interface 1.42, and the test's record function is needed. */
        if (api->api_minor < 42 || s_record == NULL) {
            return 23;
        }

        s_record(
            15000 + -api->service_provide(mod, TEST_MOD_ID "/adder", 2, &s_adder, sizeof s_adder)
        );
        /* Offered already (the first stays), another mod's name, no name after the slash, a capital,
         * version 0, no table, size 0. */
        s_record(
            15010 + -api->service_provide(mod, TEST_MOD_ID "/adder", 3, &s_adder, sizeof s_adder)
        );
        s_record(15020 + -api->service_provide(mod, "test-x/adder", 1, &s_adder, sizeof s_adder));
        s_record(15020 + -api->service_provide(mod, TEST_MOD_ID "/", 1, &s_adder, sizeof s_adder));
        s_record(
            15020 + -api->service_provide(mod, TEST_MOD_ID "/Adder", 1, &s_adder, sizeof s_adder)
        );
        s_record(
            15020 + -api->service_provide(mod, TEST_MOD_ID "/two", 0, &s_adder, sizeof s_adder)
        );
        s_record(15020 + -api->service_provide(mod, TEST_MOD_ID "/two", 1, NULL, sizeof s_adder));
        s_record(15020 + -api->service_provide(mod, TEST_MOD_ID "/two", 1, &s_adder, 0));

        /* A tag of 99 refuses after offering: its service goes with it. */
        if (s_tag == 99) {
            api->fail(mod, "offers a service, then refuses");
            return 24;
        }

        return 0;
    }

    /* "service_user": looks for test-a's (1.42). */
    if (strcmp(behaviour, "service_user") == 0) {
        openrac_service found;

        memset(&found, 0, sizeof found);
        found.size = sizeof found;

        /* Services exist from interface 1.42, and the test's record function is needed. */
        if (api->api_minor < 42 || s_record == NULL) {
            return 23;
        }
        /* Found in its load only when test-a loaded before it. */
        s_record(15300 + -api->service_find(mod, "test-a/adder", 1, &found));
        found.size = 4;
        s_record(15310 + -api->service_find(mod, "test-a/adder", 1, &found));

        /* The callback is taken once, during load. */
        if (api->on_mods_loaded(mod, services_ready, NULL) != OPENRAC_OK
            || api->on_mods_loaded(mod, NULL, NULL) != OPENRAC_E_TOO_LATE) {
            return 25;
        }

        /* A tag of 99 refuses after asking: its callback is never called. */
        if (s_tag == 99) {
            return 26;
        }

        return 0;
    }

    /* "z": watchers registered before an exclusive gate refuses. */
    if (behaviour[0] == 'z') {
        /* The watchers are taken before the gate. */
        if (api->on_camera_script(mod, failed_camera, NULL) != OPENRAC_HOOK_OK
            || api->on_metal_detect(mod, failed_metal, NULL) != OPENRAC_HOOK_OK) {
            return 20;
        }

        /* The gate is another mod's already: the load fails, and the watchers go with it. */
        if (api->on_moby_update(mod, world_gate, NULL) == OPENRAC_HOOK_TAKEN) {
            api->fail(mod, "the world gate is already taken");
            return 21;
        }

        return 22;
    }

    /* "fail": the load is refused. */
    if (behaviour[0] == 'f') {
        api->fail(mod, "this mod refuses on purpose");
        return 1;
    }

    /* "unknown_hook": carries on regardless; the loader does not. */
    if (behaviour[0] == 'u') {
        void* original = NULL;

        api->hook(mod, "Test_Nothing", "void()", (void*)add, &original);
        return 0;
    }

    /* "bad_signature": a hook with another signature, then one differing only in sign. */
    if (behaviour[0] == 'b') {
        void* original = NULL;
        const int other = api->hook(mod, "Test_Add", "void(i32)", (void*)add, &original);
        /* Differing only in sign is the same signature. */
        const int sign = api->hook(mod, "Test_Add", "u32(u32)", (void*)add, &original);

        return other == OPENRAC_HOOK_SIGNATURE && sign == OPENRAC_HOOK_OK ? 2 : 0;
    }

    /* "input": takes the keyboard and the mouse. */
    if (behaviour[0] == 'i') {
        s_input = 1;

        /* The keyboard is taken from interface 1.2. */
        if (api->api_minor < 2 || api->take_input(mod, OPENRAC_INPUT_KEYBOARD) != 0) {
            return 4;
        }

        api->capture_mouse(mod, 1);
    }

    /* "views": one view a frame and the Vulkan device. */
    if (behaviour[0] == 'v') {
        const openrac_view_source source =
            {sizeof source, NULL, views_begin, views_end, views_closing};
        const openrac_vulkan_setup setup = {sizeof setup, NULL, vk_create_instance, NULL, NULL};

        s_views = 1;

        /* Views exist from interface 1.4, and only with no graphics backend running. */
        if (api->api_minor < 4 || api->graphics()->backend != OPENRAC_GRAPHICS_NONE) {
            return 5;
        }

        /* Taken by another mod: refuse to load, as a mod that needs them would. */
        if (api->on_views(mod, &source) != OPENRAC_HOOK_OK) {
            return 6;
        }

        /* The Vulkan setup is taken by another mod: refuse to load. */
        if (api->setup_vulkan(mod, &setup) != OPENRAC_HOOK_OK) {
            return 7;
        }
    }

    /* "menu": a front-end menu entry. */
    if (behaviour[0] == 'm') {
        s_menu = 1;

        /* The menu entry exists from interface 1.5. */
        if (api->api_minor < 5
            || api->menu_entry(mod, "Join the fun", menu_page, NULL) != OPENRAC_HOOK_OK) {
            return 8;
        }

        /* An entry without a label or a page is refused. */
        if (api->menu_entry(mod, "", menu_page, NULL) != OPENRAC_HOOK_UNKNOWN
            || api->menu_entry(mod, "No page", NULL, NULL) != OPENRAC_HOOK_UNKNOWN) {
            return 9;
        }
    }

    /* "share": gives the test its handle, for the calls about other mods, and hears its settings
     * change; built for 1.43, it locks "tag", hears every mod's settings and draws over the menus. */
    if (strcmp(behaviour, "share") == 0) {
        void (*share)(openrac_mod*) = (void (*)(openrac_mod*))api->function("Test_Share");

        /* The test's function and the callback are there. */
        if (share == NULL || api->on_settings(mod, on_settings, NULL) != OPENRAC_HOOK_OK) {
            return 24;
        }

        share(mod);

#if OPENRAC_MOD_TARGET_MINOR >= 43
        /* A key it has not is no lock; a null callback is refused. */
        if (api->mod_settings_lock(mod, "missing") != OPENRAC_E_UNKNOWN
            || api->mod_settings_lock(mod, "tag") != OPENRAC_OK
            || api->on_mod_settings(mod, NULL, NULL) != OPENRAC_E_TOO_LATE
            || api->on_mod_settings(mod, on_mod_setting, NULL) != OPENRAC_OK
            || api->on_overlay_phases(
                   mod, on_overlay, &overlay_user, OPENRAC_OVERLAY_MENU | OPENRAC_OVERLAY_TITLE
               ) != OPENRAC_OK) {
            return 25;
        }
#endif
    }

    /* "keep": sets its own settings, hears the launcher's (1.15). */
    if (strcmp(behaviour, "keep") == 0) {
        /* Settings writes exist from interface 1.15; the callback is taken once, during load. */
        if (api->api_minor < 15 || s_record == NULL
            || api->on_settings(mod, on_settings, NULL) != OPENRAC_HOOK_OK
            || api->on_settings(mod, NULL, NULL) != OPENRAC_HOOK_TOO_LATE) {
            return 17;
        }

        s_record(12000 + -api->setting_set_int(mod, "tag", 42));
        s_record(12010 + -api->setting_set_int(mod, "missing", 1));
        s_record(12020 + -api->setting_set_bool(mod, "tag", 1));
        s_record(12030 + -api->setting_set_string(mod, "behaviour", "nope"));
        s_record(12040 + -api->setting_set_string(mod, "jump", "KeyW,ArrowUp"));
        s_record(12050 + -api->setting_set_string(mod, "jump", "NoSuchKey"));
        s_record(12060 + -api->setting_set_float(mod, "tag", 1.5));
        s_record(12300 + (int)api->setting_int(mod, "tag"));
        s_record(12200 + (strcmp(api->setting_string(mod, "jump"), "KeyW,ArrowUp") == 0));
    }

    /* "journal": its data kept with the saves (1.16). */
    if (behaviour[0] == 'j') {
        static unsigned char big[OPENRAC_SAVE_DATA_MAX + 1u];

        /* Save data exists from interface 1.16; the callback is taken once, during load. */
        if (api->api_minor < 16 || s_record == NULL
            || api->on_save_data(mod, on_save_data, NULL) != OPENRAC_HOOK_OK
            || api->on_save_data(mod, NULL, NULL) != OPENRAC_HOOK_TOO_LATE) {
            return 18;
        }

        s_record(13000 + -api->save_data_set(mod, "abc", 3));
        s_record(13010 + -api->save_data_set(mod, big, sizeof big));
        s_record(13020 + (int)api->save_data_get(mod, NULL, 0));
    }

    /* "rules": hears and publishes the party's rules. */
    if (behaviour[0] == 'r') {
        /* Party rules exist from interface 1.14; a rules text over the limit is refused. */
        if (api->api_minor < 14 || s_record == NULL
            || api->on_party_rules(mod, on_party_rules, NULL) != 0
            || api->party_rules_publish(mod, "abc", 3, "Bolts x2") != OPENRAC_HOOK_OK
            || api->party_rules_publish(mod, s_big, sizeof s_big, "") == OPENRAC_HOOK_OK) {
            return 16;
        }

        s_api = api;
    }

    /* "twelve": with no game behind them, the calls of interface 1.14 answer unknown; with no
     * stack, no packs. */
    if (behaviour[0] == 't') {
        float where[3] = {0, 0, 0};
        int blocked = 0;
        openrac_stand_in stand_in = {{0, 0, 0}, 0, 0, 0, 0};
        uint8_t missions[OPENRAC_MISSION_STATE_SIZE] = {0};
        char text[16] = {0};
        uint32_t digest = 0;
        openrac_save_info info = {sizeof info, 0, 0, 0, 0};
        openrac_shot2 shot = {sizeof shot};
        openrac_moby2 moby = {sizeof moby};
        openrac_packs_info packs = {sizeof packs, 0, 0};
        openrac_pack_entry pack = {sizeof pack, NULL, NULL, 0, NULL};

        /* Each call of interface 1.14 answers unknown without a game, and the packs are empty. */
        if (api->api_minor < 14
            || api->card_filter(mod, OPENRAC_CARD_PASS, "") != OPENRAC_HOOK_UNKNOWN
            || api->card_slot_hint(mod, 0) != OPENRAC_HOOK_UNKNOWN
            || api->coop_save_write(mod, 0, text, 1) != OPENRAC_HOOK_UNKNOWN
            || api->save_slot2("", 0, &info) != OPENRAC_HOOK_UNKNOWN
            || api->save_read2("", 0, text, sizeof text) != 0 || api->card_saves() != 0
            || api->card_note_write(mod, 0, "x") != OPENRAC_HOOK_UNKNOWN
            || api->card_note_read("coop", 0, text, sizeof text) != 0
            || api->shared_read(1, text, sizeof text) != OPENRAC_HOOK_UNKNOWN
            || api->shared_give(1, text, 1) != OPENRAC_HOOK_UNKNOWN
            || api->mission_state_read(0, missions) != OPENRAC_HOOK_UNKNOWN
            || api->mission_state_write(0, missions) != OPENRAC_HOOK_UNKNOWN
            || api->mission_state_clear(0, missions) != OPENRAC_HOOK_UNKNOWN
            || api->hero_place(mod, where, 0.0f, 0) != OPENRAC_HOOK_UNKNOWN
            || api->hero_grab(mod, 1, 0) != OPENRAC_HOOK_UNKNOWN
            || api->hero_release(mod) != OPENRAC_HOOK_UNKNOWN
            || api->hero_hold_at(mod, where, 0.0f) != OPENRAC_HOOK_UNKNOWN
            || api->hero_stand_in_as(mod, &stand_in, -1) != OPENRAC_HOOK_UNKNOWN
            || api->hero_stand_in_read(mod, &stand_in) != OPENRAC_HOOK_UNKNOWN
            || api->hero_revive(mod, NULL, 0) != OPENRAC_HOOK_UNKNOWN
            || api->hero_shots2(&shot, 1) != 0
            || api->figure_shot2(mod, 0, &shot) != OPENRAC_HOOK_UNKNOWN
            || api->moby_list2(&moby, 1) != 0
            || (api->on_camera_script(mod, NULL, NULL) != OPENRAC_HOOK_UNKNOWN
                && api->on_camera_script(mod, NULL, NULL) != OPENRAC_HOOK_TOO_LATE)
            || api->camera_script_play(mod, 0) != OPENRAC_HOOK_UNKNOWN
            || api->camera_script_view(where, where, where, NULL) != OPENRAC_HOOK_UNKNOWN
            || api->camera_script_show(mod, where, where) != OPENRAC_HOOK_UNKNOWN
            || api->level_line(where, where, &blocked) != OPENRAC_HOOK_UNKNOWN
            || api->play_scene_from(mod, 0, 0) != OPENRAC_HOOK_UNKNOWN
            || api->play_live_picture(mod, 1) != OPENRAC_HOOK_UNKNOWN
            || api->on_metal_detect(mod, NULL, NULL) != OPENRAC_HOOK_TOO_LATE
            || api->packs_info(&packs) != OPENRAC_HOOK_OK || packs.count != 0
            || api->packs_entry(0, &pack) != OPENRAC_HOOK_UNKNOWN
            || api->clipboard_set("x") != OPENRAC_HOOK_UNKNOWN
            || api->open_link("openrac://x") != OPENRAC_HOOK_UNKNOWN
            || api->world_family(text, sizeof text) != 0
            || api->sim_digest(0, &digest) != OPENRAC_HOOK_UNKNOWN
            || api->identity_key(text, sizeof text) != 0) {
            return 17;
        }
    }

    /* "hud-menu": draws over the level and its menus (1.31). */
    if (strcmp(behaviour, "hud-menu") == 0) {
        /* Phase 0, the layer bit alone, or a second take are refused; the three phases are
         * taken. */
        if (api->on_overlay_phases(mod, on_overlay, &overlay_user, 0) != OPENRAC_HOOK_UNKNOWN
            || api->on_overlay_phases(mod, on_overlay, &overlay_user, 0x80u) != OPENRAC_HOOK_UNKNOWN
            || api->on_overlay_phases(mod, NULL, NULL, OPENRAC_OVERLAY_MENU) != OPENRAC_HOOK_UNKNOWN
            /* the layer bit is no phase of its own (1.41) */
            || api->on_overlay_phases(mod, on_overlay, &overlay_user, OPENRAC_OVERLAY_UNDER_HUD)
                   != OPENRAC_HOOK_UNKNOWN
            || api->on_overlay_phases(
                   mod,
                   on_overlay,
                   &overlay_user,
                   OPENRAC_OVERLAY_PLAYING | OPENRAC_OVERLAY_MENU | OPENRAC_OVERLAY_UNDER_HUD
               ) != OPENRAC_HOOK_OK) {
            return 18;
        }
    } else if (behaviour[0] == 'h') { /* hud: draws over the game */

        /* The overlay is taken once, during load. */
        if (api->on_overlay(mod, NULL, NULL) != OPENRAC_HOOK_TOO_LATE
            || api->on_overlay(mod, on_overlay, &overlay_user) != OPENRAC_HOOK_OK
            || api->play_live_picture(mod, 0) != OPENRAC_HOOK_OK) {
            return 18;
        }
    }

    /* "savestate": the tick boundary and its snapshots. */
    if (behaviour[0] == 's') {
        s_savestate = 1;

        /* The tick boundary exists from interface 1.6. */
        if (api->api_minor < 6 || s_record == NULL
            || api->on_tick_boundary(mod, NULL, NULL) == OPENRAC_HOOK_OK
            || api->on_tick_boundary(mod, on_tick_boundary, NULL) != OPENRAC_HOOK_OK) {
            return 10;
        }
    }

    /* "developer_menu": items, switches, choices and looks. */
    if (behaviour[0] == 'd') {
        openrac_developer_menu_item items[] = {
            {"Empty", "Shift+Num0", 1, "Save"},
            {"Empty", "Ctrl+Num0", 2, "Load"},
            {"Invincible", NULL, 3, NULL},
            {"Speed", NULL, 4, NULL},
        };
        const openrac_developer_menu_item duplicate_action[] = {{"Other", NULL, 1, "Other"}};
        const char* speeds[] = {"x1", "x2", "x4"};
        const char* null_speed[] = {"x1", NULL};

        s_developer_menu = 1;

        /* The developer menu exists from interface 1.10; bad items, keys and choices are
         * refused. */
        if (api->api_minor < 10
            || api->developer_menu(mod, "Savestates", items, 4) != OPENRAC_HOOK_OK
            || api->developer_menu(mod, "Savestates", items, 4) != OPENRAC_HOOK_TAKEN
            || api->developer_menu(mod, "Developer", items, 4) != OPENRAC_HOOK_TAKEN
            || api->developer_menu(mod, "Other", duplicate_action, 1) != OPENRAC_HOOK_TAKEN
            || api->on_tick_boundary(mod, on_tick_boundary, NULL) != OPENRAC_HOOK_OK) {
            return 16;
        }

        /* Interface 1.19: item 3 a switch, item 4 a choice; nothing else is either. */
        if (api->api_minor < 19 || api->developer_menu_value(mod, 3) != -1
            || api->developer_menu_switch(mod, 3, 7) != OPENRAC_HOOK_OK
            || api->developer_menu_value(mod, 3) != 1
            || api->developer_menu_switch(mod, 99, 1) != OPENRAC_HOOK_UNKNOWN
            || api->developer_menu_choice(mod, 4, speeds, 3, 3) != OPENRAC_HOOK_UNKNOWN
            || api->developer_menu_choice(mod, 4, speeds, 0, 0) != OPENRAC_HOOK_UNKNOWN
            || api->developer_menu_choice(mod, 4, null_speed, 2, 0) != OPENRAC_HOOK_UNKNOWN
            || api->developer_menu_choice(mod, 4, speeds, 3, 1) != OPENRAC_HOOK_OK
            || api->developer_menu_value(mod, 4) != 1 || api->developer_menu_value(mod, 1) != -1
            || api->developer_menu_value(mod, 99) != -1) {
            return 23;
        }
        /* Interface 1.28: item 2 a locked row to read with a value, a progress bar and an icon;
         * item 1 set and cleared again; nothing for an unknown action, a short look or a NaN. */
        {
            openrac_developer_menu_look look = {0};
            openrac_developer_menu_look short_look = {0};
            look.size = sizeof look;
            look.flags = OPENRAC_DEVELOPER_MENU_INFO | OPENRAC_DEVELOPER_MENU_LOCKED;
            look.value = "24/40";
            look.progress = 1.5f;
            look.icon = "trophy";
            short_look.size = 8;

            /* The look exists from interface 1.28. */
            if (api->api_minor < 28 || api->developer_menu_look(mod, 2, &look) != OPENRAC_HOOK_OK
                || api->developer_menu_look(mod, 1, &look) != OPENRAC_HOOK_OK
                || api->developer_menu_look(mod, 1, NULL) != OPENRAC_HOOK_OK
                || api->developer_menu_look(mod, 99, &look) != OPENRAC_HOOK_UNKNOWN
                || api->developer_menu_look(mod, 1, &short_look) != OPENRAC_HOOK_UNKNOWN) {
                return 24;
            }

            look.progress = NAN;

            /* A NaN progress is refused. */
            if (api->developer_menu_look(mod, 1, &look) != OPENRAC_HOOK_UNKNOWN) {
                return 24;
            }
        }
        /* The host copies its strings, so the caller's stack storage can go away. */
        items[0].label = "Changed after registration";
    }

    /* "kerwan": a pack's files (pack_folder, "pack:" paths) and the language. */
    if (strcmp(behaviour, "kerwan") == 0) {
        char folder[512];
        char code[3];

        /* Packs and the language exist from interface 1.14. */
        if (api->api_minor < 14 || s_record == NULL) {
            return 18;
        }

        s_record(9700 + (api->pack_folder(folder, sizeof folder) > 0));
        s_record(9700 + api->pack_folder(folder, 2));
        s_record(9710 + api->sound_load(mod, "pack:level_03/cutscenes/line.wav"));
        s_record(9720 + -api->sound_load(mod, "pack:../escape.wav"));
        s_record(9720 + -api->sound_load(mod, "pack:level_03/missing.wav"));
        s_record(9720 + -api->sound_load(mod, "pack:"));
        s_record(9740 + api->game_language(code, sizeof code));
        s_record(code[0] * 256 + code[1]);
        s_record(9750 + api->game_language(code, 2));
    }

    /* "cutscene": the scene's calls, a step a frame. */
    if (strcmp(behaviour, "cutscene") == 0) {
        s_cutscene = 1;

        /* The scene's calls exist from interface 1.14, in an api table of their size. */
        if (api->api_minor < 14 || api->size < sizeof(openrac_api) || s_record == NULL) {
            return 19;
        }
    }

    /* "hoverboard": the motion calls, a step a frame. */
    if (behaviour[0] == 'h') {
        s_motion = 1;

        /* The motion calls exist from interface 1.12. */
        if (api->api_minor < 12 || s_record == NULL) {
            return 17;
        }
    }

    /* "play": the play calls, a step a frame. */
    if (behaviour[0] == 'p') {
        s_play = 1;

        /* The play calls exist from interface 1.8. */
        if (api->api_minor < 8 || s_record == NULL) {
            return 13;
        }
    }

    /* "world": the gate, the watcher and the world calls, a step a frame. */
    if (behaviour[0] == 'w') {
        const float where[3] = {0};

        s_world = 1;

        /* The world calls exist from interface 1.9. */
        if (api->api_minor < 9 || s_record == NULL) {
            return 14;
        }

        /* The gate and the watcher: one mod's each, taken during load; a second take (by this mod
         * too) and a stand-in outside the gate are refused. */
        if (api->on_moby_update(mod, world_gate, NULL) != OPENRAC_HOOK_OK
            || api->on_moby_update(mod, world_gate, NULL) != OPENRAC_HOOK_TAKEN
            || api->on_moby_update(mod, NULL, NULL) == OPENRAC_HOOK_OK
            || api->on_moby_hit(mod, world_hit, NULL) != OPENRAC_HOOK_OK
            || api->on_moby_hit(mod, world_hit, NULL) != OPENRAC_HOOK_TAKEN
            || api->hero_stand_in(mod, where, -1) != OPENRAC_HOOK_UNKNOWN) {
            return 15;
        }
    }

    /* "callback_only": the tick boundary and nothing else. */
    if (strcmp(behaviour, "callback_only") == 0) {
        /* The boundary is taken once, during load. */
        if (api->on_tick_boundary(mod, on_tick_boundary, NULL) != OPENRAC_HOOK_OK
            || api->on_pad(mod, on_pad, NULL) != OPENRAC_HOOK_OK) {
            return 18;
        }

        return 0;
    }

    /* "game_ui": two pages of the game's own menus. */
    if (behaviour[0] == 'g') {
        static const char* const letters[] = {"A", "B", "C"};
        const openrac_ui_item items[] = {
            {OPENRAC_UI_BUTTON, 0, "Find match", NULL, 0, 0},
            {OPENRAC_UI_TEXT, 0, "Player: Ratchet", NULL, 0, 0},
            {OPENRAC_UI_CHOICE, 0, "Code", letters, 3, 2},
            {OPENRAC_UI_CHOICE, 0, "Nothing to choose", NULL, 0, 0},
        };
        const char* const footer[] = {"Connected"};
        const openrac_ui_content content = {sizeof content, "Multiplayer", items, 4, footer, 1};
        int home;

        s_ui = 1;

        /* The game's menus exist from interface 1.7. */
        if (api->api_minor < 7 || s_record == NULL) {
            return 11;
        }

        home = api->ui_page(mod, 0, ui_page, NULL);
        s_ui_second = api->ui_page(mod, OPENRAC_UI_OWN_BACK, ui_page, NULL);

        /* A page without a callback; an item after an unknown one, without a label, or of no page
         * of the mod's; a page shown while none is on the screen: refused. */
        if (home != 0 || s_ui_second != 1
            || api->ui_page(mod, 0, NULL, NULL) != OPENRAC_HOOK_UNKNOWN
            || api->ui_main_item(mod, "quit", "X", home) != OPENRAC_HOOK_UNKNOWN
            || api->ui_main_item(mod, OPENRAC_UI_LOAD_GAME, "", home) != OPENRAC_HOOK_UNKNOWN
            || api->ui_main_item(mod, OPENRAC_UI_LOAD_GAME, "X", 9) != OPENRAC_HOOK_UNKNOWN
            || api->ui_open(mod, s_ui_second) != OPENRAC_HOOK_UNKNOWN
            || api->ui_main_item(mod, OPENRAC_UI_LOAD_GAME, "Multiplayer", home) != OPENRAC_HOOK_OK
            || api->ui_set(mod, home, &content) != OPENRAC_HOOK_OK
            || api->ui_set(mod, 5, &content) != OPENRAC_HOOK_UNKNOWN) {
            return 12;
        }

        /* Interface 1.9: the pause menu's Options items, without a label or of no page of the
         * mod's refused, two at most. */
        if (api->api_minor >= 9
            && (api->ui_pause_item(mod, "", home) != OPENRAC_HOOK_UNKNOWN
                || api->ui_pause_item(mod, NULL, home) != OPENRAC_HOOK_UNKNOWN
                || api->ui_pause_item(mod, "X", 9) != OPENRAC_HOOK_UNKNOWN
                || api->ui_pause_item(mod, "Multiplayer", home) != OPENRAC_HOOK_OK
                || api->ui_pause_item(mod, "Party", s_ui_second) != OPENRAC_HOOK_OK
                || api->ui_pause_item(mod, "Third", home) != OPENRAC_HOOK_UNKNOWN)) {
            return 13;
        }

        /* Interface 1.43: the pause menu's Specials items, of a list page, which keeps
         * more items than another page. */
        if (api->api_minor >= 43) {
            openrac_ui_item many[20];
            int list;
            int i;

            /* Twenty rows exceed the interactive-page limit and exercise the list capacity. */
            for (i = 0; i < 20; ++i) {
                many[i] = items[0];
            }

            {
                const openrac_ui_content long_list = {sizeof long_list, "Found", many, 20, NULL, 0};
                list = api->ui_page(mod, OPENRAC_UI_LIST, ui_page, NULL);

                /* Invalid registration takes no Specials slot; the items past the most are
                 * refused. */
                if (list != 2 || api->ui_specials_item(mod, "", list) != OPENRAC_HOOK_UNKNOWN
                    || api->ui_specials_item(mod, "X", 9) != OPENRAC_HOOK_UNKNOWN
                    || api->ui_specials_item(mod, "Found items", list) != OPENRAC_HOOK_OK
                    || api->ui_specials_item(mod, "Second", home) != OPENRAC_HOOK_OK
                    || api->ui_set(mod, list, &long_list) != OPENRAC_HOOK_OK
                    || api->ui_set(mod, home, &long_list) != OPENRAC_HOOK_OK
                    || api->ui_set(mod, home, &content) != OPENRAC_HOOK_OK) {
                    return 19;
                }
            }

            /* The rest of the Specials items are taken, and one more is refused. */
            for (i = 2; i < OPENRAC_UI_SPECIALS_ITEMS_MAX; ++i) {
                if (api->ui_specials_item(mod, "More", list) != OPENRAC_HOOK_OK) {
                    return 20;
                }
            }

            if (api->ui_specials_item(mod, "Past", list) != OPENRAC_HOOK_UNKNOWN) {
                return 20;
            }
        }
    }

    /* Every behaviour that loads hooks Test_Add. */
    if (api->hook(mod, "Test_Add", "i32(i32)", (void*)add, (void**)&s_add) != OPENRAC_HOOK_OK) {
        return 3;
    }

    api->on_frame(mod, on_frame, NULL);
    api->on_pad(mod, on_pad, NULL);

    return 0;
}
