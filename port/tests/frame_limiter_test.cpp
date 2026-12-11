// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame cap with VSync off, simulated: program::end_game_tick's ticks and frontend::between's frames
// on a simulated clock, with frames that cost a varying time and a system sleep that wakes late,
// paced three ways: each frame held by its start with the system's sleep, held by its start with
// the precise wait (as the low-latency frames are), and the frontend's choice (held by its showing
// above the tick rate). It prints, and checks, how evenly the frames reach the screen (the spread
// of the times between two swaps) and how far the moment each picture shows is from the moment it
// is shown at (the motion's judder). The arithmetic is the frontend's own
// (frontend/pacing.h, frame_pacing.h, common/precise_wait.h); the loop is a model of
// interpolation.cpp's, which needs a window. Its expected values are bounds: the chosen pacing
// against the system sleep's, and half a tick's length, not numbers from a run.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "common/precise_wait.h"
#include "game/common/frame_pacing.h"
#include "game/common/frontend/pacing.h"
#include "tests/check.h"

namespace {

using namespace openrac;
using frontend::CapEdge;
using std::chrono::duration;
using std::chrono::duration_cast;
using Clock = std::chrono::steady_clock;

// Returns `seconds` as a clock duration.
Clock::duration span(double seconds) {
    return duration_cast<Clock::duration>(duration<double>(seconds));
}

// Returns a clock duration in seconds.
double seconds(Clock::duration d) {
    return duration<double>(d).count();
}

// A system's sleep: how late it wakes, at most.
struct Timer {
    const char* name;  // What the printed lines call it.
    double late_most;  // The latest it wakes after its time, in seconds.
};

// The two sleeps simulated: one that wakes at most 80 us late, one with a 1 ms timer.
constexpr Timer kLinux{"Linux/Android timer", 0.00008};
constexpr Timer kWindows{"Windows 1 ms timer", 0.001};

// What one simulation measured, over its second half.
struct Result {
    double interval_spread_ms = 0.0;  // standard deviation of the time between two swaps
    double judder_ms = 0.0;           // standard deviation of (shown - drawn for)
    int frames = 0;                   // frames shown while measuring
    double tick_late_most_ms = 0.0;   // the latest a tick ran after its time
    double held_ms = 0.0;             // how long a drawn frame waited for its swap, on average
    double after_tick_ms = 0.0;  // how long after its tick's time a frame was shown, on average
};

// Returns the standard deviation of `v`.
double spread(const std::vector<double>& v) {
    double mean = 0.0;

    // The mean first, so the deviations can be taken from it.
    for (const double x : v) {
        mean += x / static_cast<double>(v.size());
    }

    double var = 0.0;

    // The variance: the mean of the squared deviations.
    for (const double x : v) {
        var += (x - mean) * (x - mean) / static_cast<double>(v.size());
    }

    return std::sqrt(var);
}

// `ticks` / 2 ticks of 60 a second at `cap` frames a second, after as many to settle.
class Simulation {
public:
    // Sets up a run that holds frames by `edge`, waits precisely when `precise`, sleeps as `timer` does
    // and draws at most `cap` frames a second for `ticks` ticks.
    Simulation(CapEdge edge, bool precise, Timer timer, double cap, int ticks = 240)
        : m_edge(edge),
          m_precise(precise),
          m_timer(timer),
          m_step(1.0 / cap),
          m_ticks(ticks) {}

