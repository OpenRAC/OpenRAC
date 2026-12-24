// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Shared by seed files whose function gives local variables to functions it calls, to be filled: a call
   writes a vector where its argument points. Without it such a variable holds what each side's frame had
   there before. A seed file defines called_(at, args): it runs when a call is noted, the same on
   both sides, and may use vector_out_. */
#include <initializer_list>
#include "live_memory.h"

static void called_(uint32_t at, const std::vector<uint32_t>& args);

/* Fills the three numbers at `to` from those at `from` and the word `with`, so that a difference in what a
   call was given still shows later. The fourth is 1. */
[[maybe_unused]] static void vector_out_(uint32_t to, uint32_t from, uint32_t with = 0) {
    float in[3], out[4] = {0, 0, 0, 1};
    fenv_t mode;  // the two sides call with other rounding modes
    fegetenv(&mode);
    fesetenv(FE_DFL_ENV);
    memcpy(in, now_(from), sizeof in);
    for (int i = 0; i < 3; i++) {
        out[i] = (in[i] > -1000 && in[i] < 1000 ? in[i] : 1.0f) * 0.75f + static_cast<float>((with >> (8 * i)) & 0xFF) / 1024 - 0.1f;
    }
    memcpy(now_(to), out, sizeof out);
    fesetenv(&mode);
}

/* Notes a call as the test program does, after its work. */
static void note_after_(std::vector<Call>& to, uint32_t at, std::vector<uint32_t> args, const uint8_t* ram) {
    called_(at, args);
    note(to, at, std::move(args), ram);
}
#define NOTE_4_(a, b, c, d) note_after_(a, b, c, d)
#define NOTE_1_(a) note(a)
#define NOTE_PICK_(a, b, c, d, e, ...) e
#define note(...) NOTE_PICK_(__VA_ARGS__, NOTE_4_, 0, 0, NOTE_1_, 0)(__VA_ARGS__)
