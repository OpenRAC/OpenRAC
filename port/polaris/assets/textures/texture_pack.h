// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Texture packs (docs/port/TEXTURE_PACKS.md): a folder of pictures (PNG, KTX2 or SVG), each named
// by the hash of the texture it replaces (its size and RGBA texels as the port converted them), at
// any size. When one texture has several, the SVG wins, then the KTX2, then the PNG; one that
// cannot be read gives way to the next. The level's textures
// (polaris/features/scene/level_pictures.cpp) and the 2D layer's uploads (texture_uploads.cpp) both
// ask here.
// With a dump folder, textures are written once, by the same name, for pack makers. A caller
// that knows empty alpha hides the texture may omit blank pictures; animation frames are kept.
// Pictures are sorted into folders a player can find their way in: Interface/ (HUD, menus, font),
// Planets/<planet>/ (a level's own textures) and Shared/ (those met on more than one planet).
//
// A replacement can be animated: a folder named by the hash holding frames not named by a hash
// (0001.png, 0002.png...) and an optional animation.json, or a <hash>.gif. Its frames are picked
// by the game's tick (frame_at), so they pause with the game and look the same at any frame rate.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "polaris/assets/textures/texture.h"

namespace openrac::renderer::texture_pack {

// How an animated replacement goes on after its last frame.
enum class AnimationMode : std::uint8_t {
    Loop,      // back to the first frame (the default)
    PingPong,  // backwards to the first, then forwards again
    Once,      // stays on the last frame
};

// An animated replacement: its frames, all of one size, and how long each is shown.
struct Animation {
    std::vector<Rgba8Image> frames;            // The frames, in order.
    std::vector<std::uint32_t> durations_us;   // Per frame, in microseconds, never 0.
    AnimationMode mode = AnimationMode::Loop;  // How the frames run on after the last.

