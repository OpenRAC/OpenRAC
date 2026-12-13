// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The capture's function sampler (common/sampler.h): a thread that noted itself is sampled while
// sampling runs, and the report names it with its samples; nothing is reported when it did not run
// or the thread was left out. The tests named test_ are characterisation tests written before
// stop() is split: they pin the report's text as it is today.

#include <chrono>
#include <string>
#include <thread>

#include "check.h"
#include "common/sampler.h"

namespace {

namespace sampler = openrac::sampler;

// Keeps the processor busy for about `ms` of wall time.
void work(double ms) {
    const auto start = std::chrono::steady_clock::now();
    volatile unsigned sink = 0;

    // Spin until `ms` has passed.
    while (
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()
        < ms
    ) {
        sink = sink + 1;
    }
}

// Counts the times `text` holds `part`.
std::size_t occurrences(const std::string& text, const std::string& part) {
    std::size_t count = 0;

    // Each match, from just past the one before.
    for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
        ++count;
    }

    return count;
}

// A thread that gave no name is reported as "?".
void test_a_thread_without_a_name_is_reported_as_a_question_mark() {
    sampler::start();
    sampler::note_thread(nullptr);
    work(100.0);
    CHECK(sampler::stop().find("\n? thread, ") != std::string::npos);
}

// Two sampled threads each get their own list under the one "Hot functions" heading.
void test_two_threads_share_one_heading() {
    sampler::start();
    sampler::note_thread("first");
    work(100.0);
    std::thread second([] {
        sampler::note_thread("second");
        work(100.0);
    });
    second.join();
    const std::string report = sampler::stop();

    CHECK(occurrences(report, "## Hot functions") == 1);
    CHECK(report.find("first thread, ") != std::string::npos);
    CHECK(report.find("second thread, ") != std::string::npos);
}

}  // namespace

// Checks the sampler's report before a start, with one thread, after a restart and with the thread
// left out, then runs the tests.
int main() {
    CHECK(sampler::stop().empty());  // never started
    sampler::note_thread("early");   // nothing runs: not sampled

    // Without a sampler on this system, only the empty report is checked.
    if (!sampler::available()) {
        sampler::start();
        CHECK(sampler::stop().empty());
        return openrac::test::result();
    }

    sampler::start();
    sampler::note_thread("test");
    sampler::note_thread("test");  // once per start, however often it is called
    work(300.0);
    const std::string report = sampler::stop();

    CHECK(report.find("## Hot functions") != std::string::npos);
    CHECK(report.find("test thread, ") != std::string::npos);
    CHECK(report.find("early") == std::string::npos);
    CHECK(report.find('%') != std::string::npos);
    CHECK(sampler::stop().empty());  // stopped already

    // Started again: the thread is sampled anew.
    sampler::start();
    sampler::note_thread("again");
    work(100.0);
    CHECK(sampler::stop().find("again thread, ") != std::string::npos);

    // Left out (the simulated slow processor's spin): no sample is taken, so nothing is reported.
    sampler::start();
    sampler::note_thread("spin");
    sampler::leave_out(true);
    work(100.0);
    sampler::leave_out(false);
    CHECK(sampler::stop().empty());

    test_a_thread_without_a_name_is_reported_as_a_question_mark();
    test_two_threads_share_one_heading();

    return openrac::test::result();
}
