// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the probe grid: its frames, coordinates, sampling and encoding, against values worked out
// by hand.

#include "polaris/enhanced/lighting/probes.h"

#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

#include "polaris/enhanced/lighting/probe_fit.h"
#include "tests/check.h"

using namespace openrac::lighting;

namespace {
bool near(float a, float b) {
    return std::abs(a - b) < 0.0001f;
}

template <class F>
void rejects(F operation) {
    bool rejected = false;

    // The operation must throw.
    try {
        operation();
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    CHECK(rejected);
}

ProbeVolume constant() {
    ProbeGrid grid;

    CHECK(grid.map_resolution == 6);
    CHECK(grid.texels_per_probe() == 64);
    grid.scene_hash = 123;
    grid.settings_hash = 456;
    grid.level = 1;
    auto v = ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (auto& p : v.probes) {
        p.valid = true;
    }

    // Unit radiance -> pi irradiance -> unit Lambertian illumination.
    for (auto& e : v.irradiance) {
        e = {std::numbers::pi_v<float>, 2, 0.5f};
    }

    return v;
}

void oriented_grid() {
    ProbeGrid grid;

    grid.spacing = {4, 2, 2};
    auto reference = ProbeVolume::allocate(grid);

    // Mark each probe valid.
    for (unsigned i = 0; i < reference.probes.size(); ++i) {
        reference.probes[i].valid = true;

        // Each texel.
        for (unsigned t = 0; t < grid.texels_per_probe(); ++t) {
            reference.irradiance[i * grid.texels_per_probe() + t] = {1 + float(i) * .1f, 2, 3};
            reference.distance_moments[i * grid.texels_per_probe() + t] = {32, 1024};
        }
    }

    auto rotated = reference;

    rotated.grid.origin = {5, -3, 1};
    rotated.grid.frame.axis = {.6f, .8f};
    rotated.grid.frame.pitch = {.8f, .6f};
    rotated.grid.frame.roll = {.6f, .8f};

    // Check two points.
    for (auto local : {Float3{1, 1, .5f}, Float3{3, .5f, 1.5f}}) {
        auto world = rotated.grid.frame.to_world(local);

        // Move into world space.
        for (unsigned a = 0; a < 3; ++a) {
            world[a] += rotated.grid.origin[a];
        }

        const auto a = sample_probes(reference, local, {0, 0, 1}, 0);
        const auto b = sample_probes(rotated, world, rotated.grid.frame.to_world({0, 0, 1}), 0);

        CHECK(a && b);

        // Both sample.
        if (a && b) {
            // Each channel matches.
            for (unsigned c = 0; c < 3; ++c) {
                CHECK(near(a->irradiance[c], b->irradiance[c]));
            }
        }

        CHECK(near(
            probe_boundary_weight(reference.grid, local), probe_boundary_weight(rotated.grid, world)
        ));
    }

    rotated.probes[0].offset = rotated.grid.frame.to_world({.2f, .1f, 0});
    const auto decoded = decode_probes(encode_probes(rotated));

    CHECK(decoded.grid.frame.axis == rotated.grid.frame.axis);
    CHECK(decoded.grid.frame.pitch == rotated.grid.frame.pitch);
    CHECK(decoded.grid.frame.roll == rotated.grid.frame.roll);

    // Each axis survives the round trip.
    for (unsigned a = 0; a < 3; ++a) {
        CHECK(std::abs(decoded.probes[0].offset[a] - rotated.probes[0].offset[a]) < .001f);
    }

    CHECK(encode_probes(decoded) == encode_probes(rotated));
    auto unpitched = rotated;

    unpitched.grid.frame.pitch = {1, 0};
    unpitched.grid.frame.roll = {1, 0};
    auto legacy = encode_probes(unpitched);
    const auto pitch_offset = 16 + unpitched.grid.game_version.size() + 4 + 16 + 12 + 8;
    auto version_nine = legacy;

    version_nine
        .erase(version_nine.begin() + pitch_offset + 8, version_nine.begin() + pitch_offset + 16);
    version_nine[4] = 9;
    CHECK(decode_probes(version_nine).grid.frame.roll == Float2({1, 0}));
    legacy.erase(legacy.begin() + pitch_offset, legacy.begin() + pitch_offset + 16);
    legacy[4] = 8;
    CHECK(decode_probes(legacy).grid.frame.pitch == Float2({1, 0}));
    rotated.grid.frame.axis = {1, 1};
    rejects([&] { rotated.grid.validate(); });
}

void constrained_box_search() {
    // A foreign lighting receiver occupies the empty corner of an L-shaped
    // domain. The unconstrained minimum AABB is invalid; another orientation
    // must be searched instead of abandoning fitting after that first guess.
    std::vector<Float3> points;

    // The L-shaped outline.
    for (auto xy :
         {Float2{0, 0}, Float2{8, 0}, Float2{8, 2}, Float2{2, 2}, Float2{2, 8}, Float2{0, 8}}) {
        // Below and above.
        for (float z : {-1.f, 1.f}) {
            points.push_back({xy[0], xy[1], z});
        }
    }

    const auto cost = [&](ProbeFrame frame) {
        Float3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};

        // Bound the points.
        for (auto p : points) {
            p = frame.to_local(p);

            // Per axis.
            for (unsigned a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }

        const auto foreign = frame.to_local({7, 7, 0});
        bool contains = true;

        // Check each axis.
        for (unsigned a = 0; a < 3; ++a) {
            contains &= foreign[a] >= lo[a] && foreign[a] <= hi[a];
        }

        // A box holding the foreign point is rejected.
        if (contains) {
            return double(INFINITY);
        }

        return double(hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]);
    };
    CHECK(!std::isfinite(cost({})));
    const auto fitted = search_probe_frame(points, cost, {}, false);

    CHECK(std::isfinite(cost(fitted)) && cost(fitted) <= 161);
    CHECK(fitted.pitch == Float2({1, 0}));
    CHECK(search_probe_frame(points, cost, {}, false).axis == fitted.axis);

    const ProbeFrame slope{{.8f, .6f}, {.96f, .28f}};

    points.clear();

    // A sloped box.
    for (float x : {-20.f, 20.f}) {
        // Each Y.
        for (float y : {-2.f, 2.f}) {
            // Each Z.
            for (float z : {-1.f, 1.f}) {
                points.push_back(slope.to_world({x, y, z}));
            }
        }
    }

    const auto frame = fit_probe_frame(points);
    Float3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};

