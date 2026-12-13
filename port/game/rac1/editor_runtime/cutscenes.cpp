// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the OpenRAC contributors
//
// The cutscene player of editor-runtime: plays the .cutscene files OpenRAC Editor packs with a
// level (OpenRAC Editor's docs/CUTSCENE_FORMAT.md), through the port's mod interface only. It reads
// <pack>/level_NN/cutscenes/*.cutscene when a level loads, starts each one when its trigger
// happens, and drives the camera, the actors, the subtitles, the sounds and the events tick by
// tick.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "openrac/mod.hpp"
#include "timeline.hpp"

namespace {

namespace fs = std::filesystem;
using namespace cutscene;

constexpr int kCameraEaseOut = 30;  // ticks from the last key back to the game's camera
constexpr int kMaxVariantHops = 8;  // variants that lead to variants: a loop stops here

// ---------------------------------------------------------------------------------------------
// The port

// The port's interface and this mod's handle, set once at load; only the game thread uses them.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
const openrac_api* g_api = nullptr;
openrac_mod* g_mod = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// A UTF-8 path as the file system's.
fs::path utf8_path(const std::string& text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}

// A path as UTF-8 text (path::string() throws on Windows for a name outside the code page).
std::string utf8_text(const fs::path& path) {
    const std::u8string u = path.u8string();

    return std::string(u.begin(), u.end());
}

// Logs `text` at `level` through the port's log, tagged with this mod.
void log(int level, const std::string& text) {
    g_api->log(g_mod, level, text.c_str());
}

// Whether the port has call `f` of the interface (newer ones are added at the table's end).
#define OPENRAC_API_HAS(f)                                                                         \
    (g_api->size >= offsetof(openrac_api, f) + sizeof(g_api->f) && g_api->f != nullptr)

// ---------------------------------------------------------------------------------------------
// The level's cutscenes

// A .cutscene file of the level, parsed, with its trigger state.
struct Cutscene {
    std::string name;      // the file's name without .cutscene: what "after" and "play" name
    std::string pack_dir;  // "level_03/cutscenes", for "pack:" paths of its sounds and meshes
    Value doc;             // The parsed file.
    int length = 0;        // Its length in ticks, at least 1.
    // Trigger state.
    bool inside = false;   // volume: the hero was in it last tick
    bool present = false;  // pickup: the moby was there last tick
    bool flag_was =
        true;  // flag: last tick's value (true at load, so a flag set before is no start)
    bool pending = false;  // its trigger fired: it starts once the hero is free and no other plays
};

// The level's cutscenes as read at its load, with their trigger state.
struct Level {
    int number = -1;  // The level read, -1 before the first.
    // The play status's load count at the read; all ones before the first.
    std::uint32_t loads = 0xFFFFFFFFu;
    std::vector<Cutscene> scenes;  // The level's cutscenes, in file name order.
    bool started = false;          // level_start triggers ran

    // Returns the cutscene named `name`, or null when the level has none of that name.
    Cutscene* find(const std::string& name) {
        // Names are unique per level folder, so the first match is the one.
        for (Cutscene& c : scenes) {
            // A match ends the search.
            if (c.name == name) {
                return &c;
            }
        }

        return nullptr;
    }
};

// The current level's cutscenes; only the game thread touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
Level g_level;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// A level moby by its spawn id (the record's uid, as the editor writes it): the port finds a moby
// by its key (the record's place), so the level's uids are mapped to keys once a load. A port
// without moby_uid takes the spawn id as the key.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
std::map<int, int> g_uid_keys;
std::uint32_t g_uid_loads = ~0u;  // The level load the map was built for.

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the moby slot of spawn id `uid`, or -1 when the level has no such moby.
int spawn_slot(int uid) {
    // A negative spawn id names no moby: the editor writes -1 for "none".
    if (uid < 0) {
        return -1;
    }

    // An older port has no uid query: the spawn id is the key there.
    if (!OPENRAC_API_HAS(moby_uid)) {
        return g_api->moby_slot(uid);
    }

    // The map is built again after each level load, or when the last build found nothing.
    if (g_uid_loads != g_level.loads || g_uid_keys.empty()) {
        g_uid_loads = g_level.loads;
        g_uid_keys.clear();
        std::vector<openrac_moby> list(4096);

        // The port reads the record size to know which fields this mod knows.
        for (openrac_moby& m : list) {
            m.size = sizeof(openrac_moby);
        }

        const int n = std::min(
            g_api->moby_list(list.data(), static_cast<int>(list.size())),
            static_cast<int>(list.size())
        );

        // Each live moby with a key gets its uid mapped.
        for (int i = 0; i < n; ++i) {
            // A moby with no key is not one of the level's records, so it has no spawn id.
            if (list[i].key < 0) {
                continue;
            }

            const int id = g_api->moby_uid(list[i].slot);

            // A negative uid means the moby has none; only real ids are kept.
            if (id >= 0) {
                g_uid_keys.emplace(id, list[i].key);
            }
        }
    }

    const auto it = g_uid_keys.find(uid);

    // An unknown uid finds no slot.
    return it != g_uid_keys.end() ? g_api->moby_slot(it->second) : -1;
}

// Returns the map pack's folder, or an empty string when no pack is loaded.
std::string pack_folder() {
    char buf[4096];

    // The port returns 0 when no pack is loaded.
    return g_api->pack_folder(buf, sizeof(buf)) > 0 ? std::string(buf) : std::string();
}

// Returns the .cutscene files of the folder `dir`, sorted.
std::vector<fs::path> cutscene_files(const fs::path& dir) {
    std::error_code e;
    std::vector<fs::path> files;

    // Only .cutscene files are read; the folder may hold their sounds and meshes too.
    for (const auto& entry : fs::directory_iterator(dir, e)) {
        // Other files belong to the cutscenes, not beside them.
        if (entry.path().extension() == ".cutscene") {
            files.push_back(entry.path());
        }
    }

    // Sorted, so cutscenes start in the same order on every system.
    std::sort(files.begin(), files.end());

    return files;
}

// Parses `file` (of the pack's folder `rel`) and adds it to the level's cutscenes when it is a
// cutscene for this game; any other file is skipped, with a warning when it is not a cutscene.
void read_cutscene(const fs::path& file, const std::string& rel) {
    const std::ifstream in(file, std::ios::binary);
    std::stringstream text;

    text << in.rdbuf();
    std::string error;
    Value doc = Value::parse(text.str(), error);

    // A file that does not parse, or is not a cutscene, is skipped with a warning.
    if (!error.empty() || doc["format"].string() != "openrac-cutscene") {
        log(OPENRAC_LOG_WARN,
            std::format(
                "{}: not a cutscene ({})",
                utf8_text(file.filename()),
                // The parser's message when there is one, else the missing format field.
                error.empty() ? "no \"format\"" : error
            ));
        return;
    }

    // A newer file still plays: the parts this player does not know are left out.
    if (doc["version"].integer() > 1) {
        log(OPENRAC_LOG_INFO,
            std::format(
                "{}: version {}, playing the parts this player knows",
                utf8_text(file.filename()),
                doc["version"].integer()
            ));
    }

    // A cutscene made for another game is not played here.
    if (doc["game"].is_string() && doc["game"].string() != g_api->game) {
        return;
    }

    Cutscene c;

    c.name = utf8_text(file.stem());
    c.pack_dir = rel;
    c.length = std::max(1, doc["length"].tick(1));
    c.doc = std::move(doc);
    g_level.scenes.push_back(std::move(c));
}

// Reads `<pack>/level_NN/cutscenes/*.cutscene` for `level` into g_level, dropping the last level's.
void load_level(int level) {
    g_level.scenes.clear();
    g_level.number = level;
    g_level.started = false;
    const std::string pack = pack_folder();

    // A level with no pack, or no level at all, has no cutscenes.
    if (pack.empty() || level < 0) {
        return;
    }

    const std::string rel = std::format("level_{:02d}/cutscenes", level);
    const fs::path dir = utf8_path(pack) / rel;
    std::error_code e;

    // A level whose pack has no cutscenes folder plays none.
    if (!fs::is_directory(dir, e)) {
        return;
    }

    const std::vector<fs::path> files = cutscene_files(dir);

    // Each file is parsed and kept if it is a cutscene for this game.
    for (const fs::path& file : files) {
        read_cutscene(file, rel);
    }

    // One line per level that has cutscenes, so a player's log shows what was read.
    if (!g_level.scenes.empty()) {
        log(OPENRAC_LOG_INFO,
            std::format("level {}: {} cutscene(s)", level, g_level.scenes.size()));
    }
}

// ---------------------------------------------------------------------------------------------
// Cutscenes played once per save, in the mod's data folder

// The cutscenes already played once, per save slot, kept in the mod's data folder.
class Seen {
public:
    // Whether the cutscene `key` was played in the save in play.
    bool has(const std::string& key) {
        sync();
        return m_keys.count(key) != 0;
    }

    // Records that the cutscene `key` was played, and writes the list for this save.
    void add(const std::string& key) {
        sync();
        m_keys.insert(key);
        save();
    }

private:
    // The save in play decides the file; a game not saved yet keeps its list in memory until it is.
    void sync() {
        const int slot = g_api->save_slot_current();

        // The same save as last time keeps its list.
        if (slot == m_slot) {
            return;
        }

        const bool was_unsaved = m_slot == -1;
        // Cutscenes seen before the first save carry over into that save's list.
        const std::set<std::string> carried = was_unsaved ? m_keys : std::set<std::string>{};

        m_slot = slot;
        m_keys.clear();

        // A real save slot has its list on disk; slot -1 is a game not saved yet.
        if (slot >= 0) {
            std::ifstream in(file());

            // One key a line; the loop ends at the end of the file.
            for (std::string line; std::getline(in, line);) {
                // Blank lines carry no key.
                if (!line.empty()) {
                    m_keys.insert(line);
                }
            }

            m_keys.insert(carried.begin(), carried.end());

            // The carried keys now belong to a real save, so they are written to its file.
            if (!carried.empty()) {
                save();
            }
        }
    }

    // Returns this save's list file, or an empty path when the port gives the mod no data folder.
    [[nodiscard]] fs::path file() const {
        const char* dir = g_api->data_dir(g_mod);

        // No data folder means no file: the list then lives in memory only.
        return dir == nullptr ? fs::path()
                              : utf8_path(dir) / std::format("seen-slot{}.txt", m_slot);
    }

    // Writes the list of this save, one key a line; a game not saved yet writes nothing.
    void save() const {
        // A game not saved yet has no file of its own.
        if (m_slot < 0) {
            return;
        }

        const fs::path f = file();

        // No data folder: nothing to write to.
        if (f.empty()) {
            return;
        }

        std::ofstream out(f, std::ios::trunc);

        // One key a line, in the set's sorted order.
        for (const std::string& k : m_keys) {
            out << k << '\n';
        }
    }

    // The save slot of m_keys: -1 for a game not saved yet, -2 before the first sync.
    int m_slot = -2;
    std::set<std::string> m_keys;  // The cutscenes played in that save.
};

// The played-once lists; only the game thread touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
Seen g_seen;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the key a played-once cutscene is kept by: its level and its name.
std::string seen_key(const Cutscene& c) {
    return std::format("{}/{}", g_level.number, c.name);
}

// Whether the mission flag `cond` names holds; a condition that is not an object always holds.
bool flag_holds(const Value& cond) {
    // A cutscene with no flag condition is not held back by one.
    if (!cond.is_object()) {
        return true;
    }

    std::uint8_t state[OPENRAC_MISSION_STATE_SIZE] = {};
    const int level = cond["level"].integer(g_level.number);

    // A level whose state the port cannot read holds no flag.
    if (g_api->mission_state_read(level, state) != OPENRAC_HOOK_OK) {
        return false;
    }

    const int byte = cond["byte"].integer();

    // A byte outside the mission state names nothing, so the condition fails.
    if (byte < 0 || byte >= OPENRAC_MISSION_STATE_SIZE) {
        return false;
    }

    return state[byte] == cond["is"].integer(1);
}

// ---------------------------------------------------------------------------------------------
// The level's mobys, read once a tick while a cutscene plays

// The level's mobys as read this tick; only the game thread touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
std::vector<openrac_moby> g_mobys;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the moby read this tick in `slot`, or null when there is none.
const openrac_moby* moby_at(int slot) {
    // The list is short-lived and small, so a linear search is enough.
    for (const openrac_moby& m : g_mobys) {
        // A match ends the search.
        if (m.slot == slot) {
            return &m;
        }
    }

    return nullptr;
}

// Reads the level's live mobys into g_mobys, growing the list when the port has more.
void read_mobys() {
    g_mobys.resize(1024);

    // The port reads the record size to know which fields this mod knows.
    for (openrac_moby& m : g_mobys) {
        m.size = sizeof(openrac_moby);
    }

    int n = g_api->moby_list(g_mobys.data(), static_cast<int>(g_mobys.size()));

    // The port reports more mobys than fit, so the list grows and is read again.
    if (n > static_cast<int>(g_mobys.size())) {
        g_mobys.resize(static_cast<std::size_t>(n));

        // The new records need their size set too.
        for (openrac_moby& m : g_mobys) {
            m.size = sizeof(openrac_moby);
        }

        n = g_api->moby_list(g_mobys.data(), n);
    }

    g_mobys.resize(
        static_cast<std::size_t>(std::max(0, std::min(n, static_cast<int>(g_mobys.size()))))
    );
}

// Reads the hero's pose into `out`; false when the port has none to give.
bool hero_pose(openrac_pose& out) {
    out = {};
    out.size = sizeof(openrac_pose);
    return g_api->hero_pose(&out) == OPENRAC_HOOK_OK;
}

// ---------------------------------------------------------------------------------------------
// Pad: Start skips; Circle talks. Buttons are active-low in the report's first two bytes.

// The pad state the hook keeps for the tick, and who owns Start and Circle; the game thread only.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
std::uint16_t g_pressed = 0;   // newly pressed since the last tick
std::uint16_t g_held = 0;      // Buttons held at the last pad read.
bool g_swallow_start = false;  // Start is the player's, not the game's pause: while a cutscene
                               // plays, and after it until the press that skipped it is let go
bool g_cutscene_on = false;
bool g_talk_ready = false;    // a talk trigger is in reach: Circle is the player's
bool g_talk_pressed = false;  // Circle was pressed while a talk was in reach.

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Hook on the game's pad read: notes the presses and hides Start and Circle from the game while
// this player owns them. Called on the game thread for each pad `port` with its raw `report`.
void on_pad(int port, std::uint8_t* report, int size) {
    // Only the first pad drives cutscenes, and a short report has no buttons.
    if (port != 0 || report == nullptr || size < 2) {
        return;
    }

    const std::uint16_t held = static_cast<std::uint16_t>(~(report[0] | (report[1] << 8)));

    g_pressed |= static_cast<std::uint16_t>(held & ~g_held);
    g_held = held;

    // Start belongs to the player while a cutscene plays and until the skip press is let go.
    if (g_swallow_start) {
        // Start is held: setting the active-low bit hides it from the game.
        if (held & OPENRAC_PAD_START) {
            report[0] |= static_cast<std::uint8_t>(OPENRAC_PAD_START);
        } else if (!g_cutscene_on) {
            // The press that skipped is over: Start is the game's again.
            g_swallow_start = false;
        }
    }

    // A talk trigger in reach takes Circle: the game does not see it, the cutscene does.
    if (g_talk_ready && (held & OPENRAC_PAD_CIRCLE)) {
        g_talk_pressed = true;
        report[1] |= static_cast<std::uint8_t>(OPENRAC_PAD_CIRCLE >> 8);
    }
}

// ---------------------------------------------------------------------------------------------
// Playing one cutscene

// One actor of a playing cutscene: what it is in the level and the state its tracks left it in.
struct ActorRun {
    const Value* def = nullptr;  // The actor's entry in the file.
    std::string id;              // Its id, which tracks and events name.
    enum class Kind {
        None,
        Moby,
        Spawned,
        Figure,
        Prop
    } kind = Kind::None;
    int slot = -1;  // Its moby slot, -1 for none.
    int oclass =
        -1;  // the class of the moby in `slot`: another class there, the actor's moby is gone
    int figure = -1;          // Its figure, -1 for none.
    int prop = -1;            // Its prop, -1 for none.
    openrac_moby original{};  // a level moby as it was, for "end": "restore"
    int anim = -1;            // the anims entry playing
    int visible = -1;         // last visibility asked
    V3 position;              // where it is this tick, for look_at and sounds
    V3 rotation;              // Its turn this tick, in radians.
    float scale = 1;          // Its track's scale this tick.
    float base_scale = 0;     // its own size, which a track's scale multiplies (0: not read yet)
    // look_at: the yaw it last turned to, and where it last wanted to look.
    bool looking = false;
    float look_turn = 0, look_yaw = 0;  // The look's eased yaw, and the yaw it turns toward.
    // held, on an actor that is not a figure: a moby of the class, kept on the joint.
    int held_slot = -1;
    int held_class = -1;       // The class of the held moby, -1 for none.
    int held_failed = -1;      // a class the level could not make: not tried again this cutscene
    bool held_hidden = false;  // The held moby was hidden with its actor.

