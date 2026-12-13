// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The probe lighting (probe_lighting.h): loads the baked probes, uploads them, and binds them for
// the world's shaders.

#include "enhanced/viewer/probe_lighting.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <functional>
#include <future>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "common/env.h"
#include "common/json.h"
#include "common/log.h"
#include "common/stats.h"
#include "enhanced/lighting/probe_depth.h"
#include "enhanced/renderer/local_lights.h"
#include "enhanced/tools/baker/sources/activation.h"
#include "enhanced/tools/baker/sources/probe_fingerprint.h"
#include "enhanced/viewer/early_lighting.h"
#include "enhanced/viewer/probe_texture_upload.h"
#include "enhanced/viewer/shader_sources.h"
#include "enhanced_viewer_shaders.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"

#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif
#include "renderer_shaders.h"

namespace openrac::lighting {
using namespace openrac::gl;

namespace {

struct ProbeTextureFormat {
    GLenum internal, source, type;
};

constexpr ProbeTextureFormat kProbeFormats[] = {
    {GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV},
    {GL_RG32F, GL_RG, GL_FLOAT},
    {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT},
    {GL_RG32F, GL_RG, GL_FLOAT},
    {GL_RGBA32F, GL_RGBA, GL_FLOAT},
};
// Caps dense probe textures independently of the device's maximum atlas dimensions.
constexpr std::size_t kDenseResidencyBudget = 256ull * 1024 * 1024;
constexpr unsigned kFirstUnit = 3;
// Stored layout and device capability select one of these upload/sampling modes.
constexpr std::array<const char*, 5> kProbeDepthNames{
    "RG32F moments",
    "decoded ASTC moments",
    "ASTC 4x4 mean/spread",
    "RG8 mean/spread",
    "RG16 UNORM mean/spread"
};
// The final two units are reserved for compressed depth spread and FP32 ranges.
constexpr std::array<unsigned, 5> kProbeUnits{3, 4, 5, 30, 31};

// Shader::uniform caches by name address. Keep each array element's name stable across draws.
template <std::size_t N>
constexpr auto dense_uniform_names(const char (&base)[N]) {
    static_assert(kDenseProbeSlots <= 10);
    std::array<std::array<char, N + 3>, kDenseProbeSlots> names{};

    // Each dense slot's uniform name is the base name with its slot number.
    for (unsigned slot = 0; slot < names.size(); ++slot) {
        auto& name = names[slot];

        std::copy_n(base, N - 1, name.begin());
        name[N - 1] = '[';
        name[N] = static_cast<char>('0' + slot);
        name[N + 1] = ']';
    }

    return names;
}

constexpr auto kDenseWeight = dense_uniform_names("probe_dense_weight");
constexpr auto kDenseFrame = dense_uniform_names("probe_dense_frame");
constexpr auto kDenseOrigin = dense_uniform_names("probe_dense_origin");
constexpr auto kDenseSpacing = dense_uniform_names("probe_dense_spacing");
constexpr auto kDenseDimensions = dense_uniform_names("probe_dense_dimensions");
constexpr auto kDenseOffset = dense_uniform_names("probe_dense_offset");

// Selects the native scalar width while preserving legacy moment and irradiance uploads.
ProbeTextureFormat upload_format(unsigned plane, int depth_mode) {
    // Only interleaved native depth formats change the original upload contract.
    if (plane != 1 || depth_mode < 3) {
        return kProbeFormats[plane];
    }

    // Sixteen-bit channels use the same gather path as legacy eight-bit channels.
    if (depth_mode == 4) {
        return {GL_RG16, GL_RG, GL_UNSIGNED_SHORT};
    }

    return {GL_RG8, GL_RG, GL_UNSIGNED_BYTE};
}

std::span<const std::uint8_t> probe_plane(
    const ProbeVolume& volume, unsigned map, int depth_mode, std::vector<Float2>& decoded
) {
    // ASTC depth on a device without ASTC LDR is decoded to plain moments first.
    if (map == 1 && depth_mode == 1) {
        decoded = decode_probe_depth_moment_atlas(volume);
        return {
            reinterpret_cast<const std::uint8_t*>(decoded.data()), decoded.size() * sizeof(Float2)
        };
    }

    return volume.gpu_plane(map);
}

// Where a baked plane goes in the atlas.
struct PlanePlacement {
    std::size_t offset;         // First atlas tile of the plane.
    std::size_t baked_rows;     // Rows of tiles the plane was baked with.
    std::size_t rows_per_tile;  // Pixel lines (or block lines) in one tile.
    std::size_t atlas_tiles_x;  // Tiles in one atlas row.
};

// Returns the colour of a probe's sphere: invalid, relocated, dense (`region` 0 or more) or sparse.
lighting::Float3 sphere_colour(bool valid, bool relocated, int region) {
    // Invalid probes are magenta.
    if (!valid) {
        return {1, 0.05f, 0.7f};
    }

    // Relocated probes are orange.
    if (relocated) {
        return {1, 0.6f, 0.05f};
    }

    // Dense probes are green; sparse ones blue.
    return region >= 0 ? lighting::Float3{0.15f, 1.0f, 0.3f} : lighting::Float3{0.05f, 0.85f, 1};
}

// Returns the side of a map's blocks in texels: 4 for ASTC depth, the colour format's block for
// compressed colour, else 1.
unsigned map_block(
    bool compressed_depth, bool compressed_colour, lighting::ProbeTextureFormat colour_format
) {
    // Compressed depth is ASTC 4x4.
    if (compressed_depth) {
        return 4;
    }

    return compressed_colour ? probe_texture_block(colour_format) : 1;
}

// A baked tile row can be one of several horizontal segments in the resident atlas.
void pack_probe_plane(
    std::span<std::uint8_t> atlas, std::span<const std::uint8_t> plane, PlanePlacement place
) {
    const auto [offset, baked_rows, rows_per_tile, atlas_tiles_x] = place;
    const auto row_bytes = plane.size() / (baked_rows * rows_per_tile);
    const auto tile_bytes = row_bytes / kProbeAtlasTilesX;
    const auto pitch = atlas_tiles_x * tile_bytes;

    // Copy each baked row of tiles into its place in the atlas.
    for (std::size_t row = 0; row < baked_rows; ++row) {
        const auto tile = offset + row * kProbeAtlasTilesX;
        const auto y = tile / atlas_tiles_x * rows_per_tile;
        const auto x = tile % atlas_tiles_x * tile_bytes;

        // Copy the tile row's pixel lines one by one.
        for (std::size_t line = 0; line < rows_per_tile; ++line) {
            const auto src = (row * rows_per_tile + line) * row_bytes;
            const auto dst = (y + line) * pitch + x;

            std::memcpy(atlas.data() + dst, plane.data() + src, row_bytes);
        }
    }
}

// Returns the value `var` was set to, or the empty string when it is unset: the probe GI's reads
// take the two alike.
std::string environment(env::Var var) {
    return std::string(env::value(var).value_or(std::string_view{}));
}

unsigned rays_from_environment() {
    const auto value = environment(env::Var::ProbeRays);

    // Without OPENRAC_PROBE_RAYS the bake uses 1024 rays per probe.
    if (value.empty()) {
        return 1024;
    }

    const std::string_view text(value);
    unsigned result = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);

    // The value must be a whole number of at least 16.
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || result < 16) {
        throw std::runtime_error("invalid OPENRAC_PROBE_RAYS");
    }

    return result;
}
}  // namespace

std::string probe_shader_source(std::string source) {
    return shader_sources::probe_shader_source(
        std::move(source), shader_sources::runtime_options()
    );
}

std::string probe_mesh_fragment(std::string source) {
    return shader_sources::probe_mesh_fragment(
        std::move(source), shader_sources::runtime_options()
    );
}

