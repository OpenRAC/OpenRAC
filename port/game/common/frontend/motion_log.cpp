// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The motion log: what moved between two shown frames, for finding a stutter.

#include "game/common/frontend/motion_log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "common/log.h"
#include "common/stats.h"
#include "game/common/frontend/effect_attachment.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "game/common/frontend/state.h"
#include "polaris/core/renderer.h"

namespace openrac::frontend {

namespace {

// Why a move of `step` in a tick is drawn part way or where the tick left it (geometry.h kept_pace):
// "near" (within `limit`), "pace" (farther, but at the pace of the tick before), "off-pace" (farther,
// and `miss` units off that pace) or "no-pace" (farther, with no tick before to keep pace with).
const char* motion_reason(
    const renderer::Vec3& step, float limit_squared, const renderer::Vec3* pace, float& miss
) {
    miss = 0.0f;

    // A move within the limit is near enough to blend.
    if (renderer::dot(step, step) <= limit_squared) {
        return "near";
    }

    // Farther, with no move the tick before to compare with.
    if (pace == nullptr) {
        return "no-pace";
    }

    const renderer::Vec3 off{step[0] - (*pace)[0], step[1] - (*pace)[1], step[2] - (*pace)[2]};

    miss = std::sqrt(renderer::dot(off, off));

    // A move within the limit of the tick before's pace keeps that pace.
    return miss * miss <= limit_squared ? "pace" : "off-pace";
}

}  // namespace

bool motion_log_on() {
    static const bool& on = stats::probe(
        "OPENRAC_MOTION_LOG",
        "each frame drawn: tick, alpha, frame time, and whether the eye and the fastest moby were "
        "drawn part way or snapped (and why), in the log"
    );

    return on;
}

namespace {

// Returns the motion log's words for the eye of `k` drawn `t` of the way between ticks: blended
// or snapped, and why.
std::string eye_motion(const Kept& k, float t) {
    std::string eye = "eye none";

    // A kept tick with a camera describes the eye; otherwise "eye none".
    if (k.has_state) {
        const auto& p1 = k.state.camera_position;

        // At the tick, or with no tick before, the eye is drawn where the tick has it.
        if (!k.has_prev_state || t >= 1.0f) {
            eye = std::format(
                "eye snap {} at ({:.2f} {:.2f} {:.2f})",
                // Which of the two the snap is.
                k.has_prev_state ? "tick" : "no-prev",
                p1[0],
                p1[1],
                p1[2]
            );
        } else {
            const auto& p0 = k.prev_state.camera_position;
            const renderer::Vec3 step{p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
            const renderer::Vec3* pace = camera_pace(k);
            float miss = 0.0f;
            // 64 is the camera's limit, 8 units squared, and 0.7 its turn's cosine limit
            // (geometry.h blend_pose).
            const char* why = motion_reason(step, 64.0f, pace, miss);
            const float turn = renderer::dot(k.prev_state.forward, k.state.forward);
            const bool cut = turn < 0.7f;

            // The eye blends when it did not cut and kept its place or pace.
            const bool blended =
                !cut && (std::string_view(why) == "near" || std::string_view(why) == "pace");
            const host::GameState drawn = blend_camera(k.prev_state, k.state, t, pace);

            eye = std::format(
                "eye {} {} step {:.2f} miss {:.2f} at ({:.2f} {:.2f} {:.2f})",
                // What the frame did with the eye, and why.
                blended ? "blend" : "snap",
                cut ? "cut" : why,
                std::sqrt(renderer::dot(step, step)),
                miss,
                drawn.camera_position[0],
                drawn.camera_position[1],
                drawn.camera_position[2]
            );
        }
    }

    return eye;
}

// The drawn moby of a tick that moved farthest into it: its index in the live list and its move,
// squared; none known when no drawn moby had a place last tick.
struct FarthestMoby {
    float farthest = -1.0f;  // The move, squared; -1 for none.
    std::size_t which = 0;   // Its index in the tick's live list.
    bool known = false;      // A moby with a place last tick was found.
};

// Returns the drawn moby of `k` that moved farthest into its tick.
FarthestMoby farthest_moby(const Kept& k) {
    // The moby that moved farthest into this tick.
    FarthestMoby found;

    // Each drawn moby with a place last tick.
    for (std::size_t i = 0; i < k.live.size() && i < k.addresses.size(); ++i) {
        const auto before = k.prev_matrices.find(k.addresses[i]);

        // A moby new this tick has no move to measure.
        if (before == k.prev_matrices.end()) {
            continue;
        }

        const auto& m0 = before->second;
        const auto& m1 = k.live[i].matrix;
        const renderer::Vec3 step{m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        const float d = renderer::dot(step, step);

        // The farthest move so far, squared, wins.
        if (d > found.farthest) {
            found.farthest = d;
            found.which = i;
            found.known = true;
        }
    }

    return found;
}

// How many drawn mobys of a tick were drawn where the tick left them, and how many were new.
struct SnappedMobys {
    int snapped = 0;  // Moved off their pace, or with no pace.
    int fresh = 0;    // New this tick: no place last tick.
};

// Returns how many of the drawn mobys of `k` snapped and how many were new.
SnappedMobys count_snapped(const Kept& k) {
    // Every moby: how many were drawn where the tick left them (moved off their pace, or no pace).
    SnappedMobys counted;

    // Each drawn moby, counted as new or snapped.
    for (std::size_t i = 0; i < k.live.size() && i < k.addresses.size(); ++i) {
        const auto before = k.prev_matrices.find(k.addresses[i]);

        // A moby new this tick counts as fresh.
        if (before == k.prev_matrices.end()) {
            ++counted.fresh;
            continue;
        }

        const auto& m0 = before->second;
        const auto& m1 = k.live[i].matrix;
        const renderer::Vec3 step{m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        float miss = 0.0f;
        // 16 is a moby's limit, 4 units squared (geometry.cpp kMobyStepSquared).
        const std::string_view why = motion_reason(step, 16.0f, moby_pace(k, k.addresses[i]), miss);

        // A move off its pace, or with none known, counts as snapped.
        counted.snapped += why != "near" && why != "pace" ? 1 : 0;
    }

    return counted;
}

// Returns the motion log's words for the mobys of `k` drawn `t` of the way between ticks: the one
// that moved farthest, blended or snapped, and how many snapped or were new.
std::string moby_motion(const Kept& k, float t) {
    const FarthestMoby far = farthest_moby(k);
    const SnappedMobys counted = count_snapped(k);

    // The farthest-moving moby gets a line of its own.
    if (far.known) {
        const std::uint32_t address = k.addresses[far.which];
        const auto& m0 = k.prev_matrices.at(address);
        const auto& m1 = k.live[far.which].matrix;
        const renderer::Vec3 step{m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        const renderer::Vec3* pace = moby_pace(k, address);
        float miss = 0.0f;
        // 16 is a moby's limit, 4 units squared (geometry.cpp kMobyStepSquared).
        const char* why = motion_reason(step, 16.0f, pace, miss);

        // The moby blends between ticks when it kept its place or pace.
        const bool blended =
            t < 1.0f && (std::string_view(why) == "near" || std::string_view(why) == "pace");
        // Between ticks the moby is drawn part way; at the tick, where it is.
        const renderer::Mat4 drawn = t < 1.0f ? blend_matrix(m0, m1, t, pace) : m1;

        return std::format(
            "moby {:#x} of {} ({} snapped, {} new) {} {} step {:.2f} miss {:.2f} at ({:.2f} {:.2f} "
            "{:.2f})",
            address,
            k.live.size(),
            counted.snapped,
            counted.fresh,
            blended ? "blend" : "snap",
            t >= 1.0f ? "tick" : why,
            std::sqrt(far.farthest),
            miss,
            drawn[12],
            drawn[13],
            drawn[14]
        );
    }

    // Mobys drawn but none with a place last tick get a line saying so.
    if (!k.live.empty()) {
        return std::format("moby new ({} live, none with a last place)", k.live.size());
    }

    return "moby none";
}

// Returns the biggest effect quad of `k` by its diagonal, none without quads; `biggest` gets its
// diagonal, squared (-1 for none).
const renderer::EffectQuad* biggest_quad(const Kept& k, float& biggest) {
    biggest = -1.0f;
    const renderer::EffectQuad* q = nullptr;

    // Each quad's size is its diagonal from corner 0 to corner 3, squared.
    for (const renderer::EffectQuad& e : k.effects) {
        const float dx = e.corner[0][0] - e.corner[3][0];
        const float dy = e.corner[0][1] - e.corner[3][1];
        const float dz = e.corner[0][2] - e.corner[3][2];
        const float d = dx * dx + dy * dy + dz * dz;

        // The biggest so far wins.
        if (d > biggest) {
            biggest = d;
            q = &e;
        }
    }

    return q;
}

// Returns the motion log's words for the unowned puff of `k` (a trail's or a particle's) that
// moved farthest in the tick and is still drawn part way, drawn `t` of the way between ticks.
std::string puff_motion(const Kept& k, float t) {
    // A puff of a trail or a particle (an id of its own, no owner) that moved farthest in
    // the tick and is still drawn part way, drawn as set_effect_quads draws it (blend_effect_quad): where its middle is.
    std::string puff = "puff none";
    float farthest_puff = -1.0f;

    // Each unowned puff with an id and corners last tick is a candidate.
    for (const renderer::EffectQuad& e : k.effects) {
        // Only unowned quads with an id have last corners of their own.
        const auto last = e.id != 0 && e.parent == 0 && e.attachment == 0
                              ? k.prev_effect_corners.find(e.id)
                              : k.prev_effect_corners.end();

        // A puff with no last corners is drawn where it is.
        if (last == k.prev_effect_corners.end()) {
            continue;
        }

        float d = 0.0f;

        // The move of its middle (half of corners 0 plus 3) along each axis.
        for (int i = 0; i < 3; ++i) {
            const float m =
                (e.corner[0][i] + e.corner[3][i] - last->second[0][i] - last->second[3][i]) * 0.5f;
            d += m * m;
        }

        // A slot used again by a new puff is drawn whole (kMaximumEffectStep, 4 units).
        if (d > farthest_puff && d < 16.0f) {
            farthest_puff = d;
            renderer::EffectQuad drawn = e;

            // Between ticks the puff is drawn part way, as the frame draws it.
            if (t < 1.0f) {
                blend_effect_quad(drawn, last->second, t);
            }

            puff = std::format(
                "puff {:#x} step {:.2f} at ({:.2f} {:.2f} {:.2f})",
                e.id,
                std::sqrt(d),
                (drawn.corner[0][0] + drawn.corner[3][0]) * 0.5f,
                (drawn.corner[0][1] + drawn.corner[3][1]) * 0.5f,
                (drawn.corner[0][2] + drawn.corner[3][2]) * 0.5f
            );
        }
    }

    return puff;
}

// How many effect quads of a tick have an id, corners last tick, and an owner.
struct QuadCounts {
    int with_id = 0;    // Quads with an id.
    int with_prev = 0;  // Of those, quads with corners last tick.
    int owned = 0;      // Quads with a parent or an attachment.
};

// Returns how many effect quads of `k` have an id, corners last tick, and an owner.
QuadCounts count_quads(const Kept& k) {
    QuadCounts counts;

    // Count the quads with an id, with corners last tick, and with an owner.
    for (const renderer::EffectQuad& e : k.effects) {
        counts.with_id += e.id != 0 ? 1 : 0;
        counts.with_prev += e.id != 0 && k.prev_effect_corners.contains(e.id) ? 1 : 0;
        counts.owned += e.parent != 0 || e.attachment != 0 ? 1 : 0;
    }

    return counts;
}

// Returns the word for how the biggest quad is drawn: blended with last corners (`known`), else
// snapped, by whether it has an id (`id`).
const char* quad_blend_word(bool known, std::uint32_t id) {
    // A quad with last corners blends.
    if (known) {
        return "blend";
    }

    // One without, by whether it has an id.
    return id == 0 ? "snap no-id" : "snap new";
}

// Returns the motion log's words for the effect quads of `k` drawn `t` of the way between ticks:
// the farthest puff, the counts, and the largest quad (the flight's planet, its world quad): its
// id, owner, whether the last tick had it (drawn part way) and where its middle is drawn.
std::string quad_motion(const Kept& k, float t) {
    float biggest = -1.0f;
    const renderer::EffectQuad* q = biggest_quad(k, biggest);

    // A tick without effect quads has none to describe.
    if (q == nullptr) {
        return "quad none";
    }

    const auto before =
        // A quad with no id has no last corners to look up.
        q->id != 0 ? k.prev_effect_corners.find(q->id) : k.prev_effect_corners.end();
    const bool known = before != k.prev_effect_corners.end();
    float mid[3] = {0, 0, 0};
    float was[3] = {0, 0, 0};

    // Its middle, the average of its four corners, now and last tick.
    for (int c = 0; c < 4; ++c) {
        // Each of the three coordinates.
        for (int i = 0; i < 3; ++i) {
            mid[i] += q->corner[c][i] / 4.0f;
            was[i] += known ? before->second[c][i] / 4.0f : q->corner[c][i] / 4.0f;
        }
    }

    // The quad moves part way only between ticks, and only with corners from last tick.
    const float tt = known && t < 1.0f ? t : 1.0f;
    const QuadCounts counts = count_quads(k);
    const std::string puff = puff_motion(k, t);

    return std::format(
        "{}; quads {} ({} with an id, {} of them in the last tick, {} owned); biggest id "
        "{:#x} parent {:#x} {} size {:.1f} step {:.2f} at ({:.2f} {:.2f} "
        "{:.2f})",
        puff,
        k.effects.size(),
        counts.with_id,
        counts.with_prev,
        counts.owned,
        q->id,
        q->parent,
        quad_blend_word(known, q->id),
        std::sqrt(biggest),
        std::sqrt(
            (mid[0] - was[0]) * (mid[0] - was[0]) + (mid[1] - was[1]) * (mid[1] - was[1])
            + (mid[2] - was[2]) * (mid[2] - was[2])
        ),
        was[0] + (mid[0] - was[0]) * tt,
        was[1] + (mid[1] - was[1]) * tt,
        was[2] + (mid[2] - was[2]) * tt
    );
}

// Returns the motion log's words for the sky's shells of `k`: the most any turned in the tick
// (degrees, its X axis), and whether a frame `t` of the way between ticks turns them part way
// (blend_turning) or shows the tick's.
std::string sky_motion(const Kept& k, float t) {
    // A tick without sky shells has no turn to describe.
    if (k.sky_shell_mask == 0) {
        return "sky none";
    }

    float most = -1.0f;

    // Each shell drawn on both ticks.
    for (std::size_t i = 0; i < k.sky_shells.size(); ++i) {
        // Bit i of each mask says shell i is drawn on that tick.
        if ((k.sky_shell_mask & k.prev_sky_shell_mask & (1u << i)) == 0) {
            continue;
        }

        const auto& a = k.prev_sky_shells[i];
        const auto& b = k.sky_shells[i];
        const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        const float lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);

        // A shell with a zero axis has no angle to measure.
        if (la > 0.0f && lb > 0.0f) {
            const float c = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);

            // 57.29578 turns radians to degrees.
            most = std::max(most, std::acos(std::clamp(c, -1.0f, 1.0f)) * 57.29578f);
        }
    }

    // With no shell on both ticks there is no turn; else the turn, and whether this frame
    // blends it (45.57 degrees is acos 0.7).
    return most < 0.0f ? std::format("sky {:#x} snap no-prev", k.sky_shell_mask)
                       : std::format(
                             "sky {:#x} {} turn {:.3f} deg",
                             k.sky_shell_mask,
                             t < 1.0f && most < 45.57f ? "blend" : "snap",
                             most
                         );
}

}  // namespace

void log_motion(const FramePresentation& output) {
    // Only with OPENRAC_MOTION_LOG, and with a kept tick to describe.
    if (!motion_log_on() || !g || !g->kept) {
        return;
    }

    const Kept& k = *g->kept;
    static std::chrono::steady_clock::time_point last{};

    const double since =
        // The first frame logged has no frame before it.
        last.time_since_epoch().count() == 0
            ? 0.0
            : std::chrono::duration<double, std::milli>(output.started - last).count();
    last = output.started;
    const float t = output.alpha;

    const std::string eye = eye_motion(k, t);
    const std::string moby = moby_motion(k, t);
    const std::string quad = quad_motion(k, t);
    const std::string sky = sky_motion(k, t);

    log::info(
        "motion tick {} alpha {:.3f} {} dt {:.2f} ms cost {:.2f} ms period {:.2f} ms level {} | {} "
        "| "
        "{} | {} | {}",
        k.frame,
        t,
        output.first ? "tick" : "between",
        since,
        pacing.cost * 1000.0,
        pacing.period.count() * 1000.0,
        k.level,
        eye,
        moby,
        sky,
        quad
    );
}

void log_pacing(const FramePresentation& output) {
    // OPENRAC_PACING: each frame shown, when (ms), how far between ticks, the refresh interval.
    static const bool& pacing_log =
        stats::probe("OPENRAC_PACING", "each frame shown and when, in the log");

    // Only with OPENRAC_PACING set.
    if (pacing_log) {
        static const auto t0 = output.started;

        log::info(
            "pace {} {:.2f} ms alpha {:.3f} {} refresh {:.2f} ms cost {:.2f} ms",
            g->kept->frame,
            std::chrono::duration<double, std::milli>(output.started - t0).count(),
            output.alpha,
            output.first ? "tick" : "between",
            pacing.interval * 1000.0,
            pacing.cost * 1000.0
        );
    }
}

}  // namespace openrac::frontend
