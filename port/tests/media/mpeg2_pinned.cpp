// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the MPEG-2 decoder, written before the refactor that splits its long
// functions (sequence_header, picture, predict, predict_direction, predict_macroblock,
// intra_block, non_intra_block, macroblock, decode_slice). The expected values are pinned from a
// run of the decoder as it is today (conventions 20.4, 24.2), not derived: each synthetic stream
// below reaches some branches of those functions, and the test pins the hash of every frame it
// decodes, the decoder's counters, or the exact error it throws. A stream's frames come through
// the floating-point IDCT (idct.cpp) rounded to integers; the rest is integer arithmetic.

#include <array>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>
#include <vector>

#include "media/mpeg2.h"
#include "tests/check.h"
#include "tests/media/bit_writer.h"

using namespace openrac::media;
using openrac::test::BitWriter;

namespace {

using Matrix = std::array<std::uint8_t, 64>;
using Bytes = std::vector<std::uint8_t>;

// ---- Stream writers ----

// The fields of a sequence header (6.2.2.1); a matrix pointer sends that matrix.
struct Seq {
    std::uint32_t width = 48;           // Luma width.
    std::uint32_t height = 32;          // Luma height.
    std::uint32_t rate = 5;             // frame_rate_code.
    const Matrix* intra = nullptr;      // The intra matrix to load, in zig-zag order, or none.
    const Matrix* non_intra = nullptr;  // The non-intra matrix to load, or none.
};

// The fields of a sequence extension (6.2.2.3).
struct SeqExt {
    std::uint32_t progressive = 1;  // progressive_sequence.
    std::uint32_t chroma = 1;       // chroma_format.
    std::uint32_t hext = 0;         // horizontal_size_extension.
    std::uint32_t vext = 0;         // vertical_size_extension.
    std::uint32_t n = 0;            // frame_rate_extension_n.
    std::uint32_t d = 0;            // frame_rate_extension_d.
};

// The fields of a picture header and its picture coding extension (6.2.3, 6.2.3.1).
struct Pic {
    std::uint32_t tr = 0;                                    // temporal_reference.
    std::uint32_t type = 1;                                  // picture_coding_type: 1 I, 2 P, 3 B.
    std::array<std::uint32_t, 4> f_code = {15, 15, 15, 15};  // Forward h, v, backward h, v.
    std::uint32_t dc = 0;                                    // intra_dc_precision.
    std::uint32_t structure = 3;                             // picture_structure.
    std::uint32_t fpfd = 1;                                  // frame_pred_frame_dct.
    std::uint32_t concealment = 0;                           // concealment_motion_vectors.
    std::uint32_t qst = 0;                                   // q_scale_type.
    std::uint32_t ivlc = 0;                                  // intra_vlc_format.
    std::uint32_t alt = 0;                                   // alternate_scan.
    std::uint32_t progressive = 1;                           // progressive_frame.
    bool extension = true;  // False leaves the picture coding extension out.
};

// A load flag, then the matrix `m` when there is one.
void put_matrix(BitWriter& w, const Matrix* m) {
    w.put(m ? 1 : 0, 1);

    // A loaded matrix follows its flag.
    if (m) {
        // The 64 bytes in transmission order.
        for (const std::uint8_t v : *m) {
            w.put(v, 8);
        }
    }
}

// A sequence header with the fields of `s`.
void seq(BitWriter& w, const Seq& s) {
    w.start(0xB3);
    w.put(s.width, 12);
    w.put(s.height, 12);
    w.put(2, 4);  // aspect ratio
    w.put(s.rate, 4);
    w.put(12'345, 18);  // bit rate
    w.put(1, 1);        // marker
    w.put(100, 10);     // vbv buffer size
    w.put(0, 1);        // constrained parameters
    put_matrix(w, s.intra);
    put_matrix(w, s.non_intra);
}

// A sequence extension with the fields of `e`.
void seq_ext(BitWriter& w, const SeqExt& e) {
    w.start(0xB5);
    w.put(1, 4);
    w.put(0x48, 8);
    w.put(e.progressive, 1);
    w.put(e.chroma, 2);
    w.put(e.hext, 2);
    w.put(e.vext, 2);
    w.put(0, 12);  // bit rate extension
    w.put(1, 1);   // marker
    w.put(0, 8);   // vbv buffer size extension
    w.put(0, 1);   // low delay
    w.put(e.n, 2);
    w.put(e.d, 5);
}

// A group of pictures header, closed or open.
void gop(BitWriter& w, bool closed) {
    w.start(0xB8);
    w.put(0, 25);
    w.put(closed ? 1 : 0, 1);
    w.put(0, 1);
}

// Two bytes of user data.
void user_data(BitWriter& w) {
    w.start(0xB2);
    w.put(0x4142, 16);
}

// A picture header and, unless `p` leaves it out, its picture coding extension.
void pic(BitWriter& w, const Pic& p) {
    w.start(0x00);
    w.put(p.tr, 10);
    w.put(p.type, 3);
    w.put(0xFFFF, 16);  // vbv delay

    // P and B pictures carry the MPEG-1 forward fields, B pictures the backward ones too.
    if (p.type >= 2) {
        w.put(0, 4);
    }

    // The backward fields of a B picture.
    if (p.type == 3) {
        w.put(0, 4);
    }

    w.put(0, 1);

    // The picture coding extension.
    if (p.extension) {
        w.start(0xB5);
        w.put(8, 4);

        // The four f_codes.
        for (const std::uint32_t f : p.f_code) {
            w.put(f, 4);
        }

        w.put(p.dc, 2);
        w.put(p.structure, 2);
        w.put(0, 1);  // top field first
        w.put(p.fpfd, 1);
        w.put(p.concealment, 1);
        w.put(p.qst, 1);
        w.put(p.ivlc, 1);
        w.put(p.alt, 1);
        w.put(0, 1);  // repeat first field
        w.put(0, 1);  // chroma 420 type
        w.put(p.progressive, 1);
        w.put(0, 1);  // composite display
    }
}

// A quantiser matrix extension loading the luma matrices given.
void quant_ext(BitWriter& w, const Matrix* intra, const Matrix* non_intra) {
    w.start(0xB5);
    w.put(3, 4);
    put_matrix(w, intra);
    put_matrix(w, non_intra);
    w.put(0, 2);  // no chroma matrices
}

// A slice header; `ext` adds the slice extension and two bytes of extra information.
void slice(BitWriter& w, std::uint32_t row, std::uint32_t qcode, bool ext = false) {
    w.start(static_cast<std::uint8_t>(row + 1));
    w.put(qcode, 5);
    w.put(ext ? 1 : 0, 1);

    // intra_slice, slice_picture_id_enable, slice_picture_id, then two extra bytes.
    if (ext) {
        w.put(0x55, 8);
        w.code("1 1010 0101 1 0011 1100 0");
    }
}

// `v` as `n` bits of text, most significant first.
std::string bits(std::uint32_t v, unsigned n) {
    std::string s;

    // Most significant bit first.
    for (unsigned k = n; k-- > 0;) {
        s += ((v >> k) & 1) ? '1' : '0';
    }

    return s;
}

// An escaped DCT coefficient: a 6-bit run and a 12-bit two's complement level.
std::string esc(std::uint32_t run, int level) {
    return "000001" + bits(run, 6) + bits(static_cast<std::uint32_t>(level) & 0xFFF, 12);
}

// A DC differential, luma or chroma (Tables B-12, B-13).
void dc(BitWriter& w, bool luma, int diff) {
    static constexpr const char* kLuma[] = {
        "100",
        "00",
        "01",
        "101",
        "110",
        "1110",
        "11110",
        "111110",
        "1111110",
        "11111110",
        "111111110",
        "111111111",
    };
    static constexpr const char* kChroma[] = {
        "00",
        "01",
        "10",
        "110",
        "1110",
        "11110",
        "111110",
        "1111110",
        "11111110",
        "111111110",
        "1111111110",
        "1111111111",
    };
    unsigned size = 0;

    // The size is the bit length of the magnitude.
    for (unsigned a = static_cast<unsigned>(diff < 0 ? -diff : diff); a != 0; a >>= 1) {
        ++size;
    }

    w.code(luma ? kLuma[size] : kChroma[size]);

    // The differential follows a non-zero size.
    if (size > 0) {
        w.put(static_cast<std::uint32_t>(diff > 0 ? diff : diff + (1 << size) - 1), size);
    }
}

// A motion_code (Table B-10), its sign and `r_size` residual bits.
void mv(BitWriter& w, int code, std::uint32_t residual = 0, unsigned r_size = 0) {
    static constexpr const char* kMotion[] = {
        "1",
        "01",
        "001",
        "0001",
        "000011",
        "0000101",
        "0000100",
        "0000011",
        "000001011",
        "000001010",
        "000001001",
        "0000010001",
        "0000010000",
        "0000001111",
        "0000001110",
        "0000001101",
        "0000001100",
    };
    w.code(kMotion[code < 0 ? -code : code]);

    // A non-zero code has a sign and, with f_code above 1, a residual.
    if (code != 0) {
        w.put(code < 0 ? 1 : 0, 1);
        w.put(residual, r_size);
    }
}

// The AC coefficients of a textured intra block, `kind` 0 to 3, in DCT table zero or one.
std::string intra_ac(int kind, bool one) {
    // One pattern for each kind.
    switch (kind & 3) {
        // (0, 1).
        case 1:
            return one ? "100" : "110";
        // (1, -1), then an escaped (5, 40).
        case 2:
            return (one ? "0101" : "0111") + esc(5, 40);
        // (0, 2), (2, -1), then an escaped (0, -300).
        case 3:
            return (one ? "1100" + std::string("001011") : "01000" + std::string("01011"))
                   + esc(0, -300);
        // No AC coefficients.
        default:
            return "";
    }
}

// An intra macroblock's six blocks: DC differentials from `seed`, AC from intra_ac.
void intra_blocks(BitWriter& w, int seed, bool one) {
    // Four luma blocks, then Cb and Cr.
    for (int b = 0; b < 6; ++b) {
        dc(w, b < 4, ((seed * 7 + b * 13) % 23) - 11);
        w.code(intra_ac(seed + b, one));
        w.code(one ? "0110" : "10");
    }
}

// The slice of a textured I picture of 3x2 macroblocks: one slice that runs across both rows,
// its DC predictors carried over the row boundary. Pinned as found: the decoder accepts a slice
// that runs past its row.
void textured_slice(BitWriter& w, const Pic& p, int seed) {
    slice(w, 0, 6);

    // Six macroblocks; the fifth carries a new quantiser scale.
    for (int k = 0; k < 6; ++k) {
        w.code("1");
        w.code(k == 4 ? "01" : "1");

        // dct_type, when the picture allows field DCT.
        if (p.fpfd == 0) {
            w.put(k & 1, 1);
        }

        // quantiser_scale_code.
        if (k == 4) {
            w.put(20, 5);
        }

        intra_blocks(w, seed + k, p.ivlc != 0);
    }
}

// A textured I picture: the header `p`, then textured_slice.
void textured_i(BitWriter& w, const Pic& p, int seed) {
    pic(w, p);
    textured_slice(w, p, seed);
}

// The sequence header and extension every 48x32 stream starts with, then a textured I picture.
void start_with_i(BitWriter& w, std::uint32_t fpfd = 1) {
    seq(w, {});
    seq_ext(w, {.progressive = fpfd});
    textured_i(w, {.fpfd = fpfd, .progressive = fpfd}, 1);
}

// A non-intra block: its coefficient codes, then the end of block.
void nb(BitWriter& w, const std::string& codes) {
    w.code(codes);
    w.code("10");
}

// The two slices of a P picture of "No MC" macroblocks with coded blocks.
void p_simple(BitWriter& w) {
    slice(w, 0, 10);
    w.code("1 01 111");
    nb(w, esc(1, 30));
    nb(w, esc(1, 30));
    nb(w, esc(1, 30));
    nb(w, esc(1, 30));
    w.code("1 01 001100");

    // All six blocks.
    for (int b = 0; b < 6; ++b) {
        nb(w, "11 0111");
    }

    w.code("1 01 01011");
    nb(w, "10");
    slice(w, 1, 10);
    w.code("1 01 111");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
}

// ---- Running a stream ----

// FNV-1a of the bytes of `v`, continuing from `h`.
std::uint64_t fnv(std::uint64_t h, const std::vector<std::uint8_t>& v) {
    // FNV-1a over every byte.
    for (const std::uint8_t b : v) {
        h = (h ^ b) * 0x100000001B3ull;
    }

    return h;
}

// Every frame the stream decodes to (type, temporal reference, decode index, plane hash) and
// the counters, or the error it throws.
std::string run(const Bytes& stream) {
    Mpeg2Decoder d(stream);
    std::string out;

    // A refusal ends the list of frames with the error's text.
    try {
        // Each frame in display order.
        while (const auto f = d.next_frame()) {
            const std::uint64_t h = fnv(fnv(fnv(0xCBF29CE484222325ull, f->y), f->cb), f->cr);

            out += std::format(
                "{}{}.{} {:016x};",
                "IPB"[static_cast<int>(f->type)],
                f->temporal_reference,
                f->decode_index,
                h
            );
        }
    } catch (const VideoError& e) {
        return out + e.what();
    }

    const VideoStats& s = d.stats();

    return out
           + std::format(
               " s{} g{}/{} p{}{}{} sb{} o{} dc{}{}{} q{}{} v{}{} t{}{} f{}{} a{}{} pf{}{} fm{} "
               "fd{} mb{} sk{} cb{}",
               s.sequences,
               s.gops,
               s.closed_gops,
               s.pictures[0],
               s.pictures[1],
               s.pictures[2],
               s.skipped_b,
               s.frames_out,
               s.dc_precision[0],
               s.dc_precision[1],
               s.dc_precision[2],
               s.q_scale_type[0],
               s.q_scale_type[1],
               s.intra_vlc_format[0],
               s.intra_vlc_format[1],
               s.top_field_first[0],
               s.top_field_first[1],
               s.frame_pred_frame_dct[0],
               s.frame_pred_frame_dct[1],
               s.alternate_scan[0],
               s.alternate_scan[1],
               s.progressive_frame[0],
               s.progressive_frame[1],
               s.field_motion_macroblocks,
               s.field_dct_macroblocks,
               s.macroblocks,
               s.skipped_macroblocks,
               s.coded_blocks
           );
}

// Checks that `got` is the pinned `expected`, printing both when it is not.
void same(const char* name, const std::string& got, const char* expected) {
    // Print what the decoder did, so a failure shows the difference.
    if (got != expected) {
        std::fprintf(stderr, "%s:\n  got      %s\n  expected %s\n", name, got.c_str(), expected);
    }

    CHECK(got == expected);
}

// Checks that the stream decodes to the pinned `expected` (see run).
void pin(const char* name, const Bytes& stream, const char* expected) {
    same(name, run(stream), expected);
}

// ---- Tests ----

// The frame rates of Table 6-4 with the extension's factor.
void test_frame_rates() {
    std::string got;

    // Each frame_rate_code, with the extension's factor (code + 1) / 2.
    for (std::uint32_t rate = 1; rate <= 8; ++rate) {
        BitWriter w;

        seq(w, {.rate = rate});
        seq_ext(w, {.n = rate & 1, .d = rate >> 1});
        user_data(w);
        Mpeg2Decoder d(w.bytes());
        const auto s = d.sequence();

        CHECK(s.has_value());

        // A stream with no header has no rate to add.
        if (!s) {
            continue;
        }

        got += std::format("{}/{} ", s->fps_num, s->fps_den);
    }

    same("rates", got, "48000/1001 24/2 50/2 30000/3003 60/3 50/4 120000/4004 60/5 ");
}

// Returns the fields of sequence header `a`, as the pinned text of the first header lists them.
std::string first_fields(const VideoSequence& a) {
    return std::format(
        "{}x{} a{} r{} b{} p{:x} {} c{} {}{} {}/{}",
        a.width,
        a.height,
        a.aspect_ratio,
        a.frame_rate_code,
        a.bit_rate,
        a.profile_level,
        a.progressive,
        a.chroma_format,
        a.load_intra,
        a.load_non_intra,
        a.fps_num,
        a.fps_den
    );
}

// Returns the fields of repeated header `b` and the count of `sequences` read, as pinned.
std::string repeated_fields(const VideoSequence& b, std::size_t sequences) {
    return std::format(
        "r{} p{:x} {} c{} {}{} {}/{} s{}",
        b.frame_rate_code,
        b.profile_level,
        b.progressive,
        b.chroma_format,
        b.load_intra,
        b.load_non_intra,
        b.fps_num,
        b.fps_den,
        sequences
    );
}

// The other fields of a sequence header, and of a repeated one.
void test_sequence_header_fields() {
    // The other fields, with both matrices loaded, and a repeated header without an extension.
    Matrix m{};

    m.fill(20);
    BitWriter w;

    seq(w, {.intra = &m, .non_intra = &m});
    seq_ext(w, {.progressive = 0, .n = 1});
    seq(w, {.rate = 3});
    Mpeg2Decoder d(w.bytes());
    const auto a = d.sequence();

    CHECK(a.has_value());

    // Without the first header there are no fields to read.
    if (!a) {
        return;
    }

    const std::string first = first_fields(*a);

    CHECK(!d.next_frame());
    const auto b = d.sequence();

    CHECK(b.has_value());

    // Without the repeated header there are no fields to read.
    if (!b) {
        return;
    }

    const std::string second = repeated_fields(*b, d.stats().sequences);

    same("first header", first, "48x32 a2 r5 b12345 p48 false c1 truetrue 60/1");
    // Pinned as found: the repeated header without an extension keeps the first extension's
    // profile and progressive flag, but its rate drops the extension's factor.
    same("repeated header", second, "r3 p48 false c1 falsefalse 25/1 s2");
    // A stream with no sequence header has none to report.
    Mpeg2Decoder empty(Bytes{0, 0, 1, 0xB2, 1});

    CHECK(!empty.sequence());
}

// The sequence headers and extensions the decoder refuses.
void test_sequence_refusals() {
    // A header and extension from the given fields, then a picture so the stream is read.
    auto stream = [](const Seq& s, const SeqExt& e) {
        BitWriter w;
        seq(w, s);
        seq_ext(w, e);
        textured_i(w, {}, 1);
        return w.bytes();
    };
    const Bytes truncated = {0, 0, 1, 0xB3, 0x03, 0x00, 0x20};

    pin("truncated", truncated, "mpeg2 at 0x0: truncated sequence header");
    pin("rate 0", stream({.rate = 0}, {}), "mpeg2 at 0x0: frame_rate_code 0");
    pin("rate 9", stream({.rate = 9}, {}), "mpeg2 at 0x0: frame_rate_code 9");
    pin("width 0", stream({.width = 0}, {}), "mpeg2 at 0x0: unsupported picture size 0x32");
    pin("width 40", stream({.width = 40}, {}), "mpeg2 at 0x0: unsupported picture size 40x32");
    pin("width 1936",
        stream({.width = 1936}, {}),
        "mpeg2 at 0x0: unsupported picture size 1936x32");
    pin("height 1168",
        stream({.height = 1168}, {}),
        "mpeg2 at 0x0: unsupported picture size 48x1168");
    pin("height 0", stream({.height = 0}, {}), "mpeg2 at 0x0: unsupported picture size 48x0");
    pin("height 40", stream({.height = 40}, {}), "mpeg2 at 0x0: unsupported picture size 48x40");
    pin("hext", stream({}, {.hext = 1}), "mpeg2 at 0xc: the size extension bits are set");
    pin("vext", stream({}, {.vext = 2}), "mpeg2 at 0xc: the size extension bits are set");
    pin("chroma 4:2:2",
        stream({}, {.chroma = 2}),
        "mpeg2 at 0xc: chroma_format 2 (only 4:2:0 is supported)");
    // A second header that changes the size.
    BitWriter w;

    start_with_i(w);
    seq(w, {.width = 64});
    textured_i(w, {}, 2);
    pin("size change", w.bytes(), "mpeg2 at 0x9d: the picture size changes from 48x32 to 64x32");
    BitWriter h;

    start_with_i(h);
    seq(h, {.height = 48});
    pin("height change", h.bytes(), "mpeg2 at 0x9d: the picture size changes from 48x32 to 48x48");
    // An extension with no header before it.
    BitWriter e;

    seq_ext(e, {});
    seq(e, {});
    pin("extension first",
        e.bytes(),
        "mpeg2 at 0x0: a sequence extension before a sequence header");
}

// A header, an extension, the picture `p`, then `tail` writes what follows.
Bytes header_then(const Pic& p, void (*tail)(BitWriter&)) {
    BitWriter w;

    seq(w, {});
    seq_ext(w, {});
    pic(w, p);
    tail(w);

    return w.bytes();
}

// One textured slice.
void a_slice(BitWriter& w) {
    textured_slice(w, {}, 1);
}

// Nothing.
void nothing(BitWriter&) {}

// The pictures the decoder refuses.
void test_picture_refusals() {
    BitWriter first;

    textured_i(first, {}, 1);
    pin("picture first", first.bytes(), "mpeg2 at 0x0: a picture before a sequence header");
    pin("type 0",
        header_then({.type = 0}, a_slice),
        "mpeg2 at 0x16: unsupported picture_coding_type");
    pin("type 4",
        header_then({.type = 4}, a_slice),
        "mpeg2 at 0x16: unsupported picture_coding_type");
    pin("no slices", header_then({}, nothing), "mpeg2 at 0x16: a picture without slices");
    pin("group before slice",
        header_then(
            {},
            [](BitWriter& w) {
                gop(w, true);
                textured_slice(w, {}, 1);
            }
        ),
        "mpeg2 at 0x27: start code 0xb8 before the picture's first slice");
    pin("top field",
        header_then({.structure = 1}, a_slice),
        "mpeg2 at 0x1e: picture_structure 1 (only frame pictures are supported)");
    pin("bottom field",
        header_then({.structure = 2}, a_slice),
        "mpeg2 at 0x1e: picture_structure 2 (only frame pictures are supported)");
    pin("concealment",
        header_then({.concealment = 1}, a_slice),
        "mpeg2 at 0x1e: concealment motion vectors are not supported");
    pin("dc 11 bits",
        header_then({.dc = 3}, a_slice),
        "mpeg2 at 0x1e: intra_dc_precision 11 bits is not allowed at Main Profile");
    pin("mpeg-1",
        header_then({.extension = false}, a_slice),
        "mpeg2 at 0x16: an MPEG-1 picture (no picture coding extension)");
}

// The slices the decoder refuses.
void test_slice_refusals() {
    pin("p first",
        header_then(
            {.type = 2, .f_code = {1, 1, 15, 15}},
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 001 1 1");
            }
        ),
        "mpeg2 at 0x16: a P picture without a reference frame");
    pin("row 2",
        header_then(
            {},
            [](BitWriter& w) {
                slice(w, 2, 5);
                w.code("1 1");
                intra_blocks(w, 1, false);
            }
        ),
        "mpeg2 at 0x27: slice row 2 outside the picture");
    pin("slice q 0",
        header_then(
            {},
            [](BitWriter& w) {
                slice(w, 0, 0);
                w.code("1 1");
                intra_blocks(w, 1, false);
            }
        ),
        "mpeg2 at 0x27: quantiser_scale_code 0");
    pin("bad address",
        header_then(
            {},
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("0000 0000 0000 1111");
            }
        ),
        "mpeg2 at 0x2b: bad macroblock_address_increment");
    pin("skip in i",
        header_then(
            {},
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 1");
                intra_blocks(w, 1, false);
                w.code("011 1");
                intra_blocks(w, 2, false);
            }
        ),
        "mpeg2 at 0x3d: skipped macroblock in an I picture");
}

