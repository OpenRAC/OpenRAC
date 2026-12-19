// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Setting the device up and taking it down (vkgl_internal.h): the instance and the validation
// layer, the physical device, the logical device and its queue, the pipeline cache on disk, the
// frames' objects, the dummy resources, the window's surface, and destroy_all.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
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

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "common/breadcrumbs.h"
#include "common/cache_folder.h"
#include "common/crash.h"
#include "common/env.h"
#include "common/log.h"
#include "common/profiler.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/cache/pipeline_cache_file.h"
#include "renderer/vulkan/vkgl_internal.h"

namespace openrac::vkgl::detail {

using namespace openrac::gl;

namespace {

// ---- The device, the screen and the frames ----

std::string version_text(std::uint32_t v) {
    return std::format(
        "{}.{}.{}", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v)
    );
}

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void*
) {
    // Errors are counted, noted for a crash report and logged; warnings are noted and logged.
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        // The counter lives in the renderer's state, which a message during setup may come before.
        if (g) {
            ++g->validation_errors;
        }

        const auto* id = data->pMessageIdName ? data->pMessageIdName : "validation error";

        crash::failure_breadcrumb(id);
        const auto message = std::format("Vulkan validation [{}]: {}", id, data->pMessage);

        crash::note_vulkan(message);
        log::error("{}", message);
    } else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        crash::note_vulkan(data->pMessage);
        log::warn("vulkan: {}", data->pMessage);
    }

    return VK_FALSE;
}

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
// refuses the data, once more empty. False when no cache could be made.
bool create_pipeline_cache(
    const std::vector<char>& data, bool use_cache, const std::filesystem::path& path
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

bool make_pipeline_cache() {
    const std::filesystem::path path = pipeline_cache_file();
    const std::vector<char> initial_data = read_saved_pipeline_cache(path);
    // Check that the saved cache belongs to this device before the driver sees it.
    const bool use_cache = pipeline_cache_matches(initial_data);

    // No pipeline cache could be made.
    if (!create_pipeline_cache(initial_data, use_cache, path)) {
        return false;
    }

    // The keys of the pipelines earlier runs made, for the pre-warm (R-10).
    load_pipeline_manifest(path);
    open_spirv_cache(path);

    return true;
}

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

}  // namespace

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

// ---- The device, the screen and the frames ----

bool layer_available(const char* name) {
    std::uint32_t n = 0;

    vkEnumerateInstanceLayerProperties(&n, nullptr);
    std::vector<VkLayerProperties> layers(n);

    vkEnumerateInstanceLayerProperties(&n, layers.data());

    // Look for the layer by name among the ones the loader lists.
    for (const VkLayerProperties& l : layers) {
        // The layer is installed.
        if (std::strcmp(l.layerName, name) == 0) {
            return true;
        }
    }

    return false;
}

namespace {

// Puts into `extensions` the instance extensions the window's surface needs. False, with
// `error` set, when SDL has no Vulkan surface here.
bool add_window_extensions(
    const Config& config, std::vector<const char*>& extensions, std::string& error
) {
#if defined(__ANDROID__)
    (void)error;

    // Asked of the driver itself (a player's own driver is not the one SDL would load).
    if (config.window != nullptr) {
        extensions = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    }
#else
    // SDL names the instance extensions its window surface needs.
    if (config.window != nullptr) {
        Uint32 n = 0;

        const char* const* names = SDL_Vulkan_GetInstanceExtensions(&n);

        // SDL was built without Vulkan or found no driver; there can be no surface.
        if (names == nullptr) {
            error = std::format("SDL has no Vulkan surface here: {}", SDL_GetError());
            return false;
        }

        extensions.assign(names, names + n);
    }
#endif

    return true;
}

// Whether GPU markers were asked for, in a build that has them.
bool gpu_markers_asked() {
#if defined(OPENRAC_GPU_MARKERS)
    return env::flag(env::Var::GpuMarkers);
#else
    return false;
#endif
}

// Adds `name` to `extensions` unless it is there already.
void add_extension_once(std::vector<const char*>& extensions, const char* name) {
    // Add the extension only once, in case the window's list already has it.
    if (std::none_of(extensions.begin(), extensions.end(), [name](const char* listed) {
            return std::strcmp(listed, name) == 0;
        })) {
        extensions.push_back(name);
    }
}

// Turns on the optional instance extensions this driver offers, adding them to `extensions`;
// returns the instance flags they need. A driver that carries out only part of Vulkan (MoltenVK,
// on Metal) is listed by the loader only to an instance that asks for these.
VkInstanceCreateFlags add_optional_instance_extensions(
    const Config& config, std::vector<const char*>& extensions
) {
    VkInstanceCreateFlags flags = 0;
    std::uint32_t n = 0;

    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> offered(n);

    vkEnumerateInstanceExtensionProperties(nullptr, &n, offered.data());

    // Turn on the optional instance extensions this driver offers.
    for (const VkExtensionProperties& e : offered) {
        // Portability enumeration lets the loader list drivers that carry out only part of
        // Vulkan.
        if (std::strcmp(e.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
            extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
            flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }

        // HDR output's colour spaces, only where the player may ask for it (Config): without
        // it the surface offers what it always did.
        if (config.hdr_colour_spaces && config.window != nullptr
            && std::strcmp(e.extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == 0) {
            extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
            g->hdr.colour_spaces = true;
        }

        // What VK_EXT_full_screen_exclusive needs (vkgl_device below, vkgl_present).
        if (config.window != nullptr
            && std::strcmp(e.extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)
                   == 0) {
            add_extension_once(extensions, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
            g->surface_capabilities2 = true;
        }
    }

    return flags;
}

// Makes the instance from `info`, through the outside owner when there is one (OpenXR:
// xrCreateVulkanInstanceKHR), which adds what it needs.
VkResult create_instance(const VkInstanceCreateInfo& info) {
    // An outside owner adds what it needs to the instance.
    if (g->setup.create_instance != nullptr) {
        void* made = nullptr;

        const auto r = static_cast<VkResult>(g->setup.create_instance(
            g->setup.user, reinterpret_cast<void*>(vkGetInstanceProcAddr), &info, &made
        ));

        g->instance = static_cast<VkInstance>(made);
        return r;
    }

    return vkCreateInstance(&info, nullptr, &g->instance);
}

// Sends the validation layer's warnings and errors to on_message through a debug messenger.
void make_messenger() {
    VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};

    m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
                        | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
                    | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
                    | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    m.pfnUserCallback = on_message;
    vkCreateDebugUtilsMessengerEXT(g->instance, &m, nullptr, &g->messenger);
}

}  // namespace

bool make_instance(const Config& config, bool validation, std::string& error) {
    g->allow_present_id = config.present_id;
    g->allow_gpu_breadcrumbs = env::value(env::Var::GpuBreadcrumbs)
                                   ? env::flag(env::Var::GpuBreadcrumbs)
                                   : config.gpu_breadcrumbs;
    g->allow_present_wait = config.present_wait;
    g->allow_latest_ready = config.fifo_latest_ready;
    std::vector<const char*> extensions;

    // Without the window's extensions there can be no surface.
    if (!add_window_extensions(config, extensions, error)) {
        return false;
    }

    std::vector<const char*> layers;

    // Validation is asked for: turn on the Khronos layer.
    if (validation) {
        layers.push_back("VK_LAYER_KHRONOS_validation");
    }

    // Validation and GPU markers both need the debug utils extension.
    if (validation || gpu_markers_asked()) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    const VkInstanceCreateFlags flags = add_optional_instance_extensions(config, extensions);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};

    app.pApplicationName = "OpenRAC";
    app.pEngineName = "OpenRAC";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};

