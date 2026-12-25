// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Vulkan instance: its layers, its extensions and the messages of the validation layer.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <vector>
#include <volk.h>

#include <SDL3/SDL_vulkan.h>

#include "common/breadcrumbs.h"
#include "common/crash.h"
#include "common/env.h"
#include "common/log.h"
#include "polaris/backends/vulkan/context/vk_device_internal.h"
#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk::detail {

std::string version_text(std::uint32_t v) {
    return std::format(
        "{}.{}.{}", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v)
    );
}

namespace {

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

}  // namespace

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

        // What VK_EXT_full_screen_exclusive needs (vk_device below, vk_present).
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

}  // namespace openrac::vk::detail
