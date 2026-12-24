// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level viewer on a synthetic level written by the test itself, in the
// shape the editor's port export writes (manifest.json, placements.json,
// glTF meshes, PNG textures): the JSON reader, the loader, and, where an
// OpenGL context can be made, one frame drawn and its pixels checked.
//
//   viewer_test DIR    writes the level into DIR (replacing it)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stb_image_write.h>
#include <string>
#include <vector>

#include "check.h"
#include "common/json.h"
#include "enhanced/viewer/scene_lighting.h"
#include "game/rac1/game_state.h"
#include "game/rac1/gameplay_lighting.h"
#include "gpu_draw_reference.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/renderer.h"
#include "renderer_gl_context.h"
#include "scene/level.h"
#include "scene/level_renderer.h"
#include "viewer/camera.h"

namespace {

namespace fs = std::filesystem;
using namespace openrac;

// Returns a small PVS grid: two cells along x, each with a 128-byte mask (the first sets byte 0's
// bit 0, the second its bit 1), and `height` in the header's field at byte 4.
scene::Pvs pvs_fixture(unsigned height = 0) {
    scene::Pvs pvs;

    // The header and its z, y and x nodes, in 16-bit fields; the mask array starts at byte 32.
    pvs.grid.resize(32 + 256);
    auto put = [&](unsigned at, unsigned value) {
        pvs.grid[at] = static_cast<std::uint8_t>(value);
        pvs.grid[at + 1] = static_cast<std::uint8_t>(value >> 8);
    };
    put(0, 32);  // mask array
    put(4, height);
    put(6, 1);
    put(8, 3);  // z -> y node at 12
    put(12, 0);
    put(14, 1);
    put(16, 5);  // y -> x node at 20
    put(20, 0);
    put(22, 2);
    put(24, 0);
    put(26, 1);
    pvs.grid[32] = 1;
    pvs.grid[160] = 2;

    return pvs;
}

// Checks that the PVS selects each cell's mask, unions neighbours, and shows everything outside
// its grid or when the grid is broken.
void test_pvs_lookup() {
    auto pvs = pvs_fixture();
    auto a = pvs.select({0, 0, 0});
    auto b = pvs.select({4, 0, 0});

    CHECK(scene::Pvs::visible(a, 1));
    CHECK(!scene::Pvs::visible(a, 2));
    CHECK(!scene::Pvs::visible(b, 1));
    CHECK(scene::Pvs::visible(b, 2));
    CHECK(scene::Pvs::visible(a, scene::Pvs::kAlways));
    CHECK(scene::Pvs::visible(a, 0));
    CHECK(scene::Pvs::visible(a, 3));
    CHECK(scene::Pvs::visible(a, 0xff01));
    CHECK(pvs.select({-3.9f, 0, 0}) == a);  // truncate, never floor
    CHECK(pvs.select({8, 0, 0}) == b);      // neighbouring-cell union
    CHECK(pvs.select({400, 0, 0}) == scene::Pvs::all_visible());
    CHECK(pvs.select({NAN, 0, 0}) == scene::Pvs::all_visible());
    CHECK(pvs.select({INFINITY, 0, 0}) == scene::Pvs::all_visible());
    // Retail keeps the last mask outside the grid; before any cell, everything shows.
    auto follow = pvs_fixture();

    CHECK(follow.follow({400, 0, 0}) == scene::Pvs::all_visible());
    CHECK(follow.follow({4, 0, 0}) == b);
    CHECK(follow.follow({400, 0, 0}) == b);
    CHECK(follow.follow({NAN, 0, 0}) == b);
    CHECK(follow.follow({0, 0, 0}) == a);

    // A grid too short for its header or its first mask shows everything.
    for (const unsigned size : {0u, 7u, 31u, 33u}) {
        auto broken = pvs;

        broken.grid.resize(size);
        CHECK(broken.select({0, 0, 0}) == scene::Pvs::all_visible());
    }
}

// Checks that a PVS file is used only when its metadata names this game version.
void test_pvs_loader(const fs::path& dir) {
    // Identity is checked before any mapping is activated; absent metadata is
    // already covered by the normal loader fixture below.
    const auto pvs = pvs_fixture();
    std::ofstream grid(dir / "pvs.bin", std::ios::binary);

    grid.write(
        reinterpret_cast<const char*>(pvs.grid.data()),
        static_cast<std::streamsize>(pvs.grid.size())
    );
    grid.close();
    const auto metadata = [&](const char* version) {
        std::ofstream(dir / "pvs.json")
            << "{\"format\":1,\"game\":\"rac1\",\"version\":\"" << version
            << "\",\"level\":3,\"grid\":\"pvs.bin\",\"terrain\":[1]}";
    };
    scene::LevelData loaded;
    std::string error;

    metadata("ntsc");
    CHECK(scene::load_level(dir, loaded, error));
    CHECK(loaded.pvs.grid.empty());
    metadata("pal");
    CHECK(scene::load_level(dir, loaded, error));
    CHECK(loaded.pvs.grid == pvs.grid);
    fs::remove(dir / "pvs.json");
    fs::remove(dir / "pvs.bin");
}

// Returns `data` in base64, as a glTF data URI holds it.
std::string base64(const std::vector<std::uint8_t>& data) {
    static constexpr const char* kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;

    // Three bytes make four characters; a short last group is padded with '='.
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const std::uint32_t a = data[i];
        const std::uint32_t b = i + 1 < data.size() ? data[i + 1] : 0;
        const std::uint32_t c = i + 2 < data.size() ? data[i + 2] : 0;
        const std::uint32_t v = (a << 16) | (b << 8) | c;

        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
        out += i + 1 < data.size() ? kAlphabet[(v >> 6) & 63] : '=';
        out += i + 2 < data.size() ? kAlphabet[v & 63] : '=';
    }

    return out;
}

// Writes `text` to `path`, making its folders first.
void write_text(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// A square in the XY plane (Z up), side `size`, centred on the origin at
// height z, textured with `image` (a URI relative to the file).
void write_square(const fs::path& path, float size, float z, const std::string& image) {
    const float h = size / 2;
    const float positions[] = {-h, -h, z, h, -h, z, -h, h, z, h, h, z};
    const float normals[] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
    const float uvs[] = {0, 1, 1, 1, 0, 0, 1, 0};
    const std::uint32_t indices[] = {0, 1, 2, 1, 3, 2};
    std::vector<std::uint8_t> buffer;

    auto append = [&](const void* data, std::size_t bytes) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        buffer.insert(buffer.end(), p, p + bytes);
    };
    append(positions, sizeof(positions));
    append(normals, sizeof(normals));
    append(uvs, sizeof(uvs));
    append(indices, sizeof(indices));
    const std::string gltf =
        std::string(
            R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_materials_emissive_strength"],"scene":0,"scenes":[{"nodes":[0]}],)"
        )
        + R"("nodes":[{"name":"square","mesh":0}],)"
        + R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3,"material":0}]}],)"
        + R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}},"doubleSided":true,)"
        + R"("emissiveFactor":[0,0.25,0],"emissiveTexture":{"index":0},"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":2}}}],)"
        + R"("textures":[{"source":0}],"images":[{"uri":")" + image + R"("}],)" + R"("accessors":[)"
        + R"({"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[)"
        + std::to_string(-h) + "," + std::to_string(-h) + "," + std::to_string(z) + R"(],"max":[)"
        + std::to_string(h) + "," + std::to_string(h) + "," + std::to_string(z) + "]},"
        + R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
        + R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC2"},)"
        + R"({"bufferView":3,"componentType":5125,"count":6,"type":"SCALAR"}],)"
        + R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":48},)"
        + R"({"buffer":0,"byteOffset":96,"byteLength":32},{"buffer":0,"byteOffset":128,"byteLength":24}],)"
        + R"("buffers":[{"byteLength":152,"uri":"data:application/octet-stream;base64,)"
        + base64(buffer) + R"("}]})";
    write_text(path, gltf);
}

// Writes a 2 x 2 PNG of one opaque colour to `path`, making its folders first.
void write_png(const fs::path& path, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    fs::create_directories(path.parent_path());
    const std::uint8_t pixels[] = {r, g, b, 255, r, g, b, 255, r, g, b, 255, r, g, b, 255};

    stbi_write_png(path.string().c_str(), 2, 2, 4, pixels, 8);
}

// Writes the test's level into `dir`, replacing it: a red terrain square, a blue tie, a sky
// panorama, a moby box and a placement of an unknown class.
void write_level(const fs::path& dir) {
    fs::remove_all(dir);
    write_png(dir / "textures" / "terrain_0000.png", 220, 30, 30);
    write_png(dir / "textures" / "tie_0001.png", 30, 30, 220);
    write_png(dir / "sky.png", 80, 120, 200);
    write_square(dir / "terrain.glb.gltf", 20.0f, 0.0f, "textures/terrain_0000.png");
    write_square(dir / "ties" / "tie_5.gltf", 2.0f, 0.0f, "../textures/tie_0001.png");
    write_text(dir / "manifest.json", R"({
  "format": 4, "game": "rac1", "version": "pal", "level": 3,
  "terrain": "terrain.glb.gltf",
  "sky": {"background": [10, 20, 30], "mesh": null, "panorama": "sky.png"},
  "classes": {
    "tie": {"5": {"mesh": "ties/tie_5.gltf"}},
    "shrub": {},
    "moby": {"7": {"mesh": null, "scale": 0.25, "name": "crate"}}
  },
  "placements": "placements.json"
})");
    write_text(dir / "placements.json", R"({
  "format": 4,
  "ties": [{"index": 0, "class": 5, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,1,1], "draw_distance": 100}],
  "shrubs": [],
  "mobys": [{"index": 0, "class": 7, "matrix": [2,0,0,0, 0,2,0,0, 0,0,2,0, 6,6,0,1], "colour": [128, 128, 128]},
            {"index": 1, "class": 99, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]}]
})");
}

