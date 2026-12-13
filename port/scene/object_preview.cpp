// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// ObjectPreview from object_preview.h: its private target, shader, buffers and textures, and the
// passes that draw the selection. These resources are used only after the game's render worker
// has finished. The mesh copy, posing and orbit camera are in object_preview_mesh.cpp.

#include "scene/object_preview.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <exception>

#include "renderer/gl/gl.h"
#include "scene/object_preview_shader_source.h"

namespace openrac::scene {
using namespace gl;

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
    glUniform4fv(shader.uniform("material_colour"), 1, material.colour.data());
    glUniform3f(
        shader.uniform("material_emission"),
        material.emission[0],
        material.emission[1],
        material.emission[2]
    );
    glUniform1f(shader.uniform("material_diffuse_scale"), material.diffuse_scale);
    glUniform1f(shader.uniform("material_emission_contrast"), material.emission_contrast);
    glUniform1i(shader.uniform("material_emission_vertex_colour"), material.emission_vertex_colour);
    glUniform1i(shader.uniform("material_cutout"), material.cutout);
}

// Sets `shader`'s studio optics uniforms of `optics`: its reflection and, for glass, its
// transmission tint and how its texture and reflection show.
void set_optics_uniforms(const renderer::Shader& shader, const PreviewOptics& optics) {
    glUniform3f(
        shader.uniform("studio_optics"), optics.roughness, optics.reflectivity, optics.metallic
    );
    glUniform4f(
        shader.uniform("studio_reflection"),
        optics.tint[0],
        optics.tint[1],
        optics.tint[2],
        optics.strength
    );

    // Glass adds its transmission tint and how its texture and reflection show.
    if (optics.glass) {
        const auto& pane = *optics.glass;

        glUniform4f(
            shader.uniform("studio_transmission"),
            pane.tint[0],
            pane.tint[1],
            pane.tint[2],
            pane.transmission
        );
        glUniform3f(
            shader.uniform("studio_glass_parameters"),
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
    glGenVertexArrays(1, &m_vao);
    glGenBuffers(1, &m_vertices);
    upload_vertices();
    upload_images();

    return {};
}

void ObjectPreview::upload_vertices() {
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertices);
    glBufferData(
        GL_ARRAY_BUFFER,
        GLsizeiptr(m_mesh.vertices.size() * sizeof(scene::Vertex)),
        m_mesh.vertices.data(),
        GL_DYNAMIC_DRAW
    );
    constexpr std::array<int, 4> kSizes{3, 3, 2, 4};

    constexpr std::array<std::size_t, 4> kOffsets{
        offsetof(scene::Vertex, position),
        offsetof(scene::Vertex, normal),
        offsetof(scene::Vertex, uv),
        offsetof(scene::Vertex, colour)
    };

    // Point each vertex attribute (position, normal, uv, colour) at its field of scene::Vertex.
    for (unsigned i = 0; i < kSizes.size(); ++i) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(
            i,
            kSizes[i],
            GL_FLOAT,
            GL_FALSE,
            sizeof(scene::Vertex),
            // GL encodes an array-buffer byte offset as a pointer, never a host address.
            // NOLINTNEXTLINE(performance-no-int-to-ptr): GL's offset
            reinterpret_cast<const void*>(kOffsets[i])
        );
    }

    glBindVertexArray(0);
}

void ObjectPreview::upload_images() {
    m_images.resize(m_mesh.images.size() + 1);
    const std::array<std::uint8_t, 4> white{255, 255, 255, 255};

    glActiveTexture(GL_TEXTURE0);

    // Upload each material image, then the 1x1 white fallback in the last slot.
    for (std::size_t i = 0; i < m_images.size(); ++i) {
        auto& image = m_images[i];

        glGenTextures(1, &image.name);
        glBindTexture(GL_TEXTURE_2D, image.name);
        const bool fallback = i == m_mesh.images.size();
        const int width = fallback ? 1 : m_mesh.images[i].width;
        const int height = fallback ? 1 : m_mesh.images[i].height;

        image.mip_levels = std::bit_width(static_cast<unsigned>(std::max(width, height)));
        const void* pixels = fallback ? white.data() : m_mesh.images[i].pixels.data();

        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels
        );
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }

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

        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, m_images[index].name);
        glTexParameteri(
            GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, material.clamp_s ? GL_CLAMP_TO_EDGE : GL_REPEAT
        );
        glTexParameteri(
            GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, material.clamp_t ? GL_CLAMP_TO_EDGE : GL_REPEAT
        );
    }
}

