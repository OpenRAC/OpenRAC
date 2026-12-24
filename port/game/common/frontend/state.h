// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frontend's shared state: the window, the renderer and the scene the game drew (State, behind
// `g`), the tick kept for the frames drawn between ticks (Kept), and when frames reach the display
// (Pacing, `pacing`), and the functions frontend.cpp and frontend/*.cpp call across files. The
// frontend is cut into files by concern around this one state, and each file reaches it here.
//
// Internal to the frontend: only frontend.cpp and frontend/*.cpp include this header. Anything
// else talks to the window through frontend.h. The state is file-global as it was in frontend.cpp;
// it becomes an object passed to what needs it later (CODING_CONVENTIONS.md, section 11.4).

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/stats.h"
#include "enhanced/fsr3/fsr3.h"
#include "enhanced/game/scripted_moby_colour.h"
#include "enhanced/renderer/agx.h"
#include "enhanced/renderer/bloom.h"
#include "game/common/controls_store.h"
#include "game/common/debug_camera.h"
#include "game/common/frontend/backdrop.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/render_worker.h"
#include "game/common/frontend/sleeping_mobys.h"
#include "game/common/frontend/tick_picture.h"
#include "game/common/profile.h"
#include "openrac/guest.h"
#include "openrac/openrac_mod.h"
#include "platform/input.h"
#include "platform/window.h"
#include "renderer/effects/haze.h"
#include "renderer/effects/photo_dof.h"
#include "renderer/effects/screen_effect.h"
#include "renderer/effects/shadows.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/renderer.h"
#include "renderer/ui/overlay_list.h"
#include "scene/level.h"
#include "scene/level_renderer.h"
#include "scene/moby_shadow.h"
#include "scene/moby_skin.h"
#include "scene/object_picker.h"
#include "scene/prop_rig.h"
#include "scene/special_acquisition.h"
#include "settings.h"

union SDL_Event;
struct ImDrawData;

namespace openrac::renderer {
class DirectRenderer;
}

// The environment's variables (common/env.h), named here only for env_string's declaration.
namespace openrac::env {
enum class Var : std::uint16_t;
}  // namespace openrac::env

namespace openrac::frontend {

// A posed moby's identity between ticks: its address and the model it is drawn as. A moby the game
// gives another class (Veldin's walkers take class 7938's data), a moby slot reused by another
// class and a moby's bangles share an address but not a skeleton: a frame between ticks must not
// blend one skeleton's palette into another's mesh.
constexpr std::uint64_t pose_key(std::uint32_t address, std::uint32_t model) {
    return (std::uint64_t{model} << 32) | address;
}

// One tick's scene, as frame() read it from the game, for the frames drawn until the next tick
// (between), and the last tick's camera and moby matrices to move them from.
struct Kept {
    int level = -3;                // the level the mobys belong to: another one starts over
    bool backdrop = false;         // The scenery comes from a map outside the running program.
    bool gameplay_camera = false;  // The level was in normal play when this camera was captured.
    bool cutscene = false;         // Captured game state, never queried by the render worker.
    // The game's state this tick and the last.
    host::GameState state, prev_state;
    // Whether each of them was read.
    bool has_state = false, has_prev_state = false;
    // The mobys drawn this tick, as instances.
    std::vector<scene::Instance> live;
    std::vector<std::uint32_t> addresses;  // each live moby's address, for its last matrix
    // Split screen drawn in one capture: the views that draw each live instance (bit n: view n,
    // frontend/view_mobys.h); empty when every view draws every one.
    std::vector<std::uint8_t> live_views;
    // Each moby's matrix the last tick, by address.
    std::unordered_map<std::uint32_t, renderer::Mat4> prev_matrices;
    // Each moby's move the tick before the last (from two ticks ago to prev_matrices), where both
    // ticks had it, and the eye's (prev_state's from the one before): a frame between ticks moves
    // a thing that moves farther than a step in a tick but keeps its pace (geometry.h same_moby).
    std::unordered_map<std::uint32_t, renderer::Vec3> prev_paces;
    std::optional<renderer::Vec3> camera_pace;
    // Each moby's world bounding sphere the last tick, by address.
    std::unordered_map<std::uint32_t, std::array<float, 4>> prev_spheres;
    // The skinning matrices of this tick's poses.
    std::vector<scene::LevelScene::JointColumns> palette;
    // The authored shadow proxies this tick and the last.
    std::vector<renderer::ShadowCapsule> shadows, prev_shadows;
    // The moby that owns those proxies, this tick and the last.
    std::uint32_t shadow_moby = 0, prev_shadow_moby = 0;
    // The shadow's direction and heights, this tick and the last.
    scene::MobyShadowState shadow_state, prev_shadow_state;
    std::vector<renderer::ShadowSet> shadow_sets, prev_shadow_sets;  // Other casters'
    // Whether the hero is in the air, when the game profile can tell.
    std::optional<bool> hero_airborne;
    // Where each of the hero's two hands meets the water this tick, if it does.
    std::array<std::optional<renderer::Vec3>, 2> water_hands{};
    // ShrubProc's choice for the last tick that ran the world (LevelScene::set_shrub_draws).
    std::vector<scene::ShrubDraw> shrubs;
    // The ties' and the shrubs' matrices the last tick that ran the world left
    // (LevelScene::move_scenery).
    scene::GameScenery scenery;
    // The ties' and shrubs' matrices the tick before, when it was the one before (a frame between
    // ticks moves a moved one from there).
    std::array<std::vector<std::array<float, 12>>, 2> prev_scenery;
    // The last tick's poses, by moby and the model it was drawn as (pose_key): where its joints
    // start in prev_palette and how many.
    std::vector<scene::LevelScene::JointColumns> prev_palette;
    std::unordered_map<std::uint64_t, std::pair<int, int>> prev_poses;
    std::vector<int> joints;            // each live moby's joints in `palette` (0 without a pose)
    std::vector<std::uint8_t> packets;  // the 2D path
    // How many bytes of `packets` come before the world.
    std::size_t before_world = 0;
    // The effect strips' vertices, the strips, the water's impulses and the effect quads of this
    // tick.
    std::vector<renderer::EffectVertex> strip_vertices;
    std::vector<renderer::EffectStrip> strips;
    std::vector<renderer::WaterImpulse> water_impulses;
    std::vector<renderer::EffectQuad> effects;
    // The textures the effect quads upload.
    std::vector<renderer::ImageUpload> effect_uploads;
    // The images the tick's native quads sample (EffectQuad::image), decoded when they were drawn.
    std::vector<renderer::UiImage> effect_images;
    // The last tick's corners of each effect quad with an id (EffectQuad::id), when that tick was
    // the one before (GameProfile::interpolates_effect_quads): a frame between ticks moves the
    // quad from them (scene_hud.cpp). The tick the effects were kept on (Kept::frame).
    std::unordered_map<std::uint32_t, std::array<std::array<float, 4>, 4>> prev_effect_corners;
    std::uint64_t effects_frame = ~0ull;
    // The sky shells drawn this tick, eight slots with a bit each in sky_shell_mask.
    std::array<renderer::Mat4, 8> sky_shells{};
    unsigned sky_shell_mask = 0;
    // The shells drawn this tick before its sky sprites, a bit each (sky_sprite).
    unsigned sky_shells_under_sprites = 0;
    // The tick before's shells, where it was the one before (keep_effects): a frame between ticks
    // turns each from there (scene_hud.cpp).
    std::array<renderer::Mat4, 8> prev_sky_shells{};
    unsigned prev_sky_shell_mask = 0;
    // The 2D layer's quads drawn natively this tick.
    std::vector<renderer::UiQuad> ui_quads;
    // The frame recorder's commands the tick's 2D path draws, and where (capture_2d_path,
    // docs/port/FRAME_RECORDER.md): FrameInput::recording, splices, splices_before_world.
    renderer::FrameRecording recording;
    std::vector<renderer::FrameSplice> splices;
    std::size_t splices_before_world = 0;
    // The split-screen views the game drew last (FrameRecorder::latest's), drawn by
    // frontend/split_views.cpp: not `recording`'s, which is the one the 2D path's list was built
    // with and can be older.
    std::vector<renderer::FrameView> views;
    // The mods' heat haze (interface 1.12): each patch's place (x, y, z), radius and strength.
    std::vector<std::array<float, 5>> haze;

