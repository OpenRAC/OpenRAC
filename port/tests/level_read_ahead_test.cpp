// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level's read-ahead threads: every picture is the one a plain read gives, each is handed out
// once, and what cannot be read, or was never listed, is left to the caller.
#include <cgltf.h>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "polaris/features/scene/level_read_ahead.h"
#include "tests/check.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include <stb_image_write.h>

namespace {
using namespace openrac;
namespace fs = std::filesystem;

constexpr int kModels = 60;

// The path of picture `index` in `folder`, as the level load names it.
std::string picture_path(const fs::path& folder, int index) {
    return (folder / "textures" / std::format("tex_{:04}.png", index))
        .lexically_normal()
        .generic_string();
}

// The path of model `index` in `folder`.
std::string model_path(const fs::path& folder, int index) {
    return (folder / "ties" / std::format("tie_{}.gltf", index))
        .lexically_normal()
        .generic_string();
}

// The models of the test's folder and one damaged file, in the order of a load.
std::vector<std::string> model_paths(const fs::path& folder) {
    std::vector<std::string> paths;

    for (int index = 0; index < kModels; ++index) {
        paths.push_back(model_path(folder, index));
    }

    paths.push_back((folder / "ties" / "damaged.gltf").generic_string());

    return paths;
}

// A folder of models, each with a picture of its own and one it shares with the next.
fs::path level_folder() {
    const auto folder = fs::temp_directory_path() / "openrac_level_read_ahead";

    fs::remove_all(folder);
    fs::create_directories(folder / "textures");
    fs::create_directories(folder / "ties");

    // Each picture's bytes start at its number.
    for (int index = 0; index <= kModels; ++index) {
        std::vector<unsigned char> texels(16 * 16 * 4);

        for (std::size_t at = 0; at < texels.size(); ++at) {
            texels[at] = static_cast<unsigned char>(index + static_cast<int>(at));
        }

        CHECK(stbi_write_png(picture_path(folder, index).c_str(), 16, 16, 4, texels.data(), 64));
    }

    for (int index = 0; index < kModels; ++index) {
        std::ofstream(model_path(folder, index)) << std::format(
            R"({{"asset":{{"version":"2.0"}},"images":[{{"uri":"../textures/tex_{:04}.png"}},)"
            R"({{"uri":"../textures/tex_{:04}.png"}}]}})",
            index,
            index + 1
        );
    }

    std::ofstream(folder / "ties" / "damaged.gltf") << "no model";

    return folder;
}

// The path a level without mods reads `path` from.
std::string plain_path(const std::string& path) {
    return fs::path(path).lexically_normal().generic_string();
}

// Checks what `ahead` gives for picture `index` against a plain read; the second time nobody has
// it.
void check_picture(scene::LevelReadAhead& ahead, const fs::path& folder, int index) {
    const std::string path = picture_path(folder, index);
    const auto taken = ahead.take_picture(path);
    std::string error;
    const auto plain = scene::read_picture(path, error);

    CHECK(plain.has_value());
    // Null is allowed: no thread had come to it, so the load reads it itself.
    CHECK(!taken || taken->pixels == plain->pixels);
    CHECK(!ahead.take_picture(path));
}

// Takes the models and their pictures in the load's order, or `backwards`.
void test_level(const fs::path& folder, bool backwards) {
    scene::LevelReadAhead ahead(model_paths(folder), plain_path);

    for (int n = 0; n < kModels; ++n) {
        const int index = backwards ? kModels - 1 - n : n;
        const auto model = ahead.take_gltf(model_path(folder, index));

        CHECK(!model || model->images_count == 2);
        CHECK(!ahead.take_gltf(model_path(folder, index)));
        check_picture(ahead, folder, index);
    }

    // What cannot be read is left to the caller, who says why.
    CHECK(!ahead.take_gltf((folder / "ties" / "damaged.gltf").generic_string()));
    CHECK(!ahead.take_picture((folder / "textures" / "none.png").generic_string()));
}

// A picture a mod replaces is read from the mod's folder, and the level's own is not read.
void test_replaced_picture(const fs::path& folder) {
    const std::string own = picture_path(folder, 0);
    const std::string other = picture_path(folder / "mod", 0);

    fs::create_directories(folder / "mod" / "textures");
    fs::copy_file(picture_path(folder, kModels), other);

    const auto resolve = [&](const std::string& path) {
        const std::string plain = plain_path(path);

        return plain == own ? other : plain;
    };
    // Without a second thread nothing is read ahead.
    bool read = std::thread::hardware_concurrency() < 2;

    // A busy machine may start the workers late, so a try that came too early is made again.
    for (int tries = 0; !read && tries < 200; ++tries) {
        scene::LevelReadAhead ahead({model_path(folder, 0)}, resolve);

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(!ahead.take_picture(own));
        read = ahead.take_picture(other).has_value();
    }

    CHECK(read);
}

}  // namespace

// Runs every check on one folder; the last objects end with nothing taken and nothing to read.
int main() {
    const fs::path folder = level_folder();

    test_level(folder, false);
    test_level(folder, true);
    test_replaced_picture(folder);
    {
        const scene::LevelReadAhead unused(model_paths(folder), plain_path);
    }
    {
        const scene::LevelReadAhead empty({}, plain_path);
    }
    fs::remove_all(folder);

    return test::result();
}
