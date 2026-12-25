// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The texture packs' code (texture_pack.h): a pack's pictures found by the hash their names spell,
// ranked SVG, KTX2, then PNG, and read on a reader thread.

#include "polaris/assets/textures/texture_pack.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>

#include "common/joining_thread.h"
#include "common/json.h"
#include "common/log.h"
#include "polaris/assets/textures/texture_pack_internal.h"

namespace openrac::renderer::texture_pack {

namespace {

namespace fs = std::filesystem;

// Starts the reader thread, or has the one under way read again when it ends; the lock is held.
void start_reader(State& s);

constexpr std::uint64_t kMicrosecondsPerSecond = 1000000;
constexpr std::size_t kHashDigits = 16;  // a hash's name: 64 bits in hex

// The value of a lowercase hex digit, or -1 for any other character.
int hex_digit(char c) {
    // Digits first, then the letters a to f.
    if (c >= '0' && c <= '9') {
        return c - '0';
    }

    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// The hash a name spells, or nothing when it is not 16 lowercase hex digits.
std::optional<std::uint64_t> parse_hash(const std::string& stem) {
    // Any other length is some other file.
    if (stem.size() != kHashDigits) {
        return {};
    }

    std::uint64_t value = 0;

    // Read the name as lowercase hex digits.
    for (const char c : stem) {
        const int digit = hex_digit(c);

        // Any other character means the name is not a hash.
        if (digit < 0) {
            return {};
        }

        value = value << 4 | static_cast<std::uint64_t>(digit);
    }

    return value;
}

// A pack file's hash from its name, or nothing when it is not one.
std::optional<std::uint64_t> hash_of(const fs::path& file) {
    // Only PNGs are still pictures.
    if (file.extension() != ".png") {
        return {};
    }

    return parse_hash(file.stem().string());
}

// Where a still picture of a pack stands when a texture has several: an SVG first (made for the
// sharpest picture), then a KTX2, then a PNG (what a pack keeps for older versions of the port,
// which read only PNGs). Nothing for a file that is not a still picture.
std::optional<int> still_rank(const fs::path& file) {
    const fs::path extension = file.extension();

    // SVG ranks first.
    if (extension == ".svg") {
        return 0;
    }

    // KTX2 ranks second.
    if (extension == ".ktx2") {
        return 1;
    }

    // PNG ranks last.
    if (extension == ".png") {
        return 2;
    }

    return std::nullopt;
}

// The pack's still pictures under a folder, by hash, each texture's in the order they are tried.
std::unordered_map<std::uint64_t, std::vector<fs::path>> pictures_under(const fs::path& root) {
    std::unordered_map<std::uint64_t, std::vector<fs::path>> pictures;
    std::error_code e;

    // Collect every still picture under the pack, by the hash its name gives.
    for (const auto& entry : fs::recursive_directory_iterator(root, e)) {
        // Only regular files of a still picture's kind count.
        if (!entry.is_regular_file(e) || !still_rank(entry.path())) {
            continue;
        }

        // A file whose name is not a hash is not a replacement.
        if (const auto hash = parse_hash(entry.path().stem().string())) {
            pictures[*hash].push_back(entry.path());
        }
    }

    // Two of one kind: the first met wins, as before there were several kinds.
    for (auto& [hash, files] : pictures) {
        std::stable_sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
            return *still_rank(a) < *still_rank(b);
        });
    }

