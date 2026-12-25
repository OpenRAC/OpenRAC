// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Vulkan backend's pipelines by their key, for its own files only: the key, the table, the
// pipelines made ahead of their first draw and the state a command buffer holds.

#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/joining_thread.h"
#include "common/log.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/pipelines/shader_specialization.h"
#include "polaris/backends/vulkan/vk_objects.h"
#include "polaris/core/gpu_draw.h"
#include "polaris/core/graph/submission.h"

namespace openrac::vk::detail {

// One vertex input of a pipeline's key: location, format, stride and whether it is per instance.
struct Input {
    std::uint32_t location, format, stride, instanced;  // The fields the comment above lists.
};

// PipelineKey::depth_mode's bits: the rasteriser's depth clamp (State::depth_clamp), and the vertex
// stage's z as Vulkan takes it (State::clip_zero_to_one).
inline constexpr std::uint32_t kDepthClamp = 1;
inline constexpr std::uint32_t kClipZeroToOne = 2;

// PipelineKey::mode_count of a part whose stage reads its modes from the uniforms, so it serves a
// draw of any modes (kLiveModesConstant).
inline constexpr std::uint32_t kLiveModes = UINT32_MAX;

// Everything a pipeline bakes in, as plain numbers: the cache's key. pipeline_for zeroes it whole
// before it fills it, so its bytes (padding included) are the key: it is compared and hashed as
// bytes. Trivially copyable, with no padding between its 8-byte words.
struct PipelineKey {
    std::uint64_t program;  // The program's serial.
    // The primitive topology and polygon mode.
    std::uint32_t topology, polygon;
    std::uint32_t depth_mode;  // kDepthClamp | kClipZeroToOne
    // The rasteriser's cull and depth and stencil state; all 0 in the key when `dynamic_fixed`,
    // where a draw records it instead (vk-extended-dynamic-state, R-11).
    FixedState fixed;
    // The blend state: on or off, the factors, the equation and the colour write mask.
    std::uint32_t blend, src_rgb, dst_rgb, src_a, dst_a, equation, colour_mask;
    // The target's formats and sample count.
    std::uint32_t colour_format, depth_format, samples;
    std::uint32_t inputs;         // The entries of `input` in use.
    std::uint32_t viewports;      // The viewports the pipeline has.
    std::uint32_t dynamic_fixed;  // 1: `fixed` is dynamic state of the pipeline (R-11).
    std::uint32_t clamp_colour;   // 1: the fragment stage clamps its colour (Image::clamp_writes).
    // Exact feature values fixed by this pipeline variant; zero modes for shaders without features.
    // Each value belongs to its corresponding specialisation constant, never a dynamic uniform.
    std::uint32_t mode_count;
    std::int32_t mode[kModeConstants];
    Input input[kAttributes];  // The vertex inputs.
};

static_assert(sizeof(PipelineKey) % sizeof(std::uint64_t) == 0, "PipelineKey hashes as words");

// Returns the 64-bit hash of `key`'s bytes: FNV-1a over its 8-byte words, then mixed, so that its
// low bits pick a slot of PipelineTable. Equal keys hash alike; a lookup still compares the key.
std::uint64_t hash_key(const PipelineKey& key);

// Returns the same hash of `words`, for DescriptorCache's keys.
std::uint64_t hash_words(std::span<const std::uint64_t> words);

// The graphics pipelines made so far, one per key, and two ways to find them: by the key's hash
// in a flat table of slots that compares the whole key on a hit (vk-draw-cache), or by the key's
// bytes as a std::string (the reference path, as the backend looked them up before R-04). Both
// indexes name the same entries, so the two paths find the same pipelines.
//
// Owned by the Context; the pipelines themselves are destroyed by whoever erases them (a deleted
// program, objects.cpp) or by the backend's close (vk_device.cpp). Only the thread that draws
// uses it.
class PipelineTable {
public:
    using Entry = std::pair<PipelineKey, VkPipeline>;  // A key and the pipeline made for it.

    // Returns the pipeline made for `key`, whose hash_key is `hash`, or null when none was.
    // Hot path: one slot probe or a few, and one compare of the key; no allocation.
    [[nodiscard]] const VkPipeline* find(const PipelineKey& key, std::uint64_t hash) const;

