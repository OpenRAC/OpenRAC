# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Identify the installed CI toolchain before restoring CMake preparation: python tools/ci_cache.py.

Only identical workspaces, tools, runner images and system packages may share configure results.
Hostgen output has a separate identity without CPU-dependent configure results.
tools/tar_cache.py adds the source and configuration identities.
"""

import functools
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys


def fingerprint(identity):
    """Make a stable key without exposing package inventories or machine paths in the log."""
    return hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()


def output(arguments):
    """Read a required tool's identity; failures must prevent restoring configure results."""
    return subprocess.check_output(arguments, text=True, encoding="utf-8", errors="replace").strip()


@functools.cache
def file_digest(path):
    """Hash an executable once even when clang and clang++ resolve to the same binary."""
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def tool_identity(program):
    """Include absolute paths because CMake stores them, as well as executable contents."""
    found = shutil.which(str(program))
    if not found:
        raise RuntimeError(f"CI preparation tool not found: {program}")
    path = Path(found).resolve()
    return {"path": str(Path(found).absolute()), "resolved": str(path),
            "version": output([str(path), "--version"]),
            "sha256": file_digest(str(path))}


def system_packages():
    """Invalidate configure checks when installed compilers, headers or libraries change: the
    pixi environment's packages, else the system's."""
    prefix = os.environ.get("CONDA_PREFIX")
    if prefix and (Path(prefix) / "conda-meta").is_dir():
        return sorted(p.stem for p in (Path(prefix) / "conda-meta").glob("*.json"))
    if shutil.which("dpkg-query"):
        text = output(["dpkg-query", "-W", "-f=${binary:Package}=${Version}\n"])
    elif shutil.which("rpm"):
        text = output(["rpm", "-qa", "--qf", "%{NAME}-%{VERSION}-%{RELEASE}.%{ARCH}\n"])
    else:
        raise RuntimeError("No system package inventory for this CI runner")
    return sorted(text.splitlines())


def clang_program():
    """Select the same Clang as hostgen after the job's compiler setup."""
    clang = os.environ.get("OPENRAC_CLANG") or shutil.which("clang")
    if not clang:
        raise RuntimeError("Clang must be installed before restoring CI preparation")
    return clang


def hostgen_identity():
    """MIPS parsing uses -nostdinc; native CPU probes, CMake and Ninja do not affect its output."""
    identity = {
        "workspace": str(Path.cwd().resolve()),
        "system": platform.system(), "machine": platform.machine(),
        "clang": tool_identity(clang_program()),
        "python": {"path": sys.executable, "version": sys.version},
    }
    if os.name != "nt" or os.environ.get("CONDA_PREFIX"):
        # Clang can use shared compiler libraries; executable identity alone does not cover them.
        identity["packages"] = system_packages()
    return identity


def installed_identity():
    """Describe the environment after package, Python and pinned Windows LLVM setup."""
    clang = clang_program()
    cxx = str(Path(clang).with_name("clang++.exe" if os.name == "nt" else "clang++"))
    identity = {
        "workspace": str(Path.cwd().resolve()),
        "system": platform.system(), "machine": platform.machine(),
        "kernel": platform.release(),
        "tools": [tool_identity(tool) for tool in (clang, cxx, "cmake", "ninja")],
        "python": {"path": sys.executable, "version": sys.version},
        "environment": {key: os.environ.get(key, "") for key in (
            "CONDA_PREFIX", "PROCESSOR_IDENTIFIER", "CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS",
            "LDFLAGS", "SDKROOT", "CMAKE_PREFIX_PATH", "INCLUDE", "LIB",
            "CMAKE_C_COMPILER_LAUNCHER", "CMAKE_CXX_COMPILER_LAUNCHER")},
    }
    if os.name == "nt":
        # Visual Studio and the Windows SDK are in INCLUDE and LIB above.
        if os.environ.get("CONDA_PREFIX"):
            identity["packages"] = system_packages()
    else:
        identity["packages"] = system_packages()
        # try_run probes can depend on the runner's supported instruction set.
        cpuinfo = Path("/proc/cpuinfo").read_text()
        identity["cpu_features"] = sorted(next(
            (line.split(":", 1)[1].split() for line in cpuinfo.splitlines()
             if line.startswith(("flags\t", "Features\t"))), []))
    return identity


def main():
    """Print only digests (name=value), never the package lists or machine paths."""
    for name, label, collect in (("fingerprint", "preparation", installed_identity),
                                 ("hostgen_fingerprint", "hostgen", hostgen_identity)):
        try:
            value = fingerprint(collect())
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            # A failed configure identity must not disable independently valid generated output.
            print(f"Skipping CI {label} cache: {error}", file=sys.stderr)
            continue
        print(f"{name}={value}")


if __name__ == "__main__":
    main()
