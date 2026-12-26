# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""hostgen's tests: small programs in the console's C, translated, compiled
for the host with a minimal runtime (tests/harness.c), run, and their output
checked. Each program is what the decompilation does in some function; none
is game code, except the paired colour-write regression below.

    python3 -m unittest discover -s port/trespasser/tests
"""

from __future__ import annotations

import contextlib
import io
import json
import os
import pickle
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.disc import asm  # noqa: E402
from translator.csource import clangast  # noqa: E402
from translator.links import data_refs, facts  # noqa: E402
from translator.csource import ctype  # noqa: E402
from translator import hostgen  # noqa: E402
from translator.csource import prep  # noqa: E402
from translator.catalogue import program as program_module  # noqa: E402
from translator.lower.lower import FnReport, UnitReport  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parent / "support"))
import assembler  # noqa: E402

RUNTIME_INCLUDE = HERE.parent.parent / "runtime" / "include"

COMMON_H = """
#ifndef COMMON_H
#define COMMON_H
typedef signed char s8;
typedef short s16;
typedef int s32;
typedef long s64;
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;
typedef float f32;
extern void test_print(int);
extern void test_print_float(float);
extern void test_print_str(char *);
static __inline__ void qcopy(void *dst, void *src) {
    __asm__ __volatile__("lq $2,0x0(%1)\\n\\tsq $2,0x0(%0)" : : "r"(dst), "r"(src) : "$2", "memory");
}
static __inline__ void qzero_nc(void *dst) {
    __asm__ __volatile__("sq $0,0x0(%0)" : : "r"(dst));
}
#endif
"""

HOST_FUNCTIONS = ["test_print", "test_print_float", "test_print_str"]


def have_compiler() -> bool:
    return shutil.which("clang") is not None and sys.platform != "win32"


def cxx_flags() -> list[str]:
    """C++20 with <format> (the port's assets): libc++ where the system's own library has none
    (the port's Linux build takes it the same way)."""
    for flags in ([], ["-stdlib=libc++"]):
        probe = subprocess.run(["clang++", "-std=c++20", *flags, "-x", "c++", "-fsyntax-only", "-"],
                               input="#include <format>\n", capture_output=True, text=True)
        if probe.returncode == 0:
            return ["-std=c++20", *flags]
    return ["-std=c++20"]


# The EE's float arithmetic in software (openrac/ps2float.h): its C entry points and their model.
PS2FLOAT_CXX = [HERE.parent.parent / "runtime" / "ps2float.cpp", HERE.parent.parent / "common" / "ps2_float.cpp"]


@unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
class Translate(unittest.TestCase):
    def run_program(self, files: dict[str, str], places: str = "", config: dict | None = None,
                    extra_files: dict[str, str] | None = None, host_c: str = "",
                    stubs: int = 0, hostgen_args: list[str] | None = None,
                    cflags: list[str] | None = None, cxx: list[Path] | None = None) -> list[str]:
        """Translates, builds and runs files (name -> C); returns the printed lines.
        config adds to hostgen.json; extra_files are written beside it (tables);
        host_c is linked in (the port's own C); stubs is how many functions are
        expected to become stubs; cxx are C++ sources of the port linked in (the
        program is then linked as C++)."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            src = tmp / "game"
            (src / "include").mkdir(parents=True)
            (src / "include" / "common.h").write_text(COMMON_H)
            for name, text in files.items():
                path = src / "src" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('#include "common.h"\n' + textwrap.dedent(text))
            cfg = {"name": "test", "sources": ["src"], "includes": ["include", "src"],
                   "host_functions": HOST_FUNCTIONS}
            if places:
                (src / "functions.tsv").write_text(places)
                cfg["places"] = "functions.tsv"
            cfg.update(config or {})
            for name, text in (extra_files or {}).items():
                (tmp / name).parent.mkdir(parents=True, exist_ok=True)
                (tmp / name).write_text(text)
            (tmp / "hostgen.json").write_text(json.dumps(cfg))
            out = tmp / "gen"
            # Each fixture represents a fresh hostgen process. An index id used
            # as a cache key can be reused once the preceding fixture is gone.
            from translator.mips import asmc
            with mock.patch.object(asmc.Translator, "_inline_cache", {}):
                rc = hostgen.main(["--game", str(tmp / "hostgen.json"), "--source", str(src), "--out", str(out),
                                   "--jobs", "2", "--quiet", *(hostgen_args or [])])
            self.assertEqual(rc, 0)
            report = json.loads((out / "report.json").read_text())
            self.last_report = report
            self.assertEqual(report["functions_stubbed"], stubs, report["stubbed"])
            sources = [out / u.strip() for u in (out / "units.txt").read_text().splitlines()]
            self.last_generated = "\n".join(s.read_text() for s in sources)
            self.last_functions_c = (out / "functions.c").read_text()
            sources += [out / "stubs.c", out / "functions.c", out / "hooks.c", out / "libraries.c", HERE / "support" / "harness.c"]
            if host_c:
                (tmp / "host.c").write_text('#include "openrac/guest.h"\n' + textwrap.dedent(host_c))
                sources.append(tmp / "host.c")
            exe = tmp / "prog"
            objects = []
            flags = cxx_flags() if cxx else []
            for k, path in enumerate(cxx or []):
                objects.append(tmp / f"cxx{k}.o")
                build = subprocess.run(["clang++", *flags, "-O1", "-w", "-I", str(RUNTIME_INCLUDE),
                                        "-I", str(HERE.parent.parent), "-c", str(path), "-o", str(objects[-1])],
                                       capture_output=True, text=True)
                self.assertEqual(build.returncode, 0, build.stderr)
            build = subprocess.run(
                ["clang++" if cxx else "clang", *(["-x", "c"] if cxx else []), "-std=gnu11", "-O1", "-w",
                 "-fno-strict-aliasing", "-fwrapv", "-fsigned-char", *(cflags or []),
                 "-I", str(RUNTIME_INCLUDE), "-I", str(out), "-o", str(exe), *map(str, sources),
                 *(["-x", "none", *flags[1:], *map(str, objects)] if cxx else [])],
                capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            return run.stdout.split()

    def test_scripted_moby_colour_notifies_after_writing(self):
        # Both real routines must notify after writing the same packed colour, without changing
        # light selection. PAL once lacked this notification, hiding enhanced countdown flashes.
        for version, symbol in (("pal", "func_L00_00251328"), ("ntsc", "FUN_L00_002502f0")):
            with self.subTest(version=version):
                game = HERE.parent.parent / f"game/rac1-{version}"
                config = json.loads((game / "hostgen.json").read_text())
                self.assertIn("openrac_game_moby_colour", config["host_functions"])
                routine = (game / "hand/overlays_shared_mobyfunc_0024FD50.c").read_text()
                main = """
                    int test_main(void) {
                        unsigned long *word = (unsigned long *)0x200038;
                        *word = 0x29242412345678ul;
                        test_print((int)COLOUR_WRITE((char *)0x200000, 200, 64, 64));
                        test_print((int)COLOUR_WRITE((char *)0x200000, 36, 36, 41));
                        return 0;
                    }
                """.replace("COLOUR_WRITE", symbol)
                out = self.run_program({"colour.c": routine + main},
                    config={"host_functions": HOST_FUNCTIONS + ["openrac_game_moby_colour"]},
                    extra_files={"game/include/types.h": COMMON_H}, host_c="""
                        #include <stdio.h>
                        void game_openrac_game_moby_colour(unsigned object, unsigned colour) {
                            printf("%x %x %x\\n", object, colour, GREF(unsigned, object + 0x3c));
                        }
                    """)
                self.assertEqual(out, ["200000", "4040c8", "4040c8", "305419896",
                                       "200000", "292424", "292424", "305419896"])

    def test_an_enum_declared_in_a_member_keeps_its_constants(self):
        # rac3-decomp's mp_core/net/status.c: `enum { REPLY_ERROR = 0x12D } value;` in a struct. The
        # constants belong to the file in C; written before the record, the function can use them.
        out = self.run_program({"a.c": """
            typedef struct { int code; enum { REPLY_ERROR = 0x12D, REPLY_USE_DETAIL = 0x12E } value; } Reply;
            int func_00100000(Reply* reply) { reply->value = REPLY_ERROR; return reply->value + REPLY_USE_DETAIL; }
            int func_00100040(void) { Reply r; return func_00100000(&r); }
            int test_main(void) { test_print(func_00100040()); return 0; }
        """})
        self.assertEqual(out, [str(0x12D + 0x12E)])

    def test_a_computed_k_and_r_call_hands_on_the_callers_registers(self):
        # Up Your Arsenal's page dispatcher (func_003E7420) calls a page's callback `fn()` with the
        # page still in $a0, and the callback takes it (func_003B8040, the LOAD GAME page's update).
        # Without "unpassed_registers" the call stays as written.
        files = {"a.c": """
            void func_00100000(int *page) { test_print(page[2]); }
            void func_00100040(void *p) {
                void (*fn)() = *(void (**)())((char *)p + 4);
                if (fn != 0) fn();
            }
            int test_main(void) {
                int *page = (int *)0x00200000;
                page[1] = (int)func_00100000;
                page[2] = 42;
                func_00100040(page);
                return 0;
            }
        """}
        self.assertEqual(self.run_program(files, config={"unpassed_registers": True}), ["42"])
        self.assertIn("openrac_guest_call_regs(fn, (const uint64_t[8]){(uint64_t)p, 0,", self.last_generated)
        self.run_program({"a.c": files["a.c"].replace("test_print(page[2]);", "(void)page;")})
        self.assertIn("GFN(void (*)(), fn)()", self.last_generated)

    def test_a_function_that_ends_without_a_return_gives_its_last_calls_result(self):
        # Up Your Arsenal's certificate reader func_L39_004FAA68 returns only on an error, and its
        # callers read what the call it tests left in $v0; func_L39_00507730 ends with a method's call.
        files = {"a.c": """
            int func_00100000(int n) { return n * 3; }
            int func_00100040(int n) { if (func_00100000(n) == 0) { test_print(-1); return 0; } }
            char *func_00100080(char *p) { if (!func_001000C0(p)) return 0; }
            char *func_001000C0(char *p) { return p + 4; }
            int func_00100100(int n, int (*method)(int)) { if (n == 0) return 7; method(n); }
            int test_main(void) {
                test_print(func_00100040(14)); test_print(func_00100040(0));
                test_print((int)func_00100080((char *)0x00200000));
                test_print(func_00100100(5, func_00100000)); test_print(func_00100100(0, func_00100000));
                return 0;
            }
        """.replace("int func_00100000(int n) {", "char *func_001000C0(char *p); int func_00100000(int n) {", 1)}
        out = self.run_program(files, config={"fallen_results": True})
        self.assertEqual(out, ["42", "-1", "0", str(0x00200004), "15", "7"])
        self.assertIn("return fallen_;", self.last_generated)

    def test_a_computed_call_through_a_void_prototype_hands_on_the_callers_registers(self):
        # Annihilation Nation's func_L07_003B89C0(self, fn) calls a `void (*)(void)` with the moby
        # still in $a0, and the one callback stored there (func_L07_003B8AE0) reads it.
        files = {"a.c": """
            void func_00100000(int *self) { test_print(self[2]); }
            void func_00100040(int self, void (*fn)(void)) {
                if (fn) fn();
            }
            int test_main(void) {
                int *self = (int *)0x00200000;
                self[2] = 42;
                func_00100040((int)self, (void (*)(void))func_00100000);
                return 0;
            }
        """}
        self.assertEqual(self.run_program(files, config={"unpassed_registers": True}), ["42"])
        self.assertIn("openrac_guest_call_regs(fn, (const uint64_t[8]){(uint64_t)self, (uint64_t)fn,",
                      self.last_generated)

    def test_a_caller_of_another_units_record_by_value_function_is_left_to_its_assembly(self):
        # The shared prototypes have no form for a record by value, so a.c's generated C would call
        # func_00100000 and func_00100040 undeclared (rac4's net/01EB8488.c, core/00120378.c): its two
        # callers are left to their assembly (stubs, with no assembly here), and so is the caller of
        # the one that takes a record itself. b.c's own call to its function stays C.
        out = self.run_program({"a.c": """
            typedef struct { int a; int b; } Pair;
            int func_00100000(Pair p);
            Pair func_00100040(int x);
            int func_00100100(int x) { Pair p; p.a = x; p.b = 1; return func_00100000(p); }
            int func_00100140(int x) { return func_00100040(x).a; }
            int func_00100180(Pair p) { return func_00100000(p) + 1; }
            int func_001001C0(Pair p) { return func_00100180(p); }
            int test_main(void) { test_print(func_00100240(4)); return 0; }
        """, "b.c": """
            typedef struct { int a; int b; } Pair;
            int func_00100000(Pair p) { return p.a + p.b; }
            Pair func_00100040(int x) { Pair p; p.a = x; p.b = x; return p; }
            int func_00100240(int x) { Pair p; p.a = x; p.b = 2; return func_00100000(p); }
        """})
        self.assertEqual(out, ["6"])
        self.assertEqual(self.last_report["unprototyped_callers"],
                         ["func_00100100", "func_00100140", "func_00100180", "func_001001C0"])
        self.assertNotIn("int func_00100100(", self.last_generated)
        self.assertIn("int func_00100240(", self.last_generated)

    def test_a_member_of_a_record_a_call_returns(self):
        # `IsReady(p).on`: the record is a value, and so is its member (Size Matters returns a flag
        # in a one-byte struct from helpers the compiler inlined).
        out = self.run_program({"a.c": """
            typedef struct { unsigned char on; } Flag;
            static __inline__ Flag is_ready(int *p) { Flag f; f.on = *p > 3; return f; }
            int test_main(void) {
                int a = 4, b = 2;
                test_print(is_ready(&a).on + 10 * is_ready(&b).on);
                return 0;
            }
        """})
        self.assertEqual(out, ["1"])

    def test_a_static_helper_that_calls_a_record_by_value_function(self):
        # The call is in a static helper of a.c: its caller is left to its assembly as well, and the
        # helper, which game_protos.h gives no callee, is a stub nothing calls.
        out = self.run_program({"a.c": """
            typedef struct { int a; int b; } Pair;
            Pair func_00100040(int x);
            static __inline__ int larger(int x) { Pair p = func_00100040(x); return p.a > p.b ? p.a : p.b; }
            int func_00100100(int x) { return larger(x) + 1; }
            int test_main(void) { test_print(func_00100240(4)); return 0; }
        """, "b.c": """
            typedef struct { int a; int b; } Pair;
            Pair func_00100040(int x) { Pair p; p.a = x; p.b = x + 1; return p; }
            int func_00100240(int x) { Pair p = func_00100040(x); return p.b; }
        """}, stubs=1)
        self.assertEqual(out, ["5"])
        self.assertEqual(self.last_report["unprototyped_callers"], ["func_00100100"])

    def test_inline_assembly_that_loads_a_constant(self):
        # Size Matters' directory reader marks an empty link with `li %0, -1`.
        out = self.run_program({"a.c": """
            int func_00100000(int x) { int r; __asm__("li %0, -1" : "=r"(r)); return r + x; }
            int func_00100040(void) { int r; __asm__ __volatile__("li %0, 0x20" : "=r"(r)); return r; }
            int test_main(void) { test_print(func_00100000(5)); test_print(func_00100040()); return 0; }
        """})
        self.assertEqual(out, ["4", "32"])

    def test_a_static_with_the_name_of_a_program_function(self):
        # Size Matters' soft-float units each hold a static isnan, and the program has the C library's.
        out = self.run_program({"a.c": """
            static int isnan(int *p) { return *p == 7; }
            int func_00100000(int x) { return isnan(&x); }
            int test_main(void) { test_print(func_00100000(7)); test_print(func_00100040(7)); return 0; }
        """, "b.c": """
            int isnan(int x) { return x + 100; }
            int func_00100040(int x) { return isnan(x); }
        """})
        self.assertEqual(out, ["1", "107"])

    def test_a_source_that_is_one_file(self):
        # "sources" may name one file: Size Matters keeps 22 C bodies of its boot program among its levels'.
        out = self.run_program({"boot/a.c": """
            int func_00100000(int x);
            int test_main(void) { test_print(func_00100000(3)); return 0; }
        """, "levels/shared/b.c": "int func_00100000(int x) { return x * 2; }",
            "levels/shared/c.c": "int func_00200000(int x) { return x; }"},
            config={"sources": ["src/boot", "src/levels/shared/b.c"]})
        self.assertEqual(out, ["6"])
        self.assertNotIn("func_00200000", self.last_generated)

    def test_a_static_helper_that_passes_a_record_under_another_name(self):
        # Up Your Arsenal's menu frames (func_003EEA98): their static helper declares the fill routine under a
        # name of its own, with the colours as the record they are, where the definition takes their address.
        # That call is lowered as the definition takes it, so the caller keeps its C.
        out = self.run_program({"a.c": """
            typedef struct { int a, b, c, d; } Four;
            extern void func_00100040_00100100(int x, Four colours);
            static __inline__ void fill(Four colours, int x) { func_00100040_00100100(x, colours); }
            void func_00100100(int x) { fill((Four){ x, x + 1, x + 2, x + 3 }, 7); }
            int test_main(void) { func_00100100(1); return 0; }
        """, "b.c": """
            void func_00100040(int x, int colours) { int *p = (int *)colours; test_print(x * 100 + p[0] * 10 + p[3]); }
        """})
        self.assertEqual(out, ["714"])
        self.assertEqual(self.last_report["unprototyped_callers"], [])

    def test_an_initializer_of_a_union_whose_first_member_has_no_name(self):
        out = self.run_program({"a.c": """
            typedef union { struct { float x, y, z; }; float v[3]; } Vec3;
            static float sum(Vec3 *p) { return p->v[0] * 100.0f + p->y * 10.0f + p->v[2]; }
            int func_00100000(float a) { Vec3 p = {{a, 2.0f, 3.0f}}; return (int)sum(&p); }
            int test_main(void) { test_print(func_00100000(1.0f)); return 0; }
        """})
        self.assertEqual(out, ["123"])

    def test_params_from_declarations_listed_hand_floats_on(self):
        # hostgen.json "params_from_declarations" as a list: only the functions named. Up Your
        # Arsenal's random_vector (func_L01_00443B88) is matched as (out) and calls rand_range
        # with no arguments, which on the EE reads the range its callers left in $f12/$f13; the
        # port handed rand_range whatever the host's float registers held, and a broken crate's
        # pieces turned by a quaternion of any length grew without end. Listed, it takes its
        # callers' two floats and hands them on; the function not listed keeps its own C.
        files = {"a.c": """
            float func_00100000(float lo, float hi) { return lo * 10.0f + hi; }
        """, "b.c": """
            extern float func_00100000(void);
            void func_00100100(float *out) { *out = func_00100000(); }
            void func_00100140(float *out) { *out = func_00100000(); }
        """, "c.c": """
            extern void func_00100100(float *, float, float);
            extern void func_00100140(float *, float, float);
            int test_main(void) {
                float v = 0.0f, w = 0.0f;
                func_00100100(&v, 2.0f, 3.0f);
                func_00100140(&w, 2.0f, 3.0f);
                test_print((int)v);
                return 0;
            }
        """}
        out = self.run_program(files, config={"params_from_declarations": ["func_00100100"]})
        # The one not listed passes nothing there (its zero-arguments site is reached).
        self.assertEqual(out, ["reach", "func_00100140", "23"])
        self.assertIn("void func_00100100(gaddr out, float pass_1, float pass_2)", self.last_generated)
        self.assertNotIn("func_00100140(gaddr out, float", self.last_generated)

    def test_a_wrapper_hands_its_callers_arguments_to_a_hook(self):
        # Up Your Arsenal's multiplayer menu allocates through hooks (func_L39_004BEED8): the C is
        # `return hook();` with a prototyped `void *(*)(void)`, and the size its callers left in $a0
        # reaches the hook on the EE. Listed, the wrapper takes the parameters its callers declare
        # and the call through the pointer hands them on.
        files = {"a.c": """
            typedef void *(*Hook)(void);
            int func_00100000(int *old, int size) { return old[0] + size; }
            void *func_00100040(void) { return (*(Hook *)0x00200000)(); }
        """, "b.c": """
            extern void *func_00100040(int *old, int size);
            extern int func_00100000(int *old, int size);
            int test_main(void) {
                int *old = (int *)0x00200010;
                *(int *)0x00200000 = (int)func_00100000;
                old[0] = 40;
                test_print((int)func_00100040(old, 2));
                return 0;
            }
        """}
        out = self.run_program(files, config={"unpassed_registers": True,
                                              "params_from_declarations": ["func_00100040"]})
        self.assertEqual(out, ["42"])

    def test_a_user_of_a_derived_name_with_no_address_is_left_to_its_assembly(self):
        # rac2-decomp matched func_L00_003ABEC0 after the port's derived_names.json was written: its
        # call of ref_L00_003ABEC0_00 reached a stub that does nothing, and the Todano robot never
        # finished his walk. A definition that calls, takes or reads a derived name the table has no
        # address for (through a static helper too) runs its assembly instead (stubs, with no
        # assembly here), and the report and one warning name each. A name the table values stays C.
        import contextlib
        import io
        files = {"a.c": """
            extern void ref_00100100_00(int);
            extern void ref_00100140_00(int);
            extern int ref_00100180_00;
            static int helper(void) { return ref_00100180_00; }
            void func_00100100(int x) { ref_00100100_00(x + 1); }
            void func_00100140(int x) { ref_00100140_00(x); }
            int func_00100180(void) { return helper() + 1; }
            int func_001001C0(void) { void (*f)(int) = ref_00100140_00; return f != 0; }
            void func_00100200(int x) { ref_00100180_00 = x; }
            void func_V1_00100300(int x) { ref_00100140_00(x); }
            int test_main(void) { func_00100100(4); return 0; }
        """, "b.c": """
            void func_00100240(int x) { test_print(x); }
        """}
        table = {"values": {"ref_00100100_00": "0x00100240"}, "levels": {}, "unresolved": ["ref_00100180_00"]}
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            # The static helper is a stub no translated function calls (its one caller runs the assembly).
            out = self.run_program(files, config={"derived": {"table": "derived_names.json"}},
                                   extra_files={"derived_names.json": json.dumps(table)}, stubs=1)
        self.assertEqual(out, ["5"])
        self.assertEqual(list(self.last_report["stubbed"]), ["helper"])
        self.assertEqual(self.last_report["unresolved_derived"], {
            "func_00100140": ["ref_00100140_00"], "func_00100180": ["ref_00100180_00"],
            "func_001001C0": ["ref_00100140_00"], "func_00100200": ["ref_00100180_00"]})
        for sym in ("func_00100140", "func_00100180", "func_001001C0", "func_00100200"):
            self.assertNotRegex(self.last_generated, rf"\b{sym}\([^;{{]*\)\s*\{{")  # no definition
        self.assertIn("void func_00100100(", self.last_generated)
        # A function the program has no place for (another release's func_V1_ names) runs nowhere: left alone.
        self.assertIn("void func_V1_00100300(", self.last_generated)
        warning = err.getvalue()
        self.assertIn("derived_names.json is behind the decomp; regenerate it", warning)
        self.assertIn("func_00100140: ref_00100140_00", warning)
        self.assertIn("func_001001C0: ref_00100140_00", warning)
        # The names the table lists as unresolved (its build had no value for them) are said apart.
        self.assertIn("2 functions use names derived_names.json lists as unresolved", warning)
        self.assertIn("func_00100200: ref_00100180_00", warning)

    def test_globals_structs_and_pointer_arithmetic(self):
        out = self.run_program({"a.c": """
            typedef struct Node { struct Node *next; short id; char pad; float f; s64 big; int arr[3]; } Node;
            extern Node D_00200000[4];
            extern int D_00200100;
            int test_main(void) {
                Node *n = D_00200000;
                Node *last = &D_00200000[3];
                int i;
                for (i = 0; i < 4; i++) {
                    n[i].id = i * 10;
                    n[i].next = i < 3 ? &n[i + 1] : 0;
                    n[i].big = (s64)i << 40;
                }
                test_print(sizeof(Node));            /* the console's layout: big is 8-aligned, 40 in all */
                test_print(last - n);                /* pointer difference, in elements */
                test_print(n->next->next->id);
                test_print((int)(n[3].big >> 40));
                test_print(*(short *)((char *)D_00200000 + 40 * 2 + 4));  /* raw offset access */
                D_00200100 = (int)&D_00200000[1];
                test_print(D_00200100 - 0x200000);   /* addresses are the console's */
                n++;
                test_print(n->id);
                test_print(n[-1].id);
                return 0;
            }
        """})
        self.assertEqual(out, ["40", "3", "20", "3", "20", "40", "10", "0"])

    def test_locals_in_game_memory(self):
        out = self.run_program({"a.c": """
            void fill(int *p, int n) { int i; for (i = 0; i < n; i++) p[i] = i * i; }
            void set(float *f) { *f = 2.5f; }
            typedef struct { int a; int b[2]; } Pair;
            int sum(Pair *p) { return p->a + p->b[0] + p->b[1]; }
            int test_main(void) {
                int arr[5];
                float x = 1.0f;
                Pair pr;
                int total = 0;
                int i;
                fill(arr, 5);
                for (i = 0; i < 5; i++) total += arr[i];
                test_print(total);
                set(&x);
                test_print_float(x);
                pr.a = 1; pr.b[0] = 2; pr.b[1] = 3;
                test_print(sum(&pr));
                test_print(sum(&(Pair){4, {5, 6}}));
                return 0;
            }
        """})
        self.assertEqual(out, ["30", "2.500", "6", "15"])

    def test_a_local_left_unset_starts_at_zero(self):
        # Reading a local before any store is undefined in the host's C, and Clang -O2 removes the
        # code that does (replenish_hero_drones passed one to a call, and the loop that made the
        # drones was dropped). The console read whatever its register held; zero is defined.
        # Records and arrays live in the game's stack frame, where an unset read is a plain load.
        out = self.run_program({"a.c": """
            static int pick(int q, int hit, int miss) { if (q) return hit; return miss; }
            int test_main(void) {
                int q;
                float f;
                test_print(pick(q, 1, 2));
                test_print((int)f);
                return 0;
            }
        """})
        self.assertEqual(out, ["2", "0"])
        self.assertIn("int q = 0;", self.last_generated)
        self.assertIn("float f = 0;", self.last_generated)

    def test_a_local_vector_or_matrix_starts_on_a_quadword(self):
        out = self.run_program({"a.c": """
            typedef float Vec[4] __attribute__((aligned(16)));
            typedef struct { float f[4]; } Quad __attribute__((aligned(16)));
            struct Holder { char c; Quad q; };
            static void copy(Quad* to, Quad* from) { *to = *from; }
            int test_main(void) {
                char pad4[9];
                Quad qa, qb;
                struct Holder h;
                pad4[0] = 4;
                qa.f[0] = 5.0f;
                copy(&qb, &qa);
                test_print((int)((unsigned long)&qa & 15));
                test_print((int)((char*)&h.q - (char*)&h));
                test_print((int)qb.f[0] + pad4[0] - 4);
                char pad[3];
                float v[4];
                char pad2[5];
                float m[4][4];
                char pad3[7];
                Vec t;
                pad[0] = 1; pad2[0] = 2; pad3[0] = 3; v[0] = 1.0f; m[0][0] = 2.0f; t[0] = 3.0f;
                test_print((int)((unsigned long)&v[0] & 15));
                test_print((int)((unsigned long)&m[0][0] & 15));
                test_print((int)((unsigned long)&t[0] & 15));
                return pad[0] - 1 + pad2[0] - 2 + pad3[0] - 3;
            }
        """})
        self.assertEqual(out, ["0", "16", "5", "0", "0", "0"])

    def test_a_three_float_local_has_a_quadword_slot(self):
        # The console's compiler gives an array or record with no machine mode of its own a
        # slot of whole quadwords; the game copies 16-byte points into `float v[3]`, and the
        # fourth word must not land in the next local (Umbris's moby 1142: a path index
        # became a segment length's bits, and the next lookup read far outside the path).
        out = self.run_program({"a.c": """
            typedef struct { float x, y, z; } P3;
            static void put4(float *to) { to[0] = 1.0f; to[1] = 2.0f; to[2] = 3.0f; to[3] = 7.5f; }
            static void set(int *to, int n) { *to = n; }
            int test_main(void) {
                float v[3];
                int i;
                P3 p;
                int j;
                short pair[2];
                int k;
                set(&i, 5); set(&j, 6); set(&k, 8);
                put4(v);
                put4(&p.x);
                pair[0] = 1; pair[1] = 2;
                test_print(i);
                test_print(j);
                test_print(k + pair[0] + pair[1] - 3);
                test_print((int)((unsigned long)&v[0] & 15));
                test_print((int)((unsigned long)&p & 15));
                test_print((int)v[2] + (int)p.z);
                return 0;
            }
        """})
        self.assertEqual(out, ["5", "6", "8", "0", "0", "6"])

    def test_a_bare_return_in_a_function_with_a_result(self):
        # Matching C keeps the original's `return;` in an int (or pointer) function: old GCC took
        # it, and today's Clang refuses to compile it. The translation returns zero.
        out = self.run_program({"bare.c": """
            int early(int x) {
                if (x < 0) {
                    return;
                }
                return x * 2;
            }
            char *nothing(int x) {
                if (x) {
                    return;
                }
                return 0;
            }
            int test_main(void) {
                test_print(early(4));
                test_print(early(-1));
                test_print(nothing(1) == 0);
                return 0;
            }
        """})
        self.assertEqual(out, ["8", "0", "1"])

    def test_a_call_short_of_arguments_is_reported(self):
        # The caller has no argument of its own for the callee's second: the register held
        # whatever the caller left there, so the call is filled with 0 and listed.
        out = self.run_program({
            "callee.c": """
                int two(int a, int b) { return a + b; }
            """,
            "caller.c": """
                extern int two(int);
                int test_main(void) { test_print(two(5)); test_print(two(6)); return 0; }
            """,
        })
        # Each call counts in a site of its own (OPENRAC_REACH): its first call registers it.
        self.assertEqual(out, ["reach", "test_main", "5", "reach", "test_main", "6"])
        self.assertEqual(self.last_report["arguments_filled_with_zero"],
                         {"test_main": ["two argument 2", "two argument 2"]})
        self.assertEqual(self.last_generated.count("openrac_reach_site site_"), 2)

    def test_calls_follow_the_definition(self):
        # The caller declares the callee with its float and integer arguments
        # swapped, and with one argument fewer: on the EE that call still
        # works (floats and integers travel in separate registers; the
        # missing one is the caller's own, still in its register).
        out = self.run_program({
            "callee.c": """
                int mix(int a, float b, int c) { test_print(a); test_print_float(b); return c; }
            """,
            "caller.c": """
                extern int mix(float, int);
                int test_main(void) { return run(7); }
                int run(int unused) { test_print(mix(1.5f, 3)); return 0; }
            """,
        })
        self.assertEqual(out, ["reach", "run", "3", "1.500", "0"])

    def test_a_call_through_a_cast_of_a_function_follows_the_definition(self):
        # The decompilation casts a function to another order of its float and integer
        # parameters to get the retail argument setup (partupd_00280428.c). On the EE that is
        # the function's own call; on the host it goes through the definition's type, with
        # each kind's arguments in order: Windows x64 gives arguments slots by position, and
        # the cast's type put the integer where the callee reads its second float.
        out = self.run_program({
            "callee.c": """
                void func_00110000(int *out, int n, float a, float b) { *out = n * 100 + (int)a * 10 + (int)b; }
            """,
            "caller.c": """
                extern void func_00110000(int *, int, float, float);
                int test_main(void) {
                    int r;
                    ((void (*)(int *, float, float, int))func_00110000)(&r, 3.0f, 4.0f, 2);
                    test_print(r);
                    return 0;
                }
            """,
        })
        self.assertEqual(out, ["234"])
        self.assertIn("GFN(void (*)(gaddr, int, float, float), ", self.last_generated)
        self.assertNotIn("GFN(void (*)(gaddr, float, float, int), ", self.last_generated)

    def test_a_cast_to_an_int_result_keeps_the_64_bits(self):
        # rac1's smoke and fire emitter draw calls GetEffectTex as `((int (*)(int))f)(i)` and stores
        # the result in a u64 (a fakematch): the EE's register holds the TEX0's 64 bits, and the
        # sd stores them all. Through the cast's type, the upper word was the lower one's sign.
        out = self.run_program({
            "callee.c": """
                long long func_00110000(int i) { return (long long)i << 40 | 0x80000000ll; }
            """,
            "caller.c": """
                extern long long func_00110000(int);
                int test_main(void) {
                    unsigned long long t = ((int (*)(int))func_00110000)(3);
                    test_print((int)(t >> 32));
                    return 0;
                }
            """,
        })
        self.assertEqual(out, ["768"])
        self.assertIn("GFN(long long (*)(int), ", self.last_generated)

    def test_a_cast_to_an_int_parameter_passes_a_64_bit_value_whole(self):
        # Going Commando's spinning reticle (func_002729A0) casts func_0027E4A8 to take its TEX0 as
        # an s32, and passes a variable holding GetTexture's 64 bits: the EE's register carries
        # them all. Through the cast's type the callee's `long long` read the upper half from
        # whatever the host's register held (zero on Linux: the ring's texture lost TH and CBP).
        out = self.run_program({
            "callee.c": """
                long long func_00120000(int i) { return (long long)i << 33 | 0x80000000ll; }
                void func_00110000(int n, long long tex0, long long z, int *out) {
                    *out = (int)(tex0 >> 32) * 100 + (int)(z >> 32) + n;
                }
            """,
            "caller.c": """
                extern int func_00120000(int);
                extern void func_00110000(int, int, int, int *);
                int test_main(void) {
                    int r;
                    int t = func_00120000(3);
                    ((void (*)(int, int, int, int *))func_00110000)(1, t, -5, &r);
                    test_print(r);
                    return 0;
                }
            """,
        }, config={"returns_64": ["func_00120000"]})
        self.assertEqual(out, ["600"])
        self.assertIn("GFN(void (*)(int, long long, long long, gaddr), ", self.last_generated)

    def test_a_cast_to_fewer_arguments_passes_the_callers_own(self):
        # rac3's text code casts a width function to take only its float (`((s32 (*)(f32))f)(1.0f)`):
        # the integers stay what the caller's registers held. Through the definition's type, as a
        # direct call: on Windows x64 the cast's float would land where the callee reads a pointer.
        out = self.run_program({
            "callee.c": """
                int func_00110000(int *p, int n, float x) { return n * 10 + (int)x; }
            """,
            "caller.c": """
                extern int func_00110000(int *, int, float);
                int func_00120000(int *p, int n) { return ((int (*)(float))func_00110000)(2.0f); }
                int test_main(void) {
                    test_print(func_00120000(0, 5));
                    return 0;
                }
            """,
        })
        self.assertEqual(out, ["52"])
        self.assertIn("GFN(int (*)(gaddr, int, float), ", self.last_generated)

    def test_a_callee_typedef_the_caller_does_not_know(self):
        # The callee's file names its float and its pointer by typedefs the caller's file does
        # not have: the call still passes the float in a float register and the pointer in an
        # integer one, and the float result comes back.
        out = self.run_program({
            "callee.c": """
                typedef float real_t;
                typedef int word_t;
                real_t half(word_t *p, word_t n, real_t x) { test_print(*p + n); return x * 0.5f; }
            """,
            "caller.c": """
                extern float half(void *p, void *n, float x);
                int test_main(void) { int v = 40; test_print_float(half(&v, (void *)2, 3.0f)); return 0; }
            """,
        })
        self.assertEqual(out, ["42", "1.500"])

    def test_the_ports_own_function_replaces_another_spelling_of_its_place(self):
        # The decompilation has C for 0x00100100 under one spelling; the port's own function
        # (host_functions) names the same place another way. Calls by either name, and through the
        # address, reach the port's.
        out = self.run_program({
            "a.c": """
                int FUN_00100100(void) { return 1; }
                extern int func_00100100(void);
                int test_main(void) {
                    int (*p)(void) = (int (*)(void))0x00100100;
                    test_print(FUN_00100100());
                    test_print(p());
                    return 0;
                }
            """,
        }, config={"host_functions": HOST_FUNCTIONS + ["func_00100100"],
                   "names": {"code": [r"^func_(?P<addr>[0-9A-Fa-f]{8})$", r"^FUN_(?P<addr>[0-9A-Fa-f]{8})$"]}},
           host_c="int func_00100100(void) { return 2; }")
        self.assertEqual(out, ["2", "2"])

    def test_a_long_long_copy_of_the_games_compiler_moves_a_quadword(self):
        # SN's GCC 2.95.3 has a 128-bit long long (hostgen.json "long_long_128"): rac1's CannonUpdate
        # clears and copies vectors through `*(long long *)v` (por + sq, lq + sq), all four words.
        # Without the setting long long is Clang's 64 bits, and only x and y move.
        files = {"a.c": """
            int test_main(void) {
                float v[4];
                float w[4];
                v[0] = 1.0f; v[1] = 2.0f; v[2] = 3.0f; v[3] = 4.0f;
                w[0] = w[1] = w[2] = w[3] = 0.0f;
                *(long long *)w = *(long long *)v;
                test_print((int)(w[0] + w[1] + w[2] + w[3]));
                *(long long *)v = 0;
                test_print((int)(v[0] + v[1] + v[2] + v[3]));
                return 0;
            }
        """}
        self.assertEqual(self.run_program(files, config={"long_long_128": {"except_compilers": []}}), ["10", "0"])
        self.assertEqual(self.run_program(files), ["3", "7"])

    def test_a_128_bit_copy_ignores_the_address_low_bits(self):
        # lq and sq drop the address's low four bits. Up Your Arsenal's func_L09_003CE7A0 copies its
        # object's position (+ 0x10) from + 0x18; the host's aligned load stopped the game there.
        out = self.run_program({"a.c": """
            typedef int TI __attribute__((mode(TI)));
            typedef unsigned char u8;
            void copy(u8 *to, u8 *from) { *(TI *)(to + 0x14) = *(TI *)(from + 0x8); }
            int test_main(void) {
                int *words = (int *)0x200000;
                int i;
                for (i = 0; i < 12; i++) { words[i] = i < 4 ? i + 1 : 0; }
                copy((u8 *)words, (u8 *)words);
                for (i = 0; i < 12; i++) { test_print(words[i]); }
                return 0;
            }
        """})
        self.assertEqual(out, ["1", "2", "3", "4", "1", "2", "3", "4", "0", "0", "0", "0"])

    def test_pass_through(self):
        out = self.run_program({
            "callee.c": "int two(int a, int b) { return a * 10 + b; }",
            "caller.c": """
                extern int two(int);
                int wrap(int x, int y) { return two(x); }
                int test_main(void) { test_print(wrap(4, 2)); return 0; }
            """,
        })
        self.assertEqual(out, ["42"])

    def test_a_result_passes_through_a_definition_that_ends_in_a_call(self):
        # Matched as returning nothing, the wrappers still leave their last call's result in
        # the register, and their callers (which declare them with a result) read it: through
        # two of them here, a float and an integer, with an early return that leaves nothing.
        out = self.run_program({
            "callee.c": """
                float height(void *p, int flags, float r) { return (float)flags + r; }
                int count(int n) { return n + 1; }
                void ground(void *p) { height(p, 0x20, 0.5f); }
                void ground2(void *p) { ground(p); }
                void counted(int n) { if (n < 0) return; count(n); }
            """,
            "caller.c": """
                extern float ground2_f(void *) __asm__("ground2");
                extern int counted_i(int) __asm__("counted");
                int test_main(void) {
                    test_print_float(ground2_f(0));
                    test_print(counted_i(4));
                    test_print(counted_i(-1));
                    return 0;
                }
            """,
        })
        self.assertEqual(out, ["32.500", "5", "0"])

    def test_pass_through_of_a_record_parameter(self):
        # The callee is defined with three parameters and called with two: the
        # third register still held the caller's own third argument, a record.
        out = self.run_program({
            "callee.c": """
                typedef struct { int a; int b; } Pair;
                int three(int *x, int *y, int z) { return *x + *y + (z != 0); }
            """,
            "caller.c": """
                typedef struct { int a; int b; } Pair;
                extern int three(int *, int *);
                int use(int *x, int *y, Pair p) { return three(x, y) + p.b; }
                int test_main(void) {
                    int u = 1, v = 2;
                    Pair p = {5, 7};
                    test_print(use(&u, &v, p));
                    return 0;
                }
            """,
        })
        self.assertEqual(out, ["11"])

    def test_a_record_passed_where_a_pointer_is_taken(self):
        # The EE passes a record of more than eight bytes as the address of a copy, and a
        # smaller one in the register (PAL Yeedil's trooper_init_spawned, Going Commando).
        out = self.run_program({
            "callee.c": """
                int sum3(int *words) { words[0] = 0; return words[1] + words[2]; }
                int low(int bits) { return bits; }
            """,
            "caller.c": """
                typedef struct { int a; int b; int c; } Three;
                typedef struct { int a; int b; } Two;
                extern int sum3(Three);
                extern int low(Two);
                int test_main(void) {
                    Three t = {1, 20, 300};
                    Two w = {42, 7};
                    test_print(sum3(t));
                    test_print(t.a);
                    test_print(low(w));
                    return 0;
                }
            """,
        })
        self.assertEqual(out, ["320", "1", "42"])

    def test_a_definition_that_takes_a_record_gets_its_address(self):
        # hostgen.json "records_by_address": rac3's func_L05_00328E98 takes two vectors, which its callers in the
        # disc's code pass as pointers. Its writes to them stay its own, and a small record stays a value.
        files = {
            "callee.c": """
                typedef struct { float v[4]; } Vec4;
                typedef struct { int a; int b; } Two;
                int func_00100100(Vec4 a, int n, Vec4 b) {
                    Vec4 *p = &a;
                    a.v[0] = a.v[0] + b.v[3];
                    return (int)p->v[0] * n;
                }
                int func_00100200(Two t) { return t.a + t.b; }
            """,
            "caller.c": """
                typedef struct { float x, y, z, w; } Vector;
                typedef struct { int a; int b; } Two;
                extern int func_00100100(Vector, int, Vector);
                int test_main(void) {
                    Vector a = {1.0f, 2.0f, 3.0f, 4.0f};
                    Two t = {40, 2};
                    int (*through)(Vector *, int, Vector *) = (int (*)(Vector *, int, Vector *))func_00100100;
                    test_print(func_00100100(a, 10, a));
                    test_print((int)a.x);
                    int (*by_value)(Vector, int, Vector) = func_00100100;
                    test_print(through(&a, 3, &a));
                    test_print((int)a.x);
                    test_print(by_value(a, 2, a));
                    test_print((int)a.x);
                    test_print(t.a + t.b);
                    return 0;
                }
            """,
        }
        out = self.run_program(files, config={"records_by_address": True})
        self.assertEqual(out, ["50", "1", "15", "1", "10", "1", "42"])
        self.assertRegex(self.last_generated, r"int func_00100100\(gaddr a, int n, gaddr b\)")
        self.assertRegex(self.last_generated, r"int func_00100200\(Two t\)")

    def test_a_small_record_is_in_a_register(self):
        # hostgen.json "records_in_registers": Size Matters' levels pass colours and flags in a register, and return
        # them in one. The other unit's record has the same bytes under other names; a call through an address, one
        # that reads the bits as a number and one with a number in the record's place all reach the same function. A
        # result of up to sixteen bytes is in two registers. The callers' unit is read before the definitions'.
        files = {
            "the_callee.c": """
                typedef struct { unsigned char r, g, b, a; } Colour;
                typedef struct { int low; short high; } Flags;
                typedef struct { float x; } Alone;
                Flags func_00100100(int n, Colour c) {
                    Flags f = {0, 0};
                    unsigned char *second = &c.g;
                    *second += 1;
                    f.low = c.r + c.g * 10 + n;
                    f.high = c.a;
                    return f;
                }
                int func_00100200(Alone one) { return (int)one.x; }
                typedef struct { float now, most; } Health;
                Health func_00100300(void) { Health h = {2.5f, 80.0f}; return h; }
                typedef struct { int x, y, w, h; } Rect;
                Rect func_00100400(int n) { Rect r = {1, 2, 3, 4}; r.w += n; return r; }
            """,
            "caller.c": """
                typedef struct { unsigned char byte[4]; } Bytes;
                typedef struct { int a; short b; } Two;
                typedef struct { int bits, more; } Pair;
                typedef struct { int a, b, c, d; } Four;
                extern Two func_00100100(int, Bytes);
                extern Pair func_00100300(void);
                extern Four func_00100400(int);
                extern long long as_number(int, unsigned int) __asm__("func_00100100");
                int test_main(void) {
                    Bytes c = {{1, 2, 3, 200}};
                    Two (*through)(int, Bytes) = func_00100100;
                    Two t = func_00100100(100, c);
                    test_print(t.a); test_print(t.b);
                    test_print(c.byte[1]);
                    test_print(through(0, c).a);
                    test_print((int)as_number(0, 0x05000102u));
                    test_print((int)(as_number(0, 0x05000102u) >> 32));
                    test_print(func_00100300().more == 0x42A00000);
                    Four (*rect)(int) = func_00100400;
                    test_print(func_00100400(10).c); test_print(rect(20).c); test_print(rect(0).d);
                    return 0;
                }
            """,
        }
        out = self.run_program(files, config={"records_in_registers": True})
        self.assertEqual(out, ["131", "200", "2", "31", "22", "5", "1", "13", "23", "4"])
        self.assertRegex(self.last_generated, r"unsigned long long func_00100100\(int n, unsigned long long c_bits_\)")
        self.assertRegex(self.last_generated, r"int func_00100200\(Alone one\)")

    def test_the_ports_own_c_for_functions_no_file_has(self):
        # hostgen.json "own_units": rac3's func_L03_003FFC60 is a name tables/split_places.tsv gives, and
        # func_0012FE98 one its callers only declare.
        out = self.run_program(
            {"boot/a.c": """
                extern int func_00100200(int);
                extern int func_00100300(int);
                extern int func_00100500(int);
                int func_00100100(int a) { return a + 1; }
                int test_main(void) { test_print(func_00100200(1)); test_print(func_00100300(1)); test_print(func_00100500(1)); return 0; }
            """, "boot/b.c": "extern int func_00100700(int);\nint func_00100600(int a) { return func_00100700(a) + 4; }\n"},
            config={"own_units": "hand/units.tsv", "sources": ["src/boot"]},
            extra_files={"hand/units.tsv": "# name\tfile\n"
                         "func_00100200\textern int func_00100100(int); int func_00100200(int a) { return func_00100100(a) * 2; }\n"
                         "func_00100300\ttwo.c\nfunc_00100400\ttwo.c\nfunc_00100500\tsame.c\n",
                         "hand/same.c": '#define func_00100600 func_00100500\n#define func_00100700 func_00100100\n#include "../b.c"\n',
                         "hand/two.c": '#include "common.h"\nint func_00100300(int a) { return a - 1; }\n'
                                       "int func_00100400(int a) { return a; }\n"})
        self.assertEqual(out, ["4", "0", "6"])

    def test_a_double_in_an_integer_register_keeps_its_bits(self):
        # The C declares functions of doubles with integers and pointers (rac2's func_L14_0042D018): the EE has a
        # double in an integer register, so its bits go on as they are, also through a 32-bit local.
        out = self.run_program({"a.c": """
            double widen(float x) { return x; }
            double times(double a, double b) { return a * b; }
            float narrow(double x) { return (float)x; }
        """, "b.c": """
            extern void *widen(float);
            extern int widen_int(float) __asm__("widen");
            extern void *times(void *, long long);
            extern int times_int(void *, int) __asm__("times");
            extern float narrow(int);
            extern float narrow_wide(long long) __asm__("narrow");
            int test_main(void) {
                void *held = widen(1.5f);
                long long result = (long long)times(held, 0x4000000000000000LL);
                int next = times_int(times(held, result), widen_int(2.0f));
                test_print((int)(narrow_wide(result) * 10.0f));
                test_print((int)(narrow(next) * 10.0f));
                return 0;
            }
        """})
        self.assertEqual(out, ["30", "90"])

    def test_a_32_bit_argument_to_a_64_bit_parameter_is_sign_extended(self):
        # The call site declares 32 bits, the definition takes 64: the EE's register held the value
        # sign-extended (FontPrintWindow's colour, a void * there, FontPrint's u64). The result of a
        # "returns_64" function keeps all its bits, as the register does.
        out = self.run_program({"a.c": """
            void callee(unsigned long long x) { test_print((int)(x >> 32)); test_print((int)(x & 0xFFFF)); }
            unsigned long long tex(int i) { return ((unsigned long long)i << 32) | 0x8000ABCDu; }
        """, "b.c": """
            extern void callee(unsigned int x);
            extern void callee_too(void *x) __asm__("callee");
            extern void callee_int(int x) __asm__("callee");
            extern int tex(int i);
            int test_main(void) {
                unsigned int table[2];
                table[0] = 0x80001234u;
                table[1] = 0x00005678u;
                callee(table[0]);
                callee(table[1]);
                callee_too((void *)0x80009ABCu);
                callee_int(tex(3));
                return 0;
            }
        """}, config={"returns_64": ["tex"]})
        self.assertEqual(out, ["-1", "4660", "0", "22136", "-1", "39612", "3", "43981"])

    def test_a_parameter_only_passed_on_to_64_bits_is_64_bit(self):
        # FontPrintCenter's `int c` is FontPrint's u64 colour: the EE passes the register on with all its bits,
        # so the parameter is 64-bit here, and each caller converts its own value (an int sign-extended).
        out = self.run_program({"a.c": """
            void callee(int y, unsigned long long x) { test_print((int)(x >> 32)); test_print((int)(x & 0xFFFF)); }
        """, "b.c": """
            extern void callee(void *y, void *x);
            int middle(int y, int c) { callee((void *)y, (void *)c); return y; }
            int outer(int c) { return middle(1, c); }
            int test_main(void) {
                int colour = (int)0x80001234u;
                middle(2, colour);
                outer(colour);
                middle(3, 0x5678);
                return 0;
            }
        """})
        self.assertEqual(out, ["-1", "4660", "-1", "4660", "0", "22136"])
        self.assertIn("middle: parameter 2 (unsigned long long)", self.last_report["params_widened"])

    def test_a_byte_parameter_passed_on_to_64_bits_stays_a_byte(self):
        # rac1's spawn_glow_particle takes each colour as a byte, and starts with andi 255 for it.
        out = self.run_program({"a.c": """
            void callee(unsigned long long x) { test_print((int)(x >> 8)); test_print((int)(x & 0xFF)); }
        """, "b.c": """
            extern void callee(unsigned long long x);
            void middle(unsigned char c) { callee(c); }
        """, "c.c": """
            extern void middle(int c);
            int test_main(void) { middle(0x4A9); return 0; }
        """})
        self.assertEqual(out, ["0", "169"])

    def test_a_widened_parameter_is_whole_in_64_bit_casts_and_its_low_half_in_arithmetic(self):
        # DrawFramedText's `s32 color` (rac1): `(s32)color >> 24` is a sra of the register's low half,
        # `(s64)color & ...` an and of the whole register, and the colour is passed on to a u64 as well; its
        # caller hands it a colour that is zero-extended in the register (FastTweenColor's).
        out = self.run_program({"a.c": """
            void callee(int y, unsigned long long x) { test_print((int)(x >> 32)); test_print((int)(x >> 16)); }
            unsigned long long tween(int c) { return (unsigned int)c; }
        """, "b.c": """
            extern void callee(int y, unsigned long long x);
            extern int tween(int c);
            void framed(int y, int c) {
                int alpha = (int)c >> 24;
                test_print(alpha);
                test_print(c + 1);
                callee(y, (long long)c & (long long)(int)0xFF000000);
                callee(y, c);
            }
            int test_main(void) {
                int zero_extended = tween((int)0x80001234u);
                framed(1, zero_extended);
                framed(2, (int)0x80001234u);
                return 0;
            }
        """}, config={"returns_64": ["tween"]})
        self.assertEqual(out, ["-128", "-2147478987", "0", "32768", "0", "32768",
                               "-128", "-2147478987", "-1", "-32768", "-1", "-32768"])
        self.assertIn("unsigned long long c", self.last_generated)

    def test_a_returns_64_result_returned_as_it_is_is_64_bit_and_constants_beside_it_are_sign_extended(self):
        # Pause_GetFadeColor (rac1) is an int that returns FastTweenColor's colour, zero-extended in the EE's result
        # register: its callers keep all 64 bits (Pause_DrawDescriptionBox hands them on to FontPrintWindow's u64). A
        # local that receives such a colour and, on another path, a constant (DrawMenuItemList's `color =
        # 0x80FFA888`) holds the constant sign-extended, as lui/ori leave it; so does a widened result's other return
        # value.
        out = self.run_program({"a.c": """
            void callee(unsigned long long x) { test_print((int)(x >> 32)); test_print((int)(x & 0xFFFF)); }
            unsigned long long tween(int c) { return (unsigned int)c; }
        """, "b.c": """
            extern void callee(int x);
            extern int tween(int c);
            int fade(int c) { return tween(c); }
            int fade_or(int c) { if (c == 0) { return 0x80009ABCu; } return fade(c); }
            void pick(int sel, int c) {
                int color;
                if (sel) {
                    color = 0x80005678u;
                } else {
                    color = fade(c);
                }
                callee(color);
            }
            int test_main(void) {
                pick(0, (int)0x80001234u);
                pick(1, 0);
                callee(fade_or((int)0x80001234u));
                callee(fade_or(0));
                return 0;
            }
        """}, config={"returns_64": ["tween"]})
        self.assertEqual(out, ["0", "4660", "-1", "22136", "0", "4660", "-1", "39612"])
        self.assertEqual(self.last_report["results_widened"], ["fade", "fade_or"])

    def test_an_unsigned_value_beside_a_returns_64_result_in_a_local_is_sign_extended(self):
        # RibbonTrailDraw (rac1 func_L10_002DBA50) keeps FastTweenColor's colour in an unsigned int local, which
        # hostgen keeps 64-bit, and on another path stores `(color & 0xFFFFFF) + (a << 24)` there: addu leaves the sum
        # sign-extended in the register, where C's conversion of an unsigned int to 64 bits zero-extends it.
        out = self.run_program({"a.c": """
            void callee(unsigned long long x) { test_print((int)(x >> 32)); test_print((int)(x & 0xFFFF)); }
            unsigned long long tween(int c) { return (unsigned int)c; }
        """, "b.c": """
            extern void callee(unsigned int x);
            extern unsigned int tween(int c);
            void trail(int sel, int c) {
                unsigned int color;
                color = tween(c);
                if (sel) {
                    color = (color & 0xFFFFFF) + ((unsigned int)sel << 31);
                }
                callee(color);
            }
            int test_main(void) {
                trail(0, (int)0x80001234u);
                trail(1, 0x1234);
                return 0;
            }
        """}, config={"returns_64": ["tween"]})
        self.assertEqual(out, ["0", "4660", "-1", "4660"])

    def test_a_spilled_local_keeps_a_returns_64_result_sign_extended(self):
        # The freeze screen (rac1 func_001FBE80) keeps three FastTweenColor colours: two in saved registers, whole,
        # and one in a stack slot (sw after the call, lw before its use), sign-extended from its low half. hostgen.json
        # "spilled_locals" names that one.
        out = self.run_program({"a.c": """
            void callee(unsigned long long x) { test_print((int)(x >> 32)); test_print((int)(x & 0xFFFF)); }
            unsigned long long tween(int c) { return (unsigned int)c; }
        """, "b.c": """
            extern void callee(int x);
            extern int tween(int c);
            void colours(int c) {
                int c1 = 0x10;
                int c2 = 0x20;
                if (c != 0) {
                    c1 = tween(c);
                    c2 = tween(c);
                }
                callee(c1);
                callee(c2);
            }
            int test_main(void) {
                colours((int)0x80001234u);
                return 0;
            }
        """}, config={"returns_64": ["tween"], "spilled_locals": {"colours": ["c1"]}})
        self.assertEqual(out, ["-1", "4660", "0", "4660"])

    def test_va_list_passed_as_a_pointer_becomes_a_stub(self):
        # The console's C passes a va_list where a pointer is declared (and the
        # other way round); the host cannot, so the caller becomes a stub and the
        # program still builds.
        self.run_program({"a.c": """
            #include <stdarg.h>
            int vcount(int n, va_list ap) { return n; }
            extern int vcount_p(int n, void *ap) __asm__("vcount");
            int wrap(int n, void *ap) { return vcount_p(n, ap); }
            int test_main(void) { test_print(vcount(3, 0)); return 0; }
        """}, stubs=1)
        self.assertIn("a va_list passed as a game pointer, or the other way round",
                      self.last_report["stubbed"].values())

    def test_a_va_list_written_as_a_void_pointer_is_a_game_pointer(self):
        # Newlib's print functions in Size Matters: `typedef void *va_list;`, and vsprintf declared with no label.
        out = self.run_program({"a.c": """
            typedef void *va_list;
            int vsprintf(char *to, const char *format, va_list ap) { return ((int *)ap)[0] + ((int *)ap)[2]; }
            extern long D_00200000[2];
            int test_main(void) {
                D_00200000[0] = 4; D_00200000[1] = 5;
                test_print(vsprintf((char *)0, (const char *)0, (void *)D_00200000));
                return 0;
            }
        """})
        self.assertEqual(out, ["9"])

    def test_a_files_own_va_list_is_a_game_pointer(self):
        # rac1's vfprintf.c declares typedef char *va_list itself and walks the console's
        # argument area, eight bytes a slot; the caller passes it as a pointer.
        out = self.run_program({"a.c": """
            typedef char *va_list;
            int vsum(int n, va_list ap) {
                int s = 0;
                while (n--) s += (*(int *)((ap += 8) - 8));
                return s;
            }
            extern int vsum_p(int n, void *ap) __asm__("vsum");
            int wrap(int n, void *ap) { return vsum_p(n, ap); }
            extern long D_00200000[3];
            int test_main(void) {
                D_00200000[0] = 4; D_00200000[1] = 5; D_00200000[2] = 6;
                test_print(wrap(3, D_00200000));
                return 0;
            }
        """})
        self.assertEqual(out, ["15"])

    def test_a_va_list_a_file_is_given_is_the_consoles(self):
        # Up Your Arsenal's vfscanf (func_00124EC8) has the compiler's va_list and starts none: what its
        # callers pass is the console's argument area.
        out = self.run_program({"a.c": """
            typedef __builtin_va_list va_list_124EC8;
            int put(int n, va_list_124EC8 ap) {
                *__builtin_va_arg(ap, short *) = 7;
                while (n--) *(__builtin_va_arg(ap, void **)) = (void *)n;
                return __builtin_va_arg(ap, int);
            }
        """, "b.c": """
            extern int put(int n, char *ap);
            extern long D_00200000[4];
            extern short D_00200040;
            extern int D_00200050[2];
            int test_main(void) {
                D_00200000[0] = (int)&D_00200040; D_00200000[1] = (int)&D_00200050[0];
                D_00200000[2] = (int)&D_00200050[1]; D_00200000[3] = 5;
                test_print(put(2, (char *)D_00200000));
                test_print(D_00200040); test_print(D_00200050[0]); test_print(D_00200050[1]);
                return 0;
            }
        """})
        self.assertEqual(out, ["5", "7", "1", "0"])

    def test_the_argument_save_area_is_forwarded(self):
        # Going Commando's text popups (func_L01_00324550) and its GIF packet helper
        # (func_L08_00389B68): a variadic function passes `__builtin_next_arg(last) - N` on, the
        # register save area where GCC for the EE spills the unnamed argument registers as
        # doublewords, and the callee walks it eight bytes a slot. A 32-bit value is sign-extended,
        # a 64-bit one is whole, and the registers the call leaves unset read as zero.
        out = self.run_program({"a.c": """
            int walk(int *p) {
                int s = 0;
                while (p[0] != -1) { s = s * 10 + p[0]; p += 2; }
                return s;
            }
            int show(int id, ...) {
                return id * 1000 + walk((int *)((char *)__builtin_next_arg(id) - 0x38));
            }
            void words(int a, int b, ...) {
                u32 *p = (u32 *)((char *)__builtin_next_arg(b) - 0x30);
                int i;
                for (i = 0; i < 12; i++) test_print((int)p[i]);
            }
            int test_main(void) {
                test_print(show(4, 1, 2, 3, -1));
                test_print(show(5, -1));
                words(0, 0, 7, (u64)0x8000000044ULL, (short)-2, (u32)0x80000000u);
                return 0;
            }
        """})
        self.assertEqual(out, ["4123", "5000", "7", "0", "68", "128", "-2", "-1",
                               str(-0x80000000), "-1", "0", "0", "0", "0"])

    def test_the_consoles_va_start_counts_the_named_arguments_registers(self):
        # Up Your Arsenal's multiplayer libraries spell va_start out: `__builtin_args_info(2)` is how many of the
        # eight argument registers the named parameters take, a float one none.
        out = self.run_program({"a.c": """
            int two(int a, int b, ...) { return __builtin_args_info(2); }
            int one(float a, int b, ...) { return __builtin_args_info(2); }
            int test_main(void) {
                test_print(two(1, 2, 3));
                test_print(one(1.0f, 2, 3));
                return 0;
            }
        """})
        self.assertEqual(out, ["2", "1"])

    def test_a_variadic_function_called_through_its_address_goes_by_its_thunk(self):
        # hostgen.json "variadic_thunks": the call through a code address (openrac_guest_call_regs)
        # reaches a variadic function by its thunk on every platform, so its unnamed arguments travel
        # where the platform's variadic calls put them (Apple's arm64: on the stack; the cast handed
        # them on in registers, and Up Your Arsenal's sprintf printed the stack's leftovers).
        files = {"a.c": """
            int func_00100000(int n, ...) { return n; }
            int test_main(void) {
                test_print(((int (*)(int, ...))0x00100000)(3, 4, 5));
                return 0;
            }
        """}
        out = self.run_program(files, config={"variadic_thunks": True})
        self.assertEqual(out, ["3"])
        self.assertIn("k_variadic_thunks", self.last_functions_c)
        self.assertIn("    openrac_guest_register_thunks(k_variadic_thunks,", self.last_functions_c)

    def test_a_local_of_an_unnamed_enum(self):
        # newlib's _vfprintf_r: enum { OCT, DEC, HEX } base; an int, its constants usable.
        out = self.run_program({"a.c": """
            int pick(int c) {
                enum { OCT, DEC, HEX } base;
                base = c == 'x' ? HEX : c == 'o' ? OCT : DEC;
                return base == HEX ? 16 : base == OCT ? 8 : 10;
            }
            int test_main(void) { test_print(pick('x')); test_print(pick('d')); return 0; }
        """})
        self.assertEqual(out, ["16", "10"])

    def test_two_functions_with_the_same_local_enum(self):
        # The NTSC decomp declares `enum { JUMP = 7 };` inside several functions; hoisted to file
        # scope the constant is written once, and one that differs keeps the function's own name.
        out = self.run_program({"a.c": """
            int one(int c) { enum { JUMP = 7, STAY = 1 }; return c == JUMP ? STAY : JUMP; }
            int two(int c) { enum { JUMP = 7 }; return c + JUMP; }
            int three(int c) { enum { JUMP = 9 }; return c + JUMP; }
            int test_main(void) { test_print(one(7)); test_print(two(1)); test_print(three(1)); return 0; }
        """})
        self.assertEqual(out, ["1", "8", "10"])

    def test_candidate_replaces_an_assembly_stub(self):
        # The decompilation still has func_00110100 as assembly; its table of
        # candidates offers C for it, which goes at the end of the file.
        out = self.run_program({"a.c": """
            #define INCLUDE_ASM(dir, name)
            extern int D_00200000;
            INCLUDE_ASM("asm", func_00110100); /* a note the decompilation keeps beside it */
            extern int func_00110100(int);
            int test_main(void) { D_00200000 = 40; test_print(func_00110100(2)); return 0; }
        """}, config={"candidates": "candidates.tsv"}, extra_files={
            "game/candidates.tsv": "# name\tfile\nfunc_00110100\tcand/func_00110100.c\n",
            "game/cand/func_00110100.c": "int func_00110100(int x) { return D_00200000 + x; }\n",
        })
        self.assertEqual(out, ["42"])
        self.assertEqual(self.last_report["candidates_used"], ["func_00110100"])

    def test_no_candidate_for_a_function_the_port_writes_itself(self):
        # The port's own C replaces func_00110100 (host_functions): its candidate is not read, nor
        # the global its file defines besides (rac1/pal's DIntr keeps its enable bit so).
        out = self.run_program({"a.c": """
            #define INCLUDE_ASM(dir, name)
            INCLUDE_ASM("asm", func_00110100);
            extern int func_00110100(int);
            int test_main(void) { test_print(func_00110100(2)); return 0; }
        """}, config={"candidates": "candidates.tsv", "host_functions": HOST_FUNCTIONS + ["func_00110100"]},
            extra_files={
                "game/candidates.tsv": "# name\tfile\nfunc_00110100\tcand/func_00110100.c\n",
                "game/cand/func_00110100.c":
                    "int enabled = 1;\nint func_00110100(int x) { enabled = 0; return x + 1; }\n",
            }, host_c="int func_00110100(int x) { return x + 40; }\n")
        self.assertEqual(out, ["42"])
        self.assertEqual(self.last_report["candidates_used"], [])
        self.assertEqual(self.last_report["problems"], {})

    def test_a_scoped_candidate_replaces_stubs_of_its_own_program_only(self):
        # Up Your Arsenal: frontbin's func_003EFBB0 is another function than the boot program's of
        # that address; each program's candidate is for its own stubs (candidate_scopes).
        cfg = {"candidate_scopes": {"nonmatching/boot_elf": "src/boot_elf",
                                    "nonmatching/frontbin/": "src/frontbin"}}
        files = {"func_003EFBB0": "nonmatching/frontbin/func_003EFBB0.c",
                 "func_003EFF68": "nonmatching/boot_elf/func_003EFF68.c",
                 "func_00100000": "nonmatching/func_00100000.c"}
        decomp = {name: name for name in files}
        scopes = hostgen.candidate_scopes(cfg, files, decomp)
        self.assertEqual(scopes, {"func_003EFBB0": "src/frontbin", "func_003EFF68": "src/boot_elf"})
        self.assertEqual(sorted(hostgen.scoped_candidates(decomp, scopes, "src/boot_elf")),
                         ["func_00100000", "func_003EFF68"])
        self.assertEqual(sorted(hostgen.scoped_candidates(decomp, scopes, "src/frontbin")),
                         ["func_00100000", "func_003EFBB0"])
        self.assertEqual(hostgen.candidate_scopes({}, files, decomp), {})
        self.assertIs(hostgen.scoped_candidates(decomp, {}, "src/boot_elf"), decomp)

    def test_a_candidate_steps_aside_for_what_the_file_has_matched(self):
        """One file of the port's own C for two functions; the decompilation has since matched one:
        the copy of that one is left out, or the file would define it twice and not be read."""
        source = (
            'int func_00100000(int a) { return a + 1; }\n'
            'INCLUDE_ASM("asm", func_00100010);\n'
        )
        both = (
            'int func_00100010(int a) { return a * 2; }\n'
            '/* the same at a joint: "}" in a string, and a brace in a comment } */\n'
            'int func_00100000(int a) {\n    const char *s = "}";\n    if (a) { return a + 1; }\n    return s[0];\n}\n'
        )
        used = set()
        text = prep.use_candidates(source, {"func_00100010": both, "func_00100000": both}, used)
        self.assertEqual(used, {"func_00100010"})
        self.assertEqual(text.count("int func_00100000(int a)"), 1)      # the matched one only
        self.assertIn("return a * 2;", text)
        self.assertIn("func_00100000 is matched C in this file now", text)
        self.assertNotIn('const char *s = "}"', text)

    def test_a_file_the_decompilation_moved_leaves_no_copy_behind(self):
        """The NTSC decomp moved src/assembly/sdk/library/cmd_sem_init.c to src/sdk/library/:
        the old copy, kept from an earlier build, defined cmd_sem_init a second time."""
        with tempfile.TemporaryDirectory() as tmp:
            src, dst = Path(tmp) / "src", Path(tmp) / "prep"
            (src / "assembly").mkdir(parents=True)
            (src / "assembly" / "f.c").write_text("int f(void) { return 1; }\n")
            prep.copy_tree(src, dst)
            (src / "assembly" / "f.c").rename(src / "f.c")
            prep.copy_tree(src, dst)
            self.assertEqual(sorted(p.relative_to(dst).as_posix() for p in dst.rglob("*.c")), ["f.c"])

    def test_prepared_copies_have_lf_line_ends_as_on_windows(self):
        """Windows writes text with CRLF: Clang's byte offsets in the prepared copy then ran ahead
        of the text read back, name_vla_lengths found nothing, and rac1-pal's func_L10_002DBA50
        (the Orxon barriers' strands) stayed untranslated. The copies are LF on every system."""
        real = Path.write_text

        def as_on_windows(self, data, encoding=None, errors=None, newline=None):
            return real(self, data, encoding=encoding, errors=errors, newline="\r\n" if newline is None else newline)

        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(Path, "write_text", as_on_windows):
            src, dst = Path(tmp) / "src", Path(tmp) / "prep"
            src.mkdir()
            (src / "f.c").write_bytes(b"void f(int n) {\r\n    char s[n * 4];\r\n}\r\n")
            prep.copy_tree(src, dst)
            self.assertNotIn(b"\r", (dst / "f.c").read_bytes())
            clangast._write(dst / "f.c", "void f(int n) {\n    unsigned int s__vlan = (n * 4); char s[s__vlan];\n}\n")
            self.assertNotIn(b"\r", (dst / "f.c").read_bytes())

    def test_a_file_with_generated_values_keeps_its_functions(self):
        out = self.run_program({"a.c": """
            int f(int a) { return a + 1; }
            short halves[4] = {
            #include "data_inc/D_00100000.inc"
            };
            const unsigned short one = {
            #include "data_inc/D_00100008.inc"
            };
            int test_main(void) { test_print(f(1)); test_print(sizeof halves + sizeof one); return 0; }
        """})
        self.assertEqual(out, ["2", "10"])

    def test_function_pointers_by_code_address(self):
        out = self.run_program({"a.c": """
            int func_00110000(int x) { return x + 1; }
            int func_L05_00300000(int x) { return x + 500; }
            typedef int (*Fn)(int);
            extern Fn D_00200000[2];
            int test_main(void) {
                D_00200000[0] = func_00110000;
                D_00200000[1] = (Fn)0x00300000;
                test_print(D_00200000[0](1));
                test_print((int)D_00200000[0] - 0x110000);
                return 0;
            }
        """})
        self.assertEqual(out, ["2", "0"])

    def test_bitfields_unions_and_anonymous_members(self):
        out = self.run_program({"a.c": """
            typedef struct {
                unsigned lo : 4, hi : 4;
                union { int i; float f; };
                struct { short x, y; } pos;
            } Thing;
            extern Thing D_00200000;
            int test_main(void) {
                Thing *t = &D_00200000;
                t->lo = 3; t->hi = 9;
                t->f = 1.0f;
                t->pos.y = -2;
                test_print(*(unsigned char *)t);
                test_print(t->i);
                test_print(t->pos.y);
                test_print(sizeof(Thing));
                return 0;
            }
        """})
        self.assertEqual(out, ["147", "1065353216", "-2", "12"])

    def test_control_flow_strings_and_statics(self):
        out = self.run_program({"a.c": """
            int count(void) { static int n; int *p = &n; return ++*p; }
            int len(char *s) { int n = 0; while (*s++) n++; return n; }
            int test_main(void) {
                int i = 0;
                char *s = "ratchet";
                count(); count();
                test_print(count());
                test_print(len(s));
                test_print_str(s + 3);
                switch (len("ab")) { case 1: test_print(1); break; case 2: test_print(2); default: test_print(9); }
            again:
                i++;
                if (i < 3) goto again;
                do { i += 10; } while (i < 30);
                test_print(i);
                return 0;
            }
        """})
        self.assertEqual(out, ["3", "7", "chet", "2", "9", "33"])

    def test_two_blocks_statics_of_one_name_are_two_variables(self):
        # rac3-decomp's DNAS_BYTES, given as C in the defines: each use has a static table of the same name.
        out = self.run_program({"a.c": """
            #define TABLE(p, ...) do { static unsigned char table[] = {__VA_ARGS__}; (p) = table; } while (0)
            int test_main(void) {
                unsigned char *a, *b;
                TABLE(a, 1, 2, 3); TABLE(b, 4, 5);
                test_print(a[0] * 100 + a[2] * 10 + b[1]);
                return 0;
            }
        """})
        self.assertEqual(out, ["135"])

    def test_quadword_helpers_and_64_bit_long(self):
        out = self.run_program({"a.c": """
            extern int D_00200000[4];
            extern int D_00200010[4];
            int test_main(void) {
                long v = 1;
                D_00200000[0] = 5; D_00200000[3] = 8;
                qcopy(D_00200010, D_00200000);
                test_print(D_00200010[0] + D_00200010[3]);
                v <<= 40;
                test_print((int)(v >> 38));
                test_print(sizeof(long));
                qzero_nc(D_00200010);
                test_print(D_00200010[0] + D_00200010[3]);
                return 0;
            }
        """})
        self.assertEqual(out, ["13", "4", "8", "0"])

    def test_call_before_declaration(self):
        # GCC 2.95 took a call made before the callee's declaration as int f().
        out = self.run_program({"a.c": """
            int test_main(void) { test_print(later(2)); return 0; }
            extern int later(int);
            int later(int x) { return x * 3; }
        """})
        self.assertEqual(out, ["6"])

    def test_functions_without_c_are_stubs(self):
        out = self.run_program({"a.c": """
            extern int func_00120000(int);
            int test_main(void) { test_print(func_00120000(1)); return 0; }
        """})
        self.assertEqual(out, ["missing", "func_00120000", "0"])

    def test_a_stub_counts_its_calls_in_its_own_site(self):
        # The stub's site logs the first call only; the rest are counted in its word.
        out = self.run_program({"a.c": """
            extern int func_00120000(int);
            int test_main(void) { func_00120000(1); func_00120000(2); test_print(3); return 0; }
        """})
        self.assertEqual(out, ["missing", "func_00120000", "3"])

    def test_later_global_declaration_keeps_local_extern_type(self):
        out = self.run_program({"a.c": """
            int func_00100000(void) {
                extern int D_00200000;
                return D_00200000;
            }
            extern unsigned int D_00200000;
            int test_main(void) {
                D_00200000 = 7;
                test_print(func_00100000());
                return 0;
            }
        """})
        self.assertEqual(out, ["7"])


    def test_a_games_own_names_and_symbols(self):
        # A game with non-default LVL/FUN names configures its patterns; a
        # symbol file gives named globals their addresses.
        out = self.run_program({"a.c": """
            int LVL_3_ENDAKO_FUN_00300000(int x) { return x + 3; }
            int BOOT_FUN_00110000(int x) { return x * 2; }
            typedef int (*Fn)(int);
            extern Fn gTable[2];
            int test_main(void) {
                gTable[0] = BOOT_FUN_00110000;
                test_print((int)gTable[0] - 0x110000);
                test_print(gTable[0](21));
                return 0;
            }
        """}, config={
            "names": {"code": ["^LVL_(?P<overlay>\\d+)_\\w+?_FUN_(?P<addr>[0-9A-Fa-f]{8})$",
                               "^(?:\\w+?_)?FUN_(?P<addr>[0-9A-Fa-f]{8})$"]},
            "symbols": ["symbols.txt"]}, extra_files={"game/symbols.txt": "gTable = 0x00200000; // a table\n"})
        self.assertEqual(out, ["0", "42"])

    def test_gcc_295_habits(self):
        # Strings across lines, a later declaration that contradicts the
        # definition, inline assembly Clang cannot read, a variable-length
        # array: the program still builds; the assembly becomes a stub.
        out = self.run_program({"a.c": """
            int twice(int x) { return 2 * x; }
            extern int twice(int, int);
            int odd(void) { int r; __asm__("mfhi %0" : "=h"(r)); return r; }
            int vla(int n) { int a[n + 1]; a[0] = n; return a[0]; }
            int test_main(void) {
                char *s = "two
            lines";
                test_print(twice(4, 9));
                test_print(s[3] == '\\n');
                test_print(vla(6));
                return 0;
            }
        """}, stubs=1)
        self.assertEqual(out, ["8", "1", "6"])
        self.assertIn("inline assembly Clang cannot read", self.last_report["stubbed"].values())

    def test_asm_statements_the_host_does_not_run_are_reported(self):
        # Clang's JSON leaves out an asm statement's text (clangast.asm_strings reads it): a sync or
        # a nop is a barrier; VU0 code the host does not run (a microprogram; the rest is C,
        # vu0asm.py) stays one too, and the report lists it.
        out = self.run_program({"a.c": """
            int ordered(int x) { __asm__ __volatile__("sync.l"); __asm__ __volatile__("nop"); return x + 1; }
            float vu0(float *p) {
                float t;
                __asm__ __volatile__(
                    "lqc2 $vf1,0(%1)\\n\\t"
                    "vcallms 0x100"
                    : "=f"(t) : "r"(p) : "memory");
                return t;
            }
            int test_main(void) { test_print(ordered(41)); return 0; }
        """})
        self.assertEqual(out, ["42"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {"vu0": "lqc2, vcallms"})

    VU0_TYPES = """
        typedef struct { float x, y, z, w; } __attribute__((aligned(16))) V4;
        static void show(V4 *v) {
            test_print((int)(v->x * 100.0f)); test_print((int)(v->y * 100.0f));
            test_print((int)(v->z * 100.0f)); test_print((int)(v->w * 100.0f));
        }
    """

    def test_a_helper_whose_result_is_lost_stops_the_build(self):
        """Inline assembly the host skips though the C after it uses its result (a square root, a
        cleared vector) is an error, not a line of the report: Up Your Arsenal's multiplayer was
        built without the port's own helpers and drew a parked vehicle over the whole picture."""
        from translator import hostgen
        from types import SimpleNamespace as Report
        skipped = {"root": ["sqrt.s"], "clear": [".set", "sq"], "barrier": ["sync.p", "nop"], "stack": ["move", "lw"]}
        reports = [Report(functions=[Report(name=n, asm_skipped=ops) for n, ops in skipped.items()])]
        self.assertEqual(hostgen.lost_values(reports), {"clear": "sq", "root": "sqrt.s"})

    def test_vu0_asm_on_register_operands_is_c_on_the_variables(self):
        # GCC's "j" class (a VU0 register) reaches Clang as "m" (prep.py), and each statement is C
        # on the C variables (vu0asm.py): rac3-decomp's src/frontbin/003C1440.c. vadd.xyz into an
        # output of its own keeps its first source's w, as GCC's register reuse there does.
        out = self.run_program({"a.c": self.VU0_TYPES + """
            void step(V4 *pos, V4 *vel) {
                V4 a, b, c;
                __asm__("lqc2 %0, %1" : "=j"(a) : "m"(*pos));
                __asm__("lqc2 %0, %1" : "=j"(b) : "m"(*vel));
                __asm__("vadd.xyz %0, %1, %2" : "=&j"(c) : "j"(a), "j"(b));
                __asm__("vsub.xyz %0, %0, %1" : "+j"(c) : "j"(b));
                __asm__("vadd.xyz %0, %1, %2" : "=j"(c) : "j"(c), "j"(b));
                __asm__("sqc2 %1, %0" : "=m"(*pos) : "j"(c));
            }
            int test_main(void) {
                V4 p = {1.0f, 2.0f, 3.0f, 9.0f}, v = {0.5f, -1.0f, 0.25f, 7.0f};
                step(&p, &v);
                show(&p);
                return 0;
            }
        """})
        self.assertEqual(out, ["150", "100", "325", "900"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})
        self.assertNotIn("OPENRAC_VU0", self.last_generated)

    def test_vu0_asm_on_named_registers_is_c_on_the_functions_own_unit(self):
        # Named registers are the function's own vector unit, a local: vf1 and ACC carry from one
        # statement to the next in the function, as rac3-decomp's src/frontbin/38DA10.c and
        # levels/shared/L01_0040E408.c have them (mfc1 through $at, qmtc2, vdiv and Q).
        out = self.run_program({"a.c": self.VU0_TYPES + """
            void scale(float *dst, float *src, float f) {
                __asm__ __volatile__(
                    ".set noat\\n\\t"
                    "mfc1 $at, %2\\n\\t"
                    "lqc2 $vf1, 0(%1)\\n\\t"
                    "qmtc2.ni $at, $vf2\\n\\t"
                    "vdiv Q, $vf0w, $vf2x\\n\\t"
                    "vwaitq\\n\\t"
                    "vmulq.xyz $vf1, $vf1, Q\\n\\t"
                    "sqc2 $vf1, 0(%0)\\n\\t"
                    ".set at"
                    : : "r"(dst), "r"(src), "f"(f) : "$1", "memory");
            }
            void row(V4 *out, V4 *m, V4 *v) {
                __asm__ __volatile__("lqc2 $vf5, %0\\n\\tlqc2 $vf1, 0(%1)\\n\\tlqc2 $vf2, 16(%1)"
                                     : : "m"(*v), "r"(m));
                __asm__ __volatile__("vmulax.xyzw ACC, $vf1, $vf5x\\n\\tvmadday.xyzw ACC, $vf2, $vf5y");
                __asm__ __volatile__("vmaddw.xyzw $vf6, $vf0, $vf5w\\n\\tsqc2 $vf6, %0" : "=m"(*out));
            }
            int test_main(void) {
                V4 a = {1.0f, 2.0f, 4.0f, 3.0f}, d;
                V4 m[2] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 2.0f, 0.0f, 0.0f}}, v = {3.0f, 5.0f, 0.0f, 1.0f};
                scale((float *)&d, (float *)&a, 4.0f);
                show(&d);
                row(&d, m, &v);
                show(&d);
                return 0;
            }
        """})
        self.assertEqual(out, ["25", "50", "100", "300", "300", "1000", "0", "100"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})

    def test_vu0_asm_moves_to_an_integer_output(self):
        # qmfc2 to an "r" output, a doubleword shift on it: rac3-decomp's levels/shared/L02_003E71A8.c.
        out = self.run_program({"a.c": """
            int near(float *a, float *b, float r) {
                long x;
                __asm__ __volatile__(
                    ".set noat\\n"
                    "lqc2 $vf1, 0(%1)\\n"
                    "lqc2 $vf2, 0(%2)\\n"
                    "mfc1 $at, %3\\n"
                    "vsub.xyz $vf1, $vf1, $vf2\\n"
                    "qmtc2.ni $at, $vf4\\n"
                    "vaddw.xyz $vf3, $vf0, $vf0w\\n"
                    "vmul.x $vf4, $vf4, $vf4\\n"
                    "vmul.xyz $vf1, $vf1, $vf1\\n"
                    "vadday.x ACC, $vf1, $vf1y\\n"
                    "vmaddaz.x ACC, $vf3, $vf1z\\n"
                    "vmsubx.x $vf1, $vf3, $vf4x\\n"
                    "qmfc2.ni %0, $vf1\\n"
                    "dsll32 %0, %0, 0\\n"
                    ".set at\\n"
                    : "=r"(x) : "r"(a), "r"(b), "f"(r) : "memory");
                return x < 1;
            }
            int test_main(void) {
                float a[4] __attribute__((aligned(16))) = {1.0f, 1.0f, 1.0f, 0.0f};
                float b[4] __attribute__((aligned(16))) = {0.0f, 0.0f, 0.0f, 0.0f};
                test_print(near(a, b, 2.0f));
                test_print(near(a, b, 1.0f));
                return 0;
            }
        """})
        self.assertEqual(out, ["1", "0"])

    def test_vu0_asm_reads_the_argument_registers_as_the_first_statement(self):
        # sqc2 through $4 with nothing before it in the function: the first argument (rac3-decomp's
        # levels/shared/L01_0040E388.c writes 0(%0) with "r"(a0); frontbin's 38D278.c names $4).
        out = self.run_program({"a.c": self.VU0_TYPES + """
            void ones(V4 *a0) {
                __asm__ __volatile__("vmaxw.xyzw $vf1, $vf0, $vf0w\\nnop\\nsqc2 $vf1, 0($4)\\n" : : : "memory");
            }
            int test_main(void) { V4 v; ones(&v); show(&v); return 0; }
        """})
        self.assertEqual(out, ["100", "100", "100", "100"])

    def test_vu0_asm_that_reads_what_its_function_did_not_write_stays_out(self):
        # A named register no statement of the function wrote holds what someone else left there
        # (a hand-written routine's result): there is no such value here. A statement on named
        # registers only stays a barrier, reported; one on register operands makes the function a
        # stub, as when Clang refused it.
        out = self.run_program({"a.c": self.VU0_TYPES + """
            void leftover(V4 *out) { __asm__ __volatile__("sqc2 $vf3, %0" : "=m"(*out)); }
            void program(V4 *v) {
                V4 a;
                __asm__("vcallms 0x10\\n\\tvmove.xyzw %0, $vf1" : "=j"(a));
                *v = a;
            }
            int test_main(void) { V4 v = {1.0f, 2.0f, 3.0f, 4.0f}; leftover(&v); show(&v); return 0; }
        """}, stubs=1)
        self.assertEqual(out, ["100", "200", "300", "400"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {"leftover": "sqc2"})
        self.assertIn("program", self.last_report["stubbed"])

    def test_an_empty_asm_statement_hands_its_input_to_the_tied_output(self):
        # kputchar (rac1-decomp src/core/00119D88.c) hides an address from the optimizer with
        # `__asm__("" : "=r"(p) : "0"(0x1000F180))`: p holds the input after it (it was left unset,
        # and the store went through whatever p held).
        out = self.run_program({"a.c": """
            int hidden(int c) {
                int p;
                __asm__("" : "=r"(p) : "0"(c * 3 + 1));
                return p;
            }
            int test_main(void) { test_print(hidden(5)); return 0; }
        """})
        self.assertEqual(out, ["16"])

    def test_asm_spelled_through_a_macro_is_read_and_reported(self):
        # The NTSC decomp's MOBY_CALL_UPDATE (include/moby_update.h) writes the moby update loops'
        # call as a jalr in a macro: Clang's JSON has no text for it, and it became a barrier
        # unreported, so no moby's update ran. Its instructions are read where the macro spells
        # them; what the host does not run is listed.
        out = self.run_program({"a.c": """
            #define SPIN(x) __asm__ __volatile__("vnop\\n\\tvcallms 0x10" : : "r"(x))
            int loop(int seen) { SPIN(seen); return seen; }
            int test_main(void) { test_print(loop(3)); return 0; }
        """})
        self.assertEqual(out, ["3"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {"loop": "vnop, vcallms"})

    def test_a_hook_call_in_asm_through_a_macro_runs(self):
        # MOBY_CALL_UPDATE's call (beqz, move $4, jalr, spelled in a macro) calls the hook with a0.
        out = self.run_program({"a.c": """
            #define CALL_IF(f, x) __asm__ __volatile__("beqz %0, 1f\\n\\tmove $4, %1\\n\\tjalr %0\\n1:" : : "r"(f), "r"(x) : "$4", "$31", "memory")
            void func_00100100(int *seen) { *seen += 2; }
            void loop(void (*f)(int *), int *seen) { CALL_IF(f, seen); CALL_IF((void (*)(int *))0, seen); }
            int test_main(void) { int seen = 0; loop(func_00100100, &seen); test_print(seen); return 0; }
        """})
        self.assertEqual(out, ["2"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})

    def test_stores_of_arguments_written_as_assembly_run(self):
        # Up Your Arsenal's front end (func_003BA4E0, func_003BABD0) stores its arguments with asm
        # on the registers they arrive in; as a barrier the stores never ran.
        out = self.run_program({"a.c": """
            void put(char *p, int b, float x, float y) {
                __asm__ volatile("sb $5, 0x4($4)\\n"
                                 "swc1 $12, 0x8($4)\\n"
                                 "swc1 $13, 0xc($4)\\n"
                                 :: "r"(p), "r"(b));
                *(float *)(p + 0x10) = y + x;
            }
            int test_main(void) {
                char buf[32];
                int i;
                for (i = 0; i < 32; i++)
                    buf[i] = 0;
                put(buf, 0x1234, 1.5f, 2.25f);
                test_print(buf[4]);
                test_print((int)(*(float *)(buf + 8) * 100));
                test_print((int)(*(float *)(buf + 0xc) * 100));
                test_print((int)(*(float *)(buf + 0x10) * 100));
                return 0;
            }
        """})
        self.assertEqual(out, ["52", "150", "225", "375"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})

    def test_a_quadword_cleared_and_a_pointer_moved_in_assembly_run(self):
        # The front end's QZERO (func_003A8220, `sq $0,0x0(%0)`) and func_003AAB68's
        # `daddu %0, %1, $0` into a register variable.
        out = self.run_program({"a.c": """
            void clear(int *q) { __asm__ __volatile__("sq $0,0x0(%0)" : : "r"(q)); }
            void set(int *a0) {
                register int *dest __asm__("$2");
                __asm__ volatile("daddu %0, %1, $0" : "=r"(dest) : "r"(a0));
                *dest = 7;
            }
            int test_main(void) {
                int q[12] __attribute__((aligned(16)));
                int i;
                for (i = 0; i < 12; i++)
                    q[i] = -1;
                clear(&q[4]);
                set(&q[9]);
                test_print(q[3] + q[4] + q[5] + q[6] + q[7] + q[8]);
                test_print(q[9]);
                return 0;
            }
        """})
        self.assertEqual(out, ["-2", "7"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})

    def test_a_store_from_a_register_written_later_stays_a_barrier(self):
        # An argument register is the argument only in the function's first statement.
        self.run_program({"a.c": """
            void put(char *p, int b) {
                b = b + 1;
                __asm__ volatile("sb $5, 0x0($4)" :: "r"(p), "r"(b));
            }
            int test_main(void) { char c[4]; put(c, 1); return 0; }
        """})
        self.assertEqual(self.last_report["inline_assembly_skipped"], {"put": "sb"})

    def test_level_hook_passes_full_integer_registers_to_the_selected_function(self):
        # RAC2's hook stub takes a word. Some levels consume a doubleword, others
        # only the low word. A pointer loaded by lw also has its sign bit extended.
        source = """
            int func_0026F740(int item, int amount) { return 0; }
            int func_0026F7A0(void *slot) { return 0; }
            int func_00201000(unsigned long long item, int amount) {
                return item == 0xffffffff80000001ULL ? amount : -1;
            }
            int func_00202000(int item, int amount) { return item + amount; }
            int func_00203000(unsigned long long slot) {
                return slot == 0xffffffff80000002ULL;
            }
            void func_00310000(int item, void **slot) {
                test_print(func_0026F740(item, 7));
                test_print(func_0026F740(8, 2));
                test_print(func_0026F7A0(*slot));
            }
            int test_main(void) {
                void **slot = (void **)0x130000;
                *slot = (void *)0x80000002;
                func_00310000((int)0x80000001, slot);
                return 0;
            }
        """
        places = "func_00310000\tboot\t64\tfp\t2\t00:00320000,01:00330000\n"
        config = {"level_hooks": ["func_0026F740", "func_0026F7A0"],
                  "level_hooks_by_registers": True, "relocate": [0x300000, 0x500000]}
        host = """
            gaddr openrac_hook_in_copy(gaddr exe, uint32_t size, int home, gaddr caller, gaddr stub, uint32_t k) {
                if (stub == 0x0026F7A0) return 0x00203000;
                return k == 0 ? 0x00201000 : 0x00202000;
            }
        """
        for thunks in (0, 1):
            with self.subTest(thunks=thunks):
                lines = self.run_program({"a.c": source}, places, config, host_c=host,
                                         cflags=[f"-DOPENRAC_REGS_THUNKS={thunks}"])
                self.assertEqual(lines, ["7", "10", "1"])

    def test_call_hook_runs_the_hook(self):
        # rac2-decomp's call_hook (include/common.h), with which its moby update loops (func_002B6658,
        # func_L00_0032CF60) call each object's update hook: as a barrier no hook ran, and Hrugis
        # Cloud's ship never flew. An output the asm never writes, a0 named $4, the call a jal $31.
        out = self.run_program({"a.c": """
            static __inline__ void call_hook(void *fn, void *arg) {
                int r;
                __asm__ volatile("beq %1,$0,1f\\n\\tmove $4,%2\\n\\tjal $31,%1\\n1:"
                                 : "=r"(r)
                                 : "r"(fn), "r"(arg)
                                 : "$4", "$31", "memory");
            }
            struct Node { int seen; void (*update)(struct Node *); struct Node *next; };
            void func_00100100(struct Node *n) { n->seen += 5; }
            void loop(struct Node *t) { for (; t != 0; t = t->next) call_hook(t->update, t); }
            int test_main(void) {
                struct Node b = {1, 0, 0};
                struct Node a = {0, func_00100100, &b};
                loop(&a);
                test_print(a.seen);
                test_print(b.seen);
                return 0;
            }
        """})
        self.assertEqual(out, ["5", "1"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})

    def test_a_macro_given_as_c_in_the_defines_replaces_its_asm(self):
        # hostgen.json "defines": the macro's header guard and the macro as C (rac1-ntsc's
        # MOBY_CALL_UPDATE): the call runs.
        out = self.run_program({"call_if.h": """
            #ifndef CALL_IF_H
            #define CALL_IF_H
            #define CALL_IF(f, x) __asm__ __volatile__("jalr %0" : : "r"(f), "r"(x))
            #endif
        """, "a.c": """
            #include "call_if.h"
            void func_00100100(int *seen) { *seen += 2; }
            void loop(void (*f)(int *), int *seen) { CALL_IF(f, seen); CALL_IF((void (*)(int *))0, seen); }
            int test_main(void) { int seen = 0; loop(func_00100100, &seen); test_print(seen); return 0; }
        """}, config={"defines": ["CALL_IF_H", "CALL_IF(f,x)=do { if (f) (f)(x); } while (0)"]})
        self.assertEqual(out, ["2"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})

    def test_a_word_stored_by_asm_to_a_memory_output(self):
        # The NTSC decomp's func_0012C4C8 (update_mpeg_frame_size.c) stores a field and moves a
        # register in one asm statement: `sw %2,%1` with "=m" output 1 and output 0 tied to input 3.
        out = self.run_program({"a.c": """
            struct s { int a, width; };
            int store(struct s *p, int w, int q) {
                int r;
                __asm__("sw %2,%1" : "=r"(r), "=m"(p->width) : "r"(w), "0"(q) : "memory");
                return r;
            }
            int test_main(void) { struct s v = {1, 2}; int r = store(&v, 7, 9); test_print(v.width); test_print(r); return 0; }
        """})
        self.assertEqual(out, ["7", "9"])
        self.assertEqual(self.last_report["inline_assembly_skipped"], {})

    def test_float_to_integer_as_the_ee_converts(self):
        # Out of the target's range C says nothing and the hosts differ (ARM gives 0 for a
        # negative float into an unsigned type): the EE's conversion on every host.
        out = self.run_program({"a.c": """
            #include "common.h"
            int test_main(void) {
                u8 alpha;
                volatile float minus = -1.5f, big = 3e9f, huge = 1e20f, fifty = 50.7f;
                u32 u = minus;
                u8 b = (u8)(minus * 2.0f);
                alpha = fifty;
                test_print((int)(u == 0xFFFFFFFFu));
                test_print(b);
                test_print((int)((u32)big == 3000000000u));
                test_print((s32)huge == 0x7FFFFFFF);
                test_print((s32)-huge == (s32)0x80000000);
                test_print(alpha);
                return 0;
            }
        """})
        self.assertEqual(out, ["1", "253", "1", "1", "1", "50"])

    def test_ps2_float_computes_as_the_ee_does(self):
        # hostgen.json "ps2_float": in the functions it names, float + - * /, compound assignments,
        # comparisons, a float's truth and the conversions between int and float are the EE FPU's,
        # through openrac/ps2float.h: results cut, not rounded; the adder's dropped bits; no
        # infinity (a divide by zero is +-0x7FFFFFFF, an ordinary number in comparisons and
        # conversions). Functions not named compute as the port does.
        files = {"a.c": """
            extern float D_00200000[4];
            extern int D_00200010[4];
            int bits(float f) { D_00200000[3] = f; return *(int *)&D_00200000[3]; }
            void ee(void) {
                float one = D_00200000[0], small = D_00200000[1], zero = D_00200000[2];
                float q = one / zero;
                test_print(bits(one + small));
                test_print(bits(one - small));
                test_print(bits(q));
                test_print(one < q);
                test_print(!zero);
                test_print(bits((float)D_00200010[0]));
                test_print((int)q);
                test_print((int)-q);
                D_00200000[3] = one;
                D_00200000[3] -= small;
                test_print(*(int *)&D_00200000[3]);
                one += small;
                test_print(bits(one));
                D_00200000[3] = small;
                small = D_00200000[3]--;
                test_print(*(int *)&D_00200000[3]);
                test_print(bits(small));
                test_print(bits(--small));
                D_00200010[1] = 16777219;
                D_00200010[1] += one;
                test_print(D_00200010[1]);
            }
            void host(void) {
                float one = D_00200000[0], small = D_00200000[1], zero = D_00200000[2];
                test_print(bits(one + small));
                test_print(bits(one / zero));
                test_print(bits((float)D_00200010[0]));
            }
            int test_main(void) {
                *(int *)&D_00200000[1] = 0x33C00000;
                D_00200000[0] = 1.0f;
                D_00200000[2] = 0.0f;
                D_00200010[0] = 16777219;
                ee();
                host();
                return 0;
            }
        """}
        out = self.run_program(files, config={"ps2_float": ["ee", "func_00100000"]}, cxx=PS2FLOAT_CXX)
        self.assertEqual(out, [str(0x3F800000), str(0x3F7FFFFF), str(0x7FFFFFFF), "1", "1", str(0x4B800001),
                               "2147483647", "-2147483648", str(0x3F7FFFFF), str(0x3F800000),
                               str(0xBF7FFFFF - (1 << 32)), str(0x33C00000), str(0xBF7FFFFF - (1 << 32)), "16777218",
                               str(0x3F800001), str(0x7F7FFFFF), str(0x4B800002)])
        self.assertIn("openrac_ps2_sub(", self.last_generated)
        self.assertIn("ps2_float: func_00100000 has no C here to translate", self.last_report["index_problems"])

    def test_a_scratchpad_dma_transfer_in_c_is_a_copy(self):
        # asm.spr_copies: C that writes a scratchpad DMA channel's registers by their constant
        # addresses has no register page behind it. MADR, QWC and SADR are the function's own
        # words, and the CHCR store with STR is the copy, over before the next statement, so the
        # poll of STR reads it done (Going Commando's GS slot allocator, func_002F35B0). A start
        # in chain mode stops the game (openrac_ee_dma_register). Other volatile words store as usual.
        files = {"a.c": """
            extern unsigned int D_00200000[8];
            extern unsigned int D_00200040[8];
            void kick(int mode) {
                *(volatile unsigned int *)0x1000D480 = 0x10;
                *(volatile unsigned int *)0x1000D410 = (unsigned int)D_00200000;
                *(volatile unsigned int *)0x1000D420 = 2;
                *(volatile unsigned int *)0x1000D400 = 0x100 | mode;
                while (*(volatile unsigned int *)0x1000D400 & 0x100) {
                }
                test_print(*(unsigned int *)0x70000014);
                test_print(*(unsigned int *)0x7000002C);
                *(volatile unsigned int *)0x1000D080 = 0x10;
                *(volatile unsigned int *)0x1000D010 = (unsigned int)D_00200040;
                *(volatile unsigned int *)0x1000D020 = 2;
                *(volatile unsigned int *)0x1000D000 = 0x100;
                while (*(volatile unsigned int *)0x1000D000 & 0x100) {
                }
                while (*(volatile unsigned int *)0x1000D020) {
                }
                test_print(D_00200040[7]);
            }
            static void start(volatile unsigned int *d, unsigned int from, unsigned int to) {
                d[32] = to;
                d[4] = from;
                d[8] = 1;
                d[0] = 0x100;
            }
            void kick_through_a_pointer(void) {
                start((volatile unsigned int *)0x1000D400, (unsigned int)&D_00200000[4], 0x100);
                while (*(volatile unsigned int *)0x1000D400 & 0x100) {
                }
                test_print(*(unsigned int *)0x70000108);
            }
            int test_main(void) {
                int i;
                for (i = 0; i < 8; i++) {
                    D_00200000[i] = 0x100 + i;
                }
                kick(0);
                kick_through_a_pointer();
                kick(4);
                return 0;
            }
        """}
        out = self.run_program(files, config={"asm": {"spr_copies": True}})
        # The test's harness reports the chain start and goes on (the port stops there).
        self.assertEqual(out, ["257", "263", "263", "262", "dma", "register", "kick", "00000000", "1000D400",
                               "257", "263", "263"])
        files_other = {"a.c": """
            void kick(void) {
                *(volatile unsigned int *)0x00200420 = 3;
                *(volatile unsigned int *)0x00200400 = 0x100;
                test_print(*(volatile unsigned int *)0x00200420 + *(volatile unsigned int *)0x00200400);
            }
            int test_main(void) {
                kick();
                return 0;
            }
        """}
        out = self.run_program(files_other, config={"asm": {"spr_copies": True}})
        self.assertEqual(out, ["259"])
        self.assertNotIn("openrac_ee_dma_register", self.last_generated)
        self.assertNotIn("openrac_spr9_madr", self.last_generated)

    def test_ps2_float_reaches_the_static_helpers_of_its_candidate(self):
        # A ps2_float function's candidate C is that routine's arithmetic split up: its static
        # helpers (a functional candidate's vector helpers) compute as the EE does too, and sqrtf
        # is sqrt.s (the root of |x|, cut). Another candidate in the same file, not ps2_float,
        # keeps the host's floats in its helpers.
        add = "static float add(float a, float b) { return a + b; }\n"
        bits = "static int bits(float f) { union { float f; int i; } u; u.f = f; return u.i; }\n"
        out = self.run_program({"a.c": """
            #define INCLUDE_ASM(dir, name)
            extern float D_00200000[4];
            INCLUDE_ASM("asm", func_00110100);
            INCLUDE_ASM("asm", func_00110200);
            extern void func_00110100(void);
            extern void func_00110200(void);
            int test_main(void) {
                *(int *)&D_00200000[1] = 0x33C00000;
                D_00200000[0] = 1.0f;
                D_00200000[2] = 2.0f;
                func_00110100();
                func_00110200();
                return 0;
            }
        """}, config={"candidates": "candidates.tsv", "ps2_float": ["func_00110100"]}, extra_files={
            "game/candidates.tsv": "# name\tfile\nfunc_00110100\tcand/a.c\nfunc_00110200\tcand/b.c\n",
            "game/cand/a.c": "extern float sqrtf(float);\n" + add + bits
            + "void func_00110100(void) { test_print(bits(add(D_00200000[0], D_00200000[1])));"
              " test_print(bits(sqrtf(D_00200000[2]))); }\n",
            "game/cand/b.c": add + bits + "void func_00110200(void) { test_print(bits(add(D_00200000[0], D_00200000[1]))); }\n",
        }, cxx=PS2FLOAT_CXX)
        self.assertEqual(out, [str(0x3F800000), str(0x3FB504F3), str(0x3F800001)])
        self.assertIn("openrac_ps2_sqrt(", self.last_generated)

    def test_ps2_float_between_literals_is_what_the_compiler_worked_out(self):
        # The game's compiler wrote 1.0f / 60.0f into the code to the nearest float; the EE's divide cuts.
        out = self.run_program({"a.c": """
            extern float D_00200000[4];
            int bits(float f) { D_00200000[3] = f; return *(int *)&D_00200000[3]; }
            void ee(void) {
                float one = D_00200000[0], sixty = D_00200000[1];
                test_print(bits(1.0f / 60.0f));
                test_print(bits(one / sixty));
                test_print(bits((3.14159274f / 1800.0f) * -2.0f));
                test_print(bits(-(0.5f - 1.25f)));
                test_print(bits(1.0f / 0.0f));
            }
            int test_main(void) {
                D_00200000[0] = 1.0f;
                D_00200000[1] = 60.0f;
                ee();
                return 0;
            }
        """}, config={"ps2_float": ["ee"]}, cxx=PS2FLOAT_CXX)
        self.assertEqual([int(line) & 0xFFFFFFFF for line in out],
                         [0x3C888889, 0x3C888888, 0xBB64C389, 0x3F400000, 0x7FFFFFFF])

    def test_ps2_float_comparisons_keep_the_order_of_their_calls(self):
        # a > b and a >= b with a call on each side: the left one is called first, as the game's
        # code calls them (FastAbsF(r) > FastAbsF(*v)).
        out = self.run_program({"a.c": """
            float tag(int id, float f) { test_print(id); return f; }
            void ee(void) {
                test_print(tag(1, 2.0f) > tag(2, 1.0f));
                test_print(tag(3, 1.0f) >= tag(4, 1.0f));
                test_print(tag(5, -0.0f) >= tag(6, 0.0f));
                test_print(tag(7, 1.0f) > tag(8, 2.0f));
            }
            int test_main(void) { ee(); return 0; }
        """}, config={"ps2_float": ["ee"]}, cxx=PS2FLOAT_CXX)
        self.assertEqual(out, ["1", "2", "1", "3", "4", "1", "5", "6", "1", "7", "8", "0"])

    def test_an_override_runs_in_place_of_matched_c(self):
        # hostgen.json "overrides": the port's own C for a function the decompilation has as
        # matching C. Here the matching C takes a colour as an int that its caller passes, and it
        # passes on, in a 64-bit register (DrawOutlinedRect's: FastTweenColor's zero-extended
        # result, "returns_64"): as an int the port sign-extended it. The override takes it as a
        # long and runs in its place; its signature is the one callers are matched to.
        files = {"a.c": """
            void sink(int i, unsigned long long colour) { test_print(i); test_print((int)(colour >> 32)); }
            void draw(int i, int colour) {
                sink(i, (colour & 0xFF000000) | 4);
                sink(i + 1, colour);
            }
            int make(void);
            int test_main(void) { draw(0, make()); return 0; }
        """, "b.c": """
            unsigned long make(void) { return 0x80123456u; }
        """}
        out = self.run_program(files, config={"returns_64": ["make"]})
        self.assertEqual(out, ["0", "0", "1", "-1"])            # the matching C: sign-extended
        out = self.run_program(files, config={"returns_64": ["make"], "overrides": "overrides.tsv"}, extra_files={
            "overrides.tsv": "# name\tfile\ndraw\tmine.c\n",
            "mine.c": """
                void draw(int i, unsigned long colour) {
                    sink(i, (colour & 0xFF000000) | 4);
                    sink(i + 2, colour);
                }
            """})
        self.assertEqual(out, ["0", "0", "2", "0"])               # the override, all 64 bits
        self.assertEqual(self.last_report["overrides_used"], ["draw"])
        self.assertEqual(self.last_report["index_problems"], [])

    def test_an_override_that_defines_another_name_stands_aside(self):
        # An override whose C spells its definition with a name that is not the function's (a
        # readable name the decompilation's names.h dropped) defines another function: the matched
        # C stays, and the index says so, instead of the function going to the assembly stage.
        out = self.run_program({"a.c": """
            int draw(int i) { return i + 1; }
            int test_main(void) { test_print(draw(1)); return 0; }
        """}, config={"overrides": "overrides.tsv"}, extra_files={
            "overrides.tsv": "# name\tfile\ndraw\tmine.c\n",
            "mine.c": "int DrawOld(int i) { return i + 2; }\n"})
        self.assertEqual(out, ["2"])                              # the matched C
        self.assertEqual(self.last_report["overrides_used"], [])
        self.assertEqual(self.last_report["index_problems"],
                         ["overrides: the C for draw defines no draw (a readable name names.h no longer has?); "
                          "the matched C stays"])

    def test_variable_length_array_of_a_local_length(self):
        # A one-dimensional array whose length is a local goes on the guest stack for its
        # block, as on the console, and its address can be passed on.
        out = self.run_program({"a.c": """
            int sum(int *p, int n) { int s = 0; while (n--) s += *p++; return s; }
            int fill(int count) {
                int r = 0;
                if (count != 0) {
                    int found[count];
                    int i;
                    for (i = 0; i < count; i++) found[i] = i * 3;
                    r = sum(found, count);
                }
                return r;
            }
            int test_main(void) {
                test_print(fill(5));
                test_print(fill(0));
                test_print(fill(40));
                return 0;
            }
        """})
        self.assertEqual(out, ["30", "0", "2340"])

    def test_variable_length_array_of_fixed_rows(self):
        # rac1's func_L12_00304038: float v[count][4], a row of four floats per element.
        out = self.run_program({"a.c": """
            void row(float *r, int i) { r[0] = i; r[3] = i * 2; }
            int rows(int count) {
                float v[count][4];
                int i, s = 0;
                for (i = 0; i < count; i++) row(v[i], i);
                for (i = 0; i < count; i++) s += (int)v[i][0] + (int)v[i][3];
                return s;
            }
            int test_main(void) { test_print(rows(6)); test_print(rows(1)); return 0; }
        """})
        self.assertEqual(out, ["45", "0"])

    def test_variable_length_array_of_an_expression(self):
        # rac1's func_L10_002DBA50: char scratch[*(int *)(data + 4) * 0x40]. The length goes into a
        # local of its own on the same line, computed once where the array is declared.
        out = self.run_program({"a.c": """
            int fill(int *data) {
                char scratch[(unsigned int)*(data + 1) * 0x40];
                float rows[data[0] + 1][4], more[data[1] + 2];
                int i, s = 0;
                more[data[1] + 1] = 2;
                for (i = 0; i < data[1] * 0x40; i++) scratch[i] = (char)i;
                for (i = 0; i <= data[0]; i++) rows[i][3] = i;
                for (i = 0; i < data[1] * 0x40; i++) s += scratch[i];
                return s + (int)rows[data[0]][3] + (int)more[data[1] + 1];
            }
            int test_main(void) {
                int d[2];
                d[0] = 4; d[1] = 1;
                test_print(fill(d));
                return 0;
            }
        """})
        self.assertEqual(out, [str(sum(range(64)) + 6)])

    def test_a_macro_whose_body_casts_to_an_unnamed_record(self):
        # rac1's help_0020CDF0.c (`#define DEFA (((struct { T a[1]; } *)D)->a)`) and
        # vendor_002C0310.c (`#define S_I(p, o) (((struct { char _p[o]; int v; } *)(p))->v)`):
        # written out where they are used, the records are named in each function.
        out = self.run_program({"a.c": """
            typedef struct { int x; short y; } T;
            #define FIRST (((struct { T a[1]; } *)table)->a)
            #define AT(p, o) (((struct { char _p[o]; int v; } *)(p))->v)
            int test_main(void) {
                int table[8];
                FIRST[1].x = 7;
                AT(table, 4) = 3;
                test_print(table[2] + table[1]);
                test_print(AT((char *)table, 8));
                return 0;
            }
        """})
        self.assertEqual(out, ["10", "7"])

    def test_a_one_line_helper_reads_through_a_cast_macro(self):
        # Up Your Arsenal's Aquatos boss reads its record through rec_of, written on one line.
        out = self.run_program({"a.c": """
            #define AT(p, o) (((struct { char _p[o]; int v; } *)(p))->v)
            static inline int *after(int *t) { return t + AT(t, 4) + 1; }
            int test_main(void) {
                int table[8];
                int i;
                for (i = 0; i < 8; i++)
                    table[i] = 10 * i;
                table[1] = 2;
                test_print(*after(table));
                return 0;
            }
        """})
        self.assertEqual(out, ["30"])

    def test_cast_macros_keep_lines_and_skip_other_directives(self):
        src = ("#define AT(p, o) (((struct { char _p[o]; int v; } *)(p))->v)\n"
               "int f(char *s) { return AT(s, 8) + AT(s,\n"
               "   12); }\n"
               "#define B AT(x, 4)\n"
               "#undef AT\n"
               "int g(char *s) { return AT(s, 4); }\n")
        out = prep.expand_cast_macros(src).split("\n")
        self.assertEqual(len(out), len(src.split("\n")))
        self.assertEqual(out[1], "int f(char *s) { return (((struct { char _p[8]; int v; } *)(s))->v) + AT(s,")
        # A macro written with it gets it written out (and is then one itself); #undef and what
        # follows it stay as they are.
        self.assertEqual(out[3], "#define B (((struct { char _p[4]; int v; } *)(x))->v)")
        self.assertEqual(out[4], "#undef AT")
        self.assertEqual(out[5], "int g(char *s) { return AT(s, 4); }")

    def test_a_macro_written_with_a_cast_macro_is_written_out_where_it_is_used(self):
        # Going Commando's L00_002A7E60.c: HERO(T, o) is F(D_00189E20, T, o).
        src = ("#define F(b, T, o) (((struct { char pad[o]; T v; } *)(b))->v)\n"
               "#define HERO(T, o) F(hero, T, o)\n"
               "int f(void) { return HERO(int, 8); }\n")
        out = prep.expand_cast_macros(src).split("\n")
        self.assertEqual(out[2], "int f(void) { return (((struct { char pad[8]; int v; } *)(hero))->v); }")

    def test_a_cast_macro_over_several_lines_is_written_out_too(self):
        src = ("#define AT(p, o)    \\\n"
               "    (((struct {      \\\n"
               "         char _p[o]; \\\n"
               "         int v;      \\\n"
               "     } *)(p))        \\\n"
               "         ->v)\n"
               "int f(char *s) { return AT(s, 8); }\n")
        out = prep.expand_cast_macros(src).split("\n")
        self.assertEqual(len(out), len(src.split("\n")))
        self.assertIn("char _p[8]; int v;", out[6])
        self.assertNotIn("AT(", out[6])

    def test_a_macro_over_several_lines_that_uses_a_cast_macro_is_written_out_too(self):
        # Up Your Arsenal's func_L08_003A0288 (NTSC-U): a statement macro of several lines reads through S32.
        src = ("#define S32(p, o) (((struct { char _p[o]; int v; } *)(p))->v)\n"
               "#define DROP(st)              \\\n"
               "    do {                      \\\n"
               "        if (S32(st, 8) == 0)  \\\n"
               "            S32(st, 4) = -1;  \\\n"
               "    } while (0)\n"
               "#define ADD(a, b) \\\n"
               "    ((a) + (b))\n"
               "void f(char *s) {\n"
               "    DROP(s);\n"
               "}\n")
        out = prep.expand_cast_macros(src).split("\n")
        self.assertEqual(len(out), len(src.split("\n")))
        self.assertNotIn("DROP(", out[9])
        self.assertNotIn("S32(", out[9])
        self.assertIn("(((struct { char _p[4]; int v; } *)(s))->v) = -1;", out[9])
        self.assertEqual(out[6:8], ["#define ADD(a, b) \\", "    ((a) + (b))"])  # no cast in it: as it was

    def test_alias_header_reads_the_parts_it_includes(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / "names").mkdir()
            (root / "names.h").write_text('#include "names/a.h"\n#include "absent.h"\n')
            (root / "names/a.h").write_text("#define readable func_00100000\n")
            aliases = prep.read_aliases(prep.read_alias_header(root / "names.h"))
        self.assertEqual(aliases, {"readable": "func_00100000"})

    def test_alloca_takes_game_stack_until_the_function_returns(self):
        # rac1's func_L13_002EE590: __builtin_alloca for a copy of a list. The space is in game
        # memory (its address is passed on) and is given back when the function returns.
        out = self.run_program({"a.c": """
            int sum(int *p, int n) { int s = 0; while (n--) s += *p++; return s; }
            int copy(int count) {
                int *list;
                int i;
                if (count == 0) return -1;
                list = __builtin_alloca(count * 4);
                for (i = 0; i < count; i++) list[i] = i + 1;
                return sum(list, count);
            }
            int test_main(void) {
                int i, s = 0;
                for (i = 0; i < 4000; i++) s = copy(100);  /* 400 bytes each: 1.6 MB if kept */
                test_print(s);
                test_print(copy(0));
                return 0;
            }
        """})
        self.assertEqual(out, ["5050", "-1"])

    def test_libraries_bind_to_shared_replacements(self):
        # The game's table binds an address to a shared replacement by name;
        # hostgen writes the binding (libraries.c) with the shared signature.
        out = self.run_program({"a.c": """
            extern int func_00120000(char *, int);
            int test_main(void) { test_print(func_00120000("ratchet", 3)); return 0; }
        """}, config={"libraries": "libraries.tsv", "library_api": "api.tsv"}, extra_files={
            "libraries.tsv": "# symbol\tlibrary\tname\tport\nfunc_00120000\tlibc\tstrnlen\thost\n",
            "api.tsv": "# name\tlibrary\tsignature\nstrnlen\tlibc\tint (char *, int)\n",
        }, host_c="""
            int openrac_lib_strnlen(gaddr s, int n) {
                int i = 0;
                while (i < n && ((char *)G(s))[i]) i++;
                return i + 100;
            }
        """)
        self.assertEqual(out, ["103"])

    def test_hook_points_run_the_game_until_a_mod_takes_them(self):
        # A `hook` row (docs/port/MODS.md): the C is kept as <name>__game, hooks.c writes <name>,
        # which calls the slot a mod filled or else the game's C, and lists it with its signature.
        out = self.run_program({"a.c": """
            extern void test_take(void);
            int func_00100000(int x, float f) { return x * 2 + (int)f; }
            int test_main(void) {
                test_print(func_00100000(5, 1.0f));
                test_take();
                test_print(func_00100000(5, 1.0f));
                return 0;
            }
        """}, places="func_00100000\t0x00100000\t0x40\n",
            config={"libraries": "libraries.tsv", "host_functions": HOST_FUNCTIONS + ["test_take"]},
            extra_files={"libraries.tsv": "# symbol\tlibrary\tname\tport\nfunc_00100000\tgame\tTwice_Plus\thook\n"},
            host_c="""
            #include <string.h>
            typedef struct { const char* name; const char* symbol; const char* signature; void** slot; void* original; } point;
            extern const point openrac_game_hook_points[];
            extern const int openrac_game_hook_point_count;
            void game_test_print(int v);
            static int (*s_original)(int, float);
            static int replacement(int x, float f) { return 1000 + s_original(x, f); }
            void game_test_take(void) {
                const point* p = &openrac_game_hook_points[0];
                game_test_print(openrac_game_hook_point_count);
                game_test_print(strcmp(p->name, "Twice_Plus") == 0 && strcmp(p->signature, "i32(i32,f32)") == 0);
                s_original = (int (*)(int, float))p->original;
                *p->slot = (void*)replacement;
            }
        """)
        self.assertEqual(out, ["11", "1", "1", "1011"])

    def test_a_hook_point_passes_its_tail_calls_result_on(self):
        # A wrapper matched `void` that ends in a call whose result its callers read (inherit_results)
        # keeps that result as a hook point: rac1's folded colour tween func_L00_00237B70.
        out = self.run_program({"a.c": """
            int func_00100040(int x) { return x + 7; }
            void func_00100000(int x) { func_00100040(x); }
            extern int func_00100000_r(int x) __asm__("func_00100000");
            int test_main(void) {
                test_print(func_00100000_r(5));
                return 0;
            }
        """}, places="func_00100000\t0x00100000\t0x40\nfunc_00100040\t0x00100040\t0x40\n",
            config={"libraries": "libraries.tsv"},
            extra_files={"libraries.tsv": "# symbol\tlibrary\tname\tport\nfunc_00100000\tgame\tTween\thook\n"})
        self.assertEqual(out, ["12"])

    def test_a_hook_point_that_passes_a_result_on_is_void_for_mods(self):
        # The same hook point taken by a mod: `void(i32)`, as the decompilation declares it (the SDK's
        # tables). Its callers get what the game's C gave when the mod calls the original, else 0.
        out = self.run_program({"a.c": """
            extern void test_take(int which);
            int func_00100040(int x) { return x + 7; }
            void func_00100000(int x) { func_00100040(x); }
            extern int func_00100000_r(int x) __asm__("func_00100000");
            int test_main(void) {
                test_print(func_00100000_r(5));
                test_take(1);
                test_print(func_00100000_r(5));
                test_take(2);
                test_print(func_00100000_r(5));
                return 0;
            }
        """}, places="func_00100000\t0x00100000\t0x40\nfunc_00100040\t0x00100040\t0x40\n",
            config={"libraries": "libraries.tsv", "host_functions": HOST_FUNCTIONS + ["test_take"]},
            extra_files={"libraries.tsv": "# symbol\tlibrary\tname\tport\nfunc_00100000\tgame\tTween\thook\n"},
            host_c="""
            #include <string.h>
            typedef struct { const char* name; const char* symbol; const char* signature; void** slot; void* original; } point;
            extern const point openrac_game_hook_points[];
            void game_test_print(int v);
            static void (*s_original)(int);
            static void wraps(int x) { s_original(x + 1); }
            static void replaces(int x) { (void)x; }
            void game_test_take(int which) {
                const point* p = &openrac_game_hook_points[0];
                game_test_print(strcmp(p->signature, "void(i32)") == 0);
                s_original = (void (*)(int))p->original;
                *p->slot = which == 1 ? (void*)wraps : (void*)replaces;
            }
        """)
        self.assertEqual(out, ["12", "1", "13", "1", "0"])

    def test_a_hook_point_under_a_wrap_of_the_ports(self):
        # A function the port wraps (`wrap`) and mods hook (`hook`): the port's <name> stays, and
        # calls <name>__hooked, which hooks.c writes: the mod's replacement, or else the game's C.
        out = self.run_program({"a.c": """
            extern void test_take(void);
            int func_00100000(int x) { return x * 2; }
            int test_main(void) {
                test_print(func_00100000(5));
                test_take();
                test_print(func_00100000(5));
                return 0;
            }
        """}, places="func_00100000\t0x00100000\t0x40\n",
            config={"libraries": "libraries.tsv", "host_functions": HOST_FUNCTIONS + ["test_take"]},
            extra_files={"libraries.tsv": "# symbol\tlibrary\tname\tport\n"
                                          "func_00100000\tgame\tTwice\twrap\n"
                                          "func_00100000\tgame\tTwice\thook\n"},
            host_c="""
            typedef struct { const char* name; const char* symbol; const char* signature; void** slot; void* original; } point;
            extern const point openrac_game_hook_points[];
            void game_test_print(int v);
            int func_00100000__hooked(int x);
            int func_00100000(int x) { return 1 + func_00100000__hooked(x); }  /* the port's wrap */
            static int (*s_original)(int);
            static int replacement(int x) { return 100 + s_original(x); }
            void game_test_take(void) {
                const point* p = &openrac_game_hook_points[0];
                s_original = (int (*)(int))p->original;
                *p->slot = (void*)replacement;
            }
        """)
        self.assertEqual(out, ["11", "111"])

    def test_one_symbol_under_two_hook_names_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            table = Path(tmp) / "libraries.tsv"
            table.write_text("func_00100000\tx\tOne\thook\nfunc_00100000\tx\tOther\thook\n")
            with self.assertRaises(ValueError):
                hostgen.hooked(Path(tmp), {"libraries": "libraries.tsv"})

    def test_copies_of_one_function_are_one_hook_point(self):
        # Two rows of one name (the hero's update in each family of levels): one slot, one row in
        # the table; the mod's original runs the copy the game called.
        out = self.run_program({"a.c": """
            extern void test_take(void);
            int func_00100000(int x) { return x + 1; }
            int func_00100100(int x) { return x + 2; }
            int test_main(void) {
                test_print(func_00100000(10));
                test_print(func_00100100(10));
                test_take();
                test_print(func_00100000(10));
                test_print(func_00100100(10));
                return 0;
            }
        """}, places="func_00100000\t0x00100000\t0x40\nfunc_00100100\t0x00100100\t0x40\n",
            config={"libraries": "libraries.tsv", "host_functions": HOST_FUNCTIONS + ["test_take"]},
            extra_files={"libraries.tsv": "# symbol\tlibrary\tname\tport\n"
                                          "func_00100000\tgame\tSame\thook\n"
                                          "func_00100100\tgame\tSame\thook\n"},
            host_c="""
            #include <string.h>
            typedef struct { const char* name; const char* symbol; const char* signature; void** slot; void* original; } point;
            extern const point openrac_game_hook_points[];
            extern const int openrac_game_hook_point_count;
            void game_test_print(int v);
            static int (*s_original)(int);
            static int replacement(int x) { return 100 + s_original(x); }
            void game_test_take(void) {
                const point* p = &openrac_game_hook_points[0];
                game_test_print(openrac_game_hook_point_count);
                game_test_print(strcmp(p->name, "Same") == 0 && strcmp(p->signature, "i32(i32)") == 0);
                s_original = (int (*)(int))p->original;
                *p->slot = (void*)replacement;
            }
        """)
        self.assertEqual(out, ["11", "12", "1", "1", "111", "112"])

    def test_copies_under_wraps_of_the_ports_are_one_hook_point(self):
        # The hero's move-state setters: each level's copy is wrapped by the port (hero_grab.c) and
        # all are one hook point. The port's <name> stays and calls <name>__hooked; the mod's
        # original runs the copy that called it, under the port's wrap.
        out = self.run_program({"a.c": """
            extern void test_take(void);
            int func_00100000(int x) { return x + 1; }
            int func_00100100(int x) { return x + 2; }
            int test_main(void) {
                test_print(func_00100000(10));
                test_print(func_00100100(10));
                test_take();
                test_print(func_00100000(10));
                test_print(func_00100100(10));
                return 0;
            }
        """}, places="func_00100000\t0x00100000\t0x40\nfunc_00100100\t0x00100100\t0x40\n",
            config={"libraries": "libraries.tsv", "host_functions": HOST_FUNCTIONS + ["test_take"]},
            extra_files={"libraries.tsv": "# symbol\tlibrary\tname\tport\n"
                                          "func_00100000\tgame\tSame\twrap\n"
                                          "func_00100100\tgame\tSame\twrap\n"
                                          "func_00100000\tgame\tSame\thook\n"
                                          "func_00100100\tgame\tSame\thook\n"},
            host_c="""
            #include <string.h>
            typedef struct { const char* name; const char* symbol; const char* signature; void** slot; void* original; } point;
            extern const point openrac_game_hook_points[];
            extern const int openrac_game_hook_point_count;
            void game_test_print(int v);
            int func_00100000__hooked(int x);
            int func_00100100__hooked(int x);
            int func_00100000(int x) { return 1000 + func_00100000__hooked(x); }  /* the port's wraps */
            int func_00100100(int x) { return 2000 + func_00100100__hooked(x); }
            static int (*s_original)(int);
            static int replacement(int x) { return 100 + s_original(x); }
            void game_test_take(void) {
                const point* p = &openrac_game_hook_points[0];
                game_test_print(openrac_game_hook_point_count);
                game_test_print(strcmp(p->name, "Same") == 0 && strcmp(p->signature, "i32(i32)") == 0);
                s_original = (int (*)(int))p->original;
                *p->slot = (void*)replacement;
            }
        """)
        self.assertEqual(out, ["1011", "2012", "1", "1", "1111", "2112"])


    def test_literal_addresses_reach_the_loaded_levels_globals(self):
        # The NTSC decomp's render_capture_effect_pass read the vendor's salesman flag through
        # *(s32 *)0x1610A8: a literal address in the range the levels move is the same global a
        # name at that address is (OPENRAC_DATA), not the executable's copy under the level. The
        # host's relocation here moves the range up by 0x1000, as a loaded level would.
        out = self.run_program({"a.c": """
            typedef struct { int a; int b; } Pair;
            extern int D_00300010[2];
            extern Pair D_00300100;
            int test_main(void) {
                int *p = (int *)0x00300010;
                *(s32 *)0x00300010 = 5;
                ((int *)0x00300010)[1] = 6;
                ((Pair *)0x00300100)->b = 7;
                *(s32 *)(0x00300100 + 0) = 8;
                *(s32 *)0x00200000 = 9;               /* below the range: as it is */
                test_print(D_00300010[0]);
                test_print(D_00300010[1]);
                test_print(D_00300100.b);
                test_print(D_00300100.a);
                test_print(p[1]);
                test_print(*(s32 *)0x00201000);       /* nothing went to the executable's copy */
                test_print(*(s32 *)0x00200000);
                return 0;
            }
        """}, config={"relocate": [0x300000, 0x400000]}, host_c="""
            gaddr openrac_relocate_low = 0x300000, openrac_relocate_high = 0x400000;
            gaddr openrac_relocate_data(gaddr a) { return a + 0x1000; }
            gaddr openrac_relocate_code(gaddr a) { return a + 0x1000; }
        """)
        self.assertEqual(out, ["5", "6", "7", "8", "6", "0", "9"])
        self.assertEqual(sorted(self.last_report["literal_addresses"]["test_main"]), [
            "0x300010 -> OPENRAC_DATA(0x00300010u)", "0x300010 -> OPENRAC_DATA(0x00300010u)",
            "0x300010 -> OPENRAC_DATA(0x00300010u)", "0x300100 -> OPENRAC_DATA(0x00300100u)",
            "0x300100 -> OPENRAC_DATA(0x00300100u)"])

    def test_a_separate_program_in_its_own_group(self):
        # Up Your Arsenal's menu is a program of its own, loaded over part of
        # the executable: the same address names another function there.
        out = self.run_program({
            "exe.c": """
                int func_00110000(void) { return 1; }
                extern int menu_main(void);
                int test_main(void) { test_print(func_00110000()); test_print(menu_main()); return 0; }
            """,
            "menu/menu.c": """
                int func_00110000(void) { return 2; }
                int menu_main(void) { return func_00110000() * 10; }
            """,
        }, config={"groups": [{"path": "src/menu", "suffix": "menu", "overlay": 100}]})
        self.assertEqual(out, ["1", "20"])

    def test_split_places_twin_counts_with_the_variants_calls(self):
        # The catalogue folds the level copy of an executable function (func_00110080, at 0x300080
        # in level 3) into a folded function (func_00110000) as a variant; engine code calls the
        # executable function by its own name before the folded one (rac1/pal's frame draw: packet
        # calls, then AA_BlurPass). split_places.tsv's fourth column names the twin, so the folded
        # call is the caller's second call to the family (k = 1), not its first.
        rows = "func_00110000\tfunc_L03_00300080\t03:00300080{}\n"
        program = {"a.c": """
            void func_00110000(void) {}
            void func_00110080(void) {}
            void func_L03_00300080(void) {}
            void func_00110100(void) { func_00110080(); func_00110000(); }
            int test_main(void) { test_print(0); return 0; }
        """}
        places = ("func_00110000\texe\t8\t0\t1\t03:00300000,03:00300080\n"
                  "func_00110100\texe\t16\t0\t1\t03:00300100\n")
        for twin, k in (("", 0), ("\tfunc_00110080", 1)):
            out = self.run_program(program, places=places, config={"split_places": "split_places.tsv"},
                                   extra_files={"split_places.tsv": "# function\tvariant\tplaces\ttwin\n"
                                                + rows.format(twin)},
                                   host_c="""
                                       gaddr openrac_guest_nearest(const uint32_t *p, int n, gaddr c) { return 0; }
                                       gaddr openrac_folded_call(const uint32_t *p, int n, gaddr c, uint32_t s, int k) { return 0; }
                                   """)
            self.assertEqual(out, ["0"])
            calls = re.findall(r"openrac_folded_call\(\(const uint32_t\[\]\)\{0x00110000u, [^;]*?, (\d+)\)\)",
                               self.last_generated)
            self.assertEqual(calls, [str(k)], twin or "no twin")

    def test_a_split_row_applies_to_a_function_the_c_spells_otherwise(self):
        # rac1-ntsc's catalogue says FUN_001f96b0 (scale_time) and the C func_001F96B0: the split
        # rows, in the catalogue's spelling, went unused, and each call reached the first copy.
        self.run_program({"a.c": """
            void func_001100AB(void) {}
            void func_L03_003000AB(void) {}
            void func_00110200(void) { func_001100AB(); }
            int test_main(void) { return 0; }
        """}, places=("FUN_001100ab\texe\t8\t0\t1\t03:00300000,03:003000AB\n"
                       "func_00110200\texe\t16\t0\t1\t03:00300100\n"),
            config={"split_places": "split_places.tsv",
                    "names": {"code": [r"^(?:func|FUN)_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$"]}},
            extra_files={"split_places.tsv": "FUN_001100ab\tfunc_L03_003000AB\t03:003000AB\n"},
            host_c="""
                gaddr openrac_guest_nearest(const uint32_t *p, int n, gaddr c) { return 0; }
                gaddr openrac_folded_call(const uint32_t *p, int n, gaddr c, uint32_t s, int k) { return 0; }
            """)
        self.assertIn("openrac_folded_call((const uint32_t[]){0x001100ABu, 0x04300000u, 0x043000ABu}, 3,",
                      self.last_generated)

    def test_a_row_for_no_function_of_the_program_stops_the_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            (base / "split.tsv").write_text("func_00100000\tfunc_L03_00300000\t03:00300000\n"
                                            "func_00100008\tfunc_L03_00300008\t03:00300008\n")
            program = program_module.Program()
            program.places = {"func_00100000": [(3, 0x300010)]}
            self.assertEqual(hostgen.unmatched_rows(program, {"split_places": "split.tsv"}, base),
                             ["split.tsv: func_00100008"])
            # Another program's table: judged where it belongs.
            self.assertEqual(hostgen.unmatched_rows(program, {"split_places": "../split.tsv"}, base), [])


class HandTable(unittest.TestCase):
    """The port's own C by function (hostgen.json "hand", "overrides")."""

    def test_a_row_with_a_program_is_that_programs_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            (home / "boot.c").write_text("boot")
            (home / "front.c").write_text("front")
            table = home / "hand.tsv"
            table.write_text("# comment\nboth\tfront.c\tsrc/front\nboth\tboot.c\tsrc/boot\nalone\tboot.c\n")
            self.assertEqual(hostgen.read_table_of_c(table), {"alone": "boot"})
            self.assertEqual(hostgen.read_table_of_c(table, "src/front"), {"both": "front"})
            self.assertEqual(hostgen.read_table_of_c(table, "src/boot"), {"both": "boot"})

    def test_a_shared_file_is_read_in_the_releases_names(self):
        """hostgen.json "hand_shared": another release's file, its names and addresses this one's."""
        with tempfile.TemporaryDirectory() as tmp:
            home, other = Path(tmp) / "ntsc", Path(tmp) / "pal/hand"
            for folder in (home / "hand", other):
                folder.mkdir(parents=True)
            (other / "a.c").write_text("void func_00100010(void) { D_00200000 = *(int *)0x200004u + 0x2000040; }")
            (home / "hand/own.c").write_text("void func_00100010(void) { D_00200000 = 1; }")
            (home / "hand/hand.tsv").write_text("func_00100020\ta.c\nown\town.c\n")
            (home / "hand/names.tsv").write_text("# file\told\tnew\na.c\tfunc_00100010\tfunc_00100020\n"
                                                 "a.c\tD_00200000\tD_00200080\na.c\t0x00200004\t0x00200084\n"
                                                 "own.c\tD_00200000\tD_00200080\n")
            cfg = {"hand": "hand/hand.tsv", "hand_shared": {"dir": "../pal/hand", "names": "hand/names.tsv"}}
            read = hostgen.read_hand(home, cfg)
            self.assertEqual(read["func_00100020"],
                             "void func_00100020(void) { D_00200080 = *(int *)0x00200084u + 0x2000040; }")
            self.assertEqual(read["own"], "void func_00100010(void) { D_00200000 = 1; }")


class InputsDigest(unittest.TestCase):
    """The fingerprint that lets a build skip a translation it already has."""

    def test_host_dependencies_exclude_frontend_but_keep_translation_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game = root / "game/g"
            game.mkdir(parents=True)
            config = game / "hostgen.json"
            config.write_text("{}")
            cfg = {"sources": [], "includes": [], "symbols": [], "game": "shared",
                   "hand": "hand.tsv", "library_api": "../common/api.custom"}
            (game / "hand.tsv").write_text("answer\t../../external/custom.c\n")
            dependencies = [game / "hand/nested.c", game / "libraries.tsv",
                            root / "external/custom.c", root / "game/common/api.custom",
                            root / "game/shared/host/wrapper.c"]
            for path in dependencies:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("// Original input.\n")
            frontend = root / "game/common/frontend/input.cpp"
            frontend.parent.mkdir(parents=True)
            frontend.write_text("// Frontend.\n")
            first = hostgen.inputs_digest(root, config, cfg, [])
            frontend.write_text("// Changed frontend.\n")
            (game / "profile.cpp").write_text("// Changed native profile.\n")
            self.assertEqual(first, hostgen.inputs_digest(root, config, cfg, []))
            for path in dependencies:
                with self.subTest(path=path):
                    before = hostgen.inputs_digest(root, config, cfg, [])
                    path.write_text("// Changed translation input.\n")
                    self.assertNotEqual(before, hostgen.inputs_digest(root, config, cfg, []))

    def test_changes_with_the_primarys_hand_c_a_release_shares(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game, other = root / "game/g-ntsc", root / "game/g-pal/hand"
            for folder in (game / "hand", other):
                folder.mkdir(parents=True)
            config = game / "hostgen.json"
            config.write_text("{}")
            (game / "hand/hand.tsv").write_text("func_00100020\ta.c\n")
            (game / "hand/names.tsv").write_text("a.c\tfunc_00100010\tfunc_00100020\n")
            (other / "a.c").write_text("void func_00100010(void) {}\n")
            cfg = {"sources": [], "includes": [], "symbols": [], "hand": "hand/hand.tsv",
                   "hand_shared": {"dir": "../g-pal/hand", "names": "hand/names.tsv"}}
            for path in (other / "a.c", game / "hand/names.tsv"):
                with self.subTest(path=path.name):
                    before = hostgen.inputs_digest(root, config, cfg, [])
                    path.write_text(path.read_text() + "\n")
                    self.assertNotEqual(before, hostgen.inputs_digest(root, config, cfg, []))

    def test_changes_with_what_hostgen_reads(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, game = Path(tmp) / "decomp", Path(tmp) / "game" / "g"
            (source / "src").mkdir(parents=True)
            (source / "include").mkdir()
            (source / "asm").mkdir()
            game.mkdir(parents=True)
            (source / "src" / "a.c").write_text("int a(void) { return 1; }\n")
            (source / "asm" / "big.s").write_text("nop\n")
            config = game / "hostgen.json"
            config.write_text("{}")
            cfg = {"sources": ["src"], "includes": ["include"], "symbols": []}
            first = hostgen.inputs_digest(source, config, cfg, [])
            self.assertEqual(first, hostgen.inputs_digest(source, config, cfg, []))
            # What it does not read leaves it as it is.
            (source / "asm" / "big.s").write_text("nop\nnop\n")
            self.assertEqual(first, hostgen.inputs_digest(source, config, cfg, []))
            # The C, the game's configuration and the options change it.
            (source / "src" / "a.c").write_text("int a(void) { return 2; }\n")
            second = hostgen.inputs_digest(source, config, cfg, [])
            self.assertNotEqual(first, second)
            config.write_text('{"x": 1}')
            self.assertNotEqual(second, hostgen.inputs_digest(source, config, cfg, []))
            self.assertNotEqual(
                hostgen.inputs_digest(source, config, cfg, []), hostgen.inputs_digest(source, config, cfg, ["src/a.c"])
            )

    def test_changes_with_the_ports_headers_in_another_versions_folder(self):
        # hostgen.json "headers" can name another version's copies (rac3-ntsc reads
        # ../rac3-pal/headers): an edit there must not reuse the C written from the old header.
        with tempfile.TemporaryDirectory() as tmp:
            source, game = Path(tmp) / "decomp", Path(tmp) / "game" / "g-ntsc"
            (source / "src").mkdir(parents=True)
            game.mkdir(parents=True)
            (source / "src" / "a.c").write_text("int a(void) { return 1; }\n")
            header = Path(tmp) / "game" / "g-pal" / "headers" / "vu0.h"
            header.parent.mkdir(parents=True)
            header.write_text("// The port's header.\n")
            config = game / "hostgen.json"
            config.write_text("{}")
            cfg = {"sources": ["src"], "includes": [], "symbols": [], "headers": "../g-pal/headers"}
            before = hostgen.inputs_digest(source, config, cfg, [])
            header.write_text("// The port's header, changed.\n")
            self.assertNotEqual(before, hostgen.inputs_digest(source, config, cfg, []))

    def test_changes_with_the_assembly_and_disc_it_translates(self):
        # With the assembly stage on, the assembly the setup wrote and the player's disc are
        # inputs too: a new setup, or a disc set up after a build, must not reuse the old C.
        with tempfile.TemporaryDirectory() as tmp:
            source, game = Path(tmp) / "decomp", Path(tmp) / "game" / "g"
            (source / "src").mkdir(parents=True)
            (source / "asm").mkdir()
            game.mkdir(parents=True)
            (source / "src" / "a.c").write_text("int a(void) { return 1; }\n")
            (source / "asm" / "f.s").write_text("nop\n")
            disc = Path(tmp) / "disc.iso"
            disc.write_bytes(b"\0" * 16)
            config = game / "hostgen.json"
            config.write_text("{}")
            cfg = {"sources": ["src"], "includes": [], "symbols": [],
                   "asm": {"enabled": True, "dirs": ["asm"]}}
            first = hostgen.inputs_digest(source, config, cfg, [])
            (source / "asm" / "f.s").write_text("nop\nnop\n")
            second = hostgen.inputs_digest(source, config, cfg, [])
            self.assertNotEqual(first, second)
            off = {**cfg, "asm": {**cfg["asm"], "enabled": False}}
            self.assertNotEqual(second, hostgen.inputs_digest(source, config, off, []))
            with_disc = {**cfg, "asm": {**cfg["asm"], "retail": {"image": str(disc)}}}
            third = hostgen.inputs_digest(source, config, with_disc, [])
            self.assertNotEqual(second, third)
            disc.write_bytes(b"\0" * 32)
            self.assertNotEqual(third, hostgen.inputs_digest(source, config, with_disc, []))

    def test_changes_when_a_disc_named_relative_to_the_decompilation_is_set_up(self):
        # rac2's hostgen.json names the executable and the level dumps relative to the
        # decompilation ("baserom/..."), as asmc.retail_source reads them: adding them after a
        # first build must change the fingerprint, or the stub-only C is kept.
        with tempfile.TemporaryDirectory() as tmp:
            source, game = Path(tmp) / "decomp", Path(tmp) / "game" / "g"
            (source / "src").mkdir(parents=True)
            game.mkdir(parents=True)
            (source / "src" / "a.c").write_text("int a(void) { return 1; }\n")
            config = game / "hostgen.json"
            config.write_text("{}")
            cfg = {"sources": ["src"], "includes": [], "symbols": [],
                   "asm": {"enabled": True, "dirs": [],
                           "retail": {"exe": "baserom/GAME.EXE", "dump": "baserom/levels"}}}
            before = hostgen.inputs_digest(source, config, cfg, [])
            (source / "baserom" / "levels" / "level_00").mkdir(parents=True)
            (source / "baserom" / "GAME.EXE").write_bytes(b"\0" * 16)
            with_exe = hostgen.inputs_digest(source, config, cfg, [])
            self.assertNotEqual(before, with_exe)
            (source / "baserom" / "levels" / "level_00" / "code.bin").write_bytes(b"\0" * 8)
            self.assertNotEqual(with_exe, hostgen.inputs_digest(source, config, cfg, []))

    def test_kept_hashes_give_the_same_fingerprint_and_follow_changes(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, game = Path(tmp) / "decomp", Path(tmp) / "game" / "g"
            (source / "src").mkdir(parents=True)
            game.mkdir(parents=True)
            unit = source / "src" / "a.c"
            unit.write_text("int a(void) { return 1; }\n")
            config = game / "hostgen.json"
            config.write_text("{}")
            cache = Path(tmp) / "gen" / "inputs.cache"
            cfg = {"sources": ["src"], "includes": [], "symbols": []}
            plain = hostgen.inputs_digest(source, config, cfg, [])
            # A file changed just before it was read is hashed again next time (its time could be
            # that of a change made just after).
            self.assertEqual(plain, hostgen.inputs_digest(source, config, cfg, [], cache=cache))
            hostgen.save_input_cache(cache)
            self.assertNotIn(str(unit), pickle.loads(cache.read_bytes()))
            with mock.patch.object(hostgen, "_SETTLED_NS", -10 ** 18):
                self.assertEqual(plain, hostgen.inputs_digest(source, config, cfg, [], cache=cache))
                # Only a translation writes the hashes down (save_input_cache).
                self.assertNotIn(str(unit), pickle.loads(cache.read_bytes()))
                hostgen.save_input_cache(cache)
                self.assertIn(str(unit), pickle.loads(cache.read_bytes()))
                with mock.patch.object(hostgen, "_file_sha256", return_value=b"x" * 32) as read:
                    self.assertEqual(plain, hostgen.inputs_digest(source, config, cfg, [], cache=cache))
                    self.assertNotIn(str(unit), [c.args[0] for c in read.call_args_list])
                # The same size and time, other bytes: its change time says so (not on Windows,
                # whose st_ctime is the creation's).
                stat = unit.stat()
                unit.write_text("int a(void) { return 2; }\n")
                if os.name != "nt":
                    os.utime(unit, ns=(stat.st_atime_ns, stat.st_mtime_ns))
                changed = hostgen.inputs_digest(source, config, cfg, [], cache=cache)
                self.assertNotEqual(plain, changed)
                self.assertEqual(changed, hostgen.inputs_digest(source, config, cfg, []))
                # A cache it cannot read is no cache.
                cache.write_bytes(b"not a pickle")
                self.assertEqual(changed, hostgen.inputs_digest(source, config, cfg, [], cache=cache))


class ProtosInclude(unittest.TestCase):
    def test_a_second_executables_unit_names_its_own_protos(self):
        # The game's library has the first program's generated folder on its include path: a unit
        # of the multiplayer executable in gen/mp/mp_core/ must name gen/mp/game_protos.h itself.
        text = '#include "openrac/guest.h"\n#include "game_protos.h"\n'
        was = hostgen.program_module.NAME_PREFIX
        try:
            hostgen.program_module.set_name_prefix("mp_")
            self.assertIn('#include "../../game_protos.h"', hostgen.protos_include(text, "mp_core/libc/abort.c"))
            self.assertIn('#include "../../game_protos.h"', hostgen.protos_include(text, "levels/39/a.c"))
            self.assertEqual(hostgen.protos_include(text, "top.c"), text)
            hostgen.program_module.set_name_prefix("")
            self.assertEqual(hostgen.protos_include(text, "mp_core/libc/abort.c"), text)
        finally:
            hostgen.program_module.set_name_prefix(was)


class SupersededDeclarations(unittest.TestCase):
    def test_header_declaration_a_definition_contradicts_takes_its_prototype(self):
        # Other files that take f from the header still have it, now with its real type.
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / "include").mkdir()
            (root / "include/h.h").write_text("int keep;\nextern void f(void *, int);\nint tail;\n")
            text = '#include "include/h.h"\nvoid f(int *p, int n) {\n}\n'
            err = ("a.c:2:6: error: conflicting types for 'f'\n"
                   "include/h.h:2:13: note: previous declaration is here\n")
            done = clangast.drop_superseded_declarations(root, "a.c", text, err)
            self.assertEqual(len(done), 1)
            self.assertEqual((root / "include/h.h").read_text(), "int keep;\nvoid f(int *p, int n);\nint tail;\n")

    def test_a_definition_over_several_lines_still_drops_the_declaration(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / "include").mkdir()
            (root / "include/h.h").write_text("extern void f(void *, int);\n")
            text = '#include "include/h.h"\nvoid f(int *p,\n       int n) {\n}\n'
            err = ("a.c:2:6: error: conflicting types for 'f'\n"
                   "include/h.h:1:13: note: previous declaration is here\n")
            clangast.drop_superseded_declarations(root, "a.c", text, err)
            self.assertEqual((root / "include/h.h").read_text(), "\n")


class CandidateStatics(unittest.TestCase):
    def test_two_candidates_keep_their_own_static_helpers(self):
        from translator.csource import prep
        a = "static int sign(float f) { return f < 0; }\nint fa(float x) { return sign(x); }\n"
        b = "static int sign(float f) { return f <= 0; }\nstatic int table[2];\nint fb(float x) { return sign(x) + table[0]; }\n"
        a2, b2 = prep.own_statics(a, "_hc1"), prep.own_statics(b, "_hc2")
        self.assertIn("static int sign_hc1(float f)", a2)
        self.assertIn("return sign_hc1(x)", a2)
        self.assertIn("static int sign_hc2(float f)", b2)
        self.assertIn("static int table_hc2[2]", b2)
        self.assertIn("table_hc2[0]", b2)
        self.assertIn("int fb(float x)", b2)


class SharedLibraries(unittest.TestCase):
    def test_header_and_table_agree(self):
        game = HERE.parent.parent / "game" / "common"
        names = [line.split("\t")[0] for line in (game / "libraries.tsv").read_text().splitlines()
                 if line.strip() and not line.startswith("#")]
        header = (game / "include" / "openrac" / "game_lib.h").read_text()
        for name in names:
            with self.subTest(name):
                self.assertIn(f" openrac_lib_{name}(", header)
        # Functions only: the header also declares the library's variables (gs_images_parked).
        self.assertEqual(len(re.findall(r" openrac_lib_\w+\(", header)), len(names))


class RowsWithoutFunction(unittest.TestCase):
    def test_a_row_must_name_a_function(self):
        # A row that binds nothing would leave the console C running (or a wrap lost) without a
        # word: hostgen lists it and fails.
        from translator.catalogue.program import Function, Program
        program = Program()
        program.functions["func_00100000"] = Function("func_00100000", None)
        program.wrap = {"func_00100000", "func_00100100"}
        program.hook = {"func_00100200": "Hook"}
        self.assertEqual(hostgen.rows_without_function(program, {"func_00100000": ("X", ""),
                                                                 "func_00100300": ("Y", "")}),
                         ["func_00100100", "func_00100200", "func_00100300"])


class VariantCalls(unittest.TestCase):
    def unit(self, places: dict, shared_level=None):
        from translator.lower.lower import Unit
        from translator.catalogue.program import Program
        program = Program()
        program.code_names = [re.compile(r"^func_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$")]
        program.places.update(places)
        program.relocate = (0x0015F000, 0x00400000)
        program.sizes = {"func_L04_00419918": 0x40}
        unit = Unit.__new__(Unit)
        unit.program = program
        unit.fn = type("Fn", (), {"code": "func_L04_00419918"})()
        unit._shared_level = lambda: shared_level
        return unit

    def test_a_callee_only_some_levels_list_is_reached_through_the_callers_copy(self):
        unit = self.unit({"func_L04_00419918": [(4, 0x00419918), (11, 0x00420000)],
                          "func_L04_0043ABE0": [(4, 0x0043ABE0)]})
        self.assertEqual(unit._variant_call("func_L04_0043ABE0"), (4, 0x00419918, 0x40, 0x0043ABE0))

    def test_a_callee_in_every_level_of_the_caller_is_an_ordinary_call(self):
        unit = self.unit({"func_L04_00419918": [(4, 0x00419918), (11, 0x00420000)],
                          "func_L04_0043ABE0": [(4, 0x0043ABE0), (11, 0x00440000)]})
        self.assertIsNone(unit._variant_call("func_L04_0043ABE0"))

    def test_a_caller_in_one_level_is_an_ordinary_call(self):
        unit = self.unit({"func_L04_00419918": [(4, 0x00419918)], "func_L04_0043ABE0": [(4, 0x0043ABE0)]})
        self.assertIsNone(unit._variant_call("func_L04_0043ABE0"))

    def test_no_copy_to_measure_from_in_the_callers_own_level(self):
        unit = self.unit({"func_L04_00419918": [(4, 0x00419918), (11, 0x00420000)],
                          "func_L04_0043ABE0": [(11, 0x0043ABE0)]}, shared_level=4)
        self.assertIsNone(unit._variant_call("func_L04_0043ABE0"))


class Places(unittest.TestCase):
    def test_a_level_copys_mixed_call_uses_the_selected_callees_register_thunk(self):
        # RAC2's shared sign-band callback reaches a nine-argument helper in Boldan,
        # but a six-integer helper in the Museum. Windows x64's sixth positional
        # argument is a float; the Museum wants the sixth integer, the object.
        for executable in (0, 0x00200000):
            with self.subTest(executable=executable), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "calls.tsv").write_text(
                    "func_L13_0040DE50\tfunc_L13_0040DFC0\t13\t0040DE50\t228\t0040DFC0\t"
                    f"{executable:08X}\n")
                out = self.generate(root,
                    "void func_L13_0040DFC0(char *p, int t, float s, int c, int f, float r, float a, int m, char *o) {}\n"
                    "void func_L30_00417120(int a, int b, int c, int d, int e, char *object) { object[0] = 7; }\n"
                    "void func_L13_0040DE50(char *object) {\n"
                    "  func_L13_0040DFC0(object + 16, 5, 1.0f, 95, 3, -0.067f, 1.0f, 2, object);\n}\n",
                    "func_L13_0040DE50\tshared\t228\tcaller\t2\t13:0040DE50,30:00416FB0\n"
                    "func_L13_0040DFC0\tlevel\t200\thelper\t1\t13:0040DFC0\n"
                    "func_L30_00417120\tlevel\t200\tmuseum\t1\t30:00417120\n",
                    {"call_copies": "calls.tsv"})
                text = (out / "a.c").read_text()
                self.assertIn("openrac_guest_call_regs(", text)
                self.assertIn("openrac_call_in_copy(13, 0x0040DE50u, 228u, openrac_self_, 0x0040DFC0u)", text)
                self.assertIn("(const uint64_t[8]){openrac_a0_, openrac_a1_, openrac_a3_, openrac_a4_, openrac_a7_, openrac_a8_,", text)
                self.assertIn("(const float[8]){openrac_a2_, openrac_a5_, openrac_a6_,", text)
                if executable:
                    self.assertIn("openrac_guest_overlay() == OPENRAC_OVERLAY_EXE ? (gaddr)0x00200000u", text)

    def test_a_call_copy_row_answers_the_executables_own_target(self):
        # USA v2.00's func_002B5B38, translated from the executable, calls its own func_002E8010
        # where every level's copy calls v1.01's func_002E71B8 (func_L00_00362138 there).
        import re
        from translator.catalogue.program import Program, call_copy, read_call_copies
        program = Program()
        program.code_names = [re.compile(r"^func_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$")]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "calls.tsv"
            path.write_text("func_002B5B38\tfunc_L00_00362138\t0\t0032C858\t984\t00362138\t002E8010\n"
                            "func_002B5B38\tfunc_L00_00370E08\t0\t0032C858\t984\t00370E08\t00000000\n")
            read_call_copies(path, program)
        row = (0, 0x0032C858, 984, 0x00362138, 0x002E8010)
        # An assembly translation's jal, by its target in the executable's copy.
        self.assertEqual(call_copy(program, "func_002B5B38", "func_002E8010", 0x002E8010), row)
        self.assertEqual(call_copy(program, "func_002B5B38", "func_L00_00362138"), row)
        # C that names the executable's function keeps it: there it is a twin of the levels'.
        self.assertIsNone(call_copy(program, "func_002B5B38", "func_002E8010"))
        self.assertIsNone(call_copy(program, "func_002B5B38", "func_002F6220", 0x002F6220))

    def test_a_misnamed_call_copy_is_never_an_executable_function(self):
        # func_L01_004CDC38 clears its buffer with the executable's memset (func_0011A264) and
        # measures with the level's wrapper (call_copies.tsv lists only that jal): the clears took
        # the wrapper's row and ran the width measure, leaving stack garbage in the text.
        import re
        from translator.catalogue.program import Program, call_copy, read_call_copies
        program = Program()
        program.code_names = [re.compile(r"^func_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$")]
        program.places = {"func_L01_004CDC38": [(1, 0x004CDC38), (24, 0x004B2AA8)]}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "calls.tsv"
            path.write_text("func_L01_004CDC38\tfunc_L01_00412708\t1\t004CDC38\t620\t00412708\t00000000\t80,113,130\n")
            read_call_copies(path, program)
        self.assertIsNone(call_copy(program, "func_L01_004CDC38", "func_0011A264"))

    def test_a_translated_copys_call_keeps_the_float_its_callee_returns(self):
        # Up Your Arsenal's func_L01_00516220, the levels' copies of a front-end function in
        # assembly, returns the float its copy's own call returns (call_copies.tsv): read as an
        # integer, as no read of $f0 follows the jal, the caller returned the $f0 it had before.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            for d in ("include", "src", "asm"):
                (src / d).mkdir(parents=True)
            (src / "include" / "common.h").write_text(COMMON_H)
            (src / "src" / "a.c").write_text(
                '#include "common.h"\n'
                "float func_L01_00410000(void) { return 2.0f; }\n"
                "float func_L08_00420000(void) { return 3.0f; }\n"
                'INCLUDE_ASM("asm", func_L01_00400000);\n')
            (src / "asm" / "func_L01_00400000.s").write_text(assembler.assemble("func_L01_00400000", 0x00400000, """
                addiu $29, $29, -16
                sd $31, 0($29)
                jal func_L01_00410000
                nop
                ld $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """, {"func_L01_00410000": 0x00410000}))
            (src / "functions.tsv").write_text(
                "func_L01_00400000\tshared\t28\tfp\t2\t01:00400000,08:003E0000\n"
                "func_L01_00410000\tlevel\t8\tfp2\t1\t01:00410000\n"
                "func_L08_00420000\tlevel\t8\tfp3\t1\t08:00420000\n")
            (root / "calls.tsv").write_text(
                "func_L01_00400000\tfunc_L01_00410000\t1\t00400000\t28\t00410000\t00000000\t2\n"
                "func_L01_00400000\tfunc_L08_00420000\t8\t003E0000\t28\t00420000\t00000000\t2\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": ["include", "src"], "places": "functions.tsv",
                "relocate": [0x15F000, 0x500000], "call_copies": "calls.tsv", **ASM_CONFIG}))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src),
                                           "--out", str(out), "--jobs", "1", "--quiet"]), 0)
            text = "\n".join(p.read_text() for p in out.glob("*.c"))
        call = "openrac_call_in_copy(1, 0x00400000u, 28u, openrac_self_, 0x00410000u)"
        self.assertRegex(text, re.escape(call) + r"[^;]*&fr_, 1\); f0 = fr_; \}")
        self.assertRegex(text, r"f0 = GFN\(float \(\*\)\([^;]*" + re.escape(call))

    def test_place_levels_names_another_executables_function_after_its_place_here(self):
        # Up Your Arsenal's multiplayer executable loads levels 39-53. rac3-decomp names the engine
        # code they share with the story after its first place, level 1's: that C is written with
        # the story's addresses (#1408: it wrote level 1's globals into the multiplayer core's data).
        from translator.catalogue.program import Program, keep_place_levels
        program = Program()
        program.places["func_L01_00400000"] = [(1, 0x00400000), (2, 0x003F0000), (39, 0x00510000),
                                               (40, 0x00460000)]
        program.places["func_L01_00410000"] = [(1, 0x00410000), (2, 0x00400000)]
        program.places["func_L39_00500000"] = [(39, 0x00500000), (40, 0x00450000)]
        # A front end's function, named after its first place by read_places.
        program.places["func_L01_00420000"] = [(1, 0x00420000), (39, 0x00520000)]
        program.kind_renames["func_00392DF0"] = "func_L01_00420000"
        program.sizes["func_L01_00400000"] = 28
        program.place_levels = frozenset(range(39, 54))
        renames = keep_place_levels(program)
        self.assertEqual(renames, {"func_L01_00400000": "func_L39_00510000",
                                   "func_L01_00420000": "func_L39_00520000"})
        self.assertEqual(program.places, {
            "func_L39_00510000": [(39, 0x00510000), (40, 0x00460000)],
            "func_L39_00500000": [(39, 0x00500000), (40, 0x00450000)],
            "func_L39_00520000": [(39, 0x00520000)]})
        self.assertEqual(program.sizes["func_L39_00510000"], 28)
        self.assertEqual(program.kind_renames["func_00392DF0"], "func_L39_00520000")
        self.assertEqual(program.kind_renames["func_L01_00400000"], "func_L39_00510000")

    def test_place_levels_names_the_executables_function_by_a_level_name_below_its_programs(self):
        # rac3-decomp's level 39 C calls the multiplayer core's functions as func_L39_<address>
        # (func_L39_0011D534 is memset): an address below every level's program ("relocate") is the
        # executable's function there, not a level 39 function with no code, which did nothing.
        from translator.catalogue.program import Program
        program = Program()
        program.relocate = [0x00241A00, 0x00700000]
        self.assertEqual(program.code_places("func_L39_0011D534"), [(39, 0x0011D534)])
        program.place_levels = frozenset(range(39, 54))
        self.assertEqual(program.code_places("func_L39_0011D534"), [(-1, 0x0011D534)])
        self.assertEqual(program.code_places("func_L39_00500000"), [(39, 0x00500000)])
        program.by_place[(-1, 0x0011D534)] = "func_0011D534"
        self.assertEqual(program.canonical("func_L39_0011D534"), "func_0011D534")

    def test_a_gp_slot_follows_the_programs_gp(self):
        # rac3-decomp's D_XXXXXXXX_sda names a $gp slot by its address under the story's $gp
        # (0x001DC8B0); the multiplayer executable's $gp is 0x00247FC0, so D_001E1B48_sda is its
        # 0x0024D258 (the story's address is the multiplayer core's own data).
        from translator.catalogue.program import Program
        program = Program()
        self.assertEqual(program.data_address("D_001E1B48_sda"), 0x001E1B48)
        program.sda = (0x001DC8B0, 0x00247FC0)
        self.assertEqual(program.data_address("D_001E1B48_sda"), 0x0024D258)
        self.assertEqual(program.data_address("D_001DA700_sda"), 0x00245E10)
        self.assertEqual(program.data_address("D_001E1B48"), 0x001E1B48)

    def test_place_levels_keeps_the_variants_split_off_in_its_levels(self):
        # split_places.tsv gives func_L01_00422FE0's multiplayer copy a variant of its own
        # (func_L39_005189F8): the name keeps no place here, and is called through its variants.
        from translator.catalogue.program import Program, foreign_level, keep_place_levels, split_places
        program = Program()
        program.places["func_L01_00422FE0"] = [(1, 0x00422FE0), (10, 0x004066B0), (39, 0x005189F8)]
        split_places(program, "func_L01_00422FE0", "func_L10_004066B0", [(10, 0x004066B0)])
        split_places(program, "func_L01_00422FE0", "func_L39_005189F8", [(39, 0x005189F8)])
        program.place_levels = frozenset(range(39, 54))
        self.assertEqual(keep_place_levels(program), {})
        self.assertEqual(program.places, {"func_L39_005189F8": [(39, 0x005189F8)]})
        self.assertEqual(program.splits, {"func_L01_00422FE0": [(39, 0x005189F8)]})
        self.assertEqual(program.split_parent, {"func_L39_005189F8": "func_L01_00422FE0"})
        # A call of the name is a call of the variants there, for the report: this program has no C of
        # the name itself, and it counted as a stub that does nothing.
        from translator.lower.lower import Unit
        unit = Unit.__new__(Unit)
        unit.program = program
        program.by_place = {(39, 0x005189F8): "func_L39_005189F8"}
        places = program.splits["func_L01_00422FE0"]
        self.assertEqual(unit._run_at("func_L01_00422FE0", places), {"func_L39_005189F8"})
        self.assertEqual(unit._run_at("func_L39_005189F8", places), {"func_L39_005189F8"})
        self.assertIsNone(foreign_level(program, "func_L01_00422FE0"))
        self.assertEqual(foreign_level(program, "func_L01_00430110"), 1)
        self.assertEqual(program.code_places("func_L01_00430110"), [])

    def test_without_place_levels_every_level_is_the_programs(self):
        from translator.catalogue.program import Program, keep_place_levels
        program = Program()
        program.places["func_L01_00400000"] = [(1, 0x00400000), (39, 0x00510000)]
        self.assertEqual(keep_place_levels(program), {})
        self.assertEqual(program.places["func_L01_00400000"], [(1, 0x00400000), (39, 0x00510000)])

    def test_place_levels_leaves_out_another_executables_level_units(self):
        cfg = {"place_levels": [39, 40]}
        self.assertTrue(hostgen.other_levels_unit("src/levels/shared/L01_0041BFE8.c", cfg))
        self.assertTrue(hostgen.other_levels_unit("src/levels/01_veldin/L01_0041BFE8.c", cfg))
        self.assertTrue(hostgen.other_levels_unit("src/us/levels/func_L01_002F7930.c", cfg))
        self.assertTrue(hostgen.other_levels_unit("src/us/levels/func_U_L36_0031D218.c", cfg))
        self.assertFalse(hostgen.other_levels_unit("src/us/levels/func_L39_0054D478.c", cfg))
        self.assertFalse(hostgen.other_levels_unit("src/levels/shared/L39_005A8D48.c", cfg))
        self.assertFalse(hostgen.other_levels_unit("src/levels/39_multiplayer_menu/5A0000.c", cfg))
        self.assertFalse(hostgen.other_levels_unit("src/mp_core/libc/abort.c", cfg))
        self.assertFalse(hostgen.other_levels_unit("src/levels/shared/L01_0041BFE8.c", {}))

    def test_place_levels_finds_another_executables_level_in_a_translation(self):
        from translator.catalogue.program import Program
        program = Program()
        program.place_levels = frozenset(range(39, 54))
        text = ("void mp_func_L39_00500000(void)\n{\n"
                "    (GREF(s32, OPENRAC_LDATA(1, 0x001DFD00u)) = (s32)(0));\n"
                "    (GREF(s32, OPENRAC_LDATA(39, 0x0024BD58u)) = (s32)(0));\n"
                "    mp_func_L01_00410000();\n"
                "    mp_func_L40_00450000();\n"
                "    GFN(void (*)(int), openrac_call_in_copy(1, 0x0041BFE8u, 388u, openrac_self_, 0x0041D150u))(0);\n"
                "}\n")
        self.assertEqual(hostgen.other_level_references(program, text), [
            "place_levels: mp_func_L39_00500000: OPENRAC_LDATA(1, 0x001DFD00u) is level 1's, which this "
            "executable does not load",
            "place_levels: mp_func_L39_00500000: mp_func_L01_00410000 is level 1's, which this executable "
            "does not load",
            "place_levels: mp_func_L39_00500000: openrac_call_in_copy(1, 0x0041BFE8u is level 1's, which "
            "this executable does not load"])
        program.place_levels = None
        self.assertEqual(hostgen.other_level_references(program, text), [])

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_place_levels_translates_another_executables_copies_from_their_place(self):
        # The multiplayer menus' entry calls the story's func_L01_0041BFE8 at its level 39 place:
        # that C is not this executable's, so the call goes to the function at that place here.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L01_00400000.c").write_text(
                "extern int D_L01_001DFD00;\n"
                "void func_L01_00400000(void) { D_L01_001DFD00 = 0; }\n")
            # A per-caller alias (func_L01_00400000_00500020) is the same function.
            (src / "src" / "levels" / "shared" / "L39_00500000.c").write_text(
                "extern void func_L01_00400000(void);\n"
                "extern void func_L01_00400000_00500020(void);\n"
                "void func_L39_00500000(void) { func_L01_00400000(); }\n"
                "void func_L39_00500020(void) { func_L01_00400000_00500020(); }\n")
            (src / "functions.tsv").write_text(
                "func_L01_00400000\tshared\t12\tfp\t2\t01:00400000,39:00510000\n"
                "func_L39_00500000\tlevel\t16\tfp2\t1\t39:00500000\n"
                "func_L39_00500020\tlevel\t16\tfp3\t1\t39:00500020\n"
                "func_L39_00500100\tlevel\t16\tfp4\t1\t39:00500100\n")
            # So is a variable that names its code (func_L39_00611AC8 calls func_L01_00519990 so).
            (src / "src" / "levels" / "shared" / "L39_00500100.c").write_text(
                "extern unsigned char func_L01_00400000[];\n"
                "void func_L39_00500100(void) { ((void (*)(void))func_L01_00400000)(); }\n")
            cfg = {"sources": ["src"], "includes": [], "places": "functions.tsv", "place_levels": [39],
                   "places_are_functions": True, "relocate": [0x241E00, 0x700000]}
            (root / "hostgen.json").write_text(json.dumps(cfg))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src),
                                           "--out", str(out), "--jobs", "1", "--quiet"]), 0)
            self.assertFalse((out / "levels" / "shared" / "L01_00400000.c").exists())
            text = (out / "levels" / "shared" / "L39_00500000.c").read_text()
            self.assertIn("func_L39_00510000", text)
            self.assertNotIn("L01", text)
            self.assertNotIn("0x001DFD00", (out / "functions.c").read_text())
            text = (out / "levels" / "shared" / "L39_00500100.c").read_text()
            self.assertIn("0x00510000", text)
            self.assertNotIn("0x00400000", text)

            # A function of this executable's levels that names another's global is refused.
            (src / "src" / "levels" / "shared" / "L39_00500000.c").write_text(
                "extern int D_L01_001DFD00;\n"
                "void func_L39_00500000(void) { D_L01_001DFD00 = 0; }\n")
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                rc = hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src),
                                   "--out", str(out), "--jobs", "1", "--quiet"])
            self.assertEqual(rc, 1)
            self.assertIn("func_L39_00500000: D_L01_001DFD00 is level 1's", err.getvalue())
            self.assertIn('"from_assembly"', err.getvalue())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_placed_function_only_named_has_code_at_its_place(self):
        # func_L19_003336C8 hands func_L19_003339D0 to a loop and no instruction calls it: declared
        # in C with no body, it is still a function the disc has.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L19_00500000.c").write_text(
                "extern void func_L19_00500100(int);\n"
                "extern void func_L19_00500200(void (*)(int));\n"
                "void func_L19_00500000(void) { func_L19_00500200(func_L19_00500100); }\n")
            (src / "functions.tsv").write_text("".join(
                f"func_L19_{a}\tlevel\t16\tfp{a}\t1\t19:{a}\n" for a in ("00500000", "00500100")))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv", "places_are_functions": True}))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src),
                                           "--out", str(out), "--jobs", "1", "--quiet"]), 0)
            places = json.loads((out / "report.json").read_text())["without_c_places"]
            self.assertEqual(places["func_L19_00500100"]["kind"], "asm")
            # The catalogue does not place this one: only its declaration names it.
            self.assertEqual(places["func_L19_00500200"]["kind"], "no-c")

    def test_an_executable_function_the_levels_carry_keeps_its_address(self):
        import re
        from translator.catalogue.program import Program
        program = Program()
        program.code_names = [re.compile(r"^func_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$")]
        program.places["func_001E94E8"] = [(0, 0x001EB1B0), (1, 0x0020CD30)]
        program.places["func_L00_001EB0B0"] = [(0, 0x001EB0B0), (1, 0x0020CCB0)]
        self.assertEqual(program.code_places("func_001E94E8"),
                         [(-1, 0x001E94E8), (0, 0x001EB1B0), (1, 0x0020CD30)])
        self.assertEqual(program.code_places("func_L00_001EB0B0"), [(0, 0x001EB0B0), (1, 0x0020CCB0)])
        self.assertEqual(program.code_places("func_00112380"), [(-1, 0x00112380)])

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_level_function_takes_its_levels_place_of_a_global(self):
        # USA v2.00's func_L00_00362138 is v1.01's func_002E71B8, whose C says the executable's
        # D_001B87C0: level 0's build put that datum at 0x001BCA40 (the derived table's level_data).
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "a.c").write_text(
                "extern int D_001B87C0;\n"
                "int func_L00_00420000(void) { return D_001B87C0; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00420000\tshared\t4\tfingerprint\t2\t00:00420000,01:00430000\n")
            (root / "derived.json").write_text(json.dumps({
                "values": {"D_001B87C0": "0x001b87c0"}, "level_data": {"0": {"D_001B87C0": "0x001bca40"}}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "derived.json")], "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("OPENRAC_LDATA(0, 0x001BCA40u)", (out / "game" / "a.c").read_text())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_function_declared_by_a_datums_name_has_its_levels_address(self):
        # rac3's func_L39_004F2200 hands on D_L39_004F2398, which its C declares as a function: a routine only the
        # release's level data places.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "a.c").write_text(
                "extern void D_L00_00410398(void);\nextern void func_00100000(void *);\n"
                "void func_L00_00420000(void) { func_00100000((void *)D_L00_00410398); }\n")
            (src / "functions.tsv").write_text("func_L00_00420000\tshared\t4\tfingerprint\t1\t00:00420000\n")
            (root / "derived.json").write_text(json.dumps({"values": {}, "level_data": {"0": {"D_L00_00410398": "0x00410198"}}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "derived.json")], "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertRegex((out / "game" / "a.c").read_text(), r"0x0*410198u?")

            # With C at that place, under the name the catalogue has there, the run reaches it: a stub of no code
            # is counted for the datum's name otherwise.
            (src / "src" / "game" / "b.c").write_text("int func_L00_00410198(void) { return 7; }\n")
            with (src / "functions.tsv").open("a") as rows:
                rows.write("func_L00_00410198\tshared\t4\tfingerprint\t1\t00:00410198\n")
            out = root / "gen2"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            calls = json.loads((out / "report.json").read_text())["call_graph"]["func_L00_00420000"]
            self.assertIn("func_L00_00410198", calls)
            self.assertNotIn("D_L00_00410398", calls)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_level_function_takes_its_levels_place_of_a_global_by_another_name(self):
        # PAL's func_L00_00329930 is v1.01's func_002B1C20, whose C reads g_ground_check_inhibit
        # as ref_L00_00327858_02, the executable's 0x001A8D50: level 0's build put that datum at
        # 0x001A9070. Level 0's 0x001A8D50 is text.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "a.c").write_text(
                "extern int ref_L00_00327858_02;\n"
                "int func_L00_00420000(void) { return ref_L00_00327858_02; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00420000\tshared\t4\tfingerprint\t2\t00:00420000,01:00430000\n")
            (root / "derived.json").write_text(json.dumps({
                "values": {"ref_L00_00327858_02": "0x001a8d50"},
                "level_data": {"0": {"D_001A8D50": "0x001a9070"}}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "derived.json")], "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("OPENRAC_LDATA(0, 0x001A9070u)", (out / "game" / "a.c").read_text())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_release_reads_another_levels_file_by_the_functions_own_level(self):
        # NTSC-U's func_L01_0037D7D8, Veldin's aim, is PAL's level 18 file: its D_L18_001DDD50 is 0x001DDBC0
        # in level 1, whose build links it (names.tsv), and a name without a row is at its number there.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "18_x").mkdir(parents=True)
            (src / "src" / "levels" / "18_x" / "L18_0038CDC8.c").write_text(
                "extern int D_L18_001DDD50;\nextern int D_L18_002D1580;\n"
                "int func_L18_0038CDC8(void) { return D_L18_001DDD50 + D_L18_002D1580; }\n")
            (src / "functions.tsv").write_text(
                "func_L01_0037D7D8\tlevel\t16\tfingerprint\t1\t01:0037D7D8\n")
            (root / "names.json").write_text(json.dumps({
                "names": {"func_L18_0038CDC8": "func_L01_0037D7D8"},
                "level_data": {"1": {"D_L18_001DDD50": "0x001ddbc0"}}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv", "places_in_release": True,
                "release": {"version": "us", "table": "names.json"}, "derived": {"table": "names.json"},
                "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "18_x" / "L18_0038CDC8.c").read_text()
            self.assertIn("OPENRAC_LDATA(1, 0x001DDBC0u)", text)
            self.assertIn("OPENRAC_LDATA(1, 0x002D1580u)", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_releases_gp_slot_is_where_its_table_has_it(self):
        # rac3 NTSC-U's multiplayer menu: PAL's slot D_001D80A0_sda goes by D_001D8220_sda and is at 0x002438E8;
        # by the number, from $gp, a text of the menu read its height at 0x00243AB0.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L39_005DB370.c").write_text(
                "extern float D_001D80A0_sda;\nextern float D_001D80A4_sda;\n"
                "float func_L39_005DB370(void) { return D_001D80A0_sda + D_001D80A4_sda; }\n")
            (src / "functions.tsv").write_text("func_L39_005D9158\tshared\t16\tfingerprint\t2\t39:005D9158,40:0047B000\n")
            (root / "names.json").write_text(json.dumps({
                "names": {"func_L39_005DB370": "func_L39_005D9158", "D_001D80A0": "D_001D8220"},
                "level_data": {"39": {"D_001D8220_sda": "0x002438e8"}, "40": {"D_001D8220_sda": "0x002438e8"}}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv", "places_in_release": True,
                "place_levels": [39, 40], "release": {"version": "us", "table": "names.json"},
                "derived": {"table": "names.json"}, "relocate": [0x241B80, 0x700000],
                "sda": {"story_gp": "0x001DC8B0", "gp": "0x00248140"}}))
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src),
                                           "--out", str(root / "gen"), "--jobs", "1", "--quiet"]), 0)
            text = (root / "gen" / "levels" / "shared" / "L39_005DB370.c").read_text()
            self.assertIn("OPENRAC_LDATA(39, 0x002438E8u)", text)
            self.assertIn("0x00243934u", text)   # one the table has no row for: by its number

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_place_levels_reads_another_levels_name_where_the_releases_build_links_it(self):
        # NTSC-U's func_L39_005A6F30 names level 1's D_L01_001D67C8, which its build links at 0x00242BD0 in
        # the maps' levels too; a name with no address there is still refused.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            unit = src / "src" / "levels" / "shared" / "L39_005A8D48.c"
            unit.write_text("extern int D_L01_001D67C8;\nint func_L39_005A8D48(void) { return D_L01_001D67C8; }\n")
            (src / "functions.tsv").write_text("func_L39_005A6F30\tshared\t16\tfingerprint\t2\t39:005A6F30,40:0047B000\n")
            (root / "names.json").write_text(json.dumps({
                "names": {"func_L39_005A8D48": "func_L39_005A6F30"},
                "level_data": {"39": {"D_L01_001D67C8": "0x00242bd0"}, "40": {"D_L01_001D67C8": "0x00242bd0"}}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv", "places_in_release": True,
                "place_levels": [39, 40], "release": {"version": "us", "table": "names.json"},
                "derived": {"table": "names.json"}, "relocate": [0x241B80, 0x700000]}))
            args = ["--game", str(root / "hostgen.json"), "--source", str(src), "--out", str(root / "gen"),
                    "--jobs", "1", "--quiet"]
            self.assertEqual(hostgen.main(args), 0)
            self.assertIn("OPENRAC_LDATA(39, 0x00242BD0u)",
                          (root / "gen" / "levels" / "shared" / "L39_005A8D48.c").read_text())
            unit.write_text(unit.read_text().replace("001D67C8", "001DFD00"))
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                self.assertEqual(hostgen.main(args), 1)
            self.assertIn("D_L01_001DFD00 is level 1's", err.getvalue())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_shared_level_data_uses_the_games_relocation_range(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "extern int D_L00_00410000;\n"
                "int func_L00_00420000(void) { return D_L00_00410000; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00420000\tshared\t4\tfingerprint\t2\t00:00420000,01:00430000\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("OPENRAC_LDATA(0, 0x00410000u)", (out / "a.c").read_text())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_level_name_in_the_executables_file_is_the_executables_address(self):
        # Going Commando's func_002FC220, matched C of the executable, spells the frame list cursor
        # D_L06_001B22A8: the executable's word, which each level moves, and not level 6's word there.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "a.c").write_text(
                "extern int D_L06_001B22A8;\n"
                "void func_002FC220(void) { D_L06_001B22A8 = 1; }\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "relocate": [0x1A7C80, 0x500000],
                "level_short_names": "^func_(?P<addr>[0-9A-F]{6,8})$",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("OPENRAC_DATA(0x001B22A8u)", (out / "game" / "a.c").read_text())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_function_of_one_level_with_another_levels_datum_looks_it_up(self):
        # Going Commando's func_L16_00435CE8 was matched from level 23's copy and says D_L23_001B2144.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "16_x").mkdir(parents=True)
            (src / "src" / "levels" / "16_x" / "L16_00435CE8.c").write_text(
                "extern int D_L23_001B2144;\n"
                "int func_L16_00435CE8(void) { return D_L23_001B2144; }\n")
            (src / "functions.tsv").write_text(
                "func_L16_00435CE8\tlevel\t4\tfingerprint\t1\t16:00435CE8\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000],
                "level_short_names": "^func_(?P<addr>[0-9A-F]{6,8})$",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("OPENRAC_LDATA(23, 0x001B2144u)",
                          (out / "levels" / "16_x" / "L16_00435CE8.c").read_text())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_six_digit_name_its_level_lacks_stops_the_build(self):
        # Going Commando's L06_0035EA68.c called func_2EEEB8, FastVecAdd only in level 17. Level 6
        # has no function there, so the port called level 0's quaternion_to_rotation_basis at that
        # address, which wrote over Boldan's paths.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "m.c").write_text(
                "void func_00283958(void *q, void *m) { }\n"
                "void func_00282CC0(void *a, void *b, void *c) { }\n")
            unit = src / "src" / "levels" / "shared" / "L06_003E4FA0.c"
            (src / "functions.tsv").write_text(
                "func_00283958\tboot\t8\tfingerprint\t1\t00:002EEEB8\n"
                "func_00282CC0\tboot\t8\tfingerprint\t1\t06:0032D5C8\n"
                "func_L06_003E4FA0\tshared\t8\tfingerprint\t1\t06:003E4FA0\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000], "bare_names_in_level_0": True,
                "level_short_names": "^func_(?P<addr>[0-9A-F]{6,8})$",
            }))
            args = ["--game", str(root / "hostgen.json"), "--source", str(src),
                    "--out", str(root / "gen"), "--jobs", "1", "--quiet"]
            unit.write_text("extern void func_2EEEB8(void *, void *, void *);\n"
                            "void func_L06_003E4FA0(char *p) { func_2EEEB8(p, p, p); }\n")
            with contextlib.redirect_stderr(io.StringIO()) as err:
                self.assertEqual(hostgen.main(args), 1)
            self.assertIn("func_2EEEB8 names no function of this file's level", err.getvalue())
            # Its own level's name for the copy there is fine.
            unit.write_text("extern void func_32D5C8(void *, void *, void *);\n"
                            "void func_L06_003E4FA0(char *p) { func_32D5C8(p, p, p); }\n")
            self.assertEqual(hostgen.main(args), 0)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_jump_table_of_renamed_labels_stops_the_build(self):
        # rac2-decomp's clean-up named the labels of eight functions (c0 became entry_0). The table
        # kept the old ones, and each function was left out without an error.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "menu.c").write_text(
                "extern void *D_0026CD20[2];\n"
                "int func_00100000(int i) {\n"
                "    static void *keep[] = {&&entry_0, &&entry_1};\n"
                "    goto *D_0026CD20[i]; entry_0: return 1; entry_1: return 2; }\n")
            args = ["--game", str(root / "hostgen.json"), "--source", str(src),
                    "--out", str(root / "gen"), "--jobs", "1", "--quiet"]
            for labels, status in ((["c0", "c1"], 1), (["entry_0", "entry_1"], 0)):
                (root / "hostgen.json").write_text(json.dumps({
                    "sources": ["src"], "includes": [], "jump_tables": {"D_0026CD20": labels}}))
                with self.subTest(labels=labels), contextlib.redirect_stderr(io.StringIO()) as err:
                    self.assertEqual(hostgen.main(args), status)
                    self.assertEqual("D_0026CD20 names a label func_00100000 does not have" in err.getvalue(), status == 1)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_function_entered_away_from_its_name_calls_the_levels_hook(self):
        # Going Commando's func_0031FC28 (the ammo pickup's update) is entered at 0x0031FC60, after
        # another function's leftover instructions, and the level catalogue lists its copies under
        # level names. Its give through hook 0x0026F740 ran as the empty stub: no ammo, no message.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "p.c").write_text(
                "extern unsigned int func_0026F740(int, int);\n"
                "void func_0031FC28(int item) { func_0026F740(item, 5); }\n"
                "void func_003202E8(char *spawn) { *(void (**)(int))(spawn + 0x64) = func_0031FC28; }\n")
            (src / "functions.tsv").write_text(
                "func_003202E8\tboot\t8\tfingerprint\t2\t00:003D18E0,03:003DD768\n"
                "func_L00_003D1258\tshared\t8\tfingerprint\t2\t00:003D1258,03:003DD0E0\n")
            (src / "boot.tsv").write_text(
                "func_0026F740\t0026F740\t8\nfunc_0031FC28\t0031FC60\t8\nfunc_003202E8\t003202E8\t8\n")
            (root / "twins.tsv").write_text("func_0031FC28\t0031FC60\t8\t00:003D1258,03:003DD0E0\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "executable_functions": "boot.tsv", "relocate": [0x1A7C80, 0x500000],
                "level_hooks": ["func_0026F740"], "level_twins": "twins.tsv",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "game" / "p.c").read_text()
            self.assertIn("openrac_hook_in_copy(0x0031FC60u, 8u, 0, 0x003D1258u, 0x0026F740u, 0u)", text)
            self.assertIn("OPENRAC_CODE(0x0031FC60u)", text)
            self.assertNotIn("0x0031FC28u", text)
            self.assertIn("{0x0031FC60u, (openrac_host_fn)func_0031FC28,", (out / "functions.c").read_text())

    def test_more_places_reach_the_level_hooks_of_a_function_the_level_catalogue_names_apart(self):
        # USA v2.00's pause menu choices (func_002CBED0) are the release's own C; the level catalogue
        # lists their copies under another name (func_L00_00345740), so hostgen.json "more_places"
        # gives them, and the size openrac_hook_in_copy needs is the executable catalogue's. Without
        # it the menu's hook calls ran as the empty stubs: space combat showed the on-foot menu.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "p.c").write_text(
                "extern unsigned int func_0026F7E0(void);\n"
                "int func_002CBED0(void) { return func_0026F7E0() ? 5 : 7; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00345740\tshared\t1488\tfingerprint\t2\t00:00345740,05:00357CA0\n")
            (src / "boot.tsv").write_text("func_0026F7E0\t0026F7E0\t8\nfunc_002CBED0\t002CBED0\t1488\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "executable_functions": "boot.tsv", "relocate": [0x1A7C80, 0x500000],
                "level_hooks": ["func_0026F7E0"],
                "more_places": {"func_002CBED0": "00:00345740,05:00357CA0"},
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "game" / "p.c").read_text()
            self.assertIn("openrac_hook_in_copy(0x002CBED0u, 1488u, 0, 0x00345740u, 0x0026F7E0u, 0u)", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_level_function_takes_a_twins_level_copy(self):
        # Going Commando v2.00's thruster beam: a level function hands the beam's draw (an
        # executable function whose copies have level names) to the game. The executable's address
        # drew it with the wrong level's data: a pink band across the screen.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "b.c").write_text("void func_00309560(char *m) { }\n")
            (src / "src" / "levels" / "shared" / "L00_00391DB0.c").write_text(
                "extern void func_00309560(char *);\n"
                "void func_L00_00391DB0(char *p) { *(void (**)(char *))(p + 0x64) = func_00309560; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00391DB0\tshared\t8\tfingerprint\t2\t00:00391DB0,01:00387BE8\n"
                "func_L00_00391228\tshared\t8\tfingerprint\t2\t00:00391228,01:00387060\n")
            (src / "boot.tsv").write_text("func_00309560\t00309570\t8\n")
            (root / "twins.tsv").write_text("func_00309560\t00309570\t8\t00:00391228,01:00387060\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "executable_functions": "boot.tsv", "relocate": [0x1A7C80, 0x500000],
                "level_twins": "twins.tsv",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L00_00391DB0.c").read_text()
            self.assertIn("openrac_code_formed(0, 0x00391DB0u, 8u, openrac_self_, 0x00391228u, "
                          "OPENRAC_LCODE(0, 0x00391228u))", text)
            self.assertNotIn("0x00309570u", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_six_digits_in_a_level_are_the_levels_even_on_an_executable_function(self):
        # func_31C970 in level 7's file is the level's function there; func_0031C970 is the
        # executable's, at the same number.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "07_x").mkdir(parents=True)
            (src / "src" / "game").mkdir(parents=True)
            (src / "src" / "game" / "b.c").write_text("int func_0031C970(void) { return 1; }\n")
            (src / "src" / "levels" / "07_x" / "L07_003F59C0.c").write_text(
                "int func_L01_0031BC68(void) { return 2; }\n"
                "extern int func_31C970(void);\n"
                "int func_L07_003F59C0(void) { return func_31C970(); }\n")
            (src / "functions.tsv").write_text(
                "func_L01_0031BC68\tshared\t4\tfingerprint\t2\t01:0031BC68,07:0031C970\n"
                "func_L07_003F59C0\tlevel\t4\tfingerprint\t1\t07:003F59C0\n")
            (src / "boot.tsv").write_text("func_0031C970\t0031C970\t4\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "executable_functions": "boot.tsv", "relocate": [0x1A7C80, 0x500000],
                "level_short_names": "^func_(?P<addr>[0-9A-F]{6,8})$",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "07_x" / "L07_003F59C0.c").read_text()
            self.assertIn("func_L01_0031BC68()", text)
            self.assertNotIn("func_0031C970", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_another_name_of_a_moved_datum_is_where_the_levels_build_put_it(self):
        # Going Commando's r1_D_L01_00160058 is the moby table's base, 0x001B1B5C in the executable
        # and 0x001B255C in level 1, which the table keeps under D_001B1B5C.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L01_002A7248.c").write_text(
                "extern int r1_D_L01_00160058;\n"
                "int func_L01_003115E8(void) { return r1_D_L01_00160058; }\n")
            (src / "functions.tsv").write_text(
                "func_L01_003115E8\tshared\t4\tfingerprint\t2\t01:003115E8,09:00317A48\n")
            (root / "names.json").write_text(json.dumps({
                "values": {"r1_D_L01_00160058": "0x001b1b5c"},
                "level_data": {"1": {"D_001B1B5C": "0x001b255c"}},
            }))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("OPENRAC_LDATA(1, 0x001B255Cu)",
                          (out / "levels" / "shared" / "L01_002A7248.c").read_text())

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_level_files_global_that_does_not_pair_is_read_from_the_copy(self):
        # Going Commando's func_L00_004272A0 reads D_L00_001B15DC, the ship levels' object count.
        # Level 0's func_L00_00427290 writes that address too, but in Feltzin they are two
        # globals, so the pair was the other one and the minimap had no enemies. data_copies.tsv
        # lists it: the running copy's own address, even for the file's own level's name.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L00_00427290-g8.c").write_text(
                "extern int D_L00_001B15DC;\n"
                "extern int D_L00_001B1540;\n"
                "int func_L00_004272A0(void) { return D_L00_001B15DC + D_L00_001B1540; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_004272A0\tshared\t8\tfingerprint\t2\t00:004272A0,05:00379EC8\n")
            (root / "data_copies.tsv").write_text("func_L00_004272A0\t001B15DC\nfunc_L00_004272A0\t001B15C0\n")
            (root / "names.json").write_text(json.dumps({
                "values": {"D_L00_001B15DC": "0x001b15dc"},
                # The second by another release's name, whose place here the table has.
                "level_data": {"0": {"D_L00_001B15DC": "0x001b15dc", "D_L00_001B1540": "0x001b15c0"}},
            }))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7C80, 0x500000],
                "data_copies": "data_copies.tsv", "data_copies_by_place": True,
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L00_00427290-g8.c").read_text()
            self.assertIn("openrac_data_in_copy(0, 0x004272A0u, 8u, openrac_self_, 0x001B15DCu)", text)
            self.assertIn("openrac_data_in_copy(0, 0x004272A0u, 8u, openrac_self_, 0x001B15C0u)", text)
            self.assertNotIn("OPENRAC_LDATA(", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_release_reads_a_function_with_two_places_in_a_level_from_the_copy(self):
        # rac3 NTSC-U's func_L01_00402560 adds a draw callback to a list. Starship Phoenix has its code
        # twice, each on a list of its own, so Veldin's list pairs with neither for sure.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L01_00402498.c").write_text(
                "extern int D_L01_001DF990[];\n"
                "int func_L01_00402560(void) { return D_L01_001DF990[0]; }\n")
            (src / "functions.tsv").write_text(
                "func_L01_00402560\tshared\t8\tfingerprint\t2\t01:00402560,03:003EFD70\n")
            (root / "data_copies.tsv").write_text("# none\n")
            (root / "names.json").write_text(json.dumps({
                "values": {},
                "level_data": {"1": {"D_L01_001DF990": "0x001dfa10"}},
            }))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7C80, 0x500000],
                "more_places": {"func_L01_00402560": "03:003EFF28"},
                "data_copies": "data_copies.tsv", "data_copies_by_place": True,
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L01_00402498.c").read_text()
            self.assertIn("openrac_data_in_copy(1, 0x00402560u, 8u, openrac_self_, 0x001DFA10u)", text)
            self.assertNotIn("OPENRAC_LDATA(", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_value_each_copy_forms_as_an_address_is_read_from_the_copy(self):
        # rac3's bolts_drop (func_L01_0044D360) takes its small-drop limit as the address of
        # D_L01_00000258 (lui v1, 0; addiu t0, v1, 600 in Veldin, 360 in Florana): below the
        # relocated range, so only a data_copies row makes it the running copy's.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L01_0044D360.c").write_text(
                "extern unsigned char D_L01_00000258[];\n"
                "int func_L01_0044D360(void) { return (int)D_L01_00000258; }\n")
            (src / "functions.tsv").write_text(
                "func_L01_0044D360\tshared\t8\tfingerprint\t2\t01:0044D360,02:0041A0E8\n")
            (root / "data_copies.tsv").write_text("# limit\nfunc_L01_0044D360\t00000258\n")
            (root / "names.json").write_text(json.dumps({"values": {"D_L01_00000258": "0x00000258"}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7C80, 0x500000],
                "data_copies": "data_copies.tsv",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L01_0044D360.c").read_text()
            self.assertIn("openrac_data_in_copy(1, 0x0044D360u, 8u, openrac_self_, 0x00000258u)", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_datum_named_in_the_wrong_level_is_read_from_the_right_one(self):
        # rac3's func_L12_003D3978 says D_L01_001DEEE4 for level 12's 0x001DEEE4 (a turn rate):
        # read as level 1's, it was another float of level 12.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L12_003D3978.c").write_text(
                "extern float D_L01_001DEEE4;\n"
                "extern float D_L12_001DEF10;\n"
                "extern float D_001DA8B8_sda;\n"
                "static float scale(float v) { return v * D_001DA8B8_sda; }\n"
                "float func_L12_003D3978(void) { return scale(D_L01_001DEEE4) * D_L12_001DEF10; }\n")
            (src / "functions.tsv").write_text(
                "func_L12_003D3978\tshared\t8\tfingerprint\t2\t12:003D3978,18:003D58C0\n"
                "func_L16_004AB458\tshared\t8\tfingerprint\t1\t16:004AB458\n")
            # A file of one function (rac3 NTSC-U's src/us/levels) is its level's too.
            (src / "src" / "us" / "levels").mkdir(parents=True)
            (src / "src" / "us" / "levels" / "func_L16_004AB458.c").write_text(
                "extern float D_001D9388_sda;\n"
                "static float twice(float v) { return v * D_001D9388_sda; }\n"
                "float func_L16_004AB458(void) { return twice(2.0f); }\n")
            (root / "data_copies.tsv").write_text("func_L12_003D3978\t001DEEE4\t12\t001DEEE4\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000], "data_copies": "data_copies.tsv",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L12_003D3978.c").read_text()
            self.assertIn("OPENRAC_LDATA(12, 0x001DEEE4u)", text)
            self.assertIn("OPENRAC_LDATA(12, 0x001DEF10u)", text)
            # A $gp slot in a static helper of the level's file is that level's, not the executable's
            # (rac3's func_L08_0039E8C8 scaled a colour by another float).
            self.assertIn("OPENRAC_LDATA(12, 0x001DA8B8u)", text)
            self.assertNotIn("OPENRAC_LDATA(1, ", text)
            text = (out / "us" / "levels" / "func_L16_004AB458.c").read_text()
            self.assertIn("OPENRAC_LDATA(16, 0x001D9388u)", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_datum_of_another_executables_level_in_a_static_helper_is_the_levels(self):
        # rac3's lobby (func_L39_006ACEA8): its check box's helper names D_00248B90 as the page does.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "39_multiplayer_menu").mkdir(parents=True)
            (src / "src" / "levels" / "39_multiplayer_menu" / "L39_006ACEA8.c").write_text(
                "extern int D_00248B90;\n"
                "static int check(int v) { return v + D_00248B90; }\n"
                "int func_L39_006ACEA8(void) { return check(2); }\n")
            (src / "functions.tsv").write_text(
                "func_L39_006ACEA8\tlevel\t8\tfingerprint\t1\t39:006ACEA8\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x700000], "place_levels": [39, 40],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "39_multiplayer_menu" / "L39_006ACEA8.c").read_text()
            self.assertIn("OPENRAC_LDATA(39, 0x00248B90u)", text)
            self.assertNotIn("OPENRAC_DATA(", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_another_levels_derived_name_is_that_levels_address(self):
        # Going Commando's fade_set_level (func_L00_0037E670) stores the Shield Charger's strength
        # as ref_L02_00385E18_00, the address level 2's build derived (0x001B3DB0). Read as level
        # 0's, it was another word in every level: fade_get_value saw 0 and the shield went at once.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L00_0037E668.c").write_text(
                "extern float ref_L02_00385E18_00;\n"
                "void func_L00_0037E670(int raised) { if (!raised) ref_L02_00385E18_00 = 40.0f; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_0037E670\tshared\t40\tfingerprint\t2\t00:0037E670,02:00385E20\n")
            (root / "names.json").write_text(json.dumps({
                "values": {"ref_L02_00385E18_00": "0x001b3db0"},
                "level_data": {"2": {"ref_L02_00385E18_00": "0x001b3db0"}},
            }))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L00_0037E668.c").read_text()
            self.assertIn("OPENRAC_LDATA(2, 0x001B3DB0u)", text)
            self.assertNotIn("OPENRAC_LDATA(0, 0x001B3DB0u)", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_another_levels_data_name_is_that_levels_address(self):
        # Up Your Arsenal's func_L13_003ABD48 was matched from level 16's copy and names the path
        # table D_L16_0021ED00, which level 13 has at 0x0021D540. Read as level 13's 0x0021ED00,
        # the walkers took a path pointer from other data and faulted in levels 13, 16 and 22.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L13_003ABD48.c").write_text(
                "extern int *D_L16_0021ED00[];\n"
                "int *func_L13_003ABD48(int i) { return D_L16_0021ED00[i]; }\n")
            (src / "functions.tsv").write_text(
                "func_L13_003ABD48\tshared\t40\tfingerprint\t2\t13:003ABD48,16:003D8058\n")
            (root / "names.json").write_text(json.dumps({"values": {"D_L16_0021ED00": "0x0021ed00"}}))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1D5680, 0x700000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L13_003ABD48.c").read_text()
            self.assertIn("OPENRAC_LDATA(16, 0x0021ED00u)", text)
            self.assertNotIn("OPENRAC_LDATA(13, 0x0021ED00u)", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_level_files_name_for_an_executable_datum_is_where_the_build_put_it(self):
        # PAL Todano lifts name the sound slots D_00701818; the level's build put them at
        # 0x001886E0. Read at the name's number, a lift started its sound again every frame.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "12_x").mkdir(parents=True)
            (src / "src" / "levels" / "12_x" / "L12_00423C50.c").write_text(
                "extern unsigned char D_00701818[];\n"
                "int func_L12_00423D70(int i) { return D_00701818[i * 112 + 0x74]; }\n")
            (src / "functions.tsv").write_text(
                "func_L12_00423D70\t12_x\t4\tfingerprint\t1\t12:00423D70\n")
            (root / "names.json").write_text(json.dumps({
                "values": {},
                "level_data": {"12": {"D_00701818": "0x001886e0"}},
            }))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7D00, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "12_x" / "L12_00423C50.c").read_text()
            self.assertIn("0x001886E0u", text)
            self.assertNotIn("0x00701818u", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_level_datums_second_name_is_its_own_address(self):
        # Going Commando PAL's blast_clear_state clears D_L00_001B060C_1, the Mini-Nuke's blast
        # pointer. The release table leaves it out where it did not move; read as the executable's
        # D_001B060C (another datum) the pointer was never cleared and the third blast deleted itself.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L00_003E3258.c").write_text(
                "extern int D_L00_001B060C_1;\n"
                "void func_L00_003E95B0(void) { D_L00_001B060C_1 = 0; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_003E95B0\tshared\t8\tfingerprint\t2\t00:003E95B0,02:003EC0B0\n")
            (root / "names.json").write_text(json.dumps({
                "values": {},
                "level_data": {"0": {"D_001B060C": "0x001b090c"}},
            }))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L00_003E3258.c").read_text()
            self.assertIn("0x001B060Cu", text)
            self.assertNotIn("0x001B090Cu", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_the_gp_view_of_a_level_derived_global_is_that_global(self):
        # Going Commando's follow camera stick read (func_L00_00424F98, L00_00424F98-g8.c) says
        # `extern float ref_L00_00424F98_03 SDATA(ref_L00_00424F98_03)`: the label is the name with
        # __gp, which only the level's build derives under the plain name. Unresolved, the whole
        # function was a stub that never wrote the stick, and the right stick turned nothing. The
        # level's own address stands, not the executable's datum there as the level moved it
        # (0x001B1580 is level 0's ref_L00_00424F98_00; the executable's D_001B1580 is elsewhere).
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src" / "levels" / "shared").mkdir(parents=True)
            (src / "src" / "levels" / "shared" / "L00_00424F98-g8.c").write_text(
                "#define SDATA(sym) __asm__(#sym \"__gp\")\n"
                "extern float ref_L00_00424F98_03 SDATA(ref_L00_00424F98_03);\n"
                "extern int ref_L00_00424F98_00 SDATA(ref_L00_00424F98_00);\n"
                "void func_L00_00424F98(float *y) {\n"
                "    ref_L00_00424F98_00 = 0;\n"
                "    *y = 1.0f / ref_L00_00424F98_03;\n"
                "}\n")
            (src / "functions.tsv").write_text(
                "func_L00_00424F98\tshared\t4\tfingerprint\t2\t00:00424F98,01:004281A8\n")
            (root / "names.json").write_text(json.dumps({
                "values": {},
                "levels": {"ref_L00_00424F98_03": [0, "0x001b14c4"],
                           "ref_L00_00424F98_00": [0, "0x001b1580"]},
                "level_data": {"0": {"D_001B1580": "0x001b18c0"}},
            }))
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "symbols": [str(root / "names.json")], "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "levels" / "shared" / "L00_00424F98-g8.c").read_text()
            self.assertNotIn("Not translated", text)
            self.assertIn("OPENRAC_LDATA(0, 0x001B14C4u)", text)
            self.assertIn("OPENRAC_LDATA(0, 0x001B1580u)", text)
            self.assertNotIn("0x001B18C0u", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_data_label_with_an_offset_is_the_symbol_plus_it(self):
        # rac1/ntsc's l16 00214598.c: extern f32 D_L16_0017C224[] __asm__("D_L16_0017C218+12").
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "extern float row[] __asm__(\"D_L00_00410000+12\");\n"
                "extern float back[] __asm__(\"D_00200010 - 0x10\");\n"
                "float func_L00_00420000(void) { return row[1] + back[0]; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00420000\tshared\t4\tfingerprint\t2\t00:00420000,01:00430000\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "a.c").read_text()
            self.assertIn("OPENRAC_LDATA(0, 0x0041000Cu)", text)
            self.assertIn("0x00200000u", text)
            self.assertNotIn("openrac_stub", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_code_declared_as_data_is_relocated_as_code(self):
        # rac1's space.c: extern u8 resident_effect_entry[] __asm__("func_0022F4C0"), passed on as
        # resident_effect_entry + 8, the entry of the function the catalogue starts 8 bytes early.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "typedef unsigned char u8;\n"
                "extern u8 entry[] __asm__(\"func_00300000\");\n"
                "extern void func_00320000(void *);\n"
                "void func_00310000(void) { func_00320000(entry + 8); func_00320000(entry); }\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [],
                "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "a.c").read_text()
            self.assertIn("OPENRAC_CODE((gaddr)(0x00300000u) + (gaddr)(8)", text)
            self.assertIn("OPENRAC_CODE(0x00300000u)", text)
            self.assertNotIn("OPENRAC_DATA", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_literal_addresses_take_their_globals_relocation(self):
        # A literal address goes the way a D_ name at that address would: the loaded level's in an
        # executable function, the level's own copy in a function several levels carry, as it is
        # in a function of one level; a function pointer as code.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "typedef void (*fn_t)(void);\n"
                "int func_00300000(void) { return *(int *)0x00410000 + *(int *)0x00100000; }\n"
                "void func_00300100(void) { ((fn_t)0x00320000)(); }\n"
                "int func_L00_00420000(void) { return *(int *)0x00410004; }\n"
                "void func_L00_00420100(void) { *(int *)0x00410008 = 1; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00420000\tshared\t4\tfingerprint\t2\t00:00420000,01:00430000\n"
                "func_L00_00420100\tl00\t4\tfingerprint\t1\t00:00420100\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "a.c").read_text()
            self.assertIn("OPENRAC_DATA(0x00410000u)", text)
            self.assertNotIn("OPENRAC_DATA(0x00100000u)", text)
            self.assertIn("OPENRAC_CODE(0x00320000u)", text)
            self.assertIn("OPENRAC_LDATA(0, 0x00410004u)", text)
            self.assertNotIn("(0, 0x00410008u)", text)
            report = json.loads((out / "report.json").read_text())
            self.assertEqual(report["literal_addresses"], {
                "func_00300000": ["0x410000 -> OPENRAC_DATA(0x00410000u)"],
                "func_00300100": ["0x320000 -> OPENRAC_CODE(0x00320000u)"],
                "func_L00_00420000": ["0x410004 -> OPENRAC_LDATA(0, 0x00410004u)"],
                "func_L00_00420100": ["0x410008 -> kept"],
            })

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_small_folded_executable_function_forms_its_own_globals(self):
        # rac1's func_0023BF48 (movie.c, printf on a buffer of its own) is also, by its instructions,
        # a Novalis moby's update, whose first argument is a draw callback of that level.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "extern char D_00200000[];\n"
                "extern void func_00320000(void *, char *);\n"
                "void func_00300000(char *fmt) { func_00320000(D_00200000, fmt); }\n")
            (src / "functions.tsv").write_text(
                "func_00300000\texe\t36\tfingerprint\t2\t00:00440000,01:00450000,01:00460000\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "a.c").read_text()
            self.assertIn("openrac_data_in_copy(-1, 0x00300000u, 36u, openrac_self_, 0x00200000u)", text)
            self.assertIn("openrac_guest_entry((openrac_host_fn)func_00300000)", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_folded_call_of_shared_code_with_copies_in_one_program_is_the_running_copys(self):
        # rac1's func_L00_002E0490 (several levels' code) has two copies in level 7's program, and
        # each registers its draw callback through its own place of the folded AddDrawCallback.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "extern void func_L00_00320000(int);\n"
                "void func_L00_00300000(int a) { func_L00_00320000(a); }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00300000\tshared\t104\tfingerprint\t3\t00:00300000,07:00310000,07:00310100\n"
                "func_L00_00320000\tshared\t40\tfingerprint\t3\t00:00320000,07:00330000,07:00330040\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "a.c").read_text()
            self.assertIn("(openrac_self_ != 0 ? openrac_self_ : OPENRAC_LCODE(0, 0x00300000u)), 104u, 0)", text)
            self.assertIn("openrac_guest_entry((openrac_host_fn)func_L00_00300000)", text)

    def generate(self, root: Path, source: str, places: str, cfg: dict | None = None,
                 version_map: str = "", options: tuple[str, ...] = ()) -> Path:
        src = root / "game"
        (src / "src").mkdir(parents=True)
        (src / "src" / "a.c").write_text(source)
        (src / "functions.tsv").write_text(places)
        if version_map:
            (src / "map.tsv").write_text(version_map)
        (root / "hostgen.json").write_text(json.dumps({
            "sources": ["src"], "includes": [], "places": "functions.tsv", **(cfg or {})}))
        out = root / "gen"
        self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"), "--source", str(src),
                                       "--out", str(out), "--jobs", "1", "--quiet", *options]), 0)
        return out

    def test_the_address_of_one_place_of_a_folded_wrapper_is_that_place(self):
        # rac1's Suck Cannon passes func_L00_00238128, the second of the five level 0 wrappers the
        # catalogue folds into func_L00_00237B70, as a HUD callback: each wrapper calls another
        # function, so the address must be that wrapper's, not the folded function's first.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "void func_L00_00237B70(void) {}\n"
                "extern void cb(void) __asm__(\"func_L00_00238128\");\n"
                "extern void func_00300000(int);\n"
                "void func_L00_00240000(void) { func_00300000((int)cb); func_00300000((int)func_L00_00237B70); }\n",
                "func_L00_00237B70\tshared\t28\tfp\t2\t00:00237B70,00:00238128,01:00337B70,01:00338128\n"
                "func_L00_00240000\tlevel\t64\tfp2\t1\t00:00240000\n")
            text = (out / "a.c").read_text()
            self.assertIn("0x00238128u", text)
            self.assertIn("0x00237B70u", text)

    def test_a_folded_wrapper_forwards_a_float_only_one_copy_needs(self):
        # PAL Aridia calls one copy with a scale and a second copy with no arguments.
        # The matched wrapper names only the scratch buffer it passes to its helper.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game" / "src"
            src.mkdir(parents=True)
            (src / "wrapper.c").write_text(
                "extern void func_L02_002A52B0(void *);\n"
                "void func_L02_002A59D8(void) { char scratch[64]; func_L02_002A52B0(scratch); }\n")
            (src / "init.c").write_text(
                "extern void func_L02_002A59D8(float);\n"
                "void func_L02_002A52B0(void *dst, float scale) { *(float *)dst = scale; }\n"
                "void func_L02_002EB5D0(void) { func_L02_002A59D8(1.0f / 6.0f); }\n")
            (src / "draw.c").write_text(
                "extern void func_L02_002A59D8(void);\n"
                "void func_L02_002EB480(void) { func_L02_002A59D8(); }\n")
            (src.parent / "places.tsv").write_text(
                "func_L02_002A59D8\tlevel\t28\ta\t1\t02:002A59D8,02:002A5A60\n"
                "func_L02_002A52B0\tlevel\t28\tb\t1\t02:002A52B0\n"
                "func_L02_002EB5D0\tlevel\t116\tc\t1\t02:002EB5D0\n"
                "func_L02_002EB480\tlevel\t336\td\t1\t02:002EB480\n")
            config = root / "hostgen.json"
            config.write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "places.tsv",
                "relocate": [0x150000, 0x500000],
                "params_from_declarations": ["func_L02_002A59D8"],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(config), "--source", str(src.parent),
                                           "--out", str(out), "--jobs", "1", "--quiet"]), 0)
            body = (out / "wrapper.c").read_text()
            self.assertIn("openrac_guest_call_regs(openrac_call_in_copy(", body)
            self.assertIn("(const float[8]){pass_0,", body)
            for unit in ("init.c", "draw.c"):
                self.assertIn("openrac_guest_call_regs(openrac_folded_call(", (out / unit).read_text())
            self.assertIn("func_L02_002A59D8(f[0])", (out / "functions.c").read_text())

    def test_a_call_through_a_folded_wrapper_that_passes_a_float_goes_by_kind(self):
        # rac1's Batalia bomber tank calls the colour tween through its level's place of the folded
        # wrapper func_L00_00237B70, declared (float, int, int); the tween there takes (unsigned,
        # unsigned, float). Through the call site's type Windows x64 passed the float first and the
        # colours came out wrong: the call goes with the EE's registers, each kind in its order.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "void func_L00_00237B70(void) {}\n"
                "extern int tween(float, int, int) __asm__(\"func_L08_00264930\");\n"
                "extern void keep(int) __asm__(\"func_L08_00264378\");\n"
                "int func_L08_002DC9A8(float t) { keep(5); return tween(t, 0x7f000000, 0x7f182030); }\n",
                "func_L00_00237B70\tshared\t28\tfp\t3\t00:00237B70,08:00264378,08:00264930\n"
                "func_L08_002DC9A8\tlevel\t64\tfp2\t1\t08:002DC9A8\n",
                {"relocate": [0x15F000, 0x500000]})
            text = (out / "a.c").read_text()
            self.assertIn("openrac_guest_call_regs(openrac_folded_call(", text)
            self.assertIn("float openrac_a0_ = (float)(t); uint64_t openrac_a1_ = (uint64_t)(2130706432); "
                          "uint64_t openrac_a2_ = (uint64_t)(2132287536);", text)
            self.assertIn("(const uint64_t[8]){openrac_a1_, openrac_a2_, 0,", text)
            self.assertIn("(const float[8]){openrac_a0_, 0.0f,", text)
            # Integers alone keep the call site's type.
            self.assertRegex(text, r"GFN\(void \(\*\)\(int\), openrac_folded_call\(")

    def test_a_call_through_a_cast_goes_where_the_disc_calls(self):
        # rac1's pulsing particles call their colour tween as `((int (*)(float, int, int))func_L00_00237B70)(...)`:
        # the catalogue folds three wrappers into that name, and the first one updates the HUD.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "game" / "mine"
            links = Path(tmp) / "links" / "mine" / "links.tsv"
            links.parent.mkdir(parents=True)
            links.write_text("low\t15F000\n0:270738 8:2DC9A8\t=25B458,264930\n")
            with mock.patch.object(facts, "GAMES", Path(tmp) / "links"):
                out = self.generate(root,
                    "int func_L00_00237B70(void *hud) { return hud != 0; }\n"
                    "int func_L00_00270738(float t) { return ((int (*)(float, int, int))func_L00_00237B70)(t, 1, 2); }\n",
                    "func_L00_00237B70\tshared\t28\tfp\t3\t00:00237B70,00:0025B458,08:00264378,08:00264930\n"
                    "func_L00_00270738\tshared\t64\tfp2\t2\t00:00270738,08:002DC9A8\n",
                    {"relocate": [0x15F000, 0x500000]})
            text = (out / "a.c").read_text()
            self.assertIn("openrac_guest_call_regs(openrac_link((const uint32_t[]){0x0125B458u, 0x09264930u}, 2)", text)
            self.assertNotIn("openrac_folded_address", text)

    def long_call(self, there, result, statement):
        """The C of a function whose copies call two functions: an int one, and in level 8 one that returns THERE and
        takes the float after the nine integers. The function returns RESULT; its C is STATEMENT, with CALL for the call."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "game" / "mine"
            links = Path(tmp) / "links" / "mine" / "links.tsv"
            links.parent.mkdir(parents=True)
            links.write_text("low\t15F000\n0:270738 8:2DC9A8\t=25B458,264930\n")
            whole = ", ".join(f"int a{n}" for n in range(9))
            call = f"callee(t, {', '.join(str(n) for n in range(9))})"
            back = "" if there == "void" else "return a7;"
            with mock.patch.object(facts, "GAMES", Path(tmp) / "links"):
                out = self.generate(root,
                    f"int func_L00_0025B458(float f, {whole}) {{ return a8 + (int)f; }}\n"
                    f"{there} func_L08_00264930({whole}, float f) {{ {back} }}\n"
                    f"extern {result} callee(float{', int' * 9}) __asm__(\"func_L00_0025B458\");\n"
                    f"{result} func_L00_00270738(float t) {{ {statement.replace('CALL', call)} }}\n",
                    "func_L00_0025B458\tlevel\t28\tfp\t1\t00:0025B458\n"
                    "func_L08_00264930\tlevel\t28\tfp1\t1\t08:00264930\n"
                    "func_L00_00270738\tshared\t64\tfp2\t2\t00:00270738,08:002DC9A8\n",
                    {"relocate": [0x15F000, 0x500000]})
            return (out / "a.c").read_text()

    LONG_CALL = (r"openrac_link_has\(\(const uint32_t\[\]\)\{0x09264930u\}, 1\) \? .*"
                 r"GFN\(int \(\*\)\((int, ){9}float\), openrac_link\(\(const uint32_t\[\]\)\{0x09264930u\}, 1\)"
                 r".* : GFN\(int \(\*\)\(float(, int){9}\), openrac_link\(\(const uint32_t\[\]\)\{0x0125B458u\}, 1\)")

    def test_a_long_call_uses_the_type_of_the_function_it_reaches(self):
        # rac2-pal's executable has func_0032DF28's floats after its integers, its levels' copies before them.
        # Such a call has too many integers for the registers' thunk, and on Windows a position is a register.
        self.assertRegex(self.long_call("int", "int", "return CALL;"), self.LONG_CALL)

    def test_the_result_of_a_long_call_that_is_a_functions_last(self):
        # Up Your Arsenal's func_L01_003D8C80 leaves what its last call returned, one that its C has as void, and is void in some levels.
        self.assertRegex(self.long_call("void", "void", "CALL;"), self.LONG_CALL)

    def test_an_argument_that_nobody_takes_runs_in_its_turn(self):
        # rac2's sparks pick a random colour, then a random size that the drawing function does not take:
        # both come from one row of random numbers.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "int whole(int low); float single(void); void draw(int colour);\n"
                "int whole(int low) { return low; }\nfloat single(void) { return 1.0f; }\nvoid draw(int colour) { }\n"
                "void func_L00_00300000(void) { extern void draw_2(int, float) __asm__(\"draw\"); draw_2(whole(3), single()); }\n",
                "func_L00_00300000\tlevel\t16\tfp\t1\t00:00300000\n")
            text = (out / "a.c").read_text()
        self.assertRegex(text, r"__auto_type arg0_ = .*whole\(.*; \(void\)\(.*single\(\).*; game_draw\(arg0_\);")

    def test_a_shift_uses_the_bits_of_its_count_that_the_console_uses(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "int func_L00_00300000(int n, long long w) { int x = 1 << n; x >>= n; w <<= n; return x + (int)(w >> 3); }\n",
                "func_L00_00300000\tlevel\t16\tfp\t1\t00:00300000\n")
            text = (out / "a.c").read_text()
        for part in ("(1 << (n & 31))", "(x >>= (n & 31))", "(w <<= (n & 63))", "(w >> 3)"):
            self.assertIn(part, text)

    def test_a_shift_of_128_bits_keeps_its_count(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "typedef int quad __attribute__((mode(TI)));\nlong long func_L00_00300000(quad *p, int k) { quad v = *p; v >>= 16 * k; "
                "return (long long)(v << (8 * k)); }\n",
                "func_L00_00300000\tlevel\t16\tfp\t1\t00:00300000\n")
            text = (out / "a.c").read_text()
        self.assertIn(">>=", text)
        self.assertNotRegex(text, r"& (31|63)\)")

    def test_a_divide_in_memory_does_not_trap_on_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp), "void func_L00_00300000(int *p, int n) { *p /= n; }\n",
                                "func_L00_00300000\tlevel\t16\tfp\t1\t00:00300000\n")
            self.assertRegex((out / "a.c").read_text(), r"= openrac_sdiv\(GREF\(int, pa_\), n\)")

    def test_ps2_floats_everywhere(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = "float func_L00_00300000(float a, float b) { return a + b; }\n"
            places = "func_L00_00300000\tlevel\t16\tfp\t1\t00:00300000\n"
            self.assertNotIn("openrac_ps2_add", (self.generate(Path(tmp) / "a", source, places) / "a.c").read_text())
            out = self.generate(Path(tmp) / "b", source, places, options=("--ps2-floats",))
            self.assertIn("openrac_ps2_add", (out / "a.c").read_text())

    def test_a_tail_call_by_kind_passes_its_result_on(self):
        # A `void` wrapper whose last call, through a folded place with a float (by kind), returns
        # a value its callers read (inherit_results): the call's result, not its `(void)`
        # statement. Up Your Arsenal's func_L39_00532550 in the multiplayer's level copies did not
        # compile.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "int func_L00_00237B70(void) { return 3; }\n"
                "extern void tween(float, int, int) __asm__(\"func_L08_00264930\");\n"
                "void func_L08_002DC9A8(float t) { tween(t, 1, 2); }\n",
                "func_L00_00237B70\tshared\t28\tfp\t3\t00:00237B70,08:00264378,08:00264930\n"
                "func_L08_002DC9A8\tlevel\t64\tfp2\t1\t08:002DC9A8\n",
                {"relocate": [0x15F000, 0x500000]})
            text = (out / "a.c").read_text()
            self.assertIn("return (int)(({ float fr_; float openrac_a0_ = (float)(t);", text)
            self.assertIn("(int)openrac_guest_call_regs(openrac_folded_call(", text)
            self.assertNotIn("(void)openrac_guest_call_regs(", text)

    def test_a_call_by_kind_keeps_the_games_local_of_the_same_name(self):
        # Up Your Arsenal's func_L39_00617430 (NTSC-U) keeps a text's address in its own local a1_.
        # The call's local for its second argument had that name too and was set from itself, so
        # the multiplayer menu printed a text at a random address and crashed.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "void func_L00_00237B70(void) {}\n"
                "extern int tween(int, int, float) __asm__(\"func_L08_00264930\");\n"
                "int func_L08_002DC9A8(int *p, float t) { int a1_ = p[1]; return tween(p[0], a1_, t); }\n",
                "func_L00_00237B70\tshared\t28\tfp\t3\t00:00237B70,08:00264378,08:00264930\n"
                "func_L08_002DC9A8\tlevel\t64\tfp2\t1\t08:002DC9A8\n",
                {"relocate": [0x15F000, 0x500000]})
            text = (out / "a.c").read_text()
            self.assertIn("openrac_guest_call_regs(openrac_folded_call(", text)
            self.assertIn("(uint64_t)(a1_);", text)
            self.assertNotIn("uint64_t a1_ =", text)

    def test_the_address_of_a_folded_wrapper_is_the_one_the_code_forms(self):
        # rac1's Umbris sea classes register func_00216270 as their draw callback: the catalogue
        # folds 32-byte wrappers that each call another function into that name, and each class's
        # own wrapper is a later place in the level, not the first. The address is found in the
        # caller's code at run time, the first place when it forms none.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "void func_L07_0028E068(void) {}\n"
                "extern void func_00300000(void (*)(void), void *);\n"
                "void func_L07_002F9438(char *m) { func_00300000(func_L07_0028E068, m); }\n",
                "func_L07_0028E068\tshared\t32\tfw\t2\t07:0028E068,07:002F9418,08:0028F000\n"
                "func_L07_002F9438\tshared\t64\tfu\t2\t07:002F9438,08:002FA000\n",
                {"relocate": [0x15F000, 0x500000]})
            text = (out / "a.c").read_text()
            self.assertIn("openrac_folded_address((const uint32_t[]){", text)
            self.assertIn("0x082F9418u", text)
            self.assertIn("0x0828E068u", text)

    def test_a_static_helpers_folded_calls_are_its_callers(self):
        # rac1/pal's func_L03_00251AC8 (matched) takes its particles' lifetimes from game_frames(n), a
        # static inline helper calling func_001F9850, whose places in a level's program are different
        # tick scales. The console's compiler inlined the helper: each of its calls is a jal in the
        # caller's code, the caller's next call of the folded function. Each call site gets a copy of
        # the helper with the caller's address and that k (a helper's helper too); translated alone,
        # the helper had no address, and every call took the place nearest 0.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern int func_00100000(int);\n"
                "static int frames(int n) { return func_00100000(n); }\n"
                "static int pair(int a, int b) { return frames(a) + frames(b); }\n"
                "static int twice(int n) { return n * 2; }\n"
                "int func_L03_00300000(int n) { return func_00100000(n) + pair(n, 2) + frames(3) + twice(n); }\n"
                "int unplaced(int n) { return frames(n); }\n",
                "func_00100000\texe\t40\tfp\t2\t03:00200000,03:00200038\n"
                "func_L03_00300000\tlevel\t96\tfp2\t1\t03:00300000\n",
                {"relocate": [0x15F000, 0x500000]})
            text = (out / "a.c").read_text()
            self.assertEqual(sorted(re.findall(r"0x00300000u, 96u, (\d+)\)", text)), ["0", "1", "2", "3"])
            self.assertIn("game_pair__in_func_L03_00300000_0(", text)
            self.assertIn("game_frames__in_func_L03_00300000_3(", text)   # pair's two, then its own
            self.assertIn("game_twice(", text)                             # no folded call: as it is
            self.assertNotIn("game_twice__in_", text)
            self.assertIn("0u, 0u, 0)", text)                              # the helper itself, for unplaced
            self.assertRegex(text, r"int game_unplaced\(int n\)\s*\{\s*return \(int\)\(\(\(int\)\(game_frames\(")

    def test_a_static_helpers_cast_call_goes_where_its_callers_level_has_the_function(self):
        # rac3/pal's func_L01_004C44D8 (the ship vendor) shows its button's text through a static inline
        # helper that calls func_L01_00516D60 through a cast. The helper has no place, so it called
        # Veldin's address on every planet: each call site's copy looks it up from the caller's place.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern int func_L01_00516000();\n"
                "static void enable(int id, unsigned char on) { ((int (*)(int, int))func_L01_00516000)(id, on); }\n"
                "static int plain(int n) { return n * 2; }\n"
                "void func_L01_004C4000(int n) { enable(plain(n), 1); }\n",
                "func_L01_00516000\tshared\t172\tfp\t2\t01:00516000,03:00504000\n"
                "func_L01_004C4000\tshared\t96\tfp2\t2\t01:004C4000,03:004B1000\n",
                {"relocate": [0x15F000, 0x600000]})
            text = (out / "a.c").read_text()
            self.assertRegex(text, r"game_enable__in_func_L01_004C4000_0\(")
            self.assertIn("openrac_code_in_copy(1, 0x004C4000u, 96u, openrac_self_, 0x00516000u)", text)
            self.assertNotIn("game_plain__in_", text)

    def test_a_folded_wrapper_with_one_copy_a_level_calls_its_copys_own_callee(self):
        # rac3's func_L01_004838A0 leaves the pause menu on Veldin, but its place on Marcadia opens
        # the weapon page: called as the C names it, choosing WEAPONS there closed the menu.
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "wrappers.tsv").write_text(
                "func_L01_004838A0\tfunc_L01_0047EBE0\t01\t004838A0\t2\t-\t-\n"
                "func_L01_004838A0\tfunc_L01_00486980\t04\t0048EC48\t2\t-\t-\n")
            out = self.generate(Path(tmp),
                "extern int func_L01_0047EBE0(void);\n"
                "extern int func_L01_00517748(int);\n"
                "void func_L01_004838A0(void) { func_L01_00517748(func_L01_0047EBE0()); }\n"
                "void func_L01_004838C8(void) { func_L01_00517748(func_L01_0047EBE0()); }\n",
                "func_L01_0047EBE0\tshared\t100\tfa\t2\t01:0047EBE0,04:0048A000\n"
                "func_L01_00517748\tshared\t100\tfb\t2\t01:00517748,04:00530000\n"
                "func_L01_004838A0\tshared\t36\tfc\t2\t01:004838A0,04:0048EC48\n"
                "func_L01_004838C8\tshared\t48\tfd\t2\t01:004838C8,04:00493160\n",
                {"relocate": [0x15F000, 0x600000], "folded_wrappers": "wrappers.tsv"})
            text = (out / "a.c").read_text()
            for callee in ("0x0047EBE0u", "0x00517748u"):
                self.assertIn(f"openrac_call_in_copy(1, 0x004838A0u, 36u, openrac_self_, {callee})", text)
            self.assertNotIn("openrac_call_in_copy(1, 0x004838C8u", text)      # not a folded wrapper

    def test_a_larger_function_placed_twice_in_a_level_calls_its_copys_own_callee(self):
        # rac1's func_L02_002D75F8 (76 bytes) is two of Eudora's circular saw hooks: 04:002C53B0
        # calls the grab (func_L00_002DCDA8 there), 04:002C5400 the placing. Each copy's call goes
        # where that copy's own jal goes, as in a folded wrapper of 64 bytes or less; a callee the
        # function's own level does not have stays a direct call.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern int func_L00_002DCDA8(void *, void *, void *);\n"
                "extern int func_00300000(void *);\n"
                "int func_L02_002D75F8(char *a, void *p, void *t) {\n"
                "    int r = func_L00_002DCDA8(a, p, t);\n"
                "    if (r == 0) { if (a[0x20] == 9) a[0x20] = 1; } else a[0x20] = 9;\n"
                "    return r + func_00300000(a);\n"
                "}\n",
                "func_L00_002DCDA8\tshared\t400\tfg\t3\t00:002DCDA8,02:002E7EC8,04:002DF068\n"
                "func_L02_002D75F8\tshared\t76\tfw\t2\t02:002D75F8,02:002D76C8,04:002C53B0,04:002C5400\n",
                {"relocate": [0x15F000, 0x500000]})
            text = (out / "a.c").read_text()
            self.assertIn("openrac_call_in_copy(2, 0x002D75F8u, 76u, openrac_self_, 0x002E7EC8u)", text)
            self.assertIn("openrac_guest_entry((openrac_host_fn)func_L02_002D75F8)", text)
            self.assertIn("func_00300000((gaddr)(a))", text)

    def test_a_small_copy_reads_what_it_forms_itself(self):
        # Going Commando's func_L00_00367720 is a fingerprint, not one field: word 15 of a struct in
        # level 0, word 9 in level 25, so a pair of the two levels' globals cannot give it.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern int D_L00_00221440;\n"
                "int func_L00_00367720(void) { return D_L00_00221440; }\n",
                "func_L00_00367720\tshared\t12\tfg\t2\t00:00367720,25:003738A0\n",
                {"relocate": [0x15F000, 0x500000], "small_copies_own_data": 32})
            text = (out / "a.c").read_text()
            self.assertIn("openrac_data_in_copy(0, 0x00367720u, 12u, openrac_self_, 0x00221440u)", text)

    def test_a_files_name_for_another_function(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern void func_00300000(void);\n"
                "extern void func_00300100(void);\n"
                "void func_00300200(void) { func_00300000(); }\n",
                "",
                {"unit_aliases": {"src/a.c": {"func_00300000": "func_00300100"}}})
            self.assertIn("func_00300100();", (out / "a.c").read_text())

    def test_a_callers_own_name_of_a_wrapped_function_is_the_wrapped_function(self):
        # Up Your Arsenal's main loop swaps the display lists as func_L01_004C5858_003F08C8. The port
        # wraps func_L01_004C5858, which has no C: the call ran the game's routine past the wrap.
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "libraries.tsv").write_text(
                "func_L01_004C5858\tdraw\tSwap\twrap\tnotes\tvoid (void)\n"
                "func_00300000\tdraw\tPrint\twrap\tnotes\tvoid (int)\n")
            out = self.generate(Path(tmp),
                "extern void func_L01_004C5858_003F08C8(void);\n"
                "extern void func_L01_004C5858(void);\n"
                "extern void func_00300000_00300200(int);\n"
                "void func_00300000(int a) {}\n"
                "void func_L01_003F0000(void) { func_L01_004C5858(); }\n"
                "void func_L01_003F08C8(void) { func_L01_004C5858_003F08C8(); func_00300000_00300200(1); }\n",
                "",
                {"caller_aliases": True, "libraries": "libraries.tsv"})
            text = (out / "a.c").read_text()
            self.assertEqual(text.count("func_L01_004C5858();"), 2)
            self.assertIn("func_00300000(", text)
            self.assertNotIn("func_00300000_00300200(", text)

    def test_a_call_to_another_levels_function_follows_the_definition(self):
        # rac1/ntsc's Rilgar creature (FUN_L05_002d1688) declared level 0's vector scale as
        # (float, void *, void *) and called it through its level 0 address with that type: right
        # on the EE and System V, where each kind has registers of its own; on Windows x64 the
        # scale wrote through a pointer read from a register nobody set (0.8.0's crash). The
        # call goes through the definition's type, each kind's arguments in order.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "void func_L00_001FF500(float *out, float *a, float len) { out[0] = a[0] * len; }\n"
                "extern void scale(float, void *, void *) __asm__(\"func_L00_001FF500\");\n"
                "extern float steer(float, void *, void *) __asm__(\"func_L00_0025BE00\");\n"
                "float func_L00_0025BE00(void *a, void *b, float x) { return x; }\n"
                "float func_L05_002D1688(char *moby, float len) {\n"
                "    float w[4];\n"
                "    scale(len, w, moby + 0xC0);\n"
                "    return steer(len, moby, w);\n"
                "}\n",
                "func_L00_001FF500\tshared\t64\tfa\t1\t00:001FF500\n"
                "func_L00_0025BE00\tshared\t64\tfc\t1\t00:0025BE00\n"
                "func_L05_002D1688\tlevel\t64\tfb\t1\t05:002D1688\n")
            text = (out / "a.c").read_text()
            self.assertIn("GFN(void (*)(gaddr, gaddr, float), OPENRAC_LCODE(0, 0x001FF500u))(", text)
            self.assertNotIn("GFN(void (*)(float, gaddr, gaddr)", text)
            self.assertIn("GFN(float (*)(gaddr, gaddr, float), OPENRAC_LCODE(0, 0x0025BE00u))(", text)
            from translator.checks import abicheck
            problems, stats = abicheck.check(out)
            self.assertEqual(problems, [])
            self.assertEqual(stats["known"], 2)

    def test_release_view_puts_the_releases_own_first(self):
        from translator.catalogue import program as program_mod
        p = program_mod.Program()
        entries = [(0x003468F8, "func_003468F8"), (0x003468F8, "FUN_003468F8"), (0x00270000, "Fb1bbe20c_FUN_00270000"),
                   (0x00270000, "func_00270000")]
        self.assertEqual(sorted(entries, key=p._table_order)[2:], [(0x003468F8, "FUN_003468F8"), (0x003468F8, "func_003468F8")])
        p.release_view = True
        self.assertEqual(sorted(entries, key=p._table_order),
                         [(0x00270000, "func_00270000"), (0x00270000, "Fb1bbe20c_FUN_00270000"),
                          (0x003468F8, "func_003468F8"), (0x003468F8, "FUN_003468F8")])

    def test_own_level_first_puts_the_levels_own_function_first(self):
        # Up Your Arsenal's multiplayer maps: level 39's func_L39_005F61A0 is placed in level 40 at
        # 0x004C88E8, where level 40's own func_L40_004C88E8 is the port's tie pass. The runtime
        # keeps the first entry at an address, so level 40's must come first in level 40's table.
        from translator.catalogue import program as program_mod
        p = program_mod.Program()
        entries = [(0x004C88E8, "func_L40_004C88E8"), (0x004C88E8, "func_L39_005F61A0"), (0x004C8000, "func_L39_005F6000")]
        self.assertEqual(sorted(entries, key=lambda e: p._table_order(e, 40))[1:],
                         [(0x004C88E8, "func_L39_005F61A0"), (0x004C88E8, "func_L40_004C88E8")])
        p.own_level_first = True
        self.assertEqual(sorted(entries, key=lambda e: p._table_order(e, 40)),
                         [(0x004C8000, "func_L39_005F6000"), (0x004C88E8, "func_L40_004C88E8"),
                          (0x004C88E8, "func_L39_005F61A0")])
        # The executable's table and level 39's own are as before.
        self.assertEqual(sorted(entries, key=lambda e: p._table_order(e, 39))[1:],
                         [(0x004C88E8, "func_L39_005F61A0"), (0x004C88E8, "func_L40_004C88E8")])

    def test_own_level_first_calls_the_levels_own_function(self):
        # Level 40's func_L40_004425C8 jals 0x004C88E8; the catalogue places level 39's
        # func_L39_005F61A0 there too, and its C read level 39's data (a fault on 0xCDCDCD00). With
        # own_level_first the jal calls level 40's own function; elsewhere the call is as before.
        from translator.mips import asmc
        from translator.catalogue import program as program_mod
        p = program_mod.Program()
        p.functions = {"func_L40_004C88E8": None, "func_L39_005F61A0": None}
        t = asmc.Translator.__new__(asmc.Translator)
        t.program, t.home = p, 40
        t._callee_any = lambda target, name: "func_L39_005F61A0"
        self.assertEqual(t._callee(0x004C88E8, None), "func_L39_005F61A0")
        p.own_level_first = True
        self.assertEqual(t._callee(0x004C88E8, None), "func_L40_004C88E8")
        t.home = 39
        self.assertEqual(t._callee(0x004C88E8, None), "func_L39_005F61A0")
        t.home = 40
        t._callee_any = lambda target, name: "func_0011D534"
        self.assertEqual(t._callee(0x0011D534, None), "func_0011D534")

    def test_abicheck_finds_v1_c_beside_the_releases_own(self):
        # The primary's C at the release's place beside the release's own C there is an error;
        # two spellings of one function (func_X and func_X_1) are fine.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "functions.c"
            path.write_text(
                "static const openrac_fn_entry k_exe[] = {\n"
                "    {0x003468F8u, (openrac_host_fn)game_FUN_003468F8, \"FUN_003468F8\"},\n"
                "    {0x003468F8u, (openrac_host_fn)func_003468F8, \"func_003468F8\"},\n"
                "    {0x00270000u, (openrac_host_fn)func_00270000, \"func_00270000\"},\n"
                "    {0x00270000u, (openrac_host_fn)func_00270000_1, \"func_00270000_1\"},\n};\n")
            from translator.checks import abicheck
            twins = abicheck.two_bodies(abicheck.read_tables(path)[0])
        self.assertEqual(len(twins), 1)
        self.assertIn("0x003468F8", twins[0])

    def test_abicheck_lets_two_spellings_of_the_same_code_be(self):
        # Two names of one place pass only when their C is the same code (names of parameters,
        # comments, layout and the spelling of a place aside); otherwise a release whose table is
        # rebuilt (its "placed") fails.
        from translator.checks import abicheck
        table = ("static const openrac_fn_entry k_exe[] = {\n"
                 "    {0x00270000u, (openrac_host_fn)Fb1bbe20c_FUN_00270000, \"x\"},\n"
                 "    {0x00270000u, (openrac_host_fn)func_00270000, \"func_00270000\"},\n};\n")
        same = ("int Fb1bbe20c_FUN_00270000(int a)\n{\n    return FUN_00280000(a); /* v1 */\n}\n"
                "int func_00270000(int pass_0)\n{\n    return func_00280000(pass_0);\n}\n")
        with tempfile.TemporaryDirectory() as tmp:
            gen = Path(tmp)
            (gen / "functions.c").write_text(table)
            (gen / "game_protos.h").write_text("")
            (gen / "game").mkdir()
            (gen / "game" / "a.c").write_text(same)
            at = abicheck.read_tables(gen / "functions.c")[0]
            names = {"Fb1bbe20c_FUN_00270000", "func_00270000"}
            self.assertEqual(abicheck.two_bodies(at, abicheck.definitions(gen, names)), [])
            (gen / "game" / "a.c").write_text(same.replace("return func_00280000(pass_0)", "return 1"))
            self.assertEqual(len(abicheck.two_bodies(at, abicheck.definitions(gen, names))), 1)
            # Two that do nothing alike pass whatever their parameters: hostgen's stubs for a
            # function without C, or void functions without a statement. A stub beside an empty
            # function, or an empty one returning a value, does not.
            stub = ("void {0}({1}) {{\n    static openrac_reach_site site_ = {{\"{0}\", \"no-c\", 0, 0, 0}};\n"
                    "    openrac_guest_reach(&site_);\n}}\n")
            (gen / "stubs.c").write_text(stub.format("Fb1bbe20c_FUN_00270000", "gaddr a0")
                                         + stub.format("func_00270000", "gaddr a0, int a1"))
            (gen / "game" / "a.c").write_text("")
            self.assertEqual(abicheck.two_bodies(at, abicheck.definitions(gen, names)), [])
            (gen / "stubs.c").write_text("")
            (gen / "game" / "a.c").write_text("void Fb1bbe20c_FUN_00270000(void)\n{\n}\n"
                                              "void func_00270000(gaddr pass_0)\n{\n    /* nothing */\n}\n")
            self.assertEqual(abicheck.two_bodies(at, abicheck.definitions(gen, names)), [])
            (gen / "stubs.c").write_text(stub.format("func_00270000", "gaddr a0"))
            (gen / "game" / "a.c").write_text("void Fb1bbe20c_FUN_00270000(void)\n{\n}\n")
            self.assertEqual(len(abicheck.two_bodies(at, abicheck.definitions(gen, names))), 1)
            (gen / "stubs.c").write_text("")
            (gen / "game" / "a.c").write_text("void Fb1bbe20c_FUN_00270000(void)\n{\n}\n"
                                              "int func_00270000(void)\n{\n}\n")
            self.assertEqual(len(abicheck.two_bodies(at, abicheck.definitions(gen, names))), 1)
            # Two that only return an integer 0 pass whatever their parameters; a 1 does not.
            zero = ("unsigned int Fb1bbe20c_FUN_00270000(void)\n{\n    return (unsigned int)(((unsigned int)(0)));\n}\n"
                    "unsigned int func_00270000(int pass_0)\n{\n    return 0;\n}\n")
            (gen / "game" / "a.c").write_text(zero)
            self.assertEqual(abicheck.two_bodies(at, abicheck.definitions(gen, names)), [])
            (gen / "game" / "a.c").write_text(zero.replace("return 0;", "return 1;"))
            self.assertEqual(len(abicheck.two_bodies(at, abicheck.definitions(gen, names))), 1)
            (gen / "game" / "a.c").write_text(same.replace("return func_00280000(pass_0)", "return 1"))
            config = gen / "cfg"
            (config / "host").mkdir(parents=True)
            (config / "hostgen.json").write_text(json.dumps({"release": {"table": "t.json"}}))
            (config / "t.json").write_text(json.dumps({"names": {}}))
            self.assertFalse(abicheck.strict_twins(config / "host"))
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(abicheck.main([str(gen), "--host", str(config / "host")]), 0)
            (config / "t.json").write_text(json.dumps({"names": {}, "placed": []}))
            self.assertTrue(abicheck.strict_twins(config / "host"))
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(abicheck.main([str(gen), "--host", str(config / "host")]), 1)

    def test_abicheck_finds_a_long_long_passed_as_an_int(self):
        with tempfile.TemporaryDirectory() as tmp:
            gen = Path(tmp)
            (gen / "game_protos.h").write_text("void func_0027E4A8(float a0, int a1, long long a2);\n")
            (gen / "functions.c").write_text(
                "static const openrac_fn_entry k_exe[] = {\n"
                "    {0x0027E4A8u, (openrac_host_fn)func_0027E4A8, \"func_0027E4A8\"},\n};\n")
            (gen / "a.c").write_text(
                "void func_002729A0(gaddr a0)\n{\n"
                "    GFN(void (*)(float, int, int), OPENRAC_CODE(0x0027E4A8u))(1.0f, 2, 3);\n"
                "    GFN(void (*)(float, int, long long), OPENRAC_CODE(0x0027E4A8u))(1.0f, 2, 3);\n"
                "}\n")
            from translator.checks import abicheck
            problems, _ = abicheck.check(gen)
            self.assertEqual(len(problems), 1, problems)
            self.assertIn("a.c:3:", problems[0])
            self.assertIn("argument 3 is int for long long", problems[0])

    def test_abicheck_leaves_the_registers_form_with_its_stack_doublewords(self):
        # A call through an address passes the EE's registers as they are and, since #896, four
        # doublewords from 0($sp): the callee's thunk takes them by kind, so position decides nothing.
        with tempfile.TemporaryDirectory() as tmp:
            gen = Path(tmp)
            (gen / "game_protos.h").write_text("float func_004439C0(float a0, float a1);\n")
            (gen / "functions.c").write_text(
                "static const openrac_fn_entry k_exe[] = {\n"
                "    {0x004439C0u, (openrac_host_fn)func_004439C0, \"func_004439C0\"},\n};\n")
            regs = ", ".join(["openrac_u64"] * 8 + ["float"] * 8 + ["openrac_u64"] * 4)
            args = ", ".join(["0"] * 8 + ["0.0f"] * 8 + ["0"] * 4)
            ints = ", ".join(["openrac_u64"] * 12)
            (gen / "a.c").write_text(
                "void func_002729A0(gaddr a0)\n{\n"
                f"    f0 = GFN(float (*)({regs}), OPENRAC_CODE(0x004439C0u))({args});\n"
                f"    GFN(int (*)({ints}), OPENRAC_CODE(0x004439C0u))({', '.join(['0'] * 12)});\n"
                "    GFN(float (*)(int, float), OPENRAC_CODE(0x004439C0u))(1, 2.0f);\n"
                "}\n")
            from translator.checks import abicheck
            problems, _ = abicheck.check(gen)
            self.assertEqual(len(problems), 1, problems)
            self.assertIn("a.c:5:", problems[0])

    def test_without_the_disc_a_verified_signature_the_port_calls_is_declared(self):
        from translator.mips import asmc
        from translator.catalogue.program import Program
        program = Program()
        a = {"signatures": {"func_00284D30": "unsigned long long (int)", "func_00284F80": "void (int)"}}
        asmc.apply_signatures(program, a, discovered=False,
                              host_text="u64 t = func_00284D30(tex);\n")
        self.assertEqual(sorted(program.functions), ["func_00284D30"])
        self.assertTrue(program.functions["func_00284D30"].sig.prototyped)

    def test_without_the_disc_map_copies_have_prototypes_for_host_macros(self):
        """Token-pasted map names in host C need declarations even without disc discovery."""
        from translator.mips import asmc
        from translator.catalogue.program import Program
        symbol = "func_L40_00468070"
        config = {"copy_signatures": {symbol: "unsigned long long (int)"}}
        program = Program()
        asmc.apply_signatures(program, config, discovered=False)
        self.assertTrue(program.functions[symbol].asm)
        self.assertTrue(program.functions[symbol].sig.prototyped)

        program = Program()
        asmc.apply_signatures(program, config, discovered=True)
        self.assertNotIn(symbol, program.functions)

    def test_abicheck_places_a_static_in_its_files_program(self):
        # frontbin's static TextA_3EB728 calls 0x00391210, frontbin's function there, not the
        # boot executable's other code at that address.
        with tempfile.TemporaryDirectory() as tmp:
            gen = Path(tmp)
            (gen / "game_protos.h").write_text(
                "void func_00391210(int a0, float a1);\nvoid func_00391210__frontbin(int a0, int a1);\n"
                "void func_003EB7D0__frontbin(void);\n")
            (gen / "functions.c").write_text(
                "static const openrac_fn_entry k_exe[] = {\n"
                "    {0x00391210u, (openrac_host_fn)func_00391210, \"func_00391210\"},\n};\n"
                "static const openrac_fn_entry k_overlay_100[] = {\n"
                "    {0x00391210u, (openrac_host_fn)func_00391210__frontbin, \"func_00391210__frontbin\"},\n"
                "    {0x003EB7D0u, (openrac_host_fn)func_003EB7D0__frontbin, \"func_003EB7D0__frontbin\"},\n};\n")
            (gen / "a.c").write_text(
                "static void game_TextA_3EB728(int d)\n{\n"
                "    GFN(void (*)(int, int), (0x00391210u))(d, 2);\n"
                "}\n"
                "void func_003EB7D0__frontbin(void)\n{\n"
                "    game_TextA_3EB728(1);\n"
                "}\n")
            from translator.checks import abicheck
            problems, stats = abicheck.check(gen)
            self.assertEqual(problems, [])
            self.assertEqual(stats["known"], 1)

    def test_abicheck_finds_a_call_whose_positions_differ(self):
        with tempfile.TemporaryDirectory() as tmp:
            gen = Path(tmp)
            (gen / "game_protos.h").write_text(
                "void func_L00_001FF500(gaddr a0, gaddr a1, float a2);\nint func_00100000(gaddr a0);\n")
            (gen / "functions.c").write_text(
                "static const openrac_fn_entry k_exe[] = {\n"
                "    {0x00100000u, (openrac_host_fn)func_00100000, \"func_00100000\"},\n};\n"
                "static const openrac_fn_entry k_overlay_00[] = {\n"
                "    {0x001FF500u, (openrac_host_fn)func_L00_001FF500, \"func_L00_001FF500\"},\n};\n")
            (gen / "a.c").write_text(
                "void func_L05_002D1688(gaddr moby)\n{\n"
                "    GFN(void (*)(float, gaddr, gaddr), OPENRAC_LCODE(0, 0x001FF500u))(1.0f, moby, moby);\n"
                "    GFN(void (*)(gaddr, gaddr, float), OPENRAC_LCODE(0, 0x001FF500u))(moby, moby, 1.0f);\n"
                "    float x = GFN(float (*)(gaddr), OPENRAC_CODE(0x00100000u))(moby);\n"
                "    GFN(float (*)(gaddr), OPENRAC_CODE(0x00100000u))(moby);\n"
                "    GFN(void (*)(float), GREF(gaddr, moby))(x);\n"
                "}\n")
            from translator.checks import abicheck
            problems, stats = abicheck.check(gen)
            self.assertEqual(len(problems), 2, problems)
            self.assertIn("a.c:3:", problems[0])
            self.assertIn("argument 1", problems[0])
            self.assertIn("a.c:5:", problems[1])
            self.assertIn("reads a float result, returns int", problems[1])
            self.assertEqual(stats, {"calls": 5, "known": 4, "unknown": 1})

    def test_an_entry_inside_a_catalogue_place_answers_calls(self):
        # hostgen.json "entries": rac1's HUD gauge draw starts 0x20 bytes into its catalogue place.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "int func_L06_0024A080(char *p) { return p[0]; }\n",
                "func_L06_0024A080\tshared\t940\tfp\t2\t06:0024A080,07:00262970\n",
                {"entries": {"func_L06_0024A080": "0x20"}})
            text = (out / "functions.c").read_text()
            for addr in ("0x0024A080u", "0x0024A0A0u", "0x00262970u", "0x00262990u"):
                self.assertIn(f"{{{addr}, (openrac_host_fn)func_L06_0024A080", text)

    def test_calls_as_takes_a_levels_own_variant(self):
        # hostgen.json "calls_as": the C says one name, the level's jal goes to another.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "void func_L00_002B6BC8(void) {}\nvoid func_L04_002DCE78(void) {}\n"
                "void func_L04_002E04A8(void) { func_L00_002B6BC8(); }\n",
                "func_L00_002B6BC8\tshared\t8\tfp\t1\t00:002B6BC8\n"
                "func_L04_002DCE78\tshared\t8\tfp\t1\t04:002DCE78\n"
                "func_L04_002E04A8\tlevel\t8\tfp\t1\t04:002E04A8\n",
                {"calls_as": {"func_L04_002E04A8": {"func_L00_002B6BC8": "func_L04_002DCE78"}}})
            text = "".join(f.read_text() for f in out.rglob("*.c"))
            self.assertIn("func_L04_002DCE78();", text)

    def test_caller_aliases_of_a_wrapped_level_function_call_the_port(self):
        # hostgen.json "caller_aliases": rac3's main loop declares the level's list swap with its
        # own address after the name, and the disc's code gives that name a translation of its own.
        # The call is the port's wrapper's; one of a function the port leaves alone stays.
        swap, other = "func_L01_004C5858", "func_L01_004C5900"
        source = "".join(f"void {name}(void) {{}}\nvoid {name}_003F08C8(void) {{}}\n" for name in (swap, other))
        source += f"void func_L01_003F08C8(void) {{ {swap}_003F08C8(); {other}_003F08C8(); }}\n"
        places = "".join(f"func_L01_{at}\tlevel\t8\tfp\t1\t01:{at}\n" for at in ("004C5858", "004C5900", "003F08C8"))
        for on in (True, False):
            with self.subTest(caller_aliases=on), tempfile.TemporaryDirectory() as tmp:
                (Path(tmp) / "libraries.tsv").write_text(
                    f"# symbol\tlibrary\tname\tport\n{swap}\tdraw\tListSwap\twrap\n")
                out = self.generate(Path(tmp), source, places, {"libraries": "libraries.tsv", "caller_aliases": on})
                loop = (out / "a.c").read_text().split("void func_L01_003F08C8(void)")[1]
                self.assertIn(f"{swap}();" if on else f"{swap}_003F08C8();", loop)
                self.assertIn(f"{other}_003F08C8();", loop)

    def test_more_places_give_a_function_copies_the_catalogue_named_otherwise(self):
        # hostgen.json "more_places": rac2's Galactic Map list, 16 bytes into another row.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "int func_L00_00354DF8(char *p) { return p[0]; }\n",
                "func_L00_00354DF8\tlevel\t272\tfp\t1\t00:00354DF8\n",
                {"more_places": {"func_L00_00354DF8": "03:003564D0,19:00352E28"}})
            text = (out / "functions.c").read_text()
            for addr in ("0x00354DF8u", "0x003564D0u", "0x00352E28u"):
                self.assertIn(f"{{{addr}, (openrac_host_fn)func_L00_00354DF8", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_levels_own_name_does_not_hide_the_executables_function(self):
        # rac2's ref_L00_003DC3E0_07 is rand (0x001163B0): its stub in level 0's table answered every
        # call of rand through its address there, with 0.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern int func_L00_001163B0(void);\nint func_001163B0(void) { return 4; }\n"
                "int func_L00_00300000(void) { return func_L00_001163B0(); }\n",
                "func_L00_00300000\tlevel\t16\tfp\t1\t00:00300000\n", {"relocate": [0x1A7C80, 0x500000]})
            text = (out / "functions.c").read_text()
        self.assertEqual(text.count("{0x001163B0u, "), 1)
        self.assertIn("{0x001163B0u, (openrac_host_fn)func_001163B0", text)

    def test_a_release_catalogues_boot_place_answers_calls_in_the_executable(self):
        # NTSC-J's card menu calls 0x0020A448, a copy of func_L00_0024BAE8. A copy that uses level
        # data is kept too (the runtime pairs its data). One whose bytes differ from the primary's
        # is kept where the release's map.tsv says its C matches there, else skipped.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern int D_0015EFB0;\nextern int D_L00_001B9E70;\n"
                "void func_L00_0024BAE8(void) { D_0015EFB0 = 3; }\n"
                "void func_L00_00280708(void) { D_L00_001B9E70 = 0; }\n"
                "void func_L00_00280740(void) { D_0015EFB0 = 4; }\n"
                "void func_L00_002807A0(void) { D_0015EFB0 = 5; }\n",
                "# name\tkind\tsize\tfingerprint\tcounterpart\tmethod\tsimilarity\tsame\tplaces\n"
                "func_L00_0024BAE8\texe\t116\tf1\tfunc_L00_0024BAE8\tfingerprint\t1.00\tyes\t"
                "boot:0020A448,00:0024BAE8,01:00260A10\n"
                "func_L00_00280708\texe\t56\tf2\tfunc_L00_00280708\tfingerprint\t1.00\tyes\t"
                "boot:002238F0,00:00280708,01:00297248\n"
                "func_L00_00280740\texe\t92\tf3\tfunc_L00_00280740\taligned\t0.96\tno\t"
                "boot:00223928,00:00280740,01:00297280\n"
                "func_L00_002807A0\texe\t40\tf4\tfunc_L00_002807A0\taligned\t0.90\tno\t"
                "boot:00223988,00:002807A0,01:002972E0\n",
                {"relocate": [0x15F000, 0x250000]},
                "func_L00_002807A0\tsrc/versions/jp/a.c\tmatch\tboot:00223988\t40\t100.00\n")
            text = (out / "functions.c").read_text()
            exe = text.split("static const openrac_fn_entry k_exe[] = {", 1)[1].split("};", 1)[0]
            self.assertIn("{0x0020A448u, (openrac_host_fn)func_L00_0024BAE8", exe)
            self.assertIn("{0x002238F0u, (openrac_host_fn)func_L00_00280708", exe)
            self.assertIn("OPENRAC_LDATA(0, ", "".join(f.read_text() for f in out.glob("*.c")))
            self.assertNotIn("0x00223928u", exe)  # its bytes differ there
            self.assertIn("{0x00223988u, (openrac_host_fn)func_L00_002807A0", exe)
            for addr in ("0x0024BAE8u", "0x00260A10u"):
                self.assertIn(f"{{{addr}, (openrac_host_fn)func_L00_0024BAE8", text)
            report = json.loads((out / "report.json").read_text())
            self.assertEqual(report["places_without_function"], [])

    def test_a_second_spelling_keeps_its_places_the_other_does_not_have(self):
        # PAL v1's catalogue gives func_001F91A8 (fastfunc) the place of the port's own level 0
        # function among its own: it still answers calls at its other places.
        with tempfile.TemporaryDirectory() as tmp:
            out = self.generate(Path(tmp),
                "extern int D_0015ED60;\n"
                "int func_00301000(void) { return D_0015ED60; }\n"
                "int func_L00_00301100(void) { return 1; }\n",
                "func_00301000\texe\t16\tfp\t1\t00:00301100,00:00301200\n",
                {"host_functions": ["func_L00_00301100"]})
            text = (out / "functions.c").read_text()
            self.assertIn("{0x00301200u, (openrac_host_fn)func_00301000", text)
            self.assertIn("{0x00301100u, (openrac_host_fn)func_L00_00301100", text)
            self.assertNotIn("{0x00301100u, (openrac_host_fn)func_00301000", text)

    @unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
    def test_a_copys_call_keeps_a_returns_64_result_whole(self):
        # rac1's EnvMapA_Draw (Kalebo, two copies) passes GetEffectTex's 64-bit TEX0 to
        # VU1_addGSregister; its unit declares GetEffectTex int. Called through the running copy's
        # place, the call keeps the 64 bits a direct call keeps (hostgen.json "returns_64").
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "extern int func_L00_00320000(int);\n"
                "extern void func_00330000(int, long long);\n"
                "void func_L00_00300000(void) { func_00330000(6, func_L00_00320000(41)); }\n")
            (src / "src" / "b.c").write_text(
                "unsigned long long func_L00_00320000(int i) { return (unsigned long long)i << 40; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00300000\tshared\t76\tfingerprint\t3\t00:00300000,00:00300050,01:00310000\n"
                "func_L00_00320000\tshared\t40\tfingerprint\t2\t00:00320000,01:00340000\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000], "returns_64": ["func_L00_00320000"],
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            text = (out / "a.c").read_text()
            self.assertIn("openrac_call_in_copy(0, 0x00300000u, 76u, openrac_self_, 0x00320000u)", text)
            self.assertIn("GFN(unsigned long long (*)(int", text)
            self.assertNotIn("GFN(int (*)(int", text)

    def test_a_shared_function_reads_another_levels_name_from_that_level(self):
        # func_L00_002A5368 says D_L24_0025B710: read as level 0's, the hero's nodes landed on another
        # table in level 1 and the two lists ran into each other.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "extern char D_L24_0025B710[];\n"
                "char *func_L00_00300000(void) { return D_L24_0025B710; }\n")
            (src / "functions.tsv").write_text(
                "func_L00_00300000\tshared\t8\tfingerprint\t2\t00:00300000,24:00310000\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "places": "functions.tsv",
                "relocate": [0x1A7C80, 0x500000], "level_short_names": "^func_(?P<addr>[0-9A-F]{6,8})$",
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("OPENRAC_LDATA(24, 0x0025B710u)", (out / "a.c").read_text())

    def test_formed_as_relocates_the_address_the_code_forms(self):
        # Going Commando's arena table starts at the program's end rounded up: its code forms only
        # end + 0x3FFF, so that sum is what pairing the programs finds, and the end alone never moves.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "game"
            (src / "src").mkdir(parents=True)
            (src / "src" / "a.c").write_text(
                "extern char program_end[];\n"
                "unsigned int func_00290000(void) { return (unsigned int)program_end + 0x3FFF; }\n")
            (src / "symbols.txt").write_text("program_end = 0x00351FC0;\n")
            (root / "hostgen.json").write_text(json.dumps({
                "sources": ["src"], "includes": [], "symbols": ["symbols.txt"],
                "relocate": [0x1A7C80, 0x500000], "formed_as": {"program_end": "0x00355FBF"},
            }))
            out = root / "gen"
            self.assertEqual(hostgen.main(["--game", str(root / "hostgen.json"),
                                           "--source", str(src), "--out", str(out),
                                           "--jobs", "1", "--quiet"]), 0)
            self.assertIn("(OPENRAC_DATA(0x00355FBFu) - 0x00003FFFu)", (out / "a.c").read_text())


class HostNames(unittest.TestCase):
    def test_a_symbol_with_characters_c_has_no_use_for(self):
        # GCC 2.95's static constructors, named after their source file.
        self.assertRegex(program_module.cname("_GLOBAL_$I$CORE_camera.cppyGcaaa"), r"^\w+$")
        self.assertEqual(program_module.cname("_GLOBAL_$I$CORE_camera.cppyGcaaa"), program_module.cname("_GLOBAL__I_CORE_camera_cppyGcaaa"))


class TypeStrings(unittest.TestCase):
    def test_declarators(self):
        cases = {
            "int": "int x",
            "char *": "gaddr x",
            "S [4]": "S x[4]",
            "void (*)(int)": "gaddr x",
            "int (*[4])(void)": "gaddr x[4]",
            "float *[3][2]": "gaddr x[3][2]",
            "struct (unnamed struct at src/a.c:3:9)": "struct openrac_anon_src_a_c_3_9 x",
            "union S::(anonymous at a.c:1:25)": "union openrac_anon_a_c_1_25 x",
            "enum (unnamed enum at src/a.c:5:2)": "int x",
            "void (int) __attribute__((noreturn))": "void x(int)",
            "struct Moby *[count]": "gaddr x[count]",
        }
        for text, want in cases.items():
            with self.subTest(text):
                self.assertEqual(ctype.declare(ctype.parse(text), "x"), want)

    def test_function_pointer_type(self):
        t = ctype.parse("int (float, int, ...)")
        self.assertEqual(ctype.fn_pointer(t), "int (*)(float, int, ...)")


class Preparation(unittest.TestCase):
    def test_c_that_leans_on_the_c_before_it_in_its_unit(self):
        # rac3-decomp builds func_L07_003BDB38.c joined to the C before it, which includes common.h.
        text = "u8 f(void) { return 1; }\n"
        for name, head in (("func_L07_003BDB38", '#include "common.h"\n'), ("func_L07_003BDB39", "")):
            self.assertEqual(prep.apply_decomp_workarounds(f"src/us/levels/{name}.c", text), head + text)

    def test_readable_names_are_written_as_their_address_names(self):
        # rac1/pal's names.h: a definition under its readable name is still the matched C of
        # func_0022F4C8, so the port's own copy of that function steps aside.
        aliases = prep.read_aliases('#define DrawQuads    func_0022F4C8\n#define D_X D_00100000\n')
        self.assertEqual(aliases, {"DrawQuads": "func_0022F4C8", "D_X": "D_00100000"})
        src = ('#define DrawQuads func_0022F4C8\n'
               'void DrawQuads(char *m) { /* DrawQuads */ char *s = "DrawQuads"; DrawQuadsX(m); }\n'
               'INCLUDE_ASM("asm", func_0022F4C0);\n')
        out = prep.unalias(src, aliases)
        self.assertIn('#define DrawQuads func_0022F4C8\nvoid func_0022F4C8(char *m) { /* DrawQuads */ '
                      'char *s = "DrawQuads"; DrawQuadsX(m); }', out)
        both = 'void func_0022F4C0(void) {}\nvoid func_0022F4C8(char *m) {}\n'
        text = prep.use_candidates(out, {"func_0022F4C0": both}, set())
        self.assertEqual(text.count("void func_0022F4C8(char *m)"), 1)

    def test_a_readable_name_defined_again_takes_its_address_name(self):
        # rac1-decomp's loaders.c (f911d6e4): under OPENRAC_HOSTGEN it #undefs a readable name and
        # defines it again from the block's first base; its uses become the address name, so the
        # new definition has to be that name too.
        # A readable name defined over its own address with no #undef (a cast for its calls)
        # stays a macro of that name.
        aliases = {"class_resource_ids": "D_001CBE40", "compressed_class_resources": "D_001CBEA0",
                   "is_point_inside_clip_volume": "func_00215570"}
        src = ('extern int class_resource_ids[];\n'
               '#undef compressed_class_resources\n'
               '#define compressed_class_resources ((int *)((char *)class_resource_ids + 0x60))\n'
               'int f(int i) { return compressed_class_resources[i]; }\n'
               '#define is_point_inside_clip_volume ((int (*)(void *, int))func_00215570)\n')
        out = prep.unalias(src, aliases)
        self.assertIn('#undef D_001CBEA0\n'
                      '#define D_001CBEA0 ((int *)((char *)class_resource_ids + 0x60))\n'
                      'int f(int i) { return D_001CBEA0[i]; }\n'
                      '#define is_point_inside_clip_volume ((int (*)(void *, int))func_00215570)\n', out)

    def test_carried_names_become_the_address_names_of_their_values(self):
        # Going Commando keeps rac1-decomp's names (rac1's addresses) for what it has not named;
        # its build's table of derived values says where each is in this game, macro bodies too.
        table = json.dumps({"values": {"r1_func_0011DB98": "0x0011f818", "r1_D_00158300": "0x00140300",
                                       "D_00115E38": "0x00115e38", "Fbbb7bee1_FUN_00282A38": "0x00282a38"}})
        aliases = prep.read_carried_aliases(table)
        self.assertEqual(aliases, {"r1_func_0011DB98": "func_0011F818", "r1_D_00158300": "D_00140300"})
        src = ('extern char r1_D_00158300[];\n'
               '#define SIFCMD ((char *) r1_D_00158300)\n'
               'void f(void) { r1_func_0011DB98(1, 2); /* r1_func_0011DB98 */ }\n')
        out = prep.unalias(src, aliases)
        self.assertIn('extern char D_00140300[];\n#define SIFCMD ((char *) D_00140300)\n', out)
        self.assertIn('func_0011F818(1, 2); /* r1_func_0011DB98 */', out)

    def test_a_table_of_derived_values_gives_symbols(self):
        program = hostgen.Program()
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "placed.json"
            path.write_text(json.dumps({"values": {"BOOT_D_001395B8": "0x001395b8", "§.text": "0x1"}}))
            self.assertEqual(hostgen.read_symbols(path, program), 1)
        self.assertEqual(program.symbols, {"BOOT_D_001395B8": 0x001395B8})

    def test_a_level_build_derived_global_has_its_level_address(self):
        # A matched level function's ref_LNN_ global, which only that level's build derives
        # ({"levels": {name: [level, value]}}), is data at that level's address.
        program = hostgen.Program()
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "derived.json"
            path.write_text(json.dumps({"values": {}, "levels": {"ref_L00_003A7AF0_00": [0, "0x001b286c"]}}))
            hostgen.read_symbols(path, program)
        self.assertEqual(program.data_address("ref_L00_003A7AF0_00"), 0x001B286C)
        self.assertEqual(program.data_level("ref_L00_003A7AF0_00"), 0)
        self.assertIsNone(program.data_address("ref_L00_00000000_00"))
        # Its $gp view (common.h's SDATA labels it name__gp) is the same global.
        self.assertEqual(program.data_address("ref_L00_003A7AF0_00__gp"), 0x001B286C)
        self.assertEqual(program.data_level("ref_L00_003A7AF0_00__gp"), 0)

    def test_a_level_build_derived_callee_is_the_function_at_that_place(self):
        # ref_L02_003CC7B0_01, a callee a level's build derived, sits where the catalogue has
        # another function's level copy: it is that function, with its places.
        program = hostgen.Program()
        program.places = {"func_00283CF0": [(2, 0x002F3158), (0, 0x002F00A0)]}
        program.level_names = {"ref_L02_003CC7B0_01": (2, 0x002F3158)}
        self.assertEqual(program.code_places("ref_L02_003CC7B0_01"), program.code_places("func_00283CF0"))

    def test_a_name_of_a_split_function_is_the_variant_at_its_own_place(self):
        # Going Commando USA v2.00 spells level 0's draw callback register func_L00_002E7920_local.
        # split_places.tsv gives that function's places to two variants: the overlay list's
        # register (func_0027D640) in most levels, the late list's (func_L08_002F3618) in levels 8,
        # 9, 19 and 30. The name's own place, level 0's 0x002E7920, is the overlay list's,
        # whichever row the table lists last: taken as the late list's, every level's callers
        # registered their callbacks into the late list.
        for rows in ((("func_0027D640", [(0, 0x002E7920), (1, 0x002DCF08)]), ("func_L08_002F3618", [(8, 0x002F3618)])),
                     (("func_L08_002F3618", [(8, 0x002F3618)]), ("func_0027D640", [(0, 0x002E7920), (1, 0x002DCF08)]))):
            program = hostgen.Program()
            program.splits_keep_names = True
            program.places["func_L00_002E7920"] = [(0, 0x002E7920), (1, 0x002DCF08), (8, 0x002F3618)]
            for variant, places in rows:
                program_module.split_places(program, "func_L00_002E7920", variant, places)
            self.assertEqual(program.code_places("func_L00_002E7920_local"), [(0, 0x002E7920), (1, 0x002DCF08)])
        # A variant split off a name whose own place no variant took keeps that name's address.
        program = hostgen.Program()
        program.splits_keep_names = True
        program.places["func_L00_002E6CF0"] = [(1, 0x002DC438)]
        program_module.split_places(program, "func_L00_002E6CF0", "func_0027CDC8", [(1, 0x002DC438)])
        self.assertEqual(program.code_places("func_L00_002E6CF0_local"), [(1, 0x002DC438)])

    def test_a_family_name_is_where_the_build_put_it(self):
        # Going Commando's F<hash>_FUN_ names state v1.01's address; another release's build puts
        # the function elsewhere (USA v2.00's F081de6c9_FUN_00335FC8 is its func_00336DD0).
        program = hostgen.Program()
        program.code_names = [re.compile(r"^(?:F[0-9a-f]{8}_)?(?:func|FUN)_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$")]
        program.derived_code = {"F081de6c9_FUN_00335FC8": 0x00336DD0, "func_00128A48": 0x00128A50,
                                "func_00112380": 0x00112380}
        self.assertEqual(program.code_places("F081de6c9_FUN_00335FC8"), [(-1, 0x00336DD0)])
        # A catalogue name the build linked to its entry, after a fill word, is entered there.
        self.assertEqual(program.code_places("func_00128A48"), [(-1, 0x00128A50)])
        self.assertEqual(program.code_places("func_00112380"), [(-1, 0x00112380)])
        self.assertEqual(program.code_places("func_00112390"), [(-1, 0x00112390)])

    def test_a_catalogue_name_is_entered_at_its_entry(self):
        # PAL's pad poll calls scePad2Read by its catalogue name, func_00128A48, entered after a
        # fill word at 0x00128A50, the libraries' row: the call is the port's function. And the
        # entry's own spelling (func_002E7968, a callback PAL's C takes) is the function there, not
        # level 0's copy of another at that address.
        program = hostgen.Program()
        program.code_names = [re.compile(r"^func_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$")]
        program.executable_entry_at = {0x00128A48: 0x00128A50, 0x002E7964: 0x002E7968}
        program.host = {"func_00128A50"}
        program.functions["func_00128A48"] = hostgen.Function(
            "func_00128A48", hostgen.Signature(ctype.Base("int"), (), False, False), "src/core/00128898.c")
        program.functions["func_002E7964"] = hostgen.Function(
            "func_002E7964", hostgen.Signature(ctype.Base("int"), (), False, False), "src/pal/game/002E7964.c")
        program.places["func_0027CD60"] = [(0, 0x002E7968)]
        program.bare_names_in_level_0 = True
        program.index_places()
        self.assertEqual(program.code_places("func_00128A48"), [(-1, 0x00128A50)])
        self.assertEqual(program.canonical("func_00128A48"), "func_00128A50")
        self.assertEqual(program.canonical("func_002E7968"), "func_002E7964")
        # A bare name is level 0's function at that address only where the executable starts none:
        # v2.00's func_002CB038 (assembly, no C yet) is not level 0's func_L00_002CB038.
        program.places["func_L00_002CB038"] = [(0, 0x002CB038)]
        program.functions["func_L00_002CB038"] = hostgen.Function(
            "func_L00_002CB038", hostgen.Signature(ctype.Base("int"), (), False, False), "src/levels/shared/L00_x.c")
        program.index_places()
        self.assertEqual(program.canonical("func_002CB038"), "func_L00_002CB038")
        program.executable_starts = {0x002CB038}
        self.assertEqual(program.canonical("func_002CB038"), "func_002CB038")

    def test_another_name_of_a_host_place_calls_the_port_function(self):
        # rac3-decomp names a function per caller file (func_0011A264_00398288 for memset); with a
        # libraries.tsv host row at that address the name had no C and was a stub that did nothing.
        program = hostgen.Program()
        program.code_names = [re.compile(r"^func_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{8})$")]
        program.host = {"func_00100000"}
        sig = hostgen.Signature
        program.functions["func_00100000"] = hostgen.Function(
            "func_00100000", sig(ctype.Base("int"), (ctype.Base("int"), ctype.Base("float")), False, True))
        alias = hostgen.Function(
            "func_00100000_00200000", sig(ctype.Base("int"), (ctype.Base("float"), ctype.Base("int")), False, True))
        program.functions[alias.symbol] = alias
        program.symbols[alias.symbol] = 0x00100000
        program.index_places()
        self.assertEqual(hostgen.host_alias_call(program, alias), "func_00100000((int)a1, (float)a0)")
        self.assertIsNone(hostgen.host_alias_call(program, program.functions["func_00100000"]))

    def test_each_declarator_keeps_its_own_assembler_name(self):
        # Batalia: several names in one extern statement each reach their own symbol, not the first's.
        src = ('extern float func_A(int),func_B(float), *D_C;\n'
               'void f(void) { func_B(1.0f); func_A(2); }\n')
        out = prep.own_declarations(src, "_hc1")
        self.assertIn('func_A_hc1(int) __asm__("func_A")', out)
        self.assertIn('func_B_hc1(float) __asm__("func_B")', out)
        self.assertIn('*D_C_hc1 __asm__("D_C")', out)
        self.assertIn("func_B_hc1(1.0f); func_A_hc1(2);", out)
        self.assertEqual(out.count("\n"), src.count("\n"))

    def test_a_labelled_va_list_library_name_is_renamed(self):
        # The US vfprintf: named like the library's, bound to a game address, taking a game pointer.
        src = ('s32 vfprintf(FILE *fp, const char *f, void *ap) __asm__("FUN_00116da8");\n'
               's32 vfprintf(FILE *fp, const char *f, void *ap) { return vfprintf(fp, f, ap); }\n'
               'char *s = "vfprintf(";\n'
               'extern __typeof__(vfprintf) func_00116DA8 __attribute__((alias("FUN_00116da8")));\n')
        out = prep.rename_va_builtins(src)
        self.assertEqual(out.count("vfprintf_game("), 3)
        self.assertIn('"vfprintf("', out)
        self.assertIn("__typeof__(vfprintf_game)", out)
        self.assertEqual(prep.rename_va_builtins("int vfprintf(void *, const char *, void *);\n"),
                         "int vfprintf(void *, const char *, void *);\n")

    def test_commas_in_a_parameter_list_do_not_split(self):
        src = "extern int func_A(int, float);\n"
        self.assertEqual(prep.split_declarators(src), src)

    def test_long_constant_suffix_is_widened(self):
        # The EE's long is 64 bits: 1UL << 60 must stay a 64-bit shift.
        src = 'x = 1UL << 60; y = 0xFE00L; z = 3LU; w = 5ULL; s = "2L";'
        self.assertEqual(prep.widen_long(src),
                         'x = 1ULL << 60; y = 0xFE00LL; z = 3LLU; w = 5ULL; s = "2L";')

    def test_long_is_64_bit(self):
        src = 'long a; unsigned long b; long long c; char *s = "long"; /* long */'
        self.assertEqual(prep.widen_long(src),
                         'long long a; unsigned long long b; long long c; char *s = "long"; /* long */')

    def test_long_long_of_the_games_compiler_is_128_bit(self):
        # SN's GCC 2.95.3 has a 128-bit long long: a quadword clear or copy through it moves 16 bytes.
        src = ('*(long long *)&b = 0; unsigned long long p; signed long long int q; long x;\n'
               'typedef union { unsigned long long v __attribute__((mode(TI))); float f[4]; } H;\n'
               '*(unsigned long long __attribute__((mode(TI))) *)a = 0; /* long long */ s = "long long"; n = 5LL;\n')
        out = prep.widen_long_long(src).split("\n")
        self.assertEqual(out[0], "*(openrac_ti *)&b = 0; openrac_uti p; openrac_ti q; long x;")
        self.assertEqual(out[1], "typedef union { openrac_uti v __attribute__((mode(TI))); float f[4]; } H;")
        self.assertEqual(out[2], '*(unsigned long long __attribute__((mode(TI))) *)a = 0; /* long long */ s = "long long"; n = 5LL;')
        # widen_long runs after it: the 64-bit long stays the only long long.
        self.assertEqual(prep.prepare(prep.widen_long_long(src)).split("\n")[0],
                         "*(openrac_ti *)&b = 0; openrac_uti p; openrac_ti q; long long x;")

    def test_long_long_128_units_leave_out_the_other_compilers_objects(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            for rel in ("src/core/a.c", "src/core/lib.c", "src/game/b.c", "src/libgcc/c.c"):
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text("long long x;\n")
            (root / "config").mkdir()
            (root / "config/objects").write_text("# object address compiler\n"
                                                 "build-sn/core/a.o 0x100000 sn\nbuild-sn/core/lib.o 0x100100 ee29\n")
            cfg = {"sources": ["src"], "skip": ["src/libgcc"],
                   "long_long_128": {"except_objects": "config/objects", "except_compilers": ["ee29"]}}
            self.assertEqual(hostgen.read_long_long_128(root, cfg), {"src/core/a.c": (), "src/game/b.c": ()})
            self.assertEqual(hostgen.read_long_long_128(root, {"sources": ["src"], "skip": []}), {})
            cfg["long_long_128"] = {"units": {"src/game/b.c": ["u64"]}}
            self.assertEqual(hostgen.read_long_long_128(root, cfg), {"src/game/b.c": ("u64",)})

    def test_a_typedef_of_long_long_is_a_quadword_in_the_units_that_say_so(self):
        # rac3's func_L39_00588CE0 copies the camera's three rows as common.h's u64: `lq` + `sq` on the disc.
        src = "extern u64 a[], b[];\nvoid f(void) { a[1] = b[-1]; /* u64 */ g(\"u64\"); u640 = 1; }\n"
        self.assertEqual(prep.widen_long_long(src, ("u64",)), src.replace("extern u64", "extern openrac_uti"))
        self.assertEqual(prep.widen_long_long(src), src)

    def test_file_scope_asm_is_blanked_keeping_lines(self):
        src = 'int a;\n__asm__(".section .text\n\tnop\n");\nint b;\nvoid f(void) { __asm__("sync"); }\n'
        out = prep.blank_file_scope_asm(src)
        self.assertEqual(out.count("\n"), src.count("\n"))
        self.assertNotIn("nop", out)
        self.assertIn('__asm__("sync")', out)

    def test_a_comment_in_file_scope_asm_has_no_literal(self):
        # rac3-decomp's src/mp_core/peer/receive.c: the statement ended at the next one, with the C between them.
        src = '__asm__(\n    "nop\\n" /* don\'t pad :) */\n    "jr $31\\n"\n);\nint a; /* it isn\'t */\n__asm__("nop");\nint b;\n'
        self.assertEqual([line.strip() for line in prep.blank_file_scope_asm(src).split("\n")],
                         ["", "", "", "", "int a; /* it isn't */", "", "int b;", ""])

    def test_values_the_decompilation_generates_from_the_disc_are_left_out(self):
        # A checkout has no data_inc/: Lombyte's memcard_restore_game.c includes a block's values
        # after its functions, and Clang refused the file with them.
        src = ('#include "types.h"\nint table[3] = {\n#include "data_inc/D_00100000.inc"\n};\n'
               'const struct { char m0[8]; int m8[2]; } rec = {\n  # include "data_inc/l00/D_L00_00200000.inc"\n};\n'
               'char *s = "#include \\"data_inc/x.inc\\"";\n'
               'static const int own = {\n#include "data_inc/D_00100010.inc"\n};\n')
        out = prep.prepare(src)
        self.assertEqual(out.count("\n"), src.count("\n"))
        self.assertIn("int table[3] = {\n0\n};", out)
        self.assertIn("rec = {\n0\n};", out)
        self.assertIn('#include "types.h"', out)
        self.assertIn('char *s = "#include \\"data_inc/x.inc\\"";', out)
        # hostgen reads a static constant's value from the C: no 0 in its place, Clang says so.
        self.assertIn('own = {\n#include "data_inc/D_00100010.inc"\n};', out)

    def test_vu0_register_operands_reach_clang_as_memory(self):
        # GCC's "j" (a VU0 register) is "m" for Clang, in statements with VU0 instructions only and
        # with every column kept; strings outside the operand lists stay as they are.
        src = ('void f(void) { __asm__("vadd.xyz %0, %1, %2" : "=j"(x) : "j"(x), "j"(y));\n'
               '__asm__ __volatile__("lqc2 %0, %1" : "=&j"(a) : "m"(b)); char *s = "=j";\n'
               '__asm__("abs.s %0, %1" : "=j"(r) : "j"(q)); }\n')
        out = prep.vu0_register_operands(src)
        self.assertEqual([len(line) for line in out.split("\n")], [len(line) for line in src.split("\n")])
        self.assertIn('"=m"(x) : "m"(x), "m"(y)', out)
        self.assertIn('"=m" (a) : "m"(b)); char *s = "=j"', out)
        self.assertIn('"abs.s %0, %1" : "=j"(r) : "j"(q)', out)

    def test_a_record_defined_in_a_cast_is_named_before_its_function(self):
        # Clang's JSON leaves such a record out; named and defined ahead of the function (the
        # statement may be a loop's whole body), hostgen can lay it out.
        src = ("int g;\n"
               "void f(int i)\n"
               "{\n"
               "    for (i = 0; i < 8; i++)\n"
               "        ((struct { char pad[8];\n"
               "                   int v[8]; } *)&g)->v[i] = -1;\n"
               "}\n"
               "#define PEEK(p) ((struct { int x; } *)(p))\n")
        out = prep.name_cast_records(src)
        lines = out.split("\n")
        self.assertEqual(len(lines), len(src.split("\n")))
        self.assertEqual(lines[1], "struct openrac_cast_5_0 { char pad[8]; int v[8]; }; void f(int i)")
        self.assertIn("((struct openrac_cast_5_0", lines[4])
        self.assertEqual(lines[5].strip(), "*)&g)->v[i] = -1;")
        self.assertEqual(lines[7], "#define PEEK(p) ((struct { int x; } *)(p))")  # no function: as it was
        self.assertEqual(prep.name_cast_records("int a;\n"), "int a;\n")

    def test_a_record_defined_in_a_cast_in_a_one_line_function_is_named_before_it(self):
        # Up Your Arsenal's Aquatos boss (L08_003A4E60.c, rec_of) and Kerwan's (L16_003C9768.c,
        # path_of, path2_of) read through helpers written on one line; left unnamed, Clang's JSON
        # has no layout for them and the helpers were stubs that returned 0.
        src = ("int g;\n"
               "static inline int *at(char *s) { return &((struct { char _p[4]; int v; } *)s)->v; }\n"
               "int f(void) { return *at((char *)&g); }\n")
        lines = prep.name_cast_records(src).split("\n")
        self.assertEqual(len(lines), len(src.split("\n")))
        self.assertEqual(lines[1], "struct openrac_cast_2_0 { char _p[4]; int v; }; "
                                   "static inline int *at(char *s) { return &((struct openrac_cast_2_0 *)s)->v; }")
        self.assertEqual(lines[2], "int f(void) { return *at((char *)&g); }")

    def test_nested_cast_macros_are_written_out(self):
        src = ("#define FLD(p, T, o) (((struct { char pad[o]; T v; } *)(p))->v)\n"
               "int f(char *g)\n"
               "{\n"
               "    return FLD(FLD(g, char *, 8), int, 4) + FLD(g, int, 2);\n"
               "}\n")
        line = prep.expand_cast_macros(src).split("\n")[3]
        self.assertNotIn("FLD", line)
        self.assertEqual(line.count("struct {"), 3)

    def test_candidate_keeps_its_records_to_itself(self):
        out = prep.own_records('typedef struct { float x; } V;\nV v; char *s = "V";\n', "_hc1")
        self.assertEqual(out, 'typedef struct { float x; } V_hc1;\nV_hc1 v; char *s = "V";\n')

    def test_lvalue_cast_stores_through_a_pointer(self):
        src = "    ((u8 *)((V *)(s))->p[9]) = NULL;\n    ((V *)x)->y = 1;\n"
        self.assertEqual(prep.name_lvalue_casts(src),
                         "    *(u8 * *)&(((V *)(s))->p[9]) = NULL;\n    ((V *)x)->y = 1;\n")

    def test_an_override_replaces_a_definition_with_cast_records_ahead(self):
        # name_cast_records puts the records ahead of the function's first line: the matched
        # definition is still found, blanked with them, and the override goes at the end.
        src = prep.name_cast_records("int g;\n"
                                     "void f(int i)\n"
                                     "{\n"
                                     "    ((struct { int v[8]; } *)&g)->v[i] = -1;\n"
                                     "}\n"
                                     "void h(void) {}\n")
        self.assertTrue(src.split("\n")[1].startswith("struct openrac_cast_4_0 "))
        used: set[str] = set()
        out = prep.use_overrides(src, {"f": "void f(int i) { g = i; }\n"}, used)
        self.assertEqual(used, {"f"})
        self.assertNotIn("v[i] = -1", out)
        self.assertNotIn("openrac_cast_4_0", out)
        self.assertIn("void h(void) {}", out)
        self.assertIn("g = i;", out)
        self.assertEqual(out.split("\n")[5], "void h(void) {}")  # no line of the file moved

    def test_an_overridden_definition_named_later_keeps_its_prototype(self):
        # A file that registers the function as a callback after its definition needs a declaration
        # there: the definition's first line stays as a prototype, on the line it started.
        src = ("int g;\n"
               "void f(char *self,\n"
               "       int n) {\n"
               "    g = n;\n"
               "}\n"
               "void h(void) { register_callback(f); }\n"
               "void k(int i)\n"
               "{\n"
               "}\n")
        used: set[str] = set()
        out = prep.use_overrides(src, {"f": "void f(char *self, int n) { g = n + 1; }\n",
                                       "k": "void k(int i) { g = i; }\n"}, used)
        lines = out.split("\n")
        self.assertEqual(lines[1], "void f(char *self, int n);")
        self.assertEqual(lines[2], "")
        self.assertEqual(lines[5], "void h(void) { register_callback(f); }")  # no line moved
        self.assertEqual(lines[6], "")       # k is not named later: blanked as before
        self.assertIn("g = n + 1;", out)
        self.assertIn("g = i;", out)

    def test_an_overridden_static_helper_keeps_its_place(self):
        # Going Commando's swap16, private to its file and called after it. At the end of the file,
        # with a prototype ahead, its call read as one of another file's function: a stub.
        src = ("static __inline__ void swap(void *x, void *y) {\n"
               '    __asm__ __volatile__("lq $2,0x0(%0)" : : "r"(x), "r"(y));\n'
               "}\n"
               "void f(char *a, char *b)\n"
               "{\n"
               "    swap(&a, &b);\n"
               "}\n")
        used: set[str] = set()
        out = prep.use_overrides(src, {"swap": "/* The two change places. */\n"
                                               "static __inline__ void swap(void *x, void *y)\n"
                                               "{\n"
                                               "    int first = *(int *)x; /* kept */\n"
                                               "\n"
                                               "    *(int *)x = *(int *)y;\n"
                                               "    *(int *)y = first;\n"
                                               "}\n"}, used)
        lines = out.split("\n")
        self.assertEqual(used, {"swap"})
        self.assertEqual(lines[0], "static __inline__ void swap(void *x, void *y) { int first = *(int *)x; "
                                   "*(int *)x = *(int *)y; *(int *)y = first; }")
        self.assertEqual(lines[1:3], ["", ""])
        self.assertEqual(lines[3], "void f(char *a, char *b)")  # no line moved
        self.assertEqual(out.count("void swap("), 1)

    def test_an_override_gets_the_files_cast_macros_written_out(self):
        # The file's cast macro is not in the override's own text: it is written out there too,
        # so its record gets a name (Going Commando v2.00's race selection menu, a play query).
        src = prep.prepare("#define S32_AT(p,o) (((struct { char pad[o]; int v; } *)(p))->v)\n"
                           "void f(char *m)\n"
                           "{\n"
                           "    S32_AT(m, 0x10) = 1;\n"
                           "}\n")
        used: set[str] = set()
        out = prep.use_overrides(src, {"f": "void f(char *m)\n{\n    S32_AT(m, 0x10) = 2;\n}\n"}, used)
        tail = out.split("(overrides) */\n", 1)[1]
        self.assertNotIn("S32_AT", tail)
        self.assertIn("struct openrac_cast_", tail)
        self.assertIn("char pad[0x10]", tail)

    def test_wide_cast_is_named(self):
        """A 128-bit integer as a type name becomes openrac_ti: Clang drops the attribute there."""
        src = ("*(int __attribute__((mode(TI))) *)a = *(unsigned int __attribute__((mode(TI))) *)(b + 0x10);\n"
               "typedef int Quad __attribute__((mode(TI)));\n"
               "int __attribute__((mode(TI))) whole;\n"
               "print __attribute__((mode(TI))) *p;\n")
        out = prep.name_wide_casts(src).split("\n")
        self.assertEqual(out[0], "*(openrac_ti *)a = *(openrac_uti *)(b + 0x10);")
        self.assertEqual(out[1], "typedef int Quad __attribute__((mode(TI)));")
        self.assertEqual(out[2], "int __attribute__((mode(TI))) whole;")
        self.assertEqual(out[3], "print __attribute__((mode(TI))) *p;")

    def test_a_mode_ti_cast_on_any_integer_type_is_128_bit(self):
        # The mode sets the width whatever integer type it is written on (rac1's Giant Clank update
        # once copied the hero's joint point through `*(unsigned long long __attribute__((mode(TI))) *)`).
        src = ("*(unsigned long long __attribute__((mode(TI))) *)a = *(long __attribute__((mode(TI))) *)b;\n"
               "x = (signed char __attribute__((mode(TI))))y + (unsigned short int __attribute__((mode(TI))))z;\n"
               "unsigned long long v __attribute__((mode(TI)));\n")
        out = prep.name_wide_casts(src).split("\n")
        self.assertEqual(out[0], "*(openrac_uti *)a = *(openrac_ti *)b;")
        self.assertEqual(out[1], "x = (openrac_ti)y + (openrac_uti)z;")
        self.assertEqual(out[2], "unsigned long long v __attribute__((mode(TI)));")

    def test_candidate_replaces_a_stub_whose_path_is_several_strings(self):
        # A long path written as adjacent strings over three lines: the stub is found, and the
        # lines it took stay, so nothing below it moves.
        src = ('INCLUDE_ASM("config/asm/a/"\n'
               '            "FUN_00100000.s",\n'
               '            FUN_00100000);\n'
               'int after;\n')
        used: set[str] = set()
        out = prep.use_candidates(src, {"FUN_00100000": "int FUN_00100000(void) { return 1; }\n"}, used)
        self.assertEqual(used, {"FUN_00100000"})
        self.assertEqual(out.split("\n")[3], "int after;")
        self.assertIn("int FUN_00100000(void) { return 1; }", out)

    def test_a_function_under_if_0_is_not_the_files_own_c(self):
        # rac3-decomp keeps the best C of a function it matches with an asm body under #if 0: the
        # candidate is still used, and keeps its own definition.
        text = ('#if 0\nint func_00100000(int a) {\n#ifdef X\n    a++;\n#endif\n    return a;\n}\n#endif\n'
                '__asm__(".globl func_00100000\\n" "jr $ra\\n");\n'
                '#if 0\n#else\nint func_00100100(void) { return 2; }\n#endif\n')
        used = set()
        out = prep.use_candidates(text, {"func_00100000": "int func_00100000(int a) { return a + 1; }\n"}, used)
        self.assertEqual(used, {"func_00100000"})
        self.assertIn("return a + 1;", out)
        self.assertNotIn("a++", prep.without_if0(text))
        self.assertIn("int func_00100100(void)", prep.without_if0(text))
        # As a unit is prepared: the asm statement is blanked first, its name read before that.
        used = set()
        out = prep.use_candidates(prep.prepare(text), {"func_00100000": "int func_00100000(int a) { return a + 1; }\n"},
                                  used, prep._ASM_BODY.findall(text))
        self.assertEqual(used, {"func_00100000"})

    def test_candidate_takes_the_place_of_a_whole_function_asm_body(self):
        # rac3-decomp's FAKEMATCH asm bodies: the function is a file-scope asm statement that
        # M2CTX hides, so it has no stub; its candidate is appended, and a function the file
        # defines in C keeps its own C.
        src = ('int func_00100008(void) { return 2; }\n'
               '#if !defined(M2CTX) && !defined(PERMUTER)\n'
               '__asm__(\n'
               '    ".globl func_00100000\\n"\n'
               '    ".globl func_00100008\\n"\n'
               ');\n'
               '#endif\n')
        used: set[str] = set()
        out = prep.use_candidates(src, {"func_00100000": "int func_00100000(void) { return 1; }\n",
                                        "func_00100008": "int func_00100008(void) { return 3; }\n"}, used)
        self.assertEqual(used, {"func_00100000"})
        self.assertIn("int func_00100000(void) { return 1; }", out)
        self.assertNotIn("return 3;", out)
        self.assertTrue(out.startswith(src))

    def test_draft_is_read_where_the_stub_stands(self):
        stub = ('#ifndef NON_MATCHING\n'
                'INCLUDE_ASM("a.s", FUN_00100000);\n'
                '#else\n'
                'int FUN_00100000(void) { return 1; }\n'
                '#endif\n')
        out = prep.use_draft(stub, "NON_MATCHING")
        self.assertTrue(out.startswith("#if 0"))
        self.assertEqual(out.count("\n"), stub.count("\n"))
        # A candidate took the stub's place: the draft is not read as well.
        taken = stub.replace('INCLUDE_ASM("a.s", FUN_00100000);', "")
        self.assertEqual(prep.use_draft(taken, "NON_MATCHING"), taken)
        # Another guard is left alone.
        self.assertEqual(prep.use_draft(stub, "OTHER"), stub)


ASM_CONFIG = {"asm": {"enabled": True, "dirs": ["asm"], "gp": "0x00180000"}}


@unittest.skipUnless(have_compiler(), "needs Clang on a POSIX host")
class FromAssembly(unittest.TestCase):
    """C from assembly (asmc.py): a function the test's decompilation has only as assembly (an
    INCLUDE_ASM stub, with an assembly file tests/assembler.py writes the way the setup writes one),
    translated, built with the C that calls it, run, and its output checked."""
    run_program = Translate.run_program

    def run_asm(self, c: str, functions: dict[str, tuple[int, str]], symbols=None, tables=None, config=None) -> list[str]:
        files = {f"game/asm/{name}.s": assembler.assemble(name, start, text, symbols, (tables or {}).get(name))
                 for name, (start, text) in functions.items()}
        return self.run_program({"a.c": c}, config=config or ASM_CONFIG, extra_files=files)

    def test_result_flow_a_scratch_v0_beside_f0_is_a_float_result(self):
        # asm.result_flow: a function declared nowhere that sets $f0 and uses $v0 only for a test
        # (slt, then a branch on it) returns a float, which its caller reads in $f0 (the text fit
        # routine of Up Your Arsenal's multiplayer menus, 0x005946B0). Without it, int.
        functions = {
            "func_00100100": (0x100100, """
                slt $2, $4, $5
                beq $2, $0, big
                mtc1 $4, $f0
                jr $31
                cvt.s.w $f0, $f0
            big:
                mtc1 $5, $f0
                jr $31
                cvt.s.w $f0, $f0
            """),
            "func_00100000": (0x100000, """
                addiu $29, $29, -16
                sd $31, 0($29)
                jal func_00100100
                nop
                cvt.w.s $f0, $f0
                mfc1 $2, $f0
                ld $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """),
        }
        c = """
            INCLUDE_ASM("asm", func_00100100);
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int a, int b);
            int test_main(void) { test_print(func_00100000(3, 9)); test_print(func_00100000(8, 2)); return 0; }
        """
        config = {"asm": {**ASM_CONFIG["asm"], "result_flow": True}}
        out = self.run_asm(c, functions, symbols={"func_00100100": 0x100100}, config=config)
        self.assertEqual(out, ["3", "2"])

    def test_a_root_that_only_another_programs_c_declares(self):
        # Size Matters' level C calls LookAt, whose only form is assembly in the executable, at a place that no
        # label of its own marks: "roots" names it, and the level's declaration must not make it a stub.
        functions = {"func_00100100": (0x100100, """
            addiu $4, $4, 100
            jr $31
            addiu $2, $4, 5
        """)}
        c = """
            extern int func_00100104(int x);
            int test_main(void) { test_print(func_00100104(4)); return 0; }
        """
        out = self.run_asm(c, functions, symbols={"func_00100104": 0x100104},
                           config={**ASM_CONFIG, "roots": ["func_00100104"]})
        self.assertEqual(out, ["9"])

    def test_relay_results_a_relay_of_a_float_returns_it(self):
        # asm.relay_results: a function declared nowhere that only calls another, writing neither
        # $v0 nor $f0, leaves its callee's float in $f0 for its caller (the multiplayer maps' copies
        # of Up Your Arsenal's func_L01_0047E548). A relay of that relay too, whichever of the two
        # prepare_all types first. Without it, int: the caller converted the $f0 it had, 0.
        relay = """
                addiu $29, $29, -16
                sd $31, 0($29)
                jal {}
                nop
                ld $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """
        functions = {
            "func_00100100": (0x100100, """
                mtc1 $4, $f0
                jr $31
                cvt.s.w $f0, $f0
            """),
            "func_00100200": (0x100200, relay.format("func_00100100")),
            "func_00100300": (0x100300, relay.format("func_00100200")),
            "func_00100000": (0x100000, """
                addiu $29, $29, -16
                sd $31, 0($29)
                jal func_00100300
                nop
                cvt.w.s $f0, $f0
                mfc1 $2, $f0
                ld $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """),
        }
        c = """
            INCLUDE_ASM("asm", func_00100100);
            INCLUDE_ASM("asm", func_00100200);
            INCLUDE_ASM("asm", func_00100300);
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int a);
            int test_main(void) { test_print(func_00100000(7)); return 0; }
        """
        symbols = {"func_00100100": 0x100100, "func_00100200": 0x100200, "func_00100300": 0x100300}
        config = {"asm": {**ASM_CONFIG["asm"], "relay_results": True}}
        self.assertEqual(self.run_asm(c, functions, symbols=symbols, config=config), ["7"])
        self.assertNotEqual(self.run_asm(c, functions, symbols=symbols), ["7"])

    def test_a_translated_caller_reads_a_result_a_c_wrapper_passes_on(self):
        # A wrapper matched `void` that ends in an assembly function: its caller, in assembly, reads
        # the result in $v0 (results_before_calls: Going Commando's func_L00_002B5590, func_002D5B38).
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int x);
            void func_00100200(int x) { func_00100000(x); }
            INCLUDE_ASM("asm", func_00100100);
            extern int func_00100100(int x);
            int test_main(void) {
                test_print(func_00100100(3));
                return 0;
            }
        """, {
            "func_00100000": (0x100000, """
                addiu $2, $4, 4
                jr $31
                nop
            """),
            "func_00100100": (0x100100, """
                addiu $29, $29, -16
                sq $31, 0($29)
                jal func_00100200
                nop
                addiu $2, $2, 1
                lq $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """),
        }, symbols={"func_00100200": 0x100200}, config=dict(ASM_CONFIG, asm=dict(ASM_CONFIG["asm"], results_before_calls=True)))
        self.assertEqual(out, ["8"])

    # asm.signature_check (asmc.Translator._check_result, _check_arguments): a float the callee hands
    # back in $f0 while its registers made it an int function (it uses $v0 as a temporary, as Up Your
    # Arsenal's vector library does), and a parameter its code reads only past an early return.
    FLOAT_CALLEE = {
        "func_00100000": (0x100000, """
            lui $2, 0x3F80
            mtc1 $2, $f1
            add.s $f0, $f12, $f1
            jr $31
            nop
        """),
        "func_00100100": (0x100100, """
            addiu $29, $29, -16
            sq $31, 0($29)
            lui $2, 0x4000
            mtc1 $2, $f12
            jal func_00100000
            nop
            cvt.w.s $f0, $f0
            mfc1 $2, $f0
            lq $31, 0($29)
            jr $31
            addiu $29, $29, 16
        """),
    }
    FLOAT_C = """
        INCLUDE_ASM("asm", func_00100000);
        INCLUDE_ASM("asm", func_00100100);
        extern int func_00100100(void);
        int test_main(void) {
            test_print(func_00100100());
            return 0;
        }
    """

    # Up Your Arsenal's random_vector: matched as (out), its call of rand_range passes nothing,
    # and the EE's $f12/$f13 hand rand_range its callers' range. The C function's own code is in
    # the assembly too, as the disc has every function's.
    HANDED_ON = {
        "func_00100000": (0x100000, """
            add.s $f0, $f12, $f13
            jr $31
            nop
        """),
        "func_00100100": (0x100100, """
            addiu $29, $29, -32
            sd $16, 0($29)
            sd $31, 8($29)
            jal func_00100000
            daddu $16, $4, $0
            swc1 $f0, 0($16)
            ld $31, 8($29)
            ld $16, 0($29)
            jr $31
            addiu $29, $29, 32
        """),
    }
    HANDED_ON_C = """
        INCLUDE_ASM("asm", func_00100000);
        extern float func_00100000(void);
        void func_00100100(float *out) { *out = func_00100000(); }
        int test_main(void) {
            float v = 0.0f;
            ((void (*)(float *, float, float))func_00100100)(&v, 2.0f, 3.0f);
            test_print((int)v);
            return 0;
        }
    """

    def test_signature_check_finds_a_c_definition_that_drops_what_it_hands_on(self):
        # asm.signature_check over the functions with C (c_argument_drops): func_00100100's code
        # reads $f12 and $f13 (its call hands them on) that its definition does not name.
        check = dict(ASM_CONFIG["asm"], signature_check=True)
        self.run_asm(self.HANDED_ON_C, self.HANDED_ON, symbols={"func_00100000": 0x100000},
                     config=dict(ASM_CONFIG, asm=check))
        drops = self.last_report["c_argument_drops"]
        self.assertEqual(drops["func_00100100"]["reads"], [1, 2])
        self.assertEqual(drops["func_00100100"]["takes"], [1, 0])
        self.assertEqual(self.last_report["params_from_code"], [])

    def test_params_from_code_names_what_a_c_definition_hands_on(self):
        # asm.params_from_code: the definition takes them, and its short call hands them on, as
        # the EE's registers did (the range reaches rand_range: 2 + 3).
        fixed = dict(ASM_CONFIG["asm"], signature_check=True, params_from_code=True)
        out = self.run_asm(self.HANDED_ON_C, self.HANDED_ON, symbols={"func_00100000": 0x100000},
                           config=dict(ASM_CONFIG, asm=fixed))
        self.assertEqual(out, ["5"])
        self.assertEqual(self.last_report["params_from_code"], ["func_00100100: 0 integer, 2 float"])
        self.assertEqual(self.last_report["c_argument_drops"], {})
        self.assertIn("void func_00100100(gaddr out, float pass_1, float pass_2)", self.last_generated)

    def test_stack_arguments_a_ninth_argument_read_from_the_callers_frame(self):
        # asm.stack_arguments: the levels' copy of frontbin's func_003910C0 (func_L01_00412C08)
        # reads a ninth argument from its caller's frame, above its own; declared with eight, its
        # translation took eight and C callers' ninth never reached it (#719).
        functions = {"func_00100000": (0x100000, """
            addiu $29, $29, -16
            ld $2, 16($29)
            jr $31
            addiu $29, $29, 16
        """)}
        c = """
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int, int, int, int, int, int, int, int);
            int test_main(void) {
                test_print(((int (*)(int, int, int, int, int, int, int, int, int))func_00100000)(1, 2, 3, 4, 5, 6, 7, 8, 42));
                return 0;
            }
        """
        config = {"asm": {**ASM_CONFIG["asm"], "live_arguments": True, "stack_arguments": True}}
        out = self.run_asm(c, functions, config=config)
        self.assertEqual(out, ["42"])
        self.assertIn("func_00100000(int a0, int a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8)",
                      self.last_generated)

    def test_signature_check_finds_a_float_result_an_int_signature_drops(self):
        allow = dict(ASM_CONFIG["asm"], signature_check=True,
                     signature_allow={"func_00100100": "the test: the finding itself"})
        self.run_asm(self.FLOAT_C, self.FLOAT_CALLEE, symbols={"func_00100000": 0x100000}, config=dict(ASM_CONFIG, asm=allow))
        drops = self.last_report["assembly_signature_drops"]
        self.assertEqual(list(drops), ["func_00100100"])
        self.assertIn("func_00100000: the code reads $f0 after the call", drops["func_00100100"][0])
        fixed = dict(ASM_CONFIG["asm"], signature_check=True, signatures={"func_00100000": "float (float)"})
        out = self.run_asm(self.FLOAT_C, self.FLOAT_CALLEE, symbols={"func_00100000": 0x100000}, config=dict(ASM_CONFIG, asm=fixed))
        self.assertEqual(out, ["3"])
        self.assertEqual(self.last_report["assembly_signature_drops"], {})

    ARGUMENT_CALLEE = {
        "func_00100200": (0x100200, """
            bne $4, $0, more
            nop
            jr $31
            daddu $2, $0, $0
        more:
            jr $31
            addu $2, $4, $5
        """),
        "func_00100300": (0x100300, """
            addiu $29, $29, -16
            sq $31, 0($29)
            addiu $4, $0, 1
            jal func_00100200
            addiu $5, $0, 5
            lq $31, 0($29)
            jr $31
            addiu $29, $29, 16
        """),
    }
    ARGUMENT_C = """
        INCLUDE_ASM("asm", func_00100200);
        extern int func_00100200(int a);
        INCLUDE_ASM("asm", func_00100300);
        extern int func_00100300(void);
        int test_main(void) {
            test_print(func_00100300());
            return 0;
        }
    """

    def test_signature_check_finds_a_parameter_read_past_an_early_return(self):
        allow = dict(ASM_CONFIG["asm"], signature_check=True,
                     signature_allow={"func_00100200": "the test: the finding itself"})
        self.run_asm(self.ARGUMENT_C, self.ARGUMENT_CALLEE, symbols={"func_00100200": 0x100200}, config=dict(ASM_CONFIG, asm=allow))
        drops = self.last_report["assembly_signature_drops"]
        self.assertEqual(drops, {"func_00100200": [
            "reads 2 integer and 0 float argument registers, its signature takes 1 and 0"]})
        fixed = dict(ASM_CONFIG["asm"], signature_check=True, signatures={"func_00100200": "int (int, int)"})
        out = self.run_asm(self.ARGUMENT_C, self.ARGUMENT_CALLEE, symbols={"func_00100200": 0x100200}, config=dict(ASM_CONFIG, asm=fixed))
        self.assertEqual(out, ["6"])
        self.assertEqual(self.last_report["assembly_signature_drops"], {})

    # A call through a pointer (Up Your Arsenal's frame widget draw, func_003EEBF8): the callee is not
    # known, but the call sets $a2, so it takes $a0 and $a1 as well, and the $a1 handed on from the
    # entry is an argument the signature must take. The call's own register ($a3 here) says nothing.
    POINTER_CALL = {
        "func_00100400": (0x100400, """
            addiu $29, $29, -16
            sq $31, 0($29)
            lw $7, 8($4)
            daddu $6, $29, $0
            jalr $31, $7
            nop
            lq $31, 0($29)
            jr $31
            addiu $29, $29, 16
        """),
        "func_00100500": (0x100500, """
            addiu $29, $29, -16
            sq $31, 0($29)
            lw $7, 8($4)
            jalr $31, $7
            nop
            lq $31, 0($29)
            jr $31
            addiu $29, $29, 16
        """),
    }
    POINTER_C = """
        INCLUDE_ASM("asm", func_00100400);
        extern int func_00100400(int w);
        INCLUDE_ASM("asm", func_00100500);
        extern int func_00100500(int w);
        int test_main(void) {
            test_print(1);
            return 0;
        }
    """

    def test_signature_check_finds_a_parameter_handed_on_to_a_pointer_call(self):
        allow = dict(ASM_CONFIG["asm"], signature_check=True,
                     signature_allow={"func_00100400": "the test: the finding itself"})
        self.run_asm(self.POINTER_C, self.POINTER_CALL, config=dict(ASM_CONFIG, asm=allow))
        self.assertEqual(self.last_report["assembly_signature_drops"], {"func_00100400": [
            "reads 2 integer and 0 float argument registers, its signature takes 1 and 0"]})
        fixed = dict(ASM_CONFIG["asm"], signature_check=True, signatures={"func_00100400": "int (int, int)"})
        self.run_asm(self.POINTER_C, self.POINTER_CALL, config=dict(ASM_CONFIG, asm=fixed))
        self.assertEqual(self.last_report["assembly_signature_drops"], {})

    def test_calls_among_the_arguments_keep_the_call_sites_order(self):
        # A caller declares the float where the console's code has it, the definition has it last:
        # the three draws of the random numbers must not swap places (func_L01_00304AA0).
        out = self.run_program({"a.c": """
            extern int D_00200000;
            int draw(void) { D_00200000 = D_00200000 * 10 + 1; return D_00200000; }
            float drawf(void) { D_00200000 = D_00200000 * 10 + 2; return (float)D_00200000; }
        """, "b.c": """
            void spark(int a, int b, int c, float f) {
                test_print(a); test_print(b); test_print(c); test_print((int)f);
            }
        """, "c.c": """
            extern int draw(void);
            extern float drawf(void);
            extern void spark(int, float, int, int);
            int test_main(void) { spark(draw(), drawf(), 5, draw()); return 0; }
        """})
        self.assertEqual(out, ["1", "5", "121", "12"])

    def test_float_parameters_on_calls_hand_on_an_untouched_float(self):
        # asm.float_parameters_on_calls: NTSC-U's func_L01_00432FE8 takes its help box's four
        # extents in $f12-$f15 and calls the frame drawer through a code address without touching
        # them; the call handed the drawer 0.0 for each, as no float register was written.
        functions = {"func_00100600": (0x100600, """
            addiu $29, $29, -16
            sq $31, 0($29)
            jalr $31, $4
            nop
            lq $31, 0($29)
            jr $31
            addiu $29, $29, 16
        """)}
        c = """
            INCLUDE_ASM("asm", func_00100600);
            extern int func_00100600(int (*f)(float, float), float x, float y);
            int func_00100700(float x, float y) { return (int)(x + y); }
            int test_main(void) { test_print(func_00100600(func_00100700, 2.5f, 4.5f)); return 0; }
        """
        config = {"asm": {**ASM_CONFIG["asm"], "signatures": {"func_00100600": "int (void *, float, float)"}}}
        symbols = {"func_00100700": 0x100700}
        self.run_asm(c, functions, symbols, config=config)
        self.assertIn("(const float[8]){0.0f, 0.0f,", self.last_generated)
        config["asm"]["float_parameters_on_calls"] = True
        self.assertEqual(self.run_asm(c, functions, symbols, config=config), ["7"])
        self.assertIn("(const float[8]){f12, f13,", self.last_generated)
        self.assertIn("f12 = a1;", self.last_generated)

    def test_a_pointer_calls_float_result_read_in_a_jumps_delay_slot(self):
        # The delay slot of the next jump runs before it: `jal` with `mov.s $f12, $f0` there hands the
        # callback's float on (Up Your Arsenal's func_L39_006E0DE8, the expected score of a match).
        functions = {"func_00100600": (0x100600, """
            addiu $29, $29, -16
            sq $31, 0($29)
            jalr $31, $4
            nop
            jal func_00100800
            mov.s $f12, $f0
            lq $31, 0($29)
            jr $31
            addiu $29, $29, 16
        """)}
        c = """
            INCLUDE_ASM("asm", func_00100600);
            extern int func_00100600(float (*f)(void));
            float func_00100700(void) { return 2.5f; }
            int func_00100800(float x) { return (int)(x * 4.0f); }
            int test_main(void) { test_print(func_00100600(func_00100700)); return 0; }
        """
        symbols = {"func_00100700": 0x100700, "func_00100800": 0x100800}
        self.assertEqual(self.run_asm(c, functions, symbols), ["10"])

    def test_live_arguments_take_a_parameter_handed_on_to_a_pointer_call(self):
        # asm.live_arguments: the $a1 that func_00100400 hands on to its pointer call (which
        # sets $a2) becomes its parameter, as func_00100400's signature above does by hand.
        fixed = dict(ASM_CONFIG["asm"], signature_check=True, live_arguments=True)
        self.run_asm(self.POINTER_C, self.POINTER_CALL, config=dict(ASM_CONFIG, asm=fixed))
        self.assertEqual(self.last_report["assembly_signature_drops"], {})

    # An argument saved to the frame and read through the slot's address (libgcc's dp-bit
    # routines hand their doubles to unpack_d so, func_00128F90): the saving is a use of it.
    FRAME_ADDRESS = {
        "func_00100600": (0x100600, """
            addiu $29, $29, -32
            sq $31, 16($29)
            sd $4, 0($29)
            sd $5, 8($29)
            jal func_00100700
            addiu $4, $29, 8
            lq $31, 16($29)
            jr $31
            addiu $29, $29, 32
        """),
        "func_00100700": (0x100700, """
            jr $31
            lw $2, 0($4)
        """),
    }
    FRAME_ADDRESS_C = """
        INCLUDE_ASM("asm", func_00100600);
        extern int func_00100600();
        INCLUDE_ASM("asm", func_00100700);
        extern int func_00100700(int p);
        int test_main(void) {
            test_print(1);
            return 0;
        }
    """

    def test_signature_check_counts_a_parameter_read_through_its_frame_slot(self):
        # Saved to the frame and its slot's address handed on: $a1 is an argument, so the inferred
        # signature takes it (and nothing is reported dropped); before, it took $a0 alone.
        check = dict(ASM_CONFIG["asm"], signature_check=True)
        self.run_asm(self.FRAME_ADDRESS_C, self.FRAME_ADDRESS, symbols={"func_00100700": 0x100700},
                     config=dict(ASM_CONFIG, asm=check))
        self.assertEqual(self.last_report["assembly_signature_drops"], {})
        self.assertRegex(self.last_generated, r"int func_00100600\(int a0, int a1\) \{")

    # The slot's address taken by a move from $sp: Up Your Arsenal's profile editor (level 39's
    # 0x006B7DB0) saves its event, $a1, at 0($sp) and hands $sp on as the event's address; the
    # hero's rotate (0x006331D0) keeps its angles, $f12 and up, so.
    FRAME_MOVE = {
        "func_00100600": (0x100600, """
            addiu $29, $29, -32
            sq $31, 16($29)
            sw $5, 0($29)
            jal func_00100700
            daddu $4, $29, $0
            lq $31, 16($29)
            jr $31
            addiu $29, $29, 32
        """),
        "func_00100700": FRAME_ADDRESS["func_00100700"],
    }
    FRAME_MOVE_FLOATS = {
        "func_00100600": (0x100600, """
            addiu $29, $29, -32
            sq $31, 16($29)
            swc1 $f12, 0($29)
            swc1 $f13, 4($29)
            jal func_00100700
            or $4, $29, $0
            lq $31, 16($29)
            jr $31
            addiu $29, $29, 32
        """),
        "func_00100700": FRAME_ADDRESS["func_00100700"],
    }

    def test_signature_check_counts_a_parameter_read_through_a_moved_stack_pointer(self):
        check = dict(ASM_CONFIG["asm"], signature_check=True)
        self.run_asm(self.FRAME_ADDRESS_C, self.FRAME_MOVE, symbols={"func_00100700": 0x100700},
                     config=dict(ASM_CONFIG, asm=check))
        self.assertEqual(self.last_report["assembly_signature_drops"], {})
        self.assertRegex(self.last_generated, r"int func_00100600\(int a0, int a1\) \{")

    def test_live_arguments_count_floats_read_through_a_moved_stack_pointer(self):
        live = dict(ASM_CONFIG["asm"], signature_check=True, live_arguments=True)
        self.run_asm(self.FRAME_ADDRESS_C, self.FRAME_MOVE_FLOATS, symbols={"func_00100700": 0x100700},
                     config=dict(ASM_CONFIG, asm=live))
        self.assertRegex(self.last_generated, r"int func_00100600\([^)]*float a\d, float a\d\) \{")

    def test_branches_and_delay_slots(self):
        # sum of n..1, the counter decremented in the delay slot after the test read it; a likely
        # branch whose delay slot runs only when it is taken.
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int n);
            INCLUDE_ASM("asm", func_00100100);
            extern int func_00100100(int x);
            int test_main(void) {
                test_print(func_00100000(4));
                test_print(func_00100000(0));
                test_print(func_00100100(3));
                test_print(func_00100100(0));
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                daddu $2, $0, $0
                beq $4, $0, done
                nop
            loop:
                addu $2, $2, $4
                bne $4, $0, loop      # $4 is tested, then decremented: one more turn with 0
                addiu $4, $4, -1
            done:
                jr $31
                nop
            """), "func_00100100": (0x00100100, """
                addiu $2, $0, 100
                bnel $4, $0, out
                addiu $2, $0, 7       # only when taken
                addiu $2, $2, 1
            out:
                jr $31
                nop
            """)})
        self.assertEqual(out, ["10", "0", "7", "101"])
        self.assertEqual(self.last_report["functions_from_assembly"], 2)

    def test_calls_pass_arguments_by_the_callees_prototype(self):
        # The assembly calls C: integers in $a0.., floats in $f12.., the result in $v0 / $f0;
        # its own frame on the game stack, a local's address passed to C.
        out = self.run_asm("""
            int func_00200000(int a, float b, int c) {
                test_print(a); test_print_float(b); test_print(c);
                return a + c;
            }
            float func_00200100(float x) { return x * 2.0f; }
            void func_00200200(int *p) { test_print(*p); *p = 77; }
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int a, int b, float f);
            int test_main(void) { test_print(func_00100000(5, 6, 1.5f)); return 0; }
        """, {"func_00100000": (0x00100000, """
                addiu $29, $29, -32
                sq $31, 16($29)
                sw $16, 0($29)
                daddu $16, $5, $0      # keep b
                sw $5, 4($29)
                daddu $6, $5, $0       # c = b
                jal func_00200000      # (a, f, b)
                mov.s $f12, $f12
                addu $16, $16, $2      # b + (a + b)
                jal func_00200100
                mov.s $f12, $f12
                mfc1 $3, $f0
                jal func_00200200      # the address of the local at 4($sp)
                addiu $4, $29, 4
                lw $2, 4($29)
                addu $2, $2, $16
                lq $31, 16($29)
                lw $16, 0($29)
                jr $31
                addiu $29, $29, 32
            """)}, symbols={"func_00200000": 0x00200000, "func_00200100": 0x00200100, "func_00200200": 0x00200200})
        self.assertEqual(out, ["5", "1.500", "6", "6", "94"])

    def test_floats(self):
        # (a * b + c) / d, a compare and its branch, a conversion to an integer.
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(float a, float b, float c, float d);
            INCLUDE_ASM("asm", func_00100100);
            extern float func_00100100(float a, float b);
            int test_main(void) {
                test_print(func_00100000(2.0f, 3.0f, 4.0f, 0.5f));
                test_print_float(func_00100100(1.0f, 2.0f));
                test_print_float(func_00100100(5.0f, 2.0f));
                test_print_float(func_00100100(-1.0f, 0.0f));
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                mul.s $f0, $f12, $f13
                add.s $f0, $f0, $f14
                div.s $f0, $f0, $f15
                cvt.w.s $f1, $f0
                jr $31
                mfc1 $2, $f1
            """), "func_00100100": (0x00100100, """
                c.lt.s $f12, $f13
                bc1t less
                sub.s $f0, $f12, $f13
                jr $31
                nop
            less:
                div.s $f0, $f12, $f13  # by zero: the EE's largest float, not infinity
                jr $31
                neg.s $f0, $f0
            """)})
        self.assertEqual(out[0], "20")
        self.assertEqual(out[1:3], ["-0.500", "3.000"])
        self.assertEqual(out[3], "340282346638528859811704183484516925440.000")

    def test_a_shadow_computes_as_the_ee_and_reaches_memory_through_the_port(self):
        # hostgen.json "asm" "shadows": the function translated once more, as
        # openrac_shadow_<alias>, its floats the EE's (1 + 1.5 * 2^-24 is 1: the adder drops the
        # bits), its memory reached through openrac_shadow_ptr (the port's checker), with a table
        # of the translations. The game's own call is the ordinary translation.
        config = {"asm": {**ASM_CONFIG["asm"], "shadows": {"sum": "func_00100000", "none": "func_00999999"}},
                  "host_functions": HOST_FUNCTIONS + ["shadow_test"]}
        files = {"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, """
                lwc1 $f0, 0($4)
                lwc1 $f1, 4($4)
                add.s $f0, $f0, $f1
                swc1 $f0, 8($4)
                jr $31
                lw $2, 8($4)
            """)}
        out = self.run_program({"a.c": """
            extern unsigned D_00200000[4];
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(unsigned *p);
            extern void shadow_test(void);
            int test_main(void) {
                D_00200000[0] = 0x3F800000u;
                D_00200000[1] = 0x33C00000u;
                test_print(func_00100000(D_00200000));
                shadow_test();
                return 0;
            }
        """}, config=config, extra_files=files, cxx=PS2FLOAT_CXX, host_c="""
            #include <stdio.h>
            extern void *const openrac_shadow_sum_fn;
            extern void *const openrac_shadow_none_fn;
            void *openrac_shadow_ptr(gaddr a) { printf("at %x\\n", a); return G(a); }
            void game_shadow_test(void) {
                printf("%d\\n", ((int (*)(unsigned))openrac_shadow_sum_fn)(0x200000u));
                printf("%d\\n", openrac_shadow_none_fn == 0);
            }
        """)
        self.assertEqual(out[0], str(0x3F800001))
        self.assertEqual(out[1:], ["at", "200000", "at", "200004", "at", "200008", "at", "200008",
                                   str(0x3F800000), "1"])
        self.assertEqual(self.last_report["shadows"], {"sum": "translated", "none": "no function func_00999999"})

    def test_ps2_float_names_translated_assembly_too(self):
        # hostgen.json "ps2_float" naming a function the decompilation keeps as assembly: its
        # translation's floats are the EE's (1 + 1.5 * 2^-24 is 1: the adder drops the bits),
        # where an unnamed one adds as the host does; neither is an index problem.
        asm_text = """
                lwc1 $f0, 0($4)
                lwc1 $f1, 4($4)
                add.s $f0, $f0, $f1
                swc1 $f0, 8($4)
                jr $31
                lw $2, 8($4)
            """
        files = {"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, asm_text),
                 "game/asm/func_00100100.s": assembler.assemble("func_00100100", 0x00100100, asm_text)}
        out = self.run_program({"a.c": """
            extern unsigned D_00200000[4];
            INCLUDE_ASM("asm", func_00100000);
            INCLUDE_ASM("asm", func_00100100);
            extern int func_00100000(unsigned *p);
            extern int func_00100100(unsigned *p);
            int test_main(void) {
                D_00200000[0] = 0x3F800000u;
                D_00200000[1] = 0x33C00000u;
                test_print(func_00100000(D_00200000));
                test_print(func_00100100(D_00200000));
                return 0;
            }
        """}, config={**ASM_CONFIG, "ps2_float": ["func_00100000"]}, extra_files=files, cxx=PS2FLOAT_CXX)
        self.assertEqual(out, [str(0x3F800000), str(0x3F800001)])
        self.assertFalse([p for p in self.last_report["index_problems"] if "ps2_float" in p])

    def test_ps2_float_reaches_variants_and_catalogue_names(self):
        from translator.mips import asmc
        from translator.catalogue.program import Program
        program = Program()
        program.ps2_float = {"func_00282CC0", "func_00283098"}
        self.assertTrue(asmc.ps2_float_named(program, "func_00282CC0"))
        # An address of decimal digits only is not a call-site suffix (R2-AD: the Feltzin fight).
        self.assertTrue(asmc.ps2_float_named(program, "F10bf3d29_FUN_00283098"))
        self.assertTrue(asmc.ps2_float_named(program, "F10bf3d29_FUN_00283098_2"))
        self.assertTrue(asmc.ps2_float_named(program, "func_00282CC0_3"))
        self.assertTrue(asmc.ps2_float_named(program, "F15a8b7f0_FUN_00282CC0"))
        self.assertFalse(asmc.ps2_float_named(program, "func_L00_00282CC0"))
        self.assertFalse(asmc.ps2_float_named(program, "F15a8b7f0_FUN_00282CF0"))

    def test_loads_and_stores(self):
        out = self.run_asm("""
            extern unsigned char D_00300000[32];
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(unsigned char *p);
            int test_main(void) {
                int i;
                for (i = 0; i < 32; i++) D_00300000[i] = (unsigned char)(i * 16 + 1);
                test_print(func_00100000(D_00300000));
                for (i = 16; i < 32; i++) test_print(D_00300000[i]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lb $2, 15($4)          # 0xF1: -15
                lbu $3, 15($4)         # 241
                addu $2, $2, $3        # 226
                lh $3, 2($4)           # 0x3121
                addu $2, $2, $3
                lq $8, 0($4)           # all 16 bytes
                sq $8, 16($4)          # copied
                lwl $9, 4($4)          # an unaligned word at 1: bytes 1..4
                lwr $9, 1($4)
                sw $9, 16($4)
                ld $10, 8($4)
                dsrl32 $10, $10, 0
                jr $31
                addu $2, $2, $10       # + the high word of the second doubleword (signed)
            """)}, symbols={"D_00300000": 0x00300000})
        # 226 + 0x3121 + (bytes 12..15 as a word: 0xF1E1D1C1 = -237907519)
        self.assertEqual(out[0], str(226 + 0x3121 + (0xF1E1D1C1 - (1 << 32))))
        self.assertEqual(out[1:5], ["17", "33", "49", "65"])          # bytes 1..4 stored at 16..19
        self.assertEqual(out[5:], [str((i * 16 + 1) & 0xFF) for i in range(4, 16)])

    def test_address_of_a_global_through_gp(self):
        # A small global's address formed from $gp goes through the same relocation as a load
        # through $gp: a level's copy of the global sits elsewhere.
        out = self.run_asm("""
            extern int D_0017FFF0;
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(void);
            int test_main(void) {
                D_0017FFF0 = 20;
                test_print(func_00100000());
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                addiu $3, $28, -0x10
                jr $31
                lw $2, 0($3)
        """)}, config={"asm": {"enabled": True, "dirs": ["asm"], "gp": "0x00180000", "gp_addresses": True}})
        self.assertEqual(out, ["20"])

    def test_jump_table_and_globals(self):
        # A switch through a table of code addresses in the game's data, the table's address
        # formed with %hi/%lo; a global through $gp.
        source = """
                sltiu $2, $4, 3
                beq $2, $0, other
                sll $4, $4, 2
                lui $2, %hi(jtbl_00300000)
                addiu $2, $2, %lo(jtbl_00300000)
                addu $4, $4, $2
                lw $4, 0($4)
                jr $4
                nop
            case0:
                jr $31
                addiu $2, $0, 10
            case1:
                jr $31
                lw $2, -0x10($28)      # D_0017FFF0, through $gp
            case2:
                lui $3, %hi(D_00300010)
                lw $2, %lo(D_00300010)($3)
                jr $31
                addiu $2, $2, 1
            other:
                jr $31
                addiu $2, $0, -1
        """
        labels = assembler.label_addresses(0x00100000, source)
        out = self.run_asm(f"""
            extern unsigned int D_00300000[8];
            extern int D_0017FFF0;
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            int test_main(void) {{
                D_00300000[0] = 0x{labels['case0']:08X}u;
                D_00300000[1] = 0x{labels['case1']:08X}u;
                D_00300000[2] = 0x{labels['case2']:08X}u;
                D_00300000[4] = 41;
                D_0017FFF0 = 20;
                test_print(func_00100000(0)); test_print(func_00100000(1));
                test_print(func_00100000(2)); test_print(func_00100000(9));
                return 0;
            }}
        """, {"func_00100000": (0x00100000, source)},
            symbols={"jtbl_00300000": 0x00300000, "D_00300010": 0x00300010},
            tables={"func_00100000": {"jtbl_00300000": ["case0", "case1", "case2"]}})
        self.assertEqual(out, ["10", "20", "42", "-1"])

    def test_mmi_and_vu0(self):
        out = self.run_asm("""
            extern float D_00300000[12];
            extern int D_00300100[8];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(float *v, int *w);
            int test_main(void) {
                int i;
                for (i = 0; i < 4; i++) { D_00300000[i] = (float)(i + 1); D_00300000[4 + i] = 10.0f * (i + 1); }
                for (i = 0; i < 4; i++) D_00300100[i] = i + 1;
                func_00100000(D_00300000, D_00300100);
                for (i = 8; i < 12; i++) test_print_float(D_00300000[i]);
                for (i = 4; i < 8; i++) test_print(D_00300100[i]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lqc2 $vf1, 0($4)            # (1, 2, 3, 4)
                lqc2 $vf2, 16($4)           # (10, 20, 30, 40)
                vmulbc.xyz $vf3, $vf1, $vf2y   # (20, 40, 60, w kept)
                vadd.w $vf3, $vf1, $vf2     # w = 44
                sqc2 $vf3, 32($4)
                lq $8, 0($5)                # (1, 2, 3, 4)
                pextlw $9, $8, $8           # (1, 1, 2, 2)
                pcpyld $10, $9, $8          # (1, 2, 1, 1)
                jr $31
                sq $10, 16($5)
            """)}, symbols={})
        self.assertEqual(out, ["20.000", "40.000", "60.000", "44.000", "1", "2", "1", "1"])

    def test_parallel_halfword_multiply(self):
        # Going Commando's sprite colour code: eight signed products, the even ones in rd, all
        # of them in LO and HI, read back saturated to halfwords.
        out = self.run_asm("""
            extern short D_00300200[32];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(short *v);
            int test_main(void) {
                static const short a[8] = {1, -2, 3, -4, 5, -6, 7, 300};
                int i;
                for (i = 0; i < 8; i++) { D_00300200[i] = a[i]; D_00300200[8 + i] = i == 7 ? 200 : 10; }
                func_00100000(D_00300200);
                for (i = 16; i < 24; i += 2) test_print((D_00300200[i] & 0xFFFF) | (D_00300200[i + 1] << 16));
                for (i = 24; i < 32; i++) test_print(D_00300200[i]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lq $8, 0($4)
                lq $9, 16($4)
                pmulth $10, $8, $9
                sq $10, 32($4)
                pmfhl.sh $11, $0, $0
                jr $31
                sq $11, 48($4)
            """)}, symbols={})
        self.assertEqual(out, ["10", "30", "50", "70", "10", "-20", "30", "-40", "50", "-60", "70", "32767"])

    def test_parallel_word_multiplies_shifts_and_divides(self):
        # The R5900's two-result word operations (HARDWARE_SEMANTICS.md, item 10): two 64-bit
        # products, not a sum; the variable shifts, sign-extended to doublewords; the divides.
        out = self.run_asm("""
            extern int D_00300000[56];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(int *v);
            int test_main(void) {
                static const int s[4] = {3, 100, -5, 200}, t[4] = {7, 0, 11, 0};
                int i;
                for (i = 0; i < 4; i++) { D_00300000[i] = s[i]; D_00300000[4 + i] = t[i]; }
                func_00100000(D_00300000);
                for (i = 8; i < 56; i++) test_print(D_00300000[i]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lq $8, 0($4)
                lq $9, 16($4)
                pmultw $10, $8, $9     # (3 * 7, -5 * 11) as doublewords
                sq $10, 32($4)
                pmaddw $11, $8, $9     # HI:LO plus the products again
                sq $11, 48($4)
                pmfhi $12
                sq $12, 64($4)
                pmflo $13
                sq $13, 80($4)
                psllvw $14, $9, $8     # rt << rs: (3 << 7, -5 << 11)
                sq $14, 96($4)
                psravw $15, $9, $8
                sq $15, 112($4)
                psrlvw $16, $9, $8
                sq $16, 128($4)
                pdivw $0, $8, $9       # quotients to LO, remainders to HI
                pmfhl.lw $17, $0, $0
                sq $17, 144($4)
                pmultuw $18, $8, $9    # 0xFFFFFFFB * 11, unsigned
                sq $18, 160($4)
                pmfhl.slw $19, $0, $0  # HI:LO saturated to 32 bits
                sq $19, 176($4)
                pdivbw $0, $8, $9      # each word over halfword 0 of rt (7)
                pmflo $20
                sq $20, 192($4)
                pmfhi $21
                jr $31
                sq $21, 208($4)
            """)}, symbols={})
        self.assertEqual([int(x) for x in out], [
            21, 0, -55, -1,  42, 0, -110, -1,  0, 0, -1, -1,  42, 0, -110, -1,
            384, 0, -10240, -1,  0, 0, -1, -1,  0, 0, 2097151, 0,  0, 3, 0, -5,
            21, 0, -55, 10,  21, 0, 2147483647, 0,  0, 14, 0, 28,  3, 2, -5, 4])

    def test_parallel_halfword_multiply_add(self):
        # The halfword family on LO and HI's eight words (item 10): phmadh's pair sums (and the
        # higher product in the odd words), pmaddh's accumulation, pmfhl.lh, pmthl, padsbh, phmsbh.
        out = self.run_asm("""
            extern short D_00300000[16];
            extern int D_00300100[28];
            extern short D_00300200[16];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(short *v, int *w, short *h);
            int test_main(void) {
                int i;
                for (i = 0; i < 8; i++) { D_00300000[i] = (short)(i + 1); D_00300000[8 + i] = (short)(10 * (i + 1)); }
                func_00100000(D_00300000, D_00300100, D_00300200);
                for (i = 0; i < 28; i++) test_print(D_00300100[i]);
                for (i = 0; i < 16; i++) test_print(D_00300200[i]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lq $8, 0($4)           # 1 .. 8
                lq $9, 16($4)          # 10 .. 80
                phmadh $10, $8, $9
                sq $10, 0($5)
                pmfhl.uw $11, $0, $0   # the odd words: the higher products
                sq $11, 16($5)
                pmaddh $12, $8, $9
                sq $12, 32($5)
                pmfhl.lh $13, $0, $0
                sq $13, 0($6)
                pmthl $0, $9, $0       # rt's words to LO 0, HI 0, LO 2, HI 2
                pmfhl.lw $14, $0, $0
                sq $14, 48($5)
                pmfhl.uw $15, $0, $0   # the odd words kept
                sq $15, 64($5)
                phmsbh $16, $8, $9
                sq $16, 80($5)
                pmfhl.uw $17, $0, $0
                sq $17, 96($5)
                padsbh $18, $9, $8     # rs - rt below, rs + rt above
                jr $31
                sq $18, 16($6)
            """)}, symbols={})
        self.assertEqual([int(x) for x in out], [
            50, 250, 610, 1130,  40, 160, 360, 640,  60, 340, 860, 1620,
            10 | 20 << 16, 30 | 40 << 16, 50 | 60 << 16, 70 | 80 << 16,  80, 320, 720, 1280,
            30, 70, 110, 150,  -41, -161, -361, -641,
            60, 80, 340, 320, 860, 720, 1620, 1280,  9, 18, 27, 36, 55, 66, 77, 88])

    def test_conditional_call_tests_all_64_bits(self):
        # bltzal on a register whose low word is positive and whose doubleword is negative
        # (item 3): the EE calls; $ra is set either way.
        out = self.run_asm("""
            int func_00100100(int x) { return x * 2; }
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int a);
            int test_main(void) { test_print(func_00100000(-1)); test_print(func_00100000(1)); return 0; }
        """, {"func_00100000": (0x00100000, """
                addiu $29, $29, -16
                sq $31, 0($29)
                addiu $2, $0, 0
                dsll32 $8, $4, 0
                ori $8, $8, 1          # (a << 32) | 1
                bltzal $8, func_00100100
                addiu $4, $0, 21       # its argument, in the delay slot
                lq $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """)}, symbols={"func_00100100": 0x00100100})
        self.assertEqual(out, ["42", "0"])

    def test_conversions_saturate_by_sign(self):
        # cvt.w.s and vftoi0 of floats with exponent 255 (a NaN to the host, a large number to
        # the EE) and of 3e9 (item 5): 0x7FFFFFFF or 0x80000000 by the sign, never x86's 0x80000000.
        out = self.run_asm("""
            extern unsigned int D_00300000[16];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(unsigned int *v);
            int test_main(void) {
                int i;
                D_00300000[0] = 0x7FFFEF02u; D_00300000[1] = 0xFFFFEF02u;
                D_00300000[2] = 0x4F32D05Eu; D_00300000[3] = 0xBFC00000u; /* 3e9, -1.5 */
                func_00100000(D_00300000);
                for (i = 4; i < 12; i++) test_print((int)D_00300000[i]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lwc1 $f0, 0($4)
                cvt.w.s $f1, $f0
                mfc1 $2, $f1
                sw $2, 16($4)
                lwc1 $f0, 4($4)
                cvt.w.s $f1, $f0
                mfc1 $2, $f1
                sw $2, 20($4)
                lqc2 $vf1, 0($4)
                vftoi0.xyzw $vf2, $vf1
                jr $31
                sqc2 $vf2, 32($4)
            """)}, symbols={})
        self.assertEqual([int(x) for x in out], [2147483647, -2147483648, 0, 0,
                                                 2147483647, -2147483648, 2147483647, -1])

    def test_vu0_macro_memory_and_vf0(self):
        # VSQI/VLQD/VILWR/VISWR reach VU0's data memory at (vi & 0xFF) * 16, not main RAM; the
        # increments and decrements are vi's (item 8); vf0 stays (0, 0, 0, 1) (item 4).
        out = self.run_asm("""
            extern float D_00300000[24];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(float *v);
            int test_main(void) {
                int i;
                for (i = 0; i < 4; i++) D_00300000[i] = (float)(i + 1);
                func_00100000(D_00300000);
                for (i = 4; i < 12; i++) test_print_float(D_00300000[i]);
                test_print(((int *)D_00300000)[12]);
                test_print(((int *)D_00300000)[13]);
                for (i = 16; i < 20; i++) test_print_float(D_00300000[i]);
                test_print_float(((float *)0x11004020)[0]);
                test_print(((int *)0x11004020)[2]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                addiu $8, $0, 0x102    # vi1 = 2 (only its low eight bits address a quadword)
                ctc2 $8, $vi1
                lqc2 $vf1, 0($4)
                vsqi.xyzw $vf1, $vi1   # to quadword 2; vi1 = 3
                vsqi.xyzw $vf0, $vi1   # (0, 0, 0, 1) to 3; vi1 = 4
                vlqd.xyzw $vf2, $vi1   # vi1 = 3: (0, 0, 0, 1)
                vlqd.xy $vf3, $vi1     # vi1 = 2: x and y of (1, 2, 3, 4)
                sqc2 $vf2, 16($4)
                sqc2 $vf3, 32($4)
                addiu $9, $0, 0x1234
                ctc2 $9, $vi2
                viswr.z $vi2, $vi1     # the word z of quadword 2
                vilwr.z $vi3, $vi1
                vlqi.xyzw $vf0, $vi1   # vf0 is not written; vi1 = 3
                cfc2 $2, $vi3
                sw $2, 48($4)
                cfc2 $3, $vi1
                sw $3, 52($4)
                qmtc2 $8, $vf0         # nor here
                jr $31
                sqc2 $vf0, 64($4)
            """)}, symbols={})
        self.assertEqual(out, ["0.000", "0.000", "0.000", "1.000", "1.000", "2.000", "0.000", "0.000",
                               "4660", "259", "0.000", "0.000", "0.000", "1.000", "1.000", "4660"])

    def test_zero_register_is_64_bits_wide(self):
        # $zero read by a 64-bit shift: qmtc2 $0 clears all four lanes (its y and w come from
        # `$zero >> 32`), and dsll32/dsrl32 of $zero give 0. A bare int 0 shifted by 32 is
        # undefined in C, and clang kept the lanes' old values.
        out = self.run_asm("""
            extern float D_00300000[4];
            extern int D_00300100[2];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(float *v, int *w);
            int test_main(void) {
                int i;
                for (i = 0; i < 4; i++) D_00300000[i] = (float)(i + 5);
                func_00100000(D_00300000, D_00300100);
                for (i = 0; i < 4; i++) test_print_float(D_00300000[i]);
                test_print(D_00300100[0]);
                test_print(D_00300100[1]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lqc2 $vf7, 0($4)       # (5, 6, 7, 8)
                qmtc2 $0, $vf7
                sqc2 $vf7, 0($4)
                addiu $2, $0, -1
                dsll32 $2, $0, 3
                sw $2, 0($5)
                addiu $3, $0, -1
                dsrl32 $3, $0, 0
                jr $31
                sw $3, 4($5)
            """)}, symbols={})
        self.assertEqual(out, ["0.000"] * 4 + ["0", "0"])

    def test_vu0_flags_and_clipping(self):
        # MAC and STATUS after a macro subtraction, read with CFC2 as the collision code does; the
        # clip flag of two VCLIPw; the invalid flag of 0 / 0 (item 9).
        out = self.run_asm("""
            extern float D_00300000[12];
            extern int D_00300100[4];
            INCLUDE_ASM("asm", func_00100000);
            extern void func_00100000(float *v, int *w);
            int test_main(void) {
                static const float v[12] = {1, -2, 0, 5,  1, 1, 0, 4,  10, -10, 3, 2};
                int i;
                for (i = 0; i < 12; i++) D_00300000[i] = v[i];
                func_00100000(D_00300000, D_00300100);
                for (i = 0; i < 4; i++) test_print(D_00300100[i]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                lqc2 $vf1, 0($4)
                lqc2 $vf2, 16($4)
                lqc2 $vf4, 32($4)
                vsub.xyz $vf3, $vf1, $vf2   # (0, -3, 0): x and z zero, y negative
                cfc2 $2, $vi17
                sw $2, 0($5)
                cfc2 $3, $vi16
                sw $3, 4($5)
                vclipw.xyz $vf4, $vf2       # (10, -10, 3) against 4: +x, -y
                vclipw.xyz $vf1, $vf2       # inside
                cfc2 $6, $vi18
                sw $6, 8($5)
                raw 0x4A0003BC              # vdiv Q, $vf0x, $vf0x: 0 / 0
                cfc2 $7, $vi16
                jr $31
                sw $7, 12($5)
            """)}, symbols={})
        self.assertEqual([int(x) for x in out], [0x4A, 0xC3, 9 << 6, 0xC3 | 0x10 | 0x400])

    def test_a_callback_named_only_in_a_host_comment_keeps_its_argument_in_the_disc_interface(self):
        # As for the Veldin HUD, the code address is called through a table.
        name = "func_00100000"
        code = assembler.assemble(name, 0x00100000, "jr $31\naddiu $2, $4, 1\n", None, None)
        with tempfile.TemporaryDirectory() as tmp:
            interface = Path(tmp) / "interface.json"
            result = self.run_program({"a.c": """
                INCLUDE_ASM("asm", func_00100000);
                int test_main(void) {
                    int (*f)(int) = (int (*)(int))0x00100000;
                    test_print(f(41));
                    return 0;
                }
            """}, config={"asm": {**ASM_CONFIG["asm"], "forward_unprototyped": True}},
                extra_files={"game/asm/func_00100000.s": code, "host/hud.c": "/* drawn by func_00100000 */\n"},
                hostgen_args=["--asm-interface-out", str(interface)])
            self.assertEqual(result, ["42"])
            sig = json.loads(interface.read_text())["functions"][name]["sig"]
            self.assertTrue(sig["pr"])
            self.assertEqual(len(sig["ps"]), 1)

    def test_the_interface_of_a_game_with_nothing_left_in_assembly(self):
        # Up Your Arsenal, NTSC-U: every function that runs has C, and the signatures the disc gave them stay.
        code = assembler.assemble("func_00100000", 0x00100000, "jr $31\naddiu $2, $4, 1\n", None, None)
        text = """
            int func_00100000(int a) { return a + 1; }
            int test_main(void) { test_print(func_00100000(41)); return 0; }
        """
        with tempfile.TemporaryDirectory() as tmp:
            interface = Path(tmp) / "interface.json"
            files = {"game/asm/func_00100000.s": code, "allow.tsv": ""}
            self.assertEqual(self.run_program({"a.c": text}, config={**ASM_CONFIG, "stub_allow": "allow.tsv"}, extra_files=files,
                                              hostgen_args=["--asm-interface-out", str(interface)]), ["42"])
            self.assertEqual(self.last_report["stub_unallowed"], [])    # the disc was read: its stubs are judged
            without = {"config": {"asm": {**ASM_CONFIG["asm"], "interface": "i.json"}, "stub_allow": "allow.tsv"},
                       "extra_files": {"i.json": interface.read_text(), "allow.tsv": ""}}
            self.assertEqual(self.run_program({"a.c": text}, **without), ["42"])
            self.assertNotIn("stub_unallowed", self.last_report)
            # Another program than the one it was made from.
            with contextlib.redirect_stderr(io.StringIO()) as said, self.assertRaises(AssertionError):
                self.run_program({"a.c": text.replace("(int a)", "(int a, int b)").replace("(41)", "(41, 0)")}, **without)
            self.assertIn("was made from another program", said.getvalue())

    def test_a_wrapped_translation_forwards_its_six_arguments_in_the_disc_interface(self):
        # RAC3 SendImage is declared without a prototype in the decompilation, and its wrapper calls
        # __game directly: the interface keeps a0..t1.
        from translator.mips import asmext
        name = "func_00100000"
        code = assembler.assemble(name, 0x00100000, "jr $31\naddu $2, $4, $9\n", None, None)
        wrapper = """
            int func_00100000__game(int, int, int, int, int, int);
            int func_00100000(int a, int b, int c, int d, int e, int f) {
                return func_00100000__game(a, b, c, d, e, f);
            }
        """
        with tempfile.TemporaryDirectory() as tmp:
            interface = Path(tmp) / "interface.json"
            result = self.run_program({"a.c": """
                INCLUDE_ASM("asm", func_00100000);
                extern int func_00100000();
                int test_main(void) {
                    test_print(func_00100000(23, 0, 0, 0, 0, 19));
                    return 0;
                }
            """}, config={"asm": {**ASM_CONFIG["asm"], "forward_unprototyped": True},
                          "libraries": "libraries.tsv"}, host_c=wrapper,
                extra_files={"game/asm/func_00100000.s": code, "host/image.c": wrapper,
                             "libraries.tsv": "func_00100000\tdraw\tSendImage\twrap\ttest\tint (int, int, int, int, int, int)\n"},
                hostgen_args=["--asm-interface-out", str(interface)])
            self.assertEqual(result, ["42"])
            sig = asmext.sig_of(asmext.read(interface)["functions"][name]["sig"])
            self.assertEqual(len(sig.params), 6)

    def test_declared_nowhere_gets_its_parameters_from_its_registers(self):
        # Called only through its code address; the C calls it as (int, int).
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            int test_main(void) {
                int (*f)(int, int) = (int (*)(int, int))0x00100000;
                test_print(f(30, 12));
                return 0;
            }
        """, {"func_00100000": (0x00100000, """
                jr $31
                addu $2, $4, $5
            """)})
        self.assertEqual(out, ["42"])

    def test_what_it_cannot_write_stays_a_stub_and_is_reported(self):
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(void);
            int test_main(void) { test_print(func_00100000()); return 0; }
        """, {"func_00100000": (0x00100000, """
                syscall
                jr $31
                nop
            """)})
        self.assertEqual(out, ["missing", "func_00100000", "0"])
        self.assertEqual(self.last_report["functions_from_assembly"], 0)
        self.assertIn("a system call", self.last_report["assembly_unsupported"]["func_00100000"])

    def test_an_input_no_caller_passes_stays_a_stub(self):
        # $3 read before it is written: a hand-written routine's own convention, or a fragment.
        self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            int test_main(void) { return func_00100000(1) * 0; }
        """, {"func_00100000": (0x00100000, """
                jr $31
                addu $2, $4, $3
            """)})
        self.assertIn("$3", self.last_report["assembly_unsupported"]["func_00100000"])

    def test_a_routine_taking_registers_runs_in_place(self):
        # The helper takes $3 (no prototype can say so): the call runs its code in place and comes
        # back through $ra; the function's own return is the saved $ra's.
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            int test_main(void) { test_print(func_00100000(4)); test_print(func_00100000(10)); return 0; }
        """, {"func_00100000": (0x00100000, """
                addiu $29, $29, -16
                sq $31, 0($29)
                jal func_00100100
                addiu $3, $4, 5
                jal func_00100100
                daddu $3, $2, $0
                lq $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """), "func_00100100": (0x00100100, """
                jr $31
                sll $2, $3, 1
            """)}, symbols={"func_00100100": 0x00100100})
        self.assertEqual(out, ["36", "60"])

    def test_a_computed_jump_stays_in_the_function(self):
        # The vertex count picks where a run of instructions is entered (func_00280B90), and the delay
        # slot's VU load must not take the target from the jump.
        source = """
                sll $4, $4, 2
                lui $8, %hi(run)
                addiu $8, $8, %lo(run)
                addu $9, $8, $4
                lui $10, 0x20
                addiu $2, $0, 0
                jr $9
                lqc2 $vf1, 0($10)
            run:
                addiu $2, $2, 1
                addiu $2, $2, 2
                addiu $2, $2, 4
                jr $31
                nop
        """
        symbols = {"run": assembler.label_addresses(0x00100000, source)["run"]}
        out = self.run_program({"a.c": """
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            int test_main(void) { test_print(func_00100000(0)); test_print(func_00100000(1));
                                  test_print(func_00100000(2)); return 0; }
        """}, config=dict(ASM_CONFIG, asm=dict(ASM_CONFIG["asm"], register_jumps=True)),
            extra_files={"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, source, symbols)})
        self.assertEqual(out, ["7", "6", "4"])

    def test_a_computed_jump_runs_past_its_compares(self):
        # A run of compares, each a branch forward over its own instructions, entered by a computed
        # offset (Up Your Arsenal's func_003D37D8 at 0x003D3A4C): every compare is an entry, the
        # branches' delay slots are not, and the run ends at the jump.
        source = """
                sll $4, $4, 4
                lui $8, %hi(run)
                addiu $8, $8, %lo(run)
                addu $9, $8, $4
                addiu $2, $0, 0
                jr $9
                nop
            run:
                bltz $5, one
                nop
                addiu $2, $2, 1
                nop
            one:
                bltz $5, two
                nop
                addiu $2, $2, 2
                nop
            two:
                addiu $2, $2, 4
                jr $31
                nop
        """
        symbols = {"run": assembler.label_addresses(0x00100000, source)["run"]}
        out = self.run_program({"a.c": """
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int, int);
            int test_main(void) { test_print(func_00100000(0, 0)); test_print(func_00100000(1, 0));
                                  test_print(func_00100000(2, 0)); test_print(func_00100000(0, -1));
                                  return 0; }
        """}, config=dict(ASM_CONFIG, asm=dict(ASM_CONFIG["asm"], register_jumps=True)),
            extra_files={"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, source, symbols)})
        self.assertEqual(out, ["7", "6", "4", "4"])

    def test_the_declaration_the_code_agrees_with(self):
        # One file declares a float where the register is an integer's and adds a parameter: its
        # length must not win over what the code reads ($4, $5 and $f12).
        out = self.run_program({"a.c": """
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int, int, float);
            int test_main(void) { test_print(func_00100000(1, 2, 4.0f)); return 0; }
        """, "b.c": """
            extern int func_00100000(int *, int *, int *, float);
            int other(void) { return func_00100000(0, 0, 0, 1.0f); }
        """}, config=dict(ASM_CONFIG, asm=dict(ASM_CONFIG["asm"], fit_declarations=True)),
            extra_files={"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, """
                mfc1 $8, $f12
                addu $2, $4, $5
                srl $8, $8, 23
                jr $31
                addu $2, $2, $8
            """)})
        self.assertEqual(out, ["132"])

    def test_an_argument_kept_in_the_frame_is_a_parameter(self):
        # Going Commando's level loader reads its second argument only from the slot it saved it
        # to; a variadic routine's saves, never loaded again, stay no use of the registers.
        out = self.run_program({"a.c": """
            INCLUDE_ASM("asm", func_00100000);
            INCLUDE_ASM("asm", func_00100100);
            extern int func_00100000();
            extern int func_00100100();
            int test_main(void) {
                test_print(func_00100000(1, 7));
                test_print(func_00100100(1, 7));
                return 0;
            }
        """}, config=ASM_CONFIG, extra_files={
            "game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, """
                addiu $29, $29, -16
                sw $5, 4($29)
                lw $2, 4($29)
                jr $31
                addiu $29, $29, 16
            """),
            "game/asm/func_00100100.s": assembler.assemble("func_00100100", 0x00100100, """
                addiu $29, $29, -16
                sw $5, 4($29)
                daddu $2, $4, $0
                jr $31
                addiu $29, $29, 16
            """)})
        self.assertEqual(out, ["7", "1"])
        self.assertRegex(self.last_generated, r"func_00100000\(int a0, int a1\)")
        self.assertRegex(self.last_generated, r"func_00100100\(int a0\)")

    def test_a_register_taken_from_itself_is_no_input(self):
        # $f0 - $f0 is zero whatever $f0 held; refused as an input, the routine had no translation.
        out = self.run_program({"a.c": """
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            int test_main(void) { test_print(func_00100000(5)); return 0; }
        """}, config=dict(ASM_CONFIG, asm=dict(ASM_CONFIG["asm"], input_idioms=True)),
            extra_files={"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, """
                sub.s $f0, $f0, $f0
                mfc1 $2, $f0
                jr $31
                addu $2, $2, $4
            """)})
        self.assertEqual(out, ["5"])

    def test_a_dma_wait_is_over(self):
        # bc0f back to itself: the wait for a scratchpad copy, which is over when it starts.
        source = """
            wait:
                nop
                bc0f wait
                nop
                jr $31
                addiu $2, $4, 1
        """
        out = self.run_program({"a.c": """
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            int test_main(void) { test_print(func_00100000(5)); return 0; }
        """}, config=dict(ASM_CONFIG, asm=dict(ASM_CONFIG["asm"], spr_copies=True)),
            extra_files={"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, source)})
        self.assertEqual(out, ["6"])

    def test_a_kernel_copies_to_the_scratchpad_where_it_starts_the_channel(self):
        # asm.spr_copies: toSPR's MADR, QWC and SADR are the function's locals, the CHCR store
        # with STR the copy (openrac_spr_copy), and the poll of STR reads it clear. The registers'
        # address is built once and kept across a call; SADR wraps round the scratchpad's 16 KB.
        source = """
                lui $8, 0x1000
                ori $8, $8, 0xD400
                sw $4, 0x10($8)
                ori $2, $0, 2
                sw $2, 0x20($8)
                lui $2, 0x7000
                ori $2, $2, 0x3FF0
                jal func_00100100
                sw $2, 0x80($8)
                ori $2, $0, 0x100
                sw $2, 0x0($8)
            poll:
                lw $2, 0x0($8)
                andi $2, $2, 0x100
                bne $2, $0, poll
                nop
                lui $3, 0x7000
                lw $2, 0x3FF4($3)
                lw $3, 0x0($3)
                lw $9, 0x20($8)
                addu $2, $2, $3
                jr $31
                addu $2, $2, $9
        """
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            void func_00100100(void) { }
            extern unsigned int D_00200000[8];
            int test_main(void) {
                D_00200000[1] = 30;
                D_00200000[4] = 12;
                test_print(func_00100000(0x00200000));
                return 0;
            }
        """, {"func_00100000": (0x00100000, source)}, symbols={"func_00100100": 0x00100100},
            config={"asm": {**ASM_CONFIG["asm"], "spr_copies": True}})
        self.assertEqual(out, ["42"])
        self.assertIn("openrac_spr_copy(1, &spr9_chcr", self.last_generated)
        self.assertNotIn("0x1000D400", self.last_generated)

    def test_a_kernel_reaches_the_scratchpad_registers_through_a_base_known_when_it_runs(self):
        # asm.spr_copies: a base that holds toSPR's registers on one path and other memory on the
        # other (Up Your Arsenal's coll_line keeps 0x1000D400 or a dummy in $t6): its word stores
        # are tested when they run, the registers' the locals and the copy, the others plain stores.
        source = """
                lui $9, 0x1000
                beq $5, $0, other
                ori $8, $9, 0xD400
                beq $0, $0, join
                nop
            other:
                lui $8, 0x0020
                ori $8, $8, 0x0100
            join:
                sw $4, 0x10($8)
                ori $2, $0, 1
                sw $2, 0x20($8)
                lui $2, 0x7000
                sw $2, 0x80($8)
                ori $2, $0, 0x100
                sw $2, 0x0($8)
            poll:
                lw $2, 0x0($8)
                beq $5, $0, done
                andi $2, $2, 0x100
                bne $2, $0, poll
                nop
                lui $3, 0x7000
                lw $2, 0x4($3)
            done:
                jr $31
                nop
        """
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int, int);
            extern unsigned int D_00200000[8];
            extern unsigned int D_00200100[40];
            int test_main(void) {
                D_00200000[1] = 30;
                test_print(func_00100000(0x00200000, 1));
                test_print(func_00100000(0x00200000, 0));
                test_print(D_00200100[4]);
                test_print(D_00200100[32]);
                return 0;
            }
        """, {"func_00100000": (0x00100000, source)}, config={"asm": {**ASM_CONFIG["asm"], "spr_copies": True}})
        self.assertEqual(out, ["30", "256", "2097152", "1879048192"])
        self.assertIn("openrac_spr_sw(", self.last_generated)

    def test_a_kernel_reaches_the_scratchpad_registers_after_its_own_subroutine(self):
        # asm.spr_copies: code after a jal to the function's own subroutine (coll_line's returns
        # from 0x003FA550) is code the registers' flow does not reach; its stores to them are
        # tested when they run, so the copy still happens.
        source = """
                or $25, $31, $0
                lui $8, 0x1000
                jal sub
                nop
                ori $8, $8, 0xD400
                sw $4, 0x10($8)
                ori $2, $0, 1
                sw $2, 0x20($8)
                lui $2, 0x7000
                sw $2, 0x80($8)
                ori $2, $0, 0x100
                sw $2, 0x0($8)
                lui $3, 0x7000
                lw $2, 0x8($3)
                jr $25
                nop
            sub:
                jr $31
                addu $9, $24, $0
        """
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            extern unsigned int D_00200000[8];
            int test_main(void) {
                D_00200000[2] = 77;
                test_print(func_00100000(0x00200000));
                return 0;
            }
        """, {"func_00100000": (0x00100000, source)}, config={"asm": {**ASM_CONFIG["asm"], "spr_copies": True}})
        self.assertEqual(out, ["77"])

    def test_a_scratchpad_channel_started_from_elsewhere_stops_the_game(self):
        # A CHCR start whose MADR, QWC or SADR this function did not store on the way: copied from
        # registers another function wrote, which the copies do not keep; it stops the game.
        source = """
                lui $8, 0x1000
                ori $8, $8, 0xD000
                ori $2, $0, 0x100
                sw $2, 0x0($8)
                jr $31
                addiu $2, $0, 5
        """
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(void);
            int test_main(void) { test_print(func_00100000()); return 0; }
        """, {"func_00100000": (0x00100000, source)}, config={"asm": {**ASM_CONFIG["asm"], "spr_copies": True}})
        self.assertEqual(out, ["dma", "register", "func_00100000", "0010000C", "1000D000", "5"])

    def test_a_trap_that_always_fires_ends_the_path(self):
        # asm.trap_ends: teq $0, $0 is code the routine cannot reach (Up Your Arsenal's moby grid,
        # func_003C7D10); what lies below it is another routine's, whose system call would have made
        # this one a stub.
        source = """
                beq $4, $0, trap
                nop
                jr $31
                addiu $2, $4, 1
            trap:
                teq $0, $0
                syscall
                jr $31
                nop
        """
        c = """
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int);
            int test_main(void) { test_print(func_00100000(5)); return 0; }
        """
        out = self.run_program({"a.c": c}, config=dict(ASM_CONFIG, asm=dict(ASM_CONFIG["asm"], trap_ends=True)),
                               extra_files={"game/asm/func_00100000.s": assembler.assemble(
                                   "func_00100000", 0x00100000, source)})
        self.assertEqual(out, ["6"])
        self.assertEqual(self.last_report["functions_from_assembly"], 1)
        self.assertNotIn("syscall", self.last_generated)
        self.run_program({"a.c": c}, extra_files={"game/asm/func_00100000.s": assembler.assemble(
            "func_00100000", 0x00100000, source)}, config=ASM_CONFIG)
        self.assertEqual(self.last_report["assembly_unsupported"], {"func_00100000": "a system call at 00100014"})

    def test_a_return_through_a_copy_of_ra(self):
        # A leaf that calls helpers keeps $ra in a temporary and ends with jr on it: a return, not a
        # call to that value (Going Commando's rotation builder, func_00283898).
        out = self.run_asm("""
            INCLUDE_ASM("asm", func_00100000);
            extern int func_00100000(int x);
            INCLUDE_ASM("asm", func_00100100);
            extern int func_00100100(int x);
            int test_main(void) { test_print(func_00100000(20)); return 0; }
        """, {"func_00100000": (0x00100000, """
                addi $11, $31, 0
                jal func_00100100
                nop
                jr $11
                addiu $2, $2, 1
            """), "func_00100100": (0x00100100, """
                jr $31
                sll $2, $4, 1
            """)}, symbols={"func_00100100": 0x00100100})
        self.assertEqual(out, ["41"])
        self.assertEqual(self.last_report["functions_from_assembly"], 2)

    def test_console_form(self):
        # The form for the console's compiler (rac1-decomp's tools/fcheck.py): the function under a
        # name of its own with the function's symbol, calls by retail address with every argument
        # register, memory at the console's addresses.
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "console"
            files = {"game/asm/func_00100000.s": assembler.assemble("func_00100000", 0x00100000, """
                addiu $29, $29, -16
                sq $31, 0($29)
                jal func_00200000
                lw $4, 0x10($4)
                lq $31, 0($29)
                jr $31
                addiu $29, $29, 16
            """, {"func_00200000": 0x00200000})}
            self.run_program({"a.c": """
                int func_00200000(int x) { return x; }
                INCLUDE_ASM("asm", func_00100000);
                extern int func_00100000(int *p);
                int test_main(void) { return 0; }
            """}, config={**ASM_CONFIG}, extra_files=files, hostgen_args=["--asm-console", str(out)])
            text = (out / "func_00100000.c").read_text()
        self.assertIn('int openrac_asmc_func_00100000(gaddr a0) __asm__("func_00100000");', text)
        self.assertIn("((int (*)(openrac_u64, openrac_u64, openrac_u64, openrac_u64, openrac_u64, openrac_u64, "
                      "openrac_u64, openrac_u64, float, float, float, float, float, float, float, float, openrac_u64, openrac_u64, openrac_u64, openrac_u64))0x00200000u)", text)
        self.assertIn("#define OPENRAC_EE_PTR(a) ((void *)(openrac_u32)(a))", text)
        self.assertNotIn("GFN(", text)


class Decoding(unittest.TestCase):
    def test_words(self):
        cases = {
            0x27BDFFE0: ("addiu", dict(rs=29, rt=29, imm=-32)),
            0x03E00008: ("jr", dict(rs=31)),
            0x0C080000: ("jal", dict(target=0x00200000)),
            0x7FB00010: ("sq", dict(rs=29, rt=16, imm=16)),
            0x46020000: ("add.s", dict(fs=0, ft=2, fd=0)),
            0x4A0208A8: ("vadd", dict(fs=1, ft=2, fd=2)),
            0x70A84389: ("pcpyld", dict(rs=5, rt=8, rd=8)),
        }
        for word, (op, fields) in cases.items():
            with self.subTest(hex(word)):
                i = asm.decode(word, 0x00100000)
                self.assertEqual(i.op, op)
                for k, v in fields.items():
                    self.assertEqual(getattr(i, k), v, k)

    def test_file_reading(self):
        text = assembler.assemble("func_00100000", 0x00100000, """
            beq $4, $0, end
            nop
        end:
            jr $31
            nop
        """)
        path = Path(self.id().replace(".", "_") + ".s")
        try:
            path.write_text(text)
            (block,) = asm.parse_file(path)
        finally:
            path.unlink()
        self.assertEqual(block.name, "func_00100000")
        self.assertEqual([l.addr for l in block.lines], [0x00100000, 0x00100004, 0x00100008, 0x0010000C])
        self.assertEqual(block.labels, {0x00100008: ".L00100008"})


class CandidateNames(unittest.TestCase):
    def test_tags_and_mode_typedefs_are_the_candidates_own(self):
        from translator.csource import prep
        text = prep.own_records("typedef int TI __attribute__((mode(TI)));\nstruct Slot { TI w; };\n", "_hc1")
        self.assertIn("typedef int TI_hc1 __attribute__((mode(TI)));", text)
        self.assertIn("struct Slot_hc1 { TI_hc1 w; };", text)

    def test_a_guarded_typedef_is_the_files(self):
        from translator.csource import prep
        text = "#ifndef G\n#define G\ntypedef int V __attribute__((mode(TI)));\n#endif\nV v;\n"
        self.assertEqual(prep.own_records(text, "_hc1"), text)

    def test_small_data_declarations_lose_their_label_but_not_the_macro(self):
        from translator.csource import prep
        text = prep.own_declarations("#define SDATA(s) __asm__(#s)\nextern float D_00123456 SDATA(D_00123456);\n", "_hc1")
        self.assertIn("#define SDATA(s) __asm__(#s)", text)
        self.assertIn('extern float D_00123456_hc1 __asm__("D_00123456");', text)

    def test_a_gp_view_with_its_own_name_keeps_the_global(self):
        text = prep.own_declarations("extern float view SDATA(D_00123456);\nextern int a[] SDATA(D_00123460);\n", "_hc1")
        self.assertIn('view __asm__("D_00123456")', text)
        self.assertIn('a[] __asm__("D_00123460")', text)
        self.assertNotIn("SDATA", text)

    def test_an_assembler_name_goes_before_attributes(self):
        from translator.csource import prep
        text = prep.own_declarations("extern int D_00123456;\nextern int D_00123456 __attribute__((sda));\n", "_hc1")
        self.assertIn('D_00123456_hc1 __asm__("D_00123456") __attribute__((sda));', text)


class LevelNames(unittest.TestCase):
    def test_the_named_levels_value_and_no_short_names(self):
        from translator.catalogue import derived
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for level, value in (("00_a", "0x00200000"), ("01_b", "0x00300000")):
                (root / "build" / level).mkdir(parents=True)
                (root / "build" / level / "placed.json").write_text(json.dumps({"values": {
                    "ref_L01_00400000_00": value, "r1_func_00123456": value, "func_2EDE88": value, "D_L00_00100000": value}}))
            self.assertEqual(derived.level_values(root, {}), {"r1_func_00123456": [0, "0x00200000"],
                                                              "ref_L01_00400000_00": [1, "0x00300000"]})



class CopyCalls(unittest.TestCase):
    def test_formed_by_lui_and_gp(self):
        from translator.links import copycalls
        code = (0x3C030022, 0x03E00008, 0x8C62144C, 0x8F82D4E8)  # lui v1; jr ra; lw v0,0x144C(v1); lw v0,-0x2B18(gp)
        self.assertEqual(copycalls.formed(code, 0x001AEFF0), {2: 0x0022144C, 3: 0x001AC4D8})

    def test_executable_copy_lines_up_with_the_level_copy(self):
        # func_002DC900's name is two words before the code its level 0 copy holds: its words are
        # read from there, so each jal is compared with the same call of the level's copy.
        from translator.links import copycalls
        jal = lambda target: 0x0C000000 | (target >> 2)  # noqa: E731
        level = (0x27BDFFE0, jal(0x2E6588), 0x00000000, 0x03E00008)
        exe_words = (0x00000000, 0x00000000, 0x27BDFFE0, jal(0x27C660), 0x00000000, 0x03E00008)
        exe = [(0x2DC900, struct.pack(f"<{len(exe_words)}I", *exe_words))]
        self.assertEqual(copycalls.exe_copy(exe, 0x2DC900, 16, level)[1], jal(0x27C660))
        # Code that matches nowhere (a false fold) gives the executable no targets at all.
        self.assertIsNone(copycalls.exe_copy(exe, 0x2DC900, 16, (0x24020001,) * 4))

    def test_a_hook_call_of_a_function_the_release_has_only_in_its_levels(self):
        # USA v2.00's func_L00_00361D08 is v1.01's func_002E6D88: where v1.01's executable copy calls
        # the hook 0x0026F748, the level copies call their own HeroSetState. The hook's name in the
        # release (func_0026F750) gets the copies' call at that place.
        from translator.links import copycalls
        from translator.catalogue import release
        jal = lambda target: 0x0C000000 | (target >> 2)  # noqa: E731
        exe_words = (0x27BDFFE0, jal(0x0026F748), 0x24040061, 0x03E00008)
        level = (0x27BDFFE0, jal(0x002C4560), 0x24040061, 0x03E00008)
        stub = (release.JR_RA, 0x0000102D)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "boot.tsv").write_text("func_0026F748\t0026F748\t8\nfunc_002E6D88\t002E6D88\t16\n")
            exe = [(0x0026F748, struct.pack("<2I", *stub)), (0x002E6D88, struct.pack("<4I", *exe_words))]

            class Layout:
                primary = {"func_L00_00361D08": "func_002E6D88"}
                primary_boot = root / "boot.tsv"
                primary_exe = root / "exe"

                @staticmethod
                def name(n):
                    return {"func_0026F748": "func_0026F750"}.get(n, n)
            Layout.primary_exe.write_bytes(b"")
            old = copycalls.elf_sections
            copycalls.elf_sections = lambda path: exe
            try:
                self.assertEqual(copycalls.primary_hooks(Layout, "func_L00_00361D08", 16, level),
                                 [("func_0026F750", 1)])
                self.assertEqual(copycalls.primary_hooks(Layout, "func_L00_00362138", 16, level), [])
            finally:
                copycalls.elf_sections = old

    def test_call_expression(self):
        from translator.catalogue.program import call_copy_expr
        self.assertEqual(call_copy_expr((0, 0x3E4948, 28, 0x3A6C30, 0)),
                         "openrac_call_in_copy(0, 0x003E4948u, 28u, openrac_self_, 0x003A6C30u)")
        self.assertIn("openrac_guest_overlay() == OPENRAC_OVERLAY_EXE ? (gaddr)0x00335000u",
                      call_copy_expr((0, 0x3E4948, 28, 0x3A6C30, 0x335000)))

class GlobalViewTest(unittest.TestCase):
    def test_a_word_after_the_number_names_the_same_datum(self):
        from translator.lower import lower
        self.assertEqual(lower.GLOBAL_VIEW.sub(r"\1", "D_L00_001B1B00_sda"), "D_L00_001B1B00")
        self.assertEqual(lower.GLOBAL_VIEW.sub(r"\1", "D_001A7390_base"), "D_001A7390")
        # A number after it is a datum of the build's own.
        self.assertEqual(lower.GLOBAL_VIEW.sub(r"\1", "D_L00_001B1B00_1"), "D_L00_001B1B00_1")


class DiscInterface(unittest.TestCase):
    """The signatures the disc's code gave a program, for a build without the disc (asmext.py)."""

    def test_only_c_references_pin_the_assembly_signature(self):
        from translator.mips import asmc
        # Veldin's HUD describes this callback in a comment. Its assembly
        # reads a0, so the installer must not pin it to an empty declaration.
        host = ('/* HUD\n * from func_L01_004CCE80 */\n'
                'log("a // string"); func_00100000(p); // func_00100010\n'
                'log("func_L01_004CCE80");\n')
        self.assertFalse(asmc.host_names(host, "func_L01_004CCE80"))
        self.assertFalse(asmc.host_names(host, "func_00100010"))
        self.assertTrue(asmc.host_names(host, "func_00100000"))
        self.assertTrue(asmc.host_names(host + "f = &func_L01_004CCE80;", "func_L01_004CCE80"))

    def test_the_wide_table_is_read_from_beside_the_configuration(self):
        from translator.mips import asmc
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "wide.json").write_text('{"tables": ["t"]}')
            a = {"wide": "wide.json"}
            asmc.load_wide(a, Path(tmp))
            self.assertEqual(a["wide"], {"tables": ["t"]})
            asmc.load_wide(a, Path(tmp))
            self.assertEqual(a["wide"], {"tables": ["t"]})

    def test_an_interface_is_written_one_function_a_line(self):
        from translator.mips import asmext
        data = {"format": asmext.FORMAT, "program": "ab", "statics": {},
                "functions": {"func_2": {"new": True, "sig": {"v": False}}, "func_1": {"new": False}}}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "asm_interface.json"
            asmext.write(path, data)
            self.assertEqual(asmext.read(path), data)
            lines = path.read_text(encoding="utf-8").splitlines()
            self.assertIn('  "func_1": {"new":false},', lines)
            self.assertIn('  "func_2": {"new":true,"sig":{"v":false}}', lines)

    def program(self, unit="src/a.c", text="int (int)"):
        from translator.csource import ctype
        from translator.catalogue.program import Function, Signature
        from types import SimpleNamespace
        sig = Signature.of(ctype.parse(text))
        return SimpleNamespace(functions={"func_00100000": Function("func_00100000", sig, unit)}, statics={},
                               index_places=lambda: None)

    def test_an_interface_knows_the_program_and_settings_it_was_made_from(self):
        from translator.mips import asmext
        asm = {"enabled": True, "interface": "asm_interface.json", "retail": {"image": "a.iso", "required": True}}
        program = self.program(None)
        before = asmext.snapshot(program, asm)
        program.functions["func_00100000"].unit = "<asm>"
        data = asmext.interface(program, before)
        self.assertFalse(asmext.stale(data, before))
        # Where the disc and the interface are is not the translation's (a build without the disc).
        elsewhere = {**asm, "interface_path": "/port/asm_interface.json", "retail": {"required": True}}
        self.assertFalse(asmext.stale(data, asmext.snapshot(self.program(None), elsewhere)))
        # Another program: the function has C now, or another signature.
        self.assertTrue(asmext.stale(data, asmext.snapshot(self.program("src/a.c"), asm)))
        self.assertTrue(asmext.stale(data, asmext.snapshot(self.program(None, "void (int)"), asm)))
        # A signature given in "asm" changes the translation as the decompilation's would.
        signed = {**asm, "signatures": {"func_00100000": "void (int)"}}
        self.assertTrue(asmext.stale(data, asmext.snapshot(self.program(None), signed)))

    def test_a_function_with_c_keeps_the_parameters_the_stage_gave_it(self):
        # Up Your Arsenal's func_00117098: its C names two, its code hands a third on to its callee.
        from translator.mips import asmext
        from translator.csource import ctype
        from translator.catalogue.program import Signature
        program = self.program()
        before = asmext.snapshot(program, {})
        f = program.functions["func_00100000"]
        f.extra = (ctype.Base("int"),)
        f.sig = Signature.of(ctype.parse("int (int, int)"))
        data = asmext.interface(program, before)
        self.assertEqual(data["functions"]["func_00100000"]["extra"], [{"b": "int", "q": []}])
        built = self.program()
        asmext.apply(built, data)
        self.assertEqual(built.functions["func_00100000"].extra, (ctype.Base("int"),))
        self.assertEqual(built.functions["func_00100000"].sig, f.sig)


class AssemblyGuard(unittest.TestCase):
    """hostgen.json "assembly_allow": a function left to its assembly that translated code reaches."""

    def summary(self):
        return {"without_c_places": {"func_A": {"kind": "asm"}, "func_B": {"kind": "asm"},
                                     "func_C": {"kind": "asm", "other_spelling": "func_C2"},
                                     "func_D": {"kind": "no-c"}},
                "from_assembly": {"func_E": "<disc>", "func_F": "<disc>"},
                "call_graph": {"func_X": ["func_A", "func_C", "func_D", "func_F"], "func_B": ["func_B"]}}

    def test_every_translation_is_listed_and_a_reached_one_fails(self):
        # func_E: translated from the disc, reached by nothing, as a build without it has it.
        got = hostgen.assembly_guard(self.summary(), {})
        self.assertEqual(got["assembly_reached"], {"func_A": ["func_X"], "func_E": [], "func_F": ["func_X"]})
        self.assertEqual(got["assembly_unallowed"], ["func_A", "func_F"])

    def test_an_allowed_row_stands_and_an_unused_one_is_said(self):
        got = hostgen.assembly_guard(self.summary(), {"func_A": "why", "func_Z": "why"})
        self.assertEqual(got["assembly_unallowed"], ["func_F"])
        self.assertEqual(got["assembly_allow_unused"], ["func_Z"])
        # func_D has no C yet but nothing reaches it here (a build without the disc): its row stands.
        got = hostgen.assembly_guard(self.summary(), {"func_A": "why", "func_D": "why"})
        self.assertEqual(got["assembly_allow_unused"], [])

    def test_a_row_stands_for_every_name_of_its_place(self):
        # ref_G and func_G are one place: a build whose calls reach either name uses the row.
        summary = self.summary()
        summary["without_c_places"].update({"func_G": {"kind": "asm", "places": [[-1, "00100000"]]},
                                            "ref_G": {"kind": "no-c", "places": [[-1, "00100000"]]}})
        summary["call_graph"]["func_X"].append("func_G")
        got = hostgen.assembly_guard(summary, {"func_A": "why", "func_F": "why", "ref_G": "why"})
        self.assertEqual(got["assembly_unallowed"], [])
        self.assertEqual(got["assembly_allow_unused"], [])

    def test_another_tables_function_and_code_that_never_runs_do_not_count(self):
        # func_A has its row in "stub_allow" or "never_run"; func_F only a left-out level's unit calls.
        summary = self.summary()
        summary["call_graph"] = {"func_X": ["func_A"], "func_Y": ["func_F"]}
        got = hostgen.assembly_guard(summary, {}, {"func_A"}, {"^src/map": "why"}, {"func_Y": "src/map/a.c"})
        self.assertEqual(got["assembly_unallowed"], [])
        got = hostgen.assembly_guard(summary, {}, {"func_A"}, {"^src/map": "why"}, {"func_Y": "src/a.c"})
        self.assertEqual(got["assembly_unallowed"], ["func_F"])


class StubGuard(unittest.TestCase):
    """hostgen.json "stub_allow": a stub left in a build that translated the disc, which code calls."""

    def summary(self):
        # func_A: a VU0 microprogram; func_L01_0032FE90: a name no code is at (a level calling
        # func_L01_003303B8 by the wrong address); func_T: translated from the disc, not a stub.
        return {"assembly_unsupported": {"func_A": "a VU0 microprogram (vcallms) at 00100008",
                                         "func_B": "a system call at 00100104"},
                "without_c_or_assembly": ["func_L01_0032FE90"],
                "call_graph": {"func_X": ["func_A", "func_T"], "func_L14_003547F8": ["func_L01_0032FE90"],
                               "func_B": ["func_B"]}}

    def test_a_called_stub_fails_and_an_uncalled_one_does_not(self):
        # func_B calls only itself: nothing else reaches it.
        got = hostgen.stub_guard(self.summary(), {})
        self.assertEqual(got["stub_reached"], {"func_A": ["func_X"], "func_L01_0032FE90": ["func_L14_003547F8"]})
        self.assertEqual(got["stub_unallowed"], ["func_A", "func_L01_0032FE90"])
        self.assertEqual(got["stub_allow_unused"], [])

    def test_an_allowed_row_stands_and_one_that_allows_nothing_is_said(self):
        got = hostgen.stub_guard(self.summary(), {"func_A": "why", "func_B": "why"})
        self.assertEqual(got["stub_unallowed"], ["func_L01_0032FE90"])
        # func_B is a stub nothing calls: its row allows nothing.
        self.assertEqual(got["stub_allow_unused"], ["func_B"])

    def test_a_stub_given_c_leaves_its_row_unused(self):
        summary = self.summary()
        del summary["assembly_unsupported"]["func_A"]
        got = hostgen.stub_guard(summary, {"func_A": "why"})
        self.assertEqual(got["stub_allow_unused"], ["func_A"])

    def test_c_that_could_not_be_translated_is_a_stub_too(self):
        summary = self.summary()
        summary["stubbed"] = {"func_S": "call to func_00000000_00100200, which the program does not know"}
        summary["call_graph"]["func_Y"] = ["func_S"]
        got = hostgen.stub_guard(summary, {"func_A": "why", "func_L01_0032FE90": "why"})
        self.assertEqual(got["stub_unallowed"], ["func_S"])

    def test_c_no_call_reaches_that_could_not_be_translated_fails_too(self):
        # An object's update, in a table by its address: func_L08_003A0288. Level 39's runs elsewhere.
        summary = {"stubbed": {"func_L08_003A0288": "why", "func_L39_004D59E8": "why"}, "call_graph": {}}
        got = hostgen.stub_guard(summary, {}, {"^func_L39_": "the multiplayer executable runs it"})
        self.assertEqual(got["stub_reached"], {"func_L08_003A0288": [hostgen.GAME_TABLE]})
        self.assertEqual(got["stub_unallowed"], ["func_L08_003A0288"])
        self.assertEqual(hostgen.stub_guard(summary, {}, {"func_L": "why"})["stub_unallowed"], [])

    def test_a_static_nothing_calls_is_not_its_namesake(self):
        # Two files have the static "scale", and only the one that is translated is called.
        def unit(name, *functions):
            return UnitReport(name, [FnReport(n, status, calls=set(calls)) for n, status, *calls in functions])

        ours = unit("us.c", ("scale", "translated"), ("func_X", "translated", "scale"))
        theirs = unit("pal.c", ("scale", "stub"))
        self.assertEqual(hostgen.uncalled_statics([ours, theirs]), {"scale"})
        summary = {"stubbed": {"scale": "no known address"}, "call_graph": {"func_X": ["scale"]}}
        self.assertEqual(hostgen.stub_guard(summary, {}, uncalled={"scale"})["stub_unallowed"], [])

        # Called in its own file, it is the stub; nor is one only another file's code names.
        calling = unit("b.c", ("scale", "stub"), ("func_Y", "translated", "scale"))
        self.assertEqual(hostgen.uncalled_statics([ours, theirs, calling]), set())
        self.assertEqual(hostgen.uncalled_statics([unit("a.c", ("func_S", "stub")),
                                                   unit("b.c", ("func_Y", "translated", "func_S"))]), set())

    def test_callers_left_out_by_their_file_or_their_name(self):
        # A multiplayer level's static (by its C file) and one of its functions translated from the
        # disc (by its name, no file): their calls do not count, and a row for what only they reach
        # allows nothing. A stub another caller reaches still fails.
        summary = self.summary()
        # The last is in a C file of NTSC-U's own the pattern's file part does not name: its name does.
        summary["call_graph"].update({"Send_0064EA40": ["func_C"], "func_L39_004B59D8": ["func_D"],
                                      "func_L39_00500990": ["func_A"]})
        summary["assembly_unsupported"].update({"func_C": "why", "func_D": "why"})
        left_out = {r"^src/levels/shared/L39_|^func_L39_": "the multiplayer executable runs them"}
        units = {"Send_0064EA40": "src/levels/shared/L39_0064EA40.c", "func_X": "src/boot_elf/x.c",
                 "func_L39_00500990": "src/us/levels/func_L39_00500990.c"}
        got = hostgen.stub_guard(summary, {"func_C": "why"}, left_out, units)
        self.assertEqual(got["stub_reached_left_out"], {"func_A": ["func_L39_00500990"],
                                                        "func_C": ["Send_0064EA40"], "func_D": ["func_L39_004B59D8"]})
        self.assertEqual(got["stub_reached"]["func_A"], ["func_X"])
        self.assertEqual(got["stub_unallowed"], ["func_A", "func_L01_0032FE90"])
        self.assertEqual(got["stub_allow_unused"], ["func_C"])


class NeverRun(unittest.TestCase):
    """hostgen.json "asm" "never_run" (never_run.py): the functions left as stubs because nothing runs them."""

    def test_a_call_from_c_that_may_run_is_said(self):
        table = {"func_A": {"why": "what calls it never runs", "callers": ["func_X"]}, "func_B": {"why": "why", "callers": []}}
        summary = {"call_graph": {"func_X": ["func_A"], "func_Y": ["func_A", "func_T"], "func_B": ["func_A"],
                                  "func_L39_00100000": ["func_B"], "Send": ["func_B"]}}
        got = hostgen.never_run_guard(summary, table, {r"^func_L39_|^src/levels/L39": "why"},
                                      {"Send": "src/levels/L39_1.c", "func_Y": "src/a.c"})
        self.assertEqual(got, ["func_Y calls func_A"])

    def test_the_table_is_read_beside_the_configuration(self):
        from translator.mips import asmc
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "t.tsv").write_text("# head\nfunc_A\twhy\tfunc_X,func_Y\nfunc_B\tother\n")
            a = {"never_run": "t.tsv"}
            asmc.load_wide(a, Path(tmp))
        self.assertEqual(a["never_run"], {"func_A": {"why": "why", "callers": ["func_X", "func_Y"]},
                                          "func_B": {"why": "other", "callers": []}})


class DataGuard(unittest.TestCase):
    """hostgen.json "data_allow": a function with no C that a global's initializer or a wrap row reaches."""

    def summary(self):
        return {"without_c_places": {"func_A": {"kind": "no-c"}, "func_B": {"kind": "asm"},
                                     "func_C": {"kind": "no-c", "other_spelling": "func_C2"},
                                     "func_D": {"kind": "no-c", "other_spelling": "func_A"},
                                     "func_W": {"kind": "no-c"}},
                "from_assembly": {"func_B": "<disc>"},
                "data_references": {"func_A": ["menu (a.c)"], "func_B": ["page (b.c)"],
                                    "func_C": ["list (c.c)"], "func_D": ["list (d.c)"], "func_E": ["x (e.c)"]}}

    def test_a_stub_in_data_or_behind_a_wrap_fails(self):
        # func_C's other spelling has C; func_E has C; func_D is another name of func_A.
        got = hostgen.data_guard(self.summary(), {}, ["func_W", "func_E"])
        self.assertEqual(got["data_reached"], {
            "func_A": ["data: list (d.c)", "data: menu (a.c)"], "func_B": ["data: page (b.c)"],
            "func_W": ["libraries.tsv wrap row (host C calls func_W__game)"]})
        self.assertEqual(got["data_unallowed"], ["func_A", "func_B", "func_W"])

    def test_an_allowed_row_stands_and_an_unused_one_is_said(self):
        got = hostgen.data_guard(self.summary(), {"func_A": "why", "func_Z": "why"}, [])
        self.assertEqual(got["data_unallowed"], ["func_B"])
        self.assertEqual(got["data_allow_unused"], ["func_Z"])

    def test_a_place_the_disc_data_holds_needs_a_function_with_c(self):
        # 01:00300000 has func_A (no C), boot:00100000 func_E (C), 02:00300010 nothing at all.
        places = {"01:00300000": "func_A", "boot:00100000": "func_E", "02:00300010": None}
        got = hostgen.data_guard(self.summary(), {"02:00300010": "a switch's case"}, [], places)
        self.assertEqual(got["data_reached"]["func_A"][-1], "the disc's data holds 01:00300000")
        self.assertEqual(got["data_unallowed"], ["func_A", "func_B"])
        self.assertEqual(got["data_allow_unused"], [])
        with tempfile.TemporaryDirectory() as tmp:
            table = Path(tmp) / "data_refs.tsv"
            table.write_text("# about\nplace\tname\nboot:00100000\tfunc_E\n01:00300000\tfunc_A\n")
            self.assertEqual(data_refs.read(table), [(-1, 0x00100000), (1, 0x00300000)])

    def test_a_global_initializer_names_its_functions(self):
        decl = {"kind": "VarDecl", "name": "menu", "init": "list", "inner": [{"kind": "InitListExpr", "inner": [
            {"kind": "ImplicitCastExpr", "inner": [{"kind": "DeclRefExpr", "referencedDecl": {
                "kind": "FunctionDecl", "name": "func_B"}}]},
            {"kind": "DeclRefExpr", "referencedDecl": {"kind": "FunctionDecl", "name": "func_A"}},
            {"kind": "DeclRefExpr", "referencedDecl": {"kind": "VarDecl", "name": "D_1"}}]}]}
        self.assertEqual(program_module.initializer_functions(decl), ["func_A", "func_B"])


class CandidateFolders(unittest.TestCase):
    """hostgen.json "candidate_folders_left_out": a program whose retail code the build reads (Up
    Your Arsenal's frontbin) is translated from it, not from another release's drafts."""

    def test_candidates_under_a_folder_are_left_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "nonmatching" / "frontbin").mkdir(parents=True)
            (root / "nonmatching" / "boot").mkdir(parents=True)
            (root / "nonmatching" / "frontbin" / "a.c").write_text("void func_A(void) {}\n")
            (root / "nonmatching" / "boot" / "b.c").write_text("void func_B(void) {}\n")
            (root / "functional.tsv").write_text("# name\tfile\nfunc_A\tnonmatching/frontbin/a.c\n"
                                                 "func_B\tnonmatching/boot/b.c\n")
            cfg = {"candidates": "functional.tsv"}
            self.assertEqual(sorted(hostgen.read_candidates(root, cfg)), ["func_A", "func_B"])
            cfg["candidate_folders_left_out"] = {"nonmatching/frontbin": "translated from the disc"}
            self.assertEqual(sorted(hostgen.read_candidates(root, cfg)), ["func_B"])

    def test_candidates_by_gate_verdict_are_left_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "f").mkdir()
            for name in "ABCD":
                (root / "f" / f"{name}.c").write_text(f"void func_{name}(void) {{}}\n")
            (root / "functional.tsv").write_text(
                "# name\tfile\tconfidence\tprogram\tdraft\tgate\n"
                "func_A\tf/A.c\thigh\tlevels\tfunctional\tsame-fuzz 5/5 blocks\n"
                "func_B\tf/B.c\thigh\tlevels\tfunctional\tdiffers-fuzz 3/9 blocks\n"
                "func_C\tf/C.c\tmedium\tfrontbin\tfunctional\tnot-checkable: no twin\n"
                "func_D\tf/D.c\thigh\tlevels\n")
            cfg = {"candidates": "functional.tsv"}
            self.assertEqual(sorted(hostgen.read_candidates(root, cfg)), ["func_A", "func_B", "func_C", "func_D"])
            cfg["candidate_gates_left_out"] = {"differs-fuzz": "behaves otherwise", "not-checkable": "unchecked"}
            self.assertEqual(sorted(hostgen.read_candidates(root, cfg)), ["func_A", "func_D"])

    def test_a_left_out_row_with_no_candidate_is_stale(self):
        # Up Your Arsenal's rows for drafts rac3-decomp has matched since: they leave nothing out.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "f").mkdir()
            (root / "f" / "A.c").write_text("void func_A(void) {}\n")
            (root / "functional.tsv").write_text("# name\tfile\nfunc_A\tf/A.c\nfunc_B\tf/B.c\n")
            cfg = {"candidates": "functional.tsv",
                   "candidates_left_out": {"func_A": "why", "func_B": "its file is gone", "func_C": "matched"}}
            self.assertEqual(hostgen.stale_candidates_left_out(root, cfg), ["func_B", "func_C"])
            self.assertEqual(sorted(hostgen.read_candidates(root, cfg)), [])
            # Without the table (no decompilation here) nothing can be judged.
            self.assertEqual(hostgen.stale_candidates_left_out(root, {**cfg, "candidates": "none.tsv"}), [])


class PortHeaders(unittest.TestCase):
    """hostgen.json "headers": the port's own copy of a decompilation header, found first (Up Your
    Arsenal's include/vu0.h, whose "=j" asm Clang refuses)."""

    def run_hostgen(self, headers: bool, folder: str = "include") -> tuple[int, str]:
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            src = tmp / "game"
            (src / "include").mkdir(parents=True)
            (src / "include" / "common.h").write_text(COMMON_H)
            (src / "src").mkdir()
            (src / folder / "vu0.h").write_text(
                'static __inline__ float fabs_asm(float x) { float r; __asm__("abs.s %0, %1" : "=j"(r) : "j"(x)); return r; }\n')
            (src / "src" / "a.c").write_text('#include "common.h"\n#include "vu0.h"\n'
                                              'float func_A(float x) { return fabs_asm(x); }\n')
            cfg = {"name": "test", "sources": ["src"], "includes": ["include", "src"],
                   "host_functions": HOST_FUNCTIONS}
            if headers:
                (tmp / "headers").mkdir()
                (tmp / "headers" / "vu0.h").write_text(
                    "static __inline__ float fabs_asm(float x) { return x < 0.0f ? -x : x; }\n")
                cfg["headers"] = "headers"
            (tmp / "hostgen.json").write_text(json.dumps(cfg))
            out = tmp / "gen"
            with contextlib.redirect_stderr(io.StringIO()):
                rc = hostgen.main(["--game", str(tmp / "hostgen.json"), "--source", str(src), "--out", str(out),
                                   "--jobs", "1", "--quiet"])
            text = "".join(f.read_text() for f in out.rglob("*.c") if "prep" not in f.parts) if rc == 0 else ""
            return rc, text

    def test_the_ports_header_is_read_in_place_of_the_decompilations(self):
        rc, text = self.run_hostgen(True)
        self.assertEqual(rc, 0)
        self.assertIn("func_A", text)
        self.assertNotIn("openrac_hostgen_asm", text)

    def test_a_header_beside_the_source_is_replaced_too(self):
        # A quoted #include looks there before any -I folder (Size Matters' ee_boot_helpers.h).
        rc, text = self.run_hostgen(True, "src")
        self.assertEqual(rc, 0)
        self.assertNotIn("openrac_hostgen_asm", text)

    def test_without_it_the_unit_cannot_be_read(self):
        self.assertNotEqual(self.run_hostgen(False)[0], 0)


class ResultGuard(unittest.TestCase):
    """hostgen.json "result_allow": a call reading a result its callee does not set, taken as 0."""

    def run_hostgen(self, allow: str | None) -> tuple[int, dict]:
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            src = tmp / "game"
            (src / "include").mkdir(parents=True)
            (src / "include" / "common.h").write_text(COMMON_H)
            (src / "src").mkdir()
            (src / "src" / "callee.c").write_text('#include "common.h"\nvoid func_B(int x) { (void)x; }\n'
                                                   'float func_C(void) { return 1.0f; }\n')
            (src / "src" / "caller.c").write_text(textwrap.dedent("""\
                #include "common.h"
                int func_B(int x);
                int func_C(void);
                int func_A(int x) { func_B(x); (void)func_C(); return func_B(x) + func_C(); }
                """))
            cfg = {"name": "test", "sources": ["src"], "includes": ["include", "src"],
                   "host_functions": HOST_FUNCTIONS}
            if allow is not None:
                (tmp / "result_allow.tsv").write_text(allow)
                cfg["result_allow"] = "result_allow.tsv"
            (tmp / "hostgen.json").write_text(json.dumps(cfg))
            out = tmp / "gen"
            with contextlib.redirect_stderr(io.StringIO()):
                rc = hostgen.main(["--game", str(tmp / "hostgen.json"), "--source", str(src), "--out", str(out),
                                   "--jobs", "1", "--quiet"])
            return rc, json.loads((out / "report.json").read_text())

    def test_a_read_result_is_listed_and_a_discarded_one_is_not(self):
        rc, report = self.run_hostgen(None)
        self.assertEqual(rc, 0)  # a game without the table is not checked
        self.assertEqual(report["results_zeroed"], {"func_A": ["func_B", "func_C"]})
        self.assertEqual(report["extern_result_mismatch"]["func_C"],
                         {"returns": "float", "read_as": {"int": ["func_A"]}, "used_by": ["func_A"]})

    def test_a_call_without_a_row_fails_the_run(self):
        rc, report = self.run_hostgen("func_A\tfunc_B\tits caller adds a value nobody reads\n")
        self.assertEqual(rc, 1)
        self.assertEqual(report["results_zeroed_unallowed"], ["func_A\tfunc_C"])

    def test_every_call_allowed_passes_and_a_stale_row_fails(self):
        rows = "func_A\tfunc_B\twhy\nfunc_A\tfunc_C\twhy\n"
        self.assertEqual(self.run_hostgen(rows)[0], 0)
        rc, report = self.run_hostgen(rows + "func_A\tfunc_Z\twhy\n")
        self.assertEqual(rc, 1)
        self.assertEqual(report["result_allow_unused"], ["func_A\tfunc_Z"])

    def test_a_row_needs_a_reason(self):
        with self.assertRaises(SystemExit):
            self.run_hostgen("func_A\tfunc_B\n")

    def test_a_callee_no_code_backs_is_neither_a_finding_nor_a_rows_use(self):
        # A build without the disc: func_C and func_Z are stubs, their results unknown.
        summary = {"results_zeroed": {"func_A": ["func_B", "func_C"]}}
        allow = {("func_A", "func_B"): "why", ("func_A", "func_Z"): "why"}
        self.assertEqual(hostgen.result_guard(summary, allow, {"func_C", "func_Z"}),
                         {"results_zeroed_unallowed": [], "result_allow_unused": []})
        self.assertEqual(hostgen.result_guard(summary, allow),
                         {"results_zeroed_unallowed": ["func_A\tfunc_C"], "result_allow_unused": ["func_A\tfunc_Z"]})

    def test_a_stub_left_to_its_assembly_stays_unjudged_with_its_signature(self):
        # NTSC-U's func_003EF368: an "asm" "signatures" entry, its C left to its assembly. With no
        # disc its stub is not the translation the disc's build judges.
        from translator.catalogue.program import Function, Program, unbacked_results
        program = Program()
        for name in ("func_B", "func_C", "func_D"):
            program.functions[name] = Function(name, None)
        program.from_assembly = {"func_C"}
        self.assertEqual(unbacked_results(program, {"func_B", "func_C"}), {"func_C", "func_D"})


class CandidateTableTest(unittest.TestCase):
    def test_columns_after_the_file_are_ignored(self):
        # rac3-decomp's table has more columns (program, the gate's verdict, ...) after name and file.
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp)
            (source / "f").mkdir()
            (source / "f/func_00100000.c").write_text("int func_00100000(void) { return 1; }\n")
            (source / "t.tsv").write_text(
                "# name\tfile\tprogram\tgate\n"
                "func_00100000\tf/func_00100000.c\tboot_elf\tsame 3/3 blocks, 2/2 states\n"
            )
            files: dict[str, str] = {}
            got = hostgen.read_candidates(source, {"candidates": "t.tsv"}, files)
            self.assertEqual(list(got), ["func_00100000"])
            self.assertEqual(files["func_00100000"], "f/func_00100000.c")


class LevelCopies(unittest.TestCase):
    """hostgen.json "level_copies": each catalogue row's place in the source level and in each level
    listed (the multiplayer maps' copies of level 39's functions, rac3-pal/mp)."""

    def test_rows_with_a_source_place_give_a_copy_per_listed_level(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "functions.tsv"
            path.write_text(
                "# name\tkind\tsize\tfingerprint\tremnant\tlevels\tplaces\n"
                "func_L39_005F4690\tshared\t208\tab\t0\t3\t39:005F4690,40:004C6DD8,41:004C8EF0\n"
                "func_L01_00400000\tshared\t64\tcd\t0\t2\t01:00400000,40:00450000\n"
                "func_003A8F90\tfrontbin\t188\tef\t0\t2\t39:005FCB98,40:004CF2E0\n")
            copies = hostgen.read_level_copies(path, 39, {40})
        self.assertEqual(copies, [(40, 0x004C6DD8, 39, 0x005F4690), (40, 0x004CF2E0, 39, 0x005FCB98)])

    def test_corrections_replace_the_catalogues_partners(self):
        """The widgets' identical setters: a map leaves out the first, so its partners slip by one."""
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            path, table = Path(d) / "functions.tsv", Path(d) / "copies.tsv"
            path.write_text(
                "func_L01_00516B90\tshared\t228\tab\t0\t2\t39:00611100,40:004E3780,41:004E5898\n"
                "func_L01_00516C78\tshared\t228\tab\t0\t2\t39:006111E8,40:004E3868,41:004E5980\n")
            table.write_text("# level\taddress\tours\tthe catalogue's\n"
                             "40\t-\t00611100\t004E3780\n40\t004E3780\t006111E8\t004E3868\n")
            copies = hostgen.read_level_copies(path, 39, {40, 41}, table)
        self.assertEqual(copies, [(41, 0x004E5898, 39, 0x00611100), (40, 0x004E3780, 39, 0x006111E8),
                                  (41, 0x004E5980, 39, 0x006111E8)])

    def test_a_place_the_table_gives_a_routine_the_catalogue_leaves_out_is_only_its(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            path, table = Path(d) / "functions.tsv", Path(d) / "copies.tsv"
            path.write_text("func_L01_00517448\tshared\t228\tab\t0\t2\t39:006112D0,40:004E3E38\n"
                            "func_L39_00611AC8\tlevel\t228\tab\t0\t1\t39:00611AC8\n")
            table.write_text("40\t004E3868\t006112D0\t004E3E38\n40\t004E3E38\t00611AC8\t-\n")
            copies = hostgen.read_level_copies(path, 39, {40}, table)
        self.assertEqual(copies, [(40, 0x004E3868, 39, 0x006112D0), (40, 0x004E3E38, 39, 0x00611AC8)])

    def test_each_place_runs_the_c_of_the_routine_it_is_a_copy_of(self):
        """The maps run level 39's C: a setter at its neighbour's place found the neighbour's handlers."""
        program = program_module.Program()
        program.places = {"func_L39_00611100": [(39, 0x00611100), (40, 0x004E3780)],
                          "func_L39_006111E8": [(39, 0x006111E8), (40, 0x004E3868)],
                          "func_L39_006112D0": [(39, 0x006112D0), (40, 0x004E3E38)],
                          "func_L39_00611AC8": [(39, 0x00611AC8)],
                          "func_L39_006626C8": [(39, 0x006626C8), (40, 0x004132A8)],
                          "func_L40_005347C8": [(40, 0x005347C8)]}
        moved = hostgen.correct_places(program, 39, {
            (40, 0x00611100): None, (40, 0x006111E8): 0x004E3780, (40, 0x006112D0): 0x004E3868,
            (40, 0x00611AC8): 0x004E3E38, (40, 0x006626C8): 0x005347C8})
        self.assertEqual(moved, 3)
        self.assertEqual(program.places, {
            "func_L39_00611100": [(39, 0x00611100)],
            "func_L39_006111E8": [(39, 0x006111E8), (40, 0x004E3780)],
            "func_L39_006112D0": [(39, 0x006112D0), (40, 0x004E3868)],
            "func_L39_00611AC8": [(39, 0x00611AC8), (40, 0x004E3E38)],
            # Level 39 has no copy of func_L40_005347C8, which has C of its own: both stay.
            "func_L39_006626C8": [(39, 0x006626C8), (40, 0x004132A8)],
            "func_L40_005347C8": [(40, 0x005347C8)]})


class PoolSizeTest(unittest.TestCase):
    def test_windows_takes_at_most_61_workers(self):
        self.assertEqual(hostgen.pool_size(128, windows=True), 61)
        self.assertEqual(hostgen.pool_size(16, windows=True), 16)
        self.assertEqual(hostgen.pool_size(128, windows=False), 128)
        self.assertEqual(hostgen.pool_size(0, windows=False), 1)
        args = hostgen.parse_arguments(["--game", "g.json", "--source", ".", "--out", "o", "--jobs", "200"])
        self.assertEqual(args.jobs, 61 if os.name == "nt" else 200)


class ListOutputTest(unittest.TestCase):
    def test_list_prints_only_files(self):
        # The build reads --list's stdout as hostgen's files. The worker count there was taken for
        # one, which never appeared, so every build ran each game's hostgen step again.
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.dict(os.environ, {"HOSTGEN_JOBS": ""}), contextlib.redirect_stdout(out), \
                contextlib.redirect_stderr(err):
            hostgen.parse_arguments(["--game", "g.json", "--source", ".", "--out", "o", "--list"])
        self.assertEqual(out.getvalue(), "")
        self.assertIn("workers", err.getvalue())


if __name__ == "__main__":
    unittest.main()

