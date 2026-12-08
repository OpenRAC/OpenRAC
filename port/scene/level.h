// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One level as the editor's port export writes it (extractor/port.py):
//
//   manifest.json      format 1: the level, its files, the classes
//   placements.json    ties, shrubs and mobys: class, 4 x 4 matrix (game
//                      axes, column-major) and the fields the game stores
//   terrain.glb        the terrain fragments
//   ties/, shrubs/, mobys/   one GLB per class (mobys in their bind pose)
//   sky.glb            the sky shells, in drawing order (vertex colours)
//   textures/*.png     shared by every mesh
//
// Loading is all CPU work (no GL), so it is tested without a context: every
// mesh goes into one vertex and index array, every PNG into an RGBA8 image.

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "renderer/math.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture.h"
#include "renderer/textures/texture_pack.h"
#include "scene/pvs.h"
#include "scene/tie_relight.h"

namespace openrac::renderer {
struct AtmosphereSettings;
}

namespace openrac::scene {

using renderer::Mat4;
using renderer::Vec3;

// The extracted levels' format (extractor/port.py FORMAT). extractor/extract.py writes levels-<format>.json,
// and the launcher's level actions look for that name, so older exports are read from the disc
// again. Only rac1 has --check-levels: its Play also needs that check's verified-<format>.json
// (launcher/actions.json). 4: the textures the game clamps carry clamping samplers.
inline constexpr int kManifestFormat = 4;
// The newest format of a game whose export moved on alone (extractor/port.py GAME_FORMATS): the same
// layout, so the reader takes all from kManifestFormat up; which levels are read again is the
// stamps' doing. Going Commando's: 5 with Ratchet's mesh, 6 with its flights, 7 with what he holds,
// his other looks and his ship's picture; 11 with each moby class's bangles as classes of their own;
// 12 with the terrain's and the shrubs' colours as the game lights them at level load; 13 with his
// ship's hulls in every level; 14 with the chrome and glass maps the game binds; 15 with every paint
// job of his ship; 16 with what a tie is lit again from when the game moves it or a point light
// reaches it (its slots before lighting, its class's "relight"); 17 with each shrub class's normals,
// for the shrubs a point light reaches; 18 with the gameplay copy
// the probe baker reads (bake-inputs/gameplay.bin); 19 with the emission catalog's textures
// (probe-emission.json) and the levels' sky and sun profiles (probe-bake.json); 20 with the liquid
// surfaces the baker lights from (bake-inputs/liquids.json); 21 with the flight's flagged ship parts
// bound to the selected paint even when their texture slots are occupied; 22 with his other looks
// in the flights too.
inline constexpr int kManifestFormatNewest = 22;

struct Vertex {
    float position[3];
    float normal[3];
    float uv[2];
    float colour[4];
    // A moby vertex's skin: up to four joints of its class and their weights (summing to 1; all
    // 0 for a vertex that is not skinned). The joints are the game's joint numbers.
    std::uint8_t joints[4];
    float weights[4];
    // A tie vertex's light slot (0..63): which of its instance's 64 lit colours it takes; -1
    // for a vertex that keeps its own colour.
    float light_slot;
};

struct Material {
    int image = -1;       // index into LevelData::images; -1 draws white
    bool metal = false;   // a metal packet's chrome or glass map (metal_*): drawn in the shine pass
    bool cutout = false;  // glTF alphaMode MASK: alpha test at 0.5
    bool blend = false;   // glTF alphaMode BLEND
    // The texture's sampler clamps across (S) or down (T): the GS CLAMP_1 of the game's setup. A
    // clamped texture repeated pulls its far edge into the near one under bilinear filtering.
    bool clamp_s = false;
    bool clamp_t = false;
    std::array<float, 4> colour{1.0f, 1.0f, 1.0f, 1.0f};
    Vec3 emission{};  // shared linear emitted radiance, independent of diffuse lighting
    // Original glTF emissiveFactor evidence, retained after profile overrides for offline auditing.
    bool authored_emission = false;
    // Optional absolute texture multiplier for baking; absent uses runtime emission.
    std::optional<float> bake_intensity;
    std::optional<Vec3> bake_mesh_rgb;
    bool bake_use_cutout = true;
    std::optional<int> source_slot;  // Original glTF slot, or -1 for its implicit material.
    int emission_image = -1;
    bool emission_vertex_colour = false;
    bool average_emission_for_bake = true;
    float emission_contrast = 1;  // Luminance power curve around linear middle grey (0.18).
    float diffuse_scale = 1;
    std::string name;  // Authored material identity, including distinct chrome and glass maps.
};

// Retail sphere maps are separate from the textured colour pass.
inline bool is_retail_chrome(bool metal, std::string_view name) {
    return metal && name == "metal_chrome";
}

struct Primitive {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    int material = 0;
    int shell = -1;  // a sky's: the game's shell number (its node Sky_N), for the shell's matrix
    int terrain_fragment = -1;
    // The streamed chunk the fragment belongs to (Going Commando's levels, node Terrain_cN_MMM):
    // 0 the level's own terrain. The game draws one chunk's fragments at a time.
    int terrain_chunk = 0;
    std::uint16_t occlusion = Pvs::always;
    // Whether any of its vertices is a glow packet's (light slot -2, mesh.vert): only those can be
    // drawn by the mobys' glow pass, which leaves the others out (LevelScene::upload sets it).
    bool glow_vertices = true;
    // Of those, its triangles with a glow vertex, in their order, as indices of their own (glow_first,
    // glow_count; LevelScene::upload): the glow pass's draw, whose other triangles it would discard.
    // A count of 0 draws the whole primitive there.
    std::uint32_t glow_first = 0;
    std::uint32_t glow_count = 0;
    bool enhanced_only = false;    // Standard replacement for geometry found only in a retail pass.
    int appearance_material = -1;  // Chrome coverage follows this editable colour/replacement slot.

