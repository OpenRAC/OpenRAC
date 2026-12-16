// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface functions (game/common/mod_api) that the conventions pass splits, called
// directly on the shared state of mod_api/internal.h with no game loaded. These are
// characterisation tests: they pin what the functions do today, before the refactor, and the
// expected values are the answers the code gave then, odd ones included.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "mod_api/internal.h"
#include "openrac/game_host.h"

// The game's play interface, which the program's main defines; mod_api/visuals.cpp reads it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a frozen C symbol (openrac/game_host.h)
extern "C" const openrac_game_play* openrac_game_play_host = nullptr;

namespace {

using namespace openrac::mods;
using namespace openrac::mods::detail;

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): read by the fake game's loads and moby_class_at, C function pointers that carry no user pointer (11.4)

// The level load the fake game is in; a test changes it to make earlier entries stale.
std::uint32_t g_test_loads = 1;

// The class the fake game has at every address but 0; 7 is any class, -1 for none.
std::int32_t g_test_class = 7;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The fake game's level load count (openrac_game_play.loads).
std::uint32_t test_loads() {
    return g_test_loads;
}

// The fake game's class of the moby at `address` (openrac_game_play.moby_class_at).
std::int32_t test_class_at(gaddr address) {
    return address != 0 ? g_test_class : -1;
}

// Returns a fake game with a level load count and, when `with_class` is set, moby_class_at.
openrac_game_play test_play(bool with_class) {
    openrac_game_play play{};

    play.loads = test_loads;
    play.moby_class_at = with_class ? test_class_at : nullptr;
    return play;
}

// Clears the developer menus every test leaves behind and makes `mod` the mod loading.
void start_loading(openrac_mod* mod) {
    g_developer_menus.clear();
    g_loading = mod;
}

// ---- developer_menu ----

