// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// ObjectPreview from object_preview.h: its private target, shader, buffers and textures, and the
// passes that draw the selection. These resources are used only after the game's render worker
// has finished. The mesh copy, posing and orbit camera are in object_preview_mesh.cpp.

#include "polaris/features/scene/object_preview.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <exception>

#include "polaris/features/scene/object_preview_shader_source.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::scene {
namespace {
// Optional lighting is supplied without making the general preview depend on enhanced rendering.
std::string preview_fragment(const PreviewLighting* lighting) {
    const auto code = lighting ? lighting->source()
                               : "vec3 preview_illumination(vec3 a,vec3 n,vec3 p,vec3 v,float d) "
                                 "{return preview_neutral(a,n);}";
    return object_preview_fragment(code);
}

// Sets `shader`'s uniforms of `material`: its colour, emission, scales and cutout.
void set_material_uniforms(const renderer::Shader& shader, const Material& material) {
    shader.set("material_colour", material.colour);
    shader
        .set("material_emission", material.emission[0], material.emission[1], material.emission[2]);
    shader.set("material_diffuse_scale", material.diffuse_scale);
    shader.set("material_emission_contrast", material.emission_contrast);
    shader.set("material_emission_vertex_colour", material.emission_vertex_colour);
    shader.set("material_cutout", material.cutout);
}

// Sets `shader`'s studio optics uniforms of `optics`: its reflection and, for glass, its
// transmission tint and how its texture and reflection show.
void set_optics_uniforms(const renderer::Shader& shader, const PreviewOptics& optics) {
    shader.set("studio_optics", optics.roughness, optics.reflectivity, optics.metallic);
    shader
        .set("studio_reflection", optics.tint[0], optics.tint[1], optics.tint[2], optics.strength);

    // Glass adds its transmission tint and how its texture and reflection show.
    if (optics.glass) {
        const auto& pane = *optics.glass;

        shader.set(
            "studio_transmission", pane.tint[0], pane.tint[1], pane.tint[2], pane.transmission
        );
        shader.set(
            "studio_glass_parameters",
            pane.reflection_opacity,
            pane.texture_colour,
            pane.texture_alpha ? 1.f : 0.f
        );
    }
}

}  // namespace

ObjectPreview::~ObjectPreview() {
    release();
}

Result<void> ObjectPreview::select(PreviewMesh mesh, std::unique_ptr<PreviewLighting> lighting) {
    release();

    // Empty selections must not allocate graphics resources.
    if (mesh.vertices.empty()) {
        return unexpected(Error{"no triangles are available for the object viewer"});
    }

    std::string error;

    // A shader that fails to build leaves nothing to draw with; report its log.
    if (!m_shader.build(
            "object viewer", shaders::object_preview_vert, preview_fragment(lighting.get()), error
        )) {
        release();
        return unexpected(Error{error});
    }

    m_lighting = std::move(lighting);
    m_mesh = std::move(mesh);
    upload_vertices();
    upload_images();

    return {};
}

void ObjectPreview::upload_vertices() {
    using renderer::gpu::VertexField;
    using renderer::gpu::VertexFormat;

    static constexpr std::array kFields{
        VertexField{0, VertexFormat::Float3, offsetof(scene::Vertex, position)},
        VertexField{1, VertexFormat::Float3, offsetof(scene::Vertex, normal)},
        VertexField{2, VertexFormat::Float2, offsetof(scene::Vertex, uv)},
        VertexField{3, VertexFormat::Float4, offsetof(scene::Vertex, colour)},
    };

    m_vertices.write(renderer::gpu::bytes_of(m_mesh.vertices), renderer::gpu::Usage::Stream);

    const renderer::gpu::VertexStream stream{
        .buffer = m_vertices.id(), .layout = {kFields, sizeof(scene::Vertex)}
    };

    m_inputs.make({&stream, 1});
}

