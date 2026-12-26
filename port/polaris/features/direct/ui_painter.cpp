// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's painter (ui_painter.h): the recorded commands, the quads whose texture the game
// names by its place, the items drawn from the game's data alone, and the rectangles.

#include "polaris/features/direct/ui_painter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include "common/env.h"
#include "common/log.h"
#include "polaris/assets/textures/interface_run.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/features/direct/frame_snapshot.h"

namespace openrac::renderer {
namespace {

// A scissor this many lines tall or more covers the frame (448 lines; a game may leave a few out at
// the edges).
constexpr std::int64_t kFrameFillLines = 400;

// The place in the game's coordinates its screen is centred on.
constexpr std::int64_t kCentre = 2048;

// One pixel in the game's 12.4 coordinates.
constexpr std::int64_t kPixel = 16;

// How the game's textures without alpha of their own are read: opaque.
constexpr gs::Texa kOpaqueTexels{0, false, 0x80};

// Whether a drawing buffer this many pixels wide or tall is a screen's, scaled onto the picture.
bool is_screen_size(float size) {
    return size >= 64.0f && size <= 1024.0f;
}

// Converts an exclusive native clip to bounded inclusive pixels; malformed or empty clips stay
// empty.
PixelRect native_clip(
    std::span<const float, 4> rect, float sx, float sy, float width, float height
) {
    // Floating-point edges from the game must be finite before any integer conversion.
    if (!std::isfinite(sx) || !std::isfinite(sy)
        || !std::all_of(rect.begin(), rect.end(), [](float edge) { return std::isfinite(edge); })) {
        return {1, 0, 1, 0};
    }

    const float x0 = std::clamp(rect[0] * sx, 0.0f, width);
    const float x1 = std::clamp(rect[2] * sx, 0.0f, width);
    const float y0 = std::clamp(rect[1] * sy, 0.0f, height);
    const float y1 = std::clamp(rect[3] * sy, 0.0f, height);

    // A clip wholly outside the target must not become a one-pixel strip at its edge.
    if (x1 <= x0 || y1 <= y0) {
        return {1, 0, 1, 0};
    }

    return {
        static_cast<std::int32_t>(std::floor(x0)),
        static_cast<std::int32_t>(std::ceil(x1)) - 1,
        static_cast<std::int32_t>(std::floor(y0)),
        static_cast<std::int32_t>(std::ceil(y1)) - 1
    };
}

// Returns a split-screen view's rectangle in the target's pixels. Unlike native_clip it keeps what
// lies past the sides of the screen: a wider picture shows it.
PixelRect view_clip(std::span<const float, 4> rect, float sx, float sy, float width, float height) {
    // Rounded to the nearest pixel: two views that meet do not both draw the line between them.
    const auto edge = [](float v, float scale, float least, float most) {
        const float at = v * scale;

        // A view farther out than any picture, or no number at all, is held at the bound.
        return static_cast<std::int32_t>(
            std::lround(std::isfinite(at) ? std::clamp(at, least, most) : least)
        );
    };
    const PixelRect clip{
        edge(rect[0], sx, -4.0f * width, 5.0f * width),
        edge(rect[2], sx, -4.0f * width, 5.0f * width) - 1,
        edge(rect[1], sy, 0.0f, height),
        edge(rect[3], sy, 0.0f, height) - 1
    };

    return clip.x1 < clip.x0 || clip.y1 < clip.y0 ? PixelRect{1, 0, 1, 0} : clip;
}

// The point `part` of the way from `a` to `b` along a quad's edge.
DirectVertex between(const DirectVertex& a, const DirectVertex& b, float part) {
    DirectVertex v = a;

    v.x = a.x + (b.x - a.x) * part;
    v.s = a.s + (b.s - a.s) * part;
    v.t = a.t + (b.t - a.t) * part;

    // Each colour channel, rounded.
    for (int i = 0; i < 4; ++i) {
        const float from = a.rgba[i];

        v.rgba[i] = static_cast<std::uint8_t>(std::lround(from + (b.rgba[i] - from) * part));
    }

    return v;
}

// Cuts an upright quad (its corners in a strip's order: left, right, left, right) to what lies
// between `left` and `right` in clip space. Returns whether anything is left of it.
bool cut_sides(DirectVertex (&corners)[4], float left, float right) {
    const float x0 = corners[0].x;
    const float x1 = corners[1].x;

    // Wholly past one of the sides.
    if (std::max(x0, x1) <= left || std::min(x0, x1) >= right) {
        return false;
    }

    // Both rows' ends come in to the sides.
    for (int row = 0; row < 4; row += 2) {
        const DirectVertex a = corners[row];
        const DirectVertex b = corners[row + 1];

        corners[row] = between(a, b, (std::clamp(x0, left, right) - x0) / (x1 - x0));
        corners[row + 1] = between(a, b, (std::clamp(x1, left, right) - x0) / (x1 - x0));
    }

    return true;
}

// Cuts an upright quad to what lies between `top` and `bottom` in clip space (up is positive).
// Returns whether anything is left of it.
bool cut_ends(DirectVertex (&corners)[4], float top, float bottom) {
    // On its side the quad's rows are its columns; cutting from low to high.
    DirectVertex turned[4] = {corners[0], corners[2], corners[1], corners[3]};

    // The cut works on x.
    for (DirectVertex& v : turned) {
        std::swap(v.x, v.y);
    }

    // Nothing is left of a quad wholly above or below.
    if (!cut_sides(turned, bottom, top)) {
        return false;
    }

    // Turned back.
    for (DirectVertex& v : turned) {
        std::swap(v.x, v.y);
    }

    corners[0] = turned[0];
    corners[1] = turned[2];
    corners[2] = turned[1];
    corners[3] = turned[3];

    return true;
}

// The first pixel at or after a 12.4 position: the console samples a pixel at its integer
// coordinates.
std::int64_t ceil16(std::int64_t v) {
    return v >= 0 ? (v + 15) / 16 : -((-v) / 16);
}

}  // namespace

UiPainter::UiPainter(TexturePool& textures, DirectConfig config)
    : m_textures(textures),
      m_config(config) {}

float UiPainter::Quad::width() const {
    return 2.0f * (static_cast<float>(kCentre) - static_cast<float>(record.origin[0]) / 16.0f);
}

float UiPainter::Quad::height() const {
    return 2.0f * (static_cast<float>(kCentre) - static_cast<float>(record.origin[1]) / 16.0f);
}

void UiPainter::clear() {
    m_vertices.clear();
    m_draws.clear();
    m_flat_rects.clear();
    m_hud_side = {};
    m_place = 0;
    m_place_items.clear();
    m_whole = false;
    m_picture = false;
    m_unclipped = false;
}

void UiPainter::begin_frame() {
    m_panel = 0;
    m_scissor.reset();
}

void UiPainter::carry(std::vector<DirectDraw> draws, std::vector<DirectVertex> vertices) {
    m_draws = std::move(draws);
    m_vertices = std::move(vertices);
}

// ---- The recorder's commands ----

void UiPainter::run(const FrameRecording& recording, std::span<const FrameSplice> splices) {
    // Each command in its place; an index past the recording is skipped.
    for (const FrameSplice& splice : splices) {
        // A recording cut short has fewer commands than its list named.
        if (splice.command < recording.commands.size()) {
            run_command(recording, recording.commands[splice.command]);
        }
    }

    place_items();
}

void UiPainter::keep_images(const FrameRecording& recording, std::span<const FrameSplice> splices) {
    // Only the images matter to a later frame.
    for (const FrameSplice& splice : splices) {
        // A command past the recording, or of another kind, is passed over.
        if (splice.command >= recording.commands.size()
            || recording.commands[splice.command].op != FrameOp::Upload) {
            continue;
        }

        const std::uint32_t image = recording.commands[splice.command].index;

        // An image index past the recording is skipped.
        if (image < recording.uploads.size()) {
            run_upload(recording.uploads[image]);
        }
    }
}

// NOLINTNEXTLINE(readability-function-size): a dispatch over FrameOp, one call a case.
void UiPainter::run_command(const FrameRecording& r, const FrameCommand& c) {
    // Each recorded command acts its own way.
    switch (c.op) {
        case FrameOp::World:
            // Split screen: that player's picture goes here, over what the game drew in the view
            // before its world and under what it draws after (set_view_pictures).
            if (c.view < r.views.size()) {
                view_world(r.views[c.view]);
            }

            break;
        case FrameOp::WorldMobys:
        case FrameOp::WorldShrubs:
        case FrameOp::EffectParent:
        case FrameOp::WaterSurface:
        case FrameOp::WaterMotion:
        case FrameOp::ViewBegin:
        case FrameOp::ViewEnd:
        case FrameOp::Strip:
            break;  // the world's, read where recorded (frontend/display_list.cpp)
        case FrameOp::HudSide: {
            // `index` is how far out in the screen's pixels, `value` the stretch and the split line.
            const float pixel = 2.0f / static_cast<float>(m_config.screen_width);
            HudMove side;

            side.distance = static_cast<float>(static_cast<std::int32_t>(c.index)) * pixel;
            side.stretch = (c.value & 1u) != 0;

            // The second bit says that there is a line.
            if ((c.value & 2u) != 0) {
                side.split = static_cast<float>(c.value >> 2) * pixel - 1.0f;
            }

            hud_side(side);
            break;
        }
        case FrameOp::Wide:
            m_whole = c.index != 0;
            break;
        case FrameOp::Unclipped:
            m_unclipped = c.index != 0;
            break;
        case FrameOp::PictureBand:
            m_picture = c.index != 0;
            break;
        case FrameOp::LastFrame:
            draw_last_frame();
            break;
        case FrameOp::Mobys:
            draw_mobys(c.value);
            break;
        case FrameOp::UiQuad:
            // A quad index past the recording is skipped.
            if (c.index < r.ui_quads.size()) {
                paint_quad(r.ui_quads[c.index]);
            }

            break;
        case FrameOp::UiItem:
            // An item index past the recording is skipped.
            if (c.index < r.ui_items.size()) {
                paint_item(r.ui_items[c.index], r.images);
            }

            break;
        case FrameOp::Fill:
            run_fill(c);
            break;
        case FrameOp::Clear:
            run_clear(c);
            break;
        case FrameOp::Picture:
            run_picture(r, c);
            break;
        case FrameOp::Snapshot:
            push_snapshot(c.index);
            break;
        case FrameOp::ScreenEffect:
            push_screen_effect(r, c);
            break;
        case FrameOp::TargetBegin:
            begin_panel(c);
            break;
        case FrameOp::TargetEnd:
            m_panel = 0;
            m_scissor.reset();
            break;
        case FrameOp::Scissor:
            set_scissor(c);
            break;
        case FrameOp::Upload:
            // An image index past the recording is skipped.
            if (c.index < r.uploads.size()) {
                run_upload(r.uploads[c.index]);
            }

            break;
    }
}

void UiPainter::run_upload(const ImageUpload& image) {
    overwritten(image);
    m_textures.upload_cached(image);
}

void UiPainter::run_fill(const FrameCommand& c) {
    // A plain fill neither tests nor writes depth (depth_bits 0); a depth fill
    // (openrac_frame_fill_depth) tests and writes as its producer asked, at its depth
    // placed as a quad's is, so the two compare equal at the same value.
    DirectState s;

    s.blend = Blend::of(c.blend);
    s.depth = c.depth;
    s.depth_write = c.depth_write;
    s.colour_writes = c.writes;
    const bool own_depth = c.depth_bits != 0;

    // A plain fill's depth is never compared or stored: the nearest value, as before.
    const float depth =
        own_depth ? depth_clip(static_cast<double>(c.depth_value), depth_max(c.depth_bits)) : 1.0f;

    // OPENRAC_DUMP_DRAWS lists the depth fills beside the quads.
    if (g_dump_draws && own_depth) {
        log::info(
            "recorded fill ({},{})-({},{}) whole {} rgba {:08x} depth {:#x}/{} bits "
            "test {} write {} channels {:#x}",
            c.rect[0],
            c.rect[1],
            c.rect[2],
            c.rect[3],
            c.whole,
            c.rgba,
            c.depth_value,
            static_cast<int>(c.depth_bits),
            static_cast<int>(c.depth.compare),
            c.depth_write,
            static_cast<int>(c.writes)
        );
    }

    paint_area(c, s, depth);
}

void UiPainter::run_clear(const FrameCommand& c) {
    // The renderer has cleared the frame already, and the world it drew is under all of the 2D: a
    // game's clear of the whole frame would hide it. Over the last picture shown nothing cleared
    // the frame, so the game's clear is drawn, as it is in a panel.
    if ((c.clear & kClearColour) != 0 && m_panel == 0 && !m_over_last_picture) {
        return;
    }

    DirectState s;

    s.colour_writes = (c.clear & kClearColour) != 0 ? kWriteColour : 0;
    s.depth_write = (c.clear & kClearDepth) != 0;
    s.depth = {s.depth_write, DepthCompare::Always};
    FrameCommand whole = c;

    whole.whole = true;
    // Reversed depth is cleared to its far value 0, which the 2D pass's -1..1 clip range
    // places at -1 (clip-space 0 stored 0.5).
    paint_area(whole, s, depth_clip(0.0, 1.0));
}

void UiPainter::run_picture(const FrameRecording& r, const FrameCommand& c) {
    DirectState s;

    s.textured = true;
    s.combine = TextureCombine::Modulate;
    s.tcc = true;
    s.linear_mag = true;
    s.linear_min = true;
    s.clamp_s = true;
    s.clamp_t = true;
    s.blend = Blend::of(c.blend);
    s.depth_write = false;

    // A value names an image of the recording (1-based); 0 means the snapshot picture.
    if (c.value != 0) {
        const std::size_t i = static_cast<std::size_t>(c.value - 1);

        // An image that is not there draws nothing.
        if (i >= r.images.size() || !r.images[i].image) {
            return;
        }

        s.texture = m_textures.ui_image(
            r.images[i].hash,
            *r.images[i].image,
            r.images[i].indexed.get(),
            s.blend.enabled ? ImageUse::Interface : ImageUse::Opaque
        );

        // A film's picture is not kept.
        if (r.images[i].passing) {
            m_textures.set_passing(s.texture);
        }

        s.sharp_scale = true;
    } else {
        s.snapshot_picture = c.index;
        s.sharp_scale = true;

        // An untinted snapshot is drawn as it is.
        if (c.rgba == FrameCommand{}.rgba) {
            s.combine = TextureCombine::Decal;
            s.tcc = false;
        }

        // Over the whole target at its own size, a snapshot goes back pixel for pixel.
        if (c.wide && c.whole && c.part == FrameCommand{}.part) {
            s.linear_mag = false;
            s.linear_min = false;
        }
    }

    paint_area(c, s, 1.0f);
}

void UiPainter::push_snapshot(std::uint32_t id) {
    DirectDraw d;

    d.state.target = m_panel;
    d.first = static_cast<std::uint32_t>(m_vertices.size());
    d.snapshot = id;
    m_draws.push_back(d);
}

void UiPainter::push_screen_effect(const FrameRecording& r, const FrameCommand& c) {
    // A validated view-owned post pass has already run on that view's framebuffer.
    if (c.view_effect_prepared) {
        return;
    }

    // An effect index past the recording is skipped.
    if (c.index >= r.screen_effects.size()) {
        return;
    }

    DirectDraw d;

    d.state.target = m_panel;
    d.first = static_cast<std::uint32_t>(m_vertices.size());
    d.screen = r.screen_effects[c.index];
    m_draws.push_back(d);
}

void UiPainter::begin_panel(const FrameCommand& c) {
    m_panel = c.index;
    m_panel_centre = {static_cast<float>(c.width) * 0.5f, static_cast<float>(c.height) * 0.5f};
    m_scissor.reset();

    // A panel nothing samples by a place of the game's memory.
    if (c.block == 0) {
        return;
    }

    const auto here = [&](const Panel& p) {
        return p.block == c.block;
    };

    // The place holds this panel now, whatever was drawn there before.
    std::erase_if(m_panels, here);
    std::erase_if(m_drawn, here);
    m_panels.push_back({c.block, c.index});
    m_drawn.push_back({c.block, c.index});
}

void UiPainter::set_scissor(const FrameCommand& c) {
    m_scissor.reset();

    // A scissor that is not the whole target is scaled to the target; a panel keeps its own pixels.
    if (!c.whole) {
        const float width = target_width();
        const float height = target_height();
        const float sx = m_panel != 0 ? 1.0f : width / c.screen_width;
        const float sy = m_panel != 0 ? 1.0f : height / c.screen_height;

        m_scissor = native_clip(c.rect, sx, sy, width, height);
    }
}

void UiPainter::draw_last_frame() {
    // With no frame kept there is nothing to draw.
    if (g_frame_snapshot.texture == 0) {
        return;
    }

    DirectState s;

    s.textured = true;
    s.snapshot = true;
    s.combine = TextureCombine::Decal;
    s.clamp_s = true;
    s.clamp_t = true;
    s.depth_write = false;
    s.scissor =
        {0,
         static_cast<std::int32_t>(m_config.screen_width - 1),
         0,
         static_cast<std::int32_t>(m_config.screen_height - 1)};
    m_draws.push_back({s, static_cast<std::uint32_t>(m_vertices.size()), 0});
    DirectVertex corners[4]{};

    // The four corners of the screen, with texel coordinates across the frame, whose first row is
    // at the bottom.
    for (int k = 0; k < 4; ++k) {
        DirectVertex& v = corners[k];
        const float x = static_cast<float>(k & 1);
        const float y = static_cast<float>(k >> 1);

        v.x = x * 2.0f - 1.0f;
        v.y = 1.0f - y * 2.0f;
        v.z = -1.0f;
        v.s = x;
        v.t = 1.0f - y;
        v.q = 1.0f;
        std::fill(std::begin(v.rgba), std::end(v.rgba), std::uint8_t{0x80});
    }

    append_quad(corners);
}

void UiPainter::view_world(const FrameView& view) {
    // At most once a frame: a second World of the view must not cover what was drawn since.
    if (!view.valid() || m_view_pictures[view.view] == 0
        || ((m_views_drawn >> view.view) & 1u) != 0) {
        return;
    }

    m_views_drawn |= 1u << view.view;
    // The view's rectangle of the game's screen, across the target's width as the world is drawn
    // on a target wider than the picture, not cut by the game's last scissor.
    FrameCommand rect;

    rect.rect = view.rect;
    rect.whole = false;
    rect.wide = true;
    rect.screen_width = view.screen_width;
    rect.screen_height = view.screen_height;
    DirectState s;

    s.textured = true;
    s.combine = TextureCombine::Decal;
    s.linear_mag = true;
    s.linear_min = true;
    s.clamp_s = true;
    s.clamp_t = true;
    s.blend = Blend::of(BlendMode::Opaque);
    s.depth_write = false;
    s.view_picture = m_view_pictures[view.view];
    const std::optional<PixelRect> scissor = std::exchange(m_scissor, std::nullopt);

    paint_area(rect, s, 1.0f);
    m_scissor = scissor;
}

// ---- Mobys, and the HUD's sides ----

void UiPainter::draw_mobys(std::uint64_t value) {
    DirectDraw d;

    d.state.target = m_panel;
    d.first = static_cast<std::uint32_t>(m_vertices.size());
    d.mobys = value;

    // A panel's mobys go into it. Their depth is cleared unless the latest draw to it was mobys.
    if (m_panel != 0) {
        const auto latest =
            std::find_if(m_draws.rbegin(), m_draws.rend(), [&](const DirectDraw& o) {
                return o.state.target == m_panel && (o.count != 0 || o.mobys != 0);
            });

        d.centre_x = m_panel_centre[0];
        d.centre_y = m_panel_centre[1];
        d.clear_depth = latest == m_draws.rend() || latest->mobys == 0;
        m_draws.push_back(d);
    } else if (m_screen_mobys) {
        // A menu's mobys on the screen over a world drawn under it: the first of the frame
        // clear the world's depth, the others share theirs.
        d.clear_depth = std::none_of(m_draws.begin(), m_draws.end(), [](const DirectDraw& o) {
            return o.mobys != 0 && o.state.target == 0;
        });
        m_draws.push_back(d);
    }
}

void UiPainter::hud_side(const HudMove& side) {
    // A side open since an earlier call is moved out now.
    if (m_hud_side.distance != 0.0f) {
        move_hud_side(m_draws, m_vertices, m_hud_side_first, m_hud_side);
    }

    m_hud_side = side;
    m_hud_side_first = static_cast<std::uint32_t>(m_vertices.size());
}

void UiPainter::place_items() {
    // No placement, or one that moves nothing, leaves the items where they are.
    if (m_place != 0 && (m_place_move.across != 0.0f || m_place_move.down != 0.0f)) {
        move_hud_items(m_place_items, m_vertices, m_place_move);
    }

    m_place_items.clear();
    m_place = 0;
}

// ---- Quads whose texture the game names by its place ----

void UiPainter::paint_quad(const UiQuad& record) {
    // OPENRAC_DUMP_DRAWS lists each quad.
    if (g_dump_draws) {
        log::info(
            "quad ({},{})-({},{}) uv ({},{})-({},{}) rgba {:08x} texture {:#x} flags {:#x} panel "
            "{:#x}",
            static_cast<float>(record.x[0]) / 16.0f,
            static_cast<float>(record.y[0]) / 16.0f,
            static_cast<float>(record.x[3]) / 16.0f,
            static_cast<float>(record.y[3]) / 16.0f,
            static_cast<float>(record.u[0]) / 16.0f,
            static_cast<float>(record.v[0]) / 16.0f,
            static_cast<float>(record.u[3]) / 16.0f,
            static_cast<float>(record.v[3]) / 16.0f,
            record.rgba,
            record.tex0,
            record.flags,
            m_panel
        );
    }

    Quad quad{record, gs::Tex0::decode(record.tex0)};

    const auto [top, bottom] = std::minmax_element(std::begin(record.v), std::end(record.v));
    float first = static_cast<float>(*top);
    float last = static_cast<float>(*bottom);

    // A glyph's top and bottom sit half a texel inside its cell. Its distance field is smooth and
    // reaches across the cell's edge, so at the edge it would read the next row of the font
    // page, and a descender of the glyph above would show as a short line on top of this one.
    if (quad.has(kUiGlyph) && !quad.has(kUiShadow) && last - first > 16.0f) {
        first += 8.0f;
        last -= 8.0f;
    }

    Corner corners[4];

    // Each corner, as the game gave it.
    for (int i = 0; i < 4; ++i) {
        corners[i] = corner_of(record, i, first, last);
    }

    // A sprite is the rectangle from its first corner to its last; else the quad is a strip.
    if (quad.has(kUiSprite)) {
        paint_rect(quad, corners[0], corners[3]);
    } else {
        paint_strip(quad, corners);
    }
}

UiPainter::Corner UiPainter::corner_of(const UiQuad& record, int i, float top, float bottom) {
    return {
        record.x[i],
        record.y[i],
        record.u[i],
        static_cast<std::uint32_t>(std::clamp(static_cast<float>(record.v[i]), top, bottom)),
        (record.flags & kUiCorners) != 0 ? record.corners[i] : record.rgba
    };
}

void UiPainter::paint_strip(Quad& quad, const Corner (&corners)[4]) {
    const std::size_t begin = m_vertices.size();

    paint_triangle(quad, corners[0], corners[1], corners[2]);
    paint_triangle(quad, corners[1], corners[2], corners[3]);
    note_flat_rect(quad, corners, begin);
}

void UiPainter::paint_triangle(Quad& quad, const Corner& a, const Corner& b, const Corner& last) {
    // A triangle that covers none of the console's pixels is not drawn.
    if (covers_no_pixel(quad, {&a, &b, &last})) {
        return;
    }

    note_texel_span(quad, {&a, &b, &last});
    ensure_draw(quad);
    DirectVertex v[3] = {convert(quad, a), convert(quad, b), convert(quad, last)};

    // Unshaded, the triangle is of its last corner's colour.
    if (!quad.has(kUiShaded)) {
        // Each corner takes it.
        for (DirectVertex& x : v) {
            std::memcpy(x.rgba, &last.rgba, 4);
        }
    }

    append_vertices(v);
}

void UiPainter::paint_rect(Quad& quad, const Corner& a, const Corner& b) {
    // A rectangle that covers none of the console's pixels, or that clears the frame the renderer
    // has cleared, is not drawn.
    if (covers_no_pixel(quad, {&a, &b}) || is_frame_clear(quad, a, b)) {
        return;
    }

    note_texel_span(quad, {&a, &b});
    DirectVertex p = convert(quad, a);
    DirectVertex q = convert(quad, b);

    // A plain fill on screen goes on to the screen's edge it reaches.
    if (quad.has(kUiFlat) && m_panel == 0) {
        fill_to_edge(quad, a, b, p, q);
    }

    // Every corner has the second's colour.
    DirectVertex corners[4] = {q, q, q, q};

    // The first corner's side of the rectangle: its left column, then its top row.
    for (int i = 0; i < 4; ++i) {
        // The left column.
        if ((i & 1) == 0) {
            corners[i].x = p.x;
            corners[i].s = p.s;
        }

        // The top row.
        if (i < 2) {
            corners[i].y = p.y;
            corners[i].t = p.t;
        }
    }

    ensure_draw(quad);
    append_quad(corners);
}

bool UiPainter::is_frame_clear(const Quad& quad, const Corner& a, const Corner& b) const {
    // An untextured rectangle as tall as a whole-frame scissor fills the frame (a clear, in strips,
    // or a full-screen fade). The game draws those before its world; the 2D after the world would
    // put the fill on top. The renderer clears the frame, so such a fill is left out. A rectangle in
    // a smaller scissor is an ordinary one and is drawn, and so is one blended at less than full
    // strength: a tint over the finished frame (the title's blue wash, a fade part way). The game
    // also clears with blending on at full alpha, which replaces the frame all the same.
    //
    // After the level's world in a frame split at it (set_over_world) a blended fill is no clear: it
    // goes over the finished frame. A scene's fade to black ends on one at full alpha (Maktar's
    // arena, the ticks either side of the scene's load): left out, the black frame between the fade
    // out and the fade in showed the world unfaded, HUD and all, for a tick on each side.
    //
    // A panel's clear is drawn, however tall the panel: the Load Game page's slot list is 512 lines,
    // and its clear left old highlight frames in place. Over the last picture shown nothing cleared
    // the frame, so the game's clear is drawn too (the loading slides between planets).
    const Blend& blend = quad.record.state.blend;
    const bool blended = !quad.has(kUiOpaque);

    // Those are drawn, and so is what is not a plain rectangle in the frame.
    if (!quad.has(kUiFlat) || m_panel != 0 || (m_over_world && blended) || m_over_last_picture) {
        return false;
    }

    const bool drawn_over =
        blend.source_k == 1 && blend.source_m == 0 && blend.dest_k == -1 && blend.dest_m == 1;
    const float weight = blend.weight == BlendWeight::Constant
                             ? blend.constant
                             : static_cast<float>(b.rgba >> 24) / 128.0f;

    // A fill that mixes with what is under it, or by the target's own alpha, is no clear.
    if (blended
        && (!drawn_over || blend.weight == BlendWeight::DestinationAlpha || weight < 1.0f)) {
        return false;
    }

    const PixelRect& cut = quad.record.scissor;

    const std::int64_t lines =
        static_cast<std::int64_t>(cut.y1) - static_cast<std::int64_t>(cut.y0);
    const std::int64_t height =
        std::abs(static_cast<std::int64_t>(b.y) - static_cast<std::int64_t>(a.y)) / kPixel;

    return lines >= kFrameFillLines && height + 2 >= lines;
}

void UiPainter::fill_to_edge(
    const Quad& quad, const Corner& a, const Corner& b, DirectVertex& p, DirectVertex& q
) const {
    // A plain fill that covers the screen's last column or line (the console fills a pixel from
    // ceil(x0) to ceil(x1) - 1) goes on to the screen's edge. The game's fills and fades run
    // from -0.5 to 511.5; drawn there, the last half pixel of the right and bottom would never
    // be filled, and a fade would leave the old picture showing in a line along them. Only
    // those edges move, so nothing inside the screen shifts. A fill wholly past the edge stays
    // where it is: with "HUD: Edges" the Suck Cannon's tube is drawn there, and pulled to the
    // edge its fill would have no width.
    const std::int64_t ofx = quad.record.origin[0];
    const std::int64_t ofy = quad.record.origin[1];
    const std::int64_t width = 2 * (kCentre - ofx / kPixel);
    const std::int64_t height = 2 * (kCentre - ofy / kPixel);

    const auto to_edge = [&](Corner v) {
        // A corner on the last column moves to the edge.
        if (ceil16(static_cast<std::int64_t>(v.x) - ofx) == width) {
            v.x = static_cast<std::uint32_t>(ofx + width * kPixel);
        }

        // A corner on the last line moves to the edge.
        if (ceil16(static_cast<std::int64_t>(v.y) - ofy) == height) {
            v.y = static_cast<std::uint32_t>(ofy + height * kPixel);
        }

        return convert(quad, v);
    };
    const DirectVertex ep = to_edge(a);
    const DirectVertex eq = to_edge(b);

    p.x = ep.x;
    p.y = ep.y;
    q.x = eq.x;
    q.y = eq.y;
}

bool UiPainter::covers_no_pixel(
    const Quad& quad, std::initializer_list<const Corner*> corners
) const {
    // The console fills a pixel when its sample point, the pixel's integer coordinates, lies in the
    // primitive: x0 <= x < x1 for a sprite, the left and top edges in and the right and bottom
    // out for a triangle (so inside its box the same way), and inside the scissor. The game puts
    // its 2D edges half a pixel before a pixel's sample (the -8 in its 12.4 positions), so a
    // sprite moved just past the screen's last column (the HUD's air meter slid away, from 511.5
    // on) covers no sample and the console draws nothing; drawn bigger, the half pixel up to the
    // screen's edge is a line of window pixels of its own, which the GPU would fill: a line where
    // the meter has gone.
    const std::int64_t ofx = quad.record.origin[0];
    const std::int64_t ofy = quad.record.origin[1];
    const PixelRect& cut = quad.record.scissor;
    std::int64_t x_lo = INT64_MAX;
    std::int64_t x_hi = INT64_MIN;
    std::int64_t y_lo = INT64_MAX;
    std::int64_t y_hi = INT64_MIN;

    // The corners' box, relative to the origin.
    for (const Corner* v : corners) {
        const std::int64_t x = static_cast<std::int64_t>(v->x) - ofx;
        const std::int64_t y = static_cast<std::int64_t>(v->y) - ofy;

        x_lo = std::min(x_lo, x);
        x_hi = std::max(x_hi, x);
        y_lo = std::min(y_lo, y);
        y_hi = std::max(y_hi, y);
    }

    std::int64_t sx0 = cut.x0;
    std::int64_t sx1 = cut.x1;
    // On a target wider than the picture with the HUD at its sides, a scissor of the screen's whole
    // width is the target's (DirectRenderer::scissor_of): the columns past the picture's sides are
    // seen. Their screen is as much wider on each side as the HUD was moved out (the whole pixels of
    // frontend::hud_side): an element the game slides off its edge goes past that edge as it went
    // past the television's, and the part of a pixel the target has beyond it shows no more of it.
    const std::int64_t width = 2 * (kCentre - ofx / kPixel);

    // Only a scissor of the screen's whole width reaches past the picture's sides.
    if (m_wide_2d && !m_picture && m_picture_scale_x > 0.0f && m_picture_scale_x < 1.0f
        && m_panel == 0 && is_screen_size(static_cast<float>(width)) && sx0 <= 0
        && sx1 + 1 >= width) {
        const auto extra = static_cast<std::int64_t>(
            (1.0f / m_picture_scale_x - 1.0f) * 0.5f * static_cast<float>(width)
        );
        sx0 -= extra;
        sx1 += extra;
    }

    // The samples in [lo, hi) of 16ths of a pixel: from ceil(lo / 16) to ceil(hi / 16) - 1.
    const std::int64_t first_x = std::max(ceil16(x_lo), sx0);
    const std::int64_t last_x = std::min(ceil16(x_hi) - 1, sx1);
    const std::int64_t first_y = std::max(ceil16(y_lo), static_cast<std::int64_t>(cut.y0));
    const std::int64_t last_y = std::min(ceil16(y_hi) - 1, static_cast<std::int64_t>(cut.y1));

    return first_x > last_x || first_y > last_y;
}

// A primitive drawn with a repeating texture whose texels all lie within one copy of it (a
// picture cut into quads that each show one whole texture: the multiplayer loading screen's frame
// is four 256 x 256 quarters meeting at the screen's middle) never repeats it on the console: at
// the console's size every pixel samples a texel's centre, from half a texel inside its first
// edge to half a texel inside its last. Drawn bigger, the pixels along an edge sample between the
// last texel and the first of the next copy, the texture's other side, and blend them: a line of
// the far edge's colour down each seam. Such a primitive is sampled clamped, which at the
// console's size is the same picture.
void UiPainter::note_texel_span(Quad& quad, std::initializer_list<const Corner*> corners) {
    // A flat quad has no texels.
    if (quad.has(kUiFlat)) {
        return;
    }

    std::uint32_t right = 0;
    std::uint32_t bottom = 0;

    // The furthest texel of the corners, 12.4 and never below 0.
    for (const Corner* corner : corners) {
        right = std::max(right, corner->u);
        bottom = std::max(bottom, corner->v);
    }

    quad.within_s = right <= static_cast<std::uint32_t>(quad.texture.width()) * 16;
    quad.within_t = bottom <= static_cast<std::uint32_t>(quad.texture.height()) * 16;
}

DirectVertex UiPainter::convert(const Quad& quad, const Corner& v) const {
    const UiQuad& r = quad.record;
    // Each buffer the games draw into is centred on the coordinate 2048 (its origin is 2048 minus
    // half its size), and each fills the whole picture: on PAL the 448-line draw buffer is
    // stretched into the 512-line display buffer, where the text and menus are drawn after the
    // copy, and the TV shows all 512 lines at 4:3. So a buffer's own pixels map onto the picture by
    // its own size, taken from its origin. A panel's pixels are its own.
    float x = static_cast<float>(v.x) / 16.0f - static_cast<float>(r.origin[0]) / 16.0f;
    float y = static_cast<float>(v.y) / 16.0f - static_cast<float>(r.origin[1]) / 16.0f;

    // A screen's buffer is scaled onto the picture; one of another size is left as it is.
    if (m_panel == 0) {
        // Across.
        if (is_screen_size(quad.width())) {
            x *= target_width() / quad.width();
        }

        // Down.
        if (is_screen_size(quad.height())) {
            y *= target_height() / quad.height();
        }
    }

    // The console samples a pixel at its integer coordinates, the GPU at the pixel's centre: the
    // shader moves every vertex a quarter of a pixel of the target on (pixel_offset), so that at the
    // console's size a rectangle from 0 to 511.5 covers pixels 0 to 511 as it does on the console,
    // and no pixel's centre lies on an edge. Half a pixel of the game's picture instead put the 2D
    // layer up to 2.5 pixels off the world at 2560 across (a line of the world showed at the top
    // and left of the vendor's monitors); half a pixel of the target put the first row of an
    // off-screen panel on its clear's edge, and it was never cleared.
    DirectVertex out{};

    out.x = x / target_width() * 2.0f - 1.0f;
    out.y = 1.0f - y / target_height() * 2.0f;
    out.z = depth_clip(static_cast<double>(r.z), depth_max(r.depth_bits));
    out.q = 1.0f;
    std::memcpy(out.rgba, &v.rgba, 4);

    const float u = static_cast<float>(v.u) / 16.0f;
    const float w = static_cast<float>(v.v) / 16.0f;

    // A texel of a panel is its pixel, over the panel's square (first row on top, as it was drawn);
    // else one of the texture.
    if (!quad.has(kUiFlat) && sampled_panel(quad.texture.tbp0) != 0) {
        out.s = u / static_cast<float>(kOffscreenPixels);
        out.t = 1.0f - w / static_cast<float>(kOffscreenPixels);
    } else {
        out.s = u / static_cast<float>(quad.texture.width());
        out.t = w / static_cast<float>(quad.texture.height());
    }

    return out;
}

void UiPainter::ensure_draw(const Quad& quad) {
    start_draw(quad_state(quad));
}

DirectState UiPainter::quad_state(const Quad& quad) {
    const UiQuad& r = quad.record;
    DirectState s;

    s.textured = !quad.has(kUiFlat);
    s.whole = m_whole;
    s.picture = m_picture;
    s.unclipped = m_unclipped;
    s.target = m_panel;
    s.alpha_test = r.state.alpha_test;
    // The console's depth test is always on: ALWAYS still writes depth.
    s.depth = {true, r.state.depth.enabled ? r.state.depth.compare : DepthCompare::Always};
    s.depth_write = r.state.depth_write;
    s.colour_writes = r.state.colour_writes;
    s.scissor = quad_scissor(quad);

    // An opaque quad replaces what is under it, whatever blend the game last set.
    if (!quad.has(kUiOpaque)) {
        s.blend = r.state.blend;
    }

    // A flat quad samples nothing.
    if (s.textured) {
        set_texture(quad, s);
    }

    return s;
}

void UiPainter::set_texture(const Quad& quad, DirectState& s) {
    const UiQuad& r = quad.record;

    s.source = sampled_panel(quad.texture.tbp0);
    s.tcc = quad.texture.tcc;
    s.combine = static_cast<TextureCombine>(quad.texture.tfx);
    s.linear_mag = r.state.linear_mag;
    s.linear_min = r.state.linear_min;

    // A panel is a picture of its own: nothing of the pool.
    if (s.source != 0) {
        s.clamp_s = true;
        s.clamp_t = true;
        return;
    }

    const bool shadow = quad.has(kUiShadow);
    const bool glyph = quad.has(kUiGlyph) && !shadow;
    // Unblended draws can use the colour under zero alpha, so only an active blend permits
    // filtering it out of a pack maker's dump.
    const Blend* dump_blend = quad.has(kUiOpaque) ? nullptr : &r.state.blend;

    s.texture =
        m_textures.resolve(quad.texture, kOpaqueTexels, dump_blend, gs::Clamp::decode(r.wrap));

    // Nothing has been put at the texture's place yet: the console would show whatever its memory
    // held, so the draw writes nothing, rather than the placeholder's magenta
    // (OPENRAC_SHOW_MISSING shows it, for finding missing textures).
    if (s.texture == m_textures.placeholder()) {
        // The placeholder is asked for.
        if (!env::flag(env::Var::ShowMissing)) {
            s.colour_writes = 0;
            s.depth_write = false;
        }
    } else if (glyph && interface_run::recording()) {
        // An interface texture run (interface_run.h) files a texture drawn as text as the font.
        interface_run::mark_font(m_textures.pack_hash(s.texture));
    }

    // A pack's picture is drawn as its maker made it: a field of a big one would also
    // take seconds of CPU (four times its size). Its soft edges are also its own: a field
    // made from their alpha would promote the picture's dark fringe at the edge to a hard
    // black outline over the letters.
    const bool replaced = s.texture != m_textures.placeholder()
                          && (m_textures.has_cropped_replacement(s.texture)
                              || m_textures.has_pack_replacement(s.texture)
                              || m_textures.has_pcsx2_replacement(s.texture));

    // The game's own font is drawn from its distance field.
    if (glyph && s.texture != m_textures.placeholder() && !replaced) {
        s.field = m_textures.distance_field(s.texture);
        s.distance_field = s.field != s.texture;
    }

    // A font a pack replaced, drawn larger than it is, gets a crisp edge: the text (2) and the
    // shadow behind it (1).
    if (replaced && (shadow || glyph)) {
        s.sharpen_alpha = shadow ? 1 : 2;
    }

    s.texture_full_alpha = m_textures.alpha_scale(s.texture) == AlphaScale::Full;

    // A pack's picture is often several times the game's texels and drawn smaller: sampled
    // as the game sampled the original, a texel a screen pixel, its letters and their
    // shadow came out hard and jagged. Filtered, it is the picture its maker made. A distance field
    // is always read smoothly.
    if (replaced || s.distance_field) {
        s.linear_mag = true;
        s.linear_min = true;
    }

    // Only a texture that repeats, and that the quad repeats, is sampled so.
    s.clamp_s = !r.state.repeat_s || quad.within_s;
    s.clamp_t = !r.state.repeat_t || quad.within_t;
}

PixelRect UiPainter::quad_scissor(const Quad& quad) const {
    const PixelRect& cut = quad.record.scissor;

    // A panel keeps its own pixels.
    if (m_panel != 0) {
        return cut;
    }

    // The scissor is in its buffer's own pixels: scaled onto the picture as its draws are
    // (convert), so it cuts where they land. Multiplied before it is divided, so that an edge the
    // scale puts on a whole pixel lands there exactly in any rounding mode: the NTSC games'
    // 416-line draw buffer cut at 0-415 is 0-447 of the 448-line picture, where 448 / 416 rounded
    // toward zero (the EE's mode, which the renderer runs in), times 416, came to 447.99997 and cut
    // the picture's last line (Going Commando's cutscene bars stopped a line short of the bottom).
    const auto scale = [](std::int32_t v, float screen, float size, float end) {
        const float edge = static_cast<float>(v) + end;
        const float r = (is_screen_size(size) ? edge * screen / size : edge) - end;

        return static_cast<std::int32_t>(std::max(r, 0.0f));
    };

    return {
        scale(cut.x0, target_width(), quad.width(), 0.0f),
        scale(cut.x1, target_width(), quad.width(), 1.0f),
        scale(cut.y0, target_height(), quad.height(), 0.0f),
        scale(cut.y1, target_height(), quad.height(), 1.0f)
    };
}

// ---- The bevelled text frame ----

namespace {

// The bevelled frame's rectangles, its bevel, and each corner's arc steps.
constexpr std::size_t kFrameRects = 7;
constexpr std::int64_t kBevel = 4 * kPixel;
constexpr int kArcSteps = 8;

}  // namespace

// The bevelled frame the games draw behind their text boxes (rac1's DrawUIFrame) is seven flat
// rectangles of one colour (each a strip of two triangles): the box, then on each side three bars
// that grow 1, 2 and 4 pixels outward and 1, 2 and 4 pixels shorter. At the window's size each step
// is several pixels wide. When the newest seven are exactly that, they are replaced by one
// rectangle, the bars' outer edges and the box's height, whose corners are quarter circles of the
// bevel's 4 pixels.
void UiPainter::note_flat_rect(const Quad& quad, const Corner (&corners)[4], std::size_t begin) {
    const Corner& first = corners[0];
    const Corner& last = corners[3];

    const bool rectangle = quad.has(kUiFlat) && m_vertices.size() - begin == 6 && first.x != last.x
                           && first.y != last.y && corners[1].x == last.x && corners[1].y == first.y
                           && corners[2].x == first.x && corners[2].y == last.y;

    // Anything but a flat rectangle ends the run, and so does one that does not follow the last.
    if (!rectangle || (!m_flat_rects.empty() && m_flat_rects.back().end != begin)) {
        m_flat_rects.clear();
    }

    // Only a rectangle is kept.
    if (!rectangle) {
        return;
    }

    m_flat_rects.push_back({first, last, quad.record.z, begin, m_vertices.size()});

    // Only the last seven rectangles are kept.
    if (m_flat_rects.size() > kFrameRects) {
        m_flat_rects.erase(m_flat_rects.begin());
    }

    round_ui_frame(quad, last);
}

bool UiPainter::is_ui_frame(const FlatRect* run, const FrameBox& box) {
    const auto [x0, y0, x1, y1] = box;

    // A box too small for two bevels is not a frame.
    if (y1 - y0 < 2 * kBevel || x1 - x0 < 2 * kBevel) {
        return false;
    }

    // Bars: inset along the box's edge, and where they run across it (from the outer to the inner
    // x).
    struct Bar {
        std::int64_t inset, from, to;
    };

    const Bar bars[6] = {
        {1 * kPixel, x0 - 2 * kPixel, x0},
        {2 * kPixel, x0 - 3 * kPixel, x0 - 2 * kPixel},
        {4 * kPixel, x0 - 4 * kPixel, x0 - 3 * kPixel},
        {1 * kPixel, x1, x1 + 2 * kPixel},
        {2 * kPixel, x1 + 2 * kPixel, x1 + 3 * kPixel},
        {4 * kPixel, x1 + 3 * kPixel, x1 + 4 * kPixel},
    };

    // Each of the six bars must sit where a frame's stepped corner puts it.
    for (std::size_t i = 0; i < 6; ++i) {
        const Corner& a = run[i + 1].a;
        const Corner& b = run[i + 1].b;

        // A bar out of place means this is no frame.
        if (static_cast<std::int64_t>(a.y) != y0 + bars[i].inset
            || static_cast<std::int64_t>(b.y) != y1 - bars[i].inset
            || static_cast<std::int64_t>(a.x) != bars[i].from
            || static_cast<std::int64_t>(b.x) != bars[i].to) {
            return false;
        }
    }

    // All seven are of one depth and colour.
    return std::all_of(run, run + kFrameRects, [&](const FlatRect& r) {
        return r.z == run[0].z && r.b.rgba == run[0].b.rgba;
    });
}

std::vector<UiPainter::Corner> UiPainter::frame_ring(const FrameBox& box, const Corner& last) {
    const auto [x0, y0, x1, y1] = box;
    const double left = static_cast<double>(x0 - kBevel);
    const double right = static_cast<double>(x1 + kBevel);
    const double top = static_cast<double>(y0);
    const double bottom = static_cast<double>(y1);
    const double radius = static_cast<double>(kBevel);
    const double pi = 3.14159265358979323846;
    std::vector<Corner> ring;

    const double centres[4][2] = {
        {right - radius, top + radius},     // top right
        {left + radius, top + radius},      // top left
        {left + radius, bottom - radius},   // bottom left
        {right - radius, bottom - radius},  // bottom right
    };

    // Each of the four corners is an arc of kArcSteps steps.
    for (int corner = 0; corner < 4; ++corner) {
        // Counter-clockwise on the screen, starting up and turning left from the top right.
        const double start = (pi / 2.0) * corner;

        // The points along the arc.
        for (int step = 0; step <= kArcSteps; ++step) {
            const double angle = start + (pi / 2.0) * step / kArcSteps;
            Corner v = last;

            v.x = static_cast<std::uint32_t>(
                std::llround(centres[corner][0] + radius * std::cos(angle))
            );
            v.y = static_cast<std::uint32_t>(
                std::llround(centres[corner][1] - radius * std::sin(angle))
            );
            ring.push_back(v);
        }
    }

    return ring;
}

void UiPainter::round_ui_frame(const Quad& quad, const Corner& last) {
    // A frame takes seven rectangles in one draw.
    if (m_flat_rects.size() < kFrameRects) {
        return;
    }

    DirectDraw& draw = m_draws.back();
    const std::size_t first = m_flat_rects.front().begin;
    const Corner& a = m_flat_rects.front().a;
    const Corner& b = m_flat_rects.front().b;
    const FrameBox box{a.x, a.y, b.x, b.y};

    // Seven rectangles of several draws, or that are no bevelled frame, stay as drawn.
    if (first < draw.first || !is_ui_frame(m_flat_rects.data(), box)) {
        return;
    }

    // One rectangle with round corners, as a fan from its centre: no two triangles overlap, so a
    // blended frame is not darker anywhere.
    const std::vector<Corner> ring = frame_ring(box, last);
    Corner centre = last;

    centre.x = static_cast<std::uint32_t>((box[0] + box[2]) / 2);
    centre.y = static_cast<std::uint32_t>((box[1] + box[3]) / 2);

    m_vertices.resize(first);
    draw.count = static_cast<std::uint32_t>(first - draw.first);
    m_flat_rects.clear();
    std::vector<DirectVertex> fan;
    const DirectVertex middle = convert(quad, centre);

    // One triangle from the centre to each pair of neighbouring points on the ring.
    for (std::size_t i = 0; i < ring.size(); ++i) {
        fan.push_back(middle);
        fan.push_back(convert(quad, ring[i]));
        fan.push_back(convert(quad, ring[(i + 1) % ring.size()]));
    }

    append_vertices(fan);
}

// ---- Items, drawn from the game's data alone ----

void UiPainter::paint_item(const UiItem& item, std::span<const UiImage> images) {
    const bool flat = (item.flags & kUiItemFlat) != 0;
    const UiImage* image = nullptr;

    // A textured item needs its image.
    if (!flat) {
        // An image index past the list, or an image not there, draws nothing.
        if (item.image >= images.size() || !images[item.image].image) {
            return;
        }

        image = &images[item.image];
    }

    DirectState s = item_state(item, image);
    DirectVertex corners[4]{};

    item_corners(item, image, corners);

    // Nothing of the item is inside its box.
    if (!cut_item(item, s, corners)) {
        return;
    }

    start_draw(s);

    append_item(item, corners);
}

bool UiPainter::cut_item(const UiItem& item, DirectState& s, DirectVertex (&corners)[4]) const {
    // An item of a HUD placement may go out to the side (place_items), and what it is cut to goes
    // with it: Up Your Arsenal's texts are cut to their own box, and left behind in the picture's
    // middle the box cut off the text that had moved out of it. So the item is cut here, where the
    // game put it, and its draw is not cut at the sides.
    const bool upright = corners[0].x == corners[2].x && corners[1].x == corners[3].x
                         && corners[0].x != corners[1].x;

    // Only an upright item on the screen can be cut by its corners.
    if (m_panel != 0 || !upright) {
        return true;
    }

    // A split-screen view's item: its draw is cut to the view alone (item_scissor).
    if ((item.flags & kUiItemView) != 0) {
        const float sx = 2.0f / std::max(item.screen_width, 1.0f);
        const float sy = 2.0f / std::max(item.screen_height, 1.0f);

        return (item.flags & kUiItemClip) == 0
               || (corners[0].y != corners[2].y
                   && cut_sides(corners, item.clip[0] * sx - 1.0f, item.clip[2] * sx - 1.0f)
                   && cut_ends(corners, 1.0f - item.clip[1] * sy, 1.0f - item.clip[3] * sy));
    }

    const std::int32_t last = static_cast<std::int32_t>(m_config.screen_width) - 1;

    // One that stays, or whose box is the whole screen wide, needs no cut.
    if (item.place == 0 || item.side == 0.0f || (s.scissor.x0 <= 0 && s.scissor.x1 >= last)) {
        return true;
    }

    const float scale = 2.0f / static_cast<float>(m_config.screen_width);
    const bool left = cut_sides(
        corners,
        static_cast<float>(s.scissor.x0) * scale - 1.0f,
        static_cast<float>(s.scissor.x1 + 1) * scale - 1.0f
    );

    s.scissor.x0 = 0;
    s.scissor.x1 = last;

    return left;
}

DirectState UiPainter::item_state(const UiItem& item, const UiImage* image) {
    const bool flat = (item.flags & kUiItemFlat) != 0;
    const bool glyph = (item.flags & kUiItemGlyph) != 0;
    DirectState s;

    s.target = m_panel;
    s.whole = m_whole;
    s.picture = m_picture;
    s.unclipped = m_unclipped;
    s.blend = Blend::of((item.flags & kUiItemAdd) != 0 ? BlendMode::Add : BlendMode::Mix);
    s.depth_write = false;
    s.textured = !flat;

    // A mask's alpha replaces the target's, whose colour it keeps.
    if ((item.flags & kUiItemMask) != 0) {
        s.blend = {};
        s.colour_writes = kWriteAlpha;
    }

    // A textured item samples its image, coloured by its corners.
    if (image != nullptr) {
        s.texture = m_textures.ui_image(image->hash, *image->image, image->indexed.get());

        // Pixels the port set itself take turns.
        if (image->passing) {
            m_textures.set_passing(s.texture);
        }

        // An interface texture run (interface_run.h) files an image drawn as text as the font,
        // named as the run noted it (texture_pack::image_hash), once an image.
        if (glyph && interface_run::recording() && m_marked_fonts.insert(image->hash).second) {
            interface_run::mark_font(texture_pack::image_hash(*image->image));
        }

        s.tcc = true;
        s.combine = TextureCombine::Modulate;
        s.linear_mag = (item.flags & kUiItemNearest) == 0;
        s.linear_min = s.linear_mag;
        // A repeating image the item does not repeat is clamped, as a quad's is
        // (note_texel_span): drawn bigger than the console's picture, the pixels along its
        // edges would blend in the image's other side.
        const float iw = static_cast<float>(std::max(image->image->width, 1));
        const float ih = static_cast<float>(std::max(image->image->height, 1));

        const auto [u_lo, u_hi] = std::minmax({item.u[0], item.u[1], item.u[2], item.u[3]});
        const auto [v_lo, v_hi] = std::minmax({item.v[0], item.v[1], item.v[2], item.v[3]});
        const bool repeat = (item.flags & kUiItemRepeat) != 0;

        s.clamp_s = !repeat || (u_lo >= 0.0f && u_hi <= iw);
        s.clamp_t = !repeat || (v_lo >= 0.0f && v_hi <= ih);

        // A glyph is drawn from its distance field, smoothed.
        if (glyph) {
            s.field = m_textures.distance_field(s.texture);
            s.distance_field = s.field != s.texture;
            s.linear_mag = true;
            s.linear_min = true;
        }
    }

    s.scissor = item_scissor(item);

    return s;
}

PixelRect UiPainter::item_scissor(const UiItem& item) const {
    // A split-screen view's item is cut to its view; its own clip moves with it (cut_item).
    if ((item.flags & kUiItemView) != 0 && m_panel == 0) {
        return view_clip(
            item.view,
            target_width() / std::max(item.screen_width, 1.0f),
            target_height() / std::max(item.screen_height, 1.0f),
            target_width(),
            target_height()
        );
    }

    // An item with its own clip has it as its scissor; else the recorder's, else the whole target.
    if ((item.flags & kUiItemClip) == 0) {
        return m_scissor.value_or(whole_target());
    }

    const float kx = m_panel != 0 ? 1.0f : target_width() / std::max(item.screen_width, 1.0f);
    const float ky = m_panel != 0 ? 1.0f : target_height() / std::max(item.screen_height, 1.0f);
    const PixelRect clip = native_clip(item.clip, kx, ky, target_width(), target_height());

    // An item's local clip narrows the active recorder scissor rather than replacing it.
    if (m_scissor) {
        return {
            std::max(clip.x0, m_scissor->x0),
            std::min(clip.x1, m_scissor->x1),
            std::max(clip.y0, m_scissor->y0),
            std::min(clip.y1, m_scissor->y1)
        };
    }

    return clip;
}

HudItemsMove UiPainter::item_move(const UiItem& item) {
    const float sx = 2.0f / std::max(item.screen_width, 1.0f);
    const float sy = 2.0f / std::max(item.screen_height, 1.0f);
    HudItemsMove move;

    move.across = item.side * sx;

    // In a split-screen view everything is measured from the view's middle, and the middle third is
    // that of the part the game laid its 2D out in: the view without the way out on each side.
    if ((item.flags & kUiItemView) != 0) {
        const float half_width = (item.view[2] - item.view[0]) * 0.5f;
        const float half_height = (item.view[3] - item.view[1]) * 0.5f;

        // Clip space goes up, the screen's lines go down.
        move.down = item.down * sy;
        move.middle[0] = (item.view[0] + half_width) * sx - 1.0f;
        move.middle[1] = 1.0f - (item.view[1] + half_height) * sy;
        move.band[0] *= std::max(half_width - item.side, 0.0f) * sx;
        move.band[1] *= std::max(half_height - item.down, 0.0f) * sy;
    }

    return move;
}

void UiPainter::append_item(const UiItem& item, const DirectVertex (&corners)[4]) {
    // A new place ends the last one: its items are moved before the new one starts.
    if (item.place != m_place) {
        place_items();
        m_place = item.place;
        m_place_move = item_move(item);
    }

    // On screen, each item of a place is noted for place_items().
    if (m_place != 0 && m_panel == 0) {
        m_place_items.push_back({static_cast<std::uint32_t>(m_vertices.size()), item.line});
    }

    // An unshaded item is two triangles each of one colour; a shaded one blends its corners.
    if ((item.flags & kUiItemShaded) == 0) {
        // Unshaded, each triangle takes the colour of its last corner (2, then 3), as the game's
        // quads are drawn.
        DirectVertex first[3] = {corners[0], corners[1], corners[2]};
        DirectVertex second[3] = {corners[1], corners[3], corners[2]};

        // The first triangle takes corner 2's colour.
        for (DirectVertex& v : first) {
            std::memcpy(v.rgba, corners[2].rgba, 4);
        }

        // The second takes corner 3's.
        for (DirectVertex& v : second) {
            std::memcpy(v.rgba, corners[3].rgba, 4);
        }

        append_vertices(first);
        append_vertices(second);
    } else {
        append_quad(corners);
    }
}

void UiPainter::item_corners(
    const UiItem& item, const UiImage* image, DirectVertex (&corners)[4]
) const {
    const bool flat = (item.flags & kUiItemFlat) != 0;
    const bool glyph = (item.flags & kUiItemGlyph) != 0;

    // The item's pixels onto the frame's; a panel keeps its own.
    const float tw = target_width();
    const float th = target_height();
    const float kx = m_panel != 0 ? 1.0f : tw / std::max(item.screen_width, 1.0f);
    const float ky = m_panel != 0 ? 1.0f : th / std::max(item.screen_height, 1.0f);
    const float iw = image != nullptr ? static_cast<float>(std::max(image->image->width, 1)) : 1.0f;

    const float ih =
        image != nullptr ? static_cast<float>(std::max(image->image->height, 1)) : 1.0f;
    // A glyph's top and bottom sit half a texel inside its cell (paint_quad): its distance field
    // reaches across the cell's edge into the row above and below.
    const float top = *std::min_element(item.v, item.v + 4);
    const float bottom = *std::max_element(item.v, item.v + 4);
    const float inset = glyph && bottom - top > 1.0f ? 0.5f : 0.0f;

    // A flat item over the screen's last column or line goes on to its edge, as a plain fill from
    // quad does (paint_rect()): the game's covers run from -0.5 to 511.5 and -0.5 to 447.5 (the
    // pause menu's darkening over the world), and drawn there they left the right and bottom half
    // pixel uncovered, a line of the undarkened world along the window's right and bottom. The
    // console fills a pixel from ceil(x0) to ceil(x1) - 1, so such an edge covers the last one. Edges
    // inside the screen, and those wholly past it, stay where they are.
    const auto to_edge = [&](float v, float most) {
        return flat && m_panel == 0 && most >= 1.0f && std::ceil(v) == most ? most : v;
    };

    // The four corners of the item, in clip space.
    for (int i = 0; i < 4; ++i) {
        DirectVertex& v = corners[i];

        v.x = to_edge(item.x[i], item.screen_width) * kx / tw * 2.0f - 1.0f;
        v.y = 1.0f - to_edge(item.y[i], item.screen_height) * ky / th * 2.0f;
        v.z = 1.0f;
        v.s = item.u[i] / iw;
        v.t = std::clamp(item.v[i], top + inset, bottom - inset) / ih;
        v.q = 1.0f;
        std::memcpy(v.rgba, &item.rgba[i], 4);
    }
}

// ---- Rectangles ----

// A rectangle of the recording (a fill, a clear, a picture) as two triangles in the target, with
// the state given; the target, scissor and "whole" placement are the recording's.
void UiPainter::paint_area(const FrameCommand& c, const DirectState& given, float depth) {
    DirectState s = given;

    s.target = m_panel;
    const bool panel = m_panel != 0;
    const float tw = target_width();
    const float th = target_height();

    s.scissor = m_scissor.value_or(whole_target());
    // The whole target (a fade, a backdrop) on a target wider than the picture.
    s.whole = c.wide;

    start_draw(s);

    float xs[2] = {0.0f, tw};
    float ys[2] = {0.0f, th};

    // A rectangle that is not the whole target is scaled to it.
    if (!c.whole) {
        const float kx = (panel ? 1.0f : tw / c.screen_width);
        const float ky = (panel ? 1.0f : th / c.screen_height);

        xs[0] = c.rect[0] * kx;
        ys[0] = c.rect[1] * ky;
        xs[1] = c.rect[2] * kx;
        ys[1] = c.rect[3] * ky;
    }

    DirectVertex corners[4]{};

    // The four corners of the rectangle, in clip space.
    for (int i = 0; i < 4; ++i) {
        DirectVertex& v = corners[i];

        v.x = xs[i & 1] / tw * 2.0f - 1.0f;
        v.y = 1.0f - ys[i >> 1] / th * 2.0f;
        v.z = depth;
        v.s = c.part[(i & 1) != 0 ? 2 : 0];
        v.t = c.part[(i >> 1) != 0 ? 3 : 1];

        // A snapshot's texture and a view's picture have their first row at the bottom.
        if (s.snapshot_picture != 0 || s.view_picture != 0) {
            v.t = 1.0f - v.t;
        }

        v.q = 1.0f;
        std::memcpy(v.rgba, &c.rgba, 4);
    }

    append_quad(corners);
}

// ---- Draws and targets ----

void UiPainter::start_draw(const DirectState& s) {
    // A new draw starts unless the last one has the same state and vertices to add to.
    if (m_draws.empty() || !(m_draws.back().state == s) || m_draws.back().vertexless()) {
        m_draws.push_back({s, static_cast<std::uint32_t>(m_vertices.size()), 0});
    }
}

void UiPainter::append_quad(const DirectVertex (&corners)[4]) {
    const DirectVertex order[6] =
        {corners[0], corners[1], corners[2], corners[1], corners[3], corners[2]};

    append_vertices(order);
}

void UiPainter::append_vertices(std::span<const DirectVertex> vertices) {
    const auto texture = m_draws.back().state.texture;
    const auto first = m_vertices.size();

    m_vertices.insert(m_vertices.end(), vertices.begin(), vertices.end());

    // A texture whose picture is smaller than the draw's texture scales its coordinates.
    if (texture != 0) {
        const auto [s, t] = m_textures.uv_scale(texture);

        // Scale the coordinates of the vertices added here.
        for (std::size_t i = first; i < m_vertices.size(); ++i) {
            m_vertices[i].s *= s;
            m_vertices[i].t *= t;
        }
    }

    m_draws.back().count += static_cast<std::uint32_t>(vertices.size());
}

std::uint32_t UiPainter::sampled_panel(std::uint32_t block) const {
    const auto at = std::find_if(m_panels.begin(), m_panels.end(), [&](const Panel& p) {
        return p.block == block;
    });

    return at != m_panels.end() ? at->id : 0;
}

void UiPainter::overwritten(const ImageUpload& image) {
    // What was drawn off-screen where the image now is, is gone: a texture read from there now is
    // the image. Kept, every draw of a texture the game later puts there (its HUD's and menus' pages
    // reuse that memory) would show the old panel, blank.
    //
    // The blocks a rectangle's rows lie in: whole pages (8 KiB, 32 blocks) from the page row of its
    // first line to that of its last, the buffer `dbw` 64-pixel units wide. A page holds the same
    // bytes in every format (64 x 32 pixels of 32 bits, 64 x 64 of 16, 128 x 64 of 8, 128 x 128 of
    // 4), so a row of pages is the buffer's width times as many lines of bytes as one line holds.
    constexpr std::uint64_t kPage = 8192;
    const auto bits = static_cast<std::uint64_t>(std::max(gs::bits_per_pixel(image.dpsm), 4));
    const std::uint64_t line = std::uint64_t{std::max<std::uint32_t>(image.dbw, 1)} * 64 * bits / 8;
    const std::uint64_t end = std::uint64_t{image.y} + std::max<std::uint32_t>(image.height, 1);
    const std::uint64_t first = image.dbp + image.y * line / kPage * 32;
    const std::uint64_t last = image.dbp + (end * line + kPage - 1) / kPage * 32;

    std::erase_if(m_panels, [&](const Panel& p) {
        return p.block == image.dbp || (p.block >= first && p.block < last);
    });
    // A panel the image only reuses part of keeps what was drawn there for the world's quads that
    // sampled it before (take_sampled_panels); one the image starts at is that image now.
    std::erase_if(m_drawn, [&](const Panel& p) { return p.block == image.dbp; });
}

std::vector<UiPainter::Panel> UiPainter::take_sampled_panels() {
    std::vector<Panel> panels = m_panels;

    // Add the panels drawn since that an image has taken part of.
    for (const Panel& drawn : std::exchange(m_drawn, {})) {
        // Each place once.
        if (sampled_panel(drawn.block) == 0) {
            panels.push_back(drawn);
        }
    }

    return panels;
}

float UiPainter::target_width() const {
    return static_cast<float>(m_panel != 0 ? kOffscreenPixels : m_config.screen_width);
}

float UiPainter::target_height() const {
    return static_cast<float>(m_panel != 0 ? kOffscreenPixels : m_config.screen_height);
}

PixelRect UiPainter::whole_target() const {
    return {
        0,
        static_cast<std::int32_t>(target_width()) - 1,
        0,
        static_cast<std::int32_t>(target_height()) - 1
    };
}

}  // namespace openrac::renderer