    // Returns the pipeline made for the key whose bytes are `key`, or null: the reference path.
    [[nodiscard]] const VkPipeline* find_reference(const std::string& key) const;

    // Adds `pipeline` for `key`, whose hash_key is `hash`. The key must not be in the table yet.
    void insert(const PipelineKey& key, std::uint64_t hash, VkPipeline pipeline);

    // Puts `pipeline` in place of the one made for `key` and returns that one; null, and nothing
    // changed, when the key is not in the table.
    VkPipeline replace(const PipelineKey& key, std::uint64_t hash, VkPipeline pipeline);

    // Removes every pipeline whose entry `matches` is true for, handing each to `retire`.
    template <typename Matches, typename Retire>
    void erase_if(Matches matches, Retire retire) {
        // Those entries to the back, whole (remove_if would leave the back unspecified).
        const auto ends =
            std::stable_partition(m_entries.begin(), m_entries.end(), [&matches](const Entry& e) {
                return !matches(e);
            });

        // Each erased pipeline, before its entry goes.
        for (auto it = ends; it != m_entries.end(); ++it) {
            retire(it->second);
        }

        m_entries.erase(ends, m_entries.end());
        rebuild();
    }

    // Moves retained immutable pipelines to a newly linked program serial.
    void rename_program(std::uint64_t from, std::uint64_t to);

    // The entries, for destroying every pipeline at close.
    [[nodiscard]] std::vector<Entry>::iterator begin() { return m_entries.begin(); }

    // The end of the entries.
    [[nodiscard]] std::vector<Entry>::iterator end() { return m_entries.end(); }

private:
    // Puts entry `index`, of hash `hash`, into a free slot. The slots must have room.
    void place(std::size_t index, std::uint64_t hash);

    // Makes both indexes again from the entries, the slots at least twice the entries' count.
    void rebuild();

    std::vector<Entry> m_entries;                   // Every pipeline, in the order they were made.
    static constexpr std::size_t kNone = SIZE_MAX;  // find_index's answer for a key not made.

    // Returns the place in m_entries of the pipeline made for `key`, or kNone.
    [[nodiscard]] std::size_t find_index(const PipelineKey& key, std::uint64_t hash) const;

    std::vector<std::uint64_t> m_hashes;  // Each entry's hash_key, at the entry's index.
    // Open addressing over a power of two: 0 is a free slot, n the entry n - 1. Probed linearly.
    std::vector<std::uint32_t> m_slots;
    std::unordered_map<std::string, std::size_t> m_reference;  // Key bytes to entry index.
};

// ---- Pipelines made ahead: the manifest and the pre-warm worker (R-10) ----

// What a pre-warm job makes: a whole pipeline, or one of the two parts of it that hold a shader
// (vk-pipeline-library: VK_EXT_graphics_pipeline_library), which a draw links with the other two
// into a pipeline at once.
enum class PrewarmPart : std::uint8_t {
    Whole,      // The whole pipeline, optimised; replaces a linked one when one stands in.
    PreRaster,  // The vertex stage and the rasteriser's state, as a library.
    Fragment,   // The fragment stage and the depth and stencil state, as a library.
};

// One pipeline the pre-warm worker is to make: its key, with the program's serial, and the
// program's modules and layout, which stay alive until prewarm_forget has run for its serial.
// For a part, the key holds only that part's fields (library_key).
struct PrewarmJob {
    PipelineKey key{};                         // The key, its `program` the program's serial.
    VkShaderModule vertex = VK_NULL_HANDLE;    // The program's vertex stage.
    VkShaderModule fragment = VK_NULL_HANDLE;  // The program's fragment stage.
    VkPipelineLayout layout = VK_NULL_HANDLE;  // The program's layout.
    PrewarmPart part = PrewarmPart::Whole;     // What it makes.
    std::optional<std::size_t> seed{};         // Its place in the manifest's keys, for a seed's.
};

// What a worker made for a job: null when the driver refused it.
struct PrewarmDone {
    PipelineKey key{};                      // The job's key.
    PrewarmPart part = PrewarmPart::Whole;  // The job's part.
    VkPipeline pipeline = VK_NULL_HANDLE;   // What was made, or null.
    std::optional<std::size_t> seed{};      // The job's seed.
};

// The pre-warm workers and what passes between them and the thread that draws
// (pipeline-prewarm, docs/port/RENDER_PERF.md, R-10).
//
// The workers only take jobs from `queue`, call vkCreateGraphicsPipelines into the shared
// VkPipelineCache, and put what they made into `ready`. The thread that draws queues the jobs at
// a program's link, and when a draw needs a key that is queued or being made it waits for it
// (moving it to the front) instead of making it a second time, then moves `ready` into
// Context::pipelines. A level's load waits for the queue to empty (vk::finish_pipelines), so
// the pipelines earlier runs made are made behind the loading screen, on several workers.
// Everything here but `workers` is guarded by `mutex`.
struct PipelinePrewarm {
    std::mutex mutex;                 // Guards the members below.
    std::condition_variable changed;  // Notified when a job is queued or done, and at stop.
    std::deque<PrewarmJob> queue;     // Jobs not begun, the next first.
    // The jobs the workers are making now: their keys and parts.
    std::vector<std::pair<PipelineKey, PrewarmPart>> making;
    std::vector<PrewarmDone> ready;  // Made, not yet taken by the thread that draws.
    std::uint64_t made = 0;  // Pipelines and parts the workers have made since the backend opened.