    // layers: each one's joints and frames, and whether any offsets were set.
    struct Layer {
        const Value* def = nullptr;
        std::vector<int> joints;
        LayerFrames frames;
    };

    std::vector<Layer> layers;
    bool joints_set = false;
    // pose: the scene's own animation, every joint per frame (pose_at), set in place of the
    // class's.
    std::string pose;
    std::size_t pose_joints = 0;
    // face: its talks' envelopes (start tick, bytes), the blink seed, and the head's share of a
    // look.
    std::vector<std::pair<int, std::string>> talks;
    std::uint32_t blink_seed = 0;
    float head_yaw = 0;
    int gait = -1;  // the walk's sequence playing, -1 for none
    // ride: the key in force, and where its carrier was and faced when it began.
    int ride = -1;
    V3 ride_from;
    float ride_yaw = 0;

    // feet: each leg's hip, knee and ankle, how far its ankle is moved up or down (eased toward
    // the ground under it) and its three turns; how far the body is lowered.
    struct Leg {
        int joints[3] = {0, 0, 0};
        int parent = 0;  // the hip's parent joint (its turns are in the parents' axes)
        float shift = 0;
        std::array<std::array<float, 4>, 3> turns{{{0, 0, 0, 1}, {0, 0, 0, 1}, {0, 0, 0, 1}}};
        float settled = 0;  // the ground's height under the foot as taken, against the root
        float pending = 0;  // a new one, and for how many ticks it has held
        int pending_ticks = 0;
    };

    std::vector<Leg> legs;
    float feet_drop = 0;
    V3 feet_root;  // the lowering as joint 0's move, in its parent's frame and the model's units
    // The moby the actor is in the level (a figure's too), -1 for none.
    [[nodiscard]] int moby_slot() const;
};

// Returns the actor's moby slot this tick, -1 when it has none.
int ActorRun::moby_slot() const {
    // Each kind of actor finds its moby its own way.
    switch (kind) {
        // A level moby and a spawned one keep their slot.
        case Kind::Moby:
        case Kind::Spawned:
            return slot;
        // A figure's moby is the port's, asked for each time.
        case Kind::Figure:
            return g_api->figure_slot(g_mod, figure);
        // A prop is drawn by the port and has no moby.
        case Kind::Prop:
        // An actor the level could not give has none either.
        case Kind::None:
            return -1;
    }

    return -1;
}

// A voice line or sound of the cutscene playing, with its fades.
struct Voice {
    std::uint32_t voice = 0;  // The port's voice, 0 once stopped.
    int start = 0;            // The tick it started on.
    // Fade lengths in ticks, and the tick it stops on (-1 for its own end).
    int fade_in = 0, fade_out = 0, end = -1;
    float volume = 1;  // Its volume after the fades.
};

// A subtitle line written as a picture (a language the game's font cannot write): its lit runs,
// `pixel` of the game's 512 x 448 picture a pixel.
struct SubPicture {
    std::vector<BitmapRun> runs;  // The lit runs, row by row.
    int width = 0, height = 0;    // Its size in its own pixels.
    float pixel = 0.5f;           // The size of one of its pixels in the game's 512 x 448 picture.
};

// The cutscene playing: its clock, its actors and what it has changed in the level.
struct Play {
    Cutscene* scene = nullptr;      // The cutscene playing.
    const Value* doc = nullptr;     // Its file, parsed.
    int t = 0;                      // The tick it is at.
    bool started = false;           // the hero is held and the first tick ran
    bool skipped = false;           // Start skipped it, or cutscenes are off.
    int ease_out = -1;              // ticks into the camera's way back, -1 before
    std::vector<ActorRun> actors;   // Its actors, in file order.
    std::vector<char> events_done;  // One flag per event: it ran.
    std::vector<char> sounds_done;  // One flag per sound: it started.
    std::vector<Voice> voices;      // The voices playing.
    // A haze patch an event put up, and the tick it ends on.
    bool muted =
        false;  // a menu is over the scene: its voices are silent (the port does not pause them)

    struct Haze {
        openrac_haze patch;  // The patch the port draws.
        int until;           // The tick it ends on.
    };

