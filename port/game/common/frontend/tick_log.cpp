// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a tick writes to the log and to its trace file, for tests and for finding a bug.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "game/common/frontend/effects_dump.h"
#include "game/common/frontend/frame_internal.h"
#include "game/common/frontend/ram_words.h"
#include "game/common/frontend/state.h"
#include "openrac/game_host.h"
#include "polaris/core/renderer.h"

namespace openrac::frontend {

std::optional<FrameRange> env_frames(env::Var var) {
    const std::optional<std::string> text = env_string(var);

    // The switch is unset.
    if (!text) {
        return std::nullopt;
    }

    // N alone is the range of one frame.
    // NOLINTNEXTLINE(misc-const-correctness): strtoull writes it through a char**
    char* end = nullptr;
    FrameRange range;

    range.first = std::strtoull(text->c_str(), &end, 10);
    range.last = *end == '-' ? std::strtoull(end + 1, nullptr, 10) : range.first;

    return range;
}

RecorderSituation recorder_situation(int level) {
    RecorderSituation s;

    s.level = level;
    s.context = "-";

    // A game that reports its touch context names it in the warnings.
    if (openrac_game_touch != nullptr) {
        const char* context = nullptr;
        const char* hints[OPENRAC_TOUCH_HINTS_MAX] = {};

        // A context with no name keeps "-".
        if (openrac_game_touch(&context, hints) >= 0 && context != nullptr && *context != '\0') {
            s.context = context;
        }
    }

    return s;
}

namespace {

// Whether the dropped-anchor warning is told now: at most kTimes in a row of frames in one
// situation; a new situation is told again.
bool tell_dropped_anchors() {
    constexpr int kTimes = 5;
    static RecorderSituation told_for{-2, {}};
    static int left = 0;

    // A new situation is told again from the start.
    if (!(g_recorder_situation == told_for)) {
        told_for = g_recorder_situation;
        left = kTimes;
    }

    // The warnings for this situation are spent.
    if (left <= 0) {
        return false;
    }

    --left;

    return true;
}

// Logs the first commands of `recording`, each with the tag it was placed at (`places`) or why it
// was dropped; `tags` are the tags the walk reached.
void log_command_places(
    const renderer::FrameRecording& recording,
    std::span<const std::uint32_t> tags,
    std::span<const std::size_t> places
) {
    // A malformed recording can contain many commands; the first eight bound each warning's detail.
    constexpr std::size_t kMostDetails = 8;

    // The first kMostDetails commands, each placed or dropped.
    for (std::size_t n = 0; n < std::min(places.size(), kMostDetails); ++n) {
        const renderer::FrameCommand& command = recording.commands[n];

        // Report surviving commands too, so a partial match identifies its successful anchor.
        if (places[n] != renderer::kDropped) {
            log::warn(
                "frame recorder: command {} {} anchor {:08x} at tag {}",
                n,
                renderer::frame_op_name(command.op),
                command.anchor,
                places[n]
            );
            continue;
        }

        const char* reason = "inherits dropped predecessor";

        // An anchor can be missing entirely or already behind the forward-only search cursor.
        if (command.anchor != 0) {
            const bool found = std::find(tags.begin(), tags.end(), command.anchor) != tags.end();

            reason = found ? "tag only before preceding placement" : "no tag reached";
        }

        log::warn(
            "frame recorder: command {} {} anchor {:08x} dropped: {}",
            n,
            renderer::frame_op_name(command.op),
            command.anchor,
            reason
        );
    }
}

}  // namespace

void note_recorder_drops(
    const renderer::FrameRecording& recording,
    std::span<const std::uint32_t> tags,
    std::span<const std::size_t> places,
    std::uint32_t chain
) {
    const std::size_t dropped =
        static_cast<std::size_t>(std::count(places.begin(), places.end(), renderer::kDropped));
    stats::gauge("recorder anchors missed", static_cast<double>(dropped));

    // Told as the dropped anchors are (tell_dropped_anchors): a few in a row in each level and game
    // context, so that a screen reached late in a session is still told.
    if (dropped == 0 || !tell_dropped_anchors()) {
        return;
    }

    log::warn(
        "frame recorder: {} of {} commands dropped (chain {:08x}, recording {}, {} tags; frame {}, "
        "level {}, {})",
        dropped,
        recording.commands.size(),
        chain,
        recording.serial,
        tags.size(),
        g->index,
        g_recorder_situation.level,
        g_recorder_situation.context
    );

    // The commands' detail only for a situation's first drop: those told after it in the same
    // situation are mostly the same list sent again.
    static RecorderSituation detailed_for{-2, {}};

    // A situation already detailed is told without the detail.
    if (g_recorder_situation == detailed_for) {
        return;
    }

    detailed_for = g_recorder_situation;

    log_command_places(recording, tags, places);
}

void log_camera(const host::GameState& state, bool world_ran) {
    // OPENRAC_CAM_LOG: the camera each frame is drawn from (position, forward, up), in the log.
    static const bool& cam_log =
        stats::probe("OPENRAC_CAM_LOG", "the camera each tick is drawn from, in the log");

    // Only while the switch is on.
    if (cam_log) {
        log::info(
            "cam {} {:.3f} {:.3f} {:.3f} f {:.4f} {:.4f} {:.4f} u {:.4f} {:.4f} {:.4f} world {}",
            g->index,
            state.camera_position[0],
            state.camera_position[1],
            state.camera_position[2],
            state.forward[0],
            state.forward[1],
            state.forward[2],
            state.up[0],
            state.up[1],
            state.up[2],
            world_ran ? 1 : 0
        );
    }
}

namespace {

// The OPENRAC_TRACE file, opened on first use (nullptr: no trace).
std::FILE* trace_file() {
    // NOLINTNEXTLINE(misc-const-correctness): the trace is written through it (write_trace_line)
    static std::FILE* trace = [] {
        const std::optional<std::string> path = env_string(env::Var::Trace);
        // NOLINTNEXTLINE(misc-const-correctness): returned as the trace, written through it
        std::FILE* f = path && !path->empty() ? std::fopen(path->c_str(), "w") : nullptr;

        // A trace file that cannot be made is said once.
        if (path && f == nullptr) {
            log::warn("OPENRAC_TRACE: cannot write {}", *path);
        }

        return f;
    }();

    return trace;
}

// The part of the last tick's trace line after "c" (the level onwards), which a kept picture
// repeats.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the trace's free functions carry no state pointer (11.4)
std::string g_trace_rest;

// Writes one line of OPENRAC_TRACE: the window frame and the frames since control, then `rest`.
void write_trace_line(std::FILE* trace, const std::string& rest) {
    std::string line = std::format(
        "{{\"f\":{},\"c\":{}",
        g->index,
        g_route.control < 0 ? std::string("null")
                            : std::to_string(static_cast<std::int64_t>(g->index) - g_route.control)
    );
    line += rest;
    std::fwrite(line.data(), 1, line.size(), trace);
    std::fflush(trace);  // a crash keeps every tick before it
}

}  // namespace

void trace_tick(const host::GameState& state, std::uint32_t draws) {
    // OPENRAC_TRACE=FILE: one JSON line a window frame, for port/tools/regress
    // (docs/port/REGRESSION.md): f the window frame, c frames since control (null before), lv the
    // level (-1 the boot program), m the game mode, cam/fw the camera's position and forward row,
    // hp/hr/hs the hero's position, rotation and state, mb the live mobys, dr the layers the game
    // drew, k 1 on a frame that kept the last picture (trace_kept).
    if (std::FILE* trace = trace_file()) {
        const auto num = [](float v) {
            return std::isfinite(v) ? std::format("{:.4f}", v) : std::string("null");
        };
        const auto vec = [&](const float* v) {
            return std::format("[{},{},{}]", num(v[0]), num(v[1]), num(v[2]));
        };
        std::string line = std::format(
            ",\"lv\":{},\"m\":{},\"cam\":{},\"fw\":{}",
            g_route.level,
            g_route.mode,
            vec(state.camera_position.data()),
            vec(state.forward.data())
        );
        float hp[3]{};
        float hr[3]{};
        std::int32_t hs = 0;

        // A game that reports its hero adds the hero's place, turn and state.
        if (openrac_game_hero != nullptr && openrac_game_hero(hp, hr, &hs) != 0) {
            line += std::format(",\"hp\":{},\"hr\":{},\"hs\":{}", vec(hp), vec(hr), hs);
        }

        line += std::format(",\"mb\":{},\"dr\":{}", state.mobys.size(), draws);
        g_trace_rest = line;
        write_trace_line(trace, line + "}\n");
    }
}

void trace_kept() {
    // Only once a trace is open and a tick has written its line.
    if (std::FILE* trace = trace_file(); trace != nullptr && !g_trace_rest.empty()) {
        write_trace_line(trace, g_trace_rest + ",\"k\":1}\n");
    }
}

bool run_over() {
    // OPENRAC_CONTROL_FRAMES=N: the run ends N frames after control (a route's length).
    static const std::int64_t control_frames = env::integer(env::Var::ControlFrames, -1);

    // The run's length is counted from control, once both are known.
    if (control_frames >= 0 && g_route.control >= 0
        && static_cast<std::int64_t>(g->index) >= g_route.control + control_frames) {
        log::info("{} frames after control: the run ends", control_frames);
        return true;
    }

    return false;
}

void dump_ram(std::span<const std::uint8_t> ram) {
    // OPENRAC_DUMP_RAM=FRAME: the game's active main memory at that frame, to ram_FRAME.bin.
    static const std::optional<std::uint64_t> dump_ram = env_frame(env::Var::DumpRam);

    // Only the frame the switch names is written.
    if (dump_ram && g->index == *dump_ram) {
        const std::string path = std::format("ram_{}.bin", g->index);

        // A file that cannot be made is left unwritten, without a word.
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): closed two lines down
        if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fwrite(ram.data(), 1, ram.size(), f);
            std::fclose(f);  // NOLINT(cppcoreguidelines-owning-memory): opened above
            log::info("main memory written to {}", path);
        }
    }
}