    // Optional upgrades discovered during gameplay are recorded for the next load.
    // The level load that waits for the queue now (vk::finish_pipelines), none outside one.
    struct Load {
        Clock::time_point started;  // When it began to wait.
        std::uint64_t made = 0;     // `made` then.
    };

    std::optional<Load> load;
    bool level_loaded = false;
    bool enhanced = false;               // Whether programs drawn only with Enhanced are made too.
    bool stop = false;                   // Set at close: the workers return.
    bool started = false;                // The workers have been started.
    bool whole_game = false;             // The whole game's programs are being made (add_helpers).
    std::vector<JoiningThread> workers;  // Started with the first job.
};

// The parts of pipelines a draw links into a pipeline at once (vk-pipeline-library), by the bytes
// of their library_key, and the pipelines so linked, which a worker's whole one replaces. Only the
// thread that draws uses it; the parts with a shader come from the workers' `ready`.
struct PipelineLibraries {
    bool enabled = false;  // The device links libraries fast, and the entry is on.
    std::unordered_map<std::string, VkPipeline> vertex_input, pre_raster, fragment, output;
    // The linked pipelines in Context::pipelines, until a whole one replaces each, and whether they
    // read their modes from the uniforms.
    std::unordered_map<VkPipeline, bool> linked;
    std::uint64_t links = 0;         // Pipelines linked at a draw, since the backend opened.
    std::uint64_t replacements = 0;  // Linked ones a whole one has replaced.
};

// Where a key of the manifest comes from.
enum class ManifestSource : std::uint8_t {
    Run,       // A run of this machine made or used it.
    Seed,      // The build's seed; not made here yet, so it is made ahead.
    SeedMade,  // The seed's, made here once and never drawn with: the driver's cache holds it.
};

// One key of the manifest as the backend keeps it: the key with its program's identity in
// `program`, and the runs since a run made or used it.
struct ManifestKey {
    PipelineKey key{};      // The key; `program` is the program's identity, not a serial.
    std::uint32_t age = 0;  // Runs since this key's pipeline was made or used; 0 for this run's.
    ManifestSource source = ManifestSource::Run;  // Whose key it is.
    bool seeded = false;  // The build's seed has it too: kept in the file however old.
};

// The pipeline manifest of this run: the keys read from the file at open, aged by one, and every
// key made since, so that a program linked again in this run is warmed too. Saved at close.
// Only the thread that draws uses it.
struct PipelineManifest {
    // A pipeline of the seed that no draw has used yet.
    struct Undrawn {
        std::size_t place = 0;      // Its key's place in `keys`.
        std::uint64_t made_at = 0;  // The frames_presented it was made at.
    };

