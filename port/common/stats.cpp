// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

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

thread_local std::array<std::uint64_t, kCounterCount> g_counters{};
std::atomic<bool> g_enabled = false;

namespace {

std::atomic<int> g_pass_sampling = 0;  // set_pass_sampling
#ifdef OPENRAC_TRACY
thread_local std::optional<profiling::Zone> simulation_zone;
#endif

using Clock = std::chrono::steady_clock;

double ms_between(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

struct OpenSection {
    int index;
    Clock::time_point started;
    std::uint64_t draw_calls, triangles;
};

}  // namespace

struct Recording {
    explicit Recording(std::pmr::memory_resource* storage) : frame(storage) {
        frame.serial = kNoFrame;
    }

    Frame frame;
    Clock::time_point started{};
    Clock::time_point top_ended{};
    std::array<OpenSection, 32> stack{};
    std::size_t depth = 0;
    std::size_t section_count = 0;
    std::size_t gauge_count = 0;
    bool interval_known = false;
};

namespace {

thread_local Recording* active = nullptr;
thread_local bool render_thread = false;

enum class GpuResultKind {
    Section,
    Frame,
    Split
};

struct GpuResult {
    GpuResultKind kind;
    std::uint64_t serial;
    int section;
    double ms;
};

struct GpuResults {
    std::mutex mutex;
    std::array<GpuResult, 4096> values{};
    std::size_t size = 0;
    bool overflow = false;
};

GpuResults gpu_results;
// How many frames a frame waits for its GPU times before it is written without them.
constexpr std::uint64_t kDumpWait = 16;

struct State {
    State() {
        frames.reserve(kHistory);
        for (std::size_t index = 0; index < kHistory; ++index) {
            frames.emplace_back(&frame_storage);
        }
    }