    info.flags = flags;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    info.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
    info.ppEnabledLayerNames = layers.data();
    g->setup = config.setup;
    const VkResult r = create_instance(info);

    // The instance is needed for everything after this; stop here without it.
    if (r != VK_SUCCESS || g->instance == VK_NULL_HANDLE) {
        error = std::format("no Vulkan instance ({})", static_cast<int>(r));
        return false;
    }

    volkLoadInstance(g->instance);

    // Validation messages reach on_message through a debug messenger.
    if (validation) {
        make_messenger();
    }

    return true;
}

namespace {

// How the renderer ranks a kind of device: a discrete GPU beats an integrated one, which beats
// any other kind, then a CPU device.
int device_score(VkPhysicalDeviceType type) {
    // Each kind's rank.
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return 3;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return 1;
        case VK_PHYSICAL_DEVICE_TYPE_OTHER:
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        case VK_PHYSICAL_DEVICE_TYPE_MAX_ENUM:
        default:
            return 2;
    }
}

// Whether device `d`, with properties `p`, can run the renderer: Vulkan 1.3 with dynamic
// rendering, which the renderer draws with.
bool device_usable(VkPhysicalDevice d, const VkPhysicalDeviceProperties& p) {
    // The renderer needs Vulkan 1.3.
    if (p.apiVersion < VK_API_VERSION_1_3) {
        return false;
    }

    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    f2.pNext = &f13;
    vkGetPhysicalDeviceFeatures2(d, &f2);

    return f13.dynamicRendering != VK_FALSE;
}

// The queue families of device `d`.
std::vector<VkQueueFamilyProperties> queue_families(VkPhysicalDevice d) {
    std::uint32_t n = 0;

    vkGetPhysicalDeviceQueueFamilyProperties(d, &n, nullptr);
    std::vector<VkQueueFamilyProperties> queues(n);

    vkGetPhysicalDeviceQueueFamilyProperties(d, &n, queues.data());

    return queues;
}

// The device's first queue family that draws and can show the window; none when no family can.
std::optional<std::uint32_t> drawing_family(VkPhysicalDevice d) {
    const std::vector<VkQueueFamilyProperties> queues = queue_families(d);

    // Find the device's first queue family that draws and can show the window.
    for (std::uint32_t i = 0; i < queues.size(); ++i) {
        // The family cannot draw.
        if ((queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
            continue;
        }

        VkBool32 present = VK_TRUE;

        // With a window, the family must also be able to show it.
        if (g->surface != VK_NULL_HANDLE) {
            vkGetPhysicalDeviceSurfaceSupportKHR(d, i, g->surface, &present);
        }

        // The family can show the window.
        if (present != VK_FALSE) {
            return i;
        }
    }

    return std::nullopt;
}

// The devices the renderer may pick from: all of them, or only the one an outside owner names
// (OpenXR's, where the headset is).
std::vector<VkPhysicalDevice> candidate_devices() {
    std::uint32_t n = 0;

    vkEnumeratePhysicalDevices(g->instance, &n, nullptr);
    std::vector<VkPhysicalDevice> devices(n);

    vkEnumeratePhysicalDevices(g->instance, &n, devices.data());

    // An outside owner names the device: only it is considered.
    if (g->setup.physical_device != nullptr) {
        // Use the device the owner names, when it names one.
        if (const auto chosen = static_cast<VkPhysicalDevice>(
                g->setup.physical_device(g->setup.user, g->instance)
            )) {
            devices.assign(1, chosen);
        }
    }

    return devices;
}

// Notes the timestamp bits of the chosen queue, and logs whether the debug tools' GPU timers can
// work on it (the vk_gpu_timestamps gauge).
void note_timestamps() {
    g->timestamp_bits = queue_families(g->physical).at(g->family).timestampValidBits;

    // Whether the debug tools' GPU timers can work on this queue.
    if (g->timestamp_bits != 0) {
        log::info(
            "vulkan: gpu timestamps: yes ({} valid bits, {} ns a tick)",
            g->timestamp_bits,
            g->properties.limits.timestampPeriod
        );
    } else {
        log::info("vulkan: gpu timestamps: no (the queue keeps no timestamp bits)");
    }
}

}  // namespace