// A mod that is not the one loading is too late, and a bad title or item list is refused.
void test_developer_menu_refuses_late_mods_and_bad_arguments() {
    openrac_mod mod;
    openrac_mod other;
    const openrac_developer_menu_item item{"Save", nullptr, 1, nullptr};

    start_loading(&mod);
    CHECK(api_developer_menu(nullptr, "Mine", &item, 1) == OPENRAC_HOOK_TOO_LATE);
    CHECK(api_developer_menu(&other, "Mine", &item, 1) == OPENRAC_HOOK_TOO_LATE);
    CHECK(api_developer_menu(&mod, nullptr, &item, 1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_developer_menu(&mod, "", &item, 1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_developer_menu(&mod, "Mine", nullptr, 1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_developer_menus.empty());
}

// The five built-in titles and a title another menu has are taken.
void test_developer_menu_titles_taken() {
    openrac_mod mod;
    const openrac_developer_menu_item item{"Save", nullptr, 1, nullptr};

    start_loading(&mod);

    // The developer menu's own pages keep their titles.
    for (const char* title : {"Game", "View", "Graphics", "Sound", "Developer"}) {
        CHECK(api_developer_menu(&mod, title, &item, 1) == OPENRAC_HOOK_TAKEN);
    }

    CHECK(api_developer_menu(&mod, "Mine", &item, 1) == OPENRAC_HOOK_OK);
    CHECK(api_developer_menu(&mod, "Mine", &item, 1) == OPENRAC_HOOK_TAKEN);
    CHECK(g_developer_menus.size() == 1);
}

// An item with no label or action 0 is refused, and nothing of the menu is kept.
void test_developer_menu_refuses_bad_items() {
    openrac_mod mod;

    const openrac_developer_menu_item no_label[] =
        {{"Save", nullptr, 1, nullptr}, {nullptr, nullptr, 2, nullptr}};
    const openrac_developer_menu_item no_action[] = {{"Save", nullptr, 0, nullptr}};

    start_loading(&mod);
    CHECK(api_developer_menu(&mod, "Mine", no_label, 2) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_developer_menu(&mod, "Mine", no_action, 1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_developer_menus.empty());
}

// An action twice in one menu, or in another menu of the same mod, is taken; another mod's is not.
void test_developer_menu_actions_are_per_mod() {
    openrac_mod mod;
    openrac_mod other;

    const openrac_developer_menu_item twice[] =
        {{"Save", nullptr, 1, nullptr}, {"Load", nullptr, 1, nullptr}};
    const openrac_developer_menu_item one{"Save", nullptr, 1, nullptr};

    start_loading(&mod);
    CHECK(api_developer_menu(&mod, "Twice", twice, 2) == OPENRAC_HOOK_TAKEN);
    CHECK(api_developer_menu(&mod, "First", &one, 1) == OPENRAC_HOOK_OK);
    CHECK(api_developer_menu(&mod, "Second", &one, 1) == OPENRAC_HOOK_TAKEN);
    g_loading = &other;
    CHECK(api_developer_menu(&other, "Third", &one, 1) == OPENRAC_HOOK_OK);
    CHECK(g_developer_menus.size() == 2);
}

// A menu keeps its items in order, with a missing shortcut or group as empty text.
void test_developer_menu_keeps_items() {
    openrac_mod mod;

    const openrac_developer_menu_item items[] =
        {{"Save", "F5", 1, "Slots"}, {"Load", nullptr, 2, nullptr}};

    start_loading(&mod);
    CHECK(api_developer_menu(&mod, "Mine", items, 2) == OPENRAC_HOOK_OK);
    CHECK(g_developer_menus.size() == 1);

    const DeveloperMenu& menu = g_developer_menus.front();

    CHECK(menu.mod == &mod);
    CHECK(menu.title == "Mine");
    CHECK(menu.items.size() == 2);
    CHECK(menu.items[0].label == "Save" && menu.items[0].shortcut == "F5");
    CHECK(menu.items[0].group == "Slots" && menu.items[0].action == 1);
    CHECK(menu.items[1].shortcut.empty() && menu.items[1].group.empty());
    CHECK(menu.items[1].kind == MenuItemKind::Press);
}

// A menu with no items and a null list is kept, empty.
void test_developer_menu_with_no_items() {
    openrac_mod mod;

    start_loading(&mod);
    CHECK(api_developer_menu(&mod, "Empty", nullptr, 0) == OPENRAC_HOOK_OK);
    CHECK(g_developer_menus.size() == 1 && g_developer_menus.front().items.empty());
}

// ---- hook ----

// Stands for the game's C behind a hook point and for a mod's replacement.
void test_function() {}

// Stands for a second mod's replacement.
void test_other_function() {}

// Returns a host with one hook point, "tick", of signature "void(i32)", that fills `slot`.
Host test_host(HookPoint& point, void*& slot) {
    Host host;

    point = HookPoint{"tick", "tick", "void(i32)", &slot, reinterpret_cast<void*>(&test_function)};
    host.game = "game";
    host.version = "disc";
    host.hooks = &point;
    host.hook_count = 1;

    return host;
}

// A hook outside the mod's load is too late, and one with a missing argument is unknown.
void test_hook_refuses_late_mods_and_missing_arguments() {
    HookPoint point{};
    // NOLINTNEXTLINE(misc-const-correctness): the hook point's slot is a void**, which api_hook writes
    void* slot = nullptr;
    const Host host = test_host(point, slot);
    openrac_mod mod;
    // NOLINTNEXTLINE(misc-const-correctness): api_hook writes the original through a void**
    void* original = nullptr;
    void* replacement = reinterpret_cast<void*>(&test_other_function);

    g_host = &host;
    g_loading = nullptr;
    CHECK(api_hook(&mod, "tick", "void(i32)", replacement, &original) == OPENRAC_HOOK_TOO_LATE);
    g_loading = &mod;
    g_host = nullptr;
    CHECK(api_hook(&mod, "tick", "void(i32)", replacement, &original) == OPENRAC_HOOK_TOO_LATE);
    g_host = &host;
    CHECK(api_hook(&mod, nullptr, "void(i32)", replacement, &original) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_hook(&mod, "tick", "void(i32)", nullptr, &original) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_hook(&mod, "tick", "void(i32)", replacement, nullptr) == OPENRAC_HOOK_UNKNOWN);
    CHECK(mod.taken.empty() && !mod.hook_refused);
    g_host = nullptr;
    g_loading = nullptr;
}

// A point the game does not have, or another signature, fails the mod's load with a reason.
void test_hook_refuses_unknown_points_and_signatures() {
    HookPoint point{};
    // NOLINTNEXTLINE(misc-const-correctness): the hook point's slot is a void**, which api_hook writes
    void* slot = nullptr;
    const Host host = test_host(point, slot);
    openrac_mod mod;
    // NOLINTNEXTLINE(misc-const-correctness): api_hook writes the original through a void**
    void* original = nullptr;
    void* replacement = reinterpret_cast<void*>(&test_other_function);

    g_host = &host;
    g_loading = &mod;
    CHECK(api_hook(&mod, "draw", "void(i32)", replacement, &original) == OPENRAC_HOOK_UNKNOWN);
    CHECK(mod.hook_refused);
    CHECK(mod.failure == "this OpenRAC has no hook point draw for game/disc");
    CHECK(api_hook(&mod, "tick", "void(f32)", replacement, &original) == OPENRAC_HOOK_SIGNATURE);
    CHECK(mod.failure == "hook point tick is void(i32) here, not void(f32)");
    CHECK(api_hook(&mod, "tick", nullptr, replacement, &original) == OPENRAC_HOOK_SIGNATURE);
    CHECK(mod.failure == "hook point tick is void(i32) here, not (none)");
    CHECK(mod.taken.empty() && slot == nullptr);
    g_host = nullptr;
    g_loading = nullptr;
}

// A hook takes the slot, hands back the game's C (or the earlier mod's), and counts u32 as i32.
void test_hook_takes_the_slot_in_turn() {
    HookPoint point{};
    // NOLINTNEXTLINE(misc-const-correctness): the hook point's slot is a void**, which api_hook writes
    void* slot = nullptr;
    const Host host = test_host(point, slot);
    openrac_mod first;
    openrac_mod second;
    // NOLINTNEXTLINE(misc-const-correctness): api_hook writes the original through a void**
    void* original = nullptr;
    void* game = reinterpret_cast<void*>(&test_function);
    void* mine = reinterpret_cast<void*>(&test_other_function);

    g_host = &host;
    g_loading = &first;
    CHECK(api_hook(&first, "tick", "void(u32)", game, &original) == OPENRAC_HOOK_OK);
    CHECK(original == game && slot == game);
    CHECK(first.taken.size() == 1 && first.taken[0].second == nullptr);
    CHECK(first.hooks.size() == 1 && first.hooks[0] == "tick");
    g_loading = &second;
    CHECK(api_hook(&second, "tick", "void(i32)", mine, &original) == OPENRAC_HOOK_OK);
    CHECK(original == game && slot == mine);
    CHECK(second.taken.size() == 1 && second.taken[0].second == game);
    CHECK(!first.hook_refused && !second.hook_refused);
    g_host = nullptr;
    g_loading = nullptr;
}

// ---- ui_set ----

// Makes page 0 a page of `mod`'s and returns it.
UiPage& test_page(openrac_mod& mod) {
    g_ui_pages.clear();
    g_ui_pages.push_back(UiPageCallback{UiPage{}, nullptr, nullptr, &mod});
    return g_ui_pages.front().page;
}

// Another mod's page, a missing page, and content smaller than its first version are refused.
void test_ui_set_refuses_other_pages_and_small_content() {
    openrac_mod mod;
    openrac_mod other;
    openrac_ui_content content{};

    test_page(mod);
    content.size = sizeof(content);
    CHECK(api_ui_set(&other, 0, &content) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_ui_set(&mod, 1, &content) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_ui_set(&mod, 0, nullptr) == OPENRAC_HOOK_UNKNOWN);
    // The first version ends at footer_count; the padding after it is not asked for.
    content.size = offsetof(openrac_ui_content, footer_count) + sizeof(std::uint32_t) - 1;
    CHECK(api_ui_set(&mod, 0, &content) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_ui_pages.front().page.revision == 0);
    g_ui_pages.clear();
}

// Items are copied with unknown kinds as text, flags masked, and choices kept within their values.
void test_ui_set_copies_items() {
    openrac_mod mod;
    UiPage& page = test_page(mod);

    const char* const values[] = {"Off", "On"};
    openrac_ui_item items[4]{};
    openrac_ui_content content{};

    items[0] = {OPENRAC_UI_BUTTON, 0xFFu, "Go", nullptr, 0, 0};
    items[1] = {OPENRAC_UI_CHOICE, 0, "Mode", values, 2, 5};
    items[2] = {OPENRAC_UI_CHOICE, 0, "Empty", nullptr, 3, 0};
    items[3] = {9, 0, nullptr, values, 2, 1};
    content.size = sizeof(content);
    content.title = "Page";
    content.items = items;
    content.item_count = 4;
    CHECK(api_ui_set(&mod, 0, &content) == OPENRAC_HOOK_OK);
    CHECK(page.title == "Page" && page.items.size() == 4 && page.revision == 1);
    CHECK(page.items[0].kind == OPENRAC_UI_BUTTON && page.items[0].flags == OPENRAC_UI_DISABLED);
    CHECK(page.items[1].kind == OPENRAC_UI_CHOICE && page.items[1].choices.size() == 2);
    CHECK(page.items[1].choice == 1);
    CHECK(page.items[2].kind == OPENRAC_UI_TEXT && page.items[2].choices.empty());
    CHECK(page.items[3].kind == OPENRAC_UI_TEXT && page.items[3].label.empty());
    CHECK(page.items[3].choices.empty() && page.items[3].choice == 0);
    g_ui_pages.clear();
}

// Items, footer lines and texts past their limits are cut; the cursor settles on an item it takes.
void test_ui_set_cuts_to_the_limits() {
    openrac_mod mod;
    UiPage& page = test_page(mod);
    const std::string long_text(OPENRAC_UI_TEXT_MAX + 10, 'x');
    std::vector<openrac_ui_item> items(OPENRAC_UI_ITEMS_MAX + 2);

    const char* const footer[] = {"a", "b", "c", "d", "e"};
    openrac_ui_content content{};

    // Every item is a line of text longer than a page keeps.
    for (openrac_ui_item& item : items) {
        item = {OPENRAC_UI_TEXT, 0, long_text.c_str(), nullptr, 0, 0};
    }

    items[1].kind = OPENRAC_UI_BUTTON;
    page.cursor = 5;
    content.size = sizeof(content);
    content.items = items.data();
    content.item_count = static_cast<std::uint32_t>(items.size());
    content.footer = footer;
    content.footer_count = 5;
    CHECK(api_ui_set(&mod, 0, &content) == OPENRAC_HOOK_OK);
    CHECK(page.items.size() == OPENRAC_UI_ITEMS_MAX);
    CHECK(page.items[0].label.size() == OPENRAC_UI_TEXT_MAX);
    CHECK(page.footer.size() == OPENRAC_UI_FOOTER_MAX && page.footer[2] == "c");
    CHECK(page.cursor == 1);
    content.items = nullptr;
    content.footer = nullptr;
    CHECK(api_ui_set(&mod, 0, &content) == OPENRAC_HOOK_OK);
    CHECK(page.items.empty() && page.footer.empty() && page.revision == 2 && page.cursor == 0);
    g_ui_pages.clear();
}

// ---- prop_pose ----

// Makes prop 0 a prop of `mod`'s of this level load and returns it.
Prop& test_prop(const openrac_mod& mod) {
    Prop& p = g_props[0];

    p = Prop{};
    p.mod = &mod;
    p.loads = g_test_loads;
    p.attached_moby = 0x100;
    p.attached_joint = 2;

    return p;
}

// Returns a pose of this interface with the identity rotation, scale 1, at the origin.
openrac_prop_pose test_pose() {
    openrac_prop_pose pose{};

    pose.size = sizeof(pose);
    pose.rotation[3] = 1.0f;
    pose.scale = 1.0f;

    return pose;
}

// A pose that is small, not a number where read, or of a prop not the mod's, changes nothing.
void test_prop_pose_refuses_bad_poses() {
    const openrac_game_play play = test_play(false);
    openrac_mod mod;
    openrac_mod other;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const Prop& p = test_prop(mod);
    openrac_prop_pose pose = test_pose();

    g_play = &play;
    CHECK(api_prop_pose(&mod, 0, nullptr) == OPENRAC_HOOK_UNKNOWN);
    pose.size = sizeof(pose) - 1;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_UNKNOWN);
    pose = test_pose();
    pose.position[1] = nan;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_UNKNOWN);
    pose = test_pose();
    pose.flags = OPENRAC_PROP_MATRIX;
    pose.matrix[15] = nan;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_UNKNOWN);
    pose = test_pose();
    pose.flags = OPENRAC_PROP_TINT;
    pose.tint[3] = nan;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_UNKNOWN);
    pose = test_pose();
    CHECK(api_prop_pose(&other, 0, &pose) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_prop_pose(&mod, 1, &pose) == OPENRAC_HOOK_UNKNOWN);
    CHECK(!p.posed && p.attached_joint == 2);
    g_play = nullptr;
}

