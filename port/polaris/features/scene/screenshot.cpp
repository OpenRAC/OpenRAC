// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// screenshot.h's PNG writing: stb_image_write encodes the frame, png_text adds the text chunks,
// and one background thread writes the queued shots in order.

#include "polaris/features/scene/screenshot.h"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <stb_image_write.h>
#include <thread>

#include "common/jpeg_text.h"
#include "common/log.h"

namespace openrac::scene {

namespace {

// One thread, so a run's shots are written one at a time, in order.
struct Writer {
    // Guards `jobs` and `closing`.
    std::mutex lock;
    // Wakes the writer when a job is queued or the process is closing.
    std::condition_variable wake;
    // The writes waiting their turn, oldest first. Guarded by `lock`.
    std::deque<std::function<void()>> jobs;
    // True once the writer is being destroyed. Guarded by `lock`.
    bool closing = false;
    // The writer's thread, started with the Writer.
    std::thread thread{[this] { run(); }};

    Writer() = default;
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    Writer(Writer&&) = delete;
    Writer& operator=(Writer&&) = delete;

    // Writes the jobs still queued, then stops and joins the thread (at exit, for the static
    // writer).
    ~Writer() {
        {
            const std::lock_guard held(lock);
            closing = true;
        }
        wake.notify_one();
        thread.join();
    }

    // Runs the jobs on the writer's thread until it is closing and the queue is empty.
    void run() {
        std::unique_lock held(lock);

        // Runs until the queue is empty and the writer is closing.
        for (;;) {
            wake.wait(held, [this] { return closing || !jobs.empty(); });

            // Woken with no job left means the writer is closing; the queued shots are all written.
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

// Collects the pieces of a file stb encodes, in order, on the calling thread.
void collect(void* into, void* data, int size) {
    auto& file = *static_cast<std::vector<std::uint8_t>*>(into);
    const auto* bytes = static_cast<const std::uint8_t*>(data);

    file.insert(file.end(), bytes, bytes + size);
}

// `rgba` encoded as `file`, in memory. Empty when stb could not encode it (out of memory).
std::vector<std::uint8_t> encode(
    ImageFile file, int width, int height, const std::vector<std::uint8_t>& rgba
) {
    constexpr int kChannels = 4;
    constexpr int kJpgQuality = 95;  // of 100: no blocks to see, a quarter of a PNG's size
    std::vector<std::uint8_t> out;
    int ok = 0;

    // Each file type has its own stb writer.
    switch (file) {
        case ImageFile::Png:
            ok = stbi_write_png_to_func(
                collect, &out, width, height, kChannels, rgba.data(), width * kChannels
            );
            break;
        case ImageFile::Jpg:
            ok = stbi_write_jpg_to_func(
                collect, &out, width, height, kChannels, rgba.data(), kJpgQuality
            );
            break;
        case ImageFile::Bmp:
            ok = stbi_write_bmp_to_func(collect, &out, width, height, kChannels, rgba.data());
            break;
        case ImageFile::Tga:
            ok = stbi_write_tga_to_func(collect, &out, width, height, kChannels, rgba.data());
            break;
    }

    // stb gave up part way: what it wrote is not a file.
    if (ok == 0) {
        out.clear();
    }

    return out;
}

// `bytes` to `path`. False when the file could not be written.
bool write_file(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);

    out.write(
        reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
    );
    out.close();

    return !out.fail();
}

// `text` as lines beside a picture whose file has no place for it: each keyword, then its text.
bool write_text_beside(const std::string& path, std::span<const png_text::Entry> text) {
    std::filesystem::path beside(reinterpret_cast<const char8_t*>(path.c_str()));
    std::ofstream out(beside.replace_extension(".txt"), std::ios::trunc);

    // Each entry under its keyword.
    for (const png_text::Entry& entry : text) {
        out << "[" << entry.keyword << "]\n" << entry.text << "\n";
    }

    out.close();

    return !out.fail();
}

}  // namespace

bool write_png(
    const std::string& path,
    int width,
    int height,
    const std::vector<std::uint8_t>& rgba,
    std::span<const png_text::Entry> text
) {
    return write_image(path, ImageFile::Png, width, height, rgba, text);
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
bool write_image(
    const std::string& path,
    ImageFile file,
    int width,
    int height,
    const std::vector<std::uint8_t>& rgba,
    std::span<const png_text::Entry> text
) {
    std::vector<std::uint8_t> bytes = encode(file, width, height, rgba);

    // Not encoded.
    if (bytes.empty()) {
        return false;
    }

    std::optional<std::vector<std::uint8_t>> with_text;

    // The text goes where the file type keeps text.
    if (text.empty()) {
        with_text = std::move(bytes);
    } else if (file == ImageFile::Png || file == ImageFile::Jpg) {
        with_text =
            file == ImageFile::Png ? png_text::add(bytes, text) : jpeg_text::add(bytes, text);

        // A keyword PNG does not allow: the picture is still worth keeping, without the text.
        if (!with_text) {
            log::warn("the text of {} was left out", path);
            with_text = std::move(bytes);
        }
    } else {
        // BMP and TGA have no text: it goes beside them.
        if (!write_text_beside(path, text)) {
            log::warn("the text of {} was left out", path);
        }

        with_text = std::move(bytes);
    }

    return write_file(path, *with_text);
}

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers
void write_png_later(
    const std::string& path,
    int width,
    int height,
    std::vector<std::uint8_t> rgba,
    const std::string& written,
    std::function<void(bool)> done,
    std::vector<png_text::Entry> text
) {
    write_image_later(
        path,
        ImageFile::Png,
        width,
        height,
        std::move(rgba),
        written,
        std::move(done),
        std::move(text)
    );
}

// NOLINTNEXTLINE(readability-function-size): public API with eight inputs, kept for its callers
void write_image_later(
    const std::string& path,
    ImageFile file,
    int width,
    int height,
    std::vector<std::uint8_t> rgba,
    const std::string& written,
    std::function<void(bool)> done,
    std::vector<png_text::Entry> text
) {
    // The one writer, made on the first shot and destroyed at exit, after the jobs still queued.
    static Writer writer;

    {
        const std::lock_guard held(writer.lock);
        writer.jobs.emplace_back(
            [=, rgba = std::move(rgba), done = std::move(done), text = std::move(text)] {
                const bool ok = write_image(path, file, width, height, rgba, text);

                // The caller's message on success, a warning naming the file when it could not be
                // written.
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
