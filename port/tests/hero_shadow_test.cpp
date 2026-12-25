// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The hero's shadow (polaris/features/scene/hero_shadow.h): the blend between the grounded and the airborne
// direction over time, when the hero counts as airborne, and, with a GL context (any argument),
// what the shadow darkens on a synthetic plane. Expected values come from the test's own
// arithmetic and from comparing frames drawn with and without the shadow.
#include <cmath>
#include <cstring>
#include <numbers>

#include "polaris/enhanced/tests/gpu_probe_fixture.h"
#include "polaris/enhanced/tests/probe_fixture.h"
#include "polaris/enhanced/viewer/scene_lighting.h"
#include "polaris/features/scene/hero_shadow.h"
#include "polaris/features/scene/layer_renderer.h"
#include "polaris/features/scene/level_renderer.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/renderer_gl_context.h"

using namespace openrac;
using namespace openrac::gl;

namespace {

// A finite transition reaches both endpoints and reverses continuously at a known intermediate phase.
void test_shadow_direction_transition() {
    scene::ShadowTransition transition;

    CHECK(scene::hero_shadow_blend(false, 10, transition) == 0);
    CHECK(scene::hero_shadow_blend(true, 10, transition) == 0);
    const float halfway = scene::hero_shadow_blend(true, 10.1, transition);

    // Cubic ease-out reaches 1 - (1 - 0.5)^3 = 0.875 halfway through take-off.
    CHECK(std::abs(halfway - .875f) < 1e-5f);
    const auto middle = scene::hero_shadow_projection({0, 0, 2}, {1, 0, -1}, halfway);

    CHECK(middle.direction[0] > 0 && middle.direction[0] < .7f);
    CHECK(middle.direction[2] < -.7f && middle.direction[2] > -1);
    CHECK(scene::hero_shadow_blend(true, 10.2, transition) == 1);
    CHECK(scene::hero_shadow_blend(false, 10.2, transition) == 1);
    const float landing = scene::hero_shadow_blend(false, 10.3, transition);

    CHECK(std::abs(landing - .125f) < 1e-5f);
    CHECK(scene::hero_shadow_blend(true, 10.3, transition) == landing);
    const float reversed = scene::hero_shadow_blend(true, 10.4, transition);

    CHECK(reversed > landing && reversed < 1);
    CHECK(scene::hero_shadow_blend(true, 10.5, transition) == 1);
    CHECK(scene::hero_shadow_blend(false, 20, transition) == 0);
    CHECK(scene::hero_shadow_blend(true, 5, transition) == 1);
}

// Splitting elapsed time into display frames preserves the direction at the same real time.
void test_shadow_transition_frame_rate_independence() {
    scene::ShadowTransition transition;

    CHECK(scene::hero_shadow_blend(false, 1, transition) == 0);
    CHECK(scene::hero_shadow_blend(true, 1, transition) == 0);
    const float single_frame = scene::hero_shadow_blend(true, 1.09, transition);

    transition = {};
    CHECK(scene::hero_shadow_blend(false, 1, transition) == 0);
    CHECK(scene::hero_shadow_blend(true, 1, transition) == 0);
    float many_frames = 0;

    // Nine 10-ms intervals reach the same 90-ms take-off time.
    for (int n = 1; n <= 9; ++n) {
        many_frames = scene::hero_shadow_blend(true, 1 + n * .01, transition);
    }

    CHECK(std::abs(single_frame - many_frames) < 1e-5f);
}

// Checks the airborne test against synthetic hero memory and the shadow directions and projections.
void test_airborne_and_projection() {
    std::vector<std::uint8_t> ram(0x1000);

    CHECK(!scene::hero_airborne(ram, 0));
    CHECK(!scene::hero_airborne(ram, 0xf00));
    CHECK(scene::hero_airborne(ram, 0x100) == false);
    // A special ground-moby hit must not select the airborne projection.
    ram[0x100 + 0x30a] = 1;
    CHECK(scene::hero_airborne(ram, 0x100) == false);
    ram[0x100 + 0x30a] = 0;
    // A one- or two-update gap in ground contact must not start a take-off transition.
    ram[0x100 + 0x30e] = 1;
    CHECK(scene::hero_airborne(ram, 0x100) == false);
    ram[0x100 + 0x30e] = 2;
    CHECK(scene::hero_airborne(ram, 0x100) == false);
    ram[0x100 + 0x30e] = 3;
    CHECK(scene::hero_airborne(ram, 0x100) == true);
    ram[0x100 + 0x30e] = 22;
    CHECK(scene::hero_airborne(ram, 0x100) == true);
    // Zero vertical velocity at the apex must remain airborne.
    std::fill(ram.begin() + 0x100 + 0xe0, ram.begin() + 0x100 + 0xf0, 0);
    CHECK(scene::hero_airborne(ram, 0x100) == true);
    ram[0x100 + 0x30e] = 0;
    CHECK(scene::hero_airborne(ram, 0x100) == false);  // landing
    CHECK(!scene::hero_airborne(std::span(ram).first(0x40f), 0x100));
    // Going Commando's counter is at +0x34E of its record.
    ram[0x100 + 0x34e] = 3;
    CHECK(scene::hero_airborne(ram, 0x100, 0x34e) == true);
    CHECK(scene::hero_airborne(ram, 0x100) == false);
    ram[0x100 + 0x34e] = 0;
    CHECK(scene::hero_airborne(ram, 0x100, 0x34e) == false);
    const auto ground = scene::hero_shadow_projection({0, 0, 2}, {1, 0, -1}, false);
    const auto air = scene::hero_shadow_projection({0, 0, 2}, {1, 0, -1}, true);

    CHECK(ground.direction[0] > 0.7f && ground.direction[2] < -0.7f);
    CHECK((air.direction == renderer::Vec3{0, 0, -1}));
    const auto projected = renderer::transform_point(ground.matrix, {2, 0, 0});
    const auto caster = renderer::transform_point(ground.matrix, {0, 0, 2});

    CHECK(std::abs(projected[0] - caster[0]) < 1e-5f);
    CHECK(std::abs(projected[1] - caster[1]) < 1e-5f);
    CHECK(caster[2] > projected[2]);
    const auto vertical = renderer::transform_point(air.matrix, {0, 0, 0});

    CHECK(std::abs(vertical[0]) < 1e-5f && std::abs(vertical[1]) < 1e-5f);

    const renderer::Vec3 planet{500, 200, 500};
    const auto side = scene::hero_shadow_projection({532, 200, 500}, {-1, 0, -1}, 1.f, planet);

    CHECK((side.direction == renderer::Vec3{-1, 0, 0}));
    CHECK((side.receiver_up == renderer::Vec3{1, 0, 0}));
    const auto radial = renderer::transform_point(side.matrix, {530, 200, 500});

    CHECK(std::abs(radial[0]) < 1e-5f && std::abs(radial[1]) < 1e-5f);

    const auto underside = scene::hero_shadow_projection({500, 200, 468}, {0, 0, -1}, .5f, planet);

    CHECK((underside.direction == renderer::Vec3{0, 0, 1}));

    const renderer::Vec3 ship{100, 200, 300};
    const auto ship_fill = scene::ship_shadow_projection(ship, 12, {0, 0, 1});
    const auto hull = renderer::transform_point(ship_fill, {112, 200, 300});
    const auto front = renderer::transform_point(ship_fill, {100, 200, 288});
    const auto behind = renderer::transform_point(ship_fill, {100, 200, 312});

    CHECK(std::abs(hull[0]) < 1.f && std::abs(hull[1]) < 1.f);
    CHECK(front[2] < 1.f && behind[2] > -1.f && front[2] > behind[2]);
}

// The plane, the hero and another caster, and the renderer and frame the drawn checks share.
struct ShadowScene {
    scene::LevelData level;              // The plane and the hero's model, kept for re-uploads.
    scene::Instance hero;                // The hero, the one shadow caster.
    scene::Instance other;               // Another moby with the hero's model, never a caster.
    scene::LevelScene scene;             // The uploaded level.
    renderer::Renderer renderer;         // Draws the terrain layer.
    std::string error;                   // The text of the last failure.
    lighting::ProbeVolume probes;        // Even probe light over the whole plane.
    renderer::FrameBuffer frame;         // The 64 by 64 frame drawn into.
    renderer::FrameInput input;          // The camera and the shadow switches.
    std::vector<std::uint8_t> original;  // The frame drawn with no hero shadow.
};

// Returns the red byte of pixel `x` on the frame's middle row (row 32 of 64).
std::uint8_t pixel(int x, const std::vector<std::uint8_t>& rgba) {
    return rgba[static_cast<std::size_t>(32 * 64 + x) * 4];
}

// Returns an sRGB byte as linear light.
float linear(std::uint8_t byte) {
    const float v = byte / 255.f;

    // sRGB's curve: a straight line near black, the 2.4 power above it.
    return v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f);
}