    // Bound the points.
    for (auto p : points) {
        p = frame.to_local(p);

        // Per axis.
        for (unsigned a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], p[a]);
            hi[a] = std::max(hi[a], p[a]);
        }
    }

    CHECK(double(hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]) < 320.5);
}

void coordinates() {
    const Float3 directions[] =
        {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, -1}, {-1, -2, 3}, {-3, 2, -1}};

    // Check each direction.
    for (auto d : directions) {
        auto actual = oct_decode(oct_encode(d));
        float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);

        // Each axis matches.
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(near(actual[i], d[i] / length));
        }
    }

    auto v = constant();

    v.grid.origin = {-16, -32, 8};
    v.grid.spacing = {8, 16, 32};
    CHECK((v.position(0) == Float3{-16, -32, 8}));
    CHECK((v.position(7) == Float3{-8, -16, 40}));
    v.probes[7].offset = {1, -2, 3};
    CHECK((v.position(7) == Float3{-7, -18, 43}));
    v.validate();
}

void sampling() {
    auto v = constant();

    // Check three points.
    for (Float3 p : {Float3{8, 8, 8}, Float3{0, 0, 0}, Float3{16, 16, 16}}) {
        auto sample = sample_probes(v, p, {0, 0, 1});

        CHECK(sample.has_value());

        // Sampled points give pi.
        if (sample) {
            CHECK(near(sample->irradiance[0] / std::numbers::pi_v<float>, 1));
            CHECK(near(sample->irradiance[1], 2));
            CHECK(near(sample->irradiance[2], 0.5f));
        }
    }

    CHECK(!sample_probes(v, {-1, 8, 8}, {0, 0, 1}));
    CHECK(!sample_probes(v, {8, 8, 8}, {0, 0, 0}));
    CHECK(!sample_probes(v, {std::numeric_limits<float>::quiet_NaN(), 8, 8}, {0, 0, 1}));

    // Reduced sparse variance must not restore bright fill through a nearby blocker.
    for (auto& m : v.distance_moments) {
        m = {1, 5};
    }

    const auto leaking = sample_probes(v, {8, 8, 8}, {0, 0, 1});

    CHECK(leaking && leaking->confidence > 0 && leaking->confidence < 0.01f);
    const auto dense_visibility = sample_local_probes(v, {8, 8, 8}, {0, 0, 1});

    CHECK(leaking && dense_visibility && leaking->confidence < dense_visibility->confidence);

    // A leak is dark.
    if (leaking) {
        CHECK(leaking->irradiance[0] < 0.001f);
    }

    // A zero-variance first-hit shell fully hides receivers beyond the shell.
    for (auto& m : v.distance_moments) {
        m = {1, 1};
    }

    auto occluded = sample_probes(v, {8, 8, 8}, {0, 0, 1});

    CHECK(occluded && (occluded->irradiance == Float3{}));

    // Restore unoccluded distances, but only one relocated neighbour is usable.
    for (auto& m : v.distance_moments) {
        m = {1024, 1024 * 1024};
    }

    // Invalidate every probe.
    for (auto& p : v.probes) {
        p.valid = false;
    }

    CHECK(!sample_probes(v, {8, 8, 8}, {0, 0, 1}));
    v.probes[7].valid = true;
    v.probes[7].offset = {1, 1, 1};
    auto sample = sample_probes(v, {8, 8, 8}, {0, 0, 1});

    CHECK(sample.has_value());

    // The sample keeps green.
    if (sample) {
        CHECK(near(sample->irradiance[1], 2));
    }

    // Numerical errors in second moments must not produce negative variance.
    for (auto& m : v.distance_moments) {
        m = {1, 0.999999f};
    }

    occluded = sample_probes(v, {8, 8, 8}, {0, 0, 1});
    CHECK(occluded && (occluded->irradiance == Float3{}));
}

