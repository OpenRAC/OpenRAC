// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for polaris/features/scene/, written before the refactor that splits its long functions
// into named steps: the level loader's atmosphere and directional light files (read_atmosphere,
// read_directional_light), its materials and pictures (material_index, image_index, load_model, the
// own texture pack and the PCSX2 pack through read_pack_pictures_ahead and pcsx2_picture), its
// format errors, its classes, placements, mod streams and emission edits, a skinned model and its
// preview clip (load_preview_animation), the camera walls of a collision file (load_camera_walls),
// the winding repair (repair_mesh_winding), a moby's shadow proxies and Ratchet & Clank's shadow
// slab (moby_shadows, moby_shadow_state, through evaluate_moby), the studio's preview mesh
// (preview_mesh), the screenshot writer (write_png_later) and the vendor display adjustments
// (vendor_preview.h). The expected values were copied from a run of the code as it is today: they
// say what the code does, not what it should do. A value marked "pinned as found" looks wrong and
// is kept so a refactor that changes it is noticed. Floats are printed rounded to 1e-4, so the pins
// hold on Linux and Windows whatever libm gives.
//
// No GPU is needed. The test writes its levels into a folder of its own under the temp folder.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <span>
#include <stb_image_write.h>
#include <string>
#include <string_view>
#include <vector>

#define XXH_INLINE_ALL  // NOLINT(readability-identifier-naming): xxHash's own switch
#include <xxhash.h>

#include "common/png_text.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/core/settings/atmosphere_settings.h"
#include "polaris/features/scene/camera_walls.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/mesh_winding.h"
#include "polaris/features/scene/moby_pose.h"
#include "polaris/features/scene/moby_shadow.h"
#include "polaris/features/scene/object_preview.h"
#include "polaris/features/scene/screenshot.h"
#include "polaris/features/scene/vendor_preview.h"
#include "tests/check.h"

namespace {

namespace fs = std::filesystem;
namespace scene = openrac::scene;
namespace renderer = openrac::renderer;

// FNV-1a's 64-bit offset basis and prime, which the hashes of the pins use.
constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;

// Returns the FNV-1a hash of a string's bytes as 16 hex digits.
std::string text_hash(std::string_view text) {
    std::uint64_t hash = kFnvOffset;

    // One byte at a time.
    for (const char byte : text) {
        hash = (hash ^ static_cast<std::uint8_t>(byte)) * kFnvPrime;
    }

    return std::format("{:016x}", hash);
}

// Compares a pin's text with the text the code gave today.
void pin(const char* name, const std::string& got, std::string_view expected) {
    // A mismatch is a failure, with the text the code gave.
    if (got != expected) {
        std::fprintf(stderr, "pin %s differs\n", name);
        std::printf("@@PIN %s\n%s@@END\n", name, got.c_str());
        ++openrac::test::failures();
    }
}

// A float rounded to 1e-4, with no negative zero.
std::string num(float value) {
    std::string text = std::format("{:.4f}", value);

    // -0.0000 and 0.0000 are the same value.
    if (text == "-0.0000") {
        text = "0.0000";
    }

    return text;
}

// `count` floats rounded, separated by spaces.
std::string nums(const float* values, std::size_t count) {
    std::string text;

    // Each value.
    for (std::size_t i = 0; i < count; ++i) {
        text += (i == 0 ? "" : " ") + num(values[i]);
    }

    return text;
}

// A folder of the test's own, emptied.
fs::path fresh_folder(std::string_view name) {
    const fs::path folder = fs::temp_directory_path() / std::format("openrac_scene_pin_{}", name);

    fs::remove_all(folder);
    fs::create_directories(folder);

    return folder;
}

// Writes `text` to `path`, making its folder.
void write_text(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// `text` with every `from` replaced by `to`.
std::string replaced(std::string text, std::string_view from, std::string_view to) {
    // Each place, left to right.
    for (std::size_t at = text.find(from); at != std::string::npos;
         at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }

    // Error messages use native path separators.
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

// A width x height PNG of one colour.
void write_png(const fs::path& path, int width, int height, std::array<std::uint8_t, 4> colour) {
    fs::create_directories(path.parent_path());
    std::vector<std::uint8_t> pixels;

    // Every texel the same.
    for (int i = 0; i < width * height; ++i) {
        pixels.insert(pixels.end(), colour.begin(), colour.end());
    }

    stbi_write_png(path.string().c_str(), width, height, 4, pixels.data(), width * 4);
}

// A glTF file's accessors in one binary buffer beside it.
class Gltf {
public:
    // Adds an accessor of `values` as `count` elements of `type`; returns its index.
    int floats(std::span<const float> values, int count, const char* type) {
        const int view = add_view(values.data(), values.size_bytes());

        m_accessors += std::format(
            R"({}{{"bufferView":{},"componentType":5126,"count":{},"type":"{}"}})",
            m_accessor_count == 0 ? "" : ",",
            view,
            count,
            type
        );

        return m_accessor_count++;
    }

    // Adds an accessor of 32-bit indices; returns its index.
    int indices(std::span<const std::uint32_t> values) {
        const int view = add_view(values.data(), values.size_bytes());

        m_accessors += std::format(
            R"({}{{"bufferView":{},"componentType":5125,"count":{},"type":"SCALAR"}})",
            m_accessor_count == 0 ? "" : ",",
            view,
            values.size()
        );

        return m_accessor_count++;
    }

    // Adds an accessor of 16-bit unsigned `values` as `count` elements of `type`; returns its
    // index.
    int shorts(std::span<const std::uint16_t> values, int count, const char* type) {
        const int view = add_view(values.data(), values.size_bytes());

        m_accessors += std::format(
            R"({}{{"bufferView":{},"componentType":5123,"count":{},"type":"{}"}})",
            m_accessor_count == 0 ? "" : ",",
            view,
            count,
            type
        );

        return m_accessor_count++;
    }

    // Writes the file: `body` (its nodes, meshes, materials and so on) and the buffer.
    void write(const fs::path& path, const std::string& body) const {
        const std::string bin = path.filename().string() + ".bin";

        fs::create_directories(path.parent_path());
        std::ofstream(path.parent_path() / bin, std::ios::binary)
            .write(
                reinterpret_cast<const char*>(m_buffer.data()),
                static_cast<std::streamsize>(m_buffer.size())
            );
        write_text(
            path,
            std::format(
                R"({{"asset":{{"version":"2.0"}},"extensionsUsed":["KHR_materials_emissive_strength"],{},)"
                R"("buffers":[{{"byteLength":{},"uri":"{}"}}],"bufferViews":[{}],"accessors":[{}]}})",
                body,
                m_buffer.size(),
                bin,
                m_views,
                m_accessors
            )
        );
    }

private:
    // Appends `bytes` from `data` to the buffer as a new view; returns its index.
    int add_view(const void* data, std::size_t bytes) {
        const auto* first = static_cast<const std::uint8_t*>(data);

        m_views += std::format(
            R"({}{{"buffer":0,"byteOffset":{},"byteLength":{}}})",
            m_view_count == 0 ? "" : ",",
            m_buffer.size(),
            bytes
        );
        m_buffer.insert(m_buffer.end(), first, first + bytes);

        return m_view_count++;
    }

    // The binary buffer's bytes.
    std::vector<std::uint8_t> m_buffer;
    // The views' JSON, comma separated.
    std::string m_views;
    // The accessors' JSON, comma separated.
    std::string m_accessors;
    // The views made so far.
    int m_view_count = 0;
    // The accessors made so far.
    int m_accessor_count = 0;
};

// A unit square's accessors in `gltf`: position, normal, uv, colour and indices (0 to 4).
void add_square(Gltf& gltf, std::span<const float> colours) {
    const std::array<float, 12> positions{0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
    const std::array<float, 12> normals{0, 0, 1, 0, 0, 1, 0, 0.6f, 0.8f, 0, 0, 1};
    const std::array<float, 8> uvs{0, 1, 1, 1, 0, 0, 1, 0};
    const std::array<std::uint32_t, 6> indices{0, 1, 2, 1, 3, 2};

    gltf.floats(positions, 4, "VEC3");
    gltf.floats(normals, 4, "VEC3");
    gltf.floats(uvs, 4, "VEC2");
    gltf.floats(colours, 4, "VEC4");
    gltf.indices(indices);
}

// Opaque white for each of the square's four vertices.
constexpr std::array<float, 16> kWhite{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

// A level's manifest and empty placements, its terrain the file `terrain`.
void write_manifest(const fs::path& dir, int format, std::string_view terrain) {
    write_text(
        dir / "manifest.json",
        std::format(
            R"({{"format": {}, "game": "rac1", "version": "pal", "level": 3, "terrain": "{}",)"
            R"( "classes": {{"tie": {{}}, "shrub": {{}}, "moby": {{}}}}, "placements": "placements.json"}})",
            format,
            terrain
        )
    );
    write_text(dir / "placements.json", R"({"format": 4, "ties": [], "shrubs": [], "mobys": []})");
}

// A level of one plain square.
void write_plain_level(const fs::path& dir) {
    Gltf gltf;

    add_square(gltf, kWhite);
    gltf.write(
        dir / "terrain.gltf",
        R"("nodes":[{"name":"Terrain_0","mesh":0}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":4}]}])"
    );
    write_manifest(dir, 4, "terrain.gltf");
}

// ---- read_atmosphere and read_directional_light ----

// The atmosphere a level loaded with, as text.
std::string atmosphere_text(const scene::LevelData& level) {
    // No profile.
    if (level.atmosphere == nullptr) {
        return "none";
    }

    const renderer::AtmosphereSettings& a = *level.atmosphere;

    return std::format(
        "quality {} enabled {} skybox {} haze {} distance {} depth {} density {} base {} "
        "falloff {} sun {} jitter {} anisotropy {}",
        a.quality ? static_cast<int>(*a.quality) : -1,
        a.enabled,
        a.skybox_colour,
        num(a.haze),
        num(a.distance),
        num(a.depth_falloff),
        num(a.height_density),
        num(a.base_height),
        num(a.height_falloff),
        num(a.sun_strength),
        num(a.jitter_size),
        num(a.anisotropy)
    );
}

// The directional light defaults a level loaded with, as text.
std::string lights_text(const scene::LevelData& level) {
    std::string text = std::format("fill_light {}", level.fill_light);

    if (const auto& cascades = level.directional_shadow_cascades) {
        text += std::format(" cascades {}+{}", cascades->main, cascades->fill);
    }

    // Main, then fill.
    for (const auto& light : level.directional_lights) {
        text += std::format(
            " | colour {} direction {} shadow {} intensity {}",
            light.colour ? nums(light.colour->data(), 3) : "-",
            light.direction ? nums(light.direction->data(), 3) : "-",
            light.shadow_distance ? num(*light.shadow_distance) : "-",
            num(light.intensity)
        );
    }

    return text;
}

// The text the "atmosphere and lights" pin expects.
constexpr std::string_view kAtmosphereAndLightsPin =
    "true quality 2 enabled true skybox true haze 2.0000 distance 500.0000 depth 1.0000 "
    "density 0.5000 base -10.0000 falloff 0.2000 sun 0.3000 jitter 0.5000 anisotropy -0.8000\n"
    "true quality -1 enabled true skybox false haze 1.0000 distance 750.0000 depth 0.0000 "
    "density 0.0000 base 0.0000 falloff 0.1000 sun 0.1500 jitter 1.0000 anisotropy 0.3000\n"
    "true quality 0 enabled true skybox false haze 0.0000 distance 10.0000 depth 0.0000 "
    "density 0.0000 base 0.0000 falloff 0.1000 sun 0.1500 jitter 1.0000 anisotropy 0.8000\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "true none\n"
    "mod true quality -1 enabled true skybox false haze 3.0000 distance 750.0000 depth 0.0000 "
    "density 0.0000 base 0.0000 falloff 0.1000 sun 0.1500 jitter 1.0000 anisotropy 0.3000\n"
    "true fill_light true cascades 4+0 | colour 1.0000 0.5000 0.0000 direction 0.4472 0.0000 "
    "-0.8944 shadow 64.0000 intensity 2.0000 | colour - direction - shadow - intensity 1.0000\n"
    "true fill_light false | colour - direction - shadow - intensity 1.0000 | colour 0.0000 "
    "0.0000 1.0000 direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow 16.0000 intensity 64.0000 | colour - "
    "direction - shadow 1024.0000 intensity 0.0000\n"
    "true fill_light false | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light false | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light false | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 3.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction -0.5774 -0.5774 -0.5774 shadow - intensity "
    "1.0000 | colour - direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light true | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light false | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n"
    "true fill_light false | colour - direction - shadow - intensity 1.0000 | colour - "
    "direction - shadow - intensity 1.0000\n";

// An atmosphere file that sets every value.
constexpr const char* kFullAtmosphere =
    R"({"version":1,"quality":"high","skybox_colour":true,"haze":2,"distance":500,)"
    R"("depth_falloff":1,"height_density":0.5,"base_height":-10,"height_falloff":0.2,)"
    R"("sun_strength":0.3,"jitter_size":0.5,"anisotropy":-0.8})";

// A lighting file with every main-light value and an authored cascade allocation.
constexpr const char* kFullMainLight =
    R"({"version":1,"fill_light":true,"main":{"colour":[1,0.5,0],"direction":[0.5,0,-1],)"
    R"("intensity":2,"shadow_distance":64},"shadow_cascades":{"main":4,"fill":0}})";

// A lighting file with the main light's and the fill's limits.
constexpr const char* kBothLightLimits =
    R"({"version":1,"fill_light":true,"main":{"intensity":64,"shadow_distance":16},)"
    R"("fill":{"intensity":0,"shadow_distance":1024}})";

