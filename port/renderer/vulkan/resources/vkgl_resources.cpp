// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Images, samplers and buffers on the GPU behind the GL objects (vkgl_internal.h): the formats, the
// views, pixel uploads and mip chains, the samplers for GL's parameters, and the buffers and texel
// views behind GL's buffers.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/float_encoding.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/commands/graph_queue.h"
#include "renderer/vulkan/graph/graph_barriers.h"
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/graph/graph_immediate_work.h"
#include "renderer/vulkan/graph/graph_pipeline.h"
#include "renderer/vulkan/vkgl.h"
#include "renderer/vulkan/vkgl_internal.h"
#include "renderer/world/gl_world.h"

namespace openrac::vkgl::detail {

using namespace openrac::gl;

namespace {

// ---- Images ----

// Returns a depth format without stencil that this device can draw into, else the context's own
// depth and stencil format.
VkFormat depth_only_format() {
    // Tried in order of preference: 32-bit float depth first.
    for (const VkFormat f :
         {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT}) {
        VkFormatProperties p{};

        vkGetPhysicalDeviceFormatProperties(g->physical, f, &p);

        // The first one the device can use as a depth attachment is taken.
        if ((p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0) {
            return f;
        }
    }

    return g->depth_format;
}

// Returns the number of levels in a full mip chain for an image of `width` by `height`.
int full_chain(int width, int height) {
    int levels = 1;

    // One level for each halving of the larger side down to 1.
    for (int size = std::max(width, height); size > 1; size >>= 1) {
        ++levels;
    }

    return levels;
}

// Makes a view of `count` levels from level `base` and `layers` layers of `image`. Null (and
// logged) when Vulkan cannot make it.
VkImageView make_view(
    Image& image,
    std::uint32_t base,
    std::uint32_t count,
    VkImageAspectFlags aspect,
    unsigned layers = 1
) {
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};

    info.image = image.image;
    info.viewType = layers == 1 ? VK_IMAGE_VIEW_TYPE_2D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    info.format = image.format;
    info.subresourceRange = {aspect, base, count, 0, layers};
    VkImageView view = VK_NULL_HANDLE;

    check(vkCreateImageView(g->device, &info, nullptr, &view), "an image view");

    return view;
}

// ---- Samplers ----

// Returns the Vulkan filter for the GL minification or magnification filter `f`.
VkFilter filter_of(GLenum f) {
    return f == GL_NEAREST || f == wgl::GL_NEAREST_MIPMAP_NEAREST || f == kGlNearestMipmapLinear
               ? VK_FILTER_NEAREST
               : VK_FILTER_LINEAR;
}

// Returns the Vulkan address mode for the GL wrap mode `w`; anything unknown repeats.
VkSamplerAddressMode wrap_of(GLenum w) {
    // GL's wrap modes map one to one onto Vulkan's.
    switch (w) {
        case GL_CLAMP_TO_EDGE:
            return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case kGlMirroredRepeat:
            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default:
            return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

// The Vulkan format of block-compressed GL internal format `internal`, where the device has
// its compression; {} for another format or where it has not.
Format block_format_of(GLenum internal) {
    // Each block format the backend takes, made where the device has its compression.
    switch (internal) {
        // Compressed probes are sampled directly, where the device has BC compression enabled.
        case gl::GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT:
            return g->features.textureCompressionBC
                       ? Format{VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 16}
                       : Format{};
        // A texture pack's KTX2, transcoded to BC7 (texture_pool.cpp).
        case gl::GL_COMPRESSED_RGBA_BPTC_UNORM:
            return g->features.textureCompressionBC
                       ? Format{VK_FORMAT_BC7_UNORM_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 16}
                       : Format{};
        // A PCSX2 texture pack's DDS blocks (texture_pool.cpp), as the file has them.
        case gl::GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
            return g->features.textureCompressionBC
                       ? Format{VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 8}
                       : Format{};
        case gl::GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
            return g->features.textureCompressionBC
                       ? Format{VK_FORMAT_BC2_UNORM_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 16}
                       : Format{};
        case gl::GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
            return g->features.textureCompressionBC
                       ? Format{VK_FORMAT_BC3_UNORM_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 16}
                       : Format{};
        case gl::GL_COMPRESSED_RGBA_ASTC_4x4_KHR:
            return g->features.textureCompressionASTC_LDR
                       ? Format{VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 16}
                       : Format{};
        case gl::GL_COMPRESSED_RGBA_ASTC_8x8_KHR:
            return g->astc_hdr
                       ? Format{VK_FORMAT_ASTC_8x8_SFLOAT_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 16}
                       : Format{};
        default:
            return {};
    }
}

}  // namespace

// ---- Images ----

Format format_of(GLenum internal) {
    // Each GL internal format the backend takes, with its Vulkan format, aspect and texel bytes.
    switch (internal) {
        case GL_RGBA8:
        case GL_RGBA:
        case GL_RGB:
            return {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 4};
        case kGlR8:
        case kGlRed:
            return {VK_FORMAT_R8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 1};
        case wgl::GL_R32UI:
            return {VK_FORMAT_R32_UINT, VK_IMAGE_ASPECT_COLOR_BIT, 4};
        case wgl::GL_RGBA32UI:
            return {VK_FORMAT_R32G32B32A32_UINT, VK_IMAGE_ASPECT_COLOR_BIT, 16};
        case wgl::GL_RGBA32F:
            return {VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, 16};
        case kGlRgba16f:
            return {VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, 8};
        case kGlR11fG11fB10f:
            return {VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_IMAGE_ASPECT_COLOR_BIT, 4};
        case gl::GL_RG8:
            return {VK_FORMAT_R8G8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 2};
        // Native 16-bit UNORM probes retain hardware gathers without custom bit unpacking.
        case gl::GL_RG16:
            return {VK_FORMAT_R16G16_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 4};
        case kGlRg32f:
            return {VK_FORMAT_R32G32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, 8};
        // Temporal reconstruction uses float depth and two-channel half-float motion outputs.
        case 0x822E:  // GL_R32F
            return {VK_FORMAT_R32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, 4};
        case 0x822F:  // GL_RG16F
            return {VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, 4};
        case GL_DEPTH_COMPONENT:
        case GL_DEPTH_COMPONENT24:
        case GL_DEPTH_COMPONENT32F:
            return {depth_only_format(), VK_IMAGE_ASPECT_DEPTH_BIT, 4};
        case GL_DEPTH24_STENCIL8:
        case kGlDepthStencil:
            return {g->depth_format, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 4};
        // Precise depth (renderer/gl/precise_depth.h): 32-bit float depth, where the device has it
        // with stencil (else the context's own depth and stencil format).
        case GL_DEPTH32F_STENCIL8:
            return {
                g->float_depth_format, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 4
            };
        default:
            // The block formats, where the device has them; {} for any other.
            return block_format_of(internal);
    }
}

bool has_stencil(VkFormat f) {
    return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT
           || f == VK_FORMAT_D16_UNORM_S8_UINT;
}

int texel_bytes(VkFormat f) {
    // The sizes are the formats' own (the Vulkan specification's format table); a depth and
    // stencil format counts the bytes it is laid out in, its stencil byte included.
    constexpr std::array<std::pair<VkFormat, int>, 8> kSizes{{
        {VK_FORMAT_R8_UNORM, 1},
        {VK_FORMAT_D16_UNORM, 2},
        {VK_FORMAT_D16_UNORM_S8_UINT, 3},
        {VK_FORMAT_R16G16B16A16_SFLOAT, 8},
        {VK_FORMAT_R32G32_SFLOAT, 8},
        {VK_FORMAT_D32_SFLOAT_S8_UINT, 8},
        {VK_FORMAT_R32G32B32A32_UINT, 16},
        {VK_FORMAT_R32G32B32A32_SFLOAT, 16},
    }};

    const auto* found = std::find_if(kSizes.begin(), kSizes.end(), [f](const auto& size) {
        return size.first == f;
    });

    // Every other format the backend makes takes 4 (RGBA8, R32, B10G11R11, D24S8, D32,
    // X8_D24), and so do the screen's.
    return found != kSizes.end() ? found->second : 4;
}

bool image_extent_valid(int width, int height) {
    const auto maximum = g->properties.limits.maxImageDimension2D;

    return width > 0 && height > 0 && static_cast<unsigned>(width) <= maximum
           && static_cast<unsigned>(height) <= maximum;
}

namespace {

// A new Image owned by a shared pointer whose last owner lets go of its Vulkan objects first,
// while the device is open, then of the Image itself.
ImagePtr new_image() {
    // Called by the last owner to let go: the image's Vulkan objects go first, while the device
    // is open, then the Image itself.
    auto image = std::shared_ptr<Image>(std::make_unique<Image>().release(), [](Image* i) {
        const std::unique_ptr<Image> owned(i);

        // The device may already be gone at shutdown, with nothing left to destroy.
        if (g != nullptr && g->device != VK_NULL_HANDLE) {
            destroy_image_now(*i);
        }
    });
    image->serial = ++g->image_serial;
    image->owner = image;

    return image;
}

// The usage of an image of `format` and `samples`: `extra_usage`, copies, and drawing into it
// and sampling it where the device can.
VkImageUsageFlags image_usage(
    const Format& format, VkSampleCountFlagBits samples, VkImageUsageFlags extra_usage
) {
    const bool depth = (format.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;

    VkImageUsageFlags usage = extra_usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                              | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                              | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                       : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

    // Only single-sample images can be sampled.
    if (samples == VK_SAMPLE_COUNT_1_BIT) {
        usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }

    // A format nothing can draw into (32-bit integers on some phones) is only sampled.
    VkFormatProperties props{};

    vkGetPhysicalDeviceFormatProperties(g->physical, format.vk, &props);

    // The format cannot be a colour attachment on this device.
    if (!depth && (props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0) {
        usage &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }

    return usage;
}

// Records in `image` what `info` made it of, in `format`.
void describe_image(Image& image, const VkImageCreateInfo& info, const Format& format) {
    image.format = format.vk;
    image.usage = info.usage;
    image.aspect = format.aspect;
    image.discarded = format.aspect;
    image.width = static_cast<int>(info.extent.width);
    image.height = static_cast<int>(info.extent.height);
    image.levels = static_cast<int>(info.mipLevels);
    image.layers = info.arrayLayers;
    image.samples = info.samples;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): internal API with seven inputs, kept for its callers
ImagePtr make_image(
    const Format& format,
    int width,
    int height,
    int levels,
    VkSampleCountFlagBits samples,
    VkImageUsageFlags extra_usage,
    unsigned layers
) {
    // Reject impossible attachments before driver allocation and before signed size arithmetic.
    if (!image_extent_valid(width, height) || levels <= 0 || levels > full_chain(width, height)
        || !layers || layers > g->properties.limits.maxImageArrayLayers) {
        fail(kGlInvalidValue);
        return nullptr;
    }

    auto image = new_image();
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};

    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format.vk;
    info.extent =
        {static_cast<std::uint32_t>(std::max(width, 1)),
         static_cast<std::uint32_t>(std::max(height, 1)),
         1};
    info.mipLevels = static_cast<std::uint32_t>(levels);
    info.arrayLayers = layers;
    info.samples = samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = image_usage(format, samples, extra_usage);
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    // No image: the caller treats a null as failure.
    if (!check(
            vmaCreateImage(g->allocator, &info, &alloc, &image->image, &image->allocation, nullptr),
            "an image"
        )) {
        return nullptr;
    }

    describe_image(*image, info, format);
    ++g->submission.texture_creations;

    return image;
}

VkImageView attachment_view(Image& image) {
    // The attachment view is made once, on first use.
    if (image.attachment == VK_NULL_HANDLE) {
        image.attachment = make_view(image, 0, 1, image.aspect);
    }

    return image.attachment;
}

VkImageView sample_view(Image& image, int base, int top) {
    const auto range = sampled_range(image, base, top);
    const std::uint32_t key = range.first_mip | (range.first_mip + range.mip_count - 1) << 16;

    // Each mip range has one view, made the first time it is sampled.
    for (const auto& [k, view] : image.views) {
        // A view of this range was made already.
        if (k == key) {
            return view;
        }
    }

    const VkImageView view = make_view(
        image,
        range.first_mip,
        range.mip_count,
        static_cast<VkImageAspectFlags>(range.aspects),
        range.layer_count
    );
    image.views.emplace_back(key, view);

    return view;
}

namespace {

// How stage_pixels reads one row of GL's pixels and writes it in the image's format.
struct RowCopy {
    VkFormat to = VK_FORMAT_UNDEFINED;  // The image's format.
    int to_bytes = 4;                   // A texel's bytes in the image.
    int from_bytes = 4;                 // A texel's bytes in GL's pixels.
    bool float_rgba = false;            // True when GL's pixels are RGBA floats.
};

// Packs one texel of RGBA floats at `in` into `to`'s float format at `out`.
void pack_float_texel(VkFormat to, const std::uint8_t* in, std::uint8_t* out) {
    std::array<float, 4> rgba{};

    std::memcpy(rgba.data(), in, sizeof rgba);

    // B10G11R11: 6, 6 and 5 mantissa bits (documented: Vulkan spec).
    if (to == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
        const std::uint32_t packed = float_encoding::pack_small_float(rgba[0], 6, false)
                                     | (float_encoding::pack_small_float(rgba[1], 6, false) << 11)
                                     | (float_encoding::pack_small_float(rgba[2], 5, false) << 22);
        std::memcpy(out, &packed, sizeof packed);
    } else if (to == VK_FORMAT_R32G32_SFLOAT) {
        std::memcpy(out, rgba.data(), sizeof(float) * 2);
    } else {
        std::array<std::uint16_t, 4> packed{};

        // Each channel becomes a half float.
        for (unsigned c = 0; c < 4; ++c) {
            packed[c] =
                static_cast<std::uint16_t>(float_encoding::pack_small_float(rgba[c], 10, true));
        }

        std::memcpy(out, packed.data(), sizeof packed);
    }
}

// Writes one row of `width` texels from GL's pixels at `in` into the image's format at `out`.
void stage_row(const RowCopy& copy, const std::uint8_t* in, std::uint8_t* out, int width) {
    const auto texels = static_cast<std::size_t>(width);

    // Float RGBA is packed into the image's float format, texel by texel.
    if (copy.float_rgba
        && (copy.to == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || copy.to == VK_FORMAT_R32G32_SFLOAT
            || copy.to == VK_FORMAT_R16G16B16A16_SFLOAT)) {
        const std::size_t out_bytes = copy.to == VK_FORMAT_B10G11R11_UFLOAT_PACK32 ? 4 : 8;

        // Each texel is converted on its own.
        for (std::size_t x = 0; x < texels; ++x) {
            pack_float_texel(copy.to, in + x * 16, out + x * out_bytes);
        }
    } else if (copy.from_bytes == 3 && copy.to_bytes == 4) {
        // RGB bytes gain an opaque alpha.
        for (std::size_t x = 0; x < texels; ++x) {
            out[x * 4 + 0] = in[x * 3 + 0];
            out[x * 4 + 1] = in[x * 3 + 1];
            out[x * 4 + 2] = in[x * 3 + 2];
            out[x * 4 + 3] = 0xFF;
        }
    } else {
        std::memcpy(out, in, texels * static_cast<std::size_t>(copy.to_bytes));
    }
}

// How a row of GL's `format` and `type` is read into an image of format `to`.
RowCopy row_copy(const Format& to, GLenum format, GLenum type) {
    RowCopy copy{to.vk, to.bytes, to.bytes, format == GL_RGBA && type == GL_FLOAT};

    // GL_RGBA floats are read as 16 bytes a texel and packed below.
    if (copy.float_rgba) {
        copy.from_bytes = 16;
    }

    // GL_RGB bytes are read as 3 bytes a texel and given an alpha below.
    if (format == GL_RGB && type == GL_UNSIGNED_BYTE) {
        copy.from_bytes = 3;
    }

    return copy;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): internal API with six inputs, kept for its callers
Slice stage_pixels(
    const Format& to, int width, int height, GLenum format, GLenum type, const void* pixels
) {
    const RowCopy copy = row_copy(to, format, type);
    const int row_pixels = g->state.unpack_row_length > 0 ? g->state.unpack_row_length : width;
    const int align = std::max(g->state.unpack_alignment, 1);

    const std::size_t pitch =
        (static_cast<std::size_t>(row_pixels) * static_cast<std::size_t>(copy.from_bytes) + align
         - 1)
        / static_cast<std::size_t>(align) * static_cast<std::size_t>(align);
    const std::size_t row = static_cast<std::size_t>(width) * static_cast<std::size_t>(to.bytes);
    Slice s = texture_staging(static_cast<VkDeviceSize>(row * static_cast<std::size_t>(height)));

    // No room in the staging memory: the caller gets the empty slice.
    if (s.data == nullptr) {
        return s;
    }

    g->submission.texture_upload_bytes += row * static_cast<std::size_t>(height);
    const auto* src = static_cast<const std::uint8_t*>(pixels);

    // Each row is read at GL's unpack pitch and written tightly packed.
    for (int y = 0; y < height; ++y) {
        stage_row(
            copy,
            src + pitch * static_cast<std::size_t>(y),
            s.data + row * static_cast<std::size_t>(y),
            width
        );
    }

    return s;
}

// NOLINTNEXTLINE(readability-function-size): internal API with eight inputs, kept for its callers
void copy_to_image(
    VkCommandBuffer cmd,
    Image& image,
    const Slice& from,
    int level,
    int x,
    int y,
    int width,
    int height
) {
    VkBufferImageCopy copy{};

    copy.bufferOffset = from.offset;
    copy.imageSubresource = {image.aspect, static_cast<std::uint32_t>(level), 0, 1};
    copy.imageOffset = {x, y, 0};
    copy.imageExtent = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 1};
    GraphImmediateWork::upload_image(cmd, {from.buffer, from.offset, from.size}, image, copy);
    count_copy(copy.imageExtent.width, copy.imageExtent.height);
}

ImagePtr with_chain(const ImagePtr& old) {
    const int levels = full_chain(old->width, old->height);

    // The image already has every level: nothing to add.
    if (old->levels >= levels) {
        return old;
    }

    const Format f{old->format, old->aspect, 4};
    ImagePtr image = make_image(f, old->width, old->height, levels, old->samples, 0, old->layers);

    // Without the bigger image the old one stays as it is.
    if (!image) {
        return old;
    }

    VkCommandBuffer cmd = cmd_for(old.get());

    image->touched = old->touched;
    VkImageCopy copy{};

    copy.srcSubresource = {old->aspect, 0, 0, old->layers};
    copy.dstSubresource = {image->aspect, 0, 0, image->layers};
    copy.extent =
        {static_cast<std::uint32_t>(old->width), static_cast<std::uint32_t>(old->height), 1};
    GraphImmediateWork::copy_image(cmd, *old, *image, std::span{&copy, 1});
    count_copy(copy.extent.width, copy.extent.height);
    retire(old);

    return image;
}

void generate_mipmaps(Image& image) {
    auto owner = image.owner.lock();

    // The graph generates mips only for an image it owns through a shared pointer.
    if (!owner) {
        throw std::runtime_error("mipmap generation requires a graph-owned image");
    }

    const auto command = cmd_for(&image);

    GraphImmediateWork::generate_mipmaps(command, owner);
}

// ---- Samplers ----

namespace {

// The sampler for these parameters, made at its first use.
VkSampler sampler_made(const SamplerParams& p, bool integer) {
    const std::uint64_t key =
        static_cast<std::uint64_t>(p.min - 0x2600) | static_cast<std::uint64_t>(p.mag - 0x2600) << 8
        | static_cast<std::uint64_t>(wrap_of(p.wrap_s)) << 16
        | static_cast<std::uint64_t>(wrap_of(p.wrap_t)) << 20
        | static_cast<std::uint64_t>(std::clamp(p.anisotropy, 1.0f, 64.0f) * 4.0f) << 24
        | static_cast<std::uint64_t>(integer) << 40
        | static_cast<std::uint64_t>(std::lround(std::clamp(p.lod_bias, -8.0f, 8.0f) * 16) + 128)
              << 41;

    // Each sampler is made once for its key and kept for the context's life.
    for (const auto& [k, s] : g->vk_samplers) {
        // A sampler with this key was made before.
        if (k == key) {
            return s;
        }
    }

    const bool mipmapped = p.min != GL_NEAREST && p.min != GL_LINEAR;
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};

    // An integer texture is read with nearest filtering only.
    info.magFilter = integer ? VK_FILTER_NEAREST : filter_of(p.mag);
    info.minFilter = integer ? VK_FILTER_NEAREST : filter_of(p.min);
    info.mipmapMode = p.min == wgl::GL_LINEAR_MIPMAP_NEAREST
                              || p.min == wgl::GL_NEAREST_MIPMAP_NEAREST || !mipmapped
                          ? VK_SAMPLER_MIPMAP_MODE_NEAREST
                          : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.addressModeU = wrap_of(p.wrap_s);
    info.addressModeV = wrap_of(p.wrap_t);
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.minLod = 0.0f;
    const float max_bias = g->properties.limits.maxSamplerLodBias;

    info.mipLodBias = std::clamp(p.lod_bias, -max_bias, max_bias);
    // GL's NEAREST and LINEAR minification read the base level only.
    info.maxLod = mipmapped ? VK_LOD_CLAMP_NONE : 0.25f;

    // Anisotropy only where the device has it, on mipmapped float textures.
    if (p.anisotropy > 1.0f && g->features.samplerAnisotropy && mipmapped && !integer) {
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = std::min(p.anisotropy, g->properties.limits.maxSamplerAnisotropy);
    }

    VkSampler sampler = VK_NULL_HANDLE;

    check(vkCreateSampler(g->device, &info, nullptr, &sampler), "a sampler");
    g->vk_samplers.emplace_back(key, sampler);

    return sampler;
}

}  // namespace

VkSampler sampler_for(const SamplerParams& p, bool integer) {
    // The last few samplers asked for are kept for a quick match.
    for (const auto& hit : g->sampler_hits) {
        // The same parameters gave this sampler before.
        if (hit.sampler != VK_NULL_HANDLE && hit.integer == integer && hit.params == p) {
            return hit.sampler;
        }
    }

    const VkSampler sampler = sampler_made(p, integer);

    g->sampler_hits[g->sampler_hit_next] = {p, integer, sampler};
    g->sampler_hit_next = (g->sampler_hit_next + 1) % g->sampler_hits.size();

    return sampler;
}

// ---- Buffers on the GPU ----

namespace {

namespace render_opt = renderer::render_opt;

// The smallest static buffer given device memory at its first draw: below it, the copy and its
// barrier cost more than drawing from the ring for a few frames saves.
constexpr VkDeviceSize kResidentBytes = VkDeviceSize{64} * 1024;

// What a buffer's own copy may be used as: every way a draw or a texel view binds a GL buffer,
// and the source of a copy (into an image, and the read-back of buffer_bytes).
constexpr VkBufferUsageFlags kOwnUsage =
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
    | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
    | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
    | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

// Works out, once, which memory a static buffer's own copy goes into (StaticMemory).
const StaticMemory& static_memory_of() {
    StaticMemory& memory = g->static_memory;

    // The device's memory does not change while it is open.
    if (memory.known) {
        return memory;
    }

    VkPhysicalDeviceMemoryProperties properties{};

    vkGetPhysicalDeviceMemoryProperties(g->physical, &properties);
    std::uint32_t largest = 0;
    VkDeviceSize largest_size = 0;

    // The largest device-local heap: where a discrete GPU keeps its own memory.
    for (std::uint32_t heap = 0; heap < properties.memoryHeapCount; ++heap) {
        const VkMemoryHeap& h = properties.memoryHeaps[heap];

        // A bigger device-local heap than any before it.
        if ((h.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 && h.size > largest_size) {
            largest = heap;
            largest_size = h.size;
        }
    }

    constexpr VkMemoryPropertyFlags kMapped =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    // Each type: mapped device memory on that heap, or device memory the host cannot see.
    for (std::uint32_t type = 0; type < properties.memoryTypeCount; ++type) {
        const VkMemoryType& t = properties.memoryTypes[type];
        const bool device = (t.propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;

        // Device memory the host maps, on the device's main heap.
        if (device && (t.propertyFlags & kMapped) == kMapped && t.heapIndex == largest) {
            memory.mappable = true;
        }

        // Device memory the host cannot see, which only a copy on the GPU fills.
        if (device && (t.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0) {
            memory.device_only_types |= 1u << type;
        }
    }

    memory.known = true;

    return memory;
}

// True when buffer `b` goes into device memory at its first draw and lets its mirror go: a
// static buffer of kResidentBytes or more, filled by glBufferData alone, not GPU-written.
bool goes_resident(const Buffer& b) {
    return render_opt::enabled(render_opt::Opt::StaticBuffersDeviceLocal) && b.static_hint
           && !b.storage && !b.rewritten && b.size >= kResidentBytes;
}

// A host-visible buffer of `size` bytes for `usage`, mapped, from VMA; false when it cannot be
// made (logged as `what`).
bool make_host_buffer(
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    VmaAllocationCreateFlags access,
    const char* what,
    Chunk& out
) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = size;
    info.usage = usage;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO;
    alloc.flags = access | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo got{};

    // No buffer: the caller goes on without what it wanted it for.
    if (!check(
            vmaCreateBuffer(g->allocator, &info, &alloc, &out.buffer, &out.allocation, &got), what
        )) {
        return false;
    }

    out.mapped = static_cast<std::uint8_t*>(got.pMappedData);
    out.size = size;

    return true;
}

// A buffer's own copy in device memory, as VMA made it.
struct OwnBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;    // The buffer.
    VmaAllocation allocation = nullptr;  // Its memory.
    VmaAllocationInfo got{};             // Where it is mapped, when it is.
};

// Makes `size` bytes of device memory for a buffer's own copy: device-only when `staged`, else
// one allocation the host writes. False when there is none.
bool allocate_own(VkDeviceSize size, bool staged, const StaticMemory& memory, OwnBuffer& out) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = size;
    info.usage = kOwnUsage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    // Device-only memory, filled by the GPU; or one allocation the host writes.
    if (staged) {
        alloc.memoryTypeBits = memory.device_only_types;
    } else {
        alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                      | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        alloc.requiredFlags =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }

    return vmaCreateBuffer(g->allocator, &info, &alloc, &out.buffer, &out.allocation, &out.got)
           == VK_SUCCESS;
}

// Fills `own` with buffer `b`'s data: through `staging` by the GPU when `staged`, else in place.
void fill_own(Buffer& b, const OwnBuffer& own, const Chunk& staging, bool staged) {
    const VkDeviceSize size = b.size;

    // Filled through the staging buffer by the GPU, or written in place.
    if (staged) {
        std::memcpy(staging.mapped, b.data.data(), b.data.size());
        const VkBufferCopy region{0, 0, size};

        GraphImmediateWork::copy_buffer(
            upload_cmd(), {staging.buffer, 0, size}, {own.buffer, 0, size}, region, true
        );
        note_buffer_write();
        defer([staging] { vmaDestroyBuffer(g->allocator, staging.buffer, staging.allocation); });
        b.staged = staging.mapped;
        b.staged_recording = g->recording;
    } else {
        std::memcpy(own.got.pMappedData, b.data.data(), b.data.size());
    }
}

// Makes `own` buffer `b`'s copy in place of the one it had; `mapped` is where the host writes it,
// null when it cannot.
void replace_own(Buffer& b, const OwnBuffer& own, std::uint8_t* mapped) {
    // The copy it replaces may still be drawn from by this frame.
    if (b.own != VK_NULL_HANDLE) {
        g->owned_buffer_writable.erase(b.own);
        g->buffer_visibility.erase(b.own);
        defer([old = b.own, old_allocation = b.own_allocation] {
            vmaDestroyBuffer(g->allocator, old, old_allocation);
        });
    }

    b.own = own.buffer;
    g->owned_buffer_writable.emplace(own.buffer, b.storage);
    b.own_allocation = own.allocation;
    b.own_version = b.version;
    b.own_mapped = mapped;
}

// A copy of its own for buffer `b`, filled with its data, which stays where it is; false when
// there is no memory for it.
bool make_own_copy(Buffer& b) {
    const VkDeviceSize size = b.size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = size;
    info.usage = kOwnUsage;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    alloc.flags =
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    alloc.requiredFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    OwnBuffer own;

    // Without the buffer, the caller takes the ring.
    if (vmaCreateBuffer(g->allocator, &info, &alloc, &own.buffer, &own.allocation, &own.got)
        != VK_SUCCESS) {
        return false;
    }

    std::memcpy(own.got.pMappedData, buffer_bytes(b).data(), size);
    VkMemoryPropertyFlags memory = 0;

    vmaGetAllocationMemoryProperties(g->allocator, own.allocation, &memory);

    // In memory the host can see, which a discrete GPU without resizable BAR reads over the bus
    // at each draw (docs/port/RENDER_PERF.md).
    if ((memory & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0) {
        g->submission.buffer_static_bytes_host_visible += size;
    }

    replace_own(b, own, static_cast<std::uint8_t*>(own.got.pMappedData));

    return true;
}

// Gives buffer `b` a copy of its own in device memory, filled with its data: one mapped
// allocation where device memory is mappable (StaticMemory), else device-only memory filled by a
// copy from a staging buffer in this recording's `upload`, which runs before `main` draws. Lets
// the mirror go unless something keeps it. False when Vulkan cannot make it.
bool make_resident(Buffer& b) {
    const StaticMemory& memory = static_memory_of();
    const bool force = render_opt::enabled(render_opt::Opt::StaticBuffersForceStaging);
    const bool staged = memory.device_only_types != 0 && (!memory.mappable || force);
    const VkDeviceSize size = b.size;
    OwnBuffer own;

    // No device memory: the caller takes the ring or the older path.
    if (!allocate_own(size, staged, memory, own)) {
        return false;
    }

    Chunk staging;

    // The staging buffer, without which device-only memory cannot be filled.
    if (staged
        && !make_host_buffer(
            size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
            "a staging buffer",
            staging
        )) {
        vmaDestroyBuffer(g->allocator, own.buffer, own.allocation);
        return false;
    }

    VkMemoryPropertyFlags flags = 0;

    vmaGetAllocationMemoryProperties(g->allocator, own.allocation, &flags);

    // In memory the host can see, which a discrete GPU without resizable BAR reads over the bus.
    if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0) {
        g->submission.buffer_static_bytes_host_visible += size;
    }

    fill_own(b, own, staging, staged);
    replace_own(b, own, staged ? nullptr : static_cast<std::uint8_t*>(own.got.pMappedData));

    // The mirror goes, unless a uniform block or the CPU reads it.
    if (!b.keep_mirror) {
        g->submission.cpu_mirror_bytes -= b.data.size();
        std::vector<std::uint8_t>().swap(b.data);
        b.mirror_freed = true;
    }

    return true;
}

// Queues a private read-back only after recording succeeds, and never waits for a failed submit.
bool copy_read_back(
    const Buffer& buffer, const Chunk& staging, VkCommandBuffer command, VkFence fence
) {
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};

    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    // A command buffer that cannot begin cannot read anything back.
    if (!check(vkBeginCommandBuffer(command, &begin), "begin buffer read-back")) {
        return false;
    }

    // The staging copy that filled `own` was submitted earlier: this waits for its write.
    VkMemoryBarrier filled{VK_STRUCTURE_TYPE_MEMORY_BARRIER};

    filled.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    filled.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    NativeCommandEncoder{command}.pipeline_barrier(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        1,
        &filled,
        0,
        nullptr,
        0,
        nullptr
    );
    count_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, "read back");
    const VkBufferCopy region{0, 0, buffer.size};

    GraphImmediateWork::copy_buffer(
        command, {buffer.own, 0, buffer.size}, {staging.buffer, 0, staging.size}, region
    );

    // A command buffer that cannot end cannot be submitted.
    if (!check(vkEndCommandBuffer(command), "end buffer read-back")) {
        return false;
    }

    renderer::graph::SubmissionGraph scheduler;

    scheduler.add_stream({"buffer readback", std::bit_cast<std::uint64_t>(command)});
    const auto schedule = scheduler.compile();

    // Nothing submitted means nothing to wait for.
    if (!schedule
        || !check(submit_graph_queue(g->queue, *schedule, fence), "submit buffer read-back")) {
        return false;
    }

    ++g->submission.submits;
    ++g->measures.flushes;
    return check(
               vkWaitForFences(g->device, 1, &fence, VK_TRUE, UINT64_MAX),
               "wait for buffer read-back"
           )
           && check(
               vmaInvalidateAllocation(g->allocator, staging.allocation, 0, VK_WHOLE_SIZE),
               "invalidate buffer read-back"
           );
}

// Reads buffer `b`'s own copy in device-only memory into `out` (b.size bytes): a command buffer
// of its own copies it to a mapped buffer, after a barrier that orders it behind every transfer
// submitted before, and the CPU waits for it. The frame's command buffers are not touched.
void read_back(const Buffer& b, std::uint8_t* out) {
    Chunk readback;

    // Nothing to read into: the bytes stay zero, as the log says.
    if (!make_host_buffer(
            b.size,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
            "a buffer read-back",
            readback
        )) {
        return;
    }

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};

    pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool_info.queueFamilyIndex = g->family;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cmd_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};