    // Mobys the game drew into a texture with a camera of its own (the vendor's screens): each
    // drawn at its marker in the 2D path (renderer::FrameInput::target_mobys). `on_screen`: a
    // menu's, drawn on the screen over a world drawn under it (world_under_menu) at its marker
    // (renderer::FrameInput::screen_mobys).
    struct TargetMoby {
        // The moby's game address.
        std::uint32_t address = 0;
        // The moby as drawn.
        scene::Instance instance;
        // The game's state with the moby's own camera.
        host::GameState camera;
        // A menu's moby drawn on the screen, not into a texture.
        bool on_screen = false;
        // The vendor preview item it shows, -1 for none.
        int preview_item_class = -1;
        // Copied on the game thread; graphics never reads a live mod registry.
        std::optional<openrac_visual_frame> visual_frame{};
    };

    std::vector<TargetMoby> target_mobys;
    // The picture of each of the level's swapped textures the game has loaded
    // (GameProfile::texture_variants; -1 keeps the one bound).
    scene::TextureVariants texture_variants{-1, -1};
    // The world layers drawn this tick: bit n for renderer::Bucket n (kWorldLayers).
    std::uint32_t draws = 0;
    // The tick's camera has a forward axis.
    bool has_camera = false;
    // The world was drawn under a menu (State::world_under_menu): the menu's picture of the frame
    // is this tick's world.
    bool world_under_menu = false;
    // The game drew this tick's world only to read its frame back (openrac_game_play's
    // world_read_back): the frame is drawn for the read, then shows the picture before it.
    bool world_read_back = false;
    // A movie's tick (frontend::set_movie_playing).
    bool movie = false;
    // The widest this cutscene (or flight) is shown in, the shape it was framed for; none while
    // the picture keeps the player's shape.
    std::optional<float> scene_aspect;
    // The scene crop this tick and the tick before (frontend::set_scene_crop, 0-1): frames between
    // them blend the two.
    float scene_crop = 0.0f;
    float prev_scene_crop = 0.0f;
    // What the mods' overlays are drawn over (mods::overlay_phase, an OPENRAC_OVERLAY_* bit), read
    // on the game's thread when the tick was captured: not asked again when the frame is shown, as
    // a queued frame of play can be shown right after the game opened a menu.
    std::uint32_t overlay_phase = 0;
    // The window frame this tick was kept at (State::index).
    std::uint64_t frame = 0;
};

// Poses and draw properties owned by one CPU capture; nothing refers to live game memory.
struct TickMobys {
    std::vector<scene::Instance> live;                     // Captured world instances.
    std::vector<std::uint32_t> addresses;                  // Game identities, never dereferenced.
    std::vector<int> joints;                               // Joint count per instance.
    std::vector<scene::LevelScene::JointColumns> palette;  // Owned skinning matrices.
    std::vector<renderer::ShadowCapsule> shadows;          // Captured authored shadow proxies.
    std::uint32_t shadow_moby = 0;                         // Identity of the shadow owner.
    scene::MobyShadowState shadow_state;                   // Captured shadow direction and scale.
    std::vector<renderer::ShadowSet> shadow_sets;          // Every other caster's proxies.
    std::vector<Kept::TargetMoby> target_mobys;            // Mobys drawn in private camera spaces.
    // Where each of the hero's two hands meets the water, if it does.
    std::array<std::optional<renderer::Vec3>, 2> water_hands{};
    // Each point-lit moby's third light: colour (w 0), then its world direction (w 0); an
    // instance's moby_light.x carries 256 x (its record + 1) (mesh.vert).
    std::vector<std::array<float, 8>> point_lit;
    // ShrubProc's choice (GameProfile::shrub_draws); none keeps the last tick's.
    std::optional<std::vector<host::ShrubDraw>> shrubs;
    // The ties and shrubs as the game holds them (LevelScene::move_scenery); none keeps the last
    // tick's.
    std::optional<scene::GameScenery> scenery;
    // The views that draw each instance of `live` (Kept::live_views); empty: every view.
    std::vector<std::uint8_t> live_views;
};

// The picture's DMA lists copied from guest RAM and scratchpad in execution order.
struct TickDisplayList {
    // The list's first tag, in game memory, 16-byte aligned.
    std::uint32_t root = 0;
    // The data its tags send, in order.
    std::vector<std::uint8_t> vif;
    // Each tag's game address, and where its data starts in `vif`.
    std::vector<std::uint32_t> tag_addresses;
    std::vector<std::size_t> tag_offsets;
    // Where in `vif` each run of data starts and its game address, for the coverage report.
    std::vector<std::pair<std::size_t, std::uint32_t>> origins;
};

// Mobys drawn by a list with its own camera, possibly into a narrow texture target.
struct MarkedMobys {
    // The first moby's game address, from the moby marker.
    std::uint32_t first = 0;
    // How many mobys the marker covers.
    std::uint32_t count = 0;
    // Drawn while the frame was a buffer narrower than the picture (under 512 pixels).
    bool narrow = false;
};

// A display list decoded into what the renderer draws: the 2D path, effects and their markers,
// uploads, and the frame recorder's commands it matched. A value; frame() makes it on the game's
// thread.
struct DecodedDisplayList {
    // An effect quad's marker in the 2D path, with the GS state it was drawn in.
    struct QuadMark {
        // The quad's generation (bits 20 and up) and its index (bits 0-19).
        std::uint32_t marker;
        // The TEST and ZBUF registers then.
        std::uint64_t test, zbuf;
        // Whether a ZBUF write was seen before the marker.
        bool zbuf_seen;
    };