void encoded_interpolation() {
    auto v = constant();
    const auto texels = v.grid.texels_per_probe();

    // At the centre, symmetric black/bright x neighbours have equal weights.
    for (std::size_t i = 0; i < v.probes.size(); ++i) {
        // Alternate bright and dark probes.
        for (std::size_t t = 0; t < texels; ++t) {
            v.irradiance[i * texels + t] = i % 2 ? Float3{4, 1, 0} : Float3{};
        }
    }

    const auto mixed = sample_probes(v, {8, 8, 8}, {0, 0, 1});

    CHECK(mixed && near(mixed->irradiance[0], 1) && near(mixed->irradiance[1], .25f));
    // Directional filtering happens on fifth-root encoded texels first.
    // +Z samples four central texels: half encode to 2, half to 0.
    const auto side = v.grid.map_resolution + 2;

    // Half of each map is bright.
    for (std::size_t i = 0; i < v.irradiance.size(); ++i) {
        v.irradiance[i] = i % side < side / 2 ? Float3{32, 32, 32} : Float3{};
    }

    const auto filtered = sample_probes(v, {8, 8, 8}, {0, 0, 1});

    CHECK(filtered && near(filtered->irradiance[0], 1));
    // Visibility attenuation follows the square, so 50% support attenuation
    // still means half the linear light, rather than a quarter.
    v = constant();
    const float chebyshev = std::cbrt(.05f);
    const float variance = chebyshev * 192.0f / (1.0f - chebyshev);

    // Set every moment.
    for (auto& moments : v.distance_moments) {
        moments = {0, variance};
    }

    const auto attenuated = sample_local_probes(v, {8, 8, 8}, {0, 0, 1}, 0);

    CHECK(attenuated && near(attenuated->irradiance[1], 1));
    // Offline expansion and repacking preserve the quantized baked asset.
    CHECK(encode_probes(decode_probes(encode_probes(v))) == encode_probes(v));
}

