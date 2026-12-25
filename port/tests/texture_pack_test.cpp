// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Texture packs (polaris/assets/textures/texture_pack.h): names by hash, replacement at any size, the
// dump, animated replacements (frame by tick, the folder and GIF loaders) and the dump's cycle
// groups. The pictures and hashes are made up in the test; the frames, ticks and reads expected
// follow from the pack's documented rules.
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "check.h"
#include "polaris/assets/textures/texture_pack.h"

using namespace openrac;
using namespace openrac::renderer;
namespace fs = std::filesystem;

namespace {

// Pictures "on disk" for the fake reader and writer: by file name.
std::map<std::string, Rgba8Image>& disk() {
    static std::map<std::string, Rgba8Image> files;

    return files;
}

// Reads `file` from the fake disk by its name; nothing when it is not there.
std::optional<Rgba8Image> load(const fs::path& file) {
    const auto found = disk().find(file.filename().string());

    return found == disk().end() ? std::nullopt : std::optional<Rgba8Image>(found->second);
}

// Saves by the path under the dump folder ("Interface/<hash>.png").
bool save(const fs::path& file, const Rgba8Image& image) {
    const fs::path in = file.parent_path().filename();
    const fs::path parent = file.parent_path().parent_path().filename();
    const bool nested = parent == "Planets";

    disk()[((nested ? parent / in : in) / file.filename()).generic_string()] = image;

    return true;
}

// Returns a `w` x `h` picture, opaque, all of red `red`.
Rgba8Image solid(int w, int h, std::uint8_t red) {
    Rgba8Image image(w, h);

    // Each pixel's red and alpha bytes.
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        image.pixels[i] = red;
        image.pixels[i + 3] = 255;
    }

    return image;
}

// Pictures by whole path, for the animation tests (frames of different folders share names).
std::map<std::string, Rgba8Image>& frames_on_disk() {
    static std::map<std::string, Rgba8Image> files;

    return files;
}

// Reads `file` from the frames on the fake disk by its whole path; nothing when it is not there.
std::optional<Rgba8Image> load_frame(const fs::path& file) {
    const auto found = frames_on_disk().find(file.string());

    return found == frames_on_disk().end() ? std::nullopt
                                           : std::optional<Rgba8Image>(found->second);
}

// A fake GIF of three frames, with the delays a GIF gives.
std::optional<texture_pack::Animation> load_gif(const fs::path&) {
    texture_pack::Animation gif;

    // Three frames of 50 ms each, red 1, 2 and 3.
    for (const std::uint8_t red : {std::uint8_t{1}, std::uint8_t{2}, std::uint8_t{3}}) {
        gif.frames.push_back(solid(4, 4, red));
        gif.durations_us.push_back(50000);
    }

    return gif;
}

// `count` frames of 1/60 s each (one tick), in `mode`.
texture_pack::Animation ticks(std::size_t count, texture_pack::AnimationMode mode) {
    texture_pack::Animation a;

    a.mode = mode;
    a.frames.resize(count);
    a.durations_us.assign(count, 1000000 / texture_pack::kTicksPerSecond);

    return a;
}

// Writes frames 1..count of `side` texels square (red = the frame's number) into `folder`.
void write_frames(const fs::path& folder, int count, int side) {
    fs::create_directories(folder);

    // Frames are numbered from 1, as a pack's folder has them.
    for (int i = 1; i <= count; ++i) {
        const fs::path file = folder / std::format("{:04}.png", i);

        std::ofstream(file) << "png";
        frames_on_disk()[file.string()] = solid(side, side, static_cast<std::uint8_t>(i));
    }
}

// Frame selection by tick in the three modes.
void test_frame_at() {
    using texture_pack::AnimationMode;
    const auto loop = ticks(3, AnimationMode::Loop);
    std::vector<std::size_t> seen;

    seen.reserve(7);

    // Seven ticks of a loop of three.
    for (std::uint64_t t = 0; t < 7; ++t) {
        seen.push_back(texture_pack::frame_at(loop, t));
    }

    CHECK((seen == std::vector<std::size_t>{0, 1, 2, 0, 1, 2, 0}));

    const auto ping = ticks(4, AnimationMode::PingPong);

    seen.clear();

    // Nine ticks of a pingpong of four.
    for (std::uint64_t t = 0; t < 9; ++t) {
        seen.push_back(texture_pack::frame_at(ping, t));
    }

    CHECK((seen == std::vector<std::size_t>{0, 1, 2, 3, 2, 1, 0, 1, 2}));

    const auto once = ticks(3, AnimationMode::Once);

    CHECK(texture_pack::frame_at(once, 1) == 1 && texture_pack::frame_at(once, 2) == 2);
    CHECK(texture_pack::frame_at(once, 3) == 2 && texture_pack::frame_at(once, 1000) == 2);

    // At 10 a second (the default) each frame lasts 6 ticks; one frame never changes.
    auto slow = ticks(2, AnimationMode::Loop);

    slow.durations_us.assign(2, 100000);
    CHECK(texture_pack::frame_at(slow, 5) == 0 && texture_pack::frame_at(slow, 6) == 1);
    CHECK(texture_pack::frame_at(slow, 12) == 0);
    CHECK(texture_pack::frame_at(ticks(1, AnimationMode::PingPong), 99) == 0);
    CHECK(texture_pack::frame_at(ticks(2, AnimationMode::PingPong), 1) == 1);
    CHECK(texture_pack::frame_at(ticks(2, AnimationMode::PingPong), 2) == 0);
}

