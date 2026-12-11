// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the game draws of its world, gathered for the next frame, a slice of frontend/state.h: the
// level's geometry and the renderers that draw it (use_level), the world effect quads
// (effect_quad), the sky's shells and sprites (sky_shell, sky_sprite, sky_sprite_quads), the
// particles (particle, particle_quads), the mobys' scripted colours (moby_colour) and the 2D
// layer's quads drawn natively (ui_quad); and what the game asks of the picture's shape while it
// draws (hud_side, picture_wider). frontend.cpp's frame() turns what is gathered here into the
// frame. The light bank's address is the game's C table's (openrac_front_end, light_bank_address);
// what else the frame reads of the game's memory, the game's profile names (game/common/profile.h).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <SDL3/SDL_init.h>

#include "assets/disc/disc.h"
#include "assets/disc/level.h"
#include "assets/disc/scene.h"
#include "assets/disc/wad.h"
#include "assets/geometry/moby.h"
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
#include "enhanced/renderer/atmosphere.h"
#include "enhanced/renderer/gtao.h"
#include "enhanced/renderer/texture_upscale.h"
#include "enhanced/renderer/water.h"
#include "enhanced/viewer/scene_lighting.h"
#include "frontend.h"
#include "game/common/frontend/draw_coverage.h"
#include "game/common/frontend/effect_material.h"
#include "game/common/frontend/effects_dump.h"
#include "game/common/frontend/energy_effects.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/state.h"
#include "game/common/mods.h"
#include "game/common/particle_texture_cache.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "options_menu.h"
#include "platform/pump.h"
#include "program/program.h"
#include "renderer/direct/direct.h"
#include "renderer/effects/effects.h"
#include "renderer/effects/shadows.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/gl_warmup.h"
#include "renderer/renderer.h"
#include "renderer/textures/interface_run.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture.h"
#include "renderer/textures/texture_pack.h"
#include "renderer/textures/texture_pool.h"
#include "scene/camera_walls.h"
#include "scene/gold_case_preview.h"
#include "scene/level.h"
#include "scene/level_renderer.h"
#include "scene/pickup_preview.h"
#include "settings.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::frontend {

