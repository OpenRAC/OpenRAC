// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native mods' manifests, the launcher's list and the checks that decide what loads
// (game/common/mod_manifest.h; docs/port/MODS.md, sections 3 and 5). Sources: RFC 8259 for the JSON
// the shared cases are written back to.
//
// The shared cases (sdk/tests/manifests/cases.json) pin today's verdicts of parse_manifest and
// valid_id, which the launcher's and the SDK's checks are held to as well: where the three
// disagree, the file records each one's verdict and why. They are characterisation tests, so a
// refactor of any of the three cannot move a rule unseen.

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "common/json.h"
#include "mod_manifest.h"
#include "openrac/openrac_mod.h"

using namespace openrac;
using namespace openrac::mods;

namespace {

// A manifest for rac1's two discs with a library for every platform; `extra` adds fields.
std::string manifest(
    const std::string& id,
    const std::string& version = "1.0.0",
    const std::string& extra = "",
    const std::string& api = "1.0"
) {
    return R"({"format": 2, "id": ")" + id + R"(", "name": "A mod", "version": ")" + version + R"(",
        "api": ")"
           + api + R"(", "games": {"rac1": ["pal", "ntsc"]},
        "plugin": {"macos-arm64": "lib/a.dylib", "macos-x86_64": "lib/a.dylib", "linux-x86_64": "lib/a.so",
                   "linux-aarch64": "lib/a.so", "windows-x86_64": "lib/a.dll", "windows-arm64": "lib/a.dll"})"
           + extra + "}";
}

// Returns a list candidate made from the manifest `text`, listed under `id`, else the manifest's.
Candidate candidate(const std::string& text, const std::string& id = "") {
    Candidate c;
    std::string error;
    c.has_manifest = parse_manifest(text, c.manifest, error);
    c.manifest_error = error;
    c.entry.id = id.empty() ? c.manifest.id : id;
    return c;
}

// Returns rac1's PAL disc on this platform, at interface 1.0.
Target rac1_pal() {
    return {"rac1", "pal", platform_key(), 1, 0};
}

// Returns the plan for `list` on `target`, with every mod's files there.
std::vector<Decision> plan_all(
    const std::vector<Candidate>& list, const Target& target = rac1_pal()
) {
    return plan(list, target, [](const std::string&, const std::string&) { return true; });
}

// Returns `text` as a version; one that does not parse reads as the default version.
Version version_of(std::string_view text) {
    const auto parsed = parse_version(text);

    return parsed ? *parsed : Version{};
}

// Versions parse and order as semantic versions do, and ids are lower case words joined by one -.
void versions() {
    CHECK(parse_version("1.2.3").has_value());
    CHECK(!parse_version("1.2").has_value());
    CHECK(!parse_version("1.02.3").has_value());
    CHECK(!parse_version("1.2.3-").has_value());
    CHECK(compare(version_of("1.2.3"), version_of("1.10.0")) < 0);
    CHECK(compare(version_of("2.0.0"), version_of("1.99.99")) > 0);
    CHECK(compare(version_of("1.0.0-beta"), version_of("1.0.0")) < 0);
    CHECK(compare(version_of("1.0.0"), version_of("1.0.0")) == 0);
    CHECK(valid_id("lock-strafe"));
    CHECK(!valid_id("Lock-Strafe"));
    CHECK(!valid_id("lock--strafe"));
    CHECK(!valid_id("-lock"));
    CHECK(!valid_id("../x"));
}

// A full manifest reads into its fields.
void a_full_manifest_reads() {
    Manifest m;
    std::string error;
    CHECK(parse_manifest(
        manifest(
            "lock-strafe",
            "1.2.0",
            R"(, "hooks": ["Pad_ProcessReport"], "author": "us",
          "settings": [{"key": "mode", "name": "Mode", "type": "choice", "default": "lock",
                        "choices": [{"value": "lock", "name": "Lock"}, {"value": "hold", "name": "Hold"}]},
                       {"key": "speed", "name": "Speed", "type": "float", "default": 1.0, "min": 0.5, "max": 2},
                       {"key": "count", "name": "Count", "type": "int", "default": 3, "min": 0, "max": 9},
                       {"key": "trace", "name": "Trace", "type": "bool", "default": false},
                       {"key": "label", "name": "Label", "type": "string", "default": "hi", "max_length": 4}],
          "requires": [{"id": "base-lib", "version": ">=1.1.0"}],
          "conflicts": [{"id": "other-strafe", "reason": "both take L2"}],
          "load": {"after": ["camera"], "before": []})"
        ),
        m,
        error
    ));
    CHECK(error.empty());
    CHECK(m.id == "lock-strafe" && m.version.minor == 2 && m.api_major == 1 && m.api_minor == 0);
    CHECK(m.games.at("rac1").size() == 2);
    CHECK(
        m.settings.size() == 5 && m.settings[0].choices.size() == 2
        && m.settings[0].fallback.s == "lock"
    );
    CHECK(m.requirements.size() == 1 && m.requirements[0].op == ">=");
    CHECK(m.conflicts.size() == 1 && m.conflicts[0].reason == "both take L2");
    CHECK(m.load_after.size() == 1);
}

// A manifest that breaks a rule is refused, with the reason where the player sees one.
void bad_manifests_are_refused() {
    Manifest m;
    std::string error;

    // Refused: a data pack, a newer format, a bad id, a plugin without "api", a bad default, a
    // path out of the mod, an unknown platform, an http homepage.
    CHECK(
        !parse_manifest(R"({"format": 1, "game": "rac1"})", m, error)
        && error.find("data pack") != std::string::npos
    );
    CHECK(
        !parse_manifest(R"({"format": 3})", m, error)
        && error.find("update OpenRAC") != std::string::npos
    );
    CHECK(!parse_manifest(manifest("Bad_Id"), m, error));
    CHECK(!parse_manifest(
        R"({"format": 2, "id": "a", "name": "A", "version": "1.0.0", "games": {"rac1": ["pal"]},
                               "plugin": {"linux-x86_64": "a.so"}})",
        m,
        error
    ));
    CHECK(!parse_manifest(
        manifest(
            "a",
            "1.0.0",
            R"(, "settings": [{"key": "n", "name": "N", "type": "int", "default": 12, "max": 9}])"
        ),
        m,
        error
    ));
    CHECK(!parse_manifest(
        manifest(
            "a",
            "1.0.0",
            R"(, "settings": [{"key": "c", "name": "C", "type": "choice", "default": "x",
                                       "choices": [{"value": "y", "name": "Y"}]}])"
        ),
        m,
        error
    ));
    CHECK(!parse_manifest(
        R"({"format": 2, "id": "a", "name": "A", "version": "1.0.0", "api": "1.0",
                               "games": {"rac1": ["pal"]}, "plugin": {"linux-x86_64": "../a.so"}})",
        m,
        error
    ));
    CHECK(!parse_manifest(
        R"({"format": 2, "id": "a", "name": "A", "version": "1.0.0", "api": "1.0",
                               "games": {"rac1": ["pal"]}, "plugin": {"amiga-68k": "a.so"}})",
        m,
        error
    ));
    CHECK(
        !parse_manifest(manifest("a", "1.0.0", R"(, "homepage": "http://example.org")"), m, error)
    );
    CHECK(!parse_manifest(manifest("a", "1.0.0", "", "1"), m, error));
}

// A full manifest reads into its fields, and a manifest that breaks a rule is refused.
void manifests() {
    a_full_manifest_reads();
    bad_manifests_are_refused();
}

// Each setting type reads with its range and default, and a missing value takes the default.
void settings() {
    Manifest m;
    std::string error;
    CHECK(parse_manifest(
        manifest(
            "a",
            "1.0.0",
            R"(, "settings": [
          {"key": "mode", "name": "Mode", "type": "choice", "default": "lock",
           "choices": [{"value": "lock", "name": "Lock"}, {"value": "hold", "name": "Hold"}]},
          {"key": "count", "name": "Count", "type": "int", "default": 3, "min": 0, "max": 9},
          {"key": "speed", "name": "Speed", "type": "float", "default": 1.0, "min": 0.5, "max": 2},
          {"key": "trace", "name": "Trace", "type": "bool", "default": false}])"
        ),
        m,
        error
    ));
    std::vector<ListEntry> list;
    CHECK(parse_list(
        R"({"format": 1, "mods": [{"id": "a", "enabled": true,
        "settings": {"mode": "hold", "count": 42, "speed": 1.5, "trace": "yes", "other": 1}}]})",
        list,
        error
    ));
    CHECK(list.size() == 1);
    std::vector<std::string> notes;
    const auto values = resolve_settings(m, list[0].settings, notes);
    CHECK(values.at("mode").s == "hold");  // as written
    CHECK(values.at("count").i == 3);      // out of range: the default
    CHECK(values.at("speed").f == 1.5);    // as written
    CHECK(values.at("trace").b == false);  // of the wrong type: the default
    CHECK(notes.size() == 3);              // count, trace, and "other", which is not the mod's
    // Missing values are the defaults, without a note.
    notes.clear();
    const auto defaults = resolve_settings(m, {}, notes);
    CHECK(defaults.at("mode").s == "lock" && defaults.at("count").i == 3 && notes.empty());
}

// A keybind's binds read as a list of names, with no repeat and no more than its count.
void keybind_lists_read() {
    std::string out;
    CHECK(parse_binds("KeyW", 2, out) && out == "KeyW");
    CHECK(parse_binds("KeyW, ArrowUp", 2, out) && out == "KeyW,ArrowUp");
    CHECK(parse_binds("", 2, out) && out.empty());
    CHECK(parse_binds("MouseRight,WheelUp", 2, out) && out == "MouseRight,WheelUp");
    CHECK(!parse_binds("KeyW,KeyW", 2, out));       // twice
    CHECK(!parse_binds("KeyW,KeyA,KeyS", 2, out));  // three
    CHECK(!parse_binds("KeyW,KeyA", 1, out));       // over its "binds"
    CHECK(!parse_binds("W", 2, out));               // not a name of the table
}

