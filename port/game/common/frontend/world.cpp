// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the game draws of its world, gathered for the next frame, a slice of frontend/state.h: the
// level's geometry and the renderers that draw it (use_level), the world effect quads
// (effect_quad), the sky's shells (sky_shell), the mobys' scripted colours (moby_colour) and the 2D
// layer's quads drawn natively (ui_quad). frontend.cpp's frame() turns what is gathered here into
// the frame. The light bank's address is the game's C table's (openrac_front_end,
// light_bank_address); what else the frame reads of the game's memory, the game's profile names
// (game/common/profile.h). The particles are in particles.cpp.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <future>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "assets/disc/disc.h"
#include "assets/disc/scene.h"
#include "assets/disc/wad.h"
#include "assets/geometry/moby_animation.h"
#include "assets/sound/adpcm.h"
#include "assets/sound/vag.h"
#include "audio/ui_sounds.h"
#include "common/breadcrumbs.h"
#include "common/c_boundary.h"
#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "debug_overlay.h"
#include "frontend.h"
#include "game/common/frontend/effect_material.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/state.h"
#include "game/common/mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "options_menu.h"
#include "platform/pump.h"
#include "polaris/assets/textures/interface_run.h"
#include "polaris/assets/textures/original_texture_cache.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/renderer.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/enhanced/renderer/atmosphere.h"
#include "polaris/enhanced/renderer/gtao.h"
#include "polaris/enhanced/renderer/texture_upscale.h"
#include "polaris/enhanced/renderer/water.h"
#include "polaris/enhanced/viewer/scene_lighting.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/effects/effects.h"
#include "polaris/features/effects/shadows.h"
#include "polaris/features/scene/camera_walls.h"
#include "polaris/features/scene/layer_renderer.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/vendor_preview.h"
#include "polaris/features/scene/visual_model.h"
#include "settings.h"

namespace openrac::frontend {

namespace {

#include "special_acquisition.inc"

// Gives the Portable Infobot preview `model` the screen's motion from the disc's Eudora scene, and
// the Infobot sound its audio. False when the disc, the scene or the actor cannot be read.
// NOLINTNEXTLINE(readability-function-size): rac1's scene, class and region branch, owned by P3-02
bool infobot_screen_motion(scene::Model& model) {
    // A disc or scene the readers cannot parse throws; the model then stays still.
    try {
        namespace disc = assets::disc;
        namespace anim = assets::rac1;

        // The motion comes from the player's disc and poses the model's own bones.
        if (!openrac_game_disc_files || model.bones.empty()) {
            return false;
        }

        const auto image = disc::Disc::open(openrac_game_disc_files, disc::rac1_layout());

        // Level 3 (Eudora), scene 10: the Infobot's message (assumed); its speech is the sound.
        if (const auto bytes = image.scene_speech(3, 10, 0)) {
            const auto vag = assets::parse_vag(assets::ByteView(*bytes));
            const auto pcm = assets::decode_adpcm(vag.body);

            audio::ui_sounds::set_infobot_audio(pcm, vag.header.sample_rate);
            log::info(
                "Portable Infobot: Eudora mechanical audio, {:.2f} seconds",
                double(pcm.size()) / vag.header.sample_rate
            );
        }

        const bool pal = g->render.game.ends_with("-pal");
        const auto bytes = image.scene_region(3, 10, pal);

        // A disc without the scene leaves the model still.
        if (!bytes) {
            return false;
        }

        const auto level =
            std::find_if(image.levels().begin(), image.levels().end(), [](const auto& entry) {
                return entry.header.id == 3;
            });

        // The scene needs its level's header to be read.
        if (level == image.levels().end()) {
            return false;
        }

        // Scene 10 again, in the disc's region.
        const auto scene = disc::Scene::load(
            level->header,
            assets::ByteView(*bytes),
            10,
            pal ? disc::SceneRegion::Pal : disc::SceneRegion::Ntsc
        );
        const auto& chunk = scene.chunks.front();

        // Class 750 is the Infobot's screen in the scene (assumed).
        const auto actor =
            std::find_if(chunk.actors.begin(), chunk.actors.end(), [](const auto& entry) {
                return entry.klass == 750;
            });

        // A scene without that actor has no motion for it.
        if (actor == chunk.actors.end()) {
            return false;
        }

        auto data = chunk.sequence(*actor);
        std::vector<std::uint8_t> sequence(data.data(), data.data() + data.size());

        sequence[0x12] = 0;  // scene streams have no class sound-trigger table
        anim::MobyAnimClass rig;

        rig.joint_count = model.bones.size();

        // The model's bones as the game's joints: game units are 1/1024 of the model's (assumed).
        for (const auto& bone : model.bones) {
            const auto inverse = renderer::inverse_affine(bone.bind).value_or(renderer::identity());
            anim::JointMatrix bind{};

            // Each of the 4 by 4 elements; only the translation (column 3) is scaled.
            for (int col = 0; col < 4; ++col) {
                // Each row of the column.
                for (int row = 0; row < 4; ++row) {
                    bind[col][row] =
                        inverse[col * 4 + row] * (col == 3 && row < 3 ? 1024.0f : 1.0f);
                }
            }

            rig.skeleton.push_back(bind);
            // A root bone's parent is the identity.
            const auto parent = bone.parent >= 0
                                    ? renderer::inverse_affine(model.bones[bone.parent].bind)
                                          .value_or(renderer::identity())
                                    : renderer::identity();
            const auto local = renderer::multiply(parent, bone.bind);

            rig.rest.push_back({local[12] * 1024, local[13] * 1024, local[14] * 1024});
            // A child names its parent's joint matrix: 0x40 bytes each from 0x70000000 (assumed).
            rig.parent_word.push_back(
                bone.parent >= 0 ? 0x70000000u + 0x40u * unsigned(bone.parent) : 0
            );
        }

        rig.sequences.emplace_back(anim::parse_sequence(assets::ByteView(sequence), 0));
        model.preview_poses.clear();
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): emplaced from a MobySequence above, so it holds one
        const auto frames = rig.sequences[0]->frames.size();

        // One preview pose for each frame of the sequence.
        for (std::size_t frame = 0; frame < frames; ++frame) {
            anim::AnimState state;

            state.frame_a = state.frame_b = std::uint8_t(frame);
            const auto source = anim::evaluate(rig, state);
            std::vector<renderer::Mat4> pose;

            // Each joint back in the model's units.
            for (const auto& joint : source) {
                auto matrix = renderer::identity();

                // Each of the 4 by 4 elements; only the translation is scaled back.
                for (int col = 0; col < 4; ++col) {
                    // Each row of the column.
                    for (int row = 0; row < 4; ++row) {
                        matrix[col * 4 + row] =
                            joint[col][row] / (col == 3 && row < 3 ? 1024.0f : 1.0f);
                    }
                }

                pose.push_back(matrix);
            }

            model.preview_poses.push_back(std::move(pose));
        }

        log::info("Portable Infobot screen motion: {} poses", model.preview_poses.size());
        return !model.preview_poses.empty();
    } catch (const std::exception& error) {
        log::warn("Portable Infobot screen motion: {}", error.what());
        return false;
    }
}

// Whether level `level` of `game` has the water the enhanced water draws.
bool supports_enhanced_water(std::string_view game, int level) {
    // Novalis, Pokitaru's ocean and Fleet's pools: every rac1 disc tags them (rac1 host C).
    return game.starts_with("rac1-") && (level == 1 || level == 11 || level == 17);
}

// The extracted level the title world is written as (extractor/level.py load_title).
constexpr int kTitleWorld = 99;

// The flight between planets' sky, written as a level of its own (extractor/level.py load_flight).
constexpr int kFlightWorld = 98;

// A level's files read on another thread before the level comes (preload_level), for use_level
// to take instead of reading them itself.
struct Preload {
    // What the read gave: the level's data, or why it failed.
    struct Read {
        bool ok = false;         // True when the files were read.
        scene::LevelData level;  // The level's data.
        std::string error;       // Why the read failed.
    };

