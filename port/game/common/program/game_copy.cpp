// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Copies of the running game (openrac/game_copy.h). A copy is this same program with this same data
// folder, started without a window. It gets none of this process's OPENRAC_ variables, so a script
// or a launcher's pipe meant for the player's game never reaches it.

#include "openrac/game_copy.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "common/c_boundary.h"
#include "common/log.h"
#include "openrac/sound_engine.h"
#include "program/program.h"

#ifdef OPENRAC_FRONTEND
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_process.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_stdinc.h>
#endif

#if defined(__linux__) || defined(__APPLE__)
#include <sys/resource.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

int (*openrac_game_driven_pad)(int port, uint16_t* buttons, uint8_t analog[4]) = nullptr;
int openrac_game_runs_ahead = 0;
int openrac_game_naps = 0;
int openrac_game_unseen = 0;

namespace openrac::program {
namespace {

// A message's size goes in front of it, the low byte first.
constexpr std::size_t kSizeBytes = 2;

using Message = std::vector<std::uint8_t>;

// Cuts a stream of bytes back into the messages it was made of.
class Messages {
public:
    // Adds what the pipe gave and keeps every message that is complete.
    void add(std::span<const std::uint8_t> bytes) {
        open_.insert(open_.end(), bytes.begin(), bytes.end());

        std::size_t at = 0;

        // Each message that has come whole is taken out.
        while (open_.size() - at >= kSizeBytes) {
            const std::size_t size = open_[at] | static_cast<std::size_t>(open_[at + 1]) << 8;

            // The rest is still on its way.
            if (open_.size() - at - kSizeBytes < size) {
                break;
            }

            const auto from = open_.begin() + static_cast<std::ptrdiff_t>(at + kSizeBytes);

            whole_.emplace_back(from, from + static_cast<std::ptrdiff_t>(size));
            at += kSizeBytes + size;
        }

        open_.erase(open_.begin(), open_.begin() + static_cast<std::ptrdiff_t>(at));
    }

    // Moves the oldest message to `out`. Returns its size, or 0 when there is none.
    std::size_t take(void* out) {
        // One over the limit comes only from a broken stream.
        while (!whole_.empty() && whole_.front().size() > OPENRAC_GAME_COPY_MESSAGE) {
            whole_.pop_front();
        }

        // Nothing has come.
        if (whole_.empty()) {
            return 0;
        }

        const Message message = std::move(whole_.front());

        whole_.pop_front();
        std::memcpy(out, message.data(), message.size());

        return message.size();
    }

private:
    Message open_;
    std::deque<Message> whole_;
};

// Returns the message with its size in front, or nothing when it is too long.
Message framed(const void* message, std::size_t size) {
    // The other side would throw it away.
    if (size == 0 || size > OPENRAC_GAME_COPY_MESSAGE) {
        return {};
    }

    const auto* bytes = static_cast<const std::uint8_t*>(message);
    Message out = {static_cast<std::uint8_t>(size), static_cast<std::uint8_t>(size >> 8)};

    out.insert(out.end(), bytes, bytes + size);

    return out;
}

// What a copy hears from the game that started it. The thread that reads never ends.
struct Heard {
    std::mutex mutex;
    Messages messages;
};

Heard& heard() {
    static Heard* const all = std::make_unique<Heard>().release();

    return *all;
}

// Where a copy tells: its standard output, which nothing else may write to any more.
std::FILE* g_told = nullptr;

// Takes the standard output over for messages, and sends what the game prints nowhere.
void take_output() {
#if defined(_WIN32)
    constexpr const char* kNowhere = "NUL";
    const int pipe = _dup(_fileno(stdout));

    _setmode(pipe, _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
    g_told = _fdopen(pipe, "wb");
#else
    constexpr const char* kNowhere = "/dev/null";

    g_told = fdopen(dup(fileno(stdout)), "wb");
#endif

    // The C streams' own way to change where they go keeps the number of the file.
    if (std::freopen(kNowhere, "w", stdout) == nullptr) {
        log::warn("this copy of the game keeps its output open");
    }
}

// Reads what the starting game sends, until that game is gone.
void listen() {
    std::array<std::uint8_t, OPENRAC_GAME_COPY_MESSAGE> bytes{};

    // Until the game that started this one closes the pipe.
    while (true) {
#if defined(_WIN32)
        const int count = _read(_fileno(stdin), bytes.data(), static_cast<unsigned>(bytes.size()));
#else
        const ssize_t count = read(fileno(stdin), bytes.data(), bytes.size());
#endif

        // Closed: there is nobody left to play for.
        if (count <= 0) {
            std::_Exit(0);
        }

        const std::scoped_lock lock(heard().mutex);

        heard().messages.add({bytes.data(), static_cast<std::size_t>(count)});
    }
}

#if defined(OPENRAC_FRONTEND) && !defined(__ANDROID__)

// Returns this program's own file, or an empty path when the system does not tell it.
fs::path own_program() {
#if defined(_WIN32)
    // Longer than any path the launcher installs to; a longer one counts as unknown.
    std::array<wchar_t, 4096> path{};
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));

