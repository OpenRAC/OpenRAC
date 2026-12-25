// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads the mobys of a tick, a step at a time (pose_mobys): moby_poses.cpp says which are drawn and
// poses them, moby_models.cpp gives each its model and place, moby_look.cpp its light, fade and
// shadow, moby_extras.cpp adds the port's own: the Infobot's pickup and the mods' props.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "game/common/frontend/frame_internal.h"
#include "game/common/frontend/hero_shadows.h"
#include "game/common/frontend/menu_layers.h"
#include "game/common/frontend/state.h"
#include "game/common/profile.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/moby_shadow.h"
#include "polaris/features/scene/moby_skin.h"

#ifdef OPENRAC_LIGHT_AUTHORING
#include "polaris/enhanced/lighting/object_lights.h"
#endif

namespace openrac::frontend {

// A class of the level: its number, its model and whether a mod's or an edit's model replaced it.
using ClassModel = std::map<int, std::pair<std::uint32_t, bool>>::value_type;

// A moby on its way to the picture: what each step found out about it.
struct DrawnMoby {
    const host::LiveMoby& moby;  // The game's moby.
    bool extra = false;          // Not in the game's list, but drawn by it.
    bool own_camera = false;     // Drawn with a camera of its own (a menu's, the vendor's).
    bool light_only = false;     // Out of view, kept for a light on it.
    // Its fade by distance (0x80: none), nothing when it is too far to be drawn.
    std::optional<std::uint8_t> distance_fade = std::uint8_t{0x80};
    std::uint8_t drawn_views = 0xFF;  // The views it is drawn in (view_mobys.h).

    // The mesh a mod draws in its place, null for none, and that mesh's model.
    const mods::MobyModelDraw* mod_model = nullptr;
    std::uint32_t mod_model_index = 0;

    // The item a mod shows in its place, null for none, and that item's definition.
    const openrac_moby_visual* replacement = nullptr;
    std::shared_ptr<const mods::VisualDefinition> definition{};
    // The class whose model the item takes, and the one whose framing applies where the
    // definition keeps the game's; -1 without one.
    int replacement_class = -1;
    int preview_class = -1;
    bool replaced = false;            // The item takes the place of its model too.
    const ClassModel* cls = nullptr;  // The class it is drawn as, null for a mod's mesh alone.

    // The item is a gold weapon in the pose of the plain one.
    bool native_gold = false;
    // The port places the item itself, and takes the item's own pose.
    bool custom_pose = false;
    bool replacement_pose = false;
    bool native_bolt_pickup = false;  // The item is a Gold Bolt that turns as the game's do.

    const scene::MobySkin* skin = nullptr;  // The skin it wears, null for none.
    int joints = 0;                         // The joints its palette has.
    scene::Instance instance{};             // What the scene draws.
};

// Reads the live mobys of one tick (pose_mobys). Made for the tick, read once.
class MobyReader {
public:
    MobyReader(
        std::span<const std::uint8_t> ram,
        host::GameState& state,
        std::span<const MarkedMobys> texture_mobys,
        const MobyPass& pass
    );

    // Returns the tick's mobys.
    TickMobys read();

private:
    // A moby to pose: its address and joints, and its instance (in m_target_mobys or in m_live).
    struct PoseJob {
        std::uint32_t address = 0;  // The moby's address in game memory.
        int joints = 0;             // The joints its pose fills.
        bool target = false;        // The instance is in m_target_mobys, else in m_live.
        std::size_t index = 0;      // The instance's index in that list.
    };

    // A moby drawn with a camera of its own, by address.
    using OwnCameras = std::unordered_map<std::uint32_t, const host::GameState*>;

    // The whole tick (moby_poses.cpp).

