// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Checks compatibility transfer contracts, draw batching and compute mip-chain sampling.
// The expected values are the colours each test clears or draws, and the graph's own rules: what
// a pass must declare, and when contents are defined.
#include <algorithm>
#include <array>
#include <cstdio>
#include <exception>
#include <functional>
#include <source_location>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/stats.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/settings/render_opt.h"
#include "renderer/textures/texture_filter.h"
#include "renderer/vulkan/diagnostics/frame_capture.h"
#include "renderer/vulkan/graph/graph_barriers.h"
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/graph/graph_immediate_work.h"
#include "renderer/vulkan/graph/graph_pipeline.h"
#include "renderer/vulkan/vkgl.h"
#include "tests/check.h"
#include "tests/graph_fixture.h"
#include "tests/renderer_gl_context.h"

namespace {
using namespace openrac;
using namespace gl;
namespace graph = renderer::graph;

// Clears all of `target` to `colour`, with no scissor or colour mask in the way.
void clear_target(const renderer::FrameBuffer& target, std::array<float, 4> colour) {
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, target.width(), target.height());
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(colour[0], colour[1], colour[2], colour[3]);
    glClear(GL_COLOR_BUFFER_BIT);
}

// Checks that every pixel of `target` is `colour`, and prints the first one that is not.
void check_pixels(
    const renderer::FrameBuffer& target,
    std::array<std::uint8_t, 4> colour,
    std::source_location caller = std::source_location::current()
) {
    const auto pixels = target.read_rgba();

    CHECK(pixels.size() == static_cast<std::size_t>(target.width() * target.height()) * 4);

    std::size_t offset = 0;

    // Each pixel's four bytes in turn, up to the first wrong one.
    while (offset + 4 <= pixels.size()
           && std::equal(colour.begin(), colour.end(), pixels.begin() + offset)) {
        offset += 4;
    }

    // Every pixel is right.
    if (offset + 4 > pixels.size()) {
        return;
    }

    // One wrong pixel is named; the rest would only repeat it.
    std::fprintf(
        stderr,
        "%s:%u: pixel %zu was (%u, %u, %u, %u), expected (%u, %u, %u, %u)\n",
        caller.function_name(),
        caller.line(),
        offset / 4,
        pixels[offset],
        pixels[offset + 1],
        pixels[offset + 2],
        pixels[offset + 3],
        colour[0],
        colour[1],
        colour[2],
        colour[3]
    );
    CHECK(false);
}

// Checks that `record` is refused with an error naming the graph when no pass is open.
void check_requires_pass(const std::function<void()>& record) {
    bool rejected = false;

    // The refusal is a logic_error; any other exception fails the test run.
    try {
        record();
    } catch (const std::logic_error& error) {
        rejected = std::string_view(error.what()).find("graph") != std::string_view::npos;
    }

    CHECK(rejected);
}

// Checks that a colour blit from `source` into the multisampled `target` gives the expected pixels
// and is captured in the frame graph.
void check_multisample_blit(
    test::GlContext& context,
    const renderer::FrameBuffer& source,
    const renderer::FrameBuffer& target
) {
    CHECK(vkgl::capture_frame_graph());
    clear_target(source, {1, 0, 0, 1});
    clear_target(target, {0, 0, 1, 1});
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source.id());
    glBlitFramebuffer(0, 0, 2, 2, 0, 0, 2, 2, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    const auto pixels = target.read_rgba();

    constexpr std::array<std::uint8_t, 16> kRow{
        255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255
    };
    std::vector<std::uint8_t> expected(kRow.begin(), kRow.end());

    expected.insert(expected.end(), kRow.begin(), kRow.end());
    CHECK(pixels == expected);
    target.blit_to(0, 64, 64);
    context.window().swap();
    const auto description = vkgl::frame_graph_description();

    CHECK(
        description
        && description->find("work blit colour into multisample attachment") != std::string::npos
    );
}

// A first partial copy initializes the pixels outside its rectangle even under discard poisoning.
void check_partial_copy_into_multisample(const renderer::FrameBuffer& source) {
    renderer::FrameBuffer fresh;
    std::string error;
    std::vector<std::uint8_t> expected;

    CHECK(fresh.create(4, 2, error, 4));
    CHECK(vkgl::test_poison_discards(true));
    const auto partial_copy = [&] {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source.id());
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fresh.id());
        glBlitFramebuffer(0, 0, 2, 2, 0, 0, 2, 2, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    };
    constexpr std::array<std::uint8_t, 16> kFirstCopyRow{
        255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0
    };
    expected.assign(kFirstCopyRow.begin(), kFirstCopyRow.end());
    expected.insert(expected.end(), kFirstCopyRow.begin(), kFirstCopyRow.end());
    namespace native = vkgl::detail;
    const auto* attachment = native::target_of(fresh.id()).colour;

    CHECK(attachment && !native::image_contents_defined(*attachment, {graph::Aspect::Colour}));
    partial_copy();
    CHECK(fresh.read_rgba() == expected);

    glBindFramebuffer(GL_FRAMEBUFFER, fresh.id());
    const GLenum colour = GL_COLOR_ATTACHMENT0;

    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &colour);
    partial_copy();
    CHECK(fresh.read_rgba() == expected);
    CHECK(vkgl::test_poison_discards(false));
}

// Checks that a colour blit into a multisampled target is captured and gives the expected pixels.
void test_multisample_colour_blit(test::GlContext& context) {
    // A device with no multisampling has nothing to test here.
    if (renderer::FrameBuffer::max_samples() < 2) {
        return;
    }

    renderer::FrameBuffer source;
    renderer::FrameBuffer target;
    std::string error;

    CHECK(source.create_colour(2, 2, error));
    CHECK(target.create(4, 2, error, 4));
    check_multisample_blit(context, source, target);
    check_partial_copy_into_multisample(source);
}

// Adds a pass `name` to `execution` that copies all of `from` into `to`.
void add_full_copy(
    vkgl::GraphExecution& execution,
    const char* name,
    graph::ImageHandle from,
    graph::ImageHandle to,
    bool cull_if_unused = false
) {
    graph::CommandBuffer commands;

    commands.transfer_image(from, to, graph::Aspect::Colour, graph::ImageTransferKind::Copy);
    auto pass = commands.declarations(name);

    pass.cull_if_unused = cull_if_unused;
    CHECK(execution.add_pass(std::move(pass), std::move(commands)));
}

// Runs an exported copy from `source` into `output` that may be culled, then a later reader of
// `output` that is culled when `cull_reader` is set; `read` is set when the reader runs.
void run_export_and_reader(
    const renderer::FrameBuffer& source,
    const renderer::FrameBuffer& output,
    bool cull_reader,
    bool& read
) {
    vkgl::GraphExecution producer;
    const auto from = producer.import_image("source", source.colour_texture()).value();
    const auto to = producer.import_image("output", output.colour_texture()).value();

    add_full_copy(producer, "optional producer", from, to, true);
    graph::ImageUse sample{
        to, {}, {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled}
    };
    sample.continuation = true;
    producer.add_pass({"export output", {sample}, {}, graph::PassKind::Export});
    CHECK(producer.run());

    vkgl::GraphExecution consumer;

    sample.image = consumer.import_image("output", output.colour_texture()).value();
    sample.continuation = false;
    graph::Pass pass{"later reader", {sample}};

    pass.cull_if_unused = cull_reader;
    consumer.add_pass(std::move(pass));
    CHECK(consumer.run_prepared([&] { read = true; }));
}

