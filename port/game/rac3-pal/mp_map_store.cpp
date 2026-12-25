// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The store of custom online maps (host/mp_map_store.h). A map is known by its SHA-256 alone: that is
// its file's name too, so no text from a server ever reaches a path. The server is a stranger. The
// file is read whole, its digest compared, and then checked by assets/online_map before any of it
// is used. A map holds data only: numbers, points and pictures.

#include "game/rac3-pal/host/mp_map_store.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "assets/online_map/map_collision.h"
#include "assets/online_map/map_file.h"
#include "assets/online_map/map_gameplay.h"
#include "assets/online_map/map_scene.h"
#include "common/c_boundary.h"
#include "common/joining_thread.h"
#include "common/log.h"
#include "common/staged_file.h"
#include "game/common/program/options.h"
#include "game/common/program/program.h"
#include "openrac/game_host.h"
#include "openrac/transport.h"

namespace openrac::game::rac3 {
namespace {

namespace fs = std::filesystem;
namespace online_map = assets::online_map;

using assets::u32;
using assets::u8;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

// The most the player's folder of downloaded maps may hold; the oldest go first.
constexpr std::uintmax_t kFolderLimit = std::uintmax_t{1} << 30;

// Packet 32 on the wire (docs/MP_PROTOCOL.md, "Custom maps").
constexpr u8 kPacket = 32;
constexpr u8 kGet = 4;
constexpr u8 kData = 5;
constexpr u8 kRefused = 6;

// The server's reasons to refuse.
constexpr u8 kNoSuchMap = 2;
constexpr u8 kTooFast = 4;

// A frame: its size in four bytes, the packet and what it is, then its body.
constexpr std::size_t kLengthBytes = 4;
constexpr std::size_t kKindBytes = 2;
constexpr std::size_t kOffsetBytes = 4;
constexpr std::size_t kLargestPart = 32'768;

constexpr int kConnectMs = 3000;

// How long the server may stay silent, how long to wait between two tries, and between two looks at
// a quiet connection.
constexpr seconds kSilence{15};
constexpr seconds kRetry{3};
constexpr milliseconds kNap{2};

// Tries in a row without a new byte before the map counts as failed. It is tried on after that too,
// more slowly.
constexpr int kTriesToFail = 5;
constexpr seconds kFailedRetry{15};

// How often a whole file may turn out not to be the one the server named. Then it is not tried on.
constexpr int kWrongFiles = 3;

// How old the scene of a game that did not end well must be before another game removes it.
constexpr std::chrono::hours kOldScene{24};

static_assert(RAC3_MAP_MOST_BYTES == online_map::kLargestFile);

// Returns `digest` as the 64 letters the map's files are named by.
std::string name_of(const assets::disc::Sha256Digest& digest) {
    std::string out;

    for (const u8 byte : digest) {
        out += std::format("{:02x}", byte);
    }

    return out;
}

// Appends `value` to `out`, highest byte first.
void put32(std::vector<u8>& out, u32 value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<u8>(value >> shift));
    }
}

// Reads the number at `at`, highest byte first.
u32 read32(const u8* at) {
    return u32{at[0]} << 24 | u32{at[1]} << 16 | u32{at[2]} << 8 | u32{at[3]};
}

// The player's folder of custom maps.
fs::path folder() {
    return program::data_home() / "custom-maps";
}

// Returns a new name for this game's own folder of scenes. Two games can run at once.
fs::path new_scene_folder() {
    std::random_device device;

    return folder() / "scenes" / std::format("{:08x}{:08x}", device(), device());
}

// Removes the scenes that games which did not end well left behind.
void remove_old_scenes() {
    const fs::file_time_type now = fs::file_time_type::clock::now();
    std::error_code ignored;

    for (const fs::directory_entry& entry : fs::directory_iterator(folder() / "scenes", ignored)) {
        const fs::file_time_type made = entry.last_write_time(ignored);

        // Another running game may use a newer one.
        if (!ignored && now - made > kOldScene) {
            fs::remove_all(entry.path(), ignored);
        }
    }
}

// Where the extractor put the disc's level `level`.
fs::path level_folder(int level) {
    const fs::path levels = program::g_options.levels.empty()
                                ? program::default_levels(program::g_options.data)
                                : program::levels_or_flat(program::g_options.levels);

    return levels / std::format("level_{:02d}", level);
}

