// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads liquid surfaces for the bake (liquids.h) and turns each lit one into emitting triangles.

#include "enhanced/tools/baker/sources/liquids.h"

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
}  // namespace

std::vector<BakeTriangle> gaspar_liquid_triangles(
    assets::ByteView overlay, assets::ByteView index, assets::ByteView core, std::uint32_t record_at
) {
    using namespace assets;
    const auto sections = disc::parse_overlay_sections(overlay);

    const auto read = [&](u32 address, std::size_t count) {
        const auto bytes = disc::read_overlay(sections, address, count);

        // The liquid's data must be inside the loaded overlay.
        if (!bytes) {
            fail("Gaspar liquid data is outside the loaded overlay");
        }

        return *bytes;
    };
    // The level's draw callback draws this authored record (liquids.h). No scan of
    // arbitrary bright materials: only this reviewed liquid renderer contributes here.
    const auto record = read(record_at, 0x40);
    Float3 origin{};

    // The grid's origin.
    for (unsigned c = 0; c < 3; ++c) {
        origin[c] = record.read<float>(c * 4);
    }

    const float sx = record.read<float>(16), sy = record.read<float>(20);
    const auto cols = record.read<u16>(24), rows = record.read<u16>(26);

    // The grid's values must be finite.
    for (float v : {origin[0], origin[1], origin[2], sx, sy}) {
        // A non-finite value is not a grid.
        if (!std::isfinite(v)) {
            fail("Gaspar liquid grid is not finite");
        }
    }

    // The grid must be at most 512 cells a side, in blocks of seven.
    if (sx <= 0 || sy <= 0 || !cols || !rows || cols > 512 || rows > 512 || cols % 7 || rows % 7) {
        fail("Unsupported Gaspar liquid grid");
    }

    const auto blocks = std::size_t(cols / 7) * (rows / 7);
    const auto colours = read(record.read<u32>(0x34), blocks * 512);

    // Find the authored 124-index strip table, whose first row alternates
    // neighbouring grid rows. Derive the search pattern from that layout.
    std::optional<std::array<u16, 124>> order;

    // Find the strip table in the overlay's sections.
    for (const auto& section : sections) {
        // Kind 8 sections are skipped.
        if (section.kind == 8) {
            continue;
        }

        const ByteView bytes(section.data);

        // Look for the table's known first eight entries at each even offset.
        for (std::size_t at = 0; at + 16 <= bytes.size(); at += 2) {
            bool match = true;

            // The first entries step 8 and 64 in turn.
            for (unsigned i = 0; i < 8; ++i) {
                // One entry that differs rules out the offset.
                if (bytes.read<u16>(at + i * 2) != (i / 2) * 8 + (i % 2) * 64) {
                    match = false;
                    break;
                }
            }

            // Not the table.
            if (!match) {
                continue;
            }

            // Two matches are ambiguous.
            if (order) {
                fail("Ambiguous Gaspar liquid strip table");
            }

            std::array<u16, 124> candidate{};

            // Read the whole table.
            for (unsigned i = 0; i < candidate.size(); ++i) {
                candidate[i] = bytes.read<u16>(at + i * 2);

                // An entry must be a multiple of 8 up to 504.
                if (candidate[i] > 504 || candidate[i] % 8) {
                    fail("Invalid Gaspar liquid strip index");
                }
            }

            order = candidate;
        }
    }

    // The table must be found.
    if (!order) {
        fail("Missing Gaspar liquid strip table");
    }

    const auto first = record.read<u16>(0x3c);
    const auto frames = record.read<u8>(0x3e);

    // Only the 16-frame animation from frame 44 is supported.
    if (first != 44 || frames != 16) {
        fail("Unsupported Gaspar liquid animation");
    }

    const auto count = index.read<u32>(0x58), table = index.read<u32>(0x5c);
    const auto bank = index.read<u32>(0x68);
    std::map<u32, std::size_t> histogram;
    std::size_t total = 0;

    // Every animation frame must be a 64x64 texture.
    for (unsigned frame = first; frame < unsigned(first) + frames; ++frame) {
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
        for (u8 p : pixels.span()) {
            const u32 rgb = palette.read<u32>(std::size_t(p) * 4) & 0x00ffffff;

            ++histogram[rgb];
            ++total;
        }
    }

    std::map<u32, Float3> averaged;

    const auto colour_at = [&](std::size_t at) {
        const u32 rgb = colours.read<u32>(at) & 0x00ffffff;

        // A colour already averaged is reused.
        if (const auto found = averaged.find(rgb); found != averaged.end()) {
            return found->second;
        }

        Float3 result{};

        // Average each channel over the animation's texels, tinted by the colour.
        for (unsigned c = 0; c < 3; ++c) {
            double sum = 0;
            const float tint = float((rgb >> (c * 8)) & 255) / 128;

            // Sum the tinted texels.
            for (const auto& [pixel, n] : histogram) {
                const float value =
                    std::clamp(float((pixel >> (c * 8)) & 255) / 255 * tint, 0.0f, 1.0f);
                sum += double(linear(value)) * double(n);
            }

            // Existing shared emission sampling interpolates authored sRGB
            // vertex tint, then decodes it with the texture. A white texture
            // is implicit here, keeping the same material convention.
            result[c] = display(float(sum / double(total)));
        }

        averaged.emplace(rgb, result);
        return result;
    };
    std::vector<BakeTriangle> triangles;

    triangles.reserve(blocks * 98);
    std::size_t block = 0;

    // Emit each 7x7 block of the grid.
    for (unsigned by = 0; by < rows / 7; ++by) {
        // One block at a time.
        for (unsigned bx = 0; bx < cols / 7; ++bx, ++block) {
            std::array<Float3, 124> positions, emission;

            // Place each strip vertex of the block.
            for (unsigned k = 0; k < order->size(); ++k) {
                const unsigned point = (*order)[k] / 8;

                positions[k] =
                    {origin[0] + float(bx * 7 + point % 8) * sx,
                     origin[1] + float(by * 7 + point / 8) * sy,
                     origin[2]};
                emission[k] = colour_at(block * 512 + 16 + k * 4);
            }

            // The strip's 122 triangles, alternating winding.
            for (unsigned k = 0; k < 122; ++k) {
                const std::array<unsigned, 3> indices =
                    k % 2 ? std::array<unsigned, 3>{k + 1, k, k + 2}
                          : std::array<unsigned, 3>{k, k + 1, k + 2};
                BakeTriangle triangle;

                triangle.diffuse = {};
                triangle.emission = {1, 1, 1};
                triangle.emission_vertex_colour = true;

                // Copy the triangle's corners and their emission.
                for (unsigned i = 0; i < 3; ++i) {
                    triangle.vertices[i] = positions[indices[i]];
                    triangle.emission_colours[i] = emission[indices[i]];
                }

                const auto& a = triangle.vertices[0];
                const auto& b = triangle.vertices[1];
                const auto& c = triangle.vertices[2];

                // Degenerate triangles are dropped.
                if (std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]))
                    > 1e-8f) {
                    triangles.push_back(triangle);
                }
            }
        }
    }

    return triangles;
}

