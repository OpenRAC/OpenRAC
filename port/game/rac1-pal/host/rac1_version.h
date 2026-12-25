/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank (PAL, SCES-50916): the names and addresses of the shared host C
 * (port/game/rac1/host, rac1.h) in this version. The shared C is written with games/rac1's names
 * and addresses, which are this version's own: nothing is renamed.
 */
#ifndef OPENRAC_RAC1_VERSION_H
#define OPENRAC_RAC1_VERSION_H

/* The capsule query's last argument, as this version's C declares it (host/collision.c). */
#define RAC1_COLL_CAPSULE_IGNORE gaddr

#define RAC1_ADDR(a) a
#define RAC1_LADDR(n, a) a

/* Level vtbl records carry moby update functions; the executable's vtbl is an empty sentinel. */
/* print_moby_class_sizes is wrapped for the imported moby classes (rac1/host/foreign_class.c). */
#define RAC1_FOREIGN_CLASSES 1
#define RAC1_MOBY_VTBL(level) rac1_moby_vtbl_address(level)

static inline unsigned rac1_moby_vtbl_address(int level) {
    static const unsigned addresses[] = {
        0x001EA680u, 0x0020BE00u, 0x001FB280u, 0x001E3B80u, 0x001DCC00u, 0x00219000u, 0x00201F00u,
        0x00212000u, 0x001FCC00u, 0x00209600u, 0x001DD900u, 0x0021BC00u, 0x0020CE80u, 0x001F5B80u,
        0x001FD600u, 0x001E3980u, 0x001E8C00u, 0x001E7400u, 0x001F3000u,
    };
    return level >= 0 && (unsigned)level < sizeof(addresses) / sizeof(addresses[0])
               ? addresses[level]
               : 0;
}

/* gHeroPos (D_0013F4D0), for crash reports (boot.c); a version without it reports no position. */
#define RAC1_HERO_POS 0x0013F4D0u

/* The game's folder on the memory card (memcard_get_name's, "BA****-*****RATCHET" with the disc's
 * region and serial), where its save files are (play.c, the mods' saves). */
#define RAC1_SAVE_FOLDER "BESCES-50916RATCHET"

/* Where libmc (func_001236F0..func_00124528, the port's lib/mc.c) keeps the state of a command, for
 * the port's library to keep it there too (boot.c, openrac_game_mc_state): D_00132EA8 the command that
 * runs (0: none; sceMcSync func_00123F30 returns -1 then, else hands it out and clears it once the
 * IOP has answered), D_0015B0C0 the library's RPC receive buffer, whose first word is the command's
 * result that sceMcSync hands out. A version without them keeps lib/mc.c's own. */
#define RAC1_MC_COMMAND 0x00132EA8u
#define RAC1_MC_RESULT 0x0015B0C0u

/* The game's memory card record (memory_card_state) and its words play.c reads: which card is in
 * use, the card's header mismatches, whether saving is on, the operation running and the one
 * waiting. The card's save number is at +0x14 on every disc. */
#define RAC1_CARD_STATE 0x0013D390u
#define RAC1_CARD_ERRORS 0xB4
#define RAC1_CARD_ACTIVE 0xC8
#define RAC1_CARD_OPERATION 0xDC
#define RAC1_CARD_PENDING 0xE4
#define RAC1_CARD_PENDING_CARD 0xE8
#define RAC1_CARD_SAVING 0xFC

/* What this version leaves out of the shared C (rac1.h, RAC1_OMIT), and why. */
/* The pause menu mobys' update at 0x0023B578: the decompilation has C for it (func_0023B578) since the
 * remnant in front of it was split off. */
#define RAC1_OMIT_game_D_0023B578 1
/* shrub_class_init: the decompilation's candidate (nonmatching/functional,
 * register_shrub_render_class) is the function, the GS texture registers of the
 * class's packets included. */
#define RAC1_OMIT_func_00204340 1
/* The executable's sky tile cull (sky_bsphere_check, SkyBsphereCheck's twin): its candidate is the function. */
#define RAC1_OMIT_func_0022D7E0 1

/* Where this version's decompilation declares a function otherwise: the type in its prototypes. */
/* ParseBin's result, the loaded level's entry. */
#define RAC1_TYPE_func_0012DA38_result gaddr
/* DrawTexturedQuad's colour and TEX0. */
#define RAC1_TYPE_func_001F5800_u64 unsigned long long
/* The boxes' colour, the box's depth, and the quad's colour and TEX0 (ui_rects.c). */
#define RAC1_TYPE_func_00201640_rgba long long
#define RAC1_TYPE_func_002014B8_rgba long long
#define RAC1_TYPE_func_002017C8_rgba long long
#define RAC1_TYPE_func_00234B48_data gaddr
#define RAC1_TYPE_func_002017C8_z int
#define RAC1_TYPE_func_001F5988_u64 unsigned long long
/* The text lookup's result, a string's address. */
#define RAC1_TYPE_func_001FE540_result gaddr
/* The sprite's TEX0 (func_00200CA0). */
#define RAC1_TYPE_func_00200CA0_tex0 long long
/* UpdateWorldObjectAnimation's parameter (scene_actors.c): the chunk's slot, which it does not read. */
#define RAC1_TYPE_func_00204FC0_params gaddr chunk __attribute__((unused))
#define RAC1_TYPE_novalis_draw_params gaddr moby
#define RAC1_TYPE_novalis_draw_args moby
/* draw_level09_scrolling_textured_strips' parameters (strips.c), whose order the releases differ in. */
#define RAC1_TYPE_gaspar_strips_params                                                             \
    gaddr list, float fraction, int count, long long first, long long second
#define RAC1_TYPE_gaspar_strips_args list, fraction, count, first, second
/* memcard_RestoreGame's save, read through its address (options.c). */
#define RAC1_TYPE_func_00209CE8_save int

/* Where UpdateWorldObjectAnimation keeps the model record's word at +8 in the transfer state
 * D_0018CC20 (scene_actors.c). */
#define RAC1_TRANSFER_PAD08 0x46

#endif /* OPENRAC_RAC1_VERSION_H */
