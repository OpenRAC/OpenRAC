# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Tests for check_conventions.py: each rule on small made-up files, the scope, and a whole run
on a throwaway git repository.

  python3 -m unittest discover -s port/tools/conventions
"""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_conventions as cc  # noqa: E402

LICENCE = "// SPDX-License-Identifier: GPL-3.0-or-later\n// Copyright (c) 2026 the OpenRAC contributors\n"


def rules(findings):
    """The rule names of `findings`, in order."""
    return [finding.rule for finding in findings]


class ScopeTest(unittest.TestCase):
    def test_port_sources_are_in_scope(self):
        self.assertTrue(cc.in_scope("port/polaris/core/shader.cpp"))
        self.assertTrue(cc.in_scope("port/game/rac1/host/hand.c"))
        self.assertTrue(cc.in_scope("port/runtime/include/openrac/guest.h"))

    def test_hand_c_build_trees_and_other_files_are_not(self):
        self.assertFalse(cc.in_scope("port/game/rac1-pal/hand/functional/x.c"))
        self.assertFalse(cc.in_scope("port/build/release/gen/a.c"))
        self.assertFalse(cc.in_scope("port/README.md"))
        self.assertFalse(cc.in_scope("games/rac1/decomp/src/main.c"))

    def test_generated_files_say_so_in_their_first_lines(self):
        self.assertTrue(cc.is_generated("/* Generated from x by y. Do not edit. */\n"))
        self.assertFalse(cc.is_generated(LICENCE))

    def test_a_header_is_cpp_when_its_code_opens_a_namespace(self):
        self.assertTrue(cc.is_cpp("port/common/log.h", "namespace openrac::log {\n}\n"))
        self.assertTrue(
            cc.is_cpp("port/runtime/include/openrac/memory.h", "namespace openrac::runtime {\n}\n")
        )
        self.assertFalse(cc.is_cpp("port/common/x.h", "// namespace in a comment\nint f(void);\n"))
        self.assertTrue(cc.is_cpp("port/a.cpp", ""))
        self.assertFalse(cc.is_cpp("port/a.c", "namespace x {}\n"))


class StripTest(unittest.TestCase):
    def test_comments_and_literals_are_blanked_and_lines_kept(self):
        text = 'int a; // new thing\n/* free(\n */ f("delete x", \'n\');\n'
        stripped = cc.strip_comments_and_strings(text)
        self.assertEqual(stripped.count("\n"), text.count("\n"))
        self.assertNotIn("new", stripped)
        self.assertNotIn("free", stripped)
        self.assertNotIn("delete", stripped)
        self.assertIn('f("", \'\');', stripped)

    def test_keep_columns_keeps_every_offset(self):
        text = 'a = 1; // "x"\n/* two\n lines */ f("lit \\" eral", \'c\'); g("open\nh();\n'
        kept = cc.strip_comments_and_strings(text, keep_columns=True)
        self.assertEqual(len(kept), len(text))
        self.assertEqual(kept.count("\n"), text.count("\n"))
        self.assertEqual(kept.index("f("), text.index("f("))
        self.assertEqual(kept.index("h();"), text.index("h();"))
        self.assertNotIn("lit", kept)
        self.assertNotIn("two", kept)


class EveryFileTest(unittest.TestCase):
    def test_a_clean_file_has_no_findings(self):
        self.assertEqual(cc.check_every_file("port/a.cpp", LICENCE + "int a;\n"), [])

    def test_the_c_licence_form_counts(self):
        text = "/* SPDX-License-Identifier: GPL-3.0-or-later */\nint a;\n"
        self.assertEqual(cc.check_every_file("port/a.c", text), [])

    def test_licence_tab_and_dash_are_reported_with_their_lines(self):
        text = "int a;\n\tint b;\n// a \u2014 b\n"
        found = cc.check_every_file("port/a.cpp", text)
        self.assertEqual(rules(found), ["licence", "tab", "dash"])
        self.assertEqual([finding.line for finding in found], [1, 2, 3])

    def test_jthread_in_code_is_reported_but_not_in_a_comment(self):
        text = LICENCE + "// std::jthread\nstd::jthread t;\nvoid f(std::stop_token s);\n"
        found = cc.check_every_file("port/a.cpp", text)
        self.assertEqual(rules(found), ["jthread", "jthread"])
        self.assertEqual([finding.line for finding in found], [4, 5])

    def test_an_issue_or_pull_request_number_is_reported(self):
        text = LICENCE + (
            "// Fixed in issue #39.\n/* After the menu rework (#386). */\n"
            "// See PR #12 and upstream #148.\n// Slot #3 and 0x10 #define stay.\n"
        )
        found = cc.check_every_file("port/a.c", text)
        self.assertEqual(rules(found), ["history", "history", "history"])
        self.assertEqual([finding.line for finding in found], [3, 4, 5])


class NewCppTest(unittest.TestCase):
    def check(self, body, path="port/common/thing.cpp", stems=frozenset({"guest"})):
        return cc.check_new_cpp(path, LICENCE + body, stems)

    def test_a_clean_file_has_no_findings(self):
        body = (
            "namespace openrac {\nnamespace {\n\nconstexpr int kSize = 4;\n\n}  // namespace\n"
            "Thing::Thing() = default;\nThing& operator=(const Thing&) = delete;\n"
            "auto box = std::make_unique<Box>();\npool.free(slot);\n}  // namespace openrac\n"
        )
        self.assertEqual(self.check(body), [])

    def test_the_two_licence_lines_are_required(self):
        found = cc.check_new_cpp("port/a.cpp", "// SPDX-License-Identifier: MIT\nint a;\n", set())
        self.assertEqual(rules(found), ["licence"])

    def test_static_at_namespace_scope(self):
        self.assertEqual(rules(self.check("static int count;\n")), ["static"])
        self.assertEqual(self.check('static_assert(sizeof(int) == 4, "");\n'), [])
        self.assertEqual(self.check("void f() {\n    static int calls = 0;\n}\n"), [])

    def test_raw_new_and_delete(self):
        self.assertEqual(rules(self.check("Box* box = new Box;\n")), ["new-delete"])
        self.assertEqual(rules(self.check("delete box;\n")), ["new-delete"])
        self.assertEqual(rules(self.check("delete[] boxes;\n")), ["new-delete"])
        self.assertEqual(self.check("int new_size = 0;\n// a new box\n"), [])

    def test_a_listed_allocation_exception_may_replace_operator_new(self):
        body = "void* operator new(std::size_t size) {\n    return std::malloc(size);\n}\n"
        self.assertEqual(rules(self.check(body)), ["new-delete", "malloc-free"])
        found = cc.check_new_cpp("port/tests/render_bench.cpp", LICENCE + body, set())
        self.assertEqual(found, [])

    def test_every_listed_allocation_exception_names_a_port_file_and_a_reason(self):
        for path, reason in cc.ALLOCATION_EXCEPTIONS.items():
            self.assertTrue(cc.in_scope(path), path)
            self.assertTrue(reason, path)

    def test_a_name_that_starts_with_delete_is_not_a_delete(self):
        self.assertEqual(self.check("void delete_textures(int n, const unsigned* names);\n"), [])
        self.assertEqual(self.check("entries.push_back({glDelete, delete_buffers});\n"), [])

    def test_c_allocation(self):
        self.assertEqual(rules(self.check("void* p = malloc(4);\n")), ["malloc-free"])
        self.assertEqual(rules(self.check("std::free(p);\n")), ["malloc-free"])
        self.assertEqual(self.check("pool->free(p);\nallocator::free(p);\n"), [])

    def test_using_namespace_only_in_headers(self):
        self.assertEqual(self.check("using namespace openrac;\n"), [])
        found = self.check("using namespace std;\n", path="port/common/thing.h")
        self.assertEqual(rules(found), ["using-namespace"])

    def test_extern_c_only_where_a_contract_is_implemented(self):
        self.assertEqual(rules(self.check('extern "C" void f();\n')), ["extern-c"])
        self.assertEqual(self.check('extern "C" void f();\n', path="port/runtime/guest.cpp"), [])
        self.assertEqual(
            self.check('extern "C" void f();\n', path="port/game/common/lib/mc.cpp"), []
        )
        self.assertEqual(self.check('extern "C" void f();\n', path="port/tests/x_test.cpp"), [])

    def test_console_output_only_in_tests_and_main_files(self):
        self.assertEqual(rules(self.check('std::printf("x");\n')), ["logging"])
        self.assertEqual(rules(self.check("std::cerr << 1;\n")), ["logging"])
        self.assertEqual(self.check('std::printf("x");\n', path="port/extract/main.cpp"), [])
        self.assertEqual(self.check('std::printf("x");\n', path="port/tests/a_test.cpp"), [])
        self.assertEqual(self.check('log::info("printf(x)");\n'), [])


class LiteralAndLogTest(unittest.TestCase):
    def check(self, body):
        return rules(cc.check_new_cpp("port/common/thing.cpp", LICENCE + body, frozenset()))

    def test_a_get_prefix_is_reported_on_a_declaration_only(self):
        self.assertEqual(self.check("int get_width();\n"), ["get-prefix"])
        self.assertEqual(self.check("int Box::get_width() const {\n}\n"), ["get-prefix"])
        self.assertEqual(self.check("auto v = std::get_if<int>(&x);\nreturn get_width();\n"), [])

    def test_auto_never_holds_a_number(self):
        self.assertEqual(self.check("auto count = 3;\n"), ["auto-number"])
        self.assertEqual(self.check("auto scale{1.5f};\n"), ["auto-number"])
        self.assertEqual(self.check("auto box = std::make_unique<Box>();\n"), [])

    def test_hex_digits_upper_and_prefix_and_suffix_lower(self):
        self.assertEqual(self.check("constexpr u32 kMask = 0x7fffffffu;\n"), ["hex-case"])
        self.assertEqual(self.check("constexpr u32 kMask = 0X7FFFFFFFu;\n"), ["hex-case"])
        self.assertEqual(self.check("constexpr u32 kMask = 0x7FFFFFFFU;\n"), ["hex-case"])
        self.assertEqual(self.check("constexpr u32 kMask = 0x7FFF'FFFFu;\n"), [])

    def test_a_long_decimal_has_separators(self):
        self.assertEqual(self.check("constexpr int kRate = 44100;\n"), ["digit-separator"])
        self.assertEqual(self.check("constexpr int kRate = 44'100;\nconstexpr int kSmall = 4410;\n"), [])
        self.assertEqual(self.check('constexpr char kText[] = "44100";\n'), [])

    def test_a_log_message_starts_lower_case_with_no_full_stop(self):
        self.assertEqual(self.check('log::warn("Cannot read {}", path);\n'), ["log-message"])
        self.assertEqual(self.check('log::info("level loaded.");\n'), ["log-message"])
        self.assertEqual(self.check('log::info("GPU {} chosen", name);\nlog::info("{} loaded", n);\n'), [])
        self.assertEqual(self.check('log::info("cannot read {}...", path);\n'), [])


class AllocationExceptionsTest(unittest.TestCase):
    def test_an_entry_whose_file_allocates_nothing_or_is_gone_is_stale(self):
        texts = {"port/a.cpp": "void* operator new(std::size_t n);\n", "port/b.cpp": "int x;\n"}
        exceptions = {"port/a.cpp": "counts", "port/b.cpp": "old", "port/c.cpp": "gone"}
        found = cc.check_allocation_exceptions(texts, exceptions)
        self.assertEqual([(f.path, f.gating) for f in found], [("port/b.cpp", False), ("port/c.cpp", False)])


class GetenvTest(unittest.TestCase):
    """The rule of section 16: the port's variables are read through the table, never getenv."""

    def reads(self, body, path="port/common/thing.cpp"):
        return cc.getenv_reads(path, LICENCE + body)

    def lines(self, findings):
        return [finding.line for finding in findings]

    def test_every_spelling_of_the_call_reading_an_openrac_variable(self):
        body = (
            'auto a = std::getenv("OPENRAC_A");\n'
            'auto b = getenv("OPENRAC_B");\n'
            'auto c = SDL_getenv("OPENRAC_C");\n'
            'auto d = ::getenv ( "OPENRAC_D" );\n'
        )
        found = self.reads(body)
        self.assertEqual(rules(found), ["getenv"] * 4)
        self.assertEqual(self.lines(found), [3, 4, 5, 6])
        self.assertIn("OPENRAC_A", found[0].message)
        self.assertIn("common/env.h", found[0].message)

    def test_c_is_sent_to_its_contract(self):
        found = self.reads('if (getenv("OPENRAC_X") != NULL) {\n}\n', path="port/game/x/host/a.c")
        self.assertIn("openrac/host_env.h", found[0].message)

    def test_a_name_that_is_not_a_literal(self):
        found = self.reads("auto a = std::getenv(name.c_str());\nauto b = getenv(kName);\n")
        self.assertEqual(self.lines(found), [3, 4])
        self.assertIn("not a literal", found[0].message)

    def test_the_systems_variables_are_not_the_tables(self):
        body = 'auto home = std::getenv("HOME");\nauto driver = SDL_getenv("SDL_VIDEO_DRIVER");\n'
        self.assertEqual(self.reads(body), [])

    def test_comments_strings_members_and_fegetenv_are_not_calls(self):
        body = (
            '// getenv("OPENRAC_A") in prose\n'
            '/* std::getenv(name) */\n'
            'run("os.getenv(\\"OPENRAC_B\\")");\n'
            "std::fegetenv(&saved);\n"
            'shell.getenv("OPENRAC_C");\n'
            'shell->getenv("OPENRAC_D");\n'
        )
        self.assertEqual(self.reads(body), [])

    def test_the_line_and_name_after_a_comment_and_a_literal(self):
        body = 'f("x"); /* "y" */ auto a = getenv("OPENRAC_AFTER"); g(getenv("OPENRAC_TWO"));\n'
        found = self.reads(body)
        self.assertEqual(self.lines(found), [3, 3])
        self.assertIn("OPENRAC_AFTER", found[0].message)
        self.assertIn("OPENRAC_TWO", found[1].message)

    def test_the_table_its_c_entry_point_and_vendored_code_may_read(self):
        self.assertFalse(cc.getenv_rule_applies("port/common/env.cpp"))
        self.assertFalse(cc.getenv_rule_applies("port/runtime/host_env.cpp"))
        self.assertFalse(cc.getenv_rule_applies("port/viewer/third_party.c"))
        self.assertFalse(cc.getenv_rule_applies("port/x/third_party/lib.c"))
        self.assertTrue(cc.getenv_rule_applies("port/common/log.cpp"))

    def test_check_getenv_skips_readers_vendored_and_generated_files(self):
        read = LICENCE + 'auto a = std::getenv("OPENRAC_A");\n'
        texts = {
            "port/common/env.cpp": read,
            "port/runtime/host_env.cpp": read,
            "port/viewer/third_party.c": read,
            "port/game/x/gen.c": "/* Generated by y. Do not edit. */\n" + read,
        }
        self.assertEqual(cc.check_getenv(texts, {}), [])

    def test_an_exception_keeps_its_reads(self):
        texts = {"port/a.cpp": LICENCE + 'auto a = std::getenv("OPENRAC_A");\n'}
        self.assertEqual(cc.check_getenv(texts, {"port/a.cpp": "P9-99"}), [])
        found = cc.check_getenv(texts, {})
        self.assertEqual(
            [(f.path, f.rule, f.gating) for f in found], [("port/a.cpp", "getenv", True)]
        )

    def test_an_exception_that_reads_nothing_or_is_gone_is_stale_not_failing(self):
        texts = {"port/a.cpp": LICENCE + 'auto home = std::getenv("HOME");\n'}
        found = cc.check_getenv(texts, {"port/a.cpp": "P9-99", "port/gone.c": "P9-98"})
        self.assertEqual(
            [(f.path, f.gating) for f in found], [("port/a.cpp", False), ("port/gone.c", False)]
        )
        self.assertIn("stale", found[0].message)

    def test_every_listed_exception_names_a_port_file_and_a_reason(self):
        for path, reason in cc.GETENV_EXCEPTIONS.items():
            self.assertTrue(cc.in_scope(path) and cc.getenv_rule_applies(path), path)
            self.assertTrue(reason, path)


