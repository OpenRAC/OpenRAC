// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The buffers and textures of polaris/gpu made with Vulkan (gpu_backend.h).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "polaris/backends/vulkan/draw/gpu_backend.h"
#include "polaris/backends/vulkan/draw/gpu_native.h"
#include "polaris/backends/vulkan/draw/gpu_state.h"
#include "polaris/backends/vulkan/passes/native_compute.h"
#include "polaris/backends/vulkan/pipelines/programs.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/format.h"
#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/rect.h"
#include "polaris/gpu/slots.h"

namespace openrac::renderer::gpu::vulkan {

using vk::detail::draw_state_changes;
using vk::detail::g;

namespace {

// The last level read of a texture that has them all: past the smallest one.
constexpr int kEveryLevel = 1000;

// Makes the next draws read `texture` as `wanted`.
void read_as(unsigned texture, const vk::detail::SamplerParams& wanted) {
    vk::detail::SamplerParams& held = g->textures.find(texture)->params;

    // The next draw looks its textures up again when one of them changes.
    if (held != wanted) {
        held = wanted;
        ++draw_state_changes.textures;
    }
}

}  // namespace

unsigned name_of(const Sampler& sampler) {
    // Each mix of the settings has its place: two ways to enlarge, four to reduce, two wraps.
    const std::size_t place = (sampler.enlarged == Filter::Nearest ? 0u : 1u)
                              + 2 * static_cast<std::size_t>(sampler.reduced)
                              + 8 * static_cast<std::size_t>(sampler.across)
                              + 16 * static_cast<std::size_t>(sampler.down);
    unsigned& name = g->gpu_samplers[place];

    // The first draw that reads this way makes it.
    if (name == 0) {
        name = g->samplers.add();
        *g->samplers.find(name) = native(sampler);
    }

    return name;
}

unsigned VulkanBackend::make_program(const ProgramSource& source, std::string& log) {
    struct Stage {
        VkShaderStageFlagBits stage;
        std::string_view text;
        const char* name;
        unsigned made = 0;
    };

    const unsigned program = vk::detail::create_program();

    std::array stages{
        Stage{VK_SHADER_STAGE_VERTEX_BIT, source.vertex, "vertex shader"},
        Stage{VK_SHADER_STAGE_FRAGMENT_BIT, source.fragment, "fragment shader"},
        Stage{VK_SHADER_STAGE_COMPUTE_BIT, source.compute, "compute shader"},
    };

    // A program has either the first two or the last one.
    for (Stage& stage : stages) {
        // The others have no source.
        if (!stage.text.empty()) {
            stage.made = vk::detail::create_shader(stage.stage, stage.text);
            vk::detail::attach_shader(program, stage.made);
        }
    }

    g->programs.find(program)->enhanced_only = source.use == ProgramUse::Enhanced;
    g->programs.find(program)->ahead = source.ahead;
    vk::detail::link_program(program);

    const bool linked = g->programs.find(program)->linked;

    // A program that stands in for a missing variant links, and says so.
    log = g->programs.find(program)->log;

    // The stages are compiled on their own only to say which one is wrong.
    for (const Stage& stage :
         linked || source.ahead ? std::span<const Stage>{} : std::span<const Stage>(stages)) {
        // Not every program has it.
        if (stage.made == 0) {
            continue;
        }

        vk::detail::compile_shader(stage.made);
        const vk::detail::Shader& compiled = *g->shaders.find(stage.made);

        // It says more than the link does.
        if (!compiled.compiled) {
            log = std::format("{}: {}", stage.name, compiled.log);
            break;
        }
    }

    // The program keeps what it needs of its stages; a name of 0 is passed over.
    for (const Stage& stage : stages) {
        vk::detail::delete_shader(stage.made);
    }

    // Nobody can use it.
    if (!linked) {
        vk::detail::delete_program(program);
        return 0;
    }

    return program;
}

void VulkanBackend::free_program(unsigned program) {
    ++draw_state_changes.state;
    vk::detail::delete_program(program);
}

void VulkanBackend::use_program(unsigned program) {
    vk::detail::use_program(program);
}

unsigned VulkanBackend::make_buffer() {
    return g->buffers.add();
}

void VulkanBackend::write_buffer(
    unsigned buffer, const std::byte* bytes, std::size_t size, Usage usage
) {
    ++draw_state_changes.state;
    vk::detail::Buffer& held = *g->buffers.find(buffer);

    vk::detail::fill_buffer(held, bytes, size, usage == Usage::Static);

    // Without bytes a compute program fills it.
    if (bytes == nullptr && size != 0) {
        vk::detail::mark_storage(held);
    }
}

void VulkanBackend::update_buffer(
    unsigned buffer, std::size_t offset, std::span<const std::byte> bytes
) {
    ++draw_state_changes.state;
    vk::detail::update_buffer(*g->buffers.find(buffer), offset, bytes.size(), bytes.data());
}

void VulkanBackend::free_buffer(unsigned buffer) {
    ++draw_state_changes.state;
    vk::detail::drop_buffer(buffer);
}

unsigned VulkanBackend::make_texture() {
    return g->textures.add();
}

bool VulkanBackend::write_texture(
    unsigned texture, const TextureDesc& desc, std::span<const std::span<const std::byte>> levels
) {
    ++draw_state_changes.state;
    vk::detail::Texture& made = *g->textures.find(texture);
    const bool blocks = is_blocks(desc.format);
    // Without pixels the first level is made all the same; storage is made on its own.
    const std::size_t count = std::max<std::size_t>(levels.size(), 1);

    const bool stored =
        desc.storage && vk::allocate_storage_texture(texture, desc.format, desc.width, desc.height);

    // The device writes no texture of this format from compute.
    if (desc.storage && !stored) {
        return false;
    }

    // Each level is half as wide and as high as the last.
    for (std::size_t i = 0; i < count && !stored; ++i) {
        const int level = static_cast<int>(i);

        const vk::detail::LevelPixels given{
            .width = std::max(desc.width >> level, 1),
            .height = std::max(desc.height >> level, 1),
            .pixels = levels.empty() ? nullptr : levels[i].data(),
        };
        const bool taken = blocks ? vk::detail::define_block_level(made, level, desc.format, given)
                                  : vk::detail::define_level(made, level, desc.format, given);

        // The device has no such format, or no room.
        if (!taken) {
            return false;
        }
    }

    const Sampler& sampler = desc.sampler;
    const bool smooth = sampler.reduced == Filter::Smooth;

    // The smaller copies are made from the pixels just written.
    if (smooth && count == 1 && !blocks && !levels.empty()) {
        vk::detail::make_chain(made);
    }

    made.params = native(sampler);
    made.params.anisotropy = desc.anisotropy;
    // Given levels end where they end; made ones go down to one pixel.
    made.max_level = smooth && count == 1 && !blocks ? kEveryLevel : static_cast<int>(count) - 1;

    return true;
}

void VulkanBackend::update_texture(
    unsigned texture, const Rect& area, std::span<const std::byte> pixels
) {
    ++draw_state_changes.state;
    vk::detail::update_level(
        *g->textures.find(texture), 0, {area.x, area.y}, {area.width, area.height, pixels.data()}
    );
}

void VulkanBackend::view_buffer(unsigned texture, Format format, unsigned buffer) {
    ++draw_state_changes.state;
    vk::detail::Texture& view = *g->textures.find(texture);

    view.buffer = buffer;
    view.buffer_format = vk::detail::format_of(format).vk;
}

void VulkanBackend::set_wrap(unsigned texture, Wrap across, Wrap down) {
    vk::detail::SamplerParams wanted = g->textures.find(texture)->params;
    const vk::detail::SamplerParams given = native(Sampler{.across = across, .down = down});

    wanted.across = given.across;
    wanted.down = given.down;
    read_as(texture, wanted);
}

void VulkanBackend::set_filter(unsigned texture, Filter larger, Filter smaller) {
    vk::detail::SamplerParams wanted = g->textures.find(texture)->params;
    const vk::detail::SamplerParams given = native(Sampler{.enlarged = larger, .reduced = smaller});

    wanted.min = given.min;
    wanted.mag = given.mag;
    wanted.mipmapped = given.mipmapped;
    wanted.mip = given.mip;
    read_as(texture, wanted);
}

void VulkanBackend::set_anisotropy(unsigned texture, float samples) {
    ++draw_state_changes.textures;
    g->textures.find(texture)->params.anisotropy = samples;
}

Backend& the_backend() {
    static VulkanBackend backend;

    return backend;
}

DeviceInfo VulkanBackend::info() const {
    return {
        .name = g->properties.deviceName,
        .api = "Vulkan " + g->api_version,
        .driver = g->driver_version,
        .software = vk::software(),
    };
}

bool VulkanBackend::takes(Format format) const {
    // Whole pixels are taken everywhere; each kind of blocks is a feature of its own.
    switch (format) {
        case Format::Bc1:
        case Format::Bc2:
        case Format::Bc3:
        case Format::Bc6Float:
        case Format::Bc7:
            return g->features.textureCompressionBC != VK_FALSE;
        case Format::Astc4:
            return g->features.textureCompressionASTC_LDR != VK_FALSE;
        case Format::Astc8:
            return g->astc_hdr;
        default:
            return true;
    }
}

int VulkanBackend::samples_for(int wanted) const {
    return vk::detail::samples_for(g->properties.limits, wanted);
}

void VulkanBackend::finish() {
    vk::detail::flush_and_wait();
}

Limits VulkanBackend::limits() const {
    const VkPhysicalDeviceLimits& device = g->properties.limits;

    return {
        .buffer_texels = device.maxTexelBufferElements,
        .texture_side = static_cast<int>(device.maxImageDimension2D),
        .storage_slots = vk::detail::kUniformBindings,
        .anisotropy = g->features.samplerAnisotropy ? device.maxSamplerAnisotropy : 1.0f,
        .samples = vk::detail::max_samples(device),
        .compute = true,
        .depth_clamp = g->features.depthClamp != VK_FALSE,
        // n / d in a 24-bit depth parts close surfaces no better than -w to w depth, and worse up
        // close.
        .precise_depth = g->float_depth_format == VK_FORMAT_D32_SFLOAT_S8_UINT,
        .ordered_passes = true,
        .any_thread = true,
    };
}

void VulkanBackend::copy_to_texture(unsigned framebuffer, unsigned texture, int width, int height) {
    ++draw_state_changes.state;
    vk::detail::copy_to_texture(framebuffer, *g->textures.find(texture), width, height);
}

void VulkanBackend::free_texture(unsigned texture) {
    ++draw_state_changes.state;
    vk::detail::drop_texture(texture);
}

unsigned VulkanBackend::make_surface(Format format, int width, int height, int samples) {
    ++draw_state_changes.state;
    vk::detail::ImagePtr image = vk::detail::make_image(
        vk::detail::format_of(format), width, height, 1, static_cast<VkSampleCountFlagBits>(samples)
    );

    // The device has no such format, or no room.
    if (!image) {
        return 0;
    }

    const unsigned surface = g->renderbuffers.add();

    g->renderbuffers.find(surface)->image = std::move(image);

    return surface;
}

void VulkanBackend::free_surface(unsigned surface) {
    ++draw_state_changes.state;
    vk::detail::retire(std::move(g->renderbuffers.find(surface)->image));
    g->renderbuffers.erase(surface);
}

unsigned VulkanBackend::make_framebuffer(const Attachments& pictures) {
    const unsigned framebuffer = g->framebuffers.add();
    vk::detail::Framebuffer& made = *g->framebuffers.find(framebuffer);

    made.colour_texture = pictures.colour_texture;
    made.colour_renderbuffer = pictures.colour_surface;
    made.depth_texture = pictures.depth_texture;
    made.depth_renderbuffer = pictures.depth_surface;

    // One of the pictures has no memory, or their samples differ.
    if (!vk::detail::complete(made, vk::detail::target_of(framebuffer))) {
        g->framebuffers.erase(framebuffer);
        return 0;
    }

    return framebuffer;
}

void VulkanBackend::free_framebuffer(unsigned framebuffer) {
    ++draw_state_changes.state;
    vk::detail::drop_framebuffer(framebuffer);
}

void VulkanBackend::read(unsigned framebuffer, const Rect& area, bool floats, void* pixels) {
    ++draw_state_changes.state;
    vk::detail::read_area(
        framebuffer, {area.x, area.y, area.width, area.height}, {.floats = floats}, pixels
    );
}

void VulkanBackend::use_texture(unsigned slot, unsigned texture) {
    vk::detail::bind_texture_at(slot, vk::SamplerKind::Texture2D, texture);
}

void VulkanBackend::use_texels(unsigned slot, unsigned records) {
    vk::detail::bind_texture_at(slot, vk::SamplerKind::Buffer, records);
}

void VulkanBackend::use_storage(unsigned slot, unsigned buffer) {
    ++vk::detail::draw_state_changes.state;
    vk::detail::bind_storage_at(slot, buffer);
}

}  // namespace openrac::renderer::gpu::vulkan
