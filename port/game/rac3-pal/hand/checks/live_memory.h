// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Shared by seed files: numbers that differ within a trial, and the memory of the side that runs. */
#pragma once

/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
[[maybe_unused]] static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

/* One of the values given. */
[[maybe_unused]] static uint32_t one_of_(std::initializer_list<uint32_t> values) {
    return values.begin()[mixed_(static_cast<uint32_t>(values.size()))];
}

/* The disc's side has memories of its own. A call that changes memory (RETURNS) writes to the memory of
   the side that makes it. The test program's main has them as `disc`, where VU0_BEFORE is. */
static uint8_t *disc_ram_, *disc_hardware_, *disc_scratchpad_;
#define VU0_BEFORE(vf)                                                              \
    (disc_ram_ = disc.memory.ram(0), disc_hardware_ = disc.hardware.data(),         \
     disc_scratchpad_ = disc.memory.scratchpad(0))

static uint8_t* now_(uint32_t at) {
    return side != 0           ? openrac_guest_base + at
           : at >= kScratchpad ? disc_scratchpad_ + (at - kScratchpad)
           : at >= kHardware   ? disc_hardware_ + (at - kHardware)
                               : disc_ram_ + at;
}

[[maybe_unused]] static void now32_(uint32_t at, uint32_t v) {
    memcpy(now_(at), &v, 4);
}

[[maybe_unused]] static void now16_(uint32_t at, uint32_t v) {
    memcpy(now_(at), &v, 2);
}

[[maybe_unused]] static void now8_(uint32_t at, uint32_t v) {
    *now_(at) = static_cast<uint8_t>(v);
}

[[maybe_unused]] static uint32_t read_now_(uint32_t at) {
    uint32_t v;
    memcpy(&v, now_(at), 4);
    return v;
}
