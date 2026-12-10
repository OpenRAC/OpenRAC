// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Interface texture runs (program/interface_runs.h): the disc reads noted while the game runs,
// the textures' bytes found on the disc at exit and written as a run file, and the export that
// rebuilds the run files' textures from the player's disc. Without a window only the noting of
// reads is built; the rest needs the renderer's texture code.

#include "program/interface_runs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>

#include "assets/disc/sector_map.h"
#include "common/json.h"
#include "common/log.h"
#include "common/wad.h"
#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "program/options.h"

#ifdef OPENRAC_FRONTEND
#include <stb_image_write.h>

#include "renderer/textures/interface_run.h"
#include "renderer/textures/texture_pack.h"
#endif

namespace fs = std::filesystem;

namespace {

// The bytes of a disc sector (documented: the PS2's DVD sectors are 2048 bytes).
constexpr std::uint64_t kSector = 2048;
// How much of the disc is read at once while looking for blobs.
constexpr std::uint64_t kPart = std::uint64_t{32} << 20;
// The most WAD streams an export decompresses at once (a level's is some 30 MB out).
constexpr unsigned kMostThreads = 4;

// The sectors the game read during the run, as cdvd.c reported them.
struct Reads {
    std::mutex lock;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;  // first sector, count
};

// Returns the one record of reads, made on first use so the disc's thread can note into it early.
Reads& reads() {
    static Reads r;

    return r;
}

// True while a run notes the disc's reads. Set by the game's thread, read by the disc's.
std::atomic<bool> g_noting{false};

// `count` sectors from `sector` were read off the disc.
void note_disc_read(unsigned int sector, unsigned int count) {
    // Reads are noted only during a run; an empty read adds nothing.
    if (!g_noting.load(std::memory_order_relaxed) || count == 0) {
        return;
    }

    Reads& r = reads();
    const std::lock_guard guard(r.lock);

    // A streamed file reads on where it stopped: one range grows rather than thousands.
    if (!r.ranges.empty() && r.ranges.back().first + r.ranges.back().second == sector) {
        r.ranges.back().second += count;
        return;
    }

    r.ranges.emplace_back(sector, count);
}

}  // namespace

namespace openrac::program {

#ifdef OPENRAC_FRONTEND

namespace {

namespace run = renderer::interface_run;

// The file a run writes at exit; empty when no run was started. The game's thread only.
fs::path g_run_file;

// A JSON string literal of `text` (UTF-8 kept as it is).
std::string json_quote(std::string_view text) {
    std::string out = "\"";

    // The characters JSON escapes by name, other control characters as \u, the rest as they are.
    for (const char c : text) {
        // Each byte as it is, or its escape.
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            // Any other byte, UTF-8 ones too.
            default:
                // JSON allows no raw control character (below 0x20) in a string.
                if (static_cast<unsigned char>(c) < 0x20) {
                    out += std::format("\\u{:04x}", static_cast<unsigned>(c));
                } else {
                    out += c;
                }
        }
    }

    out += '"';

    return out;
}

// A path as UTF-8 text, for messages and JSON (path::string() is the system's code page on
// Windows, and throws for a name outside it).
std::string utf8(const fs::path& path) {
    const std::u8string text = path.u8string();

    return {text.begin(), text.end()};
}

// Returns `value` as 16 lowercase hex digits, the form of a run file's hashes.
std::string hex(std::uint64_t value) {
    return std::format("{:016x}", value);
}

// Reads 1 to 16 lowercase hex digits; nothing for anything else.
std::optional<std::uint64_t> parse_hex(const std::string& text) {
    // More than 16 digits does not fit in 64 bits.
    if (text.empty() || text.size() > 16) {
        return std::nullopt;
    }

    std::uint64_t value = 0;

    // Each digit is the next 4 bits, the first the highest.
    for (const char c : text) {
        value <<= 4;

        // A decimal digit.
        if (c >= '0' && c <= '9') {
            value |= static_cast<std::uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            // A lowercase letter is 10 to 15; uppercase is not the format's.
            value |= static_cast<std::uint64_t>(c - 'a' + 10);
        } else {
            // Not a hex digit: the text is not a hash.
            return std::nullopt;
        }
    }

    return value;
}

// Returns the export's folder for a texture of `category`.
std::string_view folder_of(run::Category category) {
    // Every category has its folder; the return after the switch is for a value out of range.
    switch (category) {
        case run::Category::Font:
            return "Font";
        case run::Category::Interface:
            return "HUD and menus";
        case run::Category::Effects:
            return "Effects";
    }

    return "HUD and menus";
}

// Where a blob's bytes are on the disc: at a byte of it, or at a byte inside the WAD stream that
// starts at `wad`.
struct Place {
    std::uint64_t size = 0;            // The blob's bytes.
    std::uint64_t at = 0;              // Its first byte, on the disc or inside the WAD stream.
    std::optional<std::uint64_t> wad;  // The WAD stream's first byte on the disc, when in one.
};

// The disc, and its size: nothing is read past its end. A set-up's folder is read through its
// sector map (the disc's files, assets/disc/sector_map.h), an image file as it is.
struct Disc {
    std::unique_ptr<assets::disc::ImageSource> source;  // The opened disc; null when it cannot be.
    std::uint64_t size = 0;                             // Its bytes.

