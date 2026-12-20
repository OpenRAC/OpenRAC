/* Generated from sdk/bindings/rac2.json by sdk/tools/gen_binding.py. Do not edit. */

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The script mods' side of the game's hook points, their names and its fields (docs/port/MODS.md,
 * sections 4 and 11; openrac/script_binding.h). */
#include <stddef.h>
#include <stdint.h>

#include "openrac/script_binding.h"

static const openrac_script_point k_points[67];

/* Shape S0: void(i32) (amount). */
typedef void (*S0_fn)(int32_t);
static const uint8_t k_S0_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S0_names[] = {"amount"};
static void S0_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S0_fn)original)((int32_t)v[0].i);
}
#define S0_THUNK(N, I, K) static void N##_##K(int32_t amount) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)amount; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S0_fn)k_##N##_links[K].original)(amount); \
        return; \
    } \
}
#define S0_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S0_THUNK(N, I, 0) S0_THUNK(N, I, 1) S0_THUNK(N, I, 2) S0_THUNK(N, I, 3) S0_THUNK(N, I, 4) S0_THUNK(N, I, 5) S0_THUNK(N, I, 6) S0_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S1: u32(u32,u32,i32) (moby, mask, keep). */
typedef uint32_t (*S1_fn)(uint32_t, uint32_t, int32_t);
static const uint8_t k_S1_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_U32, OPENRAC_SV_I32};
static const char* const k_S1_names[] = {"moby", "mask", "keep"};
static void S1_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S1_fn)original)((uint32_t)v[0].i, (uint32_t)v[1].i, (int32_t)v[2].i);
}
#define S1_THUNK(N, I, K) static uint32_t N##_##K(uint32_t moby, uint32_t mask, int32_t keep) { \
    openrac_script_value v[3] = {{0, 0.0}}; \
    v[0].i = (int64_t)moby; \
    v[1].i = (int64_t)mask; \
    v[2].i = (int64_t)keep; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S1_fn)k_##N##_links[K].original)(moby, mask, keep); \
    } \
    return (uint32_t)r.i; \
}
#define S1_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S1_THUNK(N, I, 0) S1_THUNK(N, I, 1) S1_THUNK(N, I, 2) S1_THUNK(N, I, 3) S1_THUNK(N, I, 4) S1_THUNK(N, I, 5) S1_THUNK(N, I, 6) S1_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S2: void(u32,u32) (victim, request). */
typedef void (*S2_fn)(uint32_t, uint32_t);
static const uint8_t k_S2_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_U32};
static const char* const k_S2_names[] = {"victim", "request"};
static void S2_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S2_fn)original)((uint32_t)v[0].i, (uint32_t)v[1].i);
}
#define S2_THUNK(N, I, K) static void N##_##K(uint32_t victim, uint32_t request) { \
    openrac_script_value v[2] = {{0, 0.0}}; \
    v[0].i = (int64_t)victim; \
    v[1].i = (int64_t)request; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S2_fn)k_##N##_links[K].original)(victim, request); \
        return; \
    } \
}
#define S2_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S2_THUNK(N, I, 0) S2_THUNK(N, I, 1) S2_THUNK(N, I, 2) S2_THUNK(N, I, 3) S2_THUNK(N, I, 4) S2_THUNK(N, I, 5) S2_THUNK(N, I, 6) S2_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S3: i32(i32,i32) (item, amount). */
typedef int32_t (*S3_fn)(int32_t, int32_t);
static const uint8_t k_S3_kinds[] = {OPENRAC_SV_I32, OPENRAC_SV_I32};
static const char* const k_S3_names[] = {"item", "amount"};
static void S3_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S3_fn)original)((int32_t)v[0].i, (int32_t)v[1].i);
}
#define S3_THUNK(N, I, K) static int32_t N##_##K(int32_t item, int32_t amount) { \
    openrac_script_value v[2] = {{0, 0.0}}; \
    v[0].i = (int64_t)item; \
    v[1].i = (int64_t)amount; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S3_fn)k_##N##_links[K].original)(item, amount); \
    } \
    return (int32_t)r.i; \
}
#define S3_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S3_THUNK(N, I, 0) S3_THUNK(N, I, 1) S3_THUNK(N, I, 2) S3_THUNK(N, I, 3) S3_THUNK(N, I, 4) S3_THUNK(N, I, 5) S3_THUNK(N, I, 6) S3_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S4: void(u32,i32,i32) (moby, flags, arg). */
typedef void (*S4_fn)(uint32_t, int32_t, int32_t);
static const uint8_t k_S4_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_I32, OPENRAC_SV_I32};
static const char* const k_S4_names[] = {"moby", "flags", "arg"};
static void S4_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S4_fn)original)((uint32_t)v[0].i, (int32_t)v[1].i, (int32_t)v[2].i);
}
#define S4_THUNK(N, I, K) static void N##_##K(uint32_t moby, int32_t flags, int32_t arg) { \
    openrac_script_value v[3] = {{0, 0.0}}; \
    v[0].i = (int64_t)moby; \
    v[1].i = (int64_t)flags; \
    v[2].i = (int64_t)arg; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S4_fn)k_##N##_links[K].original)(moby, flags, arg); \
        return; \
    } \
}
#define S4_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S4_THUNK(N, I, 0) S4_THUNK(N, I, 1) S4_THUNK(N, I, 2) S4_THUNK(N, I, 3) S4_THUNK(N, I, 4) S4_THUNK(N, I, 5) S4_THUNK(N, I, 6) S4_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S5: i32(i32,i32) (load, resume). */
typedef int32_t (*S5_fn)(int32_t, int32_t);
static const uint8_t k_S5_kinds[] = {OPENRAC_SV_I32, OPENRAC_SV_I32};
static const char* const k_S5_names[] = {"load", "resume"};
static void S5_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S5_fn)original)((int32_t)v[0].i, (int32_t)v[1].i);
}
#define S5_THUNK(N, I, K) static int32_t N##_##K(int32_t load, int32_t resume) { \
    openrac_script_value v[2] = {{0, 0.0}}; \
    v[0].i = (int64_t)load; \
    v[1].i = (int64_t)resume; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S5_fn)k_##N##_links[K].original)(load, resume); \
    } \
    return (int32_t)r.i; \
}
#define S5_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S5_THUNK(N, I, 0) S5_THUNK(N, I, 1) S5_THUNK(N, I, 2) S5_THUNK(N, I, 3) S5_THUNK(N, I, 4) S5_THUNK(N, I, 5) S5_THUNK(N, I, 6) S5_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S6: void(f32,f32) (up, down). */
typedef void (*S6_fn)(float, float);
static const uint8_t k_S6_kinds[] = {OPENRAC_SV_F32, OPENRAC_SV_F32};
static const char* const k_S6_names[] = {"up", "down"};
static void S6_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S6_fn)original)((float)v[0].f, (float)v[1].f);
}
#define S6_THUNK(N, I, K) static void N##_##K(float up, float down) { \
    openrac_script_value v[2] = {{0, 0.0}}; \
    v[0].f = (double)up; \
    v[1].f = (double)down; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S6_fn)k_##N##_links[K].original)(up, down); \
        return; \
    } \
}
#define S6_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S6_THUNK(N, I, 0) S6_THUNK(N, I, 1) S6_THUNK(N, I, 2) S6_THUNK(N, I, 3) S6_THUNK(N, I, 4) S6_THUNK(N, I, 5) S6_THUNK(N, I, 6) S6_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S7: i32(u32,u32,u32) (a0, a1, count). */
typedef int32_t (*S7_fn)(uint32_t, uint32_t, uint32_t);
static const uint8_t k_S7_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_U32, OPENRAC_SV_U32};
static const char* const k_S7_names[] = {"a0", "a1", "count"};
static void S7_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S7_fn)original)((uint32_t)v[0].i, (uint32_t)v[1].i, (uint32_t)v[2].i);
}
#define S7_THUNK(N, I, K) static int32_t N##_##K(uint32_t a0, uint32_t a1, uint32_t count) { \
    openrac_script_value v[3] = {{0, 0.0}}; \
    v[0].i = (int64_t)a0; \
    v[1].i = (int64_t)a1; \
    v[2].i = (int64_t)count; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S7_fn)k_##N##_links[K].original)(a0, a1, count); \
    } \
    return (int32_t)r.i; \
}
#define S7_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S7_THUNK(N, I, 0) S7_THUNK(N, I, 1) S7_THUNK(N, I, 2) S7_THUNK(N, I, 3) S7_THUNK(N, I, 4) S7_THUNK(N, I, 5) S7_THUNK(N, I, 6) S7_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S8: void(i32) (id). */
typedef void (*S8_fn)(int32_t);
static const uint8_t k_S8_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S8_names[] = {"id"};
static void S8_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S8_fn)original)((int32_t)v[0].i);
}
#define S8_THUNK(N, I, K) static void N##_##K(int32_t id) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)id; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S8_fn)k_##N##_links[K].original)(id); \
        return; \
    } \
}
#define S8_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S8_THUNK(N, I, 0) S8_THUNK(N, I, 1) S8_THUNK(N, I, 2) S8_THUNK(N, I, 3) S8_THUNK(N, I, 4) S8_THUNK(N, I, 5) S8_THUNK(N, I, 6) S8_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S9: i32(i32) (id). */
typedef int32_t (*S9_fn)(int32_t);
static const uint8_t k_S9_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S9_names[] = {"id"};
static void S9_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S9_fn)original)((int32_t)v[0].i);
}
#define S9_THUNK(N, I, K) static int32_t N##_##K(int32_t id) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)id; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S9_fn)k_##N##_links[K].original)(id); \
    } \
    return (int32_t)r.i; \
}
#define S9_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S9_THUNK(N, I, 0) S9_THUNK(N, I, 1) S9_THUNK(N, I, 2) S9_THUNK(N, I, 3) S9_THUNK(N, I, 4) S9_THUNK(N, I, 5) S9_THUNK(N, I, 6) S9_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S10: void(i32) (hide_unowned). */
typedef void (*S10_fn)(int32_t);
static const uint8_t k_S10_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S10_names[] = {"hide_unowned"};
static void S10_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S10_fn)original)((int32_t)v[0].i);
}
#define S10_THUNK(N, I, K) static void N##_##K(int32_t hide_unowned) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)hide_unowned; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S10_fn)k_##N##_links[K].original)(hide_unowned); \
        return; \
    } \
}
#define S10_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S10_THUNK(N, I, 0) S10_THUNK(N, I, 1) S10_THUNK(N, I, 2) S10_THUNK(N, I, 3) S10_THUNK(N, I, 4) S10_THUNK(N, I, 5) S10_THUNK(N, I, 6) S10_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S11: i32() (no parameters). */
typedef int32_t (*S11_fn)(void);
static const uint8_t k_S11_kinds[] = {OPENRAC_SV_VOID};
static const char* const k_S11_names[] = {NULL};
static void S11_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)v;
    r->i = ((S11_fn)original)();
}
#define S11_THUNK(N, I, K) static int32_t N##_##K(void) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S11_fn)k_##N##_links[K].original)(); \
    } \
    return (int32_t)r.i; \
}
#define S11_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S11_THUNK(N, I, 0) S11_THUNK(N, I, 1) S11_THUNK(N, I, 2) S11_THUNK(N, I, 3) S11_THUNK(N, I, 4) S11_THUNK(N, I, 5) S11_THUNK(N, I, 6) S11_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S12: void(i32,u32,u32,u32) (id, first, second, tint). */
typedef void (*S12_fn)(int32_t, uint32_t, uint32_t, uint32_t);
static const uint8_t k_S12_kinds[] = {OPENRAC_SV_I32, OPENRAC_SV_U32, OPENRAC_SV_U32, OPENRAC_SV_U32};
static const char* const k_S12_names[] = {"id", "first", "second", "tint"};
static void S12_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S12_fn)original)((int32_t)v[0].i, (uint32_t)v[1].i, (uint32_t)v[2].i, (uint32_t)v[3].i);
}
#define S12_THUNK(N, I, K) static void N##_##K(int32_t id, uint32_t first, uint32_t second, uint32_t tint) { \
    openrac_script_value v[4] = {{0, 0.0}}; \
    v[0].i = (int64_t)id; \
    v[1].i = (int64_t)first; \
    v[2].i = (int64_t)second; \
    v[3].i = (int64_t)tint; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S12_fn)k_##N##_links[K].original)(id, first, second, tint); \
        return; \
    } \
}
#define S12_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S12_THUNK(N, I, 0) S12_THUNK(N, I, 1) S12_THUNK(N, I, 2) S12_THUNK(N, I, 3) S12_THUNK(N, I, 4) S12_THUNK(N, I, 5) S12_THUNK(N, I, 6) S12_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S13: void() (no parameters). */
typedef void (*S13_fn)(void);
static const uint8_t k_S13_kinds[] = {OPENRAC_SV_VOID};
static const char* const k_S13_names[] = {NULL};
static void S13_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)v;
    (void)r;
    ((S13_fn)original)();
}
#define S13_THUNK(N, I, K) static void N##_##K(void) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S13_fn)k_##N##_links[K].original)(); \
        return; \
    } \
}
#define S13_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S13_THUNK(N, I, 0) S13_THUNK(N, I, 1) S13_THUNK(N, I, 2) S13_THUNK(N, I, 3) S13_THUNK(N, I, 4) S13_THUNK(N, I, 5) S13_THUNK(N, I, 6) S13_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S14: u32(i32) (kind). */
typedef uint32_t (*S14_fn)(int32_t);
static const uint8_t k_S14_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S14_names[] = {"kind"};
static void S14_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S14_fn)original)((int32_t)v[0].i);
}
#define S14_THUNK(N, I, K) static uint32_t N##_##K(int32_t kind) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)kind; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S14_fn)k_##N##_links[K].original)(kind); \
    } \
    return (uint32_t)r.i; \
}
#define S14_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S14_THUNK(N, I, 0) S14_THUNK(N, I, 1) S14_THUNK(N, I, 2) S14_THUNK(N, I, 3) S14_THUNK(N, I, 4) S14_THUNK(N, I, 5) S14_THUNK(N, I, 6) S14_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S15: void(i32) (level). */
typedef void (*S15_fn)(int32_t);
static const uint8_t k_S15_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S15_names[] = {"level"};
static void S15_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S15_fn)original)((int32_t)v[0].i);
}
#define S15_THUNK(N, I, K) static void N##_##K(int32_t level) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)level; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S15_fn)k_##N##_links[K].original)(level); \
        return; \
    } \
}
#define S15_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S15_THUNK(N, I, 0) S15_THUNK(N, I, 1) S15_THUNK(N, I, 2) S15_THUNK(N, I, 3) S15_THUNK(N, I, 4) S15_THUNK(N, I, 5) S15_THUNK(N, I, 6) S15_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S16: void(u32) (moby). */
typedef void (*S16_fn)(uint32_t);
static const uint8_t k_S16_kinds[] = {OPENRAC_SV_U32};
static const char* const k_S16_names[] = {"moby"};
static void S16_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S16_fn)original)((uint32_t)v[0].i);
}
#define S16_THUNK(N, I, K) static void N##_##K(uint32_t moby) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)moby; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S16_fn)k_##N##_links[K].original)(moby); \
        return; \
    } \
}
#define S16_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S16_THUNK(N, I, 0) S16_THUNK(N, I, 1) S16_THUNK(N, I, 2) S16_THUNK(N, I, 3) S16_THUNK(N, I, 4) S16_THUNK(N, I, 5) S16_THUNK(N, I, 6) S16_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S17: void(u32,i32,i32,i32,i32,i32,f32) (moby, low, high, flags, surface, maximum, height). */
typedef void (*S17_fn)(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, float);
static const uint8_t k_S17_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_I32, OPENRAC_SV_I32, OPENRAC_SV_I32, OPENRAC_SV_I32, OPENRAC_SV_I32, OPENRAC_SV_F32};
static const char* const k_S17_names[] = {"moby", "low", "high", "flags", "surface", "maximum", "height"};
static void S17_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S17_fn)original)((uint32_t)v[0].i, (int32_t)v[1].i, (int32_t)v[2].i, (int32_t)v[3].i, (int32_t)v[4].i, (int32_t)v[5].i, (float)v[6].f);
}
#define S17_THUNK(N, I, K) static void N##_##K(uint32_t moby, int32_t low, int32_t high, int32_t flags, int32_t surface, int32_t maximum, float height) { \
    openrac_script_value v[7] = {{0, 0.0}}; \
    v[0].i = (int64_t)moby; \
    v[1].i = (int64_t)low; \
    v[2].i = (int64_t)high; \
    v[3].i = (int64_t)flags; \
    v[4].i = (int64_t)surface; \
    v[5].i = (int64_t)maximum; \
    v[6].f = (double)height; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S17_fn)k_##N##_links[K].original)(moby, low, high, flags, surface, maximum, height); \
        return; \
    } \
}
#define S17_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S17_THUNK(N, I, 0) S17_THUNK(N, I, 1) S17_THUNK(N, I, 2) S17_THUNK(N, I, 3) S17_THUNK(N, I, 4) S17_THUNK(N, I, 5) S17_THUNK(N, I, 6) S17_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S18: u32(u32,u32,u32,u32,i32,i32) (source, position, velocity, flags, value, counted). */
typedef uint32_t (*S18_fn)(uint32_t, uint32_t, uint32_t, uint32_t, int32_t, int32_t);
static const uint8_t k_S18_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_U32, OPENRAC_SV_U32, OPENRAC_SV_U32, OPENRAC_SV_I32, OPENRAC_SV_I32};
static const char* const k_S18_names[] = {"source", "position", "velocity", "flags", "value", "counted"};
static void S18_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S18_fn)original)((uint32_t)v[0].i, (uint32_t)v[1].i, (uint32_t)v[2].i, (uint32_t)v[3].i, (int32_t)v[4].i, (int32_t)v[5].i);
}
#define S18_THUNK(N, I, K) static uint32_t N##_##K(uint32_t source, uint32_t position, uint32_t velocity, uint32_t flags, int32_t value, int32_t counted) { \
    openrac_script_value v[6] = {{0, 0.0}}; \
    v[0].i = (int64_t)source; \
    v[1].i = (int64_t)position; \
    v[2].i = (int64_t)velocity; \
    v[3].i = (int64_t)flags; \
    v[4].i = (int64_t)value; \
    v[5].i = (int64_t)counted; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S18_fn)k_##N##_links[K].original)(source, position, velocity, flags, value, counted); \
    } \
    return (uint32_t)r.i; \
}
#define S18_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S18_THUNK(N, I, 0) S18_THUNK(N, I, 1) S18_THUNK(N, I, 2) S18_THUNK(N, I, 3) S18_THUNK(N, I, 4) S18_THUNK(N, I, 5) S18_THUNK(N, I, 6) S18_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S19: i32(i32) (challenge). */
typedef int32_t (*S19_fn)(int32_t);
static const uint8_t k_S19_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S19_names[] = {"challenge"};
static void S19_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S19_fn)original)((int32_t)v[0].i);
}
#define S19_THUNK(N, I, K) static int32_t N##_##K(int32_t challenge) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)challenge; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S19_fn)k_##N##_links[K].original)(challenge); \
    } \
    return (int32_t)r.i; \
}
#define S19_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S19_THUNK(N, I, 0) S19_THUNK(N, I, 1) S19_THUNK(N, I, 2) S19_THUNK(N, I, 3) S19_THUNK(N, I, 4) S19_THUNK(N, I, 5) S19_THUNK(N, I, 6) S19_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S20: void(u32,u32) (answer, unused). */
typedef void (*S20_fn)(uint32_t, uint32_t);
static const uint8_t k_S20_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_U32};
static const char* const k_S20_names[] = {"answer", "unused"};
static void S20_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S20_fn)original)((uint32_t)v[0].i, (uint32_t)v[1].i);
}
#define S20_THUNK(N, I, K) static void N##_##K(uint32_t answer, uint32_t unused) { \
    openrac_script_value v[2] = {{0, 0.0}}; \
    v[0].i = (int64_t)answer; \
    v[1].i = (int64_t)unused; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S20_fn)k_##N##_links[K].original)(answer, unused); \
        return; \
    } \
}
#define S20_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S20_THUNK(N, I, 0) S20_THUNK(N, I, 1) S20_THUNK(N, I, 2) S20_THUNK(N, I, 3) S20_THUNK(N, I, 4) S20_THUNK(N, I, 5) S20_THUNK(N, I, 6) S20_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S21: void(u32) (output). */
typedef void (*S21_fn)(uint32_t);
static const uint8_t k_S21_kinds[] = {OPENRAC_SV_U32};
static const char* const k_S21_names[] = {"output"};
static void S21_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S21_fn)original)((uint32_t)v[0].i);
}
#define S21_THUNK(N, I, K) static void N##_##K(uint32_t output) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)output; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S21_fn)k_##N##_links[K].original)(output); \
        return; \
    } \
}
#define S21_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S21_THUNK(N, I, 0) S21_THUNK(N, I, 1) S21_THUNK(N, I, 2) S21_THUNK(N, I, 3) S21_THUNK(N, I, 4) S21_THUNK(N, I, 5) S21_THUNK(N, I, 6) S21_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S22: void(i32) (moby). */
typedef void (*S22_fn)(int32_t);
static const uint8_t k_S22_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S22_names[] = {"moby"};
static void S22_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S22_fn)original)((int32_t)v[0].i);
}
#define S22_THUNK(N, I, K) static void N##_##K(int32_t moby) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)moby; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S22_fn)k_##N##_links[K].original)(moby); \
        return; \
    } \
}
#define S22_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S22_THUNK(N, I, 0) S22_THUNK(N, I, 1) S22_THUNK(N, I, 2) S22_THUNK(N, I, 3) S22_THUNK(N, I, 4) S22_THUNK(N, I, 5) S22_THUNK(N, I, 6) S22_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S23: void(u32,i32) (moby, type). */
typedef void (*S23_fn)(uint32_t, int32_t);
static const uint8_t k_S23_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_I32};
static const char* const k_S23_names[] = {"moby", "type"};
static void S23_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S23_fn)original)((uint32_t)v[0].i, (int32_t)v[1].i);
}
#define S23_THUNK(N, I, K) static void N##_##K(uint32_t moby, int32_t type) { \
    openrac_script_value v[2] = {{0, 0.0}}; \
    v[0].i = (int64_t)moby; \
    v[1].i = (int64_t)type; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S23_fn)k_##N##_links[K].original)(moby, type); \
        return; \
    } \
}
#define S23_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S23_THUNK(N, I, 0) S23_THUNK(N, I, 1) S23_THUNK(N, I, 2) S23_THUNK(N, I, 3) S23_THUNK(N, I, 4) S23_THUNK(N, I, 5) S23_THUNK(N, I, 6) S23_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S24: void(u32,u32,u32) (camera, turn, tilt). */
typedef void (*S24_fn)(uint32_t, uint32_t, uint32_t);
static const uint8_t k_S24_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_U32, OPENRAC_SV_U32};
static const char* const k_S24_names[] = {"camera", "turn", "tilt"};
static void S24_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S24_fn)original)((uint32_t)v[0].i, (uint32_t)v[1].i, (uint32_t)v[2].i);
}
#define S24_THUNK(N, I, K) static void N##_##K(uint32_t camera, uint32_t turn, uint32_t tilt) { \
    openrac_script_value v[3] = {{0, 0.0}}; \
    v[0].i = (int64_t)camera; \
    v[1].i = (int64_t)turn; \
    v[2].i = (int64_t)tilt; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S24_fn)k_##N##_links[K].original)(camera, turn, tilt); \
        return; \
    } \
}
#define S24_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S24_THUNK(N, I, 0) S24_THUNK(N, I, 1) S24_THUNK(N, I, 2) S24_THUNK(N, I, 3) S24_THUNK(N, I, 4) S24_THUNK(N, I, 5) S24_THUNK(N, I, 6) S24_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S25: void(u32) (panel). */
typedef void (*S25_fn)(uint32_t);
static const uint8_t k_S25_kinds[] = {OPENRAC_SV_U32};
static const char* const k_S25_names[] = {"panel"};
static void S25_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S25_fn)original)((uint32_t)v[0].i);
}
#define S25_THUNK(N, I, K) static void N##_##K(uint32_t panel) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)panel; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S25_fn)k_##N##_links[K].original)(panel); \
        return; \
    } \
}
#define S25_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S25_THUNK(N, I, 0) S25_THUNK(N, I, 1) S25_THUNK(N, I, 2) S25_THUNK(N, I, 3) S25_THUNK(N, I, 4) S25_THUNK(N, I, 5) S25_THUNK(N, I, 6) S25_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S26: void(u32) (selector). */
typedef void (*S26_fn)(uint32_t);
static const uint8_t k_S26_kinds[] = {OPENRAC_SV_U32};
static const char* const k_S26_names[] = {"selector"};
static void S26_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S26_fn)original)((uint32_t)v[0].i);
}
#define S26_THUNK(N, I, K) static void N##_##K(uint32_t selector) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)selector; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S26_fn)k_##N##_links[K].original)(selector); \
        return; \
    } \
}
#define S26_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S26_THUNK(N, I, 0) S26_THUNK(N, I, 1) S26_THUNK(N, I, 2) S26_THUNK(N, I, 3) S26_THUNK(N, I, 4) S26_THUNK(N, I, 5) S26_THUNK(N, I, 6) S26_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S27: i32(u32) (panel). */
typedef int32_t (*S27_fn)(uint32_t);
static const uint8_t k_S27_kinds[] = {OPENRAC_SV_U32};
static const char* const k_S27_names[] = {"panel"};
static void S27_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    r->i = ((S27_fn)original)((uint32_t)v[0].i);
}
#define S27_THUNK(N, I, K) static int32_t N##_##K(uint32_t panel) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)panel; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        return ((S27_fn)k_##N##_links[K].original)(panel); \
    } \
    return (int32_t)r.i; \
}
#define S27_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S27_THUNK(N, I, 0) S27_THUNK(N, I, 1) S27_THUNK(N, I, 2) S27_THUNK(N, I, 3) S27_THUNK(N, I, 4) S27_THUNK(N, I, 5) S27_THUNK(N, I, 6) S27_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S28: void(i32) (course). */
typedef void (*S28_fn)(int32_t);
static const uint8_t k_S28_kinds[] = {OPENRAC_SV_I32};
static const char* const k_S28_names[] = {"course"};
static void S28_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S28_fn)original)((int32_t)v[0].i);
}
#define S28_THUNK(N, I, K) static void N##_##K(int32_t course) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)course; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S28_fn)k_##N##_links[K].original)(course); \
        return; \
    } \
}
#define S28_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S28_THUNK(N, I, 0) S28_THUNK(N, I, 1) S28_THUNK(N, I, 2) S28_THUNK(N, I, 3) S28_THUNK(N, I, 4) S28_THUNK(N, I, 5) S28_THUNK(N, I, 6) S28_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S29: void(u32,i32) (moby, challenge). */
typedef void (*S29_fn)(uint32_t, int32_t);
static const uint8_t k_S29_kinds[] = {OPENRAC_SV_U32, OPENRAC_SV_I32};
static const char* const k_S29_names[] = {"moby", "challenge"};
static void S29_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S29_fn)original)((uint32_t)v[0].i, (int32_t)v[1].i);
}
#define S29_THUNK(N, I, K) static void N##_##K(uint32_t moby, int32_t challenge) { \
    openrac_script_value v[2] = {{0, 0.0}}; \
    v[0].i = (int64_t)moby; \
    v[1].i = (int64_t)challenge; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S29_fn)k_##N##_links[K].original)(moby, challenge); \
        return; \
    } \
}
#define S29_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S29_THUNK(N, I, 0) S29_THUNK(N, I, 1) S29_THUNK(N, I, 2) S29_THUNK(N, I, 3) S29_THUNK(N, I, 4) S29_THUNK(N, I, 5) S29_THUNK(N, I, 6) S29_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