// A P picture after start_with_i, its slices written by `body`, then the end of the sequence.
Bytes after_i(const Pic& p, void (*body)(BitWriter&), bool end = true) {
    BitWriter w;

    start_with_i(w, p.fpfd);
    pic(w, p);
    body(w);

    // The sequence end code.
    if (end) {
        w.start(0xB7);
    }

    return w.bytes();
}

constexpr Pic kP{.tr = 1, .type = 2, .f_code = {1, 1, 15, 15}};

// The macroblock addresses the decoder refuses, and a slice cut short.
void test_macroblock_refusals() {
    pin("skip past",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 1, 5);
                w.code("1 001 1 1 0011");
            }
        ),
        "mpeg2 at 0xb4: skipped macroblocks past the picture");
    pin("address past",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 1, 5);
                w.code("0011 001 1 1");
            }
        ),
        "mpeg2 at 0xb3: macroblock address 6 past the picture");
    // The residual bit of the last vector lies past the end of the stream.
    pin("overrun",
        after_i(
            {.tr = 1, .type = 2, .f_code = {2, 2, 15, 15}},
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("011 001 1 010");
            },
            false
        ),
        "mpeg2 at 0xb5: slice data runs past the next start code");
    pin("bad p type",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 0000 0000 1111");
            }
        ),
        "mpeg2 at 0xb3: bad macroblock_type in a P picture");
    pin("quant 0",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 0001 0 00000");
            }
        ),
        "mpeg2 at 0xb3: quantiser_scale_code 0");
}

