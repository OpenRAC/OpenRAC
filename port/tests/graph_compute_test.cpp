// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Checks reflected compute reads across shared ring allocations and storage promotion with synthetic colours.
// Expected colours and barrier counts follow from the synthetic inputs and the declared accesses.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <exception>

#include "common/breadcrumbs.h"
#include "enhanced/renderer/compute_graph.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/vkgl.h"
#include "renderer/world/gl_world.h"
#include "tests/check.h"
#include "tests/renderer_gl_context.h"

namespace {
using namespace openrac;
using namespace gl;
namespace graph = renderer::graph;
namespace wgl = renderer::world::gl;
// One dispatch adds independent uniform and texel-buffer inputs and packs a known RGBA result.
constexpr auto kKernel = R"(#version 430 core

layout(local_size_x=1) in;

layout(std140) uniform Inputs { vec4 parameters; };

uniform samplerBuffer tex_T0;

layout(std430,binding=11) writeonly buffer Output { uint colour; };

void main(){colour=packUnorm4x8((parameters+texelFetch(tex_T0,0))/16.0);}

)";

// Synthetic inputs produce (9, 11, 13, 15) / 16 after addition.
constexpr std::array<float, 4> kUniform{2, 3, 4, 5};
constexpr std::array<float, 4> kTexels{7, 8, 9, 10};

// Owns the input views and writable output for one synchronous regression.
struct Fixture {
    std::array<unsigned, 3> buffers{};  // Uniform, texel and output allocations.
    unsigned texture = 0;               // Texel view of the second buffer.
    renderer::Shader shader;            // Reflected compute descriptors.
    Fixture();
    ~Fixture();
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;
};

// Uploads two small inputs that share one ring allocation at distinct byte ranges.
Fixture::Fixture() {
    glGenBuffers(static_cast<int>(buffers.size()), buffers.data());
    glBindBuffer(wgl::GL_UNIFORM_BUFFER, buffers[0]);
    glBufferData(wgl::GL_UNIFORM_BUFFER, sizeof(kUniform), kUniform.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(wgl::GL_UNIFORM_BUFFER, 3, buffers[0]);
    glBindBuffer(wgl::GL_TEXTURE_BUFFER, buffers[1]);
    glBufferData(wgl::GL_TEXTURE_BUFFER, sizeof(kTexels), kTexels.data(), GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[2]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(unsigned), nullptr, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, buffers[2]);
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(wgl::GL_TEXTURE_BUFFER, texture);
    glTexBuffer(wgl::GL_TEXTURE_BUFFER, wgl::GL_RGBA32F, buffers[1]);
    std::string error;

    CHECK(shader.build_compute("graph input ranges", kKernel, error));
    shader.use();
    glUniformBlockBinding(shader.id(), glGetUniformBlockIndex(shader.id(), "Inputs"), 3);
}

// Retires the owned renderer handles after synchronous graph execution.
Fixture::~Fixture() {
    glDeleteTextures(1, &texture);
    glDeleteBuffers(static_cast<int>(buffers.size()), buffers.data());
}

// Confirms graph output ranges are validated before a dispatch callback can run.
void test_graph_rejects_invalid_output(Fixture& fixture) {
    fixture.shader.use();
    // The allocation holds one word; declaring two words must fail before any GPU write.
    const std::array outputs{enhanced::ComputeOutput{fixture.buffers[2], 2 * sizeof(unsigned)}};
    std::string error;
    bool called = false;

    CHECK(!enhanced::run_compute_graph("invalid output", outputs, [&] { called = true; }, error));
    CHECK(!called);
    CHECK(!error.empty());
}

// A bound output cannot escape dependency tracking by omitting its declaration.
void test_dispatch_rejects_undeclared_output(Fixture& fixture) {
    fixture.shader.use();
    vkgl::GraphExecution execution;
    graph::Pass pass{"undeclared dispatch output"};

    pass.execution = graph::Stage::ComputeShader;
    CHECK(execution.capture_compute_reads(pass));
    execution.add_pass(std::move(pass));
    const auto result = execution.run([](unsigned) { glDispatchCompute(1, 1, 1); });

    CHECK(!result);

    // The message is only there when the run failed, as checked above.
    if (!result) {
        CHECK(result.error().message.find("undeclared storage buffer") != std::string::npos);
    }
}

// Rebinding a declared output must fail before the dispatch is encoded.
void test_dispatch_rejects_rebound_output(Fixture& fixture) {
    unsigned other = 0;

    glGenBuffers(1, &other);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, other);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(unsigned), nullptr, GL_DYNAMIC_DRAW);

    fixture.shader.use();
    const std::array outputs{enhanced::ComputeOutput{fixture.buffers[2], sizeof(unsigned)}};
    std::string error;

    CHECK(!enhanced::run_compute_graph(
        "changed output binding",
        outputs,
        [&] {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, other);
            glDispatchCompute(1, 1, 1);
        },
        error
    ));
    CHECK(error.find("declared storage output") != std::string::npos);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, fixture.buffers[2]);
    glDeleteBuffers(1, &other);
}

