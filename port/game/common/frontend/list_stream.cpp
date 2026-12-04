// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "game/common/frontend/list_stream.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#include "common/env.h"
#include "common/log.h"

namespace openrac::frontend::list_stream {
namespace {

struct Stream {
    std::FILE* file = nullptr;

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

}  // namespace

bool armed() {
    return stream() != nullptr;
}

void write(std::uint64_t tick, int level, std::span<const std::uint8_t> vif) {
    Stream* s = stream();
    if (s == nullptr) {
        return;
    }
    std::array<std::uint8_t, 16> head{};
    std::memcpy(head.data(), "ORLT", 4);
    put_u32(head, 4, static_cast<std::uint32_t>(tick));
    put_u32(head, 8, static_cast<std::uint32_t>(level));
    put_u32(head, 12, static_cast<std::uint32_t>(vif.size()));
    std::fwrite(head.data(), 1, head.size(), s->file);
    std::fwrite(vif.data(), 1, vif.size(), s->file);
}

}  // namespace openrac::frontend::list_stream
