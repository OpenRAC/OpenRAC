// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Probe storage, runtime sampling and versioned GPU-format serialisation.

#include "enhanced/lighting/probes.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

#include "common/profiler.h"
#include "enhanced/lighting/bake_lz4.h"
#include "enhanced/lighting/probe_atlas.h"
#include "enhanced/lighting/probe_bricks.h"

namespace openrac::lighting {
namespace {
constexpr std::uint32_t kMagic = 0x5047524f;  // ORGP

[[noreturn]] void invalid(const char* message) {
    throw std::runtime_error(message);
}

float dot(Float3 a, Float3 b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Float3 subtract(Float3 a, Float3 b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

Float3 unit(Float3 v) {
    const float length = std::sqrt(dot(v, v));

    // The direction must be finite and not zero.
    if (!(length > 0) || !std::isfinite(length)) {
        invalid("probe direction must be finite and nonzero");
    }

    // Divide each component.
    for (float& x : v) {
        x /= length;
    }

    return v;
}

float sign(float x) {
    return x < 0 ? -1.0f : 1.0f;
}

template <std::size_t N>
bool finite(const std::array<float, N>& v) {
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); });
}

std::size_t product(std::size_t a, std::size_t b) {
    // The product must not overflow.
    if (b && a > std::numeric_limits<std::size_t>::max() / b) {
        invalid("probe size overflow");
    }

    return a * b;
}

struct MapFootprint {
    std::array<std::size_t, 4> offsets;
    std::array<float, 4> weights;
};

MapFootprint map_footprint(const ProbeGrid& grid, Float3 direction) {
    const Float2 uv = oct_encode(direction);
    const std::size_t side = grid.map_resolution + 2;
    const float px = uv[0] * static_cast<float>(grid.map_resolution) + 0.5f;
    const float py = uv[1] * static_cast<float>(grid.map_resolution) + 0.5f;
    const auto x = static_cast<std::size_t>(px);
    const auto y = static_cast<std::size_t>(py);
    const float tx = px - static_cast<float>(x);
    const float ty = py - static_cast<float>(y);
    MapFootprint result;
    for (std::size_t texel = 0; texel < 4; ++texel) {
        const std::size_t j = texel / 2;
        const std::size_t i = texel % 2;
        result.weights[texel] = (i ? tx : 1 - tx) * (j ? ty : 1 - ty);
        result.offsets[texel] = (y + j) * side + x + i;
    }
    return result;
}

template <std::size_t N, bool EncodeIrradiance = false>
std::array<float, N> map_sample(
    const std::vector<std::array<float, N>>& maps,
    const ProbeGrid& grid,
    std::size_t probe,
    const MapFootprint& footprint
) {
    std::array<float, N> result{};
    const auto offset = probe * grid.texels_per_probe();
    // Blend the four nearest texels, row by row.
    for (std::size_t texel = 0; texel < 4; ++texel) {
        const float w = footprint.weights[texel];
        const auto& value = maps[offset + footprint.offsets[texel]];

        // Each channel.
        for (std::size_t c = 0; c < N; ++c) {
            // Irradiance is blended in its encoded form.
            if constexpr (EncodeIrradiance) {
                result[c] += encode_probe_irradiance(value[c]) * w;
            } else {
                result[c] += value[c] * w;
            }
        }
    }

    return result;
}

template <std::size_t N, bool EncodeIrradiance = false>
std::array<float, N> map_sample(
    const std::vector<std::array<float, N>>& maps,
    const ProbeGrid& grid,
    std::size_t probe,
    Float3 direction
) {
    return map_sample<N, EncodeIrradiance>(maps, grid, probe, map_footprint(grid, direction));
}

void write_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    // Low byte first.
    for (unsigned i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (i * 8)));
    }
}

void write_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    write_u32(out, static_cast<std::uint32_t>(v));
    write_u32(out, static_cast<std::uint32_t>(v >> 32));
}

void write_float(std::vector<std::uint8_t>& out, float v) {
    write_u32(out, std::bit_cast<std::uint32_t>(v));
}

struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset = 0;

    std::uint32_t u32() {
        // Four bytes must be left.
        if (bytes.size() - offset < 4) {
            invalid("truncated probe asset");
        }

        std::uint32_t v = 0;

        // Low byte first.
        for (unsigned i = 0; i < 4; ++i) {
            v |= std::uint32_t{bytes[offset++]} << (8 * i);
        }

        return v;
    }

    std::uint64_t u64() {
        const auto lo = u32();

        return lo | (std::uint64_t{u32()} << 32);
    }

    float f32() { return std::bit_cast<float>(u32()); }

    // Reads one float per element of `values`.
    void floats(std::span<float> values) {
        // In order.
        for (float& value : values) {
            value = f32();
        }
    }
};

