// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The buffers, textures and framebuffers of polaris/gpu made with OpenGL (opengl_backend.h).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "polaris/backends/opengl/opengl_backend.h"
#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/target.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// The highest level a texture can have, for one with all its smaller copies.
constexpr GLint kEveryLevel = 1000;

// OpenGL's numbers for a format: how the GPU keeps it, and the channels and the type of the pixels
// given for it. A format of blocks has only the first.
struct Layout {
    Format name;
    GLenum internal;
    GLenum format = 0;
    GLenum type = 0;
};

constexpr std::array kLayouts{
    Layout{Format::Rgba8, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE},
    Layout{Format::R8, GL_R8, GL_RED, GL_UNSIGNED_BYTE},
    Layout{Format::Rg16, GL_RG16, GL_RG, GL_UNSIGNED_SHORT},
    Layout{Format::Rg16Float, GL_RG16F, GL_RG, GL_HALF_FLOAT},
    Layout{Format::Rgba16Float, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT},
    Layout{Format::R32Float, GL_R32F, GL_RED, GL_FLOAT},
    Layout{Format::Rg32Float, GL_RG32F, GL_RG, GL_FLOAT},
    Layout{Format::Rgba32Float, GL_RGBA32F, GL_RGBA, GL_FLOAT},
    Layout{Format::Rgb11Float, GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV},
    Layout{Format::R32Whole, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT},
    Layout{Format::Rgba32Whole, GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT},
    Layout{Format::Depth24, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT},
    Layout{Format::Depth24Stencil8, GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8},
    Layout{Format::Depth32Float, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT},
    Layout{
        Format::Depth32FloatStencil8,
        GL_DEPTH32F_STENCIL8,
        GL_DEPTH_STENCIL,
        GL_FLOAT_32_UNSIGNED_INT_24_8_REV
    },
    Layout{Format::Bc1, GL_COMPRESSED_RGBA_S3TC_DXT1},
    Layout{Format::Bc2, GL_COMPRESSED_RGBA_S3TC_DXT3},
    Layout{Format::Bc3, GL_COMPRESSED_RGBA_S3TC_DXT5},
    Layout{Format::Bc6Float, GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT},
    Layout{Format::Bc7, GL_COMPRESSED_RGBA_BPTC_UNORM},
    Layout{Format::Astc4, GL_COMPRESSED_RGBA_ASTC_4x4},
    Layout{Format::Astc8, GL_COMPRESSED_RGBA_ASTC_8x8},
};

// Returns the numbers of `format`.
const Layout& layout_of(Format format) {
    return *std::ranges::find(kLayouts, format, &Layout::name);
}

// Returns OpenGL's number for `filter` where a texture is drawn larger than it is.
GLint enlarged_number(Filter filter) {
    return filter == Filter::Nearest ? GL_NEAREST : GL_LINEAR;
}

// Returns OpenGL's number for `filter` where a texture is drawn smaller than it is.
GLint reduced_number(Filter filter) {
    // The filters that read smaller copies have numbers of their own.
    switch (filter) {
        case Filter::Smooth:
            return GL_LINEAR_MIPMAP_LINEAR;
        case Filter::NearestCopy:
            return GL_NEAREST_MIPMAP_NEAREST;
        default:
            return enlarged_number(filter);
    }
}

// Returns OpenGL's number for `wrap`.
GLint wrap_number(Wrap wrap) {
    return wrap == Wrap::Repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
}

// Returns where a depth picture of `format` goes in a framebuffer.
GLenum depth_place(Format format) {
    const bool stencil =
        format == Format::Depth24Stencil8 || format == Format::Depth32FloatStencil8;

    return stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
}

// Returns whether `format` holds depths.
bool is_depth(Format format) {
    return format >= Format::Depth24 && format <= Format::Depth32FloatStencil8;
}

// Returns the bits of OpenGL's names for `pictures`.
GLbitfield picture_bits(std::uint8_t pictures) {
    return ((pictures & kColour) != 0 ? GL_COLOR_BUFFER_BIT : 0u)
           | ((pictures & kDepth) != 0 ? GL_DEPTH_BUFFER_BIT : 0u)
           | ((pictures & kStencil) != 0 ? GL_STENCIL_BUFFER_BIT : 0u);
}

}  // namespace

// ---- Buffers ----

unsigned OpenGlBackend::make_buffer() {
    GLuint buffer = 0;

    m_gl.GenBuffers(1, &buffer);

    return buffer;
}