// The colour the contract test's one-texel texture holds.
constexpr std::array<std::uint8_t, 4> kRed{255, 0, 0, 255};

// The contract kernel: samples tex_T0 and packs the texel into the fourth storage word.
constexpr auto kContractKernel = R"(#version 430 core
layout(local_size_x=1) in;
uniform sampler2D tex_T0;
layout(std430,binding=11) writeonly buffer Output { uint colour[4]; };
void main(){colour[3]=packUnorm4x8(texelFetch(tex_T0,ivec2(0),0));}
)";

// The descriptor range kernel: writes the length the storage buffer's descriptor gives it.
constexpr auto kRangeKernel = R"(#version 430 core
layout(local_size_x=1) in;
layout(std430,binding=11) writeonly buffer Output { uint words[]; };
void main(){words[0]=uint(words.length());}
)";

// The ways a dispatch's declared resources can be complete or fall short.
enum class Contract {
    Complete,
    MissingSampler,
    ReadOnlyStorage,
    ShortStorage
};

// Runs one contract kernel dispatch with the resources `contract` declares and checks that only
// the complete one runs and writes the texture's colour. `storage` is the output buffer, `texture`
// the sampled texture and `output` the texture the storage is copied to for reading.
void check_contract(
    Contract contract, unsigned storage, unsigned texture, const renderer::FrameBuffer& output
) {
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, storage);
    constexpr std::array<unsigned, 4> kEmpty{};

    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(kEmpty), kEmpty.data(), GL_DYNAMIC_DRAW);
    vkgl::GraphExecution execution;
    graph::Pass pass{"dispatch contract"};

    pass.execution = graph::Stage::ComputeShader;

    // The missing sampler case leaves the reflected reads out of the pass.
    if (contract != Contract::MissingSampler) {
        CHECK(execution.capture_compute_reads(pass));
    }

    const auto buffer = execution.import_buffer("output", storage).value();

    pass.buffers.push_back(
        {buffer,
         {0, contract == Contract::ShortStorage ? sizeof(unsigned) : sizeof(kEmpty)},
         {graph::Stage::ComputeShader,
          contract == Contract::ReadOnlyStorage ? graph::Access::Read : graph::Access::Write,
          graph::Layout::Buffer}}
    );
    execution.add_pass(std::move(pass));
    const auto result = execution.run([](unsigned) { glDispatchCompute(1, 1, 1); });

    CHECK(static_cast<bool>(result) == (contract == Contract::Complete));
    CHECK(vkgl::copy_buffer_to_texture(storage, output.colour_texture(), 4, 1));
    const auto pixels = output.read_rgba();

    CHECK(pixels.size() == 16);

    // A short read is already a failed check; its last word cannot be compared.
    if (pixels.size() == 16) {
        const auto expected = contract == Contract::Complete ? kRed : std::array<std::uint8_t, 4>{};

        CHECK(std::equal(expected.begin(), expected.end(), pixels.begin() + 12));
    }
}

// Checks that a declared one-word storage range is the length the kernel's descriptor sees.
void check_descriptor_range(
    renderer::Shader& shader, unsigned storage, const renderer::FrameBuffer& output
) {
    std::string error;

    CHECK(shader.build_compute("storage descriptor range", kRangeKernel, error));
    shader.use();
    vkgl::GraphExecution execution;
    const auto buffer = execution.import_buffer("output", storage).value();

    execution.add_pass(
        {"one-word descriptor",
         {},
         {{buffer,
           {0, sizeof(unsigned)},
           {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer}}}}
    );
    CHECK(execution.run([](unsigned) { glDispatchCompute(1, 1, 1); }));
    CHECK(vkgl::copy_buffer_to_texture(storage, output.colour_texture(), 4, 1));
    const auto pixels = output.read_rgba();

    CHECK(pixels.size() == 16 && pixels[0] == 1);
}