    // Opens the folder or image at `path`; a disc that cannot be opened leaves the source null.
    explicit Disc(const fs::path& path) {
        // The disc's readers throw on a file they cannot read.
        try {
            std::error_code e;

            // A set-up game is a folder of the disc's files, anything else an image.
            source = fs::is_directory(path, e) ? assets::disc::open_sector_map(path)
                                               : assets::disc::open_image_file(path);
            size = source->size();
        } catch (const std::exception&) {
            source.reset();
        }
    }

    // Whether the disc opened and has bytes to read.
    explicit operator bool() const { return source != nullptr && size > 0; }
};

// Reads `size` bytes at byte `at` of the disc; empty when they are not all on it.
std::vector<std::uint8_t> read_at(Disc& disc, std::uint64_t at, std::uint64_t size) {
    // Bytes past the disc's end are not read; the checks are written so they cannot overflow.
    if (size == 0 || at > disc.size || size > disc.size - at) {
        return {};
    }

    std::vector<std::uint8_t> out(size);

    // A read error is the same as bytes not on the disc.
    try {
        disc.source->read(at, out);
    } catch (const std::exception&) {
        return {};
    }

    return out;
}

// The decompressed WAD stream that starts at byte `at` of the disc (with `enough`, only that many
// bytes of it or a few more), or nothing.
std::optional<std::vector<std::uint8_t>> read_wad(
    Disc& disc, std::uint64_t at, std::size_t enough = SIZE_MAX
) {
    const std::vector<std::uint8_t> header = read_at(disc, at, wad::kHeaderBytes);
    const auto size = wad::stream_size(header);

    // Not a WAD header, or one that claims more than a stream can hold.
    if (!size || *size > wad::kDefaultLimit) {
        return std::nullopt;
    }

    const std::vector<std::uint8_t> stream = read_at(disc, at, *size);

    // The stream runs past the disc's end.
    if (stream.empty()) {
        return std::nullopt;
    }

    return wad::decompress(stream, wad::kDefaultLimit, enough);
}

// ---- Finding the blobs on the disc ----

// One blob to find: its hash and key.
struct Needle {
    std::uint64_t hash;  // The blob's hash, its name in the run file.
    run::BlobKey key;    // Its size, anchor and probes, what the search compares.
};

// Finds blobs in the disc's bytes by an 8-byte anchor of each, then its probes, then its hash.
//
// A bit filter of the anchors skips most windows without a map lookup. One instance a search, on
// the thread that runs it.
class Finder {
public:
    // Takes the blobs to look for, `blobs` by hash.
    explicit Finder(const std::map<std::uint64_t, run::BlobKey>& blobs) {
        // Each blob is filed under its anchor, and the anchor's bit is set in the filter.
        for (const auto& [hash, key] : blobs) {
            // Short blobs are left out (kMinBlob).
            if (key.size < kMinBlob) {
                continue;
            }

            m_needles[key.anchor].push_back({hash, key});
            m_longest = std::max<std::uint64_t>(m_longest, key.size);
            // The filter is 64-bit words: the word, then the bit in it.
            m_filter[filter_bit(key.anchor) / 64] |= std::uint64_t{1}
                                                     << (filter_bit(key.anchor) % 64);
            ++m_left;
        }
    }

    // Looks for every blob not found yet in `haystack`; a find is placed by `place` from its
    // offset in `haystack`.
    template <typename PlaceAt>
    void search(std::span<const std::uint8_t> haystack, PlaceAt place) {
        // Everything is found, or the bytes are shorter than one 8-byte window.
        if (m_left == 0 || haystack.size() < 8) {
            return;
        }

        const std::uint8_t* data = haystack.data();
        // The last 8-byte window starts 7 bytes before the end.
        const std::size_t end = haystack.size() - 7;

        // Each byte starts a window, until every blob is found.
        for (std::size_t i = 0; i < end && m_left > 0; ++i) {
            std::uint64_t window = 0;

            std::memcpy(&window, data + i, sizeof window);
            const std::uint32_t bit = filter_bit(window);

            // No anchor has this window's bit: most windows stop here.
            if ((m_filter[bit / 64] & (std::uint64_t{1} << (bit % 64))) == 0) {
                continue;
            }

            const auto found = m_needles.find(window);

            // The bit was shared with another value: no anchor is this window.
            if (found == m_needles.end()) {
                continue;
            }

            // Every blob with this anchor is checked in full.
            for (const Needle& needle : found->second) {
                // Found before, or its start would be before the bytes begin.
                if (m_found.contains(needle.hash) || i < needle.key.anchor_at) {
                    continue;
                }

                const std::size_t start = i - needle.key.anchor_at;
                const std::size_t size = needle.key.size;

                // Whole in the bytes, its probes equal, then its hash: the cheap checks go first.
                if (start + size > haystack.size() || !probes_match(data + start, needle.key)
                    || run::blob_hash(haystack.subspan(start, size)) != needle.hash) {
                    continue;
                }

                m_found.emplace(needle.hash, place(start, needle.key.size));
                --m_left;
            }
        }
    }

    // Whether every blob is found.
    bool done() const { return m_left == 0; }

    // The longest blob looked for: how far a piece read in parts must reach into the next one.
    std::uint64_t longest() const { return m_longest; }

    // The blobs found so far, by hash.
    const std::map<std::uint64_t, Place>& found() const { return m_found; }

private:
    // Blobs shorter than this are not looked for: their bytes are found everywhere.
    static constexpr std::size_t kMinBlob = 32;
    // The filter's size: 2^20 bits (128 KiB), the top 20 bits of the hash below.
    static constexpr std::uint32_t kFilterBits = 1u << 20;

