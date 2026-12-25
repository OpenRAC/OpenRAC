// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The OpenGL functions this folder calls. OpenGL 4.1 core and OpenGL ES 3.2 both have the required
// ones; the optional ones are null where the context lacks them.

#pragma once

#include <string>

#include "polaris/backends/opengl/numbers.h"
#include "polaris/backends/opengl/opengl.h"

namespace openrac::renderer::gpu::opengl {

// The functions every context has: return type, name without "gl", parameters.
// clang-format off
#define OPENRAC_OPENGL_REQUIRED(X)                                                                 \
    X(const unsigned char*, GetString, (GLenum name))                                              \
    X(const unsigned char*, GetStringi, (GLenum name, GLuint index))                               \
    X(void, GetIntegerv, (GLenum name, GLint* value))                                              \
    X(void, GetFloatv, (GLenum name, GLfloat* value))                                              \
    X(GLenum, GetError, ())                                                                        \
    X(void, Enable, (GLenum what))                                                                 \
    X(void, Disable, (GLenum what))                                                                \
    X(void, Finish, ())                                                                            \
    X(void, Clear, (GLbitfield pictures))                                                          \
    X(void, ClearColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a))                              \
    X(void, ClearDepthf, (GLfloat depth))                                                          \
    X(void, ClearStencil, (GLint value))                                                           \
    X(void, Viewport, (GLint x, GLint y, GLsizei width, GLsizei height))                           \
    X(void, Scissor, (GLint x, GLint y, GLsizei width, GLsizei height))                            \
    X(void, DepthFunc, (GLenum compare))                                                           \
    X(void, DepthMask, (GLboolean on))                                                             \
    X(void, ColorMask, (GLboolean r, GLboolean g, GLboolean b, GLboolean a))                       \
    X(void, StencilFunc, (GLenum compare, GLint value, GLuint mask))                               \
    X(void, StencilOpSeparate, (GLenum face, GLenum fail, GLenum depth_fail, GLenum pass))         \
    X(void, StencilMask, (GLuint mask))                                                            \
    X(void, BlendFuncSeparate, (GLenum source, GLenum target, GLenum source_a, GLenum target_a))   \
    X(void, BlendEquation, (GLenum op))                                                            \
    X(void, BlendColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a))                              \
    X(void, CullFace, (GLenum face))                                                               \
    X(void, PixelStorei, (GLenum name, GLint value))                                               \
    X(void, ReadPixels, (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format,           \
                         GLenum type, void* pixels))                                               \
    X(void, GenTextures, (GLsizei count, GLuint* names))                                           \
    X(void, DeleteTextures, (GLsizei count, const GLuint* names))                                  \
    X(void, ActiveTexture, (GLenum unit))                                                          \
    X(void, BindTexture, (GLenum target, GLuint name))                                             \
    X(void, TexImage2D, (GLenum target, GLint level, GLint internal, GLsizei width,                \
                         GLsizei height, GLint border, GLenum format, GLenum type,                 \
                         const void* pixels))                                                      \
    X(void, TexSubImage2D, (GLenum target, GLint level, GLint x, GLint y, GLsizei width,           \
                            GLsizei height, GLenum format, GLenum type, const void* pixels))       \
    X(void, CompressedTexImage2D, (GLenum target, GLint level, GLenum internal, GLsizei width,     \
                                   GLsizei height, GLint border, GLsizei size,                     \
                                   const void* pixels))                                            \
    X(void, CompressedTexSubImage2D, (GLenum target, GLint level, GLint x, GLint y, GLsizei width, \
                                      GLsizei height, GLenum internal, GLsizei size,               \
                                      const void* pixels))                                         \
    X(void, CopyTexSubImage2D, (GLenum target, GLint level, GLint to_x, GLint to_y, GLint x,       \
                                GLint y, GLsizei width, GLsizei height))                           \
    X(void, TexParameteri, (GLenum target, GLenum name, GLint value))                              \
    X(void, TexParameterf, (GLenum target, GLenum name, GLfloat value))                            \
    X(void, GenerateMipmap, (GLenum target))                                                       \
    X(void, TexBuffer, (GLenum target, GLenum internal, GLuint buffer))                            \
    X(void, GenSamplers, (GLsizei count, GLuint* names))                                           \
    X(void, DeleteSamplers, (GLsizei count, const GLuint* names))                                  \
    X(void, BindSampler, (GLuint unit, GLuint name))                                               \
    X(void, SamplerParameteri, (GLuint sampler, GLenum name, GLint value))                         \
    X(void, GenBuffers, (GLsizei count, GLuint* names))                                            \
    X(void, DeleteBuffers, (GLsizei count, const GLuint* names))                                   \
    X(void, BindBuffer, (GLenum target, GLuint name))                                              \
    X(void, BufferData, (GLenum target, GLsizeiptr size, const void* bytes, GLenum usage))         \
    X(void, BufferSubData, (GLenum target, GLintptr offset, GLsizeiptr size, const void* bytes))   \
    X(void, GenVertexArrays, (GLsizei count, GLuint* names))                                       \
    X(void, DeleteVertexArrays, (GLsizei count, const GLuint* names))                              \
    X(void, BindVertexArray, (GLuint name))                                                        \
    X(void, EnableVertexAttribArray, (GLuint input))                                               \
    X(void, DisableVertexAttribArray, (GLuint input))                                              \
    X(void, VertexAttribPointer, (GLuint input, GLint size, GLenum type, GLboolean normalized,     \
                                  GLsizei stride, const void* offset))                             \
    X(void, VertexAttribIPointer, (GLuint input, GLint size, GLenum type, GLsizei stride,          \
                                   const void* offset))                                            \
    X(void, VertexAttribDivisor, (GLuint input, GLuint divisor))                                   \
    X(void, DrawArraysInstanced, (GLenum shape, GLint first, GLsizei count, GLsizei instances))    \
    X(void, DrawElementsInstanced, (GLenum shape, GLsizei count, GLenum type, const void* first,   \
                                    GLsizei instances))                                            \
    X(void, DrawElementsBaseVertex, (GLenum shape, GLsizei count, GLenum type, const void* first,  \
                                     GLint base))                                                  \
    X(GLuint, CreateShader, (GLenum stage))                                                        \
    X(void, ShaderSource, (GLuint shader, GLsizei count, const GLchar* const* texts,               \
                           const GLint* lengths))                                                  \
    X(void, CompileShader, (GLuint shader))                                                        \
    X(void, GetShaderiv, (GLuint shader, GLenum name, GLint* value))                               \
    X(void, GetShaderInfoLog, (GLuint shader, GLsizei size, GLsizei* length, GLchar* log))         \
    X(void, DeleteShader, (GLuint shader))                                                         \
    X(GLuint, CreateProgram, ())                                                                   \
    X(void, AttachShader, (GLuint program, GLuint shader))                                         \
    X(void, DetachShader, (GLuint program, GLuint shader))                                         \
    X(void, LinkProgram, (GLuint program))                                                         \
    X(void, GetProgramiv, (GLuint program, GLenum name, GLint* value))                             \
    X(void, GetProgramInfoLog, (GLuint program, GLsizei size, GLsizei* length, GLchar* log))       \
    X(void, ProgramParameteri, (GLuint program, GLenum name, GLint value))                         \
    X(void, GetProgramBinary, (GLuint program, GLsizei size, GLsizei* length, GLenum* format,      \
                               void* bytes))                                                       \
    X(void, ProgramBinary, (GLuint program, GLenum format, const void* bytes, GLsizei size))       \
    X(void, DeleteProgram, (GLuint program))                                                       \
    X(void, UseProgram, (GLuint program))                                                          \
    X(void, GetActiveUniform, (GLuint program, GLuint index, GLsizei size, GLsizei* length,        \
                               GLint* count, GLenum* type, GLchar* name))                          \
    X(GLint, GetUniformLocation, (GLuint program, const GLchar* name))                             \
    X(void, ProgramUniform1iv, (GLuint program, GLint at, GLsizei count, const GLint* values))     \
    X(void, ProgramUniform2iv, (GLuint program, GLint at, GLsizei count, const GLint* values))     \
    X(void, ProgramUniform3iv, (GLuint program, GLint at, GLsizei count, const GLint* values))     \
    X(void, ProgramUniform4iv, (GLuint program, GLint at, GLsizei count, const GLint* values))     \
    X(void, ProgramUniform1uiv, (GLuint program, GLint at, GLsizei count, const GLuint* values))   \
    X(void, ProgramUniform1fv, (GLuint program, GLint at, GLsizei count, const GLfloat* values))   \
    X(void, ProgramUniform2fv, (GLuint program, GLint at, GLsizei count, const GLfloat* values))   \
    X(void, ProgramUniform3fv, (GLuint program, GLint at, GLsizei count, const GLfloat* values))   \
    X(void, ProgramUniform4fv, (GLuint program, GLint at, GLsizei count, const GLfloat* values))   \
    X(void, ProgramUniformMatrix3fv, (GLuint program, GLint at, GLsizei count,                     \
                                      GLboolean transpose, const GLfloat* values))                 \
    X(void, ProgramUniformMatrix4fv, (GLuint program, GLint at, GLsizei count,                     \
                                      GLboolean transpose, const GLfloat* values))                 \
    X(void, GenFramebuffers, (GLsizei count, GLuint* names))                                       \
    X(void, DeleteFramebuffers, (GLsizei count, const GLuint* names))                              \
    X(void, BindFramebuffer, (GLenum target, GLuint name))                                         \
    X(void, FramebufferTexture2D, (GLenum target, GLenum attachment, GLenum kind, GLuint texture,  \
                                   GLint level))                                                   \
    X(void, FramebufferRenderbuffer, (GLenum target, GLenum attachment, GLenum kind,               \
                                      GLuint surface))                                             \
    X(GLenum, CheckFramebufferStatus, (GLenum target))                                             \
    X(void, BlitFramebuffer, (GLint from_x0, GLint from_y0, GLint from_x1, GLint from_y1,          \
                              GLint to_x0, GLint to_y0, GLint to_x1, GLint to_y1,                  \
                              GLbitfield pictures, GLenum filter))                                 \
    X(void, DrawBuffers, (GLsizei count, const GLenum* attachments))                               \
    X(void, ReadBuffer, (GLenum attachment))                                                       \
    X(void, GenRenderbuffers, (GLsizei count, GLuint* names))                                      \
    X(void, DeleteRenderbuffers, (GLsizei count, const GLuint* names))                             \
    X(void, BindRenderbuffer, (GLenum target, GLuint name))                                        \
    X(void, RenderbufferStorageMultisample, (GLenum target, GLsizei samples, GLenum internal,      \
                                             GLsizei width, GLsizei height))                       \
    X(void, GenQueries, (GLsizei count, GLuint* names))                                            \
    X(void, DeleteQueries, (GLsizei count, const GLuint* names))                                   \
    X(void, BeginQuery, (GLenum target, GLuint name))                                              \
    X(void, EndQuery, (GLenum target))                                                             \
    X(void, GetQueryObjectuiv, (GLuint name, GLenum what, GLuint* value))

