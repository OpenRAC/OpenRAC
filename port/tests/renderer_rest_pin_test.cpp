// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the rest of the renderer (polaris/ but direct/, textures/ and
// vulkan/), written before the refactor that splits its long functions and groups its state: the
// render graph's compiled plans, the frame's submission
// batches, the shadow sizes, the off-centre projection, the logo, the canvas's text and the
// overlay list's pictures and text; then, on a real device, the targets FrameBuffer makes, a
// Shader's moves, and the texture and program counts of the overlay. The expected values were copied
// from a run of the code as it is today (CODING_CONVENTIONS.md 20.4 and 24.2): they say what the
// code does, not what it should do. A value marked "pinned as found" looks wrong and is kept so a
// refactor that changes it is noticed. Floats from libm are rounded before they are hashed, so the
// pins hold on Linux and Windows.
//
// The first part needs no GPU. The rest is skipped (77) where no context can be made.

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "platform/window.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/graph/frame_context.h"
#include "polaris/core/graph/frame_graph.h"
#include "polaris/core/graph/submission.h"
#include "polaris/core/math.h"
#include "polaris/core/settings/shadow_settings.h"
#include "polaris/core/shader.h"
#include "polaris/features/ui/canvas.h"
#include "polaris/features/ui/logo.h"
#include "polaris/features/ui/overlay_list.h"
#include "polaris/gpu/stats.h"
#include "polaris/gpu/texture.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/renderer_gl_context.h"

namespace {

using namespace openrac::gl;
namespace graph = openrac::renderer::graph;
namespace ui = openrac::renderer::ui;
using openrac::renderer::Vec3;

// FNV-1a's 64-bit offset basis and prime, which the hashes of the pins use.
constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;
// GL's numbers for the enums the checks compare with, from the OpenGL headers.
constexpr GLenum kGlFramebufferComplete = 0x8CD5;
constexpr GLenum kGlDeleteStatus = 0x8B80;

// Returns the FNV-1a hash of `bytes`.
std::uint64_t fnv(std::span<const std::uint8_t> bytes) {
    std::uint64_t hash = kFnvOffset;

    // One byte at a time.
    for (const std::uint8_t byte : bytes) {
        hash = (hash ^ byte) * kFnvPrime;
    }

    return hash;
}

// Returns the hash of a string's bytes as 16 hex digits.
std::string text_hash(std::string_view text) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(text.data());

    return std::format("{:016x}", fnv({bytes, text.size()}));
}

// Returns the hash of `bytes` as 16 hex digits.
std::string bytes_hash(std::span<const std::uint8_t> bytes) {
    return std::format("{:016x}", fnv(bytes));
}

// Checks `got` against the pinned text; on a mismatch prints what the code gave between markers,
// so it can be compared or pinned again.
void pin(const char* name, const std::string& got, std::string_view expected) {
    // A mismatch is a failure, with the text the code gave.
    if (got != expected) {
        std::fprintf(stderr, "pin %s differs\n", name);
        std::printf("@@PIN %s\n%s@@END\n", name, got.c_str());
        ++openrac::test::failures();
    }
}

// ---- No GPU ----

// The resource states the graph tests declare: compute writes and reads, sampling, colour output,
// and buffer writes and reads.
constexpr graph::State kWrite{
    graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::General
};
constexpr graph::State kRead{
    graph::Stage::ComputeShader, graph::Access::Read, graph::Layout::General
};
constexpr graph::State kSample{
    graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled
};
constexpr graph::State kColour{
    graph::Stage::ColourOutput, graph::Access::Write, graph::Layout::ColourAttachment
};
constexpr graph::State kBufferWrite{
    graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer
};
constexpr graph::State kBufferRead{
    graph::Stage::ComputeShader, graph::Access::Read, graph::Layout::Buffer
};

// Returns a compiled plan's description, or its error.
std::string plan_text(const graph::Graph& builder) {
    const auto plan = builder.compile();

    // A refused graph is pinned by its message.
    if (!plan) {
        return "error: " + plan.error().message + "\n";
    }

    return plan->describe();
}

