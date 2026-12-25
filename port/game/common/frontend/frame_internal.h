// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files that make a frame of a tick share (frame.cpp).

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "common/env.h"
#include "game/common/frontend/state.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "polaris/core/renderer.h"
#include "polaris/features/scene/level_renderer.h"

namespace openrac::frontend {

// Reports actual placement drops, including anchors that exist only earlier in walk order.
void note_recorder_drops(
    const renderer::FrameRecording& recording,
    std::span<const std::uint32_t> tags,
    std::span<const std::size_t> places,
    std::uint32_t chain
);

// Uses the world the game draws now: the level loaded (`level`, -1 the boot program), or one of
// the boot program's worlds.
int world_to_draw(std::span<const std::uint8_t> ram, int level);

// Logs the camera this tick is drawn from (OPENRAC_CAM_LOG). `world_ran`: the game's world
// renderers ran this tick.
void log_camera(const host::GameState& state, bool world_ran);

// Writes this tick's line of OPENRAC_TRACE. `draws`: the layers the game drew (frame()).
void trace_tick(const host::GameState& state, std::uint32_t draws);

// The trace line of a frame that kept the last picture (keep_picture): the last tick's values
// again, marked k. Without it a run ending on such a frame looked to the regress runner as if it
// stopped short of its route (Gaspar).
void trace_kept();

// Whether a scripted run is over: OPENRAC_CONTROL_FRAMES frames after control.
bool run_over();

// Writes the game's main memory at the frame OPENRAC_DUMP_RAM names.
void dump_ram(std::span<const std::uint8_t> ram);

// Logs the game's state for bring-up (OPENRAC_DEBUG, each 100 ticks): the level, the camera, the
// front end's words and the pad, the fog, the effects, the sky and the particles drawn.
// NOLINTNEXTLINE(readability-function-size): its words are rac1's addresses and front end offsets, owned by P3-02
void log_tick_state(
    std::span<const std::uint8_t> ram, const host::GameState& state, int level, std::uint32_t draws
);

// Logs the mobys near the hero (OPENRAC_MOBY_LOG).
void log_mobys_near_hero(std::span<const std::uint8_t> ram, const host::GameState& state);

// "Draw distance: Original": ShrubProc's choice for the tick, from the camera the game's world
// renderers drew with (`world_ran`, not under a menu; read then, State::world_shrubs); none to
// keep the last tick's, empty at any other step (the shrubs' distances alone, scaled:
// LevelScene::choose_scenery). Read at the end of the tick instead, the main menu's own camera
// culled every shrub of the title world (the tanks and lights by the hangar).
std::optional<std::vector<host::ShrubDraw>> shrub_draws(
    std::span<const std::uint8_t> ram, bool world_ran
);

// Captures the ties and shrubs as the game holds them, one per loaded instance
// (GameProfile::scenery_matrices), when the world ran this tick; none for a game that never moves
// them, or when the words do not point at as many records in memory.
std::optional<scene::GameScenery> scenery_matrices(
    std::span<const std::uint8_t> ram, bool world_ran, const host::GameState& state
);

// What the game drew this tick, for its mobys.
struct MobyPass {
    bool world_ran = false;        // The world's renderers ran.
    bool only_own_camera = false;  // They did not: only mobys with a camera of their own are drawn.
    bool under_menu = false;       // The world is a level's under a menu (world_under_menu).
    bool debug = false;            // OPENRAC_DEBUG.
};

// Reads the live mobys this tick: which are drawn, how (blend, light, colour, the camera they
// were drawn with) and in what pose, and the hero's shadow. Mobys the game drew but did not list
// are added to `state` (moby_reader.h).
TickMobys pose_mobys(
    std::span<const std::uint8_t> ram,
    host::GameState& state,
    std::span<const MarkedMobys> texture_mobys,
    const MobyPass& pass
);

// Gives the scene this tick's fog and the lights as the game holds them.
void light_scene(std::span<const std::uint8_t> ram, const host::GameState& state);

// Keeps this tick's scene for the frames drawn until the next one (Kept), the last tick's as
// where they move from, and counts the tick.
void keep_tick(
    std::span<const std::uint8_t> ram,
    const host::GameState& state,
    std::uint32_t draws,
    TickMobys&& mobys
);

// How many of `splices` (in order) go before the world, the 2D path split at `before_world`: those
// before that byte, and those at it recorded before the recording's World command.
std::size_t splices_before_world(
    const renderer::FrameRecording& recording,
    std::span<const renderer::FrameSplice> splices,
    std::size_t before_world
);

// Decodes the display list `list` into its 2D packets, strips, uploads and the recording it
// matched.
// `preview`: a decode ahead of the tick, which leaves the recorder's commands in place.
DecodedDisplayList decode_display_list(
    const TickDisplayList& list, const renderer::FrameRecorder& recorder, bool preview = false
);

// Decides how this tick's frames start (frontend/tick_picture.h): the last frame standing, the last
// frame under the tick's 2D, or a cleared frame. `level`: the level program loaded.
void choose_repeat_frame(int level, bool debug);

// A range of frames, both ends included.
struct FrameRange {
    // The first frame of the range.
    std::uint64_t first = 0;
    // The last frame of the range.
    std::uint64_t last = 0;