void ObjectPreview::upload_images() {
    constexpr std::array<std::uint8_t, 4> kWhite{255, 255, 255, 255};

    // Shows each picture smoothly at any size.
    const auto add = [&](int width, int height, std::span<const std::uint8_t> pixels) {
        const renderer::gpu::TextureDesc desc{
            .width = width, .height = height, .sampler = {.reduced = renderer::gpu::Filter::Smooth}
        };

        m_images.emplace_back().make(desc, std::as_bytes(pixels));
        m_reads.push_back(
            {m_images.back().id(),
             static_cast<unsigned>(std::bit_width(static_cast<unsigned>(std::max(width, height))))}
        );
    };

    // The images of the parts, then the 1x1 white fallback in the last place.
    for (const auto& image : m_mesh.images) {
        add(image.width, image.height, image.pixels);
    }

    add(1, 1, kWhite);

    m_mesh.images.clear();  // GPU textures own the snapshot; do not retain another image copy.
}

Result<void> ObjectPreview::pose(
    const scene::Instance& instance, std::span<const renderer::Mat4> palette
) {
    auto result = preview_pose(m_mesh, instance, palette);

    // A rejected palette keeps the old pose on the GPU too.
    if (result) {
        upload_vertices();
    }

    return result;
}

Result<void> ObjectPreview::bind_pose() {
    auto instance = m_mesh.instance;

    instance.palette =
        -1;  // Unskinned source vertices and bind frames describe the original rest pose.
    return pose(instance, {});
}

bool ObjectPreview::update_material(
    std::size_t index, const Material& material, const PreviewOptics& optics
) {
    auto& part = m_mesh.parts[index];

    // Only uniforms change live; a different texture needs a new snapshot, so the caller reselects.
    if (part.source_image != material.image || part.source_emission != material.emission_image) {
        return false;
    }

    const int image = part.material.image;
    const int emission = part.material.emission_image;

    part.material = material;
    part.material.image = image;
    part.material.emission_image = emission;
    part.optics = optics;

    return true;
}

void ObjectPreview::bind_part_images(const Material& material) {
    // Unit 0 takes the colour image, unit 1 the emission one; a missing one takes the fallback.
    for (unsigned unit = 0; unit < 2; ++unit) {
        const int image = unit == 0 ? material.image : material.emission_image;
        const auto index = image >= 0 ? std::size_t(image) : m_images.size() - 1;

        const unsigned texture = m_images[index].id();

        renderer::gpu::set_wrap(
            texture,
            material.clamp_s ? renderer::gpu::Wrap::Clamp : renderer::gpu::Wrap::Repeat,
            material.clamp_t ? renderer::gpu::Wrap::Clamp : renderer::gpu::Wrap::Repeat
        );
        renderer::gpu::use_texture(unit, texture);
    }
}

void ObjectPreview::draw_parts(bool transparent) {
    m_shader.set("material_transparent", transparent);

    // Each part is one material run drawn with its own textures and uniforms.
    for (const auto& part : m_mesh.parts) {
        const auto& material = part.material;
        const bool glass = part.optics && part.optics->glass;

        // The opaque pass skips glass and blended runs; the transparent one draws them and cutouts.
        if (transparent ? (!glass && !material.blend && !material.cutout)
                        : (glass || material.blend)) {
            continue;
        }

        bind_part_images(material);
        set_material_uniforms(m_shader, material);
        m_shader.set("studio_material", part.optics.has_value());
        m_shader.set("studio_glass", glass);

        // Studio optics are set only on parts the material studio has edited.
        if (part.optics) {
            set_optics_uniforms(m_shader, *part.optics);
        }

        renderer::gpu::draw_vertices(
            renderer::gpu::Topology::Triangles, unsigned(part.first), unsigned(part.count)
        );
    }
}

void ObjectPreview::record_parts(std::string_view name, bool transparent) {
    const renderer::RasterBuffer geometry{
        m_vertices.id(), m_mesh.vertices.size() * sizeof(scene::Vertex)
    };
    // Material images are declared explicitly. Capture only the other prepared shader inputs.
    renderer::gpu::use_texture(1, 0);
    renderer::gpu::use_texture(0, 0);
    renderer::raster_pass(
        name,
        {m_target.id()},
        {{&geometry, 1},
         m_reads,
         transparent ? renderer::ColourAttachments::ColourDepthRead
                     : renderer::ColourAttachments::ColourDepth,
         true},
        [&] { draw_parts(transparent); }
    );
}

