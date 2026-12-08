// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the port measures about itself, for the debug overlay (game/common/debug_overlay.h) and the
// per-frame dump (--debug-dump): counters, timed sections and the frames they belong to. Any code
// of the port may count and time through here; nothing here draws or knows OpenGL (the renderer
// installs the GPU timers: renderer/gl/gl_stats.h).
//
// The shape is OpenGOAL's frame profiler (game/graphics/opengl_renderer/Profiler.h; ISC License,
// Copyright (c) 2020-2026 OpenGOAL Team): a tree of named sections per frame, each with its time
// and the draw calls and triangles made inside it. Here the tree is a flat list with depths, a
// frame is one picture shown (a game tick's own, or one drawn between two ticks), and a section may
// also be timed on the GPU.
//
//     stats::count(stats::Counter::DrawCalls);        // always counted: one add
//     { stats::Scope s("mobys", stats::kGpu); ... }   // timed while someone is looking
//     stats::gauge("ui quads", quads.size());         // a value of this frame, by name
//
// Counters are always on (an add each). Sections, gauges and the frame history only work while
// enabled() (the overlay is shown or a dump is open); otherwise each costs one test of a bool.
// Optional Tracy scopes record independently of these clients and their frame ownership.
// The window thread opens and publishes frames. The render worker borrows a frame's recording
// while executing its job, independently of the window thread opening the next tick. GPU results
// are queued back to the window thread; game timing fields stay on the window thread.

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/profiler.h"

namespace openrac::stats {

// ---- Counters: per frame, set to zero when a frame begins ----

// The things the port counts in every frame, as it hands work to the GPU.
enum class Counter : std::uint8_t {
    DrawCalls,
    Triangles,
    TextureUploads,  // images given to the GPU (glTexImage2D with pixels)
    TextureUploadBytes,
    BufferUploadBytes,  // vertex, index and uniform data given to the GPU
    ProgramBinds,       // changes of shader program
    FramebufferBinds,
    Count,  // the number of counters, not a counter
};

// The number of counters: the size of a frame's counter array.
inline constexpr std::size_t kCounterCount = static_cast<std::size_t>(Counter::Count);

// Returns the counter's name as the dump writes it ("draw_calls"); "?" for Count.
const char* counter_name(Counter counter);

// The counts of the frame this thread records, by Counter, zeroed when a frame begins. One per
// thread, so not atomic: take_frame and restore_frame carry them with the frame between threads.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read inline by count()
extern thread_local std::array<std::uint64_t, kCounterCount> g_counters;

// Adds `by` to `counter` in the open frame, whether or not anyone is looking. Hot path: one add.
inline void count(Counter counter, std::uint64_t by = 1) {
    g_counters[static_cast<std::size_t>(counter)] += by;
}

// ---- Who is looking ----

// Whether any client wants the measurements, set by set_enabled. Atomic, relaxed: set_enabled
// writes it on the window thread and the render worker reads it too.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read inline by enabled()
extern std::atomic<bool> g_enabled;

// Returns whether sections, gauges and the frame history are being kept: true while any client
// wants them.
inline bool enabled() {
    return g_enabled.load(std::memory_order_relaxed);
}

// Independent consumers of the profiler's measurements.
enum class Client : std::uint8_t {
    Overlay,
    Dump,
    FrameCounter,
    Capture,  // a performance capture (common/perf_capture.h)
    Count     // the number of clients, not a client
};

// Turns `client`'s want of the measurements on or off; the overlay, dump, frame counter and capture
// each ask on their own. Measuring stays on while any of them wants it; when the last one stops,
// the open frame is closed and its open sections dropped.
void set_enabled(Client client, bool on);

// ---- Sections: timed parts of a frame ----

inline constexpr unsigned kGpu = 1;  // Scope: time the section's GL commands on the GPU as well

// One timed part of a frame: its name, where it sits in the tree, its times and the drawing done
// inside it.
struct Section {
    std::pmr::string name;  // given to Scope or lap
    int depth = 0;          // how many sections it sits inside; 0 at the top
    double cpu_ms = 0.0;    // from its start to its end on the CPU
    double gpu_ms = -1.0;   // -1: not measured (not asked for, no timer queries, or not back yet)
    std::uint64_t draw_calls = 0;  // made while it was open, nested sections included
    std::uint64_t triangles = 0;   // made while it was open, nested sections included
    double gpu_fragments = -1.0;   // fragment shader runs on the GPU; -1: not counted
};

// Times from its construction to its destruction, in the frame that is open. Sections nest.
class Scope {
public:
    // Opens a section called `name` in the open frame, while enabled(); `flags` may hold kGpu.
    // `location` names the Tracy zone. Without an open frame nothing is recorded.
    explicit Scope(
        std::string_view name,
        unsigned flags = 0,
        [[maybe_unused]] std::source_location location = std::source_location::current()
    )
#ifdef OPENRAC_TRACY
        : m_trace(name, (flags & kGpu) != 0, location)
#endif
    {
        // Sections are kept only in a frame being recorded, which there is only while someone is
        // looking.
        begin(name, flags);
    }

