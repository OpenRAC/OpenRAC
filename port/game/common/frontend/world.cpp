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
#include <string_view>
#include <unordered_map>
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
#include "enhanced/viewer/probe_lighting.h"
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
#include "renderer/textures/original_texture_cache.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture.h"
#include "renderer/textures/texture_pack.h"
#include "renderer/textures/texture_pool.h"
#include "scene/camera_walls.h"
#include "scene/gold_case_preview.h"
#include "scene/level.h"
#include "scene/level_renderer.h"
#include "scene/pickup_preview.h"
#include "scene/visual_model.h"
#include "settings.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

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
// Where the sky's textures are placed in the texture pool, past the GS's 14-bit blocks.
constexpr std::uint32_t kSkyTextureKey = 0x20000;
// Where the effect quads' textures are placed (effect_textures), past the particles' (0x30000).
constexpr std::uint32_t kEffectTextureKey = 0x40000;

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
    if (gl::enhanced_rendering_available() && !lighting::probe_root().empty()) {
        sources.original_texture_cache = lighting::probe_root() / sources.dir.filename()
                                         / renderer::original_texture_cache::kDirectory;
    }
#endif

    // The profile prepares the geometry only for the enhanced renderer.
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

// A PCSX2 pack's picture of an effect's or a particle's indexed texture of `image`'s size, drawn
// in place of the image (TexturePool::set_drawn), which keeps the game's texels. Read in the
// background: empty, with `pending` set, until it is ready (pcsx2_pack::find_drawn).
renderer::pcsx2_pack::Picture pcsx2_picture(
    const renderer::Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    bool& pending
) {
    const auto tex0 = renderer::pcsx2_pack::indexed8_tex0(image.width, image.height, false);

    // A size PCSX2 never names, or no pack.
    if (!tex0) {
        return {};
    }

    return renderer::pcsx2_pack::find_drawn(
        *tex0, indices, palette, renderer::AlphaScale::Gs, &pending
    );
}

// The packs' picture of an effect's or a particle's texture `image` (indexed by `indices` and
// `palette`), looked up as make_effect_texture and make_particle_texture do: a texture pack's wins
// and replaces the image (`replaced`); else a PCSX2 pack's, returned to draw in its place. Pictures
// not read yet are read in the background: `waiting` is set, and the original is drawn until then.
renderer::pcsx2_pack::Picture pack_picture(
    renderer::Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    renderer::texture_pack::Replacement& replaced,
    bool& waiting
) {
    // A texture pack's picture wins; one still being read is waited for, not a PCSX2 pack's.
    if (renderer::texture_pack::replace(image, {.later = true}, &replaced) || replaced.queued) {
        waiting = replaced.queued;
        return {};
    }

    bool pending = false;
    auto picture = pcsx2_picture(image, indices, palette, pending);

    waiting = pending && !picture;

    return picture;
}

// Forgets, kRemakesPerFrame a frame at most, the textures of `made` listed in `waits` once a
// pack's picture has arrived since the last check: the next use makes each again, with its picture
// if it is there, else listed again.
void forget_arrived(
    State::PackWaits& waits, std::unordered_map<std::uint64_t, std::uint32_t>& made
) {
    // Each texture made again is a picture's upload to the GPU: a few a frame.
    constexpr int kRemakesPerFrame = 4;
    const std::uint64_t ready = renderer::pcsx2_pack::ready_version();
    const std::uint64_t kept = renderer::texture_pack::kept_version();

    // Pictures arrived since the last check: every texture waiting then is made again.
    if (ready != waits.pcsx2_version || kept != waits.kept_version) {
        waits.pcsx2_version = ready;
        waits.kept_version = kept;
        waits.to_check = waits.ids.size();
    }

    // The oldest first.
    for (int remade = 0; remade < kRemakesPerFrame && waits.to_check > 0; ++remade) {
        --waits.to_check;
        made.erase(waits.ids.front());
        waits.ids.erase(waits.ids.begin());
    }
}

// Marks renderer initialisation without changing the existing caller's fallback handling.
void init_level_renderer(int level, std::string& error) {
    crash::level_breadcrumb("level renderer init", level);
    const bool ready = g->render.renderer->init(error);

    crash::level_breadcrumb(ready ? "level renderer ready" : "level renderer init failed", level);
}

// Whether the sky's sprites go with the world's effects, over every shell (a reference switch).
bool sky_sprite_order_off() {
    static const bool& off = stats::probe(
        "OPENRAC_SKY_SPRITE_ORDER_OFF",
        "Reference: the sky's sprites drawn with the world's effects, over every sky shell"
    );

    return off;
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

    // No scenery expected and none found: the 2D path alone, with nothing to report.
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
                std::make_unique<renderer::DirectRenderer>(
                    "hud",
                    renderer::Bucket::Hud,
                    renderer::DirectConfig{},
                    renderer::DirectRenderer::Input::Vif
                ),
                error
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

    // An Android system that closes the game leaves no report: the log says how close it was.
    renderer::pcsx2_pack::log_memory();

    g->prop_scene_ready = true;
    // The level's renderers, in drawing order, on the graphics thread.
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
        // Build shader work from earlier runs now, behind the loading screen (docs/port/RENDER_PERF.md).
        crash::level_breadcrumb("level pipelines", wanted);
#if defined(OPENRAC_VULKAN)
        // Vulkan builds the pipelines; on the main thread it pumps events while it waits.
        if (gl::is_vulkan()) {
            vkgl::finish_pipelines(SDL_IsMainThread() ? platform::pump_events : nullptr);
        }
#endif
        renderer::gl_warmup::warm();
        crash::level_breadcrumb("level load finished", wanted);
    });
    log::info("drawing level {} natively ({} models)", wanted, g->render.level.models.size());
}