// A graph of images with mips and layers, buffers written in parts, readers and an export.
std::string mixed_graph() {
    graph::Graph builder;
    const graph::ImageRange base{graph::Aspect::Colour, 0, 1};
    const graph::ImageRange mip1{graph::Aspect::Colour, 1, 1};

    const auto chain =
        builder
            .import_image(
                "chain", {{1, 0}, 3, 2, graph::Aspect::Colour, {}, false, {{base, {kSample, true}}}}
            )
            .value();
    const auto target = builder.import_image("target", {{2, 0}}).value();
    const auto buffer = builder.import_buffer("buffer", {{3, 0}, 64}).value();

    builder.add_pass({"mip down", {{chain, base, kSample}, {chain, mip1, kWrite}}});
    builder.add_pass({"fill", {}, {{buffer, {0, 32}, kBufferWrite}}});
    builder.add_pass({"fill tail", {}, {{buffer, {32, 32}, kBufferWrite}}});
    builder.add_pass(
        {"draw", {{chain, mip1, kSample}, {target, {}, kColour}}, {{buffer, {16, 32}, kBufferRead}}}
    );
    builder.add_pass({"read back", {{target, {}, kRead}}});
    builder.add_pass({"export", {{target, {}, kSample}}, {}, graph::PassKind::Export});
    builder.add_pass({"unused", {}, {{buffer, {0, 8}, kBufferRead}}});

    return plan_text(builder);
}

// One image of a frame of two graphs: the writer, or the reader that enters over an opaque
// boundary; its passes recorded into `frame`.
void record_shared_image(graph::FrameContext& frame, bool writer) {
    graph::Graph builder;
    const graph::ImageRange top{graph::Aspect::Colour, 0, 1};

    const auto shared = builder
                            .import_image(
                                "shared",
                                {{9, 0},
                                 2,
                                 1,
                                 graph::Aspect::Colour,
                                 writer ? graph::State{} : kSample,
                                 !writer,
                                 {}}
                            )
                            .value();

    builder.add_pass(
        {writer ? "producer" : "consumer", {{shared, top, writer ? kColour : kSample}}}
    );

    // The writer exports what it drew.
    if (writer) {
        builder.add_pass(
            {"producer export", {{shared, top, kSample}}, {}, graph::PassKind::Export}
        );
    }

    const auto plan = builder.compile(graph::DeclarationRetention::Retain).value();

    // Each pass recorded in order.
    for (unsigned index = 0; index < plan.passes.size(); ++index) {
        const auto entry =
            !writer && index == 0 ? graph::FrameEntry::Opaque : graph::FrameEntry::Declared;
        const auto recorded = frame.record(plan, index, entry);

        CHECK(recorded && frame.complete(plan, index, *recorded));
    }
}

// Returns the plans a cache gives for the same graph twice, then for another import.
std::string cached_plans() {
    std::string got;
    graph::PlanCache cache;

    // Twice the same, then another key.
    for (const std::uint64_t key : {5u, 5u, 6u}) {
        graph::Graph builder;
        const auto texture = builder.import_image("cached", {{key, 0}, 1, 1}).value();

        builder.add_pass({"write", {{texture, {}, kWrite}}});
        builder.add_pass({"read", {{texture, {}, kRead}}});

        const auto plan = cache.compile(builder);

        got += plan ? (*plan)->describe() : "error: " + plan.error().message + "\n";
    }

    return got;
}

// Graphs compiled, through a cache and with an opaque boundary between two of them.
void test_graph_plans() {
    std::string got = mixed_graph();

    // A read of what nothing wrote is refused.
    graph::Graph unwritten;
    const auto image = unwritten.import_image("blank", {{4, 0}}).value();

    unwritten.add_pass({"read", {{image, {}, kRead}}});
    got += plan_text(unwritten);
    got += cached_plans();

    // A frame of two graphs, the second entered over an opaque boundary.
    graph::FrameContext frame;

    record_shared_image(frame, true);
    record_shared_image(frame, false);

    const auto whole = frame.compile();

    got += whole ? whole->describe() : "error: " + whole.error().message + "\n";

    pin("graph plans", std::format("{} {}\n", got.size(), text_hash(got)), R"(1697 03b7755cbdcb0609
)");
}

