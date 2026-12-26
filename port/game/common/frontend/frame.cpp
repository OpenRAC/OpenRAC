// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One tick of the windowed game, a slice of frontend/state.h: frame() and its steps, in the order
// it runs them. It reads the window's events, uses the world the game draws, reads the game's state
// and its camera, follows a scripted run (OPENRAC_TRACE, OPENRAC_CONTROL_FRAMES), logs and dumps
// what the switches ask for, poses the live mobys, lights the scene, keeps the tick (Kept) with
// its 2D path (display_list.h), its effects and its quads, and draws the tick's own frame or leaves
// it to between (frontend/interpolation.cpp draws the kept tick). The game addresses it
// reads are rac1's until each game's profile answers them.
//
// Only the thread that opened the window runs it, once a tick, as with the state it reads
// (state.h).

#include <cstdint>
#include <cstring>
#include <exception>
#include <optional>
#include <span>
#include <utility>

#include "common/env.h"
#include "common/log.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "debug_menu.h"
#include "debug_overlay.h"
#include "frontend.h"
#include "game/common/frontend/display_list.h"
#include "game/common/frontend/draw_coverage.h"
#include "game/common/frontend/effect_attachment.h"
#include "game/common/frontend/effects_dump.h"
#include "game/common/frontend/energy_effects.h"
#include "game/common/frontend/frame_internal.h"
#include "game/common/frontend/input_latency.h"
#include "game/common/frontend/menu_layers.h"
#include "game/common/frontend/ram_words.h"
#include "game/common/frontend/state.h"
#include "mod_menu.h"
#include "mod_ui.h"
#include "mods.h"
#include "openrac/game_copy.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "options_menu.h"
#include "platform/pump.h"
#include "polaris/core/renderer.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/scene/level_renderer.h"

#ifdef OPENRAC_LIGHT_AUTHORING
#include "polaris/enhanced/lighting/object_lights.h"
#endif