/* Shape S30: void(u32) (answer). */
typedef void (*S30_fn)(uint32_t);
static const uint8_t k_S30_kinds[] = {OPENRAC_SV_U32};
static const char* const k_S30_names[] = {"answer"};
static void S30_call(void* original, const openrac_script_value* v, openrac_script_value* r) {
    (void)r;
    ((S30_fn)original)((uint32_t)v[0].i);
}
#define S30_THUNK(N, I, K) static void N##_##K(uint32_t answer) { \
    openrac_script_value v[1] = {{0, 0.0}}; \
    v[0].i = (int64_t)answer; \
    openrac_script_value r = {0, 0.0}; \
    if (!openrac_script_dispatch(&k_points[I], &k_##N##_links[K], v, &r)) { \
        ((S30_fn)k_##N##_links[K].original)(answer); \
        return; \
    } \
}
#define S30_POINT(N, I) static openrac_script_link k_##N##_links[OPENRAC_SCRIPT_LINKS]; S30_THUNK(N, I, 0) S30_THUNK(N, I, 1) S30_THUNK(N, I, 2) S30_THUNK(N, I, 3) S30_THUNK(N, I, 4) S30_THUNK(N, I, 5) S30_THUNK(N, I, 6) S30_THUNK(N, I, 7) static void* const k_##N##_thunks[OPENRAC_SCRIPT_LINKS] = {(void*)N##_0, (void*)N##_1, (void*)N##_2, (void*)N##_3, (void*)N##_4, (void*)N##_5, (void*)N##_6, (void*)N##_7};

S0_POINT(Hero_TakeDamage, 0) /* rac2.player.take_damage */
S1_POINT(Moby_GetHitMessage, 1) /* rac2.combat.get_hit */
S2_POINT(Moby_PostHit, 2) /* rac2.combat.post_hit */
S3_POINT(Weapon_TakeAmmo, 3) /* rac2.weapon.take_ammo */
S4_POINT(Moby_RecordDeath, 4) /* rac2.moby.record_death */
S5_POINT(Level_Load, 5) /* rac2.level.load */
S6_POINT(Hero_ApproachSpeed, 6) /* rac2.player.approach_speed */
S7_POINT(Hero_NanotechSteps, 7) /* rac2.player.nanotech_steps */
S8_POINT(Item_Give, 8) /* rac2.item.give */
S9_POINT(Item_Equip, 9) /* rac2.item.equip */
S8_POINT(Weapon_LevelUp, 10) /* rac2.weapon.level_up */
S9_POINT(Item_Upgrade, 11) /* rac2.item.upgrade */
S10_POINT(Vendor_BuildList, 12) /* rac2.vendor.build_list */
S11_POINT(Vendor_Price, 13) /* rac2.vendor.price */
S12_POINT(Item_Colors, 14) /* rac2.item.colors */
S13_POINT(Vendor_DrawList, 15) /* rac2.vendor.draw_list */
S14_POINT(Item_VersionColor, 16) /* rac2.item.version_color */
S9_POINT(Text_ById, 17) /* rac2.text.by_id */
S15_POINT(Planet_Unlock, 18) /* rac2.planet.unlock */
S16_POINT(Moby_DynamoPickup_Update, 19) /* rac2.moby.dynamo_pickup.update */
S16_POINT(Moby_TractorBeamSeller_Update, 20) /* rac2.moby.tractor_beam_seller.update */
S16_POINT(Moby_BoxBreakerPickup_Update, 21) /* rac2.moby.box_breaker_pickup.update */
S16_POINT(Moby_ThermanatorSeller_Update, 22) /* rac2.moby.thermanator_seller.update */
S16_POINT(Moby_ThermanatorArea_Update, 23) /* rac2.moby.thermanator_area.update */
S16_POINT(Moby_SwingshotArea_Update, 24) /* rac2.moby.swingshot_area.update */
S16_POINT(Moby_GliderPickup_Update, 25) /* rac2.moby.glider_pickup.update */
S16_POINT(Moby_LevitatorSeller_Update, 26) /* rac2.moby.levitator_seller.update */
S16_POINT(Moby_ChargeBootsRider_Update, 27) /* rac2.moby.charge_boots_rider.update */
S16_POINT(Moby_RaceController_Update, 28) /* rac2.moby.race_controller.update */
S16_POINT(Moby_MapperReturn_Update, 29) /* rac2.moby.mapper_return.update */
S16_POINT(Moby_HypnomaticMaker_Update, 30) /* rac2.moby.hypnomatic_maker.update */
S16_POINT(Moby_NanotechBall_Update, 31) /* rac2.moby.nanotech_ball.update */
S17_POINT(Bolt_SpawnPickups, 32) /* rac2.bolt.spawn_pickups */
S18_POINT(Bolt_SpawnPickup, 33) /* rac2.bolt.spawn_pickup */
S16_POINT(Bolt_Collect, 34) /* rac2.bolt.collect */
S19_POINT(Arena_Prize, 35) /* rac2.arena.prize */
S13_POINT(ArmorVendor_BuildList, 36) /* rac2.armor_vendor.build_list */
S20_POINT(ArmorVendor_Buy, 37) /* rac2.armor_vendor.buy */
S13_POINT(Vendor_Preview, 38) /* rac2.vendor.preview */
S13_POINT(Hero_Update, 39) /* rac2.player.update */
S11_POINT(PlatinumBolts_CountTotal, 40) /* rac2.collectibles.platinum_count */
S13_POINT(Hero_UpdateCollectionProgress, 41) /* rac2.hero.update_collection_progress */
S21_POINT(Save_Serialize, 42) /* rac2.save.serialize */
S13_POINT(Save_NewGame, 43) /* rac2.save.new_game */
S16_POINT(Moby_EndakoRescue_Update, 44) /* rac2.moby.endako_rescue.update */
S16_POINT(Moby_TaboraWrench_Update, 45) /* rac2.moby.tabora_wrench.update */
S16_POINT(Moby_PrisonWrench_Init, 46) /* rac2.moby.prison_wrench.init */
S16_POINT(Moby_TodanoTrader_Update, 47) /* rac2.moby.todano_trader.update */
S22_POINT(Moby_PrisonPlumber_Update, 48) /* rac2.moby.prison_plumber.update */
S16_POINT(Moby_PrisonController_Update, 49) /* rac2.moby.prison_controller.update */
S16_POINT(Moby_SiberiusThief_Update, 50) /* rac2.moby.siberius_thief.update */
S16_POINT(Moby_BoldanCutscene_Update, 51) /* rac2.moby.boldan_cutscene.update */
S16_POINT(Moby_HypnomaticPart_Update, 52) /* rac2.moby.hypnomatic_part.update */
S23_POINT(Moby_CountKill, 53) /* rac2.combat.count_kill */
S11_POINT(Menu_Extras, 54) /* rac2.menu.extras */
S24_POINT(FollowCamera_ReadStick, 55) /* rac2.camera.follow.read_stick */
S16_POINT(Moby_BoldanClock_Update, 56) /* rac2.moby.boldan_clock.update */
S16_POINT(Moby_ItemRewardTrigger_Update, 57) /* rac2.moby.item_reward_trigger.update */
S25_POINT(Hud_QuickSelect_Init, 58) /* rac2.hud.quick_select.init */
S26_POINT(Hud_QuickSelect_Update, 59) /* rac2.hud.quick_select.update */
S27_POINT(Hud_QuickSelect_Draw, 60) /* rac2.hud.quick_select.draw */
S28_POINT(Race_Win, 61) /* rac2.race.win */
S29_POINT(Arena_MaktarWin, 62) /* rac2.arena.maktar_win */
S29_POINT(Arena_JobaWin, 63) /* rac2.arena.joba_win */
S16_POINT(Moby_CrystalPickup_Update, 64) /* rac2.moby.crystal_pickup.update */
S30_POINT(ModVendor_Buy, 65) /* rac2.mod_vendor.buy */
S20_POINT(ShipVendor_Buy, 66) /* rac2.ship_vendor.buy */

static const openrac_script_point k_points[67] = {
    {"rac2.player.take_damage", "void(i32)", 1, k_S0_kinds, k_S0_names, OPENRAC_SV_VOID, k_Hero_TakeDamage_links, k_Hero_TakeDamage_thunks, S0_call},
    {"rac2.combat.get_hit", "u32(u32,u32,i32)", 3, k_S1_kinds, k_S1_names, OPENRAC_SV_U32, k_Moby_GetHitMessage_links, k_Moby_GetHitMessage_thunks, S1_call},
    {"rac2.combat.post_hit", "void(u32,u32)", 2, k_S2_kinds, k_S2_names, OPENRAC_SV_VOID, k_Moby_PostHit_links, k_Moby_PostHit_thunks, S2_call},
    {"rac2.weapon.take_ammo", "i32(i32,i32)", 2, k_S3_kinds, k_S3_names, OPENRAC_SV_I32, k_Weapon_TakeAmmo_links, k_Weapon_TakeAmmo_thunks, S3_call},
    {"rac2.moby.record_death", "void(u32,i32,i32)", 3, k_S4_kinds, k_S4_names, OPENRAC_SV_VOID, k_Moby_RecordDeath_links, k_Moby_RecordDeath_thunks, S4_call},
    {"rac2.level.load", "i32(i32,i32)", 2, k_S5_kinds, k_S5_names, OPENRAC_SV_I32, k_Level_Load_links, k_Level_Load_thunks, S5_call},
    {"rac2.player.approach_speed", "void(f32,f32)", 2, k_S6_kinds, k_S6_names, OPENRAC_SV_VOID, k_Hero_ApproachSpeed_links, k_Hero_ApproachSpeed_thunks, S6_call},
    {"rac2.player.nanotech_steps", "i32(u32,u32,u32)", 3, k_S7_kinds, k_S7_names, OPENRAC_SV_I32, k_Hero_NanotechSteps_links, k_Hero_NanotechSteps_thunks, S7_call},
    {"rac2.item.give", "void(i32)", 1, k_S8_kinds, k_S8_names, OPENRAC_SV_VOID, k_Item_Give_links, k_Item_Give_thunks, S8_call},
    {"rac2.item.equip", "i32(i32)", 1, k_S9_kinds, k_S9_names, OPENRAC_SV_I32, k_Item_Equip_links, k_Item_Equip_thunks, S9_call},
    {"rac2.weapon.level_up", "void(i32)", 1, k_S8_kinds, k_S8_names, OPENRAC_SV_VOID, k_Weapon_LevelUp_links, k_Weapon_LevelUp_thunks, S8_call},
    {"rac2.item.upgrade", "i32(i32)", 1, k_S9_kinds, k_S9_names, OPENRAC_SV_I32, k_Item_Upgrade_links, k_Item_Upgrade_thunks, S9_call},
    {"rac2.vendor.build_list", "void(i32)", 1, k_S10_kinds, k_S10_names, OPENRAC_SV_VOID, k_Vendor_BuildList_links, k_Vendor_BuildList_thunks, S10_call},
    {"rac2.vendor.price", "i32()", 0, k_S11_kinds, k_S11_names, OPENRAC_SV_I32, k_Vendor_Price_links, k_Vendor_Price_thunks, S11_call},
    {"rac2.item.colors", "void(i32,u32,u32,u32)", 4, k_S12_kinds, k_S12_names, OPENRAC_SV_VOID, k_Item_Colors_links, k_Item_Colors_thunks, S12_call},
    {"rac2.vendor.draw_list", "void()", 0, k_S13_kinds, k_S13_names, OPENRAC_SV_VOID, k_Vendor_DrawList_links, k_Vendor_DrawList_thunks, S13_call},
    {"rac2.item.version_color", "u32(i32)", 1, k_S14_kinds, k_S14_names, OPENRAC_SV_U32, k_Item_VersionColor_links, k_Item_VersionColor_thunks, S14_call},
    {"rac2.text.by_id", "i32(i32)", 1, k_S9_kinds, k_S9_names, OPENRAC_SV_I32, k_Text_ById_links, k_Text_ById_thunks, S9_call},
    {"rac2.planet.unlock", "void(i32)", 1, k_S15_kinds, k_S15_names, OPENRAC_SV_VOID, k_Planet_Unlock_links, k_Planet_Unlock_thunks, S15_call},
    {"rac2.moby.dynamo_pickup.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_DynamoPickup_Update_links, k_Moby_DynamoPickup_Update_thunks, S16_call},
    {"rac2.moby.tractor_beam_seller.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_TractorBeamSeller_Update_links, k_Moby_TractorBeamSeller_Update_thunks, S16_call},
    {"rac2.moby.box_breaker_pickup.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_BoxBreakerPickup_Update_links, k_Moby_BoxBreakerPickup_Update_thunks, S16_call},
    {"rac2.moby.thermanator_seller.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_ThermanatorSeller_Update_links, k_Moby_ThermanatorSeller_Update_thunks, S16_call},
    {"rac2.moby.thermanator_area.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_ThermanatorArea_Update_links, k_Moby_ThermanatorArea_Update_thunks, S16_call},
    {"rac2.moby.swingshot_area.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_SwingshotArea_Update_links, k_Moby_SwingshotArea_Update_thunks, S16_call},
    {"rac2.moby.glider_pickup.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_GliderPickup_Update_links, k_Moby_GliderPickup_Update_thunks, S16_call},
    {"rac2.moby.levitator_seller.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_LevitatorSeller_Update_links, k_Moby_LevitatorSeller_Update_thunks, S16_call},
    {"rac2.moby.charge_boots_rider.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_ChargeBootsRider_Update_links, k_Moby_ChargeBootsRider_Update_thunks, S16_call},
    {"rac2.moby.race_controller.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_RaceController_Update_links, k_Moby_RaceController_Update_thunks, S16_call},
    {"rac2.moby.mapper_return.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_MapperReturn_Update_links, k_Moby_MapperReturn_Update_thunks, S16_call},
    {"rac2.moby.hypnomatic_maker.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_HypnomaticMaker_Update_links, k_Moby_HypnomaticMaker_Update_thunks, S16_call},
    {"rac2.moby.nanotech_ball.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_NanotechBall_Update_links, k_Moby_NanotechBall_Update_thunks, S16_call},
    {"rac2.bolt.spawn_pickups", "void(u32,i32,i32,i32,i32,i32,f32)", 7, k_S17_kinds, k_S17_names, OPENRAC_SV_VOID, k_Bolt_SpawnPickups_links, k_Bolt_SpawnPickups_thunks, S17_call},
    {"rac2.bolt.spawn_pickup", "u32(u32,u32,u32,u32,i32,i32)", 6, k_S18_kinds, k_S18_names, OPENRAC_SV_U32, k_Bolt_SpawnPickup_links, k_Bolt_SpawnPickup_thunks, S18_call},
    {"rac2.bolt.collect", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Bolt_Collect_links, k_Bolt_Collect_thunks, S16_call},
    {"rac2.arena.prize", "i32(i32)", 1, k_S19_kinds, k_S19_names, OPENRAC_SV_I32, k_Arena_Prize_links, k_Arena_Prize_thunks, S19_call},
    {"rac2.armor_vendor.build_list", "void()", 0, k_S13_kinds, k_S13_names, OPENRAC_SV_VOID, k_ArmorVendor_BuildList_links, k_ArmorVendor_BuildList_thunks, S13_call},
    {"rac2.armor_vendor.buy", "void(u32,u32)", 2, k_S20_kinds, k_S20_names, OPENRAC_SV_VOID, k_ArmorVendor_Buy_links, k_ArmorVendor_Buy_thunks, S20_call},
    {"rac2.vendor.preview", "void()", 0, k_S13_kinds, k_S13_names, OPENRAC_SV_VOID, k_Vendor_Preview_links, k_Vendor_Preview_thunks, S13_call},
    {"rac2.player.update", "void()", 0, k_S13_kinds, k_S13_names, OPENRAC_SV_VOID, k_Hero_Update_links, k_Hero_Update_thunks, S13_call},
    {"rac2.collectibles.platinum_count", "i32()", 0, k_S11_kinds, k_S11_names, OPENRAC_SV_I32, k_PlatinumBolts_CountTotal_links, k_PlatinumBolts_CountTotal_thunks, S11_call},
    {"rac2.hero.update_collection_progress", "void()", 0, k_S13_kinds, k_S13_names, OPENRAC_SV_VOID, k_Hero_UpdateCollectionProgress_links, k_Hero_UpdateCollectionProgress_thunks, S13_call},
    {"rac2.save.serialize", "void(u32)", 1, k_S21_kinds, k_S21_names, OPENRAC_SV_VOID, k_Save_Serialize_links, k_Save_Serialize_thunks, S21_call},
    {"rac2.save.new_game", "void()", 0, k_S13_kinds, k_S13_names, OPENRAC_SV_VOID, k_Save_NewGame_links, k_Save_NewGame_thunks, S13_call},
    {"rac2.moby.endako_rescue.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_EndakoRescue_Update_links, k_Moby_EndakoRescue_Update_thunks, S16_call},
    {"rac2.moby.tabora_wrench.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_TaboraWrench_Update_links, k_Moby_TaboraWrench_Update_thunks, S16_call},
    {"rac2.moby.prison_wrench.init", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_PrisonWrench_Init_links, k_Moby_PrisonWrench_Init_thunks, S16_call},
    {"rac2.moby.todano_trader.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_TodanoTrader_Update_links, k_Moby_TodanoTrader_Update_thunks, S16_call},
    {"rac2.moby.prison_plumber.update", "void(i32)", 1, k_S22_kinds, k_S22_names, OPENRAC_SV_VOID, k_Moby_PrisonPlumber_Update_links, k_Moby_PrisonPlumber_Update_thunks, S22_call},
    {"rac2.moby.prison_controller.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_PrisonController_Update_links, k_Moby_PrisonController_Update_thunks, S16_call},
    {"rac2.moby.siberius_thief.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_SiberiusThief_Update_links, k_Moby_SiberiusThief_Update_thunks, S16_call},
    {"rac2.moby.boldan_cutscene.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_BoldanCutscene_Update_links, k_Moby_BoldanCutscene_Update_thunks, S16_call},
    {"rac2.moby.hypnomatic_part.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_HypnomaticPart_Update_links, k_Moby_HypnomaticPart_Update_thunks, S16_call},
    {"rac2.combat.count_kill", "void(u32,i32)", 2, k_S23_kinds, k_S23_names, OPENRAC_SV_VOID, k_Moby_CountKill_links, k_Moby_CountKill_thunks, S23_call},
    {"rac2.menu.extras", "i32()", 0, k_S11_kinds, k_S11_names, OPENRAC_SV_I32, k_Menu_Extras_links, k_Menu_Extras_thunks, S11_call},
    {"rac2.camera.follow.read_stick", "void(u32,u32,u32)", 3, k_S24_kinds, k_S24_names, OPENRAC_SV_VOID, k_FollowCamera_ReadStick_links, k_FollowCamera_ReadStick_thunks, S24_call},
    {"rac2.moby.boldan_clock.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_BoldanClock_Update_links, k_Moby_BoldanClock_Update_thunks, S16_call},
    {"rac2.moby.item_reward_trigger.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_ItemRewardTrigger_Update_links, k_Moby_ItemRewardTrigger_Update_thunks, S16_call},
    {"rac2.hud.quick_select.init", "void(u32)", 1, k_S25_kinds, k_S25_names, OPENRAC_SV_VOID, k_Hud_QuickSelect_Init_links, k_Hud_QuickSelect_Init_thunks, S25_call},
    {"rac2.hud.quick_select.update", "void(u32)", 1, k_S26_kinds, k_S26_names, OPENRAC_SV_VOID, k_Hud_QuickSelect_Update_links, k_Hud_QuickSelect_Update_thunks, S26_call},
    {"rac2.hud.quick_select.draw", "i32(u32)", 1, k_S27_kinds, k_S27_names, OPENRAC_SV_I32, k_Hud_QuickSelect_Draw_links, k_Hud_QuickSelect_Draw_thunks, S27_call},
    {"rac2.race.win", "void(i32)", 1, k_S28_kinds, k_S28_names, OPENRAC_SV_VOID, k_Race_Win_links, k_Race_Win_thunks, S28_call},
    {"rac2.arena.maktar_win", "void(u32,i32)", 2, k_S29_kinds, k_S29_names, OPENRAC_SV_VOID, k_Arena_MaktarWin_links, k_Arena_MaktarWin_thunks, S29_call},
    {"rac2.arena.joba_win", "void(u32,i32)", 2, k_S29_kinds, k_S29_names, OPENRAC_SV_VOID, k_Arena_JobaWin_links, k_Arena_JobaWin_thunks, S29_call},
    {"rac2.moby.crystal_pickup.update", "void(u32)", 1, k_S16_kinds, k_S16_names, OPENRAC_SV_VOID, k_Moby_CrystalPickup_Update_links, k_Moby_CrystalPickup_Update_thunks, S16_call},
    {"rac2.mod_vendor.buy", "void(u32)", 1, k_S30_kinds, k_S30_names, OPENRAC_SV_VOID, k_ModVendor_Buy_links, k_ModVendor_Buy_thunks, S30_call},
    {"rac2.ship_vendor.buy", "void(u32,u32)", 2, k_S20_kinds, k_S20_names, OPENRAC_SV_VOID, k_ShipVendor_Buy_links, k_ShipVendor_Buy_thunks, S20_call},
};

static const openrac_script_alias k_aliases[277] = {
    {"Arena_JobaWin", "rac2.arena.joba_win"},
    {"Arena_MaktarWin", "rac2.arena.maktar_win"},
    {"Arena_Prize", "rac2.arena.prize"},
    {"ArmorVendor_BuildList", "rac2.armor_vendor.build_list"},
    {"ArmorVendor_Buy", "rac2.armor_vendor.buy"},
    {"Bolt_Collect", "rac2.bolt.collect"},
    {"Bolt_SpawnPickup", "rac2.bolt.spawn_pickup"},
    {"Bolt_SpawnPickups", "rac2.bolt.spawn_pickups"},
    {"FollowCamera_ReadStick", "rac2.camera.follow.read_stick"},
    {"Hero_ApproachSpeed", "rac2.player.approach_speed"},
    {"Hero_NanotechSteps", "rac2.player.nanotech_steps"},
    {"Hero_TakeDamage", "rac2.player.take_damage"},
    {"Hero_Update", "rac2.player.update"},
    {"Hero_UpdateCollectionProgress", "rac2.hero.update_collection_progress"},
    {"Hud_QuickSelect_Draw", "rac2.hud.quick_select.draw"},
    {"Hud_QuickSelect_Init", "rac2.hud.quick_select.init"},
    {"Hud_QuickSelect_Update", "rac2.hud.quick_select.update"},
    {"Item_Colors", "rac2.item.colors"},
    {"Item_Equip", "rac2.item.equip"},
    {"Item_Give", "rac2.item.give"},
    {"Item_Upgrade", "rac2.item.upgrade"},
    {"Item_VersionColor", "rac2.item.version_color"},
    {"Level_Load", "rac2.level.load"},
    {"Menu_Extras", "rac2.menu.extras"},
    {"Moby_BoldanClock_Update", "rac2.moby.boldan_clock.update"},
    {"Moby_BoldanCutscene_Update", "rac2.moby.boldan_cutscene.update"},
    {"Moby_BoxBreakerPickup_Update", "rac2.moby.box_breaker_pickup.update"},
    {"Moby_ChargeBootsRider_Update", "rac2.moby.charge_boots_rider.update"},
    {"Moby_CountKill", "rac2.combat.count_kill"},
    {"Moby_CrystalPickup_Update", "rac2.moby.crystal_pickup.update"},
    {"Moby_DynamoPickup_Update", "rac2.moby.dynamo_pickup.update"},
    {"Moby_EndakoRescue_Update", "rac2.moby.endako_rescue.update"},
    {"Moby_GetHitMessage", "rac2.combat.get_hit"},
    {"Moby_GliderPickup_Update", "rac2.moby.glider_pickup.update"},
    {"Moby_HypnomaticMaker_Update", "rac2.moby.hypnomatic_maker.update"},
    {"Moby_HypnomaticPart_Update", "rac2.moby.hypnomatic_part.update"},
    {"Moby_ItemRewardTrigger_Update", "rac2.moby.item_reward_trigger.update"},
    {"Moby_LevitatorSeller_Update", "rac2.moby.levitator_seller.update"},
    {"Moby_MapperReturn_Update", "rac2.moby.mapper_return.update"},
    {"Moby_NanotechBall_Update", "rac2.moby.nanotech_ball.update"},
    {"Moby_PostHit", "rac2.combat.post_hit"},
    {"Moby_PrisonController_Update", "rac2.moby.prison_controller.update"},
    {"Moby_PrisonPlumber_Update", "rac2.moby.prison_plumber.update"},
    {"Moby_PrisonWrench_Init", "rac2.moby.prison_wrench.init"},
    {"Moby_RaceController_Update", "rac2.moby.race_controller.update"},
    {"Moby_RecordDeath", "rac2.moby.record_death"},
    {"Moby_SiberiusThief_Update", "rac2.moby.siberius_thief.update"},
    {"Moby_SwingshotArea_Update", "rac2.moby.swingshot_area.update"},
    {"Moby_TaboraWrench_Update", "rac2.moby.tabora_wrench.update"},
    {"Moby_ThermanatorArea_Update", "rac2.moby.thermanator_area.update"},
    {"Moby_ThermanatorSeller_Update", "rac2.moby.thermanator_seller.update"},
    {"Moby_TodanoTrader_Update", "rac2.moby.todano_trader.update"},
    {"Moby_TractorBeamSeller_Update", "rac2.moby.tractor_beam_seller.update"},
    {"ModVendor_Buy", "rac2.mod_vendor.buy"},
    {"Planet_Unlock", "rac2.planet.unlock"},
    {"PlatinumBolts_CountTotal", "rac2.collectibles.platinum_count"},
    {"Race_Win", "rac2.race.win"},
    {"Save_NewGame", "rac2.save.new_game"},
    {"Save_Serialize", "rac2.save.serialize"},
    {"ShipVendor_Buy", "rac2.ship_vendor.buy"},
    {"Text_ById", "rac2.text.by_id"},
    {"Vendor_BuildList", "rac2.vendor.build_list"},
    {"Vendor_DrawList", "rac2.vendor.draw_list"},
    {"Vendor_Preview", "rac2.vendor.preview"},
    {"Vendor_Price", "rac2.vendor.price"},
    {"Weapon_LevelUp", "rac2.weapon.level_up"},
    {"Weapon_TakeAmmo", "rac2.weapon.take_ammo"},
    {"func_00287EB0", "rac2.weapon.level_up"},
    {"func_00288308", "rac2.item.give"},
    {"func_002887B0", "rac2.item.upgrade"},
    {"func_002887C8", "rac2.weapon.level_up"},
    {"func_002888D8", "rac2.weapon.level_up"},
    {"func_00288C20", "rac2.item.give"},
    {"func_00288D30", "rac2.item.give"},
    {"func_00288FB8", "rac2.text.by_id"},
    {"func_002890C8", "rac2.item.upgrade"},
    {"func_002891D8", "rac2.item.upgrade"},
    {"func_002898E8", "rac2.text.by_id"},
    {"func_002899F8", "rac2.text.by_id"},
    {"func_0028BDB0", "rac2.hud.quick_select.init"},
    {"func_0028BE00", "rac2.hud.quick_select.update"},
    {"func_0028C6D0", "rac2.hud.quick_select.draw"},
    {"func_0028C778", "rac2.hud.quick_select.init"},
    {"func_0028C7C8", "rac2.hud.quick_select.update"},
    {"func_0028C7F0", "rac2.hud.quick_select.init"},
    {"func_0028C840", "rac2.hud.quick_select.update"},
    {"func_0028D0C0", "rac2.hud.quick_select.draw"},
    {"func_0028D110", "rac2.hud.quick_select.draw"},
    {"func_00298E08", "rac2.save.new_game"},
    {"func_002997A0", "rac2.save.new_game"},
    {"func_00299BF8", "rac2.save.new_game"},
    {"func_0029ADA0", "rac2.save.serialize"},
    {"func_0029B738", "rac2.save.serialize"},
    {"func_0029BB90", "rac2.save.serialize"},
    {"func_002A6AE0", "rac2.combat.count_kill"},
    {"func_002A6C58", "rac2.moby.record_death"},
    {"func_002A74D8", "rac2.combat.count_kill"},
    {"func_002A7650", "rac2.moby.record_death"},
    {"func_002A7930", "rac2.combat.count_kill"},
    {"func_002A7AA8", "rac2.moby.record_death"},
    {"func_002A8E20", "rac2.combat.post_hit"},
    {"func_002A9640", "rac2.combat.get_hit"},
    {"func_002A9838", "rac2.combat.post_hit"},
    {"func_002A9C88", "rac2.combat.post_hit"},
    {"func_002AA0A8", "rac2.combat.get_hit"},
    {"func_002AA4A8", "rac2.combat.get_hit"},
    {"func_002AD7B8", "rac2.planet.unlock"},
    {"func_002AD860", "rac2.item.equip"},
    {"func_002ADB78", "rac2.bolt.spawn_pickups"},
    {"func_002AE318", "rac2.planet.unlock"},
    {"func_002AE3C0", "rac2.item.equip"},
    {"func_002AE620", "rac2.planet.unlock"},
    {"func_002AE6C8", "rac2.item.equip"},
    {"func_002AE6D8", "rac2.bolt.spawn_pickups"},
    {"func_002AE9E0", "rac2.bolt.spawn_pickups"},
    {"func_002B0DB8", "rac2.collectibles.platinum_count"},
    {"func_002B1930", "rac2.collectibles.platinum_count"},
    {"func_002B1C20", "rac2.collectibles.platinum_count"},
    {"func_002CF340", "rac2.menu.extras"},
    {"func_002D0290", "rac2.menu.extras"},
    {"func_002D02A0", "rac2.menu.extras"},
    {"func_002F6510", "rac2.vendor.price"},
    {"func_002F6608", "rac2.vendor.build_list"},
    {"func_002F71B8", "rac2.armor_vendor.build_list"},
    {"func_002F7390", "rac2.vendor.price"},
    {"func_002F7480", "rac2.vendor.price"},
    {"func_002F7488", "rac2.vendor.build_list"},
    {"func_002F7578", "rac2.vendor.build_list"},
    {"func_002F8038", "rac2.armor_vendor.build_list"},
    {"func_002F8128", "rac2.armor_vendor.build_list"},
    {"func_002F9C80", "rac2.vendor.draw_list"},
    {"func_002FAB0C", "rac2.vendor.draw_list"},
    {"func_002FACD0", "rac2.vendor.draw_list"},
    {"func_002FB1A0", "rac2.vendor.preview"},
    {"func_002FC008", "rac2.vendor.preview"},
    {"func_002FC1D0", "rac2.vendor.preview"},
    {"func_00301D10", "rac2.bolt.collect"},
    {"func_00302470", "rac2.bolt.spawn_pickup"},
    {"func_00302B08", "rac2.bolt.collect"},
    {"func_00302E18", "rac2.bolt.collect"},
    {"func_00303268", "rac2.bolt.spawn_pickup"},
    {"func_00303578", "rac2.bolt.spawn_pickup"},
    {"func_003136D0", "rac2.moby.nanotech_ball.update"},
    {"func_003144C8", "rac2.moby.nanotech_ball.update"},
    {"func_00314B5C", "rac2.moby.nanotech_ball.update"},
    {"func_003334B0", "rac2.moby.item_reward_trigger.update"},
    {"func_003342A8", "rac2.moby.item_reward_trigger.update"},
    {"func_00335118", "rac2.moby.item_reward_trigger.update"},
    {"func_00336EF8", "rac2.item.version_color"},
    {"func_00336F20", "rac2.item.colors"},
    {"func_00337DA0", "rac2.item.version_color"},
    {"func_00337DC8", "rac2.item.colors"},
    {"func_00338C50", "rac2.item.version_color"},
    {"func_00338C78", "rac2.item.colors"},
    {"func_L00_002A4D58", "rac2.player.take_damage"},
    {"func_L00_002A4EF8", "rac2.player.take_damage"},
    {"func_L00_002A6CB8", "rac2.player.update"},
    {"func_L00_002A6DD0", "rac2.player.update"},
    {"func_L00_002B40E0", "rac2.player.approach_speed"},
    {"func_L00_002B41B8", "rac2.player.approach_speed"},
    {"func_L00_002B42C0", "rac2.player.approach_speed"},
    {"func_L00_002D3F30", "rac2.weapon.take_ammo"},
    {"func_L00_002D42D0", "rac2.weapon.take_ammo"},
    {"func_L00_002D4458", "rac2.weapon.take_ammo"},
    {"func_L00_002D5E30", "rac2.player.nanotech_steps"},
    {"func_L00_002D5EB8", "rac2.hero.update_collection_progress"},
    {"func_L00_002D61D0", "rac2.player.nanotech_steps"},
    {"func_L00_002D6258", "rac2.hero.update_collection_progress"},
    {"func_L00_002D6380", "rac2.player.nanotech_steps"},
    {"func_L00_002D6408", "rac2.hero.update_collection_progress"},
    {"func_L00_00303990", "rac2.level.load"},
    {"func_L00_00304660", "rac2.level.load"},
    {"func_L00_00305570", "rac2.level.load"},
    {"func_L00_00321878", "rac2.bolt.spawn_pickups"},
    {"func_L00_00322AF0", "rac2.bolt.spawn_pickups"},
    {"func_L00_00323918", "rac2.bolt.spawn_pickups"},
    {"func_L00_00373D40", "rac2.armor_vendor.buy"},
    {"func_L00_00373F48", "rac2.mod_vendor.buy"},
    {"func_L00_00374348", "rac2.ship_vendor.buy"},
    {"func_L00_00375068", "rac2.armor_vendor.buy"},
    {"func_L00_00375270", "rac2.mod_vendor.buy"},
    {"func_L00_00375670", "rac2.ship_vendor.buy"},
    {"func_L00_00376810", "rac2.armor_vendor.buy"},
    {"func_L00_00376A18", "rac2.mod_vendor.buy"},
    {"func_L00_00376D40", "rac2.vendor.draw_list"},
    {"func_L00_00376E18", "rac2.ship_vendor.buy"},
    {"func_L00_00424F98", "rac2.camera.follow.read_stick"},
    {"func_L00_004264A8", "rac2.camera.follow.read_stick"},
    {"func_L00_0042A488", "rac2.camera.follow.read_stick"},
    {"func_L01_002A8B30", "rac2.player.update"},
    {"func_L01_002A8C48", "rac2.player.update"},
    {"func_L01_002A8D48", "rac2.player.update"},
    {"func_L01_003CEDA0", "rac2.moby.dynamo_pickup.update"},
    {"func_L01_003D01F8", "rac2.moby.dynamo_pickup.update"},
    {"func_L01_003D2E50", "rac2.moby.tractor_beam_seller.update"},
    {"func_L01_003D2EF0", "rac2.moby.dynamo_pickup.update"},
    {"func_L01_003D42B0", "rac2.moby.tractor_beam_seller.update"},
    {"func_L01_003D7098", "rac2.moby.tractor_beam_seller.update"},
    {"func_L01_00416440", "rac2.moby.box_breaker_pickup.update"},
    {"func_L01_004179C0", "rac2.moby.box_breaker_pickup.update"},
    {"func_L01_0041B900", "rac2.moby.box_breaker_pickup.update"},
    {"func_L02_003FCCA0", "rac2.arena.maktar_win"},
    {"func_L02_003FCDF8", "rac2.arena.prize"},
    {"func_L02_003FE240", "rac2.arena.maktar_win"},
    {"func_L02_003FE398", "rac2.arena.prize"},
    {"func_L02_004013F8", "rac2.arena.maktar_win"},
    {"func_L02_00401550", "rac2.arena.prize"},
    {"func_L03_002AD428", "rac2.player.update"},
    {"func_L03_002AD540", "rac2.player.update"},
    {"func_L03_002AD640", "rac2.player.update"},
    {"func_L03_003D20F8", "rac2.moby.endako_rescue.update"},
    {"func_L03_003D3700", "rac2.moby.endako_rescue.update"},
    {"func_L03_003D6298", "rac2.moby.endako_rescue.update"},
    {"func_L03_003F09C0", "rac2.moby.swingshot_area.update"},
    {"func_L03_003F2000", "rac2.moby.swingshot_area.update"},
    {"func_L03_003F5090", "rac2.moby.swingshot_area.update"},
    {"func_L04_0040A220", "rac2.race.win"},
    {"func_L04_0040B710", "rac2.race.win"},
    {"func_L04_0040E7A8", "rac2.race.win"},
    {"func_L04_00419918", "rac2.moby.race_controller.update"},
    {"func_L04_0041B020", "rac2.moby.race_controller.update"},
    {"func_L04_0041E4A0", "rac2.moby.race_controller.update"},
    {"func_L04_00434BB0", "rac2.moby.thermanator_seller.update"},
    {"func_L04_004362F0", "rac2.moby.thermanator_seller.update"},
    {"func_L04_00439C28", "rac2.moby.thermanator_seller.update"},
    {"func_L04_00456628", "rac2.moby.thermanator_area.update"},
    {"func_L04_00457DD8", "rac2.moby.thermanator_area.update"},
    {"func_L04_0045C268", "rac2.moby.thermanator_area.update"},
    {"func_L07_003F7048", "rac2.moby.siberius_thief.update"},
    {"func_L07_003F83E8", "rac2.moby.siberius_thief.update"},
    {"func_L07_003FB840", "rac2.moby.siberius_thief.update"},
    {"func_L08_003D4190", "rac2.moby.crystal_pickup.update"},
    {"func_L08_003D55E8", "rac2.moby.crystal_pickup.update"},
    {"func_L08_003D81E8", "rac2.moby.crystal_pickup.update"},
    {"func_L08_003F6E18", "rac2.moby.tabora_wrench.update"},
    {"func_L08_003F82B0", "rac2.moby.tabora_wrench.update"},
    {"func_L08_003FB598", "rac2.moby.tabora_wrench.update"},
    {"func_L08_0040E9B8", "rac2.moby.glider_pickup.update"},
    {"func_L08_0040FF80", "rac2.moby.glider_pickup.update"},
    {"func_L08_004137E8", "rac2.moby.glider_pickup.update"},
    {"func_L11_003F8510", "rac2.moby.charge_boots_rider.update"},
    {"func_L11_003F9A50", "rac2.moby.charge_boots_rider.update"},
    {"func_L11_003FCA30", "rac2.moby.charge_boots_rider.update"},
    {"func_L11_004427B8", "rac2.arena.joba_win"},
    {"func_L11_00444008", "rac2.arena.joba_win"},
    {"func_L11_00448010", "rac2.arena.joba_win"},
    {"func_L11_004618C0", "rac2.moby.levitator_seller.update"},
    {"func_L11_00463368", "rac2.moby.levitator_seller.update"},
    {"func_L11_004676D0", "rac2.moby.levitator_seller.update"},
    {"func_L12_003B5240", "rac2.moby.todano_trader.update"},
    {"func_L12_003B6518", "rac2.moby.todano_trader.update"},
    {"func_L12_003B8918", "rac2.moby.todano_trader.update"},
    {"func_L13_004067F8", "rac2.moby.boldan_clock.update"},
    {"func_L13_00407D60", "rac2.moby.boldan_clock.update"},
    {"func_L13_0040B090", "rac2.moby.boldan_clock.update"},
    {"func_L13_0041CD18", "rac2.moby.boldan_cutscene.update"},
    {"func_L13_0041E1E0", "rac2.moby.boldan_cutscene.update"},
    {"func_L13_0041E1E8", "rac2.moby.boldan_cutscene.update"},
    {"func_L13_00421C70", "rac2.moby.boldan_cutscene.update"},
    {"func_L14_003F4F98", "rac2.moby.prison_wrench.init"},
    {"func_L14_003F64E0", "rac2.moby.prison_wrench.init"},
    {"func_L14_003F9660", "rac2.moby.prison_wrench.init"},
    {"func_L14_00425CB0", "rac2.moby.prison_plumber.update"},
    {"func_L14_004265B8", "rac2.moby.prison_controller.update"},
    {"func_L14_00427280", "rac2.moby.prison_plumber.update"},
    {"func_L14_00427B88", "rac2.moby.prison_controller.update"},
    {"func_L14_0042B290", "rac2.moby.prison_plumber.update"},
    {"func_L14_0042BC18", "rac2.moby.prison_controller.update"},
    {"func_L18_003F90A0", "rac2.moby.mapper_return.update"},
    {"func_L18_003FA510", "rac2.moby.mapper_return.update"},
    {"func_L18_003FD180", "rac2.moby.mapper_return.update"},
    {"func_L18_0043FC70", "rac2.moby.hypnomatic_part.update"},
    {"func_L18_00440718", "rac2.moby.hypnomatic_maker.update"},
    {"func_L18_00441160", "rac2.moby.hypnomatic_part.update"},
    {"func_L18_00441C08", "rac2.moby.hypnomatic_maker.update"},
    {"func_L18_004450C8", "rac2.moby.hypnomatic_part.update"},
    {"func_L18_00445BB0", "rac2.moby.hypnomatic_maker.update"},
};

static const char* const k_discs[] = {"ntsc", "pal", "ntsc2"};
static const openrac_script_field k_fields[1] = {
    {NULL, 0, 0, NULL},
};

static const openrac_script_binding k_binding = {
    "rac2", 3, k_discs, 67, k_points, 0, k_fields, NULL,
    277, k_aliases,
};

const openrac_script_binding* openrac_game_script_binding(void) {
    return &k_binding;
}