// Checks the shrubs' draw distances of a level in `dir` written from `manifest` with two shrub
// classes: raised to 16, to a billboard class's fade distance + 24, capped at 500.
void check_shrub_distances(const fs::path& dir, const std::string& manifest) {
    std::string error;

    // Shrubs: raised to 16, and to a billboard class's fade distance + 24; capped at 500.
    const fs::path shrubs = dir / "shrub-distances";

    write_level(shrubs);
    write_square(shrubs / "shrubs" / "shrub_6.gltf", 2.0f, 0.0f, "../textures/tie_0001.png");
    write_square(shrubs / "shrubs" / "shrub_7.gltf", 2.0f, 0.0f, "../textures/tie_0001.png");
    std::string with_shrubs = manifest;

    with_shrubs.replace(
        with_shrubs.find(R"("shrub": {})"),
        std::strlen(R"("shrub": {})"),
        R"("shrub": {"6": {"mesh": "shrubs/shrub_6.gltf", "billboard_fade": -1},
                    "7": {"mesh": "shrubs/shrub_7.gltf", "billboard_fade": 40}})"
    );
    write_text(shrubs / "manifest.json", with_shrubs);
    write_text(shrubs / "placements.json", R"({
  "format": 4,
  "ties": [{"index": 0, "class": 5, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,1,1], "draw_distance": 0}],
  "shrubs": [
    {"index": 0, "class": 6, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1], "draw_distance": 8},
    {"index": 1, "class": 6, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1], "draw_distance": 32},
    {"index": 2, "class": 7, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1], "draw_distance": 32},
    {"index": 3, "class": 6, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1], "draw_distance": 900}
  ],
  "mobys": []
})");
    scene::LevelData limited;

    CHECK(scene::load_level(shrubs, limited, error));
    CHECK(
        (limited.draw_distances[static_cast<std::size_t>(scene::Layer::Shrubs)]
         == std::vector<float>{16.0f, 32.0f, 64.0f, 500.0f})
    );
    CHECK(
        (limited.draw_distances[static_cast<std::size_t>(scene::Layer::Ties)]
         == std::vector<float>{0.0f})
    );  // never drawn by the game
}

// The ties' and shrubs' draw distances "Draw distance: Original" keeps to, as the game's loader
// and renderer leave them.
void test_draw_distances(const fs::path& dir) {
    const fs::path ties = dir / "tie-distances";

    write_level(ties);
    const std::string manifest = R"({
  "format": 4, "game": "rac1", "version": "pal", "level": 3,
  "terrain": "terrain.glb.gltf",
  "sky": {"background": [10, 20, 30], "mesh": null, "panorama": "sky.png"},
  "classes": {
    "tie": {"5": {"mesh": "ties/tie_5.gltf"}},
    "shrub": {},
    "moby": {}
  },
  "placements": "placements.json"
})";
    write_text(ties / "manifest.json", manifest);
    scene::LevelData level;
    std::string error;

    CHECK(scene::load_level(ties, level, error));
    // The tie's own (100, under the cap of 720); no shrub limits without the shrub classes'
    // billboard fades.
    CHECK(
        (level.draw_distances[static_cast<std::size_t>(scene::Layer::Ties)]
         == std::vector<float>{100.0f})
    );
    CHECK(level.draw_distances[static_cast<std::size_t>(scene::Layer::Shrubs)].empty());

    check_shrub_distances(dir, manifest);
}

// Checks that the JSON reader reads numbers, strings, booleans and null, and refuses broken text.
void test_json_reader() {
    using json::Value;
    Value v;
    std::string error;

    CHECK(
        json::parse(R"({"a": [1, 2.5e1, -3], "b": {"c": "xé\n"}, "t": true, "n": null})", v, error)
    );
    CHECK(v["a"].items().size() == 3);
    CHECK(v["a"][1].number() == 25.0);
    CHECK(v["a"][2].number() == -3.0);
    CHECK(v["b"]["c"].string() == "x\xc3\xa9\n");
    CHECK(v["t"].boolean());
    CHECK(v["n"].is_null());
    CHECK(v["missing"]["deeper"].is_null());
    CHECK(!json::parse("{\"a\": }", v, error));
    CHECK(!error.empty());
    CHECK(!json::parse("[1, 2", v, error));
    CHECK(!json::parse("[1] x", v, error));
}

// Checks the probe emission settings of a level in `ooze_dir` read into `ooze`: the vertex
// colour, the diffuse scale and the contrast, and that a bad contrast is refused.
void check_ooze_emission(const fs::path& ooze_dir, scene::LevelData& ooze, std::string& error) {
    write_level(ooze_dir);
    write_png(ooze_dir / "textures/terrain_0012.png", 80, 220, 30);
    write_square(ooze_dir / "terrain.glb.gltf", 20, 0, "textures/terrain_0012.png");
    write_text(ooze_dir / "manifest.json", R"({
          "format":4,"game":"rac1","version":"ntsc","level":10,
          "terrain":"terrain.glb.gltf","placements":"placements.json",
          "classes":{"tie":{"5":{"mesh":"ties/tie_5.gltf"}}}
        })");
    write_text(ooze_dir / "probe-emission.json", R"({
          "textures/terrain_0012.png":{"runtime_intensity":1,"vertex_colour":true,"diffuse_scale":0}
        })");
    CHECK(scene::load_level(ooze_dir, ooze, error));
    CHECK((ooze.materials[0].emission == scene::Vec3{1, 1, 1}));
    CHECK(ooze.materials[0].emission_vertex_colour);
    CHECK(ooze.materials[0].diffuse_scale == 0);
    CHECK(ooze.materials[0].emission_contrast == 1);
    write_text(ooze_dir / "probe-emission.json", R"({
          "textures/terrain_0012.png":{"runtime_intensity":1,"contrast":1.5}
        })");
    CHECK(scene::load_level(ooze_dir, ooze, error));
    CHECK(ooze.materials[0].emission_contrast == 1.5f);

    // A contrast out of range or of the wrong type is refused.
    for (const char* value : {"0", "4.1", "\"bad\"", "true"}) {
        write_text(
            ooze_dir / "probe-emission.json",
            std::string("{\"textures/terrain_0012.png\":{\"contrast\":") + value + "}}"
        );
        CHECK(!scene::load_level(ooze_dir, ooze, error));
    }
}

// Checks that the level in `ooze_dir`, read into `ooze`, keeps authored lighting and that a
// window texture of either kind keeps its own emission.
void check_ooze_windows(const fs::path& ooze_dir, scene::LevelData& ooze, std::string& error) {
    write_text(ooze_dir / "probe-emission.json", R"({
          "textures/terrain_0012.png":{"runtime_intensity":1,"vertex_colour":true,"diffuse_scale":0}
        })");
    CHECK(scene::load_level(ooze_dir, ooze, error));
    CHECK((ooze.materials[1].emission == scene::Vec3{0, .5f, 0}));
    const auto source_emission = ooze.materials[0].emission;
    write_text(ooze_dir / "probe-emission.json", R"({
          "textures/terrain_0012.png":{"runtime_intensity":1,"vertex_colour":true,"diffuse_scale":0,
            "preserve_authored_lighting":false}
        })");
    CHECK(scene::load_level(ooze_dir, ooze, error));
    CHECK(ooze.materials[0].emission == source_emission);

    // A window texture of either kind keeps its own emission.
    for (const char* window : {"textures/tie_0048.png", "textures/terrain_0059.png"}) {
        write_png(ooze_dir / window, 80, 220, 30);
        write_square(ooze_dir / "terrain.glb.gltf", 20, 0, window);
        write_text(
            ooze_dir / "probe-emission.json",
            std::string("{\"") + window + "\":{\"runtime_intensity\":1}}"
        );
        CHECK(scene::load_level(ooze_dir, ooze, error));
        CHECK(!ooze.materials[0].emission_vertex_colour);
        CHECK(ooze.materials[0].diffuse_scale == 1);
        CHECK(ooze.materials[0].emission == source_emission);
    }
}

// Checks that a lava surface of the level in `ooze_dir`, read into `ooze`, is baked with its
// texture's emission.
void check_ooze_lava(const fs::path& ooze_dir, scene::LevelData& ooze, std::string& error) {
    write_square(ooze_dir / "lava.gltf", 20, 0, "textures/probe_gaspar_lava.png");
    write_png(ooze_dir / "textures/probe_gaspar_lava.png", 255, 255, 255);
    write_text(ooze_dir / "manifest.json", R"({
          "format":4,"game":"rac1","version":"ntsc","level":9,
          "terrain":"terrain.glb.gltf","placements":"placements.json"
        })");
    write_text(
        ooze_dir / "probe-emission.json", R"({"surfaces":[{"mesh":"lava.gltf"}],
          "textures/probe_gaspar_lava.png":{"runtime_intensity":1,"vertex_colour":true,"diffuse_scale":0}})"
    );
    CHECK(scene::load_level(ooze_dir, ooze, error));
    CHECK(ooze.bake_surfaces.size() == 1);
    CHECK(ooze.instances[static_cast<std::size_t>(scene::Layer::Terrain)].size() == 1);
    const auto lava_model = ooze.bake_surfaces[0].model;
    const auto lava_material = ooze.models[lava_model].primitives[0].material;

    CHECK((ooze.materials[lava_material].emission == scene::Vec3{1, 1, 1}));
    CHECK(ooze.materials[lava_material].emission_vertex_colour);
    CHECK(ooze.materials[lava_material].diffuse_scale == 0);
}

// Checks which mobys of a level in `selection_dir`, read into `selected`, are baked static.
void check_bake_selection(
    const fs::path& selection_dir, scene::LevelData& selected, std::string& error
) {
    write_level(selection_dir);
    write_text(selection_dir / "manifest.json", R"({
          "format":4,"game":"rac1","version":"ntsc","level":3,
          "terrain":"terrain.glb.gltf","placements":"placements.json",
          "classes":{"moby":{
            "817":{"mesh":"ties/tie_5.gltf"},
            "1827":{"mesh":"ties/tie_5.gltf","bake_static":false},
            "500":{"mesh":null,"bake_static":true},
            "501":{"mesh":"ties/tie_5.gltf"}}}
        })");
    write_text(selection_dir / "placements.json", R"({"mobys":[
          {"class":817,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]},
          {"class":817,"bake_static":false,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]},
          {"class":1827,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]},
          {"class":1827,"bake_static":true,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]},
          {"class":500,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]},
          {"class":501,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]},
          {"class":501,"bake_static":false,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]}]})");
    CHECK(scene::load_level(selection_dir, selected, error));
    const auto& props = selected.instances[static_cast<std::size_t>(scene::Layer::Mobys)];

    CHECK(props.size() == 7);
    CHECK(props[0].bake_static && !props[0].stand_in);
    CHECK(!props[1].bake_static && !props[2].bake_static);
    CHECK(props[3].bake_static);
    CHECK(props[4].bake_static && props[4].stand_in);
    CHECK(!props[5].bake_static && !props[6].bake_static);
}

