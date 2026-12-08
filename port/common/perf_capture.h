// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A performance capture: the frames of a stretch of play, measured as the overlay measures them
// (common/stats.h), summed up into one short text report that a person can paste into an issue or
// a chat and that says where the frames' time went. docs/port/PERFORMANCE_CAPTURE.md describes it.
//
// The Recorder takes closed frames and keeps a row per frame and a series per timed section; its
// report holds the device and settings it is given, the frame times' percentiles, a verdict
// (CPU- or GPU-bound, and the part that costs most), every section's CPU and GPU time, the
// counters and gauges, the time line second by second and the worst frames. It knows no window
// and no GPU: the tests feed it frames of their own.
//
// The capture itself (start, stop, take_finished) is one Recorder installed as stats' frame reader
// for a set time. The window starts it (the drawer, the Developer menu, OPENRAC_PERF_CAPTURE),
// shows that it runs, and writes and copies the report once it is finished (debug/capture.cpp).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/stats.h"

namespace openrac::perf_capture {

// What the report says about the run beside its numbers: "name: value" lines, in order (the build,
// the device, the GPU and its driver, the picture's settings, the level).
struct Context {
    std::string title;  // The report's first line after its heading: game, level, what was done.
    std::vector<std::pair<std::string, std::string>> lines;  // The "name: value" lines, in order.
    double frame_pixels = 0.0;  // The frame buffer's pixels, for the passes' overdraw; 0: unknown.
};

// The frames of one capture, as rows and per-section series, and the report made from them.
//
// Knows no window and no GPU: it is fed closed frames by add(). Not guarded; the capture guards
// its one Recorder with its own lock.
class Recorder {
public:
    // `target_ms`: the frame time the run should keep, in milliseconds (the game's tick, 20 for
    // PAL, or the display's interval when frames are drawn between ticks).
    explicit Recorder(double target_ms);

    // Adds a closed frame; frames come in order. Held frames (the game paused) and the game's own
    // full-screen pictures are counted but not measured: they say nothing of the game's cost.
    void add(const stats::Frame& frame);

    // Returns how many frames were measured (held and picture frames are not).
    std::size_t frames() const { return m_frames.size(); }

    // Returns the measured frames' span in seconds, from the first frame's start to the last one's
    // end; 0 with no frame.
    double seconds() const;

    // Returns the frame time the run should keep, in milliseconds.
    double target_ms() const { return m_target_ms; }

    // Returns the report, as Markdown with fixed-width tables: a few kilobytes for a minute of
    // play.
    std::string report(const Context& context) const;

    // Returns one line: is the frame within its target, and if not, what holds it up (part of
    // report()).
    std::string verdict() const;

private:
    // One measured frame's times and counts.
    struct FrameRow {
        std::uint64_t serial = 0;                        // The frame's serial in stats.
        std::uint64_t tick = 0;                          // The game tick it shows.
        stats::FrameKind kind = stats::FrameKind::Tick;  // A tick's frame or one between ticks.
        double start_s = 0.0;                            // Its start, on stats' clock, in seconds.
        double frame_ms = 0.0;  // Its frame time, to the next frame's start.
        double game_ms = -1.0;  // The game's code on a tick's frame; -1 on the others.
        double gpu_ms = -1.0;   // The GPU's time for the frame; -1 when not measured.
        // The window thread's work: the frame without its waits (for the next tick, the render
        // thread, the swapchain and the display). The render thread's (a threaded renderer's
        // `render`), -1 when the world is recorded on the window thread, inside the first.
        double main_work_ms = 0.0;
        double render_work_ms = -1.0;
        // The frame's counters, one per stats::Counter.
        std::array<std::uint64_t, stats::kCounterCount> counters{};
        // The three costliest top-level sections, by CPU time: each one's series and its time,
        // costliest first; a series of -1 is a place no section filled.
        std::array<std::pair<int, double>, 3> top{};
    };

    // One timed section, by its path, across every frame it was in.
    struct Series {
        std::string name;        // The section's own name.
        int depth = 0;           // Its depth in the tree of sections; 0 at the top.
        int parent = -1;         // The series of the section it is inside, -1 at the top.
        std::vector<float> cpu;  // Its CPU time in each frame it was in.
        std::vector<float> gpu;  // Its GPU time in each frame it was timed on the GPU.
        double cpu_sum = 0.0, gpu_sum = 0.0;          // The sums of `cpu` and `gpu`, in ms.
        std::uint64_t draw_calls = 0, triangles = 0;  // Its draws and triangles over every frame.
        double fragment_sum = 0.0;  // Its fragment shader runs over the frames that counted them.
        std::size_t fragment_frames = 0;  // The frames that counted them (split frames).
    };

    // A gauge's values over the frames.
    struct Values {
        double sum = 0.0, max = 0.0;  // The values' sum and the largest.
        std::size_t n = 0;            // How many frames set it.
    };

    // Returns the series of the section `path` names (its name and its parents' names), made when
    // new. `name`, `depth` and `parent` describe a new one.
    int series(const std::string& path, std::string_view name, int depth, int parent);
    // Returns the mean of a top-level section's CPU time over every measured frame; 0 when the
    // section was never timed.
    double mean_cpu(const char* name) const;
    // Returns the game's time per frame, over every measured frame.
    double mean_game() const;
    // Returns the GPU's time per frame, over the frames timed on the GPU; -1 when none was.
    double mean_gpu() const;

    // Each side's work in every frame it was measured (FrameRow): the window thread, the render
    // thread and the GPU. What a slower device has to do in each frame.
    struct Work {
        std::vector<float> main, render, gpu;  // In milliseconds, one per frame measured.
    };