// The macroblock modes the decoder refuses.
void test_macroblock_mode_refusals() {
    Pic field = kP;

    field.fpfd = 0;
    field.progressive = 0;
    pin("dual prime",
        after_i(
            field,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 001 11 1 1");
            }
        ),
        "mpeg2 at 0xb4: dual-prime prediction is not supported");
    pin("motion type 0",
        after_i(
            field,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 001 00 1 1");
            }
        ),
        "mpeg2 at 0xb4: reserved frame_motion_type 0");
}

// The coded block patterns and motion vectors the decoder refuses.
void test_pattern_and_vector_refusals() {
    pin("bad cbp",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 1 1 1 0000 0000 0 1111");
            }
        ),
        "mpeg2 at 0xb3: bad coded_block_pattern");
    pin("cbp 0",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 1 1 1 0000 0000 1 1111");
            }
        ),
        "mpeg2 at 0xb3: coded_block_pattern 0 (the 4:2:2 code) in 4:2:0");
    pin("f_code 0",
        after_i(
            {.tr = 1, .type = 2, .f_code = {0, 0, 15, 15}},
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 001 1 1");
            }
        ),
        "mpeg2 at 0xb3: f_code 0");
    pin("f_code 10",
        after_i(
            {.tr = 1, .type = 2, .f_code = {10, 1, 15, 15}},
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 001 1 1");
            }
        ),
        "mpeg2 at 0xb3: f_code 10");
    pin("bad motion code",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 001 0000 0010 0 1111");
            }
        ),
        "mpeg2 at 0xb3: bad motion_code");
}

