// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements AMD's ffx_shader_blobs.h contract using its original GLSL and native glslang reflection.

#include <array>
#include <bit>
#include <cstring>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fsr3_sources.h"
#include "polaris/backends/vulkan/pipelines/shader_compiler.h"
#include "polaris/enhanced/fsr3/sdk_shaders.h"
#include "polaris/enhanced/fsr3/shader_recipes.h"

#include <FidelityFX/host/ffx_fsr3upscaler.h>

// AMD's private declarations require the complete public context types above.
#include <ffx_fsr3upscaler_private.h>
#include <ffx_shader_blobs.h>

namespace {
// AMD's shader-blob callback has no user pointer. ShaderLibrary::activate lends this owner
// only while the graphics owner synchronously creates the SDK context.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a C callback's one pointer (11.4)
openrac::enhanced::fsr3_detail::ShaderLibrary* g_shader_library = nullptr;
}  // namespace

namespace openrac::enhanced::fsr3_detail {
namespace {
// Resource reflection arrays kept stable until all SDK pipeline descriptions have been copied.
struct Bindings {
    std::vector<std::string> names;     // Names owned by this shader.
    std::vector<const char*> pointers;  // Frozen views populated after collecting names.
    std::vector<std::uint32_t> slots;   // Explicit descriptor bindings.
    std::vector<std::uint32_t> counts;  // Descriptor array lengths.
    std::vector<std::uint32_t> spaces;  // All descriptors belong to set zero.

    // Copies a descriptor and translates GLSL block type names to the SDK's instance names.
    void add(const vk::NativeShaderBinding& binding) {
        std::string name = binding.name;

        // glslang exposes the block type; the SDK matches its instance name.
        if (name == "cbFSR3UPSCALER_t") {
            name = "cbFSR3Upscaler";
        } else if (name.ends_with("_t")) {
            name.resize(name.size() - 2);
        }

        names.push_back(std::move(name));
        slots.push_back(binding.binding);
        counts.push_back(binding.count);
        spaces.push_back(0);
    }

    // Freezes views only after vector growth can no longer move short resource names.
    void freeze() {
        // Each pointer refers into the shader owner's final names vector.
        for (const auto& name : names) {
            pointers.push_back(name.c_str());
        }
    }

    // Narrows the small, bounded shader resource count to the SDK's public type.
    [[nodiscard]] std::uint32_t count() const { return static_cast<std::uint32_t>(slots.size()); }
};
}  // namespace

// One linked shader and its four supported descriptor categories.
struct ShaderLibrary::Shader {
    vk::NativeComputeShader program;    // Owned executable bytecode and reflection.
    std::array<Bindings, 4> resources;  // Constants, sampled images, storage images and samplers.

    // Compiles the original pass without changing its reconstruction algorithm.
    bool compile(
        unsigned pass,
        unsigned permutation,
        const std::function<std::string_view(std::string_view)>& source,
        std::string& error
    ) {
        const std::string name =
            std::string("ffx_fsr3upscaler_") + kPassSources.at(pass) + "_pass.glsl";

        // Compiler diagnostics identify the upstream pass rather than a generated filename.
        if (!vk::compile_native_compute(
                source(name), shader_definitions(permutation), source, program, error
            )) {
            error = name + ": " + error;
            return false;
        }

        // NativeBindingKind uses the same category order as this resource array.
        for (const auto& binding : program.bindings) {
            resources.at(static_cast<unsigned>(binding.kind)).add(binding);
        }

        // SDK callbacks retain these views during pipeline creation.
        for (auto& bindings : resources) {
            bindings.freeze();
        }

        return true;
    }