// Checks that a dispatch runs only when its sampler and whole writable storage are declared.
void test_dispatch_resource_contract() {
    unsigned storage = 0;
    unsigned texture = 0;

    glGenBuffers(1, &storage);
    glGenTextures(1, &texture);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, storage);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, storage);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, kRed.data());
    renderer::Shader shader;
    renderer::FrameBuffer output;
    std::string error;

    CHECK(output.create_colour(4, 1, error));
    CHECK(shader.build_compute("storage contract", kContractKernel, error));
    shader.use();

    // Each contract runs one dispatch; only the complete one may write its colour.
    for (const auto contract :
         {Contract::Complete,
          Contract::MissingSampler,
          Contract::ReadOnlyStorage,
          Contract::ShortStorage}) {
        check_contract(contract, storage, texture, output);
    }

    check_descriptor_range(shader, storage, output);
    glDeleteBuffers(1, &storage);
    glDeleteTextures(1, &texture);
}

// A failed sampler capture must not append its previously valid uniform reads to the caller's pass.
void test_input_capture_is_atomic(Fixture& fixture) {
    constexpr auto kImageKernel = R"(#version 430 core
layout(local_size_x=1) in;
layout(std140) uniform Inputs { vec4 parameters; };
uniform sampler2D tex_T0;
layout(std430,binding=11) writeonly buffer Output { uint colour; };
void main(){colour=packUnorm4x8(parameters+texelFetch(tex_T0,ivec2(0),0));}
)";
    renderer::Shader shader;
    std::string error;

    CHECK(shader.build_compute("capture transaction", kImageKernel, error));
    shader.use();
    glUniformBlockBinding(shader.id(), glGetUniformBlockIndex(shader.id(), "Inputs"), 3);
    unsigned texture = 0;

    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    // A preserving sampler import conflicts with this graph's discarded entry contract.
    const std::array<float, 16> pixels{};

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_FLOAT, pixels.data());
    vkgl::GraphExecution execution;

    CHECK(execution.import_image("discarded sampler", texture, vkgl::InitialContents::Discard));
    const auto existing =
        execution.read_buffer("existing", fixture.buffers[0], graph::Stage::ComputeShader);
    CHECK(existing);
    graph::Pass pass{"unchanged", {}, {*existing}};
    const auto failed = execution.capture_compute_reads(pass);

    CHECK(!failed);
    CHECK(failed.error().message.find("inconsistent alias import") != std::string::npos);
    CHECK(pass.name == "unchanged" && pass.images.empty() && pass.buffers.size() == 1);
    CHECK(pass.buffers[0].buffer.index == existing->buffer.index);
    CHECK(pass.buffers[0].range == existing->range);
    CHECK(execution.capture_compute_reads(pass, vkgl::ComputeInputs::UniformBlocks));
    CHECK(pass.images.empty() && pass.buffers.size() == 2);
    glDeleteTextures(1, &texture);
    fixture.shader.use();
}

// Unsupported attachment aspects must fail instead of silently importing the colour attachment.
void test_attachment_aspects() {
    renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create(1, 1, error));
    vkgl::GraphExecution execution;

    CHECK(!execution.import_attachment("stencil", target.id(), graph::Aspect::Stencil));
    CHECK(!execution.import_attachment(
        "both", target.id(), graph::Aspect::Colour | graph::Aspect::Depth
    ));
    CHECK(execution.import_attachment("colour", target.id(), graph::Aspect::Colour));
    target.release();
}

