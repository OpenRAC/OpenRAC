/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank (NTSC-U, SCUS-97199): the names and addresses of the shared host C
 * (port/game/rac1/host, rac1.h) in this version: games/rac1's name of each function the shared C
 * calls or defines, and the NTSC decomp's name of the same function; games/rac1's address of each
 * datum, and this version's. Paired by port/trespasser/translator/match (same instructions, or the same
 * instruction forming the address); the part below the mark is written and checked by
 * port/trespasser/translator/match/hostnames.py.
 */
#ifndef OPENRAC_RAC1_VERSION_H
#define OPENRAC_RAC1_VERSION_H

/* An address some functions take, as this version's C declares the argument: a plain int here. */
#define RAC1_ADDRESS_ARG int

/* Where this version's C has a function's floats, which the PAL C declares elsewhere: the sphere
 * queries' radius first (host/collision.c), the Blaster shot's angles last (host/figure_shots.c).
 * Both reach the console's functions in the same registers. */
#define RAC1_COLL_RADIUS_FIRST 1
#define RAC1_BLASTER_ANGLES_LAST 1

/* Level vtbl records carry moby update functions; the executable's vtbl is an empty sentinel. */
#define RAC1_MOBY_VTBL(level) rac1_moby_vtbl_address(level)

static inline unsigned rac1_moby_vtbl_address(int level) {
    static const unsigned addresses[] = {
        0x001EA300u, 0x0020BB00u, 0x001FAF80u, 0x001E3880u, 0x001DC900u, 0x00218C80u, 0x00201B80u,
        0x00211D00u, 0x001FC900u, 0x00209380u, 0x001DD600u, 0x0021B900u, 0x0020CB80u, 0x001F5880u,
        0x001FD280u, 0x001E3680u, 0x001E8900u, 0x001E7080u, 0x001F2D00u,
    };
    return level >= 0 && (unsigned)level < sizeof(addresses) / sizeof(addresses[0])
               ? addresses[level]
               : 0;
}

/* What this version leaves out of the shared C (rac1.h, RAC1_OMIT), and why. */
/* The game's particle routines (particles.c, openrac_api.particle_spawn_ex) are checked at PAL's addresses only. */
#define RAC1_OMIT_particle_spawn_ex 1
/* Level 0's 0x2EC6B8: the NTSC decomp's catalogue places its func_001E9448 there, which returns 0. */
#define RAC1_OMIT_func_L00_002EDB68 1
/* PAL's assign_moby_class_data, whose level vtbl is at another address in each program. */
#define func_001F4F90 game_FUN_001f4be0
#define func_001F4F90__game game_FUN_001f4be0__game
#define func_001FE588 game_FUN_001fdd58
#define func_001FE588__game game_FUN_001fdd58__game
#define func_001FE6C0 game_FUN_001fde90
#define func_001FE6C0__game game_FUN_001fde90__game
#define func_00213BB8 game_FUN_00212d68
/* FUN_L00_0025b6b8: the NTSC decomp's C takes the two vectors by address already. */
#define RAC1_OMIT_func_L00_0025C710 1
/* The boot loop draws its picture with draw_bootImage (FUN_002012b8), which boot_picture.c wraps. */
#define RAC1_OMIT_func_001F7680 1
/* FUN_0023a2c0, the pause menu mobys' update: the NTSC decomp has C for it. */
#define RAC1_OMIT_game_D_0023B578 1
/* Variants (variants.c) the NTSC decomp's catalogue names apart, each with C of its own. */
#define RAC1_OMIT_func_L00_00232A00 1 /* FUN_L00_002321a8 */
#define RAC1_OMIT_func_L00_0020A870 1 /* FUN_L00_0020a1f8, FUN_L00_0020a210, FUN_L00_0020a228 */
#define RAC1_OMIT_func_L01_002A2B68 1 /* FUN_L01_002a1968 */
#define RAC1_OMIT_func_L00_002E9A88 1 /* FUN_L00_002e85d8 */
#define RAC1_OMIT_func_L05_0031AAA8 1 /* FUN_L05_00319598, FUN_L16_002e4be0 */
#define RAC1_OMIT_func_L12_002C08A0 1 /* FUN_L12_002bf6d0 */
#define RAC1_OMIT_func_L13_0030AD88 1 /* FUN_L13_003098d0 */
/* PlayMovieEntryIfIdle's second copy in levels 2, 8 and 16 (variants.c): PAL's own, not mapped for
 * this disc yet. */
#define RAC1_OMIT_func_L02_00299F28 1
/* scale_ticks' third neighbour is FUN_001f96f8 itself here; catalogue.c has the first. */
#define RAC1_OMIT_func_L00_001FEED0 1
/* Entries the version map cannot pair, checked by hand. */
/* sceVu0Normalize, an entry inside the VU0 library object, which the map does not cut out. */
#define func_001252C0 game_FUN_00125180
/* sceVu0ScaleVector (0x1251E8): the decompilation has no C for it, and only a build with the disc
 * translated it, so a build without the disc called a stub from the level code (FUN_L00_0025aca0,
 * the moby hit test). rac1/host's version (PAL's func_00125328) is the US one too. */
#define func_00125328 game_FUN_001251e8
/* sceVu0UnitMatrix: the US game has C for it, so rac1/host's version is PAL's only. */
#define RAC1_OMIT_func_00125358 1

/* The items the US game's Options list is given (Language, Sound: its enter puts them there each
 * time); PAL's list, 0x1D4810 here (Language, Video, Sound), is still in the data, unused. */
#define RAC1_ADDR_0x0015F780u 0x0015F6A0u
#define RAC1_ADDR_0x001997D0u 0x001996D0u
#define RAC1_ADDR_0x001D4B90u 0x001D4840u

/* The class registration tables differ from PAL: class count, resources, and the empty executable
 * vtable live at these addresses in the US build. The slot tables are three in a row in both
 * versions (resources, updates, class ids), each 0x380 lower here: PAL's updates (0x1B3900,
 * resident_moby_class_data) are the US decomp's D_001B3580, which init_moby_instance copies into a
 * moby's update at +0x74; the US 0x1B3900 is the s16 class ids register_moby_class writes. */
#define RAC1_ADDR_0x00160000u 0x0015FF00u
#define RAC1_ADDR_0x001B3580u 0x001B3200u
#define RAC1_ADDR_0x001B3900u 0x001B3580u
#define RAC1_ADDR_0x001E8F00u 0x001E8B80u
/* register_moby_class (foreign_class.c). */
#define RAC1_ADDR_0x00203E78u 0x00203640u
/* resident_class_id_by_slot (foreign_class.c). */
#define RAC1_ADDR_0x001B3C80u 0x001B3900u

/* Where this version's decompilation declares a function otherwise: the type in its prototypes. */
/* ParseBin's result, the loaded level's entry. */
#define RAC1_TYPE_func_0012DA38_result long long
/* DrawTexturedQuad's colour and TEX0. */
#define RAC1_TYPE_func_001F5800_u64 long long
/* The boxes' colour, the box's depth, and the quad's colour and TEX0 (ui_rects.c). */
#define RAC1_TYPE_func_00201640_rgba unsigned long long
#define RAC1_TYPE_func_002014B8_rgba unsigned long long
#define RAC1_TYPE_func_002017C8_rgba unsigned long long
#define RAC1_TYPE_func_00234B48_data int
#define RAC1_TYPE_func_002017C8_z unsigned int
#define RAC1_TYPE_func_001F5988_u64 long long
/* The text lookup's result, a string's address. */
#define RAC1_TYPE_func_001FE540_result int
/* The sprite's TEX0 (FUN_00200468 here, PAL's func_00200CA0). */
#define RAC1_TYPE_func_00200CA0_tex0 unsigned long long
/* The hero's position (PAL gHeroPos D_0013F4D0: the hero record D_0013F450, here 0x0013F350,
 * plus 0x80), for crash reports (boot.c). */
#define RAC1_HERO_POS 0x0013F3D0u
/* The game's folder on the memory card, where its save files are (play.c, the mods' saves). */
#define RAC1_SAVE_FOLDER "BASCUS-97199RATCHET"
/* The game's memory card record (play.c): memory_card_state, whose card is 8 bytes shorter here
 * than PAL's. */
#define RAC1_CARD_STATE 0x0013D290u
#define RAC1_CARD_ERRORS 0xAC
#define RAC1_CARD_ACTIVE 0xC0
#define RAC1_CARD_OPERATION 0xD4
#define RAC1_CARD_PENDING 0xDC
#define RAC1_CARD_PENDING_CARD 0xE0
#define RAC1_CARD_SAVING 0xF4
/* The moby update loop (crash_state.c): PAL func_00213C78 is FUN_00212e28 here (the NTSC
 * decomp's C), with the list's head (FUN_0020d868, kept in D_0015FF24) and the steps before and
 * after each update (FUN_0020d580, FUN_0020def8). */
