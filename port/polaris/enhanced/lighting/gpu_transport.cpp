// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Vulkan ray-query transport: scene tables, one BLAS/TLAS, and chunked probe dispatches.

#include "polaris/enhanced/lighting/gpu_transport.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <vector>
#include <volk.h>

#include "common/log.h"
#include "polaris/backends/vulkan/commands/graph_queue.h"
#include "polaris/backends/vulkan/commands/native_command_encoder.h"
#include "polaris/backends/vulkan/graph/graph_buffer_execution.h"
#include "polaris/core/graph/command_buffer.h"
#include "polaris/core/graph/recording_scope.h"
#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/gpu_probe_trace_source.h"

#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

namespace openrac::lighting::bake_detail {
namespace {
namespace graph = renderer::graph;
constexpr std::uint32_t kBindings = 20;
constexpr std::uint32_t kMaxPairs = 64;  // placement direction pairs per query
constexpr std::uint32_t kLocalSize = 32;
constexpr std::uint32_t kChunk = 1024;  // probes per dispatch: bounded memory and GPU time

// Shared submission ownership also cleans up partially constructed allocations.
struct BufferAllocation {
    VkDevice device;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;

    explicit BufferAllocation(VkDevice owner) : device(owner) {}

    BufferAllocation(const BufferAllocation&) = delete;
    BufferAllocation& operator=(const BufferAllocation&) = delete;

    ~BufferAllocation() {
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
    }
};

void check(VkResult result, const char* what) {
    // A failed Vulkan call is an error.
    if (result != VK_SUCCESS) {
        throw std::runtime_error(
            std::string("GPU bake: ") + what + " failed (" + std::to_string(int(result)) + ")"
        );
    }
}

// ---- Shader tables (std430, mirrored in gpu_probe_trace.comp) ----
using Vec4 = std::array<float, 4>;
using UVec4 = std::array<std::uint32_t, 4>;
using IVec4 = std::array<std::int32_t, 4>;

Vec4 v4(Float3 v, float w = 0) {
    return {v[0], v[1], v[2], w};
}

float bits(std::int32_t value) {
    float f = 0;

    std::memcpy(&f, &value, sizeof f);
    return f;
}

struct Material {
    Vec4 diffuse, uv01, uv2;
    std::array<Vec4, 3> multiplier;
    IVec4 extra;
};

struct Terrain {
    std::array<Vec4, 3> colour;
};

struct Emission {
    Vec4 emission;
    std::array<Vec4, 3> colour;
    IVec4 flags;
    Vec4 scale;
};

struct Emitter {
    Vec4 normal_area;
    UVec4 kind_source;
    Vec4 weights;
};

struct AreaLight {
    Vec4 position, axis_u, axis_v, radiance;
};

struct Rectangle {
    Vec4 position, normal, dual_u, dual_v, radiance, area_pdf;
};

struct PointLight {
    Vec4 position, intensity;
};

struct Sun {
    Vec4 to_sun, irradiance;
};

struct Params {
    Vec4 environment, primary_colour, sunlight_scale, albedo;
    UVec4 counts, more;
    Vec4 emission_weight;
    UVec4 groups;
};

struct Push {
    std::uint32_t first, count;
    float max_distance;
    std::uint32_t pair_count;
    float cap;
    std::uint32_t pad[3];
};

static_assert(sizeof(Material) == 112 && sizeof(Emission) == 96 && sizeof(Emitter) == 48);
static_assert(sizeof(Rectangle) == 96 && sizeof(Params) == 128);

// The CPU's per-source gain, the last containing region winning (bake_emitters.cpp).
float emission_scale(const BakeTriangle& triangle, const BakeSettings& settings) {
    float scale = settings.surface_emission_scale;

    // The last region that holds the whole triangle sets the scale.
    for (const auto& region : settings.surface_emission_regions) {
        bool inside = true;

        // Each corner.
        for (const auto& p : triangle.vertices) {
            // Per axis.
            for (unsigned axis = 0; axis < 3; ++axis) {
                inside =
                    inside && p[axis] >= region.minimum[axis] && p[axis] <= region.maximum[axis];
            }
        }

        // Use the region's scale.
        if (inside) {
            scale = region.scale;
        }
    }

    return scale;
}

// The placement kernel is the same source with OPENRAC_PLACEMENT defined.
std::vector<std::uint32_t> compile(bool placement, std::string& error) {
    static std::once_flag once;

    std::call_once(once, [] { glslang::InitializeProcess(); });
    glslang::TShader shader(EShLangCompute);
    const char* text = kGpuProbeTraceSource;

    shader.setStrings(&text, 1);
    shader.setPreamble(placement ? "#define OPENRAC_PLACEMENT 1\n" : "");
    shader.setEnvInput(glslang::EShSourceGlsl, EShLangCompute, glslang::EShClientVulkan, 460);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_4);
    const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);

    // A failed parse is an error.
    if (!shader.parse(GetDefaultResources(), 460, ECoreProfile, false, false, messages)) {
        error = shader.getInfoLog();
        return {};
    }

    glslang::TProgram program;

    program.addShader(&shader);

    // A failed link is an error.
    if (!program.link(messages)) {
        error = program.getInfoLog();
        return {};
    }

    std::vector<std::uint32_t> code;
    glslang::SpvOptions options;

    options.disableOptimizer = false;
    glslang::GlslangToSpv(*program.getIntermediate(EShLangCompute), code, &options);

    return code;
}

// Returns how much a device of `type` is preferred: discrete, integrated, other, then CPU.
int device_score(VkPhysicalDeviceType type) {
    // By device type.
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
            break;
    }

    return 2;
}

// Returns the kind of emitter `triangle` (0 a triangle, 1 a point, 2 a rectangle) and its index
// among its kind; points start at `points_start` and rectangles at `rectangles_start`.
std::array<std::uint32_t, 2> emitter_source(
    std::size_t triangle, std::size_t points_start, std::size_t rectangles_start
) {
    // Rectangles come last.
    if (triangle >= rectangles_start) {
        return {2, static_cast<std::uint32_t>(triangle - rectangles_start)};
    }

    // Then points.
    if (triangle >= points_start) {
        return {1, static_cast<std::uint32_t>(triangle - points_start)};
    }

    return {0, static_cast<std::uint32_t>(triangle)};
}
}  // namespace

