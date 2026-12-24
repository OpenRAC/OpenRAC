/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's check of a certificate chain (OpenSSL's X509_verify_cert and internal_verify), whose
 * matching C names the callback that does nothing as data (D_L39_004F2398): hostgen knows no address of such
 * a name. It is the function func_L39_004F2398. */
#include "common.h"

typedef struct { s32 n; u8 **items; } Certificates;
typedef struct { s32 pad[3]; s32 (*verify)(void *); s32 (*callback)(s32, void *); } Store;
typedef struct {
    Store *vt;
    void *f4;
    u8 *f8;    /* the certificate */
    s32 fC;    /* those that came with it, not trusted */
    s32 f10;   /* how long the chain may be */
    s32 pad14;
    s32 f18;   /* how many of the chain are not trusted */
    Certificates *list; /* the chain */
    s32 f20;   /* where the error is */
    s32 f24;   /* the error */
    void *f28; /* the certificate it is about */
} Verify;
typedef struct { s32 type; u8 *item; s32 pad[2]; } Found;

extern u8 D_L39_00478D08[];
extern s32 func_L39_004BC6C8(s32, s32, s32, s32, s32);
extern s32 func_L39_004BECF0(void *, s32, s32, void *, s32);
extern void *func_L39_004CC190(s32);
extern Certificates *func_L39_004CC228(s32);
extern s32 func_L39_004CC3E0(Certificates *, void *);
extern void *func_L39_004CC408(Certificates *);
extern void func_L39_004CC538(void *);
extern void *func_L39_004CC800(void *);
extern u8 *func_L39_004F16A0(void *);
extern s32 func_L39_004F16C0(void *, void *);
extern void *func_L39_004F18C0(void *);
extern void *func_L39_004F1918(void *);
extern void *func_L39_004F1928(void *);
extern s32 func_L39_004F1BB8(void *, s32, void *, void *);
extern s32 func_L39_004F20E0(void *, void *);
extern s32 func_L39_004F2398(s32, void *);
extern void func_L39_004F4818(void *);
extern void *func_L39_00505C60(void *, u8 *);
extern u8 *func_L39_00505CC0(void *, u8 *);
extern void func_L39_00505FA8(void *);
extern s32 func_L39_005060F8(void *);
extern s32 func_L39_005061D8(s32, Certificates *);

s32 func_L39_004F2868(void *);

/* Builds the chain and checks it: 1 when it is good, 0 when not, -1 without a certificate. */
s32 func_L39_004F23A0(Verify *vctx) {
    u8 *x;
    u8 *xtmp;
    void *sktmp;
    void *chain_ss;
    u8 *xn;
    Found obj;
    s32 depth;
    s32 i;
    s32 ok;
    s32 num;
    s32 (*cb)(s32, void *);

    chain_ss = 0;
    ok = 0;
    sktmp = 0;
    if (vctx->f8 == 0) {
        func_L39_004BC6C8(0xB, 0xEC, 0x9F, 0, 0);
        return -1;
    }
    cb = vctx->vt->callback;
    if (cb == 0) {
        cb = func_L39_004F2398;
    }
    if (vctx->list == 0) {
        vctx->list = func_L39_004CC228(0);
        if (vctx->list == 0 || func_L39_004CC3E0(vctx->list, vctx->f8) == 0) {
            func_L39_004BC6C8(0xB, 0xEC, 0x21, 0, 0);
            goto end;
        }
        func_L39_004BECF0(vctx->f8 + 0x14, 1, 3, D_L39_00478D08, 0x5C);
        vctx->f18 = 1;
    }
    if (vctx->fC != 0 && (sktmp = func_L39_004CC190(vctx->fC)) == 0) {
        func_L39_004BC6C8(0xB, 0xEC, 0x21, 0, 0);
        goto end;
    }
    depth = vctx->f10;
    num = vctx->list->n;
    x = vctx->list->items[num - 1];
    for (;;) {
        if (depth <= num) {
            break;
        }
        xn = func_L39_004F16A0(x);
        if (func_L39_004F16C0(func_L39_004CC800(x), xn) == 0) {
            break;
        }
        if (vctx->fC != 0) {
            xtmp = func_L39_00505CC0(sktmp, xn);
            if (xtmp != 0) {
                if (func_L39_004CC3E0(vctx->list, xtmp) == 0) {
                    func_L39_004BC6C8(0xB, 0xEC, 0x21, 0, 0);
                    goto end;
                }
                func_L39_004BECF0(xtmp + 0x14, 1, 3, D_L39_00478D08, 0x81);
                func_L39_00505C60(sktmp, xtmp);
                x = xtmp;
                num++;
                vctx->f18++;
                continue;
            }
        }
        break;
    }
    i = vctx->list->n;
    x = vctx->list->items[i - 1];
    if (func_L39_004F16C0(func_L39_004CC800(x), func_L39_004F16A0(x)) == 0) {
        if (vctx->list->n == 1) {
            vctx->f28 = x;
            vctx->f24 = 0x12;
            vctx->f20 = i - 1;
            ok = cb(0, vctx);
            if (ok == 0) {
                goto end;
            }
        } else {
            chain_ss = func_L39_004CC408(vctx->list);
            num--;
            vctx->f18--;
            x = vctx->list->items[num - 1];
        }
    }
    for (;;) {
        if (depth <= num) {
            break;
        }
        xn = func_L39_004F16A0(x);
        if (func_L39_004F16C0(func_L39_004CC800(x), xn) == 0) {
            break;
        }
        ok = func_L39_004F1BB8(vctx, 1, xn, &obj);
        if (ok != 1) {
            if (ok == -1) {
                func_L39_00505FA8(&obj);
                func_L39_004BC6C8(0xB, 0xEC, 0xA0, 0, 0);
                return ok;
            } else if (ok != 0) {
                func_L39_00505FA8(&obj);
                return ok;
            }
            break;
        }
        x = obj.item;
        if (func_L39_004CC3E0(vctx->list, obj.item) == 0) {
            func_L39_00505FA8(&obj);
            func_L39_004BC6C8(0xB, 0xEC, 0x21, 0, 0);
            return 0;
        }
        num++;
    }
    xn = func_L39_004F16A0(x);
    if (func_L39_004F16C0(func_L39_004CC800(x), xn) != 0) {
        if (chain_ss == 0 || func_L39_004F16C0(func_L39_004CC800(chain_ss), xn) != 0) {
            if (vctx->f18 < num) {
                vctx->f24 = 2;
            } else {
                vctx->f24 = 0x14;
            }
            vctx->f28 = x;
        } else {
            func_L39_004CC3E0(vctx->list, chain_ss);
            num++;
            vctx->f18 = num;
            vctx->f28 = chain_ss;
            vctx->f24 = 0x13;
            chain_ss = 0;
        }
        vctx->f20 = num - 1;
        ok = cb(0, vctx);
        if (ok == 0) {
            goto end;
        }
    }
    func_L39_005061D8(0, vctx->list);
    if (vctx->vt->verify != 0) {
        ok = vctx->vt->verify(vctx);
    } else {
        ok = func_L39_004F2868(vctx);
    }
    goto cleanup;
end:
    func_L39_005061D8(0, vctx->list);
cleanup:
    if (sktmp != 0) {
        func_L39_004CC538(sktmp);
    }
    if (chain_ss != 0) {
        func_L39_004F4818(chain_ss);
    }
    return ok;
}

