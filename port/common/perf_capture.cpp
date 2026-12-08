// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The performance capture (perf_capture.h): the Recorder's rows and series, its report, and the
// one capture installed as stats' frame reader.

#include "common/perf_capture.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <iterator>
#include <mutex>

namespace openrac::perf_capture {

namespace {

using Clock = std::chrono::steady_clock;

// Sections deeper than this are kept with their parent at this depth.
constexpr int kMaxDepth = 16;
// How many of the worst frames the report lists.
constexpr std::size_t kWorstFrames = 8;
// The time line's rows at most: a long capture puts more than a second in a row.
constexpr double kTimeLineRows = 60.0;
// The frame time a weak device should keep: 60 frames a second, the game's own rate.
constexpr double kLowEndBudgetMs = 1000.0 / 60.0;
// A capture run until stopped ends by itself after this long, so its rows stay a few megabytes.
constexpr double kLongestCapture = 600.0;

// Appends `fmt`, formatted with `args`, to `out`.
template <typename... Args>
void put(std::string& out, std::format_string<Args...> fmt, Args&&... args) {
    std::format_to(std::back_inserter(out), fmt, std::forward<Args>(args)...);
}

// Formats a count as people read it: 812, 12.4k, 1.12M.
std::string amount(double v) {
    // A million or more is shown in millions (1e6).
    if (v >= 1e6) {
        return std::format("{:.2f}M", v / 1e6);
    }

    // Ten thousand (1e4) or more is shown in thousands (1e3); below that, the whole count fits.
    if (v >= 1e4) {
        return std::format("{:.1f}k", v / 1e3);
    }

    // A whole number needs no decimals; an average may have some.
    if (v == std::floor(v)) {
        return std::format("{:.0f}", v);
    }

    return std::format("{:.1f}", v);
}

// Formats a time in milliseconds with two decimals, or "-" for one not measured (negative).
std::string ms(double v) {
    // A negative time stands for "not measured".
    return v < 0.0 ? std::string("-") : std::format("{:.2f}", v);
}

// Returns the mean of `values`, or -1 when there are none.
double mean(const std::vector<float>& values) {
    // No values: -1 stands for "not measured".
    if (values.empty()) {
        return -1.0;
    }

    // Sum the values in double, then divide by their count.
    double sum = 0.0;

    // Add up every value.
    for (const float v : values) {
        sum += v;
    }

    return sum / static_cast<double>(values.size());
}

// Puts one row of the frame-time table to `out`: the mean and percentiles of the times `v`.
void put_times_row(std::string& out, const char* name, const std::vector<float>& v) {
    // A time never measured gets a row that says so.
    if (v.empty()) {
        put(out, "{:<14}{:>8}\n", name, "not measured");
        return;
    }

    put(out,
        "{:<14}{:>8.2f}{:>8.2f}{:>8.2f}{:>8.2f}{:>8.2f}{:>8}\n",
        name,
        mean(v),
        percentile(v, 0.5),
        percentile(v, 0.9),
        percentile(v, 0.99),
        percentile(v, 1.0),
        v.size());
}

}  // namespace

double percentile(std::vector<float> values, double p) {
    // No values have no percentile; 0 is the documented answer.
    if (values.empty()) {
        return 0.0;
    }

    std::sort(values.begin(), values.end());
    const double rank = std::ceil(std::clamp(p, 0.0, 1.0) * static_cast<double>(values.size()));
    // Ranks count from 1; a rank below 1 (p of 0) is the smallest value.
    const std::size_t at = rank < 1.0 ? 0 : static_cast<std::size_t>(rank) - 1;

    return values[std::min(at, values.size() - 1)];
}

// A target that is not positive falls back to 20 ms, the PAL tick.
Recorder::Recorder(double target_ms) : m_target_ms(target_ms > 0.0 ? target_ms : 20.0) {}

int Recorder::series(const std::string& path, std::string_view name, int depth, int parent) {
    // A path seen before keeps its series.
    if (const auto found = m_series_of.find(path); found != m_series_of.end()) {
        return found->second;
    }

    // A new path gets a new series at the end, and the map finds it from now on.
    const int index = static_cast<int>(m_series.size());
    Series& s = m_series.emplace_back();

    s.name = name;
    s.depth = depth;
    s.parent = parent;
    m_series_of.emplace(path, index);

    return index;
}

Recorder::FrameRow Recorder::row_of(const stats::Frame& f) {
    // The frame's row: its times, with the game's time only on a tick's frame.
    FrameRow row;

    row.serial = f.serial;
    row.tick = f.tick;
    row.kind = f.kind;
    row.start_s = f.start_s;
    row.frame_ms = f.interval_ms;
    row.game_ms = f.kind == stats::FrameKind::Tick ? f.game_ms : -1.0;
    // A frame still waiting for some of its GPU times would understate the GPU's. With pass
    // sampling, a frame split to time its passes gives them and not its own (slower) GPU time;
    // the others give theirs and not their passes' (which read about zero on a tile-based GPU).
    row.gpu_ms = f.pending_gpu == 0 && !f.passes_split ? f.gpu_ms() : -1.0;
    row.counters = f.counters;
    row.top.fill({-1, 0.0});

    // What the window thread waited for, not worked at: the next tick, the render thread, a free
    // swapchain image and the queue's present (a driver holds it while the display or the GPU has
    // no room for another picture), the frame slot's fence.
    double waited = 0.0;

    // Sum the waits, and the render thread's work, from the frame's sections.
    for (const stats::Section& section : f.sections) {
        // These sections are the waits listed above, by the names their owners time them under.
        if ((section.depth == 0 && section.name == "wait") || section.name == "vulkan acquire"
            || section.name == "vulkan queue present" || section.name == "vulkan frame wait") {
            waited += section.cpu_ms;
        }

        // The top-level `render` section is the threaded renderer's work; it may be timed twice.
        if (section.depth == 0 && section.name == "render") {
            row.render_work_ms = std::max(row.render_work_ms, 0.0) + section.cpu_ms;
        }
    }

    // A threaded renderer reports how long the window thread waited for it.
    const auto worker = std::find_if(f.gauges.begin(), f.gauges.end(), [](const auto& g) {
        return g.first == "render thread wait ms";
    });

    // With the gauge the render thread is its own; without it, the world was recorded on the
    // window thread.
    if (worker != f.gauges.end()) {
        waited += worker->second;
    } else {
        row.render_work_ms = -1.0;  // recorded on the window thread: part of its work
    }

    row.main_work_ms = std::max(0.0, f.interval_ms - waited);

    return row;
}

std::vector<std::pair<double, double>> Recorder::section_sums(
    const stats::Frame& f, bool pass_times
) {
    // A section's series is found by its path, its parents' names and its own: the same name may
    // be timed inside two passes. A section timed twice in a frame adds up.
    std::vector<std::string_view> path;
    std::vector<int> parents;
    std::vector<std::pair<double, double>> in_frame(m_series.size(), {-1.0, -1.0});
    std::vector<double> fragments_in_frame(m_series.size(), -1.0);

    // Sections come in order, each after its parent: the path is cut back to the section's depth.
    for (const stats::Section& section : f.sections) {
        const int depth = std::clamp(section.depth, 0, kMaxDepth);

        path.resize(std::min<std::size_t>(path.size(), static_cast<std::size_t>(depth)));
        parents.resize(path.size());
        // The key is the parents' names and the section's own, joined by '/'.
        std::string key;

        // Each parent's name and a '/'.
        for (const std::string_view name : path) {
            key += name;
            key += '/';
        }

        key += section.name;
        // A section at the top has no parent series (-1).
        const int index = series(
            key, section.name, static_cast<int>(path.size()), parents.empty() ? -1 : parents.back()
        );
        path.push_back(section.name);
        parents.push_back(index);

        // A series made for this section needs its place in this frame's sums.
        if (in_frame.size() < m_series.size()) {
            in_frame.resize(m_series.size(), {-1.0, -1.0});
            fragments_in_frame.resize(m_series.size(), -1.0);
        }

        // Add the section's times; -1 (not in this frame yet) becomes 0 first.
        auto& [cpu, gpu] = in_frame[static_cast<std::size_t>(index)];
        cpu = std::max(cpu, 0.0) + section.cpu_ms;

        // A GPU time counts only on a frame whose passes' times count, and only once measured.
        if (pass_times && section.gpu_ms >= 0.0) {
            gpu = std::max(gpu, 0.0) + section.gpu_ms;
        }

        // Its fragments, counted only where its pass was split out.
        if (section.gpu_fragments >= 0.0) {
            double& fragments = fragments_in_frame[static_cast<std::size_t>(index)];
            fragments = std::max(fragments, 0.0) + section.gpu_fragments;
        }

        Series& s = m_series[static_cast<std::size_t>(index)];

        s.draw_calls += section.draw_calls;
        s.triangles += section.triangles;
    }

    // Each series counted in this frame takes its fragments.
    for (std::size_t i = 0; i < fragments_in_frame.size(); ++i) {
        if (fragments_in_frame[i] >= 0.0) {
            m_series[i].fragment_sum += fragments_in_frame[i];
            ++m_series[i].fragment_frames;
        }
    }

    return in_frame;
}

void Recorder::rank_top(FrameRow& row, std::size_t index, double cpu) {
    const auto at = std::find_if(row.top.begin(), row.top.end(), [cpu](const auto& t) {
        return t.first < 0 || cpu > t.second;
    });

    // A section costlier than one of the three moves the cheaper ones down a place.
    if (at != row.top.end()) {
        std::move_backward(at, row.top.end() - 1, row.top.end());
        *at = {static_cast<int>(index), cpu};
    }
}

void Recorder::take_sums(const std::vector<std::pair<double, double>>& in_frame, FrameRow& row) {
    // Each series that was in this frame takes its times, and the costliest top-level ones go in
    // the row.
    for (std::size_t i = 0; i < in_frame.size(); ++i) {
        const auto [cpu, gpu] = in_frame[i];
        Series& s = m_series[i];

        // The section was timed in this frame.
        if (cpu >= 0.0) {
            s.cpu.push_back(static_cast<float>(cpu));
            s.cpu_sum += cpu;

            // The waits for the next tick are idle time, not a cost.
            if (s.depth == 0 && s.name != "wait") {
                rank_top(row, i, cpu);
            }
        }

        // The section was timed on the GPU in this frame.
        if (gpu >= 0.0) {
            s.gpu.push_back(static_cast<float>(gpu));
            s.gpu_sum += gpu;
        }
    }
}

void Recorder::take_gauges(const stats::Frame& f) {
    // Each gauge's sum, maximum and count, in the order the gauges first appear.
    for (const auto& [name, value] : f.gauges) {
        auto found = std::find_if(m_gauges.begin(), m_gauges.end(), [&](const auto& g) {
            return g.first == std::string_view(name);
        });

        // A gauge seen for the first time gets its entry.
        if (found == m_gauges.end()) {
            m_gauges.emplace_back(name, Values{});
            found = std::prev(m_gauges.end());
        }

        // The first value is the maximum so far, whatever its sign.
        Values& v = found->second;

        v.max = v.n == 0 ? value : std::max(v.max, value);
        v.sum += value;
        v.n++;
    }
}

void Recorder::add(const stats::Frame& f) {
    // Held frames and the game's pictures are counted, not measured.
    if (f.kind == stats::FrameKind::Held || f.kind == stats::FrameKind::Picture) {
        ++m_skipped;
        return;
    }

    FrameRow row = row_of(f);
    // The passes' GPU times count on every frame without pass sampling, and on the split ones
    // with it.
    const bool pass_times = !f.passes_sampled || f.passes_split;

    m_split += f.passes_split ? 1 : 0;
    m_pass_frames += pass_times ? 1 : 0;
    take_sums(section_sums(f, pass_times), row);
    take_gauges(f);
    m_frames.push_back(row);
}

double Recorder::seconds() const {
    // No frame, no time.
    if (m_frames.empty()) {
        return 0.0;
    }

    // The frame time is in milliseconds, 1000 to a second.
    return m_frames.back().start_s + m_frames.back().frame_ms / 1000.0 - m_frames.front().start_s;
}

double Recorder::mean_cpu(const char* name) const {
    // No frame to average over.
    if (m_frames.empty()) {
        return 0.0;
    }

    // Find the top-level series of that name; a section never timed has a mean of 0.
    for (const Series& s : m_series) {
        // Only a top-level section; the same name may also be timed deeper.
        if (s.depth == 0 && s.name == name) {
            return s.cpu_sum / static_cast<double>(m_frames.size());
        }
    }

    return 0.0;
}

double Recorder::mean_game() const {
    // A frame between ticks (-1) adds nothing: the game's time is spread over every frame.
    double sum = 0.0;

    // Add up the game's time over every measured frame.
    for (const FrameRow& f : m_frames) {
        sum += std::max(f.game_ms, 0.0);
    }

    // No frame gives 0 rather than a division by zero.
    return m_frames.empty() ? 0.0 : sum / static_cast<double>(m_frames.size());
}

double Recorder::mean_gpu() const {
    double sum = 0.0;
    std::size_t n = 0;

    // Average over the frames whose GPU time was measured.
    for (const FrameRow& f : m_frames) {
        // A frame without its GPU time (-1) is left out.
        if (f.gpu_ms >= 0.0) {
            sum += f.gpu_ms;
            n++;
        }
    }

    // No frame timed on the GPU gives -1, "not measured".
    return n == 0 ? -1.0 : sum / static_cast<double>(n);
}

Recorder::Work Recorder::work() const {
    Work w;

    // The window thread's work is in every frame; the others only where they were measured.
    for (const FrameRow& f : m_frames) {
        w.main.push_back(static_cast<float>(f.main_work_ms));

        // The render thread's work, when it had a thread of its own.
        if (f.render_work_ms >= 0.0) {
            w.render.push_back(static_cast<float>(f.render_work_ms));
        }

        // The GPU's time, when it came back.
        if (f.gpu_ms >= 0.0) {
            w.gpu.push_back(static_cast<float>(f.gpu_ms));
        }
    }

    return w;
}

std::array<double, 3> Recorder::work_p90() const {
    const Work w = work();

    // The 90th percentile (0.9) of each side; a side never measured gives -1.
    return {
        percentile(w.main, 0.9),
        w.render.empty() ? -1.0 : percentile(w.render, 0.9),
        w.gpu.empty() ? -1.0 : percentile(w.gpu, 0.9)
    };
}

double Recorder::mean_frame() const {
    double frame = 0.0;

    // Add up the frame times, for their mean.
    for (const FrameRow& f : m_frames) {
        frame += f.frame_ms;
    }

    return frame / static_cast<double>(m_frames.size());
}

std::pair<std::string, double> Recorder::costliest_section(double game) const {
    std::string costliest = "game tick";
    double costliest_ms = game;

    // Compare every top-level section's mean against the game tick's.
    for (const Series& s : m_series) {
        const double v = s.cpu_sum / static_cast<double>(m_frames.size());

        // The waits for the next tick and the swap are not work, so they never count as costliest.
        if (s.depth == 0 && s.name != "wait" && s.name != "swap" && v > costliest_ms) {
            costliest = s.name;
            costliest_ms = v;
        }
    }

    return {costliest, costliest_ms};
}

bool Recorder::is_pass(const Series& s) const {
    return s.depth == 1 && s.parent >= 0
           && m_series[static_cast<std::size_t>(s.parent)].name == "render";
}

std::string Recorder::costliest_pass(Side side, double pass_frames) const {
    std::string name;
    double best = 0.0;

    // Look at every pass, a section one level inside `render`.
    for (const Series& s : m_series) {
        // Anything that is not a direct child of `render` is not a pass.
        if (!is_pass(s)) {
            continue;
        }

        // The GPU's mean is over the frames whose pass times count, the CPU's over every frame.
        const double v = side == Side::Gpu ? s.gpu_sum / pass_frames
                                           : s.cpu_sum / static_cast<double>(m_frames.size());

        // A costlier pass than any before takes the name.
        if (v > best) {
            best = v;
            name = std::format("{} {:.2f} ms", s.name, v);
        }
    }

    return name;
}

double Recorder::passes_gpu(double pass_frames) const {
    double sum = 0.0;

    // Sum the GPU means of every pass inside `render`.
    for (const Series& s : m_series) {
        // A pass is a direct child of `render`.
        if (is_pass(s)) {
            sum += s.gpu_sum / pass_frames;
        }
    }

    return sum;
}

void Recorder::put_bound(
    std::string& out, double frame, double cpu, double gpu, double swap
) const {
    // The first sentence names what bounds the frame. Within 5% (1.05) of the target, it keeps it.
    if (frame <= m_target_ms * 1.05) {
        put(out, "Keeps its target: {:.2f} ms a frame against {:.2f} ms. ", frame, m_target_ms);
    } else if (gpu >= 0.0 && gpu >= 0.8 * frame) {
        // The GPU busy for 80% (0.8) or more of the frame bounds it.
        put(out,
            "GPU-bound: the GPU takes {:.2f} ms of a {:.2f} ms frame (target {:.2f}). ",
            gpu,
            frame,
            m_target_ms);
    } else if (cpu >= 0.8 * frame || (gpu >= 0.0 && cpu > gpu)) {
        // The window's thread busy for 80% of the frame, or longer than the GPU, bounds it. The
        // GPU's time is shown when it was measured.
        put(out,
            "CPU-bound: the window's thread works {:.2f} ms of a {:.2f} ms frame (target {:.2f}), "
            "the GPU {}. ",
            cpu,
            frame,
            m_target_ms,
            gpu >= 0.0 ? std::format("{:.2f} ms", gpu) : std::string("not measured"));
    } else if (gpu < 0.0 && swap >= 0.3 * frame) {
        // With no GPU timers, a swap that waits 30% (0.3) or more of the frame points at the GPU.
        put(out,
            "Probably GPU-bound: no GPU timers, and the swap waits {:.2f} ms of a {:.2f} ms "
            "frame. ",
            swap,
            frame);
    } else {
        // Nothing stands out: give each side's time, the GPU's when it was measured.
        put(out,
            "Mixed: CPU work {:.2f} ms, GPU {}, swap {:.2f} ms of a {:.2f} ms frame (target "
            "{:.2f}). ",
            cpu,
            gpu >= 0.0 ? std::format("{:.2f} ms", gpu) : std::string("not measured"),
            swap,
            frame,
            m_target_ms);
    }
}

void Recorder::put_headroom(std::string& out) const {
    // How much slower a device's processor and GPU can be and still keep 60 frames a second, from
    // each side's work without its waits (p90): the measure that carries over to a weaker device.
    const auto [main_work, render_work, gpu_work] = work_p90();
    // The processor's side is its busier thread.
    const double cpu_work = std::max(main_work, render_work);

    // Without measured work there is no ratio to give.
    if (cpu_work <= 0.0) {
        return;
    }

    put(out,
        " For 60 fps ({:.1f} ms) a device's processor may be {:.1f}x slower than this one's",
        kLowEndBudgetMs,
        kLowEndBudgetMs / cpu_work);

    // The GPU's ratio, when its time was measured.
    if (gpu_work > 0.0) {
        put(out, ", its GPU {:.1f}x slower at this resolution", kLowEndBudgetMs / gpu_work);
    }

    put(out, ".");
}

std::string Recorder::verdict() const {
    // With no frame there is nothing to judge.
    if (m_frames.empty()) {
        return "No frame was measured.";
    }

    // The mean frame time and the mean of each side's time.
    const double frame = mean_frame();
    const double game = mean_game();
    const double gpu = mean_gpu();
    const double swap = mean_cpu("swap");

    // The window's thread works through these; the wait for the next tick and the swap are not
    // work. (With the Vulkan renderer the world is recorded on a thread of its own, inside
    // `render` here.)
    const double cpu = game + mean_cpu("scene") + mean_cpu("prepare") + mean_cpu("render")
                       + mean_cpu("present") + mean_cpu("overlay");

    // The costliest top-level section and, inside `render`, the costliest pass on each side.
    const auto [costliest, costliest_ms] = costliest_section(game);
    // The passes' GPU averages are over the frames whose pass times count; at least 1 to divide by.
    const double pass_frames = static_cast<double>(std::max<std::size_t>(m_pass_frames, 1));
    const std::string cpu_pass = costliest_pass(Side::Cpu, pass_frames);
    // The passes' own GPU times, when they hold the frame's: the Vulkan renderer times only the
    // whole frame on the GPU (its passes' times are near 0), so no pass is named there.
    const double passes = passes_gpu(pass_frames);

    // The passes hold the frame's GPU time when they add up to at least a quarter (0.25) of it,
    // or when the frame's GPU time was not measured.
    const bool passes_timed = gpu < 0.0 || passes >= 0.25 * gpu;

    const std::string gpu_pass =
        passes_timed ? costliest_pass(Side::Gpu, pass_frames) : std::string();

    std::string out;

    put_bound(out, frame, cpu, gpu, swap);
    put(out, "Costliest on the CPU: {} {:.2f} ms", costliest, costliest_ms);

    // Name the costliest pass inside `render`, when any pass took time.
    if (!cpu_pass.empty()) {
        put(out, " (in render: {})", cpu_pass);
    }

    put(out, ".");

    // Name the GPU's costliest pass, or say why none is named.
    if (!gpu_pass.empty()) {
        put(out, " Costliest pass on the GPU: {}.", gpu_pass);
    } else if (!passes_timed) {
        // The passes' GPU times do not hold the frame's, so naming one would mislead.
        put(out, " The passes' GPU times are not measured, only the whole frame's.");
    }

    put_headroom(out);

    return out;
}

void Recorder::put_capture(std::string& out, std::size_t ticks, std::size_t between) const {
    // The capture's line: the skipped and split frames are named only when there were any, and the
    // target is also given in frames a second (1000 ms over the target).
    put(out,
        "- capture: {:.1f} s, {} frames ({} tick, {} between ticks{}), target {:.2f} ms ({:.0f} "
        "fps)\n",
        seconds(),
        m_frames.size(),
        ticks,
        between,
        std::format(
            "{}{}",
            m_skipped > 0 ? std::format(", {} paused or movie frames left out", m_skipped)
                          : std::string(),
            m_split > 0
                ? std::format(
                      ", passes timed in {} of them (left out of the frame's GPU time)", m_split
                  )
                : std::string()
        ),
        m_target_ms,
        1000.0 / m_target_ms);
}

void Recorder::put_frame_times(
    std::string& out,
    const std::vector<float>& frame_ms,
    const std::vector<float>& game_ms,
    std::size_t ticks
) const {
    // A hitch is a frame over twice the median (0.5) frame time.
    const double median = percentile(frame_ms, 0.5);
    std::size_t hitches = 0;

    // Count the frames over twice (2.0) the median.
    for (const float v : frame_ms) {
        hitches += v > 2.0 * median ? 1 : 0;
    }

    // A table of mean and percentiles (p50, p90, p99 and the max as p100) for each kind of time.
    put(out, "\n## Frame times (ms)\n\n```\n");
    put(out, "{:<14}{:>8}{:>8}{:>8}{:>8}{:>8}{:>8}\n", "", "avg", "p50", "p90", "p99", "max", "n");
    const Work w = work();

    put_times_row(out, "frame", frame_ms);
    put_times_row(out, "game tick", game_ms);
    put_times_row(out, "gpu", w.gpu);
    // Each side's work without its waits: on a slower device the frame is at least the largest.
    put_times_row(out, "window work", w.main);

    // The render thread's row only with a threaded renderer.
    if (!w.render.empty()) {
        put_times_row(out, "render work", w.render);
    }

    const double length = seconds();

    // The rates are 0 for a capture of no length, rather than a division by zero.
    put(out,
        "```\n\n{:.1f} frames/s, {:.1f} ticks/s; {} frames over twice the median ({:.1f} ms).\n",
        length > 0.0 ? static_cast<double>(m_frames.size()) / length : 0.0,
        length > 0.0 ? static_cast<double>(ticks) / length : 0.0,
        hitches,
        2.0 * median);
}

void Recorder::section_order(int parent, std::vector<int>& order) const {
    // The series are in the order they were first timed, so children keep that order.
    for (std::size_t i = 0; i < m_series.size(); ++i) {
        // A child of `parent`, then its own subtree.
        if (m_series[i].parent == parent) {
            order.push_back(static_cast<int>(i));
            section_order(static_cast<int>(i), order);
        }
    }
}

void Recorder::put_section_row(
    std::string& out, const Series& s, double n, double pass_frames, double frame_pixels
) {
    // Two spaces of indent for each level of depth.
    std::string name(static_cast<std::size_t>(s.depth) * 2, ' ');

    name += s.name;

    // The name column is 34 wide: a name is cut to 33 so one space stays before the numbers.
    if (name.size() > 33) {
        name.resize(33);
    }

    // Fragment shader runs a frame, and how many times that covers the frame buffer; "-" when
    // not counted or the frame buffer's size is unknown.
    const double fragments =
        s.fragment_frames > 0 ? s.fragment_sum / static_cast<double>(s.fragment_frames) : -1.0;
    const std::string overdraw = fragments >= 0.0 && frame_pixels > 0.0
                                     ? std::format("{:.2f}", fragments / frame_pixels)
                                     : std::string("-");

    // The p95 (0.95) and max of each side; a section never timed on the GPU shows "-".
    put(out,
        "{:<34}{:>7.2f}{:>7.2f}{:>7.2f}{:>8}{:>7}{:>8}{:>8}{:>8}{:>6}\n",
        name,
        s.cpu_sum / n,
        percentile(s.cpu, 0.95),
        percentile(s.cpu, 1.0),
        s.gpu.empty() ? "-" : ms(s.gpu_sum / pass_frames),
        s.gpu.empty() ? "-" : ms(percentile(s.gpu, 0.95)),
        amount(static_cast<double>(s.draw_calls) / n),
        amount(static_cast<double>(s.triangles) / n),
        fragments >= 0.0 ? amount(fragments) : std::string("-"),
        overdraw);
}

void Recorder::put_sections(std::string& out, double frame_pixels) const {
    // In their tree: each after its parent, in the order they were first timed. The heading names
    // the GPU's frames only when some frames were split to time their passes.
    put(out,
        "\n## Sections (ms a frame over every frame{}; p95 and max over the frames they ran "
        "in)\n\n```\n",
        m_split > 0 ? ", the GPU's over the frames that timed their passes" : "");
    put(out,
        "{:<34}{:>7}{:>7}{:>7}{:>8}{:>7}{:>8}{:>8}{:>8}{:>6}\n",
        "section",
        "cpu",
        "p95",
        "max",
        "gpu",
        "p95",
        "draws",
        "tris",
        "frags",
        "over");
    // CPU means are over every frame, the GPU's over the frames whose pass times count.
    const double n = static_cast<double>(m_frames.size());
    const double pass_frames = static_cast<double>(std::max<std::size_t>(m_pass_frames, 1));
    std::vector<int> order;

    section_order(-1, order);

    // One row per section, in tree order.
    for (const int i : order) {
        put_section_row(out, m_series[static_cast<std::size_t>(i)], n, pass_frames, frame_pixels);
    }

    put(out, "```\n");
}

void Recorder::put_counters(std::string& out) const {
    const double n = static_cast<double>(m_frames.size());

    put(out, "\n## Counters (a frame: avg / max)\n\n");

    // Each counter's mean and maximum over the frames, on one line.
    for (std::size_t c = 0; c < stats::kCounterCount; ++c) {
        double sum = 0.0;
        double max = 0.0;

        // Sum the counter over the frames and keep its largest value.
        for (const FrameRow& f : m_frames) {
            const double v = static_cast<double>(f.counters[c]);

            sum += v;
            max = std::max(max, v);
        }

        // A comma comes before every counter but the first.
        put(out,
            "{}{} {} / {}",
            c == 0 ? "" : ", ",
            stats::counter_name(static_cast<stats::Counter>(c)),
            amount(sum / n),
            amount(max));
    }

    put(out, "\n");
}

void Recorder::put_gauges(std::string& out) const {
    // The gauges' section only when some gauge was set.
    if (m_gauges.empty()) {
        return;
    }

    // Sorted by name in a copy.
    std::vector<std::pair<std::string, Values>> gauges = m_gauges;

    std::sort(gauges.begin(), gauges.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    put(out, "\n## Gauges (avg / max)\n\n");
    bool first = true;

    // Each gauge's mean and maximum, a comma before every one but the first shown.
    for (const auto& [name, v] : gauges) {
        // A gauge that was only ever 0 is left out.
        if (v.max == 0.0 && v.sum == 0.0) {
            continue;  // never set to anything: says nothing here
        }

        put(out,
            "{}{} {} / {}",
            first ? "" : ", ",
            name,
            amount(v.sum / static_cast<double>(v.n)),
            amount(v.max));
        first = false;
    }

    put(out, "\n");
}

std::size_t Recorder::put_time_row(
    std::string& out, std::size_t at, double origin, double bucket
) const {
    // The bucket holding the next frame; a bucket with no frame gets no row.
    const double row_start = origin + bucket * std::floor((m_frames[at].start_s - origin) / bucket);
    std::size_t count = 0;
    std::size_t row_ticks = 0;
    std::size_t row_gpu = 0;
    double sum = 0.0;
    double max = 0.0;
    double game = 0.0;
    double gpu = 0.0;

    // Take every frame that starts inside this bucket.
    for (; at < m_frames.size() && m_frames[at].start_s < row_start + bucket; ++at) {
        const FrameRow& f = m_frames[at];

        count++;
        sum += f.frame_ms;
        max = std::max(max, f.frame_ms);

        // The game's time is averaged over the tick frames only.
        if (f.game_ms >= 0.0) {
            game += f.game_ms;
            row_ticks++;
        }

        // The GPU's time is averaged over the frames it was measured on.
        if (f.gpu_ms >= 0.0) {
            gpu += f.gpu_ms;
            row_gpu++;
        }
    }

    // Frames a second are the count over the summed frame time (1000 ms a second); a side not
    // measured in the row shows "-".
    put(out,
        "{:>6.0f}{:>7.1f}{:>9.2f}{:>9.2f}{:>9}{:>9}\n",
        row_start - origin,
        sum > 0.0 ? 1000.0 * static_cast<double>(count) / sum : 0.0,
        sum / static_cast<double>(count),
        max,
        row_ticks > 0 ? ms(game / static_cast<double>(row_ticks)) : std::string("-"),
        row_gpu > 0 ? ms(gpu / static_cast<double>(row_gpu)) : std::string("-"));

    return at;
}

void Recorder::put_time_line(std::string& out) const {
    // A row is a whole number of seconds, at least 1, so the rows are at most `kTimeLineRows`.
    const double bucket = std::max(1.0, std::ceil(seconds() / kTimeLineRows));

    put(out, "\n## Time line ({:.0f} s a row)\n\n```\n", bucket);
    put(out, "{:>6}{:>7}{:>9}{:>9}{:>9}{:>9}\n", "s", "fps", "frame", "max", "game", "gpu");
    const double origin = m_frames.front().start_s;

    // One row per bucket; put_time_row() moves `at` past the row's frames, which ends this one.
    for (std::size_t at = 0; at < m_frames.size();) {
        at = put_time_row(out, at, origin, bucket);
    }

    put(out, "```\n");
}

void Recorder::put_worst_frames(std::string& out) const {
    // The frames' indices, the slowest `kWorstFrames` sorted to the front.
    std::vector<std::size_t> worst(m_frames.size());

    // Every frame's index, in order, to be sorted below.
    for (std::size_t i = 0; i < worst.size(); ++i) {
        worst[i] = i;
    }

    const std::size_t shown = std::min(kWorstFrames, worst.size());
    const double origin = m_frames.front().start_s;

    std::partial_sort(
        worst.begin(),
        worst.begin() + static_cast<std::ptrdiff_t>(shown),
        worst.end(),
        [&](std::size_t a, std::size_t b) { return m_frames[a].frame_ms > m_frames[b].frame_ms; }
    );
    put(out, "\n## Worst frames\n\n");

    // One line per worst frame: its times, its costliest sections and its uploads.
    for (std::size_t k = 0; k < shown; ++k) {
        const FrameRow& f = m_frames[worst[k]];

        put(out,
            "- {:.2f} ms at {:.1f} s (tick {}, {}): game {}, gpu {}",
            f.frame_ms,
            f.start_s - origin,
            f.tick,
            stats::frame_kind_name(f.kind),
            ms(f.game_ms),
            ms(f.gpu_ms));

        // The frame's three costliest top-level sections, as many as it had.
        for (const auto& [index, time] : f.top) {
            // A place no section filled (-1) is left out.
            if (index >= 0) {
                put(out, ", {} {:.2f}", m_series[static_cast<std::size_t>(index)].name, time);
            }
        }

        // Called below, on this thread: returns the frame's count for `c`.
        const auto counter = [&](stats::Counter c) {
            return f.counters[static_cast<std::size_t>(c)];
        };
        // Bytes are shown in kilobytes (1024 bytes each).
        put(out,
            "; draws {}, texture uploads {} ({} KB), buffer uploads {} KB\n",
            amount(static_cast<double>(counter(stats::Counter::DrawCalls))),
            counter(stats::Counter::TextureUploads),
            counter(stats::Counter::TextureUploadBytes) / 1024,
            counter(stats::Counter::BufferUploadBytes) / 1024);
    }
}

std::string Recorder::report(const Context& context) const {
    std::string out;

    put(out, "# OpenRAC diagnostics recording\n\n");

    // The title line is left out when the caller gave none.
    if (!context.title.empty()) {
        put(out, "{}\n\n", context.title);
    }

    // The context's lines, as a list.
    for (const auto& [name, value] : context.lines) {
        put(out, "- {}: {}\n", name, value);
    }

    // Count the tick and between frames, and gather the frame and game times.
    std::size_t ticks = 0;
    std::size_t between = 0;
    std::vector<float> frame_ms;
    std::vector<float> game_ms;

    // Every measured frame gives its frame time; the tick frames give the game's time too.
    for (const FrameRow& f : m_frames) {
        frame_ms.push_back(static_cast<float>(f.frame_ms));

        // Only a tick's frame runs the game's code; the others are drawn between ticks.
        if (f.kind == stats::FrameKind::Tick) {
            ticks++;
            game_ms.push_back(static_cast<float>(std::max(f.game_ms, 0.0)));
        } else {
            between++;
        }
    }

    put_capture(out, ticks, between);

    // With no frame, the rest of the report has nothing to show.
    if (m_frames.empty()) {
        put(out, "\nNo frame was measured.\n");
        return out;
    }

    put(out, "\n## Verdict\n\n{}\n", verdict());
    put_frame_times(out, frame_ms, game_ms, ticks);
    put_sections(out, context.frame_pixels);
    put_counters(out);
    put_gauges(out);
    put_time_line(out);
    put_worst_frames(out);

    return out;
}

// ---- The capture ----

namespace {

// The one capture: the Recorder that takes frames, then the finished one until it is taken.
//
// The window starts, stops and takes it; stats calls read() from the thread that begins
// frames. Every member is guarded by `mutex`.
struct Session {
    std::mutex mutex;                    // Guards every other member.
    std::unique_ptr<Recorder> running;   // The Recorder taking frames; null when none does.
    std::unique_ptr<Recorder> finished;  // The Recorder done taking frames, until it is taken.
    bool active = false;                 // True from start() until take_finished() returns one.
    Clock::time_point started{};         // When start() was called, on the steady clock.
    double length = 0.0;                 // Seconds; 0 until stop() when started without one.
    double first_start = -1.0;           // The first frame's start, on stats' clock; -1 before it.
};

// Returns the one capture, made at its first use.
Session& session() {
    static Session s;

    return s;
}

// Returns the seconds from `t` to now on the steady clock.
double since(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now() - t).count();
}

// Takes a closed frame into the running capture, as stats' frame reader: each closed frame, in
// order, until the first one begun after the end, which finishes the capture. Called by stats
// from the thread that begins frames.
void read(const stats::Frame& frame, void*) {
    Session& s = session();
    const std::lock_guard lock(s.mutex);

    // A capture already finished takes no more frames.
    if (!s.running) {
        return;
    }

    // The capture's length counts from its first frame's start.
    if (s.first_start < 0.0) {
        s.first_start = frame.start_s;
    }

    // A capture run until stopped ends by itself after `kLongestCapture`.
    const double length = s.length > 0.0 ? s.length : kLongestCapture;

    // A frame begun after the end finishes the capture and is not taken.
    if (frame.start_s - s.first_start >= length) {
        s.finished = std::move(s.running);
        return;
    }

    s.running->add(frame);
}

}  // namespace

bool start(double seconds, double target_ms) {
    Session& s = session();

    // Set up the new capture under the lock; the reader is set after it is released.
    {
        const std::lock_guard lock(s.mutex);

        // One capture at a time: one not yet taken blocks the next.
        if (s.active) {
            return false;
        }

        s.running = std::make_unique<Recorder>(target_ms);
        s.finished.reset();
        s.active = true;
        s.started = Clock::now();
        s.length = std::max(seconds, 0.0);
        s.first_start = -1.0;
    }
    // The reader goes in once the session is ready, since read() may run as soon as it is set.
    stats::set_reader(read, nullptr);

    return true;
}

void stop() {
    Session& s = session();
    const std::lock_guard lock(s.mutex);

    // A running capture whose end is not yet reached ends now: its length becomes the time so far,
    // at least a millisecond (1e-3 s) so it is not taken for "until stopped" (0).
    if (s.running && (s.length == 0.0 || since(s.started) < s.length)) {
        s.length = std::max(since(s.started), 1e-3);
    }
}

bool active() {
    Session& s = session();
    const std::lock_guard lock(s.mutex);

    return s.active;
}

double elapsed_s() {
    Session& s = session();
    const std::lock_guard lock(s.mutex);

    // No capture has no time.
    return s.active ? since(s.started) : 0.0;
}

double length_s() {
    Session& s = session();
    const std::lock_guard lock(s.mutex);

    return s.length;
}

std::unique_ptr<Recorder> take_finished() {
    Session& s = session();
    std::unique_ptr<Recorder> done;

    // Take the finished Recorder under the lock; the reader is removed after it is released.
    {
        const std::lock_guard lock(s.mutex);

        // Frames come back a few late; one that never comes (the window stopped drawing) ends the
        // capture two seconds after its time with what it has.
        if (!s.finished && s.running && s.length > 0.0 && since(s.started) > s.length + 2.0) {
            s.finished = std::move(s.running);
        }

        // The capture is still taking frames.
        if (!s.finished) {
            return nullptr;
        }

        done = std::move(s.finished);
        s.active = false;
    }
    stats::set_reader(nullptr, nullptr);

    return done;
}

}  // namespace openrac::perf_capture
