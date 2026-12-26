/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The R5900's instructions that take more than one C expression, for the C
 * hostgen writes from a function's assembly (port/trespasser/translator/mips/asmc.py).
 *
 * Written from the instruction set's semantics, in C that the console's own
 * compiler also reads (GNU C89: no declarations after statements, no 128-bit
 * type), because the same text is built two ways: for the port, through ee.h,
 * on game memory; and for the offline check of a translation against retail
 * (rac1-decomp's tools/fcheck.py), on the console's memory. What differs is
 * given before this file is included:
 *
 *   OPENRAC_EE_PTR(a)   the host pointer for game address a
 *   OPENRAC_EE_MEM      a qualifier for every access (volatile on the console; none by default)
 *   openrac_u8 ... openrac_s64, openrac_f32   the integer and float types
 *   OPENRAC_EE_INLINE   static inline, as the compiler spells it
 *   openrac_ee_fdiv, openrac_ee_sqrt, openrac_ee_rsqrt, openrac_ee_cvtws
 *                       the FPU's divide, roots and conversion to integer
 *
 * A 128-bit register is two 64-bit halves (lo, hi). Values in registers are as
 * the EE keeps them: a 32-bit result sign-extended to 64 bits.
 */
#ifndef OPENRAC_EE_OPS_H
#define OPENRAC_EE_OPS_H

/* How memory is reached: nothing on the host (game C is built without type-based aliasing);
 * volatile where the compiler would assume it. */
#ifndef OPENRAC_EE_MEM
#define OPENRAC_EE_MEM
#endif

/* Sign-extends the low 32 bits of `x` to 64, as the EE keeps a 32-bit result in a register. */
#define OPENRAC_EE_S32(x) ((openrac_u64)(openrac_s64)(openrac_s32)(openrac_u32)(x))
/* The byte at game address `a`, as an lvalue: the unaligned loads and stores below read and
 * write one byte at a time through it. */
#define OPENRAC_EE_B(a) (*(volatile openrac_u8*)OPENRAC_EE_PTR(a))

/* A float's 32 bits, for moving a value between a float register and a general one. */
typedef union {
    openrac_f32 f;
    openrac_u32 u;
} openrac_ee_fbits;

/* Returns the float whose bits are the low 32 bits of `bits`. */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_f(openrac_u64 bits) {
    openrac_ee_fbits b;

    b.u = (openrac_u32)bits;
    return b.f;
}

/* Returns the 32 bits of the float `f`. */
OPENRAC_EE_INLINE openrac_u32 openrac_ee_bits(openrac_f32 f) {
    openrac_ee_fbits b;

    b.f = f;
    return b.u;
}

/* A double is software on the EE: its 64 bits travel in one general register (libgcc's
 * soft-float routines take and give them there), where the host's C has a double. */
typedef union {
    double d;
    openrac_u64 u;
} openrac_ee_dbits_u;

/* Returns the double whose 64 bits are `bits`. */
OPENRAC_EE_INLINE double openrac_ee_d(openrac_u64 bits) {
    openrac_ee_dbits_u b;

    b.u = bits;
    return b.d;
}

/* Returns the 64 bits of the double `d`, as a general register holds them. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_dbits(double d) {
    openrac_ee_dbits_u b;

    b.d = d;
    return b.u;
}

/* ---- Memory ---- */

/* lb: returns the signed byte at `a`, sign-extended to 64 bits. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lb(openrac_u32 a) {
    return (openrac_u64)(openrac_s64) * (OPENRAC_EE_MEM openrac_s8*)OPENRAC_EE_PTR(a);
}

/* lbu: returns the byte at `a`, zero-extended. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lbu(openrac_u32 a) {
    return *(OPENRAC_EE_MEM openrac_u8*)OPENRAC_EE_PTR(a);
}

/* lh: returns the signed halfword at `a`, sign-extended. The low bit of `a` is ignored. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lh(openrac_u32 a) {
    return (openrac_u64)(openrac_s64) * (OPENRAC_EE_MEM openrac_s16*)OPENRAC_EE_PTR(a & ~1u);
}

/* lhu: returns the halfword at `a`, zero-extended. The low bit of `a` is ignored. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lhu(openrac_u32 a) {
    return *(OPENRAC_EE_MEM openrac_u16*)OPENRAC_EE_PTR(a & ~1u);
}

/* lw: returns the word at `a`, sign-extended. The low two bits of `a` are ignored. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lw(openrac_u32 a) {
    return (openrac_u64)(openrac_s64) * (OPENRAC_EE_MEM openrac_s32*)OPENRAC_EE_PTR(a & ~3u);
}

/* lwu: returns the word at `a`, zero-extended. The low two bits of `a` are ignored. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lwu(openrac_u32 a) {
    return *(OPENRAC_EE_MEM openrac_u32*)OPENRAC_EE_PTR(a & ~3u);
}

/* ld: returns the doubleword at `a`. The low three bits of `a` are ignored. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_ld(openrac_u32 a) {
    return *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(a & ~7u);
}

/* lwc1: returns the float at `a`. The low two bits of `a` are ignored. */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_lwc1(openrac_u32 a) {
    return *(OPENRAC_EE_MEM openrac_f32*)OPENRAC_EE_PTR(a & ~3u);
}

/* sb: stores the low byte of `v` at `a`. */
OPENRAC_EE_INLINE void openrac_ee_sb(openrac_u32 a, openrac_u64 v) {
    *(OPENRAC_EE_MEM openrac_u8*)OPENRAC_EE_PTR(a) = (openrac_u8)v;
}

/* sh: stores the low halfword of `v` at `a`. The low bit of `a` is ignored. */
OPENRAC_EE_INLINE void openrac_ee_sh(openrac_u32 a, openrac_u64 v) {
    *(OPENRAC_EE_MEM openrac_u16*)OPENRAC_EE_PTR(a & ~1u) = (openrac_u16)v;
}

/* sw: stores the low word of `v` at `a`. The low two bits of `a` are ignored. */
OPENRAC_EE_INLINE void openrac_ee_sw(openrac_u32 a, openrac_u64 v) {
    *(OPENRAC_EE_MEM openrac_u32*)OPENRAC_EE_PTR(a & ~3u) = (openrac_u32)v;
}

/* sd: stores `v` at `a`. The low three bits of `a` are ignored. */
OPENRAC_EE_INLINE void openrac_ee_sd(openrac_u32 a, openrac_u64 v) {
    *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(a & ~7u) = v;
}

/* swc1: stores the float `v` at `a`. The low two bits of `a` are ignored. */
OPENRAC_EE_INLINE void openrac_ee_swc1(openrac_u32 a, openrac_f32 v) {
    *(OPENRAC_EE_MEM openrac_f32*)OPENRAC_EE_PTR(a & ~3u) = v;
}

/* lq: loads the quadword at `a` into `lo` (its low 8 bytes) and `hi`. lq and sq ignore the low
 * four bits of the address. */
OPENRAC_EE_INLINE void openrac_ee_lq(openrac_u32 a, openrac_u64* lo, openrac_u64* hi) {
    a &= ~15u;
    *lo = *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(a);
    *hi = *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(a + 8u);
}

/* sq: stores `lo` and `hi` as the quadword at `a`. */
OPENRAC_EE_INLINE void openrac_ee_sq(openrac_u32 a, openrac_u64 lo, openrac_u64 hi) {
    a &= ~15u;
    *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(a) = lo;
    *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(a + 8u) = hi;
}

/* ---- The scratchpad's copies ----
 *
 * A hand-written kernel moves data between main memory and the scratchpad's 16 KB by writing a
 * scratchpad DMA channel's MADR, QWC and SADR and then CHCR with STR (0x100): toSPR (channel 9)
 * or fromSPR (channel 8). hostgen (asm.spr_copies, asmc.py) keeps those words in the function's
 * own locals and makes the CHCR store this copy, over before the next instruction: the words read
 * back as a finished transfer leaves them (STR clear, QWC 0, both addresses past the data), so the
 * kernel's poll reads its data there. The scratchpad address wraps round its 16 KB. A transfer
 * started in any other mode than normal (a tag chain), or a register reached any other way, stops
 * the game: the port has no DMA controller. */
#ifndef openrac_ee_dma_register
/* Stops the game at a scratchpad DMA access the port does not copy: `function` and `at` name the
 * instruction, `address` the register (ee.cpp). Does not return. */
void openrac_ee_dma_register(const char* function, openrac_u32 at, openrac_u32 address);
#endif

/* Makes the copy a CHCR store with STR starts, on toSPR (`to_spr` nonzero, channel 9) or fromSPR
 * (channel 8), from the channel's words `chcr`, `madr`, `qwc` and `sadr`, and leaves them as a
 * finished transfer does. `function` and `at` name the store, for the stop on a mode the port
 * does not copy. */
OPENRAC_EE_INLINE void openrac_spr_copy(
    int to_spr,
    openrac_u32* chcr,
    openrac_u32* madr,
    openrac_u32* qwc,
    openrac_u32* sadr,
    const char* function,
    openrac_u32 at
) {
    openrac_u32 n = *qwc & 0xFFFFu, k, j;

    /* Only a CHCR store that sets STR starts a transfer. */
    if (!(*chcr & 0x100u)) {
        return;
    }

    /* CHCR's mode (bits 2 and 3) is not normal: a chain or interleave, which the port cannot
     * copy. */
    if ((*chcr >> 2) & 3u) {
        openrac_ee_dma_register(function, at, to_spr ? 0x1000D400u : 0x1000D000u);
        return;
    }

    /* The transfer, one quadword at a time. */
    for (k = 0; k < n; k++) {
        /* Main memory: the 32 MB of RAM (the uncached mirrors drop to it), or the port's own
         * regions (GUEST_PORT 0xE0..., GUEST_PORT_LOW 0x50..., GUEST_PORT_WORLDS 0x58...) where a
         * table the port grew for the game keeps what a transfer reads, whole. */
        openrac_u32 memory = *madr + 16u * k;

        memory = ((memory >> 28) == 0xEu || (memory >> 28) == 0x5u) ? (memory & ~15u)
                                                                    : (memory & 0x01FFFFF0u);
        openrac_u32 spr = 0x70000000u + ((*sadr + 16u * k) & 0x3FF0u);

        /* Each quadword as two doublewords. */
        for (j = 0; j < 16u; j += 8u) {
            /* toSPR reads main memory and writes the scratchpad; fromSPR the other way. */
            if (to_spr) {
                *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(spr + j) =
                    *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(memory + j);
            } else {
                *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(memory + j) =
                    *(OPENRAC_EE_MEM openrac_u64*)OPENRAC_EE_PTR(spr + j);
            }
        }
    }

    /* Leave the channel's words as a finished transfer does. */
    *madr += 16u * n;
    *sadr += 16u * n;
    *qwc = 0;
    *chcr &= ~0x100u;
}

/* A word load or store of a kernel through a base the translation cannot follow (asm.spr_copies,
 * asmc.py's DYNAMIC accesses: Up Your Arsenal's coll_line keeps toSPR's address in a register on
 * one path and a dummy one on another). The address is tested here: in a scratchpad DMA
 * channel's registers, the access is the function's own word, and a CHCR store with STR the
 * copy, as at a constant address; elsewhere the translation makes the plain access. Returns
 * nonzero when `a` is one of those registers. */
OPENRAC_EE_INLINE int openrac_spr_register(openrac_u32 a) {
    return (a & 0xFFFFFB00u) == 0x1000D000u;
}

/* The parameters through which a function hands its own words of the two scratchpad channels to
 * the helpers below: CHCR, MADR, QWC, TADR and SADR of channel 8 (fromSPR), then of channel 9
 * (toSPR). */
#define OPENRAC_SPR_CHANNELS                                                                       \
    openrac_u32 *chcr8, openrac_u32 *madr8, openrac_u32 *qwc8, openrac_u32 *tadr8,                 \
        openrac_u32 *sadr8, openrac_u32 *chcr9, openrac_u32 *madr9, openrac_u32 *qwc9,             \
        openrac_u32 *tadr9, openrac_u32 *sadr9

/* Returns the function's own word for the scratchpad DMA register `a`, picked from the channels'
 * words. A register the copies do not keep stops the game (`function` and `at` name the access);
 * the result is then null. */
OPENRAC_EE_INLINE openrac_u32* openrac_spr_word(
    openrac_u32 a, OPENRAC_SPR_CHANNELS, const char* function, openrac_u32 at
) {
    int to_spr = (a & 0x400u) != 0;

    /* The register's offset in its channel's block picks the word; bit 10 picked the channel. */
    switch (a & 0xFFu) {
        case 0x00:  // CHCR
            return to_spr ? chcr9 : chcr8;
        case 0x10:  // MADR
            return to_spr ? madr9 : madr8;
        case 0x20:  // QWC
            return to_spr ? qwc9 : qwc8;
        case 0x30:  // TADR
            return to_spr ? tadr9 : tadr8;
        case 0x80:  // SADR
            return to_spr ? sadr9 : sadr8;
        default:
            /* A register the copies do not keep: no kernel here does that. */
            openrac_ee_dma_register(function, at, a);
            return 0;
    }
}

/* Stores `v` in the scratchpad DMA register `a` (the function's own word for it), and starts the
 * copy when the store is to a CHCR. */
OPENRAC_EE_INLINE void openrac_spr_sw(
    openrac_u32 a, openrac_u32 v, OPENRAC_SPR_CHANNELS, const char* function, openrac_u32 at
) {
    openrac_u32* w = openrac_spr_word(
        a, chcr8, madr8, qwc8, tadr8, sadr8, chcr9, madr9, qwc9, tadr9, sadr9, function, at
    );

    /* A register the copies do not keep has stopped the game already. */
    if (!w) {
        return;
    }

    *w = v;

    /* A store to a CHCR may start its channel's copy. */
    if ((a & 0xFFu) == 0) {
        /* Bit 10 of the address picks toSPR (channel 9) over fromSPR (channel 8). */
        if (a & 0x400u) {
            openrac_spr_copy(1, chcr9, madr9, qwc9, sadr9, function, at);
        } else {
            openrac_spr_copy(0, chcr8, madr8, qwc8, sadr8, function, at);
        }
    }
}

/* Returns the scratchpad DMA register `a` as the function keeps it; 0 for a register it does not
 * keep. */
OPENRAC_EE_INLINE openrac_u32
openrac_spr_lw(openrac_u32 a, OPENRAC_SPR_CHANNELS, const char* function, openrac_u32 at) {
    openrac_u32* w = openrac_spr_word(
        a, chcr8, madr8, qwc8, tadr8, sadr8, chcr9, madr9, qwc9, tadr9, sadr9, function, at
    );
    return w ? *w : 0;
}

/* The unaligned halves (little-endian): lwl fills the register's high bytes from the aligned
 * word's bytes up to the address, lwr its low bytes from the address up; swl and swr store the
 * same bytes back. Byte by byte, as the definition reads.
 *
 * lwl: returns `old` with its high bytes replaced by the bytes of `a`'s word up to `a`,
 * sign-extended from 32 bits. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lwl(openrac_u32 a, openrac_u64 old) {
    openrac_u32 k = a & 3u, base = a & ~3u, v = (openrac_u32)old, j;

    /* The word's bytes up to `a` fill the register from its top byte down. */
    for (j = 0; j <= k; j++) {
        openrac_u32 at = 8u * (3u - k + j);

        v = (v & ~(0xFFu << at)) | ((openrac_u32)OPENRAC_EE_B(base + j) << at);
    }

    return OPENRAC_EE_S32(v);
}

