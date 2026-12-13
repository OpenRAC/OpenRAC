// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the long helpers of openrac/ee_ops.h: the multimedia (MMI) lane
// operations (openrac_ee_mmi), the parallel multiplies and divides (openrac_ee_pmul) and the
// scratchpad DMA copies (openrac_spr_copy, openrac_spr_word, openrac_spr_sw, openrac_spr_lw). They
// reach every branch of those functions and pin today's behaviour, so a refactor that splits them
// can show it changed nothing.
//
// The expected values are worked out by hand from the R5900's instruction definitions (Toshiba's
// EE Core Instruction Set Manual) where it defines the result. Where it leaves the result undefined
// (a divide by zero, the odd words phmadh and phmsbh leave in LO and HI, the scratchpad's address
// wrap) the value is today's result, and the test says so. ee_ops.h is C, included here through
// ee.h, which declares it for C++ as well.

#include <cstdint>
#include <cstring>

#include "check.h"

// The scratchpad copies' stop, replaced so the test sees it instead of the program ending.
// NOLINTNEXTLINE(readability-identifier-naming): the name ee_ops.h calls, which this redirects.
#define openrac_ee_dma_register test_dma_stop

// Records a stop of the scratchpad copies: `function` and `at` name the access, `address` the DMA
// register. Stands in for ee.cpp's, which ends the program, and returns.
void test_dma_stop(const char* function, std::uint32_t at, std::uint32_t address);

#include "openrac/ee.h"
#include "openrac/memory.h"

namespace {

// The last stop test_dma_stop recorded, and how many it has.
struct DmaStop {
    int count = 0;              // stops recorded so far
    const char* function = "";  // the function the last one named
    std::uint32_t at = 0;       // the instruction's address it named
    std::uint32_t address = 0;  // the register it named
};

// The stops recorded so far, owned by main. test_dma_stop stands in for a C stop with no user
// pointer, so it reaches them through this one pointer; only the test's one thread touches it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): test_dma_stop's state.
DmaStop* g_stop = nullptr;

// The function's own words for the two scratchpad DMA channels: fromSPR (8) and toSPR (9).
struct Channels {
    // Each channel's CHCR, MADR, QWC, TADR and SADR registers, channel 8 then channel 9.
    std::uint32_t chcr8 = 0;
    std::uint32_t madr8 = 0;
    std::uint32_t qwc8 = 0;
    std::uint32_t tadr8 = 0;
    std::uint32_t sadr8 = 0;
    std::uint32_t chcr9 = 0;
    std::uint32_t madr9 = 0;
    std::uint32_t qwc9 = 0;
    std::uint32_t tadr9 = 0;
    std::uint32_t sadr9 = 0;
};

// The CHCR bit that starts a transfer (STR) (documented).
constexpr std::uint32_t kStr = 0x100u;
// The DMA registers of fromSPR (channel 8) and toSPR (channel 9) (documented).
constexpr std::uint32_t kFromSpr = 0x1000'D000u;
constexpr std::uint32_t kToSpr = 0x1000'D400u;

// Returns the 128-bit value whose words, from the low end, are `w0` to `w3`.
openrac_ee_q words(std::uint32_t w0, std::uint32_t w1, std::uint32_t w2, std::uint32_t w3) {
    return openrac_ee_qof(
        (static_cast<std::uint64_t>(w1) << 32) | w0, (static_cast<std::uint64_t>(w3) << 32) | w2
    );
}

// Returns the 128-bit value whose halfwords, from the low end, are `h`.
openrac_ee_q halves(const std::uint16_t (&h)[8]) {
    openrac_ee_q q = openrac_ee_qof(0, 0);

    // One halfword at a time, through the header's own setter.
    for (int i = 0; i < 8; i++) {
        openrac_ee_seth(&q, i, h[i]);
    }

    return q;
}

// Returns the 128-bit value whose bytes, from the low end, are `b`.
openrac_ee_q bytes(const std::uint8_t (&b)[16]) {
    openrac_ee_q q = openrac_ee_qof(0, 0);

    // One byte at a time, through the header's own setter.
    for (int i = 0; i < 16; i++) {
        openrac_ee_setb(&q, i, b[i]);
    }

    return q;
}

// Returns the 128-bit value whose two doublewords each hold the bytes `b`, from the low end.
openrac_ee_q twice(const std::uint8_t (&b)[8]) {
    std::uint8_t all[16];

    std::memcpy(all, b, 8);
    std::memcpy(all + 8, b, 8);
    return bytes(all);
}

// Returns true when `a` and `b` hold the same 128 bits.
bool same(openrac_ee_q a, openrac_ee_q b) {
    return a.lo == b.lo && a.hi == b.hi;
}

// ---- MMI: word lanes ----

// The word operands of the lane tests: each ternary of the word lanes goes both ways somewhere.
const openrac_ee_q kWordS = words(1, 0x8000'0000u, 0x7FFF'FFFFu, 0xFFFF'FFFFu);
const openrac_ee_q kWordT = words(2, 1, 0xFFFF'FFFFu, 0xFFFF'FFFFu);
// Operands that overflow a signed or unsigned word, for the saturating forms.
const openrac_ee_q kSatS = words(0x7FFF'FFFFu, 0x8000'0000u, 5, 0x8000'0000u);
const openrac_ee_q kSatT = words(1, 0xFFFF'FFFFu, 0xFFFF'FFFDu, 0x7FFF'FFFFu);

// The word lanes wrap (paddw, psubw), compare signed (pcgtw, pceqw, pmaxw, pminw) and take the
// absolute value of rt with the most negative word held at the largest (pabsw).
void test_word_lanes_wrap_and_compare() {
    const openrac_ee_q s = kWordS;
    const openrac_ee_q t = kWordT;

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDW, s, t, 0),
        words(3, 0x8000'0001u, 0x7FFF'FFFEu, 0xFFFF'FFFEu)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSUBW, s, t, 0),
        words(0xFFFF'FFFFu, 0x7FFF'FFFFu, 0x8000'0000u, 0)
    ));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PCGTW, s, t, 0), words(0, 0, 0xFFFF'FFFFu, 0)));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PCEQW, s, t, 0), words(0, 0, 0, 0xFFFF'FFFFu)));
    CHECK(
        same(openrac_ee_mmi(OPENRAC_MMI_PMAXW, s, t, 0), words(2, 1, 0x7FFF'FFFFu, 0xFFFF'FFFFu))
    );
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PMINW, s, t, 0),
        words(1, 0x8000'0000u, 0xFFFF'FFFFu, 0xFFFF'FFFFu)
    ));

    // pabsw reads rt only: -2^31 saturates, -5 becomes 5, the rest stay.
    const openrac_ee_q abs_t = words(0x8000'0000u, 0xFFFF'FFFBu, 7, 0);

    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PABSW, s, abs_t, 0), words(0x7FFF'FFFFu, 5, 7, 0)));
}

