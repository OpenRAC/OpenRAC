// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GL functions renderer/gl/gl.h's table holds (vkgl_internal.h): state, textures, buffers,
// vertex arrays, draws, samplers and framebuffers. Shader/program entry points live in
// gl_program.cpp.
// get_proc (vkgl.h) hands the shared GL table its entries by name.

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
#include <utility>
#include <vector>
#include <volk.h>

#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/draw/multisample_blit_sources.h"
#include "renderer/vulkan/graph/attachment_copy.h"
#include "renderer/vulkan/graph/graph_barriers.h"
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/graph/graph_immediate_work.h"
#include "renderer/vulkan/graph/surface_batch.h"
#include "renderer/vulkan/pipelines/gl_program.h"
#include "renderer/vulkan/vkgl.h"
#include "renderer/vulkan/vkgl_internal.h"
#include "renderer/world/gl_world.h"

namespace openrac::vkgl::detail {

using namespace openrac::gl;

namespace {

// ---- The GL functions ----

#define OPENRAC_VKGL OPENRAC_GLAPI

const GLubyte* OPENRAC_VKGL get_string(GLenum name) {
    static const char vendor[] = "OpenRAC";
    static const char glsl[] = "4.10";

    // The strings the game asks for; any other name is an error, as in GL.
    switch (name) {
        case GL_VENDOR:
            return reinterpret_cast<const GLubyte*>(vendor);
        case GL_RENDERER:
            return reinterpret_cast<const GLubyte*>(g->gl_renderer.c_str());
        case GL_VERSION:
            return reinterpret_cast<const GLubyte*>(g->gl_version.c_str());
        case GL_SHADING_LANGUAGE_VERSION:
            return reinterpret_cast<const GLubyte*>(glsl);
        default:
            fail(kGlInvalidEnum);
            return nullptr;
    }
}

// A null entry is an unsupported extension. Enumeration and the count use the same list.
std::array<const char*, 5> gl_extensions() {
    return {
        g->features.textureCompressionBC ? "GL_ARB_texture_compression_bptc" : nullptr,
        g->features.textureCompressionBC ? "GL_EXT_texture_compression_s3tc" : nullptr,
        g->features.textureCompressionASTC_LDR ? "GL_KHR_texture_compression_astc_ldr" : nullptr,
        g->astc_hdr ? "GL_KHR_texture_compression_astc_hdr" : nullptr,
        g->features.depthClamp ? "GL_EXT_depth_clamp" : nullptr,
    };
}

const GLubyte* OPENRAC_VKGL get_stringi(GLenum, GLuint index) {
    // The index counts only the extensions this device supports.
    for (const char* extension : gl_extensions()) {
        // The device lacks this one, so it takes no index.
        if (extension == nullptr) {
            continue;
        }

        // This is the extension the index names.
        if (index == 0) {
            return reinterpret_cast<const GLubyte*>(extension);
        }

        --index;
    }

    return nullptr;
}

// The most samples both colour and depth attachments allow (GL_MAX_SAMPLES).
GLint max_samples(const VkPhysicalDeviceLimits& l) {
    const VkSampleCountFlags counts =
        l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;

    // From 64 down, the first count the device allows.
    for (GLint c = 64; c > 1; c >>= 1) {
        // The device allows this count.
        if ((counts & static_cast<VkSampleCountFlags>(c)) != 0) {
            return c;
        }
    }

    return 1;
}

// The extensions the context names (GL_NUM_EXTENSIONS), its empty slots left out.
GLint extension_count() {
    const auto extensions = gl_extensions();

    return static_cast<GLint>(extensions.size() - std::ranges::count(extensions, nullptr));
}

void OPENRAC_VKGL get_integerv(GLenum name, GLint* data) {
    const VkPhysicalDeviceLimits& l = g->properties.limits;

    // The limits and state the game queries; names it does not use read 0.
    switch (name) {
        case GL_MAX_TEXTURE_SIZE:
            *data = static_cast<GLint>(l.maxImageDimension2D);
            return;
        case GL_SAMPLES:
            *data = static_cast<GLint>(target_of(g->state.draw_framebuffer).samples);
            return;
        case GL_MAX_SAMPLES:
            *data = max_samples(l);
            return;
        case GL_NUM_EXTENSIONS:
            *data = extension_count();
            return;
        case GL_MAJOR_VERSION:
            *data = 4;
            return;
        case GL_MINOR_VERSION:
            *data = 1;
            return;
        case 0x90DD:
            *data = kUniformBindings;
            return;  // GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS
        case kGlUniformBufferOffsetAlignment:
            *data = static_cast<GLint>(l.minUniformBufferOffsetAlignment);
            return;
        case kGlMaxCombinedTextureUnits:
            *data = kUnits;
            return;
        case kGlMaxTextureBufferSize:
            *data =
                static_cast<GLint>(std::min<std::uint32_t>(l.maxTexelBufferElements, 0x7FFFFFFF));
            return;
        case kGlMaxVertexAttribs:
            *data = kAttributes;
            return;
        case kGlMaxUniformBlockSize:
            *data =
                static_cast<GLint>(std::min<std::uint32_t>(l.maxUniformBufferRange, 0x7FFFFFFF));
            return;
        case kGlFramebufferBinding:
            *data = static_cast<GLint>(g->state.draw_framebuffer);
            return;
        case kGlTextureBindingSlot:
            *data = static_cast<GLint>(g->state.unit_2d[g->state.active_unit]);
            return;
        case kGlViewportQuery:
            std::memcpy(data, g->state.viewport, sizeof g->state.viewport);
            return;
        default:
            *data = 0;
            return;
    }
}

void OPENRAC_VKGL get_floatv(GLenum name, GLfloat* data) {
    // Anisotropy is the one float limit; every other name is read as an integer.
    if (name == GL_MAX_TEXTURE_MAX_ANISOTROPY) {
        *data = g->features.samplerAnisotropy ? g->properties.limits.maxSamplerAnisotropy : 1.0f;
        return;
    }

    GLint v = 0;

    get_integerv(name, &v);
    *data = static_cast<GLfloat>(v);
}

GLenum OPENRAC_VKGL get_error() {
    return std::exchange(g->error, GL_NO_ERROR);
}

void enable_cap(GLenum cap, bool on) {
    State& s = g->state;

    // The capabilities the renderer keeps state for.
    switch (cap) {
        case GL_BLEND:
            s.blend = on;
            break;
        case GL_DEPTH_TEST:
            s.depth_test = on;
            break;
        case GL_CULL_FACE:
            s.cull = on;
            break;
        case GL_SCISSOR_TEST:
            s.scissor_test = on;
            break;
        case wgl::GL_STENCIL_TEST:
            s.stencil_test = on;
            break;
        case GL_PRIMITIVE_RESTART:
            s.primitive_restart = on;
            break;
        case GL_DEPTH_CLAMP:
            s.depth_clamp = on;
            break;
        // Clip distances are always on in Vulkan for a shader that writes them; multisampling is
        // the target's.
        default:
            break;
    }
}

void OPENRAC_VKGL enable(GLenum cap) {
    enable_cap(cap, true);
}

void OPENRAC_VKGL disable(GLenum cap) {
    enable_cap(cap, false);
}

void OPENRAC_VKGL clear_gl(GLbitfield mask) {
    clear(mask);
}

void OPENRAC_VKGL clear_color(GLfloat r, GLfloat gr, GLfloat b, GLfloat a) {
    g->state.clear_colour[0] = r;
    g->state.clear_colour[1] = gr;
    g->state.clear_colour[2] = b;
    g->state.clear_colour[3] = a;
}

void OPENRAC_VKGL clear_depth(GLdouble d) {
    g->state.clear_depth = static_cast<float>(std::clamp(d, 0.0, 1.0));
}

void OPENRAC_VKGL viewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    g->state.viewport[0] = x;
    g->state.viewport[1] = y;
    g->state.viewport[2] = w;
    g->state.viewport[3] = h;
}

void OPENRAC_VKGL scissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    g->state.scissor[0] = x;
    g->state.scissor[1] = y;
    g->state.scissor[2] = w;
    g->state.scissor[3] = h;
}

