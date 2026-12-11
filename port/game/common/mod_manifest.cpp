// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native mods' manifests and the launcher's list, read and checked (mod_manifest.h).

#include "mod_manifest.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <set>

#include "openrac/keys.h"

namespace openrac::mods {

namespace {

// Returns whether `v` is JSON true or false.
bool is_bool(const json::Value& v) {
    return v.type() == json::Value::Type::Bool;
}

// Returns whether `v` is a whole number a double holds exactly: below 9e15, under 2^53.
bool is_integer(const json::Value& v) {
    return v.is_number() && std::isfinite(v.number()) && std::floor(v.number()) == v.number()
           && std::fabs(v.number()) < 9.0e15;
}

// Reads `s`, plain decimal digits with no sign and no leading zero, into `out`; false when it is
// not one.
bool digits(std::string_view s, int& out) {
    // Nine digits always fit an int; a leading zero is refused, as in semantic versioning.
    if (s.empty() || s.size() > 9 || (s.size() > 1 && s[0] == '0')) {
        return false;
    }

    int v = 0;

    // Each character adds one decimal digit to the value.
    for (const char c : s) {
        // A sign, a space or a letter makes the text no number.
        if (c < '0' || c > '9') {
            return false;
        }

        v = v * 10 + (c - '0');
    }

    out = v;

    return true;
}

// A string member, required or not.
bool text(
    const json::Value& o, std::string_view key, bool required, std::string& out, std::string& error
) {
    const json::Value& v = o[key];

    // An optional member that is missing leaves `out` as it was.
    if (v.is_null() && !required) {
        return true;
    }

    // A required member may not be empty either.
    if (!v.is_string() || (required && v.string().empty())) {
        error = std::format("\"{}\" must be a{} string", key, required ? " non-empty" : "");
        return false;
    }

    out = v.string();

    return true;
}

// Appends the strings of list `v` (the member named `what`) to `out`. False, and why, when it is
// not a list of non-empty strings; a missing list adds nothing.
bool id_list(
    const json::Value& v, std::string_view what, std::vector<std::string>& out, std::string& error
) {
    // A manifest may leave the list out.
    if (v.is_null()) {
        return true;
    }

    // One name on its own, not in a list, is refused too.
    if (!v.is_array()) {
        error = std::format("\"{}\" must be a list", what);
        return false;
    }

    // The first bad item refuses the whole list.
    for (const json::Value& item : v.items()) {
        // An id is a non-empty string.
        if (!item.is_string() || item.string().empty()) {
            error = std::format("\"{}\" must hold names", what);
            return false;
        }

        out.push_back(item.string());
    }

    return true;
}

// Returns a type's name as the manifest's "type" writes it, for error messages.
const char* type_name(SettingType t) {
    // Every enumerator has a case; the "?" below is only for a value outside the enum.
    switch (t) {
        case SettingType::Bool:
            return "bool";
        case SettingType::Int:
            return "int";
        case SettingType::Float:
            return "float";
        case SettingType::Choice:
            return "choice";
        case SettingType::String:
            return "string";
        case SettingType::Keybind:
            return "keybind";
    }

    return "?";
}

// A value of a setting's type from JSON, within its limits; false when it is not one.
bool value_of(const Setting& s, const json::Value& v, SettingValue& out) {
    out = SettingValue{};
    out.type = s.type;

    // Each type has its own test of the JSON value and its own field in `out`.
    switch (s.type) {
        case SettingType::Bool:
            // Only JSON true and false; 0 and 1 are not bools.
            if (!is_bool(v)) {
                return false;
            }

            out.b = v.boolean();
            return true;
        case SettingType::Int:
            // A whole number within the limits; a fraction is refused, not rounded.
            if (!is_integer(v) || (s.min && v.number() < *s.min)
                || (s.max && v.number() > *s.max)) {
                return false;
            }

            out.i = static_cast<std::int64_t>(v.number());
            return true;
        case SettingType::Float:
            // A finite number within the limits.
            if (!v.is_number() || !std::isfinite(v.number()) || (s.min && v.number() < *s.min)
                || (s.max && v.number() > *s.max)) {
                return false;
            }

            out.f = v.number();
            return true;
        case SettingType::Choice:
            // One of the declared choices' values, matched exactly.
            if (!v.is_string()
                || std::find(s.choices.begin(), s.choices.end(), v.string()) == s.choices.end()) {
                return false;
            }

            out.s = v.string();
            return true;
        case SettingType::String:
            // A string within the setting's length limit, when it has one.
            if (!v.is_string() || (s.max_length != 0 && v.string().size() > s.max_length)) {
                return false;
            }

            out.s = v.string();
            return true;
        // A keybind's names are checked and normalized by parse_binds.
        case SettingType::Keybind:
            return v.is_string() && parse_binds(v.string(), s.binds, out.s);
    }

    return false;
}

// Reads a setting's key, name, description, section, step and group into `s`. False, and why,
// when `v` is not an object or one of them is broken.
bool parse_setting_names(const json::Value& v, Setting& s, std::string& error) {
    // A setting must be an object of named members.
    if (!v.is_object()) {
        error = "each setting must be an object";
        return false;
    }

    // The key and name are required; the description and section may be left out.
    if (!text(v, "key", true, s.key, error) || !text(v, "name", true, s.name, error)
        || !text(v, "description", false, s.description, error)
        || !text(v, "section", false, s.section, error)) {
        return false;
    }

    // Only looks: read where they are as the launcher has them, else left out.
    if (const json::Value& step = v["step"];
        step.is_number() && std::isfinite(step.number()) && step.number() > 0.0) {
        s.step = step.number();
    }

    // A group that is not a string is left out, as a bad "step" is.
    if (const json::Value& group = v["group"]; group.is_string()) {
        s.group = group.string();
    }

    // A key holds only a-z, 0-9 and _ (MODS.md, section 3).
    for (const char c : s.key) {
        // The first character outside that set refuses the manifest.
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            error = std::format("setting key \"{}\" may hold only a-z, 0-9 and _", s.key);
            return false;
        }
    }

