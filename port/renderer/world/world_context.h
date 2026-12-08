// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the world renderers share: the frame's WorldFrame, the camera as the
// game sees it, the WorldView and WorldLights uniform blocks every world
// shader reads, the sampler objects, the game's own mip levels uploaded into
// the pool's textures, a scratch copy of the frame for the full-screen
// passes, and a full-screen triangle.
//
// One WorldContext is made per Renderer and handed to each world renderer
// (std::shared_ptr). Before Renderer::render, the game sets the frame:
//
//     context->set_frame(&world_frame);
//     renderer.render(input, target);

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "renderer/renderer.h"
#include "renderer/world/gpu.h"
#include "renderer/world/profile.h"
#include "renderer/world/world_frame.h"

namespace openrac::renderer::world {

// The state the world renderers share for one Renderer (see the file comment).
class WorldContext {
public:
    // Makes an empty context; init() makes its GL objects.
    WorldContext();
    // Frees nothing on its own: release() frees the GL objects while the context is current.
    ~WorldContext();
    WorldContext(const WorldContext&) = delete;
    WorldContext& operator=(const WorldContext&) = delete;

    // Creates the shared GL objects (once; later calls do nothing). Fails when
    // world::gl::load() has not run.
    bool init(std::string& error);
    // Frees the GL objects; init() can run again after it.
    void release();

    // Sets the frame the next render reads; the caller keeps it alive until then.
    void set_frame(const WorldFrame* frame) { m_frame = frame; }

    // The frame's state; an empty frame when none was set.
    [[nodiscard]] const WorldFrame& frame() const {
        return m_frame != nullptr ? *m_frame : m_empty;
    }

    // At the start of each world renderer's render(): the camera from
    // `input`, the uniform blocks written and bound.
    void prepare(const FrameInput& input, const RenderTarget& target);

    // Returns the camera as the game sees it, set by prepare().
    [[nodiscard]] const WorldCamera& camera() const { return m_camera; }

    // Returns the camera prepare() was given.
    [[nodiscard]] const Camera& gl_camera() const { return m_gl_camera; }

    // Binds a world texture with a sampler state to `unit`: its GL texture
    // from the pool, with the game's mip levels uploaded on first use. A
    // texture of 0 binds the pool's placeholder.
    void bind_texture(
        TexturePool& pool, const WorldTexture& texture, const SamplerState& sampler, int unit
    );

    // Returns the sampler objects the world renderers share.
    SamplerCache& samplers() { return m_samplers; }

    // The game version's frame and constants (profile.h); RAC1 PAL's until set.
    void set_profile(const WorldProfile& profile) { m_profile = profile; }

    // Returns the profile in use.
    [[nodiscard]] const WorldProfile& profile() const { return m_profile; }

private:
    // A texture whose game mip levels have been uploaded, and the GL texture they went into.
    struct Uploaded {
        unsigned gl = 0;           // GL texture name
        TextureHandle handle = 0;  // the pool texture
    };

    // The game version's frame and constants.
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): world_profile has Rac1 PAL's profile
    WorldProfile m_profile = *world_profile(assets::Game::Rac1, assets::Region::Pal);
    const WorldFrame* m_frame = nullptr;  // this frame's state; not owned, set by the game
    WorldFrame m_empty;                   // what frame() returns when none is set
    WorldCamera m_camera;                 // the game's camera, from prepare()
    Camera m_gl_camera;                   // the camera prepare() was given
    GpuBuffer m_view_block;               // the WorldView uniform block
    GpuBuffer m_lights_block;             // the WorldLights uniform block
    SamplerCache m_samplers;              // the shared sampler objects
    std::vector<Uploaded> m_uploaded;     // textures whose mip levels are uploaded
    bool m_initialised = false;           // true once init() has succeeded
};

}  // namespace openrac::renderer::world