    // The 2D path's GIF packets.
    std::vector<std::uint8_t> packets;
    // The effect strips' vertices and the strips.
    std::vector<renderer::EffectVertex> strip_vertices;
    std::vector<renderer::EffectStrip> strips;
    // The images the list uploads, and the images its native quads sample.
    std::vector<renderer::ImageUpload> uploads;
    std::vector<renderer::UiImage> images;
    // Each effect quad's marker, in the order drawn.
    std::vector<QuadMark> quad_marks;
    // Each group of mobys drawn with a camera of its own.
    std::vector<MarkedMobys> texture_mobys;
    // Each recorded command's tag (renderer::place_commands), or renderer::kDropped.
    std::vector<std::size_t> placements;
    // Where the world starts in `packets`; SIZE_MAX for none.
    std::size_t before_world = SIZE_MAX;
    // The first render into a texture in `packets`; SIZE_MAX for none.
    std::size_t first_offscreen = SIZE_MAX;
    // The world's marker in `packets`; SIZE_MAX for none.
    std::size_t world_marker = SIZE_MAX;
    // The first moby marker in `packets`; SIZE_MAX for none.
    std::size_t moby_marker = SIZE_MAX;
    // The frame recorder's commands that built this list, its splices and its split-screen views.
    renderer::FrameRecording recording;
    std::vector<renderer::FrameSplice> splices;
    std::vector<renderer::FrameView> views;
    // The recorder's serial and revision at the decode: a later decode is needed when they change.
    std::uint64_t recorder_serial = 0;
    std::uint64_t recorder_revision = 0;
    // The generation of the 2D layer's quads the list names, if it names one.
    std::optional<std::uint32_t> quad_generation;
    // The recorder matched a recording to this list.
    bool matched_recording = false;
};

// The producer's next scene while the worker owns the previous rendered snapshot.
// Only the game thread touches this single optional slot; frame() consumes it after finish_render().
struct PreparedTick {
    host::GameState state;           // Owned camera, visibility and game-object values.
    std::optional<TickMobys> mobys;  // Owned instances and poses for that camera.
    // The game's display list for that tick, as copied.
    TickDisplayList display_list;
    // That list decoded ahead of the tick, when it was.
    std::optional<DecodedDisplayList> decoded;
    int level = -1;      // Pins the interpretation to the loaded level's immutable models.
    double seconds = 0;  // CPU capture wall time, measured before the graphics handoff.
};

// Presentation metadata produced with a snapshot and consumed on the window thread after finish().
struct PicturePlace {
    Box box{};             // The picture's rectangle.
    int window_width = 0;  // The window's drawable size.
    int window_height = 0;
    bool blurred_bars = false;  // The bars around it show the picture blurred, not black.
};

struct FramePresentation {
    // When a swap began and when it returned.
    struct SwapTimes {
        // When the swap call began.
        std::chrono::steady_clock::time_point started;
        // When it returned.
        std::chrono::steady_clock::time_point finished;
    };