// The blocks the decoder refuses.
void test_block_refusals() {
    pin("bad intra code",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 0001 1 100 0000 0000 0000 1 1111 1111");
            }
        ),
        "mpeg2 at 0xb4: bad DCT coefficient code 0000000000001111");
    pin("escape 0",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 0001 1 100" + esc(0, 0) + "10");
            }
        ),
        "mpeg2 at 0xb4: escape level 0");
    pin("intra run 63",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 0001 1 100" + esc(63, 5) + "10");
            }
        ),
        "mpeg2 at 0xb4: intra block coefficient index past 63");
    pin("non-intra run 63",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 01 1010 10" + esc(63, 1) + "10");
            }
        ),
        "mpeg2 at 0xb3: non-intra block coefficient index past 63");
    pin("bad non-intra code",
        after_i(
            kP,
            [](BitWriter& w) {
                slice(w, 0, 5);
                w.code("1 01 1010 0000 0000 0000 1 1111 1111");
            }
        ),
        "mpeg2 at 0xb3: bad DCT coefficient code 0000000000001111");
}

// A skipped B macroblock after an intra one is refused.
void test_skip_after_intra() {
    // A B picture whose first macroblock is intra and whose second is skipped.
    BitWriter w;

    start_with_i(w);
    pic(w, kP);
    p_simple(w);
    pic(w, {.tr = 2, .type = 3, .f_code = {1, 1, 1, 1}});
    slice(w, 0, 5);
    w.code("1 0001 1");
    intra_blocks(w, 3, false);
    w.code("011 0010 1 1");
    w.start(0xB7);
    pin("skip after intra",
        w.bytes(),
        "I0.0 b5dc5c42504e4710;mpeg2 at 0xfc: skipped B macroblock after an intra macroblock");
}

