// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the host program asks of the game it runs, in C++: a game version's profile. The host's
// shared code (the frontend, the debug overlay) knows no game (CODING_CONVENTIONS.md, section 15);
// where it needs a game's memory read (the camera, the live mobys, the display list shown), it
// asks the profile, and the game's folder answers with its own addresses and layouts.
//
// One profile per game version, which picks the version's tables as rac1_version.h does for C. A
// game's program links one definition of game_profile() (cmake/Games.cmake): its version's own
// (port/game/<id>/profile.cpp), else its game's (port/game/<game>/profile.cpp, rac1's for both of
// its discs), else game/common/profile_none.cpp, which reports no game state. The C side of what a
// game gives the host is openrac/game_host.h.

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "renderer/math.h"
#include "renderer/settings/cloud_shadow_settings.h"
#include "scene/point_light_rules.h"
#include "scene/shrub_draw.h"
#include "scene/texture_swaps.h"

namespace openrac::scene {
struct LevelData;
}

namespace openrac::host {

class DrawDistanceList;

// What the game's shrub renderer draws of one shrub instance in a frame.
using ShrubDraw = scene::ShrubDraw;

// A moby as the renderers place it.
struct LiveMoby {
    std::uint32_t address = 0;  // The moby in game memory (its animation fields, its class).
    int class_id = 0;           // Its class, as the game numbers them.
    int model_class = -1;       // The class drawn for it, when not its own and the level has it.
    bool model_only = false;    // Drawn as model_class or not at all, never as its own class.
    // The palette of its class it is drawn with (Up Your Arsenal's +0x7E): 0 the class's own
    // textures; another, the level's copy of the model with that palette's (LevelData::palette_models).
    int palette = 0;
    // 0x7f80 names bit 1023, always set in a frame's occlusion mask, so an unread moby is visible
    // (assumed).
    std::uint16_t occlusion = 0x7f80;     // Its occlusion word, as the game keeps it.
    std::array<float, 4> world_sphere{};  // World centre and radius, game units; radius 0: none.
    renderer::Mat4 matrix = renderer::identity();  // Game axes, the moby's scale included.
};

// The game's state at one frame: the camera the world is drawn from, and the live mobys.
struct GameState {
    // The level's animation clock, also used by authored sky motion where available.
    std::optional<std::uint32_t> sky_tick;
    renderer::Vec3 camera_position{};             // The eye, in game units.
    std::optional<renderer::Vec3> camera_target;  // Smoothed follow focus, when known.
    std::uint64_t camera_target_id = 0;           // Camera record and saved-state identity.
    renderer::Vec3 forward{1, 0, 0};              // The unit axis the camera looks along.
    renderer::Vec3 left{0, 1, 0};                 // The unit axis to its left.
    renderer::Vec3 up{0, 0, 1};                   // The unit axis above it.
    // The two defaults are the game's usual view before the first read (assumed).
    float tan_half_fov_x = 0.63f;  // The tangent of half the horizontal field of view.
    float tan_half_fov_y = 0.48f;  // The tangent of half the vertical one.

    // The focal lengths in the view context, in the chip's pixels (+0xC0 and +0xD4, a 32nd of
    // them): 256 / 0.63 and 208 / 0.488 for the frame. 0 when unreadable.
    float focal_x = 0.0f;
    float focal_y = 0.0f;

    // The live mobys, in the order the game's table holds them.
    std::vector<LiveMoby> mobys;
    std::vector<renderer::Vec3> nanotech_orbs;  // The bobbing centres of R&C1's nanotech clusters.

    // What the game's moby renderer tests each moby's distance against, bit for bit as it loads
    // them: the third column of the view matrix (the depth of a point is its dot with it), the
    // global cap on a moby's draw distance and the near plane, in the sphere's 1/1024 units. Unset
    // for a game that does not give them.
    struct MobyView {
        std::array<float, 3> depth_axis{};
        std::int32_t draw_cap = 0;
        float near_plane = 0.0f;
        // Draw distance (settings.h): the reach times this; 0 none. 1, the game's, tests bit for
        // bit as MobyProc does.
        float scale = 1.0f;
    };

    // The moby renderer's distance test inputs this frame; unset when the game gives none.
    std::optional<MobyView> moby_view;

