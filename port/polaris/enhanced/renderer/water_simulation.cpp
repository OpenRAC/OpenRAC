// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The water simulation's frame: the tick, the scene snapshot, and the passes that step the shallow
// water.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "common/env.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "polaris/enhanced/renderer/water_impulse_contact.h"
#include "polaris/enhanced/renderer/water_internal.h"
#include "polaris/enhanced/renderer/water_window.h"

namespace openrac::enhanced::water_detail {

// Each pass needs a fresh scene snapshot, even when the simulation tick is already prepared.
void Water::prepare(const renderer::FrameInput& input) {
    prepare_frame(input, true);
}

// Prepare the simulation once per tick and apply session or scripted diagnostic views.
bool Water::adopt(const Selection& selection) {
    const bool compatible = selection.body >= 0 && m_sim_body >= 0
                            && water_window_same_height(selection.height, m_sim_height);
    const bool changed = selection.body != m_sim_body && !compatible;

    m_sim_body = selection.body;
    m_sim_height = selection.height;
    stats::gauge("water simulation cells", selection.body >= 0 ? double(kWindowCells) : 0.);
    stats::gauge("water simulation body", double(selection.body));

    return changed;
}

void Water::prepare_frame(const renderer::FrameInput& input, bool lighting) {
    const profiling::Zone trace("Prepare enhanced water");
    const auto start = begin_frame(input);

    // With water off, nothing is pending.
    if (!m_enabled) {
        stop_frame(input, start.epoch);
        return;
    }

    // A frame already prepared only needs its lighting.
    if (input.frame == m_prepared_frame && !start.debug_reset) {
        // Lighting asked for later in the frame runs once.
        if (lighting && m_lighting_pending) {
            update_lighting(input);
            m_lighting_pending = false;
        }

        return;
    }

    m_prepared_frame = input.frame;
    m_lighting_pending = false;
    advance_clock(input);
    update_ocean();
    const auto impulses = take_impulses(input);
    Selection selection{input.water_interactor.value_or(renderer::Vec3{0, 0, 100000})};

    selection.height = m_sim_height;
    find_visible_surfaces(input, selection);
    select_body(selection);
    touch_ocean(selection);
    touch_by_impulses(impulses, selection);
    retire(selection);
    const bool changed = adopt(selection);

    // Lighting runs when water is seen or simulated.
    if (selection.visible_surfaces != 0 || selection.body >= 0) {
        // Lighting now, or later in the frame.
        if (lighting) {
            update_lighting(input);
        } else {
            m_lighting_pending = true;
        }
    }

    // Without a body nothing is simulated.
    if (selection.body < 0) {
        remember_tick(input, selection.hero, start.epoch);
        m_last_frame = std::numeric_limits<std::uint64_t>::max();
        return;
    }

    run_tick(input, selection, impulses, start, changed);
}

Water::FrameStart Water::begin_frame(const renderer::FrameInput& input) {
    m_mesh->begin_pass();
    m_ocean_drawn = false;
    m_ocean_eye = input.camera.position;
    m_view_projection = renderer::multiply(input.camera.projection, input.camera.view);
    m_bound = false;
    m_effect_setups = 0;
    const auto options = water_debug_settings();
    const auto epoch = g_water_reset_epoch.load();

    const bool debug_reset =
        epoch != m_reset_epoch || options.current_scale != m_debug.current_scale;
    m_debug = options;
    const auto scripted_view = env::integer(env::Var::WaterView, -1);

    // OPENRAC_WATER_VIEW picks a debug view from 0 to 17.
    if (scripted_view >= 0) {
        m_debug.view = int(std::clamp<std::int64_t>(scripted_view, 0, 17));
    }

    m_enabled = input.enhanced_water && !water_disabled();
    g_water_ready.store(m_enabled);

    return {epoch, debug_reset};
}

void Water::stop_frame(const renderer::FrameInput& input, std::uint64_t epoch) {
    m_lighting_pending = false;
    m_impulse_frame = input.frame;
    m_last_frame = m_prepared_frame = m_clock_frame = std::numeric_limits<std::uint64_t>::max();
    m_sim_body = -1;
    m_exit_time = -1;
    m_sim_weight = 1;
    m_reset_epoch = epoch;
}

void Water::advance_clock(const renderer::FrameInput& input) {
    // The clock moves once per frame.
    if (m_clock_frame != input.frame) {
        // Advance by the frames since the last one, at most four, unless paused.
        if (!m_debug.paused && m_clock_frame != std::numeric_limits<std::uint64_t>::max()
            && input.frame > m_clock_frame) {
            m_time +=
                double(std::min<std::uint64_t>(input.frame - m_clock_frame, 4)) / input.tick_rate;
        }

        m_clock_frame = input.frame;
    }
}

Water::ImpulseBatch Water::take_impulses(const renderer::FrameInput& input) {
    ImpulseBatch batch;

    // Gather this frame's impulses once.
    if (m_impulse_frame != input.frame && !m_debug.paused) {
        // Take impulses up to the limit.
        for (auto impulse : input.water_impulses) {
            // The impulse table is full.
            if (batch.count == renderer::kWaterImpulseLimit) {
                break;
            }

            // Invalid impulses are skipped.
            if (!renderer::valid_water_impulse(impulse)) {
                continue;
            }

            // Capture supplies zero-length explosions and nonzero swept projectiles.
            // Tune before both activation/contact queries and GPU kicks, so the slider's
            // radius and zero-strength opt-out agree even for an idle pond.
            const bool explosion = impulse.from == impulse.to;

            impulse.strength = std::min(
                4.f,
                impulse.strength
                    * (explosion ? m_debug.explosion_strength : m_debug.projectile_strength)
            );
            impulse.radius = std::clamp(
                impulse.radius * (explosion ? m_debug.explosion_radius : m_debug.projectile_radius),
                .05f,
                4.f
            );

            // An impulse with no strength adds nothing.
            if (impulse.strength == 0) {
                continue;
            }

            batch.starts[batch.count] =
                {impulse.from[0], impulse.from[1], impulse.from[2], impulse.radius};
            batch.ends[batch.count++] =
                {impulse.to[0], impulse.to[1], impulse.to[2], impulse.strength};
        }
    }

    m_impulse_frame = input.frame;

    return batch;
}

void Water::find_visible_surfaces(const renderer::FrameInput& input, Selection& selection) const {
    selection.ocean_height = std::abs(m_coast.front()[0]) - 512.f;
    const auto view_projection = renderer::multiply(input.camera.projection, input.camera.view);

    // Find which water surfaces can be seen, from each strip's bounds.
    for (const auto& strip : input.strips) {
        // Skip strips that are not water or do not fit the vertex list.
        if (strip.surface == 0 || strip.surface > 7 || strip.count < 3
            || std::size_t(strip.first) + strip.count > input.strip_vertices.size()) {
            continue;
        }

        renderer::Vec3 low{1e20f, 1e20f, 1e20f};
        renderer::Vec3 high{-1e20f, -1e20f, -1e20f};

        // The strip's bounds.
        for (const auto& v : input.strip_vertices.subspan(strip.first, strip.count)) {
            const renderer::Vec3 p{v.x, v.y, v.z};

            // Grow the bounds per axis.
            for (unsigned axis = 0; axis < 3; ++axis) {
                low[axis] = std::min(low[axis], p[axis]);
                high[axis] = std::max(high[axis], p[axis]);
            }
        }

        // The ocean's height comes from its strip.
        if (m_ocean_spectra[0] && strip.surface == 1) {
            selection.ocean_height = input.strip_vertices[strip.first].z;
        }

        // Mark the surface as seen when its bounds are in view.
        if (water_window_visible(view_projection, low, high)) {
            selection.visible_surfaces |= 1u << strip.surface;
        }
    }
}

void Water::score_cell(
    Selection& selection, float& best, const BodyScan& scan, int cx, int cy
) const {
    const auto& hero = selection.hero;
    const auto& cell = m_coast[unsigned(scan.body[3][3]) + cy * scan.width + cx];

    // Only wet cells count.
    if (cell[0] < .5f) {
        return;
    }

    const float px = scan.body[0][0] + (float(cx) + .5f) * .5f;
    const float py = scan.body[0][1] + (float(cy) + .5f) * .5f;
    const float dz = hero[2] - (cell[0] - 512.f);
    const float xy = (hero[0] - px) * (hero[0] - px) + (hero[1] - py) * (hero[1] - py);
    const bool contact = xy < 4.f && dz > -1.8f && dz < .5f;

    // A body is a candidate only when seen or touched, within the window and a height
    // range.
    if ((!scan.visible && !contact)
        || xy > (kWindowSize * kWindowSpacing * .46875f) * (kWindowSize * kWindowSpacing * .46875f)
        || std::abs(dz) > 12.f) {
        return;
    }

    selection.contact = selection.contact || contact;
    float score = xy + dz * dz * 4.f;

    // The body already simulated is preferred, so the choice does not flicker.
    if (int(scan.index) == m_sim_body) {
        score *= .9f;
    }

    // Keep the best scoring body.
    if (score < best) {
        best = score;
        selection.body = int(scan.index);
        selection.height = cell[0] - 512.f;
    }
}

void Water::select_body(Selection& selection) const {
    const auto& hero = selection.hero;
    float best = std::numeric_limits<float>::max();

    // Only static bake metadata is queried here. The dynamic state stays on the GPU.
    for (unsigned b = 0; b < m_bodies.size() / 5; ++b) {
        const auto* body = m_bodies.data() + static_cast<std::size_t>(b) * 5;
        const int width = int(body[1][3]);
        const int height = int(body[2][3]);
        const int x = std::clamp(int(std::floor((hero[0] - body[0][0]) / .5f)), 0, width - 1);
        const int y = std::clamp(int(std::floor((hero[1] - body[0][1]) / .5f)), 0, height - 1);
        const bool visible = (selection.visible_surfaces & (1u << unsigned(body[0][3]))) != 0;
        const BodyScan scan{body, b, width, visible};

        // Clipped bounds visit each edge cell once, retaining scan/tie order.
        for (int cy = std::max(y - 3, 0); cy <= std::min(y + 3, height - 1); ++cy) {
            // Look at the coast cells near the hero.
            for (int cx = std::max(x - 3, 0); cx <= std::min(x + 3, width - 1); ++cx) {
                score_cell(selection, best, scan, cx, cy);
            }
        }
    }
}

bool Water::on_open_ocean(const renderer::Vec3& point) const {
    const bool outside = point[0] < m_ocean_grid[0] || point[1] < m_ocean_grid[1]
                         || point[0] >= m_ocean_grid[0] + kOceanSide * .5f
                         || point[1] >= m_ocean_grid[1] + kOceanSide * .5f;
    const auto end = m_ocean_dry_regions.begin() + m_ocean_dry_count;

    const bool dry = std::any_of(m_ocean_dry_regions.begin(), end, [&](const Texel& rect) {
        return point[0] >= rect[0] && point[1] >= rect[1] && point[0] < rect[2]
               && point[1] < rect[3];
    });

    return m_ocean_spectra[0] && outside && !dry;
}

void Water::touch_ocean(Selection& selection) const {
    // Open ocean takes over when no body is touched.
    if (!selection.contact && on_open_ocean(selection.hero)) {
        const float dz = selection.hero[2] - selection.ocean_height;

        // The hero touches the ocean surface.
        if (dz > -1.8f && dz < .5f) {
            selection.body = 0;
            selection.height = selection.ocean_height;
            selection.contact = true;
        }
    }
}

void Water::touch_by_impulses(const ImpulseBatch& impulses, Selection& selection) const {
    // Hits wake water even when Ratchet is on the bank or above the pond. Keep an active
    // swimming window in preference to remote hits; one bounded local grid remains in use.
    // Without contact, an impulse that crosses water starts the simulation there.
    if (selection.contact || !impulses.count) {
        return;
    }

    const float ocean_height = selection.ocean_height;

    // Test each impulse's segment.
    for (unsigned i = 0; i < impulses.count; ++i) {
        const auto& a = impulses.starts[i];
        const auto& b = impulses.ends[i];

        const renderer::WaterImpulse impulse{{a[0], a[1], a[2]}, {b[0], b[1], b[2]}, a[3], b[3]};

        // An impulse that hits a body starts it.
        if (const auto hit = water_impulse_contact(m_bodies, m_coast, impulse)) {
            selection.hero = hit->point;
            selection.body = hit->body;
            selection.height = selection.hero[2];
            selection.contact = selection.effect_contact = true;
            return;
        }

        // Only an ocean can be crossed.
        if (!m_ocean_spectra[0]) {
            continue;
        }

        // An impulse that crosses the ocean surface starts the ocean.
        const float dz = b[2] - a[2];

        const float t =
            std::abs(dz) > 1e-5f ? std::clamp((ocean_height - a[2]) / dz, 0.f, 1.f) : 0.f;
        const renderer::Vec3 point{
            std::lerp(a[0], b[0], t), std::lerp(a[1], b[1], t), ocean_height
        };

        // The crossing point must be on open ocean, within the impulse's radius.
        if (std::abs(std::lerp(a[2], b[2], t) - ocean_height) <= b[3] && on_open_ocean(point)) {
            selection.hero = point;
            selection.body = 0;
            selection.height = ocean_height;
            selection.contact = selection.effect_contact = true;
            return;
        }
    }
}

void Water::retire(Selection& selection) {
    // Let the last wake settle for five seconds after contact/relevance ends.
    // Keep its window fixed so Ratchet walking away cannot drag or reset it.
    selection.retiring = m_sim_body >= 0 && !selection.contact;

    // In contact the simulation runs at full weight.
    if (selection.contact) {
        m_exit_time = -1;
        m_sim_weight = 1;
    } else if (selection.retiring) {
        // Record when the hero left the water.
        if (m_exit_time < 0) {
            m_exit_time = m_time;
        }

        const float elapsed = float((m_time - m_exit_time) / 5.);
        const float t = std::clamp(elapsed, 0.f, 1.f);

        m_sim_weight = 1.f - t * t * (3.f - 2.f * t);
        selection.body = t < 1.f ? m_sim_body : -1;
        selection.height = m_sim_height;
        selection.hero = m_hero;
    } else if (m_exit_time >= 0) {
        selection.body = -1;
    }
}

std::array<float, 2> Water::hand_impulses(const renderer::FrameInput& input, bool still) const {
    std::array<float, 2> impulses{};

    // Each hand that moved in the water pushes the surface.
    for (unsigned hand = 0; hand < impulses.size(); ++hand) {
        const auto& now = input.water_hands[hand];
        const auto& last = m_hands[hand];

        // Hands push only in steady contact, with a position this frame and the last.
        if (still || !now || !last) {
            continue;
        }

        const auto& from = *last;
        const auto& to = *now;
        float moved = 0;

        // Squared distance the hand moved.
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float delta = to[axis] - from[axis];

            moved += delta * delta;
        }

        // Ignore discontinuous poses; a hand cannot sweep metres in one tick.
        if (moved < 4.f) {
            impulses[hand] =
                std::min(1.f, std::sqrt(moved) * 5.f) * m_debug.interaction_strength * .5f;
        }
    }

