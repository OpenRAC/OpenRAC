// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Portable reflection asset layout and shared cubemap projection arithmetic.

#include "enhanced/lighting/environment.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <limits>
#include <numeric>
#include <stdexcept>

#include "common/float_encoding.h"
#include "enhanced/lighting/bake_lz4.h"

namespace openrac::lighting {
Float3 AuthoredEnvironmentVolume::bounded_origin() const {
    Float3 point;

    // Check each axis.
    for (unsigned axis = 0; axis < point.size(); ++axis) {
        const auto lo = minimum[axis], hi = maximum[axis];

        point[axis] = origin ? (*origin)[axis] : std::midpoint(lo, hi);

        // The origin must be strictly inside finite bounds.
        if (!std::isfinite(lo) || !std::isfinite(hi) || !(lo < point[axis] && point[axis] < hi)) {
            throw std::runtime_error("reflection capture origin must be inside its volume");
        }
    }

    return point;
}

namespace {
// Read/write little-endian words without native structure padding.
void word(std::vector<std::uint8_t>& out, std::uint32_t value) {
    // Low byte first.
    for (unsigned i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
    }
}

// Reject truncated input before advancing the cursor.
std::uint32_t word(std::span<const std::uint8_t> bytes, std::size_t& at) {
    // Four bytes must be left.
    if (at > bytes.size() || bytes.size() - at < 4) {
        throw std::runtime_error("truncated environment asset");
    }

    std::uint32_t value = 0;

    // Low byte first.
    for (unsigned i = 0; i < 4; ++i) {
        value |= std::uint32_t(bytes[at++]) << (i * 8);
    }

    return value;
}

// Decode the unsigned floating channels used by R11G11B10F.
float channel(unsigned bits, unsigned mantissa) {
    const unsigned exponent = (bits >> mantissa) & 31;

    return std::ldexp(
        float((bits & ((1u << mantissa) - 1)) + (exponent ? 1u << mantissa : 0)),
        (exponent ? int(exponent) - 15 : -14) - int(mantissa)
    );
}

EnvironmentProjection region_projection(
    const EnvironmentProbe& capture, const EnvironmentInfluence& region
) {
    return region.projection.value_or(
        EnvironmentProjection{capture.frame, capture.projection_minimum, capture.projection_maximum}
    );
}
}  // namespace

std::uint64_t environment_capture_hash(
    std::span<const EnvironmentProbe> probes,
    std::uint64_t gi_hash,
    std::span<const EnvironmentInfluence> influences
) {
    std::uint64_t hash = 14695981039346656037ull;

    // Hash the GI hash a byte at a time.
    for (unsigned shift = 0; shift < 64; shift += 8) {
        hash = (hash ^ ((gi_hash >> shift) & 255)) * 1099511628211ull;
    }

    // Hash each capture.
    for (const auto& probe : probes) {
        // Its axis.
        for (auto value : probe.frame.axis) {
            const auto bits = std::bit_cast<unsigned>(value);

            // Each byte.
            for (unsigned shift = 0; shift < 32; shift += 8) {
                hash = (hash ^ ((bits >> shift) & 255)) * 1099511628211ull;
            }
        }

        // Its pitch.
        for (auto value : probe.frame.pitch) {
            const auto bits = std::bit_cast<unsigned>(value);

            // Each byte.
            for (unsigned shift = 0; shift < 32; shift += 8) {
                hash = (hash ^ ((bits >> shift) & 255)) * 1099511628211ull;
            }
        }

        // A non-default roll is hashed; the default keeps old hashes.
        if (probe.frame.roll != Float2{1, 0}) {
            // Each roll value.
            for (auto value : probe.frame.roll) {
                const auto bits = std::bit_cast<unsigned>(value);

                // Each byte.
                for (unsigned shift = 0; shift < 32; shift += 8) {
                    hash = (hash ^ ((bits >> shift) & 255)) * 1099511628211ull;
                }
            }
        }

        // Its position and bounds.
        for (auto p :
             {probe.position,
              probe.minimum,
              probe.maximum,
              probe.projection_minimum,
              probe.projection_maximum}) {
            // Each value.
            for (float value : p) {
                const auto bits = std::bit_cast<std::uint32_t>(value);

                // Each byte.
                for (unsigned shift = 0; shift < 32; shift += 8) {
                    hash = (hash ^ ((bits >> shift) & 255)) * 1099511628211ull;
                }
            }
        }
    }

    const auto append = [&](unsigned bits) {
        // Each byte.
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash = (hash ^ ((bits >> shift) & 255)) * 1099511628211ull;
        }
    };

