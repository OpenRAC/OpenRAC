// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "visuals": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "mod_api/internal.h"
#include "polaris/assets/textures/sharp_cells.h"

using namespace openrac;

namespace openrac::mods::detail {

int api_play_notice(openrac_mod* mod, const char* text) {
    // A notice with no mod behind it is not shown.
    if (mod == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_notice_lock);

    g_notice = text != nullptr ? text : "";

    return OPENRAC_HOOK_OK;
}

std::uint32_t api_sprite_tint(openrac_mod* mod, std::uint32_t rgb) {
    const auto previous = g_sprite_tint;

    // Without a mod the call only reads the tint.
    if (mod) {
        g_sprite_tint = rgb;
    }

    return previous;
}

namespace {

// The mod's prop `id` of this level load, null for one that is not; one gone with its level is let
// go. Under g_props_lock.
Prop* own_prop(const openrac_mod* mod, int id) {
    // No mod, or an id outside the props' array, names no prop.
    if (mod == nullptr || id < 0 || id >= static_cast<int>(g_props.size())) {
        return nullptr;
    }

    Prop& p = g_props[static_cast<std::size_t>(id)];

    // Another mod's prop, or a free slot, is not this mod's to touch.
    if (p.mod != mod) {
        return nullptr;
    }

    // The prop was made in an earlier level load: its slot is freed here.
    if (p.loads != loads_now()) {
        p = Prop{};
        return nullptr;
    }

    return &p;
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): openrac_api's C functions carry only the mod's pointer, no state pointer (11.4)

// The text each mod has copied into game memory (openrac_api.guest_text), by its address there.
// Cleared when openrac_guest_cache_generation changes. Game thread.
std::map<const openrac_mod*, std::map<std::string, openrac_gaddr>> g_guest_text;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace

openrac_gaddr api_guest_text(openrac_mod* mod, const char* text) {
    // No mod or no text: there is nothing to copy.
    if (!mod || !text) {
        return 0;
    }

    // Reads at most 1,024 bytes, one past the longest string allowed.
    const std::size_t length = strnlen(text, 1024);

    // A string is at most 1,023 bytes, its NUL not counted (openrac_mod.h, guest_text).
    if (length >= 1024) {
        return 0;
    }

    // The cache generation the copies in g_guest_text belong to; UINT64_MAX before the first call.
    static std::uint64_t generation = UINT64_MAX;
    const auto now = openrac_guest_cache_generation();

    // The addresses kept may be stale (a snapshot loaded), so every mod's copies are forgotten.
    if (generation != now) {
        g_guest_text.clear();
        generation = now;
    }

    auto& strings = g_guest_text[mod];

    // The same text again: its first copy is given back, not copied twice.
    if (const auto found = strings.find(text); found != strings.end()) {
        return found->second;
    }

    std::size_t bytes = length + 1;

    // Count the bytes this mod's copies take, each with its NUL.
    for (const auto& [s, address] : strings) {
        (void)address;
        bytes += s.size() + 1;
    }

    // Each mod may copy 64 KiB of text at most (openrac_mod.h, guest_text).
    if (bytes > 65536) {
        return 0;
    }

    const auto address = openrac_guest_string(text, length + 1);

    strings.emplace(text, address);

    return address;
}

int api_pickup_animation(openrac_mod* mod, int kind, int item) {
    // A game that does not offer the animation, or no mod, plays none and gives 0.
    return mod && openrac_game_play_host && openrac_game_play_host->pickup_animation
               ? openrac_game_play_host->pickup_animation(kind, item)
               : 0;
}

int api_moby_visuals(openrac_mod* mod, const openrac_moby_visual* visuals, int count) {
    // A list the interface does not describe changes nothing.
    if (!mod || count < 0 || count > OPENRAC_MOBY_VISUALS_MAX || (count && !visuals)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Each entry is checked before any is kept, so a bad one keeps none.
    for (int i = 0; i < count; ++i) {
        const auto& v = visuals[i];

        // A moby record is 0x100 bytes, a class 16 bits (assumed), a height 0 to 100 units.
        if (!v.moby || v.moby > UINT32_MAX - 0x100u || v.oclass < -1
            || (v.oclass > 0xFFFF
                && std::none_of(
                    mod->visual_definitions.begin(),
                    mod->visual_definitions.end(),
                    [&](const auto& definition) { return definition->id == v.oclass; }
                ))
            || !std::isfinite(v.height) || v.height < 0 || v.height > 100) {
            return OPENRAC_HOOK_UNKNOWN;
        }
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);

    std::erase_if(g_visuals, [&](const auto& set) {
        return set.mod == mod || set.loads != loads_now();
    });

    // The mod's old list is gone; count 0 only clears it.
    if (count) {
        g_visuals.push_back({mod, loads_now(), {visuals, visuals + count}});
    }

    // Each class not listed yet is added for the renderer to import.
    for (int i = 0; i < count; ++i) {
        // Class -1 hides the moby; there is no class to import.
        if (visuals[i].oclass < 0) {
            continue;
        }

        // A new class bumps the generation, so the renderer sees the list changed.
        if (std::find(g_visual_classes.begin(), g_visual_classes.end(), visuals[i].oclass)
            == g_visual_classes.end()) {
            g_visual_classes.push_back(visuals[i].oclass);
            ++g_visual_generation;
        }
    }

    return OPENRAC_HOOK_OK;
}

// Whether moby_material may draw `material` with `rgb`: a kind the port has, with a level only on
// energy and paint, an accent and the effects bit only on paint.
bool moby_material_known(std::uint32_t material, std::uint32_t rgb) {
    constexpr std::uint32_t kRgbMax = 0xFFFFFF;
    // Energy (1.25) and paint (1.34) carry a level in bits 8 to 11; the others none.
    constexpr std::uint32_t kLevels = 0xF00;
    // Paint (1.38) may carry an accent: its flag and colour in bits 12 to 24, the colour only with
    // the flag.
    constexpr std::uint32_t kAccentColour = 0xFFF000;
    constexpr std::uint32_t kAccentBits = kAccentColour | OPENRAC_MOBY_MATERIAL_PAINT_ACCENT;
    const std::uint32_t kind = OPENRAC_MOBY_MATERIAL_KIND(material);
    std::uint32_t extra = material & ~0xFFu;

    const bool levelled =
        kind == OPENRAC_MOBY_MATERIAL_ENERGY || kind == OPENRAC_MOBY_MATERIAL_PAINT;
    const bool accent_ok =
        kind == OPENRAC_MOBY_MATERIAL_PAINT
        && ((extra & OPENRAC_MOBY_MATERIAL_PAINT_ACCENT) != 0 || (extra & kAccentColour) == 0);

    // An accent is allowed on paint alone, and only its bits leave `extra`.
    if (accent_ok) {
        extra &= ~kAccentBits;
    }

    // Paint (1.39) may draw the moby's effects in its colour too.
    if (kind == OPENRAC_MOBY_MATERIAL_PAINT) {
        extra &= ~OPENRAC_MOBY_MATERIAL_PAINT_EFFECTS;
    }

    return kind <= OPENRAC_MOBY_MATERIAL_PAINT
           && (extra == 0 || (levelled && (extra & ~kLevels) == 0)) && rgb <= kRgbMax;
}

// Sets, changes or clears (OPENRAC_MOBY_MATERIAL_NONE) `mod`'s material on `moby` for this level
// load (interface 1.23, obsidian 1.24, energy 1.25, paint 1.34); the renderer reads them with
// moby_materials. Writes no game memory.
int api_moby_material(
    openrac_mod* mod, openrac_gaddr moby, std::uint32_t material, std::uint32_t rgb
) {
    // A moby record is 0x100 bytes; one that would end past the address space is no moby.
    constexpr openrac_gaddr kMobyBytes = 0x100;

    // A call the interface does not describe changes nothing.
    if (mod == nullptr || moby == 0 || moby > UINT32_MAX - kMobyBytes
        || !moby_material_known(material, rgb)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::uint32_t loads = loads_now();
    const std::lock_guard<std::mutex> lock(g_props_lock);

    std::erase_if(g_materials, [&](const MaterialEntry& e) {
        return e.loads != loads || (e.mod == mod && e.material.moby == moby);
    });

    // NONE only clears; the others go last, so this mod's newest material is drawn over older ones.
    if (material == OPENRAC_MOBY_MATERIAL_NONE) {
        return OPENRAC_HOOK_OK;
    }

    const auto own = std::count_if(g_materials.begin(), g_materials.end(), [&](const auto& e) {
        return e.mod == mod;
    });

    // A mod that never clears its materials stops at the cap, not at the memory's end.
    if (own >= OPENRAC_MOBY_MATERIALS_MAX) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    g_materials.push_back({mod, loads, {moby, material, rgb}, -1});

    return OPENRAC_HOOK_OK;
}

// Sets or clears (OPENRAC_MOBY_MATERIAL_NONE) `mod`'s material on every moby of `oclass` in `scope`
// for this level load (interface 1.34); the renderer reads them with class_materials. Writes no game
// memory.
int api_moby_material_class(
    openrac_mod* mod, int oclass, std::uint32_t scope, std::uint32_t material, std::uint32_t rgb
) {
    constexpr std::uint32_t kScopes = OPENRAC_MODEL_WORLD | OPENRAC_MODEL_MENU;

    // A call the interface does not describe changes nothing.
    if (mod == nullptr || oclass < 0 || scope == 0 || (scope & ~kScopes) != 0
        || !moby_material_known(material, rgb)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::uint32_t loads = loads_now();
    const std::lock_guard<std::mutex> lock(g_props_lock);

    // Each scope the call names, on its own.
    for (const std::uint32_t bit : {OPENRAC_MODEL_WORLD, OPENRAC_MODEL_MENU}) {
        // A scope the call does not name is left as it is.
        if ((scope & bit) == 0) {
            continue;
        }

        const auto held = g_class_materials.find({oclass, bit});

        // NONE takes this mod's off; another mod's, or one of an older level load, stays or goes
        // as the last set would.
        if (material == OPENRAC_MOBY_MATERIAL_NONE) {
            // Only this mod's material, or a stale one, is taken off.
            if (held != g_class_materials.end()
                && (held->second.mod == mod || held->second.loads != loads)) {
                g_class_materials.erase(held);
            }

            continue;
        }

        g_class_materials[{oclass, bit}] = ClassMaterial{mod, loads, material, rgb};
    }

    return OPENRAC_HOOK_OK;
}

// A mesh a prop of level load `loads` is made of: the front end holds it in the scene it has. The
// first mesh of a level load starts the list again (the last one's props are all gone, and their
// meshes are not needed), and a mesh the load has asked for already is not added twice. Under
// g_props_lock.
void note_prop_mesh(std::uint32_t loads, const std::filesystem::path& mesh) {
    // A new level load starts the list again.
    if (g_prop_meshes_loads != loads) {
        g_prop_meshes_loads = loads;

        // The front end only reloads when the list it has changes.
        if (!g_prop_meshes.empty()) {
            g_prop_meshes.clear();
            ++g_prop_generation;
        }
    }

    // A mesh no prop of this level load has asked for yet: the front end loads it into the scene
    // it has (no new read of the level).
    if (std::find(g_prop_meshes.begin(), g_prop_meshes.end(), mesh) == g_prop_meshes.end()) {
        g_prop_meshes.push_back(mesh);
        ++g_prop_generation;
    }
}

int api_prop_create(openrac_mod* mod, const char* mesh_path) {
    std::int32_t level = -1;

    // A prop belongs to a level, so none is made outside one.
    if (mod == nullptr || !in_level(phase_now(&level))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::filesystem::path mesh = mod_file(mod, mesh_path);

    // A prop's mesh is a glTF binary file that exists in the mod's folder or the levels' pack.
    if (mesh.empty() || mesh.extension() != ".glb") {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    const std::uint32_t loads = loads_now();

    // Props of an earlier level load are gone with their level; their slots are freed first.
    for (Prop& p : g_props) {
        // A slot in use by a stale prop is cleared.
        if (p.mod != nullptr && p.loads != loads) {
            p = Prop{};
        }
    }

    // A new mesh of this level load is refused past OPENRAC_PROP_MESHES_MAX, before a prop is made.
    const bool same_load = g_prop_meshes_loads == loads;

    const bool listed =
        same_load
        && std::find(g_prop_meshes.begin(), g_prop_meshes.end(), mesh) != g_prop_meshes.end();

    // Only a mesh this level load has not listed yet counts against the cap.
    if (!listed && same_load && g_prop_meshes.size() >= OPENRAC_PROP_MESHES_MAX) {
        log::warn(
            "mods: {} asked for prop mesh {} past the {} meshes a level load may use: not made",
            mod_id(mod),
            mesh.filename().string(),
            OPENRAC_PROP_MESHES_MAX
        );
        return OPENRAC_HOOK_UNKNOWN;
    }

    // The first free slot takes the prop, and its index is the prop's id.
    for (std::size_t i = 0; i < g_props.size(); ++i) {
        // A slot some mod holds is skipped.
        if (g_props[i].mod != nullptr) {
            continue;
        }

        g_props[i] = Prop{mod, mesh, loads};
        note_prop_mesh(loads, mesh);
        return static_cast<int>(i);
    }

    return OPENRAC_HOOK_UNKNOWN;
}

namespace {

// Returns whether each of the `n` floats at `v` is a number.
bool all_finite(const float* v, int n) {
    return std::all_of(v, v + n, [](float f) { return std::isfinite(f); });
}

// Returns whether `pose` is of this interface, with a number in each field its flags say is read.
// A matrix pose reads the 16 floats of `matrix`; the other kind its place, quaternion, scale.
bool prop_pose_readable(const openrac_prop_pose* pose) {
    // A pose from an older interface changes nothing.
    if (pose == nullptr || pose->size < sizeof(openrac_prop_pose)) {
        return false;
    }

    // The pose's flags say which of its fields are read.
    const bool placed = (pose->flags & OPENRAC_PROP_MATRIX) != 0
                            ? all_finite(pose->matrix, 16)
                            : all_finite(pose->position, 3) && all_finite(pose->rotation, 4)
                                  && all_finite(&pose->scale, 1);

    // The tint is read only when the flags give one.
    return placed && ((pose->flags & OPENRAC_PROP_TINT) == 0 || all_finite(pose->tint, 4));
}

// Writes the matrix of `pose`'s place, rotation and scale into `matrix`: the rotation's matrix (a
// unit quaternion), each axis scaled, then the place.
void place_rotation_scale(const openrac_prop_pose& pose, std::array<float, 16>& matrix) {
    const float x = pose.rotation[0];
    const float y = pose.rotation[1];
    const float z = pose.rotation[2];
    const float w = pose.rotation[3];
    const float s = pose.scale;

    const float m[9] = {
        1 - 2 * (y * y + z * z),
        2 * (x * y + z * w),
        2 * (x * z - y * w),
        2 * (x * y - z * w),
        1 - 2 * (x * x + z * z),
        2 * (y * z + x * w),
        2 * (x * z + y * w),
        2 * (y * z - x * w),
        1 - 2 * (x * x + y * y),
    };

    // Columns 0 to 2 of the 4x4 matrix take the scaled rotation; their last row is 0.
    for (std::size_t c = 0; c < 3; ++c) {
        // Row r of column c, at 4 floats a column in the matrix and 3 in `m`.
        for (std::size_t r = 0; r < 3; ++r) {
            matrix[4 * c + r] = m[3 * c + r] * s;
        }

        matrix[4 * c + 3] = 0.0f;
    }

    // Column 3 (floats 12 to 15) is the place, with w 1.
    matrix[12] = pose.position[0];
    matrix[13] = pose.position[1];
    matrix[14] = pose.position[2];
    matrix[15] = 1.0f;
}

}  // namespace

int api_prop_pose(openrac_mod* mod, int id, const openrac_prop_pose* pose) {
    // A pose from an older interface, or with a value that is not a number, changes nothing.
    if (!prop_pose_readable(pose)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    Prop* p = own_prop(mod, id);

    // Not one of this mod's props of this level load.
    if (p == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // A matrix pose is kept as given: 16 floats, column by column (assumed).
    if ((pose->flags & OPENRAC_PROP_MATRIX) != 0) {
        std::copy(pose->matrix, pose->matrix + 16, p->matrix.begin());
    } else {
        place_rotation_scale(*pose, p->matrix);
    }

    // A tint given with the pose (red, green, blue, alpha); without one the prop is drawn untinted.
    if ((pose->flags & OPENRAC_PROP_TINT) != 0) {
        std::copy(pose->tint, pose->tint + 4, p->tint.begin());
        // A blend past the last the interface names falls back to 0, drawn as it is.
        p->blend = pose->blend <= OPENRAC_PROP_ADD ? static_cast<int>(pose->blend) : 0;
    } else {
        p->tint = {1.0f, 1.0f, 1.0f, 1.0f};
        p->blend = 0;
    }

    p->posed = true;
    p->attached_moby = 0;
    p->attached_joint = -1;

    return OPENRAC_HOOK_OK;
}

// A prop fixed to a moby's joint (interface 1.18): the renderer places it each frame
// (frontend/frame.cpp), `matrix` kept as its offset in the joint's frame.
// NOLINTNEXTLINE(readability-function-size): six parameters, the signature of openrac_api.prop_attach (openrac_mod.h)
int api_prop_attach(
    openrac_mod* mod,
    int id,
    std::int32_t slot,
    std::int32_t joint,
    std::uint32_t flags,
    const float offset[16]
) {
    // A negative slot names no moby; 0 then refuses the call below.
    const gaddr moby = slot >= 0 ? moby_address(slot) : 0;

    // An attach point of the hero's (as hero_held names them): the game's own list says its joint.
    // The game may not list attach points; then no joint, and the call is refused.
    if ((flags & OPENRAC_ATTACH_HELD) != 0) {
        joint = g_play != nullptr && g_play->attach_point_joint != nullptr && joint >= 0
                    ? g_play->attach_point_joint(moby, joint)
                    : -1;
    }

    // No moby, no joint, or an offset (a 4x4 matrix) with a value not a number: nothing changes.
    if (moby == 0 || joint < 0
        || (offset != nullptr
            && !std::all_of(offset, offset + 16, [](float f) { return std::isfinite(f); }))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    Prop* p = own_prop(mod, id);

    // Not one of this mod's props of this level load.
    if (p == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // No offset places the prop on the joint itself: the identity matrix.
    if (offset != nullptr) {
        std::copy(offset, offset + 16, p->matrix.begin());
    } else {
        p->matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    }

    // A new moby or joint has no drawn place yet, so prop_frame waits for the next draw.
    if (p->attached_moby != moby || p->attached_joint != joint) {
        p->was_placed = false;  // not drawn on this joint yet
    }

    p->attached_moby = moby;
    p->attached_joint = joint;
    p->posed = true;

    return OPENRAC_HOOK_OK;
}

// Where a prop was drawn last (interface 1.18): its pose, or, fixed to a joint, the matrix the
// renderer drew it with (prop_placed).
int api_prop_frame(openrac_mod* mod, int id, float out[16]) {
    // There is nowhere to write the matrix.
    if (out == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    const Prop* p = own_prop(mod, id);

    // A prop never posed, or fixed to a joint and not drawn there yet, has no place to give.
    if (p == nullptr || !p->posed || (p->attached_moby != 0 && !p->was_placed)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // A prop on a joint gives where it was drawn; a posed one its pose.
    const std::array<float, 16>& m = p->attached_moby != 0 ? p->placed : p->matrix;

    std::copy(m.begin(), m.end(), out);

    return OPENRAC_HOOK_OK;
}

// Interface 1.33: the prop's joint matrices, replacing its last (none: its bind pose). All of them or
// none: a value that is not a number, or too many joints, leaves the skin as it was.
int api_prop_set_skin(
    openrac_mod* mod, int id, const float* joint_matrices, std::uint32_t joint_count
) {
    // Too many joints, or a count with no matrices, leaves the skin as it was.
    if (joint_count > OPENRAC_PROP_JOINTS_MAX || (joint_count > 0 && joint_matrices == nullptr)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    std::shared_ptr<std::vector<std::array<float, 16>>> skin;

    // Count 0 leaves `skin` empty: the prop goes back to its bind pose.
    if (joint_count > 0) {
        const std::size_t count = static_cast<std::size_t>(joint_count);

        // Every float of every 4x4 matrix is checked before any is kept.
        for (std::size_t i = 0; i < count * 16; ++i) {
            // A value that is not a number keeps the old skin.
            if (!std::isfinite(joint_matrices[i])) {
                return OPENRAC_HOOK_UNKNOWN;
            }
        }

        skin = std::make_shared<std::vector<std::array<float, 16>>>(count);
        std::memcpy(skin->data(), joint_matrices, count * sizeof(std::array<float, 16>));
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    Prop* p = own_prop(mod, id);

    // Not one of this mod's props of this level load.
    if (p == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    p->skin = std::move(skin);

    return OPENRAC_HOOK_OK;
}

int api_prop_hide(openrac_mod* mod, int id, int hidden) {
    const std::lock_guard<std::mutex> lock(g_props_lock);
    Prop* p = own_prop(mod, id);

    // Not one of this mod's props of this level load.
    if (p == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    p->hidden = hidden != 0;

    return OPENRAC_HOOK_OK;
}

int api_prop_remove(openrac_mod* mod, int id) {
    const std::lock_guard<std::mutex> lock(g_props_lock);
    Prop* p = own_prop(mod, id);

    // Not one of this mod's props of this level load.
    if (p == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    *p = Prop{};

    return OPENRAC_HOOK_OK;
}

int api_haze_set(openrac_mod* mod, const openrac_haze* patches, int count) {
    std::int32_t level = -1;

    // A list the interface does not describe, or haze outside a level, changes nothing; 0 clears.
    if (mod == nullptr || count < 0 || (count > 0 && patches == nullptr)
        || (count > 0 && !in_level(phase_now(&level)))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_haze_lock);
    const std::uint32_t loads = loads_now();
    std::size_t others = 0;

    // Count the patches the other mods hold this level load: the cap is for all mods.
    for (const Haze& h : g_haze) {
        // This mod's own patches are replaced, and stale ones are gone, so neither counts.
        if (h.mod != mod && h.loads == loads) {
            others += h.patches.size();
        }
    }

    // The new list would take the patches past the cap.
    if (others + static_cast<std::size_t>(count) > OPENRAC_HAZE_MAX) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Every patch is checked before any is kept.
    for (int i = 0; i < count; ++i) {
        const openrac_haze& p = patches[i];

        // A patch needs a finite place and a radius and strength of 0 or more.
        if (!std::all_of(p.position, p.position + 3, [](float v) { return std::isfinite(v); })
            || !std::isfinite(p.radius) || !std::isfinite(p.strength) || p.radius < 0.0f
            || p.strength < 0.0f) {
            return OPENRAC_HOOK_UNKNOWN;
        }
    }

    std::erase_if(g_haze, [&](const Haze& h) { return h.mod == mod || h.loads != loads; });

    // The mod's old list is gone; count 0 only clears it.
    if (count > 0) {
        g_haze.push_back({mod, loads, std::vector<openrac_haze>(patches, patches + count)});
    }

    return OPENRAC_HOOK_OK;
}

int api_hud_text_set(openrac_mod* mod, const openrac_hud_text* lines, int count) {
    std::int32_t level = -1;

    // A list the interface does not describe, or lines outside a level, change nothing; 0 clears.
    if (mod == nullptr || count < 0 || (count > 0 && lines == nullptr)
        || (count > 0 && !in_level(phase_now(&level)))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Every line is checked before any is kept.
    for (int i = 0; i < count; ++i) {
        const openrac_hud_text& l = lines[i];

        const bool ended =
            std::find(std::begin(l.text), std::end(l.text), '\0') != std::end(l.text);
        const auto within = [](float v, float lo, float hi) {
            return std::isfinite(v) && v >= lo && v <= hi;
        };

        // A line needs its NUL, a place on the screen from 0 to 1, and a scale from 0.25 to 4.
        if (!ended || !within(l.x, 0.0f, 1.0f) || !within(l.y, 0.0f, 1.0f)
            || !within(l.scale, 0.25f, 4.0f)) {
            return OPENRAC_HOOK_UNKNOWN;
        }
    }

    const std::lock_guard<std::mutex> lock(g_hud_lock);
    const std::uint32_t loads = loads_now();
    std::size_t others = 0;

    // Count the lines the other mods hold this level load: the cap is for all mods.
    for (const HudTexts& h : g_hud) {
        // This mod's own lines are replaced, and stale ones are gone, so neither counts.
        if (h.mod != mod && h.loads == loads) {
            others += h.lines.size();
        }
    }

    // The new list would take the lines past the cap.
    if (others + static_cast<std::size_t>(count) > OPENRAC_HUD_TEXTS_MAX) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    std::erase_if(g_hud, [&](const HudTexts& h) { return h.mod == mod || h.loads != loads; });

    // The mod's old list is gone; count 0 only clears it.
    if (count > 0) {
        g_hud.push_back({mod, loads, std::vector<openrac_hud_text>(lines, lines + count)});
    }

    return OPENRAC_HOOK_OK;
}

namespace {

// The mod's model `handle` of this level load, null for one that is not; one gone with its level is
// let go. Under g_props_lock.
Model* own_model(const openrac_mod* mod, int handle) {
    // No mod, or a handle outside the models' array, names no model.
    if (mod == nullptr || handle < 0 || handle >= static_cast<int>(g_models.size())) {
        return nullptr;
    }

    Model& m = g_models[static_cast<std::size_t>(handle)];

    // Another mod's model, or a free slot, is not this mod's to use.
    if (m.mod != mod) {
        return nullptr;
    }

    // The model was made in an earlier level load: its slot is freed here.
    if (m.loads != loads_now()) {
        m = Model{};
        return nullptr;
    }

    return &m;
}

}  // namespace

int api_model_create(openrac_mod* mod, const char* mesh_path) {
    std::int32_t level = -1;

    // A model belongs to a level, so none is made outside one.
    if (mod == nullptr || !in_level(phase_now(&level))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::filesystem::path mesh = mod_file(mod, mesh_path);

    // A model's mesh is a glTF binary file that exists in the mod's folder or the levels' pack.
    if (mesh.empty() || mesh.extension() != ".glb") {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    const std::uint32_t loads = loads_now();
    int free_handle = -1;

    // One pass frees stale slots, finds this mod's model of the same mesh, and the first free slot.
    for (std::size_t i = 0; i < g_models.size(); ++i) {
        Model& m = g_models[i];

        // A model of an earlier level load is gone with its level.
        if (m.mod != nullptr && m.loads != loads) {
            m = Model{};
        }

        // The mod made a model of this mesh already: the same handle is given back.
        if (m.mod == mod && m.mesh == mesh) {
            return static_cast<int>(i);
        }

        // The first free slot is kept for a new model.
        if (m.mod == nullptr && free_handle < 0) {
            free_handle = static_cast<int>(i);
        }
    }

    // Every slot is taken.
    if (free_handle < 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    g_models[static_cast<std::size_t>(free_handle)] = Model{mod, mesh, loads};
    note_prop_mesh(loads, mesh);

    return free_handle;
}

int api_moby_model_class(
    openrac_mod* mod, int oclass, std::uint32_t scope, const openrac_moby_model* m
) {
    constexpr std::uint32_t kScopes = OPENRAC_MODEL_WORLD | OPENRAC_MODEL_MENU;

    // A call the interface does not describe changes nothing: no flags here, a finite 4x4 matrix.
    if (mod == nullptr || oclass < 0 || scope == 0 || (scope & ~kScopes) != 0 || m == nullptr
        || m->size < sizeof(openrac_moby_model) || m->flags != 0
        || !std::all_of(m->matrix, m->matrix + 16, [](float f) { return std::isfinite(f); })) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    const std::uint32_t loads = loads_now();

    // One mod per class and scope: a live override of another mod in any of the scopes asked for.
    for (const std::uint32_t bit : {OPENRAC_MODEL_WORLD, OPENRAC_MODEL_MENU}) {
        const auto held = g_class_models.find({oclass, bit});

        // Only a scope the call names, where an override is held, can refuse it.
        if ((scope & bit) != 0 && held != g_class_models.end()) {
            // An override of an earlier level load is no one's, and goes.
            if (held->second.loads != loads) {
                g_class_models.erase(held);
            } else if (held->second.mod != mod) {
                return OPENRAC_HOOK_TAKEN;
            }
        }
    }

    // A negative model takes the override off; any other must be this mod's model.
    const Model* model = m->model >= 0 ? own_model(mod, m->model) : nullptr;

    // The model named is not one of this mod's of this level load.
    if (m->model >= 0 && model == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Each scope the call names takes the model, or loses the override for no model.
    for (const std::uint32_t bit : {OPENRAC_MODEL_WORLD, OPENRAC_MODEL_MENU}) {
        // A scope the call does not name is left as it is.
        if ((scope & bit) == 0) {
            continue;
        }

        // No model: the override of this scope is taken off.
        if (model == nullptr) {
            g_class_models.erase({oclass, bit});
            continue;
        }

        ClassModel& c = g_class_models[{oclass, bit}];

        c.mod = mod;
        c.loads = loads;
        c.mesh = model->mesh;
        std::copy(m->matrix, m->matrix + 16, c.matrix.begin());
    }

    return OPENRAC_HOOK_OK;
}

int api_moby_model_slot(openrac_mod* mod, int slot, const openrac_moby_model* m) {
    // A call the interface does not describe changes nothing: no flags here, a finite 4x4 matrix.
    if (mod == nullptr || g_play == nullptr || m == nullptr || m->size < sizeof(openrac_moby_model)
        || m->flags != 0
        || !std::all_of(m->matrix, m->matrix + 16, [](float f) { return std::isfinite(f); })) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const gaddr address = moby_address(slot);
    // An empty slot has no class.
    const int oclass = address != 0 ? MobyClasses().of(slot) : -1;
    const std::lock_guard<std::mutex> lock(g_props_lock);
    const auto now = g_slot_models.find(slot);
    // An override the moby it was set on has left (its slot freed or made again) is no one's.
    bool held = false;

    // An override is held on this slot: still valid, and whose.
    if (now != g_slot_models.end()) {
        held = now->second.loads == loads_now() && now->second.address == address
               && now->second.oclass == oclass;

        // A stale override is dropped; a live one of another mod refuses the call.
        if (!held) {
            g_slot_models.erase(now);
        } else if (now->second.mod != mod) {
            return OPENRAC_HOOK_TAKEN;
        }
    }

    // A negative model takes this mod's override off the slot.
    if (m->model < 0) {
        // Only an override still valid is there to take off.
        if (held) {
            g_slot_models.erase(slot);
        }

        return OPENRAC_HOOK_OK;
    }

    const Model* model = own_model(mod, m->model);

    // A model that is not this mod's, or an empty slot, sets nothing.
    if (model == nullptr || address == 0 || oclass < 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    SlotModel& s = g_slot_models[slot];

    s.mod = mod;
    s.address = address;
    s.oclass = oclass;
    s.loads = loads_now();
    s.mesh = model->mesh;
    std::copy(m->matrix, m->matrix + 16, s.matrix.begin());
    s.hidden = false;

    return OPENRAC_HOOK_OK;
}

namespace {

// Returns whether `m` is a call moby_model_at describes: of this interface, HIDE_NATIVE the one flag
// and with no model, and a finite matrix.
bool moby_model_at_described(const openrac_moby_model* m) {
    return m != nullptr && m->size >= sizeof(openrac_moby_model)
           && (m->flags & ~OPENRAC_MODEL_HIDE_NATIVE) == 0
           && ((m->flags & OPENRAC_MODEL_HIDE_NATIVE) == 0 || m->model < 0)
           && std::all_of(m->matrix, m->matrix + 16, [](float f) { return std::isfinite(f); });
}

// Sets `mod`'s override of the moby at `address`, of class `oclass`: `model`'s mesh placed by
// `m`'s matrix, or, with no model, the game's own model hidden and none drawn in its place. The
// caller holds g_props_lock.
void set_address_model(
    const openrac_mod* mod,
    std::uint32_t address,
    std::int32_t oclass,
    const openrac_moby_model& m,
    const Model* model
) {
    SlotModel& s = g_address_models[address];

    s.mod = mod;
    s.address = address;
    s.oclass = oclass;
    s.loads = loads_now();

    // With a model its mesh is drawn; without one the moby is drawn with nothing.
    if (model != nullptr) {
        s.mesh = model->mesh;
    } else {
        s.mesh.clear();
    }

    std::copy(m.matrix, m.matrix + 16, s.matrix.begin());
    s.hidden = model == nullptr;
}

}  // namespace

// Interface 1.33: the moby at `address`, whether or not the level's list holds it. Its class is the game's
// own at that address (moby_class_at), so an override goes when the class there changes.
int api_moby_model_at(openrac_mod* mod, std::uint32_t address, const openrac_moby_model* m) {
    // A call the interface does not describe changes nothing.
    if (mod == nullptr || g_play == nullptr || !moby_model_at_described(m)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::int32_t oclass =
        // No address, or a game that cannot say a class, gives no class.
        address != 0 && g_play->moby_class_at != nullptr ? g_play->moby_class_at(address) : -1;
    const std::lock_guard<std::mutex> lock(g_props_lock);
    const auto now = g_address_models.find(address);
    // An override whose moby's class changed, or whose level is gone, is no one's.
    bool held = false;

    // An override is held at this address: still valid, and whose.
    if (now != g_address_models.end()) {
        held = now->second.loads == loads_now() && now->second.oclass == oclass;

        // A stale override is dropped; a live one of another mod refuses the call.
        if (!held) {
            g_address_models.erase(now);
        } else if (now->second.mod != mod) {
            return OPENRAC_HOOK_TAKEN;
        }
    }

    // No model and no hiding takes this mod's override off the address.
    if (m->model < 0 && (m->flags & OPENRAC_MODEL_HIDE_NATIVE) == 0) {
        // Only an override still valid is there to take off.
        if (held) {
            g_address_models.erase(address);
        }

        return OPENRAC_HOOK_OK;
    }

    // HIDE_NATIVE hides the game's own model and draws none in its place.
    if ((m->flags & OPENRAC_MODEL_HIDE_NATIVE) != 0) {
        // There is no moby of a known class at the address to hide.
        if (address == 0 || oclass < 0) {
            return OPENRAC_HOOK_UNKNOWN;
        }

        set_address_model(mod, address, oclass, *m, nullptr);
        return OPENRAC_HOOK_OK;
    }

    const Model* model = own_model(mod, m->model);

    // A model that is not this mod's, or no moby of a known class there, sets nothing.
    if (model == nullptr || oclass < 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    set_address_model(mod, address, oclass, *m, model);

    return OPENRAC_HOOK_OK;
}

namespace {

// Both particle calls: the play phase and the game's host. Returns the answer of the call.
int particle_start_ex(const openrac_game_particle_spawn& spawn) {
    std::int32_t level = -1;

    // Particles start only while the game plays, in a game that offers them.
    if (g_play == nullptr || g_play->particle_spawn_ex == nullptr
        || phase_now(&level) != OPENRAC_PLAY_PLAYING) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const int made = g_play->particle_spawn_ex(&spawn);

    // The game made the particle.
    if (made > 0) {
        return OPENRAC_HOOK_OK;
    }

    // 0 means the game's particles are all in use; below 0, it refused the call.
    return made == 0 ? OPENRAC_HOOK_FULL : OPENRAC_HOOK_UNKNOWN;
}

// Returns whether all three floats of a particle's vector are numbers.
bool particle_finite(const float v[3]) {
    return std::all_of(v, v + 3, [](float x) { return std::isfinite(x); });
}

}  // namespace

int api_particle_spawn_ex(openrac_mod* mod, const openrac_particle_spawn* spawn) {
    // A spawn the interface does not describe starts nothing: each field within the limits
    // openrac_mod.h gives it, and no flag but CHILDREN.
    if (mod == nullptr || spawn == nullptr || spawn->size < sizeof(openrac_particle_spawn)
        || spawn->kind > OPENRAC_PARTICLE_SPARK || !particle_finite(spawn->position)
        || !particle_finite(spawn->velocity) || !std::isfinite(spawn->particle_size)
        || spawn->particle_size <= 0.0f || spawn->particle_size > OPENRAC_PARTICLE_SIZE_MAX
        || spawn->life_ticks < 1 || spawn->life_ticks > OPENRAC_PARTICLE_LIFE_MAX
        || (spawn->flags & ~OPENRAC_PARTICLE_CHILDREN) != 0 || spawn->texture < -1
        || spawn->texture > OPENRAC_PARTICLE_BYTE_MAX || spawn->blend < -1
        || spawn->blend > OPENRAC_PARTICLE_BYTE_MAX || !std::isfinite(spawn->rot)
        || std::fabs(spawn->rot) > OPENRAC_PARTICLE_ROT_MAX) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    openrac_game_particle_spawn g{};

    g.kind = spawn->kind;
    std::copy(spawn->position, spawn->position + 3, g.position);
    std::copy(spawn->velocity, spawn->velocity + 3, g.velocity);
    g.size = spawn->particle_size;
    g.life_ticks = spawn->life_ticks;
    g.color = spawn->color;
    g.color_end = spawn->color_end;
    g.flags = spawn->flags;
    g.texture = spawn->texture;
    g.blend = spawn->blend;
    g.rot = spawn->rot;

    return particle_start_ex(g);
}

// openrac_api.particle_texture_register (1.33): the texture is checked here, then the game's renderer
// stages it. Played levels only, as the particle calls.
int api_particle_texture_register(openrac_mod* mod, const openrac_particle_texture* texture) {
    std::int32_t level = -1;

    // A texture the interface does not describe, a game that cannot stage one, or no play: refused.
    if (mod == nullptr || texture == nullptr || texture->size < sizeof(openrac_particle_texture)
        || g_play == nullptr || g_play->particle_texture_register == nullptr
        || phase_now(&level) != OPENRAC_PLAY_PLAYING) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const int id = g_play->particle_texture_register(texture->indices, texture->clut);

    // Ids of mods' textures start at OPENRAC_PARTICLE_TEXTURE_FIRST; a lower answer is no id.
    if (id >= OPENRAC_PARTICLE_TEXTURE_FIRST) {
        return id;
    }

    // 0 means every texture slot is taken; any other answer, the game refused it.
    return id == 0 ? OPENRAC_HOOK_FULL : OPENRAC_HOOK_UNKNOWN;
}

int api_hud_hide(openrac_mod* mod, int hidden) {
    // Hiding the HUD needs a mod to hold it hidden.
    if (mod == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_hud_lock);
    const std::uint32_t loads = loads_now();

    std::erase_if(g_hud_hidden, [&](const auto& h) { return h.first == mod || h.second != loads; });

    // The mod's old hold is gone; only a new hide adds one.
    if (hidden != 0) {
        g_hud_hidden.emplace_back(mod, loads);
    }

    return OPENRAC_HOOK_OK;
}

int api_prop_animate(openrac_mod* mod, int id, int animation, float seconds, int loop) {
    // A time that is not a number changes nothing.
    if (!std::isfinite(seconds)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);
    Prop* p = own_prop(mod, id);

    // Not one of this mod's props of this level load.
    if (p == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    p->animation = std::max(animation, -1);
    p->seconds = seconds;
    p->loop = loop != 0;

    return OPENRAC_HOOK_OK;
}

int api_scene_air(openrac_mod* mod, const openrac_air* air) {
    std::int32_t level = -1;

    // The air belongs to a level, so it is not set outside one.
    if (mod == nullptr || !in_level(phase_now(&level))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_air_lock);

    // No air clears the mod's own; another mod's stays.
    if (air == nullptr) {
        // Only the air this mod set is taken away.
        if (g_air && g_air->mod == mod) {
            g_air.reset();
        }

        return OPENRAC_HOOK_OK;
    }

    // An air struct from an older interface is too short to read.
    if (air->size < sizeof(openrac_air)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const auto in_unit = [](float v) {
        return std::isfinite(v) && v >= 0.0f && v <= 1.0f;
    };
    bool ok = in_unit(air->weight) && in_unit(air->fog_thickness) && std::isfinite(air->fog_near)
              && std::isfinite(air->fog_far) && air->fog_near >= 0.0f
              && air->fog_far > air->fog_near;

    // Each of the red, green and blue parts of both colours is 0 to 1.
    for (int i = 0; i < 3; ++i) {
        ok = ok && in_unit(air->fog_colour[i]) && in_unit(air->background[i]);
    }

    // A value out of its range changes nothing.
    if (!ok) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    g_air = AirSet{mod, loads_now(), *air};

    return OPENRAC_HOOK_OK;
}

namespace {

// What one sharp_cells call takes at most (openrac_api.sharp_cells): pages, cells a page, bytes of
// colours and pictures in all; a texture's side and a picture's (texels).
constexpr int kSharpPagesMax = 64;
constexpr int kSharpCellsMax = 4096;
constexpr std::size_t kSharpBytesMax = std::size_t{64} << 20;
constexpr int kSharpTextureMax = 1024;
constexpr int kSharpPictureMax = 4096;
constexpr int kSharpScaleMax = 16;
// The longest struct a mod built for a later interface may give: room to grow, not to overflow.
constexpr std::uint32_t kSharpStructMax = 1024;

// Element `i` of a mod's array of structs that start with their size, `stride` bytes apart (the
// first one's size: a mod built for a later interface has longer ones).
template <class T>
const T& sized_element(const T* first, std::uint32_t stride, int i) {
    return *reinterpret_cast<const T*>(
        reinterpret_cast<const unsigned char*>(first)
        + static_cast<std::size_t>(stride) * static_cast<std::size_t>(i)
    );
}

// The stride of a mod's array of `T`: its first element's size, 0 when too short or too long.
template <class T>
std::uint32_t sized_stride(const T* first) {
    const std::uint32_t size = first->size;

    return size >= sizeof(T) && size <= kSharpStructMax ? size : 0;
}

// The mod's page `p` as the renderer keeps it, or false for one out of range; `bytes` counts its
// colours and pictures.
bool sharp_page(const openrac_sharp_page& p, renderer::sharp_cells::Page& out, std::size_t& bytes) {
    // A page with a size, scale or cell count past the limits, or no cells, is refused.
    if (p.width < 1 || p.width > kSharpTextureMax || p.height < 1 || p.height > kSharpTextureMax
        || p.scale < 1 || p.scale > kSharpScaleMax || p.width * p.scale > kSharpPictureMax
        || p.height * p.scale > kSharpPictureMax || p.count < 1 || p.count > kSharpCellsMax
        || p.cells == nullptr) {
        return false;
    }

    const std::uint32_t stride = sized_stride(p.cells);

    // The first cell's size is too short or too long to be a cell.
    if (stride == 0) {
        return false;
    }

    out = {p.width, p.height, p.scale, {}, nullptr, nullptr, nullptr};
    out.cells.reserve(static_cast<std::size_t>(p.count));

    // Each cell is checked and copied; one bad cell refuses the whole page.
    for (int i = 0; i < p.count; ++i) {
        const openrac_sharp_cell& c = sized_element(p.cells, stride, i);

        // A cell must have the first one's size, lie inside the page and give both pictures.
        if (c.size != stride || c.x < 0 || c.y < 0 || c.w < 1 || c.h < 1 || c.x > p.width - c.w
            || c.y > p.height - c.h || c.rgb == nullptr || c.sharp == nullptr) {
            return false;
        }

        const std::size_t colours =
            // Three bytes a texel: red, green and blue.
            static_cast<std::size_t>(c.w) * static_cast<std::size_t>(c.h) * 3;
        const std::size_t sharp = colours * static_cast<std::size_t>(p.scale * p.scale);

        bytes += colours + sharp;

        // All pages of the call together stay under the byte cap.
        if (bytes > kSharpBytesMax) {
            return false;
        }

        out.cells.push_back(
            {c.x, c.y, c.w, c.h, {c.rgb, c.rgb + colours}, {c.sharp, c.sharp + sharp}, {}, {}, {}}
        );
    }

    return true;
}

}  // namespace

// openrac_api.sharp_cells. Since 1.36.
int api_sharp_cells(openrac_mod* mod, const openrac_sharp_page* pages, int count) {
    // A list the interface does not describe changes nothing; count 0 clears the mod's pages.
    if (mod == nullptr || count < 0 || count > kSharpPagesMax || (count > 0 && pages == nullptr)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // With no pages there is no first page to give the stride.
    const std::uint32_t stride = count > 0 ? sized_stride(pages) : 0;

    // The first page's size is too short or too long to be a page.
    if (count > 0 && stride == 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Every page read before any is set: a refusal leaves the mod's pages as they were.
    std::vector<renderer::sharp_cells::Page> kept(static_cast<std::size_t>(count));
    std::size_t bytes = 0;

    // Each page is checked and copied into `kept`.
    for (int i = 0; i < count; ++i) {
        const openrac_sharp_page& p = sized_element(pages, stride, i);

        // Every page must have the first one's size and pass sharp_page.
        if (p.size != stride || !sharp_page(p, kept[static_cast<std::size_t>(i)], bytes)) {
            return OPENRAC_HOOK_UNKNOWN;
        }
    }

    renderer::sharp_cells::set(mod, std::move(kept));

    return OPENRAC_HOOK_OK;
}

// openrac_api.play_card. Since 1.43.
int api_play_card(openrac_mod* mod, const char* key, const openrac_card* card) {
    // A card needs a mod and a key to name it.
    if (mod == nullptr || key == nullptr || key[0] == '\0') {
        return OPENRAC_E_UNKNOWN;
    }

    ModCard change;

    change.id = "mod." + mod->id + "." + key;

    // A card to show: one this port can read, with an icon it has.
    if (card != nullptr && card->title != nullptr && card->title[0] != '\0') {
        // A card from an older interface, or with an icon this port does not have, is refused.
        if (card->size < sizeof(openrac_card) || card->icon > OPENRAC_CARD_BOLT) {
            return OPENRAC_E_UNKNOWN;
        }

        change.title = card->title;
        change.text = card->text != nullptr ? card->text : "";
        change.icon = card->icon;
        // A time that is not a positive number becomes 0; progress past 1 is 1, not a number -1.
        change.seconds = std::isfinite(card->seconds) && card->seconds > 0.0f ? card->seconds : 0.0;
        change.progress = std::isfinite(card->progress) ? std::min(card->progress, 1.0f) : -1.0f;
    }

    const std::lock_guard<std::mutex> lock(g_notice_lock);

    // Taking away a card that is not up: nothing to do.
    if (change.title.empty() && g_cards_up.erase(change.id) == 0) {
        return OPENRAC_OK;
    }

    // A card shown is up until the mod takes it away.
    if (!change.title.empty()) {
        g_cards_up.insert(change.id);
    }

    // The latest change of a card replaces one not yet taken.
    std::erase_if(g_card_changes, [&](const ModCard& c) { return c.id == change.id; });
    g_card_changes.push_back(std::move(change));

    return OPENRAC_OK;
}

static_assert(OPENRAC_TEXT_ID == OPENRAC_GAME_TEXT_ID);
static_assert(OPENRAC_TEXT_LINE == OPENRAC_GAME_TEXT_LINE);
static_assert(OPENRAC_TEXT_CAPTION == OPENRAC_GAME_TEXT_CAPTION);

namespace {

// The most bytes of one text, without its ending 0, as guest_text takes.
constexpr std::size_t kTextMax = 1023;
// The room of the port's string region mods' texts leave to the game's and the port's literals: a
// literal with no room ends the program, a mod's text only falls back to the game's.
constexpr std::uint32_t kTextReserve = 256u * 1024u;

// A text of a mod's table, and its copy in game memory once it is used (0 before).
struct Text {
    std::string bytes;
    openrac_gaddr address = 0;
};

// One mod's table, by kind and key (text_key).
struct TextTable {
    const openrac_mod* mod = nullptr;
    std::unordered_map<std::uint64_t, Text> texts;
};

std::uint64_t text_key(std::uint32_t kind, std::uint32_t key) {
    return (static_cast<std::uint64_t>(kind) << 32) | key;
}

// The mods' tables, in the order they were first set; the cache generation their addresses
// belong to. Under g_texts_lock: the game's thread reads them while a mod may set its own.
std::mutex g_texts_lock;
std::vector<TextTable> g_texts;
std::uint64_t g_texts_generation = 0;

}  // namespace

void drop_texts(const openrac_mod* mod) {
    const std::lock_guard<std::mutex> lock(g_texts_lock);

    std::erase_if(g_texts, [mod](const TextTable& t) { return mod == nullptr || t.mod == mod; });
}

// openrac_api.text_table. Since 1.43.
int api_text_table(openrac_mod* mod, const openrac_text* texts, int count) {
    // No mod, a negative count, or a count with no texts: refused.
    if (mod == nullptr || count < 0 || (texts == nullptr && count > 0)) {
        return OPENRAC_E_UNKNOWN;
    }

    // Only Ratchet & Clank shows them so far (rac1/host/options.c, texts.c and flight_pictures.c).
    if (g_host == nullptr || g_host->game != "rac1") {
        return OPENRAC_E_UNKNOWN;
    }

    // Checked and copied whole before the mod's old table goes: a bad entry changes nothing.
    std::unordered_map<std::uint64_t, Text> table;

    table.reserve(static_cast<std::size_t>(count));

    // Each entry is checked, then copied; a later entry of the same kind and key wins.
    for (int i = 0; i < count; ++i) {
        const openrac_text& t = texts[i];

        // A null text or a kind this port does not know refuses the whole table.
        if (t.text == nullptr || t.kind > OPENRAC_TEXT_CAPTION) {
            return OPENRAC_E_UNKNOWN;
        }

        const std::size_t length = strnlen(t.text, kTextMax + 1);

        // A text longer than guest_text takes refuses the whole table.
        if (length > kTextMax) {
            return OPENRAC_E_UNKNOWN;
        }

        table.insert_or_assign(text_key(t.kind, t.key), Text{std::string(t.text, length)});
    }

    const std::lock_guard<std::mutex> lock(g_texts_lock);

    const auto own = std::find_if(g_texts.begin(), g_texts.end(), [mod](const TextTable& t) {
        return t.mod == mod;
    });

    // An empty table clears the mod's; a mod keeps its place in the order when it sets it again.
    if (count == 0) {
        // A mod with no table has nothing to clear.
        if (own != g_texts.end()) {
            g_texts.erase(own);
        }

        return OPENRAC_OK;
    }

    // A mod's new table replaces its old one in place; a first table goes last in the order.
    if (own != g_texts.end()) {
        own->texts = std::move(table);
    } else {
        g_texts.push_back(TextTable{mod, std::move(table)});
    }

    return OPENRAC_OK;
}

// openrac_api.moby_visual_register. Since 1.43.
int api_moby_visual_register(openrac_mod* mod, const openrac_visual_definition* definition) {
    return c_boundary::call("visual registration", OPENRAC_HOOK_UNKNOWN, [&] {
        // Bad input changes no definitions or renderer state.
        if (!mod || !definition || !valid_visual_definition(*definition)) {
            return OPENRAC_HOOK_UNKNOWN;
        }
        const std::lock_guard<std::mutex> lock(g_props_lock);

        // Each mod has a bounded number of immutable definitions, and ids never wrap.
        if (mod->visual_definitions.size() >= OPENRAC_VISUAL_DEFINITIONS_MAX
            || g_visual_generation > static_cast<unsigned>(INT32_MAX - OPENRAC_VISUAL_ID_FIRST)) {
            return OPENRAC_HOOK_UNKNOWN;
        }
        const int id = OPENRAC_VISUAL_ID_FIRST + static_cast<int>(g_visual_generation);
        mod->visual_definitions.push_back(copy_visual_definition(id, *definition));
        ++g_visual_generation;
        return id;
    });
}

}  // namespace openrac::mods::detail

namespace openrac::mods {

std::vector<ModCard> take_mod_cards() {
    const std::lock_guard<std::mutex> lock(detail::g_notice_lock);

    return std::exchange(detail::g_card_changes, {});
}

bool mod_cards_pending() {
    const std::lock_guard<std::mutex> lock(detail::g_notice_lock);

    return !detail::g_card_changes.empty();
}

openrac_gaddr text(std::uint32_t kind, std::uint32_t key) {
    const std::lock_guard<std::mutex> lock(detail::g_texts_lock);

    // A snapshot loaded or the code's caches forgotten: the addresses may no longer be the texts'.
    const auto generation = openrac_guest_cache_generation();

    // A new generation: every text is copied into game memory again at its next use.
    if (detail::g_texts_generation != generation) {
        // Every mod's table.
        for (auto& table : detail::g_texts) {
            // Every text of the table.
            for (auto& [k, t] : table.texts) {
                t.address = 0;
            }
        }

        detail::g_texts_generation = generation;
    }

    // The tables in the order they were first set: the first with the text wins.
    for (auto& table : detail::g_texts) {
        const auto found = table.texts.find(detail::text_key(kind, key));

        // This mod has no such text: the next one is asked.
        if (found == table.texts.end()) {
            continue;
        }

        detail::Text& t = found->second;

        // Not in game memory yet: copied there at this first use.
        if (t.address == 0) {
            openrac_guest_allocation_state state{};

            openrac_guest_get_allocation_state(&state);
            const std::uint32_t used = state.strings_end - GUEST_STRINGS;

            // No room left above the reserve: the game's own text shows instead.
            if (used + t.bytes.size() + 1 + detail::kTextReserve > GUEST_STRINGS_SIZE) {
                static bool told = false;

                // The log says so once.
                if (!told) {
                    told = true;
                    log::warn(
                        "the game's string space is nearly full ({} of {} bytes): the mods' "
                        "texts not shown yet stay the game's",
                        used,
                        GUEST_STRINGS_SIZE
                    );
                }

                return 0;
            }

            t.address = openrac_guest_string(t.bytes.c_str(), t.bytes.size() + 1);
        }

        return t.address;
    }

    return 0;
}

}  // namespace openrac::mods

extern "C" uint32_t openrac_game_text_hash(gaddr line) {
    // FNV-1a, 32 bits (OPENRAC_GAME_TEXT_LINE), over the bytes before the 0; a line runs at most as
    // long as a text of a mod's table.
    std::uint32_t hash = 2166136261u;

    // Each byte of the line, up to its 0 or the longest text a table takes.
    for (gaddr at = line; at != 0 && at - line <= mods::detail::kTextMax; ++at) {
        const auto byte = *static_cast<const std::uint8_t*>(G(at));

        // The line's end.
        if (byte == 0) {
            break;
        }

        hash = (hash ^ byte) * 16777619u;
    }

    return hash;
}