    return pictures;
}

// Whether the picture kept for `hash` is the one to use now; the lock is held. A KTX2 is kept in
// the block format the GPU had when it was read, and the game learns that format only once its
// window is open, after reading ahead has begun. A PNG or SVG has no blocks and suits any format.
bool kept_for_now(const State& s, std::uint64_t hash) {
    const auto kept = s.kept.find(hash);

    // Nothing is kept for this hash.
    if (kept == s.kept.end()) {
        return false;
    }

    // A picture kept in the GPU's current block format is the one to use.
    if (kept->second.blocks == s.block_format.load()) {
        return true;
    }

    const auto files = s.files.find(hash);

    return files != s.files.end() && !files->second.empty()
           && files->second.front().extension() != ".ktx2";
}

// A still picture of the pack for a texture of width x height, read by its kind.
std::optional<Picture> load_still(const Io& io, const fs::path& file, int width, int height) {
    const fs::path extension = file.extension();

    const auto plain = [](std::optional<Rgba8Image> image) -> std::optional<Picture> {
        // A loader that gave nothing gives no picture.
        if (!image) {
            return std::nullopt;
        }

        return Picture{std::move(*image), nullptr};
    };

    // SVGs are drawn at the texture's size; no loader means no picture.
    if (extension == ".svg") {
        return io.load_svg != nullptr ? plain(io.load_svg(file, width, height)) : std::nullopt;
    }

    // KTX2s are read in the GPU's block format; no loader means no picture.
    if (extension == ".ktx2") {
        return io.load_ktx2 != nullptr ? io.load_ktx2(file, state().block_format.load())
                                       : std::nullopt;
    }

    return io.load != nullptr ? plain(io.load(file)) : std::nullopt;
}

// A frame's number from its file name (0001.png is 1), or nothing when it is not a frame.
std::optional<unsigned> frame_number(const fs::path& file) {
    const std::string stem = file.stem().string();
    unsigned number = 0;

    const auto [end, error] = std::from_chars(stem.data(), stem.data() + stem.size(), number);

    // A frame is a PNG named by digits alone, and not by a hash: a PNG named by a hash is always a
    // texture of its own, wherever it lies.
    if (file.extension() != ".png" || stem.empty() || error != std::errc{}
        || end != stem.data() + stem.size() || parse_hash(stem)) {
        return {};
    }

    return number;
}

// Whether `folder` holds an animation's frames.
bool has_frames(const fs::path& folder) {
    std::error_code e;

    // Look for one numbered PNG in the folder.
    for (const auto& entry : fs::directory_iterator(folder, e)) {
        // One numbered PNG makes it an animation.
        if (entry.is_regular_file(e) && frame_number(entry.path())) {
            return true;
        }
    }

    return false;
}

// Every texture file under a folder, by hash.
std::unordered_map<std::uint64_t, fs::path> files_under(const fs::path& root) {
    std::unordered_map<std::uint64_t, fs::path> files;
    std::error_code e;

    // No dump folder, or one that is not a folder, has no files.
    if (root.empty() || !fs::is_directory(root, e)) {
        return files;
    }

    // Collect every regular file under the dump folder whose name is a hash.
    for (const auto& entry : fs::recursive_directory_iterator(root, e)) {
        // Only regular files are dumped pictures.
        if (entry.is_regular_file(e)) {
            // A file whose name is not a hash is not one of the dump's.
            if (const auto hash = hash_of(entry.path())) {
                files.emplace(*hash, entry.path());
            }
        }
    }

    return files;
}

// A planet's name as a folder name: no separators or characters Windows refuses, no trailing
// dots or spaces.
std::string folder_name(std::string name) {
    // Replace each character a file system refuses with a space.
    for (char& c : name) {
        // The characters Windows refuses in a name, and control characters.
        if (std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos
            || static_cast<unsigned char>(c) < 32) {
            c = ' ';
        }
    }

    // Drop trailing spaces and dots.
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) {
        name.pop_back();
    }

    // Drop leading spaces.
    while (!name.empty() && name.front() == ' ') {
        name.erase(name.begin());
    }

    return name;
}

// The bytes a picture holds: its texels and its blocks.
std::size_t picture_bytes(const Picture& picture) {
    std::size_t bytes = picture.image.pixels.size();

    // A picture with blocks counts every block level too.
    if (picture.blocks != nullptr) {
        // Add each block level.
        for (const auto& level : picture.blocks->levels) {
            bytes += level.size();
        }
    }

    return bytes;
}

// Keeps a picture just read for the next time its texture is met; the lock is held. The least
// recently used make room. One larger than the whole budget is not kept.
void keep(State& s, std::uint64_t hash, std::shared_ptr<const Picture> picture) {
    // One kept for another block format gives way.
    if (const auto old = s.kept.find(hash); old != s.kept.end()) {
        s.kept_bytes -= old->second.bytes;
        s.kept.erase(old);
    }

    const std::size_t bytes = picture_bytes(*picture);

    // A picture larger than the whole budget is never kept.
    if (bytes > kMaxKeptPictureBytes) {
        return;
    }

    // Drop the least recently used pictures until this one fits.
    while (s.kept_bytes + bytes > kMaxKeptPictureBytes && !s.kept.empty()) {
        const auto oldest =
            std::min_element(s.kept.begin(), s.kept.end(), [](const auto& a, const auto& b) {
                return a.second.used < b.second.used;
            });
        s.kept_bytes -= oldest->second.bytes;
        s.kept.erase(oldest);
    }

    s.kept_bytes += bytes;
    ++s.kept_version;
    s.kept.emplace(hash, State::Kept{std::move(picture), bytes, ++s.uses, s.block_format.load()});
}

// Notes a pack picture met while playing in the play list; the lock is held.
void learn_play_picture(State& s, std::uint64_t hash) {
    // Pictures are noted only while a play list is kept, and each once.
    if (s.play_list.empty() || !s.play_pictures.insert(hash).second) {
        return;
    }

    std::error_code e;

    fs::create_directories(s.play_list.parent_path(), e);
    std::ofstream(s.play_list, std::ios::app) << file_name(hash).substr(0, kHashDigits) << '\n';
}