// Returns one submission batch as text: its commands, waits and signals.
std::string batch_text(const graph::SubmissionBatchView& batch) {
    std::string got = " [";

    // The commands in run order.
    for (const auto command : batch.commands) {
        got += std::format("c{} ", command);
    }

    // The waits, with their stages.
    for (const auto wait : batch.waits) {
        got += std::format("w{}/{:x} ", wait.semaphore, static_cast<unsigned>(wait.stages));
    }

    // The signals.
    for (const auto signal : batch.signals) {
        got += std::format("s{} ", signal);
    }

    return got + "]";
}

// The frame's submission plans for each mix of streams.
void test_submission_plans() {
    std::string got;
    const graph::PresentImage image{20, 2, 11};

    // Each mix of upload, present, acquired and presentation, as the bits of `mix`.
    for (unsigned mix = 0; mix < 16; ++mix) {
        const std::uint64_t upload = (mix & 8u) != 0 ? 1 : 0;
        const std::uint64_t present = (mix & 4u) != 0 ? 3 : 0;
        const std::uint64_t acquired = (mix & 2u) != 0 ? 10 : 0;
        const bool presents = (mix & 1u) != 0;

        const auto plan = graph::FrameSubmissionPlan::compile(
            upload,
            2,
            present,
            acquired,
            presents ? image.ready : 0,
            presents ? std::optional{image} : std::nullopt
        );

        got += std::format("{} {} {} {}:", upload, present, acquired, presents);

        // A refused mix by its message.
        if (!plan) {
            got += " error " + plan.error().message + "\n";
            continue;
        }

        // Each batch's lists.
        for (std::size_t i = 0; i < plan->batch_count(); ++i) {
            got += batch_text(plan->batch(i));
        }

        got += "\n";
    }

    pin("submission plans",
        got,
        R"(0 0 0 false: error frame submission has a missing or repeated command stream
0 0 0 true: error frame submission has a missing or repeated command stream
0 0 10 false: error frame submission has a missing or repeated command stream
0 0 10 true: error frame submission has a missing or repeated command stream
0 3 0 false: error frame submission has a missing or repeated command stream
0 3 0 true: error frame submission has a missing or repeated command stream
0 3 10 false: error frame submission has a missing or repeated command stream
0 3 10 true: error frame submission has a missing or repeated command stream
1 0 0 false: [c1 c2 ]
1 0 0 true: [c1 c2 s11 ]
1 0 10 false: [c1 c2 w10/ffffffff ]
1 0 10 true: [c1 c2 w10/ffffffff s11 ]
1 3 0 false: [c1 c2 c3 ]
1 3 0 true: [c1 c2 c3 s11 ]
1 3 10 false: [c1 c2 ] [c3 w10/1 ]
1 3 10 true: [c1 c2 ] [c3 w10/1 s11 ]
)");
}

// The shadow sizes at each quality, and the off-centre projection, rounded.
void test_shadow_sizes_and_projection() {
    using openrac::renderer::ShadowQuality;
    std::string got;

    // Each quality the settings have.
    for (const ShadowQuality quality :
         {ShadowQuality::Low, ShadowQuality::Medium, ShadowQuality::High}) {
        got += std::format(
            "{} {} ",
            openrac::renderer::shadow_resolution_divisor(quality),
            openrac::renderer::hero_shadow_resolution(quality)
        );
    }

    got += "\n";

    const auto m = openrac::renderer::perspective_off_centre_reversed(
        -0.8f, 0.7f, 0.6f, -0.65f, 0.1f, 1000.0f
    );

    // The matrix's values, rounded.
    for (const float value : m) {
        got += std::format("{:.4f} ", value);
    }

    got += "\n";
    pin("shadow sizes and projection", got, R"(4 256 2 512 1 512 
1.0684 0.0000 0.0000 0.0000 0.0000 1.3847 0.0000 0.0000 -0.1001 -0.0527 1.0002 -1.0000 0.0000 0.0000 0.2000 0.0000 
)");
}