void floor_side_visibility() {
    auto volume = constant();

    // Reproduce the Novalis floor: bright probes underneath, dark probes
    // above, and moment depths that incorrectly consider all eight visible.
    for (std::size_t i = 0; i < volume.probes.size(); ++i) {
        // Each texel.
        for (std::size_t t = 0; t < volume.grid.texels_per_probe(); ++t) {
            volume.irradiance[i * volume.grid.texels_per_probe() + t] =
                i < 4 ? Float3{1, 2, 3} : Float3{};
        }
    }

    const auto floor = sample_probes(volume, {8, 8, 8}, {0, 0, 1});

    CHECK(floor && (floor->irradiance == Float3{}));
    const auto underside = sample_probes(volume, {8, 8, 8}, {0, 0, -1});

    CHECK(underside && near(underside->irradiance[2], 3));

    // All valid probes behind the plane remain valid darkness, never fallback.
    for (std::size_t i = 4; i < volume.probes.size(); ++i) {
        volume.probes[i].valid = false;
    }

    const auto blocked = sample_probes(volume, {8, 8, 8}, {0, 0, 1});

    CHECK(blocked && (blocked->irradiance == Float3{}));
    // Orientation weighting must not cause dark bands when crossing a probe
    // layer in uniformly lit air. Test both sides of the smooth plane guard.
    volume = constant();
    volume.grid.dimensions = {2, 2, 3};
    volume = ProbeVolume::allocate(volume.grid);

    // Mark every probe valid.
    for (auto& probe : volume.probes) {
        probe.valid = true;
    }

    // Fill the irradiance.
    for (auto& e : volume.irradiance) {
        e = {1, 1, 1};
    }

    // Check heights around the floor.
    for (float z : {15.99f, 16.0f, 16.01f, 16.05f, 16.1f, 16.11f, 16.5f}) {
        const auto sample = sample_probes(volume, {8, 8, z}, {0, 0, 1});

        CHECK(sample && near(sample->irradiance[0], 1));
    }
}

void camera_surface_bias() {
    auto volume = constant();

    // Invalidate every probe.
    for (auto& probe : volume.probes) {
        probe.valid = false;
    }

    volume.probes[7].valid = true;

    // Set every moment.
    for (auto& moment : volume.distance_moments) {
        moment = {0.25f, 0.0625f};
    }

    const Float3 p{16, 16, 15}, n{0, 0, 1};
    const auto normal_only = sample_probes(volume, p, n, 0.5f);
    const auto view_only = sample_probes(volume, p, n, 0, {0, 0, 0.5f});
    const auto combined = sample_probes(volume, p, n, 0.5f, {0, 0, 0.5f});

    CHECK(normal_only && (normal_only->irradiance == Float3{}));
    CHECK(view_only && (view_only->irradiance == Float3{}));
    CHECK(combined && near(combined->irradiance[1], 2));
    CHECK(!sample_probes(volume, p, n, 0.5f, {0, 0, std::numeric_limits<float>::infinity()}));
}

void biased_cell_selection() {
    ProbeGrid grid;

    grid.spacing = {4, 4, 4};
    grid.dimensions = {3, 2, 2};
    auto volume = ProbeVolume::allocate(grid);

    // Mark every probe valid.
    for (auto& probe : volume.probes) {
        probe.valid = true;
    }

    // Set every moment far.
    for (auto& moment : volume.distance_moments) {
        moment = {100, 10000};
    }

    // Fill each probe.
    for (std::size_t i = 0; i < volume.probes.size(); ++i) {
        // Each texel.
        for (std::size_t t = 0; t < grid.texels_per_probe(); ++t) {
            volume.irradiance[i * grid.texels_per_probe() + t] =
                i % 3 == 0 ? Float3{1, 2, 3} : Float3{};
        }
    }

    // Just inside the rock's grid cell, its corners are dark/behind the face.
    // The biased receiver crosses to the adjacent cell with visible air probes.
    const Float3 n{-1, 0, 0};
    const auto unbiased = sample_probes(volume, {4.1f, 2, 2}, n, 0);
    const auto biased = sample_probes(volume, {4.01f, 2, 2}, n, .5f, {-.5f, 0, 0});
    const auto adjacent = sample_probes(volume, {3.99f, 2, 2}, n, .5f, {-.5f, 0, 0});

    CHECK(unbiased && near(unbiased->irradiance[0], 0));
    CHECK(biased && biased->irradiance[0] > .36f);
    CHECK(adjacent && biased && std::abs(adjacent->irradiance[0] - biased->irradiance[0]) < .05f);
    // A large bias cannot move an outside surface into valid volume coverage.
    CHECK(!sample_probes(volume, {-0.1f, 2, 2}, {1, 0, 0}, .5f));
}