    int level = -1;           // The level being read; -1 for none.
    unsigned generation = 0;  // The mods' generation the read was made for.
    std::future<Read> read;   // The read, on its own thread.
};

// The level being read ahead. Only the game thread touches it; the read's thread has its own copy.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): preload_level and use_level carry no state pointer (11.4)
Preload g_preload;

// Where a level's files are read from: its folder, a mod's edited placements, the mods' assets.
struct LevelSources {
    std::filesystem::path dir;                     // The level's extracted folder.
    std::filesystem::path edited;                  // A mod's edited placements; empty for none.
    std::vector<std::filesystem::path> mod_roots;  // The loaded mods' folders for the level.
    std::filesystem::path original_texture_cache;
    void (*prepare_geometry)(scene::LevelData&) = nullptr;  // The profile's geometry step, or none.
};

// Returns where level `wanted`'s files are read from.
LevelSources level_sources(int wanted) {
    LevelSources sources;

    sources.dir = g->levels / std::format("level_{:02d}", wanted);
#if defined(__ANDROID__)
    if (renderer::enhanced_rendering_available() && !lighting::probe_root().empty()) {
        sources.original_texture_cache = lighting::probe_root() / sources.dir.filename()
                                         / renderer::original_texture_cache::kDirectory;
    }
#endif

    // The profile prepares the geometry only for the enhanced renderer.
    if (renderer::enhanced_rendering_available()) {
        sources.prepare_geometry = g->render.profile->level_geometry_preparer();
    }

    // A custom online map's scenery, else an edited level's (--mods): the editor's pack writes it
    // beside its gameplay file.
    const char* edits =
        openrac_game_scene_dir != nullptr ? openrac_game_scene_dir : openrac_game_mods_dir;

    if (edits != nullptr) {
        sources.edited =
            std::filesystem::path(edits) / std::format("level_{:02d}", wanted) / "placements.json";
    }

    // The loaded mods' assets for this level (MODS.md, section 3), searched before its own files.
    for (const std::filesystem::path& root : mods::asset_roots()) {
        sources.mod_roots.push_back(root / std::format("level_{:02d}", wanted));
    }

    return sources;
}

// Reads level `wanted` into g->render.level: the files read ahead for it (preload_level), waited for if
// they are still being read, or else read now.
bool read_level(int wanted, const LevelSources& sources, std::string& error) {
    // Only a successful menu read reaches the upload, with the old picture already dark.
    if (g->backdrop.drawing && g->backdrop.next && g->backdrop.next->level == wanted) {
        g->render.level = std::move(*g->backdrop.next);
        g->backdrop.next.reset();
        return true;
    }

    // A read ahead for this level, with the same mods, is taken instead of reading again.
    if (g_preload.read.valid() && g_preload.level == wanted
        && g_preload.generation == openrac_game_mods_generation) {
        crash::level_breadcrumb("level data wait", wanted);

        // The window keeps answering while the read finishes: events are pumped every 50 ms.
        while (g_preload.read.wait_for(std::chrono::milliseconds(50))
               == std::future_status::timeout) {
            platform::pump_events();
        }

        Preload::Read read = g_preload.read.get();

        g_preload.level = -1;

        // A read of another folder (the sources changed since) is dropped and read again.
        if (read.level.dir == sources.dir) {
            g->render.level = std::move(read.level);
            error = std::move(read.error);
            crash::level_breadcrumb(read.ok ? "level data ready" : "level data failed", wanted);
            return read.ok;
        }
    }

    crash::level_breadcrumb("level data read", wanted);
    const bool read = scene::load_level(
        sources.dir,
        g->render.level,
        error,
        {sources.edited,
         sources.mod_roots,
         sources.prepare_geometry,
         false,
         true,
         sources.original_texture_cache}
    );
    crash::level_breadcrumb(read ? "level data ready" : "level data failed", wanted);

    return read;
}

// Marks renderer initialisation without changing the existing caller's fallback handling.
void init_level_renderer(int level, std::string& error) {
    crash::level_breadcrumb("level renderer init", level);
    const bool ready = g->render.renderer->init(error);

    crash::level_breadcrumb(ready ? "level renderer ready" : "level renderer init failed", level);
}

// Adds the sky's renderers in the game's order: the shells it draws before the sky's sprites, the
// sprites, then the other shells. A sprite renderer that cannot be made leaves the sprites out.
void add_sky_renderers(std::string& error) {
    renderer::Renderer& passes = *g->render.renderer;

    passes.add(
        std::make_unique<scene::LayerRenderer>(
            g->render.scene, scene::Layer::Sky, scene::SkyShells::UnderSprites
        ),
        error
    );

    // The sprites take the effects' fog as the world's effects do.
    if (passes.add(
            std::make_unique<renderer::EffectRenderer>(
                "sky sprites",
                renderer::EffectPart::Sky,
                renderer::Bucket::Sky,
                enhanced::atmosphere_material(g->render.scene)
            ),
            error
        )
        == nullptr) {
        log::error("sky sprite renderer: {}", error);
    }

    passes.add(
        std::make_unique<scene::LayerRenderer>(
            g->render.scene, scene::Layer::Sky, scene::SkyShells::OverSprites
        ),
        error
    );
}

}  // namespace

