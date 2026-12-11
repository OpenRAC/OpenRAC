// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Ratchet & Clank's profiles (game/common/profile.h): one per disc (PAL v2.00 and v1.00,
// NTSC-U, NTSC-J), each answering the host program with game_state.h's reads over its own tables of
// addresses (game_state.cpp), the boot program's and each level program's, and with the
// executable's addresses the frontend reads for the hero's shadow and state.
//
// It defines game_profile() for the programs that link it, and so picks which disc's profile a
// game id names, as rac1_addresses() does.

#include "game/common/profile.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "draw_distance_lists.h"
#include "game/common/draw_distance_list.h"
#include "game/rac1/game_state.h"
#include "game/rac1/gameplay_lighting.h"
#include "game/rac1/host/collision_notes.h"
#include "game/rac1/profile_rac1-jp.h"
#include "game/rac1/profile_rac1-pal1.h"
#include "game/rac1/ship_visor.h"
#include "game/rac1/shrub_proc.h"
#include "openrac/guest.h"
#include "renderer/math.h"

namespace openrac::game::rac1 {
namespace {

// The number of level programs, each with its own copy of the engine's globals and so its own
// table in game_state.h.
constexpr int kLevels = 19;

// What one disc's executable keeps at addresses of its own, outside game_state.h's tables.
struct ExecutableAddresses {
    std::uint32_t shadow_directions;  // The four directions the hero's shadow is cast along.
    std::uint32_t hero_state;         // The hero's record (games/rac1's D_0013F450 on PAL).
    std::uint32_t world_update_time;  // The frame clock create_moby compares a slot's +0x38 to.
    std::uint32_t particle_updates;   // The particle updates, by a particle record's type byte.
};

// Each disc's executable addresses: PAL's as games/rac1 has them, NTSC-U's the same data in
// SCUS-97199 (rac1-ntsc's rac1_version.h pairs the hero's record).
constexpr ExecutableAddresses kPalExecutable{0x001CAE00u, 0x0013F450u, 0x0015F6F0u, 0x001CE100u};
constexpr ExecutableAddresses kNtscExecutable{0x001CAA80u, 0x0013F350u, 0x0015F60Cu, 0x001CDD80u};
// PAL v1.00's and NTSC-J's, carried from PAL's (profile_rac1-pal1.h, profile_rac1-jp.h).
constexpr ExecutableAddresses kPal1Executable OPENRAC_RAC1_PAL1_EXECUTABLE;
constexpr ExecutableAddresses kJpExecutable OPENRAC_RAC1_JP_EXECUTABLE;

// Each disc's gold bolt reads (host::GoldBoltReads): PAL's as games/rac1 has them, the others the
// same data in their release (rac1-ntsc's rac1_version.h, release/release_names.json of rac1-pal1
// and rac1-jp).
constexpr host::GoldBoltReads kPalGoldBolt{1, 0x00161FA0u, 0x00160098u, 0x001600A0u, 0x0015EE6Cu};
constexpr host::GoldBoltReads kNtscGoldBolt{1, 0x00161F10u, 0x0015FFD8u, 0x0015FFE0u, 0x0015ED6Cu};
constexpr host::GoldBoltReads kPal1GoldBolt{1, 0x00161E90u, 0x0015FF98u, 0x0015FFA0u, 0x0015ED6Cu};
constexpr host::GoldBoltReads kJpGoldBolt{1, 0x00161F90u, 0x00160098u, 0x001600A0u, 0x0015EE6Cu};

// Developer tools, for a diagnostics recording: the moby table's spawn range (create_moby takes
// a slot there whose state is 0xFE or more and whose +0x38 the frame clock has reached), with its
// free slots and the classes of the mobys spawned in it; and, with host/collision.c's watch, the
// collision queries that started near Ratchet since the last tick, after which it watches him
// again.
std::string notes(
    std::span<const std::uint8_t> ram,
    const GameAddresses& a,
    const host::GameState& state,
    std::uint32_t clock,
    OpenracCollWatch* watch
) {
    const auto word = [&](std::uint32_t at) -> std::uint32_t {
        at = openrac_guest_ram_address_for_size(at, static_cast<std::uint32_t>(ram.size()));

        // A word past the end of memory reads as zero.
        if (at + 4 > ram.size()) {
            return 0;
        }

        std::uint32_t v;
        std::memcpy(&v, ram.data() + at, 4);
        return v;
    };
    const auto byte = [&](std::uint32_t at) -> unsigned {
        at = openrac_guest_ram_address_for_size(at, static_cast<std::uint32_t>(ram.size()));
        // A byte past the end of memory reads as zero.
        return at < ram.size() ? ram[at] : 0u;
    };
    const auto number = [](float v) {
        // JSON has no NaN or infinity, so those print as null.
        return std::isfinite(v) ? std::format("{:.6g}", v) : std::string("null");
    };
    const auto class_of = [&](std::uint32_t moby) {
        return static_cast<std::int16_t>(word(moby + 0xA4) >> 16);
    };

    const std::uint32_t first = openrac_guest_ram_address_for_size(
        word(a.moby_first), static_cast<std::uint32_t>(ram.size())
    );
    const std::uint32_t end = openrac_guest_ram_address_for_size(
        word(a.moby_end), static_cast<std::uint32_t>(ram.size())
    );
    std::string free_slots;
    unsigned free = 0;
    std::map<int, unsigned> classes;

    // Only a table inside memory and made of whole records is walked; otherwise nothing is counted.
    if (first != 0 && end > first && end <= ram.size() && (end - first) % 0x100 == 0) {
        // One record of 0x100 bytes a moby.
        for (std::uint32_t m = first; m < end; m += 0x100) {
            // A state under 0xFE is a slot in use: only its class is counted.
            if (byte(m + 0x20) < 0xFE) {
                ++classes[class_of(m)];
                continue;
            }

            // Only the first 24 free slots are listed, which keeps the note short.
            if (free < 24) {
                // The slot, its state and its spawn frame (+0x38, both words).
                free_slots += std::format(
                    "{}[\"{:06X}\",{},{},{}]",
                    free ? "," : "",
                    m,
                    byte(m + 0x20),
                    word(m + 0x38),
                    word(m + 0x3C)
                );
            }

            ++free;
        }
    }

    std::string out = std::format("{{\"mobys\":{{\"range\":[\"{:06X}\",\"{:06X}\"]", first, end);

    out += std::format(",\"clock\":{},\"free\":{}", static_cast<std::int32_t>(word(clock)), free);
    out += ",\"free_slots\":[" + free_slots + "],\"classes\":{";
    bool any = false;

    // Each class with its count, in class order.
    for (const auto& [id, count] : classes) {
        out += std::format("{}\"{}\":{}", any ? "," : "", id, count);
        any = true;
    }

    out += "}}";

    // Without host/collision.c's watch there are no collision queries to report.
    if (watch != nullptr) {
        out += std::format(
            ",\"collision\":{{\"calls\":{},\"hits\":{},\"near\":[", watch->calls, watch->hits
        );

        // Each noted query, up to the watch's count and no further than its array.
        for (std::uint32_t i = 0; i < watch->count && i < std::size(watch->notes); ++i) {
            const OpenracCollNote& n = watch->notes[i];

            out += std::format(
                "{}{{\"entry\":{},\"flags\":\"{:X}\",\"result\":{},\"out\":\"{:06X}\"",
                i ? "," : "",
                n.entry,
                n.flags,
                n.result,
                n.out
            );
            out += std::format(
                ",\"ignore\":[\"{:06X}\",\"{:08X}\"],\"template\":\"{:06X}\"",
                n.ignore,
                n.ignore_word,
                n.tmpl
            );
            out += std::format(
                ",\"a\":[{},{},{}],\"b\":[{},{},{}],\"output\":\"",
                number(n.a[0]),
                number(n.a[1]),
                number(n.a[2]),
                number(n.b[0]),
                number(n.b[1]),
                number(n.b[2])
            );

            // The query's output words, as it wrote them, space-separated.
            for (std::size_t k = 0; k < std::size(n.output); ++k) {
                out += std::format("{}{:08X}", k ? " " : "", n.output[k]);
            }

            const std::uint32_t hit = openrac_guest_ram_address_for_size(
                n.output[0], static_cast<std::uint32_t>(ram.size())
            );
            // A query that hit nothing has no class: -1.
            out += std::format("\",\"hit_class\":{}}}", hit != 0 ? class_of(hit) : -1);
        }

        out += "]}";
        // The next tick's queries, near where Ratchet is now.
        watch->calls = watch->hits = watch->count = 0;
        watch->rr = 0.0f;

        // The watch centres on Ratchet, 3 units round, when he is among the mobys.
        for (const host::LiveMoby& m : state.mobys) {
            // Ratchet is class 0 (assumed).
            if (m.class_id == 0) {
                watch->point[0] = m.matrix[12];
                watch->point[1] = m.matrix[13];
                watch->point[2] = m.matrix[14];
                watch->rr = 3.0f * 3.0f;
                break;
            }
        }
    }

    out += "}";

    return out;
}

// One disc's profile: its boot program's table, its level programs' tables and its executable's
// addresses. Ratchet & Clank's levels are extracted for the port, and its frame is one of two list
// buffers it alternates (the defaults of host::GameProfile).
class Profile final : public host::GameProfile {
public:
    // Makes the profile of the disc whose tables are `boot`, `levels` and `executable`, which
    // outlive it.
    constexpr Profile(
        const GameAddresses& boot,
        const GameAddresses (&levels)[kLevels],
        const ExecutableAddresses& executable,
        const host::GoldBoltReads& gold_bolt
    ) noexcept
        : m_boot(boot),
          m_levels(levels),
          m_executable(executable),
          m_gold_bolt(gold_bolt) {}