struct GpuTransport::Impl {
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        void* mapped = nullptr;
        VkDeviceAddress address = 0;
        VkBufferUsageFlags usage = 0;
        std::shared_ptr<void> lifetime;
    };

    const Scene& scene;
    const BakeSettings& settings;
    std::string name;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VkPhysicalDeviceMemoryProperties memory{};
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE, placement = VK_NULL_HANDLE;
    std::mutex mutex;  // one query on the device at a time; volumes may bake concurrently
    double trace_seconds = 0, place_seconds = 0;  // device time waited for, guarded by mutex
    std::uint64_t traced_probes = 0, placed = 0;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
    std::vector<Buffer> owned;  // every buffer, released with the device
    renderer::graph::SubmissionLifetime submission_lifetime;
    std::array<Buffer, kBindings> bound{};
    std::uint32_t emitter_count = 0;

    Impl(const Scene& s, const BakeSettings& b) : scene(s), settings(b) {}

    // Owns Vulkan handles, so it is neither copied nor moved.
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() {
        // Wait for the device.
        if (device) {
            vkDeviceWaitIdle(device);

            // Destroy the bottom structure.
            if (blas) {
                vkDestroyAccelerationStructureKHR(device, blas, nullptr);
            }

            // Destroy the top structure.
            if (tlas) {
                vkDestroyAccelerationStructureKHR(device, tlas, nullptr);
            }

            const auto completed = submission_lifetime.complete(true);

            (void)completed;
            bound = {};
            owned.clear();
            vkDestroyDescriptorPool(device, descriptors, nullptr);
            vkDestroyPipeline(device, pipeline, nullptr);
            vkDestroyPipeline(device, placement, nullptr);
            vkDestroyPipelineLayout(device, layout, nullptr);
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
            vkDestroyFence(device, fence, nullptr);
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }

        // Destroy the instance.
        if (instance) {
            vkDestroyInstance(instance, nullptr);
        }
    }

    // ---- Device ----
    // Creates the Vulkan 1.2 instance; returns false, with `reason`, without one.
    bool create_instance(std::string& reason) {
        // A missing loader means no GPU bake.
        if (volkInitialize() != VK_SUCCESS) {
            reason = "no Vulkan loader";
            return false;
        }

        VkApplicationInfo app{};

        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "openrac-probe-bake";
        app.apiVersion = VK_API_VERSION_1_2;
        VkInstanceCreateInfo info{};

        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.pApplicationInfo = &app;

        // A Vulkan 1.2 instance is needed.
        if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS) {
            reason = "no Vulkan 1.2 instance";
            return false;
        }

        volkLoadInstanceOnly(instance);

        return true;
    }

    // True when `candidate` has Vulkan 1.2, ray queries and acceleration structures.
    static bool supports_ray_queries(
        VkPhysicalDevice candidate, const VkPhysicalDeviceProperties& properties
    ) {
        std::uint32_t extension_count = 0;

        vkEnumerateDeviceExtensionProperties(candidate, nullptr, &extension_count, nullptr);
        std::vector<VkExtensionProperties> extensions(extension_count);

        vkEnumerateDeviceExtensionProperties(
            candidate, nullptr, &extension_count, extensions.data()
        );
        auto has = [&](const char* wanted) {
            return std::any_of(extensions.begin(), extensions.end(), [&](const auto& e) {
                return std::strcmp(e.extensionName, wanted) == 0;
            });
        };

        // Devices need Vulkan 1.2, ray queries and acceleration structures.
        return properties.apiVersion >= VK_API_VERSION_1_2 && has(VK_KHR_RAY_QUERY_EXTENSION_NAME)
               && has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME)
               && has(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    }

    // Picks the best device with ray queries, if any.
    void pick_device() {
        std::uint32_t count = 0;

        vkEnumeratePhysicalDevices(instance, &count, nullptr);
        std::vector<VkPhysicalDevice> devices(count);

        vkEnumeratePhysicalDevices(instance, &count, devices.data());
        int best = -1;

        // Score each device.
        for (auto candidate : devices) {
            VkPhysicalDeviceProperties properties;

            vkGetPhysicalDeviceProperties(candidate, &properties);

            // Devices need Vulkan 1.2, ray queries and acceleration structures.
            if (!supports_ray_queries(candidate, properties)) {
                continue;
            }

            const int score = device_score(properties.deviceType);

            // Keep the best.
            if (score > best) {
                best = score;
                physical = candidate;
                name = properties.deviceName;
            }
        }
    }

    // Finds the first queue family with compute; returns false without one.
    bool find_compute_queue() {
        std::uint32_t family_count = 0;

        vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);

        vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families.data());
        family = family_count;

        // Find a compute queue.
        for (std::uint32_t i = 0; i < family_count; ++i) {
            // The first family with compute.
            if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                family = i;
                break;
            }
        }

        return family != family_count;
    }

    // Creates the ray-query device and its queue; returns false, with `reason`, on failure.
    bool create_device(std::string& reason) {
        VkPhysicalDeviceRayQueryFeaturesKHR ray_query{};

        ray_query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        ray_query.rayQuery = VK_TRUE;
        VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration{};

        acceleration.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        acceleration.accelerationStructure = VK_TRUE;
        acceleration.pNext = &ray_query;
        VkPhysicalDeviceVulkan12Features vulkan12{};

        vulkan12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        vulkan12.bufferDeviceAddress = VK_TRUE;
        vulkan12.pNext = &acceleration;
        const float priority = 1;
        VkDeviceQueueCreateInfo queue_info{};

        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        const char* const extensions[] = {
            VK_KHR_RAY_QUERY_EXTENSION_NAME,
            VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
        };
        VkDeviceCreateInfo device_info{};

        device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        device_info.pNext = &vulkan12;
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue_info;
        device_info.enabledExtensionCount = 3;
        device_info.ppEnabledExtensionNames = extensions;

        // A failed device is no GPU bake.
        if (vkCreateDevice(physical, &device_info, nullptr, &device) != VK_SUCCESS) {
            reason = "could not create the ray-query device";
            return false;
        }

        volkLoadDevice(device);
        vkGetDeviceQueue(device, family, 0, &queue);
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);

        return true;
    }

    // Creates the command pool, command buffer and fence.
    void create_commands() {
        VkCommandPoolCreateInfo pool_info{};

        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = family;
        check(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "command pool");
        VkCommandBufferAllocateInfo allocate{};

        allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate.commandPool = pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device, &allocate, &commands), "command buffer");
        VkFenceCreateInfo fence_info{};

        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        check(vkCreateFence(device, &fence_info, nullptr, &fence), "fence");
    }

    bool open(std::string& reason) {
        // A missing loader or instance means no GPU bake.
        if (!create_instance(reason)) {
            return false;
        }

        pick_device();

        // No usable device means no GPU bake.
        if (!physical) {
            reason = "no Vulkan device with ray queries";
            return false;
        }

        // No compute queue means no GPU bake.
        if (!find_compute_queue()) {
            reason = "no compute queue";
            return false;
        }

        // A failed device is no GPU bake.
        if (!create_device(reason)) {
            return false;
        }

        create_commands();

        return true;
    }

    [[nodiscard]] std::uint32_t memory_type(
        std::uint32_t allowed, VkMemoryPropertyFlags wanted
    ) const {
        // Find a memory type with the wanted flags.
        for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
            // The first allowed match.
            if ((allowed & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
                return i;
            }
        }

        throw std::runtime_error("GPU bake: no suitable memory type");
    }

    // Host-visible buffers keep upload and readback to a memcpy; the bake reads each value once.
    Buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host = true) {
        Buffer b;
        auto allocation = std::make_shared<BufferAllocation>(device);

        b.size = std::max<VkDeviceSize>(size, 16);
        b.usage = usage;
        VkBufferCreateInfo info{};

        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = b.size;
        info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        check(vkCreateBuffer(device, &info, nullptr, &allocation->buffer), "buffer");
        b.buffer = allocation->buffer;
        VkMemoryRequirements requirements;

        vkGetBufferMemoryRequirements(device, b.buffer, &requirements);
        VkMemoryAllocateFlagsInfo flags{};

        flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo allocate{};

        allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate.pNext = &flags;
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = memory_type(
            requirements.memoryTypeBits,
            host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                 : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        );
        check(vkAllocateMemory(device, &allocate, nullptr, &allocation->memory), "memory");
        b.memory = allocation->memory;
        check(vkBindBufferMemory(device, b.buffer, b.memory, 0), "bind memory");

        // Host buffers are mapped.
        if (host) {
            check(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "map");
        }

        VkBufferDeviceAddressInfo address{};

        address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        address.buffer = b.buffer;
        b.address = vkGetBufferDeviceAddress(device, &address);
        b.lifetime = std::move(allocation);
        owned.push_back(b);

        return b;
    }

    template <class T>
    Buffer upload(const std::vector<T>& data, VkBufferUsageFlags usage) {
        auto b = make_buffer(data.size() * sizeof(T), usage);

        // Copy the data in.
        if (!data.empty()) {
            std::memcpy(b.mapped, data.data(), data.size() * sizeof(T));
        }

        return b;
    }

    static graph::BufferHandle graph_buffer(
        graph::Graph& builder,
        const Buffer& buffer,
        bool defined,
        graph::State initial,
        graph::BufferKind kind = graph::BufferKind::Data
    ) {
        // Acceleration structure buffers are their own kind.
        if (buffer.usage & VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR) {
            kind = graph::BufferKind::AccelerationStructure;
        }

        const auto handle = builder.import_buffer(
            "baker buffer",
            {{std::bit_cast<std::uint64_t>(buffer.buffer), 1}, buffer.size, initial, defined, kind}
        );

        // A failed import is an error.
        if (!handle) {
            throw std::runtime_error(handle.error().message);
        }

        return *handle;
    }

    static graph::Plan compile_graph(const graph::Graph& builder) {
        const auto plan = builder.compile(graph::DeclarationRetention::Retain);

        // A failed plan is an error.
        if (!plan) {
            throw std::runtime_error(plan.error().message);
        }

        return *plan;
    }

    void submit(const std::function<void(VkCommandBuffer)>& record) {
        check(vkResetCommandBuffer(commands, 0), "reset commands");
        VkCommandBufferBeginInfo begin{};

        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(commands, &begin), "begin commands");

        // Keep each buffer alive until the work ends.
        for (const auto& buffer : owned) {
            submission_lifetime.retain(buffer.lifetime);
        }

        record(commands);
        check(vkEndCommandBuffer(commands), "end commands");
        renderer::graph::SubmissionGraph scheduler;

        scheduler.add_stream({"probe bake", std::bit_cast<std::uint64_t>(commands)});
        const auto schedule = scheduler.compile();

        // A failed schedule is an error.
        if (!schedule) {
            throw std::runtime_error(schedule.error().message);
        }

        check(vkResetFences(device, 1, &fence), "reset fence");
        check(vk::submit_graph_queue(queue, *schedule, fence), "submit");
        submission_lifetime.submitted();
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "wait");
        const auto completed = submission_lifetime.complete(true);

        // A failed submission is an error.
        if (!completed) {
            throw std::runtime_error(completed.error().message);
        }
    }

    // ---- Acceleration ----
    // Returns a pass of `builder` that reads the build inputs and writes `storage` and `scratch`.
    graph::Pass acceleration_pass(
        graph::Graph& builder, const Buffer& storage, const Buffer& scratch
    ) {
        graph::Pass pass{"build acceleration structure"};

        pass.execution = graph::Stage::AccelerationBuild;

        // Each build input.
        for (const auto& input : owned) {
            // Only read inputs that are not the output.
            if (input.buffer == storage.buffer || input.buffer == scratch.buffer
                || !(
                    input.usage
                    & (VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
                       | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR)
                )) {
                continue;
            }

            const auto stage = input.mapped ? graph::Stage::Host : graph::Stage::AccelerationBuild;

            const auto handle = graph_buffer(
                builder, input, true, {stage, graph::Access::Write, graph::Layout::Buffer}
            );
            pass.buffers.push_back(
                {handle,
                 {0, input.size},
                 {graph::Stage::AccelerationBuild, graph::Access::Read, graph::Layout::Buffer}}
            );
        }

        // The output and scratch buffers.
        for (const auto& output : {storage, scratch}) {
            const auto handle = graph_buffer(
                builder,
                output,
                false,
                {graph::Stage::None, graph::Access::None, graph::Layout::Buffer},
                output.buffer == scratch.buffer ? graph::BufferKind::AccelerationScratch
                                                : graph::BufferKind::AccelerationStructure
            );
            pass.buffers.push_back(
                {handle,
                 {0, output.size},
                 {graph::Stage::AccelerationBuild, graph::Access::Write, graph::Layout::Buffer}}
            );
        }

        return pass;
    }

    // Returns one build range per geometry of `primitives` each.
    static std::vector<VkAccelerationStructureBuildRangeInfoKHR> build_ranges(
        const std::vector<std::uint32_t>& primitives
    ) {
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;

        ranges.reserve(primitives.size());

        // One range per geometry.
        for (auto count : primitives) {
            ranges.push_back({count, 0, 0, 0});
        }

        return ranges;
    }

    // Builds an acceleration structure of `type` over `geometries` of `primitives` each.
    VkAccelerationStructureKHR build(
        VkAccelerationStructureTypeKHR type,
        std::vector<VkAccelerationStructureGeometryKHR>& geometries,
        const std::vector<std::uint32_t>& primitives
    ) {
        VkAccelerationStructureBuildGeometryInfoKHR info{};

        info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        info.type = type;
        info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.geometryCount = static_cast<std::uint32_t>(geometries.size());
        info.pGeometries = geometries.data();
        VkAccelerationStructureBuildSizesInfoKHR sizes{};

        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        vkGetAccelerationStructureBuildSizesKHR(
            device,
            VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
            &info,
            primitives.data(),
            &sizes
        );
        const auto storage = make_buffer(
            sizes.accelerationStructureSize,
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
            false
        );
        const auto scratch =
            make_buffer(sizes.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
        VkAccelerationStructureCreateInfoKHR create{};

        create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create.buffer = storage.buffer;
        create.size = sizes.accelerationStructureSize;
        create.type = type;
        VkAccelerationStructureKHR acceleration = VK_NULL_HANDLE;

        check(
            vkCreateAccelerationStructureKHR(device, &create, nullptr, &acceleration),
            "acceleration structure"
        );
        info.dstAccelerationStructure = acceleration;
        info.scratchData.deviceAddress = (scratch.address + 255) & ~VkDeviceAddress{255};
        const auto ranges = build_ranges(primitives);
        const auto* range = ranges.data();
        graph::Graph builder;

        builder.add_pass(acceleration_pass(builder, storage, scratch));
        const auto plan = compile_graph(builder);

        submit([&](VkCommandBuffer c) {
            vk::record_buffer_graph(c, plan, [&](unsigned) {
                vk::NativeCommandEncoder{c}.build_acceleration_structures(1, &info, &range);
            });
        });

        return acceleration;
    }

    // Adds triangle group `group` of the scene, if not empty, to `geometries` and `primitives`.
    void add_triangle_group(
        unsigned group,
        std::vector<VkAccelerationStructureGeometryKHR>& geometries,
        std::vector<std::uint32_t>& primitives
    ) {
        const auto& ids = scene.triangle_ids[group];

        // Empty groups are skipped.
        if (ids.empty()) {
            return;
        }

        std::vector<float> vertices;

        vertices.reserve(ids.size() * 9);

        // Copy the vertices.
        for (auto id : ids) {
            // Each corner.
            for (const auto& p : scene.input.triangles[id].vertices) {
                vertices.insert(vertices.end(), p.begin(), p.end());
            }
        }

        const auto buffer =
            upload(vertices, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
        VkAccelerationStructureGeometryKHR geometry{};

        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = group == 0 ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
        auto& triangles = geometry.geometry.triangles;

        triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexData.deviceAddress = buffer.address;
        triangles.vertexStride = 12;
        triangles.maxVertex = static_cast<std::uint32_t>(ids.size() * 3 - 1);
        triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
        geometries.push_back(geometry);
        primitives.push_back(static_cast<std::uint32_t>(ids.size()));
    }

    // Builds the top level over one instance of the bottom level.
    void build_top_level() {
        VkAccelerationStructureDeviceAddressInfoKHR address{};

        address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        address.accelerationStructure = blas;
        VkAccelerationStructureInstanceKHR instance_data{};

        instance_data.transform.matrix[0][0] = 1;
        instance_data.transform.matrix[1][1] = 1;
        instance_data.transform.matrix[2][2] = 1;
        instance_data.mask = 0xFF;
        instance_data.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        instance_data.accelerationStructureReference =
            vkGetAccelerationStructureDeviceAddressKHR(device, &address);
        const auto instances = upload(
            std::vector<VkAccelerationStructureInstanceKHR>{instance_data},
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
        );
        VkAccelerationStructureGeometryKHR top{};

        top.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        top.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        top.geometry.instances.sType =
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        top.geometry.instances.data.deviceAddress = instances.address;
        std::vector<VkAccelerationStructureGeometryKHR> tops{top};

        tlas = build(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, tops, {1});
    }

    void build_acceleration() {
        std::vector<VkAccelerationStructureGeometryKHR> geometries;
        std::vector<std::uint32_t> primitives;

        // Build each triangle group.
        for (unsigned group = 0; group < 2; ++group) {
            add_triangle_group(group, geometries, primitives);
        }

        // A scene with no triangles cannot be traced.
        if (geometries.empty()) {
            throw std::runtime_error("GPU bake: the scene has no traceable triangles");
        }

        blas = build(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, geometries, primitives);
        build_top_level();
    }

    // ---- Scene tables ----
    // The scene tables the kernels read.
    struct Tables {
        std::vector<float> positions;        // Triangle corners.
        std::vector<Material> materials;     // Each triangle's material.
        std::vector<Terrain> terrains;       // Terrain prelighting records.
        std::vector<Emission> emissions;     // Emissive triangle records.
        std::vector<std::uint32_t> sources;  // Triangle of each traced primitive.
        std::vector<Emitter> emitters;       // Light sampling table.
        std::vector<AreaLight> areas;        // Area emitters.
        std::vector<Rectangle> rectangles;   // Rectangle emitters.
        std::vector<PointLight> points;      // Point emitters.
        std::vector<Sun> suns;               // Suns.
        std::vector<UVec4> textures;         // Each texture's texel offset and size.
        std::vector<std::uint32_t> texels;   // Every texture's texels.
        std::vector<Vec4> sky;               // Sky radiance.
        std::vector<Vec4> primary;           // Primary ray spiral.
    };

    // Returns the material of triangle `t`, emitter `emitter`, adding its terrain and emission
    // records to `tables`.
    Material pack_material(const BakeTriangle& t, std::int32_t emitter, Tables& tables) const {
        auto& terrains = tables.terrains;
        auto& emissions = tables.emissions;

        Material m{};

        m.diffuse = v4(t.diffuse, t.diffuse_scale);
        m.uv01 = {t.uv[0][0], t.uv[0][1], t.uv[1][0], t.uv[1][1]};
        m.uv2 = {t.uv[2][0], t.uv[2][1], bits(t.texture), t.alpha_cutoff};

        // Its multipliers.
        for (unsigned k = 0; k < 3; ++k) {
            m.multiplier[k] = t.multipliers[k];
        }

        m.extra = {-1, -1, emitter, 0};

        // Terrain prelighting adds a terrain record.
        if (t.terrain_prelighting) {
            m.extra[0] = static_cast<std::int32_t>(terrains.size());
            terrains.push_back(
                {{v4(t.authored_colours[0]), v4(t.authored_colours[1]), v4(t.authored_colours[2])}}
            );
        }

        // Emitting triangles add their emitter.
        if (t.emission != Float3{}) {
            const auto index = emitter;

            const auto average =
                index < 0 ? std::optional<Float3>{}
                          : scene.emitters[static_cast<std::size_t>(index)].average_emission;
            m.extra[1] = static_cast<std::int32_t>(emissions.size());
            emissions.push_back(
                {v4(average.value_or(t.emission), t.emission_contrast),
                 {v4(t.emission_colours[0]), v4(t.emission_colours[1]), v4(t.emission_colours[2])},
                 {t.emission_texture,
                  t.emission_vertex_colour ? 1 : 0,
                  (average || t.mesh_emission) ? 1 : 0,
                  t.emission_uses_cutout ? 1 : 0},
                 {emission_scale(t, settings), 0, 0, 0}}
            );
        }

        return m;
    }

    // Packs each triangle's corners and material.
    void pack_triangles(Tables& tables) const {
        const auto& input = scene.input;
        const auto triangle_count = input.triangles.size();
        auto& positions = tables.positions;
        auto& materials = tables.materials;

        positions.reserve(triangle_count * 9);
        materials.reserve(triangle_count);
        std::vector<std::int32_t> emitter_of(triangle_count, -1);

        // Map each emitting triangle to its emitter.
        for (std::size_t i = 0; i < scene.emitters.size(); ++i) {
            // Only triangles in range.
            if (scene.emitters[i].triangle < triangle_count) {
                emitter_of[scene.emitters[i].triangle] = static_cast<std::int32_t>(i);
            }
        }

        // Pack each triangle.
        for (std::size_t i = 0; i < triangle_count; ++i) {
            const auto& t = input.triangles[i];

            // Its corners.
            for (const auto& p : t.vertices) {
                positions.insert(positions.end(), p.begin(), p.end());
            }

            materials.push_back(pack_material(t, emitter_of[i], tables));
        }
    }

    // Packs the light sampling table.
    [[nodiscard]] std::vector<Emitter> pack_emitters() const {
        const auto& input = scene.input;
        const auto triangle_count = input.triangles.size();

        std::vector<Emitter> emitters;
        const auto points_start = triangle_count;
        const auto rectangles_start = triangle_count + input.point_emitters.size();

        // Pack each emitter.
        for (std::size_t i = 0; i < scene.emitters.size(); ++i) {
            const auto& e = scene.emitters[i];
            const double previous = i == 0 ? 0 : scene.emitters[i - 1].cumulative;
            const double probability = (e.cumulative - previous) / scene.emission_weight;

            const auto [kind, source] = emitter_source(e.triangle, points_start, rectangles_start);
            emitters.push_back(
                {v4(e.normal, e.area),
                 {kind, source, 0, 0},
                 {static_cast<float>(e.cumulative),
                  static_cast<float>(probability),
                  e.area > 0 ? static_cast<float>(probability / e.area) : 0.f,
                  0}}
            );
        }

        return emitters;
    }

    // Packs the area, rectangle and point emitters and the suns.
    void pack_lights(Tables& tables) const {
        const auto& input = scene.input;
        auto& areas = tables.areas;
        auto& rectangles = tables.rectangles;
        auto& points = tables.points;
        auto& suns = tables.suns;

        areas.reserve(input.area_emitters.size());

        // Pack each area emitter.
        for (const auto& a : input.area_emitters) {
            areas.push_back({v4(a.position), v4(a.axis_u), v4(a.axis_v), v4(a.radiance)});
        }

        rectangles.reserve(scene.rectangles.size());

        // Pack each rectangle.
        for (const auto& r : scene.rectangles) {
            rectangles.push_back(
                {v4(r.position),
                 v4(r.normal),
                 v4(r.dual_u),
                 v4(r.dual_v),
                 v4(r.radiance),
                 {static_cast<float>(r.area_pdf), 0, 0, 0}}
            );
        }

        points.reserve(input.point_emitters.size());

        // Pack each point emitter.
        for (const auto& p : input.point_emitters) {
            points.push_back({v4(p.position), v4(p.intensity)});
        }

        suns.reserve(input.suns.size());

        // Pack each sun.
        for (std::size_t i = 0; i < input.suns.size(); ++i) {
            suns.push_back(
                {v4(scene.to_suns[i], input.suns[i].primary ? 1.f : 0.f),
                 v4(input.suns[i].irradiance)}
            );
        }
    }

    // Packs the textures and the sky.
    void pack_textures(Tables& tables) const {
        const auto& input = scene.input;
        auto& textures = tables.textures;
        auto& texels = tables.texels;
        auto& sky = tables.sky;

        // Pack each texture.
        for (const auto& t : input.textures) {
            textures.push_back({static_cast<std::uint32_t>(texels.size()), t.width, t.height, 0});
            const auto offset = texels.size();

            texels.resize(offset + t.rgba.size() / 4);
            std::memcpy(texels.data() + offset, t.rgba.data(), t.rgba.size());
        }

        sky.reserve(input.sky_radiance.size());

        // Pack the sky.
        for (const auto& s : input.sky_radiance) {
            sky.push_back(v4(s));
        }
    }

    // The CPU's spiral (bake.cpp BakeDirections), computed with the same float steps.
    [[nodiscard]] std::vector<Vec4> primary_directions() const {
        std::vector<Vec4> primary;
        const auto rays = settings.rays_per_probe;

        // Each ray.
        for (std::uint32_t i = 0; i < rays; ++i) {
            const float z = 1 - 2 * (static_cast<float>(i) + 0.5f) / static_cast<float>(rays);

            primary.push_back(
                {z, std::sqrt(std::max(0.0f, 1 - z * z)), static_cast<float>(i) * 2.39996323f, 0}
            );
        }

        return primary;
    }

    // Returns the kernel parameters for `tables`.
    [[nodiscard]] Params make_params(const Tables& tables) const {
        const auto& input = scene.input;
        const auto rays = settings.rays_per_probe;
        const auto& suns = tables.suns;
        const auto& rectangles = tables.rectangles;

        Params params{};

        params.environment = v4(input.environment, settings.use_level_sky ? 1.f : 0.f);
        params.primary_colour = v4(input.primary_directional_colour, settings.sky_weight);
        params.sunlight_scale = v4(settings.sunlight_scale, settings.sky_intensity);
        params.albedo =
            {settings.terrain_vertex_albedo ? 1.f : 0.f,
             settings.terrain_vertex_albedo_strength,
             settings.ray_bias,
             0};
        params.counts = {rays, settings.bounces, settings.seed, emitter_count};
        params.more =
            {static_cast<std::uint32_t>(suns.size()),
             static_cast<std::uint32_t>(rectangles.size()),
             input.sky_radiance.empty() ? 0u : input.sky_width,
             input.sky_radiance.empty() ? 0u : input.sky_height};
        params.emission_weight = {static_cast<float>(scene.emission_weight), 0, 0, 0};
        params.groups = {static_cast<std::uint32_t>(scene.triangle_ids[0].size()), 0, 0, 0};

        return params;
    }

    // Uploads `tables` and makes the kernels' work buffers.
    void upload_tables(const Tables& tables, const Params& params) {
        constexpr auto kStorage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        const auto rays = settings.rays_per_probe;

        bound[1] = upload(tables.positions, kStorage);
        bound[2] = upload(tables.materials, kStorage);
        bound[3] = upload(tables.sources, kStorage);
        bound[4] = upload(tables.terrains, kStorage);
        bound[5] = upload(tables.emissions, kStorage);
        bound[6] = upload(tables.emitters, kStorage);
        bound[7] = upload(tables.areas, kStorage);
        bound[8] = upload(tables.rectangles, kStorage);
        bound[9] = upload(tables.points, kStorage);
        bound[10] = upload(tables.suns, kStorage);
        bound[11] = upload(tables.textures, kStorage);
        bound[12] = upload(tables.texels, kStorage);
        bound[13] = upload(tables.sky, kStorage);
        bound[14] = upload(tables.primary, kStorage);
        bound[18] = upload(std::vector<Params>{params}, kStorage);
        const VkDeviceSize ray_bytes = VkDeviceSize{kChunk} * rays * 2 * sizeof(Vec4);

        bound[15] = make_buffer(VkDeviceSize{kChunk} * sizeof(Vec4), kStorage);
        bound[16] = make_buffer(ray_bytes, kStorage);
        bound[17] = make_buffer(emitter_count ? ray_bytes : 16, kStorage);
        bound[19] = make_buffer(VkDeviceSize{kMaxPairs} * 2 * sizeof(Vec4), kStorage);
    }

    void build_tables() {
        Tables tables;

        pack_triangles(tables);

        tables.sources = scene.triangle_ids[0];

        tables.sources.insert(
            tables.sources.end(), scene.triangle_ids[1].begin(), scene.triangle_ids[1].end()
        );
        tables.emitters = pack_emitters();

        emitter_count = static_cast<std::uint32_t>(tables.emitters.size());
        pack_lights(tables);
        pack_textures(tables);
        tables.primary = primary_directions();
        upload_tables(tables, make_params(tables));
    }

    // ---- Pipeline ----
    VkPipeline make_pipeline(bool placing) {
        std::string error;
        const auto code = compile(placing, error);

        // A shader that does not compile is an error.
        if (code.empty()) {
            throw std::runtime_error("GPU bake: shader: " + error);
        }

        VkShaderModuleCreateInfo module_info{};

        module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        module_info.codeSize = code.size() * 4;
        module_info.pCode = code.data();
        VkShaderModule module = VK_NULL_HANDLE;

        check(vkCreateShaderModule(device, &module_info, nullptr, &module), "shader module");
        VkComputePipelineCreateInfo pipeline_info{};

        pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipeline_info.stage.module = module;
        pipeline_info.stage.pName = "main";
        pipeline_info.layout = layout;
        VkPipeline created_pipeline = VK_NULL_HANDLE;

        const auto created = vkCreateComputePipelines(
            device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &created_pipeline
        );
        vkDestroyShaderModule(device, module, nullptr);
        check(created, "compute pipeline");

        return created_pipeline;
    }

    // Runs one bound kernel over count invocations and waits for its results on the host.
    // A dispatch's graph, its compute pass and its host readback pass.
    struct DispatchPasses {
        graph::Graph builder;  // The graph.
        graph::Pass pass;      // The kernel's pass.
        graph::Pass host;      // The readback pass.
    };

    // Adds bound buffer `index` to the passes of a dispatch of `kernel` over `push`.
    void add_binding(DispatchPasses& d, VkPipeline kernel, const Push& push, unsigned index) {
        // Binding 17 is skipped for placement or without emitters; binding 19 is for placement
        // only.
        if ((index == 17 && (kernel == placement || !emitter_count))
            || (index == 19 && kernel != placement)) {
            return;
        }

        const auto& buffer = bound[index];
        const bool output = index == 16 || index == 17;

        const auto handle = graph_buffer(
            d.builder,
            buffer,
            !output,
            {output ? graph::Stage::ComputeShader : graph::Stage::Host,
             graph::Access::Write,
             graph::Layout::Buffer}
        );
        auto size = buffer.size;

        // Output buffers are sized by the count.
        if (output) {
            size = VkDeviceSize{push.count} * 2 * sizeof(Vec4)
                   * (kernel == placement ? 1 : settings.rays_per_probe);
        } else if (index == 15) {
            size = VkDeviceSize{push.count} * sizeof(Vec4);
        } else if (index == 19) {
            size = VkDeviceSize{push.pair_count} * 2 * sizeof(Vec4);

            // Empty buffers are skipped.
            if (!size) {
                return;
            }
        }

        d.pass.buffers.push_back(
            {handle,
             {0, size},
             {graph::Stage::ComputeShader,
              output ? graph::Access::Write : graph::Access::Read,
              graph::Layout::Buffer}}
        );

        // Outputs are read back on the host.
        if (output) {
            d.host.buffers.push_back(
                {handle,
                 {0, size},
                 {graph::Stage::Host, graph::Access::Read, graph::Layout::Buffer}}
            );
        }
    }

    // Track the acceleration structure buffers.
    void add_acceleration_buffers(DispatchPasses& d) {
        // Each owned buffer.
        for (const auto& buffer : owned) {
            // Only those.
            if (buffer.usage & VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR) {
                const auto handle = graph_buffer(
                    d.builder,
                    buffer,
                    true,
                    {graph::Stage::AccelerationBuild, graph::Access::Write, graph::Layout::Buffer}
                );
                d.pass.buffers.push_back(
                    {handle,
                     {0, buffer.size},
                     {graph::Stage::ComputeShader, graph::Access::Read, graph::Layout::Buffer}}
                );
            }
        }
    }

    void dispatch(VkPipeline kernel, const Push& push) {
        DispatchPasses d{
            {},
            graph::Pass{kernel == placement ? "probe placement" : "probe trace"},
            graph::Pass{"baker host readback", {}, {}, graph::PassKind::Export}
        };
        auto& builder = d.builder;
        auto& pass = d.pass;
        auto& host = d.host;

        pass.execution = graph::Stage::ComputeShader;

        // Add each bound buffer to the readback pass.
        for (unsigned index = 1; index < bound.size(); ++index) {
            add_binding(d, kernel, push, index);
        }

        add_acceleration_buffers(d);

        builder.add_pass(std::move(pass));
        builder.add_pass(std::move(host));
        const auto plan = compile_graph(builder);
        const graph::Dispatch dispatch{{(push.count + kLocalSize - 1) / kLocalSize, 1, 1}};
        const auto valid = graph::validate_pipeline_command(plan.declarations[0], dispatch);

        // A failed check is an error.
        if (!valid) {
            throw std::runtime_error(valid.error().message);
        }

        submit([&](VkCommandBuffer c) {
            vk::record_buffer_graph(c, plan, [&](unsigned) {
                vk::NativeCommandEncoder encoder{c};
                encoder.bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, kernel);
                encoder.bind_descriptor_sets(
                    VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr
                );
                encoder.push_constants(layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
                encoder.dispatch(dispatch.groups[0], dispatch.groups[1], dispatch.groups[2]);
            });
        });
    }

    // Creates the descriptor set layout and the pipeline layout.
    void create_layouts() {
        std::array<VkDescriptorSetLayoutBinding, kBindings> bindings{};

        // One binding per buffer.
        for (std::uint32_t i = 0; i < kBindings; ++i) {
            bindings[i] =
                {i,
                 i == 0 ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                        : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                 1,
                 VK_SHADER_STAGE_COMPUTE_BIT,
                 nullptr};
        }

        VkDescriptorSetLayoutCreateInfo set_info{};

        set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        set_info.bindingCount = kBindings;
        set_info.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout), "set layout");
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo layout_info{};

        layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &set_layout;
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout), "pipeline layout");
    }

    // Points each binding at its buffer, and binding 0 at the top structure.
    void write_descriptors() {
        std::array<VkDescriptorBufferInfo, kBindings> infos{};
        std::array<VkWriteDescriptorSet, kBindings> writes{};
        VkWriteDescriptorSetAccelerationStructureKHR acceleration{};

        acceleration.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
        acceleration.accelerationStructureCount = 1;
        acceleration.pAccelerationStructures = &tlas;

        // One write per binding.
        for (std::uint32_t i = 0; i < kBindings; ++i) {
            writes[i] = {};
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;

            // Binding 0 is the top structure.
            if (i == 0) {
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
                writes[i].pNext = &acceleration;
            } else {
                infos[i] = {bound[i].buffer, 0, VK_WHOLE_SIZE};
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[i].pBufferInfo = &infos[i];
            }
        }

        vkUpdateDescriptorSets(device, kBindings, writes.data(), 0, nullptr);
    }

    void build_pipeline() {
        create_layouts();
        pipeline = make_pipeline(false);
        placement = make_pipeline(true);

        const std::array<VkDescriptorPoolSize, 2> sizes{
            {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1},
             {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindings - 1}}
        };
        VkDescriptorPoolCreateInfo pool_info{};

        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.maxSets = 1;
        pool_info.poolSizeCount = 2;
        pool_info.pPoolSizes = sizes.data();
        check(vkCreateDescriptorPool(device, &pool_info, nullptr, &descriptors), "descriptor pool");
        VkDescriptorSetAllocateInfo allocate{};

        allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate.descriptorPool = descriptors;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &set_layout;
        check(vkAllocateDescriptorSets(device, &allocate, &set), "descriptor set");
    }
};

