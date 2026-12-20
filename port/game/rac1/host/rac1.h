/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank's host C, one copy for every version of the game (port/game/rac1/README.md).
 *
 * The files here are compiled into each version's program (hostgen.json, "host_shared") with that
 * version's translation (game_protos.h) and its table of names and addresses (rac1_version.h in
 * port/game/rac1-<version>/host). They are written with games/rac1's names for the game's functions
 * (func_001F8B6C, func_L00_002A8A20, func_0022C9A8__game) and its addresses inside RAC1_ADDR():
 * each version's table turns them into its own, so a fix written here holds for every disc.
 */
#ifndef OPENRAC_RAC1_H
#define OPENRAC_RAC1_H

#include "game_protos.h"
#include "openrac/game_host.h"

/* After the translation's prototypes: a version's table renames games/rac1's names to its own. */
#include "rac1_version.h"

#ifndef RAC1_ADDR
#error "rac1_version.h must define RAC1_ADDR"
#endif

/* Whether this version leaves out a function of the shared C: `#if !RAC1_OMIT(func_...)` around it,
 * and RAC1_OMIT_func_... 1 in the version's table with the reason (its decompilation has C of its
 * own for the function, or its catalogue places something else there, or its game never calls
 * it). */
#define RAC1_OMIT(f) RAC1_OMIT_##f

/* A ship destination's label (destinations.c): the text of an added destination's id, else 0. */
gaddr rac1_ship_destination_text(int id);
#define RAC1_DESTINATION_TEXT(id) rac1_ship_destination_text(id)
/* The game's own text id behind a template planet's ship list row (destinations.c), else the id. */
int rac1_ship_text_id(int id);

/* A function's name in this version, as a string (for logs and switches that name functions). */
#define RAC1_NAME_(f) #f
#define RAC1_NAME(f) RAC1_NAME_(f)

/* foreign_class.c: the moby classes this level imports from other levels' programs (its
 * classes.tsv), read as its program loads; the stand-in update of one (0: not imported). */
void rac1_foreign_classes_load(int level);
/* The imported classes' tables of their own levels, after the level's loader (foreign_class.c). */
void rac1_foreign_worlds_load(void);
int rac1_foreign_host_world_enter(gaddr moby);
void rac1_foreign_host_world_leave(int world);
gaddr rac1_foreign_class_update(int oclass);
/* How many classes this level imports (0 on a level that imports none). */
int rac1_foreign_class_count(void);

/* boot.c: a new game straight in `level` from the title, as --level N with OPENRAC_DIRECT. */
void rac1_start_level(int level);

/* options.c: once a frame, the game's options the port remembers between runs. */
void rac1_options_frame(void);

/* moby_pool.c: a WAD decompressed to `to` (hand.c's WadDecompress, after it wrote it): the gameplay
 * header's spare moby count raised while the level loader runs. */
void rac1_wad_decompressed(gaddr to);
/* The destination the planet texts and pictures are about now (destinations.c): the ship list's
 * row under the cursor, the one picked, else the planet Ratchet is on; -1 for an original
 * planet. */
int rac1_ship_destination_shown(void);
/* flight_pictures.c: the flight's lump decompressed to `to` (`made` bytes) gets an added
 * destination's picture and caption after its end; returns the bytes added (0 for any other
 * WAD). */
int rac1_flight_pictures(gaddr to, uint32_t made);
/* Copies the game's large font for those captions while a level is played (once a frame). */
void rac1_flight_font_capture(void);

/* scene_actors.c: hide the scene's missing actors during the flight update (pack), then
 * restore the list (unpack). */
void rac1_scene_actors_pack(void);
void rac1_scene_actors_unpack(void);

/* boot.c: the level programs ParseBin loaded since the start. */
uint32_t rac1_program_loads(void);

/* boot.c: how many moby arrays there have been: one more at each level program, and at each run of
 * LoadLevelGameplay (moby_pool.c), which is also every death of the hero: the level's loop reloads
 * the gameplay file within one frame, with no new program (level_runtime_and_menus.c,
 * fall_fade_pending), making all the mobys again and packing the placed ones anew without the
 * records killed before the last checkpoint. A record's slot can move and every spawned moby is
 * gone, so whatever names a slot or a moby holds for one generation only. */
uint32_t rac1_moby_generation(void);
/* Counts a rebuild of the level's mobys that came with no new program. */
void rac1_mobys_rebuilt(void);
/* The sim digest of `level` as its gameplay file was last loaded (sim_digest.h), 0 for another
 * level or none (moby_pool.c). */
uint32_t rac1_sim_digest(int level);