void two_volumes() {
    auto coarse = constant();

    // Coarse probes are red.
    for (auto& e : coarse.irradiance) {
        e = {1, 0, 0};
    }

    auto grid = coarse.grid;

    grid.origin = {4, 4, 4};
    grid.spacing = {2, 2, 2};
    grid.dimensions = {5, 5, 5};
    auto dense = ProbeVolume::allocate(grid);

    // Mark every dense probe valid.
    for (auto& p : dense.probes) {
        p.valid = true;
    }

    // Dense probes are blue.
    for (auto& e : dense.irradiance) {
        e = {0, 0, 1};
    }

    validate_probe_pair(coarse, dense);
    const auto centre = sample_probe_volumes(coarse, &dense, {8, 8, 8}, {0, 0, 1});

    CHECK(centre && near(centre->irradiance[2], 1) && near(centre->irradiance[0], 0));
    const auto fade = sample_probe_volumes(coarse, &dense, {5, 8, 8}, {0, 0, 1});

    CHECK(fade && near(fade->irradiance[0], 0.5f) && near(fade->irradiance[2], 0.5f));

    // Check four points.
    for (float x : {3.0f, 4.0f, 12.0f, 13.0f}) {
        const auto sample = sample_probe_volumes(coarse, &dense, {x, 8, 8}, {0, 0, 1});

        CHECK(sample && near(sample->irradiance[0], 1));
    }

    // Invalidate the dense probes.
    for (auto& p : dense.probes) {
        p.valid = false;
    }

    auto fallback = sample_probe_volumes(coarse, &dense, {8, 8, 8}, {0, 0, 1});

    CHECK(fallback && near(fallback->irradiance[0], 1));

    // Mark the dense probes valid again.
    for (auto& p : dense.probes) {
        p.valid = true;
    }

    // Set the dense moments near.
    for (auto& m : dense.distance_moments) {
        m = {0.01f, 0.0001f};
    }

    fallback = sample_probe_volumes(coarse, &dense, {7, 7, 7}, {0, 0, 1});
    CHECK(fallback && near(fallback->irradiance[0], 0) && near(fallback->irradiance[2], 0));

    // Set the dense moments far.
    for (auto& m : dense.distance_moments) {
        m = {1024, 1024 * 1024};
    }

    // Invalidate the coarse probes.
    for (auto& p : coarse.probes) {
        p.valid = false;
    }

    fallback = sample_probe_volumes(coarse, &dense, {5, 8, 8}, {0, 0, 1});
    CHECK(fallback && near(fallback->irradiance[2], 1));
    CHECK(!sample_probe_volumes(coarse, &dense, {3, 8, 8}, {0, 0, 1}));
    dense.grid.scene_hash++;
    rejects([&] { validate_probe_pair(coarse, dense); });
    dense.grid.scene_hash--;
    dense.grid.origin[0] = -1;
    rejects([&] { validate_probe_pair(coarse, dense); });
    dense.grid.origin[0] = 4;
    dense.grid.spacing[0] = 16;
    rejects([&] { validate_probe_pair(coarse, dense); });
}