GpuTransport::GpuTransport(Key, std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

GpuTransport::~GpuTransport() {
    log::info(
        "GPU probe bake: {} probes traced in {:.2f} s, {} placement queries in {:.2f} s",
        m_impl->traced_probes,
        m_impl->trace_seconds,
        m_impl->placed,
        m_impl->place_seconds
    );
}

std::unique_ptr<GpuTransport> GpuTransport::create(
    const Scene& scene, const BakeSettings& settings
) {
    auto impl = std::make_unique<Impl>(scene, settings);
    std::string reason;

    // Without a usable device there is no GPU bake.
    if (!impl->open(reason)) {
        log::info("GPU probe bake unavailable: {}", reason);
        return nullptr;
    }

    impl->build_tables();
    impl->build_acceleration();
    impl->build_pipeline();
    log::info("GPU probe bake on {}", impl->name);

    return std::make_unique<GpuTransport>(Key{}, std::move(impl));
}

const std::string& GpuTransport::device_name() const {
    return m_impl->name;
}

void GpuTransport::sample(
    std::span<const Float3> origins,
    std::uint32_t first,
    float max_distance,
    std::span<RaySample> rays,
    std::span<EmissionSample> emission
) {
    auto& g = *m_impl;
    const std::lock_guard lock(g.mutex);
    const auto began = std::chrono::steady_clock::now();

    g.traced_probes += origins.size();
    const auto per_probe = g.settings.rays_per_probe;

    // Trace the origins in chunks.
    for (std::size_t start = 0; start < origins.size(); start += kChunk) {
        const auto count =
            static_cast<std::uint32_t>(std::min<std::size_t>(kChunk, origins.size() - start));
        auto* staged = static_cast<Vec4*>(g.bound[15].mapped);

        // Stage each origin.
        for (std::uint32_t i = 0; i < count; ++i) {
            staged[i] = v4(origins[start + i]);
        }

        g.dispatch(
            g.pipeline, {first + static_cast<std::uint32_t>(start), count, max_distance, 0, 0, {}}
        );

        const auto* out = static_cast<const Vec4*>(g.bound[16].mapped);
        const auto total = std::size_t{count} * per_probe;

        // Read back each result.
        for (std::size_t i = 0; i < total; ++i) {
            const auto& d = out[2 * i];
            const auto& r = out[2 * i + 1];

            rays[start * per_probe + i] = {{d[0], d[1], d[2]}, {r[0], r[1], r[2]}, d[3]};
        }

        // Emission adds the direct light results.
        if (!emission.empty()) {
            const auto* lights = static_cast<const Vec4*>(g.bound[17].mapped);

            // Read back each result.
            for (std::size_t i = 0; i < total; ++i) {
                const auto& d = lights[2 * i];
                const auto& r = lights[2 * i + 1];

                emission[start * per_probe + i] = {{d[0], d[1], d[2]}, {r[0], r[1], r[2]}};
            }
        }
    }

    g.trace_seconds +=
        std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
}

std::vector<GpuPlacement> GpuTransport::place(
    std::span<const Float3> positions, std::span<const std::array<Float3, 2>> pairs, float cap
) {
    auto& g = *m_impl;
    const std::lock_guard lock(g.mutex);
    const auto began = std::chrono::steady_clock::now();

    g.placed += positions.size();

    // Directions are capped.
    if (pairs.size() > kMaxPairs) {
        throw std::runtime_error("GPU bake: too many placement directions");
    }

    auto* directions = static_cast<Vec4*>(g.bound[19].mapped);

    // Stage each direction pair.
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        directions[2 * i] = v4(pairs[i][0]);
        directions[2 * i + 1] = v4(pairs[i][1]);
    }

    std::vector<GpuPlacement> result(positions.size());

    // Trace the positions in chunks.
    for (std::size_t start = 0; start < positions.size(); start += kChunk) {
        const auto count =
            static_cast<std::uint32_t>(std::min<std::size_t>(kChunk, positions.size() - start));
        auto* staged = static_cast<Vec4*>(g.bound[15].mapped);

        // Stage each position.
        for (std::uint32_t i = 0; i < count; ++i) {
            staged[i] = v4(positions[start + i]);
        }

        g.dispatch(g.placement, {0, count, 0, static_cast<std::uint32_t>(pairs.size()), cap, {}});
        const auto* out = static_cast<const Vec4*>(g.bound[16].mapped);

        // Read back each result.
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& a = out[2 * std::size_t(i)];
            const auto& b = out[2 * std::size_t(i) + 1];

            result[start + i] = {a[3], {a[0], a[1], a[2]}, static_cast<std::uint32_t>(b[0]), b[1]};
        }
    }

    g.place_seconds +=
        std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();

    return result;
}
}  // namespace openrac::lighting::bake_detail