    int appearance_slot() const {
        return appearance_material >= 0 ? appearance_material : material;
    }
};

inline bool material_pass_visible(
    const Primitive& primitive, const Material& material, bool enhanced, bool original = false
) {
    return enhanced && !original ? !is_retail_chrome(material.metal, material.name)
                                 : !primitive.enhanced_only;
}

// Original joint identity and bind frame, retained for bone attachments and viewer diagnostics.
struct ModelJoint {
    std::string name;
    Mat4 bind = renderer::identity();
    int parent = -1;
};

struct Model {
    std::string name;
    std::vector<Primitive> primitives;
    Vec3 min{};
    Vec3 max{};
    std::vector<ModelJoint> bones;  // Indexed by the same joint number as skin weights.
    int joints = 0;                 // a skinned mesh: one past the highest joint its vertices use
    // Optional exported idle animation for a render-only replacement, sampled at 60 Hz.
    std::vector<std::vector<Mat4>> preview_poses;
    Vec3 preview_min{}, preview_max{};
    bool preview_bounds = false;
};

struct Instance {
    std::uint32_t model = 0;
    Mat4 matrix = renderer::identity();
    std::array<float, 4> tint{1.0f, 1.0f, 1.0f, 1.0f};
    // A live moby's joint palette: the first of its matrices in the scene's palette
    // (LevelScene::set_palette); -1 draws the mesh as stored (its bind pose).
    int palette = -1;
    // A lit tie or shrub: the first of its 64 (24) colours in LevelData::light_colours (a Going
    // Commando tie: one per vertex of its class); -1 none.
    int lights = -1;
    // A live moby lit as the game lights it: its light word (set 0, set 1, the cross-fade
    // 0..1; w = 1 to light it) and its ambient colour (RGB bytes / 128).
    // w: 0 static, 1 live world, 2 UI; -1 adds scripted RGB as emission alongside GI.
    std::array<float, 4> moby_light{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> moby_ambient{0.5f, 0.5f, 0.5f, 1.0f};
    // How a live moby is blended, as MobyProc picks it (the explosions' flashes and fireballs,
    // a pickup fading in): 0 drawn as it is, 1 blended at its alpha (tint's w), 2 added, 3 blended
    // at its alpha with the fading alpha test (fading out towards its draw distance). A shrub
    // drawn as ShrubProc draws it (LevelScene::add_shrub_effects): 4 its mesh fading (TEST AREF
    // 0x0C), 5 its billboard blended without depth. 6: depth only (LevelScene::with_fade_depth).
    int blend = 0;
    // Blend 1 fading in as one piece: its depth is drawn first, so only its front faces take
    // colour. Render only; the game shows its back faces through until its alpha reaches 0x60
    // (measured: the vendor's item preview).
    bool fades_whole = false;
    bool hero_shadow_caster = false;  // live hero and attached equipment; excluded from sun casters
    // Explicit initial-state bake selection, never inferred from lack of a skeleton.
    // Destructible scenery can retain baked lighting after it is removed.
    bool bake_static = false;
    bool stand_in = false;  // missing mesh: a debug box must never enter transport
    // Game-maintained animated bound, already in world units; zero radius is unknown.
    std::array<float, 4> world_sphere{};
    std::uint16_t occlusion = Pvs::always;
    std::uint64_t temporal_id = 0;    // Stable live-object identity; zero has no temporal history.
    bool hero_shadow_anchor = false;  // Body transform centres the shared map, never an attachment.
    bool hero = false;                // The hero or what he holds: photo mode can leave them out.
    bool ship_shadow_anchor = false;  // The player hull centres both local directional maps.
    bool ship_shadow_part = false;    // Hull or attached equipment casts into both local maps.
    bool floats_on_water = false;     // Visual rigid attachment to the local water height.
    bool lighting_only = false;       // An offscreen emitter captured for lighting, never geometry.
    bool gameplay_essential = false;  // Eligible for enhanced lighting's subtle GI-coloured rim.
    // A mod's render-only material on a live moby (OPENRAC_MOBY_MATERIAL_*: 0 none, 2 platinum),
    // which mesh.frag draws; LevelScene::instance_data packs it beside the shine distance.
    std::uint16_t mod_material = 0;
};

// The step between a mod's materials in a moby's packed `lights` (pack_moby_lights): above any
// shine distance, which is a byte.
inline constexpr int kMobyMaterialLightsStep = 512;

// Instance::mod_material of OPENRAC_MOBY_MATERIAL_PAINT (interface 1.34): this plus its glow level
// (0 to 15), so mesh.frag has the level with the kind; above every other kind's number.
inline constexpr std::uint16_t kModMaterialPaint = 16;

// Instance::mod_material of a paint with an accent (interface 1.38): kModMaterialPaint + the glow
// level + 16 x (1 + the accent's colour, 3 bits a channel, red highest: r << 6 | g << 3 | b), so
// mesh.frag reads all three from the one code. A paint without an accent is the 16 values from
// kModMaterialPaint; the highest accent code is 16 + 15 + 16 x 512 = 8223, which the packed
// `lights` holds exactly (a float's 24 bits: 512 x 8223 + 255 is under 2^23).
constexpr std::uint16_t paint_material(
    std::uint32_t level, bool accent = false, std::uint32_t accent_rgb = 0
) {
    // The accent's top 3 bits a channel, 0xRRGGBB.
    const std::uint32_t red = accent_rgb >> 21 & 7u;
    const std::uint32_t green = accent_rgb >> 13 & 7u;
    const std::uint32_t blue = accent_rgb >> 5 & 7u;
    const std::uint32_t accent_code = accent ? 1u + (red << 6 | green << 3 | blue) : 0u;

    return static_cast<std::uint16_t>(kModMaterialPaint + (level & 15u) + 16u * accent_code);
}

// Returns a live moby's `lights` as mesh.vert reads it: -1 - (its shine distance + the step times
// `material`), so the per-instance attributes, all sixteen in use, carry the material too. A lit
// tie (`lights` >= 0) and a moby with no material keep `lights` as they are.
constexpr int pack_moby_lights(int lights, std::uint16_t material) {
    return lights < 0 && material != 0 ? lights - kMobyMaterialLightsStep * material : lights;
}

struct SpinAnimation {
    std::size_t instance = 0;  // Index in Layer::Animated.
    Vec3 axis{0.0f, 0.0f, 1.0f};
    float radians_per_second = 0.0f;
    float phase = 0.0f;
    Vec3 move_axis{0.0f, 0.0f, 0.0f};
    float move_distance = 0.0f;
    float move_radians_per_second = 0.0f;
    float move_phase = 0.0f;
};

// What the viewer draws, in the game's order.
enum class Layer : std::uint8_t {
    Sky,
    Terrain,
    Ties,
    Shrubs,
    Mobys,
    Animated,  // last: the layers before it keep their numbers (the picker's ids, saved data)
    Count
};

inline constexpr std::size_t kLayerCount = static_cast<std::size_t>(Layer::Count);

const char* layer_name(Layer layer);

struct MaterialAssets;
struct MaterialBindings;

struct DirectionalLightDefaults {
    static constexpr float kMaxIntensity = 64.f;
    std::optional<renderer::Vec3> colour;
    std::optional<renderer::Vec3> direction;  // Ray travel in world space.
    std::optional<float> shadow_distance;
    float intensity = 1.f;
};

struct LevelData {
    std::shared_ptr<const MaterialAssets>
        material_assets;  // Immutable identities, hashed once at load.
    std::shared_ptr<const MaterialBindings>
        material_bindings;       // Shared runtime/baker resolved values.
    std::string material_error;  // Optional override failure; original surfaces remain available.