    // Runs the ticks and frames and returns what the second half measured.
    Result run() {
        const double period = 1.0 / 60.0;
        Clock::time_point next_tick = m_now;

        // One pass per tick: the tick, its frame, then the frames until the next tick.
        for (int tick = 0; tick < m_ticks; ++tick) {
            m_measuring = tick >= m_ticks / 2;
            run_tick(next_tick, period);
            draw_between(next_tick, period);
        }

        return result();
    }

private:
    // Runs the game's tick due at `next_tick`, moves `next_tick` one `period` on and draws the
    // tick's own frame when the cap lets it start.
    void run_tick(Clock::time_point& next_tick, double period) {
        // The game's tick (the wait in program::end_game_tick, then simulation), due whenever
        // it runs (set_tick).
        wait(next_tick);

        // Only the second half counts, after the estimates have settled.
        if (m_measuring) {
            m_tick_late_most = std::max(m_tick_late_most, seconds(m_now - next_tick));
        }

        m_tick = next_tick;
        const double work = m_tick_work_dist(m_random);

        m_now += span(work);
        m_tick_work = std::max(work, 0.9 * m_tick_work);
        next_tick += span(period);

        // The tick's own frame (draw_tick_frame), when the cap lets it start.
        // The cap may hold this frame back; the frames between ticks catch up then.
        if (frontend::frame_may_start(1.0 / m_step, start_time(), m_now)) {
            draw(period);
        }
    }

    // Draws the frames between the tick that ran and the one due at `next_tick` (between).
    void draw_between(Clock::time_point next_tick, double period) {
        // Ends when the next frame would start or show at or after the next tick.
        for (;;) {
            const Clock::time_point start = start_time();

            // The cap holds the frame until its start.
            if (m_now < start) {
                // A start at or past the next tick belongs to that tick.
                if (start >= next_tick) {
                    break;
                }

                wait(start);
            }

            // A frame that would show past the next tick, plus its slip, waits for that tick.
            if (shown_at() >= next_tick + slip(period)) {
                break;
            }

            draw(period);
        }
    }

    // Returns what the measured second half gave.
    [[nodiscard]] Result result() const {
        Result r;

        r.interval_spread_ms = spread(m_intervals) * 1000.0;
        r.judder_ms = spread(m_judder) * 1000.0;
        r.frames = static_cast<int>(m_intervals.size());
        r.tick_late_most_ms = m_tick_late_most * 1000.0;

        // The mean time a drawn frame waited for its swap.
        for (const double h : m_held) {
            r.held_ms += h * 1000.0 / static_cast<double>(m_held.size());
        }

        // The mean time from a tick to the showing of its frames.
        for (const double a : m_after_tick) {
            r.after_tick_ms += a * 1000.0 / static_cast<double>(m_after_tick.size());
        }

        return r;
    }

    // The system's sleep (late by up to the timer's most), or the precise wait over it.
    void wait(Clock::time_point until) {
        const auto sleep = [this](Clock::time_point to) {
            std::uniform_real_distribution<double> late(0.0, m_timer.late_most);
            m_now = std::max(m_now, to + span(late(m_random)));
        };

        // Without the precise wait, one sleep, late as the timer is.
        if (!m_precise) {
            // A time already past needs no sleep.
            if (m_now < until) {
                sleep(until);
            }

            return;
        }

        precise_wait::hybrid_wait(
            until,
            m_margin,
            [this] { return m_now; },
            sleep,
            [this] { m_now += std::chrono::microseconds(2); }
        );
    }

    // Returns how far past the next tick a frame may still show; none when frames are held by their start.
    [[nodiscard]] Clock::duration slip(double period) const {
        return m_edge == CapEdge::Present
                   ? span(frontend::tick_slip(m_step, period, frontend::kLagTicks, m_tick_work))
                   : Clock::duration{};
    }

    // Returns when the cap lets the next frame start.
    [[nodiscard]] Clock::time_point start_time() const {
        return frontend::cap_start(
            m_edge, m_due, frontend::present_lead(m_cost, m_cost_spread, m_step)
        );
    }

    // When a frame begun now is shown, by the frontend's estimate (next_display, VSync off).
    [[nodiscard]] Clock::time_point shown_at() const {
        const auto drawn = frontend::shown_at(m_now, m_cost, 0.0, {});

        return m_edge == CapEdge::Present && m_due.time_since_epoch().count() != 0
                   ? std::max(drawn, m_due)
                   : drawn;
    }

