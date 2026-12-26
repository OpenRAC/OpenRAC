// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's profile for PAL (game/common/profile.h): the camera, the view context and its
// fog, the live mobys and the hero, read from game memory by program (the boot program's, frontbin's
// and each level's copy of the engine's globals), and the frame shown being the display list it
// sends through VIF1 DMA (the bootstrap the native renderers replace). It defines game_profile() for
// openrac-rac3-pal and openrac-rac3-ntsc (by the program's id).
//
// The engine is Going Commando's (game/rac2/profile.cpp): each function read here is that game's,
// instruction for instruction, at other addresses. Where a block's layout moved, the offsets below
// say so; the rest are rac2's (rac3_profile_test checks both).

#include "game/common/profile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "game/common/guest_read.h"
#include "game/common/lib/effect_texture.h"
#include "game/common/moby_proc.h"
#include "game/common/scenery_sway.h"
#include "game/rac3-pal/backdrop_water.h"
#include "openrac/guest.h"
#include "polaris/core/math.h"

namespace openrac::game::rac3 {
namespace {

// One program's copy of the engine's globals. Every value was read from the instructions of that
// program's copy of the same function (rac3-decomp config/levels/functions.tsv places; boot_elf's
// copies by config/frontend_pairs.tsv), all programs' copies being the same code at other
// addresses:
// - camera_rows: BuildViewMatrices (boot 0x003865D0, frontbin 0x003861F0; rac2 func_00279D18)
//   keeps it in $s2: the camera's rotation rows forward, left, up. The view block (the view
//   matrix, MobyProc's eye at its +0x140) is 0x160 before them, where Going Commando's is 0x370.
// - view_context: UpdateFog (boot 0x003868A0, frontbin 0x003864C0; rac2 func_00279FF0): the block
//   UpdateViewContext (view_projection_setup) fills. BuildViewMatrices' $s3, its +0xC0, agrees in
//   every program.
// - moby_first, moby_end: moby_spawn (boot 0x003C2868, frontbin 0x003C24B0; rac2's CreateMoby,
//   func_0029EFD0) walks the spawned mobys between them; the word before moby_first is the table's
//   start.
// - moby_cap: MobyProc (hand-written; boot 0x003CB798, frontbin 0x003CB3E0; rac2 func_002A4E68)
//   loads its cap on a moby's draw distance into $s7 from $gp: 0x2C past moby_end in every
//   program that has it (rac2: 0x10). The multiplayer levels' MobyProc is not in the level
//   catalogue: 0 there, and no moby view.
struct Addresses {
    std::uint32_t camera_rows;
    std::uint32_t view_context;
    std::uint32_t moby_end;
    std::uint32_t moby_first;
    std::uint32_t moby_cap;
};

// BuildViewMatrices scales the eye at camera_rows - 0x20 by 1024 into the view context's +0x280,
// and world_to_screen reads it there too (the view block's +0x140).
constexpr std::uint32_t kEyeBeforeRows = 0x20;
constexpr std::uint32_t kViewBeforeRows = 0x160;

// The view context's fields (view_projection_setup and UpdateFog write them): the near plane
// (+0xA0), the half-angle tangents (+0xB0, +0xB4) and the focal lengths (+0xC0, +0xD4) where Going
// Commando keeps them; UpdateFog's fog 0x10 later (rac2 +0x218, +0x21C, +0x228, +0x22C) and its
// colour 0x20 later (rac2 +0x230..+0x238), and the background colour the level's loader writes
// beside it (0x003BBDC0: +0x25C..+0x264; rac2 +0x23C).
constexpr std::uint32_t kNearPlane = 0xA0;
constexpr std::uint32_t kTanX = 0xB0;
constexpr std::uint32_t kTanY = 0xB4;
constexpr std::uint32_t kFocalX = 0xC0;
constexpr std::uint32_t kFocalY = 0xD4;
constexpr std::uint32_t kFogNear = 0x228;
constexpr std::uint32_t kFogFar = 0x22C;
constexpr std::uint32_t kFogNearF = 0x238;
constexpr std::uint32_t kFogFarF = 0x23C;
constexpr std::uint32_t kFogColour = 0x250;
constexpr std::uint32_t kBackground = 0x25C;

// The programs: the boot program (boot_elf's own .text, the main menu), frontbin (the front end's
// program, hostgen's overlay 100, whose globals are the boot program's) and the levels by number.
struct Release {
    Addresses boot;
    Addresses levels[56];  // PAL's 1-53, NTSC-U's 1-55
    // The shadows' four directions (shadow_directions): Veldin's copy and the multiplayer maps'.
    std::uint32_t veldin_shadow_directions;
    std::uint32_t multiplayer_shadow_directions;
    // Veldin's scenery matrices and records (scenery_matrices).
    std::array<std::uint32_t, 4> scenery_matrices;
    // The multiplayer maps' (level 39's copies, relocated to the map loaded): their scenery
    // matrices and records, in scenery_matrices' order, and their occlusion mask.
    std::array<std::uint32_t, 4> multiplayer_scenery_matrices;
    std::uint32_t multiplayer_occlusion;
    // The ties' and the shrubs' tables of class pointers and the frame counter (scenery_sway):
    // Veldin's and level 39's.
    std::array<std::uint32_t, 3> veldin_sway;
    std::array<std::uint32_t, 3> multiplayer_sway;
    // The block the game draws its frame in (draw_buffer_block), 0 to follow the display.
    std::uint32_t draw_buffer_block;
    // The light bank MobyProc sends to the scratchpad (light_bank): the boot program's, Veldin's
    // copy and the multiplayer maps'.
    std::uint32_t boot_light_bank;
    std::uint32_t veldin_light_bank;
    std::uint32_t multiplayer_light_bank;
    // The boot program's occlusion mask (occlusion_mask), D_00227480.
    std::uint32_t boot_occlusion;
    // Veldin's class tables (read_live_moby's drawn_class): the slots' class data, then their class
    // numbers.
    std::uint32_t veldin_class_data;
    std::uint32_t veldin_class_numbers;
};

// frontbin's overlay number (hostgen's overlay 100), past every level's number.
constexpr int kFrontbinOverlay = 100;

// The multiplayer maps (39 to 53) carry MobyProc's copy of their own, written with level 39's
// addresses; the single-player levels' are Veldin's.
constexpr int kFirstMultiplayer = 39;

// PAL's (SCES-52456).
// clang-format off
constexpr Release kPal{
    {0x00222420, 0x00225900, 0x001DA4A4, 0x001DA4A0, 0x001DA4D0},
    {
    {},  // 0: no program
    {0x001E29E0, 0x001E7580, 0x001E0024, 0x001E0020, 0x001E0050},  // 1 Veldin
    {0x001E12A0, 0x001E5E40, 0x001DE9A4, 0x001DE9A0, 0x001DE9D0},  // 2
    {0x001E2460, 0x001E7000, 0x001DF9A4, 0x001DF9A0, 0x001DF9D0},  // 3
    {0x001E27E0, 0x001E7380, 0x001DFDA4, 0x001DFDA0, 0x001DFDD0},  // 4
    {0x001E26A0, 0x001E7240, 0x001DFBA4, 0x001DFBA0, 0x001DFBD0},  // 5
    {0x001E16A0, 0x001E6240, 0x001DEDA4, 0x001DEDA0, 0x001DEDD0},  // 6
    {0x001E1E60, 0x001E6A00, 0x001DF424, 0x001DF420, 0x001DF450},  // 7
    {0x001E1CE0, 0x001E6880, 0x001DF224, 0x001DF220, 0x001DF250},  // 8
    {0x001E2B20, 0x001E76C0, 0x001E00A4, 0x001E00A0, 0x001E00D0},  // 9
    {0x001E1B60, 0x001E6700, 0x001DF2A4, 0x001DF2A0, 0x001DF2D0},  // 10
    {0x001E1720, 0x001E62C0, 0x001DEE24, 0x001DEE20, 0x001DEE50},  // 11
    {0x001E2720, 0x001E72C0, 0x001DFD24, 0x001DFD20, 0x001DFD50},  // 12
    {0x001E20E0, 0x001E6C80, 0x001DF5A4, 0x001DF5A0, 0x001DF5D0},  // 13
    {0x001E20E0, 0x001E6C80, 0x001DF724, 0x001DF720, 0x001DF750},  // 14
    {},  // 15: no program
    {0x001E2B20, 0x001E76C0, 0x001E0164, 0x001E0160, 0x001E0190},  // 16
    {0x001E1920, 0x001E64C0, 0x001DF0A4, 0x001DF0A0, 0x001DF0D0},  // 17
    {0x001E2A60, 0x001E7600, 0x001E00A4, 0x001E00A0, 0x001E00D0},  // 18
    {0x001E20A0, 0x001E6C40, 0x001DF724, 0x001DF720, 0x001DF750},  // 19
    {0x001E2E20, 0x001E79C0, 0x001E02A4, 0x001E02A0, 0x001E02D0},  // 20
    {0x001E16A0, 0x001E6240, 0x001DEDA4, 0x001DEDA0, 0x001DEDD0},  // 21
    {0x001E2AA0, 0x001E7640, 0x001DFDA4, 0x001DFDA0, 0x001DFDD0},  // 22
    {0x001E19E0, 0x001E6580, 0x001DF164, 0x001DF160, 0x001DF190},  // 23
    {0x001E21A0, 0x001E6D40, 0x001DF524, 0x001DF520, 0x001DF550},  // 24
    {},  // 25: no program
    {0x001E27E0, 0x001E7380, 0x001DFE24, 0x001DFE20, 0x001DFE50},  // 26
    {0x001E1620, 0x001E61C0, 0x001DED24, 0x001DED20, 0x001DED50},  // 27
    {0x001E14E0, 0x001E6080, 0x001DECA4, 0x001DECA0, 0x001DECD0},  // 28
    {0x001E2520, 0x001E70C0, 0x001DFB24, 0x001DFB20, 0x001DFB50},  // 29
    {0x001E2260, 0x001E6E00, 0x001DF724, 0x001DF720, 0x001DF750},  // 30
    {0x001E23E0, 0x001E6F80, 0x001DF7A4, 0x001DF7A0, 0x001DF7D0},  // 31
    {0x001E2BE0, 0x001E7780, 0x001DFE24, 0x001DFE20, 0x001DFE50},  // 32
    {0x001E2860, 0x001E7400, 0x001DFB24, 0x001DFB20, 0x001DFB50},  // 33
    {0x001E23E0, 0x001E6F80, 0x001DF7A4, 0x001DF7A0, 0x001DF7D0},  // 34
    {0x001E2520, 0x001E70C0, 0x001DF8A4, 0x001DF8A0, 0x001DF8D0},  // 35
    {0x001E27A0, 0x001E7340, 0x001DFB24, 0x001DFB20, 0x001DFB50},  // 36
    {},  // 37: no program
    {},  // 38: no program
    {0x0024DE20, 0x0025D6C0, 0x0024BF64, 0x0024BF60, 0},  // 39 multiplayer menu
    {0x00249F60, 0x00259900, 0x00248464, 0x00248460, 0},  // 40
    {0x0024A0A0, 0x00259A40, 0x00248664, 0x00248660, 0},  // 41
    {0x00249FA0, 0x00259940, 0x00248564, 0x00248560, 0},  // 42
    {0x00249E20, 0x002597C0, 0x002483E4, 0x002483E0, 0},  // 43
    {0x00249E60, 0x00259800, 0x00248464, 0x00248460, 0},  // 44
    {0x00249E20, 0x002597C0, 0x002483E4, 0x002483E0, 0},  // 45
    {0x002499E0, 0x00259380, 0x00247FE4, 0x00247FE0, 0},  // 46
    {0x00249B20, 0x002594C0, 0x002480E4, 0x002480E0, 0},  // 47
    {0x00249B60, 0x00259500, 0x002480E4, 0x002480E0, 0},  // 48
    {0x00249AE0, 0x00259480, 0x002480E4, 0x002480E0, 0},  // 49
    {0x00249F60, 0x00259900, 0x00248464, 0x00248460, 0},  // 50
    {0x0024A0A0, 0x00259A40, 0x00248664, 0x00248660, 0},  // 51
    {0x00249FA0, 0x00259940, 0x00248564, 0x00248560, 0},  // 52
    {0x00249E20, 0x002597C0, 0x002483E4, 0x002483E0, 0},  // 53
    },
    0x001E0070,
    0x002935A0,
    {0x001E0EDC, 0x001E0DD0, 0x001E0ED4, 0x001E0DC8},
    {0x0024C9EC, 0x0024C900, 0x0024C9E4, 0x0024C8F8},
    0x0025F580,
    {0x0023C500, 0x00238470, 0x001DF948},
    {0x002BA440, 0x002B6A20, 0x0024B9C8},
    0x1E00,
    0x002FF200,
    0x001F1740,
    0x002663C0,
    0x00227480,
    0x001FD180,
    0x001FD9F0,
};
// clang-format on

// Returns the three floats at guest `address` as a vector.
renderer::Vec3 vec3(std::span<const std::uint8_t> ram, std::uint32_t address) {
    return {
        host::read_guest<float>(ram, address),
        host::read_guest<float>(ram, address + 4),
        host::read_guest<float>(ram, address + 8)
    };
}

// The moby's fields are Going Commando's (include/structs/moby.h; MobyProc reads them at the same
// offsets): the position +0x10, the state +0x20, the scale +0x2C, the draw distance +0x32, the
// occlusion +0x36, the class +0xAA and the rotation rows +0xC0.
constexpr std::uint32_t kMobyClass = 0xAA;

// Ratchet's class holds only his skeleton: the game loads his packets and textures over it from one
// of 31 packs of the disc (LoadPlayerDisplayTextures, Veldin's 0x004255E0, as Going Commando's
// func_00292078): the armour it keeps at 0x001D4B60, or the skin byte at 0x001427AB when that is
// not 0. The export has each pack past the first as a class of its own (extractor/moby_class.py,
// HERO_LOOK_CLASSES), as Going Commando's (game/rac2/profile.cpp's hero_class).
constexpr std::int32_t kHeroLookClasses = 6000;
constexpr std::int32_t kHeroLooks = 31;
constexpr std::uint32_t kHeroArmour = 0x001D4B60;
constexpr std::uint32_t kHeroSkin = 0x001427AB;

// Reads a complete record's sphere in world units (MobyProc's lqc2 of +0x00, in 1/1024 units).
std::array<float, 4> moby_sphere(std::span<const std::uint8_t> ram, std::uint32_t address) {
    std::array<float, 4> sphere;

    std::memcpy(sphere.data(), ram.data() + address, sizeof(sphere));

    // A sphere with no radius or a value that is not finite is a record not built yet.
    if (!(sphere[3] > 0) || !std::all_of(sphere.begin(), sphere.end(), [](float value) {
            return std::isfinite(value);
        })) {
        return {};
    }

    // The record keeps the sphere in 1/1024 units; the window takes world units.
    for (float& component : sphere) {
        component /= 1024.0f;
    }

    return sphere;
}

// The level's class tables, as moby_set_class (Veldin's func_L01_00445F40) uses them: it keeps a
// moby's class number at +0xAA, the class's slot (0x001FDBD0[class]) at +0x22 and the slot's class
// data (0x001FD180[slot]) at +0x24, which MobyProc draws. 0x001FD9F0 holds each slot's class number.
// Addresses of the loaded level's copies; 0 for none.
struct ClassTables {
    std::uint32_t data = 0;
    std::uint32_t numbers = 0;
};

constexpr std::uint32_t kMobyClassSlot = 0x22;
constexpr std::uint32_t kMobyClassData = 0x24;
constexpr std::uint32_t kClassSlots = 0xF0;

// The class a moby is drawn as: the class of the data at +0x24, when that is another class's slot.
// The game draws a moby as another class by putting that class's slot there and leaving the number
// alone: Veldin's walkers (class 6306) fight as class 7938, the Tyhrranoid in its walker, whose
// skeleton +0x24 then gives (with 6306's animations). Drawn as 6306, its mesh posed by 7938's
// skeleton threw the crest's fins out as long cyan spikes. -1 for its own class.
int drawn_class(
    std::span<const std::uint8_t> ram, std::uint32_t m, int class_id, const ClassTables& tables
) {
    // Without the level's class tables every moby is drawn as its own class.
    if (tables.data == 0 || tables.numbers == 0) {
        return -1;
    }

    const std::uint32_t slot = host::read_guest<std::uint8_t>(ram, m + kMobyClassSlot);
    const std::uint32_t data = host::read_guest<std::uint32_t>(ram, m + kMobyClassData);

    // The data at +0x24 must be the slot's own, or the moby's class number already says how it is
    // drawn.
    if (slot >= kClassSlots || data == 0
        || host::read_guest<std::uint32_t>(ram, tables.data + 4 * slot) != data) {
        return -1;
    }

    const int drawn = host::read_guest<std::int16_t>(ram, tables.numbers + 2 * slot);

    return drawn > 0 && drawn != class_id ? drawn : -1;
}

// Inferno Mode's look (the Inferno crate, crate_break, Veldin's 0x0033C520): the game sets the
// armour worn (0x001426A0) to 4 for a while but loads no pack. hero_mesh_swap (Veldin's 0x00425A08)
// copies the class data of the level's class 0x1F3A, Infernox, over Ratchet's slot instead: its
// packet table (+0x00), counts (+4 to +7) and texture usage (+0x20), with the slot's words at
// 0x00200670 and 0x00200DF0. Ending it re-attaches the loaded pack (armor_attach). The armour kept
// at 0x001D4B60 and the skin byte stay as they were, so while the swap holds he is drawn as
// 0x1F3A, whose export has his skeleton, and not as the pack they name. 0x001FDBD0, the slots by
// class, sits 0xA50 past the slots' data in every level's copy.
constexpr std::int16_t kInfernoClass = 0x1F3A;
constexpr std::uint32_t kClassSlotsByClass = 0xA50;

// Returns true while Inferno Mode's swap holds: Infernox's packet table copied over Ratchet's slot.
bool inferno_look(std::span<const std::uint8_t> ram, const ClassTables& tables) {
    // Without the level's class tables there is no swap to see.
    if (tables.data == 0 || tables.numbers == 0) {
        return false;
    }

    const std::uint32_t slot =
        host::read_guest<std::uint8_t>(ram, tables.data + kClassSlotsByClass + kInfernoClass);

    // A level without Infernox in its slots has no Inferno look.
    if (slot == 0 || slot >= kClassSlots
        || host::read_guest<std::int16_t>(ram, tables.numbers + 2 * slot) != kInfernoClass) {
        return false;
    }

    const std::uint32_t hero = host::read_guest<std::uint32_t>(ram, tables.data);
    const std::uint32_t inferno = host::read_guest<std::uint32_t>(ram, tables.data + 4 * slot);

    // With no class data in either slot, or the same in both, nothing was swapped.
    if (hero == 0 || inferno == 0 || hero == inferno) {
        return false;
    }

    const std::uint32_t packets = host::read_guest<std::uint32_t>(ram, inferno);

    return packets != 0 && host::read_guest<std::uint32_t>(ram, hero) == packets;
}

// The class Ratchet (class 0) is drawn as: Infernox in Inferno Mode, else his skin's or his
// armour's pack, as LoadPlayerDisplayTextures picks it; -1 for pack 0, the level's class 0.
std::int32_t hero_class(std::span<const std::uint8_t> ram, const ClassTables& tables) {
    // Inferno Mode's swap wins over the pack the armour and skin name.
    if (inferno_look(ram, tables)) {
        return kInfernoClass;
    }

    const std::int32_t skin = host::read_guest<std::uint8_t>(ram, kHeroSkin);
    const std::int32_t look = skin != 0 ? skin : host::read_guest<std::int32_t>(ram, kHeroArmour);

    return look > 0 && look < kHeroLooks ? kHeroLookClasses + look : -1;
}

// The palette a moby is drawn with. A class's textures can have several CLUTs (class header byte
// 0xB: its textures in the high nibble, the palettes of each in the low), stored before its
// texture table (+0x20). Byte +0x7E with bit 7 set picks palette (+0x7E >> 4) & 7, which MobyProc
// (multiplayer map 40's copy: the read at 0x0047F670) lists for 0x004784E8 to upload over the
// textures' CLUTs before the moby is drawn. The multiplayer troopers (class 4255, and the part at
// its +0x270, class 4254) set it to their team every frame (0x0040BDB0): pvar +0x2F0 when it is
// 0 (blue) or 1 (red), else the neutral palette 2 (grey; the word at gp-0xD7C). The players'
// heroes take their team's once, as they are spawned (func_L39_00661A40, level 39's code that the
// maps run: bit 7 and the slot's team, settings +0xD0, in the palette bits); the Siege Rangers
// as the troopers (L40_0040A4D0); the profile editor's skin preview its colour (L39_006B7EB0). 0
// for the class's own textures, palette 0, which the export draws them with; the others are the
// export's (extractor/moby_class.py, class_palettes; format 19).
constexpr std::uint32_t kMobyPalette = 0x7E;

// Returns the palette moby `m` is drawn with: 0 for the class's own textures.
[[nodiscard]] int moby_palette(std::span<const std::uint8_t> ram, std::uint32_t m) {
    const unsigned byte = host::read_guest<std::uint8_t>(ram, m + kMobyPalette);

    return (byte & 0x80u) != 0 ? static_cast<int>((byte >> 4) & 7u) : 0;
}

// Returns a moby's matrix: its rotation rows at +0xC0 times `scale`, and its position `pos`;
// none when a row has no length yet.
std::optional<renderer::Mat4> placed_matrix(
    std::span<const std::uint8_t> ram, std::uint32_t m, const renderer::Vec3& pos, float scale
) {
    const renderer::Vec3 r0 = vec3(ram, m + 0xC0);
    const renderer::Vec3 r1 = vec3(ram, m + 0xD0);
    const renderer::Vec3 r2 = vec3(ram, m + 0xE0);

    const auto usable = [](const renderer::Vec3& r) {
        return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2])
               && r[0] * r[0] + r[1] * r[1] + r[2] * r[2] > 1.0e-6f;
    };

