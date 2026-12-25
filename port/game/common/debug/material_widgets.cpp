// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Material Studio's schema-backed controls and compatible finish library.
#include "debug/material_widgets.h"

#include <algorithm>
#include <array>
#include <limits>

#include "debug/material_presets.h"
#include "debug/menu_ui.h"
#include "frontend.h"
#include "polaris/enhanced/renderer/material_runtime.h"

namespace openrac::frontend::debug_overlay {
namespace {
// Field provenance distinguishes unsaved edits from inherited and saved values.
bool unsaved_property(const std::map<std::string, std::string>& sources, const std::string& key) {
    const auto found = sources.find(key);

    return found != sources.end() && found->second == "Unsaved material edit";
}

// Edits the Lit surface option without enabling unsupported shader families.
bool family_widget(std::string& value, const char* label) {
    // The combo lists Regular first and Water second, so the index follows the stored family.
    int selected = value == "water" ? 1 : 0;

    // Nothing changes until the user picks an entry.
    if (!ImGui::Combo(label, &selected, "Regular\0Water\0")) {
        return false;
    }

    // Index 1 is Water; every other pick is the regular family.
    value = selected == 1 ? "water" : "standard";

    return true;
}

// Applies the reviewed roughness floor to foliage controls.
materials::Field applicable_field(materials::Field field, const materials::Properties& properties) {
    // Foliage below this roughness shows hard leaf highlights, so its slider starts at 0.35.
    if (field.path == "surface.roughness"
        && materials::text_value(properties, "shading") == "foliage") {
        field.minimum = .35;
    }

    return field;
}

// Edits bounded scalars while keeping HDR emission controls unbounded by slider precision.
bool number_widget(const materials::Field& field, materials::Value& value, const char* label) {
    double number = std::get<double>(value);
    // A maximum past half of float's range marks an unbounded HDR field that a slider cannot span.
    const bool hdr = field.maximum > std::numeric_limits<float>::max() / 2.0;
    bool changed = false;

    // An HDR value is typed in and clamped; a bounded one gets a clamped slider.
    if (hdr) {
        changed = ImGui::InputDouble(label, &number);
        number = std::clamp(number, field.minimum, field.maximum);
    } else {
        changed = ImGui::SliderScalar(
            label,
            ImGuiDataType_Double,
            &number,
            &field.minimum,
            &field.maximum,
            "%.3f",
            ImGuiSliderFlags_AlwaysClamp
        );
    }

    // Only a change is written back, so an untouched field keeps its exact value.
    if (changed) {
        value = number;
    }

    return changed;
}

// Dispatches schema fields to typed controls; asset paths remain read-only.
bool property_widget(const materials::Field& field, materials::Value& value, bool labelled = true) {
    // In a table the label is in its own column, so the widget gets a hidden ImGui id.
    const std::string label = labelled ? std::string(field.label) : "##value";

    // Each field kind has its own control.
    switch (field.kind) {
        // A switch is a checkbox.
        case materials::Kind::Boolean:
            return ImGui::Checkbox(label.c_str(), &std::get<bool>(value));
        // A number is a slider or, for HDR, a typed value.
        case materials::Kind::Number:
            return number_widget(field, value, label.c_str());
        // A colour is edited in floats and stored back in doubles.
        case materials::Kind::Colour: {
            auto& colour = std::get<std::array<double, 3>>(value);
            std::array<float, 3> edit{
                static_cast<float>(colour[0]),
                static_cast<float>(colour[1]),
                static_cast<float>(colour[2])
            };

            // Nothing is written until the user changes the colour.
            if (!ImGui::ColorEdit3(label.c_str(), edit.data())) {
                return false;
            }

            colour = {edit[0], edit[1], edit[2]};
            return true;
        }
        // Text is read-only except the type and shading fields, which have their own pickers.
        case materials::Kind::Text: {
            auto& text = std::get<std::string>(value);

            // The material type picks from the supported types.
            if (field.path == "type") {
                return type_widget(text, label.c_str());
            }

            // The shading family picks regular or water.
            if (field.path == "shading") {
                return family_widget(text, label.c_str());
            }

            // Outside a table the label goes before the text; in a table it is in its own column.
            if (labelled) {
                ImGui::Text("%s: %s", label.c_str(), text.c_str());
            } else {
                ImGui::TextWrapped("%s", text.c_str());
            }

            return false;
        }
    }

    return false;
}

// Groups compatible finishes for the library selector.
const char* preset_group(PresetSurface surface) {
    // Water and ocean share a heading, and so do dry and wet fur.
    switch (surface) {
        case PresetSurface::Opaque:
            return "Opaque surfaces";
        case PresetSurface::Metal:
            return "Bare metals";
        case PresetSurface::Glass:
            return "Thin glass";
        case PresetSurface::Water:
        case PresetSurface::Ocean:
            return "Water";
        case PresetSurface::Foliage:
            return "Foliage";
        case PresetSurface::DryFur:
        case PresetSurface::WetFur:
            return "Fur";
    }

    return "";
}

// Reports why the current surface cannot use a library finish.
const char* preset_requirement(PresetSurface surface, const materials::Identity& identity) {
    // The level's water has the reserved material name "@water".
    const bool water = identity.material_name == "@water";

    // Each finish fits only the surfaces its shading can draw.
    switch (surface) {
        case PresetSurface::Opaque:
        case PresetSurface::Foliage:
        case PresetSurface::Metal:
            // Plain finishes need a regular colour material: not water, metal or the sky.
            return !water && !identity.metal && identity.layer != "sky"
                       ? nullptr
                       : "Select a regular colour material.";
        // Glass fits any object or world surface but water and the sky.
        case PresetSurface::Glass:
            return !water && identity.layer != "sky" ? nullptr
                                                     : "Select an object or world surface.";
        // Water finishes fit only the level's water material.
        case PresetSurface::Water:
        case PresetSurface::Ocean:
            return water ? nullptr : "Select the level's water material.";
        // Fur fits only the coat material of a known fur profile.
        case PresetSurface::DryFur:
        case PresetSurface::WetFur:
            // The fur profiles name the class and material of Ratchet's coat in each game.
            for (const auto* profile :
                 {&enhanced::rac1_fur_profile(), &enhanced::rac2_fur_profile()}) {
                // The surface is the coat when its moby class and material match the profile.
                if (identity.layer == "moby" && !identity.metal
                    && identity.class_id == profile->class_id
                    && identity.material_name == profile->material) {
                    return nullptr;
                }
            }

            return "Select Ratchet's fur material. The renderer verifies the coat coverage.";
    }

    // Every surface kind returned above; this answers an unknown kind.
    return "Select a compatible material.";
}

// Reverts only fields whose provenance identifies an unsaved edit.
void revert_control(
    const std::string& material,
    const std::string& key,
    const std::map<std::string, std::string>& sources
) {
    // Column 2 is the Revert column; the button is greyed unless the field has an unsaved edit.
    ImGui::TableSetColumnIndex(2);
    ImGui::BeginDisabled(!unsaved_property(sources, key));

    // A press drops the unsaved edit of this one property.
    if (ImGui::SmallButton("Revert")) {
        const bool restored = frontend::undo_material_preset(material, key, s.material_error);

        // The undo failed, so its reason is shown under the button.
        if (!restored) {
            ImGui::TextWrapped("%s", s.material_error.c_str());
        }
    }

    ImGui::EndDisabled();

    // The tooltip says what Revert keeps.
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Revert an unsaved edit to this property. Saved values are kept.");
    }
}

// Draws a typed value and its field-level Revert action.
void property_row(
    const std::string& material,
    const std::string& key,
    const materials::Value& current,
    const materials::Properties& properties,
    const std::map<std::string, std::string>& sources
) {
    const auto* field = materials::field(key);

    // A key the schema does not know has no control.
    if (!field) {
        return;
    }

    auto value = current;

    ImGui::PushID(key.c_str());
    ImGui::TableNextRow();
    // Column 0 holds the label and column 1 the control.
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped("%.*s", static_cast<int>(field->label.size()), field->label.data());
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.f);

