// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/wad.rs and
// docs/formats/disc_layout.md section 3: ISC License, Copyright (c) 2026 ReRAC contributors.
//
// WAD decompression and compression. Packet kinds, by flag byte:
//
//   0x00..0x0f  literal run (4..273 bytes); never followed by another one
//   0x10..0x1f  far match (displacement 0x4000 * (A + 1) + 14 bits), or, with
//               a zero displacement, the pad (skip to the next 0x1000 bytes of
//               the stream) and dummy (only a little literal) packets
//   0x20..0x3f  medium and big match (displacement 1..16384, 3..288 bytes)
//   0x40..0xff  little match (displacement 1..2048, 3..8 bytes)
//
// Every match and the dummy packet end with 0..3 "little literal" bytes, their
// count in the low two bits of the packet's second-to-last byte.

#include "assets/disc/wad.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>

namespace openrac::assets::disc {

namespace {

constexpr u8 kMagic[3] = {'W', 'A', 'D'};

// Encoder limits (ReRAC's disc_layout.md 3.5).
constexpr std::size_t kChunk = 0x2000;         // no packet crosses a chunk of the stream
constexpr std::size_t kMaxLiteral = 273;       // one literal packet
constexpr std::size_t kMaxMatch = 288;         // a big match
constexpr std::size_t kMaxFarMatch = 264;      // a big far match
constexpr std::size_t kMediumWindow = 0x4000;  // medium and big matches
constexpr std::size_t kFarWindow = 32704;      // far matches with A = 0, as Wrench's matcher
constexpr std::size_t kLittleWindow = 2048;
constexpr std::size_t kLittleMaxLength = 8;
constexpr std::size_t kHashBits = 15;
constexpr int kChainLimit = 32;
constexpr u8 kFiller = 0xee;  // the conventional filler after a pad packet

// One match packet: the bytes it copies and the byte whose low two bits count its little
// literals. A dummy packet copies nothing.
struct Packet {
    std::size_t length = 0;
    std::size_t displacement = 0;
    u8 little = 0;
};

// The fields of a far packet (flags 0x10 to 0x1f), before they are told apart into a far match, a
// pad and a dummy packet.
struct FarFields {
    std::size_t ml;   // the length field, the byte after it added when it is zero
    u8 b0;            // the low byte: displacement bits and the little literal count
    std::size_t a;    // bit 3 of the flag: the far window
    std::size_t far;  // the displacement field; zero with `a` zero for a pad or dummy packet
};

// Reads the fields of the far packet `flag` through `next`, which gives the stream's next byte.
template <typename Next>
FarFields read_far(u8 flag, Next next) {
    std::size_t ml = flag & 7;

    // A zero length field means the length follows in the next byte.
    if (ml == 0) {
        ml = std::size_t{next()} + 7;
    }

    const u8 b0 = next();
    const u8 b1 = next();
    const std::size_t a = (flag >> 3) & 1;
    const std::size_t far = std::size_t{b1} * 0x40 + (b0 >> 2);

    return {ml, b0, a, far};
}

// Reads the medium, big or little match `flag` (0x20 and up) through `next`, which gives the
// stream's next byte.
template <typename Next>
Packet read_near(u8 flag, Next next) {
    Packet p;

    // Flags 0x20 to 0x3f are medium and big matches; the rest little matches.
    if (flag < 0x40) {
        std::size_t ml = flag & 0x1f;

        // A zero length field means the length follows in the next byte.
        if (ml == 0) {
            ml = std::size_t{next()} + 0x1f;
        }

        p.length = ml + 2;
        const u8 b1 = next();
        const u8 b2 = next();

        p.displacement = std::size_t{b2} * 0x40 + (b1 >> 2) + 1;
        p.little = b1;
    } else {
        const u8 b1 = next();

        p.length = (flag >> 5) + 1;
        p.displacement = std::size_t{b1} * 8 + ((flag >> 2) & 7) + 1;
        p.little = flag;
    }

    return p;
}

// Decodes the packets of `decoder` until its stream's end: literal runs, far packets (pad and
// dummy ones among them) and nearer matches. Both decoders run their packets through it.
template <typename D>
void decode_packets(D& decoder) {
    // One packet per pass, until the stream's end.
    while (decoder.more()) {
        const u8 flag = decoder.next();

        // A flag below 0x10 starts a literal run.
        if (flag < 0x10) {
            decoder.literal_packet(flag);
            continue;
        }

        std::optional<Packet> p;

        // Flags 0x10 to 0x1f are far packets; the others nearer matches.
        if (flag < 0x20) {
            p = decoder.far_packet(flag);
        } else {
            p = read_near(flag, [&decoder] { return decoder.next(); });
        }

        // A pad or dummy packet that ran itself has no match left to run.
        if (p) {
            decoder.match(*p);
        }
    }
}

// Decodes a WAD stream as wad_decompress does: strictly, inside the stream's own bytes.
class Decoder {
public:
    // Decodes the `end` bytes of packets at `stream`, reserving `capacity` bytes of output.
    Decoder(const u8* stream, std::size_t end, std::size_t capacity)
        : m_stream(stream),
          m_end(end) {
        m_out.reserve(capacity);
    }