    // A rotation row of zero length is a moby not built yet.
    if (!usable(r0) || !usable(r1) || !usable(r2)) {
        return std::nullopt;  // Not built since it was made: nothing to place it by.
    }

    return renderer::Mat4{
        r0[0] * scale,
        r0[1] * scale,
        r0[2] * scale,
        0,
        r1[0] * scale,
        r1[1] * scale,
        r1[2] * scale,
        0,
        r2[0] * scale,
        r2[1] * scale,
        r2[2] * scale,
        0,
        pos[0],
        pos[1],
        pos[2],
        1
    };
}

// Returns a moby's placement from its complete record, none when it has none yet.
std::optional<host::LiveMoby> read_live_moby(
    std::span<const std::uint8_t> ram, std::uint32_t m, const ClassTables& tables
) {
    // A record that is null or runs past main memory is no moby.
    if (m == 0 || m + 0x100 > ram.size()) {
        return std::nullopt;
    }

    const renderer::Vec3 pos = vec3(ram, m + 0x10);
    const float scale = host::read_guest<float>(ram, m + 0x2C);

    // A position or scale that is not sane is a record not built yet.
    if (!std::isfinite(pos[0]) || !std::isfinite(scale) || scale <= 0.0f || scale > 1000.0f) {
        return std::nullopt;
    }

    host::LiveMoby live;

    live.address = m;
    live.class_id = host::read_guest<std::int16_t>(ram, m + kMobyClass);

    // Ratchet (class 0) is drawn by his look's class; any other moby by the class its slot names.
    // Only the single-player levels have class 0. A multiplayer map has none: each player's hero,
    // this console's and the others' alike, is spawned as the class of the skin its slot chose
    // (func_L39_00661A40: D_L39_0047A6C0[settings +0xC0], 22 classes from 5916; NTSC-U's table is
    // D_L39_0047A780), with its team's palette in +0x7E, so the armour and skin globals that
    // hero_class reads, this console's own, are not theirs.
    if (live.class_id == 0) {
        live.model_class = hero_class(ram, tables);
    } else {
        live.model_class = drawn_class(ram, m, live.class_id, tables);
        // Ratchet's byte is his own (his packs' textures, not his class's palettes).
        live.palette = moby_palette(ram, m);
    }

    live.occlusion = host::read_guest<std::uint16_t>(ram, m + 0x36);
    live.world_sphere = moby_sphere(ram, m);

    const auto matrix = placed_matrix(ram, m, pos, scale);

    // A rotation row of zero length is a moby not built yet.
    if (!matrix) {
        return std::nullopt;
    }

    live.matrix = *matrix;

    return live;
}

