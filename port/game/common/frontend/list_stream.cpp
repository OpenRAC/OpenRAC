// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes the list stream that list_stream.h describes: the records, the pages of game memory the
// model needs, and where each native call's output goes in a later list.
//
// Sources: the GS and VIF formats (documented), the shot rule of debug_overlay.cpp (measured).

#include "game/common/frontend/list_stream.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/env.h"
#include "common/log.h"

namespace openrac::frontend::list_stream {
namespace {

// A record's head: its kind, the tick, the level and the size of what follows (4 bytes each).
constexpr std::size_t kHeadBytes = 16;
// Bytes in a quadword, the unit of GS and VIF transfers (documented).
constexpr std::size_t kQuadword = 16;
// The most quadwords one IMAGE GIF tag can carry: NLOOP is 15 bits (documented).
constexpr std::size_t kMostImageQuadwords = 0x7FFF;
// The size of a page of game memory in an "ORLM" record.
constexpr std::size_t kPage = 4096;
// The offset a call's place gets while no walked tag has matched it.
constexpr std::uint32_t kEnd = 0xFFFFFFFFu;
// A DMA tag's address bits: RAM below 32 MB, at quadword steps (documented).
constexpr std::uint32_t kTagAddress = 0x01FFFFF0u;
// Lists a call waits for its place before it goes at the end of the next one: rac1's lists are
// double buffered, so a call of tick N lands in the list of N + 2 (measured).
constexpr int kListsToWait = 2;
// Ticks between the build of a list and its walk, at most (measured on rac1).
constexpr std::uint32_t kWalkLag = 2;

// VIF and GIF words of an image upload (documented): DIRECT with a count of quadwords, a GIF
// tag of 4 A+D registers, the A+D register numbers, and IMAGE mode for the pixels.
constexpr std::uint32_t kVifDirect = 0x50000000u;
constexpr std::uint32_t kRegisterQuadwords = 5;
constexpr std::uint64_t kGifRegisters = 4;
constexpr std::uint64_t kGifNregOne = 1ull << 60;
constexpr std::uint64_t kGifAplusD = 0xE;
constexpr std::uint64_t kGifImage = 2ull << 58;
constexpr int kGifEopBit = 15;
constexpr std::uint64_t kBitbltbuf = 0x50;
constexpr std::uint64_t kTrxpos = 0x51;
constexpr std::uint64_t kTrxreg = 0x52;
constexpr std::uint64_t kTrxdir = 0x53;

// Closes the stream's file when the stream goes.
struct FileCloser {
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the deleter of Stream::file, which owns it
    void operator()(std::FILE* file) const { std::fclose(file); }
};

// The open stream: its file, the tick and level being written, what the model has of the game
// memory, and the calls still waiting for their list.
struct Stream {
    std::unique_ptr<std::FILE, FileCloser> file;  // The stream file.
    std::uint32_t tick = 0;                       // The tick of the last list written.
    std::int32_t level = -2;                      // Its level (-2 before the first list).

    // The game memory as the last "ORLM" left it, and the tick it was written for (+ 1: 0 none).
    std::vector<std::uint8_t> memory;
    std::uint32_t memory_tick = 0;

    // A call written whose list is not written yet: its number in the file, the list pointer
    // then, where the walk found the tag there (kEnd: not yet), and the lists written since.
    struct Pending {
        std::uint32_t index = 0;   // The call's number among the file's "ORLQ" records.
        std::uint32_t place = 0;   // The list pointer at the call, as a DMA tag address.
        std::uint32_t offset = 0;  // Where the walk found the tag there; kEnd until it does.
        int lists = 0;             // The lists written since the call.
    };

    std::vector<Pending> pending;  // The calls waiting for their list.
    std::uint32_t calls = 0;       // The "ORLQ" records written so far.
};

// The stream OPENRAC_LIST_STREAM names, opened on first use; null when unset or not writable.
Stream* stream() {
    // NOLINTNEXTLINE(misc-const-correctness): the callers write through the pointer it returns
    static Stream* const s = [] {
        const std::optional<std::string_view> path = env::value(env::Var::ListStream);

        // No file named: nothing is recorded.
        if (!path || path->empty()) {
            return static_cast<Stream*>(nullptr);
        }

        static Stream owned;
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): Stream::file owns it from here
        owned.file.reset(std::fopen(std::string(*path).c_str(), "wb"));

        // A path that cannot be written is reported once, and the run goes on without it.
        if (!owned.file) {
            log::warn("OPENRAC_LIST_STREAM: cannot write {}", *path);
            return static_cast<Stream*>(nullptr);
        }

        // The file's 8-byte magic (list_stream.h).
        std::fwrite("ORLSTRM1", 1, 8, owned.file.get());
        return &owned;
    }();