// Sets up the modern shadow passes for the level, with or without its probe lighting.
void configure_level_shadows(SceneRenderState& owner, int level) {
    std::string error;

    // A stats switch, read once: the hero's own shadow map without the sun's.
    static const bool& hero_pixel_shadow = stats::probe(
        "OPENRAC_HERO_SHADOW",
        "Ratchet-only shadow map: sun direction grounded, downward platforming cue airborne"
    );
    const bool sun_shadow = enhanced_graphics_available() && openrac_game_has_level(level)
                            && env::flag(env::Var::SunShadows);

    // A device that cannot make the cascades draws the level without them.
    if (!owner.scene.enable_sun_shadow(sun_shadow, error)) {
        log::warn("Cascaded sun shadows unavailable: {}", error);
    }

    // The hero's map comes with the sun's, or alone through the switch; without it, none.
    if (!owner.scene.enable_hero_shadow(
            enhanced_graphics_available()
                && (hero_pixel_shadow || owner.scene.sun_shadow_enabled()),
            error
        )) {
        log::warn("Ratchet shadow map unavailable: {}", error);
    }
}

std::future<BackdropRead> start_backdrop_read(int number) {
    const auto sources = level_sources(number);

    scene::LevelLoadOptions options{
        sources.edited,
        sources.mod_roots,
        sources.prepare_geometry,
        false,
        true,
        sources.original_texture_cache
    };
    return std::async(
        std::launch::async,
        read_backdrop,
        sources.dir,
        std::move(options),
        g->render.profile->backdrop_geometry_preparer()
    );
}

// Starts reading level `number`'s files on another thread, for when the game goes there (the
// flight between planets, whose few seconds would otherwise be followed by the whole read, the
// game stopped and its sound running ahead). Nothing for a level drawn or read ahead already.
void preload_level(int number) {
    // No program, no level, the level up now, or a game with no extracted levels.
    if (!g || number < 0 || number == g->loaded || !g->render.profile->has_levels()) {
        return;
    }

    // The same level with the same mods is read ahead already.
    if (g_preload.level == number && g_preload.generation == openrac_game_mods_generation) {
        return;
    }

    // A read of another level still under way is waited for here (its future ends with it).
    crash::level_breadcrumb("level preload requested", number);
    g_preload.level = number;
    g_preload.generation = openrac_game_mods_generation;
    log::info("reading level {} ahead", number);
    // The read's own thread: it gets a copy of the sources and returns the data to read_level.
    g_preload.read = std::async(std::launch::async, [sources = level_sources(number)] {
        Preload::Read read;
        read.ok = scene::load_level(
            sources.dir,
            read.level,
            read.error,
            {sources.edited,
             sources.mod_roots,
             sources.prepare_geometry,
             false,
             true,
             sources.original_texture_cache}
        );
        return read;
    });
    crash::level_breadcrumb("level preload queued", number);
}

std::shared_ptr<const scene::CameraWalls> camera_walls(int level) {
    // The walls of one level: being read, or read.
    struct Walls {
        int level = -1;                                                  // The level asked for.
        std::future<std::shared_ptr<const scene::CameraWalls>> reading;  // The read under way.
        std::shared_ptr<const scene::CameraWalls> ready;                 // The walls once read.
    };

    // The last level's walls; only the game thread asks.
    static Walls walls;

    // No program or no level: no walls.
    if (!g || level < 0) {
        return nullptr;
    }

    // A new level drops the old walls and starts reading its own.
    if (level != walls.level) {
        walls.level = level;
        walls.ready.reset();
        const auto path = g->levels / std::format("level_{:02d}", level) / "collision.glb";

        // A read still under way for another level is waited for here (its future ends with it).
        walls.reading = std::async(std::launch::async, [path, level] {
            std::string error;
            auto read = scene::load_camera_walls(path, error);

            // A level without a collision export glides back without walls.
            if (!read) {
                log::info("freecam: level {} has no walls for the glide back: {}", level, error);
            }
            return read;
        });
    }

    // A finished read is taken; one still under way leaves the walls null for now.
    if (walls.reading.valid()
        && walls.reading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        walls.ready = walls.reading.get();
    }

    return walls.ready;
}

// The directional light bank, in the executable's terms (relocated to the loaded program's copy).
gaddr light_bank_address() {
    // A game with no front end table has no light bank.
    return openrac_game_front_end != nullptr ? openrac_game_front_end->light_bank : 0;
}

// The light bank in the loaded program: the profile's, for a game whose programs each carry their
// own (GameProfile::light_bank), else the front end's relocated as data; 0 for none.
gaddr light_bank_in_ram() {
    // A program that carries its own light bank names it in the profile.
    if (const gaddr own = g->render.profile->light_bank(); own != 0) {
        return own;
    }

    // No bank in the executable: none to relocate.
    return light_bank_address() != 0 ? openrac_relocate_data(light_bank_address()) : 0;
}