// The saturating word forms clamp to the unsigned (padduw, psubuw) or signed (paddsw, psubsw)
// range of a word.
void test_word_lanes_saturate() {
    const openrac_ee_q s = kSatS;
    const openrac_ee_q t = kSatT;

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDUW, s, t, 0),
        words(0x8000'0000u, 0xFFFF'FFFFu, 0xFFFF'FFFFu, 0xFFFF'FFFFu)
    ));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PSUBUW, s, t, 0), words(0x7FFF'FFFEu, 0, 0, 1)));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDSW, s, t, 0),
        words(0x7FFF'FFFFu, 0x8000'0000u, 2, 0xFFFF'FFFFu)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSUBSW, s, t, 0),
        words(0x7FFF'FFFEu, 0x8000'0001u, 8, 0x8000'0000u)
    ));
}

// ---- MMI: halfword and byte lanes ----

// The halfword operands: as signed, 32767, -32768, 1, -1, 5, -32768, 32767, 3 over 1, 1, 2, -1,
// -3, -1, -32768, 3.
const openrac_ee_q kHalfS =
    halves({0x7FFF, 0x8000, 0x0001, 0xFFFF, 0x0005, 0x8000, 0x7FFF, 0x0003});
const openrac_ee_q kHalfT =
    halves({0x0001, 0x0001, 0x0002, 0xFFFF, 0xFFFD, 0xFFFF, 0x8000, 0x0003});

// The halfword lanes wrap, compare signed, saturate to the unsigned or signed range of a halfword,
// and take the absolute value of rt with -32768 held at 32767.
void test_halfword_lanes() {
    const openrac_ee_q s = kHalfS;
    const openrac_ee_q t = kHalfT;

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDH, s, t, 0),
        halves({0x8000, 0x8001, 0x0003, 0xFFFE, 0x0002, 0x7FFF, 0xFFFF, 0x0006})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSUBH, s, t, 0),
        halves({0x7FFE, 0x7FFF, 0xFFFF, 0x0000, 0x0008, 0x8001, 0xFFFF, 0x0000})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PCGTH, s, t, 0), halves({0xFFFF, 0, 0, 0, 0xFFFF, 0, 0xFFFF, 0})
    ));
    CHECK(
        same(openrac_ee_mmi(OPENRAC_MMI_PCEQH, s, t, 0), halves({0, 0, 0, 0xFFFF, 0, 0, 0, 0xFFFF}))
    );
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PMAXH, s, t, 0),
        halves({0x7FFF, 0x0001, 0x0002, 0xFFFF, 0x0005, 0xFFFF, 0x7FFF, 0x0003})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PMINH, s, t, 0),
        halves({0x0001, 0x8000, 0x0001, 0xFFFF, 0xFFFD, 0x8000, 0x8000, 0x0003})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDUH, s, t, 0),
        halves({0x8000, 0x8001, 0x0003, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x0006})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSUBUH, s, t, 0), halves({0x7FFE, 0x7FFF, 0, 0, 0, 0, 0, 0})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDSH, s, t, 0),
        halves({0x7FFF, 0x8001, 0x0003, 0xFFFE, 0x0002, 0x8000, 0xFFFF, 0x0006})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSUBSH, s, t, 0),
        halves({0x7FFE, 0x8000, 0xFFFF, 0x0000, 0x0008, 0x8001, 0x7FFF, 0x0000})
    ));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PABSH, s, t, 0), halves({1, 1, 2, 1, 3, 1, 0x7FFF, 3})));
}