    std::int64_t source_frame =
        -1;  // Captured render snapshot, correlating handoff and presentation breadcrumbs.
    std::chrono::steady_clock::time_point started{};  // Beginning of this displayed frame's work.
    std::chrono::steady_clock::time_point
        finished{};           // Worker completion, excluding handoff idle time.
    renderer::Camera camera;  // Camera of the submitted scene, for the debug UI.
    bool has_camera = false;  // The scene drew a world with that camera.
    // The phase the mods' overlays are drawn for (Kept::overlay_phase), fixed when the frame is
    // submitted; 0 for a picture left standing (keep_picture).
    std::uint32_t overlay_phase = 0;
    // The world was drawn live under a menu (Kept::world_under_menu): `camera` matches the picture.
    bool world_under_menu = false;
    // What the mods draw under the game's 2D in this frame (OPENRAC_OVERLAY_UNDER_HUD, interface
    // 1.41), recorded on the window thread at submission and drawn before the HUD.
    renderer::ui::OverlayList under_hud;
    // Window-thread ImGui output recorded at queue time, drawn above the finished picture.
    std::shared_ptr<const ImDrawData> debug_draw_data;
    std::optional<SwapTimes> worker_swap;  // Completed by the worker when it owns presentation.
    // The frame's profiling marks, handed from the window thread to the worker.
    stats::FrameContext profile;
    CameraDebugFrame
        camera_debug;  // Window-thread inputs fixed before handing the scene to the worker.
    // The object picker's snapshot: the mobys, their palette, the level and the world layers drawn.
    std::vector<scene::Instance> picker_live;
    std::vector<renderer::Mat4> picker_palette;
    int picker_level = -1;
    unsigned picker_layers = 0;
    bool freecam = false;   // Set by the renderer when it applies freecam to this frame.
    int camera_level = -1;  // Level that supplied the rendered camera.
    // The level's default sun and fill directions, for the debug readouts.
    std::array<std::optional<renderer::Vec3>, 2> default_light_directions;
    std::array<renderer::Vec3, 2> default_light_colours{};
    std::uint64_t tick = 0;  // Submitted window-frame number, including interpolation metadata.

    int window_width = 0;   // Drawable window extent, read on the window thread.
    int window_height = 0;  // Drawable window height.
    int width = 0;          // Internal render target width.
    int height = 0;         // Internal render target height.
    float aspect = 0;       // Requested picture aspect.
    float alpha = 1;        // Interpolation amount fixed at submission.
    // The late camera latch's turn of the interpolated camera (frontend/camera_latch.h), fixed at
    // submission: radians about the world's up axis, through the pivot.
    float latch_yaw = 0;
    renderer::Vec3 latch_pivot{};
    float latch_pitch = 0;      // then radians up about the camera's side axis (CameraTurn::pitch)
    Box box{};                  // Picture rectangle in the window.
    bool blurred_bars = false;  // The bars around it are blurred (PicturePlace).

    bool first = false;  // First displayed frame for this game tick.
    // The frame drew with enhanced graphics.
    bool enhanced_graphics = false;
    bool dump_draws = false;    // Draw diagnostics captured before graphics ownership transfers.
    bool measure_cost = false;  // Enables the deliberately blocking frame-cost diagnostic.
    double scene_seconds = 0;   // Snapshot interpolation and pose upload time.
    double record_seconds = 0;  // World and native HUD command recording time.
    double gpu_seconds = 0;     // Blocking diagnostic GPU completion time.
    unsigned shown = 0;         // Resolved world framebuffer, filled by the render job.
};

// The scene the render worker records. The frontend pins its resources across each handoff.
struct SceneRenderState {
    // The game's id, as the command line named it.
    std::string game;
    // The game's profile; it outlives the frontend.
    const host::GameProfile* profile = nullptr;
    // The world renderer, made per level.
    std::unique_ptr<renderer::Renderer> renderer;
    // Temporal reconstruction, made when first wanted.
    std::unique_ptr<enhanced::Fsr3> temporal;
    // The enhanced bloom, tone mapping preview, heat haze and photo depth blur passes.
    enhanced::Bloom bloom;
    enhanced::AgxPreview agx;
    renderer::Haze haze;
    renderer::PhotoDof photo_dof;
    // The frame the world is drawn into.
    renderer::FrameBuffer frame;
    // The last frame the game drew its world in, for menus and background readbacks.
    renderer::FrameBuffer last_world;
    // The picture on the screen before a world the game drew only to read back
    // (Kept::world_read_back), put back on the frame once that world is drawn.
    renderer::FrameBuffer shown_before;
    // The mod's additional views and the OpenGL framebuffers around their output textures.
    std::array<renderer::FrameBuffer, 4> views;
    // Each view's output texture and the framebuffer around it.
    std::vector<std::pair<unsigned, unsigned>> view_targets;

    // Split screen (frontend/split_views.cpp): each local player's view's world as last drawn, the
    // recorded layout and whether it holds one. Forgotten at the first tick with no view's world
    // or when the next view's layout no longer fits the retained pictures.
    struct SplitView {
        // The view's world as last drawn.
        renderer::FrameBuffer picture;
        renderer::FrameView layout;  // Source rectangle and screen size of the retained picture.
        // `picture` holds a drawn view.
        bool held = false;
    };

    std::array<SplitView, renderer::kFrameViews> split_views;
    // Post-pass resources belong to the renderer/context; their sources are individual view pictures.
    renderer::ScreenEffects split_screen_effects;
    // The level's data, its scene and the debug camera.
    scene::LevelData level;
    scene::LevelScene scene;
    DebugCamera debug_camera;
    // Fall back to the last usable world camera when a tick supplies a bad one.
    std::optional<renderer::Camera> good_camera;
    // Frames in a row the guard refused, and runs logged this session.
    std::uint64_t refused_camera_frames = 0;
    int refused_camera_logs = 0;
    // The tick whose world was last kept in `last_world`, 0 for none.
    std::uint64_t last_world_tick = 0;
    // The tick whose first frame kept `shown_before`, 0 for none.
    std::uint64_t shown_before_tick = 0;
    // The last tick drew a page menu's read-back picture.
    bool last_tick_menu = false;
    // Frames are drawn over `last_world` while a page menu's picture is not there yet.
    bool hold_last_world = false;
    // This tick's picture stands as the last one (TickPicture::Repeat).
    bool repeat_frame = false;
    // This tick's 2D is drawn over the last picture (TickPicture::Overdraw).
    bool overdraw = false;

