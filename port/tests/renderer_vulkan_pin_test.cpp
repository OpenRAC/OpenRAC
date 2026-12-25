// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the Vulkan renderer (polaris/backends/vulkan/), written before the refactor
// that splits its long functions: the material program's sources, the vertex and texel formats,
// the GL internal formats as Vulkan has them, the state queries, and the GL calls that upload,
// copy, blit, clear and read pixels, with the errors they give. The expected values were copied
// from a run of the code as it is today (CODING_CONVENTIONS.md 20.4 and 24.2): they say what the
// code does, not what it should do. A value marked "pinned as found" looks wrong and is kept so a
// refactor that changes it is noticed. Pixels are pinned by a hash of their bytes.
//
// The first part needs no GPU. The rest opens GL on Vulkan and is skipped (77) where Vulkan
// cannot open.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <format>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "polaris/backends/vulkan/pipelines/material_shader_sources.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/gl_calls/numbers.h"
#include "tests/renderer_gl_context.h"

namespace {

using namespace openrac::gl;
namespace vk = openrac::vk;
namespace detail = openrac::vk::detail;

// The 64-bit FNV-1a offset basis and prime (documented: the FNV reference).
constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;
// GL enums the pins pass by number, at their values from the GL specification (documented).
constexpr GLenum kGlUnpackAlignment = 0x0CF5;
constexpr GLenum kGlPackAlignment = 0x0D05;
constexpr GLenum kGlNearest = 0x2600;
constexpr GLenum kGlColourBit = 0x4000;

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

// Returns `size` bytes of a xorshift sequence started from `seed`.
std::vector<std::uint8_t> noise(std::size_t size, std::uint32_t seed) {
    std::vector<std::uint8_t> out(size);
    std::uint32_t x = (seed * 0x9E3779B1u) | 1u;

    // Each byte the top of the next state.
    for (std::uint8_t& byte : out) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        byte = static_cast<std::uint8_t>(x >> 24);
    }

