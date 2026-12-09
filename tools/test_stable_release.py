"""The checks and the notes of a stable release (stable_release.py)."""
import unittest

import stable_release as sr

TAGS = ["launcher-v1.0.1", "launcher-v1.0.2", "launcher-v1.2.0", "launcher-v1.1.0", "launcher-vX"]


class Version(unittest.TestCase):
    def test_the_next_versions_pass(self):
        for version in ("1.2.1", "1.3.0", "2.0.0"):
            self.assertEqual(sr.check_version(version, TAGS, False), "launcher-v1.2.0")

    def test_the_first_release_has_no_previous(self):
        self.assertEqual(sr.check_version("0.1.0", [], False), "")

    def test_bad_input_stops(self):
        for bad in ("v1.3.0", "1.3", "1.3.0-rc.1", "01.3.0", "1.3.0 ", "", "256.0.0", "1.2.65536"):
            with self.assertRaises(sr.Stop, msg=repr(bad)):
                sr.check_version(bad, TAGS, False)

    def test_released_or_older_stops(self):
        for version, reason in (("1.2.0", "released already"), ("1.1.5", "older")):
            with self.assertRaisesRegex(sr.Stop, reason):
                sr.check_version(version, TAGS, False)

    def test_a_skip_needs_allow_skip(self):
        with self.assertRaisesRegex(sr.Stop, "allow_skip"):
            sr.check_version("1.5.0", TAGS, False)
        self.assertEqual(sr.check_version("1.5.0", TAGS, True), "launcher-v1.2.0")


class Games(unittest.TestCase):
    def test_every_system_or_the_missing_ones(self):
        full = [{"name": f"openrac-copy-{s}", "expired": False} for s in sr.SYSTEMS]
        self.assertEqual(sr.missing_games(full), [])
        full[4]["expired"] = True
        self.assertEqual(sr.missing_games(full[1:]), ["windows", "android"])


class Notes(unittest.TestCase):
    def test_grouped_by_kind(self):
        text = sr.notes_text("1.3.0", ["feat(port): a", "fix: b", "docs: c", "perf(launcher)!: d"])
        self.assertIn("## New\n\n- feat(port): a", text)
        self.assertIn("## Fixes\n\n- fix: b", text)
        self.assertIn("## Performance\n\n- perf(launcher)!: d", text)
        self.assertIn("## Other\n\n- docs: c", text)


if __name__ == "__main__":
    unittest.main()