    host::GameState read_state(std::span<const std::uint8_t> ram, int level) const override {
        return read_game_state(ram, addresses(level));
    }

    renderer::CloudShadowSettings cloud_shadow_defaults(int level) const override {
        // Only Rilgar (level 5) has the rain's cloud shadows; the other levels keep none.
        if (level != 5) {
            return {};
        }

        // Rilgar's rainy gameplay scene.
        return {
            .enabled = true,
            .speed = .25f,
            .undulation = .285f,
            .scale = .063f,
            .maximum = .69f,
            .strength = 1.f,
        };
    }

    std::optional<host::LiveMoby> read_moby(
        std::span<const std::uint8_t> ram, std::uint32_t moby
    ) const override {
        return read_live_moby(ram, moby);
    }

    std::optional<std::uint8_t> moby_distance_fade(
        const std::uint8_t* moby, const host::GameState& state
    ) const override {
        return rac1::moby_distance_fade(moby, state);
    }

    std::vector<host::ShrubDraw> shrub_draws(
        std::span<const std::uint8_t> ram, int level
    ) const override {
        return shrub_proc(ram, addresses(level), shrub_class_table(&m_boot == &kRac1Ntsc, level));
    }

    std::uint32_t shown_chain(std::span<const std::uint8_t> ram, int level) const override {
        return rac1::shown_chain(ram, addresses(level));
    }