void OPENRAC_VKGL depth_func(GLenum f) {
    g->state.depth_func = f;
}

void OPENRAC_VKGL depth_mask(GLboolean flag) {
    g->state.depth_mask = flag != GL_FALSE;
}

void OPENRAC_VKGL colour_mask(GLboolean r, GLboolean gr, GLboolean b, GLboolean a) {
    g->state.colour_mask[0] = r != GL_FALSE;
    g->state.colour_mask[1] = gr != GL_FALSE;
    g->state.colour_mask[2] = b != GL_FALSE;
    g->state.colour_mask[3] = a != GL_FALSE;
}

void OPENRAC_VKGL blend_func_separate(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
    State& s = g->state;

    s.blend_src_rgb = sr;
    s.blend_dst_rgb = dr;
    s.blend_src_a = sa;
    s.blend_dst_a = da;
}

void OPENRAC_VKGL blend_equation(GLenum mode) {
    g->state.blend_equation = mode;
}

void OPENRAC_VKGL blend_color(GLfloat r, GLfloat gr, GLfloat b, GLfloat a) {
    g->state.blend_colour[0] = r;
    g->state.blend_colour[1] = gr;
    g->state.blend_colour[2] = b;
    g->state.blend_colour[3] = a;
}

void OPENRAC_VKGL cull_face(GLenum mode) {
    g->state.cull_face = mode;
}

void OPENRAC_VKGL front_face(GLenum mode) {
    g->state.front_face = mode;
}

// Only the depth convention: the origin stays lower left (the backend's own flip).
void OPENRAC_VKGL clip_control(GLenum, GLenum depth) {
    g->state.clip_zero_to_one = depth == GL_ZERO_TO_ONE;
}

void OPENRAC_VKGL polygon_mode(GLenum, GLenum mode) {
    g->state.polygon_mode = mode;
}

void OPENRAC_VKGL pixel_store(GLenum name, GLint value) {
    // The pixel store parameters the renderer reads; others are ignored.
    switch (name) {
        case GL_UNPACK_ALIGNMENT:
            g->state.unpack_alignment = value;
            break;
        case GL_PACK_ALIGNMENT:
            g->state.pack_alignment = value;
            break;
        case kGlUnpackRowLength:
            g->state.unpack_row_length = value;
            break;
        default:
            break;
    }
}

Image* read_image() {
    return target_of(g->state.read_framebuffer).colour;
}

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
// lies from the corner of the rectangle GL asked for.
struct ReadRegion {
    int x0 = 0;      // Its left column in the image.
    int y0 = 0;      // Its bottom row in the image.
    int width = 0;   // Its columns.
    int height = 0;  // Its rows.
    int dx = 0;      // x0 less GL's x.
    int dy = 0;      // y0 less GL's y.
};

// How a read's texels lie in the image and in the caller's memory.
struct ReadLayout {
    bool half = false;          // The image is half float RGBA.
    bool floats = false;        // The caller asked for GL_FLOAT.
    std::size_t texel = 4;      // A texel's bytes in the image.
    std::size_t out_texel = 4;  // A texel's bytes in the caller's memory.
    std::size_t pitch = 0;      // A row's bytes in the caller's memory, aligned as GL packs.
};

// A host-visible buffer a read copies the pixels into.
struct ReadBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;    // The buffer.
    VmaAllocation allocation = nullptr;  // Its memory.
    VmaAllocationInfo got{};             // Where its memory is mapped.
    VkDeviceSize size = 0;               // Its bytes.
};

// Whether glReadPixels can read `image` as `format` and `type`: RGBA from a single-sample frame,
// as bytes, or as floats from a half float frame.
bool readable(const Image* image, GLsizei w, GLsizei h, GLenum format, GLenum type) {
    const bool half = image != nullptr && image->format == VK_FORMAT_R16G16B16A16_SFLOAT;

    return image != nullptr && w > 0 && h > 0 && format == GL_RGBA
           && (type == GL_UNSIGNED_BYTE || (half && type == GL_FLOAT))
           && image->samples == VK_SAMPLE_COUNT_1_BIT;
}

// The part of GL's rectangle (x, y, w, h) that lies inside `image`; empty when none does.
ReadRegion clip_read(const Image& image, std::array<GLint, 4> rect) {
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
// GPU is done and GL's error set, when the graph refuses the read.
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

    // The graph may refuse the read; the buffer is freed once the GPU is done, and GL gets an
    // error.
    try {
        GraphImmediateWork::read_image(cmd, image, {read.buffer, 0, read.size}, copy);
    } catch (const std::runtime_error&) {
        defer([buffer = read.buffer, allocation = read.allocation] {
            vmaDestroyBuffer(g->allocator, buffer, allocation);
        });
        fail(kGlInvalidOperation);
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

        // GL_FLOAT keeps the value; bytes are clamped to 0 to 1 and scaled to 255.
        if (floats) {
            std::memcpy(to + n * 4, &value, 4);
        } else {
            to[n] = static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        }
    }
}

// Writes the read's rows from `src` into `pixels` at the place GL's rectangle and pack alignment
// put them. Rows come as GL gives them, from the bottom: the same rows (vkgl.h, "Rows").
void write_read_rows(
    const ReadRegion& region, const ReadLayout& layout, const std::uint8_t* src, void* pixels
) {
    auto* dst = static_cast<std::uint8_t*>(pixels);
    const auto columns = static_cast<std::size_t>(region.width);

    // Copy each row into `pixels` at the place GL's rectangle and pack alignment put it.
    for (int row = 0; row < region.height; ++row) {
        std::uint8_t* to = dst + layout.pitch * static_cast<std::size_t>(row + region.dy)
                           + static_cast<std::size_t>(region.dx) * layout.out_texel;
        const std::uint8_t* from = src + static_cast<std::size_t>(row) * columns * layout.texel;

        // An 8-bit frame's rows are already in the layout GL asks for.
        if (!layout.half) {
            std::memcpy(to, from, columns * 4);
            continue;
        }

        convert_half_row(from, to, columns * 4, layout.floats);
    }
}

void OPENRAC_VKGL
// NOLINTNEXTLINE(readability-function-size): glReadPixels, GL's own parameter list
read_pixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* pixels) {
    Image* image = read_image();

    // Only RGBA from a single-sample frame, as bytes, or as floats from a half float frame.
    if (!readable(image, w, h, format, type)) {
        fail(kGlInvalidEnum);
        return;
    }

    const ReadRegion region = clip_read(*image, {x, y, w, h});

    // Nothing of the rectangle lies inside the image.
    if (region.width <= 0 || region.height <= 0) {
        return;
    }

    // A float frame (an HDR one) is read as bytes, clamped as an 8-bit one's would be, or as
    // floats (GL_FLOAT).
    ReadLayout layout;

    layout.half = image->format == VK_FORMAT_R16G16B16A16_SFLOAT;
    layout.floats = type == GL_FLOAT;
    layout.texel = layout.half ? 8 : 4;
    layout.out_texel = layout.floats ? 16 : 4;
    const auto align = static_cast<std::size_t>(std::max(g->state.pack_alignment, 1));

    layout.pitch = (static_cast<std::size_t>(w) * layout.out_texel + align - 1) / align * align;
    ReadBuffer read;

    // Without the read-back buffer there is nowhere to copy the pixels to.
    if (!make_read_buffer(
            static_cast<VkDeviceSize>(region.width) * static_cast<VkDeviceSize>(region.height)
                * layout.texel,
            read
        )) {
        return;
    }

    // A read the graph refused has already set GL's error and freed the buffer.
    if (!copy_into_read_buffer(*image, region, read)) {
        return;
    }

    write_read_rows(region, layout, static_cast<const std::uint8_t*>(read.got.pMappedData), pixels);
    vmaDestroyBuffer(g->allocator, read.buffer, read.allocation);
}

Texture* bound_texture(GLenum target) {
    const State& s = g->state;
    const std::size_t unit = s.active_unit;

    // The texture bound to the active unit for this target.
    switch (target) {
        case GL_TEXTURE_2D:
            return g->textures.find(s.unit_2d[unit]);
        case wgl::GL_TEXTURE_BUFFER:
            return g->textures.find(s.unit_buffer[unit]);
        case wgl::GL_TEXTURE_2D_ARRAY:
            return g->textures.find(s.unit_array[unit]);
        default:
            return nullptr;
    }
}

