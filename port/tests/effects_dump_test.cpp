// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The effects recording (game/common/frontend/effects_dump.h): which frames it takes, what one
// snapshot holds of the strips and quads near the hero, and how many snapshots it keeps.
//
// These pin today's behaviour before the frontend refactor (CODING_CONVENTIONS.md, 24.2): the
// expected text is the snapshot's form as effects_dump.cpp writes it now, with the numbers worked
// out from the made-up frame below (distances of 0 and 3, bounds from the vertices).

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "check.h"
#include "game/common/frontend/effects_dump.h"
#include "polaris/core/renderer.h"

namespace {

namespace effects_dump = openrac::frontend::effects_dump;
using openrac::renderer::EffectQuad;
using openrac::renderer::EffectStrip;
using openrac::renderer::EffectVertex;
using openrac::renderer::FrameInput;
using openrac::renderer::Vec3;

// Frames between two snapshots, and the snapshots kept.
constexpr int kEvery = 20;
constexpr int kKept = 400;

// The made-up frame's parts, kept alive while a FrameInput views them.
struct Frame {
    std::vector<EffectVertex> vertices;  // The strips' vertices.
    std::vector<EffectStrip> strips;     // Near, far, and one that runs past the vertices.
    std::vector<EffectQuad> quads;       // One near and one far.
    FrameInput input;                    // Views the three above.
};

// Returns the made-up frame's strips: one near, one far, and one that runs past the vertices.
std::vector<EffectStrip> made_up_strips() {
    // A strip through the origin, with fog and an image.
    EffectStrip near{};

    near.first = 0;
    near.count = 2;
    near.surface = 7;
    near.image = 3;
    near.fogged = true;
    near.fog = {1.0f, 0.5f, 0.0f, 255.0f};
    near.fog_colour = 0x123456;

    // A strip 10 units away, and one whose count runs past the last vertex.
    EffectStrip far{};

    far.first = 2;
    far.count = 1;

    EffectStrip past{};

    past.first = 1;
    past.count = 10;

    return {near, far, past};
}

// Returns the made-up frame's quads: one near with homogeneous corners, and one far.
std::vector<EffectQuad> made_up_quads() {
    // A quad whose corners are homogeneous (w 2), with one corner of w 0 at the origin.
    EffectQuad quad{};

    // Three corners at (1, 2, 2) once divided by w.
    for (int k = 0; k < 3; ++k) {
        quad.corner[k][0] = 2.0f;
        quad.corner[k][1] = 4.0f;
        quad.corner[k][2] = 4.0f;
        quad.corner[k][3] = 2.0f;
        quad.st[k][0] = 0.25f;
        quad.st[k][1] = 0.5f;
        quad.rgba[k] = 0x01020304u;
    }

    quad.texture = 0x1a;
    quad.image = 2;
    quad.state.alpha_test = {openrac::renderer::Compare::GreaterEqual, 0x60, {}};

    // A quad 100 units away.
    EffectQuad distant{};

    // Every corner at (100, 0, 0).
    for (auto& corner : distant.corner) {
        corner[0] = 100.0f;
        corner[3] = 1.0f;
    }

    return {quad, distant};
}

// Builds the made-up frame, the hero at the origin.
Frame made_up_frame() {
    Frame f;

    f.vertices = {
        {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0x80FF0000u},
        {1.0f, 2.0f, 2.0f, 0.0f, 0.0f, 0x40000000u},
        {10.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0x10203040u},
    };

    f.strips = made_up_strips();
    f.quads = made_up_quads();
    f.input.camera.position = {1.0f, 2.0f, 3.0f};
    f.input.strip_vertices = f.vertices;
    f.input.strips = f.strips;
    f.input.effects = f.quads;

    return f;
}

// The snapshot of the made-up frame taken at `frame`, with the notes the test sends.
std::string expected_snapshot(int frame) {
    return "{\"frame\":" + std::to_string(frame)
           + ",\"hero\":[0,0,0],\"camera\":[1,2,3],\"strip_count\":3,\"quad_count\":2,\"strips\":["
             "{\"i\":0,\"surface\":7,\"count\":2,\"image\":3,\"before_mobys\":0,\"depth_write\":0,"
             "\"fog\":[1,0.5,0,255],\"fog_colour\":\"123456\",\"uv_motion\":0,"
             "\"min\":[0,0,0],\"max\":[1,2,2],\"nearest\":0,\"rgba\":[\"40000000\",\"80ff0000\"]},"
             "{\"i\":2,\"surface\":0,\"count\":10,\"image\":0,\"before_mobys\":0,\"depth_write\":0,"
             "\"fog\":null,\"fog_colour\":\"000000\",\"uv_motion\":0,"
             "\"min\":[1,0,0],\"max\":[10,2,2],\"nearest\":3,\"rgba\":[\"10203040\",\"40000000\"]}"
             "],\"quads\":[{\"i\":0,\"look\":\"texture 1a image 2 key 0 "
             "blend 1 0 -1 1 by 0 0 test 5 96 depth 0\","
             "\"nearest\":0,\"corners\":[[2,4,4,2,0.25,0.5,\"01020304\"],"
             "[2,4,4,2,0.25,0.5,\"01020304\"],[2,4,4,2,0.25,0.5,\"01020304\"],"
             "[0,0,0,0,0,0,\"00000000\"]]}],\"game\":{\"a\":1},\"particles\":[1]}";
}

// Nothing is taken while no recording runs.
void test_nothing_is_taken_unarmed() {
    const Frame f = made_up_frame();

    effects_dump::arm(false);
    effects_dump::offer(f.input, Vec3{});
    CHECK(!effects_dump::armed());
    CHECK(effects_dump::latest().empty());
}

// The first frame and every 20th are taken; a frame without the hero still counts.
void test_every_twentieth_frame_with_the_hero_is_taken() {
    const Frame f = made_up_frame();

    effects_dump::arm(true);
    effects_dump::note("{\"a\":1}");
    effects_dump::particles("[1]");
    // Frame 0 has no hero, so it is not taken; frames 1 to 19 fall between snapshots.
    effects_dump::offer(f.input, std::nullopt);

    // Frames 1 to 20: only frame 20 is taken.
    for (int n = 1; n <= kEvery; ++n) {
        effects_dump::offer(f.input, Vec3{});
    }

    CHECK(effects_dump::armed());
    CHECK(
        effects_dump::latest()
        == "{\"every\":20,\"near\":6,\"snapshots\":[\n" + expected_snapshot(kEvery) + "\n]}\n"
    );
}

// Arming again forgets the snapshots and notes; past 400 the oldest snapshot goes.
void test_the_oldest_snapshot_makes_room() {
    const Frame f = made_up_frame();

    effects_dump::arm(true);

    // 401 snapshots: frames 0, 20, ..., 8000.
    for (int n = 0; n <= kKept * kEvery; ++n) {
        effects_dump::offer(f.input, Vec3{});
    }

    const std::string text = effects_dump::latest();
    const std::string head = "{\"every\":20,\"near\":6,\"snapshots\":[\n{\"frame\":20,";

    CHECK(text.compare(0, head.size(), head) == 0);
    CHECK(text.find("{\"frame\":8000,") != std::string::npos);
    CHECK(text.find("\"game\"") == std::string::npos);
}

}  // namespace

int main() {
    test_nothing_is_taken_unarmed();
    test_every_twentieth_frame_with_the_hero_is_taken();
    test_the_oldest_snapshot_makes_room();
    return openrac::test::result();
}