// Keybind settings read with their binds, bad ones are refused, and a player's binds are
// normalized or, when there are too many, replaced by the default.
void keybind_settings_read() {
    Manifest m;
    std::string error;
    CHECK(parse_manifest(
        manifest("a", "1.0.0", R"(, "settings": [
          {"key": "jump", "name": "Jump", "type": "keybind", "default": "Space"},
          {"key": "fire", "name": "Fire", "type": "keybind", "default": "MouseLeft,KeyF", "binds": 2},
          {"key": "pause", "name": "Pause", "type": "keybind", "default": "Escape", "binds": 1}])"),
        m,
        error
    ));
    CHECK(
        m.settings.size() == 3 && m.settings[0].type == SettingType::Keybind
        && m.settings[2].binds == 1
    );
    CHECK(!parse_manifest(
        manifest("a", "1.0.0", R"(, "settings": [
          {"key": "jump", "name": "Jump", "type": "keybind", "default": "Spacebar"}])"),
        m,
        error
    ));
    CHECK(!parse_manifest(
        manifest("a", "1.0.0", R"(, "settings": [
          {"key": "jump", "name": "Jump", "type": "keybind", "default": "Space", "binds": 3}])"),
        m,
        error
    ));
    CHECK(!parse_manifest(
        manifest("a", "1.0.0", R"(, "settings": [
          {"key": "n", "name": "N", "type": "int", "default": 1, "binds": 1}])"),
        m,
        error
    ));
    CHECK(parse_manifest(
        manifest("a", "1.0.0", R"(, "settings": [
          {"key": "jump", "name": "Jump", "type": "keybind", "default": "Space"},
          {"key": "pause", "name": "Pause", "type": "keybind", "default": "Escape", "binds": 1}])"),
        m,
        error
    ));
    std::vector<ListEntry> list;
    CHECK(parse_list(
        R"({"format": 1, "mods": [{"id": "a", "enabled": true,
        "settings": {"jump": "KeyQ, Digit1", "pause": "KeyP,KeyO"}}]})",
        list,
        error
    ));
    std::vector<std::string> notes;
    const auto values = resolve_settings(m, list[0].settings, notes);
    CHECK(values.at("jump").s == "KeyQ,Digit1");  // as written, normalized
    CHECK(values.at("pause").s == "Escape");      // two where one is taken: the default
    CHECK(notes.size() == 1);
}

// Key bindings (interface 1.2): names of openrac/keys.h, at most `binds` of them, none twice.
void keybinds() {
    keybind_lists_read();
    keybind_settings_read();
}

// Presets read when each value is one its setting takes, and are refused otherwise.
void presets() {
    // A preset fills settings of any type; each value must be one its setting takes.
    const std::string settings = R"(, "settings": [
          {"key": "damage", "name": "Damage", "type": "float", "default": 1.0, "min": 0.25, "max": 4.0},
          {"key": "count", "name": "Count", "type": "int", "default": 3, "min": 1, "max": 30},
          {"key": "mode", "name": "Mode", "type": "choice", "default": "a",
           "choices": [{"value": "a", "name": "A"}, {"value": "b", "name": "B"}]},
          {"key": "chaos", "name": "Chaos", "type": "bool", "default": false},
          {"key": "jump", "name": "Jump", "type": "keybind", "default": "Space"}])";
    const auto with = [&](const std::string& presets) {
        Manifest m;
        std::string error;
        return parse_manifest(
            manifest("a", "1.0.0", settings + R"(, "presets": )" + presets, "1.2"), m, error
        );
    };
    CHECK(with(R"([{"id": "hard", "name": "Hard",
                    "values": {"damage": 2.5, "count": 30, "mode": "b", "chaos": true, "jump": "KeyJ"}},
                   {"id": "default", "name": "Retail", "values": {}}])"));
    {
        // The values are kept, by key, for the port's menu.
        Manifest m;
        std::string error;
        CHECK(parse_manifest(
            manifest(
                "a",
                "1.0.0",
                settings + R"(, "presets": [{"id": "hard", "name": "Hard",
                     "values": {"mode": "b", "jump": "KeyJ"}}])",
                "1.2"
            ),
            m,
            error
        ));
        CHECK(m.presets.size() == 1 && m.presets[0].id == "hard" && m.presets[0].name == "Hard");
        CHECK(
            m.presets[0].values.size() == 2 && m.presets[0].values[0].first == "jump"
            && m.presets[0].values[0].second.s == "KeyJ" && m.presets[0].values[1].second.s == "b"
        );
    }
    CHECK(with("[]"));
    CHECK(!with(R"([{"id": "x", "name": "X", "values": {"damage": 5.0}}])"));   // out of range
    CHECK(!with(R"([{"id": "x", "name": "X", "values": {"count": 1.5}}])"));    // not an integer
    CHECK(!with(R"([{"id": "x", "name": "X", "values": {"mode": "c"}}])"));     // not a choice
    CHECK(!with(R"([{"id": "x", "name": "X", "values": {"chaos": 1}}])"));      // not a bool
    CHECK(!with(R"([{"id": "x", "name": "X", "values": {"jump": "Nope"}}])"));  // not a key
    CHECK(!with(R"([{"id": "x", "name": "X", "values": {"nothing": 1}}])"));    // no such setting
    CHECK(!with(R"([{"id": "X!", "name": "X", "values": {}}])"));
    CHECK(
        !with(R"([{"id": "x", "name": "X", "values": {}}, {"id": "x", "name": "Y", "values": {}}])")
    );
    CHECK(!with(R"({"x": 1})"));
}

// A setting's section heading and description are read.
void sections() {
    // A setting's heading and line under its name are kept; a heading that is not text is refused.
    Manifest m;
    std::string error;
    CHECK(parse_manifest(
        manifest(
            "a",
            "1.0.0",
            R"(, "settings": [
          {"key": "jump", "name": "Jump", "type": "keybind", "default": "Space", "section": "Movement",
           "description": "Cross."},
          {"key": "trace", "name": "Trace", "type": "bool", "default": false}])",
            "1.2"
        ),
        m,
        error
    ));
    CHECK(
        m.settings.size() == 2 && m.settings[0].section == "Movement"
        && m.settings[0].description == "Cross." && m.settings[1].section.empty()
    );
    CHECK(!parse_manifest(
        manifest(
            "a",
            "1.0.0",
            R"(, "settings": [
          {"key": "trace", "name": "Trace", "type": "bool", "default": false, "section": 3}])",
            "1.2"
        ),
        m,
        error
    ));
}

// Compares and writes the values of the speed, switch and keybind settings of preset_helpers'
// manifest `m`: keybinds by their binds in order, numbers exactly, JSON escaped and read back.
void preset_values_compare_and_write(const Manifest& m) {
    const Setting& speed = m.settings[0];
    const Setting& trace = m.settings[1];
    const Setting& jump = m.settings[2];
    std::string error;

    // The same value: keybinds by their binds in order, numbers exactly.
    SettingValue a = jump.fallback;
    SettingValue b = jump.fallback;
    b.s = "Space";
    CHECK(same_value(jump, a, b));
    b.s = "Space,KeyJ";
    CHECK(!same_value(jump, a, b));
    a.s = "KeyJ,Space";
    CHECK(!same_value(jump, a, b));  // the order is the player's
    const SettingValue x = speed.fallback;
    SettingValue y = speed.fallback;
    y.f = 0.5000001;
    CHECK(!same_value(speed, x, y));
    // As JSON: a switch, numbers, text escaped.
    CHECK(setting_literal(trace, trace.fallback) == "false");
    CHECK(setting_literal(speed, speed.fallback) == "0.5");
    SettingValue weird = jump.fallback;
    weird.s = "a\"b\\c\n";
    CHECK(setting_literal(jump, weird) == R"("a\"b\\c\u000a")");
    SettingValue nan = speed.fallback;
    nan.f = std::nan("");
    CHECK(setting_literal(speed, nan) == "0");
    // Read back, a literal is the value it came from.
    json::Value v;
    SettingValue back_again;
    CHECK(json::parse(setting_literal(speed, preset_value(speed, &m.presets[0])), v, error));
    CHECK(setting_value(speed, v, back_again) && back_again.f == 1.0);
}

// The menu's preset helpers apply, compare, cover and write presets as the launcher does.
void preset_helpers() {
    // The port's menu applies and lights the presets as the launcher does (lib/presets.ts).
    Manifest m;
    std::string error;
    CHECK(parse_manifest(
        manifest(
            "a",
            "1.0.0",
            R"(, "settings": [
          {"key": "speed", "name": "Speed", "type": "float", "default": 0.5, "min": 0, "max": 1,
           "step": 0.05},
          {"key": "trace", "name": "Trace", "type": "bool", "default": false},
          {"key": "jump", "name": "Jump", "type": "keybind", "default": "Space", "group": "play"},
          {"key": "back", "name": "Back", "type": "keybind", "default": "Backspace", "step": "x",
           "group": 3}],
          "presets": [{"id": "fast", "name": "Fast", "values": {"speed": 1.0}}])",
            "1.2"
        ),
        m,
        error
    ));
    CHECK(m.settings.size() == 4);
    const Setting& speed = m.settings[0];
    const Setting& trace = m.settings[1];
    const Setting& jump = m.settings[2];
    const Setting& back = m.settings[3];
    // A step and a group are read where they are what the launcher reads, else left out.
    CHECK(speed.step && *speed.step == 0.05 && !trace.step && jump.group == "play");
    CHECK(!back.step && back.group.empty());
    // Covered: every keybind and each setting a preset names; a Trace switch no preset names is
    // not.
    CHECK(preset_covers(speed, m.presets) && preset_covers(jump, m.presets));
    CHECK(!preset_covers(trace, m.presets));
    // A preset's own value, else the default; null is the defaults.
    CHECK(preset_value(speed, &m.presets[0]).f == 1.0);
    CHECK(preset_value(jump, &m.presets[0]).s == "Space");
    CHECK(preset_value(speed, nullptr).f == 0.5);
    preset_values_compare_and_write(m);
}

