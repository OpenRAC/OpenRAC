// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Unified material authoring window, using the shared schema and explicit sparse property edits.
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <vector>

#include "debug/material_presets.h"
#include "debug/material_widgets.h"
#include "debug/menu_ui.h"
#include "enhanced/renderer/foliage.h"
#include "enhanced/renderer/material_runtime.h"
#include "frontend.h"
#include "renderer/gl/gl.h"

namespace openrac::frontend::debug_overlay {
namespace {
// Retains inherited values until a widget changes; displayed defaults never become authored overrides implicitly.
materials::Properties displayed_properties(const scene::MaterialBinding& binding) {
    return material_control_properties(binding.values.properties, binding.surface());
}

// Returns true when a rule of this editor session targets the surface at `index`: its own model and
// slot, or, for the level's water, the water material.
bool surface_has_local_changes(
    const enhanced::MaterialEditor& editor,
    const scene::MaterialBindings& bindings,
    std::size_t index
) {
    const auto& identity = bindings.assets->sources[index].identity;
    const auto& applied = bindings.bindings[index].values.rules;

    // A rule from a shared file that only happens to match does not count as a local change.
    return std::ranges::any_of(applied, [&](const auto& id) {
        const auto& rule = bindings.catalog.rules.at(id);
        return editor.local_rules.contains(id)
               && ((rule.match.model == identity.model && rule.match.material_slot
                    && rule.match.material_slot == identity.material_slot)
                   || (identity.material_name == "@water" && rule.match.material_name == "@water"));
    });
}

// Returns the text under a surface in the lists: its shared material, or whether it has edits.
std::string surface_material_label(
    const enhanced::MaterialEditor& editor,
    const scene::MaterialBindings& bindings,
    std::size_t index
) {
    const auto& material = bindings.bindings[index].values.material;

    // A surface bound to a shared material is named by it.
    if (!material.empty()) {
        return material;
    }

    return surface_has_local_changes(editor, bindings, index) ? "Custom changes" : "Level defaults";
}

// Makes the surface at `index` the active one and clears the shared material and the last error.
void select_surface(const scene::MaterialBindings&, std::size_t index) {
    s.material_selection = index;
    s.material_preset.clear();
    s.material_error.clear();
}

// Selects the surface the Moby picker last hit. False, with `s.material_error` set, when there is
// no hit in this level or the hit has no editable binding.
bool pick_binding(const scene::MaterialBindings& bindings, const Shown& shown) {
    s.material_extra_slots.clear();
    s.material_selection.reset();
    const auto& hit = s.picker_result.hit;

    // A hit from another level points at models this level does not have.
    if (!hit || s.picker_result.level != shown.picker_level_number) {
        s.material_error = "No surface picked. Click an object with the Moby picker.";
        return false;
    }

    const auto found = bindings.lookup.find({hit->model, hit->material});

    // The hit's model and material name a binding.
    if (found != bindings.lookup.end()) {
        const auto& identity = bindings.assets->sources[found->second].identity;

        // Retail chrome is not editable, so picking it selects nothing.
        if (!scene::is_retail_chrome(identity.metal, identity.material_name)) {
            select_surface(bindings, found->second);
            return true;
        }
    }

    s.material_error = "The picked surface has no editable material binding.";

    return false;
}

// Returns the full name of a surface: its model, material and slot.
std::string binding_label(const scene::MaterialSource& source) {
    auto name = source.model_name + " / " + source.identity.material_name;

    // A surface with a slot number shows it, so slots of one model can be told apart.
    if (source.identity.material_slot) {
        name += " [slot " + std::to_string(*source.identity.material_slot) + "]";
    }

    return name;
}

// Older exports still expose the visor's compiled defaults as sparse material edits.
void show_visor_defaults(materials::Properties& properties, const scene::MaterialSource& source) {
    const auto response = enhanced::material_response(source, properties);
    const auto& reflection = response.reflection;

    const auto colour = [](const std::array<float, 3>& rgb) {
        return std::array<double, 3>{rgb[0], rgb[1], rgb[2]};
    };
    properties.try_emplace("surface.roughness", double(reflection.roughness));
    properties.try_emplace("surface.reflectivity", double(reflection.reflectivity));
    properties.try_emplace("reflection.strength", double(reflection.strength));
    properties.try_emplace("reflection.opacity", double(reflection.opacity));
    properties.try_emplace("reflection.tint", colour(reflection.tint));
    properties.try_emplace("glass.transmission", double(response.glass.transmission));
    properties.try_emplace("glass.tint", colour(response.glass.tint));
    properties.try_emplace("glass.texture_colour", double(response.glass.texture_colour));
    properties.try_emplace("glass.texture_alpha", response.glass.texture_alpha);
}

// Lists the surfaces of the selected surface's model and changes the selection by click, Ctrl-click
// (toggle) and Shift-click (range from `selection`).
void material_slot_list(
    const enhanced::MaterialEditor& editor,
    const scene::MaterialBindings& bindings,
    std::size_t selection
) {
    const auto& sources = bindings.assets->sources;
    const auto model = sources[selection].model;
    // The lookup is sorted by model then slot, so the model's surfaces are one run.
    const auto first = bindings.lookup.lower_bound({model, std::numeric_limits<int>::min()});
    const auto end = bindings.lookup.upper_bound({model, std::numeric_limits<int>::max()});

    // Retail chrome is hidden from the list.
    const auto visible = [&](std::size_t index) {
        const auto& identity = sources[index].identity;
        return !scene::is_retail_chrome(identity.metal, identity.material_name);
    };
    const auto label = [&](std::size_t index) {
        const auto& identity = sources[index].identity;
        const auto slot = identity.material_slot.value_or(-1);
        // A surface with no slot number is the model's default surface.
        std::string text = slot < 0 ? "Default surface" : "Surface " + std::to_string(slot);

        // A named material is added to the label.
        if (!identity.material_name.empty()) {
            text += " / " + identity.material_name;
        }

        // Metal surfaces are marked, since few finishes fit them.
        if (identity.metal) {
            text += " (metal)";
        }

        return text;
    };
    menu_heading("Surfaces on this object");
    ImGui::TextWrapped("Select a surface. Ctrl-click to select more; Shift-click selects a range.");

    // One row per surface of the model.
    for (auto entry = first; entry != end; ++entry) {
        const auto index = entry->second;

        // Hidden surfaces get no row.
        if (!visible(index)) {
            continue;
        }

        auto& extras = s.material_extra_slots;
        const bool active = index == *s.material_selection;
        const bool selected = active || std::ranges::find(extras, index) != extras.end();

        ImGui::PushID(static_cast<int>(index));
        // With several selected, the active one is marked; the id after ### keeps the row's state.
        const auto row = label(index) + (active && !extras.empty() ? " (active)" : "") + "###slot";

        // A click changes the selection by the modifier keys held.
        if (ImGui::Selectable(row.c_str(), selected)) {
            const auto& io = ImGui::GetIO();

            // Shift selects the run between the active surface and this one.
            if (io.KeyShift) {
                extras.clear();
                const auto anchor = std::find_if(first, end, [&](const auto& slot) {
                    return slot.second == selection && visible(slot.second);
                });

                // The active surface is not in this list, so the click selects this one alone.
                if (anchor == end) {
                    select_surface(bindings, index);
                } else {
                    // The range is in slot order, whichever end was clicked.
                    const auto [low, high] = std::minmax(anchor, entry, [](auto a, auto b) {
                        return a->first < b->first;
                    });

                    // Every visible surface of the range but the active one is added.
                    for (auto slot = low; slot != std::next(high); ++slot) {
                        // The active surface is already selected and hidden ones are skipped.
                        if (slot->second != selection && visible(slot->second)) {
                            extras.push_back(slot->second);
                        }
                    }
                }
            } else if (!io.KeyCtrl) {
                // A plain click selects this surface alone.
                extras.clear();
                select_surface(bindings, index);
            } else if (!active) {
                // Nothing was removed, so the surface was not selected yet.
                // Ctrl-click on another surface adds it, or removes it when it was selected.
                if (std::erase(extras, index) == 0) {
                    extras.push_back(index);
                }
            } else if (!extras.empty()) {
                // Ctrl-click on the active surface drops it and makes the last added one active.
                const auto next = extras.back();

                extras.pop_back();
                select_surface(bindings, next);
            }
        }

        ImGui::TextWrapped("%s", surface_material_label(editor, bindings, index).c_str());
        ImGui::Spacing();
        ImGui::PopID();
    }
}

// Draws the selected surface's model and material, its source details, the preview and the model's
// surface list.
void object_information(
    const enhanced::MaterialEditor& editor,
    const scene::MaterialBindings& bindings,
    const Shown& shown
) {
    const auto& source = bindings.assets->sources[*s.material_selection];

    ImGui::TextWrapped("%s", source.model_name.c_str());
    ImGui::TextWrapped(
        "%s",
        // A surface with no material name is shown as unnamed.
        source.identity.material_name.empty() ? "Unnamed material"
                                              : source.identity.material_name.c_str()
    );

    // The source details are folded away until opened.
    if (ImGui::TreeNode("Source information")) {
        ImGui::TextWrapped(
            "Layer: %s / Surface: %d",
            source.identity.layer.c_str(),
            source.identity.material_slot.value_or(-1)
        );

        // Only a textured surface has a texture path to show.
        if (!source.identity.texture_path.empty()) {
            ImGui::TextWrapped("Texture: %s", source.identity.texture_path.c_str());
        }

        ImGui::TreePop();
    }

    ImGui::Spacing();
    material_preview(bindings, shown);
    ImGui::TextDisabled("Studio preview");
    material_slot_list(editor, bindings, *s.material_selection);
}

// Returns the properties the editor shows for the surface at `selection`: its own values, with the
// renderer's defaults for what it leaves unset.
materials::Properties slot_properties(
    const scene::MaterialBindings& bindings, std::size_t selection
) {
    const auto& binding = bindings.bindings[selection];
    const auto& source = bindings.assets->sources[selection];
    const bool water = source.identity.material_name == "@water";
    const bool sky = source.identity.layer == "sky";
    const bool visor = source.identity.material_name == enhanced::kShipVisorMaterial;
    // Water and the visor show their own values; other surfaces also show the values they inherit.
    auto properties = water || visor ? binding.values.properties : displayed_properties(binding);

    // Transmission applies only to the thin pane's blended pass.
    if (visor) {
        show_visor_defaults(properties, source);
    }

    // Older exports have no authored water fields, but still use the renderer defaults.
    if (water) {
        const auto defaults =
            enhanced::default_reflection_material(enhanced::ReflectionSurface::Water);
        properties.try_emplace("surface.roughness", static_cast<double>(defaults.roughness));
        properties.try_emplace("surface.reflectivity", static_cast<double>(defaults.reflectivity));
        properties.try_emplace("reflection.strength", static_cast<double>(defaults.strength));
    }

    // Regular colour surfaces have a shading family, standard unless set.
    if (!source.identity.metal && !water && !sky) {
        properties.try_emplace("shading", std::string("standard"));
    }

    // Foliage shows the foliage shading's defaults: roughness 0.65, reflectivity 0.04,
    // transmission 0.35, thickness 0.7 and normal bend 0.2.
    if (materials::text_value(properties, "shading") == "foliage") {
        properties.try_emplace("surface.roughness", .65);
        properties.try_emplace("surface.reflectivity", .04);
        properties.try_emplace("foliage.transmission", .35);
        properties.try_emplace("foliage.thickness", .7);
        properties.try_emplace("foliage.normal_bend", .2);
    }

    const auto response = enhanced::material_response(source, properties);

    // Opacity is a glass setting, so other surfaces do not show it.
    if (!visor && !response.glass_surface) {
        properties.erase("reflection.opacity");
    }

    // Other surfaces show the reflection the renderer uses for them.
    if (!water && !sky && !visor) {
        properties.try_emplace("surface.metallic", 0.0);
        properties.try_emplace("surface.roughness", double(response.reflection.roughness));
        properties.try_emplace("surface.reflectivity", double(response.reflection.reflectivity));
        properties.try_emplace("reflection.strength", double(response.reflection.strength));
    }

    return properties;
}

// Returns true when the surface at `index` uses the shared material `name`, bound to it or
// through a rule.
bool material_used_by(
    const scene::MaterialBindings& bindings, std::size_t index, const std::string& name
) {
    const auto& values = bindings.bindings[index].values;

    // A bound material decides; rules are not looked at.
    if (!values.material.empty()) {
        return values.material == name;
    }

    return std::ranges::any_of(values.rules, [&](const auto& id) {
        return bindings.catalog.rules.at(id).preset == name;
    });
}

// Returns how many surfaces of the level use the shared material `name`.
std::size_t material_users(const scene::MaterialBindings& bindings, const std::string& name) {
    std::size_t count = 0;

    // Each surface that uses it counts once.
    for (std::size_t index = 0; index < bindings.bindings.size(); ++index) {
        count += material_used_by(bindings, index, name);
    }

    return count;
}

// Every surface references a shared material, including imported defaults and legacy edits.
void binding_controls(
    const enhanced::MaterialEditor& editor, const scene::MaterialBindings& bindings
) {
    const auto selection = *s.material_selection;
    const auto& binding = bindings.bindings[selection];
    std::vector<std::size_t> slots{selection};

    slots.insert(slots.end(), s.material_extra_slots.begin(), s.material_extra_slots.end());
    const auto properties = slot_properties(bindings, selection);
    const auto& material = binding.values.material;

    const bool shared_material = std::ranges::all_of(slots, [&](std::size_t index) {
        return bindings.bindings[index].values.material == material;
    });
    const bool local_changes = std::ranges::any_of(slots, [&](std::size_t index) {
        return surface_has_local_changes(editor, bindings, index);
    });
    // A selection with different materials has no one name to show.
    const auto state = !shared_material ? "Mixed materials" : material;

    ImGui::TextWrapped("Material: %s", state.c_str());

    // With several surfaces selected, the buttons below act on all of them.
    if (slots.size() > 1) {
        ImGui::TextWrapped(
            "%zu surfaces selected. Assignment and reset apply to this selection.", slots.size()
        );
    }

    // Properties can be edited only on one shared material, so the user is told how to get one.
    if (!shared_material) {
        ImGui::TextWrapped(
            "These surfaces use different materials. Choose one material to link them."
        );
    } else {
        // One shared material: the count says how far an edit reaches.
        const auto users = material_users(bindings, material);

        ImGui::TextWrapped(
            "Shared by %zu %s. Editing its properties changes all of them.",
            users,
            users == 1 ? "surface" : "surfaces"
        );
    }

    ImGui::Spacing();
    ImGui::SetNextItemWidth(-1.f);

    // Picking a shared material binds every selected surface to it.
    if (ImGui::BeginCombo("##assigned_material", "Choose a shared material...")) {
        // Every shared material of the catalogue is offered.
        for (const auto& [name, definition] : bindings.catalog.presets) {
            // A pick assigns the material with no extra properties.
            if (ImGui::Selectable(name.c_str(), shared_material && material == name)) {
                frontend::assign_material(slots, name, {}, s.material_error);
            }
        }

        ImGui::EndCombo();
    }

    ImGui::BeginDisabled(!local_changes);

    // Restore removes the selected surfaces' local edits, greyed when there are none.
    if (ImGui::Button(
            slots.size() == 1 ? "Restore level material" : "Restore selected level materials"
        )) {
        frontend::clear_material_slots(slots, s.material_error);
    }

    ImGui::EndDisabled();

    // The tooltip says what the restore keeps.
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Remove saved and unsaved changes from the selected surfaces. "
            "Other surfaces and shared materials stay intact. Save to keep the reset."
        );
    }