/* lwr: returns `old` with its low bytes replaced by the bytes from `a` to the end of its word. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_lwr(openrac_u32 a, openrac_u64 old) {
    openrac_u32 k = a & 3u, v = (openrac_u32)old, j;

    /* The bytes from `a` to the word's end fill the register from its low byte up. */
    for (j = 0; j <= 3u - k; j++) {
        v = (v & ~(0xFFu << (8u * j))) | ((openrac_u32)OPENRAC_EE_B(a + j) << (8u * j));
    }
    /* A whole word is sign-extended; part of one leaves the upper half as it was. */

    return k == 0 ? OPENRAC_EE_S32(v) : ((old & 0xFFFFFFFF00000000ull) | v);
}

/* swl: stores the high bytes of `v`'s low word at the bytes of `a`'s word up to `a`. */
OPENRAC_EE_INLINE void openrac_ee_swl(openrac_u32 a, openrac_u64 v) {
    openrac_u32 k = a & 3u, base = a & ~3u, j;

    /* The register's top bytes go to the word's bytes up to `a`. */
    for (j = 0; j <= k; j++) {
        OPENRAC_EE_B(base + j) = (openrac_u8)((openrac_u32)v >> (8u * (3u - k + j)));
    }
}

/* swr: stores the low bytes of `v` from `a` to the end of its word. */
OPENRAC_EE_INLINE void openrac_ee_swr(openrac_u32 a, openrac_u64 v) {
    openrac_u32 k = a & 3u, j;

    /* The register's low bytes go from `a` to the word's end. */
    for (j = 0; j <= 3u - k; j++) {
        OPENRAC_EE_B(a + j) = (openrac_u8)((openrac_u32)v >> (8u * j));
    }
}