    std::vector<Haze> haze;        // The haze patches in force.
    std::string after;             // a cutscene an event asked to play next
    int travel = -1;               // A level to travel to once it ends, -1 for none.
    std::set<std::string> warned;  // The parts already warned about.
    CameraPose last_camera;        // the last picture of the cutscene's camera, for the way back
    bool has_camera = false;       // The cutscene's camera drove the picture.
    bool hero_hidden = false;      // The hero was hidden for the scene.
    // Subtitles drawn as pictures, decoded once: by subtitle and language.
    std::map<std::pair<std::size_t, std::string>, std::shared_ptr<const SubPicture>> pictures;
    float last_fov = 0;             // the field of view last asked for, 0 for the game's
    bool air_set = false;           // the scene's fog or background is on
    float last_stretch = 1;         // the slow motion last asked for
    std::vector<int> ties_hidden;   // ties hidden only for the scene
    std::vector<int> mobys_hidden;  // level mobys hidden only for the scene (their slots)
    // Level mobys a hide or show event set, and how: kept so each tick, as the class's own code
    // may hide or show the moby again (an amoeboid hides itself until Ratchet comes near).
    std::map<int, bool> mobys_forced;
    std::vector<int> mobys_shown;  // level mobys hidden before, shown only for the scene
    bool hud_hidden = false;       // The HUD was hidden for the scene.
    std::string music = "keep";    // options.music, when the port can lower it
};

// The cutscene playing, null when none; only the game thread touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
std::unique_ptr<Play> g_play;
// What the overlay draws, set on the game's thread and read on the window's.
std::atomic<float> g_bars{0};          // the letterbox, 0 to 1
std::atomic<std::uint32_t> g_fade{0};  // the colour over the picture, 0xRRGGBBAA
// Guards g_pictures, which the game thread sets and the window's thread draws.
std::mutex g_pictures_lock;
std::vector<std::shared_ptr<const SubPicture>> g_pictures;  // the subtitle pictures shown now

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Sets the subtitle pictures the overlay draws; takes the lock, so it is safe from the game thread.
void show_pictures(std::vector<std::shared_ptr<const SubPicture>> pictures) {
    const std::lock_guard<std::mutex> lock(g_pictures_lock);

    g_pictures = std::move(pictures);
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
bool g_has_overlay = false;  // the port draws for mods
// The language the port reports for the player; the game thread only.
std::string g_language;
bool g_subtitles = true;           // the "subtitles" setting
bool g_play_scenes = true;         // the "play" setting
std::atomic<int> g_host_play{-1};  // the party host's "play" (its rules), -1 for none

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Whether cutscenes play: in a party the host decides, for every game in it.
bool scenes_on() {
    return g_host_play >= 0 ? g_host_play != 0 : g_play_scenes;
}

// Holding the world (options.world "hold"): the gate skips the update of every moby but these.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
bool g_holding = false;
std::set<int> g_hold_free;            // The mobys whose update runs while the world is held.
bool g_has_gate = false;              // the port gave this mod the moby update gate
std::map<std::string, int> g_sounds;  // pack path -> sound id (kept until the program ends)

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Logs once per cutscene that a part of it, `what`, is not played by this player.
void warn_once(Play& p, const std::string& what) {
    // The set's insert says whether this part was new for this cutscene.
    if (p.warned.insert(what).second) {
        log(OPENRAC_LOG_INFO,
            std::format("{}: {} is not played by this version", p.scene->name, what));
    }
}

// Returns the actor named `id` in the playing cutscene, or null for none (the hero is not one).
ActorRun* actor(Play& p, const std::string& id) {
    // A cutscene has few actors, so a linear search is enough.
    for (ActorRun& a : p.actors) {
        // A match ends the search.
        if (a.id == id) {
            return &a;
        }
    }

    return nullptr;
}

// Puts in `out` the joint `v` names of actor `a` (or of the hero, by `id`) where the port last
// drew it, plus the offset. False when the port cannot place it, so the actor's position stands in.
bool joint_point(Play& p, const Value& v, const ActorRun* a, const std::string& id, V3& out) {
    int slot = -1;

    // An actor's moby, or the hero's figure; any other id has no joint.
    if (a != nullptr) {
        slot = a->moby_slot();
    } else if (id == "hero") {
        slot = g_api->figure_slot(g_mod, -1);
    }

    float at[3];

    // A joint the port can place gives the point; otherwise the actor's position stands in.
    if (slot >= 0 && OPENRAC_API_HAS(moby_joint_position)
        && g_api->moby_joint_position(slot, v["joint"].integer(), at) == OPENRAC_HOOK_OK) {
        out = V3{at[0], at[1], at[2]} + vec(v["offset"], {0, 0, 0});
        return true;
    }

    // An older port cannot place joints: the player is told once.
    if (!OPENRAC_API_HAS(moby_joint_position)) {
        warn_once(p, "a joint as a look-at target (the port cannot place joints)");
    }

    return false;
}

// A point the camera or an actor looks at: [x, y, z], or { "actor": id, "offset": [x, y, z] }.
bool target_point(Play& p, const Value& v, V3& out) {
    // A plain point is used as it is.
    if (v.is_array()) {
        out = vec(v);
        return true;
    }

    // Anything else but an actor reference names no point.
    if (!v.is_object()) {
        return false;
    }

    const std::string id = v["actor"].string();
    const ActorRun* a = actor(p, id);

    // A joint of the actor (or the hero): where the port last drew it, then the offset.
    if (v.has("joint")) {
        // A joint the port can place gives the point.
        if (joint_point(p, v, a, id, out)) {
            return true;
        }
    }

    // "turn": the offset turns with the actor (in its own axes, x ahead), as a camera on it would.
    const V3 offset = vec(v["offset"], {0, 0, 1});
    const bool turn = v["turn"].boolean();

    // An actor of the cutscene looks from where its tracks put it this tick.
    if (a != nullptr) {
        // With "turn" the offset is in the actor's own axes.
        out = a->position + (turn ? turn_z(offset, a->rotation.z) : offset);
        return true;
    }

    openrac_pose hero;

    // The hero is not an actor, so its pose comes from the port.
    if (id == "hero" && hero_pose(hero)) {
        out = V3{hero.position[0], hero.position[1], hero.position[2]}
              // With "turn" the offset is in the hero's own axes.
              + (turn ? turn_z(offset, hero.rotation[2]) : offset);
        return true;
    }

    return false;
}

// Where an actor (or the hero) faces now, its yaw.
bool actor_yaw(Play& p, const std::string& id, float& out) {
    // An actor of the cutscene faces where its tracks turned it.
    if (const ActorRun* a = actor(p, id)) {
        out = a->rotation.z;
        return true;
    }

    openrac_pose hero;

    // The hero is not an actor, so its yaw comes from the port.
    if (id == "hero" && hero_pose(hero)) {
        out = hero.rotation[2];
        return true;
    }

    return false;
}

// Returns the language key of `by_language` to show, by the player's language and `languages`.
std::string pick_language(const Value& by_language, const Value& languages) {
    return cutscene::pick_language(by_language, languages, g_language);
}

// Returns the port's sound id for `file` of the cutscene's folder, loading it once; -1 when it
// fails.
int sound_id(Play& p, const std::string& file) {
    const std::string path = "pack:" + p.scene->pack_dir + "/" + file;
    auto it = g_sounds.find(path);

    // A sound is loaded once and kept until the program ends.
    if (it != g_sounds.end()) {
        return it->second;
    }

    const int id = g_api->sound_load(g_mod, path.c_str());

    // A sound that fails is logged once; the -1 is kept so it is not tried again.
    if (id < 0) {
        log(OPENRAC_LOG_WARN, std::format("{}: cannot load {}", p.scene->name, file));
    }

    g_sounds[path] = id;

    return id;
}

// --- Actors

// A file of the cutscene's folder, read whole; empty for a path that leaves the folder or a file
// that cannot be read.
std::string pack_file(Play& p, const std::string& rel) {
    const fs::path path = utf8_path(rel);

    // A path that could leave the cutscene's folder is refused.
    if (rel.empty() || path.is_absolute() || path.has_root_name()) {
        return {};
    }

    // Any ".." part could climb out of the folder.
    for (const fs::path& part : path) {
        // One ".." is enough to refuse the path.
        if (part == "..") {
            return {};
        }
    }

    const std::string pack = pack_folder();

    // No pack loaded: there is no folder to read from.
    if (pack.empty()) {
        return {};
    }

    const std::ifstream in(utf8_path(pack) / utf8_path(p.scene->pack_dir) / path, std::ios::binary);

    // A file that cannot be opened reads as empty.
    if (!in) {
        return {};
    }

    std::stringstream bytes;

    bytes << in.rdbuf();

    return bytes.str();
}

// Reads the actor's layers (joint lists and their frame files); a layer that cannot be used is
// skipped.
void load_layers(Play& p, ActorRun& a) {
    // Layers turn joints, which an older port cannot do: the player is told once.
    if (!OPENRAC_API_HAS(moby_set_joints)) {
        warn_once(p, "actor layers (the port cannot turn a moby's joints)");
        return;
    }

    // Each layer names its joints and a frames file of the cutscene's folder.
    for (const Value& def : (*a.def)["layers"].items()) {
        ActorRun::Layer layer;

        layer.def = &def;

        // Only joint numbers the port can name (0 to 255) are kept.
        for (const Value& j : def["joints"].items()) {
            // A joint outside 0 to 255 is not one the port can set.
            if (j.is_number() && j.integer() >= 0 && j.integer() < 256) {
                layer.joints.push_back(j.integer());
            }
        }

        const std::string file = def["frames"].string();

        // A layer with no joints or unreadable frames would set nothing, so it is dropped with a
        // warning.
        if (layer.joints.empty()
            || !layer_frames(pack_file(p, file), layer.joints.size(), layer.frames)) {
            log(OPENRAC_LOG_WARN,
                std::format(
                    "{}: actor \"{}\": layer \"{}\" has no usable frames ({})",
                    p.scene->name,
                    a.id,
                    def["name"].string(),
                    file
                ));
            continue;
        }

        a.layers.push_back(std::move(layer));
    }
}

// The actor's pose file; nothing (and a warning) if it is unusable or the port cannot set joints.
void load_pose(Play& p, ActorRun& a) {
    const Value& def = (*a.def)["pose"];

    // A pose sets every joint, which an older port cannot do: the player is told once.
    if (!OPENRAC_API_HAS(moby_set_joint_poses)) {
        warn_once(p, "a scene pose (the port cannot set a moby's joints)");
        return;
    }

    const long long joints = def["joints"].integer();
    std::string bytes =
        joints > 0 && joints < 256 ? pack_file(p, def["frames"].string()) : std::string();

    // A pose file whose size does not fit its joints plays nothing.
    if (pose_frames(bytes, static_cast<std::size_t>(std::max(0LL, joints))) == 0) {
        log(OPENRAC_LOG_WARN,
            std::format(
                "{}: actor \"{}\": its pose ({}) is not usable",
                p.scene->name,
                a.id,
                def["frames"].string()
            ));
        return;
    }

    // The port sets so many joints at most; the rest keep the class's animation.
    if (joints > OPENRAC_JOINT_OFFSETS_MAX) {
        warn_once(p, "a pose with more joints than the port sets (the rest keep the class's)");
    }

    a.pose = std::move(bytes);
    a.pose_joints = static_cast<std::size_t>(joints);
}

// The actor's face: its talks' envelopes decoded once, and a blink of its own.
void load_face(Play& p, ActorRun& a) {
    const Value& face = (*a.def)["face"];

    // A face turns joints, which an older port cannot do: the player is told once.
    if (!OPENRAC_API_HAS(moby_set_joints)) {
        warn_once(p, "a face (the port cannot turn a moby's joints)");
        return;
    }

    // Each talk carries its loudness envelope as base64.
    for (const Value& talk : face["talk"].items()) {
        std::string bytes;

        // A talk with no envelope cannot move the jaw, so it is left out.
        if (!base64_decode(talk["envelope"].string(), bytes) || bytes.empty()) {
            log(OPENRAC_LOG_WARN,
                std::format("{}: actor \"{}\": a talk with no envelope", p.scene->name, a.id));
            continue;
        }

        a.talks.emplace_back(talk["t"].tick(), std::move(bytes));
    }

    a.blink_seed = static_cast<std::uint32_t>(std::hash<std::string>{}(p.scene->name + "/" + a.id));
}

// Turns of the actor's joints, in order, each joint's composed into one.
struct JointTurns {
    std::vector<int> joints;                  // The joints turned, in the order they were added.
    std::vector<std::array<float, 4>> turns;  // Each joint's composed turn, as a quaternion.

    // Adds the turn `q` to `joint`, composed after any turn the joint already has.
    void add(int joint, const float q[4]) {
        // The port names joints with one byte.
        if (joint < 0 || joint > 255) {
            return;
        }

        // A joint already listed takes the new turn on top of its own.
        for (std::size_t i = 0; i < joints.size(); ++i) {
            // The turns compose in the order they were added.
            if (joints[i] == joint) {
                float r[4];

                quat_mul(turns[i].data(), q, r);
                std::copy(r, r + 4, turns[i].begin());
                return;
            }
        }

        // The port takes so many joints at most; the rest are dropped.
        if (joints.size() >= OPENRAC_JOINT_OFFSETS_MAX) {
            return;
        }

        joints.push_back(joint);
        turns.push_back({q[0], q[1], q[2], q[3]});
    }
};

// One turn about an axis the rig names ("axis": [x, y, z], `fallback` with none).
void turn_about(
    JointTurns& out, const Value& part, int joint, float degrees, V3 fallback = {1, 0, 0}
) {
    // A zero turn would only take a slot of the port's joints.
    if (degrees == 0) {
        return;
    }

    float q[4];

    axis_angle(vec(part["axis"], fallback), degrees, q);
    out.add(joint, q);
}

// Adds the turn of the mood rig's joint entry `j` to `out`, from none to its pose by the mood's
// weight `w`; a turn that collapses to nothing or is not a number is left out.
void mood_joint(const Value& j, float w, JointTurns& out) {
    float q[4] =
        {static_cast<float>(j["rotation"][0].number()),
         static_cast<float>(j["rotation"][1].number()),
         static_cast<float>(j["rotation"][2].number()),
         static_cast<float>(j["rotation"][3].number(1))};

    // From none to the pose by the mood's weight.
    if (q[3] < 0) {
        q[0] = -q[0], q[1] = -q[1], q[2] = -q[2], q[3] = -q[3];
    }

    float r[4] = {q[0] * w, q[1] * w, q[2] * w, 1 + (q[3] - 1) * w};
    const float l = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);

    // A turn that collapses to nothing or is not a number is left out.
    if (!(l > 1e-6f) || !std::isfinite(l)) {
        return;
    }

    // Scaled back to a unit quaternion.
    for (float& v : r) {
        v /= l;
    }

    out.add(j["joint"].integer(-1), r);
}

// The face at t: the jaw open as loud as the talk, the lids in a blink, the moods' poses, and the
// head's share of a look.
void face_turns(const ActorRun& a, int t, JointTurns& out) {
    const Value& face = (*a.def)["face"];
    const Value& rig = face["rig"];

    // A face with no rig names no joints to move.
    if (!rig.is_object()) {
        return;
    }

    // Each mood in force at t blends its rig's joint turns by its weight.
    for (const auto& [mood, w] : moods_at(face["moods"], t)) {
        // A mood's rig lists the joints it turns.
        for (const Value& j : rig["moods"][mood].items()) {
            mood_joint(j, w, out);
        }
    }

    const Value& jaw = rig["jaw"];

    // The jaw opens as loud as the loudest talk at t.
    if (jaw.is_object() && !a.talks.empty()) {
        float open = 0;

        // Talks may overlap; the loudest one wins.
        for (const auto& [start, bytes] : a.talks) {
            open = std::max(open, envelope_at(bytes, start, t));
        }

        turn_about(
            out, jaw, jaw["joint"].integer(-1), static_cast<float>(jaw["open"].number(20)) * open
        );
    }

    const Value& lids = rig["lids"];

    // The lids close in a blink unless the face turns blinking off.
    if (lids.is_object() && face["blink"].boolean(true)) {
        const float shut = blink_at(a.blink_seed, t);

        // Every lid joint closes the same amount.
        for (const Value& j : lids["joints"].items()) {
            turn_about(
                out, lids, j.integer(-1), static_cast<float>(lids["close"].number(30)) * shut
            );
        }
    }

    const Value& head = rig["head"];

    // The head takes its share of a look only when there is one.
    if (head.is_object() && a.head_yaw != 0) {
        turn_about(out, head, head["joint"].integer(-1), a.head_yaw * 180.0f / kPi, {0, 0, 1});
    }
}

// The scene's pose at t on the actor: every joint's turn and place set, in place of the class's.
void pose_tick(ActorRun& a, int t) {
    const int slot = a.moby_slot();

    // An actor with no moby this tick has no joints to set.
    if (slot < 0) {
        return;
    }

    const std::size_t n = std::min<std::size_t>(a.pose_joints, OPENRAC_JOINT_OFFSETS_MAX);
    std::vector<openrac_joint_offset> joints(n);

    // Every joint of the pose takes its turn and place at t.
    for (std::size_t j = 0; j < n; ++j) {
        const PoseKey k = pose_at(a.pose, a.pose_joints, j, t);

        joints[j].joint = static_cast<std::uint32_t>(j);
        offset_of(
            k.q, joints[j].rotation
        );  // the game's keys keep glTF's turn with x, y, z negated
        joints[j].translation[0] = k.t.x, joints[j].translation[1] = k.t.y,
        joints[j].translation[2] = k.t.z;
    }

    // A face on the pose (a voice line's jaw, blinks, moods): composed after the pose's own turns.
    if ((*a.def)["face"].is_object()) {
        JointTurns face;

        face_turns(a, t, face);
        std::vector<std::array<float, 4>> turns(n);

        // The pose's turns are copied out so the face can compose on them.
        for (std::size_t j = 0; j < n; ++j) {
            std::copy(joints[j].rotation, joints[j].rotation + 4, turns[j].begin());
        }

        face_on_pose(turns, face.joints, face.turns);

        // The composed turns go back into the offsets the port takes.
        for (std::size_t j = 0; j < n; ++j) {
            std::copy(turns[j].begin(), turns[j].end(), joints[j].rotation);
        }
    }

    a.joints_set = g_api->moby_set_joint_poses(g_mod, slot, joints.data(), static_cast<int>(n))
                   == OPENRAC_HOOK_OK;
}

// The height of the level's ground under `p`, looked for from a little above it to well below.
bool ground_below(V3 p, float& out) {
    // An older port cannot trace a line through the level, so no ground is found.
    if (!OPENRAC_API_HAS(level_line)) {
        return false;
    }

    const float top[3] = {p.x, p.y, p.z + 0.6f};
    float to[3] = {p.x, p.y, p.z - 1.5f};
    int blocked = 0;

    // A line that hits nothing has no ground under it in reach.
    if (g_api->level_line(top, to, &blocked) != OPENRAC_HOOK_OK || !blocked) {
        return false;
    }

    float hi = top[2];
    float lo = to[2];

    // Twelve halvings narrow the 2.1 unit search to under a thousandth of a unit.
    for (int i = 0; i < 12; ++i) {
        to[2] = (hi + lo) / 2;
        g_api->level_line(top, to, &blocked);
        (blocked ? lo : hi) = to[2];
    }

    out = (hi + lo) / 2;

    return true;
}

// Reads, as last drawn, each of the actor's legs' hip, knee and ankle into `frames` and the hip's
// parent into `parents`. False when the port cannot read one of the joints of moby `slot`.
bool read_legs(
    const ActorRun& a,
    int slot,
    std::vector<std::array<JointFrame, 3>>& frames,
    std::vector<JointFrame>& parents
) {
    // Each leg's hip, knee and ankle and the hip's parent are read as last drawn.
    for (std::size_t l = 0; l < a.legs.size(); ++l) {
        float f[12];

        // Hip, knee and ankle, in that order.
        for (std::size_t i = 0; i < 3; ++i) {
            // A joint the port cannot read leaves the feet as they are this tick.
            if (g_api->moby_joint_frame(slot, a.legs[l].joints[i], f) != OPENRAC_HOOK_OK) {
                return false;
            }

            frames[l][i] = joint_frame(f);
        }

        // The hip's parent gives the axes its turns are in.
        if (g_api->moby_joint_frame(slot, a.legs[l].parent, f) != OPENRAC_HOOK_OK) {
            return false;
        }

        parents[l] = joint_frame(f);
    }

    return true;
}

// Returns the height of the ground under an ankle at `at`, over the floor `root`, held to half a
// unit either way; 0 when no ground is in reach.
float ground_under(const V3& at, float root) {
    // The ground under the ankle (the bend moves it up and down only, so where it is across
    // is the animation's), the highest of a few points round it: a foot on the edge of a step
    // stands on the step.
    const V3 ankle{at.x, at.y, root + 0.3f};
    float want = 0;
    bool found = false;
    constexpr float kFoot = 0.06f;

    const V3 around[5] = {{0, 0, 0}, {kFoot, 0, 0}, {-kFoot, 0, 0}, {0, kFoot, 0}, {0, -kFoot, 0}};

    // The highest ground found round the ankle wins.
    for (const V3& o : around) {
        float under = 0;

        // A point with no ground in reach is left out.
        if (ground_below(ankle + o, under)) {
            const float w = std::clamp(under - root, -0.5f, 0.5f);

            want = found ? std::max(want, w) : w;
            found = true;
        }
    }

    return want;
}

// Takes `want` as the leg's settled height once it holds for a few ticks, and eases the leg's
// shift a quarter of the way to the settled height.
void settle_leg(ActorRun::Leg& leg, float want) {
    // A new height counts once it holds for a few ticks, so a foot swaying over an edge does
    // not flick between the step and the ground below.
    if (std::abs(want - leg.settled) <= 0.02f) {
        leg.pending_ticks = 0;
    } else if (leg.pending_ticks > 0 && std::abs(want - leg.pending) <= 0.02f) {
        // Eight ticks of the same new height make it the settled one.
        if (++leg.pending_ticks >= 8) {
            leg.settled = want, leg.pending_ticks = 0;
        }
    } else {
        leg.pending = want, leg.pending_ticks = 1;
    }

    leg.shift += (leg.settled - leg.shift) * 0.25f;
}

// Lowers the body of moby `slot` by `drop` through its root joint, in the root's axes over their
// length (the moby's scale); a root joint the port cannot read leaves the body unlowered.
void lower_root(ActorRun& a, int slot, float drop) {
    // The body is lowered by its root joint (a figure stands where the game's ground puts it): the
    // drop in the root's axes, over their length (the moby's scale).
    float root_frame[12];

    // A root joint the port cannot read leaves the body unlowered.
    if (g_api->moby_joint_frame(slot, 0, root_frame) == OPENRAC_HOOK_OK) {
        const JointFrame r = joint_frame(root_frame);
        const float size = length(r.z);

        // A joint with no length has no axes to put the drop in.
        if (size > 1e-6f) {
            const V3 down{0, 0, drop};

            a.feet_root =
                V3{dot(down, r.x), dot(down, r.y), dot(down, r.z)} * (1.0f / (size * size));
        }
    }
}

// Eases the joint turn `q` 40% of the way towards `fresh`, the short way round, and makes it unit.
void ease_turn(float* q, const float* fresh) {
    const float sign =
        q[0] * fresh[0] + q[1] * fresh[1] + q[2] * fresh[2] + q[3] * fresh[3] < 0 ? -1.0f : 1.0f;
    float n = 0;

    // Each of the quaternion's four parts eases 40% of the way per tick.
    for (int k = 0; k < 4; ++k) {
        q[k] += (sign * fresh[k] - q[k]) * 0.4f, n += q[k] * q[k];
    }

    n = std::sqrt(n);

    // Back to a unit quaternion; one that collapsed becomes no turn.
    for (int k = 0; k < 4; ++k) {
        q[k] = unit_part(q[k], n, k);
    }
}

// Bends `leg` so its ankle reaches its ground: from its pose `frame` under `parent` as read, the
// turns and lowering `lowered` of last tick taken off, and the body lowered by `drop` now.
void bend_leg(
    ActorRun::Leg& leg,
    const JointFrame& parent,
    const std::array<JointFrame, 3>& frame,
    float lowered,
    float drop
) {
    // The leg as animated (the turns and lowering of last tick taken off), lowered now, and
    // its ankle moved by its own shift.
    std::array<JointFrame, 3> f = leg_unturned(parent, frame, leg.turns, lowered);
    V3 target = f[2].at;

    target.z += leg.shift;

    // The whole leg goes down with the body.
    for (JointFrame& j : f) {
        j.at.z += drop;
    }

    const LegTurns turns = leg_ik(parent, f[0], f[1], f[2], target);

    const float* const fresh[3] = {turns.hip, turns.knee, turns.ankle};

    // Eased towards the new bend: the pose read back is the one drawn (between ticks too), so
    // taking the bend at once would chase that read's small errors into a shake.
    for (std::size_t i = 0; i < 3; ++i) {
        ease_turn(leg.turns[i].data(), fresh[i]);
    }
}

// Feet on the ground: each ankle moved by the ground under it against the height the actor stands
// at (steps, slopes), the body lowered for the lower foot, the legs bent to reach. Read from the
// pose last drawn, so it follows a tick behind the animation.
void feet_tick(ActorRun& a) {
    // An actor with no legs, or a port that cannot read joints, stands as animated.
    if (a.legs.empty() || !OPENRAC_API_HAS(moby_joint_frame)) {
        return;
    }

    const int slot = a.moby_slot();

    // An actor with no moby this tick has no joints to read.
    if (slot < 0) {
        return;
    }

    std::vector<std::array<JointFrame, 3>> frames(a.legs.size());
    std::vector<JointFrame> parents(a.legs.size());

    // A joint the port cannot read leaves the feet as they are this tick.
    if (!read_legs(a, slot, frames, parents)) {
        return;
    }

    // The animation's floor is where the actor stands: its place's height.
    const float root = a.position.z;
    const float lowered = a.feet_drop;  // as last drawn
    float drop = 0;

    // Each leg looks for the ground under its ankle and eases toward it.
    for (std::size_t l = 0; l < a.legs.size(); ++l) {
        ActorRun::Leg& leg = a.legs[l];
        const float want = ground_under(frames[l][2].at, root);

        settle_leg(leg, want);
        drop = std::min(drop, leg.shift);
    }

    a.feet_drop = drop;
    lower_root(a, slot, drop);

    // Each leg is bent so its ankle reaches its ground.
    for (std::size_t l = 0; l < a.legs.size(); ++l) {
        bend_leg(a.legs[l], parents[l], frames[l], lowered, drop);
    }
}

// Returns the actor's joint turns at t: its layers' by their weights, its face's, its legs' bends
// from feet_tick, and the root's place for the feet's lowering.
JointTurns joint_turns(const ActorRun& a, int t) {
    JointTurns turns;

    // Each layer adds its turns at t, by its weight at t.
    for (const ActorRun::Layer& layer : a.layers) {
        const float w = weight_at((*layer.def)["weight"], t);

        // One turn per joint of the layer.
        for (std::size_t j = 0; j < layer.joints.size(); ++j) {
            float q[4];

            layer_rotation(layer.frames, j, t, w, q);
            turns.add(layer.joints[j], q);
        }
    }

    face_turns(a, t, turns);

    // The legs' bends from feet_tick go on as turns too.
    for (const ActorRun::Leg& leg : a.legs) {
        // Hip, knee and ankle, in that order.
        for (std::size_t i = 0; i < 3; ++i) {
            float q[4];

            offset_of(leg.turns[i].data(), q);
            turns.add(leg.joints[i], q);
        }
    }

    // Feet lower the body through the root joint, so it takes an offset of no turn.
    if (!a.legs.empty()) {
        const float none[4] = {0, 0, 0, 1};

        turns.add(0, none);  // the root, moved below
    }

    return turns;
}

// Returns one offset for each joint of `turns`, in the order they were added; the root carries
// the feet's lowering as its move.
std::vector<openrac_joint_offset> joint_offsets(const ActorRun& a, const JointTurns& turns) {
    std::vector<openrac_joint_offset> offsets(turns.joints.size());

    // One offset per turned joint, in the order they were added.
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        offsets[i].joint = static_cast<std::uint32_t>(turns.joints[i]);
        std::copy(turns.turns[i].begin(), turns.turns[i].end(), offsets[i].rotation);

        // The root carries the feet's lowering as its move.
        if (turns.joints[i] == 0 && !a.legs.empty()) {
            offsets[i].translation[0] = a.feet_root.x;
            offsets[i].translation[1] = a.feet_root.y;
            offsets[i].translation[2] = a.feet_root.z;
        }
    }