// The launcher's list reads each mod once, the first entry counting, and refuses a bad list.
void lists() {
    std::vector<ListEntry> list;
    std::string error;
    CHECK(parse_list(
        R"({"format": 1, "mods": [{"id": "a"}, {"id": "b", "enabled": false}, {"id": "a"}]})",
        list,
        error
    ));
    CHECK(list.size() == 2 && list[0].enabled && !list[1].enabled);  // the first "a" counts
    CHECK(!parse_list(R"({"format": 2, "mods": []})", list, error));
    CHECK(!parse_list(R"({"format": 1, "mods": [{"id": "../a"}]})", list, error));
    CHECK(!parse_list("not json", list, error));
}

// A mod loads only on its game, disc, interface and platform, with its files and folder right.
void checks_game_disc_interface_and_platform() {
    // Game, disc, interface version, platform.
    auto d = plan_all({candidate(manifest("a"))});
    CHECK(d.size() == 1 && d[0].load);
    Target ntsc = rac1_pal();
    ntsc.version = "ntsc";
    CHECK(plan_all({candidate(manifest("a"))}, ntsc)[0].load);
    Target other = rac1_pal();
    other.version = "jp";
    d = plan_all({candidate(manifest("a"))}, other);
    CHECK(!d[0].load && d[0].reason.find("not for this disc") != std::string::npos);
    Target rac2 = rac1_pal();
    rac2.game = "rac2";
    CHECK(!plan_all({candidate(manifest("a"))}, rac2)[0].load);
    rac2.version = "ntsc";
    const std::string rac2_native =
        R"({"format": 2, "id": "callback", "name": "Callback", "version": "1.0.0", "api": "1.0", "games": {"rac2": ["ntsc"]}, "hooks": [], "plugin": {")"
        + std::string(platform_key()) + R"(": "lib/callback"}})";
    CHECK(
        plan_all({candidate(rac2_native)}, rac2)[0].load
    );  // native callbacks need no game hook catalogue or script binding
    d = plan_all({candidate(manifest("a", "1.0.0", "", "2.0"))});
    CHECK(!d[0].load && d[0].reason.find("needs interface 2.0") != std::string::npos);
    d = plan_all({candidate(manifest("a", "1.0.0", "", "1.3"))});
    CHECK(!d[0].load && d[0].reason.find("update OpenRAC") != std::string::npos);
    Target newer = rac1_pal();
    newer.api_minor = 4;
    CHECK(plan_all({candidate(manifest("a", "1.0.0", "", "1.3"))}, newer)[0].load);
    Target amiga = rac1_pal();
    amiga.platform = "amiga-68k";
    d = plan_all({candidate(manifest("a"))}, amiga);
    CHECK(!d[0].load && d[0].reason.find("no library for this system") != std::string::npos);
    d = plan({candidate(manifest("a"))}, rac1_pal(), [](const std::string&, const std::string&) {
        return false;
    });
    CHECK(!d[0].load && d[0].reason.find("missing") != std::string::npos);
    d = plan_all({candidate(manifest("a"), "b")});
    CHECK(!d[0].load && d[0].reason.find("folder") != std::string::npos);
    Candidate broken;
    broken.entry.id = "c";
    broken.manifest_error = "its openrac-mod.json: bad";
    d = plan_all({broken});
    CHECK(!d[0].load && d[0].reason == "its openrac-mod.json: bad");
}

// A mod loads only after the mods it requires, at a version that satisfies, and not without them.
void checks_requirements() {
    // Requirements: on, earlier in the list, of a version that satisfies.
    const auto base = candidate(manifest("base", "1.2.0"));

    const auto user = candidate(
        manifest("user", "1.0.0", R"(, "requires": [{"id": "base", "version": ">=1.1.0"}])")
    );
    auto d = plan_all({base, user});

    CHECK(d[0].load && d[1].load);
    d = plan_all({user, base});
    CHECK(!d[0].load && d[0].reason.find("before it") != std::string::npos && d[1].load);
    d = plan_all({user});
    CHECK(!d[0].load && d[0].reason.find("needs mod base") != std::string::npos);
    const auto old = candidate(manifest("base", "1.0.0"));

    d = plan_all({old, user});
    CHECK(!d[1].load && d[1].reason.find(">=1.1.0") != std::string::npos);
    const auto exact = candidate(
        manifest("user", "1.0.0", R"(, "requires": [{"id": "base", "version": "=1.2.0"}])")
    );
    CHECK(plan_all({base, exact})[1].load);
    // A requirement refused for its own reasons takes its dependants with it.
    auto refused = candidate(manifest("base", "1.2.0", "", "2.0"));

    d = plan_all({refused, user});
    CHECK(!d[0].load && !d[1].load);
}

// Of two conflicting mods the later one is refused, unless the other is refused itself.
void checks_conflicts() {
    // Conflicts, from either side; the later one is refused.
    const auto a = candidate(
        manifest("a", "1.0.0", R"(, "conflicts": [{"id": "b", "reason": "both take L2"}])")
    );
    const auto b = candidate(manifest("b"));
    auto d = plan_all({a, b});

    CHECK(d[0].load && !d[1].load && d[1].reason == "conflicts with mod a: both take L2");
    d = plan_all({b, a});
    CHECK(d[0].load && !d[1].load && d[1].reason.find("conflicts with mod b") != std::string::npos);
    // A conflicting mod that is itself refused conflicts with nothing.
    auto a_refused = candidate(manifest("a", "1.0.0", R"(, "conflicts": [{"id": "b"}])", "9.0"));

    d = plan_all({a_refused, b});
    CHECK(!d[0].load && d[1].load);
}

// Load hints give warnings only; they refuse nothing.
void checks_load_hints() {
    // Load hints are warnings only.
    const auto x = candidate(manifest("x", "1.0.0", R"(, "load": {"after": ["y"]})"));
    const auto y = candidate(manifest("y"));
    auto d = plan_all({x, y});

    CHECK(d[0].load && d[0].warnings.size() == 1 && d[1].load);
    d = plan_all({y, x});
    CHECK(d[1].load && d[1].warnings.empty());
}

// The plan loads or refuses each mod by its game, disc, interface, platform, requirements and
// conflicts.
void checks() {
    checks_game_disc_interface_and_platform();
    checks_requirements();
    checks_conflicts();
    checks_load_hints();
}

// Returns a script mod's manifest for rac1's PAL disc at interface `api`; `extra` adds fields.
std::string script(const std::string& extra, const std::string& api = "1.1") {
    return R"({"format": 2, "id": "s", "name": "S", "version": "1.0.0", "type": "script", "api": ")"
           + api + R"(", "games": {"rac1": ["pal"]})" + extra + "}";
}

// A script mod's manifest reads its scripts, and one with bad scripts, a library or the wrong
// interface is refused; script paths stay inside the mod.
void script_manifests_read() {
    Manifest m;
    std::string error;

    CHECK(parse_manifest(script(R"(, "scripts": ["main.luau", "more/other.luau"])"), m, error));
    CHECK(
        m.script && m.scripts.size() == 2 && m.scripts[1] == "more/other.luau" && m.plugin.empty()
    );
    CHECK(!parse_manifest(script(""), m, error));  // no scripts
    CHECK(!parse_manifest(script(R"(, "scripts": [])"), m, error));
    CHECK(error.find("scripts") != std::string::npos);
    CHECK(!parse_manifest(script(R"(, "scripts": ["main.lua"])"), m, error));  // not .luau
    CHECK(
        !parse_manifest(script(R"(, "scripts": ["../main.luau"])"), m, error)
    );  // outside the mod
    CHECK(!parse_manifest(script(R"(, "scripts": ["/main.luau"])"), m, error));
    CHECK(!parse_manifest(script(R"(, "scripts": ["a\\main.luau"])"), m, error));
    CHECK(
        !parse_manifest(script(R"(, "scripts": ["main.luau"])", "1.0"), m, error)
    );  // scripts need 1.1
    CHECK(error.find("1.1") != std::string::npos);
    CHECK(!parse_manifest(
        script(R"(, "scripts": ["main.luau"], "plugin": {"linux-x86_64": "lib/a.so"})"), m, error
    ));
    CHECK(!parse_manifest(
        R"({"format": 2, "id": "s", "name": "S", "version": "1.0.0", "type": "other",
        "games": {"rac1": ["pal"]}})",
        m,
        error
    ));
    CHECK(
        !parse_manifest(manifest("n", "1.0.0", R"(, "scripts": ["main.luau"])"), m, error)
    );  // a native's
    CHECK(parse_manifest(manifest("n", "1.0.0", R"(, "type": "native")"), m, error) && !m.script);
    CHECK(script_path("main.luau") && script_path("lib/util.luau"));
    CHECK(
        !script_path("lib/./util.luau") && !script_path("lib//util.luau")
        && !script_path("c:/x.luau")
    );
}

