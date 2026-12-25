// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pipelines made ahead of their first draw: the parts of a pipeline on worker threads, the keys an
// earlier run kept, and the seed the program ships with.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>
#include <volk.h>

#include "polaris/backends/vulkan/cache/pipeline_cache_file.h"
#include "polaris/backends/vulkan/pipelines/pipeline_seed.h"
#include "polaris/backends/vulkan/pipelines/shader_compiler.h"
#include "polaris/backends/vulkan/pipelines/vk_pipelines_internal.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

namespace {

// The runs a key stays in the manifest without being made or used: a program that is no longer
// built (its shaders changed) leaves the manifest after so many runs.
constexpr std::uint32_t kManifestMaxAge = 8;

// The largest sample count a key may name (VK_SAMPLE_COUNT_64_BIT).
constexpr std::uint32_t kMostSamples = 64;

// Returns whether a key read from a manifest is one this device could make: its inputs, its
// viewports and its samples in range. A whole file can still hold a key of another device.
bool plausible_key(const PipelineKey& key) {
    const bool samples =
        key.samples != 0 && key.samples <= kMostSamples && (key.samples & (key.samples - 1)) == 0;
    return key.inputs <= static_cast<std::uint32_t>(kAttributes) && key.viewports >= 1
           && key.viewports <= g->properties.limits.maxViewports && samples
           && key.topology <= VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
           && key.mode_count <= static_cast<std::uint32_t>(kModeConstants);
}

// Gives a seed's `key` the depth and stencil format this device chose for the same targets
// (choose_depth_formats).
void take_depth_format(PipelineKey& key) {
    // The ones named by the format the recording device had.
    if (key.depth_format == VK_FORMAT_D24_UNORM_S8_UINT) {
        key.depth_format = g->depth_format;
    } else if (key.depth_format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
        key.depth_format = g->float_depth_format;
    }
}

// Returns whether a seed key's targets are ones this device draws to.
bool seed_targets_match(const PipelineKey& key) {
    const auto colour = static_cast<VkFormat>(key.colour_format);
    const auto depth = static_cast<VkFormat>(key.depth_format);
    VkFormatProperties properties{};

    // A key with a colour target needs one this device can draw to.
    if (colour != VK_FORMAT_UNDEFINED) {
        vkGetPhysicalDeviceFormatProperties(g->physical, colour, &properties);

        // Not a colour attachment here.
        if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0) {
            return false;
        }
    }

    // No depth target, or one this device can draw to.
    if (depth == VK_FORMAT_UNDEFINED) {
        return true;
    }

    vkGetPhysicalDeviceFormatProperties(g->physical, depth, &properties);

    return (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
}

// Adds this machine's saved `entries` to the manifest, each a run older, or with `seed` the
// build's seed, leaving out repeats and keys this device could not make. A seed's keys must also
// match this device's targets and its dynamic state. The seed's keys made in an earlier run are
// left out unless the driver's cache still holds them (`cached`).
void add_manifest_keys(std::span<const ManifestEntry> entries, bool seed, bool cached) {
    PipelineManifest& manifest = g->manifest;
    const std::uint32_t dynamic_fixed = fixed_state_dynamic() ? 1 : 0;

    // Each key, unless it cannot be this device's or is there already.
    for (const ManifestEntry& entry : entries) {
        ManifestKey key{};

        // A key of another size is not one of this build's.
        if (entry.key.size() != sizeof key.key) {
            continue;
        }

        std::memcpy(&key.key, entry.key.data(), sizeof key.key);
        key.key.program = entry.program;

        // The seed's own keys are never aged: they are this machine's from their first draw.
        if (seed) {
            take_depth_format(key.key);
            key.source = ManifestSource::Seed;
        } else if (entry.age == kSeedMadeAge) {
            key.source = ManifestSource::SeedMade;
        } else {
            key.age = entry.age + 1;
        }

        key.seeded = seed;
        std::string bytes = key_bytes(key.key);
        const auto known = manifest.index.find(bytes);

        // One the seed has too: known for good, however long no run draws with it.
        if (seed && known != manifest.index.end()) {
            manifest.keys[known->second].seeded = true;
        }

        const bool foreign =
            seed && (key.key.dynamic_fixed != dynamic_fixed || !seed_targets_match(key.key));

        const bool lost = key.source == ManifestSource::SeedMade && !cached;

        // Out of range for this device, made for other targets, to make again, or a repeat.
        if (!plausible_key(key.key) || foreign || lost || known != manifest.index.end()
            || manifest.keys.size() >= kManifestKeys) {
            continue;
        }

        manifest.index.emplace(std::move(bytes), manifest.keys.size());
        manifest.keys.push_back(key);
    }
}

}  // namespace