// I pictures with each intra coding choice: DC precision, VLC table, scan, quantiser type and
// field DCT.
void test_intra_pictures() {
    BitWriter a;

    start_with_i(a);
    textured_i(a, {.tr = 1, .ivlc = 1}, 2);
    a.start(0xB7);
    pin("intra zero and one",
        a.bytes(),
        "I0.0 b5dc5c42504e4710;I1.1 c445cb7cc328edbc; s1 g0/0 p200 sb0 o2 dc200 q20 v11 t20 f02 "
        "a20 pf02 fm0 fd0 mb12 sk0 cb72");
    BitWriter b;

    seq(b, {});
    seq_ext(b, {.progressive = 0});
    textured_i(b, {.dc = 1, .fpfd = 0, .qst = 1, .ivlc = 1, .alt = 1, .progressive = 0}, 3);
    textured_i(b, {.tr = 1, .dc = 2, .fpfd = 0, .alt = 1, .progressive = 0}, 4);
    b.start(0xB7);
    pin("intra precision and scan",
        b.bytes(),
        "I0.0 776f6b43f47b2b8b;I1.1 5792fea7cbb17cae; s1 g0/0 p200 sb0 o2 dc011 q11 v11 t20 f20 "
        "a02 pf20 fm0 fd6 mb12 sk0 cb72");
}