// NOLINTNEXTLINE(readability-function-size): glCopyTexSubImage2D, GL's own parameter list
void OPENRAC_VKGL copy_tex_sub_image(
    GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h
) {
    const Texture* t = bound_texture(target);
    Image* from = read_image();

    // Nothing to copy without both images, an empty rectangle, or from a multisampled frame.
    if (t == nullptr || !t->image || from == nullptr || w <= 0 || h <= 0
        || from->samples != VK_SAMPLE_COUNT_1_BIT) {
        return;
    }

    Image& to = *t->image;
    // Clipped to both images, as GL leaves what lies outside the source undefined.
    const int sx = std::max(x, 0);
    const int sy = std::max(y, 0);
    const int dx = xoff + (sx - x);
    const int dy = yoff + (sy - y);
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

void OPENRAC_VKGL finish() {
    flush_and_wait();
}

void OPENRAC_VKGL gen_textures(GLsizei n, GLuint* names) {
    // Each name is a new, empty texture.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->textures.add();
    }
}

void OPENRAC_VKGL delete_textures(GLsizei n, const GLuint* names) {
    // Delete each named texture and unbind it from every unit.
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->textures.objects.find(names[i]);

        // A name that is no texture is skipped, as in GL.
        if (it == g->textures.objects.end()) {
            continue;
        }

        retire(std::move(it->second.image));
        g->textures.erase(names[i]);

        // Unbind the name from the units' 2D slots.
        for (GLuint& b : g->state.unit_2d) {
            b = b == names[i] ? 0 : b;
        }

        // And from the units' buffer texture slots.
        for (GLuint& b : g->state.unit_buffer) {
            b = b == names[i] ? 0 : b;
        }
    }
}

void OPENRAC_VKGL bind_texture(GLenum target, GLuint name) {
    State& s = g->state;
    const std::size_t unit = s.active_unit;

    // A texture takes the target it is first bound to.
    if (Texture* t = g->textures.find(name); t != nullptr && t->target == 0) {
        t->target = target;
    }

    // Record the name in the active unit's slot for the target.
    switch (target) {
        case GL_TEXTURE_2D:
            s.unit_2d[unit] = name;
            break;
        case wgl::GL_TEXTURE_BUFFER:
            s.unit_buffer[unit] = name;
            break;
        case wgl::GL_TEXTURE_2D_ARRAY:
            s.unit_array[unit] = name;
            break;
        default:
            break;
    }
}

void OPENRAC_VKGL active_texture(GLenum unit) {
    g->state.active_unit = std::min<GLuint>(unit - GL_TEXTURE0, kUnits - 1);
}