std::uint64_t pipeline_identity(const Program& p) {
    const CompiledProgram& c = p.compiled;

    // Returns the hash of one stage's SPIR-V words, two to each 64-bit word, and their count.
    const auto stage_hash = [](const std::vector<std::uint32_t>& words) {
        std::uint64_t hash = kFnvBasis;

        // Each pair of words as one, the odd last one alone.
        for (std::size_t n = 0; n < words.size(); n += 2) {
            const std::uint64_t high = n + 1 < words.size() ? words[n + 1] : 0;

            hash = (hash ^ (words[n] | (high << 32U))) * kFnvPrime;
        }

        return hash ^ words.size();
    };

    // The layout follows the material pages and the dynamic uniforms, so they are part of it.
    const std::uint64_t layout = (p.gpu_materials ? 1U : 0U) | (p.dynamic_uniforms ? 2U : 0U);

    // A program has either the first two stages or the last one.
    const std::array<std::uint64_t, 3> parts =
        {stage_hash(c.vertex), stage_hash(c.compute.empty() ? c.fragment : c.compute), layout};
    const std::uint64_t identity = hash_words(parts);

    // 0 means no identity: a program that hashes to it takes the next value.
    return identity != 0 ? identity : 1;
}

namespace {

// Queues the program's two shader parts, before anything else, so that a pipeline first needed
// mid-frame is only linked, unless they are made already: those most of its draws take (filled
// polygons, one viewport, the fixed state dynamic, any modes, either clip depth), and those of its
// keys in the manifest (a shadow's clamped depth or its five viewports). Called with the queue's
// lock held.
void queue_program_parts(const Program& p, PipelinePrewarm& w) {
    const PipelineLibraries& l = g->libraries;
    PipelineKey part;

    std::memset(&part, 0, sizeof part);
    part.program = p.serial;
    part.polygon = 0;
    part.viewports = 1;
    part.dynamic_fixed = fixed_state_dynamic() ? 1 : 0;
    part.mode_count = p.modes.empty() ? 0 : kLiveModes;

    // Queue the fragment part unless it is made already.
    if (!l.fragment.contains(key_bytes(part))) {
        w.queue.push_front({part, p.vertex, p.fragment, p.layout, PrewarmPart::Fragment});
    }

    // Queues the pre-raster part as `part` has it, once.
    const auto queue_pre_raster = [&] {
        const bool queued = std::ranges::any_of(w.queue, [&part](const PrewarmJob& job) {
            return job.part == PrewarmPart::PreRaster && same_key(job.key, part);
        });

        // Not made yet.
        if (!queued && !l.pre_raster.contains(key_bytes(part))) {
            w.queue.push_front({part, p.vertex, p.fragment, p.layout, PrewarmPart::PreRaster});
        }
    };

    // Each key of this program that some run drew with.
    for (const ManifestKey& entry : g->manifest.keys) {
        // Another program's.
        if (entry.key.program != p.identity) {
            continue;
        }

        part.polygon = entry.key.polygon;
        part.viewports = entry.key.viewports;
        part.depth_mode = entry.key.depth_mode;
        queue_pre_raster();
    }

    part.polygon = 0;
    part.viewports = 1;

    // Either clip depth.
    for (const std::uint32_t depth_mode : {0u, kClipZeroToOne}) {
        part.depth_mode = depth_mode;
        queue_pre_raster();
    }
}

// Queues each key of this program in the manifest, as a job for this link's serial, but for a
// kept program's pipeline made whole before. Called with the queue's lock held.
void queue_manifest_keys(const Program& p, PipelinePrewarm& w) {
    // Each key of the manifest.
    for (std::size_t place = 0; place < g->manifest.keys.size(); ++place) {
        ManifestKey& entry = g->manifest.keys[place];

        // Another program's key, or one of a clamped stage (a manifest of an older run).
        if (entry.key.program != p.identity || entry.key.clamp_colour != 0
            || entry.key.mode_count != p.modes.size()) {
            continue;
        }

        // The driver's cache holds it, and no run has drawn with it: it takes no memory here.
        if (entry.source == ManifestSource::SeedMade) {
            continue;
        }

        PrewarmJob job{entry.key, p.vertex, p.fragment, p.layout, PrewarmPart::Whole};

        job.key.program = p.serial;
        entry.age = 0;

        // The seed's: it becomes this machine's own only when a draw uses it.
        if (entry.source == ManifestSource::Seed) {
            job.seed = place;
        }

        // A kept program's pipeline, made whole before.
        if (const VkPipeline* made = g->pipelines.find(job.key, hash_key(job.key));
            made != nullptr && !g->libraries.linked.contains(*made)) {
            continue;
        }

        w.queue.push_back(job);
    }
}

// Queues again a kept program's pipelines still linked from parts, whose whole ones were queued
// when its last owner was deleted, as link_pipeline queued them, unless queued since `queued`.
// Called with the queue's lock held.
void queue_linked_again(const Program& p, PipelinePrewarm& w, std::size_t queued) {
    // Each pipeline made so far.
    for (const auto& [key, pipeline] : g->pipelines) {
        // Another program's, one made whole, or one of the clamped stage, never made ahead.
        if (key.program != p.serial || !g->libraries.linked.contains(pipeline)
            || key.clamp_colour != 0) {
            continue;
        }

        const bool again = std::any_of(
            w.queue.begin() + static_cast<std::ptrdiff_t>(queued),
            w.queue.end(),
            [&key](const PrewarmJob& job) {
                return job.part == PrewarmPart::Whole && same_key(job.key, key);
            }
        );

        // Queue the whole pipeline unless it is queued already.
        if (!again) {
            w.queue.push_back({key, p.vertex, p.fragment, p.layout, PrewarmPart::Whole});
        }
    }
}

// The key a compute program has in the manifest: its one pipeline, made as it links, has no state.
PipelineKey compute_key() {
    PipelineKey key;

    std::memset(&key, 0, sizeof key);
    key.samples = 1;
    key.viewports = 1;
    key.dynamic_fixed = fixed_state_dynamic() ? 1 : 0;

    return key;
}

// Whether `entry` is a key the driver does not hold yet.
bool key_waits(const ManifestKey& entry) {
    return entry.source == ManifestSource::Seed || g->manifest.cold;
}

}  // namespace