// Reads grid geometry and identity once, before packed or expanded payload validation.
ProbeGrid read_probe_grid(Reader& reader, unsigned format) {
    ProbeGrid grid;

    grid.bake_version = reader.u32();
    const auto size = reader.u32();
    // The portable format bounds game identity strings to 64 bytes.
    constexpr std::uint32_t kMaximumIdentityBytes = 64;

    // The identity is bounded independently of the payload size.
    if (!size || size > kMaximumIdentityBytes || size > reader.bytes.size() - reader.offset) {
        invalid("invalid probe identity");
    }

    grid.game_version
        .assign(reinterpret_cast<const char*>(reader.bytes.data() + reader.offset), size);
    reader.offset += size;
    grid.level = reader.u32();
    grid.scene_hash = reader.u64();
    grid.settings_hash = reader.u64();

    // Serialized axes retain their original read and arithmetic order.
    reader.floats(grid.origin);
    // The upright frame is stored as its two horizontal axis components.
    reader.floats(grid.frame.axis);

    // Format 9 adds the pitch.
    if (format >= 9) {
        reader.floats(grid.frame.pitch);
    }

    // Format 10 adds the roll.
    if (format >= 10) {
        reader.floats(grid.frame.roll);
    }

    // Spacing and dimensions determine the payload size validated by the caller.
    reader.floats(grid.spacing);

    // Read each dimension before validating the complete extent.
    for (auto& value : grid.dimensions) {
        value = reader.u32();
    }

    grid.map_resolution = reader.u32();
    grid.max_distance = reader.f32();
    grid.validate();

    return grid;
}

// Reads only the format contract; callers validate every packed texel before returning a field.
ProbeVolume read_probe_header(std::vector<std::uint8_t> bytes) {
    const profiling::Zone timing("Read probe header");
    Reader reader{bytes};

    // Files from another asset family cannot be interpreted as probes.
    if (reader.u32() != kMagic) {
        invalid("unknown probe asset format");
    }

    const auto format = reader.u32();

    // Version six retains its raw depth layout; older assets require a rebake.
    if (format != kProbeFormatVersion && format != 6 && format != 7 && format != 8 && format != 9) {
        invalid("unsupported probe file version; rebake with this version of the baker");
    }

    const ProbeGrid grid = read_probe_grid(reader, format);
    ProbeVolume volume;

    volume.grid = grid;

    // Canonical atlas dimensions must agree with the decoded grid.
    if (reader.u32() != kProbeAtlasTilesX || reader.u32() != volume.atlas_rows()) {
        invalid("unsupported probe atlas layout; rebake this level");
    }

    // Version six predates the optional ASTC depth layout.
    if (format >= 7) {
        volume.depth_format = static_cast<ProbeDepthFormat>(reader.u32());
    }

    volume.colour_format = static_cast<ProbeTextureFormat>(reader.u32());
    const auto sizes = volume.plane_sizes();
    std::size_t expected = 0;

    // Sum the plane sizes.
    for (const auto size : sizes) {
        expected += size;
    }

    // Reject truncation and trailing bytes before accessing any packed texel.
    if (bytes.size() - reader.offset != expected) {
        invalid("probe payload size mismatch");
    }

    volume.gpu_offset = reader.offset;
    volume.gpu_bytes = std::move(bytes);

    return volume;
}
}  // namespace

Float3 ProbeFrame::to_local(Float3 p) const {
    const float x = axis[0] * p[0] + axis[1] * p[1];
    const float y = -axis[1] * p[0] + axis[0] * p[1];
    const float z = -pitch[1] * x + pitch[0] * p[2];

    return {pitch[0] * x + pitch[1] * p[2], roll[0] * y + roll[1] * z, -roll[1] * y + roll[0] * z};
}

Float3 ProbeFrame::to_world(Float3 p) const {
    const float y = roll[0] * p[1] - roll[1] * p[2];
    const float z = roll[1] * p[1] + roll[0] * p[2];
    const float x = pitch[0] * p[0] - pitch[1] * z;

    return {axis[0] * x - axis[1] * y, axis[1] * x + axis[0] * y, pitch[1] * p[0] + pitch[0] * z};
}

bool ProbeFrame::valid() const {
    const auto unit = [](Float2 v) {
        return std::isfinite(v[0]) && std::isfinite(v[1])
               && std::abs(v[0] * v[0] + v[1] * v[1] - 1) < .0001f;
    };

    return unit(axis) && unit(pitch) && unit(roll);
}

std::array<float, 4> ProbeFrame::quaternion() const {
    const double y = std::atan2(axis[1], axis[0]) * .5;
    const double p = std::atan2(pitch[1], pitch[0]) * .5;
    const double r = std::atan2(roll[1], roll[0]) * .5;
    const double cy = std::cos(y);
    const double sy = std::sin(y);
    const double cp = std::cos(p);
    const double sp = std::sin(p);
    const double cr = std::cos(r);
    const double sr = std::sin(r);

    return {
        float(sr * cp * cy + cr * sp * sy),
        float(-cr * sp * cy + sr * cp * sy),
        float(cr * cp * sy + sr * sp * cy),
        float(cr * cp * cy - sr * sp * sy)
    };
}

float encode_probe_irradiance(float linear) {
    return std::pow(std::max(linear, 0.0f), 1.0f / kProbeIrradianceGamma);
}

std::size_t ProbeGrid::probe_count() const {
    return product(product(dimensions[0], dimensions[1]), dimensions[2]);
}

std::size_t ProbeGrid::texels_per_probe() const {
    return product(std::size_t{map_resolution} + 2, std::size_t{map_resolution} + 2);
}

