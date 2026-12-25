// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Offline importance sampling; roughness levels use the same GGX alpha = roughness squared as water.

#include "polaris/enhanced/lighting/environment_filter.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

#include "common/profiler.h"

namespace openrac::lighting {
struct EnvironmentFilterPlan {
    struct Tap {
        std::array<std::uint32_t, 4> indices;
        std::array<float, 4> weights;
        float normal_weight;
    };

    struct Level {
        std::vector<Tap> taps;
        std::vector<std::uint32_t> offsets;
        std::vector<float> weights;
    };

    unsigned resolution = 0;
    unsigned samples = 0;
    std::vector<Level> levels;
};

namespace {
constexpr float kPi = std::numbers::pi_v<float>;

// Scalar and vector arithmetic for filtering, independent of the Embree module.
float dot(Float3 a, Float3 b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Float3 unit(Float3 a) {
    const float length = std::sqrt(dot(a, a));

    // Divide each component.
    for (auto& x : a) {
        x /= length;
    }

    return a;
}

Float3 cross(Float3 a, Float3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// Stable low-discrepancy sequence, identical on all worker counts.
Float2 sequence(unsigned i, unsigned count) {
    unsigned bits = i;

    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xaaaaaaaau) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xccccccccu) >> 2);
    bits = ((bits & 0x0f0f0f0fu) << 4) | ((bits & 0xf0f0f0f0u) >> 4);
    bits = ((bits & 0x00ff00ffu) << 8) | ((bits & 0xff00ff00u) >> 8);

