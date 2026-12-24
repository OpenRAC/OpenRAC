// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * discdiff.py --guided: trials that follow the disc's code further into a function.
 *
 * Random data seldom gets past the first few tests of a long function. Here a trial that ran an
 * instruction none before had is kept, and most later ones are one of those with a few of the words it
 * loaded, the results its calls gave it or its arguments changed. A trial is the state of the random
 * numbers it began with and those changes, so it can be had again. A trial that leaves memory, by a random
 * word taken for a pointer, or never ends is run again with that word changed (`mend`). discdiff.cpp
 * includes this file in its anonymous namespace.
 */

#pragma once

struct Guide {
    /** A word, halfword or byte the disc's code loaded. */
    struct Load {
        uint32_t at, value;
        uint8_t bytes;
        bool real;      // to an FPU register
        bool denormal;  // and one of the numbers the port takes for zero
    };

    struct Change {
        enum {
            kMemory,
            kResult,
            kArgument
        } of;

        uint32_t which, value, bytes;
    };

    struct Trial {
        uint64_t from = 0;  // the random numbers' state
        std::vector<Change> changes;
        std::vector<Load> loads;
        size_t results = 0;
    };

    std::vector<uint8_t> pristine;  // main memory before any trial
    std::array<bool, kRam / Watched::kBlock> dirty{};
    std::vector<Trial> kept;
    Trial now;
    static constexpr int kMends = 80;
    int cleared = 0;      // how often `now` was run again without its denormals
    int mends = 0;        // and with what led it out of memory changed
    bool repeat = false;  // the next trial is this one, its denormals cleared
    bool mending = false;
    size_t sound = 0;                            // the changes `now` began with
    std::vector<std::array<uint32_t, 2>> given;  // the results its calls had
    uint32_t arguments[64] = {};
    uint64_t chooser = 0;  // the random numbers of the choices made here
    bool logging = false;
    size_t reached = 0;
    std::map<uint32_t, uint32_t> results;  // what a call gives in place of result_of's own

    /** Draws from the guide's own random numbers, not the trial's. */
    template <typename F>
    auto choose(F f) {
        std::swap(rng, chooser);
        const auto v = f();
        std::swap(rng, chooser);
        return v;
    }

    void begin(const std::vector<uint8_t>& ram, uint64_t seed) {
        pristine = ram;
        chooser = seed * 0x9E3779B97F4A7C15ull | 1;
    }

    /** A value for a load: what the code compares with, a pointer, or what another load had. */
    uint32_t value_for(const Load& load, const Trial& of) {
        if (load.real) {
            return rnd(3) ? fbits(rndf(-300, 300)) : pick_float();
        }

        if (rnd(4) == 0) {
            uint32_t other;
            memcpy(&other, &pristine[of.loads[rnd(of.loads.size())].at], 4);
            return other;
        }

        return rnd(3) == 0 ? (rnd(2) ? 0 : 1u << rnd(32)) : spice();
    }

    Change change(const Trial& of) {
        const uint32_t kinds = strlen(KINDS);

        if (of.loads.empty() || rnd(6) == 0) {
            if (of.results != 0 && (kinds == 0 || rnd(3) != 0)) {
                return {Change::kResult, rnd(of.results), rnd(2) ? spice() : rnd(2), 4};
            }

            const uint32_t n = rnd(kinds);
            return {Change::kArgument, n, KINDS[n] == 'f' ? pick_float() : spice(), 4};
        }

        // What it loaded last decides where it went last.
        const uint32_t n = of.loads.size();
        const Load& load = of.loads[rnd(2) ? rnd(n) : n - 1 - rnd(std::min(n, 12u))];
        return {Change::kMemory, load.at, value_for(load, of), load.bytes};
    }

    /** Before a trial: memory as it was before any, and what this one is made of. */
    void start() {
        for (size_t b = 0; b < dirty.size(); ++b) {
            if (dirty[b]) {
                memcpy(mem(b * Watched::kBlock), &pristine[b * Watched::kBlock], Watched::kBlock);
            }
        }

        given.clear();
        results.clear();

        if (repeat) {
            repeat = false;
            now.loads.clear();
            rng = now.from;
            return;
        }

        cleared = mends = 0;
        now = choose([this] {
            Trial t;

            if (kept.empty() || rnd(5) == 0) {
                t.from = next64();
                return t;
            }

            const uint32_t n = kept.size();
            const Trial& of = kept[rnd(2) ? rnd(n) : n - 1 - rnd(std::min(n, 6u))];
            t.from = of.from;
            t.changes = of.changes;

            for (uint32_t i = 1 + rnd(rnd(2) ? 2 : 6); i != 0; --i) {
                t.changes.push_back(change(of));
            }

            return t;
        });
        rng = now.from;
        sound = now.changes.size();
    }

    /** The trial's changes, once its memory and arguments are filled. */
    void apply(uint32_t* args) {
        for (const Change& c : now.changes) {
            switch (c.of) {
                case Change::kMemory:
                    memcpy(mem(c.which), &c.value, c.bytes);
                    break;
                case Change::kResult:
                    results[c.which] = c.value;
                    break;
                case Change::kArgument:
                    args[c.which] = c.value;
                    break;
            }
        }

        memcpy(arguments, args, sizeof arguments);
        logging = true;
    }

    /** A call of the disc's side was given V as its result. */
    void gave(size_t n, uint32_t v) {
        if (logging) {
            given.push_back({static_cast<uint32_t>(n), v});
        }
    }