// Reads the file `path` when it is exactly `size` bytes; empty otherwise.
std::vector<u8> read_exactly(const fs::path& path, u32 size) {
    std::error_code ignored;

    // Missing, or cut short.
    if (fs::file_size(path, ignored) != size || ignored) {
        return {};
    }

    std::ifstream file(path, std::ios::binary);
    std::vector<u8> out(size);

    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the stream reads char
    file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));

    return file ? out : std::vector<u8>{};
}

// Removes the oldest maps of the folder until it holds no more than its limit. `keep` stays.
void trim_folder(const fs::path& keep) {
    struct Kept {
        fs::path path;
        std::uintmax_t size = 0;
        fs::file_time_type used;
    };

    std::vector<Kept> maps;
    std::uintmax_t total = 0;
    std::error_code ignored;

    for (const fs::directory_entry& entry : fs::directory_iterator(folder(), ignored)) {
        // Only the maps; a folder in it is a map's scene.
        if (entry.is_regular_file(ignored) && entry.path().extension() == ".openrac-map") {
            maps.push_back(
                {entry.path(), entry.file_size(ignored), entry.last_write_time(ignored)}
            );
            total += maps.back().size;
        }
    }

    std::sort(maps.begin(), maps.end(), [](const Kept& a, const Kept& b) {
        return a.used < b.used;
    });

    for (const Kept& map : maps) {
        // Small enough.
        if (total <= kFolderLimit) {
            break;
        }

        if (map.path != keep && fs::remove(map.path, ignored)) {
            total -= map.size;
        }
    }
}

// The map being made ready, on a thread of its own.
class Job {
public:
    // Keeps the map of `offer`, to be made ready after start(). Its scene goes into `scenes`.
    Job(const rac3_map_offer& offer, fs::path scenes)
        : m_size(offer.size),
          m_base(offer.base),
          m_scenes(std::move(scenes)),
          m_offer(offer) {
        std::memcpy(m_digest.data(), offer.digest, m_digest.size());
    }

    // Stops the download. Waits for its thread, which looks up every few milliseconds, or after the
    // time a connection may take.
    ~Job() { m_stop = true; }

    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    Job(Job&&) = delete;
    Job& operator=(Job&&) = delete;

    // Starts getting the map ready, once.
    void start() {
        // A second call finds the thread at work, or through.
        if (!m_started) {
            m_started = true;
            m_thread = JoiningThread([this] { run(); });
        }
    }

    // Asks the thread to stop, without waiting.
    void stop() { m_stop = true; }

    // Returns whether no thread is at work.
    [[nodiscard]] bool ended() const { return !m_started || m_ended; }

    // Returns whether this is the map with `digest`.
    [[nodiscard]] bool is(const uint8_t* digest) const {
        return std::equal(m_digest.begin(), m_digest.end(), digest);
    }

    // Takes a newer server or ticket for the same map. Its size and base stay as they were: they
    // have been checked.
    void renew(const rac3_map_offer& offer) {
        const std::lock_guard lock(m_mutex);

        m_offer = offer;
    }

    // Returns the state the protocol sends.
    [[nodiscard]] int state() const { return m_state; }

    // Returns the disc's map it stands on.
    [[nodiscard]] int base() const { return m_base; }

    // Returns the map's SHA-256.
    [[nodiscard]] const assets::disc::Sha256Digest& digest() const { return m_digest; }

    // Returns the checked map. Only after the state says it is ready.
    [[nodiscard]] const online_map::MapFile& map() const { return *m_map; }

    // Returns the folder with the map's level folder in it, empty when it has none. Only after the
    // state says it is ready.
    [[nodiscard]] const fs::path& scene() const { return m_scene; }

private:
    // The thread: gets the file, checks it and builds its scene.
    void run() {
        // A full disk or no memory ends the job, not the game.
        try {
            m_state = make_ready() ? RAC3_MAP_READY : RAC3_MAP_FAILED;
        } catch (const std::exception& error) {
            log::warn("rac3: custom map: {}", error.what());
            m_state = RAC3_MAP_FAILED;
        }

        m_ended = true;
    }

