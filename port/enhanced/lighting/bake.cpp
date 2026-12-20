// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Cached directions, probe integration and worker lifetime for offline level baking.

#include "enhanced/lighting/bake.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfenv>
#include <condition_variable>
#include <exception>
#include <map>
#include <mutex>
#include <span>
#include <thread>

#include "common/env.h"
#include "common/log.h"
#include "common/profiler.h"
#include "enhanced/lighting/bake_alignment.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_transport.h"
#include "enhanced/lighting/bake_workers.h"
#if OPENRAC_GPU_BAKE
#include "enhanced/lighting/gpu_transport.h"
#endif

namespace openrac::lighting {
namespace {
using bake_detail::add;
using bake_detail::dot;
using bake_detail::kPi;
using bake_detail::mul;
using bake_detail::Random;
using bake_detail::Scene;

// Tracing and explicit emission feed the same portable integration records.
using bake_detail::EmissionSample;
using bake_detail::ProbeLightDistribution;
using bake_detail::RaySample;

constexpr unsigned kMinAdaptiveRays = 64;
constexpr unsigned kMaxAdaptiveRays = 512;

// Sobol dimensions 1 and 2. Every aligned power-of-two block is stratified;
// a per-probe digital shift avoids using the same directions in nearby probes.
constexpr auto kAdaptiveSobol = [] {
    std::array<std::array<std::uint32_t, 2>, kMaxAdaptiveRays> points{};
    std::array<std::uint32_t, std::bit_width(kMaxAdaptiveRays - 1)> second{};
    second[0] = 0x80000000u;

    // Gray code steps for the second dimension.
    for (std::size_t i = 1; i < second.size(); ++i) {
        second[i] = second[i - 1] ^ (second[i - 1] >> 1);
    }

    // Each point flips one bit.
    for (unsigned i = 1; i < points.size(); ++i) {
        const auto bit = std::countr_zero(i);
        points[i] = {points[i - 1][0] ^ (0x80000000u >> bit), points[i - 1][1] ^ second[bit]};
    }

    return points;
}();

// Apply the probe's digital shift before mapping the Sobol point to a direction.
Float3 adaptive_direction(unsigned index, const std::array<std::uint32_t, 2>& shift) {
    const auto& point = kAdaptiveSobol[index];
    constexpr float kScale = 1.0f / 16777216.0f;
    const float u = static_cast<float>((point[0] ^ shift[0]) >> 8) * kScale;
    const float angle = static_cast<float>((point[1] ^ shift[1]) >> 8) * kScale * 2 * kPi;
    const auto z = 1 - 2 * u;
    const auto radius = std::sqrt(std::max(0.0f, 1 - z * z));

    return {radius * std::cos(angle), radius * std::sin(angle), z};
}

// A floor keeps near-black noise from consuming the whole lighting budget.
bool accumulate_lighting_error(Float3 a, Float3 b, float& sum) {
    bool converged = true;

    // Each channel's relative error.
    for (std::size_t c = 0; c < a.size(); ++c) {
        const auto error = std::abs(a[c] - b[c]) / (0.01f + 0.12f * std::max(a[c], b[c]));

        converged &= error <= 3;
        sum += error * error;
    }

    return converged;
}

// ---- Direction tables ----

// Generate the regular 2x2 footprint for reuse by all probes and volumes of this resolution.
std::vector<bake_detail::DirectionBlock> integration_directions(std::uint32_t resolution) {
    constexpr auto kLanes = bake_detail::kIntegrationLanes;
    const auto texels = std::size_t{resolution} * resolution;
    std::vector<bake_detail::DirectionBlock> directions((texels + kLanes - 1) / kLanes);

    // Each texel row.
    for (std::uint32_t y = 0; y < resolution; ++y) {
        // Each texel.
        for (std::uint32_t x = 0; x < resolution; ++x) {
            const auto texel = std::size_t{y} * resolution + x;
            auto& footprint = directions[texel / kLanes];
            const auto lane = texel % kLanes;

            // Each sample of the texel.
            for (unsigned sample = 0; sample < bake_detail::kIntegrationDirections; ++sample) {
                const unsigned column = sample % kProbeTexelSamplesPerAxis;
                const unsigned row = sample / kProbeTexelSamplesPerAxis;

                const float u = (static_cast<float>(column) + 0.5f)
                                / static_cast<float>(kProbeTexelSamplesPerAxis);
                const float v = (static_cast<float>(row) + 0.5f)
                                / static_cast<float>(kProbeTexelSamplesPerAxis);
                const auto direction = oct_decode(
                    {(static_cast<float>(x) + u) / static_cast<float>(resolution),
                     (static_cast<float>(y) + v) / static_cast<float>(resolution)}
                );
                footprint.x[sample][lane] = direction[0];
                footprint.y[sample][lane] = direction[1];
                footprint.z[sample][lane] = direction[2];
            }
        }
    }

    return directions;
}

// Probe-independent part of a primary ray; azimuth rotation stays specific to each probe.
struct PrimaryDirection {
    float z, radius, angle;
};

// Small immutable tables shared across volumes with the same resolution and rounding mode.
struct BakeDirections {
    std::vector<PrimaryDirection> primary;
    bake_detail::PlacementDirections placement;
    std::vector<bake_detail::DirectionBlock> texels;