    Pvs pvs;
    bool fill_light = false;
    std::array<DirectionalLightDefaults, 2> directional_lights;
    std::shared_ptr<const renderer::AtmosphereSettings> atmosphere;
    std::filesystem::path dir;
    // A mod's folder for this level (the --mods folder's level_NN, extractor/overrides.py): a mesh or
    // texture there is read in place of the level's own of the same path (an upscaled texture, a
    // replacement moby model). Empty without mods.
    std::filesystem::path overrides;
    // The loaded native mods' folders for this level (their "assets" folder's level_NN, MODS.md
    // section 3), the first searched first and all before `overrides`; their classes.json adds
    // render classes.
    std::vector<std::filesystem::path> mod_roots;
    int overridden_models = 0;
    int overridden_images = 0;
    std::string game;  // Manifest game identity for optional authored material profiles.
    int level = -1;
    // Authored animated surfaces exported for static transport, never drawn twice.
    std::vector<Instance> bake_surfaces;
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Model> models;
    std::vector<Material> materials;
    std::vector<renderer::Rgba8Image> images;
    // Parallel to images (or shorter): a texture pack's animated replacement of each, or null.
    std::vector<std::shared_ptr<const renderer::texture_pack::Animation>> image_animations;
    // Parallel to images (or shorter): a texture pack KTX2's picture of each in GPU blocks, or null.
    std::vector<std::shared_ptr<const renderer::CompressedImage>> image_blocks;
    // Parallel to images (or shorter): a PCSX2 pack's picture of each, drawn by the GPU in place of
    // the image (the image keeps the original texels), in blocks or texels, or empty. Shared with
    // the pack's cache.
    std::vector<renderer::pcsx2_pack::Picture> image_pictures;
    // Parallel to images (or shorter): for one a texture pack replaced, the original's material
    // identity (materials::texture_identity), so that material rules still find it; else empty.
    std::vector<std::string> image_identities;
    std::vector<std::string> image_paths;
    // Parallel to images: whether some texel is below full alpha (under the chip's 0x80), which
    // the GS blends however the export's alpha mode reads (material_index).
    std::vector<bool> translucent_images;
    std::array<std::vector<Instance>, kLayerCount> instances;
    // Mod-only rigid prop animation. Empty for retail levels and mods without animated.json.
    std::vector<SpinAnimation> spins;
    // Moby classes: model and whether it is the stand-in box, for placing live mobys.
    std::map<int, std::pair<std::uint32_t, bool>> moby_classes;