// Checks the probe emission settings of the level in `selection_dir`, read into `selected`, and
// that bad ones are refused.
void check_selection_emission(
    const fs::path& selection_dir, scene::LevelData& selected, std::string& error
) {
    const auto source_emission = selected.materials[0].emission;
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"runtime_intensity":4,"use_base_texture":false,"preserve_authored_lighting":true}
        })");
    CHECK(scene::load_level(selection_dir, selected, error));
    CHECK((selected.materials[0].emission == scene::Vec3{4, 4, 4}));
    write_text(selection_dir / "probe-emission.json", R"({"static_mobys":[501]})");
    CHECK(scene::load_level(selection_dir, selected, error));
    const auto& static_props = selected.instances[static_cast<std::size_t>(scene::Layer::Mobys)];

    CHECK(static_props[5].bake_static && !static_props[6].bake_static);
    write_text(selection_dir / "probe-emission.json", R"({"static_mobys":[-1]})");
    CHECK(!scene::load_level(selection_dir, selected, error));
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"runtime_intensity":4,"use_base_texture":false}
        })");
    CHECK(scene::load_level(selection_dir, selected, error));
    CHECK(selected.materials[0].emission_image == -1);
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"preserve_authored_lighting":true}
        })");
    CHECK(scene::load_level(selection_dir, selected, error));
    CHECK(selected.materials[0].emission == source_emission);
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"runtime_intensity":2,"texture":"textures/tie_0001.png"}
        })");
    CHECK(scene::load_level(selection_dir, selected, error));
    CHECK((selected.materials[0].emission == scene::Vec3{2, 2, 2}));
    CHECK(selected.materials[0].emission_image != selected.materials[0].image);
    // Bake intensity is absolute and does not alter the runtime glow.
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"runtime_intensity":2,"bake_intensity":4}
        })");
    CHECK(scene::load_level(selection_dir, selected, error));
    CHECK((selected.materials[0].emission == scene::Vec3{2, 2, 2}));
    CHECK(selected.materials[0].bake_intensity == 4);
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"bake_intensity":-1}
        })");
    CHECK(!scene::load_level(selection_dir, selected, error));
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"runtime_intensity":-1}
        })");
    CHECK(!scene::load_level(selection_dir, selected, error));
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"intensity":2}
        })");
    CHECK(!scene::load_level(selection_dir, selected, error));
    CHECK(error.find("runtime_intensity") != std::string::npos);
    write_text(selection_dir / "probe-emission.json", R"({
            "textures/terrain_0000.png":{"runtime_intensity":"invalid"}
        })");
    CHECK(!scene::load_level(selection_dir, selected, error));
}

// Checks that a model in `selection_dir` with its emission on a second texture coordinate set is
// refused.
void check_unsupported_emission(const fs::path& selection_dir, std::string& error) {
    write_square(selection_dir / "unsupported.gltf", 2, 0, "textures/tie_0001.png");
    const auto unsupported = selection_dir / "unsupported.gltf";
    std::ifstream input(unsupported);
    std::string source((std::istreambuf_iterator<char>(input)), {});

    input.close();
    const auto texture = source.find("\"emissiveTexture\":{\"index\":0}");

    CHECK(texture != std::string::npos);
    source.replace(
        texture,
        std::strlen("\"emissiveTexture\":{\"index\":0}"),
        "\"emissiveTexture\":{\"index\":0,\"texCoord\":1}"
    );
    write_text(unsupported, source);
    scene::LevelData unsupported_level;

    CHECK(!scene::load_model(unsupported, unsupported_level, error).has_value());
    CHECK(error.find("TEXCOORD_0") != std::string::npos);
}

// Checks that `dir`'s level loads into `level` with its models, instances, materials and lights.
void test_loader(const fs::path& dir, scene::LevelData& level) {
    std::string error;

    CHECK(scene::load_level(dir, level, error));

    // The loader's error is printed for the log, whether or not the CHECK above passed.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
    }

    CHECK(level.level == 3);
    CHECK(level.models.size() == 3);  // terrain, the tie class, the moby box
    CHECK(level.instances[static_cast<std::size_t>(scene::Layer::Terrain)].size() == 1);
    CHECK(level.instances[static_cast<std::size_t>(scene::Layer::Ties)].size() == 1);
    // The placement of an unknown class is left out.
    CHECK(level.instances[static_cast<std::size_t>(scene::Layer::Mobys)].size() == 1);
    CHECK(level.images.size() == 2);
    CHECK((level.materials[0].emission == scene::Vec3{0, .5f, 0}));
    CHECK(level.materials[0].emission_image == level.materials[0].image);
    CHECK(level.sky_panorama.width == 2 && level.sky_panorama.height == 2);
    CHECK(level.sky_panorama.pixels[0] == 80 && level.sky_panorama.pixels[2] == 200);
    CHECK(level.missing_images == 0);
    CHECK(level.vertices.size() == 4 + 4 + 24);
    CHECK(std::fabs(level.background[2] - 30.0f / 255.0f) < 1e-6f);
    const auto& moby = level.instances[static_cast<std::size_t>(scene::Layer::Mobys)][0];

    // A class without a mesh is a box, tinted by class; its scale is the
    // placement's alone (the class scale applies to meshes).
    CHECK(moby.tint[0] != 1.0f || moby.tint[1] != 1.0f || moby.tint[2] != 1.0f);
    CHECK(moby.matrix[0] == 2.0f && moby.matrix[12] == 6.0f);
    const auto& tie = level.instances[static_cast<std::size_t>(scene::Layer::Ties)][0];

    CHECK(tie.matrix[14] == 1.0f);
    CHECK(level.bounds_min[0] == -10.0f && level.bounds_max[0] >= 6.5f);
    const auto ooze_dir = dir / "orxon-ooze";
    scene::LevelData ooze;

    check_ooze_emission(ooze_dir, ooze, error);
    check_ooze_windows(ooze_dir, ooze, error);
    check_ooze_lava(ooze_dir, ooze, error);
    // The images: red terrain, blue tie.
    CHECK((level.images[0].texel(0, 0) & 0xFF) == 220);
    CHECK(((level.images[1].texel(1, 1) >> 16) & 0xFF) == 220);
    const auto selection_dir = dir / "bake-selection";
    scene::LevelData selected;

    check_bake_selection(selection_dir, selected, error);
    check_selection_emission(selection_dir, selected, error);
    check_unsupported_emission(selection_dir, error);
}

// A right triangle (legs 2) in the XY plane, facing +Z, of the colour `rgba`, textured with `image`
// (a URI relative to the file) when it is not empty.
void write_triangle(
    const fs::path& path, const std::array<float, 4>& rgba, const std::string& image
) {
    const float positions[] = {0, 0, 0, 2, 0, 0, 0, 2, 0};
    const float normals[] = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    const float uvs[] = {0, 1, 1, 1, 0, 0};
    const std::uint32_t indices[] = {0, 1, 2};
    std::vector<std::uint8_t> buffer;

    auto append = [&](const void* data, std::size_t bytes) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        buffer.insert(buffer.end(), p, p + bytes);
    };
    append(positions, sizeof(positions));
    append(normals, sizeof(normals));
    append(uvs, sizeof(uvs));
    append(indices, sizeof(indices));
    std::string material = R"({"pbrMetallicRoughness":{"baseColorFactor":[)"
                           + std::to_string(rgba[0]) + "," + std::to_string(rgba[1]) + ","
                           + std::to_string(rgba[2]) + "," + std::to_string(rgba[3]) + "]";

    // Only a textured triangle names its image.
    if (!image.empty()) {
        material += R"(,"baseColorTexture":{"index":0})";
    }

    material += "}}";
    std::string gltf = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)"
                       R"("nodes":[{"name":"prop","mesh":0}],)"
                       R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,)"
                       R"("TEXCOORD_0":2},"indices":3,"material":0}]}],)"
                       R"("materials":[)"
                       + material + "],";

    // Only a textured triangle carries the texture and image tables.
    if (!image.empty()) {
        gltf += R"("textures":[{"source":0}],"images":[{"uri":")" + image + R"("}],)";
    }

    gltf += R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)"
            R"("min":[0,0,0],"max":[2,2,0]},)"
            R"({"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},)"
            R"({"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"},)"
            R"({"bufferView":3,"componentType":5125,"count":3,"type":"SCALAR"}],)"
            R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
            R"({"buffer":0,"byteOffset":36,"byteLength":36},)"
            R"({"buffer":0,"byteOffset":72,"byteLength":24},)"
            R"({"buffer":0,"byteOffset":96,"byteLength":12}],)"
            R"("buffers":[{"byteLength":108,"uri":"data:application/octet-stream;base64,)"
            + base64(buffer) + R"("}]})";
    write_text(path, gltf);
}

// Returns a level of two grounds, one below the other, each a square of two triangles of two
// materials.
scene::LevelData base_level() {
    scene::LevelData level;

    // Two grounds, one below the other, each a square of two triangles.
    for (int ground = 0; ground < 2; ++ground) {
        const auto first = static_cast<std::uint32_t>(level.vertices.size());
        const float z = -1.0f - static_cast<float>(ground);

        // The square's four corners.
        for (const auto& p : {std::array<float, 2>{-4, -4}, {4, -4}, {-4, 4}, {4, 4}}) {
            scene::Vertex v{};

            v.position[0] = p[0];
            v.position[1] = p[1];
            v.position[2] = z;
            v.normal[2] = 1;
            std::fill(std::begin(v.colour), std::end(v.colour), 1.0f);
            v.light_slot = -1;
            level.vertices.push_back(v);
        }

        const auto firsts = static_cast<std::uint32_t>(level.indices.size());

        // The square's two triangles.
        for (const std::uint32_t i : {0u, 1u, 2u, 1u, 3u, 2u}) {
            level.indices.push_back(first + i);
        }

        level.materials.push_back({});
        level.materials.back().colour = {0.2f, 0.6f, 0.2f, 1.0f};
        level.materials.push_back({});
        level.materials.back().colour = {0.2f, 0.5f, 0.3f, 1.0f};
        scene::Model model;

        model.name = "ground";
        model.primitives.push_back({firsts, 3, 2 * ground});
        model.primitives.push_back({firsts + 3, 3, 2 * ground + 1});
        level.models.push_back(model);
        scene::Instance instance;

        instance.model = static_cast<std::uint32_t>(ground);
        level.instances[static_cast<std::size_t>(scene::Layer::Terrain)].push_back(instance);
    }

    return level;
}

// Returns the picture of `models` (their indices in `scene`), each at its own place, drawn by
// `renderer` into `frame`.
std::vector<std::uint8_t> props_picture(
    scene::LevelScene& scene,
    renderer::Renderer& renderer,
    renderer::FrameBuffer& frame,
    const std::vector<std::uint32_t>& models
) {
    std::vector<scene::Instance> live;

    // Each model in a row, 2.5 units apart.
    for (std::size_t i = 0; i < models.size(); ++i) {
        scene::Instance instance;

        instance.model = models[i];
        instance.matrix = renderer::translation({-3.0f + 2.5f * static_cast<float>(i), -1, 0});
        live.push_back(instance);
    }

    scene.set_instances(scene::Layer::Mobys, live);
    renderer::FrameInput input;

    input.camera.position = {0, 0, 4};
    input.camera.view = renderer::look_along(input.camera.position, {0, 0, -1}, {0, 1, 0});
    input.camera.projection = renderer::identity();
    input.camera.projection[0] = input.camera.projection[5] = .25f;
    input.camera.projection[10] = 2.f / 72;
    input.camera.projection[14] = 1;
    renderer.render(input, {frame.id(), 64, 64});

    return frame.read_rgba();
}