// The logo at a few heights, with and without its name; the canvas's text.
void test_logo_and_canvas() {
    std::string got;

    // A few heights, the mark alone and the whole.
    for (const int height : {2, 16, 60, 121}) {
        // Each height without and with the name.
        for (const bool with_name : {false, true}) {
            const auto mask = ui::logo::draw(height, with_name);

            got += std::format(
                "logo {} {} {}x{} name {} {}\n",
                height,
                with_name,
                mask.width,
                mask.height,
                mask.name_x,
                bytes_hash(mask.alpha)
            );
        }
    }

    ui::Canvas canvas(96, 40, ui::rgba(10, 20, 30));

    // Text at each size, a line the font lacks a letter of, and off the edge.
    got += std::format(
        "text {} {} {} {}\n",
        canvas.draw_text(1, 1, "Ratchet & Clank 0123", ui::rgba(255, 200, 0), 1),
        canvas.draw_text(-3, 10, "Qwark?{}", ui::rgba(0, 255, 0, 128), 2),
        canvas.draw_text(40, 30, "\xc3\xa9t\xc3\xa9", ui::rgba(255, 255, 255), 9),
        canvas.draw_text(90, 38, "edge", ui::rgba(255, 0, 0), 3)
    );
    got += "canvas " + bytes_hash(canvas.pixels()) + "\n";
    pin("logo and canvas", got, R"(logo 2 false 0x0 name 0 cbf29ce484222325
logo 2 true 0x0 name 0 cbf29ce484222325
logo 16 false 20x16 name 20 44272149901592bc
logo 16 true 56x16 name 19 4e47ec1a73ba96c4
logo 60 false 75x60 name 75 54613cbbf99e5cef
logo 60 true 222x60 name 74 a7055fc13c0ef7e3
logo 121 false 151x121 name 151 7951a760f1ca22ba
logo 121 true 453x121 name 151 1dcdf8ba70c9fce4
text 121 93 280 162
canvas 1cbb5b11a7242cde
)");
}

// The overlay list's pictures and text: the vertices, rounded, and the batches.
void test_overlay_list() {
    ui::OverlayList list;

    list.begin(16.0f / 9.0f);
    list.text(0.1f, 0.1f, 0.05f, 0xFFCC00FFu, "Hello, Ratchet");
    list.image(3, 0.5f, 0.5f, 0.2f, 0.1f, 0.0f, 0xFFFFFFFFu);
    list.image(3, 0.5f, 0.5f, 0.2f, 0.1f, 0.7f, 0x80FF80C0u);
    CHECK(list.set_blend(1));
    list.image(4, 0.2f, 0.8f, 0.3f, 0.3f, -2.0f, 0xFFFFFFFFu);
    list.image(0, 0.2f, 0.8f, 0.3f, 0.3f, 0.0f, 0xFFFFFFFFu);
    list.image(5, 0.2f, 0.8f, 0.0f, 0.3f, 0.0f, 0xFFFFFFFFu);
    list.text(0.9f, 0.9f, 0.1f, 0x00FF00FFu, "\xc3\xa9 x");

    std::string vertices;

    // Each vertex, rounded.
    for (const ui::OverlayVertex& v : list.vertices()) {
        vertices += std::format(
            "{:.4f} {:.4f} {:.4f} {:.4f} {} {} {} {}\n",
            v.x,
            v.y,
            v.u,
            v.v,
            v.rgba[0],
            v.rgba[1],
            v.rgba[2],
            v.rgba[3]
        );
    }

    std::string got = std::format("{} {}\n", list.vertices().size(), text_hash(vertices));

    // Each batch.
    for (const ui::OverlayBatch& batch : list.batches()) {
        got += std::format(
            "{} {} {} {}\n",
            batch.first,
            batch.count,
            static_cast<unsigned>(batch.blend),
            batch.image
        );
    }

    pin("overlay list", got, R"(792 f5460538c233c4ce
0 696 0 0
696 12 0 3
708 6 1 4
714 78 1 0
)");
}

// ---- On the device ----

// The options of one FrameBuffer::create call.
struct TargetCase {
    int samples;         // Samples asked for.
    bool texture_depth;  // A sampleable depth.
    bool float_colour;   // Half float colour.
};