// The folder loader: numbered frames in order, animation.json and its defaults, a size mismatch.
void test_folders(const fs::path& root) {
    const texture_pack::Io io{load_frame, save, load_gif};
    std::string why;

    write_frames(root / "plain", 3, 4);
    std::ofstream(root / "plain" / "notes.txt") << "not a frame";
    auto plain = texture_pack::load_folder(root / "plain", io, why);

    CHECK(plain && plain->frames.size() == 3 && plain->frames[2].pixels[0] == 3);
    CHECK(plain && plain->mode == texture_pack::AnimationMode::Loop);
    CHECK(plain && plain->durations_us[0] == 100000);  // kDefaultFps
    CHECK(plain && plain->bytes() == std::size_t{3} * 4 * 4 * 4);

    write_frames(root / "set", 2, 4);
    std::ofstream(root / "set" / "animation.json") << R"({"fps": 20, "mode": "pingpong"})";
    auto set = texture_pack::load_folder(root / "set", io, why);

    CHECK(
        set && set->durations_us[0] == 50000 && set->mode == texture_pack::AnimationMode::PingPong
    );

    write_frames(root / "fpsonly", 2, 4);
    std::ofstream(root / "fpsonly" / "animation.json") << R"({"mode": "once"})";
    auto once = texture_pack::load_folder(root / "fpsonly", io, why);

    CHECK(
        once && once->durations_us[0] == 100000 && once->mode == texture_pack::AnimationMode::Once
    );

    write_frames(root / "broken", 2, 4);
    std::ofstream(root / "broken" / "animation.json") << "{fps: oops";
    auto broken = texture_pack::load_folder(root / "broken", io, why);

    CHECK(
        broken && broken->durations_us[0] == 100000
        && broken->mode == texture_pack::AnimationMode::Loop
    );

    write_frames(root / "mixed", 2, 4);
    frames_on_disk()[(root / "mixed" / "0002.png").string()] = solid(8, 8, 2);
    why.clear();
    CHECK(!texture_pack::load_folder(root / "mixed", io, why));
    CHECK(
        why.find("one size") != std::string::npos
        && why.find("0002.png is 8x8") != std::string::npos
    );

    fs::create_directories(root / "empty");
    CHECK(!texture_pack::load_folder(root / "empty", io, why));
}

// A pack with a folder animation, a GIF and a mismatched folder, through replace().
void test_animated_pack(const fs::path& root) {
    const texture_pack::Io io{load_frame, save, load_gif};
    const auto first = solid(2, 2, 40);
    const auto second = solid(2, 2, 41);
    const auto third = solid(2, 2, 42);

    const auto stem = [](const Rgba8Image& image) {
        return texture_pack::file_name(texture_pack::image_hash(image)).substr(0, 16);
    };
    const fs::path pack = root / "pack";

    write_frames(pack / "Interface" / stem(first), 4, 16);
    std::ofstream(pack / (stem(second) + ".gif")) << "gif";
    write_frames(pack / stem(third), 2, 4);
    frames_on_disk()[(pack / stem(third) / "0002.png").string()] = solid(8, 8, 2);
    // A still picture by the same name as the mismatched animation is what it falls back to.
    std::ofstream(pack / (stem(third) + ".png")) << "png";
    frames_on_disk()[(pack / (stem(third) + ".png")).string()] = solid(6, 6, 7);
    texture_pack::configure(pack, {}, io);

    auto image = first;
    texture_pack::Replacement found;

    CHECK(texture_pack::replace(image, {}, &found) && image.width == 16 && image.pixels[0] == 1);
    CHECK(found.animation && found.animation->frames.size() == 4);
    CHECK(found.hash == texture_pack::image_hash(first));

    image = second;
    CHECK(texture_pack::replace(image, {}, &found) && image.width == 4 && image.pixels[0] == 1);
    CHECK(
        found.animation && found.animation->frames.size() == 3
        && found.animation->durations_us[0] == 50000
    );

    image = third;
    CHECK(
        texture_pack::replace(image, {}, &found) && image.width == 6 && found.animation == nullptr
    );

    // Without `found`, an animation's first frame is a still picture.
    image = first;
    CHECK(texture_pack::replace(image) && image.width == 16 && image.pixels[0] == 1);
}