// Fields a pose's flags do not read may be anything; a prop of an earlier load is freed.
void test_prop_pose_reads_only_flagged_fields() {
    const openrac_game_play play = test_play(false);
    openrac_mod mod;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Prop& p = test_prop(mod);
    openrac_prop_pose pose = test_pose();

    g_play = &play;
    pose.matrix[0] = nan;
    pose.tint[0] = nan;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_OK);
    CHECK(p.posed && p.attached_moby == 0 && p.attached_joint == -1);
    p.loads = g_test_loads - 1;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_UNKNOWN);
    CHECK(p.mod == nullptr);
    g_play = nullptr;
}

// A place, rotation and scale make a column-major matrix: rotation times scale, then the place.
void test_prop_pose_builds_the_matrix() {
    const openrac_game_play play = test_play(false);
    openrac_mod mod;
    Prop& p = test_prop(mod);
    openrac_prop_pose pose = test_pose();
    // A quarter turn about z: the quaternion (0, 0, sin 45, cos 45).
    const float half = std::sqrt(0.5f);

    g_play = &play;
    pose.rotation[2] = half;
    pose.rotation[3] = half;
    pose.scale = 2.0f;  // Twice the mesh's size.
    pose.position[0] = 1.0f;
    pose.position[1] = 2.0f;
    pose.position[2] = 3.0f;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_OK);

    // The x axis turned to y and the y axis to -x, each scaled by 2; then the place, with w 1.
    // clang-format off: one column of the matrix per row.
    const std::array<float, 16> want = {
        0.0f,  2.0f, 0.0f, 0.0f,
        -2.0f, 0.0f, 0.0f, 0.0f,
        0.0f,  0.0f, 2.0f, 0.0f,
        1.0f,  2.0f, 3.0f, 1.0f,
    };
    // clang-format on

    // Each float within rounding (1e-5) of the quarter turn's sine and cosine.
    for (std::size_t n = 0; n < want.size(); ++n) {
        CHECK(std::fabs(p.matrix[n] - want[n]) < 1e-5f);
    }

    g_play = nullptr;
}