// A class's bangles, as Going Commando's (game/rac2/profile.cpp): parts of its mesh past its LOD
// lists, which a moby draws by the bits of its bangle word (+0x7C, an s16, which MobyProc copies to
// its job: boot 0x003CBEDC): bit 15 clear, the class's mesh and the bangles of the bits set; set,
// those bangles alone (bangle 0 for none). The export has each bangle as a class of its own
// (extractor/moby_class.py, BANGLE_CLASSES, format 9).
constexpr std::uint32_t kMobyBangles = 0x7C;
constexpr int kBangleClasses = 100000;
constexpr int kBangles = 15;

// Adds `live` to `mobys` once for each part the game draws of it: its class's mesh, its bangles.
void add_drawn_parts(
    std::span<const std::uint8_t> ram,
    const host::LiveMoby& live,
    std::vector<host::LiveMoby>& mobys
) {
    const auto word = host::read_guest<std::int16_t>(ram, live.address + kMobyBangles);

    // A moby with no bangle word, or a class number that is not a real class, draws as itself.
    if (word == 0 || live.class_id <= 0) {
        mobys.push_back(live);
        return;
    }

    // The bangles of the class it is drawn as (read_live_moby's drawn_class).
    const int owner = live.model_class > 0 ? live.model_class : live.class_id;
    unsigned mask = static_cast<std::uint16_t>(word) & 0x7FFFu;

    // With bit 15 set only the bangles draw (bangle 0 for none); clear, the mesh draws too.
    if (word < 0) {
        mask = std::max(mask, 1u);
    } else {
        mobys.push_back(live);
    }

    // Each bangle bit set adds that bangle as a part of its own.
    for (int bangle = 0; bangle < kBangles; ++bangle) {
        // Only the bangles the word's bits name are drawn.
        if ((mask & (1u << bangle)) != 0) {
            host::LiveMoby part = live;

            part.model_class = kBangleClasses + owner * 16 + bangle;
            part.model_only = true;
            mobys.push_back(part);
        }
    }
}

