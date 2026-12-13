// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Ratchet: Deadlocked (NTSC-U) profile (game/common/profile.h): reads the camera, view context,
// fog, and live mobys from the currently loaded level program via level-0 relocation
// (openrac_relocate_level_data), modeled directly on rac3-pal/profile.cpp.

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

// Level 0 addresses (verified from 00_multiplayer_menu.elf), relocated to the loaded level.
extern "C" int rac4_loading_active(void);  // host/render.c

constexpr std::uint32_t kL00CameraRows = 0x0022C9E0u;
constexpr std::uint32_t kL00ViewContext = 0x0023C640u;
constexpr std::uint32_t kL00MobyFirst = 0x00222454u;
constexpr std::uint32_t kL00MobyEnd = 0x00222470u;
constexpr std::uint32_t kL00MobyCap = 0x00222498u;
constexpr std::uint32_t kL00ShadowDirections = 0x00248380u;
constexpr std::uint32_t kL00LightBank = 0x00245080u;
constexpr std::uint32_t kL00OcclusionMask = 0x0023FC80u;
constexpr std::uint32_t kL00ClassData = 0x00248800u;
constexpr std::uint32_t kL00ClassNumbers = 0x00249070u;
// The boot program's copies of the camera rows and view context (its BuildViewMatrices against
// level 0's): the loading screen's camera (host/render.c).
constexpr std::uint32_t kBootCameraRows = 0x00229BE0u;
constexpr std::uint32_t kBootViewContext = 0x00237240u;
// Its light bank (MobyProc func_00470BF0 0x00470D0C, against level 0's 0x005E4734): the loading
// screen's mobys are lit from it.
constexpr std::uint32_t kBootLightBank = 0x0023F480u;

// BuildViewMatrices (L00:0x005ABAA8) and UpdateFog (L00:0x005ABEF8): same layout as RaC3.
constexpr std::uint32_t kEyeBeforeRows = 0x20u;
constexpr std::uint32_t kViewBeforeRows = 0x160u;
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

// Deadlocked Moby struct offsets (0x100 bytes; verified from MobyProc L00:0x005E4618 and decomp).
constexpr std::uint32_t kMobyPos = 0x10u;
constexpr std::uint32_t kMobyState = 0x20u;
constexpr std::uint32_t kMobyClassSlot = 0x22u;
constexpr std::uint32_t kMobyClassData = 0x24u;
constexpr std::uint32_t kMobyOcclusion = 0x2Eu;
constexpr std::uint32_t kMobyScale = 0x70u;
constexpr std::uint32_t kMobyPvars = 0xACu;
constexpr std::uint32_t kMobyClass = 0xBCu;
constexpr std::uint32_t kClassSlots = 0xF0u;

struct Addresses {
    std::uint32_t camera_rows = 0;
    std::uint32_t view_context = 0;
    std::uint32_t moby_first = 0;
    std::uint32_t moby_end = 0;
    std::uint32_t moby_cap = 0;
};

struct ClassTables {
    std::uint32_t data = 0;
    std::uint32_t numbers = 0;
};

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

std::array<float, 4> moby_sphere(std::span<const std::uint8_t> ram, std::uint32_t address) {
    std::array<float, 4> sphere{};

    // A sphere that would run past the memory read is no sphere.
    if (address + sizeof(sphere) > ram.size()) {
        return {};
    }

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

int drawn_class(
    std::span<const std::uint8_t> ram, std::uint32_t m, int class_id, const ClassTables& tables
) {
    // Without the level's class tables every moby is drawn as its own class.
    if (tables.data == 0 || tables.numbers == 0) {
        return -1;
    }

    const std::uint32_t slot = at<std::uint8_t>(ram, m + kMobyClassSlot);
    const std::uint32_t data = at<std::uint32_t>(ram, m + kMobyClassData);

    // The data at +0x24 must be the slot's own, or the moby's class number already says how it is
    // drawn.
    if (slot >= kClassSlots || data == 0
        || at<std::uint32_t>(ram, tables.data + 4 * slot) != data) {
        return -1;
    }

    const int drawn = at<std::int16_t>(ram, tables.numbers + 2 * slot);

    return drawn > 0 && drawn != class_id ? drawn : -1;
}

std::optional<host::LiveMoby> read_live_moby(
    std::span<const std::uint8_t> ram, std::uint32_t m, const ClassTables& tables
) {
    // A null moby, or one whose 0x100-byte record runs past the memory read, is not a moby to draw.
    if (m == 0 || m + 0x100u > ram.size()) {
        return std::nullopt;
    }

    const renderer::Vec3 pos = vec3(ram, m + kMobyPos);
    const float scale = at<float>(ram, m + kMobyScale);

    // A position or scale that is not sane is a record not built yet.
    if (!std::isfinite(pos[0]) || !std::isfinite(scale) || scale <= 0.0f || scale > 1000.0f) {
        return std::nullopt;
    }

    host::LiveMoby live;

    live.address = m;
    live.class_id = at<std::int16_t>(ram, m + kMobyClass);

    // A moby of a real class may be drawn as another class the level's tables give it
    // (drawn_class).
    if (live.class_id != 0) {
        live.model_class = drawn_class(ram, m, live.class_id, tables);
    }

    live.occlusion = at<std::uint16_t>(ram, m + kMobyOcclusion);
    live.world_sphere = moby_sphere(ram, m);
    const renderer::Vec3 r0 = vec3(ram, m + 0xC0u);
    const renderer::Vec3 r1 = vec3(ram, m + 0xD0u);
    const renderer::Vec3 r2 = vec3(ram, m + 0xE0u);

    const auto usable = [](const renderer::Vec3& r) {
        return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2])
               && r[0] * r[0] + r[1] * r[1] + r[2] * r[2] > 1.0e-6f;
    };

    // The rotation rows must each be a real direction; zero or NaN rows would collapse or scatter
    // the model.
    if (!usable(r0) || !usable(r1) || !usable(r2)) {
        return std::nullopt;
    }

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