// An intra macroblock whose DC and AC values saturate.
void test_intra_saturation() {
    // Macroblock 0: a luma DC past 2047 after scaling, and AC levels that saturate.
    BitWriter c;

    seq(c, {});
    seq_ext(c, {});
    pic(c, {.dc = 2});
    slice(c, 0, 31);
    c.code("1 1");
    dc(c, true, 2047);
    c.code(esc(0, 2047) + esc(0, -2048) + esc(2, 1000) + "10");
    dc(c, true, -2047);
    c.code(esc(62, -2048) + "10");
    dc(c, true, 0);
    c.code("10");
    dc(c, true, 0);
    c.code("10");
    dc(c, false, 1000);
    c.code("10");
    dc(c, false, -1023);
    c.code("10");
    c.start(0xB7);
    pin("intra saturation",
        c.bytes(),
        "I0.0 7cd33921a8578b07; s1 g0/0 p100 sb0 o1 dc001 q10 v10 t10 f01 a10 pf01 fm0 fd0 mb1 sk0 "
        "cb6");
}

// The end of the data, or a second end code, after the last frame.
void test_end_of_stream() {
    // No sequence end code: the end of the data releases the last frame.
    BitWriter e;

    start_with_i(e);
    e.align();
    pin("no end code",
        e.bytes(),
        "I0.0 b5dc5c42504e4710; s1 g0/0 p100 sb0 o1 dc100 q10 v10 t10 f01 a10 pf01 fm0 fd0 mb6 sk0 "
        "cb36");
    // Two end codes: the second has no frame to release.
    e.start(0xB7);
    e.start(0xB7);
    pin("two end codes",
        e.bytes(),
        "I0.0 b5dc5c42504e4710; s1 g0/0 p100 sb0 o1 dc100 q10 v10 t10 f01 a10 pf01 fm0 fd0 mb6 sk0 "
        "cb36");
}

// The P picture of test_p_and_b: every P macroblock type, whole and half-sample vectors inside
// and outside the picture, a skipped macroblock.
void p_picture(BitWriter& w) {
    pic(w, {.tr = 3, .type = 2, .f_code = {2, 2, 15, 15}});
    slice(w, 0, 10);
    w.code("1 1");
    mv(w, 2, 1, 1);
    mv(w, -1, 0, 1);
    w.code("111");
    nb(w, "10");
    nb(w, "11 01000");
    nb(w, esc(3, 100));
    nb(w, "0111 110");
    w.code("1 01 01011");
    nb(w, "10");
    w.code("1 001");
    mv(w, 4, 0, 1);
    mv(w, -3, 1, 1);
    slice(w, 1, 4);
    w.code("1 00011");
    intra_blocks(w, 9, false);
    w.code("011 00001 00111 01001");
    nb(w, esc(0, -50));
}

