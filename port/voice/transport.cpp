// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// The reader owns endpoint changes and inbound windows. Serialize seals with reconnect so
// the caller learns of local write failures in time to queue the same movement over TLS.
#include "transport.h"

#include <algorithm>
#include <chrono>
#include <system_error>

namespace openrac::voice {
namespace {
constexpr std::int64_t kProbeEvery = 500;
// Two round trips must fit in the two seconds that a reply keeps the path alive for.
constexpr std::int64_t kProbeLimit = 1000;
// So much longer than a proven path a bundle still tries it.
constexpr std::int64_t kTryLonger = 8000;
constexpr std::chrono::milliseconds kPoll{4};

std::int64_t milliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()
    )
        .count();
}
}  // namespace

void StatePath::bind(std::uint64_t sequence, std::int64_t now) {
    binding_ = sequence;
    sent_bind_ = now;
}

bool StatePath::acknowledge(std::uint64_t sequence, std::int64_t now) {
    if (!sequence || sequence != binding_ || now - sent_bind_ >= 2000) {
        return false;
    }
    binding_ = 0;
    bound_until_ = sent_bind_ + 6000;
    return true;
}

// A reply that comes after the next probe went out counts for nothing. On a slow link, or after two
// probes without an answer, wait longer for it.
bool StatePath::due(std::int64_t now) const {
    const bool slow = pending_ && (round_trip_ >= kProbeEvery - 100 || unanswered_ >= 2);
    return now - sent_probe_ >= (slow ? kProbeLimit : kProbeEvery);
}

StatePath::Probe StatePath::probe(std::int64_t now) {
    Probe body{};
    unanswered_ = pending_ ? unanswered_ + 1 : 0;
    pending_ = true;
    sent_probe_ = now;
    write32(body, ++probe_);
    write32(Buffer(body).subspan(4), echo_);
    return body;
}

bool StatePath::reply(Bytes body, std::int64_t now) {
    if (!pending_ || body.size() != 8 || read32(body) != probe_
        || now - sent_probe_ >= kProbeLimit) {
        return false;
    }
    pending_ = false;
    round_trip_ = now - sent_probe_;
    echo_ = read32(body.subspan(4));
    healthy_until_ = sent_probe_ + 2000;
    return true;
}

bool StatePath::bound(std::int64_t now) const {
    return now < bound_until_;
}

bool StatePath::healthy(std::int64_t now) const {
    return bound(now) && now < healthy_until_;
}

void StatePath::heard(std::int64_t now) {
    if (bound(now)) {
        bound_until_ = std::max(bound_until_, now + 2000);
    }
}

bool StatePath::worked(std::int64_t now) const {
    return bound(now) && healthy_until_ && now < healthy_until_ + kTryLonger;
}

Transport::~Transport() {
    close();
}

bool Transport::setup(const openrac_peer& peer, Bytes offer, std::uint32_t session) {
    if (offer.size() != 81 || !(read32(offer.subspan(1)) & 6) || !channel_.setup(offer, session)) {
        return false;
    }
    const auto features = read32(offer.subspan(1));
    peer_ = peer;
    voice_ = (features & 2) != 0;
    state_ = (features & 4) != 0;
    if (state_) {
        start();
    }
    return true;
}

void Transport::start() {
    if (!running_.exchange(true)) {
        try {
            thread_ = JoiningThread([this] { run(); });
        } catch (const std::system_error&) {
            running_ = false;
        }
    }
}

void Transport::stop() {
    if (running_.exchange(false)) {
        thread_.join();
    }
    socket_.close();
    path_ = {};
}

void Transport::close() {
    listening_ = false;
    stop();
    channel_.clear();
    totals_ = {};
    voice_ = state_ = false;
    movement_.clear();
    audio_.clear();
}

void Transport::listen(bool enabled) {
    if (!voice_ || enabled == listening_.exchange(enabled)) {
        return;
    }
    if (enabled) {
        start();
    } else {
        if (!state_) {
            stop();
        }
        std::lock_guard guard(lock_);
        audio_.clear();
    }
}

bool Transport::connected() {
    std::lock_guard guard(lock_);
    return path_.bound(milliseconds());
}