// Checks that an exported producer runs whether or not its later reader is culled.
void test_culled_export_consumer() {
    renderer::FrameBuffer source;
    renderer::FrameBuffer output;
    std::string error;

    CHECK(source.create_colour(4, 4, error));
    CHECK(output.create_colour(4, 4, error));

    // Once with a reader that always runs, once with one that may be culled.
    for (const bool cull_reader : {false, true}) {
        clear_target(source, {1, 0, 0, 1});
        clear_target(output, {0, 0, 1, 1});
        bool read = false;

        const auto chained = renderer::run_surface_chain([&] {
            run_export_and_reader(source, output, cull_reader, read);
        });
        CHECK(chained);
        CHECK(read == !cull_reader);
        check_pixels(output, {255, 0, 0, 255});
    }
}

// Checks that a copy exported as a transfer source leaves its image in the transfer source layout.
void test_transfer_export_keeps_producer() {
    renderer::FrameBuffer source;
    renderer::FrameBuffer output;
    std::string error;

    CHECK(source.create_colour(4, 4, error));
    CHECK(output.create_colour(4, 4, error));
    clear_target(source, {1, 0, 0, 1});
    clear_target(output, {0, 0, 1, 1});

    const auto chained = renderer::run_surface_chain([&] {
        vkgl::GraphExecution producer;
        const auto from = producer.import_image("source", source.colour_texture()).value();
        const auto to = producer.import_image("output", output.colour_texture()).value();
        add_full_copy(producer, "optional producer", from, to, true);
        producer.add_pass(
            {"export transfer source",
             {{to,
               {},
               {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}}},
             {},
             graph::PassKind::Export}
        );
        CHECK(producer.run());
    });
    CHECK(chained);
    const auto& image = vkgl::detail::g->textures.find(output.colour_texture())->image;

    CHECK(image->layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    check_pixels(output, {255, 0, 0, 255});
}

// The size of the transient-reuse test's images.
constexpr std::array kReuseExtent{512, 512};

// What the transient-reuse cases carry from one to the next.
struct TransientRun {
    std::uint64_t tick = 0;   // The stats frame last begun.
    double shared_bytes = 0;  // The transient bytes of one shared slot, once measured.
};

// Checks the transient image bytes of the closed stats `frame`: disjoint lifetimes measure one
// shared slot, kept in `shared_bytes`, and overlapping ones need twice that.
void check_transient_bytes(const stats::Frame& frame, bool overlap, double& shared_bytes) {
    const auto bytes = std::ranges::find_if(frame.gauges, [](const auto& item) {
        return item.first == "graph transient image bytes";
    });
    CHECK(bytes != frame.gauges.end());

    // A missing gauge has already failed the check above.
    if (bytes == frame.gauges.end()) {
        return;
    }

    // Overlapping lifetimes need twice the bytes of the shared slot measured before.
    if (overlap) {
        CHECK(shared_bytes > 0 && bytes->second == 2 * shared_bytes);
        std::printf(
            "Transient backing allocation bytes: %.0f -> %.0f with reuse\n",
            bytes->second,
            shared_bytes
        );
    } else {
        // Disjoint lifetimes: the bytes of one shared slot, kept for the next case.
        shared_bytes = bytes->second;
    }
}

// Runs one transient-reuse case: red into `first` and blue (or red again, when the lifetimes
// `overlap`) into a second output through two temporaries, of one size when `same_extent`.
void run_transient_case(
    const renderer::FrameBuffer& red,
    const renderer::FrameBuffer& first,
    bool overlap,
    bool same_extent,
    TransientRun& run
) {
    const auto second_extent = same_extent ? kReuseExtent : std::array{128, 256};

    renderer::FrameBuffer blue;
    renderer::FrameBuffer second;
    std::string error;

    CHECK(blue.create_colour(second_extent[0], second_extent[1], error));
    CHECK(second.create_colour(second_extent[0], second_extent[1], error));
    clear_target(blue, {0, 0, 1, 1});
    vkgl::GraphExecution execution;
    const auto r = execution.import_image("red", red.colour_texture()).value();
    const auto b = execution.import_image("blue", blue.colour_texture()).value();
    const auto dst1 = execution.import_image("first output", first.colour_texture()).value();
    const auto dst2 = execution.import_image("second output", second.colour_texture()).value();

    // Register in the opposite order to prove placement follows pass order.
    const auto temp2 = execution.create_transient_colour("second temporary", second_extent).value();
    const auto temp1 = execution.create_transient_colour("first temporary", kReuseExtent).value();

    CHECK(temp1 != temp2);
    const auto before = vkgl::submission_counters().texture_creations;

    add_full_copy(execution, "write first temporary", r, temp1);
    add_full_copy(execution, "read first temporary", temp1, dst1);
    add_full_copy(execution, "write second temporary", overlap ? temp1 : b, temp2);
    graph::CommandBuffer blit;

    blit.blit(temp2, dst2, {{}, second_extent, {}, second_extent});
    auto pass = blit.declarations("read second temporary");

    CHECK(execution.add_pass(std::move(pass), std::move(blit)));
    CHECK(vkgl::submission_counters().texture_creations == before);
    CHECK(execution.run());
    CHECK(
        vkgl::submission_counters().texture_creations - before
        == (overlap || !same_extent ? 2u : 1u)
    );
    stats::begin_frame(stats::FrameKind::Tick, ++run.tick);
    const auto* measured = stats::history(0);

    CHECK(measured);

    // The bytes are compared only between the two cases of one size.
    if (measured && same_extent) {
        check_transient_bytes(*measured, overlap, run.shared_bytes);
    }

    check_pixels(first, {255, 0, 0, 255});
    check_pixels(
        second,
        overlap ? std::array<std::uint8_t, 4>{255, 0, 0, 255}
                : std::array<std::uint8_t, 4>{0, 0, 255, 255}
    );
}

// Two disjoint lifetimes reuse one device image; a copy between them needs two at its boundary.
void test_transient_colour_reuse() {
    renderer::FrameBuffer red;
    renderer::FrameBuffer first;
    std::string error;

    // The two targets every case shares.
    for (auto* target : {&red, &first}) {
        CHECK(target->create_colour(kReuseExtent[0], kReuseExtent[1], error));
    }

    clear_target(red, {1, 0, 0, 1});
    stats::set_enabled(stats::Client::Dump, true);
    TransientRun run;

    stats::begin_frame(stats::FrameKind::Tick, run.tick);

    // Disjoint lifetimes, overlapping ones, then disjoint ones of different sizes.
    for (const auto& [overlap, same_extent] :
         {std::pair{false, true}, std::pair{true, true}, std::pair{false, false}}) {
        run_transient_case(red, first, overlap, same_extent, run);
    }

    stats::set_enabled(stats::Client::Dump, false);
}

// Undefined contents cannot escape through a reused slot, and dead work allocates nothing.
void test_transient_colour_validation() {
    constexpr std::array kExtent{7, 5};

    renderer::FrameBuffer source;
    renderer::FrameBuffer output;
    std::string error;

    CHECK(source.create_colour(kExtent[0], kExtent[1], error));
    CHECK(output.create_colour(kExtent[0], kExtent[1], error));
    clear_target(source, {1, 0, 0, 1});
    clear_target(output, {0, 0, 1, 1});
    const auto before = vkgl::submission_counters().texture_creations;
    vkgl::GraphExecution invalid;
    const auto unwritten = invalid.create_transient_colour("unwritten", kExtent).value();
    const auto destination = invalid.import_image("output", output.colour_texture()).value();

    add_full_copy(invalid, "read before initialization", unwritten, destination);
    CHECK(!invalid.run());
    check_pixels(output, {0, 0, 255, 255});

    vkgl::GraphExecution exported;
    const auto external = exported.import_image("source", source.colour_texture()).value();
    const auto temporary = exported.create_transient_colour("graph-local", kExtent).value();

    add_full_copy(exported, "initialize graph-local image", external, temporary);
    exported.add_pass(
        {"export transient",
         {{temporary,
           {},
           {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled}}},
         {},
         graph::PassKind::Export}
    );
    CHECK(!exported.run());

    vkgl::GraphExecution dead;
    const auto input = dead.import_image("source", source.colour_texture()).value();
    const auto unused = dead.create_transient_colour("unused", kExtent).value();
    graph::CommandBuffer commands;

    commands.transfer_image(input, unused, graph::Aspect::Colour, graph::ImageTransferKind::Copy);
    auto pass = commands.declarations("dead copy");

    pass.cull_if_unused = true;
    CHECK(dead.add_pass(std::move(pass), std::move(commands)));
    CHECK(dead.run());
    CHECK(vkgl::submission_counters().texture_creations == before);
}

// Copies all of `source` into `destination`'s texture with GL, as the transfer tests record it.
void copy_whole(const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source.id());
    glBindTexture(GL_TEXTURE_2D, destination.colour_texture());
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 4, 4);
}

