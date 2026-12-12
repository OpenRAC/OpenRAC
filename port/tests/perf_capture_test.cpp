// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The performance capture's summary (common/perf_capture.h): frames of its own, made here, summed
// into the report, with the verdict for a frame held up by the game's code, by the GPU, and one
// that keeps its target; and the capture through stats' frame reader, ended by its length. The
// tests named test_ are characterisation tests written before add, verdict and report are split:
// they pin the rows, sentences and tables those make today.

#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <thread>

#include "check.h"
#include "common/perf_capture.h"
#include "common/stats.h"

namespace {

namespace capture = openrac::perf_capture;
namespace stats = openrac::stats;

// Returns true when `part` is anywhere in `text`.
bool has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

// A tick's frame of `frame_ms`, the game's code taking `game_ms`, the renderer `render_ms` of it,
// `gpu_ms` on the GPU (-1: not timed) in two passes.
stats::Frame frame(
    std::uint64_t serial, double frame_ms, double game_ms, double render_ms, double gpu_ms
) {
    stats::Frame f;

    f.serial = serial;
    f.tick = serial;
    f.kind = stats::FrameKind::Tick;
    f.start_s = static_cast<double>(serial) * frame_ms / 1000.0;
    f.interval_ms = frame_ms;
    f.game_ms = game_ms;
    f.closed = true;
    f.counters[static_cast<std::size_t>(stats::Counter::DrawCalls)] = 100;
    f.sections.push_back({"scene", 0, 0.5, -1.0, 0, 0});
    f.sections.push_back({"render", 0, render_ms, -1.0, 100, 5000});
    f.sections.push_back(
        {"terrain", 1, render_ms * 0.75, gpu_ms < 0.0 ? -1.0 : gpu_ms * 0.25, 60, 4000}
    );
    f.sections.push_back(
        {"mobys", 1, render_ms * 0.25, gpu_ms < 0.0 ? -1.0 : gpu_ms * 0.75, 40, 1000}
    );
    f.sections.push_back({"swap", 0, 1.0, -1.0, 0, 0});
    f.gauges.emplace_back("mobys", 120.0);

    return f;
}

// A percentile is the sorted value at that fraction, 0 for no values.
void percentiles() {
    CHECK(capture::percentile({}, 0.5) == 0.0);
    CHECK(capture::percentile({3.0f, 1.0f, 2.0f}, 0.5) == 2.0);
    CHECK(capture::percentile({3.0f, 1.0f, 2.0f}, 1.0) == 3.0);
    CHECK(capture::percentile({3.0f, 1.0f, 2.0f}, 0.0) == 1.0);
    CHECK(capture::percentile({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, 0.95) == 10.0);
}

// Frames held up by the game's code are called CPU-bound, with the game tick's time.
void cpu_bound() {
    capture::Recorder r(20.0);

    // A hundred frames held up by the game's code.
    for (std::uint64_t i = 0; i < 100; ++i) {
        r.add(frame(i, 50.0, 30.0, 12.0, 6.0));
    }

    CHECK(r.frames() == 100);
    CHECK(r.seconds() > 4.9 && r.seconds() < 5.1);
    const std::string v = r.verdict();

    CHECK(has(v, "CPU-bound"));
    CHECK(has(v, "game tick 30.00 ms"));
    CHECK(has(v, "in render: terrain 9.00 ms"));
    CHECK(has(v, "Costliest pass on the GPU: mobys 4.50 ms"));

    // The whole frame timed on the GPU, its passes' times near 0 (the Vulkan renderer's): no pass
    // is named.
    capture::Recorder whole(20.0);

    // The same frames, the GPU timing only the whole frame.
    for (std::uint64_t i = 0; i < 100; ++i) {
        stats::Frame f = frame(i, 50.0, 30.0, 12.0, 0.004);

        f.gpu_frame_ms = 8.0;
        whole.add(f);
    }

    const std::string w = whole.verdict();

    CHECK(!has(w, "Costliest pass on the GPU"));
    CHECK(has(w, "passes' GPU times are not measured"));

    capture::Context context;

    context.title = "rac1-pal, Kerwan";
    context.lines.emplace_back("gpu", "a test");
    const std::string report = r.report(context);

    CHECK(has(report, "# OpenRAC diagnostics recording"));
    CHECK(has(report, "rac1-pal, Kerwan"));
    CHECK(has(report, "- gpu: a test"));
    CHECK(has(report, "100 frames (100 tick, 0 between ticks)"));
    CHECK(has(report, "20.0 frames/s"));
    // The tree: the passes indented under render.
    CHECK(has(report, "\nrender "));
    CHECK(has(report, "\n  terrain "));
    CHECK(has(report, "draw_calls 100 / 100"));
    CHECK(has(report, "mobys 120 / 120"));
    CHECK(has(report, "## Worst frames"));
}

// A split frame's counted fragments show per pass, with the overdraw over the frame buffer.
void pass_fragments() {
    capture::Recorder r(20.0);

    // Ten split frames, each with 1500 fragments counted for terrain.
    for (std::uint64_t i = 0; i < 10; ++i) {
        stats::Frame f = frame(i, 20.0, 5.0, 10.0, 8.0);

        f.passes_split = true;
        f.sections[2].gpu_fragments = 1500.0;  // terrain
        r.add(f);
    }

    capture::Context context;

    context.frame_pixels = 1000.0;
    const std::string report = r.report(context);

    CHECK(has(report, "frags"));
    CHECK(has(report, "1.50\n"));
}

// Frames held up by the GPU are called GPU-bound.
void gpu_bound() {
    capture::Recorder r(20.0);

    // Fifty frames held up by the GPU.
    for (std::uint64_t i = 0; i < 50; ++i) {
        r.add(frame(i, 40.0, 3.0, 4.0, 36.0));
    }

    CHECK(has(r.verdict(), "GPU-bound"));
}

// Frames inside the target are called keeping it.
void keeps_up() {
    capture::Recorder r(20.0);

    // Fifty frames inside the target.
    for (std::uint64_t i = 0; i < 50; ++i) {
        r.add(frame(i, 20.0, 3.0, 4.0, 5.0));
    }

    CHECK(has(r.verdict(), "Keeps its target"));
}

// Each side's work without its waits: the window thread's frame less the waits for the tick, the
// render thread and the present; the render thread's `render`; and what that leaves for 60 fps.
void work_without_waits() {
    capture::Recorder r(8.0);

    // Twenty frames with Vulkan's waits and a render thread.
    for (std::uint64_t i = 0; i < 20; ++i) {
        stats::Frame f = frame(i, 6.0, 1.0, 2.5, -1.0);

        f.gpu_frame_ms = 3.0;
        f.sections.push_back({"vulkan present", 1, 1.2, -1.0, 0, 0});
        f.sections.push_back({"vulkan queue present", 2, 1.0, -1.0, 0, 0});
        f.sections.push_back({"wait", 0, 1.0, -1.0, 0, 0});
        f.gauges.emplace_back("render thread wait ms", 2.0);
        r.add(f);
    }

    const std::string report = r.report({});

    CHECK(has(report, "window work       2.00"));
    CHECK(has(report, "render work       2.50"));
    const std::string v = r.verdict();

    CHECK(has(v, "processor may be 6.7x slower"));
    CHECK(has(v, "GPU 5.6x slower"));

    // Recorded on the window thread (no render thread to wait for): no render work of its own.
    capture::Recorder direct(8.0);

    direct.add(frame(0, 6.0, 1.0, 2.5, -1.0));
    CHECK(has(direct.report({}), "window work       6.00"));
    CHECK(!has(direct.report({}), "render work"));
}

// A paused or movie frame is left out and counted, and a GPU that was not timed says so.
void skips_paused_frames() {
    capture::Recorder r(20.0);
    stats::Frame held = frame(0, 20.0, 0.0, 1.0, -1.0);

    held.kind = stats::FrameKind::Held;
    r.add(held);
    r.add(frame(1, 20.0, 3.0, 4.0, -1.0));
    CHECK(r.frames() == 1);
    const std::string report = r.report({});

    CHECK(has(report, "1 paused or movie frames left out"));
    CHECK(has(report, "gpu") && has(report, "not measured"));
}

// A report with no frames says so.
void empty_report() {
    const capture::Recorder r(20.0);

    CHECK(has(r.report({}), "No frame was measured."));
}

// The capture as the window runs it: started, fed by stats' frames, finished by its length.
void through_stats() {
    CHECK(!stats::enabled());
    CHECK(capture::start(0.0, 20.0));
    CHECK(!capture::start(5.0, 20.0));  // one at a time
    CHECK(capture::active());
    CHECK(stats::enabled());  // the capture keeps the measurements on

    // Five frames fed to the capture, each with a section.
    for (int i = 0; i < 5; ++i) {
        stats::begin_frame(stats::FrameKind::Tick, static_cast<std::uint64_t>(i));
        {
            const stats::Scope s("render");
        }
    }

    CHECK(capture::take_finished() == nullptr);  // runs until stopped
    capture::stop();
    // Frames are taken once a later one closes them; the first begun past the end finishes it.
    std::unique_ptr<capture::Recorder> done;

    // Frames until one past the end finishes the capture.
    for (int i = 5; i < 400 && !done; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));  // past the shortest length
        stats::begin_frame(stats::FrameKind::Tick, static_cast<std::uint64_t>(i));
        done = capture::take_finished();
    }