    std::uint32_t shadow_directions() const override { return m_executable.shadow_directions; }

    std::uint32_t hero_state() const override { return m_executable.hero_state; }

    bool has_levels() const override { return true; }

    // The game never sends the pad a motor command (no sceVib or scePadSetActDirect call).
    bool has_rumble() const override { return false; }

    // Only quads with an id move (rac1_effect_quad_id: the ship's glass).
    bool interpolates_effect_quads() const override { return true; }

    // The liquids' strip program: entry 0 loads the clip matrix, entry 0xE cuts each triangle at
    // the clip planes before the GS draws it. Its VU1 code is the same in SCUS-97199 and
    // SCES-50916.
    std::optional<StripCutProgram> strip_cut_program() const override {
        return StripCutProgram{0x0, 0xE};
    }

    bool gameplay_essential(int class_id) const override { return essential_moby(class_id); }

    // The classes in game/rac1/draw_distance.tsv (Pokitaru's class 1161) keep the game's draw
    // distance at every Draw distance.
    bool keeps_game_draw_distance(int class_id) const override {
        static const host::DrawDistanceList list{host::kRac1DrawDistanceList};

        return list.has(class_id);
    }

    // Level mode 2 is a real-time cutscene (rac1/host/front_end.c).
    std::optional<std::uint32_t> cutscene_mode() const override { return 2; }

    std::optional<std::uint32_t> pause_mode() const override { return 3; }

    // Level mode 4 is the freeze (mode_freeze_init, update_mode_freeze): its picture draws the
    // level again as it stopped (draw_dialog_background_and_text).
    std::optional<std::uint32_t> freeze_mode() const override { return 4; }

    std::uint32_t particle_updates() const override { return m_executable.particle_updates; }

    // process_pad_input (games/rac1's func_002181F0): |byte - 0x7F| from 0x30, over 0x4C.
    std::array<int, 2> stick_dead_zone() const override { return {0x30, 0x4C}; }

