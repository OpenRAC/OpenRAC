# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The release environment has no build tools or linker flags."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "linux" and shutil.which("bash"), "Linux run paths")
class PixiRunPath(unittest.TestCase):
    def test_only_the_build_environment_needs_a_run_path(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            lib = root / ".crow/scripts/lib.sh"
            lib.parent.mkdir(parents=True)
            shutil.copyfile(Path(__file__).resolve().parents[1] / ".crow/scripts/lib.sh", lib)
            script = r"""
set -euo pipefail
. .crow/scripts/lib.sh
unset RUSTFLAGS LDFLAGS
export OPENRAC_PIXI_ENV=publish
pixi_run_path
test ! -s "$out/env.sh"

unset OPENRAC_PIXI_ENV
export CONDA_PREFIX=/test/prefix LDFLAGS=-L/test RUSTFLAGS=-Copt-level=1
pixi_run_path
test "$LDFLAGS" = "-L/test -Wl,-rpath,/test/prefix/lib"
test "$RUSTFLAGS" = "-Copt-level=1 -C link-arg=-Wl,-rpath,/test/prefix/lib"
"""
            (root / "test.sh").write_text(script)
            run = subprocess.run(["bash", "test.sh"], cwd=root, capture_output=True, text=True,
                                 env=dict(os.environ, OPENRAC_THROWAWAY_VM="true"), timeout=20)
            self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