// Returns the low byte of the word at `address` as a colour channel from 0 to 1.
float colour_byte(std::span<const std::uint8_t> ram, std::uint32_t address) {
    return static_cast<float>(host::read_guest<std::uint32_t>(ram, address) & 0xFF) / 255.0f;
}

// Reads the camera's position and axes, and what MobyProc tests each moby's distance against,
// into `s`.
void read_camera(std::span<const std::uint8_t> ram, const Addresses& a, host::GameState& s) {
    s.camera_position = vec3(ram, a.camera_rows - kEyeBeforeRows);
    s.forward = vec3(ram, a.camera_rows);
    s.left = vec3(ram, a.camera_rows + 0x10);
    s.up = vec3(ram, a.camera_rows + 0x20);

    // What MobyProc tests each moby's distance against (host::moby_proc_distance_fade): the view
    // matrix's third column, the near plane and the cap.
    if (a.moby_cap != 0) {
        host::GameState::MobyView moby_view;
        const std::uint32_t view = a.camera_rows - kViewBeforeRows;

        // The view matrix's third column, one row at a time.
        for (int i = 0; i < 3; ++i) {
            moby_view.depth_axis[static_cast<std::size_t>(i)] =
                host::read_guest<float>(ram, view + 0x08 + 0x10 * i);
        }

        moby_view.near_plane = host::read_guest<float>(ram, a.view_context + kNearPlane);
        moby_view.draw_cap = host::read_guest<std::int32_t>(ram, a.moby_cap);
        s.moby_view = moby_view;
    }
}

// Reads the field of view and the focal lengths into `s`, each only when it is in a sane range.
void read_lens(std::span<const std::uint8_t> ram, const Addresses& a, host::GameState& s) {
    const float tx = host::read_guest<float>(ram, a.view_context + kTanX);
    const float ty = host::read_guest<float>(ram, a.view_context + kTanY);

    // Tangents outside a sane range are a view context not set yet; the window keeps its default.
    if (tx > 0.05f && tx < 10.0f && ty > 0.05f && ty < 10.0f) {
        s.tan_half_fov_x = tx;
        s.tan_half_fov_y = ty;
    }

    const float fx = host::read_guest<float>(ram, a.view_context + kFocalX) * 32.0f;
    const float fy = host::read_guest<float>(ram, a.view_context + kFocalY) * 32.0f;

    // Focal lengths outside a sane range are a view context not set yet; the window keeps its
    // default.
    if (fx > 16.0f && fx < 4096.0f && fy > 16.0f && fy < 4096.0f) {
        s.focal_x = fx;
        s.focal_y = fy;
    }
}