    // Returns whether enhanced graphics can draw: the GPU allows it. Classic needs nothing more.
    [[nodiscard]] bool enhanced_graphics_available() const;
    // Returns whether the level's probe lighting is ready too, for bounced light.
    [[nodiscard]] bool bounced_light_available() const;
};

// Window, input and tick capture live on the producer thread.
struct State {
    // The colours scripts give mobys.
    ScriptedMobyColours scripted_moby_colours;
    // Far mobys the game leaves asleep, posed in the picture only (Active distance: Match), and
    // the level their clocks belong to.
    SleepingMobys sleeping_mobys;
    // The level `sleeping_mobys` was posed for.
    int sleeping_level = -100;
    // The folder the levels are read from.
    std::filesystem::path levels;
    // SDL, the window and the player's input.
    std::unique_ptr<platform::Platform> sdl;
    std::unique_ptr<platform::Window> window;
    platform::Input input;
    controls::Store controls;     // the player's controls files, applied to `input`
    bool capture_wanted = false;  // a mod's asking (capture_mouse)
    bool keyboard_taken = false;  // a mod took the keyboard (take_keyboard)
    // The scene the render worker records.
    SceneRenderState render;
    Backdrop backdrop;  // A menu can request a map for this tick only.
    // The renderer owns the HUD, which consumes uploads on skipped ticks.
    renderer::DirectRenderer* hud = nullptr;
    renderer::FrameBuffer picture;  // show_picture's: a movie frame, a boot still
    bool intro_playing = false;     // play_intro's pictures: no touch pad or overlay over the logo
    // The mods' prop meshes held for this level (interface 1.12, mods::prop_meshes): each one's
    // model in `level` and in `scene` (the same index in both, LevelScene::align_models). Read
    // with the level for the props that exist when it is read, and added to the scene by
    // load_prop_meshes (frontend/world.cpp) as props ask for new ones. A new level starts them
    // again.
    std::vector<std::pair<std::filesystem::path, std::uint32_t>> prop_models;
    // The skinned ones' skeletons and animations (openrac_api.prop_animate).
    std::vector<std::pair<std::filesystem::path, scene::PropRig>> prop_rigs;
    // The level's mobys drawn as another model (the editor's skins.json beside its placements).
    scene::MobySkins moby_skins;
    // The special items' pickup clips, by item.
    std::map<int, scene::SpecialClip> special_pickup_clips;
    // The Infobot's presentation model in `level`, -1 when none was loaded, and its poses.
    int infobot_pickup_model = -1;
    std::vector<std::vector<renderer::Mat4>> infobot_pickup_poses;
    // The meshes that could not be read this level, so that they are not tried every tick.
    std::vector<std::filesystem::path> prop_failed;
    // The count of mods::prop_meshes_generation() the meshes above were taken at.
    unsigned prop_generation = 0;
    // Whether `level` is uploaded into `scene` and models can be added to both.
    bool prop_scene_ready = false;
    // The debug overlay's object picker.
    scene::ObjectPicker picker;
    int loaded = -2;  // the level whose geometry is uploaded; -2 none
    // The next window frame's number.
    std::uint64_t index = 0;
    // Every image the game sent outside the display list, oldest first, the latest per
    // rectangle: given again to each renderer made (use_level makes a new one per level).
    std::vector<renderer::ImageUpload> images;
    // The camera the game's world renderers drew with this frame (world_drawn), if they ran.
    std::optional<host::GameState> world_camera;
    // ShrubProc's choice read with that camera ("Draw distance: Original"): the main menu's code
    // puts a camera of its own in memory after the title world is drawn.
    std::optional<std::vector<host::ShrubDraw>> world_shrubs;
    // That world was drawn under a menu with its own mobys (world_under_menu): world_camera's
    // mobys are the frame's.
    bool world_under_menu = false;
    // The last world drawn outside a menu was seen with a gameplay camera (Kept::gameplay_camera):
    // the world under the pause menu then keeps the player's Field of View.
    bool paused_from_play = false;
    // Mobys drawn this frame with a camera of their own (mobys_drawn): address, that camera.
    std::vector<std::pair<std::uint32_t, host::GameState>> moby_cameras;
    // Mobys the world's moby pass found hidden this frame (world_hidden), in order: left out of the
    // world, as the game shows some again before the frame ends.
    std::vector<std::uint32_t> world_hidden;
    // Split screen: the game's state when each view's world was drawn since the last capture
    // (recorder::view_camera), for MobyProc's test from each view's camera (pose_mobys).
    std::array<std::optional<host::GameState>, renderer::kFrameViews> view_states{};

    // One-shot blasts captured since the last displayed tick; projectiles are added at capture.
    std::vector<renderer::WaterImpulse> water_impulses;
    // The world effect quads the game drew since the last frame (effect_quad).
    std::vector<renderer::EffectQuad> effects;
    std::vector<renderer::ImageUpload> effect_uploads;  // the quads' textures (EffectQuad::uploads)
    // The native quads' images (material_quad, EffectQuad::image), read when each was drawn.
    std::vector<renderer::UiImage> effect_images;
    // The sky shells the game drew since the last frame, with their matrices (sky_shell).
    std::array<renderer::Mat4, 8> sky_shells{};
    // Bit n is set when shell n was drawn.
    unsigned sky_shell_mask = 0;
    // Bit n is set when shell n was drawn before the first sky sprite (sky_sprite).
    unsigned sky_shells_under_sprites = 0;

