// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// SECURE_UDP v1. Authenticate the exact received header before advancing a replay window.
#include "datagram.h"

#include <algorithm>
#include <cstring>
#include <limits>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <mbedtls/chachapoly.h>
#include <mbedtls/platform_util.h>

namespace openrac::voice {
namespace {
constexpr std::uint32_t kMagic = 0xD5524143;
#ifdef _WIN32
using Handle = SOCKET;
using Length = int;
#else
using Handle = int;
using Length = std::size_t;
#endif

// Each kind owns its own sequence space under the directional key.
std::array<std::uint8_t, 12> nonce(Bytes wire) {
    std::array<std::uint8_t, 12> value{};
    value[3] = wire[5];
    std::copy_n(wire.begin() + 14, 8, value.begin() + 4);
    return value;
}
}  // namespace

std::uint32_t read32(Bytes bytes) {
    return (std::uint32_t{bytes[0]} << 24) | (std::uint32_t{bytes[1]} << 16)
           | (std::uint32_t{bytes[2]} << 8) | bytes[3];
}

void write32(Buffer bytes, std::uint32_t value) {
    for (int i = 3; i >= 0; --i) {
        bytes[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value);
        value >>= 8;
    }
}

bool Datagram::Window::accept(std::uint64_t sequence) {
    if (sequence == 0 || sequence > INT64_MAX) {
        return false;
    }
    if (sequence > high) {
        const auto shift = sequence - high;
        seen = shift >= 64 ? 1 : (seen << shift) | 1;
        high = sequence;
        return true;
    }
    const auto age = high - sequence;
    if (age >= 64 || (seen & (UINT64_C(1) << age))) {
        return false;
    }
    seen |= UINT64_C(1) << age;
    return true;
}

Datagram::~Datagram() {
    clear();
}

void Datagram::clear() {
    mbedtls_platform_zeroize(tx_.data(), tx_.size());
    mbedtls_platform_zeroize(rx_.data(), rx_.size());
    port_ = 0;
    sent_ = {};
    windows_ = {};
}

bool Datagram::setup(Bytes offer, std::uint32_t session) {
    if (port_ || offer.size() != 81 || offer[0] != 1 || (read32(offer.subspan(1)) & 1) == 0
        || !session || read32(offer.subspan(5)) != session) {
        return false;
    }
    const auto port = read32(offer.subspan(9));
    if (!port || port > UINT16_MAX
        || std::equal(offer.begin() + 17, offer.begin() + 49, offer.begin() + 49)) {
        return false;
    }
    port_ = static_cast<std::uint16_t>(port);
    session_ = session;
    generation_ = read32(offer.subspan(13));
    std::copy_n(offer.begin() + 17, 32, tx_.begin());
    std::copy_n(offer.begin() + 49, 32, rx_.begin());
    return true;
}

Bytes Datagram::seal(Kind kind, Bytes body, Packet& wire) {
    const auto index = static_cast<std::size_t>(kind);
    if (!port_ || index >= sent_.size() || sent_[index] == INT64_MAX
        || body.size() > 1200 - kOverhead || (kind == Kind::Voice && body.size() > 358)) {
        return {};
    }
    const auto seq = ++sent_[index];
    Buffer out(wire);
    write32(out, kMagic);
    wire[4] = 1;
    wire[5] = static_cast<std::uint8_t>(kind);
    write32(out.subspan(6), session_);
    write32(out.subspan(10), generation_);
    write32(out.subspan(14), static_cast<std::uint32_t>(seq >> 32));
    write32(out.subspan(18), static_cast<std::uint32_t>(seq));
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    const bool ok = !mbedtls_chachapoly_setkey(&ctx, tx_.data())
                    && !mbedtls_chachapoly_encrypt_and_tag(
                        &ctx,
                        body.size(),
                        nonce(wire).data(),
                        wire.data(),
                        kHeader,
                        body.data(),
                        wire.data() + kHeader,
                        wire.data() + kHeader + body.size()
                    );
    mbedtls_chachapoly_free(&ctx);
    return ok ? Bytes(wire).first(body.size() + kOverhead) : Bytes{};
}

bool Datagram::open(Bytes wire, Packet& plain, Message& result) {
    if (!port_ || wire.size() < kOverhead || wire.size() > 1200 || read32(wire) != kMagic
        || wire[4] != 1 || wire[5] >= windows_.size() || read32(wire.subspan(6)) != session_
        || read32(wire.subspan(10)) != generation_ || (wire[5] == 1 && wire.size() > 400)) {
        return false;
    }
    const auto seq = (std::uint64_t{read32(wire.subspan(14))} << 32) | read32(wire.subspan(18));
    auto next = windows_[wire[5]];
    if (!next.accept(seq)) {
        return false;
    }
    const auto length = wire.size() - kOverhead;
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    const bool ok = !mbedtls_chachapoly_setkey(&ctx, rx_.data())
                    && !mbedtls_chachapoly_auth_decrypt(
                        &ctx,
                        length,
                        nonce(wire).data(),
                        wire.data(),
                        kHeader,
                        wire.last(16).data(),
                        wire.data() + kHeader,
                        plain.data()
                    );
    mbedtls_chachapoly_free(&ctx);
    if (!ok) {
        return false;
    }
    windows_[wire[5]] = next;
    result = {static_cast<Kind>(wire[5]), Bytes(plain).first(length), seq};
    return true;
}

Socket::~Socket() {
    close();
}

void Socket::close() {
    if (handle_ == UINTPTR_MAX) {
        return;
    }
#ifdef _WIN32
    closesocket(handle_);
#else
    ::close(static_cast<int>(handle_));
#endif
    handle_ = UINTPTR_MAX;
}

bool Socket::connect_peer(const openrac_peer& peer, std::uint16_t port) {
    close();
    const auto fd = ::socket(peer.ipv6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
    handle_ = static_cast<std::uintptr_t>(fd);
    if (handle_ == UINTPTR_MAX) {
        return false;
    }
#ifdef _WIN32
    u_long enabled = 1;
    const bool ready = ioctlsocket(fd, FIONBIO, &enabled) == 0;
#else
    const bool ready = fcntl(fd, F_SETFL, O_NONBLOCK) == 0;
#endif
    sockaddr_in6 v6{};
    v6.sin6_family = AF_INET6;
    v6.sin6_scope_id = peer.scope;
    v6.sin6_port = htons(port);
    std::memcpy(&v6.sin6_addr, peer.ip, 16);
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    v4.sin_port = htons(port);
    std::memcpy(&v4.sin_addr, peer.ip, 4);
    const auto* address =
        peer.ipv6 ? reinterpret_cast<const sockaddr*>(&v6) : reinterpret_cast<const sockaddr*>(&v4);
    if (!ready || ::connect(fd, address, peer.ipv6 ? sizeof v6 : sizeof v4) != 0) {
        close();
        return false;
    }
    return true;
}

bool Socket::send(Bytes bytes) {
    return !bytes.empty() && handle_ != UINTPTR_MAX
           && ::send(
                  static_cast<Handle>(handle_),
                  reinterpret_cast<const char*>(bytes.data()),
                  static_cast<Length>(bytes.size()),
                  0
              ) == static_cast<int>(bytes.size());
}

Bytes Socket::receive(Packet& packet) {
    if (handle_ == UINTPTR_MAX) {
        return {};
    }
    const auto size = ::recv(
        static_cast<Handle>(handle_),
        reinterpret_cast<char*>(packet.data()),
        static_cast<Length>(packet.size()),
        0
    );
    return size > 0 ? Bytes(packet).first(static_cast<std::size_t>(size)) : Bytes{};
}

bool Socket::wait(std::chrono::milliseconds time) const {
    if (handle_ == UINTPTR_MAX) {
        return false;
    }

    const int limit = static_cast<int>(time.count());
#ifdef _WIN32
    WSAPOLLFD ready{handle_, POLLRDNORM, 0};
    return WSAPoll(&ready, 1, limit) >= 0;
#else
    pollfd ready{static_cast<int>(handle_), POLLIN, 0};
    return ::poll(&ready, 1, limit) >= 0;
#endif
}
}  // namespace openrac::voice