    std::mutex probes_mutex;  // Guards lazy probe registration across game and render threads.
    // Each consumer can stop without disabling the others' measurements.
    std::array<bool, static_cast<std::size_t>(Client::Count)> clients{};
    // Frame slots are reserved by the main thread. An unpublished slot can be written by the
    // render worker while the main thread records another frame. Only published slots are read.
    std::pmr::synchronized_pool_resource frame_storage;
    std::vector<Recording> frames;
    std::uint64_t next_serial = 0;
    std::size_t unpublished = 0;
    Clock::time_point origin{};
    // The game's own time since the last tick's frame.
    Clock::time_point game_since{};
    bool game_running = false;
    double game_ms = 0.0;
    GpuHooks gpu;
    std::FILE* dump = nullptr;
    std::string dump_line;
    std::uint64_t dump_next = 0;  // the serial of the next frame to write
    FrameReader reader = nullptr;
    void* reader_user = nullptr;
    std::uint64_t reader_next = 0;  // the serial of the next frame to hand the reader
};

State& state() {
    static State s;
    return s;
}

Frame* frame_of(std::uint64_t serial) {
    State& s = state();
    if (serial >= s.next_serial || s.next_serial - serial > kHistory) {
        return nullptr;
    }
    Frame& f = s.frames[serial % kHistory].frame;
    return f.serial == serial ? &f : nullptr;
}

// The open slot may still hold unused entries from its previous frame.
std::size_t section_count(const Frame& frame) {
    return frame.closed ? frame.sections.size()
                        : (active && &active->frame == &frame ? active->section_count : 0);
}

Section& append_section(Recording& s, std::string_view name) {
    auto& sections = s.frame.sections;
    if (s.section_count == sections.size()) {
        sections.push_back({std::pmr::string{sections.get_allocator().resource()}});
    }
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

void write_json_string(std::string& out, std::string_view text) {
    out += '"';
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            std::format_to(std::back_inserter(out), "\\u{:04x}", c);
        } else {
            out += c;
        }
    }
    out += '"';
}

// One frame as a line of JSON, made in memory and written at once: hundreds of small writes, each
// taking the file's lock, cost a phone's window thread more than the frame's own counting.
void write_frame(std::FILE* out, const Frame& f) {
    // Not thread_local: close_dump runs at exit, after the main thread's thread_locals are gone.
    std::string& line = state().dump_line;
    line.clear();
    const auto add = std::back_inserter(line);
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
    if (f.kind == FrameKind::Tick) {
        std::format_to(add, ",\"game_ms\":{:.3f}", f.game_ms);
    }
    const double gpu = f.gpu_ms();
    if (f.passes_split) {
        std::format_to(add, ",\"passes_split\":true");  // its GPU time is the slower, split one
    }
    if (gpu >= 0.0) {
        std::format_to(add, ",\"gpu_ms\":{:.3f}", gpu);
    } else {
        line += ",\"gpu_ms\":null";
    }
    for (std::size_t i = 0; i < kCounterCount; ++i) {
        std::format_to(add, ",\"{}\":{}", counter_name(static_cast<Counter>(i)), f.counters[i]);
    }
    line += ",\"sections\":[";
    for (std::size_t i = 0; i < f.sections.size(); ++i) {
        const Section& s = f.sections[i];
        line += i == 0 ? "{\"name\":" : ",{\"name\":";
        write_json_string(line, s.name);
        std::format_to(add, ",\"depth\":{},\"cpu_ms\":{:.3f}", s.depth, s.cpu_ms);
        if (s.gpu_ms >= 0.0) {
            std::format_to(add, ",\"gpu_ms\":{:.3f}", s.gpu_ms);
        }
        std::format_to(add, ",\"draw_calls\":{},\"triangles\":{}}}", s.draw_calls, s.triangles);
    }
    line += "],\"gauges\":{";
    for (std::size_t i = 0; i < f.gauges.size(); ++i) {
        if (i != 0) {
            line += ',';
        }
        write_json_string(line, f.gauges[i].first);
        std::format_to(add, ":{:.6g}", f.gauges[i].second);
    }
    line += "}}\n";
    std::fwrite(line.data(), 1, line.size(), out);
}

// Hands `take` the closed frames from serial `next` on whose GPU times are back, or that have
// waited long enough (`all`: every closed frame), moving `next` past them.
template <typename Take>
void flush_frames(std::uint64_t& next, bool all, Take&& take) {
    State& s = state();
    while (next < s.next_serial) {
        if (s.next_serial - next > kHistory) {
            next = s.next_serial - kHistory;  // fell out of the ring unread
        }
        const Frame* f = frame_of(next);
        if (f == nullptr || !f->closed) {
            break;
        }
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
    if (s.dump != nullptr) {
        flush_frames(s.dump_next, all, [&s](const Frame& f) { write_frame(s.dump, f); });
    }
    // Read once: the reader may be taken away between two frames, never in the middle of one.
    if (const FrameReader reader = s.reader; reader != nullptr) {
        flush_frames(s.reader_next, all, [&s, reader](const Frame& f) {
            reader(f, s.reader_user);
        });
    }
}

void close_open(Clock::time_point now) {
    Recording* recording = std::exchange(active, nullptr);
    if (recording == nullptr) {
        return;
    }
    Frame& frame = recording->frame;
    while (recording->depth != 0) {
        const auto& section = recording->stack[--recording->depth];
        frame.sections[static_cast<std::size_t>(section.index)].cpu_ms =
            ms_between(section.started, now);
    }
    if (!recording->interval_known) {
        frame.interval_ms = ms_between(recording->started, now);
    }
    frame.counters = g_counters;
    frame.sections.resize(recording->section_count);
    frame.gauges.resize(recording->gauge_count);
    frame.closed = true;
    --state().unpublished;
}

}  // namespace

const char* counter_name(Counter counter) {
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
        case Counter::Count:
            break;
    }
    return "?";
}

const char* frame_kind_name(FrameKind kind) {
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
    const bool enabled_now =
        std::any_of(s.clients.begin(), s.clients.end(), [](bool value) { return value; });
    if (!enabled_now && enabled()) {
        close_open(Clock::now());
    }
    g_enabled.store(enabled_now, std::memory_order_relaxed);
}

std::string_view open_section() {
    if (active == nullptr || active->depth == 0) {
        return {};
    }
    const auto index = active->stack[active->depth - 1].index;
    return active->frame.sections[static_cast<std::size_t>(index)].name;
}