// Copies `staged` into `rect` (x, y, width, height) of level `level` of `image` and leaves the
// image ready to sample.
void upload_level(Image& image, const Slice& staged, int level, std::array<int, 4> rect) {
    const auto [x, y, w, h] = rect;
    VkCommandBuffer cmd = cmd_for(&image);

    copy_to_image(cmd, image, staged, level, x, y, w, h);
    barrier(cmd, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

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

// Level 0 of glTexImage2D: sets the texture's size and format. Its contents are replaced where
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

// NOLINTNEXTLINE(readability-function-size): glTexImage2D, GL's own parameter list
void OPENRAC_VKGL tex_image_2d(
    GLenum target,
    GLint level,
    GLint internal,
    GLsizei w,
    GLsizei h,
    GLint,
    GLenum format,
    GLenum type,
    const void* pixels
) {
    Texture* t = bound_texture(target);

    // No texture is bound, or the size or level is impossible; GL leaves this as it is.
    if (t == nullptr || w <= 0 || h <= 0 || level < 0) {
        return;
    }

    // Shifting an int by its width is undefined, even when the requested mip does not exist.
    if (level >= std::numeric_limits<unsigned>::digits || !image_extent_valid(w, h)) {
        fail(kGlInvalidValue);
        return;
    }

    const Format f = format_of(static_cast<GLenum>(internal));

    // The internal format is one this renderer has no Vulkan format for.
    if (f.vk == VK_FORMAT_UNDEFINED) {
        fail(kGlInvalidEnum);
        return;
    }

    prepare_frame();

    // Level 0 sets the texture's size and format; a later level must fit the chain level 0 began.
    if (level == 0) {
        set_level_zero(*t, f, w, h);
        t->internal = static_cast<GLenum>(internal);
    } else if (!fits_chain(*t, level, w, h) || !grow_chain(*t, level)) {
        // A level that does not belong to the first one's chain, or a chain the device could not
        // make.
        return;
    }

    // A call with no pixels only sizes the texture.
    if (!t->image || pixels == nullptr) {
        return;
    }

    const Slice staged = stage_pixels(f, w, h, format, type, pixels);

    // Nothing was staged, so there is nothing to copy.
    if (staged.data == nullptr) {
        return;
    }

    upload_level(*t->image, staged, level, {0, 0, w, h});
}

// Validates block dimensions before allocating staging memory or copying compressed bytes.
std::size_t compressed_bytes(GLenum format, int width, int height) {
    const int side = format == GL_COMPRESSED_RGBA_ASTC_8x8_KHR ? 8 : 4;
    // BC1 (DXT1) packs a 4x4 block in 8 bytes; every other block format here in 16.
    const std::size_t block = format == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT ? 8 : 16;

    return std::size_t((width + side - 1) / side) * ((height + side - 1) / side) * block;
}

// The block formats compressed_tex_image_2d takes: probe atlases and texture pack pictures.
bool takes_compressed(GLenum internal) {
    // The internal formats that are block compressed.
    switch (internal) {
        case GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT:
        case GL_COMPRESSED_RGBA_ASTC_8x8_KHR:
        case GL_COMPRESSED_RGBA_ASTC_4x4_KHR:
        case GL_COMPRESSED_RGBA_BPTC_UNORM:
        case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
        case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
        case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
            return true;
        // Any other format is not a block format this renderer reads.
        default:
            return false;
    }
}

// Allocates compressed colour textures: probe atlases (one level) and texture pack pictures
// (level 0 first, then each smaller level of its chain, as GL takes them).
// NOLINTNEXTLINE(readability-function-size): glCompressedTexImage2D, GL's own parameter list
void OPENRAC_VKGL compressed_tex_image_2d(
    GLenum target,
    GLint level,
    GLenum internal,
    GLsizei width,
    GLsizei height,
    GLint border,
    GLsizei size,
    const void* pixels
) {
    Texture* texture = bound_texture(target);
    const Format format = format_of(internal);

    // Bounds also make the compressed block-count arithmetic safe.
    if (!image_extent_valid(width, height)) {
        fail(kGlInvalidValue);
        return;
    }

    // The texture, level, border, format and byte count must all describe one valid compressed
    // image.
    if (!texture || level < 0 || level >= std::numeric_limits<unsigned>::digits || border != 0
        || width <= 0 || height <= 0 || !takes_compressed(internal)
        || format.vk == VK_FORMAT_UNDEFINED || size < 0
        || static_cast<std::size_t>(size) != compressed_bytes(internal, width, height)) {
        fail(kGlInvalidEnum);
        return;
    }

    prepare_frame();

    // Level 0 makes a new image; a later level is copied into the chain level 0 began.
    if (level == 0) {
        retire(std::move(texture->image));
        texture->image = make_image(format, width, height, 1, VK_SAMPLE_COUNT_1_BIT);
        texture->internal = internal;
    } else if (texture->internal != internal || !fits_chain(*texture, level, width, height)) {
        // A smaller level belongs to the chain of the level 0 given before, in its format.
        fail(kGlInvalidOperation);
        return;
    } else if (!grow_chain(*texture, level)) {
        // The device could not make the chain.
        return;
    }

    // A call with no pixels only allocates the texture.
    if (!texture->image || !pixels) {
        return;
    }

    const auto staged = stage_compressed_pixels(pixels, static_cast<VkDeviceSize>(size));

    // Nothing was staged, so there is nothing to copy.
    if (!staged.data) {
        return;
    }

    upload_level(*texture->image, staged, level, {0, 0, width, height});
    g->submission.texture_upload_bytes += static_cast<std::uint64_t>(size);
}

// Copies whole compressed block rows directly from the baked file into the resident atlas.
// NOLINTNEXTLINE(readability-function-size): glCompressedTexSubImage2D, GL's own parameter list
void OPENRAC_VKGL compressed_tex_sub_image_2d(
    GLenum target,
    GLint level,
    GLint x,
    GLint y,
    GLsizei width,
    GLsizei height,
    GLenum internal,
    GLsizei size,
    const void* pixels
) {
    const Texture* texture = bound_texture(target);
    const int side = internal == GL_COMPRESSED_RGBA_ASTC_8x8_KHR ? 8 : 4;

    // Only level 0 of a BPTC or ASTC atlas, at whole blocks inside the image, with the exact byte
    // count.
    if (!texture || !texture->image || !pixels || level != 0 || internal != texture->internal
        || (internal != GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT
            && internal != GL_COMPRESSED_RGBA_ASTC_8x8_KHR
            && internal != GL_COMPRESSED_RGBA_ASTC_4x4_KHR)
        || x < 0 || y < 0 || width <= 0 || height <= 0 || size < 0 || x % side || y % side
        || x > texture->image->width || width > texture->image->width - x
        || y > texture->image->height || height > texture->image->height - y
        || (width % side && x + width != texture->image->width)
        || (height % side && y + height != texture->image->height)
        || static_cast<std::size_t>(size) != compressed_bytes(internal, width, height)) {
        fail(kGlInvalidEnum);
        return;
    }

    const auto staged = stage_compressed_pixels(pixels, static_cast<VkDeviceSize>(size));

    // Nothing was staged, so there is nothing to copy.
    if (!staged.data) {
        return;
    }

    upload_level(*texture->image, staged, 0, {x, y, width, height});
    g->submission.texture_upload_bytes += static_cast<std::uint64_t>(size);
}

// NOLINTNEXTLINE(readability-function-size): glTexSubImage2D, GL's own parameter list
void OPENRAC_VKGL tex_sub_image_2d(
    GLenum target,
    GLint level,
    GLint x,
    GLint y,
    GLsizei w,
    GLsizei h,
    GLenum format,
    GLenum type,
    const void* pixels
) {
    const Texture* t = bound_texture(target);

    // The texture must hold an image with this level, and there must be pixels to copy.
    if (t == nullptr || !t->image || pixels == nullptr || w <= 0 || h <= 0
        || level >= t->image->levels) {
        return;
    }

    Image& image = *t->image;
    const Format f{image.format, image.aspect, format_of(t->internal).bytes};

    // The rectangle must lie inside the level.
    if (x < 0 || y < 0 || x + w > std::max(image.width >> level, 1)
        || y + h > std::max(image.height >> level, 1)) {
        return;
    }

    const Slice staged = stage_pixels(f, w, h, format, type, pixels);

    // Nothing was staged, so there is nothing to copy.
    if (staged.data == nullptr) {
        return;
    }

    upload_level(image, staged, level, {x, y, w, h});
}

void set_param(SamplerParams& p, int* base, int* max, GLenum name, float value) {
    const GLenum e = static_cast<GLenum>(value);

    // Store the sampler parameter GL names; a parameter the renderer does not use is dropped.
    switch (name) {
        case GL_TEXTURE_MIN_FILTER:
            p.min = e;
            break;
        case GL_TEXTURE_MAG_FILTER:
            p.mag = e;
            break;
        case GL_TEXTURE_WRAP_S:
            p.wrap_s = e;
            break;
        case GL_TEXTURE_WRAP_T:
            p.wrap_t = e;
            break;
        case GL_TEXTURE_MAX_ANISOTROPY:
            p.anisotropy = value;
            break;
        case wgl::GL_TEXTURE_BASE_LEVEL:
            // Sampler objects have no level range, so they pass no place for it.
            if (base != nullptr) {
                *base = static_cast<int>(value);
            }

            break;
        case GL_TEXTURE_MAX_LEVEL:
            // Sampler objects have no level range, so they pass no place for it.
            if (max != nullptr) {
                *max = static_cast<int>(value);
            }

            break;
        default:
            break;
    }
}

void OPENRAC_VKGL tex_parameter_i(GLenum target, GLenum name, GLint value) {
    // With no texture bound the call does nothing.
    if (Texture* t = bound_texture(target)) {
        set_param(t->params, &t->base_level, &t->max_level, name, static_cast<float>(value));
    }
}

void OPENRAC_VKGL tex_parameter_f(GLenum target, GLenum name, GLfloat value) {
    // With no texture bound the call does nothing.
    if (Texture* t = bound_texture(target)) {
        set_param(t->params, &t->base_level, &t->max_level, name, value);
    }
}

void OPENRAC_VKGL generate_mipmap(GLenum target) {
    Texture* t = bound_texture(target);

    // No texture bound, or it holds no image yet.
    if (t == nullptr || !t->image) {
        return;
    }

    t->image = with_chain(t->image);

    // The device made the chain; fill its levels from level 0.
    if (t->image->levels > 1) {
        generate_mipmaps(*t->image);
    }
}

void OPENRAC_VKGL gen_buffers(GLsizei n, GLuint* names) {
    // Each name is a new, empty buffer.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->buffers.add();
    }
}

void OPENRAC_VKGL delete_buffers(GLsizei n, const GLuint* names) {
    // Delete each named buffer; a name that is no buffer is skipped.
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->buffers.objects.find(names[i]);

        // The name is a buffer: drop its mirror from the count and free it.
        if (it != g->buffers.objects.end()) {
            g->submission.cpu_mirror_bytes -= it->second.data.size();
            destroy_buffer(it->second);
            g->buffers.erase(names[i]);
        }
    }
}

GLuint* buffer_binding(GLenum target) {
    State& s = g->state;

    // The binding point each target writes to; the element buffer is the vertex array's.
    switch (target) {
        case GL_ARRAY_BUFFER:
            return &s.array_buffer;
        case GL_ELEMENT_ARRAY_BUFFER:
            return &vertex_array().elements;
        case wgl::GL_UNIFORM_BUFFER:
            return &s.uniform_buffer;
        case wgl::GL_TEXTURE_BUFFER:
            return &s.texture_buffer;
        case GL_SHADER_STORAGE_BUFFER:
            return &s.storage_buffer;
        default:
            return nullptr;
    }
}

void mark_storage(Buffer& buffer) {
    buffer.storage = true;

    // A buffer the renderer owns is noted as one shaders may write.
    if (const auto owned = g->owned_buffer_writable.find(buffer.own);
        owned != g->owned_buffer_writable.end()) {
        owned->second = true;
    }
}

void OPENRAC_VKGL bind_buffer(GLenum target, GLuint name) {
    // A buffer bound for storage is marked, so it is made writable by shaders.
    if (target == GL_SHADER_STORAGE_BUFFER) {
        // Only a name that is a buffer.
        if (auto* b = g->buffers.find(name)) {
            mark_storage(*b);
        }
    }

    // A target with no binding point is ignored.
    if (GLuint* b = buffer_binding(target)) {
        *b = name;
    }
}

void changed(Buffer& b) {
    ++b.version;
    b.changed_frame = g->frame_count;
}

// True for GL's static usages (GL_STATIC_DRAW, _READ, _COPY): filled once, drawn many times.
bool is_static_usage(GLenum usage) {
    return usage == GL_STATIC_DRAW || usage == kGlStaticRead || usage == kGlStaticCopy;
}

void OPENRAC_VKGL buffer_data(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    const GLuint* binding = buffer_binding(target);
    Buffer* b = binding != nullptr ? g->buffers.find(*binding) : nullptr;

    // No buffer bound, or a negative size.
    if (b == nullptr || size < 0) {
        return;
    }

    g->submission.cpu_mirror_bytes -= b->data.size();
    const bool direct =
        data != nullptr && size > 0
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VkBufferDirectFill);

    // With direct fill, the CPU mirror is filled from the bytes at once; else zeroed, then copied.
    if (direct) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);

        b->data.assign(bytes, bytes + size);
    } else {
        b->data.assign(static_cast<std::size_t>(size), 0);
        g->submission.buffer_zero_fill_bytes += static_cast<std::uint64_t>(size);
    }

    g->submission.cpu_mirror_bytes += b->data.size();
    b->size = b->data.size();
    b->static_hint = is_static_usage(usage);
    b->rewritten = false;
    b->mirror_freed = false;
    b->staged = nullptr;

    // Copy the bytes into the zeroed mirror.
    if (!direct && data != nullptr && size > 0) {
        std::memcpy(b->data.data(), data, static_cast<std::size_t>(size));
    }

    changed(*b);
}