// Keeps `found` in `cycle` when the watch reported one, and checks that it is the first report.
void note_first_cycle(
    const std::optional<std::vector<std::uint64_t>>& found,
    std::optional<std::vector<std::uint64_t>>& cycle
) {
    // Nothing reported for this frame.
    if (!found) {
        return;
    }

    CHECK(!cycle);
    cycle = found;
}

// The dump's cycle groups: a slot that repeats a sequence twice, and one that does not.
void test_cycles() {
    texture_pack::CycleWatch watch;
    std::optional<std::vector<std::uint64_t>> cycle;
    std::uint64_t frame = 0;

    // The first slot shows a cycle of three, starting after two repeats.
    for (const std::uint64_t hash : {7, 7, 5, 5, 9, 7, 5, 9, 7}) {
        frame += 3;

        // A slot showing 7, 5, 9 and over again; reported once, when seen twice.
        note_first_cycle(watch.see(1, hash, frame), cycle);
    }

    CHECK(cycle && (*cycle == std::vector<std::uint64_t>{5, 9, 7}));
    // A pingpong lists its middle frame twice.
    std::optional<std::vector<std::uint64_t>> ping;

    // The second slot shows a pingpong of three.
    for (const std::uint64_t hash : {1, 2, 3, 2, 1, 2, 3, 2, 1}) {
        frame += 3;

        // The cycle is reported once it is seen twice.
        if (auto found = watch.see(2, hash, frame)) {
            ping = found;
        }
    }

    CHECK(ping && (*ping == std::vector<std::uint64_t>{1, 2, 3, 2}));
    // Changes too far apart, or new textures every time (a fade), are no cycle.
    bool any = false;

    // The third slot changes too slowly to be a cycle.
    for (const std::uint64_t hash : {1, 2, 1, 2, 1}) {
        frame += texture_pack::CycleWatch::kMaxFrameGap + 1;
        any = any || watch.see(3, hash, frame).has_value();
    }

    // The fourth slot shows a new texture each time.
    for (std::uint64_t hash = 100; hash < 200; ++hash) {
        any = any || watch.see(4, hash, frame += 3).has_value();
    }

    // Two textures taking turns every tick, or within one tick, are two things in one slot.
    for (const std::uint64_t hash : {1, 2, 1, 2, 1, 2, 1, 2}) {
        any = any || watch.see(5, hash, ++frame).has_value();
    }

    // The sixth slot holds two textures in the same tick, eight ticks running.
    for (int tick = 0; tick < 8; ++tick) {
        frame += 3;
        any = any || watch.see(6, 1, frame).has_value() || watch.see(6, 2, frame).has_value();
    }

    CHECK(!any);
}

// Checks that a cycle is dumped under Animated/<first>/, each frame once, with order.txt in full.
void test_dump_animated(const fs::path& root) {
    // Written under Animated/<first>/, each frame once, order.txt in full.
    disk().clear();
    texture_pack::configure({}, root / "dump", {load, save, nullptr});
    CHECK(texture_pack::dumping());
    const auto a = solid(2, 2, 1);
    const auto b = solid(2, 2, 2);

    const std::vector<std::uint64_t> order{
        texture_pack::image_hash(a), texture_pack::image_hash(b), texture_pack::image_hash(a)
    };
    const std::vector<const Rgba8Image*> images{&a, &b, &a};

    texture_pack::dump_animated(order, images);
    CHECK(disk().size() == 2);
    const fs::path list =
        root / "dump" / "Animated" / texture_pack::file_name(order[0]).substr(0, 16) / "order.txt";
    std::ifstream in(list);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

    CHECK(text.find(texture_pack::file_name(order[1])) != std::string::npos);
    texture_pack::dump_animated(order, images);
    CHECK(disk().size() == 2);
}

// Textures made anew each tick are found live and not dumped; a cycle and slow changes are not.
void test_live() {
    using texture_pack::LiveWatch;
    LiveWatch watch;
    std::uint64_t tick = 100;

    // A new texture every tick: live at the kLiveTicks-th, which gives back all the earlier ones.
    for (std::uint64_t hash = 1; hash < LiveWatch::kLiveTicks; ++hash) {
        const auto seen = watch.see(1, hash, ++tick);

        CHECK(!seen.live && seen.undump.empty());
    }

    auto seen = watch.see(1, 1000, ++tick);

    CHECK(seen.live && seen.undump.size() == LiveWatch::kLiveTicks);
    seen = watch.see(1, 1001, tick += 2);
    CHECK(seen.live && seen.undump.empty());
    // After a pause the place is watched afresh.
    tick += LiveWatch::kMaxGap + 1;
    CHECK(!watch.see(1, 1002, tick).live);

    bool any = false;

    // A cycle's frames come back (made again after being dropped): only its new ones count.
    for (int round = 0; round < 20; ++round) {
        // Twenty rounds of a cycle of 32 textures.
        for (std::uint64_t hash = 1; hash <= 32; ++hash) {
            any = any || watch.see(2, hash, tick += 2).live;
        }
    }

    // New textures, but slower than kMaxGap apart (a menu's pages).
    for (std::uint64_t hash = 1; hash < 200; ++hash) {
        any = any || watch.see(3, hash, tick += LiveWatch::kMaxGap + 1).live;
    }

    // Many new textures in one tick (a menu opening) count once.
    for (std::uint64_t hash = 1; hash < 200; ++hash) {
        any = any || watch.see(4, hash, tick).live;
    }

    CHECK(!any);
}