    BakeDirections(std::uint32_t rays, std::uint32_t resolution)
        : placement(bake_detail::placement_directions()),
          texels(integration_directions(resolution)) {
        primary.reserve(rays);

        // Spread the rays over the sphere.
        for (std::uint32_t i = 0; i < rays; ++i) {
            const float z = 1 - 2 * (static_cast<float>(i) + 0.5f) / static_cast<float>(rays);

            primary.push_back(
                {z, std::sqrt(std::max(0.0f, 1 - z * z)), static_cast<float>(i) * 2.39996323f}
            );
        }
    }
};

// ---- Per-probe work ----

// Disjoint per-probe writes sharing immutable scene, settings and direction tables.
struct ProbeWork {
    const Scene& scene;                 // Prepared scene outlives all workers.
    const BakeSettings& settings;       // Immutable bake controls.
    const BakeDirections& directions;   // Immutable cached tables.
    ProbeVolume& out;                   // Workers write only their claimed probe's storage.
    std::span<const Float3> positions;  // Explicit positions for brick captures.

    Float3 position(std::size_t probe) const {
        return positions.empty() ? out.position(probe)
                                 : add(positions[probe], out.probes[probe].offset);
    }

    // Seeks a nearby geometric exit without moving a probe out of its nominal cell.
    void relocate_from_current(std::size_t probe) const {
        const auto& grid = out.grid;

        // Seek a nearby exit from geometric occupancy before baking. Keep
        // the nominal cell fixed and cap displacement to avoid moving a
        // probe into another cell. Unreachable placements remain invalid.
        const float relocation_limit =
            settings.relocation_max_fraction
            * *std::min_element(grid.spacing.begin(), grid.spacing.end());
        auto placement = classify(scene, position(probe), settings, directions.placement);

        // Stop relocation after the configured attempts or a candidate outside this cell.
        for (std::uint32_t iteration = 0;
             placement.inside && iteration < settings.relocation_iterations;
             ++iteration) {
            const auto candidate =
                add(out.probes[probe].offset,
                    mul(placement.exit_direction, placement.nearest + 4 * settings.ray_bias));

            // Relocation may not cross the cell-local displacement limit.
            if (dot(candidate, candidate) > relocation_limit * relocation_limit) {
                break;
            }

            out.probes[probe].offset = candidate;
            placement = classify(scene, position(probe), settings, directions.placement);
        }

        out.probes[probe].valid = !placement.inside;
    }

    // Retries the original position when alignment consumes an exit's displacement budget.
    void relocate(std::size_t probe) const {
        const profiling::Zone trace("Relocate probe");

        const auto initial = out.probes[probe].offset;

        relocate_from_current(probe);

        // Alignment must not discard a placement the original relocation could recover.
        if (!out.probes[probe].valid && initial != Float3{}) {
            const auto aligned = out.probes[probe].offset;

            out.probes[probe].offset = {};
            relocate_from_current(probe);

            // Retain the aligned candidate when neither starting point can leave the geometry.
            if (!out.probes[probe].valid) {
                out.probes[probe].offset = aligned;
            }
        }

        out.probes[probe].relocated = out.probes[probe].offset != initial;
    }

    // Traces the original primary sequence and independent explicit-emitter sequence.
    void sample(
        std::size_t probe, std::vector<RaySample>& rays, std::vector<EmissionSample>& emission
    ) const {
        const profiling::Zone trace("Trace probe lighting");

        const auto origin = position(probe);
        const ProbeLightDistribution nearby(scene, origin);
        const auto* distribution = nearby.local() ? &nearby : nullptr;
        Random random{settings.seed ^ (static_cast<std::uint32_t>(probe) * 747796405u)};
        const float rotation = random.next() * 2 * kPi;

        // Separate sequence: adding emitters cannot perturb first-hit moment rays.
        Random emission_random{
            settings.seed ^ (static_cast<std::uint32_t>(probe) * 747796405u) ^ 0x9e3779b9u
        };

        sample_emitters(origin, emission, emission_random, distribution);

        // Preserve primary order so transport random consumption stays independent of worker scheduling.
        for (std::uint32_t i = 0; i < settings.rays_per_probe; ++i) {
            const auto& base = directions.primary[i];
            const float angle = base.angle + rotation;

            const Float3 direction{
                base.radius * std::cos(angle), base.radius * std::sin(angle), base.z
            };
            rays[i] = trace_primary(origin, direction, random, distribution);
        }
    }

    void sample_emitters(
        Float3 origin,
        std::span<EmissionSample> emission,
        Random& random,
        const ProbeLightDistribution* distribution
    ) const {
        const profiling::Zone timing("Trace probe emitter samples");
        // Scale each light.
        for (auto& light : emission) {
            light =
                sample_emitter(scene, origin, settings.ray_bias, random, settings, distribution);
            weight_emitter(light, 1 / (4.0 * kPi));
        }
    }

    RaySample trace_primary(
        Float3 origin, Float3 direction, Random& random, const ProbeLightDistribution* distribution
    ) const {
        auto hit = scene.trace(
            origin, direction, settings.ray_bias, std::numeric_limits<float>::infinity()
        );
        // Distant geometry still blocks GI; only the stored visibility distance is capped.
        const float distance = std::min(hit.ray.tfar, out.grid.max_distance);

        return {direction, radiance(scene, settings, hit, random, distribution), distance};
    }

    // Compare independent halves of the sample budget, including the directional visibility map.
    struct Convergence {
        bool lighting = true;
        bool visibility = true;
    };

    // Running errors of a convergence test and its result so far.
    struct ConvergenceState {
        float light_error = 0;   // Summed lighting error.
        float depth_error = 0;   // Summed squared depth error.
        float spread_error = 0;  // Summed squared spread error.
        Convergence result;      // What still matches.
    };

