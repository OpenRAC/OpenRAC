// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The window blurred, as the launcher's desktop header blurs the page under it (backdrop-filter):
// the game menu lies over this (debug/menu_window.cpp game_backdrop). The rows are read from the
// default framebuffer, halved a few times and blurred with a Gaussian there, with polaris/gpu.
// A Blur also blurs any other framebuffer from one small copy (ui/picture_bars.h).
//
// Its GPU objects are made at the first blur and freed by release(), while the device is open.

#pragma once

#include <memory>

namespace openrac::renderer::ui::backdrop_blur {

// A blurred picture of the window's top rows: its texture, the first row the bottom (OpenGL's way).
struct Picture {
    unsigned int texture = 0;      // 0 when nothing could be made
    int rows = 0;                  // the window's rows it shows, from its top
    unsigned int framebuffer = 0;  // reads the texture, for a blit
    int width = 0;                 // the texture's size
    int height = 0;
};

// A darkening laid over the blur as it is enlarged, with the same noise against banding: an
// overlay drawn as a gradient on top banded in eight bits (stripes down the dark edges).
struct Shade {
    float r = 0.0f, g = 0.0f, b = 0.0f;  // the colour it darkens toward
    float top = 0.0f;                    // how far at the top, then down to
    float bottom = 0.0f;                 // how far at the foot
    float side = 0.0f;                   // how far more at the left and right edges
    float side_width = 0.0f;             // over this share of the width, fading inward
};

// A framebuffer with one sample a pixel, and its size in pixels.
struct Source {
    unsigned int framebuffer = 0;
    int width = 0;
    int height = 0;
};

// How small_blur blurs: from one copy `width` texels wide, in the source's shape.
struct SmallBlur {
    int width = 64;      // the copy's width, in texels
    float sigma = 3.0f;  // the Gaussian's, in those texels
    float ease = 0.2f;   // the seconds a change takes to show
    float every = 0.0f;  // the seconds between two blurs; the last one stays good until then
    Shade shade;
};

// A blur with GPU objects of its own, so that two users never resize each other's. Only the thread
// that draws uses it.
class Blur {
public:
    Blur();
    ~Blur();
    Blur(const Blur&) = delete;
    Blur& operator=(const Blur&) = delete;

    // The free blur() below, with this blur's objects.
    Picture blur(int width, int height, int rows, float sigma, const Shade& shade);

    // Blurs all of `source` as `how` says: one small copy and passes over a few thousand pixels,
    // whatever the source's size. The picture stays good until the next call.
    Picture small_blur(const Source& source, const SmallBlur& how);

    // Frees the GPU objects (the device is open); the next blur makes them again.
    void release();

private:
    struct State;

    // Makes the GPU objects on the first blur; false once a failure has turned the blur off.
    bool ready();

    std::unique_ptr<State> m_state;  // null until the first blur
};

// Blurs the window's top `rows` (framebuffer pixels) of the default framebuffer, `width` x
// `height`, with a Gaussian of `sigma` pixels. The picture stays good until the next call.
Picture blur(int width, int height, int rows, float sigma, const Shade& shade = {});

// Frees the blur's shader and targets (the context is current); the next blur makes them again.
void release();

}  // namespace openrac::renderer::ui::backdrop_blur