    // Each tie's and shrub's draw distance as the game's loader and renderer leave it (parallel to
    // instances; game units of camera depth): a tie's own, capped at 720 (TieProc; 0 is never
    // drawn), a shrub's raised to 16 and, for a class with a billboard, to its fade distance + 24,
    // capped at 500 (ShrubProc; shrub_sky.md section 4). Empty for a layer whose export does not
    // carry them (shrubs before "billboard_fade") or a game whose caps are not known. Used by
    // "Draw distance" (LevelScene::choose_scenery).
    std::array<std::vector<float>, kLayerCount> draw_distances;
    // Each shrub's class's billboard sprite (the model of the quad ShrubProc draws in place of a
    // far one; -1 none), parallel to the shrubs; empty when the shrubs are not the level's own
    // (a mod's placements), whose order is not the game's.
    std::vector<int> shrub_billboards;
    // The ties' and shrubs' lit colours, 64 or 24 per instance, RGBA bytes (0x80 = 1.0), from
    // placements.json.
    std::vector<std::uint32_t> light_colours;
    // Going Commando's ties, lit again when the game moves one (scene/tie_relight.h, format 15):
    // the classes' relighting data, each tie's (parallel to the ties; empty without), and the
    // ties' slots before lighting that those index.
    std::vector<TieRelightClass> tie_relight_classes;
    std::vector<TieRelight> tie_relight;
    std::vector<std::uint32_t> tie_slots;