std::vector<BakeTriangle> rac2_liquid_triangles(const json::Value& root) {
    using namespace assets;
    // One grid point: corner 0 + (corner 1 - corner 0) c/7 on the left, corner 3 + (corner 2 -
    // corner 3) c/7 on the right, and r/7 of the way between them (func_00303210).
    constexpr unsigned kCells = 7;

    // Only version 1 surface lists are read.
    if (root["version"].number() != 1 || !root["surfaces"].is_array()) {
        fail("Unsupported Going Commando liquid surfaces");
    }

    std::vector<BakeTriangle> triangles;

    // Each emissive surface becomes a grid of triangles.
    for (const auto& surface : root["surfaces"].items()) {
        // A surface that does not glow adds nothing.
        if (!surface["emissive"].boolean()) {
            continue;
        }

        std::array<std::array<float, 2>, 4> corners{};

        // Read the four corners.
        for (unsigned k = 0; k < 4; ++k) {
            // Both axes.
            for (unsigned axis = 0; axis < 2; ++axis) {
                corners[k][axis] = float(surface["corners"][k][axis].number(NAN));
            }
        }

        const float height = float(surface["height"].number(NAN));
        Float3 emission{};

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
        if (!std::isfinite(height) || !(emission[0] >= 0 && emission[1] >= 0 && emission[2] >= 0)) {
            fail("Going Commando liquid height or emission is not valid");
        }

        const auto point = [&](unsigned column, unsigned row) {
            const float u = float(column) / kCells, v = float(row) / kCells;
            const float lx = corners[0][0] + (corners[1][0] - corners[0][0]) * u;
            const float ly = corners[0][1] + (corners[1][1] - corners[0][1]) * u;
            const float rx = corners[3][0] + (corners[2][0] - corners[3][0]) * u;
            const float ry = corners[3][1] + (corners[2][1] - corners[3][1]) * u;
            return Float3{lx + (rx - lx) * v, ly + (ry - ly) * v, height};
        };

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

                // Two triangles per quad.
                for (const auto& corners3 :
                     {std::array<unsigned, 3>{0, 1, 2}, std::array<unsigned, 3>{2, 1, 3}}) {
                    BakeTriangle triangle;

                    triangle.diffuse = {};
                    triangle.emission = {1, 1, 1};
                    triangle.emission_vertex_colour = true;

                    // Copy the triangle's corners and their emission.
                    for (unsigned i = 0; i < 3; ++i) {
                        triangle.vertices[i] = quad[corners3[i]];
                        triangle.emission_colours[i] = emission;
                    }

                    const auto& a = triangle.vertices[0];
                    const auto& b = triangle.vertices[1];
                    const auto& c = triangle.vertices[2];

                    // Degenerate triangles are dropped.
                    if (std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]))
                        > 1e-8f) {
                        triangles.push_back(triangle);
                    }
                }
            }
        }
    }

    return triangles;
}

