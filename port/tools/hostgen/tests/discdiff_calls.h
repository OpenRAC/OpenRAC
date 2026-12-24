// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * discdiff.py's calls out of the tested code, and which count as the same on both sides. discdiff.cpp
 * includes this file in its anonymous namespace, after the memory's places (kRam, kStack, kStackLow) and
 * discdiff_case.inc (DECOMPILED: the C is the decompilation's); test_discdiff.py tests it alone.
 */

#pragma once

/** A call out of the tested code, as one side made it. */
struct Call {
    uint32_t at;
    std::vector<uint32_t> args;
    std::vector<uint32_t> locals;  // the words the pointers to its own frame point at
};

/** Whether an address is in the tested code's own frame, which each side lays out its own way. */
bool is_local(uint32_t a) {
    return a >= kStackLow && a < kStack;
}

uint32_t stack_unset;  // what the stack holds where nothing has written, with the decompilation's C

/** Whether the disc's code at an address returns at once. A program has several such functions, and the
 * decompilation gives the ones with the same code one name. */
bool does_nothing(uint32_t at) {
    uint32_t code[2] = {};
    memcpy(code, openrac_guest_base + (at & (kRam - 4)), at < kRam - 4 ? 8 : 0);
    return code[0] == 0x03E00008 && code[1] == 0;  // jr $ra, nop
}

/** Whether two calls are the same, the disc's and the C's; of a pointer to a local variable, the word there is, but
 * not where the decompilation's C has set none yet: the call writes it, and the disc's code keeps something else there
 * before. */
bool same_call(const Call& a, const Call& b, const std::vector<bool>& undefined = {}) {
    const bool all = std::find(undefined.begin(), undefined.end(), true) == undefined.end();

    if ((a.at != b.at && !(does_nothing(a.at) && does_nothing(b.at)))
        || a.args.size() != b.args.size() || (all && a.locals.size() != b.locals.size())) {
        return false;
    }

    for (size_t i = 0; all && i < a.locals.size(); ++i) {
        if (a.locals[i] != b.locals[i] && !(is_local(a.locals[i]) && is_local(b.locals[i]))
            && !(DECOMPILED && b.locals[i] == stack_unset)) {
            return false;
        }
    }

    for (size_t i = 0; i < a.args.size(); ++i) {
        const bool unset = i < undefined.size() && undefined[i];

        if (a.args[i] != b.args[i] && !unset && !(is_local(a.args[i]) && is_local(b.args[i]))) {
            return false;
        }
    }

    return true;
}

/** Notes a call: its arguments, and what those that point at local variables point at. */
void note(std::vector<Call>& to, uint32_t at, std::vector<uint32_t> args, const uint8_t* ram) {
    std::vector<uint32_t> locals;

    for (const uint32_t a : args) {
        if (is_local(a)) {
            uint32_t word;
            memcpy(&word, ram + (a & ~3u), 4);
            locals.push_back(word);
        }
    }

    to.push_back({at, std::move(args), std::move(locals)});
}