// The byte lanes wrap, compare signed and saturate to the unsigned or signed range of a byte. Both
// doublewords hold the same bytes, the halfword operands' values cut to 8 bits.
void test_byte_lanes() {
    const openrac_ee_q s = twice({0x7F, 0x80, 0x01, 0xFF, 0x05, 0x80, 0x7F, 0x03});
    const openrac_ee_q t = twice({0x01, 0x01, 0x02, 0xFF, 0xFD, 0xFF, 0x80, 0x03});

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDB, s, t, 0),
        twice({0x80, 0x81, 0x03, 0xFE, 0x02, 0x7F, 0xFF, 0x06})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSUBB, s, t, 0),
        twice({0x7E, 0x7F, 0xFF, 0x00, 0x08, 0x81, 0xFF, 0x00})
    ));
    CHECK(
        same(openrac_ee_mmi(OPENRAC_MMI_PCGTB, s, t, 0), twice({0xFF, 0, 0, 0, 0xFF, 0, 0xFF, 0}))
    );
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PCEQB, s, t, 0), twice({0, 0, 0, 0xFF, 0, 0, 0, 0xFF})));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDUB, s, t, 0),
        twice({0x80, 0x81, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0x06})
    ));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PSUBUB, s, t, 0), twice({0x7E, 0x7F, 0, 0, 0, 0, 0, 0})));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADDSB, s, t, 0),
        twice({0x7F, 0x81, 0x03, 0xFE, 0x02, 0x80, 0xFF, 0x06})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSUBSB, s, t, 0),
        twice({0x7E, 0x80, 0xFF, 0x00, 0x08, 0x81, 0x7F, 0x00})
    ));
}

// ---- MMI: moving lanes ----

// Words with their lane in the high byte: rs's 0x50..., rt's 0x60...
const openrac_ee_q kMoveS = words(0x5000'0000u, 0x5111'1111u, 0x5222'2222u, 0x5333'3333u);
const openrac_ee_q kMoveT = words(0x6000'0000u, 0x6111'1111u, 0x6222'2222u, 0x6333'3333u);

// The word moves interleave (pextlw, pextuw), pack (ppacw), copy doublewords (pcpyld, pcpyud) and
// reorder rt's words (pexew, pexcw, prot3w); the bitwise operations work on all 128 bits.
void test_word_moves_and_bitwise() {
    const openrac_ee_q s = kMoveS;
    const openrac_ee_q t = kMoveT;

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXTLW, s, t, 0),
        words(0x6000'0000u, 0x5000'0000u, 0x6111'1111u, 0x5111'1111u)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXTUW, s, t, 0),
        words(0x6222'2222u, 0x5222'2222u, 0x6333'3333u, 0x5333'3333u)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PPACW, s, t, 0),
        words(0x6000'0000u, 0x6222'2222u, 0x5000'0000u, 0x5222'2222u)
    ));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PCPYLD, s, t, 0), openrac_ee_qof(t.lo, s.lo)));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PCPYUD, s, t, 0), openrac_ee_qof(s.hi, t.hi)));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXEW, s, t, 0),
        words(0x6222'2222u, 0x6111'1111u, 0x6000'0000u, 0x6333'3333u)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXCW, s, t, 0),
        words(0x6000'0000u, 0x6222'2222u, 0x6111'1111u, 0x6333'3333u)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PROT3W, s, t, 0),
        words(0x6111'1111u, 0x6222'2222u, 0x6000'0000u, 0x6333'3333u)
    ));

    // The bitwise operations, written out on the halves.
    CHECK(
        same(openrac_ee_mmi(OPENRAC_MMI_PAND, s, t, 0), openrac_ee_qof(s.lo & t.lo, s.hi & t.hi))
    );
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_POR, s, t, 0), openrac_ee_qof(s.lo | t.lo, s.hi | t.hi)));
    CHECK(
        same(openrac_ee_mmi(OPENRAC_MMI_PXOR, s, t, 0), openrac_ee_qof(s.lo ^ t.lo, s.hi ^ t.hi))
    );
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PNOR, s, t, 0), openrac_ee_qof(~(s.lo | t.lo), ~(s.hi | t.hi))
    ));
}

// Halfwords with their lane in the low byte: rs's 0x5A0i, rt's 0x6B0i.
const openrac_ee_q kHalfMoveS =
    halves({0x5A00, 0x5A01, 0x5A02, 0x5A03, 0x5A04, 0x5A05, 0x5A06, 0x5A07});
const openrac_ee_q kHalfMoveT =
    halves({0x6B00, 0x6B01, 0x6B02, 0x6B03, 0x6B04, 0x6B05, 0x6B06, 0x6B07});