// The game's occlusion mask (0x80 bytes), in the executable's terms; 0 when the game has none.
gaddr occlusion_address() {
    // A game with no front end table has no occlusion mask.
    return openrac_game_front_end != nullptr ? openrac_game_front_end->occlusion : 0;
}

// The occlusion mask in the loaded program: the profile's, for a game whose programs each keep their
// own (GameProfile::occlusion_mask), else from the executable's address, or, for a game whose level
// programs carry the engine (GameProfile::scenery_matrices_level), from that level's.
gaddr occlusion_in_ram() {
    // A program that keeps its own mask names it in the profile.
    if (const gaddr own = g->render.profile->occlusion_mask(); own != 0) {
        return own;
    }

    const int level = g->render.profile->scenery_matrices_level();

    // A level program that carries the engine holds the mask; else the executable does.
    return level >= 0 ? openrac_relocate_level_data(level, occlusion_address())
                      : openrac_relocate_data(occlusion_address());
}

// Installs an imported model after applying its mod-owned options to its private scene copy.
void install_visual_model(scene::LevelData& level, int id, std::uint32_t model) {
    if (const auto definition = mods::visual_definition(id)) {
        if (!scene::visual_model::apply(level, model, definition->style, definition->pixels)) {
            log::warn("cannot apply visual definition {}", id);
        }
    }

    level.moby_classes[id] = {model, false};
}