void ProbeGrid::validate() const {
    // The bake version must match.
    if (bake_version != kProbeBakeVersion) {
        invalid("unsupported probe bake revision; rebake with this version of the baker");
    }

    // The frame, origin, spacing and distance must be finite and in range.
    if (!frame.valid() || !finite(origin) || !finite(spacing) || !std::isfinite(max_distance)
        || max_distance <= 0
        || max_distance > std::sqrt(std::numeric_limits<float>::max()) * 0.5f) {
        invalid("invalid probe world units or distance");
    }

    // Check each axis.
    for (std::size_t axis = 0; axis < 3; ++axis) {
        // At least two probes, positive spacing, and a finite far corner.
        if (dimensions[axis] < 2 || !(spacing[axis] > 0)
            || !std::isfinite(
                origin[axis] + spacing[axis] * static_cast<float>(dimensions[axis] - 1)
            )) {
            invalid("invalid probe grid extent");
        }
    }

    // The map size and game version must be in range.
    if (map_resolution < 2 || map_resolution > 256 || game_version.empty()
        || game_version.size() > 64) {
        invalid("invalid probe map resolution or game version");
    }

    // GPU atlases and index fields use 32-bit offsets. Validate before allocating.
    if (product(probe_count(), texels_per_probe()) > std::numeric_limits<std::uint32_t>::max()) {
        invalid("probe volume exceeds 32-bit map indexing");
    }
}

ProbeVolume ProbeVolume::allocate(const ProbeGrid& grid) {
    grid.validate();
    ProbeVolume out;

    out.grid = grid;
    out.probes.resize(grid.probe_count());
    const auto count = product(grid.probe_count(), grid.texels_per_probe());

    out.irradiance.resize(count);
    out.distance_moments.resize(count, {grid.max_distance, grid.max_distance * grid.max_distance});

    return out;
}

Float3 ProbeVolume::position(std::size_t probe) const {
    const auto& d = grid.dimensions;

    const std::array<std::size_t, 3> index{
        probe % d[0], (probe / d[0]) % d[1], probe / (std::size_t{d[0]} * d[1])
    };
    Float3 out{};

    // The grid position per axis.
    for (std::size_t i = 0; i < 3; ++i) {
        out[i] = grid.spacing[i] * static_cast<float>(index[i]);
    }

    out = grid.frame.to_world(out);

    // Add the origin and the probe's offset.
    for (unsigned a = 0; a < 3; ++a) {
        out[a] += grid.origin[a] + probes.at(probe).offset[a];
    }

    return out;
}

void ProbeVolume::validate() const {
    const profiling::Zone timing("Validate probe volume");

    grid.validate();
    const auto count = product(grid.probe_count(), grid.texels_per_probe());

    // A decoded field cannot advertise physical ASTC planes that it does not own.
    if (gpu_bytes.empty() && depth_format != ProbeDepthFormat::Moments) {
        invalid("decoded probe field has a compressed depth tag");
    }

    // The payload sizes must match the grid.
    if (probes.size() != grid.probe_count()
        || (gpu_bytes.empty() ? (irradiance.size() != count || distance_moments.size() != count)
                              : (!irradiance.empty() || !distance_moments.empty()))) {
        invalid("probe payload size disagrees with grid");
    }

    // Check each probe.
    for (const auto& p : probes) {
        // Its offset must be finite.
        if (!finite(p.offset)) {
            invalid("nonfinite probe relocation");
        }

        // Check each axis.
        for (std::size_t i = 0; i < 3; ++i) {
            // The offset stays within 0.45 of a cell.
            if (std::abs(grid.frame.to_local(p.offset)[i]) > grid.spacing[i] * 0.45f) {
                invalid("probe relocation exceeds cell limit");
            }
        }
    }

    // Check each irradiance texel.
    for (const auto& e : irradiance) {
        // It must be finite and not negative.
        if (!finite(e) || *std::min_element(e.begin(), e.end()) < 0) {
            invalid("invalid probe irradiance");
        }
    }

    // Check each moment texel.
    for (const auto& m : distance_moments) {
        // Both moments must be finite and within the distance range.
        if (!finite(m) || m[0] < 0 || m[0] > grid.max_distance || m[1] < 0
            || m[1] > grid.max_distance * grid.max_distance * 1.001f) {
            invalid("invalid probe distance moments");
        }
    }
}

Float2 oct_encode(Float3 direction) {
    auto n = unit(direction);
    const float scale = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
    float x = n[0] / scale;
    float y = n[1] / scale;

    // The lower half folds over the diagonals.
    if (n[2] < 0) {
        const float old = x;

        x = (1 - std::abs(y)) * sign(old);
        y = (1 - std::abs(old)) * sign(y);
    }

    return {x * 0.5f + 0.5f, y * 0.5f + 0.5f};
}

Float3 oct_decode(Float2 uv) {
    const float x = uv[0] * 2 - 1;
    const float y = uv[1] * 2 - 1;
    Float3 n{x, y, 1 - std::abs(x) - std::abs(y)};
    const float t = std::max(-n[2], 0.0f);

    n[0] -= sign(x) * t;
    n[1] -= sign(y) * t;

    return unit(n);
}

namespace {
// One gutter texel of a probe's map and the interior texel it copies, as indices within the map.
struct GutterCopy {
    std::size_t target;  // The gutter texel.
    std::size_t source;  // The interior texel.
};

// Returns the gutter copies of an `n`-texel map, row by row.
std::vector<GutterCopy> gutter_copies(std::size_t n) {
    const std::size_t side = n + 2;
    std::vector<GutterCopy> copies;

    // Each border texel, row by row.
    for (std::size_t at = 0; at < side * side; ++at) {
        const std::size_t x = at % side;
        const std::size_t y = at / side;

        // Inner texels are skipped.
        if (x != 0 && y != 0 && x != side - 1 && y != side - 1) {
            continue;
        }

        std::size_t sx = x;
        std::size_t sy = y;

        // Corners copy the far corner.
        if ((x == 0 || x == n + 1) && (y == 0 || y == n + 1)) {
            sx = x == 0 ? n : 1;
            sy = y == 0 ? n : 1;
        } else if (x == 0 || x == n + 1) {
            sx = x == 0 ? 1 : n;
            sy = n + 1 - y;
        } else {
            sx = n + 1 - x;
            sy = y == 0 ? 1 : n;
        }

        copies.push_back({y * side + x, sy * side + sx});
    }

    return copies;
}
}  // namespace