void Scope::begin(std::string_view name, unsigned flags) {
    if (active == nullptr || active->depth == active->stack.size()) {
        return;
    }
    Recording& r = *active;
    m_index = static_cast<int>(r.section_count);
    m_serial = r.frame.serial;
    Section& section = append_section(r, name);
    section.depth = static_cast<int>(r.depth);
    r.stack[r.depth++] =
        {m_index,
         Clock::now(),
         g_counters[static_cast<std::size_t>(Counter::DrawCalls)],
         g_counters[static_cast<std::size_t>(Counter::Triangles)]};
    const auto begin = state().gpu.begin;
    if ((flags & kGpu) != 0 && begin != nullptr && begin(m_serial, m_index)) {
        m_gpu = true;
        r.frame.pending_gpu++;
    }
}

void Scope::end() {
    if (m_gpu && state().gpu.end != nullptr) {
        state().gpu.end();
    }
    if (active == nullptr || active->frame.serial != m_serial || active->depth == 0
        || active->stack[active->depth - 1].index != m_index) {
        return;
    }
    Recording& r = *active;
    const OpenSection o = r.stack[--r.depth];
    Section& section = r.frame.sections[static_cast<std::size_t>(m_index)];
    const auto now = Clock::now();
    section.cpu_ms = ms_between(o.started, now);
    if (r.depth == 0) {
        r.top_ended = now;
    }
    section.draw_calls = g_counters[static_cast<std::size_t>(Counter::DrawCalls)] - o.draw_calls;
    section.triangles = g_counters[static_cast<std::size_t>(Counter::Triangles)] - o.triangles;
}

void lap(std::string_view name) {
    if (active == nullptr || active->depth != 0) {
        return;
    }
    const auto now = Clock::now();
    Section& section = append_section(*active, name);
    section.cpu_ms = ms_between(active->top_ended, now);
    active->top_ended = now;
}

namespace {
void write_gauge(std::string_view name, double value, bool accumulate) {
    if (active == nullptr) {
        return;
    }
    auto& gauges = active->frame.gauges;
    for (std::size_t index = 0; index < active->gauge_count; ++index) {
        auto& [key, held] = gauges[index];
        if (key == name) {
            held = accumulate ? held + value : value;
            return;
        }
    }
    if (active->gauge_count == gauges.size()) {
        gauges.emplace_back();
    }
    auto& [key, held] = gauges[active->gauge_count++];
    key.assign(name);
    held = value;
}
}  // namespace

void gauge(std::string_view name, double value) {
    write_gauge(name, value, false);
}

void add_gauge(std::string_view name, double value) {
    write_gauge(name, value, true);
}

FrameContext take_frame() {
    return {std::exchange(active, nullptr), std::exchange(g_counters, {})};
}

void restore_frame(FrameContext& context) {
    active = std::exchange(context.recording, nullptr);
    g_counters = std::exchange(context.counters, {});
}

FrameBinding::FrameBinding(FrameContext& context) : m_context(context), m_previous(take_frame()) {
    restore_frame(m_context);
}

FrameBinding::~FrameBinding() {
    m_context = take_frame();
    restore_frame(m_previous);
}

void FrameBinding::complete() {
    if (m_previous.recording != nullptr
        || (active && active->frame.serial + 1 < state().next_serial)) {
        close_open(Clock::now());
    } else {
        m_previous = take_frame();
    }
}

void enter_render_thread() {
    render_thread = true;
}

double Frame::cpu_ms(std::string_view section) const {
    double total = 0.0;
    for (const Section& s : sections) {
        if (s.depth == 0 && s.name == section) {
            total += s.cpu_ms;
        }
    }
    return total;
}

double Frame::gpu_ms() const {
    if (gpu_frame_ms >= 0.0) {
        return gpu_frame_ms;
    }
    double total = 0.0;
    bool any = false;
    for (const Section& s : sections) {
        if (s.gpu_ms >= 0.0) {
            total += s.gpu_ms;
            any = true;
        }
    }
    return any ? total : -1.0;
}