// Checks that a texture is not dumped with `dump` false, and that undump() takes back what this
// run wrote.
void test_live_undump(const fs::path& root) {
    // Not dumped with `dump` false; undump() takes back what this run wrote.
    disk().clear();
    texture_pack::configure({}, root / "live", {load, save, nullptr});
    auto image = solid(2, 2, 7);

    CHECK(!texture_pack::replace(image, {.interface = true, .dump = false}) && disk().empty());
    CHECK(!texture_pack::replace(image, {.interface = true}) && disk().size() == 1);
    const std::uint64_t hash = texture_pack::image_hash(image);

    texture_pack::undump(std::span(&hash, 1));
    // Forgotten: met again, it is written again.
    disk().clear();
    CHECK(!texture_pack::replace(image, {.interface = true}) && disk().size() == 1);
    // A held texture that settled is dumped once, by its own hash.
    disk().clear();
    texture_pack::undump(std::span(&hash, 1));
    texture_pack::dump_picture(image, {.interface = true});
    texture_pack::dump_picture(image, {.interface = true});
    CHECK(disk().size() == 1 && disk().contains("Interface/" + texture_pack::file_name(hash)));
}

// Fake KTX2 and SVG readers: a KTX2 is red 100, with one level of blocks in the format asked, an
// SVG red 50 at the size asked; a file whose name holds "bad" cannot be read.
std::optional<texture_pack::Picture> load_ktx2(const fs::path& file, BlockFormat blocks) {
    // A name with "bad" in it stands for a file that cannot be read.
    if (file.string().find("bad") != std::string::npos) {
        return std::nullopt;
    }

    texture_pack::Picture picture{solid(4, 4, 100), nullptr};

    // Blocks are only made when the caller asked for a block format.
    if (blocks != BlockFormat::None) {
        auto compressed = std::make_shared<CompressedImage>();

        compressed->format = blocks;
        compressed->width = 4;
        compressed->height = 4;
        compressed->levels.emplace_back(block_bytes(4, 4));
        picture.blocks = std::move(compressed);
    }

    return picture;
}

// Returns an SVG drawn at `width` x `height`, red 50; nothing when the name holds "bad".
std::optional<Rgba8Image> load_svg(const fs::path& file, int width, int height) {
    return file.string().find("bad") != std::string::npos
               ? std::nullopt
               : std::optional(solid(width * 4, height * 4, 50));
}

// Checks that a KTX2's blocks, in the format the GPU was found to read, come with `texture`'s
// replacement, and none by default.
void check_ktx2_blocks(const Rgba8Image& texture) {
    // Its blocks, in the format the GPU was found to read, come with it; none by default.
    texture_pack::Replacement found;
    auto image = texture;

    CHECK(texture_pack::replace(image, {}, &found) && found.blocks == nullptr);
    texture_pack::set_block_format(BlockFormat::Bc7);
    image = texture;
    CHECK(
        texture_pack::replace(image, {}, &found) && found.blocks != nullptr
        && found.blocks->format == BlockFormat::Bc7 && found.blocks->bytes() == 16
    );
    texture_pack::set_block_format(BlockFormat::None);
}