bool programs_wait() {
    return prewarm_enabled() && std::ranges::any_of(g->manifest.keys, key_waits);
}

bool program_waits(std::uint64_t identity) {
    // Its keys were queued as it linked.
    const bool linked = std::ranges::any_of(g->programs.objects, [identity](const auto& entry) {
        return entry.second.linked && entry.second.identity == identity;
    });

    return !linked && std::ranges::any_of(g->manifest.keys, [identity](const ManifestKey& entry) {
        return entry.key.program == identity && key_waits(entry);
    });
}

void settle_programs() {
    PipelinePrewarm& w = g->prewarm;

    {
        // The helpers end.
        const std::lock_guard lock(w.mutex);
        w.whole_game = false;
        w.changed.notify_all();
    }

    g->manifest.cold = false;

    // Each key left over.
    for (ManifestKey& entry : g->manifest.keys) {
        // Kept as made, so that the next run knows it.
        if (entry.source == ManifestSource::Seed) {
            entry.source = ManifestSource::SeedMade;
            ++g->manifest.added;
        }
    }
}

void prewarm_program(Program& p) {
    PipelinePrewarm& w = g->prewarm;

    p.identity = p.linked ? pipeline_identity(p) : 0;

    // A compute program's pipeline is made already.
    if (p.identity != 0 && p.compute != VK_NULL_HANDLE) {
        record_manifest_key(p, compute_key());
        return;
    }

    // Off, nothing is made ahead; and Classic draws nothing with an Enhanced program.
    if (p.identity == 0 || !prewarm_enabled() || (p.enhanced_only && !w.enhanced)) {
        return;
    }

    const std::lock_guard lock(w.mutex);
    const std::size_t queued = w.queue.size();

    // The program's two shader parts, so that a pipeline first needed mid-frame is only linked.
    // A program linked from kept objects has them already (vk-program-keep).
    if (libraries_enabled()) {
        queue_program_parts(p, w);
    }

    queue_manifest_keys(p, w);
    queue_linked_again(p, w, queued);

    // Nothing of this program to make ahead.
    if (w.queue.size() == queued) {
        return;
    }

    start_workers(w);

    // One of the whole game's.
    if (p.ahead) {
        add_helpers(w);
    }

    w.changed.notify_all();
}