// The plan: a port with scripts loads a script mod when its files are there, and refuses it
// otherwise.
void script_mods_are_planned() {
    // The plan: a port with scripts loads it when its files are there; one without refuses it; a
    // port of interface 1.0 refuses it for its version.
    Target with = rac1_pal();

    with.api_minor = 1;
    with.scripts = true;
    const Candidate c = candidate(script(R"(, "scripts": ["main.luau"])"));

    CHECK(c.has_manifest);
    auto d = plan({c}, with, [](const std::string&, const std::string& path) {
        return path == "main.luau";
    });
    CHECK(d[0].load);
    d = plan({c}, with, [](const std::string&, const std::string&) { return false; });
    CHECK(!d[0].load && d[0].reason.find("main.luau is missing") != std::string::npos);
    Target without = with;

    without.scripts = false;
    d = plan_all({c}, without);
    CHECK(!d[0].load && d[0].reason.find("runs no scripts") != std::string::npos);
    Target old = with;

    old.api_minor = 0;
    d = plan_all({c}, old);
    CHECK(!d[0].load && d[0].reason.find("update OpenRAC") != std::string::npos);
}

// Script mods (MODS.md, section 11): "type": "script", their "scripts", interface 1.1, no library.
void scripts() {
    script_manifests_read();
    script_mods_are_planned();
}

// This build's platform key is one of the keys a manifest can name.
void platform() {
    const std::string p = platform_key();

    CHECK(
        p == "macos-arm64" || p == "macos-x86_64" || p == "linux-x86_64" || p == "linux-aarch64"
        || p == "windows-x86_64" || p == "windows-arm64" || p == "android-arm64"
    );
}

// ---- The shared cases ----

// Returns the shared cases' file, found from this file's place in the repository (port/tests/), so
// the build needs no setting for it.
std::filesystem::path shared_cases_path() {
    return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "sdk"
           / "tests" / "manifests" / "cases.json";
}

// Returns `text` as a JSON string: the quote, the backslash and the control characters escaped, the
// other bytes as they are (UTF-8).
std::string json_string(std::string_view text) {
    // JSON's control characters are the bytes below a space, which a string may not hold
    // (documented).
    constexpr unsigned char kFirstPrintable = 0x20;
    std::string out = "\"";

    // Each byte is copied, escaped where JSON asks for it.
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);

        // The quote and the backslash take a backslash before them.
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < kFirstPrintable) {
            // A control character is written as \u and its code in four hex digits (documented).
            out += std::format("\\u{:04x}", byte);
        } else {
            out += c;
        }
    }

    return out + "\"";
}

// Returns `v` written as JSON text again, for parse_manifest, which reads text. Members come out in
// key order and numbers in their shortest form; neither changes a verdict, since the port's reader
// keeps members by key and every number as a double.
std::string json_text(const json::Value& v) {
    // A container's items and members are joined by commas, with no space.
    std::string out;

    // Each JSON type has its own form.
    switch (v.type()) {
        case json::Value::Type::Null:  // the literal null
            return "null";
        case json::Value::Type::Bool:  // the literal true or false
            return v.boolean() ? "true" : "false";
        case json::Value::Type::Number:  // the double's shortest form
            return std::format("{}", v.number());
        case json::Value::Type::String:  // quoted and escaped
            return json_string(v.string());
        case json::Value::Type::Array:  // each item in turn
            // Each item after the first is joined by a comma.
            for (const json::Value& item : v.items()) {
                out += (out.empty() ? "" : ",") + json_text(item);
            }

            return "[" + out + "]";
        case json::Value::Type::Object:  // each member in key order
            // Each member after the first is joined by a comma.
            for (const auto& [key, member] : v.members()) {
                out += (out.empty() ? "" : ",") + json_string(key) + ":" + json_text(member);
            }

            return "{" + out + "}";
    }

    return "null";
}

// Returns the port's verdict a shared case expects: its own where the three checks disagree.
bool expected(const json::Value& c) {
    const json::Value& valid = c["valid"];

    // A verdict all three share is a bool; where they disagree, an object holds each one's.
    return valid.type() == json::Value::Type::Bool ? valid.boolean() : valid["port"].boolean();
}

// Returns the shared cases, or null when the file cannot be read (a failed check says so).
json::Value shared_cases() {
    json::Value cases;
    std::string error;
    const bool read = json::parse_file(shared_cases_path().string(), cases, error);

    // Say why the file was not read: a missing file and a broken one are fixed differently.
    if (!read) {
        std::fprintf(stderr, "%s: %s\n", shared_cases_path().string().c_str(), error.c_str());
    }

    CHECK(read);

    return cases;
}

// Every shared id gets the verdict the file gives the port.
void test_shared_ids_keep_their_verdicts() {
    const json::Value cases = shared_cases();

    // A list that is missing reads as empty and would check nothing.
    CHECK(!cases["ids"].items().empty());

    // Each id case is checked against the port's verdict.
    for (const json::Value& c : cases["ids"].items()) {
        const bool valid = valid_id(c["id"].string());

        // Name the id whose verdict moved; the check alone says only that one did.
        if (valid != expected(c)) {
            std::fprintf(
                stderr,
                "shared id \"%s\": expected %s\n",
                c["id"].string().c_str(),
                expected(c) ? "valid" : "invalid"
            );
        }

        CHECK(valid == expected(c));
    }
}

// Every shared manifest gets the verdict the file gives the port.
void test_shared_manifests_keep_their_verdicts() {
    const json::Value cases = shared_cases();

    // A list that is missing reads as empty and would check nothing.
    CHECK(!cases["manifests"].items().empty());

    // Each manifest case is written back to JSON and parsed by the port.
    for (const json::Value& c : cases["manifests"].items()) {
        Manifest m;
        std::string error;
        const bool valid = parse_manifest(json_text(c["manifest"]), m, error);

        // Name the case whose verdict moved, with the port's reason when it refused it.
        if (valid != expected(c)) {
            std::fprintf(
                stderr,
                "shared manifest \"%s\": expected %s (%s)\n",
                c["name"].string().c_str(),
                expected(c) ? "valid" : "invalid",
                valid ? "accepted" : error.c_str()
            );
        }

        CHECK(valid == expected(c));
    }
}

}  // namespace

// A mod's assets folder (MODS.md, section 3): a folder inside the mod.
void assets() {
    Manifest m;
    std::string error;

    CHECK(parse_manifest(manifest("a"), m, error) && m.assets.empty());
    CHECK(
        parse_manifest(manifest("a", "1.0.0", R"(, "assets": "assets")"), m, error)
        && m.assets == "assets"
    );
    CHECK(parse_manifest(manifest("a", "1.0.0", R"(, "assets": "data/levels")"), m, error));

    // Each of these is empty, leaves the mod, is absolute, uses a backslash or a drive, has an
    // empty part, or is not text, so each is refused.
    for (const char* bad :
         {R"("")", R"("../up")", R"("/abs")", R"("a\\b")", R"("c:/x")", R"("a//b")", "1"}) {
        CHECK(
            !parse_manifest(manifest("a", "1.0.0", std::string(R"(, "assets": )") + bad), m, error)
        );
        CHECK(error.find("assets") != std::string::npos);
    }
}

// Returns a mod's manifest for rac1's PAL disc with `fields` after its own.
std::string party_manifest(const std::string& fields) {
    return R"({"format": 2, "id": "a", "name": "A", "version": "1.0.0", "games": {"rac1": ["pal"]},)"
           + fields + "}";
}

// A mod is gameplay to a party unless it says input, cosmetic or solo; a setting is shared unless
// it says own or host; another word is refused.
void party_kinds_read() {
    Manifest m;
    std::string error;
    CHECK(
        parse_manifest(party_manifest(R"("settings": [])"), m, error)
        && m.party == OPENRAC_PARTY_MOD_GAMEPLAY
    );
    Manifest input;
    CHECK(
        parse_manifest(party_manifest(R"("multiplayer": "input")"), input, error)
        && input.party == OPENRAC_PARTY_MOD_INPUT
    );
    Manifest cosmetic;
    CHECK(
        parse_manifest(party_manifest(R"("multiplayer": "cosmetic")"), cosmetic, error)
        && cosmetic.party == OPENRAC_PARTY_MOD_COSMETIC
    );
    Manifest solo;
    CHECK(
        parse_manifest(party_manifest(R"("multiplayer": "solo")"), solo, error)
        && solo.party == OPENRAC_PARTY_MOD_SOLO
    );
    Manifest bad;
    CHECK(!parse_manifest(party_manifest(R"("multiplayer": "party")"), bad, error));
    CHECK(error.find("multiplayer") != std::string::npos);
    Manifest settings;
    CHECK(parse_manifest(
        party_manifest(R"("settings": [
        {"key": "a", "name": "A", "type": "bool", "default": false},
        {"key": "b", "name": "B", "type": "string", "default": "", "multiplayer": "own"},
        {"key": "c", "name": "C", "type": "string", "default": "", "multiplayer": "host"}])"),
        settings,
        error
    ));
    CHECK(settings.settings[0].party == OPENRAC_PARTY_SETTING_SHARED);
    CHECK(settings.settings[1].party == OPENRAC_PARTY_SETTING_OWN);
    CHECK(settings.settings[2].party == OPENRAC_PARTY_SETTING_HOST);
    Manifest bad_setting;
    CHECK(!parse_manifest(
        party_manifest(R"("settings": [
        {"key": "a", "name": "A", "type": "bool", "default": false, "multiplayer": "mine"}])"),
        bad_setting,
        error
    ));
}

// Keys and the player's name are each player's own unless the manifest says otherwise.
void party_own_settings() {
    std::string error;

    // A key and the player's name are each player's own unless the manifest says otherwise: a mod
    // code leaves them out, so a party must not compare them.
    Manifest own;
    CHECK(parse_manifest(
        party_manifest(R"("settings": [
        {"key": "jump", "name": "Jump", "type": "keybind", "default": "KeyA"},
        {"key": "who", "name": "Who", "type": "string", "default": "${player_name}"},
        {"key": "pinned", "name": "Pinned", "type": "keybind", "default": "KeyA", "multiplayer": "host"},
        {"key": "word", "name": "Word", "type": "string", "default": "x"}])"),
        own,
        error
    ));
    CHECK(own.settings[0].party == OPENRAC_PARTY_SETTING_OWN);
    CHECK(own.settings[1].party == OPENRAC_PARTY_SETTING_OWN);
    CHECK(own.settings[2].party == OPENRAC_PARTY_SETTING_HOST);
    CHECK(own.settings[3].party == OPENRAC_PARTY_SETTING_SHARED);
}

