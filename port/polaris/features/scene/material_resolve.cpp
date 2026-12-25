// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Compiles neutral material overrides for scene/bake bindings, preserving original coverage and
// packet flags. It implements material_overrides.h's resolve_materials: each model slot's rules
// become a shared render record, and the stamp of what changes the static bake.
#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "assets/disc/checksum.h"
#include "polaris/features/scene/material_overrides.h"

namespace openrac::scene {
namespace {
// Applies only supplied scalars; absent fields retain the original exported value.
void scalar(const materials::Properties& properties, std::string_view key, float& target) {
    const auto found = properties.find(key);

    // A key the rules do not set leaves the exported value.
    if (found != properties.end()) {
        target = materials::number_value(properties, key, target);
    }
}

// Applies an optional checkbox without replacing unrelated original surface state.
void boolean(const materials::Properties& properties, std::string_view key, bool& target) {
    const auto found = properties.find(key);

    // A key the rules do not set leaves the exported state.
    if (found != properties.end()) {
        target = std::get<bool>(found->second);
    }
}

// Multiplies `result`'s colour by the rules' tint, channel by channel, when they set one.
void apply_tint(const materials::Properties& properties, Material& result) {
    const auto tint = properties.find("surface.tint");

    // A tint multiplies the exported colour, channel by channel.
    if (tint != properties.end()) {
        const auto value = materials::colour_value(properties, "surface.tint", {1, 1, 1});

        // Red, green and blue in turn.
        for (std::size_t channel = 0; channel < value.size(); ++channel) {
            result.colour[channel] *= value[channel];
        }
    }
}

// Applies the rules' runtime and bake emission intensities to `result`. A material that glows with
// no emission image of its own takes `original`'s base texture.
void apply_intensities(
    const Material& original, const materials::Properties& properties, Material& result
) {
    const auto runtime = properties.find("emission.runtime_intensity");

    // A runtime intensity sets all three emission channels.
    if (runtime != properties.end()) {
        result.emission.fill(materials::number_value(properties, "emission.runtime_intensity", 0));

        // A material with no emission image of its own glows with its base texture.
        if (result.emission_image < 0) {
            result.emission_image = original.image;
        }
    }

    const auto bake = properties.find("emission.bake_intensity");

    // A fixed bake intensity is kept apart from the visible emission.
    if (bake != properties.end()) {
        result.bake_intensity = materials::number_value(properties, "emission.bake_intensity", 0);

        // A material with no emission image of its own glows with its base texture in the bake.
        if (result.emission_image < 0) {
            result.emission_image = original.image;
        }
    }
}

// Applies the rules' bake mode to `result`. Fails when the mesh mode has no colour to bake.
Result<void> apply_bake_mode(const materials::Properties& properties, Material& result) {
    const auto bake_mode = materials::text_value(properties, "emission.bake_mode");

    // A bake mode replaces the averaging, cutout and mesh-colour settings with its own.
    if (!bake_mode.empty()) {
        result.average_emission_for_bake = false;
        result.bake_use_cutout = bake_mode == "texture";
        result.bake_mesh_rgb.reset();

        // The mesh mode bakes one fixed colour instead of a texture.
        if (bake_mode == "mesh") {
            // The mesh mode cannot work without the colour to bake.
            if (!properties.contains("emission.bake_mesh_rgb")) {
                return unexpected(Error{"mesh emission requires emission.bake_mesh_rgb"});
            }

            result.bake_mesh_rgb =
                materials::colour_value(properties, "emission.bake_mesh_rgb", {});
        }
    }

    return {};
}

// Applies the rules' choice of emission image to `result`: the base texture, none, or a named
// texture from `assets`. Fails when the named texture was not loaded.
Result<void> apply_emission_image(
    const materials::Properties& properties, const MaterialAssets& assets, Material& result
) {
    const auto base = properties.find("emission.use_base_texture");

    // The base-texture switch makes the base texture the emission image, or turns the image off.
    if (base != properties.end()) {
        result.emission_image = std::get<bool>(base->second) ? result.image : -1;
    }

    const auto texture = properties.find("emission.texture");

    // A named emission texture has to be one emission_images already loaded.
    if (texture != properties.end()) {
        const auto found = assets.images.find(std::get<std::string>(texture->second));

        // A texture that was not loaded means the assets and the catalog disagree.
        if (found == assets.images.end()) {
            return unexpected(
                Error{
                    "material emission texture is not loaded: "
                    + std::get<std::string>(texture->second)
                }
            );
        }

        result.emission_image = found->second;
    }

    return {};
}

// Copies visible/base properties while keeping alpha, image identity, wrapping and render passes
// intact.
Result<Material> surface(
    const Material& original, const materials::Properties& properties, const MaterialAssets& assets
) {
    Material result = original;

    // The "original" type keeps the exported material untouched.
    if (materials::text_value(properties, "type") == "original") {
        return result;
    }

    // Lit glass is drawn blended.
    if (materials::text_value(properties, "type") == "glass-lit") {
        result.blend = true;
    }

    apply_tint(properties, result);
    scalar(properties, "surface.diffuse_scale", result.diffuse_scale);
    apply_intensities(original, properties, result);
    boolean(properties, "emission.vertex_colour", result.emission_vertex_colour);
    boolean(properties, "emission.average_for_bake", result.average_emission_for_bake);
    const auto mode = apply_bake_mode(properties, result);

    // A bake mode the surface cannot take stops it.
    if (!mode) {
        return unexpected(mode.error());
    }

    boolean(properties, "emission.bake_use_cutout", result.bake_use_cutout);
    scalar(properties, "emission.contrast", result.emission_contrast);
    const auto image = apply_emission_image(properties, assets, result);

    // An emission image that is not there stops it.
    if (!image) {
        return unexpected(image.error());
    }

    return result;
}

// Compares effective bake energy rather than visible emission when a fixed bake intensity is
// present.
std::array<float, 3> baked_emission(const Material& material) {
    // A fixed mesh colour is the bake's emission as it is.
    if (material.bake_mesh_rgb) {
        return *material.bake_mesh_rgb;
    }

    auto value = material.emission;

    // A fixed bake intensity replaces the visible emission's channels.
    if (material.bake_intensity) {
        value.fill(*material.bake_intensity);
    }

    return value;
}

// Runtime-only properties and visible emission with a fixed bake intensity cannot invalidate static
// GI.
bool transport_changed(const Material& original, const Material& current) {
    // A change between blended and opaque changes what the bake sees.
    if (original.blend != current.blend) {
        return true;
    }

    // A change in red, green or blue changes the bake's diffuse colour.
    for (std::size_t channel = 0; channel < 3; ++channel) {
        // Any one channel is enough.
        if (original.colour[channel] != current.colour[channel]) {
            return true;
        }
    }

    // The diffuse scale or the baked emission changed.
    if (original.diffuse_scale != current.diffuse_scale
        || baked_emission(original) != baked_emission(current)) {
        return true;
    }

    const auto emission = baked_emission(current);
    const bool emits = *std::max_element(emission.begin(), emission.end()) > 0;

    // For an emitting surface, a switch between mesh colour and texture, or of the cutout, counts
    // too.
    if (emits
        && (original.bake_mesh_rgb.has_value() != current.bake_mesh_rgb.has_value()
            || original.bake_use_cutout != current.bake_use_cutout)) {
        return true;
    }

    return emits && !current.bake_mesh_rgb
           && (original.emission_image != current.emission_image
               || original.emission_contrast != current.emission_contrast
               || original.average_emission_for_bake != current.average_emission_for_bake
               || original.emission_vertex_colour != current.emission_vertex_colour);
}

// Fingerprints normalized authored transport fields only after they change effective static
// transport.
Result<std::string> transport_stamp(
    const MaterialSource& source,
    const Material& original,
    const MaterialBinding& binding,
    const MaterialAssets& assets
) {
    // Only opaque, non-metal surfaces the bake includes, and that changed what it sees, get a
    // stamp.
    if (!source.transport || original.metal || original.blend || original.colour[3] < .99f
        || !transport_changed(original, binding.surface())) {
        return std::string{};
    }

    materials::Catalog projected;
    auto properties = materials::transport_properties(binding.values.properties);

    // A mesh colour bake leaves the texture-emission fields out of the stamp.
    if (binding.surface().bake_mesh_rgb) {
        // None of these reach a mesh colour bake.
        for (const auto* key :
             {"emission.runtime_intensity",
              "emission.bake_intensity",
              "emission.texture",
              "emission.use_base_texture",
              "emission.contrast",
              "emission.vertex_colour",
              "emission.average_for_bake"}) {
            properties.erase(key);
        }
    } else {
        properties.erase("emission.bake_mesh_rgb");

        // A texture bake ignores the averaging switch.
        if (materials::text_value(properties, "emission.bake_mode") == "texture") {
            properties.erase("emission.average_for_bake");
        }

        // A bake override inherited from a legacy profile also decouples visible emission changes.
        if (binding.surface().bake_intensity) {
            properties.erase("emission.runtime_intensity");
        }
    }

    projected.presets.emplace("transport", std::move(properties));
    const auto text = materials::catalog_text(projected);

    // A catalog that cannot be written out stops the resolve.
    if (!text) {
        return unexpected(text.error());
    }

    std::string stamp = source.model_name + ":" + std::to_string(source.material) + ":" + *text;

    // A referenced mod texture can change transport without changing its authored filename.
    if (!binding.surface().bake_mesh_rgb
        && binding.values.properties.contains("emission.texture")) {
        const auto image = assets.image_hashes.find(binding.surface().emission_image);

        // An image with a known hash adds it to the stamp.
        if (image != assets.image_hashes.end()) {
            stamp += image->second;
        }
    }

    return stamp;
}

// The shared render records already built, by material slot and resolved properties.
using RecordCache =
    std::map<std::pair<int, materials::Properties>, std::shared_ptr<const MaterialRecord>>;

// Gives `definition` the default for the slot's kind (an unedited sky, the water, a metal) when it
// has no type or shading of its own.
void add_kind_default(const MaterialSource& source, materials::Properties& definition) {
    // A slot with no type or shading of its own gets the default for its kind.
    if (!definition.contains("type") && !definition.contains("shading")) {
        // An unedited sky stays as exported.
        if (source.identity.layer == "sky" && definition.empty()) {
            definition["type"] = std::string("original");
        } else if (source.identity.material_name == "@water") {
            definition["shading"] = std::string("water");
            definition.try_emplace("surface.roughness", .22);
            definition.try_emplace("surface.reflectivity", .02037);
        } else if (source.identity.metal) {
            const bool glass = source.identity.material_name.starts_with("metal_glass");

            definition["shading"] = std::string(glass ? "glass" : "chrome");
            definition.try_emplace("surface.roughness", glass ? .08 : .25);
            definition.try_emplace("surface.reflectivity", glass ? .04 : .65);
        }
    }
}

// Names a definition no named material gave by its content, so equal slots share it, into
// `resolved.material`, and applies a saved edit of that name from `catalog` to `definition`.
// Fails when the definition cannot be written out.
Result<void> name_generated(
    const materials::Catalog& catalog,
    materials::Properties& definition,
    materials::Resolved& resolved
) {
    materials::Catalog named;

    named.presets.emplace("surface", definition);
    const auto text = materials::catalog_text(named);

    // A definition that cannot be written out stops the resolve.
    if (!text) {
        return unexpected(text.error());
    }

    assets::disc::Sha256 digest;

    digest.update(std::span(reinterpret_cast<const std::uint8_t*>(text->data()), text->size()));
    const auto name = definition == materials::material_definition({})
                          ? std::string("lit-default")
                          : std::string(materials::text_value(definition, "type")) + "-"
                                + assets::disc::to_hex(digest.finish()).substr(0, 12);
    resolved.material = name;

    // A saved edit to a generated shared definition keeps its stable assignment.
    if (const auto edited = catalog.presets.find(name); edited != catalog.presets.end()) {
        // Each field of the saved edit, with its source when the catalog records one.
        for (const auto& [key, value] : edited->second) {
            definition[key] = value;
            const auto origins = catalog.preset_sources.find(name);

            // Keep where the field came from, for the inspector.
            if (origins != catalog.preset_sources.end() && origins->second.contains(key)) {
                resolved.sources[key] = origins->second.at(key);
            }
        }

        definition = materials::material_definition(std::move(definition));
    }

    return {};
}

// Checks that the slot can take its resolved `properties`: lit water only on the water, a known fur
// profile, and foliage only on a colour surface (its original in `assets` not a metal overlay).
// Throws std::out_of_range when `assets` has no original for the slot's material.
Result<void> check_slot(
    const MaterialSource& source,
    const materials::Properties& properties,
    const MaterialAssets& assets
) {
    const auto family = materials::text_value(properties, "shading");

    // Lit water needs the level's water slot; other geometry cannot use it.
    if (family == "water" && source.identity.material_name != "@water") {
        return unexpected(Error{"the Lit water option requires the level's water geometry"});
    }

    const auto coverage = materials::text_value(properties, "fur.profile");

    // Only the ratchet-original fur profile is known.
    if (!coverage.empty() && coverage != "ratchet-original") {
        return unexpected(Error{"unknown verified fur coverage profile"});
    }

    const auto& original = assets.originals.at(static_cast<std::size_t>(source.material));

    // Foliage shading draws a colour surface; a metal overlay has none.
    if (family == "foliage" && original.metal) {
        return unexpected(
            Error{"foliage shading requires a colour surface rather than a reflective overlay"}
        );
    }

    return {};
}

// Returns the shared record of `original` under `properties` from `records`, building it and adding
// it to `result.records` for the first slot that has them. Fails when the surface cannot take the
// properties.
Result<std::shared_ptr<const MaterialRecord>> shared_record(
    RecordCache& records,
    int material,
    const Material& original,
    const materials::Properties& properties,
    MaterialBindings& result
) {
    const auto key = std::pair(material, properties);

    const auto [record, inserted] = records.try_emplace(key);

    // The first slot with this material and these properties builds the shared record.
    if (inserted) {
        const auto built = surface(original, properties, *result.assets);

        // Properties the surface cannot take stop the resolve.
        if (!built) {
            return unexpected(built.error());
        }

        record->second =
            std::make_shared<const MaterialRecord>(MaterialRecord{*built, records.size()});
        result.records.push_back(record->second);
    }

    return record->second;
}

// Puts the slot's definition into `result`'s catalog under its material's name: the generated
// one with the sources of its fields, a named one expanded from `catalog`.
void publish_definition(
    const materials::Catalog& catalog,
    const materials::Resolved& resolved,
    bool generated,
    MaterialBindings& result
) {
    result.catalog.presets[resolved.material] =
        generated ? resolved.properties
                  : materials::material_definition(catalog.presets.at(resolved.material));

    // A generated definition carries the sources of its fields.
    if (generated) {
        result.catalog.preset_sources[resolved.material] = resolved.sources;
    }
}

// Resolves one model slot's properties from `catalog` into a binding added to `result`, sharing
// records through `records`. Fails on rules that do not resolve or that the slot cannot take.
Result<void> resolve_slot(
    const MaterialSource& source,
    const materials::Catalog& catalog,
    MaterialBindings& result,
    RecordCache& records
) {
    auto properties = materials::resolve(catalog, source.identity);

    // A slot whose rules fail to resolve stops the resolve.
    if (!properties) {
        return unexpected(properties.error());
    }

    // Every surface references one reusable definition, including untouched original
    // assets.
    auto definition = properties->properties;

    add_kind_default(source, definition);
    definition = materials::material_definition(std::move(definition));
    const bool generated = properties->material.empty();

    // A definition no named material gave is named by its content, so equal slots share it.
    if (generated) {
        const auto named = name_generated(catalog, definition, *properties);

        // A definition that cannot be named stops the resolve.
        if (!named) {
            return unexpected(named.error());
        }
    }

    properties->properties = std::move(definition);
    publish_definition(catalog, *properties, generated, result);

    const auto usable = check_slot(source, properties->properties, *result.assets);

    // Properties the slot cannot take stop the resolve.
    if (!usable) {
        return unexpected(usable.error());
    }

    const auto& original = result.assets->originals.at(static_cast<std::size_t>(source.material));

    const auto record =
        shared_record(records, source.material, original, properties->properties, result);

    // A record that cannot be built stops the resolve.
    if (!record) {
        return unexpected(record.error());
    }

    MaterialBinding binding{*record, *properties};
    const auto stamp = transport_stamp(source, original, binding, *result.assets);

    // A transport stamp that cannot be made stops the resolve.
    if (!stamp) {
        return unexpected(stamp.error());
    }

    result.transport_stamp += *stamp;
    result.lookup.emplace(std::pair(source.model, source.material), result.bindings.size());
    result.bindings.push_back(std::move(binding));

    return {};
}

// Expands every named definition of `result`'s catalog to its full set of fields, and drops the
// legacy presets of `catalog` that no slot is assigned to.
void finish_catalog(const materials::Catalog& catalog, MaterialBindings& result) {
    // Expand every named definition to its full set of fields.
    for (auto& [name, definition] : result.catalog.presets) {
        definition = materials::material_definition(std::move(definition));
    }

    // Legacy sparse contributors are import inputs, not separate editable materials.
    for (const auto& [name, definition] : catalog.presets) {
        const bool legacy = std::ranges::any_of(catalog.rules, [&](const auto& item) {
            return item.second.preset == name;
        });
        const bool assigned = std::ranges::any_of(result.bindings, [&](const auto& binding) {
            return binding.values.material == name;
        });

        // A legacy preset no slot is assigned to is dropped.
        if (legacy && !assigned) {
            result.catalog.presets.erase(name);
        }
    }
}
}  // namespace

Result<std::shared_ptr<const MaterialBindings>> resolve_materials(
    std::shared_ptr<const MaterialAssets> assets, const materials::Catalog& catalog
) {
    // A filesystem or parser exception becomes the result's error.
    try {
        // Bindings need the level's identities first.
        if (!assets) {
            return unexpected(Error{"material identities are unavailable"});
        }

        auto result = std::make_shared<MaterialBindings>();

        result->assets = std::move(assets);
        result->source_catalog = catalog;
        result->catalog = catalog;
        RecordCache records;

        // Resolve each model slot's properties from the catalog.
        for (const auto& source : result->assets->sources) {
            const auto resolved = resolve_slot(source, catalog, *result, records);

            // A slot that cannot be resolved stops the resolve.
            if (!resolved) {
                return unexpected(resolved.error());
            }
        }

        finish_catalog(catalog, *result);
        return std::shared_ptr<const MaterialBindings>(std::move(result));
    } catch (const std::exception& error) {
        return unexpected(Error{std::string("cannot resolve material bindings: ") + error.what()});
    }
}
}  // namespace openrac::scene
