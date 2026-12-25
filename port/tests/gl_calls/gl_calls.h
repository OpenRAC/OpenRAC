// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// OpenGL's calls for the tests, carried out by the Vulkan backend: a test puts the backend into a
// state, or draws a picture, that no renderer asks polaris/gpu for. The game has none of them.

#pragma once

#include "tests/gl_calls/gl_numbers.h"

namespace openrac::gl {

// NOLINTBEGIN(readability-identifier-naming): OpenGL's own names

// The state of draws, queries and glFinish.
void glBlendEquation(GLenum mode);
void glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da);
void glColorMask(GLboolean r, GLboolean gr, GLboolean b, GLboolean a);
void glCullFace(GLenum mode);
void glDepthFunc(GLenum f);
void glDepthMask(GLboolean flag);
void glDisable(GLenum cap);
void glEnable(GLenum cap);
void glFinish();
void glFrontFace(GLenum mode);
GLenum glGetError();
void glGetIntegerv(GLenum name, GLint* data);
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void glStencilFunc(GLenum func, GLint ref, GLuint mask);
void glStencilMask(GLuint mask);
void glStencilOpSeparate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass);
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h);

// Textures and samplers.
void glActiveTexture(GLenum unit);
void glBindSampler(GLuint unit, GLuint sampler);
void glBindTexture(GLenum target, GLuint name);
void glCompressedTexImage2D(
    GLenum target,
    GLint level,
    GLenum internal,
    GLsizei width,
    GLsizei height,
    GLint border,
    GLsizei size,
    const void* pixels
);
void glCompressedTexSubImage2D(
    GLenum target,
    GLint level,
    GLint x,
    GLint y,
    GLsizei width,
    GLsizei height,
    GLenum internal,
    GLsizei size,
    const void* pixels
);
void glCopyTexSubImage2D(
    GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h
);
void glDeleteSamplers(GLsizei n, const GLuint* names);
void glDeleteTextures(GLsizei n, const GLuint* names);
void glGenSamplers(GLsizei n, GLuint* names);
void glGenTextures(GLsizei n, GLuint* names);
void glGenerateMipmap(GLenum target);
void glPixelStorei(GLenum name, GLint value);
void glSamplerParameteri(GLuint sampler, GLenum name, GLint value);
void glTexBuffer(GLenum target, GLenum format, GLuint buffer);
void glTexImage2D(
    GLenum target,
    GLint level,
    GLint internal,
    GLsizei w,
    GLsizei h,
    GLint,
    GLenum format,
    GLenum type,
    const void* pixels
);
void glTexParameteri(GLenum target, GLenum name, GLint value);
void glTexSubImage2D(
    GLenum target,
    GLint level,
    GLint x,
    GLint y,
    GLsizei w,
    GLsizei h,
    GLenum format,
    GLenum type,
    const void* pixels
);

// Buffers, vertex arrays and draws.
void glBindBuffer(GLenum target, GLuint name);
void glBindBufferBase(GLenum target, GLuint index, GLuint buffer);
void glBindVertexArray(GLuint name);
void glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage);
void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data);
void glDeleteBuffers(GLsizei n, const GLuint* names);
void glDeleteVertexArrays(GLsizei n, const GLuint* names);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices);
void glEnableVertexAttribArray(GLuint index);
void glGenBuffers(GLsizei n, GLuint* names);
void glGenVertexArrays(GLsizei n, GLuint* names);
void glVertexAttribDivisor(GLuint index, GLuint divisor);
void glVertexAttribPointer(
    GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer
);

// Shaders, programs, uniforms and compute.
void glDeleteProgram(GLuint program);
void glDispatchCompute(GLuint x, GLuint y, GLuint z);
void glGetProgramiv(GLuint name, GLenum what, GLint* out);
GLuint glGetUniformBlockIndex(GLuint program, const GLchar* name);
void glMemoryBarrier(GLbitfield barriers);
void glUniform1f(GLint location, GLfloat v);
void glUniform1i(GLint location, GLint v);
void glUniform1ui(GLint location, GLuint v);
void glUniform2f(GLint location, GLfloat a, GLfloat b);
void glUniform3f(GLint location, GLfloat a, GLfloat b, GLfloat c);
void glUniform4f(GLint location, GLfloat a, GLfloat b, GLfloat c, GLfloat d);
void glUniform4fv(GLint location, GLsizei count, const GLfloat* v);
void glUniformBlockBinding(GLuint program, GLuint block, GLuint binding);
void glUniformMatrix4fv(GLint location, GLsizei count, GLboolean /*transpose*/, const GLfloat* v);
void glUseProgram(GLuint program);

// Framebuffers, renderbuffers, clears and copies.
void glBindFramebuffer(GLenum target, GLuint name);
void glBindRenderbuffer(GLenum, GLuint name);
void glBlitFramebuffer(
    GLint sx0,
    GLint sy0,
    GLint sx1,
    GLint sy1,
    GLint dx0,
    GLint dy0,
    GLint dx1,
    GLint dy1,
    GLbitfield mask,
    GLenum filter
);
GLenum glCheckFramebufferStatus(GLenum target);
void glClear(GLbitfield mask);
void glClearColor(GLfloat r, GLfloat gr, GLfloat b, GLfloat a);
void glClearDepth(GLdouble d);
void glClearStencil(GLint s);
void glDeleteFramebuffers(GLsizei n, const GLuint* names);
void glDeleteRenderbuffers(GLsizei n, const GLuint* names);
void glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum, GLuint renderbuffer);
void glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum, GLuint texture, GLint);
void glGenFramebuffers(GLsizei n, GLuint* names);
void glGenRenderbuffers(GLsizei n, GLuint* names);
void glInvalidateFramebuffer(GLenum target, GLsizei count, const GLenum* attachments);
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* pixels);
void glRenderbufferStorageMultisample(GLenum, GLsizei samples, GLenum format, GLsizei w, GLsizei h);

// NOLINTEND(readability-identifier-naming)

}  // namespace openrac::gl