    return out;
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

// A program's uniforms by name, for material_sources.
vk::CompiledProgram program_with(std::initializer_list<const char*> names) {
    vk::CompiledProgram program;

    // Each name one loose uniform.
    for (const char* name : names) {
        vk::ProgramUniform uniform;

        uniform.name = name;
        program.uniforms.push_back(uniform);
    }

    return program;
}

// Returns one material_sources call as a line: its result, error and the sources' hashes.
std::string material_line(
    const char* name,
    const vk::CompiledProgram& program,
    const std::string& vertex,
    const std::string& fragment
) {
    std::string vs;
    std::string fs;
    std::string error;

    const bool made =
        vk::shader_transforms::material_sources(program, vertex, fragment, vs, fs, error);

    return std::format(
        "{} {} '{}' vs {} {} fs {} {}\n",
        name,
        made,
        error,
        vs.size(),
        text_hash(vs),
        fs.size(),
        text_hash(fs)
    );
}

// The material version of a program: its fields as macros, its samplers indexed, the draw index
// set at main, the record's struct in the vertex stage where shadows or skinning read it.
void test_material_sources() {
    const std::string vertex =
        "#version 330 core\nin mat4 model;\nuniform vec4 material_colour;\nuniform int "
        "skinning;\nuniform int lighting;\nvoid main() {\n    gl_Position = vec4(0.0);\n}\n";
    const std::string fragment =
        "#version 330 core\nuniform vec4 material_colour;\nuniform  int cutout;\nuniform "
        "sampler2D tex_T0;\nuniform sampler2D emission_texture;\nout vec4 colour;\nvoid main() "
        "{\n    colour = material_colour * texture(tex_T0, vec2(0.0));\n}\n";
    const std::string specialised = "#version 330 core\n#define OPENRAC_COLOUR_SPECIALISED\n"
                                    + vertex.substr(vertex.find('\n') + 1);
    std::string text;

    text += material_line(
        "full",
        program_with({"material_colour", "skinning", "lighting", "cutout", "tex_T0"}),
        vertex,
        fragment
    );
    text += material_line("none", program_with({}), vertex, fragment);
    text += material_line(
        "specialised",
        program_with({"material_colour", "skinning", "probe_mode", "cutout"}),
        specialised,
        fragment
    );
    text += material_line(
        "no main",
        program_with({"material_colour"}),
        "#version 330 core\nin mat4 model;\n",
        fragment
    );

    // Which names a material program reads per draw.
    for (const char* name : {"material_colour", "skinning", "probe_mode", "tex_T0", "unknown"}) {
        text += std::format(
            "takes {} {} {}\n",
            name,
            vk::shader_transforms::material_takes(vertex, name),
            vk::shader_transforms::material_takes(specialised, name)
        );
    }

    text += std::format(
        "takes without model {}\n",
        vk::shader_transforms::material_takes("#version 330 core\n", "material_colour")
    );
    pin("material sources", text, R"(full true '' vs 1026 c93620f07035aab6 fs 1261 17781a2e58961fe2
none true '' vs 376 85b5315ac3c9c8be fs 1129 54a2b1487cae8266
specialised true '' vs 1007 1485d515ef807b07 fs 1165 4c48a7a07abe428c
no main false 'material vertex entry missing' vs 201 17ed5d366afb36a6 fs 1144 3bd7506d0666bebd
takes material_colour true true
takes skinning true false
takes probe_mode true false
takes tex_T0 false false
takes unknown false false
takes without model false
)");
}

// The vertex input formats of each GL component type, size, normalisation and integer reading.
void test_vertex_formats() {
    std::string text;

    const std::array<GLenum, 8> types = {
        GL_FLOAT,
        GL_HALF_FLOAT,
        GL_UNSIGNED_BYTE,
        kGlByte,
        GL_UNSIGNED_SHORT,
        GL_SHORT,
        GL_UNSIGNED_INT,
        GL_INT,
    };

    // Every type with sizes 0 to 5 (clamped to 1 to 4), each way of reading it.
    for (const GLenum type : types) {
        text += std::format("{:04x}", type);

        // Sizes past both ends included.
        for (int size = 0; size <= 5; ++size) {
            // The four ways of reading.
            for (int way = 0; way < 4; ++way) {
                text += std::format(
                    " {}",
                    static_cast<int>(openrac::gl::vertex_format(type, size, way & 1, way & 2))
                );
            }
        }

        text += '\n';
    }

    text += std::format(
        "unknown {}\n", static_cast<int>(openrac::gl::vertex_format(0x1234, 4, false, false))
    );
    pin("vertex formats",
        text,
        R"(1406 100 100 100 100 100 100 100 100 103 103 103 103 106 106 106 106 109 109 109 109 109 109 109 109
140b 76 76 76 76 76 76 76 76 83 83 83 83 90 90 90 90 97 97 97 97 97 97 97 97
1401 11 9 13 13 11 9 13 13 18 16 20 20 25 23 27 27 39 37 41 41 39 37 41 41
1400 12 10 14 14 12 10 14 14 19 17 21 21 26 24 28 28 40 38 42 42 40 38 42 42
1403 72 70 74 74 72 70 74 74 79 77 81 81 86 84 88 88 93 91 95 95 93 91 95 95
1402 73 71 75 75 73 71 75 75 80 78 82 82 87 85 89 89 94 92 96 96 94 92 96 96
1405 98 98 98 98 98 98 98 98 101 101 101 101 104 104 104 104 107 107 107 107 107 107 107 107
1404 99 99 99 99 99 99 99 99 102 102 102 102 105 105 105 105 108 108 108 108 108 108 108 108
unknown 0
)");
}

// The bytes a texel of each format takes and whether it has stencil.
void test_texel_sizes() {
    std::string text;

    const std::array<VkFormat, 14> formats = {
        VK_FORMAT_R8_UNORM,
        VK_FORMAT_R8G8B8A8_UNORM,
        VK_FORMAT_D16_UNORM,
        VK_FORMAT_D16_UNORM_S8_UINT,
        VK_FORMAT_D24_UNORM_S8_UINT,
        VK_FORMAT_D32_SFLOAT,
        VK_FORMAT_D32_SFLOAT_S8_UINT,
        VK_FORMAT_X8_D24_UNORM_PACK32,
        VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_FORMAT_R32G32_SFLOAT,
        VK_FORMAT_R32G32B32A32_UINT,
        VK_FORMAT_R32G32B32A32_SFLOAT,
        VK_FORMAT_B10G11R11_UFLOAT_PACK32,
        VK_FORMAT_BC7_UNORM_BLOCK,
    };

    // Each format's size and stencil.
    for (const VkFormat format : formats) {
        text += std::format(
            "{} {} {}\n",
            static_cast<int>(format),
            detail::texel_bytes(format),
            detail::has_stencil(format)
        );
    }

    pin("texel sizes", text, R"(9 1 false
37 4 false
124 2 false
128 3 true
129 4 true
126 4 false
130 8 true
125 4 false
97 8 false
103 8 false
107 16 false
109 16 false
122 4 false
145 4 false
)");
}

// ---- GL on Vulkan ----

// Returns GL's error as text, and clears it.
std::string error_text() {
    return std::format("{:04x}", glGetError());
}

// Returns the Vulkan format of internal format `internal`; none for one the renderer does not know.
detail::Format vulkan_format(GLenum internal) {
    const auto known = openrac::gl::format_of(internal);

    return known ? detail::format_of(*known) : detail::Format{};
}

// Returns the lines of test_internal_formats for the formats every device makes the same, and
// for the depth-only ones.
std::string fixed_format_lines() {
    std::string text;

    const std::array<GLenum, 17> fixed = {
        GL_RGBA8,
        GL_RGBA,
        GL_RGB,
        kGlR8,
        kGlRed,
        GL_R32UI,
        GL_RGBA32UI,
        GL_RGBA32F,
        GL_RGBA16F,
        GL_R11F_G11F_B10F,
        GL_RG16,
        GL_RG32F,
        0x822E,
        0x822F,
        GL_DEPTH_COMPONENT,
        GL_DEPTH_COMPONENT24,
        GL_DEPTH_COMPONENT32F,
    };

    // The formats every device makes the same.
    for (const GLenum internal : fixed) {
        const detail::Format f = vulkan_format(internal);

        // Depth-only formats depend on the device; the aspect and size do not.
        if (f.aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
            text += std::format(
                "{:04x} depth {} {} {}\n",
                internal,
                f.vk != VK_FORMAT_UNDEFINED,
                static_cast<int>(f.aspect),
                f.bytes
            );
            continue;
        }

        text += std::format(
            "{:04x} {} {} {}\n",
            internal,
            static_cast<int>(f.vk),
            static_cast<int>(f.aspect),
            f.bytes
        );
    }

    return text;
}

// Returns the lines of test_internal_formats for the formats that follow the device: depth with
// stencil and the block formats.
std::string device_format_lines() {
    const detail::Context& context = *detail::g;
    const bool bc = context.features.textureCompressionBC != 0;
    std::string text;

    // Depth with stencil: the context's formats.
    for (const GLenum internal : {GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL}) {
        const detail::Format f = vulkan_format(internal);

        text += std::format(
            "{:04x} context depth {} {} {}\n",
            internal,
            f.vk == context.depth_format,
            static_cast<int>(f.aspect),
            f.bytes
        );
    }

    const detail::Format precise = vulkan_format(GL_DEPTH32F_STENCIL8);

    text += std::format(
        "precise {} {} {}\n",
        precise.vk == context.float_depth_format,
        static_cast<int>(precise.aspect),
        precise.bytes
    );

    // Block formats: made where the device has BC.
    for (const GLenum internal :
         {GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,
          GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,
          GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,
          GL_COMPRESSED_RGBA_BPTC_UNORM,
          GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT}) {
        const detail::Format f = vulkan_format(internal);

        text += std::format(
            "{:04x} block {} {}\n", internal, (f.vk != VK_FORMAT_UNDEFINED) == bc, bc ? f.bytes : 0
        );
    }

    return text;
}

// Returns each GL internal format as Vulkan has it. A format that hangs on a device feature or
// on the device's depth formats is printed as whether it matches what the device gives.
void test_internal_formats() {
    std::string text = fixed_format_lines() + device_format_lines();

    const detail::Format unknown = vulkan_format(0x1234);

    text += std::format(
        "unknown {} {} {}\n",
        static_cast<int>(unknown.vk),
        static_cast<int>(unknown.aspect),
        unknown.bytes
    );
    pin("internal formats", text, R"(8058 37 1 4
1908 37 1 4
1907 37 1 4
8229 9 1 1
1903 9 1 1
8236 98 1 4
8d70 107 1 16
8814 109 1 16
881a 97 1 8
8c3a 122 1 4
822c 77 1 4
8230 103 1 8
822e 100 1 4
822f 83 1 4
1902 depth true 2 4
81a6 depth true 2 4
8cac depth true 2 4
88f0 context depth true 6 4
84f9 context depth true 6 4
precise true 6 4
83f1 block true 8
83f2 block true 16
83f3 block true 16
8e8c block true 16
8e8f block true 16
unknown 0 1 4
)");
}

// Returns the value glGetIntegerv gives for `name`, the first of its values.
GLint integer(GLenum name) {
    std::array<GLint, 4> values = {-7, -7, -7, -7};

    glGetIntegerv(name, values.data());
    return values[0];
}

// The state queries, before and after the state changes; the limits are checked against the
// device rather than pinned.
void test_queries() {
    const VkPhysicalDeviceLimits& limits = detail::g->properties.limits;
    std::string text;
    std::array<GLint, 4> viewport{};

    glViewport(3, 4, 50, 40);
    glGetIntegerv(kGlViewportQuery, viewport.data());
    text +=
        std::format("viewport {} {} {} {}\n", viewport[0], viewport[1], viewport[2], viewport[3]);
    glViewport(0, 0, 64, 64);

    // Each capability off, then on. Pinned as found: an enabled capability and the alignments
    // read 0 here.
    for (const GLenum cap : {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST}) {
        glDisable(cap);
        const GLint off = integer(cap);

        glEnable(cap);
        text += std::format("cap {:04x} {} {}\n", cap, off, integer(cap));
        glDisable(cap);
    }

    glPixelStorei(kGlUnpackAlignment, 2);
    glPixelStorei(kGlPackAlignment, 8);
    text +=
        std::format("alignment {} {}\n", integer(kGlUnpackAlignment), integer(kGlPackAlignment));
    glPixelStorei(kGlUnpackAlignment, 4);
    glPixelStorei(kGlPackAlignment, 4);
    text += std::format(
        "version {} {} samples {} framebuffer {}\n",
        integer(GL_MAJOR_VERSION),
        integer(GL_MINOR_VERSION),
        integer(GL_SAMPLES),
        integer(kGlFramebufferBinding)
    );
    text += std::format(
        "max texture {} unknown {} error {}\n",
        integer(GL_MAX_TEXTURE_SIZE) == static_cast<GLint>(limits.maxImageDimension2D),
        integer(0x1234),
        error_text()
    );
    pin("queries", text, R"(viewport 3 4 50 40
cap 0be2 0 0
cap 0b71 0 0
cap 0b44 0 0
cap 0c11 0 0
alignment 0 0
version 4 1 samples 1 framebuffer 0
max texture true unknown 0 error 0000
)");
}

// A texture and a framebuffer that draws into it, deleted at the end of a check.
struct Target {
    GLuint texture = 0;      // The colour texture drawn into.
    GLuint framebuffer = 0;  // The framebuffer that draws into it.