    cmd_info.commandBufferCount = 1;
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    bool made = check(vkCreateCommandPool(g->device, &pool_info, nullptr, &pool), "a pool");

    cmd_info.commandPool = pool;
    made = made && check(vkAllocateCommandBuffers(g->device, &cmd_info, &cmd), "a read-back");
    made = made && check(vkCreateFence(g->device, &fence_info, nullptr, &fence), "a fence");

    // Failed recording or submission cannot make the staging bytes readable.
    made = made && copy_read_back(b, readback, cmd, fence);

    // The bytes are copied out only when the read-back ran.
    if (made) {
        std::memcpy(out, readback.mapped, b.size);
    }

    vkDestroyFence(g->device, fence, nullptr);
    vkDestroyCommandPool(g->device, pool, nullptr);
    vmaDestroyBuffer(g->allocator, readback.buffer, readback.allocation);
}

}  // namespace

BufferRef dummy_buffer_ref() {
    return {g->dummy_buffer, 0, 256};
}

BufferRef resolve(Buffer& b, bool persistent) {
    // An empty buffer binds the dummy buffer instead.
    if (b.size == 0) {
        return dummy_buffer_ref();
    }

    const VkDeviceSize size = b.size;

    // A buffer's own copy that is up to date is used as it is.
    if (persistent && b.own != VK_NULL_HANDLE && b.own_version == b.version) {
        return {b.own, 0, size};
    }

    // A ring copy made this frame and still current is used again, unless the buffer is storage,
    // which needs a copy of its own.
    if (!b.storage && b.gpu != VK_NULL_HANDLE && b.gpu_frame == g->frame_count
        && b.gpu_version == b.version) {
        return {b.gpu, b.gpu_offset, size};
    }

    // A large static buffer: into device memory at its first draw, instead of the ring for three.
    if (persistent && goes_resident(b) && make_resident(b)) {
        return {b.own, 0, size};
    }

    // Unchanged for a few frames: a copy of its own, which stays where it is; without memory for
    // it, the ring copy below.
    if ((b.storage || (persistent && g->frame_count >= b.changed_frame + 3 && size >= 4096))
        && make_own_copy(b)) {
        return {b.own, 0, size};
    }

    const Slice s = ring_copy(buffer_bytes(b).data(), size);

    b.gpu = s.buffer;
    b.gpu_offset = s.offset;
    b.gpu_version = b.version;
    b.gpu_frame = g->frame_count;

    return {s.buffer, s.offset, size};
}

