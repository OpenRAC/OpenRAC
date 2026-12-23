// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private launcher requests: login, cosmetic profiles and bounded social commands.
// A standalone run stays a guest.

#include "openrac/player_login.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <poll.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/socket.h>
#include <sys/un.h>
#endif
#endif

#include "assets/disc/checksum.h"
#include "common/staged_file.h"
#include "openrac/game_host.h"
#include "openrac/host_env.h"

namespace {
using openrac::assets::disc::Sha256;
using openrac::assets::disc::to_hex;

bool hex_text(std::string_view text) {
    return text.find_first_not_of("0123456789abcdefABCDEF") == std::string_view::npos;
}

// The mod install id is independent of every signing key. Keep one when started by hand too.
std::string installation() {
    if (const char* key = openrac_env_string("OPENRAC_IDENTITY_KEY")) {
        if (std::strlen(key) == 32 && hex_text(key)) {
            return key;
        }
    }
    if (!openrac_game_card_dir || !*openrac_game_card_dir) {
        return {};
    }

    const auto path = std::filesystem::path(openrac_game_card_dir) / ".openrac-install";
    std::ifstream stored(path, std::ios::binary);
    std::string id(32, '\0');
    if (stored.read(id.data(), 32) && hex_text(id)) {
        return id;
    }
    stored.close();

    auto stage = openrac::StagedFile::create(path);
    if (!stage) {
        return {};
    }
    std::random_device source;
    std::array<std::uint8_t, 16> bytes{};
    for (auto& b : bytes) {
        b = static_cast<std::uint8_t>(source());
    }
    id = to_hex(bytes);
    std::ofstream file(stage.value().path(), std::ios::binary);
    file << id;
    file.close();
    if (!file || !stage.value().publish()) {
        return {};
    }
    return id;
}

// HMAC-SHA256 with the same ASCII install key and server salt as the launcher.
std::string guest_id(std::string_view server) {
    const std::string id = installation();
    if (id.empty()) {
        return {};
    }

    std::array<std::uint8_t, 64> inner{}, outer{};
    inner.fill(0x36);
    outer.fill(0x5C);
    for (std::size_t i = 0; i < id.size(); ++i) {
        inner[i] ^= static_cast<std::uint8_t>(id[i]);
        outer[i] ^= static_cast<std::uint8_t>(id[i]);
    }
    Sha256 first;
    first.update(inner);
    first.update(server);
    Sha256 second;
    second.update(outer);
    second.update(first.finish());
    return to_hex(second.finish());
}

// Bound the synchronous request even if the launcher exits during login.
std::string reply(int fd, std::string_view ticket) {
    using namespace std::chrono;
    std::string text;
    const auto until = steady_clock::now() + seconds(3);
    while (text.size() <= 8192 && steady_clock::now() < until) {
        char c = 0;
#ifdef _WIN32
        (void)fd;
        const HANDLE pipe = GetStdHandle(STD_INPUT_HANDLE);
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
            return {};
        }
        if (!available) {
            Sleep(5);
            continue;
        }
        DWORD n = 0;
        if (!ReadFile(pipe, &c, 1, &n, nullptr) || n != 1) {
            return {};
        }
#else
        pollfd input{fd, POLLIN, 0};
        if (poll(&input, 1, 100) == 0) {
            continue;
        }
        if (!(input.revents & POLLIN) || read(fd, &c, 1) != 1) {
            return {};
        }
#endif
        if (c == '\n') {
            // A previous social read may have timed out with a response still
            // on its way. Never use it for a login or a later mutation.
            if (text.starts_with("social ") && (ticket.empty() || !text.starts_with(ticket))) {
                text.clear();
                continue;
            }
            return text;
        }
        if (c != '\r') {
            text.push_back(c);
        }
    }
    return {};
}

std::string ask(const char* signer, const std::string& request, std::string_view ticket = {}) {
#ifdef __ANDROID__
    // The app gives its :game process a socket in its private directory.
    sockaddr_un address{};
    if (std::strlen(signer) >= sizeof address.sun_path || signer[0] != '/') {
        return {};
    }
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, signer, std::strlen(signer) + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd == -1) {
        return {};
    }
    std::string answer;
    if (connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0
        && send(fd, request.data(), request.size(), MSG_NOSIGNAL)
               == static_cast<ssize_t>(request.size())) {
        answer = reply(fd, ticket);
    }
    close(fd);
    return answer;
#else
    if (std::strcmp(signer, "pipe") != 0) {
        return {};
    }
    if (std::fwrite(request.data(), 1, request.size(), stderr) != request.size()
        || std::fflush(stderr) != 0) {
        return {};
    }
    return reply(0, ticket);