void internal_coverage_fade() {
    auto coarse = constant();

    // Coarse probes are red.
    for (auto& e : coarse.irradiance) {
        e = {1, 0, 0};
    }

    auto grid = coarse.grid;

    grid.origin = {4, 4, 4};
    grid.spacing = {2, 2, 2};
    grid.dimensions = {5, 5, 5};
    auto dense = ProbeVolume::allocate(grid);

    // Dense probes are blue.
    for (auto& e : dense.irradiance) {
        e = {0, 0, 1};
    }

    // A usable x=6 plane borders an internal hole starting at x=8.
    // Exercise both invalid probes and valid probes hidden by zero-variance walls.
    for (bool occluded : {false, true}) {
        const auto texels = grid.texels_per_probe();

        // Every fifth probe is usable.
        for (std::size_t i = 0; i < dense.probes.size(); ++i) {
            const bool usable = i % 5 == 1;

            dense.probes[i].valid = usable || occluded;

            // Each texel.
            for (std::size_t t = 0; t < texels; ++t) {
                dense.distance_moments[i * texels + t] =
                    usable ? Float2{1024, 1048576} : Float2{0.01f, 0.0001f};
            }
        }

        float previous = 1;

        // Step across the fade.
        for (int step = 0; step <= 1001; ++step) {
            const auto sample = sample_probe_volumes(
                coarse, &dense, {6 + static_cast<float>(step) * 0.002f, 7, 7}, {0, 0, 1}
            );
            CHECK(sample.has_value());

            // Steps without a sample are skipped.
            if (!sample) {
                continue;
            }

            const float blue = sample->irradiance[2];

            CHECK(blue <= previous + 0.0001f);
            CHECK(previous - blue < 0.03f);

            // An occluded sample is dark.
            if (occluded) {
                CHECK(near(sample->irradiance[0], 0));

                // Partial occlusion must not introduce bright coarse light.
                if (step == 500) {
                    CHECK(near(blue, 1));
                }
            } else {
                CHECK(near(sample->irradiance[0] + blue, 1));
            }

            // The first step is fully blue.
            if (step == 0) {
                CHECK(near(blue, 1));
            }

            // The last steps are almost free of blue.
            if (step >= 999) {
                CHECK(blue < 0.001f);
            }

            previous = blue;
        }
    }
}

void storage() {
    auto v = constant();

    v.probes[3].offset = {1, 2, 3};
    v.probes[4].valid = false;
    auto bytes = encode_probes(v);
    auto loaded = decode_probes(bytes);

    CHECK(loaded.probes[3].offset == v.probes[3].offset);
    CHECK(!loaded.probes[4].valid);

    // Each channel.
    for (unsigned c = 0; c < 3; ++c) {
        CHECK(std::abs(loaded.irradiance[0][c] - v.irradiance[0][c]) < 0.15f);
    }

    CHECK(loaded.distance_moments == v.distance_moments);
    CHECK(probe_identity_matches(loaded, "rac1-pal", 1, 123, 456));
    CHECK(!probe_identity_matches(loaded, "rac1-ntsc", 1, 123, 456));
    CHECK(!probe_identity_matches(loaded, "rac1-pal", 2, 123, 456));
    CHECK(!probe_identity_matches(loaded, "rac1-pal", 1, 124, 456));
    CHECK(!probe_identity_matches(loaded, "rac1-pal", 1, 123, 457));

    // Truncated files are rejected.
    for (auto size : {std::size_t{0}, std::size_t{8}, std::size_t{30}, bytes.size() - 1}) {
        rejects([&] { decode_probes(std::span(bytes).first(size)); });
    }

    bytes.push_back(0);
    rejects([&] { decode_probes(bytes); });
    bytes.pop_back();
    CHECK(loaded.grid.bake_version == kProbeBakeVersion);
    auto legacy = bytes;

    legacy.erase(legacy.begin() + 8, legacy.begin() + 12);
    legacy[4] = 1;
    rejects([&] { decode_probes(legacy); });
    legacy = bytes;
    legacy[4] = 2;
    rejects([&] { decode_probes(legacy); });
    auto future_bake = bytes;

    future_bake[8] = 255;
    rejects([&] { decode_probes(future_bake); });
    bytes[4] = 255;
    rejects([&] { decode_probes(bytes); });
    v.irradiance[0][0] = std::numeric_limits<float>::infinity();
    rejects([&] { encode_probes(v); });
    ProbeGrid bad;

    bad.dimensions[0] = 0;
    rejects([&] { ProbeVolume::allocate(bad); });
    bad.dimensions = {0xffffffffu, 0xffffffffu, 0xffffffffu};
    rejects([&] { ProbeVolume::allocate(bad); });
}