// Returns the target FrameBuffer makes for `c` as a line: whether it was made, its error, status
// and parts.
std::string framebuffer_line(const TargetCase& c) {
    openrac::renderer::FrameBuffer frame;
    std::string error;
    const bool made = frame.create(16, 8, error, c.samples, c.texture_depth, c.float_colour);
    GLenum status = 0;

    // A made target is bound to ask its status.
    if (made) {
        glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
        status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    }

    std::string got = std::format(
        "{} {} {}: {} '{}' {} multi {} float {} colour {} depth {} resolve {} {}x{}\n",
        c.samples,
        c.texture_depth,
        c.float_colour,
        made,
        error,
        status == kGlFramebufferComplete,
        frame.samples() > 1,
        frame.float_colour(),
        frame.colour_texture() != 0,
        frame.depth_texture() != 0,
        frame.resolve_target() != 0,
        frame.width(),
        frame.height()
    );

    frame.release();

    return got;
}

// The targets FrameBuffer makes, by their options.
void test_framebuffers() {
    std::string got;

    // Plain, sampled depth, half floats, multisampled, and the refused mix.
    for (const TargetCase& c : std::initializer_list<TargetCase>{
             {1, false, false},
             {1, true, false},
             {1, false, true},
             {4, false, false},
             {4, true, false}
         }) {
        got += framebuffer_line(c);
    }

    // A colour-only and a depth-only target, cleared and read.
    openrac::renderer::FrameBuffer colour;
    openrac::renderer::FrameBuffer depth;
    std::string error;

    got += std::format(
        "colour {} depth {} '{}'\n",
        colour.create_colour(4, 2, error),
        depth.create_depth(4, 2, error),
        error
    );
    glBindFramebuffer(GL_FRAMEBUFFER, colour.id());
    glClearColor(0.25f, 0.5f, 1.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    got += "read " + bytes_hash(colour.read_rgba())
           + std::format(" depth colour {}\n", depth.colour_texture());
    colour.release();
    depth.release();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    pin("framebuffers",
        got,
        R"(1 false false: true '' true multi false float false colour true depth false resolve false 16x8
1 true false: true '' true multi false float false colour true depth true resolve false 16x8
1 false true: true '' true multi false float true colour true depth false resolve false 16x8
4 false false: true '' true multi true float false colour true depth false resolve true 16x8
4 true false: false 'sampleable depth requires a single-sample target' false multi false float false colour false depth false resolve false 0x0
colour true depth true ''
read b2f141e8ef0f7365 depth colour 0
)");
}

// A triangle over the whole frame, in one colour.
constexpr const char* kVertex = R"(#version 410 core
void main() {
    vec2 corner = vec2(float((gl_VertexID & 1) * 4) - 1.0, float((gl_VertexID & 2) * 2) - 1.0);
    gl_Position = vec4(corner, 0.0, 1.0);
}
)";
// The fragment stage: the uniform tint everywhere.
constexpr const char* kFragment = R"(#version 410 core
uniform vec4 tint;
out vec4 colour;
void main() {
    colour = tint;
}
)";

// Whether `program` names a program GL still has: asking about one it does not have is an error.
bool program_alive(GLuint program) {
    GLint deleted = 0;

    // Drain any error left before the question.
    while (glGetError() != 0) {
    }

    glGetProgramiv(program, kGlDeleteStatus, &deleted);

    return glGetError() == 0;
}

// A Shader's moves: what each side holds after, and whether the program a moved-into shader held
// is still alive.
void test_shader_moves() {
    using openrac::renderer::Shader;
    Shader first;
    Shader second;
    std::string error;

    CHECK(first.build("pin first", kVertex, kFragment, error));
    CHECK(second.build("pin second", kVertex, kFragment, error));

    const unsigned first_id = first.id();
    const unsigned second_id = second.id();
    const int tint = second.uniform("tint");
    Shader moved(std::move(second));

    std::string got = std::format(
        "constructed: {} {} tint {}\n",
        moved.id() == second_id,
        second.id(),  // NOLINT(bugprone-use-after-move): the moved-from state is what is pinned
        moved.uniform("tint") == tint
    );

    // Pinned as found: the move assignment takes the other's program without freeing the one it
    // held (shader.h says so), so first_id stays alive until someone deletes it.
    first = std::move(moved);
    got += std::format(
        "assigned: {} {} old alive {}\n",
        first.id() == second_id,
        moved.id(),  // NOLINT(bugprone-use-after-move): the moved-from state is what is pinned
        program_alive(first_id)
    );

    // Moving into itself keeps the program.
    Shader& alias = first;

    first = std::move(alias);
    got += std::format("self: {}\n", first.id() == second_id);

    // A failed build keeps the program held before.
    const bool failed =
        first.build("pin broken", kVertex, "#version 410 core\nvoid main() { x; }\n", error);

    got += std::format(
        "broken: {} kept {} error named {}\n",
        failed,
        first.id() == second_id,
        error.find("pin broken") != std::string::npos
    );
    glDeleteProgram(first_id);
    first.release();
    // Pinned as found: GL still answers for the released program's name afterwards.
    got += std::format("released: {} {}\n", first.id(), program_alive(second_id));
    pin("shader moves", got, R"(constructed: true 0 tint true
assigned: true 0 old alive true
self: true
broken: false kept true error named true
released: 0 true
)");
}