// The animation of hash `hash` from `source` (a folder or a GIF), read on first use and kept.
// Null when it cannot be used: the log says why, and it is not tried again.
std::shared_ptr<const Animation> animation_of(
    State& s, std::uint64_t hash, const fs::path& source
) {
    // An animation already read, or refused, is given back as it was.
    if (const auto found = s.animations.find(hash); found != s.animations.end()) {
        return found->second;
    }

    std::string why;
    std::optional<Animation> animation;

    // A GIF is read by the program; anything else is a folder of frames.
    if (source.extension() == ".gif") {
        animation = s.io.load_gif != nullptr ? s.io.load_gif(source) : std::nullopt;
        why = "it cannot be read as a GIF";

        // A GIF's frames are one size by the format; a reader that gives none failed.
        if (animation && animation->frames.empty()) {
            animation.reset();
        }
    } else {
        animation = load_folder(source, s.io, why);
    }

    // Without the frames there is nothing to draw: the still picture, if any, is used.
    if (!animation) {
        log::warn("texture pack: {}: {}; it is not animated", source.string(), why);
        s.animations.emplace(hash, nullptr);
        return nullptr;
    }

    const std::size_t bytes = animation->bytes();

    // The cap keeps a large pack from filling the memory; the first frame still replaces it.
    if (s.animation_bytes + bytes > kMaxAnimationBytes) {
        log::warn(
            "texture pack: {}: {} MB of frames would pass the {} MB all animations may hold; only "
            "its first frame is used",
            source.string(),
            bytes >> 20,
            kMaxAnimationBytes >> 20
        );
        animation->frames.resize(1);
        animation->durations_us.resize(1);
    } else {
        s.animation_bytes += bytes;
    }

    log::info(
        "texture pack: {} animated, {} frame(s) of {}x{}; animations hold {} KB",
        file_name(hash),
        animation->frames.size(),
        animation->frames[0].width,
        animation->frames[0].height,
        s.animation_bytes >> 10
    );
    auto shared = std::make_shared<const Animation>(std::move(*animation));

    s.animations.emplace(hash, shared);

    return shared;
}

}  // namespace

std::size_t Animation::bytes() const {
    std::size_t total = 0;

    // Add the bytes of every frame.
    for (const Rgba8Image& frame : frames) {
        total += frame.pixels.size();
    }

    return total;
}

namespace {

// The frame of `lengths` whose time holds `t`, walking forwards; the last when t is past them all.
std::size_t frame_forward(std::span<const std::uint32_t> lengths, std::uint64_t t) {
    // Find the frame whose time holds t.
    for (std::size_t i = 0; i < lengths.size(); ++i) {
        // The frame whose time holds t.
        if (t < lengths[i]) {
            return i;
        }

        t -= lengths[i];
    }

    return lengths.size() - 1;
}

// The frame of `lengths` whose time holds `t` on PingPong's way back, from the frame before the
// last to the second; the first when t is past them.
std::size_t frame_back(std::span<const std::uint32_t> lengths, std::uint64_t t) {
    // Walk back from the frame before the last to the second.
    for (std::size_t i = lengths.size() - 2; i > 0; --i) {
        // The frame whose time holds t.
        if (t < lengths[i]) {
            return i;
        }

        t -= lengths[i];
    }

    return 0;
}

}  // namespace

std::size_t frame_at(const Animation& animation, std::uint64_t ticks) {
    const std::span<const std::uint32_t> lengths = animation.durations_us;
    const std::size_t count = lengths.size();

    // One frame (or none) never changes.
    if (count <= 1) {
        return 0;
    }

    std::uint64_t forward = 0;

    // One forward run lasts the sum of the frames' durations.
    for (const std::uint32_t length : lengths) {
        forward += length;
    }

    std::uint64_t t = ticks * kMicrosecondsPerSecond / kTicksPerSecond;

    // Once over, Once stays on its last frame.
    if (animation.mode == AnimationMode::Once && t >= forward) {
        return count - 1;
    }

    // Loop and Once run forwards only.
    if (animation.mode != AnimationMode::PingPong) {
        return frame_forward(lengths, t % forward);
    }

    // PingPong runs forwards, then back through the frames between the two ends.
    const std::uint64_t back = forward - lengths.front() - lengths.back();

    t %= forward + back;

    // Past the forward run: the way back, from the frame before the last.
    return t >= forward ? frame_back(lengths, t - forward) : frame_forward(lengths, t);
}