const std::vector<std::uint8_t>& buffer_bytes(Buffer& b) {
    // The mirror is there: nothing to read back.
    if (!b.mirror_freed) {
        return b.data;
    }

    b.data.assign(b.size, 0);
    g->submission.buffer_mirror_restore_bytes += b.size;

    // Mapped memory, the staging copy this recording has not submitted yet, or a read-back.
    if (b.own_mapped != nullptr) {
        std::memcpy(b.data.data(), b.own_mapped, b.size);
    } else if (b.staged != nullptr && b.staged_recording == g->recording) {
        std::memcpy(b.data.data(), b.staged, b.size);
    } else {
        read_back(b, b.data.data());
    }

    g->submission.cpu_mirror_bytes += b.data.size();
    b.mirror_freed = false;
    b.keep_mirror = true;

    return b.data;
}

void forget_views(Buffer& b) {
    // Each view is destroyed once the frame that may use it is done.
    for (const Buffer::View& v : b.views) {
        defer([view = v.view] { vkDestroyBufferView(g->device, view, nullptr); });
    }

    b.views.clear();
}

namespace {

// A texel view's format and texel bytes for GL format `gl_format`; R32UI unless one of these.
std::pair<VkFormat, int> texel_format(GLenum gl_format) {
    // The view's format and texel size follow the GL format.
    if (gl_format == wgl::GL_RGBA32UI) {
        return {VK_FORMAT_R32G32B32A32_UINT, 16};
    }

    // Float RGBA.
    if (gl_format == wgl::GL_RGBA32F) {
        return {VK_FORMAT_R32G32B32A32_SFLOAT, 16};
    }

    // Compute writes packed UNORM bytes; material shaders read RGBA8.
    if (gl_format == GL_RGBA8) {
        return {VK_FORMAT_R8G8B8A8_UNORM, 4};
    }

    // GTAO's min/max depth hierarchy stores two FP32 bounds per cell.
    if (gl_format == GL_RG32F) {
        return {VK_FORMAT_R32G32_SFLOAT, 8};
    }

    return {VK_FORMAT_R32_UINT, 4};
}

}  // namespace