bool pick_device(std::string& error) {
    int best = -1;

    // Pick the best device that can run the renderer.
    for (VkPhysicalDevice d : candidate_devices()) {
        VkPhysicalDeviceProperties p{};

        vkGetPhysicalDeviceProperties(d, &p);

        // A device that cannot run the renderer is skipped.
        if (!device_usable(d, p)) {
            continue;
        }

        const std::optional<std::uint32_t> family = drawing_family(d);
        const int score = device_score(p.deviceType);

        // The first better device with a family that draws and shows the window is taken.
        if (family && score > best) {
            best = score;
            g->physical = d;
            g->family = *family;
        }
    }

    // No device passed the checks.
    if (g->physical == VK_NULL_HANDLE) {
        error = "no Vulkan 1.3 device with dynamic rendering that can show the window";
        return false;
    }

    vkGetPhysicalDeviceProperties(g->physical, &g->properties);
    note_timestamps();
    vkGetPhysicalDeviceFeatures(g->physical, &g->features);

    return true;
}

namespace {

// The extensions device `physical` offers.
std::vector<VkExtensionProperties> device_extensions(VkPhysicalDevice physical) {
    std::uint32_t n = 0;

    vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> offered(n);

    vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, offered.data());

    return offered;
}

// The presentation features (R-09) the device has and Config allows.
struct PresentAsk {
    bool id = false;                    // VK_KHR_present_id.
    bool wait = false;                  // VK_KHR_present_wait, only with present ids.
    bool latest = false;                // The FIFO latest-ready present mode.
    const char* latest_name = nullptr;  // Its extension: the KHR name or the older EXT one.
};

// Asks the device which presentation features it has, through the three structures given, and
// returns those Config allows.
PresentAsk ask_present_features(
    VkPhysicalDevicePresentIdFeaturesKHR& present_id,
    VkPhysicalDevicePresentWaitFeaturesKHR& present_wait,
    VkPhysicalDevicePresentModeFifoLatestReadyFeaturesKHR& latest_ready
) {
    const std::vector<VkExtensionProperties> offered = device_extensions(g->physical);

    const auto has = [&offered](const char* name) {
        return std::ranges::any_of(offered, [name](const VkExtensionProperties& e) {
            return std::strcmp(e.extensionName, name) == 0;
        });
    };
    PresentAsk ask;

    ask.latest_name = has(VK_KHR_PRESENT_MODE_FIFO_LATEST_READY_EXTENSION_NAME)
                          ? VK_KHR_PRESENT_MODE_FIFO_LATEST_READY_EXTENSION_NAME
                          : VK_EXT_PRESENT_MODE_FIFO_LATEST_READY_EXTENSION_NAME;
    // What the device says of each feature.
    present_id.pNext = &present_wait;
    present_wait.pNext = &latest_ready;
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    query.pNext = &present_id;
    vkGetPhysicalDeviceFeatures2(g->physical, &query);
    ask.id = g->allow_present_id && has(VK_KHR_PRESENT_ID_EXTENSION_NAME)
             && present_id.presentId == VK_TRUE;
    ask.wait = ask.id && g->allow_present_wait && has(VK_KHR_PRESENT_WAIT_EXTENSION_NAME)
               && present_wait.presentWait == VK_TRUE;
    ask.latest = g->allow_latest_ready && has(ask.latest_name)
                 && latest_ready.presentModeFifoLatestReady == VK_TRUE;

    return ask;
}

// Adds the extensions of the presentation features `ask` holds, in the order they are linked.
void add_present_extensions(std::vector<const char*>& extensions, const PresentAsk& ask) {
    // Each feature's extension.
    for (const auto& [asked, name] :
         {std::pair{ask.id, VK_KHR_PRESENT_ID_EXTENSION_NAME},
          std::pair{ask.wait, VK_KHR_PRESENT_WAIT_EXTENSION_NAME},
          std::pair{ask.latest, ask.latest_name}}) {
        // Only the extensions of the features asked for.
        if (asked) {
            extensions.push_back(name);
        }
    }
}

// Text for a yes or no in the log.
const char* yes_no(bool value) {
    return value ? "yes" : "no";
}

// Asks for the presentation extensions (R-09) the device offers and Config allows, adding their
// names to `extensions` and setting their features: VK_KHR_present_id, VK_KHR_present_wait (only
// with present ids), and the FIFO latest-ready present mode (the KHR name or the older EXT one).
// Only with a window, which they need. Returns the head of the feature chain: those asked for,
// linked present_id to present_wait to latest_ready, then `next`; notes in `g` which.
void* present_features(
    std::vector<const char*>& extensions,
    VkPhysicalDevicePresentIdFeaturesKHR& present_id,
    VkPhysicalDevicePresentWaitFeaturesKHR& present_wait,
    VkPhysicalDevicePresentModeFifoLatestReadyFeaturesKHR& latest_ready,
    void* next
) {
    g->present_id_enabled = false;
    g->present_wait_enabled = false;
    g->latest_ready_enabled = false;

    // Without a surface there is nothing presented.
    if (g->surface == VK_NULL_HANDLE) {
        return next;
    }

    const PresentAsk ask = ask_present_features(present_id, present_wait, latest_ready);

    present_id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    present_wait = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    latest_ready = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_MODE_FIFO_LATEST_READY_FEATURES_KHR};
    void* head = next;

    // The present mode that shows the latest frame at each refresh without tearing; linked
    // first, so it comes last in the chain.
    if (ask.latest) {
        latest_ready.presentModeFifoLatestReady = VK_TRUE;
        latest_ready.pNext = head;
        head = &latest_ready;
        g->latest_ready_enabled = true;
    }

    // Waits on a present id, which say when that present reached the screen.
    if (ask.wait) {
        present_wait.presentWait = VK_TRUE;
        present_wait.pNext = head;
        head = &present_wait;
        g->present_wait_enabled = true;
    }

    // Present ids: each present numbered, for the waits.
    if (ask.id) {
        present_id.presentId = VK_TRUE;
        present_id.pNext = head;
        head = &present_id;
        g->present_id_enabled = true;
    }

    add_present_extensions(extensions, ask);

    log::info(
        "vulkan: present ids {}, present waits {}, latest-ready mode {}",
        yes_no(ask.id),
        yes_no(ask.wait),
        yes_no(ask.latest)
    );

    return head;
}