std::string probe_early_fragment(std::string source) {
    return shader_sources::probe_early_fragment(
        std::move(source), shader_sources::runtime_options()
    );
}

bool ProbeLighting::upload(
    const lighting::ProbeVolume& volume, std::string& error, const lighting::ProbeVolume* dense
) {
    std::vector<lighting::ProbeVolume> regions;

    // The dense volume, when there is one, is the only region.
    if (dense) {
        regions.push_back(*dense);
    }

    // A failed region upload fails the upload.
    if (!upload_regions(volume, std::move(regions), error)) {
        return false;
    }

    // An explicit dense pair starts fully active until the first camera update.
    if (dense) {
        m_selector.slots[0] = {0, 1};
        upload_region(0, 0);
    }

    return true;
}

struct ProbeLighting::AtlasUpload {
    GLenum colour_internal = 0;        // Texture format of the irradiance map.
    unsigned side = 0;                 // Texels across one probe, gutters included.
    std::size_t rows = 0;              // Rows of probe tiles.
    unsigned width = 0;                // Width in texels.
    std::vector<std::uint8_t> pixels;  // The map being packed.
    std::vector<Float2> decoded;       // ASTC depth decoded on devices without ASTC.
};

bool ProbeLighting::upload_regions(
    const lighting::ProbeVolume& volume,
    std::vector<lighting::ProbeVolume> regions,
    std::string& error
) {
    release();

    // Probe lighting needs enhanced rendering.
    if (!enhanced_rendering_available()) {
        error = "Probe lighting requires an enhanced rendering build and Vulkan";
        return false;
    }

    // A bad bake is reported as the upload's error.
    try {
        volume.validate();
        GLint limit = 0;

        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);

        // A device without texture capacity cannot hold the atlas.
        if (limit <= 0) {
            throw std::runtime_error("no probe texture capacity");
        }

        AtlasUpload atlas;

        atlas.colour_internal = lighting::probe_texture_internal(volume.colour_format);
        choose_depth_mode(volume);
        const auto total_regions = adopt_regions(volume, std::move(regions));

        atlas.side = volume.grid.map_resolution + 2;
        const auto probe_bytes = choose_residency(volume, atlas.side, total_regions);

        require_gpu_data(volume);
        atlas.rows = size_atlas(volume, atlas.side, total_regions, limit);
        atlas.width = m_atlas_tiles_x * atlas.side;
        upload_maps(volume, atlas);
        m_grid = volume.grid;
        seed_early_ambient(volume);
        m_sparse_capacity = volume.atlas_capacity();
        report_upload(volume, atlas, probe_bytes);
        list_spheres(volume);

        return true;
#if defined(OPENRAC_VULKAN)
    } catch (const vkgl::RecordingFailure&) {
        throw;
#endif
    } catch (const std::exception& why) {
        error = why.what();
        release();
        return false;
    }
}

void ProbeLighting::require_gpu_data(const lighting::ProbeVolume& volume) const {
    // Only GPU-ready bakes can be uploaded.
    if (volume.gpu_bytes.empty()) {
        throw std::runtime_error("probe upload requires GPU-ready baked data");
    }

    // Every dense region must be GPU-ready too.
    for (const auto& region : m_regions) {
        // A region without GPU data cannot be uploaded.
        if (region.gpu_bytes.empty()) {
            throw std::runtime_error("dense probe upload requires GPU-ready baked data");
        }
    }
}

void ProbeLighting::upload_maps(const lighting::ProbeVolume& volume, AtlasUpload& atlas) {
    const unsigned maps = m_depth_mode >= 2 ? 5 : 3;

    glGenTextures(static_cast<GLsizei>(maps), m_textures.data());

    // Make and fill one atlas texture per probe map.
    for (unsigned i = 0; i < maps; ++i) {
        // RG8 interleaves spread with mean; the spare texture name needs no backing image.
        if (m_depth_mode >= 3 && i == 3) {
            continue;
        }

        upload_map(i, volume, atlas);
    }

    glActiveTexture(GL_TEXTURE0);

    // A failed upload leaves no usable atlas.
    if (glGetError() != GL_NO_ERROR) {
        throw std::runtime_error("probe texture upload failed");
    }
}

void ProbeLighting::report_upload(
    const lighting::ProbeVolume& volume, const AtlasUpload& atlas, std::size_t probe_bytes
) const {
    log::info(
        "probe textures: {} irradiance, {} depth, RGBA16F metadata; {}x{}, {} "
        "bytes",
        lighting::probe_texture_name(volume.colour_format),
        kProbeDepthNames[static_cast<std::size_t>(m_depth_mode)],
        atlas.width,
        atlas.rows * atlas.side,
        (m_atlas_tiles_x * atlas.rows) * probe_bytes
    );

    // Report how the regions are held.
    if (m_full_residency) {
        log::info(
            "tiled probe selection: {} resident regions, 16x16 tiles, three volumes per "
            "fragment",
            m_regions.size()
        );
    }
}

void ProbeLighting::choose_depth_mode(const lighting::ProbeVolume& volume) {
    // Unsupported devices reconstruct moments once on load, retaining the original hardware filter.
    m_depth_mode = 0;

    // Pick how depth is read: ASTC native or decoded, RG8 interleaved, or RG16.
    if (volume.depth_format == ProbeDepthFormat::Astc4x4) {
        m_depth_mode = gl::has_extension("GL_KHR_texture_compression_astc_ldr") ? 2 : 1;
    } else if (volume.depth_format == ProbeDepthFormat::Rg8) {
        m_depth_mode = 3;
    }

    // Native RG16 shares the interleaved gather path with higher component precision.
    if (volume.depth_format == ProbeDepthFormat::Rg16) {
        m_depth_mode = 4;
    }
}

std::size_t ProbeLighting::adopt_regions(
    const lighting::ProbeVolume& volume, std::vector<lighting::ProbeVolume> regions
) {
    // All regions must share the level grid's formats, as they share its textures.
    for (const auto& region : regions) {
        // Mixed formats need a rebake.
        if (region.colour_format != volume.colour_format
            || region.depth_format != volume.depth_format) {
            throw std::runtime_error(
                "probe volumes use different texture formats; rebake lighting"
            );
        }

        lighting::validate_probe_pair(volume, region);
        m_region_capacity = std::max(m_region_capacity, region.atlas_capacity());
    }

    m_regions = std::move(regions);
    std::size_t total_regions = 0;

    // Record each region's grid and its offset in the atlas.
    for (const auto& region : m_regions) {
        m_region_grids.push_back(region.grid);
        m_region_offsets.push_back(static_cast<unsigned>(volume.atlas_capacity() + total_regions));
        total_regions += region.atlas_capacity();
    }

    return total_regions;
}

std::size_t ProbeLighting::choose_residency(
    const lighting::ProbeVolume& volume, unsigned side, std::size_t total_regions
) {
    std::string compute_error;
    // Interleaved RG16 doubles the two-byte RG8 texel without changing range records.
    const std::size_t scalar_bytes = m_depth_mode == 4 ? 4 : 2;

    const auto probe_bytes =
        lighting::probe_texture_bytes(volume.colour_format, side, side)
        + (m_depth_mode >= 2 ? scalar_bytes * side * side + 16 : 8ull * side * side) + 8;
    const auto resident_bytes = total_regions * probe_bytes;

    // Keep every region resident when it fits the budget; else select on the CPU.
    if (resident_bytes <= kDenseResidencyBudget) {
        m_full_residency = m_selection.prepare(m_region_grids, m_region_offsets, compute_error);
    } else {
        m_selection.prepare({}, {}, compute_error);
        log::warn("probe GPU selection fallback: dense residency exceeds 256 MiB budget");
    }

    // A failed GPU selection falls back to the CPU and says why.
    if (!compute_error.empty()) {
        log::warn("probe GPU selection fallback: {}", compute_error);
    }

    return probe_bytes;
}

