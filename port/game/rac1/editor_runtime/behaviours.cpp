// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the OpenRAC contributors
//
// The behaviour presets of editor-runtime: simple behaviours given in OpenRAC Editor to mobys of a
// level (spin, bob, patrol, orbit, face the hero, follow the hero, wander), played through the
// port's mod interface only. It reads <pack>/level_NN/behaviours.json when a level loads (OpenRAC
// Editor's docs/BEHAVIOUR_FORMAT.md), drives each moby named there (its own update no longer runs)
// and poses it every tick; one of another level's class brought for its look (an entry with a
// class in place of a spawn id) it makes, driven from the start.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "openrac/mod.hpp"
#include "presets.hpp"

namespace {

namespace fs = std::filesystem;
using namespace behaviour;

// The port's mod interface and this mod's handle, set once at load; only the game thread reads
// them.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the behaviours' free functions carry no state pointer (11.4)
const openrac_api* g_api = nullptr;
openrac_mod* g_mod = nullptr;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// True when the port's openrac_api is new enough to have `f` and fills it in.
#define OPENRAC_API_HAS(f)                                                                         \
    (g_api->size >= offsetof(openrac_api, f) + sizeof(g_api->f) && g_api->f != nullptr)

// Writes `text` to the port's log at `level`, under this mod's name.
void log(int level, const std::string& text) {
    g_api->log(g_mod, level, text.c_str());
}

// Returns `text`, UTF-8 as the pack folder is, as a path on every platform.
fs::path utf8_path(const std::string& text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}

// A moby given a behaviour, and how it goes this load.
struct Run {
    // The entry of behaviours.json it plays.
    Behaviour def;
    int slot = -1;  // its slot while driven
    bool driven = false;
    bool gone = false;  // killed, or another mod drives it: left alone until the level loads again
    int seq = -1;       // the sequence it was last set to play
    // Ticks it has been driven this load; the behaviour's clock.
    std::uint32_t ticks = 0;
    // Where it is and where it faces now.
    State state;
};

// The level loaded now and its mobys with a behaviour.
struct Level {
    // The level's number; -1 before the first load.
    int number = -1;
    // The port's load count when it loaded; ~0 so the first load is always new.
    std::uint32_t loads = ~0u;
    // One run a behaviour of the level.
    std::vector<Run> runs;
};

// The level now; only the game thread's frame hook touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the behaviours' free functions carry no state pointer (11.4)
Level g_level;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the pack folder this mod was loaded from, or empty when the port gives none.
std::string pack_folder() {
    // The port's own limit on a path, with room to spare.
    char buf[4096];

    return g_api->pack_folder(buf, sizeof(buf)) > 0 ? std::string(buf) : std::string();
}

// Returns the behaviours of `level` from the pack's behaviours.json; none when it has no file or
// the file is not right.
std::vector<Behaviour> read_level(int level) {
    std::vector<Behaviour> out;
    const std::string pack = pack_folder();

    // No pack, or no level yet: nothing to read.
    if (pack.empty() || level < 0) {
        return out;
    }

    const fs::path file = utf8_path(pack) / std::format("level_{:02d}", level) / "behaviours.json";
    std::error_code e;

    // A level with no behaviours.json has none.
    if (!fs::is_regular_file(file, e)) {
        return out;
    }

    const std::ifstream in(file, std::ios::binary);
    std::stringstream text;

    text << in.rdbuf();
    std::string error;
    const Value doc = Value::parse(text.str(), error);

    // Only format 1 with a mobys array is understood; anything else is left out whole.
    if (!error.empty() || doc["format"].integer() != 1 || !doc["mobys"].is_array()) {
        log(OPENRAC_LOG_WARN,
            std::format(
                "level_{:02d}/behaviours.json: {}",
                level,
                error.empty() ? "not format 1 with a mobys array" : error
            ));
        return out;
    }

    // Each entry is kept or left out on its own.
    for (const Value& entry : doc["mobys"].items()) {
        // An entry behaviour_of can read is kept; any other is logged and left out.
        if (auto b = behaviour_of(entry)) {
            out.push_back(*b);
        } else {
            log(OPENRAC_LOG_WARN,
                std::format(
                    "level_{:02d}: a behaviour with no spawn id or class, or an unknown preset "
                    "\"{}\", left out",
                    level,
                    entry["preset"].string()
                ));
        }
    }

    log(OPENRAC_LOG_INFO, std::format("level_{:02d}: {} behaviours", level, out.size()));

    return out;
}

// The level's mobys, filled each tick; 4096 is more than any level has (assumed).
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the behaviours' free functions carry no state pointer (11.4)
std::vector<openrac_moby> g_list(4096);

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The level's mobys now, and each placed one's slot by its spawn id.
int list_mobys(std::map<int, int>& by_uid) {
    // The port reads `size` to know how much of each entry it may fill.
    for (openrac_moby& m : g_list) {
        m.size = sizeof(openrac_moby);
    }

    const int n = std::min(
        g_api->moby_list(g_list.data(), static_cast<int>(g_list.size())),
        static_cast<int>(g_list.size())
    );

    // Only live placed mobys are matched to a spawn id.
    for (int i = 0; i < n; ++i) {
        // A free entry or a dead moby is never driven.
        if (g_list[i].key < 0 || (g_list[i].flags & OPENRAC_MOBY_DEAD)) {
            continue;
        }

        // Ports without moby_uid give the key as the spawn id.
        const int id = OPENRAC_API_HAS(moby_uid) ? g_api->moby_uid(g_list[i].slot) : g_list[i].key;

        // A moby made at run time has no spawn id.
        if (id >= 0) {
            by_uid.emplace(id, i);
        }
    }

    return n;
}

// Returns the three floats of `f` as a V3.
V3 v3(const float f[3]) {
    return {f[0], f[1], f[2]};
}

// Moves R one tick and poses its moby M (as the game has it now) there, with the animation it plays
// standing or moving.
void pose_run(Run& r, const openrac_moby& m, const V3* hero) {
    const double dt = 1.0 / kTicksPerSecond;
    const V3 was = r.state.position;

    step(r.def, r.state, r.ticks * dt, dt, hero);
    const double moved = std::hypot(r.state.position.x - was.x, r.state.position.y - was.y);

    ++r.ticks;
    openrac_moby pose = m;

    pose.size = sizeof(pose);
    std::memcpy(pose.position, &r.state.position, sizeof(float) * 3);
    std::memcpy(pose.rotation, &r.state.rotation, sizeof(float) * 3);
    pose.scale = r.def.oclass >= 0 ? r.def.scale : 0;  // a placed one keeps its own
    // Its animation goes on as it plays, or starts the sequence it was given: the walking one
    // while it moves, the standing one when it stops.
    pose.anim_speed = 1;
    const int seq = sequence_for(r.def, moved > 1e-4);

    // The sequence is set only when it changes, so the animation runs on between ticks.
    if (seq >= 0 && seq != r.seq) {
        pose.seq = static_cast<std::uint32_t>(seq);
        pose.frame = pose.next_frame = 0;
        pose.anim_time = 0;
        r.seq = seq;
    }

    g_api->moby_pose(g_mod, r.slot, &pose);
}

// Makes R's moby (another level's class brought for its look): driven from the start, so its
// class's code never runs. False when the port cannot make it.
bool make(Run& r) {
    openrac_moby made{};

    made.size = sizeof(made);
    std::memcpy(made.position, r.def.position, sizeof(made.position));
    std::memcpy(made.rotation, r.def.rotation, sizeof(made.rotation));
    made.scale = r.def.scale;
    made.anim_speed = 1;
    const int slot =
        OPENRAC_API_HAS(moby_spawn) ? g_api->moby_spawn(g_mod, r.def.oclass, &made) : -1;

    // The class is not loaded on this level, or the port has no room for another moby.
    if (slot < 0) {
        log(OPENRAC_LOG_WARN,
            std::format("class {}: could not be made (not loaded, or no room)", r.def.oclass));
        return false;
    }

    r.slot = slot;
    r.driven = true;
    // Its dice are seeded by its class number + 7 (a placed moby's by its spawn id + 1).
    r.state = start(
        v3(r.def.position), v3(r.def.rotation), static_cast<std::uint32_t>(r.def.oclass) + 7u
    );

    return true;
}

// Drives R, a moby the mod makes, one tick: made on its first tick, then posed from its entry in
// this tick's list of `count` mobys.
void tick_made(Run& r, int count, const V3* hero_ptr) {
    // Made on its first tick; one that cannot be made is not tried again this load.
    if (!r.driven && !make(r)) {
        r.gone = true;
        return;
    }

    // Its moby as the game has it now (its animation's frame), or a fresh one just made.
    openrac_moby m{};

    m.size = sizeof(m);
    m.slot = r.slot;

    // Its entry in this tick's list, when the game has it there.
    for (int i = 0; i < count; ++i) {
        // The same slot is the same moby.
        if (g_list[static_cast<std::size_t>(i)].slot == r.slot) {
            m = g_list[static_cast<std::size_t>(i)];
        }
    }

    pose_run(r, m, hero_ptr);
}

// Drives R, a placed moby, one tick: the port is asked to drive it the first time it is seen,
// and it is let go when it leaves the list or its slot changes. `by_uid`: the list's slots by
// spawn id.
void tick_placed(Run& r, const std::map<int, int>& by_uid, const V3* hero_ptr) {
    const auto it = by_uid.find(r.def.spawn_id);

    // The placed moby is not in this tick's list.
    if (it == by_uid.end()) {
        // Not there (yet, or no more): a driven one that went is let go.
        if (r.driven) {
            r.gone = true;
        }

        return;
    }

    const openrac_moby& m = g_list[static_cast<std::size_t>(it->second)];

    // First time the moby is seen this load: ask the port to drive it.
    if (!r.driven) {
        const int got = g_api->moby_drive(g_mod, m.slot, 1);

        // The port refused: the moby is not posed this load.
        if (got != OPENRAC_HOOK_OK) {
            // Another mod has it, which a player may want to know.
            if (got == OPENRAC_HOOK_TAKEN) {
                log(OPENRAC_LOG_WARN,
                    std::format(
                        "moby {}: another mod drives it, so it keeps that one", r.def.spawn_id
                    ));
            }

            r.gone = true;
            return;
        }

        r.driven = true;
        r.slot = m.slot;
        r.state =
            start(v3(m.position), v3(m.rotation), static_cast<std::uint32_t>(r.def.spawn_id) + 1u);
        // Its slot changed, so it is a different moby now: let go.
    } else if (m.slot != r.slot) {
        r.gone = true;
        return;
    }

    pose_run(r, m, hero_ptr);
}

// Drives every moby of the level one tick: makes the new ones, takes over the placed ones and
// poses them.
void tick() {
    std::map<int, int> by_uid;
    const int count = list_mobys(by_uid);
    openrac_pose hero{};

    hero.size = sizeof(hero);
    const bool has_hero = g_api->hero_pose(&hero) == OPENRAC_HOOK_OK;
    const V3 hero_at = v3(hero.position);
    const V3* hero_ptr = has_hero ? &hero_at : nullptr;

    // Each behaviour runs on its own moby, or is let go for the rest of the load.
    for (Run& r : g_level.runs) {
        // A moby that is gone stays alone until the next load.
        if (r.gone) {
            continue;
        }

        // A moby the mod makes rather than one the level placed.
        if (r.def.oclass >= 0) {
            tick_made(r, count, hero_ptr);
            continue;
        }

        tick_placed(r, by_uid, hero_ptr);
    }
}

// The mod's frame hook: reads the level on each new load and drives the mobys while the game plays.
void frame() {
    openrac_play_status s{};

    s.size = sizeof(s);

    // No play status: the game is not in a level.
    if (g_api->play_status(&s) != OPENRAC_HOOK_OK) {
        return;
    }

    // A new load of the level, or another level.
    if (s.loads != g_level.loads || s.level != g_level.number) {
        // A new load: every drive of the last one is gone, the mobys start again from their places.
        std::vector<Behaviour> defs;

        // The same level again keeps the behaviours already read, so the file is read once a level.
        if (s.level == g_level.number) {
            // Each run's entry, as it was read.
            for (const Run& r : g_level.runs) {
                defs.push_back(r.def);
            }
        } else {
            defs = read_level(s.level);
        }

        g_level = {s.level, s.loads, {}};

        // Each behaviour starts with no moby, driven from the next tick.
        for (const Behaviour& b : defs) {
            Run r;

            r.def = b;
            g_level.runs.push_back(r);
        }
    }

    // Mobys move only while the game plays, not paused or loading.
    if (s.phase == OPENRAC_PLAY_PLAYING && !g_level.runs.empty()) {
        tick();
    }
}

// Keeps the port's interface and registers the frame hook. Throws when the port is too old.
void load(openrac::Mod& mod) {
    g_api = &mod.api();
    g_mod = mod.handle();

    // pack_folder came with interface 1.35 (openrac_mod.h); moby_drive and moby_pose are older.
    if (g_api->api_minor < 35 || !OPENRAC_API_HAS(pack_folder) || !OPENRAC_API_HAS(moby_drive)
        || !OPENRAC_API_HAS(moby_pose)) {
        throw openrac::Error("behaviour presets need a newer OpenRAC (one with pack_folder)");
    }

    mod.on_frame(frame);
}

}  // namespace

namespace editor_runtime {
// Loads the behaviour presets into `mod` (editor_runtime.h).
void behaviours_load(openrac::Mod& mod) {
    load(mod);
}
}  // namespace editor_runtime
