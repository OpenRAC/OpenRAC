// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Bounded Vulkan colour-reconstruction cache for world textures.

#include "enhanced/renderer/texture_upscale.h"

#include <algorithm>
#include <utility>

#include "common/log.h"
#include "enhanced/renderer/shader_recipe_sources.h"
#include "enhanced_texture_shaders.h"
#include "renderer/gl/gl.h"
#include "renderer/textures/texture_pool.h"
#if defined(OPENRAC_VULKAN) && OPENRAC_VULKAN
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/vkgl.h"
#endif
namespace openrac::enhanced {
using namespace openrac::gl;

#if defined(OPENRAC_VULKAN) && OPENRAC_VULKAN
namespace {
// Allocates one complete RGBA8 cache entry with the requested wrap behaviour.
unsigned allocate_upscaled_texture(int width, int height, unsigned wrap) {
    unsigned result = 0;

    glGenTextures(1, &result);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, result);
    glTexImage2D(
        GL_TEXTURE_2D, 0, GL_RGBA8, width * 2, height * 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (wrap & 1) ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (wrap & 2) ? GL_REPEAT : GL_CLAMP_TO_EDGE);

    return result;
}

// Cache misses inside graphics callbacks own their compute, transfer and sampling dependencies.
Result<void> record_upscale(
    unsigned buffer, unsigned texture, std::size_t bytes, int width, int height
) {
    namespace graph = renderer::graph;
    vkgl::GraphExecution execution;

    const auto output =
        execution.import_buffer("upscale scratch", buffer, vkgl::InitialContents::Discard);

    // The scratch buffer must import.
    if (!output) {
        return unexpected(output.error());
    }

    const auto image =
        execution.import_image("upscaled texture", texture, vkgl::InitialContents::Discard);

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
        glDispatchCompute(
            static_cast<unsigned>((width * 2 + 7) / 8),
            static_cast<unsigned>((height * 2 + 7) / 8),
            1
        );
    });
}
}  // namespace
#endif

void install_texture_upscaler(renderer::TexturePool& textures) {
    // Applications register enhanced providers; the scene depends only on the pool's interface.
    if (enhanced_rendering_available() && !textures.has_upscaled_texture_colours()) {
        textures.set_upscaled_texture_colours(std::make_unique<TextureUpscaler>());
    }
}

void TextureUpscaler::release(Entry& entry) {
    // Release every wrap mode's texture of the source.
    for (auto& texture : entry.textures) {
        // Only made textures count against the cache.
        if (texture) {
            glDeleteTextures(1, &texture);
            m_cache_bytes -= entry.bytes;
            texture = 0;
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
            const bool cached =
                std::any_of(entry.textures.begin(), entry.textures.end(), [](unsigned id) {
                    return id != 0;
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
    if (!enhanced_rendering_available() || width <= 1 || height <= 1) {
        return 0;
    }

    auto& entry = m_cache[source];

    entry.last_used = frame;
    auto& result = entry.textures[wrap];

    // A cached result is used again.
    if (result) {
        return result;
    }

    const auto bytes = byte_size(width, height);

    // The result must fit the cache.
    if (!reserve(bytes, frame)) {
        return 0;
    }

    std::string error;

    result = create(source, width, height, wrap, error);

    // A made texture is counted against the cache.
    if (result) {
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

    return result;
}

void TextureUpscaler::forget(unsigned source) {
    auto found = m_cache.find(source);

    // Drop the source's entry when it is cached.
    if (found != m_cache.end()) {
        release(found->second);
        m_cache.erase(found);
    }
}

#if defined(OPENRAC_VULKAN) && OPENRAC_VULKAN
bool TextureUpscaler::build_shader(unsigned wrap, std::string& error) {
    auto& shader = m_shaders[wrap];

    // Each wrap mode's shader is built on first use.
    if (!shader.id()) {
        const auto source_code = recipe_sources::texture_upscale(wrap);

        // A failed build gives no texture.
        if (!shader.build_compute("texture upscale", source_code, error)) {
            return false;
        }

        // The scratch buffer is made once.
        if (!m_buffer) {
            glGenBuffers(1, &m_buffer);
        }
    }

    return true;
}
#endif

unsigned TextureUpscaler::create(
    unsigned source, int width, int height, unsigned wrap, std::string& error
) {
#if defined(OPENRAC_VULKAN) && OPENRAC_VULKAN
    // Upscaling needs enhanced rendering.
    if (!enhanced_rendering_available()) {
        return 0;
    }

    // Each wrap mode's shader is built on first use; a failed build gives no texture.
    if (!build_shader(wrap, error)) {
        return 0;
    }

    auto& shader = m_shaders[wrap];
    const unsigned result = allocate_upscaled_texture(width, height, wrap);

    shader.use();
    glUniform1i(shader.uniform("tex_T0"), 0);
    glUniform1i(shader.uniform("wrap_mode"), static_cast<int>(wrap));
    glBindTexture(GL_TEXTURE_2D, source);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buffer);
    const auto bytes = byte_size(width, height);

    // The shader overwrites exactly the bytes copied to the result.
    if (bytes > m_buffer_capacity) {
        glBufferData(
            GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_DRAW
        );
        m_buffer_capacity = bytes;
    }

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_buffer);
    const auto recorded = record_upscale(m_buffer, result, bytes, width, height);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);

    // A failed recording deletes the half-made texture.
    if (!recorded) {
        glDeleteTextures(1, &result);
        error = recorded.error().message;
        return 0;
    }

    return result;
#else
    (void)source;
    (void)width;
    (void)height;
    (void)wrap;
    error = "edge-aware texture upscaling requires Vulkan";
    return 0;
#endif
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

    // Release the scratch buffer.
    if (m_buffer) {
        glDeleteBuffers(1, &m_buffer);
    }

    m_buffer = 0;
    m_buffer_capacity = 0;
}
}  // namespace openrac::enhanced