    // The fog UpdateFog left in the view context (+0x218): FOGCOL (display bytes, 0..1), the
    // depths it starts and ends at (raw units, game units x 1024) and the GS fog value F at those
    // depths (255 = none). F is linear in camera depth, clamped between the two.
    std::array<float, 3> fog_colour{0, 0, 0};
    float fog_near = 0.0f;      // The depth the fog starts at.
    float fog_far = 1.0f;       // The depth it ends at.
    float fog_near_f = 255.0f;  // F at the near depth.
    float fog_far_f = 255.0f;   // F at the far depth.

    // The colour the game clears the frame to (SetBackgroundColor, the level settings' background
    // the gameplay loader leaves in the view context): what shows wherever no sky shell covers.
    // Display bytes, 0..1. Unset when the program keeps none: the level's own colour stands in.
    std::optional<std::array<float, 3>> background_colour;

    // Returns the colour to clear the frame to: the game's when it gave one, else `fallback`.
    [[nodiscard]] std::array<float, 3> background_or(const std::array<float, 3>& fallback) const {
        return background_colour ? *background_colour : fallback;
    }

    // Returns the camera's view matrix, in the renderer's convention (looking down -Z, Y up).
    // The Mirrored Levels cheat turns the game's left row around (update_camera's cross product):
    // the view then flips its side axis too, so the world is drawn mirrored as on the console.
    [[nodiscard]] renderer::Mat4 view() const {
        auto v = renderer::look_along(camera_position, forward, up);

        // A left axis on the other side of up x forward is the mirrored world.
        if (renderer::dot(left, renderer::cross(up, forward)) < 0.0f) {
            // Negating the first row of each column flips the view's side axis.
            for (std::size_t c = 0; c < 4; ++c) {
                v[4 * c] = -v[4 * c];
            }
        }

        return v;
    }

    // Returns a reversed-depth projection with the game's vertical field of view; the horizontal
    // one follows `aspect`, the target's width over its height.
    [[nodiscard]] renderer::Mat4 projection(float aspect, float near_z, float far_z) const {
        return renderer::perspective_reversed(
            2.0f * std::atan(tan_half_fov_y), aspect, near_z, far_z
        );
    }
};

// What a profile's diagnostics get from the running program beside the game's memory.
struct DiagnosticsInput {
    // An executable address to the loaded program's copy of it.
    std::uint32_t (*relocate)(std::uint32_t address) = nullptr;
    // What the game's host C keeps for them (openrac_game_diagnostics, game_host.h), or null.
    void* game = nullptr;
};

// Terrain of one level that shows only from near: a piece whose sphere's centre is in the box is
// hidden while the camera is farther from it than `reach`. World units.
struct NearTerrain {
    int level = -1;               // The level's number.
    std::array<float, 3> low{};   // The box's lowest corner.
    std::array<float, 3> high{};  // The box's highest corner.
    float reach = 0.0f;           // How far the camera still sees the terrain in it.
};

// Where the gold bolt preview reads the numbers the game's own bolt update uses: the class scale
// and spin constants (data of level `constants_level`'s program), the moby table's start and end
// pointers, and the frame time in seconds.
struct GoldBoltReads {
    // The level whose program holds the constants, then the addresses of the constants, the
    // moby table's start and end pointers, and the frame time.
    int constants_level = 0;
    std::uint32_t constants = 0;
    std::uint32_t moby_table = 0;
    std::uint32_t moby_table_end = 0;
    std::uint32_t frame_seconds = 0;
};

// What one game version tells the host program about its memory.
//
// The base answers as a game nothing is known of: no game state (the camera as GameState starts
// it, no live moby), no display list known to be shown, no shadows, no hero, no extracted levels.
// A game's profile derives from it and overrides what its folder knows; a game with none uses the
// base itself (game/common/profile_none.cpp). Each profile is a constant of its game's folder,
// made once and never changed: the host keeps a reference to it for the program's life, and calls
// it from the window's thread only.
class GameProfile {
public:
    virtual ~GameProfile() = default;

    // A verified asset-layout preparation callback, called by a level-loading worker.
    using LevelGeometryPreparer = void (*)(scene::LevelData&);

