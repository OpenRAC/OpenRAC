# Ratchet & Clank weapons, item ids and ammo panels

Native interface 1.33 adds four experimental Ratchet & Clank (PAL and NTSC-U)
calls for cooperative item id reservation, native ammo panel offsets, and
playable native-backed custom weapons. Their status in the
[table by area](reference/by-area.md#hero) is experimental and they may change.

| Call | When | What |
|---|---|---|
| `rac1_reserve_item_ids(mod, ids, count)` | load | Cooperatively reserve unused native item ids (`0` to `37`), all or nothing |
| `rac1_ammo_panel_offset(mod, handle, x, y)` | play | Move a native ammo panel your mod queued, in HUD reference units |
| `rac1_weapon_register(mod, &weapon)` | load | Register a playable native-backed weapon in extension slot `1` or `36` (`0x24`) |
| `rac1_weapon_grant(mod, item_id)` | play | Give a registered weapon and its initial ammo (keeps ammo if already owned) |

In C++ (`openrac/mod.hpp`), these are `mod.rac1_reserve_item_ids()`,
`mod.rac1_ammo_panel_offset()`, `mod.rac1_weapon_register(def)` and
`mod.rac1_weapon_grant(item_id)`. A port before 1.33, or an unsupported game,
answers `OPENRAC_HOOK_UNKNOWN`.

## Native-backed custom weapons

Your mod supplies an `openrac_rac1_weapon` and a `fire` callback; OpenRAC wires the weapon into the game's systems:

- **Menus:** enrolled in the **Quick Select ring** and the **pause Weapons grid**, using your `display_name` and icon.
- **Vendor:** the Gadgetron vendor and PDA sell its ammo using `ammo_price` and `capacity`, and sell the weapon at `weapon_price` when `weapon_price > 0` and there is room in the vendor's 16-row native list.
- **Presentation and models:** a retail `presentation` weapon supplies stock hand animation, pose, name fallback and default art. Optional mod-relative `.glb` meshes replace the held model and 3D weapon and ammo previews in the vendor and pause menus.
- **Firing, ammo and HUD:** while held in play, OpenRAC intercepts Circle on pad 0, enforces `repeat_fire` and `cooldown_ticks`, calls `fire`, deducts `ammo_per_shot` when `fire` returns non-zero, and shows the native ammo HUD (2.5 seconds: 125 ticks on PAL, 150 ticks on NTSC-U).

### Worked example (C)

```c
#include <string.h>
#include "openrac/openrac_mod.h"

static const openrac_api* s_api;
static openrac_mod* s_mod;

static int fire_blaster_plus(void* user, uint32_t item_id) {
    (void)user; (void)item_id;
    return 1; /* Spawn your projectile or effect here; non-zero on success. */
}

static void on_tick(void* user) {
    (void)user;
    /* During play: s_api->rac1_weapon_grant(s_mod, 36); */
}

OPENRAC_MOD_DEFINE("example-weapon", "0.1.0")

OPENRAC_MOD_EXPORT int openrac_mod_load(const openrac_api* api, openrac_mod* mod) {
    if (strcmp(api->game, "rac1") != 0 || api->api_minor < 33) {
        api->fail(mod, "requires Ratchet & Clank and mod interface 1.33+");
        return 1;
    }
    s_api = api; s_mod = mod;

    openrac_rac1_weapon def;
    memset(&def, 0, sizeof def);
    def.size = sizeof def;
    def.item_id = 36;           /* extension slot 1 or 36 */
    def.presentation = 11;      /* retail weapon id for hand pose and default art */
    def.capacity = 100;
    def.initial_ammo = 50;
    def.ammo_per_shot = 1;
    def.ammo_price = 5;
    def.weapon_price = 2500;
    def.cooldown_ticks = 12;
    def.repeat_fire = 1;        /* 0: once per press, 1: while held */
    def.weapon_mesh_scale = 1.0f;
    def.weapon_mesh = "models/blaster_plus.glb";
    def.display_name = "Blaster Plus";
    def.fire = fire_blaster_plus;

    const int rc = api->rac1_weapon_register(mod, &def);
    if (rc != OPENRAC_HOOK_OK) {
        api->fail(mod, rc == OPENRAC_HOOK_REFUSED ? "slot 36 taken" : "register failed");
        return 1;
    }
    api->on_frame(mod, on_tick, NULL);
    return 0;
}
```

### Fields and limits of `openrac_rac1_weapon`

Zero-fill the struct and set `size = sizeof(openrac_rac1_weapon)`. The port
copies the definition and strings during registration; any out-of-range field
returns `OPENRAC_HOOK_UNKNOWN`.

| Field | Range / rules |
|---|---|
| `item_id` | `1` or `36` only. Registration reserves this id for your mod. |
| `presentation` | One of the 15 stock Quick Select weapon ids: `9`, `10`, `11`, `13`, `14`, `15`, `16`, `17`, `18`, `19`, `20`, `21`, `23`, `24`, `25`. |
| `icon` | `0` to `65535`. `0` keeps the presentation weapon's icon. |
| `hud_icon` | Optional. `0` to `65535` for the in-play ammo box; `0` uses `icon`. |
| `capacity` | `0` to `999`. `0` means unlimited ammo. |
| `initial_ammo` | `0` to `capacity`. |
| `ammo_per_shot` | `0` to `capacity`. At least `1` when `capacity > 0`, unless `OPENRAC_RAC1_WEAPON_EXTERNAL_AMMO` is set. |
| `ammo_price` | `0` to `65535`. At least `1` when `capacity > 0`, and `0` when `capacity == 0`. |
| `weapon_price` | `0` to `9999999`. Set `0` if your mod grants the weapon instead of selling it at the vendor. |
| `cooldown_ticks` | Game ticks between shots. |
| `repeat_fire` | `0` (once per press) or `1` (fires repeatedly while Circle is held). |
| `flags` | Combination of the `OPENRAC_RAC1_WEAPON_*` flags below, or `0`. |
| `weapon_mesh_scale` | Finite and `>= 0`. `0` uses `1.0f`. |
| `weapon_preview_scale` | Finite and `>= 0`. Optional pause 3D preview scale (`0` falls back to `weapon_mesh_scale`). |
| `weapon_preview_z` | Finite local Z offset for the pause 3D preview. |
| `weapon_preview_rotation[3]` | Optional finite local X, Y, Z rotations in radians for the pause 3D preview (applied X, then Y, then Z). |
| `weapon_mesh`, `ammo_mesh` | Optional mod-relative `.glb` paths (forward slashes, inside the mod folder). |
| `display_name` | Optional label for Quick Select and pause Weapons: up to 40 printable ASCII characters (32 to 126), no `%`. |
| `fire`, `user` | `fire` is required; runs on the game thread and returns non-zero when a shot was made. `user` is passed back to `fire`. |

### Flags

- `OPENRAC_RAC1_WEAPON_NO_HELD_MODEL` (`4`): hides the native held model while held (pause preview stays available), for mods drawing their own held prop ([props](props.md)) or an empty-handed pose.
- `OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP` (`1`): keeps the weapon out of the native vendor list and preview hooks so your mod can run its own shop handling.
- `OPENRAC_RAC1_WEAPON_EXTERNAL_AMMO` (`2`): skips the port's ammo check and deduction so `fire` validates and spends ammo directly.

### Granting a weapon in play

Call `rac1_weapon_grant(mod, item_id)` during `OPENRAC_PLAY_PLAYING`. If not yet owned, OpenRAC marks it owned and acquired and sets ammo to `initial_ammo`; if already owned, current ammo is preserved.

## How players page through extra weapons

When a player owns more weapons than fit on one page of the retail menus, OpenRAC splits them across pages:

- **Quick Select ring** (hold Triangle): press **R1** to flip to the next page of overflow weapons (the press is consumed so it does not turn the ring).
- **Pause Weapons grid**: press **R2** to flip to the next page (start menus already use R1).

This paging is a first solution and is not final. It may change (in particular, a clearer on-screen indicator), and the same idea is meant to be extended later to gadgets and to other games so mods do not each invent their own. Do not depend on the exact paging buttons in your mod.

## Reserving native item ids

To use unused native item ids directly without `rac1_weapon_register`:

- Valid ids are `0` to `37`, with `count` from `1` to `38`. Check that requested ids are unused on every disc your mod supports.
- All or nothing: if another mod holds any id in `ids`, the call returns `OPENRAC_HOOK_REFUSED` and reserves nothing; stop loading before writing item state.
- Cooperative ownership between mods only: it does not change item definitions, menus or save format, and releases on load failure or mod unload.

## Moving native ammo panels

Translates a queued native ammo panel's caps, icon and text together without changing its width or guest record:

- Call on the game thread during `OPENRAC_PLAY_PLAYING`. `handle` must be `>= 0`; `x` and `y` are `-512` to `512` in HUD reference units.
- Pass `0, 0` to clear an offset before removing the panel. Re-register if the queue handle changes.
- At most 13 active offsets across mods; all clear on level load or mod unload.

## Return values

| Status | Value | When it happens |
|---|---|---|
| `OPENRAC_HOOK_OK` | `0` | Success. |
| `OPENRAC_HOOK_UNKNOWN` | `-1` | Port before 1.33, unsupported game or disc (not RAC1 PAL or NTSC-U for weapon registration), wrong phase (outside load for reserve/register, outside `OPENRAC_PLAY_PLAYING` for grant or non-zero panel offset), null pointer, or any field out of range. |
| `OPENRAC_HOOK_FULL` | `-5` | `rac1_ammo_panel_offset` already has 13 active offsets. |
| `OPENRAC_HOOK_REFUSED` | `-6` | Conflict with another mod's ownership: an item id already reserved, a weapon slot already registered, a panel handle owned by another mod, or `rac1_weapon_grant` for an id your mod did not register. |