// Checks that a scope with only an unrelated pass refuses the copy and names the declaration.
void check_copy_in_an_unrelated_scope(
    const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination
) {
    vkgl::GraphExecution empty;
    graph::Pass unrelated{"no transfer resources"};

    unrelated.execution = graph::Stage::ComputeShader;
    empty.add_pass(std::move(unrelated));
    const auto undeclared = empty.run([&](unsigned) { copy_whole(source, destination); });

    CHECK(!undeclared);

    // The refusal names the missing declaration.
    if (!undeclared) {
        CHECK(undeclared.error().message.find("declaration") != std::string::npos);
    }

    check_pixels(destination, {0, 0, 255, 255});
}

// Importing an allocation alone does not declare permission to write it.
void check_copy_with_no_declared_write(
    const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination
) {
    vkgl::GraphExecution missing_write;
    const auto read = missing_write.import_image("source", source.colour_texture());

    CHECK(read);
    CHECK(missing_write.import_image("unused destination", destination.colour_texture()));
    missing_write.add_pass(
        {"missing transfer write",
         {{*read,
           {},
           {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}}}}
    );
    CHECK(!missing_write.run([&](unsigned) { copy_whole(source, destination); }));
    check_pixels(destination, {0, 0, 255, 255});
}

// Checks that a source declared for compute sampling cannot be the copy's transfer source.
void check_copy_from_the_wrong_stage(
    const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination
) {
    vkgl::GraphExecution wrong_stage;

    const auto sampled = wrong_stage.read_image(
        "sampled source", source.colour_texture(), graph::Stage::ComputeShader
    );
    const auto written = wrong_stage.import_image("destination", destination.colour_texture());

    CHECK(sampled && written);
    wrong_stage.add_pass(
        {"wrong transfer source state",
         {*sampled,
          {*written,
           {},
           {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination}}}}
    );
    CHECK(!wrong_stage.run([&](unsigned) { copy_whole(source, destination); }));
    check_pixels(destination, {0, 0, 255, 255});
}

// A declared source and destination must still execute the ordinary GL copy.
void check_declared_copy(
    const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination
) {
    vkgl::GraphExecution valid;
    const auto from = valid.import_image("source", source.colour_texture());

    const auto to = valid.import_image(
        "destination", destination.colour_texture(), vkgl::InitialContents::Discard
    );
    CHECK(from && to);
    valid.add_pass(
        {"declared transfer",
         {{*from, {}, {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}},
          {*to,
           {},
           {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination}}}}
    );
    CHECK(valid.run([&](unsigned) { copy_whole(source, destination); }));
    check_pixels(destination, {255, 0, 0, 255});
}

// A surrounding work scope is not permission to copy resources it never declared.
void test_transfer_declarations() {
    renderer::FrameBuffer source;
    renderer::FrameBuffer destination;
    std::string error;

    CHECK(source.create_colour(4, 4, error));
    CHECK(destination.create_colour(4, 4, error));
    clear_target(source, {1, 0, 0, 1});
    clear_target(destination, {0, 0, 1, 1});
    check_copy_in_an_unrelated_scope(source, destination);
    check_copy_with_no_declared_write(source, destination);
    check_copy_from_the_wrong_stage(source, destination);
    check_declared_copy(source, destination);
}

// Checks that an upload from a buffer is refused when its declared range is too short.
void test_transfer_buffer_range() {
    renderer::FrameBuffer destination;
    std::string error;

    CHECK(destination.create_colour(2, 2, error));
    clear_target(destination, {0, 0, 1, 1});
    unsigned buffer = 0;

    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    const std::array<unsigned, 4> words{0xff0000ff, 0xff0000ff, 0xff0000ff, 0xff0000ff};

    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(words), words.data(), GL_DYNAMIC_DRAW);
    vkgl::GraphExecution execution;
    auto source = execution.read_buffer("upload", buffer, graph::Stage::Transfer);
    const auto image = execution.import_image("destination", destination.colour_texture());

    CHECK(source && image);
    source->range.size = sizeof(unsigned);
    execution.add_pass(
        {"short upload declaration",
         {{*image,
           {},
           {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination}}},
         {*source}}
    );
    const auto result = execution.run([&](unsigned) {
        CHECK(vkgl::copy_buffer_to_texture(buffer, destination.colour_texture(), 2, 2));
    });
    CHECK(!result);

    // The refusal names the buffer access.
    if (!result) {
        CHECK(result.error().message.find("buffer access") != std::string::npos);
    }

    check_pixels(destination, {0, 0, 255, 255});
    glDeleteBuffers(1, &buffer);
}