/* ldl: returns `v` with its high bytes replaced by the bytes of `a`'s doubleword up to `a`. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_ldl(openrac_u32 a, openrac_u64 v) {
    openrac_u32 k = a & 7u, base = a & ~7u, j;

    /* The doubleword's bytes up to `a` fill the register from its top byte down. */
    for (j = 0; j <= k; j++) {
        openrac_u32 at = 8u * (7u - k + j);

        v = (v & ~((openrac_u64)0xFF << at)) | ((openrac_u64)OPENRAC_EE_B(base + j) << at);
    }

    return v;
}

/* ldr: returns `v` with its low bytes replaced by the bytes from `a` to the end of its
 * doubleword. */
OPENRAC_EE_INLINE openrac_u64 openrac_ee_ldr(openrac_u32 a, openrac_u64 v) {
    openrac_u32 k = a & 7u, j;

    /* The bytes from `a` to the doubleword's end fill the register from its low byte up. */
    for (j = 0; j <= 7u - k; j++) {
        v = (v & ~((openrac_u64)0xFF << (8u * j))) | ((openrac_u64)OPENRAC_EE_B(a + j) << (8u * j));
    }

    return v;
}

/* sdl: stores the high bytes of `v` at the bytes of `a`'s doubleword up to `a`. */
OPENRAC_EE_INLINE void openrac_ee_sdl(openrac_u32 a, openrac_u64 v) {
    openrac_u32 k = a & 7u, base = a & ~7u, j;

    /* The register's top bytes go to the doubleword's bytes up to `a`. */
    for (j = 0; j <= k; j++) {
        OPENRAC_EE_B(base + j) = (openrac_u8)(v >> (8u * (7u - k + j)));
    }
}

/* sdr: stores the low bytes of `v` from `a` to the end of its doubleword. */
OPENRAC_EE_INLINE void openrac_ee_sdr(openrac_u32 a, openrac_u64 v) {
    openrac_u32 k = a & 7u, j;

    /* The register's low bytes go from `a` to the doubleword's end. */
    for (j = 0; j <= 7u - k; j++) {
        OPENRAC_EE_B(a + j) = (openrac_u8)(v >> (8u * j));
    }
}

/* ---- Multiply and divide ---- */

/* mult: multiplies the low words of `s` and `t` as signed numbers. LO and HI (`lo`, `hi`) each
 * get one 32-bit half of the product, sign-extended. Returns LO, for the instruction's rd. */
OPENRAC_EE_INLINE openrac_u64
openrac_ee_mult(openrac_u64 s, openrac_u64 t, openrac_u64* lo, openrac_u64* hi) {
    openrac_s64 p = (openrac_s64)(openrac_s32)s * (openrac_s64)(openrac_s32)t;

    *lo = OPENRAC_EE_S32((openrac_u64)p);
    *hi = OPENRAC_EE_S32((openrac_u64)p >> 32);
    return *lo;
}

/* multu: as mult, with the low words of `s` and `t` taken as unsigned. */
OPENRAC_EE_INLINE openrac_u64
openrac_ee_multu(openrac_u64 s, openrac_u64 t, openrac_u64* lo, openrac_u64* hi) {
    openrac_u64 p = (openrac_u64)(openrac_u32)s * (openrac_u64)(openrac_u32)t;

    *lo = OPENRAC_EE_S32(p);
    *hi = OPENRAC_EE_S32(p >> 32);
    return *lo;
}

/* madd, and maddu when `is_unsigned` is nonzero: adds the product of the low words of `s` and
 * `t` to HI:LO (`hi`, `lo`), each half sign-extended again. Returns LO, for the instruction's
 * rd. */
OPENRAC_EE_INLINE openrac_u64
openrac_ee_madd(openrac_u64 s, openrac_u64 t, openrac_u64* lo, openrac_u64* hi, int is_unsigned) {
    openrac_u64 acc = ((openrac_u64)(openrac_u32)*hi << 32) | (openrac_u32)*lo;

    /* maddu takes the words as unsigned, madd as signed. */
    if (is_unsigned) {
        acc += (openrac_u64)(openrac_u32)s * (openrac_u64)(openrac_u32)t;
    } else {
        acc += (openrac_u64)((openrac_s64)(openrac_s32)s * (openrac_s64)(openrac_s32)t);
    }

    *lo = OPENRAC_EE_S32(acc);
    *hi = OPENRAC_EE_S32(acc >> 32);

    return *lo;
}

/* div: divides the low word of `s` by that of `t`, signed: the quotient to LO (`lo`) and the
 * remainder to HI (`hi`), each sign-extended. A divisor of zero leaves LO -1 (or 1 for a
 * negative dividend) and HI the dividend; the most negative number over -1 is itself, remainder
 * 0. */
OPENRAC_EE_INLINE void openrac_ee_div(
    openrac_u64 s, openrac_u64 t, openrac_u64* lo, openrac_u64* hi
) {
    openrac_s32 a = (openrac_s32)s, b = (openrac_s32)t;

    /* These two cases trap on the host, so they get the EE's results instead. */
    if (b == 0) {
        *lo = OPENRAC_EE_S32(a < 0 ? 1 : -1);
        *hi = OPENRAC_EE_S32(a);
    } else if (a == (openrac_s32)0x80000000 && b == -1) {
        *lo = OPENRAC_EE_S32(a);
        *hi = 0;
    } else {
        *lo = OPENRAC_EE_S32(a / b);
        *hi = OPENRAC_EE_S32(a % b);
    }
}

/* divu: as div, unsigned. A divisor of zero leaves LO all ones and HI the dividend. */
OPENRAC_EE_INLINE void openrac_ee_divu(
    openrac_u64 s, openrac_u64 t, openrac_u64* lo, openrac_u64* hi
) {
    openrac_u32 a = (openrac_u32)s, b = (openrac_u32)t;

    /* A zero divisor traps on the host, so it gets the EE's result instead. */
    if (b == 0) {
        *lo = OPENRAC_EE_S32(0xFFFFFFFFu);
        *hi = OPENRAC_EE_S32(a);
    } else {
        *lo = OPENRAC_EE_S32(a / b);
        *hi = OPENRAC_EE_S32(a % b);
    }
}

/* ---- FPU ---- */

/* max.s: returns the larger of `a` and `b`. */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_max(openrac_f32 a, openrac_f32 b) {
    return a > b ? a : b;
}

/* min.s: returns the smaller of `a` and `b`. */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_min(openrac_f32 a, openrac_f32 b) {
    return a < b ? a : b;
}

/* abs.s: returns `a` with its sign bit clear. abs.s and neg.s work on the sign bit, not on the
 * value. */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_fabs(openrac_f32 a) {
    return openrac_ee_f(openrac_ee_bits(a) & 0x7FFFFFFFu);
}

/* neg.s: returns `a` with its sign bit flipped. */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_fneg(openrac_f32 a) {
    return openrac_ee_f(openrac_ee_bits(a) ^ 0x80000000u);
}

/* What a VU0 FMAC operation leaves: returns `a`, or a zero of its sign when it is too small for
 * the unit (a zero exponent). The host keeps denormals (hostgen.json asm.vu_flush). */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_vu_flush(openrac_f32 a) {
    const openrac_u32 bits = openrac_ee_bits(a);

    return (bits & 0x7F800000u) ? a : openrac_ee_f(bits & 0x80000000u);
}

/* ---- Multimedia (MMI): 128-bit registers as lanes ---- */

/* A 128-bit register as its two 64-bit halves: `lo` holds bits 0 to 63, `hi` bits 64 to 127. */
typedef struct {
    openrac_u64 lo, hi;
} openrac_ee_q;

/* Returns word `i` (0 to 3, from the low end) of `q`. */
OPENRAC_EE_INLINE openrac_u32 openrac_ee_w(openrac_ee_q q, int i) {
    return (openrac_u32)((i < 2 ? q.lo : q.hi) >> (32 * (i & 1)));
}

/* Sets word `i` (0 to 3) of `q` to `v`. */
OPENRAC_EE_INLINE void openrac_ee_setw(openrac_ee_q* q, int i, openrac_u32 v) {
    openrac_u64* half = i < 2 ? &q->lo : &q->hi;
    int at = 32 * (i & 1);

    *half = (*half & ~((openrac_u64)0xFFFFFFFFu << at)) | ((openrac_u64)v << at);
}

/* Returns halfword `i` (0 to 7) of `q`. */
OPENRAC_EE_INLINE openrac_u32 openrac_ee_h(openrac_ee_q q, int i) {
    return (openrac_u32)((i < 4 ? q.lo : q.hi) >> (16 * (i & 3))) & 0xFFFFu;
}

/* Sets halfword `i` (0 to 7) of `q` to the low 16 bits of `v`. */
OPENRAC_EE_INLINE void openrac_ee_seth(openrac_ee_q* q, int i, openrac_u32 v) {
    openrac_u64* half = i < 4 ? &q->lo : &q->hi;
    int at = 16 * (i & 3);

    *half = (*half & ~((openrac_u64)0xFFFFu << at)) | ((openrac_u64)(v & 0xFFFFu) << at);
}

