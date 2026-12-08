// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What ImGui's OpenGL 3 backend (backends/imgui_impl_opengl3.cpp; MIT License, Copyright (c)
// 2014-2025 Omar Cornut) does, with the calls renderer/gl/gl.h has: one program, one vertex array,
// the font's texture, a scissor per command.

#include "renderer/ui/imgui_gl.h"

#include <algorithm>
#include <cstdint>
#include <imgui.h>
#include <memory>
#include <span>
#include <vector>

#include "renderer/frame/colour_transfer.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/ui/imgui_gl_sources.h"

namespace openrac::renderer::ui::imgui_gl {
namespace {

using namespace openrac::gl;

using shader_sources::renderer_ui_imgui_gl::kVertex;

using shader_sources::renderer_ui_imgui_gl::kFragment;

struct State {
    renderer::Shader shader;
    GLuint vao = 0;
    GLuint vertices = 0;
    GLuint indices = 0;
    GLuint font = 0;
};

struct DrawDataCopy : ImDrawData {
    DrawDataCopy() = default;
    DrawDataCopy(const DrawDataCopy&) = delete;
    DrawDataCopy& operator=(const DrawDataCopy&) = delete;
    DrawDataCopy(DrawDataCopy&&) = delete;
    DrawDataCopy& operator=(DrawDataCopy&&) = delete;

    ~DrawDataCopy() {
        // The copy owns its cloned lists and frees them with it.
        for (auto* list : CmdLists) {
            IM_DELETE(list);
        }
    }
};

// The overlay's GL objects, made by init() and freed by shutdown(); null outside them. Only the
// render thread uses it.
std::unique_ptr<State>& state() {
    static std::unique_ptr<State> s;

    return s;
}

// ImGui can start a new 16-bit index range within the same vertex buffer.
void set_vertex_offset(unsigned first) {
    constexpr auto kStride = static_cast<GLsizei>(sizeof(ImDrawVert));
    const auto base = static_cast<std::uintptr_t>(first) * sizeof(ImDrawVert);

    glVertexAttribPointer(
        0,
        2,
        GL_FLOAT,
        GL_FALSE,
        kStride,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes a buffer offset as a pointer
        reinterpret_cast<const void*>(base + offsetof(ImDrawVert, pos))
    );
    glVertexAttribPointer(
        1,
        2,
        GL_FLOAT,
        GL_FALSE,
        kStride,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes a buffer offset as a pointer
        reinterpret_cast<const void*>(base + offsetof(ImDrawVert, uv))
    );
    glVertexAttribPointer(
        2,
        4,
        GL_UNSIGNED_BYTE,
        GL_TRUE,
        kStride,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes a buffer offset as a pointer
        reinterpret_cast<const void*>(base + offsetof(ImDrawVert, col))
    );
}

void set_state(const ImDrawData* data, int width, int height) {
    auto& s = state();

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    s->shader.use();
    // Display points to device coordinates, y down.
    const float l = data->DisplayPos.x;
    const float r = data->DisplayPos.x + data->DisplaySize.x;
    const float t = data->DisplayPos.y;
    const float b = data->DisplayPos.y + data->DisplaySize.y;

    const float projection[16] = {
        2.0f / (r - l),
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        2.0f / (t - b),
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        -1.0f,
        0.0f,
        (r + l) / (l - r),
        (t + b) / (b - t),
        0.0f,
        1.0f,
    };
    glUniformMatrix4fv(s->shader.uniform("projection"), 1, GL_FALSE, projection);
    glUniform1i(s->shader.uniform("tex_T0"), 0);
    glBindVertexArray(s->vao);
    glBindBuffer(GL_ARRAY_BUFFER, s->vertices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s->indices);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
}

// The font atlas as ImGui has it now, into a texture of its own.
void upload_font() {
    auto& s = state();

    ImGuiIO& io = ImGui::GetIO();
    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;

    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    glGenTextures(1, &s->font);
    glActiveTexture(GL_TEXTURE0);
    constexpr std::size_t kChannels = 4;

    upload_rgba8(
        s->font, width, height, {pixels, static_cast<std::size_t>(width) * height * kChannels}
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    io.Fonts->SetTexID(static_cast<ImTextureID>(s->font));
}

// Returns each texture `commands` sample, once, for the pass to bind.
std::vector<RasterTexture> sampled_textures(std::span<const ImDrawCmd> commands) {
    std::vector<RasterTexture> textures;

    // The pass binds each texture the run samples, once.
    for (const ImDrawCmd& command : commands) {
        const auto name = static_cast<unsigned>(command.GetTexID());

        // A command with no texture adds none.
        if (name && std::ranges::find(textures, name, &RasterTexture::name) == textures.end()) {
            textures.push_back({name});
        }
    }

    return textures;
}

// Records a consecutive run of draw commands from the uploaded ImGui list.
void draw_commands(
    std::span<const ImDrawCmd> commands,
    const ImDrawData& data,
    const RenderTarget& target,
    std::span<const RasterBuffer> geometry
) {
    // A run of empty commands draws nothing, so no pass is opened.
    if (std::ranges::none_of(commands, [](const ImDrawCmd& cmd) { return cmd.ElemCount != 0; })) {
        return;
    }

    const std::vector<RasterTexture> textures = sampled_textures(commands);
    const ImVec2 origin = data.DisplayPos;
    const ImVec2 scale = data.FramebufferScale;
    constexpr GLenum kIndexType = sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;

    raster_pass("ImGui overlay", target, {geometry, textures}, [&] {
        unsigned vertex_offset = commands.front().VtxOffset;
        set_vertex_offset(vertex_offset);

        // Each command draws its indices inside its clip rectangle.
        for (const ImDrawCmd& command : commands) {
            const float x0 = (command.ClipRect.x - origin.x) * scale.x;
            const float y0 = (command.ClipRect.y - origin.y) * scale.y;
            const float x1 = (command.ClipRect.z - origin.x) * scale.x;
            const float y1 = (command.ClipRect.w - origin.y) * scale.y;

            // A command clipped to nothing or with no indices is skipped.
            if (x1 <= x0 || y1 <= y0 || command.ElemCount == 0) {
                continue;
            }

            // Commands using the same index range share vertex state.
            if (vertex_offset != command.VtxOffset) {
                vertex_offset = command.VtxOffset;
                set_vertex_offset(vertex_offset);
            }
            glScissor(
                static_cast<GLint>(x0),
                static_cast<GLint>(static_cast<float>(target.height) - y1),
                static_cast<GLsizei>(x1 - x0),
                static_cast<GLsizei>(y1 - y0)
            );
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(command.GetTexID()));
            glDrawElements(
                GL_TRIANGLES,
                static_cast<GLsizei>(command.ElemCount),
                kIndexType,
                // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes a buffer offset as a pointer
                reinterpret_cast<const void*>(
                    static_cast<std::uintptr_t>(command.IdxOffset) * sizeof(ImDrawIdx)
                )
            );
        }
    });
}

// Uploads `list`'s vertices and indices and draws its commands into `target`, running its callbacks
// between runs of drawn commands.
void draw_list(const ImDrawList* list, const ImDrawData* data, const RenderTarget& target) {
    const auto& s = state();

    const std::size_t vertex_bytes =
        static_cast<std::size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert);
    const std::size_t index_bytes =
        static_cast<std::size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx);
    glBufferData(
        GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertex_bytes), list->VtxBuffer.Data, GL_STREAM_DRAW
    );
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(index_bytes),
        list->IdxBuffer.Data,
        GL_STREAM_DRAW
    );
    const RasterBuffer geometry[]{{s->vertices, vertex_bytes}, {s->indices, index_bytes}};

    const std::span commands(list->CmdBuffer.Data, static_cast<std::size_t>(list->CmdBuffer.Size));
    std::size_t first = 0;

    // User callbacks may change bindings or issue external GPU work between owned draws.
    for (std::size_t index = 0; index < commands.size(); ++index) {
        const ImDrawCmd& command = commands[index];

        // Commands without a callback are drawn in runs.
        if (!command.UserCallback) {
            continue;
        }

        draw_commands(commands.subspan(first, index - first), *data, target, geometry);

        // ImGui's reset marker restores the overlay's state; any other callback is run.
        if (command.UserCallback == ImDrawCallback_ResetRenderState) {
            set_state(data, target.width, target.height);
        } else {
            command.UserCallback(list, &command);
        }

        first = index + 1;
    }

    draw_commands(commands.subspan(first), *data, target, geometry);
}

}  // namespace

