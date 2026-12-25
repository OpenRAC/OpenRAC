/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: the game's own renderers and the loaders that prepare their data, which the
 * native port does not run. In the retail program they are hand-written assembly (or not decompiled
 * yet) that turns level data into VU1 and GS packets; the port draws the same things with its own
 * renderers (port/polaris, game/common/frontend.cpp) from the extracted level, so here they do
 * nothing. Each is where a native renderer takes over.
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "moby_view.h"
#include "particle_ids.h"
#include "rac1.h"

/* a quad renderer */
void func_001F8B6C(void) {}

/* a quad renderer */
void func_001F91B8(void) {}

#if !RAC1_OMIT(func_00204340)
/*
 * shrub_class_init: registers a shrub class (a0) under its class number (a4) and slot. What the
 * level loader reads afterwards is kept: the slot tables (class number to slot, slot to class
 * number and to class), the class's draw distance, its offsets made pointers, and its 16-byte block
 * (a2). What is left out is the GS texture registers it writes into the class's packets (a1, a3),
 * which only the game's shrub renderer reads. In a level, its tables are the level program's
 * copies.
 */
void func_00204340(gaddr a0, gaddr a1, gaddr a2, gaddr a3, int a4) {
    (void)a1;
    (void)a3;
    uint8_t* cls = G(a0);
    const uint32_t slot = GREF(uint32_t, OPENRAC_DATA(RAC1_ADDR(0x001604CCu)));

    GREF(uint8_t, OPENRAC_DATA(RAC1_ADDR(0x001D8440u)) + (uint32_t)a4) = (uint8_t)slot;
    GREF(uint16_t, OPENRAC_DATA(RAC1_ADDR(0x001D83C0u)) + slot * 2) = (uint16_t)a4;
    GREF(gaddr, OPENRAC_DATA(RAC1_ADDR(0x001D82C0u)) + slot * 4) = a0;
    *(uint16_t*)(cls + 0x26) = (uint16_t)slot;

    float distance;

    memcpy(&distance, cls + 0x10, 4);
    GREF(int, OPENRAC_DATA(RAC1_ADDR(0x001D9040u)) + slot * 4) = func_001FA898(distance * 1024.0f);
    GREF(uint32_t, OPENRAC_DATA(RAC1_ADDR(0x001604CCu))) = slot + 1;

    *(uint32_t*)(cls + 0x18) = 0;
    *(uint16_t*)(cls + 0x16) = 0;

    /* The class's offsets become pointers; an offset of 0 means none and stays 0. */
    if (*(uint32_t*)(cls + 0x2C) != 0) {
        *(uint32_t*)(cls + 0x2C) += a0;
    }

    const int16_t packets = *(int16_t*)(cls + 0x28);

    /* Each packet's entry (8 bytes from +0x40) holds an offset the loader reads as a pointer. */
    for (int i = 0; i < packets; ++i) {
        *(uint32_t*)(cls + 0x40 + i * 8) += a0;
    }

    /* The same for the offset at +0x1C: 0 stays none. */
    if (*(uint32_t*)(cls + 0x1C) != 0) {
        *(uint32_t*)(cls + 0x1C) += a0;
    }

    memcpy(G(OPENRAC_DATA(RAC1_ADDR(0x001D9640u)) + slot * 16), G(a2), 16);
}
#endif

/*
 * The frame recorder's place for what follows (openrac/frame.h, docs/port/FRAME_RECORDER.md): the
 * display list's write pointer (D_00161000), where the game's next packet goes. Nothing is written
 * into the list; the window finds that place among what the list still draws.
 */
static void anchor(void) {
    openrac_frame_anchor_at(OPENRAC_DATA(RAC1_ADDR(0x00161000u)));
}

/* a moby texture DMA */
void func_00212258(int a0) {
    (void)a0;
}

/* a moby renderer step */
void func_00212508(void) {}

/* MobyAnimProc (the draw side) */
void func_00212578(int a0, int a1) {
    (void)a0;
    (void)a1;
}