namespace {

#include "special_acquisition.inc"

bool infobot_screen_motion(scene::Model& model) {
    try {
        namespace disc = assets::disc;
        namespace anim = assets::rac1;

        if (!openrac_game_disc_files || model.bones.empty()) {
            return false;
        }

        const auto image = disc::Disc::open(openrac_game_disc_files, disc::rac1_layout());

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

        if (!bytes) {
            return false;
        }

        const auto level =
            std::find_if(image.levels().begin(), image.levels().end(), [](const auto& entry) {
                return entry.header.id == 3;
            });

        if (level == image.levels().end()) {
            return false;
        }

        const auto scene = disc::Scene::load(
            level->header,
            assets::ByteView(*bytes),
            10,
            pal ? disc::SceneRegion::Pal : disc::SceneRegion::Ntsc
        );
        const auto& chunk = scene.chunks.front();

        const auto actor =
            std::find_if(chunk.actors.begin(), chunk.actors.end(), [](const auto& entry) {
                return entry.klass == 750;
            });

        if (actor == chunk.actors.end()) {
            return false;
        }

        auto data = chunk.sequence(*actor);
        std::vector<std::uint8_t> sequence(data.data(), data.data() + data.size());

        sequence[0x12] = 0;  // scene streams have no class sound-trigger table
        anim::MobyAnimClass rig;

        rig.joint_count = model.bones.size();

        for (const auto& bone : model.bones) {
            const auto inverse = renderer::inverse_affine(bone.bind).value_or(renderer::identity());
            anim::JointMatrix bind{};

            for (int col = 0; col < 4; ++col) {
                for (int row = 0; row < 4; ++row) {
                    bind[col][row] =
                        inverse[col * 4 + row] * (col == 3 && row < 3 ? 1024.0f : 1.0f);
                }
            }

            rig.skeleton.push_back(bind);
            const auto parent = bone.parent >= 0
                                    ? renderer::inverse_affine(model.bones[bone.parent].bind)
                                          .value_or(renderer::identity())
                                    : renderer::identity();
            const auto local = renderer::multiply(parent, bone.bind);

            rig.rest.push_back({local[12] * 1024, local[13] * 1024, local[14] * 1024});
            rig.parent_word.push_back(
                bone.parent >= 0 ? 0x70000000u + 0x40u * unsigned(bone.parent) : 0
            );
        }

        rig.sequences.emplace_back(anim::parse_sequence(assets::ByteView(sequence), 0));
        model.preview_poses.clear();
        const auto frames = rig.sequences[0]->frames.size();

        for (std::size_t frame = 0; frame < frames; ++frame) {
            anim::AnimState state;

            state.frame_a = state.frame_b = std::uint8_t(frame);
            const auto source = anim::evaluate(rig, state);
            std::vector<renderer::Mat4> pose;

            for (const auto& joint : source) {
                auto matrix = renderer::identity();

                for (int col = 0; col < 4; ++col) {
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

bool supports_enhanced_water(std::string_view game, int level) {
    // Novalis, Pokitaru's ocean and Fleet's pools: every rac1 disc tags them (rac1 host C).
    return game.starts_with("rac1-") && (level == 1 || level == 11 || level == 17);
}

// The extracted level the title world is written as (extractor/level.py load_title).
constexpr int kTitleWorld = 99;
// The flight between planets' sky, written as a level of its own (extractor/level.py load_flight).
constexpr int kFlightWorld = 98;
// Where the sky's textures are placed in the texture pool, past the GS's 14-bit blocks.
constexpr std::uint32_t kSkyTextureKey = 0x20000;
// Where the effect quads' textures are placed (effect_textures), past the particles' (0x30000).
constexpr std::uint32_t kEffectTextureKey = 0x40000;

// A level's files read on another thread before the level comes (preload_level), for use_level
// to take instead of reading them itself.
struct Preload {
    struct Read {
        bool ok = false;
        scene::LevelData level;
        std::string error;
    };

    int level = -1;
    unsigned generation = 0;
    std::future<Read> read;
};

Preload g_preload;

// Where a level's files are read from: its folder, a mod's edited placements, the mods' assets.
struct LevelSources {
    std::filesystem::path dir;
    std::filesystem::path edited;
    std::vector<std::filesystem::path> mod_roots;
    void (*prepare_geometry)(scene::LevelData&) = nullptr;
};

LevelSources level_sources(int wanted) {
    LevelSources sources;

    sources.dir = g->levels / std::format("level_{:02d}", wanted);

    if (gl::enhanced_rendering_available()) {
        sources.prepare_geometry = g->render.profile->level_geometry_preparer();
    }

    // An edited level's scenery (--mods): the editor's pack writes it beside its gameplay file.
    if (openrac_game_mods_dir != nullptr) {
        sources.edited = std::filesystem::path(openrac_game_mods_dir)
                         / std::format("level_{:02d}", wanted) / "placements.json";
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
    if (g_preload.read.valid() && g_preload.level == wanted
        && g_preload.generation == openrac_game_mods_generation) {
        crash::level_breadcrumb("level data wait", wanted);

        while (g_preload.read.wait_for(std::chrono::milliseconds(50))
               == std::future_status::timeout) {
            platform::pump_events();
        }

        Preload::Read read = g_preload.read.get();

        g_preload.level = -1;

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
        {sources.edited, sources.mod_roots, sources.prepare_geometry}
    );
    crash::level_breadcrumb(read ? "level data ready" : "level data failed", wanted);

    return read;
}

// A PCSX2 pack's picture of an effect's or a particle's indexed texture `image`: its blocks go to
// `drawn` (drawn in place of the image, which keeps the game's texels), its texels replace the
// image. `pending`, when not null, lets it load in the background (pcsx2_pack::find_drawn).
bool pcsx2_picture(
    renderer::Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    std::shared_ptr<const renderer::CompressedImage>& drawn,
    bool* pending
) {
    const auto tex0 = renderer::pcsx2_pack::indexed8_tex0(image.width, image.height, false);

    // A size PCSX2 never names, or no pack.
    if (!tex0) {
        return false;
    }

    return renderer::pcsx2_pack::take(
        image,
        renderer::pcsx2_pack::find_drawn(
            *tex0, indices, palette, renderer::AlphaScale::Gs, pending
        ),
        drawn
    );
}

// Marks renderer initialisation without changing the existing caller's fallback handling.
void init_level_renderer(int level, std::string& error) {
    crash::level_breadcrumb("level renderer init", level);
    const bool ready = g->render.renderer->init(error);

    crash::level_breadcrumb(ready ? "level renderer ready" : "level renderer init failed", level);
}

}  // namespace

// Sets up modern shadow passes once the level has validated probe lighting.
void configure_level_shadows(SceneRenderState& owner, int level) {
    std::string error;

    static const bool& hero_pixel_shadow = stats::probe(
        "OPENRAC_HERO_SHADOW",
        "Ratchet-only shadow map: sun direction grounded, downward platforming cue airborne"
    );
    const bool sun_shadow = enhanced_graphics_available() && openrac_game_has_level(level)
                            && env::flag(env::Var::SunShadows);

    if (!owner.scene.enable_sun_shadow(sun_shadow, error)) {
        log::warn("Cascaded sun shadows unavailable: {}", error);
    }

    if (!owner.scene.enable_hero_shadow(
            enhanced_graphics_available()
                && (hero_pixel_shadow || owner.scene.sun_shadow_enabled()),
            error
        )) {
        log::warn("Ratchet shadow map unavailable: {}", error);
    }
}

// Starts reading level `number`'s files on another thread, for when the game goes there (the
// flight between planets, whose few seconds would otherwise be followed by the whole read, the
// game stopped and its sound running ahead). Nothing for a level drawn or read ahead already.
void preload_level(int number) {
    if (!g || number < 0 || number == g->loaded || !g->render.profile->has_levels()) {
        return;
    }

    if (g_preload.level == number && g_preload.generation == openrac_game_mods_generation) {
        return;
    }

    // A read of another level still under way is waited for here (its future ends with it).
    crash::level_breadcrumb("level preload requested", number);
    g_preload.level = number;
    g_preload.generation = openrac_game_mods_generation;
    log::info("reading level {} ahead", number);
    g_preload.read = std::async(std::launch::async, [sources = level_sources(number)] {
        Preload::Read read;
        read.ok = scene::load_level(
            sources.dir,
            read.level,
            read.error,
            {sources.edited, sources.mod_roots, sources.prepare_geometry}
        );
        return read;
    });
    crash::level_breadcrumb("level preload queued", number);
}

std::shared_ptr<const scene::CameraWalls> camera_walls(int level) {
    struct Walls {
        int level = -1;
        std::future<std::shared_ptr<const scene::CameraWalls>> reading;
        std::shared_ptr<const scene::CameraWalls> ready;
    };

    static Walls walls;

    if (!g || level < 0) {
        return nullptr;
    }

    if (level != walls.level) {
        walls.level = level;
        walls.ready.reset();
        const auto path = g->levels / std::format("level_{:02d}", level) / "collision.glb";

        // A read still under way for another level is waited for here (its future ends with it).
        walls.reading = std::async(std::launch::async, [path, level] {
            std::string error;
            auto read = scene::load_camera_walls(path, error);

            if (!read) {
                log::info("freecam: level {} has no walls for the glide back: {}", level, error);
            }
            return read;
        });
    }

    if (walls.reading.valid()
        && walls.reading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        walls.ready = walls.reading.get();
    }

    return walls.ready;
}

// The directional light bank, in the executable's terms (relocated to the loaded program's copy).
gaddr light_bank_address() {
    return openrac_game_front_end != nullptr ? openrac_game_front_end->light_bank : 0;
}

// The light bank in the loaded program: the profile's, for a game whose programs each carry their
// own (GameProfile::light_bank), else the front end's relocated as data; 0 for none.
gaddr light_bank_in_ram() {
    if (const gaddr own = g->render.profile->light_bank(); own != 0) {
        return own;
    }

    return light_bank_address() != 0 ? openrac_relocate_data(light_bank_address()) : 0;
}

// The game's occlusion mask (0x80 bytes), in the executable's terms; 0 when the game has none.
gaddr occlusion_address() {
    return openrac_game_front_end != nullptr ? openrac_game_front_end->occlusion : 0;
}

// The occlusion mask in the loaded program: the profile's, for a game whose programs each keep their
// own (GameProfile::occlusion_mask), else from the executable's address, or, for a game whose level
// programs carry the engine (GameProfile::scenery_matrices_level), from that level's.
gaddr occlusion_in_ram() {
    if (const gaddr own = g->render.profile->occlusion_mask(); own != 0) {
        return own;
    }

    const int level = g->render.profile->scenery_matrices_level();

    return level >= 0 ? openrac_relocate_level_data(level, occlusion_address())
                      : openrac_relocate_data(occlusion_address());
}

// Uploads a level's geometry; while the boot program runs (the title and the main menu), the title
// world's, or level 0's when the title world was not extracted.
void use_level(int number) {
    static unsigned loaded_generation;
    static unsigned loaded_visuals;
    int wanted = number;

    if (number <= -2
        && std::filesystem::exists(
            g->levels / std::format("level_{:02d}", kFlightWorld + 2 + number)
        )) {
        wanted = kFlightWorld + 2 + number;
    } else if (number < 0) {
        wanted = std::filesystem::exists(g->levels / std::format("level_{:02d}", kTitleWorld))
                     ? kTitleWorld
                     : 0;
    }

    // A prop of a mesh the level was read without (interface 1.12) does not read the level again:
    // load_prop_meshes adds the mesh to the scene that is up. A render-only replacement class the
    // level was read without does.
    if (wanted == g->loaded && loaded_generation == openrac_game_mods_generation
        && loaded_visuals == mods::visual_classes_generation()) {
        return;
    }

    crash::level_breadcrumb("level load started", wanted);
    loaded_generation = openrac_game_mods_generation;
    loaded_visuals = mods::visual_classes_generation();
    g->loaded = wanted;
    g->prop_scene_ready = false;
    // One renderer for the whole run: a new level replaces the subsystem renderers, but its texture
    // pool is the GS memory, which keeps what the game uploaded (a card's text uploaded through the
    // display list, the fonts) across the change.
    const bool fresh = !g->render.renderer;

    g->hud = nullptr;
    run_graphics([&] {
        if (fresh) {
            g->render.renderer = std::make_unique<renderer::Renderer>();
            g->render.renderer->set_ambient_occlusion(std::make_unique<renderer::Gtao>());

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

    if (!has_levels && !read) {
        crash::level_breadcrumb("level scenery unavailable", wanted);
        log::info(
            "level {}: no scenery for this game yet ({}); the 2D path is drawn alone", wanted, error
        );
        run_graphics([&] {
            auto hud = std::make_unique<renderer::DirectRenderer>(
                "hud",
                renderer::Bucket::Hud,
                renderer::DirectConfig{},
                renderer::DirectRenderer::Input::Vif
            );
            g->render.renderer->add(std::make_unique<renderer::DirectBackground>(*hud), error);
            g->render.renderer->add(std::move(hud), error);

            if (fresh) {
                init_level_renderer(wanted, error);
            }
        });
        return;
    }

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
                std::make_unique<renderer::DirectRenderer>(
                    "hud",
                    renderer::Bucket::Hud,
                    renderer::DirectConfig{},
                    renderer::DirectRenderer::Input::Vif
                ),
                error
            );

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

    for (const std::filesystem::path& mesh : mods::prop_meshes()) {
        std::string why;

        if (const auto model = scene::load_model(mesh, g->render.level, why)) {
            g->prop_models.emplace_back(mesh, *model);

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

        if (std::filesystem::is_regular_file(skins, missing)) {
            std::string why;
            std::vector<std::string> warnings;

            if (!scene::load_moby_skins(skins, g->render.level, g->moby_skins, why, warnings)) {
                g->moby_skins = {};
                log::warn("level {}: {}: {}", wanted, skins.string(), why);
            }

            for (const std::string& warning : warnings) {
                log::warn("level {}: {}", wanted, warning);
            }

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

        if (const auto model = scene::load_model(mesh, g->render.level, why)) {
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

    if (!visual_classes.empty()) {
        std::error_code listed;

        for (const auto& entry : std::filesystem::directory_iterator(g->levels, listed)) {
            if (entry.is_directory() && entry.path().filename().string().starts_with("level_")) {
                visual_sources.push_back(entry.path());
            }
        }

        std::sort(visual_sources.begin(), visual_sources.end());
    }

    for (const int id : visual_classes) {
        const int mesh_class =
            g->render.level.game == "rac1" ? scene::vendor_preview::model_class(id) : id;

        // Gold meshes have their own display skeleton and seq_00 pose. A base
        // weapon's native joint palette must never be applied to a gold mesh.
        if (g->render.level.game == "rac1" && id >= 0x5B0 && id < 0x5BA) {
            bool loaded = false;

            for (int source = 0; source < 20; ++source) {
                const auto mesh =
                    g->levels / std::format("level_{:02d}/mobys/moby_{}.glb", source, mesh_class);

                if (!std::filesystem::is_regular_file(mesh)) {
                    continue;
                }

                std::string why;

                if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                    if (!scene::load_preview_animation(
                            mesh, g->render.level.models[*model], "seq_00", &g->render.level
                        )) {
                        log::warn("Gold weapon {}: cannot load its own display pose", id);
                    }

                    g->render.level.moby_classes[id] = {*model, false};
                    loaded = true;
                    break;
                }
            }

            if (loaded) {
                continue;
            }
        }

        // Infobot reward previews use Kerwan's train/elevator bot and its idle loop.
        if (g->render.level.game == "rac1" && id == 0x2EE) {
            const auto mesh = g->levels / "level_03/mobys/moby_750.glb";
            std::string why;

            if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                if (!scene::load_preview_animation(
                        mesh, g->render.level.models[*model], "seq_00_loop", &g->render.level
                    )) {
                    log::warn("Infobot reward preview: cannot load Kerwan idle animation");
                } else {
                    log::info(
                        "Infobot reward preview: loaded Kerwan idle loop ({} poses)",
                        g->render.level.models[*model].preview_poses.size()
                    );
                }

                g->render.level.moby_classes[id] = {*model, false};
                continue;
            }
        }

        if (const auto found = g->render.level.moby_classes.find(id);
            mesh_class == id && found != g->render.level.moby_classes.end()
            && !found->second.second) {
            continue;
        }

        for (const auto& source : visual_sources) {
            const auto mesh = source / std::format("mobys/moby_{}.glb", mesh_class);

            if (!std::filesystem::is_regular_file(mesh)) {
                continue;
            }

            std::string why;

            if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                g->render.level.moby_classes[id] = {*model, false};
                break;
            }
        }
    }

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

    run_graphics([&] {
        enhanced::install_texture_upscaler(g->render.renderer->textures());
        uploaded = g->render.scene.upload(g->render.level, g->render.renderer->textures(), error);
    });

    if (!uploaded) {
        crash::level_breadcrumb("level upload failed", wanted);
        log::error("level {}: {}", wanted, error);
        return;
    }

    g->prop_scene_ready = true;
    run_graphics([&] {
        // The 2D path: its part before the world first, the rest after the world renderers.
        crash::level_breadcrumb("level renderers setup", wanted);
        auto hud = std::make_unique<renderer::DirectRenderer>(
            "hud",
            renderer::Bucket::Hud,
            renderer::DirectConfig{},
            renderer::DirectRenderer::Input::Vif
        );
        g->hud = hud.get();
        g->render.renderer->add(std::make_unique<renderer::DirectBackground>(*hud), error);
        configure_level_shadows(g->render, wanted);
        bool split_opaque_effects = false;

        for (std::size_t layer = 0; layer < scene::kLayerCount; ++layer) {
            // The caster is drawn after its shadow, so its proxy cannot darken
            // Ratchet himself. Opaque scenery has already filled the depth buffer.
            if (g->render.profile->shadow_directions() != 0
                && layer == static_cast<std::size_t>(scene::Layer::Mobys)) {
                if (g->render.renderer->add(std::make_unique<renderer::ShadowRenderer>(), error)
                    == nullptr) {
                    log::error("shadow renderer: {}", error);
                }
            }
            g->render.renderer->add(
                std::make_unique<scene::LayerRenderer>(
                    g->render.scene, static_cast<scene::Layer>(layer)
                ),
                error
            );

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

                if (!split_opaque_effects) {
                    log::error("opaque effect renderer: {}", error);
                }
            }

            // The liquids (the seas and lava the game draws solid) after the ties, where retail's draw
            // callback list 3 draws them, before the shrubs and mobys (renderer/effects/effects.h).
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

        if (fresh) {
            init_level_renderer(wanted, error);
        }
        // The sky's textures at pool keys of their own (kSkyTextureKey + number), for its sprites.
        crash::level_breadcrumb("level sky upload", wanted);
        const auto sky = scene::load_sky_textures(dir, g->render.level.overrides);

        for (std::size_t i = 0; i < sky.size(); ++i) {
            const auto key = kSkyTextureKey + static_cast<std::uint32_t>(i);

            // The last level's sky picture at this key is not drawn again: freed, not kept.
            if (const auto old = g->render.renderer->textures().placed(key)) {
                g->render.renderer->textures().remove(*old);
            }

            if (sky[i].width > 0) {
                const renderer::TextureHandle h = g->render.renderer->textures().add(
                    sky[i], renderer::AlphaScale::Full, std::format("sky {} of level {}", i, wanted)
                );
                g->render.renderer->textures().place(key, h);
            }
        }
        // Build shader work from earlier runs now, behind the loading screen (docs/port/RENDER_PERF.md).
        crash::level_breadcrumb("level pipelines", wanted);
#if defined(OPENRAC_VULKAN)
        if (gl::is_vulkan()) {
            vkgl::finish_pipelines(SDL_IsMainThread() ? platform::pump_events : nullptr);
        }
#endif
        renderer::gl_warmup::warm();
        crash::level_breadcrumb("level load finished", wanted);
    });
    log::info("drawing level {} natively ({} models)", wanted, g->render.level.models.size());
}

// Adds the meshes props have asked for since the last call (mods::prop_meshes) to the level and
// the scene that are up, instead of reading the level again as a change of the list once did
// (0.9 to 2 s a new mesh on a PAL level 1). Called by use_world after use_level, so with the
// frame's render job finished (frame() starts with finish_render): nothing reads the scene or
// the level while models are added to them, and no model changes its index, because models are
// only ever added at the end (LevelScene::add_loaded_models). The instances and poses a frame
// in flight kept name models by index, which stay what they were.
void load_prop_meshes() {
    if (!g || !g->prop_scene_ready) {
        return;
    }

    const unsigned generation = mods::prop_meshes_generation();

    if (generation == g->prop_generation) {
        return;
    }

    g->prop_generation = generation;
    const auto held = [](const std::filesystem::path& mesh) {
        return std::any_of(
                   g->prop_models.begin(),
                   g->prop_models.end(),
                   [&](const auto& model) { return model.first == mesh; }
               )
               || std::find(g->prop_failed.begin(), g->prop_failed.end(), mesh)
                      != g->prop_failed.end();
    };
    std::vector<std::filesystem::path> wanted;

    for (std::filesystem::path& mesh : mods::prop_meshes()) {
        if (!held(mesh)) {
            wanted.push_back(std::move(mesh));
        }
    }

    if (wanted.empty()) {
        return;
    }

    const auto started = std::chrono::steady_clock::now();
    const std::size_t before = g->prop_models.size();

    g->render.scene.align_models(g->render.level);

    for (const std::filesystem::path& mesh : wanted) {
        // A mesh that cannot be read leaves its props undrawn; what it appended before it failed
        // (the vertices, indices) is taken back.
        const std::size_t vertices = g->render.level.vertices.size();
        const std::size_t indices = g->render.level.indices.size();
        std::string why;

        try {
            if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                g->prop_models.emplace_back(mesh, *model);
                continue;
            }
        } catch (const std::exception& failure) {
            why = failure.what();
        }

        g->render.level.vertices.resize(vertices);
        g->render.level.indices.resize(indices);
        g->prop_failed.push_back(mesh);
        log::warn("mods: prop mesh {}: {}", mesh.string(), why);
    }

    std::string error;
    bool added = false;

    run_graphics([&] {
        added = g->render.scene
                    .add_loaded_models(g->render.level, g->render.renderer->textures(), error);
    });

    if (!added) {
        // The scene cannot take them: their props stay undrawn, and no more are tried this level.
        log::error("mods: prop meshes could not be added to the level: {}", error);
        g->prop_models.resize(before);
        g->prop_scene_ready = false;
        return;
    }

    log::verbose(
        "mods: {} prop mesh(es) added to level {} in {:.1f} ms ({} models)",
        g->prop_models.size() - before,
        g->loaded,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count(),
        g->render.level.models.size()
    );
}

void savestate_restored(std::uint64_t tick) {
    options_menu::savestate_restored();

    if (!g) {
        return;
    }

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

    if (g->render.temporal) {
        g->render.temporal->reset();
    }

    g->render.scene = scene::LevelScene();
    g->render.level = scene::LevelData();
    g->loaded = -2;
    g->prop_scene_ready = false;
    g->index = tick;
    g->world_camera.reset();
    g->world_shrubs.reset();
    g->moby_cameras.clear();
    g->view_states = {};
    g->effects.clear();
    g->effect_uploads.clear();
    g->effect_images.clear();
    g->sky_shell_mask = 0;
    g->sky_sprites.clear();
    g->particles.clear();
    g->particle_textures.clear();
    g->particle_textures_for = nullptr;
    g->effect_textures.clear();
    g->effect_textures_pending.clear();
    g->effect_textures_to_check = 0;
    g->effect_textures_for = nullptr;
    g->effect_texture_ids.clear();
    g->effect_hashed.clear();
    g->ui_quads.clear();
    g->ui_kept = {};
    g->ui_generation = 0;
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

    for (renderer::FrameBuffer& view : g->render.views) {
        view.release();
    }

    g->render.view_targets.clear();
    g->render_failed = false;
    g_route = {};
    pacing.tick = std::chrono::steady_clock::now();
    pacing.due = {};
    pacing.last_alpha = -1.0f;
    pacing.first_pending = false;
}

void water_explosion(const float* position, float radius, float strength) {
    if (!g || g->loaded < 0 || !position
        || g->water_impulses.size() >= renderer::kWaterImpulseLimit) {
        return;
    }

    renderer::WaterImpulse impulse{
        {position[0], position[1], position[2]},
        {position[0], position[1], position[2]},
        radius,
        strength
    };

    if (renderer::valid_water_impulse(impulse)) {
        g->water_impulses.push_back(impulse);
    }
}

void effect_quad(std::span<const std::uint8_t> ram, const openrac_game_quad& quad) {
    if (quad.source < g->effect_sources.size()) {
        ++g->effect_sources[quad.source];
    }

    renderer::EffectQuad q;

    std::memcpy(q.corner, quad.corner, sizeof(q.corner));
    std::memcpy(q.rgba, quad.rgba, sizeof(q.rgba));
    std::memcpy(q.st, quad.st, sizeof(q.st));
    q.clamp = quad.clamp;
    q.tex0 = quad.tex0;
    q.tex1 = quad.tex1;
    q.alpha = quad.alpha;
    q.id = quad.id;
    q.parent = quad.parent;
    q.attachment = quad.attachment;
    const std::uint32_t pixels = quad.pixels & 0x01FFFFFF;
    const std::uint32_t clut = quad.clut & 0x01FFFFFF;
    const std::uint32_t tbp = static_cast<std::uint32_t>(quad.tex0 & 0x3FFF);
    const std::uint32_t cbp = static_cast<std::uint32_t>((quad.tex0 >> 37) & 0x3FFF);

    q.tbp = tbp;
    q.cbp = cbp;
    const std::uint32_t width = 1u << ((quad.tex0 >> 26) & 0xF);
    const std::uint32_t height = 1u << ((quad.tex0 >> 30) & 0xF);

    if (pixels != 0 && clut != 0 && pixels + width * height <= ram.size()
        && clut + 1024 <= ram.size()) {
        const renderer::gs::Tex0 t = renderer::gs::Tex0::decode(quad.tex0);
        const bool own_texture = t.psm == 0x13 && t.cpsm == 0x00 && !t.csm;
        const std::array<std::uint32_t, 3> source{pixels, clut, width << 16 | height};
        auto hashed = g->effect_hashed.end();

        if (own_texture) {
            hashed =
                std::find_if(g->effect_hashed.begin(), g->effect_hashed.end(), [&](const auto& h) {
                    return h.source == source;
                });
        }

        // The same source again this frame (a field of quads with one texture): its uploads are
        // the earlier quad's, already copied, rather than another copy of the same bytes (each
        // ~5 KB; a thousand of them cost the game's tick milliseconds on a phone).
        if (hashed != g->effect_hashed.end() && hashed->uploads >= 0
            && static_cast<std::size_t>(hashed->uploads) + 1 < g->effect_uploads.size()
            && g->effect_uploads[static_cast<std::size_t>(hashed->uploads)].dbp == cbp
            && g->effect_uploads[static_cast<std::size_t>(hashed->uploads) + 1].dbp == tbp) {
            q.uploads = hashed->uploads;
            g->effect_texture_ids.push_back({g->effects.size(), hashed->pixels, hashed->clut});
            g->effects.push_back(q);
            return;
        }

        renderer::ImageUpload palette;

        palette.dbp = cbp;
        palette.dbw = 1;
        palette.dpsm = 0x00;  // PSMCT32
        palette.width = 16;
        palette.height = 16;
        palette.data.assign(ram.data() + clut, ram.data() + clut + 1024);
        renderer::ImageUpload image;

        image.dbp = tbp;
        image.dbw = std::max<std::uint32_t>(1, width / 64);
        image.dpsm = 0x13;  // PSMT8
        image.width = width;
        image.height = height;
        image.data.assign(ram.data() + pixels, ram.data() + pixels + width * height);
        q.uploads = static_cast<int>(g->effect_uploads.size());

        // An 8-bit texture with a 32-bit CLUT (the paging's own) is drawn from a texture of its own,
        // by content (effect_textures): its GS blocks are shared with other effect textures in the
        // frame, and the pool holds only the last upload at a block when the quads are drawn.
        if (own_texture) {
            if (hashed == g->effect_hashed.end()) {
                g->effect_hashed.push_back(
                    {source,
                     renderer::hash_bytes(image.data.data(), image.data.size()),
                     renderer::hash_bytes(palette.data.data(), palette.data.size()),
                     q.uploads}
                );
                hashed = std::prev(g->effect_hashed.end());
            }

            hashed->uploads = q.uploads;
            g->effect_texture_ids.push_back({g->effects.size(), hashed->pixels, hashed->clut});
        }

        g->effect_uploads.push_back(std::move(palette));
        g->effect_uploads.push_back(std::move(image));
        g->effects.push_back(q);
    } else {
        // No paging record: a texture the game put in the GS itself (the flight's planet picture,
        // loaded with the transition's data), resolved from the pool at TEX0's blocks; the
        // renderer leaves the quad out when nothing is there. A frame copy (GetEffectTex -1) is the
        // exception: no image is ever sent to its block, the window's own snapshot stands in.
        q.frame_copy = g->render.profile->frame_copy_texture(q.tex0);
        g->effects.push_back(q);
    }
}

std::uint32_t effect_quad_marker() {
    if (!g || g->effects.empty() || g->effects.size() > 0xFFFFF) {
        return 0;
    }

    // A native quad takes nothing from the list: no marker names it.
    if (g->effects.back().native) {
        return 0;
    }

    return (g->effect_generation & 0xFFF) << 20 | static_cast<std::uint32_t>(g->effects.size() - 1);
}

bool material_quad(std::span<const std::uint8_t> ram, const openrac_game_material_quad& quad) {
    // The tick's capture reads the image through the 2D layer's cache, on this (the game's) thread.
    const EffectImageLookup lookup = [ram](const openrac_game_ui_image& image) {
        return recorder::resolve_image(ram, image);
    };

    return g != nullptr && capture_material_quad(quad, lookup, g->effects, g->effect_images);
}

void effect_textures() {
    // A new renderer (a level loaded): a new pool.
    if (g->effect_textures_for != g->render.renderer.get()) {
        g->effect_textures.clear();
        g->effect_textures_pending.clear();
        g->effect_textures_to_check = 0;
        g->effect_textures_for = g->render.renderer.get();
    }

    // Pictures read in the background since: the effect textures drawn as the original meanwhile
    // are made again, a few a frame (each is an upload of a big picture to the GPU).
    if (const std::uint64_t ready = renderer::pcsx2_pack::ready_version();
        ready != g->effect_textures_pcsx2_version) {
        g->effect_textures_pcsx2_version = ready;
        g->effect_textures_to_check = g->effect_textures_pending.size();
    }

    for (int remade = 0; remade < 4 && g->effect_textures_to_check > 0; ++remade) {
        --g->effect_textures_to_check;
        g->effect_textures.erase(g->effect_textures_pending.front());
        g->effect_textures_pending.erase(g->effect_textures_pending.begin());
    }

    const renderer::gs::Texa texa{0, false, 0x80};

    for (const State::EffectTextureId& e : g->effect_texture_ids) {
        if (!g->render.renderer || e.effect >= g->effects.size()) {
            continue;
        }

        renderer::EffectQuad& q = g->effects[e.effect];
        const auto at = static_cast<std::size_t>(q.uploads);

        if (q.uploads < 0 || at + 1 >= g->effect_uploads.size()) {
            continue;
        }

        const renderer::ImageUpload& palette = g->effect_uploads[at];
        const renderer::ImageUpload& image = g->effect_uploads[at + 1];

        const std::uint64_t id = e.pixels ^ (e.clut * 0x9E3779B97F4A7C15ull)
                                 ^ (static_cast<std::uint64_t>(image.width) << 48
                                    | static_cast<std::uint64_t>(image.height) << 32);
        std::uint32_t& key = g->effect_textures[id];

        if (key == 0) {
            // As the pool converts the two uploads (convert_upload): the pixels as they lie, the
            // CLUT in CSM1, in the chip's alpha units.
            const std::vector<std::uint32_t> colours =
                renderer::clut_csm1(palette.data, 0x00, 16, 256, texa);
            renderer::Rgba8Image texture = renderer::convert_t8(
                image.data,
                static_cast<int>(image.width),
                static_cast<int>(image.height),
                colours,
                renderer::AlphaScale::Gs
            );
            // An interface texture run notes how it was made (renderer/textures/interface_run.h).
            renderer::interface_run::note_indexed8(
                texture,
                image.data,
                palette.data,
                static_cast<int>(image.width),
                static_cast<int>(image.height),
                texa
            );
            // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md), animated or not.
            renderer::texture_pack::Replacement replaced;
            std::shared_ptr<const renderer::CompressedImage> drawn;

            if (!renderer::texture_pack::replace(texture, {}, &replaced)) {
                // Read in the background when it is not ready: the original is drawn, and the
                // texture is made again once the picture is there.
                bool pending = false;

                if (!pcsx2_picture(texture, image.data, colours, drawn, &pending) && pending) {
                    g->effect_textures_pending.push_back(id);
                }
            }

            const renderer::TextureHandle h = g->render.renderer->textures().add(
                std::move(texture),
                renderer::AlphaScale::Gs,
                std::format("effect {:#x}/{:#x}", image.dbp, palette.dbp)
            );
            g->render.renderer->textures()
                .set_replacement(h, std::move(replaced), e.pixels, e.clut);

            // After set_replacement, which sets the pack's blocks and would clear these.
            if (drawn != nullptr) {
                g->render.renderer->textures().set_drawn_blocks(h, std::move(drawn));
            }

            key = kEffectTextureKey + static_cast<std::uint32_t>(g->effect_textures.size() - 1);
            g->render.renderer->textures().place(key, h);
        }

        // A pack maker's dump groups the textures an effect cycles through (by its quad's slot
        // when it has one, else by where its texels lie).
        if (const auto placed = g->render.renderer->textures().placed(key)) {
            constexpr std::uint64_t kQuadSlot = std::uint64_t{1} << 32;  // ids apart from blocks

            g->render.renderer->textures().watch(q.id != 0 ? q.id | kQuadSlot : image.dbp, *placed);
        }

        q.tbp = key;
        q.cbp = 0;
    }

    // For a capture: the effect quads by where their texture's source was found (effect_quad).
    if (stats::enabled()) {
        stats::gauge("effect quads without texture source", g->effect_sources[0]);
        stats::gauge("effect quads paged this frame", g->effect_sources[1]);
        stats::gauge("effect quads paged before", g->effect_sources[2]);
        // Those drawn with a native material (material_quad), whose state no marker gives.
        const auto native = [](const renderer::EffectQuad& q) {
            return q.native;
        };
        const auto drawn = std::count_if(g->effects.begin(), g->effects.end(), native);

        stats::gauge("effect quads native", static_cast<double>(drawn));
    }

    g->effect_texture_ids.clear();
    g->effect_hashed.clear();
    g->effect_sources = {};
}

void sky_shell(int shell, const float* matrix) {
    if (!g || shell < 0 || shell >= static_cast<int>(g->sky_shells.size())) {
        return;
    }

    std::memcpy(g->sky_shells[static_cast<std::size_t>(shell)].data(), matrix, sizeof(float) * 16);
    g->sky_shell_mask |= 1u << shell;
}

int hud_side() {
    if (!g || !g->window || settings::get().hud != settings::Hud::Edges) {
        return 0;
    }

    int window_width = 0;
    int window_height = 0;

    g->window->drawable_size(window_width, window_height);
    const Box box =
        frame_box(window_width, window_height, picture_aspect(window_width, window_height));

    if (box.height <= 0) {
        return 0;
    }

    // The picture is box.width / box.height wide where the game's is 4:3: each side gained half
    // the difference, in pixels of which the game's picture has 512.
    const float wider =
        static_cast<float>(box.width) / (kTvAspect * static_cast<float>(box.height));

    return wider > 1.0f ? static_cast<int>(256.0f * (wider - 1.0f)) : 0;
}

namespace {
std::atomic<float> g_view_opened{1.0f};  // the game's thread reads it, the frame's writes it
}  // namespace

float view_opened() {
    return g_view_opened.load(std::memory_order_relaxed);
}

void set_view_opened(float opened) {
    g_view_opened.store(std::max(1.0f, opened), std::memory_order_relaxed);
}

float picture_wider() {
    if (!g || !g->window) {
        return 1.0f;
    }

    int window_width = 0;
    int window_height = 0;

    g->window->drawable_size(window_width, window_height);
    const float aspect = picture_aspect(window_width, window_height);
    const Box box = frame_box(window_width, window_height, aspect);

    // As render() widens the frame's horizontal tangent: 1 / picture_scale.
    if (aspect <= kTvAspect || box.width <= 0 || box.height <= 0) {
        return 1.0f;
    }

    return std::max(
        1.0f, static_cast<float>(box.width) / (kTvAspect * static_cast<float>(box.height))
    );
}

void sky_sprite(const std::uint8_t* record, std::uint64_t tex0) {
    std::array<std::uint8_t, 0x20> r;

    std::memcpy(r.data(), record, r.size());
    g->sky_sprites.emplace_back(r, tex0);
}

// The sky sprites as effect quads, as SkySpriteProc draws them with the particle program (ReRAC's
// sky_stars.rs; ISC License, Copyright (c) 2026 ReRAC contributors): around the eye, facing it,
// the half-diagonal size * 832 / depth frame-buffer pixels, turned by the rotation, additive, behind
// everything. Drawn far out along their direction (kSkyDistance, inside the far plane) and scaled to
// match, so the world's depth hides them where it is in front of the sky.
void sky_sprite_quads(const host::GameState& state) {
    constexpr float kSkyDistance = 1900.0f;
    const std::array<float, 3> cam = state.camera_position;
    const std::array<float, 3> fwd = state.forward;
    const std::array<float, 3> right{-state.left[0], -state.left[1], -state.left[2]};
    const std::array<float, 3> down{-state.up[0], -state.up[1], -state.up[2]};
    const float tan_y = state.tan_half_fov_y > 0.0f ? state.tan_half_fov_y : 0.476f;
    std::vector<renderer::EffectQuad> quads;

    quads.reserve(g->sky_sprites.size());

    for (const auto& [r, tex0] : g->sky_sprites) {
        float pos[3];
        float theta;
        float size;
        std::uint32_t rgba;

        std::memcpy(pos, r.data() + 0x10, 12);
        std::memcpy(&theta, r.data() + 8, 4);
        std::memcpy(&size, r.data() + 0x1C, 4);
        std::memcpy(&rgba, r.data() + 4, 4);
        const float len = std::sqrt(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]);
        const float z = pos[0] * fwd[0] + pos[1] * fwd[1] + pos[2] * fwd[2];

        if (!(len > 0.0f) || !(z > 0.0f) || !std::isfinite(size)) {
            continue;
        }

        const float k = kSkyDistance / len;
        const float h = 4.0f * size * tan_y * k;
        const float c = std::cos(theta);
        const float s = std::sin(theta);
        renderer::EffectQuad q{};
        float centre[3];
        float a[3];
        float b[3];

        for (int i = 0; i < 3; ++i) {
            centre[i] = cam[i] + pos[i] * k;
            a[i] = (c * right[i] + 1.0625f * s * down[i]) * h;
            b[i] = (-s * right[i] + 1.0625f * c * down[i]) * h;
        }

        for (int i = 0; i < 3; ++i) {
            q.corner[0][i] = centre[i] + a[i];
            q.corner[1][i] = centre[i] + b[i];
            q.corner[2][i] = centre[i] - b[i];
            q.corner[3][i] = centre[i] - a[i];
        }

        for (std::uint32_t& col : q.rgba) {
            col = rgba;
        }

        const float st[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        std::memcpy(q.st, st, sizeof(st));
        (void)tex0;
        q.tex0 = 1ull << 34;  // TCC, MODULATE; the texture is the sky's own (kSkyTextureKey)
        q.tbp = kSkyTextureKey + r[2];
        q.cbp = 0;
        q.clamp = 5;
        q.tex1 = 0xFF9000000120ull;
        q.alpha = r[3];
        quads.push_back(q);
    }

    if (!quads.empty()) {
        std::stable_sort(
            quads.begin(),
            quads.end(),
            [](const renderer::EffectQuad& a, const renderer::EffectQuad& b) {
                if (a.tbp != b.tbp) {
                    return a.tbp < b.tbp;
                }
                return a.alpha < b.alpha;
            }
        );
        g->effects.insert(g->effects.begin(), quads.begin(), quads.end());
    }

    g->sky_sprites.clear();
}

void particle(
    std::span<const std::uint8_t> ram,
    const std::uint8_t* record,
    std::uint32_t pixels,
    std::uint32_t clut,
    int log2_side,
    std::uint32_t id
) {
    State::Particle p;

    std::memcpy(p.record.data(), record, p.record.size());
    p.id = id;

    // Its record's game address, for a weapon's look on the particles its shots make
    // (mods::particle_look, interface 1.29).
    if (record >= ram.data() && record + p.record.size() <= ram.data() + ram.size()) {
        p.address = static_cast<std::uint32_t>(record - ram.data());
    }

    p.attachment = g->render.profile->particle_attachment(p.record);
    // In game memory: 32 MiB, or more for a level mounted in expanded memory.
    p.pixels = pixels & (openrac_guest_ram_size - 1);
    p.clut = clut & (openrac_guest_ram_size - 1);
    p.log2_side = log2_side;
    g->particles.push_back(p);
}

namespace {

// A particle texture's pool key: its PSMT8 pixels, 1 << log2_side a side and its 16 x 16 CSM1 palette (both in game
// memory) decoded to RGBA once, in the chip's alpha units (0x80 = opaque), and placed at a key of its
// own, kept while the renderer lives. Earlier the pixels and palette went through the pool as
// uploads at keys handed out per frame in pool order: a key named one texture this frame and
// another the next, and the conversions the pool kept mixed them up (the nanotech crates' orbs as
// white squares). 0 when the addresses are not in memory.
// Refactor note: effect textures without a source in game memory (effect_quad) still go through
// the pool at their GS blocks.
std::uint32_t particle_texture(
    std::span<const std::uint8_t> ram, std::uint32_t pixels, std::uint32_t clut, int log2_side
) {
    constexpr std::uint32_t kParticleTextureKey = 0x30000;  // past the sky's (kSkyTextureKey)
    const std::size_t kSide = std::size_t{1} << log2_side;

    if (!g->render.renderer || pixels == 0 || clut == 0 || pixels + kSide * kSide > ram.size()
        || clut + 1024 > ram.size()) {
        return 0;
    }

    if (g->particle_textures_for
        != g->render.renderer.get()) {  // a new renderer (a level loaded): a new pool
        g->particle_textures.clear();
        g->particle_textures_for = g->render.renderer.get();
    }

    const std::span<const std::uint8_t> indices = ram.subspan(pixels, kSide * kSide);
    const std::span<const std::uint8_t> colours = ram.subspan(clut, 1024);

    const std::uint64_t id =
        renderer::hash_bytes(indices.data(), indices.size())
        ^ (renderer::hash_bytes(colours.data(), colours.size()) * 0x9E3779B97F4A7C15ull);

    if (const auto found = g->particle_textures.find(id); found != g->particle_textures.end()) {
        return found->second;
    }

    const renderer::gs::Texa texa{0, false, 0x80};
    const std::vector<std::uint32_t> palette = renderer::clut_csm1(colours, 0x00, 16, 256, texa);

    renderer::Rgba8Image image =
        renderer::convert_t8(indices, kSide, kSide, palette, renderer::AlphaScale::Gs);
    // An interface texture run notes how it was made (renderer/textures/interface_run.h).
    renderer::interface_run::note_indexed8(
        image, indices, colours, static_cast<int>(kSide), static_cast<int>(kSide), texa
    );
    // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md), animated or not.
    renderer::texture_pack::Replacement replaced;
    std::shared_ptr<const renderer::CompressedImage> drawn;

    if (!renderer::texture_pack::replace(image, {}, &replaced)) {
        pcsx2_picture(image, indices, palette, drawn, nullptr);
    }

    const renderer::TextureHandle h = g->render.renderer->textures().add(
        std::move(image),
        renderer::AlphaScale::Gs,
        std::format("particle {:#x}/{:#x}", pixels, clut)
    );
    g->render.renderer->textures().set_replacement(h, std::move(replaced));

    // After set_replacement, which sets the pack's blocks and would clear these.
    if (drawn != nullptr) {
        g->render.renderer->textures().set_drawn_blocks(h, std::move(drawn));
    }

    const std::uint32_t key =
        kParticleTextureKey + static_cast<std::uint32_t>(g->particle_textures.size());
    g->render.renderer->textures().place(key, h);
    g->particle_textures.emplace(id, key);

    return key;
}

// The update a particle record's type byte picks (GameProfile::particle_updates): its address and
// name, "?" for a game without the table.
std::string particle_update(std::span<const std::uint8_t> ram, unsigned type) {
    const gaddr table = g->render.profile->particle_updates();

    if (table == 0) {
        return "?";
    }

    const gaddr at = (OPENRAC_DATA(table) + 4u * type) & 0x01FFFFFFu;

    if (at + 4 > ram.size()) {
        return "?";
    }

    std::uint32_t fn;

    std::memcpy(&fn, ram.data() + at, 4);
    const char* name = openrac_guest_function_name(fn);

    return std::format("{:#x} {}", fn, name != nullptr ? name : "(no C)");
}

// A particle record's depth along the view, as particle_quads culls and fades it by: z from the
// camera to its position (`centre`; a ribbon's, kind 3, the middle of its two ends), and z and the
// record's near and far in 1/4096 units. Outside near to far it is not drawn.
struct ParticleDepth {
    std::array<float, 3> centre;
    float z;
    int z12, near12, far12;

    bool beyond() const { return z12 <= near12 || z12 >= far12; }
};

ParticleDepth particle_depth(const std::uint8_t* r, const host::GameState& state) {
    float p1[3], p2[3];
    std::memcpy(p1, r + 0x10, sizeof(p1));
    std::memcpy(p2, r + 0x20, sizeof(p2));
    std::array<float, 3> centre = {p1[0], p1[1], p1[2]};

    if ((r[1] & 3) == 3) {
        for (int i = 0; i < 3; ++i) {
            centre[i] = (p1[i] + p2[i]) * 0.5f;
        }
    }

    const std::array<float, 3>& cam = state.camera_position;
    const std::array<float, 3>& fwd = state.forward;

    const float z = (centre[0] - cam[0]) * fwd[0] + (centre[1] - cam[1]) * fwd[1]
                    + (centre[2] - cam[2]) * fwd[2];
    return {
        centre,
        z,
        static_cast<int>(z * 4096.0f),
        (r[9] & 0xF) << 10,
        std::min((r[9] >> 4) << 17, 0x1F4000)
    };
}

// Developer tools, for a diagnostics recording: the frame's particles by type, each type with the
// update its record's type byte picks (GameProfile::particle_updates) and how many of them are not
// drawn, and the records within 6 units of Ratchet, whole, in hex.
void note_particles(std::span<const std::uint8_t> ram, const host::GameState& state) {
    const host::LiveMoby* hero = nullptr;

    for (const host::LiveMoby& m : state.mobys) {
        if (m.class_id == 0) {
            hero = &m;
            break;
        }
    }

    const auto callback = [&](unsigned type) {
        return particle_update(ram, type);
    };
    constexpr float kNear = 6.0f;
    std::array<int, 256> counts{};
    // Per type, those particle_quads leaves out: lines (kind 2) that are not drawn here, those
    // without a texture, and those outside the record's near and far depth.
    std::array<int, 256> lines{}, untextured{}, beyond{};
    std::string near;
    int listed = 0;

    for (const State::Particle& p : g->particles) {
        const std::uint8_t* r = p.record.data();

        ++counts[r[0]];

        if ((r[1] & 3) == 2) {
            ++lines[r[0]];
        } else if (p.pixels == 0 || p.clut == 0) {
            ++untextured[r[0]];
        } else if (particle_depth(r, state).beyond()) {
            ++beyond[r[0]];
        }

        if (hero == nullptr || listed >= 40) {
            continue;
        }

        float pos[3];

        std::memcpy(pos, r + 0x10, sizeof(pos));
        const float dx = pos[0] - hero->matrix[12], dy = pos[1] - hero->matrix[13],
                    dz = pos[2] - hero->matrix[14];

        if (!(dx * dx + dy * dy + dz * dz < kNear * kNear)) {
            continue;
        }

        std::string hex;

        for (std::size_t i = 0; i < p.record.size(); ++i) {
            hex += std::format("{:02x}", r[i]);
        }

        near += std::format(
            "{}{{\"type\":{},\"pixels\":\"{:x}\",\"clut\":\"{:x}\",\"record\":\"{}\"}}",
            listed ? "," : "",
            r[0],
            p.pixels,
            p.clut,
            hex
        );
        ++listed;
    }

    std::string out = "{\"types\":[";
    bool first = true;

    for (unsigned t = 0; t < counts.size(); ++t) {
        if (counts[t] == 0) {
            continue;
        }

        out += std::format(
            "{}{{\"type\":{},\"count\":{},\"lines\":{},\"untextured\":{},\"beyond\":{},"
            "\"update\":\"{}\"}}",
            first ? "" : ",",
            t,
            counts[t],
            lines[t],
            untextured[t],
            beyond[t],
            callback(t)
        );
        first = false;
    }

    out += "],\"near\":[" + near + "]}";
    effects_dump::particles(std::move(out));
}

}  // namespace

// The frame's particles as effect quads, as the game's VU1 sprite program draws them (ReRAC's
// particle notes, docs/plan/particles.md section 7; ISC License, Copyright (c) 2026 ReRAC
// contributors): culled and faded by depth (the record's near and far, at most 500 units), back to
// front; a sprite faces the camera, its half-diagonal size / 210000 units (y scaled by 1.0625 as the
// game does on screen), turned by its rotation byte; a flat quad lies in the world's XY plane; a
// ribbon joins its two ends across the view; a line (kind 2) is an untextured one-pixel strip
// between its two ends, drawn with the colours of its records.
void particle_quads(std::span<const std::uint8_t> ram, const host::GameState& state) {
    const auto f32 = [](const std::uint8_t* b) {
        float v;
        std::memcpy(&v, b, 4);
        return v;
    };
    const auto u32 = [](const std::uint8_t* b) {
        std::uint32_t v;
        std::memcpy(&v, b, 4);
        return v;
    };
    const std::array<float, 3> cam = state.camera_position;
    const std::array<float, 3> right{-state.left[0], -state.left[1], -state.left[2]};
    const std::array<float, 3> down{-state.up[0], -state.up[1], -state.up[2]};

    struct Item {
        float depth;
        renderer::EffectQuad quad;
    };

    std::vector<Item> items;
    // RAM cannot change during extraction. Resolve each visible address pair once,
    // retaining the content cache in particle_texture across passes/animation.
    game::ParticleTextureCache texture_cache;

    static const bool& texture_reference = stats::probe(
        "OPENRAC_VK_PARTICLE_TEXTURE_REUSE_OFF",
        "Reference: hash the texture of every visible particle"
    );
    const bool reuse_textures = gl::is_vulkan() && !texture_reference;
    std::uint64_t texture_resolves = 0;
    int texture_side = 0;  // log2, of the particle being resolved

    const auto resolve_texture = [&](std::uint32_t pixels, std::uint32_t palette) {
        ++texture_resolves;
        return particle_texture(ram, pixels, palette, texture_side);
    };

    if (effects_dump::armed()) {
        note_particles(ram, state);
    }

    // The mobys a mod draws as energy (interface 1.25): the particles tied to them take its colour.
    const auto energy_mobys = mods::energy_materials();
    // The particles a weapon's shots made, detached ones too, in its look (interface 1.29).
    const auto particle_looks = mods::particle_looks();

    const auto energy_of = [&](const State::Particle& p) -> std::optional<energy::Look> {
        if (!particle_looks.empty() && p.address != 0) {
            const auto found = particle_looks.find(p.address);

            if (found != particle_looks.end()) {
                if (const auto energy =
                        energy::look_of(found->second.material, found->second.rgb)) {
                    return energy;
                }
            }
        }

        if (energy_mobys.empty()) {
            return std::nullopt;
        }

        const auto owners = g->render.profile->particle_owners(p.record);

        for (const std::uint32_t owner : {p.attachment, owners[0], owners[1]}) {
            const auto found = owner != 0 ? energy_mobys.find(owner) : energy_mobys.end();

            if (found != energy_mobys.end()) {
                return energy::look_of(found->second.material, found->second.rgb);
            }
        }

        return std::nullopt;
    };
    const bool covering = draw_coverage::armed();
    // particle_update's, by type, for OPENRAC_DRAW_COVERAGE.
    std::vector<std::string> updates(covering ? 256 : 0);

    const auto cover = [&](const std::uint8_t* r, std::string_view reason) {
        if (covering) {
            if (updates[r[0]].empty()) {
                updates[r[0]] = particle_update(ram, r[0]);
            }

            draw_coverage::particle(r[0], reason, updates[r[0]]);
        }
    };

    for (const State::Particle& p : g->particles) {
        const std::uint8_t* r = p.record.data();
        const int kind = r[1] & 3;

        if (kind != 2 && (p.pixels == 0 || p.clut == 0)) {
            cover(r, "untextured");
            continue;
        }

        if (kind == 2) {
            // An untextured line (docs/engine/systems/PARTICLES.md section 5): colour 1 at end 1
            // (+0x04, alpha included), colour 2 at end 2 (RGB at +0x0C; the spawner writes no alpha
            // there, so end 2 takes colour 1's alpha), ends at +0x10 and +0x20, one pixel wide.
            const std::array<float, 3> a{f32(r + 0x10), f32(r + 0x14), f32(r + 0x18)};
            const std::array<float, 3> b{f32(r + 0x20), f32(r + 0x24), f32(r + 0x28)};
            const std::array<float, 3>& fwd = state.forward;

            const auto forward = [&](const std::array<float, 3>& v) {
                return (v[0] - cam[0]) * fwd[0] + (v[1] - cam[1]) * fwd[1]
                       + (v[2] - cam[2]) * fwd[2];
            };
            const float za = forward(a), zb = forward(b);

            // Culled by its two ends against the global far (500 units), not by the near and far
            // nibbles of byte 0x09, which lines do not use.
            if (za > 500.0f && zb > 500.0f) {
                cover(r, "beyond");
                continue;
            }

            cover(r, "");
            // The fade of the record (pass 2), at the first end; never negative (a line at or
            // inside its near is not drawn).
            const ParticleDepth depth = particle_depth(r, state);

            const int fade = std::max(
                0, std::min({(depth.far12 - depth.z12) >> 4, depth.z12 - depth.near12, 0x1000})
            );
            const auto faded = [fade](std::uint32_t c) {
                return (c & 0x00FFFFFFu)
                       | (((c >> 24) * static_cast<std::uint32_t>(fade) >> 12) << 24);
            };
            const std::uint32_t c1 = faded(u32(r + 4));
            const std::uint32_t c2 = (c1 & 0xFF000000u) | (u32(r + 0xC) & 0x00FFFFFFu);
            // One screen pixel is z / 406.35 world units at depth z (the scale of the sprites
            // above: half-diagonal = 406.35 * size / 210000 / (z + 0.5) pixels); the half width is
            // half a pixel at each end.
            const float w1 = 0.5f * std::max(za, 0.0f) / 406.35f;
            const float w2 = 0.5f * std::max(zb, 0.0f) / 406.35f;
            // The line's width runs across the view: the normal of the line and the view ray.
            const std::array<float, 3> e{b[0] - a[0], b[1] - a[1], b[2] - a[2]};

            const std::array<float, 3> m{
                0.5f * (a[0] + b[0]) - cam[0],
                0.5f * (a[1] + b[1]) - cam[1],
                0.5f * (a[2] + b[2]) - cam[2]
            };
            std::array<float, 3> n{
                e[1] * m[2] - e[2] * m[1], e[2] * m[0] - e[0] * m[2], e[0] * m[1] - e[1] * m[0]
            };
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

            if (len <= 0.0f) {
                continue;
            }

            for (float& v : n) {
                v /= len;
            }

            renderer::EffectQuad q{};

            for (int i = 0; i < 3; ++i) {
                q.corner[0][i] = a[i] + n[i] * w1;
                q.corner[1][i] = a[i] - n[i] * w1;
                q.corner[2][i] = b[i] + n[i] * w2;
                q.corner[3][i] = b[i] - n[i] * w2;
            }

            q.rgba[0] = q.rgba[1] = c1;
            q.rgba[2] = q.rgba[3] = c2;
            const float st[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
            std::memcpy(q.st, st, sizeof(st));
            q.clamp = 5;
            q.tex1 = 0xFF9000000120ull;
            q.alpha = r[3];
            q.id = p.id;
            q.rigid = false;
            q.untextured = true;
            items.push_back({za, q});
            continue;
        }

        std::array<float, 3> p1{f32(r + 0x10), f32(r + 0x14), f32(r + 0x18)};
        std::array<float, 3> p2{f32(r + 0x20), f32(r + 0x24), f32(r + 0x28)};
        const ParticleDepth depth = particle_depth(r, state);

        if (depth.beyond()) {
            cover(r, "beyond");
            continue;
        }

        cover(r, "");
        const float z = depth.z;

        const int fade =
            std::min({(depth.far12 - depth.z12) >> 4, depth.z12 - depth.near12, 0x1000});
        const auto faded = [fade](std::uint32_t c) {
            return (c & 0x00FFFFFFu) | (((c >> 24) * static_cast<std::uint32_t>(fade) >> 12) << 24);
        };
        renderer::EffectQuad q{};
        const std::uint32_t c1 = faded(u32(r + 4));

        for (std::uint32_t& c : q.rgba) {
            c = c1;
        }

        const float st[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        std::memcpy(q.st, st, sizeof(st));
        const float theta = static_cast<float>(r[8]) * 6.2831853f / 256.0f;
        const float c = std::cos(theta);
        const float s = std::sin(theta);

        if (kind == 0) {
            const float h = f32(r + 0xC) / 210000.0f * (z / (z + 0.5f));
            float a[3];
            float b[3];

            for (int i = 0; i < 3; ++i) {
                a[i] = (c * right[i] + 1.0625f * s * down[i]) * h;
                b[i] = (-s * right[i] + 1.0625f * c * down[i]) * h;
            }

            for (int i = 0; i < 3; ++i) {
                q.corner[0][i] = p1[i] + a[i];
                q.corner[1][i] = p1[i] + b[i];
                q.corner[2][i] = p1[i] - b[i];
                q.corner[3][i] = p1[i] - a[i];
            }
        } else if (kind == 1) {
            const float h = f32(r + 0xC) / 420000.0f;

            const float d[4][2] = {{c, s}, {-s, c}, {s, -c}, {-c, -s}};

            for (int k = 0; k < 4; ++k) {
                q.corner[k][0] = p1[0] + d[k][0] * h;
                q.corner[k][1] = p1[1] + d[k][1] * h;
                q.corner[k][2] = p1[2];
            }
        } else {
            const float w1 = f32(r + 0x1C);
            const float k2 = f32(r + 0x2C);
            const float e[3] = {p2[0] - p1[0], p2[1] - p1[1], p2[2] - p1[2]};

            const float m[3] =
                {depth.centre[0] - cam[0], depth.centre[1] - cam[1], depth.centre[2] - cam[2]};
            float n[3] =
                {e[1] * m[2] - e[2] * m[1], e[2] * m[0] - e[0] * m[2], e[0] * m[1] - e[1] * m[0]};
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

            if (len <= 0.0f) {
                continue;
            }

            for (float& v : n) {
                v /= len;
            }

            for (int i = 0; i < 3; ++i) {
                q.corner[0][i] = p1[i] + n[i] * w1;
                q.corner[1][i] = p1[i] - n[i] * w1;
                q.corner[2][i] = p2[i] + n[i] * w1 * k2;
                q.corner[3][i] = p2[i] - n[i] * w1 * k2;
            }

            const std::uint32_t c2 = faded(u32(r + 0xC));

            q.rgba[2] = c2;
            q.rgba[3] = c2;
        }

        // Its texture: 32 x 32 PSMT8 with a 256-colour CSM1 palette, decoded here and kept in the pool
        // at a key of its own (particle_texture).
        texture_side = p.log2_side;
        q.tbp = reuse_textures ? texture_cache.resolve(p.pixels, p.clut, resolve_texture)
                               : resolve_texture(p.pixels, p.clut);
        q.cbp = 0;

        if (q.tbp == 0) {
            continue;
        }

        q.tex0 = 1ull << 34;  // TCC, MODULATE; the texture is the one placed at q.tbp
        q.clamp = 5;
        q.tex1 = 0xFF9000000120ull;
        q.alpha = r[3];
        q.id = p.id;
        q.attachment = p.attachment;
        q.rigid = kind != 3;

        // Made by a moby a mod draws as energy: in its colour, a sprite or flat quad larger.
        if (const auto look = energy_of(p)) {
            energy::apply(q, *look, kind != 3);
        }

        items.push_back({z, q});
    }

    stats::gauge("particle texture resolves", double(texture_resolves));
    stats::gauge("particle texture reuse", reuse_textures ? 1 : 0);
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.depth > b.depth;
    });

    for (const Item& it : items) {
        g->effects.push_back(it.quad);
    }

    g->particles.clear();
    g->sky_sprites.clear();
}

void moby_colour(std::uint32_t object, unsigned colour, int level) {
    if (!g) {
        return;
    }

    g->scripted_moby_colours.set(level, object, colour);
}

renderer::UiQuad ui_quad_record(const openrac_game_ui_rect& quad) {
    renderer::UiQuad q;

    for (int i = 0; i < 4; ++i) {
        q.x[i] = quad.x[i];
        q.y[i] = quad.y[i];
        q.u[i] = quad.u[i];
        q.v[i] = quad.v[i];
        q.corners[i] = quad.corners[i];
    }

    q.clamp = quad.clamp;
    q.z = quad.z;
    q.rgba = mods::sprite_tint() == UINT32_MAX
                 ? quad.rgba
                 : (quad.rgba & 0xFF000000u) | (mods::sprite_tint() & 0xFFFFFFu);
    q.tex0 = quad.tex0;
    q.flags = quad.flags;

    return q;
}

int ui_quad(const openrac_game_ui_rect& quad) {
    // The 2D layer's quads are drawn natively (on the way off the GS packets); OPENRAC_UI_REPLAY
    // replays the game's packets instead, for comparing.
    static const bool native = !env::flag(env::Var::UiReplay);

    if (!g || !native || g->ui_quads.size() >= 0xFFFFFFu) {  // the marker's index is 24 bits
        return -1;
    }

    g->ui_quads.push_back(ui_quad_record(quad));

    return static_cast<int>((g->ui_quads.size() - 1) | (g->ui_generation & 0x3F) << 24);
}

namespace {
// Borrows authoring state only while the window thread has exclusive scene ownership.
enhanced::MaterialRuntime* editable_materials(std::string& error) {
    if (!g || render_pending()) {
        error = "render worker is busy; retry after it completes";
        return nullptr;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    if (!lighting) {
        error = "enhanced material renderer unavailable";
        return nullptr;
    }

    error.clear();

    return &lighting->materials();
}

// Translates the material module's error contract for the existing frontend UI interface.
bool material_edit_result(const Result<void>& result, std::string& error) {
    if (!result) {
        error = result.error().message;
        return false;
    }

    error.clear();

    return true;
}
}  // namespace

std::shared_ptr<const enhanced::MaterialEditor> material_editor() {
    // The immutable snapshot is acquired only after the scene ownership handoff.
    if (!g || render_pending()) {
        return {};
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    return lighting ? lighting->materials().editor() : nullptr;
}

bool assign_material(
    std::span<const std::size_t> bindings,
    const std::string& material,
    materials::Properties definition,
    std::string& error
) {
    auto* editor = editable_materials(error);

    return editor
           && material_edit_result(
               editor->assign(bindings, material, std::move(definition)), error
           );
}

bool make_material_unique(std::span<const std::size_t> bindings, std::string& error) {
    auto* editor = editable_materials(error);

    if (!editor) {
        return false;
    }

    const auto result = editor->make_unique(bindings);

    if (!result) {
        error = result.error().message;
        return false;
    }

    error.clear();

    return true;
}

bool clear_material_slots(std::span<const std::size_t> bindings, std::string& error) {
    auto* editor = editable_materials(error);

    return editor && material_edit_result(editor->clear_slots(bindings), error);
}

bool patch_material_preset(
    const std::string& preset, std::string key, materials::Value value, std::string& error
) {
    auto* editor = editable_materials(error);

    return editor
           && material_edit_result(
               editor->patch_preset(preset, std::move(key), std::move(value)), error
           );
}

bool undo_material_preset(const std::string& preset, const std::string& key, std::string& error) {
    auto* editor = editable_materials(error);

    return editor && material_edit_result(editor->undo_preset(preset, key), error);
}

bool save_materials(std::string& error) {
    auto* editor = editable_materials(error);

    return editor && material_edit_result(editor->save(), error);
}

void reset_materials() {
    if (!g || render_pending()) {
        return;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    if (lighting) {
        lighting->materials().reset();
    }
}

enhanced::FoliageControls foliage_controls() {
    // No UI may access a scene still owned by the render worker.
    if (!g || render_pending()) {
        return {};
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    return lighting ? lighting->foliage_materials().controls() : enhanced::FoliageControls{};
}

bool set_foliage_controls(const enhanced::FoliageControls& controls, std::string& error) {
    // The window thread edits material caches only with exclusive scene ownership.
    if (!g || render_pending()) {
        error = "foliage renderer unavailable";
        return false;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    if (!lighting) {
        error = "enhanced foliage renderer unavailable";
        return false;
    }

    const auto result = lighting->foliage_materials().set_controls(controls);

    if (!result) {
        error = result.error().message;
        return false;
    }

    return true;
}

void reset_foliage_controls() {
    // Reset uses the same render-worker handoff as an ordinary edit.
    if (!g || render_pending()) {
        return;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    if (lighting) {
        lighting->foliage_materials().reset_controls();
    }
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
            && enhanced::water_available();

        if (available && frontend::g->loaded == 11 && enhanced::ocean_replaces_horizon()) {
            return 2;
        }
        return int(available);
    });
}

extern "C" int openrac_game_special_available(int item) {
    return openrac::frontend::g && openrac::frontend::g->special_pickup_clips.contains(item);
}