// One texture with several pictures: the SVG wins, then the KTX2, then the PNG; one that cannot be
// read gives way to the next, and a pack of PNGs alone is read as before.
void test_still_kinds(const fs::path& root) {
    fs::remove_all(root);
    fs::create_directories(root / "good");
    fs::create_directories(root / "bad");
    const auto texture = solid(2, 2, 7);

    const std::string hash =
        texture_pack::file_name(texture_pack::image_hash(texture)).substr(0, 16);
    disk().clear();
    disk()[hash + ".png"] = solid(8, 8, 200);
    const texture_pack::Io io{load, save, nullptr, load_ktx2, load_svg};

    const auto replaced = [&](std::uint8_t red, int width) {
        auto image = texture;
        return texture_pack::replace(image) && image.pixels[0] == red && image.width == width;
    };

    std::ofstream(root / "good" / (hash + ".png")) << "png";
    std::ofstream(root / "good" / (hash + ".ktx2")) << "ktx2";
    std::ofstream(root / "good" / (hash + ".svg")) << "svg";
    texture_pack::configure(root, {}, io);
    CHECK(replaced(50, 8));  // the SVG, drawn for the 2x2 texture

    fs::remove(root / "good" / (hash + ".svg"));
    texture_pack::configure(root, {}, io);
    CHECK(replaced(100, 4));  // the KTX2
    check_ktx2_blocks(texture);

    // An SVG and a KTX2 that cannot be read, in another folder: the PNG is used, every time.
    fs::remove(root / "good" / (hash + ".ktx2"));
    std::ofstream(root / "bad" / (hash + ".svg")) << "svg";
    std::ofstream(root / "bad" / (hash + ".ktx2")) << "ktx2";
    texture_pack::configure(root, {}, io);
    CHECK(replaced(200, 8));
    CHECK(replaced(200, 8));

    // A port without the readers (null) uses the PNG; other kinds alone replace nothing.
    texture_pack::configure(root, {}, {load, save});
    CHECK(replaced(200, 8));
    fs::remove(root / "good" / (hash + ".png"));
    texture_pack::configure(root, {}, {load, save});
    auto image = texture;

    CHECK(!texture_pack::replace(image) && image.width == 2);

    // Upper-case or other extensions are not pictures of a pack.
    fs::remove_all(root / "bad");
    std::ofstream(root / "good" / (hash + ".SVG")) << "svg";
    std::ofstream(root / "good" / (hash + ".dds")) << "dds";
    texture_pack::configure(root, {}, io);
    image = texture;
    CHECK(!texture_pack::replace(image));
    fs::remove_all(root);
}

// Counts the reads, to see which replacements read their file again.
int& reads() {
    static int count = 0;

    return count;
}

// Reads `file` as load does, and counts the read.
std::optional<Rgba8Image> counted_load(const fs::path& file) {
    ++reads();
    return load(file);
}

// Checks that `hud`'s picture met again while playing is read once, `wall`'s each time its level
// loads, and a new pack reads its files again.
void check_read_once_while_playing(
    const fs::path& root, const Rgba8Image& hud, const Rgba8Image& wall
) {
    disk().clear();

    // Both textures get a replacement picture in the pack, 16 texels square.
    for (const auto& texture : {hud, wall}) {
        const std::string name = texture_pack::file_name(texture_pack::image_hash(texture));

        std::ofstream(root / name) << "png";
        disk()[name] = solid(16, 16, 250);
    }

    texture_pack::configure(root, {}, {counted_load, save});
    reads() = 0;

    // The HUD's texture met three times while playing.
    for (int i = 0; i < 3; ++i) {
        auto image = hud;

        CHECK(texture_pack::replace(image, {.interface = true}) && image.width == 16);
        CHECK(image.pixels[0] == 250);
    }

    CHECK(reads() == 1);

    // The wall's texture loaded with the level twice.
    for (int i = 0; i < 2; ++i) {
        auto image = wall;

        CHECK(texture_pack::replace(image, {.level = 1}) && image.width == 16);
    }

    CHECK(reads() == 3);
    // A new pack reads its files again.
    texture_pack::configure(root, {}, {counted_load, save});
    auto image = hud;

    CHECK(texture_pack::replace(image, {.interface = true}) && reads() == 4);
}

// Checks reading ahead: at a level's load the HUD's picture, not a dump's Planets/ folder; and a
// level's pictures read together, what it did not ask for freed.
void check_read_ahead(const fs::path& root, const Rgba8Image& hud, const Rgba8Image& wall) {
    // Read ahead while a level loads: the HUD's picture, not a dump's Planets/ folder; its first
    // showing then reads nothing.
    fs::create_directories(root / "Planets" / "Oozla");
    fs::rename(
        root / texture_pack::file_name(texture_pack::image_hash(wall)),
        root / "Planets" / "Oozla" / texture_pack::file_name(texture_pack::image_hash(wall))
    );
    texture_pack::configure(root, {}, {counted_load, save});
    reads() = 0;
    texture_pack::preload();
    texture_pack::finish_preload();
    CHECK(reads() == 1);
    auto image = hud;

    CHECK(texture_pack::replace(image, {.interface = true}) && image.width == 16 && reads() == 1);
    image = wall;
    CHECK(texture_pack::replace(image, {.level = 1}) && reads() == 2);
    texture_pack::preload();  // nothing left to read
    texture_pack::finish_preload();
    CHECK(reads() == 2);

    // A level's pictures read together ahead: its texture then reads nothing, and what it did not
    // ask for is freed.
    texture_pack::configure(root, {}, {counted_load, save});
    reads() = 0;
    const std::vector<texture_pack::TextureId> level{
        {texture_pack::image_hash(wall), 2, 2}, {texture_pack::image_hash(hud), 2, 2}
    };
    texture_pack::read_level_pictures(level);
    CHECK(reads() == 2);
    image = wall;
    CHECK(texture_pack::replace(image, {.level = 1}) && image.width == 16 && reads() == 2);
    texture_pack::drop_level_pictures();
    image = hud;
    CHECK(texture_pack::replace(image, {.interface = true}) && reads() == 3);
}