/*
 * What MobyProc decides for each moby of the list before drawing it, which the game reads back:
 * +0x31, drawn this frame. It is game logic, not only drawing: the moby loop keeps a drawn moby
 * and its whole group active and lists it as a target, the lock-on reads it, and many classes act
 * on it (a frog wanders only while drawn; crates and bolts make their glows and sparkles, which
 * take random numbers). So it is always the console's test, whatever the window draws: the port's
 * renderer culls the mobys it draws itself (host::moby_proc_distance_fade) and animates the far
 * ones the game leaves asleep (frontend/sleeping_mobys.h).
 *
 * The list runs COUNT mobys of 0x100 bytes from FIRST (a negative count: on to its end), and ends
 * early at a moby whose state (+0x20) is -1, the list's end marker; a moby with another negative
 * state (being removed) is passed over, its +0x31 left as it was. Not drawn: a moby whose group
 * mask (+0x36) has no bit of the current one (the table at D_001940C0, which MobyProc copies to
 * the scratchpad, at +0x37), a hidden one (mode +0x34 bits 0x81), and, as ReRAC's moby_lod.rs
 * replays the culls, a bounding sphere (+0x00, x y z r in units of 1/1024) beyond the draw distance
 * (+0x32, s16 units, at most the global one at D_00160030), wholly in front of the near plane, or
 * wholly outside a side plane of the game's 4:3 view. The game fix fix_wide_moby_effects
 * (differences.json) opens the side planes as the port's picture and the player's Field of View
 * open them (moby_view.h).
 */
static void mark_drawn_mobys(gaddr first, int count) {
    float cam[3], rows[12], view[12];
    memcpy(cam, G(OPENRAC_DATA(RAC1_ADDR(0x00187180u))), sizeof(cam));
    /* The camera's rotation as MobyProc loads it (lqc2 of gCamera's first three rows, 0x187040):
     * BuildViewMatrices makes them from the forward, side and up rows (z, x, y) of 0x187390, or
     * from the camera's angles, column by column: forward is column 2, side and up columns 0 and 1
     * negated. Read back so, they are those rows bit for bit, whichever way the frame made them. */
    memcpy(view, G(OPENRAC_DATA(RAC1_ADDR(0x00187040u))), sizeof(view));

    /* Column c of the view's rotation gives entry c of the forward, side and up rows. */
    for (int c = 0; c < 3; ++c) {
        rows[c] = view[c * 4 + 2];
        rows[4 + c] = -view[c * 4 + 0];
        rows[8 + c] = -view[c * 4 + 1];
    }

    rows[3] = rows[7] = rows[11] = 0.0f;
    float tx, ty;
    memcpy(&tx, G(OPENRAC_DATA(RAC1_ADDR(0x0018CE00u)) + 0xB0), 4);
    memcpy(&ty, G(OPENRAC_DATA(RAC1_ADDR(0x0018CE00u)) + 0xB4), 4);

    /* A tangent no view could have (not yet set, or garbage) falls back to the game's usual one
     * (assumed). */
    if (!(tx > 0.05f && tx < 10.0f)) {
        tx = 0.63f;
    }

    /* The same for the vertical tangent, taken from the horizontal one at about 3:4 (assumed). */
    if (!(ty > 0.05f && ty < 10.0f)) {
        ty = tx * 0.756f;
    }

    static const unsigned char* fix;

    /* The fix's switch is looked up once; its value is read each frame. */
    if (!fix) {
        fix = openrac_game_fix("fix_wide_moby_effects");
    }

    /* Without the fix the game's own 4:3 view decides. */
    const float opened = *fix ? openrac_game_view_opened() : 1.0f;
    const float wider = *fix ? openrac_game_picture_wider() * opened : 1.0f;

    ty *= opened;
    const gaddr end = first + (gaddr)count * 0x100u;
    const int max_distance = GREF(int, OPENRAC_DATA(RAC1_ADDR(0x00160030u)));
    const uint8_t* groups = G(OPENRAC_DATA(RAC1_ADDR(0x001940C0u)));

    /* A negative count runs on to the end marker; otherwise COUNT mobys. */
    for (gaddr m = first; count < 0 || m != end; m += 0x100) {
        /* At most 4096 mobys in the console's arena, as before; an expanded one holds more. */
        if (m - first >= 0x100u * (openrac_guest_ram_size > GUEST_RAM_SIZE ? 32768u : 4096u)) {
            break;
        }

        uint8_t* b = G(m);
        const int8_t state = (int8_t)b[0x20];

        /* The list's end marker ends the pass. */
        if (state == -1) {
            break;  // the end marker
        }

        /* A moby being removed keeps its +0x31 as it was. */
        if (state < 0) {
            continue;
        }

        const uint16_t mode = *(uint16_t*)(b + 0x34);
        int drawn = (b[0x36] & groups[b[0x37]]) != 0 && (mode & 0x81) == 0;

        /* Only a moby in a shown group and not hidden goes on to the culls. */
        if (drawn) {
            float sphere[4];

            memcpy(sphere, b, sizeof(sphere));
            const float r = sphere[3] / 1024.0f;

            const float d[3] =
                {sphere[0] / 1024.0f - cam[0],
                 sphere[1] / 1024.0f - cam[1],
                 sphere[2] / 1024.0f - cam[2]};
            int distance = *(int16_t*)(b + 0x32);

            /* A moby's own draw distance never goes past the global one. */
            if (distance > max_distance) {
                distance = max_distance;  // pminw with the global draw distance
            }

            drawn = moby_in_view(d, rows, r, (float)distance, tx, ty, wider);
        }

        b[0x31] = (uint8_t)(drawn ? 1 : 0);
    }
}

