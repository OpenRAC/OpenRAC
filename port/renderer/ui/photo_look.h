// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's look: the picture in the window changed as a camera and a photo editor would
// (exposure, colour, film filters, a lens blur, light and a crop), with renderer/gl/gl.h's calls,
// so it runs on an OpenGL window and on the Vulkan renderer's alike. The game's picture is
// copied, then drawn back through one shader. Nothing of the game changes: only the window.
//
// Every setting is a number, so two looks can be mixed (mix): photo mode eases from one to the
// next instead of jumping.
//
// Its GL objects are made at the first use and freed by release(), while the context is current.

#pragma once

#include <array>

namespace openrac::renderer::ui::photo_look {

// A filter: how a film stock or a colourist would treat the picture. Grade{} changes nothing.
struct Grade {
    std::array<float, 9> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1};  // channel mix in linear light, rows
    float contrast = 0.0f;                                   // the film curve: -1 to 1
    float shoulder = 0.0f;                                   // 0 to 1: the whites rolled off
    float saturation = 1.0f;                                 // a factor
    float vibrance = 0.0f;                                   // the dull colours raised, 0 to 1
    std::array<float, 3> lift{};                             // colour in the blacks
    std::array<float, 3> gain{1, 1, 1};                      // colour on the whites
    std::array<float, 3> shadow_tint{};                      // added to the dark tones
    std::array<float, 3> high_tint{};                        // added to the bright tones
    std::array<float, 4> greens_blues{};  // greens: hue shift, saturation; blues: the same
    std::array<float, 2> oranges{};       // oranges (skin, Ratchet's fur): hue shift, saturation
    float mono = 0.0f;                    // 0 colour to 1 black and white
    std::array<float, 3> mono_weights{0.2126f, 0.7152f, 0.0722f};  // its channel weights
    std::array<float, 3> mono_tone{1, 1, 1};                       // its toning colour
    float posterize = 0.0f;                                        // a comic's few tones, 0 to 1
    float halftone = 0.0f;                                         // print dots, 0 to 1
    float ink = 0.0f;                                              // outlines in ink, 0 to 1
    float halation = 0.0f;  // red light bleeding round highlights
    std::array<float, 3> halation_colour{1.0f, 0.3f, 0.12f};
    float diffusion = 0.0f;   // a soft mist filter, 0 to 1
    float vignette = 0.0f;    // the filter's own, added to the player's
    float grain = 0.0f;       // the filter's own, added to the player's
    float grain_size = 1.0f;  // a factor
};

// The look's settings. Each is neutral at its default: a Look{} changes nothing.
struct Look {
    float exposure = 0.0f;     // stops: +1 twice as bright
    float contrast = 0.0f;     // -1 to 1
    float highlights = 0.0f;   // -1 to 1: the bright tones
    float shadows = 0.0f;      // -1 to 1: the dark tones
    float saturation = 0.0f;   // -1 (grey) to 1
    float temperature = 0.0f;  // -1 (blue) to 1 (orange)
    float tint = 0.0f;         // -1 (green) to 1 (magenta)
    Grade grade;               // the filter, already mixed by its strength
    float isolate = 0.0f;      // 0 to 1: colour pop, the hue below kept and the rest grey
    float isolate_hue = 0.0f;  // 0 to 1 round the colour wheel
    float vignette = 0.0f;     // 0 to 1
    float grain = 0.0f;        // 0 to 1
    float sharpen = 0.0f;      // 0 to 1
    float aberration = 0.0f;   // 0 to 1: colours split at the edges
    float blur = 0.0f;         // 0 to 1: the lens blur's strength (0 off)
    float blur_round = 0.0f;   // 0 a sharp band (tilt-shift) to 1 a sharp circle
    float focus_size = 0.15f;  // the sharp band's or circle's half size, a share of the height
    std::array<float, 2> focus{0.5f, 0.5f};  // the sharp point, picture units from the bottom left
    float shade = 0.0f;                      // -1 to 1: the dark tones lifted or deepened
    float light = 0.0f;                      // -1 to 1: the light's strength on the bright tones
    std::array<float, 3> light_colour{1, 1, 1};  // the light's colour (white: the game's)
    float light_angle = 0.0f;     // radians: where the wash comes from, 0 the right, turning up
    float wash = 0.0f;            // 0 to 1: a soft light from that side
    float glow = 0.0f;            // 0 to 1: the bright parts spread
    std::array<float, 4> bars{};  // left, right, bottom, top: share of the picture cut
    float seed = 0.0f;            // the grain's pattern
};

// `filter` mixed into Grade{} by `strength` (0 none, 1 all of it).
Grade with_strength(const Grade& filter, float strength);

// `a` moved a share `t` (0 to 1) of the way to `b`, every setting at once. Hues take the short
// way round the colour wheel.
Look mix(const Look& a, const Look& b, float t);

// The largest gap between two looks' settings: 0 when they are the same.
float distance(const Look& a, const Look& b);

// Says whether `look` changes nothing (no pass is drawn then).
bool neutral(const Look& look);

// Draws the window's box (`x`, `y` from its bottom left, `width` x `height`, framebuffer pixels)
// of the default framebuffer, `window_width` x `window_height`, back through `look`.
void apply(
    int window_width, int window_height, int x, int y, int width, int height, const Look& look
);

// The same over `framebuffer`, `target_width` x `target_height` (a photo drawn larger than the
// window).
void apply_to(
    unsigned framebuffer,
    int target_width,
    int target_height,
    int x,
    int y,
    int width,
    int height,
    const Look& look
);

void release();

}  // namespace openrac::renderer::ui::photo_look
