// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the baker tool's scene sources (polaris/enhanced/tools/baker/sources/),
// written before the refactor that splits its long functions: the liquid surfaces of the three
// games and the fingerprints that decide when a bake is stale. The synthetic level bakes do not
// reach these steps, so they are pinned here. The expected values were copied from a run of the
// code as it is today (CODING_CONVENTIONS.md 20.4 and 24.2): they say what the code does, not
// what it should do.
//
// The Gaspar liquid's colours pass through the C library's pow, so liquid numbers are written
// with four significant digits before they are hashed. The fingerprints only copy bits, so they
// are pinned exactly.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "common/json.h"
#include "polaris/enhanced/lighting/probes.h"
#include "polaris/enhanced/tools/baker/sources/level_scene.h"
#include "polaris/enhanced/tools/baker/sources/liquids.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"
#include "tests/check.h"

using namespace openrac;
using namespace openrac::lighting;

namespace {
using Bytes = std::vector<std::uint8_t>;

// FNV-1a 64-bit offset basis and prime.
constexpr std::uint64_t kOffsetBasis = 0xCBF29CE484222325ull;
constexpr std::uint64_t kPrime = 0x100000001B3ull;

// Text form of the triangles one pin collects.
std::string triangle_text(const std::vector<BakeTriangle>& triangles) {
    std::string text = std::format("{}\n", triangles.size());

    // Each triangle's corners, colours and flags, numbers with four significant digits.
    for (const auto& triangle : triangles) {
        // Each corner.
        for (unsigned corner = 0; corner < 3; ++corner) {
            const auto& p = triangle.vertices[corner];
            const auto& e = triangle.emission_colours[corner];

            text += std::format("{:.4g} {:.4g} {:.4g} ", p[0], p[1], p[2]);
            text += std::format("{:.4g} {:.4g} {:.4g} ", e[0], e[1], e[2]);
        }

        text += std::format(
            "{:.4g} {:.4g} {:.4g} {:.4g} {:.4g} {:.4g} {} {} {}\n",
            triangle.diffuse[0],
            triangle.diffuse[1],
            triangle.diffuse[2],
            triangle.emission[0],
            triangle.emission[1],
            triangle.emission[2],
            int(triangle.emission_vertex_colour),
            int(triangle.fixed_emission),
            int(triangle.mesh_emission)
        );
    }

    return text;
}

// Checks the FNV-1a hash of `text` against `expected`; prints the hash on a mismatch.
void check_text(std::string_view name, const std::string& text, std::string_view expected) {
    std::uint64_t hash = kOffsetBasis;

    // One character at a time.
    for (const char c : text) {
        hash = (hash ^ static_cast<unsigned char>(c)) * kPrime;
    }

    const std::string got = std::format("{:016x}", hash);

    // A mismatch is a failure that names the hash the code gave.
    if (got != expected) {
        std::fprintf(stderr, "pin %.*s differs: %s\n", int(name.size()), name.data(), got.c_str());
        ++openrac::test::failures();
    }
}

// Checks a fingerprint against `expected`; prints the fingerprint on a mismatch.
void check_value(std::string_view name, std::uint64_t got, std::uint64_t expected) {
    // A mismatch is a failure that names the value the code gave.
    if (got != expected) {
        std::fprintf(
            stderr,
            "pin %.*s differs: 0x%016llx\n",
            int(name.size()),
            name.data(),
            static_cast<unsigned long long>(got)
        );
        ++openrac::test::failures();
    }
}

// Parses `text` as JSON; a parse failure fails the test.
json::Value parse(std::string_view text) {
    json::Value root;
    std::string error;

    CHECK(json::parse(text, root, error));

    return root;
}

// Writes `value` into `out` at byte `at`, growing it when needed.
template <class T>
void put(Bytes& out, std::size_t at, T value) {
    // Grow the buffer when needed.
    if (out.size() < at + sizeof(T)) {
        out.resize(at + sizeof(T));
    }

    std::memcpy(out.data() + at, &value, sizeof(T));
}

// Appends one overlay section of `data` loaded at `address`.
void section(Bytes& overlay, unsigned address, const Bytes& data) {
    const auto at = overlay.size();

    put(overlay, at, address);
    put(overlay, at + 4, unsigned(data.size()));
    put(overlay, at + 8, 1u);
    put(overlay, at + 12, 0u);
    overlay.insert(overlay.end(), data.begin(), data.end());
}

// The made-up Gaspar liquid tables: a grid of seven-cell blocks with its strip order, colours,
// texture index and core; no retail data.
struct GasparTables {
    Bytes overlay;  // Record, colour and strip sections.
    Bytes index;    // Texture index with the liquid's frames.
    Bytes core;     // Palette and texels.
};

// The record of a Gaspar liquid of `columns` by `rows` blocks.
Bytes gaspar_record(unsigned columns, unsigned rows) {
    Bytes record(64);

    put(record, 0, 10.0f);
    put(record, 4, 20.0f);
    put(record, 8, 5.0f);
    put(record, 16, 2.0f);
    put(record, 20, 3.0f);
    put(record, 24, std::uint16_t(columns * 7));
    put(record, 26, std::uint16_t(rows * 7));
    put(record, 0x34, 0x200000u);
    put(record, 0x3C, std::uint16_t(44));
    put(record, 0x3E, std::uint8_t(16));

    return record;
}

// One block's strip down its seven rows, with a repeated index between rows.
std::vector<std::uint16_t> gaspar_strip() {
    std::vector<std::uint16_t> strip;

    // Each row.
    for (unsigned row = 0; row < 7; ++row) {
        // Rows after the first restart the strip.
        if (row) {
            strip.push_back(strip.back());
            strip.push_back(std::uint16_t(row * 64));
        }

        // Each column.
        for (unsigned col = 0; col < 8; ++col) {
            strip.push_back(std::uint16_t((row * 8 + col) * 8));
            strip.push_back(std::uint16_t(((row + 1) * 8 + col) * 8));
        }
    }

    return strip;
}

// A colour per strip entry of each of `blocks` blocks, changing along the strip and between
// blocks.
Bytes gaspar_colours(std::size_t blocks, std::size_t entries) {
    Bytes colours(blocks * 512);

    // Each block.
    for (std::size_t block = 0; block < blocks; ++block) {
        // Each entry.
        for (std::size_t k = 0; k < entries; ++k) {
            const auto colour =
                0x00204080u + unsigned(k) * 0x00010203u + unsigned(block) * 0x050000u;

            put(colours, block * 512 + 16 + k * 4, colour);
        }
    }

    return colours;
}

// The texture index with frames 44 to 59, and a core of two palette entries and texels that
// alternate between them.
void gaspar_texture(GasparTables& tables) {
    put(tables.index, 0x58, 60u);
    put(tables.index, 0x5C, 0x100u);
    put(tables.index, 0x68, 0u);

    // Set the index entries of frames 44 to 59.
    for (unsigned frame = 44; frame < 60; ++frame) {
        put(tables.index, 0x100 + frame * 16, 0u);
        put(tables.index, 0x104 + frame * 16, 1024u);
        put(tables.index, 0x108 + frame * 16, 64u);
        put(tables.index, 0x10C + frame * 16, 64u);
    }

    put(tables.core, 4, 0x804080FFu);
    put(tables.core, 8, 0x20C0A0FFu);

    // Texels alternate between the two palette entries.
    for (std::size_t texel = 1024; texel < tables.core.size(); ++texel) {
        tables.core[texel] = std::uint8_t(1 + texel % 2);
    }
}

// Builds the Gaspar tables for a liquid of `columns` by `rows` blocks at `record_address`.
GasparTables gaspar_tables(unsigned columns, unsigned rows, unsigned record_address) {
    GasparTables tables{{}, Bytes(2048), Bytes(5120)};
    const auto strip = gaspar_strip();
    Bytes order;

    // Write the order.
    for (std::size_t k = 0; k < strip.size(); ++k) {
        put(order, k * 2, strip[k]);
    }

    section(tables.overlay, record_address, gaspar_record(columns, rows));
    section(tables.overlay, 0x200000, gaspar_colours(std::size_t(columns) * rows, strip.size()));
    section(tables.overlay, 0x210000, order);
    gaspar_texture(tables);

    return tables;
}

// Going Commando's liquid surfaces become bilinear grids over their four corners.
void test_rac2_liquid_grids() {
    const auto root = parse(
        R"({"version":1,"surfaces":[
          {"corners":[[0,0],[7,0],[14,7],[0,7]],"height":5,"emissive":true,"emission":[0.6,0.4,0]},
          {"corners":[[0,0],[1,0],[1,1],[0,1]],"height":1,"emissive":false},
          {"corners":[[-3,2],[9.5,-1],[4,12],[-6,8.25]],"height":-2.5,"emissive":true,
           "emission":[2,0.25,1.5]},
          {"corners":[[0,0],[0.5,0],[0.5,0.25],[0,0.25]],"height":0,"emissive":true,"emission":[1,1,1]}]})"
    );

    check_text("rac2_liquid_grids", triangle_text(rac2_liquid_triangles(root)), "c950704610286a68");
}