    // Reads the views of a split screen drawn since the last capture.
    void read_views();
    // Follows the mobys the game leaves asleep (sleeping_mobys.h).
    void follow_sleeping_mobys();
    // Finds the zoom the frame is drawn at, and its focal lengths.
    FrameZoom find_frame_zoom();
    // Finds where each moby with a camera of its own goes, and adds the ones the game did not list.
    void sort_own_cameras();
    // Whether the game's 2D path drew the moby at `address` with a list of its own, into a narrow
    // buffer (`narrow`) or anywhere.
    [[nodiscard]] bool marked(std::uint32_t address, bool narrow) const;
    // Sorts the meshes and materials the mods set by moby and by class.
    void sort_mod_draws();
    // Reads the Infobot's presentation, and the hero's and the ship's parts for their shadows.
    void read_shadow_owners();
    // Reads one moby, from its place in the game's list to an instance.
    void read_moby(const host::LiveMoby& moby, bool extra);
    // Gives the queued mobys their poses.
    void pose_queued();
    // Copies `pose` of the moby `job` into the palette.
    void add_pose(const PoseJob& job, const std::vector<assets::rac1::JointMatrix>& pose);
    // Leaves the hero's shadow to the ship's parts while it flies, and to him while it does not.
    void choose_ship_shadow();

    // Which mobys are drawn (moby_poses.cpp).

    // Whether `d`, or a light on it, is in the picture; its fade with it.
    bool seen(DrawnMoby& d);
    // Whether the game, or a mod, keeps `d` out of the picture.
    [[nodiscard]] bool hidden(const DrawnMoby& d) const;
    // Fades `d` by its distance in each view.
    void fade_by_distance(DrawnMoby& d);
    // The fade of `d` seen from `seen`; `kept` holds its copy at the game's own draw distance.
    std::optional<std::uint8_t> fade_from(
        const DrawnMoby& d, const host::GameState& seen, std::optional<host::GameState>& kept
    ) const;
#ifdef OPENRAC_LIGHT_AUTHORING
    // Whether a light on `d` may still reach the picture though its mesh does not.
    [[nodiscard]] bool carries_light(const DrawnMoby& d) const;
#endif

    // The poses (moby_poses.cpp).

    // Counts the joints `d` needs posed.
    void count_joints(DrawnMoby& d) const;
    // Gives `d` the pose of its skin or of the item shown in its place.
    void pose_replacement(DrawnMoby& d);
    // Logs where the hero is and what his pose says.
    void log_hero(const DrawnMoby& d) const;
    // Queues `d` for its pose (pose_queued).
    void queue_pose(const DrawnMoby& d);
    // Sends `d` to the picture of its own camera. Returns false when it is the world's.
    bool send_to_target(const DrawnMoby& d);

    // The model and the place (moby_models.cpp).

    // Finds the gold weapon cases that show another item (gold_case_preview.h).
    void find_gold_cases();
    // Where the item of the case `moby` stands: over the nearest case box.
    [[nodiscard]] renderer::Mat4 case_anchor(const host::LiveMoby& moby) const;
    // Finds what `d` is drawn as. Returns false when it is nothing.
    bool find_model(DrawnMoby& d) const;
    // Finds the mesh a mod draws in `d`'s place. Returns false when the mod hides the moby.
    bool choose_mod_model(DrawnMoby& d) const;
    // Finds the item a mod shows in `d`'s place.
    void choose_replacement(DrawnMoby& d) const;
    // Gives `d` its class's model. Returns false when there is none to draw.
    bool choose_model(DrawnMoby& d) const;
    // Decides who poses the item shown in `d`'s place.
    void choose_pose(DrawnMoby& d) const;
    // Turns and places the item shown in `d`'s place, or the mod's mesh.
    void place(DrawnMoby& d) const;
    // Gives a Gold Bolt pickup the turn of the game's own.
    void place_gold_bolt(DrawnMoby& d) const;
    // The scale of the Gold Bolts' class, 0 when no bolt was seen yet.
    float gold_bolt_scale(const host::GoldBoltReads& reads) const;
    // Where the level placed the moby under the bolt `d`.
    [[nodiscard]] renderer::Vec3 gold_bolt_home(const DrawnMoby& d) const;
    // Fits the item to what it replaces, and centres it.
    void place_replacement(DrawnMoby& d) const;
    // Scales `d`, `size` tall in its model's units, to be `wanted` tall.
    static void fit_height(DrawnMoby& d, float size, float wanted);
    // Turns the item to the camera `d` is drawn with; `panel`: into a texture.
    void face_camera(DrawnMoby& d, bool panel) const;
    // Gives the item of a pickup lying in the world its framing.
    void place_pickup(DrawnMoby& d) const;
    // Shows the item in a gold weapon's case.
    void place_in_case(DrawnMoby& d) const;
    // Gives `d` the look of its skin (moby_skin.h).
    void choose_skin(DrawnMoby& d) const;
    // Turns the vendor's preview as its framing says.
    void turn_vendor_preview(DrawnMoby& d) const;
    // Moves the vendor's preview by its framing's offset.
    void shift_vendor_preview(DrawnMoby& d) const;
    // Whether `d` is the item the vendor shows in rac1.
    static bool vendor_preview(const DrawnMoby& d);
    // The spin angle in the record of `d`, 0 past the game's memory.
    [[nodiscard]] float spin_angle(const DrawnMoby& d) const;
    // Places `d` so that the world's camera sees it where its own camera did.
    void place_by_own_camera(DrawnMoby& d) const;
    // The game's word at `address`, 0 past its memory, and the number there, 0 when not finite.
    [[nodiscard]] std::uint32_t game_pointer(std::uint32_t address) const;
    [[nodiscard]] float game_number(std::uint32_t address) const;