namespace {

// The numbered PNGs of an animation's folder, in number order.
std::vector<std::pair<unsigned, fs::path>> numbered_frames(const fs::path& folder) {
    std::vector<std::pair<unsigned, fs::path>> numbered;
    std::error_code e;

    // Collect the numbered PNGs in the folder.
    for (const auto& entry : fs::directory_iterator(folder, e)) {
        // Numbered PNGs are the frames; animation.json and anything else are not.
        if (const auto number = frame_number(entry.path()); number && entry.is_regular_file(e)) {
            numbered.emplace_back(*number, entry.path());
        }
    }

    std::sort(numbered.begin(), numbered.end());

    return numbered;
}

// The frames a second from the folder's animation.json, and its mode set in `animation`; each
// optional.
double read_settings(const fs::path& folder, Animation& animation) {
    double fps = kDefaultFps;
    std::error_code e;
    const fs::path settings = folder / "animation.json";

    // No animation.json leaves the defaults.
    if (!fs::is_regular_file(settings, e)) {
        return fps;
    }

    json::Value root;
    std::string error;

    // A file that is not JSON leaves the defaults, as an absent one does.
    if (!json::parse_file(settings.string(), root, error)) {
        log::warn("texture pack: {}; 10 frames a second, looped", error);
        root = json::Value{};
    }

    constexpr double kMostFps = 1000.0;  // a millisecond a frame

    fps = std::clamp(root["fps"].number(kDefaultFps), 1.0 / kMostFps, kMostFps);
    const std::string& mode = root["mode"].string();

    // The three modes by name; anything else loops.
    if (mode == "pingpong") {
        animation.mode = AnimationMode::PingPong;
    } else if (mode == "once") {
        animation.mode = AnimationMode::Once;
    } else if (!mode.empty() && mode != "loop") {
        log::warn(
            "texture pack: {}: mode \"{}\" is not loop, pingpong or once; it loops",
            settings.string(),
            mode
        );
    }

    return fps;
}

// Reads every frame of `numbered` into `animation`, each `length` long; false, with `why`, when a
// frame cannot be read or is another size.
bool read_frames(
    const std::vector<std::pair<unsigned, fs::path>>& numbered,
    const Io& io,
    std::uint32_t length,
    Animation& animation,
    std::string& why
) {
    // Read every frame in number order.
    for (const auto& [number, file] : numbered) {
        auto frame = io.load(file);

        // An unreadable frame would leave a hole in the animation.
        if (!frame || frame->pixels.empty()) {
            why = std::format("{} cannot be read", file.filename().string());
            return false;
        }

        // The frames are drawn over one area, so they must be one size.
        if (!animation.frames.empty()
            && (frame->width != animation.frames[0].width
                || frame->height != animation.frames[0].height)) {
            why = std::format(
                "{} is {}x{} but {} is {}x{}; all frames of an animation must be one size",
                file.filename().string(),
                frame->width,
                frame->height,
                numbered.front().second.filename().string(),
                animation.frames[0].width,
                animation.frames[0].height
            );
            return false;
        }

        animation.frames.push_back(std::move(*frame));
        animation.durations_us.push_back(length);
    }

    return true;
}

}  // namespace

std::optional<Animation> load_folder(const fs::path& folder, const Io& io, std::string& why) {
    const auto numbered = numbered_frames(folder);

    // A folder of no frames is no animation.
    if (numbered.empty() || io.load == nullptr) {
        why = "it has no numbered frames (0001.png, 0002.png...)";
        return std::nullopt;
    }

    Animation animation;
    // animation.json: fps and mode, each optional.
    const double fps = read_settings(folder, animation);

    const auto length = static_cast<std::uint32_t>(
        std::max(1.0, static_cast<double>(kMicrosecondsPerSecond) / fps)
    );

    // A frame that cannot be read, or of another size, makes no animation.
    if (!read_frames(numbered, io, length, animation, why)) {
        return std::nullopt;
    }

    return animation;
}

fs::path dump_folder(const Origin& origin) {
    // The frames of a cycle together, by its first frame's name.
    if (origin.cycle != 0) {
        return fs::path("Animated") / file_name(origin.cycle).substr(0, kHashDigits);
    }

    // The 2D layer's textures go to Interface.
    if (origin.interface) {
        return "Interface";
    }

    // Textures shared by levels go to Shared.
    if (origin.level < 0) {
        return "Shared";
    }

    const State& s = state();
    std::string name = s.level_name != nullptr ? folder_name(s.level_name(origin.level)) : "";

    // A level the namer does not know is named by its number.
    if (name.empty()) {
        name = std::format("Level {}", origin.level);
    }

    return fs::path("Planets") / name;
}

namespace {

// Forgets the last pack and what was dumped; the lock is held.
void forget(State& s) {
    s.files.clear();
    s.animated.clear();
    s.animations.clear();
    s.animation_bytes = 0;
    s.kept.clear();
    s.kept_bytes = 0;
    s.urgent.clear();
    s.level_pictures.clear();
    s.level_ahead.clear();
    s.play_pictures.clear();
    s.play_list_known = false;
    s.play_list.clear();
    ++s.generation;
    s.dumped.clear();
    s.written.clear();
    s.grouped.clear();
}

// The pack's animations under `pack`: folders of frames and GIFs, by hash.
std::unordered_map<std::uint64_t, fs::path> animations_under(const fs::path& pack) {
    std::unordered_map<std::uint64_t, fs::path> animated;
    std::error_code e;

    // Walk the pack's tree for animation folders and GIFs.
    for (auto it = fs::recursive_directory_iterator(pack, e);
         it != fs::recursive_directory_iterator();
         it.increment(e)) {
        const fs::path& path = it->path();
        const auto named = parse_hash(path.stem().string());
        const auto folder = parse_hash(path.filename().string());

        // A folder named by a hash with frames in it is an animation (the hash-named PNGs a
        // dump's Animated/ folder holds are textures of their own, found above).
        if (it->is_directory(e) && folder && has_frames(path)) {
            animated.insert_or_assign(*folder, path);
        } else if (it->is_regular_file(e) && named && path.extension() == ".gif") {
            animated.insert_or_assign(*named, path);
        }
    }

    return animated;
}

}  // namespace