// What make_device asks of the device: its features, linked from f13 through pNext, and the
// extensions. Its structures point at each other, so it stays where it was made.
struct DeviceAsk {
    VkPhysicalDeviceFeatures features{};  // The Vulkan 1.0 features.
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFaultFeaturesEXT fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    // Pipelines linked from parts at a draw.
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT library{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT
    };
    // Shader statistics.
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executables{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR
    };
    // The presentation features (present_features).
    VkPhysicalDevicePresentIdFeaturesKHR present_id{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR
    };
    VkPhysicalDevicePresentWaitFeaturesKHR present_wait{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR
    };
    VkPhysicalDevicePresentModeFifoLatestReadyFeaturesKHR latest_ready{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_MODE_FIFO_LATEST_READY_FEATURES_KHR
    };
    std::vector<const char*> extensions;  // The device extensions asked for.
};

// The Vulkan 1.0 features the renderer uses, of those the device has; `g` keeps them.
void ask_core_features(DeviceAsk& ask) {
    VkPhysicalDeviceFeatures& features = ask.features;

    features.fillModeNonSolid = g->features.fillModeNonSolid;
    features.samplerAnisotropy = g->features.samplerAnisotropy;
    features.depthClamp = g->features.depthClamp;  // GL_DEPTH_CLAMP (FrameInput::depth_clamp)
    features.shaderClipDistance = g->features.shaderClipDistance;  // the world's clip planes
    features.shaderCullDistance = g->features.shaderCullDistance;
    features.drawIndirectFirstInstance = g->features.drawIndirectFirstInstance;
    features.multiDrawIndirect = g->features.multiDrawIndirect;
    features.multiViewport = g->features.multiViewport;
    // The performance capture counts each timed pass's fragments (Frame::fragments).
    features.pipelineStatisticsQuery = g->features.pipelineStatisticsQuery;
    features.textureCompressionBC = g->features.textureCompressionBC;
    features.textureCompressionASTC_LDR = g->features.textureCompressionASTC_LDR;
#if OPENRAC_ENHANCED_RENDERING
    // Native enhanced compute providers need these optional storage-image operations.
    features.shaderStorageImageExtendedFormats = g->features.shaderStorageImageExtendedFormats;
    features.shaderStorageImageWriteWithoutFormat =
        g->features.shaderStorageImageWriteWithoutFormat;
    features.shaderStorageImageReadWithoutFormat = g->features.shaderStorageImageReadWithoutFormat;
    // Arm ASR's fragment passes also write storage images.
    features.fragmentStoresAndAtomics = g->features.fragmentStoresAndAtomics;
#endif
    g->features = features;
}

// The most material textures one descriptor set may index, from the device's update-after-bind
// limits less 32 for the other bindings; 0 when the limits leave too few.
std::uint32_t material_texture_capacity() {
    VkPhysicalDeviceDescriptorIndexingProperties indexing{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES
    };
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};

    properties.pNext = &indexing;
    vkGetPhysicalDeviceProperties2(g->physical, &properties);
    const auto limit = std::min(
        {indexing.maxPerStageDescriptorUpdateAfterBindSamplers,
         indexing.maxPerStageDescriptorUpdateAfterBindSampledImages,
         indexing.maxDescriptorSetUpdateAfterBindSamplers,
         indexing.maxDescriptorSetUpdateAfterBindSampledImages}
    );

    return limit > 32 ? std::min(1024u, limit - 32u) : 0;
}