// Builds the level: an 8 by 8 plane at height 0 and the hero's triangle 2 units above it, with the
// hero and another instance of the same model 2 units to the side.
void build_level(ShadowScene& s) {
    scene::LevelData& level = s.level;

    level.light_sets.resize(256);
    level.light_sets[0] = level.light_sets[1] = level.light_sets[2] = 1;
    level.light_sets[4] = 1;
    level.light_sets[6] = -1;
    const renderer::Vec3 points[] = {
        {-4, -4, 0}, {4, -4, 0}, {4, 4, 0}, {-4, 4, 0}, {-.5f, -.5f, 2}, {.5f, -.5f, 2}, {0, .5f, 2}
    };

    // Each corner becomes a white vertex facing up, bound to the model's one joint.
    for (const auto& p : points) {
        scene::Vertex vertex{};

        std::copy(p.begin(), p.end(), vertex.position);
        vertex.normal[2] = 1;

        // White vertex colours leave the lighting alone in the pixels read back.
        for (float& c : vertex.colour) {
            c = 1;
        }

        vertex.light_slot = -1;
        vertex.weights[0] = 1;
        level.vertices.push_back(vertex);
    }

    level.indices = {0, 1, 2, 0, 2, 3, 4, 5, 6};
    level.materials.push_back({});
    scene::Model plane;
    scene::Model hero_model;

    plane.name = "terrain.glb";
    hero_model.name = "moby_7.glb";
    plane.primitives.push_back({0, 6, 0});
    hero_model.primitives.push_back({6, 3, 0});
    hero_model.joints = 1;
    level.models = {plane, hero_model};
    level.instances[static_cast<std::size_t>(scene::Layer::Terrain)].push_back({});
    s.hero.model = s.other.model = 1;
    s.hero.hero_shadow_caster = true;
    s.hero.moby_light[3] = 1;
    s.other.matrix = renderer::translation({-2, 0, 0});
}