bool init(std::string& error) {
    auto& s = state();

    // A second init keeps the state it has.
    if (s != nullptr) {
        return true;
    }

    s = std::make_unique<State>();

    // A shader that fails to build leaves the overlay uninitialised.
    if (!s->shader.build("imgui", kVertex, kFragment, error)) {
        s.reset();
        return false;
    }

    glGenVertexArrays(1, &s->vao);
    glGenBuffers(1, &s->vertices);
    glGenBuffers(1, &s->indices);

    ImGuiIO& io = ImGui::GetIO();

    io.BackendRendererName = "openrac";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    upload_font();

    return true;
}

void reload_font() {
    auto& s = state();

    // Before init there is no font texture to rebuild.
    if (s == nullptr) {
        return;
    }

    glDeleteTextures(1, &s->font);
    s->font = 0;
    upload_font();
}

std::shared_ptr<const ImDrawData> copy_draw_data(const ImDrawData& data) {
    auto copy = std::make_shared<DrawDataCopy>();

    copy->Valid = data.Valid;
    copy->DisplayPos = data.DisplayPos;
    copy->DisplaySize = data.DisplaySize;
    copy->FramebufferScale = data.FramebufferScale;
    copy->CmdLists.reserve(data.CmdListsCount);

    // Each list is cloned, so the copy outlives ImGui's next frame.
    for (const ImDrawList* list : data.CmdLists) {
        copy->AddDrawList(list->CloneOutput());
    }

    return copy;
}

void render(const ImDrawData* data) {
    auto& s = state();

    // Before init, or with nothing to draw, the overlay is skipped.
    if (s == nullptr || data == nullptr) {
        return;
    }

    const int width = static_cast<int>(data->DisplaySize.x * data->FramebufferScale.x);
    const int height = static_cast<int>(data->DisplaySize.y * data->FramebufferScale.y);

    // A minimised window has no pixels to draw into.
    if (width <= 0 || height <= 0) {
        return;
    }

    set_state(data, width, height);
    const RenderTarget target{0, width, height};

    // Each draw list uploads its vertices and indices, then draws its commands.
    for (const ImDrawList* list : data->CmdLists) {
        draw_list(list, data, target);
    }

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glBindVertexArray(0);
}

void shutdown() {
    auto& s = state();

    // Nothing to free before init.
    if (s == nullptr) {
        return;
    }

    s->shader.release();
    glDeleteVertexArrays(1, &s->vao);
    glDeleteBuffers(1, &s->vertices);
    glDeleteBuffers(1, &s->indices);
    glDeleteTextures(1, &s->font);
    ImGuiIO& io = ImGui::GetIO();

    io.Fonts->SetTexID(0);
    io.BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
    io.BackendRendererName = nullptr;
    s.reset();
}

}  // namespace openrac::renderer::ui::imgui_gl
