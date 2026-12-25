// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The OpenGL backend (polaris/backends/opengl) drawing for real: each check draws a small picture and reads
// it back. Run with "es" it asks for OpenGL ES, else for the desktop's OpenGL. Exits with 77, which
// CTest counts as skipped, where the machine has no such context.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include "check.h"
#include "common/stats.h"
#include "polaris/backends/opengl/numbers.h"
#include "polaris/backends/opengl/opengl.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/texel_buffer.h"
#include "polaris/gpu/vertex_inputs.h"

namespace {

using namespace openrac::renderer::gpu;

constexpr int kSize = 8;
constexpr Rect kAll{0, 0, kSize, kSize};

using Colour = std::array<std::uint8_t, 4>;

constexpr Colour kBlackPixel{0, 0, 0, 255};
constexpr Colour kRedPixel{255, 0, 0, 255};
constexpr Colour kGreenPixel{0, 255, 0, 255};
constexpr Colour kBluePixel{0, 0, 255, 255};
constexpr Colour kWhitePixel{255, 255, 255, 255};

// Covers the target at the depth uDepth, in the colour uColour times a texture.
constexpr std::string_view kScreenVertex = R"(#version 410 core
uniform float uDepth;
out vec2 vPlace;

void main() {
    vPlace = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(vPlace * 2.0 - 1.0, uDepth, 1.0);
}
)";

constexpr std::string_view kScreenFragment = R"(#version 410 core
in vec2 vPlace;
uniform sampler2D tex_T0;
uniform vec4 uColour;
out vec4 oColour;

void main() {
    oColour = uColour * texture(tex_T0, vPlace);
}
)";

struct ScreenConstants {
    float uDepth = 0.0f;
    std::array<float, 4> uColour{1.0f, 1.0f, 1.0f, 1.0f};
};

constexpr std::array kScreenConstants{
    OPENRAC_GPU_CONSTANT(ScreenConstants, uDepth),
    OPENRAC_GPU_CONSTANT(ScreenConstants, uColour),
};

// A target of one colour and one depth picture, and a white texture.
struct Scene {
    Texture colour;
    Texture depth;
    Framebuffer target;
    Texture white;
    Program screen;

    Scene() {
        constexpr std::array<std::uint8_t, 4> kWhite{255, 255, 255, 255};
        std::string error;

        CHECK(colour.make({.width = kSize, .height = kSize}));
        CHECK(depth.make(
            {.width = kSize,
             .height = kSize,
             .format = Format::Depth24Stencil8,
             .sampler = kNearest}
        ));
        CHECK(target.make({.colour_texture = colour.id(), .depth_texture = depth.id()}));
        white.write(1, 1, kWhite, Filter::Nearest);

        // Nothing below can draw without it.
        if (!screen.build(
                {.name = "screen",
                 .vertex = kScreenVertex,
                 .fragment = kScreenFragment,
                 .constants = kScreenConstants},
                error
            )) {
            std::fprintf(stderr, "%s\n", error.c_str());
            CHECK(false);
        }
    }

    // Frees it all while the context is open.
    void release() {
        screen.release();
        target.release();
        white.release();
        depth.release();
        colour.release();
    }

    // Fills the target with black and the farthest depth.
    void clear() const { backend().clear_whole(target.id(), {0.0f, 0.0f, 0.0f, 1.0f}, 0.0f); }

    // Returns the colour at `x`, `y` from the bottom left.
    [[nodiscard]] Colour at(int x, int y) const {
        Colour pixel{};

        read(target.id(), {x, y, 1, 1}, std::as_writable_bytes(std::span(pixel)));

        return pixel;
    }

    // Draws one full-screen triangle as `draw` says, with `constants`.
    void draw(Draw draw, const ScreenConstants& constants, unsigned texture = 0) const {
        const std::array<unsigned, 1> textures{texture != 0 ? texture : white.id()};

        draw.program = &screen;
        draw.constants = constants_of(constants);
        draw.textures = textures;
        backend().record_draws(target.id(), kAll, std::span(&draw, 1));
    }
};

// The driver's glGetError, and whether out_of_memory() stands in for its answer.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the backend calls it as a plain
// function of OpenGL's.
unsigned(OPENRAC_OPENGL_CALL* g_last_error)() = nullptr;
bool g_out_of_memory = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the driver's last error, or GL_OUT_OF_MEMORY while a test asks for that.
unsigned OPENRAC_OPENGL_CALL last_error() {
    constexpr unsigned kOutOfMemory = 0x0505;

    return g_out_of_memory ? kOutOfMemory : g_last_error();
}