// What a mod and a setting are to a party (interface 1.14): gameplay and shared unless they say.
void party() {
    party_kinds_read();
    party_own_settings();
}

// A mod for several games (openrac-mods docs/MULTI_GAME.md): it loads in each game it names, and a
// setting for some of them is its default in the others, whatever the list says.
void several_games() {
    const std::string text =
        R"({"format": 2, "id": "both", "name": "Both", "version": "1.0.0", "api": "1.0",
        "games": {"rac1": ["pal", "ntsc"], "rac2": ["ntsc", "pal", "ntsc2"]},
        "plugin": {"macos-arm64": "lib/a.dylib", "macos-x86_64": "lib/a.dylib", "linux-x86_64": "lib/a.so",
                   "linux-aarch64": "lib/a.so", "windows-x86_64": "lib/a.dll", "windows-arm64": "lib/a.dll"},
        "hooks": ["rac1.player.take_damage", "rac2.player.take_damage"],
        "settings": [{"key": "count", "name": "Count", "type": "float", "default": 1.0, "games": ["rac1"]},
                     {"key": "damage", "name": "Damage", "type": "float", "default": 1.0}]})";
    Manifest m;
    std::string error;
    CHECK(parse_manifest(text, m, error));
    CHECK(m.games.size() == 2 && m.settings[0].games == std::vector<std::string>{"rac1"});
    CHECK(setting_for_game(m.settings[0], "rac1") && !setting_for_game(m.settings[0], "rac2"));
    CHECK(setting_for_game(m.settings[1], "rac2"));
    Target rac2 = rac1_pal();
    rac2.game = "rac2";
    rac2.version = "ntsc2";
    CHECK(plan_all({candidate(text)}, rac2).at(0).load);
    CHECK(plan_all({candidate(text)}).at(0).load);
    rac2.version = "jp";
    CHECK(!plan_all({candidate(text)}, rac2).at(0).load);
    std::vector<ListEntry> list;
    CHECK(parse_list(
        R"({"format": 1, "mods": [{"id": "both", "settings": {"count": 2.0, "damage": 2.0}}]})",
        list,
        error
    ));
    std::vector<std::string> notes;
    auto values = resolve_settings(m, list[0].settings, notes, "rac2");
    CHECK(values.at("count").f == 1.0 && values.at("damage").f == 2.0 && notes.empty());
    values = resolve_settings(m, list[0].settings, notes, "rac1");
    CHECK(values.at("count").f == 2.0 && values.at("damage").f == 2.0);

    // "games" of a setting names the mod's games only, and at least one.
    for (const char* only : {R"([])", R"(["rac3"])", R"("rac1")"}) {
        std::string bad = text;
        bad.replace(bad.find(R"(["rac1"]})"), 8, only);
        CHECK(!parse_manifest(bad, m, error));
    }
}

// ---- Characterisation of the checks before the conventions pass ----
//
// The tests below pin today's error texts, the order of the checks and the plan's reasons, as read
// from mod_manifest.cpp before its long functions are split (CODING_CONVENTIONS.md, section 24.2).
// An expected text is the format string of the check that refuses, filled in by hand.