std::vector<BakeTriangle> rac3_liquid_triangles(const json::Value& root) {
    using namespace assets;

    // Only version 1 surface lists are read.
    if (root["version"].number() != 1 || !root["surfaces"].is_array()) {
        fail("Unsupported Up Your Arsenal liquid surfaces");
    }

    std::vector<BakeTriangle> triangles;

    // Each emissive surface's strip becomes triangles.
    for (const auto& surface : root["surfaces"].items()) {
        // A surface that does not glow adds nothing.
        if (!surface["emissive"].boolean()) {
            continue;
        }

        Float3 emission{};

        // Read the emission.
        for (unsigned c = 0; c < 3; ++c) {
            emission[c] = float(surface["emission"][c].number(NAN));
        }

        // Emission must not be negative.
        if (!(emission[0] >= 0 && emission[1] >= 0 && emission[2] >= 0)) {
            fail("Up Your Arsenal liquid emission is not valid");
        }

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

        // A triangle strip: each point with the two before it.
        for (std::size_t i = 2; i < points.size(); ++i) {
            BakeTriangle triangle;

            triangle.diffuse = {};
            triangle.emission = {1, 1, 1};
            triangle.emission_vertex_colour = true;
            triangle.vertices = {points[i - 2], points[i - 1], points[i]};

            // Every vertex of the triangle emits the surface's colour.
            for (unsigned k = 0; k < 3; ++k) {
                triangle.emission_colours[k] = emission;
            }

            const auto& a = triangle.vertices[0];
            const auto& b = triangle.vertices[1];
            const auto& c = triangle.vertices[2];

            // Degenerate triangles are dropped.
            if (std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) > 1e-8f) {
                triangles.push_back(triangle);
            }
        }
    }

    return triangles;
}
}  // namespace openrac::lighting