    // Compares the first `lanes` texels of halves `a` and `b` into `state`; false once nothing
    // left can still match.
    [[nodiscard]] bool compare_halves(
        const std::array<bake_detail::IntegratedSample, bake_detail::kIntegrationLanes>& a,
        const std::array<bake_detail::IntegratedSample, bake_detail::kIntegrationLanes>& b,
        std::size_t lanes,
        bool check_lighting,
        ConvergenceState& state
    ) const {
        const auto range = out.grid.max_distance;
        auto& result = state.result;

        const auto spread = [](Float2 moments) {
            return std::sqrt(std::max(0.0f, moments[1] - moments[0] * moments[0]));
        };

        // Each lane in the block.
        for (std::size_t lane = 0; lane < lanes; ++lane) {
            // Check the lighting when asked.
            if (check_lighting && result.lighting) {
                result.lighting = accumulate_lighting_error(
                    a[lane].irradiance, b[lane].irradiance, state.light_error
                );
            }

            const auto& x = a[lane].moments;
            const auto& y = b[lane].moments;
            const auto depth_delta = std::abs(x[0] - y[0]) / (0.06f * range);
            const auto spread_delta = std::abs(spread(x) - spread(y)) / (0.08f * range);

            result.visibility &= depth_delta <= 3 && spread_delta <= 3;
            state.depth_error += depth_delta * depth_delta;
            state.spread_error += spread_delta * spread_delta;

            // Stop early once nothing left can still match.
            if (!result.visibility && (!result.lighting || !check_lighting)) {
                return false;
            }
        }

        return true;
    }

    [[nodiscard]] Convergence convergence(
        std::span<const RaySample> rays,
        std::span<const EmissionSample> emission,
        bool check_lighting
    ) const {
        const profiling::Zone timing("Check adaptive probe convergence");
        const auto half = rays.size() / 2;
        const auto emitter_half = emission.size() / 2;
        const auto range = out.grid.max_distance;
        const auto resolution = out.grid.map_resolution;
        const auto texel_count = std::size_t{resolution} * resolution;
        constexpr auto kLanes = bake_detail::kIntegrationLanes;
        ConvergenceState state;
        const auto error_limit = static_cast<float>(texel_count);

        // Each block of texels.
        for (std::size_t block = 0; block < directions.texels.size(); ++block) {
            const auto& texels = directions.texels[block];

            const auto integrate_half = [&](std::span<const RaySample> samples,
                                            std::span<const EmissionSample> lights) {
                if (check_lighting && state.result.lighting) {
                    return bake_detail::integrate_probe_block(
                        texels, samples, lights, settings.distance_exponent, range
                    );
                }
                return bake_detail::integrate_probe_visibility_block(
                    texels, samples, settings.distance_exponent, range
                );
            };
            const auto a = integrate_half(rays.first(half), emission.first(emitter_half));
            const auto b = integrate_half(rays.last(half), emission.last(emitter_half));

            const auto lanes = std::min(kLanes, texel_count - block * kLanes);

            // Stop early once nothing left can still match.
            if (!compare_halves(a, b, lanes, check_lighting, state)) {
                return {false, false};
            }
            // Squared errors only increase, so a failed map cannot recover in later blocks.
            state.result.lighting &= state.light_error <= 3 * error_limit;
            state.result.visibility &=
                state.depth_error <= error_limit && state.spread_error <= error_limit;
            if (!state.result.visibility && (!state.result.lighting || !check_lighting)) {
                return {false, false};
            }
        }

        return state.result;
    }

    // The state of one probe's adaptive bake.
    struct AdaptiveState {
        Float3 origin{};                                       // The probe.
        const ProbeLightDistribution* distribution = nullptr;  // Nearby lights, or null.
        Random transport;                                      // Transport sequence.
        Random emitter;                                        // Emitter sequence.
        std::array<std::uint32_t, 2> shift{};                  // Direction sequence shift.
        unsigned lighting_count = 0;                           // Rays when lighting settled.
        unsigned count = 0;                                    // Rays traced.
    };

    // Traces rays up to `target`; once lighting has settled, only the first hit contributes.
    void add_adaptive_rays(AdaptiveState& state, unsigned target, std::span<RaySample> rays) const {
        const profiling::Zone timing("Trace adaptive ray batch");
        // Add rays up to the target.
        for (; state.count < target; ++state.count) {
            const auto direction = adaptive_direction(state.count, state.shift);

            // Once lighting converges, only the first hit contributes.
            if (state.lighting_count) {
                const auto hit =
                    scene.trace(state.origin, direction, settings.ray_bias, out.grid.max_distance);
                rays[state.count] = {direction, {}, hit.ray.tfar};
            } else {
                rays[state.count] =
                    trace_primary(state.origin, direction, state.transport, state.distribution);
            }
        }
    }

    [[nodiscard]] std::pair<unsigned, unsigned> bake_adaptive(
        std::size_t probe, std::span<RaySample> rays, std::span<EmissionSample> emission
    ) const {
        const profiling::Zone trace("Trace adaptive probe lighting");
        const auto origin = position(probe);
        const ProbeLightDistribution nearby(scene, origin);
        const auto seed = settings.seed ^ (static_cast<std::uint32_t>(probe) * 747796405u);

        AdaptiveState state{
            origin, nearby.local() ? &nearby : nullptr, Random{seed}, Random{seed ^ 0x9e3779b9u}
        };
        Random orientation{seed ^ 0x85ebca6bu};

        // Shift each axis.
        for (auto& axis : state.shift) {
            orientation.next();
            axis = orientation.state;
        }

        // Double the rays until the result settles.
        for (unsigned target = kMinAdaptiveRays;; target *= 2) {
            const auto first = state.count;
            const auto lighting_count = state.lighting_count;

            add_adaptive_rays(state, target, rays);
            const auto count = state.count;

            // The emitter sequence is independent of the transport sequence.
            if (!emission.empty() && !lighting_count) {
                sample_emitters(
                    origin,
                    emission.subspan(first, count - first),
                    state.emitter,
                    state.distribution
                );
            }

            const auto primary = rays.first(count);
            const auto radiance_count = lighting_count ? lighting_count : count;
            const auto lights = emission.first(emission.empty() ? 0 : radiance_count);

            const auto result = count == kMaxAdaptiveRays
                                    ? Convergence{}
                                    : convergence(
                                          primary,
                                          lighting_count ? std::span<EmissionSample>{} : lights,
                                          !lighting_count
                                      );

            // Integrate while either still changes.
            if (result.visibility && (lighting_count || result.lighting)) {
                integrate(probe, primary, lights, lighting_count);
                return {count, radiance_count};
            }

            // Lighting settles at this count.
            if (result.lighting && !lighting_count) {
                state.lighting_count = count;
            }
        }
    }