void begin_frame(FrameKind kind, std::uint64_t tick, float alpha) {
    State& s = state();
    if (!enabled() && active == nullptr) {
        g_counters.fill(0);
        if (kind == FrameKind::Tick) {
            s.game_ms = 0.0;
        }
        return;
    }
    const auto now = Clock::now();
    if (s.next_serial != 0) {
        Recording& previous = s.frames[(s.next_serial - 1) % kHistory];
        // The worker records sections, counters, and GPU requests. The interval belongs to
        // the window thread and is only read once the frame is published.
        if (!previous.interval_known && !previous.frame.closed) {
            previous.frame.interval_ms = ms_between(previous.started, now);
            previous.interval_known = true;
        }
    }
    close_open(now);
    collect_gpu_results();
    if (s.gpu.poll != nullptr) {
        s.gpu.poll();
    }
    flush_dump(false);
    g_counters.fill(0);
    const double game_ms = kind == FrameKind::Tick ? std::exchange(s.game_ms, 0.0) : 0.0;
    if (!enabled()) {
        return;
    }
    Recording& r = s.frames[s.next_serial % kHistory];
    if (r.frame.serial != kNoFrame && !r.frame.closed) {
        // A worker can hold a slot across a long stall. Keep its storage pinned.
        return;
    }
    if (s.origin.time_since_epoch().count() == 0) {
        s.origin = now;
    }
    Frame& f = r.frame;
    f.serial = s.next_serial++;
    ++s.unpublished;
    f.tick = tick;
    f.kind = kind;
    f.alpha = alpha;
    f.start_s = std::chrono::duration<double>(now - s.origin).count();
    f.interval_ms = 0;
    f.game_ms = game_ms;
    f.closed = false;
    f.pending_gpu = 0;
    f.gpu_frame_ms = -1.0;
    f.passes_sampled = g_pass_sampling.load(std::memory_order_relaxed) > 0;
    f.passes_split = false;
    f.counters.fill(0);
    r.section_count = 0;
    r.gauge_count = 0;
    r.depth = 0;
    r.started = r.top_ended = now;
    r.interval_known = false;
    active = &r;
}

void set_frame(std::uint64_t tick, float alpha) {
    if (active) {
        active->frame.tick = tick;
        active->frame.alpha = alpha;
    }
}

void game_yielded() {
#ifdef OPENRAC_TRACY
    simulation_zone.reset();
    profiling::frame("Simulation ticks");
#endif
    State& s = state();
    if (s.game_running) {
        s.game_ms += ms_between(s.game_since, Clock::now());
        s.game_running = false;
    }
}

void game_resumed() {
#ifdef OPENRAC_TRACY
    simulation_zone.emplace("Game simulation", false, std::source_location::current());
#endif
    State& s = state();
    s.game_since = Clock::now();
    s.game_running = true;
}

const Frame* history(std::size_t back) {
    const auto& s = state();
    const auto available = std::min<std::uint64_t>(s.next_serial, kHistory - 1);
    if (back >= available) {
        return nullptr;
    }
    std::uint64_t offset = 1;
    while (offset <= available && !frame_of(s.next_serial - offset)->closed) {
        ++offset;
    }
    if (offset - 1 == s.unpublished) {
        return offset + back <= available ? frame_of(s.next_serial - offset - back) : nullptr;
    }
    for (; offset <= available; ++offset) {
        const Frame* f = frame_of(s.next_serial - offset);
        if (f && f->closed && back-- == 0) {
            return f;
        }
    }
    return nullptr;
}

std::size_t history_size() {
    const auto& s = state();
    const auto available = std::min<std::uint64_t>(s.next_serial, kHistory - 1);
    const auto* excluded = s.next_serial >= kHistory ? frame_of(s.next_serial - kHistory) : nullptr;
    return available + (excluded && !excluded->closed ? 1 : 0) - s.unpublished;
}

void set_gpu_hooks(const GpuHooks& hooks) {
    state().gpu = hooks;
}

bool gpu_timers() {
    return state().gpu.begin != nullptr;
}

#if defined(OPENRAC_GPU_MARKERS)
std::string gpu_section_name(std::uint64_t serial, int section) {
    const auto* f = render_thread
                        ? (active && active->frame.serial == serial ? &active->frame : nullptr)
                        : frame_of(serial);
    return f && section >= 0 && std::size_t(section) < section_count(*f)
               ? std::string(f->sections[std::size_t(section)].name)
               : std::string{};
}
#endif

