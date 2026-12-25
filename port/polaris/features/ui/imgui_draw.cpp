// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What ImGui's OpenGL 3 backend (backends/imgui_impl_opengl3.cpp; MIT License, Copyright (c)
// 2014-2025 Omar Cornut) does, with polaris/gpu: one program, the font's texture, a scissor per
// command.

#include "polaris/features/ui/imgui_draw.h"

#include <array>
#include <cstddef>
#include <imgui.h>
#include <memory>
#include <span>
#include <vector>

#include "polaris/core/renderer.h"
#include "polaris/features/ui/imgui_draw_sources.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer::ui::imgui_draw {
namespace {

using shader_sources::renderer_ui_imgui_draw::kVertex;

using shader_sources::renderer_ui_imgui_draw::kFragment;

// The shader's constants, by its names.
struct Constants {
    std::array<float, 16> projection{};
};

constexpr std::array kConstants{OPENRAC_GPU_CONSTANT(Constants, projection)};

// The shader's inputs in an ImDrawVert.
constexpr std::array kFields{
    gpu::VertexField{0, gpu::VertexFormat::Float2, offsetof(ImDrawVert, pos)},
    gpu::VertexField{1, gpu::VertexFormat::Float2, offsetof(ImDrawVert, uv)},
    gpu::VertexField{2, gpu::VertexFormat::UnitByte4, offsetof(ImDrawVert, col)},
};

constexpr gpu::VertexLayout kLayout{kFields, sizeof(ImDrawVert)};

// Over the window by alpha, whose own alpha grows with what is drawn.
constexpr gpu::Blend kBlend{
    .source = gpu::Factor::SourceAlpha,
    .target = gpu::Factor::OneMinusSourceAlpha,
    .source_alpha = gpu::Factor::One,
    .target_alpha = gpu::Factor::OneMinusSourceAlpha,
};

struct State {
    gpu::Program program;
    gpu::Buffer vertices;
    gpu::Buffer indices;
    gpu::Texture font;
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

// What the overlay holds on the GPU, made by init() and freed by shutdown(); null outside them. Only the
// render thread uses it.
std::unique_ptr<State>& state() {
    static std::unique_ptr<State> s;

    return s;
}

// Returns the constants that take `data`'s display points to device coordinates, y down.
Constants constants_for(const ImDrawData& data) {
    const float l = data.DisplayPos.x;
    const float r = data.DisplayPos.x + data.DisplaySize.x;
    const float t = data.DisplayPos.y;
    const float b = data.DisplayPos.y + data.DisplaySize.y;

    return {
        .projection = {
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
        }
    };
}

// The font atlas as ImGui has it now, into a texture of its own.
void upload_font() {
    auto& s = state();

    ImGuiIO& io = ImGui::GetIO();
    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;

    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    constexpr std::size_t kChannels = 4;

    s->font.write(
        width,
        height,
        {pixels, static_cast<std::size_t>(width) * height * kChannels},
        gpu::Filter::Linear
    );
    io.Fonts->SetTexID(static_cast<ImTextureID>(s->font.id()));
}

// Draws a run of commands of the list last uploaded.
void draw_commands(
    std::span<const ImDrawCmd> commands, const ImDrawData& data, const RenderTarget& target
) {
    const auto& s = state();
    const ImVec2 origin = data.DisplayPos;
    const ImVec2 scale = data.FramebufferScale;
    const Constants constants = constants_for(data);

    constexpr auto kIndexType =
        sizeof(ImDrawIdx) == 2 ? gpu::IndexType::Bits16 : gpu::IndexType::Bits32;
    // The draws point at their textures, which therefore stay where they are.
    std::vector<unsigned> textures(commands.size());
    std::vector<gpu::Draw> draws;

    // Each command draws its indices inside its clip rectangle.
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const ImDrawCmd& command = commands[i];
        const float x0 = (command.ClipRect.x - origin.x) * scale.x;
        const float y0 = (command.ClipRect.y - origin.y) * scale.y;
        const float x1 = (command.ClipRect.z - origin.x) * scale.x;
        const float y1 = (command.ClipRect.w - origin.y) * scale.y;

        // A command clipped to nothing or with no indices is skipped.
        if (x1 <= x0 || y1 <= y0 || command.ElemCount == 0) {
            continue;
        }

        textures[i] = static_cast<unsigned>(command.GetTexID());
        draws.push_back(
            {.program = &s->program,
             .constants = gpu::constants_of(constants),
             .textures = {&textures[i], 1},
             .blend = kBlend,
             .geometry =
                 {.layout = &kLayout,
                  .vertices = &s->vertices,
                  .indices = &s->indices,
                  .index_type = kIndexType},
             .first = command.IdxOffset,
             .count = command.ElemCount,
             // A list of many vertices starts a new range for its 16-bit indices.
             .base_vertex = static_cast<int>(command.VtxOffset),
             .scissor = gpu::Rect{
                 static_cast<int>(x0),
                 static_cast<int>(static_cast<float>(target.height) - y1),
                 static_cast<int>(x1 - x0),
                 static_cast<int>(y1 - y0)
             }}
        );
    }

    gpu::draw_pass({.name = "ImGui overlay", .target = target}, draws);
}

// Uploads `list`'s vertices and indices and draws its commands into `target`, running its callbacks
// between runs of drawn commands.
void draw_list(const ImDrawList* list, const ImDrawData* data, const RenderTarget& target) {
    const auto& s = state();

    s->vertices.write(
        std::as_bytes(std::span(list->VtxBuffer.Data, list->VtxBuffer.size())), gpu::Usage::Stream
    );
    s->indices.write(
        std::as_bytes(std::span(list->IdxBuffer.Data, list->IdxBuffer.size())), gpu::Usage::Stream
    );

    const std::span commands(list->CmdBuffer.Data, static_cast<std::size_t>(list->CmdBuffer.Size));
    std::size_t first = 0;

    // User callbacks may change bindings or issue external GPU work between owned draws.
    for (std::size_t index = 0; index < commands.size(); ++index) {
        const ImDrawCmd& command = commands[index];

        // Commands without a callback are drawn in runs.
        if (!command.UserCallback) {
            continue;
        }

        draw_commands(commands.subspan(first, index - first), *data, target);

        // Nothing a callback sets reaches the draws here, so ImGui's reset marker has no work.
        if (command.UserCallback != ImDrawCallback_ResetRenderState) {
            command.UserCallback(list, &command);
        }

        first = index + 1;
    }

    draw_commands(commands.subspan(first), *data, target);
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
    if (!s->program.build({"imgui", kVertex, kFragment, kConstants}, error)) {
        s.reset();
        return false;
    }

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

    // A new texture, as a frame still to be drawn may hold the old one's name.
    s->font.release();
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

    const RenderTarget target{0, width, height};

    // Each draw list uploads its vertices and indices, then draws its commands.
    for (const ImDrawList* list : data->CmdLists) {
        draw_list(list, data, target);
    }
}

void shutdown() {
    auto& s = state();

    // Nothing to free before init.
    if (s == nullptr) {
        return;
    }

    s->program.release();
    s->vertices.release();
    s->indices.release();
    s->font.release();
    ImGuiIO& io = ImGui::GetIO();

    io.Fonts->SetTexID(0);
    io.BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
    io.BackendRendererName = nullptr;
    s.reset();
}

}  // namespace openrac::renderer::ui::imgui_draw