// Nearby off-direction blockers must not erase filtered fill in mixed sky footprints.
void test_sparse_mixed_sky_preserves_fill() {
    auto volume = constant();

    // Each moment.
    for (std::size_t i = 0; i < volume.distance_moments.size(); ++i) {
        // Alternating columns put a nearby blocker into every two-by-two filtering footprint.
        volume.distance_moments[i] = i % 2 ? Float2{1024, 1048576} : Float2{.25f, .0625f};
    }

    const auto sparse = sample_probes(volume, {8, 8, 8}, {0, 0, 1});
    const auto dense = sample_local_probes(volume, {8, 8, 8}, {0, 0, 1});

    CHECK(sparse && sparse->irradiance[0] > 1);
    CHECK(dense && dense->irradiance[0] > 1);
}

void gutters() {
    auto v = constant();
    const auto side = v.grid.map_resolution + 2;

    // Fill the inner texels.
    for (std::size_t y = 1; y < side - 1; ++y) {
        // Each texel.
        for (std::size_t x = 1; x < side - 1; ++x) {
            v.irradiance[y * side + x] = {static_cast<float>(x), static_cast<float>(y), 0};
        }
    }

    update_probe_gutters(v);
    CHECK(v.irradiance[0] == v.irradiance[(side - 2) * side + side - 2]);
    CHECK(v.irradiance[2 * side] == v.irradiance[(side - 3) * side + 1]);
    CHECK(v.irradiance[3] == v.irradiance[side + side - 1 - 3]);
}
}  // namespace

void full_rotation() {
    const ProbeFrame expected{
        {std::cos(.37f), std::sin(.37f)},
        {std::cos(.29f), std::sin(.29f)},
        {std::cos(.63f), std::sin(.63f)}
    };
    CHECK(expected.valid());
    const auto q = expected.quaternion();

    // Check four points.
    for (const auto p : {Float3{1, 0, 0}, Float3{0, 1, 0}, Float3{0, 0, 1}, Float3{3, -2, 5}}) {
        const auto world = expected.to_world(p), local = expected.to_local(world);

        const Float3 cross{
            q[1] * p[2] - q[2] * p[1], q[2] * p[0] - q[0] * p[2], q[0] * p[1] - q[1] * p[0]
        };
        const Float3 cross2{
            q[1] * cross[2] - q[2] * cross[1],
            q[2] * cross[0] - q[0] * cross[2],
            q[0] * cross[1] - q[1] * cross[0]
        };

        // Each axis survives the round trip.
        for (unsigned a = 0; a < 3; ++a) {
            CHECK(std::abs(local[a] - p[a]) < .00001f);
            CHECK(std::abs(world[a] - (p[a] + 2 * (cross2[a] + q[3] * cross[a]))) < .00001f);
        }
    }

    std::vector<Float3> points;

    // The box's corners.
    for (unsigned i = 0; i < 8; ++i) {
        points.push_back(
            expected.to_world({i & 1 ? 12.f : -12.f, i & 2 ? 3.f : -3.f, i & 4 ? 1.f : -1.f})
        );
    }

    const auto cost = [&](ProbeFrame frame) {
        Float3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};

        // Bound the points.
        for (auto p : points) {
            p = frame.to_local(p);

            // Per axis.
            for (unsigned a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }

        return double(hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]);
    };
    const auto fitted = search_probe_frame(points, cost, {}, true, true);

    CHECK(cost(fitted) < 24 * 6 * 2 * 1.005);
    CHECK(cost(fitted) < cost(search_probe_frame(points, cost)) * .9);
}

int main() {
    full_rotation();
    constrained_box_search();
    oriented_grid();
    coordinates();
    sampling();
    encoded_interpolation();
    floor_side_visibility();
    camera_surface_bias();
    biased_cell_selection();
    two_volumes();
    internal_coverage_fade();
    storage();
    test_sparse_mixed_sky_preserves_fill();
    gutters();

    return openrac::test::result();
}