void prewarm_forget(std::uint64_t serial, bool keep) {
    PipelinePrewarm& w = g->prewarm;
    std::unique_lock lock(w.mutex);

    std::erase_if(w.queue, [serial](const PrewarmJob& job) { return job.key.program == serial; });

    // The program's modules must outlive the jobs that use them.
    w.changed.wait(lock, [&w, serial] {
        return std::ranges::none_of(w.making, [serial](const auto& job) {
            return job.first.program == serial;
        });
    });

    // A kept program's pipelines and parts stay with its objects (vk-program-keep).
    if (keep) {
        take_ready(w);
        return;
    }

    // What was made for it and never drawn with: no command buffer holds it.
    std::erase_if(w.ready, [serial](const PrewarmDone& done) {
        // Another program's pipeline stays.
        if (done.key.program != serial) {
            return false;
        }

        vkDestroyPipeline(g->device, done.pipeline, nullptr);
        return true;
    });
}

void stop_pipeline_prewarm() {
    PipelinePrewarm& w = g->prewarm;

    // The workers stop after the jobs they are making, if any.
    {
        const std::lock_guard lock(w.mutex);
        w.stop = true;
        w.queue.clear();
        w.changed.notify_all();
    }

    w.workers.clear();

    // Made, never drawn with.
    for (const PrewarmDone& done : w.ready) {
        vkDestroyPipeline(g->device, done.pipeline, nullptr);
    }

    w.ready.clear();

    // A run that made pipelines ahead says how many.
    if (w.made != 0) {
        log::info("vulkan: {} pipelines and parts made ahead on the pre-warm workers", w.made);
    }

    // And a run that linked pipelines from parts, how many and how many were made whole after.
    if (g->libraries.links != 0) {
        log::info(
            "vulkan: {} pipelines linked from parts at their first draw, {} made whole since",
            g->libraries.links,
            g->libraries.replacements
        );
    }
}

void collect_prewarm() {
    // Off, or nothing made: nothing to take.
    if (!g->prewarm.started) {
        return;
    }

    PipelinePrewarm& w = g->prewarm;
    const std::unique_lock lock(w.mutex, std::try_to_lock);

    // A worker holds the lock a moment: taken at the next frame.
    if (lock.owns_lock()) {
        take_ready(w);
    }
}

void release_program_libraries(std::uint64_t serial) {
    // The shader parts of the program; the others are any program's and stay.
    for (auto* table : {&g->libraries.pre_raster, &g->libraries.fragment}) {
        std::erase_if(*table, [serial](const auto& entry) {
            PipelineKey key;
            std::memcpy(&key, entry.first.data(), sizeof key);

            // Another program's.
            if (key.program != serial) {
                return false;
            }

            defer([part = entry.second] { vkDestroyPipeline(g->device, part, nullptr); });
            return true;
        });
    }
}

void rename_program_libraries(std::uint64_t from, std::uint64_t to) {
    // The shader parts name their program; the others are any program's.
    for (auto* table : {&g->libraries.pre_raster, &g->libraries.fragment}) {
        std::vector<std::pair<std::string, VkPipeline>> moved;

        // Each part of `from`, taken out under its old key.
        for (auto at = table->begin(); at != table->end();) {
            PipelineKey key;

            std::memcpy(&key, at->first.data(), sizeof key);

            // Another program's.
            if (key.program != from) {
                ++at;
                continue;
            }

            key.program = to;
            moved.emplace_back(key_bytes(key), at->second);
            at = table->erase(at);
        }

        // And put back under its new one.
        for (auto& part : moved) {
            table->emplace(std::move(part));
        }
    }
}

void destroy_pipeline_libraries() {
    PipelineLibraries& l = g->libraries;

    // Destroy every library part of every table.
    for (auto* table : {&l.vertex_input, &l.pre_raster, &l.fragment, &l.output}) {
        // Each entry of the table is one library part.
        for (const auto& [key, part] : *table) {
            vkDestroyPipeline(g->device, part, nullptr);
        }

        table->clear();
    }

    l.linked.clear();
}