/* the moby renderer */
int func_00212658(int a0, int a1, int a2, int a3) {
    mark_drawn_mobys((gaddr)a0, a2);
    openrac_game_draw(OPENRAC_DRAW_MOBYS);
    /* The list's mobys where the game draws them: the mobys of a screen the game renders to a
     * texture (the vendor's item and salesman) are drawn into it there. */
    anchor();
    openrac_frame_mobys((gaddr)a0, a2);
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;

    return 0;
}

/* The particle pool of the level loaded, 0 for none. The pool's globals are the level programs' own
 * (level 0's addresses, relocated to the level loaded); the boot program keeps other things there,
 * so it is only asked in a level. */
static gaddr particle_pool(void) {
    return GREF(gaddr, OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0016022Cu)));
}

/* Notes a particle the game made in the record at `record` (0 when the pool was full), for its id
 * in the frames between ticks, and returns `record`. */
static gaddr note_particle(gaddr record) {
    /* PartProc draws none in the boot program (title, menus, the flight). */
    if (record != 0 && openrac_guest_overlay() >= 0) {
        rac1_particle_made((record - particle_pool()) / RAC1_PARTICLE_BYTES, rac1_updating_moby());
    }

    return record;
}

/* create_part, which gives a new particle its record: the game's, the particle noted. */
gaddr func_00218928(int type) {
    return note_particle(func_00218928__game(type));
}

/* create_part's other entry, in the levels: the game's, the particle noted. */
gaddr func_L00_00268760(int type) {
    return note_particle(func_L00_00268760__game(type));
}

/*
 * PartProc, the particle renderer: each live record of the pool (2048 records of 0x40 bytes at the
 * pool pointer; byte 1 bit 7 marks a free one; the highest live index is kept with the pool's
 * counters) goes to the window, which draws it as the game's VU1 sprite program does
 * (openrac_game_particle). Its texture is entry +0x02 of the particle texture table, 128 words
 * 0x200 bytes past the pool's allocation bitmap (level 0's 0x1B1E00, which PartProc copies to the
 * scratchpad each frame) read at entry * 8: the low half the palette's address << 4 | the CLUT
 * offset, the high half the pixels' address << 4. The loader (func_00219704) always gives the
 * texture 32 x 32 (0x505). Read as two words an entry with the size from a nibble, most particles
 * named another texture or a single texel: the explosions' smoke came out as opaque white or noisy
 * squares, and the nanotech crates' orbs as nothing.
 */
