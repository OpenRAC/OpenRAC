/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The C library's formatted printing, whose matching C takes the console compiler's va_list. That
 * is an address, which the callers pass as one, and hostgen has the host's own va_list for it. The
 * same C here with the arguments at an address, a doubleword each. */
#include "common.h"

typedef struct {
    u8 *p;
    s32 r;
    s32 w;
    s16 flags;
    s16 file;
    u8 *base;
    s32 size;
    s32 lbfsize;
    void *cookie;
    void *read;
    void *write;
    void *seek;
    void *close;
    u8 pad30[0x24];
    u8 *data;
} PrintFile_0011CEF0;

typedef struct {
    u8 *base;
    u32 len;
} PrintPiece_0011CEF0;

typedef struct {
    PrintPiece_0011CEF0 *iov;
    s32 iovcnt;
    s32 resid;
} PrintPieces_0011CEF0;

extern u8 *D_0013D770[]; /* the library's state */
extern s32 D_0013D774[]; /* the most bytes of a character */
extern char D_00150580[];
extern char D_00150590[];
extern char D_001505A0[];
extern char D_001505A8[];
extern char D_001505B0[];
extern char D_001505C8[];
extern char D_001505D0[];
extern char D_001505E8[];
extern char D_00150608[];
extern char D_00150610[];
extern s32 func_0011CDC0(void *file, const char *fmt, char *ap);
extern s32 func_0011CD78(PrintFile_0011CEF0 *fp, PrintPieces_0011CEF0 *uio); /* writes the pieces */
extern s32 func_0011B868(char *s); /* strlen */
extern s32 func_00119F08(u8 *state, s32 *wc, char *s, s32 n, s32 *mbstate); /* reads a character */
extern u8 *func_00119F3C(u8 *s, s32 c, u32 n); /* memchr */
extern s32 func_0011E8C0(PrintFile_0011CEF0 *fp); /* sets a file up */
extern u64 func_00127FB0(u64 a, u64 b); /* a / b */
extern u64 func_00128580(u64 a, u64 b); /* a % b */
extern char **func_00119310(void); /* localeconv */
extern s32 func_0011B018(double v); /* isinf */
extern s32 func_0011B060(double v); /* isnan */
extern char *func_0011E560(u8 *state, double v, s32 prec, s32 flags, char *sign, s32 *expt, s32 ch, s32 *ndig);
extern s32 func_0011E720(char *to, s32 expt, s32 ch); /* writes an exponent */

/* The next argument, read as a type: its low bytes of the doubleword. */
#define NEXT(type) (*(type *)((args += 8) - 8))

/* Adds count bytes at from to what is written, and writes when all eight pieces are taken. */
#define PUT(from, count)                   \
    {                                      \
        iovp->base = (u8 *)(from);         \
        iovp->len = (count);               \
        uio.resid += (count);              \
        iovp++;                            \
        if (++uio.iovcnt >= 8) {           \
            if (func_0011CD78(fp, &uio)) { \
                goto error;                \
            }                              \
            iovp = iov;                    \
        }                                  \
    }

/* Adds count bytes of the sixteen at with. */
#define PAD(count, with)  \
    n = (count);          \
    if (n > 0) {          \
        while (n > 16) {  \
            PUT(with, 16) \
            n -= 16;      \
        }                 \
        PUT(with, n)      \
    }