// Returns the atmosphere of the level in `dir` read with each atmosphere file, then none, then
// with a mod's (in `mod`) in place of the level's, as text.
std::string atmosphere_texts(const fs::path& dir, const fs::path& mod) {
    std::string text;

    // Each atmosphere file, then none.
    for (const char* file : {
             kFullAtmosphere,
             R"({"version":1})",
             R"({"version":1,"quality":"off","haze":0,"distance":10,"anisotropy":0.8})",
             R"({"version":2,"haze":2})",
             R"({"version":1,"quality":"ultra"})",
             R"({"version":1,"quality":3})",
             R"({"version":1,"skybox_colour":1})",
             R"({"version":1,"haze":4.5})",
             R"({"version":1,"distance":"100"})",
             R"({"version":1,"anisotropy":-0.9})",
             R"({"version":1,"base_height":100001})",
             R"({"version":1, broken)",
             "",
         }) {
        std::string error;
        scene::LevelData level;

        // An empty text: the file is removed.
        if (*file == 0) {
            fs::remove(dir / "atmosphere.json");
        } else {
            write_text(dir / "atmosphere.json", file);
        }

        const bool loaded = scene::load_level(dir, level, error);

        text += std::format("{} {}\n", loaded, atmosphere_text(level));
    }

    // A mod's profile in place of the level's.
    {
        std::string error;
        scene::LevelData level;

        write_text(dir / "atmosphere.json", R"({"version":1,"haze":1.5})");
        write_text(mod / "atmosphere.json", R"({"version":1,"haze":3})");
        const bool loaded = scene::load_level(dir, level, error, {.mod_roots = {mod}});

        text += std::format("mod {} {}\n", loaded, atmosphere_text(level));
        fs::remove(dir / "atmosphere.json");
    }

    return text;
}

// Returns the directional lights of the level in `dir` read with each lighting file, then none,
// as text.
std::string lights_texts(const fs::path& dir) {
    std::string text;

    // Each lighting file, then none.
    for (const char* file : {
             kFullMainLight,
             R"({"version":1,"fill_light":false,"main":null,"fill":{"colour":[0,0,1]},)"
             R"("shadow_cascades":{"main":4,"fill":1}})",
             kBothLightLimits,
             R"({"version":1})",
             R"({"version":2,"fill_light":true})",
             R"({"version":1,"fill_light":1})",
             R"({"version":1,"fill_light":true,"main":{"colour":[-0.1,0,0]},"fill":{"intensity":3}})",
             R"({"version":1,"fill_light":true,"main":{"colour":[1,1]}})",
             R"({"version":1,"fill_light":true,"main":{"colour":[1,1,1.5]}})",
             R"({"version":1,"fill_light":true,"main":{"direction":[0,0,0]}})",
             R"({"version":1,"fill_light":true,"main":{"direction":[0,0,0.00005]}})",
             R"({"version":1,"fill_light":true,"main":{"direction":[-2,0,0]}})",
             R"({"version":1,"fill_light":true,"main":{"direction":[-1,-1,-1]}})",
             R"({"version":1,"fill_light":true,"main":{"intensity":65}})",
             R"({"version":1,"fill_light":true,"main":{"intensity":-1}})",
             R"({"version":1,"fill_light":true,"main":{"intensity":"2"}})",
             R"({"version":1,"fill_light":true,"main":{"shadow_distance":8}})",
             R"({"version":1,"fill_light":true,"main":{"shadow_distance":2000}})",
             R"({"version":1,"fill_light":true,"main":3,"fill":[1]})",
             R"({"version":1, broken)",
             "",
         }) {
        std::string error;
        scene::LevelData level;

        // An empty text: the file is removed.
        if (*file == 0) {
            fs::remove(dir / "directional-lighting.json");
        } else {
            write_text(dir / "directional-lighting.json", file);
        }

        const bool loaded = scene::load_level(dir, level, error);

        text += std::format("{} {}\n", loaded, lights_text(level));
    }

    return text;
}

// Pins the atmosphere and directional light files as read, a mod's profile in place of the
// level's, and none.
void test_atmosphere_and_lights() {
    const fs::path dir = fresh_folder("lights");
    const fs::path mod = fresh_folder("lights_mod");
    std::string text;

    write_plain_level(dir);
    text += atmosphere_texts(dir, mod);
    text += lights_texts(dir);
    fs::remove_all(dir);
    fs::remove_all(mod);
    pin("atmosphere and lights", text, kAtmosphereAndLightsPin);
}

// ---- The loader's materials, pictures and format errors ----

// Returns each model of `level` and its primitives, as text.
std::string models_text(const scene::LevelData& level) {
    std::string text;

    // Each model and its primitives.
    for (const scene::Model& model : level.models) {
        text += std::format(
            "model {} min {} max {} joints {}\n",
            model.name,
            nums(model.min.data(), 3),
            nums(model.max.data(), 3),
            model.joints
        );

        // Each primitive.
        for (const scene::Primitive& p : model.primitives) {
            text += std::format(
                "  prim first {} count {} material {} shell {} fragment {} chunk {} occlusion {}\n",
                p.first_index,
                p.index_count,
                p.material,
                p.shell,
                p.terrain_fragment,
                p.terrain_chunk,
                p.occlusion
            );
        }
    }

    return text;
}

// Returns each material of `level`, as text.
std::string materials_text(const scene::LevelData& level) {
    std::string text;

    // Each material.
    for (std::size_t i = 0; i < level.materials.size(); ++i) {
        const scene::Material& m = level.materials[i];

        text += std::format(
            "material {} '{}' image {} emission_image {} metal {} cutout {} blend {} clamp {} {} "
            "colour {} emission {} authored {} slot {}\n",
            i,
            m.name,
            m.image,
            m.emission_image,
            m.metal,
            m.cutout,
            m.blend,
            m.clamp_s,
            m.clamp_t,
            nums(m.colour.data(), 4),
            nums(m.emission.data(), 3),
            m.authored_emission,
            m.source_slot ? *m.source_slot : -99
        );
    }

    return text;
}

// Returns each picture of `level`, as text; paths relative to `dir`.
std::string pictures_text(const scene::LevelData& level, const fs::path& dir) {
    std::string text;

    // Each picture.
    for (std::size_t i = 0; i < level.images.size(); ++i) {
        const auto& image = level.images[i];
        const auto& picture = level.image_pictures[i];
        const auto& pixels = image.pixels;

        text += std::format(
            "image {} {} {}x{} texels {} translucent {} identity {} animation {} blocks {} "
            "picture {}\n",
            i,
            fs::path(level.image_paths[i]).lexically_relative(dir).generic_string(),
            image.width,
            image.height,
            text_hash(
                std::string_view(reinterpret_cast<const char*>(pixels.data()), pixels.size())
            ),
            static_cast<bool>(level.translucent_images[i]),
            level.image_identities[i].empty() ? "-" : text_hash(level.image_identities[i]),
            level.image_animations[i] != nullptr,
            level.image_blocks[i] != nullptr,
            picture.image != nullptr
                ? std::format("{}x{}", picture.image->width, picture.image->height)
                : "-"
        );
    }

    return text;
}

// Returns the hash of every vertex of `level`, rounded, and its indices, as text.
std::string geometry_text(const scene::LevelData& level) {
    std::string vertices;

    // Every vertex, rounded.
    for (const scene::Vertex& v : level.vertices) {
        vertices += std::format(
            "{} {} {} {} {}|",
            nums(v.position, 3),
            nums(v.normal, 3),
            nums(v.uv, 2),
            nums(v.colour, 4),
            num(v.light_slot)
        );
    }

    std::string indices;

    // Every index.
    for (const std::uint32_t index : level.indices) {
        indices += std::format("{} ", index);
    }

    return std::format("vertices {} indices {}\n", text_hash(vertices), indices);
}

// A loaded level's models, materials and pictures, as text; paths relative to `dir`.
std::string level_text(const scene::LevelData& level, const fs::path& dir) {
    std::string text = std::format(
        "models {} vertices {} indices {} materials {} images {} missing {} overridden {} {}\n",
        level.models.size(),
        level.vertices.size(),
        level.indices.size(),
        level.materials.size(),
        level.images.size(),
        level.missing_images,
        level.overridden_models,
        level.overridden_images
    );

    text += models_text(level);
    text += materials_text(level);
    text += pictures_text(level, dir);
    text += geometry_text(level);

    return text;
}

// The level of materials test_level_materials loads: a terrain of eleven nodes, one material each.
void write_material_level(const fs::path& dir) {
    Gltf gltf;

    const std::array<float, 16> colours{
        1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0.5f, 0.25f, 0.25f, 0.25f, 1
    };

    add_square(gltf, colours);
    gltf.write(
        dir / "terrain.gltf",
        R"("images":[{"uri":"textures/opaque.png"},{"uri":"textures/glass.png"},)"
        R"({"uri":"textures/missing.png"},{"uri":"textures/glow.png"}],)"
        R"("samplers":[{"wrapS":33071,"wrapT":33071},{"wrapS":33071,"wrapT":10497}],)"
        R"("textures":[{"source":0,"sampler":0},{"source":1},{"source":2},{"source":3,"sampler":1}],)"
        R"("materials":[)"
        R"({"name":"metal_chrome","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},)"
        R"({"name":"glass_sheet","alphaMode":"BLEND",)"
        R"("pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,1,0.75]}},)"
        R"({"name":"leaf","alphaMode":"MASK","emissiveFactor":[0.5,0.25,0],"emissiveTexture":{"index":3},)"
        R"("extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":3}}},)"
        R"({"name":"pane","pbrMetallicRoughness":{"baseColorTexture":{"index":1}}},)"
        R"({"name":"hull","extras":{"opaque":true},)"
        R"("pbrMetallicRoughness":{"baseColorTexture":{"index":1}}},)"
        R"({"name":"lost","pbrMetallicRoughness":{"baseColorTexture":{"index":2}}},)"
        R"({"name":"tiled","emissiveFactor":[0,0,0],)"
        R"("pbrMetallicRoughness":{"baseColorTexture":{"index":3}}},)"
        R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],)"
        R"("meshes":[)"
        R"({"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":4,"material":0}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0,"COLOR_0":3},"indices":4,"material":1}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":4,"material":2}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0},"indices":4,"material":3}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0},"indices":4,"material":4}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":4,"material":5}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0},"indices":4,"material":6}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0},"indices":4,"material":7}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0},"indices":4,"material":3},)"
        R"({"attributes":{"POSITION":0},"indices":4}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0},"indices":4,"mode":1}]},)"
        R"({"primitives":[{"attributes":{"POSITION":0,"COLOR_0":3}}]}],)"
        R"("nodes":[)"
        R"({"name":"Terrain_12","mesh":0},)"
        R"({"name":"Terrain_c3_7","mesh":1},)"
        R"({"name":"Terrain_c3x","mesh":2},)"
        R"({"name":"Terrain_c20_1","mesh":3},)"
        R"({"name":"Sky_2","mesh":4,"translation":[1,2,3]},)"
        R"({"name":"spun","mesh":5,"rotation":[0,0,0.70710678,0.70710678],"scale":[2,2,2]},)"
        R"({"mesh":6},)"
        R"({"name":"Terrain_7junk","mesh":7},)"
        R"({"name":"pair","mesh":8},)"
        R"({"name":"lines","mesh":9},)"
        R"({"name":"Terrain_1000000","mesh":10}])"
    );
    write_png(dir / "textures" / "opaque.png", 2, 2, {200, 100, 50, 255});
    write_png(dir / "textures" / "glass.png", 2, 2, {30, 60, 90, 100});
    write_png(dir / "textures" / "glow.png", 4, 2, {250, 250, 10, 250});
    write_manifest(dir, 4, "terrain.gltf");
}

// The text the "level materials" pin expects.
constexpr std::string_view kLevelMaterialsPin =
    "loaded true ''\n"
    "models 1 vertices 44 indices 64 materials 9 images 4 missing 1 overridden 0 0\n"
    "model terrain.gltf min -2.0000 0.0000 0.0000 max 2.0000 3.0000 3.0000 joints 0\n"
    "  prim first 0 count 6 material 0 shell -1 fragment 12 chunk 0 occlusion 32640\n"
    "  prim first 6 count 6 material 1 shell -1 fragment 7 chunk 3 occlusion 32640\n"
    "  prim first 12 count 6 material 2 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 18 count 6 material 3 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 24 count 6 material 4 shell 2 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 30 count 6 material 5 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 36 count 6 material 6 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 42 count 6 material 7 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 48 count 6 material 3 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 54 count 6 material 8 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 60 count 4 material 8 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "material 0 'metal_chrome' image 0 emission_image -1 metal true cutout false blend false "
    "clamp true true colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored "
    "false slot 0\n"
    "material 1 'glass_sheet' image -1 emission_image -1 metal false cutout false blend true "
    "clamp false false colour 0.5000 0.2500 1.0000 0.7500 emission 0.0000 0.0000 0.0000 "
    "authored false slot 1\n"
    "material 2 'leaf' image -1 emission_image 1 metal false cutout true blend false clamp "
    "false false colour 1.0000 1.0000 1.0000 1.0000 emission 1.5000 0.7500 0.0000 authored "
    "true slot 2\n"
    "material 3 'pane' image 2 emission_image -1 metal false cutout true blend false clamp "
    "false false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored "
    "false slot 3\n"
    "material 4 'hull' image 2 emission_image -1 metal false cutout false blend false clamp "
    "false false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored "
    "false slot 4\n"
    "material 5 'lost' image -1 emission_image -1 metal false cutout false blend false clamp "
    "false false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored "
    "false slot 5\n"
    "material 6 'tiled' image 1 emission_image -1 metal false cutout false blend false clamp "
    "true false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored "
    "false slot 6\n"
    "material 7 '' image 0 emission_image -1 metal false cutout false blend false clamp true "
    "true colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored false slot "
    "7\n"
    "material 8 '' image -1 emission_image -1 metal false cutout false blend false clamp false "
    "false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored false "
    "slot -1\n"
    "image 0 textures/opaque.png 2x2 texels f83a1877a847a09d translucent false identity - "
    "animation false blocks false picture -\n"
    "image 1 textures/glow.png 4x2 texels a53150a1fe43ff25 translucent false identity - "
    "animation false blocks false picture -\n"
    "image 2 textures/glass.png 2x2 texels 3d201f1cd7db8345 translucent true identity - "
    "animation false blocks false picture -\n"
    "image 3 textures/missing.png 0x0 texels cbf29ce484222325 translucent false identity - "
    "animation false blocks false picture -\n"
    "vertices ace25ab801a082d1 indices 0 1 2 1 3 2 4 5 6 5 7 6 8 9 10 9 11 10 12 13 14 13 15 "
    "14 16 17 18 17 19 18 20 21 22 21 23 22 24 25 26 25 27 26 28 29 30 29 31 30 32 33 34 33 35 "
    "34 36 37 38 37 39 38 40 41 42 43 \n"
    "bad emission false 'DIR/bad.gltf: probe emission requires untransformed TEXCOORD_0'\n"
    "format 3 terrain.gltf false 'DIR: manifest format 3 (this viewer reads 26)' models 0\n"
    "format 27 terrain.gltf false 'DIR: manifest format 27, newer than this game reads (26): "
    "build the game again' models 0\n"
    "format 26 terrain.gltf true '' models 1\n"
    "format 24 terrain.gltf true '' models 1\n"
    "format 4 none.gltf false 'cannot read glTF DIR/none.gltf' models 0\n"
    "no manifest false 'cannot read DIR/manifest.json'\n";

