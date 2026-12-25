// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level loader that implements level.h: it reads the editor's port export into one LevelData. Its
// pictures are read in level_pictures.cpp, its glTF meshes in level_model.cpp, its placements in
// level_placements.cpp and its other files in level_parts.cpp. It makes no GPU calls; uploading is
// LevelScene's work.

#include "polaris/features/scene/level.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <vector>

#include "common/json.h"
#include "common/log.h"
#include "common/profiler.h"
#include "materials/catalog.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_load.h"
#include "polaris/features/scene/level_read_ahead.h"
#include "polaris/features/scene/lod_source.h"
#include "polaris/features/scene/material_overrides.h"

namespace openrac::scene {

namespace fs = std::filesystem;

const char* layer_name(Layer layer) {
    // Each layer's name as the viewer shows it.
    switch (layer) {
        case Layer::Sky:
            return "sky";
        case Layer::Terrain:
            return "terrain";
        case Layer::Ties:
            return "ties";
        case Layer::Shrubs:
            return "shrubs";
        case Layer::Animated:
            return "animated props";
        case Layer::Mobys:
            return "mobys";
        case Layer::Count:
            break;
    }

    return "?";
}

Vec3 bounds_centre(const Model& model, const Mat4& matrix) {
    return renderer::transform_point(
        matrix,
        {(model.min[0] + model.max[0]) * 0.5f,
         (model.min[1] + model.max[1]) * 0.5f,
         (model.min[2] + model.max[2]) * 0.5f}
    );
}

namespace {

// Frees the pack's pictures read ahead for a level and not used, when it goes.
struct DropPictures {
    DropPictures() = default;
    DropPictures(const DropPictures&) = delete;
    DropPictures& operator=(const DropPictures&) = delete;
    DropPictures(DropPictures&&) = delete;
    DropPictures& operator=(DropPictures&&) = delete;

