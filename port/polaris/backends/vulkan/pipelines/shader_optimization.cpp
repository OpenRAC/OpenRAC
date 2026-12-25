// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Performance optimization shared by translated graphics, compute and native SDK shaders.

#include <format>
#include <string_view>
#include <utility>

#include "polaris/backends/vulkan/pipelines/shader_compiler_internal.h"

#include <SPIRV/GlslangToSpv.h>
#include <glslang/MachineIndependent/localintermediate.h>
#include <spirv-tools/optimizer.hpp>

namespace openrac::vk::compiler_detail {
namespace {

// Keep offline variant costs bounded. MergeReturn combined with exhaustive inlining corrupts
// alpha-split mesh fragments on Adreno, so early-return functions retain their calls.
void register_performance_passes(spvtools::Optimizer& optimizer, EShLanguage stage) {
    optimizer.RegisterPass(spvtools::CreateWrapOpKillPass())
        .RegisterPass(spvtools::CreateDeadBranchElimPass())
        .RegisterPass(spvtools::CreateInlineExhaustivePass())
        .RegisterPass(spvtools::CreateEliminateDeadFunctionsPass())
        .RegisterPass(spvtools::CreatePrivateToLocalPass())
        .RegisterPass(spvtools::CreateLocalSingleBlockLoadStoreElimPass())
        .RegisterPass(spvtools::CreateLocalSingleStoreElimPass());

    // For fragment shaders, the multi-store SSA rewrite hangs Lavapipe on mixed water/particle
    // draws, and expression simplification changes pixels between equivalent paths.
    const bool non_fragment = stage != EShLangFragment;

    if (non_fragment) {
        optimizer.RegisterPass(spvtools::CreateLocalMultiStoreElimPass());
    }

    optimizer.RegisterPass(spvtools::CreateCCPPass());

    if (non_fragment) {
        optimizer.RegisterPass(spvtools::CreateSimplificationPass());
    }

    optimizer.RegisterPass(spvtools::CreateAggressiveDCEPass(true))
        .RegisterPass(spvtools::CreateVectorDCEPass())
        .RegisterPass(spvtools::CreateDeadInsertElimPass())
        .RegisterPass(spvtools::CreateBlockMergePass())
        .RegisterPass(spvtools::CreateCFGCleanupPass())
        .RegisterPass(spvtools::CreateRedundancyEliminationPass())
        .RegisterPass(spvtools::CreateAggressiveDCEPass(true))
        .RegisterPass(spvtools::CreateCompactIdsPass());
}

// Runs performance passes without changing the renderer's resource or specialization interfaces.
bool optimize_spirv(std::vector<std::uint32_t>& code, std::string& log, EShLanguage stage) {
    // The compiler emits SPIR-V 1.5 only for Vulkan 1.2 viewport outputs.
    constexpr std::uint32_t kSpirv15 = 0x00010500;

    // A missing module cannot be optimized or published as a valid shader.
    if (code.size() < 2) {
        log += "shader compilation produced no SPIR-V";
        return false;
    }

    const auto environment = code[1] >= kSpirv15 ? SPV_ENV_VULKAN_1_2 : SPV_ENV_VULKAN_1_1;
    spvtools::Optimizer optimizer(environment);

    // The synchronous optimizer reports validation and pass failures into the caller's diagnostic.
    const auto diagnostic = [&log](
                                spv_message_level_t level,
                                const char*,
                                const spv_position_t& position,
                                const char* message
                            ) {
        // The inliner reports early-return helpers it deliberately leaves as calls.
        if (level == SPV_MSG_WARNING
            && std::string_view(message).ends_with("running merge-return before inlining.")) {
            return;
        }

        log += std::format("SPIR-V word {}: {}\n", position.index, message);
    };
    optimizer.SetMessageConsumer(diagnostic);
    register_performance_passes(optimizer, stage);
    spvtools::OptimizerOptions options;

    options.set_preserve_bindings(true);
    options.set_preserve_spec_constants(true);
    std::vector<std::uint32_t> optimized;

    // Failed transformations must never replace the executable module.
    if (!optimizer.Run(code.data(), code.size(), &optimized, options)) {
        return false;
    }

    spvtools::SpirvTools validator(environment);

    validator.SetMessageConsumer(diagnostic);

    // Validate the transformed module as well as the optimizer's original input.
    if (!validator.Validate(optimized)) {
        return false;
    }

    code = std::move(optimized);

    return true;
}
}  // namespace

bool compile_spirv_for_analysis(
    const glslang::TIntermediate& intermediate, std::vector<std::uint32_t>& code, std::string& log
) {
    glslang::SpvOptions options;

    options.generateDebugInfo = false;
    // glslang's optional optimizer selects size passes; performance passes run explicitly below.
    options.disableOptimizer = true;
    spv::SpvBuildLogger logger;

    glslang::GlslangToSpv(intermediate, code, &logger, &options);
    log += logger.getAllMessages();

    return !code.empty();
}

bool compile_spirv(
    const glslang::TIntermediate& intermediate,
    std::vector<std::uint32_t>& code,
    std::string& log,
    const CodeCheck& check
) {
    // Compile to SPIR-V first; the optimiser runs on the result.
    if (!compile_spirv_for_analysis(intermediate, code, log)) {
        return false;
    }

    // Only the offline compiler has one.
    if (check) {
        check(code);
    }

    return !OPENRAC_SHADER_OPTIMIZE || optimize_spirv(code, log, intermediate.getStage());
}

}  // namespace openrac::vk::compiler_detail
