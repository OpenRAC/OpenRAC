// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The driver's pipeline cache and the SPIR-V cache: read at the start, saved while the game runs.

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/cache_folder.h"
#include "common/env.h"
#include "common/log.h"
#include "common/profiler.h"
#include "polaris/backends/vulkan/cache/pipeline_cache_file.h"
#include "polaris/backends/vulkan/context/vk_device_internal.h"
#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk::detail {

namespace {

std::filesystem::path pipeline_cache_file() {
    // With no renderer open there is no device to name the cache after.
    if (g == nullptr) {
        return {};
    }

    // 0, off or none keep no cache; the empty string is as if the variable were unset.
    if (const std::optional<std::string_view> chosen = env::value(env::Var::VulkanPipelineCache)) {
        // These values turn the cache off.
        if (*chosen == "0" || *chosen == "off" || *chosen == "none") {
            return {};
        }

        // Any other value is the cache file's own path.
        if (!chosen->empty()) {
            return std::filesystem::path(*chosen);
        }
    }

    const std::filesystem::path base = cache_folder();

    return base
           / std::format(
               "vulkan_pipelines_{:04x}_{:04x}_{}.bin",
               g->properties.vendorID,
               g->properties.deviceID,
               OPENRAC_VK_PIPELINE_KEY
           );
}

// Caches of this device that other builds saved (another key, or none): no longer read.
void remove_other_pipeline_caches(const std::filesystem::path& path) {
    const std::string prefix = std::format(
        "vulkan_pipelines_{:04x}_{:04x}", g->properties.vendorID, g->properties.deviceID
    );

    // The path is not one this function named.
    if (!path.filename().string().starts_with(prefix)) {
        return;  // OPENRAC_VULKAN_PIPELINE_CACHE names a file of its own: leave its folder alone
    }

    std::error_code ec;

    // Look through the cache's folder for files of this device that another build saved.
    for (const auto& entry : std::filesystem::directory_iterator(path.parent_path(), ec)) {
        const std::string name = entry.path().filename().string();

        const bool cache_file = name.ends_with(".bin") || name.ends_with(".bin.manifest")
                                || name.ends_with(".bin.spirv");
        const bool ours = entry.path() == path
                          || entry.path().string() == path.string() + ".manifest"
                          || entry.path().string() == path.string() + ".spirv";

        // Another build's cache, or the manifest or SPIR-V beside it; this build's stay.
        if (!ours && name.starts_with(prefix) && cache_file) {
            std::filesystem::remove(entry.path(), ec);
        }
    }
}

// The pipeline cache an earlier run saved at `path`; empty when there is none, it is damaged,
// or it is shorter than Vulkan's cache header.
std::vector<char> read_saved_pipeline_cache(const std::filesystem::path& path) {
    // The cache folder is unknown: nothing was saved.
    if (path.empty()) {
        return {};
    }

    SavedCache saved = read_pipeline_cache(path);

    // A save cut short or mixed from two programs is dropped; this run's save replaces it.
    if (saved.state == SavedCacheState::Damaged) {
        log::warn("vulkan: pipeline cache {} is damaged, starting a fresh cache", path.string());
    }

    // Only a file at least as long as Vulkan's cache header is offered to the driver.
    if (saved.data.size() >= sizeof(VkPipelineCacheHeaderVersionOne)) {
        return std::move(saved.data);
    }

    return {};
}

// Whether saved cache data belongs to this device: its header names the device and driver the
// data was made by; any other one's data is dropped.
bool pipeline_cache_matches(const std::vector<char>& data) {
    // No data: nothing to offer.
    if (data.empty()) {
        return false;
    }

    VkPipelineCacheHeaderVersionOne header{};

    std::memcpy(&header, data.data(), sizeof(header));

    // The header names the device and driver the data was made by.
    if (header.headerSize == sizeof(VkPipelineCacheHeaderVersionOne)
        && header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE
        && header.vendorID == g->properties.vendorID && header.deviceID == g->properties.deviceID
        && std::memcmp(header.pipelineCacheUUID, g->properties.pipelineCacheUUID, VK_UUID_SIZE)
               == 0) {
        return true;
    }

    log::info("vulkan: pipeline cache UUID changed, starting a fresh cache");

    return false;
}

// Makes the device's pipeline cache from `data` when `use_cache`, else empty; when the driver
// refuses the data, once more empty, and clears `use_cache`. False when no cache could be made.
bool create_pipeline_cache(
    const std::vector<char>& data, bool& use_cache, const std::filesystem::path& path
) {
    VkPipelineCacheCreateInfo cache{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};

    // Hand the checked data to the driver as the cache's starting contents.
    if (use_cache) {
        cache.initialDataSize = data.size();
        cache.pInitialData = data.data();
    }

    // The driver took the cache, with its data or empty.
    if (check(
            vkCreatePipelineCache(g->device, &cache, nullptr, &g->pipeline_cache),
            "the pipeline cache"
        )) {
        // Say how much came from the file.
        if (use_cache) {
            log::info(
                "vulkan: loaded {} bytes of cached pipelines from {}", data.size(), path.string()
            );
        }

        return true;
    }

    // An empty cache that failed leaves the device with no pipeline cache.
    if (!use_cache) {
        return false;
    }

    // Refused cached data: try once more with an empty cache.
    use_cache = false;
    log::warn("vulkan: driver refused cached pipelines, starting a fresh cache");
    cache.initialDataSize = 0;
    cache.pInitialData = nullptr;
    return check(
        vkCreatePipelineCache(g->device, &cache, nullptr, &g->pipeline_cache), "the pipeline cache"
    );
}

// Opens what glslang made in earlier runs (R-12), beside the pipeline cache at `path`; none with
// the cache off.
void open_spirv_cache(const std::filesystem::path& path) {
    std::filesystem::path spirv = path;

    spirv += path.empty() ? "" : ".spirv";

    // A damaged file, or one of another compiler, is replaced at close.
    if (g->spirv_cache.open(spirv, spirv_compiler_version()) == CacheFileState::Damaged) {
        log::info(
            "vulkan: SPIR-V cache {} is damaged or stale, starting a fresh one", spirv.string()
        );
    }
}

}  // namespace