    // Returns whether the map is ready to be played.
    bool make_ready() {
        const fs::path path = folder() / (name_of(m_digest) + ".openrac-map");
        std::vector<u8> bytes = read_exactly(path, m_size);

        // Not there, or damaged on the disk: from the server.
        if (bytes.empty() || assets::disc::sha256(bytes) != m_digest) {
            bytes = download();

            // Stopped, or not the file the server named.
            if (bytes.empty()) {
                return false;
            }

            save(path, bytes);
        }

        // Another map is wanted by now, which waits for this thread.
        if (m_stop) {
            return false;
        }

        std::error_code ignored;

        // The folder drops the maps not played for the longest time.
        fs::last_write_time(path, fs::file_time_type::clock::now(), ignored);

        return open(bytes);
    }

    // Keeps the downloaded map. The game can play it without that, so a full disk is no failure.
    static void save(const fs::path& path, const std::vector<u8>& bytes) {
        Result<StagedFile> staged = StagedFile::create(path);

        if (!staged.has_value()) {
            log::warn("rac3: custom map not kept: {}", staged.error().message);
            return;
        }

        std::ofstream file(staged->path(), std::ios::binary);

        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the stream writes char
        file.write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        );
        file.close();

        // Written in full, or not at all.
        if (!file || !staged->publish().has_value()) {
            log::warn("rac3: custom map not kept: the disk may be full");
            return;
        }