    return length > 0 && length < path.size() ? fs::path(path.data()) : fs::path();
#elif defined(__APPLE__)
    // Longer than any path the launcher installs to; a longer one counts as unknown.
    std::array<char, 4096> path{};
    auto size = static_cast<std::uint32_t>(path.size());

    return _NSGetExecutablePath(path.data(), &size) == 0 ? fs::path(path.data()) : fs::path();
#else
    std::error_code error;

    return fs::read_symlink("/proc/self/exe", error);
#endif
}

// Returns `path` as the UTF-8 text SDL takes on every system.
std::string utf8(const fs::path& path) {
    const std::u8string text = path.u8string();

    return {text.begin(), text.end()};
}

// Frees an environment SDL made.
struct EnvironmentDeleter {
    void operator()(SDL_Environment* environment) const { SDL_DestroyEnvironment(environment); }
};

using Environment = std::unique_ptr<SDL_Environment, EnvironmentDeleter>;

// Returns this process's environment without its OPENRAC_ variables and with `variables`, or null
// when SDL has no memory for it.
Environment copy_environment(const char* const* variables) {
    Environment environment(SDL_CreateEnvironment(true));

    // The system refused the copy of the variables.
    if (!environment) {
        return nullptr;
    }

    char** names = SDL_GetEnvironmentVariables(environment.get());

    // What this game was started with is not for its copies.
    for (char** at = names; at != nullptr && *at != nullptr; ++at) {
        const std::string_view entry = *at;

        // Only the port's own variables go; the system's stay.
        if (entry.starts_with("OPENRAC_")) {
            const std::string name(entry.substr(0, entry.find('=')));

            SDL_UnsetEnvironmentVariable(environment.get(), name.c_str());
        }
    }

    SDL_free(names);

    // The caller's list ends with a null.
    for (const char* const* at = variables; *at != nullptr; ++at) {
        const std::string_view entry = *at;
        const std::size_t equals = entry.find('=');

        // A text with no value names nothing to set.
        if (equals == std::string_view::npos) {
            continue;
        }

        SDL_SetEnvironmentVariable(
            environment.get(),
            std::string(entry.substr(0, equals)).c_str(),
            std::string(entry.substr(equals + 1)).c_str(),
            true
        );
    }

    return environment;
}

// Starts this program again on this run's data folder. Returns null and logs why when it cannot.
SDL_Process* start_process(const char* const* variables) {
    const std::string program = utf8(own_program());

    // Without its own file there is nothing to start.
    if (program.empty()) {
        log::warn("a copy of the game cannot start: the program's file is not known");
        return nullptr;
    }

    const std::string data = utf8(fs::absolute(g_options.data));
    // An empty card of its own: online play asks for one, and the player's saves are not touched.
    std::error_code error;
    const fs::path card_folder = fs::temp_directory_path(error) / "openrac-copies" / "card";

    fs::create_directories(card_folder, error);

    // With no card the game stays in its menus.
    if (error) {
        log::warn("a copy of the game has no folder for its card: {}", error.message());
        return nullptr;
    }

    const std::string card = utf8(card_folder);
    const std::array<const char*, 8> arguments =
        {program.c_str(),
         "--data",
         data.c_str(),
         "--cards",
         card.c_str(),
         "--no-mods",
         "--skip-movies",
         nullptr};
    const Environment environment = copy_environment(variables);
    const SDL_PropertiesID properties = SDL_CreateProperties();

    SDL_SetPointerProperty(
        properties,
        SDL_PROP_PROCESS_CREATE_ARGS_POINTER,
        static_cast<void*>(const_cast<char**>(arguments.data()))
    );
    SDL_SetPointerProperty(
        properties, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, environment.get()
    );
    // The pipes carry the messages. They close when this program ends, however it ends, and the
    // copy ends with them.
    SDL_SetNumberProperty(properties, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(properties, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    // Its warnings go to this game's log, where a player's report has them.
    SDL_SetNumberProperty(
        properties, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_INHERITED
    );

    SDL_Process* process = environment ? SDL_CreateProcessWithProperties(properties) : nullptr;

    // The caller goes on without the copy, and the log says why.
    if (process == nullptr) {
        log::warn("a copy of the game cannot start: {}", SDL_GetError());
    }

    SDL_DestroyProperties(properties);

    return process;
}

#endif

}  // namespace
}  // namespace openrac::program

// The process behind the opaque handle.
struct openrac_game_copy {
#ifdef OPENRAC_FRONTEND
    SDL_Process* process = nullptr;  // Never null while the handle lives.
#endif
    openrac::program::Messages received;
    openrac::program::Message unsent;  // The end of a message the pipe had no room for.
};

int openrac_game_copy_possible(void) {
#if defined(OPENRAC_FRONTEND) && !defined(__ANDROID__)
    return 1;
#else
    return 0;
#endif
}

openrac_game_copy* openrac_game_copy_start(const char* const* variables) {
    return openrac::c_boundary::call(
        "openrac_game_copy_start",
        static_cast<openrac_game_copy*>(nullptr),
        [&]() -> openrac_game_copy* {
#if defined(OPENRAC_FRONTEND) && !defined(__ANDROID__)
            SDL_Process* process = openrac::program::start_process(variables);

            if (process == nullptr) {
                return nullptr;
            }

            auto copy = std::make_unique<openrac_game_copy>();

            copy->process = process;

            // The C caller owns it from here, until openrac_game_copy_stop.
            return copy.release();
#else
            (void)variables;
            return nullptr;
#endif
        }
    );
}

void openrac_game_copy_settle(void) {
    openrac_game_naps = 1;
    openrac_game_unseen = 1;
    openrac_sound_silent();

    // Below the player's own programs, so that the system runs a copy where it takes nothing from
    // the game with the picture.
#if defined(_WIN32)
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#elif defined(__linux__) || defined(__APPLE__)
    // Half of the way down to the lowest priority, 19.
    static constexpr int kNice = 10;

    setpriority(PRIO_PROCESS, 0, kNice);
#endif

    openrac::program::take_output();
    std::thread(openrac::program::listen).detach();
}

void openrac_game_copy_send(openrac_game_copy* copy, const void* message, size_t size) {
#ifdef OPENRAC_FRONTEND
    SDL_IOStream* pipe = copy != nullptr ? SDL_GetProcessInput(copy->process) : nullptr;

    // Without a pipe there is nobody to tell.
    if (pipe == nullptr) {
        return;
    }

    auto& rest = copy->unsent;

    // A copy that reads too slowly misses whole messages, never a part of one.
    if (rest.empty()) {
        rest = openrac::program::framed(message, size);
    }

    const std::size_t written = SDL_WriteIO(pipe, rest.data(), rest.size());

    rest.erase(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(written));
#else
    (void)copy;
    (void)message;
    (void)size;
#endif
}

size_t openrac_game_copy_receive(openrac_game_copy* copy, void* out) {
#ifdef OPENRAC_FRONTEND

    // A place without a copy said nothing.
    if (copy == nullptr) {
        return 0;
    }

    const std::size_t next = copy->received.take(out);

    // A message that waits already comes before the pipe is read.
    if (next != 0) {
        return next;
    }

    std::array<std::uint8_t, OPENRAC_GAME_COPY_MESSAGE> bytes{};
    SDL_IOStream* pipe = SDL_GetProcessOutput(copy->process);
    const std::size_t count = pipe != nullptr ? SDL_ReadIO(pipe, bytes.data(), bytes.size()) : 0;

    copy->received.add({bytes.data(), count});

    return copy->received.take(out);
#else
    (void)copy;
    (void)out;
    return 0;
#endif
}

void openrac_game_copy_tell(const void* message, size_t size) {
    const openrac::program::Message bytes = openrac::program::framed(message, size);

    // Before the copy has settled there is nobody to tell.
    if (openrac::program::g_told != nullptr) {
        std::fwrite(bytes.data(), 1, bytes.size(), openrac::program::g_told);
        std::fflush(openrac::program::g_told);
    }
}

size_t openrac_game_copy_hear(void* out) {
    const std::scoped_lock lock(openrac::program::heard().mutex);

    return openrac::program::heard().messages.take(out);
}

int openrac_game_copy_runs(openrac_game_copy* copy) {
#ifdef OPENRAC_FRONTEND
    int code = 0;

    return copy != nullptr && !SDL_WaitProcess(copy->process, false, &code);
#else
    (void)copy;
    return 0;
#endif
}

void openrac_game_copy_stop(openrac_game_copy* copy) {
#ifdef OPENRAC_FRONTEND
    // Null is an empty place in the caller's list.
    if (copy == nullptr) {
        return;
    }

    // Killed rather than asked: a copy keeps nothing worth saving.
    if (openrac_game_copy_runs(copy)) {
        SDL_KillProcess(copy->process, true);
        // Waiting here leaves no zombie process behind on Linux and macOS.
        SDL_WaitProcess(copy->process, true, nullptr);
    }

    SDL_DestroyProcess(copy->process);
#endif
    const std::unique_ptr<openrac_game_copy> ended(copy);
}