// Uploads a level's geometry; while the boot program runs (the title and the main menu), the title
// world's, or level 0's when the title world was not extracted.
// NOLINTNEXTLINE(readability-function-size): its steps hold rac1's game-id branches, owned by P3-02
void use_level(int number) {
    // The mods' generations the loaded level was read with; only the game thread loads levels.
    static unsigned loaded_generation;
    static unsigned loaded_visuals;
    static bool loaded_backdrop;  // A match on this same map needs its own geometry.
    int wanted = number;

    // Numbers -2 and below are the flight's skies, written as levels 98 and down; -1 the title.
    if (number <= -2
        && std::filesystem::exists(
            g->levels / std::format("level_{:02d}", kFlightWorld + 2 + number)
        )) {
        wanted = kFlightWorld + 2 + number;
    } else if (number < 0) {
        // The title world, or level 0 when it was not extracted.
        wanted = std::filesystem::exists(g->levels / std::format("level_{:02d}", kTitleWorld))
                     ? kTitleWorld
                     : 0;
    }

    // A prop of a mesh the level was read without (interface 1.12) does not read the level again:
    // load_prop_meshes adds the mesh to the scene that is up. A render-only replacement class the
    // level was read without does.
    if (wanted == g->loaded && loaded_backdrop == g->backdrop.drawing
        && loaded_generation == openrac_game_mods_generation
        && loaded_visuals == mods::visual_classes_generation()) {
        return;
    }

    crash::level_breadcrumb("level load started", wanted);

    // A new level starts with the player's normal preferences and its own lighting defaults.
    if (wanted != g->loaded) {
        debug_overlay::reset_enhanced_level_session();
    }

    loaded_backdrop = g->backdrop.drawing;
    loaded_generation = openrac_game_mods_generation;
    loaded_visuals = mods::visual_classes_generation();
    g->loaded = wanted;
    g->prop_scene_ready = false;
    // One renderer for the whole run: a new level replaces the subsystem renderers, but its texture
    // pool is the GS memory, which keeps what the game uploaded (a card's text uploaded through the
    // display list, the fonts) across the change.
    const bool fresh = !g->render.renderer;

    g->hud = nullptr;
    // On the graphics thread: the first level makes the renderer, a later one empties it.
    run_graphics([&] {
        // The first level makes the renderer and gives it the images uploaded so far.
        if (fresh) {
            g->render.renderer = std::make_unique<renderer::Renderer>();
            g->render.renderer->set_ambient_occlusion(std::make_unique<renderer::Gtao>());

            // The GS memory as the game filled it before the first level.
            for (const renderer::ImageUpload& image : g->images) {
                g->render.renderer->textures().upload(image);
            }
        } else {
            g->render.renderer->clear_renderers();
            g->render.renderer->textures().clear_upscaled_texture_colours();
        }
        crash::level_breadcrumb("level scene reset", wanted);
        g->render.scene.release_textures(g->render.renderer->textures());
        g->render.scene.release();
        g->render.scene = scene::LevelScene();
        lighting::use_scene_lighting(g->render.scene);
    });
    g->render.level = scene::LevelData();
    g->prop_models.clear();
    g->prop_rigs.clear();
    g->moby_skins = {};
    audio::ui_sounds::play_pickup_audio(-1);
    g->special_pickup_clips.clear();
    g->infobot_pickup_model = -1;
    g->infobot_pickup_poses.clear();
    g->prop_failed.clear();
    g->picker.clear();
    std::string error;
    const LevelSources sources = level_sources(wanted);
    const auto& dir = sources.dir;

    debug_overlay::dismiss("level");
    // A game whose levels are extracted for the port says so in its profile. The others (Deadlocked
    // at its menus), and the title of a game whose boot program draws no world (Up Your Arsenal's,
    // has_title_world), have no scenery to read: their whole picture is the 2D path, both its parts,
    // and nothing is missing to tell the player about.
    const bool has_levels = g->render.profile->has_levels()
                            && (number != -1 || g->render.profile->has_title_world())
                            && !g->render.profile->level_is_menus(number);
    const bool read = read_level(wanted, sources, error);

    // No scenery expected and none found: the 2D path and what the game hands over in commands, with
    // nothing to report.
    if (!has_levels && !read) {
        crash::level_breadcrumb("level scenery unavailable", wanted);
        log::info(
            "level {}: no scenery for this game yet ({}); the 2D path is drawn alone", wanted, error
        );
        run_graphics([&] {
            auto hud = std::make_unique<renderer::DirectRenderer>("hud", renderer::Bucket::Hud);
            g->render.renderer->add(std::make_unique<renderer::DirectBackground>(*hud), error);

            // A world handed over in commands is strips, which the effects draw.
            if (g->render.profile->world_in_commands()
                && g->render.renderer->add(
                       std::make_unique<renderer::EffectRenderer>(
                           "world strips", renderer::EffectPart::All, renderer::Bucket::Particles
                       ),
                       error
                   ) == nullptr) {
                log::error("the world's strips are not drawn: {}", error);
            }

            g->render.renderer->add(std::move(hud), error);

            // A new renderer is set up once its renderers are in.
            if (fresh) {
                init_level_renderer(wanted, error);
            }
        });
        return;
    }

    // Scenery expected but not readable: the HUD over a black world, and a message to the player.
    if (has_levels && !read) {
        crash::level_breadcrumb("level load failed", wanted);
        log::warn("level {}: {} (extract it with extractor/extract.py port)", wanted, error);
        // Said in the picture: the game goes on, its HUD over a black world, and a player takes
        // that for the game being broken.
        debug_overlay::notify({
            .id = "level",
            .title = "This level's scenery could not be read, so the world is black",
            .text = std::format(
                "{}\nClose the game and run \"Check the levels\" in the launcher (the log says "
                "which file).",
                error
            ),
            .tone = debug_overlay::Tone::Error,
            .seconds = 0.0,
        });
        run_graphics([&] {
            g->render.renderer->add(
                std::make_unique<renderer::DirectRenderer>("hud", renderer::Bucket::Hud), error
            );

            // A new renderer is set up once its renderers are in.
            if (fresh) {
                init_level_renderer(wanted, error);
            }
        });
        return;
    }

    // The meshes the props of this level load were made of by now, read as an assets classes.json's
    // are (MODS.md, section 6): a mesh that cannot be read leaves its props undrawn, and the level
    // as it is. The count is taken first: a mesh asked for from now on is added by
    // load_prop_meshes. Models read here come before the scene's own copies and need no alignment.
    g->prop_generation = mods::prop_meshes_generation();

    // Each prop mesh asked for so far.
    for (const std::filesystem::path& mesh : mods::prop_meshes()) {
        std::string why;

        // A mesh that reads is kept; one that does not is listed and its props stay undrawn.
        if (const auto model = scene::load_model(mesh, g->render.level, why)) {
            g->prop_models.emplace_back(mesh, *model);

            // A mesh with a rig can be posed.
            if (auto rig = scene::load_prop_rig(mesh, why)) {
                g->prop_rigs.emplace_back(mesh, std::move(*rig));
            }
        } else {
            g->prop_failed.push_back(mesh);
            log::warn("mods: prop mesh {}: {}", mesh.string(), why);
        }
    }

    // The edited level's skins (OpenRAC Editor's openrac/tools/skins.py), beside its placements: a broken file leaves
    // every moby drawn as its class.
    if (!sources.edited.empty()) {
        const std::filesystem::path skins = sources.edited.parent_path() / "skins.json";
        std::error_code missing;

        // An edited level without skins draws every moby as its class.
        if (std::filesystem::is_regular_file(skins, missing)) {
            std::string why;
            std::vector<std::string> warnings;

            // A file that cannot be read is dropped whole.
            if (!scene::load_moby_skins(skins, g->render.level, g->moby_skins, why, warnings)) {
                g->moby_skins = {};
                log::warn("level {}: {}: {}", wanted, skins.string(), why);
            }

            // Each entry the file has that could not be used.
            for (const std::string& warning : warnings) {
                log::warn("level {}: {}", wanted, warning);
            }

            // The count of skinned mobys, when there are any.
            if (!g->moby_skins.empty()) {
                log::info(
                    "level {}: {} mobys drawn as skins", wanted, g->moby_skins.by_spawn_id.size()
                );
            }
        }
    }

    // Portable Infobot presentations use a render-only skeleton, never a local scene's actors.
    if (g->render.level.game == "rac1" && openrac_game_play_host
        && openrac_game_play_host->infobot_presentation) {
        const auto mesh = g->levels / "level_03/mobys/moby_750.glb";
        std::string why;

        // The Infobot's mesh from Eudora's extracted level; none extracted, no presentation model.
        if (const auto model = scene::load_model(mesh, g->render.level, why)) {
            // The model is used only once it has the screen's motion.
            if (infobot_screen_motion(g->render.level.models[*model])) {
                g->infobot_pickup_model = int(*model);
                // Vendor previews can replace the model's pose cache later.
                g->infobot_pickup_poses = g->render.level.models[*model].preview_poses;
            }
        }
    }

    // Reward displays may need a class absent from this level. Import only extracted meshes;
    // game resource tables and the two weapon decode buffers remain untouched.
    auto visual_classes = mods::visual_classes();
    // Every extracted level, in order: Going Commando's go past 19 (20 to 30, 95 to 98).
    std::vector<std::filesystem::path> visual_sources;

    // The levels are listed only when some class needs a mesh from them.
    if (!visual_classes.empty()) {
        std::error_code listed;

        // Each extracted level's folder; a folder that cannot be listed gives none.
        for (const auto& entry : std::filesystem::directory_iterator(g->levels, listed)) {
            // Only the `level_NN` folders hold meshes.
            if (entry.is_directory() && entry.path().filename().string().starts_with("level_")) {
                visual_sources.push_back(entry.path());
            }
        }

        std::sort(visual_sources.begin(), visual_sources.end());
    }

    // Each render-only class the mods draw.
    for (const int id : visual_classes) {
        // rac1's vendor previews draw some classes with another class's mesh.
        const auto definition = mods::visual_definition(id);

        const int native_class =
            g->render.level.game == "rac1" ? scene::vendor_preview::model_class(id) : id;
        const int mesh_class = definition ? definition->style.source_class : native_class;

        // Gold meshes have their own display skeleton and seq_00 pose. A base
        // weapon's native joint palette must never be applied to a gold mesh.
        if (g->render.level.game == "rac1" && mesh_class >= 0x5B0 && mesh_class < 0x5BA) {
            bool loaded = false;

            // rac1's levels 0 to 19, the first one that has the gold mesh.
            for (int source = 0; source < 20; ++source) {
                const auto mesh =
                    g->levels / std::format("level_{:02d}/mobys/moby_{}.glb", source, mesh_class);

                // This level does not hold the mesh.
                if (!std::filesystem::is_regular_file(mesh)) {
                    continue;
                }

                std::string why;

                // A mesh that reads is the class's, with its own display pose when it has one.
                if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                    // Without its pose the gold mesh is drawn in its bind pose.
                    if (!scene::load_preview_animation(
                            mesh, g->render.level.models[*model], "seq_00", &g->render.level
                        )) {
                        log::warn("Gold weapon {}: cannot load its own display pose", id);
                    }

                    install_visual_model(g->render.level, id, *model);
                    loaded = true;
                    break;
                }
            }

            // A gold mesh found is done; none found falls to the general search below.
            if (loaded) {
                continue;
            }
        }

        // Infobot reward previews use Kerwan's train/elevator bot and its idle loop.
        if (g->render.level.game == "rac1" && mesh_class == 0x2EE) {
            const auto mesh = g->levels / "level_03/mobys/moby_750.glb";
            std::string why;

            // The Eudora mesh, when extracted; else the general search below.
            if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                // Without its idle loop the bot is drawn in its bind pose.
                if (!scene::load_preview_animation(
                        mesh, g->render.level.models[*model], "seq_00_loop", &g->render.level
                    )) {
                    log::warn("Infobot reward preview: cannot load Kerwan idle animation");
                } else {
                    // The loop loaded: its length goes to the log.
                    log::info(
                        "Infobot reward preview: loaded Kerwan idle loop ({} poses)",
                        g->render.level.models[*model].preview_poses.size()
                    );
                }

                install_visual_model(g->render.level, id, *model);
                continue;
            }
        }

        // A class the level has its own mesh for keeps it, unless that is a stand-in.
        if (const auto found = g->render.level.moby_classes.find(id);
            mesh_class == id && found != g->render.level.moby_classes.end()
            && !found->second.second) {
            continue;
        }

        // The first extracted level that has the mesh gives it.
        for (const auto& source : visual_sources) {
            const auto mesh = source / std::format("mobys/moby_{}.glb", mesh_class);

            // This level does not hold the mesh.
            if (!std::filesystem::is_regular_file(mesh)) {
                continue;
            }

            std::string why;

            // A mesh that cannot be read leaves the search going.
            if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                install_visual_model(g->render.level, id, *model);
                break;
            }
        }
    }

    // rac1's planets (levels 0 to 18) load the receiving motions when a mod draws one of the
    // classes that have one (special_acquisition.inc) (assumed).
    if (g->render.level.game == "rac1" && wanted >= 0 && wanted < 19
        && std::any_of(
            visual_classes.begin(),
            visual_classes.end(),
            [](int id) {
                return id == 407 || id == 37 || id == 1002 || id == 1428 || id == 645 || id == 1433;
            }
        )) {
        load_special_pickup_clips();
    }

    crash::level_breadcrumb("level scene upload", wanted);
    bool uploaded = false;
    const auto upload_started = std::chrono::steady_clock::now();

    prepare_programs();
    // The level's scene goes to the GPU on the graphics thread.
    run_graphics([&] {
        enhanced::install_texture_upscaler(g->render.renderer->textures());
        g->render.scene.take_pictures(g->render.level);
        uploaded = g->render.scene.upload(g->render.level, g->render.renderer->textures(), error);
    });

    // A scene the GPU could not take leaves the level undrawn.
    if (!uploaded) {
        crash::level_breadcrumb("level upload failed", wanted);
        log::error("level {}: {}", wanted, error);
        return;
    }

    // Read by the scorecard (port/tools/scorecard), after load_level's line.
    log::info(
        "level {}: uploaded in {:.0f} ms",
        wanted,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - upload_started)
            .count()
    );

    // An Android system that closes the game leaves no report: the log says how close it was.
    renderer::pcsx2_pack::log_memory();

    g->prop_scene_ready = true;
    // The level's renderers, in drawing order, on the graphics thread.
    run_graphics([&] {
        // The 2D path: its part before the world first, the rest after the world renderers.
        crash::level_breadcrumb("level renderers setup", wanted);
        auto hud = std::make_unique<renderer::DirectRenderer>("hud", renderer::Bucket::Hud);
        g->hud = hud.get();
        g->render.renderer->add(std::make_unique<renderer::DirectBackground>(*hud), error);
        configure_level_shadows(g->render, wanted);
        bool split_opaque_effects = false;

        // Each layer of the scene, with the effect renderers that go between them.
        for (std::size_t layer = 0; layer < scene::kLayerCount; ++layer) {
            // The caster is drawn after its shadow, so its proxy cannot darken
            // Ratchet himself. Opaque scenery has already filled the depth buffer.
            if (g->render.profile->shadow_directions() != 0
                && layer == static_cast<std::size_t>(scene::Layer::Mobys)) {
                // A shadow renderer that cannot be made leaves the level without the shadows.
                if (g->render.renderer->add(std::make_unique<renderer::ShadowRenderer>(), error)
                    == nullptr) {
                    log::error("shadow renderer: {}", error);
                }
            }

            // The sky is drawn in two halves with its sprites between them; the rest whole.
            if (static_cast<scene::Layer>(layer) == scene::Layer::Sky) {
                add_sky_renderers(error);
            } else {
                g->render.renderer->add(
                    std::make_unique<scene::LayerRenderer>(
                        g->render.scene, static_cast<scene::Layer>(layer)
                    ),
                    error
                );
            }

            // rac1's opaque effects draw right after the ties, apart from the rest.
            if (static_cast<scene::Layer>(layer) == scene::Layer::Ties
                && g->render.game.starts_with("rac1-")) {
                split_opaque_effects = g->render.renderer->add(
                                           std::make_unique<renderer::EffectRenderer>(
                                               "opaque effects",
                                               renderer::EffectPart::Opaque,
                                               renderer::Bucket::Ties,
                                               enhanced::atmosphere_material(g->render.scene)
                                           ),
                                           error
                                       )
                                       != nullptr;

                // Without its own renderer the opaque effects draw with the rest.
                if (!split_opaque_effects) {
                    log::error("opaque effect renderer: {}", error);
                }
            }

            // The liquids (the seas and lava the game draws solid) after the ties, where retail's draw
            // callback list 3 draws them, before the shrubs and mobys (polaris/features/effects/effects.h).
            if (static_cast<scene::Layer>(layer) == scene::Layer::Ties
                && g->render.renderer->add(
                       std::make_unique<renderer::EffectRenderer>(
                           "liquids",
                           renderer::EffectPart::Liquids,
                           renderer::Bucket::Ties,
                           enhanced::atmosphere_material(g->render.scene),
                           split_opaque_effects
                       ),
                       error
                   ) == nullptr) {
                log::error("liquid renderer: {}", error);
            }
        }

        // The rest of the effects, with the enhanced water on the levels that have it.
        if (g->render.renderer->add(
                std::make_unique<renderer::EffectRenderer>(
                    "effects",
                    renderer::EffectPart::Rest,
                    renderer::Bucket::Particles,
                    enhanced::atmosphere_material(
                        g->render.scene,
                        supports_enhanced_water(g->render.game, wanted)
                            ? enhanced::make_water(g->render.scene, dir)
                            : nullptr
                    ),
                    split_opaque_effects
                ),
                error
            )
            == nullptr) {
            log::error("effect renderer: {}", error);
        }
        g->render.renderer->add(std::move(hud), error);

        // A new renderer is set up once its renderers are in.
        if (fresh) {
            init_level_renderer(wanted, error);
        }
        // The sky's textures at pool keys of their own (kSkyTextureKey + number), for its sprites.
        crash::level_breadcrumb("level sky upload", wanted);
        const auto sky = scene::load_sky_textures(dir, g->render.level.overrides);

        // Each sky texture of the level, at its own key.
        for (std::size_t i = 0; i < sky.size(); ++i) {
            const auto key = kSkyTextureKey + static_cast<std::uint32_t>(i);

            // The last level's sky picture at this key is not drawn again: freed, not kept.
            if (const auto old = g->render.renderer->textures().placed(key)) {
                g->render.renderer->textures().remove(*old);
            }

            // An empty slot of the sky's list places nothing.
            if (sky[i].width > 0) {
                const renderer::TextureHandle h = g->render.renderer->textures().add(
                    sky[i], renderer::AlphaScale::Full, std::format("sky {} of level {}", i, wanted)
                );
                g->render.renderer->textures().place(key, h);
            }
        }
    });

    // Build shader work now, behind the loading screen (docs/port/RENDER_PERF.md).
    crash::level_breadcrumb("level pipelines", wanted);
    prepare_draws();
    crash::level_breadcrumb("level load finished", wanted);
    log::info("drawing level {} natively ({} models)", wanted, g->render.level.models.size());
}

