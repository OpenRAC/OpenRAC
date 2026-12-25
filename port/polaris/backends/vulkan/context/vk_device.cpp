// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Setting the device up and taking it down (vk_internal.h): the physical device, the logical device
// and its queue, the window's surface, and destroy_all.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <volk.h>

#include <SDL3/SDL_vulkan.h>

#include "common/breadcrumbs.h"
#include "common/env.h"
#include "common/log.h"
#include "polaris/backends/vulkan/commands/render_passes.h"
#include "polaris/backends/vulkan/context/vk_device_internal.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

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

// The extensions device `physical` offers.
std::vector<VkExtensionProperties> device_extensions(VkPhysicalDevice physical) {
    std::uint32_t n = 0;

    vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> offered(n);

    vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, offered.data());

    return offered;
}

// Whether `offered` names extension `name`.
bool offers_extension(const std::vector<VkExtensionProperties>& offered, const char* name) {
    return std::ranges::any_of(offered, [name](const VkExtensionProperties& e) {
        return std::strcmp(e.extensionName, name) == 0;
    });
}

// The extensions Vulkan 1.1 and 1.2 need for dynamic rendering (core in 1.3), in the order they
// depend on each other.
constexpr std::array<const char*, 3> kDynamicRenderingExtensions = {
    VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
    VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME,
    VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
};

// The Vulkan version the renderer uses on a device of version `version`: its major and minor,
// at most 1.3, and at most OPENRAC_VULKAN_VERSION (1.1 or 1.2) when it is set.
std::uint32_t used_version(std::uint32_t version) {
    const std::uint32_t own =
        VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), 0);
    std::uint32_t most = VK_API_VERSION_1_3;
    const std::optional<std::string_view> asked = env::value(env::Var::VulkanVersion);

    // A lower version asked for, as on a tier T1 device.
    if (asked == "1.1") {
        most = VK_API_VERSION_1_1;
    } else if (asked == "1.2") {
        most = VK_API_VERSION_1_2;
    } else if (asked) {
        log::warn("OPENRAC_VULKAN_VERSION: expected 1.1 or 1.2, got {}", *asked);
    }

    return std::min(own, most);
}

// Whether the chosen device has dynamic rendering for the renderer: core in 1.3, three extensions
// before. OPENRAC_VULKAN_RENDER_PASSES makes a device below 1.3 go without it.
bool has_dynamic_rendering() {
    // 1.3 always has it.
    if (g->vulkan_version >= VK_API_VERSION_1_3) {
        return true;
    }

    const std::vector<VkExtensionProperties> offered = device_extensions(g->physical);

    const bool named = std::ranges::all_of(kDynamicRenderingExtensions, [&](const char* name) {
        return offers_extension(offered, name);
    });

    // An extension is missing, or a test asks for the other path.
    if (!named || env::flag(env::Var::VulkanRenderPasses)) {
        return false;
    }

    VkPhysicalDeviceDynamicRenderingFeatures rendering{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES
    };
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    f2.pNext = &rendering;
    vkGetPhysicalDeviceFeatures2(g->physical, &f2);

    return rendering.dynamicRendering != VK_FALSE;
}

// Notes in `g` how passes are begun on the chosen device, and whether a pass can resolve depth: a
// device that cannot draws without multisampling.
void note_rendering() {
    g->dynamic_rendering = has_dynamic_rendering();

    // Dynamic rendering brings the depth resolve, and so does Vulkan 1.2.
    if (g->dynamic_rendering) {
        return;
    }

    const std::vector<VkExtensionProperties> offered = device_extensions(g->physical);

    g->depth_resolve =
        g->vulkan_version >= VK_API_VERSION_1_2
        || (offers_extension(offered, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME)
            && offers_extension(offered, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME));

    // The properties below exist only with the extension.
    if (!g->depth_resolve) {
        return;
    }

    VkPhysicalDeviceDepthStencilResolveProperties resolve{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES
    };
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};

    properties.pNext = &resolve;
    vkGetPhysicalDeviceProperties2(g->physical, &properties);
    g->resolves_one_aspect = resolve.independentResolveNone == VK_TRUE;

    // Both aspects are resolved then, so the one not asked for is saved around it.
    if (!g->resolves_one_aspect) {
        g->quirks.copy_damages_aspect = true;
    }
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
        if (p.apiVersion < VK_API_VERSION_1_1) {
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
        error = "no Vulkan 1.1 device that can show the window";
        return false;
    }

    vkGetPhysicalDeviceProperties(g->physical, &g->properties);
    g->vulkan_version = used_version(g->properties.apiVersion);
    g->quirks = driver_quirks(g->properties);
    note_rendering();
    log::info(
        "vulkan: tier {} (Vulkan {}.{}{})",
        g->vulkan_version >= VK_API_VERSION_1_3 ? "T2" : "T1",
        VK_API_VERSION_MAJOR(g->vulkan_version),
        VK_API_VERSION_MINOR(g->vulkan_version),
        g->dynamic_rendering ? "" : ", render pass objects"
    );
    note_timestamps();
    vkGetPhysicalDeviceFeatures(g->physical, &g->features);

    return true;
}

