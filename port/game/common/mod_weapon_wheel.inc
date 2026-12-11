// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// RAC1's Quick Select ring and pause menu weapon grid, paged so the weapons mods add have room: the
// hooks, the pages, and the guest memory swapped around the game's own calls.
//
// Included by mods.cpp so the wheel can chain the port's native hook points.

// The native Quick Select hooks' types: an init or update takes the HUD object; a draw returns the
// game's result too.
using WheelTick = void (*)(openrac_gaddr);
using WheelDraw = int (*)(openrac_gaddr);

// The game's hooks the wheel chains to, the hook slots it replaced with their old values (put back
// on removal), and the ring's page shown. Only the game's thread touches them.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
WheelTick g_wheel_init = nullptr;
WheelTick g_wheel_update = nullptr;
WheelDraw g_wheel_draw = nullptr;
std::vector<std::pair<void**, void*>> g_wheel_hooks;
int g_weapon_wheel_page = 0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// PAL v2.00 addresses; rac1_select_weapon_addresses() (mod_weapon_native.inc) switches them to the
// NTSC-U 1.00 set once, when the host is NTSC-U.
// The pointer to the ring's slot table (assumed).
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): RAC1's addresses, switched to the NTSC-U set once at load; the free functions carry no state pointer (11.4)
openrac_gaddr g_wheel_table = 0x15FB78;
// The ring's page index, which the game's code reads (assumed).
openrac_gaddr g_wheel_index = 0x15F80C;
// The item definitions, 0x4C bytes each (assumed).
openrac_gaddr g_wheel_item_defs = 0x179BC0;
// The player's eight Quick Select item ids (help_stats_base + 0x885): the ring's ammo counter reads
// them by slot, whatever page is shown.
openrac_gaddr g_wheel_slot_ids = 0x141FA0;
// One byte per item id, non-zero once the player owns it (assumed).
openrac_gaddr g_rac1_item_owned = 0x13D5C8;
// The pad's held and newly pressed button masks (assumed).
openrac_gaddr g_rac1_held_buttons = 0x13CC00;
openrac_gaddr g_rac1_pressed_buttons = 0x13CC04;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// Triangle, which holds the Quick Select ring open (assumed).
constexpr unsigned kRac1WheelButton = 0x10;
// R2: pages the pause menu's weapon grid (the start menus already use R1).
constexpr unsigned kRac1PageButton = 0x02;
// R1: pages the Quick Select ring (as RAC3 does); the flip swallows that press so the ring does
// not also turn.
constexpr unsigned kRac1WheelPageButton = 0x08;
// The ring's slots on one page.
constexpr int kWheelSlots = 8;

// One slot of the game's Quick Select table: its icon, flags, the slot each direction leads to, and
// its item id (assumed).
struct WeaponWheelSlot {
    std::uint32_t icon, flags, left, right, up, down, item;
};

// Seven 4-byte words, as the game's table holds them (assumed).
static_assert(sizeof(WeaponWheelSlot) == 0x1C);

// Whether `size` bytes at `address` lie inside guest RAM; address 0 never does.
bool guest_range(openrac_gaddr address, std::size_t size) {
    return address != 0 && address <= openrac_guest_ram_size
           && size <= openrac_guest_ram_size - address;
}