void update_probe_gutters(ProbeVolume& v) {
    v.encoded_irradiance.clear();  // the maps change; a cached encoding would be stale
    const auto n = static_cast<std::size_t>(v.grid.map_resolution);
    const auto side = n + 2;
    const auto copies = gutter_copies(n);

    // Fill each probe's border.
    for (std::size_t p = 0; p < v.probes.size(); ++p) {
        // Each gutter texel.
        for (const auto& copy : copies) {
            const auto dst = p * side * side + copy.target;
            const auto src = p * side * side + copy.source;

            v.irradiance[dst] = v.irradiance[src];
            v.distance_moments[dst] = v.distance_moments[src];
        }
    }
}

namespace {
struct ProbeCell {
    std::array<std::size_t, 3> lower{};
    Float3 fraction{};
};

Float3 biased_receiver(Float3 p, Float3 normal, float bias, Float3 view_offset) {
    // Offset the point per axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        p[axis] += normal[axis] * bias + view_offset[axis];
    }

    return p;
}

ProbeCell probe_cell(const ProbeGrid& grid, Float3 receiver) {
    const auto local = grid.frame.to_local(subtract(receiver, grid.origin));
    ProbeCell cell;

    // The cell and fraction per axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float coordinate =
            std::clamp(local[axis] / grid.spacing[axis], 0.f, float(grid.dimensions[axis] - 1));
        cell.lower[axis] =
            std::min(static_cast<std::size_t>(coordinate), std::size_t{grid.dimensions[axis] - 2});
        cell.fraction[axis] = coordinate - float(cell.lower[axis]);
    }

    return cell;
}

struct ProbeTap {
    std::size_t index;
    float weight;
};

ProbeTap probe_tap(const ProbeGrid& grid, const ProbeCell& cell, unsigned corner) {
    auto at = cell.lower;
    float weight = 1;

    // Pick the corner per axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const bool high = (corner & (1u << axis)) != 0;

        at[axis] += high ? 1 : 0;
        weight *= high ? cell.fraction[axis] : 1 - cell.fraction[axis];
    }

    return {at[0] + grid.dimensions[0] * (at[1] + grid.dimensions[1] * at[2]), weight};
}

float probe_wrap_weight(Float3 delta, float distance, Float3 normal) {
    // A probe at the point gets full weight.
    if (distance <= 1e-6f) {
        return 1;
    }

    // Normalise the offset.
    for (auto& axis : delta) {
        axis /= distance;
    }

    const float wrap = std::max(.05f, (1 - dot(delta, normal)) * .5f);

    return wrap * wrap;
}
}  // namespace

float probe_grid_support(
    const ProbeVolume& volume, Float3 p, Float3 n, float bias, Float3 view_offset
) {
    // Bad inputs have no support.
    if (!finite(p) || !finite(n) || !finite(view_offset) || !std::isfinite(bias) || bias < 0
        || !(dot(n, n) > 0)) {
        return 0;
    }

    n = unit(n);
    const auto receiver = biased_receiver(p, n, bias, view_offset);
    const auto cell = probe_cell(volume.grid, receiver);
    float support = 0;
    float valid_support = 0;

    // Each corner probe.
    for (unsigned corner = 0; corner < 8; ++corner) {
        const auto tap = probe_tap(volume.grid, cell, corner);

        // Zero weights are skipped.
        if (tap.weight <= 0) {
            continue;
        }

        const auto delta = subtract(receiver, volume.position(tap.index));
        const auto weight = tap.weight * probe_wrap_weight(delta, std::sqrt(dot(delta, delta)), n);

        support += weight;

        // Count valid probes as support.
        if (volume.probes[tap.index].valid) {
            valid_support += weight;
        }
    }

    return support > 0 ? std::clamp(valid_support / support, 0.f, 1.f) : 0;
}

namespace {
// One receiver to sample.
struct ProbeQuery {
    Float3 position;               // The receiver.
    Float3 normal;                 // Its normal.
    float bias;                    // Offset along the normal.
    bool conservative_visibility;  // True to halve the variance past the mean blocker.
    Float3 view_offset;            // Offset towards the eye.
};

// The running sums over the eight corner probes.
struct ProbeSums {
    ProbeSample out;           // Weighted gamma-space irradiance and weight.
    float support = 0;         // Weight of every corner.
    float valid_support = 0;   // Weight of the valid corners.
    float facing_support = 0;  // Weight of the valid corners in front of the receiver.
};

// Returns true when `p` lies inside the grid's box.
bool inside_grid(const ProbeGrid& grid, Float3 p) {
    const auto local = grid.frame.to_local(subtract(p, grid.origin));

    // The cell per axis.
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float coordinate = local[axis] / grid.spacing[axis];

        // Points outside the grid have no sample.
        if (coordinate < 0 || coordinate > static_cast<float>(grid.dimensions[axis] - 1)) {
            return false;
        }
    }

    return true;
}