/* Prints fmt and its arguments to a file. Returns the number of bytes, or -1. */
s32 func_0011CEF0(u8 *data, void *file, const char *fmt0, char *ap) {
    PrintFile_0011CEF0 *fp = file;
    char *args = ap;
    char *fmt;
    s32 ch;
    s32 n;
    s32 m;
    char *cp;
    PrintPiece_0011CEF0 *iovp;
    s32 flags;
    s32 ret;
    s32 width;
    s32 prec;
    char softsign;
    char sign;
    s32 wc;
    s32 state;
    char *decimal_point;
    double _double;
    s32 expt;
    s32 expsize;
    s32 ndig;
    char expstr[7];
    u64 uquad;
    enum { OCT, DEC, HEX } base;
    s32 dprec;
    s32 realsz;
    s32 size;
    char *xdigs;
    PrintPieces_0011CEF0 uio;
    PrintPiece_0011CEF0 iov[8];
    char buf[348];
    char ox[2];

    decimal_point = *func_00119310();
    state = 0;
    if (!(fp->flags & 8) || fp->base == 0) {
        if (func_0011E8C0(fp)) {
            return -1;
        }
    }
    if ((fp->flags & 0x1A) == 0xA && fp->file >= 0) {
        return func_0011CDC0(fp, fmt0, ap);
    }
    fmt = (char *)fmt0;
    uio.iov = iovp = iov;
    uio.resid = 0;
    uio.iovcnt = 0;
    ret = 0;
    for (;;) {
        cp = fmt;
        while ((n = func_00119F08(D_0013D770[0], &wc, fmt, D_0013D774[0], &state)) > 0) {
            fmt += n;
            if (wc == '%') {
                fmt--;
                break;
            }
        }
        if ((m = fmt - cp) != 0) {
            PUT(cp, m)
            ret += m;
        }
        if (n <= 0) {
            goto done;
        }
        fmt++;
        flags = 0;
        dprec = 0;
        width = 0;
        prec = -1;
        sign = '\0';
rflag:
        ch = *fmt++;
reswitch:
        switch (ch) {
        case ' ':
            if (!sign) {
                sign = ' ';
            }
            goto rflag;
        case '#':
            flags |= 1;
            goto rflag;
        case '*':
            width = NEXT(s32);
            if (width >= 0) {
                goto rflag;
            }
            width = -width;
        case '-':
            flags |= 4;
            goto rflag;
        case '+':
            sign = '+';
            goto rflag;
        case '.':
            if ((ch = *fmt++) == '*') {
                n = NEXT(s32);
                prec = n < 0 ? -1 : n;
                goto rflag;
            }
            n = 0;
            while ((u32)(ch - '0') <= 9) {
                n = 10 * n + (ch - '0');
                ch = *fmt++;
            }
            prec = n < 0 ? -1 : n;
            goto reswitch;
        case '0':
            flags |= 0x80;
            goto rflag;
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9':
            n = 0;
            do {
                n = 10 * n + (ch - '0');
                ch = *fmt++;
            } while ((u32)(ch - '0') <= 9);
            width = n;
            goto reswitch;
        case 'L':
            flags |= 8;
            goto rflag;
        case 'h':
            flags |= 0x40;
            goto rflag;
        case 'l':
            if (*fmt == 'l') {
                fmt++;
                flags |= 0x20;
            } else {
                flags |= 0x10;
            }
            goto rflag;
        case 'q':
            flags |= 0x20;
            goto rflag;
        case 'c':
            cp = buf;
            *cp = NEXT(s32);
            size = 1;
            sign = '\0';
            break;
        case 'D':
            flags |= 0x10;
        case 'd':
        case 'i':
            if (flags & 0x10) {
                uquad = NEXT(s64);
            } else if (flags & 0x40) {
                uquad = (short)NEXT(s32);
            } else {
                uquad = NEXT(s32);
            }
            if ((s64)uquad < 0) {
                uquad = -uquad;
                sign = '-';
            }
            base = DEC;
            goto number;
        case 'e':
        case 'E':
        case 'f':
        case 'g':
        case 'G':
            if (prec == -1) {
                prec = 6;
            } else if ((ch == 'g' || ch == 'G') && prec == 0) {
                prec = 1;
            }
            _double = NEXT(double); /* a long double ('L') is one too */
            if (func_0011B018(_double)) {
                if (_double < 0) {
                    sign = '-';
                }
                cp = D_001505A0;
                size = 3;
                break;
            }
            if (func_0011B060(_double)) {
                cp = D_001505A8;
                size = 3;
                break;
            }
            flags |= 0x100;
            cp = func_0011E560(data, _double, prec, flags, &softsign, &expt, ch, &ndig);
            if (ch == 'g' || ch == 'G') {
                if (expt <= -4 || expt > prec) {
                    ch = (ch == 'g') ? 'e' : 'E';
                } else {
                    ch = 'g';
                }
            }
            if (ch <= 'e') {
                --expt;
                expsize = func_0011E720(expstr, expt, ch);
                size = expsize + ndig;
                if (ndig > 1 || flags & 1) {
                    ++size;
                }
            } else if (ch == 'f') {
                if (expt > 0) {
                    size = expt;
                    if (prec || flags & 1) {
                        size += prec + 1;
                    }
                } else {
                    size = prec + 2;
                }
            } else if (expt >= ndig) {
                size = expt;
                if (flags & 1) {
                    ++size;
                }
            } else {
                size = ndig + (expt > 0 ? 1 : 2 - expt);
            }
            if (softsign) {
                sign = '-';
            }
            break;
        case 'n':
            if (flags & 0x10) {
                *NEXT(s64 *) = ret;
            } else if (flags & 0x40) {
                *NEXT(short *) = ret;
            } else {
                *NEXT(s32 *) = ret;
            }
            continue;
        case 'O':
            flags |= 0x10;
        case 'o':
            if (flags & 0x10) {
                uquad = NEXT(u64);
            } else if (flags & 0x40) {
                uquad = (u16)NEXT(s32);
            } else {
                uquad = NEXT(u32);
            }
            base = OCT;
            goto nosign;
        case 'p':
            uquad = (u64)(s64)NEXT(void *);
            base = HEX;
            xdigs = D_001505B0;
            flags |= 2;
            ch = 'x';
            goto nosign;
        case 's':
            if ((cp = NEXT(char *)) == 0) {
                cp = D_001505C8;
            }
            if (prec >= 0) {
                char *p = (char *)func_00119F3C((u8 *)cp, 0, prec);
                if (p != 0) {
                    size = p - cp;
                    if (size > prec) {
                        size = prec;
                    }
                } else {
                    size = prec;
                }
            } else {
                size = func_0011B868(cp);
            }
            sign = '\0';
            break;
        case 'U':
            flags |= 0x10;
        case 'u':
            if (flags & 0x10) {
                uquad = NEXT(u64);
            } else if (flags & 0x40) {
                uquad = (u16)NEXT(s32);
            } else {
                uquad = NEXT(u32);
            }
            base = DEC;
            goto nosign;
        case 'X':
            xdigs = D_001505D0;
            goto hex;
        case 'x':
            xdigs = D_001505B0;
hex:
            if (flags & 0x10) {
                uquad = NEXT(u64);
            } else if (flags & 0x40) {
                uquad = (u16)NEXT(s32);
            } else {
                uquad = NEXT(u32);
            }
            base = HEX;
            if (flags & 1 && uquad != 0) {
                flags |= 2;
            }
nosign:
            sign = '\0';
number:
            if ((dprec = prec) >= 0) {
                flags &= ~0x80;
            }
            cp = buf + 348;
            if (uquad != 0 || prec != 0) {
                switch (base) {
                case OCT:
                    do {
                        *--cp = (uquad & 7) + '0';
                        uquad >>= 3;
                    } while (uquad);
                    if (flags & 1 && *cp != '0') {
                        *--cp = '0';
                    }
                    break;
                case DEC:
                    while (uquad >= 10) {
                        *--cp = func_00128580(uquad, 10) + '0';
                        uquad = func_00127FB0(uquad, 10);
                    }
                    *--cp = uquad + '0';
                    break;
                case HEX:
                    do {
                        *--cp = xdigs[uquad & 15];
                        uquad >>= 4;
                    } while (uquad);
                    break;
                default:
                    cp = D_001505E8;
                    size = func_0011B868(cp);
                    goto skipsize;
                }
            }
            size = buf + 348 - cp;
skipsize:
            break;
        default:
            if (ch == '\0') {
                goto done;
            }
            cp = buf;
            *cp = ch;
            size = 1;
            sign = '\0';
            break;
        }
        realsz = dprec > size ? dprec : size;
        if (sign) {
            realsz++;
        } else if (flags & 2) {
            realsz += 2;
        }
        if ((flags & 0x84) == 0) {
            PAD(width - realsz, D_00150580)
        }
        if (sign) {
            PUT(&sign, 1)
        } else if (flags & 2) {
            ox[0] = '0';
            ox[1] = ch;
            PUT(ox, 2)
        }
        if ((flags & 0x84) == 0x80) {
            PAD(width - realsz, D_00150590)
        }
        PAD(dprec - size, D_00150590)
        if ((flags & 0x100) == 0) {
            PUT(cp, size)
        } else {
            if (ch >= 'f') {
                if (_double == 0) {
                    PUT(D_00150608, 1)
                    if (expt < ndig || (flags & 1) != 0) {
                        PUT(decimal_point, 1)
                        PAD(ndig - 1, D_00150590)
                    }
                } else if (expt <= 0) {
                    PUT(D_00150608, 1)
                    if (expt || ndig) {
                        PUT(decimal_point, 1)
                        PAD(-expt, D_00150590)
                        PUT(cp, ndig)
                    }
                } else if (expt >= ndig) {
                    PUT(cp, ndig)
                    PAD(expt - ndig, D_00150590)
                    if (flags & 1) {
                        PUT(D_00150610, 1)
                    }
                } else {
                    PUT(cp, expt)
                    cp += expt;
                    PUT(D_00150610, 1)
                    PUT(cp, ndig - expt)
                }
            } else {
                if (ndig > 1 || flags & 1) {
                    ox[0] = *cp++;
                    ox[1] = '.';
                    PUT(ox, 2)
                    if (_double != 0) {
                        PUT(cp, ndig - 1)
                    } else {
                        PAD(ndig - 1, D_00150590)
                    }
                } else {
                    PUT(cp, 1)
                }
                PUT(expstr, expsize)
            }
        }
        if (flags & 4) {
            PAD(width - realsz, D_00150580)
        }
        ret += width > realsz ? width : realsz;
        if (uio.resid && func_0011CD78(fp, &uio)) {
            goto error;
        }
        uio.iovcnt = 0;
        iovp = iov;
    }
done:
    if (uio.resid && func_0011CD78(fp, &uio)) {
        goto error;
    }
    uio.iovcnt = 0;
    iovp = iov;
error:
    return (fp->flags & 0x40) ? -1 : ret;
}