// Loads OpenGL's function `name` for the backend, with last_error() for glGetError.
void (*load_function(const char* name))() {
    // The one function a test answers for.
    if (std::string_view(name) == "glGetError") {
        g_last_error = reinterpret_cast<decltype(g_last_error)>(SDL_GL_GetProcAddress(name));
        return reinterpret_cast<void (*)()>(&last_error);
    }

    return SDL_GL_GetProcAddress(name);
}

// Returns how many files `folder` has.
std::ptrdiff_t count_files(const std::filesystem::path& folder) {
    // One still being written, on a thread of the backend's, has another name until it is whole.
    return std::ranges::count_if(std::filesystem::directory_iterator(folder), [](const auto& file) {
        return file.path().extension() == ".bin";
    });
}

void test_draws_and_blending(const Scene& scene) {
    scene.clear();
    CHECK(scene.at(0, 0) == kBlackPixel);

    // The scissor keeps the right half black.
    scene.draw({.scissor = Rect{0, 0, 4, kSize}}, {.uColour = {1.0f, 0.0f, 0.0f, 1.0f}});
    CHECK(scene.at(3, 3) == kRedPixel);
    CHECK(scene.at(4, 3) == kBlackPixel);

    // Half of it over red, with the target's alpha kept.
    scene.draw({.blend = kOver}, {.uColour = {0.0f, 0.0f, 1.0f, 0.5f}});
    const Colour mixed = scene.at(0, 0);

    CHECK(std::abs(mixed[0] - 128) <= 1 && std::abs(mixed[2] - 128) <= 1 && mixed[3] == 255);

    // Only the green channel, and then nothing at all.
    scene.clear();
    scene.draw({.channels = kGreen}, {});
    CHECK(scene.at(0, 0) == kGreenPixel);
    scene.clear();
    CHECK(scene.at(0, 0) == kBlackPixel);
}

// The time that the graphics card took for a section comes back with a later frame.
void test_times(const Scene& scene) {
    namespace stats = openrac::stats;

    stats::set_enabled(stats::Client::Capture, true);
    stats::begin_frame(stats::FrameKind::Tick, 1);

    // Timed on the graphics card too.
    {
        const stats::Scope timed("draw", stats::kGpu);

        scene.draw({}, {.uColour = {1.0f, 0.0f, 0.0f, 1.0f}});
    }

    finish();
    stats::begin_frame(stats::FrameKind::Tick, 2);
    // Some phones cannot time.
    CHECK(!stats::gpu_timers() || stats::history(0)->gpu_ms() >= 0.0);
    stats::set_enabled(stats::Client::Capture, false);
}

void test_depth(const Scene& scene) {
    const Draw nearest{.depth = Compare::GreaterEqual, .depth_write = true};

    scene.clear();
    scene.draw(nearest, {.uDepth = 0.5f, .uColour = {1.0f, 0.0f, 0.0f, 1.0f}});
    // Farther away, so it is hidden.
    scene.draw(nearest, {.uDepth = 0.2f, .uColour = {0.0f, 1.0f, 0.0f, 1.0f}});
    CHECK(scene.at(2, 2) == kRedPixel);
    scene.draw(nearest, {.uDepth = 0.7f, .uColour = {0.0f, 0.0f, 1.0f, 1.0f}});
    CHECK(scene.at(2, 2) == kBluePixel);

    // The depth is cleared whatever the last draw wrote.
    scene.draw({.channels = 0}, {});
    scene.clear();
    scene.draw(nearest, {.uDepth = 0.2f, .uColour = {0.0f, 1.0f, 0.0f, 1.0f}});
    CHECK(scene.at(2, 2) == kGreenPixel);
}

void test_stencil(const Scene& scene) {
    scene.clear();
    scene.draw({.depth = Compare::GreaterEqual, .depth_write = true}, {.uDepth = 0.5f});
    backend().clear_stencil(scene.target.id(), kAll);

    // A front face behind the surface takes one off the count, which wraps, in the left half.
    scene.draw(
        {.channels = 0,
         .depth = Compare::GreaterEqual,
         .stencil = Stencil::CountVolumes,
         .scissor = Rect{0, 0, 4, kSize}},
        {.uDepth = 0.2f}
    );
    scene.draw({.stencil = Stencil::WhereCounted}, {.uColour = {1.0f, 0.0f, 0.0f, 1.0f}});
    CHECK(scene.at(1, 1) == kRedPixel);
    CHECK(scene.at(6, 1) == kWhitePixel);
}