    return offsets;
}

// The actor's joints at t: its layers, then its face, as offsets on its moby.
void joints_tick(ActorRun& a, int t) {
    // A pose sets every joint itself, so layers and face go through pose_tick.
    if (!a.pose.empty()) {
        pose_tick(a, t);
        return;
    }

    // An actor with no layers, legs or face has no joints to turn.
    if (a.layers.empty() && a.legs.empty() && !(*a.def)["face"].is_object()) {
        return;
    }

    // An older port cannot turn joints.
    if (!OPENRAC_API_HAS(moby_set_joints)) {
        return;
    }

    const int slot = a.moby_slot();

    // An actor with no moby this tick has no joints to set.
    if (slot < 0) {
        return;
    }

    const JointTurns turns = joint_turns(a, t);

    const std::vector<openrac_joint_offset> offsets = joint_offsets(a, turns);

    // No turns now and none set before: nothing to clear on the moby.
    if (offsets.empty() && !a.joints_set) {
        return;
    }

    a.joints_set = g_api->moby_set_joints(
                       g_mod,
                       slot,
                       // An empty list clears the joints set the tick before.
                       offsets.empty() ? nullptr : offsets.data(),
                       static_cast<int>(offsets.size())
                   )
                   == OPENRAC_HOOK_OK;
}

// Tells the port what the figure actor holds at its held key `e` (none when `none`): what the
// hero holds now, or one piece of a class.
void figure_held(const ActorRun& a, const Value* e, bool none) {
    openrac_held held{};

    held.size = sizeof(held);

    // "from": "hero" copies what the hero holds now; a class holds that one piece.
    if (!none && (*e)["from"].string() == "hero") {
        // A hero holding nothing gives an empty list.
        if (g_api->hero_held(&held) != OPENRAC_HOOK_OK) {
            held.count = 0;
        }
    } else if (!none) {
        held.count = 1;
        openrac_held_piece& piece = held.pieces[0];

        piece.slot = (*e)["slot"].integer(0);
        piece.item = (*e)["item"].integer(-1);
        piece.oclass = (*e)["class"].integer();
        piece.joint = (*e)["joint"].integer();
    }

    held.size = sizeof(held);
    g_api->figure_held(g_mod, a.figure, &held);
}

// Poses the actor's held moby of class `cls` at the joint its held key `e` names (in the actor's
// middle when the port cannot place it), making it on the first tick it is needed.
void held_pose(Play& p, ActorRun& a, const Value& e, int cls) {
    // At the joint as the port last drew it, else in the actor's middle.
    V3 where = a.position + V3{0, 0, 1};
    float joint_at[3];

    // The joint as the port last drew it, when the port can place joints.
    if (OPENRAC_API_HAS(moby_joint_position) && a.slot >= 0
        && g_api->moby_joint_position(a.slot, e["joint"].integer(), joint_at) == OPENRAC_HOOK_OK) {
        where = {joint_at[0], joint_at[1], joint_at[2]};
    }

    openrac_moby pose{};

    pose.size = sizeof(pose);
    std::memcpy(pose.position, &where, sizeof(float) * 3);
    std::memcpy(pose.rotation, &a.rotation, sizeof(float) * 3);

    // The held moby is made on the first tick it is needed.
    if (a.held_slot < 0) {
        a.held_slot = g_api->moby_spawn(g_mod, cls, &pose);

        // A level that cannot make the class gets a warning once, and the class is not tried again.
        if (a.held_slot < 0) {
            warn_once(p, std::format("a held moby of class {} (the level cannot make one)", cls));
            a.held_failed = cls;
            a.held_class = -1;
            return;
        }
    }

    pose.slot = a.held_slot;
    g_api->moby_pose(g_mod, a.held_slot, &pose);
}

// What an actor holds at t: a figure's pieces through the port; on a moby, a moby of the class kept
// on the joint.
void held_tick(Play& p, ActorRun& a, int t) {
    const Value& list = (*a.def)["held"];

    // An actor with no held list holds nothing of the cutscene's.
    if (!list.is_array() || list.size() == 0) {
        return;
    }

    const int at = anim_at(list, t);
    // Before the first key the actor holds nothing.
    const Value* e = at >= 0 ? &list[static_cast<std::size_t>(at)] : nullptr;
    const bool none = e == nullptr || (!e->has("class") && (*e)["from"].string() != "hero");

    // A figure's pieces are the port's: it is told what to hold and draws them.
    if (a.kind == ActorRun::Kind::Figure) {
        figure_held(a, e, none);
        return;
    }

    // Only level and spawned mobys can carry a held moby; props cannot.
    if (a.kind != ActorRun::Kind::Moby && a.kind != ActorRun::Kind::Spawned) {
        return;
    }

    // Copying the hero's pieces needs a figure; a moby cannot take them.
    if (!none && (*e)["from"].string() == "hero") {
        warn_once(p, "\"held\" from the hero on an actor that is not a figure");
        return;
    }

    int cls = none ? -1 : (*e)["class"].integer();

    // A class the level failed to make is not tried again.
    if (cls == a.held_failed) {
        cls = -1;
    }

    // A new class, or none, removes the moby held before.
    if (cls != a.held_class && a.held_slot >= 0) {
        g_api->moby_kill(g_mod, a.held_slot);
        a.held_slot = -1;
    }

    a.held_class = cls;

    // Nothing to hold this tick.
    if (cls < 0) {
        return;
    }

    held_pose(p, a, *e, cls);
}

// Riding another actor (or the hero, or one's joint): from a "ride" key on, the actor's own place
// and turn are kept as they were against its carrier when the key began, so it goes where the
// carrier goes and turns as it turns.
void ride_tick(Play& p, ActorRun& a, int t) {
    const Value& rides = (*a.def)["ride"];

    // An actor with no ride keys rides nothing.
    if (!rides.is_array()) {
        return;
    }

    const int i = ride_at(rides, t);

    // No ride key in force: the actor goes back to its own track.
    if (i < 0) {
        a.ride = -1;
        return;
    }

    const Value& key = rides[static_cast<std::size_t>(i)];
    const std::string carrier_id = key["actor"].string();

    // An actor cannot ride itself.
    if (carrier_id == a.id) {
        return;
    }

    const ActorRun* carrier = actor(p, carrier_id);
    V3 at;
    float yaw = 0;

    // The carrier's yaw: an actor's from its tracks, the hero's from the port.
    if (carrier != nullptr) {
        yaw = carrier->rotation.z;
    } else if (openrac_pose hero; carrier_id == "hero" && hero_pose(hero)) {
        yaw = hero.rotation[2];
    }

    // A carrier that is not there leaves the actor where its track puts it.
    if (!target_point(p, key, at)) {
        warn_once(p, std::format("a ride on \"{}\", who is not there", carrier_id));
        return;
    }

    // A new key takes the carrier's place and yaw as they are when it begins.
    if (a.ride != i) {
        a.ride = i;
        a.ride_from = at;
        a.ride_yaw = yaw;
    }

    const float turned = yaw - a.ride_yaw;

    a.position = at + turn_z(a.position - a.ride_from, turned);
    a.rotation.z += turned;
}

// Turns the actor's body towards what its look_at keys say, by their weight.
void look_tick(Play& p, ActorRun& a, int t) {
    const Value& keys = (*a.def)["look_at"];

    // An actor with no look_at keys turns as its track says.
    if (!keys.is_array() || keys.size() == 0) {
        return;
    }

    const Look look = look_at(keys, t);

    // Key -1 means the look is over: the body and head go back to the track's turn.
    if (look.key == -1) {
        a.looking = false;
        a.head_yaw = 0;
        return;
    }

    // A key that names a target turns toward it; others keep the last yaw.
    if (look.key >= 0) {
        V3 target;

        // A target not there keeps the last yaw.
        if (target_point(p, keys[static_cast<std::size_t>(look.key)]["target"], target)) {
            a.look_yaw = yaw_to(a.position, target, a.look_yaw);
        }
    }

    const float goal = angle_lerp(a.rotation.z, a.look_yaw, look.weight);

    // A new target turns the body round over a few ticks, not at once.
    a.look_turn = a.looking ? turn_toward(a.look_turn, goal, 0.2f) : goal;
    a.looking = true;
    // With a head in the face's rig, the head turns first, up to its limit, and the body the rest.
    const Value& head = (*a.def)["face"]["rig"]["head"];

    // A head in the rig takes its share of the turn; else the body takes it all.
    if (head.is_object()) {
        float body = 0;

        head_share(
            a.look_turn - a.rotation.z,
            static_cast<float>(head["limit"].number(60)) * kPi / 180.0f,
            a.head_yaw,
            body
        );
        a.rotation.z += body;
    } else {
        a.rotation.z = a.look_turn;
    }
}

// Finds or makes the actor `a` of the entry `def` from its source: a level moby by its spawn id
// (two actors cannot share one; a missing one may be spawned), a spawned class, a figure or a
// prop. Its kind stays None when the level cannot give it.
void actor_source(Play& p, ActorRun& a, const Value& def) {
    const Value& src = def["source"];
    // A first pose for actors made here: the track's first key.
    openrac_moby first{};

    first.size = sizeof(openrac_moby);
    const Value& key0 = def["track"][0];
    const V3 pos = vec(key0["position"]);
    const V3 rot = vec(key0["rotation"]);

    std::memcpy(first.position, &pos, sizeof(float) * 3);
    std::memcpy(first.rotation, &rot, sizeof(float) * 3);
    first.scale = 0;  // the class's own size; the track's scale multiplies it from the first tick

    // A level moby by its spawn id; two actors cannot share one.
    if (src.has("spawn_id")) {
        a.slot = spawn_slot(src["spawn_id"].integer());
        const bool taken = std::any_of(p.actors.begin(), p.actors.end(), [&](const ActorRun& o) {
            return o.kind == ActorRun::Kind::Moby && o.slot == a.slot;
        });

        // A moby already taken is dropped; a free one is driven; a missing one may be spawned.
        if (a.slot >= 0 && taken) {
            // Two actors on one level moby: the first has it.
            log(OPENRAC_LOG_WARN,
                std::format("{}: actor \"{}\" is a moby another actor has", p.scene->name, a.id));
            a.slot = -1;
        } else if (a.slot >= 0) {
            // The level moby as it was, so "end": "restore" can put it back.
            if (const openrac_moby* m = moby_at(a.slot)) {
                a.original = *m;
            }

            a.kind = g_api->moby_drive(g_mod, a.slot, 1) == OPENRAC_HOOK_OK ? ActorRun::Kind::Moby
                                                                            : ActorRun::Kind::None;
        } else if (def["missing"].string_or("spawn") == "spawn" && src.has("class")) {
            a.slot = g_api->moby_spawn(g_mod, src["class"].integer(), &first);
            a.kind = a.slot >= 0 ? ActorRun::Kind::Spawned : ActorRun::Kind::None;
        }
    } else if (src.has("class")) {
        a.slot = g_api->moby_spawn(g_mod, src["class"].integer(), &first);
        a.kind = a.slot >= 0 ? ActorRun::Kind::Spawned : ActorRun::Kind::None;
    } else if (src.has("figure")) {
        a.figure = g_api->figure_create(g_mod);
        a.kind = a.figure >= 0 ? ActorRun::Kind::Figure : ActorRun::Kind::None;
    } else if (src.has("prop")) {
        const std::string path = "pack:" + p.scene->pack_dir + "/" + src["prop"].string();

        a.prop = g_api->prop_create(g_mod, path.c_str());
        a.kind = a.prop >= 0 ? ActorRun::Kind::Prop : ActorRun::Kind::None;
    }
}

// Reads the legs of the actor's "feet" into `a`; an actor with no joints, or one with a pose,
// has no feet to set.
void load_legs(ActorRun& a, const Value& def, bool jointed) {
    // Each leg lists hip, knee and ankle, and optionally the hip's parent.
    for (const Value& leg : def["feet"]["legs"].items()) {
        // A leg of another length, an actor with no joints, or one with a pose has no feet to
        // set.
        if ((leg.size() != 3 && leg.size() != 4) || !jointed || !a.pose.empty()) {
            continue;
        }

        ActorRun::Leg l;

        // Hip, knee and ankle, in that order.
        for (std::size_t i = 0; i < 3; ++i) {
            l.joints[i] = static_cast<int>(leg[i].integer());
        }

        // A leg with no parent named hangs from the root joint.
        l.parent = leg.size() == 4 ? static_cast<int>(leg[3].integer()) : 0;
        a.legs.push_back(l);
    }
}

// Loads what turns the actor's joints, from its entry `def`: its scene pose, else its layers and
// feet, and its face.
void actor_parts(Play& p, ActorRun& a, const Value& def) {
    const bool jointed = a.kind != ActorRun::Kind::None && a.kind != ActorRun::Kind::Prop;

    // A scene pose moves every joint: layers and feet on it would be undone each tick. A face
    // is turned on top of it (pose_tick), so a new voice line moves the jaw of a game scene's
    // actor.
    if (def.has("pose") && jointed) {
        load_pose(p, a);
    }

    // A pose sets every joint, so layers and feet on the same actor are dropped with a warning.
    if (!a.pose.empty() && (def.has("layers") || def.has("feet"))) {
        warn_once(p, "layers or feet on an actor with a pose (the pose has every joint)");
    }

    // Layers need joints and no pose over them.
    if (def.has("layers") && jointed && a.pose.empty()) {
        load_layers(p, a);
    }

    load_legs(a, def, jointed);

    // Only an actor with joints can have a face.
    if (def.has("face") && jointed) {
        load_face(p, a);
    }
}

