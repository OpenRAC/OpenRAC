// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// Shared, connection-scoped media and state transport. Only its owner advances the counters.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <span>

#include "openrac/transport.h"

namespace openrac::voice {

using Bytes = std::span<const std::uint8_t>;
using Buffer = std::span<std::uint8_t>;
using Packet = std::array<std::uint8_t, 1201>;  // One extra byte catches truncated datagrams.

enum class Kind : std::uint8_t {
    Bind,
    Voice,
    State,
    Status
};
constexpr std::size_t kHeader = 22;
constexpr std::size_t kOverhead = kHeader + 16;

std::uint32_t read32(Bytes bytes);
void write32(Buffer bytes, std::uint32_t value);

struct Message {
    Kind kind{};
    Bytes body{};
    std::uint64_t sequence = 0;
};

class Datagram {
public:
    Datagram() = default;
    ~Datagram();
    Datagram(const Datagram&) = delete;
    Datagram& operator=(const Datagram&) = delete;

    // One TLS setup record. Starting a new worker must never reset a live key's counters.
    bool setup(Bytes offer, std::uint32_t session);
    void clear();

    std::uint16_t port() const { return port_; }

    Bytes seal(Kind kind, Bytes body, Packet& wire);
    bool open(Bytes wire, Packet& plain, Message& result);

    std::uint64_t binds() const { return sent_[0]; }

private:
    struct Window {
        std::uint64_t high = 0;
        std::uint64_t seen = 0;
        bool accept(std::uint64_t sequence);
    };

    std::uint16_t port_ = 0;
    std::uint32_t session_ = 0;
    std::uint32_t generation_ = 0;
    std::array<std::uint8_t, 32> tx_{}, rx_{};
    std::array<std::uint64_t, 4> sent_{};
    std::array<Window, 4> windows_{};
};

// A connected, nonblocking UDP socket filters incoming addresses at the OS boundary.
class Socket {
public:
    Socket() = default;
    ~Socket();
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    bool connect_peer(const openrac_peer& peer, std::uint16_t port);
    bool send(Bytes bytes);
    Bytes receive(Packet& packet);
    // Waits until a packet is there or the time is over. Returns false when it cannot wait.
    bool wait(std::chrono::milliseconds time) const;
    void close();

private:
    std::uintptr_t handle_ = UINTPTR_MAX;
};

}  // namespace openrac::voice
