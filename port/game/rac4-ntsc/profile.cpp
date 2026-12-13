// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Ratchet: Deadlocked (NTSC-U, SCUS_974.65) profile (game/common/profile.h): the draw buffer
// location, the camera and view context, fog, live mobys, occlusion mask, light bank, and shadow
// directions read from main.elf game memory.

#include "game/common/profile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "game/common/moby_proc.h"
#include "openrac/guest.h"
#include "renderer/math.h"

namespace openrac::game::rac4 {
namespace {

// main.elf's rendering globals (verified from SCUS_974.65.elf disassembly):
// - camera_rows: BuildViewMatrices (0x00446E90) reads the camera's forward, left, and up rows here.
//   The eye sits 0x20 before camera_rows and the view block 0x160 before.
// - view_context: UpdateViewContext and the clear/fog pass (0x00448788) fill and read it;
//   BuildViewMatrices uses view_context + 0xC0 as its projection base.
// - moby_start, moby_end: DrawMobys (0x0046D3A0) passes *moby_start to MobyProc and loops walk
//   [*moby_start, *moby_end) with stride 0x100.
// - moby_cap: MobyProc (0x00470BF0) caps each moby's draw distance by this.
struct Addresses {
    std::uint32_t camera_rows;
    std::uint32_t view_context;
    std::uint32_t moby_start;
    std::uint32_t moby_end;
    std::uint32_t moby_cap;
};

constexpr Addresses kMainAddresses{
    0x00229BE0u,
    0x00237240u,
    0x002213F4u,
    0x0022140Cu,
    0x00221434u,
};

constexpr std::uint32_t kMainOcclusion = 0x0023A880u;
constexpr std::uint32_t kMainLightBank = 0x0023F480u;
constexpr std::uint32_t kMainShadowDirections = 0x00242780u;

constexpr std::uint32_t kEyeBeforeRows = 0x20u;
constexpr std::uint32_t kViewBeforeRows = 0x160u;

// View context fields (verified from UpdateViewContext and 0x00448788):
// - near plane (+0xA0), half-angle tangents (+0xB0, +0xB4), focal lengths (+0xC0, +0xD4)
// - fog distances (+0x228, +0x22C) and GS fog F values (+0x238, +0x23C)
// - scissor rect (+0x240..+0x24C), FOGCOL RGB (+0x250..+0x258), background clear RGB (+0x25C..+0x264)
constexpr std::uint32_t kNearPlane = 0xA0u;
constexpr std::uint32_t kTanX = 0xB0u;
constexpr std::uint32_t kTanY = 0xB4u;
constexpr std::uint32_t kFocalX = 0xC0u;
constexpr std::uint32_t kFocalY = 0xD4u;
constexpr std::uint32_t kFogNear = 0x228u;
constexpr std::uint32_t kFogFar = 0x22Cu;
constexpr std::uint32_t kFogNearF = 0x238u;
constexpr std::uint32_t kFogFarF = 0x23Cu;
constexpr std::uint32_t kFogColour = 0x250u;
constexpr std::uint32_t kBackground = 0x25Cu;

// Deadlocked moby record fields (stride 0x100; verified from MobyProc 0x00470BF0):
// - +0x00 bounding sphere (4 floats in 1/1024 units)
// - +0x10 position (vec3)
// - +0x20 state (int8_t; < 0 inactive)
// - +0x2E occlusion word (mask byte at +0x2E, group index at +0x2F; RAC3 had +0x36)
// - +0x70 uniform scale (float; RAC3 had +0x2C)
// - +0x74 bangles mask (int16_t; RAC3 had +0x7C)
// - +0xA4 class id (int16_t; RAC3 had +0xAA)
// - +0xC0, +0xD0, +0xE0 rotation rows
constexpr std::uint32_t kMobyPos = 0x10u;
constexpr std::uint32_t kMobyState = 0x20u;
constexpr std::uint32_t kMobyOcclusion = 0x2Eu;
constexpr std::uint32_t kMobyScale = 0x70u;
constexpr std::uint32_t kMobyBangles = 0x74u;
constexpr std::uint32_t kMobyClass = 0xA4u;

constexpr int kBangleClasses = 100000;
constexpr int kBangles = 15;

template <typename T>
T at(std::span<const std::uint8_t> ram, std::uint32_t address) {
    T value{};

    address = openrac_guest_ram_address_for_size(address, static_cast<std::uint32_t>(ram.size()));

    // An address past the end of the memory read reads as zero, not out of bounds.
    if (address + sizeof(T) <= ram.size()) {
        std::memcpy(&value, ram.data() + address, sizeof(T));
    }

    return value;
}

renderer::Vec3 vec3(std::span<const std::uint8_t> ram, std::uint32_t address) {
    return {at<float>(ram, address), at<float>(ram, address + 4), at<float>(ram, address + 8)};
}

bool usable_vec3(const renderer::Vec3& v) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])
           && v[0] * v[0] + v[1] * v[1] + v[2] * v[2] > 1.0e-6f;
}