    ~DropPictures() {
        renderer::texture_pack::drop_level_pictures();
        renderer::pcsx2_pack::release_held();
    }
};

// Whether `item` is the number of a moby class the level has loaded.
bool loaded_class(const LevelLoad& load, const json::Value& item) {
    const double number = item.number(-1);

    return item.is_number() && std::isfinite(number) && number >= 0
           && number <= std::numeric_limits<int>::max() && std::floor(number) == number
           && load.mobys.contains(static_cast<int>(number));
}

// Reads probe-emission.json, which is optional, and the moby classes it opts into the bake as
// static scenery. False, with the error set, when it does not parse or names a class the level
// does not have.
bool read_emission_edits(LevelLoad& load) {
    const auto emission_file = override_of(load.dir / "probe-emission.json", load.out, nullptr);

    // probe-emission.json is optional; one that does not parse fails the load.
    if (fs::exists(emission_file)
        && !json::parse_file(emission_file.string(), load.emission_edits, load.error)) {
        return false;
    }

    const auto& static_classes = load.emission_edits["static_mobys"];

    // Source profiles may opt reviewed scenery into the bake, but cannot invent missing classes.
    if (!static_classes.is_null() && !static_classes.is_array()) {
        load.error = "static_mobys must be an array of loaded class IDs";
        return false;
    }

    // Only reviewed classes present in this export can opt their scenery into transport.
    for (const auto& item : static_classes.items()) {
        // Reject malformed IDs before converting to the instance class type.
        if (!loaded_class(load, item)) {
            load.error = "invalid loaded class ID in static_mobys";
            return false;
        }

        load.emission_statics.push_back(static_cast<int>(item.number(-1)));
    }

    return true;
}

// Reads the bake surfaces of probe-emission.json: explicit bake radiance overrides keyed by the
// base texture's relative path, kept outside generated GLBs so an artistic intensity can be tuned.
// False, with the error set, when a mesh lies outside the level's folder or cannot be read.
bool read_bake_surfaces(LevelLoad& load) {
    // Each surface's mesh.
    for (const auto& surface : load.emission_edits["surfaces"].items()) {
        const fs::path mesh = fs::path(surface["mesh"].string()).lexically_normal();

        // A surface mesh has to lie inside the level's folder.
        if (mesh.empty() || mesh.has_root_path() || *mesh.begin() == "..") {
            load.error = "bake emission surface mesh must be level-relative";
            return false;
        }

        const auto model =
            load_model(override_of(load.dir / mesh, load.out, nullptr), load.out, load.error);

        // A surface mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        Instance instance;

        instance.model = *model;
        load.out.bake_surfaces.push_back(instance);
    }

    return true;
}

// The path within the level or mod folder of `material`'s texture, which names its edit in
// probe-emission.json. image_paths use resolved source paths; mods retain the same logical name.
std::string material_texture_path(const LevelLoad& load, const Material& material) {
    const LevelData& out = load.out;

    auto image_path =
        fs::absolute(fs::path(out.image_paths.at(static_cast<std::size_t>(material.image))))
            .lexically_normal();
    const auto mod_relative =
        out.overrides.empty() ? fs::path{} : image_path.lexically_relative(out.overrides);
    const auto root = !mod_relative.empty() && *mod_relative.begin() != ".."
                          ? out.overrides
                          : fs::absolute(load.dir).lexically_normal();

    return image_path.lexically_relative(root).generic_string();
}

// Applies the intensities of emission edit `edit` to `material`: the runtime intensity, which
// scales the texture's colour and supplies the default bake radiance, the bake's own, and whether
// the colour texture glows. False, with the error set, when one is not valid.
bool apply_emission_intensities(LevelLoad& load, Material& material, const json::Value& edit) {
    // Reject the retired ambiguous key rather than silently losing an authored light.
    if (!edit["intensity"].is_null()) {
        load.error = "rename emission intensity to runtime_intensity in probe-emission.json";
        return false;
    }

    // Runtime intensity scales the texture's colour and supplies the default bake radiance.
    if (!edit["runtime_intensity"].is_null()) {
        const float runtime_intensity = static_cast<float>(edit["runtime_intensity"].number(-1));

        // Invalid intensities cannot define emission in either runtime or the bake.
        if (!std::isfinite(runtime_intensity) || runtime_intensity < 0) {
            load.error = "invalid runtime_intensity in probe-emission.json";
            return false;
        }

        material.emission.fill(runtime_intensity);
        material.emission_image = edit["use_base_texture"].boolean(true) ? material.image : -1;
    }

    // A bake override controls transport independently of the visible material's glow.
    if (!edit["bake_intensity"].is_null()) {
        const float intensity = static_cast<float>(edit["bake_intensity"].number(-1));

        // Reject invalid overrides instead of producing negative or non-finite radiance.
        if (!std::isfinite(intensity) || intensity < 0) {
            load.error = "invalid bake_intensity in probe-emission.json";
            return false;
        }

        material.bake_intensity = intensity;
        material.emission_image = edit["use_base_texture"].boolean(true) ? material.image : -1;
    }

    // use_base_texture by itself picks whether the colour texture glows.
    if (!edit["use_base_texture"].is_null()) {
        material.emission_image = edit["use_base_texture"].boolean() ? material.image : -1;
    }

    return true;
}

// Applies emission edit `edit`'s own emission texture, when it gives one, to `material`. False,
// with the error set, when it lies outside the level's folder or cannot be read.
bool apply_emission_texture(LevelLoad& load, Material& material, const json::Value& edit) {
    // Without a texture of its own the material keeps its emission image.
    if (edit["texture"].is_null()) {
        return true;
    }

    const fs::path texture = fs::path(edit["texture"].string()).lexically_normal();

    // A path outside the level's folder fails the load.
    if (texture.empty() || texture.has_root_path() || *texture.begin() == "..") {
        load.error = "emission texture must be level-relative";
        return false;
    }

    material.emission_image = image_index(load.dir / texture, load.out);

    // A texture that cannot be read fails the load.
    if (material.emission_image < 0) {
        load.error = "missing emission texture in probe-emission.json";
        return false;
    }

    return true;
}

// Applies emission edit `edit`'s shading to `material`: the contrast, the vertex colour, whether
// the bake averages the emission, and the diffuse scale. False, with the error set, when one is
// not valid.
bool apply_emission_shading(LevelLoad& load, Material& material, const json::Value& edit) {
    material.emission_contrast =
        edit["contrast"].is_null() ? 1.f : static_cast<float>(edit["contrast"].number(-1));

    // The contrast has to lie from 1 to 4.
    if (!std::isfinite(material.emission_contrast) || material.emission_contrast < 1
        || material.emission_contrast > 4) {
        load.error = "emission contrast must be between one and four";
        return false;
    }

    material.emission_vertex_colour =
        edit["vertex_colour"].boolean(material.emission_vertex_colour);
    const auto& average = edit["average_for_bake"];

    // average_for_bake, when given, is a boolean; anything else fails the load.
    if (!average.is_null() && average.type() != json::Value::Type::Bool) {
        load.error = "average_for_bake requires a boolean in probe-emission.json";
        return false;
    }

    // A boolean given sets whether the bake averages the emission.
    if (!average.is_null()) {
        material.average_emission_for_bake = average.boolean();
    }

    material.diffuse_scale =
        static_cast<float>(edit["diffuse_scale"].number(material.diffuse_scale));

    // The diffuse scale has to lie from 0 to 1.
    if (!std::isfinite(material.diffuse_scale) || material.diffuse_scale < 0
        || material.diffuse_scale > 1) {
        load.error = "diffuse_scale must be between zero and one";
        return false;
    }

    return true;
}

// Gives each textured material its emission edit from probe-emission.json, by its texture's path
// within the level or mod folder. False, with the error set, when an edit is not valid.
bool apply_emission_edits(LevelLoad& load) {
    // Each material with a texture.
    for (auto& material : load.out.materials) {
        // A material without a texture has no path.
        if (material.image < 0) {
            continue;
        }

        const auto& edit = load.emission_edits[material_texture_path(load, material)];

        // A preserve_authored_lighting flag by itself is ignored: it must not turn an ordinary
        // surface into an emitter.
        const bool legacy_only =
            edit.members().size() == 1 && !edit["preserve_authored_lighting"].is_null();

        // Only textures probe-emission.json names are changed; a file that sets only that flag
        // leaves the material as it is.
        if (!edit.is_object() || legacy_only) {
            continue;
        }

        // An edit that is not valid fails the load.
        if (!apply_emission_intensities(load, material, edit)
            || !apply_emission_texture(load, material, edit)
            || !apply_emission_shading(load, material, edit)) {
            return false;
        }
    }

    return true;
}

// Grows `out`'s bounds by the eight corners of `instance`'s model's box, placed; a model with
// nothing to draw has no box.
void grow_by_instance(LevelData& out, const Instance& instance) {
    const Model& m = out.models[instance.model];

    // A model with nothing to draw has no box.
    if (m.primitives.empty()) {
        return;
    }

    // Grow the bounds by the eight corners of the model's box, placed.
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 p{
            (corner & 1) != 0 ? m.max[0] : m.min[0],
            (corner & 2) != 0 ? m.max[1] : m.min[1],
            (corner & 4) != 0 ? m.max[2] : m.min[2]
        };
        grow(out.bounds_min, out.bounds_max, renderer::transform_point(instance.matrix, p));
    }
}

// Sets the bounds of everything but the sky, in game axes; zero when nothing is placed.
void level_bounds(LevelData& out) {
    constexpr float kHuge = 3.0e38f;

    out.bounds_min = {kHuge, kHuge, kHuge};
    out.bounds_max = {-kHuge, -kHuge, -kHuge};

    // Every layer from the terrain on adds its instances' boxes.
    for (std::size_t layer = static_cast<std::size_t>(Layer::Terrain); layer < kLayerCount;
         ++layer) {
        // Each instance of the layer.
        for (const Instance& instance : out.instances[layer]) {
            grow_by_instance(out, instance);
        }
    }

    // Nothing placed leaves the bounds at zero.
    if (out.bounds_min[0] > out.bounds_max[0]) {
        out.bounds_min = out.bounds_max = Vec3{};
    }
}

// Reads a texture the game swaps in place (manifest entry `entry`, its pictures under `pictures`)
// into `swapped`: the image its faces use and every one it can be, which the window binds in its
// place (LevelScene::set_variants).
void read_swapped_texture(
    LevelLoad& load, const std::string& entry, const std::string& pictures, SwappedTexture& swapped
) {
    const json::Value& swap = load.manifest[entry];

    // Only a level whose classes wear the texture has the entry.
    if (!swap.is_object() || !swap["texture"].is_string()) {
        return;
    }

    LevelData& out = load.out;
    const auto& images = out.image_paths;

    const std::string used = override_of(load.dir / swap["texture"].string(), out, nullptr)
                                 .lexically_normal()
                                 .generic_string();

    // Only a texture some face uses can be swapped.
    if (std::find(images.begin(), images.end(), used) == images.end()) {
        return;
    }

    swapped.image = image_index(load.dir / swap["texture"].string(), out);

    // Each picture, by the game's number; -1 for an entry that is not a file name.
    for (const json::Value& picture : swap[pictures].items()) {
        swapped.images.push_back(
            picture.is_string() ? image_index(load.dir / picture.string(), out) : -1
        );
    }
}

// Reads the moby classes' other palettes (Up Your Arsenal, manifest "moby_palettes"; extractor/
// moby_class.py, class_palettes): the game uploads one of a class's palettes over its textures'
// CLUTs for a moby that picks it (+0x7E), as the multiplayer troopers pick their team's. Each
// listed class's model is copied with that palette's images in place of its own, sharing its
// geometry and keeping its name (so the material rules and light catalogues still find it), for
// LevelData::palette_models.
void read_moby_palettes(LevelLoad& load) {
    LevelData& out = load.out;

    // One entry per class and palette.
    for (const json::Value& entry : load.manifest["moby_palettes"].items()) {
        const double palette = entry["palette"].number(-1);

        // Palette 0 is the class's own textures; a malformed number has no copy.
        if (!(palette >= 1 && palette < 16)) {
            continue;
        }

        // The images to swap: each texture's, read as the models' materials read it, for its
        // picture with this palette.
        std::map<int, int> swaps;

        for (const auto& [from, to] : entry["textures"].members()) {
            const int own = to.is_string() ? image_index(load.dir / from, out) : -1;
            const int other = own >= 0 ? image_index(load.dir / to.string(), out) : -1;

            // A texture no face uses, or a palette's picture that cannot be read, is left alone.
            if (own >= 0 && other >= 0) {
                swaps[own] = other;
            }
        }

        // Nothing to swap: the copy would be the class's own model.
        if (swaps.empty()) {
            continue;
        }

        // The class and its bangles, each the class's own model or a mod's in its place.
        for (const json::Value& item : entry["classes"].items()) {
            if (!loaded_class(load, item)) {
                continue;
            }

            const ClassModel cls = load.mobys.at(static_cast<int>(item.number(-1)));
            const auto key = std::make_pair(cls.model, static_cast<int>(palette));

            // The stand-in box has no textures; a model copied before is shared.
            if (cls.box || cls.model >= out.models.size() || out.palette_models.contains(key)) {
                continue;
            }

            Model copy = out.models[cls.model];
            bool swapped = false;

            // Each draw whose material wears a swapped image takes an equal material with the
            // palette's image.
            for (Primitive& primitive : copy.primitives) {
                Material material = out.materials[static_cast<std::size_t>(primitive.material)];
                const auto swap = swaps.find(material.image);

                if (swap == swaps.end()) {
                    continue;
                }

                material.image = swap->second;
                int found = find_material(out, material);

                if (found < 0) {
                    out.materials.push_back(material);
                    found = static_cast<int>(out.materials.size() - 1);
                }

                primitive.material = found;
                swapped = true;
            }

            // A model none of whose draws wears the textures (a mod's mesh) keeps its own.
            if (swapped) {
                out.models.push_back(std::move(copy));
                out.palette_models[key] = static_cast<std::uint32_t>(out.models.size() - 1);
            }
        }
    }
}

// Milliseconds since `from`, for the load's stage times.
double elapsed_ms(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from)
        .count();
}

