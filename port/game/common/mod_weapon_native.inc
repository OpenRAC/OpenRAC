// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native-backed custom weapons for the validated RAC1 PAL item layout.
// RAC1's native-backed mod weapons (openrac_mod.h, rac1_weapon_register): each takes over a spare
// item id, copies a stock weapon's records into it, and fires through the mod's callback; their
// models in the hand, the vendor and the pause menu.

// RAC1's weapon tables, PAL v2.00, which rac1_select_weapon_addresses() switches to NTSC-U 1.00:
// the ammo counts, owned flags, hero's hand, prices in level and boot data, and the vendor's item
// info (assumed).
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): RAC1's addresses, switched to the NTSC-U set once at load; the free functions carry no state pointer (11.4)
openrac_gaddr g_rac1_ammo_counts = 0x13D530;
openrac_gaddr g_rac1_item_acquired = 0x13D5F0;
openrac_gaddr g_rac1_hero_hand = 0x1404E0;
openrac_gaddr g_rac1_item_prices = 0x1C43B0;
openrac_gaddr g_rac1_exe_prices = 0x1E02B0;
openrac_gaddr g_rac1_vendor_info = 0x1C2488;
openrac_gaddr g_rac1_vendor_dialogue = 0x1CA7C0;  // the vendor menu's state (level-0 data)
openrac_gaddr g_rac1_preview_poses = 0x1E0708;  // pause item preview anchor, per native item (exe)
// weapon_hud_item and its animation handle (level-0 data).
openrac_gaddr g_rac1_weapon_hud_pair = 0x15FA44;
// The game's call that shows the weapon HUD, and how long it stays up: 125 ticks at 50 a second on
// PAL (assumed).
const char* g_rac1_hud_show_function = "func_L00_002367A8";
int g_rac1_hud_show_ticks = 125;  // 2.5 seconds

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// NTSC-U 1.00 set of every address above and in mod_weapon_wheel.inc / g_rac1_vendor_dialogue.
// Evidence per value: the NTSC-U boot executable and the NTSC decomp. (boot-exe MIPS signature
// pairing, the NTSC decomp's names_ntsc.tsv and sources, hero_layout_check.c). Selected once; PAL
// stays the default.
void rac1_select_weapon_addresses() {
    // Switches every address to the NTSC-U set on the first call; later calls do nothing.
    static bool done = false;

    // The set is chosen once, and only once the host is known.
    if (done || g_host == nullptr) {
        return;
    }

    done = true;

    // PAL is the default set.
    if (g_host->version != "ntsc") {
        return;
    }

    g_rac1_ammo_counts = 0x13D428;
    g_rac1_item_acquired = 0x13D4E8;
    g_rac1_hero_hand = 0x1403E0;
    g_rac1_item_prices = 0x1C40B0;
    g_rac1_exe_prices = 0x1DFFB0;
    g_rac1_vendor_info = 0x1C2108;
    g_rac1_preview_poses = 0x1E0408;
    g_rac1_weapon_hud_pair = 0x15F96C;
    g_rac1_hud_show_function = "FUN_L00_00235e18";
    g_rac1_hud_show_ticks = 150;  // 2.5 s at 60 ticks a second
    g_wheel_table = 0x15FAC0;
    g_wheel_index = 0x15F72C;
    g_wheel_item_defs = 0x179AC0;
    g_wheel_slot_ids = 0x141EA0;
    g_rac1_item_owned = 0x13D4C0;
    g_rac1_held_buttons = 0x13CB00;
    // controller_state 0x13C940 + 0x1C0 / 0x1C4 (pad_state.h; NTSC src refers to D_0013CB04).
    g_rac1_pressed_buttons = 0x13CB04;
    g_pause_menu_system = 0x1D5BF0;
    g_pause_weapon_cells = 0x1CF120;
    g_pause_item_info = 0x1863D0;
    g_rac1_vendor_dialogue = 0x1CA4C0;
}

// The definition's size in interface 1.33 and 1.34, which lacked the fields from the preview
// rotation and the HUD icon on.
constexpr std::size_t kRac1WeaponV133Size = offsetof(openrac_rac1_weapon, weapon_preview_rotation);
constexpr std::size_t kRac1WeaponV134Size = offsetof(openrac_rac1_weapon, hud_icon);

// One of the game's records copied over for a mod weapon, with the bytes it held and the bytes
// written, so a change by someone else can be seen and undone.
struct WeaponRecordPatch {
    // The record's guest address.
    openrac_gaddr address = 0;
    // The record's size in bytes.
    unsigned size = 0;
    // The record's bytes before and after the write; the item definition, 0x4C bytes, is the
    // largest record (assumed).
    std::array<std::uint8_t, 0x4C> original{}, written{};
};

// One mod weapon on an item id: its owner, its definition copied, the records written for it and
// its models.
struct NativeWeapon {
    // The mod that registered it; null for a free id.
    openrac_mod* owner = nullptr;
    // The definition copied at registration, its strings dropped.
    openrac_rac1_weapon def{};
    // The level load it was installed in.
    std::uint32_t loads = 0;
    // Ticks left before it may fire again.
    std::uint32_t cooldown = 0;
    // True once its records are written.
    bool installed = false;
    // The six records written: item definition, pause info, vendor info, level prices, boot prices,
    // preview pose.
    std::array<WeaponRecordPatch, 6> records{};
    // The weapon's and the ammo's mesh paths; empty for none.
    std::array<std::string, 2> meshes{};
    // The models made from them in this level load; -1 for none.
    std::array<int, 2> models{-1, -1};
    // The weapon's display name.
    std::string name;
};

// One entry per item id the game has, 0 to 36 (assumed); only ids 1 and 36 take mod weapons. The
// game's thread touches them, with the fire button's state below.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
std::array<NativeWeapon, 37> g_native_weapons{};
bool g_native_fire_held = false;
bool g_native_fire_edge = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Whether a mod registered a weapon on either spare id.
bool native_weapons_enabled() {
    return g_native_weapons[1].owner != nullptr || g_native_weapons[36].owner != nullptr;
}