    // Returns immutable preparation for supported exports; no callback keeps retail geometry.
    [[nodiscard]] virtual LevelGeometryPreparer level_geometry_preparer() const { return nullptr; }

    // Adds geometry made by a level's own program when a menu uses just the exported scenery.
    [[nodiscard]] virtual LevelGeometryPreparer backdrop_geometry_preparer() const {
        return nullptr;
    }

    // Cloud shadows are opt-in per level.
    [[nodiscard]] virtual renderer::CloudShadowSettings cloud_shadow_defaults(int /*level*/) const {
        return {};
    }

    // Hull first, followed by its attached meshes. Zero addresses denote absent parts.
    [[nodiscard]] virtual std::array<std::uint32_t, 14> space_shadow_parts(
        std::span<const std::uint8_t>, const GameState&
    ) const {
        return {};
    }

    // Enhanced directional light travels along this vector when the level supplies one.
    [[nodiscard]] virtual std::optional<renderer::Vec3>
    sunlight_direction_default(int /*level*/) const {
        return std::nullopt;
    }

    // Reads the camera and the live mobys from the game's active main memory, `ram`. `level` is
    // the level program loaded now (-1 for the boot program, the title and the menus): each has its
    // globals at other addresses. A table pointer outside memory leaves the moby list empty.
    [[nodiscard]] virtual GameState
    read_state(std::span<const std::uint8_t> /*ram*/, int /*level*/) const {
        return {};
    }

    // Reads the moby at game address `moby` as the renderers place it; none when its position or
    // scale is unusable.
    [[nodiscard]] virtual std::optional<LiveMoby> read_moby(
        std::span<const std::uint8_t> /*ram*/, std::uint32_t /*moby*/
    ) const {
        return std::nullopt;
    }

    // Adds the moby at game address `moby` to `mobys`, once for each part the game draws of it
    // (Going Commando's bangles); nothing when read_moby reads none.
    virtual void add_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby, std::vector<LiveMoby>& mobys
    ) const {
        // A moby read_moby cannot place is left out.
        if (const auto live = read_moby(ram, moby)) {
            mobys.push_back(*live);
        }
    }

    // The vertex alpha's distance fade the game's moby renderer gives the moby whose record starts
    // at `moby`, seen from `state`'s camera, in the GS's units (0x80 none, 0 at its draw distance);
    // none when it leaves the moby undrawn by its distance.
    virtual std::optional<std::uint8_t> moby_distance_fade(
        const std::uint8_t* /*moby*/, const GameState& /*state*/
    ) const {
        return std::uint8_t{0x80};
    }

    // What the game's shrub renderer draws of each shrub instance this frame, in the game's
    // instance order; empty when it is not known. `level` as for read_state().
    [[nodiscard]] virtual std::vector<ShrubDraw> shrub_draws(
        std::span<const std::uint8_t> /*ram*/, int /*level*/
    ) const {
        return {};
    }

    // The wind lean the game's tie (0) and shrub (1) renderers give each instance this frame, in
    // the game's instance order (scene::GameScenery::sway), (0, 0) for one standing still; a layer
    // is empty when none of it sways or it is not known. `level` as for read_state().
    [[nodiscard]] virtual std::array<std::vector<std::array<float, 2>>, 2> scenery_sway(
        std::span<const std::uint8_t> /*ram*/, int /*level*/
    ) const {
        return {};
    }

    // Returns the game address of the display list of the frame being shown: the one of the
    // game's two list buffers it is not building; 0 when none is known. `level` as for
    // read_state(). Not asked of a game that sends_display_list().
    [[nodiscard]] virtual std::uint32_t
    shown_chain(std::span<const std::uint8_t> /*ram*/, int /*level*/) const {
        return 0;
    }

    // Returns the GS block of the buffer the game draws its frame in; 0 for one right after the
    // display buffer, where the display's size puts it.
    [[nodiscard]] virtual std::uint32_t draw_buffer_block() const { return 0; }

    // Returns where a moby keeps its animation fields (scene::set_moby_anim_fields).
    [[nodiscard]] virtual std::uint32_t moby_anim_fields() const { return 0x50; }