    // Decodes every packet and returns the output. Throws AssetError on a damaged stream.
    std::vector<u8> run() {
        decode_packets(*this);
        return std::move(m_out);
    }

    // Whether packets remain before the stream's end.
    [[nodiscard]] bool more() const { return m_ptr < m_end; }

    // Runs the match packet `p`: its copy, then its little literals.
    void match(const Packet& p) {
        copy_match(p.displacement, p.length);
        literals(p.little & 3);
    }

    // Returns the stream's next byte. Throws when the stream is used up.
    u8 next() {
        // A read past the stream's end means it was cut short.
        if (m_ptr >= m_end) {
            fail("WAD: read past the end of the stream");
        }

        return m_stream[m_ptr++];
    }

    // Copies the next `n` bytes of the stream to the output.
    void literals(std::size_t n) {
        // A literal run past the end means the stream was cut short.
        if (m_end - m_ptr < n) {
            fail("WAD: a literal runs past the end of the stream");
        }

        m_out.insert(m_out.end(), m_stream + m_ptr, m_stream + m_ptr + n);
        m_ptr += n;
    }

    // Copies `length` bytes from `displacement` bytes back in the output.
    void copy_match(std::size_t displacement, std::size_t length) {
        // A match cannot point before the start of the output.
        if (displacement == 0 || displacement > m_out.size()) {
            fail("WAD: a match starts before the output");
        }

        // Byte by byte: overlapping copies are run-length expansion.
        const std::size_t source = m_out.size() - displacement;

        // Copy byte by byte so a match that overlaps its own output repeats it.
        for (std::size_t i = 0; i < length; ++i) {
            m_out.push_back(m_out[source + i]);
        }
    }

    // Decodes the literal run `flag` (below 0x10).
    void literal_packet(u8 flag) {
        const std::size_t n = flag == 0 ? std::size_t{next()} + 18 : std::size_t{flag} + 3;

        literals(n);

        // The format never puts two literal runs in a row, so a second one means a damaged
        // stream.
        if (m_ptr < m_end && m_stream[m_ptr] < 0x10) {
            fail("WAD: two literal packets in a row");
        }
    }