// Reads the Vulkan 1.1, 1.2 and 1.3 features the device has into `ask`'s f11 and f12 and notes
// in `g` what the renderer can use of them; f13 asks for dynamic rendering, synchronization2 and
// ASTC HDR where the device has them.
void query_versioned_features(DeviceAsk& ask) {
    VkPhysicalDeviceFeatures2 available{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    VkPhysicalDeviceVulkan13Features supported13{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES
    };

    ask.f13.dynamicRendering = VK_TRUE;
    available.pNext = &ask.f11;
    ask.f11.pNext = &ask.f12;
    ask.f12.pNext = &supported13;
    vkGetPhysicalDeviceFeatures2(g->physical, &available);
    // Narrowed storage descriptors must bound dynamic shader indexing when supported.
    ask.features.robustBufferAccess = available.features.robustBufferAccess;
    g->features.robustBufferAccess = ask.features.robustBufferAccess;
    ask.f13.synchronization2 = supported13.synchronization2;
    g->synchronization2 = ask.f13.synchronization2 == VK_TRUE;
    g->astc_hdr = supported13.textureCompressionASTC_HDR;
    ask.f13.textureCompressionASTC_HDR = supported13.textureCompressionASTC_HDR;
    // shaderFloat16 is core in Vulkan 1.2; storage16BitAccess is a separate feature and is not
    // needed.
    g->shader_float16 = ask.f12.shaderFloat16
                        && renderer::render_opt::enabled(renderer::render_opt::Opt::ShaderFloat16);
    // The vendor FSR half path also uses native 16-bit integer indexing. No 16-bit storage is
    // enabled.
    ask.features.shaderInt16 = g->shader_float16 && available.features.shaderInt16;
    g->features.shaderInt16 = ask.features.shaderInt16;
    // Arm ASR's prebuilt shaders also use subgroup operations on their 16-bit values.
    g->subgroup_extended_types = g->shader_float16 && ask.f12.shaderSubgroupExtendedTypes;
    g->viewport_index_supported = ask.features.multiViewport && ask.f12.shaderOutputViewportIndex;
    // Vulkan 1.3 made extended dynamic state core, with no feature to ask for (documented: the
    // Vulkan 1.3 promotion of VK_EXT_extended_dynamic_state); the device was chosen for 1.3.
    g->extended_dynamic_state = g->properties.apiVersion >= VK_API_VERSION_1_3;
    g->bindless_supported = ask.f11.shaderDrawParameters
                            && ask.f12.shaderSampledImageArrayNonUniformIndexing
                            && ask.f12.descriptorBindingSampledImageUpdateAfterBind
                            && ask.f12.descriptorBindingPartiallyBound;
}

// Asks in `ask`'s f11 and f12, linked after f13, for the Vulkan 1.1 and 1.2 features the
// renderer uses where `g` found them.
void ask_versioned_features(DeviceAsk& ask) {
    ask.f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    ask.f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    ask.f12.shaderFloat16 = g->shader_float16 ? VK_TRUE : VK_FALSE;
    ask.f12.shaderSubgroupExtendedTypes = g->subgroup_extended_types ? VK_TRUE : VK_FALSE;
    ask.f12.shaderOutputViewportIndex = g->viewport_index_supported ? VK_TRUE : VK_FALSE;
    ask.f13.pNext = &ask.f11;
    ask.f11.pNext = &ask.f12;

    // Bindless material textures need these four features, which the check above found.
    if (g->bindless_supported) {
        ask.f11.shaderDrawParameters = VK_TRUE;
        ask.f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        ask.f12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        ask.f12.descriptorBindingPartiallyBound = VK_TRUE;
    }
}

// Device fault reports say what went wrong after a lost device, where the driver can give them:
// asks for the extension and its feature, linked after f12, when the feature is there too.
void ask_device_fault(DeviceAsk& ask) {
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    query.pNext = &ask.fault;
    vkGetPhysicalDeviceFeatures2(g->physical, &query);

    // The extension alone is not enough; the feature must be there too. Vendor dumps are left
    // off.
    if (ask.fault.deviceFault) {
        ask.extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        ask.fault.deviceFaultVendorBinary = VK_FALSE;
        ask.fault.pNext = ask.f12.pNext;
        ask.f12.pNext = &ask.fault;
        g->device_fault_enabled = true;
    }
}

// Asks for offered extension `name` when the renderer can use it.
void ask_offered_extension(DeviceAsk& ask, const char* name) {
    // A driver that offers it (MoltenVK) must be told the application knows it carries out only
    // part of Vulkan. What it leaves out (point polygons, wide lines, cull distances, logic ops)
    // the renderer does not use; triangle fans it has.
    constexpr const char* kPortabilitySubset = "VK_KHR_portability_subset";  // vulkan_beta.h
    // Windows only (vulkan_win32.h): a driver may otherwise make a window covering the display
    // exclusive full screen; the swapchain says it must not (vkgl_present.cpp).
    constexpr const char* kFullScreenExclusive = "VK_EXT_full_screen_exclusive";

    const auto is = [name](const char* other) {
        return std::strcmp(name, other) == 0;
    };

#ifdef OPENRAC_TRACY
    // Tracy lines up GPU and CPU times through calibrated timestamps.
    if (is(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
        ask.extensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    }
#endif
    // The device carries out only part of Vulkan and must be told the renderer knows it.
    if (is(kPortabilitySubset)) {
        ask.extensions.push_back(kPortabilitySubset);
    }

    // Device fault reports, where the driver can give them.
    if (is(VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
        ask_device_fault(ask);
    }

    // GPU breadcrumbs (AMD buffer markers or NVIDIA checkpoints) when they are allowed.
    if (g->allow_gpu_breadcrumbs) {
        // Check each of the two breadcrumb extensions by name.
        for (const char* breadcrumbs :
             {VK_AMD_BUFFER_MARKER_EXTENSION_NAME,
              VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME}) {
            // Take whichever of the two this driver offers.
            if (is(breadcrumbs)) {
                ask.extensions.push_back(breadcrumbs);
            }
        }
    }

    // The HDR screen's metadata (hdr_output.cpp), with HDR's colour spaces only.
    if (g->hdr.colour_spaces && is(VK_EXT_HDR_METADATA_EXTENSION_NAME)) {
        ask.extensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
        g->hdr.metadata = true;
    }

    // It needs VK_KHR_get_surface_capabilities2 on the instance.
    if (g->surface_capabilities2 && is(kFullScreenExclusive)) {
        ask.extensions.push_back(kFullScreenExclusive);
        g->no_exclusive_full_screen = true;
    }
}

// Whether `offered` names extension `name`.
bool offers_extension(const std::vector<VkExtensionProperties>& offered, const char* name) {
    return std::ranges::any_of(offered, [name](const VkExtensionProperties& e) {
        return std::strcmp(e.extensionName, name) == 0;
    });
}

// Asks for the optional device extensions this device offers.
void ask_optional_extensions(DeviceAsk& ask) {
    const std::vector<VkExtensionProperties> offered = device_extensions(g->physical);

    // Turn on the optional device extensions this device offers.
    for (const VkExtensionProperties& e : offered) {
        ask_offered_extension(ask, e.extensionName);
    }

    // The same operations under two names: the EXT one where offered, which more tools know.
    for (const char* name :
         {VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME, VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME}) {
        // Take the first name offered, the EXT one before the KHR one.
        if (offers_extension(offered, name) && !g->load_store_none) {
            ask.extensions.push_back(name);
            g->load_store_none = true;
        }
    }

    // Shader statistics for profiling on a device (OPENRAC_VK_PIPELINE_STATS).
    g->pipeline_stats =
        env::flag(env::Var::VkPipelineStats)
        && offers_extension(offered, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);

    // Statistics were asked for and the device can give them.
    if (g->pipeline_stats) {
        ask.extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
    }
}

// Pipelines linked from parts at a draw (vk-pipeline-library), where the device links them fast:
// asks for both extensions and the feature, linked after f12. Desktop drivers only for now: the
// phones' drivers carry the extension unevenly.
void ask_pipeline_library([[maybe_unused]] DeviceAsk& ask) {
    g->libraries.enabled = false;
#if !defined(__ANDROID__)
    const std::vector<VkExtensionProperties> offered = device_extensions(g->physical);

    VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT fast{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT
    };
    VkPhysicalDeviceProperties2 asked{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};

    asked.pNext = &fast;
    VkPhysicalDeviceFeatures2 offers{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    offers.pNext = &ask.library;
    const bool named =
        offers_extension(offered, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
        && offers_extension(offered, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);

    // Ask for the library features and their fast linking only when both extensions are there.
    if (named) {
        vkGetPhysicalDeviceFeatures2(g->physical, &offers);
        vkGetPhysicalDeviceProperties2(g->physical, &asked);
    }

    // Linking that is not fast would only move the compile, so it is not taken.
    if (named && ask.library.graphicsPipelineLibrary == VK_TRUE
        && fast.graphicsPipelineLibraryFastLinking == VK_TRUE && g->extended_dynamic_state) {
        ask.extensions.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        ask.extensions.push_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
        ask.library = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
        ask.library.graphicsPipelineLibrary = VK_TRUE;
        ask.library.pNext = ask.f12.pNext;
        ask.f12.pNext = &ask.library;
        g->libraries.enabled = true;
    }
#endif
    log::info("vulkan: pipelines linked from parts at a draw: {}", yes_no(g->libraries.enabled));
}

// Shader statistics need the executable properties feature turned on too, linked after f12.
void ask_pipeline_executables(DeviceAsk& ask) {
    // Only when statistics were asked for and the device can give them.
    if (g->pipeline_stats) {
        ask.executables.pipelineExecutableInfo = VK_TRUE;
        ask.executables.pNext = ask.f12.pNext;
        ask.f12.pNext = &ask.executables;
        log::info("vulkan: pipeline shader statistics are logged (OPENRAC_VK_PIPELINE_STATS)");
    }
}

// Makes the device from `info`, through the outside owner when there is one (OpenXR:
// xrCreateVulkanDeviceKHR), which adds what it needs.
VkResult create_device(const VkDeviceCreateInfo& info) {
    // An outside owner adds what it needs to the device.
    if (g->setup.create_device != nullptr) {
        void* made = nullptr;

        const auto r = static_cast<VkResult>(g->setup.create_device(
            g->setup.user, reinterpret_cast<void*>(vkGetInstanceProcAddr), g->physical, &info, &made
        ));

        g->device = static_cast<VkDevice>(made);
        return r;
    }

    return vkCreateDevice(g->physical, &info, nullptr, &g->device);
}

// Makes the memory allocator every image and buffer is made through. False when it cannot be
// made.
bool make_allocator() {
    VmaAllocatorCreateInfo alloc{};

    alloc.vulkanApiVersion = VK_API_VERSION_1_3;
    alloc.physicalDevice = g->physical;
    alloc.device = g->device;
    alloc.instance = g->instance;
    VmaVulkanFunctions functions{};

    vmaImportVulkanFunctionsFromVolk(&alloc, &functions);
    alloc.pVulkanFunctions = &functions;

    return check(vmaCreateAllocator(&alloc, &g->allocator), "the memory allocator");
}

// Whether the device can draw depth and stencil to format `f`.
bool depth_attachment(VkFormat f) {
    VkFormatProperties p{};

    vkGetPhysicalDeviceFormatProperties(g->physical, f, &p);
    return (p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
}

// Chooses the depth formats: D24S8 where the device can draw to it, else D32S8; the float depth
// format D32S8, else the one chosen.
void choose_depth_formats() {
    g->float_depth_format = g->depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;

    // Use D24S8 where the device can draw to it, else D32S8.
    for (const VkFormat f : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        // The first format the device can draw depth and stencil to wins.
        if (depth_attachment(f)) {
            g->depth_format = f;
            break;
        }
    }

    // Without a D32S8 attachment, the float depth format falls back to the one chosen above.
    if (!depth_attachment(VK_FORMAT_D32_SFLOAT_S8_UINT)) {
        g->float_depth_format = g->depth_format;
    }
}

}  // namespace

bool make_device(std::string& error) {
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};

    queue.queueFamilyIndex = g->family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    DeviceAsk ask;

    ask_core_features(ask);
    query_versioned_features(ask);
    g->material_texture_capacity = material_texture_capacity();
    g->bindless_supported = g->bindless_supported && g->material_texture_capacity >= 16;
    ask_versioned_features(ask);

    // Only a device that shows a window needs a swapchain.
    if (g->surface != VK_NULL_HANDLE) {
        ask.extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    ask_optional_extensions(ask);
    ask_pipeline_library(ask);
    ask_pipeline_executables(ask);
    const void* const features_chain = present_features(
        ask.extensions, ask.present_id, ask.present_wait, ask.latest_ready, &ask.f13
    );
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};

    info.pNext = features_chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<std::uint32_t>(ask.extensions.size());
    info.ppEnabledExtensionNames = ask.extensions.data();
    info.pEnabledFeatures = &ask.features;
    const VkResult r = create_device(info);

    // Nothing after this can run without a device.
    if (r != VK_SUCCESS || g->device == VK_NULL_HANDLE) {
        error = std::format("no Vulkan device ({})", static_cast<int>(r));
        return false;
    }

    log::info(
        "vulkan: shaderFloat16 arithmetic {} (storage layouts unchanged)",
        g->shader_float16 ? "enabled" : "disabled"
    );
    volkLoadDevice(g->device);
    vkGetDeviceQueue(g->device, g->family, 0, &g->queue);

    // All images and buffers are made through the allocator.
    if (!make_allocator()) {
        error = "no memory allocator";
        return false;
    }

    setup_gpu_breadcrumbs();
    choose_depth_formats();

    return make_pipeline_cache();
}

namespace {

// Makes frame `f`'s query pools: GPU timers where the queue keeps timestamp bits, and the timed
// passes' fragment counts where the device has pipeline statistics too. False when a pool cannot
// be made.
bool make_frame_queries(Frame& f) {
    // No timestamp bits: no timers and no counts.
    if (!g->timestamp_bits) {
        return true;
    }

    VkQueryPoolCreateInfo queries{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};

    queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queries.queryCount = kTimestamps;

    // A pool that cannot be made stops the setup.
    if (!check(vkCreateQueryPool(g->device, &queries, nullptr, &f.timestamps), "timestamp pool")) {
        return false;
    }

    // The timed passes' fragment counts, where the device has pipeline statistics.
    if (!g->features.pipelineStatisticsQuery) {
        return true;
    }

    VkQueryPoolCreateInfo statistics{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};

    statistics.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    statistics.queryCount = kTimestamps / 2;
    statistics.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;

    return check(vkCreateQueryPool(g->device, &statistics, nullptr, &f.fragments), "fragment pool");
}

// Makes frame `f`'s command pool, its two command buffers (the uploads' and the drawing's), its
// fence, signalled, and its acquire semaphore. False when the pool or buffers cannot be made.
bool make_frame_commands(Frame& f) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};

    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool.queueFamilyIndex = g->family;

    // Each frame records into a command pool of its own.
    if (!check(vkCreateCommandPool(g->device, &pool, nullptr, &f.pool), "a command pool")) {
        return false;
    }

    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};

    alloc.commandPool = f.pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 2;
    std::array<VkCommandBuffer, 2> buffers{};

    // One buffer for the uploads and one for the frame's drawing.
    if (!check(vkAllocateCommandBuffers(g->device, &alloc, buffers.data()), "command buffers")) {
        return false;
    }

    f.upload = buffers[0];
    f.main = buffers[1];
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};

    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(g->device, &fence, nullptr, &f.fence);
    const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};

    vkCreateSemaphore(g->device, &semaphore, nullptr, &f.acquired);

    return true;
}

