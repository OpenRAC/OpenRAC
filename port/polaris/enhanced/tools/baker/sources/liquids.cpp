// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads liquid surfaces for the bake (liquids.h) and turns each lit one into emitting triangles.

#include "polaris/enhanced/tools/baker/sources/liquids.h"

#include <cmath>
#include <map>
#include <optional>

#include "assets/disc/overlay.h"

namespace openrac::lighting {
namespace {
using namespace assets;

float linear(float c) {
    return c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
}

float display(float c) {
    return c <= .0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - .055f;
}

// The Gaspar liquid's 124-index strip table, one 7x7 block of the grid.
using StripOrder = std::array<u16, 124>;

// The Gaspar liquid grid a record describes.
struct GasparGrid {
    Float3 origin{};  // World position of the grid's first corner.
    float sx = 0;     // Cell width along x.
    float sy = 0;     // Cell width along y.
    u16 cols = 0;     // Cells along x, a multiple of seven.
    u16 rows = 0;     // Cells along y, a multiple of seven.
};

// How often each texel colour appears over the liquid's animation frames.
struct GasparHistogram {
    std::map<u32, std::size_t> counts;  // Texel count of each RGB colour.
    std::size_t total = 0;              // Texels over every frame.
};

// Returns `count` bytes at `address` of the overlay `sections`; throws when they are outside it.
ByteView overlay_bytes(
    std::span<const disc::OverlaySection> sections, u32 address, std::size_t count
) {
    const auto bytes = disc::read_overlay(sections, address, count);

    // The liquid's data must be inside the loaded overlay.
    if (!bytes) {
        fail("Gaspar liquid data is outside the loaded overlay");
    }

    return *bytes;
}

// Reads the grid of the liquid `record`; throws when it is not finite or not a supported size.
GasparGrid read_gaspar_grid(ByteView record) {
    GasparGrid grid;

    // The grid's origin.
    for (std::size_t c = 0; c < 3; ++c) {
        grid.origin[c] = record.read<float>(c * 4);
    }

    grid.sx = record.read<float>(16);
    grid.sy = record.read<float>(20);
    grid.cols = record.read<u16>(24);
    grid.rows = record.read<u16>(26);
    const auto& [origin, sx, sy, cols, rows] = grid;

    // The grid's values must be finite.
    for (const float v : {origin[0], origin[1], origin[2], sx, sy}) {
        // A non-finite value is not a grid.
        if (!std::isfinite(v)) {
            fail("Gaspar liquid grid is not finite");
        }
    }

    // The grid must be at most 512 cells a side, in blocks of seven.
    if (sx <= 0 || sy <= 0 || !cols || !rows || cols > 512 || rows > 512 || cols % 7 || rows % 7) {
        fail("Unsupported Gaspar liquid grid");
    }

    return grid;
}

// True when the strip table's known first eight entries start at `at` of `bytes`.
bool strip_starts_at(ByteView bytes, std::size_t at) {
    // The first entries step 8 and 64 in turn.
    for (unsigned i = 0; i < 8; ++i) {
        // One entry that differs rules out the offset.
        if (bytes.read<u16>(at + static_cast<std::size_t>(i * 2)) != (i / 2) * 8 + (i % 2) * 64) {
            return false;
        }
    }

    return true;
}

// Reads the whole strip table at `at` of `bytes`; throws on an entry that is not a vertex.
StripOrder read_strip(ByteView bytes, std::size_t at) {
    StripOrder candidate{};

    // Read the whole table.
    for (unsigned i = 0; i < candidate.size(); ++i) {
        candidate[i] = bytes.read<u16>(at + static_cast<std::size_t>(i * 2));

        // An entry must be a multiple of 8 up to 504.
        if (candidate[i] > 504 || candidate[i] % 8) {
            fail("Invalid Gaspar liquid strip index");
        }
    }

    return candidate;
}

// Finds the authored 124-index strip table in the overlay `sections`; throws when it is missing
// or found twice.
StripOrder find_strip_order(std::span<const disc::OverlaySection> sections) {
    // Find the authored 124-index strip table, whose first row alternates
    // neighbouring grid rows. Derive the search pattern from that layout.
    std::optional<StripOrder> order;

    // Find the strip table in the overlay's sections.
    for (const auto& section : sections) {
        // Kind 8 sections are skipped.
        if (section.kind == 8) {
            continue;
        }

        const ByteView bytes(section.data);

        // Look for the table's known first eight entries at each even offset.
        for (std::size_t at = 0; at + 16 <= bytes.size(); at += 2) {
            // Not the table.
            if (!strip_starts_at(bytes, at)) {
                continue;
            }

            // Two matches are ambiguous.
            if (order) {
                fail("Ambiguous Gaspar liquid strip table");
            }

            order = read_strip(bytes, at);
        }
    }

    // The table must be found.
    if (!order) {
        fail("Missing Gaspar liquid strip table");
    }

    return *order;
}

// Adds the texels of animation `frame` to `histogram`; throws when the frame is missing or not a
// 64x64 texture.
void add_animation_frame(
    GasparHistogram& histogram, ByteView index, ByteView core, unsigned frame
) {
    const auto count = index.read<u32>(0x58);
    const auto table = index.read<u32>(0x5C);
    const auto bank = index.read<u32>(0x68);

    // A missing frame is a bad level.
    if (frame >= count) {
        fail("Missing Gaspar liquid animation frame");
    }

    const auto entry = index.sub(std::size_t(table) + std::size_t(frame) * 16, 16);

    // A frame's texture must be 64x64.
    if (entry.read<s32>(0) < 0 || entry.read<s32>(4) < 0 || entry.read<s32>(8) != 64
        || entry.read<s32>(12) != 64) {
        fail("Invalid Gaspar liquid animation texture");
    }

    const auto palette = core.sub(std::size_t(bank) + entry.read<u32>(0), 1024);
    const auto pixels = core.sub(std::size_t(bank) + entry.read<u32>(4), 4096);

    // The live FX renderer uses the stored palette indices directly.
    for (const u8 p : pixels.span()) {
        const u32 rgb = palette.read<u32>(std::size_t(p) * 4) & 0x00FFFFFF;

        ++histogram.counts[rgb];
        ++histogram.total;
    }
}

// Counts the texel colours of the liquid's 16 animation frames from frame 44; throws when the
// `record` names another animation.
GasparHistogram animation_histogram(ByteView record, ByteView index, ByteView core) {
    const auto first = record.read<u16>(0x3C);
    const auto frames = record.read<u8>(0x3E);

    // Only the 16-frame animation from frame 44 is supported.
    if (first != 44 || frames != 16) {
        fail("Unsupported Gaspar liquid animation");
    }

    GasparHistogram histogram;

    // Every animation frame must be a 64x64 texture.
    for (unsigned frame = first; frame < unsigned(first) + frames; ++frame) {
        add_animation_frame(histogram, index, core, frame);
    }

    return histogram;
}

// Returns the emission of vertex colour `rgb`: the animation's texels tinted by it, averaged in
// linear light and encoded back to sRGB.
Float3 averaged_colour(u32 rgb, const GasparHistogram& histogram) {
    Float3 result{};

    // Average each channel over the animation's texels, tinted by the colour.
    for (unsigned c = 0; c < 3; ++c) {
        double sum = 0;
        const float tint = float((rgb >> (c * 8)) & 255) / 128;

        // Sum the tinted texels.
        for (const auto& [pixel, n] : histogram.counts) {
            const float value =
                std::clamp(float((pixel >> (c * 8)) & 255) / 255 * tint, 0.0f, 1.0f);
            sum += double(linear(value)) * double(n);
        }

        // Existing shared emission sampling interpolates authored sRGB
        // vertex tint, then decodes it with the texture. A white texture
        // is implicit here, keeping the same material convention.
        result[c] = display(float(sum / double(histogram.total)));
    }

    return result;
}

// Appends the triangle `corners` with no diffuse colour, each corner emitting its `colours`;
// a degenerate triangle is dropped.
void append_emitting(
    std::vector<BakeTriangle>& triangles,
    const std::array<Float3, 3>& corners,
    const std::array<Float3, 3>& colours
) {
    BakeTriangle triangle;

    triangle.diffuse = {};
    triangle.emission = {1, 1, 1};
    triangle.emission_vertex_colour = true;
    triangle.vertices = corners;
    triangle.emission_colours = colours;
    const auto& a = triangle.vertices[0];
    const auto& b = triangle.vertices[1];
    const auto& c = triangle.vertices[2];

    // Degenerate triangles are dropped.
    if (std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) > 1e-8f) {
        triangles.push_back(triangle);
    }
}

// Appends the strip's 122 triangles through `positions`, each corner emitting its `emission`;
// degenerate triangles are dropped.
void append_strip(
    std::vector<BakeTriangle>& triangles,
    const std::array<Float3, 124>& positions,
    const std::array<Float3, 124>& emission
) {
    // The strip's 122 triangles, alternating winding.
    for (unsigned k = 0; k < 122; ++k) {
        const std::array<unsigned, 3> indices = k % 2 ? std::array<unsigned, 3>{k + 1, k, k + 2}
                                                      : std::array<unsigned, 3>{k, k + 1, k + 2};
        std::array<Float3, 3> corners{};
        std::array<Float3, 3> colours{};

        // Copy the triangle's corners and their emission.
        for (unsigned i = 0; i < 3; ++i) {
            corners[i] = positions[indices[i]];
            colours[i] = emission[indices[i]];
        }

        append_emitting(triangles, corners, colours);
    }
}

// One Going Commando liquid surface: four corners, a height and its emission.
struct Rac2Surface {
    std::array<std::array<float, 2>, 4> corners{};  // XY of each corner, in drawing order.
    float height = 0;                               // Z of the whole surface.
    Float3 emission{};                              // Linear emitted colour.
};

// Reads a Going Commando liquid `surface`; throws when a value is not finite or the emission is
// negative.
Rac2Surface read_rac2_surface(const json::Value& surface) {
    Rac2Surface result;
    auto& corners = result.corners;
    auto& emission = result.emission;

    // Read the four corners.
    for (unsigned k = 0; k < 4; ++k) {
        // Both axes.
        for (unsigned axis = 0; axis < 2; ++axis) {
            corners[k][axis] = float(surface["corners"][k][axis].number(NAN));
        }
    }

    result.height = float(surface["height"].number(NAN));

    // Read the emission.
    for (unsigned c = 0; c < 3; ++c) {
        emission[c] = float(surface["emission"][c].number(NAN));
    }

    // Every corner must be finite.
    for (const auto& corner : corners) {
        // A non-finite corner is a bad file.
        if (!std::isfinite(corner[0]) || !std::isfinite(corner[1])) {
            fail("Going Commando liquid corner is not finite");
        }
    }

    // The height must be finite and the emission not negative.
    if (!std::isfinite(result.height)
        || !(emission[0] >= 0 && emission[1] >= 0 && emission[2] >= 0)) {
        fail("Going Commando liquid height or emission is not valid");
    }

    return result;
}

// Appends the 7x7 grid of emitting quads over a Going Commando liquid `surface`.
void append_rac2_grid(std::vector<BakeTriangle>& triangles, const Rac2Surface& surface) {
    // One grid point: corner 0 + (corner 1 - corner 0) c/7 on the left, corner 3 + (corner 2 -
    // corner 3) c/7 on the right, and r/7 of the way between them (func_00303210).
    constexpr unsigned kCells = 7;
    const auto& corners = surface.corners;

    const auto point = [&](unsigned column, unsigned row) {
        const float u = float(column) / kCells;
        const float v = float(row) / kCells;
        const float lx = corners[0][0] + (corners[1][0] - corners[0][0]) * u;
        const float ly = corners[0][1] + (corners[1][1] - corners[0][1]) * u;
        const float rx = corners[3][0] + (corners[2][0] - corners[3][0]) * u;
        const float ry = corners[3][1] + (corners[2][1] - corners[3][1]) * u;
        return Float3{lx + (rx - lx) * v, ly + (ry - ly) * v, surface.height};
    };
    const std::array<Float3, 3> colours{surface.emission, surface.emission, surface.emission};

    // The surface is a 7x7 grid of quads.
    for (unsigned row = 0; row < kCells; ++row) {
        // One quad at a time.
        for (unsigned column = 0; column < kCells; ++column) {
            const std::array<Float3, 4> quad{
                point(column, row),
                point(column + 1, row),
                point(column, row + 1),
                point(column + 1, row + 1)
            };

            append_emitting(triangles, {quad[0], quad[1], quad[2]}, colours);
            append_emitting(triangles, {quad[2], quad[1], quad[3]}, colours);
        }
    }
}

// Reads the emission of an Up Your Arsenal liquid `surface`; throws when it is negative.
Float3 read_rac3_emission(const json::Value& surface) {
    Float3 emission{};

    // Read the emission.
    for (unsigned c = 0; c < 3; ++c) {
        emission[c] = float(surface["emission"][c].number(NAN));
    }

    // Emission must not be negative.
    if (!(emission[0] >= 0 && emission[1] >= 0 && emission[2] >= 0)) {
        fail("Up Your Arsenal liquid emission is not valid");
    }

    return emission;
}

// Reads the strip points of an Up Your Arsenal liquid `surface`; throws on one not finite.
std::vector<Float3> read_rac3_points(const json::Value& surface) {
    std::vector<Float3> points;

    // Read the strip's points.
    for (const auto& point : surface["points"].items()) {
        Float3 p{};

        // Each coordinate.
        for (unsigned axis = 0; axis < 3; ++axis) {
            p[axis] = float(point[axis].number(NAN));

            // A non-finite point is a bad file.
            if (!std::isfinite(p[axis])) {
                fail("Up Your Arsenal liquid point is not finite");
            }
        }

        points.push_back(p);
    }

    return points;
}

// Returns the emissive surfaces of the version 1 surface list `root`; throws `unsupported` when
// it is not one.
std::vector<const json::Value*> emissive_surfaces(
    const json::Value& root, const char* unsupported
) {
    // Only version 1 surface lists are read.
    if (root["version"].number() != 1 || !root["surfaces"].is_array()) {
        fail("{}", unsupported);
    }

    std::vector<const json::Value*> surfaces;

    // Each surface in the list.
    for (const auto& surface : root["surfaces"].items()) {
        // A surface that does not glow adds nothing.
        if (surface["emissive"].boolean()) {
            surfaces.push_back(&surface);
        }
    }

    return surfaces;
}

// Appends the emitting triangle strip through the points of an Up Your Arsenal liquid `surface`.
void append_rac3_strip(std::vector<BakeTriangle>& triangles, const json::Value& surface) {
    const Float3 emission = read_rac3_emission(surface);
    const auto points = read_rac3_points(surface);
    const std::array<Float3, 3> colours{emission, emission, emission};

    // A triangle strip: each point with the two before it.
    for (std::size_t i = 2; i < points.size(); ++i) {
        append_emitting(triangles, {points[i - 2], points[i - 1], points[i]}, colours);
    }
}
}  // namespace