    // The live particles the game drew since the last frame (particle): record, texture source.
    struct Particle {
        // The particle's record, as the game holds it.
        std::array<std::uint8_t, 0x40> record;
        // The game addresses of its texture's pixels and palette.
        std::uint32_t pixels, clut;
        // Its texture's side, as a power of two.
        int log2_side;
        std::uint32_t id;              // its slot and type (particle), 0 when not known
        std::uint32_t attachment = 0;  // Position anchor, including particles with no slot history.
        std::uint32_t address = 0;     // its record's game address, 0 when not in game memory
    };

    std::vector<Particle> particles;

    // Textures drawn as their original while a pack's picture of them is read in the background
    // (particle and effect textures): made again, a few a frame, once pictures have arrived.
    struct PackWaits {
        std::vector<std::uint64_t> ids;   // their ids in their map, the oldest first
        std::size_t to_check = 0;         // of those, still to make again
        std::uint64_t pcsx2_version = 0;  // pcsx2_pack::ready_version() when last checked
        std::uint64_t kept_version = 0;   // texture_pack::kept_version() when last checked
    };

    // The particle textures decoded so far (particle_texture): pixels and palette hash -> pool key,
    // for the renderer that holds them.
    std::unordered_map<std::uint64_t, std::uint32_t> particle_textures;
    // The renderer those textures were made for; a new one starts them again.
    const void* particle_textures_for = nullptr;
    // The particle textures waiting for a pack's picture.
    PackWaits particle_waits;
    // The pool keys particle textures took for that renderer: a texture made again takes a new
    // one, never another texture's.
    std::uint32_t particle_keys = 0;
    // The effect textures decoded so far (effect_textures), as particle_textures: pixels and CLUT
    // hash -> pool key. Each effect quad the game drew since the last frame whose texture has a
    // source in game memory: its index in `effects` and that hash (effect_quad).
    std::unordered_map<std::uint64_t, std::uint32_t> effect_textures;
    // How many pool keys the effect textures took; the next texture takes this number.
    std::uint32_t effect_texture_keys = 0;
    // The renderer those textures were made for.
    const void* effect_textures_for = nullptr;
    // The effect textures waiting for a pack's picture.
    PackWaits effect_waits;

    // An effect quad and the hashes of its texture's source.
    struct EffectTextureId {
        // The quad's index in `effects`.
        std::size_t effect;
        std::uint64_t pixels, clut;  // the hashes of each
    };

    // Each effect quad whose texture has a source in game memory.
    std::vector<EffectTextureId> effect_texture_ids;

    // This frame's sources hashed so far: pixels, CLUT, width << 16 | height -> their hashes, and
    // the uploads (EffectQuad::uploads) of the last quad that copied them, which later quads of the
    // same source share (effect_quad).
    struct EffectHashed {
        // The source's pixels, CLUT and size.
        std::array<std::uint32_t, 3> source;
        // Their hashes.
        std::uint64_t pixels, clut;
        // The upload index of the last quad that copied them.
        int uploads;
    };