namespace {

// Returns the meshes props asked for (mods::prop_meshes) that were never read and never failed.
std::vector<std::filesystem::path> untried_prop_meshes() {
    // Whether `mesh` was read already, or failed already.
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

    // The meshes asked for that were never tried.
    for (std::filesystem::path& mesh : mods::prop_meshes()) {
        // A mesh read or failed already is not read again.
        if (!held(mesh)) {
            wanted.push_back(std::move(mesh));
        }
    }

    return wanted;
}

// Reads each mesh of `wanted` into the level; a mesh that fails takes back what it appended and is
// noted as failed.
void read_prop_meshes(const std::vector<std::filesystem::path>& wanted) {
    // Each new mesh is read into the level; a failure takes back what it appended.
    for (const std::filesystem::path& mesh : wanted) {
        // A mesh that cannot be read leaves its props undrawn; what it appended before it failed
        // (the vertices, indices) is taken back.
        const std::size_t vertices = g->render.level.vertices.size();
        const std::size_t indices = g->render.level.indices.size();
        std::string why;

        // A reader that throws counts as a mesh that cannot be read.
        try {
            // A mesh that reads is kept and the next one is read.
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
}

}  // namespace

// Adds the meshes props have asked for since the last call (mods::prop_meshes) to the level and
// the scene that are up, instead of reading the level again as a change of the list once did
// (0.9 to 2 s a new mesh on a PAL level 1). Called by use_world after use_level, so with the
// frame's render job finished (frame() starts with finish_render): nothing reads the scene or
// the level while models are added to them, and no model changes its index, because models are
// only ever added at the end (LevelScene::add_loaded_models). The instances and poses a frame
// in flight kept name models by index, which stay what they were.
void load_prop_meshes() {
    // No program, or no scene up to add to.
    if (!g || !g->prop_scene_ready) {
        return;
    }

    const unsigned generation = mods::prop_meshes_generation();

    // No mesh asked for since the last call.
    if (generation == g->prop_generation) {
        return;
    }

    g->prop_generation = generation;
    const std::vector<std::filesystem::path> wanted = untried_prop_meshes();

    // Every mesh asked for was tried already.
    if (wanted.empty()) {
        return;
    }

    const auto started = std::chrono::steady_clock::now();
    const std::size_t before = g->prop_models.size();

    g->render.scene.align_models(g->render.level);

    read_prop_meshes(wanted);

    std::string error;
    bool added = false;

    // The new models go to the GPU on the graphics thread.
    run_graphics([&] {
        added = g->render.scene
                    .add_loaded_models(g->render.level, g->render.renderer->textures(), error);
    });

    // The scene refused the new models.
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
    g->effect_uploads.clear();
    g->effect_images.clear();
    g->sky_shell_mask = 0;
    g->sky_shells_under_sprites = 0;
    g->sky_sprites.clear();
    g->particles.clear();
    g->particle_textures.clear();
    g->particle_textures_for = nullptr;
    g->particle_waits = {};
    g->particle_keys = 0;
    g->effect_textures.clear();
    g->effect_texture_keys = 0;
    g->effect_waits = {};
    g->effect_textures_for = nullptr;
    g->effect_texture_ids.clear();
    g->effect_hashed.clear();
    g->ui_quads.clear();
    g->ui_kept = {};
    g->ui_generation = 0;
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

    g->render.view_targets.clear();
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

namespace {

// An effect quad's paging record: where its 8-bit texels and 256-colour CLUT lie in RAM, and the
// texture's size.
struct PagingRecord {
    std::uint32_t pixels;  // The texels' address.
    std::uint32_t clut;    // The CLUT's address.
    std::uint32_t width;   // The texture's width in texels.
    std::uint32_t height;  // The texture's height in texels.
};

// The effect quad the game describes in `quad`, its texture at TEX0's blocks.
renderer::EffectQuad effect_quad_of(const openrac_game_quad& quad) {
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
    q.owners = {quad.owner, 0};
    // TEX0's TBP0 (bits 0-13) and CBP (bits 37-50) (documented).
    q.tbp = static_cast<std::uint32_t>(quad.tex0 & 0x3FFF);
    q.cbp = static_cast<std::uint32_t>((quad.tex0 >> 37) & 0x3FFF);

    return q;
}

// The CLUT at `clut` in `ram` as an upload to block `cbp`: a 16 by 16 image of 32-bit colours,
// one 64-pixel buffer wide.
renderer::ImageUpload clut_upload(
    std::span<const std::uint8_t> ram, std::uint32_t clut, std::uint32_t cbp
) {
    renderer::ImageUpload palette;

    palette.dbp = cbp;
    palette.dbw = 1;
    palette.dpsm = 0x00;  // PSMCT32
    palette.width = 16;
    palette.height = 16;
    palette.data.assign(ram.data() + clut, ram.data() + clut + 1024);

    return palette;
}

// The 8-bit texels of `paging` in `ram` as an upload to block `tbp`.
renderer::ImageUpload texel_upload(
    std::span<const std::uint8_t> ram, const PagingRecord& paging, std::uint32_t tbp
) {
    renderer::ImageUpload image;

    // The buffer width is in units of 64 pixels, at least one.
    image.dbp = tbp;
    image.dbw = std::max<std::uint32_t>(1, paging.width / 64);
    image.dpsm = 0x13;  // PSMT8
    image.width = paging.width;
    image.height = paging.height;
    image.data.assign(
        ram.data() + paging.pixels,
        ram.data() + paging.pixels + std::size_t{paging.width} * paging.height
    );

    return image;
}

// Adds quad `q`, whose texture the paging record `paging` holds in `ram`, with its uploads: an
// earlier quad's of the same source this frame, or new copies of the CLUT and texels.
void add_paged_effect_quad(
    std::span<const std::uint8_t> ram, renderer::EffectQuad q, const PagingRecord& paging
) {
    const std::uint32_t tbp = q.tbp;
    const std::uint32_t cbp = q.cbp;
    const renderer::gs::Tex0 t = renderer::gs::Tex0::decode(q.tex0);
    // PSMT8 (0x13) with a PSMCT32 (0) CLUT in CSM1 (documented).
    const bool own_texture = t.psm == 0x13 && t.cpsm == 0x00 && !t.csm;

    // The source's key: texels, CLUT, and the size with the width in the high 16 bits.
    const std::array<std::uint32_t, 3> source{
        paging.pixels, paging.clut, paging.width << 16 | paging.height
    };
    auto hashed = g->effect_hashed.end();

    // Only a texture of its own is found by its source.
    if (own_texture) {
        hashed = std::find_if(g->effect_hashed.begin(), g->effect_hashed.end(), [&](const auto& h) {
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

    renderer::ImageUpload palette = clut_upload(ram, paging.clut, cbp);
    renderer::ImageUpload image = texel_upload(ram, paging, tbp);

    q.uploads = static_cast<int>(g->effect_uploads.size());

    // An 8-bit texture with a 32-bit CLUT (the paging's own) is drawn from a texture of its own,
    // by content (effect_textures): its GS blocks are shared with other effect textures in the
    // frame, and the pool holds only the last upload at a block when the quads are drawn.
    if (own_texture) {
        // A source not seen this frame is hashed once, here.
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
}

}  // namespace

void effect_quad(std::span<const std::uint8_t> ram, const openrac_game_quad& quad) {
    // A count per kind of texture source, for the stats; an unknown kind is not counted.
    if (quad.source < g->effect_sources.size()) {
        ++g->effect_sources[quad.source];
    }

    renderer::EffectQuad q = effect_quad_of(quad);
    // The paging record's addresses in the 32 MB of RAM (documented).
    const std::uint32_t pixels = quad.pixels & 0x01FFFFFF;
    const std::uint32_t clut = quad.clut & 0x01FFFFFF;
    // TEX0's TW (bits 26-29) and TH (bits 30-33) are log2 of the size (documented).
    const std::uint32_t width = 1u << ((quad.tex0 >> 26) & 0xF);
    const std::uint32_t height = 1u << ((quad.tex0 >> 30) & 0xF);

    // A paging record whose 8-bit texels and 256-colour CLUT (1024 bytes) lie in RAM is copied.
    if (pixels != 0 && clut != 0 && pixels + width * height <= ram.size()
        && clut + 1024 <= ram.size()) {
        add_paged_effect_quad(ram, q, PagingRecord{pixels, clut, width, height});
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
    // No quad, or more than the 20 bits of the marker's index can name.
    if (!g || g->effects.empty() || g->effects.size() > 0xFFFFF) {
        return 0;
    }

    // A native quad takes nothing from the list: no marker names it.
    if (g->effects.back().native) {
        return 0;
    }

    // The low 12 bits of the generation, then the quad's index in 20 bits.
    return (g->effect_generation & 0xFFF) << 20 | static_cast<std::uint32_t>(g->effects.size() - 1);
}

bool material_quad(std::span<const std::uint8_t> ram, const openrac_game_material_quad& quad) {
    // The tick's capture reads the image through the 2D layer's cache, on this (the game's) thread.
    const EffectImageLookup lookup = [ram](const openrac_game_ui_image& image) {
        return recorder::resolve_image(ram, image);
    };

    return g != nullptr && capture_material_quad(quad, lookup, g->effects, g->effect_images);
}

namespace {

// Empties the effect textures' pool for a new renderer, and drops a few textures a frame that
// were drawn as the original while a pack's picture of them was read (effect_textures).
void refresh_effect_texture_pool() {
    // A new renderer (a level loaded): a new pool.
    if (g->effect_textures_for != g->render.renderer.get()) {
        g->effect_textures.clear();
        g->effect_texture_keys = 0;
        g->effect_waits = {};
        g->effect_textures_for = g->render.renderer.get();
    }

    forget_arrived(g->effect_waits, g->effect_textures);
}

// Makes the texture of quad `e`'s uploads `palette` (CLUT) and `image` (texels), content `id`,
// with a texture pack's or PCSX2 pack's picture of it, and places it in the pool. Returns its key.
std::uint32_t make_effect_texture(
    const State::EffectTextureId& e,
    std::uint64_t id,
    const renderer::ImageUpload& palette,
    const renderer::ImageUpload& image
) {
    // TEXA: TA0 0, AEM off, TA1 0x80 (1.0 in the chip's alpha units); a 32-bit CLUT ignores it.
    const renderer::gs::Texa texa{0, false, 0x80};

    // As the pool converts the two uploads (convert_upload): the pixels as they lie, the
    // CLUT in CSM1, in the chip's alpha units.
    // A PSMCT32 CLUT 16 wide, of 256 colours.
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
    // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md), animated or not, else a PCSX2
    // pack's.
    renderer::texture_pack::Replacement replaced;
    bool waiting = false;
    const auto drawn = pack_picture(texture, image.data, colours, replaced, waiting);

    // A picture still being read: the original is drawn, and the texture is made again later.
    if (waiting) {
        g->effect_waits.ids.push_back(id);
    }

    const renderer::TextureHandle h = g->render.renderer->textures().add(
        std::move(texture),
        renderer::AlphaScale::Gs,
        std::format("effect {:#x}/{:#x}", image.dbp, palette.dbp)
    );
    g->render.renderer->textures().set_replacement(h, std::move(replaced), e.pixels, e.clut);
    // After set_replacement, which sets the pack's blocks and would clear these.
    g->render.renderer->textures().set_drawn(h, drawn);

    // A key never given out before: the map's size would repeat one after a texture is made again
    // (refresh_effect_texture_pool), and the texture placed there first would draw this picture.
    const std::uint32_t key = kEffectTextureKey + g->effect_texture_keys++;

    g->render.renderer->textures().place(key, h);

    return key;
}

// Reports, for a capture, the effect quads by where their texture's source was found.
void report_effect_sources() {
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
}

}  // namespace

void effect_textures() {
    refresh_effect_texture_pool();

    // Each quad drawn from a texture of its own gets the texture's pool key.
    for (const State::EffectTextureId& e : g->effect_texture_ids) {
        // No renderer to hold the texture, or a quad that is gone.
        if (!g->render.renderer || e.effect >= g->effects.size()) {
            continue;
        }

        renderer::EffectQuad& q = g->effects[e.effect];
        const auto at = static_cast<std::size_t>(q.uploads);

        // The quad's two uploads (CLUT, then texels) must both be there.
        if (q.uploads < 0 || at + 1 >= g->effect_uploads.size()) {
            continue;
        }

        const renderer::ImageUpload& palette = g->effect_uploads[at];
        const renderer::ImageUpload& image = g->effect_uploads[at + 1];

        // The content's id: the texel and CLUT hashes, the CLUT's mixed by the golden ratio
        // constant, and the size in the high bits.
        const std::uint64_t id = e.pixels ^ (e.clut * 0x9E3779B97F4A7C15ull)
                                 ^ (static_cast<std::uint64_t>(image.width) << 48
                                    | static_cast<std::uint64_t>(image.height) << 32);
        std::uint32_t& key = g->effect_textures[id];

        // Content not seen before (key 0) is made into a texture now.
        if (key == 0) {
            key = make_effect_texture(e, id, palette, image);
        }

        // A pack maker's dump groups the textures an effect cycles through (by its quad's slot
        // when it has one, else by where its texels lie).
        if (const auto placed = g->render.renderer->textures().placed(key)) {
            constexpr std::uint64_t kQuadSlot = std::uint64_t{1} << 32;  // ids apart from blocks

            // A quad with a slot (id not 0) is grouped by it; else by its texels' blocks.
            g->render.renderer->textures().watch(q.id != 0 ? q.id | kQuadSlot : image.dbp, *placed);
        }

        q.tbp = key;
        q.cbp = 0;
    }

    report_effect_sources();
    g->effect_texture_ids.clear();
    g->effect_hashed.clear();
    g->effect_sources = {};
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

float picture_wider() {
    // No window yet: the game's own shape.
    if (!g || !g->window) {
        return 1.0f;
    }

    int window_width = 0;
    int window_height = 0;

    g->window->drawable_size(window_width, window_height);
    const float aspect = picture_aspect(window_width, window_height);
    const Box box = picture_box(window_width, window_height);

    // As render() widens the frame's horizontal tangent: 1 / picture_scale.
    if (aspect <= kTvAspect || box.width <= 0 || box.height <= 0) {
        return 1.0f;
    }

    return std::max(
        1.0f, static_cast<float>(box.width) / (kTvAspect * static_cast<float>(box.height))
    );
}

void sky_sprite(const std::uint8_t* record, std::uint64_t tex0) {
    // A sky sprite record is 0x20 bytes (assumed).
    std::array<std::uint8_t, 0x20> r;

    // The shells drawn before the tick's first sprite lie under the sprites: the levels' sky code
    // draws its first shells, then SkySpriteProc, then the rest (skyfunc.c, SkyLevelGeneric).
    if (g->sky_sprites.empty() && !sky_sprite_order_off()) {
        g->sky_shells_under_sprites = g->sky_shell_mask;
    }

    std::memcpy(r.data(), record, r.size());
    g->sky_sprites.emplace_back(r, tex0);
}

namespace {

// What a sky sprite is drawn against: the camera's position and axes, and the tangent of half
// its vertical field of view.
struct SkyView {
    std::array<float, 3> cam;    // The camera's position.
    std::array<float, 3> fwd;    // The view's forward axis.
    std::array<float, 3> right;  // The view's right axis.
    std::array<float, 3> down;   // The view's down axis.
    float tan_y;                 // The tangent of half the vertical field of view.
};

// Sets sky sprite quad `q`'s colour `rgba` on every corner, its texture coordinates, and the sky
// texture and blend record `r` names.
void set_sky_sprite_look(
    renderer::EffectQuad& q, const std::array<std::uint8_t, 0x20>& r, std::uint32_t rgba
) {
    // One colour on every corner.
    for (std::uint32_t& col : q.rgba) {
        col = rgba;
    }

    const float st[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    std::memcpy(q.st, st, sizeof(st));
    q.tex0 = 1ull << 34;  // TCC, MODULATE; the texture is the sky's own (kSkyTextureKey)
    // The record's byte 2 names the sky texture, byte 3 the blend (assumed); CLAMP 5 and the
    // TEX1 word are the particle program's (assumed).
    q.tbp = kSkyTextureKey + r[2];
    q.cbp = 0;
    q.clamp = 5;
    q.tex1 = 0xFF9000000120ull;
    q.alpha = r[3];
    q.sky = !sky_sprite_order_off();
}

// The quad of sky sprite record `r` as seen in `view`; none for a sprite with no direction,
// behind the eye, or of no real size.
std::optional<renderer::EffectQuad> sky_sprite_quad(
    const SkyView& view, const std::array<std::uint8_t, 0x20>& r
) {
    // How far out the sprites are drawn, in game units, inside the far plane.
    constexpr float kSkyDistance = 1900.0f;
    float pos[3];
    float theta = 0.0f;
    float size = 0.0f;
    std::uint32_t rgba = 0;

    // The record: colour at +4, rotation at +8, direction at +0x10, size at +0x1C (ReRAC's
    // sky_stars.rs).
    std::memcpy(pos, r.data() + 0x10, 12);
    std::memcpy(&theta, r.data() + 8, 4);
    std::memcpy(&size, r.data() + 0x1C, 4);
    std::memcpy(&rgba, r.data() + 4, 4);
    const float len = std::sqrt(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]);
    const float z = pos[0] * view.fwd[0] + pos[1] * view.fwd[1] + pos[2] * view.fwd[2];

    // A sprite with no direction, behind the eye, or of no real size is not drawn.
    if (!(len > 0.0f) || !(z > 0.0f) || !std::isfinite(size)) {
        return std::nullopt;
    }

    const float k = kSkyDistance / len;
    // The half-diagonal in world units at that distance (ReRAC's sky_stars.rs).
    const float h = 4.0f * size * view.tan_y * k;
    const float c = std::cos(theta);
    const float s = std::sin(theta);
    renderer::EffectQuad q{};
    float centre[3];
    float a[3];
    float b[3];

    // The centre and the two half-diagonals; 1.0625 stretches the height as the game's pixels
    // do (assumed).
    for (int i = 0; i < 3; ++i) {
        centre[i] = view.cam[i] + pos[i] * k;
        a[i] = (c * view.right[i] + 1.0625f * s * view.down[i]) * h;
        b[i] = (-s * view.right[i] + 1.0625f * c * view.down[i]) * h;
    }

    // The four corners, in the order the effect quads take them.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = centre[i] + a[i];
        q.corner[1][i] = centre[i] + b[i];
        q.corner[2][i] = centre[i] - b[i];
        q.corner[3][i] = centre[i] - a[i];
    }

    set_sky_sprite_look(q, r, rgba);

    return q;
}

}  // namespace

// The sky sprites as effect quads, as SkySpriteProc draws them with the particle program (ReRAC's
// sky_stars.rs; ISC License, Copyright (c) 2026 ReRAC contributors): around the eye, facing it,
// the half-diagonal size * 832 / depth frame-buffer pixels, turned by the rotation, additive. Drawn
// far out along their direction (kSkyDistance, inside the far plane) and scaled to match, between
// the sky's shells as the game draws them (EffectPart::Sky), so the world goes over them.
void sky_sprite_quads(const host::GameState& state) {
    // A state with no field of view takes tan 0.476 (about 51 degrees in all) (assumed).
    const SkyView view{
        state.camera_position,
        state.forward,
        {-state.left[0], -state.left[1], -state.left[2]},
        {-state.up[0], -state.up[1], -state.up[2]},
        state.tan_half_fov_y > 0.0f ? state.tan_half_fov_y : 0.476f
    };
    std::vector<renderer::EffectQuad> quads;

    quads.reserve(g->sky_sprites.size());

    // Each sprite the game drew this frame becomes one quad; the game's TEX0 is not used, as the
    // texture is the sky's own.
    for (const auto& sprite : g->sky_sprites) {
        // A sprite that is not drawn adds no quad.
        if (const auto q = sky_sprite_quad(view, sprite.first)) {
            quads.push_back(*q);
        }
    }

    // The sprites go before every other effect, grouped by texture and blend.
    if (!quads.empty()) {
        std::stable_sort(
            quads.begin(),
            quads.end(),
            [](const renderer::EffectQuad& a, const renderer::EffectQuad& b) {
                // The texture first, then the blend.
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

// NOLINTNEXTLINE(readability-function-size): six parameters, declared in frontend.h for game_host.cpp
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
    // The size is a power of two, so this mask wraps the address into memory.
    p.pixels = pixels & (openrac_guest_ram_size - 1);
    p.clut = clut & (openrac_guest_ram_size - 1);
    p.log2_side = log2_side;
    g->particles.push_back(p);
}

namespace {

// A particle texture made for the pool (make_particle_texture).
struct MadeParticle {
    renderer::TextureHandle handle = 0;  // Its texture.
    bool waiting = false;                // A pack's picture of it is still being read.
};

// Decodes particle texels `indices` (`side` a side, PSMT8) with the 256-colour CLUT `colours` into
// the renderer's pool, with a texture pack's or a PCSX2 pack's picture of it; `pixels` and `clut`
// are their game addresses, for its name.
MadeParticle make_particle_texture(
    std::span<const std::uint8_t> indices,
    std::span<const std::uint8_t> colours,
    std::size_t side,
    std::uint32_t pixels,
    std::uint32_t clut
) {
    // TEXA as in effect_textures; a PSMCT32 CLUT 16 wide, of 256 colours.
    const renderer::gs::Texa texa{0, false, 0x80};
    const std::vector<std::uint32_t> palette = renderer::clut_csm1(colours, 0x00, 16, 256, texa);

    renderer::Rgba8Image image = renderer::convert_t8(
        indices, static_cast<int>(side), static_cast<int>(side), palette, renderer::AlphaScale::Gs
    );
    // An interface texture run notes how it was made (renderer/textures/interface_run.h).
    renderer::interface_run::note_indexed8(
        image, indices, colours, static_cast<int>(side), static_cast<int>(side), texa
    );
    // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md), animated or not, else a PCSX2
    // pack's.
    renderer::texture_pack::Replacement replaced;
    bool waiting = false;
    const auto drawn = pack_picture(image, indices, palette, replaced, waiting);

    const renderer::TextureHandle h = g->render.renderer->textures().add(
        std::move(image),
        renderer::AlphaScale::Gs,
        std::format("particle {:#x}/{:#x}", pixels, clut)
    );

    g->render.renderer->textures().set_replacement(h, std::move(replaced));
    // After set_replacement, which sets the pack's blocks and would clear these.
    g->render.renderer->textures().set_drawn(h, drawn);

    return {h, waiting};
}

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
    const std::size_t side = std::size_t{1} << log2_side;

    // No renderer, or texels or a 256-colour CLUT (1024 bytes) that are not in memory.
    if (!g->render.renderer || pixels == 0 || clut == 0 || pixels + side * side > ram.size()
        || clut + 1024 > ram.size()) {
        return 0;
    }

    // The pool belongs to the renderer it was made for.
    if (g->particle_textures_for
        != g->render.renderer.get()) {  // a new renderer (a level loaded): a new pool
        g->particle_textures.clear();
        g->particle_waits = {};
        g->particle_keys = 0;
        g->particle_textures_for = g->render.renderer.get();
    }

    const std::span<const std::uint8_t> indices = ram.subspan(pixels, side * side);
    const std::span<const std::uint8_t> colours = ram.subspan(clut, 1024);

    // The content's id: the texel hash, and the CLUT's mixed by the golden ratio constant.
    const std::uint64_t id =
        renderer::hash_bytes(indices.data(), indices.size())
        ^ (renderer::hash_bytes(colours.data(), colours.size()) * 0x9E3779B97F4A7C15ull);

    // Content made into a texture before keeps its key.
    if (const auto found = g->particle_textures.find(id); found != g->particle_textures.end()) {
        return found->second;
    }

    const MadeParticle made = make_particle_texture(indices, colours, side, pixels, clut);
    // A key of its own: a texture made again never takes the key of one still drawn.
    const std::uint32_t key = kParticleTextureKey + g->particle_keys++;

    g->render.renderer->textures().place(key, made.handle);
    g->particle_textures.emplace(id, key);

    // A picture still being read: the original is drawn, and the texture is made again later.
    if (made.waiting) {
        g->particle_waits.ids.push_back(id);
    }

    return key;
}

// The update a particle record's type byte picks (GameProfile::particle_updates): its address and
// name, "?" for a game without the table.
std::string particle_update(std::span<const std::uint8_t> ram, unsigned type) {
    const gaddr table = g->render.profile->particle_updates();

    // A game without the table names no update.
    if (table == 0) {
        return "?";
    }

    // One 4-byte pointer per type, in the 32 MB of RAM.
    const gaddr at = (OPENRAC_DATA(table) + 4u * type) & 0x01FFFFFFu;

    // An entry past memory names nothing.
    if (at + 4 > ram.size()) {
        return "?";
    }

    std::uint32_t fn = 0;

    std::memcpy(&fn, ram.data() + at, 4);
    const char* name = openrac_guest_function_name(fn);

    // A function the port has no C for is named as such.
    return std::format("{:#x} {}", fn, name != nullptr ? name : "(no C)");
}

// A particle record's depth along the view, as particle_quads culls and fades it by: z from the
// camera to its position (`centre`; a ribbon's, kind 3, the middle of its two ends), and z and the
// record's near and far in 1/4096 units. Outside near to far it is not drawn.
struct ParticleDepth {
    std::array<float, 3> centre;  // The point the depth is measured at.
    float z;                      // The depth along the view, in game units.
    int z12;                      // The depth in 1/4096 units.
    int near12;                   // The near in 1/4096 units.
    int far12;                    // The far in 1/4096 units.

    // Whether the record lies outside its near to far range.
    [[nodiscard]] bool beyond() const { return z12 <= near12 || z12 >= far12; }
};

// Returns particle record `r`'s depth as seen from `state`'s camera.
ParticleDepth particle_depth(const std::uint8_t* r, const host::GameState& state) {
    // The record's two points at +0x10 and +0x20 (assumed).
    float p1[3];
    float p2[3];

    std::memcpy(p1, r + 0x10, sizeof(p1));
    std::memcpy(p2, r + 0x20, sizeof(p2));
    std::array<float, 3> centre = {p1[0], p1[1], p1[2]};

    // Kind 3 (the low two bits of byte 1) is a ribbon: its centre is the middle of its ends.
    if ((r[1] & 3) == 3) {
        // Each axis of the middle.
        for (int i = 0; i < 3; ++i) {
            centre[i] = (p1[i] + p2[i]) * 0.5f;
        }
    }

    const std::array<float, 3>& cam = state.camera_position;
    const std::array<float, 3>& fwd = state.forward;

    const float z = (centre[0] - cam[0]) * fwd[0] + (centre[1] - cam[1]) * fwd[1]
                    + (centre[2] - cam[2]) * fwd[2];
    // Byte 9: near in its low 4 bits (steps of 1 << 10), far in its high 4 (steps of 1 << 17,
    // at most 0x1F4000) (assumed).
    return {
        centre,
        z,
        static_cast<int>(z * 4096.0f),
        (r[9] & 0xF) << 10,
        std::min((r[9] >> 4) << 17, 0x1F4000)
    };
}

// The frame's particles counted by the record's type byte, one count per value: all of them,
// and those particle_quads leaves out.
struct ParticleCounts {
    std::array<int, 256> all{};  // Every particle of the type.
    // Per type, those particle_quads leaves out: lines (kind 2) that are not drawn here, those
    // without a texture, and those outside the record's near and far depth.
    std::array<int, 256> lines{};
    std::array<int, 256> untextured{};
    std::array<int, 256> beyond{};
};

// Counts particle `p` for its type in `counts`, and why particle_quads would leave it out, as
// seen from `state`'s camera.
void count_particle(
    ParticleCounts& counts, const State::Particle& p, const host::GameState& state
) {
    const std::uint8_t* r = p.record.data();

    ++counts.all[r[0]];

    // Byte 0 is the type, the low two bits of byte 1 the kind; kind 2 is a line.
    if ((r[1] & 3) == 2) {
        ++counts.lines[r[0]];
    } else if (p.pixels == 0 || p.clut == 0) {
        // A record with no texels or no CLUT has no texture to draw.
        ++counts.untextured[r[0]];
    } else if (particle_depth(r, state).beyond()) {
        // Outside its own near and far it is culled.
        ++counts.beyond[r[0]];
    }
}

// Returns the first moby of class 0 in `state`, Ratchet (assumed), or null.
const host::LiveMoby* first_hero(const host::GameState& state) {
    // The first moby of class 0 is Ratchet (assumed).
    for (const host::LiveMoby& m : state.mobys) {
        // Class 0 is the hero's.
        if (m.class_id == 0) {
            return &m;
        }
    }

    return nullptr;
}

// Whether particle record `r`'s position lies within 6 units of `hero`.
bool near_hero(const std::uint8_t* r, const host::LiveMoby& hero) {
    // How near Ratchet a record must be to be listed whole, in game units.
    constexpr float kNear = 6.0f;
    float pos[3];

    // The record's position at +0x10, against the translation of Ratchet's matrix.
    std::memcpy(pos, r + 0x10, sizeof(pos));
    const float dx = pos[0] - hero.matrix[12];
    const float dy = pos[1] - hero.matrix[13];
    const float dz = pos[2] - hero.matrix[14];

    return dx * dx + dy * dy + dz * dz < kNear * kNear;
}

// Returns particle `p` as a JSON object, its record whole in hex, after a comma unless it is the
// first one `listed`.
std::string record_entry(const State::Particle& p, int listed) {
    const std::uint8_t* r = p.record.data();
    std::string hex;

    // The whole record, two hex digits a byte.
    for (std::size_t i = 0; i < p.record.size(); ++i) {
        hex += std::format("{:02x}", r[i]);
    }

    // A comma before every entry but the first.
    return std::format(
        "{}{{\"type\":{},\"pixels\":\"{:x}\",\"clut\":\"{:x}\",\"record\":\"{}\"}}",
        listed ? "," : "",
        r[0],
        p.pixels,
        p.clut,
        hex
    );
}

// Returns `counts` as JSON objects, one per type that has particles, each with the update its
// type byte picks in `ram`.
std::string type_entries(std::span<const std::uint8_t> ram, const ParticleCounts& counts) {
    std::string out;
    bool first = true;

    // One entry per type that has particles this frame.
    for (unsigned t = 0; t < counts.all.size(); ++t) {
        // A type with no particles is left out.
        if (counts.all[t] == 0) {
            continue;
        }

        // A comma before every entry but the first.
        out += std::format(
            "{}{{\"type\":{},\"count\":{},\"lines\":{},\"untextured\":{},\"beyond\":{},"
            "\"update\":\"{}\"}}",
            first ? "" : ",",
            t,
            counts.all[t],
            counts.lines[t],
            counts.untextured[t],
            counts.beyond[t],
            particle_update(ram, t)
        );
        first = false;
    }

    return out;
}

// Developer tools, for a diagnostics recording: the frame's particles by type, each type with the
// update its record's type byte picks (GameProfile::particle_updates) and how many of them are not
// drawn, and the records within 6 units of Ratchet, whole, in hex.
void note_particles(std::span<const std::uint8_t> ram, const host::GameState& state) {
    const host::LiveMoby* hero = first_hero(state);
    ParticleCounts counts;
    std::string near;
    int listed = 0;

    // Each particle counts for its type; the ones near Ratchet are listed.
    for (const State::Particle& p : g->particles) {
        count_particle(counts, p, state);

        // No Ratchet to be near, or 40 records listed already.
        if (hero == nullptr || listed >= 40) {
            continue;
        }

        // Only records within 6 units are listed.
        if (!near_hero(p.record.data(), *hero)) {
            continue;
        }

        near += record_entry(p, listed);
        ++listed;
    }

    std::string out = "{\"types\":[" + type_entries(ram, counts);

    out += "],\"near\":[" + near + "]}";
    effects_dump::particles(std::move(out));
}

// Reads the float at `b`, a particle record's field.
float record_f32(const std::uint8_t* b) {
    float v = 0.0f;

    std::memcpy(&v, b, 4);
    return v;
}

// Reads the 32-bit word at `b`, a particle record's field.
std::uint32_t record_u32(const std::uint8_t* b) {
    std::uint32_t v = 0;

    std::memcpy(&v, b, 4);
    return v;
}

// Colour `c` with its alpha (the top byte) scaled by `fade` (0x1000 is full).
std::uint32_t faded_colour(std::uint32_t c, int fade) {
    return (c & 0x00FFFFFFu) | (((c >> 24) * static_cast<std::uint32_t>(fade) >> 12) << 24);
}

// The texture coordinates of a particle quad's four corners.
void set_particle_st(renderer::EffectQuad& q) {
    const float st[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    std::memcpy(q.st, st, sizeof(st));
}

// A particle quad to draw and the depth it is sorted by.
struct ParticleItem {
    float depth;                // Its depth along the view.
    renderer::EffectQuad quad;  // The quad.
};

// Notes particle records as drawn or left out, for OPENRAC_DRAW_COVERAGE, naming each type's
// update once a frame. Does nothing unless coverage is recorded.
class ParticleCoverage {
public:
    // Reads whether coverage is recorded; `ram` is the game's memory the updates are named from.
    explicit ParticleCoverage(std::span<const std::uint8_t> ram)
        : m_ram(ram),
          m_covering(draw_coverage::armed()),
          // One per value of the type byte, kept only when coverage is recorded.
          m_updates(m_covering ? 256 : 0) {}

    // Notes record `r` as drawn (empty `reason`) or why not.
    void note(const std::uint8_t* r, std::string_view reason) {
        // Only a coverage run notes anything.
        if (m_covering) {
            // A type's update is named once a frame.
            if (m_updates[r[0]].empty()) {
                m_updates[r[0]] = particle_update(m_ram, r[0]);
            }

            draw_coverage::particle(r[0], reason, m_updates[r[0]]);
        }
    }

private:
    std::span<const std::uint8_t> m_ram;  // The game's memory; the caller's, for the frame.
    bool m_covering = false;              // True when coverage is recorded.
    std::vector<std::string> m_updates;   // particle_update's, by type.
};

// The energy looks particles take (interface 1.25 and 1.29): the mobys a mod draws as energy, and
// the particles a weapon's shots made, detached ones too, in its look.
class ParticleLooks {
public:
    // Reads both lists from the mods.
    ParticleLooks() : m_energy_mobys(mods::energy_materials()), m_looks(mods::particle_looks()) {}

    // The energy look particle `p` takes: its shot's weapon's first, else its owner moby's.
    std::optional<energy::Look> of(const State::Particle& p) const {
        // A particle whose record address is known may have its weapon's look.
        if (!m_looks.empty() && p.address != 0) {
            const auto found = m_looks.find(p.address);

            // The look counts only when its material is energy.
            if (found != m_looks.end()) {
                // A material that is not energy gives no look; the owners are asked next.
                if (const auto energy =
                        energy::look_of(found->second.material, found->second.rgb)) {
                    return energy;
                }
            }
        }

        // No moby is drawn as energy.
        if (m_energy_mobys.empty()) {
            return std::nullopt;
        }

        const auto owners = g->render.profile->particle_owners(p.record);

        // The moby it is attached to, then the two owners its record names.
        for (const std::uint32_t owner : {p.attachment, owners[0], owners[1]}) {
            // Owner 0 is none.
            const auto found = owner != 0 ? m_energy_mobys.find(owner) : m_energy_mobys.end();

            // The first owner drawn as energy gives its look.
            if (found != m_energy_mobys.end()) {
                return energy::look_of(found->second.material, found->second.rgb);
            }
        }

        return std::nullopt;
    }

private:
    // The mobys a mod draws as energy, by address.
    std::unordered_map<std::uint32_t, mods::MobyMaterial> m_energy_mobys;
    // The weapons' looks, by particle record address.
    std::unordered_map<std::uint32_t, mods::MobyMaterial> m_looks;
};

// Sets line quad `q`'s colours from line record `r`: colour 1 at end 1, colour 2's RGB with colour
// 1's alpha at end 2, faded by the record's depth from `state`'s camera.
void set_line_colours(
    renderer::EffectQuad& q, const std::uint8_t* r, const host::GameState& state
) {
    // The fade of the record (pass 2), at the first end; never negative (a line at or
    // inside its near is not drawn).
    const ParticleDepth depth = particle_depth(r, state);

    // 0x1000 is full; the far side fades over 16 times the near side's length.
    const int fade =
        std::max(0, std::min({(depth.far12 - depth.z12) >> 4, depth.z12 - depth.near12, 0x1000}));
    const std::uint32_t c1 = faded_colour(record_u32(r + 4), fade);
    const std::uint32_t c2 = (c1 & 0xFF000000u) | (record_u32(r + 0xC) & 0x00FFFFFFu);

    q.rgba[0] = q.rgba[1] = c1;
    q.rgba[2] = q.rgba[3] = c2;
}

// The unit normal of the line from `a` to `b` and the view ray from `cam` to its middle; none for
// a line seen end on or of no length.
std::optional<std::array<float, 3>> line_normal(
    const std::array<float, 3>& a, const std::array<float, 3>& b, const std::array<float, 3>& cam
) {
    const std::array<float, 3> e{b[0] - a[0], b[1] - a[1], b[2] - a[2]};

    const std::array<float, 3> m{
        0.5f * (a[0] + b[0]) - cam[0], 0.5f * (a[1] + b[1]) - cam[1], 0.5f * (a[2] + b[2]) - cam[2]
    };
    std::array<float, 3> n{
        e[1] * m[2] - e[2] * m[1], e[2] * m[0] - e[0] * m[2], e[0] * m[1] - e[1] * m[0]
    };
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

    // A line seen end on, or of no length, has no width to draw.
    if (len <= 0.0f) {
        return std::nullopt;
    }

    // The normal to unit length.
    for (float& v : n) {
        v /= len;
    }

    return n;
}

// The quad of line particle `p` (kind 2), seen from `state`'s camera, noted in `coverage`; none
// when it is culled or has no width to draw.
std::optional<ParticleItem> line_particle(
    const State::Particle& p, const host::GameState& state, ParticleCoverage& coverage
) {
    const std::uint8_t* r = p.record.data();
    const std::array<float, 3> cam = state.camera_position;
    // An untextured line (docs/engine/systems/PARTICLES.md section 5): colour 1 at end 1
    // (+0x04, alpha included), colour 2 at end 2 (RGB at +0x0C; the spawner writes no alpha
    // there, so end 2 takes colour 1's alpha), ends at +0x10 and +0x20, one pixel wide.
    const std::array<float, 3> a{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const std::array<float, 3> b{record_f32(r + 0x20), record_f32(r + 0x24), record_f32(r + 0x28)};
    const std::array<float, 3>& fwd = state.forward;

    // The depth of point `v` along the view.
    const auto forward = [&](const std::array<float, 3>& v) {
        return (v[0] - cam[0]) * fwd[0] + (v[1] - cam[1]) * fwd[1] + (v[2] - cam[2]) * fwd[2];
    };
    const float za = forward(a);
    const float zb = forward(b);

    // Culled by its two ends against the global far (500 units), not by the near and far
    // nibbles of byte 0x09, which lines do not use.
    if (za > 500.0f && zb > 500.0f) {
        coverage.note(r, "beyond");
        return std::nullopt;
    }

    coverage.note(r, "");
    // One screen pixel is z / 406.35 world units at depth z (the scale of the sprites
    // above: half-diagonal = 406.35 * size / 210000 / (z + 0.5) pixels); the half width is
    // half a pixel at each end.
    const float w1 = 0.5f * std::max(za, 0.0f) / 406.35f;
    const float w2 = 0.5f * std::max(zb, 0.0f) / 406.35f;
    // The line's width runs across the view: the normal of the line and the view ray.
    const std::optional<std::array<float, 3>> normal = line_normal(a, b, cam);

    // A line seen end on, or of no length, has no width to draw.
    if (!normal) {
        return std::nullopt;
    }

    const std::array<float, 3>& n = *normal;
    renderer::EffectQuad q{};

    // The four corners: each end, half a pixel to either side.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = a[i] + n[i] * w1;
        q.corner[1][i] = a[i] - n[i] * w1;
        q.corner[2][i] = b[i] + n[i] * w2;
        q.corner[3][i] = b[i] - n[i] * w2;
    }

    set_line_colours(q, r, state);
    set_particle_st(q);
    // CLAMP and TEX1 as the sprites have them; byte 3 is the blend (assumed).
    q.clamp = 5;
    q.tex1 = 0xFF9000000120ull;
    q.alpha = r[3];
    q.id = p.id;
    q.owners = g->render.profile->particle_owners(p.record);
    q.rigid = false;
    q.untextured = true;

    return ParticleItem{za, q};
}

// Sets `q`'s corners as sprite record `r` (kind 0) faces `state`'s camera at depth `z`, its
// half-diagonals turned by its rotation.
void sprite_corners(
    renderer::EffectQuad& q, const std::uint8_t* r, float z, const host::GameState& state
) {
    const std::array<float, 3> right{-state.left[0], -state.left[1], -state.left[2]};
    const std::array<float, 3> down{-state.up[0], -state.up[1], -state.up[2]};
    // Byte 8 is the rotation, 256 steps to a turn of 2 pi.
    const float theta = static_cast<float>(r[8]) * 6.2831853f / 256.0f;
    const float c = std::cos(theta);
    const float s = std::sin(theta);
    const std::array<float, 3> p1{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const float h = record_f32(r + 0xC) / 210000.0f * (z / (z + 0.5f));
    float a[3];
    float b[3];

    // The two half-diagonals across the view, turned by the rotation.
    for (int i = 0; i < 3; ++i) {
        a[i] = (c * right[i] + 1.0625f * s * down[i]) * h;
        b[i] = (-s * right[i] + 1.0625f * c * down[i]) * h;
    }

    // The four corners round the position.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = p1[i] + a[i];
        q.corner[1][i] = p1[i] + b[i];
        q.corner[2][i] = p1[i] - b[i];
        q.corner[3][i] = p1[i] - a[i];
    }
}

// Sets `q`'s corners as flat record `r` (kind 1) lies in the world's XY plane, at half the
// sprite's scale, turned by its rotation.
void flat_corners(renderer::EffectQuad& q, const std::uint8_t* r) {
    // Byte 8 is the rotation, 256 steps to a turn of 2 pi.
    const float theta = static_cast<float>(r[8]) * 6.2831853f / 256.0f;
    const float c = std::cos(theta);
    const float s = std::sin(theta);
    const std::array<float, 3> p1{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const float h = record_f32(r + 0xC) / 420000.0f;

    const float d[4][2] = {{c, s}, {-s, c}, {s, -c}, {-c, -s}};

    // Each corner, turned round the position at the position's height.
    for (int k = 0; k < 4; ++k) {
        q.corner[k][0] = p1[0] + d[k][0] * h;
        q.corner[k][1] = p1[1] + d[k][1] * h;
        q.corner[k][2] = p1[2];
    }
}

// Sets `q`'s corners and far colour as ribbon record `r` (kind 3) joins its two ends across the
// view from `state`'s camera, its colour faded by `fade`. False when it has no width to draw.
bool ribbon_corners(
    renderer::EffectQuad& q,
    const std::uint8_t* r,
    const ParticleDepth& depth,
    const host::GameState& state,
    int fade
) {
    const std::array<float, 3> cam = state.camera_position;
    const std::array<float, 3> p1{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const std::array<float, 3> p2{record_f32(r + 0x20), record_f32(r + 0x24), record_f32(r + 0x28)};
    // Kind 3 is a ribbon: half its width at +0x1C, the far end's width scale at +0x2C.
    const float w1 = record_f32(r + 0x1C);
    const float k2 = record_f32(r + 0x2C);
    const float e[3] = {p2[0] - p1[0], p2[1] - p1[1], p2[2] - p1[2]};

    const float m[3] =
        {depth.centre[0] - cam[0], depth.centre[1] - cam[1], depth.centre[2] - cam[2]};
    float n[3] = {e[1] * m[2] - e[2] * m[1], e[2] * m[0] - e[0] * m[2], e[0] * m[1] - e[1] * m[0]};
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

    // A ribbon seen end on, or of no length, has no width to draw.
    if (len <= 0.0f) {
        return false;
    }

    // The normal to unit length.
    for (float& v : n) {
        v /= len;
    }

    // The four corners: each end, its own width to either side.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = p1[i] + n[i] * w1;
        q.corner[1][i] = p1[i] - n[i] * w1;
        q.corner[2][i] = p2[i] + n[i] * w1 * k2;
        q.corner[3][i] = p2[i] - n[i] * w1 * k2;
    }

    // The far end takes the colour at +0xC (assumed).
    const std::uint32_t c2 = faded_colour(record_u32(r + 0xC), fade);

    q.rgba[2] = c2;
    q.rgba[3] = c2;

    return true;
}

// Sets `q`'s colours, texture coordinates and corners for record `r` of kind 0, 1 or 3 at
// `depth` from `state`'s camera. False when it has no shape to draw.
bool shape_particle(
    renderer::EffectQuad& q,
    const std::uint8_t* r,
    const ParticleDepth& depth,
    const host::GameState& state
) {
    const int kind = r[1] & 3;
    // 0x1000 is full; the far side fades over 16 times the near side's length.
    const int fade = std::min({(depth.far12 - depth.z12) >> 4, depth.z12 - depth.near12, 0x1000});
    const std::uint32_t c1 = faded_colour(record_u32(r + 4), fade);

    // The record's colour at +4 (assumed), on every corner.
    for (std::uint32_t& c : q.rgba) {
        c = c1;
    }

    set_particle_st(q);

    // Kind 0 is a sprite that faces the camera, its size the float at +0xC.
    if (kind == 0) {
        sprite_corners(q, r, depth.z, state);
        return true;
    }

    // Kind 1 is a flat quad in the world's XY plane, half the sprite's scale.
    if (kind == 1) {
        flat_corners(q, r);
        return true;
    }

    return ribbon_corners(q, r, depth, state, fade);
}

// The frame's particles as effect quads, built one particle at a time (particle_quads): the
// textures they resolve, the looks they take, and the items in the order they came.
class ParticleQuads {
public:
    // Starts the frame's build over `ram` seen from `state`; `reuse_textures` resolves each
    // texture once through a cache.
    ParticleQuads(
        std::span<const std::uint8_t> ram, const host::GameState& state, bool reuse_textures
    )
        : m_ram(ram),
          m_state(state),
          m_reuse_textures(reuse_textures),
          m_coverage(ram) {}

    // Adds particle `p` as a quad, or notes why it is left out.
    void add(const State::Particle& p) {
        const std::uint8_t* r = p.record.data();
        // The kind is the low two bits of byte 1: 2 is a line, 3 a ribbon.
        const int kind = r[1] & 3;

        // Every kind but a line needs a texture.
        if (kind != 2 && (p.pixels == 0 || p.clut == 0)) {
            m_coverage.note(r, "untextured");
            return;
        }

        // A line is drawn as a thin quad of its own; the other kinds go on below.
        if (kind == 2) {
            // A line with no width adds nothing.
            if (auto item = line_particle(p, m_state, m_coverage)) {
                m_items.push_back(*item);
            }

            return;
        }

        const ParticleDepth depth = particle_depth(r, m_state);

        // Outside its own near and far it is not drawn.
        if (depth.beyond()) {
            m_coverage.note(r, "beyond");
            return;
        }

        m_coverage.note(r, "");
        renderer::EffectQuad q{};

        // A ribbon with no width adds nothing.
        if (!shape_particle(q, r, depth, m_state)) {
            return;
        }

        // Key 0: the texture is not in memory, so the particle is not drawn.
        if (!texture(q, p)) {
            return;
        }

        // CLAMP and TEX1 as the sprites have them; byte 3 is the blend (assumed).
        q.clamp = 5;
        q.tex1 = 0xFF9000000120ull;
        q.alpha = r[3];
        q.id = p.id;
        q.attachment = p.attachment;
        q.owners = g->render.profile->particle_owners(p.record);
        q.rigid = kind != 3;

        // Made by a moby a mod draws as energy: in its colour, a sprite or flat quad larger.
        if (const auto look = m_looks.of(p)) {
            energy::apply(q, *look, kind != 3);
        }

        m_items.push_back({depth.z, q});
    }

    // Reports the texture counts and adds the quads to the frame's effects, back to front.
    void finish() {
        stats::gauge("particle texture resolves", double(m_texture_resolves));
        stats::gauge("particle texture reuse", m_reuse_textures ? 1 : 0);
        // Back to front, as the game draws them.
        std::stable_sort(
            m_items.begin(), m_items.end(), [](const ParticleItem& a, const ParticleItem& b) {
                return a.depth > b.depth;
            }
        );

        // The sorted quads join the frame's effects.
        for (const ParticleItem& it : m_items) {
            g->effects.push_back(it.quad);
        }
    }

private:
    // Sets `q`'s texture to particle `p`'s. False when the texture is not in memory (key 0).
    bool texture(renderer::EffectQuad& q, const State::Particle& p) {
        // Makes or finds the texture of texels `pixels` and CLUT `palette`, counting each call.
        const auto resolve_texture = [&](std::uint32_t pixels, std::uint32_t palette) {
            ++m_texture_resolves;
            return particle_texture(m_ram, pixels, palette, m_texture_side);
        };

        // Its texture: 32 x 32 PSMT8 with a 256-colour CSM1 palette, decoded here and kept in the pool
        // at a key of its own (particle_texture).
        m_texture_side = p.log2_side;
        q.tbp = m_reuse_textures ? m_texture_cache.resolve(p.pixels, p.clut, resolve_texture)
                                 : resolve_texture(p.pixels, p.clut);
        q.cbp = 0;

        // Key 0: the texture is not in memory.
        if (q.tbp == 0) {
            return false;
        }

        q.tex0 = 1ull << 34;  // TCC, MODULATE; the texture is the one placed at q.tbp

        return true;
    }

    std::span<const std::uint8_t> m_ram;  // The game's memory; the caller's, for the frame.
    const host::GameState& m_state;       // The tick's state; the caller's, for the frame.
    bool m_reuse_textures = false;        // True when textures resolve through m_texture_cache.
    // RAM cannot change during extraction. Resolve each visible address pair once,
    // retaining the content cache in particle_texture across passes/animation.
    game::ParticleTextureCache m_texture_cache;
    std::uint64_t m_texture_resolves = 0;  // Textures resolved this frame.
    int m_texture_side = 0;                // log2, of the particle being resolved
    ParticleLooks m_looks;                 // The energy looks particles take.
    ParticleCoverage m_coverage;           // The coverage notes.
    std::vector<ParticleItem> m_items;     // The quads to draw, in the order they came.
};

}  // namespace

// The frame's particles as effect quads, as the game's VU1 sprite program draws them (ReRAC's
// particle notes, docs/plan/particles.md section 7; ISC License, Copyright (c) 2026 ReRAC
// contributors): culled and faded by depth (the record's near and far, at most 500 units), back to
// front; a sprite faces the camera, its half-diagonal size / 210000 units (y scaled by 1.0625 as the
// game does on screen), turned by its rotation byte; a flat quad lies in the world's XY plane; a
// ribbon joins its two ends across the view; a line (kind 2) is an untextured one-pixel strip
// between its two ends, drawn with the colours of its records.
void particle_quads(std::span<const std::uint8_t> ram, const host::GameState& state) {
    // A stats switch, read once: hash every particle's texture, the reference for the reuse.
    static const bool& texture_reference = stats::probe(
        "OPENRAC_VK_PARTICLE_TEXTURE_REUSE_OFF",
        "Reference: hash the texture of every visible particle"
    );
    const bool reuse_textures = gl::is_vulkan() && !texture_reference;

    // A diagnostics recording lists the frame's particles first.
    if (effects_dump::armed()) {
        note_particles(ram, state);
    }

    // Textures drawn as their original while a pack's picture was read, for this renderer: made
    // again once pictures have arrived.
    if (g->particle_textures_for == g->render.renderer.get()) {
        forget_arrived(g->particle_waits, g->particle_textures);
    }

    ParticleQuads quads(ram, state, reuse_textures);

    // Each particle the game drew this frame becomes a quad, or is noted as left out.
    for (const State::Particle& p : g->particles) {
        quads.add(p);
    }

    quads.finish();
    g->particles.clear();
    g->sky_sprites.clear();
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

    q.clamp = quad.clamp;
    q.z = quad.z;
    // A mod's sprite tint (UINT32_MAX: none) replaces the colour and keeps the alpha.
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

    // No state, the packets replayed, or more quads than the marker can name: the game draws them.
    if (!g || !native || g->ui_quads.size() >= 0xFFFFFFu) {  // the marker's index is 24 bits
        return -1;
    }

    g->ui_quads.push_back(ui_quad_record(quad));

    // The index in 24 bits, then the low 6 bits of the generation.
    return static_cast<int>((g->ui_quads.size() - 1) | (g->ui_generation & 0x3F) << 24);
}

namespace {
// Borrows authoring state only while the window thread has exclusive scene ownership.
// Returns the scene's materials, or null with `error` saying why.
enhanced::MaterialRuntime* editable_materials(std::string& error) {
    // A render job in flight still owns the scene.
    if (!g || render_pending()) {
        error = "render worker is busy; retry after it completes";
        return nullptr;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // A scene without the enhanced lighting has no materials to edit.
    if (!lighting) {
        error = "enhanced material renderer unavailable";
        return nullptr;
    }

    error.clear();

    return &lighting->materials();
}

// Translates the material module's error contract for the existing frontend UI interface.
bool material_edit_result(const Result<void>& result, std::string& error) {
    // A failed edit gives its message.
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

    // No enhanced lighting, no editor.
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

    // The materials cannot be edited now; `error` says why.
    if (!editor) {
        return false;
    }

    const auto result = editor->make_unique(bindings);

    // A failed edit gives its message.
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
    // A render job in flight still owns the scene.
    if (!g || render_pending()) {
        return;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // No enhanced lighting, no materials to reset.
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

    // No enhanced lighting: the default controls.
    return lighting ? lighting->foliage_materials().controls() : enhanced::FoliageControls{};
}

bool set_foliage_controls(const enhanced::FoliageControls& controls, std::string& error) {
    // The window thread edits material caches only with exclusive scene ownership.
    if (!g || render_pending()) {
        error = "foliage renderer unavailable";
        return false;
    }

    auto* lighting = lighting::scene_lighting(g->render.scene);

    // A scene without the enhanced lighting has no foliage to control.
    if (!lighting) {
        error = "enhanced foliage renderer unavailable";
        return false;
    }

    const auto result = lighting->foliage_materials().set_controls(controls);

    // Controls the renderer refuses give its message.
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

    // No enhanced lighting, no controls to reset.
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