// Checks the play list: a run learns the HUD's picture, and the next reads ahead only that one.
void check_play_list(const fs::path& root, const Rgba8Image& hud, const Rgba8Image& wall) {
    // The play list: a run learns the HUD's picture; the next reads ahead only that one, even
    // with a level's picture lying beside it outside Planets/.
    const fs::path list = root / "list" / "play.txt";

    fs::rename(
        root / "Planets" / "Oozla" / texture_pack::file_name(texture_pack::image_hash(wall)),
        root / texture_pack::file_name(texture_pack::image_hash(wall))
    );
    texture_pack::configure(root, {}, {counted_load, save});
    texture_pack::set_play_list(list);
    auto image = hud;

    CHECK(texture_pack::replace(image, {.interface = true}));
    CHECK(fs::exists(list));
    texture_pack::configure(root, {}, {counted_load, save});
    texture_pack::set_play_list(list);
    reads() = 0;
    texture_pack::preload();
    texture_pack::finish_preload();
    CHECK(reads() == 1);
    image = hud;
    CHECK(texture_pack::replace(image, {.interface = true}) && reads() == 1);
}

// Checks reading later: the first ask keeps the original while the picture is read in the
// background, and a PNG read before the block format is known is kept after it is set.
void check_read_later(const fs::path& root, const Rgba8Image& hud) {
    // Later: the first ask keeps the original and reads the picture in the background; once kept,
    // the next ask gets it without reading.
    texture_pack::configure(root, {}, {counted_load, save});
    reads() = 0;
    const std::uint64_t version = texture_pack::kept_version();
    auto image = hud;

    CHECK(!texture_pack::replace(image, {.interface = true, .later = true}) && image.width == 2);
    texture_pack::finish_preload();
    // (The reader then goes on with the pack's other pictures.)
    CHECK(reads() >= 1 && texture_pack::kept_version() != version);
    const int after_reader = reads();

    CHECK(texture_pack::is_kept(texture_pack::image_hash(hud)));
    image = hud;
    CHECK(texture_pack::replace(image, {.interface = true, .later = true}) && image.width == 16);
    CHECK(reads() == after_reader);

    // Read ahead before the game learns the GPU's block format: a PNG has no blocks, so it is
    // still used after the format is set, without reading it again.
    texture_pack::set_block_format(BlockFormat::None);
    texture_pack::configure(root, {}, {counted_load, save});
    texture_pack::preload();
    texture_pack::finish_preload();
    texture_pack::set_block_format(BlockFormat::Bc7);
    reads() = 0;
    CHECK(texture_pack::is_kept(texture_pack::image_hash(hud)));
    image = hud;
    CHECK(texture_pack::replace(image, {.interface = true, .later = true}) && image.width == 16);
    CHECK(reads() == 0);
    texture_pack::set_block_format(BlockFormat::None);
}

// A picture met again while playing is read once; a level's texture is read each time it loads.
void test_kept_pictures(const fs::path& root) {
    fs::remove_all(root);
    fs::create_directories(root);
    const auto hud = solid(2, 2, 40);
    const auto wall = solid(2, 2, 41);

    check_read_once_while_playing(root, hud, wall);
    check_read_ahead(root, hud, wall);
    check_play_list(root, hud, wall);
    check_read_later(root, hud);
    fs::remove_all(root);
}

// Stops changing RGB beneath zero alpha from filling a dump, without dropping faint or RGB-only
// pictures.
void test_empty_alpha_dump(const fs::path& root) {
    disk().clear();
    texture_pack::configure({}, root / "blank", {load, save});
    // A 64x64 synthetic image changes through 256 invisible colours, as a live upload can.
    constexpr int kSide = 64;
    constexpr unsigned kColours = 256;
    Rgba8Image image(kSide, kSide);

    // Replacement identity and source texels must stay intact even when no PNG is exported.
    for (unsigned colour = 0; colour < kColours; ++colour) {
        image.pixels[0] = static_cast<std::uint8_t>(colour);
        const std::uint64_t original = texture_pack::image_hash(image);
        texture_pack::Replacement found;

        CHECK(!texture_pack::replace(image, {.interface = true, .skip_empty_alpha = true}, &found));
        CHECK(found.hash == original);
        CHECK(texture_pack::image_hash(image) == original);
    }

    CHECK(disk().empty());
    image.pixels.back() = 1;
    const std::string faint = texture_pack::file_name(texture_pack::image_hash(image));

    CHECK(!texture_pack::replace(image, {.interface = true, .skip_empty_alpha = true}));
    CHECK(disk().size() == 1 && disk().contains("Interface/" + faint));
    image.pixels.back() = 0;
    const std::string rgb = texture_pack::file_name(texture_pack::image_hash(image));

    CHECK(!texture_pack::replace(image, {.interface = true}));
    CHECK(disk().size() == 2 && disk().contains("Interface/" + rgb));
}

