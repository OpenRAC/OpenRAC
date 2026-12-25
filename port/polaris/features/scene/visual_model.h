// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Applies caller-defined colour ramps and box-face image overlays to private loaded model copies.
// All colours, face tests, texture crops and pixels come from the SDK definition, not game tables.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <span>
#include <utility>
#include <vector>

#include "openrac/openrac_mod.h"
#include "polaris/features/scene/level.h"

namespace openrac::scene::visual_model {

// Appends a private generated image together with the scene's parallel image metadata.
inline int append_image(LevelData& level, renderer::Rgba8Image image, bool translucent) {
    const int index = static_cast<int>(level.images.size());

    level.images.push_back(std::move(image));
    level.image_paths.resize(level.images.size());
    level.image_paths.back() = "generated:mod-visual-" + std::to_string(index);
    level.image_animations.resize(level.images.size());
    level.translucent_images.resize(level.images.size());
    level.translucent_images.back() = translucent;

    return index;
}

// Samples the caller's piecewise-linear RGBA ramp at a bounds-normalised coordinate.
inline std::array<float, 4> colour(const openrac_visual_definition& style, float position) {
    std::array<float, 4> result{1, 1, 1, 1};

    // No stops means only the definition's multiplicative tint applies.
    if (style.colour_count == 0) {
        return result;
    }

    position = std::clamp(position, 0.0f, 1.0f);
    std::uint32_t stop = 0;

    while (stop + 1 < style.colour_count && style.positions[stop + 1] < position) {
        ++stop;
    }

    const std::uint32_t next = std::min(stop + 1, style.colour_count - 1);
    const float width = style.positions[next] - style.positions[stop];

    const float mix =
        width > 0 ? std::clamp((position - style.positions[stop]) / width, 0.0f, 1.0f) : 0;

    for (int channel = 0; channel < 4; ++channel) {
        result[channel] =
            style.colours[stop][channel] * (1 - mix) + style.colours[next][channel] * mix;
    }

    return result;
}

// Copies one material, optionally neutralising texture hue and the material's own tint/reflection.
inline int material_copy(LevelData& level, int original, std::uint32_t flags) {
    if (original < 0 || static_cast<std::size_t>(original) >= level.materials.size()) {
        return original;
    }

    auto material = level.materials[original];

    if ((flags & OPENRAC_VISUAL_NEUTRAL_TEXTURE) && material.image >= 0
        && static_cast<std::size_t>(material.image) < level.images.size()) {
        auto image = level.images[material.image];

        // Max-channel luminance retains surface detail while removing its original hue.
        for (std::size_t at = 0; at + 3 < image.pixels.size(); at += 4) {
            const auto value =
                std::max({image.pixels[at], image.pixels[at + 1], image.pixels[at + 2]});
            image.pixels[at] = image.pixels[at + 1] = image.pixels[at + 2] = value;
        }

        const bool translucent =
            static_cast<std::size_t>(material.image) < level.translucent_images.size()
            && level.translucent_images[material.image];
        material.image = append_image(level, std::move(image), translucent);
    }

    if (flags & OPENRAC_VISUAL_NEUTRAL_MATERIAL) {
        material.colour = {1, 1, 1, 1};
        material.metal = false;
    }

    const int result = static_cast<int>(level.materials.size());

    level.materials.push_back(std::move(material));

    return result;
}

// A face's triangles, as parts of the model's bounds: at most this thick across the face, at least
// this far from the centre, and at least this wide and tall along it.
constexpr float kFaceFlat = .002f;
constexpr float kFaceOut = .3f;
constexpr float kFaceSpan = .55f;

// Returns the selected box-face axis of a broad flat triangle, or -1 for geometry left untouched.
inline int face_axis(
    const std::array<Vertex, 3>& triangle, const Model& model, const openrac_visual_overlay& overlay
) {
    for (int axis = 0; axis < 3; ++axis) {
        const float extent = model.max[axis] - model.min[axis];

        if (extent <= 0) {
            continue;
        }

        std::array<float, 3> low{}, high{};

        for (int component = 0; component < 3; ++component) {
            low[component] = std::min(
                {triangle[0].position[component],
                 triangle[1].position[component],
                 triangle[2].position[component]}
            );
            high[component] = std::max(
                {triangle[0].position[component],
                 triangle[1].position[component],
                 triangle[2].position[component]}
            );
        }

        const float middle = (model.min[axis] + model.max[axis]) * .5f;

        const unsigned face =
            static_cast<unsigned>(axis * 2 + (triangle[0].position[axis] > middle));
        const int horizontal = axis == 0 ? 1 : 0;
        const int vertical = axis == 2 ? 1 : 2;

        if ((overlay.faces & (1u << face)) && high[axis] - low[axis] < extent * kFaceFlat
            && std::abs(low[axis] - middle) > extent * kFaceOut
            && high[horizontal] - low[horizontal]
                   > (model.max[horizontal] - model.min[horizontal]) * kFaceSpan
            && high[vertical] - low[vertical]
                   > (model.max[vertical] - model.min[vertical]) * kFaceSpan) {
            return axis;
        }
    }

    return -1;
}

// Maps an outward face to readable box UVs: local Z is up, with Y up on the Z-facing pair.
inline void face_uv(std::array<Vertex, 3>& triangle, const Model& model, int axis) {
    const int horizontal = axis == 0 ? 1 : 0;
    const int vertical = axis == 2 ? 1 : 2;
    const bool positive = triangle[0].position[axis] > (model.max[axis] + model.min[axis]) * .5f;
    const bool reverse = axis == 1 ? positive : !positive;
    std::array<float, 2> low{triangle[0].position[horizontal], triangle[0].position[vertical]};
    auto high = low;

    for (const auto& vertex : triangle) {
        low[0] = std::min(low[0], vertex.position[horizontal]);
        high[0] = std::max(high[0], vertex.position[horizontal]);
        low[1] = std::min(low[1], vertex.position[vertical]);
        high[1] = std::max(high[1], vertex.position[vertical]);
    }

    for (auto& vertex : triangle) {
        const float u = (vertex.position[horizontal] - low[0]) / (high[0] - low[0]);

        vertex.uv[0] = reverse ? 1 - u : u;
        vertex.uv[1] = 1 - (vertex.position[vertical] - low[1]) / (high[1] - low[1]);
    }
}

// Samples a caller-selected crop with nearest filtering, clamped to the source image.
inline std::array<std::uint8_t, 4> crop_pixel(
    const renderer::Rgba8Image& source, const openrac_visual_overlay& overlay, float x, float y
) {
    const float u = overlay.source_uv[0] + (overlay.source_uv[2] - overlay.source_uv[0]) * x;
    const float v = overlay.source_uv[1] + (overlay.source_uv[3] - overlay.source_uv[1]) * y;

    const int sx =
        std::clamp(static_cast<int>(u * static_cast<float>(source.width)), 0, source.width - 1);
    const int sy =
        std::clamp(static_cast<int>(v * static_cast<float>(source.height)), 0, source.height - 1);
    const std::size_t from = (static_cast<std::size_t>(sy) * source.width + sx) * 4;

    return {
        source.pixels[from],
        source.pixels[from + 1],
        source.pixels[from + 2],
        source.pixels[from + 3]
    };
}

// Composites two straight-alpha RGBA8 pixels, rounding each result to the nearest channel value.
inline std::array<std::uint8_t, 4> over_pixel(
    const std::array<std::uint8_t, 4>& base, const std::array<std::uint8_t, 4>& top
) {
    const unsigned bottom = base[3] * (255 - top[3]);
    const unsigned alpha = top[3] * 255 + bottom;
    std::array<std::uint8_t, 4> result{};

    for (int channel = 0; channel < 3; ++channel) {
        result[channel] =
            alpha ? static_cast<std::uint8_t>(
                        (top[channel] * top[3] * 255 + base[channel] * bottom + alpha / 2) / alpha
                    )
                  : 0;
    }

    result[3] = static_cast<std::uint8_t>((alpha + 127) / 255);

    return result;
}

// Composites straight-alpha caller pixels over a cropped copy of the original texture.
inline renderer::Rgba8Image overlay_image(
    const renderer::Rgba8Image& source,
    const openrac_visual_overlay& overlay,
    std::span<const std::uint8_t> pixels
) {
    renderer::Rgba8Image result(static_cast<int>(overlay.width), static_cast<int>(overlay.height));

    for (int y = 0; y < result.height; ++y) {
        for (int x = 0; x < result.width; ++x) {
            const auto base = crop_pixel(
                source,
                overlay,
                static_cast<float>(x) / static_cast<float>(std::max(result.width - 1, 1)),
                static_cast<float>(y) / static_cast<float>(std::max(result.height - 1, 1))
            );
            const std::size_t at = (static_cast<std::size_t>(y) * result.width + x) * 4;

            const auto colour =
                over_pixel(base, {pixels[at], pixels[at + 1], pixels[at + 2], pixels[at + 3]});
            std::copy(colour.begin(), colour.end(), result.pixels.begin() + at);
        }
    }

    return result;
}

// Builds one overlay material; an absent source texture leaves that primitive unchanged.
inline int overlay_material(
    LevelData& level,
    int original,
    const openrac_visual_overlay& overlay,
    std::span<const std::uint8_t> pixels
) {
    if (original < 0 || static_cast<std::size_t>(original) >= level.materials.size()) {
        return -1;
    }

    auto material = level.materials[original];

    if (material.image < 0 || static_cast<std::size_t>(material.image) >= level.images.size()) {
        return -1;
    }

    const auto& source = level.images[material.image];

    if (source.width <= 0 || source.height <= 0) {
        return -1;
    }

    auto image = overlay_image(source, overlay, pixels);

    // The copied image's alpha can differ from its original texture after compositing.
    bool translucent = static_cast<std::size_t>(material.image) < level.translucent_images.size()
                       && level.translucent_images[material.image];

    for (std::size_t at = 3; at < image.pixels.size(); at += 4) {
        translucent |= image.pixels[at] > 0 && image.pixels[at] < 255;
    }

    material.image = append_image(level, std::move(image), translucent);
    const int result = static_cast<int>(level.materials.size());

    level.materials.push_back(std::move(material));

    return result;
}

// Appends one split draw, retaining all source properties except its index run and material.
inline void append_primitive(
    LevelData& level,
    Primitive primitive,
    const std::vector<std::uint32_t>& indices,
    int material,
    std::vector<Primitive>& result
) {
    if (indices.empty()) {
        return;
    }

    primitive.first_index = static_cast<std::uint32_t>(level.indices.size());
    primitive.index_count = static_cast<std::uint32_t>(indices.size());
    primitive.material = material;
    level.indices.insert(level.indices.end(), indices.begin(), indices.end());
    result.push_back(primitive);
}

// Per-import overlay parameters and material cache, borrowing the level-owned model during the operation.
struct OverlayPass {
    const Model&
        model;  // Borrowed from the receiving level; no models are inserted during this pass.
    const openrac_visual_overlay& overlay;  // Borrowed immutable caller options.
    std::span<const std::uint8_t> pixels;   // Borrowed copied pixels, alive throughout this pass.
    std::map<int, int> materials;           // Private overlay material for each source material.
};

// Projects one selected triangle; false leaves its original indices and UVs in the source draw.
inline bool project_triangle(
    LevelData& level,
    const Primitive& primitive,
    std::uint32_t first,
    OverlayPass& pass,
    std::vector<std::uint32_t>& projected
) {
    const std::array indices{
        level.indices[first], level.indices[first + 1], level.indices[first + 2]
    };
    std::array<Vertex, 3> triangle{
        level.vertices[indices[0]], level.vertices[indices[1]], level.vertices[indices[2]]
    };
    const int axis = face_axis(triangle, pass.model, pass.overlay);

    if (axis < 0) {
        return false;
    }

    auto [entry, inserted] = pass.materials.try_emplace(primitive.material, -1);

    if (inserted) {
        entry->second = overlay_material(level, primitive.material, pass.overlay, pass.pixels);
    }

    if (entry->second < 0) {
        return false;
    }

    face_uv(triangle, pass.model, axis);

    for (const auto& vertex : triangle) {
        projected.push_back(static_cast<std::uint32_t>(level.vertices.size()));
        level.vertices.push_back(vertex);
    }

    return true;
}

// Projects selected faces onto the caller's overlay; all other triangles retain their source UVs.
inline void apply_overlay(
    LevelData& level,
    std::uint32_t id,
    const openrac_visual_overlay& overlay,
    std::span<const std::uint8_t> pixels
) {
    auto& model = level.models[id];
    OverlayPass pass{model, overlay, pixels, {}};
    std::vector<Primitive> result;

    for (const auto& primitive : model.primitives) {
        std::vector<std::uint32_t> original, projected;

        for (std::uint32_t at = 0; at + 2 < primitive.index_count; at += 3) {
            const std::uint32_t first = primitive.first_index + at;

            if (!project_triangle(level, primitive, first, pass, projected)) {
                original.insert(
                    original.end(),
                    {level.indices[first], level.indices[first + 1], level.indices[first + 2]}
                );
            }
        }

        append_primitive(level, primitive, original, primitive.material, result);

        if (!projected.empty()) {
            append_primitive(
                level, primitive, projected, pass.materials.at(primitive.material), result
            );
        }
    }

    model.primitives = std::move(result);
}

// Checks that every index in the loaded model names a vertex before styling appends any copies.
inline bool valid_indices(const LevelData& level, const Model& model) {
    for (const auto& primitive : model.primitives) {
        if (primitive.first_index > level.indices.size()
            || primitive.index_count > level.indices.size() - primitive.first_index) {
            return false;
        }

        for (std::uint32_t at = 0; at < primitive.index_count; ++at) {
            if (level.indices[primitive.first_index + at] >= level.vertices.size()) {
                return false;
            }
        }
    }

    return true;
}

// Returns a private vertex with the caller's tint and colour ramp multiplied into its original colour.
inline Vertex styled_vertex(
    const Vertex& source, const Model& model, const openrac_visual_definition& style
) {
    auto vertex = source;
    const float range = model.max[style.colour_axis] - model.min[style.colour_axis];

    const auto ramp = colour(
        style,
        range > 0 ? (vertex.position[style.colour_axis] - model.min[style.colour_axis]) / range : 0
    );

    for (int channel = 0; channel < 4; ++channel) {
        const float original = (style.flags & OPENRAC_VISUAL_REPLACE_COLOUR) && channel < 3
                                   ? 1.0f
                                   : vertex.colour[channel];
        vertex.colour[channel] = original * ramp[channel] * style.tint[channel];
    }

    return vertex;
}

// Copies and styles a validated loaded model without changing shared vertices, textures or materials.
// Returns false for an absent model or invalid index ranges; the scene then retains its original drawing.
inline bool apply_definition(
    LevelData& level,
    std::uint32_t id,
    const openrac_visual_definition& style,
    std::span<const std::uint8_t> pixels
) {
    if (id >= level.models.size()) {
        return false;
    }

    auto& model = level.models[id];

    if (!valid_indices(level, model)) {
        return false;
    }

    if (style.overlay.width
        && pixels.size()
               != static_cast<std::size_t>(style.overlay.width) * style.overlay.height * 4) {
        return false;
    }

    std::map<std::uint32_t, std::uint32_t> vertices;
    std::map<int, int> materials;

    for (auto& primitive : model.primitives) {
        auto [material, inserted] = materials.try_emplace(primitive.material, -1);

        if (inserted) {
            material->second = material_copy(level, primitive.material, style.flags);
        }

        primitive.material = material->second;
        const std::uint32_t first = static_cast<std::uint32_t>(level.indices.size());

        for (std::uint32_t at = 0; at < primitive.index_count; ++at) {
            const std::uint32_t original = level.indices[primitive.first_index + at];

            auto [copy, fresh] =
                vertices.try_emplace(original, static_cast<std::uint32_t>(level.vertices.size()));

            if (fresh) {
                level.vertices.push_back(styled_vertex(level.vertices[original], model, style));
            }

            level.indices.push_back(copy->second);
        }

        primitive.first_index = first;
    }

    if (style.overlay.width) {
        apply_overlay(level, id, style.overlay, pixels);
    }

    return true;
}

// Contains allocation errors inside the styling module; a failed private copy never replaces native geometry.
[[nodiscard]] inline bool apply(
    LevelData& level,
    std::uint32_t id,
    const openrac_visual_definition& style,
    std::span<const std::uint8_t> pixels
) {
    try {
        return apply_definition(level, id, style, pixels);
    } catch (...) {
        return false;
    }
}

}  // namespace openrac::scene::visual_model
