// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * discdiff.py's test of the rooms past 8 players (hostgen.json's "asm" "wide"): the disc's
 * instructions run with the edits the table of sites gives them, by address, against the C with the
 * edits hostgen gives that. Both call the port's own functions (host/mp_wide.c), each side from the same
 * state, with rooms of 8 to 16 players.
 *
 * discdiff_case.inc has the sites in the function (EDITS) and where the tables they name are
 * (TABLES). discdiff.cpp includes this file in its anonymous namespace.
 */

#pragma once

extern "C" {
uint32_t rac3_mp_wide_address(uint32_t address, int table);
uint32_t rac3_mp_wide_rowoff(uint32_t slot4, uint32_t row32);
uint32_t rac3_mp_wide_rowptr(uint32_t ptr);
uint32_t rac3_mp_wide_scratch(uint32_t ptr, uint32_t slot);
int rac3_mp_wide_bound(int game);
int rac3_mp_wide_span(int game);
void rac3_mp_wide_set_slots(int slots);
void rac3_mp_wide_object(uint32_t data);
uint32_t rac3_mp_wide_object_size(void);
// What the port's functions remember: the file's own variables (discdiff.py puts them in sections).
extern uint8_t __start_wide_data[], __stop_wide_data[], __start_wide_bss[], __stop_wide_bss[];
}

constexpr uint32_t kWide = 0x01900000u, kWideEnd = 0x01E80000u;  // the port's tables
constexpr uint32_t kSettings = 0x01E80000u;  // the settings' slots past the game's
constexpr uint32_t kSettingsBytes = 0x1000u;
constexpr int kRoom = 16;  // the most players a room has

uint32_t wide_next = kWide;

/** The port's state, as it is before each side runs, and what a trial puts in the tables. */
struct Rooms {
    std::vector<uint8_t> data, bss;
    std::vector<std::array<uint32_t, 2>> made;  // each table's slots past the game's: where, bytes
    uint32_t next = kWide;
    int slots = 8;

    void restore() const {
        std::copy(data.begin(), data.end(), __start_wide_data);
        std::copy(bss.begin(), bss.end(), __start_wide_bss);
        wide_next = next;
    }

    /** Makes the port's tables of what the sites name, and keeps the state that has them. */
    void begin() {
        rac3_mp_wide_set_slots(kRoom);
        rac3_mp_wide_object(kSettings);

        for (const Table& t : TABLES) {
            const uint32_t last = t.at + t.stride * (t.count - 1);

            if (t.of_settings) {
                continue;
            }

            // The first entry past the game's is the first of the port's table.
            const uint32_t at = rac3_mp_wide_address(last + t.stride, t.id);

            if (at >= kWide && at < kWideEnd) {
                made.push_back({at, t.stride * (kRoom - 8)});
            }
        }

        data.assign(__start_wide_data, __stop_wide_data);
        bss.assign(__start_wide_bss, __stop_wide_bss);
        next = wide_next;
    }

    /** One table's entries: pointers, slots or what the code compares with. */
    static void entries(uint32_t at, uint32_t bytes, uint32_t stride, uint32_t what) {
        for (uint32_t i = 0; stride == 1 && i < bytes; ++i) {
            W8(at + i, rnd(kRoom + 3) - 1);
        }

        for (uint32_t i = 0; stride == 2 && i < bytes; i += 2) {
            W16(at + i, rnd(kRoom + 3) - 1);
        }

        for (uint32_t i = 0; stride > 2 && i < bytes; i += 4) {
            W32((at & ~3u) + i,
                what == 0   ? (rnd(4) ? arena() : 0)
                : what == 1 ? rnd(kRoom + 3) - 1
                            : spice());
        }
    }