    // Writes integrated texels while leaving odd-resolution tail lanes outside the gutters.
    void integrate(
        std::size_t probe,
        std::span<const RaySample> rays,
        std::span<const EmissionSample> emission,
        std::size_t lighting_ray_count = 0
    ) const {
        const profiling::Zone trace("Integrate probe maps");

        const auto& grid = out.grid;
        const auto resolution = grid.map_resolution;
        const auto side = resolution + 2;
        const auto texel_count = std::size_t{resolution} * resolution;

        // Each SIMD block accumulates the same ordered samples into independent texel lanes.
        for (std::size_t block = 0; block < directions.texels.size(); ++block) {
            const auto samples = bake_detail::integrate_probe_block(
                directions.texels[block],
                rays,
                emission,
                settings.distance_exponent,
                grid.max_distance,
                lighting_ray_count
            );

            // Store active texels into the bordered probe map.
            for (std::size_t lane = 0; lane < bake_detail::kIntegrationLanes; ++lane) {
                const auto texel = block * bake_detail::kIntegrationLanes + lane;

                // Odd resolutions leave inactive lanes in the final block; never write them into gutters.
                if (texel >= texel_count) {
                    break;
                }

                const auto at = probe * grid.texels_per_probe() + (texel / resolution + 1) * side
                                + texel % resolution + 1;
                out.irradiance[at] = samples[lane].irradiance;
                out.distance_moments[at] = samples[lane].moments;
            }
        }
    }

    // Completes one probe using buffers private to its worker.
    std::pair<unsigned, unsigned> bake(
        std::size_t probe, std::vector<RaySample>& rays, std::vector<EmissionSample>& emission
    ) const {
        relocate(probe);

        // Adaptive rays use their own path.
        if (settings.adaptive_rays) {
            return bake_adaptive(probe, rays, emission);
        }

        sample(probe, rays, emission);
        integrate(probe, rays, emission);

        return {settings.rays_per_probe, settings.rays_per_probe};
    }
};

// ---- Worker coordination ----

// Worker coordination; callbacks remain on the caller, and failures stop further claims.
class BakeWorkers {
public:
    // Borrows the per-volume work and callback until run() has joined every worker.
    BakeWorkers(
        const ProbeWork& work,
        const std::function<void(std::size_t, std::size_t)>& progress,
        std::uint32_t thread_count,
        BakeThreadPool* pool
    )
        : m_work(work),
          m_progress(progress),
          m_thread_count(thread_count),
          m_pool(pool) {
        // Workers inherit the caller's arithmetic environment, including directed rounding.
        if (std::fegetenv(&m_environment) != 0) {
            throw std::runtime_error("could not read bake floating-point environment");
        }
    }

    // Runs serially on the caller or joins a set of workers before propagating their first error.
    void run() {
        // The serial path invokes progress at each probe without a condition-variable handoff.
        if (inline_progress()) {
            // Concurrent level controllers must share even the single-thread execution budget.
            if (m_pool) {
                const auto result = m_pool->run(1, [this] { worker(); });

                // A failed bake is an error.
                if (!result) {
                    throw std::runtime_error(result.error().message);
                }
            } else {
                worker();
            }
        } else {
            run_parallel();
        }

        // Joined workers can no longer modify the stored exception.
        if (m_failure) {
            std::rethrow_exception(m_failure);
        }

        // Report the adaptive counts.
        if (m_work.settings.adaptive_rays) {
            log::info(
                "adaptive probe rays: 64={} 128={} 256={} 512={}",
                m_ray_counts[0].load(),
                m_ray_counts[1].load(),
                m_ray_counts[2].load(),
                m_ray_counts[3].load()
            );
            log::info("adaptive visibility-only rays: {}", m_visibility_only.load());
        }
    }

private:
    // Only a direct serial worker may invoke progress from inside the tracing loop.
    [[nodiscard]] bool inline_progress() const {
        return m_thread_count == 1 && (!m_pool || m_pool->size() == 1);
    }

    const ProbeWork& m_work;  // Borrowed immutable work descriptor with disjoint output writes.
    const std::function<void(std::size_t, std::size_t)>& m_progress;  // Caller-thread callback.
    std::uint32_t m_thread_count;        // Fixed before any worker starts.
    BakeThreadPool* m_pool;              // Borrowed optional pool; run() drains its tasks.
    std::fenv_t m_environment;           // Caller arithmetic environment copied to worker threads.
    std::atomic<std::size_t> m_next{0};  // Atomic probe claim shared by workers.
    std::atomic<bool> m_stopped{false};  // Atomic cancellation flag shared by caller and workers.
    std::array<std::atomic<std::size_t>, 4> m_ray_counts{};
    std::atomic<std::size_t> m_visibility_only{0};
    std::mutex m_mutex;                 // Guards completion count and the first worker failure.
    std::condition_variable m_changed;  // Wakes the caller on completion or failure.
    std::size_t m_completed = 0;        // Guarded by m_mutex.
    std::exception_ptr m_failure;       // Guarded by m_mutex until all workers join.

