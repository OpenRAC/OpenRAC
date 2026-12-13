// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The window of a native game: once a frame, what the game holds in its memory is drawn by the
// port's renderer, and the keyboard and controllers are read for the game's pad library.
//
// Only built where the window libraries are (port/cmake/Window.cmake); the program runs without a
// window otherwise. What a game's memory means (where its camera and objects are) is the game's,
// read through its profile (game/common/profile.h): so far Ratchet & Clank's, with each level's
// geometry from the extractor's port export (extractor/port.py).

#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <source_location>
#include <span>
#include <string>

#include "materials/catalog.h"
#include "openrac/game_host.h"
#include "openrac/openrac_mod.h"
#include "renderer/frame/frame_record.h"
#include "renderer/frame/ui_records.h"

namespace openrac::enhanced {
struct FoliageControls;
struct MaterialEditor;
}  // namespace openrac::enhanced

namespace openrac::controls {
class Store;
}

namespace openrac::platform {
class Input;
}

namespace openrac::renderer {
struct CloudShadowSettings;
}

namespace openrac::scene {
class CameraWalls;
}

namespace openrac::frontend {

// HDR output's state for the settings (docs/port/HDR.md): what the screen is sent, and what the
// display said of HDR, in a line.
std::string hdr_status();

// Opens the window. `levels` holds the extracted levels (level_00, level_01, ...).
bool open(
    const std::string& game_id,
    const std::filesystem::path& levels,
    bool vulkan_on_game_thread,
    std::string& error
);

// Runs graphics work to completion while the window thread retains ownership of SDL.
void run_graphics(
    std::function<void()> job,
    std::int64_t frame = -1,
    std::source_location submitted_at = std::source_location::current()
);

// Draws a frame from the game's main memory and reads the input; false once the window was closed.
// The game's world renderers are drawing now: the camera they draw with is kept for this frame's
// world (a menu may set its own camera afterwards to draw its frame objects).
void world_drawn(std::span<const std::uint8_t> ram);
// The world drawn next this frame lists its own mobys (a level's under a menu's moby context): its
// mobys are the frame's, and the menu's picture of the frame is drawn from it; the menu's 2D and
// its own mobys go over it (frontend/menu_layers.h, openrac_game_world_under_menu).
void world_under_menu();
// Notes the colour a game script gave moby `object` in level `level` (openrac_game_moby_colour),
// for the renderer.
void moby_colour(std::uint32_t object, unsigned colour, int level);

// The game drew `count` mobys from `first` with the camera it holds now (the page menu's frame
// objects, drawn with the menu's camera): they are drawn as that camera saw them.
void mobys_drawn(std::span<const std::uint8_t> ram, std::uint32_t first, int count);

// The world's moby pass found these mobys hidden (openrac_frame_world_hidden): this frame's world
// leaves them out, whatever their mode at the frame's end.
void world_hidden(std::span<const std::uint32_t> mobys);

// The block of the buffer the game draws its frame in, when its profile names one (0 otherwise).
std::uint32_t draw_buffer_block();

// One-shot world explosion, captured on the game thread for enhanced water.
void water_explosion(const float* position, float radius, float strength);

// A world effect quad the game drew this frame (openrac_game_effect_quad).
void effect_quad(std::span<const std::uint8_t> ram, const openrac_game_quad& quad);
// The marker of the quad effect_quad took last (openrac_game_effect_quad_marker): the tick's
// generation in its top 12 bits, the quad's index in the tick in the low 20; 0 for none (also
// when the last quad was a native one, which no marker names).
std::uint32_t effect_quad_marker();
// A world quad with a native material the game drew this frame
// (openrac_game_material_effect_quad): its image read now into the tick's capture. False when the
// window did not take it.
bool material_quad(std::span<const std::uint8_t> ram, const openrac_game_material_quad& quad);
// A sky shell the game drew this frame, with its matrix (openrac_game_sky_shell).
void sky_shell(int shell, const float* matrix);

// A quad of the 2D layer drawn natively (openrac_game_ui_quad): its index for the marker, or -1
// when the 2D layer is replayed from the game's packets.
int ui_quad(const openrac_game_ui_rect& quad);
// The record ui_quad keeps for `quad` (the mods' sprite tint applied).
renderer::UiQuad ui_quad_record(const openrac_game_ui_rect& quad);

// The frame recorder (openrac/frame.h, frontend/recorder.cpp): what the openrac_frame_* calls do
// with a window. False / -1 where the C call returns 0 (no recording: the caller draws its way).
namespace recorder {
// Starts a new recording (openrac_frame_begin); the window also starts one at each tick it
// captures.
void begin();
// Closes the recording (openrac_frame_end).
void end();
// Starts the producer-announced construction at a normalized RAM root, retiring only its old build.
void list_begin(gaddr root);
// Places the commands that follow at the display list's write pointer `list_cursor`, a game
// address; 0 for none.
void anchor(gaddr list_cursor);
// Marks where the world's `layers` (OPENRAC_DRAW_*) are drawn: the 2D before it goes under the
// world.
void world(unsigned layers);
// Marks the start of the world's moby pass: effect strips recorded before it draw before the mobys.
void world_mobys();
// Records `count` mobys from `list`, drawn with the camera the game holds now, into the current
// target. False when the window does not draw them.
bool mobys(std::span<const std::uint8_t> ram, gaddr list, int count);
// Records a quad of the 2D layer from the game's data alone. False when the caller draws it the
// game's way.
bool ui_item(std::span<const std::uint8_t> ram, const openrac_game_ui_item& item);
// Records the older 2D record, drawn in the 2D state where it lands. False when the caller draws it
// the game's way.
bool ui_quad(const openrac_game_ui_rect& quad);
// Gives the world effect quad `marker` names the alpha test and depth mode in effect here.
void effect_quad(std::uint32_t marker);
// openrac_frame_strip: false (nothing recorded) for a value out of range or OPENRAC_UI_REPLAY.
bool strip(std::span<const std::uint8_t> ram, const openrac_frame_strip_desc& strip);
// Whether what is recorded is drawn natively (a window, no OPENRAC_UI_REPLAY).
bool drawing();
// Records a flat rectangle (null `rect`: the whole target) in colour `rgba`, blended.
void fill(const float* rect, std::uint32_t rgba, int blend);
// openrac_frame_fill_depth: false (nothing recorded) for a value out of range or OPENRAC_UI_REPLAY.
bool fill_depth(
    const float* rect,
    std::uint32_t rgba,
    int blend,
    std::uint32_t depth,
    int depth_bits,
    int depth_test,
    unsigned writes
);
// Records a clear of the target's colour to `rgba` and/or its depth (`what`: OPENRAC_CLEAR_*).
void clear(std::uint32_t rgba, int what);
// Records port picture `id` over `rect` (null: the picture's area), modulated by `rgba`, blended.
void picture(std::uint32_t id, const float* rect, std::uint32_t rgba, int blend);
// Records a picture from the game's own data in `ram`, decoded once per content, over `rect`.
void picture_image(
    std::span<const std::uint8_t> ram,
    const openrac_game_ui_image& image,
    const float* rect,
    std::uint32_t rgba,
    int blend
);
// Gives port picture `id` RGBA pixels, rows top first, alpha 0x80 opaque; kept until set again.
void picture_set(std::uint32_t id, const std::uint8_t* rgba, int width, int height);
// Keeps the frame drawn so far as port picture `id`.
void snapshot(std::uint32_t id);
// Draws what follows into off-screen panel `id`, `width` by `height` of the game's 2D pixels, until
// target_end.
void target_begin(std::uint32_t id, int width, int height);
// Ends drawing into the panel target_begin opened.
void target_end();
// Cuts what follows to `rect` (null: the whole target).
void scissor(const float* rect);
// Records a screen effect over the target as drawn so far, at this point of the frame.
void screen_effect(const openrac_screen_effect& effect);
// Keeps the last frame drawn with its world, before its 2D, as port picture `id`.
void snapshot_world(std::uint32_t id);
// A command that only places what follows (renderer::FrameOp's transitional placements:
// WorldShrubs, EffectParent, HudSide, Wide, PictureBand, LastFrame).
void placement(renderer::FrameOp op, std::uint32_t index, std::uint64_t value);
// Sets the size of the game's 2D screen the following commands' coordinates are in; kept across
// recordings.
void screen(float width, float height);
// Opens split-screen view `view`: the world recorded until view_end is drawn into `rect`.
void view_begin(int view, const openrac_frame_viewport& rect);
// With a view open: its camera, read from `ram` (the game's profile) where its world is recorded.
void view_camera(std::span<const std::uint8_t> ram);
// With a view open: layers the game draws in it (openrac_game_draw's).
void view_layers(unsigned layers);
// Closes the view view_begin opened.
void view_end();
// How a game image (openrac_game_ui_image) becomes a decoded image: set by the 2D layer's image
// cache (frontend/ui_images); until it is, items with an image are not recorded (the caller draws
// its way) and picture_image draws nothing.
using ImageResolver =
    std::function<renderer::UiImage(std::span<const std::uint8_t>, const openrac_game_ui_image&)>;
// Sets the resolver that decodes game images; the 2D layer's image cache sets it.
void set_image_resolver(ImageResolver resolver);
// `image` in `ram` through the resolver set above (the same cache as the 2D layer's): an empty
// UiImage before one is set or when the image cannot be read. Game thread only.
renderer::UiImage resolve_image(
    std::span<const std::uint8_t> ram, const openrac_game_ui_image& image
);
}  // namespace recorder

// How far the HUD's side-anchored elements go out past the game's picture, in its 512ths of that
// picture's width (openrac_game_hud_side): the player's "HUD: Edges" in a wider picture, else 0.
int hud_side();

// How many times wider than 4:3 the picture is, at least 1 (openrac_game_picture_wider): what the
// frame's horizontal tangent is the game's times (render's projection, picture_scale).
float picture_wider();

// How many times the Field of View setting opened the last frame's gameplay camera, at least 1
// (openrac_game_view_opened); set by the frame that applies it (frontend/scene_frame.cpp).
float view_opened();
// Sets view_opened's value, held to at least 1; the frame that applies the Field of View calls it.
void set_view_opened(float opened);

// A sky sprite the game drew this frame (openrac_game_sky_sprite).
void sky_sprite(const std::uint8_t* record, std::uint64_t tex0);

// A live particle the game drew this frame (openrac_game_particle).
void particle(
    std::span<const std::uint8_t> ram,
    const std::uint8_t* record,
    std::uint32_t pixels,
    std::uint32_t clut,
    int log2_side,
    std::uint32_t id
);

// `draws`: the layers the game's renderers drew this frame (bit n = renderer::Bucket n; all bits
// when the game does not report them). Called after the previous render has been drained.
bool frame(
    std::span<const std::uint8_t> ram,
    std::uint32_t chain,
    std::span<const std::uint32_t> earlier,
    std::uint32_t draws
);

// Captures the next tick's CPU scene and decodes its display list while an earlier Vulkan job runs.
// The game thread calls this with stable RAM before finish_render(); false on capture failure.
[[nodiscard]] bool prepare_frame(
    std::span<const std::uint8_t> ram, std::uint32_t chain, std::span<const std::uint32_t> earlier
);

// Completes a pending render and presents it on the window thread. False on render failure.
[[nodiscard]] bool finish_render();
// True while a submitted snapshot has not yet been presented; queried only by the game thread.
bool render_pending();

// Drops host-derived frame, level and GPU state after guest memory is restored. The next game frame
// rebuilds the level renderers and replays the game's drawing commands.
void savestate_restored(std::uint64_t tick);

// Drops the frame, level and GPU state kept from the program another one has just replaced in
// guest memory (openrac_game_program_replaced), as savestate_restored does; `tick` is the tick now.
void program_replaced(std::uint64_t tick);

// Frames between the game's ticks: the window draws at the display's rate, the camera and mobys
// moved from the last tick's to the latest's by when each frame is shown (OPENRAC_UNCAPPED or
// OPENRAC_NO_BLEND: one frame a tick). set_tick: when the tick about to be drawn was due, and the
// tick's length. interpolating: it is on; wants_between: the latest tick has a world to move;
// between: draws one if a refresh before `next_tick` (plus the lag) still shows this tick, and
// reads the window's events: 1 drawn or queued, 0 none due, -1 the window was closed or rendering
// failed. An owned Vulkan job may remain in flight when the next game tick starts. `late`: how long
// after its time the tick came (a machine that draws slower than the game ticks): frame() leaves
// the frames of ticks that come more than a tick late undrawn. `work`: how long the game's own work
// for it took, from the end of the wait before it.
void set_tick(
    std::chrono::steady_clock::time_point tick,
    std::chrono::duration<double> period,
    std::chrono::duration<double> late = std::chrono::duration<double>(0.0),
    std::chrono::duration<double> work = std::chrono::duration<double>(0.0)
);
// Returns whether frames are drawn between the ticks: not at the Original frame rate, nor without a
// window.
bool interpolating();

// The game's text lookup, asked for an id of the port's own (the rows it adds to the game's
// options, options_menu.h): the string in game memory, or 0.
std::uint32_t text(int id);
// Returns whether the latest tick has a world to move in the frames between ticks.
bool wants_between();
// Draws one frame between ticks if a refresh before `next_tick` still shows this tick, and reads
// the window's events. 1 drawn or queued, 0 none due, -1 the window closed or rendering failed.
int between(std::chrono::steady_clock::time_point next_tick);
// OPENRAC_MOTION_LOG: a tick's work (seconds) and the frames drawn between it and the next.
void note_between(int frames, double work, double entered_late = 0.0, double set_late = 0.0);
// The time the window spent writing OPENRAC_SHOT pictures since the last call, which the tick's
// clock leaves out: a shot that takes longer than a tick would otherwise leave no frame between
// that tick and the next (OPENRAC_SHOT_BETWEEN) and make the game catch up.
std::chrono::steady_clock::duration take_shot_time();

// An image the game sent to the GS outside the display list (its library's image transfer): kept
// for every renderer the window makes, as the chip keeps it in its memory. `base` in 256-byte
// blocks, `width_units` in 64 pixels, `pixels` in raster order in `psm`.
void upload_image(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint8_t psm,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> pixels
);

// A picture put in a frame buffer's memory outside the display list (a movie's frame where the
// console's decoder leaves it), PSMCT32, RGBA rows top to bottom: the list's draws from that block
// read it as a texture, not as the frame drawn, until forget_picture. Each call refills one GL
// texture in place.
void upload_picture(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> pixels
);
// Forgets the picture upload_picture put at block `base`: draws from that block read the frame
// again.
void forget_picture(std::uint32_t base);

// The game reading a PSMCT32 rectangle of its draw buffer back (sceGsExecStoreImage): answered
// with the last frame drawn, scaled to the chip's pixels. False if the rectangle is not in the
// draw buffer (nothing written).
bool store_image(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint8_t psm,
    int x,
    int y,
    int width,
    int height,
    std::span<std::uint8_t> out
);

// Shows one full-screen picture the game puts straight into its display buffer (a movie's frame, a
// boot still), RGBA rows top to bottom, with `black` (0 to 1) of black over it (the game's
// FadeToBlack), and reads the input. Counts as a frame (shots, OPENRAC_PRESS). False once the
// window was closed.
bool show_picture(const std::uint8_t* rgba, int width, int height, float black);

// A movie the game draws with its own list (openrac_game_play_movie_over) is playing: its ticks
// start from a cleared frame and their 2D fills the window's whole width, as a wide television
// stretches the game's 16:9 picture (the movies are anamorphic).
void set_movie_playing(bool on);

// Whether this tick wants the scene crop (Going Commando's cutscenes in 16:9,
// openrac_game_scene_crop): the frame zooms the game's 4:3 view to the picture's width, eased over
// kSceneCropTicks ticks (frontend/geometry.h). Kept until the game says otherwise.
void set_scene_crop(bool wanted);

// Window frames since the player got control in a scripted run (OPENRAC_PRESS's and OPENRAC_WRITE's
// c entries), -1 before.
std::int64_t since_control();

// How far OPENRAC_WALK has come, as a JSON value (null with no walk): for OPENRAC_STATE_DUMP.
std::string walk_state();

// The pad of a port as the game's pad library reads it: buttons active low, then the right and
// left sticks (x, y each).
bool pad(int port, std::uint16_t* buttons, std::uint8_t analog[4]);

// The game's motor commands for a port's pad (openrac_game_set_motors), for the input to play.
void set_motors(int port, bool small, std::uint8_t large);

// The game types (openrac_game_text_input): the keyboard types rather than presses the pad
// (platform::Input::set_typing).
void set_typing(bool on);
// Takes up to `max` codes typed (openrac_game_text_take, platform::Input::take_typed).
int take_typed(std::uint32_t* codes, int max);

// A mod's motor values for a port's pad (openrac_api.set_motors), played with the game's: each
// motor the stronger. `owner` is the mod; drop_mod_motors forgets its values (null: every mod's).
void set_mod_motors(const void* owner, int port, bool small_motor, std::uint8_t large_motor);
// Forgets the motor values of mod `owner` (null: every mod's).
void drop_mod_motors(const void* owner);

// With the player's responsive_controls setting, reads the pads again before the game's next tick
// runs (the end of program::end_game_tick, after its wait): the tick reads the sticks and buttons
// as they are when it starts, not as they were when the last tick ended. Nothing else of the input
// changes (the window's events stay queued for the next frame), and the tick still reads one state
// of the pad. Off (the default), the tick reads the pad as the last tick's end left it.
void refresh_pads();

// Start skipping what plays (the skip_cutscenes setting): what Start also presses for the game's
// own skip, and the game's skip hook. pad() does it itself without mods on the pad's reports; with
// some, the pad library calls it on the report the mods leave (openrac_game_pad_after_mods).
void skip_after_mods(int port, std::uint16_t& buttons);

// The menus over the game (a mod's menu page, a mod's page of the game's widgets, the debug menu)
// take pad 0 while they are open, leaving the game none of it. Called where skip_after_mods is.
void menus_after_mods(int port, std::uint16_t& buttons);

// OPENRAC_TRACE_INPUT's second line: the report the game reads once the mods and the port's own
// filters are done with it (openrac_game_pad_after_mods), which pad()'s own line (logged before the
// mods) does not show. A mod's keys and mouse show here.
void trace_after_mods(int port, const std::uint8_t* report, int size);

// OPENRAC_RECORD, OPENRAC_REPLAY and OPENRAC_WALK (record.cpp) on the report the mods and the port's
// filters leave, for pad 0 when a mod is on the pad's reports (pad() does them itself without one):
// the report is the one the game reads, so a recording holds the keyboard and mouse's output and a
// replay overrides it whole. Buttons and sticks are changed in the report, and the pressures to
// match, only when the scripted pad differs from it. Called before trace_after_mods.
void scripted_pad_after_mods(int port, std::uint8_t* report, int size);

// The keyboard and mouse for the mods (mod interface 1.2, platform/input.h's KeyboardMouse): as
// the last frame read them; null without a window. `overlay` is set while the port's own overlay
// or menu has the input.
struct KeyboardMouseView {
    const void* state = nullptr;  // const platform::KeyboardMouse*
    // True while the port's own overlay, menu or free camera has the input.
    bool overlay = false;
    // The cursor over the game's 4:3 picture (the middle of a wider one), 0..1 each way; inside
    // while it is over that picture in the focused window.
    float pointer_x = 0.0f;
    float pointer_y = 0.0f;
    bool pointer_inside = false;
};

// Returns the keyboard and mouse as the last frame read them; empty without a window.
KeyboardMouseView keyboard_mouse();

// A mod took the keyboard: the port's own keyboard table stops pressing pad 0's buttons.
void take_keyboard();

// Reads the player's controls of `game` ("rac1") from `dir` (controls_store.h) and presses the pads
// from them, from the next read on; the controller mappings in `dir`'s gamecontrollerdb.txt, if
// there is one, are added to SDL's. Bindings the version's settings file held (bind_* keys, before
// the controls had files of their own) move into the game's controls file once.
void open_controls(const std::filesystem::path& dir, const std::string& game);

// The player's controls and the input they press, for the menu's Controls tab
// (debug/menu_controls.cpp); null while no window is open.
controls::Store* controls_store();
// Returns the window's input; null while no window is open.
platform::Input* input();

// The walls of level `level` (its collision export) for the freecam's glide back: read on another
// thread on the first ask, null until they are there or when they cannot be read.
std::shared_ptr<const scene::CameraWalls> camera_walls(int level);

// A mod asks for the cursor captured (relative mouse mode) or let go. Applied each frame, and let
// go anyway while the window is not focused or the overlay or the debug menu is open.
void capture_mouse(bool capture);

// What the port draws with, as a mod reads it (interface 1.4, openrac_mod.h's openrac_graphics):
// the backend none while no window is open.
const openrac_graphics* mod_graphics();

// The views a mod draws besides the window's picture (interface 1.4, openrac_view_source): drawn
// in each frame from now on; null for none. While a mod has views, Vulkan draws on the window's
// thread (no render worker). Without a mod's views nothing of them runs.
void set_view_source(const openrac_view_source* source);

// While the debug overlay holds the game (its pause): draws the last tick again and reads the
// window's events until the overlay lets a tick through. False once the window was closed.
bool hold();

// A step of one tick, shown as a glide (frontend/step_glide.h): the frames from now move from the
// last tick's picture to the next tick's over `seconds`, evenly when `even` (slow motion, glides
// in a row) or with a soft start and end. Call it as the step's tick is let through.
void start_step_glide(double seconds, bool even);

// A step's glide is still moving: the next step waits for it, so steps never jump.
bool step_gliding();
// Ends a step's glide at once: the frames show the tick as it is.
void stop_step_glide();

// A tick on which the game sent nothing to draw (program/vsync.cpp): the last tick drawn again
// and the window's events read. False once the window was closed.
bool keep_picture();

// Current level has validated, uploaded probes and a supported renderer.
bool enhanced_graphics_available();
// Returns why the level's enhanced lighting did not load; empty when there is no error.
std::string enhanced_graphics_error();

// Authored cloud settings for the level shown by the developer menu.
renderer::CloudShadowSettings level_cloud_shadows();

// Shares immutable material inspector data only while the render worker is idle.
std::shared_ptr<const enhanced::MaterialEditor> material_editor();
// Links the slots `bindings` to material `material`, made from `definition` when it does not exist.
// False with `error` when the materials cannot be edited now or the edit fails.
bool assign_material(
    std::span<const std::size_t> bindings,
    const std::string& material,
    materials::Properties definition,
    std::string& error
);
// Copies the shared material of `bindings` to a new name and links them to it. False with `error`
// on failure.
bool make_material_unique(std::span<const std::size_t> bindings, std::string& error);
// Removes the saved and unsaved edits of slots `bindings`, keeping shared definitions. False with
// `error` on failure.
bool clear_material_slots(std::span<const std::size_t> bindings, std::string& error);
// Applies one shared preset field with the same scene ownership and validation as object edits.
bool patch_material_preset(
    const std::string& preset, std::string key, materials::Value value, std::string& error
);
// Removes one unsaved shared preset field while retaining other edits.
bool undo_material_preset(const std::string& preset, const std::string& key, std::string& error);
// Saves the local JSON overlay, preserving the old file on failure.
bool save_materials(std::string& error);
// Discards session edits and restores the loaded/saved catalog.
void reset_materials();

// Copies live foliage controls on the window thread, with exclusive scene ownership; empty while
// rendering.
enhanced::FoliageControls foliage_controls();
// Applies an entire validated session edit; false with error if the catalog changed or values are
// invalid.
bool set_foliage_controls(const enhanced::FoliageControls& controls, std::string& error);
// Restores loaded profile values on the window thread, without writing asset files.
void reset_foliage_controls();

// Closes the window: finishes the last render, saves the settings, and frees the graphics and the
// frontend's state.
void close();

}  // namespace openrac::frontend
