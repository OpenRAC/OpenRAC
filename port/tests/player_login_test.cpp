// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A guest has no signer and reveals only a different id to each server.
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#if !defined(_WIN32) && !defined(__ANDROID__)
#include <unistd.h>
#endif
#include <string>

#include "openrac/game_host.h"
#include "openrac/host_env.h"
#include "openrac/player_login.h"

const char* openrac_game_card_dir = nullptr;

namespace {
bool has_signer;
}  // namespace

extern "C" const char* openrac_env_string(const char* name) {
    if (has_signer && std::strcmp(name, "OPENRAC_SIGNER") == 0) {
        return "pipe";
    }
    return std::strcmp(name, "OPENRAC_IDENTITY_KEY") == 0 ? "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                                                          : nullptr;
}

int main() {
    char answer[1025];
    std::string challenge = "openrac-challenge-v1:GAME:" + std::string(64, 'b') + ":"
                            + std::string(64, 'c') + ":100:" + std::string(128, 'd');
    if (openrac_player_answer(0, challenge.data(), challenge.size(), answer, sizeof answer)
        != OPENRAC_LOGIN_GUEST) {
        return 1;
    }
    if (std::strcmp(answer, "2a7f675ccb79a8e5d0941d54197a970fab55132f8b3c51d4a48886a0dec48501")
        != 0) {
        return 2;
    }
    if (openrac_player_answer(1, challenge.data(), challenge.size(), answer, sizeof answer)
        != OPENRAC_LOGIN_FAILED) {
        return 3;
    }
    if (openrac_player_answer(0, challenge.data(), challenge.size(), answer, 64)
        != OPENRAC_LOGIN_FAILED) {
        return 4;
    }
    challenge[60] = '\n';
    if (openrac_player_answer(0, challenge.data(), challenge.size(), answer, sizeof answer)
        != OPENRAC_LOGIN_FAILED) {
        return 5;
    }
    for (std::size_t n = 0; n < 256; ++n) {
        if (openrac_player_answer(0, challenge.data(), n, answer, sizeof answer)
            != OPENRAC_LOGIN_FAILED) {
            return 6;
        }
    }
    // Only a fully published copy can be acknowledged. Retries keep one file.
    const auto directory = std::filesystem::current_path() / "player_login_test_card";
    if (!std::filesystem::create_directory(directory)) {
        return 7;
    }
    const auto card = directory.string();
    openrac_game_card_dir = card.c_str();
    std::array<uint8_t, 300> receipt{1, 2, 3};
    if (openrac_player_result(receipt.data(), 64)
        || !openrac_player_result(receipt.data(), receipt.size())
        || !openrac_player_result(receipt.data(), receipt.size())) {
        return 8;
    }
    auto files = std::filesystem::directory_iterator(directory / "results");
    std::array<uint8_t, 300> copy{};
    std::ifstream file(files->path(), std::ios::binary);
    file.read(reinterpret_cast<char*>(copy.data()), copy.size());
    file.close();
    const bool ok = file && copy == receipt && ++files == std::filesystem::directory_iterator();
    std::filesystem::remove_all(directory);
    if (!ok) {
        return 9;
    }
    if (openrac_player_social("buddies", answer, sizeof answer)) {
        return 10;
    }
#if !defined(_WIN32) && !defined(__ANDROID__)
    // One late answer, then the two matching tickets. No network or launcher.
    int replies[2];
    const char data[] = "social 0 ok old\nsocial 1 ok 4 1 41\nsocial 2 refused\n";
    if (pipe(replies) != 0 || write(replies[1], data, sizeof data - 1) != sizeof data - 1
        || dup2(replies[0], STDIN_FILENO) < 0) {
        return 11;
    }
    close(replies[0]);
    close(replies[1]);
    has_signer = true;
    if (openrac_player_social("buddies\nexport", answer, sizeof answer)
        || !openrac_player_social("buddies", answer, sizeof answer)
        || std::strcmp(answer, "4 1 41") != 0
        || openrac_player_social("block 4", answer, sizeof answer)) {
        return 12;
    }
#endif
    return 0;
}