    // Returns each side's work over the measured frames.
    Work work() const;
    // Returns their p90s, in the order window thread, render thread, GPU; -1 for the render thread
    // or the GPU when none was measured.
    std::array<double, 3> work_p90() const;

    // Which side's time a pass is judged by.
    enum class Side : std::uint8_t {
        Cpu,
        Gpu
    };

    // Returns the row of a measured frame `f`: its times, and each thread's work without its waits.
    static FrameRow row_of(const stats::Frame& f);
    // Returns the CPU and GPU time of each series in `f`, -1 for one not in it, making the series of
    // new sections; GPU times only when `pass_times`. Adds each section's draws and triangles.
    std::vector<std::pair<double, double>> section_sums(const stats::Frame& f, bool pass_times);
    // Puts series `index`, at `cpu` ms, in `row`'s three costliest when it is costlier than one.
    static void rank_top(FrameRow& row, std::size_t index, double cpu);
    // Adds each series' times from `in_frame` (section_sums()) to it, and ranks the top-level ones
    // in `row`.
    void take_sums(const std::vector<std::pair<double, double>>& in_frame, FrameRow& row);
    // Adds each gauge of `f` to its sum, maximum and count.
    void take_gauges(const stats::Frame& f);

    // Returns the mean frame time over the measured frames; there is at least one.
    double mean_frame() const;
    // Returns the costliest top-level section by mean CPU time, and that time; the game tick, at
    // `game` ms, when none costs more.
    std::pair<std::string, double> costliest_section(double game) const;
    // Returns whether `s` is a pass: a section directly inside the top-level `render`.
    bool is_pass(const Series& s) const;
    // Names the costliest pass on `side`, with its mean time; empty when no pass took any time.
    // GPU means are over `pass_frames`, CPU means over every frame.
    std::string costliest_pass(Side side, double pass_frames) const;
    // Returns the sum of every pass's GPU mean over `pass_frames`.
    double passes_gpu(double pass_frames) const;
    // Puts the verdict's first sentence, what bounds the frame, to `out`. `gpu` is -1 when not
    // measured.
    void put_bound(std::string& out, double frame, double cpu, double gpu, double swap) const;
    // Puts how much slower a device may be and still keep 60 frames a second, when work was
    // measured.
    void put_headroom(std::string& out) const;

    // Puts the report's capture line: length, frame counts and target.
    void put_capture(std::string& out, std::size_t ticks, std::size_t between) const;
    // Puts the frame-time table and the rates; `game_ms` has a time per tick frame.
    void put_frame_times(
        std::string& out,
        const std::vector<float>& frame_ms,
        const std::vector<float>& game_ms,
        std::size_t ticks
    ) const;
    // Appends the series under `parent` (-1 for the top) to `order`, each followed by its own.
    void section_order(int parent, std::vector<int>& order) const;
    // Puts the sections' row for `s`: CPU means over `n` frames, GPU means over `pass_frames`,
    // overdraw over `frame_pixels` (0: unknown).
    static void put_section_row(
        std::string& out, const Series& s, double n, double pass_frames, double frame_pixels
    );
    // Puts the sections' table, in their tree; `frame_pixels` as for put_section_row.
    void put_sections(std::string& out, double frame_pixels) const;
    // Puts each counter's mean and maximum a frame.
    void put_counters(std::string& out) const;
    // Puts each gauge's mean and maximum, when any gauge was set.
    void put_gauges(std::string& out) const;
    // Puts the time line's row for the bucket holding frame `at`; returns the first frame after it.
    std::size_t put_time_row(std::string& out, std::size_t at, double origin, double bucket) const;
    // Puts the time line, a row per `bucket` seconds with frames in it.
    void put_time_line(std::string& out) const;
    // Puts the slowest frames, each with its costliest sections and uploads.
    void put_worst_frames(std::string& out) const;

    double m_target_ms;              // The frame time the run should keep, in milliseconds.
    std::vector<FrameRow> m_frames;  // A row per measured frame, in order.
    std::size_t m_skipped = 0;       // Held and picture frames.
    std::size_t m_split = 0;  // Frames whose passes were split to time them (stats::pass_sampling).
    // Frames whose passes' GPU times count (with pass sampling, the split ones alone): the passes'
    // GPU averages are over these, not over every frame.
    std::size_t m_pass_frames = 0;
    std::vector<Series> m_series;                      // The sections, in the order first timed.
    std::unordered_map<std::string, int> m_series_of;  // Each section path's series.
    std::vector<std::pair<std::string, Values>> m_gauges;  // Each gauge, in the order first seen.
};

// Returns the value at fraction `p` (0..1) of `values` by nearest rank; 0 for none. Sorts a copy.
double percentile(std::vector<float> values, double p);

// ---- The capture ----

// Starts measuring: from the next frame begun, for `seconds` (0: until stop(), at most ten
// minutes). False when a capture runs already. The frames are measured whether the overlay is
// shown or not.
bool start(double seconds, double target_ms);

// Ends the capture now; the frames begun until now are still taken as their GPU times come back.
void stop();

// Returns whether a capture was started and has not been taken yet.
bool active();
// Returns the seconds since the capture started; 0 when none is active.
double elapsed_s();
// Returns the capture's length in seconds (0: until stopped).
double length_s();

// Returns the finished capture, once every frame up to its end was taken; null until then. Taking
// it ends the frame reader: the next capture can start.
std::unique_ptr<Recorder> take_finished();

}  // namespace openrac::perf_capture