void configure(const fs::path& pack, const fs::path& dump, Io io, LevelNamer level_name) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    s.io = io;
    s.level_name = level_name;
    forget(s);
    s.pack = pack;
    s.dump = dump;
    std::error_code e;

    // Index the pack's pictures and animations when the pack folder exists.
    if (!pack.empty() && fs::is_directory(pack, e)) {
        s.files = pictures_under(pack);
        s.animated = animations_under(pack);
        log::info(
            "texture pack {}: {} texture(s), {} animated",
            pack.string(),
            s.files.size(),
            s.animated.size()
        );
    }

    // With a dump folder, make it and learn what earlier runs dumped there.
    if (!dump.empty()) {
        fs::create_directories(dump, e);
        // Textures dumped by an earlier run are not written again, but may still move to Shared/.
        s.dumped = files_under(dump);
        log::info("textures dumped to {} ({} there already)", dump.string(), s.dumped.size());
    }
}

std::uint64_t image_hash(const Rgba8Image& image) {
    std::uint64_t h = 1469598103934665603ull;

    const auto mix = [&](std::uint8_t byte) {
        h ^= byte;
        h *= 1099511628211ull;
    };

    // The size goes into the hash first, four bytes a side, low byte first.
    for (const int side : {image.width, image.height}) {
        // One byte of the side at a time.
        for (int i = 0; i < 4; ++i) {
            mix(static_cast<std::uint8_t>(static_cast<std::uint32_t>(side) >> (8 * i)));
        }
    }

    // Then every byte of the texels.
    for (const std::uint8_t byte : image.pixels) {
        mix(byte);
    }

    return h;
}

std::string file_name(std::uint64_t hash) {
    return std::format("{:016x}.png", hash);
}

namespace {

// A texture replace() was asked for: its texels, where it comes from, its hash and what the
// caller is given back.
struct Ask {
    Rgba8Image& image;
    const Origin& origin;
    std::uint64_t hash;
    Replacement* found_out;
};

// The texture's animation, its first frame put in the image; false, and the animation forgotten,
// when it cannot be used. The lock is held.
bool replace_animated(
    State& s, const Ask& ask, std::unordered_map<std::uint64_t, fs::path>::iterator animated
) {
    auto animation = animation_of(s, ask.hash, animated->second);

    // One that cannot be used falls back to the still picture, if there is one.
    if (!animation) {
        s.animated.erase(animated);
        return false;
    }

    ask.image = animation->frames[0];

    // A caller that draws the frames gets them all.
    if (ask.found_out != nullptr) {
        ask.found_out->animation = std::move(animation);
    }

    return true;
}

// The picture read before for the texture, put in the image. The lock is held.
void replace_kept(State& s, const Ask& ask) {
    const auto kept = s.kept.find(ask.hash);

    kept->second.used = ++s.uses;
    ask.image = kept->second.picture->image;

    // A caller that draws blocks gets the kept ones.
    if (ask.found_out != nullptr) {
        ask.found_out->blocks = kept->second.picture->blocks;
    }

    // A picture met while playing goes into the play list.
    if (ask.origin.level < 0) {
        learn_play_picture(s, ask.hash);
    }

    // A level's texture, read ahead before it was known as one: the level keeps its own copy.
    if (ask.origin.level >= 0) {
        s.level_pictures.insert(ask.hash);
        s.kept_bytes -= kept->second.bytes;
        s.kept.erase(kept);
    }
}

// A level's picture read ahead with the others of its level, put in the image. The lock is held.
void replace_ahead(
    State& s, const Ask& ask, std::unordered_map<std::uint64_t, Picture>::iterator ahead
) {
    // Note it as a level's own when a level asks for it.
    if (ask.origin.level >= 0) {
        s.level_pictures.insert(ask.hash);
    }

    ask.image = std::move(ahead->second.image);

    // A caller that draws blocks gets them.
    if (ask.found_out != nullptr) {
        ask.found_out->blocks = std::move(ahead->second.blocks);
    }

    s.level_ahead.erase(ahead);
}

// Queues the texture to be read in the background, first of all. The lock is held.
void queue_urgent(State& s, const Ask& ask) {
    learn_play_picture(s, ask.hash);
    const bool queued = std::any_of(s.urgent.begin(), s.urgent.end(), [&](const TextureId& t) {
        return t.hash == ask.hash;
    });

    // Queue the hash once, however many times it is asked for.
    if (!queued) {
        s.urgent.push_back({ask.hash, ask.image.width, ask.image.height});
    }

    start_reader(s);
}

// A picture just read, put in the image: a level's own, or kept for the next time. The lock is
// held.
void use_read(State& s, const Ask& ask, Picture picture) {
    // A level's textures are read once, as it loads; the rest come back while playing.
    if (ask.origin.level >= 0) {
        s.level_pictures.insert(ask.hash);
        ask.image = std::move(picture.image);

        // A caller that draws blocks gets them.
        if (ask.found_out != nullptr) {
            ask.found_out->blocks = std::move(picture.blocks);
        }
    } else {
        learn_play_picture(s, ask.hash);
        auto shared = std::make_shared<const Picture>(std::move(picture));

        keep(s, ask.hash, shared);
        ask.image = shared->image;

        // A caller that draws blocks gets the kept ones.
        if (ask.found_out != nullptr) {
            ask.found_out->blocks = shared->blocks;
        }
    }
}

// Reads the texture's pictures now, in rank order, until one reads or none is left. The files
// are read without the lock: a level loading on another thread must not stop the 2D layer's
// conversions while it reads its pictures.
bool read_now(State& s, std::unique_lock<std::mutex>& guard, const Ask& ask) {
    const Io io = s.io;
    const unsigned generation = s.generation;

    // Try the texture's pictures in rank order until one reads or none is left.
    for (;;) {
        const auto files = s.files.find(ask.hash);

        // The pack lost this hash while the lock was free.
        if (files == s.files.end()) {
            return false;
        }

        // Every picture of the hash failed to read, so it is forgotten.
        if (files->second.empty()) {
            s.files.erase(files);
            return false;
        }

        const fs::path file = files->second.front();

        guard.unlock();
        auto picture = load_still(io, file, ask.image.width, ask.image.height);

        guard.lock();

        // Another pack was configured meanwhile: this one's picture is not used.
        if (s.generation != generation) {
            return false;
        }

        // A picture with texels replaces the texture.
        if (picture && !picture->image.pixels.empty()) {
            use_read(s, ask, std::move(*picture));
            return true;
        }

        // A file that cannot be read is not tried again; the next picture of the texture is.
        const auto again = s.files.find(ask.hash);

        // The pack lost this hash while the lock was free.
        if (again == s.files.end()) {
            return false;
        }

        std::vector<fs::path>& candidates = again->second;

        log::warn(
            "texture pack: {} cannot be read; {}",
            file.string(),
            candidates.size() > 1 ? "the next picture of it is used" : "the original is kept"
        );
        std::erase(candidates, file);
    }
}

}  // namespace