// Callback failures consume the recording and return an error rather than escaping the render thread.
void test_callback_failure() {
    constexpr std::int64_t kFrame = 4;  // Isolates the callback failure's captured history.
    const crash::BreadcrumbScope context{crash::BreadcrumbThread::Render, kFrame};
    vkgl::GraphExecution execution;

    execution.add_pass({"throwing callback"});
    unsigned calls = 0;

    // The synchronous executor must contain even exceptions that do not derive from std::exception.
    const auto failed = execution.run([&](unsigned) {
        ++calls;
        throw 0;
    });
    CHECK(!failed);
    CHECK(failed.error().message.find("unknown exception") != std::string::npos);
    CHECK(calls == 1);
    CHECK(!execution.run([&](unsigned) { ++calls; }));
    CHECK(calls == 1);
    crash::Breadcrumbs::Snapshot history{};
    const auto count = crash::breadcrumbs().snapshot(history);

    CHECK(std::any_of(history.begin(), history.begin() + count, [](const auto& entry) {
        return entry.value == kFrame
               && std::string_view(entry.message) == "failed graph pass: throwing callback";
    }));
    CHECK(std::none_of(history.begin(), history.begin() + count, [](const auto& entry) {
        return entry.value == kFrame
               && std::string_view(entry.message) == "complete graph pass: throwing callback";
    }));
}

// Reads a packed colour whose arithmetic is independent of either synchronisation path.
void check_colour(unsigned buffer) {
    renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create(1, 1, error));
    CHECK(vkgl::copy_buffer_to_texture(buffer, target.colour_texture(), 1, 1));
    const auto pixels = target.read_rgba();

    // Each channel is the independently added synthetic inputs, normalized and packed to eight bits.
    for (std::size_t channel = 0; channel < kUniform.size(); ++channel) {
        CHECK(pixels[channel] == std::lround((kUniform[channel] + kTexels[channel]) * 255 / 16));
    }

    target.release();
}

// Sampling first must not prevent a later same-frame SSBO binding from acquiring stable storage.
void test_storage_promotion(Fixture& fixture) {
    vkgl::GraphExecution sampled;

    CHECK(sampled.read_buffer("sampled first", fixture.buffers[0], graph::Stage::ComputeShader));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, fixture.buffers[0]);
    vkgl::GraphExecution promoted;

    CHECK(promoted.import_buffer("promoted storage", fixture.buffers[0]));
}

// Checks that a copy one byte short of `pass`'s declared word, a declaration one byte short of
// the copy, and a copy one byte off are each refused. `source` is the declared word.
void check_wrong_copies_are_refused(
    vkgl::GraphExecution& execution,
    const graph::Pass& pass,
    const graph::BufferUse& source,
    graph::ImageHandle image
) {
    graph::CommandBuffer invalid;

    invalid
        .copy_buffer_to_image(source.buffer, {source.range.offset, source.range.size - 1}, image);
    CHECK(!execution.add_pass(pass, invalid));  // Wrong declaration.
    auto short_pass = pass;

    --short_pass.buffers.front().range.size;
    CHECK(!execution.add_pass(short_pass, std::move(invalid)));  // Declared but too small.
    graph::CommandBuffer misaligned;

    misaligned
        .copy_buffer_to_image(source.buffer, {source.range.offset + 1, source.range.size}, image);
    CHECK(!execution.add_pass(pass, std::move(misaligned)));
}

// Typed graph copies retain a ring view's byte offset and may run only inside a declared transfer callback.
void test_graph_copy_range() {
    constexpr std::array<std::uint32_t, 2> kSource{0xDEADBEEFu, 0xF0C08040u};
    unsigned buffer = 0;

    glGenBuffers(1, &buffer);
    glBindBuffer(wgl::GL_UNIFORM_BUFFER, buffer);
    glBufferData(wgl::GL_UNIFORM_BUFFER, sizeof(kSource), kSource.data(), GL_STREAM_DRAW);
    renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create(1, 1, error));
    vkgl::GraphExecution execution;
    auto source = execution.read_buffer("copy view", buffer, graph::Stage::Transfer);

    const auto image = execution.import_image(
        "copy target", target.colour_texture(), vkgl::InitialContents::Discard
    );
    CHECK(source && image);

    // A failed import is already a failed check; there is nothing to copy.
    if (!source || !image) {
        return;
    }

    source->range.offset += sizeof(std::uint32_t);
    source->range.size = sizeof(std::uint32_t);
    graph::CommandBuffer commands;

    commands.copy_buffer_to_image(source->buffer, source->range, *image);
    const graph::Pass pass{
        "copy exact word",
        {{*image,
          {},
          {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination}}},
        {*source}
    };
    check_wrong_copies_are_refused(execution, pass, *source, *image);
    CHECK(execution.add_pass(pass, std::move(commands)));
    execution.add_pass(
        {"sample copied word",
         {{*image,
           {},
           {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled}}},
         {},
         graph::PassKind::Export}
    );
    const auto copied = execution.run();

    CHECK(copied);
    const auto pixels = target.read_rgba();
    const auto expected = std::bit_cast<std::array<std::uint8_t, 4>>(kSource[1]);

    CHECK(std::equal(pixels.begin(), pixels.end(), expected.begin(), expected.end()));
    target.release();
    glDeleteBuffers(1, &buffer);
}