void OPENRAC_VKGL
buffer_sub_data(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    const GLuint* binding = buffer_binding(target);
    Buffer* b = binding != nullptr ? g->buffers.find(*binding) : nullptr;

    // An empty update needs no source bytes and preserves the buffer.
    if (size == 0) {
        return;
    }

    // Subtraction checks the range without overflowing offset + size on malformed input.
    if (b == nullptr || offset < 0 || size <= 0 || data == nullptr
        || static_cast<std::size_t>(offset) > b->size
        || static_cast<std::size_t>(size) > b->size - static_cast<std::size_t>(offset)) {
        fail(kGlInvalidValue);
        return;
    }

    // A whole replacement with direct fill takes the new bytes without reading the old ones.
    if (offset == 0 && static_cast<std::size_t>(size) == b->size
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
        std::memcpy(b->data.data() + offset, data, static_cast<std::size_t>(size));
    }

    b->rewritten = true;
    changed(*b);
}

void OPENRAC_VKGL gen_vertex_arrays(GLsizei n, GLuint* names) {
    // Each name is a new vertex array.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->vertex_arrays.add();
    }
}

void OPENRAC_VKGL delete_vertex_arrays(GLsizei n, const GLuint* names) {
    // Delete each named vertex array.
    for (GLsizei i = 0; i < n; ++i) {
        g->vertex_arrays.erase(names[i]);

        // A deleted vertex array that is bound leaves the default one bound.
        if (g->state.vertex_array == names[i]) {
            g->state.vertex_array = 0;
        }
    }
}

void OPENRAC_VKGL bind_vertex_array(GLuint name) {
    g->state.vertex_array = name;
}

void OPENRAC_VKGL enable_vertex_attrib_array(GLuint index) {
    // An index past the attribute count is ignored.
    if (index < kAttributes) {
        vertex_array().attributes[index].enabled = true;
    }
}

// NOLINTNEXTLINE(readability-function-size): glVertexAttribPointer, GL's own parameter list
void OPENRAC_VKGL vertex_attrib_pointer(
    GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer
) {
    // An index past the attribute count is ignored.
    if (index >= kAttributes) {
        return;
    }

    Attribute& a = vertex_array().attributes[index];

    a.size = size;
    a.type = type;
    a.normalized = normalized != GL_FALSE;
    a.integer = false;
    a.format = vertex_format(a.type, a.size, a.normalized, a.integer);
    a.stride = stride;
    a.offset = reinterpret_cast<std::uintptr_t>(pointer);
    a.buffer = g->state.array_buffer;
}

void OPENRAC_VKGL vertex_attrib_i_pointer(
    GLuint index, GLint size, GLenum type, GLsizei stride, const void* pointer
) {
    vertex_attrib_pointer(index, size, type, GL_FALSE, stride, pointer);

    // The same as vertex_attrib_pointer, then marked as integer.
    if (index < kAttributes) {
        Attribute& a = vertex_array().attributes[index];

        a.integer = true;
        a.format = vertex_format(a.type, a.size, a.normalized, a.integer);
    }
}

void OPENRAC_VKGL vertex_attrib_divisor(GLuint index, GLuint divisor) {
    // An index past the attribute count is ignored.
    if (index < kAttributes) {
        vertex_array().attributes[index].divisor = divisor;
    }
}

void OPENRAC_VKGL draw_arrays(GLenum mode, GLint first, GLsizei count) {
    draw(mode, count, 1, false, 0, 0, first);
}

void OPENRAC_VKGL
draw_arrays_instanced(GLenum mode, GLint first, GLsizei count, GLsizei instances) {
    draw(mode, count, instances, false, 0, 0, first);
}

void OPENRAC_VKGL draw_elements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    draw(mode, count, 1, true, type, reinterpret_cast<std::uintptr_t>(indices), 0);
}

void OPENRAC_VKGL draw_elements_instanced(
    GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instances
) {
    draw(mode, count, instances, true, type, reinterpret_cast<std::uintptr_t>(indices), 0);
}

void OPENRAC_VKGL bind_buffer_base(GLenum target, GLuint index, GLuint buffer) {
    // A storage binding point also marks its buffer as one shaders may write.
    if (target == GL_SHADER_STORAGE_BUFFER && index < kUniformBindings) {
        g->state.storage_bindings[index] = buffer;

        // Only a name that is a buffer.
        if (auto* b = g->buffers.find(buffer)) {
            mark_storage(*b);
        }
    }

    // A uniform binding point keeps its buffer's CPU mirror.
    if (target == wgl::GL_UNIFORM_BUFFER && index < kUniformBindings) {
        g->state.uniform_bindings[index] = buffer;

        // A uniform block's bytes are read on the CPU when it is shorter than the block.
        if (Buffer* b = g->buffers.find(buffer)) {
            buffer_bytes(*b);
            b->keep_mirror = true;
        }
    }

    // The generic binding point of the target, when it has one.
    if (GLuint* b = buffer_binding(target)) {
        *b = buffer;
    }
}

void OPENRAC_VKGL tex_buffer(GLenum target, GLenum format, GLuint buffer) {
    // With no texture bound the call does nothing.
    if (Texture* t = bound_texture(target)) {
        t->buffer = buffer;
        t->buffer_format = format;
    }
}

void OPENRAC_VKGL
// NOLINTNEXTLINE(readability-function-size): glTexImage3D, GL's own parameter list
tex_image_3d(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*) {
    fail(kGlInvalidEnum);  // no renderer draws with a texture array yet
}

void OPENRAC_VKGL gen_samplers(GLsizei n, GLuint* names) {
    // Each name is a new sampler object.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->samplers.add();
    }
}

void OPENRAC_VKGL delete_samplers(GLsizei n, const GLuint* names) {
    // Delete each named sampler object.
    for (GLsizei i = 0; i < n; ++i) {
        g->samplers.erase(names[i]);
    }
}

void OPENRAC_VKGL bind_sampler(GLuint unit, GLuint sampler) {
    // A unit past the unit count is ignored.
    if (unit < kUnits) {
        g->state.unit_sampler[unit] = sampler;
    }
}

void OPENRAC_VKGL sampler_parameter_i(GLuint sampler, GLenum name, GLint value) {
    // A name that is no sampler object is ignored.
    if (SamplerParams* p = g->samplers.find(sampler)) {
        set_param(*p, nullptr, nullptr, name, static_cast<float>(value));
    }
}

void OPENRAC_VKGL stencil_func(GLenum func, GLint ref, GLuint mask) {
    g->state.stencil_func = func;
    g->state.stencil_ref = ref;
    g->state.stencil_value_mask = mask;
}

void OPENRAC_VKGL stencil_op_separate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass) {
    const StencilFace f{sfail, dpfail, dppass};

    // GL_FRONT_AND_BACK sets both faces.
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK) {
        g->state.stencil_front = f;
    }

    // GL_FRONT_AND_BACK sets both faces.
    if (face == GL_BACK || face == GL_FRONT_AND_BACK) {
        g->state.stencil_back = f;
    }
}

void OPENRAC_VKGL stencil_mask(GLuint mask) {
    g->state.stencil_write_mask = mask;
}

void OPENRAC_VKGL clear_stencil(GLint s) {
    g->state.clear_stencil = s;
}

// ---- Framebuffers ----

void OPENRAC_VKGL gen_framebuffers(GLsizei n, GLuint* names) {
    // Each name is a new framebuffer object.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->framebuffers.add();
    }
}

