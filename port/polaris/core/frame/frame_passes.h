// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The passes a frame adds to the renderers' own, each at the place the frame plan gives it
// (Renderer::render): the lights chosen by the world's depth, the world kept before its particles,
// the temporal resolve, and what goes over the finished world before the HUD. Enhanced graphics,
// photo mode and the mods' drawing all go through here. An empty pass is skipped.

#pragma once

#include <array>
#include <cstddef>
#include <functional>

namespace openrac::renderer {

struct RenderTarget;

// Single-sample world depth supplied to coverage and lighting consumers.
struct WorldDepth {
    unsigned texture = 0;  // The depth texture's name.
    int width = 0;         // Width in pixels.
    int height = 0;        // Height in pixels.
};

// Chooses the lights each part of the screen reads, before world colour.
struct LightSelection {
    std::function<void(WorldDepth)> run;  // Called with the world's depth.
    // It only declares dispatches and uploads, with no draw or read-back: it can be recorded
    // together with the passes around it.
    bool prepares = false;
};

// Keeps the opaque world before particles go over it.
struct OpaqueCopy {
    std::function<void(const RenderTarget&)> run;  // Called with the world's target.
    unsigned texture = 0;  // The RGBA8 texture it fills, for the particles to read; 0 for none.
};

// Resolves completed world attachments into the target the HUD will draw into.
struct WorldResolve {
    // Called with the world's target; returns the target the HUD draws into.
    std::function<RenderTarget(const RenderTarget&)> record;
    bool joins_colour = false;  // This implementation can record inside the world colour chain.
};

// What goes over the finished world, before the HUD, in this order.
enum class AfterWorld {
    SplitViews,    // the players' views put on a split screen's frame
    ColourFinish,  // bloom and tone mapping the temporal resolve did not run
    HeatHaze,      // the mods' heat haze
    WorldDepth,    // the world's depth put back after the temporal resolve
    KeepWorld,     // the world kept for what the game reads back
    ModDrawing,    // the mods' drawing under the game's 2D
    DepthBlur,     // photo mode's depth blur
    Count
};

// A frame's added passes.
struct FramePasses {
    LightSelection light_selection{};
    OpaqueCopy opaque_copy{};
    WorldResolve world_resolve{};
    // One for each AfterWorld, called with the frame's target.
    std::
        array<std::function<void(const RenderTarget&)>, static_cast<std::size_t>(AfterWorld::Count)>
            after_world{};

    // The pass at `place` over the finished world.
    std::function<void(const RenderTarget&)>& at(AfterWorld place) {
        return after_world[static_cast<std::size_t>(place)];
    }
};

}  // namespace openrac::renderer