#define func_00213C78 game_FUN_00212e28
#define func_0020E6B8 game_FUN_0020d868
#define func_0020E3D0 game_FUN_0020d580
#define func_0020ED48 game_FUN_0020def8
#define RAC1_ADDR_0x00160024u 0x0015FF24u
/* A scene's actors (scene_actors.c): PAL's UpdateWorldObjectAnimation func_00204FC0 is FUN_00204790
 * here (the NTSC decomp's src/world/animation/update_world_object_animation.c), CreateMoby
 * func_0020D348 is FUN_0020c4f8 and FlushCache keeps its name; the version map pairs each as `same`
 * and the data below as `exact`. The US routine takes no parameter, and keeps the model record's
 * word at +8 at +0x48 of the transfer state (PAL +0x46). */
#define func_00204FC0 game_FUN_00204790
#define func_0020D348 game_FUN_0020c4f8
#define func_0020D440 game_FUN_0020c5f0
#define func_0020D440__game game_FUN_0020c5f0__game
#define func_00118D80 game_FlushCache
#define RAC1_TYPE_func_00204FC0_params void
#define RAC1_TYPE_novalis_draw_params void
#define RAC1_TYPE_novalis_draw_args
#define RAC1_TYPE_gaspar_strips_params                                                             \
    gaddr list, int count, float fraction, long long first, long long second
#define RAC1_TYPE_gaspar_strips_args list, count, fraction, first, second
#define RAC1_TRANSFER_PAD08 0x48
#define RAC1_ADDR_0x0018CC20u 0x0018CB20u
#define RAC1_ADDR_0x00160588u 0x00160488u
#define RAC1_ADDR_0x0013E130u 0x0013E030u
/* The level loader (moby_pool.c): PAL's LoadLevelGameplay func_L00_002422D8 is FUN_L00_00241940 here
 * (the NTSC decomp's src/overlays/shared/world/loaders/load_level_gameplay.c, ported from PAL's;
 * libraries.tsv pairs the two), a hook point under the wrap; its load state, PAL D_L00_00173F00,
 * is D_L00_00173E00 here (the same C reads the header from +4 of each). */
#define func_L00_002422D8 game_FUN_L00_00241940
#define func_L00_002422D8__hooked game_FUN_L00_00241940__hooked
#define RAC1_ADDR_L00_0x00173F00u 0x00173E00u
/* The run list's builder (moby_pool.c) is func_0020E6B8 above (FUN_0020d868); its group member lists
 * and target pointer table, PAL D_001C7AC0 and D_001C7C80 (the US build's own C of FUN_0020d868
 * forms these two). */
#define RAC1_ADDR_0x001C7AC0u 0x001C7740u
#define RAC1_ADDR_0x001C7C80u 0x001C7900u
/* The game's options the port remembers (options.c): PAL memcard_RestoreGame func_00209CE8 is
 * FUN_00209298 here and initialize_gameplay_sound_system func_0022DBE8 is FUN_0022c8d0 (the NTSC
 * decomp's memcard_restore_game.c and initialize_gameplay_sound_system.c); the language, PAL
 * D_0015EE88, and the playback mode, music and sound volumes, PAL D_0015EEE8..EEF0, are its
 * game_language and playback_mode, music_volume, sound_volume (include/rnc/globals.h,
 * gameplay/state/options.h). */
#define func_00209CE8 game_FUN_00209298
#define func_00209CE8__hooked game_FUN_00209298__hooked
#define func_0022DBE8 game_FUN_0022c8d0
#define func_0022DBE8__game game_FUN_0022c8d0__game
#define RAC1_TYPE_func_00209CE8_save gaddr
#define RAC1_ADDR_0x0015EE88u 0x0015ED88u
#define RAC1_ADDR_0x0015EEE8u 0x0015EDE8u
/* Gaspar's copy of AmbientStreamL07Update (variants.c): PAL 09:002F0B48 is 09:002EF7F8 here (the
 * catalogue's places of FUN_L07_002f8058), draw_level09_textured_surfaces PAL func_L09_002F0AA0 is
 * FUN_L09_002ef750 and its grid record PAL D_L09_001FCA00 is D_L09_001FC740 (the NTSC decomp's
 * asteroid.c), ScaleTableIntoBuffer PAL func_L02_002A5238 is FUN_L02_002a4058
 * (timed_activation_pads.c). */
#define func_L09_002F0B48 func_L09_002EF7F8
#define func_L02_002A5238 game_FUN_L02_002a4058
#define RAC1_ADDR_L05_0x001672C0u 0x001671C0u
#define RAC1_ADDR_L05_0x001B0CB0u 0x001B0930u
#define RAC1_ADDR_L09_0x001FCA00u 0x001FC740u
#define RAC1_ADDR_L09_0x002F0AA0u 0x002EF750u
/* A movie in a level (movie.c): PAL prepare_movie_playback func_L00_0029A940 is FUN_L00_002995d0
 * here, and what reads the parked RAM back, PAL func_L00_0029AB38, FUN_L00_002997c8 (the NTSC
 * decomp's 00295100.c). */
#define func_L00_0029A940 game_FUN_L00_002995d0
#define func_L00_0029A940__game game_FUN_L00_002995d0__game
#define func_L00_0029AB38 game_FUN_L00_002997c8
#define func_L00_0029AB38__game game_FUN_L00_002997c8__game
/* The level's scenes (scenes.c): PAL StartCutscene func_L00_00299B68 is FUN_L00_00298840 here,
 * its block, PAL cutscene_state D_L00_0016C960, is D_L00_0016C860. */
#define func_L00_00299B68 game_FUN_L00_00298840
#define RAC1_ADDR_L00_0x0016C960u 0x0016C860u
/* The follow camera's stick read and turn (camera_latch.c): PAL FollowCamera_ReadStickInput
 * func_L00_002E9E60 is FUN_L00_002e89b0 here; the pad's mirror and the camera's invert options,
 * PAL D_0015EEB4 and D_0015EEE0, are D_0015EDB4 and opt_cam_invert; the turn speed, the spring's
 * stiffness and damping and the camera block, PAL D_L00_0015F044, D_L00_00161D7C, D_L00_00161D80
 * and D_L00_00166F10, are D_L00_0015EF44, D_L00_00161CAC, D_L00_00161CB0 and D_L00_00166E10 (the
 * NTSC decomp's follow_camera_turn_and_pitch.c). */
#define func_L00_002E9E60 game_FUN_L00_002e89b0
#define func_L00_002E9E60__game game_FUN_L00_002e89b0__game
/* Ratchet's animation guard (hero_anim_guard.c): PAL set_hero_animation func_L00_00232C10 is
 * FUN_L00_002323b8 here. */
#define func_L00_00232C10 game_FUN_L00_002323b8
/* The mods' hero_hurt (play.c): PAL hero_change_health func_L00_002056D8 is FUN_L00_002050c0. */
#define func_L00_002056D8 game_FUN_L00_002050c0
/* Its hero_set_pose: PAL release_and_clear_hero_voice_slots func_L00_00207220 is
 * FUN_L00_00206c08 here. */
#define func_L00_00207220 game_FUN_L00_00206c08
/* The local pose decoder the port wraps (render_native.c). */
#define func_L00_00255B90 game_FUN_L00_00254b58
#define func_L00_00255B90__game game_FUN_L00_00254b58__game
#define func_L00_00232C10__game game_FUN_L00_002323b8__game
/* A class's texture scroll (class_scroll.c): PAL offset_moby_class_point_pairs func_L00_0024FFE8
 * is FUN_L00_0024efb0 here. */
#define func_L00_0024FFE8 game_FUN_L00_0024efb0
#define func_L00_0024FFE8__game game_FUN_L00_0024efb0__game
/* A new particle's record (render_native.c): PAL create_part func_00218928 is FUN_00217a30 here,
 * and its other entry func_L00_00268760 is FUN_L00_002678c0. */
#define func_00218928 game_FUN_00217a30
#define func_00218928__game game_FUN_00217a30__game
#define func_L00_00268760 game_FUN_L00_002678c0
#define func_L00_00268760__game game_FUN_L00_002678c0__game
/* The ship's landing shadow (ship_shadow.c): PAL draw_light_flare func_0022F258 is FUN_0022df40
 * here. */
#define func_0022F258 game_FUN_0022df40
#define func_0022F258__game game_FUN_0022df40__game
/* Ratchet's held pieces a mod hid (world.c): PAL update_hero_item_moby_flags func_L00_00233950 is
 * FUN_L00_002330d0 here. */
#define func_L00_00233950 game_FUN_L00_002330d0
#define func_L00_00233950__game game_FUN_L00_002330d0__game
#define RAC1_ADDR_0x0015EEB4u 0x0015EDB4u
#define RAC1_ADDR_0x0015EEE0u 0x0015EDE0u
#define RAC1_ADDR_L00_0x0015F044u 0x0015EF44u
#define RAC1_ADDR_L00_0x00161D7Cu 0x00161CACu
#define RAC1_ADDR_L00_0x00161D80u 0x00161CB0u
#define RAC1_ADDR_L00_0x00166F10u 0x00166E10u