namespace openrac::frontend {

namespace {

// Bound consecutive omitted pictures so a heavily loaded game still presents regularly.
constexpr int kMostSkipped = 3;

// The game mode word, as the game's front end names it (rac1: port/game/rac1/host/front_end.c); 6
// in the boot program is the flight between planets. 0 for a game without one.
std::uint32_t game_mode_address() {
    return openrac_game_front_end != nullptr ? openrac_game_front_end->game_mode : 0;
}

}  // namespace

bool route_window_events() {
    SDL_Event event;

    // Every event the window has queued, until none is left or it closes.
    while (platform::poll_event(event)) {
        // The window was closed.
        if (event.type == SDL_EVENT_QUIT) {
            return false;
        }

        const bool consumed = window_key(event) || debug_overlay::event(event)
                              || debug_menu::event(event, openrac_game_loaded_overlay());
        debug_overlay::camera_debug_event(event);

        // Consumed by the port's own keys or menus, the event never reaches the game.
        if (consumed) {
            continue;  // the window's own keys; the debug overlay's; the port's debug menu (debug_menu.h)
        }

        g->input.handle_event(event);
    }

    apply_mouse_capture();

    return true;
}

namespace {

// Reads the window's events: the game's input from them, the window's own keys, the overlay's
// and the debug menu's, then the settings their menus changed. False once the window was closed.
bool read_window_events() {
    // The window was closed while its events were read.
    if (!route_window_events()) {
        return false;
    }

    // A controls file changed beside the game (the launcher) is applied within a second.
    g->controls.poll(static_cast<double>(SDL_GetTicks()) / 1000.0);
    g->input.update();
    input_latency::sampled(g->input.pad(0).buttons);  // [debug tools] OPENRAC_INPUT_LATENCY

    // The controllers connected are remembered beside the controls, for the launcher.
    if (g->input.take_devices_changed()) {
        g->controls.remember(g->input.devices());
    }

    // The port's rows on the game's Video options page (options_menu.h), and the overlay's drawer
    // and menus: a changed one is applied. Before the debug menu, which adds its entry to the
    // Options list options_menu gives the game.
    const bool changed = options_menu::update(openrac_game_loaded_overlay());

    // A setting changed in the overlay or on the Video options page is applied now, and so is a
    // swap that no longer fits: a refresh rate read since may draw one frame a tick (wanted_swap).
    if (debug_overlay::take_settings_changed() || changed || wanted_swap() != g->swap_asked) {
        apply_settings();
    }

    debug_menu::update(openrac_game_loaded_overlay(), g->index);
    // A start or travel a mod asked for (interface 1.8), where the developer menu starts a level.
    mods::play_update();
    debug_overlay::meat_proxy_review_update();
    // The mods' entries go after the Planets entry debug_menu put in the same list (mod_menu.h).
    mod_menu::update(openrac_game_loaded_overlay());
    // The mods' items in the main menu and their pages of the game's widgets (mod_ui.h).
    mod_ui::update(openrac_game_loaded_overlay());

    return true;
}

}  // namespace

int world_to_draw(std::span<const std::uint8_t> ram, int level) {
    // A backdrop borrows just the map's scenery. The menu still owns its program and 2D list.
    if (g->backdrop.drawing && g->render.profile->level_is_menus(level)) {
        return g->backdrop.cycle.level;
    }

    // A game with flights between planets says which flight world is shown.
    if (openrac_game_flight != nullptr) {
        // A flight in play draws its flight world, numbered from -2 down.
        if (const int flight = openrac_game_flight(); flight >= 0) {
            return -2 - flight;
        }
    }

    // The boot program's worlds: the flight between planets (game mode 6), else the title world.
    // A flight between planets also plays inside a planet's program. The game draws it by the ship's
    // state (dispatch_game_state_update): the planet in the take-off (0), the landing (8) and while
    // the ship leaves along its path (3, 7); space only in state 4 (DrawSpaceFlightFrame), whose
    // world is the flight world's. The mode there is the level's own copy of the word
    // (openrac_game_mode), not the boot program's.
    int world = -1;

    // The level loaded is the world; outside one, game mode 6 draws the flight world (-2).
    if (openrac_game_has_level(level)) {
        world = level;
    } else if (word_at(ram, game_mode_address()) == 6) {
        // The boot program in the flight between planets.
        world = -2;
    }

    std::uint32_t level_mode = 0xFFFFFFFFu;

    // A planet's program in the ship's flight mode (6), whose front end names the ship's state
    // word.
    if (world >= 0 && openrac_game_front_end != nullptr && openrac_game_front_end->ship_state != 0
        && openrac_game_mode != nullptr && openrac_game_mode(&level_mode) != 0 && level_mode == 6) {
        const std::uint32_t ship = word_at(ram, openrac_game_front_end->ship_state);

        // Ship state 4 is the flight in space, drawn with the flight world (seen in game code:
        // DrawSpaceFlightFrame).
        if (ship == 4) {
            world = -2;
        }
    }

    return world;
}

namespace {

// Uses the requested world after graphics ownership returns.
void use_world(std::span<const std::uint8_t> ram, int level) {
    const int world = world_to_draw(ram, level);
    // The flight between planets plays while the game reads the next level from the disc; its
    // number is already the level word's. Its files are read meanwhile, not after the flight.
    int next_level = -1;

    // During a flight between planets, the level word names the next level.
    if (world == -2 && openrac_game_front_end != nullptr && openrac_game_front_end->level != 0) {
        const std::uint32_t next = word_at(ram, openrac_game_front_end->level);

        // A level number past the game's levels is not loaded.
        if (next < static_cast<std::uint32_t>(openrac_game_front_end->levels)) {
            next_level = static_cast<int>(next);
        }
    }

    // A game whose loading screen is a world of its own (Up Your Arsenal's ship, level 97) draws
    // that one's mobys there, not a flight world's (the game draws no other layer).
    const int loading = world == -2 ? g->render.profile->loading_world() : -1;

    use_level(loading >= 0 ? loading : world);
    load_prop_meshes();

    // The next level's files are read during the flight.
    if (next_level >= 0) {
        preload_level(next_level);
    }
}

// Puts the camera the game's world renderers drew with this tick into `state`, if they ran.
void copy_world_camera(host::GameState& state) {
    // A tick whose world renderers did not run keeps the camera the game holds.
    if (g->world_camera) {
        state.camera_position = g->world_camera->camera_position;
        state.forward = g->world_camera->forward;
        state.left = g->world_camera->left;
        state.up = g->world_camera->up;
        state.tan_half_fov_x = g->world_camera->tan_half_fov_x;
        state.tan_half_fov_y = g->world_camera->tan_half_fov_y;
        state.fog_colour = g->world_camera->fog_colour;
        state.fog_near = g->world_camera->fog_near;
        state.fog_far = g->world_camera->fog_far;
        state.fog_near_f = g->world_camera->fog_near_f;
        state.fog_far_f = g->world_camera->fog_far_f;
        state.background_colour = g->world_camera->background_colour;
        state.moby_view = g->world_camera->moby_view;

        // A level's world under a menu's moby context: its mobys, not the menu's in the globals.
        if (g->world_under_menu) {
            state.mobys = g->world_camera->mobys;
            state.nanotech_orbs = g->world_camera->nanotech_orbs;
        }
    }
}

// Consumes the camera only when committing the captured tick.
void take_world_camera(host::GameState& state) {
    copy_world_camera(state);
    g->world_camera.reset();
    g->world_under_menu = false;
}

// Reads where a scripted run is (g_route): the level, the game mode and when the player got
// control.
void follow_route(std::span<const std::uint8_t> ram, int level) {
    // The game mode (the loaded level's copy, or the boot program's word) and control (Route).
    std::uint32_t mode = 0;
    const bool in_level = openrac_game_has_level(level);

    // Outside a level, or without its own mode, the boot program's mode word is read.
    if (!(in_level && openrac_game_mode != nullptr && openrac_game_mode(&mode) != 0)) {
        mode = game_mode_address() != 0 ? word_at(ram, game_mode_address()) : 0;
    }

    g_route.level = in_level ? level : -1;
    g_route.mode = static_cast<int>(mode);

    // A mode that cannot be skipped forgets when skipping became possible.
    if (!skippable()) {
        g_route.skippable_from = -1;
    } else if (g_route.skippable_from < 0) {
        // Else the first frame it became possible is kept.
        g_route.skippable_from = static_cast<std::int64_t>(g->index);
    }

    // Control is found once: the first tick of kControlHold in play in a row.
    if (g_route.control < 0) {
        g_route.streak = in_level && mode == 0 ? g_route.streak + 1 : 0;

        // Enough ticks in play in a row: the player has control.
        if (g_route.streak >= kControlHold) {
            g_route.control = static_cast<std::int64_t>(g->index);
            log::info("control at frame {} (level {})", g->index, level);
        }
    }
}

// Draws the quads a moby's draw callbacks drew this tick (EffectQuad::parent) in its mod's energy
// colour (interface 1.25, energy_effects.h), when a mod draws it as energy. The particles took
// theirs in particle_quads.
void energy_callback_quads() {
    const auto energy_mobys = mods::energy_materials();

    // No mod draws a moby as energy: the quads keep their colour.
    if (energy_mobys.empty()) {
        return;
    }

    // Each quad a moby's callback drew takes that moby's energy look.
    for (renderer::EffectQuad& quad : g->effects) {
        const auto found = quad.parent != 0 ? energy_mobys.find(quad.parent) : energy_mobys.end();

        // A quad of no moby, or of one no mod draws as energy, is left as it is.
        if (found == energy_mobys.end()) {
            continue;
        }

        // A material with no energy look leaves the quad as it is.
        if (const auto look = energy::look_of(found->second.material, found->second.rgb)) {
            energy::apply(quad, *look, false);
        }
    }
}

// Keeps in `k` the last tick's corners of its effect quads that carry an id, for the frames drawn
// between ticks to move each from.
void keep_effect_corners(Kept& k) {
    // The last tick's corners of the quads that carry an id, when it was the tick before this
    // one: a frame drawn between ticks moves each from there, as the mobys move (scene_hud.cpp's
    // set_packets). Kept effects of an older tick, or of a tick that kept no world, move nothing.
    k.prev_effect_corners.clear();

    // Only a profile that moves effect quads between ticks, and only from the tick right before.
    if (g->render.profile->interpolates_effect_quads() && k.effects_frame + 1 == k.frame) {
        // Each kept quad with an id gives its corners.
        for (const renderer::EffectQuad& e : k.effects) {
            // A quad with no id is not followed from tick to tick.
            if (e.id != 0) {
                auto& corners = k.prev_effect_corners[e.id];

                std::memcpy(corners.data(), e.corner, sizeof(e.corner));
            }
        }
    }
}

// Keeps where the tick's shaped quads with an id lie, and the last tick's when it was the tick
// before this one (`adjacent`). `k` holds the tick's effects by now.
void keep_shaped_places(Kept& k, bool adjacent) {
    std::swap(k.prev_shaped_places, k.shaped_places);
    k.shaped_places.clear();

    // Only the tick right before moves anything, as for the quads' corners.
    if (!adjacent) {
        k.prev_shaped_places.clear();
    }

    // Nothing asks for them where effect quads stay at their tick.
    if (!g->render.profile->interpolates_effect_quads()) {
        return;
    }

    // Each quad that a frame between ticks may move by its corners gives its place.
    for (const renderer::EffectQuad& e : k.effects) {
        // A sprite moves by its centre alone, whatever lies where it was.
        if (e.id != 0 && !e.rigid) {
            k.shaped_places.insert(quad_place(e.corner));
        }
    }
}

// Keeps the world effects, the sky and the particles the game drew this tick, and
// clears what was gathered.
void keep_effects(std::span<const std::uint8_t> ram, const host::GameState& state) {
    const profiling::Zone trace("Capture effects");

    Kept& k = *g->kept;

    sky_sprite_quads(state);
    particle_quads(ram, state);
    energy_callback_quads();
    keep_effect_corners(k);

    const bool adjacent = k.effects_frame + 1 == k.frame;

    k.effects_frame = k.frame;
    k.effects = std::move(g->effects);
    keep_shaped_places(k, adjacent);
    // The last tick's sky shells, when it was the tick before this one, for a frame drawn between
    // ticks to turn each from (scene_hud.cpp), as the mobys move from theirs: the loading screen's
    // stars and galaxy turn a little each pass (SkyDraw's copy, 0x003CE568).
    k.prev_sky_shells = k.sky_shells;
    k.prev_sky_shell_mask = adjacent ? k.sky_shell_mask : 0u;
    k.effect_images = std::move(g->effect_images);
    k.sky_shells = g->sky_shells;
    k.sky_shell_mask = std::exchange(g->sky_shell_mask, 0u);
    k.sky_shells_under_sprites = std::exchange(g->sky_shells_under_sprites, 0u);

    g->effects.clear();
    g->effect_images.clear();
    g->particles.clear();
    g->sky_sprites.clear();
}

// Reports what this tick drew: in the log (OPENRAC_FRAME_LOG) and to the debug overlay.
void report_tick(std::span<const std::uint8_t> ram, int level) {
    Kept& k = *g->kept;
    // OPENRAC_FRAME_LOG=FROM-TO: what each tick in that range drew, in the log.
    static const std::optional<FrameRange> frame_log = env_frames(env::Var::FrameLog);

    // Only ticks in the range asked for are logged.
    if (frame_log && frame_log->holds(k.frame)) {
        log::info(
            "tick {}: draws {:#x} camera {} 2D bytes {} before world {} quads {} effects {} "
            "mobys {}",
            k.frame,
            k.draws,
            k.has_camera,
            k.length,
            k.before_world,
            k.recording.ui_quads.size(),
            k.effects.size(),
            k.live.size()
        );
    }

    // [debug tools] What the game holds this tick, for the overlay and the dump.
    debug_overlay::tick(
        {g->render.game.c_str(),
         ram,
         level,
         &k.state,
         k.draws,
         k.frame,
         k.length,
         k.recording.ui_quads.size(),
         k.effects.size(),
         k.strips.size(),
         k.live.size()}
    );
}

// Keeps the images of a tick whose picture is not drawn: the game sends many once, and a later tick
// draws from them. False when the tick has to be drawn: a menu's or a background's picture may be made
// from this frame.
bool keep_tick_images() {
    const Kept& tick = *g->kept;
    const bool has_images = !tick.recording.uploads.empty();

    // Without images nothing of the tick is lost.
    if (!has_images) {
        return true;
    }

    // Only a level's own tick can be left out with them.
    if (!g->hud || (tick.draws & OPENRAC_DRAW_TERRAIN) == 0) {
        return false;
    }

    g->hud->keep_images(tick.recording, tick.splices);

    return true;
}

// Whether the tick's own frame is left out because the tick came late. Counts and warns.
bool leave_late_frame() {
    // The tick's own frame (when frames are drawn between ticks, part way from the last tick's
    // scene, by the refresh it is shown at). A tick that comes more than a tick late (set_tick: the
    // machine draws frames slower than the game ticks) is not drawn, so that drawing never slows
    // the game's time: the next tick's frame shows where the game got to. At most three in a row,
    // so that a picture still comes; a machine slower than that runs the game slow, as it must.
    // Said when it goes on (a quarter of a hundred ticks' frames left out), not for the odd tick
    // that comes late after the system held the program up.
    static int ticks = 0;
    static int left_out = 0;
    static int said = 0;

    // Each hundred ticks, the count of frames left out is judged and begun again.
    if (++ticks >= 100) {
        // A quarter of the hundred left out is said, at most three times a run.
        if (left_out >= 25 && said++ < 3) {
            log::warn(
                "a frame takes longer to draw ({:.1f} ms) than a game tick lasts ({:.1f} ms): "
                "{} of the last {} ticks' frames were left out to keep the game's speed. "
                "A lower render scale or fewer samples a pixel would help.",
                pacing.cost * 1000.0,
                pacing.period.count() * 1000.0,
                left_out,
                ticks
            );
        }

        ticks = 0;
        left_out = 0;
    }

    // A late tick is left out while the skip limit allows and its uploads can be kept.
    if (pacing.late > pacing.period && g->skipped < kMostSkipped && g->kept->has_camera
        && g->index > 1 && keep_tick_images()) {
        ++g->skipped;
        ++left_out;
        return true;
    }

    g->skipped = 0;

    return false;
}

// Applies owned uploads after the previous render job releases graphics ownership.
bool begin_capture(State& owner) {
    // A completed handoff releases every render job's scene owner before capture can mutate it.
    if (owner.kept.use_count() != 1) {
        log::error("cannot capture scene while a render job still owns it");
        return false;
    }

    // Deferred uploads belong to this frame, after the previous snapshot has finished.
    if (owner.render.renderer && !owner.pending_images.empty()) {
        run_graphics([&] {
            // Each image the last tick sent goes to the renderer before this one changes the scene.
            for (const auto& image : owner.pending_images) {
                owner.render.renderer->textures().upload(image);
            }
        });
    }

    // What the game sent during the last tick goes again once that tick's list has been replayed.
    owner.pending_images = std::move(owner.images_after_list);
    owner.images_after_list.clear();

    return read_window_events();
}

// Uses prepared CPU values only while their level remains loaded.
host::GameState captured_state(
    std::span<const std::uint8_t> ram, int level, std::optional<PreparedTick>& prepared
) {
    // A level transition invalidates the interpretation of the previously prepared instances.
    if (prepared && prepared->level != g->loaded) {
        prepared.reset();
    }

    // A menu supplies its own camera. Private preview lists are resolved by pose_mobys.
    if (g->backdrop.drawing) {
        return g->backdrop.camera();
    }

    // Synchronous frames and transitions still capture after acquiring graphics ownership.
    return prepared ? std::move(prepared->state) : g->render.profile->read_state(ram, level);
}

// Draws the tick's own frame, or leaves it to between when the frame cap holds it back.
void draw_tick_frame() {
    // The frame cap may hold the tick's own frame back: the tick is never made to wait for it. The
    // frame is then drawn between ticks, when it is due (between), or not at all when the next
    // tick comes first (a cap under the game's tick rate).
    if (!frame_due(std::chrono::steady_clock::now()) && keep_tick_images()) {
        pacing.first_pending = true;
        return;
    }

    pacing.first_pending = false;
    draw_kept(true);
}

// One tick as frame() reads it from the game: its memory, state and prepared capture, the program
// loaded, the layers drawn, how its world ran, and OPENRAC_DEBUG.
struct TickRead {
    std::span<const std::uint8_t> ram;      // The game's memory.
    host::GameState& state;                 // The game's state this tick.
    std::optional<PreparedTick>& prepared;  // The tick prepared ahead, if any.
    int level;                              // The level program loaded (-1: the boot program).
    std::uint32_t draws;                    // The layers the game drew.
    bool world_ran;                         // The world renderers ran.
    bool only_own_camera;                   // Only mobys with a camera of their own were drawn.
    bool under_menu;                        // The world is a level's under a menu.
    const bool* debug = nullptr;            // OPENRAC_DEBUG's switch, set once it is read.
};

// Follows the tick `tick` read: the world's camera, the log, the route, the trace and the scripted
// view, then dumps the game's memory. Returns false once the run's frames are done.
bool follow_tick(const TickRead& tick) {
    take_world_camera(tick.state);
    log_camera(tick.state, tick.world_ran);
    follow_route(tick.ram, tick.level);
    trace_tick(tick.state, tick.draws);
    scripted_view(tick.state.forward.data());

    // The run's frames are done.
    if (run_over()) {
        return false;
    }

    dump_ram(tick.ram);

    return true;
}

// Logs the tick for bring-up (OPENRAC_DEBUG, whose switch `tick` takes) and the mobys near the
// hero, and returns its 2D path, read from `chain`.
TickPackets capture_tick_packets(TickRead& tick, std::uint32_t chain) {
    // OPENRAC_DEBUG: the game's state each 100 frames, for bring-up.
    static const bool& debug =
        stats::probe("OPENRAC_DEBUG", "the game's state each 100 ticks, in the log");

    tick.debug = &debug;

    // The state is logged once each 100 ticks.
    if (debug && g->index % 100 == 0) {
        log_tick_state(tick.ram, tick.state, tick.level, tick.draws);
    }

    log_mobys_near_hero(tick.ram, tick.state);

    return capture_2d_path(
        tick.ram, {chain, tick.prepared ? &*tick.prepared : nullptr}, tick.level, tick.draws
    );
}

// Ends the tick `tick` without a picture when no picture is drawn (OPENRAC_NO_RENDER) or a late
// tick catches up, keeping the uploads of its 2D path (`packets`). Returns whether it ended.
bool skip_tick(const TickRead& tick, const TickPackets& packets) {
    // OPENRAC_NO_RENDER: no picture is ever drawn, so the tick ends here as a skipped one does,
    // with the list walked (draw coverage, the list stream) but no mobys posed. Game logic poses
    // the mobys it needs itself (openrac_game_moby_chain), so its memory stays the same.
    static const bool no_render = env::flag(env::Var::NoRender);

    // Catch up before posing hundreds of objects for a picture that will never be displayed.
    const bool catch_up = pacing.late > pacing.period && g->skipped < kMostSkipped && g->index > 1
                          && tick.world_ran && (tick.draws & OPENRAC_DRAW_TERRAIN) != 0 && g->hud;

    // The tick's images are kept for those after it.
    if (catch_up) {
        g->hud->keep_images(packets.recording, packets.splices);
    }

    // Either way no picture is drawn this tick, so the poses wait.
    if (no_render || catch_up) {
        g->skipped += catch_up ? 1 : 0;
        ++g->index;
        g->moby_cameras.clear();
        g->world_hidden.clear();
        g->view_states = {};
        g->effects.clear();
        g->effect_images.clear();
        g->particles.clear();
        g->sky_sprites.clear();
        g->sky_shell_mask = 0;
        g->sky_shells_under_sprites = 0;
        return true;
    }

    return false;
}

// Keeps the gameplay camera of a world under a menu (`under_menu`) or a pause, or the one a world
// drawn in play (`world_ran`) had, for the next pause.
void keep_pause_camera(bool under_menu, bool world_ran) {
    // The pause menu runs in a mode of its own, but the world under it (the picture of the frame
    // it took, or a level's world drawn live under it) is the level's, seen with the camera it was
    // paused with: a gameplay camera when the game was paused from play. A freeze screen's world
    // (Ratchet & Clank's mode 4: help, prompts, a mod's own freeze) is the same: the level drawn
    // again as it stopped, with the lens it had.
    std::uint32_t mode_now = 0;
    const auto pause_mode = g->render.profile->pause_mode();
    const auto freeze_mode = g->render.profile->freeze_mode();
    const bool has_mode_now = openrac_game_mode != nullptr && openrac_game_mode(&mode_now) != 0;

    const bool paused =
        has_mode_now
        && ((pause_mode && mode_now == *pause_mode) || (freeze_mode && mode_now == *freeze_mode));

    // Under a menu or a pause, the world keeps the gameplay camera it was paused with.
    if (under_menu || paused) {
        g->kept->gameplay_camera = g->paused_from_play;
    } else if (world_ran) {
        // A world drawn in play keeps its camera for the next pause.
        g->paused_from_play = g->kept->gameplay_camera;
    }
}

// Returns whether the game says it drew this tick's world only to read its frame back
// (openrac_game_play's world_read_back); false for a game that never does.
bool world_read_back() {
    return openrac_game_play_host != nullptr && openrac_game_play_host->world_read_back != nullptr
           && openrac_game_play_host->world_read_back() != 0;
}

// Keeps the tick's 2D path (`packets`) and where its world goes; `under_menu`: a level's world
// under a menu.
void keep_packets(TickPackets& packets, bool under_menu) {
    g->kept->length = packets.length;
    g->kept->strip_vertices = std::move(packets.strip_vertices);
    g->kept->strips = std::move(packets.strips);
    g->kept->haze.insert(g->kept->haze.end(), packets.haze.begin(), packets.haze.end());
    g->kept->before_world = bytes_before_world(packets.before_world, under_menu);
    g->kept->splices_before_world =
        splices_before_world(packets.recording, packets.splices, g->kept->before_world);
    g->kept->recording = std::move(packets.recording);
    g->kept->splices = std::move(packets.splices);
    g->kept->views = std::move(packets.views);
}

// Keeps effects and schedules the committed tick (`tick`) unless
// pacing leaves it out. `scene`: the measurement of reading the tick (common/stats.h), ended before the frame is drawn.
bool finish_tick(const TickRead& tick, std::optional<stats::Scope>& scene) {
    choose_repeat_frame(tick.level, *tick.debug);
    {
        const stats::Scope part("effects read");
        keep_effects(tick.ram, tick.state);
    }
    report_tick(tick.ram, tick.level);
    scene.reset();

    // A late simulation tick may deliberately leave its displayed frame out.
    if (leave_late_frame()) {
        return true;
    }

    draw_tick_frame();

    return !g->render_failed;
}

// Poses the mobys of the tick `tick`, lights and keeps its scene and 2D path (`packets`), and
// finishes it. `part` and `scene`: the measurements of reading the tick (common/stats.h).
bool pose_and_finish(
    const TickRead& tick,
    TickPackets& packets,
    std::optional<stats::Scope>& part,
    std::optional<stats::Scope>& scene
) {
    part.emplace("moby poses");
    TickMobys mobys = tick.prepared && tick.prepared->mobys
                          ? std::move(*tick.prepared->mobys)
                          : pose_mobys(
                                tick.ram,
                                tick.state,
                                packets.texture_mobys,
                                {.world_ran = tick.world_ran,
                                 .only_own_camera = tick.only_own_camera,
                                 .under_menu = tick.under_menu,
                                 .debug = *tick.debug}
                            );
    g->moby_cameras.clear();
    g->world_hidden.clear();
    g->view_states = {};
    stats::gauge("render preparation ms", tick.prepared ? tick.prepared->seconds * 1000.0 : 0.0);
    part.emplace("lights");
    light_scene(tick.ram, tick.state);
    g->render.scene.set_moby_point_lights(mobys.point_lit);
    g->render.scene.set_point_light_rules(g->render.profile->point_light_rules());
    part.emplace("tick kept");
    keep_tick(tick.ram, tick.state, tick.draws, std::move(mobys));
    g->kept->world_under_menu = tick.under_menu;
    g->kept->world_read_back = tick.world_ran && world_read_back();
    g->kept->overlay_phase = mods::overlay_phase();
    keep_pause_camera(tick.under_menu, tick.world_ran);
    keep_packets(packets, tick.under_menu);
    part.reset();

    return finish_tick(tick, scene);
}

// Notes what the profile reads while the effects dump records (`state`: the prepared tick's, of
// the program `level`), and turns the reads off the tick after it ends.
void note_diagnostics(std::span<const std::uint8_t> ram, int level, const host::GameState& state) {
    static bool noting = false;  // the profile's diagnostics run (the game's thread, at its vsync)

    // The profile's diagnostics run while the effects dump records, and once more to stop them.
    if (const bool recording = effects_dump::armed(); recording || noting) {
        const host::DiagnosticsInput diagnostics{
            [](std::uint32_t address) { return OPENRAC_DATA(address); }, openrac_game_diagnostics
        };
        noting = recording;

        // A recording notes what the profile reads; the tick after it ends turns the reads off.
        if (recording) {
            effects_dump::note(g->render.profile->diagnostics(ram, level, state, diagnostics));
        } else {
            g->render.profile->diagnostics_off(diagnostics);
        }
    }
}

// Captures and decodes the display list (`chain`) of the program `level` ahead of the tick, and
// poses its mobys, into `prepared`.
void prepare_scene(
    std::span<const std::uint8_t> ram, std::uint32_t chain, int level, PreparedTick& prepared
) {
    const bool world_ran = g->world_camera.has_value();
    const bool only_own_camera = !world_ran && !g->moby_cameras.empty();
    const bool under_menu = world_ran && g->world_under_menu;

    copy_world_camera(prepared.state);
    const bool debug = stats::probe("OPENRAC_DEBUG", "the game's state each 100 ticks, in the log");
    const bool sent_chain = g->render.profile->sends_display_list();
    const auto root = sent_chain ? chain : g->render.profile->shown_chain(ram, level);

    prepared.display_list = capture_display_list(ram, root, g->sent_lists);

    // Coverage reports and an unfinished view need the final commands at commit.
    if (!draw_coverage::armed() && g->recorder.prepare_capture()) {
        prepared.decoded = decode_display_list(prepared.display_list, g->recorder, true);
    }

    // Own-camera mobys need the markers of the committed list, which event handling can replace.
    if (g->moby_cameras.empty()) {
        prepared.mobys = pose_mobys(
            ram,
            prepared.state,
            {},
            {.world_ran = world_ran,
             .only_own_camera = only_own_camera,
             .under_menu = under_menu,
             .debug = debug}
        );
    }
}

}  // namespace

void keep_sent_list(std::span<const std::uint8_t> ram, std::uint32_t chain) {
    // No window was opened, or the game's lists are not the ones it sends.
    if (g && g->render.profile != nullptr && g->render.profile->sends_display_list()) {
        g->sent_lists = capture_display_list(ram, chain, std::move(g->sent_lists));
    }
}

void forget_sent_lists() {
    // No window was opened: nothing was kept.
    if (g) {
        g->sent_lists = {};
    }
}

bool prepare_frame(std::span<const std::uint8_t> ram, std::uint32_t chain) try {
    const profiling::Zone trace("Prepare next scene");

    // A preparation belongs to the tick and lists that produced it.
    if (g) {
        g->prepared_tick.reset();
    }

    // Synchronous frames have no job to overlap. A list-only run leaves moby poses to the game.
    static const bool no_render = env::flag(env::Var::NoRender);

    // No window state, no job to run alongside, or no picture at all: nothing to prepare.
    if (!g || !render_pending() || no_render) {
        return true;
    }

    const int level = openrac_game_loaded_overlay();

    // Loading and flight transitions need exclusive graphics ownership before changing level resources.
    if (level < 0 || g->backdrop.requested || g->backdrop.drawing
        || world_to_draw(ram, level) != g->loaded) {
        return true;
    }

    // Late ticks may discard their world snapshot after retaining the packet uploads.
    if (pacing.late > pacing.period && g->skipped < kMostSkipped && g->world_camera) {
        return true;
    }

    const auto started = std::chrono::steady_clock::now();
    PreparedTick prepared;
    prepared.level = g->loaded;
    prepared.state = g->render.profile->read_state(ram, level);
    note_diagnostics(ram, level, prepared.state);
    prepare_scene(ram, chain, level, prepared);

    prepared.seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    g->prepared_tick = std::move(prepared);
    return true;
} catch (const std::exception& failure) {
    g->render_failed = true;
    log::error("cannot prepare next frame: {}", failure.what());
    return false;
} catch (...) {
    g->render_failed = true;
    log::error("cannot prepare next frame: unknown exception");
    return false;
}

bool frame(std::span<const std::uint8_t> ram, std::uint32_t chain, std::uint32_t draws) {
    const profiling::Zone trace("Capture tick");

    // No window was opened (a headless run): the tick goes on without a picture.
    if (!g) {
        return true;
    }

    // The game tick opens its own measurements before draining the previous graphics job.
    if (render_pending() || g->render_failed) {
        return false;
    }

    // The window was closed.
    if (!begin_capture(*g)) {
        return false;
    }

    // [debug tools] Reading the tick from the game's memory, in parts: the "scene" row of the
    // overlay and of a performance capture (debug_overlay::begin times what is left of it).
    std::optional<stats::Scope> scene(std::in_place, "scene");

    // The level program loaded now (-1: the boot program, title and menus), as the port knows it.
    const int level = openrac_game_loaded_overlay();

    begin_backdrop_tick(level);
    use_world(ram, level);

    // The menu emitted no terrain pass. Only its private lists can supply mobys.
    if (g->backdrop.drawing) {
        draws = kLevelLayers;
        g->world_camera.reset();
        g->world_under_menu = false;
    }
    auto prepared = std::exchange(g->prepared_tick, std::nullopt);
    std::optional<stats::Scope> part(std::in_place, "game state");
    host::GameState state = captured_state(ram, level, prepared);

    part.reset();
    // The world is drawn from the camera the game's world renderers used, not from whatever the
    // camera globals hold at the end of the frame (the page menu sets its own camera, at
    // (256, 256, 64) facing +x, to draw its frame objects, as ReRAC notes).
    // A tick on which the world renderers did not run but mobys were drawn with a camera of their
    // own (a page menu's frame objects): only those are drawn, as the game drew no others (the
    // pause page skips the Goodies frame while it has none).
    const bool world_ran = g->world_camera.has_value();
    const bool only_own_camera = !world_ran && !g->moby_cameras.empty();
    const bool under_menu = world_ran && g->world_under_menu;
    TickRead tick{ram, state, prepared, level, draws, world_ran, only_own_camera, under_menu};

    // The run's frames are done.
    if (!follow_tick(tick)) {
        return false;
    }

    // A picture that nobody sees has no 2D path to read.
    TickPackets packets =
        openrac_game_unseen != 0 ? TickPackets{} : capture_tick_packets(tick, chain);

    // A tick that draws no picture ends here.
    if (skip_tick(tick, packets)) {
        return true;
    }

    return pose_and_finish(tick, packets, part, scene);
}

bool keep_picture() {
    // No window was opened (a headless run): there is no picture to keep.
    if (!g) {
        return true;
    }

    // The window was closed.
    if (!read_window_events()) {
        return false;
    }

    // The blank is a window frame as a drawn tick is: the scripted presses (OPENRAC_PRESS), the
    // shots and the run's end count them. Not counted, a script waiting on a frame number during
    // such a wait (the boot's) waited for ever.
    ++g->index;
    trace_kept();

    // The run's frames are done.
    if (run_over()) {
        return false;
    }

    // The console shows its frame buffer as it is: the picture stands and nothing is drawn again.
    // Drawn again, the kept tick's 2D read the textures a load had written over since (the flight's
    // planet name came out as a solid block and its planet striped, before the landing).
    g->render.repeat_frame = true;
    draw_kept(false, true);

    return !g->render_failed;
}

}  // namespace openrac::frontend