    // Hash each influence region.
    for (const auto& region : influences) {
        append(region.capture);

        // Its axis.
        for (auto v : region.frame.axis) {
            append(std::bit_cast<unsigned>(v));
        }

        // Its pitch.
        for (auto v : region.frame.pitch) {
            append(std::bit_cast<unsigned>(v));
        }

        // A non-default roll is hashed.
        if (region.frame.roll != Float2{1, 0}) {
            // Each roll value.
            for (auto v : region.frame.roll) {
                append(std::bit_cast<unsigned>(v));
            }
        }

        // Its bounds.
        for (auto p : {region.minimum, region.maximum}) {
            // Each value.
            for (auto v : p) {
                append(std::bit_cast<unsigned>(v));
            }
        }

        // The region must name a real capture.
        if (region.capture >= probes.size()) {
            throw std::runtime_error("invalid reflection influence capture");
        }

        const auto proxy = region_projection(probes[region.capture], region);

        // Its proxy's axis.
        for (auto v : proxy.frame.axis) {
            append(std::bit_cast<unsigned>(v));
        }

        // Its proxy's pitch.
        for (auto v : proxy.frame.pitch) {
            append(std::bit_cast<unsigned>(v));
        }

        // A non-default proxy roll is hashed.
        if (proxy.frame.roll != Float2{1, 0}) {
            // Each roll value.
            for (auto v : proxy.frame.roll) {
                append(std::bit_cast<unsigned>(v));
            }
        }

        // Its proxy's bounds.
        for (auto p : {proxy.minimum, proxy.maximum}) {
            // Each value.
            for (auto v : p) {
                append(std::bit_cast<unsigned>(v));
            }
        }
    }

    return hash;
}

std::vector<std::array<float, 4>> environment_metadata(
    std::span<const EnvironmentProbe> probes, std::span<const EnvironmentInfluence> influences
) {
    std::vector<std::array<float, 4>> result;
    const unsigned count = unsigned(influences.empty() ? probes.size() : influences.size());

    // Describe each region.
    for (unsigned i = 0; i < count; ++i) {
        const auto region =
            influences.empty()
                ? EnvironmentInfluence{i, probes[i].frame, probes[i].minimum, probes[i].maximum}
                : influences[i];

        // The region must name a real capture.
        if (region.capture >= probes.size()) {
            throw std::runtime_error("invalid reflection influence capture");
        }

        const auto& p = probes[region.capture];
        const auto proxy = region_projection(p, region);
        const auto rotation = region.frame.quaternion();

        result.push_back({p.position[0], p.position[1], p.position[2], rotation[0]});
        result.push_back({region.minimum[0], region.minimum[1], region.minimum[2], rotation[1]});
        result.push_back({region.maximum[0], region.maximum[1], region.maximum[2], rotation[2]});
        result.push_back({proxy.minimum[0], proxy.minimum[1], proxy.minimum[2], rotation[3]});
        result.push_back(
            {proxy.maximum[0], proxy.maximum[1], proxy.maximum[2], float(region.capture)}
        );
        result.push_back(proxy.frame.quaternion());
    }

    return result;
}

unsigned EnvironmentAsset::levels() const {
    return std::bit_width(resolution >> kEnvironmentFirstMip);
}

unsigned EnvironmentAsset::face_resolution(unsigned mip) const {
    return resolution >> (mip + kEnvironmentFirstMip);
}

