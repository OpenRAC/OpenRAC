# OpenRAC's changes to rac1-decomp

Applied to [rac1-decomp](https://github.com/OpenRAC/rac1-decomp) (`games/rac1/decomp`) by `python3 tools/sources.py apply`; how to change them: [docs/SOURCES.md](../../../docs/SOURCES.md).

<!-- patches:begin -->
<!-- Written by tools/sources.py save; do not edit. -->
| Patch | What |
|---|---|
| [0001-space-transition-globals.patch](0001-space-transition-globals.patch) | Name current_vu_chain and space_load_in_progress directly under OPENRAC_HOSTGEN. |
| [0002-mark-interpolated-texture-uploads.patch](0002-mark-interpolated-texture-uploads.patch) | Mark interpolated texture uploads as generated. |
| [0003-keep-an-owned-item-0x24-in-the-hand-outside-the-race.patch](0003-keep-an-owned-item-0x24-in-the-hand-outside-the-race.patch) | apply_hero_item_slot_selection clears a held item 0x24 whenever the game mode is not the race mode (0x16), because the item exists only there and is never owned. |
| [0004-name-level-render-state-directly-in-load-level-textu.patch](0004-name-level-render-state-directly-in-load-level-textu.patch) | Name level_render_state directly under OPENRAC_HOSTGEN in load_level_texture_bank. |
| [0005-name-blarg-s-ribbon-packet-pointer-by-its-level-6-ad.patch](0005-name-blarg-s-ribbon-packet-pointer-by-its-level-6-ad.patch) | Name the packet pointer of func_L06_00216B38 by its level 6 address. |
<!-- patches:end -->