// A matrix pose is kept as given; a tint sets the blend, one past ADD is 0, none resets both.
void test_prop_pose_matrix_and_tint() {
    const openrac_game_play play = test_play(false);
    openrac_mod mod;
    Prop& p = test_prop(mod);
    openrac_prop_pose pose = test_pose();

    g_play = &play;
    pose.flags = OPENRAC_PROP_MATRIX | OPENRAC_PROP_TINT;

    // Each of the 16 floats holds its own index, so a copy shows in place.
    for (std::size_t n = 0; n < 16; ++n) {
        pose.matrix[n] = static_cast<float>(n);
    }

    pose.tint[0] = 0.5f;  // Half red.
    pose.blend = OPENRAC_PROP_ADD;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_OK);
    CHECK(p.matrix[5] == 5.0f && p.matrix[15] == 15.0f);
    CHECK(p.tint[0] == 0.5f && p.blend == static_cast<int>(OPENRAC_PROP_ADD));
    pose.blend = OPENRAC_PROP_ADD + 1;
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_OK);
    CHECK(p.blend == 0);
    pose.flags = OPENRAC_PROP_MATRIX;
    p.blend = static_cast<int>(OPENRAC_PROP_ADD);
    CHECK(api_prop_pose(&mod, 0, &pose) == OPENRAC_HOOK_OK);
    CHECK(p.tint[0] == 1.0f && p.tint[3] == 1.0f && p.blend == 0);
    g_play = nullptr;
}