// The halfword moves interleave, pack, copy and reorder halfwords as the instructions define;
// padsbh subtracts in the low four lanes and adds in the high four.
void test_halfword_moves() {
    const openrac_ee_q s = kHalfMoveS;
    const openrac_ee_q t = kHalfMoveT;

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXTLH, s, t, 0),
        halves({0x6B00, 0x5A00, 0x6B01, 0x5A01, 0x6B02, 0x5A02, 0x6B03, 0x5A03})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXTUH, s, t, 0),
        halves({0x6B04, 0x5A04, 0x6B05, 0x5A05, 0x6B06, 0x5A06, 0x6B07, 0x5A07})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PPACH, s, t, 0),
        halves({0x6B00, 0x6B02, 0x6B04, 0x6B06, 0x5A00, 0x5A02, 0x5A04, 0x5A06})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PINTH, s, t, 0),
        halves({0x6B00, 0x5A04, 0x6B01, 0x5A05, 0x6B02, 0x5A06, 0x6B03, 0x5A07})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PINTEH, s, t, 0),
        halves({0x6B00, 0x5A00, 0x6B02, 0x5A02, 0x6B04, 0x5A04, 0x6B06, 0x5A06})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PCPYH, s, t, 0),
        halves({0x6B00, 0x6B00, 0x6B00, 0x6B00, 0x6B04, 0x6B04, 0x6B04, 0x6B04})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXEH, s, t, 0),
        halves({0x6B02, 0x6B01, 0x6B00, 0x6B03, 0x6B06, 0x6B05, 0x6B04, 0x6B07})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXCH, s, t, 0),
        halves({0x6B00, 0x6B02, 0x6B01, 0x6B03, 0x6B04, 0x6B06, 0x6B05, 0x6B07})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PREVH, s, t, 0),
        halves({0x6B03, 0x6B02, 0x6B01, 0x6B00, 0x6B07, 0x6B06, 0x6B05, 0x6B04})
    ));

    // 0x5A0i - 0x6B0i is -0x1100 in each low lane; 0x5A0i + 0x6B0i is 0xC500 + 2i in each high one.
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PADSBH, s, t, 0),
        halves({0xEF00, 0xEF00, 0xEF00, 0xEF00, 0xC508, 0xC50A, 0xC50C, 0xC50E})
    ));
}

// The byte moves interleave one doubleword of rt and rs (pextlb, pextub) or pack their even bytes
// (ppacb).
void test_byte_moves() {
    // rs's bytes are 0xA0 to 0xAF and rt's 0xB0 to 0xBF, from the low end.
    const openrac_ee_q s = words(0xA3A2'A1A0u, 0xA7A6'A5A4u, 0xABAA'A9A8u, 0xAFAE'ADACu);
    const openrac_ee_q t = words(0xB3B2'B1B0u, 0xB7B6'B5B4u, 0xBBBA'B9B8u, 0xBFBE'BDBCu);
    const openrac_ee_q low = words(0xA1B1'A0B0u, 0xA3B3'A2B2u, 0xA5B5'A4B4u, 0xA7B7'A6B6u);
    const openrac_ee_q high = words(0xA9B9'A8B8u, 0xABBB'AABAu, 0xADBD'ACBCu, 0xAFBF'AEBEu);
    const openrac_ee_q packed = words(0xB6B4'B2B0u, 0xBEBC'BAB8u, 0xA6A4'A2A0u, 0xAEAC'AAA8u);

    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PEXTLB, s, t, 0), low));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PEXTUB, s, t, 0), high));
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PPACB, s, t, 0), packed));
}

// ---- MMI: shifts and the rest ----

// The shifts by a constant use the low five bits of `sa` for words (33 shifts by 1) and the low
// four for halfwords (17 shifts by 1), left, logically right or arithmetically right.
void test_constant_shifts() {
    const openrac_ee_q t = words(0x8000'0001u, 0x0000'0010u, 0xF000'0000u, 0x7FFF'FFFFu);
    const openrac_ee_q h = halves({0x8001, 0x0010, 0xF000, 0x7FFF, 0x8001, 0x0010, 0xF000, 0x7FFF});
    const openrac_ee_q none = openrac_ee_qof(0, 0);

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSLLW, none, t, 33),
        words(0x0000'0002u, 0x0000'0020u, 0xE000'0000u, 0xFFFF'FFFEu)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSRLW, none, t, 33),
        words(0x4000'0000u, 0x0000'0008u, 0x7800'0000u, 0x3FFF'FFFFu)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSRAW, none, t, 33),
        words(0xC000'0000u, 0x0000'0008u, 0xF800'0000u, 0x3FFF'FFFFu)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSLLH, none, h, 17),
        halves({0x0002, 0x0020, 0xE000, 0xFFFE, 0x0002, 0x0020, 0xE000, 0xFFFE})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSRLH, none, h, 17),
        halves({0x4000, 0x0008, 0x7800, 0x3FFF, 0x4000, 0x0008, 0x7800, 0x3FFF})
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSRAH, none, h, 17),
        halves({0xC000, 0x0008, 0xF800, 0x3FFF, 0xC000, 0x0008, 0xF800, 0x3FFF})
    ));
}

// The variable shifts move words 0 and 2 of rt by the low five bits of the same words of rs (33
// shifts by 1) and sign-extend each result to its doubleword; words 1 and 3 are ignored.
void test_variable_shifts() {
    const openrac_ee_q s = words(33, 0xFFFF'FFFFu, 4, 0xFFFF'FFFFu);
    const openrac_ee_q t = words(0x8000'0001u, 0xDEAD'BEEFu, 0x0800'0000u, 0xDEAD'BEEFu);

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSLLVW, s, t, 0), openrac_ee_qof(2, 0xFFFF'FFFF'8000'0000ull)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSRLVW, s, t, 0), openrac_ee_qof(0x4000'0000u, 0x0080'0000u)
    ));
    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PSRAVW, s, t, 0),
        openrac_ee_qof(0xFFFF'FFFF'C000'0000ull, 0x0080'0000u)
    ));
}