#endif
}
}  // namespace

// A game name travels as hex. Never pass newlines or arbitrary server data to the signer.
extern "C" int openrac_player_social(const char* command, char* answer, size_t capacity) {
    const char* signer = openrac_env_string("OPENRAC_SIGNER");
    if (!signer || !command || !answer || !capacity) {
        return 0;
    }
    const std::string_view text(command);
    if (text.empty() || text.size() > 1200
        || text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ")
               != std::string_view::npos) {
        return 0;
    }
    static std::atomic<unsigned> serial;
    const std::string ticket = std::to_string(++serial) + " ";
    const std::string prefix = "social " + ticket;
    const auto response =
        ask(signer, "openrac-sign SOCIAL " + ticket + std::string(text) + "\n", prefix);
    const std::size_t offset = prefix.size() + 3;
    if (!response.starts_with(prefix + "ok ") || response.size() - offset >= capacity) {
        return 0;
    }
    std::memcpy(answer, response.c_str() + offset, response.size() - offset + 1);
    return 1;
}

extern "C" void openrac_player_conflict(void) {
    if (const char* signer = openrac_env_string("OPENRAC_SIGNER")) {
        (void)ask(signer, "openrac-sign CONFLICT GAME\n");
    }
}

extern "C" openrac_login_result openrac_player_answer(
    int hub, const char* challenge, size_t length, char* answer, size_t capacity
) {
    if (!challenge || !answer || length > 340 || capacity == 0) {
        return OPENRAC_LOGIN_FAILED;
    }
    const std::string_view text(challenge, length);
    const std::string role = hub ? "HUB" : "GAME";
    const std::string prefix = "openrac-challenge-v1:" + role + ":";
    // No server text can add another line to the private request.
    if (!text.starts_with(prefix) || text.size() < prefix.size() + 64 + 1 + 64 + 1 + 1 + 1 + 128) {
        return OPENRAC_LOGIN_FAILED;
    }
    const auto fields = text.substr(prefix.size());
    if (fields[64] != ':' || fields[129] != ':' || fields[fields.size() - 129] != ':'
        || !hex_text(fields.substr(0, 64)) || !hex_text(fields.substr(65, 64))
        || !hex_text(fields.substr(fields.size() - 128))
        || fields.substr(130, fields.size() - 259).find_first_not_of("0123456789")
               != std::string_view::npos) {
        return OPENRAC_LOGIN_FAILED;
    }

    const char* signer = openrac_env_string("OPENRAC_SIGNER");
    const std::string value =
        signer ? ask(signer, "openrac-sign " + role + " " + std::string(text) + "\n")
               : guest_id(fields.substr(0, 64));
    if (value.empty() || value == "refused" || value.size() >= capacity) {
        return OPENRAC_LOGIN_FAILED;
    }
    std::memcpy(answer, value.c_str(), value.size() + 1);
    return signer ? OPENRAC_LOGIN_PLAYER : OPENRAC_LOGIN_GUEST;
}

// Only fixed-length hex crosses the private pipe. The game never receives a decryption key.
extern "C" int openrac_player_career(uint8_t* bytes, int write) {
    const char* signer = openrac_env_string("OPENRAC_SIGNER");
    if (!signer || !bytes) {
        return -1;
    }
    const std::string body = write ? to_hex({bytes, 256}) : "read";
    const std::string text = ask(signer, "openrac-sign CAREER " + body + "\n");
    if (write) {
        return text == "saved" ? 1 : -1;
    }
    if (text == "empty") {
        return 0;
    }
    constexpr std::string_view digits = "0123456789abcdef";
    if (text.size() != 512 || text.find_first_not_of(digits) != std::string::npos) {
        return -1;
    }
    for (size_t i = 0; i < 256; ++i) {
        bytes[i] =
            static_cast<uint8_t>(16 * digits.find(text[2 * i]) + digits.find(text[2 * i + 1]));
    }
    return 1;
}

// A digest of the entire envelope names the file. No server string can select a path.
// The indexer verifies the signature and issuer history on every submission.
extern "C" int openrac_player_result(const uint8_t* data, size_t size) {
    if (!openrac_game_card_dir || !*openrac_game_card_dir || !data || size <= 64 || size > 2048) {
        return 0;
    }
    Sha256 digest;
    digest.update({data, size});
    const auto path = std::filesystem::path(openrac_game_card_dir) / "results"
                      / (to_hex(digest.finish()) + ".signed");
    auto stage = openrac::StagedFile::create(path);
    if (!stage) {
        return 0;
    }
    std::ofstream file(stage.value().path(), std::ios::binary);
    file.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    file.close();
    return file && stage.value().publish();
}