    // An edit goes straight into the shared material definition.
    if (property_widget(applicable_field(*field, properties), value, false)) {
        const bool applied =
            frontend::patch_material_preset(material, key, std::move(value), s.material_error);

        // The patch failed, so its reason is shown under the control.
        if (!applied) {
            ImGui::TextWrapped("%s", s.material_error.c_str());
        }
    }

    revert_control(material, key, sources);
    ImGui::PopID();
}

// Shows inherited defaults without authoring them and filters controls to the selected type.
void properties_table(
    const std::string& material,
    const materials::Properties& properties,
    const enhanced::MaterialEditor& editor,
    const std::string& type
) {
    const auto& origins = editor.bindings->catalog.preset_sources;
    const auto origin = origins.find(material);
    const std::map<std::string, std::string> empty;
    // A material with no recorded sources has no unsaved edits.
    const auto& sources = origin == origins.end() ? empty : origin->second;

    // Three columns: property, value and Revert. A clipped table draws nothing.
    if (!ImGui::BeginTable(
            "Shared material properties",
            3,
            ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg
                | ImGuiTableFlags_BordersInnerH
        )) {
        return;
    }

    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 1.f);
    // The value column is 1.35 times as wide as the label column, and Revert is 48 dp.
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.35f);
    ImGui::TableSetupColumn("Revert", ImGuiTableColumnFlags_WidthFixed, dp(48.f));
    scene::Material inherited;

    // The first slot that uses the material gives the inherited values shown as defaults.
    for (const auto& binding : editor.bindings->bindings) {
        // Any slot that uses the material has the same inherited values.
        if (binding.values.material == material) {
            inherited = binding.surface();
            break;
        }
    }

    const auto controls = material_control_properties(properties, inherited);

    // Only the fields of the selected type are shown.
    for (const auto& [key, current] : controls) {
        // Glass shows only its own, reflection, roughness and reflectivity fields.
        if (type == "glass-lit" && !key.starts_with("glass.") && !key.starts_with("reflection.")
            && key != "surface.roughness" && key != "surface.reflectivity") {
            continue;
        }

        // The type has its own picker above, and each family's fields hide under other types.
        if (key == "type" || (key == "shading" && type != "lit")
            || ((key.starts_with("glass.") || key == "reflection.opacity") && type != "glass-lit")
            || (key.starts_with("foliage.") && type != "foliage")
            || (key.starts_with("fur.") && type != "lit-fur" && type != "lit-wet-fur")
            || (key.starts_with("wetness.") && type != "lit-wet-fur")
            || (key.starts_with("ocean.")
                && materials::text_value(properties, "shading") != "water")) {
            continue;
        }

        property_row(material, key, current, properties, sources);
    }

    ImGui::EndTable();
}