    return s;
}

// Writes `v` little endian into `out` at `at`.
void put_u32(std::array<std::uint8_t, kHeadBytes>& out, std::size_t at, std::uint32_t v) {
    // One byte a step, low byte first.
    for (std::size_t i = 0; i < sizeof v; ++i) {
        out[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
}

// Appends a record of `kind` (four letters) with `data` to the file.
void put(Stream* s, const char* kind, std::span<const std::uint8_t> data) {
    std::array<std::uint8_t, kHeadBytes> head{};

    // The head's four words: the kind, the tick, the level and the size, at bytes 0, 4, 8 and 12.
    std::memcpy(head.data(), kind, 4);
    put_u32(head, 4, s->tick);
    put_u32(head, 8, static_cast<std::uint32_t>(s->level));
    put_u32(head, 12, static_cast<std::uint32_t>(data.size()));
    std::fwrite(head.data(), 1, head.size(), s->file.get());
    std::fwrite(data.data(), 1, data.size(), s->file.get());
}

// Appends `v` little endian to `out`.
void put_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    // One byte a step, low byte first.
    for (std::size_t i = 0; i < sizeof v; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

// Appends `v` little endian to `out`.
void put_word(std::vector<std::uint8_t>& out, std::uint32_t v) {
    // One byte a step, low byte first.
    for (std::size_t i = 0; i < sizeof v; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

// Appends a VIF DIRECT code for `quadwords` of GIF data (three NOPs before it, as one quadword).
void put_direct(std::vector<std::uint8_t>& out, std::size_t quadwords) {
    put_word(out, 0);
    put_word(out, 0);
    put_word(out, 0);
    put_word(out, kVifDirect | static_cast<std::uint32_t>(quadwords));
}

// Whether what the game builds now lands in a list the model pictures. Shots fall on ticks that
// are a multiple of EVERY, from FROM on (the shot code's rule); shot N compares the lists of N
// and N + 1; a list is walked up to kWalkLag ticks after it is built.
bool pictured(const Stream* s) {
    const std::uint32_t later = s->tick + kWalkLag;
    const std::optional<std::string_view> shot = env::value(env::Var::Shot);
    const long every = shot ? std::strtol(std::string(*shot).c_str(), nullptr, 10) : 0;
    const std::int64_t from = env::integer(env::Var::ShotFrom, 0);

    // No shots: the model pictures nothing, so nothing is written for it.
    if (every <= 0) {
        return false;
    }

    const std::uint32_t past = later % static_cast<std::uint32_t>(every);

    return past <= kWalkLag && static_cast<std::int64_t>(later - past) >= from;
}

// Appends `pixels` (`qwords` quadwords, the last padded with zeros) to `vif` as IMAGE GIF tags of
// at most kMostImageQuadwords each, each behind its VIF DIRECT code.
void put_image_tags(
    std::vector<std::uint8_t>& vif, std::span<const std::uint8_t> pixels, std::size_t qwords
) {
    // Each pass writes one IMAGE tag and its quadwords; the last tag carries EOP.
    for (std::size_t at = 0; at < qwords;) {
        const std::size_t n = std::min(kMostImageQuadwords, qwords - at);

        put_direct(vif, 1 + n);
        put_u64(vif, n | (std::uint64_t{at + n == qwords} << kGifEopBit) | kGifImage);
        put_u64(vif, 0);

        const std::size_t from = vif.size();
        const std::size_t first = at * kQuadword;
        const std::size_t last = std::min(pixels.size(), (at + n) * kQuadword);

        vif.insert(
            vif.end(),
            pixels.begin() + static_cast<std::ptrdiff_t>(first),
            pixels.begin() + static_cast<std::ptrdiff_t>(last)
        );
        vif.resize(from + n * kQuadword, 0);
        at += n;
    }
}

}  // namespace

bool armed() {
    return stream() != nullptr;
}

// NOLINTNEXTLINE(readability-function-size): eight parameters, kept for game_host.cpp's call
void write_image(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint8_t psm,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> pixels
) {
    Stream* s = stream();

    // Not recording, or an empty rectangle the GS would ignore.
    if (s == nullptr || width == 0 || height == 0) {
        return;
    }

    // One transfer, as the library makes it: the registers, then the pixels in IMAGE tags of at
    // most kMostImageQuadwords (TRXPOS is left as the game's own transfer leaves it).
    const std::size_t qwords = (pixels.size() + kQuadword - 1) / kQuadword;
    std::vector<std::uint8_t> vif;

    put_direct(vif, kRegisterQuadwords);
    put_u64(vif, kGifRegisters | kGifNregOne);
    put_u64(vif, kGifAplusD);
    // BITBLTBUF: DBP bits 32-45, DBW 48-53, DPSM 56-61 (documented).
    put_u64(
        vif,
        (std::uint64_t{base} << 32) | (std::uint64_t{width_units} << 48)
            | (std::uint64_t{psm} << 56)
    );
    put_u64(vif, kBitbltbuf);
    // TRXPOS: DSAX bits 32-42, DSAY 48-58 (documented).
    put_u64(vif, (std::uint64_t{x} << 32) | (std::uint64_t{y} << 48));
    put_u64(vif, kTrxpos);
    // TRXREG: RRW bits 0-11, RRH 32-43 (documented).
    put_u64(vif, std::uint64_t{width} | (std::uint64_t{height} << 32));
    put_u64(vif, kTrxreg);
    put_u64(vif, 0);  // TRXDIR 0: host to GS
    put_u64(vif, kTrxdir);

    put_image_tags(vif, pixels, qwords);
    put(s, "ORLI", vif);
}

void write_memory(std::span<const std::uint8_t> ram) {
    Stream* s = stream();

    // Not recording, written already this tick, or a tick no shot needs.
    if (s == nullptr || s->memory_tick == s->tick + 1 || !pictured(s)) {
        return;
    }

    s->memory_tick = s->tick + 1;

    // The model's copy starts as zeroes, so the first record holds every page in use.
    if (s->memory.size() != ram.size()) {
        s->memory.assign(ram.size(), 0);
    }

    std::vector<std::uint8_t> out;

    // Only the pages that changed since the last record go in.
    for (std::size_t at = 0; at + kPage <= ram.size(); at += kPage) {
        // The model already holds this page as it is.
        if (std::memcmp(&s->memory[at], &ram[at], kPage) == 0) {
            continue;
        }

        std::memcpy(&s->memory[at], &ram[at], kPage);
        put_word(out, static_cast<std::uint32_t>(at / kPage));
        out.insert(
            out.end(),
            ram.begin() + static_cast<std::ptrdiff_t>(at),
            ram.begin() + static_cast<std::ptrdiff_t>(at + kPage)
        );
    }

    put(s, "ORLM", out);
}

void write_call(
    std::span<const std::uint32_t> head,
    std::span<const std::uint32_t> ranges,
    std::span<const std::uint8_t> memory,
    std::uint32_t place,
    std::span<const std::uint32_t> uploads
) {
    Stream* s = stream();

    // The model draws only the lists it pictures, so other calls are left out.
    if (s == nullptr || !pictured(s)) {
        return;
    }

    std::vector<std::uint8_t> out;

    // The call itself: entry, arguments, gp and the list pointer's address.
    for (const std::uint32_t v : head) {
        put_word(out, v);
    }

    // `ranges` holds pairs of address and size.
    put_word(out, static_cast<std::uint32_t>(ranges.size() / 2));
    std::size_t at = 0;

    // Each range: its address in the model, its size, its bytes padded to a word.
    for (std::size_t i = 0; i + 1 < ranges.size(); i += 2) {
        const std::uint32_t size = ranges[i + 1];

        put_word(out, ranges[i]);
        put_word(out, size);
        out.insert(
            out.end(),
            memory.begin() + static_cast<std::ptrdiff_t>(at),
            memory.begin() + static_cast<std::ptrdiff_t>(at + size)
        );
        out.resize((out.size() + 3) & ~std::size_t{3}, 0);
        at += size;
    }

    // A routine that queues texture uploads names how the model writes them (list_stream.h).
    if (!uploads.empty()) {
        out.insert(out.end(), {'U', 'P', 'L', 'D'});

        // The uploads routine, the queue's count, the VRAM cursor and the lead past it.
        for (const std::uint32_t v : uploads) {
            put_word(out, v);
        }
    }

    put(s, "ORLQ", out);
    s->pending.push_back({s->calls++, place & kTagAddress, kEnd, 0});
}

void place_tag(std::uint32_t address, std::size_t offset) {
    Stream* s = stream();

    // No call waits for a place.
    if (s == nullptr || s->pending.empty()) {
        return;
    }

    // A call whose list pointer pointed at this tag draws where the tag's data starts.
    for (Stream::Pending& call : s->pending) {
        // The tag is the one the game wrote right after the call's output.
        if (call.place == (address & kTagAddress)) {
            call.offset = static_cast<std::uint32_t>(offset);
        }
    }
}

void write(std::uint64_t tick, int level, std::span<const std::uint8_t> vif) {
    Stream* s = stream();

    // Not recording.
    if (s == nullptr) {
        return;
    }

    s->tick = static_cast<std::uint32_t>(tick);
    s->level = level;

    // The calls this list holds (its walk reached their place); a call no list reached within
    // kListsToWait goes at the end of the last one.
    std::vector<std::uint8_t> out;

    std::erase_if(s->pending, [&](Stream::Pending& call) {
        // Still waiting: no tag matched, and a later list may yet hold it.
        if (call.offset == kEnd && ++call.lists < kListsToWait) {
            return false;
        }

        put_word(out, call.index);
        put_word(out, call.offset);
        return true;
    });

    // The calls' places go right before the list they are in.
    if (!out.empty()) {
        put(s, "ORLP", out);
    }

    put(s, "ORLT", vif);
}

}  // namespace openrac::frontend::list_stream