// Makes the playing cutscene's actors: finds or spawns each one's moby, figure or prop, and reads
// its layers, pose, face and legs.
void actors_begin(Play& p) {
    const Value& list = (*p.doc)["actors"];

    // Each actor of the file is found or made in the level.
    for (const Value& def : list.items()) {
        ActorRun a;

        a.def = &def;
        a.id = def["id"].string();
        actor_source(p, a, def);

        // An actor the level could not give is left out with a warning; the rest still play.
        if (a.kind == ActorRun::Kind::None) {
            log(OPENRAC_LOG_WARN,
                std::format("{}: actor \"{}\" is missing, skipped", p.scene->name, a.id));
        }

        actor_parts(p, a, def);

        p.actors.push_back(std::move(a));
    }

    // The new mobys' own size (their class's), for actor_tick's scale 1, and their class.
    read_mobys();

    // Each moby actor notes its class, so a slot the game gives to another moby is noticed.
    for (ActorRun& a : p.actors) {
        // Figures and props have no level moby of their own to watch.
        if (a.kind != ActorRun::Kind::Moby && a.kind != ActorRun::Kind::Spawned) {
            continue;
        }

        const openrac_moby* m = moby_at(a.slot);

        a.oclass = m != nullptr ? m->oclass : -1;
    }
}

// Whether the moby in `slot` is still the one of class `oclass` (the game may kill one, and give
// its slot to another).
bool still_there(int slot, int oclass) {
    const openrac_moby* m = moby_at(slot);

    return m != nullptr && (oclass < 0 || m->oclass == oclass);
}

// Places, animates and shows or hides the prop actor `a` at t; `visible` is 1 when its
// "visible" keys show it.
void prop_tick(Play& p, ActorRun& a, int t, int visible) {
    const Value& def = *a.def;

    openrac_prop_pose pose{};

    pose.size = sizeof(pose);
    std::memcpy(pose.position, &a.position, sizeof(float) * 3);
    quaternion(a.rotation, pose.rotation);
    pose.scale = a.scale;
    g_api->prop_pose(g_mod, a.prop, &pose);
    // A skinned .glb: its anims entry's animation (seq: its index in the file), from the
    // entry's start at its speed, looped unless the entry says not.
    const int anim = anim_at(def["anims"], t);

    // An animated prop needs a newer port; an older one is told once and the entry stopped
    // otherwise.
    if (anim >= 0 && OPENRAC_API_HAS(prop_animate)) {
        const Value& e = def["anims"].items()[static_cast<std::size_t>(anim)];

        const double seconds =
            (t - e["t"].tick()) / 60.0 * e["speed"].number(1) + e["frame"].tick() / 30.0;
        g_api->prop_animate(
            g_mod,
            a.prop,
            static_cast<int>(e["seq"].integer()),
            static_cast<float>(seconds),
            e["loop"].boolean(true) ? 1 : 0
        );
    } else if (anim >= 0) {
        warn_once(p, "an animated prop (needs a newer port)");
    } else if (a.anim >= 0 && OPENRAC_API_HAS(prop_animate)) {
        g_api->prop_animate(g_mod, a.prop, -1, 0.0f, 0);
    }

    a.anim = anim;

    // Visibility is set only when it changes.
    if (visible != a.visible) {
        g_api->prop_hide(g_mod, a.prop, !visible);
    }

    a.visible = visible;
}

// Reads the actor's own size (scale 1) from what it is in the level: a level moby's, the hero's
// for a figure, or a spawned moby's as the level gave it (`now`); left 0 when none is known.
void read_base_scale(ActorRun& a, const openrac_moby* now) {
    // Scale 1 is the actor's own size: a level moby's, a new moby's, the hero's for a figure.
    openrac_pose hero;

    // A level moby's own size, a figure's the hero's, a spawned moby's what the level gave it.
    if (a.kind == ActorRun::Kind::Moby && a.original.scale > 0) {
        a.base_scale = a.original.scale;
    } else if (a.kind == ActorRun::Kind::Figure && hero_pose(hero) && hero.scale > 0) {
        a.base_scale = hero.scale;
    } else if (now != nullptr && now->scale > 0) {
        a.base_scale = now->scale;
    }
}

// The animation a moby or figure actor is posed with this tick.
struct AnimFrame {
    std::uint32_t seq = 0;    // The sequence it plays.
    std::uint32_t frame = 0;  // Its frame.
    std::uint32_t next = 0;   // The frame it blends towards.
    float anim_time = 0;      // The time into the frame.
    float speed = 1;          // The animation's speed.
    int anim = -1;            // The anims entry that decided it, -1 for none.
    int gait = -1;            // The walk's gait that decided it, -1 for none.
};

// Returns the animation the moby `now` has, or the defaults when there is none.
AnimFrame anim_frame_of(const openrac_moby* now) {
    AnimFrame st;

    st.seq = now ? now->seq : 0;
    st.frame = now ? now->frame : 0;
    st.next = now ? now->next_frame : 0;
    st.anim_time = now ? now->anim_time : 0;
    st.speed = now ? now->anim_speed : 1;

    return st;
}

// Decides the actor's animation from its pose, its walk's gait `st.gait` and its anims entry
// `st.anim` (of `anims`), in that order, into `st`; a new gait or entry starts its sequence.
void choose_anim(Play& p, const ActorRun& a, const std::vector<Value>& anims, AnimFrame& st) {
    // A pose, then a walk's gait, then an anims entry decide the animation, in that order.
    if (!a.pose.empty()) {
        // The class's own animation plays on under the pose, which sets every joint (the port
        // evaluates a moby's joints only once it has a frame of its own).
        st.speed = 1;
        st.gait = -1;
    } else if (st.gait >= 0) {
        st.speed = 1;

        // A new gait starts its sequence from its first frame.
        if (st.gait != a.gait) {
            st.seq = static_cast<std::uint32_t>(st.gait), st.frame = 0, st.next = 1,
            st.anim_time = 0;
        }

        st.anim = a.anim;  // kept: an anims entry after the walk still starts as new
    } else if (st.anim >= 0) {
        const Value& e = anims[static_cast<std::size_t>(st.anim)];

        st.speed = static_cast<float>(e["speed"].number(1));

        // A new anims entry starts its sequence at its frame.
        if (st.anim != a.anim) {
            st.seq = static_cast<std::uint32_t>(e["seq"].integer());
            st.frame = static_cast<std::uint32_t>(e["frame"].tick());
            st.next = st.frame + 1;
            st.anim_time = 0;

            // The port blends over 4 ticks only; another blend is told once.
            if (e.has("blend") && e["blend"].tick() != 4) {
                warn_once(p, "a blend other than 4 ticks");
            }
        }
    }
}

// Sends the actor's pose: through the port for a figure, as the record's fields for a moby; at
// `body`, of size `size` (0 keeps the moby's own), with the animation `st`.
void send_pose(const ActorRun& a, const V3& body, float size, const AnimFrame& st) {
    // A figure takes a pose through the port; a moby takes its record's fields.
    if (a.kind == ActorRun::Kind::Figure) {
        openrac_pose pose{};

        pose.size = sizeof(pose);
        pose.level = g_level.number;
        std::memcpy(pose.position, &body, sizeof(float) * 3);
        std::memcpy(pose.rotation, &a.rotation, sizeof(float) * 3);
        pose.scale = size;
        pose.item = -1;
        pose.seq = st.seq, pose.frame = st.frame, pose.next_frame = st.next;
        pose.anim_time = st.anim_time, pose.anim_speed = st.speed;
        pose.flags = OPENRAC_POSE_ON_GROUND;
        g_api->figure_pose(g_mod, a.figure, &pose);
    } else {
        openrac_moby pose{};

        pose.size = sizeof(pose);
        pose.slot = a.slot;
        std::memcpy(pose.position, &body, sizeof(float) * 3);
        std::memcpy(pose.rotation, &a.rotation, sizeof(float) * 3);
        pose.scale = size;
        pose.seq = st.seq, pose.frame = st.frame, pose.next_frame = st.next;
        pose.anim_time = st.anim_time, pose.anim_speed = st.speed;
        g_api->moby_pose(g_mod, a.slot, &pose);
    }
}

// True when the actor's moby was killed by the game, or its slot given to another; the actor is
// then dropped from the cutscene with a warning.
bool actor_gone(const Play& p, ActorRun& a) {
    // A moby the game killed, or whose slot it gave to another, is dropped from the cutscene.
    if ((a.kind == ActorRun::Kind::Moby || a.kind == ActorRun::Kind::Spawned)
        && !still_there(a.slot, a.oclass)) {
        log(OPENRAC_LOG_WARN,
            std::format("{}: actor \"{}\" was taken out of the level", p.scene->name, a.id));
        a.kind = ActorRun::Kind::None;
        a.slot = -1;
        return true;
    }

    return false;
}

// The gait the actor's walk plays at t, or -1: a walk with gaits plays them (walking, then
// standing), unless the anims entry `anim` (of `anims`) started after the walk did.
int walk_gait(const Value& def, const std::vector<Value>& anims, int anim, int t) {
    const Value& path = def["path"];
    int gait = -1;

    // Gaits play only while no anims entry started after the walk did.
    if (path["gaits"].is_array()
        && (anim < 0 || anims[static_cast<std::size_t>(anim)]["t"].tick() < path["t"].tick())) {
        gait = gait_at(path["gaits"], walk_state(path, t), path["speed"].number(8));
    }

    return gait;
}

// Poses the moby or figure actor `a` where its tracks put it, with the animation its pose, walk
// gait `gait` and anims entry `anim` decide. Returns the actor's moby slot, -1 for none.
int pose_actor(Play& p, ActorRun& a, int anim, int gait) {
    const auto& anims = (*a.def)["anims"].items();

    const int slot =
        a.kind == ActorRun::Kind::Figure ? g_api->figure_slot(g_mod, a.figure) : a.slot;
    const openrac_moby* now = moby_at(slot);

    // The actor's own size is read once, from what it is in the level.
    if (a.base_scale <= 0) {
        read_base_scale(a, now);
    }

    // Size unknown yet (0): the moby keeps the one it has.
    const float size = a.base_scale > 0 ? a.scale * a.base_scale : 0.0f;
    AnimFrame st = anim_frame_of(now);

    st.anim = anim;
    st.gait = gait;
    choose_anim(p, a, anims, st);
    a.anim = st.anim;
    a.gait = st.gait;
    const V3 body = a.position;

    send_pose(a, body, size, st);

    return slot;
}

// Moves actor `a` to tick `t` of its track, path and ride, and turns it by its looks.
void move_actor(Play& p, ActorRun& a, int t) {
    const Value& def = *a.def;

    track_at(def["track"], t, a.position, a.rotation, a.scale);
    path_at(def["path"], t, a.position, a.rotation);
    ride_tick(p, a, t);

    // With a pose the root joint takes the turn, so the moby itself does not turn.
    if (!a.pose.empty()) {
        a.rotation = {};  // the pose's root joint has the actor's turn
    }

    // Outside a look the look starts from where the actor faces now.
    if (!a.looking) {
        a.look_yaw = a.rotation.z;
    }

    // Looks turn the body, which a pose already sets.
    if (a.pose.empty()) {
        look_tick(p, a, t);
    }
}

// Moves actor `a` to tick `t` of its tracks: its place, turn, animation, joints, held moby and
// visibility.
void actor_tick(Play& p, ActorRun& a, int t) {
    // An actor the level could not give has nothing to move.
    if (a.kind == ActorRun::Kind::None) {
        return;
    }

    // A moby the game killed, or whose slot it gave to another, is dropped from the cutscene.
    if (actor_gone(p, a)) {
        return;
    }

    // A held moby the game took away is made again next tick.
    if (a.held_slot >= 0 && !still_there(a.held_slot, a.held_class)) {
        a.held_slot = -1;
    }

    const Value& def = *a.def;

    move_actor(p, a, t);

    feet_tick(a);

    const int visible = visible_at(def["visible"], t) ? 1 : 0;

    // A prop is the port's: it is placed, animated and hidden through its own calls.
    if (a.kind == ActorRun::Kind::Prop) {
        prop_tick(p, a, t, visible);
        return;
    }

    // Animation: a new anims entry starts its sequence at its frame; after that the game plays it
    // on by itself, so the pose hands back what the moby has (no pull back to a key).
    const auto& anims = def["anims"].items();
    const int anim = anim_at(def["anims"], t);
    // A walk with gaits plays them (walking, then standing), unless an anims entry started after
    // the walk did.
    const int gait = walk_gait(def, anims, anim, t);

    const int slot = pose_actor(p, a, anim, gait);

    // Visibility is set only when it changes, and only on a moby there is.
    if (visible != a.visible && slot >= 0) {
        g_api->moby_hide(g_mod, slot, !visible);
    }

    a.visible = visible;
    held_tick(p, a, t);
    joints_tick(a, t);

    // The held moby is hidden and shown with its actor.
    if (a.held_slot >= 0 && a.held_hidden != !visible) {
        g_api->moby_hide(g_mod, a.held_slot, !visible);
        a.held_hidden = !visible;
    }
}

// Gives the actor back at the cutscene's end by its "end" (`end`): a level moby removed, put
// back or kept, and what the cutscene made kept or removed.
void give_back(const ActorRun& a, const std::string& end) {
    // Each kind of actor goes back its own way.
    switch (a.kind) {
        // A level moby: removed, put back as it was, or kept where the cutscene left it.
        case ActorRun::Kind::Moby:
            // "remove" takes the level moby out for good.
            if (end == "remove") {
                g_api->moby_kill(g_mod, a.slot);
                break;
            }

            // "restore" puts the moby back where it was and shows it if it was shown.
            if (end == "restore") {
                openrac_moby back = a.original;

                back.size = sizeof(back);
                g_api->moby_pose(g_mod, a.slot, &back);

                // A moby hidden before the cutscene stays hidden.
                if (!(a.original.flags & OPENRAC_MOBY_HIDDEN)) {
                    g_api->moby_hide(g_mod, a.slot, 0);
                }
            }

            g_api->moby_drive(g_mod, a.slot, 0);
            break;
        // A moby the cutscene made.
        case ActorRun::Kind::Spawned:
            // A moby made for the cutscene has no update of the game's to go back to: it stays
            // as a still pose ("keep") or goes.
            if (end != "keep") {
                g_api->moby_kill(g_mod, a.slot);
            }

            break;
        // A figure the cutscene made.
        case ActorRun::Kind::Figure:
            // "keep" leaves the figure standing where the cutscene left it.
            if (end != "keep") {
                g_api->figure_remove(g_mod, a.figure);
            }

            break;
        // A prop the cutscene made.
        case ActorRun::Kind::Prop:
            // "keep" leaves the prop where the cutscene left it.
            if (end != "keep") {
                g_api->prop_remove(g_mod, a.prop);
            }

            break;
        // An actor that was never there has nothing to give back.
        case ActorRun::Kind::None:
            break;
    }
}

// Gives each actor back to the level as its "end" says: kept, removed or restored.
void actors_end(Play& p) {
    // Each actor ends on its own "end" ("keep" when it has none).
    for (ActorRun& a : p.actors) {
        const std::string end = (*a.def)["end"].string_or("keep");

        // A skip puts every actor where the cutscene leaves it.
        if (p.skipped) {
            actor_tick(p, a, p.scene->length);
        }

        // Joints this player set are cleared, so the class's animation has them again.
        if (a.joints_set) {
            g_api->moby_set_joints(g_mod, a.moby_slot(), nullptr, 0);
        }

        // A held moby stays as a still moby on "keep", and goes otherwise.
        if (a.held_slot >= 0) {
            // "keep" hands the held moby back to the game's update.
            if (end == "keep") {
                g_api->moby_drive(g_mod, a.held_slot, 0);
            } else {
                g_api->moby_kill(g_mod, a.held_slot);
            }
        }

        give_back(a, end);
    }
}

// --- Camera

