// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The effects snapshots of effects_dump.h: taken on the render thread every kEvery frames while a
// recording runs, kept as JSON text, the last kKept of them.

#include "effects_dump.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <limits>
#include <mutex>
#include <vector>

namespace openrac::frontend::effects_dump {

namespace {

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the recording's free functions carry no state pointer (11.4)

// Whether a recording runs; set by arm(), read by the render and game threads.
std::atomic<bool> g_armed{false};

// The frames offered since arm(), counted on the render thread.
std::atomic<unsigned> g_frames{0};

// Guards g_snapshots, g_note and g_particles, which the game and render threads both touch.
std::mutex g_mutex;

// The snapshots taken, oldest first, at most kKept (under g_mutex).
std::vector<std::string> g_snapshots;
std::string g_note;       // the game's latest notes (under g_mutex)
std::string g_particles;  // the latest frame's particles near Ratchet (under g_mutex)

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// How often a snapshot is taken, how many are kept, and how near Ratchet an item is listed.
constexpr unsigned kEvery = 20;     // frames between snapshots
constexpr std::size_t kKept = 400;  // the last so many snapshots
constexpr float kNear = 6.0f;       // items closer than this to Ratchet are listed

// Returns the straight-line distance between `a` and `b`, in world units.
float distance(const renderer::Vec3& a, const renderer::Vec3& b) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];

    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Returns `value` as a JSON number of four significant digits, or null when it is not finite.
std::string number(float value) {
    return std::isfinite(value) ? std::format("{:.4g}", value) : std::string("null");
}

// Returns `v` as a JSON array of three numbers.
std::string vec(const renderer::Vec3& v) {
    return std::format("[{},{},{}]", number(v[0]), number(v[1]), number(v[2]));
}

// The extent of one strip's vertices: bounds, distance to Ratchet and colour range.
struct StripExtent {
    renderer::Vec3 low;           // The least x, y and z.
    renderer::Vec3 high;          // The greatest x, y and z.
    float nearest;                // The distance of the vertex nearest Ratchet.
    std::uint32_t rgba_low;       // The least RGBA word.
    std::uint32_t rgba_high = 0;  // The greatest RGBA word.
};

// Returns the extent of `strip`'s vertices in `input`, measured from `hero`. A strip whose range
// runs past the vertices is read up to their end.
StripExtent strip_extent(
    const renderer::EffectStrip& strip,
    const renderer::FrameInput& input,
    const renderer::Vec3& hero
) {
    const auto vertices = input.strip_vertices;
    // The bounds and colour range start past their ends, so the first vertex sets them.
    constexpr float kBig = std::numeric_limits<float>::max();
    StripExtent e{{kBig, kBig, kBig}, {-kBig, -kBig, -kBig}, kBig, 0xFFFFFFFFu};

    const std::uint64_t end = std::min<std::uint64_t>(
        static_cast<std::uint64_t>(strip.first) + strip.count, vertices.size()
    );

    // A strip whose range runs past the vertices is read up to their end.
    for (std::uint64_t v = strip.first; v < end; ++v) {
        const renderer::Vec3 p{vertices[v].x, vertices[v].y, vertices[v].z};

        // The bounds grow on each of the three axes.
        for (int k = 0; k < 3; ++k) {
            e.low[k] = std::min(e.low[k], p[k]);
            e.high[k] = std::max(e.high[k], p[k]);
        }

        e.nearest = std::min(e.nearest, distance(p, hero));
        // By the alpha byte, then the colour: the brightest and the darkest vertex.
        e.rgba_low = std::min(e.rgba_low, vertices[v].rgba);
        e.rgba_high = std::max(e.rgba_high, vertices[v].rgba);
    }

    return e;
}

// Returns a strip's fog terms as a JSON array, or null when the strip is not fogged.
std::string fog_json(const renderer::EffectStrip& strip) {
    // Fog terms are written only for a fogged strip.
    if (!strip.fogged) {
        return "null";
    }

    return std::format(
        "[{},{},{},{}]",
        number(strip.fog[0]),
        number(strip.fog[1]),
        number(strip.fog[2]),
        number(strip.fog[3])
    );
}

// Returns the strips near Ratchet as JSON array entries: each one's bounds, nearest vertex and
// colour range, with how it is drawn.
std::string strips_json(const renderer::FrameInput& input, const renderer::Vec3& hero) {
    std::string out;
    bool first = true;

    // Each strip's bounds, nearest vertex and colour range; only the strips near Ratchet are
    // listed.
    for (std::size_t i = 0; i < input.strips.size(); ++i) {
        const renderer::EffectStrip& strip = input.strips[i];
        const StripExtent e = strip_extent(strip, input, hero);

        // A strip with no vertex near Ratchet is left out of the snapshot.
        if (e.nearest >= kNear) {
            continue;
        }

        out += std::format(
            "{}{{\"i\":{},\"surface\":{},\"count\":{},\"image\":{},"
            "\"before_mobys\":{},\"depth_write\":{},\"fog\":{},\"fog_colour\":\"{:06x}\","
            "\"uv_motion\":{},\"min\":{},\"max\":{},\"nearest\":{},\"rgba\":[\"{:08x}\",\"{:08x}\"]"
            "}}",
            first ? "" : ",",
            i,
            strip.surface,
            strip.count,
            strip.image,
            strip.before_mobys ? 1 : 0,
            strip.state.depth_write ? 1 : 0,
            fog_json(strip),
            strip.fog_colour,
            strip.uv_motion.enabled ? 1 : 0,
            vec(e.low),
            vec(e.high),
            number(e.nearest),
            e.rgba_low,
            e.rgba_high
        );
        first = false;
    }

    return out;
}

// Returns the distance from `hero` to the nearest corner of `q`. A corner is homogeneous: divided
// by its w, or taken as it is when w is 0.
float quad_nearest(const renderer::EffectQuad& q, const renderer::Vec3& hero) {
    float nearest = std::numeric_limits<float>::max();

    // A corner is homogeneous: divided by its w, or taken as it is when w is 0.
    for (const auto& c : q.corner) {
        const float w = c[3] != 0.0f ? c[3] : 1.0f;

        nearest = std::min(nearest, distance({c[0] / w, c[1] / w, c[2] / w}, hero));
    }

    return nearest;
}

// Returns a quad's four corners as JSON arrays, each with its st and its colour.
std::string corners_json(const renderer::EffectQuad& q) {
    std::string out;

    // A quad's four corners, each with its st and its colour.
    for (int k = 0; k < 4; ++k) {
        out += std::format(
            "{}[{},{},{},{},{},{},\"{:08x}\"]",
            k ? "," : "",
            number(q.corner[k][0]),
            number(q.corner[k][1]),
            number(q.corner[k][2]),
            number(q.corner[k][3]),
            number(q.st[k][0]),
            number(q.st[k][1]),
            q.rgba[k]
        );
    }

    return out;
}

// Returns the quads near Ratchet as JSON array entries, with their corners, texture coordinates
// and colours.
std::string quads_json(const renderer::FrameInput& input, const renderer::Vec3& hero) {
    std::string out;
    bool first = true;

    // Each quad near Ratchet, with its corners, texture coordinates and colours.
    for (std::size_t i = 0; i < input.effects.size(); ++i) {
        const renderer::EffectQuad& q = input.effects[i];
        const float nearest = quad_nearest(q, hero);

        // A quad with no corner near Ratchet is left out of the snapshot.
        if (nearest >= kNear) {
            continue;
        }

        out += std::format(
            "{}{{\"i\":{},\"look\":\"{}\",\"nearest\":{},\"corners\":[",
            first ? "" : ",",
            i,
            look(q),
            number(nearest)
        );
        out += corners_json(q);
        out += "]}";
        first = false;
    }

    return out;
}

// One frame: its counts, and the strips and quads near Ratchet with their GS state and extent.
std::string snapshot(
    unsigned frame, const renderer::FrameInput& input, const renderer::Vec3& hero
) {
    std::string out = std::format(
        "{{\"frame\":{},\"hero\":{},\"camera\":{},\"strip_count\":{},\"quad_count\":{},\"strips\":"
        "[",
        frame,
        vec(hero),
        vec(input.camera.position),
        input.strips.size(),
        input.effects.size()
    );

    out += strips_json(input, hero);
    out += "],\"quads\":[";
    out += quads_json(input, hero);
    out += "]";
    {
        const std::lock_guard lock(g_mutex);

        // The game's notes are added only once a game has sent some.
        if (!g_note.empty()) {
            out += ",\"game\":" + g_note;
        }

        // The particles are added only once the game has sent some.
        if (!g_particles.empty()) {
            out += ",\"particles\":" + g_particles;
        }
    }
    out += "}";

    return out;
}

}  // namespace