    // The look (moby_look.cpp).

    // Blends `d` as MobyProc does.
    void blend(DrawnMoby& d) const;
    // Lights `d` as MobyProc does.
    void light(DrawnMoby& d);
    // Puts a mod's material on `d`.
    void add_material(DrawnMoby& d) const;
    // Marks what casts the hero's shadow.
    void mark_casters(DrawnMoby& d) const;
    // Reads the shadow of a moby other than the hero.
    void cast_shadow(const DrawnMoby& d);
    // Reads the hero's shadow.
    void cast_hero_shadow(const DrawnMoby& d);
    // Finds where the hero's palms touch the water.
    void find_water_hands(const DrawnMoby& d);

    // What the port adds (moby_extras.cpp).

    // Draws the clip of a special item the hero picked up.
    void add_special_pickup();
    // Draws one actor of that clip, from `anchor`.
    void add_actor(
        const scene::SpecialClip& clip,
        const scene::SpecialActor& actor,
        const renderer::Mat4& anchor,
        std::uint32_t address
    );
    // Draws the Infobot the hero picked up.
    void add_infobot();
    // Draws the mods' props.
    void add_props();
    // Draws one prop.
    void add_prop(const mods::PropDraw& prop);
    // The place of a prop fixed to a moby's joint; nothing when that moby is not drawn.
    [[nodiscard]] std::optional<renderer::Mat4> joint_place(const mods::PropDraw& prop) const;
    // Gives a prop's instance its joints. Returns how many.
    int pose_prop(const mods::PropDraw& prop, scene::Instance& instance);
    // Gives a prop at `place`, of the mesh `model`, the hero's kind of shadow.
    void cast_prop_shadow(std::uint32_t model, const renderer::Mat4& place);
    // Adds an instance of the port's own to the world.
    void add_live(const scene::Instance& instance, std::uint32_t address, int joints);

    // Gives `instance` the matrices of `pose`.
    template <typename Pose>
    void add_palette(scene::Instance& instance, const Pose& pose) {
        instance.palette = static_cast<int>(m_palette.size());
        m_palette.insert(m_palette.end(), pose.begin(), pose.end());
    }

    std::span<const std::uint8_t> m_ram;  // The game's memory.
    host::GameState& m_state;             // The game's state this tick.
    std::span<const MarkedMobys>
        m_texture_mobys;  // The mobys the 2D path drew with lists of its own.
    MobyPass m_pass;      // What the game drew this tick.
    // Mobys play their animations: OPENRAC_ANIM=0 draws each in its bind pose.
    bool m_animate = true;
    // The mobys the game leaves asleep loop their animation (Active distance at Match).
    bool m_animate_sleeping = false;
    std::vector<openrac_moby_visual> m_replacements;  // The items the mods show in mobys' places.
    // The mods' materials by moby (interface 1.23).
    std::unordered_map<std::uint32_t, mods::MobyMaterial> m_materials;
    std::size_t m_listed = 0;  // The mobys of the game's own list, before the ones added.