void OPENRAC_VKGL delete_framebuffers(GLsizei n, const GLuint* names) {
    // Delete each named framebuffer, leaving the default one bound where it was bound.
    for (GLsizei i = 0; i < n; ++i) {
        g->framebuffers.erase(names[i]);

        // The draw framebuffer was the deleted one.
        if (g->state.draw_framebuffer == names[i]) {
            g->state.draw_framebuffer = 0;
        }

        // The read framebuffer was the deleted one.
        if (g->state.read_framebuffer == names[i]) {
            g->state.read_framebuffer = 0;
        }
    }
}

void OPENRAC_VKGL bind_framebuffer(GLenum target, GLuint name) {
    // GL_FRAMEBUFFER binds both the draw and the read framebuffer.
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        g->state.draw_framebuffer = name;
    }

    // GL_FRAMEBUFFER binds both the draw and the read framebuffer.
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) {
        g->state.read_framebuffer = name;
    }
}

Framebuffer* bound_framebuffer(GLenum target) {
    return g->framebuffers.find(
        target == GL_READ_FRAMEBUFFER ? g->state.read_framebuffer : g->state.draw_framebuffer
    );
}

void OPENRAC_VKGL
framebuffer_texture_2d(GLenum target, GLenum attachment, GLenum, GLuint texture, GLint) {
    Framebuffer* fb = bound_framebuffer(target);

    // The default framebuffer's attachments cannot be changed.
    if (fb == nullptr) {
        return;
    }

    // A texture replaces any renderbuffer on the same attachment; depth and depth-stencil share
    // one.
    if (attachment == GL_COLOR_ATTACHMENT0) {
        fb->colour_texture = texture;
        fb->colour_renderbuffer = 0;
    } else if (attachment == GL_DEPTH_ATTACHMENT || attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
        fb->depth_texture = texture;
        fb->depth_renderbuffer = 0;
    }
}

void OPENRAC_VKGL
framebuffer_renderbuffer(GLenum target, GLenum attachment, GLenum, GLuint renderbuffer) {
    Framebuffer* fb = bound_framebuffer(target);

    // The default framebuffer's attachments cannot be changed.
    if (fb == nullptr) {
        return;
    }

    // A renderbuffer replaces any texture on the same attachment; depth and depth-stencil share
    // one.
    if (attachment == GL_COLOR_ATTACHMENT0) {
        fb->colour_renderbuffer = renderbuffer;
        fb->colour_texture = 0;
    } else if (attachment == GL_DEPTH_ATTACHMENT || attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
        fb->depth_renderbuffer = renderbuffer;
        fb->depth_texture = 0;
    }
}

GLenum OPENRAC_VKGL check_framebuffer_status(GLenum target) {
    constexpr GLenum kIncompleteAttachment = 0x8CD6;
    constexpr GLenum kMissingAttachment = 0x8CD7;
    constexpr GLenum kIncompleteMultisample = 0x8D56;

    const Target t = target_of(
        target == GL_READ_FRAMEBUFFER ? g->state.read_framebuffer : g->state.draw_framebuffer
    );
    const auto* framebuffer = bound_framebuffer(target);

    // An allocated depth attachment must not conceal a failed colour allocation, or vice versa.
    if (framebuffer
        && (((framebuffer->colour_texture || framebuffer->colour_renderbuffer) && !t.colour)
            || ((framebuffer->depth_texture || framebuffer->depth_renderbuffer) && !t.depth))) {
        return kIncompleteAttachment;
    }

    // Vulkan requires all attachments in this renderer's pass to use the same sample count.
    if (t.colour && t.depth && t.colour->samples != t.depth->samples) {
        return kIncompleteMultisample;
    }

    return t.colour != nullptr || t.depth != nullptr ? GL_FRAMEBUFFER_COMPLETE : kMissingAttachment;
}

void OPENRAC_VKGL gen_renderbuffers(GLsizei n, GLuint* names) {
    // Each name is a new renderbuffer.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->renderbuffers.add();
    }
}

void OPENRAC_VKGL delete_renderbuffers(GLsizei n, const GLuint* names) {
    // Delete each named renderbuffer; a name that is no renderbuffer is skipped.
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->renderbuffers.objects.find(names[i]);

        // The name is a renderbuffer: its image is freed once the GPU is done with it.
        if (it != g->renderbuffers.objects.end()) {
            retire(std::move(it->second.image));
            g->renderbuffers.erase(names[i]);
        }
    }
}

void OPENRAC_VKGL bind_renderbuffer(GLenum, GLuint name) {
    g->state.renderbuffer = name;
}

void OPENRAC_VKGL
renderbuffer_storage_multisample(GLenum, GLsizei samples, GLenum format, GLsizei w, GLsizei h) {
    Renderbuffer* r = g->renderbuffers.find(g->state.renderbuffer);
    const Format f = format_of(format);

    // No renderbuffer bound, or a format the renderer has no Vulkan format for.
    if (r == nullptr || f.vk == VK_FORMAT_UNDEFINED) {
        return;
    }

    VkSampleCountFlagBits count = VK_SAMPLE_COUNT_1_BIT;

    // The largest power of two up to 64 that is not more than the samples asked for.
    for (int c = 64; c > 1; c >>= 1) {
        // The first count from the top that fits is taken.
        if (samples >= c) {
            count = static_cast<VkSampleCountFlagBits>(c);
            break;
        }
    }

    retire(std::move(r->image));
    r->image = make_image(f, w, h, 1, count);
}

void OPENRAC_VKGL renderbuffer_storage(GLenum target, GLenum format, GLsizei w, GLsizei h) {
    renderbuffer_storage_multisample(target, 0, format, w, h);
}

// GL's names of the default framebuffer's buffers in glInvalidateFramebuffer (OpenGL ES 3.0).
constexpr GLenum kGlColour = 0x1800;   // GL_COLOR
constexpr GLenum kGlDepth = 0x1801;    // GL_DEPTH
constexpr GLenum kGlStencil = 0x1802;  // GL_STENCIL

void OPENRAC_VKGL invalidate_framebuffer(GLenum target, GLsizei count, const GLenum* attachments) {
    // No list, nothing to invalidate.
    if (attachments == nullptr) {
        return;
    }

    const GLuint name =
        target == GL_READ_FRAMEBUFFER ? g->state.read_framebuffer : g->state.draw_framebuffer;
    bool colour = false;
    VkImageAspectFlags depth = 0;

    // Each buffer named, in the default framebuffer's names or a framebuffer object's.
    for (GLsizei n = 0; n < count; ++n) {
        const GLenum attachment = attachments[n];

        // Colour 0 is the only colour attachment the backend draws into.
        if (attachment == (name == 0 ? kGlColour : GL_COLOR_ATTACHMENT0)) {
            colour = true;
        }

        // Depth, stencil, or both at once (a framebuffer object's name for the pair).
        if (attachment == (name == 0 ? kGlDepth : GL_DEPTH_ATTACHMENT)
            || (name != 0 && attachment == GL_DEPTH_STENCIL_ATTACHMENT)) {
            depth |= VK_IMAGE_ASPECT_DEPTH_BIT;
        }

        // The stencil aspect, alone or with depth.
        if (attachment == (name == 0 ? kGlStencil : GL_STENCIL_ATTACHMENT)
            || (name != 0 && attachment == GL_DEPTH_STENCIL_ATTACHMENT)) {
            depth |= VK_IMAGE_ASPECT_STENCIL_BIT;
        }
    }

    discard_attachments(target_of(name), colour, depth);
}