namespace {

// One refusal: a document and the error it gets.
struct Refusal {
    std::string text;   // The document.
    std::string error;  // The error it gets.
};

// Returns parse_manifest's error for `text`, or "accepted" when it reads.
std::string manifest_error(const std::string& text) {
    Manifest m;
    std::string error;
    return parse_manifest(text, m, error) ? "accepted" : error;
}

// Checks that each case gets its error, and prints the one it got when it does not.
void check_refusals(const std::vector<Refusal>& cases) {
    // Each case on its own, so a failure names its document.
    for (const Refusal& c : cases) {
        const std::string got = manifest_error(c.text);
        CHECK(got == c.error);

        // A mismatch prints both, for the reader of the test's output.
        if (got != c.error) {
            std::fprintf(
                stderr,
                "  for %s\n  got  %s\n  want %s\n",
                c.text.c_str(),
                got.c_str(),
                c.error.c_str()
            );
        }
    }
}

// A manifest of format 2 with only the members `fields` adds after "format".
std::string head(const std::string& fields) {
    return R"({"format": 2)" + fields + "}";
}

// A manifest with the required strings and rac1's PAL disc, no library and no "api", and `fields`.
std::string bare(const std::string& fields) {
    return R"({"format": 2, "id": "a", "name": "A", "version": "1.0.0", "games": {"rac1": ["pal"]})"
           + fields + "}";
}

// A manifest of `manifest` with one setting, `setting`.
std::string with_setting(const std::string& setting) {
    return manifest("a", "1.0.0", R"(, "settings": [)" + setting + "]");
}

// The top level is checked in its order: the shape, "format", the strings, the id, the version,
// the homepage, the games, each with its own text.
void test_top_level_refusals_keep_their_texts() {
    check_refusals({
        {"[]", "the manifest is not a JSON object"},
        {R"({"format": "2"})", R"("format" is missing)"},
        {R"({"format": 2.5})", R"("format" is missing)"},
        {R"({"format": 1})",
         "a format-1 manifest is a data pack (extractor/MODDING.md), not a native mod"},
        {R"({"format": 3})", "format 3 is not known to this OpenRAC (it reads 2): update OpenRAC"},
        {head(""), R"("id" must be a non-empty string)"},
        {head(R"(, "id": "a")"), R"("name" must be a non-empty string)"},
        {head(R"(, "id": "a", "name": "A", "version": "")"),
         R"("version" must be a non-empty string)"},
        {head(R"(, "id": "a", "name": "A", "version": "1.0.0", "author": 3)"),
         R"("author" must be a string)"},
        {head(R"(, "id": "a", "name": "A", "version": "1.0.0", "license": [])"),
         R"("license" must be a string)"},
        {head(R"(, "id": "Bad", "name": "A", "version": "1.0")"),
         R"(id "Bad" may hold only a-z, 0-9 and single hyphens, at most 64 characters)"},
        {head(R"(, "id": "a", "name": "A", "version": "1.0", "homepage": "http://x")"),
         R"(version "1.0" is not MAJOR.MINOR.PATCH)"},
        {head(R"(, "id": "a", "name": "A", "version": "1.0.0", "homepage": "http://x")"),
         R"("homepage" must be an https:// address)"},
        {head(R"(, "id": "a", "name": "A", "version": "1.0.0")"),
         R"("games" must name at least one game)"},
        {head(R"(, "id": "a", "name": "A", "version": "1.0.0", "games": {})"),
         R"("games" must name at least one game)"},
        {head(R"(, "id": "a", "name": "A", "version": "1.0.0", "games": {"rac1": []})"),
         R"("games": rac1 must list its versions (discs))"},
        // id_list's own text is replaced by the games' one.
        {head(R"(, "id": "a", "name": "A", "version": "1.0.0", "games": {"rac1": "pal"})"),
         R"("games": rac1 must list its versions (discs))"},
    });
}

// A library map and its interface: the platform words, a path inside the mod, "api" as two plain
// numbers, and "api" required by a library.
void test_plugin_and_api_refusals_keep_their_texts() {
    const std::string path_error =
        R"("plugin": linux-x86_64's library must be a path inside the mod, with /)";
    const std::string api_error = R"("api" is MAJOR.MINOR, as "1.0")";
    check_refusals({
        {bare(R"(, "plugin": {})"), R"("plugin" must map platforms to libraries)"},
        {bare(R"(, "plugin": "a.so")"), R"("plugin" must map platforms to libraries)"},
        {bare(R"(, "plugin": {"amiga-68k": "a.so"})"), R"("plugin": unknown platform "amiga-68k")"},
        {bare(R"(, "plugin": {"linux-x86_64": ""})"), path_error},
        {bare(R"(, "plugin": {"linux-x86_64": 3})"), path_error},
        {bare(R"(, "plugin": {"linux-x86_64": "/a.so"})"), path_error},
        {bare(R"(, "plugin": {"linux-x86_64": "lib\\a.so"})"), path_error},
        // Pinned as found: two dots anywhere in the path refuse it, inside a name too.
        {bare(R"(, "plugin": {"linux-x86_64": "lib/a..b.so"})"), path_error},
        {bare(R"(, "plugin": {"linux-x86_64": "a.so"})"),
         R"(a mod with a "plugin" must say which "api" it was built for)"},
        {bare(R"(, "api": "1")"), api_error},
        {bare(R"(, "api": 1.0)"), api_error},
        {bare(R"(, "api": "01.0")"), api_error},
        {bare(R"(, "api": "1.00")"), api_error},
        {bare(R"(, "api": "1.-1")"), api_error},
        {bare(R"(, "api": "1.0.0")"), api_error},
        {bare(R"(, "api": "1234567890.0")"), api_error},  // ten digits: over the nine an int holds
        // A manifest with neither library nor scripts reads; the plan refuses it.
        {bare(R"(, "api": "1.0")"), "accepted"},
    });
}

// A script mod's checks, in their order: "type", scripts on a native mod, a library, "api", its
// version, the list, each path.
void test_script_refusals_keep_their_texts() {
    check_refusals({
        {bare(R"(, "type": 3)"), R"("type" is "native" or "script")"},
        {bare(R"(, "type": "lua")"), R"("type" is "native" or "script")"},
        {bare(R"(, "scripts": [])"), R"("scripts" are for a mod of "type": "script")"},
        {bare(R"(, "type": "script", "api": "1.1", "plugin": {"linux-x86_64": "a.so"})"),
         R"(a script mod has no "plugin")"},
        {bare(R"(, "type": "script")"),
         R"(a script mod must say which "api" it was written for (1.1 or later))"},
        {bare(R"(, "type": "script", "api": "1.0")"),
         R"(script mods need interface 1.1 or later ("api": "1.1"))"},
        {bare(R"(, "type": "script", "api": "1.1")"),
         R"(a script mod must list its "scripts" ("main.luau", ...))"},
        {bare(R"(, "type": "script", "api": "1.1", "scripts": [3])"),
         R"("scripts": "" must be a .luau file inside the mod, with /)"},
        {bare(R"(, "type": "script", "api": "1.1", "scripts": ["../m.luau"])"),
         R"("scripts": "../m.luau" must be a .luau file inside the mod, with /)"},
        // Pinned as found: the 1.1 floor is checked on major 1 only, so 2.0 reads (the plan refuses
        // it).
        {bare(R"(, "type": "script", "api": "2.0", "scripts": ["m.luau"])"), "accepted"},
        // A library without "api" is refused before "type" is read.
        {bare(R"(, "type": "script", "plugin": {"linux-x86_64": "a.so"})"),
         R"(a mod with a "plugin" must say which "api" it was built for)"},
    });
}

// The optional members after the scripts, each with its own text.
void test_optional_member_refusals_keep_their_texts() {
    check_refusals({
        {bare(R"(, "hooks": "x")"), R"("hooks" must be a list)"},
        {bare(R"(, "hooks": [""])"), R"("hooks" must hold names)"},
        {bare(R"(, "reads_games": "rac2")"),
         R"("reads_games" must be a list of game ids ("rac2"))"},
        {bare(R"(, "reads_games": ["rac_2"])"),
         R"("reads_games" must hold game ids ("rac1", "rac2", ...))"},
        {bare(R"(, "assets": "../a")"),
         R"("assets" must be a folder inside the mod, with / ("assets"))"},
        {bare(R"(, "touch": "touch.txt")"),
         R"("touch" must be a .json file inside the mod, with / ("touch.json"))"},
        {bare(R"(, "touch": "../touch.json")"),
         R"("touch" must be a .json file inside the mod, with / ("touch.json"))"},
        {bare(R"(, "multiplayer": 3)"),
         R"("multiplayer" must be gameplay, input, cosmetic or solo)"},
        {bare(R"(, "settings": {})"), R"("settings" must be a list)"},
        {bare(R"(, "requires": {})"), R"("requires" must be a list)"},
        {bare(R"(, "requires": [{"id": "B"}])"),
         R"(each of "requires" is {"id", "version"} with a mod's id)"},
        {bare(R"(, "requires": [{"id": "b", "version": "1.0.0"}])"),
         R"(requires "b": "version" is ">=X.Y.Z" or "=X.Y.Z")"},
        {bare(R"(, "requires": [{"id": "b", "version": ">=1.0"}])"),
         R"(requires "b": "version" is ">=X.Y.Z" or "=X.Y.Z")"},
        {bare(R"(, "conflicts": {})"), R"("conflicts" must be a list)"},
        {bare(R"(, "conflicts": [{"id": "B"}])"),
         R"(each of "conflicts" is {"id", "reason"} with a mod's id)"},
        {bare(R"(, "load": [])"), R"("load" is {"after": [...], "before": [...]})"},
        {bare(R"(, "load": {"after": "b"})"), R"("load.after" must be a list)"},
        {bare(R"(, "load": {"before": [3]})"), R"("load.before" must hold names)"},
        // "hooks" is read before "settings", so a manifest broken in both names the hooks.
        {bare(R"(, "hooks": "x", "settings": {})"), R"("hooks" must be a list)"},
    });
}

// The optional members that read are kept as written: games read, assets, touch, hooks, the
// requirements' operators, the conflicts' reasons and the load hints.
void test_optional_members_are_kept() {
    Manifest m;
    std::string error;
    CHECK(parse_manifest(
        bare(R"(, "reads_games": ["rac2", "Rac-3"], "assets": "data/a", "touch": "pad/touch.json",
        "hooks": ["H1", "H2"], "requires": [{"id": "b"}, {"id": "c", "version": "=1.2.3"},
        {"id": "d", "version": ">=0.1.0"}], "conflicts": [{"id": "e"}, {"id": "f", "reason": 3},
        {"id": "g", "reason": "why"}], "load": {"before": ["h"]})"),
        m,
        error
    ));
    CHECK((m.reads_games == std::vector<std::string>{"rac2", "Rac-3"}));
    CHECK(m.assets == "data/a" && m.touch == "pad/touch.json");
    CHECK((m.hooks == std::vector<std::string>{"H1", "H2"}));
    CHECK(m.requirements.size() == 3 && m.requirements[0].op.empty());
    CHECK(m.requirements[1].op == "=" && m.requirements[1].version.patch == 3);
    CHECK(m.requirements[2].op == ">=" && m.requirements[2].version.minor == 1);
    // A reason left out or not a string is empty.
    CHECK(
        m.conflicts.size() == 3 && m.conflicts[0].reason.empty() && m.conflicts[1].reason.empty()
    );
    CHECK(m.conflicts[2].reason == "why");
    CHECK(m.load_after.empty() && (m.load_before == std::vector<std::string>{"h"}));
    // With no "api" and no library, the manifest has no interface.
    CHECK(!m.has_api && m.api_major == 0 && m.plugin.empty() && !m.script);
}

// "vulkan_device" counts from interface 1.4 on a native mod; "vulkan_queue" is a native mod's of
// 1.20 or later, which needs it with the device.
void test_vulkan_declarations_follow_the_interface() {
    const auto native = [](const std::string& api, const std::string& extra) {
        return manifest("a", "1.0.0", extra, api);
    };
    const std::string queue_error =
        R"("vulkan_queue" must be a boolean on a native mod targeting interface 1.20 )"
        "or later";
    Manifest m;
    std::string error;
    CHECK(parse_manifest(native("1.4", R"(, "vulkan_device": true)"), m, error));
    CHECK(m.vulkan_device && !m.vulkan_queue);
    // Before 1.4 the member is read as off.
    CHECK(
        parse_manifest(native("1.3", R"(, "vulkan_device": true)"), m, error) && !m.vulkan_device
    );
    CHECK(
        parse_manifest(native("1.20", R"(, "vulkan_device": true, "vulkan_queue": true)"), m, error)
    );
    CHECK(m.vulkan_device && m.vulkan_queue);
    CHECK(
        parse_manifest(native("1.20", R"(, "vulkan_queue": false)"), m, error) && !m.vulkan_queue
    );
    check_refusals({
        {native("1.20", R"(, "vulkan_device": true)"),
         R"("vulkan_device" requires "vulkan_queue": true from interface 1.20)"},
        {native("1.20", R"(, "vulkan_device": true, "vulkan_queue": false)"),
         R"("vulkan_device" requires "vulkan_queue": true from interface 1.20)"},
        {native("1.19", R"(, "vulkan_queue": true)"), queue_error},
        {native("1.20", R"(, "vulkan_queue": 1)"), queue_error},
        {bare(R"(, "api": "1.20", "vulkan_queue": false)"), queue_error},
    });
}

// Each check of one setting, in its order, with its own text.
void test_setting_refusals_keep_their_texts() {
    check_refusals({
        {with_setting("3"), "each setting must be an object"},
        {with_setting("{}"), R"("key" must be a non-empty string)"},
        {with_setting(R"({"key": "k"})"), R"("name" must be a non-empty string)"},
        {with_setting(R"({"key": "k", "name": "N", "description": 3})"),
         R"("description" must be a string)"},
        {with_setting(R"({"key": "k", "name": "N", "section": 3})"),
         R"("section" must be a string)"},
        // The key's form is checked before the type is read.
        {with_setting(R"({"key": "K", "name": "N"})"),
         R"(setting key "K" may hold only a-z, 0-9 and _)"},
        {with_setting(R"({"key": "k", "name": "N", "multiplayer": "x"})"),
         R"(setting "k": "multiplayer" must be own or host)"},
        {with_setting(R"({"key": "k", "name": "N", "games": []})"),
         R"(setting "k": "games" must list one or more of the mod's games)"},
        {with_setting(R"({"key": "k", "name": "N"})"), R"("type" must be a non-empty string)"},
        {with_setting(R"({"key": "k", "name": "N", "type": "list"})"),
         R"(setting "k": unknown type "list")"},
        {with_setting(R"({"key": "k", "name": "N", "type": "bool", "min": 0})"),
         R"(setting "k": "min" is for a number)"},
        {with_setting(R"({"key": "k", "name": "N", "type": "int", "max": "9"})"),
         R"(setting "k": "max" is for a number)"},
        {with_setting(R"({"key": "k", "name": "N", "type": "int", "min": 5, "max": 1})"),
         R"(setting "k": min is above max)"},
        {with_setting(
             R"({"key": "k", "name": "N", "type": "choice", "choices": [{"value": "a", "name": "A"}]})"
         ),
         R"(setting "k": a choice needs two or more "choices")"},
        {with_setting(
             R"({"key": "k", "name": "N", "type": "choice", "choices": [{"value": "a"}, {"value": "b"}]})"
         ),
         R"(setting "k": each choice is {"value", "name"})"},
        {with_setting(R"({"key": "k", "name": "N", "type": "int", "max_length": 3})"),
         R"(setting "k": "max_length" is a count, for a string)"},
        {with_setting(R"({"key": "k", "name": "N", "type": "string", "max_length": -1})"),
         R"(setting "k": "max_length" is a count, for a string)"},
        {with_setting(R"({"key": "k", "name": "N", "type": "keybind", "binds": 0})"),
         R"(setting "k": "binds" is 1 or 2, for a keybind)"},
        // Pinned as found: the article is "a" before every type's name.
        {with_setting(R"({"key": "k", "name": "N", "type": "int", "default": "x"})"),
         R"(setting "k": "default" must be a int within its limits)"},
        {with_setting(R"({"key": "k", "name": "N", "type": "choice", "default": "c",
            "choices": [{"value": "a", "name": "A"}, {"value": "b", "name": "B"}]})"),
         R"(setting "k": "default" must be a choice within its limits)"},
    });
}

// The checks across a mod's settings: a key once, and "games" among the mod's.
void test_settings_list_refusals_keep_their_texts() {
    const std::string k = R"({"key": "k", "name": "N", "type": "bool", "default": false)";
    check_refusals({
        {with_setting(k + "}, " + k + "}"), R"(setting "k" is declared twice)"},
        {with_setting(k + R"(, "games": ["rac3"]})"),
         R"(setting "k": "games" names rac3, which "games" of the mod does not)"},
    });
}

}  // namespace

namespace {

// A setting's read limits, choice names, string cap and binds are kept as written.
void test_setting_members_are_kept() {
    Manifest m;
    std::string error;
    CHECK(parse_manifest(
        manifest("a", "1.0.0", R"(, "settings": [
          {"key": "n", "name": "N", "type": "float", "default": 1, "min": -2, "max": 3.5},
          {"key": "c", "name": "C", "type": "choice", "default": "b",
           "choices": [{"value": "a", "name": "Ay"}, {"value": "b", "name": "Bee"}]},
          {"key": "s", "name": "S", "type": "string", "default": "long text", "max_length": 0},
          {"key": "j", "name": "J", "type": "keybind", "default": "KeyA"}])"),
        m,
        error
    ));
    CHECK(m.settings.size() == 4);
    CHECK(m.settings[0].min == -2.0 && m.settings[0].max == 3.5 && m.settings[0].fallback.f == 1.0);
    CHECK((m.settings[1].choices == std::vector<std::string>{"a", "b"}));
    CHECK((m.settings[1].choice_names == std::vector<std::string>{"Ay", "Bee"}));
    // A cap of 0 is no cap, so a default of any length reads.
    CHECK(m.settings[2].max_length == 0 && m.settings[2].fallback.s == "long text");
    // Binds left out: two (the header's default).
    CHECK(m.settings[3].binds == 2 && m.settings[3].fallback.s == "KeyA");
}

// Each check of the presets, with its own text.
void test_preset_refusals_keep_their_texts() {
    const std::string settings = R"(, "settings": [
        {"key": "count", "name": "Count", "type": "int", "default": 3, "min": 1, "max": 30}])";
    const auto with = [&](const std::string& presets) {
        return manifest("a", "1.0.0", settings + R"(, "presets": )" + presets, "1.2");
    };
    const std::string shape_error = R"(each preset is {"id", "name", "values": {...}})";
    check_refusals({
        {with("{}"), R"("presets" must be a list)"},
        {with("[3]"), shape_error},
        {with(R"([{"id": "x", "name": "X"}])"), shape_error},
        {with(R"([{"name": "X", "values": {}}])"), R"("id" must be a non-empty string)"},
        {with(R"([{"id": "x", "values": {}}])"), R"("name" must be a non-empty string)"},
        {with(R"([{"id": "X", "name": "X", "values": {}}])"),
         R"(preset "X": its id is not a-z, 0-9 and _, is there twice, or it has no name)"},
        {with(
             R"([{"id": "x", "name": "X", "values": {}}, {"id": "x", "name": "Y", "values": {}}])"
         ),
         R"(preset "x": its id is not a-z, 0-9 and _, is there twice, or it has no name)"},
        {with(R"([{"id": "x", "name": "X", "values": {"nothing": 1}}])"),
         R"(preset "x": "nothing" is not a setting of the mod)"},
        {with(R"([{"id": "x", "name": "X", "values": {"count": 1.5}}])"),
         R"(preset "x": its count is not a value of setting "count")"},
    });
}

