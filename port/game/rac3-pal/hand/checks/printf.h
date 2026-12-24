// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Formats of every kind with arguments to them, for func_0011C180 and func_0011CEF0. The functions
// they call are not run: what the multibyte reader and the float printer leave in the caller's
// variables is written here, and what a flush is given goes to a log in main memory, where it is
// compared. The variables' places are taken from the trial before, whose frame was the same.

struct PrintfScript {
    std::vector<std::pair<uint32_t, uint32_t>> reads;  // the reader's result and character, call by call
    uint32_t string, log, exponent, digits, negative;
};

inline PrintfScript script;
inline uint32_t place_wc[2], place_uio[2], place_sign[2], place_exponent[2], place_digits[2];

inline uint8_t* at_side(uint32_t a) {
    return watched[side].ram + a;
}

inline uint32_t side32(uint32_t a) {
    uint32_t v;
    memcpy(&v, at_side(a), 4);
    return v;
}

inline void learn_places() {
    for (int s = 0; s < 2; ++s) {
        for (const Call& c : calls[s]) {
            if (c.at == 0x0011C008 || c.at == 0x0011CD78) {
                place_uio[s] = c.args.at(1);
            } else if (c.at == 0x00119F08) {
                place_wc[s] = c.args.at(1);
            } else if (c.at == 0x0011E560) {
                place_sign[s] = c.args.at(4);
                place_exponent[s] = c.args.at(5);
                place_digits[s] = c.args.at(7);
            }
        }
    }
}

inline bool all_known() {
    return place_wc[0] != 0 && place_wc[1] != 0;
}

/** The nth call's result, after writing what the callee leaves in memory. */
inline uint32_t printf_result(uint32_t at, size_t n) {
    if (at == 0x00119F08) {
        size_t read = 0;

        for (size_t i = 0; i < n; ++i) {
            read += calls[side][i].at == at;
        }

        if (read >= script.reads.size()) {
            return 0;
        }

        if (all_known()) {
            memcpy(at_side(place_wc[side]), &script.reads[read].second, 4);
        }

        return script.reads[read].first;
    }

    if (at == 0x0011C008 || at == 0x0011CD78) {
        if (place_uio[0] != 0 && place_uio[1] != 0) {
            uint32_t hash = side32(place_uio[side] + 8) * 31 + side32(place_uio[side] + 4);
            const uint32_t pieces = side32(place_uio[side]);

            for (uint32_t i = 0; i < side32(place_uio[side] + 4) && i < 8; ++i) {
                const uint32_t from = side32(pieces + 8 * i), bytes = side32(pieces + 8 * i + 4);
                hash = (hash ^ bytes) * 0x01000193;

                for (uint32_t k = 0; is_local(from) && k < bytes && k < 400; ++k) {
                    hash = (hash ^ *at_side(from + k)) * 0x01000193;
                }

                hash = (hash ^ (is_local(from) ? 0 : from)) * 0x01000193;
            }

            memcpy(at_side(script.log + 4 * (n % 256)), &hash, 4);

            // Written: the C sets nothing but the count itself (func_0011C008).
            const uint32_t none = 0;
            memcpy(at_side(place_uio[side] + 4), &none, 4);
            memcpy(at_side(place_uio[side] + 8), &none, 4);
        }

        return rnd(60) == 0;
    }

    switch (at) {
        case 0x0011E560:
            if (place_sign[0] != 0 && place_sign[1] != 0) {
                *at_side(place_sign[side]) = static_cast<uint8_t>(script.negative);
                memcpy(at_side(place_exponent[side]), &script.exponent, 4);
                memcpy(at_side(place_digits[side]), &script.digits, 4);
            }

            return script.string;
        case 0x0011E720:
            return 4 + rnd(2);
        case 0x0011B868:
            return rnd(50);
        case 0x00119F3C:
            return rnd(2) ? 0 : script.string + rnd(30);
        case 0x0011E8C0:
            return rnd(12) == 0;
        case 0x0011B018:
        case 0x0011B060:
            return rnd(8) == 0;
        case 0x00127FB0:
            return rnd(3) ? rnd(10) : rnd(5000);
        case 0x00128580:
            return rnd(10);
        case 0x00119310:
            return script.string;
        default:
            return rnd(3) ? 0 : arena();
    }
}