// Registers a mod weapon on its item id after checking the whole definition, and enrols it in the
// two weapon menus (openrac_api.rac1_weapon_register). Returns OPENRAC_HOOK_OK or the refusal of
// the first check that fails. Called at mod load on the game's thread.
// NOLINTNEXTLINE(readability-function-size): api_rac1_weapon_register holds RAC1's game-id branches; that logic is P3-02's
int api_rac1_weapon_register(openrac_mod* mod, const openrac_rac1_weapon* def) {
    rac1_select_weapon_addresses();

    // Refuses any definition the game could not hold: wrong game or call, field ranges past the
    // game's (prices to 9999999, counts to 999, ids to 65535), unknown flags, or numbers that are
    // not finite.
    if (mod == nullptr || mod != g_loading || g_host == nullptr || g_host->game != "rac1"
        || (g_host->version != "pal" && g_host->version != "ntsc") || def == nullptr
        || def->size < kRac1WeaponV133Size
        || (def->size > kRac1WeaponV133Size && def->size < kRac1WeaponV134Size)
        || (def->size > kRac1WeaponV134Size && def->size < sizeof(*def))
        || (def->size >= sizeof(*def) && def->hud_icon > 65535)
        || (def->item_id != 1 && def->item_id != 36)
        || std::ranges::find(kRac1StockWheelWeapons, def->presentation)
               == kRac1StockWheelWeapons.end()
        || def->fire == nullptr || def->capacity > 999 || def->initial_ammo > def->capacity
        || def->ammo_per_shot > def->capacity
        || (def->capacity != 0 && def->ammo_per_shot == 0
            && !(def->flags & OPENRAC_RAC1_WEAPON_EXTERNAL_AMMO))
        || def->ammo_price > 65535 || (def->capacity != 0 && def->ammo_price == 0)
        || (def->capacity == 0 && def->ammo_price != 0) || def->weapon_price > 9999999
        || def->icon > 65535 || def->repeat_fire > 1
        || (def->flags
            & ~(OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP | OPENRAC_RAC1_WEAPON_EXTERNAL_AMMO
                | OPENRAC_RAC1_WEAPON_NO_HELD_MODEL))
        || !std::isfinite(def->weapon_mesh_scale) || def->weapon_mesh_scale < 0
        || !std::isfinite(def->weapon_preview_scale) || def->weapon_preview_scale < 0
        || !std::isfinite(def->weapon_preview_z)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // A preview rotation came in version 1.34; each angle must be finite.
    if (def->size >= kRac1WeaponV134Size
        && !std::all_of(
            def->weapon_preview_rotation, def->weapon_preview_rotation + 3, [](float r) {
                return std::isfinite(r);
            }
        )) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    auto& weapon = g_native_weapons[def->item_id];

    // One mod per item id.
    if (weapon.owner != nullptr) {
        return OPENRAC_HOOK_REFUSED;
    }

    const std::array<const char*, 2> paths{def->weapon_mesh, def->ammo_mesh};

    // Each mesh path given needs the model calls and must lie inside the mod's folder.
    for (const char* path : paths) {
        // A path that cannot be loaded refuses the weapon now, not at its first draw.
        if (path != nullptr
            && (g_api.model_create == nullptr || g_api.moby_model_at == nullptr
                || !folder_path(path))) {
            return OPENRAC_HOOK_UNKNOWN;
        }
    }

    const std::string_view name = def->display_name != nullptr ? def->display_name : "";

    // The name is drawn with the game's font: 40 characters at most, printable ASCII, no % (the
    // game formats it, assumed).
    if (name.size() > 40 || std::ranges::any_of(name, [](unsigned char c) {
            return c < 32 || c > 126 || c == '%';
        })) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const int claim = api_rac1_reserve_item_ids(mod, &def->item_id, 1);

    // The item id may already be reserved by another mod.
    if (claim != OPENRAC_HOOK_OK) {
        return claim;
    }

    const int enroll = api_rac1_weapon_ui_add(mod, def->item_id);

    // The menus may have no room for another weapon.
    if (enroll != OPENRAC_HOOK_OK) {
        return enroll;
    }

    weapon.owner = mod;
    std::memcpy(&weapon.def, def, std::min<std::size_t>(def->size, sizeof weapon.def));
    weapon.def.size =
        static_cast<std::uint32_t>(std::min<std::size_t>(def->size, sizeof weapon.def));
    weapon.def.weapon_mesh = weapon.def.ammo_mesh = weapon.def.display_name = nullptr;
    weapon.name = name;

    // Only the meshes given are kept; the rest stay empty.
    for (std::size_t i = 0; i < paths.size(); ++i) {
        // A null path leaves that mesh empty.
        if (paths[i] != nullptr) {
            weapon.meshes[i] = paths[i];
        }
    }

    return OPENRAC_HOOK_OK;
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// The item's own level and menu records still hold what was written: the name, the class (hand
// animation, model) and the icon. (The game writes runtime fields into them while the weapon is
// held, such as +0x20: not compared.) Another writer (a mod that borrows the record, a stale
// restore) can put the disc's record back while `installed` and the load number still say it is in
// place: the wheel then shows the donor's icon and the hand its animation.
bool native_item_records_intact(const NativeWeapon& weapon) {
    // The fields compared: the name at +0 and the class at +0x10, 4 bytes each, and the 2-byte icon
    // at +0x38 (assumed).
    constexpr std::array<std::pair<unsigned, unsigned>, 3> kFields{
        {{0x00, 4}, {0x10, 4}, {0x38, 2}}
    };

    // The two item records, definition and pause info, are compared.
    for (unsigned i = 0; i < 2; ++i) {
        const auto& patch = weapon.records[i];

        // A record outside guest RAM cannot be checked, so it is taken as overwritten.
        if (!guest_range(patch.address, patch.size)) {
            return false;
        }

        // Each field the weapon depends on is compared to what was written.
        for (const auto& [offset, size] : kFields) {
            // One field changed means the record was put back by someone else.
            if (std::memcmp(G(patch.address + offset), patch.written.data() + offset, size) != 0) {
                return false;
            }
        }
    }

    return true;
}

// Writes the weapon's six records over its item id's, copied from the stock weapon it presents as
// with its own icon and prices, or rewrites the two item records when they were overwritten in this
// level load.
// NOLINTNEXTLINE(readability-function-size): install_native_weapon holds RAC1's addresses; that logic is P3-02's
void install_native_weapon(NativeWeapon& weapon, std::uint32_t loads) {
    const bool current = weapon.installed && weapon.loads == loads;

    // Installed in this level load with its records whole: nothing to do.
    if (current && native_item_records_intact(weapon)) {
        return;
    }

    // OPENRAC_WEAPON_LOG names the first byte someone else changed, for debugging the repair.
    if (current && std::getenv("OPENRAC_WEAPON_LOG") != nullptr) {
        // The two item records are the ones repaired.
        for (unsigned i = 0; i < 2; ++i) {
            const auto& patch = weapon.records[i];

            // The first byte that differs is logged.
            for (unsigned b = 0; b < patch.size; ++b) {
                // A byte that differs from what was written was changed by someone else.
                if (GREF(std::uint8_t, patch.address + b) != patch.written[b]) {
                    log::info(
                        "weapon {}: record {} changed behind the install at +0x{:X}: {:02X} -> "
                        "{:02X}, written again",
                        weapon.def.item_id,
                        i,
                        b,
                        patch.written[b],
                        GREF(std::uint8_t, patch.address + b)
                    );
                    break;
                }
            }
        }
    }

    const auto& def = weapon.def;
    const auto defs = openrac_relocate_level_data(0, g_wheel_item_defs);
    const auto info = OPENRAC_DATA(g_pause_item_info);
    const auto vendor = openrac_relocate_level_data(0, g_rac1_vendor_info);
    const auto prices = openrac_relocate_level_data(0, g_rac1_item_prices);
    const auto boot_prices = OPENRAC_DATA(g_rac1_exe_prices);

    // Pause item preview anchor, per native item.
    const auto preview_poses = OPENRAC_DATA(g_rac1_preview_poses);
    const openrac_gaddr bases[] = {defs, info, vendor, prices, boot_prices, preview_poses};
    // The records' strides: item definition and pause info 0x4C, vendor 0x14, prices 24 each,
    // preview pose 0x20 bytes (assumed).
    const unsigned strides[] = {0x4C, 0x4C, 0x14, 24, 24, 0x20};

    // Each record is copied from the presenting weapon's and then patched.
    for (unsigned i = 0; i < weapon.records.size(); ++i) {
        // A repair rewrites only the two item records.
        if (current && i >= 2) {
            continue;  // a repair of the item records only
        }

        auto& patch = weapon.records[i];
        const auto address = bases[i] + def.item_id * strides[i];

        // Some boot tables survive a respawn unchanged. A repair keeps the original taken at the
        // install.
        const bool already_patched =
            current
            || (weapon.installed && patch.address == address
                && std::memcmp(G(address), patch.written.data(), strides[i]) == 0);

        // The disc's record is kept only the first time, so a restore puts back the game's own
        // bytes.
        if (!already_patched) {
            std::memcpy(patch.original.data(), G(address), strides[i]);
        }

        patch.address = address;
        patch.size = strides[i];
        std::memcpy(G(address), G(bases[i] + def.presentation * strides[i]), strides[i]);

        // The two item records hold the icon at +0x38 (assumed).
        if (i < 2 && def.icon != 0) {
            GREF(std::uint16_t, address + 0x38) = static_cast<std::uint16_t>(def.icon);
        }

        // The price records hold the weapon's price twice, the ammo's price twice, then the
        // capacity and starting ammo (assumed).
        if (i == 3 || i == 4) {
            GREF(std::uint32_t, address) = def.weapon_price;
            GREF(std::uint32_t, address + 4) = def.weapon_price;
            GREF(std::uint16_t, address + 8) = static_cast<std::uint16_t>(def.ammo_price);
            GREF(std::uint16_t, address + 10) = static_cast<std::uint16_t>(def.ammo_price);
            GREF(std::uint16_t, address + 14) = static_cast<std::uint16_t>(def.capacity);
            GREF(std::uint16_t, address + 18) = static_cast<std::uint16_t>(def.initial_ammo);
        }

        std::memcpy(patch.written.data(), G(address), strides[i]);
    }

    weapon.installed = true;

    // A repair keeps the level load, cooldown and models.
    if (current) {
        return;
    }

    weapon.loads = loads;
    weapon.cooldown = 0;
    weapon.models = {-1, -1};
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// A mod weapon's model placed on a moby of the game.
struct WeaponModelPlacement {
    // The mod whose weapon it is.
    openrac_mod* owner = nullptr;
    // The moby it is placed on.
    openrac_gaddr address = 0;
    // The model placed; -1 for none.
    int model = -1;
    // The level load it was placed in.
    std::uint32_t loads = 0;
    // True while it is hidden.
    bool hidden = false;
};

// The models placed on the hero's hand, the vendor's three slots and the pause menu's two previews.
// Only the game's thread touches them.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
WeaponModelPlacement g_held_weapon_model;
std::array<WeaponModelPlacement, 3> g_vendor_weapon_models{};
std::array<WeaponModelPlacement, 2> g_pause_weapon_models{};

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Takes the mod's model off the moby the placement names, and forgets the placement.
void clear_weapon_model(WeaponModelPlacement& placement) {
    // A placement with no owner put nothing on a moby; a test may have no model call.
    if (placement.owner != nullptr && g_api.moby_model_at != nullptr) {
        openrac_moby_model clear{};

        clear.size = sizeof clear;
        clear.model = -1;
        g_api.moby_model_at(placement.owner, placement.address, &clear);
    }

    placement = {};
}

// Hides the moby's own model at `address` for `weapon`, which has no held model, or clears the
// placement when there is no weapon or the moby record is not wholly in guest RAM. Does nothing
// when the same moby is already hidden for this weapon in this level load.
void place_hidden_weapon_model(
    WeaponModelPlacement& placement, NativeWeapon* weapon, openrac_gaddr address
) {
    // No weapon, or a moby record not wholly in guest RAM (0x100 bytes, assumed), clears the
    // placement.
    if (weapon == nullptr || !guest_range(address, 0x100)) {
        clear_weapon_model(placement);
        return;
    }

    // The same moby already hidden for this weapon in this level load needs nothing.
    if (placement.owner == weapon->owner && placement.address == address
        && placement.loads == weapon->loads && placement.hidden) {
        return;
    }

    clear_weapon_model(placement);
    openrac_moby_model value{};

    value.size = sizeof value;
    value.flags = OPENRAC_MODEL_HIDE_NATIVE;
    value.model = -1;
    value.matrix[0] = value.matrix[5] = value.matrix[10] = value.matrix[15] = 1;

    // The placement is kept only when the model call took it.
    if (g_api.moby_model_at(weapon->owner, address, &value) == OPENRAC_HOOK_OK) {
        placement = {weapon->owner, address, -1, weapon->loads, true};
    }
}

// Returns the weapon's model for its weapon mesh (or its ammo mesh, when `ammo`), made from the
// mesh on first use in a level load; negative when it could not be made.
int native_weapon_model(NativeWeapon& weapon, bool ammo) {
    int& model = weapon.models[ammo];

    // The model is made from its mesh on first use in a level load.
    if (model == -1) {
        model = g_api.model_create(weapon.owner, weapon.meshes[ammo].c_str());

        // A mesh that failed to load is not tried again until the next level.
        if (model < 0) {
            model = -2;  // retry only on a new level
        }
    }

    return model;
}

// Fills the scale and, for the pause menu's weapon preview (`pause` and not `ammo`), the depth and
// rotation of `value`'s matrix from the weapon's definition.
void fill_weapon_model_matrix(
    openrac_moby_model& value, const NativeWeapon& weapon, bool ammo, bool pause
) {
    // The weapon's own scale applies to the weapon model only; 1 keeps the mesh's size.
    float scale = !ammo && weapon.def.weapon_mesh_scale > 0 ? weapon.def.weapon_mesh_scale : 1;

    // The pause menu's weapon preview has its own scale, depth and rotation.
    if (pause && !ammo) {
        // A preview scale of 0 keeps the weapon's scale.
        if (weapon.def.weapon_preview_scale > 0) {
            scale = weapon.def.weapon_preview_scale;
        }

        value.matrix[14] = weapon.def.weapon_preview_z;
        const auto* r = weapon.def.weapon_preview_rotation;
        const float cx = std::cos(r[0]);
        const float sx = std::sin(r[0]);
        const float cy = std::cos(r[1]);
        const float sy = std::sin(r[1]);
        const float cz = std::cos(r[2]);
        const float sz = std::sin(r[2]);

        // Column-major Rz * Ry * Rx: local X, then Y, then Z.
        value.matrix[0] = (cz * cy) * scale;
        value.matrix[4] = (cz * sy * sx - sz * cx) * scale;
        value.matrix[8] = (cz * sy * cx + sz * sx) * scale;
        value.matrix[1] = (sz * cy) * scale;
        value.matrix[5] = (sz * sy * sx + cz * cx) * scale;
        value.matrix[9] = (sz * sy * cx - cz * sx) * scale;
        value.matrix[2] = (-sy) * scale;
        value.matrix[6] = (cy * sx) * scale;
        value.matrix[10] = (cy * cx) * scale;
    } else {
        value.matrix[0] = value.matrix[5] = value.matrix[10] = scale;
    }

    value.matrix[15] = 1;
}

// Places the weapon's model (or its ammo's, when `ammo`) on the moby at `address`; `pause` uses the
// weapon's pause preview scale, offset and rotation. Takes the old model off first; does nothing
// when the same one is already there.
void place_weapon_model(
    WeaponModelPlacement& placement,
    NativeWeapon* weapon,
    openrac_gaddr address,
    bool ammo,
    bool pause = false
) {
    // No weapon, or a moby record not wholly in guest RAM (0x100 bytes, assumed), clears the
    // placement.
    if (weapon == nullptr || !guest_range(address, 0x100)) {
        clear_weapon_model(placement);
        return;
    }

    // A weapon with no mesh for this use has nothing to place.
    if (weapon->meshes[ammo].empty()) {
        clear_weapon_model(placement);
        return;
    }

    const int model = native_weapon_model(*weapon, ammo);

    // A model that could not be made leaves the moby as the game has it.
    if (model < 0) {
        clear_weapon_model(placement);
        return;
    }

    // The same model already on this moby in this level load needs nothing.
    if (placement.owner == weapon->owner && placement.address == address && placement.model == model
        && placement.loads == weapon->loads && !placement.hidden) {
        return;
    }

    clear_weapon_model(placement);
    openrac_moby_model value{};

    value.size = sizeof value;
    value.model = model;
    fill_weapon_model_matrix(value, *weapon, ammo, pause);

    // The placement is kept only when the model call took it.
    if (g_api.moby_model_at(weapon->owner, address, &value) == OPENRAC_HOOK_OK) {
        placement = {weapon->owner, address, model, weapon->loads, false};
    }
}

// Places the held weapon's model on the hero's hand moby at `address`, or hides the hand's own
// model when `hide` (a weapon with no held model).
void place_held_weapon_model(
    WeaponModelPlacement& placement, NativeWeapon* weapon, openrac_gaddr address, bool hide
) {
    // A weapon with no held model hides the game's own model in the hand.
    if (hide) {
        place_hidden_weapon_model(placement, weapon, address);
        return;
    }

    place_weapon_model(placement, weapon, address, false);
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Puts back the disc's bytes in each record still holding what was written, and marks the weapon
// not installed.
void restore_native_weapon_records(NativeWeapon& weapon) {
    // Each of the weapon's six records is put back on its own.
    for (const auto& record : weapon.records) {
        // A record someone else changed since keeps their bytes; guest memory may already be gone.
        if (openrac_guest_base != nullptr && guest_range(record.address, record.size)
            && std::memcmp(G(record.address), record.written.data(), record.size) == 0) {
            std::memcpy(G(record.address), record.original.data(), record.size);
        }
    }

    weapon.installed = false;
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Whether a mod's own shop sells the weapon (OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP), so the game's
// vendor leaves it out.
bool external_weapon_shop(const NativeWeapon& weapon) {
    return weapon.owner != nullptr && (weapon.def.flags & OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP);
}

// The vendor state the frame update shares: ticks left before an outside shop's weapon is written
// after its menu closes, whether that menu is up, and whether the game's vendor menu ran this
// frame. Only the game's thread touches them.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
unsigned g_external_vendor_grace = 0;
bool g_external_vendor_menu = false;
bool g_native_vendor_menu = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Takes `mod`'s weapons off: their models, then their records put back and their ids freed.
void release_native_weapons(const openrac_mod* mod) {
    // The hand's model goes when its weapon's mod does.
    if (g_held_weapon_model.owner == mod) {
        clear_weapon_model(g_held_weapon_model);
    }

    // The vendor's models of the mod's weapons go.
    for (auto& p : g_vendor_weapon_models) {
        // Only this mod's models are taken off.
        if (p.owner == mod) {
            clear_weapon_model(p);
        }
    }

    // The pause previews of the mod's weapons go.
    for (auto& p : g_pause_weapon_models) {
        // Only this mod's previews are taken off.
        if (p.owner == mod) {
            clear_weapon_model(p);
        }
    }

    // Each of the mod's weapons gives back its records and its id.
    for (auto& weapon : g_native_weapons) {
        // Other mods' weapons stay.
        if (weapon.owner != mod) {
            continue;
        }

        restore_native_weapon_records(weapon);
        weapon = {};
    }

    // With no mod weapon left, the vendor and fire state start over.
    if (!native_weapons_enabled()) {
        g_external_vendor_grace = 0;
        g_external_vendor_menu = false;
        g_native_vendor_menu = false;
        g_native_fire_held = g_native_fire_edge = false;
    }
}

// Fills `status` from the mods' play call; true only while the player is in play, not in a menu or
// scene.
bool playing_status(openrac_play_status& status) {
    status.size = sizeof status;
    return g_api.play_status != nullptr && g_api.play_status(&status) == OPENRAC_HOOK_OK
           && status.phase == OPENRAC_PLAY_PLAYING;
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Gives the player the mod's weapon `id` (openrac_api.rac1_weapon_grant), installed now, with its
// starting ammo the first time. OPENRAC_HOOK_REFUSED for a weapon not the mod's;
// OPENRAC_HOOK_UNKNOWN outside play.
int api_rac1_weapon_grant(openrac_mod* mod, std::uint32_t id) {
    // A mod may give only a weapon it registered.
    if (mod == nullptr || id >= g_native_weapons.size() || g_native_weapons[id].owner != mod) {
        return OPENRAC_HOOK_REFUSED;
    }

    openrac_play_status status{};

    // The records can be written only while a level is in play.
    if (!playing_status(status)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    auto& weapon = g_native_weapons[id];

    install_native_weapon(weapon, status.loads);
    auto& owned = GREF(std::uint8_t, g_rac1_item_owned + id);

    // The starting ammo is set only the first time the player owns the weapon.
    if (owned == 0) {
        // The ammo counts are one 4-byte word per item id (assumed).
        GREF(std::int32_t, g_rac1_ammo_counts + id * 4) = static_cast<int>(weapon.def.initial_ammo);
        GREF(std::uint8_t, g_rac1_item_acquired + id) = 1;
        owned = 1;
    }

    return OPENRAC_HOOK_OK;
}

// Returns the mod weapon in the hero's hand; null when the hand holds none or the hero has no hand
// moby.
NativeWeapon* held_native_weapon() {
    // The hand's item id sits at +0x28 of its record (assumed).
    const auto id = GREF(std::uint32_t, g_rac1_hero_hand + 0x28);

    // An id past the table, a weapon not installed or not owned, or an empty hand holds no mod
    // weapon.
    if (id >= g_native_weapons.size() || !g_native_weapons[id].installed
        || GREF(std::uint8_t, g_rac1_item_owned + id) == 0
        || GREF(openrac_gaddr, g_rac1_hero_hand) == 0) {
        return nullptr;
    }

    return &g_native_weapons[id];
}

// Reads the fire button from pad 0's `report` while a mod weapon is held, and hides the press from
// the game. Called by the host's pad hook on the game's thread.
void native_weapon_pad(int port, unsigned char* report, int size) {
    // Only the first pad fires; the report needs its second byte, which holds Circle.
    if (port != 0 || report == nullptr || size < 2) {
        return;
    }

    openrac_play_status status{};

    // Without a mod weapon in hand, the game gets the press and no fire is pending.
    if (!native_weapons_enabled() || !playing_status(status) || held_native_weapon() == nullptr) {
        g_native_fire_held = g_native_fire_edge = false;
        return;
    }

    // Circle is in the report's second byte, pressed when its bit is clear (assumed).
    constexpr auto kCircle = static_cast<unsigned char>(OPENRAC_PAD_CIRCLE >> 8);
    const bool down = (report[1] & kCircle) == 0;

    g_native_fire_edge |= down && !g_native_fire_held;
    g_native_fire_held = down;
    report[1] |= kCircle;
}

// Runs each game frame: writes or puts back the mod weapons' records as the menus and play need,
// places their models, and fires the held one.
// NOLINTNEXTLINE(readability-function-size): update_native_weapons holds RAC1's addresses; that logic is P3-02's
void update_native_weapons() {
    // With no mod weapon registered, nothing runs.
    if (!native_weapons_enabled()) {
        return;
    }

    openrac_play_status status{};

    status.size = sizeof status;
    const bool have_status =
        g_api.play_status != nullptr && g_api.play_status(&status) == OPENRAC_HOOK_OK;

    // OPENRAC_WEAPON_LOG prints each weapon's state when it changes, for debugging.
    if (std::getenv("OPENRAC_WEAPON_LOG") != nullptr) {
        // Ten fields per line, as listed below.
        static std::array<std::int64_t, 10> last{};

        // Each mod weapon is logged on its own.
        for (const auto& w : g_native_weapons) {
            // A free id has nothing to log.
            if (w.owner == nullptr) {
                continue;
            }

            // An item definition is 0x4C bytes; +0x10 holds the class and +0x38 the icon (assumed).
            const auto defs =
                openrac_relocate_level_data(0, g_wheel_item_defs) + w.def.item_id * 0x4C;

            const std::array<std::int64_t, 10> now{
                status.phase,
                status.loads,
                w.installed,
                w.loads,
                GREF(std::uint8_t, g_rac1_item_owned + w.def.item_id),
                GREF(std::int32_t, defs + 0x10),
                GREF(std::uint16_t, defs + 0x38),
                GREF(std::uint32_t, g_rac1_hero_hand + 0x28),
                g_external_vendor_grace,
                g_external_vendor_menu
            };

            // A line is logged only when something changed since the last.
            if (now != last) {
                last = now;
                log::info(
                    "weapon {}: phase {} loads {} installed {} (loads {}) owned {} defs class {} "
                    "icon {} held {} grace {} vendor_menu {}",
                    w.def.item_id,
                    now[0],
                    now[1],
                    now[2],
                    now[3],
                    now[4],
                    now[5],
                    now[6],
                    now[7],
                    now[8],
                    now[9]
                );
            }
        }
    }

    // Outside play (a menu, a scene, a load) the records follow what the game shows, and nothing
    // fires.
    if (!have_status || status.phase != OPENRAC_PLAY_PLAYING) {
        // A menu opened while an outside shop's grace runs is that shop's menu.
        if (status.phase == OPENRAC_PLAY_MENU && g_external_vendor_grace != 0) {
            g_external_vendor_menu = true;
        }

        // The game's vendor menu ran this frame: its weapons are written so it lists them.
        if (g_native_vendor_menu) {
            // Every mod weapon is written for the vendor.
            for (auto& weapon : g_native_weapons) {
                // A free id, or a weapon an outside shop sells while its menu is up, is not
                // written.
                if (weapon.owner == nullptr
                    || (g_external_vendor_menu && external_weapon_shop(weapon))) {
                    continue;
                }

                install_native_weapon(weapon, status.loads);
            }

            g_native_vendor_menu = false;
        } else if (status.phase == OPENRAC_PLAY_MENU && weapon_grid_is_active()) {
            // In the pause menu's weapon grid, every mod weapon is written so the grid shows it.
            for (auto& weapon : g_native_weapons) {
                // A free id has nothing to write.
                if (weapon.owner != nullptr) {
                    install_native_weapon(weapon, status.loads);
                }
            }
        } else {
            // Elsewhere the game's own models, grid cells and records come back.
            clear_weapon_model(g_held_weapon_model);

            // The vendor's models go.
            for (auto& p : g_vendor_weapon_models) {
                clear_weapon_model(p);
            }

            // The pause previews go.
            for (auto& p : g_pause_weapon_models) {
                clear_weapon_model(p);
            }

            restore_weapon_grid();

            // Each installed weapon gives back the disc's records.
            for (auto& weapon : g_native_weapons) {
                // Only a weapon whose records were written has any to give back.
                if (weapon.owner != nullptr && weapon.installed) {
                    restore_native_weapon_records(weapon);
                }
            }

            // A frame of the vendor menu the game's menu update did not run in is still that menu:
            // only leaving the menus ends it, or the next frames would write the weapon over the
            // mod's rows.
            if (status.phase != OPENRAC_PLAY_MENU) {
                g_external_vendor_menu = false;
                g_external_vendor_grace = 0;
            }
        }

        g_native_fire_held = g_native_fire_edge = false;
        return;
    }

    g_native_vendor_menu = false;

    // The mod that sells the weapon puts its borrowed records back a few ticks after the menu
    // closes: the grace runs from the first tick of play, and the weapon is written after it.
    if (g_external_vendor_menu) {
        g_external_vendor_menu = false;
    } else if (g_external_vendor_grace != 0) {
        --g_external_vendor_grace;
    }

    // In play, each weapon's records are written or repaired, and its cooldown counts down.
    for (auto& weapon : g_native_weapons) {
        // A free id has nothing to write.
        if (weapon.owner == nullptr) {
            continue;
        }

        // An outside shop's weapon waits for the grace to end, and for the player to own it before
        // it is first written.
        if (external_weapon_shop(weapon)
            && (g_external_vendor_grace != 0
                || (!weapon.installed
                    && GREF(std::uint8_t, g_rac1_item_owned + weapon.def.item_id) == 0))) {
            continue;
        }

        install_native_weapon(weapon, status.loads);

        // One tick of cooldown passes each frame.
        if (weapon.cooldown > 0) {
            --weapon.cooldown;
        }
    }

    // The vendor's models are not shown in play.
    for (auto& p : g_vendor_weapon_models) {
        clear_weapon_model(p);
    }

    // The pause previews are not shown in play.
    for (auto& p : g_pause_weapon_models) {
        clear_weapon_model(p);
    }

    const bool edge = std::exchange(g_native_fire_edge, false);
    auto* weapon = held_native_weapon();

    place_held_weapon_model(
        g_held_weapon_model,
        weapon,
        GREF(openrac_gaddr, g_rac1_hero_hand),
        weapon != nullptr && (weapon->def.flags & OPENRAC_RAC1_WEAPON_NO_HELD_MODEL)
    );

    // No mod weapon in hand, a cooldown still running, or no fire press (or hold, for repeat fire):
    // no shot.
    if (weapon == nullptr || weapon->cooldown != 0
        || !(edge || (weapon->def.repeat_fire && g_native_fire_held))) {
        return;
    }

    const auto& def = weapon->def;
    auto& ammo = GREF(std::int32_t, g_rac1_ammo_counts + def.item_id * 4);
    const int cost = static_cast<int>(def.ammo_per_shot);
    const bool consume = def.capacity != 0 && !(def.flags & OPENRAC_RAC1_WEAPON_EXTERNAL_AMMO);

    // A weapon that uses its own ammo needs enough for one shot.
    if (consume && ammo < cost) {
        return;
    }

    // The mod's callback may refuse the shot; then no ammo is spent and no cooldown starts.
    if (!def.fire(def.user, def.item_id)) {
        return;
    }

    // Ammo goes down only for a weapon that uses the game's ammo count.
    if (consume) {
        ammo = std::max(0, ammo - cost);
    }

    weapon->cooldown = def.cooldown_ticks;

    // A weapon with ammo shows the game's ammo HUD after a shot.
    if (def.capacity != 0) {
        const auto pair = openrac_relocate_level_data(0, g_rac1_weapon_hud_pair);
        // The HUD pair holds the shown item id, then its animation handle at +4 (assumed).
        const int handle = GREF(int, pair + 4);

        // The HUD is shown only when it already shows this weapon and has a handle.
        if (GREF(std::uint32_t, pair) == def.item_id && handle >= 0) {
            const auto show =
                reinterpret_cast<void (*)(int, int)>(g_api.function(g_rac1_hud_show_function));

            // A level without the game's show function leaves the HUD as it is.
            if (show != nullptr) {
                show(handle, g_rac1_hud_show_ticks);  // 2.5 seconds
            }
        }
    }
}

// The game's vendor list builder the hook chains to.
using NativeVendorBuild = void (*)(int);
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
NativeVendorBuild g_native_vendor_build = nullptr;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// The vendor menu holds at most 16 rows (assumed).
constexpr int kRac1VendorRows = 16;

// Builds the vendor's list with the game's builder, then adds rows for the mod weapons the game
// cannot list itself. `skip_unflagged` is the game's own argument, passed through. Called by the
// game in place of its builder.
// NOLINTNEXTLINE(readability-function-size): native_weapon_vendor_build holds RAC1's addresses; that logic is P3-02's
void native_weapon_vendor_build(int skip_unflagged) {
    // The retail loop writes owned ammunition rows without a capacity check.
    // Keep the custom IDs out of it, then add their rows within the native limit.
    constexpr std::array<std::uint32_t, 2> kIds{1, 36};

    std::array<std::uint8_t, kIds.size()> owned{};

    // The mod weapons the game's vendor sells are hidden as not owned while the game builds its
    // list.
    for (std::size_t i = 0; i < kIds.size(); ++i) {
        // A weapon not installed, or one an outside shop sells, is left as it is.
        if (!g_native_weapons[kIds[i]].installed
            || (g_native_weapons[kIds[i]].def.flags & OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP)) {
            continue;
        }

        auto& flag = GREF(std::uint8_t, g_rac1_item_owned + kIds[i]);

        owned[i] = std::exchange(flag, 0);
    }

    g_native_vendor_build(skip_unflagged);

    // The owned flags hidden above come back.
    for (std::size_t i = 0; i < kIds.size(); ++i) {
        // Only the weapons whose flags were hidden get them back.
        if (g_native_weapons[kIds[i]].installed
            && !(g_native_weapons[kIds[i]].def.flags & OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP)) {
            GREF(std::uint8_t, g_rac1_item_owned + kIds[i]) = owned[i];
        }
    }

    const auto menu = openrac_relocate_level_data(0, g_rac1_vendor_dialogue);
    const auto vendor = openrac_relocate_level_data(0, g_rac1_vendor_info);
    // The vendor menu's row count is at +0x210 of its state, and its rows of 20 bytes at +0xD0
    // (assumed).
    auto& count = GREF(int, menu + 0x210);

    // A count outside the table means the menu is not built; nothing is added.
    if (count < 0 || count >= kRac1VendorRows) {
        return;
    }

    // Each mod weapon the game's vendor sells gets a row while rows are left.
    for (std::size_t i = 0; i < kIds.size() && count < kRac1VendorRows; ++i) {
        const auto id = kIds[i];
        const auto& weapon = g_native_weapons[id];

        // A weapon not installed, or one an outside shop sells, gets no row.
        if (!weapon.installed || (weapon.def.flags & OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP)) {
            continue;
        }

        const bool ammo = owned[i] != 0;

        // An owned weapon gets an ammo row when it uses ammo; an unowned one a weapon row when it
        // has a price and the game lists such rows.
        if (ammo ? weapon.def.capacity == 0 : (skip_unflagged || weapon.def.weapon_price == 0)) {
            continue;
        }

        bool duplicate = false;

        // The game may already list the id; it gets no second row.
        for (int row = 0; row < count; ++row) {
            duplicate |= GREF(std::uint32_t, menu + 0xD0 + row * 20) == id;
        }

        // An id already listed gets no second row.
        if (duplicate) {
            continue;
        }

        const auto entry = menu + 0xD0 + count * 20;

        // A row is the item id, ammo or weapon, two zero words, and the vendor info's first word,
        // 0x14 bytes an entry (assumed).
        const std::int32_t words[] =
            {static_cast<int>(id), ammo, 0, 0, GREF(std::int32_t, vendor + id * 0x14)};
        std::memcpy(G(entry), words, sizeof words);
        ++count;
    }
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Returns the mod weapon on item `id` when it is installed; null otherwise.
NativeWeapon* installed_weapon(int id) {
    // An id outside the table names no weapon.
    if (id < 0 || static_cast<std::size_t>(id) >= g_native_weapons.size()) {
        return nullptr;
    }

    auto& weapon = g_native_weapons[id];

    return weapon.installed ? &weapon : nullptr;
}

// The game's vendor preview set-up and pause menu preview draws the hooks chain to.
using NativeVendorPreview = void (*)();
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
NativeVendorPreview g_native_vendor_preview = nullptr;
WheelDraw g_native_pause_weapon = nullptr;
WheelDraw g_native_pause_ammo = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Runs the game's vendor preview set-up, then places the mod weapon's models on the preview mobys
// when the selected row is one. Called by the game in place of its set-up.
void native_vendor_preview() {
    g_native_vendor_preview();
    const auto menu = openrac_relocate_level_data(0, g_rac1_vendor_dialogue);
    // The selected row is at +0x58 of the vendor state (assumed).
    const int index = GREF(int, menu + 0x58);
    const int count = GREF(int, menu + 0x210);
    NativeWeapon* weapon = nullptr;

    // Only a selected row inside the list names an item.
    if (index >= 0 && index < count && index < kRac1VendorRows) {
        weapon = installed_weapon(GREF(int, menu + 0xD0 + index * 20));
    }

    // An outside shop draws its own weapon's preview.
    if (weapon != nullptr && (weapon->def.flags & OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP)) {
        weapon = nullptr;
    }

    // The preview's three mobys follow +0x20 of the vendor state, 0x100 bytes apart (assumed).
    const auto preview = GREF(openrac_gaddr, menu + 0x20);
    const bool valid = guest_range(preview, 0x400);

    // Each preview moby gets the weapon model, the second the ammo model.
    for (unsigned i = 0; i < g_vendor_weapon_models.size(); ++i) {
        place_weapon_model(
            g_vendor_weapon_models[i], weapon, valid ? preview + (i + 1) * 0x100 : 0, i == 1
        );
    }
}

// Returns the mod weapon on the pause grid's focused cell; null when the grid is not the paged one
// or the cell holds none.
NativeWeapon* selected_pause_weapon() {
    // Only the grid being paged has cells the hook wrote.
    if (g_weapon_grid.grid == 0 || weapon_grid_focus() != g_weapon_grid.grid) {
        return nullptr;
    }

    // The grid's focused cell is at +0x3C (assumed).
    const int selected = GREF(int, g_weapon_grid.grid + 0x3C);

    // A focus outside the grid names no cell.
    if (selected < 0 || selected >= kPauseWeaponSlots) {
        return nullptr;
    }

    return installed_weapon(g_weapon_grid.published[selected].item);
}

// Places the focused mod weapon's model, or its ammo's when `ammo`, on the pause screen's preview
// moby, then runs the game's `draw`.
int native_pause_preview(openrac_gaddr screen, bool ammo, WheelDraw draw) {
    // The preview moby is at +0x44 of the screen (assumed).
    const auto moby = GREF(openrac_gaddr, screen + 0x44);

    place_weapon_model(g_pause_weapon_models[ammo], selected_pause_weapon(), moby, ammo, true);
    return draw(screen);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Draws the pause menu's weapon preview, with a mod weapon's model. Called by the game in place of
// its draw.
int native_pause_draw_weapon(openrac_gaddr screen) {
    return native_pause_preview(screen, false, g_native_pause_weapon);
}

// Draws the pause menu's ammo preview, with a mod weapon's ammo model. Called by the game in place
// of its draw.
int native_pause_draw_ammo(openrac_gaddr screen) {
    return native_pause_preview(screen, true, g_native_pause_ammo);
}

// The game's vendor open and menu update the hooks chain to.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
WheelTick g_native_vendor_open = nullptr;
using NativeVendorUpdate = void (*)();
NativeVendorUpdate g_native_vendor_update = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Opens the game's vendor; an outside shop's weapons are put back to the disc's records first, and
// stay so for a grace after the menu. Called by the game in place of its open.
void native_vendor_open(openrac_gaddr vendor) {
    bool suspend = false;

    // Only weapons an outside shop sells are put back.
    for (auto& weapon : g_native_weapons) {
        // The game's vendor lists the other weapons itself.
        if (!external_weapon_shop(weapon)) {
            continue;
        }

        suspend = true;

        // An installed weapon gives back the disc's records while the shop uses them.
        if (weapon.installed) {
            restore_native_weapon_records(weapon);
        }

        // The hand's model of that weapon goes with its records.
        if (g_held_weapon_model.owner == weapon.owner) {
            clear_weapon_model(g_held_weapon_model);
        }
    }

    // The grace lasts 30 ticks of play, longer than the outside shop takes to put its borrowed
    // records back (assumed).
    if (suspend) {
        g_external_vendor_grace = 30;
        g_external_vendor_menu = true;
    }

    g_native_vendor_menu = true;
    g_native_vendor_open(vendor);
}

// Marks the game's vendor menu as running this frame, then runs its update. Called by the game in
// place of its update.
void native_vendor_menu_update() {
    g_native_vendor_menu = true;
    g_native_vendor_update();
}

std::string_view registered_weapon_name(int item) {
    const auto* weapon = installed_weapon(item);

    return weapon == nullptr ? std::string_view{} : std::string_view(weapon->name);
}

// The game's pause item name draw and text lookup the hooks chain to.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
WheelDraw g_native_pause_name = nullptr;
using NativeMessage = int (*)(int);
NativeMessage g_native_weapon_message = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Returns the game's text for message `id`, or the mod weapon's name while one is active and `id`
// is one of that item's name messages. Called by the game in place of its lookup.
int native_weapon_message(int id) {
    // Only while a mod weapon's name is pushed (ScopedWeaponName) is any text replaced.
    if (g_active_weapon_name.text != 0) {
        const auto item = static_cast<unsigned>(g_active_weapon_name.item);
        const auto defs = openrac_relocate_level_data(0, g_wheel_item_defs) + item * 0x4C;
        const auto info = OPENRAC_DATA(g_pause_item_info) + item * 0x4C;

        // The item's name messages: +0x46 and +0x48 of its definition, +0x40, +0x42 and +0 of its
        // pause info (assumed).
        if (id == GREF(std::uint16_t, defs + 0x46) || id == GREF(std::uint16_t, defs + 0x48)
            || id == GREF(std::uint16_t, info + 0x40) || id == GREF(std::uint16_t, info + 0x42)
            || id == GREF(int, info)) {
            return static_cast<int>(g_active_weapon_name.text);
        }
    }

    return g_native_weapon_message(id);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Draws the pause menu's item name, with the focused mod weapon's name. Called by the game in place
// of its draw.
int native_pause_draw_name(openrac_gaddr screen) {
    const auto* weapon = selected_pause_weapon();
    // A cell with no mod weapon keeps the game's text.
    const ScopedWeaponName name(weapon == nullptr ? -1 : static_cast<int>(weapon->def.item_id));

    return g_native_pause_name(screen);
}

// Takes every mod weapon's models off and puts back the disc's records and grid cells, and clears
// the vendor and fire state. Run before the game changes level, loads a save or starts a new game,
// so none of it is saved or carried over.
void restore_native_weapon_runtime() {
    clear_weapon_model(g_held_weapon_model);

    // The vendor's models go.
    for (auto& placement : g_vendor_weapon_models) {
        clear_weapon_model(placement);
    }

    // The pause previews go.
    for (auto& placement : g_pause_weapon_models) {
        clear_weapon_model(placement);
    }

    restore_weapon_grid();

    // Each installed weapon gives back the disc's records.
    for (auto& weapon : g_native_weapons) {
        // Only a weapon whose records were written has any to give back.
        if (weapon.owner != nullptr && weapon.installed) {
            restore_native_weapon_records(weapon);
        }
    }

    g_native_vendor_menu = false;
    g_external_vendor_menu = false;
    g_external_vendor_grace = 0;
    g_native_fire_held = g_native_fire_edge = false;
}

// The game's level change, save load and new game calls the hooks chain to.
using NativeShipTransition = void (*)(int);
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
NativeShipTransition g_native_ship_transition = nullptr;
NativeShipTransition g_native_ship_travel = nullptr;
using NativeSaveRestore = void (*)(std::uint32_t);
NativeSaveRestore g_native_save_restore = nullptr;
using NativeNewGame = void (*)();
NativeNewGame g_native_new_game = nullptr;
NativeShipTransition g_native_new_game_plus = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Puts back the game's records, then runs the game's ship transition to `level`.
void native_ship_transition(int level) {
    restore_native_weapon_runtime();
    g_native_ship_transition(level);
}

// Puts back the game's records, then runs the game's ship travel to `level`.
void native_ship_travel(int level) {
    restore_native_weapon_runtime();
    g_native_ship_travel(level);
}

// Puts back the game's records, then runs the game's load of save `slot`.
void native_save_restore(std::uint32_t slot) {
    restore_native_weapon_runtime();
    g_native_save_restore(slot);
}

// Puts back the game's records, then runs the game's new game.
void native_new_game() {
    restore_native_weapon_runtime();
    g_native_new_game();
}

// Puts back the game's records, then runs the game's new game plus in `mode`.
void native_new_game_plus(int mode) {
    restore_native_weapon_runtime();
    g_native_new_game_plus(mode);
}

// Chains the vendor, pause menu, text and level change hooks when a mod registered a weapon. A hook
// the host lacks is left out; the rest stay.
void install_native_weapon_hooks() {
    // With no mod weapon, the game's functions are left alone.
    if (!native_weapons_enabled()) {
        return;
    }

    chain_weapon_wheel_hook("rac1.vendor.open_menu", native_vendor_open, g_native_vendor_open);
    chain_weapon_wheel_hook(
        "rac1.vendor.menu_update", native_vendor_menu_update, g_native_vendor_update
    );
    chain_weapon_wheel_hook(
        "rac1.vendor.build_item_list", native_weapon_vendor_build, g_native_vendor_build
    );
    chain_weapon_wheel_hook(
        "rac1.vendor.initialize_selected", native_vendor_preview, g_native_vendor_preview
    );
    chain_weapon_wheel_hook(
        "rac1.menu.preview.draw_available", native_pause_draw_weapon, g_native_pause_weapon
    );
    chain_weapon_wheel_hook("rac1.text.msg_string", native_weapon_message, g_native_weapon_message);
    chain_weapon_wheel_hook(
        "rac1.menu.item_text.draw", native_pause_draw_name, g_native_pause_name
    );
    chain_weapon_wheel_hook(
        "rac1.menu.preview.draw_selected", native_pause_draw_ammo, g_native_pause_ammo
    );
    chain_weapon_wheel_hook(
        "rac1.ship.init_transition", native_ship_transition, g_native_ship_transition
    );
    chain_weapon_wheel_hook("rac1.ship.travel_to", native_ship_travel, g_native_ship_travel);
    chain_weapon_wheel_hook("rac1.save.restore", native_save_restore, g_native_save_restore);
    chain_weapon_wheel_hook("rac1.save.new_game", native_new_game, g_native_new_game);
    chain_weapon_wheel_hook(
        "rac1.save.new_game_plus", native_new_game_plus, g_native_new_game_plus
    );
}