// Draws the preset library's list, grouped by kind of surface; a pick sets `selection`.
void preset_library_combo(int& selection) {
    // A negative selection means no finish is chosen yet.
    if (ImGui::BeginCombo(
            "Preset library", selection < 0 ? "Choose a finish" : kMaterialPresets[selection].name
        )) {
        std::string_view last_group;

        // The table is in group order, so a heading is drawn where the group changes.
        for (int i = 0; i < static_cast<int>(std::size(kMaterialPresets)); ++i) {
            const auto& preset = kMaterialPresets[i];
            const std::string_view group = preset_group(preset.surface);

            // The first finish of a group shows the group's heading.
            if (group != last_group) {
                ImGui::TextDisabled("%.*s", static_cast<int>(group.size()), group.data());
                last_group = group;
            }

            // A pick remembers the finish for the assign button.
            if (ImGui::Selectable(preset.name, i == selection)) {
                selection = i;
            }

            // The tooltip says where the finish fits.
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", preset.description);
            }
        }

        ImGui::EndCombo();
    }
}

// Returns why `preset` does not fit one of the selected `slots`, the first one found; null when it
// fits them all.
const char* first_requirement(
    const scene::MaterialBindings& bindings,
    const MaterialPreset& preset,
    std::span<const std::size_t> slots
) {
    const char* requirement = nullptr;

    // The first selected slot the finish does not fit gives the reason shown.
    for (const auto slot : slots) {
        requirement = preset_requirement(preset.surface, bindings.assets->sources[slot].identity);

        // One unfit slot is enough to refuse the finish.
        if (requirement) {
            break;
        }
    }

    return requirement;
}

