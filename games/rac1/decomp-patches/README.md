# OpenRAC's changes to rac1-decomp

Applied to [rac1-decomp](https://github.com/OpenRAC/rac1-decomp) (`games/rac1/decomp`) by `python3 tools/sources.py apply`; how to change them: [docs/SOURCES.md](../../../docs/SOURCES.md).

<!-- patches:begin -->
<!-- Written by tools/sources.py save; do not edit. -->
| Patch | What |
|---|---|
| [0001-mark-interpolated-texture-uploads.patch](0001-mark-interpolated-texture-uploads.patch) | Mark interpolated texture uploads as generated. |
| [0002-keep-an-owned-item-0x24-in-the-hand-outside-the-race.patch](0002-keep-an-owned-item-0x24-in-the-hand-outside-the-race.patch) | apply_hero_item_slot_selection clears a held item 0x24 whenever the game mode is not the race mode (0x16), because the item exists only there and is never owned. |
| [0003-name-level-render-state-directly-in-load-level-textu.patch](0003-name-level-render-state-directly-in-load-level-textu.patch) | Name level_render_state directly under OPENRAC_HOSTGEN in load_level_texture_bank. |
| [0004-name-blarg-s-ribbon-packet-pointer-by-its-level-6-ad.patch](0004-name-blarg-s-ribbon-packet-pointer-by-its-level-6-ad.patch) | Name the packet pointer of func_L06_00216B38 by its level 6 address. |
| [0005-name-each-global-of-via-base-by-its-own-address.patch](0005-name-each-global-of-via-base-by-its-own-address.patch) | Name each global of VIA_BASE by its own address. |
| [0006-pass-the-corners-of-a-box-by-address.patch](0006-pass-the-corners-of-a-box-by-address.patch) | Pass the corners of a box by address in project_graphics_bounds and project_graphics_bounds_float. |
| [0007-add-the-tesla-claw-s-vectors-by-address.patch](0007-add-the-tesla-claw-s-vectors-by-address.patch) | Write one sum of update_tesla_beam with the vectors' addresses. |
| [0008-call-muldi3-by-its-address.patch](0008-call-muldi3-by-its-address.patch) | Call the compiler's __muldi3 by its address in _getPtsDtsFlags. |
| [0009-take-the-fire-s-points-from-the-stack-with-alloca.patch](0009-take-the-fire-s-points-from-the-stack-with-alloca.patch) | Take the three variable-length arrays of draw_fire (Batalia) from the stack with alloca. |
<!-- patches:end -->
