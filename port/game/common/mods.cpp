// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The native mod loader (mods.h, docs/port/MODS.md). The table's calls are in mod_api/<area>.cpp.

#include "mods.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

#include "common/build_info.h"
#include "common/c_boundary.h"
#include "common/crash.h"
#include "common/env.h"
#include "common/json.h"
#include "common/log.h"
#include "mod_api/internal.h"
#include "mod_library.h"
#include "mod_manifest.h"
#include "mod_play.h"
#include "mod_scripts.h"
#include "mod_touch.h"
#include "openrac/ee.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/memory.h"
#include "openrac/openrac_mod.h"
namespace fs = std::filesystem;

/* The mods loaded for this run, for lib/mc.c's save mark (game_host.h): set by load() below. */
extern "C" const char* openrac_game_loaded_mods = "[]";
/* The mods' data kept with the saves (game_host.h): set by load() below, called by lib/mc.c. */
extern "C" void (*openrac_game_save_written)(const char* path, int players) = nullptr;
extern "C" void (*openrac_game_save_read)(const char* path, int slot) = nullptr;
extern "C" void (*openrac_game_new_game)(void) = nullptr;
using namespace openrac;

// Returns the OPENRAC_OVERLAY_* bit of the game's phase `phase`; 0 for a phase nothing is drawn
// over.
std::uint32_t overlay_bit(int phase) {
    // Only play and the game's menus are drawn over; loading and other phases are not.
    switch (phase) {
        case OPENRAC_PLAY_PLAYING:  // in play
            return OPENRAC_OVERLAY_PLAYING;
        case OPENRAC_PLAY_MENU:  // in the game's menus
            return OPENRAC_OVERLAY_MENU;
        default:  // any other phase
            return 0;
    }
}