    return true;
}

// Reads a setting's "multiplayer" and "games" into `s`. False, and why, when one is broken.
bool parse_setting_party(const json::Value& v, Setting& s, std::string& error) {
    // Interface 1.11: own (each player's) or host (the host's rules bring it); else the party's.
    if (const json::Value& party = v["multiplayer"]; !party.is_null()) {
        const std::string word = party.is_string() ? party.string() : "";

        // Shared is the default, written by leaving "multiplayer" out.
        if (word != "own" && word != "host") {
            error = std::format("setting \"{}\": \"multiplayer\" must be own or host", s.key);
            return false;
        }

        // 1 and 2 are OPENRAC_PARTY_SETTING_OWN and OPENRAC_PARTY_SETTING_HOST (openrac_mod.h).
        s.party = word == "own" ? 1 : 2;
    }

    // A setting for only some of the mod's games names them; left out, it is for all.
    if (const json::Value& games = v["games"]; !games.is_null()) {
        // An empty list would make the setting for no game at all.
        if (!id_list(games, "games", s.games, error) || s.games.empty()) {
            error = std::format(
                "setting \"{}\": \"games\" must list one or more of the mod's games", s.key
            );
            return false;
        }
    }

    return true;
}

// Reads a setting's "type" into `type` and `s.type`, and makes a key or a player name the
// player's own. False, and why, when the type is missing or unknown.
bool parse_setting_type(const json::Value& v, Setting& s, std::string& type, std::string& error) {
    // The type decides how "default", "min" and the rest are read, so it is required.
    if (!text(v, "type", true, type, error)) {
        return false;
    }

    // A key is its player's, and so is its name: never the party's to agree on. The launcher's mod
    // codes leave the same ones out (launcher/core/src/plugins.rs, shared_setting), so a code can
    // always make two games match.
    if (v["multiplayer"].is_null()
        && (type == "keybind" || (type == "string" && v["default"].string() == "${player_name}"))) {
        s.party = 1;
    }

    // The manifest's type words, as type_name writes them back.
    if (type == "bool") {
        s.type = SettingType::Bool;
    } else if (type == "int") {
        s.type = SettingType::Int;
    } else if (type == "float") {
        s.type = SettingType::Float;
    } else if (type == "choice") {
        s.type = SettingType::Choice;
    } else if (type == "string") {
        s.type = SettingType::String;
    } else if (type == "keybind") {
        s.type = SettingType::Keybind;
    } else {
        // Any other word is a type this OpenRAC does not know.
        error = std::format("setting \"{}\": unknown type \"{}\"", s.key, type);
        return false;
    }

    return true;
}

// Reads a number setting's "min" and "max" into `s`. False, and why, when one is broken or they
// are the wrong way round.
bool parse_setting_limits(const json::Value& v, Setting& s, std::string& error) {
    // Limits are for numbers only, and each is optional.
    for (std::string_view bound : {"min", "max"}) {
        const json::Value& b = v[bound];

        // A missing limit leaves that side open.
        if (b.is_null()) {
            continue;
        }

        // A limit on a bool, a string, a choice or a keybind has no meaning.
        if (!b.is_number() || (s.type != SettingType::Int && s.type != SettingType::Float)) {
            error = std::format("setting \"{}\": \"{}\" is for a number", s.key, bound);
            return false;
        }

        // The loop's word picks which limit this is.
        (bound == "min" ? s.min : s.max) = b.number();
    }

    // Limits the wrong way round leave no value that passes.
    if (s.min && s.max && *s.min > *s.max) {
        error = std::format("setting \"{}\": min is above max", s.key);
        return false;
    }

    return true;
}

// Reads a choice setting's "choices" into `s`. False, and why, when they are broken; a setting
// of another type reads none.
bool parse_setting_choices(const json::Value& v, Setting& s, std::string& error) {
    // Only a choice lists values.
    if (s.type != SettingType::Choice) {
        return true;
    }

    const json::Value& choices = v["choices"];

    // One value alone is no choice to make.
    if (!choices.is_array() || choices.items().size() < 2) {
        error = std::format("setting \"{}\": a choice needs two or more \"choices\"", s.key);
        return false;
    }

    // Each choice is {"value", "name"}.
    for (const json::Value& c : choices.items()) {
        // A choice without a value or a name cannot be stored or shown.
        if (!c.is_object() || !c["value"].is_string() || !c["name"].is_string()) {
            error = std::format("setting \"{}\": each choice is {{\"value\", \"name\"}}", s.key);
            return false;
        }

        s.choices.push_back(c["value"].string());
        // The check above makes the name a string, so the value never stands in for it here.
        s.choice_names.push_back(c["name"].is_string() ? c["name"].string() : c["value"].string());
    }

    return true;
}

// Reads a string's "max_length" and a keybind's "binds" into `s`. False, and why, when one is
// broken or given for another type.
bool parse_setting_caps(const json::Value& v, Setting& s, std::string& error) {
    // A string may cap its length; other types may not give one.
    if (const json::Value& m = v["max_length"]; !m.is_null()) {
        // The length is a count: whole and not negative.
        if (!is_integer(m) || m.number() < 0 || s.type != SettingType::String) {
            error = std::format("setting \"{}\": \"max_length\" is a count, for a string", s.key);
            return false;
        }

        // is_integer keeps it below 9e15, so it fits a size_t.
        s.max_length = static_cast<std::size_t>(m.number());
    }

    // A keybind may say how many binds it takes; other types may not.
    if (const json::Value& n = v["binds"]; !n.is_null()) {
        // A keybind takes one or two binds; two when left out.
        if (!is_integer(n) || n.number() < 1 || n.number() > 2 || s.type != SettingType::Keybind) {
            error = std::format("setting \"{}\": \"binds\" is 1 or 2, for a keybind", s.key);
            return false;
        }

        s.binds = static_cast<int>(n.number());
    }

    return true;
}

// Reads one entry of the manifest's "settings" into `s`. False, and why, when it is broken.
bool parse_setting(const json::Value& v, Setting& s, std::string& error) {
    std::string type;

    // Each step reads its members in the order the manifest's checks run; the first broken one
    // refuses the setting.
    if (!parse_setting_names(v, s, error) || !parse_setting_party(v, s, error)
        || !parse_setting_type(v, s, type, error) || !parse_setting_limits(v, s, error)
        || !parse_setting_choices(v, s, error) || !parse_setting_caps(v, s, error)) {
        return false;
    }

    // The default must pass the setting's own checks, so every setting starts valid.
    if (!value_of(s, v["default"], s.fallback)) {
        error = std::format(
            "setting \"{}\": \"default\" must be a {} within its limits", s.key, type_name(s.type)
        );
        return false;
    }

    return true;
}

// Reads one preset's "values" into `preset`, each a value of one of `settings`. False, and why,
// when one names no setting of the mod or is not a value of it.
bool parse_preset_values(
    const json::Value& values,
    const std::vector<Setting>& settings,
    Preset& preset,
    std::string& error
) {
    // Each value names one of the mod's settings and is a value of it.
    for (const auto& [key, value] : values.members()) {
        const auto s = std::find_if(settings.begin(), settings.end(), [&](const Setting& x) {
            return x.key == key;
        });
        SettingValue got;

        // A preset may set only the mod's own settings.
        if (s == settings.end()) {
            error =
                std::format("preset \"{}\": \"{}\" is not a setting of the mod", preset.id, key);
            return false;
        }

        // The value must pass the same checks as the setting's own default.
        if (!value_of(*s, value, got)) {
            error = std::format(
                "preset \"{}\": its {} is not a value of setting \"{}\"", preset.id, key, key
            );
            return false;
        }

        preset.values.emplace_back(key, got);
    }

    return true;
}

// Reads one entry of "presets" and appends it to `out`; `ids` holds the ids read so far. False,
// and why, when it is broken.
bool parse_preset(
    const json::Value& p,
    const std::vector<Setting>& settings,
    std::set<std::string>& ids,
    std::vector<Preset>& out,
    std::string& error
) {
    std::string id;
    std::string name;

    // A preset needs an id, a name and an object of values.
    if (!p.is_object() || !text(p, "id", true, id, error) || !text(p, "name", true, name, error)
        || !p["values"].is_object()) {
        // text() has already said what was wrong with the id or name; keep its message.
        if (error.empty()) {
            error = "each preset is {\"id\", \"name\", \"values\": {...}}";
        }

        return false;
    }

    const bool key_like = !id.empty() && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });

    // A preset's id has a setting key's form and appears once; it needs a name to show.
    if (!key_like || name.empty() || !ids.insert(id).second) {
        error = std::format(
            "preset \"{}\": its id is not a-z, 0-9 and _, is there twice, or it has no name", id
        );
        return false;
    }

    Preset preset{id, name, {}};

    // A broken value refuses the preset.
    if (!parse_preset_values(p["values"], settings, preset, error)) {
        return false;
    }

    out.push_back(std::move(preset));

    return true;
}