    // Returns where a moby keeps its glow word, the RGB its glow vertices are drawn in while its
    // mode has bit 0x10 (MobyProc's glow list).
    [[nodiscard]] virtual std::uint32_t moby_glow_word() const { return 0x90; }

    // Returns where a moby keeps its update function's address, its pvars' address and its
    // rotation (three floats). The debug overlay's moby inspector and the moby log read them.
    [[nodiscard]] virtual std::uint32_t moby_update() const { return 0x74; }

    // Returns where a moby keeps its pvars' address.
    [[nodiscard]] virtual std::uint32_t moby_pvars() const { return 0x78; }

    // Returns where a moby keeps its rotation.
    [[nodiscard]] virtual std::uint32_t moby_rotation() const { return 0x40; }

    // Returns the spawn id of the moby whose record starts at `moby` (its place in the level's
    // save bits, what the editor's skins.json names it by), or -1 for none (0xFFFF). The PS2
    // games keep it at +0xB2: in their RAM every placed moby's matches its record.
    [[nodiscard]] virtual int moby_spawn_id(const std::uint8_t* moby) const {
        std::uint16_t id = 0;

        std::memcpy(&id, moby + 0xB2, sizeof id);
        return id != 0xFFFFu ? id : -1;
    }

    // Returns whether a moby's pose layers keep records (scene::set_moby_layer_records).
    [[nodiscard]] virtual bool moby_layer_records() const { return false; }

    // Whether the frame shown is the display list the game sends each tick, rather than one of
    // two list buffers it alternates (shown_chain()).
    [[nodiscard]] virtual bool sends_display_list() const { return false; }

    // Whether the frames between ticks are drawn for a tick without a world camera as well: the
    // kept tick's 2D drawn again at the frame rate the player chose, the game's time unmoved (its
    // records are the tick's). For a game whose menus are 2D alone (Up Your Arsenal's front end),
    // where Going Commando's and Ratchet & Clank's have a camera and get those frames for it.
    [[nodiscard]] virtual bool frames_between_without_camera() const { return false; }

    // Whether the 2D path of a frame is split for its mobys at the first moby the game drew from a
    // list of its own (a menu's or a shop's, openrac_game_mobys_drawn): the 2D before it goes under
    // them. Going Commando's Ship Shack draws its ship there, over its grid panel.
    [[nodiscard]] virtual bool own_mobys_split_the_2d() const { return false; }

    // Whether a moby drawn with a camera of its own while the 2D path's frame is a buffer narrower
    // than the picture goes into that texture whatever its field of view (frontend/frame.cpp's
    // pose_mobys), rather than only when its view is wider than the frame's: Going Commando's
    // cockpit screen draws Fizzwidget into a 256 x 256 buffer with the world's own view. Its world
    // quads that sample such a buffer then draw the picture there
    // (renderer::g_quads_sample_targets), the screen's quad of block 0x3BE0.
    [[nodiscard]] virtual bool own_mobys_into_narrow_buffers() const { return false; }

    // Whether an effect strip drawn with this TEX0 samples the game's copy of the frame drawn so
    // far (a refraction: Up Your Arsenal's heat haze), which the window draws from a native
    // snapshot of its own picture instead of the chip's frame copy (renderer::EffectStrip::
    // frame_copy).
    [[nodiscard]] virtual bool frame_copy_texture(std::uint64_t tex0) const {
        (void)tex0;
        return false;
    }

    // Whether an image the game sends outside its display list stays over what that tick's list,
    // built before it and replayed after it, puts at the same block: the game reloads a block
    // that the list was still paging into (Going Commando's flight, func_002E80B0).
    [[nodiscard]] virtual bool images_outlast_list() const { return false; }

    // Whether a tick whose last picture stands (frontend/tick_picture.h: Repeat) still applies the
    // images its list sends to the chip: Going Commando's Galactic Map sends a planet's pictures
    // once (func_002D6F38) with its 512 x 512 level map, a list as long as a page menu's read-back,
    // on a tick that draws no world, so the tick was taken for a menu's gap and its images lost.
    [[nodiscard]] virtual bool repeated_ticks_send_images() const { return false; }

    // How the game's point lights light the mobys (a third directional light from the lights in
    // reach of a moby's sphere centre), the terrain, the ties and the shrubs; None: not at all.
    [[nodiscard]] virtual scene::PointLightRules point_light_rules() const {
        return scene::PointLightRules::None;
    }