// Reads the level's files ahead on other threads while it is alive (level-read-ahead).
class ReadAheadScope {
public:
    // Starts to read the files `load`'s manifest names, in the order read_level_parts reads them.
    explicit ReadAheadScope(LevelLoad& load) : m_level(load.out) {
        // Off, the load reads each file when it comes to it.
        if (!renderer::render_opt::enabled(renderer::render_opt::Opt::LevelReadAhead)) {
            return;
        }

        // The load does not change what override_of reads of the level while the workers run.
        const auto resolve = [&level = load.out](const fs::path& path) {
            return override_of(path, level, nullptr).lexically_normal().generic_string();
        };
        std::vector<std::string> models;

        const auto add = [&](const json::Value& mesh) {
            // A class or a sky without a mesh reads nothing.
            if (mesh.is_string()) {
                models.push_back(resolve(load.dir / mesh.string()));
            }
        };

        add(load.manifest["sky"]["mesh"]);
        add(load.manifest["terrain"]);

        // Each class of each family, as read_classes takes them.
        for (const auto& [family, table] : class_families(load)) {
            for (const auto& [key, cls] : load.manifest["classes"][family].members()) {
                add(cls["mesh"]);
            }
        }

        m_level.read_ahead = std::make_shared<LevelReadAhead>(std::move(models), resolve);
    }