// "presets" (interface 1.2): [{"id", "name", "values": {key: value}}], buttons in the launcher that
// set several settings at once, of any type: the port's menu offers a built-in's too. A manifest
// with a broken one is refused here as in the launcher.
bool parse_presets(
    const json::Value& v,
    const std::vector<Setting>& settings,
    std::vector<Preset>& out,
    std::string& error
) {
    // Presets are optional.
    if (v.is_null()) {
        return true;
    }

    // "presets" is a list even with one preset.
    if (!v.is_array()) {
        error = "\"presets\" must be a list";
        return false;
    }

    std::set<std::string> ids;

    // Each preset is checked on its own; the first broken one refuses the manifest.
    for (const json::Value& p : v.items()) {
        // A broken preset refuses the manifest.
        if (!parse_preset(p, settings, ids, out, error)) {
            return false;
        }
    }

    return true;
}

// Reads one entry of "requires" into `r`. False, and why, when it is broken.
bool parse_requirement(const json::Value& v, Requirement& r, std::string& error) {
    // A requirement names a mod by a valid id.
    if (!v.is_object() || !v["id"].is_string() || !valid_id(v["id"].string())) {
        error = "each of \"requires\" is {\"id\", \"version\"} with a mod's id";
        return false;
    }

    r.id = v["id"].string();
    const json::Value& want = v["version"];

    // With no "version", any version of the mod satisfies it.
    if (want.is_null()) {
        return true;
    }

    // A version that is not a string reads as empty and is refused below.
    std::string_view w = want.is_string() ? std::string_view(want.string()) : std::string_view();

    // The operator comes first: ">=" for this version or later, "=" for exactly it.
    if (w.starts_with(">=")) {
        r.op = ">=";
        w.remove_prefix(2);
    } else if (w.starts_with("=")) {
        r.op = "=";
        w.remove_prefix(1);
    }

    const auto version = parse_version(w);

    // A version needs an operator, and the rest must be a version.
    if (r.op.empty() || !version) {
        error = std::format("requires \"{}\": \"version\" is \">=X.Y.Z\" or \"=X.Y.Z\"", r.id);
        return false;
    }

    r.version = *version;

    return true;
}

// Returns whether version `have` meets requirement `r`.
bool satisfies(const Version& have, const Requirement& r) {
    // A requirement with no version takes any.
    if (r.op.empty()) {
        return true;
    }

    const int c = compare(have, r.version);

    // "=" wants exactly that version; ">=" takes it or any later one.
    return r.op == "=" ? c == 0 : c >= 0;
}

}  // namespace

bool parse_binds(std::string_view text, int most, std::string& normalized) {
    normalized.clear();
    std::vector<int> seen;
    std::size_t i = 0;

    // Each pass skips one separator or reads one name.
    while (i < text.size()) {
        // Commas and spaces both separate names.
        if (text[i] == ',' || text[i] == ' ') {
            ++i;
            continue;
        }

        std::size_t end = i;

        // A name runs to the next separator or the end.
        while (end < text.size() && text[end] != ',' && text[end] != ' ') {
            ++end;
        }

        const std::string_view name = text.substr(i, end - i);
        const int bind = openrac_bind_from_name_n(name.data(), name.size());

        // An unknown name, a repeat or one past the limit makes the whole text no keybind.
        if (bind == OPENRAC_BIND_NONE || std::find(seen.begin(), seen.end(), bind) != seen.end()
            || static_cast<int>(seen.size()) >= most) {
            normalized.clear();
            return false;
        }

        seen.push_back(bind);
        // Names are comma-joined, whatever separated them in the text.
        normalized += (normalized.empty() ? "" : ",") + std::string(name);
        i = end;
    }

    return true;
}

bool script_path(std::string_view p) {
    // Six characters is ".luau" with a one-character name.
    return p.size() >= 6 && p.ends_with(".luau") && folder_path(p);
}

bool folder_path(std::string_view p) {
    // An absolute path, a backslash or a drive letter could point outside the mod.
    if (p.empty() || p.front() == '/' || p.find('\\') != std::string_view::npos
        || p.find(':') != std::string_view::npos) {
        return false;
    }

    std::size_t start = 0;

    // Each pass checks one part between slashes; `<=` also catches an empty last part.
    while (start <= p.size()) {
        const std::size_t end = std::min(p.find('/', start), p.size());
        const std::string_view part = p.substr(start, end - start);

        // Only plain names pass: ".." climbs out of the mod, and "." or empty parts add nothing.
        if (part.empty() || part == "." || part == "..") {
            return false;
        }

        start = end + 1;
    }

    return true;
}

std::optional<Version> parse_version(std::string_view text) {
    Version v;
    const std::size_t dash = text.find('-');

    // A dash starts the suffix, which runs to the end.
    if (dash != std::string_view::npos) {
        v.suffix = std::string(text.substr(dash + 1));

        // A dash with nothing after it is no suffix.
        if (v.suffix.empty()) {
            return std::nullopt;
        }

        text = text.substr(0, dash);
    }

    const std::size_t a = text.find('.');
    // With no first dot there is no second one to find.
    const std::size_t b = a == std::string_view::npos ? a : text.find('.', a + 1);

    // Three dot-separated numbers, each of plain digits.
    if (a == std::string_view::npos || b == std::string_view::npos
        || !digits(text.substr(0, a), v.major) || !digits(text.substr(a + 1, b - a - 1), v.minor)
        || !digits(text.substr(b + 1), v.patch)) {
        return std::nullopt;
    }

    return v;
}

int compare(const Version& a, const Version& b) {
    // The first number that differs decides.
    if (a.major != b.major) {
        return a.major < b.major ? -1 : 1;
    }

    // Equal majors: the minor decides.
    if (a.minor != b.minor) {
        return a.minor < b.minor ? -1 : 1;
    }

    // Equal minors: the patch decides.
    if (a.patch != b.patch) {
        return a.patch < b.patch ? -1 : 1;
    }

    // Same numbers and same suffix: the same version.
    if (a.suffix == b.suffix) {
        return 0;
    }

    // A version with a suffix is a pre-release and comes before the plain one.
    if (a.suffix.empty() || b.suffix.empty()) {
        return a.suffix.empty() ? 1 : -1;  // 1.0.0-beta before 1.0.0
    }

    // Two suffixes order by their bytes, so "alpha" comes before "beta".
    return a.suffix < b.suffix ? -1 : 1;
}