// Returns the pixels of an RGBA picture that are mostly one channel, to see that the props were
// drawn.
int count_channel(const std::vector<std::uint8_t>& rgba, std::size_t channel) {
    int n = 0;

    // Each RGBA pixel of the picture.
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const int c = rgba[i + channel];
        const int o1 = rgba[i + (channel + 1) % 3];
        const int o2 = rgba[i + (channel + 2) % 3];

        n += c > 150 && c > o1 + 80 && c > o2 + 80;
    }

    return n;
}

// Returns the reference picture: the first `n` of `props` read with the level, so they come before
// the scene's own copies.
std::vector<std::uint8_t> reference_picture(const std::array<fs::path, 3>& props, std::size_t n) {
    std::string error;
    scene::LevelData level = base_level();
    std::vector<std::uint32_t> models;

    // The first `n` props, read with the level.
    for (std::size_t i = 0; i < n; ++i) {
        const auto model = scene::load_model(props[i], level, error);

        CHECK(model.has_value());
        models.push_back(model.value_or(0));
    }

    renderer::Renderer renderer;
    scene::LevelScene scene;

    scene.lighting = false;
    CHECK(scene.upload(level, renderer.textures(), error));

    // Both layers the props and grounds are in.
    for (const auto layer : {scene::Layer::Terrain, scene::Layer::Mobys}) {
        renderer.add(std::make_unique<scene::LayerRenderer>(scene, layer), error);
    }

    CHECK(renderer.init(error));
    renderer::FrameBuffer frame;

    CHECK(frame.create(64, 64, error));
    const auto rgba = props_picture(scene, renderer, frame, models);

    frame.release();
    scene.release();
    renderer.release();

    return rgba;
}

// Checks that the model `prop` loaded without aligning the level first is refused.
void check_unaligned_models_refused(const fs::path& prop) {
    std::string error;
    scene::LevelData unaligned = base_level();
    renderer::Renderer other_renderer;
    scene::LevelScene other;

    CHECK(other.upload(unaligned, other_renderer.textures(), error));
    CHECK(scene::load_model(prop, unaligned, error).has_value());
    CHECK(!other.add_loaded_models(unaligned, other_renderer.textures(), error));
    CHECK(!error.empty());
    other.release();
    other_renderer.release();
}

// Checks that the same `props` added after upload, in two calls, draw the pictures `two` and
// `three` of the reference.
void check_added_props(
    const std::array<fs::path, 3>& props,
    const std::vector<std::uint8_t>& two,
    const std::vector<std::uint8_t>& three
) {
    std::string error;
    scene::LevelData level = base_level();
    renderer::Renderer renderer;
    scene::LevelScene scene;

    scene.lighting = false;
    CHECK(scene.upload(level, renderer.textures(), error));

    // Both layers the props and grounds are in.
    for (const auto layer : {scene::Layer::Terrain, scene::Layer::Mobys}) {
        renderer.add(std::make_unique<scene::LayerRenderer>(scene, layer), error);
    }

    CHECK(renderer.init(error));
    renderer::FrameBuffer frame;

    CHECK(frame.create(64, 64, error));
    // The scene has the level's two models and a copy of each in material order.
    CHECK(scene.model_count() == 4);
    // Models loaded without aligning the level first are refused.
    check_unaligned_models_refused(props[0]);
    // Nothing loaded: nothing to add, and nothing changes.
    scene.align_models(level);
    CHECK(level.models.size() == 4);
    CHECK(scene.add_loaded_models(level, renderer.textures(), error));
    CHECK(scene.model_count() == 4);
    std::vector<std::uint32_t> models;

    // The first two props added in one call.
    for (std::size_t i = 0; i < 2; ++i) {
        const auto model = scene::load_model(props[i], level, error);

        CHECK(model.has_value());
        models.push_back(model.value_or(0));
    }

    CHECK(models == (std::vector<std::uint32_t>{4, 5}));
    CHECK(scene.add_loaded_models(level, renderer.textures(), error));
    CHECK(scene.model_count() == 6);
    CHECK(props_picture(scene, renderer, frame, models) == two);
    // The draw has made groups for the first chunk's models, which the next call does not disturb.
    scene.align_models(level);
    const auto blue = scene::load_model(props[2], level, error);

    CHECK(blue.has_value() && *blue == 6);
    models.push_back(blue.value_or(0));
    CHECK(scene.add_loaded_models(level, renderer.textures(), error));
    CHECK(props_picture(scene, renderer, frame, models) == three);
    CHECK(props_picture(scene, renderer, frame, {models[0], models[1]}) == two);
    frame.release();
    scene.release();
    renderer.release();
}

// Models loaded into a level after its upload (LevelScene::add_loaded_models), as a mod's prop
// meshes are, draw as the same models read with the level before it: two grounds, each of two
// primitives (so upload keeps material-order copies of them after the level's own models, and a
// model added later has to be aligned past them), three props, one textured, added in two calls.
void test_added_models(const fs::path& dir) {
    const fs::path mods = dir / "added-models";

    fs::remove_all(mods);
    write_png(mods / "checker.png", 20, 220, 20);
    write_triangle(mods / "red.gltf", {0.9f, 0.1f, 0.1f, 1.0f}, "");
    write_triangle(mods / "checker.gltf", {1.0f, 1.0f, 1.0f, 1.0f}, "checker.png");
    write_triangle(mods / "blue.gltf", {0.1f, 0.1f, 0.9f, 1.0f}, "");
    const std::array<fs::path, 3> props{
        mods / "red.gltf", mods / "checker.gltf", mods / "blue.gltf"
    };
    const auto two = reference_picture(props, 2);
    const auto three = reference_picture(props, 3);

    // Red, and the checker's green; and with the third, blue as well.
    CHECK(count_channel(two, 0) > 20 && count_channel(two, 1) > 20 && count_channel(two, 2) == 0);
    CHECK(count_channel(three, 2) > 20 && two != three);

    // The same props added after upload, in two calls.
    check_added_props(props, two, three);
}

// What one drawn frame needs: the renderer, the scene, the frame, the camera and its input.
struct Rig {
    renderer::Renderer renderer;  // Draws the layers.
    scene::LevelScene scene;      // The level uploaded.
    renderer::FrameBuffer frame;  // The 128 x 128 picture.
    viewer::FlyCamera camera;     // The eye.
    renderer::FrameInput input;   // The frame's camera and clear colour.
    std::string error;            // The last failure's message.
};

// Checks the first frame of `level` looking straight down, the layers' draws, and that what the
// camera does not see is not drawn.
void check_first_frame(Rig& rig, const scene::LevelData& level) {
    // Looking straight down from 30 units: the terrain square fills the
    // middle, the tie sits on it at the centre, the sky colour round it.

    rig.camera.position = {0.0f, 0.0f, 30.0f};
    rig.camera.pitch = -1.55f;

    rig.input.camera.view = rig.camera.view();
    rig.input.camera.projection = rig.camera.projection(1.0f);
    rig.input.clear_colour = {level.background[0], level.background[1], level.background[2], 1.0f};
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    const std::vector<std::uint8_t> px = rig.frame.read_rgba();

    auto at = [&](int x, int y) {
        return &px[(static_cast<std::size_t>(y) * 128 + x) * 4];
    };
    const std::uint8_t* corner = at(2, 2);

    CHECK(corner[0] == 10 && corner[1] == 20 && corner[2] == 30);
    const std::uint8_t* terrain = at(64, 40);

    CHECK(terrain[0] > 150 && terrain[1] < 60 && terrain[2] < 60);
    const std::uint8_t* tie = at(64, 64);

    CHECK(tie[2] > 150 && tie[0] < 60);
    // Terrain, tie and moby each draw once. The mobys' glow pass leaves out primitives without a
    // glow face (moby-glow-skip, scene/moby_passes.h): this fixture has none, so it draws nothing.
    CHECK(rig.renderer.last_stats().draw_calls == 3);

    // Removing the moby layer removes its solid and glow submissions.
    rig.renderer.renderers()[static_cast<std::size_t>(scene::Layer::Mobys)]->enabled = false;
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 2);

    // What the camera does not see is not drawn: looking down far beside the level, the terrain,
    // the tie and the moby are all outside the picture.
    rig.renderer.renderers()[static_cast<std::size_t>(scene::Layer::Mobys)]->enabled = true;
    rig.camera.position = {500.0f, 0.0f, 30.0f};
    rig.input.camera.view = rig.camera.view();
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 0);
}

// Checks that the PVS rejects camera geometry in `baked`, a copy of the level it changes; returns
// the second tie it adds.
scene::Instance check_pvs(Rig& rig, scene::LevelData& baked) {
    baked.pvs = pvs_fixture(7);
    baked.models[baked.instances[1][0].model].primitives[0].occlusion = 1;
    auto& fragments = baked.models[baked.instances[1][0].model].primitives;
    auto hidden_fragment = fragments[0];

    hidden_fragment.occlusion = 2;
    fragments.push_back(hidden_fragment);
    fragments.push_back(fragments[0]);
    baked.instances[2][0].occlusion = 2;
    baked.instances[4][0].occlusion = 2;
    auto second_tie = baked.instances[2][0];

    second_tie.matrix[12] = 6;
    second_tie.occlusion = 1;
    baked.instances[2].push_back(second_tie);
    rig.scene.release();
    CHECK(rig.scene.upload(baked, rig.renderer.textures(), rig.error));
    rig.scene.lighting = false;
    rig.camera.position = {0, 0, 30};
    rig.input.camera.view = rig.camera.view();
    rig.input.camera.position = rig.camera.position;
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 2);
    auto pvs_pixels = rig.frame.read_rgba();

    CHECK(
        pvs_pixels[(std::size_t{64} * 128 + 64) * 4] > 150
    );  // hidden blue tie exposes red terrain
    rig.camera.position[0] = 4;
    rig.input.camera.position = rig.camera.position;
    rig.input.camera.view = rig.camera.view();
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 3);  // alternate fragment, tie and moby survive
    rig.camera.position[0] = 0;
    rig.input.camera.position = rig.camera.position;
    rig.input.camera.view = rig.camera.view();
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 2);  // camera cache refresh

    return second_tie;
}

// Checks an inspected camera's view while the culling camera stays, then restores the camera.
void check_inspection(Rig& rig) {
    // Inspect the x=4 view while preserving x=0 visibility, then restore ordinary camera selection.
    rig.input.culling_camera = rig.input.camera;
    rig.camera.position[0] = 4;
    rig.input.camera.position = rig.camera.position;
    rig.input.camera.view = rig.camera.view();
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 2);
    // The same frozen clip volume is drawable from the observer, on both backends.
    rig.input.culling_inspection = 0;
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 4);
    CHECK(gl::glGetError() == gl::GL_NO_ERROR);
    // A distant inspected camera rejects the scene, leaving only the two debug-line passes.
    const auto inspected = *rig.input.culling_camera;
    auto distant = rig.camera;

    distant.position[2] += 100000;
    rig.input.culling_camera->position = distant.position;
    rig.input.culling_camera->view = distant.view();
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 2);
    rig.input.culling_camera = inspected;
    rig.input.culling_inspection.reset();
    rig.input.culling_camera.reset();
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == 3);
    rig.camera.position[0] = 0;
    rig.input.camera.position = rig.camera.position;
    rig.input.camera.view = rig.camera.view();
}