void OpenGlBackend::write_buffer(
    unsigned buffer, const std::byte* bytes, std::size_t size, Usage usage
) {
    // This place belongs to no vertex array.
    m_gl.BindBuffer(GL_COPY_WRITE_BUFFER, buffer);
    m_gl.BufferData(
        GL_COPY_WRITE_BUFFER,
        static_cast<GLsizeiptr>(size),
        bytes,
        usage == Usage::Static ? GL_STATIC_DRAW : GL_STREAM_DRAW
    );
}

void OpenGlBackend::update_buffer(
    unsigned buffer, std::size_t offset, std::span<const std::byte> bytes
) {
    m_gl.BindBuffer(GL_COPY_WRITE_BUFFER, buffer);
    m_gl.BufferSubData(
        GL_COPY_WRITE_BUFFER,
        static_cast<GLintptr>(offset),
        static_cast<GLsizeiptr>(bytes.size()),
        bytes.data()
    );
}

void OpenGlBackend::free_buffer(unsigned buffer) {
    m_gl.DeleteBuffers(1, &buffer);

    // The next buffer may get the same name.
    if (m_mesh.vertices == buffer || m_mesh.indices == buffer) {
        m_mesh = {};
    }
}

// ---- Textures ----

void OpenGlBackend::edit_texture(GLenum target, unsigned texture) {
    m_gl.ActiveTexture(GL_TEXTURE0 + kEditSlot);
    m_gl.BindTexture(target, texture);
}

unsigned OpenGlBackend::make_texture() {
    GLuint texture = 0;

    m_gl.GenTextures(1, &texture);

    return texture;
}

bool OpenGlBackend::write_texture(
    unsigned texture, const TextureDesc& desc, std::span<const std::span<const std::byte>> levels
) {
    const Layout& layout = layout_of(desc.format);
    const bool blocks = is_blocks(desc.format);
    // Without pixels the first level is made all the same.
    const std::size_t count = std::max<std::size_t>(levels.size(), 1);

    // Only compute programs write storage, and this backend has none.
    if (desc.storage || !takes(desc.format)
        || std::max(desc.width, desc.height) > m_limits.texture_side) {
        return false;
    }

    edit_texture(GL_TEXTURE_2D, texture);

    // Each level is half as wide and as high as the last.
    for (std::size_t i = 0; i < count; ++i) {
        const auto level = static_cast<GLint>(i);
        const GLsizei width = std::max(desc.width >> level, 1);
        const GLsizei height = std::max(desc.height >> level, 1);

        const std::byte* const pixels = levels.empty() ? nullptr : levels[i].data();

        // Blocks have a call of their own.
        if (blocks) {
            m_gl.CompressedTexImage2D(
                GL_TEXTURE_2D,
                level,
                layout.internal,
                width,
                height,
                0,
                static_cast<GLsizei>(picture_bytes(desc.format, width, height)),
                pixels
            );
        } else {
            m_gl.TexImage2D(
                GL_TEXTURE_2D,
                level,
                static_cast<GLint>(layout.internal),
                width,
                height,
                0,
                layout.format,
                layout.type,
                pixels
            );
        }
    }

    // A picture the GPU fills is a copy or a target, large and made seldom: the driver says here
    // whether there was memory for it. Asking at every upload would hold the driver's thread up.
    if (levels.empty() && m_gl.GetError() == GL_OUT_OF_MEMORY) {
        return false;
    }

    const Sampler& sampler = desc.sampler;
    const bool chain = sampler.reduced == Filter::Smooth && count == 1 && !blocks;

    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, enlarged_number(sampler.enlarged));
    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, reduced_number(sampler.reduced));
    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_number(sampler.across));
    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_number(sampler.down));
    // Given levels end where they end; made ones go down to one pixel.
    m_gl.TexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, chain ? kEveryLevel : static_cast<GLint>(count) - 1
    );

    // A texture that is read through smaller copies shows nothing without them.
    if (chain) {
        m_gl.GenerateMipmap(GL_TEXTURE_2D);
    }

    // Not every context reads more pixels at an angle.
    if (m_dialect.anisotropy) {
        m_gl.TexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, desc.anisotropy);
    }

    m_textures[texture] = {.format = desc.format};

    return true;
}