std::vector<BakeTriangle> gaspar_liquid_triangles(
    assets::ByteView overlay, assets::ByteView index, assets::ByteView core, std::uint32_t record_at
) {
    using namespace assets;
    const auto sections = disc::parse_overlay_sections(overlay);
    // The level's draw callback draws this authored record (liquids.h). No scan of
    // arbitrary bright materials: only this reviewed liquid renderer contributes here.
    const auto record = overlay_bytes(sections, record_at, 0x40);
    const auto grid = read_gaspar_grid(record);
    const auto blocks = std::size_t(grid.cols / 7) * (grid.rows / 7);
    const auto colours = overlay_bytes(sections, record.read<u32>(0x34), blocks * 512);
    const auto order = find_strip_order(sections);
    const auto histogram = animation_histogram(record, index, core);
    std::map<u32, Float3> averaged;

    const auto colour_at = [&](std::size_t at) {
        const u32 rgb = colours.read<u32>(at) & 0x00FFFFFF;

        // A colour already averaged is reused.
        if (const auto found = averaged.find(rgb); found != averaged.end()) {
            return found->second;
        }

        const auto result = averaged_colour(rgb, histogram);

        averaged.emplace(rgb, result);
        return result;
    };
    std::vector<BakeTriangle> triangles;

    triangles.reserve(blocks * 98);
    std::size_t block = 0;

    // Emit each 7x7 block of the grid.
    for (unsigned by = 0; by < grid.rows / 7; ++by) {
        // One block at a time.
        for (unsigned bx = 0; bx < grid.cols / 7; ++bx, ++block) {
            std::array<Float3, 124> positions;
            std::array<Float3, 124> emission;

            // Place each strip vertex of the block.
            for (unsigned k = 0; k < order.size(); ++k) {
                const unsigned point = order[k] / 8;
                const unsigned row = point / 8;

                positions[k] =
                    {grid.origin[0] + float(bx * 7 + point % 8) * grid.sx,
                     grid.origin[1] + float(by * 7 + row) * grid.sy,
                     grid.origin[2]};
                emission[k] = colour_at(block * 512 + 16 + static_cast<std::size_t>(k * 4));
            }

            append_strip(triangles, positions, emission);
        }
    }

    return triangles;
}

std::vector<BakeTriangle> rac2_liquid_triangles(const json::Value& root) {
    std::vector<BakeTriangle> triangles;

    // Each emissive surface becomes a grid of triangles.
    for (const auto* surface :
         emissive_surfaces(root, "Unsupported Going Commando liquid surfaces")) {
        append_rac2_grid(triangles, read_rac2_surface(*surface));
    }

    return triangles;
}

std::vector<BakeTriangle> rac3_liquid_triangles(const json::Value& root) {
    std::vector<BakeTriangle> triangles;

    // Each emissive surface's strip becomes triangles.
    for (const auto* surface :
         emissive_surfaces(root, "Unsupported Up Your Arsenal liquid surfaces")) {
        append_rac3_strip(triangles, *surface);
    }

    return triangles;
}
}  // namespace openrac::lighting