/* The camera scripts (camera_script.c): CameraScript, CameraScript2, set_camera_position and
 * set_camera_rotation are the NTSC decomp's jet_mount, jet_end_mount and its own two names, by their
 * labels in scripted_camera.h; the camera up now, PAL's g_current_follow_cam, keeps the 0x100 of
 * the block it lies in. HeroEnterMoveState is its shared hero_set_state. */
#define func_L00_002EBF50 game_FUN_L00_002eaaa0
#define func_L00_002EBF50__game game_FUN_L00_002eaaa0__game
#define func_L00_002EC0C8 game_FUN_L00_002eac18
#define func_L00_002EC0C8__game game_FUN_L00_002eac18__game
#define func_L00_002EBE88 game_FUN_L00_002ea9d8
#define func_L00_002EBE88__game game_FUN_L00_002ea9d8__game
#define func_L00_002EBEE0 game_FUN_L00_002eaa30
#define func_L00_002EBEE0__game game_FUN_L00_002eaa30__game
#define func_L00_00222B80 game_FUN_L00_002223f8
#define func_L00_00217718__game game_FUN_L00_00216f90__game
#define RAC1_ADDR_L00_0x00166F00u 0x00166E00u
/* The level camera's shake channels (camera_override.c rac1_camera_shake): gCameraLvl is D_L00_00166C80 here (PAL D_L00_00166D80), its shake at +0x160. Paired by
 * the code that reads it (93 sites for the camera, the shake word's own reader), both in the US level-0 program. */
#define RAC1_ADDR_L00_0x00166EE0u 0x00166DE0u

/* The page menu's (front_end.c, mod_ui.cpp), checked by hand in the US data and code: the title's
 * main page (initialize_menu_preview_scene's), the Options page (its back is the main page, its
 * seqs 0xBE..0xC0), the memory card's prompt widget (draw_prompt_box's) and the frame mobys'
 * slots, 0x10 bytes lower than the map's guess: PAL's MenuSystem has four words more. */
#define RAC1_ADDR_0x001D4948u 0x001D45C8u
#define RAC1_ADDR_0x001D4B08u 0x001D4788u
#define RAC1_ADDR_0x001D29D0u 0x001D2650u
#define RAC1_ADDR_0x001D6120u 0x001D5D90u
/* The touch pad's map page (touch.c): menu_system.current and the map's page, by hand from the US
 * decomp (menu_system.h, menu_pages.h), 0x380 lower as the menu data around them. */
#define RAC1_ADDR_0x001D5F74u 0x001D5BF4u
#define RAC1_ADDR_0x001CF798u 0x001CF418u
#define RAC1_ADDR_0x001CF538u 0x001CF1B8u
/* The map's selection (touch.c: level_map_selection, map_state.h), 0x100 lower. */
#define RAC1_ADDR_0x001A01F0u 0x001A00F0u
/* The help prompt's frames left, owner and message (touch.c), from the US decomp's
 * try_set_help_message. */
#define RAC1_ADDR_0x0015F6B0u 0x0015F5D0u
#define RAC1_ADDR_0x0015F6B4u 0x0015F5D4u
#define RAC1_ADDR_0x00161388u 0x00161288u
/* MobySetAnimation, which the US decomp's update_menu_system calls as FUN_00212ed8; the map pairs
 * PAL's with 0x212F58. */
#define func_00213D28 game_FUN_00212ed8
/* The large font's glyph table (mod_ui.cpp's page widths), after the normal and small ones as in
 * PAL: the US decomp's large_font_metrics. */
#define RAC1_ADDR_0x001DFB10u 0x001DF790u

/* The mods' play (play.c): PAL MobyBlendAnimation func_00213DE0 is FUN_00212f90 here (the NTSC
 * decomp's gameplay/animation/blend_moby_animation, the map pairing them as `same`) and
 * memcard_MakeWholeSave func_0020BA00 is FUN_0020abb0 (its start_memory_card_save calls it); the
 * level a load goes to, PAL D_0015F6E4, is 0x15F600 (`exact`), and the level loop's end, PAL
 * D_L00_0015F650, is D_L00_0015F570 (the loop's `while` in the NTSC decomp's
 * src/overlays/shared/rendering/00245c28.c). */
#define func_00213DE0 game_FUN_00212f90
#define func_0020BA00 game_FUN_0020abb0
#define RAC1_ADDR_0x0015F6E4u 0x0015F600u
#define RAC1_ADDR_L00_0x0015F650u 0x0015F570u
/* The world (world.c): PAL PostHitMessage func_L00_0025AC00 is FUN_L00_00259bc8 here, whose C has
 * the damage last (RAC1_POST_HIT_DAMAGE_LAST), and record_moby_hit func_L00_0025AAC0 is
 * FUN_L00_00259a88 (the NTSC decomp's find_moby_hit.c); the hit ring, PAL D_L00_00178200, is
 * D_L00_00178100 (its hero_check_damage.c), the file-order table, PAL D_L00_001ACB00, D_L00_001AC780
 * (its load_level_gameplay.c's moby_index_remap), and the end of the placed mobys, PAL D_0016001C,
 * 0x15FF1C (`exact`). */
#define RAC1_POST_HIT_DAMAGE_LAST 1
#define func_00215570 game_FUN_00214720
#define func_L00_0025A778 game_FUN_L00_00259740
#define func_L00_0025AC00 game_FUN_L00_00259bc8
#define func_L00_0025AC00__game game_FUN_L00_00259bc8__game
#define func_L00_0025AAC0 game_FUN_L00_00259a88
#define func_L00_0025AAC0__game game_FUN_L00_00259a88__game
/* DeleteMoby (world.c's wrap of it): PAL func_0020D678 is FUN_0020c828 here (generated below). */
#define func_0020D678__game game_FUN_0020c828__game
#define RAC1_ADDR_L00_0x00178200u 0x00178100u
#define RAC1_ADDR_L00_0x001ACB00u 0x001AC780u
#define RAC1_ADDR_0x0016001Cu 0x0015FF1Cu
/* The items posed from Ratchet's (item_pose.c), from the NTSC decomp's C, which names each by its
 * address: HandItemUpdate func_00225E00 is update_menu_preview_class_pose (FUN_00224b70) here,
 * func_00225FB8 update_menu_preview_animation_transform (FUN_00224d28), func_002260A8
 * update_menu_preview_pose_and_attachments (FUN_00224e18); what they call: build_moby_bone_transform
 * (PAL func_0020DAF8), copy_matrix3x4 (func_001FA480), normalize_vector_triplet (func_00214F78),
 * refresh_moby_spatial_bounds_from_basis (func_0020EEE8), detach_manipulator (func_0020D9D8),
 * attach_manipulator (func_0020D960); the class table and binding output menu_item_info (PAL
 * D_001864D0), class_pose_manipulator (0x1D6160) and the previews' two manipulators, the one put
 * back on joint 0x16 (0x1D61A0) and the one on 0x17 (0x1D61E0), as the NTSC decomp's
 * hand_gadget.h and the three files place them. */
#define func_00225E00 game_FUN_00224b70
#define func_00225FB8 game_FUN_00224d28
#define func_002260A8 game_FUN_00224e18
#define func_0020DAF8 game_FUN_0020cca8
#define func_001FA480 game_FUN_001fa2b8
#define func_00214F78 game_FUN_00214128
#define func_0020EEE8 game_FUN_0020e098
#define func_0020D9D8 game_FUN_0020cb88
#define func_0020D960 game_FUN_0020cb10
#define RAC1_ADDR_0x00225E00u 0x00224B70u
#define RAC1_ADDR_0x00225FB8u 0x00224D28u
#define RAC1_ADDR_0x002260A8u 0x00224E18u
#define RAC1_ADDR_0x001864D0u 0x001863D0u
#define RAC1_ADDR_0x001D6160u 0x001D5DD0u
#define RAC1_ADDR_0x001D61A0u 0x001D5E10u
#define RAC1_ADDR_0x001D61E0u 0x001D5E50u
/* The world under a menu (world.c): PAL select_moby_context func_L00_00235FF8 is FUN_L00_00235668
 * here, its context word, PAL D_L00_0015F808, D_L00_0015F728, and the level's array kept aside
 * while the pause menu's is up, PAL D_L00_0015FB28 and D_L00_0015FB2C, D_L00_0015FA70 and
 * D_L00_0015FA74 (the NTSC decomp's ui/hud/00234fd0.c); the pause menu's tick, PAL
 * func_L00_00277A88, is FUN_L00_00276bd0, and update_mode_freeze, PAL func_001FD3E8, FUN_001fce28
 * (its rendering/00245c28.c, the level loop). */