    // The light bank MobyProc sends to the scratchpad (16 directional sets of 0x40 bytes, then the
    // 8 point lights), in the program loaded now, for a game whose programs each carry a copy of
    // their own that the executable's address does not relocate to (Up Your Arsenal: the boot
    // program's, Veldin's for the single-player levels, the multiplayer maps'). 0: the front end's
    // light_bank in the executable's terms, relocated as data (Ratchet & Clank, Going Commando).
    [[nodiscard]] virtual std::uint32_t light_bank() const { return 0; }

    // The frame's occlusion mask (0x80 bytes) the program loaded now reads, for a game whose
    // programs each keep one of their own as light_bank's: Up Your Arsenal's boot program (its
    // loading screen's MobyProc) reads its own copy, not the levels'. 0: the front end's occlusion
    // address, relocated as the profile's scenery words are (Ratchet & Clank, Going Commando, and
    // Up Your Arsenal's levels).
    [[nodiscard]] virtual std::uint32_t occlusion_mask() const { return 0; }

    // Which picture of each of the level's swapped textures (scene::LevelData::swapped_textures)
    // the game has loaded: Going Commando's ship paint job, Up Your Arsenal's and Clank's skin.
    // Every -1, none, keeps the one bound.
    [[nodiscard]] virtual scene::TextureVariants texture_variants(
        std::span<const std::uint8_t> ram
    ) const {
        (void)ram;
        return {-1, -1};
    }

    // Whether a frame drawn between ticks moves each effect quad that carries an id (a particle's
    // slot) part way from its last tick's corners, with the mobys' fraction, rather than drawing
    // the latest tick's: Going Commando's Lancer halo led the gun by up to a tick at 120 fps.
    // Ratchet & Clank draws its particles the same way, but its frames between ticks stay as they
    // were until its render equivalence is run with the change.
    [[nodiscard]] virtual bool interpolates_effect_quads() const { return false; }

    // Whether a second-context strip is drawn before the first-context strip right before it on
    // the same vertices. Going Commando's liquid grid (Barlow's frozen pools) sends a blend then
    // an add per tile, and the console shows the add under the blend (measured in PCSX2, each
    // layer turned off in turn).
    [[nodiscard]] virtual bool second_context_strip_first() const { return false; }

    // The VU1 strip program's entries, in instructions: `load` reads the view (the clip matrix at
    // VU addresses 0x3A8 to 0x3AB) into registers, `cut` draws a strip cutting its triangles at
    // the clip planes with the matrix last loaded (EffectStrip::vu_cut). None for a game whose
    // program the port does not know.
    struct StripCutProgram {
        std::uint32_t load = 0, cut = 0;
    };

    // Returns the VU1 strip program's entries; none when the port does not know the program.
    [[nodiscard]] virtual std::optional<StripCutProgram> strip_cut_program() const {
        return std::nullopt;
    }

    // Returns the position anchor of an active particle record, or 0 for world-space particles.
    // Attached sprites can follow it from their first frame, before their slot has any history.
    [[nodiscard]] virtual std::uint32_t particle_attachment(std::span<const std::uint8_t>) const {
        return 0;
    }

    // Returns the mobys an active particle record may name as its maker (its owner, an attached
    // halo's parent), 0 where it names none: a mod's energy material on one of them draws the
    // particle in the material's colour (energy_effects.h). A word that names no moby is harmless:
    // only mobys a mod drew as energy are looked for.
    [[nodiscard]] virtual std::array<std::uint32_t, 2> particle_owners(
        std::span<const std::uint8_t>
    ) const {
        return {0, 0};
    }

    // Returns the executable's addresses of the words that point at the ties' and the shrubs'
    // class-to-world matrices (64 bytes an instance, in the game's instance order; relocated to the
    // loaded program's copy when read), for a game that moves or removes them at run time: Going
    // Commando's mobys carry tie and shrub groups (the Maktar lamps' heads turn,
    // func_L00_00323958) and zero the matrices of the ones they remove. 0: drawn as loaded. The
    // third: the word that points at the ties' 32-byte records (bounding sphere at +0, the point
    // lights' list at +0x1A, +0x1E bit 2 hidden), for the ties a point light reaches and the ones
    // the game hides; the fourth the shrubs' 32-byte records (bounding-sphere centre at +0, +0x16
    // bit 0 hidden, the point lights' list at +0x1E); 0 for none.
    [[nodiscard]] virtual std::array<std::uint32_t, 4> scenery_matrices() const {
        return {0, 0, 0, 0};
    }