unsigned EnvironmentAsset::columns() const {
    unsigned columns = 1;

    // Grow the square atlas until every face fits.
    while (std::size_t(columns) * columns * 6 * face_pitch() < probes.size() * stack_height()) {
        ++columns;
    }

    return columns;
}

unsigned EnvironmentAsset::probe_x(unsigned probe) const {
    return (probe % columns()) * 6 * face_pitch();
}

unsigned EnvironmentAsset::probe_y(unsigned probe) const {
    return (probe / columns()) * stack_height();
}

unsigned EnvironmentAsset::brdf_row() const {
    return static_cast<unsigned>((probes.size() + columns() - 1) / columns()) * stack_height();
}

unsigned EnvironmentAsset::width() const {
    return std::max(kEnvironmentBrdfSize, columns() * 6 * face_pitch());
}

unsigned EnvironmentAsset::level_row(unsigned mip) const {
    unsigned row = 0;

    // Add the rows of each larger mip.
    for (unsigned i = 0; i < mip; ++i) {
        row += face_pitch(i);
    }

    return row;
}

unsigned EnvironmentAsset::face_pitch(unsigned mip) const {
    const unsigned alignment = probe_texture_block(colour_format);

    return (face_resolution(mip) + 2 + alignment - 1) / alignment * alignment;
}

unsigned EnvironmentAsset::stack_height() const {
    return level_row(levels());
}

unsigned EnvironmentAsset::height() const {
    return brdf_row() + kEnvironmentBrdfSize;
}

void EnvironmentAsset::validate() const {
    // The atlas layout must be within its limits.
    if (resolution < 4 || resolution > 256 || !std::has_single_bit(resolution) || probes.empty()
        || probes.size() > kEnvironmentProbeLimit || width() > 16384 || height() > 16384
        || (gpu_bytes.empty()
                ? pixels.size() != std::size_t(width()) * height()
                : gpu_bytes.size() != probe_texture_bytes(colour_format, width(), brdf_row())
                      || brdf.size() != std::size_t{kEnvironmentBrdfSize} * kEnvironmentBrdfSize)) {
        throw std::runtime_error("invalid environment atlas layout");
    }

    // Check each capture.
    for (const auto& probe : probes) {
        const auto centre = probe.frame.to_local(probe.position);

        // Its frame must be valid.
        if (!probe.frame.valid()) {
            throw std::runtime_error("invalid environment orientation");
        }

        // Check each axis.
        for (unsigned a = 0; a < 3; ++a) {
            // Finite, ordered bounds around the centre.
            if (!std::isfinite(probe.position[a]) || !std::isfinite(probe.minimum[a])
                || !std::isfinite(probe.maximum[a]) || probe.minimum[a] >= probe.maximum[a]
                || (influences.empty()
                    && (probe.minimum[a] >= centre[a] || probe.maximum[a] <= centre[a]))
                || !std::isfinite(probe.projection_minimum[a])
                || !std::isfinite(probe.projection_maximum[a])
                || probe.projection_minimum[a] >= centre[a]
                || probe.projection_maximum[a] <= centre[a]) {
                throw std::runtime_error(
                    "invalid environment influence/projection box at "
                    + std::to_string(probe.position[0]) + "," + std::to_string(probe.position[1])
                    + "," + std::to_string(probe.position[2]) + " axis " + std::to_string(a)
                );
            }
        }
    }

    // Influence regions are capped.
    if (influences.size() > kEnvironmentProbeLimit) {
        throw std::runtime_error("too many reflection influence regions");
    }

    // Check each region.
    for (const auto& region : influences) {
        // It must name a real capture and have a valid frame.
        if (region.capture >= probes.size() || !region.frame.valid()) {
            throw std::runtime_error("invalid reflection influence reference/orientation");
        }

        // Check each axis.
        for (unsigned a = 0; a < 3; ++a) {
            // Finite, ordered bounds.
            if (!std::isfinite(region.minimum[a]) || !std::isfinite(region.maximum[a])
                || region.minimum[a] >= region.maximum[a]) {
                throw std::runtime_error("invalid reflection influence bounds");
            }
        }
    }

    // Check each region's projection.
    for (const auto& region : influences) {
        // Regions without one are skipped.
        if (!region.projection) {
            continue;
        }

        const auto& proxy = *region.projection;

        // Its frame must be valid.
        if (!proxy.frame.valid()) {
            throw std::runtime_error("invalid reflection proxy orientation");
        }

        // Check each axis.
        for (unsigned a = 0; a < 3; ++a) {
            // Finite, ordered bounds.
            if (!std::isfinite(proxy.minimum[a]) || !std::isfinite(proxy.maximum[a])
                || proxy.minimum[a] >= proxy.maximum[a]) {
                throw std::runtime_error("invalid reflection proxy bounds");
            }
        }
    }

    // Check each texel.
    for (auto pixel : pixels) {
        // An exponent of 31 is infinity or NaN.
        if (((pixel >> 6) & 31) == 31 || ((pixel >> 17) & 31) == 31 || (pixel >> 27) == 31) {
            throw std::runtime_error("nonfinite environment radiance");
        }
    }
}