void OpenGlBackend::update_texture(
    unsigned texture, const Rect& area, std::span<const std::byte> pixels
) {
    const Format format = m_textures.at(texture).format;
    const Layout& layout = layout_of(format);

    edit_texture(GL_TEXTURE_2D, texture);

    // Blocks have a call of their own.
    if (is_blocks(format)) {
        m_gl.CompressedTexSubImage2D(
            GL_TEXTURE_2D,
            0,
            area.x,
            area.y,
            area.width,
            area.height,
            layout.internal,
            static_cast<GLsizei>(pixels.size()),
            pixels.data()
        );
    } else {
        m_gl.TexSubImage2D(
            GL_TEXTURE_2D,
            0,
            area.x,
            area.y,
            area.width,
            area.height,
            layout.format,
            layout.type,
            pixels.data()
        );
    }
}

void OpenGlBackend::copy_to_texture(unsigned framebuffer, unsigned texture, int width, int height) {
    read_from(framebuffer);
    edit_texture(GL_TEXTURE_2D, texture);
    m_gl.CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
}

void OpenGlBackend::view_buffer(unsigned texture, Format format, unsigned buffer) {
    edit_texture(GL_TEXTURE_BUFFER, texture);
    m_gl.TexBuffer(GL_TEXTURE_BUFFER, layout_of(format).internal, buffer);
}

void OpenGlBackend::set_wrap(unsigned texture, Wrap across, Wrap down) {
    edit_texture(GL_TEXTURE_2D, texture);
    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_number(across));
    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_number(down));
}

void OpenGlBackend::set_filter(unsigned texture, Filter enlarged, Filter reduced) {
    edit_texture(GL_TEXTURE_2D, texture);
    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, enlarged_number(enlarged));
    m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, reduced_number(reduced));
}

void OpenGlBackend::set_anisotropy(unsigned texture, float samples) {
    // Not every context reads more pixels at an angle.
    if (m_dialect.anisotropy) {
        edit_texture(GL_TEXTURE_2D, texture);
        m_gl.TexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, samples);
    }
}

void OpenGlBackend::free_texture(unsigned texture) {
    m_gl.DeleteTextures(1, &texture);
    m_textures.erase(texture);

    // The context empties the places that held it.
    for (Input* input : {&m_input, &m_input_set}) {
        std::ranges::replace(input->textures, texture, 0u);
    }
}

unsigned OpenGlBackend::name_of(const Sampler& sampler) {
    // Each mix of the settings has its place: two ways to enlarge, four to reduce, two wraps.
    const std::size_t place = (sampler.enlarged == Filter::Nearest ? 0u : 1u)
                              + 2 * static_cast<std::size_t>(sampler.reduced)
                              + 8 * static_cast<std::size_t>(sampler.across)
                              + 16 * static_cast<std::size_t>(sampler.down);
    GLuint& name = m_samplers[place];

    // The first draw that reads this way makes it.
    if (name == 0) {
        m_gl.GenSamplers(1, &name);
        m_gl.SamplerParameteri(name, GL_TEXTURE_MAG_FILTER, enlarged_number(sampler.enlarged));
        m_gl.SamplerParameteri(name, GL_TEXTURE_MIN_FILTER, reduced_number(sampler.reduced));
        m_gl.SamplerParameteri(name, GL_TEXTURE_WRAP_S, wrap_number(sampler.across));
        m_gl.SamplerParameteri(name, GL_TEXTURE_WRAP_T, wrap_number(sampler.down));
    }

    return name;
}

// ---- Framebuffers ----

unsigned OpenGlBackend::make_surface(Format format, int width, int height, int samples) {
    GLuint surface = 0;

    m_gl.GenRenderbuffers(1, &surface);
    m_gl.BindRenderbuffer(GL_RENDERBUFFER, surface);
    m_gl.RenderbufferStorageMultisample(
        GL_RENDERBUFFER,
        // One sample a pixel is written as none.
        samples > 1 ? samples : 0,
        layout_of(format).internal,
        width,
        height
    );
    m_surfaces[surface] = {.format = format, .samples = samples};

    return surface;
}

void OpenGlBackend::free_surface(unsigned surface) {
    m_gl.DeleteRenderbuffers(1, &surface);
    m_surfaces.erase(surface);
}

void OpenGlBackend::attach(Format format, unsigned texture, unsigned surface) {
    const GLenum place = is_depth(format) ? depth_place(format) : GL_COLOR_ATTACHMENT0;

    // A picture is one or the other.
    if (texture != 0) {
        m_gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, place, GL_TEXTURE_2D, texture, 0);
    } else {
        m_gl.FramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, place, GL_RENDERBUFFER, surface);
    }
}