    std::vector<EffectHashed> effect_hashed;
    // Since the last frame, for the capture's gauges (effect_textures): the effect quads by where
    // their texture's source was found (none, the paging records, remembered).
    std::array<int, 3> effect_sources{};
    // The effect quads' generation (effect_quad_marker): one a tick, so that a display list's quad
    // markers are read only against the quads of the tick that put them there.
    std::uint32_t effect_generation = 1;
    // The last tick's effect quads (before the sky's and the particles' join them), by index, as
    // their GS state: a list drawn a tick behind (sends_display_list) marks those, and this tick's
    // quads take the TEST and ZBUF of the last tick's quads with the same state (capture_2d_path).
    std::vector<std::array<std::uint64_t, 4>> effect_states_before;
    // The sky sprites the game drew since the last frame (sky_sprite): record, TEX0.
    std::vector<std::pair<std::array<std::uint8_t, 0x20>, std::uint64_t>> sky_sprites;
    // The 2D layer's quads drawn natively since the last frame (ui_quad), by marker index.
    std::vector<renderer::UiQuad> ui_quads;
    // The quads of the last ticks that drew any, by generation: a marker names the generation of
    // the tick that recorded it (ui_quad), and a list is drawn with that tick's quads (frame).
    std::uint32_t ui_generation = 0;
    std::array<std::pair<std::uint32_t, std::vector<renderer::UiQuad>>, 4> ui_kept{};
    // The frame recorder (openrac/frame.h, frontend/recorder.cpp): what the game's host C appends,
    // closed at each tick's capture; the port pictures given pixels (openrac_frame_picture_set).
    renderer::FrameRecorder recorder;
    std::unordered_map<std::uint32_t, renderer::UiImage> pictures;
    // How each tick's frames start (frontend/tick_picture.h): the last picture standing (the
    // ticks after the pause menu closes, a list the game has not finished), or under the tick's 2D
    // (a level's tick without a world: the vendor's darkening), else a cleared frame.
    TickPictures tick_pictures;
    bool movie_playing = false;      // set_movie_playing
    bool scene_crop_wanted = false;  // set_scene_crop
    SceneCrop scene_crop;            // The scene crop, tick by tick (geometry.h)
    // What the window is in now of the player's settings (apply_settings): the display mode, the
    // display; the picture's shape; the swap's wait as asked and as the
    // driver took it; whether the sound is held silent (the window lost the keyboard).
    settings::DisplayMode display_mode = settings::DisplayMode::Windowed;
    int monitor = 0;
    settings::Aspect aspect = settings::Aspect::Standard;
    int aspect_custom_x = 0;
    int aspect_custom_y = 0;
    platform::SwapInterval swap_asked = platform::SwapInterval::VSync;
    platform::SwapInterval swap = platform::SwapInterval::VSync;
    bool muted = false;
    // The window was opened for HDR output (the settings' `hdr` was not off), or is a Metal one,
    // which can turn to HDR at any time: only then can it be turned on (apply_hdr).
    bool hdr_at_start = false;
    // What the window's display said of HDR when apply_hdr last asked (for hdr_status).
    hdr::Display hdr_display;
    // The tick's own frame was left undrawn this many ticks in a row (frame(): the game is late).
    int skipped = 0;
    // The producer retains the latest captured scene for interpolation; jobs share its immutable storage.
    std::shared_ptr<Kept> kept = std::make_shared<Kept>();
    std::optional<PreparedTick> prepared_tick;    // At most one owned next-frame CPU capture.
    std::unique_ptr<RenderWorker> render_worker;  // Single-slot Vulkan world renderer, or none.
    std::shared_ptr<FramePresentation>
        pending_frame;  // Window-thread owned; worker writes its result.
    std::optional<renderer::Camera> presented_free_camera;  // For the queued debug readouts.
    std::vector<renderer::ImageUpload>
        pending_images;  // Game-thread uploads held until the worker finishes.
    std::vector<renderer::ImageUpload>
        images_after_list;       // Sent again a capture later (GameProfile::images_outlast_list).
    bool render_failed = false;  // A caught render error terminates the frontend cleanly.
};

// The frontend's state: made by open, dropped by close (frontend.h); null before and after.
// Game collection, pacing and the window belong to the window thread. While a job is pending,
// only the render worker changes renderer, scene, temporal, frame and retained-world GPU state.
// CPU preparation may read level models and shadow availability, immutable until a level change.
// The producer drains the worker before resource changes, readbacks, UI drawing or destruction.
// NOLINTNEXTLINE(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables): used across game/common outside this pass; renamed when the state becomes an object (11.4)
extern std::unique_ptr<State> g;

// When frames reach the display, for drawing between ticks (set_tick, between): the tick the kept
// scene belongs to and the game's tick length; the last swap that waited (a refresh) and the
// display's refresh interval; what drawing a frame costs before its swap.
struct Pacing {
    // When the kept tick came, and the game's tick length (50 ticks a second at start).
    std::chrono::steady_clock::time_point tick{};
    std::chrono::duration<double> period{0.02};
    // The last swap that waited for a refresh; the clock's epoch for none.
    std::chrono::steady_clock::time_point last_swap{};
    double interval = 0.0;  // seconds; 0 when the display does not say
    // The display's refresh rate is to be read again: at start, and whenever the window says its
    // display or that display's mode changed (window_event), not by asking every so many frames.
    bool interval_stale = true;
    double cost = 0.004;       // seconds
    double cost_spread = 0.0;  // seconds: how much the cost moves from frame to frame, smoothed
    std::chrono::duration<double> late{0.0};  // how long after its time the tick came (set_tick)
    // The game's work for a tick (set_tick), the longest of late, ebbing a tenth a tick: seconds.
    double tick_work = 0.0;
    float last_alpha = -1.0f;  // how far between ticks the last frame was drawn
    // How long after its tick the last tick's own frame was to be shown, seconds (between_limit).
    double first_shown = 0.0;
    // When the frame cap lets the next frame start, or (CapEdge::Present, cap_edge) when it is to
    // be shown.
    std::chrono::steady_clock::time_point due{};
    // The kept tick has not been drawn yet (the cap held its own frame back): the next frame drawn
    // is its first.
    bool first_pending = false;
};

// When frames reach the display, for the window's whole life. Only the thread that opened the
// window touches it.
// NOLINTNEXTLINE(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables): used by debug/ outside this pass; renamed when the state becomes an object (11.4)
extern Pacing pacing;

// Where a scripted run is (port/tools/regress): the game mode as frame() last read it, and the
// window frame at which the player got control (-1 before). Control is a level's game mode 0 (play)
// held for kControlHold ticks in a row: a level's program can show mode 0 for a few ticks between
// loading and its arrival scene, and those are no control.
constexpr int kControlHold = 30;

// Where a scripted run is: see g_route.
struct Route {
    // The level frame() last read, -1 outside a level.
    int level = -1;
    // The game mode frame() last read.
    int mode = -1;
    // Ticks in a row of a level's play mode (0).
    int streak = 0;
    // The window frame the player got control at, -1 before.
    std::int64_t control = -1;
    // The window frame at which what plays now became skippable (-1 while nothing can be skipped):
    // OPENRAC_PRESS's s entries count from it, so a skip falls on the same tick of a scene in every
    // version, wherever the scene starts in window frames.
    std::int64_t skippable_from = -1;
};

// Where a scripted run is, as frame() last read it (frontend.cpp).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): set by frontend.cpp outside this pass; moves into an object with the state (11.4)
extern Route g_route;

// The pad of a scripted run from a file, or written to one (OPENRAC_RECORD, OPENRAC_REPLAY and
// OPENRAC_WALK, record.cpp): called with pad 0 as each tick reads it, and with the camera's forward
// row, which the walk steers by.
void scripted_pad(std::uint16_t& buttons, std::uint8_t analog[4]);
void scripted_view(const float forward[3]);

// OPENRAC_SHOT=EVERY:PATH: a PNG of every EVERY-th frame, written to PATH<frame>.png.
struct Shots {
    std::uint64_t every = 0;  // 0: no shots (unset, no ':', or EVERY not above 0)
    std::string prefix;       // PATH, what the frame's number and .png follow