namespace {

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

// The features Vulkan 1.1 has as structures of their own (or of extensions), which 1.2 and 1.3
// gather into VkPhysicalDeviceVulkan11/12/13Features. A device below 1.2 may be asked only these.
struct OwnFeatures {
    VkPhysicalDeviceShaderDrawParametersFeatures draw_parameters{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES
    };
    VkPhysicalDeviceDescriptorIndexingFeatures indexing{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES
    };
    VkPhysicalDeviceShaderFloat16Int8Features float16{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES
    };
    VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures subgroup_types{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES
    };
    VkPhysicalDeviceDynamicRenderingFeatures rendering{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES
    };
    VkPhysicalDeviceSynchronization2Features synchronization2{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES
    };
};

// What make_device asks of the device: its features, linked from `head` through pNext, and the
// extensions. Its structures point at each other, so it stays where it was made.
struct DeviceAsk {
    VkPhysicalDeviceFeatures features{};  // The Vulkan 1.0 features.
    // The renderer's view of the newer features, filled on every version; only a 1.2 or 1.3
    // device is asked through these structures themselves (ask_versioned_features).
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    OwnFeatures own;  // The same features a device below 1.2 is asked through.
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
    void* head = nullptr;                 // The first feature structure of the chain.
    bool int16 = false;                   // Whether the device has shaderInt16.