// plzcw counts the bits after the sign bit that equal it in rs's two low words (31 for zero, 3 for
// 0xF0000000) and clears the high doubleword; pext5 and ppac5 spread and pack 16-bit colours.
void test_count_and_colours() {
    const openrac_ee_q s = words(0, 0xF000'0000u, 0x1234'5678u, 0x1234'5678u);
    const openrac_ee_q none = openrac_ee_qof(0, 0);

    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PLZCW, s, none, 0), words(31, 3, 0, 0)));

    // 0x861F: alpha set, blue 1, green 16, red 31; each 5-bit field goes to the top of its byte.
    const openrac_ee_q colour = words(0x861Fu, 0, 0xFFFF'0000u, 0x7FFFu);

    CHECK(same(
        openrac_ee_mmi(OPENRAC_MMI_PEXT5, none, colour, 0), words(0x8008'80F8u, 0, 0, 0x00F8'F8F8u)
    ));

    // ppac5 takes the top five bits of each colour byte and the alpha bit back.
    const openrac_ee_q spread = words(0x8008'80F8u, 0x7FFF'FFFFu, 0x0007'0707u, 0);

    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PPAC5, none, spread, 0), words(0x861Fu, 0x7FFFu, 0, 0)));
}

// An operation number outside the list gives zero (today's result: the switch has no default).
void test_unknown_mmi_gives_zero() {
    CHECK(same(openrac_ee_mmi(OPENRAC_MMI_PADSBH + 1, kWordS, kWordT, 0), openrac_ee_qof(0, 0)));
}

// ---- Parallel multiplies and divides ----

// pmultw and pmultuw multiply words 0 and 2, signed or unsigned, into HI:LO and rd; the madds add
// to HI:LO and pmsubw takes from it.
void test_word_multiplies() {
    // -2 * 3 in word 0 (0xFFFFFFFE * 3 unsigned), 0x10000 * 0x10000 in word 2.
    const openrac_ee_q s = words(0xFFFF'FFFEu, 0xAAAA'AAAAu, 0x1'0000u, 0xAAAA'AAAAu);
    const openrac_ee_q t = words(3, 0xBBBB'BBBBu, 0x1'0000u, 0xBBBB'BBBBu);
    constexpr std::uint64_t kAllOnes = 0xFFFF'FFFF'FFFF'FFFFull;
    // HI:LO before the accumulating forms: 5 in pair 0, 0xFFFFFFFF in pair 1.
    const openrac_ee_q lo_start = openrac_ee_qof(5, 0xFFFF'FFFFu);
    const openrac_ee_q hi_start = openrac_ee_qof(0, 0);
    openrac_ee_q lo = openrac_ee_qof(0x1111u, 0x2222u);
    openrac_ee_q hi = openrac_ee_qof(0x3333u, 0x4444u);

    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PMULTW, s, t, &lo, &hi),
        openrac_ee_qof(kAllOnes - 5, 0x1'0000'0000ull)
    ));
    CHECK(same(lo, openrac_ee_qof(kAllOnes - 5, 0)) && same(hi, openrac_ee_qof(kAllOnes, 1)));
    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PMULTUW, s, t, &lo, &hi),
        openrac_ee_qof(0x2'FFFF'FFFAull, 0x1'0000'0000ull)
    ));
    CHECK(same(lo, openrac_ee_qof(kAllOnes - 5, 0)) && same(hi, openrac_ee_qof(2, 1)));

    // 5 - 6 and 0xFFFFFFFF + 2^32.
    lo = lo_start;
    hi = hi_start;
    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PMADDW, s, t, &lo, &hi),
        openrac_ee_qof(kAllOnes, 0x1'FFFF'FFFFull)
    ));
    CHECK(same(lo, openrac_ee_qof(kAllOnes, kAllOnes)) && same(hi, openrac_ee_qof(kAllOnes, 1)));

    // 5 + 0x2FFFFFFFA and 0xFFFFFFFF + 2^32.
    lo = lo_start;
    hi = hi_start;
    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PMADDUW, s, t, &lo, &hi),
        openrac_ee_qof(0x2'FFFF'FFFFull, 0x1'FFFF'FFFFull)
    ));
    CHECK(same(lo, openrac_ee_qof(kAllOnes, kAllOnes)) && same(hi, openrac_ee_qof(2, 1)));

    // 5 + 6 and 0xFFFFFFFF - 2^32.
    lo = lo_start;
    hi = hi_start;
    CHECK(same(openrac_ee_pmul(OPENRAC_PMUL_PMSUBW, s, t, &lo, &hi), openrac_ee_qof(11, kAllOnes)));
    CHECK(same(lo, openrac_ee_qof(11, kAllOnes)) && same(hi, openrac_ee_qof(0, kAllOnes)));
}

// The halfword operands of the multiply-adds: products 10, 20, 30, 40, 50, 60, 70 and -3.
const openrac_ee_q kMulS = halves({1, 2, 3, 4, 5, 6, 7, 0xFFFF});
const openrac_ee_q kMulT = halves({10, 10, 10, 10, 10, 10, 10, 3});

// pmaddh and pmsubh add or take the eight products to LO 0, 1, HI 0, 1, LO 2, 3, HI 2, 3; rd is
// LO 0, HI 0, LO 2, HI 2.
void test_halfword_multiply_adds() {
    openrac_ee_q lo = words(100, 200, 300, 400);
    openrac_ee_q hi = words(1000, 2000, 3000, 4000);

    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PMADDH, kMulS, kMulT, &lo, &hi), words(110, 1030, 350, 3070)
    ));
    CHECK(same(lo, words(110, 220, 350, 460)) && same(hi, words(1030, 2040, 3070, 3997)));

    lo = words(100, 200, 300, 400);
    hi = words(1000, 2000, 3000, 4000);
    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PMSUBH, kMulS, kMulT, &lo, &hi), words(90, 970, 250, 2930)
    ));
    CHECK(same(lo, words(90, 180, 250, 340)) && same(hi, words(970, 1960, 2930, 4003)));
}