// Returns the camera keys of the playing cutscene in time order, with actor eyes and targets placed
// where the actors are now.
std::vector<CamKey> camera_keys(Play& p) {
    const auto& all = (*p.doc)["camera"]["keys"].items();
    std::vector<CamKey> keys;

    // Keys in time order; each one may lean on the key before it.
    for (const std::size_t i : by_time(all)) {
        const Value& k = all[i];

        V3 target;
        V3 eye;
        const bool has_target = target_point(p, k["look_at"], target);
        // An eye on an actor ({"actor", "joint", "offset", "turn"}) goes with it.
        const bool on_actor = k["eye"].is_object() && target_point(p, k["eye"], eye);

        CamKey c = camera_key(
            k,
            keys.empty() ? nullptr : &keys.back(),
            has_target ? &target : nullptr,
            on_actor ? &eye : nullptr
        );
        // "turn": the key's turn is the actor's own, so the camera turns as the actor does.
        float yaw = 0;

        // An eye with "turn" and no target turns with the actor it rides.
        if (on_actor && k["eye"]["turn"].boolean() && !has_target
            && actor_yaw(p, k["eye"]["actor"].string(), yaw)) {
            // Only a key with its own rotation has a forward to turn.
            if (k.has("rotation")) {
                c.forward = turn_z(c.forward, yaw);
            }

            c.in = turn_z(c.in, yaw);
            c.out = turn_z(c.out, yaw);
        }

        keys.push_back(c);
    }

    return keys;
}

// Returns the port's camera for an eye, a forward and a roll in degrees.
openrac_camera make_camera(V3 eye, V3 forward, float roll) {
    const CameraAxes axes = camera_axes(forward, roll);
    openrac_camera cam{};

    cam.size = sizeof(cam);
    std::memcpy(cam.eye, &eye, sizeof(float) * 3);
    std::memcpy(cam.forward, &axes.forward, sizeof(float) * 3);
    std::memcpy(cam.left, &axes.left, sizeof(float) * 3);
    std::memcpy(cam.up, &axes.up, sizeof(float) * 3);

    return cam;
}

// Reads the cutscene's camera at `t` into `out`, with its shake; false when it has no keys.
bool camera_at(Play& p, int t, CameraPose& out) {
    // A cutscene with no camera keys leaves the game's camera.
    if (!camera_pose(camera_keys(p), t, out)) {
        return false;
    }

    out.eye = out.eye + shake_at((*p.doc)["camera"]["shake"], t);

    return true;
}

// The camera's field of view, once the camera is the cutscene's (0 gives the game's back).
void fov_set(Play& p, float fov) {
    // The same field of view as last time is not asked for again.
    if (fov == p.last_fov) {
        return;
    }

    // An older port cannot set the field of view: told once, when the cutscene asks for one.
    if (!OPENRAC_API_HAS(camera_fov)) {
        // Giving the game's back needs no call, so only a real ask warns.
        if (fov > 0) {
            warn_once(p, "a camera field of view (the port cannot set one)");
        }

        return;
    }

    // The value is kept only when the port took it, so a refusal is asked again.
    if (g_api->camera_fov(g_mod, fov) == OPENRAC_HOOK_OK) {
        p.last_fov = fov;
    }
}

// The game's music, lowered as options.music says, `k` of the way in.
void music_set(Play& p, int t, float k) {
    // "keep" leaves the game's music alone.
    if (p.music == "keep") {
        return;
    }

    g_api->music_volume(g_mod, music_gain(p.music, t, k));
}

// --- Over the picture

// The letterbox and the fade at t, `k` of the way in (less on the way back to the game).
void overlay_tick(Play& p, int t, float k) {
    // A port that does not draw for mods has nothing to draw into.
    if (!g_has_overlay) {
        return;
    }

    g_bars = (*p.doc)["options"]["letterbox"].boolean(true) ? letterbox_at(t) * k : 0.0f;
    Rgba fade = fade_at((*p.doc)["events"], t);

    fade.a *= k;
    g_fade = pack_rgba(fade);
}

// Draws the subtitle pictures, one above the other, centred where the HUD's lines go, with a
// shadow, on a picture `width` by `height`. Called on the window's thread; takes the pictures'
// lock.
void draw_pictures(const openrac_overlay* o, float width, float height) {
    const std::lock_guard<std::mutex> lock(g_pictures_lock);
    float total = 0;

    // The pictures' heights add up so the stack can be centred.
    for (const auto& pic : g_pictures) {
        total += static_cast<float>(pic->height) * pic->pixel;
    }

    float y = height * 0.80f - total / 2;

    // Each picture is drawn under the one before.
    for (const auto& pic : g_pictures) {
        const float x = (width - static_cast<float>(pic->width) * pic->pixel) / 2;

        // A dark shadow one pixel down and right, then the light text over it.
        for (const std::uint32_t colour : {0x000000C0u, 0xF0F0F0FFu}) {
            const float shift = colour == 0xF0F0F0FFu ? 0.0f : 1.0f;

            // One rectangle per lit run of the picture's row.
            for (const BitmapRun& r : pic->runs) {
                o->rect(
                    o->context,
                    x + r.x * pic->pixel + shift,
                    y + r.y * pic->pixel + shift,
                    r.length * pic->pixel,
                    pic->pixel,
                    colour
                );
            }
        }

        y += static_cast<float>(pic->height) * pic->pixel;
    }
}

// Draws the letterbox, the subtitle pictures and the fade over the game's picture. Called by the
// port on the window's thread, so it reads only the atomics and the locked pictures.
void draw_overlay(void*, const openrac_overlay* o) {
    constexpr float kWidth = 512;
    constexpr float kHeight = 448;
    constexpr float kBar = kHeight * 0.12f;
    const float bars = g_bars.load();

    // No bars while the letterbox is closed.
    if (bars > 0) {
        o->rect(o->context, 0, 0, kWidth, kBar * bars, 0x000000FFu);
        o->rect(o->context, 0, kHeight - kBar * bars, kWidth, kBar * bars, 0x000000FFu);
    }

    // Subtitle pictures, one above the other, centred where the HUD's lines go, with a shadow.
    draw_pictures(o, kWidth, kHeight);

    const std::uint32_t fade = g_fade.load();

    // A fade with no alpha covers nothing.
    if ((fade & 0xFFu) != 0) {
        o->rect(o->context, 0, 0, kWidth, kHeight, fade);
    }
}

// --- Subtitles

// Returns subtitle `i`'s picture in `lang`, decoded from `bitmap` the first time it shows and kept;
// a broken one is kept empty and warned about once.
const std::shared_ptr<const SubPicture>& subtitle_picture(
    Play& p, std::size_t i, const std::string& lang, const Value& bitmap
) {
    auto& pic = p.pictures[{i, lang}];

    // A picture is decoded the first time its subtitle shows, then kept.
    if (!pic) {
        auto made = std::make_shared<SubPicture>();

        // A broken picture is kept empty, so it is warned about once and never drawn.
        if (bitmap_runs(bitmap, made->runs)) {
            made->width = bitmap["width"].integer();
            made->height = bitmap["height"].integer();
            made->pixel = static_cast<float>(std::clamp(bitmap["pixel"].number(0.5), 0.1, 4.0));
        } else {
            log(OPENRAC_LOG_WARN,
                std::format("{}: subtitle {} has a broken {} picture", p.scene->name, i, lang));
        }

        pic = std::move(made);
    }

    return pic;
}

// Adds one HUD line per row of a subtitle to `lines`, centred round 80% down the picture.
void add_rows(std::vector<openrac_hud_text>& lines, const std::vector<std::string>& rows) {
    // One HUD line per row, centred round 80% down the picture.
    for (std::size_t r = 0; r < rows.size(); ++r) {
        openrac_hud_text line{};

        std::snprintf(line.text, sizeof(line.text), "%s", rows[r].c_str());
        line.x = 0.5f;
        line.y =
            0.80f + 0.055f * static_cast<float>(r) - 0.0275f * static_cast<float>(rows.size() - 1);
        line.scale = 0.75f;
        line.rgba[0] = line.rgba[1] = line.rgba[2] =
            190;  // white, as the picture lines (the font is grey at 128)
        line.rgba[3] = 255;
        line.flags = OPENRAC_HUD_SHADOW;
        lines.push_back(line);
    }
}

// Shows the subtitles in force at `t`: as HUD text the game's font can write, else as pictures.
void subtitles_tick(Play& p, int t) {
    std::vector<openrac_hud_text> lines;
    std::vector<std::shared_ptr<const SubPicture>> pictures;
    // Subtitles off: none (and the lines already up go).
    const static std::vector<Value> no_lines;
    const auto& list = g_subtitles ? (*p.doc)["subtitles"].items() : no_lines;

    // Each subtitle in force at t is shown; the rest are not.
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Value& s = list[i];

        // Outside its time a subtitle is not shown; with no end it lasts 120 ticks (two seconds).
        if (t < s["t"].tick() || t >= s["end"].tick(s["t"].tick() + 120)) {
            continue;
        }

        const Value& text = s["text"];

        const std::string lang =
            text.is_string() ? std::string() : pick_language(text, (*p.doc)["languages"]);
        // A line the editor wrote as a picture (Japanese, and any the game's font cannot write).
        const Value& bitmap = s["bitmap"][lang];

        // A language with a picture is drawn as one, when the port draws for mods.
        if (!lang.empty() && bitmap.is_object() && g_has_overlay) {
            const auto& pic = subtitle_picture(p, i, lang, bitmap);

            // Four pictures at most fit over the picture at once.
            if (!pic->runs.empty() && pictures.size() < 4) {
                pictures.push_back(pic);
            }

            continue;
        }

        // Japanese text has no picture here, and the HUD's font cannot write it.
        if (lang == "ja") {
            warn_once(p, "Japanese subtitles without a picture (the HUD font has only ASCII)");
            continue;
        }

        // Lines of up to 40 letters, broken at spaces, at most three.
        const std::vector<std::string> rows =
            wrap(ascii(text.is_string() ? text.string() : text[lang].string()));

        add_rows(lines, rows);
    }

    // The port shows eight HUD lines at most.
    if (lines.size() > 8) {
        lines.resize(8);
    }

    g_api->hud_text_set(
        g_mod, lines.empty() ? nullptr : lines.data(), static_cast<int>(lines.size())
    );
    show_pictures(std::move(pictures));
}

// --- Sounds

// Plays the game sound of the cutscene's sound `s` on the hero, or on the moby of the actor it
// names, through the game's own sound code; one the port cannot play is warned about once.
void play_game_sound(Play& p, const Value& s) {
    const std::string who = s["actor"].string_or("hero");
    const ActorRun* a = who == "hero" ? nullptr : actor(p, who);
    const int slot = a != nullptr ? a->moby_slot() : -1;

    // The hero, unless an actor of the cutscene is named "hero"; then an actor's moby; else
    // none.
    if (who == "hero" && actor(p, "hero") == nullptr) {
        g_api->hero_sound_play(g_mod, s["game_sound"].integer(), 0);
    } else if (slot >= 0 && OPENRAC_API_HAS(moby_sound_play)) {
        g_api->moby_sound_play(g_mod, slot, s["game_sound"].integer(), 0);
    } else {
        warn_once(p, "a game sound on an actor the port cannot play one on");
    }
}

// Starts the file of the cutscene's sound `s` (by the player's language when it has one) at tick
// `t` and `volume`, and keeps its voice for the fades; nothing plays when there is no file.
void play_file(Play& p, const Value& s, int t, float volume) {
    const Value& file = s["file"];
    std::string path = file.is_string() ? file.string() : std::string();

    // A file by language takes the player's language.
    if (file.is_object()) {
        const std::string lang = pick_language(file, (*p.doc)["languages"]);

        path = file[lang].string();
    }

    // No file for this language: nothing plays.
    if (path.empty()) {
        return;
    }

    const int id = sound_id(p, path);

    // A sound the port could not load was already logged.
    if (id < 0) {
        return;
    }

    Voice v;

    v.fade_in = s["fade_in"].tick();
    v.fade_out = s["fade_out"].tick();
    v.start = t;
    // Music with no end of its own plays to the scene's end; any other sound to its own.
    const int own_end = s["kind"].string() == "music" ? p.scene->length : -1;

    v.end = s.has("end") ? s["end"].tick() : own_end;
    v.volume = volume;
    v.voice = g_api->sound_play(g_mod, id, v.fade_in > 0 ? 0.0f : volume, 1.0f, 0);

    // A voice of 0 is one the port could not start.
    if (v.voice != 0) {
        p.voices.push_back(v);
    }
}

// Stops the voices that reached their end and sets the volume of those that fade or are muted.
void fade_voices(Play& p, int t) {
    // Fades.
    for (Voice& v : p.voices) {
        // A voice with an end stops there.
        if (v.end >= 0 && t >= v.end) {
            g_api->sound_stop(g_mod, v.voice);
            v.voice = 0;
            continue;
        }

        // Only a voice that fades or is muted needs its volume set each tick.
        if (v.fade_in > 0 || v.fade_out > 0 || p.muted) {
            g_api->sound_set(
                g_mod, v.voice, v.volume * fade_gain(v.start, v.fade_in, v.fade_out, v.end, t), 1.0f
            );
        }
    }
}

// Starts the sounds whose time has come and fades or stops the ones playing, at tick `t`.
void sounds_tick(Play& p, int t) {
    const auto& list = (*p.doc)["sounds"].items();

    // Each sound starts once, the first tick at or after its time.
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Value& s = list[i];

        // A sound already started, or not due yet, is left.
        if (p.sounds_done[i] || t < s["t"].tick()) {
            continue;
        }

        p.sounds_done[i] = 1;

        // A skip marks the sounds done without playing them.
        if (p.skipped) {
            continue;
        }

        const float volume = std::clamp(static_cast<float>(s["volume"].number(1)), 0.0f, 4.0f);

        // A game sound plays on the hero or on an actor's moby, through the game's own sound code.
        if (s.has("game_sound")) {
            play_game_sound(p, s);

            continue;
        }

        play_file(p, s, t, volume);
    }

    fade_voices(p, t);

    std::erase_if(p.voices, [](const Voice& v) { return v.voice == 0; });
    p.muted = false;
}

// --- Air and slow motion

// The scene's fog and background, eased by `k` (1 in the scene, to 0 on the way out).
void air_tick(Play& p, int t, float k) {
    // An older port has no scene air.
    if (!OPENRAC_API_HAS(scene_air)) {
        return;
    }

    const Air a = air_at((*p.doc)["events"], t);

    // No air in force, or eased out: the port's air is cleared once.
    if (a.weight * k <= 0 || (!a.fog && !a.background)) {
        // Cleared only if this player set it.
        if (p.air_set) {
            g_api->scene_air(g_mod, nullptr);
        }

        p.air_set = false;
        return;
    }

    openrac_air air{};

    air.size = sizeof(air);
    air.flags = (a.fog ? OPENRAC_AIR_FOG : 0u) | (a.background ? OPENRAC_AIR_BACKGROUND : 0u);
    std::memcpy(air.fog_colour, a.fog_colour, sizeof(air.fog_colour));
    air.fog_near = a.fog_near;
    air.fog_far = a.fog_far;
    air.fog_thickness = a.fog_thickness;
    std::memcpy(air.background, a.back, sizeof(air.background));
    air.weight = a.weight * k;
    p.air_set = g_api->scene_air(g_mod, &air) == OPENRAC_HOOK_OK;
}

// Asks the port to run the game at `stretch` of its speed, once per change.
void stretch_set(Play& p, float stretch) {
    // The same stretch as last time, or a port that cannot stretch, asks nothing.
    if (stretch == p.last_stretch || !OPENRAC_API_HAS(time_stretch)) {
        return;
    }

    // The value is kept only when the port took it, so a refusal is asked again.
    if (g_api->time_stretch(g_mod, stretch) == OPENRAC_HOOK_OK) {
        p.last_stretch = stretch;
    }
}

