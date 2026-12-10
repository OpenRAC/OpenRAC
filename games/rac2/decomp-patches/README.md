# OpenRAC's changes to rac2-decomp

Applied to [rac2-decomp](https://github.com/OpenRAC/rac2-decomp) (`games/rac2/decomp`) by `python3 tools/sources.py apply`; how to change them: [docs/SOURCES.md](../../../docs/SOURCES.md).

<!-- patches:begin -->
<!-- Written by tools/sources.py save; do not edit. -->
| Patch | What |
|---|---|
| [0001-bolt-pickup-limit-of-the-loaded-level.patch](0001-bolt-pickup-limit-of-the-loaded-level.patch) | Under OPENRAC_HOSTGEN, moby_spawn_bolt_pickups and part_spawn_bolt_pickups (both releases) take their bolt pickup limit from openrac_rac2_bolt_pickup_limit(). |
| [0002-ship-paints-18-255-and-Ship-Shack-rows-for-mods.patch](0002-ship-paints-18-255-and-Ship-Shack-rows-for-mods.patch) | Under OPENRAC_HOSTGEN the ship's paint is 8 bits of g_equipment_bits (16-23) where the game reads 5, LoadDiscTableTexture (both releases) keeps the number of a paint from 18 up and reads nothing from the disc for it, and the Ship Shack's list takes the mods' rows (openrac_api vendor_row_add, vendor_paint_color_set): shop_build_vendor_list_by_flags hands its list to openrac_rac2_ship_list_built, UpdateShopMenuInput (each release) calls openrac_rac2_ship_list_step before the cursor moves, and shop_draw_vendor_item_list asks openrac_rac2_ship_row_color for a paint row's icon before the game's colour table. |
<!-- patches:end -->