std::size_t ProbeLighting::size_atlas(
    const lighting::ProbeVolume& volume, unsigned side, std::size_t total_regions, int limit
) {
    const auto rows_for = [&](bool resident) {
        return (volume.atlas_capacity()
                + (resident ? total_regions : m_region_capacity * lighting::kDenseProbeSlots)
                + m_atlas_tiles_x - 1)
               / m_atlas_tiles_x;
    };

    // Widen by complete baked rows until the resident atlas fits the device's height limit.
    while (rows_for(m_full_residency) * side > static_cast<unsigned>(limit)
           && m_atlas_tiles_x * side <= static_cast<unsigned>(limit) / 2) {
        m_atlas_tiles_x *= 2;
    }

    const unsigned width = m_atlas_tiles_x * side;

    // The atlas must fit the device's texture width.
    if (width > static_cast<unsigned>(limit)) {
        throw std::runtime_error("probe atlas width exceeds GPU capacity");
    }

    // Full residency that does not fit falls back to streamed slots.
    if (rows_for(m_full_residency) * side > static_cast<unsigned>(limit) && m_full_residency) {
        m_full_residency = false;
        m_selection.release();
        log::warn("probe GPU selection fallback: full resident atlas exceeds capacity");
    }

    const auto rows = rows_for(m_full_residency);

    // Even streamed slots must fit the device.
    if (rows * side > static_cast<unsigned>(limit)) {
        throw std::runtime_error("probe atlas exceeds GPU capacity");
    }

    return rows;
}

void ProbeLighting::upload_map(
    unsigned map, const lighting::ProbeVolume& volume, AtlasUpload& atlas
) {
    const auto side = atlas.side;
    const auto rows = atlas.rows;

    bind_map(map);
    const bool compressed_depth = m_depth_mode == 2 && (map == 1 || map == 3);

    const bool compressed_colour =
        map == 0 && volume.colour_format != lighting::ProbeTextureFormat::R11G11B10;
    const unsigned block = map_block(compressed_depth, compressed_colour, volume.colour_format);
    const unsigned scale = map == 2 || map == 4 ? 1 : side;
    const auto base_plane = probe_plane(volume, map, m_depth_mode, atlas.decoded);
    const auto tile_bytes = base_plane.size() / volume.atlas_capacity();
    auto& pixels = atlas.pixels;

    pixels.resize(m_atlas_tiles_x * rows * tile_bytes);

    // Uncompressed maps start at zero; compressed ones are filled with valid blocks.
    if (block == 1) {
        std::ranges::fill(pixels, 0);
    } else {
        // Sparse slots and padding need valid compressed blocks before their first upload.
        constexpr std::size_t kBlockBytes = 16;

        // Repeat the plane's first block over the whole image.
        for (std::size_t at = 0; at < pixels.size(); at += kBlockBytes) {
            std::memcpy(pixels.data() + at, base_plane.data(), kBlockBytes);
        }
    }

    pack_probe_plane(pixels, base_plane, {0, volume.atlas_rows(), scale / block, m_atlas_tiles_x});

    // With full residency every region's tiles are in the atlas from the start.
    if (m_full_residency) {
        // Copy each region's plane at its offset.
        for (std::size_t region = 0; region < m_regions.size(); ++region) {
            const auto& source = m_regions[region];
            const auto plane = probe_plane(source, map, m_depth_mode, atlas.decoded);

            pack_probe_plane(
                pixels,
                plane,
                {m_region_offsets[region], source.atlas_rows(), scale / block, m_atlas_tiles_x}
            );
        }
    }

    store_map(map, atlas, block, scale, compressed_depth);
}

void ProbeLighting::bind_map(unsigned map) const {
    glActiveTexture(GL_TEXTURE0 + kProbeUnits[map]);
    glBindTexture(GL_TEXTURE_2D, m_textures[map]);
    glTexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (map == 2 || map == 4) ? GL_NEAREST : GL_LINEAR
    );
    glTexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (map == 2 || map == 4) ? GL_NEAREST : GL_LINEAR
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}

void ProbeLighting::store_map(
    unsigned map, const AtlasUpload& atlas, unsigned block, unsigned scale, bool compressed_depth
) const {
    // Compressed maps upload as blocks; plain maps as texels.
    if (block != 1) {
        glCompressedTexImage2D(
            GL_TEXTURE_2D,
            0,
            compressed_depth ? GL_COMPRESSED_RGBA_ASTC_4x4_KHR : atlas.colour_internal,
            static_cast<GLsizei>(atlas.width),
            static_cast<GLsizei>(atlas.rows * atlas.side),
            0,
            static_cast<GLsizei>(atlas.pixels.size()),
            atlas.pixels.data()
        );
    } else {
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            upload_format(map, m_depth_mode).internal,
            static_cast<GLsizei>(m_atlas_tiles_x * scale),
            static_cast<GLsizei>(atlas.rows * scale),
            0,
            kProbeFormats[map].source,
            upload_format(map, m_depth_mode).type,
            atlas.pixels.data()
        );
    }
}

void ProbeLighting::seed_early_ambient(const lighting::ProbeVolume& volume) {
    // Use a valid probe near the middle of the baked grid to seed missing cache cells.
    const auto middle = volume.probes.begin() + volume.probes.size() / 2;

    const auto valid = [](const Probe& probe) {
        return probe.valid;
    };
    auto ambient = std::find_if(middle, volume.probes.end(), valid);

    // Look for a valid probe from the middle of the grid on, then before it.
    if (ambient == volume.probes.end()) {
        ambient = std::find_if(volume.probes.begin(), middle, valid);

        // No valid probe at all leaves no ambient seed.
        if (ambient == middle) {
            ambient = volume.probes.end();
        }
    }

    // Probe numbers for the shader start at 1; 0 means none.
    if (ambient != volume.probes.end()) {
        m_early_ambient_probe = static_cast<int>(ambient - volume.probes.begin()) + 1;
    }
}

void ProbeLighting::list_spheres(const lighting::ProbeVolume& volume) {
    const auto append_spheres = [&](const lighting::ProbeVolume& source, int region, bool usable) {
        const float radius =
            0.025f * *std::min_element(source.grid.spacing.begin(), source.grid.spacing.end());

        // Add a sphere for each probe of the wanted validity.
        for (std::size_t i = 0; i < source.probes.size(); ++i) {
            const auto& probe = source.probes[i];

            // Valid and invalid probes are listed apart, valid ones first.
            if (probe.valid != usable) {
                continue;
            }

            const auto position = source.position(i);

            m_spheres.push_back(
                {{position[0], position[1], position[2], radius},
                 sphere_colour(probe.valid, probe.relocated, region),
                 region}
            );
        }
    };

    // Keep usable probes first so both drawing paths can skip unused grid slots.
    for (const bool usable : {true, false}) {
        append_spheres(volume, -1, usable);

        // Then every dense region's probes.
        for (std::size_t i = 0; i < m_regions.size(); ++i) {
            append_spheres(m_regions[i], static_cast<int>(i), usable);
        }

        // Valid probes come first, so their count marks where the invalid ones start.
        if (usable) {
            m_valid_spheres = m_spheres.size();
        }
    }
}

