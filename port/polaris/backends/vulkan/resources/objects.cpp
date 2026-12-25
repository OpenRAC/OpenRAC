// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The work of the backend's objects (vk_internal.h): textures, buffers, vertex arrays, draws,
// samplers and framebuffers. Programs are in programs.cpp.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <volk.h>

#include "polaris/backends/vulkan/draw/multisample_blit_sources.h"
#include "polaris/backends/vulkan/graph/attachment_copy.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/graph/graph_immediate_work.h"
#include "polaris/backends/vulkan/graph/surface_batch.h"
#include "polaris/backends/vulkan/pipelines/programs.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

namespace {

#define OPENRAC_GLAPI

}  // namespace

int max_samples(const VkPhysicalDeviceLimits& l) {
    return samples_for(l, 64);
}

int samples_for(const VkPhysicalDeviceLimits& l, int wanted) {
    // Without a depth resolve a multisampled depth image could not be read back.
    if (!g->depth_resolve) {
        return 1;
    }

    const VkSampleCountFlags counts =
        l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;

    // From 64 down, the first count the device allows.
    for (int c = 64; c > 1; c >>= 1) {
        // The device allows this count.
        if (c <= wanted && (counts & static_cast<VkSampleCountFlags>(c)) != 0) {
            return c;
        }
    }

    return 1;
}

namespace {

// A half float's value (IEEE 754 binary16).
float half_to_float(std::uint16_t h) {
    const int exponent = (h >> 10) & 0x1F;
    const int mantissa = h & 0x3FF;
    const float sign = (h & 0x8000) != 0 ? -1.0f : 1.0f;

    // A zero exponent is a subnormal or zero: the mantissa scaled by 2 to the power -24.
    if (exponent == 0) {
        return sign * std::ldexp(static_cast<float>(mantissa), -24);
    }

    // The largest exponent is infinity, or NaN when the mantissa is not zero.
    if (exponent == 31) {
        return mantissa != 0 ? NAN : sign * INFINITY;
    }

    return sign * std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, exponent - 15);
}

// A read's rectangle clipped to the image: where it lies in the image, and how far its corner
// lies from the corner of the rectangle asked for.
struct ReadRegion {
    int x0 = 0;      // Its left column in the image.
    int y0 = 0;      // Its bottom row in the image.
    int width = 0;   // Its columns.
    int height = 0;  // Its rows.
    int dx = 0;      // x0 less the rectangle's x.
    int dy = 0;      // y0 less the rectangle's y.
};

// A host-visible buffer a read copies the pixels into.
struct ReadBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;    // The buffer.
    VmaAllocation allocation = nullptr;  // Its memory.
    VmaAllocationInfo got{};             // Where its memory is mapped.
    VkDeviceSize size = 0;               // Its bytes.
};

// Whether read_area() can read `image`: a single-sample frame, as bytes, or as floats from a half
// float one.
bool readable(const Image* image, bool floats) {
    return image != nullptr && image->samples == VK_SAMPLE_COUNT_1_BIT
           && (!floats || image->format == VK_FORMAT_R16G16B16A16_SFLOAT);
}

// The part of the rectangle (x, y, w, h) that lies inside `image`; empty when none does.
ReadRegion clip_read(const Image& image, std::array<int, 4> rect) {
    const auto [x, y, w, h] = rect;
    const int x0 = std::clamp(x, 0, image.width);
    const int y0 = std::clamp(y, 0, image.height);
    const int x1 = std::clamp(x + w, x0, image.width);
    const int y1 = std::clamp(y + h, y0, image.height);

    return {x0, y0, x1 - x0, y1 - y0, x0 - x, y0 - y};
}

// Makes a mapped buffer of `size` bytes for a read; false when the device has no room.
bool make_read_buffer(VkDeviceSize size, ReadBuffer& out) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO;
    alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    out.size = size;
    return check(
        vmaCreateBuffer(g->allocator, &info, &alloc, &out.buffer, &out.allocation, &out.got),
        "a read-back buffer"
    );
}

// Copies `region` of `image` into `read` and waits for it. False, with the buffer freed once the
// GPU is done and fail() called, when the graph refuses the read.
bool copy_into_read_buffer(Image& image, const ReadRegion& region, const ReadBuffer& read) {
    // The screen's frame is read from its present copy.
    if (&image == g->default_colour.get()) {
        make_present_copy();
    }

    VkCommandBuffer cmd = cmd_for(&image, true);
    VkBufferImageCopy copy{};

    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {region.x0, region.y0, 0};
    copy.imageExtent =
        {static_cast<std::uint32_t>(region.width), static_cast<std::uint32_t>(region.height), 1};

    // The graph may refuse the read; the buffer is freed once the GPU is done, and the
    // read fails.
    try {
        GraphImmediateWork::read_image(cmd, image, {read.buffer, 0, read.size}, copy);
    } catch (const std::runtime_error&) {
        defer([buffer = read.buffer, allocation = read.allocation] {
            vmaDestroyBuffer(g->allocator, buffer, allocation);
        });
        refuse(Refusal::Work);
        return false;
    }

    count_copy(copy.imageExtent.width, copy.imageExtent.height);
    flush_and_wait();
    vmaInvalidateAllocation(g->allocator, read.allocation, 0, VK_WHOLE_SIZE);

    return true;
}

