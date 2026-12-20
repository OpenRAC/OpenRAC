// Generated from sdk/bindings/rac2.json by sdk/tools/gen_binding.py. Do not edit.
// SPDX-License-Identifier: MIT
//
// rac2's hook points as C++ types, for the SDK's C++ layer (openrac/mod.hpp, docs/port/MODS.md):
// each one's permanent id, its name and signature as openrac_api.hook takes them, and the type of a
// function of it. mod.hook<...>() asks for a hook point by its id. The same types by id are in
// openrac::rac2::hooks (rac2.player.take_damage: hooks::player::take_damage).
#pragma once

#include <cstdint>

namespace openrac::rac2 {

// Takes a hit's points from the hero's health (the hero at 0x189E20 on NTSC-U, health at +0x24CC), after the armour's scale; the hero's state machine calls it for each hit.
struct Hero_TakeDamage {
    static constexpr const char* id = "rac2.player.take_damage";
    static constexpr const char* name = "Hero_TakeDamage";
    static constexpr const char* signature = "void(i32)";
    using fn = void (*)(int32_t);
};

// The pending hit for a moby from the hit ring (the damage, f32 at +0x2C; its source at +0x38), or 0: what an enemy's damage path reads.
struct Moby_GetHitMessage {
    static constexpr const char* id = "rac2.combat.get_hit";
    static constexpr const char* name = "Moby_GetHitMessage";
    static constexpr const char* signature = "u32(u32,u32,i32)";
    using fn = uint32_t (*)(uint32_t, uint32_t, int32_t);
};

// Posts a hit to moby victim from request (a game address: +0x00 the place, +0x10 the attacker, +0x14 the weapon or attack mask, +0x1C the damage, f32), into the hit ring Moby_GetHitMessage reads (0x1BF200, 64 entries of 0x40 bytes); a weaker hit on a moby with one pending only adds its mask. The weapons' shots, explosions and the tethers call it, each with the damage of its weapon's version. A replacement can change the request's damage for the call (the caller may post the same request to other victims: put it back after).
struct Moby_PostHit {
    static constexpr const char* id = "rac2.combat.post_hit";
    static constexpr const char* name = "Moby_PostHit";
    static constexpr const char* signature = "void(u32,u32)";
    using fn = void (*)(uint32_t, uint32_t);
};

// Takes rounds of a weapon's ammo (item -1: the one in hand); a weapon with no capacity has endless ammo. Rac1's TakeAmmo.
struct Weapon_TakeAmmo {
    static constexpr const char* id = "rac2.weapon.take_ammo";
    static constexpr const char* name = "Weapon_TakeAmmo";
    static constexpr const char* signature = "i32(i32,i32)";
    using fn = int32_t (*)(int32_t, int32_t);
};

// A moby's death recorded: its experience, the bestiary and its bolt drop (the moby's s16 at +0xB4); crates call it too.
struct Moby_RecordDeath {
    static constexpr const char* id = "rac2.moby.record_death";
    static constexpr const char* name = "Moby_RecordDeath";
    static constexpr const char* signature = "void(u32,i32,i32)";
    using fn = void (*)(uint32_t, int32_t, int32_t);
};

// Loads a level (new, or resumed after a death); it calls the gameplay file's loader.
struct Level_Load {
    static constexpr const char* id = "rac2.level.load";
    static constexpr const char* name = "Level_Load";
    static constexpr const char* signature = "i32(i32,i32)";
    using fn = int32_t (*)(int32_t, int32_t);
};

// Eases the hero's speed (+0x1B4) toward his target speed (+0x1B0) each tick, at up when speeding up and down when slowing; rac1's approach_speed.
struct Hero_ApproachSpeed {
    static constexpr const char* id = "rac2.player.approach_speed";
    static constexpr const char* name = "Hero_ApproachSpeed";
    static constexpr const char* signature = "void(f32,f32)";
    using fn = void (*)(float, float);
};

// Adds the nanotech levels' steps of health to *count; the recount of the most health each tick adds the boosts after it (the HUD's experience bar calls it too, ignoring count).
struct Hero_NanotechSteps {
    static constexpr const char* id = "rac2.player.nanotech_steps";
    static constexpr const char* name = "Hero_NanotechSteps";
    static constexpr const char* signature = "i32(u32,u32,u32)";
    using fn = int32_t (*)(uint32_t, uint32_t, uint32_t);
};

// Gives the player item id (GiveInventoryItem): nothing when it is owned already; else sets its owned and new bytes, its starting ammo, adds it to the vendor's list and the quick select. The NPCs, pickups, arena prizes, the vendor's purchases and the start's items go through it; a few places set the owned bytes themselves (Endako's packs and Grindboots, Aranos Prison's Qwark Statuette). Rac1's GiveItem.
struct Item_Give {
    static constexpr const char* id = "rac2.item.give";
    static constexpr const char* name = "Item_Give";
    static constexpr const char* signature = "void(i32)";
    using fn = void (*)(int32_t);
};

// Puts item id in the hero's hand, or on him for the boots, helmets and packs (by the state of its record in the item table): a request his update carries out; 1 when one was made. Most givers call it right after Item_Give with the same id (Todano's Sheepinator, the Tractor Beam, the Thermanator, the Swingshot, the Mapper, ...), the vendor after a purchase; a mod that gives another item in a giver's place hands it this one's too.
struct Item_Equip {
    static constexpr const char* id = "rac2.item.equip";
    static constexpr const char* name = "Item_Equip";
    static constexpr const char* signature = "i32(i32)";
    using fn = int32_t (*)(int32_t);
};

// Steps weapon id to its next version by experience: its record (g_itemEquippedSlot) moves to the next row (+0x4A), its experience is kept at least the step's (+0x6C << 5), and its ammo filled to the new row's (+0x8E); nothing at its last row. The hero's experience check (func_L00_002D5EB8) calls it each tick a weapon's experience reaches its step, challenge mode's rows only past func_00288D58. A replacement that does not call the original blocks the step.
struct Weapon_LevelUp {
    static constexpr const char* id = "rac2.weapon.level_up";
    static constexpr const char* name = "Weapon_LevelUp";
    static constexpr const char* signature = "void(i32)";
    using fn = void (*)(int32_t);
};

// The vendor's Mega purchase of item id: its record moves two rows on (one for the two-version weapons 12, 14, 17, 18 and 53) and its experience is cleared; 1 when it moved, 0 at its last row. The vendor calls it after a purchase of an upgrade entry (Vendor_BuildList's +0x14 set) and its price is paid; a replacement can carry out an upgrade of its own and return 1.
struct Item_Upgrade {
    static constexpr const char* id = "rac2.item.upgrade";
    static constexpr const char* name = "Item_Upgrade";
    static constexpr const char* signature = "i32(i32)";
    using fn = int32_t (*)(int32_t);
};

// Fills the vendor's list (g_vendorUi +0x140, 64 entries of 0x18 bytes: i32 item, kind (1 ammo), class (the preview model), price text, marked, upgrade; the count at +0x740): the weapons for sale, their ammo and, in challenge mode, their Mega upgrades. The vendor calls it as it opens and after each purchase. A replacement can add entries after the original's.
struct Vendor_BuildList {
    static constexpr const char* id = "rac2.vendor.build_list";
    static constexpr const char* name = "Vendor_BuildList";
    static constexpr const char* signature = "void(i32)";
    using fn = void (*)(int32_t);
};

// The price in bolts of the vendor entry under the cursor (g_vendorUi +0x80): an upgrade entry's from the row it moves to, a weapon's from its record (+0x80), 0 for ammo (priced per round). The vendor's dialog and its purchase both ask it, so a replacement prices an entry everywhere it shows.
struct Vendor_Price {
    static constexpr const char* id = "rac2.vendor.price";
    static constexpr const char* name = "Vendor_Price";
    static constexpr const char* signature = "i32()";
    using fn = int32_t (*)();
};

// Writes item id's colours to three u32 the caller has (game addresses): the two of its experience bar and tint, its version's colour (0x00BBGGRR in the low bytes, from D_001ADAF8 or D_001ADB08 by version) that its icon and name are drawn in. The quick select (func_0033FB98) and the weapons screen's grid (func_00337210) call it for each item they show; a replacement can call the original and write its own.
struct Item_Colors {
    static constexpr const char* id = "rac2.item.colors";
    static constexpr const char* name = "Item_Colors";
    static constexpr const char* signature = "void(i32,u32,u32,u32)";
    using fn = void (*)(int32_t, uint32_t, uint32_t, uint32_t);
};

// Draws the vendor's list (g_vendorUi +0x140, the entries Vendor_BuildList made): for each of the rows -5 to +6 around the cursor (+0x80) that is in the list (under the count, +0x740), in that order, its item's icon in Item_VersionColor's colour (an upgrade entry, +0x14 set, in its kind 2, the Mega gold), then its label. A replacement can call the original and know which entry each Item_VersionColor call is for.
struct Vendor_DrawList {
    static constexpr const char* id = "rac2.vendor.draw_list";
    static constexpr const char* name = "Vendor_DrawList";
    static constexpr const char* signature = "void()";
    using fn = void (*)();
};

// The colour of an item version kind (0x00BBGGRR in the low bytes; 2 the Mega gold): the vendor's list (Vendor_DrawList) asks it for each icon it draws. A replacement can return its own.
struct Item_VersionColor {
    static constexpr const char* id = "rac2.item.version_color";
    static constexpr const char* name = "Item_VersionColor";
    static constexpr const char* signature = "u32(i32)";
    using fn = uint32_t (*)(int32_t);
};

// The game's text of an id: the address of its string in game memory, which every label, name and description the game prints asks (the vendor's list its upgrade entries' label, 0x325F, "Mega"; its dialog the item's name). Under the port's own texts (host/options.c). For a text of its own a replacement writes into one of the port's eight slots, 96 bytes each with the ending 0, which this lookup gives for ids 0x7F10 to 0x7F17 (call the game function by name, not the original), and returns that address. A replacement that calls the original gets the game's.
struct Text_ById {
    static constexpr const char* id = "rac2.text.by_id";
    static constexpr const char* name = "Text_ById";
    static constexpr const char* signature = "i32(i32)";
    using fn = int32_t (*)(int32_t);
};

// Puts a level on the ship's map (MarkLevelAvailable): its byte at 0x1A7BC8 and its place in the map's order (0x139948, on NTSC-U v1.01). Coordinate sellers, story scenes and ship challenges call it, and every level load calls it for the level loaded. Rac1's UnlockPlanet.
struct Planet_Unlock {
    static constexpr const char* id = "rac2.planet.unlock";
    static constexpr const char* name = "Planet_Unlock";
    static constexpr const char* signature = "void(i32)";
    using fn = void (*)(int32_t);
};

// Oozla's Dynamo pickup outside the Megacorp store (class 2709): plays its scene and gives item 36; tests item 36's owned byte.
struct Moby_DynamoPickup_Update {
    static constexpr const char* id = "rac2.moby.dynamo_pickup.update";
    static constexpr const char* name = "Moby_DynamoPickup_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Oozla's Megacorp scientist (class 2766): sells the Tractor Beam (item 46) for its record's price; tests item 46's owned byte.
struct Moby_TractorBeamSeller_Update {
    static constexpr const char* id = "rac2.moby.tractor_beam_seller.update";
    static constexpr const char* name = "Moby_TractorBeamSeller_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Oozla's Box Breaker pickup (class 4688): removes itself while item 50 is owned, else gives it.
struct Moby_BoxBreakerPickup_Update {
    static constexpr const char* id = "rac2.moby.box_breaker_pickup.update";
    static constexpr const char* name = "Moby_BoxBreakerPickup_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Barlow's inventor (class 3390): sells the Thermanator (item 39); tests item 39's owned byte.
struct Moby_ThermanatorSeller_Update {
    static constexpr const char* id = "rac2.moby.thermanator_seller.update";
    static constexpr const char* name = "Moby_ThermanatorSeller_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Barlow's level start: with item 39 owned and the area's story byte (+0x12 of 0x1395B8) clear, starts the hero in the Thermanator's area.
struct Moby_ThermanatorArea_Update {
    static constexpr const char* id = "rac2.moby.thermanator_area.update";
    static constexpr const char* name = "Moby_ThermanatorArea_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Endako's level start: with item 13 owned and the area's story byte (+0x0D of 0x1395B8) clear, starts the hero in the Swingshot's area.
struct Moby_SwingshotArea_Update {
    static constexpr const char* id = "rac2.moby.swingshot_area.update";
    static constexpr const char* name = "Moby_SwingshotArea_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Tabora's Glider (class 3675): after its scene gives item 21; tests item 21's owned byte.
struct Moby_GliderPickup_Update {
    static constexpr const char* id = "rac2.moby.glider_pickup.update";
    static constexpr const char* name = "Moby_GliderPickup_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Joba's shady salesman (class 3733): sells the Levitator (item 8); tests item 8's owned byte.
struct Moby_LevitatorSeller_Update {
    static constexpr const char* id = "rac2.moby.levitator_seller.update";
    static constexpr const char* name = "Moby_LevitatorSeller_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Joba's hoverbike race rider (class 2940): after the race's scene gives the Charge Boots (item 54) while they are not owned.
struct Moby_ChargeBootsRider_Update {
    static constexpr const char* id = "rac2.moby.charge_boots_rider.update";
    static constexpr const char* name = "Moby_ChargeBootsRider_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// The hoverbike race's controller of Barlow and Joba (class 3004): on Joba gives the Charge Boots (item 54) while they are not owned; on Barlow puts Feltzin on the map.
struct Moby_RaceController_Update {
    static constexpr const char* id = "rac2.moby.race_controller.update";
    static constexpr const char* name = "Moby_RaceController_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Damosel's return from the Giant Clank battle (class 3841): gives the Mapper (item 5) while it is not owned.
struct Moby_MapperReturn_Update {
    static constexpr const char* id = "rac2.moby.mapper_return.update";
    static constexpr const char* name = "Moby_MapperReturn_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Damosel's Hypnomatic maker (class 4754): with the three parts sells the Hypnomatic (item 55); tests item 55's owned byte.
struct Moby_HypnomaticMaker_Update {
    static constexpr const char* id = "rac2.moby.hypnomatic_maker.update";
    static constexpr const char* name = "Moby_HypnomaticMaker_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// The nanotech orb's update (class 0x326, the orb in a nanotech crate): flies its pieces to the hero, who gains health as each lands (+0x24CC of the hero, at most his max health), 1 a piece or 4 for the special orb. Rac1's nanotech_ball update.
struct Moby_NanotechBall_Update {
    static constexpr const char* id = "rac2.moby.nanotech_ball.update";
    static constexpr const char* name = "Moby_NanotechBall_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Spawns a burst of bolt coins from moby (moby_spawn_bolt_pickups in the executable and its copy in every level's code, part_spawn_bolt_pickups: one hook point): rolls an amount from low to high (doubled under the bolt multiplier, scaled by how fast the level's bolts are being earned), splits it into the biggest coins that fit (1, 5, 20, 50, 100, 500 and 1000, classes 0x0D to 0x13) and makes each with Bolt_SpawnPickup. flags 0 spawns nothing, 2 flies the coins to the hero, 8 makes at most maximum coins (the rest goes to the word at 0x1A7A14), 32 leaves them out of the level's bolt score; surface is a path the coins land on (-1 none), height a lift of the spawn point. Every drop comes here: Moby_RecordDeath's (enemies and crates; in a level its copy calls the level copy) and the levels' scripted bursts (part_spawn_scaled_bolts and its callers). A replacement can change low and high, or make the coins itself.
struct Bolt_SpawnPickups {
    static constexpr const char* id = "rac2.bolt.spawn_pickups";
    static constexpr const char* name = "Bolt_SpawnPickups";
    static constexpr const char* signature = "void(u32,i32,i32,i32,i32,i32,f32)";
    using fn = void (*)(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, float);
};

// Makes one bolt coin worth value (1, 5, 20, 50, 100, 500 or 1000: classes 0x0D to 0x13; another value makes a 1) at position with velocity (game addresses of four floats each), from source (the moby it came from); counted (the byte at +0x40 of the coin's vars) says whether the level's bolt score counts it, flags 2 flies it to the hero. Returns the coin's moby, or 0: none when the pool is full, or when position is 64 units or more from the game's reference point, where the value goes to the word at 0x1A7A14 instead. Bolt_SpawnPickups calls it for each coin, and two level mobys directly (Endako's func_L03_00383FE8, Maktar's func_L02_003E7370). A replacement sees each coin and the moby made (to mark it, with openrac_api.moby_material for one), and can make another or none.
struct Bolt_SpawnPickup {
    static constexpr const char* id = "rac2.bolt.spawn_pickup";
    static constexpr const char* name = "Bolt_SpawnPickup";
    static constexpr const char* signature = "u32(u32,u32,u32,u32,i32,i32)";
    using fn = uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t, int32_t, int32_t);
};

// A bolt coin collected (CollectBolts): adds its class's value (classes 0x0D to 0x13: 1, 5, 20, 50, 100, 500, 1000; 1 for another) to the player's bolts (0x1A79F8) and, for a counted coin, to the level's bolt score, then throws its sparks. The coin's update (func_00300F58) calls it as the coin reaches the hero, the moby still alive, and reads no result. A replacement can change what a coin is worth: call the original and add more with openrac_api.bolts (a coin it marked worth five times: four times what the original added), or not call it.
struct Bolt_Collect {
    static constexpr const char* id = "rac2.bolt.collect";
    static constexpr const char* name = "Bolt_Collect";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// The bolts an arena challenge pays (moby_compute_scaled_entry_value, Maktar's and Joba's arena: one function in both levels): the challenge record's prize (+0xC of its entry in the level's challenge table), times 0.3 for each time it was won before, kept between 500 and the prize, ten times that in challenge mode. The arena's menu prints it and the win adds it to the bolts (and keeps it for the results screen), so a replacement changes a prize everywhere it shows.
struct Arena_Prize {
    static constexpr const char* id = "rac2.arena.prize";
    static constexpr const char* name = "Arena_Prize";
    static constexpr const char* signature = "i32(i32)";
    using fn = int32_t (*)(int32_t);
};

// Fills the armour vendor's list (the vendor in mode 3: a Megacorp Vendor whose pvars +0x94 is 2): g_vendorUi +0x140, 12-byte rows {i32 icon (0xEA92 + armour, a HUD icon id), i32 price (bolts), i32 armour (0 to 4: the armour the row sells, whose item record names it and whose pack the preview loads)}, the count at +0x740 (up to 128): each armour above the one worn (s16 at the save block +0x20) that its planet unlocked (g_game_flag_table[0x8D] bit, or the extras of a finished game), icon 0xEA92 + armour, price 0, 25000, 100000, 250000 or 1000000. With Carbonox (4) worn it lists nothing. The vendor calls it as it opens. A replacement can add rows after the original's; a row's armour must stay 0 to 4 (the preview, the name, the description table and the close index by it). The armour vendors are on Dobbo, Boldan, Snivelak and Grelbin.
struct ArmorVendor_BuildList {
    static constexpr const char* id = "rac2.armor_vendor.build_list";
    static constexpr const char* name = "ArmorVendor_BuildList";
    static constexpr const char* signature = "void()";
    using fn = void (*)();
};

// The armour vendor's purchase dialog, once a frame while it is up (shop_dispatch_purchase_confirm, mode 3; every level's copy). answer: the address of its i32 answer (1 yes); the second word the dispatcher passes (the answer's neighbour) is not read. Its state is g_vendorUi +0x84: 1 opens it (too few bolts for the row's price: refused, state 2), 2 waits for Cross (answer 1) or Triangle (answer 0), then 3 decides: answer 1, the bolts at least the price and the armour worn not 4: pays the row's price, plays the purchase sound and message and closes the menu, which then wears the row's armour (shop_close_sub_menu); otherwise the refusal or nothing, state 0. The row is the one under the cursor (+0x80). A replacement can buy a row of its own at state 3 (pay, then set the answer to 0 so that the original closes the dialog as a refusal does) and call the original for the game's rows.
struct ArmorVendor_Buy {
    static constexpr const char* id = "rac2.armor_vendor.buy";
    static constexpr const char* name = "ArmorVendor_Buy";
    static constexpr const char* signature = "void(u32,u32)";
    using fn = void (*)(uint32_t, uint32_t);
};

// Sets up the vendor's preview of the row under the cursor (PrepareVendorSelectionPreview), in every mode, as the cursor moves and the menu opens: the armour vendor's (mode 3) loads the row's armour over Ratchet's class 0 when it is not the one loaded and makes the preview objects (g_vendorUi +0x2C, the count at +0x34, 0x100-byte mobys outside the level's list: class 0, Ratchet in that armour, then 1290 and 2675 for its extra pieces), turned to the camera, and shows the armour's description; the weapon vendor's, the weapon's model or picture. A replacement can call the original and then change the message or the objects' look (moby_material_class with OPENRAC_MODEL_MENU).
struct Vendor_Preview {
    static constexpr const char* id = "rac2.vendor.preview";
    static constexpr const char* name = "Vendor_Preview";
    static constexpr const char* signature = "void()";
    using fn = void (*)();
};

// The hero's whole update each tick: his animation, the stick, ledges, grind rails, his state machine, his moby and what he holds. Each group of levels has its own copy; together they are one hook point. A ship or vehicle update runs in its place while one drives him (hero +0x22B4). A replacement that skips the original moves him itself and shows him with openrac_api.hero_set_pose.
struct Hero_Update {
    static constexpr const char* id = "rac2.player.update";
    static constexpr const char* name = "Hero_Update";
    static constexpr const char* signature = "void()";
    using fn = void (*)();
};

// Counts the platinum bolts recorded in the save. A replacement can return received currency independently of physical pickups.
struct PlatinumBolts_CountTotal {
    static constexpr const char* id = "rac2.collectibles.platinum_count";
    static constexpr const char* name = "PlatinumBolts_CountTotal";
    static constexpr const char* signature = "i32()";
    using fn = int32_t (*)();
};

// Recounts nanotech and weapon collection progress from inventory; mods can separate pickup flags from received ownership.
struct Hero_UpdateCollectionProgress {
    static constexpr const char* id = "rac2.hero.update_collection_progress";
    static constexpr const char* name = "Hero_UpdateCollectionProgress";
    static constexpr const char* signature = "void()";
    using fn = void (*)();
};

// Serializes live game state to the save packet at output. Inventory substitutions made by a mod must be restored before calling the original.
struct Save_Serialize {
    static constexpr const char* id = "rac2.save.serialize";
    static constexpr const char* name = "Save_Serialize";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Resets game data from disc defaults for a new campaign, before its starting level is entered.
struct Save_NewGame {
    static constexpr const char* id = "rac2.save.new_game";
    static constexpr const char* name = "Save_NewGame";
    static constexpr const char* signature = "void()";
    using fn = void (*)();
};

// Updates the Endako rescue sequence that returns Clank and the Swingshot.
struct Moby_EndakoRescue_Update {
    static constexpr const char* id = "rac2.moby.endako_rescue.update";
    static constexpr const char* name = "Moby_EndakoRescue_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Updates the Tabora controller, including its wrench reward.
struct Moby_TaboraWrench_Update {
    static constexpr const char* id = "rac2.moby.tabora_wrench.update";
    static constexpr const char* name = "Moby_TaboraWrench_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Initializes the Aranos prison wrench pickup.
struct Moby_PrisonWrench_Init {
    static constexpr const char* id = "rac2.moby.prison_wrench.init";
    static constexpr const char* name = "Moby_PrisonWrench_Init";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Updates the Todano trader and his reward exchange.
struct Moby_TodanoTrader_Update {
    static constexpr const char* id = "rac2.moby.todano_trader.update";
    static constexpr const char* name = "Moby_TodanoTrader_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Updates the Aranos plumber and his reward. The game declaration takes a signed 32-bit moby address.
struct Moby_PrisonPlumber_Update {
    static constexpr const char* id = "rac2.moby.prison_plumber.update";
    static constexpr const char* name = "Moby_PrisonPlumber_Update";
    static constexpr const char* signature = "void(i32)";
    using fn = void (*)(int32_t);
};

// Updates the Aranos prison controller, including inventory restoration.
struct Moby_PrisonController_Update {
    static constexpr const char* id = "rac2.moby.prison_controller.update";
    static constexpr const char* name = "Moby_PrisonController_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Updates the Siberius thief sequence and its progression state.
struct Moby_SiberiusThief_Update {
    static constexpr const char* id = "rac2.moby.siberius_thief.update";
    static constexpr const char* name = "Moby_SiberiusThief_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Updates the Boldan cutscene trigger and its temporary inventory state.
struct Moby_BoldanCutscene_Update {
    static constexpr const char* id = "rac2.moby.boldan_cutscene.update";
    static constexpr const char* name = "Moby_BoldanCutscene_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Updates the Hypnomatic part pickup on Damosel.
struct Moby_HypnomaticPart_Update {
    static constexpr const char* id = "rac2.moby.hypnomatic_part.update";
    static constexpr const char* name = "Moby_HypnomaticPart_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Records a kill or event and grants its rewards. A replacement can adjust reward state around the original call.
struct Moby_CountKill {
    static constexpr const char* id = "rac2.combat.count_kill";
    static constexpr const char* name = "Moby_CountKill";
    static constexpr const char* signature = "void(u32,i32)";
    using fn = void (*)(uint32_t, int32_t);
};

// Processes the extras menu and returns its menu result.
struct Menu_Extras {
    static constexpr const char* id = "rac2.menu.extras";
    static constexpr const char* name = "Menu_Extras";
    static constexpr const char* signature = "i32()";
    using fn = int32_t (*)();
};

// The follow camera's read of the right stick, each tick: camera (its data at +0x70), and the guest addresses of the floats it then turns and tilts by. By then the tick's goals are set: the eye's distance and height goals (data +0x1A0 and +0x1AC), which the camera eases its distance and height (+0x18C, +0x190) towards, and the eye it wants from Ratchet (+0x160); after it the camera turns, eases and builds its view, so a mod that calls the original and then changes those moves the camera this very tick. Rac1's FollowCamera_ReadStickInput.
struct FollowCamera_ReadStick {
    static constexpr const char* id = "rac2.camera.follow.read_stick";
    static constexpr const char* name = "FollowCamera_ReadStick";
    static constexpr const char* signature = "void(u32,u32,u32)";
    using fn = void (*)(uint32_t, uint32_t, uint32_t);
};

// Updates Boldan's clock tower: sets its hands from the console's clock and, once a second of its time, shows the Nanotech Upgrade (the moby at its pvars +0x28, class 0x11C4) on an even hour of the twelve-hour dial and hides it on an odd one.
struct Moby_BoldanClock_Update {
    static constexpr const char* id = "rac2.moby.boldan_clock.update";
    static constexpr const char* name = "Moby_BoldanClock_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Updates a reward trigger (item_reward_trigger_update): the scene of a story or reward spot on any level. It waits for the hero in its region, plays its scenes, then puts its planet on the ship's map (Planet_Unlock) and marks its moby group done. At its first update it deletes itself, unplayed, when its planet is on the map already (the byte at 0x1A7BC8 + planet, NTSC-U v1.01) or its group is done, so a replacement can show it another state of the map around the original.
struct Moby_ItemRewardTrigger_Update {
    static constexpr const char* id = "rac2.moby.item_reward_trigger.update";
    static constexpr const char* name = "Moby_ItemRewardTrigger_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Sets up the paused quick select's panel (menu_init_panel_layout): its eight slots from the player's quick select (weapon_menu_init_slots), its size and fades.
struct Hud_QuickSelect_Init {
    static constexpr const char* id = "rac2.hud.quick_select.init";
    static constexpr const char* name = "Hud_QuickSelect_Init";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// The paused quick select each tick (weapon_wheel_update_select): the stick or the d-pad picks a slot, the weapon's class is loaded into the cache, and letting go of Triangle equips it.
struct Hud_QuickSelect_Update {
    static constexpr const char* id = "rac2.hud.quick_select.update";
    static constexpr const char* name = "Hud_QuickSelect_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Draws the paused quick select (weapon_wheel_draw): the slots' icons, the chosen weapon's name and ammo. Returns the panel's width.
struct Hud_QuickSelect_Draw {
    static constexpr const char* id = "rac2.hud.quick_select.draw";
    static constexpr const char* name = "Hud_QuickSelect_Draw";
    static constexpr const char* signature = "i32(u32)";
    using fn = int32_t (*)(uint32_t);
};

// Counts a hoverbike race won (race_increment_course_win_count; Barlow's and Joba's race controllers share it): adds one to course's win count, the byte g_game_flag_table[0x4D + course] on Barlow (level 4) or [0x57 + course] on Joba (level 11), courses 0 to 4. The controller calls it as the hero crosses the line first, then pays the course's prize for that count (its third at most) and saves. A replacement sees each race won; one that does not call the original leaves the win uncounted, and no prize is paid for a first win.
struct Race_Win {
    static constexpr const char* id = "rac2.race.win";
    static constexpr const char* name = "Race_Win";
    static constexpr const char* signature = "void(i32)";
    using fn = void (*)(int32_t);
};

// Counts a Megacorp Games challenge won on Maktar Nebula (scene_start_count_views): moby is the arena controller, challenge its number (0 to 13). The first win of challenge 0 plays its scene (the Electrolyzer's); any other win pays its prize (Arena_Prize) and plays a cheer. Then it adds one to the challenge's win count, the byte of g_game_flag_table that arena_get_challenge_save_index gives (0x31 to 0x3B and 0x91 to 0x93), and saves. A replacement sees each challenge won.
struct Arena_MaktarWin {
    static constexpr const char* id = "rac2.arena.maktar_win";
    static constexpr const char* name = "Arena_MaktarWin";
    static constexpr const char* signature = "void(u32,i32)";
    using fn = void (*)(uint32_t, int32_t);
};

// Counts a challenge won in Joba's arena (arena_start_challenge_result_scene): moby is the arena controller, challenge its number. The first win of challenge 0 or 1 plays its scene (the Gravity Boots', the Infiltrator's); any other win pays its prize (Arena_Prize). Challenge 10's win also sets a once-only flag and plays a jingle. Then it adds one to the challenge's win count, the byte of g_game_flag_table that arena_get_challenge_flag_index gives (61 to 72, and 75), and saves. A replacement sees each challenge won.
struct Arena_JobaWin {
    static constexpr const char* id = "rac2.arena.joba_win";
    static constexpr const char* name = "Arena_JobaWin";
    static constexpr const char* signature = "void(u32,i32)";
    using fn = void (*)(uint32_t, int32_t);
};

// Updates a crystal (class 2458, raritanium_pickup_update): Tabora's crystals and Grelbin's moon crystals, one function in both levels. It waits for the hero's harvester, is pulled in and drains; as it runs out it adds one to the crystal count (the word after the bolts, 0x1A79FC on NTSC-U v1.01, which Slim Cognito's ship upgrades spend: ShipVendor_Buy) and marks itself taken (its nibble of g_moby_nibble_table, by its id at +0xB2, for the level), then deletes itself. A taken crystal deletes itself as it loads. A replacement can call the original and see the count rise.
struct Moby_CrystalPickup_Update {
    static constexpr const char* id = "rac2.moby.crystal_pickup.update";
    static constexpr const char* name = "Moby_CrystalPickup_Update";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Slim Cognito's weapon-mod purchase dialog, once a frame while it is up (UpdateItemPurchaseConfirmation: shop_dispatch_purchase_confirm's mode 1; every level's copy). answer: the address of its i32 answer. Its state is g_vendorUi +0x84 and its row the one under the cursor (+0x80), whose kind (0 to 2), weapon (an item id) and price in platinum bolts are the words at +0x140, +0x144 and +0x148 of g_vendorUi plus 16 a row. 1 opens it, 2 waits for Cross or Triangle, 3 sets the answer: 1 when the platinum bolts pay the price and the weapon has not that mod. At 4 with answer 1 it buys: takes the price, sets the mod's bit (1 << kind * 2) and then its next bit in the weapon's mod byte (the byte at 0x1A7A80 + weapon, NTSC-U v1.01) and rebuilds the list. A replacement can buy a mod of its own at state 4 (and set the answer to 0, so that the original closes the dialog as a refusal does).
struct ModVendor_Buy {
    static constexpr const char* id = "rac2.mod_vendor.buy";
    static constexpr const char* name = "ModVendor_Buy";
    static constexpr const char* signature = "void(u32)";
    using fn = void (*)(uint32_t);
};

// Slim Cognito's ship-upgrade purchase dialog, once a frame while it is up (UpdatePurchaseConfirmationDialog: shop_dispatch_purchase_confirm's mode 2; every level's copy). answer: the address of its i32 answer; the second word is not read. Its state is g_vendorUi +0x84 and its row the one under the cursor (+0x80). 1 opens it, 2 waits for Cross (answer 1) or Triangle (answer 0), then 3 buys with answer 1 and enough crystals (the word after the bolts, which Moby_CrystalPickup_Update counts): takes the row's price, marks its upgrade owned (word 6 of its row, one of 15, of the table the list is built from) and rebuilds the list. A replacement can buy an upgrade of its own at state 3 (and set the answer to 0, so that the original closes the dialog as a refusal does).
struct ShipVendor_Buy {
    static constexpr const char* id = "rac2.ship_vendor.buy";
    static constexpr const char* name = "ShipVendor_Buy";
    static constexpr const char* signature = "void(u32,u32)";
    using fn = void (*)(uint32_t, uint32_t);
};

namespace hooks {
    namespace arena {
        using joba_win = rac2::Arena_JobaWin;
        using maktar_win = rac2::Arena_MaktarWin;
        using prize = rac2::Arena_Prize;
    }  // namespace arena
    namespace armor_vendor {
        using build_list = rac2::ArmorVendor_BuildList;
        using buy = rac2::ArmorVendor_Buy;
    }  // namespace armor_vendor
    namespace bolt {
        using collect = rac2::Bolt_Collect;
        using spawn_pickup = rac2::Bolt_SpawnPickup;
        using spawn_pickups = rac2::Bolt_SpawnPickups;
    }  // namespace bolt
    namespace camera {
        namespace follow {
            using read_stick = rac2::FollowCamera_ReadStick;
        }  // namespace follow
    }  // namespace camera
    namespace collectibles {
        using platinum_count = rac2::PlatinumBolts_CountTotal;
    }  // namespace collectibles
    namespace combat {
        using count_kill = rac2::Moby_CountKill;
        using get_hit = rac2::Moby_GetHitMessage;
        using post_hit = rac2::Moby_PostHit;
    }  // namespace combat
    namespace hero {
        using update_collection_progress = rac2::Hero_UpdateCollectionProgress;
    }  // namespace hero
    namespace hud {
        namespace quick_select {
            using draw = rac2::Hud_QuickSelect_Draw;
            using init = rac2::Hud_QuickSelect_Init;
            using update = rac2::Hud_QuickSelect_Update;
        }  // namespace quick_select
    }  // namespace hud
    namespace item {
        using colors = rac2::Item_Colors;
        using equip = rac2::Item_Equip;
        using give = rac2::Item_Give;
        using upgrade = rac2::Item_Upgrade;
        using version_color = rac2::Item_VersionColor;
    }  // namespace item
    namespace level {
        using load = rac2::Level_Load;
    }  // namespace level
    namespace menu {
        using extras = rac2::Menu_Extras;
    }  // namespace menu
    namespace moby {
        namespace boldan_clock {
            using update = rac2::Moby_BoldanClock_Update;
        }  // namespace boldan_clock
        namespace boldan_cutscene {
            using update = rac2::Moby_BoldanCutscene_Update;
        }  // namespace boldan_cutscene
        namespace box_breaker_pickup {
            using update = rac2::Moby_BoxBreakerPickup_Update;
        }  // namespace box_breaker_pickup
        namespace charge_boots_rider {
            using update = rac2::Moby_ChargeBootsRider_Update;
        }  // namespace charge_boots_rider
        namespace crystal_pickup {
            using update = rac2::Moby_CrystalPickup_Update;
        }  // namespace crystal_pickup
        namespace dynamo_pickup {
            using update = rac2::Moby_DynamoPickup_Update;
        }  // namespace dynamo_pickup
        namespace endako_rescue {
            using update = rac2::Moby_EndakoRescue_Update;
        }  // namespace endako_rescue
        namespace glider_pickup {
            using update = rac2::Moby_GliderPickup_Update;
        }  // namespace glider_pickup
        namespace hypnomatic_maker {
            using update = rac2::Moby_HypnomaticMaker_Update;
        }  // namespace hypnomatic_maker
        namespace hypnomatic_part {
            using update = rac2::Moby_HypnomaticPart_Update;
        }  // namespace hypnomatic_part
        namespace item_reward_trigger {
            using update = rac2::Moby_ItemRewardTrigger_Update;
        }  // namespace item_reward_trigger
        namespace levitator_seller {
            using update = rac2::Moby_LevitatorSeller_Update;
        }  // namespace levitator_seller
        namespace mapper_return {
            using update = rac2::Moby_MapperReturn_Update;
        }  // namespace mapper_return
        namespace nanotech_ball {
            using update = rac2::Moby_NanotechBall_Update;
        }  // namespace nanotech_ball
        namespace prison_controller {
            using update = rac2::Moby_PrisonController_Update;
        }  // namespace prison_controller
        namespace prison_plumber {
            using update = rac2::Moby_PrisonPlumber_Update;
        }  // namespace prison_plumber
        namespace prison_wrench {
            using init = rac2::Moby_PrisonWrench_Init;
        }  // namespace prison_wrench
        namespace race_controller {
            using update = rac2::Moby_RaceController_Update;
        }  // namespace race_controller
        using record_death = rac2::Moby_RecordDeath;
        namespace siberius_thief {
            using update = rac2::Moby_SiberiusThief_Update;
        }  // namespace siberius_thief
        namespace swingshot_area {
            using update = rac2::Moby_SwingshotArea_Update;
        }  // namespace swingshot_area
        namespace tabora_wrench {
            using update = rac2::Moby_TaboraWrench_Update;
        }  // namespace tabora_wrench
        namespace thermanator_area {
            using update = rac2::Moby_ThermanatorArea_Update;
        }  // namespace thermanator_area
        namespace thermanator_seller {
            using update = rac2::Moby_ThermanatorSeller_Update;
        }  // namespace thermanator_seller
        namespace todano_trader {
            using update = rac2::Moby_TodanoTrader_Update;
        }  // namespace todano_trader
        namespace tractor_beam_seller {
            using update = rac2::Moby_TractorBeamSeller_Update;
        }  // namespace tractor_beam_seller
    }  // namespace moby
    namespace mod_vendor {
        using buy = rac2::ModVendor_Buy;
    }  // namespace mod_vendor
    namespace planet {
        using unlock = rac2::Planet_Unlock;
    }  // namespace planet
    namespace player {
        using approach_speed = rac2::Hero_ApproachSpeed;
        using nanotech_steps = rac2::Hero_NanotechSteps;
        using take_damage = rac2::Hero_TakeDamage;
        using update = rac2::Hero_Update;
    }  // namespace player
    namespace race {
        using win = rac2::Race_Win;
    }  // namespace race
    namespace save {
        using new_game = rac2::Save_NewGame;
        using serialize = rac2::Save_Serialize;
    }  // namespace save
    namespace ship_vendor {
        using buy = rac2::ShipVendor_Buy;
    }  // namespace ship_vendor
    namespace text {
        using by_id = rac2::Text_ById;
    }  // namespace text
    namespace vendor {
        using build_list = rac2::Vendor_BuildList;
        using draw_list = rac2::Vendor_DrawList;
        using preview = rac2::Vendor_Preview;
        using price = rac2::Vendor_Price;
    }  // namespace vendor
    namespace weapon {
        using level_up = rac2::Weapon_LevelUp;
        using take_ammo = rac2::Weapon_TakeAmmo;
    }  // namespace weapon
}  // namespace hooks

}  // namespace openrac::rac2