#define func_L00_001F3958 game_FUN_001f0b58
#define func_L00_00217718 game_FUN_L00_00216f90
#define func_L00_00211908 game_FUN_L00_00211250
#define func_L00_00211908__game game_FUN_L00_00211250__game
#define func_L00_00235FF8 game_FUN_L00_00235668
#define func_L00_00277A88 game_FUN_L00_00276bd0
#define func_L00_00277A88__game game_FUN_L00_00276bd0__game
#define func_001FD3E8 game_FUN_001fce28
#define func_001FD3E8__hooked game_FUN_001fce28__hooked
#define RAC1_ADDR_L00_0x0015F808u 0x0015F728u
#define RAC1_ADDR_L00_0x0015F8D0u 0x0015F7F0u
#define RAC1_ADDR_L00_0x0015F8E8u 0x0015F808u
#define RAC1_ADDR_L00_0x0015F8F0u 0x0015F810u
#define RAC1_ADDR_L00_0x0015F8FCu 0x0015F81Cu
#define RAC1_ADDR_L00_0x0015F900u 0x0015F820u
#define RAC1_ADDR_L00_0x0015FB28u 0x0015FA70u
#define RAC1_ADDR_L00_0x0015FB2Cu 0x0015FA74u
/* The title loop's exit (front_end.c title_exit), PAL space_load_pending D_0015F690, which
 * transition.c's title loop waits on: the NTSC decomp's transition_do_transition waits on
 * space_load_pending D_0015F5B0 (its game_globals.h). 0x15F590 is freeze_fmt_time, a format string
 * (draw_dialog_text.c), never 0: the port's main menu rows (Exit, the mods') were never put in. */
#define RAC1_ADDR_0x0015F690u 0x0015F5B0u

/* Shared explosion capture for enhanced water. */
#define func_L00_0025F4A8 game_FUN_L00_0025e450
#define func_L00_0025F4A8__game game_FUN_L00_0025e450__game

/* The hero moved by a mod (play.c, interface 1.12): PAL advance_hero_animation func_L00_00232EF0
 * is FUN_L00_00232670 here (a hook point, Hero_AdvanceAnimation), update_hero_moby
 * func_L00_00208E98 FUN_L00_00208820, update_hero_world_matrices func_L00_002098B8
 * FUN_L00_00209240, update_hero_equipped_items func_L00_00210FE0 FUN_L00_00210928 (the NTSC
 * decomp's gameplay/hero/air_accel.c), begin_draw_frame func_001F7B40 FUN_001f7978 and
 * euler_rotation_matrix func_001FA218 FUN_001fa050, as games/rac1's names_ntsc.tsv pairs them. */
#define func_L00_00232EF0 game_FUN_L00_00232670
#define func_L00_00205CC0 game_FUN_L00_002056a8
#define func_L00_00208E98 game_FUN_L00_00208820
#define func_L00_002098B8 game_FUN_L00_00209240
#define func_L00_00210FE0 game_FUN_L00_00210928
#define func_001F7B40 game_FUN_001f7978
#define func_001FA218 game_FUN_001fa050

/* Aridia's counter anchors (hud.c): l02_hud_counter_left/right_anchor_x of the NTSC decomp
 * (src/overlays/l02/hud_counter.c, read by draw_hud_counter FUN_L02_0023cda8). */
#define RAC1_ADDR_L02_0x0015FA1Cu 0x0015F944u
#define RAC1_ADDR_L02_0x0015FA20u 0x0015F948u

/* The ship computer's list (rac1/host/destinations.c): the NTSC decomp declares FUN_00221800
 * (the same bytes as PAL's) as void (menu, s32). Its levels' copy, FUN_L00_0027f448, is a function
 * of its own there, so host/ship_menu.c sends it through the same wrap and runs that copy's C. */
int rac1_ntsc_ship_menu_game(gaddr menu, int unused);
#define RAC1_SHIP_MENU_RESULT void
#define RAC1_SHIP_MENU_PARAMS gaddr menu, int unused
#define RAC1_SHIP_MENU_CALL(menu) rac1_ntsc_ship_menu_game(menu, unused)
#define RAC1_SHIP_MENU_RETURN(result)                                                              \
    do {                                                                                           \
        (void)(result);                                                                            \
        return;                                                                                    \
    } while (0)
/* print_moby_class_sizes, wrapped for the imported moby classes (foreign_class.c). */
#define RAC1_FOREIGN_CLASSES 1
/* Drek's Fleet's lock marker takes its four floats first here; the other discs' programs list its
 * four colour bytes first (rac1/host/hud.c). */
#define RAC1_LOCK_MARKER_FLOATS_FIRST 1
#define func_L00_00242120 game_FUN_L00_00241788
#define func_L00_00242120__game game_FUN_L00_00241788__game

/* Imported moby classes' tables (rac1/host/foreign_class.c): the level's camera, rail, volume and
 * path globals in level 0's program (the level loader's stores in this version's C (gen/prep load_level_gameplay.c)). */
#define RAC1_ADDR_L00_0x0015F050u 0x0015EF50u
#define RAC1_ADDR_L00_0x0015F054u 0x0015EF54u
#define RAC1_ADDR_L00_0x0015F7ECu 0x0015F70Cu
#define RAC1_ADDR_L00_0x0015F7F0u 0x0015F710u
#define RAC1_ADDR_L00_0x001601A4u 0x001600E4u
#define RAC1_ADDR_L00_0x001601A8u 0x001600E8u
#define RAC1_ADDR_L00_0x001601ACu 0x001600ECu
#define RAC1_ADDR_L00_0x001601B0u 0x001600F0u
#define RAC1_ADDR_L00_0x001601B4u 0x001600F4u
#define RAC1_ADDR_L00_0x001601B8u 0x001600F8u
#define RAC1_ADDR_L00_0x001601BCu 0x001600FCu
#define RAC1_ADDR_L00_0x001601C0u 0x00160100u
#define RAC1_ADDR_L00_0x001601C4u 0x00160104u
#define RAC1_ADDR_L00_0x001601C8u 0x00160108u
#define RAC1_ADDR_L00_0x001B0830u 0x001B04B0u
#define RAC1_ADDR_L00_0x001ABBC0u 0x001AB840u /* level_moby_groups */
/* draw_visibomb_outside_zone_overlay in the NTSC decomp's visibomb_zone_timer.c:
 * PAL's DrawTiledScreenOverlay (func_L01_00303810), including the retail call under the wrap. */
#define func_L01_00303810 game_FUN_L01_00302438
#define func_L01_00303810__game game_FUN_L01_00302438__game
/* PAL's draw_projected_fading_quad (func_L06_0030D3E8), with the retail call under the wrap. */
#define func_L06_0030D3E8 game_FUN_L06_0030bfa8
#define func_L06_0030D3E8__game game_FUN_L06_0030bfa8__game

/* The ship list's planet picture (flight_pictures.c): PAL update_menu_stream_image func_002209A0
 * is FUN_0021f990 here, register_8bit_texture func_00205660 FUN_00204e30 and
 * flush_pending_texture_uploads func_0020C2F8 FUN_0020b4a8 (the NTSC decomp's same calls). */
#define func_002209A0 game_FUN_0021f990
#define func_002209A0__game game_FUN_0021f990__game
#define func_00205660 game_FUN_00204e30
#define func_0020C2F8 game_FUN_0020b4a8

/* The quad routine (effect_quad.c) as the PS2 model runs it from the retail program (renderer
 * tests): its address, gp, the display list's write pointer, and the game memory it reads (the
 * camera's view matrix and position, the screen scale and offset, two constants). */
#define RAC1_QUAD_ENTRY 0x001F7D30u
#define RAC1_QUAD_GP 0x00166C00u
#define RAC1_QUAD_LIST_POINTER 0x00160F00u
#define RAC1_QUAD_GLOBALS 0x00186F40u, 0x180u, 0x0018CE80u, 0x40u, 0x00160B20u, 0x20u
/* PartProc, the particle renderer (render_native.c), run the same way on the whole game memory.
 * It picks VRAM for its textures and queues their uploads (count and cursor: the words it reads at
 * gp - 0x77E8 and gp - 0x7D8C), which flush_pending_texture_uploads writes to the list. The model
 * puts them 0x60000 bytes (1536 blocks) past the cursor, clear of the port's later uploads. */
#define RAC1_PARTPROC_ENTRY 0x00217C18u
#define RAC1_PARTPROC_UPLOADS 0x0020B4A8u
#define RAC1_PARTPROC_QUEUE 0x0015F418u
#define RAC1_PARTPROC_CURSOR 0x0015EE74u
#define RAC1_PARTPROC_LEAD 0x00060000u

/* ---- generated below ---- */