bool valid_game_id(std::string_view game) {
    // A game id is 1 to 32 characters (interface 1.33).
    if (game.empty() || game.size() > 32) {
        return false;
    }

    // Letters of both cases, digits and dashes, as games/<game>/game.json names a game.
    for (const char c : game) {
        const bool ok =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';

        // The first character outside that set refuses the id.
        if (!ok) {
            return false;
        }
    }

    return true;
}

bool valid_id(std::string_view id) {
    // 1 to 64 characters, not starting or ending with a dash (MODS.md, section 3).
    if (id.empty() || id.size() > 64 || id.front() == '-' || id.back() == '-') {
        return false;
    }

    char last = 0;

    // Lower-case letters, digits and single dashes: `[a-z0-9]+(-[a-z0-9]+)*` (MODS.md, section 3).
    for (const char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';

        // A character outside that set, or a second dash in a row, refuses the id.
        if (!ok || (c == '-' && last == '-')) {
            return false;
        }

        last = c;
    }

    return true;
}

namespace {

// Reads the manifest's "format" into `m`. False, and why, when `v` is no object or the format is
// not a native mod's.
bool read_format(const json::Value& v, Manifest& m, std::string& error) {
    // A manifest is one JSON object.
    if (!v.is_object()) {
        error = "the manifest is not a JSON object";
        return false;
    }

    // "format" comes first, since it decides how the rest is read.
    if (!is_integer(v["format"])) {
        error = "\"format\" is missing";
        return false;
    }

    m.format = static_cast<int>(v["format"].number());

    // Format 1 is the data packs' manifest, which the extractor reads, not the port.
    if (m.format == 1) {
        error = "a format-1 manifest is a data pack (extractor/MODDING.md), not a native mod";
        return false;
    }

    // Only format 2 is a native mod; a later format needs a newer port.
    if (m.format != 2) {
        error = std::format(
            "format {} is not known to this OpenRAC (it reads 2): update OpenRAC", m.format
        );
        return false;
    }

    return true;
}

// Reads the manifest's id, name, version and other strings into `m`. False, and why, when one is
// missing or broken.
bool read_identity(const json::Value& v, Manifest& m, std::string& error) {
    // The required strings, then the optional ones.
    if (!text(v, "id", true, m.id, error) || !text(v, "name", true, m.name, error)
        || !text(v, "version", true, m.version_text, error)
        || !text(v, "author", false, m.author, error)
        || !text(v, "description", false, m.description, error)
        || !text(v, "license", false, m.license, error)
        || !text(v, "homepage", false, m.homepage, error)) {
        return false;
    }

    // The id names the mod's folder, so it keeps to the id form.
    if (!valid_id(m.id)) {
        error = std::format(
            "id \"{}\" may hold only a-z, 0-9 and single hyphens, at most 64 characters", m.id
        );
        return false;
    }

    // The version must parse, so requirements can compare with it.
    if (const auto version = parse_version(m.version_text)) {
        m.version = *version;
    } else {
        error = std::format("version \"{}\" is not MAJOR.MINOR.PATCH", m.version_text);
        return false;
    }

    // The launcher opens the homepage as a link, so only https addresses are taken (assumed).
    if (!m.homepage.empty() && !m.homepage.starts_with("https://")) {
        error = "\"homepage\" must be an https:// address";
        return false;
    }

    return true;
}

// Reads the manifest's "games" into `m`. False, and why, when it names no game or a game lists
// no disc.
bool read_games(const json::Value& v, Manifest& m, std::string& error) {
    const json::Value& games = v["games"];

    // A mod is for at least one game.
    if (!games.is_object() || games.members().empty()) {
        error = "\"games\" must name at least one game";
        return false;
    }

    // Each game lists the discs (versions) the mod is for.
    for (const auto& [game, versions] : games.members()) {
        std::vector<std::string> list;

        // A game with no disc listed would load nowhere.
        if (!id_list(versions, "games", list, error) || list.empty()) {
            error = std::format("\"games\": {} must list its versions (discs)", game);
            return false;
        }

        m.games[game] = list;
    }

    return true;
}

// Reads the manifest's "plugin" (a library for each platform) into `m`. False, and why, when it
// is broken.
bool read_plugin(const json::Value& v, Manifest& m, std::string& error) {
    const json::Value& plugin = v["plugin"];

    // A native mod names its library for each platform; a script mod has none.
    if (!plugin.is_null()) {
        // An empty map would name no library at all.
        if (!plugin.is_object() || plugin.members().empty()) {
            error = "\"plugin\" must map platforms to libraries";
            return false;
        }

        // The platform keys a mod may name, as platform_key returns them on each build.
        static const std::set<std::string, std::less<>> known_platforms =
            {"macos-arm64",
             "macos-x86_64",
             "linux-x86_64",
             "linux-aarch64",
             "windows-x86_64",
             "windows-arm64",
             "android-arm64"};

        // Each platform is a known key, with a path inside the mod.
        for (const auto& [platform, path] : plugin.members()) {
            // A misspelt platform would never load, so it is refused.
            if (!known_platforms.contains(platform)) {
                error = std::format("\"plugin\": unknown platform \"{}\"", platform);
                return false;
            }

            // An absolute path, ".." or a backslash could reach outside the mod.
            if (!path.is_string() || path.string().empty() || path.string().front() == '/'
                || path.string().find("..") != std::string::npos
                || path.string().find('\\') != std::string::npos) {
                error = std::format(
                    "\"plugin\": {}'s library must be a path inside the mod, with /", platform
                );
                return false;
            }

            m.plugin[platform] = path.string();
        }
    }

    return true;
}

// Reads the manifest's "api" into `m`. False, and why, when it is broken, or missing on a mod
// with a library.
bool read_api(const json::Value& v, Manifest& m, std::string& error) {
    const json::Value& api = v["api"];

    // "api" is MAJOR.MINOR, the interface the mod was built for.
    if (!api.is_null()) {
        int major = 0;
        int minor = 0;
        // A non-string "api" reads as empty and is refused below.
        const std::string a = api.is_string() ? api.string() : std::string();
        const std::size_t dot = a.find('.');

        // Two numbers around one dot, each of plain digits.
        if (dot == std::string::npos || !digits(std::string_view(a).substr(0, dot), major)
            || !digits(std::string_view(a).substr(dot + 1), minor)) {
            error = "\"api\" is MAJOR.MINOR, as \"1.0\"";
            return false;
        }

        m.has_api = true;
        m.api_major = major;
        m.api_minor = minor;
    } else if (!m.plugin.empty()) {
        // A library is built against one interface, so it must say which.
        error = "a mod with a \"plugin\" must say which \"api\" it was built for";
        return false;
    }

    return true;
}

// Reads the manifest's "type" into `m`. False, and why, when it is broken, or a native mod lists
// "scripts".
bool read_type(const json::Value& v, Manifest& m, std::string& error) {
    // A script mod (MODS.md, section 11): .luau files run by the port's Luau, no library.
    const json::Value& type = v["type"];

    // "type" is native or script; native when left out.
    if (!type.is_null()) {
        // Only those two words.
        if (!type.is_string() || (type.string() != "native" && type.string() != "script")) {
            error = "\"type\" is \"native\" or \"script\"";
            return false;
        }

        m.script = type.string() == "script";
    }

    const json::Value& scripts = v["scripts"];

    // A native mod has no scripts to run.
    if (!scripts.is_null() && !m.script) {
        error = "\"scripts\" are for a mod of \"type\": \"script\"";
        return false;
    }

    return true;
}

// Reads a script mod's "scripts" into `m`. False, and why, when a script mod has a library, an
// interface without scripts, or broken scripts; a native mod reads none.
bool read_scripts(const json::Value& v, Manifest& m, std::string& error) {
    const json::Value& scripts = v["scripts"];

    // A script mod: Luau files and no library, on an interface that has scripts.
    if (m.script) {
        // A script mod runs no library.
        if (!m.plugin.empty()) {
            error = "a script mod has no \"plugin\"";
            return false;
        }

        // The interface check applies to a script mod as to a native one.
        if (!m.has_api) {
            error = "a script mod must say which \"api\" it was written for (1.1 or later)";
            return false;
        }

        // Scripts came with interface 1.1.
        if (m.api_major == 1 && m.api_minor < 1) {
            error = "script mods need interface 1.1 or later (\"api\": \"1.1\")";
            return false;
        }

        // At least one script, or nothing would run.
        if (!scripts.is_array() || scripts.items().empty()) {
            error = "a script mod must list its \"scripts\" (\"main.luau\", ...)";
            return false;
        }

        // Each script is a .luau path inside the mod.
        for (const json::Value& s : scripts.items()) {
            // A non-string entry reads as empty and fails the path check.
            const std::string p = s.is_string() ? s.string() : std::string();

            // A path outside the mod, or a file that is not .luau, is refused.
            if (!script_path(p)) {
                error = std::format(
                    "\"scripts\": \"{}\" must be a .luau file inside the mod, with /", p
                );
                return false;
            }

            m.scripts.push_back(p);
        }
    }

    return true;
}

// Reads the manifest's "hooks" and "reads_games" into `m`. False, and why, when one is broken.
bool read_hooks(const json::Value& v, Manifest& m, std::string& error) {
    // "hooks" lists the hook points the mod takes (MODS.md, section 3).
    if (!id_list(v["hooks"], "hooks", m.hooks, error)) {
        return false;
    }

    // Interface 1.33: the games whose data folders the mod reads; a name is a game's id.
    if (const json::Value& reads = v["reads_games"]; !reads.is_null()) {
        // A list, even of one game.
        if (!reads.is_array()) {
            error = "\"reads_games\" must be a list of game ids (\"rac2\")";
            return false;
        }

        // Each entry is a game id.
        for (const json::Value& item : reads.items()) {
            // The first bad entry refuses the manifest.
            if (!item.is_string() || !valid_game_id(item.string())) {
                error = "\"reads_games\" must hold game ids (\"rac1\", \"rac2\", ...)";
                return false;
            }

            m.reads_games.push_back(item.string());
        }
    }

    return true;
}

// Reads the manifest's "assets" and "touch" paths into `m`. False, and why, when one is not a
// path inside the mod.
bool read_files(const json::Value& v, Manifest& m, std::string& error) {
    const json::Value& assets = v["assets"];

    // "assets" is optional; when given it is a folder inside the mod.
    if (!assets.is_null()) {
        // A path outside the mod is refused.
        if (!assets.is_string() || !folder_path(assets.string())) {
            error = "\"assets\" must be a folder inside the mod, with / (\"assets\")";
            return false;
        }

        m.assets = assets.string();
    }

    const json::Value& touch = v["touch"];

    // "touch" is optional; when given it is a .json file inside the mod.
    if (!touch.is_null()) {
        // Anything else, or a path outside the mod, is refused.
        if (!touch.is_string() || !touch.string().ends_with(".json")
            || !folder_path(touch.string())) {
            error = "\"touch\" must be a .json file inside the mod, with / (\"touch.json\")";
            return false;
        }

        m.touch = touch.string();
    }

    return true;
}

// Reads the manifest's "vulkan_device" and "vulkan_queue" into `m`. False, and why, when the
// queue is broken or missing where it is required.
bool read_vulkan(const json::Value& v, Manifest& m, std::string& error) {
    // Interface 1.4: a native mod can request loading before the window to make the Vulkan device.
    m.vulkan_device = v["vulkan_device"].boolean(false) && !m.script && m.has_api
                      && (m.api_major > 1 || m.api_minor >= 4);
    // From interface 1.20 a mod that makes the device also declares "vulkan_queue".
    const bool can_declare_vulkan = m.api_major > 1 || (m.api_major == 1 && m.api_minor >= 20);

    // When present, "vulkan_queue" must be a bool on a native mod of interface 1.20 or later.
    if (const auto queue = v.members().find("vulkan_queue"); queue != v.members().end()) {
        // Any other mod may not declare it.
        if (!is_bool(queue->second) || m.script || m.plugin.empty() || !can_declare_vulkan) {
            error = "\"vulkan_queue\" must be a boolean on a native mod targeting interface 1.20 "
                    "or later";
            return false;
        }

        m.vulkan_queue = queue->second.boolean();
    }

    // A mod of 1.20 or later that makes the device also takes the queue.
    if (m.vulkan_device && can_declare_vulkan && !m.vulkan_queue) {
        error = "\"vulkan_device\" requires \"vulkan_queue\": true from interface 1.20";
        return false;
    }

    return true;
}

// Reads the manifest's "multiplayer" into `m`. False, and why, when it is not a known word.
bool read_party(const json::Value& v, Manifest& m, std::string& error) {
    // Interface 1.11: what the mod is to a party; a word the port does not know refuses the
    // manifest, as the packager's and the launcher's checks do.
    if (const json::Value& party = v["multiplayer"]; !party.is_null()) {
        const std::string word = party.is_string() ? party.string() : "";

        // The words in OPENRAC_PARTY_MOD_* order, so a word's index is its value (openrac_mod.h).
        constexpr std::array<std::string_view, 4> kKinds =
            {"gameplay", "input", "cosmetic", "solo"};
        const auto at = std::find(kKinds.begin(), kKinds.end(), word);

        // A word outside the four refuses the manifest.
        if (at == kKinds.end()) {
            error = "\"multiplayer\" must be gameplay, input, cosmetic or solo";
            return false;
        }

        m.party = static_cast<int>(at - kKinds.begin());
    }

    return true;
}

// Reads one entry of the manifest's "settings" and appends it to `m`'s; `keys` holds the keys read
// so far. False, and why, when it is broken, its key is taken, or it names a game the mod is not
// for.
bool read_setting_entry(
    const json::Value& item, std::set<std::string>& keys, Manifest& m, std::string& error
) {
    Setting s;

    // The first broken setting refuses the manifest; parse_setting has said why.
    if (!parse_setting(item, s, error)) {
        return false;
    }

    // Two settings with one key would share one stored value.
    if (!keys.insert(s.key).second) {
        error = std::format("setting \"{}\" is declared twice", s.key);
        return false;
    }

    // A setting's "games" are some of the mod's.
    for (const std::string& game : s.games) {
        // A game the mod is not for would never show the setting.
        if (!m.games.contains(game)) {
            error = std::format(
                "setting \"{}\": \"games\" names {}, which \"games\" of the mod does not",
                s.key,
                game
            );
            return false;
        }
    }

    m.settings.push_back(std::move(s));

    return true;
}

// Reads the manifest's "settings" and "presets" into `m`. False, and why, when one is broken.
bool read_settings(const json::Value& v, Manifest& m, std::string& error) {
    const json::Value& settings = v["settings"];

    // "settings" is optional.
    if (!settings.is_null()) {
        // A list, even of one setting.
        if (!settings.is_array()) {
            error = "\"settings\" must be a list";
            return false;
        }

        std::set<std::string> keys;

        // Each setting is read, then checked against the others and the mod's games.
        for (const json::Value& item : settings.items()) {
            // The first broken setting refuses the manifest.
            if (!read_setting_entry(item, keys, m, error)) {
                return false;
            }
        }
    }

    // Presets are checked against the settings, so they are read after them.
    if (!parse_presets(v["presets"], m.settings, m.presets, error)) {
        return false;
    }

    return true;
}

// Reads the manifest's "requires" and "conflicts" into `m`. False, and why, when one is
// broken.
bool read_relations(const json::Value& v, Manifest& m, std::string& error) {
    // "requires" is optional.
    if (const json::Value& r = v["requires"]; !r.is_null()) {
        // A list, even of one requirement.
        if (!r.is_array()) {
            error = "\"requires\" must be a list";
            return false;
        }

        // The first broken requirement refuses the manifest.
        for (const json::Value& item : r.items()) {
            Requirement req;

            // parse_requirement has said why in `error`.
            if (!parse_requirement(item, req, error)) {
                return false;
            }

            m.requirements.push_back(std::move(req));
        }
    }

    // "conflicts" is optional.
    if (const json::Value& c = v["conflicts"]; !c.is_null()) {
        // A list, even of one conflict.
        if (!c.is_array()) {
            error = "\"conflicts\" must be a list";
            return false;
        }

        // Each conflict names a mod; its reason is optional.
        for (const json::Value& item : c.items()) {
            // A conflict without a valid mod id could never match.
            if (!item.is_object() || !item["id"].is_string() || !valid_id(item["id"].string())) {
                error = "each of \"conflicts\" is {\"id\", \"reason\"} with a mod's id";
                return false;
            }

            // A missing or non-string reason is left empty.
            m.conflicts.push_back(
                {item["id"].string(), item["reason"].is_string() ? item["reason"].string() : ""}
            );
        }
    }

    return true;
}

// Reads the manifest's "load" order into `m`. False, and why, when it is broken.
bool read_load(const json::Value& v, Manifest& m, std::string& error) {
    // "load" is optional: ids to load after or before.
    if (const json::Value& load = v["load"]; !load.is_null()) {
        // An object of two id lists; either may be left out.
        if (!load.is_object() || !id_list(load["after"], "load.after", m.load_after, error)
            || !id_list(load["before"], "load.before", m.load_before, error)) {
            // id_list has set `error` for a bad list; other shapes get the general message.
            if (error.empty()) {
                error = "\"load\" is {\"after\": [...], \"before\": [...]}";
            }

            return false;
        }
    }

    return true;
}

}  // namespace