    // Reads the far packet `flag` (0x10 to 0x1f): its match, or nothing for a pad or dummy
    // packet, which it runs itself.
    std::optional<Packet> far_packet(u8 flag) {
        const FarFields f = read_far(flag, [this] { return next(); });

        // A far match with no displacement is the padding code or the end of the stream.
        if (f.a == 0 && f.far == 0) {
            // A length other than 1 is padding: the stream goes on at the next 0x1000 boundary.
            if (f.ml != 1) {
                m_ptr = (m_ptr + 0xfff) & ~std::size_t{0xfff};  // pad: on at the next 0x1000
                return std::nullopt;
            }

            literals(f.b0 & 3);  // dummy
            return std::nullopt;
        }

        // Bit 3 extends the window (the form verified on the NTSC-U disc).
        return Packet{f.ml + 2, 0x4000 * (f.a + 1) + f.far, f.b0};
    }

private:
    const u8* m_stream;     // the packets, after the header; the caller's buffer
    std::size_t m_end;      // bytes of packets
    std::size_t m_ptr = 0;  // the read point
    std::vector<u8> m_out;  // the bytes decoded so far
};

// Decodes a WAD stream as the game's own routine does (wad_decompress_as_game).
class GameDecoder {
public:
    // Decodes the `end` bytes of packets at `stream`, of which `readable` may be read; a match may
    // reach back into `before`. Reserves `capacity` bytes of output.
    GameDecoder(
        const u8* stream,
        std::size_t readable,
        std::size_t end,
        ByteView before,
        std::size_t capacity
    )
        : m_stream(stream),
          m_readable(readable),
          m_end(end),
          m_before(before) {
        m_out.reserve(capacity);
    }

    // Decodes every packet. Throws AssetError where the game's routine traps or reads past memory.
    GameWadOutput run() {
        decode_packets(*this);

        // The bytes the last little literals wrote past the output stay written.
        const std::size_t size = m_out.size();

        m_out.insert(m_out.end(), m_spill.begin(), m_spill.end());

        return {std::move(m_out), size};
    }

    // Whether packets remain before the stream's end.
    [[nodiscard]] bool more() const { return m_ptr < m_end; }

    // Runs the match packet `p`: its copy byte by byte, then its little literals.
    void match(const Packet& p) {
        // Byte by byte, so a match that overlaps its own output repeats it.
        for (std::size_t i = 0; i < p.length; ++i) {
            put(written(p.displacement));
        }

        little_literals(p.little & 3);
    }

    // Returns the stream's next byte. Throws when the stream runs off the end of memory.
    u8 next() {
        // Past what may be read: the stream runs off the end of memory.
        if (m_ptr >= m_readable) {
            fail("WAD: the stream runs off the end of memory");
        }

        return m_stream[m_ptr++];
    }

    // A byte already written, counting back from the output's end into the memory before it.
    u8 written(std::size_t back) {
        // A distance within the output reads from it.
        if (back <= m_out.size()) {
            return m_out[m_out.size() - back];
        }

        const std::size_t into = back - m_out.size();

        // A match may reach back into `before` but not past its start.
        if (into > m_before.size()) {
            fail("WAD: a match starts before the memory");
        }

        return m_before.data()[m_before.size() - into];
    }

    // Appends `byte` to the output.
    void put(u8 byte) {
        m_out.push_back(byte);

        // Each new byte covers the oldest of the bytes spilled past the output.
        if (!m_spill.empty()) {
            m_spill.erase(m_spill.begin());
        }
    }

    // Decodes the literal run `flag` (below 0x10).
    void literal_packet(u8 flag) {
        // Two literal runs in a row is a stream the game cannot decode.
        if (m_literal_last) {
            fail("WAD: a literal packet follows literal bytes, where the game's routine traps");
        }

        const std::size_t n = flag == 0 ? std::size_t{next()} + 18 : std::size_t{flag} + 3;

        // The run's bytes are copied as they are.
        for (std::size_t i = 0; i < n; ++i) {
            put(next());
        }

        m_literal_last = true;
    }

    // Reads the far packet `flag` (0x10 to 0x1f): its match (none for a dummy packet), or nothing
    // for a pad packet, which it runs itself.
    std::optional<Packet> far_packet(u8 flag) {
        const FarFields f = read_far(flag, [this] { return next(); });

        // Padding: the routine goes on at the next 0x2000-byte chunk it streams.
        if (f.a == 0 && f.far == 0 && f.ml != 1) {
            m_ptr = (m_ptr + 0x1fff) & ~std::size_t{0x1fff};
            m_literal_last = false;
            return std::nullopt;
        }

        Packet p;

        // The dummy packet only carries little literals.
        if (f.a != 0 || f.far != 0) {
            p.displacement = 0x4000 * (f.a + 1) + f.far;
            p.length = f.ml + 2;
        }

        p.little = f.b0;

        return p;
    }