void func_00218B10(void) {
    /* Only a level program has a particle pool. */
    if (openrac_guest_overlay() < 0) {
        return;  // the boot program (title, menus, the flight) keeps no particle pool there
    }
#ifdef RAC1_PARTPROC_ENTRY
    /* Renderer tests: the call for the PS2 model, which runs the level's copy (list_stream). */
    if (openrac_game_list_armed()) {
        const openrac_game_list_routine call = {
            .entry = OPENRAC_CODE(RAC1_PARTPROC_ENTRY),
            .gp = RAC1_QUAD_GP,
            .list_pointer = OPENRAC_DATA(RAC1_QUAD_LIST_POINTER),
            .place = OPENRAC_DATA(RAC1_QUAD_LIST_POINTER),
        };
        const openrac_game_list_uploads uploads = {
            OPENRAC_CODE(RAC1_PARTPROC_UPLOADS),
            RAC1_PARTPROC_QUEUE,
            RAC1_PARTPROC_CURSOR,
            RAC1_PARTPROC_LEAD,
        };
        openrac_game_list_call_uploads(&call, &uploads);
    }
#endif
    const gaddr pool = particle_pool();
    /* Its other globals lie beside it. */
    const int high = GREF(int, OPENRAC_LDATA(0, RAC1_LADDR(00, 0x00160234u)));
    const gaddr table = OPENRAC_LDATA(0, RAC1_LADDR(00, 0x001B1C00u)) + 0x200;

    // Under the top of game memory: 32 MiB, or more for a level mounted in expanded memory, whose
    // pool then lies past the console's 32 MiB.
    if (pool == 0 || pool + RAC1_PARTICLES * RAC1_PARTICLE_BYTES > openrac_guest_ram_size) {
        return;
    }

    rac1_match_remade_particles(G(pool));

    /* Up to the highest live index, never past the pool's 2048 records. */
    for (int i = 0; i <= high && i < (int)RAC1_PARTICLES; ++i) {
        const uint8_t* r = G(pool + (gaddr)i * RAC1_PARTICLE_BYTES);

        /* Byte 1 bit 7 marks a free record: nothing to draw. */
        if ((r[1] & 0x80) != 0) {
            continue;
        }

        const uint32_t id = rac1_particle_id((uint32_t)i);

        /* A texture id past the game's table is one a mod registered. */
        if (r[2] >= RAC1_PARTICLE_TEXTURE_FIRST) {
            // A mod's texture (particle_texture_register, 1.33): an id past the table's 128
            // entries.
            uint32_t pixels = 0, clut = 0;

            rac1_particle_texture_at(r[2], &pixels, &clut);
            openrac_game_particle(r, pixels, clut, 5, id);
            continue;
        }

        uint64_t entry;

        memcpy(&entry, G(table + (gaddr)r[2] * 8), 8);
        openrac_game_particle(r, (uint32_t)(entry >> 32) >> 4, (uint32_t)entry >> 4, 5, id);
    }
}

/* a shadow renderer */
void func_00228A58(void) {}

/* a shadow renderer */
void func_00228D20(unsigned int a0, int a1, int a2) {
    (void)a0;
    (void)a1;
    (void)a2;
}

/* a shadow renderer */
int func_00229098(void) {
    return 0;
}

/* a shadow renderer */
int func_002291E8(void) {
    return 0;
}

/* a shadow renderer */
void func_00229838(gaddr a0, gaddr a1) {
    (void)a0;
    (void)a1;
}

/* a shadow renderer */
void func_002298B0(int a0, int a1) {
    (void)a0;
    (void)a1;
}

/* ShrubProc, the shrub renderer */
void func_00229F00(void) {
    /* The previous callback list draws both ice layers before the shrubs' scuff decals. */
    anchor();
    openrac_frame_world_shrubs();
    openrac_game_draw(OPENRAC_DRAW_SHRUBS);
}

/* BuildShrubTextureDma */
int func_0022B648(int a0) {
    (void)a0;
    return 0;
}

/* LightShrubs(list): lights the instances of the 0xFFFF-ended index list at `list` (the
 * scratchpad at level load, the frame's buffer after). One argument: the retail code writes $a1
 * before it reads it, so callers pass only the list. */
void func_0022B8F8(gaddr a0) {
    (void)a0;
}

/*
 * SkyDrawShell(shell): the sky code (the levels' skies, the flight's DrawSkyShells) builds each
 * shell's matrix at D_001D9A70 before drawing it: its turn, scale and, in the flight, the
 * translation that moves the stars past the ship. The window draws the shells natively with it.
 */
void func_0022C9A8(int shell) {
    float m[16];

    memcpy(m, G(OPENRAC_DATA(RAC1_ADDR(0x001D9A70u))), sizeof(m));
    openrac_game_sky_shell(shell, m);
    func_0022C9A8__game(shell);
}

/* SkyDrawShellTextured */
void func_0022CA00(gaddr a0) {
    openrac_game_draw(OPENRAC_DRAW_SKY);
    (void)a0;
}

/* SkyDrawShellGouraud */
void func_0022CC40(gaddr a0) {
    openrac_game_draw(OPENRAC_DRAW_SKY);
    (void)a0;
}

/* A mapped level may place its sky data in the expanded arena. Check guest spans against active RAM
 * before converting their addresses through G(). */
static int sky_ram_span(gaddr at, uint32_t bytes) {
    return at <= openrac_guest_ram_size && bytes <= openrac_guest_ram_size - at;
}

/*
 * SkySpriteProc: the sky's sprites (stars, glows), from the sky header (+0x08 their count, +0x10
 * the texture table, 16 bytes an entry with the TEX0 first, +0x1C the 0x20-byte records; a negative
 * texture byte +0x02 is not drawn), each to the window (openrac_game_sky_sprite).
 */
