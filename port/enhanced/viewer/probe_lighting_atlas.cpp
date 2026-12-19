// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Assemble and upload the probe texture atlas and brick lookup on the render thread.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <stdexcept>

#include "common/env.h"
#include "common/log.h"
#include "enhanced/lighting/probe_depth.h"
#include "enhanced/viewer/probe_lighting.h"
#include "enhanced/viewer/probe_texture_upload.h"
#include "renderer/gl/gl.h"

#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::lighting {
using namespace openrac::gl;

namespace {
struct ProbeTextureFormat {
    GLenum internal, source, type;
};

constexpr ProbeTextureFormat kProbeFormats[] = {
    {GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV},
    {GL_RG16, GL_RG, GL_UNSIGNED_SHORT},
    {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT},
    {GL_RGBA32F, GL_RGBA, GL_FLOAT},
};
constexpr std::size_t kDenseResidencyBudget = 256ull * 1024 * 1024;

std::span<const std::uint8_t> probe_plane(
    const ProbeVolume& volume,
    unsigned map,
    std::vector<Float2>& decoded,
    std::span<std::array<float, 4>> ranges
) {
    if (map == 1) {
        decoded = decode_probe_depth_local_moment_atlas(volume, ranges);
        auto* bytes = reinterpret_cast<std::uint8_t*>(decoded.data());
        for (std::size_t i = 0; i < decoded.size(); ++i) {
            const std::array<std::uint16_t, 2> packed{
                static_cast<std::uint16_t>(
                    std::lround(std::clamp(decoded[i][0], 0.f, 1.f) * 65535.f)
                ),
                static_cast<std::uint16_t>(
                    std::lround(std::clamp(decoded[i][1] * .5f, 0.f, 1.f) * 65535.f)
                )
            };
            std::memcpy(bytes + i * sizeof(packed), packed.data(), sizeof(packed));
        }
        return {bytes, decoded.size() * sizeof(std::uint16_t) * 2};
    }
    if (map == 3) {
        return {reinterpret_cast<const std::uint8_t*>(ranges.data()), ranges.size_bytes()};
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

// Returns the side of the irradiance compression block, or one for plain texels.
unsigned map_block(bool compressed_colour, lighting::ProbeTextureFormat colour_format) {
    return compressed_colour ? probe_texture_block(colour_format) : 1;
}

// A baked tile row can be one of several horizontal segments in the resident atlas.
void pack_probe_plane(
    std::span<std::uint8_t> atlas,
    std::span<const std::uint8_t> plane,
    PlanePlacement place,
    std::span<const std::uint32_t> destinations = {}
) {
    const auto [offset, baked_rows, rows_per_tile, atlas_tiles_x] = place;
    const auto row_bytes = plane.size() / (baked_rows * rows_per_tile);
    const auto tile_bytes = row_bytes / kProbeAtlasTilesX;
    const auto pitch = atlas_tiles_x * tile_bytes;

    if (!destinations.empty()) {
        for (std::size_t row = 0; row < baked_rows; ++row) {
            for (std::size_t column = 0; column < kProbeAtlasTilesX; ++column) {
                const auto tile = destinations[offset + row * kProbeAtlasTilesX + column];
                const auto y = tile / atlas_tiles_x * rows_per_tile;
                const auto x = tile % atlas_tiles_x * tile_bytes;
                for (std::size_t line = 0; line < rows_per_tile; ++line) {
                    const auto src = (row * rows_per_tile + line) * row_bytes + column * tile_bytes;
                    const auto dst = (y + line) * pitch + x;
                    std::memcpy(atlas.data() + dst, plane.data() + src, tile_bytes);
                }
            }
        }
        return;
    }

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

}  // namespace

bool ProbeLighting::upload(
    const lighting::ProbeVolume& volume, std::string& error, const lighting::ProbeVolume* dense
) {
    std::vector<lighting::ProbeVolume> regions;

    // The dense volume, when there is one, is the only region.
    if (dense) {
        regions.push_back(*dense);
    }

    return upload_regions(volume, std::move(regions), error);
}

struct ProbeLighting::AtlasUpload {
    std::span<const ProbeVolume> regions;
    GLenum colour_internal = 0;        // Texture format of the irradiance map.
    unsigned side = 0;                 // Texels across one probe, gutters included.
    std::size_t rows = 0;              // Rows of probe tiles.
    unsigned width = 0;                // Width in texels.
    std::vector<std::uint8_t> pixels;  // The map being packed.
    std::vector<Float2> decoded;       // Local depth moments before quantization.
    std::vector<std::array<float, 4>> depth_ranges;
    std::vector<std::uint32_t> destinations;
};

bool ProbeLighting::upload_regions(
    const lighting::ProbeVolume& volume,
    std::vector<lighting::ProbeVolume> regions,
    std::string& error
) {
    // Explicit legacy grids are imported into the same hash lookup as a normal bake.
    ProbeBricks lookup;
    if (!regions.empty()) {
        try {
            volume.validate();
            for (const auto& region : regions) {
                lighting::validate_probe_pair(volume, region);
            }
            lookup = import_legacy_brick_lookup(volume, regions);
        } catch (const std::exception& why) {
            release();
            error = why.what();
            return false;
        }
    }
    if (!upload_atlas(volume, regions, error, false, &lookup)) {
        return false;
    }
    if (!lookup.words.empty() && !m_brick_buffer) {
        error = "probe hash upload failed";
        release();
        return false;
    }
    return true;
}

bool ProbeLighting::upload_atlas(
    const lighting::ProbeVolume& volume,
    std::span<const lighting::ProbeVolume> regions,
    std::string& error,
    bool last_atlas_only,
    const ProbeBricks* bricks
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
        atlas.regions = regions;

        atlas.colour_internal = lighting::probe_texture_internal(volume.colour_format);
        const auto total_regions = validate_regions(volume, regions, last_atlas_only);

        atlas.side = volume.grid.map_resolution + 2;
        const auto probe_bytes = check_atlas_budget(volume, atlas.side, total_regions);

        atlas.rows = size_atlas(volume, atlas.side, total_regions, limit);
        atlas.width = m_atlas_tiles_x * atlas.side;
        atlas.depth_ranges.resize(volume.atlas_capacity() + total_regions);
        if (bricks) {
            atlas.destinations = bricks->coherent_atlas_tiles(
                volume.atlas_capacity(), volume.atlas_capacity() + total_regions, m_atlas_tiles_x
            );
        }
        upload_maps(volume, atlas);
        m_grid = volume.grid;
        seed_early_ambient(volume);
        report_upload(volume, atlas, probe_bytes);
        if (bricks) {
            upload_bricks(*bricks, atlas.depth_ranges, atlas.destinations);
        }
        if (!m_brick_buffer) {
            list_spheres(volume, regions);
        }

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

void ProbeLighting::upload_maps(const lighting::ProbeVolume& volume, AtlasUpload& atlas) {
    glGenTextures(static_cast<GLsizei>(m_textures.size()), m_textures.data());
    for (unsigned i = 0; i < m_textures.size(); ++i) {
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
        "probe textures: {} irradiance, RG16 UNORM local moments depth, RGBA16F metadata; {}x{}, "
        "{} "
        "bytes",
        lighting::probe_texture_name(volume.colour_format),
        atlas.width,
        atlas.rows * atlas.side,
        (m_atlas_tiles_x * atlas.rows) * probe_bytes
    );
}

std::size_t ProbeLighting::validate_regions(
    const lighting::ProbeVolume& volume,
    std::span<const lighting::ProbeVolume> regions,
    bool last_atlas_only
) {
    if (volume.gpu_bytes.empty()) {
        throw std::runtime_error("probe upload requires GPU-ready baked data");
    }
    std::size_t total_regions = 0;
    // All regions must share the level grid's formats, as they share its textures.
    for (const auto& region : regions) {
        // Mixed formats need a rebake.
        if (region.colour_format != volume.colour_format
            || region.depth_format != volume.depth_format) {
            throw std::runtime_error(
                "probe volumes use different texture formats; rebake lighting"
            );
        }

        if (!last_atlas_only || &region != &regions.back()) {
            lighting::validate_probe_pair(volume, region);
        } else {
            region.validate();
            if (region.grid.map_resolution != volume.grid.map_resolution) {
                throw std::runtime_error(
                    "brick capture atlas map resolution differs from level volume"
                );
            }
        }
        if (region.gpu_bytes.empty()) {
            throw std::runtime_error("dense probe upload requires GPU-ready baked data");
        }
        m_region_grids.push_back(region.grid);
        total_regions += region.atlas_capacity();
    }

    return total_regions;
}

std::size_t ProbeLighting::check_atlas_budget(
    const lighting::ProbeVolume& volume, unsigned side, std::size_t total_regions
) {
    const auto probe_bytes = lighting::probe_texture_bytes(volume.colour_format, side, side)
                             + 4ull * side * side + 16 + 8;
    if (total_regions * probe_bytes > kDenseResidencyBudget) {
        throw std::runtime_error("probe captures exceed 256 MiB residency budget");
    }
    return probe_bytes;
}

std::size_t ProbeLighting::size_atlas(
    const lighting::ProbeVolume& volume, unsigned side, std::size_t total_regions, int limit
) {
    const auto rows_for = [&] {
        return (volume.atlas_capacity() + total_regions + m_atlas_tiles_x - 1) / m_atlas_tiles_x;
    };
    while (rows_for() * side > static_cast<unsigned>(limit)
           && m_atlas_tiles_x * side <= static_cast<unsigned>(limit) / 2) {
        m_atlas_tiles_x *= 2;
    }
    const auto rows = rows_for();
    if (m_atlas_tiles_x * side > static_cast<unsigned>(limit)
        || rows * side > static_cast<unsigned>(limit)) {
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
    const bool compressed_colour =
        map == 0 && volume.colour_format != lighting::ProbeTextureFormat::R11G11B10;
    const unsigned block = map_block(compressed_colour, volume.colour_format);
    const unsigned scale = map >= 2 ? 1 : side;
    const auto base_plane = probe_plane(
        volume, map, atlas.decoded, std::span(atlas.depth_ranges).first(volume.atlas_capacity())
    );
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

    // Hash entries address their capture tiles directly, so every capture is resident.
    std::size_t offset = volume.atlas_capacity();
    for (const auto& source : atlas.regions) {
        const auto plane = probe_plane(
            source,
            map,
            atlas.decoded,
            std::span(atlas.depth_ranges).subspan(offset, source.atlas_capacity())
        );
        pack_probe_plane(
            pixels,
            plane,
            {offset, source.atlas_rows(), scale / block, m_atlas_tiles_x},
            atlas.destinations
        );
        offset += source.atlas_capacity();
    }

    store_map(map, atlas, block, scale);
}

void ProbeLighting::bind_map(unsigned map) const {
    glActiveTexture(GL_TEXTURE0 + kProbeUnits[map]);
    glBindTexture(GL_TEXTURE_2D, m_textures[map]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, map >= 2 ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, map >= 2 ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}

void ProbeLighting::store_map(
    unsigned map, const AtlasUpload& atlas, unsigned block, unsigned scale
) const {
    // Compressed maps upload as blocks; plain maps as texels.
    if (block != 1) {
        glCompressedTexImage2D(
            GL_TEXTURE_2D,
            0,
            atlas.colour_internal,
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
            kProbeFormats[map].internal,
            static_cast<GLsizei>(m_atlas_tiles_x * scale),
            static_cast<GLsizei>(atlas.rows * scale),
            0,
            kProbeFormats[map].source,
            kProbeFormats[map].type,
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

void ProbeLighting::list_spheres(
    const lighting::ProbeVolume& volume, std::span<const ProbeVolume> regions
) {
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
                 sphere_colour(probe.valid, probe.relocated, region)}
            );
        }
    };

    // Keep usable probes first so both drawing paths can skip unused grid slots.
    for (const bool usable : {true, false}) {
        append_spheres(volume, -1, usable);

        // Then every dense region's probes.
        for (std::size_t i = 0; i < regions.size(); ++i) {
            append_spheres(regions[i], static_cast<int>(i), usable);
        }

        // Valid probes come first, so their count marks where the invalid ones start.
        if (usable) {
            m_valid_spheres = m_spheres.size();
        }
    }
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
    vkgl::BulkTextureUpload staging(
        bytes + (read.free_captures ? read.free_captures->gpu_bytes.size() : 0)
    );
#endif
    std::string error;
    if (!read.bricks.words.empty()) {
        // Standalone and imported lookup records both address a resident capture atlas.
        const auto captures =
            read.free_captures ? std::span(&*read.free_captures, 1) : std::span(read.regions);
        if (!upload_atlas(volume, captures, error, true, &read.bricks)) {
            log::warn("probe capture atlas upload failed: {}", error);
        }
    }
    if (!m_brick_buffer && !upload_atlas(volume, {}, error, true)) {
        throw std::runtime_error(error);
    }
    read.regions.clear();
    read.free_captures.reset();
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

void ProbeLighting::upload_bricks(
    const ProbeBricks& bricks,
    std::span<const std::array<float, 4>> depth_ranges,
    std::span<const std::uint32_t> destinations
) {
    if (bricks.words.empty()) {
        return;
    }

    ProbeBrickGpuLookup gpu;
    try {
        std::vector<std::array<float, 4>> ranges;
        ranges.reserve(bricks.probe_count());
        for (std::uint32_t id = 0; id < bricks.probe_count(); ++id) {
            ranges.push_back(depth_ranges[bricks.probe(id).atlas_tile()]);
        }
        gpu = bricks.gpu_lookup(ranges, destinations);
    } catch (const std::exception& why) {
        log::warn("probe brick lookup inactive: {}", why.what());
        return;
    }
    // Validated lookups are capped at 80 MiB.
    glGenBuffers(1, &m_brick_buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_brick_buffer);
    glBufferData(
        GL_SHADER_STORAGE_BUFFER,
        gpu.words.size() * sizeof(std::uint32_t),
        gpu.words.data(),
        GL_STATIC_DRAW
    );
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (glGetError() != GL_NO_ERROR || !m_brick_buffer) {
        glDeleteBuffers(1, &m_brick_buffer);
        m_brick_buffer = 0;
        log::warn("probe brick lookup inactive: storage buffer upload failed");
        return;
    }
    m_brick_debug = int(std::clamp<std::int64_t>(env::integer(env::Var::ProbeBrickDebug, 0), 0, 5));
    m_brick_hash_reciprocals = gpu.hash_reciprocals();
    // The atlas-only storage grid has no meaningful world positions.
    m_spheres.clear();
    const auto count = bricks.probe_count();
    m_spheres.reserve(count);
    for (std::uint32_t id = 0; id < count; ++id) {
        const auto probe = bricks.probe(id);
        const auto p = probe.position;
        const float marker = std::clamp(probe.radius * .025f, .07f, .3f);
        m_spheres.push_back({{p[0], p[1], p[2], marker}, sphere_colour(true, false, 0)});
    }
    m_valid_spheres = m_spheres.size();
    log::info(
        "probe GI: sparse brick lookup, {} probes, {} bytes in storage buffer",
        count,
        gpu.words.size() * sizeof(std::uint32_t)
    );
}

void ProbeLighting::release_atlas() {
    if (m_brick_buffer) {
        glDeleteBuffers(1, &m_brick_buffer);
    }
    m_brick_buffer = 0;
    m_brick_hash_reciprocals = {};
    m_brick_debug = 0;
    // Release the atlas.
    if (m_textures[0]) {
        glDeleteTextures(static_cast<GLsizei>(m_textures.size()), m_textures.data());
    }

    m_textures = {};
    m_early_ambient_probe = 0;
    m_atlas_tiles_x = kMinimumAtlasTilesX;
    m_region_grids.clear();
}
}  // namespace openrac::lighting
