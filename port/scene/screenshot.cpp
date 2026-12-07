// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "scene/screenshot.h"

#include <condition_variable>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <stb_image_write.h>
#include <thread>

#include "common/log.h"

namespace openrac::scene {

namespace {

// One thread, so a run's shots are written one at a time, in order.
struct Writer {
    std::mutex lock;
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    bool closing = false;
    std::thread thread{[this] { run(); }};

    ~Writer() {
        {
            const std::lock_guard held(lock);
            closing = true;
        }
        wake.notify_one();
        thread.join();
    }

    void run() {
        std::unique_lock held(lock);

        for (;;) {
            wake.wait(held, [this] { return closing || !jobs.empty(); });

            if (jobs.empty()) {
                return;
            }

            const std::function<void()> job = std::move(jobs.front());
            jobs.pop_front();
            held.unlock();
            job();
            held.lock();
        }
    }
};

}  // namespace

bool write_png(
    const std::string& path,
    int width,
    int height,
    const std::vector<std::uint8_t>& rgba,
    std::span<const png_text::Entry> text
) {
    // No text: stb writes the file itself.
    if (text.empty()) {
        return stbi_write_png(path.c_str(), width, height, 4, rgba.data(), width * 4) != 0;
    }

    // With text: the PNG is made in memory first, so its chunks can go in before it is written.
    std::vector<std::uint8_t> png;

    // stb calls this on this thread with each piece of the file, in order.
    const auto collect = [](void* into, void* data, int size) {
        auto& file = *static_cast<std::vector<std::uint8_t>*>(into);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        file.insert(file.end(), bytes, bytes + size);
    };

    // stb could not encode it (out of memory).
    if (stbi_write_png_to_func(collect, &png, width, height, 4, rgba.data(), width * 4) == 0) {
        return false;
    }

    std::optional<std::vector<std::uint8_t>> with_text = png_text::add(png, text);

    // A keyword PNG does not allow: the picture is still worth keeping, without the text.
    if (!with_text) {
        log::warn("the text of {} was left out", path);
        with_text = std::move(png);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);

    out.write(
        reinterpret_cast<const char*>(with_text->data()),
        static_cast<std::streamsize>(with_text->size())
    );
    out.close();

    return !out.fail();
}

void write_png_later(
    std::string path,
    int width,
    int height,
    std::vector<std::uint8_t> rgba,
    std::string written,
    std::function<void(bool)> done,
    std::vector<png_text::Entry> text
) {
    static Writer writer;

    {
        const std::lock_guard held(writer.lock);
        writer.jobs.emplace_back(
            [=, rgba = std::move(rgba), done = std::move(done), text = std::move(text)] {
                const bool ok = write_png(path, width, height, rgba, text);

                if (ok) {
                    log::info("{}", written);
                } else {
                    log::warn("cannot write {}", path);
                }

                // Someone waits to hear how it went.
                if (done) {
                    done(ok);
                }
            }
        );
    }
    writer.wake.notify_one();
}

}  // namespace openrac::scene