void test_textures(const Scene& scene) {
    // Red, green / blue, white, first row first.
    std::vector<std::uint8_t> pixels{
        255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255
    };
    constexpr std::array<std::uint8_t, 4> kGreenBytes{0, 255, 0, 255};
    Texture picture;
    Texture copied;

    picture.write(2, 2, pixels, Filter::Nearest);
    scene.clear();
    scene.draw({}, {}, picture.id());
    // Row 0 of a texture is at 0, the target's bottom.
    CHECK(scene.at(1, 1) == kRedPixel);
    CHECK(scene.at(6, 1) == kGreenPixel);
    CHECK(scene.at(1, 6) == kBluePixel);

    picture.update({0, 0, 1, 1}, std::as_bytes(std::span(kGreenBytes)));
    scene.draw({}, {}, picture.id());
    CHECK(scene.at(1, 1) == kGreenPixel);

    // A copy of the target, read as it is.
    CHECK(copied.make({.width = kSize, .height = kSize, .sampler = kNearest}));
    backend().copy_to_texture(scene.target.id(), copied.id(), kSize, kSize);
    scene.clear();
    scene.draw({}, {}, copied.id());
    CHECK(scene.at(1, 6) == kBluePixel);

    // A chain of smaller copies ends in the middle of all four pixels.
    CHECK(picture.make(
        {.width = 2, .height = 2, .sampler = {.reduced = Filter::Smooth}},
        std::as_bytes(std::span(pixels))
    ));
    set_wrap(picture.id(), Wrap::Repeat, Wrap::Repeat);
    set_filter(picture.id(), Filter::Nearest, Filter::NearestCopy);
    set_anisotropy(picture.id(), 1.0f);
    scene.draw({}, {}, picture.id());
    CHECK(scene.at(6, 1) == kGreenPixel);

    // A block of 4x4 pixels in BC1, all red, where the device takes it.
    if (takes(Format::Bc1)) {
        constexpr std::array<std::uint8_t, 8> kRedBlock{0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};

        CHECK(picture.make(
            {.width = 4, .height = 4, .format = Format::Bc1}, std::as_bytes(std::span(kRedBlock))
        ));
        scene.draw({}, {}, picture.id());
        CHECK(scene.at(6, 6) == kRedPixel);
    }

    copied.release();
    picture.release();
}

// The kinds of input, constant and texel that the shaders use, in one program: quads whose colours
// come from records, picked by a constant in an array.
void test_meshes(const Scene& scene) {
    constexpr std::string_view kVertex = R"(#version 410 core
layout(location = 0) in vec2 aPlace;
layout(location = 1) in uvec4 aPick;
layout(location = 2) in vec4 aTint;
uniform samplerBuffer uRecords;
uniform usamplerBuffer uNumbers;
uniform int uFirst[2];
uniform mat4 uTurn;
uniform vec4 uCut;
flat out vec4 vColour;
out float gl_ClipDistance[1];

void main() {
    int record = uFirst[1] + int(aPick.x) + int(texelFetch(uNumbers, 1).r) + gl_InstanceID;

    vColour = texelFetch(uRecords, record) * aTint;
    gl_Position = uTurn * vec4(aPlace, 0.0, 1.0);
    gl_ClipDistance[0] = dot(uCut, gl_Position);
}
)";
    constexpr std::string_view kFragment = R"(#version 410 core
flat in vec4 vColour;
out vec4 oColour;

