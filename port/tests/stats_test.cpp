// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The probes of common/stats.h: the OPENRAC_* switches a module declares with stats::probe, which
// the overlay lists and turns on and off. These are characterisation tests, written before probe
// moved onto common/env.h: they pin what it did when it called getenv itself (a switch is on when
// its variable is set, whatever the value, and each variable has one probe). The tests after them
// came with the move: each probe's variable is a flag of the table read as set, and a name the
// table does not hold as a flag starts off. The dump and begin_frame tests at the end are
// characterisation tests too, written before write_frame and begin_frame are split: they pin the
// dump's line and begin_frame's resets as they are today.

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <semaphore>
#include <string>
#include <string_view>
#include <thread>

#include "check.h"
#include "common/env.h"
#include "common/stats.h"

namespace {

namespace env = openrac::env;
namespace stats = openrac::stats;

// A memory resource that counts its allocations and passes them to new and delete, to see whether
// the frames' storage allocates once warmed.
class CountingResource : public std::pmr::memory_resource {
public:
    // How many allocations it has made; atomic, as the worker thread of a test allocates too.
    std::atomic<std::size_t> allocations{0};

private:
    // Counts the allocation and makes it.
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        ++allocations;
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    // Frees it; frees are not counted.
    void do_deallocate(void* ptr, std::size_t bytes, std::size_t alignment) override {
        std::pmr::new_delete_resource()->deallocate(ptr, bytes, alignment);
    }