unsigned OpenGlBackend::make_framebuffer(const Attachments& pictures) {
    GLuint framebuffer = 0;
    TargetKind kind;

    const auto add = [&](unsigned texture, unsigned surface, std::uint8_t& format) {
        // The framebuffer has no such picture.
        if (texture == 0 && surface == 0) {
            return false;
        }

        const Picture& picture = texture != 0 ? m_textures.at(texture) : m_surfaces.at(surface);

        attach(picture.format, texture, surface);
        format = kind_of(picture.format);
        kind.samples = static_cast<std::uint8_t>(picture.samples);

        return true;
    };

    m_gl.GenFramebuffers(1, &framebuffer);
    m_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    m_output_set.framebuffer = framebuffer;
    add(pictures.depth_texture, pictures.depth_surface, kind.depth);

    // A framebuffer without colour must say so.
    if (!add(pictures.colour_texture, pictures.colour_surface, kind.colour)) {
        constexpr GLenum kNoColour = GL_NONE;

        m_gl.DrawBuffers(1, &kNoColour);
        read_from(framebuffer);
        m_gl.ReadBuffer(kNoColour);
    }

    // The device cannot draw into these together.
    if (m_gl.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        free_framebuffer(framebuffer);
        return 0;
    }

    m_framebuffers[framebuffer] = kind;

    return framebuffer;
}

void OpenGlBackend::free_framebuffer(unsigned framebuffer) {
    m_gl.DeleteFramebuffers(1, &framebuffer);
    m_framebuffers.erase(framebuffer);

    // The context goes back to the window where this one was in use.
    for (unsigned* used : {&m_output.framebuffer, &m_output_set.framebuffer, &m_read}) {
        *used = *used == framebuffer ? 0 : *used;
    }
}

void OpenGlBackend::attach_depth(unsigned framebuffer, unsigned texture) {
    apply(Output{.framebuffer = framebuffer});
    // What was there goes first: a depth without a stencil would leave the old stencil.
    m_gl.FramebufferTexture2D(
        GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0
    );

    // 0 only takes it away.
    if (texture != 0) {
        attach(m_textures.at(texture).format, texture, 0);
    }

    m_framebuffers.at(framebuffer).depth =
        texture != 0 ? kind_of(m_textures.at(texture).format) : std::uint8_t{0};
}

int OpenGlBackend::samples_of(unsigned framebuffer) const {
    const auto found = m_framebuffers.find(framebuffer);

    // The window has one sample a pixel.
    return found != m_framebuffers.end() ? found->second.samples : 1;
}

void OpenGlBackend::read_from(unsigned framebuffer) {
    // It is mostly the one read before.
    if (m_read != framebuffer) {
        m_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
        m_read = framebuffer;
    }
}

void OpenGlBackend::read(unsigned framebuffer, const Rect& area, bool floats, void* pixels) {
    read_from(framebuffer);
    m_gl.ReadPixels(
        area.x,
        area.y,
        area.width,
        area.height,
        GL_RGBA,
        floats ? GL_FLOAT : GL_UNSIGNED_BYTE,
        pixels
    );
}

void OpenGlBackend::drop(unsigned framebuffer, std::uint8_t pictures) {
    std::array<GLenum, 3> places{};
    GLsizei count = 0;

    const auto add = [&](std::uint8_t picture, GLenum window, GLenum attachment) {
        // The window's pictures have names of their own.
        if ((pictures & picture) != 0) {
            places[static_cast<std::size_t>(count++)] = framebuffer == 0 ? window : attachment;
        }
    };

    // It only saves work, so a context without it draws the same.
    if (m_gl.InvalidateFramebuffer == nullptr) {
        return;
    }

    add(kColour, GL_COLOR, GL_COLOR_ATTACHMENT0);
    add(kDepth, GL_DEPTH, GL_DEPTH_ATTACHMENT);
    add(kStencil, GL_STENCIL, GL_STENCIL_ATTACHMENT);
    read_from(framebuffer);
    m_gl.InvalidateFramebuffer(GL_READ_FRAMEBUFFER, count, places.data());
}

void OpenGlBackend::copy(const Copy& what) {
    const Rect& from = what.source;
    const Rect& to = what.place;

    // Nothing is cut off the copy.
    apply(Output{.framebuffer = what.to});
    read_from(what.from);
    m_gl.BlitFramebuffer(
        from.x,
        from.y,
        from.x + from.width,
        from.y + from.height,
        to.x,
        to.y,
        to.x + to.width,
        to.y + to.height,
        picture_bits(what.pictures),
        what.smooth ? GL_LINEAR : GL_NEAREST
    );
}

}  // namespace openrac::renderer::gpu::opengl