// ---- moby_model_at ----

// The moby address the tests set models on: any address but 0.
constexpr std::uint32_t kTestMoby = 0x3F00u;

// Makes model 0 a model of `mod`'s of this level load, with mesh `mesh`.
void test_model(const openrac_mod& mod, const char* mesh) {
    g_models[0] = Model{};
    g_models[0].mod = &mod;
    g_models[0].mesh = mesh;
    g_models[0].loads = g_test_loads;
}

// Returns a call of this interface that draws model `model` with the identity matrix.
openrac_moby_model test_moby_model(std::int32_t model) {
    openrac_moby_model m{};

    m.size = sizeof(m);
    m.model = model;
    m.matrix[0] = 1.0f;
    m.matrix[5] = 1.0f;
    m.matrix[10] = 1.0f;
    m.matrix[15] = 1.0f;

    return m;
}

// A call with no game, a small size, an unknown flag, a model with HIDE_NATIVE or a NaN is refused.
void test_moby_model_at_refuses_bad_calls() {
    const openrac_game_play play = test_play(true);
    openrac_mod mod;
    openrac_moby_model m = test_moby_model(0);

    g_address_models.clear();
    test_model(mod, "a.glb");
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    g_play = &play;
    CHECK(api_moby_model_at(nullptr, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api_moby_model_at(&mod, kTestMoby, nullptr) == OPENRAC_HOOK_UNKNOWN);
    m.size = sizeof(m) - 1;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    m = test_moby_model(0);
    m.flags = 0x1u;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    m.flags = OPENRAC_MODEL_HIDE_NATIVE;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    m = test_moby_model(0);
    m.matrix[3] = std::numeric_limits<float>::infinity();
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_address_models.empty());
    g_play = nullptr;
}