// Reads the fog's colour and distances and the background colour into `s`.
void read_fog(std::span<const std::uint8_t> ram, const Addresses& a, host::GameState& s) {
    // The fog colour's three channels, one word each.
    for (std::uint32_t c = 0; c < 3; ++c) {
        s.fog_colour[c] = colour_byte(ram, a.view_context + kFogColour + 4 * c);
    }

    s.fog_near = host::read_guest<float>(ram, a.view_context + kFogNear);
    s.fog_far = host::read_guest<float>(ram, a.view_context + kFogFar);
    s.fog_near_f = host::read_guest<float>(ram, a.view_context + kFogNearF);
    s.fog_far_f = host::read_guest<float>(ram, a.view_context + kFogFarF);
    std::array<float, 3> background{};

    // The background colour's three channels, one word each.
    for (std::uint32_t c = 0; c < 3; ++c) {
        background[c] = colour_byte(ram, a.view_context + kBackground + 4 * c);
    }

    s.background_colour = background;
}

// Appends the drawn parts of each live moby of the program's moby table to `mobys`; nothing when
// the table is empty, out of memory or not whole records.
void read_moby_table(
    std::span<const std::uint8_t> ram,
    const Addresses& a,
    const ClassTables& tables,
    std::vector<host::LiveMoby>& mobys
) {
    // The table starts at the word before moby_first (the mobys the level places); moby_first is
    // where the spawned ones begin, as in Going Commando.
    const auto ram_size = static_cast<std::uint32_t>(ram.size());
    auto first = openrac_guest_ram_address_for_size(
        host::read_guest<std::uint32_t>(ram, a.moby_first), ram_size
    );

    const auto end = openrac_guest_ram_address_for_size(
        host::read_guest<std::uint32_t>(ram, a.moby_end), ram_size
    );
    const auto start = openrac_guest_ram_address_for_size(
        host::read_guest<std::uint32_t>(ram, a.moby_first - 4), ram_size
    );

    // The table's start is used when it lines up with moby_first on whole records.
    if (start != 0 && start < first && (first - start) % 0x100 == 0) {
        first = start;
    }

    // A table that is empty, out of memory or not whole records has no mobys to read.
    if (first == 0 || end <= first || end > ram.size() || (end - first) % 0x100 != 0) {
        return;
    }

    // Each 0x100-byte record of the table.
    for (std::uint32_t m = first; m < end; m += 0x100) {
        // A state with its sign bit set is no moby any more (deleted, or the end of the used part).
        if (host::read_guest<std::uint8_t>(ram, m + 0x20) >= 0x80) {
            continue;
        }

        // A record not built yet is left out.
        if (const auto live = read_live_moby(ram, m, tables)) {
            add_drawn_parts(ram, *live, mobys);
        }
    }
}

// Reads the camera, the view, the fog and the live mobys of the program at `a`.
host::GameState read_game_state(
    std::span<const std::uint8_t> ram, const Addresses& a, const ClassTables& tables
) {
    host::GameState s;

    read_camera(ram, a, s);
    read_lens(ram, a, s);
    read_fog(ram, a, s);
    read_moby_table(ram, a, tables, s.mobys);

    return s;
}

// The classes enhanced lighting's rim marks as gameplay subjects, as Going Commando's
// (game/rac2/profile.cpp kEssentialMobys): the hero, the crates crate_update runs (0x1F4 to 0x200,
// func_L01_0033AC78) and the ammo pickups (0xAE0 placed, 0xCDB from crates, func_L01_0030EAE8).
bool essential_moby(int class_id) {
    return class_id == 0 || (class_id >= 0x1F4 && class_id <= 0x200) || class_id == 0xAE0
           || class_id == 0xCDB;
}

// The scene of the loading screen the game chose, 0 to kShipScene (host/tools.c).
extern "C" int rac3_loading_scene(void);
constexpr int kShipScene = 5;

// His ship's paint job: texture_slot_load (frontbin func_00398C80, Veldin's 0x00425E10) loads paint
// n of 32 (ship_config bits 16-20) over the ship's picture and keeps n at 0x0016C5B0 (sw s0,
// 0x30 of 0x0016C580, on both discs); the export writes every paint (extractor/port.py
// "ship_paints", levels format 15).
constexpr std::uint32_t kShipPaint = 0x0016C5B0;
constexpr std::int32_t kShipPaints = 32;

// Clank's skin: clank_texture_load (Veldin's 0x00425FE0) loads skin n over his picture, 0 his own
// and 1 the secret agent's suit, which Holostar Studios and the cheats menu ask for, and keeps n at
// 0x001D4BA0 (-1 before the first load), on both discs; the export writes both (extractor/port.py
// "clank_skins", levels format 15).
constexpr std::uint32_t kClankSkin = 0x001D4BA0;
constexpr std::int32_t kClankSkins = 2;

// The game's profile: its memory read by program, and the display list it sends.
class Profile final : public host::GameProfile {
public:
    // Builds the profile over `release`'s addresses, kept by reference.
    explicit constexpr Profile(const Release& release) : m_release(release) {}

    [[nodiscard]] host::GameState read_state(
        std::span<const std::uint8_t> ram, int level
    ) const override {
        return read_game_state(ram, addresses(level), class_tables());
    }