class NewCTest(unittest.TestCase):
    def test_a_missing_copyright_line_is_an_advisory(self):
        found = cc.check_new_c("port/a.c", "/* SPDX-License-Identifier: GPL-3.0-or-later */\n")
        self.assertEqual(rules(found), ["licence"])
        self.assertFalse(found[0].gating)

    def test_both_c_forms_count(self):
        block = "/* SPDX-License-Identifier: GPL-3.0-or-later\n * Copyright (c) 2026 the OpenRAC contributors\n"
        lines = "/* SPDX-License-Identifier: GPL-3.0-or-later */\n/* Copyright (c) 2026 the OpenRAC contributors */\n"
        self.assertEqual(cc.check_new_c("port/a.c", block), [])
        self.assertEqual(cc.check_new_c("port/a.c", lines), [])


class CommentedCodeTest(unittest.TestCase):
    def test_code_shapes_count_and_prose_does_not(self):
        for code in ["if (on) {", "}", "return it;", "case Id::Photo:", "f(a, b);", '{{"H"}, "Hide"},']:
            self.assertTrue(cc.looks_like_code(code), code)
        for prose in ["Sets the volume.", "the vertices that copy a cached one (2.8);", "A note: see f()."]:
            self.assertFalse(cc.looks_like_code(prose), prose)

    def test_commented_code_is_reported_outside_a_hidden_block(self):
        text = "int a;\n// if (a) {\n//     f();\n// }\n"
        found = cc.commented_code("port/a.cpp", text)
        self.assertEqual([(f.line, f.rule) for f in found], [(2, "commented-code"), (3, "commented-code"), (4, "commented-code")])

    def test_a_hidden_block_is_not_reported(self):
        text = "// hidden: the stable patch ships without it; back on develop.\n// if (a) {\n//     f();\n// }\n// hidden end\n"
        self.assertEqual(cc.commented_code("port/a.cpp", text), [])

    def test_a_hidden_block_says_why_holds_comments_and_is_closed(self):
        text = "// hidden:\n// f();\nint a;\n"
        found = cc.commented_code("port/a.cpp", text)
        self.assertEqual([(f.line, f.rule) for f in found], [(1, "hidden"), (3, "hidden"), (1, "hidden")])

    def test_only_the_lines_asked_for_are_reported(self):
        text = "// f();\n// g();\n"
        found = cc.commented_code("port/a.cpp", text, lines={2}, gating=False)
        self.assertEqual([(f.line, f.gating) for f in found], [(2, False)])


