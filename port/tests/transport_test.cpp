// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The real C transport against transport_loopback.py. The peer sends the same byte sequence back
// in fragments. A rejected handshake must not deliver any of it.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "check.h"
#include "openrac/pins.h"
#include "openrac/transport.h"

namespace openrac::program {

// The loopback runner gives each test suite an empty working directory for pins.
std::filesystem::path data_home() {
    return std::filesystem::current_path();
}

}  // namespace openrac::program

namespace {

// Larger than a TLS record, so even a fast connection takes multiple writes.
constexpr std::size_t kBytes = 65'536;

// Submits a known byte pattern and checks that every fragment arrives once and in order.
void test_exchange(const char* port, std::string_view mode, openrac_ticket** ticket) {
    const auto endpoint = std::string("127.0.0.1:") + port;
    // Another endpoint's exception must not downgrade this connection.
    const char* plain = mode == "plain" ? endpoint.c_str() : "127.0.0.1:1";
    std::unique_ptr<openrac_transport, decltype(&openrac_transport_close)> stream(
        openrac_transport_connect("127.0.0.1", port, 2000, plain, ticket), openrac_transport_close
    );

    CHECK(stream != nullptr);

    // A dial failure has no stream to pump.
    if (!stream) {
        return;
    }

    // SHA-256 of the SubjectPublicKeyInfo in server5-selfsigned.crt.
    constexpr char key[] = "26b0f4b5b3b8ef8f54af9ca9cbef655501179e7337f2ac52f2eadcf953635999";
    if (mode == "tls") {
        openrac_transport_expect_key(stream.get(), key);
    } else if (mode == "wrong-key") {
        openrac_transport_expect_key(stream.get(), std::string(64, '0').c_str());
    }

    std::array<std::uint8_t, kBytes> data{}, reply{};
    std::size_t written = 0, read = 0;

    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<std::uint8_t>(i);
    }

    while (read < reply.size()) {
        // The caller keeps each unsent prefix until the transport accepts it.
        if (written < data.size()) {
            const int n =
                openrac_transport_write(stream.get(), data.data() + written, data.size() - written);

            // A failed handshake must precede the first application byte.
            if (n == 0) {
                CHECK(written == 0);
                CHECK(
                    mode == "changed" || mode == "reject" || mode == "issuer" || mode == "wrong-key"
                );
                const char* error = openrac_transport_error(stream.get());

                CHECK(error != nullptr);

                // Pin failures must identify a change to the player.
                if (error && mode == "changed") {
                    CHECK(std::string_view(error).find("changed") != std::string_view::npos);
                }

                return;
            }

            written += static_cast<std::size_t>(std::max(0, n));
        } else {
            const int n = openrac_transport_read(
                stream.get(), reply.data() + read, std::min<std::size_t>(997, reply.size() - read)
            );

            CHECK(n != 0);

            // A truncated response cannot make further progress.
            if (n == 0) {
                return;
            }

            read += static_cast<std::size_t>(std::max(0, n));
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    CHECK(mode == "plain" || mode == "tls");
    CHECK(data == reply);
    CHECK(openrac_transport_secure(stream.get()) == (mode != "plain"));
    CHECK(openrac_transport_protocol(stream.get()) != nullptr);
    const char* cert = openrac_transport_certificate(stream.get());
    CHECK(mode == "plain" ? !cert : cert && std::string_view(cert).size() == 64 && cert != key);
    const char* peer = openrac_transport_peer_key(stream.get());
    CHECK(mode == "plain" ? peer == nullptr : peer && std::string_view(peer) == key);
}

// Several first visits of one endpoint at once (the walker's parallel games, the launcher beside
// the game): each sees a whole pin, never a file another attempt is still writing.
void test_simultaneous_first_pins() {
    constexpr int kRounds = 200;
    constexpr int kAttempts = 8;
    const std::string leaf(64, 'a');

    for (int round = 0; round < kRounds; ++round) {
        const auto endpoint = "endpoint-" + std::to_string(round);
        std::atomic<bool> go{false};
        std::atomic<int> failed{0};
        std::vector<std::thread> attempts;

        for (int k = 0; k < kAttempts; ++k) {
            attempts.emplace_back([&] {
                while (!go.load()) {
                    std::this_thread::yield();
                }
                if (openrac_check_pin(endpoint.c_str(), leaf.c_str(), 1) != nullptr) {
                    ++failed;
                }
            });
        }

        go = true;
        for (auto& attempt : attempts) {
            attempt.join();
        }
        CHECK(failed == 0);
    }

    // A different certificate for a pinned endpoint is still refused, and no attempt's own file
    // is left behind.
    const auto other = std::string(64, 'b');
    const char* changed = openrac_check_pin("endpoint-0", other.c_str(), 1);
    CHECK(changed && std::string_view(changed).find("changed") != std::string_view::npos);
    for (const auto& entry :
         std::filesystem::directory_iterator(std::filesystem::current_path() / "tls-pins")) {
        CHECK(entry.path().extension() == ".sha256");
    }
}

}  // namespace

int main(int argc, char** argv) {
    CHECK(argc == 3);
    if (argc == 3 && std::string_view(argv[2]) == "pins") {
        test_simultaneous_first_pins();
        return openrac::test::result();
    }
    // A malformed test invocation has no port to connect to.
    if (argc == 3) {
        openrac_ticket* ticket = nullptr;
        test_exchange(argv[1], argv[2], &ticket);

        // Reconnect with the first connection's ticket. The peer checks that it resumed.
        if (std::string_view(argv[2]) == "tls") {
            CHECK(ticket != nullptr);
            test_exchange(argv[1], argv[2], &ticket);
        }

        openrac_transport_forget(&ticket);
        CHECK(ticket == nullptr);
    }

    return openrac::test::result();
}