bool replace(Rgba8Image& image, const Origin& origin, Replacement* found_out) {
    State& s = state();
    std::unique_lock guard(s.lock);

    // With no pack, no animations and no dump, or no texels, there is nothing to do.
    if ((s.files.empty() && s.animated.empty() && s.dump.empty()) || image.pixels.empty()) {
        return false;
    }

    // By the caller's name for it, or by its own hash.
    const Ask ask{image, origin, origin.name != 0 ? origin.name : image_hash(image), found_out};

    // The caller keeps the hash, to recognise the texture again (CycleWatch).
    if (found_out != nullptr) {
        *found_out = Replacement{ask.hash, nullptr, nullptr, false};
    }

    // The texture is dumped when a dump folder is set and the caller asks for it.
    if (!s.dump.empty() && s.io.save != nullptr && origin.dump) {
        dump(s, ask.hash, image, origin);
    }

    // With the pack hidden, the game's own picture is drawn.
    if (!s.shown.load()) {
        return false;
    }

    // An animation comes before a still picture of the same hash.
    if (const auto animated = s.animated.find(ask.hash);
        animated != s.animated.end() && replace_animated(s, ask, animated)) {
        return true;
    }

    // No still picture for this hash: the game's own is drawn.
    if (!s.files.contains(ask.hash)) {
        return false;
    }

    // Read before, for the GPU's block format: no file is read again.
    if (kept_for_now(s, ask.hash)) {
        replace_kept(s, ask);
        return true;
    }

    // A level's picture read ahead with the others of its level.
    if (const auto ahead = s.level_ahead.find(ask.hash); ahead != s.level_ahead.end()) {
        replace_ahead(s, ask, ahead);
        return true;
    }

    // Read in the background, first of all; the original is drawn until then.
    if (origin.later && origin.level < 0) {
        queue_urgent(s, ask);

        // The caller asks again once the picture is kept.
        if (found_out != nullptr) {
            found_out->queued = true;
        }

        return false;
    }

    return read_now(s, guard, ask);
}