// The rectangles of glBlitFramebuffer's `r` (source x0, y0, x1, y1, then the destination's) as a
// Vulkan blit of `aspect` from `src` into `dst`, each clamped to its image. False when either is
// empty, and nothing is to be copied.
bool blit_region(
    const Image& src,
    const Image& dst,
    VkImageAspectFlags aspect,
    const std::array<GLint, 8>& r,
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
ImagePtr colour_owner(GLuint name) {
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

// Adds a linear colour copy into the default framebuffer to the one that waits (the bars around the
// picture, PendingPresent::bars). False, with nothing changed, when it cannot wait: another
// picture's, one too many, or no copy waits.
bool hold_bar_copy(const std::array<GLint, 8>& r, GLenum filter) {
    PendingPresent& waiting = g->present_copy;
    const ImagePtr source = colour_owner(g->state.read_framebuffer);

    // Only single-sampled, from the one picture the bars share, which is not the frame's.
    if (!waiting.pending || !source || source->samples != VK_SAMPLE_COUNT_1_BIT
        || g->state.draw_framebuffer != 0 || filter != GL_LINEAR || source == waiting.source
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

// Holds back glBlitFramebuffer's colour copy of a picture into the default framebuffer when the
// pass before it only cleared that framebuffer (present-single-copy): the copy then waits for
// present_to_screen (PendingPresent). False, with nothing changed, when it cannot wait.
bool hold_present_copy(const std::array<GLint, 8>& r, GLenum filter) {
    const ImagePtr source = colour_owner(g->state.read_framebuffer);
    const Image* dst = g->default_colour.get();
    VkImageBlit region{};

    // A single-sampled picture into the default framebuffer, as the frontend's present() copies.
    if (!renderer::render_opt::enabled(renderer::render_opt::Opt::PresentSingleCopy)
        || g->present_copy.pending || !source || source->samples != VK_SAMPLE_COUNT_1_BIT
        || dst == nullptr || g->state.draw_framebuffer != 0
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
    waiting.filter = filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    waiting.clear = clear;

    return true;
}

// Ends the open pass with its colour resolved into `dst` when it draws into `src`, a
// multisampled image, and the blit asks for nothing else: all of it, unscaled and unflipped, into
// a single-sampled image of the same size and format. False, with nothing done, otherwise.
bool resolve_in_pass(Image& src, Image& dst, const std::array<GLint, 8>& r) {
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

#include "renderer/vulkan/draw/multisample_blit.inc"

// One blit_framebuffer copy of one kind of attachment: from `src` into `dst`, the aspects in
// `aspect`, with `filter`, over GL's rectangles `r` (sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1).
struct BlitJob {
    Image* src = nullptr;                 // The image read.
    Image* dst = nullptr;                 // The image written.
    VkImageAspectFlags aspect = 0;        // The aspects copied.
    VkFilter filter = VK_FILTER_NEAREST;  // The filter of a scaled blit.
    std::array<GLint, 8> r{};             // GL's source and target rectangles.
};

// True for the depth or stencil aspects.
bool depth_aspects(VkImageAspectFlags aspect) {
    return (aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
}

// True for the integer formats the broadcast draw cannot copy.
bool integer_colour(VkFormat format) {
    return format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32G32B32A32_UINT;
}

// A single-sampled image into a multisampled one, which Vulkan transfer blits cannot write: the
// colour is broadcast by a draw. GL_INVALID_OPERATION for depth and integer colour, which need
// other shaders.
void blit_broadcast(const BlitJob& job) {
    // The broadcast draw handles only float and normalised colour.
    if (job.aspect != VK_IMAGE_ASPECT_COLOR_BIT || integer_colour(job.src->format)
        || integer_colour(job.dst->format)) {
        fail(kGlInvalidOperation);
        return;
    }

    VkImageBlit region{};

    // A region that clamps to nothing copies nothing.
    if (blit_region(*job.src, *job.dst, job.aspect, job.r, region)) {
        blit_into_multisample(*job.src, *job.dst, region, job.filter);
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
        fail(kGlInvalidOperation);  // an unsupported depth resolve region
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

// A multisampled colour source resolved into a single-sampled image: one size, no flip (as GL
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
        fail(kGlInvalidOperation);  // an unsupported multisample copy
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

// The depth and stencil aspects GL's `mask` asks a blit for.
VkImageAspectFlags depth_mask_aspects(GLbitfield mask) {
    VkImageAspectFlags aspects = 0;

    // Depth asked for.
    if ((mask & GL_DEPTH_BUFFER_BIT) != 0) {
        aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    }

    // Stencil asked for.
    if ((mask & GL_STENCIL_BUFFER_BIT) != 0) {
        aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }

    return aspects;
}

// NOLINTNEXTLINE(readability-function-size): glBlitFramebuffer, GL's own parameter list
void OPENRAC_VKGL blit_framebuffer(
    GLint sx0,
    GLint sy0,
    GLint sx1,
    GLint sy1,
    GLint dx0,
    GLint dy0,
    GLint dx1,
    GLint dy1,
    GLbitfield mask,
    GLenum filter
) {
    require_surface_execution();
    const Target from = target_of(g->state.read_framebuffer);
    const Target to = target_of(g->state.draw_framebuffer);
    const std::array<GLint, 8> rects = {sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1};

    // The picture copied to the window with nothing else asked: it can wait for the present.
    if (mask == GL_COLOR_BUFFER_BIT
        && (hold_present_copy(rects, filter) || hold_bar_copy(rects, filter))) {
        return;
    }

    // Colour is copied with the filter the game asked for.
    if ((mask & GL_COLOR_BUFFER_BIT) != 0) {
        const VkFilter f = filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

        blit_one({from.colour, to.colour, VK_IMAGE_ASPECT_COLOR_BIT, f, rects});
    }

    // Depth and stencil only between images of one format, and always with the nearest filter.
    if ((mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) != 0 && from.depth != nullptr
        && to.depth != nullptr && from.depth->format == to.depth->format) {
        const VkImageAspectFlags aspects = from.depth->aspect & depth_mask_aspects(mask);

        blit_one({from.depth, to.depth, aspects, VK_FILTER_NEAREST, rects});
    }
}

#undef OPENRAC_VKGL

struct Entry {
    const char* name;
    Proc proc;
};

#define OPENRAC_VKGL_ENTRY(name, fn) {#name, reinterpret_cast<Proc>(&(fn))}
const Entry kEntries[] = {
    OPENRAC_VKGL_ENTRY(glGetString, get_string),
    OPENRAC_VKGL_ENTRY(glGetStringi, get_stringi),
    OPENRAC_VKGL_ENTRY(glGetIntegerv, get_integerv),
    OPENRAC_VKGL_ENTRY(glGetFloatv, get_floatv),
    OPENRAC_VKGL_ENTRY(glGetError, get_error),
    OPENRAC_VKGL_ENTRY(glEnable, enable),
    OPENRAC_VKGL_ENTRY(glDisable, disable),
    OPENRAC_VKGL_ENTRY(glClear, clear_gl),
    OPENRAC_VKGL_ENTRY(glClearColor, clear_color),
    OPENRAC_VKGL_ENTRY(glClearDepth, clear_depth),
    OPENRAC_VKGL_ENTRY(glViewport, viewport),
    OPENRAC_VKGL_ENTRY(glScissor, scissor),
    OPENRAC_VKGL_ENTRY(glDepthFunc, depth_func),
    OPENRAC_VKGL_ENTRY(glDepthMask, depth_mask),
    OPENRAC_VKGL_ENTRY(glColorMask, colour_mask),
    OPENRAC_VKGL_ENTRY(glBlendFuncSeparate, blend_func_separate),
    OPENRAC_VKGL_ENTRY(glBlendEquation, blend_equation),
    OPENRAC_VKGL_ENTRY(glBlendColor, blend_color),
    OPENRAC_VKGL_ENTRY(glCullFace, cull_face),
    OPENRAC_VKGL_ENTRY(glFrontFace, front_face),
    OPENRAC_VKGL_ENTRY(glPolygonMode, polygon_mode),
    OPENRAC_VKGL_ENTRY(glClipControl, clip_control),
    OPENRAC_VKGL_ENTRY(glPixelStorei, pixel_store),
    OPENRAC_VKGL_ENTRY(glReadPixels, read_pixels),
    OPENRAC_VKGL_ENTRY(glCopyTexSubImage2D, copy_tex_sub_image),
    OPENRAC_VKGL_ENTRY(glFinish, finish),
    OPENRAC_VKGL_ENTRY(glGenTextures, gen_textures),
    OPENRAC_VKGL_ENTRY(glDeleteTextures, delete_textures),
    OPENRAC_VKGL_ENTRY(glBindTexture, bind_texture),
    OPENRAC_VKGL_ENTRY(glActiveTexture, active_texture),
    OPENRAC_VKGL_ENTRY(glTexImage2D, tex_image_2d),
    OPENRAC_VKGL_ENTRY(glCompressedTexImage2D, compressed_tex_image_2d),
    OPENRAC_VKGL_ENTRY(glCompressedTexSubImage2D, compressed_tex_sub_image_2d),
    OPENRAC_VKGL_ENTRY(glTexSubImage2D, tex_sub_image_2d),
    OPENRAC_VKGL_ENTRY(glTexParameteri, tex_parameter_i),
    OPENRAC_VKGL_ENTRY(glTexParameterf, tex_parameter_f),
    OPENRAC_VKGL_ENTRY(glGenerateMipmap, generate_mipmap),
    OPENRAC_VKGL_ENTRY(glGenBuffers, gen_buffers),
    OPENRAC_VKGL_ENTRY(glDeleteBuffers, delete_buffers),
    OPENRAC_VKGL_ENTRY(glBindBuffer, bind_buffer),
    OPENRAC_VKGL_ENTRY(glBufferData, buffer_data),
    OPENRAC_VKGL_ENTRY(glBufferSubData, buffer_sub_data),
    OPENRAC_VKGL_ENTRY(glGenVertexArrays, gen_vertex_arrays),
    OPENRAC_VKGL_ENTRY(glDeleteVertexArrays, delete_vertex_arrays),
    OPENRAC_VKGL_ENTRY(glBindVertexArray, bind_vertex_array),
    OPENRAC_VKGL_ENTRY(glEnableVertexAttribArray, enable_vertex_attrib_array),
    OPENRAC_VKGL_ENTRY(glVertexAttribPointer, vertex_attrib_pointer),
    OPENRAC_VKGL_ENTRY(glVertexAttribIPointer, vertex_attrib_i_pointer),
    OPENRAC_VKGL_ENTRY(glVertexAttribDivisor, vertex_attrib_divisor),
    OPENRAC_VKGL_ENTRY(glDrawArrays, draw_arrays),
    OPENRAC_VKGL_ENTRY(glDispatchCompute, dispatch_compute),
    OPENRAC_VKGL_ENTRY(glMemoryBarrier, memory_barrier),
    OPENRAC_VKGL_ENTRY(glDrawArraysInstanced, draw_arrays_instanced),
    OPENRAC_VKGL_ENTRY(glDrawElements, draw_elements),
    OPENRAC_VKGL_ENTRY(glDrawElementsInstanced, draw_elements_instanced),
    OPENRAC_VKGL_ENTRY(glCreateShader, create_shader),
    OPENRAC_VKGL_ENTRY(glShaderSource, shader_source),
    OPENRAC_VKGL_ENTRY(glCompileShader, compile_shader),
    OPENRAC_VKGL_ENTRY(glGetShaderiv, get_shader_iv),
    OPENRAC_VKGL_ENTRY(glGetShaderInfoLog, get_shader_info_log),
    OPENRAC_VKGL_ENTRY(glDeleteShader, delete_shader),
    OPENRAC_VKGL_ENTRY(glCreateProgram, create_program),
    OPENRAC_VKGL_ENTRY(glAttachShader, attach_shader),
    OPENRAC_VKGL_ENTRY(glBindAttribLocation, bind_attrib_location),
    OPENRAC_VKGL_ENTRY(glLinkProgram, link_program),
    OPENRAC_VKGL_ENTRY(glGetProgramiv, get_program_iv),
    OPENRAC_VKGL_ENTRY(glGetProgramInfoLog, get_program_info_log),
    OPENRAC_VKGL_ENTRY(glDeleteProgram, delete_program),
    OPENRAC_VKGL_ENTRY(glUseProgram, use_program),
    OPENRAC_VKGL_ENTRY(glGetUniformLocation, get_uniform_location),
    OPENRAC_VKGL_ENTRY(glUniform1i, uniform_1i),
    OPENRAC_VKGL_ENTRY(glUniform1ui, uniform_1ui),
    OPENRAC_VKGL_ENTRY(glUniform1f, uniform_1f),
    OPENRAC_VKGL_ENTRY(glUniform2f, uniform_2f),
    OPENRAC_VKGL_ENTRY(glUniform3f, uniform_3f),
    OPENRAC_VKGL_ENTRY(glUniform4f, uniform_4f),
    OPENRAC_VKGL_ENTRY(glUniform4fv, uniform_4fv),
    OPENRAC_VKGL_ENTRY(glUniformMatrix4fv, uniform_matrix_4fv),
    OPENRAC_VKGL_ENTRY(glGetUniformBlockIndex, get_uniform_block_index),
    OPENRAC_VKGL_ENTRY(glUniformBlockBinding, uniform_block_binding),
    OPENRAC_VKGL_ENTRY(glBindBufferBase, bind_buffer_base),
    OPENRAC_VKGL_ENTRY(glTexBuffer, tex_buffer),
    OPENRAC_VKGL_ENTRY(glTexImage3D, tex_image_3d),
    OPENRAC_VKGL_ENTRY(glGenSamplers, gen_samplers),
    OPENRAC_VKGL_ENTRY(glDeleteSamplers, delete_samplers),
    OPENRAC_VKGL_ENTRY(glBindSampler, bind_sampler),
    OPENRAC_VKGL_ENTRY(glSamplerParameteri, sampler_parameter_i),
    OPENRAC_VKGL_ENTRY(glStencilFunc, stencil_func),
    OPENRAC_VKGL_ENTRY(glStencilOpSeparate, stencil_op_separate),
    OPENRAC_VKGL_ENTRY(glStencilMask, stencil_mask),
    OPENRAC_VKGL_ENTRY(glClearStencil, clear_stencil),
    OPENRAC_VKGL_ENTRY(glGenFramebuffers, gen_framebuffers),
    OPENRAC_VKGL_ENTRY(glDeleteFramebuffers, delete_framebuffers),
    OPENRAC_VKGL_ENTRY(glBindFramebuffer, bind_framebuffer),
    OPENRAC_VKGL_ENTRY(glFramebufferTexture2D, framebuffer_texture_2d),
    OPENRAC_VKGL_ENTRY(glFramebufferRenderbuffer, framebuffer_renderbuffer),
    OPENRAC_VKGL_ENTRY(glCheckFramebufferStatus, check_framebuffer_status),
    OPENRAC_VKGL_ENTRY(glGenRenderbuffers, gen_renderbuffers),
    OPENRAC_VKGL_ENTRY(glDeleteRenderbuffers, delete_renderbuffers),
    OPENRAC_VKGL_ENTRY(glBindRenderbuffer, bind_renderbuffer),
    OPENRAC_VKGL_ENTRY(glRenderbufferStorage, renderbuffer_storage),
    OPENRAC_VKGL_ENTRY(glRenderbufferStorageMultisample, renderbuffer_storage_multisample),
    OPENRAC_VKGL_ENTRY(glBlitFramebuffer, blit_framebuffer),
    OPENRAC_VKGL_ENTRY(glInvalidateFramebuffer, invalidate_framebuffer),
};
#undef OPENRAC_VKGL_ENTRY

}  // namespace

// ---- The GL functions ----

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

}  // namespace openrac::vkgl::detail

namespace openrac::vkgl {

using namespace detail;

ScopedDepthClamp::ScopedDepthClamp() : m_previous(std::exchange(g->state.depth_clamp, true)) {}

ScopedDepthClamp::~ScopedDepthClamp() {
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

// ---- The device, the screen and the frames ----

Proc get_proc(const char* name) {
    // No name, no function.
    if (name == nullptr) {
        return nullptr;
    }

    // glClipControl only where its depth can be kept: GL_DEPTH32F_STENCIL8 is a float format on
    // this device (renderer/gl/precise_depth.h asks for both). Without it, n / d in a 24-bit depth
    // parts close surfaces no better than GL's form, and worse up close.
    if (std::strcmp(name, "glClipControl") == 0
        && (g == nullptr || g->float_depth_format != VK_FORMAT_D32_SFLOAT_S8_UINT)) {
        return nullptr;
    }

    // Look the name up in the table of GL functions this backend has.
    for (const Entry& e : kEntries) {
        // This is the function asked for.
        if (std::strcmp(e.name, name) == 0) {
            return e.proc;
        }
    }

    return nullptr;
}

}  // namespace openrac::vkgl