bool make_pipeline_cache() {
    const std::filesystem::path path = pipeline_cache_file();
    const std::vector<char> initial_data = read_saved_pipeline_cache(path);
    // Check that the saved cache belongs to this device before the driver sees it.
    bool use_cache = pipeline_cache_matches(initial_data);

    // No pipeline cache could be made.
    if (!create_pipeline_cache(initial_data, use_cache, path)) {
        return false;
    }

    // The keys of the pipelines earlier runs made, for the pre-warm (R-10).
    load_pipeline_manifest(path, use_cache);
    open_spirv_cache(path);

    return true;
}

namespace {

// Saves the pipeline cache's data to `path`; quiet saves (the ones made while the game runs) log
// only a failure. Any thread: the cache is internally synchronised. False when nothing was saved.
bool write_cache_data(const std::filesystem::path& path, bool quiet) {
    std::size_t size = 0;

    // Ask for the size first; a cache no longer than its header has nothing worth saving.
    if (vkGetPipelineCacheData(g->device, g->pipeline_cache, &size, nullptr) != VK_SUCCESS
        || size <= sizeof(VkPipelineCacheHeaderVersionOne)) {
        return false;
    }

    std::vector<char> buffer(size);

    // Then read the data itself into a buffer of that size.
    if (vkGetPipelineCacheData(g->device, g->pipeline_cache, &size, buffer.data()) != VK_SUCCESS) {
        return false;
    }

    buffer.resize(size);
    std::string error;

    // Other programs may save the same file now: each saves whole, through a file of its own.
    if (!write_pipeline_cache(path, buffer, error)) {
        log::warn("vulkan: could not save the pipeline cache: {}", error);
        return false;
    }

    // Saves while the game runs stay quiet when they work.
    if (!quiet) {
        log::info("vulkan: saved {} bytes of pipeline cache to {}", size, path.string());
    }

    return true;
}

}  // namespace

void save_pipeline_cache() {
    // Nothing to save before the device and its cache are made, or once the renderer is closed.
    if (g == nullptr || g->device == VK_NULL_HANDLE || g->pipeline_cache == VK_NULL_HANDLE
        || !g->open) {
        return;
    }

    const std::filesystem::path path = pipeline_cache_file();

    // The cache is turned off, so there is no file to write.
    if (path.empty()) {
        return;
    }

    // Once this build's cache is saved, other builds' caches for the device are removed.
    if (write_cache_data(path, false)) {
        remove_other_pipeline_caches(path);
    }
}

void save_pipeline_caches_soon(bool spirv) {
    // Closed, no cache kept, or nothing new since the last save.
    if (g == nullptr || !g->open || g->pipeline_cache == VK_NULL_HANDLE
        || g->manifest.added == g->saved_keys) {
        return;
    }

    const std::filesystem::path path = pipeline_cache_file();

    // No cache file, or a save still writing: the next call saves.
    if (path.empty() || g->cache_saving.load()) {
        return;
    }

    g->saved_keys = g->manifest.added;
    g->saved_at = Clock::now();

    // What glslang made is saved on this thread, where it is compiled: only at a level's load,
    // when the level's programs have just been compiled.
    if (spirv) {
        std::string error;

        // The save fails only with a message; the cache in memory is kept.
        if (!g->spirv_cache.save(error)) {
            log::warn("vulkan: could not save the SPIR-V cache: {}", error);
        }
    }

    // The manifest as it is now, and the driver's cache as it is when the thread reads it.
    g->cache_saver.join();
    g->cache_saving = true;
    g->cache_saver =
        JoiningThread([path, entries = manifest_entries(), manifest = g->manifest.path] {
            profiling::thread_name("Pipeline cache save");
            write_manifest(manifest, entries);
            write_cache_data(path, true);
            g->cache_saving = false;
        });
}

}  // namespace openrac::vk::detail
