// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Transform anchors for captured effects, including objects drawn entirely by callbacks.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_set>

#include "polaris/core/math.h"

namespace openrac::host {
struct LiveMoby;
}

namespace openrac::renderer {
struct EffectQuad;
}

namespace openrac::frontend {

// Both source ticks and the displayed transform of an effect's anchor.
struct EffectParent {
    renderer::Mat4 previous;  // Source of the delayed display list's vertices.
    renderer::Mat4 current;   // Source of the directly captured quads.
    renderer::Mat4 drawn;     // Transform used to display the anchor this frame.
};

// Resolves `address` across captured ticks without requiring a visible mesh. Missing, reused or
// discontinuous anchors return no transform; `alpha` is the displayed fraction between ticks.
[[nodiscard]] std::optional<EffectParent> captured_effect_parent(
    std::span<const host::LiveMoby> previous,
    std::span<const host::LiveMoby> current,
    std::uint32_t address,
    float alpha
);

// Moves a current-tick quad to its displayed anchor. Rigid sprites follow position alone,
// preserving their world offset and shape even when the anchor turns; other quads follow its axes.
void follow_effect_parent(renderer::EffectQuad& quad, const EffectParent& parent);

// Moves a vertex of a strip laid out at the anchor's previous tick to its displayed anchor: with
// `position_only`, by the anchor's move alone (its world offset kept, as for what is drawn on the
// hero, whose axes turn while his shield and his weapon's beams do not), else through its axes.
void follow_strip_parent(float point[3], const EffectParent& parent, bool position_only);

// Blends retained world-space quad history, preserving rigid sprites' current shape.
// Displacements of four world units or more are treated as reused slots and left unchanged, and so
// is a shaped quad whose last corners do not move with its centre (another quad's corners).
void blend_effect_quad(
    renderer::EffectQuad& quad, const std::array<std::array<float, 4>, 4>& previous, float alpha
);

// The places (quad_place) of a tick's effect quads.
using QuadPlaces = std::unordered_set<std::uint64_t>;

// A key for where an effect quad lies: its four corners, bit for bit. Quads with one key lie on
// each other.
[[nodiscard]] std::uint64_t quad_place(const float (&corner)[4][4]);
[[nodiscard]] std::uint64_t quad_place(const std::array<std::array<float, 4>, 4>& corner);

// Whether shaped `quad` must be drawn where it is, not moved from the `previous` corners its id
// names: it lies where a quad of the last tick lay (`last_places`), so it did not move, or
// `previous` is still a quad of this tick (`places`). A callback numbers its quads in draw order,
// so when the game skips one, the next quad takes its id and names a quad that did not move.
[[nodiscard]] bool keeps_place(
    const renderer::EffectQuad& quad,
    const std::array<std::array<float, 4>, 4>& previous,
    const QuadPlaces& last_places,
    const QuadPlaces& places
);

}  // namespace openrac::frontend
