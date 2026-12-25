// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// OpenGL's types and numbers, as far as this folder uses them, from Khronos' headers. Written here
// because the systems' own headers differ, and Windows' stops at OpenGL 1.1.

#pragma once

#include <cstddef>
#include <cstdint>

// How OpenGL's functions are called.
#if defined(_WIN32)
#define OPENRAC_OPENGL_CALL __stdcall
#else
#define OPENRAC_OPENGL_CALL
#endif

namespace openrac::renderer::gpu::opengl {

using GLenum = unsigned;
using GLboolean = unsigned char;
using GLbitfield = unsigned;
using GLint = int;
using GLuint = unsigned;
using GLsizei = int;
using GLfloat = float;
using GLuint64 = std::uint64_t;
using GLchar = char;
using GLintptr = std::ptrdiff_t;
using GLsizeiptr = std::ptrdiff_t;

inline constexpr GLboolean GL_FALSE = 0;
inline constexpr GLboolean GL_TRUE = 1;
inline constexpr GLint GL_NONE = 0;
inline constexpr GLenum GL_NO_ERROR = 0;
inline constexpr GLenum GL_OUT_OF_MEMORY = 0x0505;

// What the context says of itself.
inline constexpr GLenum GL_RENDERER = 0x1F01;
inline constexpr GLenum GL_VERSION = 0x1F02;
inline constexpr GLenum GL_EXTENSIONS = 0x1F03;
inline constexpr GLenum GL_NUM_EXTENSIONS = 0x821D;
inline constexpr GLenum GL_MAX_TEXTURE_SIZE = 0x0D33;
inline constexpr GLenum GL_MAX_TEXTURE_BUFFER_SIZE = 0x8C2B;
inline constexpr GLenum GL_MAX_TEXTURE_MAX_ANISOTROPY = 0x84FF;
inline constexpr GLenum GL_MAX_SAMPLES = 0x8D57;

// Times.
inline constexpr GLenum GL_TIME_ELAPSED = 0x88BF;
inline constexpr GLenum GL_QUERY_RESULT = 0x8866;
inline constexpr GLenum GL_QUERY_RESULT_AVAILABLE = 0x8867;

// Shapes and indices.
inline constexpr GLenum GL_LINES = 0x0001;
inline constexpr GLenum GL_TRIANGLES = 0x0004;
inline constexpr GLenum GL_TRIANGLE_STRIP = 0x0005;
inline constexpr GLenum GL_UNSIGNED_BYTE = 0x1401;
inline constexpr GLenum GL_UNSIGNED_SHORT = 0x1403;
inline constexpr GLenum GL_INT = 0x1404;
inline constexpr GLenum GL_UNSIGNED_INT = 0x1405;
inline constexpr GLenum GL_FLOAT = 0x1406;
inline constexpr GLenum GL_HALF_FLOAT = 0x140B;

// What is switched on and off.
inline constexpr GLenum GL_CULL_FACE = 0x0B44;
inline constexpr GLenum GL_DEPTH_TEST = 0x0B71;
inline constexpr GLenum GL_STENCIL_TEST = 0x0B90;
inline constexpr GLenum GL_BLEND = 0x0BE2;
inline constexpr GLenum GL_SCISSOR_TEST = 0x0C11;
inline constexpr GLenum GL_CLIP_DISTANCE0 = 0x3000;
inline constexpr GLenum GL_DEPTH_CLAMP = 0x864F;
inline constexpr GLenum GL_FRAMEBUFFER_SRGB = 0x8DB9;

// Comparisons, faces and the stencil.
inline constexpr GLenum GL_NEVER = 0x0200;
inline constexpr GLenum GL_LESS = 0x0201;
inline constexpr GLenum GL_EQUAL = 0x0202;
inline constexpr GLenum GL_GREATER = 0x0204;
inline constexpr GLenum GL_NOTEQUAL = 0x0205;
inline constexpr GLenum GL_GEQUAL = 0x0206;
inline constexpr GLenum GL_ALWAYS = 0x0207;
inline constexpr GLenum GL_FRONT = 0x0404;
inline constexpr GLenum GL_BACK = 0x0405;
inline constexpr GLenum GL_FRONT_AND_BACK = 0x0408;
inline constexpr GLenum GL_KEEP = 0x1E00;
inline constexpr GLenum GL_INCR_WRAP = 0x8507;
inline constexpr GLenum GL_DECR_WRAP = 0x8508;
inline constexpr GLenum GL_LINE = 0x1B01;
inline constexpr GLenum GL_FILL = 0x1B02;
inline constexpr GLenum GL_LOWER_LEFT = 0x8CA1;
inline constexpr GLenum GL_NEGATIVE_ONE_TO_ONE = 0x935E;
inline constexpr GLenum GL_ZERO_TO_ONE = 0x935F;

// Blends.
inline constexpr GLenum GL_ZERO = 0;
inline constexpr GLenum GL_ONE = 1;
inline constexpr GLenum GL_SRC_COLOR = 0x0300;
inline constexpr GLenum GL_SRC_ALPHA = 0x0302;
inline constexpr GLenum GL_ONE_MINUS_SRC_ALPHA = 0x0303;
inline constexpr GLenum GL_DST_ALPHA = 0x0304;
inline constexpr GLenum GL_ONE_MINUS_DST_ALPHA = 0x0305;
inline constexpr GLenum GL_DST_COLOR = 0x0306;
inline constexpr GLenum GL_CONSTANT_COLOR = 0x8001;
inline constexpr GLenum GL_CONSTANT_ALPHA = 0x8003;
inline constexpr GLenum GL_ONE_MINUS_CONSTANT_ALPHA = 0x8004;
inline constexpr GLenum GL_FUNC_ADD = 0x8006;
inline constexpr GLenum GL_FUNC_SUBTRACT = 0x800A;
inline constexpr GLenum GL_FUNC_REVERSE_SUBTRACT = 0x800B;

// Buffers.
inline constexpr GLenum GL_ARRAY_BUFFER = 0x8892;
inline constexpr GLenum GL_ELEMENT_ARRAY_BUFFER = 0x8893;
inline constexpr GLenum GL_COPY_WRITE_BUFFER = 0x8F37;
inline constexpr GLenum GL_STREAM_DRAW = 0x88E0;
inline constexpr GLenum GL_STATIC_DRAW = 0x88E4;

// Textures and how they are read.
inline constexpr GLenum GL_TEXTURE0 = 0x84C0;
inline constexpr GLenum GL_TEXTURE_2D = 0x0DE1;
inline constexpr GLenum GL_TEXTURE_BUFFER = 0x8C2A;
inline constexpr GLenum GL_TEXTURE_MAG_FILTER = 0x2800;
inline constexpr GLenum GL_TEXTURE_MIN_FILTER = 0x2801;
inline constexpr GLenum GL_TEXTURE_WRAP_S = 0x2802;
inline constexpr GLenum GL_TEXTURE_WRAP_T = 0x2803;
inline constexpr GLenum GL_TEXTURE_MAX_LEVEL = 0x813D;
inline constexpr GLenum GL_TEXTURE_MAX_ANISOTROPY = 0x84FE;
inline constexpr GLenum GL_NEAREST = 0x2600;
inline constexpr GLenum GL_LINEAR = 0x2601;
inline constexpr GLenum GL_NEAREST_MIPMAP_NEAREST = 0x2700;
inline constexpr GLenum GL_LINEAR_MIPMAP_LINEAR = 0x2703;
inline constexpr GLenum GL_REPEAT = 0x2901;
inline constexpr GLenum GL_CLAMP_TO_EDGE = 0x812F;
inline constexpr GLenum GL_UNPACK_ALIGNMENT = 0x0CF5;
inline constexpr GLenum GL_PACK_ALIGNMENT = 0x0D05;

// The channels and the types of pixels handed over.
inline constexpr GLenum GL_RED = 0x1903;
inline constexpr GLenum GL_RG = 0x8227;
inline constexpr GLenum GL_RGB = 0x1907;
inline constexpr GLenum GL_RGBA = 0x1908;
inline constexpr GLenum GL_RED_INTEGER = 0x8D94;
inline constexpr GLenum GL_RGBA_INTEGER = 0x8D99;
inline constexpr GLenum GL_DEPTH_COMPONENT = 0x1902;
inline constexpr GLenum GL_DEPTH_STENCIL = 0x84F9;
inline constexpr GLenum GL_UNSIGNED_INT_24_8 = 0x84FA;
inline constexpr GLenum GL_UNSIGNED_INT_10F_11F_11F_REV = 0x8C3B;
inline constexpr GLenum GL_FLOAT_32_UNSIGNED_INT_24_8_REV = 0x8DAD;

// How the GPU keeps pixels.
inline constexpr GLenum GL_RGBA8 = 0x8058;
inline constexpr GLenum GL_R8 = 0x8229;
inline constexpr GLenum GL_RG16 = 0x822C;
inline constexpr GLenum GL_R32F = 0x822E;
inline constexpr GLenum GL_RG16F = 0x822F;
inline constexpr GLenum GL_RG32F = 0x8230;
inline constexpr GLenum GL_R32UI = 0x8236;
inline constexpr GLenum GL_RGBA32F = 0x8814;
inline constexpr GLenum GL_RGBA16F = 0x881A;
inline constexpr GLenum GL_R11F_G11F_B10F = 0x8C3A;
inline constexpr GLenum GL_RGBA32UI = 0x8D70;
inline constexpr GLenum GL_DEPTH_COMPONENT24 = 0x81A6;
inline constexpr GLenum GL_DEPTH24_STENCIL8 = 0x88F0;
inline constexpr GLenum GL_DEPTH_COMPONENT32F = 0x8CAC;
inline constexpr GLenum GL_DEPTH32F_STENCIL8 = 0x8CAD;
inline constexpr GLenum GL_COMPRESSED_RGBA_S3TC_DXT1 = 0x83F1;
inline constexpr GLenum GL_COMPRESSED_RGBA_S3TC_DXT3 = 0x83F2;
inline constexpr GLenum GL_COMPRESSED_RGBA_S3TC_DXT5 = 0x83F3;
inline constexpr GLenum GL_COMPRESSED_RGBA_BPTC_UNORM = 0x8E8C;
inline constexpr GLenum GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT = 0x8E8F;
inline constexpr GLenum GL_COMPRESSED_RGBA_ASTC_4x4 = 0x93B0;
inline constexpr GLenum GL_COMPRESSED_RGBA_ASTC_8x8 = 0x93B7;

// Framebuffers.
inline constexpr GLbitfield GL_DEPTH_BUFFER_BIT = 0x0100;
inline constexpr GLbitfield GL_STENCIL_BUFFER_BIT = 0x0400;
inline constexpr GLbitfield GL_COLOR_BUFFER_BIT = 0x4000;
inline constexpr GLenum GL_COLOR = 0x1800;
inline constexpr GLenum GL_DEPTH = 0x1801;
inline constexpr GLenum GL_STENCIL = 0x1802;
inline constexpr GLenum GL_READ_FRAMEBUFFER = 0x8CA8;
inline constexpr GLenum GL_DRAW_FRAMEBUFFER = 0x8CA9;
inline constexpr GLenum GL_RENDERBUFFER = 0x8D41;
inline constexpr GLenum GL_COLOR_ATTACHMENT0 = 0x8CE0;
inline constexpr GLenum GL_DEPTH_ATTACHMENT = 0x8D00;
inline constexpr GLenum GL_STENCIL_ATTACHMENT = 0x8D20;
inline constexpr GLenum GL_DEPTH_STENCIL_ATTACHMENT = 0x821A;
inline constexpr GLenum GL_FRAMEBUFFER_COMPLETE = 0x8CD5;

// Programs and the types of their constants.
inline constexpr GLenum GL_FRAGMENT_SHADER = 0x8B30;
inline constexpr GLenum GL_VERTEX_SHADER = 0x8B31;
inline constexpr GLenum GL_COMPILE_STATUS = 0x8B81;
inline constexpr GLenum GL_LINK_STATUS = 0x8B82;
inline constexpr GLenum GL_COMPLETION_STATUS_KHR = 0x91B1;
inline constexpr GLenum GL_INFO_LOG_LENGTH = 0x8B84;
inline constexpr GLenum GL_ACTIVE_UNIFORMS = 0x8B86;
inline constexpr GLenum GL_ACTIVE_UNIFORM_MAX_LENGTH = 0x8B87;
inline constexpr GLenum GL_PROGRAM_BINARY_RETRIEVABLE_HINT = 0x8257;
inline constexpr GLenum GL_PROGRAM_BINARY_LENGTH = 0x8741;
inline constexpr GLenum GL_NUM_PROGRAM_BINARY_FORMATS = 0x87FE;
inline constexpr GLenum GL_FLOAT_VEC2 = 0x8B50;
inline constexpr GLenum GL_FLOAT_VEC3 = 0x8B51;
inline constexpr GLenum GL_FLOAT_VEC4 = 0x8B52;
inline constexpr GLenum GL_INT_VEC2 = 0x8B53;
inline constexpr GLenum GL_INT_VEC3 = 0x8B54;
inline constexpr GLenum GL_INT_VEC4 = 0x8B55;
inline constexpr GLenum GL_BOOL = 0x8B56;
inline constexpr GLenum GL_FLOAT_MAT3 = 0x8B5B;
inline constexpr GLenum GL_FLOAT_MAT4 = 0x8B5C;
inline constexpr GLenum GL_SAMPLER_2D = 0x8B5E;
inline constexpr GLenum GL_SAMPLER_BUFFER = 0x8DC2;
inline constexpr GLenum GL_UNSIGNED_INT_SAMPLER_BUFFER = 0x8DD8;

}  // namespace openrac::renderer::gpu::opengl