// Adds one corner probe to the sums, weighed by its wrap, validity, side and moments.
void add_corner(
    ProbeSums& sums, const ProbeVolume& v, const ProbeQuery& q, Float3 receiver, ProbeTap tap
) {
    auto [index, weight] = tap;

    // Zero weights are skipped.
    if (weight <= 0) {
        return;
    }

    const auto position = v.position(index);
    const auto delta = subtract(receiver, position);
    const float distance = std::sqrt(dot(delta, delta));

    weight *= probe_wrap_weight(delta, distance, q.normal);

    sums.support += weight;

    // Invalid probes are skipped.
    if (!v.probes[index].valid) {
        return;
    }

    sums.valid_support += weight;
    // Filtered distance moments can mix floor hits with sky. Keep probes
    // behind the receiver plane from lighting its front, with a small
    // smooth tolerance for coplanar probes and floating-point error.
    const float side = dot(subtract(position, q.position), q.normal);
    float facing = std::clamp((side + 0.1f) / 0.1f, 0.0f, 1.0f);

    facing = facing * facing * (3 - 2 * facing);
    weight *= facing;
    sums.facing_support += weight;
    const auto moments =
        distance > 1e-6f ? map_sample(v.distance_moments, v.grid, index, unit(delta)) : Float2{};

    // Moments weigh in visibility past the mean distance, when the probe is apart from the point.
    if (distance > 1e-6f && distance > moments[0]) {
        // Sparse variance is reduced only beyond the mean blocker distance, preserving unobstructed fill.
        constexpr float kSparseVarianceScale = .5f;

        const float variance = std::max(0.0f, moments[1] - moments[0] * moments[0])
                               * (q.conservative_visibility ? kSparseVarianceScale : 1.f);
        const float difference = distance - moments[0];
        const float visibility = variance / (variance + difference * difference);

        weight *= visibility * visibility * visibility;
    }

    const auto e = v.encoded_irradiance.size() == v.irradiance.size()
                       ? map_sample(v.encoded_irradiance, v.grid, index, q.normal)
                       : map_sample<3, true>(v.irradiance, v.grid, index, q.normal);

    // Blend each channel in gamma space.
    for (std::size_t c = 0; c < 3; ++c) {
        sums.out.irradiance[c] += std::pow(e[c], kProbeIrradianceGamma * 0.5f) * weight;
    }

    sums.out.weight += weight;
}

// Returns the sample the sums make, none without valid support.
std::optional<ProbeSample> finish_sample(ProbeSums sums) {
    auto& out = sums.out;

    // Without valid support there is no sample.
    if (!(sums.valid_support > 0)) {
        return {};
    }

    out.coverage = std::clamp(sums.valid_support / sums.support, 0.0f, 1.0f);
    out.confidence = std::clamp(out.weight / sums.support, 0.0f, 1.0f);
    out.visibility =
        sums.facing_support > 0 ? std::clamp(out.weight / sums.facing_support, 0.f, 1.f) : 0;

    // A tiny total weight gives black.
    if (!(out.weight > 1e-8f)) {
        out.irradiance = {};
        return out;
    }

    // A valid local grid's occlusion is not missing data. Keep its irradiance
    // normalized normally, but smoothly darken the last 10% of visible support
    // so normalization cannot amplify a vanishing contribution into a hard edge.
    float visibility = std::clamp(out.weight / sums.facing_support / 0.1f, 0.0f, 1.0f);

    visibility = visibility * visibility * (3 - 2 * visibility);

    // Undo the gamma per channel.
    for (float& c : out.irradiance) {
        const float root = c / out.weight;

        c = root * root * visibility;
    }

    return out;
}

// Samples the grid at the receiver of `q`.
std::optional<ProbeSample> sample_probe_grid(const ProbeVolume& v, ProbeQuery q) {
    // CPU sampling needs the expanded maps.
    if (v.irradiance.empty()) {
        invalid("CPU probe sampling requires expanded offline maps");
    }

    // Bad inputs have no sample.
    if (!finite(q.position) || !finite(q.normal) || !finite(q.view_offset) || !std::isfinite(q.bias)
        || q.bias < 0 || !(dot(q.normal, q.normal) > 0)) {
        return {};
    }

    q.normal = unit(q.normal);
    const auto receiver = biased_receiver(q.position, q.normal, q.bias, q.view_offset);

    // Points outside the grid have no sample.
    if (!inside_grid(v.grid, q.position)) {
        return {};
    }

    const auto cell = probe_cell(v.grid, receiver);
    ProbeSums sums;

    // Each corner probe.
    for (unsigned corner = 0; corner < 8; ++corner) {
        add_corner(sums, v, q, receiver, probe_tap(v.grid, cell, corner));
    }

    return finish_sample(sums);
}
}  // namespace

std::optional<ProbeSample> sample_probes(
    const ProbeVolume& v, Float3 p, Float3 n, float bias, Float3 view_offset
) {
    // Sparse support can also lie across walls, especially with large cells.
    // Occluded valid probes are darkness, not missing data or full-bright GI.
    return sample_probe_grid(v, {p, n, bias, true, view_offset});
}