    [[nodiscard]] std::optional<host::LiveMoby> read_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby
    ) const override {
        return read_live_moby(ram, moby, class_tables());
    }

    // With its bangles (add_drawn_parts).
    void add_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby, std::vector<host::LiveMoby>& mobys
    ) const override {
        // A record not built yet adds nothing.
        if (const auto live = read_live_moby(ram, moby, class_tables())) {
            add_drawn_parts(ram, *live, mobys);
        }
    }

    // MobyProc leaves a moby past its draw distance (+0x32, at most the program's cap) undrawn and
    // fades it over the last 16 units, Going Commando's instructions (boot 0x003CBB90).
    std::optional<std::uint8_t> moby_distance_fade(
        const std::uint8_t* moby, const host::GameState& state
    ) const override {
        return host::moby_proc_distance_fade(moby, state);
    }

    [[nodiscard]] bool sends_display_list() const override { return true; }

    // The pause menu's Skins page draws its armour preview (MobyProc on a list of its own, four
    // mobys at 0x00583000) over its panels, as Going Commando's Ship Shack draws its ship: the 2D
    // before the first such moby goes under it. Without the split the kept frame and the panels
    // were drawn over the preview and its box stayed empty.
    [[nodiscard]] bool own_mobys_split_the_2d() const override { return true; }

    // A moby the game draws with a camera of its own into a buffer narrower than the picture goes
    // into that texture, as Going Commando's cockpit screen draws Fizzwidget: Starship Phoenix's
    // opening has Sasha on the comm link, drawn into a buffer with a camera of its own. Placed in
    // the world she stood in front of the ship's exterior and in the hangar.
    [[nodiscard]] bool own_mobys_into_narrow_buffers() const override { return true; }

    // The levels are extracted for the port (extractor/extract.py port: --levels), and drawn natively
    // from them (host/render.c). The boot program's title and menus draw no world: a picture.
    [[nodiscard]] bool has_levels() const override { return true; }

    [[nodiscard]] bool has_title_world() const override { return false; }

    // The loading screen (the boot program in mode 6, 0x003C3BB8) draws the ship's scene's mobys of
    // the boot program's table through MobyProc's draw side (host/render.c): their classes are the
    // scene pack's, exported as level 97 (extractor/level.py load_wad_loading). The trips to and
    // from some levels have scenes of their own (rac3_loading_scene), exported before it.
    [[nodiscard]] int loading_world() const override {
        constexpr int kShipWorld = 97;

        return kShipWorld - kShipScene + rac3_loading_scene();
    }

    // Only menu flights supply a water mesh. The game draws moving water during play.
    [[nodiscard]] LevelGeometryPreparer backdrop_geometry_preparer() const override {
        return prepare_backdrop;
    }

    // Level 39 owns the multiplayer menus. Its world is optional (host/mp_backdrop_menu.c).
    [[nodiscard]] bool level_is_menus(int number) const override { return number == 39; }

    // The front end's menus are 2D alone (the picture behind them is a 2D record, picture.c): no
    // world camera, so its ticks get the frames between ticks by this, the 2D the tick recorded
    // drawn again at the player's frame rate, as Going Commando's menus get them for their camera.
    [[nodiscard]] bool frames_between_without_camera() const override { return true; }

    // The buffer the frame is drawn in: block 0x1E00 (FBP 0xF0, the front end's register packet at
    // 0x00142120), past the 512-line display buffer, as PAL Going Commando's. Not where the
    // display's size puts it (0x1000): taken for an off-screen target, the frame was drawn as a
    // square and copied into the picture's middle, and what spans the whole window in a picture
    // wider than 4:3 (the clears, the menu's darkening, the background's sides) stopped at its
    // edges.
    [[nodiscard]] std::uint32_t draw_buffer_block() const override {
        return m_release.draw_buffer_block;
    }

    // Going Commando's: the frames at +0x40, the sequences at +0x42, the keys at +0x58 and the
    // pose layer link at +0x50 (structs/moby.h; MobyProc reads them there).
    [[nodiscard]] std::uint32_t moby_anim_fields() const override { return 0x40; }

    // Going Commando's pose layers: the joint records sit at +0x10 (moby_anim_layer_new
    // func_L01_00439CB8, moby_pose_build func_L01_0043E8D0), not keys; a layer blending from a
    // snapshot points its record slot at the snapshot.
    [[nodiscard]] bool moby_layer_records() const override { return true; }

    // The glow word MobyProc copies to its job: +0x78 (boot 0x003CCD38, lw a2 0x78($fp)), as Going
    // Commando's; the bangles' word is +0x7C there too (0x003CBEDC).
    [[nodiscard]] std::uint32_t moby_glow_word() const override { return 0x78; }

    // The update function at +0x64, the pvars at +0x68 and the rotation (angles x, y, z) at
    // +0xF0, as Going Commando's (host/play.c; rac3-decomp's structs/moby.h: update, pvar and
    // rotation), where Ratchet & Clank's are +0x74, +0x78 and +0x40.
    [[nodiscard]] std::uint32_t moby_update() const override { return 0x64; }

    [[nodiscard]] std::uint32_t moby_pvars() const override { return 0x68; }

    [[nodiscard]] std::uint32_t moby_rotation() const override { return 0xF0; }

    // The hero's record, D_001A4BE0 (the hero code's base: his position at +0x80, 0x001A4C60),
    // whose short at +0x36E counts the updates off the ground (D_001A4F4E, hero_air_frames; read
    // as lh 0x36E in the levels' hero code).
    [[nodiscard]] std::uint32_t hero_state() const override { return 0x001A4BE0u; }

    [[nodiscard]] std::uint32_t hero_air_frames() const override { return 0x36E; }

    // The mobys' shadows are Going Commando's (game/rac2/profile.cpp): shadow volumes that MobyProc
    // queues for the mobys with mode 0x400 and a slab across their up axis (+0x70 the offset, +0x74
    // the half thickness), which the port's MobyProc (host/render.c) does not queue: the window
    // draws them from the moby. MobyProc copies the four directions to the scratchpad's +0x3300
    // from the loaded level's copy of Going Commando's 0x1B1B90: Veldin's 0x001E0070 (MobyProc
    // 0x00441C8C; slot 0 aimed by 0x0043AB98, Going Commando's func_0029FFB8), the multiplayer
    // maps' 0x002935A0 (level 39's MobyProc, 0x005B26DC).
    [[nodiscard]] std::uint32_t shadow_directions() const override {
        const int program = openrac_guest_overlay();

        // The multiplayer maps read level 39's copy, relocated to the map loaded.
        if (program >= kFirstMultiplayer && program < static_cast<int>(std::size(kPal.levels))) {
            return openrac_relocate_level_data(
                kFirstMultiplayer, m_release.multiplayer_shadow_directions
            );
        }

        // The single-player levels read Veldin's copy, relocated to the level loaded.
        if (program >= 1 && program < kFirstMultiplayer) {
            return openrac_relocate_level_data(1, m_release.veldin_shadow_directions);
        }

        return m_release.veldin_shadow_directions;  // no level: the window reads none
    }

    [[nodiscard]] bool shadow_slab_on_up_axis() const override { return true; }

    // The light bank MobyProc sends to the scratchpad (toSPR, 0x50 quadwords: 16 directional sets,
    // then 8 point lights), Going Commando's D_001C2740 (21c7d4f03): filled from the gameplay file
    // and changed at run time (set 13 the bolts' gold, 1.0 0.8 0.0). Each program has its own copy
    // (boot MobyProc 0x003CB8F8, Veldin's 0x00441CD8, level 39's 0x005B272C), which the boot
    // program's address does not relocate to: the loaded program's, by its level, as
    // shadow_directions.
    [[nodiscard]] std::uint32_t light_bank() const override {
        const int program = openrac_guest_overlay();

        // The multiplayer maps read level 39's copy, relocated to the map loaded.
        if (program >= kFirstMultiplayer && program < static_cast<int>(std::size(kPal.levels))) {
            return openrac_relocate_level_data(kFirstMultiplayer, m_release.multiplayer_light_bank);
        }

        // The single-player levels read Veldin's copy, relocated to the level loaded.
        if (program >= 1 && program < kFirstMultiplayer) {
            return openrac_relocate_level_data(1, m_release.veldin_light_bank);
        }

        return m_release.boot_light_bank;  // the boot program and frontbin
    }

    // The occlusion mask MobyProc tests each moby's word (+0x36) against: a level program's is
    // Veldin's 0x001EA840 relocated (tools.c, the front end's occlusion), the boot program's its own,
    // D_00227480 (NTSC-U's D_00227500), which its UpdateOcclusion (0x00386B10) sets all visible
    // outside a cell. The loading screen between planets is the boot program's (mode 6, its
    // MobyProc at 0x003CB8F8): culled by the levels' copy, unloaded and zero there, every part of
    // the ship (word 0x7F80, "always") was left out, and only its engines' effects were drawn.
    [[nodiscard]] std::uint32_t occlusion_mask() const override {
        const int program = openrac_guest_overlay();

        // The multiplayer maps test against level 39's mask, relocated to the map loaded.
        if (multiplayer()) {
            // A map's: level 39's mask (MobyProc's group masks, 0x0025F580), relocated.
            return openrac_relocate_level_data(kFirstMultiplayer, m_release.multiplayer_occlusion);
        }

        // A single-player level's mask is the front end's own relocated copy, so none is named
        // here.
        if (program >= 1 && program < static_cast<int>(std::size(kPal.levels))) {
            return 0;  // a level's, the front end's relocated
        }

        return m_release.boot_occlusion;  // the boot program and frontbin
    }

    // The loaded level's class tables (read_live_moby): Veldin's, relocated as shadow_directions.
    // The class numbers sit at the same distance past the slots' data in every level's copy. The
    // multiplayer maps keep theirs elsewhere (level 40's 0x0026DD80): not read, their mobys are
    // drawn by their numbers.
    [[nodiscard]] ClassTables class_tables() const {
        const int program = openrac_guest_overlay();

        // Only the single-player levels' class tables are read; the boot program and the maps have
        // none here.
        if (program < 1 || program >= kFirstMultiplayer) {
            return {};
        }

        const std::uint32_t data = openrac_relocate_level_data(1, m_release.veldin_class_data);

        return {data, data + (m_release.veldin_class_numbers - m_release.veldin_class_data)};
    }

    // MobyProc lights each moby by the bank's point lights in reach as a third light, and the
    // terrain pass adds them (Veldin's 0x004B27B8 stands where Going Commando's
    // PatchTfragVertexLighting, func_002F0468, does): Going Commando's 968b9d4b0 and 4b309652b.
    [[nodiscard]] scene::PointLightRules point_light_rules() const override {
        return scene::PointLightRules::ByLuminance;
    }

    // The gameplay subjects enhanced lighting gives its rim (Going Commando's 3741a2d76).
    [[nodiscard]] bool gameplay_essential(int class_id) const override {
        return essential_moby(class_id);
    }

    // The paint job on his ship and Clank's skin, the ones the game loaded: the scene binds those
    // pictures.
    [[nodiscard]] scene::TextureVariants texture_variants(
        std::span<const std::uint8_t> ram
    ) const override {
        return {
            scene::known_variant(host::read_guest<std::int32_t>(ram, kShipPaint), kShipPaints),
            scene::known_variant(host::read_guest<std::int32_t>(ram, kClankSkin), kClankSkins)
        };
    }

    [[nodiscard]] bool hero_shadow_in_sets() const override { return true; }

    // A level's game mode (host/tools.c): 2 a level's scene, as Going Commando numbers them and
    // hero_camera_allowed refuses the hero camera in; 4 the overlay modes (the pause menus and the
    // quick-select pause, overlay_update), over the world as it was paused.
    [[nodiscard]] std::optional<std::uint32_t> cutscene_mode() const override { return 2; }

    [[nodiscard]] std::optional<std::uint32_t> pause_mode() const override { return 4; }

    // A frame between ticks moves each effect quad and particle that carries an id (PartProc's
    // pool slot, host/render.c) part way from its last tick's place, with the mobys' fraction, as
    // Going Commando's.
    [[nodiscard]] bool interpolates_effect_quads() const override { return true; }

    // The ties' and shrubs' words, named in Veldin's program and relocated to the loaded level's
    // copy (scenery_matrices_level): the ties' matrices gp + 0x462C and records gp + 0x4624 (the
    // tie colour pass 0x004B6ED0 and TieProc 0x004B3590, at Going Commando's gp + 0x31CC and
    // + 0x31C4's instructions), the shrubs' matrices gp + 0x4520 and records gp + 0x4518 (LightShrubs
    // 0x004A75E0 and ShrubProc 0x004A5A60, Going Commando's gp + 0x30B0 and + 0x30A8). Veldin's
    // $gp is 0x001DC8B0 (MobyProc's cap, $gp + 0x37A0, is 0x001E0050). The rest is where Going
    // Commando keeps it from those words: CullAndEmitTfrags (0x004B1800) reads the terrain's
    // records and count at gp + 0x45E0 and + 0x45E4 and its far cap at gp + 0x4610, ShrubProc its
    // cap at gp + 0x4528; TieProc's cap, gp + 0x4664, is 0x40 past the records' word, not 0x48.
    // The scenery the window draws is culled by them as the game's draw distance says.
    // The multiplayer maps keep theirs in level 39's copy of the same code (the tie pass
    // func_L39_005F62A0 reads the ties' matrices at 0x0024C9EC; paired with Veldin's instruction by
    // instruction), relocated to the map loaded.
    [[nodiscard]] std::array<std::uint32_t, 4> scenery_matrices() const override {
        return multiplayer() ? m_release.multiplayer_scenery_matrices : m_release.scenery_matrices;
    }

    [[nodiscard]] int scenery_matrices_level() const override {
        return multiplayer() ? kFirstMultiplayer : 1;
    }

    [[nodiscard]] std::uint32_t tie_cap_after_records() const override { return 0x40; }

    // TieProc (Veldin 0x004B3590, level 39 0x005F6640) and ShrubProc (0x004A5A60, 0x005EDE90) read
    // their class tables, their counts beside the words above and the frame counter ($gp + 0x3098,
    // level 39's $gp + 0x3A08).
    [[nodiscard]] std::array<std::vector<std::array<float, 2>>, 2> scenery_sway(
        std::span<const std::uint8_t> ram, int level
    ) const override {
        const auto word = [from = scenery_matrices_level()](std::uint32_t address) {
            return openrac_relocate_level_data(from, address);
        };
        const auto& [tie_classes, shrub_classes, frames] =
            multiplayer() ? m_release.multiplayer_sway : m_release.veldin_sway;
        const auto [tie_blocks, shrub_blocks, tie_records, shrub_records] = scenery_matrices();

        return host::scenery_sway(
            ram,
            {
                .tie_classes = word(tie_classes),
                .tie_globals = word(tie_records) - 4,
                .shrub_classes = word(shrub_classes),
                .shrub_globals = word(shrub_records) - 8,
                .frames = word(frames),
                .eye = addresses(level).camera_rows - kEyeBeforeRows,
            },
            host::kRac3TieSway
        );
    }

    // The pad's read (boot 0x003A31C8): |byte - 0x7F| from 0x30, over 76, as Going Commando's.
    [[nodiscard]] std::array<int, 2> stick_dead_zone() const override { return {0x30, 0x4C}; }