// The visibility kernel: each of three invocations writes 1 to its own storage word.
constexpr auto kVisibilityKernel = R"(#version 430 core
layout(local_size_x=1) in;
layout(std430,binding=11) writeonly buffer Output { uint words[3]; };
void main(){words[gl_GlobalInvocationID.x]=1u;}
)";

// Records a compute write of `bytes` of the buffer `name`, tracked for later shader reads. With
// `dispatch` the kernel runs and the bytes are exported to the fragment stage in the same graph;
// without it the callback records no work.
void record_visibility_write(unsigned name, graph::BufferRange bytes, bool dispatch) {
    vkgl::GraphExecution execution;

    const auto target = execution.import_buffer(
        "visibility destination",
        name,
        vkgl::InitialContents::Discard,
        vkgl::BufferVisibility::TrackShaderReads
    );
    CHECK(target);

    // A failed import is already a failed check; there is nothing to write.
    if (!target) {
        return;
    }

    execution.add_pass(
        {"write visibility bytes",
         {},
         {{*target,
           bytes,
           {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer}}}}
    );

    // Only a dispatched write is exported to the fragment stage in the same graph.
    if (dispatch) {
        execution.add_pass(
            {"publish visibility bytes",
             {},
             {{*target,
               bytes,
               {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Buffer}}},
             graph::PassKind::Export}
        );
    }

    // Called by the run on this thread while it records the write pass.
    const auto work = [dispatch](unsigned) {
        // Without a dispatch the callback records no work for the declared write.
        if (dispatch) {
            glDispatchCompute(3, 1, 1);
        }
    };
    CHECK(execution.run(work));
}

// Returns the barriers a later graph needs before `stages` read `bytes` of the buffer `name`.
std::uint64_t visibility_barriers(unsigned name, graph::BufferRange bytes, graph::Stage stages) {
    vkgl::GraphExecution execution;
    const auto target = execution.import_buffer("visibility read", name);

    CHECK(target);

    // A failed import is already a failed check; there is nothing to read.
    if (!target) {
        return 0;
    }

    execution.add_pass(
        {"read visibility bytes",
         {},
         {{*target, bytes, {stages, graph::Access::Read, graph::Layout::Buffer}}},
         graph::PassKind::Export}
    );
    const auto before = vkgl::submission_counters().barriers;

    CHECK(execution.run());

    return vkgl::submission_counters().barriers - before;
}

// Checks that a buffer write is made visible once to each later reading stage, per byte range.
void test_buffer_visibility_across_scopes() {
    constexpr auto kFragment = graph::Stage::FragmentShader;
    constexpr auto kCompute = graph::Stage::ComputeShader;
    constexpr graph::BufferRange kWhole{0, 12};
    constexpr graph::BufferRange kMiddle{4, 4};
    unsigned name = 0;

    glGenBuffers(1, &name);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, name);
    glBufferData(GL_SHADER_STORAGE_BUFFER, kWhole.size, nullptr, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, name);
    renderer::Shader shader;
    std::string error;

    CHECK(shader.build_compute("visibility writer", kVisibilityKernel, error));
    shader.use();
    record_visibility_write(name, kWhole, true);
    CHECK(visibility_barriers(name, kWhole, kFragment) == 0);
    CHECK(visibility_barriers(name, kWhole, kCompute) == 1);
    CHECK(visibility_barriers(name, kWhole, kCompute | kFragment) == 0);

    // Even a callback that records no work invalidates its declared write range conservatively.
    record_visibility_write(name, kMiddle, false);
    CHECK(visibility_barriers(name, {0, 4}, kFragment) == 0);
    CHECK(visibility_barriers(name, {8, 4}, kFragment) == 0);
    CHECK(visibility_barriers(name, kMiddle, kFragment) == 1);
    CHECK(visibility_barriers(name, kMiddle, kFragment) == 0);
    glDeleteBuffers(1, &name);
}