void ProbeLighting::upload_volume(const lighting::ProbeVolume& volume, std::size_t offset) {
    const auto side = volume.grid.map_resolution + 2;
    // Place complete baked rows side by side without decoding or rearranging their bytes.
    std::vector<Float2> expanded;

    // Upload each map of the volume at its offset.
    for (unsigned map = 0; map < (m_depth_mode >= 2 ? 5u : 3u); ++map) {
        glActiveTexture(GL_TEXTURE0 + kProbeUnits[map]);
        glBindTexture(GL_TEXTURE_2D, m_textures[map]);
        const unsigned scale = map == 2 || map == 4 ? 1 : side;
        const auto plane = probe_plane(volume, map, m_depth_mode, expanded);

        // Interleaved RG8 has no separate spread plane.
        if (plane.empty()) {
            continue;
        }

        const std::size_t row_bytes = plane.size() / volume.atlas_rows();

        // Each source row contains complete probe tiles, including their gutters and padding.
        for (std::size_t row = 0; row < volume.atlas_rows(); ++row) {
            const std::size_t tile = offset + row * lighting::kProbeAtlasTilesX;

            // Compressed maps upload as blocks; plain maps as texels.
            if ((map == 0 && volume.colour_format != lighting::ProbeTextureFormat::R11G11B10)
                || (m_depth_mode == 2 && (map == 1 || map == 3))) {
                glCompressedTexSubImage2D(
                    GL_TEXTURE_2D,
                    0,
                    static_cast<GLint>(tile % m_atlas_tiles_x * scale),
                    static_cast<GLint>(tile / m_atlas_tiles_x * scale),
                    static_cast<GLsizei>(lighting::kProbeAtlasTilesX * scale),
                    static_cast<GLsizei>(scale),
                    map == 0 ? lighting::probe_texture_internal(volume.colour_format)
                             : GL_COMPRESSED_RGBA_ASTC_4x4_KHR,
                    static_cast<GLsizei>(row_bytes),
                    plane.data() + row * row_bytes
                );
            } else {
                glTexSubImage2D(
                    GL_TEXTURE_2D,
                    0,
                    static_cast<GLint>(tile % m_atlas_tiles_x * scale),
                    static_cast<GLint>(tile / m_atlas_tiles_x * scale),
                    static_cast<GLsizei>(lighting::kProbeAtlasTilesX * scale),
                    static_cast<GLsizei>(scale),
                    kProbeFormats[map].source,
                    upload_format(map, m_depth_mode).type,
                    plane.data() + row * row_bytes
                );
            }
        }
    }

    glActiveTexture(GL_TEXTURE0);

    // A failed upload is an error.
    if (glGetError() != GL_NO_ERROR) {
        throw std::runtime_error("packed probe texture upload failed");
    }
}

std::size_t ProbeLighting::region_offset(unsigned slot, int region) const {
    return m_full_residency ? m_region_offsets.at(region)
                            : m_sparse_capacity + slot * m_region_capacity;
}

void ProbeLighting::upload_region(unsigned slot, int region) {
    upload_volume(m_regions.at(region), region_offset(slot, region));

    // Streamed slots remember which region they hold.
    if (!m_full_residency) {
        m_gpu_regions[slot] = region;
    }
}

void ProbeLighting::update_regions(
    lighting::Float3 camera, float seconds, const renderer::Mat4* world_to_clip
) {
    const auto now = std::chrono::steady_clock::now();

    // Without a given step, the time since the last update is used, at most 0.1 s.
    if (seconds < 0) {
        seconds = m_camera_started
                      ? std::min(0.1f, std::chrono::duration<float>(now - m_region_time).count())
                      : m_selector.fade_seconds;
    }

    // A bake read in the background (load) is uploaded here, on the rendering thread.
    poll_load();

    // Before the camera starts, no slot holds a region.
    if (!m_camera_started) {
        m_selector.slots = {};
    }

    m_camera_started = true;
    m_region_time = now;

    // Without probe lighting there is nothing to select.
    if (!active()) {
        return;
    }

    m_selector.update(m_region_grids, camera, seconds, world_to_clip);

    // With every region resident, slots need no uploads.
    if (m_full_residency) {
        return;
    }

    // Upload the regions the selector moved into each slot.
    for (unsigned slot = 0; slot < lighting::kDenseProbeSlots; ++slot) {
        const int region = m_selector.slots[slot].region;

        // A slot only uploads when its region changed.
        if (region >= 0 && region != m_gpu_regions[slot]) {
            upload_region(slot, region);
        }
    }
}

namespace {
std::filesystem::path& probe_root_storage() {
    static std::filesystem::path root;

    return root;
}

bool& probe_background_load() {
    static bool background = false;

    return background;
}

// The level's bake under the probe root: <root>/level_NN/sparse.orpg, NN its folder's name.
std::string level_bake(const scene::LevelData& level, const std::filesystem::path& root) {
    // Without a bake folder there is no bake.
    if (root.empty()) {
        return {};
    }

    auto name = level.dir.filename();

    // A level folder that ends in a slash takes its parent's name.
    if (name.empty()) {
        name = level.dir.parent_path().filename();
    }

    // A level with no folder name falls back to its number.
    if (name.empty() && level.level >= 0) {
        name = std::format("level_{:02}", level.level);
    }

    auto cache = root;

    // A level with overrides reads the bake of its variant.
    if (!level.overrides.empty()) {
        // A bad variant key falls back to the base bake.
        try {
            cache /=
                std::filesystem::path("variants") / lighting::probe_variant_key(level.overrides);
        } catch (const std::exception& why) {
            log::warn("cannot identify lighting variant for {}: {}", name.string(), why.what());
            return {};
        }
    }

    const auto sparse = cache / name / "sparse.orpg";
    std::error_code error;

    // Without a bake the level keeps its original lighting.
    if (name.empty() || !std::filesystem::is_regular_file(sparse, error)) {
        log::info("probe GI: no bake for {} yet; original lighting", name.string());
        return {};
    }

    return sparse.string();
}
}  // namespace

void set_probe_root(std::filesystem::path root) {
    probe_root_storage() = std::move(root);
}

const std::filesystem::path& probe_root() {
    return probe_root_storage();
}

void set_probe_background_load(bool background) {
    probe_background_load() = background;
}

