// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Expand render structure picks into connected geometry and free-probe receivers.

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <stdexcept>

#include "common/log.h"
#include "polaris/enhanced/lighting/bake_material.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/environment_bake.h"
#include "polaris/enhanced/lighting/interior_inference_internal.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/planning/structure_hint_fields.h"
#include "polaris/enhanced/tools/baker/planning/structure_hints.h"
#include "polaris/enhanced/tools/baker/sources/scene_geometry.h"

namespace openrac::lighting {
using namespace structure_hint_detail;

namespace {
using interiors::detail::add;
using interiors::detail::cross;
using interiors::detail::dot;
using interiors::detail::length;
using interiors::detail::mul;
using interiors::detail::sub;

struct RenderPick {
    std::size_t triangle;
    Float3 view;
    Float2 barycentric;
};

// Sample a triangle in the picked primitive, including the exact hit on its triangle.
void sample_render_triangle(
    const BakeScene& scene,
    std::size_t index,
    const RenderPick& pick,
    float spacing,
    std::vector<PlayableSurfaceSample>& samples
) {
    const auto& triangle = scene.triangles[index];

    const auto& [a, b, c] = triangle.vertices;
    const auto ab = sub(b, a), ac = sub(c, a);
    auto normal = cross(ab, ac);

    normal = mul(normal, (dot(normal, pick.view) < 0 ? -1.f : 1.f) / length(normal));
    const auto sample = [&](float u, float v) {
        if (bake_detail::material_opacity(scene, triangle, u, v) < triangle.alpha_cutoff) {
            return;
        }

        if (samples.size() >= 524'288) {
            throw std::runtime_error("structure render picks exceed the receiver budget");
        }

        const auto position = add(a, add(mul(ab, u), mul(ac, v)));
        samples.push_back({position, normal, pick.view, 0, false, 0, false, true});
    };

    if (index == pick.triangle) {
        sample(pick.barycentric[0], pick.barycentric[1]);
    }

    const int steps = int(std::clamp(
        std::ceil(std::max({length(ab), length(ac), length(sub(c, b))}) / spacing), 1.f, 32.f
    ));
    const float inv_steps = 1.f / static_cast<float>(steps);

    for (int u = 0; u < steps; ++u) {
        for (int v = 0; v < steps - u; ++v) {
            sample(
                (static_cast<float>(u) + 1.f / 3) * inv_steps,
                (static_cast<float>(v) + 1.f / 3) * inv_steps
            );
        }
    }
}
}  // namespace

bool has_structure_render_picks(const std::filesystem::path& level) {
    const auto file = level / "structure-hints.json";

    if (!std::filesystem::is_regular_file(file)) {
        return false;
    }

    const auto doc = bake_json::document(file);

    return std::ranges::any_of(doc["hints"].items(), [](const auto& hint) {
        const auto& picks = hint["render_picks"];
        return !picks.is_null() && (!picks.is_array() || !picks.items().empty());
    });
}

std::vector<std::uint32_t> render_surface_components(const BakeScene& scene) {
    // Weld export seams within the same 1/1024-unit coordinate lattice. A shared point alone
    // cannot connect two surfaces.
    using Vertex = std::array<std::int64_t, 3>;
    using Edge = std::array<Vertex, 2>;
    std::vector<std::uint32_t> components(scene.triangles.size());

    std::iota(components.begin(), components.end(), 0u);
    const auto root = [&](std::uint32_t index) {
        while (components[index] != index) {
            components[index] = components[components[index]];
            index = components[index];
        }

        return index;
    };
    std::map<Edge, std::uint32_t> edges;

    for (std::uint32_t i = 0; i < components.size(); ++i) {
        std::array<Vertex, 3> vertices{};

        for (unsigned corner = 0; corner < 3; ++corner) {
            for (unsigned axis = 0; axis < 3; ++axis) {
                vertices[corner][axis] =
                    std::llround(scene.triangles[i].vertices[corner][axis] * 1024.0);
            }
        }

        for (unsigned corner = 0; corner < 3; ++corner) {
            Edge edge{vertices[corner], vertices[(corner + 1) % 3]};

            if (edge[0] == edge[1]) {
                continue;
            }

            std::ranges::sort(edge);
            const auto [found, inserted] = edges.try_emplace(edge, i);

            if (!inserted) {
                components[root(i)] = root(found->second);
            }
        }
    }

    for (std::uint32_t i = 0; i < components.size(); ++i) {
        components[i] = root(i);
    }

    return components;
}

std::vector<PlayableSurfaceSample> sample_structure_render_picks(
    const std::filesystem::path& level,
    const BakeScene& scene,
    std::span<const RenderPrimitiveRange> primitives,
    bool allow_changed_geometry
) {
    const auto doc = bake_json::document(level / "structure-hints.json");

    check_hint_target(doc, bake_json::document(level / "manifest.json"));
    std::vector<PlayableSurfaceSample> samples;
    std::vector<std::uint32_t> components;

    for (const auto& hint : doc["hints"].items()) {
        const auto& picks = hint["render_picks"];

        if (picks.is_null()) {
            continue;
        }

        if (!picks.is_array() || picks.items().size() > kMaxStructurePicks) {
            throw std::runtime_error("structure hints require a bounded render_picks array");
        }

        if (picks.items().empty()) {
            continue;
        }

        const float spacing = std::min(3.f, read_spacing(hint).interior_spacing);

        if (components.empty()) {
            components = render_surface_components(scene);
        }

        std::vector<RenderPick> selections;
        std::vector<const RenderPick*> selected(scene.triangles.size());
        std::vector<const RenderPick*> connected_picks(scene.triangles.size());

        selections.reserve(picks.items().size());

        for (const auto& pick : picks.items()) {
            const double index = pick["triangle_index"].number(-1);

            const auto range =
                std::ranges::upper_bound(primitives, index, {}, &RenderPrimitiveRange::end);
            const auto& vertices = pick["triangle_vertices"];
            const auto& fingerprint = pick["triangle_fingerprint"];

            if (index < 0 || std::trunc(index) != index
                || (fingerprint.is_null() && vertices.items().size() != 3)) {
                throw std::runtime_error(
                    "structure render pick changed; re-pick the render surface"
                );
            }

            if (range == primitives.end() || index >= static_cast<double>(scene.triangles.size())) {
                if (allow_changed_geometry) {
                    log::warn("mod changed structure render pick {}; skipping it", index);
                    continue;
                }

                throw std::runtime_error(
                    "structure render pick changed; re-pick the render surface"
                );
            }

            const auto& actual = scene.triangles[static_cast<std::size_t>(index)].vertices;

            const bool matches =
                fingerprint.is_null()
                    ? std::array{point(vertices[0]), point(vertices[1]), point(vertices[2])}
                          == actual
                    : fingerprint.number(-1) == triangle_fingerprint(actual);

            if (!matches) {
                if (allow_changed_geometry) {
                    log::warn("mod changed structure render pick {}; skipping it", index);
                    continue;
                }

                throw std::runtime_error(
                    "structure render pick changed; re-pick the render surface"
                );
            }

            auto view = point(pick["view"]);
            const auto view_length = length(view);

            if (view_length < .5f || view_length > 1.5f) {
                throw std::runtime_error("structure render pick requires a unit view direction");
            }

            view = mul(view, 1.f / view_length);
            const auto& bary = pick["barycentric"];

            if (bary.items().size() != 2) {
                throw std::runtime_error("structure render pick requires barycentric coordinates");
            }

            const float picked_u = number(bary[0], 0, 1);
            const float picked_v = number(bary[1], 0, 1 - picked_u + 1e-6f);
            const RenderPick selection{static_cast<std::size_t>(index), view, {picked_u, picked_v}};

            selections.push_back(selection);

            for (std::size_t i = range->object_first; i < range->object_end; ++i) {
                if (!selected[i] || i == selection.triangle) {
                    selected[i] = &selections.back();
                }

                auto& component_pick = connected_picks[components[i]];

                if (!component_pick) {
                    component_pick = &selections.back();
                }
            }
        }

        for (std::size_t i = 0; i < selected.size(); ++i) {
            const auto* pick = selected[i] ? selected[i] : connected_picks[components[i]];

            if (pick) {
                sample_render_triangle(scene, i, *pick, spacing, samples);
            }
        }
    }

    return samples;
}

}  // namespace openrac::lighting