/* Functions: games/rac1's name, this version's. */
#define func_00116078 game_printf
#define func_00116248 game_sprintf
#define func_00122598 game_sceGsSyncV
#define func_0012DA38 game_FUN_0012d8f8
#define func_0012DA38__game game_FUN_0012d8f8__game
#define func_0012DDC0 game_FUN_0012dc80
#define func_001E9E70 game_FUN_001e9ab8
#define func_001E9E70__game game_FUN_001e9ab8__game
#define func_001EC210 game_FUN_001ebe68
#define func_001EFE10 game_FUN_001efa68
#define func_001F2608 game_FUN_001f2260
#define func_001F2608__game game_FUN_001f2260__game
#define func_001F4630 game_FUN_001f4280
#define func_001F4630__game game_FUN_001f4280__game
#define func_001F4868 game_FUN_001f44b8
#define func_001F4868__game game_FUN_001f44b8__game
#define func_001F4A00 game_FUN_001f4650
#define func_001F4A78 game_FUN_001f46c8
#define func_001F4AF0 game_FUN_001f4740
#define func_001F4BB8 game_FUN_001f4808
#define func_001F4E08 game_FUN_001f4a58
#define func_001F4E08__game game_FUN_001f4a58__game
#define func_001F5148 game_FUN_001f4d98
#define func_001F5148__game game_FUN_001f4d98__game
#define func_001F5368 game_FUN_001f4fb8
#define func_001F5368__game game_FUN_001f4fb8__game
#define func_001F55C0 game_FUN_001f5210
#define func_001F55C0__game game_FUN_001f5210__game
#define func_001F5800 game_FUN_001f5450
#define func_001F5800__game game_FUN_001f5450__game
#define func_001F6668 game_FUN_001f62b0
#define func_001F6668__game game_FUN_001f62b0__game
#define func_001F7070 game_FUN_001f7090
#define func_001F7560 game_FUN_001f7580
#define func_001F75D0 game_FUN_001f75f0
#define func_001F7C60 game_FUN_001f7a98
#define func_001F7DD8 func_001F7C10
#define func_001F7E98 func_001F7CD0
#define func_001F7EF8 game_FUN_001f7d30
#define func_001F84AC game_FUN_001f82e4
#define func_001F852C game_FUN_001f8364
#define func_001F856C game_FUN_001f83a4
#define func_001F8B6C game_FUN_001f89a4
#define func_001F91B8 game_FUN_001f8ff0
#define func_001F9F90 game_FUN_001f9dc8
#define func_001F9FA8 game_FUN_001f9de0
#define func_001FA898 game_FUN_001fa6d0
#define func_001FE540 game_FUN_001fdd10
#define func_001FE540__hooked game_FUN_001fdd10__hooked
#define func_001FFFB8 game_FUN_001ff780
#define func_001FFFB8__game game_FUN_001ff780__game
#define func_L00_0023B140 game_FUN_L00_0023a7a8
#define func_L00_0023B140__game game_FUN_L00_0023a7a8__game
#define func_00217EE8 game_FUN_00217048
#define func_00217F68 game_FUN_002170c8
#define func_00218188 game_FUN_002172c0
#define func_002181F0 game_FUN_00217328
#define func_0021A610 game_FUN_002196b8
#define func_0021A610__game game_FUN_002196b8__game
#define func_L00_002781D8 game_FUN_L00_002772c0
#define func_L00_002781D8__game game_FUN_L00_002772c0__game
#define func_00200248 game_FUN_001ffa10
#define func_00200198 game_FUN_001ff960
/* draw_health_hud_panel (rac1/host/hud_panels.c). */
#define func_L00_0023A1A0 game_FUN_L00_00239810
#define func_L00_0023A1A0__game game_FUN_L00_00239810__game
#define func_00200468 game_FUN_001ffc30
#define func_00200468__game game_FUN_001ffc30__game
#define func_00200650 game_FUN_001ffe18
#define func_00200650__game game_FUN_001ffe18__game
#define func_002008B8 game_FUN_00200080
#define func_002008B8__game game_FUN_00200080__game
#define func_00200A90 game_FUN_00200258
#define func_00200A90__game game_FUN_00200258__game
#define func_00200CA0 game_FUN_00200468
#define func_00200CA0__game game_FUN_00200468__game
#define func_00200E38 game_FUN_00200600
#define func_00200E38__game game_FUN_00200600__game
#define func_00201190 game_FUN_00200958
#define func_00201190__game game_FUN_00200958__game
#define func_00201AF0 game_FUN_002012b8
#define func_00201AF0__game game_FUN_002012b8__game
#define func_00204340 game_FUN_00203b08
#define func_00205270 game_FUN_00204a40
#define func_00205270__game game_FUN_00204a40__game
#define func_00205C08 game_FUN_002053d8
#define func_00205C08__game game_FUN_002053d8__game
#define func_00209BB8 game_FUN_00209168
#define func_00209BB8__game game_FUN_00209168__game
#define func_00209DC0 game_FUN_00209370
#define func_00209DC0__hooked game_FUN_00209370__hooked
#define func_0020C268 func_0020B418
#define func_0020C468 game_FUN_0020b618
#define func_0020D678 game_FUN_0020c828
#define func_0020DD48 game_FUN_0020cef8
#define func_0020EEE8 game_FUN_0020e098
#define func_0020FC38 game_FUN_0020ede8
#define func_00211808 game_FUN_002109b8
#define func_00212258 game_FUN_00211408
#define func_00212508 game_FUN_002116b8
#define func_00212578 game_FUN_00211728
#define func_00212658 game_FUN_00211808
#define func_00214F78 game_FUN_00214128
#define func_002167C0 game_FUN_00215970
#define func_00218B10 game_FUN_00217c18
#define func_00224C30 game_FUN_002239e0
#define func_00224C30__game game_FUN_002239e0__game
#define func_00228A58 game_FUN_00227740
#define func_00228D20 game_FUN_00227a08
#define func_00229098 game_FUN_00227d80
#define func_002291E8 game_FUN_00227ed0
#define func_00229838 game_FUN_00228520
#define func_002298B0 game_FUN_00228598
#define func_00229D48 game_FUN_00228a30
#define func_00229F00 game_FUN_00228be8
#define func_0022B648 game_FUN_0022a330
#define func_0022B8F8 game_FUN_0022a5e0
#define func_0022C9A8 game_FUN_0022b690
#define func_0022C9A8__game game_FUN_0022b690__game
#define func_0022CA00 game_FUN_0022b6e8
#define func_0022CC40 game_FUN_0022b928
#define func_0022CEB8 game_FUN_0022bba0
#define func_0022D2AC game_FUN_0022bf94
#define func_0022D3F8 game_FUN_0022c0e0
#define func_0022D520 game_FUN_0022c208
#define func_0022D7E0 game_FUN_0022c4c8
#define func_0022EAB0 game_FUN_0022d798
#define func_0022ED80 game_FUN_0022da68
#define func_0022F4A0 game_request_space_load
#define func_00230A90 game_FUN_0022f778
#define func_00230A90__game game_FUN_0022f778__game
#define func_00234620 game_FUN_00233308
#define func_002347F0 game_FUN_002334d8
#define func_002348E8 game_FUN_002335d0
#define func_002348E8__game game_FUN_002335d0__game
#define func_00234948 game_FUN_00233630
#define func_00234948__game game_FUN_00233630__game
#define func_002349B8 game_FUN_002336a0
#define func_00234AC8 game_FUN_002337b0
#define func_00235118 func_00233E00
#define func_002352C8 game_FUN_00233fb0
#define func_00235EF0 game_FUN_00234bd8
#define func_00236060 game_FUN_00234d48
#define func_002362B0 game_FUN_00234f98
#define func_00236A98 game_FUN_00235780
#define func_00236F00 game_FUN_00235be8
#define func_002383D8 game_FUN_002370c0
#define func_00238688 game_FUN_00237370
#define func_0023B670 game_FUN_0023a3b8
#define func_L00_001EBD58 func_L00_001EB9D8
#define func_L00_001EFFF0 func_L00_001EFC70
#define func_L00_001F10E0 game_FUN_L00_001f0d60
#define func_L00_001F1D20 game_FUN_L00_001f19a0
#define func_L00_001F2BE8 game_FUN_L00_001f2868
#define func_L00_001F34F0 game_FUN_L00_001f3170
#define func_L00_001FD1D8__game func_L00_001FD228__game
#define func_L00_001FE688 func_L00_001FE6D8
#define func_L00_001FEE50 func_L00_001FEEA0
#define func_L00_001FEE98 func_L00_001FEEE8
#define func_L00_001FEEC0 func_L00_001FEF10
#define func_L00_001FEEF8 func_L00_001FEF48
#define func_L00_001FEF08 func_L00_001FEF58
#define func_L00_00200290 game_FUN_001fa728
#define func_L00_00200290__game game_FUN_001fa728__game
#define func_L00_00201300 func_L00_00201350
#define func_L00_00209940 game_FUN_L00_002092c8
#define func_L00_002110C0 game_FUN_L00_00210a08
#define func_L00_002110C0__game game_FUN_L00_00210a08__game
#define func_L00_00222B80 game_FUN_L00_002223f8
#define func_L00_00222B80__hooked game_FUN_L00_002223f8__hooked
#define func_L00_0024F054 func_L00_0024E01C
#define func_L00_00250928 game_FUN_L00_0024f8f0
#define func_L00_002514B8 game_FUN_0020d580
#define func_L00_00251E30 game_FUN_L00_00250df8
#define func_L00_00252D20 func_L00_00251CE8
#define func_L00_00254218 game_FUN_0020fa90
#define func_L00_0025BA50 game_FUN_L00_0025a9f8
#define func_L00_0025BA50__game game_FUN_L00_0025a9f8__game
#define func_L00_0025D3C0 func_L00_0025C368
#define func_L00_00267080 func_L00_00266238
#define func_L00_002864E0 game_FUN_L00_00285208
#define func_L00_00286598 func_L00_002852C0
#define func_L00_0028D958 func_L00_0028C680
#define func_L00_002963D8 func_L00_00295100
#define func_L00_002A2020 func_L00_002A0D90
#define func_L00_002A2080 func_L00_002A0DF0
#define func_L00_002A20E0 func_L00_002A0E50
#define func_L00_002A2148 func_L00_002A0EB8
#define func_L00_002A21A8 game_FUN_L00_002a0f18
#define func_L00_002A21A8__game game_FUN_L00_002a0f18__game
#define func_L00_002A2258 game_FUN_L00_002a0fc8
#define func_L00_002A2258__game game_FUN_L00_002a0fc8__game
#define func_L00_002A6070 game_FUN_L00_002a4de0
#define func_L00_002AE110 game_FUN_L00_002ace70
#define func_L00_002AE278 game_FUN_L00_002acfd8
#define func_L00_002AE278__game game_FUN_L00_002acfd8__game
#define func_L00_002CC3C0 game_FUN_L00_002caf70
#define func_L00_002CC3C0__game game_FUN_L00_002caf70__game
#define func_L00_002D83D8 game_FUN_L00_002d6f28
#define func_L00_002D83D8__hooked game_FUN_L00_002d6f28__hooked
#define func_L00_002D9EA0 game_FUN_L00_002d89f0
#define func_L00_002D9EA0__hooked game_FUN_L00_002d89f0__hooked
#define func_L01_00231960 game_FUN_L01_00231348
#define func_L01_00231960__game game_FUN_L01_00231348__game
#define func_L01_0023D688 game_FUN_L01_0023cf98
#define func_L01_0023D688__hooked game_FUN_L01_0023cf98__hooked
#define func_L02_0020A690 func_L02_0020A390
#define func_L02_0022BE40 game_FUN_L02_0022b728
#define func_L02_0022BE40__hooked game_FUN_L02_0022b728__hooked
#define func_L02_00250720 game_FUN_L02_0024f748
#define func_L02_00250720__game game_FUN_L02_0024f748__game
#define func_L03_00216D38 game_FUN_L03_00216648
#define func_L03_00216D38__hooked game_FUN_L03_00216648__hooked
#define func_L03_00292AC0 game_FUN_L03_00291918
#define func_L03_0029ED60 game_FUN_L03_0029dba8
#define func_L03_0029ED60__hooked game_FUN_L03_0029dba8__hooked
#define func_L03_002DDD58 func_L03_002DC990
#define func_L05_0024D680 game_FUN_L05_0024cee8
#define func_L05_0024D680__hooked game_FUN_L05_0024cee8__hooked
#define func_L05_0030DED8 game_FUN_L05_0030ca80
#define func_L05_0030DED8__hooked game_FUN_L05_0030ca80__hooked
#define func_L06_00235E08 game_FUN_L06_002356a0
#define func_L06_00235E08__hooked game_FUN_L06_002356a0__hooked
#define func_L07_002F9418 func_L07_002F8038
#define func_L07_0030D8E8 game_FUN_L07_0030c508
#define func_L07_0030D8E8__hooked game_FUN_L07_0030c508__hooked
#define func_L07_0030E800 func_L07_0030D420
#define func_L08_00231228 game_FUN_L08_00230b38
#define func_L08_00231228__hooked game_FUN_L08_00230b38__hooked
#define func_L08_002DB448 func_L08_002DA0D0
#define func_L11_0024E240 game_FUN_L11_0024db50
#define func_L11_0024E240__hooked game_FUN_L11_0024db50__hooked
#define func_L11_0030F4F8 game_FUN_L11_0030e088
#define func_L11_0030F4F8__hooked game_FUN_L11_0030e088__hooked
#define func_L11_00313218 game_FUN_L11_00311d50
#define func_L11_00313218__game game_FUN_L11_00311d50__game
#define func_001FBAB8 game_FUN_001fb8f0
#define func_001FBAB8__game game_FUN_001fb8f0__game
#define func_002014B8 game_FUN_00200c80
#define func_002014B8__game game_FUN_00200c80__game
#define func_L00_0023C058 game_FUN_L00_0023b6c0
#define func_L00_0023C058__game game_FUN_L00_0023b6c0__game
#define func_L00_0023C458 game_FUN_L00_0023bac0
#define func_L00_0023C458__game game_FUN_L00_0023bac0__game
#define func_L02_0020BF88 game_FUN_L02_0020bc88
#define func_L02_0020BF88__game game_FUN_L02_0020bc88__game
#define func_L11_00311F98 game_FUN_L11_00310ad0
#define func_L11_00311F98__game game_FUN_L11_00310ad0__game
#define func_L11_003121C0 game_FUN_L11_00310cf8
#define func_L11_003121C0__game game_FUN_L11_00310cf8__game
#define func_L13_002B8FC0 game_FUN_L13_002b7d50
#define func_L13_002B8FC0__game game_FUN_L13_002b7d50__game
#define func_L17_002EBF08 game_FUN_L17_002ea418
#define func_L17_002EBF08__game game_FUN_L17_002ea418__game
#define func_L17_002ED498 game_FUN_L17_002eb9a8
#define func_L17_002ED498__game game_FUN_L17_002eb9a8__game
#define func_L12_002407C0 game_FUN_L12_002400d0
#define func_L12_002407C0__hooked game_FUN_L12_002400d0__hooked
#define func_L12_002C0310 game_FUN_L12_002bf140
#define func_L12_002C0310__hooked game_FUN_L12_002bf140__hooked
#define func_L13_0030B340 game_FUN_L13_00309e88
#define func_L13_0030B340__hooked game_FUN_L13_00309e88__hooked
#define func_L10_002DB688 game_FUN_L10_002da2c8
#define func_L10_002DB688__hooked game_FUN_L10_002da2c8__hooked
#define func_L14_0020CAE0 func_L14_0020C760
#define func_L14_002306C8 game_FUN_L14_0022ff58
#define func_L14_002306C8__hooked game_FUN_L14_0022ff58__hooked
#define func_L14_003047D8 func_L14_00303350
#define func_L15_00217348 game_FUN_L15_00216c38
#define func_L15_00217348__hooked game_FUN_L15_00216c38__hooked
#define func_L16_0021EA88 game_FUN_L16_0021e398
#define func_L16_0021EA88__hooked game_FUN_L16_0021e398__hooked
#define func_L17_0021ED38 game_FUN_L17_0021e530
#define func_L17_0021ED38__hooked game_FUN_L17_0021e530__hooked
#define func_L18_002284E0 game_FUN_L18_00227dd0
#define func_L18_002284E0__hooked game_FUN_L18_00227dd0__hooked
#define func_L18_00282F48 game_FUN_L18_00281fa8
#define func_L18_002FC168 func_L18_002FAD08