    // Colours a CPU wait in Tracy without changing debug-overlay section accounting.
    explicit Scope(
        std::string_view name,
        [[maybe_unused]] profiling::ZoneColour colour,
        [[maybe_unused]] std::source_location location = std::source_location::current()
    )
#ifdef OPENRAC_TRACY
        : m_trace(name, colour, location)
#endif
    {
        // Overlay timing remains opt-in even when Tracy is connected.
        begin(name, 0);
    }

    // Ends the section, if one was opened.
    ~Scope() {
        // Only a section that was opened has anything to end.
        if (m_index >= 0) {
            end();
        }
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    // Adds the section to the open frame and starts its timers; does nothing when no frame is open.
    void begin(std::string_view name, unsigned flags);
    // Stops the timers and stores the section's time and counts; does nothing when its frame has
    // closed or another section is innermost.
    void end();

#ifdef OPENRAC_TRACY
    // The Tracy zone, which records on its own whatever the overlay does.
    profiling::Zone m_trace;
#endif
    // The section's index in its frame; -1 when none was opened.
    int m_index = -1;
    // True when a GPU timer was started for it.
    bool m_gpu = false;
    // The serial of the frame it was opened in.
    std::uint64_t m_serial = 0;
};

// Records a top-level section that ends now and began where the last top-level section ended (or
// the frame began): for timing the stretches of a long function without bracing them. Does nothing
// while a section is open or nothing is measured.
void lap(std::string_view name);

// Sets a value of the frame that is open, by name (the last one given wins). Does nothing while
// nothing is measured.
void gauge(std::string_view name, double value);
// Adds `value` to a value of the frame that is open, by name, starting from 0 in each frame. Does
// nothing while nothing is measured.
void add_gauge(std::string_view name, double value);

// Returns the innermost section open now, its name ("hud", "ties solid"); empty when none is or
// nothing is measured. The view is valid until the next change to the recorded sections.
std::string_view open_section();

// ---- Frames ----

// What a frame's picture is.
enum class FrameKind : std::uint8_t {
    Tick,     // a game tick's own picture (or, without a window, the tick itself)
    Between,  // a picture drawn between two ticks, the scene part way from one to the next
    Picture,  // a full-screen picture the game shows itself (a movie's frame, a boot still)
    Held,     // the last tick drawn again while the game is paused
};

// Returns the kind's name as the dump writes it ("tick"); "?" for a value outside the enum.
const char* frame_kind_name(FrameKind kind);

// One frame's measurements: its times, counters, sections and gauges.
//
// The history ring holds kHistory of them and reuses each in place. Copying one copies its sections
// and gauges into the default memory resource.
struct Frame {
    // Makes an empty frame whose sections and gauges allocate from `storage`, which outlives it.
    explicit Frame(std::pmr::memory_resource* storage = std::pmr::get_default_resource())
        : sections(storage),
          gauges(storage) {}

    std::uint64_t serial = 0;          // counts every frame begun
    std::uint64_t tick = 0;            // the game tick it shows
    FrameKind kind = FrameKind::Tick;  // what its picture is
    float alpha = 1.0f;        // how far from the last tick's scene to this tick's (1: all the way)
    double start_s = 0.0;      // seconds since the program's first frame
    double interval_ms = 0.0;  // to the next frame's start: the frame time
    double game_ms = 0.0;      // the game's own code since the last tick (a tick's frame only)
    bool closed = false;       // true once the frame is over and its fields are final
    int pending_gpu = 0;       // GPU times asked for and not back yet
    // The GPU's time for the whole frame, where the backend measures it around all its work
    // (gpu_frame_begin); -1 when it does not.
    double gpu_frame_ms = -1.0;
    // Pass sampling (set_pass_sampling) was on when it began; and the GPU ended its render pass
    // around each timed section, so that its sections' GPU times are their own (and the frame's
    // whole GPU time is longer than it would be).
    bool passes_sampled = false;
    bool passes_split = false;
    // The counters as they stood when it closed; the sections in the order they were added; the
    // gauges in the order first given.
    std::array<std::uint64_t, kCounterCount> counters{};
    std::pmr::vector<Section> sections;
    std::pmr::vector<std::pair<std::pmr::string, double>> gauges;