// One page of the ring: the slots the game draws at once.
using WeaponWheelPage = std::array<WeaponWheelSlot, kWheelSlots>;

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Returns the ring's pages: the game's own first, then pages of owned weapons the game's page does
// not list (stock ring weapons first, then the mods'). Empty when the game's table cannot be read.
// NOLINTNEXTLINE(readability-function-size): weapon_wheel_pages holds RAC1's addresses; that logic is P3-02's
std::vector<WeaponWheelPage> weapon_wheel_pages() {
    const auto table = GREF(openrac_gaddr, openrac_relocate_level_data(0, g_wheel_table));

    // The level's table pointer can be unset while a level loads.
    if (!guest_range(table, sizeof(openrac_gaddr))) {
        return {};
    }

    const auto slots = GREF(openrac_gaddr, table);

    // The slots must be readable whole before they are copied.
    if (!guest_range(slots, sizeof(WeaponWheelPage))) {
        return {};
    }

    WeaponWheelPage stock{};

    std::memcpy(stock.data(), G(slots), sizeof stock);
    std::vector<WeaponWheelPage> pages{stock};
    // One flag per item id the game has, 0 to 36 (assumed).
    std::array<bool, 37> listed{};

    // The game's own page lists its weapons; they are not added again.
    for (const auto& slot : stock) {
        // An id past the table is not a weapon, and item 0 marks an empty slot.
        if (slot.item < listed.size()) {
            listed[slot.item] = slot.item != 0;
        }
    }

    const auto defs = openrac_relocate_level_data(0, g_wheel_item_defs);

    // Adds owned weapon `id` to the last page when no page lists it, opening a page when that one
    // is full. Called below on the game's thread.
    const auto add = [&](std::uint32_t id) {
        // A weapon already shown, or one the player does not own, is not added.
        if (listed[id] || GREF(std::uint8_t, g_rac1_item_owned + id) == 0) {
            return;
        }

        // An item definition holds its icon at +0x38 (assumed).
        const auto icon = GREF(std::uint16_t, defs + id * 0x4C + 0x38);

        // An item with no icon cannot be drawn on the ring.
        if (icon == 0) {
            return;
        }

        auto slot = std::ranges::find_if(pages.back(), [](const auto& s) { return s.item == 0; });

        // A full page opens a new one.
        if (slot == pages.back().end()) {
            auto empty = stock;

            // The new page keeps the game's slot links and flags but no items or icons.
            for (auto& row : empty) {
                row.item = row.icon = 0;
            }

            pages.push_back(empty);
            slot = pages.back().begin();
        }

        slot->item = id;
        slot->icon = icon;
        listed[id] = true;
    };

    // The stock ring weapons come first, in the game's order.
    for (auto id : kRac1StockWheelWeapons) {
        add(id);
    }

    // Then the mods' weapons, in the order added.
    for (const auto& entry : g_weapon_ui) {
        add(entry.id);
    }

    return pages;
}

// Supply a single page around the native call. A guest stack frame owns both
// the pointer table and its slots. The original game table is never enlarged.
class ScopedWeaponWheelPage {
public:
    // Points the game's table at a copy of `page` on the guest stack, its index at 0.
    explicit ScopedWeaponWheelPage(const WeaponWheelPage& page)
        : m_table(openrac_relocate_level_data(0, g_wheel_table)),
          m_index(openrac_relocate_level_data(0, g_wheel_index)),
          m_previous_table(GREF(openrac_gaddr, m_table)),
          m_previous_index(GREF(int, m_index)),
          m_frame_before(openrac_guest_sp) {
        // The selector uses negative focus sentinels before a direction is picked.
        // The slots sit past 64 zeroed bytes, the first word holding the table's pointer to them
        // (assumed).
        constexpr std::uint32_t kPrefix = 64;
        const auto frame = openrac_guest_frame(kPrefix + sizeof page);
        const auto slots = frame + kPrefix;

        std::memset(G(frame), 0, kPrefix);
        GREF(openrac_gaddr, frame) = slots;
        std::memcpy(G(slots), page.data(), sizeof page);
        GREF(openrac_gaddr, m_table) = frame;
        GREF(int, m_index) = 0;
    }

    // Puts back the game's table pointer, its index and the guest stack.
    ~ScopedWeaponWheelPage() {
        GREF(openrac_gaddr, m_table) = m_previous_table;
        GREF(int, m_index) = m_previous_index;
        openrac_guest_sp = m_frame_before;
    }

    ScopedWeaponWheelPage(const ScopedWeaponWheelPage&) = delete;
    ScopedWeaponWheelPage& operator=(const ScopedWeaponWheelPage&) = delete;

private:
    // The addresses of the game's table pointer and index, and the pointer it held before.
    openrac_gaddr m_table, m_index, m_previous_table;
    // The index the game held before.
    int m_previous_index;
    // The guest stack pointer before the copy was pushed.
    openrac_gaddr m_frame_before;
};

// Starts the ring on its first page, then runs the game's init.
void weapon_wheel_init(openrac_gaddr obj) {
    g_weapon_wheel_page = 0;
    g_wheel_init(obj);
}