        trim_folder(path);
    }

    // Checks the map in `bytes` and builds its scene. Returns whether the game can play it.
    bool open(const std::vector<u8>& bytes) {
        Result<online_map::MapFile> map = online_map::read_map(bytes);

        // The file is what the server named, but no map.
        if (!map.has_value()) {
            log::warn("rac3: custom map refused: {}", map.error().message);
            return false;
        }

        // The lobby showed another one.
        if (map->base != m_base) {
            log::warn("rac3: custom map refused: the server named another base map");
            return false;
        }

        m_map = std::move(*map);

        return !m_stop && build_scene();
    }

    // Writes the map's level folder. Returns false when the ground does not fit the player's disc.
    bool build_scene() {
        const fs::path level = level_folder(m_base);
        std::error_code ignored;

        // The last map's is not needed any more.
        fs::remove_all(m_scenes, ignored);
        remove_old_scenes();

        // No change to see, or a game without the drawn levels, which shows no world at all.
        if (!online_map::has_scene(*m_map) || !fs::is_directory(level, ignored)) {
            return true;
        }

        const fs::path scene = m_scenes / name_of(m_digest).substr(0, 16);

        const Result<void> written =
            online_map::write_scene(*m_map, level, scene / level.filename());

        if (!written.has_value()) {
            log::warn("rac3: custom map refused: {}", written.error().message);
            return false;
        }

        m_scene = scene;

        return true;
    }

    // Returns the whole file from the server, or nothing when stopped or refused for good.
    std::vector<u8> download() {
        std::vector<u8> bytes;
        int tries = 0;
        int wrong_files = 0;

        // A size no map has: the server is wrong, or worse.
        if (m_size == 0 || m_size > online_map::kLargestFile) {
            return {};
        }

        while (!m_stop) {
            const std::size_t before = bytes.size();
            const u8 refusal = receive(bytes);

            // All there: it has to be the file the server named.
            if (bytes.size() == m_size) {
                if (assets::disc::sha256(bytes) == m_digest) {
                    return bytes;
                }

                log::warn("rac3: custom map: the file is not the one the server named");
                bytes.clear();
                tries = kTriesToFail;

                // The server would send the same again for ever.
                if (++wrong_files == kWrongFiles) {
                    return {};
                }
            }

            // Waiting does not bring these back.
            if (refusal == kNoSuchMap) {
                log::warn("rac3: custom map: the server has it no more");
                return {};
            }

            tries = bytes.size() > before ? 0 : tries + 1;

            // The others see that this player is stuck. The game goes on trying.
            if (tries >= kTriesToFail) {
                m_state = RAC3_MAP_FAILED;
            }

            wait(tries >= kTriesToFail || refusal == kTooFast ? kFailedRetry : kRetry);
        }

        return {};
    }

    // Waits for `time`, or until stopped.
    void wait(seconds time) const {
        const Clock::time_point until = Clock::now() + time;

        while (!m_stop && Clock::now() < until) {
            std::this_thread::sleep_for(milliseconds{20});
        }
    }

    // One connection: asks for the file from the end of `bytes` on and adds what comes. Returns the
    // server's reason when it refuses, else 0.
    u8 receive(std::vector<u8>& bytes) {
        rac3_map_offer offer;

        {
            const std::lock_guard lock(m_mutex);

            offer = m_offer;
        }

        openrac_ticket* ticket = nullptr;
        const std::string port = std::to_string(offer.port);

        const std::unique_ptr<openrac_transport, decltype(&openrac_transport_close)> stream(
            openrac_transport_connect(offer.host, port.c_str(), kConnectMs, nullptr, &ticket),
            &openrac_transport_close
        );

        // Nobody there.
        if (stream == nullptr) {
            return 0;
        }

        openrac_transport_expect_key(stream.get(), offer.key);

        const u8 refusal = send_request(stream.get(), offer, static_cast<u32>(bytes.size()))
                               ? read_file(stream.get(), bytes)
                               : 0;

        openrac_transport_forget(&ticket);

        return refusal;
    }

    // Asks for the map from `offset` on. Returns whether the whole question went out.
    bool send_request(openrac_transport* stream, const rac3_map_offer& offer, u32 offset) const {
        std::vector<u8> frame;

        put32(
            frame,
            static_cast<u32>(kKindBytes + sizeof offer.ticket + sizeof offer.digest + kOffsetBytes)
        );
        frame.push_back(kPacket);
        frame.push_back(kGet);
        frame.insert(frame.end(), std::begin(offer.ticket), std::end(offer.ticket));
        frame.insert(frame.end(), std::begin(offer.digest), std::end(offer.digest));
        put32(frame, offset);

        const Clock::time_point until = Clock::now() + kSilence;
        std::size_t sent = 0;

        while (sent < frame.size() && !m_stop && Clock::now() < until) {
            const int count =
                openrac_transport_write(stream, frame.data() + sent, frame.size() - sent);

            // Closed, or another server's key.
            if (count == 0) {
                return false;
            }

            // Not ready yet: the handshake is still going on.
            if (count < 0) {
                std::this_thread::sleep_for(kNap);
                continue;
            }

            sent += static_cast<std::size_t>(count);
        }

        return sent == frame.size();
    }

    // Reads exactly `size` bytes to `out`. Returns false when the server closes or stays silent.
    bool read_bytes(openrac_transport* stream, u8* out, std::size_t size) const {
        Clock::time_point until = Clock::now() + kSilence;
        std::size_t have = 0;

        while (have < size) {
            // Stopped, or silent for too long.
            if (m_stop || Clock::now() >= until) {
                return false;
            }

            const int count = openrac_transport_read(stream, out + have, size - have);

            // Closed.
            if (count == 0) {
                return false;
            }

            // Nothing yet.
            if (count < 0) {
                std::this_thread::sleep_for(kNap);
                continue;
            }

            have += static_cast<std::size_t>(count);
            until = Clock::now() + kSilence;
        }

        return true;
    }

    // Adds the parts the server sends to `bytes` until the file is whole or the connection ends.
    // Returns the server's reason when it refuses, else 0.
    u8 read_file(openrac_transport* stream, std::vector<u8>& bytes) {
        std::array<u8, kKindBytes + kOffsetBytes + kLargestPart> frame{};

        while (bytes.size() < m_size) {
            std::array<u8, kLengthBytes> length{};

            if (!read_bytes(stream, length.data(), length.size())) {
                return 0;
            }

            const std::size_t size = read32(length.data());

            // No frame of this download is so small or so large.
            if (size <= kKindBytes || size > frame.size() || !read_bytes(stream, frame.data(), size)
                || frame[0] != kPacket) {
                return 0;
            }

            if (frame[1] == kRefused) {
                return frame[kKindBytes];
            }

            constexpr std::size_t kHead = kKindBytes + kOffsetBytes;

            // Only the very next bytes, and never more than the map has.
            if (frame[1] != kData || size <= kHead
                || read32(frame.data() + kKindBytes) != bytes.size()
                || size - kHead > m_size - bytes.size()) {
                return 0;
            }

            bytes.insert(
                bytes.end(),
                frame.begin() + kHead,
                frame.begin() + static_cast<std::ptrdiff_t>(size)
            );
            m_state = static_cast<int>(bytes.size() * std::uint64_t{100} / m_size);
        }

        return 0;
    }

    std::mutex m_mutex;                        // Guards m_offer's server and ticket.
    const u32 m_size;                          // The file's, in bytes.
    const int m_base;                          // The disc's map it stands on.
    const fs::path m_scenes;                   // This game's folder of scenes.
    rac3_map_offer m_offer;                    // Whom to ask for it.
    bool m_started = false;                    // Used by the owner only.
    assets::disc::Sha256Digest m_digest{};     // Of the file.
    std::atomic<int> m_state = 0;              // What the protocol sends.
    std::atomic<bool> m_stop = false;          // The owner wants no more of it.
    std::atomic<bool> m_ended = false;         // The thread is through.
    std::optional<online_map::MapFile> m_map;  // Written before m_state says it is ready.
    fs::path m_scene;                          // As m_map.
    JoiningThread m_thread;                    // Last, so it ends before what it uses goes.
};

