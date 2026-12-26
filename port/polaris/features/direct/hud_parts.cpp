// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The HUD's move to the sides of a wide target (hud_parts.h): parts that overlap are one element,
// and an element goes out by where its middle is.

#include "polaris/features/direct/hud_parts.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace openrac::renderer {
namespace {

// Past the middle third on each side: what is across the middle is no side's. The triangles
// are the frame's only: what the HUD draws off-screen goes with the sprite that shows it.
// Triangles that overlap are one element and move together, or a long panel would come apart
// where it crosses the middle third.
constexpr float kHudMiddle = 56.0f / 256.0f;

// A part of the HUD that moves out to its side (hud_side's triangles, place_items' items): its first
// vertex, its box in clip space, and its parent among the parts whose boxes overlap it.
struct HudPart {
    std::uint32_t first;
    float left, right, top, bottom;
    int parent;
};

// The glyph runs of a HUD side's triangles: each triangle's run, and each run's left and right
// edge (empty with stretching off).
struct GlyphRuns {
    std::vector<int> run;
    std::vector<std::pair<float, float>> extent;
};

// Returns the root of part `n`'s element.
int part_root(std::vector<HudPart>& parts, int n) {
    // Follow the parents to the root, halving the path as it goes.
    while (parts[static_cast<std::size_t>(n)].parent != n) {
        auto& parent = parts[static_cast<std::size_t>(n)].parent;

        parent = parts[static_cast<std::size_t>(parent)].parent;
        n = parent;
    }

    return n;
}

// Puts every two parts whose boxes overlap in one element.
void join_overlapping(std::vector<HudPart>& parts) {
    // Join every two parts whose bounding boxes overlap.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        // Each later triangle against this one.
        for (std::size_t k = i + 1; k < parts.size(); ++k) {
            const HudPart& p = parts[i];
            const HudPart& q = parts[k];

            // Overlapping boxes put the two in one element.
            if (p.left <= q.right && q.left <= p.right && p.top <= q.bottom && q.top <= p.bottom) {
                parts[static_cast<std::size_t>(part_root(parts, static_cast<int>(k)))].parent =
                    part_root(parts, static_cast<int>(i));
            }
        }
    }
}

// Returns each part's element's left and right edge, by the element's root.
std::vector<std::pair<float, float>> part_extents(std::vector<HudPart>& parts) {
    std::vector<std::pair<float, float>> extent(
        parts.size(), {std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()}
    );

    // Find each element's left and right edge.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto& e = extent[static_cast<std::size_t>(part_root(parts, static_cast<int>(i)))];

        e.first = std::min(e.first, parts[i].left);
        e.second = std::max(e.second, parts[i].right);
    }

    return extent;
}

// The box of an element in clip space.
struct PartBox {
    float left = std::numeric_limits<float>::max();
    float right = std::numeric_limits<float>::lowest();
    float top = std::numeric_limits<float>::max();
    float bottom = std::numeric_limits<float>::lowest();
};

// Returns the box of each part's element, by the element's root.
std::vector<PartBox> part_boxes(std::vector<HudPart>& parts) {
    std::vector<PartBox> boxes(parts.size());

    // Grow each element's box by its parts.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        PartBox& e = boxes[static_cast<std::size_t>(part_root(parts, static_cast<int>(i)))];

        e.left = std::min(e.left, parts[i].left);
        e.right = std::max(e.right, parts[i].right);
        e.top = std::min(e.top, parts[i].top);
        e.bottom = std::max(e.bottom, parts[i].bottom);
    }

    return boxes;
}