    CHECK(done != nullptr);
    CHECK(done != nullptr && done->frames() >= 4);
    CHECK(!capture::active());
    CHECK(!stats::enabled());
}

// A history slot reused by a later frame holds only that frame's sections, gauges and GPU time.
void reused_history_slot() {
    stats::set_enabled(stats::Client::Overlay, true);
    stats::begin_frame(stats::FrameKind::Tick, 0);
    {
        const stats::Scope first("previous section");
        const stats::Scope nested("previous nested section");
        stats::gauge("previous gauge", 1);
        stats::gauge("shared gauge", 2);
    }
    const auto serial = stats::gpu_frame_begin();

    stats::gpu_result(serial, 0, 5.0);

    // Enough frames to come back to the first frame's slot of the ring.
    for (std::size_t tick = 1; tick <= stats::kHistory; ++tick) {
        stats::begin_frame(stats::FrameKind::Tick, tick);
    }

    stats::lap("replacement section");
    stats::gpu_result(serial, 0, 6.0);
    stats::gauge("shared gauge", 3);
    stats::gauge("shared gauge", 4);
    stats::begin_frame(stats::FrameKind::Tick, stats::kHistory + 1);
    const auto* frame = stats::history(0);

    CHECK(frame && frame->sections.size() == 1 && frame->gauges.size() == 1);

    // Look inside only when the frame is there as checked.
    if (frame && !frame->sections.empty() && !frame->gauges.empty()) {
        CHECK(frame->sections[0].name == "replacement section");
        CHECK(frame->sections[0].depth == 0 && frame->sections[0].gpu_ms == -1);
        CHECK(frame->gauges[0].first == "shared gauge" && frame->gauges[0].second == 4);
    }

    stats::set_enabled(stats::Client::Overlay, false);
}