// The parts of a map that go into game memory, as the players compare them.
constexpr u8 kGameplayIn = 1;
constexpr u8 kGroundIn = 2;

// Everything the store holds. Used on the game thread only.
struct Store {
    Store() = default;

    // Removes this game's scene, after its thread has ended.
    ~Store() {
        std::error_code ignored;

        wanted.reset();
        dropped.reset();

        // Empty when no map was ever wanted.
        if (!scenes.empty()) {
            fs::remove_all(scenes, ignored);
        }
    }

    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    Store(Store&&) = delete;
    Store& operator=(Store&&) = delete;

    fs::path scenes;               // This game's folder of scenes, named with the first map.
    std::unique_ptr<Job> wanted;   // The room's map.
    std::unique_ptr<Job> dropped;  // Stopped, but not through yet. The wanted one waits for it.
    bool on = false;               // The wanted map is over the loaded level.
    u8 parts = 0;                  // Which parts of it went in.
    u32 serial = 0;                // How many maps were wanted so far.
};

// Returns the one store. The C functions below carry no state of their own.
Store& store() {
    static Store one;

    return one;
}

// Takes the map off the level and stops getting it ready.
void drop_wanted() {
    Store& all = store();

    all.on = false;
    openrac_game_set_scene_dir(nullptr);

    // Its thread may still wait for a connection; the game does not.
    if (all.wanted != nullptr) {
        all.wanted->stop();

        // One that has not started can go at once, so there is never more than one to wait for.
        if (all.wanted->ended()) {
            all.wanted.reset();
        } else {
            all.dropped = std::move(all.wanted);
        }
    }
}

// Starts the wanted map as soon as no thread is at work on another one. A server that keeps
// changing the room's map costs one thread, no more.
void start_wanted() {
    Store& all = store();

    if (all.dropped != nullptr && !all.dropped->ended()) {
        return;
    }

    all.dropped.reset();
    all.wanted->start();
}

// Puts the map on for level `level`, or takes it off. Returns whether it is on.
bool enter(int level) {
    Store& all = store();
    const Job* job = all.wanted.get();

    all.parts = 0;
    all.on = job != nullptr && job->state() == RAC3_MAP_READY && job->base() == level;
    openrac_game_set_scene_dir(
        all.on && !job->scene().empty() ? job->scene().string().c_str() : nullptr
    );

    if (all.on) {
        log::info("rac3: custom map \"{}\" on level {}", job->map().name, level);
    }

    return all.on;
}

// Puts the map into gameplay data (rac3_map_store_gameplay).
void change_gameplay(uint8_t* file, std::size_t size, std::size_t room) {
    Store& all = store();

    if (!all.on) {
        return;
    }

    const Result<std::vector<u8>> made =
        online_map::apply_gameplay(all.wanted->map(), assets::ByteView(file, size));

    // Every player's game refuses it alike: the match goes on with the disc's objects.
    if (!made.has_value() || made->size() > room) {
        log::warn(
            "rac3: custom map: its objects stay out: {}",
            made.has_value() ? "no room for them" : made.error().message
        );
        return;
    }

    std::copy(made->begin(), made->end(), file);
    all.parts |= kGameplayIn;
}

// Level data in game memory, as the game unpacked it.
struct LevelParts {
    const uint8_t* header = nullptr;  // Its list of parts, 48 words.
    assets::ByteView level;
};