// Read-only geometry must preserve one native attachment pass across repeated draws.
void test_repeated_vertex_reads(bool resident) {
    renderer::FrameBuffer target;
    renderer::Shader shader;
    std::string error;

    CHECK(target.create_colour(4, 4, error));
    CHECK(shader.build(
        "immediate vertex reads",
        R"(#version 410 core
layout(location=0) in vec2 position;
void main(){gl_Position=vec4(position,0,1);}
)",
        R"(#version 410 core
layout(location=0) out vec4 result;
void main(){result=vec4(0,1,0,1);}
)",
        error
    ));
    unsigned array = 0;
    unsigned buffer = 0;

    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    std::vector<float> vertices(resident ? 32 * 1024 : 6);
    const float triangle[]{-1, -1, 3, -1, -1, 3};

    std::copy(std::begin(triangle), std::end(triangle), vertices.begin());
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(vertices.size() * sizeof(float)),
        vertices.data(),
        resident ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW
    );
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    shader.use();
    clear_target(target, {0, 0, 0, 1});
    check_requires_pass([] { glDrawArrays(GL_TRIANGLES, 0, 3); });
    const auto before = vkgl::submission_counters();

    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto first = vkgl::submission_counters();

    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto second = vkgl::submission_counters();

    CHECK(second.barriers == first.barriers);
    glFinish();
    CHECK(vkgl::submission_counters().render_passes - before.render_passes == 1);
    check_pixels(target, {0, 255, 0, 255});
    glDeleteBuffers(1, &buffer);
    glDeleteVertexArrays(1, &array);
}

// Blits the stencil alone from `source` into `destination`.
void blit_stencil(const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source.id());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, destination.id());
    glBlitFramebuffer(0, 0, 4, 4, 0, 0, 4, 4, GL_STENCIL_BUFFER_BIT, GL_NEAREST);
}

// Discards the depth of `source` (with `samples` samples) and blits its stencil, then checks that
// a read of the discarded depth is refused.
void copy_stencil_after_discard(
    const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination, int samples
) {
    glBindFramebuffer(GL_FRAMEBUFFER, source.id());
    constexpr GLenum kDepth = GL_DEPTH_ATTACHMENT;

    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kDepth);

    // A multisampled source also gets stencil clears after the discard, depth test off and on.
    if (samples > 1) {
        // A stencil clear in an open pass must leave discarded depth undefined.
        glClearStencil(7);
        glClear(GL_STENCIL_BUFFER_BIT);
        glEnable(GL_DEPTH_TEST);
        glClear(GL_STENCIL_BUFFER_BIT);
        glDisable(GL_DEPTH_TEST);
    }

    blit_stencil(source, destination);
    vkgl::GraphExecution execution;

    const auto from =
        execution.import_attachment("discarded depth", source.id(), graph::Aspect::Depth);
    CHECK(from);
    execution.add_pass(
        {"read discarded depth",
         {{*from,
           {graph::Aspect::Depth},
           {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}}}}
    );
    CHECK(!execution.run([](unsigned) {}));
}

// Copies or resolves the stencil of `source` into `destination` in a scope that declares it.
void copy_stencil(const renderer::FrameBuffer& source, const renderer::FrameBuffer& destination) {
    vkgl::GraphExecution execution;

    const auto from =
        execution.import_attachment("stencil source", source.id(), graph::Aspect::Depth);
    const auto to =
        execution.import_attachment("stencil destination", destination.id(), graph::Aspect::Depth);
    CHECK(from && to);
    const bool resolve = source.samples() > 1;

    const auto stages =
        resolve ? graph::Stage::DepthTests | graph::Stage::ColourOutput : graph::Stage::Transfer;
    execution.add_pass(
        {"stencil-only transfer",
         {{*from,
           {graph::Aspect::Stencil},
           {stages,
            graph::Access::Read,
            resolve ? graph::Layout::DepthAttachment : graph::Layout::TransferSource}},
          {*to,
           {graph::Aspect::Stencil},
           {stages,
            graph::Access::Write,
            resolve ? graph::Layout::DepthAttachment : graph::Layout::TransferDestination}}}}
    );
    CHECK(execution.run([&](unsigned) { blit_stencil(source, destination); }));
}

// Checks that `destination` holds the copied stencil and still its own depth, by a draw that
// passes only there.
void check_stencil_kept_depth(const renderer::FrameBuffer& destination) {
    renderer::Shader shader;
    std::string error;

    CHECK(shader.build(
        "stencil copy reader",
        R"(#version 410 core
void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0.,1.);}
)",
        R"(#version 410 core
out vec4 result;
void main(){result=vec4(0,1,0,1);}
)",
        error
    ));
    clear_target(destination, {0, 0, 0, 1});
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);  // .5 passes only if the destination kept its original .75 depth.
    glDepthMask(GL_FALSE);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 7, 0xff);
    glStencilMask(0);
    glStencilOpSeparate(GL_FRONT_AND_BACK, GL_KEEP, GL_KEEP, GL_KEEP);
    unsigned array = 0;

    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
    shader.use();
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    check_pixels(destination, {0, 255, 0, 255});
    glDeleteVertexArrays(1, &array);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
}

// Stencil-only copies/resolves must leave depth unchanged, including combined allocations.
void test_stencil_only_copy(int samples, bool discard_depth = false) {
    renderer::FrameBuffer source;
    renderer::FrameBuffer destination;
    std::string error;

    CHECK(source.create(4, 4, error, samples));
    CHECK(destination.create(4, 4, error));
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);

    // Different depth and stencil in each, so a copy of the wrong aspect shows.
    for (const auto& entry : {std::pair{source.id(), 7}, std::pair{destination.id(), 3}}) {
        glBindFramebuffer(GL_FRAMEBUFFER, entry.first);
        glClearDepth(entry.second == 7 ? .25 : .75);
        glClearStencil(entry.second);
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }

    // With the source's depth discarded, the stencil copy must still not read or write depth.
    if (discard_depth) {
        copy_stencil_after_discard(source, destination, samples);
    } else {
        // Otherwise the declared copy or resolve must run.
        copy_stencil(source, destination);
    }

    check_stencil_kept_depth(destination);
}

// Checks that a compute shader's read of a texture's mip chain is captured and samples mip one.
void test_compute_mip_chain() {
    renderer::Shader shader;
    renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create_colour(1, 1, error));
    CHECK(shader.build_compute(
        "compute samples mip one",
        R"(#version 430 core
layout(local_size_x=1) in;
uniform sampler2D tex_T0;
layout(std430,binding=11) writeonly buffer Output {uint colour;};
void main(){colour=packUnorm4x8(textureLod(tex_T0,vec2(.5),1.0));}
)",
        error
    ));
    unsigned texture = 0;
    unsigned buffer = 0;

    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const std::array<std::uint8_t, 16> base{
        0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255
    };
    const std::array<std::uint8_t, 4> mip{255, 0, 0, 255};

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, base.data());
    glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, mip.data());
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(unsigned), nullptr, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, buffer);
    shader.use();
    vkgl::GraphExecution capture;
    graph::Pass pass{"mip-chain input"};

    CHECK(capture.capture_compute_reads(pass));
    CHECK(pass.images.size() == 1 && pass.images[0].range.mip_count == 2);
    check_requires_pass([] { glDispatchCompute(1, 1, 1); });
    openrac::test::graph_dispatch(glDispatchCompute, 1, 1, 1);
    CHECK(vkgl::copy_buffer_to_texture(buffer, target.colour_texture(), 1, 1));
    check_pixels(target, mip);
    glDeleteBuffers(1, &buffer);
    glDeleteTextures(1, &texture);
}