    /** A trial's room and tables; the slots past 8 hold what the game's own do. */
    void fill() {
        restore();
        slots = rnd(4) == 0 ? 8 : rnd(3) ? kRoom : 9 + rnd(kRoom - 9);
        const uint32_t settings = arena();

        if (rnd(8) != 0) {
            W32(SETTINGS, settings);
        }

        entries(kSettings, kSettingsBytes, rnd(2) ? 2 : 4, rnd(3));

        for (const Table& t : TABLES) {
            const uint32_t what = rnd(3);
            const uint32_t at = t.of_settings ? settings + t.at : t.at;

            if (rnd(4) != 0) {
                entries(at, std::min(t.stride * t.count, 0x2000u), t.stride, what);
            }

            for (const auto& m : made) {
                if (!t.of_settings
                    && m[0] == rac3_mp_wide_address(t.at + t.stride * t.count, t.id)) {
                    entries(m[0], m[1], t.stride, what);
                }
            }
        }
    }

    /** Both sides start here. */
    void start() const {
        restore();
        rac3_mp_wide_set_slots(slots);
    }
};

Rooms rooms;

/** The disc's side of the edits: what each site does around its instruction (asmc.py's _wide_value). */
struct Edits {
    struct After {
        uint32_t pc;
        bool last;  // a call's arguments, once its delay slot is done
        std::function<void()> act;
    };

    ps2::Ee& ee;
    ps2::GuestMemory& memory;
    std::vector<uint8_t>& marks;
    std::multimap<uint32_t, size_t> at;
    std::vector<After> after;
    std::vector<uint32_t> ran = std::vector<uint32_t>(EDITS.size()), moved = ran;

    Edits(ps2::Ee& e, ps2::GuestMemory& m, std::vector<uint8_t>& marked)
        : ee(e),
          memory(m),
          marks(marked) {
        for (size_t i = 0; i < EDITS.size(); ++i) {
            at.emplace(EDITS[i].at, i);
            marks[EDITS[i].at / 4] = 1;
        }
    }

    /** One of the port's functions, on the disc's memory. */
    template <typename F>
    uint32_t port(F f) {
        uint8_t* const own = openrac_guest_base;
        openrac_guest_base = memory.ram(0);
        const auto v = static_cast<uint32_t>(f());
        openrac_guest_base = own;
        return v;
    }

    uint32_t word(unsigned r) const { return static_cast<uint32_t>(ee.gpr[r].lo); }