/* Checks each certificate of the chain with its issuer's key, and its dates. */
s32 func_L39_004F2868(void *vctx) {
    Verify *ctx = vctx;
    s32 i, ok, n;
    u8 *xs, *xi;
    void *pkey;
    s32 (*cb)(s32, void *);

    cb = ctx->vt->callback;
    if (cb == 0) cb = func_L39_004F2398;

    n = ctx->list->n;
    ctx->f20 = n - 1;
    n--;
    xi = ctx->list->items[n];
    if (func_L39_004F16C0(func_L39_004CC800(xi), func_L39_004F16A0(xi)) == 0) {
        xs = xi;
    } else {
        if (n <= 0) {
            ctx->f24 = 0x15;
            ctx->f28 = xi;
            ok = cb(0, ctx);
            goto end;
        } else {
            n--;
            ctx->f20 = n;
            xs = ctx->list->items[n];
        }
    }

    while (n >= 0) {
        ctx->f20 = n;
        if (*(s32 *)(xs + 0x10) == 0) {
            if ((pkey = func_L39_004F18C0(xi)) == 0) {
                ctx->f24 = 6;
                ctx->f28 = xi;
                ok = cb(0, ctx);
                if (!ok) goto end;
            }
            if (func_L39_004F20E0(xs, pkey) <= 0) {
                ctx->f24 = 7;
                ctx->f28 = xs;
                ok = cb(0, ctx);
                if (!ok) goto end;
            }

            i = func_L39_005060F8(func_L39_004F1918(xs));
            if (i == 0) {
                ctx->f24 = 0xD;
                ctx->f28 = xs;
                ok = cb(0, ctx);
                if (!ok) goto end;
            }
            if (i > 0) {
                ctx->f24 = 9;
                ctx->f28 = xs;
                ok = cb(0, ctx);
                if (!ok) goto end;
            }
            *(s32 *)(xs + 0x10) = 1;
        }

        i = func_L39_005060F8(func_L39_004F1928(xs));
        if (i == 0) {
            ctx->f24 = 0xE;
            ctx->f28 = xs;
            ok = cb(0, ctx);
            if (!ok) goto end;
        }
        if (i < 0) {
            ctx->f24 = 0xA;
            ctx->f28 = xs;
            ok = cb(0, ctx);
            if (!ok) goto end;
        }

        ctx->f28 = xs;
        ok = cb(1, ctx);
        if (!ok) goto end;

        n--;
        if (n >= 0) {
            xi = xs;
            xs = ctx->list->items[n];
        }
    }
    ok = 1;
end:
    return ok;
}