    // Reports directly on the serial path or wakes the caller after publishing completion.
    void complete(std::size_t probe) {
        // Serial callbacks already run on the caller's thread.
        if (inline_progress()) {
            // An absent callback requires no progress delivery.
            if (m_progress) {
                m_progress(probe + 1, m_work.out.probes.size());
            }

            return;
        }

        {
            const std::lock_guard lock(m_mutex);
            ++m_completed;
        }
        m_changed.notify_one();
    }

    // Retains the first worker error and wakes a caller waiting for progress.
    void fail() {
        {
            const std::lock_guard lock(m_mutex);

            // Later errors must not replace the original cause.
            if (!m_failure) {
                m_failure = std::current_exception();
            }
        }
        m_stopped.store(true, std::memory_order_relaxed);
        m_changed.notify_one();
    }

    // Record the stopping checkpoint and the samples spent on visibility alone.
    void record_adaptive_counts(unsigned count, unsigned lighting) {
        const auto bucket = std::bit_width(count / kMinAdaptiveRays) - 1;

        m_ray_counts[bucket].fetch_add(1, std::memory_order_relaxed);

        // Count the visibility-only rays.
        if (count != lighting) {
            m_visibility_only.fetch_add(count - lighting, std::memory_order_relaxed);
        }
    }

    // Claims probes until exhausted or cancelled, with private reusable ray buffers.
    void worker() {
        const profiling::Zone trace("Bake worker");

        // Every exit reports device errors or records an exception for the caller.
        try {
            // The serial path already uses the caller's environment.
            if (!inline_progress() && std::fesetenv(&m_environment) != 0) {
                throw std::runtime_error("could not set bake floating-point environment");
            }

            const auto budget =
                m_work.settings.adaptive_rays ? kMaxAdaptiveRays : m_work.settings.rays_per_probe;
            std::vector<RaySample> rays(budget);
            std::vector<EmissionSample> emission(m_work.scene.emitters.empty() ? 0 : budget);

            // Cancellation stops new claims; already claimed probes may finish their disjoint writes.
            while (!m_stopped.load(std::memory_order_relaxed)) {
                const auto probe = m_next.fetch_add(1, std::memory_order_relaxed);

                // The final claims may exceed the probe count when workers finish together.
                if (probe >= m_work.out.probes.size()) {
                    break;
                }

                const auto [count, lighting] = m_work.bake(probe, rays, emission);

                // Record the adaptive counts.
                if (m_work.settings.adaptive_rays) {
                    record_adaptive_counts(count, lighting);
                }

                complete(probe);
            }

            // Embree records device errors per calling thread.
            m_work.scene.check_error();
        } catch (...) {
            fail();
        }
    }

    // Delivers completion notifications on the caller until all probes finish or a worker fails.
    void report_progress() {
        const profiling::Zone zone("Bake progress wait", profiling::ZoneColour::Idle);
        std::size_t reported = 0;

        // Completion counts may coalesce while the caller handles a callback.
        while (reported < m_work.out.probes.size()) {
            std::unique_lock lock(m_mutex);

            // Workers publish completion and failure under the same mutex before notifying.
            m_changed.wait(lock, [&] { return m_failure || m_completed > reported; });

            // Worker exceptions propagate only after joining in run_parallel().
            if (m_failure) {
                break;
            }

            reported = m_completed;
            lock.unlock();

            // Callbacks may throw and must run without holding the workers' mutex.
            if (m_progress) {
                m_progress(reported, m_work.out.probes.size());
            }
        }
    }

    // Drains borrowed tasks on every exit, including submission and callback failures.
    void run_parallel() {
        std::unique_ptr<BakeThreadPool> local;

        // Standalone callers retain their existing worker budget without owning a pool.
        if (!m_pool) {
            local = std::make_unique<BakeThreadPool>(m_thread_count);
        }

        auto& pool = m_pool ? *m_pool : *local;

        // Pool callbacks borrow this state until run() drains every task.
        const auto result = pool.run(
            m_thread_count,
            [this] { worker(); },
            [this] {
                // A failed report stops the workers and passes the error on.
                try {
                    report_progress();
                } catch (...) {
                    m_stopped.store(true, std::memory_order_relaxed);
                    throw;
                }
            }
        );

        // A failed bake is an error.
        if (!result) {
            throw std::runtime_error(result.error().message);
        }
    }
};

// Returns the worker count for `probes` probes: `requested`, or every pool or CPU thread for 0,
// capped by the shared pool and by the probe count.
std::uint32_t bake_thread_count(
    std::uint32_t requested, const BakeThreadPool* pool, std::size_t probes
) {
    std::uint32_t thread_count = requested;

    // Each probe has its own seed and disjoint storage; scheduling cannot change its arithmetic order.
    if (thread_count == 0) {
        thread_count = pool ? pool->size() : std::max(1u, std::thread::hardware_concurrency());
    }

    // A shared execution budget limits explicit per-grid requests too.
    if (pool) {
        thread_count = std::min(thread_count, pool->size());
    }

    return static_cast<std::uint32_t>(std::min<std::size_t>(thread_count, probes));
}

#if OPENRAC_GPU_BAKE
// relocate() for every probe, with each classification round as one ray-query batch.
class GpuRelocation {
public:
    // Relocates the probes of `work`, tracing on `gpu`.
    GpuRelocation(const ProbeWork& work, bake_detail::GpuTransport& gpu)
        : m_out(work.out),
          m_settings(work.settings),
          m_pairs(work.directions.placement),
          m_gpu(gpu),
          m_limit(
              m_settings.relocation_max_fraction
              * *std::min_element(m_out.grid.spacing.begin(), m_out.grid.spacing.end())
          ) {}