namespace {

// Joins the render in flight and drops the frames, images and renderers made from the game's
// state before a savestate restore (savestate_restored).
void forget_render_work() {
    // Join any in-flight render before discarding its view of future guest state. use_level() will
    // rebuild the scene and GPU renderers from the restored level on the next tick.
    g->render_worker.reset();
    g->pending_frame.reset();
    g->prepared_tick.reset();
    g->pending_images.clear();
    g->images_after_list.clear();
    g->images.clear();
    g->water_impulses.clear();
    g->kept = std::make_shared<Kept>();
    g->render.scene.release();
    g->render.renderer.reset();

    // The temporal pass, when there is one, forgets the frames before the restore.
    if (g->render.temporal) {
        g->render.temporal->reset();
    }
}

// Drops the level, its scene and what the frames gathered from it, so use_level makes them again
// from the restored level; `tick` is the restored tick (savestate_restored).
void forget_level(std::uint64_t tick) {
    g->render.scene = scene::LevelScene();
    g->render.level = scene::LevelData();
    g->loaded = -2;
    g->prop_scene_ready = false;
    g->index = tick;
    g->world_camera.reset();
    g->world_shrubs.reset();
    g->moby_cameras.clear();
    g->world_hidden.clear();
    g->view_states = {};
    g->effects.clear();
    g->effect_images.clear();
    g->sky_shell_mask = 0;
    g->sky_shells_under_sprites = 0;
    g->sky_sprites.clear();
    g->particles.clear();
    g->particle_textures.clear();
    g->particle_textures_for = nullptr;
    g->particle_waits = {};
    g->particle_keys = 0;
}

// Drops the kept frame, the pictures and targets the frame draws with, and the render failure
// (savestate_restored).
void forget_frame_pictures() {
    g->render.last_world_tick = 0;
    g->render.last_tick_menu = false;
    g->render.hold_last_world = false;
    g->tick_pictures = TickPictures{};
    g->render.repeat_frame = false;
    g->render.overdraw = false;
    release_photo_targets(g->render.photo_dof);
    g->skipped = 0;
    g->render.bloom.release();
    g->render.agx.release();
    g->render.haze.release();
    g->render.frame.release();
    g->picture.release();
    g->render.last_world.release();
    g->render.shown_before.release();
    g->render.shown_before_tick = 0;

    // Each split view's picture is made again.
    for (renderer::FrameBuffer& view : g->render.views) {
        view.release();
    }

    g->render_failed = false;
}

}  // namespace