// Adds copies of `second_tie` and blended copies to `baked`, for several compaction chunks and
// order-sensitive blended objects.
void add_culling_copies(scene::LevelData& baked, const scene::Instance& second_tie) {
    // Exercise multiple compaction chunks and order-sensitive blended objects.
    for (unsigned n = 0; n < 300; ++n) {
        auto tie_copy = second_tie;

        tie_copy.matrix = renderer::translation({n % 3 == 0 ? 5000.f : float(n % 11) - 5, 0, 1});
        tie_copy.occlusion = n % 2 ? 1 : 2;

        // Every seventh copy uses palette 0.
        if (n % 7 == 0) {
            tie_copy.palette = 0;
        }

        baked.instances[2].push_back(tie_copy);
    }

    // 130 blended copies, two in three red, all at the same place so their order shows.
    for (unsigned n = 0; n < 130; ++n) {
        auto blended = baked.instances[4][0];

        blended.blend = 1;
        blended.occlusion = n % 2 ? 1 : 2;
        blended.matrix = renderer::translation({0, 0, 1});
        blended.tint = {n % 3 ? 1.f : .2f, n % 3 ? .2f : 1.f, .5f, .1f};
        baked.instances[4].push_back(blended);
    }
}

// Checks that the GPU culling draws what the CPU reference draws as the camera moves away and
// back.
void check_gpu_matches_cpu(Rig& rig) {
    // The camera moves away and back, so a stale result would show.
    for (const float x : {0.f, 4.f, 0.f}) {
        rig.camera.position[0] = x;
        rig.input.camera.position = rig.camera.position;
        rig.input.camera.view = rig.camera.view();
        test::gpu_draw_reference(true);
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        const auto cpu_reference = rig.frame.read_rgba();
        const auto cpu_draws = rig.renderer.last_stats().draw_calls;
        const auto cpu_triangles = rig.renderer.last_stats().triangles;

        test::gpu_draw_reference(false);
        CHECK(test::gpu_draw_active());
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        CHECK(rig.frame.read_rgba() == cpu_reference);
#if defined(OPENRAC_VULKAN)
        const auto completed = vkgl::gpu_completed_draws();

        CHECK(completed.draws == static_cast<std::uint64_t>(cpu_draws));
        CHECK(completed.triangles == cpu_triangles);
#endif
    }
}

// Checks that an inspected frustum rejects the same instances on the CPU and the GPU.
void check_inspected_frustums(Rig& rig) {
    // An independently inspected frustum must reject the same blended instances on CPU and GPU.
    rig.input.culling_inspection = 0;

    // A frustum at the camera, then one far away that sees nothing.
    for (const float x : {0.f, 50000.f}) {
        auto inspected_camera = rig.camera;

        inspected_camera.position[0] = x;
        rig.input.culling_camera = rig.input.camera;
        rig.input.culling_camera->position = inspected_camera.position;
        rig.input.culling_camera->view = inspected_camera.view();
        test::gpu_draw_reference(true);
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        const auto expected = rig.frame.read_rgba();
        const auto expected_draws = rig.renderer.last_stats().draw_calls;
        const auto expected_triangles = rig.renderer.last_stats().triangles;

        test::gpu_draw_reference(false);
        CHECK(test::gpu_draw_active());
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        CHECK(rig.frame.read_rgba() == expected);
#if defined(OPENRAC_VULKAN)
        // Mesh counters exclude the two direct line-overlay draws.
        CHECK(vkgl::gpu_completed_draws().draws == static_cast<std::uint64_t>(expected_draws - 2));
        CHECK(vkgl::gpu_completed_draws().triangles == expected_triangles);
#endif
    }
}

#if defined(OPENRAC_VULKAN)
// Checks that the counters of eight frames, near and far by turns, come back as the references
// `expected_draws` and `expected_triangles` say.
void check_counters_arrive(
    Rig& rig,
    const std::array<std::uint64_t, 2>& expected_draws,
    const std::array<std::uint64_t, 2>& expected_triangles
) {
    test::gpu_draw_reference(false);
    const auto baseline = vkgl::gpu_completed_draws().recording;
    unsigned collected = 0;

    // Eight frames, near and far by turns, until their counters come back.
    for (unsigned n = 0; n < 8; ++n) {
        const auto before = vkgl::gpu_completed_draws();

        rig.camera.position[0] = n % 2 ? 50000.f : 0.f;
        rig.input.camera.position = rig.camera.position;
        rig.input.camera.view = rig.camera.view();
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        vkgl::present();
        const auto completed = vkgl::gpu_completed_draws();

        CHECK(completed.recording >= before.recording);

        // Only recordings made after the baseline are compared.
        if (completed.recording <= baseline) {
            continue;
        }

        const auto sample = completed.recording - baseline - 1;

        CHECK(sample <= n);
        CHECK(completed.draws == expected_draws[sample % 2]);
        CHECK(completed.triangles == expected_triangles[sample % 2]);

        // A new recording's counters arrived this frame.
        if (completed.recording > before.recording) {
            ++collected;
        }
    }

    CHECK(collected >= 6);
}

// Checks an empty recording's counters, and that without a statistics client nothing is counted;
// `near_draws` is the reference's draws with the camera near.
void check_empty_and_disabled(Rig& rig, std::uint64_t near_draws) {
    // Synchronous pixel readback completes a newer, empty recording. An
    // older in-flight slot retiring afterward must not rewind that result.
    rig.frame.read_rgba();
    const auto empty = vkgl::gpu_completed_draws();

    CHECK(empty.draws == 0 && empty.triangles == 0 && empty.visible_instances == 0);
    vkgl::present();
    CHECK(vkgl::gpu_completed_draws().recording >= empty.recording);
    CHECK(vkgl::gpu_completed_draws().draws == 0);
    // With no statistics client, rendering still matches but no summary
    // dispatch, copy or readback is performed. Re-enabling cannot expose
    // an old staging-buffer payload from an uncollected recording.
    stats::set_enabled(stats::Client::Overlay, false);
    CHECK(vkgl::gpu_completed_draws().recording == 0);
    const auto no_stats = vkgl::submission_counters();

    rig.camera.position[0] = 0;
    rig.input.camera.position = rig.camera.position;
    rig.input.camera.view = rig.camera.view();
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    const auto without_stats = rig.frame.read_rgba();
    const auto disabled_work = vkgl::submission_counters();

    CHECK(disabled_work.gpu_counter_dispatches == no_stats.gpu_counter_dispatches);
    CHECK(disabled_work.gpu_counter_copies == no_stats.gpu_counter_copies);
    stats::set_enabled(stats::Client::Overlay, true);
    CHECK(vkgl::gpu_completed_draws().recording == 0);
    // Retiring a previously collected slot cannot revive pre-disable data.
    vkgl::present();
    CHECK(vkgl::gpu_completed_draws().recording == 0);
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.frame.read_rgba() == without_stats);
    const auto enabled_work = vkgl::submission_counters();

    CHECK(enabled_work.gpu_counter_dispatches > disabled_work.gpu_counter_dispatches);
    CHECK(enabled_work.gpu_counter_copies > disabled_work.gpu_counter_copies);
    CHECK(vkgl::gpu_completed_draws().draws == near_draws);
    CHECK(vkgl::gpu_completed_draws().readback_bytes == 16);
}

// Checks that more groups than one page holds are all counted, across slot reuse, with copies of
// `second_tie` in `baked`.
void check_paged_counters(
    Rig& rig, const scene::LevelData& baked, const scene::Instance& second_tie
) {
    // Exceed the 4096-group page limit. Each distinct model has one group;
    // both page summaries must be included, and must survive slot reuse.
    auto paged = baked;

    paged.instances[2].clear();
    paged.instances[4].clear();
    const auto model = paged.models[second_tie.model];

    // 4200 tie copies, each its own model: more groups than one page holds.
    for (unsigned n = 0; n < 4200; ++n) {
        auto instance = second_tie;

        instance.model = static_cast<unsigned>(paged.models.size());
        instance.occlusion = scene::Pvs::kAlways;
        instance.matrix = renderer::Mat4{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        paged.models.push_back(model);
        paged.instances[2].push_back(instance);
    }

    rig.scene.release();
    CHECK(rig.scene.upload(paged, rig.renderer.textures(), rig.error));
    rig.scene.lighting = false;
    test::gpu_draw_reference(true);
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    const auto paged_reference = rig.frame.read_rgba();
    const auto paged_draws = rig.renderer.last_stats().draw_calls;
    const auto paged_triangles = rig.renderer.last_stats().triangles;

    test::gpu_draw_reference(false);

    // Three frames, so the slots are used again.
    for (unsigned n = 0; n < 3; ++n) {
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        CHECK(rig.frame.read_rgba() == paged_reference);
        const auto completed = vkgl::gpu_completed_draws();

        CHECK(completed.draws == std::uint64_t(paged_draws));
        CHECK(completed.triangles == paged_triangles);
        CHECK(completed.readback_bytes == 32);
        vkgl::present();
    }
}

// Checks the GPU's draw counters against the CPU reference's, near and far, with the culling
// copies of `baked` and its `second_tie`.
void check_gpu_counters(
    Rig& rig, const scene::LevelData& baked, const scene::Instance& second_tie
) {
    // Counters arrive when a slot is reused, now deferred until its first GPU
    // operation. Match recording IDs rather than assuming collection at present.
    std::array<std::uint64_t, 2> expected_draws{};
    std::array<std::uint64_t, 2> expected_triangles{};

    test::gpu_draw_reference(true);

    // The reference counts with the camera near (0) and far (1).
    for (unsigned n = 0; n < 2; ++n) {
        rig.camera.position[0] = n ? 50000.f : 0.f;
        rig.input.camera.position = rig.camera.position;
        rig.input.camera.view = rig.camera.view();
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        expected_draws[n] = rig.renderer.last_stats().draw_calls;
        expected_triangles[n] = rig.renderer.last_stats().triangles;
        rig.frame.read_rgba();
    }

    check_counters_arrive(rig, expected_draws, expected_triangles);
    check_empty_and_disabled(rig, expected_draws[0]);
    check_paged_counters(rig, baked, second_tie);
    stats::set_enabled(stats::Client::Overlay, false);
}

// Returns how many colours `pixels` (RGBA) has.
std::ptrdiff_t distinct_colours(const std::vector<std::uint8_t>& pixels) {
    std::vector<std::uint32_t> colours;

    // Each pixel's colour as one 32-bit value.
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        colours.push_back(
            std::uint32_t(pixels[i]) | (std::uint32_t(pixels[i + 1]) << 8)
            | (std::uint32_t(pixels[i + 2]) << 16)
        );
    }

    std::sort(colours.begin(), colours.end());

    return std::unique(colours.begin(), colours.end()) - colours.begin();
}