bool parse_manifest(std::string_view source, Manifest& m, std::string& error) {
    m = Manifest{};
    json::Value v;

    // Text that is no JSON at all; json::parse has said why in `error`.
    if (!json::parse(source, v, error)) {
        return false;
    }

    // Each step reads its members in the order the checks run; the first broken one refuses the
    // manifest and has said why in `error`.
    return read_format(v, m, error) && read_identity(v, m, error) && read_games(v, m, error)
           && read_plugin(v, m, error) && read_api(v, m, error) && read_type(v, m, error)
           && read_scripts(v, m, error) && read_hooks(v, m, error) && read_files(v, m, error)
           && read_vulkan(v, m, error) && read_party(v, m, error) && read_settings(v, m, error)
           && read_relations(v, m, error) && read_load(v, m, error);
}

namespace {

// Reads one entry of the list's "mods" and appends it to `out`, unless `seen` already holds its
// id. False, and why, when it names no mod by a valid id.
bool read_list_entry(
    const json::Value& item,
    std::set<std::string>& seen,
    std::vector<ListEntry>& out,
    std::string& error
) {
    // An entry without a valid id cannot be matched to a folder.
    if (!item.is_object() || !item["id"].is_string() || !valid_id(item["id"].string())) {
        error = "each of \"mods\" is {\"id\", \"enabled\", \"settings\"} with a mod's id";
        return false;
    }

    ListEntry e;

    e.id = item["id"].string();

    // A mod listed twice keeps its first place.
    if (!seen.insert(e.id).second) {
        return true;  // the first place counts
    }

    e.enabled = item["enabled"].is_null() || item["enabled"].boolean(false);

    // Settings are kept as written; resolve_settings checks them against the manifest.
    if (const json::Value& s = item["settings"]; s.is_object()) {
        // Every key is kept, even unknown ones, so resolve_settings can note them.
        for (const auto& [key, value] : s.members()) {
            e.settings[key] = value;
        }
    }

    out.push_back(std::move(e));

    return true;
}

// Returns `text` as a JSON string literal, quoted, with the characters JSON does not allow bare
// escaped.
std::string json_string(const std::string& text) {
    std::string out = "\"";

    // Characters JSON does not allow bare in a string are escaped.
    for (const unsigned char c : text) {
        // A quote or a backslash takes a backslash before it.
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20) {
            // Control characters below 0x20 are written as \u00XX.
            out += std::format("\\u{:04x}", c);
        } else {
            out += static_cast<char>(c);
        }
    }