// Runs the game's update on the page shown, and turns the page when R1 is pressed with the ring
// held.
// NOLINTNEXTLINE(readability-function-size): weapon_wheel_update holds RAC1's addresses; that logic is P3-02's
void weapon_wheel_update(openrac_gaddr obj) {
    const auto pages = weapon_wheel_pages();

    // With no table to read, the game's own update runs.
    if (pages.empty()) {
        g_wheel_update(obj);
        return;
    }

    const int count = static_cast<int>(pages.size());

    // A weapon gone since the last frame can leave fewer pages; the ring goes back to the first.
    if (g_weapon_wheel_page >= count) {
        g_weapon_wheel_page = 0;
    }

    // OPENRAC_WHEEL_LOG prints the pages, for debugging the ring.
    if (std::getenv("OPENRAC_WHEEL_LOG") != nullptr) {
        static int calls = 0;

        // Only every 120th call logs, so the log is not flooded.
        if (++calls % 120 == 1) {
            // One line per page.
            for (std::size_t pg = 0; pg < pages.size(); ++pg) {
                std::string line = "wheel page " + std::to_string(pg) + ":";

                // Each slot shows item/icon with its flags and direction links.
                for (const auto& sl : pages[pg]) {
                    line += " " + std::to_string(sl.item) + "/" + std::to_string(sl.icon) + "{f"
                            + std::to_string(sl.flags) + " l"
                            + std::to_string(static_cast<int>(sl.left)) + " r"
                            + std::to_string(static_cast<int>(sl.right)) + " u"
                            + std::to_string(static_cast<int>(sl.up)) + " d"
                            + std::to_string(static_cast<int>(sl.down)) + "}";
                }

                log::info("{}", line);
            }
        }
    }

    // R1 pressed with the ring held turns the page; one page has nothing to turn.
    if (count > 1 && (GREF(unsigned, g_rac1_held_buttons) & kRac1WheelButton) != 0
        && (GREF(unsigned, g_rac1_pressed_buttons) & kRac1WheelPageButton) != 0) {
        g_weapon_wheel_page = (g_weapon_wheel_page + 1) % count;

        // The flip is logged only when OPENRAC_WHEEL_LOG is set.
        if (std::getenv("OPENRAC_WHEEL_LOG") != nullptr) {
            log::info("wheel flip -> page {}", g_weapon_wheel_page);
        }

        const auto& page = pages[g_weapon_wheel_page];
        const auto first = std::ranges::find_if(page, [](const auto& s) { return s.item != 0; });

        // The ring's focus sits at +0x74 of its object (assumed); it goes to the page's first
        // weapon.
        GREF(int, obj + 0x74) = static_cast<int>(first - page.begin());
        // The same R1 press would otherwise turn the ring one slot as well.
        GREF(unsigned, g_rac1_pressed_buttons) &= ~kRac1WheelPageButton;
    }

    // The game's update reads the page shown in place of its own table.
    const ScopedWeaponWheelPage page(pages[g_weapon_wheel_page]);

    g_wheel_update(obj);
}

// Returns the name a mod gave weapon `item`; empty for none (mod_weapon_native.inc).
std::string_view registered_weapon_name(int item);

// The guest copy of the focused mod weapon's name, which the text lookup hook returns while the
// ring draws. Only the game's thread touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
struct ActiveWeaponName {
    // The name's guest address; 0 for none.
    openrac_gaddr text = 0;
    // The weapon it names; -1 for none.
    int item = -1;
} g_active_weapon_name;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The focused weapon's name, pushed on the guest stack while the ring draws and taken off after.
class ScopedWeaponName {
public:
    // Pushes the name a mod gave `item`; a weapon with no mod name leaves the game's text.
    explicit ScopedWeaponName(int item)
        : m_previous(g_active_weapon_name),
          m_stack(openrac_guest_sp) {
        const auto name = registered_weapon_name(item);

        g_active_weapon_name = {};

        // A weapon with no mod name keeps the game's text.
        if (name.empty()) {
            return;
        }

        // Room for the name and its closing zero.
        const auto text = openrac_guest_frame(static_cast<std::uint32_t>(name.size() + 1));

        std::memcpy(G(text), name.data(), name.size());
        GREF(char, text + static_cast<openrac_gaddr>(name.size())) = 0;
        g_active_weapon_name = {text, item};
    }

    // Puts back the name before and the guest stack.
    ~ScopedWeaponName() {
        g_active_weapon_name = m_previous;
        openrac_guest_sp = m_stack;
    }