// phmadh sums each pair of products and phmsbh takes the lower from the higher, into LO 0, HI 0,
// LO 2, HI 2 and rd. The odd words (the higher product, inverted for phmsbh) are today's result.
void test_horizontal_multiply_adds() {
    openrac_ee_q lo = words(9, 9, 9, 9);
    openrac_ee_q hi = words(9, 9, 9, 9);

    CHECK(
        same(openrac_ee_pmul(OPENRAC_PMUL_PHMADH, kMulS, kMulT, &lo, &hi), words(30, 70, 110, 67))
    );
    CHECK(same(lo, words(30, 20, 110, 60)) && same(hi, words(70, 40, 67, 0xFFFF'FFFDu)));

    // 20 - 10, 40 - 30, 60 - 50, -3 - 70; the odd words ~20, ~40, ~60, ~-3.
    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PHMSBH, kMulS, kMulT, &lo, &hi),
        words(10, 10, 10, 0xFFFF'FFB7u)
    ));
    CHECK(same(lo, words(10, 0xFFFF'FFEBu, 10, 0xFFFF'FFC3u)));
    CHECK(same(hi, words(10, 0xFFFF'FFD7u, 0xFFFF'FFB7u, 2)));
}

// pdivw and pdivuw divide words 0 and 2 as div and divu: quotient in LO, remainder in HI, rd zero.
// Over zero, LO is 1 for a negative dividend (else -1, divu all ones) and HI the dividend (today's
// result: the manual leaves it undefined).
void test_word_divides() {
    const openrac_ee_q s = words(7, 0, 0xFFFF'FFF9u, 0);
    const openrac_ee_q t = words(2, 0, 0, 0);
    constexpr std::uint64_t kMinusSeven = 0xFFFF'FFFF'FFFF'FFF9ull;
    openrac_ee_q lo = openrac_ee_qof(0, 0);
    openrac_ee_q hi = openrac_ee_qof(0, 0);

    CHECK(same(openrac_ee_pmul(OPENRAC_PMUL_PDIVW, s, t, &lo, &hi), openrac_ee_qof(0, 0)));
    CHECK(same(lo, openrac_ee_qof(3, 1)) && same(hi, openrac_ee_qof(1, kMinusSeven)));
    CHECK(same(openrac_ee_pmul(OPENRAC_PMUL_PDIVUW, s, t, &lo, &hi), openrac_ee_qof(0, 0)));
    CHECK(
        same(lo, openrac_ee_qof(3, 0xFFFF'FFFF'FFFF'FFFFull))
        && same(hi, openrac_ee_qof(1, kMinusSeven))
    );
}

// pdivbw divides each word of rs by rt's halfword 0, signed. Over zero the quotient is 1 for a
// negative word and -1 for the rest, the remainder the word; -2^31 over -1 gives -2^31 and 0.
// Both are today's results (the manual leaves them undefined).
void test_divide_by_halfword() {
    const openrac_ee_q s = words(7, 0xFFFF'FFF9u, 0x8000'0000u, 9);
    openrac_ee_q lo = openrac_ee_qof(0, 0);
    openrac_ee_q hi = openrac_ee_qof(0, 0);

    CHECK(same(
        openrac_ee_pmul(OPENRAC_PMUL_PDIVBW, s, words(2, 0, 0, 0), &lo, &hi), openrac_ee_qof(0, 0)
    ));
    CHECK(same(lo, words(3, 0xFFFF'FFFDu, 0xC000'0000u, 4)));
    CHECK(same(hi, words(1, 0xFFFF'FFFFu, 0, 1)));

    // A divisor of -1 (0xFFFF).
    openrac_ee_pmul(OPENRAC_PMUL_PDIVBW, s, words(0xFFFF, 0, 0, 0), &lo, &hi);
    CHECK(same(lo, words(0xFFFF'FFF9u, 7, 0x8000'0000u, 0xFFFF'FFF7u)));
    CHECK(same(hi, words(0, 0, 0, 0)));

    // A divisor of zero.
    openrac_ee_pmul(OPENRAC_PMUL_PDIVBW, s, words(0, 0, 0, 0), &lo, &hi);
    CHECK(same(lo, words(0xFFFF'FFFFu, 1, 1, 0xFFFF'FFFFu)));
    CHECK(same(hi, s));
}

// An operation number outside the list gives zero and leaves LO and HI (today's result).
void test_unknown_pmul_changes_nothing() {
    openrac_ee_q lo = openrac_ee_qof(1, 2);
    openrac_ee_q hi = openrac_ee_qof(3, 4);

    CHECK(
        same(openrac_ee_pmul(OPENRAC_PMUL_PDIVBW + 1, kMulS, kMulT, &lo, &hi), openrac_ee_qof(0, 0))
    );
    CHECK(same(lo, openrac_ee_qof(1, 2)) && same(hi, openrac_ee_qof(3, 4)));
}

// ---- Scratchpad copies ----

// Returns the bytes at game address `address`, as G gives them.
std::uint8_t* guest_bytes(gaddr address) {
    return openrac_guest_base + address;
}

// Fills the `count` bytes at game address `address` with `first`, `first + 1`, and so on.
void fill(gaddr address, unsigned count, std::uint8_t first) {
    std::uint8_t* const p = guest_bytes(address);

    // Each byte one more than the last, so a copy's order shows.
    for (unsigned i = 0; i < count; i++) {
        p[i] = static_cast<std::uint8_t>(first + i);
    }
}

// Returns true when the `count` bytes at `a` and `b` are the same.
bool same_bytes(gaddr a, gaddr b, unsigned count) {
    return std::memcmp(G(a), G(b), count) == 0;
}

// A CHCR without STR copies nothing; one with STR in a mode other than normal stops at the
// channel's CHCR and leaves the words as they were.
void test_copy_starts_only_on_a_normal_transfer() {
    std::uint32_t chcr = 0x1u;
    std::uint32_t madr = 0x0010'0000u;
    std::uint32_t qwc = 1;
    std::uint32_t sadr = 0;

    fill(0x0010'0000u, 16, 0x10);
    std::memset(G(GUEST_SCRATCHPAD), 0, 16);
    openrac_spr_copy(1, &chcr, &madr, &qwc, &sadr, "f", 0x10);
    CHECK(chcr == 0x1u && madr == 0x0010'0000u && qwc == 1 && sadr == 0);
    CHECK(guest_bytes(GUEST_SCRATCHPAD)[0] == 0);

    // Chain mode (bit 2) on toSPR, then interleave (bit 3) on fromSPR.
    const int before = g_stop->count;

    chcr = kStr | 0x4u;
    openrac_spr_copy(1, &chcr, &madr, &qwc, &sadr, "chain", 0x20);
    CHECK(g_stop->count == before + 1 && g_stop->address == kToSpr && g_stop->at == 0x20);
    CHECK(std::strcmp(g_stop->function, "chain") == 0);
    chcr = kStr | 0x8u;
    openrac_spr_copy(0, &chcr, &madr, &qwc, &sadr, "interleave", 0x30);
    CHECK(g_stop->count == before + 2 && g_stop->address == kFromSpr && g_stop->at == 0x30);
    CHECK(chcr == (kStr | 0x8u) && madr == 0x0010'0000u && qwc == 1 && sadr == 0);
    CHECK(guest_bytes(GUEST_SCRATCHPAD)[0] == 0);
}

// toSPR copies QWC's low 16 bits of quadwords from main memory (an uncached mirror drops to RAM,
// the low four bits of MADR are dropped) to the scratchpad, whose address wraps round its 16 KB;
// the words end as a finished transfer leaves them. The wrap is today's behaviour.
void test_to_scratchpad_copies_and_wraps() {
    std::uint32_t chcr = kStr | 0x1u;
    std::uint32_t madr = 0x2010'0008u;
    std::uint32_t qwc = 0x1'0002u;
    std::uint32_t sadr = 0x3FF0u;

    fill(0x0010'0000u, 32, 0x40);
    openrac_spr_copy(1, &chcr, &madr, &qwc, &sadr, "to", 0);
    CHECK(same_bytes(GUEST_SCRATCHPAD + 0x3FF0u, 0x0010'0000u, 16));
    CHECK(same_bytes(GUEST_SCRATCHPAD, 0x0010'0010u, 16));
    CHECK(chcr == 0x1u && madr == 0x2010'0028u && qwc == 0 && sadr == 0x4010u);
}

// fromSPR copies the other way, to RAM or to the port's own regions (GUEST_PORT, GUEST_PORT_LOW),
// which keep their address whole.
void test_from_scratchpad_reaches_every_region() {
    const gaddr targets[] = {0x0010'0100u, GUEST_PORT + 0x100u, GUEST_PORT_LOW + 0x100u};

    fill(GUEST_SCRATCHPAD + 0x200u, 16, 0x90);

    // One transfer of one quadword to each kind of main memory.
    for (const gaddr target : targets) {
        std::uint32_t chcr = kStr;
        std::uint32_t madr = target;
        std::uint32_t qwc = 1;
        std::uint32_t sadr = 0x200u;

        std::memset(G(target), 0, 16);
        openrac_spr_copy(0, &chcr, &madr, &qwc, &sadr, "from", 0);
        CHECK(same_bytes(target, GUEST_SCRATCHPAD + 0x200u, 16));
        CHECK(chcr == 0 && madr == target + 16 && qwc == 0 && sadr == 0x210u);
    }
}

// Returns the word openrac_spr_word picks in `c` for register `a`, as an access named "word" at
// 0x40.
std::uint32_t* word_of(Channels& c, std::uint32_t a) {
    return openrac_spr_word(
        a,
        &c.chcr8,
        &c.madr8,
        &c.qwc8,
        &c.tadr8,
        &c.sadr8,
        &c.chcr9,
        &c.madr9,
        &c.qwc9,
        &c.tadr9,
        &c.sadr9,
        "word",
        0x40
    );
}

// Stores `v` in register `a` of `c` through openrac_spr_sw, as an access named "sw" at 0x50.
void store(Channels& c, std::uint32_t a, std::uint32_t v) {
    openrac_spr_sw(
        a,
        v,
        &c.chcr8,
        &c.madr8,
        &c.qwc8,
        &c.tadr8,
        &c.sadr8,
        &c.chcr9,
        &c.madr9,
        &c.qwc9,
        &c.tadr9,
        &c.sadr9,
        "sw",
        0x50
    );
}

// Returns register `a` of `c` through openrac_spr_lw, as an access named "lw" at 0x60.
std::uint32_t load(Channels& c, std::uint32_t a) {
    return openrac_spr_lw(
        a,
        &c.chcr8,
        &c.madr8,
        &c.qwc8,
        &c.tadr8,
        &c.sadr8,
        &c.chcr9,
        &c.madr9,
        &c.qwc9,
        &c.tadr9,
        &c.sadr9,
        "lw",
        0x60
    );
}

// openrac_spr_word picks the function's own word for each register the copies keep, on either
// channel (bit 10 of the address), and stops at any other with no word.
void test_register_words() {
    Channels c;

    CHECK(word_of(c, kFromSpr + 0x00u) == &c.chcr8 && word_of(c, kToSpr + 0x00u) == &c.chcr9);
    CHECK(word_of(c, kFromSpr + 0x10u) == &c.madr8 && word_of(c, kToSpr + 0x10u) == &c.madr9);
    CHECK(word_of(c, kFromSpr + 0x20u) == &c.qwc8 && word_of(c, kToSpr + 0x20u) == &c.qwc9);
    CHECK(word_of(c, kFromSpr + 0x30u) == &c.tadr8 && word_of(c, kToSpr + 0x30u) == &c.tadr9);
    CHECK(word_of(c, kFromSpr + 0x80u) == &c.sadr8 && word_of(c, kToSpr + 0x80u) == &c.sadr9);

    // 0x40 is a register the copies do not keep.
    const int before = g_stop->count;

    CHECK(word_of(c, kToSpr + 0x40u) == nullptr);
    CHECK(g_stop->count == before + 1 && g_stop->address == kToSpr + 0x40u && g_stop->at == 0x40);
}

// openrac_spr_sw stores the word and starts the copy on a CHCR store, on the channel bit 10 picks;
// openrac_spr_lw reads the words back.
void test_register_stores_and_loads() {
    Channels c;

    // toSPR: one quadword from RAM to scratchpad offset 0x400.
    fill(0x0010'0200u, 16, 0x20);
    store(c, kToSpr + 0x10u, 0x0010'0200u);
    store(c, kToSpr + 0x20u, 1);
    store(c, kToSpr + 0x80u, 0x400u);
    CHECK(load(c, kToSpr + 0x10u) == 0x0010'0200u && load(c, kToSpr + 0x20u) == 1);
    store(c, kToSpr, kStr);
    CHECK(same_bytes(GUEST_SCRATCHPAD + 0x400u, 0x0010'0200u, 16));
    CHECK(
        load(c, kToSpr) == 0 && load(c, kToSpr + 0x10u) == 0x0010'0210u
        && load(c, kToSpr + 0x20u) == 0
    );
    CHECK(load(c, kToSpr + 0x80u) == 0x410u);

    // fromSPR: the same quadword back to RAM at 0x00100300.
    std::memset(G(0x0010'0300u), 0, 16);
    store(c, kFromSpr + 0x10u, 0x0010'0300u);
    store(c, kFromSpr + 0x20u, 1);
    store(c, kFromSpr + 0x80u, 0x400u);
    store(c, kFromSpr + 0x30u, 0x1234u);
    store(c, kFromSpr, kStr);
    CHECK(same_bytes(0x0010'0300u, 0x0010'0200u, 16));
    CHECK(
        load(c, kFromSpr + 0x30u) == 0x1234u && c.tadr8 == 0x1234u
        && load(c, kFromSpr + 0x80u) == 0x410u
    );
}

// A store to a register the copies do not keep stops and stores nothing; a load of one stops and
// reads 0.
void test_unkept_register_stores_and_loads() {
    Channels c;
    const int before = g_stop->count;

    store(c, kFromSpr + 0x50u, 0xFFFF'FFFFu);
    CHECK(load(c, kFromSpr + 0x50u) == 0);
    CHECK(g_stop->count == before + 2 && g_stop->address == kFromSpr + 0x50u);
    CHECK(std::strcmp(g_stop->function, "lw") == 0 && g_stop->at == 0x60);
}

}  // namespace

void test_dma_stop(const char* function, std::uint32_t at, std::uint32_t address) {
    g_stop->count++;
    g_stop->function = function;
    g_stop->at = at;
    g_stop->address = address;
}

int main() {
    DmaStop stops;

    g_stop = &stops;
    openrac::runtime::Memory::create();
    test_word_lanes_wrap_and_compare();
    test_word_lanes_saturate();
    test_halfword_lanes();
    test_byte_lanes();
    test_word_moves_and_bitwise();
    test_halfword_moves();
    test_byte_moves();
    test_constant_shifts();
    test_variable_shifts();
    test_count_and_colours();
    test_unknown_mmi_gives_zero();
    test_word_multiplies();
    test_halfword_multiply_adds();
    test_horizontal_multiply_adds();
    test_word_divides();
    test_divide_by_halfword();
    test_unknown_pmul_changes_nothing();
    test_copy_starts_only_on_a_normal_transfer();
    test_to_scratchpad_copies_and_wraps();
    test_from_scratchpad_reaches_every_region();
    test_register_words();
    test_register_stores_and_loads();
    test_unkept_register_stores_and_loads();

    return openrac::test::result();
}
