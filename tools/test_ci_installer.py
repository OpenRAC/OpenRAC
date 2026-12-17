# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Exercise the Tauri wrapper without signing, downloading or touching the runner's registry."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(os.name == "posix" and shutil.which("bash"), "needs Bash on a Unix host")
class InstallerCache(unittest.TestCase):
    def build(self, scenario):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            lib = root / ".crow/scripts/lib.sh"
            lib.parent.mkdir(parents=True)
            shutil.copyfile(Path(__file__).resolve().parents[1] / ".crow/scripts/lib.sh", lib)
            shared = root / "shared"
            for folder in ("registry/src", "registry/cache"):
                path = shared / folder
                path.mkdir(parents=True)
                (path / "sentinel").touch()
            script = r"""
set -euo pipefail
. .crow/scripts/lib.sh
tauri() {
    echo "$CARGO_HOME" >> attempts
    if [ "$CARGO_HOME" != "$original" ]; then
        test -f "$CARGO_HOME/registry/cache/sentinel" || return 22
        test ! -e "$CARGO_HOME/registry/src/sentinel" || return 23
        [ "$scenario" != permanent ] || return 24
        return 0
    fi
    case $scenario in
        ok) return 0 ;;
        project) echo "error: file not found for module in src/lib.rs" ;;
        compiler) echo "type error at $CARGO_HOME/registry/src/example/lib.rs" ;;
        android) echo "error: file not found for module"; echo " --> $CARGO_HOME/registry/src/example/lib.rs" ;;
        *) echo "error: couldn't find file $CARGO_HOME/registry/src/example/lib.rs" ;;
    esac
    return 21
}
build_installer tauri
test "$CARGO_HOME" = "$original"
"""
            (root / "test.sh").write_text(script)
            result = subprocess.run(["bash", "test.sh"], cwd=root, text=True, capture_output=True,
                                    env=dict(os.environ, OPENRAC_THROWAWAY_VM="true", scenario=scenario,
                                             CARGO_HOME=str(shared), original=str(shared)), timeout=20)
            self.assertTrue((shared / "registry/src/sentinel").is_file())
            return result.returncode, len((root / "attempts").read_text().splitlines())

    def test_private_retry_only_for_missing_registry_files(self):
        for case in ("linux", "android"):
            with self.subTest(case=case):
                self.assertEqual(self.build(case), (0, 2))
        self.assertEqual(self.build("ok"), (0, 1))
        self.assertEqual(self.build("project"), (21, 1))
        self.assertEqual(self.build("compiler"), (21, 1))
        self.assertEqual(self.build("permanent"), (24, 2))