// An opaque picture with alpha 0 (rac1's legal screen) is dumped with alpha 128, under its own
// hash.
void test_opaque_dump(const fs::path& root) {
    disk().clear();
    texture_pack::configure({}, root / "opaque", {load, save});
    Rgba8Image image(2, 2);

    image.pixels[0] = 90;
    const std::uint64_t original = texture_pack::image_hash(image);

    CHECK(!texture_pack::replace(image, {.interface = true, .opaque = true}));
    CHECK(texture_pack::image_hash(image) == original && image.pixels[3] == 0);
    const auto dumped = disk().find("Interface/" + texture_pack::file_name(original));

    CHECK(dumped != disk().end());
    CHECK(dumped->second.pixels[0] == 90);

    // Every pixel of the dump.
    for (std::size_t a = 3; a < dumped->second.pixels.size(); a += 4) {
        CHECK(dumped->second.pixels[a] == 0x80);
    }
}

// A picture is looked for by the name the caller gives, whatever the image's own hash, and is not
// dumped then unless asked.
void test_older_name(const fs::path& root) {
    disk().clear();
    constexpr std::uint64_t kName = 0x727338c69845d62eull;
    const std::string name = texture_pack::file_name(kName);
    const fs::path pack = root / "pack";
    std::error_code error;

    fs::create_directories(pack, error);
    CHECK(!error);
    CHECK(std::ofstream(pack / name).put('x').good());
    disk()[name] = solid(4, 2, 200);
    texture_pack::configure(pack, root / "dump", {load, save});
    Rgba8Image image(2, 1);
    Rgba8Image other(2, 1);

    CHECK(texture_pack::replace(image, {.interface = true, .dump = false, .name = kName}));
    CHECK(image.width == 4 && image.pixels[0] == 200);
    CHECK(!texture_pack::replace(other, {.interface = true, .dump = false}));
    CHECK(disk().size() == 1);
}

// Keeps existing replacements of transparent source images addressable by their original hashes.
void test_transparent_pack_lookup(const fs::path& root) {
    disk().clear();
    // Two-by-two synthetic pictures keep this file-lookup fixture small.
    Rgba8Image blank(2, 2);
    const std::string name = texture_pack::file_name(texture_pack::image_hash(blank));
    const fs::path pack = root / "pack";
    std::error_code error;

    fs::create_directories(pack, error);
    CHECK(!error);
    CHECK(std::ofstream(pack / name).put('x').good());
    disk()[name] = solid(2, 2, 200);
    texture_pack::configure(pack, root / "dump", {load, save});
    CHECK(texture_pack::replace(blank, {.interface = true, .skip_empty_alpha = true}));
    CHECK(blank.pixels[0] == 200);
    CHECK(!disk().contains("Interface/" + name));
}

// Retains blank frames in explicit animation cycles, where they can make an effect blink.
void test_blank_animation_frames(const fs::path& root) {
    disk().clear();
    texture_pack::configure({}, root, {load, save});
    // A two-frame, two-by-two synthetic animation alternates between blank and lit.
    Rgba8Image blank(2, 2);
    const Rgba8Image lit = solid(2, 2, 100);

    const std::vector<std::uint64_t> order{
        texture_pack::image_hash(blank), texture_pack::image_hash(lit)
    };
    const std::vector<const Rgba8Image*> images{&blank, &lit};

    CHECK(
        !texture_pack::replace(blank, {.interface = true, .skip_empty_alpha = true})
        && disk().empty()
    );
    texture_pack::dump_animated(order, images);
    const std::string name = texture_pack::file_name(order[0]);

    CHECK(disk().size() == 2 && disk().contains(name.substr(0, 16) + "/" + name));
    const fs::path folder = root / texture_pack::dump_folder({.cycle = order[0]});
    std::ifstream in(folder / "order.txt");
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

    CHECK(text.find(name) != std::string::npos);
}

// Checks that the hash takes the size and every texel, and the name is 16 hex digits.
void test_hash_and_name() {
    const auto small = solid(2, 2, 10);

    // The hash takes the size and every texel; the name is 16 hex digits.
    CHECK(texture_pack::image_hash(small) == texture_pack::image_hash(solid(2, 2, 10)));
    CHECK(texture_pack::image_hash(small) != texture_pack::image_hash(solid(2, 2, 11)));
    CHECK(texture_pack::image_hash(solid(4, 1, 10)) != texture_pack::image_hash(solid(1, 4, 10)));
    const std::string name = texture_pack::file_name(texture_pack::image_hash(small));

    CHECK(name.size() == 20 && name.ends_with(".png"));
}