    // Returns whether `frame` is one to take.
    [[nodiscard]] bool due(std::uint64_t frame) const { return every > 0 && frame % every == 0; }
};

// Whether Start would skip what is playing now (frontend.cpp).
bool skippable();

// Returns the frame number `var` names, read as std::strtoull reads it, or nothing when it is
// unset (frontend.cpp).
std::optional<std::uint64_t> env_frame(env::Var var);

// Returns OPENRAC_SHOT read, once (frontend.cpp).
const Shots& shots();

// Whether a development switch keeps one frame a tick whatever the settings say (frontend.cpp).
bool one_frame_a_tick();

// Swaps the window's buffers for `frame`, with no debug overlay over it.
void swap_rendered_frame(std::int64_t frame);
// Runs `job` on the render thread when there is one, else here, and waits for it. Throws when the
// render thread fails.
void run_vulkan_graphics(
    std::function<void()> job,
    std::int64_t frame = -1,
    std::source_location submitted_at = std::source_location::current()
);
#if defined(OPENRAC_IOS)
// Finishes the GPU's work before iOS sends the app to the background; a failure marks rendering
// failed.
void drain_graphics_for_background();
#endif

// Shows `framebuffer` (width x height) at `place` in the window, bars around it; `flip`: its first
// row is the top (frontend.cpp).
void present(unsigned framebuffer, int width, int height, const PicturePlace& place, bool flip);

// Returns the value `var` was set to as a string of its own, or nothing when it is unset
// (frontend.cpp).
std::optional<std::string> env_string(env::Var var);

// The picture's shape now: the player's setting for the window as it is, or the movie's or 4:3
// cutscene's while one plays (frontend.cpp).
float picture_aspect(int window_width, int window_height);

// The picture's place in the window now: the player's picture, or the movie or 4:3 cutscene inside
// it while one plays (frontend.cpp).
Box picture_box(int window_width, int window_height);

// picture_box, with the window's size and the player's bars around the picture (frontend.cpp).
PicturePlace picture_place(int window_width, int window_height);

// Whether a swap waits for a refresh: the player's vsync setting, unless one frame is drawn a tick
// (frontend.cpp says why).
platform::SwapInterval wanted_swap();

// The platform's display mode for the player's setting (frontend.cpp).
platform::DisplayMode window_mode(settings::DisplayMode mode);

// Puts the player's display settings into effect on the window: the display mode, display and
// fullscreen size, the picture's shape, the swap's wait (frontend/window.cpp).
void apply_settings();
// HDR output as the settings and the window's display ask (common/hdr.h): called with
// apply_settings, at the window's opening and when the display's HDR changes.
void apply_hdr();

// Handles the window's own events and keys, which the game never sees: true when `event` was one
// of the keys (frontend/window.cpp).
bool window_key(const SDL_Event& event);

// Draws the on-screen pad over the frame, inside the screen's safe area (frontend/input.cpp).
void draw_touch_pad(int window_width, int window_height);

// Captures the cursor as the mods ask for it, while nothing else has the mouse
// (frontend/input.cpp).
void apply_mouse_capture();

// Hands each waiting window event to the window's own keys, the debug overlay, the debug menu or
// the game's input, then applies the mouse capture. False once the window was closed, and then the
// capture is left as it is (frontend/frame.cpp).
bool route_window_events();

// The directional light bank, in the executable's terms (relocated to the loaded program's copy);
// 0 for a game without one (frontend/world.cpp).
gaddr light_bank_address();
gaddr light_bank_in_ram();
// Where the game keeps its occlusion data, in the executable's terms and as relocated; 0 for a game
// without it (frontend/world.cpp).
gaddr occlusion_address();
gaddr occlusion_in_ram();

// Uploads level `number`'s geometry and makes the renderers that draw it. Below 0 the boot program
// runs: the title world (level 0 where it was not extracted), or at -2 the flight between planets
// where it was (frontend/world.cpp).
void use_level(int number);

// Loads the meshes props asked for since the last call into the level and the scene that are up,
// without reading the level again. With no frame in flight, on the thread that owns the graphics
// (frontend/world.cpp).
void load_prop_meshes();

// Configures the level shadow passes on the thread that owns the renderer.
void configure_level_shadows(SceneRenderState& owner, int level);

// Reads level `number`'s files on another thread for use_level to take when the level comes: the
// flight between planets reads its destination's while it plays (frontend/world.cpp).
void preload_level(int number);

// The sky sprites the game drew since the last frame, as effect quads seen from `state`'s camera,
// put first among the frame's effect quads: drawn behind everything (frontend/world.cpp).
void sky_sprite_quads(const host::GameState& state);

// The particles the game drew since the last frame, as effect quads back to front, seen from
// `state`'s camera; their textures read from `ram` (frontend/world.cpp).
void particle_quads(std::span<const std::uint8_t> ram, const host::GameState& state);
// The effect quads' textures at keys of their own, by content, and a capture's gauges of them.
void effect_textures();

// Whether the frame cap lets a frame start now (frontend/interpolation.cpp).
bool frame_due(std::chrono::steady_clock::time_point now);

// Records an owned scene on the exclusive graphics owner thread; no game RAM is accessed.
// The caller pins `owner` and its static level until this function and its callbacks return.
void render_scene(
    SceneRenderState& owner,
    const Kept& snapshot,
    const settings::Settings& graphics,
    FramePresentation& output,
    bool views_begun = false
);

// Draws the kept tick, the camera and mobys part way from the last tick's to its own (as far as
// the refresh it will be shown at is between them, when frames are drawn between ticks), and shows
// it. `first`: the tick's own frame (shots, the frame read back by store_image). `held`: the game
// sent nothing this tick (keep_picture): a picture left standing, with no mod's overlay on it
// (frontend/interpolation.cpp).
void draw_kept(bool first, bool held = false);

}  // namespace openrac::frontend
