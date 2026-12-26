// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay: a panel in the window's corner, over the game, that says what the port is
// doing: the frame's times, the renderer, memory, the mobys, the game's state and the shader
// programs, with a moby inspector, a memory viewer, pause, single step and slow motion.
// docs/port/DEBUGGING.md describes all of it.
//
// F3 shows and hides it (OPENRAC_OVERLAY or --debug-overlay: shown from the start). Nothing of it
// exists until it is first shown: no ImGui context, no fonts, no measurements beyond the counters
// (common/stats.h). It is drawn with Dear ImGui over the finished frame in the window itself, at
// the window's resolution, so OPENRAC_SHOT's pictures of the game's frame stay without it;
// OPENRAC_OVERLAY_SHOT writes the window with it.
//
// The window (frontend.cpp) calls in at a few marked places and hands over what it already has;
// the overlay reads the game's memory itself and changes none of it.

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "game/common/debug_camera.h"
#include "game/common/menu_catalog.h"
#include "game/common/profile.h"
#include "game/common/review_camera.h"
#include "polaris/core/math.h"
#include "polaris/core/renderer.h"
#include "polaris/features/scene/object_picker.h"

struct ImDrawData;

namespace openrac::frontend::debug_overlay {

// Samples window-thread controls into an owned render job; tools remain active while paused.
CameraDebugFrame camera_debug_frame();
// Run requested review travel at the same game-loop boundary as developer and mod travel.
void meat_proxy_review_update();
// Review mode skips scenes, including those triggered by teleporting to a stop.
bool meat_proxy_review_skips_scenes();
// Observes pointer input after UI routing, including releases and focus loss.
void camera_debug_event(const SDL_Event& event);
// Freecam takes gameplay input but leaves developer shortcuts available.
bool free_camera_enabled();
// Whether an online match is on. It cannot be paused, slowed down or photographed from a free camera.
bool online_match();
// Whether the game gets no input: the free camera flies, or a menu is open over an online match.
bool takes_input();
// The picture comes from freecam: it is on, or the view is still gliding back from it.
bool free_camera_drawn();
// A gamepad's L3+R3 toggles freecam, held back from the game's pad (no map on its R3).
void camera_pad_chord();
// Start+Select opens the menu, taken from the game's pad (no pause, no map). Before the game's
// read.
void menu_pad_chord();
// Opens the menu at its Multiplayer tab (openrac_game_multiplayer_menu).
void open_multiplayer_menu();
// Alt or right-click requests hidden-cursor freecam look while the window is focused.
bool camera_debug_capturing();
// Photo mode is on: the game is held and the player frames a picture (debug/photo_mode.cpp).
bool photo_mode_on();
// Photo mode hides the game's HUD now.
bool photo_hides_hud();
// Photo mode's camera for this frame, or nothing while it is off.
std::optional<PhotoView> photo_view();
// Photo mode's turning speed, a share of the usual: Fine turn's while it is on, or `held`.
float photo_turn(bool held);

// Shown from the start (--debug-overlay), as OPENRAC_OVERLAY does.
void request();

// Capturing picker geometry is opt-in; pose capture reads this on the render worker.
bool picker_enabled();
// The isolated studio may still need displayed poses after click picking is turned off.
bool picker_snapshot_needed();
// Turns the click picker on or off.
void set_picker_enabled(bool enabled);
// Where the click picker writes moby-picker.json: the game's data folder (its logs' folder),
// never the working directory, which can be a source checkout.
void set_picker_report_folder(const std::string& folder);

// Any desktop overlay window holding the mouse, including Enhanced Settings.
bool visible();

// While chat owns the controls, pass no buttons or sticks to gameplay.
bool chat_captures(int port = -1);
// F2 during an online match: the Players roster's key (MULTIPLAYER_LOBBY.md), which the window's
// own shortcut bound to the same key (the frame counter's, by default) leaves to chat.
bool chat_roster_key(const SDL_Event& event);
void ping_controls(int port, std::uint16_t& buttons, std::uint8_t* right);
// Whether the controller's local player is in plain play, where the d-pad shortcuts take the d-pad.
bool dpad_free(SDL_JoystickID controller);
// Whether a d-pad shortcut on the controller counts now: alone in play, with Select held elsewhere.
bool dpad_chord(SDL_JoystickID controller);

// Whether the mouse's pointer is shown: only while one of the overlay's windows or menus that
// a pointer uses is out (the menu, the debug panel, Enhanced Settings, the object viewer, the
// picker, the on-screen buttons' editor). Hidden over the game otherwise.
bool wants_cursor();

// A window event: true if the overlay took it (its keys, or the mouse and keyboard while they are
// over one of its windows), so the game does not see it.
bool event(const SDL_Event& event);

// Once a tick, from frame(): what the game holds now.
struct Tick {
    // The game's id ("rac1") and its memory, which the overlay reads and never writes.
    const char* game = "";
    std::span<const std::uint8_t> ram;
    int level = -1;                          // the level program loaded; -1 the boot program
    const host::GameState* state = nullptr;  // the camera the tick is drawn from, the mobys
    std::uint32_t draws = 0;                 // the layers the game drew (bit n: renderer::Bucket n)
    std::uint64_t tick = 0;                  // the window's frame counter
    // The tick's sizes for the panel: its packet data, 2D quads, effect quads, strips, mobys drawn.
    std::size_t packet_bytes = 0, ui_quads = 0, effect_quads = 0, strips = 0, mobys_drawn = 0;
};

// Takes what the game holds this tick, for the panel and the dumps.
void tick(const Tick& tick);

// At the start of each picture drawn (draw_kept): opens the frame for the measurements
// (common/stats.h). `first`: the tick's own picture; `held`: drawn again while paused.
void begin(bool first, bool held, float alpha, std::uint64_t tick);

// Before the renderer draws: the passes hidden in the overlay are turned off, wireframe is set.
void before_render(renderer::Renderer* renderer, std::uint64_t frame);

// After the frame was put in the window and before the swap: draws the overlay, if shown.
struct Shown {
    // The window the overlay draws in.
    SDL_Window* window = nullptr;
    int window_width = 0, window_height = 0;                  // the drawable, in pixels
    int box_x = 0, box_y = 0, box_width = 0, box_height = 0;  // the game's picture in it
    // The renderer that drew the frame, for its readouts.
    const renderer::Renderer* renderer = nullptr;
    const renderer::Camera* camera = nullptr;  // the picture's view and projection
    int frame_width = 0, frame_height = 0;     // the frame buffer the game is drawn in
    // The size of the last world picture kept under the game's page menus.
    int last_world_width = 0, last_world_height = 0;
    // Whether the swap waits for the display, and whether frames are drawn between ticks.
    bool vsync = false, interpolating = false;
    double refresh_interval = 0.0;  // seconds; 0 unknown
    double cost = 0.0;              // seconds: what a frame costs before its swap
    double tick_period = 0.0;       // seconds
    // The object picker's snapshot: the picker, the level, its live mobys and their palette, the
    // level's number, the tick and the world layers drawn.
    scene::ObjectPicker* picker = nullptr;
    const scene::LevelData* picker_level = nullptr;
    std::span<const scene::Instance> picker_live;
    std::span<const renderer::Mat4> picker_palette;
    int picker_level_number = -1;
    std::uint64_t picker_tick = 0;
    unsigned picker_layers = 0;
    bool freecam = false;   // The picture's camera came from freecam.
    int camera_level = -1;  // Level that supplied the rendered camera.
    // Whether the frame was drawn with enhanced graphics; it goes into screenshot names.
    bool enhanced_graphics = false;
    // The level's default sun and fill directions, for the debug readouts.
    std::array<std::optional<renderer::Vec3>, 2> default_light_directions;
    std::array<renderer::Vec3, 2> default_light_colours{};
};

// Draws the overlay over the frame in the window, if it is shown.
void draw(const Shown& shown);

// What the screen shown while shaders are made has on it (debug/compile_screen.cpp).
struct CompileScreen {
    std::string_view game;  // The game's id ("rac1-pal").
    unsigned art = 0;       // The game's art as a texture, first row the top; 0 none.
    int art_width = 0;
    int art_height = 0;
    float done = 0.0f;   // The share made.
    float light = 1.0f;  // How far it has come out of black.
};

// Fills the window (`shown`'s) with `screen`.
void draw_compile_screen(const Shown& shown, const CompileScreen& screen);

// Screen-space diagnostics may be built before queuing a scene, while the frontend still owns
// the last completed renderer state. A null result leaves the overlay on the presentation path.
std::shared_ptr<const ImDrawData> prepare(const Shown& shown);
// True when the frame still needs window-thread UI or capture work after scene recording.
bool needs_present(SDL_Window* window, const ImDrawData* prepared);
// Draws a panel `prepare` built into the window's own frame buffer.
void draw_prepared(const ImDrawData* data);
// Returns whether a screenshot of the window is asked for and not written yet.
bool prepared_screenshot_pending();
// Writes the screenshot asked for, if any, from the window as it is now.
void finish_prepared_screenshot(const Shown& shown);

// Pad 0 as the game is about to read it (buttons active low, right then left stick).
void pad(std::uint16_t buttons, const std::uint8_t analog[4]);

// ---- Pause, single step, slow motion ----

// True while the game is paused: the window then draws the last tick again instead of letting the
// game run (frontend.cpp, hold). A step asked for lets one tick through.
bool holding();

// How much longer a tick lasts than the game's own (1: full speed; 4: quarter speed).
double tick_stretch();

// ---- The drawer: the window's options on a touch screen ----
//
// On Android/iOS the menus along the window's top (View, Graphics, Sound, Developer), which want a
// mouse and Alt to bring them back, are a drawer instead, as an emulator's: it slides in from the
// left over the paused game, its rows large enough for a thumb and moved through by a gamepad.
// The on-screen pad's options button opens it, as do Back and a gamepad's Guide button; Back,
// Resume, the gamepad's B or a touch beside it closes it.
// OPENRAC_DRAWER=1 has it on other systems too (for looking at it there), in place of the menus.
// Returns whether this system shows the drawer in place of the menus.
bool drawer_available();
// Opens the drawer, or closes it; nothing where there is no drawer.
void toggle_drawer();

// The on-screen pad's layout (platform/touch_pad.h): the drawer's Touch controls, "Move the
// controls", shuts the drawer and leaves the game paused while the player drags the controls
// about, with a bar in the middle of the screen to make them smaller or larger, put them back and
// finish (Done, Back). The window hands it to the pad, and saves the layout when it ends.
bool touch_editing();
// True once after the bar's Reset: the window puts every control at its own place.
bool take_touch_reset();
// The lines a dragged group of the pad has snapped to (TouchPad::guide_x, guide_y), drawn across
// the screen while editing: 0..1 of the width and of the height, below 0 for none.
void set_touch_guides(float x, float y);
// The size of the control the player last took hold of (TouchPad::selected_size), for the bar to
// show and change, below 0 when none is.
void set_touch_selected(float size);
// The steps the bar's - and + asked that control's size to change by since the last call.
int take_touch_size_steps();
// True once after the drawer or the menus changed one of the port's settings (saved already): the
// window applies it (frontend/window.cpp, apply_settings).
bool take_settings_changed();
// Clears temporary Enhanced developer tuning as the game changes levels.
void reset_enhanced_level_session();

// ---- Notifications ----

// A card's icon and colour.
enum class Tone : std::uint8_t {
    Info,     // the accent: a hint, a mod's line
    Done,     // green: a file written, a report ready
    Warning,  // amber: something the player can do something about
    Error,    // red: what failed
    Live,     // a red dot that beats: a recording running
    Bolt,     // a lightning bolt, violet: something happening in the game now (a mod's event)
};

// A card at the top of the screen (debug/notifications.cpp). Every message the port shows over
// the game is one. Cards stack, newest at the bottom, and wait while the menu is open.
struct Notification {
    std::string id{};     // a later notify with the same id updates this card; empty: never
    std::string title{};  // first line
    std::string text{};   // second line, quieter; may hold several lines
    // Keys shown as caps before the text, "or" between entries; "+" joins keys pressed together.
    std::vector<std::string> keys{};
    // A quieter line under the rest: where a saved file can be found ("In Menu > Files").
    std::string where{};
    Tone tone = Tone::Info;
    double seconds = 5.0;  // time on screen (paused while hidden); 0: until dismiss()
    // The bar along the bottom, 0 to 1, set by the caller; below 0: the time left of `seconds`.
    float progress = -1.0f;
};

// Shows `n`, or updates the card with its id.
void notify(Notification n);

// Hides the card with this id, if there is one.
void dismiss(std::string_view id);

// GPU objects and the ImGui context, before the window's context goes.
void release();

// ---- The game's own Video pages (options_menu.h, page_rows) ----
//
// The in-game menu's entries marked for the game's pages (menu::kGamePage), in the catalog's order,
// that this screen offers (the drawer's touch entries or the desktop's) and that do something now
// (an entry's `shown`). Their names and values in English, as the game's font can draw them, and a
// step that is saved and applied at once, as in the menus. Defined in debug/menu_items.cpp. Returns
// the entries, in the catalog's order.
std::vector<menu::Id> game_page_entries();
// Returns the entry's name.
std::string game_page_label(menu::Id id);
// Returns the entry's value as shown.
std::string game_page_value(menu::Id id);
// Whether the entry can be stepped now: false for one greyed out.
bool game_page_enabled(menu::Id id);
// Steps the entry's value `by` places, then saves and applies it.
void game_page_step(menu::Id id, int by);

// Whether a mod greyed out entry `id` (openrac_api.menu_option_set): its keys leave it alone too.
bool option_off(menu::Id id);

// Shows or hides the texture pack's pictures, with a note on screen. The Developer tab's switch
// does the same without it. Defined in debug/menu_bar.cpp.
void toggle_texture_pack();

}  // namespace openrac::frontend::debug_overlay
