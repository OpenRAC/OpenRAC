// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the map file tests build their bytes with. Everything is made here: no byte is a disc's.

#pragma once

#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

#include "assets/bytes.h"

namespace openrac::test {

// Bytes that grow at the end.
class Bytes {
public:
    // Adds `value` as it is in memory.
    template <typename T>
    Bytes& add(T value) {
        m_bytes.resize(m_bytes.size() + sizeof(T));
        std::memcpy(m_bytes.data() + m_bytes.size() - sizeof(T), &value, sizeof(T));

        return *this;
    }

    // Adds the characters of `text`, then zeros up to `room` bytes.
    Bytes& text(std::string_view text, std::size_t room) {
        const std::size_t end = m_bytes.size() + room;

        m_bytes.insert(m_bytes.end(), text.begin(), text.end());
        m_bytes.resize(end);

        return *this;
    }

    // Adds the bytes of `other`.
    Bytes& all(const std::vector<assets::u8>& other) {
        m_bytes.insert(m_bytes.end(), other.begin(), other.end());

        return *this;
    }

    // Adds zeros until the size is a multiple of `step`.
    Bytes& align(std::size_t step) {
        m_bytes.resize((m_bytes.size() + step - 1) / step * step);

        return *this;
    }

    // Writes `value` over what is at `at`.
    template <typename T>
    void put(std::size_t at, T value) {
        std::memcpy(m_bytes.data() + at, &value, sizeof(T));
    }

    // Returns how many bytes there are.
    [[nodiscard]] std::size_t size() const { return m_bytes.size(); }

    // Returns the bytes.
    [[nodiscard]] const std::vector<assets::u8>& get() const { return m_bytes; }

private:
    std::vector<assets::u8> m_bytes;
};

// One block of a map file: its tag and its bytes.
using Block = std::pair<std::string_view, std::vector<assets::u8>>;

// Returns a map file on base map 40 with `blocks`.
inline std::vector<assets::u8> map_file(const std::vector<Block>& blocks) {
    constexpr std::size_t kHeader = 96;
    constexpr std::size_t kRow = 16;
    constexpr std::size_t kSizeAt = 8;

    Bytes out;
    Bytes data;

    out.text("ORACMAP1", kSizeAt).add(assets::u32{0}).add(assets::u16{40}).add(assets::u16{0});
    out.text("Test Map", 32).text("Tester", 32);
    out.add(static_cast<assets::u32>(blocks.size())).text("", 12);

    for (const auto& [tag, bytes] : blocks) {
        data.align(kRow);
        out.text(tag, 4);
        out.add(static_cast<assets::u32>(kHeader + blocks.size() * kRow + data.size()));
        out.add(static_cast<assets::u32>(bytes.size())).add(assets::u32{0});
        data.all(bytes);
    }

    out.all(data.get());
    out.put(kSizeAt, static_cast<assets::u32>(out.size()));

    return out.get();
}

}  // namespace openrac::test