// Up Your Arsenal's liquid surfaces become triangle strips through their points.
void test_rac3_liquid_strips() {
    const auto root = parse(
        R"({"version":1,"surfaces":[
          {"points":[[0,0,5],[0,4,5],[3,0,5],[3,4,5],[6,0,5]],"emissive":true,"emission":[0.75,0.375,0]},
          {"points":[[0,0,1],[1,0,1],[0,1,1]],"emissive":false},
          {"points":[[0,0,2],[1,0,2],[2,0,2]],"emissive":true,"emission":[1,1,1]},
          {"points":[[1,1,1],[2,3,1.5],[4,1,2],[5,4,2.5],[7,2,3],[7,2,3],[9,5,3.5]],"emissive":true,
           "emission":[0.2,0.9,0.4]}]})"
    );

    check_text(
        "rac3_liquid_strips", triangle_text(rac3_liquid_triangles(root)), "cbb2a71320dddd61"
    );
}

// Gaspar's lava, read from the overlay record, its strip and its animated texture.
void test_gaspar_liquid() {
    const auto ntsc = gaspar_tables(1, 1, kGasparLiquidNtsc);
    const auto wide = gaspar_tables(2, 1, kGasparLiquidNtsc);
    const auto pal = gaspar_tables(1, 2, kGasparLiquidPal);
    std::string text = triangle_text(gaspar_liquid_triangles(ntsc.overlay, ntsc.index, ntsc.core));

    text += triangle_text(gaspar_liquid_triangles(wide.overlay, wide.index, wide.core));
    text +=
        triangle_text(gaspar_liquid_triangles(pal.overlay, pal.index, pal.core, kGasparLiquidPal));
    auto animated_core = ntsc.core;
    auto animated_index = ntsc.index;

    animated_core.resize(9216);

    // Frames 52 to 59 use the second, black texture.
    for (unsigned frame = 52; frame < 60; ++frame) {
        put(animated_index, 0x104 + frame * 16, 5120u);
    }

    text += triangle_text(gaspar_liquid_triangles(ntsc.overlay, animated_index, animated_core));
    check_text("gaspar_liquid", text, "75e3ccec7f5e0791");
}