    return {(float(i) + .5f) / float(count), float(bits) * 2.3283064365386963e-10f};
}

// A GGX half vector's terms for one sample, which depend only on roughness and the sample.
struct HalfVectorTerms {
    float sine;          // Sine of the angle from the normal.
    float cosine;        // Cosine of the angle from the normal.
    float angle_cosine;  // Cosine of the angle around the normal.
    float angle_sine;    // Sine of the angle around the normal.
};

// Returns the half vector's terms for `sample` at GGX `alpha`.
HalfVectorTerms half_vector_term(float alpha, Float2 sample) {
    const float cosine = std::sqrt((1 - sample[1]) / (1 + (alpha * alpha - 1) * sample[1]));
    const float sine = std::sqrt(std::max(0.f, 1 - cosine * cosine));
    const float angle = 2 * kPi * sample[0];

    return {sine, cosine, std::cos(angle), std::sin(angle)};
}

// Importance-sample a GGX half vector around the supplied surface normal.
Float3 half_vector(Float3 n, float roughness, Float2 sample) {
    const auto term = half_vector_term(roughness * roughness, sample);
    const auto tangent = unit(cross(std::abs(n[2]) < .99f ? Float3{0, 0, 1} : Float3{0, 1, 0}, n));
    const auto bitangent = cross(n, tangent);
    Float3 result{};

    // Each component.
    for (unsigned c = 0; c < 3; ++c) {
        result[c] = tangent[c] * term.sine * term.angle_cosine
                    + bitangent[c] * term.sine * term.angle_sine + n[c] * term.cosine;
    }

    return result;
}

// Cross a cube edge before reading the neighbouring source face.
std::uint32_t source_texel_index(unsigned size, unsigned face, int x, int y) {
    // Texels past the edge come from the next face.
    if (x < 0 || y < 0 || x >= int(size) || y >= int(size)) {
        const auto mapped = environment_face(environment_direction(
            face, {(float(x) + .5f) / float(size), (float(y) + .5f) / float(size)}
        ));
        face = mapped.first;
        x = std::clamp(int(mapped.second[0] * float(size)), 0, int(size) - 1);
        y = std::clamp(int(mapped.second[1] * float(size)), 0, int(size) - 1);
    }

    return (face * size + unsigned(y)) * size + unsigned(x);
}

// Bilinear cube sampling is seam-aware before convolution and at mip gutters.
EnvironmentFilterPlan::Tap source_tap(unsigned size, Float3 direction, float normal_weight) {
    const auto [face, uv] = environment_face(direction);
    const float x = uv[0] * float(size) - .5f;
    const float y = uv[1] * float(size) - .5f;
    const int ix = int(std::floor(x));
    const int iy = int(std::floor(y));
    const float fx = x - float(ix);
    const float fy = y - float(iy);
    EnvironmentFilterPlan::Tap tap{};

    tap.normal_weight = normal_weight;

    // Blend the four nearest texels.
    for (int row = 0; row < 2; ++row) {
        // Each column.
        for (int column = 0; column < 2; ++column) {
            const auto index = 2 * row + column;

            tap.indices[index] = source_texel_index(size, face, ix + column, iy + row);
            tap.weights[index] = (column ? fx : 1 - fx) * (row ? fy : 1 - fy);
        }
    }

    return tap;
}

Float3 source_sample(std::span<const Float3> faces, const EnvironmentFilterPlan::Tap& tap) {
    Float3 result{};

    for (unsigned i = 0; i < tap.indices.size(); ++i) {
        const auto value = faces[tap.indices[i]];

        for (unsigned c = 0; c < 3; ++c) {
            result[c] += value[c] * tap.weights[i];
        }
    }

    return result;
}

// half_vector's per-sample terms, computed once per level instead of once per texel, with the
// same arithmetic.
std::vector<HalfVectorTerms> half_vector_terms(float roughness, std::span<const Float2> samples) {
    std::vector<HalfVectorTerms> terms;

    terms.reserve(samples.size());
    const float alpha = roughness * roughness;

    // Precompute each sample's terms.
    for (const auto sample : samples) {
        terms.push_back(half_vector_term(alpha, sample));
    }

    return terms;
}

// Generate the same GGX sample sequence for either immediate or prepared convolution.
template <typename Store>
void filter_taps(
    unsigned size, Float3 n, float roughness, std::span<const HalfVectorTerms> terms, Store store
) {
    // Smooth surfaces take the source.
    if (roughness == 0) {
        store(source_tap(size, n, 1));
        return;
    }

    const auto tangent = unit(cross(std::abs(n[2]) < .99f ? Float3{0, 0, 1} : Float3{0, 1, 0}, n));
    const auto bitangent = cross(n, tangent);

    // Sum each sample.
    for (const auto& term : terms) {
        Float3 h{};

        // Each component.
        for (unsigned c = 0; c < 3; ++c) {
            h[c] = tangent[c] * term.sine * term.angle_cosine
                   + bitangent[c] * term.sine * term.angle_sine + n[c] * term.cosine;
        }

        const float nh = dot(n, h);
        const Float3 light{2 * nh * h[0] - n[0], 2 * nh * h[1] - n[1], 2 * nh * h[2] - n[2]};
        const float nl = std::max(0.f, dot(n, light));

        // Samples below the surface are skipped.
        if (nl <= 0) {
            continue;
        }

        store(source_tap(size, light, nl));
    }
}

// Split-sum environment convolution with the reflected direction centred on N = V.
Float3 filtered(
    std::span<const Float3> faces,
    unsigned size,
    Float3 n,
    float roughness,
    std::span<const HalfVectorTerms> terms
) {
    Float3 sum{};
    float weight = 0;

    filter_taps(size, n, roughness, terms, [&](const auto& tap) {
        const auto value = source_sample(faces, tap);

        for (unsigned c = 0; c < 3; ++c) {
            sum[c] += value[c] * tap.normal_weight;
        }
        weight += tap.normal_weight;
    });

    // Normalise each channel.
    for (auto& c : sum) {
        c /= std::max(weight, 1e-6f);
    }

    return sum;
}

// Integrate the Fresnel-independent A/B terms using water's correlated Smith visibility.
Float3 brdf(float nv, float roughness, std::span<const Float2> samples) {
    const Float3 view{std::sqrt(1 - nv * nv), 0, nv};
    const float alpha = roughness * roughness;
    const float a2 = alpha * alpha;
    Float3 result{};

    // Sum each sample.
    for (const auto sample : samples) {
        const auto h = half_vector({0, 0, 1}, roughness, sample);
        const float vh = std::max(0.f, dot(view, h));
        const float nl = 2 * vh * h[2] - nv;

        // Samples below the surface are skipped.
        if (nl <= 0) {
            continue;
        }

        const float denominator =
            nl * std::sqrt(nv * nv * (1 - a2) + a2) + nv * std::sqrt(nl * nl * (1 - a2) + a2);
        const float visible = 2 * nl * vh / std::max(denominator * h[2], 1e-6f);
        const float fresnel = std::pow(1 - vh, 5.f);

        result[0] += (1 - fresnel) * visible;
        result[1] += fresnel * visible;
    }

    // Average each channel.
    for (auto& c : result) {
        c /= float(samples.size());
    }

    return result;
}
}  // namespace