    // The texels the frames hold, in bytes.
    [[nodiscard]] std::size_t bytes() const;
};

// The game's ticks a second, the clock animations run by (program.h's tick_rate: every version).
inline constexpr std::uint32_t kTicksPerSecond = 60;

// The frames a second of a folder without animation.json, or one that names none.
inline constexpr double kDefaultFps = 10.0;

// The texels all loaded animations may hold together: one past it is refused (its first frame is
// used as a still picture), so a pack cannot fill the memory.
inline constexpr std::size_t kMaxAnimationBytes = std::size_t{256} << 20;

// The bytes of still pictures kept after they are read, for textures met while playing (the 2D
// layer, effects, particles). The game converts those again each time they come back on screen;
// reading a big PNG or KTX2 again each time stalls the frame. The least recently used go first.
// Less on Android, where phones have less memory.
#if defined(__ANDROID__)
inline constexpr std::size_t kMaxKeptPictureBytes = std::size_t{512} << 20;
#else
inline constexpr std::size_t kMaxKeptPictureBytes = std::size_t{1024} << 20;
#endif

// The frame `animation` shows `ticks` game ticks after it started.
std::size_t frame_at(const Animation& animation, std::uint64_t ticks);

// A still picture of the pack: its texels and, for a KTX2 transcoded to the GPU's block format,
// the same picture in blocks with its mip levels (the GPU keeps those, the CPU reads `image`).
struct Picture {
    Rgba8Image image;                               // The texels.
    std::shared_ptr<const CompressedImage> blocks;  // The blocks, or null.
};

// Reading and writing pictures, from the program (the renderer itself links no image library).
struct Io {
    // A PNG's texels; null: no picture is read.
    std::optional<Rgba8Image> (*load)(const std::filesystem::path& file) = nullptr;
    // Writes a PNG, false when it cannot; null: nothing is dumped.
    bool (*save)(const std::filesystem::path& file, const Rgba8Image& image) = nullptr;
    // A GIF's frames and their delays (mode Loop); null: GIFs are not read.
    std::optional<Animation> (*load_gif)(const std::filesystem::path& file) = nullptr;
    // A KTX2 picture, in blocks of `blocks` too when it can be (polaris/assets/textures/pack_pictures.h);
    // null: KTX2 files are not read.
    std::optional<Picture> (*load_ktx2)(const std::filesystem::path& file, BlockFormat blocks) =
        nullptr;
    // An SVG drawn for a texture of width x height (pack_pictures.h); null: SVGs are not read.
    std::optional<Rgba8Image> (*load_svg)(
        const std::filesystem::path& file, int width, int height
    ) = nullptr;
};

// The animation in folder `folder`: its frames in order (every PNG named by digits but not by a
// hash), at the fps and mode of its animation.json. Nothing, with `why` set, when it has no frame,
// a frame cannot be read or the frames differ in size.
std::optional<Animation> load_folder(
    const std::filesystem::path& folder, const Io& io, std::string& why
);

// Where a texture was met, which picks its dump folder.
struct Origin {
    bool interface = false;  // the 2D layer's uploads (texture_uploads.cpp)
    int level =
        -1;  // a level's own texture (polaris/features/scene/level_pictures.cpp): the game's level number
    std::uint64_t cycle = 0;  // a frame of a texture the game cycles: the cycle's first hash
    // A picture not read yet is read in the background, first of all, and the original is kept
    // for now (replace() gives false); the caller converts the texture again once it is
    // (kept_version()). For a caller that can, so that no frame waits for the disk.
    bool later = false;
    // False: not dumped (a texture the game makes anew each tick, LiveWatch).
    bool dump = true;
    // True only when the caller knows zero-alpha texels cannot contribute colour to this draw.
    bool skip_empty_alpha = false;
    // True when the texture is drawn without its alpha (an opaque picture): its dump gets alpha
    // 128 (opaque) everywhere, so a picture whose alpha is all 0 does not come out blank. The
    // hash and the file name stay those of the original.
    bool opaque = false;
    // A picture of the same size written to the dump in its place (a glyph atlas with the game's
    // own keys drawn in, so pack makers see them); the file name stays the original's.
    const Rgba8Image* dumped = nullptr;
    // The name the pack's picture is looked for by, when it is not the image's own hash: an older
    // picture of the same thing (0: the image's own).
    std::uint64_t name = 0;
};

// A level's name for its dump folder (the game's planet table); nullptr or an empty name gives
// "Level <number>".
using LevelNamer = std::string (*)(int level);

// The pack's folder (empty or missing: none) and the dump folder (empty: no dump). The pack's
// file names, and those already in the dump folder, are read once here.
void configure(
    const std::filesystem::path& pack,
    const std::filesystem::path& dump,
    Io io,
    LevelNamer level_name = nullptr
);

// The dump's folder, relative to the dump folder, for a texture met there: "Interface",
// "Planets/<name>" or, with no level, "Shared"; a frame of a cycle, "Animated/<first hash>".
// Characters no file system takes become spaces.
std::filesystem::path dump_folder(const Origin& origin);

// The 64-bit hash a texture is known by (FNV-1a over its width, height and texels).
std::uint64_t image_hash(const Rgba8Image& image);

// Its file name: 16 lowercase hex digits and ".png".
std::string file_name(std::uint64_t hash);

// What replace() found for a texture.
struct Replacement {
    std::uint64_t hash = 0;                      // the original's hash; 0 with no pack and no dump
    std::shared_ptr<const Animation> animation;  // its frames, when the replacement is animated
    std::shared_ptr<const CompressedImage> blocks;  // the picture in blocks, from a KTX2
    // The pack's picture is being read in the background (Origin::later): the caller draws the
    // original and asks again once is_kept(hash).
    bool queued = false;
};

// Starts reading the pack's pictures for textures met while playing (not a level's, not SVGs)
// on a thread of its own, smallest first, so that their first showing does not wait for the disk.
// Called at the start and when a level has loaded. It never pushes a kept picture out
// (kMaxKeptPictureBytes).
// Any thread.
void preload();

// The file that lists the pack's pictures met while playing (HUD, menus, effects), learnt as they
// show. Once it lists some, preload() reads only those, so the textures of planets not loaded
// yet stay on disk even in a pack without Planets/ folders. Empty: nothing is learnt. Call it
// after configure().
void set_play_list(const std::filesystem::path& file);

// Changes whenever a picture is newly kept in memory: a caller of replace() with `later` then
// converts again the textures whose picture is_kept().
std::uint64_t kept_version();
// Returns whether the picture of `hash` is kept in memory now.
bool is_kept(std::uint64_t hash);

// Waits until the reading preload() started has ended (tests).
void finish_preload();

// A texture by its hash (image_hash()) and size.
struct TextureId {
    std::uint64_t hash = 0;  // Its image_hash().
    int width = 0;           // Width in texels.
    int height = 0;          // Height in texels.
};

// Whether the pack has any picture (a level then looks for its textures in it ahead).
bool has_pictures();

// Reads the pack's still pictures of a level's textures on several threads at once, before the
// level asks for them one by one (replace() with a level's origin takes them from here). Those it
// does not ask for are freed by drop_level_pictures(). Any thread.
void read_level_pictures(std::span<const TextureId> textures);
// Frees the pictures read_level_pictures() read that the level did not ask for.
void drop_level_pictures();

// The block format a KTX2 is transcoded to (the window sets the one the GPU reads, from
// TexturePool::gpu_block_format); None, the default: RGBA8 only. Any thread.
void set_block_format(BlockFormat format);

// `image` replaced by the pack's picture of it, when the pack has one (true); dumped first when
// dumping, into the folder of `origin`. A level's texture already dumped under another planet
// moves to Shared/. A pack file that cannot be read leaves the image as it was. An animated
// replacement gives its first frame here and all of them in `found` (a caller without `found`
// draws the first frame as a still picture).
bool replace(Rgba8Image& image, const Origin& origin = {}, Replacement* found = nullptr);

// Whether textures are being dumped (a dump folder was configured).
bool dumping();

// Shows or hides the pack's pictures (a key compares the pack with the game): while hidden,
// replace() finds none and dumping goes on. shown_version() is one more each change, so the
// texture pool converts its textures again. Any thread.
void set_shown(bool shown);
// Returns whether the pack's pictures are shown.
bool shown();
// Returns a number that changes with every set_shown() that changes it.
std::uint64_t shown_version();

// Writes the frames of a texture the game cycles in dump_folder({.cycle = first hash}): each as
// <hash>.png, the name a pack uses, and order.txt listing one cycle in the order the game shows it
// (a frame shown twice in it is listed twice). `images` matches `order`; a null one is listed but
// not written. Once per first hash.
void dump_animated(std::span<const std::uint64_t> order, std::span<const Rgba8Image* const> images);

// Dumps `image` (the original, as replace() would have) into the folder of `origin`, if it is not
// dumped yet: a texture held back by LiveWatch that then stayed on the screen.
void dump_picture(const Rgba8Image& image, const Origin& origin);

// Removes the dump files of `hashes` that this run wrote (a texture found to be made anew each
// tick, LiveWatch). Files from an earlier run stay.
void undump(std::span<const std::uint64_t> hashes);

// Finds the textures the game makes anew while it runs (fades, a picture drawn into a texture,
// colours changed each tick): per place, a new texture on most ticks, never one seen there
// before. No pack can replace these (each has a name of its own), so the dump skips them. A cycle
// is not one: it shows the same few textures again (CycleWatch).
class LiveWatch {
public:
    // New textures at one place, each at most kMaxGap ticks after the one before, on kLiveTicks
    // ticks: the place is live. Twice the longest cycle, whose frames are all new once.
    static constexpr std::uint64_t kMaxGap = 4;
    static constexpr std::size_t kLiveTicks = 64;