// Returns the frame's triangles drawn since vertex `since` (not those of off-screen targets),
// newest draw first, each its own element.
std::vector<HudPart> hud_triangles(
    std::span<const DirectDraw> draws, std::span<const DirectVertex> vertices, std::uint32_t since
) {
    std::vector<HudPart> triangles;

    // Collect the frame's triangles drawn since the side opened, newest draw first.
    for (auto d = draws.rbegin(); d != draws.rend() && d->first + d->count > since; ++d) {
        // Draws to an off-screen target, or with nothing in them, are skipped.
        if (d->state.target != 0 || d->count == 0) {
            continue;
        }

        // Each triangle of the draw since the side opened.
        for (std::uint32_t i = std::max(d->first, since); i + 3 <= d->first + d->count; i += 3) {
            const auto& a = vertices[i];
            const auto& b = vertices[i + 1];
            const auto& c = vertices[i + 2];

            triangles.push_back(
                {i,
                 std::min({a.x, b.x, c.x}),
                 std::max({a.x, b.x, c.x}),
                 std::min({a.y, b.y, c.y}),
                 std::max({a.y, b.y, c.y}),
                 static_cast<int>(triangles.size())}
            );
        }
    }

    return triangles;
}

// Returns the side each part goes to with a split line at `line` in clip space: -1 left, 1 right.
std::vector<int> hud_split_sides(const std::vector<HudPart>& parts, float line) {
    // A piece near the line (a bar's tip, its neighbour's corner, which overlap) goes with
    // the clear piece drawn nearest before it: the game draws each bar's pieces together.
    constexpr float kBand = 0.03f;
    std::vector<std::size_t> order(parts.size());

    // Number the parts, then sort them by the order they were drawn in.
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }

    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return parts[a].first < parts[b].first;
    });
    std::vector<int> to(parts.size(), 0);  // -1 left, 1 right

    // A piece clear of the line goes to the side its centre is on.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const float centre = (parts[i].left + parts[i].right) / 2.0f;

        // A piece inside the band is decided below.
        if (std::abs(centre - line) > kBand) {
            to[i] = centre < line ? -1 : 1;
        }
    }

    // A piece in the band takes the side of the nearest clear piece drawn before it, else
    // after it.
    for (std::size_t n = 0; n < order.size(); ++n) {
        const std::size_t i = order[n];

        // A piece already on a side keeps it.
        if (to[i] != 0) {
            continue;
        }

        int side = 0;

        // Look back for the nearest piece drawn before it with a side.
        for (std::size_t back = n; back-- > 0 && side == 0;) {
            side = to[order[back]];
        }

        // Then forward, when none came before.
        for (std::size_t on = n + 1; on < order.size() && side == 0; ++on) {
            side = to[order[on]];
        }

        const float centre = (parts[i].left + parts[i].right) / 2.0f;

        // With no clear piece either way, its own centre decides.
        if (side == 0) {
            side = centre < line ? -1 : 1;
        }

        to[i] = side;
    }

    return to;
}

// Moves the parts left of the split line at `line` (clip space)
// out as one block to the left edge, and the rest to the right, each `move` past it.
void move_hud_blocks(
    const std::vector<HudPart>& parts, std::vector<DirectVertex>& vertices, float line, float move
) {
    // Two blocks, either side of the line, each out to its edge whole.
    constexpr float kBlockMargin = 16.0f / 320.0f;

    const std::vector<int> to = hud_split_sides(parts, line);

    float left = std::numeric_limits<float>::max();
    float right = std::numeric_limits<float>::lowest();

    // Find each block's outer edge.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        // Left pieces set the left edge; right pieces the right.
        if (to[i] < 0) {
            left = std::min(left, parts[i].left);
        } else {
            right = std::max(right, parts[i].right);
        }
    }

    const float to_left = -(move + std::max(0.0f, left + 1.0f - kBlockMargin));
    const float to_right = move + std::max(0.0f, 1.0f - right - kBlockMargin);

    // Move every triangle by its block's shift.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const float shift = to[i] < 0 ? to_left : to_right;

        // The three vertices of the triangle.
        for (std::uint32_t k = parts[i].first; k < parts[i].first + 3; ++k) {
            vertices[k].x += shift;
        }
    }
}

// Returns the root of triangle `n`'s run.
int run_root(const std::vector<int>& run, int n) {
    // Follow the links to the run's first triangle.
    while (run[static_cast<std::size_t>(n)] != n) {
        n = run[static_cast<std::size_t>(n)];
    }

    return n;
}