// Ten tick frames of `frame_ms`, the game's code taking `game_ms` and the renderer 4 ms, `gpu_ms`
// on the GPU (-1: not timed).
capture::Recorder recorded(double frame_ms, double game_ms, double gpu_ms) {
    capture::Recorder r(20.0);

    // Ten alike frames.
    for (std::uint64_t i = 0; i < 10; ++i) {
        r.add(frame(i, frame_ms, game_ms, 4.0, gpu_ms));
    }

    return r;
}

// A tick's frame of `frame_ms` from `start_s`, the game's code taking 3 ms, its one section
// `render` taking 4 ms, no GPU time, no counters and no gauges.
stats::Frame bare(std::uint64_t serial, double start_s, double frame_ms) {
    stats::Frame f;

    f.serial = serial;
    f.tick = serial;
    f.kind = stats::FrameKind::Tick;
    f.start_s = start_s;
    f.interval_ms = frame_ms;
    f.game_ms = 3.0;
    f.closed = true;
    f.sections.push_back({"render", 0, 4.0, -1.0, 0, 0});

    return f;
}

// A row of the frame times table, as report() formats it.
std::string times_row(const char* name, double avg) {
    return std::format("\n{:<14}{:>8.2f}", name, avg);
}

// A game's picture (a movie's frame) is counted as left out, not measured.
void test_a_picture_frame_is_counted_not_measured() {
    capture::Recorder r(20.0);
    stats::Frame picture = bare(0, 0.0, 20.0);

    picture.kind = stats::FrameKind::Picture;
    r.add(picture);
    r.add(bare(1, 0.02, 20.0));
    CHECK(r.frames() == 1);
    CHECK(has(r.report({}), ", 1 paused or movie frames left out"));
}