Float3 environment_direction(unsigned face, Float2 uv) {
    const float x = uv[0] * 2 - 1, y = uv[1] * 2 - 1;

    const std::array<Float3, 6> directions{
        {{1, -y, -x}, {-1, -y, x}, {x, 1, y}, {x, -1, -y}, {x, -y, 1}, {-x, -y, -1}}
    };
    auto n = directions.at(face);
    const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

    // Normalise each component.
    for (auto& value : n) {
        value /= length;
    }

    return n;
}

std::pair<unsigned, Float2> environment_face(Float3 d) {
    const Float3 a{std::abs(d[0]), std::abs(d[1]), std::abs(d[2])};
    unsigned face;
    Float2 uv;

    // The major axis picks the face.
    if (a[0] >= a[1] && a[0] >= a[2]) {
        face = d[0] >= 0 ? 0u : 1u;
        uv = {d[0] >= 0 ? -d[2] / a[0] : d[2] / a[0], -d[1] / a[0]};
    } else if (a[1] >= a[2]) {
        face = d[1] >= 0 ? 2u : 3u;
        uv = {d[0] / a[1], d[1] >= 0 ? d[2] / a[1] : -d[2] / a[1]};
    } else {
        face = d[2] >= 0 ? 4u : 5u;
        uv = {d[2] >= 0 ? d[0] / a[2] : -d[0] / a[2], -d[1] / a[2]};
    }

    return {face, {(uv[0] + 1) * .5f, (uv[1] + 1) * .5f}};
}

float environment_probe_coverage(const EnvironmentProbe& probe, Float3 point) {
    point = probe.frame.to_local(point);
    float distance = .75f;

    // The distance to the nearest face per axis.
    for (unsigned a = 0; a < 3; ++a) {
        distance = std::min({distance, point[a] - probe.minimum[a], probe.maximum[a] - point[a]});
    }

    const float t = std::clamp(distance / .75f, 0.f, 1.f);

    return t * t * (3 - 2 * t);
}

Float3 environment_box_direction(const EnvironmentProbe& probe, Float3 p, Float3 d) {
    const auto original = d;

    p = probe.frame.to_local(p);
    d = probe.frame.to_local(d);
    float distance = std::numeric_limits<float>::infinity();

    // Check each axis.
    for (unsigned a = 0; a < 3; ++a) {
        // Points outside the projection box keep the original direction.
        if (p[a] < probe.projection_minimum[a] || p[a] > probe.projection_maximum[a]) {
            return original;
        }

        // The distance to the box along the ray.
        if (std::abs(d[a]) > 1e-8f) {
            distance = std::min(
                distance,
                ((d[a] > 0 ? probe.projection_maximum[a] : probe.projection_minimum[a]) - p[a])
                    / d[a]
            );
        }
    }

    // A ray that never leaves keeps the original direction.
    if (!std::isfinite(distance)) {
        return original;
    }

    p = probe.frame.to_world(p);
    d = probe.frame.to_world(d);
    return {
        p[0] + d[0] * distance - probe.position[0],
        p[1] + d[1] * distance - probe.position[1],
        p[2] + d[2] * distance - probe.position[2]
    };
}