// Checks that a colour exported to fragment sampling can be sampled in compute in a later scope.
void test_single_mip_visibility_between_shader_stages() {
    renderer::FrameBuffer source;
    renderer::FrameBuffer target;
    renderer::Shader shader;
    std::string error;

    CHECK(source.create_colour(1, 1, error));
    CHECK(target.create_colour(1, 1, error));
    CHECK(shader.build_compute(
        "sample a previously exported colour",
        R"(#version 430 core
layout(local_size_x=1) in;
uniform sampler2D tex_T0;
layout(std430,binding=11) writeonly buffer Output {uint colour;};
void main(){colour=packUnorm4x8(texelFetch(tex_T0,ivec2(0),0));}
)",
        error
    ));
    unsigned buffer = 0;

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source.colour_texture());
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(unsigned), nullptr, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, buffer);
    shader.use();
    clear_target(source, {1, 0, 0, 1});

    vkgl::GraphExecution graphics;
    const auto image = graphics.import_image("single-mip colour", source.colour_texture()).value();

    graphics.add_pass(
        {"export colour to fragment sampling",
         {{image, {}, {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled}}},
         {},
         graph::PassKind::Export}
    );
    CHECK(graphics.run());

    vkgl::GraphExecution compute;

    const auto output =
        compute.import_buffer("colour output", buffer, vkgl::InitialContents::Discard).value();
    graph::Pass pass{"sample the same colour in compute"};

    pass.execution = graph::Stage::ComputeShader;
    pass.buffers.push_back(
        {output,
         {0, sizeof(unsigned)},
         {pass.execution, graph::Access::Write, graph::Layout::Buffer}}
    );
    CHECK(compute.capture_compute_reads(pass));
    compute.add_pass(std::move(pass));
    CHECK(compute.run([](unsigned) { glDispatchCompute(1, 1, 1); }));
    CHECK(vkgl::copy_buffer_to_texture(buffer, target.colour_texture(), 1, 1));
    check_pixels(target, {255, 0, 0, 255});
    glDeleteBuffers(1, &buffer);
}

// Checks that two unrelated images' barriers are batched: one with synchronization2, two without.
void test_independent_image_barriers() {
    renderer::FrameBuffer sampled;
    renderer::FrameBuffer copied;
    std::string error;

    CHECK(sampled.create_colour(4, 4, error));
    CHECK(copied.create_colour(4, 4, error));
    clear_target(sampled, {1, 0, 0, 1});
    clear_target(copied, {0, 1, 0, 1});

    VkPhysicalDeviceVulkan13Features features13{};
    VkPhysicalDeviceFeatures2 features{};

    features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &features13;
    vkGetPhysicalDeviceFeatures2(
        static_cast<VkPhysicalDevice>(vkgl::native().physical_device), &features
    );

    vkgl::GraphExecution execution;
    const auto colour = execution.import_image("sampled colour", sampled.colour_texture()).value();
    const auto source = execution.import_image("copy source", copied.colour_texture()).value();

    execution.add_pass(
        {"export independent images",
         {{colour, {}, {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled}},
          {source,
           {},
           {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}}},
         {},
         graph::PassKind::Export}
    );
    const auto before = vkgl::submission_counters().barriers;

    CHECK(execution.run());
    CHECK(vkgl::submission_counters().barriers - before == (features13.synchronization2 ? 1 : 2));
    check_pixels(sampled, {255, 0, 0, 255});
    check_pixels(copied, {0, 255, 0, 255});
}

// The states and mips the mip-state tests declare: mip two is uploaded, mip one is not at first.
constexpr graph::State kMipSampled{
    graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled
};
constexpr graph::State kMipCopy{
    graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource
};
constexpr graph::State kMipWrite{
    graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination
};
constexpr graph::ImageRange kMipLast{graph::Aspect::Colour, 2};
constexpr graph::ImageRange kMipMissing{graph::Aspect::Colour, 1};

// Checks that a mip's transfer layout carries into the next scope with no new barrier.
void check_mip_layouts_carry_over(unsigned texture) {
    vkgl::GraphExecution first;
    const auto original = first.import_image("mip chain", texture).value();

    first.add_pass({"transfer mip two", {{original, kMipLast, kMipCopy}}});
    CHECK(first.run([](unsigned) {}));

    vkgl::GraphExecution next;
    const auto imported = next.import_image("mip chain", texture).value();

    next.add_pass(
        {"reuse both layouts", {{imported, {}, kMipSampled}, {imported, kMipLast, kMipCopy}}}
    );
    const auto before = vkgl::submission_counters().barriers;

    CHECK(next.run([](unsigned) {}));
    CHECK(vkgl::submission_counters().barriers == before);
}

// Returns whether a scope may sample mip one of `texture`.
bool sample_mip_one(unsigned texture) {
    vkgl::GraphExecution scope;
    const auto image = scope.import_image("mip chain", texture).value();

    scope.add_pass({"sample mip one", {{image, kMipMissing, kMipSampled}}});
    return static_cast<bool>(scope.run([](unsigned) {}));
}

// Checks that mip one can be sampled only once an upload has covered all of it.
void check_partial_mip_uploads(unsigned texture) {
    const std::array<std::uint8_t, 16> texels{};

    CHECK(!sample_mip_one(texture));
    glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    CHECK(!sample_mip_one(texture));
    glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    CHECK(sample_mip_one(texture));
}

// Checks that an interrupted update of mip one leaves it unwritten.
void check_interrupted_mip_update(unsigned texture) {
    vkgl::GraphExecution failed;
    const auto target = failed.import_image("mip chain", texture).value();

    failed.add_pass({"interrupted mip update", {{target, kMipMissing, kMipWrite}}});
    CHECK(!failed.run([&](unsigned) {
        namespace native = vkgl::detail;
        auto& image = *native::g->textures.find(texture)->image;
        native::GraphImmediateWork::clear_image(
            native::frame().main, image, {VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 0, 1}, {}
        );
        throw std::runtime_error("incomplete update");
    }));
    CHECK(!sample_mip_one(texture));
}

