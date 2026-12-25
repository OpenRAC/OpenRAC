// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Included by objects.cpp, using the private programs.h shader/uniform entry points.
// A fullscreen draw broadcasts a single-sample source into every sample of the target.

// Restores the caller's complete state even if shader creation or recording fails.
class BlitState {
public:
    // Saves the state.
    BlitState() : m_saved(g->state) {}

    // Puts the saved state back.
    ~BlitState() {
        ++draw_state_changes.state;
        g->state = m_saved;
    }

    BlitState(const BlitState&) = delete;
    BlitState& operator=(const BlitState&) = delete;

private:
    State m_saved;  // The graphics owner is exclusive throughout this synchronous draw.
};

// Builds one ordinary backend-owned program, reused across framebuffer and sample-count changes.
unsigned make_multisample_blit_program() {
    using shader_sources::renderer_vulkan_draw_multisample_blit::kFragment;
    using shader_sources::renderer_vulkan_draw_multisample_blit::kVertex;
    const unsigned program = create_program();
    const std::array<unsigned, 2> shaders{
        create_shader(VK_SHADER_STAGE_VERTEX_BIT, kVertex), create_shader(VK_SHADER_STAGE_FRAGMENT_BIT, kFragment)
    };
    for (const unsigned shader : shaders) {
        attach_shader(program, shader);
    }
    link_program(program);
    for (const unsigned shader : shaders) {
        delete_shader(shader);
    }
    // Failed internal programs remain owned by the context, but cannot be used for a copy.
    if (!g->programs.find(program)->linked) {
        throw std::runtime_error(g->programs.find(program)->log);
    }
    return program;
}

// Points the blit's private texture at the colour of framebuffer `from`, sampled with `filter`,
// making the blit's program and texture the first time.
void bind_multisample_blit_source(unsigned from, VkFilter filter) {
    // These private names use the context's existing deferred resource ownership.
    if (g->multisample_blit_program == 0) {
        const unsigned program = make_multisample_blit_program();
        const unsigned texture = g->textures.add();
        g->multisample_blit_program = program;
        g->multisample_blit_texture = texture;
    }

    auto& texture = *g->textures.find(g->multisample_blit_texture);
    retire(std::move(texture.image));
    texture.image = from == 0 ? g->default_colour : colour_owner(from);
    texture.params.min = texture.params.mag = filter;
    texture.params.across = texture.params.down = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}

// Sets the state of the broadcast draw into `framebuffer`: the blit's program and texture, a
// viewport over the region's destination, and the source rectangle as texture coordinates.
void set_multisample_blit_state(
    const Image& source, const VkImageBlit& region, unsigned framebuffer
) {
    auto first = region.srcOffsets[0];
    auto last = region.srcOffsets[1];

    // A Vulkan viewport has positive size; reversed destination axes reverse the source UVs.
    if (region.dstOffsets[0].x > region.dstOffsets[1].x) {
        std::swap(first.x, last.x);
    }

    // The same for the vertical axis.
    if (region.dstOffsets[0].y > region.dstOffsets[1].y) {
        std::swap(first.y, last.y);
    }

    ++draw_state_changes.state;
    g->state = State{};
    g->state.draw_framebuffer = framebuffer;
    g->state.program = g->multisample_blit_program;
    g->state.unit_2d[0] = g->multisample_blit_texture;
    g->state.viewport[0] = std::min(region.dstOffsets[0].x, region.dstOffsets[1].x);
    g->state.viewport[1] = std::min(region.dstOffsets[0].y, region.dstOffsets[1].y);
    g->state.viewport[2] = std::abs(region.dstOffsets[1].x - region.dstOffsets[0].x);
    g->state.viewport[3] = std::abs(region.dstOffsets[1].y - region.dstOffsets[0].y);
    // The part of the source to sample, in texture coordinates.
    const std::array<float, 4> copy_region = {
        float(first.x) / float(source.width),
        float(first.y) / float(source.height),
        float(last.x - first.x) / float(source.width),
        float(last.y - first.y) / float(source.height),
    };

    set_uniform(
        *g->programs.find(g->multisample_blit_program),
        uniform_location(g->multisample_blit_program, "copy_region"),
        std::as_bytes(std::span(copy_region))
    );
}

// How the broadcast draw begins with the destination: kept when the graph can preserve it,
// cleared when the draw covers part of it and it cannot, else discarded.
renderer::graph::Load multisample_blit_load(bool preserve, bool initialize) {
    // The incoming image is kept.
    if (preserve) {
        return renderer::graph::Load::Preserve;
    }

    return initialize ? renderer::graph::Load::Clear : renderer::graph::Load::Discard;
}

// Records the broadcast draw, its state already set, into `framebuffer`'s colour `destination`
// through the graph.
void run_multisample_blit(Image& destination, unsigned framebuffer) {
    namespace graph = renderer::graph;
    GraphExecution execution;
    const auto input = execution.read_image(
        "multisample blit source", g->multisample_blit_texture, graph::Stage::FragmentShader
    );
    const bool preserve = image_contents_defined(destination, {graph::Aspect::Colour});
    const bool partial = g->state.viewport[0] != 0 || g->state.viewport[1] != 0
                         || g->state.viewport[2] != destination.width
                         || g->state.viewport[3] != destination.height;
    // Initialize untouched pixels when the graph cannot preserve the incoming image.
    const bool initialize = partial && !preserve;
    const auto output = execution.import_attachment(
        "multisample blit destination",
        framebuffer,
        graph::Aspect::Colour,
        preserve ? InitialContents::Preserve : InitialContents::Discard
    );

    // Either image the graph could not take fails the copy.
    if (!input || !output) {
        throw std::runtime_error(!input ? input.error().message : output.error().message);
    }

    auto pass = execution.make_pass("blit colour into multisample attachment");
    pass.images =
        {*input,
         {*output,
          {},
          {graph::Stage::ColourOutput,
           preserve ? graph::Access::ReadWrite : graph::Access::Write,
           graph::Layout::ColourAttachment},
          multisample_blit_load(preserve, initialize),
          graph::Store::Preserve,
          partial}};
    execution.add_pass(std::move(pass));
    const auto copied = execution.run([initialize](unsigned) {
        // The part outside the draw is cleared first.
        if (initialize) {
            clear(VK_IMAGE_ASPECT_COLOR_BIT);
        }

        draw(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 3, 1, false, VK_INDEX_TYPE_UINT16, 0, 0);
    });

    // A graph that could not run fails the copy.
    if (!copied) {
        throw std::runtime_error(copied.error().message);
    }
}

// Draws a clamped source rectangle into every sample, including scaled or flipped colour copies.
void blit_into_multisample(const BlitJob& job, const VkImageBlit& region) {
    const BlitState restore;
    end_rendering(PassEnd::Copy);

    bind_multisample_blit_source(job.from, job.filter);
    set_multisample_blit_state(*job.src, region, job.to);
    run_multisample_blit(*job.dst, job.to);
}