    // Writes a packet's `n` little literals, as the routine does.
    void little_literals(std::size_t n) {
        // A packet with no little literals reads no more bytes.
        if (n != 0) {
            std::array<u8, 3> three{};

            // Three bytes are read, then the read point steps back over those not kept.
            for (u8& byte : three) {
                byte = next();
            }

            m_ptr -= 3 - n;

            // Only the packet's own little literals join the output; the rest spill past it.
            for (std::size_t i = 0; i < n; ++i) {
                put(three[i]);
            }

            m_spill.assign(three.begin() + static_cast<std::ptrdiff_t>(n), three.end());
        }

        m_literal_last = n != 0;
    }

private:
    const u8* m_stream;           // the packets, after the header; the caller's memory
    std::size_t m_readable;       // bytes of `m_stream` that may be read
    std::size_t m_end;            // bytes of packets, by the header
    ByteView m_before;            // the memory before the output; the caller's
    std::size_t m_ptr = 0;        // the read point
    std::vector<u8> m_out;        // the bytes decoded so far
    std::vector<u8> m_spill;      // the last little literals' bytes past the output
    bool m_literal_last = false;  // the last packet ended in literal bytes: the routine's check
};

}  // namespace

bool is_wad(ByteView bytes) {
    return bytes.size() >= kWadHeaderSize && std::memcmp(bytes.data(), kMagic, 3) == 0;
}

u32 wad_compressed_size(ByteView bytes) {
    // Only streams that start with the WAD header have a compressed size.
    if (!is_wad(bytes)) {
        fail("not a WAD stream");
    }

    return bytes.u32_at(3);
}

std::vector<u8> wad_decompress(ByteView bytes) {
    const std::size_t total = wad_compressed_size(bytes);

    // The size must cover the header and fit the buffer given.
    if (total < kWadHeaderSize || total > bytes.size()) {
        fail("WAD: compressed size {:#x} exceeds the {:#x}-byte buffer", total, bytes.size());
    }

    return Decoder(bytes.data() + kWadHeaderSize, total - kWadHeaderSize, total * 2).run();
}

GameWadOutput wad_decompress_as_game(ByteView memory, ByteView before) {
    const std::size_t total = wad_compressed_size(memory);

    // The size must cover the header; the routine reads its packets from there on.
    if (total < kWadHeaderSize) {
        fail("WAD: compressed size {:#x} is smaller than the header", total);
    }

    return GameDecoder(
               memory.data() + kWadHeaderSize,
               memory.size() - kWadHeaderSize,
               total - kWadHeaderSize,
               before,
               total * 2
    )
        .run();
}

namespace {

class Encoder {
public:
    explicit Encoder(ByteView data) : m_data(data) {
        static constexpr u8 kHeader[kWadHeaderSize] =
            {'W', 'A', 'D', 0, 0, 0, 0, 'O', 'P', 'E', 'N', 'R', 'A', 'C', 0, 0};
        m_out.assign(std::begin(kHeader), std::end(kHeader));
    }

    // A literal run with no packet before it to carry it.
    void free_literals(std::size_t at, std::size_t n) {
        // No bytes need no packet.
        if (n == 0) {
            return;
        }

        // A run of 3 bytes or less is carried by a dummy packet.
        if (n <= 3) {
            dummy(at, n);
            return;
        }

        bool first = true;

        // Cut long runs into pieces a literal packet can hold.
        while (n > 0) {
            std::size_t chunk = std::min(n, kMaxLiteral);

            // The rest of a run may not be 1 to 3 bytes, which no literal packet could carry.
            if (n - chunk > 0 && n - chunk < 4) {
                chunk = n - 4;  // leave a run a literal packet can carry
            }

            // Literal packets are never adjacent, so a dummy goes between pieces.
            if (!first) {
                dummy(at, 0);  // literal packets are never adjacent
            }

            literal_packet(at, chunk);
            at += chunk;
            n -= chunk;
            first = false;
        }
    }