    // A shared material can be copied so the selected surfaces stop sharing edits.
    if (shared_material && !material.empty() && ImGui::Button("Make independent copy")) {
        frontend::make_material_unique(slots, s.material_error);
    }

    // The create button opens the popup below.
    if (ImGui::Button("Create shared material...")) {
        ImGui::OpenPopup("Create shared material");
    }

    // The popup's name field and type live across frames: 128 characters and the terminating zero.
    static std::array<char, 129> new_name{};
    static std::string new_type = "lit";

    // The popup is drawn only while it is open.
    if (ImGui::BeginPopup("Create shared material")) {
        ImGui::TextWrapped(
            "Start with this surface's current properties, then reuse the material on other "
            "surfaces."
        );
        type_widget(new_type, "Material type");
        ImGui::SetNextItemWidth(dp(260));
        ImGui::InputTextWithHint(
            "##new_material", "e.g. novalis-stone", new_name.data(), new_name.size()
        );
        const bool exists = bindings.catalog.presets.contains(new_name.data());

        // A name already in the catalogue cannot be created again.
        if (exists) {
            ImGui::TextWrapped(
                "That name is already in use. Choose it from the material list instead."
            );
        }

        ImGui::BeginDisabled(new_name[0] == '\0' || exists);
        auto definition = properties;

        definition["type"] = new_type;

        // A new material starts from the surface's shown properties and its chosen type.
        if (ImGui::Button("Create and assign")
            && frontend::assign_material(
                slots,
                new_name.data(),
                materials::material_definition(std::move(definition)),
                s.material_error
            )) {
            new_name[0] = '\0';
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndDisabled();
        ImGui::EndPopup();
    }

    // The finish library is folded away until opened.
    if (ImGui::CollapsingHeader("Choose a finish")) {
        library_controls(bindings, slots);
    }

    // Without one shared material there are no properties to edit.
    if (!shared_material) {
        ImGui::TextWrapped(
            "Select surfaces using the same material, or assign one material to this selection."
        );
        return;
    }

    ImGui::Separator();
    preset_controls(material, bindings.catalog.presets.at(material), false);
}

// Lists every editable surface of the level with a search and a local-changes filter. With
// `reveal_pick`, scrolls to the selected surface.
void surface_list(const enhanced::MaterialEditor& editor, bool reveal_pick) {
    const auto& bindings = *editor.bindings;
    // The search text and filter stay across frames.
    static ImGuiTextFilter search;
    static bool changed_only = false;

    ImGui::SetNextItemWidth(-1.f);

    // The filter is rebuilt when the search text changes.
    if (ImGui::InputTextWithHint(
            "##surface_search", "Search surfaces...", search.InputBuf, sizeof(search.InputBuf)
        )) {
        search.Build();
    }

    ImGui::Checkbox("Local changes only", &changed_only);
    ImGui::Separator();
    std::size_t shown = 0;

    // One row per surface that passes the filters.
    for (std::size_t index = 0; index < bindings.bindings.size(); ++index) {
        const auto& source = bindings.assets->sources[index];

        // Retail chrome is not editable, so it is not listed.
        if (scene::is_retail_chrome(source.identity.metal, source.identity.material_name)) {
            continue;
        }

        const bool selected = s.material_selection == index;
        const auto full_label = binding_label(source);

        // The selected surface is always listed; others must pass both filters.
        if (!selected
            && ((!search.PassFilter(full_label.c_str()))
                || (changed_only && !surface_has_local_changes(editor, bindings, index)))) {
            continue;
        }

        ++shown;
        ImGui::PushID(static_cast<int>(index));
        std::string label = source.model_name;

        // A surface with a slot shows its number after the model name.
        if (source.identity.material_slot && *source.identity.material_slot >= 0) {
            label += " / Surface " + std::to_string(*source.identity.material_slot);
        }

        // A click selects this surface alone.
        if (ImGui::Selectable(label.c_str(), selected)) {
            s.material_extra_slots.clear();
            select_surface(bindings, index);
        }

        // The tooltip shows the full name.
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", full_label.c_str());
        }

        // A fresh pick scrolls its row to the middle of the list.
        if (selected && reveal_pick) {
            ImGui::SetScrollHereY(.5f);
        }

        ImGui::TextWrapped("%s", surface_material_label(editor, bindings, index).c_str());
        ImGui::Spacing();
        ImGui::PopID();
    }