std::array<float, 4> moby_sphere(std::span<const std::uint8_t> ram, std::uint32_t address) {
    std::array<float, 4> sphere{};

    std::memcpy(sphere.data(), ram.data() + address, sizeof(sphere));

    // A sphere with no positive radius, or a NaN or infinite word, is a record not filled in yet:
    // no sphere.
    if (!(sphere[3] > 0.0f) || !std::all_of(sphere.begin(), sphere.end(), [](float value) {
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

std::optional<host::LiveMoby> read_live_moby(std::span<const std::uint8_t> ram, std::uint32_t m) {
    // A null moby, or one whose 0x100-byte record runs past the memory read, is not a moby to draw.
    if (m == 0 || m + 0x100u > ram.size()) {
        return std::nullopt;
    }

    const renderer::Vec3 pos = vec3(ram, m + kMobyPos);
    const float scale = at<float>(ram, m + kMobyScale);

    // A position or scale that is not a number, or a scale no live moby has, is a slot being set
    // up or torn down: not drawn.
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])
        || !std::isfinite(scale) || scale <= 0.0f || scale > 1000.0f) {
        return std::nullopt;
    }

    const renderer::Vec3 r0 = vec3(ram, m + 0xC0u);
    const renderer::Vec3 r1 = vec3(ram, m + 0xD0u);
    const renderer::Vec3 r2 = vec3(ram, m + 0xE0u);

    // The rotation rows must each be a real direction; zero or NaN rows would collapse or scatter
    // the model.
    if (!usable_vec3(r0) || !usable_vec3(r1) || !usable_vec3(r2)) {
        return std::nullopt;
    }

    host::LiveMoby live;

    live.address = m;
    live.class_id = at<std::int16_t>(ram, m + kMobyClass);
    live.occlusion = at<std::uint16_t>(ram, m + kMobyOcclusion);
    live.world_sphere = moby_sphere(ram, m);
    live.matrix = {
        r0[0] * scale,
        r0[1] * scale,
        r0[2] * scale,
        0.0f,
        r1[0] * scale,
        r1[1] * scale,
        r1[2] * scale,
        0.0f,
        r2[0] * scale,
        r2[1] * scale,
        r2[2] * scale,
        0.0f,
        pos[0],
        pos[1],
        pos[2],
        1.0f,
    };

    return live;
}

void add_drawn_parts(
    std::span<const std::uint8_t> ram,
    const host::LiveMoby& live,
    std::vector<host::LiveMoby>& mobys
) {
    const auto word = at<std::int16_t>(ram, live.address + kMobyBangles);

    // A moby with no bangle word, or a class number that is not a real class, draws as itself.
    if (word == 0 || live.class_id <= 0) {
        mobys.push_back(live);
        return;
    }

    const int owner = live.model_class > 0 ? live.model_class : live.class_id;
    unsigned mask = static_cast<std::uint16_t>(word) & 0x7FFFu;

    // With bit 15 set only the bangles draw (bangle 0 for none); clear, the mesh draws too.
    if (word < 0) {
        mask = std::max(mask, 1u);
    } else {
        mobys.push_back(live);
    }

    // Each of the class's bangles (sub-meshes), drawn as a model of its own.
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

float colour_byte(std::span<const std::uint8_t> ram, std::uint32_t address) {
    return static_cast<float>(at<std::uint32_t>(ram, address) & 0xFFu) / 255.0f;
}

host::GameState read_game_state(std::span<const std::uint8_t> ram, const Addresses& a) {
    host::GameState s;
    const renderer::Vec3 eye = vec3(ram, a.camera_rows - kEyeBeforeRows);
    const renderer::Vec3 forward = vec3(ram, a.camera_rows);
    const renderer::Vec3 left = vec3(ram, a.camera_rows + 0x10u);
    const renderer::Vec3 up = vec3(ram, a.camera_rows + 0x20u);

    // The camera rows read as a real eye and basis once the level's camera is set up; until then
    // the window keeps its own camera. A missing left row is rebuilt from up and forward.
    if (std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2])
        && usable_vec3(forward) && usable_vec3(up)) {
        s.camera_position = eye;
        s.forward = forward;
        s.left = usable_vec3(left) ? left : renderer::cross(up, forward);
        s.up = up;
    }

    // What MobyProc tests each moby's distance against (host::moby_proc_distance_fade): the view
    // matrix's third column, the near plane and the cap.
    if (a.moby_cap != 0) {
        host::GameState::MobyView moby_view;
        const std::uint32_t view = a.camera_rows - kViewBeforeRows;

        // The view matrix's third column, one row at a time.
        for (int i = 0; i < 3; ++i) {
            moby_view.depth_axis[static_cast<std::size_t>(i)] =
                at<float>(ram, view + 0x08u + 0x10u * static_cast<std::uint32_t>(i));
        }

        moby_view.near_plane = at<float>(ram, a.view_context + kNearPlane);
        moby_view.draw_cap = at<std::int32_t>(ram, a.moby_cap);
        s.moby_view = moby_view;
    }

    const float tx = at<float>(ram, a.view_context + kTanX);
    const float ty = at<float>(ram, a.view_context + kTanY);

    // Tangents outside a sane range are a view context not set yet; the window keeps its default.
    if (tx > 0.05f && tx < 10.0f && ty > 0.05f && ty < 10.0f) {
        s.tan_half_fov_x = tx;
        s.tan_half_fov_y = ty;
    }

    const float fx = at<float>(ram, a.view_context + kFocalX) * 32.0f;
    const float fy = at<float>(ram, a.view_context + kFocalY) * 32.0f;

    // Focal lengths outside a sane range are a view context not set yet; the window keeps its
    // default.
    if (fx > 16.0f && fx < 4096.0f && fy > 16.0f && fy < 4096.0f) {
        s.focal_x = fx;
        s.focal_y = fy;
    }

    // The fog colour's three channels, one byte each in a word.
    for (std::uint32_t c = 0; c < 3; ++c) {
        s.fog_colour[c] = colour_byte(ram, a.view_context + kFogColour + 4u * c);
    }

    const float fog_near = at<float>(ram, a.view_context + kFogNear);
    const float fog_far = at<float>(ram, a.view_context + kFogFar);

    // Fog distances that are not numbers or do not grow from near to far are a view context not set
    // yet: no fog from it.
    if (std::isfinite(fog_near) && std::isfinite(fog_far) && fog_far > fog_near) {
        s.fog_near = fog_near;
        s.fog_far = fog_far;
        s.fog_near_f = at<float>(ram, a.view_context + kFogNearF);
        s.fog_far_f = at<float>(ram, a.view_context + kFogFarF);
    }

    std::array<float, 3> background{};

    // The clear colour's three channels, one byte each in a word.
    for (std::uint32_t c = 0; c < 3; ++c) {
        background[c] = colour_byte(ram, a.view_context + kBackground + 4u * c);
    }

    s.background_colour = background;

    const auto ram_size = static_cast<std::uint32_t>(ram.size());

    const auto first =
        openrac_guest_ram_address_for_size(at<std::uint32_t>(ram, a.moby_start), ram_size);
    const auto end =
        openrac_guest_ram_address_for_size(at<std::uint32_t>(ram, a.moby_end), ram_size);

    // A moby list that is empty, runs past the memory read or is not whole 0x100-byte records is
    // not read; the state keeps its camera and fog.
    if (first == 0 || end <= first || end > ram.size() || (end - first) % 0x100u != 0) {
        return s;
    }

    // Each moby record in the list, 0x100 bytes apart.
    for (std::uint32_t m = first; m < end; m += 0x100u) {
        // A state byte of 0x80 or more marks a slot that is not live: nothing to draw.
        if (at<std::uint8_t>(ram, m + kMobyState) >= 0x80u) {
            continue;
        }

        // A record that reads as a live moby draws, with the bangles its word names.
        if (const auto live = read_live_moby(ram, m)) {
            add_drawn_parts(ram, *live, s.mobys);
        }
    }

    return s;
}