void savestate_restored(std::uint64_t tick) {
    options_menu::savestate_restored();

    // No frontend state yet: only the menu had anything to reset.
    if (!g) {
        return;
    }

    forget_render_work();
    forget_level(tick);
    forget_frame_pictures();
    g_route = {};
    pacing.tick = std::chrono::steady_clock::now();
    pacing.due = {};
    pacing.last_alpha = -1.0f;
    pacing.first_pending = false;
}

void program_replaced(std::uint64_t tick) {
    // No window yet: nothing kept from the old program's frames.
    if (!g) {
        return;
    }

    forget_render_work();
    forget_level(tick);
    forget_frame_pictures();
}

void water_explosion(const float* position, float radius, float strength) {
    // No level drawn, no position, or the frame's impulses are full.
    if (!g || g->loaded < 0 || !position
        || g->water_impulses.size() >= renderer::kWaterImpulseLimit) {
        return;
    }

    const renderer::WaterImpulse impulse{
        {position[0], position[1], position[2]},
        {position[0], position[1], position[2]},
        radius,
        strength
    };

    // The renderer takes only an impulse with a usable radius, strength and position.
    if (renderer::valid_water_impulse(impulse)) {
        g->water_impulses.push_back(impulse);
    }
}

void effect_quad(std::span<const std::uint8_t> ram, const openrac_game_quad& quad) {
    // The tick's capture reads the image through the 2D layer's cache, on this (the game's) thread.
    const EffectImageLookup lookup = [ram](const openrac_game_ui_image& image) {
        return recorder::effect_image(ram, image);
    };

    // No frontend state yet: nothing keeps the quad.
    if (g) {
        capture_quad(quad, lookup, g->effects, g->effect_images);
    }
}

