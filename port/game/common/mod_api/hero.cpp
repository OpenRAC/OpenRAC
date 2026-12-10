// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "hero": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "mod_api/internal.h"

using namespace openrac;

namespace openrac::mods::detail {

int api_hero_pose(openrac_pose* out) {
    // A struct older than this interface's has no room for the pose; no game, no hero.
    if (out == nullptr || out->size < sizeof(openrac_pose) || g_play == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    openrac_game_pose pose{};

    // The game has no hero to read now (between levels, for one).
    if (g_play->hero_pose(&pose) == 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    std::memcpy(&out->level, &pose, sizeof pose);

    return OPENRAC_HOOK_OK;
}

int api_hero_stand_in(openrac_mod* mod, const float position[3], int figure) {
    // Only the gate's mod, inside its call before a moby's update, may stand the hero in.
    if (mod == nullptr || mod != g_gate.mod || g_before_slot < 0 || position == nullptr
        || g_play == nullptr || g_play->stand_in == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const Figure* f = figure >= 0 ? own_figure(mod, figure) : nullptr;

    g_play->stand_in(position, f != nullptr ? f->moby : 0);

    return OPENRAC_HOOK_OK;
}

int api_hero_held(openrac_held* out) {
    // A struct too small for the answer, or a game that cannot say what the hero holds.
    if (out == nullptr || out->size < sizeof(openrac_held) || g_play == nullptr
        || g_play->hero_held == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    openrac_game_held held{};

    // The game has no hero to read now.
    if (g_play->hero_held(&held) == 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    std::memcpy(&out->count, &held, sizeof held);

    return OPENRAC_HOOK_OK;
}

int api_hero_shots(openrac_shot* out, int max) {
    // No room to write into, or a game that cannot list the hero's shots: none listed.
    if (out == nullptr || max <= 0 || g_play == nullptr || g_play->hero_shots == nullptr) {
        return 0;
    }

    std::array<openrac_game_shot, OPENRAC_SHOTS_MAX> shots{};
    const int n = g_play->hero_shots(shots.data(), std::min(max, OPENRAC_SHOTS_MAX));

    // The game's record is the mod's after its size field, so each copies over in one piece.
    for (int i = 0; i < n; ++i) {
        out[i].size = sizeof(openrac_shot);
        std::memcpy(&out[i].item, &shots[static_cast<std::size_t>(i)], sizeof(openrac_game_shot));
    }

    return n;
}

int api_hero_place(openrac_mod* mod, const float position[3], float yaw, std::uint32_t flags) {
    // A place that is not a finite number would put the hero nowhere the game can draw.
    if (mod == nullptr || position == nullptr || g_play == nullptr || g_play->hero_place == nullptr
        || !std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2])
        || !std::isfinite(yaw)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return g_play->hero_place(position, yaw, flags) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int api_hero_grab(openrac_mod* mod, int animation, std::uint32_t flags) {
    // A game without the call cannot hold the hero.
    if (mod == nullptr || g_play == nullptr || g_play->hero_grab == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return g_play->hero_grab(animation, flags) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int api_hero_release(openrac_mod* mod) {
    // A game without the call has no hold to let go of.
    if (mod == nullptr || g_play == nullptr || g_play->hero_let_go == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return g_play->hero_let_go() != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int api_hero_hold_at(openrac_mod* mod, const float position[3], float yaw) {
    // A game without the call, or a place that is not a finite number, holds nothing.
    if (mod == nullptr || position == nullptr || g_play == nullptr
        || g_play->hero_hold_at == nullptr || !std::isfinite(position[0])
        || !std::isfinite(position[1]) || !std::isfinite(position[2]) || !std::isfinite(yaw)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return g_play->hero_hold_at(position, yaw) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int api_hero_stand_in_as(openrac_mod* mod, const openrac_stand_in* as, int figure) {
    // As hero_stand_in: only the gate's mod, inside its call before a moby's update.
    if (mod == nullptr || mod != g_gate.mod || g_before_slot < 0 || as == nullptr
        || g_play == nullptr || g_play->stand_in_as == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const Figure* f = figure >= 0 ? own_figure(mod, figure) : nullptr;

    g_play->stand_in_as(as->position, f != nullptr ? f->moby : 0, as->state, as->health, as->flags);

    return OPENRAC_HOOK_OK;
}

int api_hero_stand_in_read(openrac_mod* mod, openrac_stand_in* out) {
    // Only the gate's mod reads the stand-in, and only while the game has one to read.
    if (mod == nullptr || mod != g_gate.mod || out == nullptr || g_play == nullptr
        || g_play->stand_in_read == nullptr
        || g_play->stand_in_read(out->position, &out->yaw, &out->state, &out->health, &out->flags)
               == 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return OPENRAC_HOOK_OK;
}

int api_hero_revive(openrac_mod* mod, const float position[3], std::uint32_t flags) {
    // No place means where the game would put him; a place given must be finite numbers.
    if (mod == nullptr || g_play == nullptr || g_play->hero_revive == nullptr
        || (position != nullptr
            && (!std::isfinite(position[0]) || !std::isfinite(position[1])
                || !std::isfinite(position[2])))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return g_play->hero_revive(position, flags) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int api_hero_shots2(openrac_shot2* out, int max) {
    // No room to write into, or a game that cannot list the hero's shots: none listed.
    if (out == nullptr || max <= 0 || g_play == nullptr || g_play->hero_shots2 == nullptr) {
        return 0;
    }

    std::array<openrac_game_shot2, OPENRAC_SHOTS_MAX> shots{};
    const int n = g_play->hero_shots2(shots.data(), std::min(max, OPENRAC_SHOTS_MAX));

    // The game's record is the mod's after its size field, so each copies over in one piece.
    for (int i = 0; i < n; ++i) {
        out[i].size = sizeof(openrac_shot2);
        std::memcpy(&out[i].item, &shots[static_cast<std::size_t>(i)], sizeof(openrac_game_shot2));
    }

    return n;
}

int api_hero_set_pose(openrac_mod* mod, const openrac_pose* pose) {
    // Only the mod that holds the hero's update hook moves him, so two mods never fight over him.
    if (mod == nullptr || pose == nullptr || pose->size < sizeof(openrac_pose) || g_play == nullptr
        || g_play->hero_set_pose == nullptr || !holds_hook(mod, g_play->hero_update_hook)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    openrac_game_pose p{};

    std::memcpy(&p, &pose->level, sizeof p);

    return g_play->hero_set_pose(&p) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

// Any mod may turn the hero's joints (ports before took them only from the holder of his update
// hook): its offsets replace its own last ones and are composed with the other mods' (g_joint_sets).
int api_hero_set_joints(openrac_mod* mod, const openrac_joint_offset* joints, int count) {
    // A count past the interface's limit, or offsets missing for a count, are refused.
    if (mod == nullptr || g_play == nullptr || g_play->hero_moby == nullptr
        || g_joint_offsets == nullptr || count < 0 || count > OPENRAC_JOINT_OFFSETS_MAX
        || (count > 0 && joints == nullptr)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::uint32_t moby = g_play->hero_moby();

    // The hero has no moby now (between levels, for one).
    if (moby == 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    return set_joint_set(mod, moby, joints, count);
}

int api_hero_hurt(openrac_mod* mod, int damage) {
    // A game without the call: -1, the answer the member gives outside a level.
    if (mod == nullptr || g_play == nullptr || g_play->hero_hurt == nullptr) {
        return -1;
    }

    return g_play->hero_hurt(damage);
}

// The hero's weapons and their shots (interface 1.29).

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): openrac_api's C functions and the game's shot calls carry no state pointer (11.4)

namespace {

// A mod's callback for the shots fired or ended.
template <class Fn>
struct ShotWatch {
    const openrac_mod* mod = nullptr;
    Fn fn = nullptr;
    void* user = nullptr;
};

// The mods told of each shot fired (on_weapon_fire) and each shot ended (on_shot_end), in load
// order. Game thread.
std::vector<ShotWatch<openrac_weapon_fire_fn>> g_fire_watch;
std::vector<ShotWatch<openrac_shot_end_fn>> g_end_watch;
// The mod whose on_weapon_fire runs now, and the shot it is told: weapon_refire's only time.
const openrac_mod* g_fire_mod = nullptr;
std::uint32_t g_fire_serial = 0;

// A mod's look for one weapon's shots (weapon_look), the last set drawn; under g_props_lock.
struct WeaponLook {
    const openrac_mod* mod = nullptr;
    std::int32_t item = -1;
    std::uint32_t material = OPENRAC_MOBY_MATERIAL_NONE;
    std::uint32_t rgb = 0xFFFFFF;  // White: no tint.
};

// The looks the mods set, oldest first; under g_props_lock.
std::vector<WeaponLook> g_weapon_looks;

}  // namespace

std::unordered_map<std::uint32_t, ParticleLook> g_particle_looks;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

namespace {

// The most particle records tied at once: the game's pool holds 2048.
constexpr std::size_t kParticleLooksMax = 4096;
// The item ids a weapon has: 0 to 63 (assumed).
constexpr std::int32_t kWeaponItems = 64;

// Tells every mod watching of a shot the hero's weapon fired; the game's openrac_game_weapon_fired.
// Game thread. weapon_refire is allowed only during each mod's call.
void game_weapon_fire(const openrac_game_weapon_shot* shot) {
    openrac_weapon_shot out{};

    out.size = sizeof out;
    std::memcpy(&out.item, shot, sizeof *shot);

    // Each mod is told in load order; g_fire_mod lets weapon_refire know whose call this is.
    for (const auto& w : g_fire_watch) {
        g_fire_mod = w.mod;
        g_fire_serial = shot->serial;
        w.fn(w.user, &out);
    }

    g_fire_mod = nullptr;
    g_fire_serial = 0;
}

// Tells every mod watching of a shot that ended; the game's openrac_game_shot_ended. Game thread.
void game_shot_end(const openrac_game_shot_end* end) {
    openrac_shot_end out{};

    out.size = sizeof out;
    std::memcpy(&out.item, end, sizeof *end);

    // Each mod that asked is told, in load order.
    for (const auto& w : g_end_watch) {
        w.fn(w.user, &out);
    }
}

// The look drawn on weapon `item`'s shots: the last one set, or none.
const WeaponLook* weapon_look_of(std::int32_t item) {
    // Newest first, so the last look set wins.
    for (auto l = g_weapon_looks.rbegin(); l != g_weapon_looks.rend(); ++l) {
        // The first match from the end is the look drawn.
        if (l->item == item) {
            return &*l;
        }
    }

    return nullptr;
}

// Gives the shot moby `moby` of weapon `item` the look a mod set for that weapon, as one of that
// mod's moby materials; the game's openrac_game_moby_look. Returns 1 when a look was given, else 0.
// Game thread; takes g_props_lock.
int game_moby_look(gaddr moby, std::int32_t item) {
    const std::uint32_t loads = loads_now();
    const std::lock_guard<std::mutex> lock(g_props_lock);
    const WeaponLook* look = weapon_look_of(item);

    // No mod set a look for this weapon.
    if (look == nullptr) {
        return 0;
    }

    // Materials of an earlier level go, and the mod's old one on this moby is replaced.
    std::erase_if(g_materials, [&](const MaterialEntry& e) {
        return e.loads != loads || (e.mod == look->mod && e.material.moby == moby);
    });
    const auto own = std::count_if(g_materials.begin(), g_materials.end(), [&](const auto& e) {
        return e.mod == look->mod;
    });

    // The mod already has as many materials as one mod may hold; this shot goes without.
    if (own >= OPENRAC_MOBY_MATERIALS_MAX) {
        return 0;
    }

    g_materials.push_back({look->mod, loads, {moby, look->material, look->rgb}, -1});

    return 1;
}

// Ties the particle record `record` of weapon `item` (-1: none) to the look a mod set for that
// weapon, or unties it; the game's openrac_game_particle_look. Game thread; takes g_props_lock.
void game_particle_look(gaddr record, std::int32_t item) {
    const std::lock_guard<std::mutex> lock(g_props_lock);
    const WeaponLook* look = item >= 0 ? weapon_look_of(item) : nullptr;

    // The record is reused for a particle with no look, so any old tie goes.
    if (look == nullptr) {
        g_particle_looks.erase(record);
        return;
    }

    // The table is full: a new record goes without a look rather than grow past the cap.
    if (g_particle_looks.size() >= kParticleLooksMax && !g_particle_looks.contains(record)) {
        return;
    }

    g_particle_looks.insert_or_assign(
        record, ParticleLook{loads_now(), MobyMaterial{record, look->material, look->rgb}}
    );
}

}  // namespace

int api_on_weapon_fire(openrac_mod* mod, openrac_weapon_fire_fn fn, void* user) {
    // Watchers are taken only while the mod loads.
    if (mod == nullptr || fn == nullptr || mod != g_loading_mod) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    // A game without weapon_refire has no shots to tell of.
    if (g_play == nullptr || g_play->weapon_refire == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    g_fire_watch.push_back({mod, fn, user});
    openrac_game_weapon_fired = game_weapon_fire;

    return OPENRAC_HOOK_OK;
}

int api_weapon_refire(openrac_mod* mod, std::uint32_t serial, float yaw, float pitch) {
    // Only the mod being told of shot `serial`, during that call, may fire it again.
    if (mod == nullptr || mod != g_fire_mod || serial == 0 || serial != g_fire_serial
        || !std::isfinite(yaw) || !std::isfinite(pitch) || g_play == nullptr
        || g_play->weapon_refire == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::int32_t slot = g_play->weapon_refire(serial, yaw, pitch);

    // A negative slot is the game's "nothing fired".
    return slot >= 0 ? slot : OPENRAC_HOOK_UNKNOWN;
}

int api_on_shot_end(openrac_mod* mod, openrac_shot_end_fn fn, void* user) {
    // Watchers are taken only while the mod loads.
    if (mod == nullptr || fn == nullptr || mod != g_loading_mod) {
        return OPENRAC_HOOK_TOO_LATE;
    }

    // A game without weapon_refire has no shots to tell of.
    if (g_play == nullptr || g_play->weapon_refire == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    g_end_watch.push_back({mod, fn, user});
    openrac_game_shot_ended = game_shot_end;

    return OPENRAC_HOOK_OK;
}

int api_weapon_look(
    openrac_mod* mod, std::int32_t item, std::uint32_t material, std::uint32_t rgb
) {
    // Any material moby_material draws: paint too since 1.39 (with its effects bit, the shots'
    // effects in its colour).
    if (mod == nullptr || item < 0 || item >= kWeaponItems || !moby_material_known(material, rgb)
        || g_play == nullptr || g_play->weapon_refire == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);

    std::erase_if(g_weapon_looks, [&](const WeaponLook& l) {
        return l.mod == mod && l.item == item;
    });

    // OPENRAC_MOBY_MATERIAL_NONE clears the mod's look for the weapon.
    if (material != OPENRAC_MOBY_MATERIAL_NONE) {
        g_weapon_looks.push_back({mod, item, material, rgb});
    }

    const bool any = !g_weapon_looks.empty();

    // The game asks for looks only while some mod has one set.
    openrac_game_moby_look = any ? game_moby_look : nullptr;
    openrac_game_particle_look = any ? game_particle_look : nullptr;

    // With no look left, no particle keeps one.
    if (!any) {
        g_particle_looks.clear();
    }

    return OPENRAC_HOOK_OK;
}

openrac_gaddr api_weapon_record(openrac_mod* mod, std::int32_t item) {
    // An item that is not a weapon, or a game without the call, has no record: address 0.
    if (mod == nullptr || g_play == nullptr || g_play->weapon_record == nullptr || item < 0
        || item >= kWeaponItems) {
        return 0;
    }

    return g_play->weapon_record(item);
}

namespace {

// The weapons whose target picks a mod asked to take every enemy in range (weapon_ignore_culling):
// one row a mod and weapon; the game's is on while any row names the weapon.
struct CullingHold {
    const openrac_mod* mod;
    std::int32_t item;
};

// The holds the mods set, in the order set. Game thread.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): openrac_api's C functions carry only the mod's pointer, no state pointer (11.4)
std::vector<CullingHold> g_culling_holds;

// Returns true while any mod holds weapon `item`'s culling off.
bool culling_held(std::int32_t item) {
    return std::ranges::any_of(g_culling_holds, [&](const CullingHold& h) {
        return h.item == item;
    });
}

}  // namespace

// Forgets `mod`'s shot watchers, looks and culling holds (nullptr: every mod's), and the game's
// calls for them once none is left.
void drop_weapon_shots(const openrac_mod* mod) {
    const auto mine = [&](const auto& w) {
        return mod == nullptr || w.mod == mod;
    };
    std::erase_if(g_fire_watch, mine);
    std::erase_if(g_end_watch, mine);
    std::vector<std::int32_t> released;

    // The weapons this mod held, so each can be given back to the game below.
    for (const CullingHold& h : g_culling_holds) {
        // Only the leaving mod's rows.
        if (mine(h)) {
            released.push_back(h.item);
        }
    }

    std::erase_if(g_culling_holds, mine);

    // A weapon goes back to the game's culling only once no other mod holds it.
    for (const std::int32_t item : released) {
        // Another mod's hold keeps it on; a game without the call has nothing to undo.
        if (!culling_held(item) && g_play != nullptr && g_play->weapon_ignore_culling != nullptr) {
            g_play->weapon_ignore_culling(item, 0);
        }
    }

    // The game stops calling for shots once no mod watches them.
    if (g_fire_watch.empty()) {
        openrac_game_weapon_fired = nullptr;
    }

    // The same for the shots that end.
    if (g_end_watch.empty()) {
        openrac_game_shot_ended = nullptr;
    }

    const std::lock_guard<std::mutex> lock(g_props_lock);

    std::erase_if(g_weapon_looks, mine);

    // With no look left, the game stops asking and no particle keeps one.
    if (g_weapon_looks.empty()) {
        openrac_game_moby_look = nullptr;
        openrac_game_particle_look = nullptr;
        g_particle_looks.clear();
    }
}

// openrac_api.weapon_ignore_culling. Since 1.30.
int api_weapon_ignore_culling(openrac_mod* mod, std::int32_t item, std::int32_t enabled) {
    // An item that is not a weapon, or a game without the call.
    if (mod == nullptr || item < 0 || item >= kWeaponItems || g_play == nullptr
        || g_play->weapon_ignore_culling == nullptr) {
        return OPENRAC_E_UNKNOWN;
    }

    std::erase_if(g_culling_holds, [&](const CullingHold& h) {
        return h.mod == mod && h.item == item;
    });

    // Zero clears the mod's hold; anything else sets it.
    if (enabled != 0) {
        g_culling_holds.push_back({mod, item});
    }

    // The game refused the weapon: no mod's hold on it can stand, so all of them go.
    if (g_play->weapon_ignore_culling(item, culling_held(item) ? 1 : 0) == 0) {
        std::erase_if(g_culling_holds, [&](const CullingHold& h) { return h.item == item; });
        return OPENRAC_E_UNKNOWN;
    }

    return OPENRAC_OK;
}

int api_rac1_ammo_panel_offset(openrac_mod* mod, int handle, int x, int y) {
    // An offset of more than 512 HUD reference units either way is refused.
    if (mod == nullptr || g_play == nullptr || handle < 0 || x < -512 || x > 512 || y < -512
        || y > 512) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const auto loads = loads_now();

    std::erase_if(g_ammo_panel_offsets, [loads](const auto& entry) {
        return entry.second.loads != loads;
    });
    const auto found = g_ammo_panel_offsets.find(handle);

    // Another mod already moves this panel.
    if (found != g_ammo_panel_offsets.end() && found->second.mod != mod) {
        return OPENRAC_HOOK_REFUSED;
    }

    // A zero offset puts the panel back: the mod's entry goes, if it had one.
    if (x == 0 && y == 0) {
        // No entry: the panel was never moved.
        if (found != g_ammo_panel_offsets.end()) {
            g_ammo_panel_offsets.erase(found);
        }

        return OPENRAC_HOOK_OK;
    }

    std::int32_t level = -1;

    // A panel moves only while a level is played.
    if (phase_now(&level) != OPENRAC_PLAY_PLAYING || level < 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // At most 13 panels are moved at once (the reason for 13 is assumed: the game's panel queue).
    if (found == g_ammo_panel_offsets.end() && g_ammo_panel_offsets.size() >= 13) {
        return OPENRAC_HOOK_FULL;
    }

    g_ammo_panel_offsets.insert_or_assign(handle, AmmoPanelOffset{mod, loads, x, y});

    return OPENRAC_HOOK_OK;
}

}  // namespace openrac::mods::detail
