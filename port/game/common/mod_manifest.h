// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native mods' files, read and checked (docs/port/MODS.md, sections 3 and 5): a mod's manifest
// (openrac-mod.json, format 2), the launcher's list (plugins.json) and the checks that decide which
// mods the port opens, in which order. Nothing here opens a library or touches the game: mods.cpp
// does that, and tests/mod_manifest_test.cpp holds these rules to the design. The launcher applies
// the same rules (launcher/core/src/plugins.rs).

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/json.h"

namespace openrac::mods {

// MAJOR.MINOR.PATCH with an optional -suffix; a version with a suffix comes before the same
// without.
struct Version {
    // The three numbers, in the order they are written.
    int major = 0;
    int minor = 0;
    int patch = 0;
    // The text after the dash, without it; empty for none.
    std::string suffix;
};

// Reads "MAJOR.MINOR.PATCH" or "MAJOR.MINOR.PATCH-suffix"; empty when `text` is not one.
std::optional<Version> parse_version(std::string_view text);
// Orders two versions: below 0 when `a` comes first, 0 when equal, above 0 when `b` does.
int compare(const Version& a, const Version& b);

// The type of a mod's setting, as the manifest's "type" names it.
//
// Keybind (interface 1.2): up to `binds` names of openrac/keys.h, "KeyW,ArrowUp", kept as a string.
enum class SettingType {
    Bool,
    Int,
    Float,
    Choice,
    String,
    Keybind
};

// A setting's value, of its declaration's type.
struct SettingValue {
    // The declaration's type, which says which field below holds the value.
    SettingType type = SettingType::Bool;
    // The value of a bool, an int and a float.
    bool b = false;
    std::int64_t i = 0;
    double f = 0.0;
    std::string s;  // a choice's value or a string
};

// One setting a mod's manifest declares (its "settings"), with its limits and how it is shown.
struct Setting {
    // The id the mod reads it by.
    std::string key;
    // The name shown to the player.
    std::string name;
    // What kind of value it holds.
    SettingType type = SettingType::Bool;
    SettingValue fallback;  // the manifest's "default"
    // A number's limits, each optional.
    std::optional<double> min, max;
    std::vector<std::string> choices;       // the values of a choice
    std::size_t max_length = 0;             // a string's (0: no limit)
    int binds = 2;                          // a keybind's most binds
    std::vector<std::string> choice_names;  // the names of a choice's values, in their order
    int party = 0;                          // "multiplayer": an OPENRAC_PARTY_SETTING_* value
    // "games": the games it is for, of the manifest's (MODS.md, section 3); empty: every one. In
    // another game it is its default, and the launcher does not show it.
    std::vector<std::string> games;
    std::string description;  // the line under its name (optional)
    // "section": the heading it is shown under, in the launcher and the port's menu alike; a
    // section's settings together, the sections in the order each first appears. Empty: none.
    std::string section;
    // "step": how far a number moves a notch (optional; the port's menu picks one without it).
    std::optional<double> step;
    // "group": a keybind's group; two keybinds of one group may not share an input (the menus
    // warn).
    std::string group;
};

// "presets" (interface 1.2): buttons that set several settings at once (sdk/docs/settings.md).
struct Preset {
    // Its id, and the name on its button.
    std::string id, name;
    std::vector<std::pair<std::string, SettingValue>> values;  // by key
};

// Whether a setting is for this game (its "games" empty or naming it).
bool setting_for_game(const Setting& s, std::string_view game);

// The presets, as the launcher has them (launcher/src/lib/presets.ts): they cover every keybind and
// each setting one of them names; a preset gives those it names its value and the others it covers
// their defaults. `preset` null is the defaults (the Default button).
// Returns whether the presets cover `s`.
bool preset_covers(const Setting& s, const std::vector<Preset>& presets);
// Returns the value `preset` gives `s`, or its default; the reference lives as long as both.
const SettingValue& preset_value(const Setting& s, const Preset* preset);

// Whether two values of a setting are the same (a keybind's by its binds, in order).
bool same_value(const Setting& s, const SettingValue& a, const SettingValue& b);

// A value as JSON, as a mod's setting_set_* and the port's menu take it: true, 3, 0.5, "KeyW".
std::string setting_literal(const Setting& s, const SettingValue& v);

// A value of the setting's type from JSON, within its limits, as the list's are checked (a
// keybind's names normalized): false when it is not one.
bool setting_value(const Setting& s, const json::Value& v, SettingValue& out);

// A keybind's text as names of openrac/keys.h, split at commas or spaces: false when one is no
// name, one is there twice or there are more than `most`; else `normalized` is them comma-joined.
bool parse_binds(std::string_view text, int most, std::string& normalized);

// A mod another mod needs (the manifest's "requires"), with the version it accepts.
struct Requirement {
    // The needed mod's id.
    std::string id;
    std::string op;  // "", ">=" or "="
    // The version `op` compares with; unused when `op` is empty.
    Version version;
};

// A mod that cannot be on with this one (the manifest's "conflicts").
struct Conflict {
    // The other mod's id.
    std::string id;
    // Why, as the refusal shows it; may be empty.
    std::string reason;
};

// A mod's manifest (openrac-mod.json), as parse_manifest reads it. Its fields are those of MODS.md
// section 3.
struct Manifest {
    // The manifest's "format"; parse_manifest takes 2 only.
    int format = 0;
    // The manifest's strings by name; `version_text` is "version" as written.
    std::string id, name, version_text, author, description, license, homepage;
    // "version", read.
    Version version;
    // True when the manifest gives "api", the interface's MAJOR.MINOR it was built for.
    bool has_api = false;
    int api_major = 0, api_minor = 0;
    std::map<std::string, std::vector<std::string>> games;  // game -> its versions (discs)
    std::map<std::string, std::string> plugin;              // platform -> path inside the mod
    bool script = false;               // "type": "script" (MODS.md, section 11)
    std::vector<std::string> scripts;  // a script mod's .luau files, run in order
    // "assets": a folder inside the mod (MODS.md, section 3): its level_NN folders are searched
    // before the extracted levels' files, and their classes.json adds render classes.
    std::string assets;
    // "touch" (interface 1.13): a JSON file inside the mod with the on-screen pad's sets of actions
    // ("contexts") and the icons they use ("icons": name -> an .svg inside the mod).
    std::string touch;
    // "hooks": the hook points the mod takes (MODS.md, section 3).
    std::vector<std::string> hooks;
    // "reads_games" (interface 1.33): the games whose data folders the mod reads
    // (openrac_api.game_data_dir). The running game is always read without declaring it.
    std::vector<std::string> reads_games;
    // "settings" and "presets", in the manifest's order.
    std::vector<Setting> settings;
    std::vector<Preset> presets;
    std::vector<Requirement> requirements;  // the manifest's "requires"
    // "conflicts".
    std::vector<Conflict> conflicts;
    // "load_after" and "load_before": ids of mods this one prefers to load after or before.
    std::vector<std::string> load_after, load_before;
    // "vulkan_device": true (interface 1.4): the mod makes the Vulkan device with the port
    // (openrac_api.setup_vulkan), so the mods load before the window opens. Ignored on a script
    // mod or one of an older interface.
    bool vulkan_device = false;
    bool vulkan_queue = false;  // Native Vulkan access requires game-thread rendering (1.20).
    // "multiplayer" (interface 1.14): an OPENRAC_PARTY_MOD_* value, gameplay when it says nothing.
    int party = 0;
};

// A manifest's text checked by the rules of MODS.md section 3. False, and why, when one is broken.
bool parse_manifest(std::string_view text, Manifest& out, std::string& error);

// Returns whether `id` is a valid mod id (MODS.md, section 3).
bool valid_id(std::string_view id);

// A game's id as the launcher names it (games/<game>/game.json: "rac1"): letters, digits and
// dashes, at most 32 (interface 1.33, the manifest's "reads_games" and openrac_api.game_data_dir).
bool valid_game_id(std::string_view game);

// A path inside a mod to one of its .luau files: relative, with /, no empty, "." or ".." part.
bool script_path(std::string_view path);

// A path inside a mod to a folder: relative, with /, no empty, "." or ".." part.
bool folder_path(std::string_view path);

// One mod of the launcher's list, in its order. `settings` keeps the values as written (JSON
// values of the object), checked against the manifest by resolve_settings.
struct ListEntry {
    // The mod's id, and whether the player has it on.
    std::string id;
    bool enabled = true;
    std::map<std::string, json::Value> settings;  // key -> its value as written
};

// Reads the launcher's list (plugins.json) into `out`, in its order. False, and why, when it is
// broken.
bool parse_list(std::string_view text, std::vector<ListEntry>& out, std::string& error);

// The values a mod gets: each declared setting's from the list where it is of the right type and
// in range, its default otherwise (a line in `notes` says so). With `game`, a setting that is not
// for that game ("games") is its default, whatever the list says.
std::map<std::string, SettingValue> resolve_settings(
    const Manifest& manifest,
    const std::map<std::string, json::Value>& written,
    std::vector<std::string>& notes,
    std::string_view game = {}
);

// This build's platform key: "macos-arm64", "linux-x86_64", "windows-x86_64", "android-arm64", ...
const char* platform_key();

// What the port is, for the checks.
struct Target {
    std::string game;      // "rac1"
    std::string version;   // "pal"
    std::string platform;  // platform_key()
    // The interface version the port gives mods.
    int api_major = 0;
    int api_minor = 0;
    // True when this game has a script binding, so script mods can run.
    bool scripts = false;  // a script binding for this game (script mods can run)
};

// A mod the list has on, with its manifest (or why it could not be read).
struct Candidate {
    // The list's entry for it.
    ListEntry entry;
    // True when its manifest was read; else `manifest_error` says why not.
    bool has_manifest = false;
    Manifest manifest;
    std::string manifest_error;
};

// The answer for one candidate: open it, or refused and why.
struct Decision {
    // The mod's id, whether to open it, and why not when it is refused.
    std::string id;
    bool load = false;
    std::string reason;
    std::vector<std::string> warnings;  // load hints not met, hooks shared
};

// The checks of MODS.md section 5, step 2, in the list's order: the manifest, the game and the
// disc, the interface's version, a library for this platform (`has_file` says whether the mod's
// path exists), the dependencies (on, loading, earlier in the list, of a version that satisfies)
// and the conflicts (with any mod on that loads, either side's list).
std::vector<Decision> plan(
    const std::vector<Candidate>& enabled,
    const Target& target,
    const std::function<bool(const std::string& id, const std::string& path)>& has_file
);

}  // namespace openrac::mods