// Makes the buffer that stands in for unbound vertex, uniform, storage and texel buffers: zeros, with
// (0, 0, 0, 1) as floats and as integers, and a texel view per format a shader may read it as.
bool make_dummy_buffer() {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = 512;
    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                 | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO;
    alloc.flags =
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    alloc.requiredFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo got{};

    // The buffer that stands in for unbound vertex, uniform, storage and texel buffers.
    if (!check(
            vmaCreateBuffer(
                g->allocator, &info, &alloc, &g->dummy_buffer, &g->dummy_allocation, &got
            ),
            "the default buffer"
        )) {
        return false;
    }

    auto* bytes = static_cast<std::uint8_t*>(got.pMappedData);

    std::memset(bytes, 0, 512);
    const float one_f[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const std::uint32_t one_u[4] = {0, 0, 0, 1};

    std::memcpy(bytes + kDefaultFloat, one_f, sizeof one_f);
    std::memcpy(bytes + kDefaultInteger, one_u, sizeof one_u);
    const VkFormat formats[] =
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32B32A32_UINT,
         VK_FORMAT_R32G32B32A32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SINT};

    // One texel view of the default buffer per format a shader may read it as.
    for (std::size_t i = 0; i < std::size(formats); ++i) {
        VkBufferViewCreateInfo v{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};

        v.buffer = g->dummy_buffer;
        v.format = formats[i];
        v.range = 256;
        vkCreateBufferView(g->device, &v, nullptr, &g->dummy_views[i]);
    }

    return true;
}

}  // namespace