/* Addresses: games/rac1's, this version's (RAC1_LADDR: in level NN's program). */
#define RAC1_ADDR(a) RAC1_ADDR_##a
#define RAC1_LADDR(n, a) RAC1_ADDR_L##n##_##a
#define RAC1_ADDR_0x0013CA40u 0x0013C940u
#define RAC1_ADDR_0x0013D010u 0x0013CF10u
#define RAC1_ADDR_0x0013D490u 0x0013D388u
#define RAC1_ADDR_0x0013D510u 0x0013D408u
#define RAC1_ADDR_0x0013D5C8u 0x0013D4C0u
#define RAC1_ADDR_0x0013E150u 0x0013E050u
#define RAC1_ADDR_0x0013E15Au 0x0013E05Au
#define RAC1_ADDR_0x0013E600u 0x0013E500u
#define RAC1_ADDR_0x0013E604u 0x0013E504u
#define RAC1_ADDR_0x0013E610u 0x0013E510u
#define RAC1_ADDR_0x0013E614u 0x0013E514u
#define RAC1_ADDR_0x0013E620u 0x0013E520u
#define RAC1_ADDR_0x0013E650u 0x0013E550u
#define RAC1_ADDR_0x0013F450u 0x0013F350u
#define RAC1_ADDR_0x0014C150u 0x0014C050u
#define RAC1_ADDR_0x001517D0u 0x001516D0u
#define RAC1_ADDR_0x0015EDA0u 0x0015ECA0u
#define RAC1_ADDR_0x0015EEA0u 0x0015EDA0u
#define RAC1_ADDR_0x0015EDA8u 0x0015ECA8u
#define RAC1_ADDR_0x0015EDB0u 0x0015ECB0u
#define RAC1_ADDR_0x0015EDC0u 0x0015ECC0u
#define RAC1_ADDR_0x0015EE60u 0x0015ED60u /* gp-0x7EA0, as PAL's; not checked against the US code */
#define RAC1_ADDR_0x0015EE64u 0x0015ED64u /* gp-0x7E9C, as PAL's; not checked against the US code */
#define RAC1_ADDR_0x0015EE68u 0x0015ED68u /* gp-0x7E98, as PAL's; not checked against the US code */
#define RAC1_ADDR_0x0015EE6Cu 0x0015ED6Cu /* gp-0x7E94, as PAL's; not checked against the US code */
#define RAC1_ADDR_0x0015EE70u 0x0015ED70u /* gp-0x7E90, as PAL's; not checked against the US code */
#define RAC1_ADDR_0x0015EE80u 0x0015ED80u
#define RAC1_ADDR_0x0015EE84u 0x0015ED84u
#define RAC1_ADDR_0x0015EE98u 0x0015ED98u
#define RAC1_ADDR_0x0015EF4Au 0x0015EE4Au
#define RAC1_ADDR_0x0015EFD0u 0x0015EED0u
#define RAC1_ADDR_0x0015F000u 0x0015EF00u
#define RAC1_ADDR_0x0015F450u 0x0015F350u
#define RAC1_ADDR_0x0015F558u 0x0015F458u
#define RAC1_ADDR_0x0015F564u 0x0015F464u
#define RAC1_ADDR_0x0015F568u 0x0015F468u
#define RAC1_ADDR_0x0015F56Cu 0x0015F46Cu
#define RAC1_ADDR_0x0015F570u 0x0015F470u
#define RAC1_ADDR_0x0015F574u 0x0015F474u
#define RAC1_ADDR_0x0015F6E8u 0x0015F604u
#define RAC1_ADDR_0x0015F6FCu 0x0015F618u
#define RAC1_ADDR_0x00160018u 0x0015FF18u
#define RAC1_ADDR_0x00160030u 0x0015FF30u /* hand/functional/FUN_001e9b10.c reads it there */
#define RAC1_ADDR_0x00160048u 0x0015FF48u
#define RAC1_ADDR_0x0016004Cu 0x0015FF4Cu
#define RAC1_ADDR_0x00160050u 0x0015FF50u
#define RAC1_ADDR_0x0016044Cu 0x0016034Cu
#define RAC1_ADDR_0x001604CCu 0x001603CCu
#define RAC1_ADDR_0x0016055Cu 0x0016045Cu
#define RAC1_ADDR_0x00160FE0u 0x00160EE0u
#define RAC1_ADDR_0x00161000u 0x00160F00u
#define RAC1_ADDR_0x00166D00u 0x00166C00u
#define RAC1_ADDR_0x00187040u 0x00186F40u
#define RAC1_ADDR_0x00187180u 0x00187080u
#define RAC1_ADDR_0x00187390u 0x00187290u
#define RAC1_ADDR_0x00187394u 0x00187294u
#define RAC1_ADDR_0x0018A3D0u 0x0018A2D0u
#define RAC1_ADDR_0x0018CE00u 0x0018CD00u
#define RAC1_ADDR_0x0018D140u 0x0018D040u
#define RAC1_ADDR_0x0018E040u 0x0018DF40u
#define RAC1_ADDR_0x0018E140u 0x0018E040u
#define RAC1_ADDR_0x0018E240u 0x0018E140u
#define RAC1_ADDR_0x0018E340u 0x0018E240u
#define RAC1_ADDR_0x0018DC40u 0x0018DB40u
#define RAC1_ADDR_0x0018DD40u 0x0018DC40u
#define RAC1_ADDR_0x0018DE40u 0x0018DD40u
#define RAC1_ADDR_0x0018DF40u 0x0018DE40u
#define RAC1_ADDR_0x00193400u 0x00193300u
#define RAC1_ADDR_0x001940C0u 0x00193FC0u /* the NTSC decomp's occl_visibility */
#define RAC1_ADDR_0x001941C0u 0x001940C0u
#define RAC1_ADDR_0x00194200u 0x00194100u
#define RAC1_ADDR_0x001984C0u 0x001983C0u
#define RAC1_ADDR_0x00199C60u 0x00199B60u
#define RAC1_ADDR_0x0019A4E8u 0x0019A3E8u
#define RAC1_ADDR_0x0019BEC0u 0x0019BDC0u
#define RAC1_ADDR_0x001AAF40u 0x001AABC0u
/* The figures' gloves (figure_items.c): PAL find_or_allocate_id_slot func_0020DA68 is FUN_0020cc18
 * here (the NTSC decomp's gameplay/animation/blend_moby_animation), and the blend slots' owners,
 * PAL moby_render_slots D_001B2F40, are 0x001B2BC0. */
