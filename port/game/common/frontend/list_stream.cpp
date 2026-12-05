// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "game/common/frontend/list_stream.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/env.h"
#include "common/log.h"

namespace openrac::frontend::list_stream {
namespace {

struct Stream {
    std::FILE* file = nullptr;
    std::uint32_t tick = 0;
    std::int32_t level = -2;

    ~Stream() {
        if (file != nullptr) {
            std::fclose(file);
        }
    }
};

Stream* stream() {
    static Stream* s = [] {
        const std::optional<std::string_view> path = env::value(env::Var::ListStream);
        if (!path || path->empty()) {
            return static_cast<Stream*>(nullptr);
        }
        static Stream owned;
        owned.file = std::fopen(std::string(*path).c_str(), "wb");
        if (owned.file == nullptr) {
            log::warn("OPENRAC_LIST_STREAM: cannot write {}", *path);
            return static_cast<Stream*>(nullptr);
        }
        std::fwrite("ORLSTRM1", 1, 8, owned.file);
        return &owned;
    }();
    return s;
}

void put_u32(std::array<std::uint8_t, 16>& out, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
}

void put(Stream* s, const char* kind, std::span<const std::uint8_t> vif) {
    std::array<std::uint8_t, 16> head{};
    std::memcpy(head.data(), kind, 4);
    put_u32(head, 4, s->tick);
    put_u32(head, 8, static_cast<std::uint32_t>(s->level));
    put_u32(head, 12, static_cast<std::uint32_t>(vif.size()));
    std::fwrite(head.data(), 1, head.size(), s->file);
    std::fwrite(vif.data(), 1, vif.size(), s->file);
}

void put_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

void put_word(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

}  // namespace

bool armed() {
    return stream() != nullptr;
}

void write_image(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint8_t psm,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> pixels
) {
    Stream* s = stream();
    if (s == nullptr || width == 0 || height == 0) {
        return;
    }
    // One transfer, as the library makes it: the registers, then the pixels in IMAGE tags of at
    // most 0x7FFF quadwords (TRXPOS is left as the game's own transfer leaves it).
    const std::size_t qwords = (pixels.size() + 15) / 16;
    std::vector<std::uint8_t> vif;
    // DIRECT, then a GIF tag (NLOOP 4, PACKED, A+D) and BITBLTBUF, TRXPOS, TRXREG, TRXDIR.
    put_word(vif, 0);
    put_word(vif, 0);
    put_word(vif, 0);
    put_word(vif, 0x50000005u);
    put_u64(vif, 4 | (1ull << 60));
    put_u64(vif, 0xE);
    put_u64(
        vif,
        (std::uint64_t{base} << 32) | (std::uint64_t{width_units} << 48)
            | (std::uint64_t{psm} << 56)
    );
    put_u64(vif, 0x50);
    put_u64(vif, (std::uint64_t{x} << 32) | (std::uint64_t{y} << 48));
    put_u64(vif, 0x51);
    put_u64(vif, std::uint64_t{width} | (std::uint64_t{height} << 32));
    put_u64(vif, 0x52);
    put_u64(vif, 0);
    put_u64(vif, 0x53);
    for (std::size_t at = 0; at < qwords;) {
        const std::size_t n = std::min<std::size_t>(0x7FFF, qwords - at);
        // DIRECT of the IMAGE tag (EOP on the last) and its quadwords.
        put_word(vif, 0);
        put_word(vif, 0);
        put_word(vif, 0);
        put_word(vif, 0x50000000u | static_cast<std::uint32_t>(1 + n));
        put_u64(vif, n | (std::uint64_t{at + n == qwords} << 15) | (2ull << 58));
        put_u64(vif, 0);
        const std::size_t from = vif.size();
        const std::size_t first = at * 16, last = std::min(pixels.size(), (at + n) * 16);
        vif.insert(
            vif.end(),
            pixels.begin() + static_cast<std::ptrdiff_t>(first),
            pixels.begin() + static_cast<std::ptrdiff_t>(last)
        );
        vif.resize(from + n * 16, 0);
        at += n;
    }
    put(s, "ORLI", vif);
}

void write_call(
    std::span<const std::uint32_t> head,
    std::span<const std::uint32_t> ranges,
    std::span<const std::uint8_t> memory
) {
    Stream* s = stream();
    if (s == nullptr) {
        return;
    }
    std::vector<std::uint8_t> out;
    for (const std::uint32_t v : head) {
        put_word(out, v);
    }
    put_word(out, static_cast<std::uint32_t>(ranges.size() / 2));
    std::size_t at = 0;
    for (std::size_t i = 0; i + 1 < ranges.size(); i += 2) {
        const std::uint32_t size = ranges[i + 1];
        put_word(out, ranges[i]);
        put_word(out, size);
        out.insert(
            out.end(),
            memory.begin() + static_cast<std::ptrdiff_t>(at),
            memory.begin() + static_cast<std::ptrdiff_t>(at + size)
        );
        out.resize((out.size() + 3) & ~std::size_t{3}, 0);
        at += size;
    }
    put(s, "ORLQ", out);
}

void write(std::uint64_t tick, int level, std::span<const std::uint8_t> vif) {
    Stream* s = stream();
    if (s == nullptr) {
        return;
    }
    s->tick = static_cast<std::uint32_t>(tick);
    s->level = level;
    put(s, "ORLT", vif);
}

}  // namespace openrac::frontend::list_stream