    // A match followed by `little` (0..3) literal bytes from `at`.
    void match(std::size_t length, std::size_t displacement, std::size_t at, std::size_t little) {
        const u8 l = static_cast<u8>(little);
        u8 head[4];
        std::size_t size = 0;

        // The shortest form fits a short match at a short distance.
        if (length <= kLittleMaxLength && displacement <= kLittleWindow) {
            const std::size_t d = displacement - 1;

            head[size++] = static_cast<u8>(((length - 1) << 5) | ((d & 7) << 2) | l);
            head[size++] = static_cast<u8>(d >> 3);
        } else if (displacement <= kMediumWindow) {
            const std::size_t d = displacement - 1;

            // A medium match of up to 33 bytes puts its length in the flag.
            if (length <= 33) {
                head[size++] = static_cast<u8>(0x20 | (length - 2));
            } else {
                head[size++] = 0x20;
                head[size++] = static_cast<u8>(length - 33);
            }

            head[size++] = static_cast<u8>(((d & 63) << 2) | l);
            head[size++] = static_cast<u8>(d >> 6);
        } else {
            const std::size_t far = displacement - 0x4000;

            // A far match of up to 9 bytes puts its length in the flag.
            if (length <= 9) {
                head[size++] = static_cast<u8>(0x10 | (length - 2));
            } else {
                head[size++] = 0x10;
                head[size++] = static_cast<u8>(length - 9);
            }

            head[size++] = static_cast<u8>(((far & 63) << 2) | l);
            head[size++] = static_cast<u8>(far >> 6);
        }

        packet({head, size}, at, little);
    }

    std::vector<u8> finish() {
        const u32 total = static_cast<u32>(m_out.size());

        std::memcpy(m_out.data() + 3, &total, sizeof total);
        return std::move(m_out);
    }

private:
    void literal_packet(std::size_t at, std::size_t n) {
        u8 head[2];
        std::size_t size = 0;

        // A run of up to 18 bytes puts its length in the flag.
        if (n <= 18) {
            head[size++] = static_cast<u8>(n - 3);
        } else {
            head[size++] = 0;
            head[size++] = static_cast<u8>(n - 18);
        }

        packet({head, size}, at, n);
    }

    void dummy(std::size_t at, std::size_t n) {
        const u8 head[3] = {0x11, static_cast<u8>(n), 0x00};

        packet(head, at, n);
    }

    // Writes a packet and its trailing bytes, after a pad when it would cross
    // a chunk (with room left for the 3-byte pad itself).
    void packet(std::span<const u8> head, std::size_t at, std::size_t trailing) {
        const std::size_t size = head.size() + trailing;
        const std::size_t offset = m_out.size() - kWadHeaderSize;

        // A packet must not straddle a chunk, so pad out the chunk first.
        if (offset % kChunk + size > kChunk - 3) {
            m_out.insert(m_out.end(), {0x12, 0x00, 0x00});

            // Fill with the filler byte until the chunk boundary.
            while ((m_out.size() - kWadHeaderSize) % kChunk != 0) {
                m_out.push_back(kFiller);
            }
        }

        m_out.insert(m_out.end(), head.begin(), head.end());
        m_out.insert(m_out.end(), m_data.data() + at, m_data.data() + at + trailing);
    }

    ByteView m_data;
    std::vector<u8> m_out;
};

struct Match {
    std::size_t at;
    std::size_t length;
    std::size_t displacement;
};

// Greedy hash-chain matching over three-byte prefixes.
class MatchFinder {
public:
    // Finds the matches of `data`, which must outlive the finder.
    explicit MatchFinder(ByteView data)
        : m_data(data.data()),
          m_size(data.size()),
          m_head(std::size_t{1} << kHashBits, -1),
          m_prev(data.size(), -1) {}