// Bind only private target state; the overlay restores its window target afterwards.
void ObjectPreview::bind_target(const renderer::Camera& camera, int width, int height) {
    renderer::gpu::set_target(m_target.id(), {.width = width, .height = height});
    renderer::gpu::clear({.colour = {{.025f, .03f, .04f, 1}}, .depth = 0.0f});
    m_shader.use();
    const auto clip = renderer::multiply(camera.projection, camera.view);

    m_shader.set("clip", clip);
    m_shader.set("eye", camera.position[0], camera.position[1], camera.position[2]);
}

// The optional prepass supplies complete Forward+ masks without changing colour/alpha handling.
void ObjectPreview::draw_surfaces(const renderer::Camera& camera, int width, int height) {
    // The lighting provider binds its uniforms in their non-opaque form for the depth prepass.
    if (m_lighting) {
        m_lighting->bind(m_shader, camera, false);
    }

    // A provider that culls lights by depth gets a depth-only pass first, with colour writes off.
    if (m_lighting && m_lighting->wants_depth()) {
        m_shader.set("preview_depth_only", 1);
        renderer::gpu::set_draw_state(renderer::gpu::kDepthOnly);
        renderer::gpu::use_inputs(m_inputs.id());
        record_parts("object preview depth", false);
        m_lighting->cull(m_target.depth_texture(), camera, width, height);
        m_shader.use();
    }

    m_shader.set("preview_depth_only", 0);

    // Rebind the provider in its opaque form for the opaque colour pass.
    if (m_lighting) {
        m_lighting->bind(m_shader, camera, true);
    }

    // Depth culling is optional; opaque and transparent surfaces retain their original alpha split.
    renderer::gpu::set_draw_state(renderer::gpu::kOpaque);
    renderer::gpu::use_inputs(m_inputs.id());
    record_parts("object preview opaque", false);
    renderer::gpu::set_draw_state({
        .blend =
            {
                .source = renderer::gpu::Factor::SourceAlpha,
                .target = renderer::gpu::Factor::OneMinusSourceAlpha,
                .source_alpha = renderer::gpu::Factor::One,
                .target_alpha = renderer::gpu::Factor::OneMinusSourceAlpha,
            },
        .depth = renderer::gpu::Compare::GreaterEqual,
    });

    // Rebind the provider in its non-opaque form for the transparent pass.
    if (m_lighting) {
        m_lighting->bind(m_shader, camera, false);
    }

    record_parts("object preview transparent", true);
}

// Size resources and draw using either neutral shading or the registered optional provider.
Result<void> ObjectPreview::draw(int width, int height, const PreviewOrbit& orbit) {
    // Nothing has been selected, so there is no mesh to draw.
    if (m_inputs.id() == 0) {
        return unexpected(Error{"no object is selected in the object viewer"});
    }

    std::string error;
    // Cap memory without changing aspect ratio on high-DPI displays.
    const float resize = std::min(1.f, 1024.f / float(std::max({width, height, 1})));

    width = std::max(64, int(float(width) * resize));
    height = std::max(64, int(float(height) * resize));

    // Remake the private target only when its size changes.
    if (m_target.width() != width || m_target.height() != height) {
        // A target that cannot be made has nowhere to draw.
        if (!m_target.create(width, height, error, 1, true)) {
            return unexpected(Error{error});
        }
    }

    const auto camera = orbit.camera(float(width) / float(height));

    // The provider updates its private resources once per drawn frame.
    if (m_lighting) {
        m_lighting->prepare(++m_frame);
    }

    bind_target(camera, width, height);
    Result<void> result;

    // A failed pass throws; the overlay draws on without the picture.
    try {
        draw_surfaces(camera, width, height);
    } catch (const std::exception& failure) {
        result = unexpected(Error{failure.what()});
    }

    renderer::gpu::set_framebuffer(0);

    return result;
}

void ObjectPreview::release() {
    // An unopened developer window has no graphics objects and needs no current context.
    if (m_inputs.id() != 0 || m_shader.id() != 0) {
        m_target.release();
        m_shader.release();

        // The provider frees its own graphics objects before it goes.
        if (m_lighting) {
            m_lighting->release();
        }

        m_lighting.reset();

        // Free each uploaded material texture, the fallback included.
        for (auto& image : m_images) {
            image.release();
        }

        m_vertices.release();
        m_inputs.release();
    }

    m_images.clear();
    m_reads.clear();
    m_mesh = {};
    m_frame = 0;
}
}  // namespace openrac::scene