// Warns once for each event kind the port is too old to play.
void air_check(Play& p) {
    // Each event is checked against the calls it needs.
    for (const Value& e : (*p.doc)["events"].items()) {
        const std::string what = e["do"].string();

        // Fog and background need the scene_air call.
        if (what == "air" && !OPENRAC_API_HAS(scene_air)) {
            warn_once(p, "fog or background (needs a newer port)");
        }

        // Slow motion needs the time_stretch call.
        if (what == "slow" && !OPENRAC_API_HAS(time_stretch)) {
            warn_once(p, "slow motion (needs a newer port)");
        }

        // Hiding ties needs the tie_hide call.
        if (what == "tie_hide" && !OPENRAC_API_HAS(tie_hide)) {
            warn_once(p, "hiding ties (needs a newer port)");
        }
    }
}

// --- Events

// Runs a moby event ("moby_hide" or "moby_kill", `what`) on the level moby of its spawn id: a kill is
// for good; a hide or show not persistent is undone at the scene's end.
void event_moby(Play& p, const Value& e, const std::string& what) {
    const int slot = spawn_slot(e["spawn_id"].integer());

    // A spawn id the level has no moby for does nothing.
    if (slot < 0) {
        return;
    }

    // A kill is for good; hide and show are kept for the scene's end.
    if (what == "moby_kill") {
        g_api->moby_kill(g_mod, slot);
        p.mobys_forced.erase(slot);
        std::erase(p.mobys_shown, slot);
        std::erase(p.mobys_hidden, slot);
    } else {
        const bool on = e["on"].boolean(true);
        const openrac_moby* before = moby_at(slot);
        const bool was_hidden = before != nullptr && (before->flags & OPENRAC_MOBY_HIDDEN) != 0;

        // A moby the port would not hide or show is not tracked.
        if (g_api->moby_hide(g_mod, slot, on ? 1 : 0) != OPENRAC_HOOK_OK) {
            return;
        }

        p.mobys_forced[slot] = on;
        // Not persistent: as it was when the scene ends.
        const bool restore = !e["persistent"].boolean();

        // Each moby is noted once, with how it was before the scene first touched it.
        if (!std::count(p.mobys_hidden.begin(), p.mobys_hidden.end(), slot)
            && !std::count(p.mobys_shown.begin(), p.mobys_shown.end(), slot) && restore) {
            // Hidden now but shown before: shown again at the end.
            if (on && !was_hidden) {
                p.mobys_hidden.push_back(slot);
            }

            // Shown now but hidden before: hidden again at the end.
            if (!on && was_hidden) {
                p.mobys_shown.push_back(slot);
            }
        } else if (!restore) {
            // A persistent hide or show stays at the end, so the slot is no longer put back.
            std::erase(p.mobys_hidden, slot);
            std::erase(p.mobys_shown, slot);
        }
    }
}

// Runs a "mission_flag" event: a byte of `level`'s mission state set, or cleared with a value of 0.
void event_mission_flag(const Value& e, int level) {
    std::uint8_t flags[OPENRAC_MISSION_STATE_SIZE] = {};
    const int byte = e["byte"].integer();

    // A byte outside the mission state names nothing.
    if (byte < 0 || byte >= OPENRAC_MISSION_STATE_SIZE) {
        return;
    }

    const int value = e["value"].integer(1);

    // The port clears the bytes marked 1 in the mask; any other value is written over the state
    // read.
    if (value == 0) {
        flags[byte] = 1;
        g_api->mission_state_clear(level, flags);
    } else {
        g_api->mission_state_read(level, flags);
        flags[byte] = static_cast<std::uint8_t>(value);
        g_api->mission_state_write(level, flags);
    }
}

// Runs a "haze" event: a haze patch kept for its length from the event's time.
void event_haze(Play& p, const Value& e) {
    Play::Haze h{};
    const V3 pos = vec(e["position"]);

    std::memcpy(h.patch.position, &pos, sizeof(float) * 3);
    h.patch.radius = static_cast<float>(e["radius"].number(4));
    h.patch.strength = static_cast<float>(e["strength"].number(0.1));
    h.until = e["t"].tick() + e["length"].tick(60);
    p.haze.push_back(h);
}

// Runs a "tie_hide" event: a tie hidden or shown by its index; a hide not persistent is undone at
// the scene's end.
void event_tie(Play& p, const Value& e) {
    // An older port cannot hide ties; air_check warned at the start.
    if (!OPENRAC_API_HAS(tie_hide)) {
        return;
    }

    const int tie = e["tie"].integer(-1);
    const bool on = e["on"].boolean(true);

    // A tie the port would not hide is not tracked.
    if (g_api->tie_hide(g_mod, tie, on ? 1 : 0) != OPENRAC_HOOK_OK) {
        return;
    }

    // Not persistent: shown again when the scene ends.
    std::erase(p.ties_hidden, tie);

    // Only a hide that does not last is undone at the end.
    if (on && !e["persistent"].boolean()) {
        p.ties_hidden.push_back(tie);
    }
}

// Runs event `e` of the playing cutscene: hides, kills or shows mobys, sets flags, travels, and the
// rest the cutscene format names.
void event_run(Play& p, const Value& e) {
    const std::string what = e["do"].string();
    const int level = e["level"].integer(g_level.number);

    // Moby events name a level moby by its spawn id.
    if (what == "moby_hide" || what == "moby_kill") {
        event_moby(p, e, what);
    } else if (what == "mission_flag") {
        // A mission flag: a byte of the level's mission state set, or cleared with a value of 0.
        event_mission_flag(e, level);
    } else if (what == "haze") {
        // A haze patch lasts its length from the event's time (60 ticks when none is given).
        event_haze(p, e);
    } else if (what == "fade") {
        // A fade is drawn from the events each tick, so here it is only checked.
        // Drawn from the events each tick (overlay_tick); without the port's overlay, not at all.
        if (!g_has_overlay) {
            warn_once(p, "a fade (needs the port's overlay)");
        }
    } else if (what == "tie_hide") {
        // A tie hidden or shown by its index in the level.
        event_tie(p, e);
    } else if (what == "air" || what == "slow") {
        // Read each tick (air_tick, stretch_at).
    } else if (what == "play") {
        // Another cutscene to play once this one ends.
        p.after = e["cutscene"].string();
    } else if (what == "travel") {
        // A travel to `level` once this one ends.
        p.travel = level;
    } else {
        // An event kind this player does not know is told once.
        warn_once(p, std::format("the event \"{}\"", what));
    }
}

// Runs the events due at tick `t` and hands the haze patches in force to the port.
void events_tick(Play& p, int t) {
    const auto& list = (*p.doc)["events"].items();

    // Each event runs once, the first tick at or after its time.
    for (std::size_t i = 0; i < list.size(); ++i) {
        // An event already run, or not due yet, is left.
        if (p.events_done[i] || t < list[i]["t"].tick()) {
            continue;
        }

        p.events_done[i] = 1;
        // A skip runs only what must last: persistent events, a next cutscene, a travel, and what
        // cannot be undone (a kill, a mission flag), so a skip leaves the world as watching does.
        const std::string what = list[i]["do"].string();

        // Under a skip only what lasts runs.
        if (p.skipped && !list[i]["persistent"].boolean() && what != "play" && what != "travel"
            && what != "moby_kill" && what != "mission_flag") {
            continue;
        }

        event_run(p, list[i]);
    }

    std::erase_if(p.haze, [t](const Play::Haze& h) { return t >= h.until; });
    std::vector<openrac_haze> patches;

    patches.reserve(p.haze.size());

    // The patches still in force go to the port each tick.
    for (const Play::Haze& h : p.haze) {
        patches.push_back(h.patch);
    }

    g_api->haze_set(
        g_mod, patches.empty() ? nullptr : patches.data(), static_cast<int>(patches.size())
    );
}

// --- Start and end

// Starts cutscene `c`, or the variant its flags pick (at most kMaxVariantHops deep): holds the
// hero, takes Start and the HUD, and makes the Play the ticks drive. `hops` counts the variants
// followed so far.
void start(Cutscene& c, int hops = 0);

// Starts the first variant of `c` whose condition holds and that names another cutscene, `hops`
// variants deep. False when none does, so `c` plays itself.
bool start_variant(Cutscene& c, int hops) {
    // A variant whose condition holds plays instead (not round in a loop).
    for (const Value& v : c.doc["variants"].items()) {
        // Past the hop limit, or with its flag not holding, a variant is passed over.
        if (hops >= kMaxVariantHops || !flag_holds(v["if"])) {
            continue;
        }

        // A variant that names this cutscene or none plays this one.
        if (Cutscene* other = g_level.find(v["play"].string()); other != nullptr && other != &c) {
            // The cutscene asked for counts as seen even when a variant plays.
            if (c.doc["trigger"]["once"].boolean(true)) {
                g_seen.add(seen_key(c));
            }

            start(*other, hops + 1);
            return true;
        }
    }

    return false;
}

// Applies the cutscene's options `opts` as it starts: the letterbox, holding the world, the
// music and the HUD, each told once when the port cannot.
void start_options(Play& p, const Value& opts) {
    // An older port cannot draw the letterbox: told once.
    if (opts["letterbox"].boolean(true) && !g_has_overlay) {
        warn_once(p, "the letterbox (needs the port's overlay)");
    }

    // Another mod has the moby gate, so the world runs: told once.
    if (opts["world"].string_or("run") == "hold" && !g_has_gate) {
        warn_once(p, "holding the world (another mod has the moby update gate)");
    }

    p.music = opts["music"].string_or("duck");

    // An older port cannot lower the music: told once, and the music is kept.
    if (p.music != "keep" && !OPENRAC_API_HAS(music_volume)) {
        warn_once(p, "lowering the game's music (the port cannot)");
        p.music = "keep";
    }

    // The HUD is hidden unless the file says not.
    if (opts["hide_hud"].boolean(true)) {
        // An older port cannot hide the HUD: told once.
        if (OPENRAC_API_HAS(hud_hide)) {
            p.hud_hidden = g_api->hud_hide(g_mod, 1) == OPENRAC_HOOK_OK;
        } else {
            warn_once(p, "hiding the HUD (the port cannot)");
        }
    }
}