void ObjectPreview::draw_parts(bool transparent) {
    glUniform1i(m_shader.uniform("material_transparent"), transparent);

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
        glUniform1i(m_shader.uniform("studio_material"), part.optics.has_value());
        glUniform1i(m_shader.uniform("studio_glass"), glass);

        // Studio optics are set only on parts the material studio has edited.
        if (part.optics) {
            set_optics_uniforms(m_shader, *part.optics);
        }

        glDrawArrays(GL_TRIANGLES, GLint(part.first), GLsizei(part.count));
    }
}

void ObjectPreview::record_parts(std::string_view name, bool transparent) {
    const renderer::RasterBuffer geometry{
        m_vertices, m_mesh.vertices.size() * sizeof(scene::Vertex)
    };
    // Material images are declared explicitly. Capture only the other prepared shader inputs.
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    renderer::raster_pass(
        name,
        {m_target.id()},
        {{&geometry, 1},
         m_images,
         transparent ? renderer::ColourAttachments::ColourDepthRead
                     : renderer::ColourAttachments::ColourDepth,
         true},
        [&] { draw_parts(transparent); }
    );
}

// Bind only private target state; the overlay restores its window target afterwards.
void ObjectPreview::bind_target(const renderer::Camera& camera, int width, int height) {
    glBindFramebuffer(GL_FRAMEBUFFER, m_target.id());
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(.025f, .03f, .04f, 1);
    glClearDepth(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    m_shader.use();
    const auto clip = renderer::multiply(camera.projection, camera.view);

    glUniformMatrix4fv(m_shader.uniform("clip"), 1, GL_FALSE, clip.data());
    glUniform3f(
        m_shader.uniform("eye"), camera.position[0], camera.position[1], camera.position[2]
    );
}

// The optional prepass supplies complete Forward+ masks without changing colour/alpha handling.
void ObjectPreview::draw_surfaces(const renderer::Camera& camera, int width, int height) {
    // The lighting provider binds its uniforms in their non-opaque form for the depth prepass.
    if (m_lighting) {
        m_lighting->bind(m_shader, camera, false);
    }

    // A provider that culls lights by depth gets a depth-only pass first, with colour writes off.
    if (m_lighting && m_lighting->wants_depth()) {
        glUniform1i(m_shader.uniform("preview_depth_only"), 1);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glBindVertexArray(m_vao);
        record_parts("object preview depth", false);
        m_lighting->cull(m_target.depth_texture(), camera, width, height);
        m_shader.use();
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    glUniform1i(m_shader.uniform("preview_depth_only"), 0);

    // Rebind the provider in its opaque form for the opaque colour pass.
    if (m_lighting) {
        m_lighting->bind(m_shader, camera, true);
    }

    // Depth culling is optional; opaque and transparent surfaces retain their original alpha split.
    glBindVertexArray(m_vao);
    record_parts("object preview opaque", false);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);

    // Rebind the provider in its non-opaque form for the transparent pass.
    if (m_lighting) {
        m_lighting->bind(m_shader, camera, false);
    }

    record_parts("object preview transparent", true);
    glDepthMask(GL_TRUE);
}

// Size resources and draw using either neutral shading or the registered optional provider.
Result<void> ObjectPreview::draw(int width, int height, const PreviewOrbit& orbit) {
    // Nothing has been selected, so there is no mesh to draw.
    if (!m_vao) {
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

    // A failed pass throws; restore the write masks so the overlay's later drawing still shows.
    try {
        draw_surfaces(camera, width, height);
    } catch (const std::exception& failure) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        result = unexpected(Error{failure.what()});
    }

    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    return result;
}

void ObjectPreview::release() {
    // An unopened developer window has no graphics objects and needs no current context.
    if (m_vao || m_shader.id()) {
        m_target.release();
        m_shader.release();

        // The provider frees its own graphics objects before it goes.
        if (m_lighting) {
            m_lighting->release();
        }

        m_lighting.reset();

        // Free each uploaded material texture, the fallback included.
        for (const auto& image : m_images) {
            glDeleteTextures(1, &image.name);
        }

        glDeleteBuffers(1, &m_vertices);
        glDeleteVertexArrays(1, &m_vao);
    }

    m_images.clear();
    m_mesh = {};
    m_vao = 0;
    m_vertices = 0;
    m_frame = 0;
}
}  // namespace openrac::scene
