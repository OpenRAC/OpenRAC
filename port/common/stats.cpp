// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The measurements (stats.h): the counters, the ring of frames with their sections and gauges, the
// dump and the frame reader, the probes and the list of built-in shaders. The host process's
// figures are in process.cpp.

#include "common/stats.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "common/env.h"
#include "common/log.h"

namespace openrac::stats {

// Both are read by stats.h's inline functions, which the hot paths call, so they stay variables.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read inline by count()
std::array<std::uint64_t, kCounterCount> g_counters{};
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read inline by enabled()
bool g_enabled = false;

namespace {

// The measurements' state that is not made on first use (State is), reached through `g_stats` by
// the free functions of stats.h.
//
// `pass_sampling`: atomic, needs no lock; set_pass_sampling writes it from any thread, and it is
// read when a frame begins and by the backend's render thread.
struct Stats {
    // One drawn frame in this many has its render passes split (0: none), as set_pass_sampling
    // sets it.
    std::atomic<int> pass_sampling = 0;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the free-function API
constinit Stats g_stats;
#ifdef OPENRAC_TRACY
// The Tracy zone of the game's code while it runs, opened by game_resumed and closed by
// game_yielded.
thread_local std::optional<profiling::Zone> simulation_zone;
#endif

using Clock = std::chrono::steady_clock;

// Closes a dump file when its owner lets it go.
struct FileCloser {
    // Closes `file`.
    void operator()(std::FILE* file) const {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): DumpFile's unique_ptr owns `file`
        std::fclose(file);
    }
};

// The dump's file, closed when reset or destroyed.
using DumpFile = std::unique_ptr<std::FILE, FileCloser>;

// Returns the milliseconds from `from` to `to`.
double ms_between(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

// A section begun and not yet ended, with what it needs to finish.
struct OpenSection {
    int index;                            // its index in the open frame's sections
    Clock::time_point started;            // when it began
    std::uint64_t draw_calls, triangles;  // the counters when it began, to take its own share
};

// How many frames a frame waits for its GPU times before it is written without them.
constexpr std::uint64_t kDumpWait = 16;

// Everything the measurements keep, made on first use (state()).
//
// Used by the measurements' owner of the moment (stats.h's file comment says how that passes);
// `probes_mutex` guards the making of probes, which any thread may do.
struct State {
    // Fills the ring with kHistory empty frames that allocate from `frame_storage`.
    State() {
        frames.reserve(kHistory);

        // Every slot exists from the start, so a frame begun later reuses a slot and does not make
        // one.
        for (std::size_t index = 0; index < kHistory; ++index) {
            frames.emplace_back(&frame_storage);
        }
    }

    std::mutex probes_mutex;  // Guards lazy probe registration across game and render threads.
    // Each consumer can stop without disabling the others' measurements.
    std::array<bool, static_cast<std::size_t>(Client::Count)> clients{};
    // The frames, a ring by serial; frames[serial % kHistory]. `open`: the one being filled.
    // The history has one measurement owner at a time. Pool its small buffers and labels
    // so filling a new ring slot does not allocate each section and gauge from the heap.
    std::pmr::unsynchronized_pool_resource frame_storage;
    std::vector<Frame> frames;
    std::uint64_t next_serial = 0;     // the serial the next frame gets
    Frame* open = nullptr;             // the frame being filled, or null
    std::size_t section_count = 0;     // how many of the open frame's sections are in use
    std::size_t gauge_count = 0;       // how many of the open frame's gauges are in use
    Clock::time_point origin{};        // the first frame's start; zero until then
    Clock::time_point open_started{};  // when the open frame began
    Clock::time_point top_ended{};     // where the last top-level section of the open frame ended
    std::vector<OpenSection> stack;    // the sections begun and not ended, innermost last
    // The game's own time since the last tick's frame.
    Clock::time_point game_since{};
    bool game_running = false;      // between game_resumed and game_yielded
    double game_ms = 0.0;           // the game's time added up so far
    GpuHooks gpu;                   // the renderer's GPU timer
    DumpFile dump;                  // the dump's file, or null
    std::uint64_t dump_next = 0;    // the serial of the next frame to write
    FrameReader reader = nullptr;   // the frame reader, or null
    void* reader_user = nullptr;    // its pointer, handed back to it
    std::uint64_t reader_next = 0;  // the serial of the next frame to hand the reader
};

// Returns the measurements' state, made on first use.
State& state() {
    static State s;

    return s;
}

// Returns the frame of `serial` while the ring still holds it, else null.
Frame* frame_of(std::uint64_t serial) {
    State& s = state();

    // A serial not begun yet, or one whose slot a newer frame has taken (more than kHistory back),
    // has no frame.
    if (serial >= s.next_serial || s.next_serial - serial > kHistory) {
        return nullptr;
    }

    Frame& f = s.frames[serial % kHistory];

    // The slot's own serial says whether it still holds that frame.
    return f.serial == serial ? &f : nullptr;
}

// Returns how many sections `frame` has: the open slot may still hold unused entries from its
// previous frame.
std::size_t section_count(const Frame& frame) {
    // A closed frame's sections were cut to its count; the open one's count is kept in State.
    return frame.closed ? frame.sections.size() : state().section_count;
}

// Adds a section called `name` to the open frame and returns it, reset. It reuses an entry the slot
// held before when it can. The caller checks that a frame is open.
Section& append_section(State& s, std::string_view name) {
    auto& sections = s.open->sections;

    // The slot has no unused entry left: make one, from the frame's own storage.
    if (s.section_count == sections.size()) {
        sections.push_back({std::pmr::string{sections.get_allocator().resource()}});
    }

    // Reset the entry, which an earlier frame may have used.
    Section& section = sections[s.section_count];

    section.name.assign(name);
    section.depth = 0;
    section.cpu_ms = 0.0;
    section.gpu_ms = -1.0;
    section.draw_calls = 0;
    section.triangles = 0;
    ++s.section_count;

    return section;
}

// Appends `text` to `out` as a JSON string, quoted and escaped.
void write_json_string(std::string& out, std::string_view text) {
    out += '"';

    // Quotes, backslashes and control characters are escaped; every other byte is copied as it is.
    for (const char c : text) {
        // A quote or a backslash takes a backslash before it.
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            // Control characters (below 0x20) may not stand raw in JSON. As unsigned, UTF-8 bytes
            // do not count as them.
            std::format_to(std::back_inserter(out), "\\u{:04x}", c);
        } else {
            out += c;
        }
    }

    out += '"';
}

// Appends the frame's own fields to `line`: the JSON object's opening and every field before its
// sections.
void write_frame_fields(std::string& line, const Frame& f) {
    const auto add = std::back_inserter(line);

    // The frame's own fields first.
    std::format_to(
        add,
        "{{\"frame\":{},\"tick\":{},\"kind\":\"{}\",\"alpha\":{:.3f},\"t\":{:.6f},\"frame_ms\":{:."
        "3f}",
        f.serial,
        f.tick,
        frame_kind_name(f.kind),
        static_cast<double>(f.alpha),
        f.start_s,
        f.interval_ms
    );

    // Only a tick's frame has the game's own time.
    if (f.kind == FrameKind::Tick) {
        std::format_to(add, ",\"game_ms\":{:.3f}", f.game_ms);
    }

    const double gpu = f.gpu_ms();

    // Marked when the backend split its render passes around the sections (gpu_passes_split).
    if (f.passes_split) {
        std::format_to(add, ",\"passes_split\":true");  // its GPU time is the slower, split one
    }

    // A frame with no GPU time says so with null rather than leaving the field out.
    if (gpu >= 0.0) {
        std::format_to(add, ",\"gpu_ms\":{:.3f}", gpu);
    } else {
        line += ",\"gpu_ms\":null";
    }

    // Each counter, as a field under its own name.
    for (std::size_t i = 0; i < kCounterCount; ++i) {
        std::format_to(add, ",\"{}\":{}", counter_name(static_cast<Counter>(i)), f.counters[i]);
    }
}

// Appends the frame's sections to `line`, as an array in the order they were added.
void write_sections(std::string& line, const Frame& f) {
    const auto add = std::back_inserter(line);

    line += ",\"sections\":[";

    // One object per section; its GPU time only where it has one.
    for (std::size_t i = 0; i < f.sections.size(); ++i) {
        const Section& s = f.sections[i];

        // A comma between sections, none before the first.
        line += i == 0 ? "{\"name\":" : ",{\"name\":";
        write_json_string(line, s.name);
        std::format_to(add, ",\"depth\":{},\"cpu_ms\":{:.3f}", s.depth, s.cpu_ms);

        // A section not timed on the GPU leaves gpu_ms out.
        if (s.gpu_ms >= 0.0) {
            std::format_to(add, ",\"gpu_ms\":{:.3f}", s.gpu_ms);
        }

        std::format_to(add, ",\"draw_calls\":{},\"triangles\":{}}}", s.draw_calls, s.triangles);
    }

    line += ']';
}

// Appends the frame's gauges to `line`, as one object of names and values.
void write_gauges(std::string& line, const Frame& f) {
    const auto add = std::back_inserter(line);

    line += ",\"gauges\":{";

    // One member per gauge, in the order first given.
    for (std::size_t i = 0; i < f.gauges.size(); ++i) {
        // A comma between members, none before the first.
        if (i != 0) {
            line += ',';
        }

        write_json_string(line, f.gauges[i].first);
        std::format_to(add, ":{:.6g}", f.gauges[i].second);
    }

    line += '}';
}

// One frame as a line of JSON, made in memory and written at once: hundreds of small writes, each
// taking the file's lock, cost a phone's window thread more than the frame's own counting.
void write_frame(std::FILE* out, const Frame& f) {
    // Not thread_local: close_dump runs at exit, after the main thread's thread_locals are gone.
    std::string line;

    write_frame_fields(line, f);
    write_sections(line, f);
    write_gauges(line, f);
    // Close the object and end the line, then write it all in one call.
    line += "}\n";
    std::fwrite(line.data(), 1, line.size(), out);
}

// Hands `take` the closed frames from serial `next` on whose GPU times are back, or that have
// waited long enough (`all`: every closed frame), moving `next` past them.
template <typename Take>
void flush_frames(std::uint64_t& next, bool all, Take&& take) {
    const State& s = state();

    // Walk the frames from `next` up to the open one; it stops at the first frame that is not
    // ready.
    while (next < s.next_serial) {
        // Frames the ring has reused since were never read; skip to the oldest it still holds.
        if (s.next_serial - next > kHistory) {
            next = s.next_serial - kHistory;  // fell out of the ring unread
        }

        const Frame* f = frame_of(next);

        // The open frame, or one no longer held, is not handed over yet, nor any after it.
        if (f == nullptr || !f->closed) {
            break;
        }

        // A frame still waiting for GPU times holds back the rest, until it has waited kDumpWait
        // frames.
        if (!all && f->pending_gpu > 0 && s.next_serial - next < kDumpWait) {
            break;
        }

        take(*f);
        ++next;
    }
}

// Writes the frames due to the dump and hands the reader its own.
void flush_dump(bool all) {
    State& s = state();

    // The dump writes its frames due; flush_frames calls the lambda for each one, on this thread.
    if (s.dump != nullptr) {
        flush_frames(s.dump_next, all, [&s](const Frame& f) { write_frame(s.dump.get(), f); });
    }

    // Read once: the reader may be taken away between two frames, never in the middle of one.
    if (const FrameReader reader = s.reader; reader != nullptr) {
        // flush_frames calls the lambda for each frame due, on this thread.
        flush_frames(s.reader_next, all, [&s, reader](const Frame& f) {
            reader(f, s.reader_user);
        });
    }
}

// Closes the open frame at `now`: ends the sections left open, keeps the counters, and cuts the
// slot's sections and gauges to this frame's. Does nothing when no frame is open.
void close_open(Clock::time_point now) {
    State& s = state();

    // No frame is open before the first one, or after measuring stops.
    if (s.open == nullptr) {
        return;
    }

    // Sections left open (a frame begun inside one): closed with the frame.
    while (!s.stack.empty()) {
        const OpenSection& o = s.stack.back();

        s.open->sections[static_cast<std::size_t>(o.index)].cpu_ms = ms_between(o.started, now);
        s.stack.pop_back();
    }

    // The frame lasts until now; its counters are what it added up.
    s.open->interval_ms = ms_between(s.open_started, now);
    s.open->counters = g_counters;
    // Drop the entries the slot kept from the frame it held before, then mark it closed.
    s.open->sections.resize(s.section_count);
    s.open->gauges.resize(s.gauge_count);
    s.open->closed = true;
    s.open = nullptr;
}

// Resets the ring's next slot for a frame of `kind`, `tick` and `alpha` begun at `now`, gives it
// the next serial and returns it. The slot's sections and gauges count from 0 again.
Frame& reset_next_slot(
    State& s, FrameKind kind, std::uint64_t tick, float alpha, Clock::time_point now
) {
    Frame& f = s.frames[s.next_serial % kHistory];

    f.serial = s.next_serial++;
    f.tick = tick;
    f.kind = kind;
    f.alpha = alpha;
    f.start_s = std::chrono::duration<double>(now - s.origin).count();
    f.interval_ms = 0.0;
    f.game_ms = 0.0;
    f.closed = false;
    f.pending_gpu = 0;
    f.gpu_frame_ms = -1.0;
    f.passes_sampled = g_stats.pass_sampling.load(std::memory_order_relaxed) > 0;
    f.passes_split = false;
    f.counters.fill(0);
    s.section_count = 0;
    s.gauge_count = 0;

    return f;
}

}  // namespace

const char* counter_name(Counter counter) {
    // The names are the dump's field names.
    switch (counter) {
        case Counter::DrawCalls:
            return "draw_calls";
        case Counter::Triangles:
            return "triangles";
        case Counter::TextureUploads:
            return "texture_uploads";
        case Counter::TextureUploadBytes:
            return "texture_upload_bytes";
        case Counter::BufferUploadBytes:
            return "buffer_upload_bytes";
        case Counter::ProgramBinds:
            return "program_binds";
        case Counter::FramebufferBinds:
            return "framebuffer_binds";
        // Not a counter: no name.
        case Counter::Count:
            break;
    }

    return "?";
}

const char* frame_kind_name(FrameKind kind) {
    // The names are the dump's `kind` values.
    switch (kind) {
        case FrameKind::Tick:
            return "tick";
        case FrameKind::Between:
            return "between";
        case FrameKind::Picture:
            return "picture";
        case FrameKind::Held:
            return "held";
    }

    return "?";
}

void set_enabled(Client client, bool on) {
    State& s = state();

    s.clients[static_cast<std::size_t>(client)] = on;
    // Measuring stays on while any client wants it.
    const bool enabled =
        std::any_of(s.clients.begin(), s.clients.end(), [](bool active) { return active; });

    // The last client went: close the frame being filled and drop its open sections, so the next
    // frame starts clean.
    if (!enabled && g_enabled) {
        close_open(Clock::now());
        s.stack.clear();
    }

    g_enabled = enabled;
}

std::string_view open_section() {
    const State& s = state();

    // Nothing is recorded while measuring is off, between frames, or outside every section.
    if (!g_enabled || s.open == nullptr || s.stack.empty()) {
        return {};
    }

    return s.open->sections[static_cast<std::size_t>(s.stack.back().index)].name;
}

void Scope::begin(std::string_view name, unsigned flags) {
    State& s = state();

    // A section begun before the first frame, or after measuring stopped, is not recorded.
    if (s.open == nullptr) {
        return;
    }

    // The section takes the next index in the open frame, at the depth of the sections around it.
    m_index = static_cast<int>(s.section_count);
    m_serial = s.open->serial;
    Section& section = append_section(s, name);

    section.depth = static_cast<int>(s.stack.size());
    // Kept until end(): its start and the counters then, to give the section its own share.
    s.stack.push_back(
        {m_index,
         Clock::now(),
         g_counters[static_cast<std::size_t>(Counter::DrawCalls)],
         g_counters[static_cast<std::size_t>(Counter::Triangles)]}
    );

    // The GPU timer starts only when the section asked for it (kGpu), a timer is installed, and it
    // is free (timers do not nest).
    if ((flags & kGpu) != 0 && s.gpu.begin != nullptr && s.gpu.begin(m_serial, m_index)) {
        m_gpu = true;
        s.open->pending_gpu++;
    }
}

void Scope::end() {
    State& s = state();

    // A timer begun for this section ends here, even when the frame has closed since.
    if (m_gpu && s.gpu.end != nullptr) {
        s.gpu.end();
    }

    // The frame it was opened in may be closed by now (a frame begun inside the section).
    if (s.open == nullptr || s.open->serial != m_serial || s.stack.empty()
        || s.stack.back().index != m_index) {
        return;
    }

    // Take the section off the stack and store its time.
    const OpenSection o = s.stack.back();

    s.stack.pop_back();
    Section& section = s.open->sections[static_cast<std::size_t>(m_index)];
    const auto now = Clock::now();

    section.cpu_ms = ms_between(o.started, now);

    // The last top-level section to end marks where the next lap() begins.
    if (s.stack.empty()) {
        s.top_ended = now;
    }

    // The draw calls and triangles made while it was open.
    section.draw_calls = g_counters[static_cast<std::size_t>(Counter::DrawCalls)] - o.draw_calls;
    section.triangles = g_counters[static_cast<std::size_t>(Counter::Triangles)] - o.triangles;
}

void lap(std::string_view name) {
    State& s = state();

    // A lap is a top-level section, so none is taken while a section is open, nor while nothing is
    // measured.
    if (!g_enabled || s.open == nullptr || !s.stack.empty()) {
        return;
    }

    // The lap runs from the end of the last top-level section to now.
    const auto now = Clock::now();
    Section& section = append_section(s, name);

    section.cpu_ms = ms_between(s.top_ended, now);
    s.top_ended = now;
}

void gauge(std::string_view name, double value) {
    State& s = state();

    // Gauges are kept only while measuring, in a frame.
    if (!g_enabled || s.open == nullptr) {
        return;
    }

    auto& gauges = s.open->gauges;

    // A gauge given again in this frame takes the new value.
    for (std::size_t index = 0; index < s.gauge_count; ++index) {
        auto& [key, held] = gauges[index];

        // The name is there already: the last value given wins.
        if (key == name) {
            held = value;
            return;
        }
    }

    // No unused entry left in the slot: add one.
    if (s.gauge_count == gauges.size()) {
        gauges.emplace_back();
    }

    // A new name takes the next entry.
    auto& [key, held] = gauges[s.gauge_count];
    key.assign(name);
    held = value;
    ++s.gauge_count;
}

double Frame::cpu_ms(std::string_view section) const {
    double total = 0.0;

    // Add up every top-level section of that name; a name may come more than once.
    for (const Section& s : sections) {
        // Nested sections are left out: their time is in their parents' already.
        if (s.depth == 0 && s.name == section) {
            total += s.cpu_ms;
        }
    }

    return total;
}

double Frame::gpu_ms() const {
    // A whole-frame time from the backend is used when there is one.
    if (gpu_frame_ms >= 0.0) {
        return gpu_frame_ms;
    }

    // Else the sum of the sections timed on the GPU.
    double total = 0.0;
    bool any = false;

    // Add up the sections whose GPU time came back.
    for (const Section& s : sections) {
        // A section not timed, or not back yet, holds -1.
        if (s.gpu_ms >= 0.0) {
            total += s.gpu_ms;
            any = true;
        }
    }

    // -1 when no section had a GPU time.
    return any ? total : -1.0;
}

void begin_frame(FrameKind kind, std::uint64_t tick, float alpha) {
    State& s = state();

    // Not measuring: only the counters restart. A tick drops the game's time, so it does not add up
    // while nobody looks.
    if (!g_enabled) {
        g_counters.fill(0);

        // The game's time belongs to a tick's frame; drop it there.
        if (kind == FrameKind::Tick) {
            s.game_ms = 0.0;
        }

        return;
    }

    const auto now = Clock::now();

    // The first frame measured sets the zero of every frame's start time.
    if (s.origin.time_since_epoch().count() == 0) {
        s.origin = now;
    }

    // Close the last frame first, so the poll and the flush below can hand it on.
    close_open(now);

    // The renderer hands over the GPU times that came back, before frames are written.
    if (s.gpu.poll != nullptr) {
        s.gpu.poll();
    }

    flush_dump(false);
    g_counters.fill(0);

    Frame& f = reset_next_slot(s, kind, tick, alpha, now);

    // A tick's frame takes the game's time since the last tick.
    if (kind == FrameKind::Tick) {
        f.game_ms = s.game_ms;
        s.game_ms = 0.0;
    }

    // The new frame is the open one; laps start from its beginning.
    s.open = &f;
    s.open_started = now;
    s.top_ended = now;
}

void set_frame(std::uint64_t tick, float alpha) {
    // Only a frame that is open takes them.
    if (Frame* f = state().open) {
        f->tick = tick;
        f->alpha = alpha;
    }
}

void game_yielded() {
#ifdef OPENRAC_TRACY
    // The Tracy zone of the game's code ends, and a Tracy frame marks the tick.
    simulation_zone.reset();
    profiling::frame("Simulation ticks");
#endif
    State& s = state();

    // Count the time only when the game was running: a yield without a resume adds nothing.
    if (s.game_running) {
        s.game_ms += ms_between(s.game_since, Clock::now());
        s.game_running = false;
    }
}

void game_resumed() {
#ifdef OPENRAC_TRACY
    // The game's code starts running: its Tracy zone opens and its time starts.
    simulation_zone.emplace("Game simulation", false, std::source_location::current());
#endif
    State& s = state();

    s.game_since = Clock::now();
    s.game_running = true;
}

const Frame* history(std::size_t back) {
    const State& s = state();
    // The open frame is not history: the newest closed one is the one before it.
    const std::uint64_t newest = s.open != nullptr ? s.next_serial - 1 : s.next_serial;

    // Past the frames closed so far, or past what the ring keeps besides the open frame.
    if (back >= newest || back >= kHistory - 1) {
        return nullptr;
    }

    const Frame* f = frame_of(newest - 1 - back);

    // A slot reused since gives no frame.
    return f != nullptr && f->closed ? f : nullptr;
}

std::size_t history_size() {
    const State& s = state();

    // The open frame is not counted; the ring keeps at most kHistory - 1 closed frames besides it.
    const std::uint64_t closed =
        s.open != nullptr && s.next_serial > 0 ? s.next_serial - 1 : s.next_serial;

    return static_cast<std::size_t>(closed < kHistory - 1 ? closed : kHistory - 1);
}

void set_gpu_hooks(const GpuHooks& hooks) {
    state().gpu = hooks;
}

bool gpu_timers() {
    return state().gpu.begin != nullptr;
}

#if defined(OPENRAC_GPU_MARKERS)
std::string gpu_section_name(std::uint64_t serial, int section) {
    const auto* f = frame_of(serial);

    // A frame no longer held, or a section it does not have, gives an empty name.
    return f && section >= 0 && std::size_t(section) < section_count(*f)
               ? std::string(f->sections[std::size_t(section)].name)
               : std::string{};
}
#endif

void set_pass_sampling(int every) {
    // A negative count is taken as 0, off. Relaxed: no other data is published with the value.
    g_stats.pass_sampling.store(std::max(every, 0), std::memory_order_relaxed);
}

int pass_sampling() {
    return g_stats.pass_sampling.load(std::memory_order_relaxed);
}

void gpu_passes_split(std::uint64_t serial) {
    // A frame no longer held is not marked.
    if (Frame* f = frame_of(serial)) {
        f->passes_split = true;
    }
}

void gpu_result(std::uint64_t serial, int section, double ms) {
    Frame* f = frame_of(serial);

    // A frame no longer held, or a section it does not have, takes no time.
    if (f == nullptr || section < 0 || static_cast<std::size_t>(section) >= section_count(*f)) {
        return;
    }

    f->sections[static_cast<std::size_t>(section)].gpu_ms = ms;

    // One fewer GPU time to wait for; the count never goes below 0.
    if (f->pending_gpu > 0) {
        f->pending_gpu--;
    }
}

std::uint64_t gpu_frame_begin() {
    const State& s = state();

    // Nothing is measured while measuring is off or no frame is open.
    if (!g_enabled || s.open == nullptr) {
        return kNoFrame;
    }

    // The frame now waits for this time too before it is written.
    s.open->pending_gpu++;

    return s.open->serial;
}

void gpu_frame_result(std::uint64_t serial, double ms) {
    Frame* f = frame_of(serial);

    // A frame no longer held takes no time.
    if (f == nullptr) {
        return;
    }

    f->gpu_frame_ms = ms;

    // One fewer GPU time to wait for; the count never goes below 0.
    if (f->pending_gpu > 0) {
        f->pending_gpu--;
    }
}

bool open_dump(const std::string& path, std::string& error) {
    State& s = state();

    // One dump at a time: an open one is written out and closed first.
    close_dump();
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): DumpFile's unique_ptr takes the file
    s.dump.reset(std::fopen(path.c_str(), "w"));