    // Describes the shader in AMD's stable blob ABI, with no unused buffer or acceleration bindings.
    FfxShaderBlob blob() {
        auto& constants = resources[0];
        auto& sampled = resources[1];
        auto& storage = resources[2];
        auto& samplers = resources[3];

        // SPIR-V words cross AMD's byte-oriented shader-blob interface without copying.
        return FfxShaderBlob{
            .data = reinterpret_cast<const std::uint8_t*>(program.code.data()),
            .size = static_cast<std::uint32_t>(program.code.size() * sizeof(std::uint32_t)),
            .cbvCount = resources[0].count(),
            .srvTextureCount = resources[1].count(),
            .uavTextureCount = resources[2].count(),
            .srvBufferCount = 0,
            .uavBufferCount = 0,
            .samplerCount = resources[3].count(),
            .rtAccelStructCount = 0,
            .boundConstantBufferNames = constants.pointers.data(),
            .boundConstantBuffers = constants.slots.data(),
            .boundConstantBufferCounts = constants.counts.data(),
            .boundConstantBufferSpaces = constants.spaces.data(),
            .boundSRVTextureNames = sampled.pointers.data(),
            .boundSRVTextures = sampled.slots.data(),
            .boundSRVTextureCounts = sampled.counts.data(),
            .boundSRVTextureSpaces = sampled.spaces.data(),
            .boundUAVTextureNames = storage.pointers.data(),
            .boundUAVTextures = storage.slots.data(),
            .boundUAVTextureCounts = storage.counts.data(),
            .boundUAVTextureSpaces = storage.spaces.data(),
            .boundSRVBufferNames = nullptr,
            .boundSRVBuffers = nullptr,
            .boundSRVBufferCounts = nullptr,
            .boundSRVBufferSpaces = nullptr,
            .boundUAVBufferNames = nullptr,
            .boundUAVBuffers = nullptr,
            .boundUAVBufferCounts = nullptr,
            .boundUAVBufferSpaces = nullptr,
            .boundSamplerNames = samplers.pointers.data(),
            .boundSamplers = samplers.slots.data(),
            .boundSamplerCounts = samplers.counts.data(),
            .boundSamplerSpaces = samplers.spaces.data(),
            .boundRTAccelerationStructureNames = nullptr,
            .boundRTAccelerationStructures = nullptr,
            .boundRTAccelerationStructureCounts = nullptr,
            .boundRTAccelerationStructureSpaces = nullptr
        };
    }
};

ShaderLibrary::ShaderLibrary() {
    // Bounded chunks avoid compiler string-literal limits without changing any upstream source bytes.
    for (const auto& entry : kSdkSources) {
        auto& text = m_sources[std::string(entry.name)];

        // Concatenation preserves the original shader and include text exactly.
        for (const auto chunk : entry.chunks) {
            text.append(chunk);
        }
    }
}

ShaderLibrary::~ShaderLibrary() = default;

std::string_view ShaderLibrary::source(std::string_view name) const {
    const auto found = m_sources.find(name);

    return found == m_sources.end() ? std::string_view{} : std::string_view(found->second);
}

namespace {
// Appends to `missing` each supported permutation of `pass` in the `half` form that `compiled`
// does not hold yet.
void queue_missing(
    unsigned pass,
    unsigned half,
    const auto& compiled,
    std::vector<std::pair<unsigned, unsigned>>& missing
) {
    // Queue each supported permutation that is not compiled yet.
    for (const unsigned permutation : kSupportedPermutations) {
        const auto key = std::pair{pass, permutation | half};

        // Changing quality or resolution reuses the already compiled permutations.
        if (!compiled.contains(key)) {
            missing.push_back(key);
        }
    }
}
}  // namespace

std::vector<std::pair<unsigned, unsigned>> ShaderLibrary::missing_permutations(
    bool allow_float16
) const {
    std::vector<std::pair<unsigned, unsigned>> missing;

    // Find the permutations each pass needs that are not compiled yet.
    for (unsigned pass = 0; pass < kPassSources.size(); ++pass) {
        // Lanczos lookup and sharpening are independently selected by the SDK.
        for (const unsigned half : {0u, kHalf}) {
            // The half-history form is only for passes that have one, on a device with FP16.
            if (half && (!allow_float16 || !half_history_pass(pass))) {
                continue;
            }

            queue_missing(pass, half, m_shaders, missing);
        }
    }

    return missing;
}

bool ShaderLibrary::prepare(std::string& error, bool allow_float16) {
    m_allow_float16 = allow_float16;
    // Only LDR, unjittered render-resolution motion is exposed by this integration.
    const auto missing = missing_permutations(allow_float16);

    // The permutations are compiled side by side: one after another they held the first enhanced
    // frame back by about a second (several on slower machines), with the screen black meanwhile.
    // Each compile reads only the assembled sources, which nothing changes until they are done.
    struct Compiled {
        std::unique_ptr<Shader> shader = std::make_unique<Shader>();
        std::string error;
        bool ok = false;
    };

    const auto lookup = [this](std::string_view name) {
        return source(name);
    };
    std::vector<std::future<Compiled>> compiles;

    compiles.reserve(missing.size());

    // Compile the missing permutations in parallel.
    for (const auto& key : missing) {
        compiles.push_back(std::async(std::launch::async, [key, &lookup] {
            Compiled compiled;
            compiled.ok = compiled.shader->compile(key.first, key.second, lookup, compiled.error);
            return compiled;
        }));
    }

    bool ok = true;

    // Collect the results in order and keep the first error.
    for (std::size_t i = 0; i < missing.size(); ++i) {
        auto compiled = compiles[i].get();

        // A failed compilation prevents SDK context creation rather than returning an empty blob.
        if (!compiled.ok) {
            // Keep only the first error.
            if (ok) {
                error = std::move(compiled.error);
            }

            ok = false;
            continue;
        }

        m_shaders.emplace(missing[i], std::move(compiled.shader));
    }

    return ok;
}

bool ShaderLibrary::find(unsigned pass, unsigned permutation, FfxShaderBlob& out) const {
    const unsigned mask =
        kShaderSwitches | ((m_allow_float16 && half_history_pass(pass)) ? kHalf : 0u);
    const auto found = m_shaders.find({pass, permutation & mask});

    // Reject SDK modes the renderer has not supplied matching inputs for.
    if (found == m_shaders.end()) {
        return false;
    }

    m_selected_float16 |= (found->first.second & kHalf) != 0;
    const auto blob = found->second->blob();

    std::memcpy(&out, &blob, sizeof(blob));

    return true;
}

void ShaderLibrary::activate() {
    m_selected_float16 = false;
    g_shader_library = this;
}

void ShaderLibrary::deactivate() {
    g_shader_library = nullptr;
}
}  // namespace openrac::enhanced::fsr3_detail

FfxErrorCode ffxGetPermutationBlobByIndex(
    FfxEffect effect, FfxPass pass, FfxBindStage, std::uint32_t permutation, FfxShaderBlob* out
) {
    // Only the prepared temporal-upscaler contract may cross this SDK callback boundary.
    if (effect != FFX_EFFECT_FSR3UPSCALER || !out || !g_shader_library
        || !g_shader_library->find(static_cast<unsigned>(pass), permutation, *out)) {
        return FFX_ERROR_BACKEND_API_ERROR;
    }

    return FFX_OK;
}

FfxErrorCode ffxIsWave64(FfxEffect, std::uint32_t, bool& wave64) {
    wave64 = false;
    return FFX_OK;
}
