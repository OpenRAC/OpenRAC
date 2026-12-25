// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// material_overrides.h's identity discovery and source-layer loading, without graphics API calls.
#include "polaris/features/scene/material_overrides.h"

#include <algorithm>
#include <charconv>
#include <exception>
#include <limits>
#include <set>

#include "common/log.h"
#include "common/parallel.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/texture_identities.h"

namespace openrac::scene {
namespace {
// Resolves model names written by the exporter; class numbers come from assets rather than game
// constants.
int class_number(std::string_view name) {
    name = name.substr(0, name.find_last_of('.'));
    const auto split = name.find('_');

    // A name with no underscore carries no class number.
    if (split == name.npos) {
        return -1;
    }

    int number = -1;
    const auto parsed = std::from_chars(name.data() + split + 1, name.data() + name.size(), number);

    return parsed.ec == std::errc{} && parsed.ptr == name.data() + name.size() ? number : -1;
}

// Uses stable layer vocabulary rather than the renderer's draw-order numbers.
std::string model_layer(std::string_view name) {
    // The exporter's name prefixes give the layer.
    if (name.starts_with("tie_")) {
        return "tie";
    }

    // Shrub models.
    if (name.starts_with("shrub_")) {
        return "shrub";
    }

    // Moby models.
    if (name.starts_with("moby_")) {
        return "moby";
    }

    return name.starts_with("terrain") ? "terrain" : "sky";
}

// Records only models the existing bake geometry exporter can include in static transport.
std::set<std::uint32_t> transport_models(const LevelData& level) {
    std::set<std::uint32_t> result;

    // Every instance of the terrain, tie, shrub and moby layers.
    for (std::size_t layer = static_cast<std::size_t>(Layer::Terrain);
         layer <= static_cast<std::size_t>(Layer::Mobys);
         ++layer) {
        // Each instance of the layer.
        for (const auto& instance : level.instances[layer]) {
            const bool moby = layer == static_cast<std::size_t>(Layer::Mobys);

            // Every non-moby model counts; a moby only when it is baked static, unblended, opaque
            // and unskinned.
            if (!moby
                || (instance.bake_static && !instance.stand_in && instance.palette < 0
                    && instance.blend == 0 && instance.tint[3] >= .99f
                    && level.models.at(instance.model).joints == 0)) {
                result.insert(instance.model);
            }
        }
    }

    // Extra bake surfaces always count.
    for (const auto& instance : level.bake_surfaces) {
        result.insert(instance.model);
    }

    return result;
}

// Recovers a logical exported path independently of mod selection and the player's absolute folder.
std::string logical_texture_path(const LevelData& level, const std::filesystem::path& path) {
    auto roots = level.mod_roots;

    roots.push_back(level.overrides);
    roots.push_back(level.dir);

    // The mods come first, then the override folder, then the level's own folder.
    for (const auto& root : roots) {
        // An unset override folder matches nothing.
        if (root.empty()) {
            continue;
        }

        const auto relative = path.lexically_relative(root);

        // The first root the path lies inside gives its relative form, with forward slashes.
        if (!relative.empty() && *relative.begin() != "..") {
            const auto utf8 = relative.generic_u8string();

            return {utf8.begin(), utf8.end()};
        }
    }

    return {};
}

// Copies one surface identity without exposing renderer-local indices in authored rules.
materials::Identity material_identity(
    const LevelData& level,
    std::size_t model,
    int material,
    const std::vector<materials::Identity>& images
) {
    const auto& mesh = level.models[model];
    const auto& surface = level.materials[static_cast<std::size_t>(material)];
    materials::Identity identity;

    // The material's image, when it has one, gives the texture's identity fields.
    if (surface.image >= 0 && static_cast<std::size_t>(surface.image) < images.size()) {
        identity = images[static_cast<std::size_t>(surface.image)];
    }

    identity.layer = model_layer(mesh.name);
    identity.class_id = class_number(mesh.name);

    // The explicit table also covers aliases and replacement model filenames.
    for (const auto& [class_id, entry] : level.moby_classes) {
        // The first non-alias entry for this model names its class.
        if (!entry.second && entry.first == model) {
            identity.layer = "moby";
            identity.class_id = class_id;
            break;
        }
    }

    identity.material_name = surface.name;
    identity.model = mesh.name;
    identity.material_slot = surface.source_slot.value_or(material);
    identity.metal = surface.metal;
    identity.cutout = surface.cutout;

    return identity;
}

// Visits unique model slots once, excluding invalid geometry indices before caching identities.
void append_model_materials(
    const LevelData& level,
    std::size_t model,
    const std::vector<materials::Identity>& images,
    const std::set<std::uint32_t>& transport,
    MaterialAssets& assets
) {
    const auto& mesh = level.models[model];
    std::set<int> visited;

    // Each primitive's material, once per model.
    for (const auto& primitive : mesh.primitives) {
        // Skip slots with no material, past the level's materials, or already added for this model.
        if (primitive.material < 0
            || static_cast<std::size_t>(primitive.material) >= level.materials.size()
            || !visited.insert(primitive.material).second) {
            continue;
        }

        assets.sources.push_back(
            {static_cast<std::uint32_t>(model),
             primitive.material,
             mesh.name,
             material_identity(level, model, primitive.material, images),
             transport.contains(static_cast<std::uint32_t>(model))}
        );
    }
}

// A synthetic slot exposes the existing shared water appearance without merging simulation geometry
// or state.
void append_water_material(MaterialAssets& assets) {
    Material water;

    water.name = "@water";
    const int slot = static_cast<int>(assets.originals.size());

    assets.originals.push_back(water);
    materials::Identity identity;

    identity.material_name = "@water";
    assets.sources.push_back(
        {std::numeric_limits<std::uint32_t>::max(),
         slot,
         "Water appearance",
         std::move(identity),
         false}
    );
}

// Fingerprints only requested texture representations, avoiding source PNG reads for decoded-only
// rules.
Result<std::vector<materials::Identity>> image_identities(
    const LevelData& level, const materials::Catalog& catalog
) {
    std::vector<materials::Identity> result(level.images.size());

    const bool legacy =
        std::any_of(catalog.rules.begin(), catalog.rules.end(), [](const auto& entry) {
            return !entry.second.match.texture_file_hash.empty();
        });

    // An image's file, hashed below for the old rules.
    struct SourceFile {
        std::size_t image;
        std::filesystem::path path;
        Result<std::string> digest;
    };

    std::vector<SourceFile> files;

    // Identify every image of the level.
    for (std::size_t image = 0; image < level.images.size(); ++image) {
        const auto& pixels = level.images[image];

        // A texture pack's picture is known by the original it replaced (and hashing a big one
        // took a quarter second); else the cache may already know the picture.
        if (image < level.image_identities.size() && !level.image_identities[image].empty()) {
            result[image].texture_hash = level.image_identities[image];
        } else if (image < level.image_hashes.size() && !level.image_hashes[image].empty()) {
            // The identity cache found it at this load.
            result[image].texture_hash = level.image_hashes[image];
        } else {
            // Neither: it is hashed now.
            result[image].texture_hash =
                materials::texture_identity(pixels.width, pixels.height, pixels.pixels);
        }

        // Procedural images can be identified by decoded content without an exported file.
        if (image >= level.image_paths.size()) {
            continue;
        }

        const auto path = std::filesystem::path(
            std::u8string(level.image_paths[image].begin(), level.image_paths[image].end())
        );
        result[image].texture_path = logical_texture_path(level, path);

        // Only old rules that match by file hash need the source file read.
        if (!legacy) {
            continue;
        }

        files.push_back({image, path, std::string{}});
    }

    parallel::for_each(files.size(), [&files](std::size_t at) {
        files[at].digest = materials::file_identity(files[at].path);
    });

    for (const SourceFile& file : files) {
        // A texture file that cannot be read stops the load.
        if (!file.digest) {
            return unexpected(file.digest.error());
        }

        result[file.image].texture_file_hash = *file.digest;
    }

    return result;
}

// Loads only selected emission references; ordinary profiles reuse their immutable assets without a
// second material copy.
Result<std::shared_ptr<const MaterialAssets>> emission_images(
    LevelData& level,
    std::shared_ptr<const MaterialAssets> assets,
    const materials::Catalog& catalog
) {
    std::shared_ptr<MaterialAssets> extended;

    // Find the emission texture each slot's rules select.
    for (const auto& source : assets->sources) {
        const auto selected = materials::resolve(catalog, source.identity);

        // A catalog that fails to resolve stops the load.
        if (!selected) {
            return unexpected(selected.error());
        }

        const auto texture = materials::text_value(selected->properties, "emission.texture");

        // Slots with no emission texture, or one already loaded, need nothing more.
        if (texture.empty() || assets->images.contains(std::string(texture))
            || (extended && extended->images.contains(std::string(texture)))) {
            continue;
        }

        const auto image = load_material_image(level, std::string(texture));

        // A texture that cannot be loaded stops the load.
        if (!image) {
            return unexpected(image.error());
        }

        // The first new texture copies the assets, so an unchanged level keeps sharing them.
        if (!extended) {
            extended = std::make_shared<MaterialAssets>(*assets);
        }

        extended->images[std::string(texture)] = *image;
        const auto at = static_cast<std::size_t>(*image);
        const auto& pixels = level.images[at];

        extended->image_hashes[*image] =
            at < level.image_identities.size() && !level.image_identities[at].empty()
                ? level.image_identities[at]
                : materials::texture_identity(pixels.width, pixels.height, pixels.pixels);
    }

    return extended ? std::shared_ptr<const MaterialAssets>(std::move(extended))
                    : std::move(assets);
}

// Fills `level.image_hashes` through the identity cache of its folder, and saves what was new.
void cached_image_hashes(LevelData& level) {
    TextureIdentities cache(texture_identities_file(level.dir));

    level.image_hashes.assign(level.images.size(), {});

    // A picture a texture pack replaced keeps its original's identity, so it is not looked up.
    for (std::size_t image = 0; image < level.images.size(); ++image) {
        // Only pictures with no identity of their own yet.
        if (image < level.image_identities.size() && !level.image_identities[image].empty()) {
            continue;
        }

        level.image_hashes[image] = cache.identity(level.images[image]);
    }

    const auto saved = cache.save();

    // A cache that cannot be written costs the next load its hashing, nothing more.
    if (!saved) {
        log::warn(
            "level {}: texture identities not cached: {}", level.level, saved.error().message
        );
    }

    log::info(
        "level {}: texture identities {} cached, {} hashed",
        level.level,
        cache.hits(),
        cache.misses()
    );
}

}  // namespace

Result<materials::Catalog> load_material_catalog(
    const LevelData& level, const std::filesystem::path& excluded
) {
    // A filesystem error while gathering the layers becomes the result's error.
    try {
        const auto name = "material-overrides.json";

        std::vector<std::filesystem::path> paths{
            level.dir / "materials/shared" / name,
            level.dir / "materials/version" / name,
            level.dir / "materials/level" / name,
            level.dir.parent_path() / name,
            level.dir / name
        };

        // The level's override folder comes after the level's own files.
        if (!level.overrides.empty()) {
            paths.push_back(level.overrides / name);
        }

        // Mods come last, in reverse, so the first mod is the top layer.
        for (auto root = level.mod_roots.rbegin(); root != level.mod_roots.rend(); ++root) {
            paths.push_back(*root / name);
        }

        materials::Catalog result;
        int layer = 0;
        const auto legacy = legacy_material_edits(level);

        // Old emission edits that cannot be read stop the load.
        if (!legacy) {
            return unexpected(legacy.error());
        }

        // Merge each layer in order; a later layer overrides an earlier one.
        for (const auto& path : paths) {
            // Imported legacy edits sit above tracked defaults and below explicit material
            // authoring.
            if (path == level.dir.parent_path() / name) {
                materials::merge_catalog(result, *legacy, layer++);
            }

            // The file the caller excluded is left out of the merge.
            if (path == excluded) {
                continue;
            }

            const auto source = materials::read_catalog(path);

            // A broken layer stops the load.
            if (!source) {
                return unexpected(source.error());
            }

            materials::merge_catalog(result, *source, layer++);
        }

        return result;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

std::filesystem::path material_author_path(const LevelData& level) {
    // The first mod is the one authored into, when there is one.
    if (!level.mod_roots.empty()) {
        return level.mod_roots.front() / "material-overrides.json";
    }

    // Then the level's override folder.
    if (!level.overrides.empty()) {
        return level.overrides / "material-overrides.json";
    }

    return level.dir / "material-overrides.json";
}

Result<std::shared_ptr<const MaterialAssets>> identify_materials(
    const LevelData& level, const materials::Catalog& catalog
) {
    // A filesystem error while identifying becomes the result's error.
    try {
        const auto images = image_identities(level, catalog);

        // An image identity that cannot be read stops the load.
        if (!images) {
            return unexpected(images.error());
        }

        auto assets = std::make_shared<MaterialAssets>();

        assets->originals = level.materials;
        const auto transport = transport_models(level);

        // Record each image's hash, and its path when it names a real picture.
        for (std::size_t image = 0; image < images->size(); ++image) {
            assets->image_hashes[static_cast<int>(image)] = (*images)[image].texture_hash;

            // Only images with a path and pixels can be named by an emission rule.
            if (!(*images)[image].texture_path.empty() && level.images[image].width > 0
                && level.images[image].height > 0) {
                assets->images[(*images)[image].texture_path] = static_cast<int>(image);
            }
        }

        // Add every model's material slots.
        for (std::size_t model = 0; model < level.models.size(); ++model) {
            append_model_materials(level, model, *images, transport, *assets);
        }

        append_water_material(*assets);
        return std::shared_ptr<const MaterialAssets>(std::move(assets));
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

void prepare_material_overrides(LevelData& level) {
    level.material_error.clear();
    level.material_assets.reset();
    level.material_bindings.reset();
    const auto catalog = load_material_catalog(level);

    // A catalog that cannot be loaded leaves the level drawn with its original materials.
    if (!catalog) {
        level.material_error = catalog.error().message;
        return;
    }

    // Legacy exports and ordinary fixtures retain their original path without hashing every image.
    if (catalog->rules.empty() && catalog->presets.empty()) {
        return;
    }

    // The identities of earlier runs come from the cache, so only new pictures are hashed.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::TextureIdentityCache)) {
        cached_image_hashes(level);
    }

    const auto assets = identify_materials(level, *catalog);

    // A failure in any later step also leaves the original materials, with the reason kept.
    if (!assets) {
        level.material_error = assets.error().message;
        return;
    }

    const auto extended = emission_images(level, *assets, *catalog);

    // An emission texture that cannot be loaded.
    if (!extended) {
        level.material_error = extended.error().message;
        return;
    }

    const auto bindings = resolve_materials(*extended, *catalog);

    // Rules that cannot be resolved.
    if (!bindings) {
        level.material_error = bindings.error().message;
        return;
    }

    level.material_assets = *extended;
    level.material_bindings = *bindings;
}

const MaterialBinding* MaterialBindings::find(std::uint32_t model, int material) const {
    const auto found = lookup.find({model, material});

    return found == lookup.end() ? nullptr : &bindings[found->second];
}

const Material& resolved_material(const LevelData& level, std::uint32_t model, int material) {
    // With bindings, the slot's resolved material wins.
    if (level.material_bindings) {
        const auto* binding = level.material_bindings->find(model, material);

        // A slot the bindings do not know uses the original.
        if (binding) {
            return binding->surface();
        }
    }

    return level.materials.at(static_cast<std::size_t>(material));
}

bool MaterialBindings::original(std::uint32_t model, int material) const {
    const auto* binding = find(model, material);

    return binding && materials::text_value(binding->values.properties, "type") == "original";
}
}  // namespace openrac::scene