void main() {
    oColour = vColour;
}
)";

    struct Vertex {
        std::array<float, 2> place;
        std::array<std::uint8_t, 4> pick;
        std::array<std::uint8_t, 4> tint;
    };

    constexpr std::array kFields{
        VertexField{0, VertexFormat::Float2, offsetof(Vertex, place)},
        VertexField{1, VertexFormat::Byte4, offsetof(Vertex, pick)},
        VertexField{2, VertexFormat::UnitByte4, offsetof(Vertex, tint)},
    };
    constexpr std::array<std::uint8_t, 4> kWhole{255, 255, 255, 255};

    // One vertex that is not drawn, then the corners of the target.
    constexpr std::array kCorners{
        Vertex{{9.0f, 9.0f}, {9, 0, 0, 0}, {}},
        Vertex{{-1.0f, -1.0f}, {1, 0, 0, 0}, kWhole},
        Vertex{{1.0f, -1.0f}, {1, 0, 0, 0}, kWhole},
        Vertex{{-1.0f, 1.0f}, {1, 0, 0, 0}, kWhole},
        Vertex{{1.0f, 1.0f}, {1, 0, 0, 0}, kWhole},
    };
    constexpr std::array<std::uint32_t, 6> kIndices{1, 2, 3, 3, 2, 4};
    constexpr std::array<std::uint32_t, 2> kNumbers{7, 1};

    // Records 0 to 2 are not picked, 3 is green and 4 is blue.
    constexpr std::array<float, 20> kRecords{1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                             1, 1, 0, 1, 0, 1, 0, 0, 1, 1};
    constexpr std::array<float, 16> kStill{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::string log;

    const unsigned program =
        backend().make_program({.name = "mesh", .vertex = kVertex, .fragment = kFragment}, log);
    Buffer vertices;
    Buffer indices;
    TexelBuffer records;
    TexelBuffer numbers;
    VertexInputs inputs;

    const auto set = [&](const char* name, const auto& value) {
        backend().set_constant(
            program, backend().place_of(program, name), std::as_bytes(std::span(value))
        );
    };

    // Nothing below can draw without it.
    if (program == 0) {
        std::fprintf(stderr, "%s\n", log.c_str());
        CHECK(false);
        return;
    }

    CHECK(backend().place_of(program, "uFirst[1]") == backend().place_of(program, "uFirst") + 1);
    CHECK(backend().place_of(program, "uFirst[2]") == -1);
    CHECK(backend().place_of(program, "uNothing") == -1);
    CHECK(!backend().constant_place(program, "uRecords", 4));
    CHECK(!backend().constant_place(program, "uTurn", 4));
    CHECK(backend().constant_place(program, "uTurn", 64).has_value());

    vertices.write(bytes_of(kCorners), Usage::Static);
    indices.write(bytes_of(kIndices), Usage::Static);
    records.write(bytes_of(kRecords), Format::Rgba32Float, Usage::Static);
    numbers.write(bytes_of(kNumbers), Format::R32Whole, Usage::Stream);
    const VertexStream stream{
        .buffer = vertices.id(), .layout = {.fields = kFields, .stride = sizeof(Vertex)}
    };

    inputs.make(std::span(&stream, 1), indices.id());
    set("uTurn", kStill);
    set("uFirst[1]", std::array{1});
    set("uRecords", std::array{0});
    set("uNumbers", std::array{1});
    set("uCut", std::array{-1.0f, 0.0f, 0.0f, 0.0f});

    scene.clear();
    set_target(scene.target.id(), kAll);
    set_draw_state({.cull = Cull::Back});
    use_texels(0, records);
    use_texels(1, numbers);
    backend().use_program(program);
    use_inputs(inputs.id());
    draw_indices(0, 6);
    // Record 1 + 1 + 1, cut at the middle.
    CHECK(scene.at(1, 1) == kGreenPixel);
    CHECK(scene.at(6, 6) == kBlackPixel);

    // The second instance takes the next record; the plane goes off with the program that cut.
    draw_indices(0, 6, IndexType::Bits32, 2);
    CHECK(scene.at(1, 6) == kBluePixel);
    scene.draw({}, {.uColour = {1.0f, 0.0f, 0.0f, 1.0f}});
    CHECK(scene.at(6, 6) == kRedPixel);

    // The faces turned to the camera are gone, and the pass before left what was set.
    set_draw_state({.cull = Cull::Front});
    draw_indices(0, 6);
    CHECK(scene.at(1, 1) == kRedPixel);
    set_draw_state({});
    draw_indices(3, 3);
    CHECK(scene.at(1, 1) == kRedPixel);
    CHECK(scene.at(2, 7) == kGreenPixel);

    backend().use_program(0);
    backend().free_program(program);
    inputs.release();
    numbers.release();
    records.release();
    indices.release();
    vertices.release();
}