// The first B picture of test_p_and_b: interpolated, forward and backward macroblocks, coded
// and not, and skipped macroblocks after each.
void b_picture_1(BitWriter& w) {
    pic(w, {.tr = 1, .type = 3, .f_code = {1, 1, 1, 1}});
    slice(w, 0, 8);
    w.code("1 11");
    mv(w, 3);
    mv(w, -2);
    mv(w, -1);
    mv(w, 5);
    w.code("1101");
    nb(w, "11 01010");
    w.code("011 0010");
    mv(w, 1);
    mv(w, 1);
    slice(w, 1, 8);
    w.code("1 0011");
    mv(w, -5);
    mv(w, 0);
    w.code("1100");
    nb(w, "11");
    w.code("011 011");
    mv(w, 2);
    mv(w, 2);
    w.code("1011");
    nb(w, "11");
}

// The second B picture of test_p_and_b: the quantiser-carrying types and an intra macroblock.
void b_picture_2(BitWriter& w) {
    pic(w, {.tr = 2, .type = 3, .f_code = {1, 1, 1, 1}});
    slice(w, 0, 8);
    w.code("1 010");
    mv(w, -7);
    mv(w, 3);
    w.code("011 00011");
    intra_blocks(w, 4, false);
    slice(w, 1, 8);
    w.code("1 000010 01100");
    mv(w, 1);
    mv(w, -1);
    w.code("1010");
    nb(w, "11");
    w.code("1 000011 11001");
    mv(w, -16);
    mv(w, 15);
    w.code("01011");
    nb(w, "11");
    w.code("1 00010 00010");
    mv(w, 0);
    mv(w, 0);
    mv(w, 0);
    mv(w, 0);
    w.code("001100");

    // All six blocks.
    for (int b = 0; b < 6; ++b) {
        nb(w, "11");
    }
}

// A second P picture: vectors that wrap past both ends of the f_code range, and the remaining
// P macroblock types.
void p_picture_wrap(BitWriter& w) {
    pic(w, {.tr = 6, .type = 2, .f_code = {1, 1, 15, 15}});
    slice(w, 0, 3);
    w.code("1 001");
    mv(w, 10);
    mv(w, 0);
    w.code("1 001");
    mv(w, 16);
    mv(w, 0);
    w.code("1 001");
    mv(w, -16);
    mv(w, 0);
    slice(w, 1, 3);
    w.code("1 1 1 1 111");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
    w.code("1 00010 11111");
    mv(w, 1);
    mv(w, 1);
    w.code("001101");
    nb(w, "10");
    nb(w, "10");
    w.code("1 000001 00001");
    intra_blocks(w, 2, false);
}

// I, P, B, B, P with frame prediction: the frames, their display order and the counters.
void test_p_and_b() {
    BitWriter w;

    start_with_i(w);
    p_picture(w);
    b_picture_1(w);
    b_picture_2(w);
    p_picture_wrap(w);
    w.start(0xB7);
    pin("p and b",
        w.bytes(),
        "I0.0 b5dc5c42504e4710;B1.2 618090c91e2fe204;B2.3 ce538fe461c2ac3d;P3.1 "
        "2be9e0098b2cd728;P6.4 43a52117a4995096; s1 g0/0 p122 sb0 o5 dc500 q50 v50 t50 f05 a50 "
        "pf05 fm0 fd0 mb26 sk4 cb77");
}

// The P picture of test_field_prediction: field and frame motion, field and frame DCT.
void field_p(BitWriter& w) {
    pic(w, {.tr = 3, .type = 2, .f_code = {3, 3, 15, 15}, .fpfd = 0, .progressive = 0});
    slice(w, 0, 5);
    w.code("1 1 01 1 1");
    mv(w, 2, 3, 2);
    mv(w, -1, 0, 2);
    w.code("0");
    mv(w, 0);
    mv(w, 1, 2, 2);
    w.code("1101");
    nb(w, "10");
    w.code("1 001 10");
    mv(w, 1, 0, 2);
    mv(w, 0);
    w.code("1 00010 01 0 01001 0");
    mv(w, -1, 1, 2);
    mv(w, 0);
    w.code("1");
    mv(w, 0);
    mv(w, -2, 3, 2);
    w.code("111");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
    slice(w, 1, 5);
    w.code("1 01 1 111");
    nb(w, "11");
    nb(w, "11");
    nb(w, "11");
    nb(w, "11");
    w.code("1 000001 0 00011");
    intra_blocks(w, 5, false);
    w.code("1 00011 1");
    intra_blocks(w, 6, false);
}

// The B picture of test_field_prediction: field motion in each direction, and a skipped
// macroblock after a field-predicted one.
void field_b(BitWriter& w) {
    pic(w, {.tr = 1, .type = 3, .f_code = {2, 2, 2, 2}, .fpfd = 0, .progressive = 0});
    slice(w, 0, 5);
    w.code("1 11 01 1 0");
    mv(w, 1, 0, 1);
    mv(w, 1, 1, 1);
    w.code("1");
    mv(w, -1, 1, 1);
    mv(w, 0);
    w.code("1");
    mv(w, 0);
    mv(w, -1, 0, 1);
    w.code("0");
    mv(w, 2, 0, 1);
    mv(w, 1, 0, 1);
    w.code("1101");
    nb(w, "10");
    w.code("011 010 10");
    mv(w, -2, 1, 1);
    mv(w, 3, 0, 1);
    slice(w, 1, 5);
    w.code("1 0011 01 0 1");
    mv(w, 0);
    mv(w, 0);
    w.code("0");
    mv(w, 1, 1, 1);
    mv(w, -1, 1, 1);
    w.code("1100");
    nb(w, "11");
    w.code("1 011 10 1");
    mv(w, 3, 1, 1);
    mv(w, -3, 0, 1);
    w.code("1011");
    nb(w, "11");
    w.code("1 10 01 0");
    mv(w, 0);
    mv(w, 0);
    w.code("1");
    mv(w, 0);
    mv(w, 0);
    w.code("1");
    mv(w, 1, 0, 1);
    mv(w, 0);
    w.code("0");
    mv(w, 0);
    mv(w, 1, 1, 1);
}