// A class's bangles, as Going Commando's and Up Your Arsenal's: parts of its mesh past its LOD
// lists, which a moby draws by the bits of its bangle word. Deadlocked's is at +0x74 (an s16;
// MobyProc, func_00470BF0 0x00471274, and its bltz at 0x00471738): bit 15 clear, the class's mesh
// and the bangles of the bits set; set, those bangles alone (bangle 0 for none). His head is one:
// in Boot Camp his word is 0x1002, the armour's collar (1) and helmeted head (12). The export has
// each bangle as a class of its own (extractor/moby_class.py, BANGLE_CLASSES).
constexpr std::uint32_t kMobyBangles = 0x74u;
constexpr int kBangleClasses = 100000;
constexpr int kBangles = 15;

// Adds `live` to `mobys` once for each part the game draws of it: its class's mesh, its bangles.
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

host::GameState read_game_state(
    std::span<const std::uint8_t> ram, const Addresses& a, const ClassTables& tables
) {
    host::GameState s;

    // Before the camera rows and the view context are known there is nothing to read; the window
    // keeps its own camera.
    if (a.camera_rows < kViewBeforeRows || a.view_context == 0) {
        return s;
    }

    s.camera_position = vec3(ram, a.camera_rows - kEyeBeforeRows);
    s.forward = vec3(ram, a.camera_rows);
    s.left = vec3(ram, a.camera_rows + 0x10u);
    s.up = vec3(ram, a.camera_rows + 0x20u);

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

    // The fog colour's three channels, one word each.
    for (std::uint32_t c = 0; c < 3; ++c) {
        s.fog_colour[c] = colour_byte(ram, a.view_context + kFogColour + 4 * c);
    }

    s.fog_near = at<float>(ram, a.view_context + kFogNear);
    s.fog_far = at<float>(ram, a.view_context + kFogFar);
    s.fog_near_f = at<float>(ram, a.view_context + kFogNearF);
    s.fog_far_f = at<float>(ram, a.view_context + kFogFarF);
    std::array<float, 3> background{};

    // The background colour's three channels, one word each.
    for (std::uint32_t c = 0; c < 3; ++c) {
        background[c] = colour_byte(ram, a.view_context + kBackground + 4 * c);
    }

    s.background_colour = background;

    const auto ram_size = static_cast<std::uint32_t>(ram.size());

    const auto first =
        openrac_guest_ram_address_for_size(at<std::uint32_t>(ram, a.moby_first), ram_size);
    const auto end =
        openrac_guest_ram_address_for_size(at<std::uint32_t>(ram, a.moby_end), ram_size);

    // A moby list that is empty, runs past the memory read or is not whole 0x100-byte records is
    // not read; the state keeps its camera and fog.
    if (first == 0 || end <= first || end > ram.size() || (end - first) % 0x100u != 0) {
        return s;
    }

    // Each moby record in the list, 0x100 bytes apart.
    for (std::uint32_t m = first; m < end; m += 0x100u) {
        const auto state = static_cast<std::int8_t>(at<std::uint8_t>(ram, m + kMobyState));

        // A state of -1 ends the list: the records after it are unused.
        if (state == -1) {
            break;
        }

        // Any other negative state is a slot not live (freed or being torn down): nothing to draw.
        if (state < 0) {
            continue;
        }

        // A record that reads as a live moby draws, with the bangles its word names.
        if (const auto live = read_live_moby(ram, m, tables)) {
            add_drawn_parts(ram, *live, s.mobys);
        }
    }

    return s;
}