    ScopedWeaponName(const ScopedWeaponName&) = delete;
    ScopedWeaponName& operator=(const ScopedWeaponName&) = delete;

private:
    // The name active before this one.
    ActiveWeaponName m_previous;
    // The guest stack pointer before the name was pushed.
    openrac_gaddr m_stack;
};

// The ring's centre ammo counter is looked up through the player's own slot-id array (page 0's
// items), not through the table, so on another page it would show the page-0 weapon of the same
// slot. Around the draw the array carries the shown page's items; it is put back afterwards (it is
// saved with the game).
class ScopedWheelSlotIds {
public:
    // Writes `page`'s item ids over the player's slot-id array, keeping the array's own to put
    // back.
    explicit ScopedWheelSlotIds(const WeaponWheelPage& page) {
        // With the array outside guest RAM there is nothing to swap.
        if (!guest_range(g_wheel_slot_ids, sizeof m_saved)) {
            return;
        }

        std::memcpy(m_saved.data(), G(g_wheel_slot_ids), sizeof m_saved);

        // Slot i's id is the i-th 4-byte word of the array.
        for (int i = 0; i < kWheelSlots; ++i) {
            GREF(std::int32_t, g_wheel_slot_ids + i * 4) = static_cast<std::int32_t>(page[i].item);
        }

        m_active = true;
    }

    // Puts back the player's own slot ids.
    ~ScopedWheelSlotIds() {
        // Only an array that was swapped is put back.
        if (m_active) {
            std::memcpy(G(g_wheel_slot_ids), m_saved.data(), sizeof m_saved);
        }
    }

    ScopedWheelSlotIds(const ScopedWheelSlotIds&) = delete;
    ScopedWheelSlotIds& operator=(const ScopedWheelSlotIds&) = delete;

private:
    // The player's own slot ids.
    std::array<std::int32_t, kWheelSlots> m_saved{};
    // True once the array was swapped.
    bool m_active = false;
};

// Runs the game's draw on the page shown, with that page's items in the slot-id array and the
// focused mod weapon's name.
int weapon_wheel_draw(openrac_gaddr obj) {
    const auto pages = weapon_wheel_pages();

    // With no table to read, the game's own draw runs.
    if (pages.empty()) {
        return g_wheel_draw(obj);
    }

    // A page past the end (a weapon gone this frame) draws the first page.
    const int selected =
        g_weapon_wheel_page < static_cast<int>(pages.size()) ? g_weapon_wheel_page : 0;
    const ScopedWeaponWheelPage page(pages[selected]);
    std::optional<ScopedWheelSlotIds> slot_ids;

    // Page 0's items are the array's own, so only another page swaps it.
    if (selected != 0) {
        slot_ids.emplace(pages[selected]);
    }

    // The ring's focus slot, at +0x74 of its object (assumed).
    const int focus = GREF(int, obj + 0x74);

    // A focus outside the ring, before a direction is picked, names no item.
    const ScopedWeaponName name(
        focus >= 0 && focus < kWheelSlots ? static_cast<int>(pages[selected][focus].item) : -1
    );

    return g_wheel_draw(obj);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// The pause menu's addresses, PAL v2.00, switched like the ring's: its menu system, the weapon
// grid's cells, and the item info table (assumed).
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): RAC1's addresses, switched to the NTSC-U set once at load; the free functions carry no state pointer (11.4)
openrac_gaddr g_pause_menu_system = 0x1D5F70;
openrac_gaddr g_pause_weapon_cells = 0x1CF4A0;
openrac_gaddr g_pause_item_info = 0x1864D0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// The pause menu's weapon grid holds 15 cells: three columns of five rows (assumed).
constexpr int kPauseWeaponSlots = 15;

// One cell of the pause menu's weapon grid, as the game stores it (assumed).
struct WeaponGridCell {
    std::uint16_t icon;
    std::int16_t frame, kind, item, stream;
};

// Five 2-byte fields.
static_assert(sizeof(WeaponGridCell) == 10);