/* Whether a level runs: its program loaded and its loop not told to end (play.c). After the end
 * (a travel, the ship's flight out, Quit Game) the level's program is still there while the
 * flight between planets plays (DoSpaceTransition), with the space scene's mobys in place of the
 * level's: nothing of the level may be read or written then. */
int rac1_level_running(void);
/* The on-screen pad's context (touch.c; game_host.h, openrac_game_touch). */
int rac1_touch(const char** context, const char* hints[OPENRAC_TOUCH_HINTS_MAX]);

/* hero_place.c: the hero put somewhere by a mod, from the end of the tick's moby loop (asked by
 * play.c's table), and whether he stands where another could be put beside him. */
int rac1_hero_place(const float position[3], float yaw, uint32_t flags);
/* Puts the hero at the place asked, after the tick's moby loop. */
void rac1_hero_place_tick(void);
/* Whether the hero stands where another could be put beside him: on the level's ground, steady. */
int rac1_hero_steady(void);
/* hero_down.c: a dead hero kept down, brought back or sent to his checkpoint by a mod, from the end
 * of the tick's moby loop (asked by hero_revive). */
int rac1_hero_revive(const float position[3], uint32_t flags);
/* Carries out a revive asked for, after the tick's moby loop. */
void rac1_hero_down_tick(void);
/* hero_grab.c: what a moby's update does to the hero while another player stands in for him is kept
 * from this game's hero (begin and end with the stand-in, world.c; killed from Hero_OnKilled,
 * hero_down.c), what it sees of that player, and what it did; and the hero of this game held by a
 * mod, from the end of the tick's moby loop. */
int rac1_hero_guarded(void);
/* Notes that the stand-in's update called Hero_OnKilled. */
void rac1_hero_guard_killed(void);
/* Keeps this game's hero as he is before a stand-in's update. */
void rac1_hero_guard_begin(void);
/* Shows the update the stood-in player's `state`, `health` and airborne flag. */
void rac1_hero_guard_show(int32_t state, int32_t health, uint32_t flags);
/* What the stand-in's update did to the hero, for the mod: 1, or 0 with no update guarded. */
int rac1_hero_guard_read(
    float position[3], float* yaw, int32_t* state, int32_t* health, uint32_t* flags
);
/* Puts this game's hero back after a stand-in's update by `moby`. */
void rac1_hero_guard_end(gaddr moby);
/* Asks for this game's hero held by a mod, in `animation` (-1 his own) with GRAB_* `flags`: 1
 * asked, 0 with no level or hero. */
int rac1_hero_grab(int animation, uint32_t flags);
/* The place and yaw a held hero goes to: 1, or 0 with no hold asked. */
int rac1_hero_hold_at(const float position[3], float yaw);
/* Lets the held hero go: 1, or 0 with nothing held. */
int rac1_hero_let_go(void);
/* Takes, moves or lets go the held hero, after the tick's moby loop. */
void rac1_hero_grab_tick(void);
/* metal_detect.c: the metal detector's dig told to the mods, ahead of its update. */
void rac1_metal_detect(gaddr moby);

/* front_end.c: what the window's menus need of the game (game_host.h), and the levels' names. */
extern const openrac_front_end rac1_front_end;
extern const char* const rac1_level_names[];

/* play.c: what the mods' play calls need of the game (game_host.h, interfaces 1.8 and 1.9), and a
 * moby put in a pose (a figure, or a moby of the world a mod drives). */
extern const openrac_game_play rac1_play;
/* Whether `level`'s landing plays now. */
int rac1_landing(int level);
/* particles.c: the game's own particle effect with its options (openrac_api.particle_spawn_ex). 1
 * made, 0 the pool full, -1 not made (no level played, or a kind or version without it). */
struct openrac_game_particle_spawn;
int rac1_particle_spawn_ex(const struct openrac_game_particle_spawn* spawn);
/* particles.c: a mod's particle texture for the renderer (openrac_api.particle_texture_register):
 * the id (128 to 255), 0 when all are taken, -1 no level played. rac1_particle_texture_at gives the
 * guest addresses of an id's indices and palette (1 found, 0 not a registered id) for
 * render_native.c. */
/* The ids of a mod's particle textures (openrac_api.particle_texture_register, 1.33: the SDK's
 * OPENRAC_PARTICLE_TEXTURE_FIRST and _COUNT). */
#define RAC1_PARTICLE_TEXTURE_FIRST 128u
#define RAC1_PARTICLE_TEXTURE_COUNT 128
int rac1_particle_texture_register(const uint8_t* indices, const uint8_t* clut);
/* The guest addresses of particle texture `texture`'s indices and palette: 1, or 0 for an id not
 * registered. */
