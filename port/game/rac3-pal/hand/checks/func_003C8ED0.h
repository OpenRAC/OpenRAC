// SPDX-License-Identifier: GPL-3.0-or-later
// a moby with a model, two animation frames with overrides and both lists of joint modifiers
static void pose_frame(uint32_t at, uint32_t n) {
    uint32_t data = at + 16, ns = rnd(4), nt = rnd(4);
    W16(at + 6, (n * 8 + (ns + nt) * 8 + 15) / 16 + 1);
    W16(at + 10, ns);
    W16(at + 14, nt);
    for (uint32_t i = 0; i < 4 * n + 16; i++) {
        W16(data + 2 * i, rnd(65536));
    }
    for (uint32_t i = 0; i < ns + nt; i++) {
        uint32_t e = data + n * 8 + 8 * i;
        for (int k = 0; k < 3; k++) {
            W16(e + 2 * k, rnd(3) ? rnd(65536) : 0x1000);
        }
        W8(e + 6, rnd(n));
        W8(e + 7, rnd(256));
    }
    if (nt != 0 && rnd(4) == 0) {
        uint32_t e = data + n * 8 + 8 * ns;
        W32(e, 0);
        W32(e + 4, 0);
    }
}

static void pose_quad(uint32_t at, float range) {
    for (int k = 0; k < 4; k++) {
        WF(at + 4 * k, rndf(-range, range));
    }
}

static void pose_seed(uint32_t* a) {
    uint32_t obj = 0x500000, model = 0x501000, bind = 0x502000, fa = 0x504000, fb = 0x506000;
    uint32_t n = 1 + rnd(20);
    W32(obj + 0x24, model);
    W8(model + 8, n);
    W32(model + 0x18, bind);
    for (uint32_t i = 0; i < n + 4; i++) {
        pose_quad(bind + 16 * i, 300);
    }
    pose_frame(fa, n);
    pose_frame(fb, n);
    W32(obj + 0x58, fa);
    W32(obj + 0x5C, fb);
    WF(obj + 0x44, rnd(3) ? rndf(0, 1) : 0.0f);
    W8(obj + 0x40, rnd(2));
    W8(obj + 0x41, 1 + rnd(2));
    W8(obj + 0x42, rnd(2));
    W8(obj + 0x43, rnd(2));
    uint32_t first = 0, second = 0;
    for (uint32_t k = rnd(3); k > 0; k--) {
        uint32_t node = 0x510000 + 0x100 * k, src = 0x520000 + 0x1000 * k, c = 1 + rnd(4);
        W16(node + 2, c);
        WF(node + 8, rndf(0, 1));
        W32(node + 16, src);
        W32(node + 28, first);
        first = node;
        for (uint32_t i = 0; i < c; i++) {
            pose_quad(src + 0x30 * i, 1);
            pose_quad(src + 0x30 * i + 16, 2);
            pose_quad(src + 0x30 * i + 32, 300);
            W32(src + 0x30 * i + 0x1C, rnd(2) ? 0 : rnd(256));
            W32(src + 0x30 * i + 0x2C, 0x70000000 + 0x40 * rnd(n));
        }
    }
    for (uint32_t k = rnd(3); k > 0; k--) {
        uint32_t node = 0x530000 + 0x100 * k;
        W8(node + 3, rnd(2));
        W32(node + 4, 0x70000000 + 0x40 * rnd(n));
        W32(node + 8, second);
        WF(node + 12, rndf(0, 1));
        pose_quad(node + 16, 1);
        pose_quad(node + 32, 2);
        pose_quad(node + 48, 300);
        second = node;
    }
    W32(obj + 0x50, first);
    W32(obj + 0x54, second);
    a[0] = obj;
    a[1] = rnd(4) << 8 | rnd(4);
}

#define SEED(a) pose_seed(a)