// Returns the level in `dir` loaded with manifest formats either side of what is read, a
// missing terrain and a missing manifest, as text.
std::string manifest_formats_text(const fs::path& dir) {
    std::string text;
    std::string error;

    // Manifest formats either side of what is read, a missing terrain and a missing manifest.
    for (const auto& [format, terrain] : {
             std::pair{3, "terrain.gltf"},
             std::pair{27, "terrain.gltf"},
             std::pair{26, "terrain.gltf"},
             std::pair{24, "terrain.gltf"},
             std::pair{4, "none.gltf"},
         }) {
        scene::LevelData other;

        write_manifest(dir, format, terrain);
        error.clear();
        const bool loaded = scene::load_level(dir, other, error);

        text += std::format(
            "format {} {} {} '{}' models {}\n",
            format,
            terrain,
            loaded,
            replaced(error, dir.string(), "DIR"),
            other.models.size()
        );
    }

    // No manifest at all.
    {
        scene::LevelData other;

        fs::remove(dir / "manifest.json");
        error.clear();
        const bool loaded = scene::load_level(dir, other, error);
        text += std::format("no manifest {} '{}'\n", loaded, replaced(error, dir.string(), "DIR"));
    }

    return text;
}

// Pins a level's models, materials and pictures, and the format errors that fail a level.
void test_level_materials() {
    const fs::path dir = fresh_folder("materials");
    std::string text;
    std::string error;
    scene::LevelData level;

    write_material_level(dir);
    text += std::format("loaded {} '{}'\n", scene::load_level(dir, level, error), error);
    text += level_text(level, dir);

    // A model whose emission texture takes another uv set fails the whole level.
    {
        Gltf gltf;

        add_square(gltf, kWhite);
        gltf.write(
            dir / "bad.gltf",
            R"("images":[{"uri":"textures/glow.png"}],"textures":[{"source":0}],)"
            R"("materials":[{"emissiveTexture":{"index":0,"texCoord":1}}],)"
            R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":4,"material":0}]}],)"
            R"("nodes":[{"mesh":0}])"
        );
        write_manifest(dir, 4, "bad.gltf");
        scene::LevelData bad;

        error.clear();
        const bool loaded = scene::load_level(dir, bad, error);
        text += std::format("bad emission {} '{}'\n", loaded, replaced(error, dir.string(), "DIR"));
    }

    text += manifest_formats_text(dir);

    fs::remove_all(dir);
    pin("level materials", text, kLevelMaterialsPin);
}

// ---- The own texture pack and the PCSX2 pack (read_pack_pictures_ahead, pcsx2_picture) ----

// A pack's picture: its file holds "width height r g b a".
std::optional<renderer::Rgba8Image> fake_picture(const fs::path& file) {
    std::ifstream in(file);
    int width = 0;
    int height = 0;
    std::array<unsigned, 4> colour{};

    // A file that does not hold the six numbers cannot be read.
    if (!(in >> width >> height >> colour[0] >> colour[1] >> colour[2] >> colour[3])) {
        return std::nullopt;
    }

    renderer::Rgba8Image image(width, height);

    // Every texel the same.
    for (std::size_t i = 0; i < image.pixels.size(); ++i) {
        image.pixels[i] = static_cast<std::uint8_t>(colour[i % 4]);
    }

    return image;
}

// A PNG's big-endian 32-bit word.
void put_word(std::string& out, std::uint32_t word) {
    // Most significant byte first.
    for (int shift = 24; shift >= 0; shift -= 8) {
        out += static_cast<char>(word >> shift & 0xFF);
    }
}

// Appends a PNG chunk; its CRC is left zero (neither reader checks it).
void put_chunk(std::string& out, std::string_view type, std::string_view data) {
    put_word(out, static_cast<std::uint32_t>(data.size()));
    out += type;
    out += data;
    put_word(out, 0);
}

// An indexed 32 x 16 PNG as the editor writes them: every index 0, unfiltered rows in a stored
// deflate block, a palette of 256 entries with tRNS. Returns the palette as pcsx2_picture reads
// it.
std::array<std::uint32_t, 256> write_indexed_png(const fs::path& path) {
    std::string png = "\x89PNG\r\n\x1a\n";
    std::string header;
    std::string rgb;
    std::string alpha;
    std::array<std::uint32_t, 256> palette{};

    put_word(header, 32);
    put_word(header, 16);
    header += std::string("\x08\x03\x00\x00\x00", 5);

    // Each palette entry.
    for (unsigned i = 0; i < 256; ++i) {
        const auto r = static_cast<std::uint8_t>(i);
        const auto g = static_cast<std::uint8_t>(255 - i);
        const auto b = static_cast<std::uint8_t>(i * 7);
        const auto a = static_cast<std::uint8_t>(i == 0 ? 255 : 40);

        rgb += {static_cast<char>(r), static_cast<char>(g), static_cast<char>(b)};
        alpha += static_cast<char>(a);
        palette[i] =
            renderer::rgba(std::uint32_t{r}, std::uint32_t{g}, std::uint32_t{b}, (a + 1u) / 2);
    }

    const std::string rows(std::size_t{32 + 1} * 16, '\0');
    std::string zlib = "\x78\x01";
    std::uint32_t low = 1;
    std::uint32_t high = 0;

    zlib += '\x01';
    zlib += static_cast<char>(rows.size() & 0xFF);
    zlib += static_cast<char>(rows.size() >> 8);
    zlib += static_cast<char>(~rows.size() & 0xFF);
    zlib += static_cast<char>(~rows.size() >> 8 & 0xFF);
    zlib += rows;

    // The Adler-32 of the rows.
    for (const char byte : rows) {
        low = (low + static_cast<std::uint8_t>(byte)) % 65'521;
        high = (high + low) % 65'521;
    }

    put_word(zlib, high << 16 | low);
    put_chunk(png, "IHDR", header);
    put_chunk(png, "PLTE", rgb);
    put_chunk(png, "tRNS", alpha);
    put_chunk(png, "IDAT", zlib);
    put_chunk(png, "IEND", "");
    write_text(path, png);

    return palette;
}

// The text the "level packs" pin expects.
constexpr std::string_view kLevelPacksPin =
    "own true pcsx2 true\n"
    "loaded true ''\n"
    "models 1 vertices 12 indices 18 materials 3 images 3 missing 0 overridden 0 0\n"
    "model terrain.gltf min 0.0000 0.0000 0.0000 max 1.0000 1.0000 0.0000 joints 0\n"
    "  prim first 0 count 6 material 0 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 6 count 6 material 1 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "  prim first 12 count 6 material 2 shell -1 fragment -1 chunk 0 occlusion 32640\n"
    "material 0 '' image 0 emission_image -1 metal false cutout true blend false clamp false "
    "false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored false "
    "slot 0\n"
    "material 1 '' image 1 emission_image -1 metal false cutout false blend false clamp false "
    "false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored false "
    "slot 1\n"
    "material 2 '' image 2 emission_image -1 metal false cutout false blend false clamp false "
    "false colour 1.0000 1.0000 1.0000 1.0000 emission 0.0000 0.0000 0.0000 authored false "
    "slot 2\n"
    "image 0 textures/own.png 4x4 texels de2b376b432ec025 translucent true identity "
    "13bff873d21218f9 animation false blocks false picture -\n"
    "image 1 textures/indexed.png 32x16 texels c06c89fa5fadb325 translucent false identity - "
    "animation false blocks false picture 64x32\n"
    "image 2 textures/plain.png 2x2 texels 7d51d55dd60e7025 translucent false identity - "
    "animation false blocks false picture -\n"
    "vertices 2dcab704dbe67341 indices 0 1 2 1 3 2 4 5 6 5 7 6 8 9 10 9 11 10 \n";

// Writes into the own pack `own` a picture for the level's own texture.
void write_own_picture(const fs::path& own) {
    renderer::Rgba8Image original(2, 2);

    // The own texture as the level reads it.
    for (std::size_t i = 0; i < original.pixels.size(); i += 4) {
        original.pixels[i] = 10;
        original.pixels[i + 1] = 20;
        original.pixels[i + 2] = 30;
        original.pixels[i + 3] = 255;
    }

    write_text(
        own / renderer::texture_pack::file_name(renderer::texture_pack::image_hash(original)),
        "4 4 90 80 70 100"
    );
}

// Pins the level's own texture pack and the PCSX2 pack, as read ahead for the level.
void test_level_packs() {
    const fs::path dir = fresh_folder("packs");
    const fs::path own = fresh_folder("packs_own");
    const fs::path pcsx2 = fresh_folder("packs_pcsx2");
    Gltf gltf;
    std::string text;

    add_square(gltf, kWhite);
    gltf.write(
        dir / "terrain.gltf",
        R"("images":[{"uri":"textures/own.png"},{"uri":"textures/indexed.png"},)"
        R"({"uri":"textures/plain.png"}],)"
        R"("textures":[{"source":0},{"source":1},{"source":2}],)"
        R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},)"
        R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":1}}},)"
        R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":2}}}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":4,"material":0},)"
        R"({"attributes":{"POSITION":0},"indices":4,"material":1},)"
        R"({"attributes":{"POSITION":0},"indices":4,"material":2}]}],)"
        R"("nodes":[{"mesh":0}])"
    );
    write_manifest(dir, 4, "terrain.gltf");
    write_png(dir / "textures" / "own.png", 2, 2, {10, 20, 30, 255});
    write_png(dir / "textures" / "plain.png", 2, 2, {40, 50, 60, 255});
    const auto palette = write_indexed_png(dir / "textures" / "indexed.png");

    write_own_picture(own);
    const std::array<std::uint8_t, 512> raster{};

    write_text(
        pcsx2
            / std::format(
                "{:x}-{:x}-00001153.png",
                XXH3_64bits(raster.data(), raster.size()),
                XXH3_64bits(palette.data(), sizeof palette)
            ),
        "64 32 1 2 3 255"
    );
    renderer::texture_pack::Io io;

    io.load = fake_picture;
    renderer::texture_pack::configure(own, {}, io);
    renderer::pcsx2_pack::set_loading(false, false);
    renderer::pcsx2_pack::configure(pcsx2, fake_picture);
    text += std::format(
        "own {} pcsx2 {}\n", renderer::texture_pack::has_pictures(), renderer::pcsx2_pack::enabled()
    );
    std::string error;
    scene::LevelData level;

    text += std::format("loaded {} '{}'\n", scene::load_level(dir, level, error), error);
    text += level_text(level, dir);
    renderer::texture_pack::configure({}, {}, {});
    renderer::pcsx2_pack::configure({}, nullptr);
    fs::remove_all(dir);
    fs::remove_all(own);
    fs::remove_all(pcsx2);
    pin("level packs", text, kLevelPacksPin);
}

// ---- The loader's classes, placements, mod streams and emission edits (load_level) ----

// A placement matrix that moves by (x, y, z), as JSON.
std::string moved(float x, float y, float z) {
    return std::format("[1,0,0,0,0,1,0,0,0,0,1,0,{},{},{},1]", x, y, z);
}

// `count` numbers from `first` up, as a JSON array.
std::string counting(int count, int first) {
    std::string text = "[";

    // Each number.
    for (int i = 0; i < count; ++i) {
        text += std::format("{}{}", i == 0 ? "" : ",", first + i);
    }

    return text + "]";
}

// A unit square with a light slot per vertex and the paint texture, named Terrain_0.
void write_square(const fs::path& path) {
    Gltf gltf;
    const std::array<float, 4> slots{0, 1, 2, 3};

    add_square(gltf, kWhite);
    gltf.floats(slots, 4, "SCALAR");
    gltf.write(
        path,
        R"("images":[{"uri":"textures/paint.png"}],"textures":[{"source":0}],)"
        R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":2,"_LIGHT_SLOT":5},)"
        R"("indices":4,"material":0}]}],)"
        R"("nodes":[{"name":"Terrain_0","mesh":0}])"
    );
}

// The 16 light sets of 16 numbers, as JSON.
std::string light_sets() {
    std::string text = "[";

    // Each set of four vectors.
    for (int set = 0; set < 16; ++set) {
        text += set == 0 ? "[" : ",[";

        // Each vector of four numbers.
        for (int v = 0; v < 4; ++v) {
            text += (v == 0 ? "" : ",") + counting(4, set * 16 + v * 4);
        }

        text += "]";
    }

    return text + "]";
}