namespace {

// One reading pass: the pack's reader, the pack it reads for, and what it has read.
struct ReadPass {
    State& s;
    Io io;
    unsigned generation = 0;
    std::size_t read = 0;   // pictures kept
    std::size_t bytes = 0;  // their bytes
};

// Reads one picture without the lock and keeps it, unless another pack was configured meanwhile
// or (with `budget`) it would pass the budget. False when the pass should stop.
bool read_and_keep(ReadPass& pass, const TextureId& texture, const fs::path& file, bool budget) {
    State& s = pass.s;

    // One that cannot be read is left to replace(), which says why and tries the next picture.
    auto picture = load_still(pass.io, file, texture.width, texture.height);

    // Nothing was read, but the pass goes on.
    if (!picture || picture->image.pixels.empty()) {
        return true;
    }

    auto shared = std::make_shared<const Picture>(std::move(*picture));
    const std::size_t size = picture_bytes(*shared);
    const std::lock_guard guard(s.lock);

    // Another pack was configured meanwhile: this picture is dropped and the pass stops.
    if (s.generation != pass.generation) {
        return false;
    }

    // Pictures already kept are not pushed out by guesses (a picture waited for may).
    if (budget && s.kept_bytes + size > kMaxKeptPictureBytes) {
        return false;
    }

    // A picture kept already, or a level's own, is not kept twice.
    if (!kept_for_now(s, texture.hash) && !s.level_pictures.contains(texture.hash)) {
        keep(s, texture.hash, std::move(shared));
        pass.bytes += size;
        ++pass.read;
    }

    return true;
}

// The next picture a texture waits for (Origin::later), taken from the queue; nothing when none
// waits.
std::optional<std::pair<TextureId, fs::path>> next_urgent(State& s) {
    const std::lock_guard guard(s.lock);

    // Take queued hashes until one still needs reading.
    while (!s.urgent.empty()) {
        const TextureId t = s.urgent.front();

        s.urgent.erase(s.urgent.begin());
        const auto files = s.files.find(t.hash);

        // A hash with a picture still to read and none kept is the next job.
        if (files != s.files.end() && !files->second.empty() && !kept_for_now(s, t.hash)) {
            return std::pair{t, files->second.front()};
        }
    }

    return std::nullopt;
}

// One pass of the reader: the pictures textures wait for first, then the pack's pictures for
// textures met while playing, smallest first, all read without the lock so that the game goes on.
// The guesses of a pass, smallest first: every pack picture not read yet that play may need. The
// lock is held.
std::vector<std::tuple<std::uintmax_t, std::uint64_t, fs::path>> guesses(const State& s) {
    std::vector<std::tuple<std::uintmax_t, std::uint64_t, fs::path>> wanted;

    // Gather the guesses: every pack picture not read yet that play may need.
    for (const auto& [hash, candidates] : s.files) {
        // Read already, a level's own, or an SVG (drawn at the size of a texture not met yet).
        if (candidates.empty() || kept_for_now(s, hash) || s.level_pictures.contains(hash)
            || candidates.front().extension() == ".svg") {
            continue;
        }

        // Once the play list knows some, only those: the rest are levels' textures.
        if (s.play_list_known && !s.play_pictures.contains(hash)) {
            continue;
        }

        // A dump's Planets/ folder holds levels' textures (dump_folder()).
        const fs::path where = candidates.front().lexically_relative(s.pack);

        // Skip the levels' textures.
        if (!where.empty() && *where.begin() == "Planets") {
            continue;
        }

        std::error_code e;

        wanted.emplace_back(fs::file_size(candidates.front(), e), hash, candidates.front());
    }

    // Small pictures first: HUD icons and effects are mostly small, and many fit the budget.
    std::sort(wanted.begin(), wanted.end());

    return wanted;
}

// One pass of the reader: the pictures textures wait for first, then the pack's pictures for
// textures met while playing, smallest first, all read without the lock so that the game goes on.
void read_ahead(const std::atomic<bool>& stop) {
    State& s = state();
    ReadPass pass{s, {}};
    std::vector<std::tuple<std::uintmax_t, std::uint64_t, fs::path>> wanted;

    {
        const std::lock_guard guard(s.lock);
        pass.io = s.io;
        pass.generation = s.generation;
        wanted = guesses(s);
    }
    std::size_t next = 0;
    bool full = false;

    // Read until stopped, a pass is refused, the budget is full or the list is done.
    while (!stop) {
        // A picture a texture waits for comes before the next guess.
        if (const auto urgent = next_urgent(s)) {
            // A picture waited for is read without the budget.
            if (!read_and_keep(pass, urgent->first, urgent->second, false)) {
                break;
            }

            continue;
        }

        // With the budget full or every guess read, the pass ends.
        if (full || next == wanted.size()) {
            break;
        }

        const auto& [file_bytes, hash, file] = wanted[next++];
        full = !read_and_keep(pass, {hash, 0, 0}, file, true);
    }

    // Log the pass only when it read something.
    if (pass.read > 0) {
        log::info("texture pack: {} picture(s) read ahead ({} MB)", pass.read, pass.bytes >> 20);
    }
}

void start_reader(State& s) {
    // A reader already running makes one more pass instead of starting another.
    if (s.reading) {
        s.read_again = true;
        return;
    }

    // The last pass has ended (reading is false), so its thread only has to leave.
    s.reader.join();
    s.reading = true;
    s.reader = JoiningThread([] {
        State& st = state();

        // Read passes until no more are asked for and nothing waits, or until stopped.
        for (;;) {
            read_ahead(st.stop_reading);
            const std::lock_guard guard(st.lock);

            // The thread takes the lock no more once it is not reading.
            if ((!st.read_again && st.urgent.empty()) || st.stop_reading) {
                st.reading = false;
                return;
            }
            st.read_again = false;
        }
    });
}

}  // namespace