    // Split screen: the state each view was drawn with, those views' bits, whether there are
    // several, and the copies at the game's own draw distance.
    std::array<std::optional<host::GameState>, renderer::kFrameViews> m_view_states;
    std::uint8_t m_tested_views = 0;
    bool m_per_view = false;
    std::array<std::optional<host::GameState>, renderer::kFrameViews> m_view_distance_views;
    // The view a draw distance exception is culled by: the game's own draw distance. Made once.
    std::optional<host::GameState> m_game_distance_view;
    // The free camera is on, also while it glides back: a moby behind the game's camera stays
    // until the view turns away.
    bool m_free_camera = false;

    // Mobys the game drew into a texture. It renders some into a target the 2D layer then copies
    // onto the screen: the vendor's item and salesman screens (ReRAC interaction.md 9.3), the page
    // menus' widgets (the 3D Ratchet and the item previews, ReRAC menu_models.rs). It sets a zoom
    // of 1.0 for them instead of the frame's 0.63: a moby drawn with a wider tangent than the
    // frame's goes into the texture at its marker. The zoom does not reach the moby program's
    // scales: drawn with it, the models sat at the targets' edges at a third of their size, as
    // ReRAC found too; they are drawn with the frame's focal lengths (m_frame_focal).
    OwnCameras m_into_texture;
    // Over a world drawn under a menu: the menu's mobys, drawn on the screen at their markers in
    // the 2D path with their own cameras, after the world.
    OwnCameras m_on_screen;
    std::array<float, 2> m_frame_focal{};

    // The Infobot's presentation, while there is one.
    openrac_infobot_presentation m_infobot{};
    bool m_presenting_infobot = false;
    // The hero and what he holds, and the ship's parts, for their shadows.
    HeroShadowRig m_hero_rig;
    std::array<std::uint32_t, 14> m_ship_parts{};
    bool m_hero_in_sets = false;   // The hero's shadow is one of m_shadow_sets.
    bool m_inspect_bones = false;  // The debug overlay shows every bone.
#ifdef OPENRAC_LIGHT_AUTHORING
    // The lights fixed to models, null for none.
    std::shared_ptr<const enhanced::ObjectLightCatalog> m_attached_catalog;
#endif

    // The meshes the mods draw mobys with (interface 1.33): all, by address, and by class and scope.
    std::vector<mods::MobyModelDraw> m_model_draws;
    std::unordered_map<std::uint32_t, const mods::MobyModelDraw*> m_model_overrides;
    std::map<std::pair<int, std::uint32_t>, const mods::MobyModelDraw*> m_class_overrides;
    // The mods' materials on whole classes (interface 1.34), by class and scope.
    std::map<std::pair<int, std::uint32_t>, mods::MobyMaterial> m_class_materials;

    // How the game lights mobys by its point lights, and where those are, 0 for nowhere.
    scene::PointLightRules m_point_rules{};
    gaddr m_point_bank = 0;

    // The tick's mobys as they are read, as TickMobys has them.
    std::vector<scene::Instance> m_live;
    std::vector<std::uint32_t> m_addresses;
    std::vector<int> m_joints;
    std::vector<std::uint8_t> m_live_views;
    std::vector<scene::LevelScene::JointColumns> m_palette;
    std::vector<renderer::ShadowCapsule> m_shadows;
    std::uint32_t m_shadow_moby = 0;
    scene::MobyShadowState m_shadow_state;
    std::vector<renderer::ShadowSet> m_shadow_sets;
    std::vector<Kept::TargetMoby> m_target_mobys;
    std::array<std::optional<renderer::Vec3>, 2> m_water_hands{};
    std::vector<std::array<float, 8>> m_point_lit;
    std::vector<PoseJob> m_pose_jobs;
};

// A mod definition's framing for display path `path`, or null for the game's own framing: no
// definition, or a frame the mod left at scale 0 (moby_models.cpp).
const openrac_visual_frame* definition_frame(const mods::VisualDefinition* definition, int path);

// The middle of `model`'s bounds (moby_models.cpp).
renderer::Vec3 model_centre(const scene::Model& model);

}  // namespace openrac::frontend
