// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Going Commando's profiles (game/common/profile.h), one per disc: USA v1.01 (SCUS-97268), PAL
// (SCES-51607) and USA v2.00 (SCUS-97268, Greatest Hits). The camera, the fog and the live mobys
// read from game memory, by program (the boot's and each level's copy of the engine's globals), and
// the frame shown being the display list it sends through VIF1 DMA, without Ratchet & Clank's two
// alternating list buffers. Each disc's addresses are its table (Release): v1.01's below, the other
// releases' in profile_releases.h, carried from v1.01's by port/trespasser/translator/match/release_carry.py. The
// fields' offsets are v1.01's on every disc: the functions that read them are the same code there
// (release_carry.json). It defines game_profile() for openrac-rac2-ntsc, -pal and -ntsc2.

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
#include <utility>
#include <vector>

#include "draw_distance_lists.h"
#include "game/common/draw_distance_list.h"
#include "game/common/guest_read.h"
#include "game/common/lib/effect_texture.h"
#include "game/common/moby_proc.h"
#include "game/common/scenery_sway.h"
#include "openrac/guest.h"
#include "polaris/core/math.h"

namespace openrac::game::rac2 {
namespace {

// The level number of Oozla, whose clouds and sun get defaults below (assumed).
constexpr int kOozlaLevel = 1;

// Each program's copy of the engine's globals. Every value was read from the instructions of that
// program's copy of the same function, as levels' copies differ only in addresses:
// - camera_rows: BuildViewMatrices (func_00279D18) keeps it in $s2: the camera's rotation rows
//   forward, left, up. The camera block is 0x370 before it and the eye at its +0x140, 0x230 before
//   the rows (what the function scales by 1024 for the view context).
// - view_context: UpdateFog (func_00279FF0): the block UpdateViewContext fills.
// - moby_first, moby_end: CreateMoby (func_0029EFD0) walks the spawned mobys between them.
//
// MobyProc (func_002A4E68; each level's copy, level 1's func_L01_0030DB30) reads the same block:
// the camera block 0x370 before camera_rows (lqc2 its +0x140, the eye, and its rows +0x00..+0x20,
// the view matrix), the near plane at view_context + 0xA0, and its cap on a moby's draw distance,
// the word 0x10 past moby_end (lw s7 from $gp; checked in every program of USA v1.01).
struct Addresses {
    std::uint32_t camera_rows;
    std::uint32_t view_context;
    std::uint32_t moby_first;
    std::uint32_t moby_end;
};

// Where the eye and the camera block sit before camera_rows, and the draw-distance cap past
// moby_end (seen in game code: func_00279D18, func_002A4E68).
constexpr std::uint32_t kEyeBeforeRows = 0x230;
constexpr std::uint32_t kViewBeforeRows = 0x370;
constexpr std::uint32_t kMobyCapPastEnd = 0x10;

// Terrain that shows only from near (host::NearTerrain). Yeedil (level 20): a strip of a far
// room's ceiling, seven pieces at z 546. The level's occlusion data shows it from the landing pads,
// where it hangs in the sky beside the tower, on the console too (measured: PCSX2). The camera
// cells that see it are less than 300 units away inside the room and over 450 outside (measured).
constexpr std::array<host::NearTerrain, 1> kNearTerrain{
    host::NearTerrain{20, {236.0f, 560.0f, 540.0f}, {253.0f, 742.0f, 550.0f}, 400.0f}
};

// One disc's addresses: the engine's globals by program, and the executable's words the profile
// reads (each named where the profile reads it, below).
struct Release {
    // The boot program's globals.
    Addresses boot;
    // Each level's program's globals, by level number; zeros for no level.
    Addresses levels[31];
    // The word with the last loaded armour's pack (kHeroLookClasses).
    std::uint32_t armour;
    // The four flags that load another pack, each with the pack it loads.
    std::array<std::pair<std::uint32_t, std::int32_t>, 4> look_flags;
    // The word with the wrench's loaded pack (kWrenchClass).
    std::uint32_t wrench_form;
    // The word with the ship's hull number (kShipClass).
    std::uint32_t ship_body;
    // The word with the ship's paint job number (kShipPaints).
    std::uint32_t ship_paint;
    // The words with the ties' and shrubs' matrices and records (scenery_matrices).
    std::array<std::uint32_t, 4> scenery_matrices;
    // The ties' and the shrubs' tables of class pointers and the frame counter (scenery_sway).
    std::array<std::uint32_t, 3> sway;
    // The hero's shadow's four directions (shadow_directions).
    std::uint32_t shadow_directions;
    // The hero's record (hero_state).
    std::uint32_t hero_state;
};

// USA v1.01's, as the decompilation names them.
// clang-format off
constexpr Release kNtsc{
    {0x001B5570, 0x001B9040, 0x001B1B60, 0x001B1B64},
    {
    {0x001B8FF0, 0x001BD2C0, 0x001B1EA0, 0x001B1EA4},  // 0
    {0x001B96F0, 0x001BD9C0, 0x001B2560, 0x001B2564},  // 1
    {0x001BA730, 0x001BEA00, 0x001B35A0, 0x001B35A4},  // 2
    {0x001B9BB0, 0x001BDE80, 0x001B2A20, 0x001B2A24},  // 3
    {0x001B98B0, 0x001BDB80, 0x001B24E0, 0x001B24E4},  // 4
    {0x001B98F0, 0x001BDBC0, 0x001B2520, 0x001B2524},  // 5
    {0x001B9A70, 0x001BDD40, 0x001B2820, 0x001B2824},  // 6
    {0x001B9430, 0x001BD700, 0x001B22E0, 0x001B22E4},  // 7
    {0x001B9D30, 0x001BE000, 0x001B29E0, 0x001B29E4},  // 8
    {0x001B9C30, 0x001BDF00, 0x001B2860, 0x001B2864},  // 9
    {0x001B98B0, 0x001BDB80, 0x001B2520, 0x001B2524},  // 10
    {0x001BAAF0, 0x001BEDC0, 0x001B35A0, 0x001B35A4},  // 11
    {0x001BA030, 0x001BE300, 0x001B2EA0, 0x001B2EA4},  // 12
    {0x001B9AF0, 0x001BDDC0, 0x001B2920, 0x001B2924},  // 13
    {0x001B9730, 0x001BDA00, 0x001B25A0, 0x001B25A4},  // 14
    {0x001B99F0, 0x001BDCC0, 0x001B2620, 0x001B2624},  // 15
    {0x001B9D30, 0x001BE000, 0x001B2B20, 0x001B2B24},  // 16
    {0x001B9DF0, 0x001BE0C0, 0x001B2C20, 0x001B2C24},  // 17
    {0x001B99F0, 0x001BDCC0, 0x001B2820, 0x001B2824},  // 18
    {0x001B9C70, 0x001BDF40, 0x001B2A20, 0x001B2A24},  // 19
    {0x001BA1F0, 0x001BE4C0, 0x001B2FA0, 0x001B2FA4},  // 20
    {},                                                // 21: no level
    {0x001B9EB0, 0x001BE180, 0x001B2120, 0x001B2124},  // 22
    {0x001BA870, 0x001BEB40, 0x001B27A0, 0x001B27A4},  // 23
    {0x001B88F0, 0x001BCBC0, 0x001B17A0, 0x001B17A4},  // 24
    {0x001B9430, 0x001BD700, 0x001B20A0, 0x001B20A4},  // 25
    {0x001B8DB0, 0x001BD080, 0x001B1C20, 0x001B1C24},  // 26
    {},                                                // 27: no level
    {},                                                // 28: no level
    {},                                                // 29: no level
    {0x001B9FF0, 0x001BE2C0, 0x001B2D20, 0x001B2D24},  // 30
    },
    0x001A7290,
    {{{0x001A7A49, 6}, {0x001A7A42, 8}, {0x001A7A4B, 7}, {0x001A7A4A, 5}}},
    0x001A72C0,
    0x00152C18,
    0x00152C30,
    {0x001B21BCu, 0x001B20A0u, 0x001B21B4u, 0x001B2098u},
    {0x00216280u, 0x00212620u, 0x001B1598u},
    0x001B1B90u,
    0x00189E20u,
};
// clang-format on

}  // namespace
}  // namespace openrac::game::rac2