namespace {
BrickLightingContribution sample_brick_contribution_at_distance(
    const ProbeVolume& captures,
    std::size_t index,
    const BrickProbe& probe,
    Float3 p,
    Float3 n,
    Float3 delta,
    float distance,
    float membership,
    const MapFootprint* normal_footprint
) {
    BrickLightingContribution result;
    if (index >= captures.probes.size() || !captures.probes[index].valid) {
        return result;
    }
    const float radial = std::max(0.f, 1 - distance / probe.radius);
    const float side = std::clamp((dot(subtract(probe.position, p), n) + .1f) / .1f, 0.f, 1.f);
    const float facing = side * side * (3 - 2 * side);
    if (radial <= 0 || facing <= 0) {
        return result;
    }
    const float wrap = probe_wrap_weight(delta, distance, n);
    float weight = radial * radial * facing * wrap * membership;
    float visible = 1;
    if (distance > 1e-6f) {
        const auto moments =
            map_sample(captures.distance_moments, captures.grid, index, unit(delta));
        if (distance > moments[0]) {
            const float variance = std::max(0.f, moments[1] - moments[0] * moments[0]);
            const float difference = distance - moments[0];
            const float probability = variance / (variance + difference * difference);
            visible = probability * probability * probability;
        }
    }
    result.facing_support = weight;
    if (probe.authored) {
        const float core = std::max(0.f, 1 - distance / std::min(probe.radius, 4.f));
        result.facing_support =
            std::lerp(core * core * facing * wrap * membership, weight, visible);
    }
    result.weight = weight * visible;
    if (result.weight <= 0) {
        return result;
    }
    const auto footprint = normal_footprint ? *normal_footprint : map_footprint(captures.grid, n);
    const auto encoded =
        captures.encoded_irradiance.size() == captures.irradiance.size()
            ? map_sample(captures.encoded_irradiance, captures.grid, index, footprint)
            : map_sample<3, true>(captures.irradiance, captures.grid, index, footprint);
    for (unsigned c = 0; c < 3; ++c) {
        result.irradiance[c] = std::pow(encoded[c], kProbeIrradianceGamma * .5f) * result.weight;
    }
    return result;
}
}  // namespace

BrickLightingContribution sample_brick_contribution(
    const ProbeVolume& captures,
    std::size_t index,
    const BrickProbe& probe,
    Float3 p,
    Float3 n,
    Float3 receiver,
    float membership
) {
    const auto delta = subtract(receiver, probe.position);
    return sample_brick_contribution_at_distance(
        captures, index, probe, p, n, delta, std::sqrt(dot(delta, delta)), membership, nullptr
    );
}

namespace {
template <bool SampleLighting>
std::optional<ProbeSample> sample_free_probe_bricks_impl(
    const ProbeBricks& lookup,
    const ProbeVolume& sparse,
    const ProbeVolume& captures,
    Float3 p,
    Float3 n,
    float bias,
    Float3 view_offset,
    float& local_weight
) {
    n = unit(n);
    const auto receiver = biased_receiver(p, n, bias, view_offset);
    local_weight = lookup.spatial_coverage(receiver);
    if (local_weight <= 0) {
        return sample_probes(sparse, p, n, bias, view_offset);
    }
    const auto smooth = [](float x) {
        x = std::clamp(x, 0.f, 1.f);
        return x * x * (3 - 2 * x);
    };
    std::array<std::array<std::uint32_t, kMaxExpandedBrickCandidates>, 4> storage;
    std::array<std::span<const std::uint32_t>, 4> lists;
    std::array<float, 4> blend{};
    std::size_t active_lists = 0;
    bool needs_blend, incomplete;
    const auto current = lookup.candidate_ids(receiver, storage[0], &needs_blend, &incomplete);
    float incomplete_weight = 0;
    if (!needs_blend) {
        incomplete_weight = incomplete ? 1.f : 0.f;
        if (!current.empty()) {
            lists[active_lists++] = current;
            blend[0] = 1;
        }
    } else {
        Float3 base{}, t{};
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float coordinate = receiver[axis] * .5f - .5f;
            base[axis] = std::floor(coordinate);
            t[axis] = smooth((coordinate - base[axis] - .3125f) / .375f);
        }
        std::array<unsigned, 3> order{0, 1, 2};
        std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
            return t[a] > t[b];
        });
        const std::array<float, 4> factors{
            1 - t[order[0]], t[order[0]] - t[order[1]], t[order[1]] - t[order[2]], t[order[2]]
        };
        Float3 node{};
        for (unsigned k = 0; k < factors.size(); ++k) {
            if (factors[k] > 0) {
                Float3 position{};
                for (unsigned axis = 0; axis < 3; ++axis) {
                    position[axis] = (base[axis] + node[axis] + .5f) * 2;
                }
                const auto list =
                    lookup.candidate_ids(position, storage[active_lists], nullptr, &incomplete);
                if (incomplete) {
                    incomplete_weight += factors[k];
                }
                if (!list.empty()) {
                    const auto active = std::span(lists).first(active_lists);
                    const auto found = std::ranges::find_if(active, [&](auto existing) {
                        return std::ranges::equal(existing, list);
                    });
                    const auto index = std::size_t(found - active.begin());
                    if (index == active_lists) {
                        lists[active_lists++] = list;
                    }
                    blend[index] += factors[k];
                }
            }
            if (k < 3) {
                node[order[k]] = 1;
            }
        }
    }
    ProbeSample local;
    MapFootprint normal_footprint{};
    if constexpr (SampleLighting) {
        normal_footprint = map_footprint(captures.grid, n);
    }
    float facing_support = 0, radial_support = 0;
    constexpr auto end = std::numeric_limits<std::uint32_t>::max();
    std::array<std::size_t, 4> cursor{};
    std::array<std::uint32_t, 4> head{end, end, end, end};
    for (unsigned k = 0; k < active_lists; ++k) {
        head[k] = lists[k].front();
    }
    while (true) {
        const auto id = *std::ranges::min_element(head);
        if (id == end) {
            break;
        }
        float membership = 0;
        for (unsigned k = 0; k < active_lists; ++k) {
            if (head[k] == id) {
                membership += blend[k];
                ++cursor[k];
                head[k] = cursor[k] < lists[k].size() ? lists[k][cursor[k]] : end;
            }
        }
        const auto probe = lookup.probe(id);
        const auto delta = subtract(receiver, probe.position);
        const float distance = std::sqrt(dot(delta, delta));
        radial_support = std::max(radial_support, 1.f - distance / probe.radius);
        if constexpr (SampleLighting) {
            const auto index = probe.tile - sparse.atlas_capacity();
            const auto contribution = sample_brick_contribution_at_distance(
                captures, index, probe, p, n, delta, distance, membership, &normal_footprint
            );
            facing_support += contribution.facing_support;
            for (unsigned c = 0; c < 3; ++c) {
                local.irradiance[c] += contribution.irradiance[c];
            }
            local.weight += contribution.weight;
        }
    }
    local_weight = std::lerp(
        std::min(local_weight, smooth(3 * radial_support)), local_weight, incomplete_weight
    );
    if (local_weight <= 0) {
        return sample_probes(sparse, p, n, bias, view_offset);
    }
    if constexpr (SampleLighting) {
        if (local.weight > 0 && facing_support > 0) {
            local.confidence = std::clamp(local.weight / facing_support, 0.f, 1.f);
            local.visibility = smooth(local.weight / facing_support / .1f);
            for (auto& c : local.irradiance) {
                c /= local.weight;
                c = c * c * local.visibility;
            }
        }
    }
    local.coverage = local_weight;
    if (local_weight >= 1) {
        return local;
    }
    auto fallback = sample_probes(sparse, p, n, bias, view_offset);
    if (fallback) {
        if constexpr (SampleLighting) {
            for (unsigned c = 0; c < 3; ++c) {
                fallback->irradiance[c] =
                    std::lerp(fallback->irradiance[c], local.irradiance[c], local_weight);
            }
        }
        return fallback;
    }
    if (local_weight > 0) {
        local_weight = 1;
        return local;
    }
    return {};
}
}  // namespace