    // What see() found.
    struct Seen {
        bool live = false;                  // `hash` is a live texture, not dumped.
        std::vector<std::uint64_t> undump;  // The place's earlier textures, now known to be live.
    };

    // `hash` converted at `place` on tick `tick`.
    Seen see(std::uint64_t place, std::uint64_t hash, std::uint64_t tick);

private:
    // What one place has shown.
    struct Place {
        std::set<std::uint64_t> hashes;  // The textures of the current run.
        std::uint64_t last_tick = 0;     // The last new one's tick.
        std::size_t ticks = 0;           // Ticks with a new one in the current run.
        bool live = false;               // True once the place is found live.
    };

    // Each place's record, by place.
    std::unordered_map<std::uint64_t, Place> m_places;
};

// Finds the textures the game cycles in one place: per slot (where a texture is drawn), the
// hashes it showed, change by change. A slot whose latest changes are one sequence of at least two
// different textures twice over, each shown for kMinFrameGap to kMaxFrameGap ticks, cycles. (Two
// textures that take turns every tick are two things drawn in one slot, not an animation.)
class CycleWatch {
public:
    // The shortest and longest a cycle's frame is shown, in ticks, and the most frames a cycle
    // has.
    static constexpr std::uint64_t kMinFrameGap = 2;
    static constexpr std::uint64_t kMaxFrameGap = 120;
    static constexpr std::size_t kMaxCycle = 32;

    // `hash` drawn in `slot` on tick `frame`. Returns one cycle, in the order shown and starting at
    // its lowest hash, the first time the slot is found cycling, else nothing.
    std::optional<std::vector<std::uint64_t>> see(
        std::uint64_t slot, std::uint64_t hash, std::uint64_t frame
    );

private:
    // One slot's latest changes.
    struct Slot {
        std::vector<std::uint64_t> hashes;  // One per change, the oldest first.
        std::vector<std::uint64_t> ticks;   // The tick of each change.
        std::uint64_t last_frame = 0;       // When it was last drawn.
        bool reported = false;              // True once its cycle was reported.
    };

    // Each slot's record, by slot.
    std::unordered_map<std::uint64_t, Slot> m_slots;
};

}  // namespace openrac::renderer::texture_pack
