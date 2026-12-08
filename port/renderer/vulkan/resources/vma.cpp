// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Vulkan Memory Allocator's implementation, once, for the Vulkan backend (vkgl_internal.h); its
// Vulkan calls through volk.

#include <volk.h>

// NOLINTNEXTLINE(readability-identifier-naming): VMA's own switch
#define VMA_STATIC_VULKAN_FUNCTIONS 0
// NOLINTNEXTLINE(readability-identifier-naming): VMA's own switch
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
// NOLINTNEXTLINE(readability-identifier-naming): VMA's own switch
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