    // Returns the matches, in data order.
    std::vector<Match> run() {
        std::vector<Match> matches;
        std::size_t i = 0;

        // Walk the data, looking for the longest match at each position.
        while (i + 3 <= m_size) {
            const auto [best, best_displacement] = longest(i);

            // Matches shorter than 3 bytes are not worth a packet.
            if (best >= 3) {
                matches.push_back({i, best, best_displacement});

                // Hash the bytes inside the match so later positions can match them.
                for (std::size_t k = 0; k < best; ++k) {
                    insert(i + k);
                }

                i += best;
            } else {
                insert(i);
                ++i;
            }
        }

        return matches;
    }

private:
    // Returns the hash of the three bytes at `i`.
    [[nodiscard]] std::size_t hash(std::size_t i) const {
        const u32 v = u32{m_data[i]} | u32{m_data[i + 1]} << 8 | u32{m_data[i + 2]} << 16;

        return static_cast<std::size_t>((v * 2654435761u) >> (32 - kHashBits));
    }

    // Adds position `i` to its hash chain.
    void insert(std::size_t i) {
        // Only positions with three bytes left can be hashed.
        if (i + 3 <= m_size) {
            const std::size_t h = hash(i);

            m_prev[i] = m_head[h];
            m_head[h] = static_cast<s64>(i);
        }
    }

    // Returns the length and displacement of the longest match at `i`; a length of 0 for none.
    [[nodiscard]] std::pair<std::size_t, std::size_t> longest(std::size_t i) const {
        std::size_t best = 0;
        std::size_t best_displacement = 0;
        s64 candidate = m_head[hash(i)];

        // Follow the hash chain of earlier positions with the same three bytes, up to a limit.
        for (int chain = 0; candidate >= 0 && chain < kChainLimit; ++chain) {
            const std::size_t c = static_cast<std::size_t>(candidate);
            const std::size_t displacement = i - c;

            // Positions beyond the far window cannot be reached, and the chain only gets farther.
            if (displacement > kFarWindow) {
                break;
            }

            const std::size_t limit =
                std::min(m_size - i, displacement > kMediumWindow ? kMaxFarMatch : kMaxMatch);
            const std::size_t length = common_length(c, i, limit);

            // Keep the longest match found.
            if (length > best) {
                best = length;
                best_displacement = displacement;

                // A match at the limit cannot be beaten.
                if (length == limit) {
                    break;
                }
            }

            candidate = m_prev[c];
        }

        return {best, best_displacement};
    }

    // Returns how many bytes from `c` and from `i` agree, up to `limit`.
    [[nodiscard]] std::size_t common_length(std::size_t c, std::size_t i, std::size_t limit) const {
        std::size_t length = 0;

        // Extend the match for as long as the bytes agree.
        while (length < limit && m_data[c + length] == m_data[i + length]) {
            ++length;
        }

        return length;
    }

    const u8* m_data;         // the data; the caller's
    std::size_t m_size;       // bytes of data
    std::vector<s64> m_head;  // per hash, the last position with it; -1 for none
    std::vector<s64> m_prev;  // per position, the one before it with the same hash; -1 for none
};

// Returns the matches of `data`, in data order.
std::vector<Match> find_matches(ByteView data) {
    // Data shorter than the minimum match has none.
    if (data.size() < 3) {
        return {};
    }

    return MatchFinder(data).run();
}

}  // namespace

std::vector<u8> wad_compress(ByteView data) {
    const std::vector<Match> matches = find_matches(data);
    Encoder e(data);

    e.free_literals(0, matches.empty() ? data.size() : matches.front().at);

    // Emit each match with the literals that follow it.
    for (std::size_t k = 0; k < matches.size(); ++k) {
        const Match& m = matches[k];
        const std::size_t after = m.at + m.length;
        const std::size_t next = k + 1 < matches.size() ? matches[k + 1].at : data.size();
        const std::size_t run = next - after;

        // A run of up to 3 literals rides in the match's own packet.
        if (run <= 3) {
            e.match(m.length, m.displacement, after, run);
        } else {
            e.match(m.length, m.displacement, after, 0);
            e.free_literals(after, run);
        }
    }

    return e.finish();
}

}  // namespace openrac::assets::disc