void test_framebuffers(const Scene& scene) {
    Surface samples;
    Surface depth_samples;
    Texture halves;
    Framebuffer many;
    Framebuffer floats;
    Framebuffer depth_only;
    std::array<float, 4> value{};
    const int count = samples_for(4);

    CHECK(count >= 1);
    CHECK(samples.make(Format::Rgba8, kSize, kSize, count));
    CHECK(depth_samples.make(Format::Depth24Stencil8, kSize, kSize, count));
    CHECK(many.make({.colour_surface = samples.id(), .depth_surface = depth_samples.id()}));
    CHECK(samples_of(many.id()) == count);
    CHECK(samples_of(scene.target.id()) == 1);

    // The samples of a pixel become one.
    backend().clear_whole(many.id(), {0.0f, 1.0f, 0.0f, 1.0f}, 0.0f);
    copy({.from = many.id(), .to = scene.target.id(), .source = kAll, .place = kAll});
    drop(many.id(), kColour | kDepth | kStencil);
    CHECK(scene.at(4, 4) == kGreenPixel);

    // Half floats keep more than a byte does.
    CHECK(halves.make({.width = 1, .height = 1, .format = Format::Rgba16Float}));
    CHECK(floats.make({.colour_texture = halves.id()}));
    backend().clear_whole(floats.id(), {4.0f, 0.5f, -2.0f, 1.0f}, std::nullopt);
    read(floats.id(), {0, 0, 1, 1}, value);
    CHECK((value == std::array{4.0f, 0.5f, -2.0f, 1.0f}));

    // Depth alone, and a framebuffer whose depth is given and taken.
    CHECK(depth_only.make({.depth_texture = scene.depth.id()}));
    attach_depth(scene.target.id(), 0);
    attach_depth(scene.target.id(), scene.depth.id());
    test_times(scene);
    test_depth(scene);

    depth_only.release();
    floats.release();
    halves.release();
    many.release();
    depth_samples.release();
    samples.release();
}

// A copy of the target the driver has no memory for leaves no texture; a later one is whole.
void test_copy_without_memory(const Scene& scene) {
    const openrac::renderer::RenderTarget target{scene.target.id(), kSize, kSize};
    Texture copied;

    scene.clear();
    scene.draw({}, {.uColour = {1.0f, 0.0f, 0.0f, 1.0f}});
    g_out_of_memory = true;
    CHECK(!copied.copy_from(target));
    CHECK(copied.id() == 0 && copied.width() == 0);
    g_out_of_memory = false;
    CHECK(copied.copy_from(target));
    scene.clear();
    scene.draw({}, {}, copied.id());
    CHECK(scene.at(1, 1) == kRedPixel);
    copied.release();
}

void test_refusals() {
    std::string log;
    Texture written;

    CHECK(backend().make_program({.name = "compute", .compute = "void main() {}"}, log) == 0);
    CHECK(!log.empty());
    CHECK(
        backend().make_program({.name = "bad", .vertex = kScreenVertex, .fragment = "bad"}, log)
        == 0
    );
    CHECK(log.starts_with("fragment shader: "));
    CHECK(!written.make({.width = 1, .height = 1, .storage = true}));
    CHECK(!limits().compute);
    CHECK(limits().storage_slots == 0);
    written.release();
}

// Draws with a program that names a mode: at first with the general program, then with the one that
// has the mode's value in its text, which goes into a file of `programs` once it is linked.
void test_modes(const Scene& scene, const std::filesystem::path& programs) {
    constexpr std::string_view kFragment = R"(#version 410 core
// openrac_mode: kind unread
uniform int kind;
uniform vec4 uColour;
out vec4 colour;

void main() {
    colour = kind == 2 ? uColour.bgra : uColour;
}
)";
    std::string log;

    const unsigned program = backend().make_program(
        {.name = "modes", .vertex = kScreenVertex, .fragment = kFragment}, log
    );
    const auto set = [&](const char* name, const auto& value) {
        backend().set_constant(
            program, backend().place_of(program, name), std::as_bytes(std::span(value))
        );
    };

    CHECK(program != 0);
    set_target(scene.target.id(), kAll);
    set_draw_state({});
    use_inputs(0);
    backend().use_program(program);

    // The last value comes a second time.
    for (const int kind : {2, 0, 2}) {
        const auto files = count_files(programs);

        set("kind", std::array{kind});
        set("uColour", std::array{1.0f, 0.0f, 0.0f, 1.0f});

        // The driver may take a while; the picture is right all the time.
        for (int tries = 0; tries < 200 && count_files(programs) == files; ++tries) {
            scene.clear();
            draw_vertices(Topology::Triangles, 0, 3);
            CHECK(scene.at(1, 1) == (kind == 2 ? kBluePixel : kRedPixel));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        // The program with the value in it has the new constants too.
        set("uColour", std::array{0.0f, 1.0f, 0.0f, 1.0f});
        draw_vertices(Topology::Triangles, 0, 3);
        CHECK(scene.at(1, 1) == kGreenPixel);
    }

    backend().use_program(0);
    backend().free_program(program);
}