// A made-up fixture scene with every field the structural fingerprint reads.
BakeSceneExport fixture_scene() {
    BakeSceneExport out;
    auto& scene = out.scene;

    scene.environment = {.05f, .1f, .2f};
    scene.sky_width = 2;
    scene.sky_height = 1;
    scene.sky_radiance = {{1, 2, 3}, {.5f, .25f, .125f}};
    scene.primary_directional_colour = {.9f, .8f, .7f};
    scene.suns.push_back({{.3f, .2f, -.9f}, {.5f, .5f, .4f}, true});
    scene.textures.push_back({1, 2, {255, 0, 0, 255, 0, 255, 0, 128}});
    BakeTriangle plain;

    plain.vertices = {{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
    scene.triangles.push_back(plain);
    BakeTriangle lit = plain;

    lit.vertices[2] = {0, 1, 2};
    lit.uv = {{{0, 0}, {1, 0}, {1, 1}}};
    lit.texture = 0;
    lit.emission = {3, 2, 1};
    lit.fixed_emission = true;
    lit.emission_texture = 0;
    lit.average_emission_for_bake = false;
    lit.mesh_emission = true;
    lit.emission_uses_cutout = false;
    lit.emission_contrast = 1.5f;
    lit.emission_vertex_colour = true;
    lit.emission_colours[1] = {.5f, .5f, .5f};
    lit.terrain_prelighting = true;
    lit.authored_colours[0] = {.25f, .5f, .75f};
    lit.multipliers[2] = {2, 1, .5f, 1};
    lit.diffuse_scale = .75f;
    scene.triangles.push_back(lit);
    scene.point_emitters.push_back({{-3, 2, 2}, {4, 3, 2}});

    return out;
}

// The fingerprint of an in-memory scene, which has no source folder, hashes its transport.
void test_fixture_scene_fingerprint() {
    const scene::LevelData level;
    const auto scene = fixture_scene();

    check_value("fixture_scene", probe_scene_hash(level, scene, 3, true), 0xDCBA4562B254F45Aull);
    check_value(
        "fixture_scene_plain", probe_scene_hash(level, scene, 0, false), 0x6158F5CE4978C893ull
    );
}

// Writes `text` to `path`, making its folder.
void write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// The input fingerprint of a level and its override folder, with the pack mapping rows that name
// the override folder.
void test_input_fingerprint_with_overrides() {
    const auto root = std::filesystem::temp_directory_path() / "openrac_baker_tool_pin";

    std::filesystem::remove_all(root);
    const auto base = root / "base";
    const auto overrides = root / "mods" / "level_03";

    write(base / "manifest.json", R"({"format":4})");
    write(base / "collision.glb", "glTF fixture");
    write(base / "pvs.json", "left out");
    write(base / "bake-inputs" / "gameplay.bin", std::string(16, '\x01'));
    write(overrides / "textures" / "panel.png", "panel");
    write(overrides / "bake-inputs" / "gameplay.bin", "left out of the overlay");
    write(
        root / "mods" / "patches.tsv",
        "a\tb\tlevel_03/textures/panel.png\r\nc\td\tlevel_04/x\nnotabs\ne\tf\tlevel_03/y\n"
    );
    write(root / "mods" / "virtual.tsv", "g\th\tlevel_03/z\r\n");

    check_value("input_base", probe_input_hash(base), 0x5427B0A682C24469ull);
    check_value("input_overrides", probe_input_hash(base, overrides), 0x5DFA77ECCEAB2F2Cull);
    std::filesystem::remove_all(root);
}

// The settings fingerprint of a default grid and default settings.
void test_default_settings_fingerprint() {
    const ProbeGrid grid;
    const BakeSettings settings;
    const LegacyProbeSampling legacy{false, false, true};

    check_value(
        "settings_default", probe_bake_settings_hash(grid, settings), 0x1B6A833BE5304075ull
    );
    check_value(
        "settings_legacy", probe_bake_settings_hash(grid, settings, &legacy), 0xB983A2533F49B7AFull
    );
}
}  // namespace

int main() {
    // Report any exception.
    try {
        test_rac2_liquid_grids();
        test_rac3_liquid_strips();
        test_gaspar_liquid();
        test_fixture_scene_fingerprint();
        test_input_fingerprint_with_overrides();
        test_default_settings_fingerprint();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "baker tool pin: %s\n", error.what());
        return 1;
    }

    return openrac::test::result();
}