    // A frame: drawn for the estimated moment it is shown, then swapped (interpolation.cpp's
    // draw_kept and swapped).
    void draw(double period) {
        const Clock::time_point started = m_now;
        const Clock::time_point drawn_for = shown_at();
        // Most frames cost about the same; one in fifty is a spike.
        double cost = m_cost_dist(m_random);

        // One frame in fifty costs 3 ms more.
        if (m_spike(m_random) < 0.02) {
            cost += 0.003;
        }

        m_now += span(cost);
        const Clock::time_point ready = m_now;  // drawn, before any wait for its swap

        m_cost_spread = 0.8 * m_cost_spread + 0.2 * std::abs(cost - m_cost);
        m_cost = 0.8 * m_cost + 0.2 * cost;

        // Held by its showing: the swap waits for its due time, but not past the next tick's slip.
        if (m_edge == CapEdge::Present && m_due.time_since_epoch().count() != 0 && m_due > m_now) {
            wait(std::min(m_due, m_tick + span(period) + slip(period)));
        }

        const Clock::time_point shown = m_now;

        m_due = frontend::frame_pacing::next_due(
            m_due, m_edge == CapEdge::Present ? shown : started, m_now, span(m_step)
        );

        // The first frame shown has no frame before it to measure from.
        if (m_measuring && m_last_shown.time_since_epoch().count() != 0) {
            m_intervals.push_back(seconds(shown - m_last_shown));
            m_judder.push_back(seconds(shown - drawn_for));
            m_held.push_back(seconds(shown - ready));
            m_after_tick.push_back(seconds(shown - m_tick));
        }

        m_last_shown = shown;
    }