/* Returns byte `i` (0 to 15) of `q`. */
OPENRAC_EE_INLINE openrac_u32 openrac_ee_b(openrac_ee_q q, int i) {
    return (openrac_u32)((i < 8 ? q.lo : q.hi) >> (8 * (i & 7))) & 0xFFu;
}

/* Sets byte `i` (0 to 15) of `q` to the low 8 bits of `v`. */
OPENRAC_EE_INLINE void openrac_ee_setb(openrac_ee_q* q, int i, openrac_u32 v) {
    openrac_u64* half = i < 8 ? &q->lo : &q->hi;
    int at = 8 * (i & 7);

    *half = (*half & ~((openrac_u64)0xFFu << at)) | ((openrac_u64)(v & 0xFFu) << at);
}

/* Returns the 128-bit value whose halves are `lo` and `hi`. */
OPENRAC_EE_INLINE openrac_ee_q openrac_ee_qof(openrac_u64 lo, openrac_u64 hi) {
    openrac_ee_q q;

    q.lo = lo;
    q.hi = hi;
    return q;
}

/* One MMI operation: d from s and t (rs and rt), sa the shift amount. Operations by number,
 * openrac_ee_mmi_* below; asmc.py writes the number. */
enum {
    OPENRAC_MMI_PADDW,
    OPENRAC_MMI_PSUBW,
    OPENRAC_MMI_PCGTW,
    OPENRAC_MMI_PMAXW,
    OPENRAC_MMI_PMINW,
    OPENRAC_MMI_PCEQW,
    OPENRAC_MMI_PADDH,
    OPENRAC_MMI_PSUBH,
    OPENRAC_MMI_PCGTH,
    OPENRAC_MMI_PMAXH,
    OPENRAC_MMI_PMINH,
    OPENRAC_MMI_PCEQH,
    OPENRAC_MMI_PADDB,
    OPENRAC_MMI_PSUBB,
    OPENRAC_MMI_PCGTB,
    OPENRAC_MMI_PCEQB,
    OPENRAC_MMI_PEXTLW,
    OPENRAC_MMI_PEXTUW,
    OPENRAC_MMI_PEXTLH,
    OPENRAC_MMI_PEXTUH,
    OPENRAC_MMI_PEXTLB,
    OPENRAC_MMI_PEXTUB,
    OPENRAC_MMI_PPACW,
    OPENRAC_MMI_PPACH,
    OPENRAC_MMI_PPACB,
    OPENRAC_MMI_PCPYLD,
    OPENRAC_MMI_PCPYUD,
    OPENRAC_MMI_PCPYH,
    OPENRAC_MMI_PAND,
    OPENRAC_MMI_POR,
    OPENRAC_MMI_PXOR,
    OPENRAC_MMI_PNOR,
    OPENRAC_MMI_PSLLW,
    OPENRAC_MMI_PSRLW,
    OPENRAC_MMI_PSRAW,
    OPENRAC_MMI_PSLLH,
    OPENRAC_MMI_PSRLH,
    OPENRAC_MMI_PSRAH,
    OPENRAC_MMI_PEXEW,
    OPENRAC_MMI_PEXCW,
    OPENRAC_MMI_PROT3W,
    OPENRAC_MMI_PEXEH,
    OPENRAC_MMI_PEXCH,
    OPENRAC_MMI_PREVH,
    OPENRAC_MMI_PABSW,
    OPENRAC_MMI_PABSH,
    OPENRAC_MMI_PADDUW,
    OPENRAC_MMI_PSUBUW,
    OPENRAC_MMI_PADDUH,
    OPENRAC_MMI_PSUBUH,
    OPENRAC_MMI_PADDUB,
    OPENRAC_MMI_PSUBUB,
    OPENRAC_MMI_PADDSW,
    OPENRAC_MMI_PSUBSW,
    OPENRAC_MMI_PADDSH,
    OPENRAC_MMI_PSUBSH,
    OPENRAC_MMI_PADDSB,
    OPENRAC_MMI_PSUBSB,
    OPENRAC_MMI_PLZCW,
    OPENRAC_MMI_PEXT5,
    OPENRAC_MMI_PPAC5,
    OPENRAC_MMI_PINTH,
    OPENRAC_MMI_PINTEH,
    OPENRAC_MMI_PSLLVW,
    OPENRAC_MMI_PSRLVW,
    OPENRAC_MMI_PSRAVW,
    OPENRAC_MMI_PADSBH
};