    // Returns the 8 bytes at `at` as one number, in the machine's byte order.
    static std::uint64_t window_at(const std::uint8_t* at) {
        std::uint64_t window = 0;

        std::memcpy(&window, at, sizeof window);
        return window;
    }

    // Returns whether the 8-byte probes of `key` match the bytes from `blob`.
    static bool probes_match(const std::uint8_t* blob, const run::BlobKey& key) {
        // Any probe that differs rules the place out.
        for (std::size_t n = 0; n < run::BlobKey::kProbes; ++n) {
            // The probe at its place in the blob.
            if (window_at(blob + run::probe_at(key.size, n)) != key.probes[n]) {
                return false;
            }
        }

        return true;
    }

    // Returns the filter bit of a window: a multiplicative hash by 2^64 over the golden ratio,
    // its top 20 bits (64 - 44).
    static std::uint32_t filter_bit(std::uint64_t key) {
        return static_cast<std::uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 44);
    }

    // The blobs by their anchor window.
    std::unordered_map<std::uint64_t, std::vector<Needle>> m_needles;
    // One bit an anchor's filter_bit, in 64-bit words.
    std::vector<std::uint64_t> m_filter = std::vector<std::uint64_t>(kFilterBits / 64);
    // The blobs found, by hash.
    std::map<std::uint64_t, Place> m_found;
    // The blobs not found yet.
    std::size_t m_left = 0;
    // The longest blob looked for.
    std::uint64_t m_longest = 0;
};

// Where each blob is on the disc, from the sectors the game read: as they are, then inside each
// WAD stream that starts in them.
std::map<std::uint64_t, Place> locate(
    const fs::path& disc_path,
    const std::map<std::uint64_t, run::BlobKey>& blobs,
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges
) {
    Finder finder(blobs);
    Disc disc(disc_path);

    // No disc: the run file is written with every texture missing.
    if (!disc) {
        log::warn(
            "interface run: {} cannot be read: no texture is placed on the disc", utf8(disc_path)
        );
        return {};
    }

    // The sectors read, joined where they touch or overlap.
    std::sort(ranges.begin(), ranges.end());
    std::vector<std::pair<std::uint64_t, std::uint64_t>> joined;

    // Sorted by first sector, each range joins the last when it starts at or before its end.
    for (const auto& [first, count] : ranges) {
        // Touching or overlapping the last: the last grows to cover both.
        if (!joined.empty() && first <= joined.back().first + joined.back().second) {
            auto& last = joined.back();

            last.second = std::max(last.second, first + count - last.first);
        } else {
            joined.emplace_back(first, count);
        }
    }

    // Read in parts (a long route reads hundreds of megabytes), each reaching past its end by the
    // longest blob so that one lying across the cut is still whole in one part.
    const std::uint64_t disc_size = disc.size;
    const std::uint64_t reach = std::max<std::uint64_t>(finder.longest(), wad::kHeaderBytes);
    std::set<std::uint64_t> streams;

    // Each joined range, read up to the disc's end.
    for (const auto& [first, count] : joined) {
        const std::uint64_t begin = std::min(first * kSector, disc_size);
        const std::uint64_t end = std::min((first + count) * kSector, disc_size);

        // One part of kPart bytes at a time.
        for (std::uint64_t base = begin; base < end; base += kPart) {
            const std::uint64_t own = std::min(kPart, end - base);

            const std::vector<std::uint8_t> bytes =
                read_at(disc, base, std::min(own + reach, disc_size - base));

            // A part that cannot be read is skipped; the rest of the range still is.
            if (bytes.empty()) {
                continue;
            }

            // A find's place is its byte on the disc.
            finder.search(bytes, [&](std::uint64_t at, std::uint64_t size) {
                return Place{size, base + at, std::nullopt};
            });

            // The WAD streams that start here (the magic and a size that is plausible).
            for (std::size_t i = 0; i < own && i + wad::kHeaderBytes <= bytes.size(); ++i) {
                // A stream starts with the letters WAD.
                if (bytes[i] != 'W' || bytes[i + 1] != 'A' || bytes[i + 2] != 'D') {
                    continue;
                }

                const auto size = wad::stream_size(std::span(bytes).subspan(i));

                // A header whose size is not plausible is bytes that look like one.
                if (size && *size <= wad::kDefaultLimit) {
                    streams.insert(base + i);
                }
            }
        }
    }

    // Then inside each WAD stream, until every blob is found.
    for (const std::uint64_t at : streams) {
        // No stream needs decompressing once every blob is placed.
        if (finder.done()) {
            break;
        }

        const auto decompressed = read_wad(disc, at);

        // A stream that does not decompress holds nothing to find.
        if (!decompressed) {
            continue;
        }

        // A find's place is its byte inside the stream that starts at `at`.
        finder.search(*decompressed, [&](std::uint64_t inside, std::uint64_t size) {
            return Place{size, inside, at};
        });
    }

    return finder.found();
}