// Writes `count` half float channels from `from` into `to` as floats, or as bytes clamped to 0
// to 1 and scaled to 255.
void convert_half_row(const std::uint8_t* from, std::uint8_t* to, std::size_t count, bool floats) {
    // Each half float channel becomes a float or a clamped byte.
    for (std::size_t n = 0; n < count; ++n) {
        std::uint16_t bits = 0;

        std::memcpy(&bits, from + n * 2, 2);
        const float value = half_to_float(bits);

        // Floats keep the value; bytes are clamped to 0 to 1 and scaled to 255.
        if (floats) {
            std::memcpy(to + n * 4, &value, 4);
        } else {
            to[n] = static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        }
    }
}

// Writes the read's rows from `src` into `pixels` where the rectangle and the pitch put
// them. Rows come from the bottom: the same rows (vk.h, "Rows").
void write_read_rows(
    const ReadRegion& region, const ReadLayout& layout, const std::uint8_t* src, void* pixels
) {
    auto* dst = static_cast<std::uint8_t*>(pixels);
    const auto columns = static_cast<std::size_t>(region.width);

    // Copy each row into `pixels` where the rectangle and the pitch put it.
    for (int row = 0; row < region.height; ++row) {
        std::uint8_t* to = dst + layout.pitch * static_cast<std::size_t>(row + region.dy)
                           + static_cast<std::size_t>(region.dx) * layout.out_texel;
        const std::uint8_t* from = src + static_cast<std::size_t>(row) * columns * layout.texel;

        // An 8-bit frame's rows are already as they are asked for.
        if (!layout.half) {
            std::memcpy(to, from, columns * 4);
            continue;
        }

        convert_half_row(from, to, columns * 4, layout.floats);
    }
}

}  // namespace

bool read_area(unsigned from, const std::array<int, 4>& area, ReadLayout layout, void* pixels) {
    Image* image = target_of(from).colour;

    // Only a frame of one sample a pixel can be read.
    if (!readable(image, layout.floats)) {
        return false;
    }

    const ReadRegion region = clip_read(*image, area);

    // Nothing of the rectangle lies inside the image.
    if (region.width <= 0 || region.height <= 0) {
        return true;
    }

    // A float frame (an HDR one) is read as bytes, clamped as an 8-bit one's would be, or as
    // floats.
    layout.half = image->format == VK_FORMAT_R16G16B16A16_SFLOAT;
    layout.texel = layout.half ? 8 : 4;
    layout.out_texel = layout.floats ? 16 : 4;
    layout.pitch = std::max(layout.pitch, static_cast<std::size_t>(area[2]) * layout.out_texel);
    ReadBuffer read;

    // Without the read-back buffer there is nowhere to copy the pixels to.
    if (!make_read_buffer(
            static_cast<VkDeviceSize>(region.width) * static_cast<VkDeviceSize>(region.height)
                * layout.texel,
            read
        )) {
        return false;
    }

    // A read the graph refused has already been noted, and freed the buffer.
    if (!copy_into_read_buffer(*image, region, read)) {
        return false;
    }

    write_read_rows(region, layout, static_cast<const std::uint8_t*>(read.got.pMappedData), pixels);
    vmaDestroyBuffer(g->allocator, read.buffer, read.allocation);

    return true;
}

void copy_to_level(unsigned source, const Texture& texture, const LevelCopy& what) {
    Image* from = target_of(source).colour;

    const auto [level, first, offset, size] = what;
    const auto [x, y] = first;
    const auto [w, h] = size;

    // Nothing to copy without both images, an empty rectangle, or from a multisampled frame.
    if (!texture.image || from == nullptr || w <= 0 || h <= 0
        || from->samples != VK_SAMPLE_COUNT_1_BIT) {
        return;
    }

    Image& to = *texture.image;
    // Clipped to both images, what lies outside the source is undefined.
    const int sx = std::max(x, 0);
    const int sy = std::max(y, 0);
    const int dx = offset[0] + (sx - x);
    const int dy = offset[1] + (sy - y);
    const int cw = std::min({w - (sx - x), from->width - sx, (to.width >> level) - dx});
    const int ch = std::min({h - (sy - y), from->height - sy, (to.height >> level) - dy});

    // The clipped rectangle is empty or falls outside the target level.
    if (cw <= 0 || ch <= 0 || dx < 0 || dy < 0 || level >= to.levels) {
        return;
    }

    VkCommandBuffer cmd = cmd_for(from, true);

    to.touched = g->recording;
    barrier(cmd, *from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy copy{};

    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.srcOffset = {sx, sy, 0};
    copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, static_cast<std::uint32_t>(level), 0, 1};
    copy.dstOffset = {dx, dy, 0};
    copy.extent = {static_cast<std::uint32_t>(cw), static_cast<std::uint32_t>(ch), 1};

    // Images of one format are copied; images of two formats go through a blit, which converts.
    if (from->format == to.format) {
        GraphImmediateWork::copy_image(cmd, *from, to, std::span{&copy, 1});
        count_copy(copy.extent.width, copy.extent.height);
    } else {
        VkImageBlit blit{};

        blit.srcSubresource = copy.srcSubresource;
        blit.srcOffsets[0] = {sx, sy, 0};
        blit.srcOffsets[1] = {sx + cw, sy + ch, 1};
        blit.dstSubresource = copy.dstSubresource;
        blit.dstOffsets[0] = {dx, dy, 0};
        blit.dstOffsets[1] = {dx + cw, dy + ch, 1};
        GraphImmediateWork::blit_image(cmd, *from, to, blit, VK_FILTER_NEAREST);
        count_copy(copy.extent.width, copy.extent.height);
    }
}

