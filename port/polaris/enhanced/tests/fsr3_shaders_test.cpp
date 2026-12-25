// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Compiles AMD's supported temporal-upscaler permutations and checks their native resource reflection.

#include <bit>
#include <cstdint>
#include <iostream>

#include "polaris/backends/vulkan/pipelines/spirv_precision.h"
#include "polaris/enhanced/fsr3/sdk_shaders.h"
#include "tests/check.h"
#include "tests/value_hash.h"

#include <FidelityFX/host/ffx_fsr3upscaler.h>

namespace {
// Every supported pass must compile before an SDK context can create Vulkan pipelines.
void test_upscaler_shaders_have_explicit_resources() {
    openrac::enhanced::fsr3_detail::ShaderLibrary shaders;
    std::string error;
    const bool ready = shaders.prepare(error);

    CHECK(ready);

    // Failed compilation is useful only when its original shader diagnostic is visible.
    if (!ready) {
        std::cerr << error << '\n';
        return;
    }

    FfxShaderBlob blob{};
    // SDK flags: render-resolution motion (bit 2) and reversed depth (bit 4).
    constexpr unsigned kFlags = (1u << 2) | (1u << 4);

    CHECK(shaders.find(FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS, kFlags, blob));
    CHECK(blob.data != nullptr && blob.size > 0);
    CHECK(blob.cbvCount == 1);
    // Prepare inputs reads motion, depth and colour, and writes five intermediate images.
    CHECK(blob.srvTextureCount == 3);
    CHECK(blob.uavTextureCount == 5);
    CHECK(std::string(blob.boundConstantBufferNames[0]) == "cbFSR3Upscaler");
    FfxShaderBlob requested_half{};

    CHECK(shaders.find(FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS, kFlags | (1u << 7), requested_half));
    // The pinned GLSL half luma callbacks are stubs: requesting the SDK capability
    // must retain the supported FP32 permutation rather than select those stubs.
    CHECK(requested_half.data == blob.data && requested_half.size == blob.size);
    CHECK(!shaders.find(FFX_FSR3UPSCALER_PASS_COUNT, kFlags, blob));
}

void test_half_history_sampler() {
    openrac::enhanced::fsr3_detail::ShaderLibrary shaders;
    std::string error;
    const bool ready = shaders.prepare(error, true);

    CHECK(ready);

    // Without the compiled shaders nothing else can be checked.
    if (!ready) {
        std::cerr << error << '\n';
        return;
    }

    constexpr unsigned flags = (1u << 2) | (1u << 4);

    // The half-history shader must differ from the full one under each set of extra flags.
    for (unsigned extra : {0u, 1u, 32u, 33u}) {
        FfxShaderBlob full{}, half{};

        CHECK(shaders.find(FFX_FSR3UPSCALER_PASS_ACCUMULATE, flags | extra, full));
        CHECK(shaders.find(FFX_FSR3UPSCALER_PASS_ACCUMULATE, flags | extra | (1u << 7), half));
        const auto words = [](const FfxShaderBlob& b) {
            return std::span(reinterpret_cast<const std::uint32_t*>(b.data), b.size / 4);
        };
        const auto precision = openrac::vk::spirv_precision(words(half));

        CHECK(precision.fp16 > 0 && precision.int16 && !precision.storage16 && !precision.float64);
        CHECK(openrac::vk::spirv_precision(words(full)).fp16 == 0);
        CHECK(
            full.cbvCount == half.cbvCount && full.srvTextureCount == half.srvTextureCount
            && full.uavTextureCount == half.uavTextureCount
            && full.samplerCount == half.samplerCount
        );
        std::cout << "History permutation " << extra << ": " << precision.fp16
                  << " FP16 arithmetic ops\n";
    }

    // The pyramid passes have no half form, so both lookups must give the same blob.
    for (unsigned pass :
         {unsigned(FFX_FSR3UPSCALER_PASS_LUMA_PYRAMID),
          unsigned(FFX_FSR3UPSCALER_PASS_SHADING_CHANGE_PYRAMID)}) {
        FfxShaderBlob a{}, b{};

        CHECK(shaders.find(pass, flags, a));
        CHECK(shaders.find(pass, flags | (1u << 7), b));
        CHECK(a.data == b.data);  // Never select the incomplete pyramid callbacks.
    }
}

// Returns the FNV-1a hash of the `size` bytes at `data`.
std::uint64_t code_hash(const std::uint8_t* data, std::uint32_t size) {
    constexpr std::uint64_t kOffset = 0xcbf29ce484222325;  // FNV-1a's offset basis.
    constexpr std::uint64_t kPrime = 0x100000001b3;        // FNV-1a's prime.
    std::uint64_t hash = kOffset;

    // Each byte.
    for (std::uint32_t i = 0; i < size; ++i) {
        hash = (hash ^ data[i]) * kPrime;
    }

    return hash;
}

// Adds the `count` names and slots of one kind of resource of a blob to `hash`.
void add_bindings(
    openrac::test::ValueHash& hash,
    std::uint32_t count,
    const char* const* names,
    const std::uint32_t* slots,
    const std::uint32_t* counts,
    const std::uint32_t* spaces
) {
    // Each binding by its name, slot, array length and space.
    for (std::uint32_t i = 0; i < count; ++i) {
        hash.record("binding", names[i], slots[i], counts[i], spaces[i]);
    }
}

// Pinned before the refactor of polaris/enhanced/fsr3: for both precisions, which blob every pass and
// permutation flag finds, with its code and resources.
void test_shader_library_pin() {
    openrac::test::ValueHash hash;

    // Without and with half-precision histories.
    for (const bool half : {false, true}) {
        openrac::enhanced::fsr3_detail::ShaderLibrary shaders;
        std::string error;

        CHECK(shaders.prepare(error, half));
        hash.record("error", error.c_str());

        // Every pass, one past the last included.
        for (unsigned pass = 0; pass <= unsigned(FFX_FSR3UPSCALER_PASS_COUNT); ++pass) {
            // Every flag of the SDK's permutation byte.
            for (unsigned permutation = 0; permutation < 256; ++permutation) {
                FfxShaderBlob blob{};
                const bool found = shaders.find(pass, permutation, blob);

                hash.record("find", pass, permutation, found);

                // A missing blob has nothing more to pin.
                if (!found) {
                    continue;
                }

                hash.record(
                    "blob",
                    blob.size,
                    blob.cbvCount,
                    blob.srvTextureCount,
                    blob.uavTextureCount,
                    blob.srvBufferCount,
                    blob.uavBufferCount,
                    blob.samplerCount,
                    blob.rtAccelStructCount
                );
                hash.record("code", code_hash(blob.data, blob.size));
                add_bindings(
                    hash,
                    blob.cbvCount,
                    blob.boundConstantBufferNames,
                    blob.boundConstantBuffers,
                    blob.boundConstantBufferCounts,
                    blob.boundConstantBufferSpaces
                );
                add_bindings(
                    hash,
                    blob.srvTextureCount,
                    blob.boundSRVTextureNames,
                    blob.boundSRVTextures,
                    blob.boundSRVTextureCounts,
                    blob.boundSRVTextureSpaces
                );
                add_bindings(
                    hash,
                    blob.uavTextureCount,
                    blob.boundUAVTextureNames,
                    blob.boundUAVTextures,
                    blob.boundUAVTextureCounts,
                    blob.boundUAVTextureSpaces
                );
                add_bindings(
                    hash,
                    blob.samplerCount,
                    blob.boundSamplerNames,
                    blob.boundSamplers,
                    blob.boundSamplerCounts,
                    blob.boundSamplerSpaces
                );
            }
        }
    }

    std::cout << "shader library pin: " << hash.hash() << '\n';
    // Pin the bytecode and resource bindings for the selected SPIR-V optimization mode.
    constexpr auto expected = OPENRAC_SHADER_OPTIMIZE ? "b3cf8a09a7a19c91" : "54f3b3825655ba31";
    CHECK(hash.hash() == expected);
}
}  // namespace

int main() {
    // A thrown exception fails the test with its message instead of ending the process.
    try {
        test_upscaler_shaders_have_explicit_resources();
        test_half_history_sampler();
        test_shader_library_pin();
        return openrac::test::result();
    } catch (...) {
        return 1;
    }
}