// Writes the run file `file`: the textures the run noted whose blobs were found on `disc`, the
// others listed as missing. A file that cannot be written is warned about and left out.
void write_run(const fs::path& file, const fs::path& disc) {
    run::Noted noted = run::take();
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;

    // A copy of the reads under the lock, so the disc search runs without it.
    {
        Reads& r = reads();
        const std::lock_guard guard(r.lock);
        ranges = r.ranges;
    }
    const auto located_from = std::chrono::steady_clock::now();
    const std::map<std::uint64_t, Place> places = locate(disc, noted.blobs, std::move(ranges));

    log::info(
        "interface run: {} blobs looked for on the disc in {} ms",
        noted.blobs.size(),
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - located_from
        )
            .count()
    );
    // The textures whose bytes were not all found on the disc, by name: run.py drops those another
    // part has.
    std::map<std::string, std::string> missing{{"font", ""}, {"interface", ""}, {"effects", ""}};
    std::size_t missed = 0;
    std::set<std::uint64_t> used;
    std::string textures;

    // Each texture the run made, in the order of its name.
    for (const auto& [name, r] : noted.recipes) {
        std::vector<std::uint64_t> needs;

        // A pool texture needs the blob of each upload.
        if (r.kind == run::Kind::Pool) {
            // One blob an upload.
            for (const auto& u : r.uploads) {
                needs.push_back(u.blob);
            }
        } else {
            // An indexed texture needs its indices and its palette.
            needs = {r.indices, r.palette};
        }

        // A texture with a blob not on the disc is listed as missing instead.
        if (!std::all_of(needs.begin(), needs.end(), [&](std::uint64_t b) {
                return places.contains(b);
            })) {
            std::string& list = missing[std::string(run::category_id(r.category))];

            // The first name has no comma before it.
            list += std::format("{}\"{}\"", list.empty() ? "" : ", ", hex(name));
            ++missed;
            continue;
        }

        used.insert(needs.begin(), needs.end());

        // Textures after the first start on a line of their own.
        if (!textures.empty()) {
            textures += ",\n";
        }

        textures += std::format(
            R"(  {{"name": "{}", "category": "{}", )", hex(name), run::category_id(r.category)
        );

        // The fields of each kind, as the run file's format has them.
        if (r.kind == run::Kind::Pool) {
            textures += std::format(
                R"("kind": "pool", "tex0": "{}", "texa": "{}", )", hex(r.tex0), hex(r.texa)
            );

            // The base past 14 bits is written only when it is there.
            if (r.tbp != 0) {
                textures += std::format(R"("tbp": {}, )", r.tbp);
            }

            textures += R"("uploads": [)";

            // Each upload, comma-separated.
            for (std::size_t i = 0; i < r.uploads.size(); ++i) {
                const auto& u = r.uploads[i];

                // The first upload has no comma before it.
                textures += std::format(
                    R"({}{{"dbp": {}, "dbw": {}, "dpsm": {}, "x": {}, "y": {}, "w": {}, "h": {}, "blob": "{}"}})",
                    i == 0 ? "" : ", ",
                    u.dbp,
                    u.dbw,
                    u.dpsm,
                    u.x,
                    u.y,
                    u.width,
                    u.height,
                    hex(u.blob)
                );
            }

            textures += "]}";
        } else {
            // An indexed texture: 8-bit indices and a palette.
            textures += std::format(
                R"("kind": "indexed8", "texa": "{}", "w": {}, "h": {}, "indices": "{}", "palette": "{}"}})",
                hex(r.texa),
                r.width,
                r.height,
                hex(r.indices),
                hex(r.palette)
            );
        }
    }

    std::string blobs;

    // Only the blobs a written texture uses.
    for (const std::uint64_t hash : used) {
        const Place& p = places.at(hash);

        // Blobs after the first start on a line of their own.
        if (!blobs.empty()) {
            blobs += ",\n";
        }

        // A blob inside a WAD stream also names the stream's byte.
        blobs += p.wad
                     ? std::format(
                           R"(  "{}": {{"size": {}, "wad": {}, "at": {}}})",
                           hex(hash),
                           p.size,
                           *p.wad,
                           p.at
                       )
                     : std::format(R"(  "{}": {{"size": {}, "at": {}}})", hex(hash), p.size, p.at);
    }

    const std::string text = std::format(
        "{{\"format\": {}, \"game\": \"{}\", \"converter\": {},\n\"missing\": {{\"font\": [{}], "
        "\"interface\": [{}], "
        "\"effects\": [{}]}},\n\"blobs\": {{\n{}\n}},\n\"textures\": [\n{}\n]}}\n",
        kInterfaceRunFormat,
        openrac_game.id,
        run::kConverter,
        missing["font"],
        missing["interface"],
        missing["effects"],
        blobs,
        textures
    );
    std::error_code e;

    // The file's folder is made if missing.
    if (file.has_parent_path()) {
        fs::create_directories(file.parent_path(), e);
    }

    // Written beside the file then renamed over it, so a cut write leaves no half file.
    fs::path partial = file;

    partial += ".partial";
    {
        std::ofstream out(partial, std::ios::binary);
        out << text;

        // A failed write leaves the old file in place.
        if (!out) {
            log::warn("interface run: {} could not be written", utf8(file));
            out.close();
            fs::remove(partial, e);
            return;
        }
    }
    fs::rename(partial, file, e);

    // The rename failed: the partial file goes and the old file stays.
    if (e) {
        fs::remove(partial, e);
        log::warn("interface run: {} could not be written: {}", utf8(file), e.message());
        return;
    }

    log::info(
        "interface run: {} textures written to {} ({} not found on the disc)",
        noted.recipes.size() - missed,
        utf8(file),
        missed
    );
}

// ---- Exporting ----