void func_0022CEB8(void) {
    openrac_game_draw(OPENRAC_DRAW_SKY);
    const gaddr sky = GREF(gaddr, OPENRAC_DATA(RAC1_ADDR(0x0016055Cu)));

    /* No sky, or a header outside game memory: no sprites. */
    if (sky == 0 || !sky_ram_span(sky, 0x20u)) {
        return;
    }

    const gaddr records = GREF(gaddr, sky + 0x1C);
    const unsigned count = GREF(uint16_t, sky + 0x08);
    const gaddr textures = GREF(gaddr, sky + 0x10);

    /* The records and texture table must be there, and the records inside game memory. */
    if (records == 0 || textures == 0 || !sky_ram_span(records, count * 0x20u)) {
        return;
    }

    /* Each record is one sprite. */
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t* r = G(records + (gaddr)i * 0x20);

        /* A negative texture byte marks a sprite not drawn. */
        if ((int8_t)r[2] < 0) {
            continue;
        }

        const uint32_t texture_offset = (uint32_t)r[2] * 16u;

        /* A table address that would wrap past 4 GiB is not a real one: stop the pass. */
        if (textures > UINT32_MAX - texture_offset) {
            return;
        }

        const gaddr texture = textures + texture_offset;

        /* An entry outside game memory stops the pass. */
        if (!sky_ram_span(texture, sizeof(uint64_t))) {
            return;
        }

        uint64_t tex0;

        memcpy(&tex0, G(texture), sizeof(tex0));
        openrac_game_sky_sprite(r, tex0);
    }
}

/*
 * TfragProc, the terrain renderer. The world goes to the frame recorder here (openrac_frame_world):
 * DrawWorld's first native pass after the sky, where the window draws the world. The 2D path before
 * it (the frame's clear and blur, the sky's setup) is drawn before the world, the rest (the draw
 * callbacks' effects, the HUD, the fades) after it. The first VU1 program a frame started stood for
 * it before, but the port's world renderers send none, and the first is the world text's sprite
 * pass (func_001F7B70), which runs only while there is any: on Kerwan in play there was none and
 * the HUD went under the world; on Rilgar the split came and went.
 */
void func_002352C8(void) {
    openrac_game_draw(OPENRAC_DRAW_TERRAIN);
    anchor();
    openrac_frame_world(OPENRAC_DRAW_TERRAIN);
}

/* ComputeTfragTextureUsage */
void func_00235EF0(void) {}

/* the tfrag texture DMA */
int func_00236060(int a0) {
    (void)a0;
    return 0;
}

/* LightTfrags */
void func_002362B0(gaddr a0) {
    (void)a0;
}

/* TieProc, the tie renderer */
void func_00236F00(void) {
    openrac_game_draw(OPENRAC_DRAW_TIES);
}

/* BuildTieTextureDma */
int func_002383D8(int a0) {
    (void)a0;
    return 0;
}

/* LightTies(list): lights the instances of the 0xFFFF-ended index list at `list` (the scratchpad
 * at level load, the frame's buffer after). One argument: the retail code writes $a1 before it
 * reads it, so callers pass only the list. */
void func_00238688(gaddr a0) {
    (void)a0;
}

/* PatchMobyGifs: texture addresses into the GS packets of the console's renderer */
void func_0020DD48(void) {}

/* PatchShrubGifs: texture addresses into the GS packets of the console's renderer */
void func_00229D48(void) {}

/* PatchTfragGifs: texture addresses into the GS packets of the console's renderer */
void func_00234620(void) {}

/* PatchTieGifs: texture addresses into the GS packets of the console's renderer */
void func_00236A98(void) {}

/* drawquad.c: a renderer of the console's (the port draws natively) */
int func_001F7C60(void) {
    return 0;
}

/* drawquad.c: a renderer of the console's (the port draws natively) */
int func_001F7DD8(void) {
    return 0;
}

/* drawquad.c: a renderer of the console's (the port draws natively) */
int func_001F7E98(void) {
    return 0;
}

/* drawquad.c: a renderer of the console's (the port draws natively) */
int func_001F84AC(void) {
    return 0;
}

/* drawquad.c: a renderer of the console's (the port draws natively) */
int func_001F852C(void) {
    return 0;
}

/* drawquad.c: a renderer of the console's (the port draws natively) */
int func_001F856C(void) {
    return 0;
}

/* skyproc.c: a renderer of the console's (the port draws natively) */
int func_0022D2AC(int a0, int a1, int a2, int a3) {
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;

    return 0;
}