    std::optional<host::GoldBoltReads> gold_bolt_reads() const override { return m_gold_bolt; }

    std::string diagnostics(
        std::span<const std::uint8_t> ram,
        int level,
        const host::GameState& state,
        const host::DiagnosticsInput& input
    ) const override {
        return notes(
            ram,
            addresses(level),
            state,
            input.relocate(m_executable.world_update_time),
            static_cast<OpenracCollWatch*>(input.game)
        );
    }

    void diagnostics_off(const host::DiagnosticsInput& input) const override {
        // A zero radius stops the watch; there is none when the game gave the frontend no watch.
        if (auto* watch = static_cast<OpenracCollWatch*>(input.game)) {
            watch->rr = 0.0f;
        }
    }

    std::optional<std::array<float, 2>> water_projectile(int class_id) const override {
        // Shared PAL/NTSC classes (extractor/moby_classes.tsv); equipped weapons/ammo are excluded.
        switch (class_id) {
            case 305:
                return std::array{.25f, .45f};  // Blaster's homing shot (CLASS_HOMING_SHOT).
            case 121:
            case 230:
            case 248:
            case 281:
            case 425:
            case 545:
            case 882:
            case 938:
                return std::array{.45f, .7f};  // Thrown bombs.
            case 41:
            case 49:
            case 50:
            case 82:
            case 153:
            case 172:
            case 295:
            case 409:
            case 435:
            case 457:
            case 458:
            case 470:
            case 564:
            case 819:
            case 922:
            case 1034:
            case 1233:
            case 1355:
            case 1475:
                return std::array{.3f, .6f};  // Player and enemy missiles.
            default:
                return std::nullopt;
        }
    }

    // Only NTSC-U's canopy layouts have verified anchor signatures; other discs retain retail
    // geometry.
    LevelGeometryPreparer level_geometry_preparer() const override {
        return &m_boot == &kRac1Ntsc ? add_ship_visor : nullptr;
    }

    // The water lily class is shared by PAL and NTSC (extractor/moby_classes.tsv).
    bool floats_on_water(int class_id) const override { return class_id == 695; }

    // The moby's save_id (+0xB2, host/world.c MOBY_UID): its record's spawn id, 0xFFFF none.
    int moby_spawn_id(const std::uint8_t* moby) const override {
        std::uint16_t id = 0;

        std::memcpy(&id, moby + 0xB2, sizeof id);
        return id != 0xFFFFu ? id : -1;
    }

private:
    // Returns the table of the program loaded: a level's, or the boot program's when `level` is
    // not one (-1 before the first level).
    const GameAddresses& addresses(int level) const {
        // Only a level number has a table of its own; the title and the menus run the boot program.
        if (level >= 0 && level < kLevels) {
            return m_levels[level];
        }

        return m_boot;
    }

    const GameAddresses& m_boot;               // The boot program's table, a constant.
    const GameAddresses (&m_levels)[kLevels];  // The level programs' tables, constants.
    const ExecutableAddresses& m_executable;   // The executable's addresses, a constant.
    const host::GoldBoltReads& m_gold_bolt;    // The gold bolt preview's reads, a constant.
};

// The four discs' profiles, constants for the program's life.
const Profile kPalProfile{kRac1Pal, kRac1PalLevels, kPalExecutable, kPalGoldBolt};
const Profile kNtscProfile{kRac1Ntsc, kRac1NtscLevels, kNtscExecutable, kNtscGoldBolt};
const Profile kPal1Profile{kRac1Pal1, kRac1Pal1Levels, kPal1Executable, kPal1GoldBolt};
const Profile kJpProfile{kRac1Jp, kRac1JpLevels, kJpExecutable, kJpGoldBolt};

}  // namespace
}  // namespace openrac::game::rac1

namespace openrac::host {

const GameProfile& game_profile(std::string_view game) {
    // Each other disc's id picks its tables; any other id reads as PAL, as rac1_addresses() does.
    if (game == "rac1-ntsc") {
        return game::rac1::kNtscProfile;
    }

    // PAL v1.00's tables are carried from PAL v2.00's (profile_rac1-pal1.h).
    if (game == "rac1-pal1") {
        return game::rac1::kPal1Profile;
    }

    // NTSC-J's tables are carried from PAL v2.00's too (profile_rac1-jp.h).
    if (game == "rac1-jp") {
        return game::rac1::kJpProfile;
    }

    return game::rac1::kPalProfile;
}

}  // namespace openrac::host