namespace {
// The parts of `level` that its probe scene fingerprint reads (export_probe_scene's, through
// probe_activation_hash): its folders, number, light sets, images count, sky, materials and the
// mobys that place proxy emitters. A copy, so that the reading thread never shares the level the
// game keeps using. Resolved material bindings are immutable and shared with the reader.
std::shared_ptr<const scene::LevelData> fingerprint_inputs(const scene::LevelData& level) {
    auto inputs = std::make_shared<scene::LevelData>();

    inputs->dir = level.dir;
    inputs->overrides = level.overrides;
    inputs->game = level.game;
    inputs->level = level.level;
    inputs->light_sets = level.light_sets;
    inputs->missing_images = level.missing_images;
    inputs->sky_panorama = level.sky_panorama;
    inputs->materials = level.materials;
    inputs->material_bindings = level.material_bindings;
    inputs->moby_classes = level.moby_classes;
    const auto mobys = static_cast<std::size_t>(scene::Layer::Mobys);

    inputs->instances[mobys] = level.instances[mobys];

    return inputs;
}

// Applies the OPENRAC_PROBE_RAYS, OPENRAC_PROBE_SKY and OPENRAC_PROBE_SKY_INTENSITY overrides to
// the activation `expected` a bake must match, and to `profile`. Throws on an invalid value.
void apply_probe_overrides(
    lighting::ProbeActivation& expected, lighting::LevelBakeProfile& profile
) {
    // OPENRAC_PROBE_RAYS asks for a fixed ray count, without adaptive rays.
    if (!environment(env::Var::ProbeRays).empty()) {
        expected.bake.rays_per_probe = rays_from_environment();
        expected.bake.adaptive_rays = false;
        profile.explicit_ray_policy = true;
    }

    const auto sky = environment(env::Var::ProbeSky);

    // OPENRAC_PROBE_SKY chooses the level's sky or a uniform one.
    if (!sky.empty()) {
        // Only the two named skies are valid.
        if (sky != "level" && sky != "uniform") {
            throw std::runtime_error("invalid OPENRAC_PROBE_SKY");
        }

        expected.bake.use_level_sky = sky == "level";
    }

    const auto intensity = environment(env::Var::ProbeSkyIntensity);

    // OPENRAC_PROBE_SKY_INTENSITY scales the sky.
    if (!intensity.empty()) {
        std::size_t consumed = 0;

        expected.bake.sky_intensity = std::stof(intensity, &consumed);

        // The value must be a whole, finite, non-negative number.
        if (consumed != intensity.size() || !std::isfinite(expected.bake.sky_intensity)
            || expected.bake.sky_intensity < 0) {
            throw std::runtime_error("invalid OPENRAC_PROBE_SKY_INTENSITY");
        }
    }
}

// Calls `add_region` with each file the region manifest at `manifest_path` lists; a manifest
// that does not parse, and an entry that is not a path, are skipped with a warning.
void visit_manifest(
    const std::string& manifest_path,
    const std::function<void(const std::filesystem::path&)>& add_region
) {
    json::Value manifest;
    std::string why;

    // A manifest that does not parse leaves the regions off.
    if (!json::parse_file(manifest_path, manifest, why) || !manifest["regions"].is_array()) {
        log::warn(
            "probe region manifest inactive: {}", why.empty() ? "regions must be an array" : why
        );
    } else {
        // Load each listed region.
        for (const auto& entry : manifest["regions"].items()) {
            // Each entry must be a path.
            if (!entry.is_string() || entry.string().empty()) {
                log::warn("probe region manifest entry must be an asset path");
                continue;
            }

            add_region(std::filesystem::path(manifest_path).parent_path() / entry.string());
        }
    }
}

// Calls `add_region` with each dense region file: OPENRAC_PROBE_DENSE's first, then each one the
// region manifest lists (OPENRAC_PROBE_REGIONS's, or the sidecar beside the bake at `path`).
void visit_region_files(
    const std::string& path, const std::function<void(const std::filesystem::path&)>& add_region
) {
    const auto dense_path = environment(env::Var::ProbeDense);

    // OPENRAC_PROBE_DENSE adds one dense region; 0 turns it off.
    if (!dense_path.empty() && dense_path != "0") {
        add_region(dense_path);
    }

    auto manifest_path = environment(env::Var::ProbeRegions);

    // Without OPENRAC_PROBE_REGIONS, a sidecar manifest beside the bake is used.
    if (manifest_path.empty()) {
        const auto sidecar = path + ".regions.json";

        // The sidecar is optional.
        if (std::filesystem::is_regular_file(sidecar)) {
            manifest_path = sidecar;
        }
    }

    // A manifest lists dense region files; 0 turns it off.
    if (!manifest_path.empty() && manifest_path != "0") {
        visit_manifest(manifest_path, add_region);
    }
}

// Reads the dense region at `file` into `read` with `loader`, and records its payload in
// `loaded` when there is one; a region that does not load is left out with a warning. Nothing
// once `cancelled` is set.
void add_region_file(
    const std::filesystem::path& file,
    ProbeBakeRead& read,
    lighting::ProbeAssetLoader& loader,
    lighting::EnvironmentGiPayloads* loaded,
    const std::atomic<bool>& cancelled
) {
    // A cancelled read stops adding regions.
    if (cancelled.load(std::memory_order_relaxed)) {
        return;
    }

    // A region that fails to load is skipped with a warning.
    try {
        auto region = loader.load(file);

        lighting::validate_probe_pair(read.volume, region);
        read.regions.push_back(std::move(region));

        // Record the region's payload for the environment hash.
        if (loaded != nullptr) {
            loaded->emplace(
                std::filesystem::absolute(file).lexically_normal(), read.regions.back().gpu_bytes
            );
        }
    } catch (const std::exception& why) {
        log::warn("local probe region {} inactive: {}", file.string(), why.what());
    }
}

// Reads and verifies the bake at `path` for `level` (the profile, the scene and settings
// fingerprints, the sparse grid and its dense regions): everything of a load but the uploads, which
// need the rendering thread. Throws on a bake that does not match; a region that does not is left
// out with a warning, as before. Stops between regions once `cancelled` is set.
ProbeBakeRead read_bake(
    const scene::LevelData& level, const std::string& path, const std::atomic<bool>& cancelled
) {
    const auto start = std::chrono::steady_clock::now();
    ProbeBakeRead read;

    read.path = path;
    auto& expected = read.expected;
    auto profile = lighting::load_level_bake_profile(level.dir, level.overrides);

    expected = profile.activation;
    read.look_regions = std::move(profile.look_regions);
    read.directional_light_gains = profile.directional_light_gains;
    apply_probe_overrides(expected, profile);
    lighting::ProbeAssetLoader loader(level, expected);

    read.volume = loader.load_with_previous_defaults(path, profile);
    const auto directory = std::filesystem::path(path).parent_path();
    std::error_code environment_error;

    const bool has_environment =
        std::filesystem::is_regular_file(directory / "environment.orpe", environment_error);
    lighting::EnvironmentGiPayloads loaded;

    // The environment hash covers the GPU payloads read here.
    if (has_environment) {
        loaded.emplace(std::filesystem::absolute(path).lexically_normal(), read.volume.gpu_bytes);
    }

    const auto add_region = [&](const std::filesystem::path& file) {
        add_region_file(file, read, loader, has_environment ? &loaded : nullptr, cancelled);
    };
    visit_region_files(path, add_region);

    // Reflections are checked against the GI they were lit with.
    if (has_environment && !cancelled.load(std::memory_order_relaxed)) {
        // A failed hash leaves reflections off.
        try {
            read.environment_gi_hash = lighting::environment_gi_hash(directory, loaded);
        } catch (const std::exception& why) {
            log::warn("environment GI hash unavailable: {}", why.what());
        }
    }

    read.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    return read;
}
}  // namespace

void ProbeLighting::load(const scene::LevelData& level) {
    cancel_load();
    m_load_error.clear();

    // Probe lighting needs enhanced rendering.
    if (!enhanced_rendering_available()) {
        return;
    }

    auto path = environment(env::Var::ProbeGi);

    // OPENRAC_PROBE_GI=0 turns probe lighting off.
    if (path == "0") {
        return;
    }

    const bool background = probe_background_load();
    const auto& root = probe_root();

    const bool locate_in_background =
        path.empty() && background && !level.overrides.empty() && !root.empty();

    // Without a background read, the bake is found now.
    if (path.empty() && !locate_in_background) {
        path = level_bake(level, root);

        // Without a bake there is nothing to load.
        if (path.empty()) {
            return;
        }
    }

    m_pending_level = level.level;

    // A foreground read loads the bake before the level starts.
    if (!background) {
        read_now(level, path);
        return;
    }

    read_in_background(level, path, root);
}

void ProbeLighting::read_now(const scene::LevelData& level, const std::string& path) {
    // A bad bake is reported and the level keeps its original lighting.
    try {
        const std::atomic<bool> never{false};

        finish_load(read_bake(level, path, never));
#if defined(OPENRAC_VULKAN)
    } catch (const vkgl::RecordingFailure&) {
        throw;
#endif
    } catch (const std::exception& why) {
        fail_load(why.what());
    }
}