    return out + "\"";
}

}  // namespace

bool parse_list(std::string_view source, std::vector<ListEntry>& out, std::string& error) {
    out.clear();
    json::Value v;

    // Text that is no JSON at all; json::parse has said why in `error`.
    if (!json::parse(source, v, error)) {
        return false;
    }

    // The list is one object with a whole-number "format".
    if (!v.is_object() || !is_integer(v["format"])) {
        error = "the list has no \"format\"";
        return false;
    }

    // Only format 1 is known; a later list needs a newer port.
    if (v["format"].number() != 1) {
        error = std::format(
            "the list is of format {} (this OpenRAC reads 1): update OpenRAC", v["format"].number()
        );
        return false;
    }

    const json::Value& mods = v["mods"];

    // "mods" is required, in load order.
    if (!mods.is_array()) {
        error = "\"mods\" must be a list";
        return false;
    }

    std::set<std::string> seen;

    // Each entry names a mod by a valid id.
    for (const json::Value& item : mods.items()) {
        // The first broken entry refuses the list.
        if (!read_list_entry(item, seen, out, error)) {
            return false;
        }
    }

    return true;
}

bool setting_value(const Setting& s, const json::Value& v, SettingValue& out) {
    return value_of(s, v, out);
}

bool setting_for_game(const Setting& s, std::string_view game) {
    // An empty `game` counts as every game.
    return s.games.empty() || game.empty()
           || std::find(s.games.begin(), s.games.end(), game) != s.games.end();
}