// Bits distinguish a negotiated socket, a confirmed bind and the movement echo.
unsigned Transport::network(std::uint64_t& received, std::uint64_t& expected) {
    std::lock_guard guard(lock_);
    const auto now = milliseconds();
    received = totals_.received;
    expected = totals_.expected;
    return (voice_ || state_ ? 1u : 0u) | (path_.bound(now) ? 2u : 0u)
           | (path_.healthy(now) ? 4u : 0u) | (state_ ? 8u : 0u) | (running_ ? 16u : 0u);
}

bool Transport::write(Kind kind, Bytes body) {
    Packet wire;
    return socket_.send(channel_.seal(kind, body, wire));
}

bool Transport::send(Kind kind, Bytes body) {
    std::lock_guard guard(lock_);
    const auto now = milliseconds();
    if (kind == Kind::State) {
        // A bundle (its first word is zero) repeats until it is confirmed, and its sender takes TCP
        // too when that does not come. So lost probes alone do not stop it.
        const bool bundle = body.size() >= 4 && !read32(body);
        const bool open = bundle ? path_.worked(now) : path_.healthy(now);
        if (!state_ || !open || body.size() > 1200 - kOverhead) {
            return false;
        }
    } else if (kind != Kind::Voice || !listening_ || !path_.bound(now)) {
        return false;
    }
    return write(kind, body);
}

std::size_t Transport::speech(Buffer output, Kind& kind, unsigned& drops) {
    std::lock_guard guard(lock_);
    const auto size = audio_.pop(output, kind, milliseconds(), 200);
    drops += audio_.take_drops();
    return size;
}

std::size_t Transport::state(Buffer output, unsigned& drops) {
    std::lock_guard guard(lock_);
    Kind kind{};
    const auto size = movement_.pop(output, kind, milliseconds(), 500);
    drops = movement_.take_drops();
    return size;
}

void Transport::receive(const Message& message, std::int64_t now) {
    std::lock_guard guard(lock_);
    totals_.record(message);
    path_.heard(now);
    const auto body = message.body;
    if (message.kind == Kind::Bind && body.size() == 8) {
        path_.acknowledge((std::uint64_t{read32(body)} << 32) | read32(body.subspan(4)), now);
    } else if (state_ && message.kind == Kind::State) {
        if (body.size() == 8) {
            path_.reply(body, now);
        } else if (body.size() >= 16) {
            movement_.push(message, now);
        } else {
            movement_.reject();
        }
    } else if (listening_ && path_.bound(now) && !body.empty()
               && (message.kind == Kind::Voice || message.kind == Kind::Status)) {
        audio_.push(message, now);
    }
}

// Probes, socket recovery and authenticated rebinds continue even during a blocking level load.
void Transport::run() {
    Packet wire{}, plain{};
    std::int64_t next_bind = 0, reconnect = 0;
    bool connected = false, listen = false;
    while (running_) {
        const auto now = milliseconds();
        if (now >= next_bind || listen != listening_) {
            std::lock_guard guard(lock_);
            listen = listening_;
            if (!connected || (!path_.bound(now) && now >= reconnect)) {
                connected = socket_.connect_peer(peer_, channel_.port());
                path_ = {};
                reconnect = now + 6000;
            }
            const std::array<std::uint8_t, 1> body{static_cast<std::uint8_t>(listen)};
            if (connected && write(Kind::Bind, body)) {
                path_.bind(channel_.binds(), now);
            } else {
                connected = false;
                path_ = {};
            }
            next_bind = now + 2000;
        }
        if (state_ && connected && path_.due(now) && path_.bound(now)) {
            std::lock_guard guard(lock_);
            write(Kind::State, path_.probe(now));
        }
        for (int i = 0; connected && i < 64; ++i) {
            const auto bytes = socket_.receive(wire);
            if (bytes.empty()) {
                break;
            }
            Message message;
            if (channel_.open(bytes, plain, message)) {
                receive(message, now);
            } else {
                // An unauthenticated header may classify a drop only.
                std::lock_guard guard(lock_);
                if (state_ && bytes.size() >= kHeader
                    && bytes[5] == static_cast<std::uint8_t>(Kind::State)) {
                    movement_.reject();
                } else if (listening_) {
                    audio_.reject();
                }
            }
        }
        // A packet ends the wait at once.
        if (!connected || !socket_.wait(kPoll)) {
            std::this_thread::sleep_for(kPoll);
        }
    }
    if (connected && listen) {
        const std::array<std::uint8_t, 1> off{};
        write(Kind::Bind, off);
    }
}
}  // namespace openrac::voice