    // The level whose program scenery_matrices() names its words in, each relocated to the loaded
    // level's copy (OPENRAC_LDATA): Up Your Arsenal's levels each carry their own engine, and its
    // executable none; -1 for the executable's addresses (openrac_relocate_data), Going Commando's.
    // The occlusion mask (openrac_front_end.occlusion) is named in the same program.
    [[nodiscard]] virtual int scenery_matrices_level() const { return -1; }

    // Where TieProc's cap on the ties' draw distance is, past the word that points at the ties'
    // records (scenery_matrices()[2]): Going Commando's gp + 0x320C, 0x48 past it.
    [[nodiscard]] virtual std::uint32_t tie_cap_after_records() const { return 0x48; }

    // The terrain the port hides from afar though the game's occlusion mask shows it: pieces of
    // rooms that hang in the sky of another place. None for a game without such pieces.
    [[nodiscard]] virtual std::span<const NearTerrain> near_terrain() const { return {}; }

    // Returns the executable's address of the four shadow directions the hero's shadow is cast
    // along (relocated to the loaded program's copy when read); 0 for a game without them.
    [[nodiscard]] virtual std::uint32_t shadow_directions() const { return 0; }

    // Whether MobyProc keeps a moby's shadow slab across its up axis (Going Commando: +0x70 the
    // offset, +0x74 the half thickness; scene::moby_shadow_state_on_axis) instead of at two world
    // heights (Ratchet & Clank: +0x84, +0x88; scene::moby_shadow_state).
    [[nodiscard]] virtual bool shadow_slab_on_up_axis() const { return false; }

    // Every moby MobyProc queues casts its shadow. Whether the hero's is one of those sets too
    // (Going Commando: Clank, platforms, crates), or goes on its own with his props and
    // interpolation (Ratchet & Clank, where scene actors and enemies are the sets).
    [[nodiscard]] virtual bool hero_shadow_in_sets() const { return false; }

    // Returns the executable's address of the hero's state record (relocated when read); 0 for a
    // game without one.
    [[nodiscard]] virtual std::uint32_t hero_state() const { return 0; }

    // Returns the offset in the hero's state record of its air-frames counter (a short: game
    // updates off the ground, 0 on landing), which the hero's shadow map tilts down by.
    [[nodiscard]] virtual std::uint32_t hero_air_frames() const { return 0x30E; }

    // Whether the port has the game's levels extracted (extractor/port.py), so that a level whose
    // scenery cannot be read is something missing, not a game with no scenery yet.
    [[nodiscard]] virtual bool has_levels() const { return false; }

    // Whether the boot program (the title and its menus) is drawn over a world of the extracted
    // levels (a title world, else level 0's), rather than as its 2D path alone: Up Your Arsenal's
    // title is a picture, and its levels have no level 0.
    [[nodiscard]] virtual bool has_title_world() const { return true; }

    // The extracted level the loading screen between levels (the game mode the window takes for a
    // flight between planets, world -2) is drawn with, or -1 for the flight world: Up Your
    // Arsenal's loading screen is the trip's own scene, exported as level 92 to 97, 97 its ship's
    // (extractor/level.py load_wad_loading).
    [[nodiscard]] virtual int loading_world() const { return -1; }

    // A level whose program draws no world of the extracted levels, its picture the 2D path alone
    // as the title's (Up Your Arsenal's level 39, the multiplayer menus, of its second executable).
    [[nodiscard]] virtual bool level_is_menus(int number) const {
        (void)number;
        return false;
    }

    // Returns whether this class is a gameplay subject, rather than scenery or an effect.
    [[nodiscard]] virtual bool gameplay_essential(int /*class_id*/) const { return false; }

