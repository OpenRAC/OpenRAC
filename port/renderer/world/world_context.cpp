// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The world renderers' shared state (world_context.h): the std140 layouts of the WorldView and
// WorldLights blocks the world shaders read, and the frame's values put into them.

#include "renderer/world/world_context.h"

#include <algorithm>
#include <array>
#include <span>

#include "renderer/world/gl_world.h"

namespace openrac::renderer::world {

using namespace openrac::renderer::world::gl;

namespace {

// std140 WorldView (world_common.glsl).
struct ViewBlock {
    Mat4 view;
    Mat4 projection;
    Mat4 view_projection;
    std::array<float, 4> eye;
    std::array<float, 4> fog_colour;
    std::array<float, 4> fog_params;
    std::array<float, 4> screen;
    std::array<float, 4> tans;
};

static_assert(sizeof(ViewBlock) == 272);

// std140 WorldLights (world_lights.glsl).
struct LightsBlock {
    std::array<std::array<float, 4>, kPointLightSlots> position;
    std::array<std::array<float, 4>, kPointLightSlots> colour;
};

static_assert(sizeof(LightsBlock) == 256);

}  // namespace

WorldContext::WorldContext() = default;

WorldContext::~WorldContext() = default;

bool WorldContext::init(std::string& error) {
    // Every world renderer calls init; only the first does the work.
    if (m_initialised) {
        return true;
    }

    // The world renderers draw through the GL functions world::gl::load() fetched.
    if (!gl::loaded()) {
        error =
            "world renderers: world::gl::load() has not been called (renderer/world/gl_world.h)";
        return false;
    }

    m_initialised = true;

    return true;
}

void WorldContext::release() {
    m_view_block.release();
    m_lights_block.release();
    m_samplers.release();
    m_uploaded.clear();
    m_initialised = false;
}

void WorldContext::prepare(const FrameInput& input, const RenderTarget& target) {
    (void)target;
    m_gl_camera = input.camera;
    m_camera = WorldCamera::from(input.camera);
    const WorldFrame& f = frame();
    ViewBlock v{};

    v.view = input.camera.view;
    v.projection = input.camera.projection;
    v.view_projection = multiply(input.camera.projection, input.camera.view);
    v.eye = {m_camera.eye[0], m_camera.eye[1], m_camera.eye[2], 0.0f};
    v.fog_colour =
        {f.fog.colour[0] / 255.0f,
         f.fog.colour[1] / 255.0f,
         f.fog.colour[2] / 255.0f,
         f.fog.enabled ? 1.0f : 0.0f};
    v.fog_params = fog_params(f.fog);
    v.screen = {
        m_profile.frame_width * 0.5f, m_profile.frame_height * 0.5f, kNear, f.lod_tint ? 1.0f : 0.0f
    };
    v.tans = {m_camera.tan_x, m_camera.tan_y, m_profile.frame_y_ratio, 0.0f};
    m_view_block.upload(GL_UNIFORM_BUFFER, &v, sizeof v, true);
    glBindBufferBase(GL_UNIFORM_BUFFER, kWorldViewBinding, m_view_block.id());

    LightsBlock l{};

    // Copy the frame's point lights into the lights block, radius and intensity in w.
    for (std::size_t i = 0; i < kPointLightSlots; ++i) {
        const PointLight& p = f.lights[i];

        l.position[i] = {p.position[0], p.position[1], p.position[2], p.radius};
        l.colour[i] = {p.colour[0], p.colour[1], p.colour[2], p.intensity};
    }

    m_lights_block.upload(GL_UNIFORM_BUFFER, &l, sizeof l, true);
    glBindBufferBase(GL_UNIFORM_BUFFER, kWorldLightsBinding, m_lights_block.id());
}

namespace {

// Uploads the game's mip chain (levels 1..MXL; `base` is level 0) into the bound texture, as far as
// the first level of the wrong size; returns the last level uploaded, 0 for none.
int upload_mip_levels(std::span<const Rgba8Image> mips, const Rgba8Image& base) {
    int levels = 0;

    // Each level in turn, from level 1.
    for (std::size_t i = 0; i < mips.size(); ++i) {
        const Rgba8Image& m = mips[i];
        const int level = static_cast<int>(i) + 1;

        // A level of the wrong size ends the chain here.
        if (m.width != std::max(1, base.width >> level)
            || m.height != std::max(1, base.height >> level)
            || m.pixels.size() != static_cast<std::size_t>(m.width) * m.height * 4) {
            break;
        }

        glTexImage2D(
            GL_TEXTURE_2D,
            level,
            static_cast<GLint>(GL_RGBA8),
            m.width,
            m.height,
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            m.pixels.data()
        );
        levels = level;
    }

    return levels;
}

}  // namespace

void WorldContext::bind_texture(
    TexturePool& pool, const WorldTexture& texture, const SamplerState& sampler, int unit
) {
    const TextureHandle handle = texture.texture != 0 ? texture.texture : pool.placeholder();
    const unsigned id = pool.gl_texture(handle);

    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
    glBindTexture(GL_TEXTURE_2D, id);
    // An animated replacement's frames are GL textures of their own: each is known by its own id.
    const bool animated = pool.animated(handle);
    // Search for the exact frame id when animated, or the first entry for this handle.
    const Uploaded target{animated ? id : 0u, handle};

    const auto known = std::lower_bound(
        m_uploaded.begin(),
        m_uploaded.end(),
        target,
        [](const Uploaded& entry, const Uploaded& wanted) {
            // Order by texture handle first, then by GL texture id.
            if (entry.handle != wanted.handle) {
                return entry.handle < wanted.handle;
            }

            return entry.gl < wanted.gl;
        }
    );
    const bool found =
        known != m_uploaded.end() && known->handle == handle && (!animated || known->gl == id);
    const bool fresh = !found || known->gl != id;

    // A texture pack KTX2's blocks come with their own levels, in their format: the game's are
    // not put over them.
    if (fresh && !pool.has_blocks(handle)) {
        // The game's own mip chain (levels 1..MXL; the pool holds level 0).
        // A level of the wrong size ends the chain there.
        const Rgba8Image& base = pool.image(handle);
        int levels = 0;

        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

        // The game's levels are of the original picture, not of a replacement's frames.
        if (handle == texture.texture && !animated) {
            levels = upload_mip_levels(texture.mip_levels, base);
        }

        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels);
    }

    // Remember a new texture in sorted order, or update the GL id of a known one.
    if (!found) {
        m_uploaded.insert(known, {id, handle});
    } else if (fresh) {
        known->gl = id;
    }

    SamplerState s = sampler;

    // A texture with no mip chain samples level 0 only.
    if (texture.mip_levels.empty()) {
        s.mipmapped = false;
    }

    glBindSampler(static_cast<GLuint>(unit), m_samplers.get(s));
}

}  // namespace openrac::renderer::world