VkBufferView texel_view(GLuint name, GLenum gl_format, VkBufferView fallback) {
    const auto [format, texel] = texel_format(gl_format);

    Buffer* b = g->buffers.find(name);

    // No buffer, or too small for one texel: the caller's fallback view.
    if (b == nullptr || b->size < static_cast<std::size_t>(texel)) {
        return fallback;
    }

    // A buffer's views are dropped once a frame, as the buffer they point at may have moved.
    if (b->views_frame != g->frame_count) {
        forget_views(*b);
        b->views_frame = g->frame_count;
    }

    const BufferRef r = resolve(*b);

    // The views made this frame are looked through first.
    for (const Buffer::View& v : b->views) {
        // A view of the same format, buffer and offset was made before.
        if (v.format == format && v.buffer == r.buffer && v.offset == r.offset) {
            return v.view;
        }
    }

    VkBufferViewCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};

    info.buffer = r.buffer;
    info.format = format;
    info.offset = r.offset;
    const VkDeviceSize most =
        static_cast<VkDeviceSize>(g->properties.limits.maxTexelBufferElements) * texel;
    info.range = std::min<VkDeviceSize>(r.size / texel * texel, most);
    VkBufferView view = VK_NULL_HANDLE;

    // No view: the caller's fallback.
    if (!check(vkCreateBufferView(g->device, &info, nullptr, &view), "a buffer view")) {
        return fallback;
    }

    b->views.push_back({format, r.buffer, r.offset, view});

    return view;
}