void copy_to_texture(unsigned from, const Texture& texture, int width, int height) {
    copy_to_level(from, texture, {.size = {width, height}});
}

void drop_texture(unsigned name) {
    auto it = g->textures.objects.find(name);

    // A name that is no texture is skipped.
    if (it == g->textures.objects.end()) {
        return;
    }

    retire(std::move(it->second.image));
    g->textures.erase(name);

    // Unbind the name from the units' 2D slots.
    for (unsigned& b : g->state.unit_2d) {
        b = b == name ? 0 : b;
    }

    // And from the units' buffer texture slots.
    for (unsigned& b : g->state.unit_buffer) {
        b = b == name ? 0 : b;
    }
}

void upload_level(Image& image, const Slice& staged, int level, std::array<int, 4> rect) {
    const auto [x, y, w, h] = rect;
    VkCommandBuffer cmd = cmd_for(&image);

    copy_to_image(cmd, image, staged, level, x, y, w, h);
    barrier(cmd, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

namespace {

// Whether `t` holds a level 0 whose chain has a level `level` of `w` x `h`.
bool fits_chain(const Texture& t, int level, int w, int h) {
    return t.image && std::max(t.image->width >> level, 1) == w
           && std::max(t.image->height >> level, 1) == h;
}

// Grows the texture's image a full chain of levels when it has only level 0 so far. False when
// the device could not make the chain, so `level` has no place.
bool grow_chain(Texture& t, int level) {
    // The image has only level 0 so far: grow it a full chain of levels.
    if (t.image->levels <= level) {
        t.image = with_chain(t.image);
    }

    return t.image->levels > level;
}

// Level 0: sets the texture's size and format. Its contents are replaced where
// nothing has drawn with it yet; a new image is made where something has (what was recorded keeps
// the old one), unless levels past the first must be kept.
void set_level_zero(Texture& t, const Format& f, int w, int h) {
    const Image* old = t.image.get();
    const bool same = old != nullptr && old->width == w && old->height == h && old->format == f.vk;

    // A new image unless the old one is the same and may be written over.
    if (!same || (old->touched == g->recording && old->levels == 1)) {
        const int levels = same ? old->levels : 1;

        retire(std::move(t.image));
        t.image = make_image(f, w, h, levels, VK_SAMPLE_COUNT_1_BIT);
    }
}

}  // namespace

bool define_level(Texture& t, int level, renderer::gpu::Format format, const LevelPixels& given) {
    const auto [w, h, pixels] = given;

    // Shifting an int by its width is undefined, even when the requested mip does not exist.
    if (level >= std::numeric_limits<unsigned>::digits || !image_extent_valid(w, h)) {
        refuse(Refusal::Size);
        return false;
    }

    const Format f = format_of(format);

    // The device has no such format.
    if (f.vk == VK_FORMAT_UNDEFINED) {
        refuse(Refusal::Format);
        return false;
    }

    prepare_frame();

    // Level 0 sets the texture's size and format; a later level must fit the chain level 0 began.
    if (level == 0) {
        set_level_zero(t, f, w, h);
        t.format = format;
    } else if (!fits_chain(t, level, w, h) || !grow_chain(t, level)) {
        // A level that does not belong to the first one's chain, or a chain the device could not
        // make.
        return false;
    }

    // The device had no room for it.
    if (!t.image) {
        return false;
    }

    // A call with no pixels only sizes the texture.
    if (pixels == nullptr) {
        return true;
    }

    const Slice staged = stage_pixels(f, w, h, pixels);

    // Nothing was staged, so there is nothing to copy.
    if (staged.data == nullptr) {
        return false;
    }

    upload_level(*t.image, staged, level, {0, 0, w, h});

    return true;
}

bool define_block_level(
    Texture& texture, int level, renderer::gpu::Format format, const LevelPixels& given
) {
    const auto [width, height, pixels] = given;
    const Format block = format_of(format);

    // Bounds also make the compressed block-count arithmetic safe.
    if (!image_extent_valid(width, height)) {
        refuse(Refusal::Size);
        return false;
    }

    // The level and the format must describe an image the device takes.
    if (level >= std::numeric_limits<unsigned>::digits || !is_blocks(format)
        || block.vk == VK_FORMAT_UNDEFINED) {
        refuse(Refusal::Format);
        return false;
    }

    prepare_frame();

    // Level 0 makes a new image; a later level is copied into the chain level 0 began.
    if (level == 0) {
        retire(std::move(texture.image));
        texture.image = make_image(block, width, height, 1, VK_SAMPLE_COUNT_1_BIT);
        texture.format = format;
    } else if (texture.format != format || !fits_chain(texture, level, width, height)) {
        // A smaller level belongs to the chain of the level 0 given before, in its format.
        refuse(Refusal::Work);
        return false;
    } else if (!grow_chain(texture, level)) {
        // The device could not make the chain.
        return false;
    }

    // The device had no room for it.
    if (!texture.image) {
        return false;
    }

    // A call with no pixels only allocates the texture.
    if (pixels == nullptr) {
        return true;
    }

    const std::size_t size = renderer::gpu::picture_bytes(format, width, height);
    const auto staged = stage_compressed_pixels(pixels, size);

    // Nothing was staged, so there is nothing to copy.
    if (!staged.data) {
        return false;
    }

    upload_level(*texture.image, staged, level, {0, 0, width, height});
    g->submission.texture_upload_bytes += size;

    return true;
}

void update_level(const Texture& t, int level, std::array<int, 2> place, const LevelPixels& given) {
    const auto [w, h, pixels] = given;
    const auto [x, y] = place;

    // The texture must hold an image with this level, and there must be pixels to copy.
    if (!t.image || pixels == nullptr || w <= 0 || h <= 0 || level >= t.image->levels) {
        return;
    }

    Image& image = *t.image;
    const Format f{image.format, image.aspect, format_of(t.format).bytes};

    // The rectangle must lie inside the level.
    if (x < 0 || y < 0 || x + w > std::max(image.width >> level, 1)
        || y + h > std::max(image.height >> level, 1)) {
        return;
    }

    const Slice staged = stage_pixels(f, w, h, pixels);

    // Nothing was staged, so there is nothing to copy.
    if (staged.data == nullptr) {
        return;
    }

    upload_level(image, staged, level, {x, y, w, h});
}

void make_chain(Texture& texture) {
    // It holds no image yet.
    if (!texture.image) {
        return;
    }

    texture.image = with_chain(texture.image);

    // The device made the chain; fill its levels from level 0.
    if (texture.image->levels > 1) {
        generate_mipmaps(*texture.image);
    }
}

void drop_buffer(unsigned name) {
    auto it = g->buffers.objects.find(name);

    // A name that is no buffer is skipped.
    if (it == g->buffers.objects.end()) {
        return;
    }

    g->submission.cpu_mirror_bytes -= it->second.data.size();
    destroy_buffer(it->second);
    g->buffers.erase(name);
}

void mark_storage(Buffer& buffer) {
    buffer.storage = true;

    // A buffer the renderer owns is noted as one shaders may write.
    if (const auto owned = g->owned_buffer_writable.find(buffer.own);
        owned != g->owned_buffer_writable.end()) {
        owned->second = true;
    }
}

namespace {

void changed(Buffer& b) {
    ++b.version;
    b.changed_frame = g->frame_count;
}

}  // namespace

void fill_buffer(Buffer& buffer, const void* data, std::size_t size, bool written_once) {
    Buffer* const b = &buffer;

    g->submission.cpu_mirror_bytes -= b->data.size();
    const bool direct =
        data != nullptr && size > 0
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VkBufferDirectFill);

    // With direct fill, the CPU mirror is filled from the bytes at once; else zeroed, then copied.
    if (direct) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);

        b->data.assign(bytes, bytes + size);
    } else {
        b->data.assign(size, 0);
        g->submission.buffer_zero_fill_bytes += size;
    }

    g->submission.cpu_mirror_bytes += b->data.size();
    b->size = b->data.size();
    b->static_hint = written_once;
    b->rewritten = false;
    b->mirror_freed = false;
    b->staged = nullptr;

    // Copy the bytes into the zeroed mirror.
    if (!direct && data != nullptr && size > 0) {
        std::memcpy(b->data.data(), data, size);
    }

    changed(*b);
}

