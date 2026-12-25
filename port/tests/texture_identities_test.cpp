// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level pictures' identity cache: the same identities as materials::texture_identity, kept
// between runs, and a damaged file read as an empty cache.
#include <filesystem>
#include <fstream>
#include <string>

#include "materials/catalog.h"
#include "polaris/features/scene/texture_identities.h"
#include "tests/check.h"

namespace {
using namespace openrac;

// A picture of `width` x `height` texels whose bytes start at `seed`.
renderer::Rgba8Image picture(int width, int height, std::uint8_t seed) {
    renderer::Rgba8Image image(width, height);

    // Every byte differs from its neighbour, so two seeds give two pictures.
    for (std::size_t at = 0; at < image.pixels.size(); ++at) {
        image.pixels[at] = static_cast<std::uint8_t>(seed + at);
    }

    return image;
}

// A fresh folder for one test's cache file.
std::filesystem::path scratch(const std::string& name) {
    const auto folder =
        std::filesystem::temp_directory_path() / ("openrac_texture_identities_" + name);

    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);

    return folder / "cache.txt";
}

// The cache gives what materials::texture_identity gives, for new and for cached pictures.
void test_same_identity() {
    const auto file = scratch("same");
    const auto first = picture(8, 4, 1);
    const auto second = picture(4, 8, 1);
    const auto expected = materials::texture_identity(first.width, first.height, first.pixels);

    {
        scene::TextureIdentities cache(file, 0.0);

        CHECK(cache.identity(first) == expected);
        CHECK(cache.identity(second) != expected);  // Same bytes, other size: another picture.
        CHECK(cache.misses() == 2);
        CHECK(cache.save());
    }

    scene::TextureIdentities again(file);

    CHECK(again.identity(first) == expected);
    CHECK(
        again.identity(second)
        == materials::texture_identity(second.width, second.height, second.pixels)
    );
    CHECK(again.hits() == 2);
    CHECK(again.misses() == 0);
}

// A changed picture is hashed again, never given the old identity.
void test_changed_picture() {
    const auto file = scratch("changed");

    {
        scene::TextureIdentities cache(file, 0.0);

        static_cast<void>(cache.identity(picture(4, 4, 1)));
        CHECK(cache.save());
    }

    scene::TextureIdentities again(file);
    const auto changed = picture(4, 4, 2);

    CHECK(
        again.identity(changed)
        == materials::texture_identity(changed.width, changed.height, changed.pixels)
    );
    CHECK(again.misses() == 1);
}

// A save keeps the pictures this load asked for and drops the others.
void test_unused_dropped() {
    const auto file = scratch("unused");

    {
        scene::TextureIdentities cache(file, 0.0);

        static_cast<void>(cache.identity(picture(4, 4, 1)));
        static_cast<void>(cache.identity(picture(4, 4, 2)));
        CHECK(cache.save());
    }

    {
        scene::TextureIdentities cache(file, 0.0);

        static_cast<void>(cache.identity(picture(4, 4, 2)));
        static_cast<void>(cache.identity(picture(4, 4, 3)));
        CHECK(cache.save());
    }

    scene::TextureIdentities again(file);

    static_cast<void>(again.identity(picture(4, 4, 2)));
    static_cast<void>(again.identity(picture(4, 4, 3)));
    CHECK(again.hits() == 2);
    static_cast<void>(again.identity(picture(4, 4, 1)));
    CHECK(again.misses() == 1);
}

// A damaged or foreign file is not trusted; a malformed image has no identity.
void test_damaged_file() {
    const auto file = scratch("damaged");

    {
        std::ofstream output(file);

        output << "openrac texture identities 1\n";
        output << "00000000000000000000000000000000 not-a-sha\n";
    }

    scene::TextureIdentities cache(file);
    const auto image = picture(2, 2, 3);

    CHECK(
        cache.identity(image)
        == materials::texture_identity(image.width, image.height, image.pixels)
    );
    CHECK(cache.hits() == 0);
    CHECK(cache.identity(renderer::Rgba8Image{}).empty());
}

// Nothing new, or hashing cheaper than a write, means no write.
void test_unchanged_not_written() {
    const auto file = scratch("unchanged");
    scene::TextureIdentities cache(file, 0.0);

    CHECK(cache.save());
    CHECK(!std::filesystem::exists(file));

    scene::TextureIdentities cheap(file);

    static_cast<void>(cheap.identity(picture(2, 2, 4)));
    CHECK(cheap.save());
    CHECK(!std::filesystem::exists(file));  // A 2x2 picture hashes far below the threshold.
}

}  // namespace

// No disc, level or GPU takes part: pictures are made here and the cache lives in a temp folder.
int main() {
    test_same_identity();
    test_changed_picture();
    test_unused_dropped();
    test_damaged_file();
    test_unchanged_not_written();

    return openrac::test::result();
}