/* Returns `v` held to the range `lo` to `hi`, for the saturating operations. */
OPENRAC_EE_INLINE openrac_s64 openrac_ee_clamp(openrac_s64 v, openrac_s64 lo, openrac_s64 hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

/* Returns the result of MMI operation `op` (an OPENRAC_MMI_* number) on `s` (rs) and `t` (rt);
 * `sa` is the shift amount of the shifts by a constant. */
OPENRAC_EE_INLINE openrac_ee_q openrac_ee_mmi(int op, openrac_ee_q s, openrac_ee_q t, int sa) {
    openrac_ee_q d;
    int i;

    d.lo = 0;
    d.hi = 0;

    /* The lane-wise operations are grouped by lane width; the rest move lanes around. */
    switch (op) {
        /* Word lanes: four 32-bit results. */
        case OPENRAC_MMI_PADDW:
        case OPENRAC_MMI_PSUBW:
        case OPENRAC_MMI_PCGTW:
        case OPENRAC_MMI_PMAXW:
        case OPENRAC_MMI_PMINW:
        case OPENRAC_MMI_PCEQW:
        case OPENRAC_MMI_PADDUW:
        case OPENRAC_MMI_PSUBUW:
        case OPENRAC_MMI_PADDSW:
        case OPENRAC_MMI_PSUBSW:
        case OPENRAC_MMI_PABSW:
            /* Each of the four word lanes on its own. */
            for (i = 0; i < 4; i++) {
                openrac_s32 a = (openrac_s32)openrac_ee_w(s, i),
                            b = (openrac_s32)openrac_ee_w(t, i);
                openrac_u32 ua = (openrac_u32)a, ub = (openrac_u32)b, r = 0;

                /* The saturating forms clamp the exact result to the lane's signed or unsigned
                 * range. */
                switch (op) {
                    case OPENRAC_MMI_PADDW:
                        r = ua + ub;
                        break;
                    case OPENRAC_MMI_PSUBW:
                        r = ua - ub;
                        break;
                    case OPENRAC_MMI_PCGTW:
                        r = a > b ? 0xFFFFFFFFu : 0;
                        break;
                    case OPENRAC_MMI_PCEQW:
                        r = a == b ? 0xFFFFFFFFu : 0;
                        break;
                    case OPENRAC_MMI_PMAXW:
                        r = (openrac_u32)(a > b ? a : b);
                        break;
                    case OPENRAC_MMI_PMINW:
                        r = (openrac_u32)(a < b ? a : b);
                        break;
                    case OPENRAC_MMI_PADDUW:
                        r = (openrac_u32)openrac_ee_clamp((openrac_s64)ua + ub, 0, 0xFFFFFFFFll);
                        break;
                    case OPENRAC_MMI_PSUBUW:
                        r = (openrac_u32)openrac_ee_clamp((openrac_s64)ua - ub, 0, 0xFFFFFFFFll);
                        break;
                    case OPENRAC_MMI_PADDSW:
                        r = (openrac_u32)
                            openrac_ee_clamp((openrac_s64)a + b, -0x80000000ll, 0x7FFFFFFFll);
                        break;
                    case OPENRAC_MMI_PSUBSW:
                        r = (openrac_u32)
                            openrac_ee_clamp((openrac_s64)a - b, -0x80000000ll, 0x7FFFFFFFll);
                        break;
                    case OPENRAC_MMI_PABSW:
                        r = b == (openrac_s32)0x80000000 ? 0x7FFFFFFFu
                                                         : (openrac_u32)(b < 0 ? -b : b);
                        break;
                }

                openrac_ee_setw(&d, i, r);
            }

            break;
        /* Halfword lanes: eight 16-bit results. */
        case OPENRAC_MMI_PADDH:
        case OPENRAC_MMI_PSUBH:
        case OPENRAC_MMI_PCGTH:
        case OPENRAC_MMI_PMAXH:
        case OPENRAC_MMI_PMINH:
        case OPENRAC_MMI_PCEQH:
        case OPENRAC_MMI_PADDUH:
        case OPENRAC_MMI_PSUBUH:
        case OPENRAC_MMI_PADDSH:
        case OPENRAC_MMI_PSUBSH:
        case OPENRAC_MMI_PABSH:
            /* Each of the eight halfword lanes on its own. */
            for (i = 0; i < 8; i++) {
                openrac_s32 a = (openrac_s16)openrac_ee_h(s, i),
                            b = (openrac_s16)openrac_ee_h(t, i);
                openrac_s32 ua = (openrac_s32)openrac_ee_h(s, i),
                            ub = (openrac_s32)openrac_ee_h(t, i), r = 0;

                /* The saturating forms clamp the exact result to the lane's signed or unsigned
                 * range. */
                switch (op) {
                    case OPENRAC_MMI_PADDH:
                        r = a + b;
                        break;
                    case OPENRAC_MMI_PSUBH:
                        r = a - b;
                        break;
                    case OPENRAC_MMI_PCGTH:
                        r = a > b ? 0xFFFF : 0;
                        break;
                    case OPENRAC_MMI_PCEQH:
                        r = a == b ? 0xFFFF : 0;
                        break;
                    case OPENRAC_MMI_PMAXH:
                        r = a > b ? a : b;
                        break;
                    case OPENRAC_MMI_PMINH:
                        r = a < b ? a : b;
                        break;
                    case OPENRAC_MMI_PADDUH:
                        r = (openrac_s32)openrac_ee_clamp(ua + ub, 0, 0xFFFF);
                        break;
                    case OPENRAC_MMI_PSUBUH:
                        r = (openrac_s32)openrac_ee_clamp(ua - ub, 0, 0xFFFF);
                        break;
                    case OPENRAC_MMI_PADDSH:
                        r = (openrac_s32)openrac_ee_clamp(a + b, -0x8000, 0x7FFF);
                        break;
                    case OPENRAC_MMI_PSUBSH:
                        r = (openrac_s32)openrac_ee_clamp(a - b, -0x8000, 0x7FFF);
                        break;
                    case OPENRAC_MMI_PABSH:
                        r = b == -0x8000 ? 0x7FFF : (b < 0 ? -b : b);
                        break;
                }

                openrac_ee_seth(&d, i, (openrac_u32)r);
            }

            break;
        /* Byte lanes: sixteen 8-bit results. */
        case OPENRAC_MMI_PADDB:
        case OPENRAC_MMI_PSUBB:
        case OPENRAC_MMI_PCGTB:
        case OPENRAC_MMI_PCEQB:
        case OPENRAC_MMI_PADDUB:
        case OPENRAC_MMI_PSUBUB:
        case OPENRAC_MMI_PADDSB:
        case OPENRAC_MMI_PSUBSB:
            /* Each of the sixteen byte lanes on its own. */
            for (i = 0; i < 16; i++) {
                openrac_s32 a = (openrac_s8)openrac_ee_b(s, i), b = (openrac_s8)openrac_ee_b(t, i);

                openrac_s32 ua = (openrac_s32)openrac_ee_b(s, i),
                            ub = (openrac_s32)openrac_ee_b(t, i), r = 0;

                /* The saturating forms clamp the exact result to the lane's signed or unsigned
                 * range. */
                switch (op) {
                    case OPENRAC_MMI_PADDB:
                        r = a + b;
                        break;
                    case OPENRAC_MMI_PSUBB:
                        r = a - b;
                        break;
                    case OPENRAC_MMI_PCGTB:
                        r = a > b ? 0xFF : 0;
                        break;
                    case OPENRAC_MMI_PCEQB:
                        r = a == b ? 0xFF : 0;
                        break;
                    case OPENRAC_MMI_PADDUB:
                        r = (openrac_s32)openrac_ee_clamp(ua + ub, 0, 0xFF);
                        break;
                    case OPENRAC_MMI_PSUBUB:
                        r = (openrac_s32)openrac_ee_clamp(ua - ub, 0, 0xFF);
                        break;
                    case OPENRAC_MMI_PADDSB:
                        r = (openrac_s32)openrac_ee_clamp(a + b, -0x80, 0x7F);
                        break;
                    case OPENRAC_MMI_PSUBSB:
                        r = (openrac_s32)openrac_ee_clamp(a - b, -0x80, 0x7F);
                        break;
                }

                openrac_ee_setb(&d, i, (openrac_u32)r);
            }

            break;
        /* The low words of rt and rs interleaved, rt's first. */
        case OPENRAC_MMI_PEXTLW:
            openrac_ee_setw(&d, 0, openrac_ee_w(t, 0));
            openrac_ee_setw(&d, 1, openrac_ee_w(s, 0));
            openrac_ee_setw(&d, 2, openrac_ee_w(t, 1));
            openrac_ee_setw(&d, 3, openrac_ee_w(s, 1));
            break;
        /* The high words of rt and rs interleaved, rt's first. */
        case OPENRAC_MMI_PEXTUW:
            openrac_ee_setw(&d, 0, openrac_ee_w(t, 2));
            openrac_ee_setw(&d, 1, openrac_ee_w(s, 2));
            openrac_ee_setw(&d, 2, openrac_ee_w(t, 3));
            openrac_ee_setw(&d, 3, openrac_ee_w(s, 3));
            break;
        /* The halfwords of one doubleword of rt and rs interleaved: the low one, or the high
         * one. */
        case OPENRAC_MMI_PEXTLH:
        case OPENRAC_MMI_PEXTUH:
            /* Halfword i of each goes to lane 2i (rt's) and lane 2i + 1 (rs's). */
            for (i = 0; i < 4; i++) {
                int from = op == OPENRAC_MMI_PEXTLH ? i : i + 4;

                openrac_ee_seth(&d, 2 * i, openrac_ee_h(t, from));
                openrac_ee_seth(&d, 2 * i + 1, openrac_ee_h(s, from));
            }

            break;
        /* The bytes of one doubleword of rt and rs interleaved: the low one, or the high one. */
        case OPENRAC_MMI_PEXTLB:
        case OPENRAC_MMI_PEXTUB:
            /* Byte i of each goes to lane 2i (rt's) and lane 2i + 1 (rs's). */
            for (i = 0; i < 8; i++) {
                int from = op == OPENRAC_MMI_PEXTLB ? i : i + 8;

                openrac_ee_setb(&d, 2 * i, openrac_ee_b(t, from));
                openrac_ee_setb(&d, 2 * i + 1, openrac_ee_b(s, from));
            }

            break;
        /* The even words packed: rt's to the low doubleword, rs's to the high. */
        case OPENRAC_MMI_PPACW:
            openrac_ee_setw(&d, 0, openrac_ee_w(t, 0));
            openrac_ee_setw(&d, 1, openrac_ee_w(t, 2));
            openrac_ee_setw(&d, 2, openrac_ee_w(s, 0));
            openrac_ee_setw(&d, 3, openrac_ee_w(s, 2));
            break;
        /* The even halfwords packed: rt's to the low doubleword, rs's to the high. */
        case OPENRAC_MMI_PPACH:
            /* The four even halfwords of each source. */
            for (i = 0; i < 4; i++) {
                openrac_ee_seth(&d, i, openrac_ee_h(t, 2 * i));
                openrac_ee_seth(&d, i + 4, openrac_ee_h(s, 2 * i));
            }

            break;
        /* The even bytes packed: rt's to the low doubleword, rs's to the high. */
        case OPENRAC_MMI_PPACB:
            /* The eight even bytes of each source. */
            for (i = 0; i < 8; i++) {
                openrac_ee_setb(&d, i, openrac_ee_b(t, 2 * i));
                openrac_ee_setb(&d, i + 8, openrac_ee_b(s, 2 * i));
            }

            break;
        /* rt's low halfwords interleaved with rs's high ones. */
        case OPENRAC_MMI_PINTH:
            /* Lane 2i from rt's halfword i, lane 2i + 1 from rs's halfword i + 4. */
            for (i = 0; i < 4; i++) {
                openrac_ee_seth(&d, 2 * i, openrac_ee_h(t, i));
                openrac_ee_seth(&d, 2 * i + 1, openrac_ee_h(s, i + 4));
            }

            break;
        /* The even halfwords of rt and rs interleaved. */
        case OPENRAC_MMI_PINTEH:
            /* Lane 2i from rt's halfword 2i, lane 2i + 1 from rs's. */
            for (i = 0; i < 4; i++) {
                openrac_ee_seth(&d, 2 * i, openrac_ee_h(t, 2 * i));
                openrac_ee_seth(&d, 2 * i + 1, openrac_ee_h(s, 2 * i));
            }

            break;
        /* rt's low doubleword to the low half, rs's low doubleword to the high. */
        case OPENRAC_MMI_PCPYLD:
            d.lo = t.lo;
            d.hi = s.lo;
            break;
        /* rs's high doubleword to the low half, rt's high doubleword to the high. */
        case OPENRAC_MMI_PCPYUD:
            d.lo = s.hi;
            d.hi = t.hi;
            break;
        /* rt's halfword 0 across the low doubleword, its halfword 4 across the high. */
        case OPENRAC_MMI_PCPYH:
            /* Four copies in each doubleword. */
            for (i = 0; i < 4; i++) {
                openrac_ee_seth(&d, i, openrac_ee_h(t, 0));
                openrac_ee_seth(&d, i + 4, openrac_ee_h(t, 4));
            }

            break;
        /* The bitwise operations, on all 128 bits. */
        case OPENRAC_MMI_PAND:
            d.lo = s.lo & t.lo;
            d.hi = s.hi & t.hi;
            break;
        case OPENRAC_MMI_POR:
            d.lo = s.lo | t.lo;
            d.hi = s.hi | t.hi;
            break;
        case OPENRAC_MMI_PXOR:
            d.lo = s.lo ^ t.lo;
            d.hi = s.hi ^ t.hi;
            break;
        case OPENRAC_MMI_PNOR:
            d.lo = ~(s.lo | t.lo);
            d.hi = ~(s.hi | t.hi);
            break;
        /* Word shifts by the constant `sa`, its low five bits. */
        case OPENRAC_MMI_PSLLW:
        case OPENRAC_MMI_PSRLW:
        case OPENRAC_MMI_PSRAW:
            /* Each word of rt: shifted left, logically right, or arithmetically right. */
            for (i = 0; i < 4; i++) {
                openrac_u32 v = openrac_ee_w(t, i);
                int n = sa & 31;

                openrac_ee_setw(
                    &d,
                    i,
                    op == OPENRAC_MMI_PSLLW   ? v << n
                    : op == OPENRAC_MMI_PSRLW ? v >> n
                                              : (openrac_u32)((openrac_s32)v >> n)
                );
            }

            break;
        /* Halfword shifts by the constant `sa`, its low four bits. */
        case OPENRAC_MMI_PSLLH:
        case OPENRAC_MMI_PSRLH:
        case OPENRAC_MMI_PSRAH:
            /* Each halfword of rt: shifted left, logically right, or arithmetically right. */
            for (i = 0; i < 8; i++) {
                openrac_u32 v = openrac_ee_h(t, i);
                int n = sa & 15;

                openrac_ee_seth(
                    &d,
                    i,
                    op == OPENRAC_MMI_PSLLH   ? v << n
                    : op == OPENRAC_MMI_PSRLH ? v >> n
                                              : (openrac_u32)((openrac_s16)v >> n)
                );
            }

            break;
        /* Words 0 and 2 of rt swapped. */
        case OPENRAC_MMI_PEXEW:
            openrac_ee_setw(&d, 0, openrac_ee_w(t, 2));
            openrac_ee_setw(&d, 1, openrac_ee_w(t, 1));
            openrac_ee_setw(&d, 2, openrac_ee_w(t, 0));
            openrac_ee_setw(&d, 3, openrac_ee_w(t, 3));
            break;
        /* Words 1 and 2 of rt swapped. */
        case OPENRAC_MMI_PEXCW:
            openrac_ee_setw(&d, 0, openrac_ee_w(t, 0));
            openrac_ee_setw(&d, 1, openrac_ee_w(t, 2));
            openrac_ee_setw(&d, 2, openrac_ee_w(t, 1));
            openrac_ee_setw(&d, 3, openrac_ee_w(t, 3));
            break;
        /* Words 0 to 2 of rt rotated down by one. */
        case OPENRAC_MMI_PROT3W:
            openrac_ee_setw(&d, 0, openrac_ee_w(t, 1));
            openrac_ee_setw(&d, 1, openrac_ee_w(t, 2));
            openrac_ee_setw(&d, 2, openrac_ee_w(t, 0));
            openrac_ee_setw(&d, 3, openrac_ee_w(t, 3));
            break;
        case OPENRAC_MMI_PEXEH:
        case OPENRAC_MMI_PEXCH:
        case OPENRAC_MMI_PREVH:
            /* In each doubleword: pexeh swaps halfwords 0 and 2, pexch 1 and 2, prevh reverses
             * them. */
            for (i = 0; i < 8; i++) {
                int k = i & 3, from;

                /* `from` is the halfword of the same doubleword that lane k takes. */
                if (op == OPENRAC_MMI_PEXEH) {
                    from = k == 0 ? 2 : k == 2 ? 0 : k;
                } else if (op == OPENRAC_MMI_PEXCH) {
                    from = k == 1 ? 2 : k == 2 ? 1 : k;
                } else {
                    from = 3 - k;
                }

                openrac_ee_seth(&d, i, openrac_ee_h(t, (i & 4) + from));
            }

            break;
        case OPENRAC_MMI_PLZCW:
            /* For the two low words of rs: how many bits after the first equal it, minus one. */
            for (i = 0; i < 2; i++) {
                openrac_u32 v = openrac_ee_w(s, i), sign = v >> 31;
                int n = 0;

                /* Count the bits below the sign bit that equal it, 31 at most. */
                while (n < 31 && ((v >> (30 - n)) & 1u) == sign) {
                    n++;
                }

                openrac_ee_setw(&d, i, (openrac_u32)n);
            }

            d.hi = 0;
            break;
        /* Each word's 16-bit colour (5 bits each of red, green and blue, 1 of alpha) spread to 8
         * bits a field, each value at the top of its byte. */
        case OPENRAC_MMI_PEXT5:
            /* Each of the four words on its own. */
            for (i = 0; i < 4; i++) {
                openrac_u32 v = openrac_ee_w(t, i);

                openrac_ee_setw(
                    &d,
                    i,
                    ((v & 0x1Fu) << 3) | (((v >> 5) & 0x1Fu) << 11) | (((v >> 10) & 0x1Fu) << 19)
                        | (((v >> 15) & 1u) << 31)
                );
            }

            break;
        /* The reverse of pext5: each word's top 5 bits of each colour byte and its top bit, packed
         * to 16 bits. */
        case OPENRAC_MMI_PPAC5:
            /* Each of the four words on its own. */
            for (i = 0; i < 4; i++) {
                openrac_u32 v = openrac_ee_w(t, i);

                openrac_ee_setw(
                    &d,
                    i,
                    ((v >> 3) & 0x1Fu) | (((v >> 11) & 0x1Fu) << 5) | (((v >> 19) & 0x1Fu) << 10)
                        | ((v >> 31) << 15)
                );
            }

            break;
        case OPENRAC_MMI_PSLLVW:
        case OPENRAC_MMI_PSRLVW:
        case OPENRAC_MMI_PSRAVW:
            /* Words 0 and 2 of rt, each shifted by the low five bits of the same word of rs; each
             * result sign-extended to its doubleword. */
            for (i = 0; i < 2; i++) {
                openrac_u32 v = openrac_ee_w(t, 2 * i), r;
                int n = (int)(openrac_ee_w(s, 2 * i) & 31u);

                r = op == OPENRAC_MMI_PSLLVW   ? v << n
                    : op == OPENRAC_MMI_PSRLVW ? v >> n
                                               : (openrac_u32)((openrac_s32)v >> n);

                /* Word 0's result fills the low doubleword, word 2's the high. */
                if (i == 0) {
                    d.lo = OPENRAC_EE_S32(r);
                } else {
                    d.hi = OPENRAC_EE_S32(r);
                }
            }

            break;
        case OPENRAC_MMI_PADSBH:
            /* The low four halfwords subtracted, the high four added. */
            for (i = 0; i < 8; i++) {
                openrac_u32 a = openrac_ee_h(s, i), b = openrac_ee_h(t, i);

                openrac_ee_seth(&d, i, i < 4 ? a - b : a + b);
            }

            break;
    }

    return d;
}

/* The parallel multiplies and divides, on LO and HI as 128-bit registers (lo and hi: their two
 * doublewords each, the second the LO1 / HI1 of mult1 and div1). The result in rd, where the
 * operation has one. */
enum {
    OPENRAC_PMUL_PMULTW,
    OPENRAC_PMUL_PMULTUW,
    OPENRAC_PMUL_PMADDW,
    OPENRAC_PMUL_PMADDUW,
    OPENRAC_PMUL_PMSUBW,
    OPENRAC_PMUL_PMADDH,
    OPENRAC_PMUL_PMSUBH,
    OPENRAC_PMUL_PHMADH,
    OPENRAC_PMUL_PHMSBH,
    OPENRAC_PMUL_PDIVW,
    OPENRAC_PMUL_PDIVUW,
    OPENRAC_PMUL_PDIVBW
};

/* Sets doubleword `i` (0 the low one, 1 the high) of `q` to `v`. */
OPENRAC_EE_INLINE void openrac_ee_setd(openrac_ee_q* q, int i, openrac_u64 v) {
    /* `i` picks the half. */
    if (i == 0) {
        q->lo = v;
    } else {
        q->hi = v;
    }
}

/* Runs parallel multiply or divide `op` (an OPENRAC_PMUL_* number) on `s` (rs) and `t` (rt),
 * reading and writing LO and HI through `lo` and `hi`. Returns the value for rd; zero where the
 * operation has none. */
OPENRAC_EE_INLINE openrac_ee_q
openrac_ee_pmul(int op, openrac_ee_q s, openrac_ee_q t, openrac_ee_q* lo, openrac_ee_q* hi) {
    openrac_ee_q d;
    int i;

    d.lo = 0;
    d.hi = 0;

    /* Grouped by how the results are laid out in LO and HI. */
    switch (op) {
        case OPENRAC_PMUL_PMULTW:
        case OPENRAC_PMUL_PMULTUW:
        case OPENRAC_PMUL_PMADDW:
        case OPENRAC_PMUL_PMADDUW:
        case OPENRAC_PMUL_PMSUBW:
            /* Words 0 and 2: two 64-bit results, each also split over LO and HI (a sign-extended
             * word each), the accumulating ones from HI:LO as they were. Not a sum. */
            for (i = 0; i < 2; i++) {
                openrac_u32 a = openrac_ee_w(s, 2 * i), b = openrac_ee_w(t, 2 * i);

                openrac_u64 p, acc;

                /* The unsigned forms take the words as unsigned, the rest as signed. */
                if (op == OPENRAC_PMUL_PMULTUW || op == OPENRAC_PMUL_PMADDUW) {
                    p = (openrac_u64)a * (openrac_u64)b;
                } else {
                    p = (openrac_u64)((openrac_s64)(openrac_s32)a * (openrac_s64)(openrac_s32)b);
                }

                acc = ((openrac_u64)openrac_ee_w(*hi, 2 * i) << 32) | openrac_ee_w(*lo, 2 * i);

                /* The plain multiplies start afresh; pmsubw subtracts from HI:LO, the madds add to
                 * it. */
                if (op == OPENRAC_PMUL_PMULTW || op == OPENRAC_PMUL_PMULTUW) {
                    acc = p;
                } else if (op == OPENRAC_PMUL_PMSUBW) {
                    acc -= p;
                } else {
                    acc += p;
                }

                openrac_ee_setd(lo, i, OPENRAC_EE_S32(acc));
                openrac_ee_setd(hi, i, OPENRAC_EE_S32(acc >> 32));
                openrac_ee_setd(&d, i, acc);
            }

            break;
        case OPENRAC_PMUL_PMADDH:
        case OPENRAC_PMUL_PMSUBH:
            /* Eight signed halfword products into the words of LO and HI as pmulth places them (LO
             * 0, 1, HI 0, 1, LO 2, 3, HI 2, 3), each added to or taken from the word there; rd the
             * even ones. */
            for (i = 0; i < 8; i++) {
                openrac_s32 p = (openrac_s32)(openrac_s16)openrac_ee_h(s, i)
                                * (openrac_s32)(openrac_s16)openrac_ee_h(t, i);
                openrac_ee_q* to = (i & 2) != 0 ? hi : lo;
                int w = (i & 1) | ((i & 4) >> 1);
                openrac_u32 cur = openrac_ee_w(*to, w);

                openrac_ee_setw(
                    to, w, op == OPENRAC_PMUL_PMADDH ? cur + (openrac_u32)p : cur - (openrac_u32)p
                );
            }

            openrac_ee_setw(&d, 0, openrac_ee_w(*lo, 0));
            openrac_ee_setw(&d, 1, openrac_ee_w(*hi, 0));
            openrac_ee_setw(&d, 2, openrac_ee_w(*lo, 2));
            openrac_ee_setw(&d, 3, openrac_ee_w(*hi, 2));
            break;
        case OPENRAC_PMUL_PHMADH:
        case OPENRAC_PMUL_PHMSBH:
            /* Each pair of halfword products summed (phmadh) or the lower taken from the higher
             * (phmsbh): pairs 0, 1, 2, 3 to LO word 0, HI word 0, LO word 2, HI word 2, and rd. The
             * odd words get the higher product (inverted for phmsbh), as the R5900 leaves them. */
            for (i = 0; i < 4; i++) {
                openrac_s32 low = (openrac_s32)(openrac_s16)openrac_ee_h(s, 2 * i)
                                  * (openrac_s32)(openrac_s16)openrac_ee_h(t, 2 * i);
                openrac_s32 high = (openrac_s32)(openrac_s16)openrac_ee_h(s, 2 * i + 1)
                                   * (openrac_s32)(openrac_s16)openrac_ee_h(t, 2 * i + 1);
                openrac_ee_q* to = (i & 1) != 0 ? hi : lo;
                int w = i & 2;

                /* phmadh sums the pair; phmsbh takes the lower product from the higher and inverts
                 * the odd word. */
                if (op == OPENRAC_PMUL_PHMADH) {
                    openrac_ee_setw(to, w, (openrac_u32)high + (openrac_u32)low);
                    openrac_ee_setw(to, w + 1, (openrac_u32)high);
                } else {
                    openrac_ee_setw(to, w, (openrac_u32)high - (openrac_u32)low);
                    openrac_ee_setw(to, w + 1, ~(openrac_u32)high);
                }

                openrac_ee_setw(&d, i, openrac_ee_w(*to, w));
            }

            break;
        case OPENRAC_PMUL_PDIVW:
        case OPENRAC_PMUL_PDIVUW:
            /* Words 0 and 2, as div and divu (a divisor of zero included): quotients in LO,
             * remainders in HI, a sign-extended word in each doubleword. */
            for (i = 0; i < 2; i++) {
                openrac_u64 q, r;

                /* pdivw divides as div, pdivuw as divu. */
                if (op == OPENRAC_PMUL_PDIVW) {
                    openrac_ee_div(openrac_ee_w(s, 2 * i), openrac_ee_w(t, 2 * i), &q, &r);
                } else {
                    openrac_ee_divu(openrac_ee_w(s, 2 * i), openrac_ee_w(t, 2 * i), &q, &r);
                }

                openrac_ee_setd(lo, i, q);
                openrac_ee_setd(hi, i, r);
            }

            break;
        case OPENRAC_PMUL_PDIVBW:
            /* Each word of rs over halfword 0 of rt, signed: quotients in LO's words, remainders in
             * HI's. */
            for (i = 0; i < 4; i++) {
                openrac_s32 a = (openrac_s32)openrac_ee_w(s, i),
                            b = (openrac_s16)openrac_ee_h(t, 0), q, r;

                /* A zero divisor and the most negative word over -1 trap on the host, so they get
                 * div's results. */
                if (b == 0) {
                    q = a < 0 ? 1 : -1;
                    r = a;
                } else if (a == (openrac_s32)0x80000000 && b == -1) {
                    q = a;
                    r = 0;
                } else {
                    q = a / b;
                    r = a % b;
                }

                openrac_ee_setw(lo, i, (openrac_u32)q);
                openrac_ee_setw(hi, i, (openrac_u32)r);
            }

            break;
    }

    return d;
}

/* pmfhl.slw: returns words 0 and 2 of HI:LO (`hi`, `lo`) as 64-bit numbers, saturated to 32 bits
 * and sign-extended. */
OPENRAC_EE_INLINE openrac_ee_q openrac_ee_pmfhl_slw(openrac_ee_q lo, openrac_ee_q hi) {
    openrac_ee_q d;
    int i;

    d.lo = 0;
    d.hi = 0;

    /* One 64-bit number per doubleword: HI's word above LO's. */
    for (i = 0; i < 2; i++) {
        openrac_s64 v =
            (openrac_s64)(((openrac_u64)openrac_ee_w(hi, 2 * i) << 32) | openrac_ee_w(lo, 2 * i));
        openrac_s64 c = v > 0x7FFFFFFF ? 0x7FFFFFFF : v < -0x7FFFFFFF - 1 ? -0x7FFFFFFF - 1 : v;

        openrac_ee_setd(&d, i, (openrac_u64)c);
    }

    return d;
}

/* pmfhl.lh: returns the even halfwords of `lo` and `hi`: LO 0, 2, HI 0, 2, then LO 4, 6, HI 4,
 * 6. */
OPENRAC_EE_INLINE openrac_ee_q openrac_ee_pmfhl_lh(openrac_ee_q lo, openrac_ee_q hi) {
    openrac_ee_q d;
    int i;

    d.lo = 0;
    d.hi = 0;

    /* The low doubleword's four results, then the high one's. */
    for (i = 0; i < 2; i++) {
        openrac_ee_seth(&d, 4 * i, openrac_ee_h(lo, 4 * i));
        openrac_ee_seth(&d, 4 * i + 1, openrac_ee_h(lo, 4 * i + 2));
        openrac_ee_seth(&d, 4 * i + 2, openrac_ee_h(hi, 4 * i));
        openrac_ee_seth(&d, 4 * i + 3, openrac_ee_h(hi, 4 * i + 2));
    }

    return d;
}

/* qfsrv: returns the low 128 bits of the 256 bits rs:rt (`s`:`t`) shifted right by `sa_bytes`
 * bytes, taken modulo 16 (mtsab and mtsah set SA, in bytes here). */
OPENRAC_EE_INLINE openrac_ee_q
openrac_ee_qfsrv(openrac_ee_q s, openrac_ee_q t, openrac_u32 sa_bytes) {
    openrac_ee_q d;
    int i;

    /* Result byte i is byte i + SA of rt:rs: from rt while it lasts, then from rs. */
    for (i = 0; i < 16; i++) {
        openrac_u32 k = (openrac_u32)i + (sa_bytes & 15u);

        openrac_ee_setb(&d, i, k < 16 ? openrac_ee_b(t, (int)k) : openrac_ee_b(s, (int)(k - 16)));
    }

    return d;
}

/* ---- VU0 in macro mode ----
 *
 * The vector unit's registers live as long as the program: hand-written routines leave results
 * there for the next one. vf0 is (0, 0, 0, 1) and is never written. */
typedef struct openrac_vu0_state {
    /* The 32 vector registers, each x, y, z and w. */
    openrac_f32 vf[32][4];
    /* The accumulator ACC, x, y, z and w. */
    openrac_f32 acc[4];
    /* The 16 integer registers vi0 to vi15. */
    openrac_u32 vi[16];
    /* The Q (divide result), I, R and P registers. */
    openrac_f32 q, i, r, p;
    /* Room for moving a register in the console's form (asmc.py), 16-aligned. */
    openrac_f32 scratch[4];
    /* The flags (CFC2 $vi16, $vi17, $vi18), kept by the functions that read them (asmc.py). */
    openrac_u32 status, mac, clip;
} openrac_vu0_state;

/* VU0's data memory, as the EE sees it, and where a macro-mode load or store through vi reaches:
 * a quadword index into its 4 KB (VLQI, VSQI, VLQD, VSQD, VILWR, VISWR), never main RAM. */
#define OPENRAC_VU0_DATA 0x11004000u

/* Returns the EE address of the quadword of VU0's data memory that integer register `vi` points
 * at; only its low 8 bits count (256 quadwords, 4 KB). */
OPENRAC_EE_INLINE openrac_u32 openrac_vu0_addr(openrac_u32 vi) {
    return OPENRAC_VU0_DATA + ((vi & 0xFFu) << 4);
}

/* Returns the MAC flag bits of one FMAC result `v` in field `c` (x 0 ... w 3; x is the top bit
 * of each group of four): zero (a zero or denormal exponent, which the VU reads as zero), sign,
 * and overflow (an exponent of 255, the host's infinity or NaN where the VU would have
 * saturated). Underflow is not seen: the host has flushed such a result to zero already. */
OPENRAC_EE_INLINE openrac_u32 openrac_vu0_mac(openrac_f32 v, int c) {
    openrac_u32 b = openrac_ee_bits(v), at = 3u - (openrac_u32)c, m = 0;

    /* A zero or denormal exponent sets the zero flag. */
    if ((b & 0x7F800000u) == 0) {
        m |= 1u << at;
    }

    /* The sign bit sets the sign flag. */
    if ((b & 0x80000000u) != 0) {
        m |= 0x10u << at;
    }

    /* An exponent of 255 sets the overflow flag. */
    if ((b & 0x7F800000u) == 0x7F800000u) {
        m |= 0x1000u << at;
    }

    return m;
}

/* Sets `vu`'s flags after an FMAC operation: MAC to `mac`, and STATUS's zero, sign, underflow
 * and overflow (bits 0 to 3) when any field has it, kept in their sticky bits (6 to 9). */
OPENRAC_EE_INLINE void openrac_vu0_set_mac(openrac_vu0_state* vu, openrac_u32 mac) {
    openrac_u32 s = 0;

    /* Any field's zero flag sets STATUS's zero bit. */
    if ((mac & 0x000Fu) != 0) {
        s |= 1u;
    }

    /* Any field's sign flag sets STATUS's sign bit. */
    if ((mac & 0x00F0u) != 0) {
        s |= 2u;
    }

    /* Any field's underflow flag sets STATUS's underflow bit. */
    if ((mac & 0x0F00u) != 0) {
        s |= 4u;
    }

    /* Any field's overflow flag sets STATUS's overflow bit. */
    if ((mac & 0xF000u) != 0) {
        s |= 8u;
    }

    vu->mac = mac;
    vu->status = (vu->status & ~0xFu) | s | (s << 6);
}

/* Sets `vu`'s STATUS after VDIV (`kind` 0), VSQRT (1) or VRSQRT (2) of `s` by `t`: its invalid
 * (0/0, the root of a negative number) and divide-by-zero bits (4, 5), and their sticky bits
 * (10, 11). */
OPENRAC_EE_INLINE void openrac_vu0_set_div(
    openrac_vu0_state* vu, int kind, openrac_f32 s, openrac_f32 t
) {
    int s_zero = (openrac_ee_bits(s) & 0x7F800000u) == 0;
    int t_zero = (openrac_ee_bits(t) & 0x7F800000u) == 0;
    int t_negative = !t_zero && (openrac_ee_bits(t) & 0x80000000u) != 0;
    openrac_u32 flags = 0;

    /* VSQRT fails only on a negative number; VDIV and VRSQRT on a zero divisor (invalid for 0/0),
     * and VRSQRT on a negative one too. */
    if (kind == 1) {
        flags = t_negative ? 0x10u : 0;
    } else if (t_zero) {
        flags = s_zero ? 0x10u : 0x20u;
    } else if (kind == 2 && t_negative) {
        flags = 0x10u;
    }

    vu->status = (vu->status & ~0x30u) | flags | (flags << 6);
}

/* Runs VCLIPw.xyz on `vu`'s clip flag: it moves up six bits (it keeps the last four judgements)
 * and takes `x`, `y` and `z` against +|`w`| and -|`w`|: bit 0 x > +|w|, bit 1 x < -|w|, then y,
 * then z. */
OPENRAC_EE_INLINE void openrac_vu0_clip(
    openrac_vu0_state* vu, openrac_f32 x, openrac_f32 y, openrac_f32 z, openrac_f32 w
) {
    openrac_f32 a = openrac_ee_f(openrac_ee_bits(w) & 0x7FFFFFFFu);
    openrac_u32 b = 0;

    /* Bit 0: x above +|w|. */
    if (x > a) {
        b |= 1u;
    }

    /* Bit 1: x below -|w|. */
    if (x < -a) {
        b |= 2u;
    }

    /* Bit 2: y above +|w|. */
    if (y > a) {
        b |= 4u;
    }

    /* Bit 3: y below -|w|. */
    if (y < -a) {
        b |= 8u;
    }

    /* Bit 4: z above +|w|. */
    if (z > a) {
        b |= 0x10u;
    }

    /* Bit 5: z below -|w|. */
    if (z < -a) {
        b |= 0x20u;
    }

    vu->clip = ((vu->clip << 6) | b) & 0xFFFFFFu;
}

/* Float to fixed point with `frac` fraction bits, as vftoi: returns `f` truncated and saturated.
 * A float with exponent 255 is a large number to the VU (a NaN to the host) and saturates by its
 * sign: the texture cache of the engine's later games reads 0x80000000 as "very close". */
OPENRAC_EE_INLINE openrac_u32 openrac_ee_ftoi(openrac_f32 f, int frac) {
    openrac_f32 v = f * (openrac_f32)(1 << frac);

    /* Exponent 255: the VU's largest number, saturated by its sign. */
    if ((openrac_ee_bits(f) & 0x7F800000u) == 0x7F800000u) {
        return (openrac_ee_bits(f) >> 31) != 0 ? 0x80000000u : 0x7FFFFFFFu;
    }

    /* 2^31 and above saturate high. */
    if (v >= openrac_ee_f(0x4F000000u)) { /* 2^31 */
        return 0x7FFFFFFFu;
    }

    /* -2^31 and below saturate low. */
    if (v <= openrac_ee_f(0xCF000000u)) {
        return 0x80000000u;
    }

    return (openrac_u32)(openrac_s32)v;
}

/* Fixed point with `frac` fraction bits to float, as vitof: returns the signed value of `bits`
 * over 2^frac. */
OPENRAC_EE_INLINE openrac_f32 openrac_ee_itof(openrac_u32 bits, int frac) {
    return (openrac_f32)(openrac_s32)bits / (openrac_f32)(1 << frac);
}

#endif /* OPENRAC_EE_OPS_H */