// Returns a level of more unique textures than one descriptor page, with repeated materials
// interleaved and different meshes.
scene::LevelData many_materials() {
    scene::LevelData many;

    // The square's four corners.
    for (const auto& position : std::array<renderer::Vec3, 4>{
             renderer::Vec3{-.7f, -.7f, 0}, {.7f, -.7f, 0}, {.7f, .7f, 0}, {-.7f, .7f, 0}
         }) {
        scene::Vertex vertex{};

        std::copy(position.begin(), position.end(), vertex.position);
        vertex.normal[2] = 1;
        vertex.light_slot = -1;
        std::fill_n(vertex.colour, 4, 1.f);
        many.vertices.push_back(vertex);
    }

    many.indices = {0, 1, 2, 0, 2, 3};

    // 1050 one-texel textures, each with its own material: more than one descriptor page.
    for (unsigned i = 0; i < 1050; ++i) {
        renderer::Rgba8Image image(1, 1);

        image.set_texel(
            0,
            0,
            0xff000000u | ((i * 37u + 23u) & 255u) | (((i * 71u + 51u) & 255u) << 8)
                | (((i * 101u + 19u) & 255u) << 16)
        );
        many.images.push_back(std::move(image));
        many.image_paths.push_back("material_fixture_" + std::to_string(i));
        scene::Material material;

        material.image = static_cast<int>(i);
        material.colour = {.5f + float(i % 5) * .1f, .7f, .9f, 1.f};
        many.materials.push_back(material);

        // Each 32nd material is used by two models, so repeated materials interleave.
        for (unsigned copy = 0; copy < (i % 32 == 0 ? 2u : 1u); ++copy) {
            scene::Model model;

            model.min = {-.7f, -.7f, 0};
            model.max = {.7f, .7f, 0};
            model.primitives.push_back({0, 6, static_cast<int>(i)});
            scene::Instance instance;

            instance.model = static_cast<std::uint32_t>(many.models.size());
            const auto n = many.instances[2].size();
            const auto row = n / 34;

            instance.matrix =
                renderer::translation({float(n % 34) * 2.f - 33.f, float(row) * 2.f - 31.f, 0});
            many.models.push_back(std::move(model));
            many.instances[2].push_back(instance);
        }
    }

    return many;
}

// Checks the CPU's reference materials: many colours in `pixels`, and no GPU draws between
// `before` and `after`; returns the native calls they took.
std::uint64_t check_reference_materials(
    const std::vector<std::uint8_t>& pixels,
    const vkgl::GpuMaterialCounters& before,
    const vkgl::GpuMaterialCounters& after
) {
    CHECK(distinct_colours(pixels) > 64);
    CHECK(after.draws == before.draws);
    return after.native_draws - before.native_draws;
}

// Checks that the GPU's bindless materials draw the level `many` as the CPU's reference does,
// in fewer native calls.
void check_bindless_materials(Rig& rig, const scene::LevelData& many) {
    test::gpu_draw_reference(false);
    rig.camera.position = {0, 0, 100};
    rig.camera.pitch = -1.57f;
    rig.input.camera.position = rig.camera.position;
    rig.input.camera.view = rig.camera.view();
    std::vector<std::uint8_t> legacy;
    std::uint64_t legacy_calls = 0;

    // The CPU's reference materials first, then the GPU's bindless path.
    for (const bool reference : {true, false}) {
        test::gpu_material_reference(reference);
        rig.scene.release();
        CHECK(rig.scene.upload(many, rig.renderer.textures(), rig.error));
        rig.scene.lighting = false;
        const auto before = vkgl::gpu_material_counters();

        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        const auto pixels = rig.frame.read_rgba();
        const auto after = vkgl::gpu_material_counters();

        // The reference's pixels and colours are kept to compare the GPU's against.
        if (reference) {
            legacy = pixels;
            legacy_calls = check_reference_materials(pixels, before, after);
            continue;
        }

        CHECK(pixels == legacy);
        CHECK(after.draws - before.draws > 1000);
        CHECK(after.records - before.records < after.draws - before.draws);
        CHECK(after.textures - before.textures > 1024);  // descriptor page rollover
        CHECK(after.native_draws - before.native_draws < legacy_calls / 4);
        std::printf(
            "bindless materials: %llu -> %llu native calls; %llu draws, "
            "%llu unique records, %llu texture/sampler slots\n",
            static_cast<unsigned long long>(legacy_calls),
            static_cast<unsigned long long>(after.native_draws - before.native_draws),
            static_cast<unsigned long long>(after.draws - before.draws),
            static_cast<unsigned long long>(after.records - before.records),
            static_cast<unsigned long long>(after.textures - before.textures)
        );
        // Readback starts a fresh recording; retired tables must be reusable.
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        CHECK(rig.frame.read_rgba() == legacy);
    }

    test::gpu_draw_reference(true);
}

#endif

// Checks the GPU culling and its counters, Vulkan's alone, on `baked` with the culling copies
// of `second_tie` added.
void check_gpu_culling(Rig& rig, scene::LevelData& baked, const scene::Instance& second_tie) {
    stats::set_enabled(stats::Client::Overlay, true);
    add_culling_copies(baked, second_tie);
    rig.scene.release();
    CHECK(rig.scene.upload(baked, rig.renderer.textures(), rig.error));
    rig.scene.lighting = false;
    check_gpu_matches_cpu(rig);
    check_inspected_frustums(rig);
    rig.input.culling_inspection.reset();
    rig.input.culling_camera.reset();
#if defined(OPENRAC_VULKAN)
    check_gpu_counters(rig, baked, second_tie);
#endif
    test::gpu_draw_reference(true);
}

// Checks that the mobys' glow pass draws only a primitive's triangles with a glow vertex, on a
// copy of `level`.
void check_glow_triangles(Rig& rig, const scene::LevelData& level) {
    // The mobys' glow pass draws only a primitive's triangles with a glow vertex (moby-glow-skip):
    // one triangle of the moby given glow vertices of its own adds that one triangle to each of the
    // pass's two draws, not the whole primitive.
    auto glowing = level;

    const std::uint32_t moby_model =
        glowing.instances[static_cast<std::size_t>(scene::Layer::Mobys)][0].model;
    const auto& moby = glowing.models[moby_model];

    CHECK(!moby.primitives.empty() && moby.primitives[0].index_count >= 6);
    const std::uint32_t first = moby.primitives[0].first_index;

    // The first triangle of the moby's first primitive glows.
    for (std::uint32_t k = 0; k < 3; ++k) {
        scene::Vertex vertex = glowing.vertices[glowing.indices[first + k]];

        vertex.light_slot = -2.0f;
        glowing.indices[first + k] = static_cast<std::uint32_t>(glowing.vertices.size());
        glowing.vertices.push_back(vertex);
    }

    rig.camera.position = {0.0f, 0.0f, 30.0f};
    rig.input.camera.position = rig.camera.position;
    rig.input.camera.view = rig.camera.view();
    std::uint64_t triangles[2]{};
    std::uint64_t draws[2]{};

    // The level without the glow, then with it.
    for (int with_glow = 0; with_glow < 2; ++with_glow) {
        rig.scene.release();
        CHECK(
            rig.scene.upload(with_glow != 0 ? glowing : level, rig.renderer.textures(), rig.error)
        );
        rig.scene.lighting = false;
        rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
        triangles[with_glow] = rig.renderer.last_stats().triangles;
        draws[with_glow] = rig.renderer.last_stats().draw_calls;
    }

    CHECK(draws[1] == draws[0] + 2);
    CHECK(triangles[1] == triangles[0] + 2);
}

// Checks the draw distance of the tie in `level` for each scenery setting.
void check_draw_distance(Rig& rig, const scene::LevelData& level) {
    // Draw distance: Original leaves out the tie (draw distance 100) for an eye 300 units away,
    // 400% keeps it, and Unlimited brings it back.
    rig.scene.release();
    CHECK(rig.scene.upload(level, rig.renderer.textures(), rig.error));
    rig.scene.lighting = false;
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    const auto all = rig.renderer.last_stats().draw_calls;

    rig.scene.choose_scenery(1.0f, {0.0f, 0.0f, 300.0f}, rig.input.camera.projection);
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == all - 1);
    rig.scene.choose_scenery(1.0f, {0.0f, 0.0f, 30.0f}, rig.input.camera.projection);
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == all);
    rig.scene.choose_scenery(1.0f, {0.0f, 0.0f, 300.0f}, rig.input.camera.projection);
    rig.scene.choose_scenery(4.0f, {0.0f, 0.0f, 300.0f}, rig.input.camera.projection);
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == all);
    rig.scene.choose_scenery(1.0f, {0.0f, 0.0f, 300.0f}, rig.input.camera.projection);
    rig.scene.choose_scenery(0.0f, {}, rig.input.camera.projection);
    rig.renderer.render(rig.input, {rig.frame.id(), 128, 128});
    CHECK(rig.renderer.last_stats().draw_calls == all);
}

// Draws `level` from `dir` in one frame and checks its pixels, then the Vulkan paths against their
// CPU references. Returns the run's result, or kSkip without a graphics context.
int test_draw(scene::LevelData& level, const fs::path& dir) {
    test::GlContext context;
    std::string why;

    // Without a graphics context there is nothing to draw; ctest counts the run as skipped.
    if (!context.open(why)) {
        std::printf("SKIP: no OpenGL 4.1 core context: %s\n", why.c_str());
        return test::kSkip;
    }

    Rig rig;

    lighting::use_scene_lighting(rig.scene);
    CHECK(rig.scene.upload(level, rig.renderer.textures(), rig.error));

    // Every layer gets its own renderer.
    for (std::size_t layer = 0; layer < scene::kLayerCount; ++layer) {
        rig.renderer.add(
            std::make_unique<scene::LayerRenderer>(rig.scene, static_cast<scene::Layer>(layer)),
            rig.error
        );
    }

    CHECK(rig.renderer.init(rig.error));
    CHECK(rig.frame.create(128, 128, rig.error));

    check_first_frame(rig, level);

    // PVS rejects camera geometry, independently of frustum culling. Re-upload
    // does not keep the previous level's mask or compacted instance buffers.
    auto baked = level;
    const scene::Instance second_tie = check_pvs(rig, baked);

    check_inspection(rig);

    // The GPU culling and its counters are Vulkan's alone.
    if (gl::is_vulkan()) {
        check_gpu_culling(rig, baked, second_tie);
    }

#if defined(OPENRAC_VULKAN)
    // The bindless materials are Vulkan's, and only where the device counts them.
    if (gl::is_vulkan() && vkgl::gpu_material_counters().supported) {
        // More unique textures than one descriptor page, interleaved repeated
        // materials and different meshes. Compare actual legacy/bindless shaders,
        // not only two instance-culling paths using the same material shader.
        check_bindless_materials(rig, many_materials());
    }
#endif

    check_glow_triangles(rig, level);
    check_draw_distance(rig, level);
    test_added_models(dir);
    rig.frame.release();
    rig.scene.release();
    rig.renderer.release();

    return openrac::test::result();
}