namespace {

// openrac_script_hook_id's body: the binding's aliases are sorted, so by halves.
const char* permanent_hook_id(const openrac_script_binding* binding, const char* name) {
    // With no binding or no alias table, every name is its own id.
    if (binding == nullptr || name == nullptr || binding->aliases == nullptr) {
        return name;
    }

    int low = 0;
    int high = binding->alias_count - 1;

    // Ends when the alias is found or the range is empty.
    while (low <= high) {
        const int mid = low + (high - low) / 2;
        const int c = std::strcmp(binding->aliases[mid].alias, name);

        // The alias names a hook point: its id is the permanent one.
        if (c == 0) {
            return binding->aliases[mid].id;
        }

        // Keep the half the name sorts into.
        if (c < 0) {
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }

    return name;
}

}  // namespace

// A hook point's permanent id from any of its names (openrac/script_binding.h). An exception is
// reported to the log and gives `name` back, the contract's answer for a name with no alias
// (CODING_CONVENTIONS.md, section 13.4).
extern "C" const char* openrac_script_hook_id(
    const openrac_script_binding* binding, const char* name
) {
    return c_boundary::call("openrac_script_hook_id", name, [&] {
        return permanent_hook_id(binding, name);
    });
}

namespace openrac::mods {

using namespace detail;

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mods' free functions carry no state pointer (11.4)

bool g_frame_callbacks = false;

namespace detail {

const Host* g_host = nullptr;

// The host as the program gave it, kept when no mod loads (g_host is then null): the test save
// states (debug_savestates) need its savestate calls whatever the mods do.
const Host* g_savestate_host = nullptr;

// A hook point's id from one of its names, through the game's binding (none: the name).
const char* hook_id(const Host& host, const char* name) {
    return openrac_script_hook_id(host.scripts, name);
}

std::vector<OverlayCallback> g_overlays;

openrac_mod* g_loading = nullptr;  // the mod whose openrac_mod_load runs: hooks are taken then only
// RAC1 has 38 native weapon ammo counters (152 bytes in weapon_ammo_counts).
std::array<const openrac_mod*, 38> g_rac1_item_owners{};

// A weapon a mod shows in rac1's weapon menus (api_rac1_weapon_ui_add, for a native weapon).
struct WeaponUiEntry {
    const openrac_mod* mod;  // The mod that added it.
    std::uint32_t id;        // The weapon's item id, 1 to 36.
};

// The weapons the mods show in the weapon menus, in the order added. The game's thread only.
std::vector<WeaponUiEntry> g_weapon_ui;
// The mod whose overlay callback runs (the window thread), null between them.
const openrac_mod* g_overlay_mod = nullptr;
std::vector<std::unique_ptr<openrac_mod>> g_loaded;
std::vector<fs::path> g_asset_roots;  // the loaded mods' assets folders, the last loaded first
std::vector<FrameCallback> g_frames;
std::vector<PadCallback> g_pads;
PlayQueries g_play_queries;
std::vector<MenuCallback> g_menus;
std::vector<DeveloperMenu> g_developer_menus;
// The pages of the game's own menus and the main-menu items (interface 1.7); the page on the
// screen (-1 none), whether a question is open on it, whether the title's main menu is (since
// 1.9 a mod opens its main-menu item's page from it), and what the mods asked of the screen.
std::vector<UiPageCallback> g_ui_pages;
std::vector<UiMainItem> g_ui_main;
std::vector<UiPauseItem> g_ui_pause;
int g_ui_shown = -1;
bool g_ui_question = false;
bool g_ui_main_menu = false;
UiRequests g_ui_requests;
// The mod whose menu page callback runs now: its drawing reaches the page, anyone else's is
// ignored.
openrac_mod* g_drawing = nullptr;
std::vector<TickBoundaryCallback> g_tick_boundaries;
openrac_mod* g_tick_mod = nullptr;
bool g_in_tick_boundary = false;
// Set when a tick boundary callback loaded a snapshot: the callbacks after it do not run that tick.
bool g_state_restored = false;
// The views and the Vulkan device setup (interface 1.4): one mod's each, none while its mod is
// null.
openrac_view_source g_views{};
openrac_mod* g_views_mod = nullptr;
openrac_vulkan_setup g_vulkan{};
openrac_mod* g_vulkan_mod = nullptr;
// True when a loaded mod's manifest asks for the Vulkan queue (vulkan_queue). Set by load.
bool g_vulkan_queue_declared = false;
// The loaded mods' libraries, for a crash report to name. Set by load, cleared by reset.
std::vector<crash::ModImage> g_images;
// The table the mods are given, filled once by fill_api.
openrac_api g_api;
// The same table for a mod not allowed native Vulkan: its graphics call hides the Vulkan handles.
openrac_api g_api_without_native_vulkan;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// A number for this run of the program, so a snapshot of another run is loaded cold. Set once at
// start.
const std::uint64_t kSnapshotSession = [] {
    const auto clock =
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&g_api));
    return clock ^ address;
}();

// The head of a snapshot (openrac_api.savestate_save). Guest memory, the allocation records and
// the game's extra state follow it, in that order.
struct SnapshotHeader {
    char magic[8];                               // kSnapshotMagic.
    std::uint32_t version;                       // kSnapshotVersion.
    std::uint32_t header_size;                   // The size of this header.
    std::uint64_t frame;                         // The program's frame count.
    std::uint64_t session;                       // kSnapshotSession of the run that saved it.
    std::uint32_t metadata_size;                 // The bytes of allocation records used.
    openrac_guest_allocation_state allocations;  // The guest allocator's state.
    gaddr stack_pointer;                         // The guest stack pointer.
    // The rest of SavestateRuntime.
    gaddr display_chain;
    unsigned draws;
    bool reports_draws;
    bool vsync_since_kick;
    std::int32_t overlay;
    // The game, the disc and the build that saved it: another of any is refused.
    char game[16];
    char disc[16];
    char build[32];
};

// The first bytes and the layout version of a snapshot; a change of SnapshotHeader moves the
// version on.
constexpr char kSnapshotMagic[8] = {'O', 'R', 'A', 'C', 'S', 'T', '1', '\0'};
constexpr std::uint32_t kSnapshotVersion = 5;

// Returns the bytes of a snapshot of `host`'s game (any game whose host fills the savestate calls);
// 0 where it has none. The mods' calls (snapshot_size and the rest below) allow rac1 only; the test
// save states (OPENRAC_SAVESTATE_SAVE / _LOAD, debug_savestates) use these for every game.
std::size_t snapshot_size_of(const Host* host) {
    // Only with every host call to make one.
    if (host == nullptr || host->capture_savestate_runtime == nullptr
        || host->restore_savestate_runtime == nullptr || host->savestate_extra_size == nullptr
        || host->savestate_extra_save == nullptr || host->savestate_extra_load == nullptr
        || host->prepare_cold_savestate == nullptr) {
        return 0;
    }

    return sizeof(SnapshotHeader) + runtime::Memory::snapshot_size()
           + openrac_guest_snapshot_metadata_capacity() + host->savestate_extra_size();
}

// Writes a snapshot of `host`'s game into `output` of `size` bytes. 0 when done, -1 when not.
int snapshot_save_of(const Host* host, void* output, std::size_t size) {
    // A snapshot goes into a buffer of the exact size.
    if (output == nullptr || snapshot_size_of(host) == 0 || size != snapshot_size_of(host)
        || host->loaded_level == nullptr) {
        return -1;
    }

    SavestateRuntime state{};

    // The program could not give its tick state.
    if (!host->capture_savestate_runtime(&state)) {
        return -1;
    }

    SnapshotHeader header{};

    std::memcpy(header.magic, kSnapshotMagic, sizeof(kSnapshotMagic));
    header.version = kSnapshotVersion;
    header.header_size = sizeof(header);
    header.frame = state.frame;
    header.session = kSnapshotSession;
    openrac_guest_get_allocation_state(&header.allocations);
    header.stack_pointer = openrac_guest_sp;
    header.display_chain = state.display_chain;
    header.draws = state.draws;
    header.reports_draws = state.reports_draws;
    header.vsync_since_kick = state.vsync_since_kick;
    header.overlay = state.overlay;
    std::snprintf(header.game, sizeof(header.game), "%s", host->game.c_str());
    std::snprintf(header.disc, sizeof(header.disc), "%s", host->version.c_str());
    std::snprintf(header.build, sizeof(header.build), "%s", build_info::commit());
    auto* bytes = static_cast<std::uint8_t*>(output);
    const std::size_t memory_size = runtime::Memory::snapshot_size();
    std::size_t metadata_size = 0;
    const std::size_t allocation_capacity = openrac_guest_snapshot_metadata_capacity();
    const std::size_t extra_size = host->savestate_extra_size();

    // Memory, then allocation records, then the game's extra state; any failure spoils it.
    if (!runtime::Memory::get().save_snapshot(std::span(bytes + sizeof(header), memory_size))
        || openrac_guest_snapshot_metadata_save(
               bytes + sizeof(header) + memory_size, allocation_capacity, &metadata_size
           ) != 0
        || host->savestate_extra_save(
               bytes + sizeof(header) + memory_size + allocation_capacity, extra_size
           ) != 0) {
        return -1;
    }

    // The header keeps the records' size in 32 bits.
    if (metadata_size > std::numeric_limits<std::uint32_t>::max()) {
        return -1;
    }

    header.metadata_size = static_cast<std::uint32_t>(metadata_size);
    std::memcpy(bytes, &header, sizeof(header));

    return 0;
}

// True when a snapshot of `host`'s game may be loaded: with every host call, and `input` of a `size`
// a snapshot has.
bool can_load_snapshot(const Host* host, const void* input, std::size_t size) {
    // Every host call, and a size a snapshot has.
    if (input == nullptr || snapshot_size_of(host) == 0 || host->loaded_level == nullptr
        || host->savestate_extra_size == nullptr || host->savestate_extra_load == nullptr
        || host->prepare_cold_savestate == nullptr
        || size < sizeof(SnapshotHeader) + runtime::Memory::snapshot_size()
        || size > sizeof(SnapshotHeader) + runtime::Memory::snapshot_size()
                      + openrac_guest_snapshot_metadata_capacity() + host->savestate_extra_size()
        || host->restore_savestate_runtime == nullptr) {
        return false;
    }

    return true;
}

// True when `header` is of this layout, `host`'s game, disc and build, its values can be restored, and the
// snapshot's `size` is the one it says.
bool snapshot_header_fits(const Host* host, const SnapshotHeader& header, std::size_t size) {
    // Refuse another layout, game, disc or build, and a header whose values cannot be restored.
    if (std::memcmp(header.magic, kSnapshotMagic, sizeof(kSnapshotMagic)) != 0
        || header.version != kSnapshotVersion || header.header_size != sizeof(header)
        || std::strncmp(header.game, host->game.c_str(), sizeof(header.game)) != 0
        || std::strncmp(header.disc, host->version.c_str(), sizeof(header.disc)) != 0
        || std::strncmp(header.build, build_info::commit(), sizeof(header.build)) != 0
        || header.metadata_size < sizeof(std::uint32_t)
        || header.metadata_size > openrac_guest_snapshot_metadata_capacity()
        || size
               != sizeof(SnapshotHeader) + runtime::Memory::snapshot_size()
                      + openrac_guest_snapshot_metadata_capacity() + host->savestate_extra_size()
        || header.frame > static_cast<std::uint64_t>(std::numeric_limits<long>::max())
        || header.stack_pointer < GUEST_STACK_BOTTOM || header.stack_pointer > GUEST_STACK_TOP) {
        return false;
    }

    return true;
}

// Sets up the level programs of the overlay of `header`, a snapshot of another run, from its
// allocation records at `allocation_metadata`; fills `header.allocations`. False when refused.
bool prepare_cold_load(
    const Host* host, SnapshotHeader& header, const std::uint8_t* allocation_metadata
) {
    // Validate and install the target allocation maps before changing the
    // current overlay or guest memory. The loader rejects malformed
    // metadata without leaving the running game half-switched.
    if (openrac_guest_snapshot_metadata_load(
            allocation_metadata, header.metadata_size, &header.allocations
        )
        != 0) {
        return false;
    }

    host->prepare_cold_savestate(header.overlay);

    // A snapshot taken in a level needs that level's program loaded and restored.
    if (header.overlay >= 0 && !openrac_guest_prepare_level_program(header.overlay)) {
        return false;
    }

    // The level program would not restore to the snapshot's state.
    if (header.overlay >= 0 && openrac_guest_restore_level_program(header.overlay) != 0) {
        return false;
    }

    return true;
}

// Loads the snapshot `input` of `size` bytes into `host`'s game. 0 when done, -1 when refused;
// a cold load of another run may fail after it has changed the level programs.
int snapshot_load_of(const Host* host, const void* input, std::size_t size) {
    // Every host call, and a size a snapshot has.
    if (!can_load_snapshot(host, input, size)) {
        return -1;
    }

    SnapshotHeader header{};

    std::memcpy(&header, input, sizeof(header));

    // Refuse another layout, game, disc or build, and a header whose values cannot be restored.
    if (!snapshot_header_fits(host, header, size)) {
        return -1;
    }

    const auto* bytes = static_cast<const std::uint8_t*>(input);
    const bool cold = header.session != kSnapshotSession;
    const std::size_t memory_size = runtime::Memory::snapshot_size();
    const auto* allocation_metadata = bytes + sizeof(header) + memory_size;
    const std::size_t allocation_capacity = openrac_guest_snapshot_metadata_capacity();
    const auto* extra = allocation_metadata + allocation_capacity;

    // A snapshot of another run needs the level programs of its overlay set up first.
    if (cold) {
        // The overlay's level programs would not be set up or restored.
        if (!prepare_cold_load(host, header, allocation_metadata)) {
            return -1;
        }
    }

    // Guest memory first, then the game's extra state.
    if (!runtime::Memory::get().restore_snapshot(
            std::span(bytes + sizeof(header), memory_size), header.allocations
        )) {
        return -1;
    }

    // The game refused its extra state.
    if (host->savestate_extra_load(extra, host->savestate_extra_size()) != 0) {
        return -1;
    }

    openrac_guest_sp = header.stack_pointer;
    const SavestateRuntime state{
        header.frame,
        header.display_chain,
        header.draws,
        header.reports_draws,
        header.vsync_since_kick,
        header.overlay,
    };
    host->restore_savestate_runtime(&state);

    return 0;
}

// Returns the bytes of a snapshot of the running game for the mods' calls (interface 1.6): rac1's PAL
// and NTSC discs only; 0 elsewhere.
std::size_t snapshot_size() {
    // Only rac1's PAL and NTSC discs have snapshots for the mods.
    if (g_host == nullptr || g_host->game != "rac1"
        || (g_host->version != "pal" && g_host->version != "ntsc")) {
        return 0;
    }

    return snapshot_size_of(g_host);
}

// A mod's snapshot of the running game into `output` of `size` bytes. 0 when done, -1 when not.
int snapshot_save(void* output, std::size_t size) {
    // Taken only from a tick boundary callback.
    if (!g_in_tick_boundary || g_tick_mod == nullptr || snapshot_size() == 0) {
        return -1;
    }

    return snapshot_save_of(g_host, output, size);
}

// A mod's load of the snapshot `input` of `size` bytes. 0 when done, -1 when refused.
int snapshot_load(const void* input, std::size_t size) {
    // Loaded only from a tick boundary callback.
    if (!g_in_tick_boundary || g_tick_mod == nullptr || snapshot_size() == 0) {
        return -1;
    }

    const int result = snapshot_load_of(g_host, input, size);

    // The tick is then the restored one.
    if (result == 0) {
        g_state_restored = true;
    }

    return result;
}

// ---- The interface's functions ----

const SettingValue* setting(openrac_mod* mod, const char* key, SettingType a, SettingType b) {
    // A call from no mod or with no key has no setting.
    if (mod == nullptr || key == nullptr) {
        return nullptr;
    }

    const auto it = mod->settings.find(key);

    // A setting of another type is refused as if it were missing.
    if (it == mod->settings.end() || (it->second.type != a && it->second.type != b)) {
        return nullptr;
    }

    return &it->second;
}

// Lets the mods' rac1 weapons read pad `port`'s report (mod_weapon_native.inc).
void native_weapon_pad(int port, unsigned char* report, int size);

// Runs the mods' pad callbacks on pad `port`'s report of `size` bytes, which they may change.
void run_pads(int port, unsigned char* report, int size) {
    // In load order: each mod sees the report as the mods before it left it.
    for (const PadCallback& c : g_pads) {
        c.fn(c.user, port, report, size);
    }

    native_weapon_pad(port, report, size);
}

// The mod's developer menu item of `action`, or null.
DeveloperMenuItem* developer_menu_item(openrac_mod* mod, std::uint32_t action) {
    // A mod's action numbers mean something only in its own tabs.
    for (DeveloperMenu& menu : g_developer_menus) {
        // Another mod may use the same action numbers.
        if (menu.mod != mod) {
            continue;
        }

        const auto item = std::find_if(
            menu.items.begin(), menu.items.end(), [action](const DeveloperMenuItem& entry) {
                return entry.action == action;
            }
        );

        // Action numbers are unique within a mod, so the first match is the one.
        if (item != menu.items.end()) {
            return &*item;
        }
    }

    return nullptr;
}

bool native_vulkan_allowed(const mods::Manifest& manifest) {
    return manifest.api_minor < 20 || manifest.vulkan_queue;
}

// Returns the graphics context with the Vulkan handles hidden, for a mod not allowed native Vulkan:
// the backend is named, nothing else.
const openrac_graphics* api_graphics_without_native_vulkan() {
    static const openrac_graphics vulkan = [] {
        openrac_graphics info{};
        info.size = sizeof(openrac_graphics);
        info.backend = OPENRAC_GRAPHICS_VULKAN;
        return info;
    }();
    const openrac_graphics* graphics = api_graphics();

    // A backend other than Vulkan has no handles to hide.
    return graphics->backend == OPENRAC_GRAPHICS_VULKAN ? &vulkan : graphics;
}

// `mod`'s page `page`, or null.
UiPageCallback* mod_page(openrac_mod* mod, int page) {
    // A page number past the list is no page.
    if (mod == nullptr || page < 0 || page >= static_cast<int>(g_ui_pages.size())) {
        return nullptr;
    }

    UiPageCallback& p = g_ui_pages[static_cast<std::size_t>(page)];

    // A mod may not touch another mod's page.
    return p.mod == mod ? &p : nullptr;
}

// A cursor kept on an item it takes: the last when past the end, else the nearest below, else
// above; 0 when it takes none.
int settle_cursor(const UiPage& page, int cursor) {
    const int count = static_cast<int>(page.items.size());

    cursor = std::clamp(cursor, 0, std::max(count - 1, 0));

    // The nearest item that takes the cursor, at it or below.
    for (int i = cursor; i < count; ++i) {
        // The first such item met is the nearest.
        if (takes_cursor(page.items[static_cast<std::size_t>(i)])) {
            return i;
        }
    }

    // None below: the nearest above.
    for (int i = cursor - 1; i >= 0; --i) {
        // The first such item met is the nearest.
        if (takes_cursor(page.items[static_cast<std::size_t>(i)])) {
            return i;
        }
    }

    return 0;
}

// ---- The mods a party has to agree on (interface 1.14) ----

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the mods' free functions carry no state pointer (11.4)
bool g_party_replay = false;

// A setting's value as text: the same value, the same text in every game. A float by the shortest
// text that reads back as it, so nothing of a machine's formatting comes into it.
std::string setting_text(const SettingValue& v) {
    // Each type has its JSON spelling; a string or a key list is its own text.
    switch (v.type) {
        case SettingType::Bool:  // true or false
            return v.b ? "true" : "false";
        case SettingType::Int:  // decimal
            return std::to_string(v.i);
        case SettingType::Float:  // shortest round trip
            return std::format("{}", v.f);
        case SettingType::Choice:  // a choice, a string or keys
        case SettingType::String:
        case SettingType::Keybind:
        default:
            return v.s;
    }
}

// ---- Interface 1.14: calls of the port as a whole that a shared game needs. Each answers
// "unknown" until its package fills it in. ----

// ---- A mod's settings set from the game, and the launcher's changes (interface 1.15) ----

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mods' free functions carry no state pointer (11.4)

// The mods' settings callbacks (openrac_api.on_settings), in load order. The game's thread only.
std::vector<SettingsCallback> g_settings_callbacks;
// The list's time when the port last read or wrote it, and the ticks until it looks again (about a
// second at 60 ticks a second).
std::optional<fs::file_time_type> g_list_seen;
int g_list_wait = 0;
constexpr int kListTicks = 60;
// True once the log has said the list could not be written, so it says so once.
bool g_list_unwritten_said = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

std::string quoted(std::string_view s);
// Reads the file `path` whole into `out`. False when it cannot be read.
bool read_text(const fs::path& path, std::string& out);

// A JSON number as text: an integer without a fraction, else the shortest text that reads back.
std::string number_text(double d) {
    // Below 1e15 a whole double is exact as a 64-bit integer, and JSON readers keep it whole.
    if (std::isfinite(d) && std::floor(d) == d && std::fabs(d) < 1e15) {
        return std::format("{}", static_cast<std::int64_t>(d));
    }

    return std::format("{}", d);
}

// `v` as JSON text, two spaces a level from `depth`; `replace` (a value inside `v`) written as
// `replacement` instead.
void write_json(
    std::string& out,
    const json::Value& v,
    int depth,
    const json::Value* replace,
    const std::string& replacement
);

// Writes the array `v` as write_json does, at `depth`: one item a line, a level deeper.
void write_json_array(
    std::string& out,
    const json::Value& v,
    int depth,
    const json::Value* replace,
    const std::string& replacement
) {
    // An empty array stays on one line, as the launcher writes it.
    if (v.items().empty()) {
        out += "[]";
        return;
    }

    const std::string in(static_cast<std::size_t>(2 * (depth + 1)), ' ');
    const std::string at(static_cast<std::size_t>(2 * depth), ' ');

    out += "[\n";

    // A comma after each item but the last.
    for (std::size_t i = 0; i < v.items().size(); ++i) {
        out += in;
        write_json(out, v.items()[i], depth + 1, replace, replacement);
        out += i + 1 < v.items().size() ? ",\n" : "\n";
    }

    out += at + "]";
}

// Writes the object `v` as write_json does, at `depth`: one member a line, a level deeper.
void write_json_object(
    std::string& out,
    const json::Value& v,
    int depth,
    const json::Value* replace,
    const std::string& replacement
) {
    // An empty object stays on one line, as the launcher writes it.
    if (v.members().empty()) {
        out += "{}";
        return;
    }

    const std::string in(static_cast<std::size_t>(2 * (depth + 1)), ' ');
    const std::string at(static_cast<std::size_t>(2 * depth), ' ');

    out += "{\n";
    std::size_t i = 0;

    // A comma after each member but the last.
    for (const auto& [key, member] : v.members()) {
        out += in + mods::quoted(key) + ": ";
        write_json(out, member, depth + 1, replace, replacement);
        out += ++i < v.members().size() ? ",\n" : "\n";
    }

    out += at + "}";
}

void write_json(
    std::string& out,
    const json::Value& v,
    int depth,
    const json::Value* replace,
    const std::string& replacement
) {
    // The value being changed is written as its new text, not as stored.
    if (&v == replace) {
        out += replacement;
        return;
    }

    // Each type in its JSON form; arrays and objects one item a line, indented a level deeper.
    switch (v.type()) {
        case json::Value::Type::Null:  // null
            out += "null";
            break;
        case json::Value::Type::Bool:  // true or false
            out += v.boolean() ? "true" : "false";
            break;
        case json::Value::Type::Number:  // a number
            out += number_text(v.number());
            break;
        case json::Value::Type::String:  // a string
            out += mods::quoted(v.string());
            break;
        case json::Value::Type::Array:  // an array
            write_json_array(out, v, depth, replace, replacement);
            break;
        case json::Value::Type::Object:  // an object
            write_json_object(out, v, depth, replace, replacement);
            break;
    }
}

// Returns mod `id`'s entry in the list, the first with that id (as parse_list has it); null when
// there is none.
const json::Value* list_entry(const json::Value& list, std::string_view id) {
    // The mod's entry, by its id.
    for (const json::Value& m : list["mods"].items()) {
        // An entry with no id string is not this mod's.
        if (m["id"].is_string() && m["id"].string() == id) {
            return &m;  // the first place counts, as parse_list has it
        }
    }

    return nullptr;
}

// Returns the settings object of the list entry `entry` as text at its place (four levels down),
// its settings as they were with `key` set to `literal` (JSON text), added when it has none.
std::string entry_settings_text(
    const json::Value& entry, const std::string& key, const std::string& literal
) {
    std::map<std::string, std::string, std::less<>> settings;

    // The settings it had are kept, each at the depth of an entry's settings (4).
    if (const json::Value& had = entry["settings"]; had.is_object()) {
        // Each in the order the reader keeps them.
        for (const auto& [name, member] : had.members()) {
            std::string value;

            write_json(value, member, 4, nullptr, {});
            settings[name] = value;
        }
    }

    settings[key] = literal;
    std::string text = "{\n";
    std::size_t i = 0;

    // Settings are indented eight spaces, four levels; a comma after each but the last.
    for (const auto& [name, value] : settings) {
        text +=
            "        " + mods::quoted(name) + ": " + value + (++i < settings.size() ? ",\n" : "\n");
    }

    return text + "      }";
}

// Returns the list entry `entry` written again at its place (two levels down: the list, "mods"),
// its other members as they were and `settings` (the text of its settings object) as its
// settings.
std::string entry_text(const json::Value& entry, std::string settings) {
    std::map<std::string, std::string, std::less<>> members;

    // The entry's other members, each at the depth of an entry's member (3).
    for (const auto& [name, member] : entry.members()) {
        std::string value;

        write_json(value, member, 3, nullptr, {});
        members[name] = value;
    }

    members["settings"] = std::move(settings);
    std::string text = "{\n";
    std::size_t i = 0;

    // Members are indented six spaces, three levels; a comma after each but the last.
    for (const auto& [name, value] : members) {
        text +=
            "      " + mods::quoted(name) + ": " + value + (++i < members.size() ? ",\n" : "\n");
    }

    return text + "    }";
}

// The list's text with mod `id`'s setting `key` set to `literal` (JSON text), every other mod,
// setting and member as it was (an object's members in the order the reader keeps them); empty
// when the list has no entry for the mod.
std::string list_with(
    const json::Value& list, std::string_view id, const std::string& key, const std::string& literal
) {
    const json::Value* entry = list_entry(list, id);

    // An entry that is not an object has no members to write.
    if (entry == nullptr || !entry->is_object()) {
        return {};
    }

    std::string out;

    write_json(out, list, 0, entry, entry_text(*entry, entry_settings_text(*entry, key, literal)));

    return out + "\n";
}

// Writes the mod's setting into the launcher's list; false, and why, when it cannot.
bool write_setting(
    const openrac_mod& mod, const std::string& key, const std::string& literal, std::string& why
) {
    // Purist mode and a run with no launcher list have nowhere to keep it.
    if (g_host == nullptr || g_host->purist || g_host->list.empty()) {
        why = "no list of mods in this run";
        return false;
    }

    const fs::path& path = g_host->list;
    std::string text;
    json::Value list;
    std::string error;

    // A list that is not JSON with a "mods" array is not rewritten.
    if (!read_text(path, text) || !json::parse(text, list, error) || !list["mods"].is_array()) {
        why = log::tidy(path.string()) + " cannot be read";
        return false;
    }

    const std::string next = list_with(list, mod.id, key, literal);

    // The list has no entry for this mod.
    if (next.empty()) {
        why = log::tidy(path.string()) + " has no entry for it";
        return false;
    }

    // Written beside and moved into place, as the launcher writes it, so neither reads half.
    fs::path temporary = path;

    temporary += ".port.tmp";
    {
        std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
        f << next;

        // The disc is full or the folder cannot be written.
        if (!f) {
            why = log::tidy(temporary.string()) + " cannot be written";
            return false;
        }
    }
    std::error_code e;

    fs::rename(temporary, path, e);

    // The old list stays; the half step is taken away.
    if (e) {
        fs::remove(temporary, e);
        why = log::tidy(path.string()) + " cannot be replaced";
        return false;
    }

    // The port's own write is not a change of the launcher's to tell.
    g_list_seen = fs::last_write_time(path, e);

    // With no time, the next look reads the list again.
    if (e) {
        g_list_seen.reset();
    }

    return true;
}

// Sets setting `key`, of type `a` or `b`, from `literal` (JSON text) for this run and in the list.
int set_setting(
    openrac_mod* mod, const char* key, SettingType a, SettingType b, const std::string& literal
) {
    // A call from no mod or with no key sets nothing.
    if (mod == nullptr || key == nullptr) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::vector<Setting>& declared = mod->manifest.settings;

    const auto it = std::find_if(declared.begin(), declared.end(), [&](const Setting& d) {
        return d.key == key;
    });

    // Only a setting the manifest declares, of this type and for this game, may be set.
    if (it == declared.end() || (it->type != a && it->type != b)
        || (g_host != nullptr && !setting_for_game(*it, g_host->game))) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    json::Value v;
    std::string error;
    SettingValue value;

    // A value the setting cannot take is refused, as the manifest's own would be.
    if (!json::parse(literal, v, error) || !setting_value(*it, v, value)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    mod->settings[key] = value;

    // A built-in has no entry in the list: the program keeps its settings.
    if (mod->built_in) {
        // With no writer the value lasts this run only.
        if (g_host != nullptr && g_host->built_in_write != nullptr) {
            g_host->built_in_write(mod->id, key, setting_text(value));
        }

        return OPENRAC_HOOK_OK;
    }

    std::string why;

    // The value holds for this run either way; the log says once when it cannot be kept.
    if (!write_setting(*mod, key, literal, why) && !g_list_unwritten_said) {
        log::warn("mod {}: setting \"{}\" kept for this run only: {}", mod->id, key, why);
        g_list_unwritten_said = true;
    }

    return OPENRAC_HOOK_OK;
}

// Returns `mod`'s settings now, for a script mod's copy; null for no mod.
const std::map<std::string, SettingValue>* settings_of(openrac_mod* mod) {
    return mod != nullptr ? &mod->settings : nullptr;
}

bool same(const SettingValue& x, const SettingValue& y) {
    return x.type == y.type && x.b == y.b && x.i == y.i && x.f == y.f && x.s == y.s;
}

// Gives `mod` the settings `now` and tells it, when they differ from its own.
void take_settings(openrac_mod* mod, std::map<std::string, SettingValue> now, const char* where) {
    const bool changed =
        now.size() != mod->settings.size()
        || !std::equal(
            now.begin(), now.end(), mod->settings.begin(), [](const auto& x, const auto& y) {
                return x.first == y.first && same(x.second, y.second);
            }
        );

    // Values the mod already has are no change to tell it of.
    if (!changed) {
        return;
    }

    mod->settings = std::move(now);
    log::info("mod {}: its settings changed in {}", mod->id, where);

    // Its callbacks run in the order they were asked for.
    for (const SettingsCallback& c : g_settings_callbacks) {
        // A mod is told only of its own settings.
        if (c.mod == mod) {
            c.fn(c.user);
        }
    }
}

// Returns a built-in's settings `text` (by key, as the program keeps them) as JSON values, by the
// types `manifest` declares.
std::map<std::string, json::Value> built_in_values(
    const Manifest& manifest, const std::map<std::string, std::string>& text
);

// The built-ins' settings again when the launcher changed them while the game runs.
void follow_built_ins() {
    std::map<std::string, std::map<std::string, std::string>> text;

    // Nothing changed since the last look, or the program cannot reread them.
    if (g_host->built_in_reread == nullptr || !g_host->built_in_reread(text)) {
        return;
    }

    // Each loaded built-in takes its own settings from what was reread.
    for (const auto& loaded : g_loaded) {
        openrac_mod* mod = loaded.get();
        const auto it = text.find(mod->id);

        // Mods of the launcher's list follow the list, not the program's file.
        if (!mod->built_in || it == text.end()) {
            continue;
        }

        std::vector<std::string> notes;

        take_settings(
            mod,
            resolve_settings(
                mod->manifest, built_in_values(mod->manifest, it->second), notes, g_host->game
            ),
            "the settings file"
        );
    }
}

// About once a second while a mod asked to be told: the list read again when it changed, and each
// such mod whose settings it now gives other values told, after they are its.
void follow_list() {
    // No mod asked to be told, or the second has not passed yet.
    if (g_settings_callbacks.empty() || g_host == nullptr || --g_list_wait > 0) {
        return;
    }

    g_list_wait = kListTicks;
    follow_built_ins();

    // With no launcher list there is nothing else to follow.
    if (g_host->purist || g_host->list.empty()) {
        return;
    }

    std::error_code e;
    const fs::file_time_type stamp = fs::last_write_time(g_host->list, e);

    // The list is unchanged since it was last read or written here.
    if (e || (g_list_seen && *g_list_seen == stamp)) {
        return;
    }

    std::string text;
    std::vector<ListEntry> list;
    std::string error;

    // A list that does not read is left until it changes again.
    if (!read_text(g_host->list, text) || !parse_list(text, list, error)) {
        return;  // half written by the launcher: read again when it changes
    }

    g_list_seen = stamp;

    // Each loaded mod that asked to be told takes its entry's settings.
    for (const auto& loaded : g_loaded) {
        openrac_mod* mod = loaded.get();

        const bool told = std::any_of(
            g_settings_callbacks.begin(),
            g_settings_callbacks.end(),
            [&](const SettingsCallback& c) { return c.mod == mod; }
        );
        const auto entry = std::find_if(list.begin(), list.end(), [&](const ListEntry& l) {
            return l.id == mod->id;
        });

        // A mod that did not ask, or that the list no longer has, keeps its settings.
        if (!told || entry == list.end()) {
            continue;
        }

        std::vector<std::string> notes;

        take_settings(
            mod,
            resolve_settings(mod->manifest, entry->settings, notes, g_host->game),
            "the launcher's list"
        );
    }
}

// ---- A mod's data kept with the game's saves (interface 1.16) ----
//
// Each mod's data for the game in progress lives here, by the mod's id. lib/mc.c tells of each save
// the game writes (save_written: every mod's data beside it, `<save>.moddata`) and of each save it
// reads whole (save_read: that file's data kept aside). The game in progress takes it once the
// game plays that save (follow_saves, after a tick: the play host's save_slot_current, which also
// says a new game started after it). The save file itself is never touched, and the file beside it
// is hidden from the game (mc.c's host_only), as the save mark is.
//
// The file: {"format": 1, "mods": {"<id>": {"version": "<version>", "data": "<base64>"}}}.

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mods' free functions carry no state pointer (11.4)

// The mods' save data callbacks (openrac_api.on_save_data), in load order. The game's thread only.
std::vector<SaveDataCallback> g_save_data_callbacks;
// The game in progress's data, by mod id; the data of the save the game read whole last, its slot,
// and how many such reads there were and which one the game in progress took.
std::map<std::string, std::vector<std::uint8_t>, std::less<>> g_save_data;
std::map<std::string, std::vector<std::uint8_t>, std::less<>> g_save_read_data;
int g_save_read_slot = -1;
std::uint32_t g_save_reads = 0;
std::uint32_t g_save_taken = 0;
// The slot of the save the game in progress plays, -1 for a new game (or none).
int g_save_playing = -1;
// A new game started (the host said so): the mods are told at the next tick.
bool g_save_new_game = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The 64 letters of base64 (RFC 4648), by value.
constexpr std::string_view kBase64 =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Returns `bytes` as base64 text, padded with '='.
std::string base64(const std::vector<std::uint8_t>& bytes) {
    std::string out;

    // Every 3 bytes become 4 letters.
    out.reserve((bytes.size() + 2) / 3 * 4);

    // Each 3 bytes are one 24-bit number, read 6 bits a letter; missing bytes are zero and padded.
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t n = (std::uint32_t{bytes[i]} << 16)
                                | (i + 1 < bytes.size() ? std::uint32_t{bytes[i + 1]} << 8 : 0u)
                                | (i + 2 < bytes.size() ? std::uint32_t{bytes[i + 2]} : 0u);
        out += kBase64[(n >> 18) & 63u];
        out += kBase64[(n >> 12) & 63u];
        out += i + 1 < bytes.size() ? kBase64[(n >> 6) & 63u] : '=';
        out += i + 2 < bytes.size() ? kBase64[n & 63u] : '=';
    }

    return out;
}

// False for text that is not base64 (padding only at the end).
bool unbase64(std::string_view text, std::vector<std::uint8_t>& out) {
    out.clear();

    // Base64 comes in groups of 4 letters.
    if (text.size() % 4 != 0) {
        return false;
    }

    std::uint32_t n = 0;
    int bits = 0;
    std::size_t pad = 0;

    // Each letter adds 6 bits; a byte is taken out whenever 8 have gathered.
    for (const char c : text) {
        // Padding carries no bits.
        if (c == '=') {
            ++pad;
            continue;
        }

        const std::size_t v = kBase64.find(c);

        // A letter outside the alphabet, or one after the padding, is not base64.
        if (v == std::string_view::npos || pad != 0) {
            return false;
        }

        n = (n << 6) | static_cast<std::uint32_t>(v);
        bits += 6;

        // A whole byte has gathered.
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((n >> bits) & 0xFFu));
        }
    }

    return pad <= 2;
}