bool preset_covers(const Setting& s, const std::vector<Preset>& presets) {
    // Presets cover every keybind, as the launcher has them.
    if (s.type == SettingType::Keybind) {
        return true;
    }

    return std::any_of(presets.begin(), presets.end(), [&](const Preset& p) {
        return std::any_of(p.values.begin(), p.values.end(), [&](const auto& v) {
            return v.first == s.key;
        });
    });
}

const SettingValue& preset_value(const Setting& s, const Preset* preset) {
    // A null preset is the defaults.
    if (preset != nullptr) {
        // A preset lists only the settings it names.
        for (const auto& [key, value] : preset->values) {
            // This preset names the setting, so its value wins.
            if (key == s.key) {
                return value;
            }
        }
    }

    return s.fallback;
}

bool same_value(const Setting& s, const SettingValue& a, const SettingValue& b) {
    // Each type compares its own field.
    switch (s.type) {
        case SettingType::Bool:
            return a.b == b.b;
        case SettingType::Int:
            return a.i == b.i;
        case SettingType::Float:
            return a.f == b.f;
        // Keybinds compare their normalized names, so "KeyW, ArrowUp" matches "KeyW,ArrowUp".
        case SettingType::Keybind: {
            std::string x;
            std::string y;
            // Text that is no keybind compares as written.
            return parse_binds(a.s, s.binds, x) && parse_binds(b.s, s.binds, y) ? x == y
                                                                                : a.s == b.s;
        }
        // A choice or a string compares its text.
        case SettingType::Choice:
        case SettingType::String:
            return a.s == b.s;
    }

    // A value outside the enum compares its text, as a string does.
    return a.s == b.s;
}

std::string setting_literal(const Setting& s, const SettingValue& v) {
    // Each type is written as a JSON literal.
    switch (s.type) {
        case SettingType::Bool:
            return v.b ? "true" : "false";
        case SettingType::Int:
            return std::to_string(v.i);
        case SettingType::Float:
            // JSON has no NaN or infinity, so 0 stands in.
            return std::isfinite(v.f) ? std::format("{}", v.f) : "0";
        // A choice, a string or a keybind is a JSON string.
        case SettingType::Choice:
        case SettingType::String:
        case SettingType::Keybind:
            return json_string(v.s);
    }

    // A value outside the enum is written as a string, as a choice is.
    return json_string(v.s);
}

std::map<std::string, SettingValue> resolve_settings(
    const Manifest& manifest,
    const std::map<std::string, json::Value>& written,
    std::vector<std::string>& notes,
    std::string_view game
) {
    std::map<std::string, SettingValue> out;

    // Each declared setting gets a value: the list's when valid, else its default.
    for (const Setting& s : manifest.settings) {
        SettingValue value = s.fallback;

        // A setting not for this game keeps its default.
        if (!setting_for_game(s, game)) {
            out[s.key] = value;  // not for this game: its default, whatever the list says
            continue;
        }

        // A written value replaces the default only when it passes the setting's checks.
        if (auto it = written.find(s.key); it != written.end()) {
            // A bad value falls back to the default and leaves a note.
            if (!value_of(s, it->second, value)) {
                value = s.fallback;
                notes.push_back(
                    std::format(
                        "setting \"{}\" is not a {} within its limits: its default instead",
                        s.key,
                        type_name(s.type)
                    )
                );
            }
        }

        out[s.key] = value;
    }

    // Written keys the manifest does not declare are dropped, each with a note.
    for (const auto& [key, value] : written) {
        (void)value;

        // This key is none of the manifest's settings.
        if (!out.contains(key)) {
            notes.push_back(std::format("setting \"{}\" is not one of the mod's: left out", key));
        }
    }

    return out;
}

const char* platform_key() {
#if defined(__aarch64__) || defined(_M_ARM64)
#if defined(__ANDROID__)
    return "android-arm64";  // bionic: a Linux build of a mod does not load here
#elif defined(__APPLE__)
    return "macos-arm64";
#elif defined(_WIN32)
    return "windows-arm64";
#else
    return "linux-aarch64";
#endif
#else
#if defined(__APPLE__)
    return "macos-x86_64";
#elif defined(_WIN32)
    return "windows-x86_64";
#else
    return "linux-x86_64";
#endif
#endif
}