// Checks that the sky's textures of the level in `dir`, read into `level` with the mod's folder
// `mods`, come from the mod's folder when it has them.
void check_sky_overrides(const fs::path& dir, const fs::path& mods, const scene::LevelData& level) {
    // The sky's textures (its sprites' too) come from the mod's folder when it has them, at any
    // size: a 16 x 8 replacement for the level's 2 x 2 sky_0001, the level's own sky_0000 beside
    // it.
    write_png(dir / "textures" / "sky_0000.png", 10, 20, 30);
    write_png(dir / "textures" / "sky_0001.png", 40, 50, 60);
    std::vector<std::uint8_t> hd(std::size_t{16} * 8 * 4, 255);

    stbi_write_png(
        (mods / "textures" / "sky_0001.png").string().c_str(), 16, 8, 4, hd.data(), 16 * 4
    );
    const auto sky = scene::load_sky_textures(dir, level.overrides);

    CHECK(sky.size() == 2);
    CHECK(sky.size() == 2 && sky[0].width == 2 && (sky[0].texel(0, 0) & 0xFF) == 10);
    CHECK(sky.size() == 2 && sky[1].width == 16 && sky[1].height == 8);
    const auto own = scene::load_sky_textures(dir);

    CHECK(own.size() == 2 && own[1].width == 2 && (own[1].texel(0, 0) & 0xFF) == 40);
    fs::remove(dir / "textures" / "sky_0000.png");
    fs::remove(dir / "textures" / "sky_0001.png");
}

// A mod's folder for the level (the --mods folder's level_03, extractor/overrides.py): an upscaled
// terrain texture and a bigger tie mesh are read in place of the level's own, and the mod's mesh
// names a texture of the level it does not carry (the tie's), which comes from the level.
void test_overrides(const fs::path& dir) {
    const fs::path mods = dir.parent_path() / (dir.filename().string() + "_mods") / "level_03";

    fs::remove_all(mods.parent_path());
    fs::create_directories(mods / "textures");
    std::vector<std::uint8_t> green(std::size_t{8} * 8 * 4);

    // An 8 x 8 texture of opaque green.
    for (std::size_t i = 0; i < green.size(); i += 4) {
        green[i + 1] = 200;
        green[i + 3] = 255;
    }

    stbi_write_png(
        (mods / "textures" / "terrain_0000.png").string().c_str(), 8, 8, 4, green.data(), 8 * 4
    );
    write_square(mods / "ties" / "tie_5.gltf", 6.0f, 0.0f, "../textures/tie_0001.png");

    scene::LevelData level;
    std::string error;

    CHECK(scene::load_level(dir, level, error, {.edited = mods / "placements.json"}));
    CHECK(level.overridden_models == 1);
    CHECK(level.overridden_images == 1);
    CHECK(level.missing_images == 0);
    CHECK(level.images.size() == 2);
    // The tie's mesh is the mod's: 6 units across.
    const auto& tie = level.instances[static_cast<std::size_t>(scene::Layer::Ties)][0];

    CHECK(std::fabs(level.models[tie.model].max[0] - 3.0f) < 1e-6f);
    // The terrain's texture is the mod's 8 x 8 green one; the tie's the level's blue one.
    CHECK(level.images[0].width == 8 && ((level.images[0].texel(0, 0) >> 8) & 0xFF) == 200);
    CHECK(level.images[1].width == 2 && ((level.images[1].texel(1, 1) >> 16) & 0xFF) == 220);

    check_sky_overrides(dir, mods, level);

    // Without the mod's folder, the level's own.
    scene::LevelData plain;

    CHECK(scene::load_level(dir, plain, error));
    CHECK(
        plain.overridden_models == 0 && plain.overridden_images == 0 && plain.images[0].width == 2
    );
    fs::remove_all(mods.parent_path());
}

// A terrain grid's shape: N x N quads of a side, at a height, of one vertex colour.
struct GridShape {
    int n;         // The quads a side.
    float size;    // The grid's side.
    float z;       // The grid's height.
    float colour;  // The vertex colour (0x80 = 1.0, so up to 2).
};

// The vertices and triangles of a terrain grid, attribute by attribute.
struct Grid {
    std::vector<float> positions;        // Three floats a vertex.
    std::vector<float> normals;          // Three floats a vertex.
    std::vector<float> uvs;              // Two floats a vertex.
    std::vector<float> colours;          // Four floats a vertex.
    std::vector<std::uint32_t> indices;  // Three a triangle.
};

// Returns the grid of `shape`: N x N quads, centred on the origin, of one vertex colour.
Grid make_grid(const GridShape& shape) {
    const int n = shape.n;
    const float size = shape.size;
    const float z = shape.z;
    const float colour = shape.colour;
    Grid g;
    const auto side = static_cast<std::uint32_t>(n + 1);

    // Each vertex of the (n + 1) x (n + 1) grid.
    for (std::uint32_t j = 0; j < side; ++j) {
        // Each vertex of the row.
        for (std::uint32_t i = 0; i < side; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(n);
            const float v = static_cast<float>(j) / static_cast<float>(n);

            g.positions.insert(g.positions.end(), {(u - 0.5f) * size, (v - 0.5f) * size, z});
            g.normals.insert(g.normals.end(), {0.0f, 0.0f, 1.0f});
            g.uvs.insert(g.uvs.end(), {u, 1.0f - v});
            g.colours.insert(g.colours.end(), {colour, colour, colour, 1.0f});
        }
    }

    // Each quad of the grid.
    for (std::uint32_t j = 0; j + 1 < side; ++j) {
        // Each quad of the row: two triangles.
        for (std::uint32_t i = 0; i + 1 < side; ++i) {
            const std::uint32_t a = j * side + i;

            g.indices.insert(g.indices.end(), {a, a + 1, a + side, a + 1, a + side + 1, a + side});
        }
    }

    return g;
}

// A terrain as extractor/assets.py imports a denser one: an N x N grid of quads, side `size`,
// centred on the origin at height z, with vertex colours (the game's lighting, 0x80 = 1.0, so up
// to 2) and 32-bit indices.
void write_grid(const fs::path& path, const GridShape& shape, const std::string& image) {
    const float size = shape.size;
    const float z = shape.z;
    const auto side = static_cast<std::uint32_t>(shape.n + 1);
    const Grid grid = make_grid(shape);
    const auto& positions = grid.positions;
    const auto& normals = grid.normals;
    const auto& uvs = grid.uvs;
    const auto& colours = grid.colours;
    const auto& indices = grid.indices;

    std::vector<std::uint8_t> buffer;
    std::vector<std::size_t> offsets;

    auto append = [&](const void* data, std::size_t bytes) {
        offsets.push_back(buffer.size());
        const auto* p = static_cast<const std::uint8_t*>(data);
        buffer.insert(buffer.end(), p, p + bytes);
    };
    append(positions.data(), positions.size() * sizeof(float));
    append(normals.data(), normals.size() * sizeof(float));
    append(uvs.data(), uvs.size() * sizeof(float));
    append(colours.data(), colours.size() * sizeof(float));
    append(indices.data(), indices.size() * sizeof(std::uint32_t));
    offsets.push_back(buffer.size());
    const std::string count = std::to_string(side * side);
    const float h = size / 2;
    std::string views;

    // One buffer view per attribute, between each pair of offsets.
    for (std::size_t k = 0; k + 1 < offsets.size(); ++k) {
        views += (k != 0 ? "," : "") + std::string(R"({"buffer":0,"byteOffset":)")
                 + std::to_string(offsets[k]) + R"(,"byteLength":)"
                 + std::to_string(offsets[k + 1] - offsets[k]) + "}";
    }

    const std::string gltf =
        std::string(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)")
        + R"("nodes":[{"name":"Terrain_000","mesh":0}],)"
        + R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2,"COLOR_0":3},"indices":4,"material":0}]}],)"
        + R"("materials":[{"name":"terrain_0000","pbrMetallicRoughness":{"baseColorTexture":{"index":0}},"doubleSided":true}],)"
        + R"("textures":[{"source":0}],"images":[{"uri":")" + image + R"("}],)" + R"("accessors":[)"
        + R"({"bufferView":0,"componentType":5126,"count":)" + count + R"(,"type":"VEC3","min":[)"
        + std::to_string(-h) + "," + std::to_string(-h) + "," + std::to_string(z) + R"(],"max":[)"
        + std::to_string(h) + "," + std::to_string(h) + "," + std::to_string(z) + "]},"
        + R"({"bufferView":1,"componentType":5126,"count":)" + count + R"(,"type":"VEC3"},)"
        + R"({"bufferView":2,"componentType":5126,"count":)" + count + R"(,"type":"VEC2"},)"
        + R"({"bufferView":3,"componentType":5126,"count":)" + count + R"(,"type":"VEC4"},)"
        + R"({"bufferView":4,"componentType":5125,"count":)" + std::to_string(indices.size())
        + R"(,"type":"SCALAR"}],)" + R"("bufferViews":[)" + views + "],"
        + R"("buffers":[{"byteLength":)" + std::to_string(buffer.size())
        + R"(,"uri":"data:application/octet-stream;base64,)" + base64(buffer) + R"("}]})";
    write_text(path, gltf);
}