@unittest.skipUnless(shutil.which("git"), "needs git")
class RunTest(unittest.TestCase):
    """A whole run on a throwaway repository: old files keep their faults, new ones may not."""

    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.root = Path(self.folder.name)
        self.git("init", "-q")
        self.git("config", "user.email", "test@example.invalid")
        self.git("config", "user.name", "test")
        self.write("port/old.cpp", LICENCE + "static int old_count;\n")
        self.write("port/runtime/include/openrac/guest.h", "/* SPDX-License-Identifier: MIT */\n")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "base")

    def tearDown(self):
        self.folder.cleanup()

    def git(self, *args):
        subprocess.run(["git", *args], cwd=self.root, check=True, capture_output=True)

    def write(self, path, text):
        full = self.root / path
        full.parent.mkdir(parents=True, exist_ok=True)
        full.write_text(text, encoding="utf-8")

    def test_without_since_only_the_every_file_rules_run(self):
        self.write("port/new.cpp", LICENCE + "static int count;\n")
        self.assertEqual(cc.run(self.root, getenv_exceptions={}, allocation_exceptions={}), [])

    def test_the_getenv_rule_holds_on_every_file_with_its_exceptions(self):
        self.write("port/old.cpp", LICENCE + 'auto a = std::getenv("OPENRAC_A");\n')
        c_licence = "/* SPDX-License-Identifier: MIT */\n"
        self.write("port/listed.c", c_licence + 'char* b = getenv("OPENRAC_B");\n')
        exceptions = {"port/listed.c": "P9-99", "port/gone.c": "P9-98"}
        found = cc.run(self.root, getenv_exceptions=exceptions, allocation_exceptions={})
        self.assertEqual(
            [(f.path, f.line, f.rule, f.gating) for f in found],
            [("port/old.cpp", 3, "getenv", True), ("port/gone.c", 1, "getenv", False)],
        )

    def test_only_c_headers_of_the_contract_directories_are_contracts(self):
        self.write("port/runtime/include/openrac/memory.h", "namespace openrac::runtime {\n}\n")
        self.assertEqual(cc.contract_stems(self.root), {"guest"})

    def test_with_since_new_cpp_files_are_held_to_the_new_code_rules(self):
        self.write("port/new.cpp", LICENCE + "static int count;\n")
        found = cc.run(self.root, since="HEAD", clang_format="/nonexistent/clang-format")
        failed = [finding for finding in found if finding.gating]
        self.assertEqual([(f.path, f.rule) for f in failed if f.rule != "format"], [("port/new.cpp", "static")])
        self.assertNotIn("port/old.cpp", {finding.path for finding in found})

    def test_changed_line_ranges_collects_modified_and_added_hunks(self):
        self.write("port/old.cpp", LICENCE + "static int old_count;\nint extra = 1;\nint more = 2;\n")
        self.assertEqual(
            cc.changed_line_ranges(self.root, "HEAD", ["port/old.cpp"]),
            {"port/old.cpp": [(4, 5)]},
        )

    def test_a_dash_added_to_prose_is_reported_and_an_old_one_is_not(self):
        self.write("docs/old.md", "# Old\n\nA line \u2014 kept.\n")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "docs")
        self.write("docs/old.md", "# Old\n\nA line \u2014 kept.\nA new line \u2013 added.\n")
        self.write("tools/new.py", "# A tool \u2014 new.\n")
        found = cc.check_prose_dashes(self.root, "HEAD")
        self.assertEqual([(f.path, f.line) for f in found], [("docs/old.md", 4)])
        self.git("add", "-A")
        found = cc.check_prose_dashes(self.root, "HEAD")
        self.assertEqual([(f.path, f.line) for f in found], [("docs/old.md", 4), ("tools/new.py", 1)])

    def test_commented_code_on_changed_lines_only(self):
        self.write("port/old.cpp", LICENCE + "static int old_count;\n// f();\n")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "old comment")
        self.write("port/old.cpp", LICENCE + "static int old_count;\n// f();\n// g();\n")
        found = cc.changed_lines(self.root, "HEAD", ["port/old.cpp"])
        self.assertEqual(found, {"port/old.cpp": {5}})
        code = cc.commented_code("port/old.cpp", (self.root / "port/old.cpp").read_text(), found["port/old.cpp"])
        self.assertEqual([f.line for f in code], [5])

    def test_changed_line_ranges_skips_pure_deletion_hunks(self):
        self.write("port/old.cpp", LICENCE)
        self.assertEqual(cc.changed_line_ranges(self.root, "HEAD", ["port/old.cpp"]), {})

    def test_touched_line_findings_falls_back_to_clang_format_lines(self):
        from unittest import mock

        self.write("port/old.cpp", LICENCE + "static int old_count;\nint  bad=1;\n")
        seen_commands = []
        real_run = subprocess.run

        def fake_run(cmd, *args, **kwargs):
            if cmd and cmd[0] == "/fake/clang-format":
                seen_commands.append(cmd)
                return subprocess.CompletedProcess(
                    cmd,
                    1,
                    stdout="",
                    stderr="port/old.cpp:4:5: error: code should be clang-formatted [-Wclang-format-violations]\n",
                )
            return real_run(cmd, *args, **kwargs)

        with mock.patch.object(cc.shutil, "which", return_value=None):
            with mock.patch.object(cc.subprocess, "run", side_effect=fake_run):
                found = cc.touched_line_findings(
                    self.root, ["/fake/clang-format"], "HEAD", ["port/old.cpp"], gating=True
                )

        self.assertEqual(
            seen_commands,
            [["/fake/clang-format", "--dry-run", "-Werror", "--lines=4:4", "port/old.cpp"]],
        )
        self.assertEqual(
            [(f.path, f.line, f.rule, f.gating) for f in found],
            [("port/old.cpp", 4, "format", True)],
        )


if __name__ == "__main__":
    unittest.main()
