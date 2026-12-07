// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The last lines of the log, kept in memory for a crash report (common/crash.h): a fixed number of
// lines of a fixed width, in storage that is part of the object, so reading it back allocates
// nothing and can be done from a signal handler. A longer line is cut at the width.

#pragma once

#include <algorithm>
#include <cstddef>
#include <string_view>

namespace openrac::log {

// A ring of the last `Lines` lines, each held in `Width` bytes with its NUL.
//
// Copyable; all storage is inside the object. Not thread-safe: the owner guards it.
template <std::size_t Lines, std::size_t Width>
class LineRing {
    // A line needs room for at least one byte and its NUL.
    static_assert(Lines > 0 && Width > 1);

public:
    // Keeps `line` (its first Width - 1 bytes), forgetting the oldest once full.
    void push(std::string_view line) {
        // One byte of the width is kept for the NUL, so a longer line is cut there.
        const std::size_t n = line.size() < Width - 1 ? line.size() : Width - 1;

        std::copy_n(line.data(), n, m_text[m_next]);
        m_text[m_next][n] = '\0';
        m_length[m_next] = n;
        m_next = (m_next + 1) % Lines;

        // The count stops at the capacity; after that each push overwrites the oldest line.
        if (m_count < Lines) {
            ++m_count;
        }
    }

    // Returns the number of lines kept, at most capacity().
    [[nodiscard]] std::size_t size() const { return m_count; }

    // Returns the most lines the ring keeps.
    static constexpr std::size_t capacity() { return Lines; }

    // Calls f(text, length) for each line kept, the oldest first. `text` is NUL-terminated and
    // points into the ring. Allocates nothing.
    template <typename F>
    void each(F&& f) const {
        // The oldest line sits m_count slots behind the next write, wrapping round the ring.
        const std::size_t first = (m_next + Lines - m_count) % Lines;

        // Walk forward from the oldest line to the newest.
        for (std::size_t i = 0; i < m_count; ++i) {
            const std::size_t at = (first + i) % Lines;

            f(static_cast<const char*>(m_text[at]), m_length[at]);
        }
    }

    // Forgets every line kept. The text stays in the storage until it is overwritten.
    void clear() {
        m_next = 0;
        m_count = 0;
    }

private:
    char m_text[Lines][Width]{};    // Each line's text, NUL-terminated.
    std::size_t m_length[Lines]{};  // Each line's length without its NUL.
    std::size_t m_next = 0;         // The slot the next push writes.
    std::size_t m_count = 0;        // The number of lines kept, at most Lines.
};

}  // namespace openrac::log