void update_buffer(Buffer& buffer, std::size_t offset, std::size_t size, const void* data) {
    Buffer* const b = &buffer;

    // A whole replacement with direct fill takes the new bytes without reading the old ones.
    if (offset == 0 && size == b->size
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VkBufferDirectFill)) {
        // No old byte survives a complete replacement. In particular, do not recover a discarded
        // CPU mirror from device memory only to overwrite it at once.
        g->submission.cpu_mirror_bytes -= b->data.size();
        const auto* bytes = static_cast<const std::uint8_t*>(data);

        b->data.assign(bytes, bytes + size);
        g->submission.cpu_mirror_bytes += b->data.size();
        b->keep_mirror = b->keep_mirror || b->mirror_freed;
        b->mirror_freed = false;
    } else {
        // Partial updates still require every untouched byte of the old buffer.
        buffer_bytes(*b);
        std::memcpy(b->data.data() + offset, data, size);
    }

    b->rewritten = true;
    changed(*b);
}

namespace {

// ---- Framebuffers ----

}  // namespace

void drop_framebuffer(unsigned name) {
    g->framebuffers.erase(name);

    // The draw framebuffer was the deleted one.
    if (g->state.draw_framebuffer == name) {
        g->state.draw_framebuffer = 0;
    }

    // The read framebuffer was the deleted one.
    if (g->state.read_framebuffer == name) {
        g->state.read_framebuffer = 0;
    }
}

bool complete(const Framebuffer& framebuffer, const Target& images) {
    const bool wants_colour =
        framebuffer.colour_texture != 0 || framebuffer.colour_renderbuffer != 0;
    const bool wants_depth = framebuffer.depth_texture != 0 || framebuffer.depth_renderbuffer != 0;

    // An allocated depth attachment must not conceal a failed colour allocation, or vice versa.
    if ((wants_colour && !images.colour) || (wants_depth && !images.depth)) {
        return false;
    }

    // Vulkan requires all attachments in this renderer's pass to use the same sample count.
    if (images.colour && images.depth && images.colour->samples != images.depth->samples) {
        return false;
    }

    return images.colour != nullptr || images.depth != nullptr;
}