// Returns the path of the mods' data file beside the save at `save`.
fs::path save_data_path(const char* save) {
    return fs::path(save).concat(".moddata");
}

// lib/mc.c: the game has written the save at `path`. Every loaded mod's data goes beside it,
// written whole (a hidden file renamed over it); a save with none, or a blank slot, keeps none.
void save_written(const char* path, int players) {
    const fs::path file = save_data_path(path);
    std::error_code e;
    std::string members;

    // One member a mod, in load order.
    for (const auto& loaded : g_loaded) {
        const auto data = g_save_data.find(loaded->id);

        // A mod with no data for this game has no member.
        if (data == g_save_data.end() || data->second.empty()) {
            continue;
        }

        members += std::format(
            "{}\n    {}: {{\"version\": {}, \"data\": {}}}",
            members.empty() ? "" : ",",
            mods::quoted(loaded->id),
            mods::quoted(loaded->version),
            mods::quoted(base64(data->second))
        );
    }

    // With no data, or a blank slot, an old file beside the save would be wrong: it goes.
    if (members.empty() || players == 0) {
        fs::remove(file, e);
        return;
    }

    // Hidden from the game while it is written (a leading dot), then in place whole.
    const fs::path temp = file.parent_path() / ("." + file.filename().string() + ".tmp");

    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << "{\"format\": 1, \"mods\": {" << members << "\n}}\n";

        // The disc is full or the folder cannot be written.
        if (!out) {
            log::warn("the mods' data was not written beside {}", path);
            return;
        }
    }
    fs::rename(temp, file, e);

    // The old file stays; the hidden one is taken away.
    if (e) {
        fs::remove(temp, e);
        log::warn("the mods' data was not written beside {}", path);
    }
}

// lib/mc.c: the game has read the save at `path` whole (Load Game): the data beside it is
// kept aside until the game plays that save (follow_saves).
void save_read(const char* path, int slot) {
    g_save_read_data.clear();
    g_save_read_slot = slot;
    ++g_save_reads;
    std::string text;
    const fs::path file = save_data_path(path);
    std::error_code e;

    // No file beside the save: it was saved with no mods' data.
    if (!fs::exists(file, e) || !read_text(file, text)) {
        return;  // saved without mods' data
    }

    json::Value v;
    std::string error;

    // A file that is not the format's object is ignored, and the log says so.
    if (!json::parse(text, v, error) || !v["mods"].is_object()) {
        log::warn("the mods' data beside {} is not readable: {}", path, error);
        return;
    }

    // Each mod's data is kept by its id, loaded or not.
    for (const auto& [id, entry] : v["mods"].members()) {
        std::vector<std::uint8_t> bytes;

        // Data that does not decode, or is larger than a mod may keep, is left out.
        if (!entry["data"].is_string() || !unbase64(entry["data"].string(), bytes)
            || bytes.size() > OPENRAC_SAVE_DATA_MAX) {
            log::warn("mod {}: its data beside {} is not readable", id, path);
            continue;
        }

        g_save_read_data[id] = std::move(bytes);
    }
}

// A game's host: a new game starts. Its data is empty from now on (the save the game writes right
// after takes none), and a save read before is not its; the mods are told at the next tick.
void new_game() {
    g_save_data.clear();
    g_save_taken = g_save_reads;
    g_save_playing = -1;
    g_save_new_game = true;
}

// Tells the mods that asked that the game in progress's data changed.
void tell_save_data() {
    // In load order.
    for (const SaveDataCallback& c : g_save_data_callbacks) {
        c.fn(c.user);
    }
}

// After each tick, while a level plays: the game in progress takes the data of the save it now
// plays when it was read whole since, and a new game started (the play host has no save for it)
// starts with none.
void follow_saves() {
    // A new game the host announced: told whatever the phase, before the mods' own frame callbacks
    // could set the old game's data again.
    if (g_save_new_game) {
        g_save_new_game = false;
        log::info("a new game: the mods' data starts empty");
        tell_save_data();
    }

    // A game with no play host cannot say which save it plays.
    if (g_api.play_status == nullptr || g_api.save_slot_current == nullptr) {
        return;
    }

    openrac_play_status status{};

    status.size = sizeof status;

    // The save played is known only once a level plays.
    if (g_api.play_status(&status) != OPENRAC_HOOK_OK || status.phase != OPENRAC_PLAY_PLAYING) {
        return;
    }

    const int slot = g_api.save_slot_current();

    // The save read whole last is now played: its data becomes the game in progress's, once.
    if (slot >= 0 && slot == g_save_read_slot && g_save_reads != g_save_taken) {
        g_save_taken = g_save_reads;
        g_save_playing = slot;
        g_save_data = g_save_read_data;
        log::info("the mods' data of save {} taken ({} mods)", slot, g_save_data.size());
        tell_save_data();
    } else if (slot < 0 && g_save_playing >= 0) {
        // A save was played and now none is: a new game, with no data.
        g_save_playing = -1;
        g_save_data.clear();
        log::info("a new game: the mods' data starts empty");
        tell_save_data();
    } else if (slot >= 0) {
        g_save_playing = slot;  // saved into, or the same save played on
    }
}

