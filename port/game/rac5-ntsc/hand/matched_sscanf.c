/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * sscanf (0x01EC7458). The matching C finds its arguments at a fixed distance from a local, which only
 * the console's compiler gives; here they start where the compiler says the arguments after `fmt` are,
 * less the six registers they came in. The declarations above it are the matching C's. */
int sscanf(const char* str, const char* fmt, ...) {
    struct _FILE f;
    char* arguments = (char*)__builtin_next_arg(fmt) - 0x30;

    f._flags = 4;
    f._bf._base = f._p = (unsigned char*)str;
    f._bf._size = f._r = strlen(str);
    f._read = func_01EC7450;
    f._ub._base = 0;
    f._lb._base = 0;
    f._data = _impure_ptr;

    return __svfscanf(&f, fmt, arguments);
}