// Pinned as found: parse_manifest does not clear `error` first, and the presets' and "load"'s
// shape checks keep an error already there, so a caller's old text comes back for them.
void test_an_old_error_survives_two_shape_refusals() {
    Manifest m;
    std::string error = "an older error";
    CHECK(!parse_manifest(bare(R"(, "presets": [3])"), m, error) && error == "an older error");
    error = "an older error";
    CHECK(!parse_manifest(bare(R"(, "load": [])"), m, error) && error == "an older error");
    // Another check sets its own text whatever was there.
    error = "an older error";
    CHECK(
        !parse_manifest(bare(R"(, "hooks": "x")"), m, error) && error == R"("hooks" must be a list)"
    );
    // A manifest that reads leaves the old text as it was.
    error = "an older error";
    CHECK(parse_manifest(bare(""), m, error) && error == "an older error");
}

// The list's checks, each with its own text.
void test_list_refusals_keep_their_texts() {
    std::vector<ListEntry> list;
    std::string error;
    const auto refused = [&](const std::string& text, const std::string& want) {
        const bool ok = !parse_list(text, list, error) && error == want;
        CHECK(ok);

        // A mismatch prints what came back.
        if (!ok) {
            std::fprintf(stderr, "  for %s\n  got  %s\n", text.c_str(), error.c_str());
        }
    };
    refused("[]", R"(the list has no "format")");
    refused(R"({"format": "1"})", R"(the list has no "format")");
    refused(R"({"format": 1.5})", R"(the list has no "format")");
    // The format is a double, written in its shortest form.
    refused(
        R"({"format": 2, "mods": []})",
        "the list is of format 2 (this OpenRAC reads 1): update OpenRAC"
    );
    refused(R"({"format": 1})", R"("mods" must be a list)");
    refused(
        R"({"format": 1, "mods": [3]})",
        R"(each of "mods" is {"id", "enabled", "settings"} with a mod's id)"
    );
    refused(
        R"({"format": 1, "mods": [{"id": 3}]})",
        R"(each of "mods" is {"id", "enabled", "settings"} with a mod's id)"
    );
}

// Pinned as found: a list refused at an entry keeps the entries read before it.
void test_a_refused_list_keeps_the_entries_before() {
    std::vector<ListEntry> list;
    std::string error;
    CHECK(!parse_list(R"({"format": 1, "mods": [{"id": "a"}, {"id": "B"}]})", list, error));
    CHECK(list.size() == 1 && list[0].id == "a");
    // A list refused before its entries is emptied.
    CHECK(!parse_list(R"({"format": 2})", list, error) && list.empty());
}

// An entry is on unless "enabled" is false or not a bool; settings that are no object are none;
// the first of two entries of one id is kept with its settings.
void test_list_entries_read_as_written() {
    std::vector<ListEntry> list{ListEntry{"old", true, {}}};
    std::string error;
    CHECK(parse_list(
        R"({"format": 1, "mods": [{"id": "a", "enabled": null}, {"id": "b", "enabled": "yes"},
            {"id": "c", "settings": [1]}, {"id": "d", "settings": {"k": 1}}, {"id": "d", "settings": {"k": 2}},
            {"id": "e", "enabled": true}]})",
        list,
        error
    ));
    // The vector's old entry is gone: a, b, c, d and e in their order.
    CHECK(list.size() == 5 && list[0].id == "a" && list[4].id == "e");
    CHECK(list[0].enabled && !list[1].enabled && list[2].enabled && list[4].enabled);
    CHECK(list[2].settings.empty());
    CHECK(list[3].settings.size() == 1 && list[3].settings.at("k").number() == 1.0);
}

// A target of interface 1.0 on this system with no scripts, for the plan's reasons.
Target plain_target() {
    return {"rac1", "pal", platform_key(), 1, 0, false};
}

// A native mod with only this system's library, at lib/x.bin, for `api`.
std::string native_here(
    const std::string& id, const std::string& api = "1.0", const std::string& extra = ""
) {
    return R"({"format": 2, "id": ")" + id + R"(", "name": "N", "version": "1.0.0", "api": ")" + api
           + R"(", "games": {"rac1": ["pal"]}, "plugin": {")" + platform_key()
           + R"(": "lib/x.bin"})" + extra + "}";
}

// Returns the plan's reason for a list of one mod, `c`, on `target`; files are all there.
std::string reason_of(const Candidate& c, const Target& target = plain_target()) {
    return plan({c}, target, [](const std::string&, const std::string&) { return true; })
        .at(0)
        .reason;
}

}  // namespace