// Uploads the level with even probe light and the hero shadow on, and makes the frame.
void upload_scene(ShadowScene& s) {
    lighting::use_scene_lighting(s.scene);
    CHECK(s.scene.upload(s.level, s.renderer.textures(), s.error));
    s.scene.set_instances(scene::Layer::Mobys, {s.hero, s.other});
    lighting::ProbeGrid grid;

    grid.origin = {-8, -8, -8};
    grid.spacing = {16, 16, 16};
    s.probes = lighting::ProbeVolume::allocate(grid);

    // Every probe is valid and lights evenly, so only the shadows change a pixel.
    for (auto& p : s.probes.probes) {
        p.valid = true;
    }

    // Every probe holds the same irradiance, so the plane is lit evenly.
    for (auto& e : s.probes.irradiance) {
        e.fill(0.2f * std::numbers::pi_v<float>);
    }

    CHECK(
        lighting::scene_lighting(s.scene)
            ->set_probe_volume(openrac::test::gpu_probes(s.probes), s.error)
    );
    CHECK(test::shadow_probe_fixture(s.scene, s.error));
    CHECK(s.scene.enable_hero_shadow(true, s.error));
    CHECK(s.renderer.add(
        std::make_unique<scene::LayerRenderer>(s.scene, scene::Layer::Terrain), s.error
    ));
    CHECK(s.renderer.init(s.error));
    CHECK(s.frame.create(64, 64, s.error));
}

// Places the camera 4 units above the plane looking down, orthographic or, with `perspective`,
// a reversed-depth perspective one.
void set_camera(ShadowScene& s, bool perspective) {
    renderer::FrameInput& input = s.input;

    input.camera.position = {0, 0, 4};
    input.camera.view = renderer::look_along(input.camera.position, {0, 0, -1}, {0, 1, 0});

    // A perspective camera needs early lighting; the orthographic one shows the 8-unit plane.
    if (perspective) {
        input.camera.projection =
            renderer::perspective_reversed(std::numbers::pi_v<float> / 2, 1, .1f, 72);
        CHECK(s.scene.needs_early_lighting(input));
    } else {
        input.camera.projection = renderer::identity();
        input.camera.projection[0] = input.camera.projection[5] = .25f;
        input.camera.projection[10] = 2.f / 72;
        input.camera.projection[14] = 1;
    }
}