// Forgets the mods' save data and its callbacks, for a new load.
void reset_save_data() {
    g_save_data_callbacks.clear();
    g_save_data.clear();
    g_save_read_data.clear();
    g_save_read_slot = -1;
    g_save_reads = 0;
    g_save_taken = 0;
    g_save_playing = -1;
    g_save_new_game = false;
}

// The item ids of rac1's own weapons that its weapon wheel lists, in the wheel's order (assumed).
constexpr std::array<std::uint32_t, 15> kRac1StockWheelWeapons{
    9, 10, 11, 13, 14, 15, 16, 17, 18, 19, 20, 21, 23, 24, 25
};

// Picks the weapon tables' addresses for the running disc.
void rac1_select_weapon_addresses();  // mod_weapon_native.inc

// Adds weapon `item` (1 to 36) to rac1's weapon menus for `mod`, during its load. A stock weapon,
// or an item id the mod reserved; OPENRAC_HOOK_REFUSED for another mod's id.
int api_rac1_weapon_ui_add(openrac_mod* mod, std::uint32_t item) {
    // Only during the mod's load, on rac1's PAL or NTSC disc, for an item id 1 to 36.
    if (mod == nullptr || mod != g_loading || g_host == nullptr || g_host->game != "rac1"
        || (g_host->version != "pal" && g_host->version != "ntsc") || item == 0 || item > 36) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    rac1_select_weapon_addresses();
    const auto* owner = g_rac1_item_owners[item];

    const bool stock =
        std::ranges::find(kRac1StockWheelWeapons, item) != kRac1StockWheelWeapons.end();

    // A new id must be this mod's reservation; no id may be another mod's.
    if ((!stock && owner != mod) || (owner != nullptr && owner != mod)) {
        return OPENRAC_HOOK_REFUSED;
    }

    // Each weapon is listed once per mod.
    if (std::ranges::none_of(g_weapon_ui, [mod, item](auto entry) {
            return entry.mod == mod && entry.id == item;
        })) {
        g_weapon_ui.push_back({mod, item});
    }

    return OPENRAC_HOOK_OK;
}

// Reserves rac1 item ids `ids` (`count` of them) for `mod`, during its load
// (openrac_api.rac1_reserve_item_ids). All or none: one held by another mod refuses them all.
int api_rac1_reserve_item_ids(openrac_mod* mod, const std::uint32_t* ids, std::uint32_t count) {
    // Only during the mod's load, on rac1, for a list no longer than the ids there are.
    if (mod == nullptr || mod != g_loading || g_host == nullptr || g_host->game != "rac1"
        || ids == nullptr || count == 0 || count > g_rac1_item_owners.size()) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // Every id is checked before any is taken.
    for (std::uint32_t i = 0; i < count; ++i) {
        // An id past the game's ammo counters is no item.
        if (ids[i] >= g_rac1_item_owners.size()) {
            return OPENRAC_HOOK_UNKNOWN;
        }

        const auto* owner = g_rac1_item_owners[ids[i]];

        // Another mod holds it.
        if (owner != nullptr && owner != mod) {
            return OPENRAC_HOOK_REFUSED;
        }
    }

    // All are free or this mod's: take them.
    for (std::uint32_t i = 0; i < count; ++i) {
        g_rac1_item_owners[ids[i]] = mod;
    }

    return OPENRAC_HOOK_OK;
}

// The wheel's addresses come first: the native file assigns them.
// clang-format off
#include "mod_weapon_wheel.inc"
#include "mod_weapon_native.inc"
// clang-format on

// Fills g_api, the table every mod is given, from `host`. Once per load, before any mod loads.
// NOLINTNEXTLINE(readability-function-size): a C API's fill of one struct, one field a line
void fill_api(const Host& host) {
    // The table points at these, so they outlive every mod.
    static std::string game;
    static std::string version;
    static std::string openrac_version;

    game = host.game;
    version = host.version;
    openrac_version = host.openrac_version;
    g_api = openrac_api{};
    g_api.size = sizeof(openrac_api);
    g_api.api_major = OPENRAC_MOD_API_MAJOR;
    g_api.api_minor = OPENRAC_MOD_API_MINOR;
    g_api.game = game.c_str();
    g_api.version = version.c_str();
    g_api.openrac_version = openrac_version.c_str();
    g_api.platform = platform_key();
    g_api.memory = openrac_guest_base;
    g_api.log = api_log;
    g_api.fail = api_fail;
    g_api.setting_bool = api_setting_bool;
    g_api.setting_int = api_setting_int;
    g_api.setting_float = api_setting_float;
    g_api.setting_string = api_setting_string;
    g_api.hook = api_hook;
    g_api.on_frame = api_on_frame;
    g_api.on_pad = api_on_pad;
    g_api.on_play_query = api_on_play_query;
    g_api.function = api_function;
    g_api.function_at = api_function_at;
    g_api.relocate_data = api_relocate_data;
    g_api.relocate_level_data = api_relocate_level_data;
    g_api.loaded_level = api_loaded_level;
    g_api.stack_push = api_stack_push;
    g_api.stack_pop = api_stack_pop;
    g_api.input = api_input;
    g_api.take_input = api_take_input;
    g_api.capture_mouse = api_capture_mouse;
    g_api.graphics = api_graphics;
    g_api.on_views = api_on_views;
    g_api.setup_vulkan = api_setup_vulkan;
    g_api.menu_entry = api_menu_entry;
    g_api.menu_rect = api_menu_rect;
    g_api.menu_text = api_menu_text;
    g_api.on_tick_boundary = api_on_tick_boundary;
    g_api.developer_menu = api_developer_menu;
    g_api.take_developer_menu_action = api_take_developer_menu_action;
    g_api.developer_menu_set_label = api_developer_menu_set_label;
    g_api.developer_menu_switch = api_developer_menu_switch;
    g_api.developer_menu_choice = api_developer_menu_choice;
    g_api.developer_menu_value = api_developer_menu_value;
    g_api.developer_menu_look = api_developer_menu_look;
    g_api.hook_entry = api_hook_entry;
    g_api.data_dir = api_data_dir;
    g_api.game_data_dir = api_game_data_dir;
    g_api.rac1_reserve_item_ids = api_rac1_reserve_item_ids;
    g_api.rac1_weapon_register = api_rac1_weapon_register;
    g_api.rac1_weapon_grant = api_rac1_weapon_grant;
    g_api.savestate_size = snapshot_size;
    g_api.savestate_save = snapshot_save;
    g_api.savestate_load = snapshot_load;
    g_api.ui_page = api_ui_page;
    g_api.ui_main_item = api_ui_main_item;
    g_api.ui_set = api_ui_set;
    g_api.ui_open = api_ui_open;
    g_api.ui_confirm = api_ui_confirm;
    g_api.ui_cursor = api_ui_cursor;
    g_api.ui_sound = api_ui_sound;
    g_api.ui_pause_item = api_ui_pause_item;
    g_api.mod_count = api_mod_count;
    g_api.mod_entry = api_mod_entry;
    g_api.mod_setting = api_mod_setting;
    g_api.party_rules_publish = api_party_rules_publish;
    g_api.party_rules_read = api_party_rules_read;
    g_api.party_rules_text = api_party_rules_text;
    g_api.on_party_rules = api_on_party_rules;
    g_api.party_rules_deliver = api_party_rules_deliver;
    g_api.party_replay = api_party_replay;
    g_api.party_replaying = api_party_replaying;
    g_api.on_overlay = api_on_overlay;
    g_api.on_overlay_phases = api_on_overlay_phases;
    g_api.button_label = api_button_label;
    g_api.packs_info = api_packs_info;
    g_api.packs_entry = api_packs_entry;
    g_api.clipboard_set = api_clipboard_set;
    g_api.open_link = api_open_link;
    g_api.plugins_folder = api_plugins_folder;
    g_api.pack_folder = api_pack_folder;
    g_api.game_language = api_game_language;
    g_api.identity_key = api_identity_key;
    fill_play_api(g_api, host.play, host.cards);

    // The ammo panel's offset is a rac1 call: another game reports it missing.
    if (host.game != "rac1") {
        g_api.rac1_ammo_panel_offset = nullptr;
    }

    fill_motion_api(g_api, host);
    g_api.setting_set_bool = api_setting_set_bool;
    g_api.setting_set_int = api_setting_set_int;
    g_api.setting_set_float = api_setting_set_float;
    g_api.setting_set_string = api_setting_set_string;
    g_api.on_settings = api_on_settings;
    g_api.save_data_set = api_save_data_set;
    g_api.save_data_get = api_save_data_get;
    g_api.on_save_data = api_on_save_data;
    g_api.weapon_ignore_culling = api_weapon_ignore_culling;
    g_api.sharp_cells = api_sharp_cells;
    g_api.set_motors = api_set_motors;
    g_api.menu_option_set = api_menu_option_set;
    g_api.overlay_image_create = api_overlay_image_create;
    g_api.overlay_image_destroy = api_overlay_image_destroy;
    g_api.on_mods_loaded = api_on_mods_loaded;
    g_api.service_provide = api_service_provide;
    g_api.service_find = api_service_find;
    g_api.play_card = api_play_card;
    g_api.text_table = api_text_table;
    g_api_without_native_vulkan = g_api;
    g_api_without_native_vulkan.graphics = api_graphics_without_native_vulkan;
}

// ---- status.json ----

std::string quoted(std::string_view s) {
    std::string out = "\"";

    // Byte by byte: UTF-8 passes through, and JSON's special characters are escaped.
    for (unsigned char c : s) {
        // The characters JSON has a short escape for, then any other control character.
        switch (c) {
            case '"':  // quote
                out += "\\\"";
                break;
            case '\\':  // backslash
                out += "\\\\";
                break;
            case '\n':  // newline
                out += "\\n";
                break;
            case '\t':  // tab
                out += "\\t";
                break;
            default:  // anything else
                // A control character below space must be written as \u.
                if (c < 0x20) {
                    out += std::format("\\u{:04x}", c);
                } else {
                    out += static_cast<char>(c);
                }
        }
    }

    return out + "\"";
}

// What became of one mod of the list, as status.json says it.
struct Outcome {
    std::string id;                  // The mod's id.
    std::string version;             // Its version; empty when its manifest did not read.
    std::string state;               // loaded, refused, failed
    std::string reason;              // Why it did not load; empty when it did.
    std::vector<std::string> hooks;  // The hook points it took.
};

/* The loaded mods as the JSON array lib/mc.c writes beside each save, so a save says what it was
 * played with (openrac_game_loaded_mods, game_host.h). Built once, after loading, and kept for the
 * run: the save path reads the pointer and never builds anything. */
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the mods' free functions carry no state pointer (11.4)
std::string g_loaded_mods_json = "[]";

// Builds g_loaded_mods_json from the loaded mods and hands it, and the save data calls, to mc.c.
void set_loaded_mods_json() {
    std::ostringstream o;

    o << "[";

    // A comma before each mod but the first.
    for (std::size_t i = 0; i < g_loaded.size(); ++i) {
        o << (i == 0 ? "" : ", ") << "{\"id\": " << quoted(g_loaded[i]->id)
          << ", \"version\": " << quoted(g_loaded[i]->version) << "}";
    }

    o << "]";
    g_loaded_mods_json = o.str();
    openrac_game_loaded_mods = g_loaded_mods_json.c_str();
    // The mods' data kept with the saves (1.16): lib/mc.c tells of the saves written and read.
    openrac_game_save_written = save_written;
    openrac_game_save_read = save_read;
    openrac_game_new_game = new_game;
}

// Writes the status.json member of one mod, `m`: the members it has nothing for are left out.
void write_status_mod(std::ostringstream& o, const Outcome& m) {
    o << "    {\"id\": " << quoted(m.id);

    // A manifest that did not read has no version.
    if (!m.version.empty()) {
        o << ", \"version\": " << quoted(m.version);
    }

    o << ", \"state\": " << quoted(m.state);

    // A loaded mod has no reason.
    if (!m.reason.empty()) {
        o << ", \"reason\": " << quoted(m.reason);
    }

    // Only a loaded mod has taken hook points.
    if (!m.hooks.empty()) {
        o << ", \"hooks\": [";

        // A comma before each hook point but the first.
        for (std::size_t h = 0; h < m.hooks.size(); ++h) {
            o << (h == 0 ? "" : ", ") << quoted(m.hooks[h]);
        }

        o << "]";
    }

    o << "}";
}

// Writes `text` as status.json in `folder`: beside it first and moved into place. A write that
// fails is logged.
void write_status_file(const fs::path& folder, const std::string& text) {
    // Written beside and moved into place, so the launcher never reads half a file.
    const fs::path path = folder / "status.json";
    const fs::path temporary = folder / "status.json.tmp";

    {
        std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
        f << text;

        // The disc is full or the folder cannot be written.
        if (!f) {
            log::warn("mods: {} cannot be written", log::tidy(path.string()));
            return;
        }
    }
    std::error_code e;

    fs::rename(temporary, path, e);

    // The status.json before stays; the launcher shows that one.
    if (e) {
        log::warn("mods: {} cannot be written ({})", log::tidy(path.string()), e.message());
    }
}

// Writes `outcomes` and the game's hook points to status.json beside the launcher's list, for the
// launcher to show. Nothing when the list's folder is not there; a write that fails is logged.
void write_status(const Host& host, const std::vector<Outcome>& outcomes) {
    const fs::path folder = host.list.parent_path();
    std::error_code e;

    // With no launcher folder there is no one to read it.
    if (folder.empty() || !fs::is_directory(folder, e)) {
        return;
    }

    std::ostringstream o;

    o << "{\n  \"format\": 1,\n";
    o << "  \"time\": " << quoted(host.now) << ",\n";
    o << "  \"game\": " << quoted(host.game) << ", \"version\": " << quoted(host.version)
      << ", \"platform\": " << quoted(platform_key()) << ",\n";
    o << "  \"api\": " << quoted(std::format("{}.{}", OPENRAC_MOD_API_MAJOR, OPENRAC_MOD_API_MINOR))
      << ", \"openrac\": " << quoted(host.openrac_version) << ",\n";
    o << "  \"purist\": " << (host.purist ? "true" : "false") << ",\n";
    o << "  \"mods\": [";

    // One line a mod; the members it has nothing for are left out.
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        o << (i == 0 ? "\n" : ",\n");
        write_status_mod(o, outcomes[i]);
    }

    o << (outcomes.empty() ? "],\n" : "\n  ],\n");
    o << "  \"hook_points\": [";

    // Every hook point the game has, by its permanent id.
    for (int i = 0; i < host.hook_count; ++i) {
        o << (i == 0 ? "" : ", ") << quoted(hook_id(host, host.hooks[i].name));
    }

    o << "]\n}\n";
    write_status_file(folder, o.str());
}