#define func_0020DA68 game_FUN_0020cc18
#define func_L00_0026C0D0 game_FUN_L00_0026b230
#define func_L00_0026E438 game_FUN_L00_0026d598
#define func_L00_002AB170 game_FUN_L00_002a9ed0
#define func_L00_002AB2A8 game_FUN_L00_002aa008
#define func_L00_002AB2A8__game game_FUN_L00_002aa008__game
#define func_L00_002B0F58 game_FUN_L00_002afc70
#define func_L00_002B0F58__game game_FUN_L00_002afc70__game
#define func_L00_002B6FF0 game_FUN_L00_002b5d00
#define func_L00_002C48C8 game_FUN_L00_002c35c0
#define func_L00_002C4B90 game_FUN_L00_002c3888
#define func_L00_002C4B90__game game_FUN_L00_002c3888__game
#define func_L00_002C9578 game_FUN_L00_002c8218
#define func_L00_002C96D0 game_FUN_L00_002c82f0
#define func_L00_002C96D0__game game_FUN_L00_002c82f0__game
#define func_L00_002CE390 game_FUN_L00_002ccee0
#define func_L00_002CE390__game game_FUN_L00_002ccee0__game
#define RAC1_ADDR_0x001B2F40u 0x001B2BC0u
#define RAC1_ADDR_0x001B3E40u 0x001B3AC0u
#define RAC1_ADDR_0x001B7A60u 0x001B76E0u
#define RAC1_ADDR_0x001CBE40u 0x001CBAC0u
#define RAC1_ADDR_0x001CE720u 0x001CE3A0u
#define RAC1_ADDR_0x001D4B9Cu 0x001D481Cu
#define RAC1_ADDR_0x001D4BE8u 0x001D4868u
#define RAC1_ADDR_0x001D4CC0u 0x001D4940u
#define RAC1_ADDR_0x001D4D48u 0x001D49C8u
#define RAC1_ADDR_0x001D4DE8u 0x001D4A68u
#define RAC1_ADDR_0x001D4E38u 0x001D4AB8u
#define RAC1_ADDR_0x001D4F18u 0x001D4B98u
#define RAC1_ADDR_0x001D4F40u 0x001D4BC0u
#define RAC1_ADDR_0x001D5F70u 0x001D5BF0u
#define RAC1_ADDR_0x001D82C0u 0x001D7F30u
#define RAC1_ADDR_0x001D83C0u 0x001D8030u
#define RAC1_ADDR_0x001D8440u 0x001D80B0u
#define RAC1_ADDR_0x001D9040u 0x001D8CB0u
#define RAC1_ADDR_0x001D9640u 0x001D92B0u
#define RAC1_ADDR_0x001D9A70u 0x001D96E0u
#define RAC1_ADDR_0x001DF3D0u 0x001DF050u
/* The large font's texture for an added planet's flight caption (flight_pictures.c):
 * level_texture_payload_address and effect_texture_definitions. */
#define RAC1_ADDR_0x0015F560u 0x0015F460u
#define RAC1_ADDR_0x0018D540u 0x0018D440u
#define RAC1_ADDR_0x001DF770u 0x001DF3F0u
#define RAC1_ADDR_0x001E8F80u 0x001E8C00u
#define RAC1_ADDR_0x001E9E70u 0x001E9AB8u
#define RAC1_ADDR_0x001F3D78u 0x001F39D0u
#define RAC1_ADDR_L00_0x0015F6A8u 0x0015F5C4u
#define RAC1_ADDR_L00_0x0015F6F8u 0x0015F618u
#define RAC1_ADDR_L00_0x00160098u 0x0015FFD8u
#define RAC1_ADDR_L00_0x0016022Cu 0x0016016Cu
#define RAC1_ADDR_L00_0x00160234u 0x00160174u
#define RAC1_ADDR_L00_0x00173F40u 0x00173E40u
#define RAC1_ADDR_L00_0x00178000u 0x00177F00u
#define RAC1_ADDR_L00_0x00179BC0u 0x00179AC0u
#define RAC1_ADDR_L00_0x0017A6C0u 0x0017A5C0u
#define RAC1_ADDR_L00_0x00178200u 0x00178100u
#define RAC1_ADDR_L00_0x0019BB60u 0x0019B7E0u
#define RAC1_ADDR_L00_0x001B1C00u 0x001B1880u
#define RAC1_ADDR_L00_0x001BB610u 0x001BB280u
#define RAC1_ADDR_L00_0x001C2840u 0x001C24C0u
#define RAC1_ADDR_L00_0x001C2870u 0x001C24F0u
#define RAC1_ADDR_L00_0x001C3280u 0x001C2F00u
#define RAC1_ADDR_L00_0x001E7F90u 0x001E7C10u
#define RAC1_ADDR_L00_0x002618D8u 0x00260860u /* GiveItem */
#define RAC1_ADDR_L03_0x001DC460u 0x001DC1A0u
#define RAC1_ADDR_L07_0x001D36C0u 0x001D3400u
#define RAC1_ADDR_L07_0x00208820u 0x00208560u
#define RAC1_ADDR_L08_0x001D7320u 0x001D7060u
#define RAC1_ADDR_L14_0x001E9FA0u 0x001E9C60u
#define RAC1_ADDR_L18_0x001DFED0u 0x001DFC10u
#define RAC1_ADDR_0x00160020u 0x0015FF20u
/* Pokitaru's ocean and Fleet's pools (rac1/host/water_surfaces.c): the level chain's cursor. */
#define RAC1_ADDR_L11_0x00161240u 0x001611C0u
#define RAC1_ADDR_L17_0x00161240u 0x001611C0u
#define func_L17_002F1FE0 game_FUN_L17_002f04d0
#define func_L17_002F1FE0__game game_FUN_L17_002f04d0__game
#define func_L17_002F2458 game_FUN_L17_002f0948
#define func_L17_002F2458__game game_FUN_L17_002f0948__game
#define func_L17_002F2BD8 game_FUN_L17_002f10c8
#define func_L17_002F2BD8__game game_FUN_L17_002f10c8__game
#define func_L00_001FDE48 game_FUN_L00_001fde98
#define func_L00_001FDE48__game game_FUN_L00_001fde98__game
#define func_L11_0030BCD8 game_FUN_L11_0030a908
#define func_L11_0030BCD8__game game_FUN_L11_0030a908__game