// Joins the glyphs of one line that are close together into runs.
void join_glyph_runs(const std::vector<HudPart>& parts, std::vector<int>& run) {
    // A small part is a glyph or an icon when it is low: the glyphs of one line of text (close
    // together, on the same height) are one run, which goes out as a whole, so a line across
    // the middle of a panel is never split into the pieces left, middle and right of it.
    constexpr float kGlyphHeight = 32.0f / 208.0f;
    constexpr float kRunGap = 12.0f / 256.0f;

    const auto glyph = [&](const HudPart& t) {
        return t.right - t.left < kHudMiddle && t.bottom - t.top < kGlyphHeight;
    };

    // Join every two glyphs on one line that are close together.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const HudPart& p = parts[i];

        // Only glyphs join runs.
        if (!glyph(p)) {
            continue;
        }

        // Each later triangle against this one.
        for (std::size_t k = i + 1; k < parts.size(); ++k) {
            const HudPart& q = parts[k];
            const float shared = std::min(p.bottom, q.bottom) - std::max(p.top, q.top);
            const float lower = std::min(p.bottom - p.top, q.bottom - q.top) / 2.0f;

            // Two glyphs sharing over half their height and within kRunGap of each other
            // are one run.
            if (glyph(q) && shared > lower && p.left <= q.right + kRunGap
                && q.left <= p.right + kRunGap) {
                run[static_cast<std::size_t>(run_root(run, static_cast<int>(k)))] =
                    run_root(run, static_cast<int>(i));
            }
        }
    }
}

// Returns the glyph runs of a HUD side's triangles (stretching on).
GlyphRuns glyph_runs(const std::vector<HudPart>& parts) {
    GlyphRuns runs{std::vector<int>(parts.size()), {}};
    std::vector<int>& run = runs.run;
    std::vector<std::pair<float, float>>& run_extent = runs.extent;

    // Each triangle starts as its own run.
    for (std::size_t i = 0; i < run.size(); ++i) {
        run[i] = static_cast<int>(i);
    }

    join_glyph_runs(parts, run);
    run_extent.assign(
        parts.size(), {std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()}
    );

    // Find each run's left and right edge.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto& e = run_extent[static_cast<std::size_t>(run_root(run, static_cast<int>(i)))];

        e.first = std::min(e.first, parts[i].left);
        e.second = std::max(e.second, parts[i].right);
        run[i] = run_root(run, static_cast<int>(i));
    }

    return runs;
}

// Moves a part of a frame round the screen (stretching on) out by `move`: whole by its run's or its
// own centre when it is small, else by each vertex.
void stretch_hud_part(
    const HudPart& t,
    const std::pair<float, float>& r,
    std::vector<DirectVertex>& vertices,
    float move
) {
    // A frame round the screen. A small part (a glyph, a corner) goes out whole by
    // where it is, so it keeps its shape; a line of glyphs by where the line is; a
    // long one (an edge, a bar's fill) by each corner, so it grows to the sides. The
    // line is a little wider than the middle third: a bar ends at a box on the
    // middle, and both its corners there stay.
    constexpr float kStretchMiddle = 64.0f / 256.0f;

    const float centre =
        r.first <= r.second ? (r.first + r.second) / 2.0f : (t.left + t.right) / 2.0f;
    const bool whole = t.right - t.left < kHudMiddle;

    // Each vertex past kStretchMiddle moves out to its side.
    for (std::uint32_t k = t.first; k < t.first + 3; ++k) {
        const float x = whole ? centre : vertices[k].x;

        // Vertices near the middle stay.
        if (std::abs(x) >= kStretchMiddle) {
            vertices[k].x += x < 0.0f ? -move : move;
        }
    }
}