void ProbeLighting::read_in_background(
    const scene::LevelData& level, const std::string& path, const std::filesystem::path& root
) {
    // The bake is read and verified on another thread while the level is drawn with its original
    // lighting: reading it here held the level's first picture back (seconds with large levels).
    // update_regions, on the rendering thread, uploads it once it is ready.
    m_cancel_read = std::make_shared<std::atomic<bool>>(false);
    m_pending_read = std::async(
        std::launch::async,
        [inputs = fingerprint_inputs(level), path, root, cancelled = m_cancel_read] {
            // The background read reports errors in its result.
            try {
                const auto selected = path.empty() ? level_bake(*inputs, root) : path;
                return selected.empty() ? ProbeBakeRead{}
                                        : read_bake(*inputs, selected, *cancelled);
            } catch (const std::exception& why) {
                ProbeBakeRead failed;
                failed.error = why.what();
                return failed;
            }
        }
    );
    log::info(
        "probe GI: reading level {}'s bake; original lighting until it is ready", level.level
    );
}

void ProbeLighting::poll_load() {
    // Wait until the background read has finished.
    if (!m_pending_read.valid()
        || m_pending_read.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }

    auto read = m_pending_read.get();

    m_cancel_read.reset();

    // A failed read keeps the original lighting.
    if (!read.error.empty()) {
        fail_load(read.error);
        return;
    }

    // No bake was found.
    if (read.path.empty()) {
        return;
    }

    // A failed upload keeps the original lighting.
    try {
        finish_load(std::move(read));
#if defined(OPENRAC_VULKAN)
    } catch (const vkgl::RecordingFailure&) {
        throw;
#endif
    } catch (const std::exception& why) {
        fail_load(why.what());
    }
}

void ProbeLighting::cancel_load() {
    // Ask a running background read to stop.
    if (m_cancel_read) {
        m_cancel_read->store(true, std::memory_order_relaxed);
    }

    // The read owns its inputs, so wait for it to finish before discarding the result.
    if (m_pending_read.valid()) {
        m_pending_read.wait();
        m_pending_read = {};
    }

    m_cancel_read.reset();
}

void ProbeLighting::fail_load(std::string why) {
    release();
    m_load_error = std::move(why);
    log::warn("probe GI inactive for level {}: {}", m_pending_level, m_load_error);
}

void ProbeLighting::finish_load(ProbeBakeRead read) {
    const auto start = std::chrono::steady_clock::now();
    const auto& expected = read.expected;
    const auto& volume = read.volume;
    const auto& path = read.path;

    upload_read(read);
    log::info(
        "probe GI: {} dense regions registered; at most three dense samples per fragment",
        m_regions.size()
    );
    m_sunlight_scale = expected.bake.sunlight_scale;
    m_directional_light_gains = read.directional_light_gains;
    load_overlays(path);
    m_sunlight_direction = expected.bake.sunlight_direction;

    // Report overrides after verification so a stale bake cannot claim the new direction.
    if (m_sunlight_direction) {
        const auto& direction = *m_sunlight_direction;

        log::info(
            "enhanced sunlight travel direction: {} {} {}", direction[0], direction[1], direction[2]
        );
    }

    read_look_regions(read.look_regions);
    m_terrain_vertex_albedo =
        expected.bake.terrain_vertex_albedo ? expected.bake.terrain_vertex_albedo_strength : 0;
    log::info(
        "enhanced sunlight RGB scale: {} {} {}",
        m_sunlight_scale[0],
        m_sunlight_scale[1],
        m_sunlight_scale[2]
    );
    apply_view_settings();

    log::info(
        "probe GI: {} probes for {} level {}, scene/settings verified; view {}",
        volume.probes.size(),
        m_grid.game_version,
        m_grid.level,
        view_mode()
    );
    log::info(
        "probe GI: read in {:.0f} ms, uploaded in {:.0f} ms",
        read.seconds * 1000.0,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()
    );
    log::info(
        "probe GI: original ambient replaced on terrain and lit mobys; GTAO follows the "
        "user setting"
    );
}

void ProbeLighting::upload_read(ProbeBakeRead& read) {
    const auto& volume = read.volume;
    const auto& path = read.path;

#if defined(OPENRAC_VULKAN)
    const auto bytes = std::accumulate(
        read.regions.begin(),
        read.regions.end(),
        volume.gpu_bytes.size(),
        [](std::size_t sum, const auto& region) { return sum + region.gpu_bytes.size(); }
    );
    vkgl::BulkTextureUpload staging(bytes);
#endif
    std::string error;

    // A failed region upload falls back to the level grid alone.
    if (!upload_regions(volume, std::move(read.regions), error)) {
        log::warn("probe region allocation failed: {}; using level grid", error);

        // The level grid must upload.
        if (!upload(volume, error)) {
            throw std::runtime_error(error);
        }
    }

    // Reflections load only when their GI hash was worked out.
    if (read.environment_gi_hash) {
        m_environment
            .load(std::filesystem::path(path).parent_path(), volume.grid, read.environment_gi_hash);
    } else {
        m_environment.release();
    }
#if defined(OPENRAC_VULKAN)
    staging.finish();
#endif
}

void ProbeLighting::load_overlays(const std::string& path) {
    // Optional markers are loaded only after the corresponding probe bake passed validation.
    const auto medial =
        m_medial_axis.load(std::filesystem::path(path).parent_path() / "medial-axis.json");

    // The medial axis overlay is optional.
    if (!medial) {
        log::warn("medial axis overlay unavailable: {}", medial.error().message);
    }

    const auto markers = m_area_lights.load(
        std::filesystem::path(path).parent_path() / "interior-lights-report.json"
    );

    // The area light overlay is optional.
    if (!markers) {
        log::warn("ceiling area light overlay unavailable: {}", markers.error().message);
    } else if (*markers != 0) {
        log::info("ceiling area light overlay: {} baked sources loaded", *markers);
    }
}

void ProbeLighting::read_look_regions(const std::vector<ProbeLookRegion>& regions) {
    m_look_uniforms.clear();
    m_look_uniforms.reserve(regions.size() * 8);

    // Each look region is eight floats in the uniform array.
    for (const auto& region : regions) {
        m_look_uniforms.insert(
            m_look_uniforms.end(),
            {region.minimum[0],
             region.minimum[1],
             region.minimum[2],
             region.feather,
             region.maximum[0],
             region.maximum[1],
             region.maximum[2],
             region.diffuse_gain}
        );
    }
}

void ProbeLighting::apply_view_settings() {
    const auto view = environment(env::Var::ProbeView);

    // OPENRAC_PROBE_VIEW chooses the starting view mode.
    if (!view.empty()) {
        const std::string_view name(view);

        // Map the view's name to its mode.
        if (name == "original") {
            mode = 0;
        } else if (name == "combined") {
            mode = 1;
        } else if (name == "indirect") {
            mode = 2;
        } else if (name == "direct") {
            mode = 3;
        } else if (name == "coverage") {
            mode = 4;
        } else {
            throw std::runtime_error("unknown OPENRAC_PROBE_VIEW");
        }
    }

    backlight = env::flag(env::Var::ProbeBacklight);
    const auto sphere_view = environment(env::Var::ProbeSpheres);

    sphere_xray = sphere_view == "xray";
    all_volume_bounds = sphere_view == "all";
    show_spheres = sphere_view == "1" || sphere_xray || all_volume_bounds;
    environment_spheres = show_spheres;

    // Explain the sphere colours once when the spheres are shown.
    if (show_spheres) {
        log::info(
            "probe spheres: actual positions within {} grid spacings of camera; cyan "
            "sparse, green dense, gold relocated. Magenta with invalid slots enabled.",
            sphere_xray ? 10 : 5
        );
    }
}

