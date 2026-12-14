# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""forge.py: finding the open pull request of a branch."""

import unittest
from unittest import mock

import forge


def pull(number, head, base="master", repo=forge.REPO):
    return {"number": number, "head": {"ref": head, "repo": {"full_name": repo}},
            "base": {"ref": base}}


class OpenPullTest(unittest.TestCase):
    def test_skips_other_branches_and_forks(self):
        pulls = [pull(1, "feature/a"), pull(2, "release/dev", base="develop"),
                 pull(3, "release/dev", repo="someone/OpenRAC"), pull(4, "release/dev")]
        with mock.patch.object(forge, "request", return_value=pulls) as request:
            self.assertEqual(forge.open_pull("master", "release/dev")["number"], 4)
        self.assertIn("state=open", request.call_args.args[1])

    def test_reads_every_page(self):
        pages = [[pull(n, "feature/a") for n in range(50)], [pull(99, "release/dev")]]
        with mock.patch.object(forge, "request", side_effect=pages):
            self.assertEqual(forge.open_pull("master", "release/dev")["number"], 99)

    def test_none_when_missing(self):
        with mock.patch.object(forge, "request", return_value=[pull(1, "feature/a")]):
            self.assertIsNone(forge.open_pull("master", "release/dev"))


if __name__ == "__main__":
    unittest.main()
