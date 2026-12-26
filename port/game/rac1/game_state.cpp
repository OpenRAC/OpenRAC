// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// rac1's game state (game_state.h): the per-disc and per-level address tables, and the reads of
// the camera, the fog and the live mobys from game memory.

#include "game/rac1/game_state.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <string_view>

#include "common/ps2_float.h"
#include "game/common/guest_read.h"
#include "game/common/moby_proc.h"
#include "openrac/guest.h"

namespace openrac::game::rac1 {

// PAL addresses (the US ones, documented in docs/engine and in ReRAC's game_camera_fog.md, are
// 0x100 lower here):
// - 0x187180: the camera's position (the camera block at 0x187040 + 0x140), game units.
// - 0x187390: the camera's rotation rows forward, left, up, which the per-frame camera matrices
//   function (func_001F2608) turns into the view matrix at 0x187040.
// - 0x18CE00: UpdateViewContext's block: +0xB0 the tangent of half the horizontal field of view,
//   +0xB4 the vertical one (the horizontal one times the TV correction).
// - 0x16001C / 0x160020: the first moby and the end of the table, as CreateMoby (func_0020D348)
//   walks it; a moby is 0x100 bytes and a state of 0xFE or more marks a free slot.
const GameAddresses kRac1Pal{
    0x00187180, 0x00187390, 0x0018CE00, 0x0016001C, 0x00160020, 0.756f, 0x00160FF8, 0x00161010
};

// The same globals in each level's program, found by comparing the boot program's camera matrices
// function (func_001F2608) and CreateMoby (func_0020D348) with their copies in the level's code,
// instruction by instruction: the copies differ only in the addresses.
// clang-format off: one level a row, so the columns line up with GameAddresses's fields.
const GameAddresses kRac1PalLevels[19] = {
    {0x00166EC0, 0x001670D0, 0x0016CB40, 0x0016009C, 0x001600A0, 0.756f, 0x00161278, 0x00161290},  // 0
    {0x001672C0, 0x001674D0, 0x0016CF40, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 1
    {0x00167440, 0x00167650, 0x0016D0C0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 2
    {0x00166F40, 0x00167150, 0x0016CBC0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 3
    {0x00166FC0, 0x001671D0, 0x0016CC40, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 4
    {0x001672C0, 0x001674D0, 0x0016CF40, 0x0016009C, 0x001600A0, 0.756f, 0x00161278, 0x00161290, 0x0015F6B0},  // 5
    {0x00167640, 0x00167850, 0x0016D2C0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 6
    {0x00166EC0, 0x001670D0, 0x0016CB40, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 7
    {0x00167640, 0x00167850, 0x0016D2C0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 8
    {0x00166FC0, 0x001671D0, 0x0016CC40, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 9
    {0x001672C0, 0x001674D0, 0x0016CF40, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 10
    {0x00167840, 0x00167A50, 0x0016D4C0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 11
    {0x001672C0, 0x001674D0, 0x0016CF40, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 12
    {0x00167140, 0x00167350, 0x0016CDC0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 13
    {0x001675C0, 0x001677D0, 0x0016D240, 0x0016009C, 0x001600A0, 0.756f, 0x00161278, 0x00161290},  // 14
    {0x00167440, 0x00167650, 0x0016D0C0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 15
    {0x00167240, 0x00167450, 0x0016CEC0, 0x0016009C, 0x001600A0, 0.756f, 0x00161278, 0x00161290},  // 16
    {0x00167740, 0x00167950, 0x0016D3C0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 17
    {0x00167840, 0x00167A50, 0x0016D4C0, 0x0016005C, 0x00160060, 0.756f, 0x00161238, 0x00161250},  // 18
};

// clang-format on

namespace {

// Reads three floats at a guest address, as at() does.
renderer::Vec3 vec3(std::span<const std::uint8_t> ram, std::uint32_t address) {
    return {
        host::read_guest<float>(ram, address),
        host::read_guest<float>(ram, address + 4),
        host::read_guest<float>(ram, address + 8)
    };
}

// The cluster has zero mesh scale. Its glow callback raises the centre by half a unit
// plus the current bob, stored in the first float of its variables.
std::optional<renderer::Vec3> nanotech_centre(
    std::span<const std::uint8_t> ram, std::uint32_t moby, std::uint8_t state
) {
    // Only a live nanotech cluster (class 806, state 1 or 2) glows (assumed).
    if ((state != 1 && state != 2) || host::read_guest<std::uint16_t>(ram, moby + 0xA6) != 806) {
        return std::nullopt;
    }

    const auto vars = openrac_guest_ram_address_for_size(
        host::read_guest<std::uint32_t>(ram, moby + 0x78), static_cast<std::uint32_t>(ram.size())
    );

    // The bob lives in the moby's variables; without them there is no centre to give.
    if (vars == 0 || vars + sizeof(float) > ram.size()) {
        return std::nullopt;
    }

    auto centre = vec3(ram, moby + 0x10);

    centre[2] += 0.5f + host::read_guest<float>(ram, vars);

    // A centre with a bad axis would put the glow anywhere, so it is dropped whole.
    for (const float axis : centre) {
        // One axis that is not finite is enough to drop it.
        if (!std::isfinite(axis)) {
            return std::nullopt;
        }
    }

    return centre;
}

// Column-major rotations about X, Y and Z.
renderer::Mat4 rotation_x(float a) {
    const float c = std::cos(a);
    const float s = std::sin(a);

    return {1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1};
}

// The rotation by `a` radians about Y.
renderer::Mat4 rotation_y(float a) {
    const float c = std::cos(a);
    const float s = std::sin(a);

    return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
}

// The rotation by `a` radians about Z.
renderer::Mat4 rotation_z(float a) {
    const float c = std::cos(a);
    const float s = std::sin(a);

    return {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

// Returns the world-space sphere the animation code keeps at the start of the moby record at
// `m`, in game units; nothing when it has no radius or a value is not finite.
std::optional<std::array<float, 4>> world_sphere(
    std::span<const std::uint8_t> ram, std::uint32_t m
) {
    // The animation code maintains this world-space sphere in packed units.
    std::array<float, 4> sphere;

    std::memcpy(sphere.data(), ram.data() + m, sizeof(sphere));

    // Only a sphere with a radius and finite values is kept; otherwise world_sphere stays unset.
    if (sphere[3] > 0
        && std::all_of(sphere.begin(), sphere.end(), [](float x) { return std::isfinite(x); })) {
        std::array<float, 4> out{};

        // The packed units are 1024 to one game unit (assumed).
        for (std::size_t i = 0; i < sphere.size(); ++i) {
            out[i] = sphere[i] / 1024.0f;
        }

        return out;
    }

    return std::nullopt;
}

// Returns the matrix MobyProc draws the moby at `m` with, at `pos` with the Euler angles `rot`
// and the scale `scale`.
renderer::Mat4 moby_matrix(
    std::span<const std::uint8_t> ram,
    std::uint32_t m,
    const renderer::Vec3& pos,
    const renderer::Vec3& rot,
    float scale
) {
    // The rotation rows at +0xC0 (each the image of a model axis), as MobyProc draws it:
    // MobyBuildMatrix (func_L00_00251E30) makes them from the Euler angles at +0x40 every
    // update, unless the moby keeps rows of its own (mode 0x100, or an item placed after its
    // update: the wrench in Ratchet's hand), and negates row 1 with mode 0x8000. The class
    // mesh is in unscaled units and the moby's scale already includes the class's.
    const renderer::Vec3 r0 = vec3(ram, m + 0xC0);
    const renderer::Vec3 r1 = vec3(ram, m + 0xD0);
    const renderer::Vec3 r2 = vec3(ram, m + 0xE0);

    const auto usable = [](const renderer::Vec3& r) {
        return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2])
               && r[0] * r[0] + r[1] * r[1] + r[2] * r[2] > 1.0e-6f;
    };

    // The game's own rows, scaled, place the moby exactly where MobyProc draws it.
    if (usable(r0) && usable(r1) && usable(r2)) {
        return {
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

    // No rows yet (a moby not built since it was made): X first, then Y, then Z, as the
    // game's Euler matrices.
    return renderer::multiply(
        renderer::translation(pos),
        renderer::multiply(
            rotation_z(rot[2]),
            renderer::multiply(
                rotation_y(rot[1]), renderer::multiply(rotation_x(rot[0]), renderer::scale(scale))
            )
        )
    );
}

}  // namespace

std::optional<host::LiveMoby> read_live_moby(std::span<const std::uint8_t> ram, std::uint32_t m) {
    // A null moby, or a record of 0x100 bytes that runs past memory, cannot be read.
    if (m == 0 || m + 0x100 > ram.size()) {
        return std::nullopt;
    }

    const renderer::Vec3 pos = vec3(ram, m + 0x10);
    const renderer::Vec3 rot = vec3(ram, m + 0x40);
    const float scale = host::read_guest<float>(ram, m + 0x2C);

    // A slot with garbage or a scale outside (0, 1000] is not a moby the renderers can place.
    if (!std::isfinite(pos[0]) || !std::isfinite(scale) || scale <= 0.0f || scale > 1000.0f) {
        return std::nullopt;
    }

    host::LiveMoby live;

    live.address = m;
    live.class_id = host::read_guest<std::int16_t>(ram, m + 0xA6);
    live.occlusion = host::read_guest<std::uint16_t>(ram, m + 0x36);

    // A sphere the animation code has not set up leaves world_sphere unset.
    if (const auto sphere = world_sphere(ram, m)) {
        live.world_sphere = *sphere;
    }

    live.matrix = moby_matrix(ram, m, pos, rot, scale);

    return live;
}

std::optional<std::uint8_t> moby_distance_fade(
    const std::uint8_t* moby, const host::GameState& state
) {
    return host::moby_proc_distance_fade(moby, state);
}

namespace {

// Reads the eye and, when the default follow camera has one, the focus it follows into `s`.
void read_camera(std::span<const std::uint8_t> ram, const GameAddresses& a, host::GameState& s) {
    s.camera_position = vec3(ram, a.camera_position);
    // Camera block +0x180 is the active UpdateCam pointer; the eye is at +0x140.
    // The default follow record (id +0x86 == 0) owns FollowCamState at +0x70,
    // whose +0x40 focus is eased by follow_cam_focus_velocity/follow_camera_springs.
    // Other camera records have different saved-state layouts: never interpret them as follow data.
    const auto record =
        host::read_guest<std::uint32_t>(ram, a.camera_position + 0x40) & 0x1FFFFFFFu;

    // Only the default follow record has a FollowCamState to take the focus from.
    if (record != 0 && record + 0xA0 <= ram.size()
        && host::read_guest<std::int16_t>(ram, record + 0x86) == 0) {
        const auto saved = host::read_guest<std::uint32_t>(ram, record + 0x70) & 0x1FFFFFFFu;

        // The saved state must lie inside memory before its focus is read.
        if (saved != 0 && saved + 0x50 <= ram.size()) {
            const auto focus = vec3(ram, saved + 0x40);

            // A focus that is not finite or far out is stale, so the target stays unset.
            if (std::all_of(focus.begin(), focus.end(), [](float v) {
                    return std::isfinite(v) && std::abs(v) < 1000000.f;
                })) {
                s.camera_target = focus;
                s.camera_target_id = (std::uint64_t(record) << 32) | saved;
            }
        }
    }
}

// Reads the camera's axes, the moby view, the field of view and the focal lengths into `s`.
void read_view(std::span<const std::uint8_t> ram, const GameAddresses& a, host::GameState& s) {
    s.forward = vec3(ram, a.camera_rows);
    // What MobyProc loads (game/common/moby_proc.h): the view matrix at the camera block (the eye's
    // +0x140 back), whose third column the depth takes, the near plane at the view context's
    // +0xA0, and the cap on the draw distance 0x10 past the moby table's end pointer (D_0015FF30
    // in the boot program, gp-0x6CD0; each level's copy reads its own as far past its table's).
    host::GameState::MobyView moby_view;
    const std::uint32_t view = a.camera_position - 0x140;

    // The third column: the third float of each of the view matrix's rows, 0x10 apart.
    for (int i = 0; i < 3; ++i) {
        moby_view.depth_axis[static_cast<std::size_t>(i)] =
            host::read_guest<float>(ram, view + 0x08 + 0x10 * i);
    }

    moby_view.near_plane = host::read_guest<float>(ram, a.view_context + 0xA0);
    moby_view.draw_cap = host::read_guest<std::int32_t>(ram, a.moby_end + 0x10);
    s.moby_view = moby_view;
    s.left = vec3(ram, a.camera_rows + 0x10);
    s.up = vec3(ram, a.camera_rows + 0x20);

    const float tx = host::read_guest<float>(ram, a.view_context + 0xB0);
    const float ty = host::read_guest<float>(ram, a.view_context + 0xB4);

    // A tangent outside this range is no field of view yet, so the defaults stay.
    if (tx > 0.05f && tx < 10.0f) {
        s.tan_half_fov_x = tx;
        // A bad vertical tangent falls back to the horizontal one times the TV factor.
        s.tan_half_fov_y = ty > 0.05f && ty < 10.0f ? ty : tx * a.vertical_factor;
    }

    const float fx = host::read_guest<float>(ram, a.view_context + 0xC0) * 32.0f;
    const float fy = host::read_guest<float>(ram, a.view_context + 0xD4) * 32.0f;

    // A focal length outside 16 to 4096 is not set up yet, so the defaults stay.
    if (fx > 16.0f && fx < 4096.0f && fy > 16.0f && fy < 4096.0f) {
        s.focal_x = fx;
        s.focal_y = fy;
    }
}

// Reads the fog and the level's background colour into `s`.
void read_fog(std::span<const std::uint8_t> ram, const GameAddresses& a, host::GameState& s) {
    // UpdateFog (func_001F2930): the colour as three words at +0x230, then near and far depth
    // at +0x218 and +0x21C, near and far F at +0x228 and +0x22C.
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

    // The level settings' background colour (the gameplay file's first record), which the gameplay
    // loader puts at +0x23C, +0x240 and +0x244 as three words and hands to SetBackgroundColor:
    // the RGBAQ of the frame's clear packet. The edges of the sky show it.
    std::array<float, 3> background{};

    // Each channel is the low byte of its word, scaled to 0..1.
    for (int c = 0; c < 3; ++c) {
        background[c] =
            static_cast<float>(
                host::read_guest<std::uint32_t>(ram, a.view_context + 0x23C + 4 * c) & 0xFF
            )
            / 255.0f;
    }

    s.background_colour = background;
}

// Reads the live mobys and the nanotech glows of the moby table into `s`.
void read_mobys(std::span<const std::uint8_t> ram, const GameAddresses& a, host::GameState& s) {
    // The table starts at the word before moby_first (the mobys the level places, the hero first);
    // moby_first itself is where the spawned ones begin.
    auto first = openrac_guest_ram_address_for_size(
        host::read_guest<std::uint32_t>(ram, a.moby_first), static_cast<std::uint32_t>(ram.size())
    );
    const auto end = openrac_guest_ram_address_for_size(
        host::read_guest<std::uint32_t>(ram, a.moby_end), static_cast<std::uint32_t>(ram.size())
    );
    const auto start = openrac_guest_ram_address_for_size(
        host::read_guest<std::uint32_t>(ram, a.moby_first - 4),
        static_cast<std::uint32_t>(ram.size())
    );

    // The placed mobys come first when the word before moby_first points whole records before it.
    if (start != 0 && start < first && (first - start) % 0x100 == 0) {
        first = start;
    }

    // A table outside memory or not made of whole records is not one to walk: no mobys then.
    if (first == 0 || end <= first || end > ram.size() || (end - first) % 0x100 != 0) {
        return;
    }

    // One record of 0x100 bytes a moby, from the table's start to its end pointer.
    for (std::uint32_t m = first; m < end; m += 0x100) {
        // A state with its sign bit set is no moby any more: 0xFD a deleted moby of the level's own
        // (its slot is never used again, and it keeps its last position: a bolt picked up), 0xFE a
        // deleted spawned one, 0xFF the end of the used part. The game's own loops skip them by the
        // sign (the update's activity gate, MobyBuildMatrix, the groups' counts).
        const auto state = host::read_guest<std::uint8_t>(ram, m + 0x20);

        // The sign bit marks a deleted slot or the end, as above.
        if (state >= 0x80) {
            continue;
        }

        // A nanotech cluster also gives the centre of its glow.
        if (const auto centre = nanotech_centre(ram, m, state)) {
            s.nanotech_orbs.push_back(*centre);
        }

        // Only a record that reads as a placeable moby is listed.
        if (const auto live = read_live_moby(ram, m)) {
            s.mobys.push_back(*live);
        }
    }
}

}  // namespace

host::GameState read_game_state(std::span<const std::uint8_t> ram, const GameAddresses& a) {
    host::GameState s;

    // Only a table that knows the sky's frame counter (level 5's) gives one.
    if (a.sky_tick_address != 0 && a.sky_tick_address + sizeof(std::uint32_t) <= ram.size()) {
        s.sky_tick = host::read_guest<std::uint32_t>(ram, a.sky_tick_address);
    }

    read_camera(ram, a, s);
    read_view(ram, a, s);
    read_fog(ram, a, s);
    read_mobys(ram, a, s);

    return s;
}

std::uint32_t shown_chain(std::span<const std::uint8_t> ram, const GameAddresses& a) {
    const auto building = host::read_guest<std::uint32_t>(ram, a.chain_index) & 1;

    return host::read_guest<std::uint32_t>(ram, a.chain_bases + 4 * (1 - building));
}

// NTSC-U (SCUS-97199): the same globals, each found from PAL's by the version map
// (port/trespasser/translator/match): the address the same instruction of the same function forms in that
// version's program. The vertical factor is PAL's, not yet measured on NTSC-U.
const GameAddresses kRac1Ntsc{
    0x00187080, 0x00187290, 0x0018CD00, 0x0015FF1C, 0x0015FF20, 0.756f, 0x00160EF8, 0x00160F10
};
// clang-format off: one level a row, so the columns line up with GameAddresses's fields.
const GameAddresses kRac1NtscLevels[19] = {
    {0x00166DC0, 0x00166FD0, 0x0016CA40, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 0
    {0x00167240, 0x00167450, 0x0016CEC0, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 1
    {0x001673C0, 0x001675D0, 0x0016D040, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 2
    {0x00166EC0, 0x001670D0, 0x0016CB40, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 3
    {0x00166F40, 0x00167150, 0x0016CBC0, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 4
    {0x001671C0, 0x001673D0, 0x0016CE40, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0, 0x0015F5CC},  // 5
    {0x00167540, 0x00167750, 0x0016D1C0, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 6
    {0x00166E40, 0x00167050, 0x0016CAC0, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 7
    {0x001675C0, 0x001677D0, 0x0016D240, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 8
    {0x00166F40, 0x00167150, 0x0016CBC0, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 9
    {0x00167240, 0x00167450, 0x0016CEC0, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 10
    {0x001677C0, 0x001679D0, 0x0016D440, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 11
    {0x00167240, 0x00167450, 0x0016CEC0, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 12
    {0x001670C0, 0x001672D0, 0x0016CD40, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 13
    {0x001674C0, 0x001676D0, 0x0016D140, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 14
    {0x001673C0, 0x001675D0, 0x0016D040, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 15
    {0x001671C0, 0x001673D0, 0x0016CE40, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 16
    {0x001676C0, 0x001678D0, 0x0016D340, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 17
    {0x001677C0, 0x001679D0, 0x0016D440, 0x0015FFDC, 0x0015FFE0, 0.756f, 0x001611B8, 0x001611D0},  // 18
};

// clang-format on

}  // namespace openrac::game::rac1

#include "game/rac1/profile_rac1-jp.h"
#include "game/rac1/profile_rac1-pal1.h"

namespace openrac::game::rac1 {

const GameAddresses& rac1_addresses(std::string_view game, int level) {
    // Each disc's tables: PAL v2.00's above, NTSC-U's, and the two releases built from PAL v2.00's C
    // (profile_rac1-pal1.h, profile_rac1-jp.h, written by port/trespasser/translator/match/release_rac1.py).
    const GameAddresses* boot = &kRac1Pal;
    std::span<const GameAddresses> levels(kRac1PalLevels);

    // Each disc picks its own tables; any other id reads as PAL v2.00.
    if (game == "rac1-ntsc") {
        boot = &kRac1Ntsc;
        levels = kRac1NtscLevels;
    } else if (game == "rac1-pal1") {
        boot = &kRac1Pal1;
        levels = kRac1Pal1Levels;
    } else if (game == "rac1-jp") {
        boot = &kRac1Jp;
        levels = kRac1JpLevels;
    }

    // A number outside the table (-1 before the first level) means the boot program.
    if (level >= 0 && static_cast<std::size_t>(level) < levels.size()) {
        return levels[level];
    }

    return *boot;
}

const GameAddresses& rac1_pal_addresses(std::span<const std::uint8_t> ram) {
    const auto level = host::read_guest<std::int32_t>(ram, 0x0015EE84);

    // The same: outside the table means the boot program's addresses.
    return level >= 0 && static_cast<std::size_t>(level) < std::size(kRac1PalLevels)
               ? kRac1PalLevels[level]
               : kRac1Pal;
}

bool load_memory(
    const std::filesystem::path& path, std::vector<std::uint8_t>& out, std::string& error
) {
    std::ifstream f(path, std::ios::binary);

    out.assign(std::istreambuf_iterator<char>(f), {});

    // Only a picture of the whole memory has the game's globals where the tables say.
    if (out.size() != GUEST_RAM_SIZE && out.size() != GUEST_RAM_EXPANDED_SIZE) {
        error = std::format(
            "{}: memory picture is {} bytes; expected a 16 MiB multiple from {} through {}",
            path.string(),
            out.size(),
            GUEST_RAM_SIZE,
            GUEST_RAM_EXPANDED_SIZE
        );
        return false;
    }

    return true;
}

}  // namespace openrac::game::rac1