    // Going Commando's shrubs, lit again when a point light reaches one or the game moves it
    // (format 17): the classes' 24 normals (s16 x, y, z, w), and per shrub its class's entry there
    // (-1 none), its base colour and its light set select (parallel to the shrubs; empty without).
    struct ShrubRelight {
        int cls = -1;
        std::array<std::int32_t, 3> colour{};
        std::int32_t select = 0;
    };

    std::vector<std::array<std::array<std::int16_t, 4>, 24>> shrub_relight_classes;
    std::vector<ShrubRelight> shrub_relight;
    // The level's 16 directional light sets (manifest "lights"): per set colour A (w = back
    // factor), direction A, colour B, direction B; empty when the export has none.
    std::vector<float> light_sets;
    std::array<float, 3> background{0.0f, 0.0f, 0.0f};  // where no sky shell covers
    // Editor's static sky-shell panorama, separate from uploaded mesh textures.
    renderer::Rgba8Image sky_panorama;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    int missing_images = 0;
    // A texture the game swaps in place (manifest "ship_paints": Going Commando's ship paint jobs,
    // which the game loads over one texture): the image the faces use (-1 none) and each one it can
    // be, by the game's number (-1 where one is missing).
    int variant_image = -1;
    std::vector<int> variant_images;
};

// The world centre of `model`'s bounds drawn at `matrix`.
Vec3 bounds_centre(const Model& model, const Mat4& matrix);

// Keeps the classic chrome packets and adds standard geometry for their uncovered triangles.
void prepare_chrome_geometry(LevelData& level);

// Load a level directory. Returns false with a reason if the manifest or a
// mesh cannot be read; a missing texture only counts in missing_images.
// `edited`, when it names a file, is a placements file from a mod (the editor's
// pack): the lists it has ("ties", "shrubs") stand for the level's own. The
// folder it is in is the mod's folder for the level (LevelData::overrides): its
// meshes and textures are read in place of the level's own of the same path,
// whether or not the placements file itself is there.
// prepare_geometry can add runtime geometry before material overrides are resolved.
bool load_level(
    const std::filesystem::path& dir,
    LevelData& out,
    std::string& error,
    const std::filesystem::path& edited = {},
    const std::vector<std::filesystem::path>& mod_roots = {},
    void (*prepare_geometry)(LevelData&) = nullptr
);

// The level's sky textures (textures/sky_NNNN.png, by the sky's own texture numbers), including the
// ones only its sprites use; an empty image where one is missing. A mod folder for the level
// (LevelData::overrides) replaces them as it does the sky mesh's: a picture there of any size wins.
std::vector<renderer::Rgba8Image> load_sky_textures(
    const std::filesystem::path& dir, const std::filesystem::path& overrides = {}
);

// Load one glTF or GLB file as one model (every mesh node, in its node's
// transform, except skinned meshes, which are stored in their bind pose with
// their skin: the joints by the number in their node's name, joint_NNN, the
// game's joint numbers: any other name takes the joint's place in the skin, and
// a number past 255 is 255, logged; joint_name.h). Returns the model's index.
std::optional<std::uint32_t> load_model(
    const std::filesystem::path& path, LevelData& level, std::string& error
);

bool load_preview_animation(
    const std::filesystem::path& path,
    Model& model,
    const char* clip,
    const LevelData* geometry = nullptr
);

// A unit box, 0.5 on a side, standing on its base: what the viewer draws for
// a moby class without a mesh.
std::uint32_t add_box_model(LevelData& level);

}  // namespace openrac::scene