    // Returns the CPU time of the top-level sections of that name, added together; 0 when there is
    // none.
    [[nodiscard]] double cpu_ms(std::string_view section) const;
    // Returns the frame's GPU time: the whole frame's where the backend measured it, else the sum
    // of the sections timed on the GPU; -1 when none was.
    [[nodiscard]] double gpu_ms() const;
};

// A frame being recorded: its slot of the history ring and what is open in it (stats.cpp).
struct Recording;

// A frame being recorded, taken off the thread that recorded it, to hand to another.
//
// A recording stays in the history ring. Transferring it copies only this inline handle and
// counters; the frame's sections and gauges retain their backing storage.
struct FrameContext {
    Recording* recording = nullptr;                       // the frame, or null when none was open
    std::array<std::uint64_t, kCounterCount> counters{};  // its counts so far (g_counters)
};

// Takes the frame this thread records off it, with its counters, and returns it; the thread then
// records nothing until a frame is restored or begun.
[[nodiscard]] FrameContext take_frame();
// Makes `context`'s frame the one this thread records, with its counters, and empties `context`.
void restore_frame(FrameContext& context);

// Records into a frame taken with take_frame for as long as it lives, on the thread that makes it,
// then hands the frame back to `context` and restores what the thread recorded before.
class FrameBinding {
public:
    // Makes `context`'s frame the one this thread records; `context` outlives the binding.
    explicit FrameBinding(FrameContext& context);
    // Hands the frame, with its counters, back to `context`, and restores the thread's own.
    ~FrameBinding();
    FrameBinding(const FrameBinding&) = delete;
    FrameBinding& operator=(const FrameBinding&) = delete;