std::uint32_t pack_environment_colour(Float3 c) {
    // Check each channel.
    for (auto& v : c) {
        // A channel must be finite and not negative.
        if (!std::isfinite(v) || v < 0) {
            throw std::runtime_error("invalid reflection radiance");
        }

        v = std::min(v, 64000.f);  // Finite range shared by all three unsigned float channels.
    }

    return float_encoding::pack_small_float(c[0], 6, false)
           | (float_encoding::pack_small_float(c[1], 6, false) << 11)
           | (float_encoding::pack_small_float(c[2], 5, false) << 22);
}

Float3 unpack_environment_colour(std::uint32_t c) {
    return {channel(c, 6), channel(c >> 11, 6), channel(c >> 22, 5)};
}

std::uint64_t environment_gi_hash(
    const std::filesystem::path& directory, const EnvironmentGiPayloads& loaded
) {
    std::vector<std::filesystem::path> files;
    const auto root = std::filesystem::absolute(directory).lexically_normal();

    // Gather the GI assets.
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
        const auto name = entry.path().filename().string();

        // The sparse grid and the region grids.
        if (name == "sparse.orpg"
            || (name.starts_with("region-") && entry.path().extension() == ".orpg")) {
            files.push_back(entry.path());
        }
    }

    std::sort(files.begin(), files.end());

    // Reflections need GI.
    if (files.empty()) {
        throw std::runtime_error("reflection bake requires GI assets");
    }

    std::uint64_t hash = 14695981039346656037ull;

    const auto append = [&](std::span<const std::uint8_t> bytes) {
        // FNV-1a over the bytes.
        for (const auto byte : bytes) {
            hash = (hash ^ byte) * 1099511628211ull;
        }
    };

    // Hash each file.
    for (const auto& path : files) {
        const auto found = loaded.find(path);

        // A file already loaded is hashed from memory.
        if (found != loaded.end()) {
            append(found->second);
            continue;
        }

        std::ifstream file(path, std::ios::binary);
        std::array<std::uint8_t, 4> prefix{};

        // A compressed file is unpacked first.
        if (file.read(reinterpret_cast<char*>(prefix.data()), prefix.size())
            && is_lz4_bake_asset(prefix)) {
            file.close();
            // Reflections identify the GI payload independently of its storage encoding.
            const auto frame = read_bake_asset(path, kMaxProbeAssetBytes);

            append(decompress_bake_asset(frame, kMaxProbeAssetBytes));
            continue;
        }

        file.clear();
        file.seekg(0);
        std::array<std::uint8_t, 8192> buffer{};

        // Hash the rest in chunks.
        while (file.read(reinterpret_cast<char*>(buffer.data()), buffer.size()) || file.gcount()) {
            append(std::span(buffer).first(static_cast<std::size_t>(file.gcount())));
        }

        // A read that stops early is an error.
        if (!file.eof()) {
            throw std::runtime_error("cannot hash reflection GI source");
        }
    }

    return hash;
}