void set_pass_sampling(int every) {
    g_pass_sampling.store(std::max(every, 0), std::memory_order_relaxed);
}

int pass_sampling() {
    return g_pass_sampling.load(std::memory_order_relaxed);
}

namespace {

void apply_gpu_result(const GpuResult& result) {
    Frame* f = frame_of(result.serial);
    if (f == nullptr) {
        return;
    }
    switch (result.kind) {
        case GpuResultKind::Split:
            f->passes_split = true;
            return;
        case GpuResultKind::Frame:
            f->gpu_frame_ms = result.ms;
            break;
        case GpuResultKind::Section:
            if (result.section < 0
                || static_cast<std::size_t>(result.section) >= section_count(*f)) {
                return;
            }
            f->sections[static_cast<std::size_t>(result.section)].gpu_ms = result.ms;
            break;
    }
    if (f->pending_gpu > 0) {
        f->pending_gpu--;
    }
}

void deliver_gpu_result(GpuResult result) {
    if (!render_thread) {
        apply_gpu_result(result);
        return;
    }

    const std::lock_guard lock(gpu_results.mutex);
    if (gpu_results.size < gpu_results.values.size()) {
        gpu_results.values[gpu_results.size++] = result;
    } else {
        gpu_results.overflow = true;
    }
}

}  // namespace

void collect_gpu_results() {
    const std::lock_guard lock(gpu_results.mutex);
    std::size_t held = 0;
    for (std::size_t i = 0; i < gpu_results.size; ++i) {
        const auto result = gpu_results.values[i];
        const Frame* f = frame_of(result.serial);
        if (f && !f->closed && (!active || &active->frame != f)) {
            gpu_results.values[held++] = result;
        } else {
            apply_gpu_result(result);
        }
    }
    gpu_results.size = held;
    if (std::exchange(gpu_results.overflow, false)) {
        log::warn("profiling: GPU timing queue overflow");
    }
}

void gpu_passes_split(std::uint64_t serial) {
    deliver_gpu_result({GpuResultKind::Split, serial, 0, 0.0});
}

void gpu_result(std::uint64_t serial, int section, double ms) {
    deliver_gpu_result({GpuResultKind::Section, serial, section, ms});
}

std::uint64_t gpu_frame_begin() {
    if (active == nullptr) {
        return kNoFrame;
    }
    active->frame.pending_gpu++;
    return active->frame.serial;
}

void gpu_frame_result(std::uint64_t serial, double ms) {
    deliver_gpu_result({GpuResultKind::Frame, serial, 0, ms});
}

bool open_dump(const std::string& path, std::string& error) {
    State& s = state();
    close_dump();
    s.dump = std::fopen(path.c_str(), "w");
    if (s.dump == nullptr) {
        error = "cannot write " + path;
        return false;
    }
    s.dump_next = s.next_serial;
    set_enabled(Client::Dump, true);
    static bool registered = false;
    if (!registered) {
        registered = true;
        std::atexit(close_dump);
    }
    return true;
}

void close_dump() {
    State& s = state();
    if (s.dump == nullptr) {
        return;
    }
    close_open(Clock::now());
    collect_gpu_results();
    flush_frames(s.dump_next, true, [&s](const Frame& f) { write_frame(s.dump, f); });
    std::fclose(s.dump);
    s.dump = nullptr;
    set_enabled(Client::Dump, false);
}

bool dumping() {
    return state().dump != nullptr;
}

void set_reader(FrameReader reader, void* user) {
    State& s = state();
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
    for (Probe* p : probes()) {
        // The probe of that variable, by name.
        if (std::strcmp(p->variable, variable) == 0) {
            return p->on;
        }
    }
    // Kept for the life of the program: the callers hold references to `on`.
    Probe* p = new Probe{variable, what, starts_on(variable)};
    probes().push_back(p);
    return p->on;
}

namespace {

std::vector<ShaderFile>& shader_files() {
    static std::vector<ShaderFile> files;
    return files;
}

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