void log_tick_state(
    std::span<const std::uint8_t> ram, const host::GameState& state, int level, std::uint32_t draws
) {
    log::info(
        "frame {}: level {}, camera {:.1f} {:.1f} {:.1f}, forward {:.2f} {:.2f} {:.2f}, "
        "fov {:.3f}, {} mobys, layers drawn {:#x}",
        g->index,
        level,
        state.camera_position[0],
        state.camera_position[1],
        state.camera_position[2],
        state.forward[0],
        state.forward[1],
        state.forward[2],
        state.tan_half_fov_y,
        state.mobys.size(),
        draws
    );

    // A game with a front end table gives its mode, dialog, level and pad words.
    if (const openrac_front_end* fe = openrac_game_front_end) {
        // The first pad's block: +0x100 the sticks, +0x194 its socket, +0x198 its state,
        // +0x1A0 the buttons held, +0x1A4 the raw word.
        // The level's own game mode (openrac_game_mode: rac1's level copy of its mode word, 6 in
        // the ship's landing, 2 in a cutscene, 0 in play), or -1 outside a level.
        std::uint32_t level_mode = 0xFFFFFFFFu;

        // A game with no level mode, or outside a level, reads -1.
        if (openrac_game_mode == nullptr || openrac_game_mode(&level_mode) == 0) {
            level_mode = 0xFFFFFFFFu;
        }

        log::info(
            "  mode {} level mode {} dialog kind {} step {} level word {} title exit {} pad {:#x}",
            static_cast<int>(word_at(ram, fe->game_mode)),
            static_cast<int>(level_mode),
            static_cast<int>(word_at(ram, fe->dialog)),
            static_cast<int>(word_at(ram, fe->dialog + 0x1C)),
            static_cast<int>(word_at(ram, fe->level)),
            static_cast<int>(word_at(ram, fe->title_exit)),
            word_at(ram, fe->pad + 0x1A4)
        );
        float axes[4]{};

        std::memcpy(axes, ram.data() + fe->pad + 0x100, sizeof axes);
        log::info(
            "  pad socket {} state {} held {:#x}, right {:.3f} {:.3f}, left {:.3f} {:.3f}",
            word_at(ram, fe->pad + 0x194),
            word_at(ram, fe->pad + 0x198),
            word_at(ram, fe->pad + 0x1A0),
            axes[0],
            axes[1],
            axes[2],
            axes[3]
        );
    }

    log::info(
        "  fog colour {:.0f} {:.0f} {:.0f}, depth {:.0f} to {:.0f}, F {:.0f} to {:.0f}",
        state.fog_colour[0] * 255,
        state.fog_colour[1] * 255,
        state.fog_colour[2] * 255,
        state.fog_near,
        state.fog_far,
        state.fog_near_f,
        state.fog_far_f
    );

    // A game whose profile reads MobyProc's draw distance counts the mobys it culls.
    if (state.moby_view) {
        // How many of the live mobys MobyProc's distance test leaves undrawn, and fades.
        std::size_t culled = 0;
        std::size_t fading = 0;

        // Each live moby whose 0x100-byte record is in memory.
        for (const host::LiveMoby& m : state.mobys) {
            // A record past the end of the game's memory is not read.
            if (m.address + 0x100 > ram.size()) {
                continue;
            }

            const auto fade = g->render.profile->moby_distance_fade(ram.data() + m.address, state);

            culled += fade ? 0 : 1;
            fading += fade && *fade < 0x80 ? 1 : 0;
        }

        log::info(
            "  moby draw cap {} units, near plane {:.0f}: {} of {} mobys beyond their draw "
            "distance, {} fading",
            state.moby_view->draw_cap,
            state.moby_view->near_plane,
            culled,
            state.mobys.size(),
            fading
        );
    }

    static const std::optional<std::uint64_t> fx_dump = env_frame(env::Var::FxDump);

    // OPENRAC_FX_DUMP=FRAME: each effect quad, for the 100 ticks from that frame.
    if (fx_dump && g->index >= *fx_dump && g->index < *fx_dump + 100) {
        // One line for each quad.
        for (const renderer::EffectQuad& e : g->effects) {
            log::info(
                "    quad {:.1f} {:.1f} {:.1f} {:.2f} | {:.1f} {:.1f} {:.1f} | "
                "{:.1f} {:.1f} {:.1f} | {:.1f} {:.1f} {:.1f} rgba {:#x} "
                "st {:.2f},{:.2f} {:.2f},{:.2f} {}",
                e.corner[0][0],
                e.corner[0][1],
                e.corner[0][2],
                e.corner[0][3],
                e.corner[1][0],
                e.corner[1][1],
                e.corner[1][2],
                e.corner[2][0],
                e.corner[2][1],
                e.corner[2][2],
                e.corner[3][0],
                e.corner[3][1],
                e.corner[3][2],
                e.rgba[0],
                e.st[0][0],
                e.st[0][1],
                e.st[3][0],
                e.st[3][1],
                effects_dump::look(e)
            );
        }
    }

    // The first sky sprite: its record's colour at +4, size at +0x1C and alpha at +3 (assumed).
    if (!g->sky_sprites.empty()) {
        const auto& [r, tex0] = g->sky_sprites.front();
        float size = 0.0f;

        std::memcpy(&size, r.data() + 0x1C, 4);
        log::info(
            "  {} sky sprites; the first RGBA {:#x} size {:.3f} TEX0 {:#x} ALPHA {:#x}",
            g->sky_sprites.size(),
            r[4] | r[5] << 8 | r[6] << 16 | static_cast<std::uint32_t>(r[7]) << 24,
            size,
            tex0,
            r[3]
        );
    }

    // The particles counted by their kind, the low two bits of the record's second byte (assumed).
    if (!g->particles.empty()) {
        int kinds[4] = {0, 0, 0, 0};

        // Each particle's kind.
        for (const State::Particle& p : g->particles) {
            kinds[p.record[1] & 3]++;
        }

        log::info(
            "  {} particles (sprites {}, flat {}, lines {}, ribbons {})",
            g->particles.size(),
            kinds[0],
            kinds[1],
            kinds[2],
            kinds[3]
        );
    }

    // The first effect quad.
    if (!g->effects.empty()) {
        const renderer::EffectQuad& e = g->effects.front();

        log::info(
            "  {} effect quads; the first at {:.1f} {:.1f} {:.1f}, "
            "{}, RGBA {:#x}",
            g->effects.size(),
            e.corner[0][0],
            e.corner[0][1],
            e.corner[0][2],
            effects_dump::look(e),
            e.rgba[0]
        );
    }

    // rac1's load stage, retries and sound state words (assumed: these addresses are rac1's).
    log::info(
        "  load stage {:#x} retries {} snd state {:#x}",
        word_at(ram, 0x0015EF48),
        word_at(ram, 0x0015EFBC),
        word_at(ram, word_at(ram, 0x001517D0) + 8) & 0xFFFF
    );
}