std::vector<std::uint8_t> encode_environment(const EnvironmentAsset& asset) {
    asset.validate();
    std::vector<std::uint8_t> out{'O', 'R', 'E', 'N', 'V', '0', '1', '0'};

    // Write the header words.
    for (unsigned value :
         {10u, asset.resolution, static_cast<unsigned>(asset.probes.size()), asset.level}) {
        word(out, value);
    }

    // Write each hash, low half first.
    for (auto hash : {asset.scene_hash, asset.settings_hash, asset.gi_hash}) {
        word(out, static_cast<unsigned>(hash));
        word(out, static_cast<unsigned>(hash >> 32));
    }

    word(out, static_cast<unsigned>(asset.colour_format));
    word(out, unsigned(asset.influences.size()));

    // Write each capture.
    for (const auto& probe : asset.probes) {
        // Its axis.
        for (float value : probe.frame.axis) {
            word(out, std::bit_cast<unsigned>(value));
        }

        // Its pitch.
        for (float value : probe.frame.pitch) {
            word(out, std::bit_cast<unsigned>(value));
        }

        // Its roll.
        for (float v : probe.frame.roll) {
            word(out, std::bit_cast<unsigned>(v));
        }

        // Its position and bounds.
        for (const auto& vector :
             {probe.position,
              probe.minimum,
              probe.maximum,
              probe.projection_minimum,
              probe.projection_maximum}) {
            // Each value.
            for (float value : vector) {
                word(out, std::bit_cast<unsigned>(value));
            }
        }
    }

    // Write each influence region.
    for (const auto& region : asset.influences) {
        word(out, region.capture);

        // Its axis.
        for (float v : region.frame.axis) {
            word(out, std::bit_cast<unsigned>(v));
        }

        // Its pitch.
        for (float v : region.frame.pitch) {
            word(out, std::bit_cast<unsigned>(v));
        }

        // Its roll.
        for (float v : region.frame.roll) {
            word(out, std::bit_cast<unsigned>(v));
        }

        // Its bounds.
        for (auto p : {region.minimum, region.maximum}) {
            // Each value.
            for (float v : p) {
                word(out, std::bit_cast<unsigned>(v));
            }
        }

        const auto proxy = region_projection(asset.probes[region.capture], region);

        // Its proxy's axis.
        for (float v : proxy.frame.axis) {
            word(out, std::bit_cast<unsigned>(v));
        }

        // Its proxy's pitch.
        for (float v : proxy.frame.pitch) {
            word(out, std::bit_cast<unsigned>(v));
        }

        // Its proxy's roll.
        for (float v : proxy.frame.roll) {
            word(out, std::bit_cast<unsigned>(v));
        }

        // Its proxy's bounds.
        for (auto p : {proxy.minimum, proxy.maximum}) {
            // Each value.
            for (float v : p) {
                word(out, std::bit_cast<unsigned>(v));
            }
        }
    }

    // GPU bytes are written as they are, then the BRDF table.
    if (!asset.gpu_bytes.empty()) {
        out.insert(out.end(), asset.gpu_bytes.begin(), asset.gpu_bytes.end());

        // Each BRDF texel.
        for (auto pixel : asset.brdf) {
            word(out, pixel);
        }
    } else {
        // The CPU atlas must be R11G11B10.
        if (asset.colour_format != ProbeTextureFormat::R11G11B10) {
            throw std::runtime_error(
                "compressed environment asset requires an encoded radiance plane"
            );
        }

        // Ordinary CPU fixtures use the same two-plane layout, without requiring an encoder.
        for (std::size_t i = 0; i < std::size_t(asset.width()) * asset.brdf_row(); ++i) {
            word(out, asset.pixels[i]);
        }

        // Write the BRDF rows.
        for (unsigned y = 0; y < kEnvironmentBrdfSize; ++y) {
            // Each texel.
            for (unsigned x = 0; x < kEnvironmentBrdfSize; ++x) {
                word(out, asset.pixels[std::size_t(asset.brdf_row() + y) * asset.width() + x]);
            }
        }
    }

    return out;
}