// Checks that invalidating the base mip makes it unwritten and leaves mip two as it was.
void check_invalidated_base_mip(unsigned texture) {
    unsigned framebuffer = 0;

    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    constexpr GLenum kColour = GL_COLOR_ATTACHMENT0;

    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kColour);
    vkgl::GraphExecution invalidated;
    const auto after_discard = invalidated.import_image("mip chain", texture).value();

    invalidated.add_pass({"sample invalidated base", {{after_discard, {}, kMipSampled}}});
    CHECK(!invalidated.run([](unsigned) {}));
    vkgl::GraphExecution other_mip;
    const auto preserved = other_mip.import_image("mip chain", texture).value();

    other_mip.add_pass({"read unaffected mip", {{preserved, kMipLast, kMipCopy}}});
    CHECK(other_mip.run([](unsigned) {}));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &framebuffer);
}

// Checks that each mip's layout and defined contents carry over from one scope to the next.
void test_mip_state_between_scopes() {
    unsigned texture = 0;

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    const std::array<std::uint8_t, 64> base{};
    const std::array<std::uint8_t, 16> texels{};

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, base.data());
    glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    check_mip_layouts_carry_over(texture);
    check_partial_mip_uploads(texture);
    check_interrupted_mip_update(texture);
    check_invalidated_base_mip(texture);
    glDeleteTextures(1, &texture);
}

// Returns whether a pass may sample `texture`: false when its contents are not all written.
bool can_sample_colour(unsigned texture) {
    vkgl::GraphExecution scope;
    const auto image = scope.import_image("colour texture", texture).value();

    scope.add_pass(
        {"sample colour texture",
         {{image, {}, {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled}}}}
    );
    const auto result = scope.run([](unsigned) {});

    // The only refusal expected is the read of unwritten contents.
    if (!result) {
        CHECK(result.error().message.find("read of unwritten contents") != std::string::npos);
    }

    return static_cast<bool>(result);
}

// Uploads all of the bound 4 by 4 texture, so its contents are defined.
void upload_full_image() {
    constexpr std::array<std::uint8_t, 64> kPixels{};

    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, kPixels.data());
}

// Checks a copy of one texel from `source` into `texture`, declared `partial` or whole, with the
// texture's other `contents` kept or discarded.
void check_one_texel_copy(
    const renderer::FrameBuffer& source,
    unsigned texture,
    bool partial,
    vkgl::InitialContents contents
) {
    // Contents to discard must be defined first, so the discard is what undefines them.
    if (contents == vkgl::InitialContents::Discard) {
        upload_full_image();
        CHECK(can_sample_colour(texture));
    }

    vkgl::GraphExecution execution;
    const auto from = execution.import_image("source", source.colour_texture()).value();
    const auto to = execution.import_image("destination", texture, contents).value();

    execution.add_pass(
        {"copy one texel",
         {{from, {}, {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}},
          {to,
           {},
           {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination},
           graph::Load::None,
           graph::Store::Preserve,
           partial}}}
    );
    const auto result = execution.run([&](unsigned) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source.id());
        glBindTexture(GL_TEXTURE_2D, texture);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
    });
    CHECK(static_cast<bool>(result) == partial);

    // A full declaration of a one-texel copy is refused, and says why.
    if (!partial && !result) {
        CHECK(result.error().message.find("partial declaration") != std::string::npos);
    }

    CHECK(!can_sample_colour(texture));
}

// Checks that a copy of one texel needs a partial declaration, and keeps or discards the rest.
void test_partial_copy_contents() {
    renderer::FrameBuffer source;
    std::string error;

    CHECK(source.create_colour(4, 4, error));
    clear_target(source, {1, 0, 0, 1});
    unsigned texture = 0;

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    // A full declaration, then partial ones that keep or discard what the copy does not cover.
    for (const auto [partial, contents] :
         {std::pair{false, vkgl::InitialContents::Preserve},
          std::pair{true, vkgl::InitialContents::Preserve},
          std::pair{true, vkgl::InitialContents::Discard}}) {
        check_one_texel_copy(source, texture, partial, contents);
    }

    upload_full_image();
    CHECK(can_sample_colour(texture));
    glDeleteTextures(1, &texture);
}

// Checks that a discard in a pass the run never reaches leaves the contents defined.
void test_unreached_discard_preserves_contents() {
    renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create_colour(4, 4, error));
    clear_target(target, {0, 0, 1, 1});

    vkgl::GraphExecution execution;

    const auto image =
        execution
            .import_image("later output", target.colour_texture(), vkgl::InitialContents::Discard)
            .value();
    execution.add_pass({"interrupted work"});
    execution.add_pass(
        {"overwrite later output",
         {{image,
           {},
           {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination}}}}
    );
    const auto result =
        execution.run([](unsigned) { throw std::runtime_error("interrupted before overwrite"); });
    CHECK(!result && result.error().message == "interrupted before overwrite");
    CHECK(can_sample_colour(target.colour_texture()));
    check_pixels(target, {0, 0, 255, 255});
}

// The indirect draw the indirect tests record: three indices, one instance.
constexpr VkDrawIndexedIndirectCommand kIndirectDraw{3, 1, 0, 0, 0};

// Checks an indirect draw into `target` with the `index` buffer and the argument buffer `args`:
// it runs and draws green only when `declare` declares the arguments.
void check_indirect_draw(
    const renderer::FrameBuffer& target, unsigned index, unsigned args, bool declare
) {
    clear_target(target, {0, 0, 1, 1});
    vkgl::GraphExecution execution;

    const auto colour =
        execution.import_attachment("colour", target.id(), graph::Aspect::Colour).value();
    graph::Pass pass{
        "indirect draw",
        {{colour,
          {},
          {graph::Stage::ColourOutput, graph::Access::ReadWrite, graph::Layout::ColourAttachment},
          graph::Load::Preserve}}
    };
    pass.buffers.push_back(
        execution.read_buffer("indices", index, graph::Stage::VertexInput).value()
    );

    // The draw's arguments are read at the indirect stage.
    if (declare) {
        const auto command = execution.import_buffer("draw arguments", args).value();

        pass.buffers.push_back(
            {command,
             {0, sizeof(kIndirectDraw)},
             {graph::Stage::DrawIndirect, graph::Access::Read, graph::Layout::Buffer}}
        );
    }

    execution.add_pass(std::move(pass));
    const auto result =
        execution.run([&](unsigned) { CHECK(vkgl::draw_indexed_indirect(args, 3)); });
    CHECK(static_cast<bool>(result) == declare);
    check_pixels(
        target,
        declare ? std::array<std::uint8_t, 4>{0, 255, 0, 255}
                : std::array<std::uint8_t, 4>{0, 0, 255, 255}
    );
}

// Checks that an indirect draw runs only when its argument buffer is declared.
void test_indirect_requires_arguments() {
    renderer::FrameBuffer target;
    renderer::Shader shader;
    std::string error;

    CHECK(target.create_colour(4, 4, error));
    CHECK(shader.build(
        "indirect declarations",
        R"(#version 410 core
void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0.,1.);})",
        R"(#version 410 core