// Writes the map's solid ground (rac3_map_store_ground).
std::size_t make_ground(LevelParts parts, std::span<u8> out) {
    // The word of the header that says where the ground starts.
    constexpr std::size_t kGroundWord = 5;

    Store& all = store();

    // The disc's own ground stays.
    if (!all.on || !all.wanted->map().collision.has_value()) {
        return 0;
    }

    // Before the work: the match is loading.
    if (all.wanted->map().collision->size > out.size()) {
        log::warn("rac3: custom map: its solid ground stays out: no room for it");
        return 0;
    }

    std::array<u32, 48> starts{};

    std::memcpy(starts.data(), parts.header, sizeof starts);

    const Result<assets::ByteView> base =
        online_map::find_collision(parts.level, starts[kGroundWord], starts);
    const Result<std::vector<u8>> made =
        base.has_value() ? online_map::rebuild_collision(*all.wanted->map().collision, *base)
                         : Result<std::vector<u8>>(unexpected(base.error()));

    // As for the objects.
    if (!made.has_value()) {
        log::warn("rac3: custom map: its solid ground stays out: {}", made.error().message);
        return 0;
    }

    std::ranges::copy(*made, out.begin());
    all.parts |= kGroundIn;

    return made->size();
}

// Copies a menu picture (rac3_map_store_picture).
bool copy_picture(bool plan, uint8_t* bytes) {
    // A colour's fourth byte is how solid it is: 255 in the file, 128 on the console.
    constexpr std::size_t kColourBytes = 4;

    const Job* job = store().wanted.get();

    if (job == nullptr || job->state() != RAC3_MAP_READY) {
        return false;
    }

    const std::optional<online_map::MenuPicture>& picture =
        plan ? job->map().plan : job->map().photo;

    if (!picture.has_value()) {
        return false;
    }

    uint8_t* pixels = std::ranges::copy(picture->palette, bytes).out;

    for (std::size_t n = kColourBytes - 1; n < picture->palette.size(); n += kColourBytes) {
        bytes[n] = static_cast<uint8_t>((bytes[n] + 1) / 2);
    }

    std::ranges::copy(picture->pixels, pixels);

    return true;
}

}  // namespace
}  // namespace openrac::game::rac3

namespace rac3 = openrac::game::rac3;
namespace c_boundary = openrac::c_boundary;

extern "C" {

void rac3_map_store_want(const rac3_map_offer* offer) {
    c_boundary::call("custom maps", 0, [&] {
        rac3::Store& all = rac3::store();

        // The same map: only where it comes from can be new.
        if (all.wanted != nullptr && all.wanted->is(offer->digest)) {
            all.wanted->renew(*offer);
        } else {
            rac3::drop_wanted();

            if (all.scenes.empty()) {
                all.scenes = rac3::new_scene_folder();
            }

            all.wanted = std::make_unique<rac3::Job>(*offer, all.scenes);
            ++all.serial;
        }

        rac3::start_wanted();

        return 1;
    });
}

void rac3_map_store_forget(void) {
    c_boundary::call("custom maps", 0, [] {
        rac3::drop_wanted();
        return 1;
    });
}

int rac3_map_store_state(void) {
    const rac3::Job* job = rac3::store().wanted.get();

    return job != nullptr ? job->state() : 0;
}

int rac3_map_store_enter(int level) {
    return c_boundary::call("custom maps", 0, [&] { return rac3::enter(level) ? 1 : 0; });
}

void rac3_map_store_gameplay(uint8_t* file, size_t size, size_t room) {
    c_boundary::call("custom maps", 0, [&] {
        rac3::change_gameplay(file, size, room);
        return 1;
    });
}

size_t rac3_map_store_ground(
    const uint8_t* header, const uint8_t* level, size_t size, uint8_t* ground, size_t room
) {
    return c_boundary::call("custom maps", std::size_t{0}, [&] {
        return rac3::make_ground({header, openrac::assets::ByteView(level, size)}, {ground, room});
    });
}

int rac3_map_store_proof(uint8_t proof[RAC3_MAP_PROOF]) {
    const rac3::Store& all = rac3::store();

    // The disc's own map.
    if (!all.on) {
        return 0;
    }

    std::copy(all.wanted->digest().begin(), all.wanted->digest().end(), proof);
    proof[RAC3_MAP_PROOF - 1] = all.parts;

    return 1;
}

uint32_t rac3_map_store_serial(void) {
    const rac3::Store& all = rac3::store();

    return all.wanted != nullptr && all.wanted->state() == RAC3_MAP_READY ? all.serial : 0;
}

int rac3_map_store_picture(int plan, uint8_t* bytes) {
    return c_boundary::call("custom maps", 0, [&] {
        return rac3::copy_picture(plan != 0, bytes) ? 1 : 0;
    });
}

}  // extern "C"