// Field prediction and field DCT in frame pictures of an interlaced sequence.
void test_field_prediction() {
    BitWriter w;

    start_with_i(w, 0);
    field_p(w);
    field_b(w);
    w.start(0xB7);
    pin("field prediction",
        w.bytes(),
        "I0.0 a62894b309f3bcdc;B1.2 de84f9e02b96b25b;P3.1 0322add43e040844; s1 g0/0 p111 sb0 o3 "
        "dc300 q30 v30 t30 f30 a30 pf30 fm5 fd8 mb17 sk1 cb60");
}

// A 36-macroblock row: the slice extension, address stuffing, and an escaped increment that
// skips 34 macroblocks.
void test_address_escape() {
    BitWriter w;

    seq(w, {.width = 576, .height = 16});
    seq_ext(w, {});
    pic(w, {.qst = 1});
    slice(w, 0, 9, true);
    w.code("0000 0001 111");

    // Thirty-six DC-only intra macroblocks.
    for (int k = 0; k < 36; ++k) {
        w.code("1 1");

        // Four luma blocks, then Cb and Cr.
        for (int b = 0; b < 6; ++b) {
            dc(w, b < 4, (k + b) % 5 - 2);
            w.code("10");
        }
    }

    pic(w, {.tr = 1, .type = 2, .f_code = {1, 1, 15, 15}, .qst = 1});
    slice(w, 0, 5);
    w.code("1 001");
    mv(w, 3);
    mv(w, 1);
    w.code("0000 0001 111 0000 0001 000 011 01 111");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
    nb(w, "10");
    w.start(0xB7);
    pin("address escape",
        w.bytes(),
        "I0.0 4bfb85457b5b1d25;P1.1 94f84bd015a91b04; s1 g0/0 p110 sb0 o2 dc200 q02 v20 t20 f02 "
        "a20 pf02 fm0 fd0 mb38 sk34 cb220");
}

// Quantiser matrices from the header and from a quantiser matrix extension, reset by a repeated
// header; groups of pictures, user data, an ignored extension and skipped B pictures.
void test_quantiser_matrices() {
    Matrix a{};
    Matrix b{};
    Matrix c{};

    // Three ramps.
    for (std::size_t k = 0; k < 64; ++k) {
        a[k] = static_cast<std::uint8_t>(k * 5 % 61 + 4);
        b[k] = static_cast<std::uint8_t>(k * 3 % 37 + 9);
        c[k] = static_cast<std::uint8_t>(16 + k % 3);
    }

    BitWriter w;

    seq(w, {.intra = &a, .non_intra = &b});
    seq_ext(w, {});
    w.start(0xB5);
    w.put(2, 4);  // a sequence display extension, ignored
    w.put(0, 8);
    gop(w, false);
    textured_i(w, {.tr = 2}, 1);
    pic(w, {.type = 3, .f_code = {1, 1, 1, 1}});
    slice(w, 0, 5);
    // Pinned as found: a skipped B picture's slices are not parsed, so these bytes pass.
    w.put(0xDEADBEEF, 32);
    pic(w, {.tr = 5, .type = 2, .f_code = {1, 1, 15, 15}});
    user_data(w);
    p_simple(w);
    gop(w, true);
    pic(w, {});
    quant_ext(w, &c, &a);
    w.start(0xB5);
    w.put(7, 4);  // a picture display extension, ignored
    w.put(0, 8);
    textured_slice(w, {}, 1);
    pic(w, {.tr = 1, .type = 2, .f_code = {1, 1, 15, 15}});
    p_simple(w);
    seq(w, {});
    textured_i(w, {}, 1);
    pic(w, {.tr = 1, .type = 2, .f_code = {1, 1, 15, 15}});
    quant_ext(w, nullptr, &c);
    p_simple(w);
    pic(w, {.tr = 2, .type = 2, .f_code = {1, 1, 15, 15}});
    quant_ext(w, &b, nullptr);
    p_simple(w);
    w.start(0xB7);
    pin("quantiser matrices",
        w.bytes(),
        "I2.0 4444cf99bd7d1608;P5.2 52d165f3cb9e8073;I0.3 636ba77e14acfcbc;P1.4 "
        "c6df221b8954a0b6;I0.5 b5dc5c42504e4710;P1.6 9e44107ffddd3515;P2.7 1d614bfffe9a7488; s2 "
        "g2/1 p340 sb1 o7 dc800 q80 v80 t80 f08 a80 pf08 fm0 fd0 mb34 sk0 cb168");
}

}  // namespace

// Runs each pinned check of the MPEG-2 decoder.
// NOLINTNEXTLINE(bugprone-exception-escape): a throw fails the test through std::terminate.
int main() {
    test_frame_rates();
    test_sequence_header_fields();
    test_sequence_refusals();
    test_picture_refusals();
    test_slice_refusals();
    test_macroblock_refusals();
    test_macroblock_mode_refusals();
    test_pattern_and_vector_refusals();
    test_block_refusals();
    test_skip_after_intra();
    test_intra_pictures();
    test_intra_saturation();
    test_end_of_stream();
    test_p_and_b();
    test_field_prediction();
    test_address_escape();
    test_quantiser_matrices();

    return openrac::test::result();
}