bool read_text(const fs::path& path, std::string& out) {
    const std::ifstream f(path, std::ios::binary);

    // The file is missing or cannot be opened.
    if (!f) {
        return false;
    }

    std::ostringstream s;

    s << f.rdbuf();
    out = s.str();

    return true;
}

// What status.json says of each mod of the list, kept for a script mod that stops later.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the mods' free functions carry no state pointer (11.4)
std::vector<Outcome> g_outcomes;

// A script mod stopped while the game ran (an error, its budget): status.json says so from now on.
// Its hooks pass to their originals and its callbacks stop (mod_scripts.cpp).
void script_stopped(openrac_mod* mod, const std::string& reason) {
    // With no loader running there is no status to change.
    if (mod == nullptr || g_host == nullptr) {
        return;
    }

    // The mod's entry, by its id.
    for (Outcome& o : g_outcomes) {
        // Only the stopped mod's entry changes.
        if (o.id == mod->id) {
            o.state = "failed";
            o.reason = "stopped while the game ran: " + reason;
        }
    }

    write_status(*g_host, g_outcomes);
}

// The version of the loaded mod `id`, null for none: the scripts' openrac.mod_loaded (1.42).
const char* loaded_version(const char* id) {
    // The loaded mods, by id.
    for (const auto& loaded : g_loaded) {
        // A null id names no mod.
        if (id != nullptr && loaded->id == id) {
            return loaded->version.c_str();
        }
    }

    return nullptr;
}

// Takes back what a mod did in a load that failed: its hooks (it was the last to take any), its
// callbacks.
void undo(openrac_mod* mod) {
    release_native_weapons(mod);
    std::erase_if(g_weapon_ui, [mod](auto entry) { return entry.mod == mod; });
    drop_texts(mod);
    std::replace(
        g_rac1_item_owners.begin(),
        g_rac1_item_owners.end(),
        static_cast<const openrac_mod*>(mod),
        static_cast<const openrac_mod*>(nullptr)
    );

    // Last taken first, so each slot gets back what it held before this mod.
    for (auto it = mod->taken.rbegin(); it != mod->taken.rend(); ++it) {
        *it->first = it->second;
    }

    mod->taken.clear();
    mod->hooks.clear();
    std::erase_if(g_frames, [&](const FrameCallback& c) { return c.mod == mod; });
    std::erase_if(g_settings_callbacks, [&](const SettingsCallback& c) { return c.mod == mod; });
    std::erase_if(g_save_data_callbacks, [&](const SaveDataCallback& c) { return c.mod == mod; });
    std::erase_if(g_pads, [&](const PadCallback& c) { return c.mod == mod; });
    g_play_queries.remove(mod);
    std::erase_if(g_menus, [&](const MenuCallback& c) { return c.mod == mod; });
    std::erase_if(g_overlays, [&](const OverlayCallback& c) { return c.mod == mod; });
    std::erase_if(g_developer_menus, [&](const DeveloperMenu& menu) { return menu.mod == mod; });
    // Its main-menu and pause items, then its pages (the last made: no other mod's id moves).
    std::erase_if(g_ui_main, [&](const UiMainItem& m) { return mod_page(mod, m.page) != nullptr; });
    std::erase_if(g_ui_pause, [&](const UiPauseItem& m) {
        return mod_page(mod, m.page) != nullptr;
    });
    std::erase_if(g_ui_pages, [&](const UiPageCallback& c) { return c.mod == mod; });
    std::erase_if(g_tick_boundaries, [&](const TickBoundaryCallback& c) { return c.mod == mod; });
    drop_figures(mod);
    drop_menu_options(mod);
    drop_services(mod);

    // The views and the Vulkan setup are one mod's each: freed when they were this mod's.
    if (g_views_mod == mod) {
        g_views = {};
        g_views_mod = nullptr;
    }

    // Likewise the Vulkan setup.
    if (g_vulkan_mod == mod) {
        g_vulkan = {};
        g_vulkan_mod = nullptr;
    }
}

// Runs the script mod `mod` of `manifest` in the port's interpreter. False when it does not load:
// its hooks undone, `state` failed and `reason` why.
bool load_script_mod(
    openrac_mod& mod, const Manifest& manifest, std::string& state, std::string& reason
) {
    mod.script = true;
    mod.file = manifest.scripts.front();
    scripts::Mod s;

    s.handle = &mod;
    s.id = mod.id;
    s.folder = mod.dir;
    s.scripts = manifest.scripts;
    s.settings = mod.settings;
    s.game = g_host->game;
    s.version = g_host->version;
    s.platform = platform_key();
    s.api = std::format("{}.{}", OPENRAC_MOD_API_MAJOR, OPENRAC_MOD_API_MINOR);
    const scripts::Services services{
        api_hook,
        api_on_frame,
        api_on_pad,
        api_log,
        script_stopped,
        api_input,
        api_take_input,
        api_capture_mouse,
        api_setting_set_bool,
        api_setting_set_int,
        api_setting_set_float,
        api_setting_set_string,
        api_on_settings,
        settings_of,
        api_set_motors,
        api_menu_option_set,
        loaded_version
    };
    std::string why;

    g_loading = &mod;
    const bool loaded = scripts::load(s, g_host->scripts, services, why);

    g_loading = nullptr;

    // A refused hook point fails a script mod too, as it does a library.
    if (!loaded || mod.hook_refused) {
        undo(&mod);
        scripts::close(&mod);
        state = "failed";
        reason = !mod.failure.empty() ? mod.failure : why;
        return false;
    }

    return true;
}

// Opens the library of `mod` that `manifest` names for this platform. False when it cannot be
// opened: `state` failed and `reason` why.
bool open_mod_library(
    openrac_mod& mod, const Manifest& manifest, std::string& state, std::string& reason
) {
    const fs::path path = mod.dir / fs::path(manifest.plugin.at(platform_key()));

    mod.file = path.filename().string();
    std::string error;

    mod.library = library::open(path, error);

    // The file is missing or the system will not load it; `error` says which.
    if (mod.library == nullptr) {
        state = "failed";
        reason = "its library cannot be opened: " + error;
        return false;
    }

    return true;
}

// Closes the library of `mod` and fails its load with `why` (`state` failed, `reason` why), before
// the load runs.
void give_up_library(openrac_mod& mod, std::string why, std::string& state, std::string& reason) {
    library::close(mod.library);
    state = "failed";
    reason = std::move(why);
}

// Finds the entries of the opened library of `mod` (its unload kept in `mod`) and checks that it is
// the mod `manifest` names, for the same interface. Returns its load entry, or null when it is not
// that mod: the library closed, `state` failed and `reason` why.
openrac_mod_load_fn library_load_entry(
    openrac_mod& mod, const Manifest& manifest, std::string& state, std::string& reason
) {
    auto query =
        reinterpret_cast<openrac_mod_query_fn>(library::symbol(mod.library, OPENRAC_MOD_QUERY));
    auto load =
        reinterpret_cast<openrac_mod_load_fn>(library::symbol(mod.library, OPENRAC_MOD_LOAD));
    mod.unload =
        reinterpret_cast<openrac_mod_unload_fn>(library::symbol(mod.library, OPENRAC_MOD_UNLOAD));

    // A library without both entries is not a mod.
    if (query == nullptr || load == nullptr) {
        give_up_library(
            mod, "its library does not export openrac_mod_query and openrac_mod_load", state, reason
        );
        return nullptr;
    }

    openrac_mod_info info{};

    info.size = sizeof(info);
    query(&info);

    // The library and its manifest must agree on the interface, or the table would be misread.
    if (info.api_major != static_cast<uint32_t>(manifest.api_major)
        || info.api_minor != static_cast<uint32_t>(manifest.api_minor)) {
        give_up_library(
            mod,
            std::format(
                "its library was built for interface {}.{}, its manifest says {}.{}",
                info.api_major,
                info.api_minor,
                manifest.api_major,
                manifest.api_minor
            ),
            state,
            reason
        );
        return nullptr;
    }

    // The library must be the mod its manifest names.
    if (info.id == nullptr || mod.id != info.id) {
        give_up_library(
            mod,
            std::format(
                "its library is mod \"{}\", its manifest {}",
                info.id != nullptr ? info.id : "",
                mod.id
            ),
            state,
            reason
        );
        return nullptr;
    }

    return load;
}

// Runs the library entry `load` of `mod` with the table it is allowed. False when it fails or a
// hook point it asked for was refused: its hooks undone, its library closed, `state` failed and
// `reason` why.
bool run_mod_load(
    openrac_mod& mod, openrac_mod_load_fn load, std::string& state, std::string& reason
) {
    mod.base = library::base_of(reinterpret_cast<const void*>(load));
    g_loading = &mod;
    play_loading(&mod);
    // A mod not allowed native Vulkan gets the table that hides the Vulkan handles.
    const openrac_api& api =
        native_vulkan_allowed(mod.manifest) ? g_api : g_api_without_native_vulkan;
    const int result = load(&api, &mod);

    g_loading = nullptr;
    play_loading(nullptr);

    // A hook point asked for and not there (or of another signature) fails the load even when the
    // mod carries on: it would run with part of itself missing.
    if (result != 0 || mod.hook_refused) {
        undo(&mod);
        state = "failed";
        reason = !mod.failure.empty() ? mod.failure : std::format("its load returned {}", result);
        library::close(mod.library);
        return false;
    }

    return true;
}

// Opens and loads one mod that passed the checks; false and why when it does not load.
bool load_one(
    const fs::path& folder,
    const Candidate& c,
    std::unique_ptr<openrac_mod>& out,
    std::string& state,
    std::string& reason
) {
    auto mod = std::make_unique<openrac_mod>();

    mod->id = c.manifest.id;
    mod->dir = folder / c.manifest.id;
    mod->version = c.manifest.version_text;
    mod->manifest = c.manifest;
    std::vector<std::string> notes;

    mod->settings = resolve_settings(c.manifest, c.entry.settings, notes, g_host->game);

    // Each value the list had wrong, and so replaced by its default.
    for (const std::string& n : notes) {
        log::warn("mod {}: {}", mod->id, n);
    }

    // A script mod runs in the port's interpreter: no library to open.
    if (c.manifest.script) {
        // The script did not load; `reason` says why.
        if (!load_script_mod(*mod, c.manifest, state, reason)) {
            return false;
        }

        out = std::move(mod);
        return true;
    }

    // The library cannot be opened.
    if (!open_mod_library(*mod, c.manifest, state, reason)) {
        return false;
    }

    const openrac_mod_load_fn load = library_load_entry(*mod, c.manifest, state, reason);

    // The library is not the mod its manifest names, or the load did not take.
    if (load == nullptr || !run_mod_load(*mod, load, state, reason)) {
        return false;
    }

    out = std::move(mod);

    return true;
}

// Returns a switch's kept text as JSON: 1 or true as true, 0 or false as false, anything else empty
// (left out).
std::string bool_literal(const std::string& text) {
    // 1 or true, 0 or false; anything else is left out.
    if (text == "1" || text == "true") {
        return "true";
    }

    // The two spellings of off.
    if (text == "0" || text == "false") {
        return "false";
    }

    return "";
}

// A built-in's settings, as text (Host::built_in_settings), in the JSON a list entry would hold:
// a switch's 1|0|true|false as true or false, a number as a number, the rest as strings. A value
// that is not of its type is left out, and the setting is its default.
std::map<std::string, json::Value> built_in_values(
    const Manifest& manifest, const std::map<std::string, std::string>& text
) {
    std::map<std::string, json::Value> out;

    // The manifest's settings, by key; text for an undeclared key is dropped.
    for (const Setting& s : manifest.settings) {
        const auto it = text.find(s.key);

        // No value kept for it: its default.
        if (it == text.end()) {
            continue;
        }

        std::string literal;

        // The text turned into the JSON a list entry would hold for this type.
        switch (s.type) {
            case SettingType::Bool:  // a switch
                literal = bool_literal(it->second);
                break;
            case SettingType::Int:  // numbers
            case SettingType::Float:
                literal = it->second;
                break;
            case SettingType::Choice:  // a choice, a string or keys
            case SettingType::String:
            case SettingType::Keybind:
            default:
                literal = mods::quoted(it->second);
                break;
        }

        json::Value v;
        std::string error;

        // Text that is not JSON (a number that does not read) is left out.
        if (!literal.empty() && json::parse(literal, v, error)) {
            out[s.key] = std::move(v);
        }
    }

    return out;
}

// Sets the settings of the built-in `mod` of `manifest` from the values the host kept for it; a
// value kept wrong is logged and replaced by its default.
void set_built_in_settings(openrac_mod& mod, const Manifest& manifest) {
    std::vector<std::string> notes;
    const auto text = g_host->built_in_settings.find(manifest.id);

    // With no values kept for it, every setting is its default.
    mod.settings = resolve_settings(
        manifest,
        text != g_host->built_in_settings.end() ? built_in_values(manifest, text->second)
                                                : std::map<std::string, json::Value>{},
        notes,
        g_host->game
    );

    // Each value kept wrong, and so replaced by its default.
    for (const std::string& n : notes) {
        log::warn("{}: {}", mod.id, n);
    }
}

// Runs the load entry of the built-in `b` for `mod`. False when it fails or a hook point it asked
// for was refused: its hooks undone and `why` says which.
bool run_built_in_load(openrac_mod& mod, const BuiltIn& b, std::string& why) {
    mod.base = reinterpret_cast<const void*>(b.load);
    g_loading = &mod;
    play_loading(&mod);
    const int result = b.load(&g_api, &mod);

    g_loading = nullptr;
    play_loading(nullptr);

    // A refused hook point fails the load, as for a mod of the list.
    if (result != 0 || mod.hook_refused) {
        undo(&mod);
        why = !mod.failure.empty() ? mod.failure : std::format("its load returned {}", result);
        return false;
    }

    return true;
}

// Loads one mod built into the program (BuiltIn): true when it is for this game and disc and
// loaded. `why` says why one for this disc did not load.
bool load_built_in(const BuiltIn& b, std::unique_ptr<openrac_mod>& out, std::string& why) {
    Manifest manifest;
    std::string error;

    // A built-in's manifest is in the program; one that does not read is a build mistake.
    if (!parse_manifest(b.manifest, manifest, error)) {
        why = "its manifest: " + error;
        return false;
    }

    const auto game = manifest.games.find(g_host->game);

    // A built-in loads only for the games and discs its manifest names.
    if (game == manifest.games.end()
        || std::find(game->second.begin(), game->second.end(), g_host->version)
               == game->second.end()) {
        return false;  // not for this disc: nothing to say
    }

    auto mod = std::make_unique<openrac_mod>();

    mod->id = manifest.id;
    mod->version = manifest.version_text;
    mod->file = "built in";
    mod->built_in = true;
    mod->manifest = manifest;
    set_built_in_settings(*mod, manifest);
    openrac_mod_info info{};

    info.size = sizeof(info);
    b.query(&info);

    // The code must be the mod its manifest names.
    if (info.id == nullptr || mod->id != info.id) {
        why = "its code and its manifest name other mods";
        return false;
    }

    // The load failed, or refused a hook point; `why` says which.
    if (!run_built_in_load(*mod, b, why)) {
        return false;
    }

    out = std::move(mod);

    return true;
}

}  // namespace detail