// Writes the placements of the level in `dir`: three ties, a shrub and two mobys.
void write_placements(const fs::path& dir) {
    write_text(
        dir / "placements.json",
        std::format(
            R"({{"ties":[{{"index":0,"class":1,"matrix":{},"occlusion_index":9,"colours":{},)"
            R"("slots":[11,12,13],"directional_lights":18,"draw_distance":50}},)"
            R"({{"index":1,"class":2,"matrix":{},"occlusion_index":9,"draw_distance":900}},)"
            R"({{"index":2,"class":99,"matrix":{}}}],)"
            R"("shrubs":[{{"index":0,"class":6,"matrix":{},"colours":{},"colour":[1,2,3],)"
            R"("directional_lights":2,"draw_distance":30}}],)"
            R"("mobys":[{{"index":0,"class":817,"matrix":{},)"
            R"("fields":{{"occlusion":0,"spawn_id":44}}}},)"
            R"({{"index":1,"class":5,"matrix":{},"bake_static":true}}]}})",
            moved(1, 2, 3),
            counting(64, 100),
            moved(-4, 0, 0),
            moved(0, 0, 0),
            moved(0, 5, 0),
            counting(24, 200),
            moved(0, 0, 7),
            moved(2, 2, 2)
        )
    );
}

// A level of classes and placements in `dir` (named level_03), with a level_04 beside it.
void write_placement_level(const fs::path& dir) {
    write_square(dir / "square.gltf");
    write_png(dir / "textures" / "paint.png", 2, 2, {10, 20, 30, 255});
    write_png(dir / "textures" / "paint_b.png", 2, 2, {40, 50, 60, 255});
    write_text(
        dir / "manifest.json",
        std::format(
            R"({{"format":17,"game":"rac1","version":"pal","level":3,"terrain":"square.gltf",)"
            R"("lights":{},"sky":{{"background":[51,102,204],"mesh":"square.gltf"}},)"
            R"("classes":{{"tie":{{"1":{{"mesh":"square.gltf","scale":2,"relight":{{)"
            R"("slot_normals":[1,2],"vertex_slots":[0,1,0,1],"flat_colour":7,)"
            R"("slot_positions":[3,4,5],"scale":0.5}}}},"2":{{}}}},)"
            R"("shrub":{{"6":{{"mesh":"square.gltf","billboard_fade":40,)"
            R"("billboard":{{"mesh":"square.gltf"}},"relight":{{"normals":{}}}}}}},)"
            R"("moby":{{"817":{{"mesh":"square.gltf"}},"5":{{"bake_static":false}}}}}},)"
            R"("placements":"placements.json","ship_paints":{{"texture":"textures/paint.png",)"
            R"("paints":["textures/paint_b.png",3]}},"clank_skins":{{"texture":"textures/paint.png",)"
            R"("skins":["textures/paint.png","textures/paint_b.png"]}}}})",
            light_sets(),
            counting(96, -40)
        )
    );
    write_placements(dir);
    write_text(
        dir / "pvs.json",
        R"({"format":1,"game":"rac1","version":"pal","level":3,"grid":"pvs.bin",)"
        R"("terrain":[5],"ties":{"9":11},"tie_words":[21],"mobys":{"44":33}})"
    );
    write_text(dir / "pvs.bin", "grid");
    write_text(
        dir / "probe-emission.json",
        R"({"static_mobys":[5],"surfaces":[{"mesh":"square.gltf"}],"textures/paint.png":)"
        R"({"runtime_intensity":2,"contrast":2,"average_for_bake":true,"diffuse_scale":0.5,)"
        R"("vertex_colour":true}})"
    );

    const fs::path other = dir.parent_path() / "level_04";

    write_square(other / "square.gltf");
    write_text(
        other / "manifest.json",
        R"({"classes":{"moby":{"700":{"mesh":"square.gltf","scale":0.5},"702":{}}}})"
    );
}

// A mod for the level of write_placement_level in `mod`, and a native mod's classes in `native`.
void write_placement_mods(const fs::path& mod, const fs::path& native) {
    write_text(
        mod / "placements.json",
        std::format(
            R"({{"shrubs":[{{"index":0,"class":6,"matrix":{},"colours":{},"colour":[1,2,3]}}],)"
            R"("mobys":[{{"class":700,"matrix":{}}},{{"class":817,"matrix":{}}}]}})",
            moved(1, 1, 1),
            counting(24, 300),
            moved(0, 0, 0),
            moved(1, 0, 0)
        )
    );
    write_text(mod / "classes.tsv", "# imported\n700\t4\n817\t4\n701\t3\n702\t4\n703\t9\nbad\n");
    write_square(mod / "spin.gltf");
    write_text(
        mod / "animated.json",
        std::format(
            R"({{"format":1,"objects":[{{"model":"spin.gltf","matrix":{},"spin_axis":[0,0,2],)"
            R"("spin_speed":1.5,"phase":0.25}},{{"model":"./spin.gltf","matrix":{},)"
            R"("spin_axis":[1,0,0],"spin_speed":-2,"move_axis":[0,3,0],"move_distance":4,)"
            R"("move_speed":0.5,"move_phase":1}}]}})",
            moved(0, 0, 1),
            moved(3, 0, 0)
        )
    );
    write_square(native / "square.gltf");
    write_text(
        native / "classes.json",
        R"({"tie":{"3":{"mesh":"square.gltf","scale":3}},)"
        R"("shrub":{"6":{"mesh":"square.gltf","billboard_fade":10}}})"
    );
}

// Returns each layer's instances of `level` and its draw distances, as text.
std::string instances_text(const scene::LevelData& level) {
    std::string text;

    // Each layer's instances.
    for (std::size_t layer = 0; layer < scene::kLayerCount; ++layer) {
        // Each instance of the layer.
        for (const scene::Instance& i : level.instances[layer]) {
            text += std::format(
                "layer {} model {} matrix {} {} {} {} tint {} lights {} occlusion {} stand_in {} "
                "bake_static {}\n",
                layer,
                i.model,
                num(i.matrix[0]),
                num(i.matrix[12]),
                num(i.matrix[13]),
                num(i.matrix[14]),
                nums(i.tint.data(), 4),
                i.lights,
                i.occlusion,
                i.stand_in,
                i.bake_static
            );
        }

        text += std::format("  draw distances {}", level.draw_distances[layer].size());

        // Each draw distance of the layer.
        for (const float d : level.draw_distances[layer]) {
            text += " " + num(d);
        }

        text += "\n";
    }

    return text;
}

// Returns the light colours of `level` and its tie relighting, as text.
std::string tie_relight_text(const scene::LevelData& level) {
    std::string text = std::format("light colours {}", level.light_colours.size());

    // The first and last colours, when there are any.
    if (!level.light_colours.empty()) {
        text += std::format(" {} {}", level.light_colours.front(), level.light_colours.back());
    }

    text += "\n";

    // Each tie relighting class.
    for (const scene::TieRelightClass& c : level.tie_relight_classes) {
        text += std::format(
            "tie relight class normals {} vertices {} flat {} positions {} scale {}\n",
            c.normals.size(),
            c.vertices.size(),
            c.flat.value_or(0),
            c.positions.size(),
            num(c.scale)
        );
    }

    // Each tie's relighting entry.
    for (const scene::TieRelight& r : level.tie_relight) {
        text += std::format(
            "tie relight cls {} first {} count {} set {}\n", r.cls, r.first, r.count, r.light_set
        );
    }

    text += std::format("tie slots {}\n", level.tie_slots.size());

    return text;
}

// Returns the shrub relighting of `level` and its billboards, as text.
std::string shrub_relight_text(const scene::LevelData& level) {
    std::string text;

    // Each shrub relighting class: its first and last normal.
    for (const auto& normals : level.shrub_relight_classes) {
        text += std::format(
            "shrub relight class {} {} {}\n", normals.size(), normals[0][0], normals[23][3]
        );
    }

    // Each shrub's relighting entry.
    for (const auto& r : level.shrub_relight) {
        text += std::format(
            "shrub relight cls {} colour {} {} {} select {}\n",
            r.cls,
            r.colour[0],
            r.colour[1],
            r.colour[2],
            r.select
        );
    }

    text += "shrub billboards";

    // Each shrub's billboard model.
    for (const int b : level.shrub_billboards) {
        text += std::format(" {}", b);
    }

    text += "\n";

    return text;
}

// Returns each spin of `level`, as text.
std::string spins_text(const scene::LevelData& level) {
    std::string text;

    // Each spin.
    for (const scene::SpinAnimation& s : level.spins) {
        text += std::format(
            "spin {} axis {} speed {} phase {} move {} distance {} speed {} phase {}\n",
            s.instance,
            nums(s.axis.data(), 3),
            num(s.radians_per_second),
            num(s.phase),
            nums(s.move_axis.data(), 3),
            num(s.move_distance),
            num(s.move_radians_per_second),
            num(s.move_phase)
        );
    }

    return text;
}

// What load_level placed: every instance, the lighting tables, the spins and the bounds.
std::string placements_text(const scene::LevelData& level) {
    std::string text = std::format(
        "models {} vertices {} overridden {} {} pvs {} background {} light_sets {}\n",
        level.models.size(),
        level.vertices.size(),
        level.overridden_models,
        level.overridden_images,
        level.pvs.grid.size(),
        nums(level.background.data(), 3),
        level.light_sets.size()
    );

    text += instances_text(level);
    text += tie_relight_text(level);
    text += shrub_relight_text(level);

    // Each moby class.
    for (const auto& [id, cls] : level.moby_classes) {
        text += std::format("moby class {} model {} box {}\n", id, cls.first, cls.second);
    }

    text += spins_text(level);

    // Each bake surface.
    for (const scene::Instance& s : level.bake_surfaces) {
        text += std::format("bake surface model {}\n", s.model);
    }

    // Each material with a texture: its emission edits.
    for (const scene::Material& m : level.materials) {
        text += std::format(
            "material image {} emission {} emission_image {} bake {} contrast {} vertex {} "
            "average {} diffuse {}\n",
            m.image,
            nums(m.emission.data(), 3),
            m.emission_image,
            num(m.bake_intensity.value_or(-1.0f)),
            num(m.emission_contrast),
            m.emission_vertex_colour,
            m.average_emission_for_bake,
            num(m.diffuse_scale)
        );
    }

    text += std::format(
        "bounds {} {} variant {}",
        nums(level.bounds_min.data(), 3),
        nums(level.bounds_max.data(), 3),
        level.swapped_textures[scene::kShipPaintSwap].image
    );

    // Each paint.
    for (const int v : level.swapped_textures[scene::kShipPaintSwap].images) {
        text += std::format(" {}", v);
    }

    const scene::SwappedTexture& clank = level.swapped_textures[scene::kClankSkinSwap];

    text += std::format(" clank {}", clank.image);

    // Each of Clank's skins.
    for (const int v : clank.images) {
        text += std::format(" {}", v);
    }

    return text + "\n";
}

// The errors of `file` holding each of `texts`, loading `dir` with the mods given.
std::string load_errors(
    const fs::path& dir,
    const fs::path& file,
    std::span<const std::string_view> texts,
    const fs::path& edited,
    const fs::path& root
) {
    const std::string kept = [&] {
        std::ifstream in(file, std::ios::binary);

        return std::string(std::istreambuf_iterator<char>(in), {});
    }();
    std::string text;

    // Each broken file in turn.
    for (const std::string_view broken : texts) {
        scene::LevelData level;
        std::string error;

        write_text(file, broken);
        const bool loaded = scene::load_level(dir, level, error, {.edited = edited});

        text += std::format("{} '{}'\n", loaded, replaced(error, root.string(), "DIR"));
    }

    write_text(file, kept);

    return text;
}

