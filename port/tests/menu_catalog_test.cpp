// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The in-game menu's entries (game/common/menu_catalog.h): every option the old menus had is still
// offered where it was, and the list is whole (a tab, a section, a name and a line of help each).

#include <array>
#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <string_view>

#include "check.h"
#include "game/common/menu_catalog.h"

namespace {

using namespace openrac::frontend::menu;

// What the menus offered before they were one list: the desktop's menu bar (Windows and Linux,
// debug/menu_bar.cpp) and the touch screen's drawer (debug/drawer.cpp), each item by its old name
// and the entry that does it now. Where the new menu does it another way, the line says how.
struct Old {
    std::uint8_t where;  // The screens the old menu offered it on.
    const char* name;    // The item's name in the old menu.
    Id now;              // The entry that does it now.
};

// The old menus' items, the menu bar's first, then the drawer's.
constexpr Old kOld[] = {
    // The menu bar: Game
    {kDesktop, "Full screen", Id::FullScreen},
    {kDesktop, "Frame counter", Id::FrameCounter},
    // "Hide these menus": the menu key (` by default) now opens and closes the menu itself.
    {kDesktop, "Exit game", Id::Quit},
    // Controls
    {kDesktop, "Controller bindings...", Id::ControllerBindings},
    // Graphics
    {kDesktop, "Picture", Id::Picture},
    {kDesktop, "HUD", Id::Hud},
    {kDesktop, "Render scale", Id::RenderScale},
    {kDesktop, "Anti-aliasing", Id::Msaa},
    {kDesktop, "Anisotropic filtering", Id::Anisotropy},
    // "Scenery detail" is a step of Draw distance now (Original, Unlimited).
    {kDesktop, "Scenery detail", Id::DrawDistance},
    {kDesktop, "Frame rate", Id::FrameRate},
    {kDesktop, "VSync", Id::VSync},
    {kDesktop, "Enhanced Settings", Id::EnhancedAdvanced},
    // Sound: "Volume up" and "Volume down" (F10, F9, which still work) are the Volume choice.
    {kDesktop, "Volume up", Id::Volume},
    {kDesktop, "Volume down", Id::Volume},
    // Developer
    // The freecam is photo mode's camera now: its settings are in photo mode's Camera tab.
    {kDesktop, "Freecam: Enable Freecam", Id::PhotoMode},
    {kDesktop, "Freecam: Mode", Id::PhotoMode},
    {kDesktop, "Freecam: Inspect", Id::PhotoMode},
    {kDesktop, "Freecam: Fly speed", Id::PhotoMode},
    {kDesktop, "Freecam: Reset to game camera", Id::PhotoMode},
    {kDesktop, "Freecam: Exit Freecam", Id::PhotoMode},
    // Its keys are in the Controls tab, with every other key.
    {kDesktop, "Freecam: keys", Id::PhotoModeKeys},
    {kDesktop, "Debug overlay", Id::DebugOverlay},
    {kDesktop, "Moby picker", Id::MobyPicker},
    {kDesktop, "Object Viewer", Id::ObjectViewer},
    {kDesktop, "Texture pack", Id::TexturePack},
    // The texture pack's key is a hotkey now (Controls, Hotkeys), with every other key.
    {kDesktop, "Texture pack key", Id::Shortcuts},
    // "Pause" (F5, which still works): the menu pauses the game; Keep paused keeps it so.
    {kDesktop, "Pause", Id::KeepPaused},
    {kDesktop, "Step one tick", Id::StepTick},
    // "Slower" and "Faster" (F7, F8, which still work) are the Speed choice.
    {kDesktop, "Slower", Id::Speed},
    {kDesktop, "Faster", Id::Speed},
    {kDesktop, "Screenshot", Id::Screenshot},
    {kDesktop, "Record diagnostics: Gameplay recording", Id::RecordGameplay},
    {kDesktop, "Record diagnostics: Recording length", Id::RecordLength},
    {kDesktop, "Record diagnostics: Graphics sweep", Id::RecordSweep},
    // The recordings' folder is a row of the Storage tab, with every other folder.
    {kDesktop, "Record diagnostics: Open recordings folder", Id::FilePlaces},
    {kTouch, "Recordings folder", Id::FilePlaces},
    {kDesktop, "Simulate slow CPU", Id::SlowCpu},
    {kDesktop, "Level select", Id::LevelSelect},
    // The mods' own menus (mods::developer_menus) are tabs of their own, not entries.

    // The drawer: "Resume" is its header's button, as before.
    {kTouch, "Picture", Id::Picture},
    {kTouch, "HUD", Id::Hud},
    {kTouch, "Render scale", Id::RenderScale},
    {kTouch, "Anti-aliasing", Id::Msaa},
    {kTouch, "Anisotropic filtering", Id::Anisotropy},
    {kTouch, "Scenery detail", Id::DrawDistance},
    {kTouch, "Frame rate", Id::FrameRate},
    {kTouch, "VSync", Id::VSync},
    {kTouch, "HDR", Id::Hdr},
    {kTouch, "HDR paper white", Id::HdrPaperWhite},
    {kTouch, "HDR status", Id::HdrStatus},
    {kTouch, "Frame counter", Id::FrameCounter},
    {kTouch, "Low-latency frames", Id::LowLatency},
    {kTouch, "Responsive controls", Id::ResponsiveControls},
    {kTouch, "Enhanced graphics: why it is off", Id::EnhancedStatus},
    {kTouch, "Enhanced graphics", Id::EnhancedGraphics},
    {kTouch, "Shadow quality", Id::ShadowQuality},
    {kTouch, "Shadow filtering", Id::ShadowFilter},
    {kTouch, "Occlusion quality", Id::OcclusionQuality},
    {kTouch, "Hierarchical depth (Hi-Z)", Id::OcclusionHiZ},
    {kTouch, "Texture upscaling", Id::TextureUpscaling},
    {kTouch, "Effects detail", Id::EffectsDetail},
    {kTouch, "Early Lit cache quality", Id::EarlyLightingQuality},
    {kTouch, "Upscaling", Id::Upscaling},
    {kTouch, "Sharpening", Id::Sharpening},
    {kTouch, "Motion blur", Id::MotionBlur},
    {kTouch, "Motion blur quality", Id::MotionBlurQuality},
    {kTouch, "Color correction", Id::ColorCorrection},
    {kTouch, "Brightness", Id::Brightness},
    {kTouch, "Reset to defaults", Id::EnhancedReset},
    {kTouch, "Volume", Id::Volume},
    {kTouch, "Skip cutscenes", Id::SkipCutscenes},
    {kTouch, "Controller bindings", Id::ControllerBindings},
    {kTouch, "Action buttons", Id::TouchActionButtons},
    {kTouch, "Button size", Id::TouchButtonSize},
    {kTouch, "Camera speed", Id::TouchCameraSpeed},
    {kTouch, "Move the controls", Id::TouchMoveControls},
    {kTouch, "Debug overlay", Id::DebugOverlay},
    {kTouch, "Keep paused", Id::KeepPaused},
    {kTouch, "Step one tick", Id::StepTick},
    {kTouch, "Speed", Id::Speed},
    {kTouch, "Screenshot", Id::Screenshot},
    {kTouch, "Gameplay recording", Id::RecordGameplay},
    {kTouch, "Recording length", Id::RecordLength},
    {kTouch, "Graphics sweep", Id::RecordSweep},
    {kTouch, "Simulate slow CPU", Id::SlowCpu},
    {kTouch, "Level select", Id::LevelSelect},
    {kTouch, "Quit game", Id::Quit},
    // The controls window (F13, once debug/controls_window.cpp), now the Controls tab's rows,
    // offered on both kinds of screen; its Menu page only where a desktop's menu opens by a key.
    {kDesktop, "Change: this game / every game", Id::ControlsFile},
    {kTouch, "Change: this game / every game", Id::ControlsFile},
    {kDesktop, "For: every player / player 1 / player 2", Id::ControlsPlayer},
    {kTouch, "For: every player / player 1 / player 2", Id::ControlsPlayer},
    {kDesktop, "Player N as every player", Id::ControlsPlayerReset},
    {kDesktop, "Bindings: change, add, chord, remove, reset", Id::ControllerBindings},
    {kTouch, "Bindings: change, add, chord, remove, reset", Id::ControllerBindings},
    {kDesktop, "Left stick tuning", Id::LeftStick},
    {kDesktop, "Right stick tuning", Id::RightStick},
    {kTouch, "Left stick tuning", Id::LeftStick},
    {kTouch, "Right stick tuning", Id::RightStick},
    {kDesktop, "Trigger press point", Id::TriggerPoint},
    {kDesktop, "Face buttons", Id::FaceButtons},
    {kDesktop, "Controllers work while another window is in front", Id::PadBackground},
    {kDesktop, "Controllers connected", Id::ConnectedControllers},
    {kDesktop, "Player 1: controller, keyboard", Id::PlayerOne},
    {kDesktop, "Player 2: controller, keyboard", Id::PlayerTwo},
    {kTouch, "Player 1: controller, keyboard", Id::PlayerOne},
    {kDesktop, "Players back to the defaults", Id::PlayersReset},
    {kDesktop, "Menu: key and controller button", Id::MenuOpen},
    {kDesktop, "Reset this game's / every game's controls", Id::ControlsReset},
    {kTouch, "Reset this game's / every game's controls", Id::ControlsReset},
};

// Every option of the old menus is offered on the screens it was offered on.
void keeps_every_old_option() {
    // Each option of the old menus.
    for (const Old& old : kOld) {
        const Entry& e = entry(old.now);

        // An option no longer offered where it was is named.
        if (!offered(e, old.where)) {
            std::fprintf(
                stderr,
                "menu_catalog_test: \"%s\" (%s) is no longer offered there\n",
                old.name,
                old.where == kDesktop ? "desktop" : "touch"
            );
        }

        CHECK(offered(e, old.where));
    }
}

// Where lists_each_entry_once_in_order is in its walk over the entries.
struct OrderWalk {
    std::set<std::string> sections_seen;  // The sections met so far, as "tab/section".
    std::string section;                  // The section of the entry before.
    int tab = 0;                          // The tab of the entry before.
};

// Checks entry `e`, the `i`th of the list: its Id is `i`, it has a name, help and screens, its tab
// is not before the last one, and its section is new or the one before.
void check_entry_in_order(const Entry& e, std::size_t i, OrderWalk& walk) {
    CHECK(static_cast<std::size_t>(e.id) == i);
    CHECK(&entry(e.id) == &e);
    CHECK(e.label != nullptr && *e.label != '\0');
    CHECK(e.help != nullptr && *e.help != '\0');
    CHECK((e.where & kEverywhere) != 0 && (e.where & ~(kEverywhere | kGamePage)) == 0);
    CHECK(static_cast<int>(e.tab) >= walk.tab);
    walk.tab = static_cast<int>(e.tab);
    const std::string here = std::string(tab_name(e.tab)) + "/" + e.section;

    // A new section is one not seen before.
    if (here != walk.section) {
        CHECK(!walk.sections_seen.contains(here));
        walk.sections_seen.insert(here);
        walk.section = here;
    }

    // Every tab but Program names its section.
    if (e.tab != Tab::Program) {
        CHECK(*e.section != '\0');
    }
}

// Checks that tab `t` has an entry on both kinds of screen.
void check_tab_on_both_screens(std::span<const Entry> all, int t) {
    // Both kinds of screen.
    for (const std::uint8_t where : {kDesktop, kTouch}) {
        bool any = false;

        // Any entry of this tab on this screen.
        for (const Entry& e : all) {
            any = any || (static_cast<int>(e.tab) == t && offered(e, where));
        }

        CHECK(any);
    }
}

// Each Id once, in order; a tab, a name and help each; a section's entries together, the tabs in
// their order, so a menu drawing them in turn shows each section once.
void lists_each_entry_once_in_order() {
    const auto all = entries();

    CHECK(all.size() == static_cast<std::size_t>(kIds));
    OrderWalk walk;

    // Each entry, in Id's order.
    for (std::size_t i = 0; i < all.size(); ++i) {
        check_entry_in_order(all[i], i, walk);
    }

    // Every tab but Program has something on both kinds of screen, so neither menu has an empty
    // tab (Controls: the bindings; Developer: the overlay).
    for (int t = 0; t < static_cast<int>(Tab::Program); ++t) {
        check_tab_on_both_screens(all, t);
    }
}

// HDR's look sliders are on both kinds of screen (desktop menu and Android drawer), in HDR's
// section, as sliders.
void offers_hdr_look_everywhere() {
    // Each of the HDR look's sliders.
    for (const Id id : {Id::HdrHighlights, Id::HdrSdrHue, Id::HdrSdrChroma, Id::HdrBlowout}) {
        const Entry& e = entry(id);

        CHECK(offered(e, kDesktop) && offered(e, kTouch));
        CHECK(e.kind == Kind::Slider && std::string_view(e.section) == "HDR");
    }
}

// Adds entry `e` to `marked` when it is marked for the game's own pages, and checks that it is a
// setting the pages can step.
void mark_game_page_entry(const Entry& e, std::set<Id>& marked) {
    // Only the entries marked for the game page.
    if ((e.where & kGamePage) != 0) {
        marked.insert(e.id);
        CHECK(e.kind == Kind::Switch || e.kind == Kind::Choice || e.kind == Kind::Slider);
    }
}

// The game's own Video pages keep a short list, like a console's (the menu has the rest): these
// entries, each a setting the pages can step.
void keeps_game_pages_short() {
    const std::set<Id> wanted = {
        Id::DisplayMode,
        Id::Picture,
        Id::GameplayFov,
        Id::Hud,
        Id::SplitScreen,
        Id::RenderScale,
        Id::Msaa,
        Id::Anisotropy,
        Id::DrawDistance,
        Id::FrameRate,
        Id::VSync,
        Id::FrameCounter,
        Id::Hdr,
        Id::EnhancedGraphics,
    };
    std::set<Id> marked;

    // Each entry of the game's own Video pages.
    for (const Entry& e : entries()) {
        mark_game_page_entry(e, marked);
    }

    CHECK(marked == wanted);
}

// Characterisation, pinned before the table's short names (D, T, A, DG, AG) are renamed: how many
// entries each set of screens has, and an FNV-1a 32 hash of every entry's Id, tab, kind and
// screens in order, so a renamed short name that changes one entry's screens fails. The numbers
// are today's, copied from a run.
void test_each_entry_keeps_its_screens() {
    // Entries by their screens' bits: desktop 1, touch 2, both 3, with the game page 4 added.
    std::array<int, 8> per_where{};
    // FNV-1a 32's offset basis.
    std::uint32_t h = 2166136261u;

    // Each entry's four small fields, mixed in as bytes.
    for (const Entry& e : entries()) {
        ++per_where[e.where & 7u];

        // FNV-1a 32: xor the byte, multiply by the prime.
        for (const std::uint8_t b :
             {static_cast<std::uint8_t>(e.id),
              static_cast<std::uint8_t>(e.tab),
              static_cast<std::uint8_t>(e.kind),
              e.where}) {
            h = (h ^ b) * 16777619u;
        }
    }

    CHECK(per_where[1] == 13);
    CHECK(per_where[2] == 5);
    CHECK(per_where[3] == 74);
    CHECK(per_where[5] == 1);
    CHECK(per_where[7] == 13);
    CHECK(per_where[0] == 0 && per_where[4] == 0 && per_where[6] == 0);
    CHECK(h == 0x96158315u);
}

// Checks that `name` is lower case letters, digits and _ only.
void check_name_characters(const std::string& name) {
    // Each character of the name.
    for (const char c : name) {
        CHECK((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_');
    }
}

// Each entry has its own name for the mods (menu_option_set), lower case words joined by _, found
// again by it; the names mods already use stay.
void names_each_option_once() {
    std::set<std::string> seen;

    // Each entry's mod name.
    for (const Entry& e : entries()) {
        const std::string name = option_name(e.id);

        CHECK(!name.empty() && !seen.contains(name));
        seen.insert(name);

        check_name_characters(name);
        CHECK(option_named(name) == e.id);
    }

    CHECK(option_named("rumble_strength") == Id::RumbleStrength);
    CHECK(option_named("live_map_backdrop") == Id::LiveMapBackdrop);
    CHECK(option_named("vsync") == Id::VSync);
    CHECK(option_named("early_lighting_quality") == Id::EarlyLightingQuality);
    CHECK(!option_named("no_such_option"));
}

}  // namespace

// Runs every check of the catalog.
int main() {
    for (const Id id : {Id::ChatControls, Id::MultiplayerChat}) {
        CHECK(offered(entry(id), kDesktop) && offered(entry(id), kTouch));
    }
    keeps_game_pages_short();
    keeps_every_old_option();
    offers_hdr_look_everywhere();
    lists_each_entry_once_in_order();
    names_each_option_once();
    test_each_entry_keeps_its_screens();

    return openrac::test::result();
}