// The functions some contexts have.
#define OPENRAC_OPENGL_OPTIONAL(X)                                                                 \
    X(void, ClipControl, (GLenum origin, GLenum depth))                                            \
    X(void, PolygonMode, (GLenum face, GLenum mode))                                               \
    X(void, InvalidateFramebuffer, (GLenum target, GLsizei count, const GLenum* attachments))      \
    X(void, GetQueryObjectui64v, (GLuint name, GLenum what, GLuint64* value))
// clang-format on

// The loaded functions, under their names without "gl".
struct Calls {
    // NOLINTBEGIN(bugprone-macro-parentheses): `params` is a parameter list, not an expression
#define OPENRAC_OPENGL_MEMBER(ret, name, params) ret(OPENRAC_OPENGL_CALL* name) params = nullptr;
    OPENRAC_OPENGL_REQUIRED(OPENRAC_OPENGL_MEMBER)
    OPENRAC_OPENGL_OPTIONAL(OPENRAC_OPENGL_MEMBER)
#undef OPENRAC_OPENGL_MEMBER
    // NOLINTEND(bugprone-macro-parentheses)
};

// Loads the required functions into `calls`. Returns the names of those the context lacks, a space
// after each.
[[nodiscard]] std::string load_required(Loader load, Calls& calls);

}  // namespace openrac::renderer::gpu::opengl