VkDeviceSize buffer_image_bytes(const Image& image) {
    unsigned texel_bytes = 0;

    // These are the colour formats supported by the renderer's compute-output copy contract.
    if (image.format == VK_FORMAT_R8G8B8A8_UNORM) {
        texel_bytes = 4;
    } else if (image.format == VK_FORMAT_R32G32_SFLOAT) {
        texel_bytes = 8;
    } else if (image.format == VK_FORMAT_R32G32B32A32_SFLOAT) {
        texel_bytes = 16;
    } else {
        return 0;
    }

    // These copies address the complete base level of single-sample colour images.
    if (image.width <= 0 || image.height <= 0 || image.samples != VK_SAMPLE_COUNT_1_BIT) {
        return 0;
    }

    return static_cast<VkDeviceSize>(image.width) * static_cast<VkDeviceSize>(image.height)
           * texel_bytes;
}

void record_buffer_image_copy(const BufferRef& source, Image& destination) {
    VkBufferImageCopy copy{};

    copy.bufferOffset = source.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent =
        {static_cast<unsigned>(destination.width), static_cast<unsigned>(destination.height), 1};
    GraphImmediateWork::upload_image(frame().main, source, destination, copy);
    count_copy(static_cast<unsigned>(destination.width), static_cast<unsigned>(destination.height));
    destination.discarded = 0;
    destination.touched = g->recording;
}

}  // namespace openrac::vkgl::detail