bool holds_game_data(const fs::path& data) {
    std::error_code iso_error;
    std::error_code port_error;

    return !data.empty()
           && (fs::is_directory(data / "iso_data", iso_error)
               || fs::is_directory(data / "port", port_error));
}

fs::path game_data_folder(const Host& host, std::string_view game) {
    // The running game's own folder is known whatever the install.
    if (game == host.game) {
        return host.data;
    }

    // A bad id could reach outside the games' folder.
    if (host.games_root.empty() || !valid_game_id(game)) {
        return {};
    }

    return host.games_root / std::string(game) / "data";
}

const std::vector<fs::path>& asset_roots() {
    return g_asset_roots;
}

namespace detail {

// Returns the loaded built-in mod `id`; null when none is loaded.
openrac_mod* loaded_built_in(std::string_view id) {
    // The loaded mods, by id.
    for (const auto& loaded : g_loaded) {
        // A mod of the list with the same id is not a built-in.
        if (loaded->built_in && loaded->id == id) {
            return loaded.get();
        }
    }

    return nullptr;
}

// True when a preset of `mod` keeps its value for `key`: a setting the manifest declares for this
// game.
bool preset_key_kept(const openrac_mod& mod, const std::string& key) {
    const auto s = std::find_if(
        mod.manifest.settings.begin(), mod.manifest.settings.end(), [&](const Setting& x) {
            return x.key == key;
        }
    );

    return s != mod.manifest.settings.end()
           && (g_host == nullptr || setting_for_game(*s, g_host->game));
}

}  // namespace detail

std::vector<const Setting*> built_in_settings(std::string_view id) {
    std::vector<const Setting*> out;

    // With no such built-in loaded the list is empty.
    if (const openrac_mod* mod = loaded_built_in(id)) {
        // In the manifest's order.
        for (const Setting& s : mod->manifest.settings) {
            // A setting for other games only is left out.
            if (g_host == nullptr || setting_for_game(s, g_host->game)) {
                out.push_back(&s);
            }
        }
    }

    return out;
}

std::vector<Preset> built_in_presets(std::string_view id) {
    std::vector<Preset> out;

    // With no such built-in loaded the list is empty.
    if (const openrac_mod* mod = loaded_built_in(id)) {
        // Each preset keeps only values of declared settings for this game.
        for (Preset p : mod->manifest.presets) {
            std::erase_if(p.values, [&](const auto& v) { return !preset_key_kept(*mod, v.first); });
            out.push_back(std::move(p));
        }
    }

    return out;
}

BuiltInSetting built_in_setting(std::string_view id, std::string_view key) {
    BuiltInSetting out;
    openrac_mod* mod = loaded_built_in(id);

    // No such built-in is loaded: a null spec.
    if (mod == nullptr) {
        return out;
    }

    // The manifest's entry of that key.
    for (const Setting& s : mod->manifest.settings) {
        // A setting for other games only is as if missing.
        if (s.key == key && (g_host == nullptr || setting_for_game(s, g_host->game))) {
            out.spec = &s;
            const auto it = mod->settings.find(s.key);

            // A setting with no value yet is its default.
            out.value = it != mod->settings.end() ? it->second : s.fallback;
        }
    }

    return out;
}

bool set_built_in_setting(std::string_view id, std::string_view key, const std::string& literal) {
    openrac_mod* mod = loaded_built_in(id);
    const BuiltInSetting now = built_in_setting(id, key);

    // No such built-in, or no such setting for this game.
    if (mod == nullptr || now.spec == nullptr) {
        return false;
    }

    const std::string k(key);

    // A value of the wrong type or out of range is refused.
    if (set_setting(mod, k.c_str(), now.spec->type, now.spec->type, literal) != OPENRAC_HOOK_OK) {
        return false;
    }

    // The mod is told of the change, as for one from the launcher.
    for (const SettingsCallback& c : g_settings_callbacks) {
        // Only this mod's callbacks.
        if (c.mod == mod) {
            c.fn(c.user);
        }
    }

    return true;
}

namespace {

// Loads the mods built into the program for this game and disc, in the program's order, even in
// purist mode (a built-in is part of the port). Returns their ids; one that failed is logged.
std::vector<std::string> load_built_ins(const Host& host) {
    std::vector<std::string> built_in;

    // In the program's order.
    for (const BuiltIn& b : host.built_ins) {
        std::unique_ptr<openrac_mod> mod;
        std::string why;

        // One not for this disc says nothing; one that failed is logged.
        if (load_built_in(b, mod, why)) {
            log::info("{} {} built in", mod->id, mod->version);
            built_in.push_back(mod->id);
            g_loaded.push_back(std::move(mod));
        } else if (!why.empty()) {
            log::warn("a built-in mod did not load: {}", why);
        }
    }

    return built_in;
}

// Reads the launcher's list into `list`, its `text` and the `error` that kept it from parsing.
// Purist mode reads none; a list that does not parse is logged and gives no mods.
void read_list(
    const Host& host, std::vector<ListEntry>& list, std::string& text, std::string& error
) {
    // Purist mode reads no list.
    if (host.purist) {
        log::info("mods: purist mode (--no-mods), none loaded but the built-in ones");
    } else if (read_text(host.list, text) && !parse_list(text, list, error)) {
        // The list is there but does not parse; a missing list is no mods, and quiet.
        log::warn(
            "mods: {} cannot be read ({}): none loaded", log::tidy(host.list.string()), error
        );
        list.clear();
    }
}

// Returns the list's entry `e` as a candidate for the plan, with its manifest from its folder in
// `folder` read, or the error that kept it from reading.
Candidate candidate_of(const ListEntry& e, const fs::path& folder) {
    Candidate c;

    c.entry = e;
    std::string manifest;

    // The plan refuses a mod with a manifest error and says why.
    if (!read_text(folder / e.id / "openrac-mod.json", manifest)) {
        c.manifest_error = "it is not installed (no openrac-mod.json in its folder)";
    } else {
        c.has_manifest = parse_manifest(manifest, c.manifest, c.manifest_error);

        // The error names the file it came from.
        if (!c.has_manifest) {
            c.manifest_error = "its openrac-mod.json: " + c.manifest_error;
        }
    }

    return c;
}

// Returns the mods of `list` that are on, in its order, with their manifests read from `folder`.
// One the port carries as a built-in (`built_in`) is refused in `outcomes` instead.
std::vector<Candidate> enabled_candidates(
    const std::vector<ListEntry>& list,
    const std::vector<std::string>& built_in,
    const fs::path& folder,
    std::vector<Outcome>& outcomes
) {
    std::vector<Candidate> enabled;

    // The list's mods that are on, in its order, with their manifests read.
    for (const ListEntry& e : list) {
        // A mod switched off in the launcher is not read at all.
        if (!e.enabled) {
            continue;
        }

        // An older copy of a mod the port now carries (the keyboard-mouse mod): not loaded.
        if (std::find(built_in.begin(), built_in.end(), e.id) != built_in.end()) {
            log::info("mod {} not loaded: it is built into OpenRAC now", e.id);
            outcomes.push_back({e.id, "", "refused", "it is built into OpenRAC now", {}});
            continue;
        }

        enabled.push_back(candidate_of(e, folder));
    }

    return enabled;
}

// Returns the log's ", hooks a b" for the hook points `hooks`; empty when there are none.
std::string hooks_suffix(const std::vector<std::string>& hooks) {
    // No hook points: nothing to add.
    if (hooks.empty()) {
        return {};
    }

    std::string s;

    // The hook points, a space between each.
    for (const std::string& h : hooks) {
        s += (s.empty() ? "" : " ") + h;
    }

    return ", hooks " + s;
}

// Adds the assets folder of the loaded mod `c` in `folder` (MODS.md, section 3) to the asset
// roots, first, so it is searched before the levels' own files and earlier mods'. A missing
// folder is logged.
void add_asset_root(const Candidate& c, const fs::path& folder) {
    // A mod with no assets has nothing to add.
    if (c.manifest.assets.empty()) {
        return;
    }

    std::error_code e;

    const fs::path assets = folder / c.manifest.id / fs::path(c.manifest.assets);

    // The last loaded goes first, so it takes the place of earlier ones.
    if (fs::is_directory(assets, e)) {
        g_asset_roots.insert(g_asset_roots.begin(), assets);
    } else {
        log::warn("mod {}: its assets folder {} is missing", c.manifest.id, c.manifest.assets);
    }
}

// Loads the on-screen pad's buttons of the loaded mod `c` in `folder` (MODS.md, "Touch
// controls"). A file that failed, or loaded with notes, is logged.
void load_touch(const Candidate& c, const fs::path& folder) {
    // A mod with no touch file has no buttons.
    if (c.manifest.touch.empty()) {
        return;
    }

    std::string why;

    // A file that failed, or loaded with notes, is logged.
    if (!touch::load_file(c.manifest.id, folder / c.manifest.id, c.manifest.touch, why)
        || !why.empty()) {
        log::warn("mod {}", why);
    }
}

// Loads the mod `c` of `folder` whose requirements loaded, with its assets and touch buttons.
// A failed load leaves `o`'s state and reason set by load_one; a loaded one sets its hooks.
void load_listed(const Candidate& c, const fs::path& folder, Outcome& o) {
    std::unique_ptr<openrac_mod> mod;

    // A failed load leaves o's state and reason set by load_one.
    if (!load_one(folder, c, mod, o.state, o.reason)) {
        return;
    }

    o.hooks = mod->hooks;
    log::info(
        "mod {} {} loaded ({}{})", mod->id, mod->version, mod->file, hooks_suffix(mod->hooks)
    );
    g_loaded.push_back(std::move(mod));
    add_asset_root(c, folder);
    load_touch(c, folder);
}

// Returns what came of the candidate `c` with the plan's decision `d`: refused by the plan or by a
// requirement in `not_loaded`, else loaded from `folder` or failed.
Outcome load_candidate(
    const Candidate& c,
    const Decision& d,
    const fs::path& folder,
    const std::vector<std::string>& not_loaded
) {
    // A manifest that did not read has no version to report.
    Outcome o{c.entry.id, c.has_manifest ? c.manifest.version_text : "", "loaded", "", {}};

    // What the plan noticed and let pass.
    for (const std::string& w : d.warnings) {
        log::warn("mod {}: {}", d.id, w);
    }

    // The plan refused it; otherwise its requirements must have loaded.
    if (!d.load) {
        o.state = "refused";
        o.reason = d.reason;
        return o;
    }

    // A mod it requires that did not load refuses it too.
    for (const Requirement& r : c.manifest.requirements) {
        // The first missing requirement is the reason given.
        if (std::find(not_loaded.begin(), not_loaded.end(), r.id) != not_loaded.end()) {
            o.state = "refused";
            o.reason = std::format("needs mod {}, which did not load", r.id);
            return o;
        }
    }

    // Every requirement loaded.
    load_listed(c, folder, o);

    return o;
}

// Hands the program what the loaded mods asked of it: the frame flag, the pad hook, the views,
// the Vulkan setup, and Vulkan on the game's thread when a mod uses the queue.
void hand_mods_to_host(const Host& host) {
    g_frame_callbacks = !g_frames.empty() || !g_settings_callbacks.empty() || !g_weapon_ui.empty();

    // The pad library calls run_pads only when a mod or a mod weapon reads the pads.
    if (host.pad_hook != nullptr) {
        *host.pad_hook = g_pads.empty() && !native_weapons_enabled() ? nullptr : run_pads;
    }

    // The views and the Vulkan setup go to the program once every mod has loaded.
    if (g_views_mod != nullptr && host.set_views != nullptr) {
        log::info("mod {} draws views of the game", g_views_mod->id);
        host.set_views(&g_views);
    }

    // A program with no place for the setup (a test's) does not get it.
    if (g_vulkan_mod != nullptr && host.set_vulkan_setup != nullptr) {
        log::info("mod {} makes the Vulkan device", g_vulkan_mod->id);
        host.set_vulkan_setup(&g_vulkan);
    }

    // One mod that uses the Vulkan queue moves Vulkan to the game's thread.
    for (const auto& mod : g_loaded) {
        // Each such mod is named in the log.
        if (mod->manifest.vulkan_queue) {
            g_vulkan_queue_declared = true;
            log::warn(
                "mod {} requires native Vulkan access; Vulkan runs on the game's thread", mod->id
            );
        }
    }
}

// Finishes a load once every mod has loaded: the weapon hooks, the status (written to status.json
// for `kept`, the host the mods keep, when `host` has a launcher list), the crash report's mods,
// the saves' mod list, and each mod told of the others.
void finish_load(const Host& host, const Host& kept, const std::vector<Outcome>& outcomes) {
    install_weapon_wheel_hooks();
    install_native_weapon_hooks();
    g_outcomes = outcomes;

    // With no launcher list there is no launcher to read the status.
    if (!host.purist && !host.list.empty()) {
        write_status(kept, outcomes);
    }

    g_images.clear();

    // The crash report names each loaded mod and where its code is.
    for (const auto& m : g_loaded) {
        g_images.push_back({m->id.c_str(), m->version.c_str(), m->file.c_str(), m->base});
    }

    crash::set_mods(g_images.data(), static_cast<int>(g_images.size()));
    set_loaded_mods_json();
    // Every mod that loads has, and the crash report knows them: each one that asked looks at the
    // others (interface 1.42).
    run_mods_loaded();
}

// Returns the session header's line for the loaded mods, `outcomes` of the list and `built_ins`
// of them built in: "id version" for each, and how many of the list did not load.
std::string session_line(const std::vector<Outcome>& outcomes, std::size_t built_ins) {
    std::string line;

    // "id version" for each, the built-ins marked: a mod with no library that is not a script.
    for (const auto& m : g_loaded) {
        line += (line.empty() ? "" : ", ") + m->id + " " + m->version
                + (m->library == nullptr && !m->script ? " (built in)" : "");
    }

    const std::size_t refused = outcomes.size() - (g_loaded.size() - built_ins);

    // Every mod of the list was refused or failed.
    if (line.empty()) {
        line = "none";
    }

    // The player finds why in status.json.
    if (refused > 0) {
        line += std::format(" ({} not loaded: plugins/status.json)", refused);
    }

    return line;
}

// Plans the `enabled` mods of `folder` for `host`'s game and loads those the plan lets through, in
// the list's order. Adds what came of each to `outcomes`.
void load_enabled(
    const Host& host,
    const std::vector<Candidate>& enabled,
    const fs::path& folder,
    std::vector<Outcome>& outcomes
) {
    const Target target{
        host.game,
        host.version,
        platform_key(),
        OPENRAC_MOD_API_MAJOR,
        OPENRAC_MOD_API_MINOR,
        host.scripts != nullptr
    };
    // The plan asks whether a mod's file is there; called here, during the plan only.
    const auto decisions =
        plan(enabled, target, [&](const std::string& id, const std::string& path) {
            std::error_code e;
            return fs::is_regular_file(folder / id / fs::path(path), e);
        });
    std::vector<std::string> not_loaded;  // refused or failed here: what requires them goes too

    // In the list's order, where a mod's requirements come before it.
    for (std::size_t i = 0; i < enabled.size(); ++i) {
        Outcome o = load_candidate(enabled[i], decisions[i], folder, not_loaded);

        // A mod that did not load refuses the mods that require it, later in the order.
        if (o.state != "loaded") {
            not_loaded.push_back(o.id);
            log::warn("mod {} not loaded: {}", o.id, o.reason);
        }

        outcomes.push_back(std::move(o));
    }
}

}  // namespace