bool make_frames() {
    // Make each frame's upload ring, query pools, command pool and command buffers.
    for (Frame& f : g->frames) {
        // The frame's upload ring, its query pools or its commands could not be made.
        if (!reserve_upload_ring(f) || !make_frame_queries(f) || !make_frame_commands(f)) {
            return false;
        }
    }

    return true;
}

bool make_dummies() {
    // Without the stand-in buffer, unbound buffers have nothing to read.
    if (!make_dummy_buffer()) {
        return false;
    }

    // GL's incomplete texture reads opaque black.
    g->dummy_image = make_image(
        {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 4}, 1, 1, 1, VK_SAMPLE_COUNT_1_BIT
    );

    // Without the stand-in texture, unbound samplers have nothing to read.
    if (!g->dummy_image) {
        return false;
    }

    const std::uint8_t black[4] = {0, 0, 0, 0xFF};
    const Slice s = ring_copy(black, 4);
    VkCommandBuffer cmd = upload_cmd();

    copy_to_image(cmd, *g->dummy_image, s, 0, 0, 0, 1, 1);
    barrier(cmd, *g->dummy_image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    return true;
}

bool make_surface(SDL_Window* window, std::string& error) {
#if defined(__ANDROID__)
    // Made with the instance's own functions, from the window SDL holds.
    auto* native = static_cast<ANativeWindow*>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr
    ));
    VkAndroidSurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};

    info.window = native;

    // The window SDL holds may be gone, or the driver may refuse it.
    if (native == nullptr
        || vkCreateAndroidSurfaceKHR(g->instance, &info, nullptr, &g->surface) != VK_SUCCESS) {
        error = "no Vulkan surface for the window";
        return false;
    }

    return true;
#else
    // SDL makes the surface for whichever window system it runs on.
    if (!SDL_Vulkan_CreateSurface(window, g->instance, nullptr, &g->surface)) {
        error = std::format("no Vulkan surface for the window: {}", SDL_GetError());
        return false;
    }

    return true;
#endif
}

void describe_device() {
    const VkPhysicalDeviceProperties& p = g->properties;

    g->device_name = p.deviceName;
    g->api_version = version_text(p.apiVersion);
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};

    p2.pNext = &driver;
    vkGetPhysicalDeviceProperties2(g->physical, &p2);
    g->driver_version =
        driver.driverInfo[0] != '\0'
            ? std::format(
                  "{} {}", std::string_view(driver.driverName), std::string_view(driver.driverInfo)
              )
            : std::string(driver.driverName);
    g->software = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    g->lavapipe = driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE;
    g->gl_renderer = std::format("{} (Vulkan)", g->device_name);
    g->gl_version = std::format("4.1 OpenRAC on Vulkan {}, {}", g->api_version, g->driver_version);
}