    // An empty list says how to see more.
    if (shown == 0) {
        ImGui::TextWrapped(
            "No matching surfaces. Turn off Local changes only to browse the level."
        );
    }
}

// Lists the catalogue's shared materials with their user counts; a click selects one for editing.
void shared_preset_list(const scene::MaterialBindings& bindings) {
    ImGui::PushID("Shared materials");

    // The level's catalogue may have no shared materials.
    if (bindings.catalog.presets.empty()) {
        ImGui::TextDisabled("No shared materials loaded.");
    }

    // One row per shared material.
    for (const auto& [id, properties] : bindings.catalog.presets) {
        const auto label = id + " (" + std::to_string(material_users(bindings, id)) + " surfaces)";

        // Selecting a material clears the surface selection, so the properties pane edits it.
        if (ImGui::Selectable(label.c_str(), id == s.material_preset)) {
            s.material_preset = id;
            s.material_extra_slots.clear();
            s.material_selection.reset();
            s.material_error.clear();
        }
    }

    ImGui::PopID();
}

// Draws the Studio's bottom row: the picker switch, save, discard, details, diagnostics and a
// status line.
void studio_footer(const enhanced::MaterialEditor& editor) {
    const bool picking = picker_enabled();

    // The button turns the Moby picker on or off.
    if (ImGui::Button(picking ? "Stop picking" : "Open Moby picker")) {
        set_picker_enabled(!picking);
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(!editor.dirty);

    // Save writes the session's edits to the material file; greyed with nothing to save.
    if (ImGui::Button("Save changes")) {
        frontend::save_materials(s.material_error);
    }

    ImGui::SameLine();

    // Discard drops the session's unsaved edits.
    if (ImGui::Button("Discard unsaved changes")) {
        frontend::reset_materials();
        s.material_error.clear();
    }

    ImGui::EndDisabled();
    ImGui::SameLine();

    // Details opens the popup below.
    if (ImGui::Button("Details")) {
        ImGui::OpenPopup("Material save details");
    }

    // The details popup shows the material file, the selected surface's rules and the last error.
    if (ImGui::BeginPopup("Material save details")) {
        const auto path = editor.path.u8string();

        // Text wraps at 420 dp so the popup stays narrow.
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dp(420));
        // The path is UTF-8 in char8_t; ImGui takes the same bytes as char.
        ImGui::TextUnformatted(reinterpret_cast<const char*>(path.c_str()));

        // The rules are listed only for a selected surface.
        if (s.material_selection && editor.bindings) {
            const auto& binding = editor.bindings->bindings[*s.material_selection];

            // The rules are folded away until opened.
            if (ImGui::TreeNode("Material sources")) {
                // Each rule shows its name, or its id when it has none, and the file it came from.
                for (const auto& id : binding.values.rules) {
                    const auto& rule = editor.bindings->catalog.rules.at(id);

                    ImGui::TextWrapped(
                        "%s", rule.name.empty() ? rule.id.c_str() : rule.name.c_str()
                    );
                    ImGui::TextWrapped("%s", rule.source.c_str());
                }

                ImGui::TreePop();
            }
        }

        // The last error is shown in full here.
        if (!s.material_error.empty()) {
            ImGui::TextUnformatted(s.material_error.c_str());
        }

        ImGui::PopTextWrapPos();
        ImGui::EndPopup();
    }

    ImGui::SameLine();

    // Diagnostics opens the popup below.
    if (ImGui::Button("Diagnostics")) {
        ImGui::OpenPopup("Material diagnostics");
    }

    // The diagnostics popup holds the foliage view, 170 dp wide.
    if (ImGui::BeginPopup("Material diagnostics")) {
        ImGui::SetNextItemWidth(dp(170));
        foliage_diagnostics();
        ImGui::EndPopup();
    }

    // The status line shows one message: an error, then picking, a needed rebake, the save state.
    if (!s.material_error.empty()) {
        ImGui::TextUnformatted("Material action failed. See Details.");
    } else if (picking) {
        // The picker is on, so the line says how to use it.
        ImGui::TextDisabled("Click a surface in the level to inspect its material.");
    } else if (editor.transport_dirty) {
        // Edits changed what the level's probe lighting was baked from.
        ImGui::TextDisabled("Rebake this level to update probe lighting.");
    } else {
        // No error and nothing else to say: the save state.
        ImGui::TextDisabled("%s", editor.dirty ? "Unsaved changes" : "Changes saved");
    }
}
}  // namespace