namespace {

// The rectangles of copy_pictures' `r` (source x0, y0, x1, y1, then the destination's) as a
// Vulkan blit of `aspect` from `src` into `dst`, each clamped to its image. False when either is
// empty, and nothing is to be copied.
bool blit_region(
    const Image& src,
    const Image& dst,
    VkImageAspectFlags aspect,
    const std::array<int, 8>& r,
    VkImageBlit& b
) {
    b.srcSubresource = {aspect, 0, 0, 1};
    b.srcOffsets[0] = {std::clamp(r[0], 0, src.width), std::clamp(r[1], 0, src.height), 0};
    b.srcOffsets[1] = {std::clamp(r[2], 0, src.width), std::clamp(r[3], 0, src.height), 1};
    b.dstSubresource = {aspect, 0, 0, 1};
    b.dstOffsets[0] = {std::clamp(r[4], 0, dst.width), std::clamp(r[5], 0, dst.height), 0};
    b.dstOffsets[1] = {std::clamp(r[6], 0, dst.width), std::clamp(r[7], 0, dst.height), 1};
    return b.srcOffsets[0].x != b.srcOffsets[1].x && b.srcOffsets[0].y != b.srcOffsets[1].y
           && b.dstOffsets[0].x != b.dstOffsets[1].x && b.dstOffsets[0].y != b.dstOffsets[1].y;
}

// The owner of the colour image framebuffer `name` reads from: its texture's or renderbuffer's.
// Null for the default framebuffer and for one with no colour.
ImagePtr colour_owner(unsigned name) {
    const Framebuffer* fb = g->framebuffers.find(name);

    // The default framebuffer's image is the backend's own, never a picture that is presented.
    if (fb == nullptr) {
        return nullptr;
    }

    // A texture first, as target_of looks.
    if (const Texture* t = g->textures.find(fb->colour_texture); t != nullptr && t->image) {
        return t->image;
    }

    const Renderbuffer* r = g->renderbuffers.find(fb->colour_renderbuffer);

    return r != nullptr ? r->image : nullptr;
}

// Adds copy_pictures' linear colour copy from `from` into `to`, the default framebuffer, to the one
// that waits (the bars around the picture, PendingPresent::bars). False, with nothing changed, when
// it cannot wait: another picture's, one too many, or no copy waits.
bool hold_bar_copy(unsigned from, unsigned to, const std::array<int, 8>& r, VkFilter filter) {
    PendingPresent& waiting = g->present_copy;
    const ImagePtr source = colour_owner(from);

    // Only single-sampled, from the one picture the bars share, which is not the frame's.
    if (!waiting.pending || !source || source->samples != VK_SAMPLE_COUNT_1_BIT || to != 0
        || filter != VK_FILTER_LINEAR || source == waiting.source
        || (waiting.bars && waiting.bars != source)
        || waiting.bar_count == waiting.bar_regions.size()) {
        return false;
    }

    VkImageBlit region{};

    // An empty region is the ordinary path's to refuse.
    if (!blit_region(*source, *g->default_colour, VK_IMAGE_ASPECT_COLOR_BIT, r, region)) {
        return false;
    }

    // The screen's copy may be recorded in a buffer of its own: the picture is made ready here.
    if (!waiting.bars) {
        barrier(cmd_for(source.get(), true), *source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        waiting.bars = source;
    }

    waiting.bar_regions.at(waiting.bar_count++) = region;

    return true;
}

// Holds back copy_pictures' colour copy from `from` into `to`, the default framebuffer, when the
// pass before it only cleared that framebuffer (present-single-copy): the copy then waits for
// present_to_screen (PendingPresent). False, with nothing changed, when it cannot wait.
bool hold_present_copy(unsigned from, unsigned to, const std::array<int, 8>& r, VkFilter filter) {
    const ImagePtr source = colour_owner(from);
    const Image* dst = g->default_colour.get();
    VkImageBlit region{};

    // A single-sampled picture into the default framebuffer, as the frontend's present() copies.
    if (!renderer::render_opt::enabled(renderer::render_opt::Opt::PresentSingleCopy)
        || g->present_copy.pending || !source || source->samples != VK_SAMPLE_COUNT_1_BIT
        || dst == nullptr || to != 0
        || !blit_region(*source, *dst, VK_IMAGE_ASPECT_COLOR_BIT, r, region)) {
        return false;
    }

    VkClearColorValue clear{};

    // The rest of the default framebuffer must be one known colour: the pass before only cleared
    // it.
    if (!drop_clear_pass(clear)) {
        return false;
    }

    PendingPresent& waiting = g->present_copy;

    waiting.pending = true;
    waiting.source = source;
    waiting.region = region;
    waiting.filter = filter;
    waiting.clear = clear;

    return true;
}

// Ends the open pass with its colour resolved into `dst` when it draws into `src`, a
// multisampled image, and the blit asks for nothing else: all of it, unscaled and unflipped, into
// a single-sampled image of the same size and format. False, with nothing done, otherwise.
bool resolve_in_pass(Image& src, Image& dst, const std::array<int, 8>& r) {
    const bool whole = r[0] == 0 && r[1] == 0 && r[2] == src.width && r[3] == src.height
                       && r[4] == 0 && r[5] == 0 && r[6] == dst.width && r[7] == dst.height;

    // Only with the option on, for the whole image, from the open pass's multisampled colour into a
    // single-sampled colour attachment of the same size and format.
    if (!renderer::render_opt::enabled(renderer::render_opt::Opt::MsaaPassResolve) || !whole
        || !g->rendering || !g->pass.deferred || g->rendering_target.colour != &src
        || src.samples == VK_SAMPLE_COUNT_1_BIT || dst.samples != VK_SAMPLE_COUNT_1_BIT
        || src.format != dst.format || src.width != dst.width || src.height != dst.height
        || (dst.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0) {
        return false;
    }

    g->pass.resolve_colour = &dst;
    g->pass.used_colour = true;
    // The resolve writes only inside the render area: all of the image.
    touch_area(
        g->rendering_target,
        {{0, 0}, {static_cast<std::uint32_t>(src.width), static_cast<std::uint32_t>(src.height)}}
    );
    end_rendering(PassEnd::Copy);

    return true;
}

// One blit_framebuffer copy of one kind of attachment: from `src` into `dst`, the aspects in
// `aspect`, with `filter`, over the rectangles `r` (sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1).
struct BlitJob {
    Image* src = nullptr;                 // The image read.
    Image* dst = nullptr;                 // The image written.
    VkImageAspectFlags aspect = 0;        // The aspects copied.
    VkFilter filter = VK_FILTER_NEAREST;  // The filter of a scaled blit.
    std::array<int, 8> r{};               // The source and target rectangles.
    unsigned from = 0;                    // The framebuffer that has `src`.
    unsigned to = 0;                      // The framebuffer that has `dst`.
};

#include "polaris/backends/vulkan/draw/multisample_blit.inc"

// True for the depth or stencil aspects.
bool depth_aspects(VkImageAspectFlags aspect) {
    return (aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
}

// True for the integer formats the broadcast draw cannot copy.
bool integer_colour(VkFormat format) {
    return format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32G32B32A32_UINT;
}

// A single-sampled image into a multisampled one, which Vulkan transfer blits cannot write: the
// colour is broadcast by a draw. Refused for depth and integer colour, which need
// other shaders.
void blit_broadcast(const BlitJob& job) {
    // The broadcast draw handles only float and normalised colour.
    if (job.aspect != VK_IMAGE_ASPECT_COLOR_BIT || integer_colour(job.src->format)
        || integer_colour(job.dst->format)) {
        refuse(Refusal::Work);
        return;
    }

    VkImageBlit region{};

    // A region that clamps to nothing copies nothing.
    if (blit_region(*job.src, *job.dst, job.aspect, job.r, region)) {
        blit_into_multisample(job, region);
    }
}

// Whether a copy between images of one sample count the backend cannot do: into a multisampled
// image, a copy cannot scale, flip or change the sample count.
bool unsupported_multisample_copy(const BlitJob& job) {
    const auto [sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1] = job.r;

    return job.dst->samples != VK_SAMPLE_COUNT_1_BIT
           && (job.src->samples != job.dst->samples || sx1 <= sx0 || sy1 <= sy0
               || sx1 - sx0 != dx1 - dx0 || sy1 - sy0 != dy1 - dy0);
}

// A multisampled depth or stencil image resolved into a single-sampled one. vkCmdResolveImage is
// colour-only, so it is resolved through dynamic rendering; SAMPLE_ZERO is required by Vulkan 1.2+.
void resolve_depth_blit(VkCommandBuffer cmd, const BlitJob& job) {
    const auto [sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1] = job.r;
    Image& src = *job.src;
    Image& dst = *job.dst;

    // Only unscaled, unmoved and unflipped into a single-sampled image.
    if (dst.samples != VK_SAMPLE_COUNT_1_BIT || sx0 != dx0 || sy0 != dy0 || sx1 != dx1 || sy1 != dy1
        || sx0 < 0 || sy0 < 0 || sx1 <= sx0 || sy1 <= sy0) {
        refuse(Refusal::Work);  // an unsupported depth resolve region
        return;
    }

    barrier(cmd, src, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    barrier(cmd, dst, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    const VkRect2D area{
        {sx0, sy0},
        {static_cast<std::uint32_t>(std::min({sx1, src.width, dst.width}) - sx0),
         static_cast<std::uint32_t>(std::min({sy1, src.height, dst.height}) - sy0)}
    };
    record_depth_resolve(cmd, src, dst, area, job.aspect);
}

// Whether the blit is an unscaled copy between images of one sample count of depth, stencil or a
// multisampled colour: those are copied, not blitted.
bool unscaled_copy(const BlitJob& job) {
    const auto [sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1] = job.r;

    return (depth_aspects(job.aspect) || job.src->samples != VK_SAMPLE_COUNT_1_BIT)
           && job.src->samples == job.dst->samples && sx1 - sx0 == dx1 - dx0
           && sy1 - sy0 == dy1 - dy0 && sx1 > sx0 && sy1 > sy0;
}

// Copies the blit's region unscaled. Depth and stencil formats need not support BLIT_DST; an
// unscaled copy has no such requirement. Each aspect is copied separately.
void copy_unscaled(VkCommandBuffer cmd, const BlitJob& job) {
    const auto [sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1] = job.r;
    std::array<VkImageCopy, 2> copies{};
    std::uint32_t count = 0;

    // One copy region per aspect the blit asks for.
    for (const auto bit :
         {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
        // The blit does not ask for this aspect.
        if ((job.aspect & bit) == 0) {
            continue;
        }

        auto& copy = copies.at(count++);

        copy.srcSubresource = {static_cast<VkImageAspectFlags>(bit), 0, 0, 1};
        copy.dstSubresource = copy.srcSubresource;
        copy.srcOffset = {sx0, sy0, 0};
        copy.dstOffset = {dx0, dy0, 0};
        copy.extent =
            {static_cast<std::uint32_t>(sx1 - sx0), static_cast<std::uint32_t>(sy1 - sy0), 1};
    }

    record_image_copy(cmd, *job.src, *job.dst, std::span(copies.data(), count));
}

// A multisampled colour source resolved into a single-sampled image: one size, no flip (as OpenGL
// requires).
void resolve_colour_blit(VkCommandBuffer cmd, const BlitJob& job) {
    const auto [sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1] = job.r;
    VkImageResolve r{};

    r.srcSubresource = {job.aspect, 0, 0, 1};
    r.srcOffset = {std::min(sx0, sx1), std::min(sy0, sy1), 0};
    r.dstSubresource = {job.aspect, 0, 0, 1};
    r.dstOffset = {std::min(dx0, dx1), std::min(dy0, dy1), 0};
    r.extent =
        {static_cast<std::uint32_t>(std::abs(sx1 - sx0)),
         static_cast<std::uint32_t>(std::abs(sy1 - sy0)),
         1};
    r.extent.width = std::min<std::uint32_t>(
        r.extent.width, static_cast<std::uint32_t>(job.dst->width - r.dstOffset.x)
    );
    r.extent.height = std::min<std::uint32_t>(
        r.extent.height, static_cast<std::uint32_t>(job.dst->height - r.dstOffset.y)
    );
    record_colour_resolve(cmd, *job.src, *job.dst, r);
}

// A blit that scales or flips, with the job's filter.
void blit_scaled(VkCommandBuffer cmd, const BlitJob& job) {
    VkImageBlit b{};

    // A region that clamps to nothing copies nothing.
    if (!blit_region(*job.src, *job.dst, job.aspect, job.r, b)) {
        return;
    }

    GraphImmediateWork::blit_image(cmd, *job.src, *job.dst, b, job.filter);
    count_copy(
        static_cast<std::uint32_t>(std::abs(b.dstOffsets[1].x - b.dstOffsets[0].x)),
        static_cast<std::uint32_t>(std::abs(b.dstOffsets[1].y - b.dstOffsets[0].y))
    );
}

// Carries out one blit_framebuffer copy: broadcast, resolved in the pass, resolved, copied or
// blitted, as its images allow.
void blit_one(const BlitJob& job) {
    Image* src = job.src;
    Image* dst = job.dst;

    // Nothing to copy without both images, or from an image onto itself.
    if (src == nullptr || dst == nullptr || src == dst) {
        return;
    }

    // Vulkan transfer blits cannot write multisampled images; colour is broadcast by a draw.
    if (dst->samples != VK_SAMPLE_COUNT_1_BIT && src->samples == VK_SAMPLE_COUNT_1_BIT) {
        blit_broadcast(job);
        return;
    }

    // Equal-sample copies cannot scale, flip or change sample count.
    if (unsupported_multisample_copy(job)) {
        refuse(Refusal::Work);  // an unsupported multisample copy
        return;
    }

    // The whole of the open pass's multisampled colour resolved into an image of its size: done
    // by the pass itself as it ends (msaa-pass-resolve), not by a copy that reads every sample
    // back from memory.
    if (job.aspect == VK_IMAGE_ASPECT_COLOR_BIT && resolve_in_pass(*src, *dst, job.r)) {
        return;
    }

    VkCommandBuffer cmd = cmd_for(src, true);

    dst->touched = g->recording;

    // Matching multisample depth targets use the unscaled image-copy path below.
    if (src->samples != dst->samples && src->samples != VK_SAMPLE_COUNT_1_BIT
        && depth_aspects(job.aspect)) {
        resolve_depth_blit(cmd, job);
        return;
    }

    barrier(cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(cmd, *dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    // Depth, stencil or multisampled images of one sample count, unscaled, are copied, not
    // blitted.
    if (unscaled_copy(job)) {
        copy_unscaled(cmd, job);
        return;
    }

    // A multisampled source into a single-sampled image is resolved.
    if (src->samples != VK_SAMPLE_COUNT_1_BIT) {
        resolve_colour_blit(cmd, job);
        return;
    }

    blit_scaled(cmd, job);
}

}  // namespace

void copy_pictures(
    unsigned source,
    unsigned place,
    const std::array<int, 8>& rects,
    VkImageAspectFlags what,
    VkFilter filter
) {
    require_surface_execution();
    const Target from = target_of(source);
    const Target to = target_of(place);

    // The picture copied to the window with nothing else asked: it can wait for the present.
    if (what == VK_IMAGE_ASPECT_COLOR_BIT
        && (hold_present_copy(source, place, rects, filter)
            || hold_bar_copy(source, place, rects, filter))) {
        return;
    }

    // Colour is copied with the filter the game asked for.
    if ((what & VK_IMAGE_ASPECT_COLOR_BIT) != 0) {
        blit_one({from.colour, to.colour, VK_IMAGE_ASPECT_COLOR_BIT, filter, rects, source, place});
    }

    // Depth and stencil only between images of one format, and always with the nearest filter.
    if (depth_aspects(what) && from.depth != nullptr && to.depth != nullptr
        && from.depth->format == to.depth->format) {
        const VkImageAspectFlags aspects = from.depth->aspect & what;

        blit_one({from.depth, to.depth, aspects, VK_FILTER_NEAREST, rects, source, place});
    }
}

void bind_texture_at(std::size_t unit, SamplerKind kind, unsigned name) {
    State& s = g->state;

    check_live(g->textures, name, "texture");

    unsigned* slot = nullptr;

    // The unit's slot for the kind; no renderer samples a cube.
    switch (kind) {
        case SamplerKind::Texture2D:
            slot = &s.unit_2d[unit];
            break;
        case SamplerKind::Buffer:
            slot = &s.unit_buffer[unit];
            break;
        case SamplerKind::Texture2DArray:
            slot = &s.unit_array[unit];
            break;
        case SamplerKind::Cube:
            break;
    }

    // Another texture there; the kept draw may sample it outside its material.
    if (slot != nullptr && *slot != name) {
        *slot = name;
        draw_state_changes.textures += draw_state_changes.sampled_units >> unit & 1u;
    }
}

void bind_storage_at(std::size_t index, unsigned buffer) {
    g->state.storage_bindings[index] = buffer;

    // Its shaders may write it. Only a name that is a buffer.
    if (auto* b = g->buffers.find(buffer)) {
        mark_storage(*b);
    }
}

void make_present_copy() {
    const PendingPresent waiting = std::move(g->present_copy);

    g->present_copy = PendingPresent{};

    // Nothing waits.
    if (!waiting.pending) {
        return;
    }

    Image& dst = *g->default_colour;
    Image& src = *waiting.source;
    VkCommandBuffer cmd = cmd_for(&src, true);

    dst.touched = g->recording;
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    GraphImmediateWork::clear_image(cmd, dst, range, waiting.clear);
    count_command(Command::Copy);
    GraphImmediateWork::blit_image(cmd, src, dst, waiting.region, waiting.filter);
    count_copy(
        static_cast<std::uint32_t>(
            std::abs(waiting.region.dstOffsets[1].x - waiting.region.dstOffsets[0].x)
        ),
        static_cast<std::uint32_t>(
            std::abs(waiting.region.dstOffsets[1].y - waiting.region.dstOffsets[0].y)
        )
    );

    // The bars around it, small copies that are not counted as full-screen ones.
    for (std::uint32_t n = 0; n < waiting.bar_count; ++n) {
        count_command(Command::Copy);
        GraphImmediateWork::blit_image(
            cmd, *waiting.bars, dst, waiting.bar_regions.at(n), VK_FILTER_LINEAR
        );
    }
}

void destroy_buffer(Buffer& b) {
    forget_views(b);
    g->owned_buffer_writable.erase(b.own);
    g->buffer_visibility.erase(b.own);

    // The buffer's own Vulkan buffer is freed once this frame slot's fence has signalled.
    if (b.own != VK_NULL_HANDLE) {
        defer([buffer = b.own, allocation = b.own_allocation] {
            vmaDestroyBuffer(g->allocator, buffer, allocation);
        });
    }

    b.own = VK_NULL_HANDLE;
    b.own_mapped = nullptr;
}

}  // namespace openrac::vk::detail

namespace openrac::vk {

using namespace detail;

ScopedDepthClamp::ScopedDepthClamp() : m_previous(std::exchange(g->state.depth_clamp, true)) {
    ++draw_state_changes.state;
}

ScopedDepthClamp::~ScopedDepthClamp() {
    ++draw_state_changes.state;
    g->state.depth_clamp = m_previous;
}

// ---- The frame's samples ----

bool resolve_dropping_samples(unsigned framebuffer, unsigned resolve_framebuffer) {
    // Only while a deferred pass is open can its end resolve the samples.
    if (g == nullptr || !g->rendering || !g->pass.deferred) {
        return false;
    }

    const Target from = target_of(framebuffer);
    const ImagePtr to = colour_owner(resolve_framebuffer);

    // The pass must be drawing into this framebuffer's colour, and the target must have an image.
    if (from.colour == nullptr || to == nullptr || g->rendering_target.colour != from.colour) {
        return false;
    }

    // The samples are not stored as the pass ends; its resolve writes the only copy kept.
    const VkImageAspectFlags dropped = g->pass.drop_colour;

    g->pass.drop_colour |= VK_IMAGE_ASPECT_COLOR_BIT;

    // The resolve could not be done in the pass, so the samples are stored again.
    if (!resolve_in_pass(
            *from.colour, *to, {0, 0, from.width, from.height, 0, 0, to->width, to->height}
        )) {
        g->pass.drop_colour = dropped;
        return false;
    }

    return true;
}

}  // namespace openrac::vk