    // The main thread consumed the worker result. Publish it if a newer tick is already open.
    void complete();

private:
    // Where the frame goes back when the binding ends.
    FrameContext& m_context;
    // What the thread recorded before the binding, restored when it ends.
    FrameContext m_previous;
};

// Marks the calling thread as the render worker: its GPU results are queued, and delivered to
// history on the window thread by collect_gpu_results.
void enter_render_thread();
// Delivers the GPU results the render worker queued to their frames, on the window thread. A
// result for a frame still being recorded elsewhere stays queued.
void collect_gpu_results();

// Closes the open frame and opens the next. Called once per picture shown (and once per tick
// without a window). Cheap while not enabled(): the counters are zeroed and nothing is kept.
void begin_frame(FrameKind kind, std::uint64_t tick, float alpha = 1.0f);

// Sets the tick and alpha of the open frame, once they are known. Does nothing when no frame is
// open.
void set_frame(std::uint64_t tick, float alpha);

// Marks where the game's own code stops running (the port takes over to draw). The time between a
// resume and the next yield is the game's, given to the next tick's frame.
void game_yielded();
// Marks where the game's own code starts running again.
void game_resumed();

// How many frames the ring keeps, the open one among them: the history holds one fewer.
inline constexpr std::size_t kHistory = 512;
// Returns a closed frame, the newest first: history(0) is the last one closed. Null past the end.
const Frame* history(std::size_t back);
// Returns how many closed frames history() holds, at most kHistory - 1.
std::size_t history_size();

// ---- GPU timers: installed by the renderer (renderer/gl/gl_stats.h) ----

// The renderer's GPU timer, called by Scope and begin_frame. A null member is not called.
struct GpuHooks {
    // Starts timing what is drawn from now for that frame's section; false if it cannot (a timer
    // is already running: they do not nest).
    bool (*begin)(std::uint64_t serial, int section) = nullptr;
    // Stops the timer begin started.
    void (*end)() = nullptr;
    // Once a frame: hands over the times that came back (gpu_result).
    void (*poll)() = nullptr;
};

// Installs the renderer's GPU timer; a GpuHooks of nulls removes it.
void set_gpu_hooks(const GpuHooks& hooks);
// Returns whether a GPU timer is installed.
bool gpu_timers();
// Stores the GPU time `ms` of section `section` of frame `serial`, as the renderer gets it back.
// Ignored when the frame has left the ring or has no such section.
void gpu_result(std::uint64_t serial, int section, double ms);

// Sets pass sampling: on a tile-based GPU (a phone's) a section's GPU time is only its own when its
// render pass is ended around it, which slows the frame. With sampling on, the backend does that
// in one drawn frame of `every` (0: never) and tells which (gpu_passes_split); the others keep
// their whole-frame GPU time true. The performance capture turns it on while it records.
void set_pass_sampling(int every);
// Returns the pass sampling set: one drawn frame in this many, 0 for none.
int pass_sampling();
// Marks frame `serial` as one whose render passes the backend ended around its timed sections.
void gpu_passes_split(std::uint64_t serial);

// The fragment shader runs of a section timed in a split frame (pipeline statistics), for its
// overdraw: a full-screen pass over each pixel once counts the picture's pixels. Comes before
// the section's gpu_result.
void gpu_fragments(std::uint64_t serial, int section, double count);

// The GPU time of a whole frame, timed by a backend around all of its work. Vulkan does this
// outside its render passes: on a tiled GPU (Adreno, Mali) a timestamp inside a render pass is
// written per tile and says nearly nothing, and the GPU-driven draws are recorded after the
// sections that asked for them. kNoFrame is the serial gpu_frame_begin returns when no frame is
// open or nobody measures.
inline constexpr std::uint64_t kNoFrame = ~0ull;
// Returns the open frame's serial, counted as waiting for its whole-frame GPU time; kNoFrame when
// no frame is open or nobody measures.
std::uint64_t gpu_frame_begin();
// Stores the whole-frame GPU time `ms` of frame `serial`; ignored once the frame has left the ring.
void gpu_frame_result(std::uint64_t serial, double ms);
#if defined(OPENRAC_GPU_MARKERS)
// Returns the name of section `section` of frame `serial`, for the GPU debug markers; empty when
// the frame has left the ring or has no such section.
std::string gpu_section_name(std::uint64_t serial, int section);
#endif

// ---- The dump: one JSON object per frame, one per line (docs/port/DEBUGGING.md) ----

// Opens the dump at `path`, closing one that is open, and keeps measuring on for it; it starts with
// the next frame begun. False when the file cannot be written: `error` then says so. The dump is
// closed when the program ends.
bool open_dump(const std::string& path, std::string& error);
// Writes the frames still held and closes the dump; also done when the program ends. Does nothing
// when no dump is open.
void close_dump();
// Returns whether a dump is open.
bool dumping();

// ---- A frame reader: each closed frame handed to code, in order, as the dump writes it ----
//
// The reader is called with each frame once its GPU times are back (or it has waited as long as
// the dump waits), from the thread that begins frames. One reader at a time: setting one replaces
// the last, from the next frame begun on; null removes it. It keeps the measurements on
// (Client::Capture) while it is set. The performance capture is the reader (common/perf_capture.h).

// The reader: a function given each frame, with the `user` pointer given to set_reader.
using FrameReader = void (*)(const Frame& frame, void* user);

// Sets the frame reader and its `user` pointer, which the reader's owner keeps alive while it is
// set; null removes it.
void set_reader(FrameReader reader, void* user);

// ---- Probes: the OPENRAC_* switches read from the environment ----
//
// A switch that is on when its variable is set, as the port's probes always were, kept in a list
// so the overlay can show them and turn them on and off while the game runs:
//
//     static const bool& cam_log = stats::probe("OPENRAC_CAM_LOG", "the camera of each tick, in the log");
//
// The variable is a flag of common/env.h's table, read through env::flag; each probe's row reads
// as Truth::Set. A name the table does not hold as a flag starts off, with a warning in the log.

// One OPENRAC_* switch: its variable, what it does, and whether it is on.
struct Probe {
    const char* variable;  // the environment variable, as "OPENRAC_CAM_LOG"
    const char* what;      // what it does, for the overlay
    bool on;               // on now; the overlay may flip it while the game runs
};

// Returns the switch of `variable`: made on the first call, the same one after. `what` says what it
// does, for the overlay. Both strings live as long as the program. Callable from any thread: making
// a probe takes a lock.
const bool& probe(const char* variable, const char* what);
// Returns every probe made so far, in the order made. The list itself is not locked.
std::vector<Probe*>& probes();

// ---- Shader sources: the GLSL files built into the program (cmake/Window.cmake) ----
//
// Each embedded file with its path under port/ and its text as built in, and the port/ folder the
// build read them from: what a program's sources are matched against to find the files to read
// again (renderer/gl/gl_stats.h, reload).

// One GLSL file built into the program.
struct ShaderFile {
    const char* path;  // under port/, as "renderer/shaders/direct.vert"
    const char* text;  // its text as built in
};

// Adds a built-in shader file to the list; both strings live as long as the program. Returns 0, so
// the generated code can call it from a namespace-scope initialiser (cmake/Window.cmake).
int embedded_shader(const char* path, const char* text);
// Sets the port/ folder the build read the shaders from. Returns 0, as embedded_shader does.
int embedded_shader_root(const char* port_dir);
// Returns the built-in shader files, in the order they were added.
const std::vector<ShaderFile>& embedded_shaders();
// Returns the port/ folder the shaders were built from; "" when no shader was built in.
const char* shader_root();

// ---- The host process ----

// What the system says of the process's memory (process.cpp).
struct ProcessMemory {
    std::uint64_t resident = 0;   // bytes of physical memory the process holds
    std::uint64_t footprint = 0;  // what the system charges it for, where it says (macOS); else 0
    std::uint64_t peak = 0;       // the most resident so far, where the system says; else 0
};

// Returns what the system says of the process's memory; a figure it cannot read is 0.
ProcessMemory process_memory();

// Returns the seconds of processor time the process has used (all threads), for a CPU load figure;
// 0 when the system does not say.
double process_cpu_seconds();

}  // namespace openrac::stats