// A frame between ticks has no game time: "-" in its worst-frame line and in a time line row of
// only such frames.
void test_a_between_frame_has_no_game_time() {
    capture::Recorder r(20.0);

    r.add(bare(0, 0.0, 20.0));
    stats::Frame between = bare(1, 1.5, 20.0);  // in the time line's second row (1 s a row)

    between.kind = stats::FrameKind::Between;
    r.add(between);
    const std::string report = r.report({});

    CHECK(has(report, "2 frames (1 tick, 1 between ticks)"));
    CHECK(has(report, "(tick 1, between): game -, gpu -"));
    // The row at 1 s: one frame of 20 ms is 50 frames a second, no game or GPU time.
    CHECK(has(
        report,
        std::format("{:>6.0f}{:>7.1f}{:>9.2f}{:>9.2f}{:>9}{:>9}\n", 1.0, 50.0, 20.0, 20.0, "-", "-")
    ));
}

// A frame still waiting for some GPU times gives no GPU time of its own, but its passes' count.
void test_a_frame_waiting_for_gpu_times_has_no_gpu_time() {
    capture::Recorder r(20.0);
    stats::Frame f = frame(0, 20.0, 3.0, 4.0, 8.0);

    f.pending_gpu = 1;
    r.add(f);
    CHECK(has(r.report({}), std::format("\n{:<14}{:>8}\n", "gpu", "not measured")));
    CHECK(has(r.verdict(), "Costliest pass on the GPU: mobys 6.00 ms"));  // 0.75 of 8 ms
}

// With pass sampling, a split frame gives its passes' GPU times and not its own; a frame not split
// gives its own and not its passes'.
void test_pass_sampling_counts_passes_only_on_split_frames() {
    capture::Recorder r(20.0);
    stats::Frame split = frame(0, 40.0, 3.0, 4.0, 8.0);

    split.passes_sampled = true;
    split.passes_split = true;
    r.add(split);
    stats::Frame whole = frame(1, 40.0, 3.0, 4.0, 4.0);

    whole.passes_sampled = true;
    r.add(whole);
    const std::string report = r.report({});

    CHECK(has(report, ", passes timed in 1 of them (left out of the frame's GPU time)"));
    CHECK(has(report, ", the GPU's over the frames that timed their passes;"));
    CHECK(has(report, std::format("\n{:<14}{:>8.2f}{:>8.2f}", "gpu", 4.0, 4.0)));  // whole's only
    CHECK(has(r.verdict(), "Costliest pass on the GPU: mobys 6.00 ms"));  // 0.75 of split's 8 ms
}

// Vulkan's waits for a swapchain image and for the frame slot are taken off the window's work.
void test_vulkan_waits_are_left_out_of_the_window_work() {
    capture::Recorder r(20.0);
    stats::Frame f = bare(0, 0.0, 10.0);

    f.sections.push_back({"vulkan acquire", 0, 1.0, -1.0, 0, 0});
    f.sections.push_back({"vulkan frame wait", 0, 2.0, -1.0, 0, 0});
    r.add(f);
    CHECK(has(r.report({}), times_row("window work", 10.0 - 1.0 - 2.0)));
}