void sky_shell(int shell, const float* matrix) {
    // A shell number past the shells the frame keeps is dropped.
    if (!g || shell < 0 || shell >= static_cast<int>(g->sky_shells.size())) {
        return;
    }

    // The shell's 4 by 4 matrix, and its bit in the mask of shells drawn this frame.
    std::memcpy(g->sky_shells[static_cast<std::size_t>(shell)].data(), matrix, sizeof(float) * 16);
    g->sky_shell_mask |= 1u << shell;
}

int hud_side() {
    // The HUD moves out only when the player puts it at the picture's edges.
    if (!g || !g->window || settings::get().hud != settings::Hud::Edges) {
        return 0;
    }

    int window_width = 0;
    int window_height = 0;

    g->window->drawable_size(window_width, window_height);
    const Box box = picture_box(window_width, window_height);

    // A window with no height has no shape to widen.
    if (box.height <= 0) {
        return 0;
    }

    // The picture is box.width / box.height wide where the game's is 4:3: each side gained half
    // the difference, in pixels of which the game's picture has 512.
    const float wider =
        static_cast<float>(box.width) / (kTvAspect * static_cast<float>(box.height));

    // A picture no wider than 4:3 moves nothing; 256 is half of the 512 pixels.
    return wider > 1.0f ? static_cast<int>(256.0f * (wider - 1.0f)) : 0;
}

namespace {

// How far the view is opened past the game's own (1: not at all), for view_opened.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): view_opened and set_view_opened carry no state pointer (11.4)
std::atomic<float> g_view_opened{1.0f};  // the game's thread reads it, the frame's writes it

}  // namespace

float view_opened() {
    // Relaxed: one float on its own, no other memory is ordered by it.
    return g_view_opened.load(std::memory_order_relaxed);
}

void set_view_opened(float opened) {
    // Relaxed: one float on its own, no other memory is ordered by it.
    g_view_opened.store(std::max(1.0f, opened), std::memory_order_relaxed);
}

void moby_colour(std::uint32_t object, unsigned colour, int level) {
    // No frontend state yet: nothing to colour.
    if (!g) {
        return;
    }

    g->scripted_moby_colours.set(level, object, colour);
}

renderer::UiQuad ui_quad_record(const openrac_game_ui_rect& quad) {
    renderer::UiQuad q;

    // The four corners' places, texture coordinates and colours.
    for (int i = 0; i < 4; ++i) {
        q.x[i] = quad.x[i];
        q.y[i] = quad.y[i];
        q.u[i] = quad.u[i];
        q.v[i] = quad.v[i];
        q.corners[i] = quad.corners[i];
    }

    q.wrap = quad.state.wrap;
    q.z = quad.z;
    // A mod's sprite tint (UINT32_MAX: none) replaces the colour and keeps the alpha.
    q.rgba = mods::sprite_tint() == UINT32_MAX
                 ? quad.rgba
                 : (quad.rgba & 0xFF000000u) | (mods::sprite_tint() & 0xFFFFFFu);
    q.tex0 = quad.tex0;
    q.flags = quad.flags;
    q.state = effect_state(quad.state.material).value_or(renderer::EffectState{});
    q.origin[0] = quad.state.origin_x;
    q.origin[1] = quad.state.origin_y;
    q.scissor = {
        quad.state.scissor[0], quad.state.scissor[1], quad.state.scissor[2], quad.state.scissor[3]
    };
    q.depth_bits = static_cast<int>(quad.state.depth_bits);

    return q;
}

}  // namespace openrac::frontend

// Called on the game thread: disable legacy displacement only with a working replacement.
extern "C" int openrac_game_enhanced_water(void) {
    using namespace openrac;
    return c_boundary::call("openrac_game_enhanced_water", 0, [] {
        const bool available =
            frontend::g
            && frontend::supports_enhanced_water(frontend::g->render.game, frontend::g->loaded)
            && frontend::enhanced_graphics_available() && settings::get().enhanced_graphics
            && settings::get().modern_water && enhanced::water_available();

        // 2 on Pokitaru (level 11) when the enhanced ocean also replaces the horizon.
        if (available && frontend::g->loaded == 11 && enhanced::ocean_replaces_horizon()) {
            return 2;
        }
        return int(available);
    });
}

// Called on the game thread: whether the original receiving motion of `item` was loaded.
extern "C" int openrac_game_special_available(int item) {
    return openrac::frontend::g && openrac::frontend::g->special_pickup_clips.contains(item);
}