// Draws the frame and returns its pixels.
std::vector<std::uint8_t> draw(ShadowScene& s) {
    s.renderer.render(s.input, {s.frame.id(), 64, 64});
    return s.frame.read_rgba();
}

// Checks that the grounded shadow follows the sunlight and the airborne one falls straight down,
// both only under the hero.
void check_grounded_and_airborne(ShadowScene& s) {
    s.original = draw(s);
    s.input.hero_pixel_shadow = true;
    const auto grounded = draw(s);
    const auto& original = s.original;

    CHECK(pixel(48, grounded) + 40 < pixel(48, original));  // diagonal sunlight projection
    CHECK(
        std::abs(int(pixel(16, grounded)) - int(pixel(16, original))) < 3
    );  // other caster excluded
    s.input.hero_airborne = true;
    // Begin take-off from the current value before checking its vertical endpoint.
    s.renderer.render(s.input, {s.frame.id(), 64, 64});
    s.input.seconds = .2;
    const auto airborne = draw(s);

    CHECK(pixel(32, airborne) + 10 < pixel(32, original));    // directly under Ratchet
    CHECK(pixel(32, airborne) < pixel(32, original) * 0.7f);  // normal shadow on sunlit ground
    CHECK(std::abs(int(pixel(48, airborne)) - int(pixel(48, original))) < 3);
    CHECK(std::abs(int(pixel(16, airborne)) - int(pixel(16, original))) < 3);
}

// Checks that the body anchors the shadow map whatever order equipment comes in, and that
// attached equipment casts no second shadow along the sun.
void check_rig_anchor(ShadowScene& s) {
    const auto& original = s.original;
    // Equipment may be submitted first but the body's transform must still anchor the map.
    auto attachment = s.hero;

    attachment.matrix = renderer::translation({-2, 0, 0});
    s.hero.hero_shadow_anchor = true;
    s.scene.set_instances(scene::Layer::Mobys, {attachment, s.hero});
    const auto rig_shadow = draw(s);

    CHECK(pixel(16, rig_shadow) + 10 < pixel(16, original));
    CHECK(pixel(32, rig_shadow) + 10 < pixel(32, original));
    // Attached equipment must not leave a second, sun-direction shadow while the rig projects down.
    attachment.matrix = renderer::translation({-3, 0, 0});
    s.scene.set_instances(scene::Layer::Mobys, {attachment, s.hero});
    CHECK(s.scene.enable_sun_shadow(true, s.error));
    s.input.sun_pixel_shadow = true;
    const auto rig_cascades = draw(s);

    CHECK(pixel(8, rig_cascades) + 10 < pixel(8, original));
    CHECK(std::abs(int(pixel(24, rig_cascades)) - int(pixel(24, original))) < 3);
    CHECK(s.scene.enable_sun_shadow(false, s.error));
    s.input.sun_pixel_shadow = false;
}

// The depth pass must use the same skinned pose as the visible hero.
void check_skinned_pose(ShadowScene& s) {
    s.hero.palette = 0;
    s.scene.set_palette({renderer::translation({1, 0, 0})});
    s.scene.set_instances(scene::Layer::Mobys, {s.hero, s.other});
    const auto airborne = draw(s);

    CHECK(pixel(40, airborne) + 10 < pixel(40, s.original));
    CHECK(std::abs(int(pixel(32, airborne)) - int(pixel(32, s.original))) < 3);
}