std::optional<ProbeSample> sample_free_probe_bricks(
    const ProbeBricks& lookup,
    const ProbeVolume& sparse,
    const ProbeVolume& captures,
    Float3 p,
    Float3 n,
    float bias,
    Float3 view_offset,
    float& local_weight
) {
    return sample_free_probe_bricks_impl<true>(
        lookup, sparse, captures, p, n, bias, view_offset, local_weight
    );
}

std::optional<float> free_probe_support(
    const ProbeBricks& lookup,
    const ProbeVolume& sparse,
    const ProbeVolume& captures,
    Float3 p,
    Float3 n,
    float bias,
    Float3 view_offset
) {
    float local_weight = 0;
    const auto sample = sample_free_probe_bricks_impl<false>(
        lookup, sparse, captures, p, n, bias, view_offset, local_weight
    );
    return sample ? std::optional{local_weight} : std::nullopt;
}

void validate_probe_pair(const ProbeVolume& coarse, const ProbeVolume& dense) {
    coarse.validate();
    dense.validate();
    const auto& a = coarse.grid;
    const auto& b = dense.grid;

    // Both grids must be of the same level and map layout.
    if (a.game_version != b.game_version || a.level != b.level || a.scene_hash != b.scene_hash
        || a.map_resolution != b.map_resolution) {
        invalid("local probe identity or map layout differs from level volume");
    }

    // Check each axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        // The local grid must be finer.
        if (b.spacing[axis] >= a.spacing[axis]) {
            invalid("local probe volume must be finer");
        }
    }

    // Check each corner of the local grid.
    for (unsigned corner = 0; corner < 8; ++corner) {
        Float3 local{};

        // Per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            local[axis] =
                (corner & (1u << axis)) ? b.spacing[axis] * float(b.dimensions[axis] - 1) : 0;
        }

        auto point = b.frame.to_world(local);

        // Move it into the level grid's frame.
        for (unsigned axis = 0; axis < 3; ++axis) {
            point[axis] += b.origin[axis] - a.origin[axis];
        }

        point = a.frame.to_local(point);

        // Check each axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            // The corner must be inside the level grid.
            if (point[axis] < -.001f
                || point[axis] > a.spacing[axis] * float(a.dimensions[axis] - 1) + .001f) {
                invalid("local probe volume must be contained in level volume");
            }
        }
    }
}

std::optional<ProbeSample> sample_local_probes(
    const ProbeVolume& volume, Float3 p, Float3 n, float normal_bias, Float3 view_offset
) {
    return sample_probe_grid(volume, {p, n, normal_bias, false, view_offset});
}

float probe_boundary_weight(const ProbeGrid& grid, Float3 p) {
    float edge = 1;

    p = grid.frame.to_local(subtract(p, grid.origin));

    // The distance to the nearest face per axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float coordinate = p[axis] / grid.spacing[axis];
        const float upper = static_cast<float>(grid.dimensions[axis] - 1) - coordinate;

        // A taller top apron lets surfaces leave a local grid without a visible horizontal seam.
        edge = std::min(edge, std::min(coordinate, upper * (axis == 2 ? .5f : 1.f)));
    }

    edge = std::clamp(edge, 0.0f, 1.0f);

    return edge * edge * (3 - 2 * edge);
}