    // Stops the threads and frees what was not used, however the load ended.
    ~ReadAheadScope() { m_level.read_ahead.reset(); }

    ReadAheadScope(const ReadAheadScope&) = delete;
    ReadAheadScope& operator=(const ReadAheadScope&) = delete;

private:
    LevelData& m_level;  // The level being loaded.
};

// Reads the level's sky, terrain, classes, placements and their edits, in that order. False, with
// the error set, at the first that cannot be read.
bool read_level_parts(LevelLoad& load) {
    read_light_sets(load.manifest, load.out);

    // The sky, the terrain, then the classes: the manifest's, the mods', the imported ones.
    if (!read_sky(load) || !read_terrain(load) || !read_classes(load) || !read_mod_classes(load)) {
        return false;
    }

    import_classes(load);

    // Every moby class's model and whether it is the box, for live mobys.
    for (const auto& [id, cls] : load.mobys) {
        load.out.moby_classes[id] = {cls.model, cls.box};
    }

    // Their models in their other palettes.
    read_moby_palettes(load);

    // The emission edits, the placements, the mod's spinning scenery, the instances, then the bake
    // surfaces and the materials' emission.
    return read_emission_edits(load) && read_placements(load) && read_animated(load)
           && place_instances(load) && read_bake_surfaces(load) && apply_emission_edits(load);
}