// Moves each element of a HUD side out to its side by `move`, or stretches it (with `runs` from
// glyph_runs) when it is a frame round the screen; an element in the middle third stays.
void move_hud_elements(
    std::vector<HudPart>& parts,
    const GlyphRuns& runs,
    std::vector<DirectVertex>& vertices,
    float move,
    bool stretch
) {
    const std::vector<std::pair<float, float>> extent = part_extents(parts);

    // Move each triangle by its element's place.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& e = extent[static_cast<std::size_t>(part_root(parts, static_cast<int>(i)))];
        const float mid = (e.first + e.second) / 2.0f;

        // With stretching on, an element across the middle third is a frame round the screen.
        if (stretch && e.first < -kHudMiddle && e.second > kHudMiddle) {
            const auto& r = runs.extent[static_cast<std::size_t>(runs.run[i])];

            stretch_hud_part(parts[i], r, vertices, move);
            continue;
        }

        // An element whose middle is in the middle third stays.
        if (std::abs(mid) < kHudMiddle) {
            continue;
        }

        // The element moves whole to its side.
        for (std::uint32_t k = parts[i].first; k < parts[i].first + 3; ++k) {
            vertices[k].x += mid < 0.0f ? -move : move;
        }
    }
}

// Returns the items of a HUD placement (each two triangles from its first vertex), each its own
// element.
std::vector<HudPart> placed_items(
    std::span<const PlacedItem> placed, std::span<const DirectVertex> vertices
) {
    std::vector<HudPart> items;

    items.reserve(placed.size());

    // Find each item's bounding box from its six vertices.
    for (const auto& [first, line] : placed) {
        HudPart e{
            first,
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::lowest(),
            static_cast<int>(items.size())
        };

        // The item's vertices, as far as the list goes.
        for (std::uint32_t k = first; k < first + 6 && k < vertices.size(); ++k) {
            e.left = std::min(e.left, vertices[k].x);
            e.right = std::max(e.right, vertices[k].x);
            e.top = std::min(e.top, vertices[k].y);
            e.bottom = std::max(e.bottom, vertices[k].y);
        }

        items.push_back(e);
    }

    return items;
}

// Puts the items of each line of text in one element: the gaps between its words are part of it.
// The items of a line come one after another.
void join_lines(std::vector<HudPart>& items, std::span<const PlacedItem> placed) {
    for (std::size_t i = 1; i < items.size(); ++i) {
        if (placed[i].line != 0 && placed[i].line == placed[i - 1].line) {
            items[static_cast<std::size_t>(part_root(items, static_cast<int>(i)))].parent =
                part_root(items, static_cast<int>(i) - 1);
        }
    }
}

}  // namespace

void move_hud_side(
    std::span<const DirectDraw> draws,
    std::vector<DirectVertex>& vertices,
    std::uint32_t since,
    const HudMove& side
) {
    std::vector<HudPart> triangles = hud_triangles(draws, vertices, since);

    // Nothing was drawn while the side was open.
    if (triangles.empty()) {
        return;
    }

    join_overlapping(triangles);

    // With a split line, each piece goes to the block on its side, and the whole block moves.
    if (side.split) {
        move_hud_blocks(triangles, vertices, *side.split, side.distance);
        return;
    }

    const GlyphRuns runs =
        side.stretch ? glyph_runs(triangles) : GlyphRuns{std::vector<int>(triangles.size()), {}};

    move_hud_elements(triangles, runs, vertices, side.distance, side.stretch);
}

void move_hud_items(
    std::span<const PlacedItem> placed,
    std::vector<DirectVertex>& vertices,
    const HudItemsMove& move
) {
    std::vector<HudPart> items = placed_items(placed, vertices);

    join_overlapping(items);
    join_lines(items, placed);
    const std::vector<PartBox> boxes = part_boxes(items);

    // Move each item by its element's place.
    for (std::size_t i = 0; i < items.size(); ++i) {
        const PartBox& e = boxes[static_cast<std::size_t>(part_root(items, static_cast<int>(i)))];
        const float x = (e.left + e.right) / 2.0f - move.middle[0];
        const float y = (e.top + e.bottom) / 2.0f - move.middle[1];
        // An element whose middle is in the middle third stays, each way by itself.
        const float across = std::abs(x) < move.band[0] ? 0.0f : std::copysign(move.across, x);
        const float down = std::abs(y) < move.band[1] ? 0.0f : std::copysign(move.down, y);

        // The item's vertices move whole to its side.
        for (std::uint32_t k = items[i].first; k < items[i].first + 6 && k < vertices.size(); ++k) {
            vertices[k].x += across;
            vertices[k].y += down;
        }
    }
}

}  // namespace openrac::renderer