// Writes `image` as a PNG at `file` (through the path itself: a Windows user name outside the
// system's code page is still a path).
bool write_png(const fs::path& file, const renderer::Rgba8Image& image) {
    std::string bytes;

    // Called by stb on this thread with each piece of the PNG, which goes on the end of `bytes`.
    const auto append = [](void* to, void* data, int size) {
        static_cast<std::string*>(to)
            ->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
    };

    // 4 bytes a pixel (RGBA), rows `width` pixels apart; stb returns 0 when it fails.
    if (stbi_write_png_to_func(
            append, &bytes, image.width, image.height, 4, image.pixels.data(), image.width * 4
        )
        == 0) {
        return false;
    }

    std::ofstream out(file, std::ios::binary);

    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();

    // A cut file is removed rather than left as a broken PNG.
    if (!out) {
        std::error_code e;

        fs::remove(file, e);
        return false;
    }

    return true;
}

// The run files read for an export: the blobs' places and the textures' recipes they give.
struct Loaded {
    // Every place a run gave for a blob: one that does not hold it on this disc is passed over.
    std::map<std::uint64_t, std::vector<Place>> blobs;
    // Every recipe the runs give for a texture, in the order of the files: the first one whose
    // blobs this disc holds makes it (an official run made from another printing of the disc may
    // name blobs the player's own run has elsewhere).
    std::map<std::uint64_t, std::vector<run::Recipe>> recipes;
};

// A whole number from 0 to `most` in a run file, or nothing (a file is not trusted to be sane).
std::optional<std::uint64_t> whole(const json::Value& value, std::uint64_t most) {
    // A string or a missing field is not a number.
    if (!value.is_number()) {
        return std::nullopt;
    }

    const double v = value.number();

    // Negative, NaN, too large, or with a fraction: the written form keeps NaN out too.
    if (!(v >= 0.0) || v > static_cast<double>(most)
        || v != static_cast<double>(static_cast<std::uint64_t>(v))) {
        return std::nullopt;
    }

    return static_cast<std::uint64_t>(v);
}

// The most a run file may say: a blob is at most a WAD stream's size, a place is on a DVD.
constexpr std::uint64_t kMostBlob = wad::kDefaultLimit;
// 2^40 bytes (1 TiB), far past a DVD's 8.5 GB.
constexpr std::uint64_t kMostAt = std::uint64_t{1} << 40;

// Reads one run file into `into`; false (with `why`) when it is not one this program can use.
bool load_run(const fs::path& file, const std::string& game, Loaded& into, std::string& why) {
    json::Value doc;
    std::ifstream in(file, std::ios::binary);

    // A file that is not there or cannot be opened.
    if (!in) {
        why = std::format("{}: cannot be read", utf8(file));
        return false;
    }

    std::ostringstream text;

    text << in.rdbuf();

    // Not JSON: the parser's reason, with the file's name.
    if (!json::parse(text.str(), doc, why)) {
        why = std::format("{}: {}", utf8(file), why);
        return false;
    }

    // A missing format reads as -1, which no format is.
    if (doc["format"].number(-1) != kInterfaceRunFormat) {
        why = std::format("{}: a run file of another format", utf8(file));
        return false;
    }

    // Another game's (or another version's) textures are at other places on another disc.
    if (doc["game"].string() != game) {
        why = std::format("{}: a run of {}, not {}", utf8(file), doc["game"].string(), game);
        return false;
    }

    // Recipes from another converter may not rebuild the same pictures.
    if (doc["converter"].number(-1) != run::kConverter) {
        why = std::format(
            "{}: made by another version of the port (converter {}, this one {})",
            utf8(file),
            doc["converter"].number(-1),
            run::kConverter
        );
        return false;
    }

    // Each blob's place; a bad entry is passed over, the rest of the file still counts.
    for (const auto& [key, value] : doc["blobs"].members()) {
        const auto hash = parse_hex(key);
        const auto size = whole(value["size"], kMostBlob);
        const auto at = whole(value["at"], kMostAt);

        // A blob with a bad hash, no size or no place is passed over.
        if (!hash || !size || *size == 0 || !at) {
            continue;
        }

        Place p{*size, *at, std::nullopt};

        // A blob inside a WAD stream also names the stream's byte.
        if (value["wad"].is_number()) {
            p.wad = whole(value["wad"], kMostAt);

            // A stream place out of range makes the whole blob's entry bad.
            if (!p.wad) {
                continue;
            }
        }

        into.blobs[*hash].push_back(p);
    }

    // Each texture's recipe; a bad one is passed over.
    for (const json::Value& t : doc["textures"].items()) {
        const auto name = parse_hex(t["name"].string());
        const auto category = run::parse_category(t["category"].string());

        // Every texture needs a name and a category it is exported under.
        if (!name || !category) {
            continue;
        }

        run::Recipe r;

        r.name = *name;
        r.category = *category;
        const auto texa = parse_hex(t["texa"].string());

        // Every kind needs its TEXA register, which says how alpha is read.
        if (!texa) {
            continue;
        }

        r.texa = *texa;

        // The fields of each kind; an unknown kind is passed over.
        if (t["kind"].string() == "indexed8") {
            r.kind = run::Kind::Indexed8;
            const auto width = whole(t["w"], renderer::kMaxTextureSide);
            const auto height = whole(t["h"], renderer::kMaxTextureSide);
            const auto indices = parse_hex(t["indices"].string());
            const auto palette = parse_hex(t["palette"].string());

            // An indexed texture needs its size and both blobs.
            if (!width || !height || !indices || !palette) {
                continue;
            }

            r.width = static_cast<int>(*width);
            r.height = static_cast<int>(*height);
            r.indices = *indices;
            r.palette = *palette;
        } else if (t["kind"].string() == "pool") {
            // A pool texture: drawn from the uploads into the GS's memory.
            r.kind = run::Kind::Pool;
            const auto tex0 = parse_hex(t["tex0"].string());

            // A pool texture needs its TEX0 register, where and how it is read.
            if (!tex0) {
                continue;
            }

            r.tex0 = *tex0;

            // The base past 14 bits is there only for a texture keyed above the GS's 0x4000.
            if (t["tbp"].is_number()) {
                // Block pointers reach 0x1ffff, the GS's limit the uploads below name.
                const auto tbp = whole(t["tbp"], 0x1ffff);

                // A base that fits in 14 bits (below 0x4000) would have no field.
                if (!tbp || *tbp < 0x4000) {
                    continue;
                }

                r.tbp = static_cast<std::uint32_t>(*tbp);
            }

            bool good = true;

            // Each upload must be good, or the texture is passed over.
            for (const json::Value& u : t["uploads"].items()) {
                // The GS's own limits: block pointers to 0x20000 (a transfer drawn as itself is
                // keyed past the 14 bits), 64-pixel buffer widths to 63, coordinates to 2047.
                const auto blob = parse_hex(u["blob"].string());
                const auto dbp = whole(u["dbp"], 0x1ffff);
                const auto dbw = whole(u["dbw"], 63);
                const auto dpsm = whole(u["dpsm"], 0x3f);
                const auto x = whole(u["x"], 2047);
                const auto y = whole(u["y"], 2047);
                const auto w = whole(u["w"], 2048);
                const auto h = whole(u["h"], 2048);

                // One bad field makes the whole texture bad.
                if (!blob || !dbp || !dbw || !dpsm || !x || !y || !w || !h) {
                    good = false;
                    break;
                }

                r.uploads.push_back(
                    run::Upload{
                        static_cast<std::uint32_t>(*dbp),
                        static_cast<std::uint32_t>(*dbw),
                        static_cast<std::uint8_t>(*dpsm),
                        static_cast<std::uint32_t>(*x),
                        static_cast<std::uint32_t>(*y),
                        static_cast<std::uint32_t>(*w),
                        static_cast<std::uint32_t>(*h),
                        *blob
                    }
                );
            }

            // A bad upload, or a pool texture with nothing to draw.
            if (!good || r.uploads.empty()) {
                continue;
            }
        } else {
            // A kind this program does not know.
            continue;
        }

        std::vector<run::Recipe>& known = into.recipes[*name];

        // Two files may give the same recipe; it is kept once.
        if (std::find(known.begin(), known.end(), r) == known.end()) {
            known.push_back(std::move(r));
        }
    }

    return true;
}

}  // namespace

