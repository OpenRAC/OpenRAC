// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What model each moby of a tick is drawn with, and where (moby_reader.h): its class's, a mod's
// mesh, or the item a mod shows in its place.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <utility>

#include "game/common/frontend/moby_reader.h"
#include "polaris/features/scene/gold_case_preview.h"
#include "polaris/features/scene/pickup_preview.h"
#include "polaris/features/scene/preview_transform.h"
#include "polaris/features/scene/vendor_preview.h"
#include "polaris/features/scene/visual_frame.h"

namespace openrac::frontend {

namespace {

namespace cases = scene::gold_case_preview;
namespace pickup = scene::pickup_preview;
namespace preview = scene::vendor_preview;

// The inverse of a view matrix (a rotation and a translation, column-major).
renderer::Mat4 rigid_inverse(const renderer::Mat4& m) {
    renderer::Mat4 r{};

    // The rotation's transpose.
    for (int i = 0; i < 3; ++i) {
        // Row and column swap.
        for (int j = 0; j < 3; ++j) {
            r[4 * j + i] = m[4 * i + j];
        }
    }

    // The translation, turned back by the transpose.
    for (int i = 0; i < 3; ++i) {
        r[12 + i] = -(r[i] * m[12] + r[4 + i] * m[13] + r[8 + i] * m[14]);
    }

    r[15] = 1.0f;

    return r;
}

// Scales the three axes of `matrix`, not its place.
void scale_axes(renderer::Mat4& matrix, float scale) {
    // Each axis column.
    for (int col = 0; col < 3; ++col) {
        // Each component of the column.
        for (int row = 0; row < 3; ++row) {
            matrix[col * 4 + row] *= scale;
        }
    }
}

}  // namespace

const openrac_visual_frame* definition_frame(const mods::VisualDefinition* definition, int path) {
    return definition != nullptr && definition->style.frames[path].scale > 0
               ? &definition->style.frames[path]
               : nullptr;
}

renderer::Vec3 model_centre(const scene::Model& model) {
    return {
        (model.min[0] + model.max[0]) * 0.5f,
        (model.min[1] + model.max[1]) * 0.5f,
        (model.min[2] + model.max[2]) * 0.5f
    };
}

std::uint32_t MobyReader::game_pointer(std::uint32_t address) const {
    std::uint32_t value = 0;

    // A read past the game's memory gives 0.
    if (address + 4 <= m_ram.size()) {
        std::memcpy(&value, m_ram.data() + address, 4);
    }

    return value & 0x1FFFFFFu;
}

float MobyReader::game_number(std::uint32_t address) const {
    float value = 0;

    // A read past the game's memory gives 0.
    if (address + 4 <= m_ram.size()) {
        std::memcpy(&value, m_ram.data() + address, 4);
    }

    return std::isfinite(value) ? value : 0.0f;
}

renderer::Mat4 MobyReader::case_anchor(const host::LiveMoby& moby) const {
    auto anchor = moby.matrix;
    float nearest = 1.0f;

    // The nearest case box (class 304) within one unit, by its squared distance across.
    for (const auto& box : m_state.mobys) {
        const float dx = box.matrix[12] - moby.matrix[12];
        const float dy = box.matrix[13] - moby.matrix[13];
        const float distance = dx * dx + dy * dy;

        // Another moby, or a box further than the nearest so far, is skipped.
        if (box.class_id != 304 || distance >= nearest) {
            continue;
        }

        nearest = distance;
        const float yaw = std::atan2(box.matrix[1], box.matrix[0]);

        anchor = renderer::identity();
        anchor[0] = anchor[5] = std::cos(yaw);
        anchor[1] = std::sin(yaw);
        anchor[4] = -anchor[1];
        anchor[12] = box.matrix[12];
        anchor[13] = box.matrix[13];
        anchor[14] = box.matrix[14] + 1.8f;
    }

    return anchor;
}

void MobyReader::find_gold_cases() {
    cases::cases.clear();

    // Only rac1 has gold weapon cases.
    if (g->render.level.game != "rac1") {
        return;
    }

    // Each live moby that is a case's source.
    for (const auto& moby : m_state.mobys) {
        // A moby that is not a case's item is skipped.
        if (!cases::source(moby.class_id)) {
            continue;
        }

        const auto visual =
            std::find_if(m_replacements.begin(), m_replacements.end(), [&](const auto& v) {
                return v.moby == moby.address && v.height > 0 && v.oclass > 0;
            });

        // A case with no replacement item shown is skipped.
        if (visual == m_replacements.end()) {
            continue;
        }

        const renderer::Mat4 anchor = case_anchor(moby);

        cases::cases.push_back(
            {moby.address,
             moby.class_id,
             visual->oclass,
             {anchor[12], anchor[13], anchor[14]},
             anchor}
        );
    }
}

// A mesh a mod draws this moby with instead (interface 1.33): for the moby it was set on
// (its address and its class), in the scene when the mod's model was read into it; until
// then the moby keeps its class's model. It does not need its class to be in the level's.
bool MobyReader::choose_mod_model(DrawnMoby& d) const {
    // The moby's own override first, then its class's in the moby's scope: a moby the game draws
    // with a camera of its own (a menu's, the vendor's: own_camera) is of the menu scope, the
    // others of the world's.
    const mods::MobyModelDraw* wanted = nullptr;

    // The moby's own mesh, set on its address and class.
    if (const auto draw = m_model_overrides.find(d.moby.address);
        draw != m_model_overrides.end() && draw->second->oclass == d.moby.class_id) {
        wanted = draw->second;
    } else if (const auto class_draw = m_class_overrides.find(
                   {d.moby.class_id, d.own_camera ? OPENRAC_MODEL_MENU : OPENRAC_MODEL_WORLD}
               );
               class_draw != m_class_overrides.end()) {
        // Else its class's mesh in its scope.
        wanted = class_draw->second;
    }

    // A mod's mesh, if any, draws in place of the class's model.
    if (wanted != nullptr) {
        // A hidden mesh hides the moby.
        if (wanted->hidden) {
            return false;
        }

        const auto mesh =
            std::find_if(g->prop_models.begin(), g->prop_models.end(), [&](const auto& held) {
                return held.first == wanted->mesh;
            });

        // A mesh not read into the scene yet leaves the class's model.
        if (mesh != g->prop_models.end()) {
            d.mod_model = wanted;
            d.mod_model_index = mesh->second;
        }
    }

    return true;
}

void MobyReader::choose_replacement(DrawnMoby& d) const {
    const auto replacement =
        std::find_if(m_replacements.rbegin(), m_replacements.rend(), [&](const auto& v) {
            return v.moby == d.moby.address && g->render.level.moby_classes.contains(v.oclass);
        });

    // No mod shows an item here.
    if (replacement == m_replacements.rend()) {
        return;
    }

    d.replacement = &*replacement;
    d.definition = mods::visual_definition(replacement->oclass);

    // A definition names its source class; rac1's vendor shows some items by another class.
    if (d.definition) {
        d.replacement_class = d.preview_class = d.definition->style.source_class;
    } else {
        d.preview_class = replacement->oclass;
        d.replacement_class = g->render.level.game == "rac1"
                                  ? preview::model_class(replacement->oclass)
                                  : replacement->oclass;
    }

    d.replaced = scene::preview_replaces_class(
                     replacement->oclass,
                     d.moby.model_class,
                     d.moby.class_id,
                     m_into_texture.contains(d.moby.address)
                 )
                 || (cases::source(d.moby.class_id) && replacement->height > 0);
}

bool MobyReader::choose_model(DrawnMoby& d) const {
    const auto& classes = g->render.level.moby_classes;
    auto cls = classes.find(d.replaced ? d.replacement->oclass : d.moby.model_class);

    // A model class the level lacks falls back to the moby's own class.
    if (cls == classes.end() && !d.moby.model_only) {
        cls = classes.find(d.moby.class_id);
    }

    // Nothing to draw but a mod's mesh, if there is one (place()).
    if (cls == classes.end()) {
        d.instance.matrix = d.moby.matrix;
        return d.mod_model != nullptr;
    }

    d.cls = &*cls;
    d.instance = {cls->second.first, d.moby.matrix, {1, 1, 1, 1}};

    // A moby drawn as its own class takes the texture scroll the game gave that class's data.
    if (std::int16_t st[2]{}; openrac_game_moby_uv_scroll != nullptr && !d.replaced
                              && d.mod_model == nullptr && d.cls->first == d.moby.class_id
                              && openrac_game_moby_uv_scroll(d.moby.address, st) != 0) {
        d.instance
            .uv_scroll = {static_cast<float>(st[0]) / 4096.0f, static_cast<float>(st[1]) / 4096.0f};
    }

    // A moby drawn in another palette of its class (Up Your Arsenal's +0x7E: the multiplayer
    // troopers in their team's colour): the level's copy of the model wearing it, when it has one.
    if (d.moby.palette > 0 && !d.replaced) {
        const auto copy = g->render.level.palette_models.find({d.instance.model, d.moby.palette});

        // The level built that palette's copy: draw it instead of the class's own colours.
        if (copy != g->render.level.palette_models.end()) {
            d.instance.model = copy->second;
        }
    }

    return true;
}

void MobyReader::choose_pose(DrawnMoby& d) const {
    d.native_gold =
        d.replaced && d.replacement->height == 0
        && scene::vendor_preview::normal_weapon_class(d.replacement_class) != d.replacement_class
        && scene::vendor_preview::normal_weapon_class(d.replacement_class) == d.moby.class_id;
    // A styled copy of a world moby's own mesh retains the game's native pose and size.
    const bool native_variant = d.definition && d.replacement_class == d.moby.model_class
                                && d.replacement->height == 0 && !d.moby.model_only && !d.own_camera
                                && !m_into_texture.contains(d.moby.address)
                                && !m_on_screen.contains(d.moby.address);
    d.custom_pose = d.replaced && !d.native_gold && !native_variant;
    d.replacement_pose = d.custom_pose || d.native_gold;

    d.native_bolt_pickup = g->render.profile->gold_bolt_reads() && d.replaced && !d.definition
                           && d.replacement->height > 0 && d.replacement_class == 0x46E
                           && scene::pickup_preview::equipment_source(d.moby.class_id)
                           && !d.own_camera;
}

void MobyReader::place(DrawnMoby& d) const {
    // A Gold Bolt pickup turns as the game's do; another item the port poses is fitted.
    if (d.native_bolt_pickup) {
        place_gold_bolt(d);
    } else if (d.custom_pose) {
        place_replacement(d);
    }

    place_pickup(d);
    place_in_case(d);

    // A mod's mesh replaces the model, at the moby's place times the mesh's own matrix (interface
    // 1.33, moby_model_slot).
    if (d.mod_model != nullptr) {
        d.instance.model = d.mod_model_index;
        d.instance.matrix = renderer::multiply(d.moby.matrix, d.mod_model->matrix);
    }

    d.instance.lighting_only = d.light_only;
    d.instance.gameplay_essential = g->render.profile->gameplay_essential(d.moby.class_id);
    d.instance.occlusion = d.moby.occlusion;

    // Extra stand-ins and mobys drawn into textures are never culled by the PVS.
    if (d.extra || m_into_texture.contains(d.moby.address)) {
        d.instance.occlusion = scene::Pvs::kAlways;
    }

    // Authored bounds do not cover debug stand-ins or replacement meshes (a mod's mesh, here,
    // has its own).
    if (d.mod_model == nullptr && !d.custom_pose && !d.cls->second.second
        && g->render.level.overridden_models == 0) {
        d.instance.world_sphere = d.moby.world_sphere;
    }
}

float MobyReader::gold_bolt_scale(const host::GoldBoltReads& reads) const {
    static float class_scale = 0;

    // The class scale of a live Gold Bolt (class 1134), kept across ticks.
    for (const auto& bolt : m_state.mobys) {
        // Only a Gold Bolt's class header has the scale.
        if (bolt.class_id == 1134) {
            const auto bolt_class = game_pointer(bolt.address + 0x24);

            // A bolt with a class header gives its scale at +0x24.
            if (bolt_class) {
                class_scale = game_number(bolt_class + 0x24);
            }

            // The first bolt with a scale is enough.
            if (class_scale > 0) {
                break;
            }
        }
    }

    // No live bolt gave a scale: the level's moby table is searched.
    if (class_scale <= 0) {
        // Collected level mobys retain their class header until reused.
        const auto first = game_pointer(reads.moby_table);
        const auto end = game_pointer(reads.moby_table_end);

        // A table of whole 0x100-byte records inside the game's memory.
        if (first && end > first && end <= m_ram.size() && (end - first) % 0x100 == 0) {
            // Each moby record, its class id at +0xA6.
            for (auto at = first; at < end; at += 0x100) {
                std::int16_t id = 0;

                std::memcpy(&id, m_ram.data() + at + 0xA6, 2);

                // A Gold Bolt with a class header gives the scale.
                if (id == 1134 && game_pointer(at + 0x24)) {
                    class_scale = game_number(game_pointer(at + 0x24) + 0x24);
                    break;
                }
            }
        }
    }

    return class_scale;
}

renderer::Vec3 MobyReader::gold_bolt_home(const DrawnMoby& d) const {
    const renderer::Vec3 home{d.moby.matrix[12], d.moby.matrix[13], d.moby.matrix[14] - 1};

    // The bolt's place is the level's placed moby of its class under it.
    if (const auto source = g->render.level.moby_classes.find(d.moby.class_id);
        source != g->render.level.moby_classes.end()) {
        // Each moby the level placed.
        for (const auto& placed :
             g->render.level.instances[static_cast<int>(scene::Layer::Mobys)]) {
            // A placed moby of the class within 0.1 units across is the bolt's home.
            if (placed.model == source->second.first
                && std::hypot(placed.matrix[12] - home[0], placed.matrix[13] - home[1]) < .1f) {
                return {placed.matrix[12], placed.matrix[13], placed.matrix[14]};
            }
        }
    }

    return home;
}

// Poses the bolt as the game's GoldBoltUpdate does (assumed), from the same class scale and
// animation constants, rather than fitting it into a weapon's bounds.
void MobyReader::place_gold_bolt(DrawnMoby& d) const {
    const std::optional<host::GoldBoltReads> reads = g->render.profile->gold_bolt_reads();
    const auto constants = openrac_relocate_level_data(reads->constants_level, reads->constants);

    // Advance with native simulation time, independently of a weapon's
    // spin rate and the window refresh rate.
    struct Clock {
        // The tick the clock last moved on; none yet.
        std::uint64_t tick = ~0ull;
        // The simulation seconds the bolt has turned for.
        float seconds = 0;
    };

    static std::map<std::pair<int, std::uint32_t>, Clock> clocks;
    auto& clock = clocks[{g->loaded, d.moby.address}];

    // The clock moves once a tick, only while the world runs outside a menu.
    if (clock.tick != g->index && m_pass.world_ran && !m_pass.under_menu) {
        clock.seconds += game_number(reads->frame_seconds);
    }

    clock.tick = g->index;
    d.instance.matrix = scene::pickup_preview::native_gold(
        gold_bolt_home(d),
        clock.seconds,
        gold_bolt_scale(*reads) * game_number(constants),
        game_number(constants + 4),
        game_number(constants + 8),
        {game_number(constants + 0x10),
         game_number(constants + 0x14),
         game_number(constants + 0x18),
         game_number(constants + 0x1C)}
    );
    d.instance.world_sphere = {};
}

void MobyReader::face_camera(DrawnMoby& d, bool panel) const {
    const host::GameState* camera = &m_state;

    // A moby drawn into a texture faces that texture's camera.
    if (const auto own = m_into_texture.find(d.moby.address); own != m_into_texture.end()) {
        camera = own->second;
    } else if (const auto shown = m_on_screen.find(d.moby.address); shown != m_on_screen.end()) {
        // Else a moby drawn on the screen faces its own camera.
        camera = shown->second;
    }

    d.instance.matrix = scene::facing_preview(
        d.moby.matrix,
        camera->camera_position,
        camera->forward,
        panel ? camera->up : renderer::Vec3{0, 0, 1}
    );
}

void MobyReader::place_replacement(DrawnMoby& d) const {
    const bool infobot = d.replacement_class == 0x2EE;
    const bool panel = m_into_texture.contains(d.moby.address);
    const bool vendor = !infobot && d.replacement_class != 0x46E && d.replacement->height == 0;
    const auto original = g->render.level.moby_classes.find(d.moby.model_class);
    const scene::Model* replaced = original != g->render.level.moby_classes.end()
                                       ? &g->render.level.models[original->second.first]
                                       : nullptr;
    const auto& target = g->render.level.models[d.instance.model];
    const auto& low = infobot && target.preview_bounds ? target.preview_min : target.min;
    const auto& high = infobot && target.preview_bounds ? target.preview_max : target.max;

    // An Infobot faces the camera it is drawn with.
    if (infobot && !cases::source(d.moby.class_id)) {
        face_camera(d, panel);
    }

    const renderer::Vec3 size{high[0] - low[0], high[1] - low[1], high[2] - low[2]};
    const bool framed = (infobot && panel) || vendor;

    // A height asked, else the item is fitted to the model it replaces.
    if (d.replacement->height != 0) {
        fit_height(d, size[2], d.replacement->height);
    } else if (replaced != nullptr && framed) {
        // The native gun's pivot and bind bounds do not frame a tall, animated bot. Fit its entire
        // idle cycle within a square, leaving room for the labels.
        const float side = std::max(
            {replaced->max[0] - replaced->min[0],
             replaced->max[1] - replaced->min[1],
             replaced->max[2] - replaced->min[2]}
        );

        fit_height(
            d,
            vendor ? std::max({size[0], size[1], size[2]}) : std::max(size[1], size[2]),
            0.72f * side
        );
    } else if (replaced != nullptr) {
        fit_height(d, size[2], replaced->max[2] - replaced->min[2]);
    }

    // A vendor's item is placed at the centre of the model it replaces.
    if (vendor && replaced != nullptr) {
        const auto center = renderer::transform_point(d.moby.matrix, model_centre(*replaced));

        // The centre is the item's place.
        for (int axis = 0; axis < 3; ++axis) {
            d.instance.matrix[12 + axis] = center[axis];
        }
    }

    // An Infobot panel's item and a vendor's item are centred on their bounds.
    for (int axis = 0; framed && axis < 3; ++axis) {
        // The bounds' centre along each of the model's axes.
        for (int local = 0; local < 3; ++local) {
            d.instance.matrix[12 + axis] -=
                d.instance.matrix[local * 4 + axis] * (low[local] + high[local]) * 0.5f;
        }
    }
}

void MobyReader::fit_height(DrawnMoby& d, float size, float wanted) {
    // A model of no measurable size keeps its scale.
    if (size <= 0.0001f || wanted <= 0) {
        return;
    }

    const auto& up = d.instance.matrix;
    // A height asked is against the moby's own scale.
    const float basis = d.replacement->height > 0
                            ? std::sqrt(up[8] * up[8] + up[9] * up[9] + up[10] * up[10])
                            : 1.0f;

    scale_axes(d.instance.matrix, wanted / (size * std::max(basis, 0.0001f)));
}

void MobyReader::place_pickup(DrawnMoby& d) const {
    // Only a rac1 pickup that shows another item, but for the Gold Bolt, which poses itself.
    if (g->render.level.game != "rac1" || !d.replaced || d.native_bolt_pickup
        || !pickup::should_adjust(
            d.moby.class_id,
            d.definition ? d.replacement->oclass : d.replacement_class,
            d.replacement->height,
            d.own_camera
        )) {
        return;
    }

    const auto& shape = g->render.level.models[d.instance.model];

    const renderer::Vec3 center = model_centre(shape);
    const float angle = spin_angle(d);

    // Every item but the Infobot (class 0x2EE, 750) stands upright and turns around Z.
    if (d.replacement_class != 0x2EE) {
        // Gold Bolts tumble around randomized X/Y axes. Equipment instead
        // stands upright and turns around Z, with its own saved orientation.
        const float scale = std::sqrt(
            d.instance.matrix[0] * d.instance.matrix[0]
            + d.instance.matrix[1] * d.instance.matrix[1]
            + d.instance.matrix[2] * d.instance.matrix[2]
        );
        const renderer::Vec3 position{
            d.instance.matrix[12], d.instance.matrix[13], d.instance.matrix[14]
        };
        d.instance.matrix = renderer::identity();
        d.instance.matrix[0] = d.instance.matrix[5] = std::cos(angle) * scale;
        d.instance.matrix[1] = std::sin(angle) * scale;
        d.instance.matrix[4] = -std::sin(angle) * scale;
        d.instance.matrix[10] = scale;

        // The item keeps its place.
        for (int axis = 0; axis < 3; ++axis) {
            d.instance.matrix[12 + axis] = position[axis];
        }
    }

    const auto* frame = definition_frame(
        d.definition.get(),
        d.moby.class_id == 750 ? OPENRAC_VISUAL_ANIMATED_PICKUP : OPENRAC_VISUAL_WORLD
    );
    const auto adjustment = frame != nullptr
                                ? scene::visual_frame(*frame)
                                : pickup::get(d.replacement_class, d.moby.class_id == 750);
    d.instance.matrix = pickup::apply(d.instance.matrix, center, angle, adjustment);
    d.instance.world_sphere = {};
}

void MobyReader::place_in_case(DrawnMoby& d) const {
    // Only a rac1 gold weapon's case that shows another item.
    if (g->render.level.game != "rac1" || !d.replaced || !cases::source(d.moby.class_id)
        || d.replacement->height <= 0 || d.own_camera) {
        return;
    }

    const auto& shape = g->render.level.models[d.instance.model];

    const renderer::Vec3 center = model_centre(shape);
    const auto* frame = definition_frame(d.definition.get(), OPENRAC_VISUAL_DISPLAY_CASE);

    auto entry = frame != nullptr ? scene::visual_frame(*frame) : cases::get(d.replacement_class);

    // Every item uses the case's axes and center, independently of the
    // gold weapon originally displayed in this slot.
    const auto slot = std::find_if(cases::cases.begin(), cases::cases.end(), [&](const auto& c) {
        return c.address == d.moby.address;
    });

    // A case the table knows gives its axes and centre.
    if (slot != cases::cases.end()) {
        d.instance.matrix = slot->anchor;
        const float yaw = std::atan2(d.instance.matrix[1], d.instance.matrix[0]);
        const float x = entry.model.x;
        const float y = entry.model.y;

        entry.model.x = x * std::cos(yaw) - y * std::sin(yaw);
        entry.model.y = x * std::sin(yaw) + y * std::cos(yaw);
        const float scale = 1.5f
                            / std::max(
                                {shape.max[0] - shape.min[0],
                                 shape.max[1] - shape.min[1],
                                 shape.max[2] - shape.min[2],
                                 .001f}
                            );

        scale_axes(d.instance.matrix, scale);
    }

    // A spinning item turns half a degree a tick, its roll kept under 10800 degrees.
    if (entry.model.spin) {
        entry.model.roll += float(g->index % 21'600) * 0.5f;
    }

    d.instance.matrix = pickup::apply(d.instance.matrix, center, 0, entry);
    d.instance.world_sphere = {};
}

// A moby drawn as another model: its class's logic, the skin's look, at the skin's scale. Its pose
// is the skin's own animation (pose_replacement).
void MobyReader::choose_skin(DrawnMoby& d) const {
    // A moby skin needs the moby's 0x100-byte record in memory.
    if (!g->moby_skins.empty() && d.moby.address + 0x100 <= m_ram.size()) {
        const int id = g->render.profile->moby_spawn_id(m_ram.data() + d.moby.address);

        d.skin = scene::moby_skin(g->moby_skins, id, d.moby.class_id);

        // A moby the skins list gets the skin's look.
        if (d.skin != nullptr) {
            d.instance.model = d.skin->model;
            d.instance.world_sphere = {};

            // The scale goes on the 12 axis entries, not the translation.
            for (int i = 0; i < 12; ++i) {
                d.instance.matrix[static_cast<std::size_t>(i)] *= d.skin->scale;
            }
        }
    }
}

void MobyReader::turn_vendor_preview(DrawnMoby& d) const {
    // Only a rac1 vendor preview in the world's picture, though drawn with its own camera.
    if (!vendor_preview(d) || m_into_texture.contains(d.moby.address)
        || m_on_screen.contains(d.moby.address)) {
        return;
    }

    const auto* frame = definition_frame(d.definition.get(), OPENRAC_VISUAL_PREVIEW);

    const auto a = frame != nullptr ? scene::visual_frame(*frame).model
                                    : preview::get(preview::key(d.preview_class, true));
    const auto& shape = g->render.level.models[d.instance.model];

    const renderer::Vec3 pivot = model_centre(shape);
    const float turned = spin_angle(d);

    d.instance.matrix = preview::can_hologram_basis(d.instance.matrix, d.replacement_class);
    d.instance.matrix =
        preview::orient(preview::freeze_spin(d.instance.matrix, turned, a.spin), a, pivot, true);

    // A preview with a pivot turns around it, seen from the camera the moby is drawn with.
    if (a.pivot_enabled) {
        const auto own = std::ranges::find(g->moby_cameras, d.moby.address, [](const auto& c) {
            return c.first;
        });
        const auto view = own != g->moby_cameras.end() ? own->second.view() : m_state.view();

        d.instance.matrix = preview::spin_pivot(
            d.instance.matrix, a.spin ? turned : 0, a, {view[0], view[4], view[8]}
        );
    }
}

void MobyReader::shift_vendor_preview(DrawnMoby& d) const {
    // The offset is in pixels at the preview's depth.
    if (!vendor_preview(d)) {
        return;
    }

    const auto* frame = definition_frame(d.definition.get(), OPENRAC_VISUAL_PREVIEW);

    const auto a = frame != nullptr ? scene::visual_frame(*frame).model
                                    : preview::get(preview::key(d.preview_class, true));

    const auto eye = renderer::transform_point(
        m_state.view(), {d.instance.matrix[12], d.instance.matrix[13], d.instance.matrix[14]}
    );
    const float pixel = std::abs(eye[2]) / std::max(m_state.focal_x, 1.0f);

    // The offset along the camera's left and up axes.
    for (int axis = 0; axis < 3; ++axis) {
        d.instance.matrix[12 + axis] +=
            pixel * (-a.x * m_state.left[axis] - a.y * m_state.up[axis]);
    }

    d.instance.world_sphere = {};
}

// Drawn by the game with a camera of its own: placed so the world's camera sees it where
// that camera did (M' = V_world^-1 V_own M), as ReRAC draws the menu's frame objects.
void MobyReader::place_by_own_camera(DrawnMoby& d) const {
    for (const auto& [address, camera] : g->moby_cameras) {
        // A moby drawn into a texture keeps its own camera's space.
        if (m_into_texture.contains(d.moby.address)) {
            break;
        }

        // A moby drawn with its own camera at full light is one of the 2D layer's.
        if (address == d.moby.address && d.instance.moby_light[3] == 1.0f) {
            // One of the 2D layer's: in a picture wider than the game's it is cut at the game's
            // picture's sides (mesh.vert), where those parked beside the screen stay unseen.
            d.instance.moby_light[3] = 2.0f;
        }

        // A moby of another camera's space is never culled with the world's.
        if (address == d.moby.address) {
            d.instance.world_sphere = {};  // this object belongs to another camera's space
            d.instance.occlusion = scene::Pvs::kAlways;
        }

        // Drawn on the screen with its own camera: not placed in the world's.
        if (address == d.moby.address && m_on_screen.contains(d.moby.address)) {
            break;
        }

        // A moby whose camera differs from the world's is moved into the world's view.
        if (address == d.moby.address
            && (camera.camera_position != m_state.camera_position
                || camera.forward != m_state.forward)) {
            d.instance.matrix = renderer::multiply(
                rigid_inverse(m_state.view()), renderer::multiply(camera.view(), d.instance.matrix)
            );
            break;
        }
    }
}

bool MobyReader::vendor_preview(const DrawnMoby& d) {
    return g->render.level.game == "rac1" && d.own_camera && d.replacement != nullptr
           && d.replacement->height == 0;
}

float MobyReader::spin_angle(const DrawnMoby& d) const {
    float angle = 0;

    // The moby's spin angle at +0x48, when the record is in memory (assumed).
    if (d.moby.address + 0x4C <= m_ram.size()) {
        std::memcpy(&angle, m_ram.data() + d.moby.address + 0x48, sizeof angle);
    }

    return angle;
}

}  // namespace openrac::frontend