namespace {

// Whether mod `id` has the file at `path` inside its folder, as plan's caller answers it.
using HasFile = std::function<bool(const std::string& id, const std::string& path)>;

// Marks `d` refused for `reason`; called by the checks below, on the caller's thread.
void refuse(Decision& d, std::string reason) {
    d.load = false;
    d.reason = std::move(reason);
}

// Refuses `d` when candidate `c`'s manifest cannot be read, names another id, or is not for the
// target's game and disc. Returns whether it refused.
bool refuse_for_target(const Candidate& c, const Target& target, Decision& d) {
    const Manifest& m = c.manifest;

    // The first failed check refuses the mod: manifest, game, disc.
    if (!c.has_manifest) {
        refuse(
            d, c.manifest_error.empty() ? "its openrac-mod.json cannot be read" : c.manifest_error
        );
    } else if (m.id != c.entry.id) {
        // The list and other mods know a mod by its folder's name.
        refuse(d, std::format("its manifest's id is \"{}\", not its folder's", m.id));
    } else if (!m.games.contains(target.game)) {
        refuse(d, std::format("it is not for this game ({})", target.game));
    } else if (const auto& discs = m.games.at(target.game);
               std::find(discs.begin(), discs.end(), target.version) == discs.end()) {
        refuse(d, std::format("it is not for this disc ({}/{})", target.game, target.version));
    }

    return !d.load;
}

// Refuses `d` when mod `m` is of a kind the target cannot run, needs another interface, or misses
// a script or its library.
void refuse_for_build(
    const Manifest& m, const Target& target, const HasFile& has_file, Decision& d
) {
    // The first failed check refuses the mod: kind, interface, files.
    if (!m.script && m.plugin.empty()) {
        // A format-2 mod with no library and no script is a data mod in the wrong place.
        refuse(d, "it has no library: data mods are packs (extractor/MODDING.md)");
    } else if (m.script && !target.scripts) {
        refuse(d, std::format("this OpenRAC runs no scripts for {}", target.game));
    } else if (m.api_major != target.api_major) {
        // A different major interface breaks mods built for the other.
        refuse(
            d,
            std::format(
                "needs interface {}.{}; this OpenRAC has {}.{}",
                m.api_major,
                m.api_minor,
                target.api_major,
                target.api_minor
            )
        );
    } else if (m.api_minor > target.api_minor) {
        // A newer minor interface needs functions this OpenRAC does not have.
        refuse(
            d,
            std::format(
                "needs interface {}.{}; this OpenRAC has {}.{}: update OpenRAC",
                m.api_major,
                m.api_minor,
                target.api_major,
                target.api_minor
            )
        );
    } else if (m.script) {
        // A script mod needs each of its scripts on disk.
        for (const std::string& s : m.scripts) {
            // The first missing script refuses the mod.
            if (!has_file(m.id, s)) {
                refuse(d, std::format("its script {} is missing", s));
                break;
            }
        }
    } else if (!m.plugin.contains(target.platform)) {
        refuse(d, std::format("it has no library for this system ({})", target.platform));
    } else if (!has_file(m.id, m.plugin.at(target.platform))) {
        refuse(d, std::format("its library {} is missing", m.plugin.at(target.platform)));
    }
}

// Refuses `d` for requirement `r`, whose mod does not load: it is below this one, off, missing or
// refused. `position` holds each listed mod's place.
void refuse_unloaded(
    const Requirement& r, std::map<std::string, std::size_t>& position, Decision& d
) {
    // A needed mod below this one would load too late; say to move it.
    if (position.contains(r.id) && position[r.id] > position[d.id]) {
        refuse(d, std::format("needs mod {} to load before it: move it below {}", r.id, r.id));
    } else {
        // The needed mod is off, missing or refused.
        refuse(
            d,
            std::format(
                "needs mod {}{}",
                r.id,
                // Name the version only when the requirement has one.
                r.op.empty()
                    ? ""
                    : std::format(
                          " {}{}.{}.{}", r.op, r.version.major, r.version.minor, r.version.patch
                      )
            )
        );
    }
}

// Requirements: refuses `d` unless each mod `m` needs loads, above it, at a version it accepts.
// `loading` holds the mods that load so far, with their versions; `position` each listed mod's
// place.
void check_requirements(
    const Manifest& m,
    const std::map<std::string, Version>& loading,
    std::map<std::string, std::size_t>& position,
    Decision& d
) {
    // The first unmet requirement refuses the mod.
    for (const Requirement& r : m.requirements) {
        const auto it = loading.find(r.id);

        // The needed mod does not load: it is below this one, off, or refused.
        if (it == loading.end()) {
            refuse_unloaded(r, position, d);
            break;
        }

        // A loading mod whose version does not satisfy the requirement.
        if (!satisfies(it->second, r)) {
            refuse(
                d,
                std::format(
                    "needs mod {} {}{}.{}.{}",
                    r.id,
                    r.op,
                    r.version.major,
                    r.version.minor,
                    r.version.patch
                )
            );
            break;
        }
    }
}

// Returns the conflict manifest `a` declares with mod `id`, or null.
const Conflict* conflict_in(const Manifest& a, const std::string& id) {
    // A manifest's conflicts are searched in order.
    for (const Conflict& x : a.conflicts) {
        // The first entry naming `id` is the one reported.
        if (x.id == id) {
            return &x;
        }
    }

    return nullptr;
}

// Conflicts: refuses `d` when mod `m`'s own list names a mod that loads, or that mod's names it.
// `loading` holds the mods that load so far.
void check_conflicts(
    const std::vector<Candidate>& enabled,
    const std::map<std::string, Version>& loading,
    const Manifest& m,
    Decision& d
) {
    // This mod's own list against every mod that loads, and theirs against it.
    for (const Candidate& other : enabled) {
        // Only mods above this one that load can conflict; later ones check against it.
        if (other.entry.id == d.id || !loading.contains(other.entry.id)) {
            continue;
        }

        const Conflict* x = conflict_in(m, other.entry.id);

        // Either side's list counts; this mod's own entry comes first.
        if (x == nullptr && other.has_manifest) {
            x = conflict_in(other.manifest, d.id);
        }

        // A conflict refuses this mod, the later one, and keeps the earlier.
        if (x != nullptr) {
            refuse(
                d,
                std::format(
                    "conflicts with mod {}{}",
                    other.entry.id,
                    // The reason, when the conflict gives one, follows a colon.
                    x->reason.empty() ? "" : ": " + x->reason
                )
            );
            break;
        }
    }
}

// Adds to `d` a warning for each load hint of mod `m` the list order breaks. `position` holds each
// listed mod's place.
void warn_load_order(const Manifest& m, std::map<std::string, std::size_t>& position, Decision& d) {
    // "load_after": each named mod should sit above this one.
    for (const std::string& a : m.load_after) {
        // A named mod below breaks the hint; it is a warning, not a refusal.
        if (position.contains(a) && position[a] > position[d.id]) {
            d.warnings.push_back(std::format("asks to load after {}, which is below it", a));
        }
    }

    // "load_before": each named mod should sit below this one.
    for (const std::string& b : m.load_before) {
        // A named mod above breaks the hint.
        if (position.contains(b) && position[b] < position[d.id]) {
            d.warnings.push_back(std::format("asks to load before {}, which is above it", b));
        }
    }
}

}  // namespace

std::vector<Decision> plan(
    const std::vector<Candidate>& enabled,
    const Target& target,
    const std::function<bool(const std::string& id, const std::string& path)>& has_file
) {
    std::vector<Decision> out;
    // Ids that load, with their version, as the list goes on.
    std::map<std::string, Version> loading;
    std::map<std::string, std::size_t> position;

    // Each mod's place in the list, for the order checks below.
    for (std::size_t i = 0; i < enabled.size(); ++i) {
        position[enabled[i].entry.id] = i;
    }

    // Each mod in list order; a mod may need only mods above it.
    for (const Candidate& c : enabled) {
        Decision d;

        d.id = c.entry.id;
        d.load = true;
        const Manifest& m = c.manifest;

        // The first failed check refuses the mod: manifest, game, disc, kind, interface, files.
        if (!refuse_for_target(c, target, d)) {
            refuse_for_build(m, target, has_file, d);
        }

        // Requirements: each needed mod loads, above this one, at a version it accepts.
        if (d.load) {
            check_requirements(m, loading, position, d);
        }

        // Only a mod that passed the checks above is checked for conflicts.
        if (d.load) {
            check_conflicts(enabled, loading, m, d);
        }

        // A mod that loads: warn about load hints the list order breaks, then record its version.
        if (d.load) {
            warn_load_order(m, position, d);
            loading[d.id] = m.version;
        }

        out.push_back(std::move(d));
    }

    return out;
}

}  // namespace openrac::mods