// A worst frame's line names its three costliest top-level sections only; a section missing from
// a frame adds nothing to that frame.
void test_a_frame_row_keeps_its_three_costliest_sections() {
    capture::Recorder r(20.0);
    stats::Frame first = frame(0, 20.0, 3.0, 4.0, -1.0);

    first.sections.push_back({"hud", 0, 0.2, -1.0, 0, 0});
    r.add(first);
    r.add(frame(1, 20.0, 3.0, 4.0, -1.0));
    const std::string report = r.report({});

    CHECK(has(report, ", render 4.00, swap 1.00, scene 0.50; draws"));
    CHECK(!has(report, ", hud "));
    // hud: 0.2 ms over two frames is 0.10 a frame; its p95 and max over the one frame it ran in.
    CHECK(has(report, std::format("\n{:<34}{:>7.2f}{:>7.2f}{:>7.2f}", "hud", 0.1, 0.2, 0.2)));
}

// A frame with fewer than three top-level sections lists only those; without passes inside render
// none is named, and without gauges the report has no gauges section.
void test_a_frame_with_one_section_lists_only_it() {
    capture::Recorder r(20.0);

    r.add(bare(0, 0.0, 20.0));
    const std::string report = r.report({});

    CHECK(has(report, ": game 3.00, gpu -, render 4.00; draws 0, texture uploads 0 (0 KB)"));
    CHECK(!has(report, "## Gauges"));
    CHECK(!has(r.verdict(), "(in render:"));
}

// A gauge that was only ever 0 is left out; one whose largest value is 0 but that was set below
// it is shown.
void test_a_gauge_only_ever_zero_is_left_out() {
    capture::Recorder r(20.0);
    stats::Frame f = bare(0, 0.0, 20.0);

    f.gauges = {{"zero", 0.0}, {"dip", 0.0}, {"mobys", 120.0}};
    r.add(f);
    f = bare(1, 0.02, 20.0);
    f.gauges = {{"zero", 0.0}, {"dip", -1.0}, {"mobys", 120.0}};
    r.add(f);
    // Sorted by name; dip: (0 - 1) / 2 on average, 0 at most.
    CHECK(has(r.report({}), "\n## Gauges (avg / max)\n\ndip -0.5 / 0, mobys 120 / 120\n"));
}

// A frame over twice the median frame time is a hitch.
void test_a_frame_over_twice_the_median_is_a_hitch() {
    capture::Recorder r(20.0);

    r.add(bare(0, 0.0, 20.0));
    r.add(bare(1, 0.02, 20.0));
    r.add(bare(2, 0.04, 20.0));
    r.add(bare(3, 0.06, 50.0));
    // The median of 20, 20, 20 and 50 is 20: only 50 is over 2 * 20.
    CHECK(has(r.report({}), "; 1 frames over twice the median (40.0 ms)."));
}

// A capture of no length (one frame of 0 ms) gives rates of 0 rather than dividing by 0.
void test_a_capture_of_no_length_has_no_rates() {
    capture::Recorder r(20.0);

    r.add(bare(0, 0.0, 0.0));
    const std::string report = r.report({});

    CHECK(has(report, "\n0.0 frames/s, 0.0 ticks/s;"));
    CHECK(has(
        report,
        std::format("{:>6.0f}{:>7.1f}{:>9.2f}{:>9.2f}{:>9}{:>9}\n", 0.0, 0.0, 0.0, 0.0, "3.00", "-")
    ));
}

// A section's name and indent are cut to 33 characters, leaving a space before the numbers.
void test_a_long_section_name_is_cut() {
    capture::Recorder r(20.0);
    const std::string name(40, 'x');
    stats::Frame f = bare(0, 0.0, 20.0);

    f.sections.push_back({std::pmr::string(name), 1, 1.0, -1.0, 0, 0});  // inside render
    r.add(f);
    const std::string report = r.report({});

    CHECK(has(report, "\n  " + std::string(31, 'x') + " "));  // 2 of indent and 31 of name
    CHECK(!has(report, "\n  " + std::string(32, 'x')));       // the verdict names it whole
}

// With no frame there is nothing to judge.
void test_an_empty_recording_has_no_verdict() {
    CHECK(capture::Recorder(20.0).verdict() == "No frame was measured.");
}

