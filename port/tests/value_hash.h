// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A hash of the values a test computes, to pin many of them with one short text. Floats are hashed
// with four significant digits, so the C library's maths cannot move them.

#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>

namespace openrac::test {

// An FNV-1a hash of the records added to it, in order.
class ValueHash {
public:
    // Returns the hash so far as 16 hex digits.
    [[nodiscard]] std::string hash() const { return std::format("{:016x}", m_hash); }

    // Adds a record: its `name`, then its `values`.
    template <typename... Values>
    void record(std::string_view name, const Values&... values) {
        mix(name);
        (add(values), ...);
    }

private:
    static constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
    static constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;
    static constexpr unsigned kSeparator = 0xFF;  // Not a byte of any text the hash adds.

    // Adds `text` and a separator.
    void mix(std::string_view text) {
        // One byte at a time.
        for (const char c : text) {
            m_hash = (m_hash ^ static_cast<unsigned char>(c)) * kFnvPrime;
        }

        m_hash = (m_hash ^ kSeparator) * kFnvPrime;
    }

    // Adds one value: a float with four significant digits, anything else by its text.
    template <typename T>
    void add(const T& value) {
        // By kind.
        if constexpr (std::is_same_v<T, const char*>) {
            mix(value != nullptr ? std::string_view(value) : std::string_view("(null)"));
        } else if constexpr (std::is_floating_point_v<T>) {
            mix(std::format("{:.4g}", value));
        } else {
            mix(std::format("{}", value));
        }
    }

    std::uint64_t m_hash = kFnvOffset;  // The hash of the records so far.
};

}  // namespace openrac::test
