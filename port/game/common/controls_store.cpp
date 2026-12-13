// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The controls store of controls_store.h: reading, compiling, polling and writing the two files.

#include "controls_store.h"

#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#include "common/log.h"

namespace openrac::controls {
namespace {

namespace fs = std::filesystem;

// The file's text, or empty for one that is missing or cannot be read.
std::string read_text(const fs::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::ostringstream text;

    text << in.rdbuf();
    return text.str();
}

// When the file was last written, or the epoch for one that is missing.
fs::file_time_type written_at(const fs::path& path) {
    std::error_code error;
    const fs::file_time_type at = fs::last_write_time(path, error);

    return error ? fs::file_time_type{} : at;
}

}  // namespace

void Store::open(const fs::path& dir, std::string_view game, Apply apply) {
    m_dir = dir;
    m_game_id = game;
    m_apply = std::move(apply);
    read();

    // Another build's newer file is kept as it is, so say once why changes will not stick.
    if (m_global.read_only() || m_game.read_only()) {
        log::warn(
            "controls: a file in {} was written by a newer build; it is read, never written",
            dir.string()
        );
    }
}

fs::path Store::path(Scope scope) const {
    // The global file has a fixed name; the game's is named for the game.
    return m_dir / (scope == Scope::Global ? std::string("global.ini") : m_game_id + ".ini");
}

void Store::read() {
    m_global = platform::ControlsFile::parse(read_text(path(Scope::Global)));
    m_game = platform::ControlsFile::parse(read_text(path(Scope::Game)));
    m_global_time = written_at(path(Scope::Global));
    m_game_time = written_at(path(Scope::Game));
    compile();
}

void Store::compile() {
    const platform::BindingValues global = m_global.values();
    const platform::BindingValues game = m_game.values();

    m_shared = platform::compile_layers(&global, &game, &m_shared_origins);

    // Each player's bindings lay their own keys over the shared ones.
    for (int p = 0; p < platform::kPlayers; ++p) {
        const auto i = static_cast<std::size_t>(p);

        m_player[i] = platform::compile_layers(&global, &game, &m_player_origins[i], p);
    }

    m_players = platform::default_players();

    // Only the global file chooses the players' controllers.
    for (int p = 0; p < platform::kPlayers; ++p) {
        // A player the global file names a controller for reads it; the rest keep the default.
        if (const auto value = m_global.get(platform::player_key(p))) {
            m_players.wants[static_cast<std::size_t>(p)] = platform::read_player(*value);
        }
    }

    // Nothing is applied before open() gives the callback.
    if (m_apply) {
        m_apply(m_player, m_players);
    }
}

bool Store::poll(double now) {
    // Before open() there is no folder; after it, the disk is looked at once a second at most.
    if (m_dir.empty() || (m_polled >= 0.0 && now - m_polled < 1.0)) {
        return false;
    }

    m_polled = now;

    // Neither file changed since it was last read or written here.
    if (written_at(path(Scope::Global)) == m_global_time
        && written_at(path(Scope::Game)) == m_game_time) {
        return false;
    }

    log::info("controls: {} changed on disk; read again", m_dir.string());
    read();

    return true;
}

bool Store::write(Scope scope) {
    const fs::path target = path(scope);
    std::error_code error;

    fs::create_directories(m_dir, error);
    fs::path fresh = target;

    fresh += ".new";
    // The stream closes at the end of this scope, before the rename.
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << file_of(scope).text();

        // A failed write leaves the old file in place.
        if (!out) {
            log::warn("controls: {} cannot be written", fresh.string());
            return false;
        }
    }
    fs::rename(fresh, target, error);

    // A failed rename leaves the old file in place and the .new one beside it.
    if (error) {
        log::warn("controls: {} cannot be replaced: {}", target.string(), error.message());
        return false;
    }

    // Note the new time, so the next poll() does not read back this write.
    (scope == Scope::Global ? m_global_time : m_game_time) = written_at(target);

    return true;
}

bool Store::set(Scope scope, std::string_view key, std::string_view value) {
    platform::ControlsFile& file = file_of(scope);

    // Another build's newer file is never written.
    if (file.read_only()) {
        return false;
    }

    // A key already at this value needs no write.
    if (file.get(key) == std::string(value)) {
        return true;
    }

    file.set(key, value);
    const bool written = write(scope);

    compile();

    return written;
}

bool Store::erase(Scope scope, std::string_view key) {
    platform::ControlsFile& file = file_of(scope);

    // A newer build's file, or a key the file lacks, leaves nothing to write.
    if (file.read_only() || !file.erase(key)) {
        return false;
    }

    const bool written = write(scope);

    compile();

    return written;
}

bool Store::reset(Scope scope) {
    platform::ControlsFile& file = file_of(scope);

    // Another build's newer file is never written.
    if (file.read_only()) {
        return false;
    }

    bool done = true;

    // The game's file holds only the game's own controls, so it goes whole.
    if (scope == Scope::Game) {
        std::error_code error;

        fs::remove(path(Scope::Game), error);
        done = !error;
        m_game = {};
        m_game_time = {};
    } else {
        // The global file keeps the players' controllers; only bindings and settings go.
        file.erase_prefix(platform::kBindPrefix);
        file.erase_prefix(platform::kTuningPrefix);

        // Each player's own keys go too.
        for (int p = 0; p < platform::kPlayers; ++p) {
            file.erase_prefix(platform::player_prefix(p));
        }

        done = write(scope);
    }

    compile();

    return done;
}

void Store::remember(const std::vector<platform::Device>& devices) {
    // With no folder or no controllers, there is nothing to remember.
    if (m_dir.empty() || devices.empty()) {
        return;
    }

    const fs::path path = m_dir / "devices.ini";
    platform::ControlsFile file = platform::ControlsFile::parse(read_text(path));
    bool changed = false;

    // A controller seen before under the same name needs no write.
    for (const platform::Device& d : devices) {
        // A new controller, or a renamed one, is written.
        if (file.get(d.id) != d.name) {
            file.set(d.id, d.name);
            changed = true;
        }
    }

    // Nothing new, or another build's newer file: leave the file as it is.
    if (!changed || file.read_only()) {
        return;
    }

    std::error_code error;

    fs::create_directories(m_dir, error);
    fs::path fresh = path;

    fresh += ".new";
    // The stream closes at the end of this scope, before the rename.
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << file.text();
    }
    fs::rename(fresh, path, error);
}

bool Store::reset_player(Scope scope, int player) {
    platform::ControlsFile& file = file_of(scope);

    // A newer build's file, or a player with no own keys, leaves nothing to write.
    if (file.read_only() || file.erase_prefix(platform::player_prefix(player)) == 0) {
        return false;
    }

    const bool written = write(scope);

    compile();

    return written;
}

int Store::adopt(const platform::BindingValues& old) {
    // Another build's newer file is never written.
    if (m_game.read_only()) {
        return 0;
    }

    int moved = 0;

    // Only bind_* keys move, and only those the game's file does not set already.
    for (const auto& [key, value] : old) {
        // The game's own value wins over the old settings file's.
        if (key.starts_with(platform::kBindPrefix) && !m_game.get(key)) {
            m_game.set(key, value);
            ++moved;
        }
    }

    // Write and apply only when something moved.
    if (moved > 0) {
        write(Scope::Game);
        compile();
    }

    return moved;
}

}  // namespace openrac::controls