int ProbeLighting::receiver_for_layer(scene::Layer layer, bool all_static_receivers) const {
    const bool static_receiver =
        layer == scene::Layer::Terrain
        || ((active() || all_static_receivers)
            && (layer == scene::Layer::Ties || layer == scene::Layer::Shrubs));

    // Static receivers are 1.
    if (static_receiver) {
        return 1;
    }

    // Mobys are 2; anything else receives nothing.
    return layer == scene::Layer::Mobys ? 2 : 0;
}

int ProbeLighting::mode_for_layer(scene::Layer layer, bool all_static_receivers) const {
    return active() && receiver_for_layer(layer, all_static_receivers) ? view_mode() : 0;
}

void ProbeLighting::bind(
    const renderer::Shader& shader,
    scene::Layer layer,
    bool all_static_receivers,
    const renderer::Camera* camera,
    bool depth_matched
) const {
    // Probe lighting needs enhanced rendering.
    if (!enhanced_rendering_available()) {
        return;
    }

    m_selection.bind(shader, camera, depth_matched);
    m_environment.bind(shader, active(), camera);
    const int receiver = receiver_for_layer(layer, all_static_receivers);

    bind_controls(shader, layer, all_static_receivers);

    // Programs that do not receive probe light need nothing more.
    if (!active() || !receiver) {
        return;
    }

    bind_grids(shader);
}

void ProbeLighting::bind_controls(
    const renderer::Shader& shader, scene::Layer layer, bool all_static_receivers
) const {
    const int receiver = receiver_for_layer(layer, all_static_receivers);
    const bool classic_directional_response = directional_light_gains().has_value();

    glUniform1i(shader.uniform("probe_receiver"), receiver);
    glUniform1i(shader.uniform("probe_mode"), mode_for_layer(layer, all_static_receivers));
    const int look_count =
        active() && receiver && view_mode() == 1 ? static_cast<int>(m_look_uniforms.size() / 8) : 0;
    glUniform1i(shader.uniform("probe_look_count"), look_count);

    // Look regions are sent only when there are any.
    if (look_count) {
        glUniform4fv(shader.uniform("probe_look[0]"), look_count * 2, m_look_uniforms.data());
    }

    glUniform1f(shader.uniform("probe_gi_multiplier"), gi_multiplier);
    const bool terrain = layer == scene::Layer::Terrain;
    const bool relight_terrain = terrain && active() && m_grid.game_version.starts_with("rac2-");

    glUniform1i(
        shader.uniform("probe_terrain_directional_only"),
        relight_terrain || (classic_directional_response && receiver == 1) ? 1 : 0
    );
    glUniform1f(
        shader.uniform("probe_terrain_albedo"),
        terrain && !relight_terrain ? m_terrain_vertex_albedo : 0
    );
    // Going Commando and Up Your Arsenal retain the authored moby ambient floor.
    glUniform1i(
        shader.uniform("probe_retail_anchor"),
        active()
            && (m_grid.game_version.starts_with("rac2-")
                || m_grid.game_version.starts_with("rac3-"))
    );
    bind_sunlight(shader);
    glUniform1f(shader.uniform("probe_view_bias"), view_bias);
    glUniform1i(shader.uniform("probe_effect"), 0);
    glUniform1i(
        shader.uniform("probe_backlight"), backlight || classic_directional_response ? 1 : 0
    );
    glUniform1i(shader.uniform("probe_irradiance"), kFirstUnit);
    glUniform1i(shader.uniform("probe_moments"), kFirstUnit + 1);
    glUniform1i(shader.uniform("probe_metadata"), kFirstUnit + 2);
    glUniform1i(shader.uniform("probe_depth_mode"), std::max(0, m_depth_mode - 1));
    glUniform1i(shader.uniform("probe_spread"), kProbeUnits[3]);
    glUniform1i(shader.uniform("probe_depth_ranges"), kProbeUnits[4]);
    glUniform1i(
        shader.uniform("early_ambient_probe"), active() && receiver ? m_early_ambient_probe : 0
    );
}

void ProbeLighting::bind_grids(const renderer::Shader& shader) const {
    const auto rotation = m_grid.frame.quaternion();

    glUniform4fv(shader.uniform("probe_frame"), 1, rotation.data());
    glUniform3f(
        shader.uniform("probe_origin"), m_grid.origin[0], m_grid.origin[1], m_grid.origin[2]
    );
    glUniform3f(
        shader.uniform("probe_spacing"), m_grid.spacing[0], m_grid.spacing[1], m_grid.spacing[2]
    );
    glUniform3f(
        shader.uniform("probe_dimensions"),
        static_cast<float>(m_grid.dimensions[0]),
        static_cast<float>(m_grid.dimensions[1]),
        static_cast<float>(m_grid.dimensions[2])
    );
    glUniform1f(shader.uniform("probe_resolution"), static_cast<float>(m_grid.map_resolution));
    glUniform1i(shader.uniform("probe_tiles_x"), static_cast<GLint>(m_atlas_tiles_x));

    bind_dense_slots(shader);

    // Bind every atlas texture at its unit.
    for (unsigned i = 0; i < m_textures.size(); ++i) {
        glActiveTexture(GL_TEXTURE0 + kProbeUnits[i]);
        // An unused spread sampler aliases valid RG8 data without another image allocation.
        glBindTexture(GL_TEXTURE_2D, m_depth_mode >= 3 && i == 3 ? m_textures[1] : m_textures[i]);
    }

    glActiveTexture(GL_TEXTURE0);
}

void ProbeLighting::bind_sunlight(const renderer::Shader& shader) const {
    // The light bank already contains the chosen RGB when the live override is active.
    const auto sunlight_scale =
        runtime_sunlight_colour ? lighting::Float3{1, 1, 1} : m_sunlight_scale;
    glUniform3f(
        shader.uniform("probe_sunlight_scale"),
        sunlight_scale[0],
        sunlight_scale[1],
        sunlight_scale[2]
    );
    glUniform1f(shader.uniform("probe_normal_bias"), normal_bias);
    const auto direction_override =
        runtime_sunlight_direction ? runtime_sunlight_direction : m_sunlight_direction;
    const auto direction = direction_override.value_or(lighting::Float3{});

    glUniform4f(
        shader.uniform("probe_sunlight_direction"),
        direction[0],
        direction[1],
        direction[2],
        direction_override.has_value() ? 1.0f : 0.0f
    );
}

void ProbeLighting::bind_dense_slots(const renderer::Shader& shader) const {
    // Send each dense slot's grid.
    for (unsigned slot = 0; slot < lighting::kDenseProbeSlots; ++slot) {
        const auto& selected = m_selector.slots[slot];

        glUniform1f(
            shader.uniform(kDenseWeight[slot].data()), selected.region >= 0 ? selected.weight : 0.0f
        );

        // An empty slot sends nothing.
        if (selected.region < 0) {
            continue;
        }

        const auto& g = m_region_grids[selected.region];
        const auto dense_rotation = g.frame.quaternion();

        glUniform4fv(shader.uniform(kDenseFrame[slot].data()), 1, dense_rotation.data());
        glUniform3f(
            shader.uniform(kDenseOrigin[slot].data()), g.origin[0], g.origin[1], g.origin[2]
        );
        glUniform3f(
            shader.uniform(kDenseSpacing[slot].data()), g.spacing[0], g.spacing[1], g.spacing[2]
        );
        glUniform3f(
            shader.uniform(kDenseDimensions[slot].data()),
            float(g.dimensions[0]),
            float(g.dimensions[1]),
            float(g.dimensions[2])
        );
        glUniform1i(
            shader.uniform(kDenseOffset[slot].data()),
            static_cast<int>(region_offset(slot, selected.region))
        );
    }
}