// A model is set at an address with a class, not at 0, nor with another mod's model or no class.
void test_moby_model_at_sets_a_model() {
    openrac_game_play play = test_play(true);
    openrac_mod mod;
    const openrac_mod other;
    const openrac_moby_model m = test_moby_model(0);

    g_play = &play;
    g_address_models.clear();
    test_model(other, "b.glb");
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    test_model(mod, "a.glb");
    CHECK(api_moby_model_at(&mod, 0, &m) == OPENRAC_HOOK_UNKNOWN);
    play.moby_class_at = nullptr;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_address_models.empty());
    play.moby_class_at = test_class_at;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_OK);

    const SlotModel& s = g_address_models.at(kTestMoby);

    CHECK(s.mod == &mod && s.address == kTestMoby && s.oclass == g_test_class);
    CHECK(s.loads == g_test_loads && s.mesh == "a.glb" && !s.hidden);
    CHECK(s.matrix[0] == 1.0f && s.matrix[15] == 1.0f && s.matrix[1] == 0.0f);
    g_address_models.clear();
    g_play = nullptr;
}

// HIDE_NATIVE hides the moby with no mesh; at 0 or with no class it is refused.
void test_moby_model_at_hides_the_native_model() {
    openrac_game_play play = test_play(true);
    openrac_mod mod;
    openrac_moby_model m = test_moby_model(-1);

    g_play = &play;
    g_address_models.clear();
    m.flags = OPENRAC_MODEL_HIDE_NATIVE;
    CHECK(api_moby_model_at(&mod, 0, &m) == OPENRAC_HOOK_UNKNOWN);
    play.moby_class_at = nullptr;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_UNKNOWN);
    play.moby_class_at = test_class_at;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_OK);

    const SlotModel& s = g_address_models.at(kTestMoby);

    CHECK(s.hidden && s.mesh.empty() && s.mod == &mod && s.oclass == g_test_class);
    g_address_models.clear();
    g_play = nullptr;
}

// Another mod's live override is taken; a stale one (class changed, level gone) is dropped.
void test_moby_model_at_owners_and_stale_overrides() {
    const openrac_game_play play = test_play(true);
    openrac_mod mod;
    openrac_mod other;
    const openrac_moby_model m = test_moby_model(0);
    const openrac_moby_model off = test_moby_model(-1);

    g_play = &play;
    g_address_models.clear();
    test_model(other, "b.glb");
    CHECK(api_moby_model_at(&other, kTestMoby, &m) == OPENRAC_HOOK_OK);
    test_model(mod, "a.glb");
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_TAKEN);
    CHECK(api_moby_model_at(&mod, kTestMoby, &off) == OPENRAC_HOOK_TAKEN);
    // The moby at the address changes class, which leaves the other mod's override stale.
    g_test_class = 8;
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_OK);
    CHECK(g_address_models.at(kTestMoby).mod == &mod);
    // The next level load leaves every override of the one before stale.
    g_test_loads = 2;
    CHECK(api_moby_model_at(&other, kTestMoby, &off) == OPENRAC_HOOK_OK);
    CHECK(g_address_models.empty());
    g_test_loads = 1;
    g_test_class = 7;
    g_play = nullptr;
}