namespace {
Float3 filter_direction(unsigned face, unsigned size, unsigned x, unsigned y) {
    return environment_direction(
        face,
        {(float(std::min(x, size + 1)) - .5f) / float(size),
         (float(std::min(y, size + 1)) - .5f) / float(size)}
    );
}

// Filters capture `probe`'s faces into GGX level `mip` of the atlas.
void filter_level(
    EnvironmentAsset& asset,
    unsigned probe,
    std::span<const Float3> faces,
    unsigned mip,
    std::span<const Float2> directions
) {
    const auto column = asset.probe_x(probe);
    const unsigned size = asset.face_resolution(mip);
    const unsigned side = asset.face_pitch(mip);
    const unsigned row = asset.probe_y(probe) + asset.level_row(mip);

    // Preserve the original GGX schedule rather than treating retained mip one as a mirror.
    const float roughness =
        float(mip + kEnvironmentFirstMip) / float(asset.levels() + kEnvironmentFirstMip - 1);
    const auto terms = half_vector_terms(roughness, directions);

    // Each face.
    for (unsigned face = 0; face < 6; ++face) {
        // Each row.
        for (unsigned y = 0; y < side; ++y) {
            // Each texel.
            for (unsigned x = 0; x < side; ++x) {
                const auto direction = filter_direction(face, size, x, y);

                const std::size_t at =
                    std::size_t(row + y) * asset.width() + column + std::size_t{face} * side + x;

                asset.pixels[at] = pack_environment_colour(
                    filtered(faces, asset.resolution, direction, roughness, terms)
                );
            }
        }
    }
}

void filter_prepared_level(
    EnvironmentAsset& asset,
    unsigned probe,
    std::span<const Float3> faces,
    unsigned mip,
    const EnvironmentFilterPlan::Level& level
) {
    const auto column = asset.probe_x(probe);
    const unsigned side = asset.face_pitch(mip);
    const unsigned row = asset.probe_y(probe) + asset.level_row(mip);
    std::size_t texel = 0;

    for (unsigned face = 0; face < 6; ++face) {
        for (unsigned y = 0; y < side; ++y) {
            for (unsigned x = 0; x < side; ++x, ++texel) {
                Float3 sum{};

                for (auto i = level.offsets[texel]; i < level.offsets[texel + 1]; ++i) {
                    const auto& tap = level.taps[i];
                    const auto value = source_sample(faces, tap);

                    for (unsigned c = 0; c < 3; ++c) {
                        sum[c] += value[c] * tap.normal_weight;
                    }
                }

                for (auto& c : sum) {
                    c /= std::max(level.weights[texel], 1e-6f);
                }

                const auto at =
                    std::size_t(row + y) * asset.width() + column + std::size_t(face) * side + x;
                asset.pixels[at] = pack_environment_colour(sum);
            }
        }
    }
}
}  // namespace