// Draws once with programs built before.
void test_again() {
    Scene scene;

    test_draws_and_blending(scene);
    test_meshes(scene);
    scene.release();
}

// Calls prepare_draws, which gets no time beyond one draw a call, until it is done; the calls made.
int prepare_all() {
    int calls = 1;
    float before = 0.0f;

    // Each call goes on where the last one stopped.
    for (float done = prepare_draws(0.0, Prepare::Drawable); done < 1.0f;
         done = prepare_draws(0.0, Prepare::Drawable)) {
        CHECK(done > before);
        before = done;
        ++calls;
    }

    return calls;
}

// Draws ahead what the last run drew: it must not change what the game draws or has set.
void test_rehearsal() {
    Scene scene;

    scene.clear();
    set_target(scene.target.id(), kAll);
    // At least the blends of test_draws_and_blending().
    CHECK(prepare_all() > 1);
    CHECK(target_framebuffer() == scene.target.id());
    CHECK(scene.at(1, 1) == kBlackPixel);
    test_draws_and_blending(scene);
    test_meshes(scene);

    // Each way is drawn ahead once in a run.
    CHECK(prepare_all() == 1);
    scene.release();
}

// Opens a window with a context of the kind asked for. Null where the machine has none.
SDL_Window* open_window(bool es) {
    // The offscreen driver needs EGL, which Windows does not have: there a hidden window does.
#ifndef _WIN32
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
#endif

    // No video at all.
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        return nullptr;
    }

    SDL_GL_SetAttribute(
        SDL_GL_CONTEXT_PROFILE_MASK, es ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE
    );
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, es ? 3 : 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, es ? 2 : 1);

    return SDL_CreateWindow("opengl", kSize, kSize, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
}

}  // namespace

int main(int count, char** arguments) {
    const bool es = count > 1 && std::string_view(arguments[1]) == "es";

    SDL_Window* const window = open_window(es);
    SDL_GLContext context = window != nullptr ? SDL_GL_CreateContext(window) : nullptr;
    std::string error;

    // The machine has no such context.
    if (context == nullptr) {
        std::fprintf(stderr, "skipped: %s\n", SDL_GetError());
        SDL_Quit();
        return 77;
    }

    const std::filesystem::path programs =
        std::filesystem::temp_directory_path() / (es ? "openrac_gl_es_test" : "openrac_gl_test");

    std::filesystem::remove_all(programs);
    CHECK(opengl::open(load_function, programs, error));

    // The reason is the driver's.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return openrac::test::result();
    }

    std::printf("%s, %s\n", device_info().name.c_str(), device_info().driver.c_str());
    CHECK((device_info().api == "OpenGL ES") == es);

    Scene scene;

    test_draws_and_blending(scene);
    test_depth(scene);
    test_stencil(scene);
    test_textures(scene);
    test_copy_without_memory(scene);
    test_meshes(scene);
    test_framebuffers(scene);
    test_refusals();
    test_modes(scene, programs);
    scene.release();
    // The same again with the programs that were let go, then with those of the files.
    const auto files = count_files(programs);

    // Two, and the three of test_modes().
    CHECK(files == 5);
    test_again();
    opengl::close();
    // How they were drawn was written as the backend closed.
    CHECK(count_files(programs) == files + 1);
    CHECK(opengl::open(SDL_GL_GetProcAddress, programs, error));
    test_rehearsal();
    test_again();
    CHECK(count_files(programs) == files + 1);
    finish();

    auto* const last_error = reinterpret_cast<unsigned (*)()>(SDL_GL_GetProcAddress("glGetError"));

    CHECK(last_error() == 0);
    opengl::close();
    CHECK(!ready());
    SDL_GL_DestroyContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    std::filesystem::remove_all(programs);

    return openrac::test::result();
}