    // Returns whether `other` is this resource: only then may one free what the other allocated.
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
};

// The default memory resource of the whole test (main sets it), so the frames' storage counts here.
CountingResource profiling_storage;

// The variables the port's modules declare through stats::probe, all 31: what probe accepted
// while it called getenv, on when set to anything, is what each row of the table must keep.
constexpr std::array<std::string_view, 31> kProbedVariables = {
    "OPENRAC_CAMERA_INSTANCE_CULL_OFF",
    "OPENRAC_CAM_LOG",
    "OPENRAC_DEBUG",
    "OPENRAC_DEPTH_REUSE_OFF",
    "OPENRAC_EARLY_LIGHTING_OFF",
    "OPENRAC_FPS",
    "OPENRAC_GPU_DRIVEN_OFF",
    "OPENRAC_GPU_MATERIALS_OFF",
    "OPENRAC_HERO_SHADOW",
    "OPENRAC_HITCH",
    "OPENRAC_MOBY_SPHERE_CULL_OFF",
    "OPENRAC_OPAQUE_COLOUR_BATCH_OFF",
    "OPENRAC_OPAQUE_SPECIALISE_OFF",
    "OPENRAC_PACING",
    "OPENRAC_PROBE_COMPUTE_OFF",
    "OPENRAC_PROBE_TILED_REFERENCE",
    "OPENRAC_PROBE_ZERO_WEIGHT_REFERENCE",
    "OPENRAC_PVS_OFF",
    "OPENRAC_SHADOW_ATLAS_OFF",
    "OPENRAC_SHADOW_BATCH_OFF",
    "OPENRAC_SHADOW_FILTER_REFERENCE",
    "OPENRAC_SHADOW_GATHER_OFF",
    "OPENRAC_SHADOW_LAYER_REFERENCE",
    "OPENRAC_SHADOW_SOLID_OFF",
    "OPENRAC_SHOT_BETWEEN",
    "OPENRAC_SUN_INSTANCE_CULL_OFF",
    "OPENRAC_SUN_RECEIVER_CULL_OFF",
    "OPENRAC_SUN_TIMING_DETAIL",
    "OPENRAC_VK_EFFECT_UPLOAD_REUSE_OFF",
    "OPENRAC_VK_PARTICLE_TEXTURE_REUSE_OFF",
    "OPENRAC_VK_UNIFORM_REUSE_OFF",
};

// Sets the process's variable `name` to `value`, or unsets it when `value` is null.
void put_variable(const char* name, const char* value) {
#if defined(_WIN32)
    // Windows unsets a variable that is given the empty string.
    CHECK(_putenv_s(name, value != nullptr ? value : "") == 0);
#else
    // POSIX has a call of its own for unsetting.
    if (value == nullptr) {
        CHECK(unsetenv(name) == 0);
        return;
    }

    CHECK(setenv(name, value, 1) == 0);
#endif
}

// Returns the listed probe of `variable`, or null when none is listed.
stats::Probe* listed(const char* variable) {
    // The list is in the order the probes were declared, one per variable.
    for (stats::Probe* probe : stats::probes()) {
        // The probe of that variable, by name, as the overlay and the tests' references find it.
        if (std::strcmp(probe->variable, variable) == 0) {
            return probe;
        }
    }

    return nullptr;
}

// Returns how many listed probes are of `variable`.
int times_listed(const char* variable) {
    int count = 0;

    // Every listed probe, since a variable listed twice is what this counts.
    for (const stats::Probe* probe : stats::probes()) {
        // One of that variable, by name.
        if (std::strcmp(probe->variable, variable) == 0) {
            ++count;
        }
    }

    return count;
}

// Sets the variables the tests probe. Run first, before anything reads the environment, and each
// variable is probed once only, since a probe keeps what it read the first time.
void set_the_variables() {
    put_variable("OPENRAC_CAM_LOG", "1");
    put_variable("OPENRAC_FPS", "0");
    put_variable("OPENRAC_HITCH", "00");
    put_variable("OPENRAC_DEBUG", nullptr);
    put_variable("OPENRAC_PACING", "1");
    put_variable("OPENRAC_SHOT_BETWEEN", nullptr);
    put_variable("OPENRAC_NOT_IN_THE_TABLE", "1");
    put_variable("OPENRAC_SHOT_FROM", "1");
#if !defined(_WIN32)
    // Windows cannot hold a variable set to the empty string.
    put_variable("OPENRAC_PVS_OFF", "");
#endif
}

// Tests that a switch is on when its variable is set, whatever the value: 1, 0, 00 and empty.
void test_a_set_switch_is_on_whatever_its_value() {
    CHECK(stats::probe("OPENRAC_CAM_LOG", "the camera, in the log"));
    CHECK(stats::probe("OPENRAC_FPS", "the ticks per second, in the log"));
    CHECK(stats::probe("OPENRAC_HITCH", "each slow tick, in the log"));
#if !defined(_WIN32)
    CHECK(stats::probe("OPENRAC_PVS_OFF", "no baked camera visibility"));
#endif
}

// Tests that a switch is off when its variable is unset.
void test_an_unset_switch_is_off() {
    CHECK(!stats::probe("OPENRAC_DEBUG", "the game's state, in the log"));
}

// Tests that a second probe of a variable is the first: the same switch, listed once, keeping the
// first description.
void test_a_variable_has_one_probe() {
    const bool& first = stats::probe("OPENRAC_PACING", "each frame shown, in the log");
    const bool& second = stats::probe("OPENRAC_PACING", "another description");

    CHECK(&first == &second);
    CHECK(times_listed("OPENRAC_PACING") == 1);

    const stats::Probe* probe = listed("OPENRAC_PACING");

    CHECK(probe != nullptr && std::strcmp(probe->what, "each frame shown, in the log") == 0);
}

// Tests that turning a listed probe on and off, as the overlay does, is what its callers then read.
void test_the_list_switches_a_probe() {
    const bool& between = stats::probe("OPENRAC_SHOT_BETWEEN", "the frames between ticks");
    stats::Probe* probe = listed("OPENRAC_SHOT_BETWEEN");

    CHECK(probe != nullptr);

    // The rest of the test needs the listed probe.
    if (probe == nullptr) {
        return;
    }

    probe->on = true;
    CHECK(between);
    probe->on = false;
    CHECK(!between);
}

// Tests that every probed variable is a flag of the table that reads as on when set to anything.
void test_each_probed_variable_is_a_flag_read_as_set() {
    // Each of them, since a probe added with another reading is what this would find.
    for (const std::string_view name : kProbedVariables) {
        const std::optional<env::Var> var = env::find(name);

        CHECK(var.has_value());

        // The row's reading needs the row.
        if (!var) {
            continue;
        }

        CHECK(env::variable(*var).kind == env::Kind::Flag);
        CHECK(env::variable(*var).truth == env::Truth::Set);
    }
}

// Tests that a set variable the table lacks, or holds as no flag, starts its probe off, listed.
void test_a_name_that_is_no_flag_of_the_table_starts_off() {
    CHECK(!stats::probe("OPENRAC_NOT_IN_THE_TABLE", "a probe without its row"));
    CHECK(times_listed("OPENRAC_NOT_IN_THE_TABLE") == 1);
    CHECK(!stats::probe("OPENRAC_SHOT_FROM", "a variable of another kind"));
}

// Counter measurements remain independent of overlay and dump ownership.
void test_frame_counter_measurements_have_their_own_client() {
    stats::set_enabled(stats::Client::FrameCounter, true);
    CHECK(stats::enabled());
    stats::set_enabled(stats::Client::Overlay, true);
    stats::set_enabled(stats::Client::FrameCounter, false);
    CHECK(stats::enabled());
    stats::set_enabled(stats::Client::Dump, true);
    stats::set_enabled(stats::Client::Overlay, false);
    CHECK(stats::enabled());
    stats::set_enabled(stats::Client::Dump, false);
    CHECK(!stats::enabled());
}

// Tests that a frame the render worker records keeps its own counters, sections, gauges and GPU
// time while the window thread begins and records the next tick, and that both reach the history
// whole once the worker's frame is completed.
void test_overlapping_frame_recordings() {
    stats::set_enabled(stats::Client::Overlay, true);
    stats::begin_frame(stats::FrameKind::Tick, 101);
    stats::gauge("previous tick", 1);
    stats::add_gauge("view total", 2);
    stats::count(stats::Counter::DrawCalls, 2);
    auto render = stats::take_frame();
    std::binary_semaphore submitted{0};
    std::binary_semaphore resume{0};

    std::thread worker([&] {
        stats::enter_render_thread();
        const stats::FrameBinding binding(render);
        const stats::Scope section("worker");
        stats::count(stats::Counter::DrawCalls, 3);
        stats::gpu_frame_result(stats::gpu_frame_begin(), 2.5);
        submitted.release();
        resume.acquire();
        stats::gauge("rendered", 1);
        stats::add_gauge("view total", 3);
        stats::add_gauge("view total", 4);
        stats::gauge("previous tick", 2);
    });
    submitted.acquire();
    stats::begin_frame(stats::FrameKind::Tick, 102);
    stats::add_gauge("view total", 7);
    {
        const stats::Scope section("next tick");
        stats::count(stats::Counter::DrawCalls, 7);
    }
    const auto* last = stats::history(0);

    CHECK(last == nullptr || last->tick < 101);
    resume.release();
    worker.join();
    {
        stats::FrameBinding previous(render);
        stats::collect_gpu_results();
        previous.complete();
    }
    const auto draws = static_cast<std::size_t>(stats::Counter::DrawCalls);

    // The value of the frame's gauge `name`; none when the frame or the gauge is missing.
    const auto gauge_value = [](const stats::Frame* frame,
                                std::string_view name) -> std::optional<double> {
        // No frame has no gauges.
        if (frame) {
            // Look for the gauge by name.
            for (const auto& [key, value] : frame->gauges) {
                // Found: its value.
                if (key == name) {
                    return value;
                }
            }
        }

        return std::nullopt;
    };
    const auto* rendered = stats::history(0);

    CHECK(rendered != nullptr && rendered->tick == 101 && rendered->counters[draws] == 5);
    CHECK(rendered != nullptr && rendered->gpu_ms() == 2.5 && rendered->pending_gpu == 0);
    CHECK(rendered != nullptr && rendered->sections.size() == 1);
    CHECK(gauge_value(rendered, "view total") == 9);
    CHECK(gauge_value(rendered, "previous tick") == 2);
    stats::begin_frame(stats::FrameKind::Tick, 103);
    const auto* tick = stats::history(0);

    CHECK(tick != nullptr && tick->tick == 102 && tick->counters[draws] == 7);
    CHECK(
        tick != nullptr && tick->sections.size() == 1 && tick->sections.front().name == "next tick"
    );
    CHECK(gauge_value(tick, "view total") == 7);
    stats::set_enabled(stats::Client::Overlay, false);
}

// Tests that recording through take_frame and FrameBinding allocates nothing once every slot of the
// ring has been used once.
void test_recording_reuses_warmed_storage() {
    stats::set_enabled(stats::Client::Overlay, true);
    const auto record = [](std::uint64_t tick) {
        stats::begin_frame(stats::FrameKind::Tick, tick);
        stats::count(stats::Counter::DrawCalls);
        auto detached = stats::take_frame();
        {
            const stats::FrameBinding binding(detached);
            const stats::Scope section("reused worker section");
            stats::gauge("reused gauge", 1.0);
            stats::count(stats::Counter::DrawCalls);
        }
        stats::restore_frame(detached);
    };

    // Warm every slot of the ring.
    for (std::uint64_t i = 0; i < stats::kHistory; ++i) {
        record(i);
    }

    const auto warm_allocations = profiling_storage.allocations.load();

    // Go round the ring again: nothing more is allocated.
    for (std::uint64_t i = 0; i < stats::kHistory; ++i) {
        record(stats::kHistory + i);
    }

    CHECK(profiling_storage.allocations == warm_allocations);
    stats::set_enabled(stats::Client::Overlay, false);
}

// The frames dump (a capture's .jsonl): one line of JSON a frame, its names escaped.
void test_the_dump_writes_a_line_a_frame() {
    const std::string path = "stats_test_dump.jsonl";
    std::string error;

    CHECK(stats::open_dump(path, error));
    stats::begin_frame(stats::FrameKind::Tick, 7);
    {
        const stats::Scope part("a\"b");
        stats::gauge("g\\x", 1.5);
    }
    stats::begin_frame(stats::FrameKind::Between, 7);
    stats::close_dump();
    std::FILE* in = std::fopen(path.c_str(), "r");

    CHECK(in != nullptr);
    std::string text;

    // Read it whole, when it opened.
    if (in != nullptr) {
        char buffer[4096];
        std::size_t n = 0;

        // Chunk by chunk to the end.
        while ((n = std::fread(buffer, 1, sizeof buffer, in)) > 0) {
            text.append(buffer, n);
        }

        std::fclose(in);
    }

    std::remove(path.c_str());
    const std::string_view first = std::string_view(text).substr(0, text.find('\n') + 1);

    CHECK(first.starts_with("{\"frame\":"));
    CHECK(first.find(",\"tick\":7,\"kind\":\"tick\",\"alpha\":1.000,") != std::string_view::npos);
    CHECK(first.find("{\"name\":\"a\\\"b\",\"depth\":0,\"cpu_ms\":") != std::string_view::npos);
    CHECK(first.find("\"gauges\":{\"g\\\\x\":1.5}") != std::string_view::npos);
    CHECK(first.ends_with("}}\n"));
}

// Returns the file at `path` as text, and removes it.
std::string take_file(const std::string& path) {
    std::string text;
    std::FILE* in = std::fopen(path.c_str(), "r");

    CHECK(in != nullptr);

    // Read it whole, when it opened.
    if (in != nullptr) {
        char buffer[4096];
        std::size_t n = 0;

        // Chunk by chunk to the end.
        while ((n = std::fread(buffer, 1, sizeof buffer, in)) > 0) {
            text.append(buffer, n);
        }

        std::fclose(in);
    }

    std::remove(path.c_str());

    return text;
}

// Keeps the processor busy for at least `ms` of wall time.
void spin(double ms) {
    const auto start = std::chrono::steady_clock::now();

    // Until `ms` has passed.
    while (
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()
        < ms
    ) {
    }
}

// A frame's line holds its split passes, its whole-frame GPU time, every section with its own GPU
// time where it has one, and every gauge, separated by commas.
void test_the_dump_writes_gpu_times_split_passes_and_every_section() {
    const std::string path = "stats_test_gpu.jsonl";
    std::string error;

    CHECK(stats::open_dump(path, error));
    stats::begin_frame(stats::FrameKind::Between, 3, 0.5f);
    const std::uint64_t serial = stats::gpu_frame_begin();

    {
        const stats::Scope a("a");
    }
    {
        const stats::Scope b("b");
    }
    stats::gauge("g", 1.0);
    stats::gauge("h", 2.5);
    stats::gpu_frame_result(serial, 4.25);
    stats::gpu_result(serial, 0, 1.5);  // section "a", the first added
    stats::gpu_passes_split(serial);
    stats::close_dump();
    const std::string text = take_file(path);
    const std::string_view line = std::string_view(text).substr(0, text.find('\n') + 1);

    CHECK(line.find(",\"kind\":\"between\",\"alpha\":0.500,") != std::string_view::npos);
    CHECK(line.find("game_ms") == std::string_view::npos);  // a between frame has none
    // The whole-frame time wins over the sections' sum (Frame::gpu_ms).
    CHECK(line.find(",\"passes_split\":true,\"gpu_ms\":4.250,") != std::string_view::npos);
    CHECK(
        line.find(",\"gpu_ms\":1.500,\"draw_calls\":0,\"triangles\":0},{\"name\":\"b\",")
        != std::string_view::npos
    );
    CHECK(line.ends_with(",\"draw_calls\":0,\"triangles\":0}],\"gauges\":{\"g\":1,\"h\":2.5}}\n"));
}

// While nothing measures, begin_frame zeroes the counters, and a tick drops the game's time, so
// the next measured tick starts from 0 rather than from what ran unseen.
void test_a_frame_begun_while_nothing_measures_drops_the_counts() {
    CHECK(!stats::enabled());
    stats::count(stats::Counter::DrawCalls, 5);
    stats::begin_frame(stats::FrameKind::Between, 1);
    CHECK(stats::g_counters[static_cast<std::size_t>(stats::Counter::DrawCalls)] == 0);
    // The game runs 5 ms unseen, then a tick's frame begins: its time is dropped.
    stats::game_resumed();
    spin(5.0);
    stats::game_yielded();
    stats::begin_frame(stats::FrameKind::Tick, 1);
    const std::string path = "stats_test_unseen.jsonl";
    std::string error;

    CHECK(stats::open_dump(path, error));
    stats::begin_frame(stats::FrameKind::Tick, 2);
    stats::close_dump();
    const std::string text = take_file(path);

    CHECK(text.find(",\"game_ms\":0.000,") != std::string::npos);
}

// How many times poll_gpu ran, and the frame whose whole-frame GPU time it hands over.
int g_polls = 0;
std::uint64_t g_waiting = stats::kNoFrame;

// The renderer's poll: the waiting frame's GPU time comes back as 3 ms.
void poll_gpu() {
    ++g_polls;

    // Only a frame that asked for its time takes one.
    if (g_waiting != stats::kNoFrame) {
        stats::gpu_frame_result(g_waiting, 3.0);
        g_waiting = stats::kNoFrame;
    }
}

// begin_frame calls the renderer's poll once, after closing the last frame and before writing it,
// so the time the poll hands over is in that frame's line.
void test_begin_frame_polls_the_gpu_before_writing() {
    const std::string path = "stats_test_poll.jsonl";
    std::string error;

    CHECK(stats::open_dump(path, error));
    stats::set_gpu_hooks({nullptr, nullptr, poll_gpu});
    stats::begin_frame(stats::FrameKind::Between, 4);
    CHECK(g_polls == 1);
    g_waiting = stats::gpu_frame_begin();
    stats::begin_frame(stats::FrameKind::Between, 4);
    CHECK(g_polls == 2);
    stats::set_gpu_hooks({});
    stats::close_dump();
    const std::string text = take_file(path);

    CHECK(text.find(",\"gpu_ms\":3.000,") != std::string::npos);
}

}  // namespace

int main() {
    std::pmr::set_default_resource(&profiling_storage);
    test_the_dump_writes_a_line_a_frame();
    test_frame_counter_measurements_have_their_own_client();
    test_overlapping_frame_recordings();
    test_recording_reuses_warmed_storage();
    set_the_variables();
    test_a_set_switch_is_on_whatever_its_value();
    test_an_unset_switch_is_off();
    test_a_variable_has_one_probe();
    test_the_list_switches_a_probe();
    test_each_probed_variable_is_a_flag_read_as_set();
    test_a_name_that_is_no_flag_of_the_table_starts_off();
    test_the_dump_writes_gpu_times_split_passes_and_every_section();
    test_a_frame_begun_while_nothing_measures_drops_the_counts();
    test_begin_frame_polls_the_gpu_before_writing();

    return openrac::test::result();
}