// One page of the grid: the cells the game draws at once.
using WeaponGridPage = std::array<WeaponGridCell, kPauseWeaponSlots>;
// The game's grid update the hook chains to.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
WheelDraw g_weapon_grid_update = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The weapon grid being paged: its object and cells, the page shown, the game's own cells and the
// cells last written over them. Only the game's thread touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod weapons' free functions carry no state pointer (11.4)
struct WeaponGridState {
    openrac_gaddr grid = 0, cells = 0;
    int page = 0;
    WeaponGridPage original{}, published{};
} g_weapon_grid;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Puts back the game's cells where the grid still shows what the hook wrote, and forgets the grid.
void restore_weapon_grid() {
    // With guest memory gone or no grid paged, only the state is cleared.
    if (openrac_guest_base != nullptr && guest_range(g_weapon_grid.cells, sizeof(WeaponGridPage))) {
        auto* cells = static_cast<WeaponGridCell*>(G(g_weapon_grid.cells));

        // Each cell is checked on its own.
        for (int i = 0; i < kPauseWeaponSlots; ++i) {
            // A cell the game changed since keeps the game's value.
            if (std::memcmp(cells + i, &g_weapon_grid.published[i], sizeof(WeaponGridCell)) == 0) {
                std::memcpy(cells + i, &g_weapon_grid.original[i], sizeof(WeaponGridCell));
            }
        }
    }

    g_weapon_grid = {};
}

// Returns the pause menu's focused item; 0 when no menu is up.
openrac_gaddr weapon_grid_focus() {
    const auto menu = OPENRAC_DATA(g_pause_menu_system);
    // The menu system holds its current screen at +4, and the screen its focused item at +0x40
    // (assumed).
    const auto current = GREF(openrac_gaddr, menu + 4);

    // A screen pointer outside guest RAM means no menu is up.
    if (!guest_range(current, 0x44)) {
        return 0;
    }

    return GREF(openrac_gaddr, current + 0x40);
}

// Whether the pause menu is up with its weapon grid focused.
bool weapon_grid_is_active() {
    const auto grid = weapon_grid_focus();
    std::int32_t level = -1;

    // The grid's cells sit at +0x48, its columns at +0x40 and rows at +0x44; 0x50 bytes cover them
    // (assumed).
    return phase_now(&level) == OPENRAC_PLAY_MENU && guest_range(grid, 0x50)
           && GREF(openrac_gaddr, grid + 0x48) == OPENRAC_DATA(g_pause_weapon_cells)
           && GREF(int, grid + 0x40) == 3 && GREF(int, grid + 0x44) == 5;
}

// Puts the game's cells back once the player left the paged grid.
void restore_weapon_grid_if_left() {
    // A grid paged before that is no longer the focused weapon grid gets its cells back.
    if (g_weapon_grid.grid != 0
        && (!weapon_grid_is_active() || weapon_grid_focus() != g_weapon_grid.grid)) {
        restore_weapon_grid();
    }
}

// Returns the grid's pages: the game's own, then pages of the mods' owned weapons the game's page
// does not list.
std::vector<WeaponGridPage> weapon_grid_pages() {
    std::vector<WeaponGridPage> pages{g_weapon_grid.original};
    // One flag per item id the game has, 0 to 36 (assumed).
    std::array<bool, 37> listed{};

    // The game's own page lists its weapons.
    for (const auto& cell : pages.front()) {
        // Ids of 0 and below, or past the table, name no weapon.
        if (cell.item > 0 && static_cast<std::size_t>(cell.item) < listed.size()) {
            listed[cell.item] = true;
        }
    }

    const auto defs = OPENRAC_DATA(g_pause_item_info);

    // Only the mods' weapons get added pages.
    for (const auto& entry : g_weapon_ui) {
        const auto id = entry.id;

        // A weapon already shown, or one the player does not own, is not added.
        if (listed[id] || GREF(std::uint8_t, g_rac1_item_owned + id) == 0) {
            continue;
        }

        // An item info entry is 0x4C bytes and holds its icon at +0x38 (assumed).
        const auto icon = GREF(std::uint16_t, defs + id * 0x4C + 0x38);

        // An item with no icon cannot be drawn.
        if (icon == 0) {
            continue;
        }

        // Every position on the retail grid belongs to the game, including
        // visually empty cells. Only populate pages the port owns.
        if (pages.size() == 1) {
            pages.emplace_back();
        }

        auto cell = std::ranges::find_if(pages.back(), [](auto row) { return row.item == 0; });

        // A full page opens the next one.
        if (cell == pages.back().end()) {
            pages.emplace_back();
            cell = pages.back().begin();
        }

        *cell = {icon, 0, 0, static_cast<std::int16_t>(id), 0};
        listed[id] = true;
    }

    return pages;
}