    void set(unsigned r, uint32_t v) {
        if (r != 0) {
            ee.gpr[r].lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v)));
        }
    }

    void then(uint32_t pc, std::function<void()> act, bool last = false) {
        after.push_back({pc, last, std::move(act)});
        marks[(pc & (kRam - 1)) / 4] = 1;
    }

    /** A register's new value, counted when it is another than the game's. */
    void change(size_t i, unsigned r, uint32_t v) {
        moved[i] += word(r) != v;
        set(r, v);
    }

    void access(size_t i, uint32_t op, int32_t low) {
        const unsigned rs = (op >> 21) & 31, rt = (op >> 16) & 31, code = op >> 26;
        const uint32_t from = word(rs) + static_cast<uint32_t>(low);
        const uint32_t to = port([&] { return rac3_mp_wide_address(from, EDITS[i].table); });
        const bool load = (code >= 0x20 && code < 0x28) || code == 0x37 || code == 0x1E;
        const bool store = (code >= 0x28 && code < 0x2C) || code == 0x3F || code == 0x1F;

        if (store && rt == rs) {
            printf("%s: a store of its own address at %08x is not modelled\n", NAME, EDITS[i].at);
            exit(1);
        }

        const ps2::Ee::Reg before = ee.gpr[rs];
        moved[i] += from != to;
        set(rs, to - static_cast<uint32_t>(low));

        if (!load || rt != rs) {
            then(ee.next_pc, [this, rs, before] { ee.gpr[rs] = before; });
        }
    }

    /** What a site does before its instruction, which is next to run. */
    void before(size_t i) {
        const Edit& e = EDITS[i];
        uint32_t op;
        memcpy(&op, memory.ram(e.at), 4);
        const int32_t low = static_cast<int16_t>(op & 0xFFFF);
        const unsigned rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31;
        const unsigned code = op >> 26, a = static_cast<unsigned>(e.a);
        const uint32_t next = ee.next_pc;
        const auto map = [this, i, a] {
            change(i, a, port([&] { return rac3_mp_wide_address(word(a), EDITS[i].table); }));
        };
        ran[i]++;

        switch (e.kind) {
            case 'e':
                access(i, op, low);
                break;
            case 'v':
                then(next, map);
                break;
            case 'a':
                then(
                    code == 0 ? word(rs) : ((e.at + 4) & 0xF0000000u) | (op & 0x03FFFFFFu) << 2,
                    map,
                    true
                );
                break;
            case 's': {
                const uint32_t slot = word(a);
                then(next, [this, i, rd, slot] {
                    change(i, rd, port([&] { return rac3_mp_wide_scratch(word(rd), slot); }));
                });
                break;
            }
            case 'o': {
                const uint32_t slot4 = word(a), row32 = word(static_cast<unsigned>(e.b));
                then(next, [this, i, rd, slot4, row32] {
                    change(i, rd, port([&] { return rac3_mp_wide_rowoff(slot4, row32); }));
                });
                break;
            }
            case 'p':
                then(next, [this, i, a] {
                    change(i, a, port([&] { return rac3_mp_wide_rowptr(word(a)); }));
                });
                break;
            case 'n': {
                const uint32_t from = word(rs);
                then(next, [this, i, rt, from, low] {
                    change(i, rt, from + static_cast<uint32_t>(rac3_mp_wide_span(low)));
                });
                break;
            }
            default: {  // a bound: addiu from $zero, slti or sltiu
                const uint64_t x = ee.gpr[rs].lo;
                then(next, [this, i, rt, x, low, code] {
                    const int64_t bound = rac3_mp_wide_bound(low);
                    moved[i] += bound != low;
                    set(rt,
                        code == 0x0A   ? static_cast<int64_t>(x) < bound
                        : code == 0x0B ? x < static_cast<uint64_t>(bound)
                                       : static_cast<uint32_t>(bound));
                });
            }
        }
    }

    /** At an instruction: what the one before left to do, then what this one's sites do. */
    void step(uint32_t pc) {
        std::vector<After> now;

        for (const bool last : {false, true}) {
            for (const After& x : after) {
                if (x.pc == pc && x.last == last) {
                    now.push_back(x);
                }
            }
        }

        after.erase(
            std::remove_if(after.begin(), after.end(), [pc](const After& x) { return x.pc == pc; }),
            after.end()
        );

        for (const After& x : now) {
            x.act();
        }

        for (auto [i, end] = at.equal_range(pc); i != end; ++i) {
            before(i->second);
        }
    }

    /** The sites that never gave another value than the game's: nothing here has checked those. */
    void report() const {
        size_t idle = 0;
        std::string text;

        for (size_t i = 0; i < EDITS.size(); ++i) {
            if (moved[i] == 0) {
                char one[80];
                snprintf(
                    one,
                    sizeof one,
                    " +%X %s%s",
                    EDITS[i].at - ENTRY,
                    EDITS[i].name,
                    ran[i] ? "" : " (never run)"
                );
                text += one;
                idle++;
            }
        }

        printf("  %zu of %zu sites past the game's\n", EDITS.size() - idle, EDITS.size());

        if (idle != 0) {
            printf("  never past the game's:%s\n", text.c_str());
        }
    }
};

}  // namespace

extern "C" {

/** What host/mp_wide.c asks of the port. */
uint32_t openrac_guest_static(uint32_t size) {
    const uint32_t at = wide_next;
    wide_next = (at + size + 15) & ~15u;

    if (wide_next > kWideEnd) {
        siglongjmp(escape, SIGABRT);
    }

    return at;
}

int openrac_game_loaded_overlay(void) {
    return LEVEL > 0 ? LEVEL : 39;
}

void rac3_mp_log(const char*, ...) {}

const char* openrac_env_string(const char*) {
    return nullptr;
}
}

namespace {