// NOLINTNEXTLINE(readability-function-size): six inputs, a public API the viewer and tests call
std::optional<ProbeSample> sample_probe_volumes(
    const ProbeVolume& coarse,
    const ProbeVolume* dense,
    Float3 p,
    Float3 n,
    float normal_bias,
    Float3 view_offset
) {
    const auto local =
        dense ? sample_probe_grid(*dense, {p, n, normal_bias, false, view_offset}) : std::nullopt;
    // Missing local probes fade to coarse; blocked local visibility does not.
    const float confidence = local ? local->coverage : 0;

    const float blend =
        local ? probe_boundary_weight(dense->grid, p) * probe_support_weight(confidence) : 0;

    // A local sample at full blend wins.
    if (local && blend >= 1) {
        return local;
    }

    const auto base = sample_probes(coarse, p, n, normal_bias, view_offset);

    // Without the base, the local sample.
    if (!base) {
        return local;
    }

    // Without the local, the base sample.
    if (!local) {
        return base;
    }

    ProbeSample result = *base;

    // Blend each channel.
    for (unsigned c = 0; c < 3; ++c) {
        result.irradiance[c] = base->irradiance[c] * (1 - blend) + local->irradiance[c] * blend;
    }

    result.weight = base->weight * (1 - blend) + local->weight * blend;
    result.confidence = base->confidence * (1 - blend) + local->confidence * blend;
    result.coverage = base->coverage * (1 - blend) + local->coverage * blend;

    return result;
}

std::vector<std::uint8_t> encode_probe_header(
    const ProbeVolume& v, ProbeTextureFormat colour, ProbeDepthFormat depth
) {
    v.validate();
    std::vector<std::uint8_t> out;

    write_u32(out, kMagic);
    write_u32(out, kProbeFormatVersion);
    write_u32(out, v.grid.bake_version);
    write_u32(out, static_cast<std::uint32_t>(v.grid.game_version.size()));

    // Write the game version's bytes.
    for (char c : v.grid.game_version) {
        out.push_back(static_cast<std::uint8_t>(c));
    }

    write_u32(out, v.grid.level);
    write_u64(out, v.grid.scene_hash);
    write_u64(out, v.grid.settings_hash);

    // Supported asset revisions store origin before the upright frame and spacing.
    for (const float x : v.grid.origin) {
        write_float(out, x);
    }

    // The axis.
    for (const float x : v.grid.frame.axis) {
        write_float(out, x);
    }

    // The pitch.
    for (const float x : v.grid.frame.pitch) {
        write_float(out, x);
    }

    // The roll.
    for (const float x : v.grid.frame.roll) {
        write_float(out, x);
    }

    // The spacing.
    for (const float x : v.grid.spacing) {
        write_float(out, x);
    }

    // The dimensions.
    for (const std::uint32_t dimension : v.grid.dimensions) {
        write_u32(out, dimension);
    }

    write_u32(out, v.grid.map_resolution);
    write_float(out, v.grid.max_distance);
    write_u32(out, kProbeAtlasTilesX);
    write_u32(out, static_cast<std::uint32_t>(v.atlas_rows()));
    write_u32(out, static_cast<std::uint32_t>(depth));
    write_u32(out, static_cast<std::uint32_t>(colour));

    return out;
}

std::vector<std::uint8_t> encode_probes(const ProbeVolume& v) {
    const profiling::Zone timing("Encode probe asset");
    auto out = encode_probe_header(v, v.colour_format, v.depth_format);

    // Expanded maps are packed first.
    if (v.gpu_bytes.empty()) {
        const auto planes = pack_probe_planes(v);

        out.insert(out.end(), planes.begin(), planes.end());
    } else {
        // Write each plane.
        for (unsigned i = 0; i < v.plane_sizes().size(); ++i) {
            const auto plane = v.gpu_plane(i);

            out.insert(out.end(), plane.begin(), plane.end());
        }
    }

    return out;
}

ProbeVolume decode_gpu_probes(std::vector<std::uint8_t> bytes) {
    const profiling::Zone timing("Decode GPU probe asset");

    // A compressed asset is unpacked first.
    if (is_lz4_bake_asset(bytes)) {
        bytes = decompress_bake_asset(bytes, kMaxProbeAssetBytes);
    }

    auto volume = read_probe_header(std::move(bytes));

    read_probe_planes(volume, false);
    volume.validate();

    return volume;
}

ProbeVolume decode_probes(std::span<const std::uint8_t> bytes) {
    const profiling::Zone timing("Expand CPU probe asset");

    auto volume = read_probe_header(
        is_lz4_bake_asset(bytes) ? decompress_bake_asset(bytes, kMaxProbeAssetBytes)
                                 : std::vector<std::uint8_t>(bytes.begin(), bytes.end())
    );

    // Expansion validates the same packed channels without an earlier duplicate plane scan.
    read_probe_planes(volume, true);
    volume.gpu_bytes = std::vector<std::uint8_t>{};
    volume.gpu_offset = 0;
    volume.colour_format = ProbeTextureFormat::R11G11B10;
    volume.depth_format = ProbeDepthFormat::Moments;
    volume.validate();
    volume.encoded_irradiance.resize(volume.irradiance.size());

    // Encode each irradiance texel.
    for (std::size_t i = 0; i < volume.irradiance.size(); ++i) {
        // Each channel.
        for (unsigned c = 0; c < 3; ++c) {
            volume.encoded_irradiance[i][c] = encode_probe_irradiance(volume.irradiance[i][c]);
        }
    }

    return volume;
}

bool probe_identity_matches(
    const ProbeVolume& v,
    const std::string& version,
    std::uint32_t level,
    std::uint64_t scene,
    std::uint64_t settings
) {
    return v.grid.game_version == version && v.grid.level == level && v.grid.scene_hash == scene
           && v.grid.settings_hash == settings;
}
}  // namespace openrac::lighting