    CapEdge m_edge;  // What a frame is held by.
    bool m_precise;  // True for the precise wait over the sleep.
    Timer m_timer;   // The system's sleep.
    double m_step;   // The cap's time between frames, in seconds.
    int m_ticks;     // The ticks to run.
    // The random source, with a fixed seed so every run is the same.
    std::mt19937 m_random{20261030};
    // The work of a tick, 1 to 2 ms, and of a frame, 1.75 to 3.25 ms, and the spike draw.
    std::uniform_real_distribution<double> m_tick_work_dist{0.001, 0.002};
    std::uniform_real_distribution<double> m_cost_dist{0.00175, 0.00325};
    std::uniform_real_distribution<double> m_spike{0.0, 1.0};
    // The precise wait's learnt margin.
    precise_wait::Margin m_margin;
    // The simulated clock, started 100 s in so no time is zero, which means unset.
    Clock::time_point m_now = Clock::time_point{} + std::chrono::seconds(100);
    Clock::time_point m_tick{};        // The current tick's time.
    Clock::time_point m_due{};         // When the next frame is due.
    Clock::time_point m_last_shown{};  // When the last frame was shown.
    double m_cost = 0.004;             // A frame's estimated cost, in seconds.
    double m_cost_spread = 0.0;        // How far frames stray from that cost.
    double m_tick_work = 0.0;          // A tick's recent work, slowly decaying.
    double m_tick_late_most = 0.0;     // The latest a tick ran after its time.
    bool m_measuring = false;          // True in the measured second half.
    std::vector<double> m_intervals;   // Times between two swaps.
    std::vector<double> m_judder;      // Each frame's shown minus drawn-for time.
    std::vector<double> m_held;        // Each frame's wait for its swap.
    std::vector<double> m_after_tick;  // Each frame's time after its tick.
};

// Runs one `timer` at one `cap` paced the three ways, prints the measures and checks that the
// frontend's choice is never worse than the system's sleep.
void check_cap(Timer timer, double cap) {
    // The edge the frontend picks (interpolation.cpp, cap_edge).
    const CapEdge edge = cap > 60.0 ? CapEdge::Present : CapEdge::Start;
    const Result system_sleep = Simulation(CapEdge::Start, false, timer, cap).run();
    const Result precise = Simulation(CapEdge::Start, true, timer, cap).run();
    const Result chosen = Simulation(edge, true, timer, cap).run();

    std::printf(
        "%-19s cap %3.0f: frame time spread %.3f -> %.3f -> %.3f ms, judder %.3f -> "
        "%.3f -> %.3f ms, frames %d -> %d -> %d, tick late by %.2f -> %.2f -> %.2f ms, "
        "held %.2f ms\n",
        timer.name,
        cap,
        system_sleep.interval_spread_ms,
        precise.interval_spread_ms,
        chosen.interval_spread_ms,
        system_sleep.judder_ms,
        precise.judder_ms,
        chosen.judder_ms,
        system_sleep.frames,
        precise.frames,
        chosen.frames,
        system_sleep.tick_late_most_ms,
        precise.tick_late_most_ms,
        chosen.tick_late_most_ms,
        chosen.held_ms
    );
    // Never worse; for more frames than ticks, evener frames and motion at the same frame
    // rate, the tick never more than half a tick after its time.
    CHECK(chosen.interval_spread_ms <= system_sleep.interval_spread_ms * 1.05);
    CHECK(chosen.frames >= system_sleep.frames - 1);
    CHECK(chosen.tick_late_most_ms < 1000.0 / 60.0 / 2.0);

    // Above the tick rate, the showing holds frames, so they come evener than with the sleep.
    if (edge == CapEdge::Present) {
        CHECK(chosen.interval_spread_ms < 0.5 * system_sleep.interval_spread_ms);
        CHECK(chosen.judder_ms < 0.6 * system_sleep.judder_ms);
        // The latency it costs: a frame waits for its swap only its margin, a few ms.
        CHECK(chosen.held_ms < 3.0);
    }
}

// Checks that at every cap and timer the frontend's pacing is at least as even as the sleep's.
void test_the_chosen_pacing_is_never_worse() {
    std::printf(
        "VSync off, 60 ticks a second of 1-2 ms, frames of 1.75-3.25 ms (2%% +3 ms spikes);\n"
        "the system sleep -> the precise wait only (low-latency frames, caps up to the tick rate)\n"
        "-> held by the showing (caps above the tick rate):\n"
    );

    // Every timer at every cap, each run paced the three ways.
    for (const Timer timer : {kLinux, kWindows}) {
        // Caps below, at and above the 60 ticks a second.
        for (const double cap : {30.0, 60.0, 120.0, 144.0, 240.0}) {
            check_cap(timer, cap);
        }
    }
}

// Checks that over a minute the schedule does not drift away from the ticks.
void test_a_minute_does_not_drift() {
    // A minute: the schedule does not drift, and the frames stay as soon after their ticks.
    // Two caps above the tick rate, where frames are held by their showing.
    for (const double cap : {120.0, 144.0}) {
        const Result short_run = Simulation(CapEdge::Present, true, kLinux, cap).run();
        const Result minute = Simulation(CapEdge::Present, true, kLinux, cap, 7200).run();

        std::printf(
            "a minute at cap %3.0f: frame time spread %.3f ms, held %.2f ms, shown %.2f ms after "
            "the tick (%.2f in the first seconds), tick late by %.2f ms at most\n",
            cap,
            minute.interval_spread_ms,
            minute.held_ms,
            minute.after_tick_ms,
            short_run.after_tick_ms,
            minute.tick_late_most_ms
        );
        CHECK(minute.after_tick_ms < short_run.after_tick_ms + 1.0);
        CHECK(minute.held_ms < 3.0);
        CHECK(minute.tick_late_most_ms < 1000.0 / 60.0 / 2.0);
    }
}

}  // namespace

int main() {
    test_the_chosen_pacing_is_never_worse();
    test_a_minute_does_not_drift();

    return openrac::test::result();
}