namespace {

// Logs one moby `m` near the hero, `d` away (log_mobys_near_hero): its state, animation, place and
// the words it updates and draws with.
void log_near_moby(std::span<const std::uint8_t> ram, const host::LiveMoby& m, float d) {
    const std::uint8_t* b = ram.data() + m.address;
    float sphere[4];
    float t = 0.0f;

    std::memcpy(sphere, b, sizeof sphere);
    const std::uint32_t anim = g->render.profile->moby_anim_fields();
    const std::uint32_t update_at = g->render.profile->moby_update();
    const std::uint32_t pvars_at = g->render.profile->moby_pvars();

    std::memcpy(&t, b + anim + 4, 4);
    log::info(
        "moby {} class {} at {:#x}: state {} mode {:#06x} seq {} frame {} t {:.2f} "
        "pos {:.2f} {:.2f} {:.2f} dist {:.2f} radius {:.2f} "
        "update {:#x} pvars {:#x} draw {} {} {:#x}",
        g->index,
        m.class_id,
        m.address,
        b[0x20],
        static_cast<unsigned>(b[0x34] | b[0x35] << 8),
        b[anim + 2],
        b[anim],
        t,
        m.matrix[12],
        m.matrix[13],
        m.matrix[14],
        d,
        sphere[3],
        word_at(ram, m.address + update_at),
        word_at(ram, m.address + pvars_at),
        b[0x30],
        b[0x31],
        static_cast<unsigned>(b[0x32] | b[0x33] << 8)
    );
}

}  // namespace