namespace {

// Stops the work that uses the device and saves what the next run reads: the pre-warm workers
// and a save on its own thread first (they use the programs' modules and the cache), then the
// GPU, then the passes' own resources and the caches.
void stop_device_work() {
    // The pre-warm workers stop first: they use the programs' modules and the cache. A save
    // on its own thread ends before the last one below.
    stop_pipeline_prewarm();
    g->cache_saver.join();
    vkDeviceWaitIdle(g->device);
    // Teardown drains all slots directly; resource retirement must not begin another recording.
    g->frame_pending = false;
    release_depth_combine();
    release_colour_transform();
    release_hdr();
    tracy_gpu_close();
    gpu_release();
    material_release();
    save_pipeline_manifest();
    save_pipeline_cache();
    std::string spirv_error;

    // The SPIR-V compiled this run, kept for the next.
    if (!g->spirv_cache.save(spirv_error)) {
        log::warn("vulkan: could not save the SPIR-V cache: {}", spirv_error);
    }
}

// Releases the GL objects the game left: textures, renderbuffers, buffers, then programs, running
// the work each frame put off before and after.
void release_gl_objects() {
    // Run the work each frame put off until its slot came round again.
    for (Frame& f : g->frames) {
        // Window teardown can run after the statistics singleton's destructor. Drain
        // measurements only at live frame-slot reuse, never call stats from static shutdown.
        run_deferred(f);
    }

    // The GL objects the game left: textures, renderbuffers, buffers, then programs.
    for (auto& [name, t] : g->textures.objects) {
        t.image.reset();
    }

    // The renderbuffers the game left.
    for (auto& [name, r] : g->renderbuffers.objects) {
        r.image.reset();
    }

    // The buffers the game left.
    for (auto& [name, b] : g->buffers.objects) {
        destroy_buffer(b);
    }

    clear_test_programs();

    // A program with no serial was never linked, so it holds nothing to release.
    for (auto& [name, p] : g->programs.objects) {
        // The program was linked and holds Vulkan objects.
        if (p.serial != 0) {
            release_program(p);
        }
    }

    // Releasing the programs put off more work; run it now.
    for (Frame& f : g->frames) {
        run_deferred(f);
    }
}

// Releases the device's pipelines, samplers, default resources and kept descriptor sets.
void release_device_objects() {
    // The device's pipelines, samplers and default resources.
    for (auto& [key, pipeline] : g->pipelines) {
        vkDestroyPipeline(g->device, pipeline, nullptr);
    }

    destroy_pipeline_libraries();

    // The samplers made for each sampler state, by their packed key.
    for (auto& [key, sampler] : g->vk_samplers) {
        vkDestroySampler(g->device, sampler, nullptr);
    }

    g->default_colour.reset();
    g->default_depth.reset();
    g->dummy_image.reset();

    // The views of the default buffer.
    for (VkBufferView v : g->dummy_views) {
        vkDestroyBufferView(g->device, v, nullptr);
    }

    // The default buffer exists only once make_dummies ran.
    if (g->dummy_buffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(g->allocator, g->dummy_buffer, g->dummy_allocation);
    }

    // The descriptor sets kept across frames go with their pools (R-14).
    for (VkDescriptorPool pool : g->persistent_sets.pools) {
        vkDestroyDescriptorPool(g->device, pool, nullptr);
    }
}

// Releases each frame's staging, upload chunks, descriptor pools, command pool, queries and sync
// objects.
void release_frames() {
    // Each frame's staging, upload chunks, descriptor pools, command pool, queries and sync
    // objects.
    for (Frame& f : g->frames) {
        release_bulk_texture_staging(f);

        // The frame's upload chunks.
        for (const Chunk& c : f.chunks) {
            vmaDestroyBuffer(g->allocator, c.buffer, c.allocation);
        }

        // The frame's descriptor pools.
        for (VkDescriptorPool pool : f.pools) {
            vkDestroyDescriptorPool(g->device, pool, nullptr);
        }

        vkDestroyCommandPool(g->device, f.pool, nullptr);
        vkDestroyQueryPool(g->device, f.timestamps, nullptr);
        vkDestroyQueryPool(g->device, f.fragments, nullptr);
        vkDestroyFence(g->device, f.fence, nullptr);
        vkDestroySemaphore(g->device, f.acquired, nullptr);
    }
}

// Releases the render semaphores, the swapchain, the pipeline cache and, last, the allocator.
void release_presentation_and_allocator() {
    // The render semaphores, one per swapchain image.
    for (VkSemaphore s : g->rendered) {
        vkDestroySemaphore(g->device, s, nullptr);
    }

    // The swapchain exists only with a window.
    if (g->swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g->device, g->swapchain, nullptr);
    }

    // The cache exists once make_pipeline_cache ran.
    if (g->pipeline_cache != VK_NULL_HANDLE) {
        vkDestroyPipelineCache(g->device, g->pipeline_cache, nullptr);
        g->pipeline_cache = VK_NULL_HANDLE;
    }

    // The allocator goes last, after every buffer made through it.
    if (g->allocator != nullptr) {
        // The GPU breadcrumbs buffer was made through the allocator.
        if (g->gpu_breadcrumbs && g->gpu_breadcrumbs->buffer) {
            vmaDestroyBuffer(
                g->allocator, g->gpu_breadcrumbs->buffer, g->gpu_breadcrumbs->allocation
            );
        }

        vmaDestroyAllocator(g->allocator);
    }
}

}  // namespace

void destroy_all() {
    // The device and everything made from it go first, once the GPU is idle.
    if (g->device != VK_NULL_HANDLE) {
        stop_device_work();
        release_gl_objects();
        release_device_objects();
        release_frames();
        release_presentation_and_allocator();
        vkDestroyDevice(g->device, nullptr);
        g->device = VK_NULL_HANDLE;
    }

    // The surface belongs to the instance, so it goes before it.
    if (g->surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(g->instance, g->surface, nullptr);
    }

    // The validation messenger also belongs to the instance.
    if (g->messenger != VK_NULL_HANDLE) {
        vkDestroyDebugUtilsMessengerEXT(g->instance, g->messenger, nullptr);
    }

    // The instance goes last.
    if (g->instance != VK_NULL_HANDLE) {
        vkDestroyInstance(g->instance, nullptr);
    }
}

}  // namespace openrac::vkgl::detail