// The text the "level placements" pin expects.
constexpr std::string_view kLevelPlacementsPin =
    "own true ''\n"
    "models 8 vertices 52 overridden 0 0 pvs 4 background 0.2000 0.4000 0.8000 light_sets 256\n"
    "layer 0 model 0 matrix 1.0000 0.0000 0.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static false\n"
    "  draw distances 0\n"
    "layer 1 model 1 matrix 1.0000 0.0000 0.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static false\n"
    "  draw distances 0\n"
    "layer 2 model 2 matrix 2.0000 1.0000 2.0000 3.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights 0 occlusion 21 stand_in false bake_static false\n"
    "layer 2 model 3 matrix 1.0000 -4.0000 0.0000 0.0000 tint 0.6929 0.9500 0.3325 1.0000 "
    "lights -1 occlusion 11 stand_in true bake_static false\n"
    "  draw distances 2 50.0000 720.0000\n"
    "layer 3 model 5 matrix 1.0000 0.0000 5.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights 64 occlusion 32640 stand_in false bake_static false\n"
    "  draw distances 1 64.0000\n"
    "layer 4 model 6 matrix 1.0000 0.0000 0.0000 7.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 33 stand_in false bake_static true\n"
    "layer 4 model 3 matrix 1.0000 2.0000 2.0000 2.0000 tint 0.9500 0.6666 0.3325 1.0000 "
    "lights -1 occlusion 32640 stand_in true bake_static true\n"
    "  draw distances 0\n"
    "  draw distances 0\n"
    "light colours 88 100 223\n"
    "tie relight class normals 2 vertices 4 flat 7 positions 3 scale 0.5000\n"
    "tie relight cls 0 first 0 count 3 set 2\n"
    "tie relight cls -1 first 0 count 0 set 0\n"
    "tie slots 3\n"
    "shrub relight class 24 -40 55\n"
    "shrub relight cls 0 colour 1 2 3 select 2\n"
    "shrub billboards 4\n"
    "moby class 5 model 3 box true\n"
    "moby class 817 model 6 box false\n"
    "bake surface model 7\n"
    "material image 0 emission 2.0000 2.0000 2.0000 emission_image 0 bake -1.0000 contrast "
    "2.0000 vertex true average true diffuse 0.5000\n"
    "material image -1 emission 0.0000 0.0000 0.0000 emission_image -1 bake -1.0000 contrast "
    "1.0000 vertex false average true diffuse 1.0000\n"
    "bounds -4.2500 -0.2500 0.0000 3.0000 6.0000 7.0000 variant 0 1 -1 clank 0 0 1\n"
    "mod true ''\n"
    "models 12 vertices 68 overridden 8 0 pvs 0 background 0.2000 0.4000 0.8000 light_sets "
    "256\n"
    "layer 0 model 0 matrix 1.0000 0.0000 0.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static false\n"
    "  draw distances 0\n"
    "layer 1 model 1 matrix 1.0000 0.0000 0.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static false\n"
    "  draw distances 0\n"
    "layer 2 model 2 matrix 2.0000 1.0000 2.0000 3.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights 0 occlusion 21 stand_in false bake_static false\n"
    "layer 2 model 3 matrix 1.0000 -4.0000 0.0000 0.0000 tint 0.6929 0.9500 0.3325 1.0000 "
    "lights -1 occlusion 11 stand_in true bake_static false\n"
    "  draw distances 2 50.0000 720.0000\n"
    "layer 3 model 8 matrix 1.0000 1.0000 1.0000 1.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights 64 occlusion 32640 stand_in false bake_static false\n"
    "  draw distances 1 500.0000\n"
    "layer 4 model 9 matrix 0.5000 0.0000 0.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static false\n"
    "layer 4 model 6 matrix 1.0000 1.0000 0.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static true\n"
    "  draw distances 0\n"
    "layer 5 model 10 matrix 1.0000 0.0000 0.0000 1.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static false\n"
    "layer 5 model 10 matrix 1.0000 3.0000 0.0000 0.0000 tint 1.0000 1.0000 1.0000 1.0000 "
    "lights -1 occlusion 32640 stand_in false bake_static false\n"
    "  draw distances 0\n"
    "light colours 88 100 323\n"
    "tie relight class normals 2 vertices 4 flat 7 positions 3 scale 0.5000\n"
    "tie relight cls 0 first 0 count 3 set 2\n"
    "tie relight cls -1 first 0 count 0 set 0\n"
    "tie slots 3\n"
    "shrub relight class 24 -40 55\n"
    "shrub relight cls -1 colour 0 0 0 select 0\n"
    "shrub billboards\n"
    "moby class 5 model 3 box true\n"
    "moby class 700 model 9 box false\n"
    "moby class 817 model 6 box false\n"
    "spin 0 axis 0.0000 0.0000 1.0000 speed 1.5000 phase 0.2500 move 0.0000 0.0000 0.0000 "
    "distance 0.0000 speed 1.0000 phase 0.0000\n"
    "spin 1 axis 1.0000 0.0000 0.0000 speed -2.0000 phase 0.0000 move 0.0000 1.0000 0.0000 "
    "distance 4.0000 speed 0.5000 phase 1.0000\n"
    "bake surface model 11\n"
    "material image 0 emission 2.0000 2.0000 2.0000 emission_image 0 bake -1.0000 contrast "
    "2.0000 vertex true average true diffuse 0.5000\n"
    "material image -1 emission 0.0000 0.0000 0.0000 emission_image -1 bake -1.0000 contrast "
    "1.0000 vertex false average true diffuse 1.0000\n"
    "material image -1 emission 0.0000 0.0000 0.0000 emission_image -1 bake -1.0000 contrast "
    "1.0000 vertex false average true diffuse 1.0000\n"
    "bounds -4.2500 -0.2500 0.0000 4.0000 4.0000 3.0000 variant 0 2 -1 clank 0 0 2\n"
    "false 'DIR/mod/level_03/animated.json: unknown literal at offset 0'\n"
    "false 'animated.json must use format 1 and contain an objects array'\n"
    "false 'animated.json objects must be objects'\n"
    "false 'animated object model must be a relative path inside the mod folder'\n"
    "false 'animated object model gone.gltf is missing'\n"
    "false 'animated object matrix must contain 16 numbers'\n"
    "false 'animated object matrix contains an invalid value'\n"
    "false 'animated object needs a three-number spin_axis and spin_speed'\n"
    "false 'animated object spin_axis must have non-zero length'\n"
    "false 'animated object spin_axis contains an invalid value'\n"
    "false 'animated object move_axis must contain three numbers'\n"
    "false 'animated object move_axis contains an invalid value'\n"
    "false 'animated object movement values are outside their supported range'\n"
    "false 'animated object spin_speed or phase is outside its supported range'\n"
    "false 'static_mobys must be an array of loaded class IDs'\n"
    "false 'invalid loaded class ID in static_mobys'\n"
    "false 'invalid loaded class ID in static_mobys'\n"
    "false 'bake emission surface mesh must be level-relative'\n"
    "false 'rename emission intensity to runtime_intensity in probe-emission.json'\n"
    "false 'invalid runtime_intensity in probe-emission.json'\n"
    "false 'invalid bake_intensity in probe-emission.json'\n"
    "false 'emission texture must be level-relative'\n"
    "false 'missing emission texture in probe-emission.json'\n"
    "false 'emission contrast must be between one and four'\n"
    "false 'average_for_bake requires a boolean in probe-emission.json'\n"
    "false 'diffuse_scale must be between zero and one'\n"
    "classes false 'DIR/native/classes.json: tie class 4 has no mesh'\n";

// Animated object files the loader turns down, each for one reason.
constexpr std::array<std::string_view, 14> kBadAnimatedFiles{
    "not json",
    R"({"format":2,"objects":[]})",
    R"({"format":1,"objects":[3]})",
    R"({"format":1,"objects":[{"model":"../x.gltf"}]})",
    R"({"format":1,"objects":[{"model":"gone.gltf"}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1]}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,1e7,0,0,1]}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"spin_axis":[0,0]}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"spin_axis":[0,0,0],"spin_speed":1}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"spin_axis":["a",0,1],"spin_speed":1}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"spin_axis":[0,0,1],"spin_speed":1,"move_axis":[1,2]}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"spin_axis":[0,0,1],"spin_speed":1,"move_axis":[1,"a",0]}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"spin_axis":[0,0,1],"spin_speed":1,"move_distance":5}]})",
    R"({"format":1,"objects":[{"model":"spin.gltf","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"spin_axis":[0,0,1],"spin_speed":500}]})",
};

// Probe emission files the loader turns down, each for one reason.
constexpr std::array<std::string_view, 12> kBadEmissionFiles{
    R"({"static_mobys":"x"})",
    R"({"static_mobys":[42]})",
    R"({"static_mobys":[1.5]})",
    R"({"surfaces":[{"mesh":"../x.gltf"}]})",
    R"({"textures/paint.png":{"intensity":1}})",
    R"({"textures/paint.png":{"runtime_intensity":-1}})",
    R"({"textures/paint.png":{"bake_intensity":-1}})",
    R"({"textures/paint.png":{"texture":"../x.png"}})",
    R"({"textures/paint.png":{"texture":"missing.png"}})",
    R"({"textures/paint.png":{"contrast":9}})",
    R"({"textures/paint.png":{"average_for_bake":1}})",
    R"({"textures/paint.png":{"diffuse_scale":2}})",
};

// Pins a level's classes, placements, mod streams and emission edits, with and without mods.
void test_level_placements() {
    const fs::path root = fresh_folder("placements");
    const fs::path dir = root / "level_03";
    const fs::path mod = root / "mod" / "level_03";
    const fs::path native = root / "native";
    std::string text;

    write_placement_level(dir);
    write_placement_mods(mod, native);

    // The level as exported, then with the mod and the native mod.
    {
        scene::LevelData level;
        std::string error;

        text += std::format("own {} '{}'\n", scene::load_level(dir, level, error), error);
        text += placements_text(level);
        level = {};
        text += std::format(
            "mod {} '{}'\n",
            scene::load_level(
                dir, level, error, {.edited = mod / "placements.json", .mod_roots = {native}}
            ),
            error
        );
        text += placements_text(level);
    }

    const std::array<std::string_view, 1> classes{R"({"tie":{"4":{"scale":2}}})"};

    text +=
        load_errors(dir, mod / "animated.json", kBadAnimatedFiles, mod / "placements.json", root);
    text += load_errors(dir, dir / "probe-emission.json", kBadEmissionFiles, {}, root);

    // A native mod's class without a mesh.
    {
        write_text(native / "classes.json", classes[0]);
        scene::LevelData level;
        std::string error;
        const bool loaded = scene::load_level(dir, level, error, {.mod_roots = {native}});

        text += std::format("classes {} '{}'\n", loaded, replaced(error, root.string(), "DIR"));
    }

    fs::remove_all(root);
    pin("level placements", text, kLevelPlacementsPin);
}

// ---- load_model's skin and load_preview_animation ----

// A square skinned to two joints, with a clip that turns, moves and scales them.
void write_skinned(const fs::path& path) {
    Gltf gltf;
    const std::array<float, 4> slots{4, 5, 6, 7};
    const std::array<std::uint16_t, 16> joints{0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 5, 1, 0, 0};
    const std::array<float, 16> weights{1, 0, 0, 0, 0.5f, 0.5f, 0, 0, 1, 0, 0, 0, 0.5f, 0.5f, 0, 0};

    const std::array<float, 32> binds{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0,  0, 0, 1,
                                      1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1, 0, 0, 1};
    const std::array<float, 2> times{0, 0.5f};
    const std::array<float, 8> turns{0, 0, 0, 1, 0, 0, -0.70710678f, -0.70710678f};
    const std::array<float, 6> moves{0, 0, 0, 2, 0, 0};
    const std::array<float, 6> scales{1, 1, 1, 2, 2, 2};

    add_square(gltf, kWhite);
    gltf.floats(slots, 4, "SCALAR");
    gltf.floats(weights, 4, "VEC4");
    gltf.floats(binds, 2, "MAT4");
    gltf.floats(times, 2, "SCALAR");
    gltf.floats(turns, 2, "VEC4");
    gltf.floats(moves, 2, "VEC3");
    gltf.floats(scales, 2, "VEC3");
    gltf.shorts(joints, 4, "VEC4");
    gltf.write(
        path,
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"COLOR_0":3,)"
        R"("_LIGHT_SLOT":5,"WEIGHTS_0":6,"JOINTS_0":12},"indices":4}]}],)"
        R"("nodes":[{"name":"body","mesh":0,"skin":0},{"name":"joint_000","children":[2]},)"
        R"({"name":"joint_001","translation":[1,0,0]}],)"
        R"("skins":[{"joints":[1,2],"inverseBindMatrices":7}],)"
        R"("animations":[{"name":"idle","samplers":[)"
        R"({"input":8,"output":9,"interpolation":"LINEAR"},)"
        R"({"input":8,"output":10,"interpolation":"LINEAR"},)"
        R"({"input":8,"output":11,"interpolation":"STEP"}],)"
        R"("channels":[{"sampler":0,"target":{"node":1,"path":"rotation"}},)"
        R"({"sampler":1,"target":{"node":2,"path":"translation"}},)"
        R"({"sampler":2,"target":{"node":1,"path":"scale"}}]}])"
    );
}

// The text the "skinned preview" pin expects.
constexpr std::string_view kSkinnedPreviewPin =
    "model true ''\n"
    "bones 2 joints 2\n"
    "vertex 0.0000 0.0000 0.0000 slot 4.0000 joints 0 0 0 0 weights 1.0000 0.0000 0.0000 "
    "0.0000 colour 1.0000 1.0000 1.0000 1.0000\n"
    "vertex 1.0000 0.0000 0.0000 slot 5.0000 joints 0 1 0 0 weights 0.5000 0.5000 0.0000 "
    "0.0000 colour 1.0000 1.0000 1.0000 1.0000\n"
    "vertex 0.0000 1.0000 0.0000 slot 6.0000 joints 1 0 0 0 weights 1.0000 0.0000 0.0000 "
    "0.0000 colour 1.0000 1.0000 1.0000 1.0000\n"
    "vertex 1.0000 1.0000 0.0000 slot 7.0000 joints 0 1 0 0 weights 0.0000 0.5000 0.0000 "
    "0.0000 colour 1.0000 1.0000 1.0000 1.0000\n"
    "plain true poses 30 bounds false\n"
    "posed true poses 30 bounds true -1.0000 0.0000 0.0000 0.7324 1.4650 0.0000\n"
    "frame 0 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 0.0000 0.0000 0.0000 1.0000\n"
    "frame 0 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 -1.0000 0.0000 0.0000 1.0000\n"
    "frame 10 0.8723 0.4890 0.0000 0.0000 -0.4890 0.8723 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 0.0000 0.0000 0.0000 1.0000\n"
    "frame 10 0.8723 0.4890 0.0000 0.0000 -0.4890 0.8723 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 -0.2908 -0.1630 0.0000 1.0000\n"
    "frame 15 0.7071 0.7071 0.0000 0.0000 -0.7071 0.7071 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 0.0000 0.0000 0.0000 1.0000\n"
    "frame 15 0.7071 0.7071 0.0000 0.0000 -0.7071 0.7071 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 0.0000 0.0000 0.0000 1.0000\n"
    "frame 29 0.0476 0.9989 0.0000 0.0000 -0.9989 0.0476 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 0.0000 0.0000 0.0000 1.0000\n"
    "frame 29 0.0476 0.9989 0.0000 0.0000 -0.9989 0.0476 0.0000 0.0000 0.0000 0.0000 1.0000 "
    "0.0000 0.0444 0.9323 0.0000 1.0000\n"
    "missing false\n";

// Returns each vertex of `level` with its skin and light slot, as text.
std::string skins_text(const scene::LevelData& level) {
    std::string text;

    // Each vertex's skin and light slot.
    for (const scene::Vertex& v : level.vertices) {
        text += std::format(
            "vertex {} slot {} joints {} {} {} {} weights {} colour {}\n",
            nums(v.position, 3),
            num(v.light_slot),
            v.joints[0],
            v.joints[1],
            v.joints[2],
            v.joints[3],
            nums(v.weights, 4),
            nums(v.colour, 4)
        );
    }

    return text;
}

