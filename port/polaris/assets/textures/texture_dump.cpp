// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game's textures written to files, for the makers of texture packs.

#include <fstream>
#include <mutex>
#include <set>

#include "common/log.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pack_internal.h"

namespace openrac::renderer::texture_pack {

namespace {

namespace fs = std::filesystem;

// Returns whether any texel has nonzero alpha, including faint effects.
bool has_visible_texels(const Rgba8Image& image) {
    // RGBA8 stores alpha in the fourth byte of each pixel.
    constexpr std::size_t kPixelBytes = 4;
    constexpr std::size_t kAlphaByte = 3;

    // The alpha bytes alone determine whether the RGBA picture is empty.
    for (std::size_t byte = kAlphaByte; byte < image.pixels.size(); byte += kPixelBytes) {
        // Any nonzero alpha carries artwork that a pack maker may want to keep.
        if (image.pixels[byte] != 0) {
            return true;
        }
    }

    return false;
}

// Writes a new dump file of the texture into `folder`; the lock is held.
void write_dump(
    State& s,
    std::uint64_t hash,
    const Rgba8Image& image,
    const Origin& origin,
    const fs::path& folder
) {
    std::error_code e;

    fs::create_directories(s.dump / folder, e);
    const fs::path file = s.dump / folder / file_name(hash);

    // The picture the caller wants shown in the dump, when it is the image's size.
    const bool shown = origin.dumped != nullptr && origin.dumped->width == image.width
                       && origin.dumped->height == image.height;
    const Rgba8Image& picture = shown ? *origin.dumped : image;
    Rgba8Image opaque;

    // A texture drawn without its alpha is dumped with every texel opaque (0x80).
    if (origin.opaque) {
        opaque = picture;

        // The alpha byte is the fourth of each texel.
        for (std::size_t a = 3; a < opaque.pixels.size(); a += 4) {
            opaque.pixels[a] = 0x80;
        }
    }

    // A picture that could not be saved is logged and still counted as dumped.
    if (!s.io.save(file, origin.opaque ? opaque : picture)) {
        log::warn("texture {} could not be dumped", file_name(hash));
    }

    s.dumped.emplace(hash, file);
    s.written.insert(hash);
}

// Moves a dump file at `dumped` to Shared/; the lock is held.
void move_to_shared(const State& s, std::uint64_t hash, fs::path& dumped) {
    std::error_code e;

    fs::create_directories(s.dump / "Shared", e);
    const fs::path shared = s.dump / "Shared" / file_name(hash);

    fs::rename(dumped, shared, e);

    // A move that failed is logged and the file stays where it was.
    if (e) {
        log::warn("texture {} could not be moved to Shared: {}", file_name(hash), e.message());
        return;
    }

    dumped = shared;
}

}  // namespace

void dump(State& s, std::uint64_t hash, const Rgba8Image& image, const Origin& origin) {
    const fs::path folder = dump_folder(origin);
    const auto found = s.dumped.find(hash);

    // Only new exports need their pixels checked; existing files can still move between folders.
    if (found == s.dumped.end()) {
        // Changing RGB below empty alpha produces unique hashes without useful RGBA pictures.
        if (!origin.skip_empty_alpha || has_visible_texels(image)) {
            write_dump(s, hash, image, origin, folder);
        }

        return;
    }

    // A level's texture dumped under another planet is shared: it moves to Shared/.
    const fs::path where = found->second.parent_path().lexically_relative(s.dump);

    // Only a level texture already under another planet's folder moves; the rest stay.
    if (origin.interface || origin.level < 0 || where.empty() || *where.begin() != "Planets"
        || where == folder) {
        return;
    }

    move_to_shared(s, hash, found->second);
}

bool dumping() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    return !s.dump.empty();
}

void dump_animated(
    std::span<const std::uint64_t> order, std::span<const Rgba8Image* const> images
) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    // Nothing to write without a dump, a writer or a whole cycle, or written already.
    if (s.dump.empty() || s.io.save == nullptr || order.empty() || images.size() != order.size()
        || !s.grouped.insert(order.front()).second) {
        return;
    }

    std::error_code e;
    const fs::path folder = s.dump / dump_folder({.cycle = order.front()});

    fs::create_directories(folder, e);
    std::ofstream list(folder / "order.txt");

    list << "# The frames of one texture the game cycles, in the order it shows them.\n";
    std::set<std::uint64_t> written;

    // List every frame of the cycle in order, and save each picture once.
    for (std::size_t i = 0; i < order.size(); ++i) {
        list << file_name(order[i]) << '\n';

        // A frame shown twice in a cycle (a pingpong's middle ones) is written once; one no longer
        // in memory is still listed, its picture in the dump's other folders.
        if (images[i] != nullptr && written.insert(order[i]).second
            && !s.io.save(folder / file_name(order[i]), *images[i])) {
            log::warn("texture {} could not be dumped", file_name(order[i]));
        }
    }

    log::info(
        "textures: {} cycles through {} frames; written to {}",
        file_name(order.front()),
        written.size(),
        folder.string()
    );
}

void dump_picture(const Rgba8Image& image, const Origin& origin) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    // The picture is dumped only with a dump folder, a saver and texels.
    if (!s.dump.empty() && s.io.save != nullptr && !image.pixels.empty()) {
        dump(s, image_hash(image), image, origin);
    }
}

void undump(std::span<const std::uint64_t> hashes) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    // Remove from the dump each file this run wrote for these hashes.
    for (const std::uint64_t hash : hashes) {
        const auto found = s.dumped.find(hash);

        // A file this run did not write, or one not in the dump, is left alone.
        if (s.written.erase(hash) == 0 || found == s.dumped.end()) {
            continue;
        }

        std::error_code e;

        fs::remove(found->second, e);
        s.dumped.erase(found);
    }
}

}  // namespace openrac::renderer::texture_pack