// Older exports can add authored sprites without replacing the original baked-scene assets.
void load_optional_shrub_billboards(LevelData& level) {
    const auto& shrubs = level.instances[static_cast<std::size_t>(Layer::Shrubs)];

    if (level.overridden_models || !level.mod_roots.empty()
        || level.shrub_billboards.size() != shrubs.size()) {
        return;
    }

    json::Value data;
    std::string error;

    if (!json::parse_file((level.dir / "shrub-lods.lod").string(), data, error)
        || data["version"].number() != 1) {
        return;
    }

    std::map<std::uint32_t, int> loaded;

    for (std::size_t i = 0; i < shrubs.size(); ++i) {
        const auto model = shrubs[i].model;

        if (level.shrub_billboards[i] >= 0 || model >= level.models.size()) {
            continue;
        }

        auto [entry, inserted] = loaded.try_emplace(model, -1);

        if (inserted) {
            const auto name = level.models[model].name;
            const auto& record = data["models"][name];

            if (name.starts_with("shrub_") && name.ends_with(".glb")
                && record["billboard_hash"].is_string()
                && lod_source_matches(level.dir / "shrubs" / name, record["hash"].string())) {
                const auto asset = "billboard_" + name.substr(6, name.size() - 10) + ".lod";
                const auto mesh = level.dir / "shrubs" / asset;

                if (lod_source_matches(mesh, record["billboard_hash"].string())
                    && lod_source_matches(
                        level.dir / "textures" / asset, record["texture_hash"].string()
                    )) {
                    if (const auto billboard = load_model(mesh, level, error)) {
                        entry->second = static_cast<int>(*billboard);
                    }
                }
            }
        }

        level.shrub_billboards[i] = entry->second;
    }

    const auto count =
        std::ranges::count_if(loaded, [](const auto& entry) { return entry.second >= 0; });

    if (count) {
        log::info("shrub LODs: {} authored billboard meshes", count);
    }
}

