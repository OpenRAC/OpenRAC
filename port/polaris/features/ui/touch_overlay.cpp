// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The on-screen pad's drawing (touch_overlay.h): one quad per control, its shape and symbol drawn
// by the fragment shader from signed distances; the options button shows the logo's mark (logo.h),
// and the d-pad's arms sit on one plate drawn first.

#include "polaris/features/ui/touch_overlay.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "common/log.h"
#include "polaris/core/renderer.h"
#include "polaris/features/ui/logo.h"
#include "polaris/features/ui/touch_icons.h"
#include "polaris/features/ui/touch_overlay_sources.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/program.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer::ui::touch_overlay {
namespace {

using platform::Button;
using platform::TouchControl;

// One quad per control, its shape and symbol drawn by the fragment shader from signed distances
// in the quad's own coordinates (antialiased by the pixel's size). The options button's symbol is
// the one picture: the logo's mark (logo.h), made at the button's size. The d-pad's arms sit on
// one plate, drawn first.
using shader_sources::renderer_ui_touch_overlay::kVertex;

using shader_sources::renderer_ui_touch_overlay::kFragment;

// What the fragment shader draws for a control.
enum Symbol : int {
    kNone = 0,
    kTriangle = 1,
    kCircle = 2,
    kCross = 3,
    kSquare = 4,
    kStick = 5,
    kArrow = 6,
    kSelect = 7,
    kStart = 8,
    kDpad = 9,
    kMenu = 10,
    kIcon = 11,
};

// The shoulders' names, letter by letter (letter() in the shader).
constexpr int kGlyphL = 0;
constexpr int kGlyphR = 1;
constexpr int kGlyph1 = 2;
constexpr int kGlyph2 = 3;

struct Look {
    int symbol = kNone;
    float r = 1.0f, g = 1.0f, b = 1.0f;
    float angle = 0.0f;
    int label0 = -1, label1 = -1;
};

// What the shader reads for one control or the plate behind the d-pad, by its names.
struct Constants {
    std::array<float, 4> box{};
    std::array<float, 4> icon_rect{};
    std::array<float, 3> tint{};
    float held = 0.0f;
    std::array<float, 3> accent{};
    float stretch = 1.0f;
    std::array<float, 2> extent{};
    std::array<float, 2> knob{};
    std::array<float, 2> logo_half{};
    float icon_half = 0.0f;
    float angle = 0.0f;
    int symbol = kNone;
    int label0 = -1;
    int label1 = -1;
};

constexpr std::array kConstants{
    OPENRAC_GPU_CONSTANT(Constants, box),
    OPENRAC_GPU_CONSTANT(Constants, icon_rect),
    OPENRAC_GPU_CONSTANT(Constants, tint),
    OPENRAC_GPU_CONSTANT(Constants, held),
    OPENRAC_GPU_CONSTANT(Constants, accent),
    OPENRAC_GPU_CONSTANT(Constants, stretch),
    OPENRAC_GPU_CONSTANT(Constants, extent),
    OPENRAC_GPU_CONSTANT(Constants, knob),
    OPENRAC_GPU_CONSTANT(Constants, logo_half),
    OPENRAC_GPU_CONSTANT(Constants, icon_half),
    OPENRAC_GPU_CONSTANT(Constants, angle),
    OPENRAC_GPU_CONSTANT(Constants, symbol),
    OPENRAC_GPU_CONSTANT(Constants, label0),
    OPENRAC_GPU_CONSTANT(Constants, label1),
};

// Where a control's quad is in the window and how it looks.
struct Place {
    float x;        // Horizontal centre in window coordinates.
    float y;        // Vertical centre in window coordinates.
    float radius;   // Radius in units of the window height.
    float stretch;  // Horizontal extension of a pill-shaped control.
    float reach;    // Half height of the quad, including glow, in radii.
    Look look;      // Symbol, tint, orientation and glyphs.
};

// One quad of the pad.
struct Quad {
    Constants constants;
    unsigned texture = 0;  // What the symbol is read from; 0 for a drawn one.
};

struct State {
    gpu::Program program;
    bool failed = false;
    // How far each control is pressed in: all the way at once when a finger lands, so that a
    // press shows in the frame it is made, then easing back out when it lifts (kPressEase); and
    // when the pad was last drawn.
    std::vector<float> press;
    std::chrono::steady_clock::time_point last{};
    // The logo's mark for the options button, and the height in pixels it was made at.
    gpu::Texture mark;
    int mark_height = 0;
    float mark_aspect = 1.0f;
    // The quads of the frame, in the order they are drawn; kept for their memory.
    std::vector<Quad> quads;
};

// The mark's half height on the options button, in radii: as large as the face buttons' symbols.
constexpr float kMarkHalf = 0.54f;
// An action's icon's half size in radii: most of the button, a rim of slate around it.
constexpr float kIconHalf = 0.66f;

// The seconds a let-go control takes to ease most of the way out.
constexpr float kPressEase = 0.06f;

// Returns what the overlay holds on the GPU and its scratch; only the render thread uses them.
State& state() {
    static State s;

    return s;
}

// Returns the accent (ui_colors.h's amber): the launcher's own until the game says. Kept apart
// from the State, which release() empties, so a release keeps the game's accent.
std::array<float, 3>& accent() {
    static std::array<float, 3> colour{1.0f, 0.706f, 0.263f};

    return colour;
}

Look look(const TouchControl& c) {
    // A control with a known icon draws that icon in white.
    if (!c.icon.empty() && touch_icons::has(c.icon)) {
        return {kIcon, 1.0f, 1.0f, 1.0f};
    }

    // The menu button has its own look.
    if (c.kind == TouchControl::Kind::Menu) {
        return {kMenu, 0.95f, 0.92f, 0.88f};
    }

    // Anything that is not a button is drawn as a stick.
    if (c.kind != TouchControl::Kind::Button) {
        return {kStick, 1.0f, 0.56f, 0.14f};
    }

    // The DualShock's own colours, a little brighter over a game.
    switch (c.button) {
        case Button::Triangle:
            return {kTriangle, 0.35f, 0.92f, 0.78f};
        case Button::Circle:
            return {kCircle, 1.0f, 0.42f, 0.45f};
        case Button::Cross:
            return {kCross, 0.55f, 0.72f, 1.0f};
        case Button::Square:
            return {kSquare, 1.0f, 0.55f, 0.88f};
        case Button::Up:
            return {kArrow, 0.93f, 0.91f, 0.88f, 0.0f};
        case Button::Right:
            return {kArrow, 0.93f, 0.91f, 0.88f, 1.5708f};
        case Button::Down:
            return {kArrow, 0.93f, 0.91f, 0.88f, 3.1416f};
        case Button::Left:
            return {kArrow, 0.93f, 0.91f, 0.88f, -1.5708f};
        case Button::L1:
            return {kNone, 0.95f, 0.92f, 0.88f, 0.0f, kGlyphL, kGlyph1};
        case Button::L2:
            return {kNone, 0.95f, 0.92f, 0.88f, 0.0f, kGlyphL, kGlyph2};
        case Button::R1:
            return {kNone, 0.95f, 0.92f, 0.88f, 0.0f, kGlyphR, kGlyph1};
        case Button::R2:
            return {kNone, 0.95f, 0.92f, 0.88f, 0.0f, kGlyphR, kGlyph2};
        case Button::Select:
            return {kSelect, 0.95f, 0.92f, 0.88f};
        case Button::Start:
            return {kStart, 0.95f, 0.92f, 0.88f};
        case Button::L3:
        case Button::R3:
        default:
            return {kNone, 0.9f, 0.9f, 0.9f};
    }
}

// The options button's mark made `height` pixels high, white with the logo's coverage as alpha,
// when it is not that size yet.
void make_mark(int height) {
    State& s = state();

    height = std::max(height, 8);

    // A mark already this size is kept.
    if (s.mark.id() != 0 && s.mark_height == height) {
        return;
    }

    const logo::Mask mask = logo::draw(height, false);
    std::vector<std::uint8_t> rgba(mask.alpha.size() * 4, 255);

    // White pixels, with the logo's coverage as their alpha.
    for (std::size_t i = 0; i < mask.alpha.size(); ++i) {
        rgba[i * 4 + 3] = mask.alpha[i];
    }

    s.mark.write(mask.width, mask.height, rgba, gpu::Filter::Linear);
    s.mark_height = height;
    s.mark_aspect = static_cast<float>(mask.width) / static_cast<float>(mask.height);
}

// An arm of the DualShock's d-pad; an action button that presses the d-pad is a button of its own.
bool is_arm(const TouchControl& c) {
    return c.kind == TouchControl::Kind::Button && c.action.empty()
           && (c.button == Button::Up || c.button == Button::Down || c.button == Button::Left
               || c.button == Button::Right);
}

bool ready() {
    State& s = state();

    // After a failed build the pad stays off.
    if (s.failed) {
        return false;
    }

    // The program is built on the first draw.
    if (!s.program) {
        std::string error;

        // A shader that fails to build turns the pad off for the session.
        if (!s.program.build({"touch overlay", kVertex, kFragment, kConstants}, error)) {
            log::warn("the on-screen pad cannot be drawn: {}", error);
            s.failed = true;
            return false;
        }
    }

    return true;
}

// Returns the constants of a quad at `place` in a window `aspect` times as wide as it is high.
Constants constants_for(const Place& place, float aspect) {
    const Look& look = place.look;
    // Convert the window's 0..1 coordinates to clip space, with y increasing upwards.
    const float across = place.stretch - 1.0f + place.reach;

    return {
        .box =
            {place.x * 2.0f - 1.0f,
             1.0f - place.y * 2.0f,
             place.radius * across * 2.0f / aspect,
             place.radius * place.reach * 2.0f},
        .tint = {look.r, look.g, look.b},
        .accent = accent(),
        .stretch = place.stretch,
        .extent = {across, place.reach},
        .angle = look.angle,
        .symbol = look.symbol,
        .label0 = look.label0,
        .label1 = look.label1,
    };
}

// Adds the plate before the overlapping controls, in the box spanned by the d-pad's arms.
void prepare_plate(std::span<const TouchControl> controls, float aspect) {
    State& s = state();

    float left = 1.0f;
    float right = 0.0f;
    float top = 1.0f;
    float bottom = 0.0f;
    float arm = 0.0f;

    // Button layouts can contain individual actions that also press a direction.
    for (const TouchControl& control : controls) {
        // Only the arms of the shared d-pad contribute to the plate.
        if (is_arm(control)) {
            left = std::min(left, control.x);
            right = std::max(right, control.x);
            top = std::min(top, control.y);
            bottom = std::max(bottom, control.y);
            arm = control.radius;
        }
    }

    // Layouts without a d-pad have no plate to draw.
    if (arm <= 0.0f) {
        return;
    }

    // The radius leaves a 20 percent margin around the arms.
    const Place place{
        (left + right) * 0.5f,
        (top + bottom) * 0.5f,
        (bottom - top) * 0.5f + arm * 1.2f,
        1.0f,
        1.0f,
        {kDpad, 0.93f, 0.91f, 0.88f}
    };

    s.quads.push_back({constants_for(place, aspect)});
}

// Uploads stale textures and prepares every quad of the frame.
void prepare_controls(const platform::TouchPad& touch, int height) {
    State& s = state();

    const auto controls = touch.controls();
    const auto now = std::chrono::steady_clock::now();

    // A first draw or a long pause presents the resting state immediately.
    const float dt = s.last == std::chrono::steady_clock::time_point{}
                         ? 1.0f
                         : std::min(std::chrono::duration<float>(now - s.last).count(), 1.0f);
    s.last = now;
    const float ease = 1.0f - std::exp(-dt / kPressEase);

    s.press.resize(controls.size(), 0.0f);
    s.quads.clear();
    prepare_plate(controls, touch.aspect());

    // The layout order controls overlap between neighbouring buttons.
    for (std::size_t i = 0; i < controls.size(); ++i) {
        const TouchControl& control = controls[i];

        // A hidden menu entry has no texture dependency.
        if (control.kind == TouchControl::Kind::Menu && !touch.menu_button()) {
            continue;
        }

        // Extra reach gives a pressed control's glow room outside its outline.
        const Place place{
            control.x, control.y, control.radius, control.stretch, 1.2f, look(control)
        };
        Quad quad{constants_for(place, touch.aspect())};

        // Icons and the logo's mark come from textures, which must exist before the pass.
        if (place.look.symbol == kIcon) {
            const auto icon = touch_icons::cell(control.icon).value_or(touch_icons::Cell{});

            quad.constants.icon_rect = {icon.u0, icon.v0, icon.u1, icon.v1};
            quad.constants.icon_half = kIconHalf;
            quad.texture = touch_icons::texture();
        } else if (place.look.symbol == kMenu) {
            // The rasterized mark spans twice its half height.
            const float mark_height =
                2.0f * kMarkHalf * control.radius * static_cast<float>(height);

            make_mark(static_cast<int>(std::lround(mark_height)));
            quad.constants.logo_half = {kMarkHalf * s.mark_aspect, kMarkHalf};
            quad.texture = s.mark.id();
        }

        float& press = s.press[i];
        const bool picked = touch.editing() && control.group == touch.selected();

        // Presses and selections show at once and releases ease out.
        press = touch.held(i) || touch.toggled(i) || picked ? 1.0f : press - press * ease;
        quad.constants.held = press;
        auto& [knob_x, knob_y] = quad.constants.knob;

        touch.knob(i, knob_x, knob_y);
        knob_x /= control.radius;
        knob_y /= control.radius;
        s.quads.push_back(quad);
    }
}

}  // namespace

void draw(platform::TouchPad& touch, int width, int height) {
    const State& s = state();

    // Minimized windows have no drawable to import.
    if (width <= 0 || height <= 0) {
        return;
    }

    touch.set_aspect(static_cast<float>(width) / static_cast<float>(height));

    // An invisible pad leaves the window colour untouched.
    if (!touch.visible() || !ready()) {
        return;
    }

    prepare_controls(touch, height);
    std::vector<gpu::Draw> draws;

    // A quad has the symbol's texture, or none.
    for (const Quad& quad : s.quads) {
        draws.push_back(
            {.program = &s.program,
             .constants = gpu::constants_of(quad.constants),
             .textures = {&quad.texture, 1},
             .blend = gpu::kOver,
             .topology = gpu::Topology::TriangleStrip,
             .count = 4}
        );
    }

    gpu::draw_pass({.name = "touch overlay", .target = {0, width, height}}, draws);
}

void set_accent(float r, float g, float b) {
    accent() = {r, g, b};
}

void release() {
    State& s = state();

    touch_icons::release();
    s.program.release();
    s.mark.release();
    s.press.clear();
    s.last = {};
    s.failed = false;
}

}  // namespace openrac::renderer::ui::touch_overlay
