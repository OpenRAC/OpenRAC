# Effects: overlay blends, camera shake and particles (interface 1.33)

Native interface 1.33 adds experimental visual and camera calls for overlay
blends, the game's camera shake, and native particles and particle textures.
All are marked experimental in the [table by area](reference/by-area.md). Check
`api->api_minor >= 33` in C, or the matching `mod.has_*()` helper in C++,
before calling them; a port or game without a call answers `OPENRAC_HOOK_UNKNOWN`.

## Overlay blends

Overlay callbacks (`on_overlay`, `on_overlay_phases`) default to straight alpha
blending. `openrac_overlay.set_blend` switches to additive (glows, flashes) or
subtractive (darkening, shadows, colour removal) blending.

- C: `overlay->set_blend(overlay->context, blend)` (check `overlay->size >= offsetof(openrac_overlay, set_blend) + sizeof(overlay->set_blend)` and `overlay->set_blend != NULL`)
- C++: `openrac::overlay_has_set_blend(overlay)`, `openrac::overlay_set_blend(overlay, blend)`

| Blend | Value | Formula (`src` colour, `a` alpha, `dst` frame) |
|---|---|---|
| `OPENRAC_OVERLAY_BLEND_ALPHA` | `0` | `src * a + dst * (1 - a)` (default) |
| `OPENRAC_OVERLAY_BLEND_ADD` | `1` | `dst + src * a` |
| `OPENRAC_OVERLAY_BLEND_SUBTRACT` | `2` | `dst - src * a` (8-bit frames hold channels at 0..full; HDR float colour is not held at 0) |

- Applies to subsequent `rect` and `text` calls (and `image` / `image_quad` from interface 1.41) until the next `set_blend`.
- Each mod's callback starts in `OPENRAC_OVERLAY_BLEND_ALPHA`. All three blends preserve the frame's alpha channel.
- An unsupported value returns `0` (`false` in C++) and leaves the previous blend unchanged.

```cpp
mod.on_overlay([](void*, const openrac_overlay* ov) {  // during load
    if (openrac::overlay_has_set_blend(ov)) {
        openrac::overlay_set_blend(ov, OPENRAC_OVERLAY_BLEND_ADD);
        ov->rect(ov->context, 200.0f, 180.0f, 112.0f, 88.0f, OPENRAC_RGBA(255, 180, 60, 96));
        openrac::overlay_set_blend(ov, OPENRAC_OVERLAY_BLEND_ALPHA);
    }
});
```

Games: `rac1` yes, `rac2` yes, `rac3` yes.

## Camera shake

Triggers the game's own level-camera shake (as used for landings and explosions)
without taking over the camera with `camera_set`.

- C: `api->camera_shake(mod, channel, amplitude, frames)`
- C++: `mod.has_camera_shake()`, `mod.camera_shake(channel, amplitude, frames)`

- `channel`: `0` shakes along the camera's up row; `1` shakes along its forward row.
- `amplitude`: finite `0.0f` to `1.0f` (Ratchet & Clank uses about `0.1f` for a light jolt and `0.15f` for a landing).
- `frames`: `0` to `OPENRAC_CAMERA_SHAKE_FRAMES_MAX` (`600`) game ticks; `0` stops the channel.
- Replaces any active shake on that channel; the game decays it itself. The countdown runs only during play (pauses for cutscenes and movies) and ends with the level. Out-of-range arguments or calls outside a level return `OPENRAC_HOOK_UNKNOWN`.

```cpp
if (mod.has_camera_shake()) {
    mod.camera_shake(0, 0.15f, 15);  // landing-sized vertical jolt
}
```

Games: `rac1` yes (PAL and NTSC-U), `rac2` no, `rac3` no.

## The game's particles and textures

Spawns native particle effects so they move, fade, sort and cull like the game's
own, and optionally registers custom 32 by 32 textures for them.

- C: `api->particle_spawn_ex(mod, &spawn)`, `api->particle_texture_register(mod, &texture)`
- C++: `mod.has_particle_spawn_ex()`, `mod.particle_spawn_ex(spawn)`, `mod.has_particle_texture_register()`, `mod.particle_texture_register(indices, clut)`

| Rule / field | Limit |
|---|---|
| Phase | Requires a level in play (`OPENRAC_PLAY_PLAYING`). |
| `openrac_particle_spawn` | Zero-fill and set `size = sizeof(openrac_particle_spawn)`. `kind`: `OPENRAC_PARTICLE_SMOKE` (`0`), `OPENRAC_PARTICLE_BURST` (`1`), `OPENRAC_PARTICLE_SPARK` (`2`). Every field is validated even if unused by a kind. |
| Spawn ranges | Finite `position` and `velocity`; `particle_size` in `(0, OPENRAC_PARTICLE_SIZE_MAX]` (`2000000.0f`); `life_ticks` `1` to `OPENRAC_PARTICLE_LIFE_MAX` (`600`); `flags` `0` or `OPENRAC_PARTICLE_CHILDREN` (`0x1`); `texture` and `blend` `-1` (default) or `0` to `OPENRAC_PARTICLE_BYTE_MAX` (`255`); `rot` in `[-OPENRAC_PARTICLE_ROT_MAX, OPENRAC_PARTICLE_ROT_MAX]` (`-1.0f` to `1.0f`). |
| `openrac_particle_texture` | `32` by `32` (`OPENRAC_PARTICLE_TEXTURE_SIDE`) 8-bit indices (`1024` bytes) and `1024`-byte palette (256 RGBA colours in 16 by 16 CSM1 layout). Returns an id `128` to `255` (`OPENRAC_PARTICLE_TEXTURE_FIRST` to `+ COUNT - 1`); identical content returns the same id; lasts for the run. |
| Errors | `OPENRAC_HOOK_FULL` (`-5`) if the particle pool or all 128 custom texture ids are full (nothing is created; try again later); `OPENRAC_HOOK_UNKNOWN` on invalid arguments. |

```cpp
if (mod.has_particle_spawn_ex()) {
    openrac_particle_spawn s{};
    s.kind = OPENRAC_PARTICLE_SPARK;
    s.position[0] = x; s.position[1] = y; s.position[2] = z;
    s.velocity[2] = 0.2f;
    s.particle_size = 0.5f;
    s.life_ticks = 30;
    s.color = 0x80FFFFFFu;
    s.color_end = 0x00FF8020u;
    s.texture = -1;
    s.blend = -1;
    const int rc = mod.particle_spawn_ex(s);
    if (rc == OPENRAC_HOOK_FULL) {
        // Particle pool is full this tick.
    }
}
```

Games: `rac1` yes, `rac2` part, `rac3` part.

## See also

- [hooks.md](hooks.md#moving-the-hero-yourself-interface-112): skinned props (`prop_set_skin`) and moby mesh overrides (`model_create`, `moby_model_*`).
- [views.md](views.md#gameplay-camera-visibility): bypassing baked gameplay camera visibility (`camera_visibility_bypass`).