    // Makes the texture from glTexImage2D's arguments and the framebuffer around it.
    // NOLINTNEXTLINE(readability-function-size): the parameters are glTexImage2D's.
    Target(GLenum internal, int width, int height, GLenum format, GLenum type, const void* data) {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(
            GL_TEXTURE_2D, 0, static_cast<GLint>(internal), width, height, 0, format, type, data
        );
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    }

    ~Target() {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(1, &texture);
    }

    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;
    Target(Target&&) = delete;
    Target& operator=(Target&&) = delete;
};

// Returns the bound read framebuffer's `width` x `height` pixels from (x, y) as RGBA bytes, the
// buffer first filled with 0xAB so what the read leaves alone shows.
std::vector<std::uint8_t> read_rgba(int x, int y, int width, int height) {
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4 + 64, 0xAB);

    glReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    return pixels;
}

// Returns the bound read framebuffer's whole `side` x `side` picture's hash.
std::string picture(int side) {
    return bytes_hash(read_rgba(0, 0, side, side));
}

// Returns the lines of test_uploads for tightly packed RGBA `rgba` and its sub images of `rgb`,
// and for RGBA read at a row length of 10.
std::string rgba_upload_lines(
    const std::vector<std::uint8_t>& rgba, const std::vector<std::uint8_t>& rgb
) {
    std::string text;

    // RGBA bytes, tightly packed.
    {
        const Target t(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

        text += std::format("rgba {} {}\n", picture(8), error_text());
        glTexSubImage2D(GL_TEXTURE_2D, 0, 2, 3, 3, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgb.data());
        text += std::format("sub {} {}\n", picture(8), error_text());
        // Pinned as found: a rectangle past the edge is dropped with no error.
        glTexSubImage2D(GL_TEXTURE_2D, 0, 6, 6, 3, 3, GL_RGBA, GL_UNSIGNED_BYTE, rgb.data());
        text += std::format("sub outside {} {}\n", picture(8), error_text());
        glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgb.data());
        text += std::format("sub level 1 {}\n", error_text());
    }

    // RGBA bytes read at a row length of 10.
    {
        glPixelStorei(kGlUnpackRowLength, 10);
        const Target t(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

        glPixelStorei(kGlUnpackRowLength, 0);
        text += std::format("row length {} {}\n", picture(8), error_text());
    }

    return text;
}

// Returns the lines of test_uploads for the RGB bytes `rgb` and for float pictures.
std::string format_upload_lines(const std::vector<std::uint8_t>& rgb) {
    std::string text;

    // RGB bytes at an unpack alignment of 1, given an alpha.
    {
        glPixelStorei(kGlUnpackAlignment, 1);
        const Target t(GL_RGB, 5, 3, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());

        glPixelStorei(kGlUnpackAlignment, 4);
        text += std::format("rgb {} {}\n", bytes_hash(read_rgba(0, 0, 5, 3)), error_text());
    }

    // Float RGBA into the packed float format, read as its raw words.
    {
        std::vector<float> floats(std::size_t{4} * 4 * 4);

        // A ramp of values, some past one.
        for (std::size_t n = 0; n < floats.size(); ++n) {
            floats[n] = static_cast<float>(n) * 0.0625f;
        }

        const Target t(GL_R11F_G11F_B10F, 4, 4, GL_RGBA, GL_FLOAT, floats.data());

        text += std::format("r11g11b10 {} {}\n", picture(4), error_text());

        // Into half floats, read back as floats and as bytes.
        const Target h(GL_RGBA16F, 4, 4, GL_RGBA, GL_FLOAT, floats.data());
        std::vector<float> back(4 * 4 * 4 + 4, -1.0f);

        glReadPixels(0, 0, 4, 4, GL_RGBA, GL_FLOAT, back.data());
        text += std::format(
            "half floats {} bytes {} {}\n",
            bytes_hash({reinterpret_cast<const std::uint8_t*>(back.data()), back.size() * 4}),
            picture(4),
            error_text()
        );
    }

    return text;
}

// Returns the lines of test_uploads for the upload errors, with `rgba` as the pixels.
std::string upload_error_lines(const std::vector<std::uint8_t>& rgba) {
    std::string text;

    // The errors: no format, a negative size, a level past the chain.
    {
        const Target t(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        text += std::format("no pixels {}\n", error_text());
        // Pinned as found: a later level given before level 0 holds pixels throws (the graph's
        // "read of unwritten contents"), so level 0 is written first.
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glTexImage2D(GL_TEXTURE_2D, 0, 0x1234, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        text += std::format("unknown format {}\n", error_text());
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, -1, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        // Pinned as found: a negative size and a level of the wrong size give no error.
        text += std::format("negative {}\n", error_text());
        glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        text += std::format("level 1 {}\n", error_text());
        glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA8, 3, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        text += std::format("level 2 wrong size {}\n", error_text());
        glTexImage2D(GL_TEXTURE_2D, 40, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        text += std::format("level 40 {}\n", error_text());
    }

    return text;
}

// Uploads in each way tex_image_2d and tex_sub_image_2d take, read back through a framebuffer.
void test_uploads() {
    std::string text;
    const std::vector<std::uint8_t> rgba = noise(std::size_t{10} * 8 * 4, 1);
    const std::vector<std::uint8_t> rgb = noise(std::size_t{8} * 8 * 3, 2);

    text += rgba_upload_lines(rgba, rgb);
    text += format_upload_lines(rgb);
    text += upload_error_lines(rgba);

    pin("uploads", text, R"(rgba a1c7f245339db7e1 0000
sub faf9518d5ddc09cd 0000
sub outside faf9518d5ddc09cd 0000
sub level 1 0000
row length d4dc818406fc6219 0000
rgb b954b877a3d64889 0000
r11g11b10 64c5c508ac37ff71 0000
half floats d30e80848af9946e bytes 50ff2eaf527a54c2 0000
no pixels 0000
unknown format 0500
negative 0000
level 1 0000
level 2 wrong size 0000
level 40 0501
)");
}

// Returns the lines of test_compressed for the sub images of `blocks` the bound BPTC texture,
// which has no pixels, refuses.
std::string bptc_sub_lines(const std::vector<std::uint8_t>& blocks) {
    std::string text;

    glCompressedTexSubImage2D(
        GL_TEXTURE_2D, 0, 4, 4, 4, 4, GL_COMPRESSED_RGBA_BPTC_UNORM, 16, blocks.data()
    );
    text += std::format("bptc sub {}\n", error_text());
    glCompressedTexSubImage2D(
        GL_TEXTURE_2D, 0, 2, 0, 4, 4, GL_COMPRESSED_RGBA_BPTC_UNORM, 16, blocks.data()
    );
    text += std::format("bptc sub off block {}\n", error_text());
    glCompressedTexSubImage2D(
        GL_TEXTURE_2D, 0, 4, 4, 4, 4, GL_COMPRESSED_RGBA_BPTC_UNORM, 15, blocks.data()
    );
    text += std::format("bptc sub bytes short {}\n", error_text());
    glCompressedTexSubImage2D(
        GL_TEXTURE_2D, 1, 0, 0, 4, 4, GL_COMPRESSED_RGBA_BPTC_UNORM, 16, blocks.data()
    );
    text += std::format("bptc sub level 1 {}\n", error_text());

    return text;
}

// Block uploads: sizes, levels and the errors compressed_tex_image_2d and its sub image give.
void test_compressed() {
    std::string text;
    const std::vector<std::uint8_t> blocks = noise(std::size_t{16} * 16 * 2, 3);
    GLuint texture = 0;

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);

    // Each call and the error it leaves.
    const auto call = [&](const char* name, GLenum format, int level, int side, int bytes) {
        glCompressedTexImage2D(
            GL_TEXTURE_2D, level, format, side, side, 0, bytes, bytes > 0 ? blocks.data() : nullptr
        );
        text += std::format("{} {}\n", name, error_text());
    };

    call("dxt1 level 1 first", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 1, 4, 8);
    call("dxt1", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 8, 32);
    call("dxt1 level 1", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 1, 4, 8);
    call("dxt1 level 1 wrong size", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 1, 2, 8);
    call("dxt5 level 2", GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 2, 2, 16);
    call("dxt1 bytes short", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 8, 31);
    call("dxt1 odd side", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 6, 32);
    call("not a block format", GL_RGBA8, 0, 8, 256);
    call("negative", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, -4, 8);
    call("bptc no pixels", GL_COMPRESSED_RGBA_BPTC_UNORM, 0, 8, 64);
    text += bptc_sub_lines(blocks);
    call("dxt1 again", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 4, 8);
    glCompressedTexSubImage2D(
        GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 8, blocks.data()
    );
    text += std::format("dxt1 sub {}\n", error_text());
    glDeleteTextures(1, &texture);
    pin("compressed", text, R"(dxt1 level 1 first 0502
dxt1 0000
dxt1 level 1 0000
dxt1 level 1 wrong size 0502
dxt5 level 2 0502
dxt1 bytes short 0500
dxt1 odd side 0000
not a block format 0500
negative 0501
bptc no pixels 0000
bptc sub 0500
bptc sub off block 0500
bptc sub bytes short 0500
bptc sub level 1 0500
dxt1 again 0000
dxt1 sub 0500
)");
}

// Reads: a rectangle partly outside, a pack alignment, and the formats read refuses.
void test_reads() {
    std::string text;
    const std::vector<std::uint8_t> rgba = noise(std::size_t{8} * 8 * 4, 4);
    const Target t(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

    // Pinned as found: what lies outside the image is left as the caller had it.
    text += std::format("outside {} {}\n", bytes_hash(read_rgba(-2, 5, 6, 6)), error_text());
    text += std::format("all outside {} {}\n", bytes_hash(read_rgba(20, 20, 2, 2)), error_text());
    glPixelStorei(kGlPackAlignment, 8);
    text += std::format("aligned {} {}\n", bytes_hash(read_rgba(1, 1, 3, 3)), error_text());
    glPixelStorei(kGlPackAlignment, 4);
    std::vector<std::uint8_t> pixels(256, 0xAB);

    glReadPixels(0, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    text += std::format("rgb {}\n", error_text());
    glReadPixels(0, 0, 2, 2, GL_RGBA, GL_FLOAT, pixels.data());
    text += std::format("float from bytes {}\n", error_text());
    // Pinned as found: an empty read is GL_INVALID_ENUM.
    glReadPixels(0, 0, 0, 2, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    text += std::format("empty {} {}\n", error_text(), bytes_hash(pixels));
    pin("reads", text, R"(outside 204fb0ee6aa63ded 0000
all outside d6bde22cea881035 0000
aligned 896f1ccb2f1e0b84 0000
rgb 0500
float from bytes 0500
empty 0500 f0f4b51c5c9a7025
)");
}

// Clears under a scissor box and a colour mask.
void test_clears() {
    std::string text;
    const Target t(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    glClear(kGlColourBit);
    text += std::format("whole {}\n", picture(8));
    glEnable(GL_SCISSOR_TEST);
    glScissor(2, 1, 3, 4);
    glClearColor(1.0f, 0.0f, 0.0f, 0.0f);
    glClear(kGlColourBit);
    text += std::format("scissor {}\n", picture(8));
    glScissor(-4, 6, 6, 9);
    glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    glClearColor(0.0f, 1.0f, 1.0f, 0.5f);
    glClear(kGlColourBit);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
    text += std::format("masked {} {}\n", picture(8), error_text());
    pin("clears", text, R"(whole 8b4cb23bbcf890e5
scissor aa9e8b5033063625
masked 436ef76500af50d5 0000
)");
}

// Copies from a framebuffer into a texture: one format, two formats, and clipped.
void test_copies() {
    std::string text;
    const std::vector<std::uint8_t> rgba = noise(std::size_t{8} * 8 * 4, 5);
    const std::vector<std::uint8_t> other = noise(std::size_t{8} * 8 * 4, 6);
    const Target source(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    const Target same(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, other.data());

    glBindFramebuffer(GL_FRAMEBUFFER, source.framebuffer);
    glBindTexture(GL_TEXTURE_2D, same.texture);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 1, 2, 3, 1, 4, 3);
    text += std::format("same {}\n", error_text());
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 6, 6, 5, 5, 4, 4);
    text += std::format("clipped {}\n", error_text());
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, -2, 0, -1, 0, 3, 3);
    text += std::format("negative {}\n", error_text());
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 0, 3);
    text += std::format("empty {}\n", error_text());
    glBindFramebuffer(GL_FRAMEBUFFER, same.framebuffer);
    text += std::format("same picture {}\n", picture(8));

    // Into a half float texture, which goes through a blit.
    const Target half(GL_RGBA16F, 8, 8, GL_RGBA, GL_FLOAT, nullptr);

    glBindFramebuffer(GL_FRAMEBUFFER, source.framebuffer);
    glBindTexture(GL_TEXTURE_2D, half.texture);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, 5, 5);
    text += std::format("converted {}\n", error_text());
    glBindFramebuffer(GL_FRAMEBUFFER, half.framebuffer);
    text += std::format("converted picture {}\n", picture(8));
    pin("copies", text, R"(same 0000
clipped 0000
negative 0000
empty 0000
same picture ade1a9f525b63aca
converted 0000
converted picture 2c75e124f9ec1165
)");
}

// Returns the lines of test_blits for a multisampled frame of one colour: read directly, which is
// refused, and resolved into `target`.
std::string resolve_lines(const Target& target) {
    std::string text;

    // A multisampled frame of one colour, resolved.
    GLuint renderbuffer = 0;
    GLuint framebuffer = 0;

    glGenRenderbuffers(1, &renderbuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, 16, 16);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
    glClearColor(0.5f, 0.25f, 1.0f, 1.0f);
    glClear(kGlColourBit);
    std::vector<std::uint8_t> pixels(64, 0xAB);

    glReadPixels(0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    text += std::format("read multisampled {}\n", error_text());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
    glBlitFramebuffer(0, 0, 16, 16, 0, 0, 16, 16, kGlColourBit, kGlNearest);
    text += std::format("resolve {}\n", error_text());
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    text += std::format("resolved {}\n", picture(16));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &renderbuffer);

    return text;
}

// Blits: scaled, mirrored, clipped, and a multisampled frame resolved.
void test_blits() {
    std::string text;
    const std::vector<std::uint8_t> rgba = noise(std::size_t{8} * 8 * 4, 7);
    const Target source(GL_RGBA8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    const Target target(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    // Pinned as found: making the two targets leaves GL_INVALID_OPERATION.
    text += std::format("targets {}\n", error_text());

    // Each blit from the source into the cleared target, and the picture it leaves.
    const auto blit = [&](const char* name, std::array<int, 8> r) {
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(kGlColourBit);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source.framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
        glBlitFramebuffer(r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], kGlColourBit, kGlNearest);
        const std::string error = error_text();

        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        text += std::format("{} {} {}\n", name, picture(16), error);
    };

    blit("scaled", {0, 0, 8, 8, 0, 0, 16, 16});
    blit("same size", {0, 0, 8, 8, 4, 4, 12, 12});
    blit("mirrored", {0, 0, 8, 8, 16, 0, 0, 16});
    blit("flipped source", {8, 8, 0, 0, 0, 0, 8, 8});
    // Pinned as found: a source past the edge is clipped without moving the target rectangle,
    // so this gives the scaled picture.
    blit("clipped", {-4, -4, 12, 12, 0, 0, 16, 16});
    blit("part", {2, 1, 5, 7, 3, 3, 9, 15});

    text += resolve_lines(target);
    pin("blits", text, R"(targets 0502
scaled c3a79f715a56b625 0000
same size cdac7746633375c2 0000
mirrored be879c1c56118a65 0000
flipped source d4ec70ef64a35d4a 0000
clipped c3a79f715a56b625 0000
part e12a86bf5da3dc5d 0000
read multisampled 0500
resolve 0000
resolved 750ecd82edc9ee65
)");
}

// Runs the pins in order; the CPU ones first, then those that need the Vulkan backend.
int run_tests() {
    test_material_sources();
    test_vertex_formats();
    test_texel_sizes();

    openrac::test::GlContext context;
    std::string error;

    // No Vulkan here: the rest needs the backend.
    if (!context.open(error, 64, 64) || !vk::active()) {
        std::printf("SKIP: Vulkan unavailable: %s\n", error.c_str());
        return openrac::test::failures() != 0 ? openrac::test::result() : openrac::test::kSkip;
    }

    test_internal_formats();
    test_queries();
    test_uploads();
    test_compressed();
    test_reads();
    test_clears();
    test_copies();
    test_blits();
    CHECK(vk::submission_counters().validation_errors == 0);

    return openrac::test::result();
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    // An exception from the backend fails the test with its message instead of aborting the run.
    try {
        return run_tests();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "unexpected exception: %s\n", error.what());
    } catch (...) {
        std::fprintf(stderr, "unexpected exception\n");
    }

    return 1;
}