// Without GPU timers, a window thread busy for 80% of the frame bounds it.
void test_cpu_bound_without_gpu_timers() {
    // 30 of the game, 0.5 of scene, 4 of render.
    CHECK(
        has(recorded(40.0, 30.0, -1.0).verdict(),
            "CPU-bound: the window's thread works 34.50 ms of a 40.00 ms frame (target 20.00), "
            "the GPU not measured. ")
    );
}

// A window thread busy for less than 80% of the frame, but longer than the GPU, bounds it.
void test_cpu_bound_by_a_quicker_gpu() {
    CHECK(
        has(recorded(40.0, 10.0, 6.0).verdict(),
            "CPU-bound: the window's thread works 14.50 ms of a 40.00 ms frame (target 20.00), "
            "the GPU 6.00 ms. ")
    );
}

// With GPU timers and nothing over 80% of the frame, the window's thread under the GPU's: mixed.
void test_mixed_with_gpu_timers() {
    CHECK(
        has(recorded(40.0, 3.0, 20.0).verdict(),
            "Mixed: CPU work 7.50 ms, GPU 20.00 ms, swap 1.00 ms of a 40.00 ms frame (target "
            "20.00). ")
    );
}

// Without GPU timers, a swap that waits 30% of the frame points at the GPU.
void test_a_long_swap_without_gpu_timers_points_at_the_gpu() {
    capture::Recorder r(20.0);

    // Ten frames whose swap (their last section) waits 15 ms.
    for (std::uint64_t i = 0; i < 10; ++i) {
        stats::Frame f = frame(i, 40.0, 3.0, 4.0, -1.0);

        f.sections.back().cpu_ms = 15.0;
        r.add(f);
    }

    CHECK(
        has(r.verdict(),
            "Probably GPU-bound: no GPU timers, and the swap waits 15.00 ms of a 40.00 ms "
            "frame. ")
    );
}

// Without GPU timers and with a short swap, nothing stands out: mixed, the GPU not measured.
void test_mixed_without_gpu_timers() {
    CHECK(
        has(recorded(40.0, 3.0, -1.0).verdict(),
            "Mixed: CPU work 7.50 ms, GPU not measured, swap 1.00 ms of a 40.00 ms frame "
            "(target 20.00). ")
    );
}

// A frame that only waits has no work: no pass is named and no device ratio given.
void test_no_measured_work_gives_no_device_ratio() {
    capture::Recorder r(20.0);
    stats::Frame f;

    f.kind = stats::FrameKind::Tick;
    f.interval_ms = 40.0;
    f.game_ms = 0.0;
    f.closed = true;
    f.sections.push_back({"wait", 0, 40.0, -1.0, 0, 0});
    r.add(f);
    CHECK(
        r.verdict()
        == "Mixed: CPU work 0.00 ms, GPU not measured, swap 0.00 ms of a 40.00 ms frame (target "
           "20.00). Costliest on the CPU: game tick 0.00 ms."
    );
}

}  // namespace

// Runs every test.
int main() {
    percentiles();
    cpu_bound();
    pass_fragments();
    gpu_bound();
    keeps_up();
    work_without_waits();
    skips_paused_frames();
    empty_report();
    through_stats();
    reused_history_slot();
    test_a_picture_frame_is_counted_not_measured();
    test_a_between_frame_has_no_game_time();
    test_a_frame_waiting_for_gpu_times_has_no_gpu_time();
    test_pass_sampling_counts_passes_only_on_split_frames();
    test_vulkan_waits_are_left_out_of_the_window_work();
    test_a_frame_row_keeps_its_three_costliest_sections();
    test_a_frame_with_one_section_lists_only_it();
    test_a_gauge_only_ever_zero_is_left_out();
    test_a_frame_over_twice_the_median_is_a_hitch();
    test_a_capture_of_no_length_has_no_rates();
    test_a_long_section_name_is_cut();
    test_an_empty_recording_has_no_verdict();
    test_cpu_bound_without_gpu_timers();
    test_cpu_bound_by_a_quicker_gpu();
    test_mixed_with_gpu_timers();
    test_a_long_swap_without_gpu_timers_points_at_the_gpu();
    test_mixed_without_gpu_timers();
    test_no_measured_work_gives_no_device_ratio();

    return openrac::test::result();
}