/* skyproc.c: a renderer of the console's (the port draws natively) */
void func_0022D3F8(int a0, int a1, int a2, int a3) {
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;
}

/* skyproc.c: a renderer of the console's (the port draws natively) */
void func_0022D520(int a0, int a1, int a2, int a3) {
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;
}

#if !RAC1_OMIT(func_0022D7E0)
/* skyproc.c: a renderer of the console's (the port draws natively) */
void func_0022D7E0(gaddr a0, int a1, gaddr a2) {
    (void)a0;
    (void)a1;
    (void)a2;
}
#endif

/* drawquad_001FD1D8.c: a renderer of the console's (the port draws natively) */
int func_L00_001FE688(void) {
    return 0;
}

/* skyproc_0028D958.c: a renderer of the console's (the port draws natively) */
int func_L00_0028D958(void) {
    return 0;
}

/* tfragproc_002963D8.c: a renderer of the console's (the port draws natively) */
int func_L00_002963D8(void) {
    return 0;
}

/* eval_marked_moby_joints (hand-written VU0, 2640 bytes): the pose matrices of the joints marked in
 * a1 for the moby a0, into the scratchpad (MobyGetBoneMatrix reads them: the menu panels' corners,
 * items in Ratchet's hands). The port's evaluator (scene/moby_pose, after ReRAC's evaluate_chains;
 * post-scale records are not skipped yet as the chain form does). */
void func_00211808(gaddr a0, gaddr a1) {
    openrac_game_moby_chain(a0, a1);
}

/* MobyAnimDecodeLocalPose (the game's C): the moby's joint records in the scratchpad. A mod's
 * joint offsets on the hero (openrac_api.hero_set_joints) go into them too, as the port's evaluator
 * draws him: the items he wears (O2 mask, helmets) copy his head from these records. */
void func_L00_00255B90(gaddr s) {
    func_L00_00255B90__game(s);
    openrac_game_moby_local_pose(s);
}

#if !RAC1_OMIT(func_L00_00254218)
/* The level programs' joint pose (hand-written VU0 with scratchpad DMA, 2136 bytes): poses the moby
 * a0's joints 0 to a1 - 1, each joint's matrix in the scratchpad at 0x70000000 + 0x40 * joint; with
 * a2 not below 0 it then packs the joints' positions (each matrix's translation row, model units)
 * to 0x70000000 + 0x10 * joint, where its callers read them (rig_probe_setup.c's get_collision_shape_in_world
 * and func_L00_0025BCF8's points on a class's shapes: a sphere on a joint, a capsule between two),
 * and with a2 above 0 also to the buffer at a2 (the collision kernels' pose cache,
 * host/collision.c). Hitting a crate on Kerwan called it.
 *
 * The port poses the joints with its evaluator, as func_00211808. Not made: the routine's other
 * scratchpad work (its DMA staging at 0x70003000) and its copy of the matrices into the buffer at
 * the moby's +0x24. */
void func_L00_00254218(gaddr a0, short a1, int a2) {
    static gaddr marks;

    static unsigned char rows[0x7F][16];
    const gaddr spr = GUEST_SCRATCHPAD;
    int count = a1 > 0x7F ? 0x7F : a1;
    int j;

    /* No joints asked for: nothing to pose. */
    if (count <= 0) {
        return;
    }

    /* The joint marks live in guest memory, made on the first call. */
    if (marks == 0) {
        marks = openrac_guest_static(0x80);
    }

    memset(G(marks), 0, 0x80);
    memset(G(marks), 1, (size_t)count);
    *(uint8_t*)G(marks + 0x7F) = (uint8_t)count;
    memset(G(spr), 0, (size_t)count * 0x40);
    openrac_game_moby_chain(a0, marks);

    /* Each joint's translation row, kept before the packing below writes over the matrices. */
    for (j = 0; j < count; ++j) {
        memcpy(rows[j], G(spr + (gaddr)j * 0x40 + 0x30), 16);
    }

    /* A negative a2 asks for the matrices alone. */
    if (a2 < 0) {
        return;
    }

    /* The positions packed 16 bytes a joint, where the callers read them. */
    for (j = 0; j < count; ++j) {
        memcpy(G(spr + (gaddr)j * 0x10), rows[j], 16);

        /* A buffer at a2 (the collision kernels' pose cache) takes a copy too. */
        if (a2 > 0) {
            memcpy(G((gaddr)a2 + (gaddr)j * 0x10), rows[j], 16);
        }
    }
}
#endif