void start_interface_run(const fs::path& file) {
    g_run_file = file;
    run::start();
    // Made before main registers the handler that writes the run at exit, so it outlives it. Made
    // at the first disc read, it was destroyed first, and the run found no read (Windows).
    reads();
    g_noting = true;
    openrac_cdvd_read_hook = note_disc_read;
    log::info("interface run: noting the interface textures into {}", utf8(file));
}

void finish_interface_run(const fs::path& disc) {
    // No run was started.
    if (g_run_file.empty()) {
        return;
    }

    g_noting = false;
    openrac_cdvd_read_hook = nullptr;

    // Called at the exit: nothing may leave it (an exception would unwind into the game's tick).
    try {
        write_run(g_run_file, disc);
    } catch (const std::exception& e) {
        log::error("interface run: {} not written: {}", utf8(g_run_file), e.what());
    }

    g_run_file.clear();
}

int export_interface(
    const fs::path& disc_path,
    const std::string& game,
    const fs::path& asked,
    const std::vector<fs::path>& runs,
    const std::string& only,
    const Say& say
) {
    // The categories asked for (all with none named).
    std::set<run::Category> wanted;

    // One comma-separated id at a time; the step past the comma is at the end of the body.
    for (std::size_t start = 0; start < only.size();) {
        const std::size_t comma = std::min(only.find(',', start), only.size());
        const std::string id = only.substr(start, comma - start);

        // A known id is kept; an empty one (two commas in a row) is passed over.
        if (const auto category = run::parse_category(id)) {
            wanted.insert(*category);
        } else if (!id.empty()) {
            // An id no category has stops the export before it starts.
            say(std::format(
                R"({{"event": "error", "message": {}}})", json_quote("unknown category " + id)
            ));
            return 1;
        }

        start = comma + 1;
    }

    // No category named means every one.
    if (wanted.empty()) {
        wanted.insert(std::begin(run::kCategories), std::end(run::kCategories));
    }

    Loaded loaded;
    int usable = 0;

    // Each run file the command line named, read into one set of places and recipes.
    for (const fs::path& file : runs) {
        // The launcher names the project's run and the player's own; either may not be there.
        std::error_code missing;

        // A run file that is not there is passed over without a word.
        if (!fs::exists(file, missing)) {
            continue;
        }

        std::string why;

        // A file that cannot be used is reported to the launcher and passed over.
        if (load_run(file, game, loaded, why)) {
            ++usable;
        } else {
            say(std::format(R"({{"event": "skipped-run", "message": {}}})", json_quote(why)));
        }
    }

    // With no usable run there is nothing to rebuild.
    if (usable == 0) {
        say(R"({"event": "error", "message": "no run file this version of the port can use"})");
        return 1;
    }

    Disc disc(disc_path);

    // The textures are rebuilt from the player's disc; without it there is nothing to read.
    if (!disc) {
        say(std::format(
            R"({{"event": "error", "message": {}}})",
            json_quote(utf8(disc_path) + " cannot be read: set the game up from your disc first")
        ));
        return 1;
    }

    // The textures asked for, each with its recipes of the categories asked for.
    std::vector<std::vector<const run::Recipe*>> todo;

    // Each texture the runs name, in the order of its name.
    for (const auto& [name, recipes] : loaded.recipes) {
        std::vector<const run::Recipe*> of_name;

        // A texture's recipes may be of different categories; only the wanted ones count.
        for (const run::Recipe& r : recipes) {
            // Only a recipe of a category asked for is kept.
            if (wanted.contains(r.category)) {
                of_name.push_back(&r);
            }
        }

        // A texture with no recipe of a wanted category is not exported.
        if (!of_name.empty()) {
            todo.push_back(std::move(of_name));
        }
    }

    // A new folder each time: an earlier export (maybe edited since) is never written over.
    // ("out/" is the folder "out".)
    const fs::path base = asked.has_filename() ? asked : asked.parent_path();
    fs::path out = base;
    std::error_code e;

    // The first free name of out, out-2, out-3 and so on.
    for (int n = 2; fs::exists(out, e); ++n) {
        out = base;
        out += std::format("-{}", n);
    }

    say(std::format(R"({{"event": "start", "total": {}}})", todo.size()));

    // The blobs each recipe needs.
    const auto blobs_of = [](const run::Recipe& r) {
        std::vector<std::uint64_t> needs;

        // A pool texture needs each upload's blob, an indexed one its indices and palette.
        if (r.kind == run::Kind::Pool) {
            // One blob an upload.
            for (const auto& u : r.uploads) {
                needs.push_back(u.blob);
            }
        } else {
            // The indices and the palette.
            needs = {r.indices, r.palette};
        }

        return needs;
    };
    // The blobs, read from the disc stream by stream, each checked against its hash: the first
    // place that holds it wins.
    std::map<std::uint64_t, std::vector<std::uint8_t>> blobs;
    std::set<std::uint64_t> needed;

    // Every blob of every recipe asked for, once.
    for (const auto& recipes : todo) {
        // Each recipe of the texture.
        for (const run::Recipe* r : recipes) {
            const std::vector<std::uint64_t> needs = blobs_of(*r);

            needed.insert(needs.begin(), needs.end());
        }
    }

    // The blobs in each WAD stream, with where in it.
    std::map<std::uint64_t, std::vector<std::pair<std::uint64_t, Place>>> by_stream;

    // Blobs at a byte of the disc are read now; those in a stream wait for their stream.
    for (const std::uint64_t hash : needed) {
        const auto found = loaded.blobs.find(hash);

        // No run gave a place for this blob.
        if (found == loaded.blobs.end()) {
            continue;
        }

        // Each place a run gave, until one holds the blob.
        for (const Place& p : found->second) {
            // In a stream: read with the stream's other blobs later.
            if (p.wad) {
                by_stream[*p.wad].emplace_back(hash, p);
                continue;
            }

            // An earlier place held it.
            if (blobs.contains(hash)) {
                break;
            }

            std::vector<std::uint8_t> bytes = read_at(disc, p.at, p.size);

            // A place on another printing of the disc holds other bytes: the hash tells.
            if (bytes.size() == p.size && run::blob_hash(bytes) == hash) {
                blobs.emplace(hash, std::move(bytes));
            }
        }
    }

    // The streams that hold a blob not read yet, each decompressed only as far as its blobs reach
    // (the level streams hold the HUD near their start), several at once.
    struct Stream {
        std::uint64_t at = 0;     // The stream's first byte on the disc.
        std::uint64_t reach = 0;  // The decompressed bytes its blobs need.
        std::vector<std::pair<std::uint64_t, Place>> places;  // Its blobs, by hash.
    };

    std::vector<Stream> streams;

    // A stream for each that still holds an unread blob.
    for (const auto& [at, places] : by_stream) {
        Stream stream{at, 0, {}};

        // Blobs read from a plain place already are not read again.
        for (const auto& [hash, p] : places) {
            // A blob not read yet: the stream must reach its end.
            if (!blobs.contains(hash)) {
                stream.reach = std::max(stream.reach, p.at + p.size);
                stream.places.emplace_back(hash, p);
            }
        }

        // A stream whose blobs were all read elsewhere is not decompressed.
        if (!stream.places.empty()) {
            streams.push_back(std::move(stream));
        }
    }

    // Guards `blobs` while the threads below add to it.
    std::mutex blobs_lock;
    // The next stream a thread takes; each takes one at a time until none is left.
    std::atomic<std::size_t> next_stream{0};

    // Each thread's body, run on the helpers below and on this thread; all are joined before
    // `blobs` is read again.
    const auto read_streams = [&] {
        // Each with a disc of its own: a stream's seek and read are not shared.
        Disc own(disc_path);

        // A disc that opened once but not now: this thread reads nothing.
        if (!own) {
            return;
        }

        // Decompressing a large stream may throw (out of memory).
        try {
            // Takes the next stream until all are taken.
            for (std::size_t i = next_stream++; i < streams.size(); i = next_stream++) {
                const Stream& s = streams[i];
                const auto bytes = read_wad(own, s.at, static_cast<std::size_t>(s.reach));

                // A stream that does not decompress gives none of its blobs.
                if (!bytes) {
                    continue;
                }

                // Each blob not read yet, cut from the stream and checked by its hash.
                for (const auto& [hash, p] : s.places) {
                    // The stream ends before the blob does: not this stream's blob.
                    if (p.at > bytes->size() || p.size > bytes->size() - p.at) {
                        continue;
                    }

                    const std::span<const std::uint8_t> blob = std::span(*bytes).subspan(
                        static_cast<std::size_t>(p.at), static_cast<std::size_t>(p.size)
                    );

                    // The first stream that holds the blob gives it; another thread may race.
                    if (run::blob_hash(blob) == hash) {
                        const std::lock_guard guard(blobs_lock);

                        blobs.try_emplace(hash, blob.begin(), blob.end());
                    }
                }
            }
        } catch (const std::exception& error) {
            // Out of memory: the streams not read leave their textures out, counted as not on the
            // disc.
            log::warn("interface export: a WAD stream could not be read: {}", error.what());
        }
    };
    {
        const std::size_t threads = std::min<std::size_t>(
            streams.size(), std::clamp(std::thread::hardware_concurrency(), 1u, kMostThreads)
        );
        std::vector<std::thread> helpers;

        // This thread is one of them, so one fewer helper starts.
        for (std::size_t n = 1; n < threads; ++n) {
            helpers.emplace_back(read_streams);
        }

        read_streams();

        // Every helper ends once no stream is left.
        for (std::thread& helper : helpers) {
            helper.join();
        }
    }
    // The rebuild's reader of blobs, called on this thread during each rebuild below.
    const run::BlobSource source = [&](std::uint64_t hash) -> const std::vector<std::uint8_t>* {
        const auto found = blobs.find(hash);
        // A blob that was not read.
        return found == blobs.end() ? nullptr : &found->second;
    };

    std::map<std::string, int> written;
    int from_other_disc = 0;
    int mismatched = 0;
    int unwritable = 0;
    std::size_t done = 0;

    // Each texture asked for, rebuilt and written as a PNG.
    for (const auto& recipes : todo) {
        ++done;

        // Progress every 50 textures keeps the launcher's bar moving without a line a texture.
        if (done % 50 == 0) {
            say(std::format(
                R"({{"event": "progress", "done": {}, "total": {}}})", done, todo.size()
            ));
        }

        // The first recipe whose blobs were all read and that makes the named picture.
        const run::Recipe* made_by = nullptr;
        std::optional<renderer::Rgba8Image> image;
        bool all_read = false;

        // The recipes in the order of the files, until one makes the picture.
        for (const run::Recipe* r : recipes) {
            const std::vector<std::uint64_t> needs = blobs_of(*r);

            // A recipe with a blob not read cannot be rebuilt.
            if (!std::all_of(needs.begin(), needs.end(), [&](std::uint64_t b) {
                    return blobs.contains(b);
                })) {
                continue;
            }

            all_read = true;
            auto picture = run::rebuild(*r, source);

            // The picture's hash is the texture's name: only the named picture is kept.
            if (picture && renderer::texture_pack::image_hash(*picture) == r->name) {
                image = std::move(picture);
                made_by = r;
                break;
            }
        }

        // No recipe made the picture: the texture is skipped and counted.
        if (made_by == nullptr) {
            // A blob that is not on this disc as the runs found it, or (all there) a conversion
            // that makes another picture of them, or none.
            // Counted by why: bytes read but the wrong picture, or bytes not there.
            ++(all_read ? mismatched : from_other_disc);
            log::verbose(
                "interface export: {} made no picture ({})",
                hex(recipes.front()->name),
                all_read ? "its blobs were read" : "a blob is not on the disc"
            );
            continue;
        }

        const fs::path folder = out / folder_of(made_by->category);

        fs::create_directories(folder, e);
        const fs::path file = folder / renderer::texture_pack::file_name(made_by->name);

        // A PNG not written is counted, and the export goes on.
        if (!write_png(file, *image)) {
            ++unwritable;
            continue;
        }

        ++written[std::string(run::category_id(made_by->category))];
    }

    say(std::format(
        R"({{"event": "done", "folder": {}, "written": {{"font": {}, "interface": {}, "effects": {}}}, "skipped": {{"disc": {}, "different": {}, "unwritable": {}}}}})",
        json_quote(utf8(out)),
        written["font"],
        written["interface"],
        written["effects"],
        from_other_disc,
        mismatched,
        unwritable
    ));
    const int total = written["font"] + written["interface"] + written["effects"];

    // Nothing written is a failure, with the likeliest reason for the launcher to show.
    if (total == 0) {
        say(std::format(
            R"({{"event": "error", "message": {}}})",
            // No texture asked for, a folder that cannot be written, or a disc that differs.
            json_quote(
                todo.empty()     ? std::string("the runs hold no texture of the kinds asked for")
                : unwritable > 0 ? utf8(out) + " could not be written (is the disk full?)"
                                 : std::string(
                                       "no texture came out as the run says: is the disc set "
                                       "up the same version as the run's?"
                                   )
            )
        ));
        return 1;
    }

    // The folder, for the launcher (launcher/core/src/jobs.rs).
    say(std::format("openrac-output: {}", utf8(out)));

    return 0;
}

#else  // no window: no renderer to note or rebuild with

// Without a window there is no renderer to note textures with: a warning, and nothing is noted.
void start_interface_run(const fs::path&) {
    log::warn("interface run: this program has no window, so it has no textures to note");
}

// Without a window no run was started, so there is nothing to write.
void finish_interface_run(const fs::path&) {}

int export_interface(
    const fs::path&,
    const std::string&,
    const fs::path&,
    const std::vector<fs::path>&,
    const std::string&,
    const Say& say
) {
    // Without a window there is no renderer to rebuild with.
    say(R"({"event": "error", "message": "this program has no window and cannot export"})");
    return 1;
}

#endif

}  // namespace openrac::program