    // Moves every probe out of geometry, retrying from the aligned position those that fail.
    void run() {
        const auto count = m_out.probes.size();

        std::vector<Float3> initial(count);
        std::vector<std::size_t> all(count);

        // Save each probe's offset.
        for (std::size_t probe = 0; probe < count; ++probe) {
            initial[probe] = m_out.probes[probe].offset;
            all[probe] = probe;
        }

        from_current(all);
        std::vector<std::size_t> retry;
        std::vector<Float3> aligned(count);

        // Retry invalid probes that had moved.
        for (std::size_t probe = 0; probe < count; ++probe) {
            // Only those.
            if (!m_out.probes[probe].valid && initial[probe] != Float3{}) {
                aligned[probe] = m_out.probes[probe].offset;
                m_out.probes[probe].offset = {};
                retry.push_back(probe);
            }
        }

        // Retry from the current offsets.
        if (!retry.empty()) {
            from_current(retry);
        }

        // Restore any that still fail.
        for (auto probe : retry) {
            // Only those.
            if (!m_out.probes[probe].valid) {
                m_out.probes[probe].offset = aligned[probe];
            }
        }

        // Mark the moved probes.
        for (std::size_t probe = 0; probe < count; ++probe) {
            m_out.probes[probe].relocated = m_out.probes[probe].offset != initial[probe];
        }
    }

private:
    // True when `placement` is inside geometry.
    [[nodiscard]] bool inside(const bake_detail::GpuPlacement& placement) const {
        return static_cast<float>(placement.inside_pairs) / static_cast<float>(m_pairs.size())
               >= m_settings.min_inside_fraction;
    }

    // Classifies the positions of `probes` in one ray-query batch.
    std::vector<bake_detail::GpuPlacement> classify(const std::vector<std::size_t>& probes) {
        std::vector<Float3> positions;

        positions.reserve(probes.size());

        // Gather the pending positions.
        for (auto probe : probes) {
            positions.push_back(m_out.position(probe));
        }

        return m_gpu.place(positions, m_pairs, 0);
    }

    // Moves each of `pending` along its exit by one step; returns those still to classify.
    std::vector<std::size_t> step(
        const std::vector<std::size_t>& pending,
        const std::vector<bake_detail::GpuPlacement>& placement
    ) {
        std::vector<std::size_t> next;

        // Each pending probe.
        for (std::size_t k = 0; k < pending.size(); ++k) {
            auto& probe = m_out.probes[pending[k]];

            // A probe outside geometry is valid.
            if (!inside(placement[k])) {
                probe.valid = true;
                continue;
            }

            const auto candidate =
                add(probe.offset,
                    mul(placement[k].exit_direction,
                        placement[k].nearest + 4 * m_settings.ray_bias));

            // A move past the limit invalidates the probe.
            if (dot(candidate, candidate) > m_limit * m_limit) {
                probe.valid = false;
                continue;
            }

            probe.offset = candidate;
            next.push_back(pending[k]);
        }

        return next;
    }

    // relocate_from_current over a set of probes, one batch per iteration.
    void from_current(std::vector<std::size_t> pending) {
        auto placement = classify(pending);

        // Move probes out of geometry over a few passes.
        for (std::uint32_t iteration = 0;
             iteration < m_settings.relocation_iterations && !pending.empty();
             ++iteration) {
            pending = step(pending, placement);
            placement =
                pending.empty() ? std::vector<bake_detail::GpuPlacement>{} : classify(pending);
        }

        // Mark each probe by where it ended.
        for (std::size_t k = 0; k < pending.size(); ++k) {
            m_out.probes[pending[k]].valid = !inside(placement[k]);
        }
    }