class Profile final : public host::GameProfile {
public:
    host::GameState read_state(std::span<const std::uint8_t> ram, int level) const override {
        (void)level;
        return read_game_state(ram, kMainAddresses);
    }

    std::optional<host::LiveMoby> read_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby
    ) const override {
        return read_live_moby(ram, moby);
    }

    void add_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby, std::vector<host::LiveMoby>& mobys
    ) const override {
        // A record that reads as a live moby draws, with the bangles its word names.
        if (const auto live = read_live_moby(ram, moby)) {
            add_drawn_parts(ram, *live, mobys);
        }
    }

    std::optional<std::uint8_t> moby_distance_fade(
        const std::uint8_t* moby, const host::GameState& state
    ) const override {
        return host::moby_proc_distance_fade(moby, state);
    }

    [[nodiscard]] bool sends_display_list() const override { return true; }

    // The NTSC-U draw buffer is at GS byte offset 0x001E8000 (FBP 0xF4, block 0x1E80; set in
    // 0x001DFCF4 alongside the 0x0000 display buffer).
    std::uint32_t draw_buffer_block() const override { return 0x1E80u; }

    // The main menu (main.elf, func_00437EB0) is 2D artwork (512x416 RGBA uploaded via
    // func_004E7E58) plus the 2D UI manager, not a 3D world.
    bool has_title_world() const override { return false; }

    bool frames_between_without_camera() const override { return true; }

    std::uint32_t occlusion_mask() const override { return kMainOcclusion; }

    std::uint32_t light_bank() const override { return kMainLightBank; }

    std::uint32_t shadow_directions() const override { return kMainShadowDirections; }
};

// The one instance, a constant for the program's life.
const Profile kProfile;

}  // namespace
}  // namespace openrac::game::rac4

namespace openrac::host {

const GameProfile& game_profile(std::string_view /*game*/) {
    return game::rac4::kProfile;
}

}  // namespace openrac::host