void start(Cutscene& c, int hops) {
    // A variant whose condition holds plays instead (not round in a loop).
    if (start_variant(c, hops)) {
        return;
    }

    auto p = std::make_unique<Play>();

    p->scene = &c;
    p->doc = &c.doc;
    p->events_done.assign(c.doc["events"].size(), 0);
    p->sounds_done.assign(c.doc["sounds"].size(), 0);
    const Value& opts = c.doc["options"];

    start_options(*p, opts);

    // Off (the "play" setting, or the party host's): it ends at once, as a skip, so what it leaves
    // in the world still happens.
    if (!scenes_on()) {
        p->skipped = true;
    }

    // Held, the hero stands (his sequence 0) or plays the file's hero.seq; the grab's own animation
    // (-1) is the one of being caught, arms up, which looked like a fall.
    g_api->hero_grab(
        g_mod, std::clamp(static_cast<int>(c.doc["hero"]["seq"].integer(0)), 0, 255), 0
    );
    g_play = std::move(p);
    g_swallow_start = true;
    g_cutscene_on = true;
    log(OPENRAC_LOG_INFO, std::format("playing {}", c.name));
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
std::set<std::string> g_chain;  // the cutscenes played one after the other since the hero was free

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The first steps of finish(): stops the voices, clears the text, pictures and haze, and gives
// back the field of view, the air and the game's speed the cutscene set.
void finish_port(Play& p) {
    // Every voice of the cutscene stops.
    for (const Voice& v : p.voices) {
        g_api->sound_stop(g_mod, v.voice);
    }

    p.voices.clear();
    g_api->hud_text_set(g_mod, nullptr, 0);
    show_pictures({});
    g_api->haze_set(g_mod, nullptr, 0);

    // The game's field of view comes back only if the cutscene set one.
    if (p.last_fov > 0) {
        fov_set(p, 0);
    }

    // The scene air is cleared only if this player set it.
    if (p.air_set) {
        g_api->scene_air(g_mod, nullptr);
    }

    stretch_set(p, 1);
}

// Shows again the ties and mobys the cutscene hid, and hides again those it showed; only while
// their level is still there.
void finish_level(const Play& p) {
    // Ties hidden only for the scene are shown again.
    for (const int tie : p.ties_hidden) {
        g_api->tie_hide(g_mod, tie, 0);
    }

    // Mobys hidden only for the scene are shown again.
    for (const int slot : p.mobys_hidden) {
        g_api->moby_hide(g_mod, slot, 0);
    }

    // Mobys shown only for the scene are hidden again.
    for (const int slot : p.mobys_shown) {
        g_api->moby_hide(g_mod, slot, 1);
    }
}

// Lets the actors go and puts the hero back (shown, and where the cutscene's hero "end" leaves
// him); only while their level is still there.
void finish_actors(Play& p) {
    actors_end(p);

    // The hero comes back only if the cutscene hid him.
    if (p.hero_hidden) {
        g_api->moby_hide(g_mod, g_api->figure_slot(g_mod, -1), 0);
    }

    const Value& end = (*p.doc)["hero"]["end"];

    // A hero "end" puts him where the cutscene leaves him, on the ground.
    if (end.is_object()) {
        const V3 pos = vec(end["position"]);
        const float at[3] = {pos.x, pos.y, pos.z};

        g_api->hero_place(g_mod, at, static_cast<float>(end["yaw"].number()), OPENRAC_PLACE_GROUND);
    }
}

// Starts what comes after the cutscene `done` in its chain: the one it names `next`, else one
// whose "after" trigger names it; with none, the chain ends.
void chain_next(const std::string& done, const std::string& next) {
    // One that played in this chain already does not play again (a loop of "play" or "after").
    if (!next.empty()) {
        Cutscene* c = g_level.find(next);

        // The cutscene named next plays unless it already played in this chain.
        if (c != nullptr && g_chain.count(next) == 0) {
            start(*c);
            return;
        }

        // A cutscene that played in this chain already would loop: it is stopped with a
        // warning.
        if (c != nullptr) {
            log(OPENRAC_LOG_WARN,
                std::format(
                    "{}: \"play\" of {}, which played just before: a loop, stopped", done, next
                ));
        }
    }

    // Cutscenes that start after this one.
    for (Cutscene& c : g_level.scenes) {
        const Value& tr = c.doc["trigger"];

        // An "after" trigger on this cutscene, with its flag holding, not seen if once, not in this
        // chain.
        if (tr["kind"].string() == "after" && tr["cutscene"].string() == done
            && flag_holds(tr["flag"]) && !(tr["once"].boolean(true) && g_seen.has(seen_key(c)))
            && g_chain.count(c.name) == 0) {
            start(c);
            return;
        }
    }

    g_chain.clear();
}

// Gives the game back what the cutscene took: the camera, the hero, the HUD, the music and the
// world it held.
void release_game(const Play& p) {
    g_api->camera_set(g_mod, nullptr);
    g_api->hero_release(g_mod);

    // The HUD comes back only if this player hid it.
    if (p.hud_hidden) {
        g_api->hud_hide(g_mod, 0);
    }

    // The music comes back only if this player lowered it.
    if (p.music != "keep") {
        g_api->music_volume(g_mod, 1.0f);
    }

    g_holding = false;
    g_hold_free.clear();
}

// Ends the cutscene: what it leaves stays, the rest goes back. With `level_gone` the level it
// played in was reloaded or left, and its mobys with it: only the port's state is put back.
void finish(bool level_gone) {
    Play& p = *g_play;

    // A skip on a level still there runs the lasting events it has not reached.
    if (!level_gone && p.skipped) {
        // Everything still to come that lasts.
        std::fill(p.sounds_done.begin(), p.sounds_done.end(), 1);
        events_tick(p, p.scene->length);
    }

    finish_port(p);

    // Ties and mobys go back only while their level is still there.
    if (!level_gone) {
        finish_level(p);
    }

    release_game(p);

    // Actors and the hero go back only while their level is still there.
    if (!level_gone) {
        finish_actors(p);
    }

    const std::string done = p.scene->name;
    const std::string next = p.after;
    const int travel = p.travel;

    // Seen only once it ended or was skipped: a game closed in the middle plays it again.
    if (!level_gone && (*p.doc)["trigger"]["once"].boolean(true)) {
        g_seen.add(seen_key(*p.scene));
    }

    g_play.reset();
    g_cutscene_on = false;
    g_bars = 0;
    g_fade = 0;
    log(OPENRAC_LOG_INFO, std::format("{} ended", done));
    g_chain.insert(done);

    // A level that is gone ends the chain: nothing after this one plays there.
    if (level_gone) {
        g_chain.clear();
        return;
    }

    // A travel ends the chain and leaves the level.
    if (travel >= 0) {
        g_chain.clear();
        g_api->play_travel(g_mod, travel);
        return;
    }

    chain_next(done, next);
}

// The cutscene's first tick: the hero hidden if asked, the actors taken or made, and the world held
// when the file asks and the port gave the gate.
void first_tick(Play& p) {
    // The first tick: the hero hidden if asked, the actors taken or made.
    p.started = true;
    const std::string mode = (*p.doc)["hero"]["mode"].string_or("held");

    // "hidden" and "actor" take the hero out of the picture.
    if (mode == "hidden" || mode == "actor") {
        p.hero_hidden =
            g_api->moby_hide(g_mod, g_api->figure_slot(g_mod, -1), 1) == OPENRAC_HOOK_OK;
    }

    actors_begin(p);
    air_check(p);

    // Holding the world needs the moby update gate.
    if ((*p.doc)["options"]["world"].string_or("run") == "hold" && g_has_gate) {
        // Every moby but the actors, the hero and what the mods' figures are holds still.
        g_hold_free.clear();
        g_hold_free.insert(g_api->figure_slot(g_mod, -1));

        // Each actor with a moby keeps moving.
        for (const ActorRun& a : p.actors) {
            // An actor with no moby has nothing to free.
            if (a.moby_slot() >= 0) {
                g_hold_free.insert(a.moby_slot());
            }
        }

        g_holding = true;
    }
}

// One tick of the ease back to the game's camera after the cutscene's last tick; the cutscene
// ends once the ease is over, so `p` is gone after the last one.
void ease_out_tick(Play& p) {
    // Back to the game's camera, then the end.
    openrac_camera game{};

    game.size = sizeof(game);
    const float u = float(p.ease_out) / float(kCameraEaseOut);
    const float s = u * u * (3 - 2 * u);

    // The game's camera, when the port gives it, is where the ease ends.
    if (p.has_camera && g_api->camera_view(&game) == OPENRAC_HOOK_OK) {
        const V3 eye = lerp(p.last_camera.eye, V3{game.eye[0], game.eye[1], game.eye[2]}, s);

        const V3 f =
            lerp(p.last_camera.forward, V3{game.forward[0], game.forward[1], game.forward[2]}, s);
        const openrac_camera cam =
            make_camera(eye, normal(f, p.last_camera.forward), p.last_camera.roll * (1 - s));
        g_api->camera_set(g_mod, &cam);

        // A field of view the cutscene set eases back to the game's too.
        if (p.last_fov > 0) {
            const float from = fov_at((*p.doc)["camera"]["keys"], p.scene->length);

            fov_set(p, from + (kGameFov - from) * s);
        }
    }

    overlay_tick(p, p.scene->length, 1 - s);
    music_set(p, p.scene->length, 1 - s);
    air_tick(p, p.scene->length, 1 - s);
    stretch_set(p, 1 + (stretch_at((*p.doc)["events"], p.scene->length) - 1) * (1 - s));

    // The ease is over: the cutscene ends.
    if (++p.ease_out > kCameraEaseOut) {
        finish(false);
    }
}

// Tick `t` of the cutscene: its actors (carriers before riders), camera, music, subtitles, sounds,
// events, overlay, air and speed.
void scene_tick(Play& p, int t) {
    // Carriers first, so a rider goes where its carrier is this tick.
    for (ActorRun& a : p.actors) {
        // Riders move in the second pass.
        if (!(*a.def)["ride"].is_array()) {
            actor_tick(p, a, t);
        }
    }

    // Then each rider, after its carrier.
    for (ActorRun& a : p.actors) {
        // Carriers already moved in the first pass.
        if ((*a.def)["ride"].is_array()) {
            actor_tick(p, a, t);
        }
    }

    CameraPose pose;

    // A cutscene with camera keys drives the camera this tick.
    if (camera_at(p, t, pose)) {
        const openrac_camera cam = make_camera(pose.eye, pose.forward, pose.roll);

        g_api->camera_set(g_mod, &cam);
        p.last_camera = pose;
        p.has_camera = true;
        fov_set(p, fov_at((*p.doc)["camera"]["keys"], t));
    }

    music_set(p, t, 1);
    subtitles_tick(p, t);
    sounds_tick(p, t);
    events_tick(p, t);
    overlay_tick(p, t, 1);
    air_tick(p, t, 1);
    stretch_set(p, stretch_at((*p.doc)["events"], t));
}

// Hides or shows each moby the scene's events set, when the class's code changed it.
void force_mobys(const Play& p) {
    // What the scene's events set wins over the class's code while the scene plays.
    for (const auto& [slot, hidden] : p.mobys_forced) {
        const openrac_moby* m = moby_at(slot);

        // Set only when the moby's state is not the forced one.
        if (m != nullptr && ((m->flags & OPENRAC_MOBY_HIDDEN) != 0) != hidden) {
            g_api->moby_hide(g_mod, slot, hidden ? 1 : 0);
        }
    }
}

// Runs one tick of the cutscene playing: its first tick's setup, its actors, camera, sounds and
// events, then the ease back to the game's camera and the end.
void play_tick() {
    Play& p = *g_play;

    read_mobys();

    force_mobys(p);

    // The first tick takes the actors and the hero.
    if (!p.started) {
        first_tick(p);
    }

    // After the last tick the camera eases back to the game's over kCameraEaseOut ticks.
    if (p.ease_out >= 0) {
        ease_out_tick(p);
        return;
    }

    const bool skippable = (*p.doc)["options"]["skippable"].boolean(true);

    // Start skips a skippable cutscene.
    if (skippable && (g_pressed & OPENRAC_PAD_START)) {
        p.skipped = true;
    }

    // A skip ends the cutscene now.
    if (p.skipped) {
        finish(false);
        return;
    }

    const int t = p.t;

    scene_tick(p, t);

    // A travel event ends the cutscene now.
    if (p.travel >= 0) {
        finish(false);
        return;
    }

    // Past the last tick the subtitles go, and the camera eases back or the cutscene ends.
    if (++p.t > p.scene->length) {
        g_api->hud_text_set(g_mod, nullptr, 0);
        show_pictures({});

        // A cutscene that drove the camera eases it back unless its camera's "end" says not.
        if (p.has_camera && (*p.doc)["camera"]["end"].string_or("ease") == "ease") {
            g_api->hero_release(g_mod);
            p.ease_out = 0;
        } else {
            finish(false);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Triggers

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the cutscene player's free functions carry no state pointer (11.4)
bool g_port_steady = false;  // the port has said the hero stands steady

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The game would start a scene of its own now: the player in control, on foot, alive; on a port
// that says when he stands steady (not hurt, not on a ride, a lift or in water), once he does.
bool can_start(const openrac_play_status& s, const openrac_pose& hero) {
    // Once the port has said the hero is steady, it is asked for from then on.
    if (hero.flags & OPENRAC_POSE_STEADY) {
        g_port_steady = true;
    }

    return s.phase == OPENRAC_PLAY_PLAYING && g_api->scene_playing(nullptr) < 0 && hero.health > 0
           && !(hero.flags & OPENRAC_POSE_AIRBORNE)
           && (!g_port_steady || (hero.flags & OPENRAC_POSE_STEADY));
}

// What the trigger checks of one tick share: the hero, and what the talks found.
struct TriggerTick {
    bool has_hero = false;    // The port gave the hero's pose.
    V3 at{};                  // Where the hero stands.
    bool ready = false;       // A cutscene may start now.
    bool talk_ready = false;  // A talk is in reach, so Circle is the player's.
    bool mobys_read = false;  // The level's mobys were read this tick.
};

// True when the talk trigger `tr` fires this tick: Circle pressed while the hero is in reach of its
// moby. Notes in `k` that a talk is in reach.
bool talk_now(const Value& tr, TriggerTick& k) {
    bool now = false;

    const int slot = spawn_slot(tr["spawn_id"].integer(-1));

    // The level's mobys are read once a tick, and only when a talk needs them.
    if (!k.mobys_read) {
        read_mobys(), k.mobys_read = true;
    }

    // A moby not there, or no hero, gives no talk.
    if (const openrac_moby* m = moby_at(slot); m && k.has_hero) {
        const V3 mp{m->position[0], m->position[1], m->position[2]};

        // Circle is the player's only within the talk's radius (4 units when none is
        // given).
        if (length(mp - k.at) <= tr["radius"].number(4)) {
            k.talk_ready = k.ready;
            now = g_talk_pressed;
        }
    }

    return now;
}

// True when the trigger `tr` of kind `kind` of cutscene `c` fires this tick, on its own edge.
bool trigger_now(Cutscene& c, const Value& tr, const std::string& kind, TriggerTick& k) {
    bool now = false;

    // Each trigger kind fires on its own edge.
    if (kind == "level_start") {
        now = !g_level.started;
    } else if (kind == "volume") {
        // A volume fires when the hero steps into it.
        const bool in = k.has_hero && inside(tr, k.at);

        now = in && !c.inside;
        c.inside = in;
    } else if (kind == "talk") {
        // A talk fires on Circle while the hero is in reach of the moby.
        now = talk_now(tr, k);
    } else if (kind == "pickup") {
        // A pickup fires when its moby goes from the level.
        const bool here = spawn_slot(tr["spawn_id"].integer(-1)) >= 0;

        now = c.present && !here;
        c.present = here;
    } else if (kind == "flag") {
        // A flag fires when it starts to hold.
        const bool holds = flag_holds(tr["flag"]);

        now = holds && !c.flag_was;
        c.flag_was = holds;
    }

    return now;
}

// Each trigger's start is kept until it can play: two at once play one after the other, and one
// that fires while the hero is busy (in the air, hurt, a scene of the game's) plays once he is
// free.
void triggers_tick(const openrac_play_status& s) {
    openrac_pose hero;
    TriggerTick k;

    k.has_hero = hero_pose(hero);
    k.at = k.has_hero ? V3{hero.position[0], hero.position[1], hero.position[2]} : V3{};
    k.ready = k.has_hero && can_start(s, hero);

    // Each cutscene's trigger is checked once a tick.
    for (Cutscene& c : g_level.scenes) {
        const Value& tr = c.doc["trigger"];
        const std::string kind = tr["kind"].string();

        // A once-only cutscene seen in this save does not start again.
        if (tr["once"].boolean(true) && g_seen.has(seen_key(c))) {
            c.pending = false;
            continue;
        }

        const bool now = trigger_now(c, tr, kind, k);

        // A start counts when its flag holds; a flag trigger already checked its own.
        if (now && (kind == "flag" || flag_holds(tr["flag"]))) {
            c.pending = true;
        }
    }

    g_talk_ready = k.talk_ready;
    g_talk_pressed = false;
    g_level.started = true;

    // No start while the hero is busy: the pending ones wait.
    if (!k.ready) {
        return;
    }

    // One pending cutscene starts per tick, the first in file order.
    for (Cutscene& c : g_level.scenes) {
        // The first pending one wins; the rest wait for its end.
        if (c.pending) {
            c.pending = false;
            start(c);
            return;
        }
    }
}

// ---------------------------------------------------------------------------------------------

// Runs once a frame on the game thread: follows level loads, plays the cutscene in progress, or
// checks the triggers.
void frame() {
    openrac_play_status s{};

    s.size = sizeof(s);

    // No play status from the port: nothing to follow this frame.
    if (g_api->play_status(&s) != OPENRAC_HOOK_OK) {
        return;
    }

    // A new load, or a new level, resets the triggers.
    if (s.loads != g_level.loads || s.level != g_level.number) {
        // A cutscene playing when its level goes ends with it.
        if (g_play) {
            finish(true);  // everything of it went with the level
        }

        g_level.loads = s.loads;

        // A new level reads its cutscenes; a reload of the same one starts its triggers again.
        if (s.level != g_level.number) {
            load_level(s.level);
        } else {
            g_level.started = false;
        }

        // Each trigger starts from the level's state now, so what was already true fires nothing.
        for (Cutscene& c : g_level.scenes) {
            c.inside = false;
            c.pending = false;
            c.present = spawn_slot(c.doc["trigger"]["spawn_id"].integer(-1)) >= 0;
            c.flag_was = flag_holds(c.doc["trigger"]["flag"]);
        }

        char code[8] = "en";

        g_api->game_language(code, sizeof(code));
        g_language = code;
    }

    // A cutscene in progress takes the frame; otherwise the triggers are checked.
    if (g_play) {
        // A menu over the cutscene pauses it, and silences its voices until it goes.
        if (s.phase == OPENRAC_PLAY_PLAYING) {
            play_tick();
        } else if (!g_play->muted) {
            // The first frame under a menu silences its voices.
            // Each voice goes silent; sounds_tick sets them back once the menu goes.
            for (const Voice& v : g_play->voices) {
                g_api->sound_set(g_mod, v.voice, 0.0f, 1.0f);
            }

            g_play->muted = true;
        }
    } else if (!g_level.scenes.empty()) {
        // Triggers are checked only on a level with cutscenes.
        triggers_tick(s);
    }

    g_pressed = 0;
}

// The moby update gate: returns 1 to skip `slot`'s update while the world is held and the moby is
// not one the cutscene moves. Called by the port on the game thread before each moby's update.
int moby_gate(void*, int slot, int phase) {
    return phase == OPENRAC_MOBY_BEFORE && g_holding && g_hold_free.count(slot) == 0 ? 1 : 0;
}

// Starts the cutscene player for `mod`: checks the port is new enough and hooks the frame, the pad,
// the overlay, the moby gate and the party's rules. Throws openrac::Error on an older port.
void load(openrac::Mod& mod) {
    g_api = &mod.api();
    g_mod = mod.handle();

    // A port before minor version 35 of the API lacks pack_folder and game_language, which it
    // needs.
    if (g_api->api_minor < 35 || g_api->size < offsetof(openrac_api, game_language) + sizeof(void*)
        || g_api->pack_folder == nullptr || g_api->game_language == nullptr) {
        throw openrac::Error(
            "this player needs a newer OpenRAC (one with pack_folder and game_language)"
        );
    }

    g_subtitles = mod.setting<bool>("subtitles");
    g_play_scenes = mod.setting<bool>("play");

    // "play" is the host's in a party: published as this game's rules, taken from the host's.
    if (OPENRAC_API_HAS(party_rules_publish) && OPENRAC_API_HAS(on_party_rules)) {
        const std::uint8_t rule = g_play_scenes ? 1 : 0;

        g_api->party_rules_publish(
            g_mod, &rule, 1, g_play_scenes ? "Cutscenes on" : "Cutscenes off"
        );
        g_api->on_party_rules(
            g_mod,
            // Called by the port when the host's rules arrive; g_host_play is atomic for any
            // thread.
            [](void*, const void* data, std::uint32_t size) {
                g_host_play =
                    data != nullptr && size >= 1 ? *static_cast<const std::uint8_t*>(data) : -1;
            },
            nullptr
        );
    }

    g_has_overlay = mod.on_overlay(draw_overlay);
    // The gate holds the world (options.world "hold"); it lets every update run otherwise.
    g_has_gate = g_api->on_moby_update(g_mod, moby_gate, nullptr) == OPENRAC_HOOK_OK;
    mod.on_frame(frame);
    mod.on_pad(on_pad);
}

}  // namespace

namespace editor_runtime {
// Starts the cutscene player; editor_runtime.cpp calls it at the mod's load.
void cutscenes_load(openrac::Mod& mod) {
    load(mod);
}
}  // namespace editor_runtime