// PAL's and v2.00's (kPal, kNtsc2).
#include "game/rac2/profile_releases.h"

namespace openrac::game::rac2 {
namespace {

// Reads the three floats at `address` as a vector.
renderer::Vec3 vec3(std::span<const std::uint8_t> ram, std::uint32_t address) {
    return {
        host::read_guest<float>(ram, address),
        host::read_guest<float>(ram, address + 4),
        host::read_guest<float>(ram, address + 8)
    };
}

// The moby's fields this game moves from Ratchet & Clank's: the class id (CreateMoby's set-up,
// func_0029F0C8) is at +0xAA. The position (+0x10), state (+0x20), scale (+0x2C), draw distance
// (+0x32), occlusion (+0x36) and rotation rows (+0xC0) are where they were.
constexpr std::uint32_t kMobyClass = 0xAA;

// Nanotech is callback-only geometry (seen in game code: func_003146C0).
constexpr std::int32_t kNanotechClass = 806;
// The Shield Charger's and the Tesla Barrier's moby (weapon_culling.c's classes).
constexpr std::int32_t kShieldChargerClass = 2652;
constexpr std::int32_t kTeslaBarrierClass = 4498;

// Ratchet's class holds only his skeleton: the game loads his packets and textures over it from a
// pack of the disc, the armour's unless one of four flags names another (func_00292078). The export
// has each pack past the first as a class of its own (extractor/moby_class.py, HERO_LOOK_CLASSES).
// He wears the last loaded armour (0x001A7290), not the owned one (0x001A7A18): the vendor
// loads the armour under the cursor.
constexpr std::int32_t kHeroLookClasses = 6000;

// The wrench is loaded the same way, by the form the game has (func_00292408): the word at
// wrench_form is the pack it loaded, the wrench's record's level (+4 of its row of the item table).
// Its six packs follow his looks': levels 0 to 2, and challenge mode's 3 to 5 (Tabora gives 4,
// Aranos Prison 5 there: func_L08_003F6E18, func_L14_003F4F98), the same three wrenches again
// (the disc's packs 12 to 14 are byte for byte 9 to 11). The export has forms 1 and 2.
constexpr std::int32_t kWrenchClass = 71;
constexpr std::int32_t kWrenchFormClasses = 6020;
constexpr std::int32_t kWrenchForms = 3;
constexpr std::int32_t kWrenchPacks = 6;

// Returns the export class of the wrench pack `pack`: forms 1 and 2 have classes of their own, form
// 0 and an unknown pack -1.
std::int32_t wrench_class(std::int32_t pack) {
    // Challenge mode's packs 3 to 5 are forms 0 to 2 again.
    const std::int32_t form = pack >= 0 && pack < kWrenchPacks ? pack % kWrenchForms : 0;

    return form > 0 ? kWrenchFormClasses + form : -1;
}

// His ship's hull is loaded over class 3412 on each load, by the hull he has (func_002925F0, which
// keeps its number at +0x18 of 0x00152C00). The export has hull 0 as the class and the others as
// classes of their own (extractor/moby_class.py, SHIP_BODY_CLASSES).
constexpr std::int32_t kShipClass = 3412;
constexpr std::int32_t kShipBodyClasses = 6030;
constexpr std::int32_t kShipBodies = 3;
// And its picture, one of 18 paint jobs, by func_002926B8, which keeps its number at +0x30
// (extractor/port.py's "ship_paints").
constexpr std::int32_t kShipPaints = 18;

// A class's bangles: parts of its mesh past its LOD lists, which a moby draws by the bits of its
// bangle word (+0x7C, an s16; MobyProc, func_002A4E68 at 0x2A5E78): bit 15 clear, the class's mesh
// and the bangles of the bits set; set, those bangles alone (bangle 0 for none). A broken crate's
// pieces and a destroyed enemy's are mobys of a class drawn so, one bit each. The export has each
// bangle as a class of its own (extractor/moby_class.py, BANGLE_CLASSES).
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