    // Whether a moby class keeps the game's own draw distance whatever Draw distance says: one the
    // game parks out of sight or far away and hides only by its distance. Each game lists them,
    // with the reason, in port/game/<game>/draw_distance.tsv (game/common/draw_distance_list.h).
    [[nodiscard]] virtual bool keeps_game_draw_distance(int /*class_id*/) const { return false; }

    // The tie classes that keep the game's own draw distance in the same way, from
    // port/game/<game>/draw_distance_ties.tsv; null for a game that lists none.
    [[nodiscard]] virtual const DrawDistanceList* game_distance_ties() const { return nullptr; }

    // The value of the game's mode word (openrac_game_mode) while a real-time cutscene plays in a
    // level, which enhanced motion blur takes the cutscene's tuning for; none for a game without
    // one known.
    [[nodiscard]] virtual std::optional<std::uint32_t> cutscene_mode() const {
        return std::nullopt;
    }

    // The shape those cutscenes were framed for, the widest they are shown in unless the player
    // expands them (expanded_cutscenes): 16:9, what the game's letterbox bars leave of its 4:3.
    [[nodiscard]] virtual float cutscene_aspect() const { return 16.0f / 9.0f; }

    // The value of the game's mode word while the pause menu is open over a level (the Field of
    // View keeps the world under it as it was paused); none for a game without one known.
    [[nodiscard]] virtual std::optional<std::uint32_t> pause_mode() const { return std::nullopt; }

    // The value of the game's mode word while the weapon quick select is open over play: the
    // world goes on under it with the gameplay camera, so the Field of View stays; none for a
    // game whose quick select keeps the play mode.
    [[nodiscard]] virtual std::optional<std::uint32_t> quick_select_mode() const {
        return std::nullopt;
    }

    // The value of the game's mode word while a freeze screen is up over a level (help, prompts,
    // a mod's own freeze: the world drawn again as it stopped); like the pause menu's, the Field
    // of View keeps the world under it as it was frozen. None for a game without one known.
    [[nodiscard]] virtual std::optional<std::uint32_t> freeze_mode() const { return std::nullopt; }

    // Returns the executable's address of the particle updates, one per particle type byte
    // (relocated when read); 0 for a game without them.
    [[nodiscard]] virtual std::uint32_t particle_updates() const { return 0; }

    // The game's dead zone on each stick axis, as its pad code reads the bytes: an axis counts
    // from {inner} away from 0x7F and is full {span} beyond (platform/pad.h's StickDeadZone);
    // {0, 0} for a game without a known one.
    [[nodiscard]] virtual std::array<int, 2> stick_dead_zone() const { return {0, 0}; }

    // Where the gold bolt preview reads the game's numbers; none for a game without one.
    [[nodiscard]] virtual std::optional<GoldBoltReads> gold_bolt_reads() const {
        return std::nullopt;
    }

    // Developer tools: what of the game's state a diagnostics recording carries beside its
    // snapshots, as a JSON value ("" for nothing), read each tick from `ram` and the tick's `state`
    // while a recording runs. It may watch the next tick through `input.game`; diagnostics_off()
    // stops that.
    [[nodiscard]] virtual std::string diagnostics(
        std::span<const std::uint8_t> /*ram*/,
        int /*level*/,
        const GameState& /*state*/,
        const DiagnosticsInput& /*input*/
    ) const {
        return {};
    }

    // Developer tools: the recording has ended; what diagnostics() watched is let go.
    virtual void diagnostics_off(const DiagnosticsInput& /*input*/) const {}

    // Projectile contact parameters for enhanced water, independent of render visibility.
    [[nodiscard]] virtual std::optional<std::array<float, 2>>
    water_projectile(int /*class_id*/) const {
        return std::nullopt;
    }

    // Visual attachments to enhanced water; collision and gameplay poses stay untouched.
    [[nodiscard]] virtual bool floats_on_water(int /*class_id*/) const { return false; }

    // Whether the game drives the controller's motors. Ratchet & Clank's never does, so its
    // menu shows the vibration settings greyed out.
    [[nodiscard]] virtual bool has_rumble() const { return true; }
};

// Returns the profile of the game version `game` (its port id, "rac1-pal"), which lives as long as
// the program. Defined once in each game's program, by the game's folder.
const GameProfile& game_profile(std::string_view game);

}  // namespace openrac::host