// Checks that a pack in `pack` replaces a texture at its size, keeps it when its file cannot be
// read, and that the dump writes each texture once into its origin's folder.
void test_replace_and_dump(const fs::path& pack) {
    const auto small = solid(2, 2, 10);
    const std::string name = texture_pack::file_name(texture_pack::image_hash(small));

    // A pack folder with that name (and a file that is not one) replaces the texture at its size.
    fs::create_directories(pack / "sub");
    std::ofstream(pack / "sub" / name) << "png";
    std::ofstream(pack / "notes.txt") << "not a texture";
    disk()[name] = solid(8, 8, 200);
    texture_pack::configure(pack, {}, {load, save});
    auto image = small;

    CHECK(texture_pack::replace(image) && image.width == 8 && image.pixels[0] == 200);
    auto other = solid(2, 2, 99);

    CHECK(!texture_pack::replace(other) && other.width == 2);

    // A pack file that cannot be read keeps the original.
    disk().clear();
    texture_pack::configure(pack, {}, {load, save});
    image = small;
    CHECK(!texture_pack::replace(image) && image.width == 2);

    // The dump writes each texture once, by the name a pack uses, into its origin's folder.
    disk().clear();
    texture_pack::configure({}, pack / "dump", {load, save});
    image = small;
    CHECK(!texture_pack::replace(image, {.interface = true}));
    CHECK(disk().size() == 1 && disk().contains("Interface/" + name));
    disk().clear();
    CHECK(!texture_pack::replace(image, {.interface = true}) && disk().empty());
}

// Checks that a level's texture is dumped under its planet, and moves to Shared/ when another
// planet has it, also in a later run.
void test_dump_folders(const fs::path& pack) {
    // A level's texture goes under its planet, and moves to Shared/ when another planet has it.
    const auto planet = [](int level) {
        return level == 1 ? std::string("Oozla") : std::string("Bad/Name:");
    };
    disk().clear();
    texture_pack::configure({}, pack / "dump2", {load, save}, planet);
    CHECK(texture_pack::dump_folder({.interface = true}) == "Interface");
    CHECK(texture_pack::dump_folder({.level = 1}) == fs::path("Planets") / "Oozla");
    CHECK(texture_pack::dump_folder({.level = 2}) == fs::path("Planets") / "Bad Name");
    CHECK(texture_pack::dump_folder({}) == "Shared");
    auto world = solid(4, 4, 30);
    const std::string world_name = texture_pack::file_name(texture_pack::image_hash(world));

    CHECK(!texture_pack::replace(world, {.level = 1}));
    CHECK(disk().contains("Planets/Oozla/" + world_name));
    // The fake wrote nothing; a file for the move to find.
    std::ofstream(pack / "dump2" / "Planets" / "Oozla" / world_name) << "png";
    CHECK(!texture_pack::replace(world, {.level = 1}));  // the same planet: stays
    CHECK(fs::exists(pack / "dump2" / "Planets" / "Oozla" / world_name));
    CHECK(!texture_pack::replace(world, {.level = 3}));  // another planet: shared
    CHECK(fs::exists(pack / "dump2" / "Shared" / world_name));
    CHECK(!fs::exists(pack / "dump2" / "Planets" / "Oozla" / world_name));

    // A later run knows what the folder has: nothing is written again, a move still happens.
    disk().clear();
    fs::create_directories(pack / "dump2" / "Planets" / "Oozla");
    auto later = solid(4, 4, 31);
    const std::string later_name = texture_pack::file_name(texture_pack::image_hash(later));

    std::ofstream(pack / "dump2" / "Planets" / "Oozla" / later_name) << "png";
    texture_pack::configure({}, pack / "dump2", {load, save}, planet);
    CHECK(!texture_pack::replace(later, {.level = 1}) && disk().empty());
    CHECK(!texture_pack::replace(later, {.level = 5}) && disk().empty());
    CHECK(fs::exists(pack / "dump2" / "Shared" / later_name));
}

// Checks that with no pack and no dump nothing happens.
void test_no_pack_and_no_dump() {
    auto image = solid(2, 2, 10);

    // No pack and no dump: nothing happens.
    texture_pack::configure({}, {}, {load, save});
    CHECK(!texture_pack::replace(image));
    CHECK(!texture_pack::dumping());
}

}  // namespace

// Runs synthetic texture-pack lookup, export, animation and cache regressions.
int main() {
    const fs::path pack = fs::temp_directory_path() / "openrac_texture_pack_test";

    test_hash_and_name();
    fs::remove_all(pack);
    test_replace_and_dump(pack);
    test_dump_folders(pack);
    test_no_pack_and_no_dump();
    test_frame_at();
    test_kept_pictures(pack / "kept");
    test_still_kinds(pack / "kinds");
    test_folders(pack / "folders");
    test_animated_pack(pack);
    test_cycles();
    test_dump_animated(pack);
    test_live();
    test_live_undump(pack);
    test_empty_alpha_dump(pack / "empty-alpha");
    test_opaque_dump(pack / "opaque");
    test_transparent_pack_lookup(pack / "transparent-pack");
    test_older_name(pack / "older-name");
    test_blank_animation_frames(pack / "blank-animation");
    fs::remove_all(pack);

    return test::result();
}