// Returns how the overlay counts three textures as they are made and freed.
std::string texture_counts() {
    namespace gpu = openrac::renderer::gpu;
    const auto before = gpu::stats::textures();
    std::array<gpu::Texture, 3> textures;
    const std::vector<std::uint8_t> texels(std::size_t{64} * 32 * 4);
    const auto image = [&texels](gpu::Texture& texture, int width, int height, gpu::Filter filter) {
        texture.write(width, height, texels, filter);
    };

    image(textures[0], 16, 8, gpu::Filter::Linear);
    image(textures[1], 32, 32, gpu::Filter::Smooth);
    image(textures[1], 64, 32, gpu::Filter::Smooth);

    // The third one, given no picture, is not counted. The smaller copies take a third more.
    const auto made = gpu::stats::textures();

    for (gpu::Texture& texture : textures) {
        texture.release();
    }

    const auto freed = gpu::stats::textures();

    return std::format(
        "textures +{} +{} then +{} +{}\n",
        made.count - before.count,
        made.bytes - before.bytes,
        freed.count - before.count,
        freed.bytes - before.bytes
    );
}

// A fragment stage no other test here builds, so its program is linked afresh.
constexpr const char* kStatsFragment = R"(#version 410 core
out vec4 colour;
void main() {
    colour = vec4(0.125, 0.25, 0.5, 1.0);
}
)";

// Returns the overlay's entry for `program` as a line, or nothing when it lists none.
std::string program_line(unsigned program) {
    std::string got;

    // Only the entry of `program`.
    for (const auto& entry : openrac::renderer::gpu::stats::programs()) {
        // The others are not of this test.
        if (entry.id == program) {
            got += std::format(
                "program '{}' binds {} files '{}' '{}'\n",
                entry.name,
                entry.binds,
                entry.vertex_file,
                entry.fragment_file
            );
        }
    }

    return got;
}

// The textures counted as they are made and freed, and a program's binds.
void test_stats() {
    std::string got = texture_counts();
    openrac::renderer::Shader shader;
    std::string error;

    CHECK(shader.build("pin stats", kVertex, kStatsFragment, error));
    // One use after another counts once.
    openrac::renderer::gpu::stats::reset_binds();
    shader.use();
    shader.use();
    got += program_line(shader.id());
    shader.release();
    pin("stats", got, R"(textures +2 +11434 then +0 +0
program 'pin stats' binds 1 files '' ''
)");
}

// Runs the pins that need no GPU, then opens a context and runs the rest; stdout is unbuffered so a
// crash keeps what was printed.
int run_tests() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    test_graph_plans();
    test_submission_plans();
    test_shadow_sizes_and_projection();
    test_logo_and_canvas();
    test_overlay_list();

    openrac::test::GlContext context;
    std::string error;

    // The rest needs a context.
    if (!context.open(error, 64, 64)) {
        std::printf("SKIP: no graphics context: %s\n", error.c_str());
        return openrac::test::failures() != 0 ? openrac::test::result() : openrac::test::kSkip;
    }

    test_framebuffers();
    test_shader_moves();
    test_stats();

    return openrac::test::result();
}

}  // namespace

// Runs the tests; an exception from any of them fails the program with its message.
int main() {
    // A throw from a pin or an allocation becomes a failed test, not a crash.
    try {
        return run_tests();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "renderer_rest_pin: %s\n", failure.what());
        return 1;
    } catch (...) {
        std::fputs("renderer_rest_pin: unknown exception\n", stderr);
        return 1;
    }
}