// Pins a skinned model and its preview clip, with and without the level's geometry.
void test_skinned_preview() {
    const fs::path dir = fresh_folder("skinned");
    scene::LevelData level;
    std::string error;
    std::string text;

    write_skinned(dir / "bot.gltf");
    const auto model = scene::load_model(dir / "bot.gltf", level, error);

    text += std::format("model {} '{}'\n", model.has_value(), error);

    // The model and its vertices, then the clip with and without the level's geometry.
    if (model) {
        scene::Model& bot = level.models[*model];

        text += std::format("bones {} joints {}\n", bot.bones.size(), bot.joints);

        text += skins_text(level);

        const bool plain = scene::load_preview_animation(dir / "bot.gltf", bot, "idle");

        text += std::format(
            "plain {} poses {} bounds {}\n", plain, bot.preview_poses.size(), bot.preview_bounds
        );
        const bool posed = scene::load_preview_animation(dir / "bot.gltf", bot, "idle", &level);

        text += std::format(
            "posed {} poses {} bounds {} {} {}\n",
            posed,
            bot.preview_poses.size(),
            bot.preview_bounds,
            nums(bot.preview_min.data(), 3),
            nums(bot.preview_max.data(), 3)
        );

        // A few frames of each joint.
        for (const std::size_t frame : {0, 10, 15, 29}) {
            // Each joint of the frame.
            for (const renderer::Mat4& joint : bot.preview_poses.at(frame)) {
                text += std::format("frame {} {}\n", frame, nums(joint.data(), 16));
            }
        }

        text += std::format(
            "missing {}\n", scene::load_preview_animation(dir / "bot.gltf", bot, "gone")
        );
    }

    fs::remove_all(dir);
    pin("skinned preview", text, kSkinnedPreviewPin);
}

// ---- load_camera_walls ----

// The text the "camera walls" pin expects.
constexpr std::string_view kCameraWallsPin = "walls 2 ''\n"
                                             "clear 0.5000\n"
                                             "clear 0.2857\n"
                                             "clear 1.0000\n"
                                             "clear 1.0000\n"
                                             "clear 1.0000\n"
                                             "missing false 'cannot read glTF DIR/none.glb'\n"
                                             "broken false 'cannot read glTF DIR/broken.glb'\n";

// Pins the camera walls read from a collision file, and segments tested against them.
void test_camera_walls() {
    const fs::path dir = fresh_folder("walls");

    const auto water = [](double c) {
        return static_cast<float>(std::pow(c, 2.2));
    };
    const std::array<float, 18> positions{
        0, -5, -5, 0, 5, -5, 0, 0, 5, 3, -5, -5, 3, 5, -5, 3, 0, 5
    };
    const std::array<std::uint32_t, 9> indices{0, 1, 2, 3, 4, 5, 2, 5, 1};

    // Vertex 3 has the water's colour: the second triangle starts there.
    const std::array<float, 24> colours{1,         1,          1, 1,    1, 1, 1, 1, 1, 1, 1, 1,
                                        water(.2), water(.45), 1, 0.5f, 1, 1, 1, 1, 1, 1, 1, 1};
    Gltf gltf;
    std::string text;

    gltf.floats(positions, 6, "VEC3");
    gltf.indices(indices);
    gltf.floats(colours, 6, "VEC4");
    gltf.write(
        dir / "collision.glb",
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"COLOR_0":2},"indices":1}]}],)"
        R"("nodes":[{"mesh":0}])"
    );
    std::string error;
    const auto walls = scene::load_camera_walls(dir / "collision.glb", error);

    text += std::format("walls {} '{}'\n", walls != nullptr ? walls->size() : 0, error);

    // Segments across the walls, along them and short of them.
    for (const auto& [a, b] : {
             std::pair{renderer::Vec3{-2, 0, 0}, renderer::Vec3{2, 0, 0}},
             std::pair{renderer::Vec3{-2, 0, 0}, renderer::Vec3{5, 0, 0}},
             std::pair{renderer::Vec3{1, 0, 0}, renderer::Vec3{5, 0, 0}},
             std::pair{renderer::Vec3{-2, 0, 0}, renderer::Vec3{-1, 0, 0}},
             std::pair{renderer::Vec3{-2, 0, 9}, renderer::Vec3{2, 0, 9}},
         }) {
        text += std::format("clear {}\n", walls != nullptr ? num(walls->clear(a, b)) : "-");
    }

    error.clear();
    const auto missing = scene::load_camera_walls(dir / "none.glb", error);
    text +=
        std::format("missing {} '{}'\n", missing != nullptr, replaced(error, dir.string(), "DIR"));
    write_text(dir / "broken.glb", "{not gltf");
    error.clear();
    const auto broken = scene::load_camera_walls(dir / "broken.glb", error);
    text +=
        std::format("broken {} '{}'\n", broken != nullptr, replaced(error, dir.string(), "DIR"));
    fs::remove_all(dir);
    pin("camera walls", text, kCameraWallsPin);
}

// ---- repair_mesh_winding ----

// A vertex at `p`, its normal `n`.
scene::Vertex vertex(renderer::Vec3 p, renderer::Vec3 n = {0, 0, 1}) {
    scene::Vertex v{};

    std::copy(p.begin(), p.end(), v.position);
    std::copy(n.begin(), n.end(), v.normal);

    return v;
}

// The count repaired and the indices after, as text.
std::string winding(std::span<const scene::Vertex> vertices, std::vector<std::uint32_t> indices) {
    const std::size_t repaired = scene::repair_mesh_winding(vertices, indices);
    std::string text = std::format("{}:", repaired);

    // Each index.
    for (const std::uint32_t index : indices) {
        text += std::format(" {}", index);
    }

    return text + "\n";
}

// The text the "mesh winding" pin expects.
constexpr std::string_view kMeshWindingPin = "0: 0 2 1 0 1 3 0 3 2 1 2 3\n"
                                             "1: 0 2 1 0 1 3 0 3 2 1 2 3\n"
                                             "4: 0 2 1 0 1 3 0 3 2 1 2 3\n"
                                             "2: 0 2 1 1 2 3\n"
                                             "1: 0 1 2 2 1 3\n"
                                             "0: 0 1 2 1 3 2\n"
                                             "0: 0 1 2 0 0 1 1 3 2\n"
                                             "0: 0 1 4\n"
                                             "0: 0 1 2 3\n"
                                             "0: 0 1 2 0 3 1 0 1 4\n"
                                             "0: 0 2 4 0 1 3 0 3 2 1 2 3\n"
                                             "0: 0 2 5 0 1 3 0 3 2 1 2 3\n"
                                             "2: 0 2 1 1 2 3 0 1 3 0 3 2\n";

// Returns the windings of open quads with normals down, up and sideways, of bad index lists,
// and of an edge three faces share, as text.
std::string open_surfaces_winding() {
    std::string text;

    // An open quad whose authored normals point down, then up.
    const std::vector<scene::Vertex> down{
        vertex({0, 0, 0}, {0, 0, -1}),
        vertex({1, 0, 0}, {0, 0, -1}),
        vertex({0, 1, 0}, {0, 0, -1}),
        vertex({1, 1, 0}, {0, 0, -1})
    };
    const std::vector<scene::Vertex> up{
        vertex({0, 0, 0}), vertex({1, 0, 0}), vertex({0, 1, 0}), vertex({1, 1, 0})
    };

    text += winding(down, {0, 1, 2, 1, 3, 2});
    text += winding(up, {0, 1, 2, 2, 3, 1});
    // Sideways normals: no evidence either way.
    const std::vector<scene::Vertex> side{
        vertex({0, 0, 0}, {1, 0, 0}),
        vertex({1, 0, 0}, {1, 0, 0}),
        vertex({0, 1, 0}, {1, 0, 0}),
        vertex({1, 1, 0}, {1, 0, 0})
    };

    text += winding(side, {0, 1, 2, 1, 3, 2});
    // A degenerate face, an index out of range and a count not a multiple of three.
    text += winding(up, {0, 1, 2, 0, 0, 1, 1, 3, 2});
    text += winding(up, {0, 1, 4});
    text += winding(up, {0, 1, 2, 3});
    // An edge three faces share (not a manifold), with normals down.
    const std::vector<scene::Vertex> fan{
        vertex({0, 0, 0}, {0, 0, -1}),
        vertex({1, 0, 0}, {0, 0, -1}),
        vertex({0, 1, 0}, {0, 0, -1}),
        vertex({0, -1, 0}, {0, 0, -1}),
        vertex({0, 0, 1}, {0, 0, -1})
    };

    text += winding(fan, {0, 1, 2, 0, 3, 1, 0, 1, 4});

    return text;
}

// Pins how the winding repair turns faces by their authored normals, and the cases it leaves.
void test_mesh_winding() {
    // A tetrahedron's corners.
    const std::vector<scene::Vertex> tetra{
        vertex({0, 0, 0}), vertex({1, 0, 0}), vertex({0, 1, 0}), vertex({0, 0, 1})
    };
    // Outward faces of it.
    const std::vector<std::uint32_t> outward{0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3};
    std::string text;

    text += winding(tetra, outward);
    text += winding(tetra, {0, 2, 1, 0, 3, 1, 0, 3, 2, 1, 2, 3});
    text += winding(tetra, {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2});
    text += open_surfaces_winding();
    // Duplicated corners (a seam) are one corner; a skinned copy at the same place is another.
    std::vector<scene::Vertex> seam = tetra;

    seam.push_back(vertex({1, 0, 0}));
    seam.push_back(vertex({1, 0, 0}));
    seam.back().joints[0] = 2;
    seam.back().weights[0] = 1;
    text += winding(seam, {0, 2, 4, 0, 1, 3, 0, 3, 2, 1, 2, 3});
    text += winding(seam, {0, 2, 5, 0, 1, 3, 0, 3, 2, 1, 2, 3});
    // A closed solid of four faces, two of them wound the wrong way.
    const std::vector<scene::Vertex> strip{
        vertex({0, 0, 0}), vertex({1, 0, 0}), vertex({0, 1, 0}), vertex({1, 1, 0.5f})
    };

    text += winding(strip, {0, 1, 2, 1, 2, 3, 0, 1, 3, 0, 2, 3});
    pin("mesh winding", text, kMeshWindingPin);
}

// ---- moby_shadows, moby_shadow_state and the pose they read (evaluate_moby) ----

// Where the test's RAM holds the moby, its class, skeleton, rest pose and two animation keys.
constexpr std::uint32_t kMoby = 0x100;
constexpr std::uint32_t kClass = 0x1000;
constexpr std::uint32_t kSkeleton = 0x1100;
constexpr std::uint32_t kRest = 0x1200;
constexpr std::uint32_t kKey = 0x2000;
constexpr std::uint32_t kTurnedKey = 0x2100;
constexpr std::uint32_t kFields = 0x40;  // Going Commando's animation fields
// The largest 16-bit fixed-point value, which stands for 1 in a key's quaternion.
constexpr std::int16_t kOne = 0x7FFF;

// Writes `value` at `at` in `memory`, byte for byte.
template <typename T>
void put(std::vector<std::uint8_t>& memory, std::uint32_t at, T value) {
    std::memcpy(memory.data() + at, &value, sizeof value);
}

// A key of two joints at `at`: joint 1 turned by the quaternion (0, 0, z, w).
void key(std::vector<std::uint8_t>& ram, std::uint32_t at, std::int16_t z, std::int16_t w) {
    put<float>(ram, at, 0.25f);
    put<std::uint16_t>(ram, at + 6, 1);
    put<std::uint16_t>(ram, at + 8, 16);
    put<std::uint16_t>(ram, at + 0xC, 16);
    put<std::int16_t>(ram, at + 0x10 + 6, kOne);
    put<std::int16_t>(ram, at + 0x18 + 4, z);
    put<std::int16_t>(ram, at + 0x18 + 6, w);
}

// A moby of a class of two joints, with a shadow block of a sphere on joint 1 and a capsule from
// joint 0 to joint 1, posed by its one key.
std::vector<std::uint8_t> shadow_moby() {
    std::vector<std::uint8_t> ram(0x4000, 0);

    put<std::uint32_t>(ram, kMoby + 0x24, kClass);
    ram[kClass + 0x08] = 2;
    ram[kClass + 0x0F] = 5;  // the shadow block's quadwords
    put<std::uint32_t>(ram, kClass + 0x14, kSkeleton);
    put<std::uint32_t>(ram, kClass + 0x18, kRest);

    // Identity bind matrices.
    for (std::uint32_t j = 0; j < 2; ++j) {
        // Each diagonal entry.
        for (std::uint32_t i = 0; i < 4; ++i) {
            put<float>(ram, kSkeleton + 0x40 * j + 0x14 * i, 1.0f);
        }
    }

    put<float>(ram, kRest + 0x10, 64.0f);
    key(ram, kKey, 0, kOne);
    key(ram, kTurnedKey, 0x5A82, 0x5A82);
    put<std::uint32_t>(ram, kMoby + kFields + 0x18, kKey);
    const std::uint32_t block = kSkeleton - 0x50;

    // The sphere: joint 1, eight segments, 100 units along x, radius 512.
    put<std::uint16_t>(ram, block + 2, 0x20);
    put<std::int32_t>(ram, block + 4, 1);
    put<std::int32_t>(ram, block + 8, 8);
    put<float>(ram, block + 0x10, 100.0f);
    put<float>(ram, block + 0x1C, 512.0f);
    // The capsule, last: joints 0 and 1, six segments then flat.
    ram[block + 0x20] = 1;
    ram[block + 0x21] = 1;
    put<std::uint16_t>(ram, block + 0x22, 0x30);
    put<std::uint16_t>(ram, block + 0x24, 0);
    put<std::uint16_t>(ram, block + 0x26, 1);
    put<std::int32_t>(ram, block + 0x28, 6);
    put<std::int32_t>(ram, block + 0x2C, 0);
    put<float>(ram, block + 0x3C, 256.0f);
    put<float>(ram, block + 0x48, 2048.0f);
    put<float>(ram, block + 0x4C, 128.0f);

    return ram;
}

// The capsules as text.
std::string capsules_text(const std::vector<renderer::ShadowCapsule>& capsules) {
    std::string text = std::format("{}", capsules.size());

    // Each capsule.
    for (const auto& c : capsules) {
        text += std::format(
            " | a {} b {} r {} {} seg {} {}",
            nums(c.a.data(), 3),
            nums(c.b.data(), 3),
            num(c.radius_a),
            num(c.radius_b),
            c.segments_a,
            c.segments_b
        );
    }

    return text + "\n";
}

// A pose's matrices as text.
std::string pose_text(const std::vector<openrac::assets::rac1::JointMatrix>& pose) {
    std::string text = std::format("{}", pose.size());

    // Each joint's rows.
    for (const auto& joint : pose) {
        text += " |";

        // Each row.
        for (const auto& row : joint) {
            text += " " + nums(row.data(), row.size());
        }
    }

    return text + "\n";
}

