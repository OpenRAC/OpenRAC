// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-video/src/mpeg2.rs (its
// tests): ISC License, Copyright (c) 2026 ReRAC contributors.
//
// A minimal MSB-first bit writer for building synthetic MPEG-2 streams in
// the media tests.

#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace openrac::test {

// A growing byte buffer written one bit at a time, the most significant bit of each byte first.
class BitWriter {
public:
    // Returns the bytes written so far; a byte not yet full is not among them.
    std::vector<std::uint8_t>& bytes() { return m_bytes; }

    // Writes the low `bits` bits of `value`, the highest first.
    void put(std::uint32_t value, unsigned bits) {
        // One bit a step, from bit `bits - 1` down to bit 0.
        for (unsigned k = bits; k-- > 0;) {
            m_acc = static_cast<std::uint8_t>(m_acc << 1 | ((value >> k) & 1));

            // A full byte goes to the buffer.
            if (++m_count == 8) {
                m_bytes.push_back(m_acc);
                m_acc = 0;
                m_count = 0;
            }
        }
    }

    // A code as the standard prints it ("0000 0101 10").
    void code(std::string_view bits) {
        // Spaces and other separators are skipped.
        for (const char c : bits) {
            // Only the digits are bits.
            if (c == '0' || c == '1') {
                put(c == '1' ? 1 : 0, 1);
            }
        }
    }

    // Pads the last byte with zero bits up to the next byte boundary.
    void align() {
        // Ends when the byte is full and has gone to the buffer.
        while (m_count != 0) {
            put(0, 1);
        }
    }

    // Writes the start code `code` (00 00 01 then `code`) on a byte boundary (documented).
    void start(std::uint8_t code) {
        align();
        m_bytes.insert(m_bytes.end(), {0, 0, 1, code});
    }

private:
    std::vector<std::uint8_t> m_bytes;  // The full bytes written.
    std::uint8_t m_acc = 0;             // The byte being filled, its bits in the low end.
    unsigned m_count = 0;               // The bits in `m_acc`, 0 to 7.
};

}  // namespace openrac::test