    ProbeVolume& m_out;                               // The probes moved.
    const BakeSettings& m_settings;                   // Relocation limits.
    const bake_detail::PlacementDirections& m_pairs;  // Placement pairs.
    bake_detail::GpuTransport& m_gpu;                 // Ray-query device.
    float m_limit;                                    // Longest move from the aligned position.
};

// Runs GpuRelocation over every probe of `work`.
void relocate_on_gpu(const ProbeWork& work, bake_detail::GpuTransport& gpu) {
    GpuRelocation(work, gpu).run();
}

// One batch of GPU-traced probes: its first probe, its size and the rays traced for it.
struct GpuBatch {
    std::size_t start = 0;                 // First probe of the batch.
    std::size_t size = 0;                  // Probes in the batch.
    std::vector<RaySample> rays;           // Each probe's rays, `rays_per_probe` apart.
    std::vector<EmissionSample> emission;  // Each ray's emitter sample, or empty.
};

// Sums of one probe's GPU and CPU rays for check_gpu.
struct GpuProbeCheck {
    std::size_t depth = 0;        // Rays with equal depth.
    std::size_t light = 0;        // Rays with equal light.
    double gpu_sum = 0;           // Light of the GPU rays.
    double cpu_sum = 0;           // Light of the CPU rays.
    double gpu_emission = 0;      // Emitter light of the GPU samples.
    double cpu_emission_sum = 0;  // Emitter light of the CPU samples.
};

// Returns the luminance of linear colour `c`.
double luminance(Float3 c) {
    return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
}

// Traces probe `i` of `batch` on the CPU and sums how it compares with the GPU's rays.
GpuProbeCheck compare_gpu_probe(const ProbeWork& work, const GpuBatch& batch, std::size_t i) {
    const auto per_probe = work.settings.rays_per_probe;
    const auto& rays = batch.rays;
    const auto& emission = batch.emission;
    std::vector<RaySample> cpu(per_probe);
    std::vector<EmissionSample> cpu_emission(emission.empty() ? 0 : per_probe);

    work.sample(batch.start + i, cpu, cpu_emission);
    GpuProbeCheck sums;

    // Sum its rays.
    for (std::uint32_t r = 0; r < per_probe; ++r) {
        const auto& g = rays[i * per_probe + r];
        const auto& c = cpu[r];

        sums.depth +=
            std::abs(g.distance - c.distance) <= 1e-3f * std::max(1.f, c.distance) ? 1 : 0;
        const double gl = luminance(g.radiance);
        const double cl = luminance(c.radiance);

        sums.light += std::abs(gl - cl) <= 1e-2 * std::max(1e-3, cl) ? 1 : 0;
        sums.gpu_sum += gl;
        sums.cpu_sum += cl;

        // Emission adds its light.
        if (!emission.empty()) {
            sums.gpu_emission += luminance(emission[i * per_probe + r].radiance_weight);
            sums.cpu_emission_sum += luminance(cpu_emission[r].radiance_weight);
        }
    }

    return sums;
}

// Traces every 16th probe of a GPU batch on the CPU too and logs how far the two differ.
void check_gpu(const ProbeWork& work, const GpuBatch& batch, const BakeExecution& execution) {
    const auto per_probe = work.settings.rays_per_probe;
    std::mutex mutex;
    double probes = 0;
    double total = 0;
    double same_depth = 0;
    double same_light = 0;
    double error_sum = 0;
    double error_max = 0;
    double emission_error = 0;
    std::vector<std::size_t> picked;

    // Check every sixteenth probe.
    for (std::size_t i = 0; i < batch.size; ++i) {
        // Only those.
        if ((batch.start + i) % 16 == 0) {
            picked.push_back(i);
        }
    }

    parallel_bake_indices(picked.size(), execution, [&](std::size_t k) {
        const auto sums = compare_gpu_probe(work, batch, picked[k]);
        const double error = std::abs(sums.gpu_sum - sums.cpu_sum) / std::max(1e-6, sums.cpu_sum);
        const double emitted = std::abs(sums.gpu_emission - sums.cpu_emission_sum)
                               / std::max(1e-6, sums.cpu_emission_sum);
        const std::lock_guard lock(mutex);
        ++probes;
        total += per_probe;
        same_depth += static_cast<double>(sums.depth);
        same_light += static_cast<double>(sums.light);
        error_sum += error;
        error_max = std::max(error_max, error);
        emission_error += emitted;
    });

    // Report the comparison.
    if (probes > 0) {
        log::info(
            "GPU check: {} probes, depth equal {:.2f}%, ray light equal {:.2f}%, probe light error "
            "mean {:.4f}% max {:.4f}%, emitter samples error mean {:.4f}%",
            probes,
            100.0 * same_depth / total,
            100.0 * same_light / total,
            100 * error_sum / probes,
            100 * error_max,
            100 * emission_error / probes
        );
    }
}

// Traces the rays of every probe of `batch` on `gpu`; `origins` is scratch.
void trace_gpu_batch(
    const ProbeWork& work,
    bake_detail::GpuTransport& gpu,
    GpuBatch& batch,
    std::vector<Float3>& origins
) {
    const auto rays_per_probe = work.settings.rays_per_probe;
    const auto start = batch.start;
    auto& rays = batch.rays;
    auto& emission = batch.emission;

    origins.clear();

    // Gather each origin.
    for (std::size_t i = 0; i < batch.size; ++i) {
        origins.push_back(work.out.position(start + i));
    }

    gpu.sample(
        origins,
        static_cast<std::uint32_t>(start),
        work.out.grid.max_distance,
        std::span(rays).first(batch.size * rays_per_probe),
        emission.empty() ? std::span<EmissionSample>{}
                         : std::span(emission).first(batch.size * rays_per_probe)
    );
}

// Integrates the GPU-traced rays of every probe of `batch` on the CPU workers.
void integrate_gpu_batch(
    const ProbeWork& work, const GpuBatch& batch, const BakeExecution& execution
) {
    const auto rays_per_probe = work.settings.rays_per_probe;
    const auto start = batch.start;
    const auto& rays = batch.rays;
    const auto& emission = batch.emission;

    parallel_bake_indices(batch.size, execution, [&](std::size_t i) {
        const auto at = i * rays_per_probe;
        work.integrate(
            start + i,
            std::span<const RaySample>(rays).subspan(at, rays_per_probe),
            emission.empty() ? std::span<const EmissionSample>{}
                             : std::span<const EmissionSample>(emission).subspan(at, rays_per_probe)
        );
    });
}

// Bakes every probe of `work` with its rays traced on `gpu`, in batches, reporting progress.
void bake_on_gpu(
    const ProbeWork& work,
    bake_detail::GpuTransport& gpu,
    const BakeExecution& execution,
    const std::function<void(std::size_t, std::size_t)>& progress
) {
    const auto count = work.out.probes.size();

    relocate_on_gpu(work, gpu);
    const auto rays_per_probe = work.settings.rays_per_probe;
    constexpr std::size_t kBatch = 8192;
    GpuBatch batch;

    batch.rays.resize(kBatch * rays_per_probe);
    batch.emission.resize(work.scene.emitters.empty() ? 0 : batch.rays.size());
    std::vector<Float3> origins;

    // Bake in batches.
    for (std::size_t start = 0; start < count; start += kBatch) {
        batch.start = start;
        batch.size = std::min(kBatch, count - start);
        trace_gpu_batch(work, gpu, batch, origins);

        // Compare with the CPU when asked.
        if (env::flag(env::Var::GpuBakeCheck)) {
            check_gpu(work, batch, execution);
        }

        integrate_gpu_batch(work, batch, execution);

        // Report progress.
        if (progress) {
            progress(start + batch.size, count);
        }
    }
}
#endif

// Reports the controller-selected alignment after all score queries have drained.
void report_alignment(const bake_detail::GridAlignment& alignment) {
    log::verbose(
        "probe alignment: offset {},{},{} score {} -> {}, near {} -> {}, inside {} -> {}",
        alignment.offset[0],
        alignment.offset[1],
        alignment.offset[2],
        alignment.before.mean,
        alignment.after.mean,
        alignment.before.near,
        alignment.after.near,
        alignment.before.inside,
        alignment.after.inside
    );
}

}  // namespace

// ---- Prepared baker ----

// The scene borrows its immutable source; the owning export outlives this implementation.
struct ProbeBaker::Impl {
    BakeSettings settings;
    Scene scene;
    BakeThreadPool* pool = nullptr;  // Borrowed execution budget, never part of bake identity.
    std::mutex direction_mutex;      // protects table creation; workers only read immutable entries
    std::map<std::pair<std::uint32_t, int>, std::unique_ptr<const BakeDirections>> direction_cache;
#if OPENRAC_GPU_BAKE
    std::unique_ptr<bake_detail::GpuTransport> gpu;  // Probe rays on the GPU (OPENRAC_GPU_BAKE).
#endif