    // No bangle bits, no class, or a model swapped in for the class: the moby is drawn whole, once.
    if (word == 0 || live.class_id <= 0 || live.model_class >= 0) {
        mobys.push_back(live);
        return;
    }

    unsigned mask = static_cast<std::uint16_t>(word) & 0x7FFFu;

    // Bit 15 set: the bangles alone, bangle 0 when no bit is; clear: the class's mesh as well.
    if (word < 0) {
        mask = std::max(mask, 1u);
    } else {
        mobys.push_back(live);
    }

    // One more moby for each bangle bit set, drawn from that bangle's own class.
    for (int bangle = 0; bangle < kBangles; ++bangle) {
        // A set bit draws its bangle, exported as the moby's class times 16 plus the bit.
        if ((mask & (1u << bangle)) != 0) {
            host::LiveMoby part = live;

            part.model_class = kBangleClasses + live.class_id * 16 + bangle;
            part.model_only = true;
            mobys.push_back(part);
        }
    }
}

// Returns the export class of Ratchet's look: the armour's pack, or the pack of the first look flag
// set; -1 for the class's own mesh.
std::int32_t hero_class(std::span<const std::uint8_t> ram, const Release& r) {
    std::int32_t look = host::read_guest<std::int32_t>(ram, r.armour);

    // A set look flag loads another pack than the armour's (seen in game code: func_00292078).
    for (const auto& [flag, pack] : r.look_flags) {
        // A nonzero byte is a flag that is on.
        if (host::read_guest<std::uint8_t>(ram, flag) != 0) {
            look = pack;
            break;
        }
    }

    // Packs 1 to 8 are exported as classes of their own; any other keeps the class's mesh.
    return look > 0 && look <= 8 ? kHeroLookClasses + look : -1;
}

// Captures the position used by a callback-only moby's draw (nanotech's, the shield's) without
// inventing a renderable moby mesh.
std::optional<host::LiveMoby> position_anchor(
    std::uint32_t address, std::int32_t class_id, const renderer::Vec3& position
) {
    // Invalid positions cannot provide a finite interpolation anchor.
    if (!std::all_of(position.begin(), position.end(), [](float value) {
            return std::isfinite(value);
        })) {
        return std::nullopt;
    }

    host::LiveMoby anchor;

    anchor.address = address;
    anchor.class_id = class_id;
    anchor.model_only = true;
    // The callback uses world position and camera axes (seen in game code: func_003146C0).
    anchor.matrix = renderer::translation(position);

    return anchor;
}

// Reads a complete record's sphere in world units (seen in game code: func_002A4E68).
std::array<float, 4> moby_sphere(std::span<const std::uint8_t> ram, std::uint32_t address) {
    std::array<float, 4> sphere;

    std::memcpy(sphere.data(), ram.data() + address, sizeof(sphere));

    // Invalid bounds must remain unknown rather than entering the renderer's visibility tests.
    if (!(sphere[3] > 0) || !std::all_of(sphere.begin(), sphere.end(), [](float value) {
            return std::isfinite(value);
        })) {
        return {};
    }

    // The stored sphere uses 1/1024 game units (seen in game code: func_002A4E68).
    for (float& component : sphere) {
        component /= 1024.0f;
    }

    return sphere;
}

// Returns the model the game loaded over `class_id`'s own, or -1 when it draws its own class:
// Ratchet (class 0), the wrench and the ship take the one the game loaded.
std::int32_t loaded_model_class(
    std::span<const std::uint8_t> ram, std::int16_t class_id, const Release& r
) {
    // Ratchet's body follows the armour he wears.
    if (class_id == 0) {
        return hero_class(ram, r);
    }

    // The wrench takes the form its upgrade loaded.
    if (class_id == kWrenchClass) {
        return wrench_class(host::read_guest<std::int32_t>(ram, r.wrench_form));
    }

    // The ship's hull is the body the player picked.
    if (class_id == kShipClass) {
        const auto body = host::read_guest<std::int32_t>(ram, r.ship_body);

        // Hull 0 is the class's own mesh; the other hulls have classes of their own.
        return body > 0 && body < kShipBodies ? kShipBodyClasses + body : -1;
    }

    return -1;
}

// Returns the moby at `m`'s rotation rows (+0xC0, +0xD0, +0xE0) scaled by `scale`, placed at
// `pos`. None when a row is not finite or of no length: the moby's axes were never built.
std::optional<renderer::Mat4> scaled_axes(
    std::span<const std::uint8_t> ram, std::uint32_t m, float scale, const renderer::Vec3& pos
) {
    const renderer::Vec3 r0 = vec3(ram, m + 0xC0);
    const renderer::Vec3 r1 = vec3(ram, m + 0xD0);
    const renderer::Vec3 r2 = vec3(ram, m + 0xE0);

    const auto usable = [](const renderer::Vec3& r) {
        return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2])
               && r[0] * r[0] + r[1] * r[1] + r[2] * r[2] > 1.0e-6f;
    };

    // Rotation rows not finite, or of no length: the moby's axes were never built.
    if (!usable(r0) || !usable(r1) || !usable(r2)) {
        return std::nullopt;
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

// Returns a mesh transform or callback-only position anchor from a complete moby record.
std::optional<host::LiveMoby> read_live_moby(
    std::span<const std::uint8_t> ram, std::uint32_t m, const Release& r
) {
    // No record, or one running past the end of RAM: no moby.
    if (m == 0 || m + 0x100 > ram.size()) {
        return std::nullopt;
    }

    const renderer::Vec3 pos = vec3(ram, m + 0x10);
    const std::int16_t class_id = host::read_guest<std::int16_t>(ram, m + kMobyClass);

    // Callback-only nanotech has no mesh axes or scale (measured: Siberius floating orb).
    if (class_id == kNanotechClass) {
        return position_anchor(m, class_id, pos);
    }

    // The shield's moby (tesla_barrier_update, func_L00_003C3D90) is placed on the hero each tick
    // and drawn by its callback alone: when its axes were never built, its position still anchors
    // the shield's strips (host/draw_owner.h's rac2_strip_anchor_of).
    const bool shield = class_id == kShieldChargerClass || class_id == kTeslaBarrierClass;

    const float scale = host::read_guest<float>(ram, m + 0x2C);

    // No finite position, or a scale out of reason: nothing to place but the shield's anchor.
    if (!std::isfinite(pos[0]) || !std::isfinite(scale) || scale <= 0.0f || scale > 1000.0f) {
        return shield ? position_anchor(m, class_id, pos) : std::nullopt;
    }

    host::LiveMoby live;

    live.address = m;
    live.class_id = class_id;

    live.model_class = loaded_model_class(ram, class_id, r);
    live.occlusion = host::read_guest<std::uint16_t>(ram, m + 0x36);
    live.world_sphere = moby_sphere(ram, m);
    const std::optional<renderer::Mat4> axes = scaled_axes(ram, m, scale, pos);

    // Not built since it was made: nothing to place it by, but the shield's position.
    if (!axes) {
        return shield ? position_anchor(m, class_id, pos) : std::nullopt;
    }

    live.matrix = *axes;

    return live;
}

// Fills `s`'s view context from the program's block at `a.view_context`: the tangents, the
// focal lengths, UpdateFog's fog and the level's background colour, each kept only in range.
void read_view_context(std::span<const std::uint8_t> ram, const Addresses& a, host::GameState& s) {
    // The view context as in Ratchet & Clank: the tangents, the focal lengths, UpdateFog's fog
    // (func_00279FF0 writes these offsets) and the level's background colour.
    const float tx = host::read_guest<float>(ram, a.view_context + 0xB0);
    const float ty = host::read_guest<float>(ram, a.view_context + 0xB4);

    // Tangents outside 0.05 to 10 mean the view context is not set up; keep the defaults (assumed).
    if (tx > 0.05f && tx < 10.0f && ty > 0.05f && ty < 10.0f) {
        s.tan_half_fov_x = tx;
        s.tan_half_fov_y = ty;
    }

    const float fx = host::read_guest<float>(ram, a.view_context + 0xC0) * 32.0f;
    const float fy = host::read_guest<float>(ram, a.view_context + 0xD4) * 32.0f;

    // Focal lengths outside 16 to 4096 mean the same; keep the defaults (assumed).
    if (fx > 16.0f && fx < 4096.0f && fy > 16.0f && fy < 4096.0f) {
        s.focal_x = fx;
        s.focal_y = fy;
    }

    // The fog colour: the low byte of each of three words, red, green and blue.
    for (int c = 0; c < 3; ++c) {
        s.fog_colour[c] =
            static_cast<float>(
                host::read_guest<std::uint32_t>(ram, a.view_context + 0x230 + 4 * c) & 0xFF
            )
            / 255.0f;
    }

    s.fog_near = host::read_guest<float>(ram, a.view_context + 0x218);
    s.fog_far = host::read_guest<float>(ram, a.view_context + 0x21C);
    s.fog_near_f = host::read_guest<float>(ram, a.view_context + 0x228);
    s.fog_far_f = host::read_guest<float>(ram, a.view_context + 0x22C);
    std::array<float, 3> background{};

    // The background colour, read the same way from the next three words.
    for (int c = 0; c < 3; ++c) {
        background[c] =
            static_cast<float>(
                host::read_guest<std::uint32_t>(ram, a.view_context + 0x23C + 4 * c) & 0xFF
            )
            / 255.0f;
    }

    s.background_colour = background;
}

// Appends to `mobys` each live moby of the program's table (`a.moby_first` to `a.moby_end`),
// with the parts the game draws of it; nothing when the table is not whole records inside RAM.
void read_mobys(
    std::span<const std::uint8_t> ram,
    const Addresses& a,
    const Release& r,
    std::vector<host::LiveMoby>& mobys
) {
    // The table starts at the word before moby_first (the mobys the level places); moby_first is
    // where the spawned ones begin, as in Ratchet & Clank.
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

    // A level's placed mobys begin whole records before moby_first: the table starts there.
    if (start != 0 && start < first && (first - start) % 0x100 == 0) {
        first = start;
    }

    // No table, or one that is not whole records inside RAM: no mobys this tick.
    if (first == 0 || end <= first || end > ram.size() || (end - first) % 0x100 != 0) {
        return;
    }

    // Every 0x100-byte moby record from the table's start to its end.
    for (std::uint32_t m = first; m < end; m += 0x100) {
        // A state with its sign bit set is no moby any more (deleted, or the end of the used part).
        if (host::read_guest<std::uint8_t>(ram, m + 0x20) >= 0x80) {
            continue;
        }

        // A record that reads as a moby adds each part the game draws of it.
        if (const auto live = read_live_moby(ram, m, r)) {
            add_drawn_parts(ram, *live, mobys);
        }
    }
}

// Reads the camera, the view, the fog and the live mobys from `ram`, by the program's addresses `a`
// and the disc's table `r`.
host::GameState read_game_state(
    std::span<const std::uint8_t> ram, const Addresses& a, const Release& r
) {
    host::GameState s;

    s.camera_position = vec3(ram, a.camera_rows - kEyeBeforeRows);
    s.forward = vec3(ram, a.camera_rows);
    s.left = vec3(ram, a.camera_rows + 0x10);
    s.up = vec3(ram, a.camera_rows + 0x20);

    // What MobyProc tests each moby's distance against (host::moby_proc_distance_fade): the view
    // matrix's third column, the near plane and the cap. Every level's loader sets the cap to 960
    // units (Oozla's at 0x2F6404), and a routine every level has lowers it to 144 for a while and
    // puts 960 back (Oozla's at 0x386C98 and 0x386DB0), so it is read each tick.
    host::GameState::MobyView moby_view;
    const std::uint32_t view = a.camera_rows - kViewBeforeRows;

    // The view matrix's third column: the third float of each of its three rows.
    for (int i = 0; i < 3; ++i) {
        moby_view.depth_axis[static_cast<std::size_t>(i)] =
            host::read_guest<float>(ram, view + 0x08 + 0x10 * i);
    }

    moby_view.near_plane = host::read_guest<float>(ram, a.view_context + 0xA0);
    moby_view.draw_cap = host::read_guest<std::int32_t>(ram, a.moby_end + kMobyCapPastEnd);
    s.moby_view = moby_view;

    read_view_context(ram, a, s);

    read_mobys(ram, a, r, s.mobys);

    return s;
}

// The classes enhanced lighting's rim marks as gameplay subjects, as Ratchet & Clank's
// game/rac1/gameplay_lighting.h does for its own: the ones identified in this game so far (the
// crates' numbers are Ratchet & Clank's; IDENTIFIED rows of the port's notes).
constexpr std::array kEssentialMobys{
    0,     // Ratchet
    11,    // vendor (func_00390AB8)
    500,   // bolt crate
    501,   // nanotech crate (0x1F5)
    505,   // crate
    511,   // ammo crate
    512,   // crate
    3291,  // a crate's ammo pickup, flying to the hero (0xCDB)
};

// Whether `class_id` is one of kEssentialMobys.
bool essential_moby(int class_id) {
    return std::find(kEssentialMobys.begin(), kEssentialMobys.end(), class_id)
           != kEssentialMobys.end();
}

// The flight controller's class (assumed), and its pvars pointer (+0x68, as moby_pvars).
constexpr int kShipEquipmentHolder = 0xFBF;
constexpr std::uint32_t kPrivateVars = 0x68;

// The flight controller keeps the hull in its first part slot. Paired slots hold the mirrored
// wings and equipment selected for this ship.
constexpr std::array<std::uint32_t, 14> kPartOffsets{
    0x40, 0x44, 0x48, 0x4c, 0xac, 0x1f0, 0x1f4, 0x1f8, 0x1fc, 0x200, 0x204, 0x208, 0x274, 0x278
};

// Returns the parts of the flight controller at `controller` whose pvars name it back, one per
// slot of kPartOffsets; all 0 when its pvars are not usable.
std::array<std::uint32_t, 14> controller_parts(
    std::span<const std::uint8_t> ram, std::uint32_t controller
) {
    std::array<std::uint32_t, 14> parts{};
    const auto vars = host::read_guest<std::uint32_t>(ram, controller + kPrivateVars);

    // No pvars, or pvars too near RAM's end for every slot: not a usable controller.
    if (vars == 0 || vars > ram.size() || ram.size() - vars < kPartOffsets.back() + 4) {
        return parts;
    }

    // Keep each slot's part when the part's pvars point back at this controller.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto part = host::read_guest<std::uint32_t>(ram, vars + kPartOffsets[i]);

        // An empty slot, or a part whose record runs past RAM: skip it.
        if (part == 0 || part > ram.size() || ram.size() - part < kPrivateVars + 4) {
            continue;
        }

        const auto part_vars = host::read_guest<std::uint32_t>(ram, part + kPrivateVars);

        // A part whose pvars' first word names this controller belongs to it (assumed).
        if (part_vars != 0 && host::read_guest<std::uint32_t>(ram, part_vars) == controller) {
            parts[i] = part;
        }
    }

    return parts;
}