    // A path that cannot be written gives no dump.
    if (s.dump == nullptr) {
        error = "cannot write " + path;
        return false;
    }

    // The dump starts with the next frame begun, and keeps measuring on.
    s.dump_next = s.next_serial;
    set_enabled(Client::Dump, true);
    // True once close_dump is registered to run at exit.
    static bool registered = false;

    // Registered once, however often a dump is opened, so close_dump runs once at exit.
    if (!registered) {
        registered = true;
        std::atexit(close_dump);
    }

    return true;
}

void close_dump() {
    State& s = state();

    // Nothing to write when no dump is open.
    if (s.dump == nullptr) {
        return;
    }

    // Close the open frame so it is written too, then write every frame held, waiting no longer for
    // GPU times. flush_frames calls the lambda for each one, on this thread.
    close_open(Clock::now());
    flush_frames(s.dump_next, true, [&s](const Frame& f) { write_frame(s.dump.get(), f); });
    s.dump.reset();
    set_enabled(Client::Dump, false);
}

bool dumping() {
    return state().dump != nullptr;
}

void set_reader(FrameReader reader, void* user) {
    State& s = state();

    // The reader starts with the next frame begun, and keeps measuring on while it is set.
    s.reader = reader;
    s.reader_user = user;
    s.reader_next = s.next_serial;
    set_enabled(Client::Capture, reader != nullptr);
}

