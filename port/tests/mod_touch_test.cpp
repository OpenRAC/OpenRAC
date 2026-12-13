// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the mods ask of the on-screen pad's buttons (game/common/mod_touch.h; docs/port/MODS.md,
// "Touch controls"): sets, icons, a pushed context and hints, and a manifest's touch file. The test_
// functions are characterisation tests written before the conventions refactor of mod_touch.cpp:
// they pin what the calls do today, odd ones included, from mod_touch.h and the code as it is.

#include <filesystem>
#include <fstream>
#include <string>

#include "check.h"
#include "mod_touch.h"

using namespace openrac::mods;

namespace {

// A set with one context of one action, as a mod gives it.
constexpr const char* kSet =
    R"({"contexts": {"kart": {"actions": [{"id": "go", "icon": "kart", "press": ["cross"]}]}}})";
// A small icon that parses as SVG.
constexpr const char* kSvg =
    R"(<svg viewBox="0 0 10 10"><rect width="10" height="10" fill="#fff"/></svg>)";

// Writes `text` to `path`, making its folders first.
void write(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// An icon of a name already given replaces it, whichever mod gave the first.
void test_an_icon_replaces_another_mods_of_its_name() {
    touch::clear();
    std::string error;

    CHECK(touch::icon("a", "kart", kSvg, error));
    CHECK(touch::icon("b", "kart", "<svg/>", error));
    const touch::Snapshot s = touch::snapshot();

    CHECK(s.icons.size() == 1 && s.icons[0].second == "<svg/>");
    // Pinned as found: the icon is b's now, so forgetting a leaves it and the generation alone.
    touch::forget("a");
    const touch::Snapshot after = touch::snapshot();

    CHECK(after.icons.size() == 1 && after.generation == s.generation);
    touch::clear();
}

// A mod's second set is added after its first, not in its place.
void test_a_mods_second_set_is_added() {
    touch::clear();
    std::string error;

    CHECK(touch::define("a", kSet, error));
    CHECK(touch::define("a", R"({"contexts": {}})", error));
    const touch::Snapshot s = touch::snapshot();

    CHECK(s.sets.size() == 2 && s.sets[1].second == R"({"contexts": {}})");
    touch::clear();
}

// Forgetting a mod with no sets or icons, or clearing nothing, keeps the generation.
void test_the_generation_moves_only_with_sets_and_icons() {
    touch::clear();
    const unsigned start = touch::snapshot().generation;

    touch::push("a", "kart");
    touch::hint("a", "ledge", true);
    touch::forget("a");
    touch::clear();
    CHECK(touch::snapshot().generation == start);
}

// A mod that pushes again goes to the top; its push given back shows the one below.
void test_a_push_again_goes_to_the_top() {
    touch::clear();
    touch::push("a", "kart");
    touch::push("b", "plane");
    touch::push("a", "car");
    CHECK(touch::snapshot().context == "car");
    touch::push("a", "");
    CHECK(touch::snapshot().context == "plane");
    touch::clear();
}

// An empty hint is never shown, and turning one off takes down only that mod's.
void test_an_empty_hint_is_not_shown() {
    touch::clear();
    touch::hint("a", "", true);
    CHECK(touch::snapshot().hints.empty());
    touch::hint("a", "ledge", true);
    touch::hint("b", "ledge", true);
    touch::hint("a", "ledge", false);
    const touch::Snapshot s = touch::snapshot();

    CHECK(s.hints.size() == 1 && s.hints[0] == "ledge");
    touch::clear();
}

// The errors of define and icon name the mod and what was wrong.
void test_the_errors_name_the_mod() {
    std::string error;

    CHECK(!touch::define("a", "{}", error));
    CHECK(error == "a: touch set: no \"contexts\" object");
    CHECK(!touch::icon("a", "x", "text", error));
    CHECK(error == "a: touch icon x: not an SVG");
}

// A touch file's path with an empty, "." or ".." part, a backslash, a colon or a leading slash is
// refused as one that cannot be read.
void test_a_touch_file_outside_the_mod_is_refused() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "openrac_mod_touch_test_paths";
    std::filesystem::remove_all(root);
    write(root / "a/t.json", R"({"contexts": {}})");
    std::string error;

    CHECK(touch::load_file("m", root, "a/t.json", error) && error.empty());
    const char* const refused[] =
        {"a//t.json",
         "./a/t.json",
         "a/./t.json",
         "a\\t.json",
         "c:a/t.json",
         "/a/t.json",
         "a/t.json/",
         ""};

    // Each of these names a/t.json in a way the check refuses.
    for (const char* path : refused) {
        CHECK(!touch::load_file("m", root, path, error));
        CHECK(error == std::string("m: touch file ") + path + " cannot be read");
    }

    touch::clear();
    std::filesystem::remove_all(root);
}

// Bad icons in a touch file are each reported, joined by "; ", and the set is still taken.
void test_bad_icons_are_each_reported() {
    touch::clear();
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "openrac_mod_touch_test_icons";
    std::filesystem::remove_all(root);
    write(root / "t.json", R"({"contexts": {}, "icons": {"a": "a.png", "b": 5, "c": "c.svg"}})");
    write(root / "a.png", kSvg);
    write(root / "c.svg", kSvg);
    std::string error;

    CHECK(touch::load_file("m", root, "t.json", error));
    // The members in the file's order: a is not an .svg, b is not a string, c is taken.
    CHECK(error == "m: touch icon a cannot be read; m: touch icon b cannot be read");
    const touch::Snapshot s = touch::snapshot();

    CHECK(s.sets.size() == 1 && s.icons.size() == 1 && s.icons[0].first == "c");
    // A file that is not JSON names the file.
    write(root / "bad.json", "not json");
    CHECK(!touch::load_file("m", root, "bad.json", error));
    CHECK(error.starts_with("m: bad.json: "));
    touch::clear();
    std::filesystem::remove_all(root);
}

// Checks that a set and an icon are taken, what is not one is refused, and an unchanged snapshot
// copies nothing.
void test_a_set_and_an_icon() {
    std::string error;

    // A set and an icon; what is not one is refused and changes nothing.
    const unsigned start = touch::snapshot().generation;

    CHECK(touch::define("a", kSet, error));
    CHECK(!touch::define("a", "{}", error) && !error.empty());
    CHECK(!touch::define("a", "not json", error));
    CHECK(touch::icon("a", "kart", kSvg, error));
    CHECK(!touch::icon("a", "", kSvg, error));
    CHECK(!touch::icon("a", "x", "text", error));
    touch::Snapshot s = touch::snapshot();

    CHECK(s.generation == start + 2);
    CHECK(s.sets.size() == 1 && s.sets[0].first == "a");
    CHECK(s.icons.size() == 1 && s.icons[0].first == "kart");
    // Asked again with nothing changed: no copies of the sets and icons.
    s = touch::snapshot(s.generation);
    CHECK(!s.files && s.sets.empty() && s.icons.empty());
}

// Checks that the last mod's pushed context shows and an empty one gives it back.
void test_the_last_pushed_context_shows() {
    // The last mod's pushed context shows; "" gives it back.
    touch::push("a", "kart");
    touch::push("b", "plane");
    CHECK(touch::snapshot().context == "plane");
    touch::push("b", "");
    CHECK(touch::snapshot().context == "kart");
}

// Checks that every mod's hints show, each once, until taken back.
void test_every_mods_hints_show_once() {
    // Hints: every mod's, once each.
    touch::hint("a", "near_kart", true);
    touch::hint("b", "near_kart", true);
    touch::hint("a", "ledge", true);
    const touch::Snapshot s = touch::snapshot();

    CHECK(s.hints.size() == 2);
    touch::hint("a", "ledge", false);
    CHECK(touch::snapshot().hints.size() == 1);
}

// Checks that forgetting a mod takes its sets, icons, context and hints, and clear takes all.
void test_a_forgotten_mod_takes_its_things() {
    // A mod forgotten takes its sets, icons, context and hints with it.
    touch::forget("a");
    touch::Snapshot s = touch::snapshot();

    CHECK(s.sets.empty() && s.icons.empty() && s.context.empty());
    CHECK(s.hints.size() == 1 && s.hints[0] == "near_kart");
    touch::clear();
    s = touch::snapshot();
    CHECK(s.sets.empty() && s.icons.empty() && s.hints.empty());
}

// Checks a manifest's touch file: its icons taken, a missing one reported, bad paths refused.
void test_a_manifests_touch_file() {
    std::string error;

    // A manifest's touch file and the icons it names; one icon missing is reported, the rest taken.
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "openrac_mod_touch_test";
    std::filesystem::remove_all(root);
    write(
        root / "touch/touch.json",
        R"({"contexts": {"kart": {"actions": []}}, "icons": {"kart": "touch/kart.svg", "gone": "touch/gone.svg"}})"
    );
    write(root / "touch/kart.svg", kSvg);
    CHECK(touch::load_file("kart", root, "touch/touch.json", error));
    CHECK(error.find("gone") != std::string::npos);
    const touch::Snapshot s = touch::snapshot();

    CHECK(s.sets.size() == 1 && s.icons.size() == 1 && s.icons[0].first == "kart");
    CHECK(!touch::load_file("kart", root, "../touch.json", error));
    CHECK(!touch::load_file("kart", root, "missing.json", error));
    touch::clear();
    std::filesystem::remove_all(root);
}

}  // namespace

// Runs the tests in order; returns 1 when a check failed.
int main() {
    test_a_set_and_an_icon();
    test_the_last_pushed_context_shows();
    test_every_mods_hints_show_once();
    test_a_forgotten_mod_takes_its_things();
    test_a_manifests_touch_file();
    test_an_icon_replaces_another_mods_of_its_name();
    test_a_mods_second_set_is_added();
    test_the_generation_moves_only_with_sets_and_icons();
    test_a_push_again_goes_to_the_top();
    test_an_empty_hint_is_not_shown();
    test_the_errors_name_the_mod();
    test_a_touch_file_outside_the_mod_is_refused();
    test_bad_icons_are_each_reported();

    return openrac::test::result();
}