void preload() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    // Start reading ahead only when the pack has pictures.
    if (!s.files.empty()) {
        start_reader(s);
    }
}

std::uint64_t kept_version() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    return s.kept_version;
}

bool is_kept(std::uint64_t hash) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    return kept_for_now(s, hash);
}

void finish_preload() {
    State& s = state();
    JoiningThread reader;

    {
        const std::lock_guard guard(s.lock);
        reader = std::move(s.reader);
    }
    reader.join();
}

void set_play_list(const fs::path& file) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    s.play_list = file;
    s.play_pictures.clear();
    std::ifstream in(file);

    // Read one hash a line; a line that is not a hash is skipped.
    for (std::string line; std::getline(in, line);) {
        // Lines that are not hashes are skipped.
        if (const auto hash = parse_hash(line)) {
            s.play_pictures.insert(*hash);
        }
    }

    s.play_list_known = !s.play_pictures.empty();
}

bool has_pictures() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    return !s.files.empty();
}

namespace {

// A level's texture whose picture still needs reading, and the picture once read.
struct LevelWant {
    std::uint64_t hash;
    fs::path file;
    int width;
    int height;
    std::optional<Picture> picture;
};

// The level's textures whose pictures still need reading, once each, by hash. The lock is held.
std::vector<LevelWant> level_wants(const State& s, std::span<const TextureId> textures) {
    std::vector<LevelWant> wanted;

    // Gather the level's textures whose pictures still need reading.
    for (const TextureId& t : textures) {
        const auto files = s.files.find(t.hash);

        // An animation comes first (replace()); a picture kept or read ahead is there already.
        if (files == s.files.end() || files->second.empty() || s.animated.contains(t.hash)
            || kept_for_now(s, t.hash) || s.level_ahead.contains(t.hash)) {
            continue;
        }

        wanted.push_back({t.hash, files->second.front(), t.width, t.height, std::nullopt});
    }

    std::sort(wanted.begin(), wanted.end(), [](const LevelWant& a, const LevelWant& b) {
        return a.hash < b.hash;
    });
    wanted.erase(
        std::unique(
            wanted.begin(),
            wanted.end(),
            [](const LevelWant& a, const LevelWant& b) { return a.hash == b.hash; }
        ),
        wanted.end()
    );

    return wanted;
}

// Reads every wanted picture on a few threads: decoding is the cost, the disk is rarely the limit.
void read_wants(const Io& io, std::vector<LevelWant>& wanted) {
    constexpr unsigned kMostThreads = 8;

    const unsigned count = std::clamp(
        std::thread::hardware_concurrency(),
        1u,
        static_cast<unsigned>(std::min<std::size_t>(kMostThreads, wanted.size()))
    );
    std::atomic<std::size_t> next{0};
    std::vector<JoiningThread> workers;

    workers.reserve(count);

    // Start the workers, each taking the next picture until none is left.
    for (unsigned i = 0; i < count; ++i) {
        workers.emplace_back([&] {
            // Each worker reads the next picture no one has taken yet.
            for (std::size_t at = next++; at < wanted.size(); at = next++) {
                LevelWant& w = wanted[at];
                w.picture = load_still(io, w.file, w.width, w.height);
            }
        });
    }
}

}  // namespace

void read_level_pictures(std::span<const TextureId> textures) {
    State& s = state();
    std::vector<LevelWant> wanted;
    Io io;
    unsigned generation = 0;

    {
        const std::lock_guard guard(s.lock);
        io = s.io;
        generation = s.generation;
        wanted = level_wants(s, textures);
    }

    // Nothing left to read for the level.
    if (wanted.empty()) {
        return;
    }

    read_wants(io, wanted);
    const std::lock_guard guard(s.lock);

    // Another pack was configured meanwhile.
    if (s.generation != generation) {
        return;
    }

    // One that cannot be read is left to replace(), which says why and tries the next picture.
    for (LevelWant& w : wanted) {
        // Keep each picture that has texels for replace().
        if (w.picture && !w.picture->image.pixels.empty()) {
            s.level_ahead.insert_or_assign(w.hash, std::move(*w.picture));
        }
    }
}

void drop_level_pictures() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    s.level_ahead.clear();
}

void set_block_format(BlockFormat format) {
    state().block_format.store(format);
}

void set_shown(bool shown) {
    // Bump the version only on a change, so the textures are made again once.
    if (state().shown.exchange(shown) != shown) {
        state().shown_version.fetch_add(1);
    }
}

bool shown() {
    return state().shown.load();
}

std::uint64_t shown_version() {
    return state().shown_version.load();
}

}  // namespace openrac::renderer::texture_pack