namespace {

// Each check of the plan for one mod gives its own reason.
void test_plan_reasons_keep_their_texts() {
    Candidate unread;
    unread.entry.id = "a";
    CHECK(reason_of(unread) == "its openrac-mod.json cannot be read");
    CHECK(
        reason_of(candidate(native_here("a"), "b"))
        == R"(its manifest's id is "a", not its folder's)"
    );
    Target rac2 = plain_target();
    rac2.game = "rac2";
    CHECK(reason_of(candidate(native_here("a")), rac2) == "it is not for this game (rac2)");
    Target jp = plain_target();
    jp.version = "jp";
    CHECK(reason_of(candidate(native_here("a")), jp) == "it is not for this disc (rac1/jp)");
    CHECK(
        reason_of(candidate(bare(R"(, "api": "1.0")")))
        == "it has no library: data mods are packs (extractor/MODDING.md)"
    );
    const std::string script =
        bare(R"(, "type": "script", "api": "1.1", "scripts": ["s1.luau", "s2.luau"])");
    CHECK(reason_of(candidate(script)) == "this OpenRAC runs no scripts for rac1");
    CHECK(
        reason_of(candidate(native_here("a", "2.0"))) == "needs interface 2.0; this OpenRAC has 1.0"
    );
    CHECK(
        reason_of(candidate(native_here("a", "1.3")))
        == "needs interface 1.3; this OpenRAC has 1.0: update OpenRAC"
    );
    Target amiga = plain_target();
    amiga.platform = "amiga-68k";
    CHECK(
        reason_of(candidate(native_here("a")), amiga)
        == "it has no library for this system (amiga-68k)"
    );
    // The files: the library, and the first script that is missing.
    const auto none = [](const std::string&, const std::string&) {
        return false;
    };
    CHECK(
        plan({candidate(native_here("a"))}, plain_target(), none).at(0).reason
        == "its library lib/x.bin is missing"
    );
    Target scripts = plain_target();
    scripts.api_minor = 1;
    scripts.scripts = true;
    const auto first_only = [](const std::string&, const std::string& path) {
        return path == "s1.luau";
    };
    CHECK(
        plan({candidate(script)}, scripts, first_only).at(0).reason
        == "its script s2.luau is missing"
    );
}

// The first failed check gives the reason: folder, game, library, scripts, then the interface,
// the major number before the minor; a refused mod's files are not asked for.
void test_plan_checks_run_in_their_order() {
    Target rac2 = plain_target();
    rac2.game = "rac2";
    CHECK(
        reason_of(candidate(native_here("a", "2.0"), "b"), rac2)
        == R"(its manifest's id is "a", not its folder's)"
    );
    CHECK(reason_of(candidate(native_here("a", "2.0")), rac2) == "it is not for this game (rac2)");
    CHECK(
        reason_of(candidate(bare(R"(, "api": "2.0")")))
        == "it has no library: data mods are packs (extractor/MODDING.md)"
    );
    Target old = plain_target();
    old.api_minor = 0;
    CHECK(
        reason_of(
            candidate(bare(R"(, "type": "script", "api": "1.1", "scripts": ["s.luau"])")), old
        )
        == "this OpenRAC runs no scripts for rac1"
    );
    CHECK(
        reason_of(candidate(native_here("a", "2.5"))) == "needs interface 2.5; this OpenRAC has 1.0"
    );
    int asked = 0;
    std::vector<std::string> paths;
    const auto count = [&](const std::string& id, const std::string& path) {
        ++asked;
        paths.push_back(id + ":" + path);
        return true;
    };
    plan({candidate(native_here("a", "2.0")), candidate(native_here("b"))}, plain_target(), count);
    // Only b, the mod that passed the checks before the files, is asked for its library.
    CHECK(asked == 1 && paths.at(0) == "b:lib/x.bin");
}

// A requirement names the mod, the version wanted, or the move that would satisfy it.
void test_plan_requirement_reasons_keep_their_texts() {
    const auto base = candidate(manifest("base", "1.3.0"));
    const auto needs = [](const std::string& version) {
        return candidate(
            manifest("user", "1.0.0", R"(, "requires": [{"id": "base")" + version + "}]")
        );
    };
    CHECK(plan_all({needs("")})[0].reason == "needs mod base");
    CHECK(plan_all({needs(R"(, "version": ">=1.1.0")")})[0].reason == "needs mod base >=1.1.0");
    CHECK(
        plan_all({needs(""), base})[0].reason
        == "needs mod base to load before it: move it below base"
    );
    CHECK(plan_all({base, needs(R"(, "version": "=1.2.0")")})[1].reason == "needs mod base =1.2.0");
    // A refused mod above it does not load: the requirement is named as missing.
    const auto refused = candidate(manifest("base", "1.3.0", "", "2.0"));
    CHECK(
        plan_all({refused, needs(R"(, "version": ">=1.1.0")")})[1].reason
        == "needs mod base >=1.1.0"
    );
    // Pinned as found: a refused mod below still gets the move advice.
    CHECK(
        plan_all({needs(""), refused})[0].reason
        == "needs mod base to load before it: move it below base"
    );
    // Of two unmet requirements the first is named.
    const auto two =
        candidate(manifest("user", "1.0.0", R"(, "requires": [{"id": "b"}, {"id": "c"}])"));
    CHECK(plan_all({two})[0].reason == "needs mod b");
}

// A conflict is named with its reason when it has one; the later mod's own entry comes first.
void test_plan_conflict_reasons_keep_their_texts() {
    const auto a =
        candidate(manifest("a", "1.0.0", R"(, "conflicts": [{"id": "b", "reason": "from a"}])"));
    const auto b =
        candidate(manifest("b", "1.0.0", R"(, "conflicts": [{"id": "a", "reason": "from b"}])"));
    const auto plain_a = candidate(manifest("a", "1.0.0", R"(, "conflicts": [{"id": "b"}])"));
    CHECK(plan_all({plain_a, candidate(manifest("b"))})[1].reason == "conflicts with mod a");
    CHECK(plan_all({a, b})[1].reason == "conflicts with mod a: from b");
    CHECK(plan_all({b, a})[1].reason == "conflicts with mod b: from a");
    // A mod refused for a requirement keeps that reason; conflicts are not looked at.
    const auto needy = candidate(manifest("b", "1.0.0", R"(, "requires": [{"id": "z"}])"));
    CHECK(plan_all({plain_a, needy})[1].reason == "needs mod z");
    // The decisions come in the list's order, with the folders' ids.
    const auto d = plan_all({candidate(manifest("a"), "x"), candidate(manifest("c"))});
    CHECK(d.size() == 2 && d[0].id == "x" && d[1].id == "c" && !d[0].load && d[1].load);
}

// A load hint the order breaks is a warning with its own text; a hint on a mod not in the list,
// or on a refused mod, says nothing.
void test_plan_warns_of_broken_load_hints() {
    const auto y = candidate(manifest("y"));
    const auto after = candidate(manifest("x", "1.0.0", R"(, "load": {"after": ["y", "gone"]})"));
    const auto before = candidate(manifest("x", "1.0.0", R"(, "load": {"before": ["y"]})"));
    auto d = plan_all({after, y});
    CHECK((d[0].warnings == std::vector<std::string>{"asks to load after y, which is below it"}));
    d = plan_all({y, before});
    CHECK((d[1].warnings == std::vector<std::string>{"asks to load before y, which is above it"}));
    const auto refused = candidate(manifest("x", "1.0.0", R"(, "load": {"after": ["y"]})", "2.0"));
    d = plan_all({refused, y});
    CHECK(!d[0].load && d[0].warnings.empty());
}

// A value as JSON: each type's spelling, the shortest float, 0 for no finite float, and a string's
// control characters as \u00XX (a tab too), other bytes as they are.
void test_setting_literal_writes_each_type() {
    Setting s;
    SettingValue v;
    s.type = SettingType::Int;
    v.i = -5;
    CHECK(setting_literal(s, v) == "-5");
    s.type = SettingType::Bool;
    v.b = true;
    CHECK(setting_literal(s, v) == "true");
    s.type = SettingType::Float;
    v.f = 0.1;
    CHECK(setting_literal(s, v) == "0.1");
    v.f = 1e20;  // std::format's shortest form of 10^20
    CHECK(setting_literal(s, v) == "1e+20");
    v.f = std::numeric_limits<double>::infinity();
    CHECK(setting_literal(s, v) == "0");
    s.type = SettingType::Choice;
    v.s = "a\tb\x1f\x7f\xc3\xa9\"";  // a tab, unit separator, DEL, e acute in UTF-8, a quote
    CHECK(setting_literal(s, v) == "\"a\\u0009b\\u001f\x7f\xc3\xa9\\\"\"");
    s.type = SettingType::String;
    v.s.clear();
    CHECK(setting_literal(s, v) == R"("")");
}

// Values compare by their type's field; keybinds by their binds when both read, else as written.
void test_same_value_compares_each_type() {
    Setting s;
    SettingValue a;
    SettingValue b;
    s.type = SettingType::Int;
    a.s = "x";
    CHECK(same_value(s, a, b));  // the text is not an int's
    s.type = SettingType::Choice;
    CHECK(!same_value(s, a, b));
    s.type = SettingType::Float;
    a.f = std::nan("");
    b.f = std::nan("");
    CHECK(!same_value(s, a, b));  // NaN is never equal
    s.type = SettingType::Keybind;
    a.s = "KeyW, ArrowUp";
    b.s = "KeyW,ArrowUp";
    CHECK(same_value(s, a, b));
    a.s = "Nope";
    b.s = "Nope";
    CHECK(same_value(s, a, b));  // neither reads: compared as written
    b.s = "KeyW";
    CHECK(!same_value(s, a, b));
    // Over the setting's one bind, both are compared as written.
    s.binds = 1;
    a.s = "KeyW,KeyA";
    b.s = "KeyW, KeyA";
    CHECK(!same_value(s, a, b));
}

}  // namespace

// Runs every test.
int main() {
    versions();
    party();
    assets();
    manifests();
    settings();
    several_games();
    keybinds();
    presets();
    sections();
    preset_helpers();
    lists();
    checks();
    scripts();
    platform();
    test_shared_ids_keep_their_verdicts();
    test_shared_manifests_keep_their_verdicts();
    test_top_level_refusals_keep_their_texts();
    test_plugin_and_api_refusals_keep_their_texts();
    test_script_refusals_keep_their_texts();
    test_optional_member_refusals_keep_their_texts();
    test_optional_members_are_kept();
    test_vulkan_declarations_follow_the_interface();
    test_setting_refusals_keep_their_texts();
    test_settings_list_refusals_keep_their_texts();
    test_setting_members_are_kept();
    test_preset_refusals_keep_their_texts();
    test_an_old_error_survives_two_shape_refusals();
    test_list_refusals_keep_their_texts();
    test_a_refused_list_keeps_the_entries_before();
    test_list_entries_read_as_written();
    test_plan_reasons_keep_their_texts();
    test_plan_checks_run_in_their_order();
    test_plan_requirement_reasons_keep_their_texts();
    test_plan_conflict_reasons_keep_their_texts();
    test_plan_warns_of_broken_load_hints();
    test_setting_literal_writes_each_type();
    test_same_value_compares_each_type();
    return test::result();
}