// A world caster covers the same receiver as Ratchet. His separate map
// grounded projection behaves as a normal shadow, without multiplying existing cascade shade.
void check_grounded_world_overlap(ShadowScene& s) {
    s.hero.palette = -1;
    auto blocker = s.other;

    blocker.matrix = renderer::translation({-4, 0, 4});
    s.scene.set_instances(scene::Layer::Mobys, {s.hero, blocker});
    CHECK(test::shadow_probe_fixture(s.scene, s.error));
    CHECK(s.scene.enable_sun_shadow(true, s.error));
    s.input.sun_pixel_shadow = true;
    s.input.hero_airborne = false;
    s.input.seconds += .2;  // Complete landing before checking ordinary grounded overlap.
    s.input.hero_pixel_shadow = false;
    const auto world_shadow = draw(s);

    s.input.hero_pixel_shadow = true;
    const auto overlap = draw(s);
    const float ratio = linear(pixel(48, overlap)) / linear(pixel(48, world_shadow));

    CHECK(ratio > .97f && ratio < 1.03f);
    CHECK(std::abs(int(pixel(16, overlap)) - int(pixel(16, world_shadow))) < 3);
}

// Move the world blocker over the airborne footprint; its separate map darkens existing shade.
void check_airborne_world_overlap(ShadowScene& s) {
    auto blocker = s.other;

    blocker.matrix = renderer::translation({-4, 0, 2});
    s.scene.set_instances(scene::Layer::Mobys, {s.hero, blocker});
    s.input.hero_airborne = true;
    s.input.hero_pixel_shadow = false;
    s.input.seconds += .2;  // Complete take-off before checking the full overlap multiplier.
    const auto airborne_world = draw(s);

    s.input.hero_pixel_shadow = true;
    const auto airborne_overlap = draw(s);

    const float airborne_ratio =
        linear(pixel(32, airborne_overlap)) / linear(pixel(32, airborne_world));

    CHECK(airborne_ratio > .52f && airborne_ratio < .58f);
    CHECK(s.scene.enable_sun_shadow(false, s.error));
    s.input.sun_pixel_shadow = false;
    s.input.hero_airborne = true;
}

// Transparent caster texels must leave the map clear, not cast a solid
// rectangle. Reuse the scene address so the existing receiver remains valid.
void check_transparent_caster(ShadowScene& s) {
    s.scene.release();
    renderer::Rgba8Image transparent(1, 1);

    transparent.set_texel(0, 0, 0x00ffffffu);
    s.level.images.push_back(transparent);
    s.level.image_paths.push_back("fixture/transparent.png");
    scene::Material alpha;

    alpha.image = 0;
    alpha.cutout = true;
    s.level.materials.push_back(alpha);
    s.level.models[1].primitives[0].material = 1;
    s.hero.palette = -1;
    CHECK(s.scene.upload(s.level, s.renderer.textures(), s.error));
    s.scene.set_instances(scene::Layer::Mobys, {s.hero, s.other});
    CHECK(
        lighting::scene_lighting(s.scene)
            ->set_probe_volume(openrac::test::gpu_probes(s.probes), s.error)
    );
    CHECK(test::shadow_probe_fixture(s.scene, s.error));
    CHECK(s.scene.enable_hero_shadow(true, s.error));
    const auto transparent_shadow = draw(s);

    CHECK(std::abs(int(pixel(32, transparent_shadow)) - int(pixel(32, s.original))) < 3);
}

// Draws a lit plane with the hero above it and checks where its shadow darkens, with an
// orthographic camera or, when `perspective` is set, a reversed-depth perspective one.
void test_drawn_shadows(bool perspective = false) {
    ShadowScene s;

    build_level(s);
    upload_scene(s);
    set_camera(s, perspective);
    check_grounded_and_airborne(s);
    check_rig_anchor(s);
    check_skinned_pose(s);
    check_grounded_world_overlap(s);
    check_airborne_world_overlap(s);
    check_transparent_caster(s);
    CHECK(glGetError() == GL_NO_ERROR);
    s.renderer.clear_renderers();
    s.scene.release();
    s.frame.release();
}

}  // namespace

int main(int argc, char**) {
    test_shadow_direction_transition();
    test_shadow_transition_frame_rate_independence();
    test_airborne_and_projection();

    // The drawn checks need a GL context, so they run only when given an argument (`--gpu`).
    if (argc > 1) {
        test::GlContext context;
        std::string why;

        // A machine with no GL skips the drawn checks rather than failing them.
        if (!context.open(why)) {
            std::printf("SKIP: %s\n", why.c_str());
            return test::kSkip;
        }

        test_drawn_shadows();
        test_drawn_shadows(true);
    }

    return test::result();
}