// Returns the library material's name of the finish `preset_name`: "library." and the name in
// lower case with dashes.
std::string library_material_name(const char* preset_name) {
    std::string name = "library.";

    // Each character of the finish name goes into the material name.
    for (const char c : std::string_view(preset_name)) {
        // Capitals become lower case.
        if (c >= 'A' && c <= 'Z') {
            name += static_cast<char>(c + 'a' - 'A');
        } else {
            // A space becomes a dash; other characters stay.
            name += c == ' ' ? '-' : c;
        }
    }

    return name;
}

}  // namespace

bool type_widget(std::string& value, const char* label) {
    bool changed = false;

    // The stored id names the entry shown; an unknown id shows as Lit.
    const auto current = std::ranges::find_if(materials::kMaterialTypes, [&](const auto& type) {
        return type.id == value;
    });
    const auto current_label = current == std::end(materials::kMaterialTypes)
                                   ? std::string("Lit")
                                   : std::string(current->label);

    // The list is drawn only while the combo is open.
    if (ImGui::BeginCombo(label, current_label.c_str())) {
        // Every supported type is offered.
        for (const auto& type : materials::kMaterialTypes) {
            const std::string type_label(type.label);

            // A pick replaces the stored type id.
            if (ImGui::Selectable(type_label.c_str(), type.id == value)) {
                value = type.id;
                changed = true;
            }
        }

        ImGui::EndCombo();
    }

    return changed;
}

void foliage_diagnostics() {
    auto controls = frontend::foliage_controls();

    // The foliage view is a renderer setting, so it is applied at once and not saved in a material.
    if (ImGui::Combo(
            "Foliage view", &controls.debug, "Shaded\0Material mask\0Transmission\0Normals\0"
        )) {
        const bool applied = frontend::set_foliage_controls(controls, s.material_error);

        // The renderer refused the setting, so its reason is shown.
        if (!applied) {
            ImGui::TextWrapped("%s", s.material_error.c_str());
        }
    }
}

void library_controls(const scene::MaterialBindings& bindings, std::span<const std::size_t> slots) {
    auto& selection = s.material_library_preset;

    preset_library_combo(selection);

    // With no finish chosen there is nothing to assign.
    if (selection < 0) {
        return;
    }

    const auto& preset = kMaterialPresets[selection];

    ImGui::TextWrapped("%s", preset.description);
    const char* requirement = first_requirement(bindings, preset, slots);

    // The reason says which surface to select instead.
    if (requirement) {
        ImGui::TextDisabled("%s", requirement);
    }

    ImGui::BeginDisabled(requirement != nullptr);

    // The library material's name is "library." and the finish name in lower case with dashes.
    if (ImGui::Button(slots.size() == 1 ? "Assign finish" : "Assign finish to selected surfaces")) {
        const std::string name = library_material_name(preset.name);

        frontend::assign_material(slots, name, preset_properties(preset), s.material_error);
    }

    ImGui::EndDisabled();
}

void preset_controls(
    const std::string& material, const materials::Properties& properties, bool heading
) {
    const auto editor = frontend::material_editor();

    // The heading names the material and warns that the edit is shared.
    if (heading) {
        ImGui::TextWrapped("%s", material.c_str());
        ImGui::TextWrapped("Editing this material changes every surface using it.");
    }

    auto type = std::string(materials::text_value(properties, "type", "lit"));

    ImGui::TextUnformatted("Material type");
    ImGui::SetNextItemWidth(-1.f);

    // A new type is written to the material at once.
    if (type_widget(type, "##material_type")) {
        frontend::patch_material_preset(material, "type", type, s.material_error);
    }

    // The original type has no enhanced properties to edit.
    if (type == "original") {
        ImGui::TextWrapped(
            "Uses the original surface appearance without enhanced material lighting."
        );
        return;
    }

    // Fur types draw on data the editor does not show, so a note says where it comes from.
    if (type == "lit-fur" || type == "lit-wet-fur") {
        ImGui::TextWrapped(
            "Fur detail uses verified coat coverage. Wetness uses the existing contact simulation."
        );
    }

    properties_table(material, properties, *editor, type);
}

}  // namespace openrac::frontend::debug_overlay