out vec4 result;
void main(){result=vec4(0,1,0,1);})",
        error
    ));
    shader.use();
    unsigned array = 0;
    unsigned index = 0;
    unsigned args = 0;

    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
    glGenBuffers(1, &index);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index);
    constexpr std::array<unsigned, 3> kIndices{0, 1, 2};

    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(kIndices), kIndices.data(), GL_STATIC_DRAW);
    glGenBuffers(1, &args);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, args);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(kIndirectDraw), &kIndirectDraw, GL_DYNAMIC_DRAW);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    // Once without the argument buffer declared, then with it.
    for (const bool declare : {false, true}) {
        check_indirect_draw(target, index, args, declare);
    }

    glDeleteBuffers(1, &index);
    glDeleteBuffers(1, &args);
    glDeleteVertexArrays(1, &array);
}

// Checks that an output's contents stay defined after a stored, discarded or interrupted write.
void test_attachment_validity_between_scopes() {
    renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create_colour(4, 4, error));

    // A kept write, a discarded write, and a kept write that throws before it ends.
    for (const auto [store, fail] :
         {std::pair{graph::Store::Preserve, false},
          std::pair{graph::Store::Discard, false},
          std::pair{graph::Store::Preserve, true}}) {
        clear_target(target, {0, 0, 1, 1});
        CHECK(can_sample_colour(target.colour_texture()));
        vkgl::GraphExecution write;

        const auto image =
            write.import_attachment("output", target.id(), graph::Aspect::Colour).value();
        write.add_pass(
            {"update output",
             {{image,
               {},
               {graph::Stage::ColourOutput, graph::Access::Write, graph::Layout::ColourAttachment},
               graph::Load::Clear,
               store}}}
        );
        const auto recorded = write.run([&](unsigned) {
            clear_target(target, {1, 0, 0, 1});

            // An interrupted write: the run must fail and leave the output undefined.
            if (fail) {
                throw std::runtime_error("interrupted output");
            }
        });
        CHECK(static_cast<bool>(recorded) == !fail);
        CHECK(
            can_sample_colour(target.colour_texture()) == (!fail && store == graph::Store::Preserve)
        );
    }

    clear_target(target, {0, 1, 0, 1});
    CHECK(can_sample_colour(target.colour_texture()));
    check_pixels(target, {0, 255, 0, 255});
}

// Checks that a texture can be sampled only once an upload has covered all of it.
void test_single_mip_partial_upload() {
    unsigned texture = 0;

    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK(!can_sample_colour(texture));
    const std::array<std::uint8_t, 4> pixel{255, 0, 0, 255};

    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    CHECK(!can_sample_colour(texture));

    const std::array<std::uint8_t, 64> full{};

    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, full.data());
    CHECK(can_sample_colour(texture));
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    CHECK(can_sample_colour(texture));
    glDeleteTextures(1, &texture);
}

// Checks inside a pass that declared only the `base` mip: `base` may be sampled, `mip` is refused
// until its reads are prepared.
void check_material_mips(const vkgl::detail::Sampled& base, const vkgl::detail::Sampled& mip) {
    namespace native = vkgl::detail;

    native::validate_material_sampler(base);

    // The undeclared mip must be refused with a runtime_error.
    try {
        native::validate_material_sampler(mip);
        CHECK(false);
    } catch (const std::runtime_error& failure) {
        CHECK(
            std::string_view(failure.what()).find("undeclared image or range")
            != std::string_view::npos
        );
    }

    native::GraphImmediateWork::prepare_material_reads({&mip, 1});
    native::validate_material_sampler(mip);
}

// Checks that a material may sample only the mips its pass declared.
void test_bindless_material_range() {
    namespace native = vkgl::detail;
    unsigned texture = 0;

    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const std::array<std::uint8_t, 64> pixels{};

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    auto& image = *native::g->textures.find(texture)->image;
    const native::Sampled base{.image = &image, .range = {graph::Aspect::Colour}};
    const native::Sampled mip{.image = &image, .range = {graph::Aspect::Colour, 1}};

    constexpr graph::State kSampled{
        graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled
    };

    vkgl::GraphExecution execution;
    const auto handle = execution.import_image("material image", texture).value();

    execution.add_pass({"base material mip", {{handle, base.range, kSampled}}});
    const auto ran = execution.run([&](unsigned) { check_material_mips(base, mip); });

    CHECK(ran);

    vkgl::GraphExecution next;

    next.add_pass({"unrelated raster"});
    CHECK(!next.run([&](unsigned) { native::validate_material_sampler(mip); }));
    glDeleteTextures(1, &texture);
}

// Checks that the upscaled texture's sampler is used only once it is marked ready.
void test_inactive_material_sampler() {
    renderer::FrameBuffer output;
    renderer::Shader shader;
    std::string error;

    CHECK(output.create_colour(4, 4, error));
    CHECK(shader.build(
        "optional material sampler",
        R"(#version 410 core
layout(location=0) in mat4 model;
void main() {
    vec2 xy = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    gl_Position = vec4(xy + model[0][0] * 0.001, 0.0, 1.0);
}
)",
        R"(#version 410 core
uniform vec4 material_colour;
uniform sampler2D upscaled_texture_colours;
uniform int upscaled_texture_colours_ready;
layout(location=0) out vec4 result;
void main() {
    result = upscaled_texture_colours_ready == 0
        ? material_colour : texture(upscaled_texture_colours, vec2(0.5));
}
)",
        error
    ));
    unsigned texture = 0;
    unsigned vao = 0;

    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0 + renderer::kUpscaledTextureColoursUnit);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    clear_target(output, {0, 0, 0, 1});
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    shader.use();
    glUniform4f(shader.uniform("material_colour"), 1, 0, 0, 1);
    const int ready = shader.uniform("upscaled_texture_colours_ready");

    glUniform1i(ready, 0);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    check_pixels(output, {255, 0, 0, 255});

    const std::array<std::uint8_t, 4> blue{0, 0, 255, 255};

    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, blue.data());
    glBindFramebuffer(GL_FRAMEBUFFER, output.id());
    glUniform1i(ready, 1);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    check_pixels(output, blue);
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
}

// Checks that a material read of contents discarded earlier is refused.
void test_discarded_material_contents() {
    namespace native = vkgl::detail;
    renderer::FrameBuffer source;
    std::string error;

    CHECK(source.create_colour(2, 2, error));
    clear_target(source, {1, 0, 0, 1});
    auto& image = *native::g->textures.find(source.colour_texture())->image;
    const native::Sampled sample{.image = &image, .range = {graph::Aspect::Colour}};
    vkgl::GraphExecution execution;

    execution.add_pass({"material read across discard"});
    bool prepared = false;

    const auto result = execution.run([&](unsigned) {
        native::GraphImmediateWork::prepare_material_reads({&sample, 1});
        native::validate_material_sampler(sample);
        prepared = true;

        const GLenum discarded = GL_COLOR_ATTACHMENT0;
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &discarded);
        native::GraphImmediateWork::prepare_material_reads({&sample, 1});
    });
    CHECK(prepared);
    CHECK(!result);

    // The refusal names the unwritten contents.
    if (!result) {
        CHECK(result.error().message.find("unwritten contents") != std::string::npos);
    }
}