class Profile final : public host::GameProfile {
public:
    host::GameState read_state(std::span<const std::uint8_t> ram, int /*level*/) const override {
        return read_game_state(ram, addresses(), class_tables());
    }

    std::optional<host::LiveMoby> read_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby
    ) const override {
        return read_live_moby(ram, moby, class_tables());
    }

    void add_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby, std::vector<host::LiveMoby>& mobys
    ) const override {
        // With its bangles (add_drawn_parts).
        if (const auto live = read_live_moby(ram, moby, class_tables())) {
            add_drawn_parts(ram, *live, mobys);
        }
    }

    std::optional<std::uint8_t> moby_distance_fade(
        const std::uint8_t* moby, const host::GameState& state
    ) const override {
        return host::moby_proc_distance_fade(moby, state);
    }

    [[nodiscard]] bool sends_display_list() const override { return true; }

    // The Control Level's TV draws the host into a 256 x 256 buffer whose picture a world quad
    // then samples (as Going Commando's cockpit screen does).
    bool own_mobys_into_narrow_buffers() const override { return true; }

    bool has_levels() const override { return true; }

    bool has_title_world() const override { return false; }

    bool level_is_menus(int number) const override { return number == 0; }

    // The loading screen between levels draws the flight to Dreadzone Station: its planet and ship
    // (classes 7683 and 10086) and sky are loading pack 1's, extracted as level 97
    // (extractor/level.py load_wad_loading, wads.RAC4_NTSC.loading_packs).
    int loading_world() const override { return 97; }

    bool frames_between_without_camera() const override { return true; }

    std::uint32_t draw_buffer_block() const override { return 0x1E80u; }

    std::uint32_t moby_joint_cache() const override { return 0x58u; }

    std::uint32_t moby_pvars() const override { return kMobyPvars; }

    // MobyProc's glow list reads the colour at +0x60 (func_00470BF0, 0x004720C8).
    std::uint32_t moby_glow_word() const override { return 0x60; }

    // Boot Camp's target robots (class 0x2129) set 0x2000 and pulse their alpha byte 120..170.
    unsigned moby_hologram_mode() const override { return 0x2000; }

    // The robots also set 0x4000 (0x7530 lit, 0x6573 parked). The hub arrival scene's Ratchet
    // (class 8554, 0x2516) sets 0x2000 alone, counts its alpha byte up by 4 a tick and holds it
    // at 0x7F, the same as on a PS2 (measured), and is drawn solid there.
    unsigned moby_hologram_with() const override { return 0x4000; }

    std::uint32_t shadow_directions() const override {
        return openrac_guest_overlay() >= 0 ? openrac_relocate_level_data(0, kL00ShadowDirections)
                                            : 0u;
    }

    bool shadow_slab_on_up_axis() const override { return true; }

    std::uint32_t light_bank() const override {
        // While the loading screen's flight runs, its lights are the boot program's bank, not a
        // level's.
        if (rac4_loading_active() != 0) {
            return kBootLightBank;
        }

        return openrac_guest_overlay() >= 0 ? openrac_relocate_level_data(0, kL00LightBank) : 0u;
    }

    std::uint32_t occlusion_mask() const override {
        return openrac_guest_overlay() >= 0 ? openrac_relocate_level_data(0, kL00OcclusionMask)
                                            : 0u;
    }

    bool mobys_take_point_lights() const override { return true; }

    bool terrain_takes_point_lights() const override { return true; }

private:
    static Addresses addresses() {
        // The loading screen's flight (host/render.c): the boot program's camera, its mobys drawn
        // through its MobyProc (no level list to read).
        if (rac4_loading_active() != 0) {
            return {kBootCameraRows, kBootViewContext, 0, 0, kL00MobyCap};
        }

        // Outside a level program (front end, boot) there is no level camera or moby list to read.
        if (openrac_guest_overlay() < 0) {
            return {};
        }

        return {
            openrac_relocate_level_data(0, kL00CameraRows),
            openrac_relocate_level_data(0, kL00ViewContext),
            openrac_relocate_level_data(0, kL00MobyFirst),
            openrac_relocate_level_data(0, kL00MobyEnd),
            openrac_relocate_level_data(0, kL00MobyCap),
        };
    }

    static ClassTables class_tables() {
        // Outside a level program there are no class tables: every moby draws as its own class.
        if (openrac_guest_overlay() < 0) {
            return {};
        }

        return {
            openrac_relocate_level_data(0, kL00ClassData),
            openrac_relocate_level_data(0, kL00ClassNumbers),
        };
    }
};

const Profile kProfile;

}  // namespace
}  // namespace openrac::game::rac4

namespace openrac::host {

const GameProfile& game_profile(std::string_view /*game*/) {
    return game::rac4::kProfile;
}

}  // namespace openrac::host