void ProbeLighting::draw_spheres(
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    std::optional<lighting::Float3> player
) {
    draw_overlays(input, state);

    // The spheres draw only when asked for.
    if (!active() || !show_spheres) {
        return;
    }

    draw_volume_bounds(input, state, player);

    // The sphere shader is built on first use; a failed build turns the spheres off.
    if (!m_sphere_shader.id() && !build_sphere_shader()) {
        return;
    }

    const float range = (sphere_xray ? 10.0f : 5.0f)
                        * *std::max_element(m_grid.spacing.begin(), m_grid.spacing.end());
    m_sphere_indirect = prepare_gpu_spheres(input, range);

    // The reference also handles devices where compute preparation failed.
    if (!m_sphere_indirect) {
        prepare_cpu_spheres(input, range);

        // Nothing in range means nothing to draw.
        if (m_visible_spheres.empty()) {
            glBindVertexArray(0);
            return;
        }
    }

    glBindVertexArray(m_sphere_vao);
    bind_sphere_attributes(m_sphere_indirect ? m_sphere_culling.output() : m_sphere_buffer);
    m_sphere_shader.use();
    m_selection.bind(m_sphere_shader, &input.camera);
    glUniform1i(m_sphere_shader.uniform("probe_compacted"), m_sphere_indirect ? 1 : 0);

    // Showing every volume turns GPU selection off for the spheres.
    if (all_volume_bounds) {
        glUniform1i(m_sphere_shader.uniform("probe_gpu_selection"), 0);
    }

    const auto matrix = renderer::multiply(input.camera.projection, input.camera.view);

    glUniformMatrix4fv(m_sphere_shader.uniform("view_projection"), 1, GL_FALSE, matrix.data());
    draw_sphere_passes(state);
}

void ProbeLighting::draw_overlays(const renderer::FrameInput& input, renderer::RenderState& state) {
    // The environment overlay draws while probe lighting is active.
    if (active()) {
        m_environment.draw_debug(input, state, show_environment_probes);
    }

    // The medial axis draws when asked for.
    if (active() && show_medial_axis) {
        std::string error;

        // A failing overlay is turned off after one warning.
        if (!m_medial_axis.draw(input, state, error)) {
            log::warn("medial axis overlay disabled: {}", error);
            show_medial_axis = false;
        }
    }

    // Source markers share the existing placement-overlay pass and its displayed world camera.
    if (active() && show_area_lights) {
        std::string error;

        // A failing overlay is turned off after one warning.
        if (!m_area_lights.draw(input, state, error)) {
            log::warn("ceiling area light overlay disabled: {}", error);
            show_area_lights = false;
        }
    }
}

bool ProbeLighting::build_sphere_shader() {
    std::string error;

    // A failed build turns the spheres off.
    if (!m_sphere_shader.build(
            "probe placement spheres",
            shaders::probe_spheres_vert,
            shaders::probe_spheres_frag,
            error
        )) {
        log::warn("probe spheres disabled: {}", error);
        show_spheres = false;
        return false;
    }

    glGenVertexArrays(1, &m_sphere_vao);
    glGenBuffers(1, &m_sphere_buffer);
    glGenBuffers(1, &m_sphere_indices);
    glBindVertexArray(m_sphere_vao);
    std::array<unsigned, std::size_t{12} * 8 * 6> indices{};

    std::iota(indices.begin(), indices.end(), 0u);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_sphere_indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices.data(), GL_STATIC_DRAW);

    return true;
}

void ProbeLighting::draw_sphere_passes(renderer::RenderState& state) {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_FALSE);  // diagnostic spheres never hide the scene or later markers
    // The latitude/longitude triangles have inward winding. Draw only the
    // outward-visible hemisphere to avoid alpha self-overdraw during fades.
    glEnable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glCullFace(GL_FRONT);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);

    // X-ray spheres draw a second time through the scene, translucent.
    if (sphere_xray) {
        // Hidden portions are translucent and never modify scene depth.
        // Both visible and hidden portions follow the dense region's fade.
        glDepthFunc(GL_LESS);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        glUniform1f(m_sphere_shader.uniform("debug_alpha"), 0.18f);
        draw_sphere_instances(state);
        glDepthFunc(GL_GEQUAL);
    }

    glUniform1f(m_sphere_shader.uniform("debug_alpha"), 1.0f);
    draw_sphere_instances(state);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void ProbeLighting::draw_sphere_instances(renderer::RenderState& state) const {
    constexpr int kSphereVertices = 12 * 8 * 6;

#if defined(OPENRAC_VULKAN)
    // The device-generated count remains on the GPU, including empty draws.
    if (m_sphere_indirect) {
        // A GPU draw counts as one draw call.
        if (draw_gpu_spheres(state)) {
            ++state.stats.draw_calls;
        }

        return;
    }
#endif
    const renderer::RasterBuffer geometry[]{
        {m_sphere_buffer, m_visible_spheres.size() * sizeof(Sphere)},
        {m_sphere_indices, kSphereVertices * sizeof(unsigned)}
    };
    renderer::raster_pass(
        "probe sphere overlay",
        state.target,
        {geometry, {}, renderer::ColourAttachments::ColourDepthRead, true},
        [&] {
            glDrawElementsInstanced(
                GL_TRIANGLES,
                kSphereVertices,
                GL_UNSIGNED_INT,
                nullptr,
                static_cast<GLsizei>(m_visible_spheres.size())
            );
        }
    );
    ++state.stats.draw_calls;
    state.stats.triangles += m_visible_spheres.size() * (kSphereVertices / 3);
}

void ProbeLighting::release() {
    cancel_load();
    m_environment.release();
    m_load_error.clear();
    m_volume_bounds.release();
    m_containing_regions.clear();
    m_volume_bounds_failed = false;
    m_medial_axis.release();
    show_medial_axis = false;
    m_area_lights.release();
    show_area_lights = false;
    show_environment_probes = false;
    m_sunlight_scale = {1, 1, 1};
    m_directional_light_gains.reset();
    m_sunlight_direction.reset();
    runtime_sunlight_direction.reset();
    m_terrain_vertex_albedo = 0;
    m_look_uniforms.clear();
    m_selection.release();
    m_full_residency = false;
    m_region_offsets.clear();
    m_sphere_culling.release();
    m_sphere_gpu_attempted = false;
    m_sphere_indirect = false;
    m_sphere_shader.release();
    release_spheres();
    release_atlas();
}

void ProbeLighting::release_spheres() {
    // Release the sphere geometry.
    if (m_sphere_vao) {
        glDeleteVertexArrays(1, &m_sphere_vao);
    }

    // Release the sphere vertices.
    if (m_sphere_buffer) {
        glDeleteBuffers(1, &m_sphere_buffer);
    }

    // Release the sphere indices.
    if (m_sphere_indices) {
        glDeleteBuffers(1, &m_sphere_indices);
    }

    m_sphere_vao = m_sphere_buffer = m_sphere_indices = 0;
    m_spheres.clear();
    m_valid_spheres = 0;
    m_visible_spheres.clear();
    show_spheres = false;
    environment_spheres = false;
    sphere_xray = false;
    all_volume_bounds = false;
}

void ProbeLighting::release_atlas() {
    // Release the atlas.
    if (m_textures[0]) {
        glDeleteTextures(static_cast<GLsizei>(m_textures.size()), m_textures.data());
    }

    m_textures = {};
    m_early_ambient_probe = 0;
    m_depth_mode = 0;
    m_sparse_capacity = 0;
    m_atlas_tiles_x = kMinimumAtlasTilesX;
    m_regions.clear();
    m_region_grids.clear();
    m_selector = {};
    m_gpu_regions = {-1, -1, -1};
    m_region_capacity = 0;
    m_camera_started = false;
    m_region_time = {};
}
}  // namespace openrac::lighting