// The text the "moby shadows" pin expects.
constexpr std::string_view kMobyShadowsPin =
    "2 | 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 "
    "0.0000 0.0000 0.0000 1.0000 | 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 0.0000 "
    "0.0000 0.0000 1.0000 0.0000 64.0000 0.0000 0.0000 1.0000\n"
    "2 | 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 "
    "0.0000 0.0000 0.0000 1.0000 | 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 0.0000 "
    "0.0000 0.0000 1.0000 0.0000 64.0000 0.0000 0.0000 1.0000\n"
    "2 | a 10.3203 20.0000 30.0000 b 10.3203 20.0000 30.0000 r 1.0000 1.0000 seg 8 8 | a "
    "10.0000 20.0000 30.0000 b 10.1250 20.0000 34.0000 r 0.5000 0.2500 seg 6 0\n"
    "2 | a 10.1602 20.0000 30.0000 b 10.1602 20.0000 30.0000 r 0.5000 0.5000 seg 8 8 | a "
    "10.0000 20.0000 30.0000 b 10.0625 20.0000 32.0000 r 0.2500 0.1250 seg 6 0\n"
    "2 | 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 0.0000 0.0000 0.0000 1.0000 0.0000 "
    "0.0000 0.0000 0.0000 1.0000 | 0.7500 -0.6035 0.0000 0.0000 0.6035 0.7500 0.0000 0.0000 "
    "0.0000 0.0000 1.0000 0.0000 64.0000 0.0000 0.0000 1.0000\n"
    "2 | a 10.2715 19.8821 30.0000 b 10.2715 19.8821 30.0000 r 1.0000 1.0000 seg 8 8 | a "
    "10.0000 20.0000 30.0000 b 10.1250 20.0000 34.0000 r 0.5000 0.2500 seg 6 0\n"
    "2 | a 10.1250 19.8047 30.0000 b 10.1250 19.8047 30.0000 r 1.0000 1.0000 seg 8 8 | a "
    "10.0000 20.0000 30.0000 b 10.1250 20.0000 34.0000 r 0.5000 0.2500 seg 6 0\n"
    "2 | a 10.1250 19.8047 30.0000 b 10.1250 19.8047 30.0000 r 1.0000 1.0000 seg 8 8 | a "
    "10.0000 20.0000 30.0000 b 10.1250 20.0000 34.0000 r 0.5000 0.2500 seg 6 0\n"
    "0\n"
    "0\n"
    "0\n"
    "0\n"
    "1 | a 10.0000 20.0000 30.0000 b 10.1250 20.0000 34.0000 r 0.5000 0.2500 seg 6 0\n"
    "0\n"
    "0\n"
    "0\n"
    "0\n"
    "0\n"
    "0\n";

// Pins a moby's shadow proxies from its posed joints, and the records it leaves out.
void test_moby_shadows() {
    scene::set_moby_anim_fields(kFields);
    std::vector<std::uint8_t> ram = shadow_moby();
    renderer::Mat4 model = renderer::identity();
    std::string text;

    model[0] = model[5] = model[10] = 2;
    model[12] = 10;
    model[13] = 20;
    model[14] = 30;
    text += pose_text(scene::moby_pose_matrices(ram, kMoby));
    text += pose_text(scene::moby_palette(ram, kMoby));
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    text += capsules_text(scene::moby_shadows(ram, kMoby, model, 0.5f));
    scene::AnimKeys keys;

    keys.a = kKey;
    keys.b = kTurnedKey;
    keys.t = 0.5f;
    text += pose_text(scene::moby_pose_matrices(ram, kMoby, keys));
    text += capsules_text(scene::moby_shadows(ram, kMoby, model, 1.0f, &keys));
    keys.t = 1.0f;
    text += capsules_text(scene::moby_shadows(ram, kMoby, model, 1.0f, &keys));
    // The moby's own key turned.
    put<std::uint32_t>(ram, kMoby + kFields + 0x18, kTurnedKey);
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    put<std::uint32_t>(ram, kMoby + kFields + 0x18, kKey);

    // Proxy scales out of range.
    for (const float scale : {0.0f, 1.5f, -1.0f, std::nanf("")}) {
        text += capsules_text(scene::moby_shadows(ram, kMoby, model, scale));
    }

    // A sphere on a joint the class lacks is left out.
    put<std::int32_t>(ram, kSkeleton - 0x50 + 4, 7);
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    put<std::int32_t>(ram, kSkeleton - 0x50 + 4, 1);
    // A corrupt record, no shadow block, no class, no key, a moby past RAM.
    ram[kSkeleton - 0x50] = 2;
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    ram[kSkeleton - 0x50] = 0;
    ram[kClass + 0x0F] = 0;
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    ram[kClass + 0x0F] = 0x20;
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    ram[kClass + 0x0F] = 5;
    put<std::uint32_t>(ram, kMoby + kFields + 0x18, 0);
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    put<std::uint32_t>(ram, kMoby + kFields + 0x18, kKey);
    put<std::uint32_t>(ram, kMoby + 0x24, 0);
    text += capsules_text(scene::moby_shadows(ram, kMoby, model));
    text += capsules_text(scene::moby_shadows(ram, 0x3FF0, model));
    pin("moby shadows", text, kMobyShadowsPin);
}

// Ratchet & Clank's moby with its slab, as MobyProc leaves it.
std::vector<std::uint8_t> slab_moby() {
    constexpr std::uint32_t kAt = 0x1000;
    constexpr std::uint32_t kDirections = 0x2000;
    std::vector<std::uint8_t> ram(0x3000);

    put<float>(ram, kAt + 0x00, 240.0f * 1024);
    put<float>(ram, kAt + 0x04, 190.0f * 1024);
    put<float>(ram, kAt + 0x08, 128.5f * 1024);
    put<float>(ram, kAt + 0x0C, 1.0f * 1024);
    put<std::uint16_t>(ram, kAt + 0x34, 0x4416);
    ram[kAt + 0x7F] = 64;
    put<float>(ram, kAt + 0x84, 127.5f);
    put<float>(ram, kAt + 0x88, 128.25f);
    ram[kAt + 0xBD] = 1;
    put<float>(ram, kDirections + 0x10, -0.4f);
    put<float>(ram, kDirections + 0x14, 0.4f);
    put<float>(ram, kDirections + 0x18, -0.82f);
    put<float>(ram, kDirections + 0x20, 0.0f);
    put<float>(ram, kDirections + 0x28, 0.5f);

    return ram;
}

// A slab state as text.
std::string slab_text(const scene::MobyShadowState& s) {
    return std::format(
        "enabled {} index {} heights {} {} scale {} extrusion {}\n",
        s.enabled,
        s.direction_index,
        num(s.heights[0]),
        num(s.heights[1]),
        num(s.scale),
        nums(s.extrusion.data(), 3)
    );
}

// The text the "moby shadow state" pin expects.
constexpr std::string_view kMobyShadowStatePin =
    "enabled true index 1 heights 127.5000 128.2500 scale 1.0000 extrusion -401.5287 401.5287 "
    "-823.1339\n"
    "enabled true index 1 heights 127.5000 128.2500 scale 1.0000 extrusion -401.5287 401.5287 "
    "-823.1339\n"
    "enabled true index 1 heights 127.5000 128.2500 scale 1.0000 extrusion -401.5287 401.5287 "
    "-823.1339\n"
    "enabled true index 1 heights 127.5000 128.2500 scale 0.1875 extrusion -401.5287 401.5287 "
    "-823.1339\n"
    "enabled false index 1 heights 127.5000 128.2500 scale 0.0000 extrusion -401.5287 401.5287 "
    "-823.1339\n"
    "enabled false index 0 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 0 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 0 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 4 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 2 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 0 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 1 heights 129.0000 128.2500 scale 0.0000 extrusion 0.0000 0.0000 "
    "0.0000\n"
    "enabled false index 1 heights -1.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 1 heights 127.5000 128.2500 scale 0.0000 extrusion 0.0000 0.0000 "
    "0.0000\n"
    "enabled false index 0 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n"
    "enabled false index 1 heights 0.0000 0.0000 scale 0.0000 extrusion 0.0000 0.0000 0.0000\n";

// Pins Ratchet & Clank's shadow slab: its fade with depth, its mode bits, directions and heights,
// and the records it rejects.
void test_moby_shadow_state() {
    constexpr std::uint32_t kAt = 0x1000;
    constexpr std::uint32_t kDirections = 0x2000;
    std::string text;

    // A camera at the origin looking down -z, `depth` above the moby.
    const auto view_at = [](float depth) {
        renderer::Mat4 view = renderer::identity();

        view[14] = -depth;

        return view;
    };

    // The fade at several view depths.
    for (const float depth : {0.0f, 128.0f, 160.0f, 189.0f, 200.0f}) {
        text += slab_text(scene::moby_shadow_state(slab_moby(), kAt, kDirections, view_at(depth)));
    }

    std::vector<std::uint8_t> ram = slab_moby();

    const auto state = [&] {
        return slab_text(scene::moby_shadow_state(ram, kAt, kDirections, view_at(128.0f)));
    };

    // Mode bits: no 0x400, then 0x800, then 0x1.
    put<std::uint16_t>(ram, kAt + 0x34, 0x4016);
    text += state();
    put<std::uint16_t>(ram, kAt + 0x34, 0x4C16);
    text += state();
    put<std::uint16_t>(ram, kAt + 0x34, 0x4417);
    text += state();
    put<std::uint16_t>(ram, kAt + 0x34, 0x4416);
    // Direction slots: 4 (none), 2 (pointing up), 0 (zero).
    ram[kAt + 0xBD] = 4;
    text += state();
    ram[kAt + 0xBD] = 2;
    text += state();
    ram[kAt + 0xBD] = 0;
    text += state();
    ram[kAt + 0xBD] = 1;
    // Heights upside down, then a top at zero.
    put<float>(ram, kAt + 0x84, 129.0f);
    text += state();
    put<float>(ram, kAt + 0x84, -1.0f);
    put<float>(ram, kAt + 0x88, 0.0f);
    text += state();
    put<float>(ram, kAt + 0x84, 127.5f);
    put<float>(ram, kAt + 0x88, 128.25f);
    // A negative radius, a moby too near the end of RAM, a direction table past it.
    put<float>(ram, kAt + 0x0C, -10.0f * 1024);
    text += state();
    put<float>(ram, kAt + 0x0C, 1.0f * 1024);
    text += slab_text(scene::moby_shadow_state(ram, 0x2F80, kDirections, view_at(128.0f)));
    text += slab_text(scene::moby_shadow_state(ram, kAt, 0x2FF0, view_at(128.0f)));
    pin("moby shadow state", text, kMobyShadowStatePin);
}

// ---- preview_mesh ----

// A preview mesh, or its error, as text.
std::string preview_text(const openrac::Result<scene::PreviewMesh>& result) {
    // The error alone.
    if (!result) {
        return std::format("error '{}'\n", result.error().message);
    }

    const scene::PreviewMesh& mesh = *result;

    std::string text = std::format(
        "parts {} source {} vertices {} images {} bones {} pose {} pivot {} radius {}\n",
        mesh.parts.size(),
        mesh.source.size(),
        mesh.vertices.size(),
        mesh.images.size(),
        mesh.bones.size(),
        mesh.bone_pose.size(),
        nums(mesh.pivot.data(), 3),
        num(mesh.radius)
    );

    // Each part.
    for (const scene::PreviewPart& part : mesh.parts) {
        text += std::format(
            "  part '{}' image {} emission {} first {} count {} source {} {} {}\n",
            part.material.name,
            part.material.image,
            part.material.emission_image,
            part.first,
            part.count,
            part.source_material,
            part.source_image,
            part.source_emission
        );
    }

    std::string vertices;

    // Every posed vertex, rounded.
    for (const scene::Vertex& v : mesh.vertices) {
        vertices +=
            std::format("{} {} {}|", nums(v.position, 3), nums(v.normal, 3), nums(v.colour, 4));
    }

    // Each bone's pose.
    for (const renderer::Mat4& m : mesh.bone_pose) {
        vertices += nums(m.data(), 16) + "|";
    }

    return text + std::format("  posed {}\n", text_hash(vertices));
}