namespace {

// Returns whether the probe of `variable` starts on: its value read through env.h by its row's
// Truth. Every probe's variable is a flag read as Truth::Set, on when set to anything, as probe
// read it when it called getenv itself (stats_test pins both).
bool starts_on(const char* variable) {
    const std::optional<env::Var> var = env::find(variable);

    // A probe declared without its row in env.cpp's table, or naming a variable that is not a flag,
    // starts off; said once, since probe keeps one entry per variable.
    if (!var || env::variable(*var).kind != env::Kind::Flag) {
        log::warn("probe {}: not a flag of common/env.cpp's table, off", variable);
        return false;
    }

    return env::flag(*var);
}

}  // namespace

std::vector<Probe*>& probes() {
    static std::vector<Probe*> list;

    return list;
}

const bool& probe(const char* variable, const char* what) {
    const std::lock_guard lock(state().probes_mutex);

    // A variable has one probe: a second declaration is handed the first one's switch.
    for (const Probe* p : probes()) {
        // The probe of that variable, by name.
        if (std::strcmp(p->variable, variable) == 0) {
            return p->on;
        }
    }

    // Kept for the life of the program, never freed: the callers hold references to `on`, which
    // must outlast the statics destroyed at exit.
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): never freed, callers keep references to it
    probes().push_back(new Probe{variable, what, starts_on(variable)});

    return probes().back()->on;
}

namespace {

// Returns the list of built-in shader files. Made on first use, so the generated initialisers can
// add to it before main whatever the order the files start in.
std::vector<ShaderFile>& shader_files() {
    static std::vector<ShaderFile> files;

    return files;
}

// Returns the port/ folder the shaders were built from, "" until one is set. Made on first use, as
// shader_files is.
const char*& shader_root_text() {
    static const char* root = "";

    return root;
}

}  // namespace

int embedded_shader(const char* path, const char* text) {
    shader_files().push_back({path, text});
    return 0;
}

int embedded_shader_root(const char* port_dir) {
    shader_root_text() = port_dir;
    return 0;
}

const std::vector<ShaderFile>& embedded_shaders() {
    return shader_files();
}

const char* shader_root() {
    return shader_root_text();
}

}  // namespace openrac::stats