inline void printf_format(const uint32_t* a) {
    learn_places();

    // One word all over the dead stack: a variable whose place is not known yet is the same.
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, 1);
    }

    script = {};
    script.string = arena();
    script.log = 0x01880000;
    script.exponent = rnd(2) ? rnd(12) - 6 : rnd(400) - 200;
    script.digits = rnd(4) ? 1 + rnd(10) : rnd(200);
    script.negative = rnd(3) == 0 ? '-' : 0;
    W32(a[1] + 0x0C, (rnd(6) ? 8 : rnd(32)) | (rnd(6) ? 0 : 0x42) | (rnd(6) ? 0 : 2));
    W16(a[1] + 0x0E, rnd(2) ? rnd(5) : 0xFFFF);
    W32(a[1] + 0x10, rnd(8) ? arena() : 0);

    uint32_t to = a[2], next = a[3];
    const auto text = [&](uint32_t c) {
        W8(to++, c);
    };
    const auto argument = [&](uint64_t v) {
        W32(next, static_cast<uint32_t>(v));
        W32(next + 4, static_cast<uint32_t>(v >> 32));
        next += 8;
    };
    const auto number = [&] {
        const uint32_t digits = rnd(3);
        text('1' + rnd(9));

        for (uint32_t i = 0; i < digits && rnd(3); ++i) {
            text('0' + rnd(10));
        }
    };

    // Pieces pile up only over "%n", which writes none of them out.
    const uint32_t piled = rnd(4) ? 0 : rnd(12);

    for (uint32_t specs = piled + 1 + rnd(24), done = 0; done < specs; ++done) {
        const bool counts = done < piled;

        for (uint32_t i = counts ? 1 : rnd(3); i > 0; --i) {
            const uint32_t bytes = 1 + rnd(3);
            script.reads.emplace_back(bytes, 'a');

            for (uint32_t k = 0; k < bytes; ++k) {
                text('a' + rnd(26));
            }
        }

        script.reads.emplace_back(1, '%');
        text('%');

        if (counts) {
            text('n');
            argument(arena());
            continue;
        }

        for (uint32_t i = rnd(4); i > 0; --i) {
            text(" #-+0"[rnd(5)]);
        }

        if (rnd(4) == 0) {
            text('*');
            argument(static_cast<uint64_t>(static_cast<int64_t>(rnd(80)) - 30));
        } else if (rnd(2)) {
            number();
        }

        if (rnd(3) == 0) {
            text('.');

            if (rnd(3) == 0) {
                text('*');
                argument(static_cast<uint64_t>(static_cast<int64_t>(rnd(50)) - 10));
            } else if (rnd(3)) {
                number();
            } else if (rnd(4) == 0) {
                for (const char c : {'4', '2', '9', '4', '9', '6', '7', '2', '9', '0'}) {
                    text(c);  // -6 to the console
                }
            }
        }

        for (uint32_t i = rnd(3); i > 0; --i) {
            text((ENTRY == 0x0011CEF0 ? "hlqL" : "hlql")[rnd(4)]);
        }

        static const char kinds[] = "cDdinOopsUuXxZeEfgG";
        const char kind = rnd(40) ? kinds[ENTRY == 0x0011CEF0 && rnd(2) ? 14 + rnd(5) : rnd(19)] : '\0';
        text(static_cast<uint32_t>(kind));

        if (kind == 'n') {
            argument(arena());
        } else if (kind == 's') {
            argument(rnd(5) ? arena() : 0);
        } else if (kind == 'Z' || kind == '\0' || (ENTRY != 0x0011CEF0 && kind != '\0' && strchr("eEfgG", kind))) {
            continue;
        } else if (strchr("eEfgG", kind)) {
            const double v = rnd(4) ? static_cast<double>(rndf(-1000, 1000)) : rnd(2) ? 0.0 : -0.0;
            uint64_t bits;
            memcpy(&bits, &v, 8);
            argument(bits);
        } else {
            argument(rnd(5) == 0 ? 0 : rnd(3) == 0 ? next64() : static_cast<uint64_t>(static_cast<int64_t>(rnd(2000)) - 1000));
        }
    }

    script.reads.emplace_back(rnd(4) ? 0 : ~0u, 0);
    text(0);
}

#define SEED(a) printf_format(a)
#define RETURNS(at, n, kind) printf_result(at, n)