// Runs the game's grid update with the page shown written into the grid's cells, and turns the page
// on R2.
int weapon_grid_update(openrac_gaddr grid) {
    const auto cells = GREF(openrac_gaddr, grid + 0x48);

    // Another grid, or one not shaped like the weapon grid, gets the game's update unchanged.
    if (grid != weapon_grid_focus() || cells != OPENRAC_DATA(g_pause_weapon_cells)
        || GREF(int, grid + 0x40) != 3 || GREF(int, grid + 0x44) != 5
        || !guest_range(cells, sizeof(WeaponGridPage))) {
        return g_weapon_grid_update(grid);
    }

    // A new grid takes a fresh copy of the game's cells.
    if (g_weapon_grid.grid != grid || g_weapon_grid.cells != cells) {
        restore_weapon_grid();
        g_weapon_grid.grid = grid;
        g_weapon_grid.cells = cells;
        std::memcpy(g_weapon_grid.original.data(), G(cells), sizeof(WeaponGridPage));
        g_weapon_grid.published = g_weapon_grid.original;
    }

    const auto pages = weapon_grid_pages();
    const int count = static_cast<int>(pages.size());

    // A weapon gone this frame can leave fewer pages; the grid goes back to the first.
    if (g_weapon_grid.page >= count) {
        g_weapon_grid.page = 0;
    }

    // R2 turns to the next page; one page has nothing to turn.
    if (count > 1 && (GREF(unsigned, g_rac1_pressed_buttons) & kRac1PageButton) != 0) {
        g_weapon_grid.page = (g_weapon_grid.page + 1) % count;
        // The grid's focus at +0x3C goes back to the first cell (assumed).
        GREF(int, grid + 0x3C) = 0;
    }

    const auto& page = pages[g_weapon_grid.page];

    std::memcpy(G(cells), page.data(), sizeof(WeaponGridPage));
    g_weapon_grid.published = page;

    return g_weapon_grid_update(grid);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Points the host's hook `name` at `replacement`, keeping the function it replaced in `previous`
// and its slot's old value in g_wheel_hooks. A name the host lacks leaves `previous` unset.
template <class Fn>
void chain_weapon_wheel_hook(const char* name, Fn replacement, Fn& previous) {
    // The host's hook table is searched by name.
    for (int i = 0; i < g_host->hook_count; ++i) {
        const auto& p = g_host->hooks[i];

        // Other hooks are left alone.
        if (p.name == nullptr || std::strcmp(hook_id(*g_host, p.name), name) != 0) {
            continue;
        }

        // An unhooked slot holds null, so the game's own function is the one to chain to.
        previous = reinterpret_cast<Fn>(*p.slot != nullptr ? *p.slot : p.original);
        g_wheel_hooks.emplace_back(p.slot, *p.slot);
        *p.slot = reinterpret_cast<void*>(replacement);
        return;
    }
}

// Puts back every hook slot and the game's grid cells.
void remove_weapon_wheel_hooks() {
    // Newest first, so a slot hooked twice ends with its first value.
    for (auto it = g_wheel_hooks.rbegin(); it != g_wheel_hooks.rend(); ++it) {
        *it->first = it->second;
    }

    g_wheel_hooks.clear();
    restore_weapon_grid();
}

// Chains the three Quick Select hooks and the grid hook when a mod added weapons; all four or none.
void install_weapon_wheel_hooks() {
    // With no mod weapons the game's ring is left alone.
    if (g_weapon_ui.empty()) {
        return;
    }

    chain_weapon_wheel_hook("rac1.hud.quick_select.init", weapon_wheel_init, g_wheel_init);
    chain_weapon_wheel_hook("rac1.hud.quick_select.update", weapon_wheel_update, g_wheel_update);
    chain_weapon_wheel_hook("rac1.hud.quick_select.draw", weapon_wheel_draw, g_wheel_draw);
    chain_weapon_wheel_hook("rac1.menu.item_grid.update", weapon_grid_update, g_weapon_grid_update);

    // With a hook missing, paging would be half done, so none stays.
    if (g_wheel_hooks.size() != 4) {
        remove_weapon_wheel_hooks();
        log::warn("RAC1 weapon paging could not attach to the native Quick Select");
    }
}