// Checks that a copy into an outside image sets its layout, and a copy of unwritten contents fails.
void test_external_view_copy() {
    namespace native = vkgl::detail;

    renderer::FrameBuffer source;
    renderer::FrameBuffer destination;
    std::string error;

    CHECK(source.create_colour(2, 2, error));
    CHECK(destination.create_colour(2, 2, error));
    clear_target(source, {0, 1, 0, 1});
    clear_target(destination, {1, 0, 0, 1});
    auto& external = *native::g->textures.find(destination.colour_texture())->image;
    constexpr auto kLayout = VK_IMAGE_LAYOUT_GENERAL;

    native::barrier(native::cmd_for(&external, true), external, kLayout);
    CHECK(vkgl::copy_to_image(source.colour_texture(), external.image, kLayout, 2, 2));
    CHECK(external.layout == kLayout);
    check_pixels(destination, {0, 255, 0, 255});

    renderer::FrameBuffer unwritten;

    CHECK(unwritten.create_colour(2, 2, error));
    native::barrier(native::cmd_for(&external, true), external, kLayout);
    CHECK(!vkgl::copy_to_image(unwritten.colour_texture(), external.image, kLayout, 2, 2));
    check_pixels(destination, {0, 255, 0, 255});
}

// The states the packed depth and stencil tests declare.
constexpr graph::State kPackedTransfer{
    graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource
};
constexpr graph::State kPackedDepthTest{
    graph::Stage::DepthTests, graph::Access::Read, graph::Layout::DepthReadOnly
};

// Returns whether a scope may read `range` of the packed `texture` as a transfer source.
bool read_packed(unsigned texture, graph::ImageRange range) {
    vkgl::GraphExecution scope;
    const auto handle = scope.import_image("packed image", texture).value();

    scope.add_pass({"read packed image", {{handle, range, kPackedTransfer}}});
    return static_cast<bool>(scope.run([](unsigned) {}));
}

// Checks that one pass cannot hold the `depth` and `stencil` of the packed `texture` in two
// layouts, and that passes in turn move each to its own, three barriers in all.
void check_packed_layouts(
    unsigned texture,
    const vkgl::detail::Image& image,
    const graph::ImageRange& depth,
    const graph::ImageRange& stencil
) {
    namespace native = vkgl::detail;
    vkgl::GraphExecution conflict;
    const auto conflicting = conflict.import_image("packed image", texture).value();

    conflict.add_pass(
        {"incompatible layouts",
         {{conflicting, depth, kPackedTransfer}, {conflicting, stencil, kPackedDepthTest}}}
    );
    CHECK(!conflict.run([](unsigned) {}));

    vkgl::GraphExecution scope;
    const auto handle = scope.import_image("packed image", texture).value();

    scope.add_pass({"depth copy", {{handle, depth, kPackedTransfer}}});
    scope.add_pass({"stencil test", {{handle, stencil, kPackedDepthTest}}});
    scope.add_pass({"depth copy again", {{handle, depth, kPackedTransfer}}});
    const auto before = vkgl::submission_counters().barriers;

    const auto ran = scope.run([&](unsigned pass) {
        // The second pass is the stencil test; the others copy depth.
        const auto expected = pass == 1 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                        : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        CHECK(native::image_has_layout(image, depth, expected));
    });

    CHECK(ran);
    CHECK(vkgl::submission_counters().barriers == before + 3);
}

// Checks the depth and stencil of one layer of a packed image as separate states with `layers`.
void test_packed_depth_stencil_state(unsigned layers) {
    namespace native = vkgl::detail;
    unsigned texture = 0;

    glGenTextures(1, &texture);
    native::prepare_frame();
    const auto image = native::make_image(
        native::format_of(GL_DEPTH24_STENCIL8), 4, 4, 1, VK_SAMPLE_COUNT_1_BIT, 0, layers
    );
    CHECK(image);
    native::g->textures.find(texture)->image = image;
    const unsigned layer = layers - 1;

    const auto clear = [&](VkImageAspectFlags aspect) {
        native::GraphImmediateWork::clear_image(
            native::cmd_for(image.get()), *image, {aspect, 0, 1, layer, 1}, {}, {0.5f, 5}
        );
    };
    clear(VK_IMAGE_ASPECT_DEPTH_BIT);
    const graph::ImageRange depth{graph::Aspect::Depth, 0, 1, layer};
    const graph::ImageRange stencil{graph::Aspect::Stencil, 0, 1, layer};

    // Only the last layer's depth is cleared, so a read of all layers' depth is refused.
    if (layers > 1) {
        CHECK(!read_packed(texture, {graph::Aspect::Depth}));
    }

    CHECK(!read_packed(texture, stencil));
    CHECK(read_packed(texture, depth));
    clear(VK_IMAGE_ASPECT_STENCIL_BIT);
    check_packed_layouts(texture, *image, depth, stencil);
    CHECK(read_packed(texture, stencil));
    glDeleteTextures(1, &texture);
}
}  // namespace

int main() {
    // A test that throws past its checks is a failure of the program, reported once.
    try {
        test::GlContext context;
        std::string error;

        // With no GL context or no Vulkan layer under it, the test is skipped.
        if (!context.open(error) || !vkgl::active()) {
            return test::kSkip;
        }

        check_requires_pass([] {
            vkgl::NativeCommandEncoder{VK_NULL_HANDLE}
                .copy_buffer(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr);
        });
        test_multisample_colour_blit(context);
        test_transfer_declarations();
        test_transient_colour_reuse();
        test_transient_colour_validation();
        test_culled_export_consumer();
        test_transfer_export_keeps_producer();
        test_transfer_buffer_range();
        test_repeated_vertex_reads(false);
        renderer::render_opt::set(renderer::render_opt::Opt::StaticBuffersDeviceLocal, true);
        renderer::render_opt::set(renderer::render_opt::Opt::StaticBuffersForceStaging, true);
        test_repeated_vertex_reads(true);
        renderer::render_opt::reset();
        test_stencil_only_copy(1);
        test_stencil_only_copy(4);
        test_stencil_only_copy(1, true);
        test_stencil_only_copy(4, true);
        test_compute_mip_chain();
        test_single_mip_visibility_between_shader_stages();
        test_independent_image_barriers();
        test_mip_state_between_scopes();
        test_packed_depth_stencil_state(1);
        test_packed_depth_stencil_state(2);
        test_attachment_validity_between_scopes();
        test_single_mip_partial_upload();
        test_bindless_material_range();
        test_inactive_material_sampler();
        test_discarded_material_contents();
        test_external_view_copy();
        test_partial_copy_contents();
        test_unreached_discard_preserves_contents();
        test_indirect_requires_arguments();
        CHECK(vkgl::submission_counters().validation_errors == 0);
        return test::result();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "immediate graph work: %s\n", error.what());
        return 1;
    }
}