    return impulses;
}

std::array<int, 2> Water::tick_window(const Selection& selection) const {
    const auto& hero = selection.hero;

    return selection.retiring
               ? m_window_origin
               : std::array<int, 2>{
                     int(std::floor(hero[0] / kWindowSpacing)) - int(kWindowSize / 2),
                     int(std::floor(hero[1] / kWindowSpacing)) - int(kWindowSize / 2)
                 };
}

unsigned Water::tick_steps(const renderer::FrameInput& input, bool reset) const {
    unsigned steps = 0;

    // A reset takes one step; otherwise one per frame passed, at most four.
    if (reset) {
        steps = 1;
    } else if (!m_debug.paused) {
        steps = unsigned(std::min<std::uint64_t>(input.frame - m_last_frame, 4));
    }

    return steps;
}

void Water::run_tick(
    const renderer::FrameInput& input,
    const Selection& selection,
    const ImpulseBatch& impulses,
    const FrameStart& start,
    bool changed
) {
    const auto& hero = selection.hero;
    const auto window = tick_window(selection);
    float distance = 0;

    // Squared distance the hero moved since the last step.
    for (unsigned a = 0; a < 3; ++a) {
        distance += (hero[a] - m_hero[a]) * (hero[a] - m_hero[a]);
    }

    const bool reset =
        changed || start.debug_reset || m_last_frame == std::numeric_limits<std::uint64_t>::max()
        || input.frame < m_last_frame || input.frame - m_last_frame > 8 || distance > 144;
    const unsigned steps = tick_steps(input, reset);

    // Nothing to step this frame.
    if (steps == 0) {
        remember_tick(input, hero, start.epoch);
        return;
    }

    const bool still = reset || selection.retiring || selection.effect_contact;

    const float impulse =
        input.water_interactor && !still
            ? std::min(1.0f, std::sqrt(distance) * 2.5f) * m_debug.interaction_strength
            : 0.f;
    const auto hands = hand_impulses(input, still);

    const SimulationUpdate update{
        input,
        hero,
        window,
        hands,
        std::span<const Texel>(impulses.starts).first(impulses.count),
        std::span<const Texel>(impulses.ends).first(impulses.count),
        impulse,
        steps,
        reset
    };

    // A failed step turns the water off.
    if (!simulate(update)) {
        m_enabled = false;
        g_water_ready.store(false);
        return;
    }

    g_water_ready.store(true);
    m_window_origin = window;
    remember_tick(input, hero, start.epoch);
    stats::gauge("water simulation state bytes", double(kWindowCells * sizeof(Texel) * 2));
    stats::gauge("water projectile and blast impulses", double(impulses.count));
    stats::gauge("water impulse", double(impulse));
    stats::gauge("water hand impulse", double(hands[0] + hands[1]));
}

void Water::remember_tick(
    const renderer::FrameInput& input, const renderer::Vec3& hero, std::uint64_t epoch
) {
    m_reset_epoch = epoch;
    m_last_frame = input.frame;
    m_hero = hero;
    m_hands = input.water_hands;
}
}  // namespace openrac::enhanced::water_detail