// The text the "preview mesh" pin expects.
constexpr std::string_view kPreviewMeshPin =
    "parts 1 source 6 vertices 6 images 1 bones 0 pose 0 pivot 0.5000 0.5000 0.0000 radius "
    "0.7071\n"
    "  part 'metal_chrome' image 0 emission -1 first 0 count 6 source 0 0 -1\n"
    "  posed d084228ea201f981\n"
    "parts 1 source 6 vertices 6 images 1 bones 0 pose 0 pivot 0.5000 0.5000 0.0000 radius "
    "0.7071\n"
    "  part 'leaf' image -1 emission 0 first 0 count 6 source 2 -1 1\n"
    "  posed d084228ea201f981\n"
    "parts 1 source 6 vertices 6 images 0 bones 0 pose 0 pivot -1.0000 1.0000 0.0000 radius "
    "1.4142\n"
    "  part 'lost' image -1 emission -1 first 0 count 6 source 5 -1 -1\n"
    "  posed 269c87dea5ed719b\n"
    "parts 1 source 6 vertices 6 images 1 bones 0 pose 0 pivot 0.5000 0.5000 0.0000 radius "
    "0.7071\n"
    "  part 'pane' image 0 emission -1 first 0 count 6 source 3 2 -1\n"
    "  posed 91345207f41f3561\n"
    "error 'selected object has no previewable triangles'\n"
    "parts 11 source 64 vertices 64 images 3 bones 0 pose 0 pivot 0.0000 4.5000 1.5000 radius "
    "6.2048\n"
    "  part 'metal_chrome' image 0 emission -1 first 0 count 6 source 0 0 -1\n"
    "  part 'glass_sheet' image -1 emission -1 first 6 count 6 source 1 -1 -1\n"
    "  part 'leaf' image -1 emission 1 first 12 count 6 source 2 -1 1\n"
    "  part 'pane' image 2 emission -1 first 18 count 6 source 3 2 -1\n"
    "  part 'hull' image 2 emission -1 first 24 count 6 source 4 2 -1\n"
    "  part 'lost' image -1 emission -1 first 30 count 6 source 5 -1 -1\n"
    "  part 'tiled' image 1 emission -1 first 36 count 6 source 6 1 -1\n"
    "  part '' image 0 emission -1 first 42 count 6 source 7 0 -1\n"
    "  part 'pane' image 2 emission -1 first 48 count 6 source 3 2 -1\n"
    "  part '' image -1 emission -1 first 54 count 6 source 8 -1 -1\n"
    "  part '' image -1 emission -1 first 60 count 4 source 8 -1 -1\n"
    "  posed 8b300941f0dccef3\n"
    "parts 11 source 64 vertices 64 images 3 bones 0 pose 0 pivot 0.0000 4.5000 0.0000 radius "
    "6.0208\n"
    "  part 'metal_chrome' image 0 emission -1 first 0 count 6 source 0 0 -1\n"
    "  part 'glass_sheet' image -1 emission -1 first 6 count 6 source 1 -1 -1\n"
    "  part 'leaf' image -1 emission 1 first 12 count 6 source 2 -1 1\n"
    "  part 'pane' image 2 emission -1 first 18 count 6 source 3 2 -1\n"
    "  part 'hull' image 2 emission -1 first 24 count 6 source 4 2 -1\n"
    "  part 'lost' image -1 emission -1 first 30 count 6 source 5 -1 -1\n"
    "  part 'tiled' image 1 emission -1 first 36 count 6 source 6 1 -1\n"
    "  part '' image 0 emission -1 first 42 count 6 source 7 0 -1\n"
    "  part 'pane' image 2 emission -1 first 48 count 6 source 3 2 -1\n"
    "  part '' image -1 emission -1 first 54 count 6 source 8 -1 -1\n"
    "  part '' image -1 emission -1 first 60 count 4 source 8 -1 -1\n"
    "  posed 8cca5e1c9fcfe3ab\n"
    "error 'selected object no longer has a valid model'\n"
    "error 'selected object no longer has a valid model'\n"
    "parts 11 source 64 vertices 64 images 3 bones 2 pose 2 pivot 5.7500 4.5000 1.5000 radius "
    "10.8426\n"
    "  part 'metal_chrome' image 0 emission -1 first 0 count 6 source 0 0 -1\n"
    "  part 'glass_sheet' image -1 emission -1 first 6 count 6 source 1 -1 -1\n"
    "  part 'leaf' image -1 emission 1 first 12 count 6 source 2 -1 1\n"
    "  part 'pane' image 2 emission -1 first 18 count 6 source 3 2 -1\n"
    "  part 'hull' image 2 emission -1 first 24 count 6 source 4 2 -1\n"
    "  part 'lost' image -1 emission -1 first 30 count 6 source 5 -1 -1\n"
    "  part 'tiled' image 1 emission -1 first 36 count 6 source 6 1 -1\n"
    "  part '' image 0 emission -1 first 42 count 6 source 7 0 -1\n"
    "  part 'pane' image 2 emission -1 first 48 count 6 source 3 2 -1\n"
    "  part '' image -1 emission -1 first 54 count 6 source 8 -1 -1\n"
    "  part '' image -1 emission -1 first 60 count 4 source 8 -1 -1\n"
    "  posed 776978d23aec91f6\n"
    "error 'selected object's displayed joint palette is incomplete'\n"
    "parts 11 source 64 vertices 64 images 3 bones 2 pose 2 pivot 0.0000 4.5000 1.5000 radius "
    "6.2048\n"
    "  part 'metal_chrome' image 0 emission -1 first 0 count 6 source 0 0 -1\n"
    "  part 'glass_sheet' image -1 emission -1 first 6 count 6 source 1 -1 -1\n"
    "  part 'leaf' image -1 emission 1 first 12 count 6 source 2 -1 1\n"
    "  part 'pane' image 2 emission -1 first 18 count 6 source 3 2 -1\n"
    "  part 'hull' image 2 emission -1 first 24 count 6 source 4 2 -1\n"
    "  part 'lost' image -1 emission -1 first 30 count 6 source 5 -1 -1\n"
    "  part 'tiled' image 1 emission -1 first 36 count 6 source 6 1 -1\n"
    "  part '' image 0 emission -1 first 42 count 6 source 7 0 -1\n"
    "  part 'pane' image 2 emission -1 first 48 count 6 source 3 2 -1\n"
    "  part '' image -1 emission -1 first 54 count 6 source 8 -1 -1\n"
    "  part '' image -1 emission -1 first 60 count 4 source 8 -1 -1\n"
    "  posed 63508d2ffa8fbce7\n"
    "error 'selected model has an invalid material or index range'\n"
    "error 'selected model has an invalid material or index range'\n"
    "error 'selected model has an invalid vertex index'\n";

// Returns the previews of `moby` skinned with two bones, posed by a palette, by a palette too
// short and by none, as text; leaves `moby` without a palette.
std::string skinned_previews(
    const scene::LevelData& level, const scene::PickHit& hit, scene::Instance& moby
) {
    std::string text;

    // Skinned: two bones, the first vertices on joint 1, posed by palette entries 1 and 2.
    scene::LevelData skinned = level;

    skinned.models[0].bones.resize(2);
    skinned.models[0].bones[1].bind[13] = 4;

    // The first four vertices.
    for (std::size_t i = 0; i < 4; ++i) {
        skinned.vertices[i].joints[0] = 1;
        skinned.vertices[i].weights[0] = 0.75f;
        skinned.vertices[i].weights[1] = 0.25f;
    }

    std::array<renderer::Mat4, 3> palette{
        renderer::identity(), renderer::identity(), renderer::identity()
    };

    palette[2][12] = 10;
    palette[2][0] = 0;
    palette[2][1] = 1;
    palette[2][4] = -1;
    palette[2][5] = 0;
    moby.palette = 1;
    text += preview_text(scene::preview_mesh(skinned, hit, moby, palette));
    text += preview_text(scene::preview_mesh(skinned, hit, moby, std::span(palette).first(2)));
    moby.palette = -1;
    text += preview_text(scene::preview_mesh(skinned, hit, moby, {}));

    return text;
}

// Pins the studio's preview mesh of terrain, mobys, and flat and skinned instances.
void test_preview_mesh() {
    const fs::path dir = fresh_folder("preview");
    std::string error;
    scene::LevelData level;
    std::string text;

    write_material_level(dir);
    CHECK(scene::load_level(dir, level, error));
    const scene::Instance terrain =
        level.instances[static_cast<std::size_t>(scene::Layer::Terrain)].at(0);
    scene::PickHit hit;

    // One terrain fragment, each in turn.
    for (const unsigned primitive : {0u, 2u, 5u, 8u, 99u}) {
        hit.primitive = primitive;
        text += preview_text(scene::preview_mesh(level, hit, terrain, {}));
    }

    // A moby: every primitive, tinted, scaled and moved.
    scene::Instance moby = terrain;

    hit.layer = scene::Layer::Mobys;
    moby.tint = {0.5f, 1, 2, 0.25f};
    moby.matrix[0] = 2;
    moby.matrix[5] = 3;
    moby.matrix[12] = 100;
    text += preview_text(scene::preview_mesh(level, hit, moby, {}));
    // A flat instance: its normals have no transform.
    moby.matrix[10] = 0;
    text += preview_text(scene::preview_mesh(level, hit, moby, {}));
    moby.matrix[10] = 1;
    // A model the instance does not have, and one past the level's.
    moby.model = 1;
    text += preview_text(scene::preview_mesh(level, hit, moby, {}));
    hit.model = 5;
    moby.model = 5;
    text += preview_text(scene::preview_mesh(level, hit, moby, {}));
    hit.model = 0;
    moby.model = 0;
    text += skinned_previews(level, hit, moby);
    // A primitive whose material or indices are past the level's.
    scene::LevelData broken = level;

    broken.models[0].primitives[1].material = 99;
    text += preview_text(scene::preview_mesh(broken, hit, moby, {}));
    broken = level;
    broken.models[0].primitives[1].index_count = 100'000;
    text += preview_text(scene::preview_mesh(broken, hit, moby, {}));
    broken = level;
    broken.indices[3] = 100'000;
    text += preview_text(scene::preview_mesh(broken, hit, moby, {}));
    fs::remove_all(dir);
    pin("preview mesh", text, kPreviewMeshPin);
}

// ---- write_png_later ----

// The text the "write png later" pin expects.
constexpr std::string_view kWritePngLaterPin = "plain true\n"
                                               "text true\n"
                                               "bad true\n"
                                               "missing false\n"
                                               "last true\n"
                                               "plain.png 86 a7d834e79ad3c822\n"
                                               "text.png 145 18602ed846defb26\n"
                                               "bad keyword.png 86 a7d834e79ad3c822\n"
                                               "quiet.png 70 32eaae63934da755\n"
                                               "last.png 70 b4243e768aaaef87\n";

// Returns the size and hash of each file the writer saved in `dir`, as text.
std::string png_files_text(const fs::path& dir) {
    std::string text;

    // Each file's bytes.
    for (const char* name : {"plain.png", "text.png", "bad keyword.png", "quiet.png", "last.png"}) {
        std::ifstream in(dir / name, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(in), {}};

        text += std::format("{} {} {}\n", name, bytes.size(), text_hash(bytes));
    }

    return text;
}

// Pins the screenshot writer: the files it saves in the background and their bytes.
void test_write_png_later() {
    const fs::path dir = fresh_folder("png");
    std::mutex lock;
    std::condition_variable wake;
    std::vector<std::string> done;

    const auto report = [&](const std::string& name) {
        return [&, name](bool ok) {
            const std::lock_guard held(lock);

            done.push_back(std::format("{} {}", name, ok));
            wake.notify_one();
        };
    };
    std::vector<std::uint8_t> rgba(std::size_t{3} * 2 * 4);

    // A ramp of bytes.
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        rgba[i] = static_cast<std::uint8_t>(i * 11);
    }

    scene::write_png_later(
        (dir / "plain.png").string(), 3, 2, rgba, "plain written", report("plain")
    );
    scene::write_png_later(
        (dir / "text.png").string(),
        3,
        2,
        rgba,
        "text written",
        report("text"),
        {{"Title", "OpenRAC"}, {"Comment", "pinned"}}
    );
    scene::write_png_later(
        (dir / "bad keyword.png").string(), 3, 2, rgba, "bad written", report("bad"), {{" x", "y"}}
    );
    scene::write_png_later(
        (dir / "missing" / "no.png").string(), 3, 2, rgba, "never", report("missing")
    );
    scene::write_png_later((dir / "quiet.png").string(), 1, 1, {1, 2, 3, 4}, "quiet written");
    scene::write_png_later((dir / "last.png").string(), 1, 1, {5, 6, 7, 8}, "", report("last"));
    {
        std::unique_lock held(lock);

        wake.wait_for(held, std::chrono::seconds(30), [&] { return done.size() == 5; });
    }

    std::string text;

    // In the order written.
    for (const std::string& line : done) {
        text += line + "\n";
    }

    text += png_files_text(dir);

    fs::remove_all(dir);
    pin("write png later", text, kWritePngLaterPin);
}

// ---- vendor_preview.h ----

// The text the "vendor preview" pin expects.
constexpr std::string_view kVendorPreviewPin =
    "67583 x -3.2500 y 0.0000 size 0.6249 pitch -26.0000 yaw -90.0000 roll 263.0000 spin true "
    "pivot 0.1235 0.0000 0.0000 true\n"
    "2047 x 4.7500 y -2.7500 size 0.4815 pitch -59.5000 yaw -94.0000 roll 17.0000 spin true "
    "pivot 0.0000 0.0000 0.0000 false\n"
    "37 x 32.5000 y 21.5000 size 1.9736 pitch 0.0000 yaw 0.0000 roll 0.0000 spin true pivot "
    "0.0000 0.0000 0.0000 false\n"
    "123456 x 0.0000 y 0.0000 size 1.0000 pitch 0.0000 yaw 0.0000 roll 0.0000 spin true pivot "
    "0.0000 0.0000 0.0000 false\n"
    "class 1134\n";

// Pins the vendor display adjustments of each reward and display.
void test_vendor_preview() {
    namespace vendor = scene::vendor_preview;
    std::string text;

    // The other game's reward in the middle display, the same at the side, a plain one, one with
    // no entry.
    for (const int id :
         {vendor::key(vendor::other_game_visual, true),
          vendor::other_game_visual,
          vendor::key(37, false),
          123'456}) {
        const vendor::Adjustment a = vendor::get(id);

        text += std::format(
            "{} x {} y {} size {} pitch {} yaw {} roll {} spin {} pivot {} {} {} {}\n",
            id,
            num(a.x),
            num(a.y),
            num(a.size),
            num(a.pitch),
            num(a.yaw),
            num(a.roll),
            a.spin,
            num(a.pivot_x),
            num(a.pivot_y),
            num(a.pivot_z),
            a.pivot_enabled
        );
    }

    text += std::format("class {}\n", vendor::model_class(vendor::other_game_visual));
    pin("vendor preview", text, kVendorPreviewPin);
}

// Runs the pins in order, with stdout unbuffered so a crash keeps what was printed.
int run_tests() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    test_atmosphere_and_lights();
    test_level_materials();
    test_level_packs();
    test_level_placements();
    test_skinned_preview();
    test_camera_walls();
    test_mesh_winding();
    test_moby_shadows();
    test_moby_shadow_state();
    test_preview_mesh();
    test_write_png_later();
    test_vendor_preview();

    return openrac::test::result();
}

}  // namespace

// Runs the pins; an exception from any of them fails the program with its message.
int main() {
    // A throw from a pin or a file operation becomes a failed test, not a crash.
    try {
        return run_tests();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "scene_pin: %s\n", failure.what());
        return 1;
    } catch (...) {
        std::fputs("scene_pin: unknown exception\n", stderr);
        return 1;
    }
}