    Impl(
        const BakeScene& input,
        const BakeSettings& options,
        std::uint32_t threads,
        BakeThreadPool* workers,
        bake_detail::EmissionAverageCache* emission_cache
    )
        : settings(options),
          scene(
              input,
              options.sunlight_direction,
              {.threads = threads,
               .pool = workers,
               .emission_cache = emission_cache,
               .prepare_nearby_mesh_lights = options.adaptive_rays,
               .high_build_quality = true}
          ),
          pool(workers) {
#if OPENRAC_GPU_BAKE
        // Use the GPU when asked and rays are fixed.
        if (!settings.adaptive_rays && env::flag(env::Var::GpuBake)) {
            gpu = bake_detail::GpuTransport::create(scene, settings);
        }
#endif
    }

    // Rounding is part of the key so reuse cannot change a later bake's arithmetic results.
    const BakeDirections& directions(std::uint32_t resolution) {
        const std::lock_guard lock(direction_mutex);
        auto& cached = direction_cache[{resolution, std::fegetround()}];

        // Build the directions once.
        if (!cached) {
            cached = std::make_unique<BakeDirections>(settings.rays_per_probe, resolution);
        }

        return *cached;
    }
};

ProbeBaker::ProbeBaker(
    const BakeScene& input,
    const BakeSettings& settings,
    std::uint32_t threads,
    BakeThreadPool* pool,
    bake_detail::EmissionAverageCache* emission_cache
) {
    const profiling::Zone trace("Prepare probe scene");

    bake_detail::validate_bake_scene(input, settings);
    m_impl = std::make_unique<Impl>(input, settings, threads, pool, emission_cache);
}

ProbeBaker::~ProbeBaker() = default;

const Scene& ProbeBaker::geometry() const {
    return m_impl->scene;
}

// ---- Probe workers ----

ProbeVolume ProbeBaker::bake(
    const ProbeGrid& grid,
    const std::function<void(std::size_t, std::size_t)>& progress,
    std::uint32_t thread_count,
    std::span<const Float3> positions
) const {
    const profiling::Zone trace("Bake probe volume");

    grid.validate();
    if (!positions.empty() && positions.size() != grid.probe_count()) {
        throw std::runtime_error("explicit probe positions must match the storage grid");
    }
    const auto& settings = m_impl->settings;

    // A grid's moment range must still leave room for the configured ray bias.
    if (settings.ray_bias >= grid.max_distance) {
        throw std::runtime_error("invalid probe bake settings");
    }

    const auto& scene = m_impl->scene;

    // Notify the caller before allocation or worker startup can fail.
    if (progress) {
        progress(0, grid.probe_count());
    }

    auto out = ProbeVolume::allocate(grid);

    thread_count = bake_thread_count(thread_count, m_impl->pool, out.probes.size());
    std::unique_ptr<BakeThreadPool> local_pool;

    // Standalone alignment and transport share one worker lifetime instead of creating separate pools.
    if (!m_impl->pool && thread_count > 1) {
        local_pool = std::make_unique<BakeThreadPool>(thread_count);
    }

    BakeExecution execution{thread_count, m_impl->pool ? m_impl->pool : local_pool.get()};
#if OPENRAC_GPU_BAKE
    execution.gpu = m_impl->gpu.get();
#endif
    if (positions.empty()) {
        report_alignment(bake_detail::align_probe_grid(scene, settings, out, execution));
    }
    const ProbeWork work{scene, settings, m_impl->directions(grid.map_resolution), out, positions};

#if OPENRAC_GPU_BAKE
    // GPU path: relocation and integration on the CPU workers, every probe ray on the device.
    if (m_impl->gpu && positions.empty()) {
        bake_on_gpu(work, *m_impl->gpu, execution, progress);
    } else
#endif
    {
        // CPU path: every probe on the CPU workers.
        BakeWorkers(work, progress, thread_count, execution.pool).run();
    }

    scene.check_error();
    update_probe_gutters(out);
    out.validate();

    return out;
}

ProbeVolume bake_probes(
    const ProbeGrid& grid,
    const BakeScene& scene,
    const BakeSettings& settings,
    const std::function<void(std::size_t, std::size_t)>& progress,
    std::uint32_t thread_count
) {
    grid.validate();
    return ProbeBaker(scene, settings, thread_count).bake(grid, progress, thread_count);
}

}  // namespace openrac::lighting
