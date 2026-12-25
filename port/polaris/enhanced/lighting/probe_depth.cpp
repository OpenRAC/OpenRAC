// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Local mean/spread validation and CPU expansion for RG16 and legacy depth assets.

#include "polaris/enhanced/lighting/probe_depth.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

#include "polaris/enhanced/lighting/probe_compression_tile.h"

namespace openrac::lighting {
namespace {
// Addresses canonical eight-texel tiles in the file's fixed-width atlas.
std::size_t depth_pixel(std::size_t probe, unsigned local, unsigned side = 8) {
    return (probe / kProbeAtlasTilesX * side + local / side) * kProbeAtlasTilesX * side
           + probe % kProbeAtlasTilesX * side + local % side;
}

// Restores linear normalized scalars before visibility interpolation or CPU moment reconstruction.
float uncurve_depth(float value, unsigned channel, ProbeDepthFormat format) {
    // Published RG8 assets retain linear normalized scalars.
    if (format != ProbeDepthFormat::Rg16) {
        return value;
    }

    // Squaring exactly inverts the spread curve apart from native UNORM quantization.
    if (channel == 1) {
        return value * value;
    }

    // Symmetric quadratic segments invert each half of the endpoint-preserving mean curve.
    return value <= .5f ? 2.f * value * value : 1.f - 2.f * (1.f - value) * (1.f - value);
}

// Exact gutter equality lets two hardware gathers preserve the CPU sampler's seam wrapping.
void validate_unorm_gutters(const ProbeVolume& volume) {
    const auto bytes = volume.gpu_plane(1);
    constexpr unsigned kTilePixels = 64;
    const unsigned pixel_bytes = volume.depth_format == ProbeDepthFormat::Rg16 ? 4 : 2;

    // Check each probe.
    for (std::size_t probe = 0; probe < volume.atlas_capacity(); ++probe) {
        // Each texel.
        for (unsigned local = 0; local < kTilePixels; ++local) {
            const auto interior = compression::gutter_source(local);

            // Interior values already are their own source; every byte pattern is finite.
            if (interior == local) {
                continue;
            }

            const auto target = depth_pixel(probe, local) * pixel_bytes;
            const auto source = depth_pixel(probe, interior) * pixel_bytes;

            // A gutter must match its interior bytes.
            if (!std::equal(
                    bytes.begin() + target,
                    bytes.begin() + target + pixel_bytes,
                    bytes.begin() + source
                )) {
                throw std::runtime_error("UNORM probe depth gutter does not match its interior");
            }
        }
    }
}
}  // namespace

std::array<float, 4> probe_depth_parameters(const ProbeVolume& volume, std::size_t probe) {
    const auto bytes = volume.gpu_plane(4);
    // A range record contains four little-endian FP32 values per atlas tile.
    constexpr unsigned kRecordBytes = 16;

    // The probe must have a range record.
    if (probe >= volume.atlas_capacity() || bytes.size() / kRecordBytes <= probe) {
        throw std::runtime_error("missing probe depth ranges");
    }

    std::array<float, 4> result{};

    // Read each range.
    for (unsigned c = 0; c < result.size(); ++c) {
        std::uint32_t word = 0;

        // Low byte first.
        for (unsigned byte = 0; byte < sizeof(float); ++byte) {
            word |= std::uint32_t(bytes[probe * kRecordBytes + c * sizeof(float) + byte])
                    << (byte * 8);
        }

        result[c] = std::bit_cast<float>(word);
    }

    return result;
}

void validate_probe_depth(const ProbeVolume& volume) {
    const unsigned side = volume.grid.map_resolution + 2;
    const auto height = static_cast<unsigned>(volume.atlas_rows()) * side;

    // Gather filtering requires exact octahedral gutter copies in native UNORM maps.
    if (volume.depth_format == ProbeDepthFormat::Rg8
        || volume.depth_format == ProbeDepthFormat::Rg16) {
        validate_unorm_gutters(volume);
    }

    // Native UNORM codes are finite; legacy block-compressed fields still need a codec scan.
    if (volume.depth_format == ProbeDepthFormat::Astc4x4) {
        // Check both depth planes.
        for (const unsigned plane : {1u, 3u}) {
            validate_probe_texture(
                ProbeTextureFormat::Astc4x4,
                kProbeAtlasTilesX * side,
                height,
                volume.gpu_plane(plane)
            );
        }
    }

    // Check each probe's ranges.
    for (std::size_t p = 0; p < volume.atlas_capacity(); ++p) {
        const auto values = probe_depth_parameters(volume, p);

        // Each value.
        for (const float value : values) {
            // Ranges participate in squares, so nonfinite values cannot be tolerated.
            if (!std::isfinite(value) || value < 0 || value > volume.grid.max_distance) {
                throw std::runtime_error("invalid probe depth range");
            }
        }

        // A normalized mean must remain inside the ray's finite distance cap.
        if (values[0] + values[1] > volume.grid.max_distance * 1.00001f
            || values[3] != (p < volume.grid.probe_count() ? volume.grid.max_distance : 0)) {
            throw std::runtime_error("invalid probe depth parameters");
        }
    }
}

namespace {
// Decodes the native UNORM depth plane, without a block codec or an expanded RGBA scratch image.
std::vector<Float2> decode_unorm_depth(const ProbeVolume& volume) {
    const auto bytes = volume.gpu_plane(1);
    // Native UNORM components are little-endian in both desktop and Android bake files.
    const unsigned component_bytes = volume.depth_format == ProbeDepthFormat::Rg16 ? 2 : 1;
    constexpr unsigned kChannels = 2;
    const float maximum = component_bytes == 2 ? 65'535.f : 255.f;
    std::vector<Float2> result(bytes.size() / (std::size_t{kChannels} * component_bytes));

    // Decode each channel of each texel.
    for (std::size_t value = 0; value < result.size() * kChannels; ++value) {
        std::uint32_t code = 0;
        const std::size_t at = value * component_bytes;

        // Low byte first.
        for (unsigned byte = 0; byte < component_bytes; ++byte) {
            code |= std::uint32_t(bytes[at + byte]) << (byte * 8);
        }

        const auto channel = static_cast<unsigned>(value % kChannels);

        result[value / kChannels][channel] =
            uncurve_depth(static_cast<float>(code) / maximum, channel, volume.depth_format);
    }

    return result;
}
}  // namespace

std::vector<Float2> decode_probe_depth(const ProbeVolume& volume) {
    // Native UNORM decodes without a block codec.
    if (volume.depth_format == ProbeDepthFormat::Rg8
        || volume.depth_format == ProbeDepthFormat::Rg16) {
        return decode_unorm_depth(volume);
    }

    constexpr unsigned kSide = 8;
    const auto height = static_cast<unsigned>(volume.atlas_rows()) * kSide;

    const auto mean = decode_probe_texture(
        ProbeTextureFormat::Astc4x4, kProbeAtlasTilesX * kSide, height, volume.gpu_plane(1)
    );
    const auto spread = decode_probe_texture(
        ProbeTextureFormat::Astc4x4, kProbeAtlasTilesX * kSide, height, volume.gpu_plane(3)
    );
    std::vector<Float2> result(mean.size());

    // Pair the mean and the spread.
    for (std::size_t p = 0; p < result.size(); ++p) {
        result[p] = {mean[p][0], spread[p][0]};
    }

    return result;
}

// Store the inverse scale once for runtime visibility. A constant-depth tile has
// zero local moments and needs only the sign of the receiver's distance from its offset.
static std::array<float, 4> runtime_depth_parameters(float offset, float scale) {
    if (scale == 0.f) {
        return {offset, 1.f, 0.f, 0.f};
    }

    scale = std::max(scale, std::numeric_limits<float>::min());

    return {offset, 1.f / scale, scale, 0.f};
}

// Convert raw world moments to the same local representation used by compressed bakes.
static std::vector<Float2> decode_raw_local_moments(
    const ProbeVolume& volume, std::span<std::array<float, 4>> parameters
) {
    const auto bytes = volume.gpu_plane(1);
    std::vector<Float2> moments(bytes.size() / sizeof(Float2));

    std::memcpy(moments.data(), bytes.data(), bytes.size());
    const unsigned side = volume.grid.map_resolution + 2;

    for (std::size_t probe = 0; probe < volume.atlas_capacity(); ++probe) {
        float minimum = std::numeric_limits<float>::max(), maximum = 0, spread = 0;

        for (unsigned p = 0; p < side * side; ++p) {
            const auto m = moments[depth_pixel(probe, p, side)];

            minimum = std::min(minimum, m[0]);
            maximum = std::max(maximum, m[0]);
            spread = std::max(
                spread, float(std::sqrt(std::max(0.0, double(m[1]) - double(m[0]) * m[0])))
            );
        }

        parameters[probe] = runtime_depth_parameters(minimum, std::max(maximum - minimum, spread));
        const double scale = parameters[probe][2];

        for (unsigned p = 0; p < side * side; ++p) {
            auto& m = moments[depth_pixel(probe, p, side)];
            const double mean = scale > 0 ? (double(m[0]) - minimum) / scale : 0;

            const double variance =
                scale > 0 ? std::max(0.0, double(m[1]) - double(m[0]) * m[0]) / (scale * scale) : 0;
            m = {float(mean), float(mean * mean + variance)};
        }
    }

    return moments;
}

std::vector<Float2> decode_probe_depth_local_moment_atlas(
    const ProbeVolume& volume, std::span<std::array<float, 4>> parameters
) {
    if (parameters.size() != volume.atlas_capacity()) {
        throw std::runtime_error("invalid runtime probe depth range count");
    }

    if (volume.depth_format == ProbeDepthFormat::Moments) {
        return decode_raw_local_moments(volume, parameters);
    }

    const auto codes = decode_probe_depth(volume);
    std::vector<Float2> result(codes.size());

    for (std::size_t probe = 0; probe < volume.atlas_capacity(); ++probe) {
        const auto ranges = probe_depth_parameters(volume, probe);

        parameters[probe] = runtime_depth_parameters(ranges[0], std::max(ranges[1], ranges[2]));
        const double scale = parameters[probe][2];

        if (scale <= 0) {
            continue;
        }

        for (unsigned p = 0; p < 64; ++p) {
            const auto code = codes[depth_pixel(probe, compression::gutter_source(p))];
            const double local_mean = double(ranges[1]) * code[0] / scale;
            const double world_mean = double(ranges[0]) + double(ranges[1]) * code[0];
            const double spread = double(ranges[2]) * code[1];

            const double variance =
                std::min(spread * spread, std::max(0.0, world_mean * (ranges[3] - world_mean)));
            result[depth_pixel(probe, p)] =
                {float(local_mean), float(local_mean * local_mean + variance / (scale * scale))};
        }
    }

    return result;
}

Float2 probe_depth_moments(Float2 encoded, const std::array<float, 4>& parameters) {
    const float mean = parameters[0] + parameters[1] * encoded[0];
    const float spread = parameters[2] * encoded[1];
    // A bounded ray distance has variance at most mean * (cap - mean).
    const float variance = std::min(spread * spread, std::max(0.f, mean * (parameters[3] - mean)));

    return {mean, mean * mean + variance};
}

std::vector<ProbeOcclusionBounds> bake_probe_occlusion_bounds(const ProbeVolume& volume) {
    // Conservative pruning uses the canonical UNORM mean/spread encoding.
    if (volume.depth_format != ProbeDepthFormat::Rg8
        && volume.depth_format != ProbeDepthFormat::Rg16) {
        return {};
    }

    const auto codes = decode_probe_depth(volume);
    std::vector<ProbeOcclusionBounds> result(volume.probes.size());

    for (std::size_t probe = 0; probe < result.size(); ++probe) {
        const auto ranges = probe_depth_parameters(volume, probe);
        auto& bounds = result[probe];

        for (unsigned y = 0; y < 7; ++y) {
            for (unsigned x = 0; x < 7; ++x) {
                double low = ranges[3], high = 0, variance = 0;

                for (unsigned corner = 0; corner < 4; ++corner) {
                    const auto local = (y + (corner >> 1)) * 8 + x + (corner & 1);
                    const auto value = codes[depth_pixel(probe, local)];
                    const double mean = double(ranges[0]) + double(ranges[1]) * value[0];
                    const double spread = double(ranges[2]) * value[1];

                    low = std::min(low, mean);
                    high = std::max(high, mean);
                    variance = std::max(variance, spread * spread);
                }

                // Between-texel variance is bounded by one quarter of the mean range squared.
                // A variance/distance^2 ratio below .048 implies Chebyshev visibility < 1e-4.
                // The margins cover FP32 reconstruction and filtering roundoff.
                const double range = high - low;

                const double cutoff =
                    high + std::sqrt((variance + .25 * range * range + .0001) / .048);
                bounds.distances[y * 7 + x] = float(cutoff + .001);
            }
        }

        const auto [nearest, farthest] = std::ranges::minmax(bounds.distances);
        bounds.nearest = nearest;
        bounds.farthest = farthest;
    }

    return result;
}

bool probe_box_occluded(
    const ProbeOcclusionBounds& bounds, Float3 probe, Float3 lower, Float3 upper
) {
    std::array<double, 3> minimum{}, maximum{};
    double distance_squared = 0;

    for (unsigned axis = 0; axis < 3; ++axis) {
        minimum[axis] = double(lower[axis]) - probe[axis];
        maximum[axis] = double(upper[axis]) - probe[axis];
        const double gap = std::max({minimum[axis], -maximum[axis], 0.0});

        distance_squared += gap * gap;
    }

    const double distance = std::sqrt(distance_squared);

    if (distance <= bounds.nearest) {
        return false;
    }

    if (distance > bounds.farthest) {
        return true;
    }

    // Within each sign octant the octahedral map is linear-fractional. Bound its
    // two coordinates over the entire clipped box, including seam footprints.
    for (unsigned octant = 0; octant < 8; ++octant) {
        std::array<double, 3> lo{}, hi{};
        bool intersects = true;

        for (unsigned axis = 0; axis < 3; ++axis) {
            const bool negative = (octant & (1u << axis)) != 0;

            lo[axis] = std::max(0.0, negative ? -maximum[axis] : minimum[axis]);
            hi[axis] = negative ? -minimum[axis] : maximum[axis];
            intersects &= hi[axis] >= lo[axis];
        }

        if (!intersects) {
            continue;
        }

        const auto ratio = [&](unsigned axis, bool maximum_ratio) {
            const double numerator = maximum_ratio ? hi[axis] : lo[axis];
            const auto& other = maximum_ratio ? lo : hi;
            return numerator / (numerator + other[(axis + 1) % 3] + other[(axis + 2) % 3]);
        };
        std::array<int, 2> first{}, last{};

        for (unsigned axis = 0; axis < 2; ++axis) {
            const bool folded = (octant & 4u) != 0;
            double a = folded ? 1 - ratio(1 - axis, true) : ratio(axis, false);
            double b = folded ? 1 - ratio(1 - axis, false) : ratio(axis, true);

            if (octant & (1u << axis)) {
                std::swap(a, b);
                a = -a;
                b = -b;
            }

            first[axis] = std::clamp(int(std::floor(3.5 + 3 * a - .0001)), 0, 6);
            last[axis] = std::clamp(int(std::floor(3.5 + 3 * b + .0001)), 0, 6);
        }

        for (int y = first[1]; y <= last[1]; ++y) {
            for (int x = first[0]; x <= last[0]; ++x) {
                if (distance <= bounds.distances[y * 7 + x]) {
                    return false;
                }
            }
        }
    }

    return true;
}
}  // namespace openrac::lighting