// No model and no hiding takes the mod's own live override off, and is OK with none there.
void test_moby_model_at_takes_an_override_off() {
    const openrac_game_play play = test_play(true);
    openrac_mod mod;
    const openrac_moby_model m = test_moby_model(0);
    const openrac_moby_model off = test_moby_model(-1);

    g_play = &play;
    g_address_models.clear();
    CHECK(api_moby_model_at(&mod, kTestMoby, &off) == OPENRAC_HOOK_OK);
    test_model(mod, "a.glb");
    CHECK(api_moby_model_at(&mod, kTestMoby, &m) == OPENRAC_HOOK_OK);
    CHECK(g_address_models.size() == 1);
    CHECK(api_moby_model_at(&mod, kTestMoby, &off) == OPENRAC_HOOK_OK);
    CHECK(g_address_models.empty());
    g_play = nullptr;
}

// ---- the saves' mod list ----

// Adds a loaded mod `id` of party kind `party` to g_loaded, built into the port when `built_in`.
void add_loaded(const char* id, int party, bool built_in) {
    auto mod = std::make_unique<openrac_mod>();

    mod->id = id;
    mod->version = "1.0.0";
    mod->built_in = built_in;
    mod->manifest.party = party;
    g_loaded.push_back(std::move(mod));
}

// The list names only mods that change the game or keep data: no built-in, input or cosmetic.
void test_save_mods_name_only_mods_that_change_the_game() {
    g_loaded.clear();
    g_save_data.clear();
    add_loaded("keyboard-mouse", OPENRAC_PARTY_MOD_GAMEPLAY, true);
    add_loaded("lock-strafe", OPENRAC_PARTY_MOD_INPUT, false);
    add_loaded("skins", OPENRAC_PARTY_MOD_COSMETIC, false);
    set_save_mods();
    CHECK(std::string(openrac_game_loaded_mods) == "[]");

    add_loaded("randomizer", OPENRAC_PARTY_MOD_GAMEPLAY, false);
    add_loaded("hardcore", OPENRAC_PARTY_MOD_SOLO, false);
    set_save_mods();
    CHECK(
        std::string(openrac_game_loaded_mods)
        == "[{\"id\": \"randomizer\", \"version\": \"1.0.0\"}, "
           "{\"id\": \"hardcore\", \"version\": \"1.0.0\"}]"
    );

    // A cosmetic mod's data goes with the save, so it counts while it keeps some.
    const std::uint8_t byte = 1;
    openrac_mod* skins = g_loaded[2].get();

    CHECK(api_save_data_set(skins, &byte, 1) == OPENRAC_HOOK_OK);
    CHECK(std::string(openrac_game_loaded_mods).find("\"skins\"") != std::string::npos);
    CHECK(api_save_data_set(skins, nullptr, 0) == OPENRAC_HOOK_OK);
    CHECK(std::string(openrac_game_loaded_mods).find("\"skins\"") == std::string::npos);
    g_loaded.clear();
    set_save_mods();
}

}  // namespace

// Runs the tests in order; returns 1 when a check failed.
int main() {
    test_developer_menu_refuses_late_mods_and_bad_arguments();
    test_developer_menu_titles_taken();
    test_developer_menu_refuses_bad_items();
    test_developer_menu_actions_are_per_mod();
    test_developer_menu_keeps_items();
    test_developer_menu_with_no_items();
    start_loading(nullptr);
    test_hook_refuses_late_mods_and_missing_arguments();
    test_hook_refuses_unknown_points_and_signatures();
    test_hook_takes_the_slot_in_turn();
    test_ui_set_refuses_other_pages_and_small_content();
    test_ui_set_copies_items();
    test_ui_set_cuts_to_the_limits();
    test_prop_pose_refuses_bad_poses();
    test_prop_pose_reads_only_flagged_fields();
    test_prop_pose_builds_the_matrix();
    test_prop_pose_matrix_and_tint();
    test_moby_model_at_refuses_bad_calls();
    test_moby_model_at_sets_a_model();
    test_moby_model_at_hides_the_native_model();
    test_moby_model_at_owners_and_stale_overrides();
    test_moby_model_at_takes_an_override_off();
    test_save_mods_name_only_mods_that_change_the_game();

    return openrac::test::result();
}