void material_settings_window(const Shown& shown) {
    // The window is closed; nothing is drawn.
    if (!s.material_settings) {
        return;
    }

    const auto* viewport = ImGui::GetMainViewport();
    // The window starts 12 dp from the screen's edges at 1080 by 700 dp; it shrinks to 720 by 320.
    const float margin = dp(12);

    const ImVec2 available{
        std::max(1.f, viewport->WorkSize.x - 2 * margin),
        std::max(1.f, viewport->WorkSize.y - 2 * margin)
    };
    ImGui::SetNextWindowPos(
        {viewport->WorkPos.x + margin, viewport->WorkPos.y + margin}, ImGuiCond_FirstUseEver
    );
    ImGui::SetNextWindowSize(
        {std::min(dp(1080), available.x), std::min(dp(700), available.y)}, ImGuiCond_FirstUseEver
    );
    ImGui::SetNextWindowSizeConstraints(
        {std::min(dp(720), available.x), std::min(dp(320), available.y)}, available
    );
    // The Studio's padding and rounded panes, with the pane colour 35% toward the deep ink.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(18), dp(14)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(12));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui_colors::mix(ui().panel_hi, ui().ink_deep, 0.35f));
    const bool visible = ImGui::Begin("Material Studio###Material inspector", &s.material_settings);

    // A collapsed window draws nothing but must still end and pop its styles.
    if (!visible) {
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        return;
    }

    const auto editor = frontend::material_editor();

    // The render worker has not answered yet, so there is nothing to edit.
    if (!editor) {
        ImGui::TextDisabled("Waiting for the render worker.");
    } else if (!editor->error.empty()) {
        // The material file could not be read; its error is shown.
        ImGui::TextWrapped("%s", editor->error.c_str());
    } else if (editor->bindings && !editor->bindings->bindings.empty()) {
        // The level has editable surfaces: draw the three panes and the footer.
        const auto& bindings = *editor->bindings;

        // New assets mean a new level, so the old selection points at nothing.
        if (s.material_selection_assets.lock() != bindings.assets) {
            s.material_selection_assets = bindings.assets;
            s.material_extra_slots.clear();
            s.material_selection.reset();
            s.material_error.clear();
        }

        const bool reveal_pick =
            // A pick waiting from the picker is taken once, and shows its row in the surface list.
            std::exchange(s.material_pick_pending, false) && pick_binding(bindings, shown);

        // A shared material that is gone from the catalogue is no longer selected.
        if (!bindings.catalog.presets.contains(s.material_preset)) {
            s.material_preset.clear();
        }

        const float body_height = std::max(
            1.f,
            ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing()
                - ImGui::GetTextLineHeightWithSpacing() - ImGui::GetStyle().ItemSpacing.y
        );
        const float width = ImGui::GetContentRegionAvail().x - 2 * ImGui::GetStyle().ItemSpacing.x;
        // The browser takes 28% of the width and the object pane 27%; properties get the rest.
        const float list_width = width * .28f;
        const float object_width = width * .27f;

        constexpr auto pane_flags =
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

        // The browser pane, with tabs for shared materials and surfaces.
        if (ImGui::BeginChild(
                "Browser", ImVec2(list_width, body_height), ImGuiChildFlags_Borders, pane_flags
            )) {
            menu_heading("Browse");

            // The tab bar is drawn only when the pane is visible.
            if (ImGui::BeginTabBar("Material browser")) {
                // The Materials tab lists the shared materials.
                if (ImGui::BeginTabItem("Materials")) {
                    // The list scrolls on its own.
                    if (ImGui::BeginChild("Material list")) {
                        shared_preset_list(bindings);
                    }

                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }

                // A fresh pick opens the Surfaces tab so its row is seen.
                if (ImGui::BeginTabItem(
                        "Surfaces", nullptr, reveal_pick ? ImGuiTabItemFlags_SetSelected : 0
                    )) {
                    // The list scrolls on its own.
                    if (ImGui::BeginChild("Surface list")) {
                        surface_list(*editor, reveal_pick);
                    }

                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }

                ImGui::EndTabBar();
            }
        }

        ImGui::EndChild();
        ImGui::SameLine();

        // The object pane: the selected surface, or the users of the selected shared material.
        if (ImGui::BeginChild(
                "Object", ImVec2(object_width, body_height), ImGuiChildFlags_Borders, pane_flags
            )) {
            menu_heading(s.material_selection ? "Selected object" : "Material users");

            // The contents scroll on their own.
            if (ImGui::BeginChild("Object contents")) {
                // A selected surface shows its object.
                if (s.material_selection) {
                    object_information(*editor, bindings, shown);
                } else if (!s.material_preset.empty()) {
                    // A selected shared material lists the surfaces that use it.
                    ImGui::TextWrapped("Material: %s", s.material_preset.c_str());
                    ImGui::Text(
                        "Used by %zu surfaces", material_users(bindings, s.material_preset)
                    );

                    // One row per surface that uses the material.
                    for (std::size_t index = 0; index < bindings.bindings.size(); ++index) {
                        // Surfaces that use other materials get no row.
                        if (!material_used_by(bindings, index, s.material_preset)) {
                            continue;
                        }

                        const auto& source = bindings.assets->sources[index];

                        const auto label =
                            source.model_name + " / Surface "
                            + std::to_string(source.identity.material_slot.value_or(-1));
                        ImGui::PushID(static_cast<int>(index));
                        const bool selected = ImGui::Selectable(label.c_str());

                        // The tooltip shows the full name.
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s", binding_label(source).c_str());
                        }

                        ImGui::PopID();

                        // A click selects that surface; the loop stops since the pane now shows it.
                        if (selected) {
                            select_surface(bindings, index);
                            break;
                        }
                    }
                } else {
                    // Nothing selected: say how to start.
                    ImGui::TextWrapped(
                        "Pick a surface in the level, browse Surfaces, or choose a shared material."
                    );
                }
            }

            ImGui::EndChild();
        }

        ImGui::EndChild();
        ImGui::SameLine();

        // The properties pane: the shared material's or the selected surface's controls.
        if (ImGui::BeginChild(
                "Properties", ImVec2(0, body_height), ImGuiChildFlags_Borders, pane_flags
            )) {
            menu_heading(s.material_selection ? "Surface material" : "Shared material");

            // The contents scroll on their own.
            if (ImGui::BeginChild("Property contents")) {
                // A selected shared material shows its controls.
                if (const auto preset = bindings.catalog.presets.find(s.material_preset);
                    preset != bindings.catalog.presets.end()) {
                    ImGui::PushID(preset->first.c_str());
                    preset_controls(preset->first, preset->second);
                    ImGui::PopID();
                }

                // A selected surface shows its binding and its material's controls.
                if (s.material_selection) {
                    binding_controls(*editor, bindings);
                } else if (s.material_preset.empty()) {
                    // Nothing selected: say how to start.
                    ImGui::TextDisabled(
                        "Select a shared material or pick a surface to assign one."
                    );
                }
            }

            ImGui::EndChild();
        }

        ImGui::EndChild();
        ImGui::Separator();
        studio_footer(*editor);
    } else {
        // The level has no editable surfaces.
        ImGui::TextDisabled("No editable materials are loaded for this level.");
    }

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    // Closing the window frees the preview's texture and level data.
    if (!s.material_settings) {
        release_material_preview();
    }
}
}  // namespace openrac::frontend::debug_overlay