private:
    // A multiplayer map (40 and up) is loaded: level 39's copies of the engine, relocated.
    // True while a multiplayer map is loaded: the levels past 39, which is the menus.
    static bool multiplayer() {
        const int program = openrac_guest_overlay();

        return program > kFirstMultiplayer && program < static_cast<int>(std::size(kPal.levels));
    }

    // Returns the addresses of program `level`, or the boot program's for frontbin and a level with
    // none.
    [[nodiscard]] const Addresses& addresses(int level) const {
        return level >= 0 && static_cast<std::size_t>(level) < std::size(m_release.levels)
                       && m_release.levels[level].camera_rows != 0
                   ? m_release.levels[level]
                   : m_release.boot;  // the boot program, and frontbin (kFrontbinOverlay)
    }

    // The release's addresses, a constant that outlives the profile.
    const Release& m_release;
};

static_assert(kFrontbinOverlay >= static_cast<int>(std::size(kPal.levels)));

// NTSC-U's (SCUS-97353, port/game/rac3-ntsc): the boot program's globals renamed by rac3-decomp's
// config/us/names.tsv (D_00222420 is NTSC-U's D_002224A0, D_00225900 D_00225980, D_001DA4A0
// D_001DA520; the cap 0x2C past moby_end as in every PAL program), each level's from the same
// instruction of the same code as PAL's (trespasser/translator/match/rac3_level_pairs.py: every value below was
// formed by the NTSC-U twin of a function forming PAL's, all places agreeing). Levels 54 and 55,
// NTSC-U's own split-screen maps, are builds of 44 and 45 linked higher, their data where those
// have it, as PAL's 50-53 are of 40-43.
// clang-format off
constexpr Release kUs{
    {0x002224A0, 0x00225980, 0x001DA524, 0x001DA520, 0x001DA550},
    {
    {},  // 0: no program
    {0x001E2A60, 0x001E7600, 0x001E00A4, 0x001E00A0, 0x001E00D0},  // 1 Veldin
    {0x001E1320, 0x001E5EC0, 0x001DEA24, 0x001DEA20, 0x001DEA50},  // 2
    {0x001E24E0, 0x001E7080, 0x001DFA24, 0x001DFA20, 0x001DFA50},  // 3
    {0x001E2860, 0x001E7400, 0x001DFE24, 0x001DFE20, 0x001DFE50},  // 4
    {0x001E2720, 0x001E72C0, 0x001DFC24, 0x001DFC20, 0x001DFC50},  // 5
    {0x001E16A0, 0x001E6240, 0x001DEDA4, 0x001DEDA0, 0x001DEDD0},  // 6
    {0x001E1E60, 0x001E6A00, 0x001DF424, 0x001DF420, 0x001DF450},  // 7
    {0x001E1CE0, 0x001E6880, 0x001DF224, 0x001DF220, 0x001DF250},  // 8
    {0x001E2BA0, 0x001E7740, 0x001E0124, 0x001E0120, 0x001E0150},  // 9
    {0x001E1BE0, 0x001E6780, 0x001DF324, 0x001DF320, 0x001DF350},  // 10
    {0x001E1720, 0x001E62C0, 0x001DEE24, 0x001DEE20, 0x001DEE50},  // 11
    {0x001E27A0, 0x001E7340, 0x001DFDA4, 0x001DFDA0, 0x001DFDD0},  // 12
    {0x001E2160, 0x001E6D00, 0x001DF624, 0x001DF620, 0x001DF650},  // 13
    {0x001E20E0, 0x001E6C80, 0x001DF724, 0x001DF720, 0x001DF750},  // 14
    {},  // 15: no program
    {0x001E2B20, 0x001E76C0, 0x001E0164, 0x001E0160, 0x001E0190},  // 16
    {0x001E1920, 0x001E64C0, 0x001DF0A4, 0x001DF0A0, 0x001DF0D0},  // 17
    {0x001E2AE0, 0x001E7680, 0x001E0124, 0x001E0120, 0x001E0150},  // 18
    {0x001E20A0, 0x001E6C40, 0x001DF724, 0x001DF720, 0x001DF750},  // 19
    {0x001E2E20, 0x001E79C0, 0x001E02A4, 0x001E02A0, 0x001E02D0},  // 20
    {0x001E1720, 0x001E62C0, 0x001DEE24, 0x001DEE20, 0x001DEE50},  // 21
    {0x001E2AA0, 0x001E7640, 0x001DFDA4, 0x001DFDA0, 0x001DFDD0},  // 22
    {0x001E1A60, 0x001E6600, 0x001DF1E4, 0x001DF1E0, 0x001DF210},  // 23
    {0x001E21A0, 0x001E6D40, 0x001DF524, 0x001DF520, 0x001DF550},  // 24
    {},  // 25: no program
    {0x001E2860, 0x001E7400, 0x001DFEA4, 0x001DFEA0, 0x001DFED0},  // 26
    {0x001E1620, 0x001E61C0, 0x001DED24, 0x001DED20, 0x001DED50},  // 27
    {0x001E14E0, 0x001E6080, 0x001DECA4, 0x001DECA0, 0x001DECD0},  // 28
    {0x001E2520, 0x001E70C0, 0x001DFB24, 0x001DFB20, 0x001DFB50},  // 29
    {0x001E2260, 0x001E6E00, 0x001DF724, 0x001DF720, 0x001DF750},  // 30
    {0x001E2460, 0x001E7000, 0x001DF824, 0x001DF820, 0x001DF850},  // 31
    {0x001E2BE0, 0x001E7780, 0x001DFE24, 0x001DFE20, 0x001DFE50},  // 32
    {0x001E28E0, 0x001E7480, 0x001DFBA4, 0x001DFBA0, 0x001DFBD0},  // 33
    {0x001E2460, 0x001E7000, 0x001DF824, 0x001DF820, 0x001DF850},  // 34
    {0x001E25A0, 0x001E7140, 0x001DF924, 0x001DF920, 0x001DF950},  // 35
    {0x001E27A0, 0x001E7340, 0x001DFB24, 0x001DFB20, 0x001DFB50},  // 36
    {},  // 37: no program
    {},  // 38: no program
    {0x0024DF20, 0x0025D7C0, 0x0024C064, 0x0024C060, 0},  // 39 multiplayer menu
    {0x0024A0E0, 0x00259A80, 0x002485E4, 0x002485E0, 0},  // 40
    {0x0024A220, 0x00259BC0, 0x002487E4, 0x002487E0, 0},  // 41
    {0x0024A120, 0x00259AC0, 0x002486E4, 0x002486E0, 0},  // 42
    {0x00249FA0, 0x00259940, 0x00248564, 0x00248560, 0},  // 43
    {0x00249FE0, 0x00259980, 0x002485E4, 0x002485E0, 0},  // 44
    {0x00249FA0, 0x00259940, 0x00248564, 0x00248560, 0},  // 45
    {0x00249B60, 0x00259500, 0x00248164, 0x00248160, 0},  // 46
    {0x00249CA0, 0x00259640, 0x00248264, 0x00248260, 0},  // 47
    {0x00249CE0, 0x00259680, 0x00248264, 0x00248260, 0},  // 48
    {0x00249C60, 0x00259600, 0x00248264, 0x00248260, 0},  // 49
    {0x0024A0E0, 0x00259A80, 0x002485E4, 0x002485E0, 0},  // 50
    {0x0024A220, 0x00259BC0, 0x002487E4, 0x002487E0, 0},  // 51
    {0x0024A120, 0x00259AC0, 0x002486E4, 0x002486E0, 0},  // 52
    {0x00249FA0, 0x00259940, 0x00248564, 0x00248560, 0},  // 53
    {0x00249FE0, 0x00259980, 0x002485E4, 0x002485E0, 0},  // 54 (44 linked 0x11000 higher, its data where 44 has it, as 50-53 are 40-43)
    {0x00249FA0, 0x00259940, 0x00248564, 0x00248560, 0},  // 55 (45, as 54)
    },
    0x001E00F0,
    0x002936A0,
    {0x001E0F5C, 0x001E0E50, 0x001E0F54, 0x001E0E48},
    {0x0024CAEC, 0x0024CA00, 0x0024CAE4, 0x0024C9F8},
    0x0025F680,
    {0x0023C580, 0x002384F0, 0x001DF9C8},
    {0x002BA540, 0x002B6B20, 0x0024BAC8},
    0x1E80,
    0x002FF280,
    0x001F17C0,
    0x002664C0,
    0x00227500,
    0x001FD200,
    0x001FDA70,
};
// clang-format on

// The one instance per disc, a constant for the program's life.
// The two releases' profiles, which game_profile picks between.
const Profile kPalProfile{kPal};
const Profile kUsProfile{kUs};

}  // namespace
}  // namespace openrac::game::rac3

namespace openrac::host {

const GameProfile& game_profile(std::string_view game) {
    // The disc's program id picks its tables; any other id reads as PAL.
    if (game == "rac3-ntsc") {
        return game::rac3::kUsProfile;
    }

    return game::rac3::kPalProfile;
}

}  // namespace openrac::host
