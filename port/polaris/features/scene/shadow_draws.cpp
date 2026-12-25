// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow casters' draw lists of shadow_draws.h: the grouping of primitives into ranges and the
// cutting of ranges into bounded chunks.

#include "polaris/features/scene/shadow_draws.h"

#include <algorithm>
#include <cmath>

namespace openrac::scene {

namespace {

// Sets `chunk`'s box to hold every vertex its indices name. `bounded` is false when an index is
// past the vertices or a coordinate is not finite.
void bound_chunk(
    ShadowGeometryRange& chunk,
    std::span<const Vertex> vertices,
    std::span<const std::uint32_t> indices
) {
    chunk.bounded = true;
    chunk.low.fill(3e38f);
    chunk.high.fill(-3e38f);

    // Grow the box over every vertex the chunk's indices name.
    for (std::size_t i = chunk.draw.first; i < std::size_t(chunk.draw.first) + chunk.draw.count;
         ++i) {
        // An index past the vertices leaves the chunk with no valid box.
        if (indices[i] >= vertices.size()) {
            chunk.bounded = false;
            break;
        }

        const auto& p = vertices[indices[i]].position;

        // A NaN or infinite coordinate makes the box invalid.
        for (unsigned k = 0; k < 3; ++k) {
            chunk.bounded &= std::isfinite(p[k]);
            chunk.low[k] = std::min(chunk.low[k], p[k]);
            chunk.high[k] = std::max(chunk.high[k], p[k]);
        }
    }
}

}  // namespace

bool breaks_run(const ShadowDrawRange& run, std::uint32_t first, bool solid) {
    return run.count && (first != run.first + run.count || solid != run.solid);
}

void extend_run(ShadowDrawRange& run, std::uint32_t first, std::uint32_t count, bool solid) {
    // A new run starts at this primitive.
    if (!run.count) {
        run.first = first;
        run.solid = solid;
    }

    run.count += count;
}

std::vector<ShadowDrawRange> prepare_shadow_draws(
    std::span<const Primitive> primitives,
    std::span<const Material> materials,
    const std::vector<bool>& solid_primitives,
    bool allow_solid
) {
    std::vector<ShadowDrawRange> draws;
    ShadowDrawRange run;

    // Closes the open run of opaque primitives, if it has any indices.
    const auto flush = [&] {
        // An empty run has nothing to draw.
        if (run.count) {
            draws.push_back(run);
            run = {};
        }
    };

    // Each primitive either joins the open run, takes a range of its own, or casts no shadow.
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        const auto& primitive = primitives[i];
        const auto& material = materials[static_cast<std::size_t>(primitive.material)];

        // Metal, blended and mostly transparent materials cast no shadow, and break the run.
        if (material.metal || material.blend || material.colour[3] < .5f) {
            flush();
        } else if (!material.cutout && material.colour[3] >= 1) {
            // Fully opaque primitives with no cutout join the run.
            const bool solid = allow_solid && solid_primitives[i];

            // A gap in the indices or a change of shader starts a new run.
            if (breaks_run(run, primitive.first_index, solid)) {
                flush();
            }

            extend_run(run, primitive.first_index, primitive.index_count, solid);
        } else {
            // Alpha-tested primitives keep their material and are drawn on their own.
            flush();
            draws.push_back(
                {primitive.first_index, primitive.index_count, primitive.material, false}
            );
        }
    }

    flush();

    return draws;
}

std::vector<ShadowGeometryRange> prepare_shadow_geometry(
    std::span<const ShadowDrawRange> draws,
    std::span<const Vertex> vertices,
    std::span<const std::uint32_t> indices
) {
    // Solid ranges are cut into chunks of 128 triangles, each culled on its own.
    constexpr unsigned kChunkIndices = 128 * 3;
    std::vector<ShadowGeometryRange> result;

    // Each range becomes one or more chunks.
    for (const auto& draw : draws) {
        const auto end = std::size_t(draw.first) + draw.count;

        // A range that is not whole triangles, or runs past the indices, is kept whole, unbounded.
        if (draw.count % 3 != 0 || end > indices.size()) {
            result.push_back({draw});
            continue;
        }

        // Solid ranges are cut into chunks; other ranges come out as one chunk.
        for (unsigned offset = 0; offset < draw.count;) {
            ShadowGeometryRange chunk{
                {draw.first + offset,
                 draw.solid ? std::min(kChunkIndices, draw.count - offset) : draw.count,
                 draw.material,
                 draw.solid}
            };
            bound_chunk(chunk, vertices, indices);
            offset += chunk.draw.count;
            result.push_back(chunk);
        }
    }

    return result;
}

}  // namespace openrac::scene