void load_pipeline_manifest(const std::filesystem::path& cache, bool cached) {
    PipelineManifest& manifest = g->manifest;

    manifest.path.clear();

    // No cache file, so no manifest beside it; or the pre-warm is off.
    if (cache.empty() || !prewarm_enabled()) {
        return;
    }

    manifest.path = cache;
    manifest.path += ".manifest";
    manifest.cold = !cached;
    const SavedManifest saved = read_pipeline_manifest(manifest.path, sizeof(PipelineKey));

    // A manifest of another build, or a damaged one: the next save replaces it. None at all is the
    // first run's case.
    if (saved.state == SavedCacheState::Damaged) {
        log::warn(
            "vulkan: pipeline manifest {} is damaged or stale, dropped", manifest.path.string()
        );
    } else if (saved.state == SavedCacheState::Intact) {
        // This machine's keys, each a run older.
        add_manifest_keys(saved.entries, false, cached);
        log::info(
            "vulkan: {} pipeline keys read from {}", manifest.keys.size(), manifest.path.string()
        );
    }

    // The build's seed, when it has one, fills in what this machine has not made yet.
    if (!pipeline_seed().empty()
        && renderer::render_opt::enabled(renderer::render_opt::Opt::PipelineSeed)) {
        const std::size_t before = manifest.keys.size();

        add_manifest_keys(
            parse_pipeline_manifest(pipeline_seed(), sizeof(PipelineKey)).entries, true, cached
        );
        log::info("vulkan: {} pipeline keys from the build's seed", manifest.keys.size() - before);
    }
}

std::vector<ManifestEntry> manifest_entries() {
    const PipelineManifest& manifest = g->manifest;
    std::vector<ManifestEntry> entries;

    // No file to keep, or the pre-warm is off and the manifest stays as it was.
    if (manifest.path.empty() || !prewarm_enabled()) {
        return entries;
    }

    entries.reserve(manifest.keys.size());

    // Each key some run made or used in the last kManifestMaxAge runs, or made from the seed.
    for (const ManifestKey& key : manifest.keys) {
        const bool old = key.age > kManifestMaxAge;

        // A program not built for that long (its shaders changed, or its level is gone), or a
        // key of the seed not made yet.
        if ((old && !key.seeded) || key.source == ManifestSource::Seed) {
            continue;
        }

        // An old one of the seed's stays as the seed's: left out, the next start would make it
        // again as a new one.
        const bool seed_made = old || key.source == ManifestSource::SeedMade;

        const auto* bytes = reinterpret_cast<const char*>(&key.key);

        entries.push_back(
            {key.key.program,
             seed_made ? kSeedMadeAge : key.age,
             std::vector<char>(bytes, bytes + sizeof key.key)}
        );
    }

    return entries;
}

void write_manifest(const std::filesystem::path& path, std::span<const ManifestEntry> entries) {
    std::string error;

    // Saved like the cache: whole, through a file of its own.
    if (!path.empty() && !entries.empty()
        && !write_pipeline_manifest(path, entries, sizeof(PipelineKey), error)) {
        log::warn("vulkan: could not save the pipeline manifest: {}", error);
    }
}

void release_undrawn_seed() {
    PipelineManifest& manifest = g->manifest;
    const std::uint64_t now = g->submission.frames_presented;

    // Looked at now and then: the count of frames kept need not be exact.
    if (manifest.undrawn.empty() || now % kSeedCheckFrames != 0) {
        return;
    }

    std::unordered_set<VkPipeline> old;

    // Those made long enough ago.
    for (const auto& [pipeline, undrawn] : manifest.undrawn) {
        // Its level may still be loading.
        if (now - undrawn.made_at >= kSeedKeptFrames) {
            old.insert(pipeline);
        }
    }

    // None is old enough, so the table stays as it is.
    if (old.empty()) {
        return;
    }

    const auto is_old = [&old](const PipelineTable::Entry& entry) {
        return old.contains(entry.second);
    };
    // Called by erase_if, on this thread. No frame uses the pipeline: it was never drawn with.
    g->pipelines.erase_if(is_old, [&manifest](VkPipeline pipeline) {
        manifest.undrawn.erase(pipeline);
        vkDestroyPipeline(g->device, pipeline, nullptr);
    });
    log::info("vulkan: {} pipelines of the seed let go, not drawn with", old.size());
}

void save_pipeline_manifest() {
    write_manifest(g->manifest.path, manifest_entries());
}

}  // namespace openrac::vk::detail