int rac1_particle_texture_at(uint8_t texture, uint32_t* pixels, uint32_t* clut);
void rac1_pose_moby(gaddr moby, const openrac_game_pose* pose);

/* shared.c: the progress a party shares. */
int rac1_shared_read(int tag, void* out, uint32_t size);
/* Merges a party's section `tag` into this game's, upward only: 1, or 0 for a size or tag not
 * this game's. */
int rac1_shared_give(int tag, const void* data, uint32_t size);
/* Copies `level`'s 16 mission flags into `out`: 1, or 0 outside a level. */
int rac1_mission_state_read(int level, uint8_t* out);
/* Sets `level`'s mission flags that `in` has: 1, or 0 outside a level. */
int rac1_mission_state_write(int level, const uint8_t* in);
/* Clears `level`'s mission flags that `flags` names: 1, or 0 outside a level. */
int rac1_mission_state_clear(int level, const uint8_t* flags);

/* collision.c: the collision triangles in a box for the mods (interface 1.12, game_host.h's
 * collision_triangles: openrac_collision_triangle records), read from the game's memory only. */
int rac1_collision_triangles(const float lo[3], const float hi[3], void* out, int max);
/* A mod's camera (camera_override.c, openrac_api.camera_set): its eye and rows (forward, left, up),
 * or NULL to let it go; and the camera the game made itself before the last view build. 1, or 0
 * outside a level. */
int rac1_camera_set(const float eye[3], const float rows[9]);
/* The camera the game made itself at the last view build: 1, or 0 before one in this program. */
int rac1_camera_view(float eye[3], float rows[9]);
/* Whether a mod's or the debug camera replaces the game's camera in the view build: 1, or 0. */
int rac1_camera_overridden(void);
/* The game's camera shake on the level camera (openrac_api.camera_shake): 1, or 0 when not
 * started. */
int rac1_camera_shake(int channel, float amplitude, int frames);

/* world.c: the level's mobys for the mods (interface 1.9): a moby's slot in the array (-1 none),
 * the mods' gate around each update (UpdateMobys, crash_state.c: 1 before it skips it), the hero's
 * stand-in ended after the update, and the points besides the camera that keep mobys near them
 * running (moby_pool.c's run list). */
int32_t rac1_moby_slot(gaddr moby);
int rac1_moby_gate(gaddr moby, int phase);
void rac1_stand_in_end(gaddr moby);
int rac1_stand_in_on(void);
int rac1_moby_eyes(const float** xyz);
int game_rac1_expanded_ram(void);
void game_rac1_warn_moby_grid_full(void);
gaddr rac1_expanded_grid_base(void);
gaddr rac1_expanded_grid_cell(unsigned x, unsigned y, int* count);
void game_rac1_update_expanded_moby_grid(gaddr moby, uint32_t next);
/* world.c's calls of play.c's table (game_host.h, openrac_game_play: the same names without
 * rac1_world_). */
int rac1_world_mobys(openrac_game_moby_state* out, int max);
int32_t rac1_world_moby_slot(int32_t key);
/* A placed moby's key, -1 for a spawned one. */
int32_t rac1_world_moby_key(gaddr moby);
int32_t rac1_world_moby_mission(int32_t slot);
int32_t rac1_world_moby_class(gaddr moby);
int32_t rac1_world_moby_uid(int32_t slot);
gaddr rac1_world_moby_at(int32_t slot);
void rac1_world_moby_kill(gaddr moby);
/* CreateMoby (func_0020D348) of a moby of the level's, also while the pause menu's mobys are the
 * current ones; 0 for none. */
gaddr rac1_world_create_moby(int32_t oclass);
void rac1_world_moby_hide(gaddr moby, int hidden);
int rac1_world_moby_deletion(int32_t slot, openrac_game_moby_deletion* out);
int rac1_world_camera_position(float out[3]);
int rac1_level_line(const float from[3], const float to[3], int* blocked);
/* Non-zero while the collision queries round as PCSX2 does, not as the console (collision.c). */
extern int rac1_coll_pcsx2_rounding;
/* The skeleton joint of the hero's attach point `point` on `moby` (figure_items.c), -1 for none. */
int rac1_attach_point_joint(gaddr moby, int point);
int rac1_collision_line(
    const float from[3],
    const float to[3],
    int level,
    int mobys,
    uint32_t ignore,
    float point[3],
    float normal[3],
    int32_t* surface,
    uint32_t* moby
);
int rac1_world_moby_run(int32_t slot, openrac_game_moby_run* out);
/* moby_pool.c's last run list of the level's mobys: how it treated `slot` (OPENRAC_MOBY_RUN_*, -1
 * not looked at, or none built this level load), how many were built and its camera; world.c's
 * whether the level's mobys are the current context (not the pause menu's). */