std::string look(const renderer::EffectQuad& quad) {
    const renderer::EffectState& state = quad.state;
    const renderer::Blend& blend = state.blend;

    return std::format(
        "texture {:x} image {} key {:x} blend {} {} {} {} by {} {} test {} {} depth {}",
        quad.texture,
        quad.image,
        quad.key,
        blend.source_k,
        blend.source_m,
        blend.dest_k,
        blend.dest_m,
        static_cast<int>(blend.weight),
        blend.constant,
        static_cast<int>(state.alpha_test.compare),
        state.alpha_test.reference,
        state.depth_write ? 1 : 0
    );
}

void arm(bool on) {
    g_armed = on;
    g_frames = 0;

    // A new recording starts with no snapshots and no notes from the one before.
    if (on) {
        const std::lock_guard lock(g_mutex);

        g_snapshots.clear();
        g_note.clear();
        g_particles.clear();
    }
}

bool armed() {
    return g_armed.load(std::memory_order_relaxed);
}

void note(std::string json) {
    const std::lock_guard lock(g_mutex);

    g_note = std::move(json);
}

void particles(std::string json) {
    const std::lock_guard lock(g_mutex);

    g_particles = std::move(json);
}

void offer(const renderer::FrameInput& input, const std::optional<renderer::Vec3>& hero) {
    // Nothing is taken while no recording runs.
    if (!g_armed.load(std::memory_order_relaxed)) {
        return;
    }

    const unsigned frame = g_frames.fetch_add(1);

    // Only every kEvery-th frame is taken, and only one with Ratchet's position to measure from.
    if (frame % kEvery != 0 || !hero) {
        return;
    }

    std::string taken = snapshot(frame, input, *hero);
    const std::lock_guard lock(g_mutex);

    // Past kKept, the oldest snapshot makes room for the new one.
    if (g_snapshots.size() >= kKept) {
        g_snapshots.erase(g_snapshots.begin());
    }

    g_snapshots.push_back(std::move(taken));
}

std::string latest() {
    const std::lock_guard lock(g_mutex);

    // No snapshot, no document.
    if (g_snapshots.empty()) {
        return {};
    }

    std::string out = "{\"every\":" + std::to_string(kEvery) + ",\"near\":" + number(kNear)
                      + ",\"snapshots\":[\n";

    // One snapshot a line, a comma after each but the last.
    for (std::size_t i = 0; i < g_snapshots.size(); ++i) {
        out += g_snapshots[i];
        out += i + 1 < g_snapshots.size() ? ",\n" : "\n";
    }

    out += "]}\n";

    return out;
}

}  // namespace openrac::frontend::effects_dump