// Finishes the level once its parts are read: the bounds, the swapped textures, the logs, the PVS
// grid dropped after edits, then the caller's geometry (`prepare_geometry`, when given), the chrome
// and the material overrides, and the pack's HUD and effect pictures.
void finish_level(LevelLoad& load, void (*prepare_geometry)(LevelData&)) {
    LevelData& out = load.out;

    level_bounds(out);
    read_swapped_texture(load, "ship_paints", "paints", out.swapped_textures[kShipPaintSwap]);
    read_swapped_texture(load, "clank_skins", "skins", out.swapped_textures[kClankSkinSwap]);

    // Log how much a mod replaced, when it replaced anything.
    if (out.overridden_models > 0 || out.overridden_images > 0) {
        log::info(
            "level {}: {} meshes and {} textures from {}",
            out.level,
            out.overridden_models,
            out.overridden_images,
            out.overrides.string()
        );
    }

    // Authored visibility is not valid after arbitrary geometry/placement edits.
    if (out.overridden_models || load.edits["ties"].is_array() || load.edits["mobys"].is_array()
        || !out.spins.empty()) {
        out.pvs.grid.clear();
    }

    log::info(
        "level {}: baked PVS {} ({} bytes)",
        out.level,
        out.pvs.grid.empty() ? "unavailable" : "loaded",
        out.pvs.grid.size()
    );

    // The caller's runtime geometry goes in before the material overrides resolve.
    if (prepare_geometry) {
        prepare_geometry(out);
    }

    prepare_chrome_geometry(out);
    prepare_material_overrides(out);
    // The packs' HUD and effect pictures, read now behind the loading screen, not while playing.
    renderer::texture_pack::preload();
    renderer::pcsx2_pack::preload();
}

}  // namespace

bool load_level(
    const fs::path& dir, LevelData& out, std::string& error, const LevelLoadOptions& options
) {
    const profiling::Zone trace("Load level assets");
    const auto start = std::chrono::steady_clock::now();

    // The pack's pictures read ahead for this level and not used are freed, whatever the outcome.
    const DropPictures drop_pictures;

    read_pack_pictures_ahead(dir);
    start_level(out, dir, options.edited, options.mod_roots);
    out.original_texture_cache = options.original_texture_cache;
    LevelLoad load(dir, options.edited, out, error);

    // A level without a readable manifest fails to load.
    if (!json::parse_file((dir / "manifest.json").string(), load.manifest, error)) {
        return false;
    }

    out.game = load.manifest["game"].string();
    out.atmosphere = read_atmosphere(override_of(dir / "atmosphere.json", out, nullptr));
    read_lighting(dir, out);

    // Only the manifest formats this build reads are loaded; any other is an error that says why.
    if (!format_read(static_cast<int>(load.manifest["format"].number(-1)), dir, error)) {
        return false;
    }

    out.level = static_cast<int>(load.manifest["level"].number(-1));
    read_gravity_centre(dir, out);
    read_environment_transitions(dir, out, load.manifest["version"].string());

    if (options.exclude_destructible_scenery && !read_destructible_scenery(load)) {
        return false;
    }

    read_pvs(load);
    const auto parts = std::chrono::steady_clock::now();
    const double header_ms = elapsed_ms(start);

    {
        const ReadAheadScope read_ahead(load);

        // A part that cannot be read fails the load.
        if (!read_level_parts(load)) {
            return false;
        }
    }

    const auto finish = std::chrono::steady_clock::now();
    const double parts_ms = elapsed_ms(parts);

    // The levels of detail the frontend draws with.
    if (options.render_lods) {
        load_optional_shrub_billboards(out);
    }

    finish_level(load, options.prepare_geometry);

    // They copy the finished models.
    if (options.render_lods) {
        load_moby_lods(out);
    }

    // The CPU side of the load by stage, so a change of load time shows where it came from.
    log::info(
        "level {}: loaded in {:.0f} ms (manifest and PVS {:.0f} ms, models, pictures and "
        "placements {:.0f} ms, materials {:.0f} ms)",
        out.level,
        elapsed_ms(start),
        header_ms,
        parts_ms,
        elapsed_ms(finish)
    );

    return true;
}

}  // namespace openrac::scene