    /**
     * An access outside of memory, from the address BASE: the word that gave BASE is to hold a pointer
     * instead, or the last big number the code loaded, which made an index of it, a small one. False when
     * nothing it had is to blame, or it was changed already.
     */
    bool mend_pointer(uint32_t base) {
        const auto fresh = [this](decltype(Change::of) of, uint32_t which) {
            return std::none_of(
                now.changes.begin() + sound, now.changes.end(), [&](const Change& c) {
                    return c.of == of && c.which == which;
                }
            );
        };

        for (size_t i = now.loads.size(); i-- != 0;) {
            const Load& l = now.loads[i];

            if (l.value == base && l.bytes == 4 && fresh(Change::kMemory, l.at)) {
                now.changes.push_back({Change::kMemory, l.at, choose([] { return arena(); }), 4});
                return true;
            }
        }

        for (const auto& [n, v] : given) {
            if (v == base && fresh(Change::kResult, n)) {
                now.changes.push_back({Change::kResult, n, choose([] { return arena(); }), 4});
                return true;
            }
        }

        for (uint32_t i = 0; i < strlen(KINDS); ++i) {
            if (arguments[i] == base && KINDS[i] != 'f' && fresh(Change::kArgument, i)) {
                now.changes.push_back({Change::kArgument, i, choose([] { return arena(); }), 4});
                return true;
            }
        }

        return mend_number();
    }

    /** The last big number loaded is to be a small one. */
    bool mend_number() {
        for (size_t i = now.loads.size(); i-- != 0;) {
            const Load& l = now.loads[i];
            const bool pointer = l.value >= kArena && l.value < kRam;
            const bool changed =
                std::any_of(now.changes.begin() + sound, now.changes.end(), [&](const Change& c) {
                    return c.of == Change::kMemory && c.which == l.at;
                });

            if (!l.real && !pointer && !changed && l.value > 32) {
                now.changes.push_back(
                    {Change::kMemory, l.at, choose([] { return rnd(5); }), l.bytes}
                );
                return true;
            }
        }

        return false;
    }

    /** At an instruction of the disc's side. */
    void step(const ps2::Ee& ee, ps2::GuestMemory& disc, uint32_t op) {
        const unsigned code = op >> 26;
        const uint32_t base = static_cast<uint32_t>(ee.gpr[(op >> 21) & 31].lo);
        const uint32_t at = base + static_cast<uint32_t>(static_cast<int16_t>(op & 0xFFFF));
        const bool access = code == 0x1E || code == 0x1F || code >= 0x20;
        const bool mapped =
            at < kRam || at - kScratchpad < kScratchpadBytes || at - kHardware < kHardwareBytes;

        if (!logging || !access || code == 0x2F || code == 0x33) {
            return;
        }

        if (!mapped) {
            if (mends < kMends && mend_pointer(base)) {
                mending = true;
                siglongjmp(escape, 1);
            }

            return;
        }

        const uint32_t bytes = code == 0x20 || code == 0x24                   ? 1
                               : code == 0x21 || code == 0x25                 ? 2
                               : code == 0x23 || code == 0x27 || code == 0x31 ? 4
                               : code == 0x37                                 ? 8
                                                                              : 0;

        if (bytes == 0 || at >= kStackLow || at % bytes != 0 || now.loads.size() >= 4000) {
            return;
        }

        const auto same = [&](const Load& l) {
            return l.at == at;
        };

        if (std::none_of(now.loads.begin(), now.loads.end(), same)) {
            uint32_t word = 0;
            memcpy(&word, disc.ram(at), std::min(bytes, 4u));

            for (const auto& r : RUN) {
                if (bytes == 4 && word - r[0] < r[1]) {
                    return;  // where a switch goes, which is the code's own
                }
            }

            const bool real = code == 0x31;
            now.loads.push_back(
                {at,
                 word,
                 static_cast<uint8_t>(std::min(bytes, 4u)),
                 real,
                 real && (word & 0x7F800000u) == 0 && (word & 0x7FFFFFu) != 0}
            );
        }
    }

    /** After the disc's run, RETURNED or not: whether to run the trial again, mended. */
    bool mend(bool returned) {
        logging = false;

        if (!returned && !mending && mends < kMends) {
            mending = mend_number();  // it loops for ever: some count is too big
        }

        const bool again = mending;
        mending = false;
        mends += again;
        return again;
    }

    /** The change `mend` chose, in the trial's arguments or in each of the MEMORIES. */
    void change_last(uint32_t* args, std::initializer_list<uint8_t*> memories) {
        const Change& c = now.changes.back();

        if (c.of == Change::kMemory) {
            for (uint8_t* memory : memories) {
                memcpy(memory + c.which, &c.value, c.bytes);
            }
        } else if (c.of == Change::kResult) {
            results[c.which] = c.value;
        } else {
            args[c.which] = arguments[c.which] = c.value;
        }

        now.loads.clear();
        given.clear();
        logging = true;
    }

    /**
     * When the two sides differ: whether to run the trial again with a zero for each denormal it
     * loaded. The port's floats take those for zero, so a copy through a comparison loses one, whatever
     * the C is. The trial without them says.
     */
    bool without_denormals() {
        for (const Load& load : now.loads) {
            if (load.denormal && cleared < 4) {
                now.changes.push_back({Change::kMemory, load.at, 0, 4});
                repeat = true;
            }
        }

        cleared += repeat;
        return repeat;
    }

    /** After the disc's run: a trial that went where none had is kept. */
    void learn(size_t reaches, size_t called) {
        if (reaches > reached) {
            reached = reaches;
            now.results = called;
            kept.push_back(now);
        }
    }
};

Guide guide;