    std::filesystem::path path;     // The file beside the pipeline cache; empty: none is kept.
    std::vector<ManifestKey> keys;  // Every key, in the order they were added.
    std::unordered_map<std::string, std::size_t> index;  // Key bytes to its place in `keys`.
    std::uint64_t added = 0;  // Keys added this run, which a save of the manifest would keep.
    // The driver came without its cache: every key is to make again (programs_wait).
    bool cold = false;
    // The seed's pipelines made this run and not drawn with yet (release_undrawn_seed).
    std::unordered_map<VkPipeline, Undrawn> undrawn;
};

// How long a pipeline of the seed waits for its first draw, in frames, and how often that is
// looked at (release_undrawn_seed).
inline constexpr std::uint64_t kSeedKeptFrames = 1800;
inline constexpr std::uint64_t kSeedCheckFrames = 60;

// The viewports (and scissors) a draw can set at once, which RecordedState can remember; a draw
// with more indexed viewports than this records them every time.
inline constexpr std::size_t kTrackedViewports = 16;

// What the frame's main command buffer holds of the state a draw records: the dynamic state and
// the graphics binds last recorded into it, so that a draw records only what differs
// (render_opt's vk-state-skip, docs/port/RENDER_PERF.md, R-03). The pipeline itself is
// Context::bound_pipeline, which was tracked before.
//
// Vulkan keeps dynamic state and binds for the life of a command buffer, across draws and
// pipeline binds; a new command buffer starts with none. The tracker is cleared (forget()) at
// every begin of rendering and every begin of the command buffers, which is more often than
// Vulkan needs: a draw always follows a begin of rendering, so nothing recorded in another pass
// or another command buffer is ever trusted. Only the thread that draws touches it.
struct RecordedState {
    // The viewports last set from viewport 0, `viewport_count` of them; 0 when nothing is known.
    std::uint32_t viewport_count = 0;
    std::array<VkViewport, kTrackedViewports> viewports{};

    // The scissors last set from scissor 0, `scissor_count` of them; 0 when nothing is known.
    std::uint32_t scissor_count = 0;
    std::array<VkRect2D, kTrackedViewports> scissors{};

    // The blend constants last set, as their bits: a float compare would take -0 for +0.
    std::optional<std::array<std::uint32_t, 4>> blend_bits;

    std::optional<std::uint32_t> stencil_reference;     // vkCmdSetStencilReference's value.
    std::optional<std::uint32_t> stencil_compare_mask;  // vkCmdSetStencilCompareMask's value.
    std::optional<std::uint32_t> stencil_write_mask;    // vkCmdSetStencilWriteMask's value.

    // Whether the pipeline bound takes the fixed state as dynamic state (R-11); nothing when
    // unknown. A pipeline that bakes it overrides what was recorded, so a change forgets `fixed`.
    std::optional<bool> fixed_dynamic;
    std::optional<FixedState> fixed;  // The fixed state last recorded as dynamic state.

    // The layout the descriptor sets and the push constant below were recorded with. Binding a
    // set with another layout may disturb the others, so a change of layout forgets them.
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;           // Set 0, the program's; null when not known.
    std::optional<std::uint32_t> dynamic_offset;    // Set 0's dynamic offset, when it has one.
    VkDescriptorSet material_set = VK_NULL_HANDLE;  // Set 1, the material pages'; null: unknown.
    std::optional<std::uint32_t> push_constant;     // The material draw's index, pushed.

    // The vertex buffers last bound from binding 0, `vertex_count` of them; 0 when not known.
    std::uint32_t vertex_count = 0;
    std::array<VkBuffer, kAttributes> vertex_buffers{};
    std::array<VkDeviceSize, kAttributes> vertex_offsets{};

    VkBuffer index_buffer = VK_NULL_HANDLE;         // The index buffer bound; null: not known.
    VkDeviceSize index_offset = 0;                  // Its offset.
    VkIndexType index_type = VK_INDEX_TYPE_UINT32;  // Its index type.

    // Forgets everything: the next draw records all of its state.
    void forget() { *this = RecordedState{}; }

    // Forgets the descriptor sets and the push constant when `to` is not the layout they were
    // recorded with, and notes `to` as theirs.
    void use_layout(VkPipelineLayout to) {
        // The same layout keeps what was bound with it.
        if (to == layout) {
            return;
        }

        set = VK_NULL_HANDLE;
        dynamic_offset.reset();
        material_set = VK_NULL_HANDLE;
        push_constant.reset();
        layout = to;
    }
};

}  // namespace openrac::vk::detail