void log_mobys_near_hero(std::span<const std::uint8_t> ram, const host::GameState& state) {
    // OPENRAC_MOBY_LOG=N[:RADIUS]: every N ticks, the mobys within RADIUS game units of the hero
    // (default 20) in the log: class, address, state, mode bits, animation, position, the distance,
    // the collision radius and the update function, for seeing what an object is doing.
    static const std::optional<std::string_view> moby_log = env::value(env::Var::MobyLog);

    // N read as std::atoi read it, held to int's range, where atoi's answer was undefined.
    static const std::int64_t moby_every =
        std::min<std::int64_t>(env::read_integer(moby_log, 10, 0), std::numeric_limits<int>::max());

    // Every N ticks, while the switch is set.
    if (moby_every > 0 && g->index % static_cast<std::uint64_t>(moby_every) == 0) {
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): moby_every is 0 when it is unset
        const std::size_t colon = moby_log->find(':');

        const float radius =
            colon != std::string_view::npos
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access): set, as above
                ? static_cast<float>(env::read_number(moby_log->substr(colon + 1), 0.0))
                : 20.0f;
        const host::LiveMoby* hero = nullptr;

        // The hero is the moby of class 0.
        for (const host::LiveMoby& m : state.mobys) {
            // The first class 0 moby is the hero.
            if (m.class_id == 0) {
                hero = &m;
                break;
            }
        }

        // Each moby within the radius of the hero.
        for (const host::LiveMoby& m : state.mobys) {
            // No hero, or a record past the end of the game's memory: nothing to log.
            if (hero == nullptr || m.address + 0x100 > ram.size()) {
                continue;
            }

            const float dx = m.matrix[12] - hero->matrix[12];
            const float dy = m.matrix[13] - hero->matrix[13];
            const float dz = m.matrix[14] - hero->matrix[14];
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);

            // A moby beyond the radius is left out.
            if (d > radius) {
                continue;
            }

            log_near_moby(ram, m, d);
        }
    }
}

}  // namespace openrac::frontend