    // Returns whether `frame` is in the range.
    [[nodiscard]] bool holds(std::uint64_t frame) const { return frame >= first && frame <= last; }
};

// What the game is doing for the frame recorder's warnings: the level program loaded and the game's
// touch context (play, menu, a weapon's upgrade as "dialog", a scene), set by capture_2d_path
// before it walks the list. The dropped-anchor warning is told a few times in each of these, not
// 20 times a session: a session's first 20 were all spent on the front end and its movies, so a
// screen reached later (a weapon's upgrade) logged none whatever it dropped.
struct RecorderSituation {
    // The level program loaded, -1 for the boot program.
    int level = -1;
    // The game's touch context, "-" when it reports none.
    std::string context;

    // Two situations are the same when both fields are.
    bool operator==(const RecorderSituation&) const = default;
};

// The situation the recorder's warnings are told for now. Written and read on the game's thread
// (capture_2d_path, note_recorder_drops).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the frame's free functions carry no state pointer (11.4)
inline RecorderSituation g_recorder_situation;

// The current tick's packet data is cheap to capture even when its world pose will be dropped.
struct TickPackets {
    // How long the 2D path is, in the bytes the game sent.
    std::size_t length = 0;
    // The vertices of the effect strips.
    std::vector<renderer::EffectVertex> strip_vertices;
    // The effect strips decoded from the 2D path.
    std::vector<renderer::EffectStrip> strips;
    // Where in it the world goes.
    std::size_t before_world = 0;
    // The frame recorder's commands this list was built with, and where they go in it.
    renderer::FrameRecording recording;
    std::vector<renderer::FrameSplice> splices;
    // The split-screen views the game drew last (Kept::views).
    std::vector<renderer::FrameView> views;
    // The heat haze of the strips that sample the game's frame copy through a mask of their own
    // (renderer::frame_copy_haze), drawn natively with the mods' patches (Haze).
    std::vector<std::array<float, 5>> haze;
    // The runs of mobys the list draws with cameras of their own, some into narrow targets.
    std::vector<MarkedMobys> texture_mobys;
};

// Where capture_2d_path reads the 2D path: the chain the game sent (`chain`, after the lists
// `earlier`), and the tick prepared ahead of it, if any (`prepared`).
struct ShownList {
    std::uint32_t chain;                     // The chain the game sent.
    std::span<const std::uint32_t> earlier;  // The lists sent before it this tick.
    PreparedTick* prepared;                  // The tick prepared ahead, or none.
};

// Returns the range `var` names, N or N-M, read as std::strtoull reads each end; nothing when it is
// unset. For OPENRAC_DUMP_DRAWS and OPENRAC_FRAME_LOG.
std::optional<FrameRange> env_frames(env::Var var);

// Returns the situation the game is in now: the level program `level` and the game's touch context.
RecorderSituation recorder_situation(int level);

// Keeps this tick's 2D path (the display list's direct GIF data, from `list.chain` where the game
// sends it so, else the list the game's profile says is shown in the program `level`) and where its
// world goes in it.
TickPackets capture_2d_path(
    std::span<const std::uint8_t> ram, const ShownList& list, int level, std::uint32_t draws
);

}  // namespace openrac::frontend