// Native mods' assets (MODS.md, section 3): each mod's level_03 is searched before the data pack's
// and the level's own, the first mod first; a mod's classes.json adds a moby class with its own
// mesh.
void test_mod_assets(const fs::path& dir) {
    const fs::path base = dir.parent_path() / (dir.filename().string() + "_assets");
    const fs::path first = base / "first" / "level_03";
    const fs::path second = base / "second" / "level_03";
    const fs::path pack = base / "pack" / "level_03";
    fs::remove_all(base);
    fs::create_directories(first / "textures");
    fs::create_directories(second / "textures");
    fs::create_directories(pack / "textures");
    const auto solid = [](const fs::path& path, int size, std::uint8_t red) {
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size * size * 4), 255);

        // Every texel the given red, the rest of the channels full.
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            pixels[i] = red;
        }
        stbi_write_png(path.string().c_str(), size, size, 4, pixels.data(), size * 4);
    };
    solid(first / "textures" / "terrain_0000.png", 4, 11);
    solid(second / "textures" / "terrain_0000.png", 8, 22);
    solid(pack / "textures" / "terrain_0000.png", 16, 33);
    write_square(second / "mobys" / "added.gltf", 4.0f, 0.0f, "../textures/tie_0001.png");
    write_text(second / "classes.json", R"({"moby": {"1234": {"mesh": "mobys/added.gltf"}}})");

    scene::LevelData level;
    std::string error;
    CHECK(
        scene::load_level(
            dir, level, error, {.edited = pack / "placements.json", .mod_roots = {first, second}}
        )
    );
    // The first mod's terrain texture wins over the second's and the data pack's.
    CHECK(level.images[0].width == 4 && (level.images[0].texel(0, 0) & 0xFF) == 11);
    // The second mod's class is there, its mesh 4 units across; the level's own class 7 too.
    CHECK(level.moby_classes.contains(1234) && level.moby_classes.contains(7));

    // The class's model is only read when the class is there.
    if (level.moby_classes.contains(1234)) {
        const auto& added = level.models[level.moby_classes.at(1234).first];
        CHECK(std::fabs(added.max[0] - 2.0f) < 1e-6f);
    }
    // Without the first mod, the second's texture.
    scene::LevelData one;
    CHECK(scene::load_level(dir, one, error, {.mod_roots = {second}}));
    CHECK(one.images[0].width == 8 && (one.images[0].texel(0, 0) & 0xFF) == 22);
    // A broken classes.json is an error, not a silent skip.
    write_text(second / "classes.json", R"({"moby": {"5": {"scale": 2}}})");
    scene::LevelData broken;
    CHECK(
        !scene::load_level(dir, broken, error, {.mod_roots = {second}})
        && error.find("no mesh") != std::string::npos
    );
    fs::remove_all(base);
}

// A mod's terrain (extractor/overrides.py: level_NN/terrain.glb, as the manifest names it), denser
// than the level's: drawn in its place whatever its vertex count, lit by its vertex colours, naming
// the level's terrain texture it does not carry.
void test_denser_terrain(const fs::path& dir) {
    const fs::path mods =
        dir.parent_path() / (dir.filename().string() + "_terrain_mods") / "level_03";
    fs::remove_all(mods.parent_path());
    constexpr int kQuads = 300;  // 90601 vertices, more than 16-bit indices hold
    write_grid(mods / "terrain.glb.gltf", {kQuads, 20.0f, 0.5f, 1.5f}, "textures/terrain_0000.png");

    scene::LevelData level;
    std::string error;
    CHECK(scene::load_level(dir, level, error, {.edited = mods / "placements.json"}));
    CHECK(level.overridden_models == 1);
    CHECK(level.overridden_images == 0);  // the texture is the level's
    CHECK(level.missing_images == 0);
    const auto& terrain = level.instances[static_cast<std::size_t>(scene::Layer::Terrain)];
    CHECK(terrain.size() == 1);
    const scene::Model& model = level.models[terrain[0].model];
    CHECK(model.primitives.size() == 1);
    CHECK(model.primitives[0].index_count == 6u * kQuads * kQuads);
    CHECK(std::fabs(model.min[2] - 0.5f) < 1e-6f && std::fabs(model.max[0] - 10.0f) < 1e-4f);
    // The mod's grid in place of the level's square, then the tie (4 vertices) and the box (24).
    CHECK(level.vertices.size() == static_cast<std::size_t>((kQuads + 1) * (kQuads + 1)) + 4 + 24);
    std::uint32_t highest = 0;

    // The mod's grid indexes only its own vertices.
    for (std::uint32_t i = 0; i < model.primitives[0].index_count; ++i) {
        highest = std::max(highest, level.indices[model.primitives[0].first_index + i]);
    }
    CHECK(highest == static_cast<std::uint32_t>((kQuads + 1) * (kQuads + 1)) - 1);
    CHECK(
        std::fabs(level.vertices[highest].colour[0] - 1.5f) < 1e-6f
        && level.vertices[highest].light_slot == -1.0f
    );
    CHECK(level.images.size() == 2 && level.images[0].width == 2);
    fs::remove_all(mods.parent_path());
}

// A tie texture part-clear all over with no fully clear texel (Novalis's windows: glass at alpha
// 0x1F in an opaque frame), which the export leaves OPAQUE, takes the cutout passes as the GS draws
// it (blended); the opaque terrain's material does not.
void test_translucent_texels(const fs::path& dir) {
    const fs::path glass = dir.parent_path() / (dir.filename().string() + "_glass");
    write_level(glass);
    const std::uint8_t pane[] =
        {30, 30, 220, 255, 30, 30, 220, 62, 30, 30, 220, 62, 30, 30, 220, 62};
    stbi_write_png((glass / "textures" / "tie_0001.png").string().c_str(), 2, 2, 4, pane, 8);

    scene::LevelData level;
    std::string error;
    CHECK(scene::load_level(glass, level, error));
    CHECK(level.translucent_images.size() == level.images.size());
    const auto material_of = [&](scene::Layer layer) {
        const auto& instance = level.instances[static_cast<std::size_t>(layer)][0];
        const int m = level.models[instance.model].primitives[0].material;
        return level.materials[static_cast<std::size_t>(m)];
    };
    CHECK(!material_of(scene::Layer::Terrain).cutout);
    CHECK(material_of(scene::Layer::Ties).cutout);
    fs::remove_all(glass);
}

// The frame's clear colour is the game's: the level settings' background the gameplay loader put in
// the view context (+0x23C, three words, SetBackgroundColor's bytes), so a packed rc1_background
// shows where the sky's shells leave gaps. The fog beside it is still read from +0x230.
void test_background_colour() {
    std::vector<std::uint8_t> ram(std::size_t{32} * 1024 * 1024);
    const auto& a = game::rac1::kRac1PalLevels[1];
    const auto word = [&](std::uint32_t at, std::uint32_t v) {
        std::memcpy(ram.data() + at, &v, sizeof(v));
    };
    word(a.view_context + 0x230, 105);
    word(a.view_context + 0x23C, 100);
    word(a.view_context + 0x240, 255);
    word(a.view_context + 0x244, 0x133);  // only the low byte reaches the RGBAQ's red, green, blue
    const host::GameState s = game::rac1::read_game_state(ram, a);
    CHECK(s.background_colour.has_value());
    CHECK(s.background_colour && (*s.background_colour)[0] == 100.0f / 255.0f);
    CHECK(s.background_colour && (*s.background_colour)[1] == 1.0f);
    CHECK(s.background_colour && (*s.background_colour)[2] == 0x33 / 255.0f);
    CHECK(s.fog_colour[0] == 105.0f / 255.0f);
    const std::array<float, 3> extracted{0.0f, 0.0f, 0.0f};
    CHECK(s.background_colour && s.background_or(extracted) == *s.background_colour);
    // A program that keeps no such colour (the later games' profiles): the extracted level's.
    CHECK(
        host::GameState{}.background_or({0.1f, 0.2f, 0.3f})
        == (std::array<float, 3>{0.1f, 0.2f, 0.3f})
    );
}

// The authored sphere is world-space and packed independently of the model's scale.
void test_moby_world_sphere() {
    std::vector<std::uint8_t> ram(0x200);
    constexpr unsigned kAddress = 0x100;
    const float scale = 2;
    std::memcpy(ram.data() + kAddress + 0x2c, &scale, sizeof(scale));
    const auto set = [&](std::array<float, 4> sphere) {
        std::memcpy(ram.data() + kAddress, sphere.data(), sizeof(sphere));
        return game::rac1::read_live_moby(ram, kAddress);
    };
    auto live = set({10240, -20480, 30720, 4096});
    CHECK(live.has_value());
    CHECK(live && (live->world_sphere == std::array<float, 4>{10, -20, 30, 4}));
    CHECK(live && live->matrix[0] == 2);

    // Empty, negative, NaN and infinite spheres are left at zero.
    for (auto sphere :
         {std::array<float, 4>{0, 0, 0, 0},
          std::array<float, 4>{1024, 2048, 3072, -4096},
          std::array<float, 4>{NAN, 0, 0, 1024},
          std::array<float, 4>{0, 0, 0, INFINITY}}) {
        live = set(sphere);
        CHECK(live.has_value());
        CHECK(live && (live->world_sphere == std::array<float, 4>{}));
    }
}

// Checks that a moby's low mesh holds between ticks, where the blended moby has a wider sphere.
void test_moby_lod_holds_between_ticks() {
    // The low mesh is drawn from 64 units past the moby's sphere.
    constexpr float kLodDistance = 64.0f;
    constexpr std::uint32_t kHigh = 0;
    constexpr std::uint32_t kLow = 1;
    scene::LevelData level;

    level.moby_lods.emplace(kHigh, scene::ModelLod{kLow, kLodDistance});
    scene::Instance tick;

    // 100 units away: past 1.1 x 64 + 10, so the low mesh.
    tick.temporal_id = 1;
    tick.world_sphere = {100.0f, 0.0f, 0.0f, 10.0f};
    scene::Instance between = tick;

    // A blended moby's bound is wider (moby_sphere_envelope): within .9 x 64 + 50, the high mesh's range.
    between.world_sphere[3] = 50.0f;
    const std::vector<scene::Instance> captured{tick};
    scene::LevelScene scene;

    // Frames at a tick and between two, in turn.
    for (const auto& drawn : {tick, between, tick, between}) {
        std::vector<scene::Instance> live{drawn};

        scene.choose_moby_lods(live, captured, level, {0.0f, 0.0f, 0.0f}, 1.0f);
        CHECK(live[0].model == kLow);
    }
}

}  // namespace

// Checks the readers and the loader on a level written into `argv[1]` (or a temporary folder),
// then one frame drawn when the rest passed.
int main(int argc, char** argv) {
    // The gameplay allowlist stays sorted for binary lookup and excludes scenery and effects.
    CHECK(std::is_sorted(game::rac1::kEssentialMobys.begin(), game::rac1::kEssentialMobys.end()));

    // Ids the game draws as gameplay.
    for (const int id :
         {0, 11, 13, 71, 87, 188, 280, 419, 500, 607, 615, 758, 803, 909, 1048, 1134}) {
        CHECK(game::rac1::essential_moby(id));
    }

    // Ids of scenery and effects.
    for (const int id : {-1, 41, 348, 357, 462, 704, 754, 831, 1042, 1973, 65535}) {
        CHECK(!game::rac1::essential_moby(id));
    }
    test::gpu_draw_reference(true);
    const fs::path dir =
        argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "openrac_viewer_test";
    test_json_reader();
    test_pvs_lookup();
    test_background_colour();
    test_moby_world_sphere();
    test_moby_lod_holds_between_ticks();
    write_level(dir);
    scene::LevelData level;
    test_loader(dir, level);
    test_overrides(dir);
    test_mod_assets(dir);
    test_denser_terrain(dir);
    test_translucent_texels(dir);
    test_pvs_loader(dir);
    test_draw_distances(dir);

    // A frame drawn on a broken level says nothing; the failures above are the result.
    if (openrac::test::failures() != 0) {
        return openrac::test::result();
    }
    return test_draw(level, dir);
}