    // Puts feature structure `feature` at the head of the chain.
    void link(void* feature) {
        static_cast<VkBaseOutStructure*>(feature)->pNext = static_cast<VkBaseOutStructure*>(head);
        head = feature;
    }
};

// The Vulkan 1.0 features the renderer uses, of those the device has; `g` keeps them.
void ask_core_features(DeviceAsk& ask) {
    VkPhysicalDeviceFeatures& features = ask.features;

    features.fillModeNonSolid = g->features.fillModeNonSolid;
    features.samplerAnisotropy = g->features.samplerAnisotropy;
    features.depthClamp = g->features.depthClamp;                  // FrameInput::depth_clamp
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
// limits less 32 for the other bindings; 0 when the limits leave too few, or below 1.2 without
// descriptor indexing, where the limits do not exist.
std::uint32_t material_texture_capacity() {
    // Below 1.2 without descriptor indexing there are no limits to read.
    if (g->vulkan_version < VK_API_VERSION_1_2 && !g->bindless_supported) {
        return 0;
    }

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

// Reads the newer features of a device below Vulkan 1.2 into `ask`'s f11, f12 and f13 (the
// renderer's view of them), through the structures of their own, each only where its extension is
// offered; notes in `ask` which extensions to ask for.
void query_own_features(DeviceAsk& ask) {
    const std::vector<VkExtensionProperties> offered = device_extensions(g->physical);
    OwnFeatures& own = ask.own;
    VkPhysicalDeviceFeatures2 available{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    available.pNext = &own.draw_parameters;
    auto* last = reinterpret_cast<VkBaseOutStructure*>(&own.draw_parameters);

    // Each optional structure, only where the device offers its extension.
    for (const auto& [name, feature] :
         {std::pair<const char*, void*>{VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME, &own.indexing},
          std::pair<const char*, void*>{VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME, &own.float16},
          std::pair<const char*, void*>{
              VK_KHR_SHADER_SUBGROUP_EXTENDED_TYPES_EXTENSION_NAME, &own.subgroup_types
          },
          std::pair<const char*, void*>{
              VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, &own.synchronization2
          }}) {
        // Not offered: the feature stays off.
        if (offers_extension(offered, name)) {
            last->pNext = static_cast<VkBaseOutStructure*>(feature);
            last = last->pNext;
        }
    }

    vkGetPhysicalDeviceFeatures2(g->physical, &available);
    ask.features.robustBufferAccess = available.features.robustBufferAccess;
    ask.int16 = available.features.shaderInt16 == VK_TRUE;
    ask.f11.shaderDrawParameters = own.draw_parameters.shaderDrawParameters;
    ask.f12.shaderSampledImageArrayNonUniformIndexing =
        own.indexing.shaderSampledImageArrayNonUniformIndexing;
    ask.f12.descriptorBindingSampledImageUpdateAfterBind =
        own.indexing.descriptorBindingSampledImageUpdateAfterBind;
    ask.f12.descriptorBindingPartiallyBound = own.indexing.descriptorBindingPartiallyBound;
    ask.f12.shaderFloat16 = own.float16.shaderFloat16;
    ask.f12.shaderSubgroupExtendedTypes = own.subgroup_types.shaderSubgroupExtendedTypes;
    // A viewport chosen in the vertex stage needs SPIR-V 1.5, Vulkan 1.2: never below it.
    ask.f12.shaderOutputViewportIndex = VK_FALSE;
    ask.f13.synchronization2 = own.synchronization2.synchronization2;
}

// Reads the Vulkan 1.1, 1.2 and 1.3 features the device has into `ask`'s f11, f12 and f13 and
// notes in `g` what the renderer can use of them: dynamic rendering, and synchronization2 and ASTC
// HDR where the device has them.
void query_versioned_features(DeviceAsk& ask) {
    // Below 1.2 the features have structures of their own.
    if (g->vulkan_version < VK_API_VERSION_1_2) {
        query_own_features(ask);
    } else {
        VkPhysicalDeviceFeatures2 available{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

        VkPhysicalDeviceVulkan13Features supported13{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES
        };
        VkPhysicalDeviceSynchronization2Features synchronization2{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES
        };
        const bool version13 = g->vulkan_version >= VK_API_VERSION_1_3;

        available.pNext = &ask.f11;
        ask.f11.pNext = &ask.f12;
        // 1.3 has its own structure; 1.2 has synchronization2 as an extension at most.
        ask.f12.pNext = version13 ? static_cast<void*>(&supported13) : nullptr;

        // On 1.2, synchronization2 only where its extension is offered.
        if (!version13
            && offers_extension(
                device_extensions(g->physical), VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME
            )) {
            ask.f12.pNext = &synchronization2;
        }

        vkGetPhysicalDeviceFeatures2(g->physical, &available);
        ask.features.robustBufferAccess = available.features.robustBufferAccess;
        ask.int16 = available.features.shaderInt16 == VK_TRUE;
        ask.f13.synchronization2 =
            version13 ? supported13.synchronization2 : synchronization2.synchronization2;
        ask.f13.textureCompressionASTC_HDR = supported13.textureCompressionASTC_HDR;
        ask.f11.pNext = ask.f12.pNext = nullptr;
    }

    // Narrowed storage descriptors must bound dynamic shader indexing when supported.
    g->features.robustBufferAccess = ask.features.robustBufferAccess;
    g->synchronization2 = ask.f13.synchronization2 == VK_TRUE;
    g->astc_hdr = ask.f13.textureCompressionASTC_HDR == VK_TRUE;
    // shaderFloat16 is core in Vulkan 1.2; storage16BitAccess is a separate feature and is not
    // needed.
    g->shader_float16 = ask.f12.shaderFloat16
                        && renderer::render_opt::enabled(renderer::render_opt::Opt::ShaderFloat16);
    // The vendor FSR half path also uses native 16-bit integer indexing. No 16-bit storage is
    // enabled.
    ask.features.shaderInt16 = g->shader_float16 && ask.int16;
    g->features.shaderInt16 = ask.features.shaderInt16;
    // Arm ASR's prebuilt shaders also use subgroup operations on their 16-bit values.
    g->subgroup_extended_types = g->shader_float16 && ask.f12.shaderSubgroupExtendedTypes;
    g->viewport_index_supported = ask.features.multiViewport && ask.f12.shaderOutputViewportIndex;
    // Vulkan 1.3 made extended dynamic state core, with no feature to ask for (documented: the
    // Vulkan 1.3 promotion of VK_EXT_extended_dynamic_state); below 1.3 it stays off.
    g->extended_dynamic_state = g->vulkan_version >= VK_API_VERSION_1_3;
    g->bindless_supported = ask.f11.shaderDrawParameters
                            && ask.f12.shaderSampledImageArrayNonUniformIndexing
                            && ask.f12.descriptorBindingSampledImageUpdateAfterBind
                            && ask.f12.descriptorBindingPartiallyBound;
}

// Asks for the newer features the renderer uses where `g` found them: through f11, f12 and f13 on
// a 1.2 or 1.3 device, else through their own structures and extensions (dynamic rendering among
// them, and synchronization2 on 1.2).
void ask_versioned_features(DeviceAsk& ask) {
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    const VkBool32 bindless = g->bindless_supported ? VK_TRUE : VK_FALSE;

    f11.shaderDrawParameters = bindless;
    f12.shaderFloat16 = g->shader_float16 ? VK_TRUE : VK_FALSE;
    f12.shaderSubgroupExtendedTypes = g->subgroup_extended_types ? VK_TRUE : VK_FALSE;
    f12.shaderOutputViewportIndex = g->viewport_index_supported ? VK_TRUE : VK_FALSE;
    // Bindless material textures need these four features, which the check above found.
    f12.shaderSampledImageArrayNonUniformIndexing = bindless;
    f12.descriptorBindingSampledImageUpdateAfterBind = bindless;
    f12.descriptorBindingPartiallyBound = bindless;
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = g->synchronization2 ? VK_TRUE : VK_FALSE;
    f13.textureCompressionASTC_HDR = g->astc_hdr ? VK_TRUE : VK_FALSE;
    ask.f11 = f11;
    ask.f12 = f12;
    ask.f13 = f13;

    // 1.3: the three structures of the versions.
    if (g->vulkan_version >= VK_API_VERSION_1_3) {
        ask.link(&ask.f13);
        ask.link(&ask.f12);
        ask.link(&ask.f11);
        return;
    }

    OwnFeatures& own = ask.own;

    own = {};

    // Dynamic rendering, or what a render pass object needs to resolve depth.
    if (g->dynamic_rendering) {
        own.rendering.dynamicRendering = VK_TRUE;
        ask.link(&own.rendering);
        ask.extensions.insert(
            ask.extensions.end(),
            kDynamicRenderingExtensions.begin(),
            kDynamicRenderingExtensions.end()
        );
    } else if (g->depth_resolve && g->vulkan_version < VK_API_VERSION_1_2) {
        ask.extensions.push_back(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
        ask.extensions.push_back(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);
    }

    // Synchronization2 is an extension before 1.3.
    if (g->synchronization2) {
        own.synchronization2.synchronization2 = VK_TRUE;
        ask.link(&own.synchronization2);
        ask.extensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
    }

    // 1.2: the structures of 1.1 and 1.2.
    if (g->vulkan_version >= VK_API_VERSION_1_2) {
        ask.link(&ask.f12);
        ask.link(&ask.f11);
        return;
    }

    // 1.1: each feature in its own structure, with its extension.
    own.draw_parameters.shaderDrawParameters = bindless;
    ask.link(&own.draw_parameters);

    // Bindless textures: descriptor indexing.
    if (g->bindless_supported) {
        own.indexing.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        own.indexing.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        own.indexing.descriptorBindingPartiallyBound = VK_TRUE;
        ask.link(&own.indexing);
        ask.extensions.push_back(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
    }

    // Half-precision arithmetic.
    if (g->shader_float16) {
        own.float16.shaderFloat16 = VK_TRUE;
        ask.link(&own.float16);
        ask.extensions.push_back(VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME);
    }

    // Subgroup operations on 16-bit values.
    if (g->subgroup_extended_types) {
        own.subgroup_types.shaderSubgroupExtendedTypes = VK_TRUE;
        ask.link(&own.subgroup_types);
        ask.extensions.push_back(VK_KHR_SHADER_SUBGROUP_EXTENDED_TYPES_EXTENSION_NAME);
    }
}

// Device fault reports say what went wrong after a lost device, where the driver can give them:
// asks for the extension and its feature, linked into the chain, when the feature is there too.
void ask_device_fault(DeviceAsk& ask) {
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

    query.pNext = &ask.fault;
    vkGetPhysicalDeviceFeatures2(g->physical, &query);

    // The extension alone is not enough; the feature must be there too. Vendor dumps are left
    // off.
    if (ask.fault.deviceFault) {
        ask.extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        ask.fault.deviceFaultVendorBinary = VK_FALSE;
        ask.link(&ask.fault);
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
    // exclusive full screen; the swapchain says it must not (vk_present.cpp).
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
// asks for both extensions and the feature, linked into the chain. Desktop drivers only for now:
// the phones' drivers carry the extension unevenly.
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
        ask.link(&ask.library);
        g->libraries.enabled = true;
    }
#endif
    log::info("vulkan: pipelines linked from parts at a draw: {}", yes_no(g->libraries.enabled));
}

// Shader statistics need the executable properties feature turned on too, linked into the chain.
void ask_pipeline_executables(DeviceAsk& ask) {
    // Only when statistics were asked for and the device can give them.
    if (g->pipeline_stats) {
        ask.executables.pipelineExecutableInfo = VK_TRUE;
        ask.link(&ask.executables);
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

// Below Vulkan 1.3 the commands of dynamic rendering and synchronization2 come from their
// extensions, or from the render pass objects that stand in for the first (render_passes.h): the
// core names the renderer calls are pointed at those.
void use_extension_commands() {
    // 1.3 has them all in its core.
    if (g->vulkan_version >= VK_API_VERSION_1_3) {
        return;
    }

    vkCmdBeginRendering = g->dynamic_rendering ? vkCmdBeginRenderingKHR : begin_render_pass;
    vkCmdEndRendering = g->dynamic_rendering ? vkCmdEndRenderingKHR : end_render_pass;

    // Making a pass that resolves depth is an extension's command on 1.1.
    if (g->vulkan_version < VK_API_VERSION_1_2) {
        vkCreateRenderPass2 = vkCreateRenderPass2KHR;
    }

    // Synchronization2's barrier, where its extension is on.
    if (g->synchronization2) {
        vkCmdPipelineBarrier2 = vkCmdPipelineBarrier2KHR;
    }
}

// Makes the memory allocator every image and buffer is made through. False when it cannot be
// made.
bool make_allocator() {
    VmaAllocatorCreateInfo alloc{};

    alloc.vulkanApiVersion = g->vulkan_version;
    alloc.physicalDevice = g->physical;
    alloc.device = g->device;
    alloc.instance = g->instance;
    VmaVulkanFunctions functions{};

    vmaImportVulkanFunctionsFromVolk(&alloc, &functions);
    alloc.pVulkanFunctions = &functions;

    return check(vmaCreateAllocator(&alloc, &g->allocator), "the memory allocator");
}

// Logs whether the GPU has memory of its own and what each heap holds: its size, and how much of
// it the system leaves this program where the driver says (VK_EXT_memory_budget).
void log_device_memory() {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT
    };
    VkPhysicalDeviceMemoryProperties2 memory{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};

    memory.pNext = &budget;
    vkGetPhysicalDeviceMemoryProperties2(g->physical, &memory);

    const auto& heaps = memory.memoryProperties;
    std::string text;

    // One entry a heap, in MiB (20 bits); a budget of 0 is a driver that does not say.
    for (std::uint32_t i = 0; i < heaps.memoryHeapCount; ++i) {
        const bool local = (heaps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;

        text += std::format(
            "; {} heap {} MiB, budget {} MiB",
            local ? "device" : "host",
            heaps.memoryHeaps[i].size >> 20,
            budget.heapBudget[i] >> 20
        );
    }

    const bool discrete = g->properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;

    log::info("vulkan: discrete GPU {}{}", yes_no(discrete), text);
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
        ask.extensions, ask.present_id, ask.present_wait, ask.latest_ready, ask.head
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
    use_extension_commands();
    vkGetDeviceQueue(g->device, g->family, 0, &g->queue);

    // All images and buffers are made through the allocator.
    if (!make_allocator()) {
        error = "no memory allocator";
        return false;
    }

    log_device_memory();
    setup_gpu_breadcrumbs();
    choose_depth_formats();

    return make_pipeline_cache();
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

    // The driver's own properties: core in 1.2, an extension before.
    if (g->vulkan_version >= VK_API_VERSION_1_2
        || offers_extension(
            device_extensions(g->physical), VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME
        )) {
        p2.pNext = &driver;
    }

    vkGetPhysicalDeviceProperties2(g->physical, &p2);
    g->driver_version =
        driver.driverInfo[0] != '\0'
            ? std::format(
                  "{} {}", std::string_view(driver.driverName), std::string_view(driver.driverInfo)
              )
            : std::string(driver.driverName);
    g->software = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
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

// Releases the objects the game left: textures, renderbuffers, buffers, then programs, running
// the work each frame put off before and after.
void release_gl_objects() {
    // Run the work each frame put off until its slot came round again.
    for (Frame& f : g->frames) {
        // Window teardown can run after the statistics singleton's destructor. Drain
        // measurements only at live frame-slot reuse, never call stats from static shutdown.
        run_deferred(f);
    }

    // The objects the game left: textures, renderbuffers, buffers, then programs.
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
        destroy_render_passes();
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

}  // namespace openrac::vk::detail