std::string load(const Host& host) {
    // The mods and the table keep pointers into the host for the whole run.
    static Host kept;

    kept = host;
    g_host = &kept;
    g_savestate_host = &kept;
    fill_api(kept);
    // The mods built into the program first, whatever the list says (BuiltIn).
    const std::vector<std::string> built_in = load_built_ins(host);
    std::vector<ListEntry> list;
    std::string text;
    std::string error;

    read_list(host, list, text, error);

    // Nothing to load: the loader stays off.
    if (list.empty() && built_in.empty()) {
        // A list that read, with no mods, still gets its status.json.
        if (!host.purist && !text.empty() && error.empty()) {
            write_status(kept, {});
        }

        g_host = nullptr;
        // The session header says why none.
        return host.purist ? "none (purist mode)" : "none";
    }

    const fs::path folder = host.list.parent_path();
    std::vector<Outcome> outcomes;
    const std::vector<Candidate> enabled = enabled_candidates(list, built_in, folder, outcomes);

    // Every mod was off or built in: the status says so, and nothing more runs.
    if (enabled.empty() && built_in.empty()) {
        write_status(kept, outcomes);
        g_outcomes = outcomes;
        return "none";
    }

    load_enabled(host, enabled, folder, outcomes);
    hand_mods_to_host(host);
    finish_load(host, kept, outcomes);

    return session_line(outcomes, built_in.size());
}

VulkanStartup vulkan_startup(const fs::path& list_path, bool purist) {
    std::string text;
    std::vector<ListEntry> list;
    std::string error;

    // No list read, no mod: nothing to ask of Vulkan.
    if (purist || !read_text(list_path, text) || !parse_list(text, list, error)) {
        return {};
    }

    VulkanStartup startup;
    const fs::path folder = list_path.parent_path();

    // Any mod that is on asks for itself; its other checks come at load.
    for (const ListEntry& e : list) {
        std::string manifest_text;
        Manifest manifest;

        // A mod that is off, or whose manifest does not read, asks nothing.
        if (e.enabled && read_text(folder / e.id / "openrac-mod.json", manifest_text)
            && parse_manifest(manifest_text, manifest, error)) {
            startup.creates_device |= manifest.vulkan_device;
            startup.uses_queue |= manifest.vulkan_queue;
        }
    }

    return startup;
}

bool vulkan_needs_game_thread() {
    // A mod built before interface 1.20 that draws views uses Vulkan from the game's thread.
    return g_vulkan_queue_declared
           || (g_views_mod != nullptr && g_views_mod->manifest.api_minor < 20);
}

bool view_source_can_use_vulkan() {
    return g_views_mod != nullptr && native_vulkan_allowed(g_views_mod->manifest);
}

void unload() {
    // Last loaded first, so a mod goes before those it requires.
    for (auto it = g_loaded.rbegin(); it != g_loaded.rend(); ++it) {
        // A built-in, a script, or a library that exports none has no unload entry.
        if ((*it)->unload != nullptr) {
            (*it)->unload();
        }
    }
}

int rac1_weapon_hud_icon(int native_icon) {
    // A mod weapon's stand-in icon key is this plus its item id (assumed).
    constexpr int kBase = 60000;

    // Any other key is the game's own icon.
    if (native_icon <= kBase || native_icon > kBase + 36) {
        return 0;
    }

    auto* weapon = installed_weapon(native_icon - kBase);

    // A weapon with unlimited ammo has no ammo box to draw.
    if (weapon == nullptr || weapon->def.capacity == 0) {
        return 0;
    }

    // A mod built before hud_icon existed has a shorter record: its field is not read.
    if (weapon->def.size >= sizeof(weapon->def) && weapon->def.hud_icon != 0) {
        return static_cast<int>(weapon->def.hud_icon);
    }

    // With no icon of its own, the key of the stock weapon it borrows its art from.
    return weapon->def.icon != 0 ? static_cast<int>(weapon->def.icon)
                                 : kBase + static_cast<int>(weapon->def.presentation);
}

void run_frame_callbacks() {
    follow_built_in_level();
    restore_weapon_grid_if_left();
    // The game in progress first (1.16): a mod's frame callback then sees its new data.
    follow_saves();
    update_native_weapons();

    // In the order the mods asked.
    for (const FrameCallback& c : g_frames) {
        c.fn(c.user);
    }

    follow_list();
}

int menu_entry_count() {
    return static_cast<int>(g_menus.size());
}

std::string menu_entry_label(int index) {
    // An index past the list names nothing.
    if (index < 0 || index >= menu_entry_count()) {
        return {};
    }

    return g_menus[static_cast<std::size_t>(index)].label;
}

bool is_mod_code_link(std::string_view url) {
    constexpr std::string_view kPrefix = "openrac://modset/";
    // A long code in a link: what the launcher's own limit on a set makes of it, and some room.
    constexpr std::size_t kLinkMax = std::size_t{16} * 1024;

    // The prefix, then a code of some length, within the limit.
    if (!url.starts_with(kPrefix) || url.size() == kPrefix.size() || url.size() > kLinkMax) {
        return false;
    }

    // A short code (K7M2-9QXR) or a long one (ORMS1. and base64url): nothing a handler could read
    // as more than a code.
    const std::string_view code = url.substr(kPrefix.size());

    return std::all_of(code.begin(), code.end(), [](char c) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        return letter || digit || c == '-' || c == '_' || c == '.';
    });
}

std::uint32_t overlay_phase() {
    // With no mod drawing over the game, the phase is not looked up.
    return g_overlays.empty() ? 0u : overlay_phase_now();
}

bool overlay_wanted(std::uint32_t phase) {
    return phase != 0 && std::any_of(g_overlays.begin(), g_overlays.end(), [&](const auto& c) {
               return c.wanted(phase);
           });
}

void set_builtin_overlay_activity(openrac_mod* mod, bool (*active)()) {
    // Only a built-in, during its own load.
    if (!mod || mod != g_loading || !mod->built_in) {
        return;
    }

    const auto callback = std::ranges::find(g_overlays, mod, &OverlayCallback::mod);

    // A built-in that asked for no overlay has nothing to check.
    if (callback != g_overlays.end()) {
        callback->active = active;
    }
}

bool overlay_wanted_under_hud(std::uint32_t phase) {
    return phase != 0 && std::any_of(g_overlays.begin(), g_overlays.end(), [&](const auto& c) {
               return (c.phases & OPENRAC_OVERLAY_UNDER_HUD) != 0 && c.wanted(phase);
           });
}

const openrac_mod* overlay_mod() {
    return g_overlay_mod;
}

void run_overlays(const openrac_overlay& overlay) {
    // The call under the game's 2D (interface 1.41) is only for the mods that asked for it.
    const bool under_hud = overlay.layer == OPENRAC_OVERLAY_LAYER_UNDER_HUD;

    // In the order the mods asked, so the last one draws on top.
    for (const OverlayCallback& c : g_overlays) {
        // A mod draws only over the phases and the layer it asked for.
        if ((!under_hud || (c.phases & OPENRAC_OVERLAY_UNDER_HUD) != 0)
            && c.wanted(overlay.phase)) {
            g_overlay_mod = c.mod;
            c.fn(c.user, &overlay);
        }
    }

    g_overlay_mod = nullptr;
}

bool run_menu_page(int index, const openrac_menu_frame& frame) {
    // A page that is no longer there (its mod was taken back) is closed.
    if (index < 0 || index >= menu_entry_count()) {
        return true;
    }

    const MenuCallback& c = g_menus[static_cast<std::size_t>(index)];

    g_drawing = c.mod;
    const int result = c.fn(c.user, &frame);

    g_drawing = nullptr;

    return result != OPENRAC_MENU_STAY;
}

bool takes_cursor(const UiItem& item) {
    return item.kind != OPENRAC_UI_TEXT && (item.flags & OPENRAC_UI_DISABLED) == 0;
}

int ui_page_count() {
    return static_cast<int>(g_ui_pages.size());
}

const UiPage* ui_page(int page) {
    // An id past the pages names none.
    if (page < 0 || page >= ui_page_count()) {
        return nullptr;
    }

    return &g_ui_pages[static_cast<std::size_t>(page)].page;
}

int ui_main_item_count() {
    return static_cast<int>(g_ui_main.size());
}

const UiMainItem* ui_main_item(int index) {
    // An index past the items names none.
    if (index < 0 || index >= ui_main_item_count()) {
        return nullptr;
    }

    return &g_ui_main[static_cast<std::size_t>(index)];
}

int ui_pause_item_count() {
    return static_cast<int>(g_ui_pause.size());
}

const UiPauseItem* ui_pause_item(int index) {
    // An index past the items names none.
    if (index < 0 || index >= ui_pause_item_count()) {
        return nullptr;
    }

    return &g_ui_pause[static_cast<std::size_t>(index)];
}

void ui_set_shown(int page, bool question_open) {
    g_ui_shown = page >= 0 && page < ui_page_count() ? page : -1;
    g_ui_question = g_ui_shown >= 0 && question_open;
}

void ui_set_main_menu(bool up) {
    g_ui_main_menu = up;
}

void ui_set_cursor(int page, int item) {
    // Only a page there is, onto an item it has.
    if (page >= 0 && page < ui_page_count()) {
        UiPage& p = g_ui_pages[static_cast<std::size_t>(page)].page;

        p.cursor = settle_cursor(p, item);
    }
}

void ui_set_choice(int page, int item, std::uint32_t choice) {
    // Only a choice of a page there is, to one of its values.
    if (page < 0 || page >= ui_page_count()) {
        return;
    }

    UiPage& p = g_ui_pages[static_cast<std::size_t>(page)].page;

    // An item the page has.
    if (item >= 0 && item < static_cast<int>(p.items.size())) {
        UiItem& it = p.items[static_cast<std::size_t>(item)];

        // A choice item, and one of its values.
        if (it.kind == OPENRAC_UI_CHOICE && choice < it.choices.size()) {
            it.choice = choice;
        }
    }
}

void ui_send(int page, openrac_ui_event event) {
    // A page that is no longer there (its mod was taken back) hears nothing.
    if (page < 0 || page >= ui_page_count()) {
        return;
    }

    const UiPageCallback& c = g_ui_pages[static_cast<std::size_t>(page)];

    event.size = sizeof(openrac_ui_event);
    event.cursor = c.page.cursor;
    c.fn(c.user, page, &event);
}

UiRequests take_ui_requests() {
    return std::exchange(g_ui_requests, UiRequests{});
}

namespace {

// ---- Test save states (OPENRAC_SAVESTATE_SAVE / OPENRAC_SAVESTATE_LOAD) ----
// A file is a small header of its own, then the snapshot the mods' calls make (snapshot_save_of):
// guest memory, the allocation maps, the IOP/interrupt/sound state and the tick state. For tests
// and debugging (start at a bug's moment instead of replaying minutes of play), only for the exact
// build that wrote it; nothing happens unless one of the two variables is set.

struct DebugStateHeader {
    char magic[8];
    std::uint32_t version;
    std::int32_t overlay;    // the level whose program was loaded
    std::uint32_t boundary;  // which tick boundary: 0 sceGsSyncV's, 1 the one a VIF1 send makes
    std::uint32_t vu0_size;  // sizeof(openrac_vu0_state): VU0's registers follow the header
    std::uint64_t frame;     // the game's tick
    std::uint64_t payload;   // the snapshot's bytes after this header
};

constexpr char kDebugStateMagic[8] = {'O', 'R', 'A', 'C', 'T', 'S', 'T', '1'};
constexpr std::uint32_t kDebugStateVersion = 2;

bool debug_save(
    const Host* host, std::uint32_t tick, std::uint32_t boundary, const std::string& file
) {
    const auto started = std::chrono::steady_clock::now();
    const std::size_t size = snapshot_size_of(host);
    std::vector<std::uint8_t> bytes(size);

    // Without a snapshot size, or when the save call fails, there is nothing to write.
    if (size == 0 || snapshot_save_of(host, bytes.data(), size) != 0) {
        log::error("OPENRAC_SAVESTATE_SAVE: the snapshot at tick {} failed", tick);
        return false;
    }

    DebugStateHeader header{};

    std::memcpy(header.magic, kDebugStateMagic, sizeof(header.magic));
    header.version = kDebugStateVersion;
    header.overlay = host->loaded_level();
    header.boundary = boundary;
    header.frame = tick;
    header.payload = size;
    header.vu0_size = sizeof(openrac_vu0);
    std::ofstream out(fs::path(file), std::ios::binary | std::ios::trunc);

    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    // VU0's registers are host state (ee.h), not guest memory, and the game's macro-mode code reads
    // values a previous tick left in them.
    out.write(reinterpret_cast<const char*>(&openrac_vu0), sizeof(openrac_vu0));
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(size));
    out.close();

    // The stream's error flag is checked after the close, so a write that did not complete is
    // reported.
    if (!out) {
        log::error("OPENRAC_SAVESTATE_SAVE: cannot write {}", file);
        return false;
    }

    // The saving run then restores what it saved, as a load does (sounds cut and rebuilt from the
    // saved banks, the renderer rebuilt, VU0 as saved): sounds playing are not in the state, so
    // without this the run that saved and the runs that load it would part at the first sound the
    // game asks about. With it the saving run is the reference the loads repeat tick for tick.
    if (snapshot_load_of(host, bytes.data(), size) != 0) {
        log::error("OPENRAC_SAVESTATE_SAVE: the saving run could not restore its own state");
    }

    log::info(
        "savestate: saved tick {} (level {}, boundary {}) to {} ({} MB, {:.0f} ms)",
        tick,
        header.overlay,
        boundary,
        file,
        (size + sizeof(header)) >> 20,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count()
    );

    return true;
}

// OPENRAC_SAVESTATE_HOTKEY_DIR: a press asks (the window's thread), the next tick boundary writes.
std::atomic<bool> g_hotkey_save_wanted{false};
std::mutex g_hotkey_result_lock;
HotkeySavestateResult g_hotkey_result;