// The game's profile: its memory read by program, and the display list it sends.
class Profile final : public host::GameProfile {
public:
    // Makes the profile of the disc whose table is `release`, which outlives it.
    explicit constexpr Profile(const Release& release) : m_release(release) {}

    [[nodiscard]] std::array<std::uint32_t, 14> space_shadow_parts(
        std::span<const std::uint8_t> ram, const host::GameState& state
    ) const override {
        // Look for the flight controller among the live mobys.
        for (const auto& moby : state.mobys) {
            // Only the flight controller holds the part slots.
            if (moby.class_id != kShipEquipmentHolder) {
                continue;
            }

            const std::array<std::uint32_t, 14> parts = controller_parts(ram, moby.address);

            // The hull found: this controller is the one; else try the next.
            if (parts.front() != 0) {
                return parts;
            }
        }

        return {};
    }

    [[nodiscard]] renderer::CloudShadowSettings cloud_shadow_defaults(int level) const override {
        // Only Oozla has cloud shadow defaults.
        if (level != kOozlaLevel) {
            return {};
        }

        return {
            .enabled = true,
            .speed = .134f,
            .direction = 214.f,
            .undulation = .248f,
            .scale = .091f,
            .minimum = 0.f,
            .maximum = 1.f,
            .strength = .91f,
        };
    }