namespace {
// Read only bounded header fields before computing atlas dimensions or allocating texture data.
EnvironmentAsset read_environment_header(std::span<const std::uint8_t> bytes, std::size_t& at) {
    // Versions 6 to 10 of the ORENV header are read.
    if (bytes.size() < 52
        || (std::string_view(reinterpret_cast<const char*>(bytes.data()), 8) != "ORENV006"
            && std::string_view(reinterpret_cast<const char*>(bytes.data()), 8) != "ORENV007"
            && std::string_view(reinterpret_cast<const char*>(bytes.data()), 8) != "ORENV008"
            && std::string_view(reinterpret_cast<const char*>(bytes.data()), 8) != "ORENV009"
            && std::string_view(reinterpret_cast<const char*>(bytes.data()), 8) != "ORENV010")) {
        throw std::runtime_error("unsupported environment asset; rebake reflections");
    }

    at = 8;
    const auto version = word(bytes, at);

    // The version must match the magic's digits.
    if ((version != 6 && version != 7 && version != 8 && version != 9 && version != 10)
        || (bytes[6] != '0' + version / 10 || bytes[7] != '0' + version % 10)) {
        throw std::runtime_error("unsupported environment asset version");
    }

    EnvironmentAsset asset;

    asset.resolution = word(bytes, at);
    const auto count = word(bytes, at);

    asset.level = word(bytes, at);

    // Read the hashes.
    for (auto* hash : {&asset.scene_hash, &asset.settings_hash, &asset.gi_hash}) {
        *hash = word(bytes, at);
        *hash |= std::uint64_t(word(bytes, at)) << 32;
    }

    asset.colour_format = static_cast<ProbeTextureFormat>(word(bytes, at));

    // Counts and resolution must be within limits.
    if (count == 0 || count > kEnvironmentProbeLimit || asset.resolution < 4
        || asset.resolution > 256 || !std::has_single_bit(asset.resolution)) {
        throw std::runtime_error("invalid environment asset bounds");
    }

    // Version 8 adds influence regions.
    if (version >= 8) {
        const auto regions = word(bytes, at);

        // Regions are capped.
        if (regions > kEnvironmentProbeLimit) {
            throw std::runtime_error("invalid influence count");
        }

        asset.influences.resize(regions);
    }

    asset.probes.resize(count);

    return asset;
}

// Decode oriented influence and projection boxes independently of the texture encoding.
void read_environment_probes(
    EnvironmentAsset& asset, std::span<const std::uint8_t> bytes, std::size_t& at
) {
    // Read each capture.
    for (auto& probe : asset.probes) {
        // Its axis.
        for (auto& value : probe.frame.axis) {
            value = std::bit_cast<float>(word(bytes, at));
        }

        // Version 7 adds the pitch.
        if (bytes[8] >= 7) {
            // Each pitch value.
            for (auto& value : probe.frame.pitch) {
                value = std::bit_cast<float>(word(bytes, at));
            }
        }

        // Version 10 adds the roll.
        if (bytes[8] >= 10) {
            // Each roll value.
            for (auto& v : probe.frame.roll) {
                v = std::bit_cast<float>(word(bytes, at));
            }
        }

        // Its position and bounds.
        for (auto* vector :
             {&probe.position,
              &probe.minimum,
              &probe.maximum,
              &probe.projection_minimum,
              &probe.projection_maximum}) {
            // Each value.
            for (auto& value : *vector) {
                value = std::bit_cast<float>(word(bytes, at));
            }
        }
    }

    // Read each influence region.
    for (auto& region : asset.influences) {
        region.capture = word(bytes, at);

        // Its axis.
        for (auto& v : region.frame.axis) {
            v = std::bit_cast<float>(word(bytes, at));
        }

        // Its pitch.
        for (auto& v : region.frame.pitch) {
            v = std::bit_cast<float>(word(bytes, at));
        }

        // Version 10 adds the roll.
        if (bytes[8] >= 10) {
            // Each roll value.
            for (auto& v : region.frame.roll) {
                v = std::bit_cast<float>(word(bytes, at));
            }
        }

        // Its bounds.
        for (auto* p : {&region.minimum, &region.maximum}) {
            // Each value.
            for (auto& v : *p) {
                v = std::bit_cast<float>(word(bytes, at));
            }
        }

        // Version 9 adds projection proxies.
        if (bytes[8] >= 9) {
            EnvironmentProjection proxy;

            // Its axis.
            for (auto& v : proxy.frame.axis) {
                v = std::bit_cast<float>(word(bytes, at));
            }

            // Its pitch.
            for (auto& v : proxy.frame.pitch) {
                v = std::bit_cast<float>(word(bytes, at));
            }

            // Version 10 adds the roll.
            if (bytes[8] >= 10) {
                // Each roll value.
                for (auto& v : proxy.frame.roll) {
                    v = std::bit_cast<float>(word(bytes, at));
                }
            }

            // Its bounds.
            for (auto* p : {&proxy.minimum, &proxy.maximum}) {
                // Each value.
                for (auto& v : *p) {
                    v = std::bit_cast<float>(word(bytes, at));
                }
            }

            region.projection = proxy;
        }
    }
}

// Retain physical colour blocks and the exact uncompressed material-response lookup.
void read_environment_payload(
    EnvironmentAsset& asset,
    std::span<const std::uint8_t> bytes,
    std::size_t& at,
    std::size_t radiance_bytes
) {
    asset.gpu_bytes.assign(bytes.begin() + at, bytes.begin() + at + radiance_bytes);
    at += radiance_bytes;
    asset.brdf.resize(std::size_t{kEnvironmentBrdfSize} * kEnvironmentBrdfSize);

    // Read each BRDF texel.
    for (auto& pixel : asset.brdf) {
        pixel = word(bytes, at);

        // An exponent of 31 is infinity or NaN.
        if (((pixel >> 6) & 31) == 31 || ((pixel >> 17) & 31) == 31 || (pixel >> 27) == 31) {
            throw std::runtime_error("nonfinite environment BRDF lookup");
        }
    }
}

// CPU tools request an expanded image; runtime loaders keep only the encoded planes.
void expand_environment(EnvironmentAsset& asset) {
    const auto decoded =
        decode_probe_texture(asset.colour_format, asset.width(), asset.brdf_row(), asset.gpu_bytes);
    asset.pixels.resize(std::size_t(asset.width()) * asset.height());

    // Pack each decoded texel.
    for (std::size_t i = 0; i < decoded.size(); ++i) {
        asset.pixels[i] = pack_environment_colour(decoded[i]);
    }

    // Copy the BRDF rows.
    for (unsigned y = 0; y < kEnvironmentBrdfSize; ++y) {
        // Each texel.
        for (unsigned x = 0; x < kEnvironmentBrdfSize; ++x) {
            asset.pixels[std::size_t(asset.brdf_row() + y) * asset.width() + x] =
                asset.brdf[y * kEnvironmentBrdfSize + x];
        }
    }
}

// Reads the current two-plane layout and rejects old versions or malformed payloads.
EnvironmentAsset read_environment(std::span<const std::uint8_t> bytes, bool expand) {
    std::vector<std::uint8_t> unpacked;

    // A compressed asset is unpacked first.
    if (is_lz4_bake_asset(bytes)) {
        unpacked = decompress_bake_asset(bytes, kMaxEnvironmentAssetBytes);
        bytes = unpacked;
    }

    std::size_t at = 0;
    auto asset = read_environment_header(bytes, at);

    const auto radiance_bytes =
        probe_texture_bytes(asset.colour_format, asset.width(), asset.brdf_row());
    const auto expected = asset.probes.size()
                              * (bytes[8] >= 10  ? 84
                                 : bytes[8] >= 7 ? 76
                                                 : 68)
                          + asset.influences.size()
                                * (bytes[8] >= 10  ? 100
                                   : bytes[8] >= 9 ? 84
                                                   : 44)
                          + radiance_bytes
                          + std::size_t{kEnvironmentBrdfSize} * kEnvironmentBrdfSize * 4;

    // Reject truncation and extra bytes before reading any boxes or GPU payload.
    if (bytes.size() - at != expected) {
        throw std::runtime_error("environment asset size mismatch");
    }

    read_environment_probes(asset, bytes, at);
    read_environment_payload(asset, bytes, at, radiance_bytes);

    // Runtime validation uses bounded row scratch rather than a full expanded HDR image.
    if (expand) {
        expand_environment(asset);
    } else {
        validate_probe_texture(
            asset.colour_format, asset.width(), asset.brdf_row(), asset.gpu_bytes
        );
    }

    asset.validate();

    return asset;
}

}  // namespace

EnvironmentAsset decode_environment(std::span<const std::uint8_t> bytes) {
    return read_environment(bytes, true);
}

EnvironmentAsset decode_gpu_environment(std::span<const std::uint8_t> bytes) {
    return read_environment(bytes, false);
}
}  // namespace openrac::lighting