// Shared upload allocations retain disjoint graph ranges and produce the expected GPU arithmetic.
void test_reflected_reads(Fixture& fixture) {
    const auto& buffers = fixture.buffers;
    auto& shader = fixture.shader;
    vkgl::GraphExecution execution;

    const auto uniforms =
        execution.read_buffer("uniforms", buffers[0], graph::Stage::ComputeShader);
    const auto texels = execution.read_buffer("texels", buffers[1], graph::Stage::ComputeShader);

    CHECK(uniforms && texels);
    CHECK(uniforms->buffer.index == texels->buffer.index);
    CHECK(uniforms->range.offset != texels->range.offset);
    const auto output =
        execution.import_buffer("result", buffers[2], vkgl::InitialContents::Discard);
    CHECK(output.has_value());
    graph::Pass pass{
        "add inputs",
        {},
        {{*output,
          {0, sizeof(unsigned)},
          {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer}}}
    };
    CHECK(execution.capture_compute_reads(pass).has_value());
    execution.add_pass(std::move(pass));
    execution.add_pass(
        {"copy result",
         {},
         {{*output,
           {0, sizeof(unsigned)},
           {graph::Stage::Transfer, graph::Access::Read, graph::Layout::Buffer}}},
         graph::PassKind::Export}
    );
    CHECK(execution
              .run([&](unsigned) {
                  shader.use();
                  glDispatchCompute(1, 1, 1);
              })
              .has_value());
    check_colour(buffers[2]);
}

// Early lighting and water opt into capturing the immutable probe lookup as a storage read.
void test_reflected_storage_read(Fixture& fixture) {
    constexpr auto kStorageKernel = R"(#version 430 core
layout(local_size_x=1) in;
layout(std140) uniform Inputs { vec4 parameters; };
layout(std430,binding=10) readonly buffer Lookup { vec4 values[]; };
layout(std430,binding=11) writeonly buffer Output { uint colour; };
void main(){colour=packUnorm4x8((parameters+values[0])/16.0);}
)";
    renderer::Shader shader;
    std::string error;
    CHECK(shader.build_compute("reflected storage read", kStorageKernel, error));
    shader.use();
    glUniformBlockBinding(shader.id(), glGetUniformBlockIndex(shader.id(), "Inputs"), 3);
    unsigned lookup = 0;
    glGenBuffers(1, &lookup);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, lookup);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(kTexels), kTexels.data(), GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, lookup);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, fixture.buffers[2]);
    const std::array outputs{enhanced::ComputeOutput{fixture.buffers[2], sizeof(unsigned)}};

    CHECK(
        enhanced::run_compute_graph(
            "read lookup",
            outputs,
            [] { glDispatchCompute(1, 1, 1); },
            error,
            enhanced::ComputeInputs::WithReadOnlyStorage
        )
    );
    check_colour(fixture.buffers[2]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, 0);
    glDeleteBuffers(1, &lookup);
    fixture.shader.use();
}
}  // namespace

// Keeps optional Vulkan setup and unexpected failures inside the regression executable.
int main() {
    // Setup and execution failures stay within the test process.
    try {
        test::GlContext context;
        std::string error;

        // Hosts without a Vulkan device cannot execute this GPU regression.
        if (!context.open(error) || !vkgl::active()) {
            return test::kSkip;
        }

        Fixture fixture;

        test_graph_rejects_invalid_output(fixture);
        test_dispatch_rejects_undeclared_output(fixture);
        test_dispatch_rejects_rebound_output(fixture);
        test_reflected_reads(fixture);
        test_reflected_storage_read(fixture);
        test_input_capture_is_atomic(fixture);
        test_attachment_aspects();
        test_callback_failure();
        test_storage_promotion(fixture);
        test_graph_copy_range();
        test_buffer_visibility_across_scopes();
        test_dispatch_resource_contract();
        CHECK(vkgl::submission_counters().validation_errors == 0);
        return test::result();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "graph compute: %s\n", failure.what());
        return 1;
    }
}