namespace openrac::vk {

void begin_pipeline_warmup(std::uint32_t frames) {
    // Nothing to warm up without a context.
    if (detail::g == nullptr) {
        return;
    }

    detail::g->warmup_end = detail::g->submission.frames_presented + frames;
}

void prewarm_enhanced(bool on) {
    // Closed, or as it is.
    if (detail::g == nullptr || detail::g->prewarm.enhanced == on) {
        return;
    }

    detail::g->prewarm.enhanced = on;

    // Each program held back until now, or not needed any more.
    for (auto& [name, program] : detail::g->programs.objects) {
        // Drawn with either graphics, or not made yet.
        if (!program.enhanced_only || !program.linked) {
            continue;
        }

        // Turned on: its work is queued. Turned off: what is not begun is dropped.
        if (on) {
            detail::prewarm_program(program);
        } else {
            const std::lock_guard lock(detail::g->prewarm.mutex);

            std::erase_if(detail::g->prewarm.queue, [&program](const detail::PrewarmJob& job) {
                return job.key.program == program.serial;
            });
        }
    }
}

std::uint64_t wait_for_pipeline_prewarm() {
    // Closed: no worker.
    if (detail::g == nullptr) {
        return 0;
    }

    detail::PipelinePrewarm& w = detail::g->prewarm;
    std::unique_lock lock(w.mutex);

    w.changed.wait(lock, [&w] { return w.queue.empty() && w.making.empty(); });

    return w.made;
}

bool pipeline_prewarm_busy() {
    // Closed: no worker.
    if (detail::g == nullptr) {
        return false;
    }

    detail::PipelinePrewarm& w = detail::g->prewarm;
    const std::lock_guard lock(w.mutex);

    return !w.queue.empty() || !w.making.empty();
}

namespace {

// How long a level's load waits for whole pipelines a draw could link from parts, in seconds: a
// driver that has them in its cache is done by then.
constexpr double kWholePipelinesWait = 0.25;

// Returns how many of the pre-warm's jobs a level's load waits for. Called with its lock held.
std::size_t jobs_waited_for(const detail::PipelinePrewarm& w, bool whole) {
    // Whole pipelines too when asked, for a while otherwise, or where no draw can link them.
    if (whole || !detail::libraries_enabled()
        || detail::seconds_since(w.load->started) < kWholePipelinesWait) {
        return w.queue.size() + w.making.size();
    }

    const auto is_part = [](detail::PrewarmPart part) {
        return part != detail::PrewarmPart::Whole;
    };

    return static_cast<std::size_t>(
        std::ranges::count_if(w.queue, is_part, &detail::PrewarmJob::part)
        + std::ranges::count_if(w.making, [&](const auto& job) { return is_part(job.second); })
    );
}

}  // namespace

float finish_pipelines(double seconds, bool whole) {
    // Closed: nothing made or kept.
    if (detail::g == nullptr) {
        return 1.0f;
    }

    const auto until = detail::Clock::now()
                       + std::chrono::duration_cast<detail::Clock::duration>(
                           std::chrono::duration<double>(seconds)
                       );
    auto& prewarm = detail::g->prewarm;
    std::unique_lock lock(prewarm.mutex);

    // The load's first call.
    if (!prewarm.load) {
        prewarm.load = {detail::Clock::now(), prewarm.made};
    }

    using namespace std::chrono_literals;

    // Look again every 10 ms, as the time alone may end the wait.
    while (jobs_waited_for(prewarm, whole) != 0 && detail::Clock::now() < until) {
        prewarm.changed.wait_for(lock, 10ms);
    }

    const std::uint64_t made = prewarm.made - prewarm.load->made;
    const std::size_t left = jobs_waited_for(prewarm, whole);

    // The next call goes on.
    if (left != 0) {
        return static_cast<float>(made) / static_cast<float>(made + left);
    }

    const double waited = detail::seconds_since(prewarm.load->started);

    prewarm.load.reset();
    prewarm.level_loaded = true;
    lock.unlock();

    // Said with the time it took, which the loading screen covered.
    if (made != 0) {
        log::info(
            "vulkan: {} pipelines and parts made at the level's load in {:.0f} ms",
            made,
            waited * 1000.0
        );
    }

    detail::save_pipeline_caches_soon(true);

    return 1.0f;
}

}  // namespace openrac::vk