namespace openrac::vkgl {
using namespace detail;

bool device_only_memory() {
    return g != nullptr && static_memory_of().device_only_types != 0;
}

namespace {

// Records the copy of `bytes` of buffer `b` into `image` in the graph pass being recorded; false
// when the buffer has no GPU copy big enough.
bool copy_in_pass(Buffer& b, Image& image, VkDeviceSize bytes) {
    // A copy issued inside a declared pass must fit that pass's image and buffer ranges.
    const auto source = resolve(b);

    // The buffer has no GPU copy big enough.
    if (!source.buffer || source.size < bytes) {
        return false;
    }

    record_buffer_image_copy({source.buffer, source.offset, bytes}, image);

    return true;
}

// Runs a graph that copies `bytes` of GL buffer `buffer` into texture `texture` and exports it
// to the shaders that sample it; false when the graph could not run.
bool copy_through_graph(unsigned buffer, unsigned texture, VkDeviceSize bytes) {
    namespace graph = renderer::graph;
    GraphExecution execution;
    const auto source = execution.read_buffer("compute output", buffer, graph::Stage::Transfer);
    const auto output = execution.import_image("sampled output", texture);

    // Either side could not be brought into the graph.
    if (!source || !output) {
        return false;
    }

    graph::CommandBuffer commands;

    commands.copy_buffer_to_image(source->buffer, {source->range.offset, bytes}, *output);
    auto transfer = commands.declarations("buffer to texture");
    auto sampled = execution.make_pass("sample compute output");

    graph::shader_read_export(
        sampled,
        transfer,
        graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader
    );
    sampled.buffers.clear();

    // The copy's pass could not be added.
    if (!execution.add_pass(std::move(transfer), std::move(commands))) {
        return false;
    }

    execution.add_pass(std::move(sampled));

    // The graph did not run.
    if (!execution.run()) {
        return false;
    }

    return true;
}

// Lets a later dispatch overwrite the scratch buffer once the copy has read it.
void release_copy_source() {
    NativeCommandEncoder{frame().main}.pipeline_barrier(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        0,
        nullptr
    );
    count_barrier(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        "buffer to texture done"
    );
}

}  // namespace

// Make compute output visible to subsequent sampled texture reads.
bool copy_buffer_to_texture(
    unsigned buffer, unsigned texture, int width, int height, bool reuse_source
) {
    // No context, or no picture to copy.
    if (!g || width <= 0 || height <= 0) {
        return false;
    }

    auto* b = g->buffers.find(buffer);
    auto* t = g->textures.find(texture);

    // The buffer or the texture does not exist, or has no image.
    if (!b || !t || !t->image) {
        return false;
    }

    const VkDeviceSize bytes = buffer_image_bytes(*t->image);

    // The image's format, size and the buffer's size must all fit the copy.
    if (!bytes || t->image->width != width || t->image->height != height || b->size < bytes) {
        return false;
    }

    // Inside a graph pipeline the copy is recorded into the current pass.
    if (graph_pipeline_active()) {
        return copy_in_pass(*b, *t->image, bytes);
    }

    // The copy's graph did not run.
    if (!copy_through_graph(buffer, texture, bytes)) {
        return false;
    }

    // A later dispatch can overwrite the scratch buffer once this copy has read it.
    if (reuse_source) {
        release_copy_source();
    }

    return true;
}

Native native() {
    Native n;

    // With no context every handle stays null.
    if (g) {
        n.instance = g->instance;
        n.physical_device = g->physical;
        n.device = g->device;
        n.queue = g->queue;
        n.queue_family = g->family;
        n.queue_index = 0;
        n.get_instance_proc_addr = reinterpret_cast<void*>(vkGetInstanceProcAddr);
    }

    return n;
}

namespace {

// Moves outside image `dst` from the owner's layout `kept` into a copy's, in `cmd`; returns the
// barrier, for giving it back.
VkImageMemoryBarrier borrow_external(VkCommandBuffer cmd, VkImage dst, VkImageLayout kept) {
    VkImageMemoryBarrier into{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};

    into.srcAccessMask = 0;
    into.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    into.oldLayout = kept;
    into.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    into.srcQueueFamilyIndex = into.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    into.image = dst;
    into.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    NativeCommandEncoder{cmd}.pipeline_barrier(
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &into
    );
    count_barrier(
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, "copy to image"
    );

    return into;
}

// Gives the outside image `into` borrowed back in the owner's layout, in `cmd`.
void give_back_external(VkCommandBuffer cmd, const VkImageMemoryBarrier& into) {
    VkImageMemoryBarrier back = into;

    back.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    back.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    back.newLayout = into.oldLayout;
    NativeCommandEncoder{cmd}.pipeline_barrier(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &back
    );
    count_barrier(
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, "copy to image done"
    );
}

// Copies `source` as its bytes are into outside image `dst`, in `cmd`; false when the graph
// rejects the copy.
bool copy_into_external(VkCommandBuffer cmd, Image& source, VkImage dst) {
    // The bytes as they are: an sRGB image gets the picture as the window shows it.
    VkImageCopy copy{};
    const auto width = static_cast<std::uint32_t>(source.width);
    const auto height = static_cast<std::uint32_t>(source.height);

    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {width, height, 1};
    Image external;

    external.image = dst;
    external.format = source.format;
    external.width = source.width;
    external.height = source.height;
    external.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

    // The graph throws when it rejects the copy; the caller gives the layout back either way.
    try {
        GraphImmediateWork::copy_image(cmd, source, external, std::span{&copy, 1});
        count_copy(width, height);
        return true;
    } catch (const std::runtime_error&) {
        return false;
    }
}

}  // namespace

bool copy_to_image(unsigned texture, void* image, std::uint32_t layout, int width, int height) {
    // No context, or nothing to copy into.
    if (!g || image == nullptr || width <= 0 || height <= 0) {
        return false;
    }

    auto* t = g->textures.find(texture);

    // The texture must be an RGBA8 colour image of the given size.
    if (!t || !t->image || t->image->width != width || t->image->height != height
        || t->image->format != VK_FORMAT_R8G8B8A8_UNORM
        || t->image->aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
        return false;
    }

    Image& source = *t->image;
    // The outside image is not the backend's: its layout is the owner's, given and given back.
    const auto dst = static_cast<VkImage>(image);

    // An image cannot be copied onto itself.
    if (dst == source.image) {
        return false;
    }

    const VkCommandBuffer cmd = cmd_for(&source, true);
    const VkImageMemoryBarrier into = borrow_external(cmd, dst, static_cast<VkImageLayout>(layout));
    const bool copied = copy_into_external(cmd, source, dst);

    give_back_external(cmd, into);

    return copied;
}

}  // namespace openrac::vkgl
