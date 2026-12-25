// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Bounded Vulkan colour-reconstruction cache for world textures.

#include "polaris/enhanced/renderer/texture_upscale.h"

#include <algorithm>
#include <utility>

#include "common/log.h"
#include "enhanced_texture_shaders.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"

namespace openrac::enhanced {
namespace {
// Allocates one complete RGBA8 cache entry with the requested wrap behaviour.
renderer::gpu::Texture allocate_upscaled_texture(int width, int height, unsigned wrap) {
    using renderer::gpu::Wrap;
    renderer::gpu::Texture result;

    result.make(
        {.width = width * 2,
         .height = height * 2,
         .sampler = {
             .across = (wrap & 1) != 0 ? Wrap::Repeat : Wrap::Clamp,
             .down = (wrap & 2) != 0 ? Wrap::Repeat : Wrap::Clamp,
         }}
    );

    return result;
}

// Cache misses inside graphics callbacks own their compute, transfer and sampling dependencies.
Result<void> record_upscale(
    unsigned buffer, unsigned texture, std::size_t bytes, int width, int height
) {
    namespace graph = renderer::graph;
    vk::GraphExecution execution;

    const auto output =
        execution.import_buffer("upscale scratch", buffer, vk::InitialContents::Discard);

    // The scratch buffer must import.
    if (!output) {
        return unexpected(output.error());
    }

    const auto image =
        execution.import_image("upscaled texture", texture, vk::InitialContents::Discard);

    // The upscaled texture must import.
    if (!image) {
        return unexpected(image.error());
    }

    graph::Pass compute{
        "texture upscale",
        {},
        {{*output,
          {0, bytes},
          {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer}}}
    };
    const auto captured = execution.capture_compute_reads(compute);

    // The compute pass cannot run without its inputs.
    if (!captured) {
        return unexpected(captured.error());
    }

    execution.add_pass(std::move(compute));
    graph::CommandBuffer commands;

    commands.copy_buffer_to_image(*output, {0, bytes}, *image);
    const auto copy = commands.declarations("upscale texture copy");
    const auto added = execution.add_pass(copy, std::move(commands));

    // A failed copy pass is passed on.
    if (!added) {
        return unexpected(added.error());
    }

    execution.add_pass(
        graph::shader_read_export(
            "upscaled texture consumers",
            copy,
            graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader
        )
    );
    return execution.run([width, height](unsigned) {
        renderer::gpu::dispatch(
            static_cast<unsigned>((width * 2 + 7) / 8), static_cast<unsigned>((height * 2 + 7) / 8)
        );
    });
}
}  // namespace

void install_texture_upscaler(renderer::TexturePool& textures) {
    // Applications register enhanced providers; the scene depends only on the pool's interface.
    if (renderer::enhanced_rendering_available() && !textures.has_upscaled_texture_colours()) {
        textures.set_upscaled_texture_colours(std::make_unique<TextureUpscaler>());
    }
}

void TextureUpscaler::release(Entry& entry) {
    // Release every wrap mode's texture of the source.
    for (auto& texture : entry.textures) {
        // Only made textures count against the cache.
        if (texture.id() != 0) {
            texture.release();
            m_cache_bytes -= entry.bytes;
        }
    }
}

bool TextureUpscaler::reserve(std::size_t bytes, std::uint64_t frame) {
    // A texture larger than the whole cache is never cached.
    if (bytes > kCacheBudget) {
        return false;
    }

    // Keep recently used colours to avoid rebuilding an oversized working set each frame.
    while (m_cache_bytes + bytes > kCacheBudget) {
        Entry* oldest = nullptr;

        // Find the oldest entry not used for the pool's keep time.
        for (auto& [source, entry] : m_cache) {
            const bool cached = std::ranges::any_of(entry.textures, [](const auto& texture) {
                return texture.id() != 0;
            });

            // Only entries kept past the keep time can be dropped.
            if (cached && frame - entry.last_used >= renderer::TexturePool::kKeepFrames
                && (!oldest || entry.last_used < oldest->last_used)) {
                oldest = &entry;
            }
        }

        // Nothing can be dropped, so there is no room.
        if (!oldest) {
            return false;
        }

        release(*oldest);
    }

    return true;
}

unsigned TextureUpscaler::prepare(
    unsigned source, int width, int height, unsigned wrap, std::uint64_t frame
) {
    // Upscaling needs enhanced rendering and a texture larger than one texel.
    if (!renderer::enhanced_rendering_available() || width <= 1 || height <= 1) {
        return 0;
    }

    auto& entry = m_cache[source];

    entry.last_used = frame;
    auto& result = entry.textures[wrap];

    // A cached result is used again.
    if (result.id() != 0) {
        return result.id();
    }

    const auto bytes = byte_size(width, height);

    // The result must fit the cache.
    if (!reserve(bytes, frame)) {
        return 0;
    }

    std::string error;

    result = create(source, width, height, wrap, error);

    // A made texture is counted against the cache.
    if (result.id() != 0) {
        entry.bytes = bytes;
        m_cache_bytes += bytes;
        ++m_cache_builds;
    } else {
        static log::Capped told(1);

        // Warn once when upscaling fails.
        if (told()) {
            log::warn("{}; using Normal filtering", error);
        }
    }

    return result.id();
}

void TextureUpscaler::forget(unsigned source) {
    auto found = m_cache.find(source);

    // Drop the source's entry when it is cached.
    if (found != m_cache.end()) {
        release(found->second);
        m_cache.erase(found);
    }
}

bool TextureUpscaler::build_shader(unsigned wrap, std::string& error) {
    auto& shader = m_shaders[wrap];

    // Each wrap mode's shader is built on first use.
    if (!shader.id()) {
        const auto source_code = recipe_sources::texture_upscale(wrap);

        // A failed build gives no texture.
        if (!shader.build_compute("texture upscale", source_code, error)) {
            return false;
        }
    }

    return true;
}

renderer::gpu::Texture TextureUpscaler::create(
    unsigned source, int width, int height, unsigned wrap, std::string& error
) {
    // Upscaling needs enhanced rendering.
    if (!renderer::enhanced_rendering_available()) {
        return {};
    }

    // Each wrap mode's shader is built on first use; a failed build gives no texture.
    if (!build_shader(wrap, error)) {
        return {};
    }

    auto& shader = m_shaders[wrap];
    renderer::gpu::Texture result = allocate_upscaled_texture(width, height, wrap);

    shader.use();
    shader.set("tex_T0", 0);
    shader.set("wrap_mode", static_cast<int>(wrap));
    renderer::gpu::use_texture(0, source);
    const auto bytes = byte_size(width, height);

    // The shader overwrites exactly the bytes copied to the result.
    if (bytes > m_buffer.size()) {
        m_buffer.reserve(bytes, renderer::gpu::Usage::Stream);
    }

    renderer::gpu::use_storage(0, m_buffer);
    const auto recorded = record_upscale(m_buffer.id(), result.id(), bytes, width, height);

    renderer::gpu::use_storage(0, 0U);

    // A failed recording deletes the half-made texture.
    if (!recorded) {
        result.release();
        error = recorded.error().message;
        return {};
    }

    return result;
}

void TextureUpscaler::clear_cache() {
    // Release every cached texture.
    for (auto& [source, entry] : m_cache) {
        release(entry);
    }

    m_cache.clear();
}

void TextureUpscaler::release() {
    clear_cache();

    // Release every wrap mode's shader.
    for (auto& shader : m_shaders) {
        shader.release();
    }

    m_buffer.release();
}
}  // namespace openrac::enhanced