int rac1_moby_run(int32_t slot, uint32_t* runs, float camera[3]);
/* moby_pool.c: whether CreateMoby has `want` free slots left in the level's pool. */
int rac1_moby_pool_room(int want);
int rac1_level_mobys_current(void);
int32_t rac1_world_moby_spawn(int32_t oclass);
int32_t rac1_world_hero_slot(void);
void rac1_world_stand_in(const float position[3], gaddr moby);
void rac1_world_stand_in_as(
    const float position[3], gaddr moby, int32_t state, int32_t health, uint32_t flags
);
void rac1_world_post_hit(
    gaddr victim,
    gaddr attacker,
    uint32_t mask,
    float damage,
    const float position[3],
    const float velocity[3]
);
/* A hit record the collision queries wrote (collision.c), told to the mods. */
void rac1_world_hit_recorded(gaddr victim);
void rac1_world_eyes(const float* xyz, int count);
int32_t rac1_world_bolts(int32_t add);
void rac1_world_keep_running(int on);
void rac1_world_live_picture(int on);

/* play.c: whether `moby` is a figure made in this level load. figure_items.c: what a figure wears
 * and holds and the shots it fires (interface 1.9; play.c's table), its pieces put on its joints
 * after the moby loop, taken off with it, and whether a moby is a figure's (its shots: they hit
 * nothing here). crash_state.c: the moby whose update runs now, 0 for none. */
int rac1_figure_alive(gaddr moby);
int rac1_hero_held(openrac_game_held* out);
void rac1_figure_held(gaddr figure, const openrac_game_held* held);
int rac1_hero_shots(openrac_game_shot* out, int max);
int rac1_figure_shot(gaddr figure, const openrac_game_shot* shot);
int rac1_hero_shots2(openrac_game_shot2* out, int max);
int rac1_figure_shot2(gaddr figure, const openrac_game_shot2* shot);
void rac1_figure_shots_tick(void);
void rac1_figure_shots_remove(gaddr figure);
void rac1_figure_items_tick(void);
void rac1_figure_items_remove(gaddr figure);
int rac1_figure_owned(gaddr moby);
/* Whether `moby` is a player's shot (the hero's or a figure's): what a weapon fires or throws. */
int rac1_player_shot(gaddr moby);
/* A moby the line query also passes through, 0 for none: while a figure's shot is made. */
void rac1_coll_line_also_ignore(gaddr moby);
void rac1_figure_hit_dropped(const char* what);
gaddr rac1_updating_moby(void);

/* scenes.c: the level's in-game scenes for the mods (interface 1.9; play.c's table): the one
 * playing and a mod's to start, around the moby loop (crash_state.c: the game mode as it begins; a
 * scene its mobys started, and a mod's started once the player is in control, after it); and
 * whether a moby is an actor of the scene playing (world.c's listing). */
int32_t rac1_scene_playing(int32_t* frame);
int rac1_scene_start(int32_t scene);
int rac1_pickup_animation(int kind, int item);
int rac1_pickup_background(void);
/* screen_copy.c: whether this tick's world is the one the vendor draws to read back (play.c's
 * table). */
int rac1_world_read_back(void);
int rac1_infobot_presentation(openrac_infobot_presentation* out);
void rac1_pickup_tick(void);
/* camera_script.c: the game's camera scripts for the mods (interface 1.14; play.c's table), and
 * what ends or shows one at the end of the tick's moby loop. */
void rac1_camera_script_tick(void);
/* Frees the hero from a script's hold, back to moving on his own. */
void rac1_camera_script_free_hero(void);
/* The oldest script start or end the mods have not heard of: 1, or 0 with none. */
int rac1_camera_script_next(int32_t* id, int32_t* started);
/* The view and place of the script running, and whether it is a stand-in's: 1, or 0 for none. */
int rac1_camera_script_view(float eye[3], float rotation[3], float where[3], int32_t* stand_in);
/* Shows script `id` of another game here (a negative id ends it): 1 asked, 0 refused. */
int rac1_camera_script_play(int32_t id);
/* The view of the script shown here: 1, or 0 with none asked. */
int rac1_camera_script_show(const float eye[3], const float rotation[3]);
void rac1_scenes_loop_begin(void);
void rac1_scenes_tick(void);
int rac1_scene_actor(gaddr moby);

#endif /* OPENRAC_RAC1_H */