    [[nodiscard]] std::optional<renderer::Vec3> sunlight_direction_default(
        int level
    ) const override {
        // Only Oozla has a sunlight default.
        if (level != kOozlaLevel) {
            return std::nullopt;
        }

        // Ray travel for a source at azimuth -77.6° and elevation 75.6°.
        return renderer::Vec3{-.0534025f, .2428885f, -.9685832f};
    }

    [[nodiscard]] host::GameState read_state(
        std::span<const std::uint8_t> ram, int level
    ) const override {
        return read_game_state(ram, addresses(level), m_release);
    }

    [[nodiscard]] std::optional<host::LiveMoby> read_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby
    ) const override {
        return read_live_moby(ram, moby, m_release);
    }

    // With its bangles: the vendor's ammo preview (class 3291) is bangle 0 alone, its own mesh is
    // two triangles.
    void add_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby, std::vector<host::LiveMoby>& mobys
    ) const override {
        // A record that reads as a moby adds each part the game draws of it.
        if (const auto live = read_live_moby(ram, moby, m_release)) {
            add_drawn_parts(ram, *live, mobys);
        }
    }

    // MobyProc leaves a moby past its draw distance (+0x32, at most the level's cap) undrawn and
    // fades it over the last 16 units, as Ratchet & Clank's does.
    std::optional<std::uint8_t> moby_distance_fade(
        const std::uint8_t* moby, const host::GameState& state
    ) const override {
        return host::moby_proc_distance_fade(moby, state);
    }

    [[nodiscard]] bool sends_display_list() const override { return true; }

    [[nodiscard]] bool own_mobys_split_the_2d() const override { return true; }

    [[nodiscard]] bool own_mobys_into_narrow_buffers() const override { return true; }

    [[nodiscard]] bool images_outlast_list() const override { return true; }

    [[nodiscard]] bool repeated_ticks_send_images() const override { return true; }

    [[nodiscard]] scene::PointLightRules point_light_rules() const override {
        return scene::PointLightRules::ByLuminance;
    }

    // The paint job on his ship: func_002926B8 loads one of the 18 over the ship's picture (the
    // level's load by 0x001A7AF2, the Ship Shack's preview by the one shown) and keeps its number.
    [[nodiscard]] scene::TextureVariants texture_variants(
        std::span<const std::uint8_t> ram
    ) const override {
        return {
            scene::known_variant(
                host::read_guest<std::int32_t>(ram, m_release.ship_paint), kShipPaints
            ),
            -1
        };
    }

    [[nodiscard]] bool interpolates_effect_quads() const override { return true; }

    [[nodiscard]] std::uint32_t particle_attachment(
        std::span<const std::uint8_t> record
    ) const override {
        // Type 62, subtype 2 uses owner +0x24 and world offset +0x30; +0x23 applies an optional warp
        // (seen in game code: func_002C37E0 and func_002C36D0).
        if (record.size() < 0x40 || record[0] != 62 || record[0x22] != 2 || record[0x23] != 0) {
            return 0;
        }

        std::uint32_t owner = 0;

        std::memcpy(&owner, record.data() + 0x24, sizeof(owner));

        // A complete moby must fit in the game's 32 MiB RAM, including its 0x100-byte record.
        if (owner > 0x01FFFF00u) {
            return 0;
        }

        return owner;
    }

    // A particle made for a moby names it at +0x24 (the owner, as a moby's own sparks and fades set
    // it: func_L00_003C3D90's), an attached halo (type 89, func_002C6B80) at +0x20.
    [[nodiscard]] std::array<std::uint32_t, 2> particle_owners(
        std::span<const std::uint8_t> record
    ) const override {
        // Too short to hold both owner words: no owners.
        if (record.size() < 0x28) {
            return {0, 0};
        }

        std::array<std::uint32_t, 2> owners{};

        std::memcpy(&owners[0], record.data() + 0x24, sizeof(std::uint32_t));
        std::memcpy(&owners[1], record.data() + 0x20, sizeof(std::uint32_t));

        // A complete moby must fit in the game's 32 MiB RAM, including its 0x100-byte record.
        for (std::uint32_t& owner : owners) {
            owner = owner <= 0x01FFFF00u ? owner : 0;
        }

        return owners;
    }

    // The ties' matrices: gp + 0x31CC (PatchTieVertexLighting, 0x2F3FEC; level 0's copy
    // D_L00_001B251C), the shrubs': gp + 0x30B0 (LightShrubs, 0x2E2C54; level 0's D_L00_001B2400),
    // the ties' records: gp + 0x31C4 (0x2F3FE0; level 0's D_L00_001B2514), the shrubs' records:
    // gp + 0x30A8 (LightShrubs, 0x2E2C4C).
    [[nodiscard]] std::array<std::uint32_t, 4> scenery_matrices() const override {
        return m_release.scenery_matrices;
    }

    // TieProc (0x2F1010) reads its class table at 0x216280 and the class count at gp + 0x31C0,
    // ShrubProc (0x2E1228) at 0x212620 and gp + 0x30A0, both the frame counter at gp + 0x25A8.
    [[nodiscard]] std::array<std::vector<std::array<float, 2>>, 2> scenery_sway(
        std::span<const std::uint8_t> ram, int level
    ) const override {
        const auto& [tie_classes, shrub_classes, frames] = m_release.sway;
        const auto& [tie_blocks, shrub_blocks, tie_records, shrub_records] =
            m_release.scenery_matrices;

        return host::scenery_sway(
            ram,
            {
                .tie_classes = openrac_relocate_data(tie_classes),
                .tie_globals = openrac_relocate_data(tie_records) - 4,
                .shrub_classes = openrac_relocate_data(shrub_classes),
                .shrub_globals = openrac_relocate_data(shrub_records) - 8,
                .frames = openrac_relocate_data(frames),
                .eye = addresses(level).camera_rows - kEyeBeforeRows,
            },
            host::kRac2TieSway
        );
    }

    // Yeedil's strip of ceiling (kNearTerrain).
    [[nodiscard]] std::span<const host::NearTerrain> near_terrain() const override {
        return kNearTerrain;
    }

    // The VRAM base of the frame (D_001A72DC in bytes / 256): past the two display buffers, where
    // the world's passes set FRAME. The 448-line discs put it at 0x1E8000 (func_002DF1B8: FBP
    // 0xF4), PAL's 512-line mode at 0x1E0000 (0x00274128), where its movies' pictures go too.
    [[nodiscard]] std::uint32_t draw_buffer_block() const override {
        return &m_release == &kPal ? 0x1E00 : 0x1E80;
    }

    // 0x10 before Ratchet & Clank's: ResolveMobyAnimFramePtrs (func_0029F390) reads the frames at
    // +0x40, the sequences at +0x42 and writes the keys at +0x58, and the pose layer slots
    // (func_L00_00310BC8) link at +0x50.
    [[nodiscard]] std::uint32_t moby_anim_fields() const override { return 0x40; }

    // The glow word MobyProc (func_002A4E68) copies to its job when the mode has 0x10, and
    // func_00274D90 writes over the colours of each packet's last vertices (its vertex table's
    // last count): +0x78, where Ratchet & Clank's is +0x90. The lift's button (class 0xC16) pulses
    // grey and turns green there (func_L00_003CD8E0).
    [[nodiscard]] std::uint32_t moby_glow_word() const override { return 0x78; }

    // The update function, the pvars and the rotation (host/play.c MOBY_UPDATE, MOBY_PVARS,
    // MOBY_ROT), where Ratchet & Clank's are +0x74, +0x78 and +0x40.
    [[nodiscard]] std::uint32_t moby_update() const override { return 0x64; }

    [[nodiscard]] std::uint32_t moby_pvars() const override { return 0x68; }

    [[nodiscard]] std::uint32_t moby_rotation() const override { return 0xF0; }

    // func_L00_00316F60 blends a layer's buffer (+0x10), not keys: his weapon arm.
    [[nodiscard]] bool moby_layer_records() const override { return true; }

    // The hero's shadow is Ratchet & Clank's shadow volumes (shadowproc, func_002DFBB0), fed by
    // MobyProc's queue (D_001EF160), which the port's MobyProc (host/render.c) does not fill: the
    // window draws them from the moby instead. MobyProc copies the four directions from 0x1B1B90
    // (slot 0 aimed by func_0029FFB8) to the scratchpad; the slab is across the moby's up
    // axis.
    [[nodiscard]] std::uint32_t shadow_directions() const override {
        return m_release.shadow_directions;
    }

    [[nodiscard]] bool shadow_slab_on_up_axis() const override { return true; }

    // MobyProc queues every moby with mode 0x400 and a slab: Clank (class 87) where he is the
    // hero (Aranos Prison), the platforms and crates that carry one.
    [[nodiscard]] bool hero_shadow_in_sets() const override { return true; }

    [[nodiscard]] bool has_levels() const override { return true; }

    // The hero's record, D_00189E20 (the motion of func_L00_002B5B60: position +0x80, velocity
    // +0xF0), whose shorts at +0x34C and +0x34E count the updates off the ground and are 0 on
    // landing (Ratchet & Clank's +0x30C and +0x30E: a jump in level 4 read 15, 25, 35, then 0).
    // Enhanced lighting tilts his own shadow map down by it.
    [[nodiscard]] std::uint32_t hero_state() const override { return m_release.hero_state; }

    [[nodiscard]] std::uint32_t hero_air_frames() const override { return 0x34E; }

    // The gameplay subjects enhanced lighting gives its GI-coloured rim (port/polaris/enhanced/README.md,
    // Gameplay rim lighting); held items and the hero's attachments are added by the frontend.
    [[nodiscard]] bool gameplay_essential(int class_id) const override {
        return essential_moby(class_id);
    }

    // The classes in game/rac2/draw_distance.tsv (the Electrolyzer boards, Grelbin's Yetis and
    // Leviathans) keep the game's draw distance at every Draw distance.
    [[nodiscard]] bool keeps_game_draw_distance(int class_id) const override {
        static const host::DrawDistanceList list{host::kRac2DrawDistanceList};

        return list.has(class_id);
    }

    // The tie classes in game/rac2/draw_distance_ties.tsv (the arenas' trap bases).
    [[nodiscard]] const host::DrawDistanceList* game_distance_ties() const override {
        static const host::DrawDistanceList list{host::kRac2DrawDistanceTies};

        return &list;
    }

    // Game state 2 is a level's scene (host/tools.c STATE_SCENE, which skip_cutscenes ends).
    [[nodiscard]] std::optional<std::uint32_t> cutscene_mode() const override { return 2; }

    // Game state 4 while the weapon wheel is open (func_00286738's modal mode 7).
    [[nodiscard]] std::optional<std::uint32_t> quick_select_mode() const override { return 4; }

    // The pad's read (func_002B88F0): |byte - 0x7F| from 0x30, over 0x4C, as Ratchet & Clank's.
    [[nodiscard]] std::array<int, 2> stick_dead_zone() const override { return {0x30, 0x4C}; }

private:
    // Returns `level`'s program addresses, or the boot's for no level or a level with no table.
    [[nodiscard]] const Addresses& addresses(int level) const {
        return level >= 0 && static_cast<std::size_t>(level) < std::size(m_release.levels)
                       && m_release.levels[level].camera_rows != 0
                   ? m_release.levels[level]
                   : m_release.boot;
    }

    // The disc's table, a constant for the program's life.
    const Release& m_release;
};

// One instance for each disc, constants for the program's life.
const Profile kNtscProfile{kNtsc};
const Profile kPalProfile{kPal};
const Profile kNtsc2Profile{kNtsc2};

}  // namespace
}  // namespace openrac::game::rac2

namespace openrac::host {

const GameProfile& game_profile(std::string_view game) {
    // The disc's program id picks its tables; any other id reads as USA v1.01.
    if (game == "rac2-pal") {
        return game::rac2::kPalProfile;
    }

    // USA v2.00 (Greatest Hits) has its own table.
    if (game == "rac2-ntsc2") {
        return game::rac2::kNtsc2Profile;
    }

    return game::rac2::kNtscProfile;
}

}  // namespace openrac::host