std::shared_ptr<const EnvironmentFilterPlan> prepare_environment_filter(
    const EnvironmentAsset& asset, unsigned samples
) {
    const profiling::Zone zone("Prepare shared GGX filter taps");
    std::uint64_t total_texels = 0;

    for (unsigned mip = 0; mip < asset.levels(); ++mip) {
        const auto side = asset.face_pitch(mip);

        total_texels += 6ull * side * side;
    }

    constexpr std::uint64_t budget = 32ull * 1024 * 1024;

    if (samples == 0 || asset.probes.size() < 2
        || total_texels
               > budget / (std::uint64_t(samples) * sizeof(EnvironmentFilterPlan::Tap) + 8)) {
        return {};
    }

    auto plan = std::make_shared<EnvironmentFilterPlan>();

    plan->resolution = asset.resolution;
    plan->samples = samples;
    plan->levels.resize(asset.levels());
    std::vector<Float2> directions(samples);

    for (unsigned i = 0; i < samples; ++i) {
        directions[i] = sequence(i, samples);
    }

    for (unsigned mip = 0; mip < asset.levels(); ++mip) {
        auto& level = plan->levels[mip];
        const unsigned size = asset.face_resolution(mip);
        const unsigned side = asset.face_pitch(mip);

        const float roughness =
            float(mip + kEnvironmentFirstMip) / float(asset.levels() + kEnvironmentFirstMip - 1);
        const auto terms = half_vector_terms(roughness, directions);
        const auto texels = std::size_t(6) * side * side;

        level.taps.reserve(texels * samples);
        level.offsets.reserve(texels + 1);
        level.weights.reserve(texels);

        for (unsigned face = 0; face < 6; ++face) {
            for (unsigned y = 0; y < side; ++y) {
                for (unsigned x = 0; x < side; ++x) {
                    float weight = 0;

                    level.offsets.push_back(static_cast<std::uint32_t>(level.taps.size()));
                    filter_taps(
                        asset.resolution,
                        filter_direction(face, size, x, y),
                        roughness,
                        terms,
                        [&](auto tap) {
                            weight += tap.normal_weight;
                            level.taps.push_back(tap);
                        }
                    );
                    level.weights.push_back(weight);
                }
            }
        }

        level.offsets.push_back(static_cast<std::uint32_t>(level.taps.size()));
    }

    return plan;
}

void filter_environment(
    EnvironmentAsset& asset,
    unsigned probe,
    std::span<const Float3> faces,
    unsigned samples,
    const EnvironmentFilterPlan* plan
) {
    const profiling::Zone zone("Filter environment GGX mips");

    // The sample count, faces and probe must be valid.
    if (samples == 0 || faces.size() != std::size_t(6) * asset.resolution * asset.resolution
        || probe >= asset.probes.size()) {
        throw std::runtime_error("invalid environment filter input");
    }

    if (plan) {
        if (plan->resolution != asset.resolution || plan->samples != samples
            || plan->levels.size() != asset.levels()) {
            throw std::runtime_error("prepared environment filter does not match the capture");
        }

        for (unsigned mip = 0; mip < asset.levels(); ++mip) {
            filter_prepared_level(asset, probe, faces, mip, plan->levels[mip]);
        }

        return;
    }

    std::vector<Float2> directions(samples);

    // The sample directions.
    for (unsigned i = 0; i < samples; ++i) {
        directions[i] = sequence(i, samples);
    }

    // Filter each mip.
    for (unsigned mip = 0; mip < asset.levels(); ++mip) {
        filter_level(asset, probe, faces, mip, directions);
    }
}

void integrate_environment_brdf(EnvironmentAsset& asset, unsigned samples) {
    // The integration needs samples.
    if (samples == 0) {
        throw std::runtime_error("empty environment BRDF integration");
    }

    std::vector<Float2> directions(samples);

    // The sample directions.
    for (unsigned i = 0; i < samples; ++i) {
        directions[i] = sequence(i, samples);
    }

    const unsigned begin = asset.brdf_row();

    // Each row of the table.
    for (unsigned y = 0; y < kEnvironmentBrdfSize; ++y) {
        // Each texel.
        for (unsigned x = 0; x < kEnvironmentBrdfSize; ++x) {
            asset.pixels[std::size_t(begin + y) * asset.width() + x] = pack_environment_colour(brdf(
                (float(x) + .5f) / kEnvironmentBrdfSize,
                (float(y) + .5f) / kEnvironmentBrdfSize,
                directions
            ));
        }
    }
}
}  // namespace openrac::lighting