/* The world strips (rac1/host/strips.c). */
#define func_L01_0021F9C8 game_FUN_L01_0021fa98
#define func_L01_0021F9C8__game game_FUN_L01_0021fa98__game
#define func_L01_00263338 game_FUN_L01_00262388
#define func_L01_00263338__game game_FUN_L01_00262388__game
#define func_L06_00216B38 game_FUN_L06_00216b88
#define func_L06_00216B38__game game_FUN_L06_00216b88__game
#define func_001F7868 game_FUN_001f76a0
#define func_001F7868__game game_FUN_001f76a0__game
#define func_L02_002A52D0 game_FUN_L02_002a40f0
#define func_L02_002A52D0__game game_FUN_L02_002a40f0__game
#define func_L02_002A58C0 game_FUN_L02_002a46e0
#define func_L02_002A58C0__game game_FUN_L02_002a46e0__game
#define func_L01_002BA380 game_FUN_L01_002b91c8
#define func_L01_002BA380__game game_FUN_L01_002b91c8__game
#define func_L09_0021E770 game_FUN_L09_0021e8c0
#define func_L09_0021E770__game game_FUN_L09_0021e8c0__game
#define func_L09_002C2B08 game_FUN_L09_002c1978
#define func_L09_002C2B08__game game_FUN_L09_002c1978__game

/* Novalis's water (rac1/host/novalis_water.c). */
#define RAC1_ADDR_L01_0x00161240u 0x001611C0u
#define RAC1_ADDR_L01_0x001E3780u 0x001E34C0u
#define RAC1_ADDR_L01_0x001E32A0u 0x001E2FC0u
#define RAC1_ADDR_L01_0x001E3660u 0x001E3380u
#define RAC1_ADDR_L01_0x001FBF40u 0x001FBC80u
#define RAC1_ADDR_L01_0x00203040u 0x00202D80u
#define func_L01_002FE498 game_FUN_L01_002fd0c0
#define func_L01_002FE498__game game_FUN_L01_002fd0c0__game
#define func_L01_002F74D0 game_FUN_L01_002f60f8
#define func_L01_002F74D0__game game_FUN_L01_002f60f8__game
#define func_L01_002F7528 game_FUN_L01_002f6150
#define func_L01_002F7528__game game_FUN_L01_002f6150__game
#define func_L01_002FFF00 game_FUN_L01_002feb28
#define func_L01_002FFF00__game game_FUN_L01_002feb28__game
#define func_L01_002B9198 game_FUN_L01_002b7fe0
#define func_L01_002B9198__game game_FUN_L01_002b7fe0__game
#define func_L00_002A5158 game_FUN_L00_002a3ec8
#define func_L00_002A5158__game game_FUN_L00_002a3ec8__game
#define func_L01_0030AFD0 game_FUN_L01_00309bf8
#define func_L01_0030AFD0__game game_FUN_L01_00309bf8__game
#define func_L01_002635C8 game_FUN_L01_00262618
#define func_L01_002635C8__game game_FUN_L01_00262618__game

/* The ship computer's destinations (rac1/host/destinations.c). */
#define RAC1_ADDR_0x001602E0u 0x001601E0u
#define RAC1_ADDR_0x0013D618u 0x0013D510u
#define RAC1_ADDR_0x001DE0C0u 0x001DDD40u
#define RAC1_ADDR_0x0013CC04u 0x0013CB04u
#define func_0021BB90 game_FUN_0021abf8
#define func_0021BB90__game game_FUN_0021abf8__game
#define func_00222848 game_FUN_00221800
#define func_00222848__game game_FUN_00221800__game
#define func_L00_00290030 game_FUN_L00_0028ed58
#define func_L00_00290030__game game_FUN_L00_0028ed58__game

/* Reward presentation: release-checked names and regional decomp counterparts. */
#define RAC1_ADDR_0x0014BFC0u 0x0014BEC0u
#define RAC1_ADDR_L00_0x0015F4FCu 0x0015F3FCu
#define RAC1_ADDR_L00_0x001611B0u 0x001610F0u
#define RAC1_ADDR_L00_0x00161280u 0x001611C0u
#define RAC1_ADDR_L00_0x001CA320u 0x001CA020u
#define RAC1_ADDR_L00_0x001CA7C0u 0x001CA4C0u
#define RAC1_ADDR_L01_0x0015F504u 0x0015F404u
#define RAC1_ADDR_L01_0x00309078u 0x00307CA0u
#define func_0020BFC8 game_FUN_0020b178
#define func_L00_0029A300 game_FUN_L00_00298f90
#define func_L00_0029A300__game game_FUN_L00_00298f90__game
#define func_L00_0029A7D0 game_FUN_L00_00299460
#define func_L00_0029BA20 game_FUN_L00_0029a6b0
#define func_L00_0029C070 game_FUN_L00_0029ad08
#define func_L01_00309078__game game_FUN_L01_00307ca0__game

/* The recorder panels' wrappers and the data they read (render_panel.c, screen_fade.c, screen_copy.c). */
#define RAC1_ADDR_0x0015F538u 0x0015F438u
#define func_001FB498 game_FUN_001fb2d0
#define func_001FB498__game game_FUN_001fb2d0__game
#define func_001FB530 game_FUN_001fb368
#define func_001FB530__game game_FUN_001fb368__game
#define func_00232A00 game_FUN_002316e8
#define func_00232A00__game game_FUN_002316e8__game
#define func_001FB908 game_FUN_001fb740
#define func_001FB908__game game_FUN_001fb740__game
#define func_001FB608 game_FUN_001fb440
#define func_001FB608__game game_FUN_001fb440__game
#define func_001FB848 game_FUN_001fb680
#define func_001FB848__game game_FUN_001fb680__game
#define func_001FB8A8 game_FUN_001fb6e0
/* The menus' boxes, the scaled text and the turned sprites (ui_rects.c). */
#define func_00201640 game_FUN_00200e08
#define func_00201640__game game_FUN_00200e08__game
#define func_002017C8 game_FUN_00200f90
#define func_002017C8__game game_FUN_00200f90__game
#define func_001F5650 game_FUN_001f52a0
#define func_001F5650__game game_FUN_001f52a0__game
#define func_001F5988 game_FUN_001f55d8
#define func_001F5988__game game_FUN_001f55d8__game
#define func_001F5BB8 game_FUN_001f5808
#define func_001F5BB8__game game_FUN_001f5808__game
#define func_001F5E60 game_FUN_001f5ab0
#define func_001F5E60__game game_FUN_001f5ab0__game
#define func_001F9478 game_FUN_001f92b0
#define func_001F9478__game game_FUN_001f92b0__game
#define func_00234C98 game_FUN_00233980
#define func_00234C98__game game_FUN_00233980__game
/* The routines that set how things are drawn (draw_settings.c). */
#define func_001FB598 game_FUN_001fb3d0
#define func_001FB598__game game_FUN_001fb3d0__game
#define func_001F3C10 game_FUN_001f3868
#define func_001F3C10__game game_FUN_001f3868__game
#define func_00234B48 game_FUN_00233830
#define func_00234B48__game game_FUN_00233830__game
#define func_00234D58 game_FUN_00233a40
#define func_00234D58__game game_FUN_00233a40__game
#define func_00234EE0 game_FUN_00233bc8
#define func_00234EE0__game game_FUN_00233bc8__game
#define func_00234F40 game_FUN_00233c28
#define func_00234F40__game game_FUN_00233c28__game
#define func_00234FA8 game_FUN_00233c90
#define func_00234FA8__game game_FUN_00233c90__game

#endif /* OPENRAC_RAC1_VERSION_H */