std::optional<std::string> hotkey_dir() {
    static const std::optional<std::string> dir = [] {
        const std::optional<std::string_view> v = env::value(env::Var::SavestateHotkeyDir);
        return v && !v->empty() ? std::optional<std::string>(std::string(*v)) : std::nullopt;
    }();

    return dir;
}

void hotkey_savestate(const Host* host, std::uint32_t tick, std::uint32_t boundary) {
    const std::optional<std::string> dir = hotkey_dir();

    // Only a pending F8 press with OPENRAC_SAVESTATE_HOTKEY_DIR set writes a state; taking the
    // press clears it.
    if (!dir || !g_hotkey_save_wanted.exchange(false)) {
        return;
    }

    std::error_code ec;

    fs::create_directories(fs::path(*dir), ec);
    const std::string file = (fs::path(*dir) / std::format("hotkey_f{}.state", tick)).string();
    const bool ok = debug_save(host, tick, boundary, file);

    // The log says where the state went and how to load it, or that the write failed.
    if (ok) {
        log::info(
            "savestate saved: {} (F8 at frame {}, level {}; load: OPENRAC_SAVESTATE_LOAD={})",
            file,
            tick,
            host->loaded_level(),
            file
        );
    } else {
        log::error("savestate: F8 at frame {} could not write {}", tick, file);
    }

    const std::lock_guard<std::mutex> lock(g_hotkey_result_lock);

    g_hotkey_result = HotkeySavestateResult{.done = true, .ok = ok, .file = file};
}

// OPENRAC_SAVESTATE_SAVE=FRAME:FILE,...: the list, each entry written once.
std::vector<std::pair<std::uint64_t, std::string>> debug_save_list() {
    std::vector<std::pair<std::uint64_t, std::string>> list;
    const std::optional<std::string_view> spec = env::value(env::Var::SavestateSave);

    // OPENRAC_SAVESTATE_SAVE is not set: nothing to save.
    if (!spec) {
        return list;
    }

    std::string_view rest = *spec;

    // The loop ends when every comma-separated entry has been read.
    while (!rest.empty()) {
        const std::size_t comma = rest.find(',');
        const std::string_view item = rest.substr(0, comma);
        const std::size_t colon = item.find(':');

        // An entry is FRAME:FILE with both parts present; any other non-empty entry is reported and
        // skipped.
        if (colon != std::string_view::npos && colon > 0 && colon + 1 < item.size()) {
            list.emplace_back(
                std::strtoull(std::string(item.substr(0, colon)).c_str(), nullptr, 10),
                std::string(item.substr(colon + 1))
            );
        } else if (!item.empty()) {
            log::warn("OPENRAC_SAVESTATE_SAVE: '{}' is not FRAME:FILE", item);
        }

        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
    }

    return list;
}

void debug_savestates(std::uint32_t tick, std::uint32_t boundary) {
    const Host* host = g_savestate_host;

    // The state's header holds the level, so saving and loading both need the host's loaded_level.
    if (host == nullptr || host->loaded_level == nullptr) {
        return;
    }

    // Each save at the first boundary from its FRAME on.
    static std::vector<std::pair<std::uint64_t, std::string>> saves = debug_save_list();

    // Each entry is written once, then dropped from the list.
    for (auto it = saves.begin(); it != saves.end();) {
        // An entry is due at the first boundary at or after its FRAME.
        if (tick >= it->first) {
            debug_save(host, tick, boundary, it->second);
            it = saves.erase(it);
        } else {
            ++it;
        }
    }

    hotkey_savestate(host, tick, boundary);

    // OPENRAC_SAVESTATE_LOAD=FILE[@FRAME]: restored once. Without @FRAME, at the first boundary of
    // the same kind where the same level's program runs and the player has control: the run booted
    // to the level the state was saved in, so the loop on the host's stack is that level's.
    static const std::optional<std::string_view> load_spec = env::value(env::Var::SavestateLoad);
    static bool load_done = !load_spec || load_spec->empty();

    // The load was done, or never asked for: nothing more to do at this boundary.
    if (load_done) {
        return;
    }

    static std::string load_file;

    static long long load_at = -1;
    static std::vector<std::uint8_t> state;
    static DebugStateHeader header{};
    static openrac_vu0_state vu0{};
    static bool read = false;

    // The first boundary reads and checks the file; later ones only wait for the moment to restore.
    if (!read) {
        read = true;
        load_file = std::string(*load_spec);
        const std::size_t at = load_file.rfind('@');

        // A trailing @ and digits name the tick to restore at; the rest is the file's path.
        if (at != std::string::npos && at + 1 < load_file.size()
            && load_file.find_first_not_of("0123456789", at + 1) == std::string::npos) {
            load_at = std::strtoll(load_file.c_str() + at + 1, nullptr, 10);
            load_file.resize(at);
        }

        std::ifstream in(fs::path(load_file), std::ios::binary);

        in.read(reinterpret_cast<char*>(&header), sizeof(header));

        // A header that is not this build's (magic, version, snapshot size or VU0 size), or VU0
        // registers cut short, ends the run.
        if (!in || std::memcmp(header.magic, kDebugStateMagic, sizeof(header.magic)) != 0
            || header.version != kDebugStateVersion || header.payload != snapshot_size_of(host)
            || header.vu0_size != sizeof(vu0)
            || !in.read(reinterpret_cast<char*>(&vu0), sizeof(vu0))) {
            log::error(
                "OPENRAC_SAVESTATE_LOAD: {} is not a save state of this build ({} bytes wanted)",
                load_file,
                snapshot_size_of(host)
            );
            std::exit(5);
        }

        state.resize(header.payload);
        in.read(reinterpret_cast<char*>(state.data()), static_cast<std::streamsize>(state.size()));

        // The snapshot's bytes are cut short, which ends the run.
        if (!in) {
            log::error("OPENRAC_SAVESTATE_LOAD: {} is cut short", load_file);
            std::exit(5);
        }

        log::info(
            "savestate: {} holds tick {} of level {} (boundary {}); restored {}",
            load_file,
            header.frame,
            header.overlay,
            header.boundary,
            load_at >= 0 ? std::format("at tick {}", load_at)
                         : std::string("once that level has control")
        );
    }

    // With @FRAME the state is restored from that tick on; without it, when the saved level has
    // control.
    if (load_at >= 0) {
        // Before the @FRAME tick, wait.
        if (static_cast<long long>(tick) < load_at) {
            return;
        }
    } else {
        const std::int64_t since = host->since_control != nullptr ? host->since_control() : -1;

        // Wait until the saved level's program runs, the player has control and the boundary is of
        // the kind the state was saved at.
        if (host->loaded_level() != header.overlay || since < 0 || boundary != header.boundary) {
            return;
        }
    }

    load_done = true;
    const auto started = std::chrono::steady_clock::now();

    // A state the snapshot call refuses (another build, game or disc) ends the run.
    if (snapshot_load_of(host, state.data(), state.size()) != 0) {
        log::error(
            "OPENRAC_SAVESTATE_LOAD: {} was refused (another build, game or disc?)", load_file
        );
        std::exit(5);
    }

    openrac_vu0 = vu0;
    log::info(
        "savestate: restored tick {} of level {} at tick {} ({:.0f} ms)",
        header.frame,
        header.overlay,
        tick,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count()
    );
    std::vector<std::uint8_t>().swap(state);
}

}  // namespace

bool hotkey_savestate_enabled() {
    return hotkey_dir().has_value();
}

void request_hotkey_savestate() {
    // The hotkey counts only when OPENRAC_SAVESTATE_HOTKEY_DIR names a directory.
    if (hotkey_savestate_enabled()) {
        g_hotkey_save_wanted = true;
    }
}

HotkeySavestateResult take_hotkey_savestate_result() {
    const std::lock_guard<std::mutex> lock(g_hotkey_result_lock);

    return std::exchange(g_hotkey_result, HotkeySavestateResult{});
}

void tick_boundary(std::uint32_t tick, std::uint32_t boundary) {
    debug_savestates(tick, boundary);

    // No mod asked: the flags stay down.
    if (g_tick_boundaries.empty()) {
        return;
    }

    g_in_tick_boundary = true;
    g_state_restored = false;

    // In the order the mods asked; g_tick_mod names the one running, for the snapshot calls.
    for (const TickBoundaryCallback& callback : g_tick_boundaries) {
        g_tick_mod = callback.mod;
        callback.fn(callback.user, tick);

        // A loaded snapshot is another tick: the callbacks after it would see the wrong state.
        if (g_state_restored) {
            break;
        }
    }

    g_tick_mod = nullptr;
    g_in_tick_boundary = false;
}

const std::vector<DeveloperMenu>& developer_menus() {
    return g_developer_menus;
}

void queue_developer_menu_action(openrac_mod* mod, std::uint32_t action) {
    // Action 0 is no action: a mod's ids are nonzero.
    if (mod == nullptr || action == 0) {
        return;
    }

    // Only the mod's first tab is looked at: take_developer_menu_action reads that one's queue.
    for (DeveloperMenu& menu : g_developer_menus) {
        // Another mod's tab.
        if (menu.mod != mod) {
            continue;
        }

        // A locked row (1.28) does nothing, and a plain row to read is not pressed.
        const bool pressable = std::any_of(
            menu.items.begin(), menu.items.end(), [action](const DeveloperMenuItem& item) {
                return item.action == action && !item.locked
                       && !(item.info && item.kind == MenuItemKind::Press);
            }
        );

        // An action the tab does not have, or cannot press, is dropped.
        if (pressable) {
            menu.actions.push_back(action);
        }

        return;
    }
}

void set_developer_menu_value(openrac_mod* mod, std::uint32_t action, int value) {
    DeveloperMenuItem* item = mod != nullptr ? developer_menu_item(mod, action) : nullptr;

    // A locked item keeps its value.
    if (item == nullptr || item->locked) {
        return;
    }

    // A switch is 0 or 1; a choice is an index of its values; a press has no value.
    const bool fits = item->kind == MenuItemKind::Switch
                          ? value == 0 || value == 1
                          : item->kind == MenuItemKind::Choice && value >= 0
                                && value < static_cast<int>(item->values.size());

    // A value the item cannot have is ignored.
    if (!fits) {
        return;
    }

    item->value = value;
    queue_developer_menu_action(mod, action);
}

int loaded_count() {
    return static_cast<int>(g_loaded.size());
}

bool loaded(std::string_view id) {
    return std::any_of(g_loaded.begin(), g_loaded.end(), [&](const auto& mod) {
        return mod != nullptr && mod->id == id;
    });
}

const openrac_api& api_for_tests() {
    return g_api;
}

const char* mod_id(const openrac_mod* mod) {
    return mod != nullptr ? mod->id.c_str() : "a mod";
}

bool holds_hook(const openrac_mod* mod, const char* name) {
    // No mod, or no name, holds nothing.
    if (mod == nullptr || name == nullptr) {
        return false;
    }

    // A mod's hooks are kept by id, so an alias is turned into one first.
    const char* id = g_host != nullptr ? hook_id(*g_host, name) : name;

    return std::any_of(mod->hooks.begin(), mod->hooks.end(), [&](const std::string& h) {
        return h == id;
    });
}

fs::path mod_file(const openrac_mod* mod, const char* path) {
    // No mod, or no path, names no file.
    if (mod == nullptr || path == nullptr) {
        return {};
    }

    // "pack:<path>": a file of the edited levels' pack (pack_folder), such as a cutscene's voice.
    fs::path root = mod->dir;

    // The prefix is 5 characters; with no pack loaded the file is none.
    if (std::strncmp(path, "pack:", 5) == 0) {
        path += 5;
        const char* pack = pack_folder();

        root = pack != nullptr ? fs::path(pack) : fs::path();
    }

    // A path with "." or ".." parts could leave the folder.
    if (root.empty() || !folder_path(path)) {
        return {};
    }

    const fs::path file = root / fs::path(std::u8string(path, path + std::strlen(path)));
    std::error_code e;

    // A folder, or nothing there, is no file.
    return fs::is_regular_file(file, e) ? file : fs::path();
}

namespace {

// Unloads every mod and takes back its hooks, last loaded first, and closes its library.
void unload_all() {
    remove_weapon_wheel_hooks();
    // No service may outlive its library: forgotten before the mods unload.
    drop_services(nullptr);
    unload();
    drop_texts(nullptr);

    // Last loaded first, so each hook slot gets back what it held before.
    for (auto it = g_loaded.rbegin(); it != g_loaded.rend(); ++it) {
        undo(it->get());

        // A built-in or a script mod has no library to close.
        if ((*it)->library != nullptr) {
            library::close((*it)->library);
        }
    }
}

// Forgets everything the mods registered and the state that follows them.
void clear_registrations() {
    scripts::reset();
    g_outcomes.clear();
    g_loaded.clear();
    g_vulkan_queue_declared = false;
    g_asset_roots.clear();
    g_frames.clear();
    g_settings_callbacks.clear();
    g_list_seen.reset();
    reset_save_data();
    g_list_wait = 0;
    g_list_unwritten_said = false;
    g_pads.clear();
    g_menus.clear();
    drop_menu_options(nullptr);
    g_overlays.clear();
    g_developer_menus.clear();
    g_ui_pages.clear();
    g_ui_main.clear();
    g_ui_pause.clear();
    g_ui_shown = -1;
    g_ui_question = false;
    g_ui_main_menu = false;
    g_ui_requests = UiRequests{};
    reset_play();
    g_party_replay = false;
    g_tick_boundaries.clear();
    g_tick_mod = nullptr;
    g_in_tick_boundary = false;
    g_state_restored = false;
    g_frame_callbacks = false;
}

// Takes back what the program gave the mods: the pad hook, the views and the Vulkan setup.
void take_back_host_hooks() {
    // The program's hooks into the mods are taken back, where it gave them.
    if (g_host != nullptr && g_host->pad_hook != nullptr) {
        *g_host->pad_hook = nullptr;
    }

    // No mod's views are drawn after this.
    if (g_host != nullptr && g_host->set_views != nullptr) {
        g_host->set_views(nullptr);
    }

    // No mod's Vulkan setup is used after this.
    if (g_host != nullptr && g_host->set_vulkan_setup != nullptr) {
        g_host->set_vulkan_setup(nullptr);
    }
}

}  // namespace

void reset() {
    unload_all();
    clear_registrations();
    take_back_host_hooks();
    crash::set_mods(nullptr, 0);
    g_images.clear();
    g_host = nullptr;
}

}  // namespace openrac::mods

// Called only by the native query points, never from the matching console source.
extern "C" int32_t openrac_mod_play_query(
    uint32_t kind, uint32_t subject, int32_t index, int32_t original, int32_t alternate
) {
    using namespace openrac::mods::detail;
    return g_play_queries.query(kind, api_loaded_level(), subject, index, original, alternate);
}
