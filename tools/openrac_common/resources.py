# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
How much memory and how many CPU threads a build may use, and how many jobs fit in them.

  from openrac_common import resources
  resources.memory_mb()        # memory this process may still use, in MiB
  resources.cpu_count()        # CPU threads this process may use
  resources.plan()             # Plan: hostgen runs at once, compiles at once, links at once
  resources.hostgen_workers(share=2, reserve_mb=4096)

  python3 tools/openrac_common/resources.py plan [--disc]   # "hostgen=H compile=C link=L lto=T"

It looks at what this process can really get, on every system and in every setup:
- Linux: MemAvailable, and the container's limit (cgroup v2 or v1), whichever is smaller.
  Docker and Podman show the host's memory in /proc/meminfo; only the cgroup has the limit.
- macOS: free, inactive and purgeable pages (vm_stat).
- Windows: GlobalMemoryStatusEx's available memory (a Hyper-V VM sees its own).
- CPU threads: the affinity mask and, on Linux, the cgroup's CPU quota.

OPENRAC_BUILD_MEMORY_MB caps the memory (a machine that runs other work beside the build);
OPENRAC_BUILD_JOBS (a number) caps the compiles. The numbers below were measured on rac2-pal, the
largest game, built without a disc.
"""
from __future__ import annotations

import os
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

MIB = 1 << 20
# Left for the system, the build tool and the page cache.
RESERVE_MB = 2048
# hostgen's main process (rac2-pal: 0.5 GB) and each worker (rac2-pal: 0.54 GB with its Clang).
HOSTGEN_MAIN_MB = 1024
HOSTGEN_WORKER_MB = 640
# A translation with the disc's assembly stage (Games.cmake: Up Your Arsenal PAL, 11 GB).
HOSTGEN_DISC_MB = 12288
# A translation without the disc, with a few workers: what one more run beside the others needs.
HOSTGEN_RUN_MB = 4096
# One compile (rac2-pal's generated C with debug info and ThinLTO bitcode: 0.32 GB at most).
COMPILE_MB = 512
# One ThinLTO link, and each of its backend threads on top (rac2-pal with 4 threads: 0.9 GB).
LINK_MB = 1024
LTO_THREAD_MB = 256


@dataclass(frozen=True)
class Plan:
    hostgen: int  # hostgen translations at once
    compile: int  # compiles at once
    link: int  # links at once
    lto: int  # ThinLTO backend threads in each link


def _read(path: Path) -> str | None:
    try:
        return path.read_text().strip()
    except OSError:
        return None


def _number(text: str | None) -> int | None:
    return int(text) if text and text.isdigit() else None


def _stat_value(text: str | None, key: str) -> int:
    for line in (text or "").splitlines():
        words = line.replace(":", " ").split()
        if len(words) >= 2 and words[0] == key and words[1].isdigit():
            return int(words[1])
    return 0


def cgroup_free_mb(root: Path = Path("/"), self_cgroup: str | None = None) -> int | None:
    """The memory left under this process's cgroup limit (v2 or v1), in MiB, or None when there is
    no limit. Reclaimable page cache (inactive files) counts as free, as MemAvailable counts it."""
    if self_cgroup is None:
        self_cgroup = _read(root / "proc/self/cgroup") or ""
    best = None
    for line in self_cgroup.splitlines():
        _, controllers, path = line.split(":", 2)
        path = path.lstrip("/")
        if controllers == "":
            base = root / "sys/fs/cgroup" / path
            limit = _number(_read(base / "memory.max"))
            used = _number(_read(base / "memory.current"))
            cache = _stat_value(_read(base / "memory.stat"), "inactive_file")
        elif "memory" in controllers.split(","):
            base = root / "sys/fs/cgroup/memory" / path
            if not base.is_dir():  # inside a container the cgroup is mounted at the top
                base = root / "sys/fs/cgroup/memory"
            limit = _number(_read(base / "memory.limit_in_bytes"))
            used = _number(_read(base / "memory.usage_in_bytes"))
            cache = _stat_value(_read(base / "memory.stat"), "total_inactive_file")
        else:
            continue
        # v1 shows "no limit" as a huge number, near 2^63.
        if limit is None or used is None or limit >= 1 << 60:
            continue
        free = max(0, limit - used + cache) // MIB
        best = free if best is None else min(best, free)
    return best


def _linux_available_mb(root: Path) -> int | None:
    return _stat_value(_read(root / "proc/meminfo"), "MemAvailable") // 1024 or None


def _macos_available_mb() -> int | None:
    try:
        text = subprocess.run(["vm_stat"], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    size = re.search(r"page size of (\d+) bytes", text)
    pages = {m[1]: int(m[2]) for m in re.finditer(r"^Pages ([a-z ]+):\s+(\d+)\.", text, re.M)}
    free = sum(pages.get(name, 0) for name in ("free", "inactive", "speculative", "purgeable"))
    return free * int(size[1]) // MIB if size else None


def _windows_available_mb() -> int | None:
    import ctypes

    class Status(ctypes.Structure):
        _fields_ = [("length", ctypes.c_uint32), ("load", ctypes.c_uint32),
                    ("total", ctypes.c_uint64), ("available", ctypes.c_uint64),
                    ("page_total", ctypes.c_uint64), ("page_available", ctypes.c_uint64),
                    ("virtual_total", ctypes.c_uint64), ("virtual_available", ctypes.c_uint64),
                    ("extended", ctypes.c_uint64)]

    status = Status(length=ctypes.sizeof(Status))
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
        return None
    return status.available // MIB


def memory_mb(root: Path = Path("/")) -> int:
    """The memory this process may still use, in MiB: the system's available memory, the
    container's limit and OPENRAC_BUILD_MEMORY_MB, whichever is smallest. 4 GiB when nothing
    says."""
    if sys.platform == "win32":
        found = [_windows_available_mb()]
    elif sys.platform == "darwin":
        found = [_macos_available_mb()]
    else:
        found = [_linux_available_mb(root), cgroup_free_mb(root)]
    wanted = os.environ.get("OPENRAC_BUILD_MEMORY_MB", "").strip()
    found.append(int(wanted) if wanted.isdigit() and int(wanted) > 0 else None)
    known = [value for value in found if value]
    return min(known) if known else 4096


def cgroup_cpus(root: Path = Path("/")) -> int | None:
    """The CPU threads a cgroup quota allows (Docker's --cpus), or None without a quota."""
    quota = _read(root / "sys/fs/cgroup/cpu.max")
    if quota:
        limit, _, period = quota.partition(" ")
        if limit.isdigit() and period.isdigit():
            return max(1, -(-int(limit) // int(period)))
        return None
    limit = _read(root / "sys/fs/cgroup/cpu/cpu.cfs_quota_us")
    period = _number(_read(root / "sys/fs/cgroup/cpu/cpu.cfs_period_us"))
    if limit and limit.isdigit() and period:
        return max(1, -(-int(limit) // period))
    return None


def cpu_count(root: Path = Path("/")) -> int:
    """The CPU threads this process may use: its affinity mask and, on Linux, the cgroup quota."""
    counter = getattr(os, "process_cpu_count", None)
    if counter is not None:
        cpus = counter() or 1
    elif hasattr(os, "sched_getaffinity"):
        cpus = len(os.sched_getaffinity(0)) or 1
    else:
        cpus = os.cpu_count() or 1
    quota = cgroup_cpus(root) if sys.platform.startswith("linux") else None
    return min(cpus, quota) if quota else cpus


def _clamp(value: int, low: int, high: int) -> int:
    return max(low, min(high, value))


def plan(memory: int | None = None, cpus: int | None = None, disc: bool = False) -> Plan:
    """How many jobs of each kind fit at once. Each kind is sized so it fits beside the others
    at their worst; a big machine keeps every thread busy, a small one runs fewer at a time
    instead of running out of memory."""
    memory = memory_mb() if memory is None else memory
    cpus = cpu_count() if cpus is None else cpus
    wanted = os.environ.get("OPENRAC_BUILD_JOBS", "").strip()
    if wanted.isdigit() and int(wanted) > 0:
        cpus = min(cpus, int(wanted))
    usable = max(memory - RESERVE_MB, 1024)
    # hostgen and the compiles beside it get half each (hostgen_workers).
    hostgen = _clamp(usable // 2 // (HOSTGEN_DISC_MB if disc else HOSTGEN_RUN_MB), 1, 4)
    compile = _clamp(usable // 2 // COMPILE_MB, 1, cpus)
    link = _clamp(usable // (LINK_MB + 4 * LTO_THREAD_MB), 1, 4)
    lto = _clamp((usable // link - LINK_MB) // LTO_THREAD_MB, 1, cpus)
    return Plan(hostgen, compile, link, lto)


def hostgen_workers(share: int = 1, reserve_mb: int = 0, memory: int | None = None,
                    cpus: int | None = None) -> int:
    """hostgen's worker processes: as many as the memory left holds, once RESERVE_MB, reserve_mb
    for the jobs that run beside it (half the memory at most) and its main process are taken,
    split between SHARE runs at once. Read when hostgen starts, so other builds on the same machine are counted."""
    memory = memory_mb() if memory is None else memory
    cpus = cpu_count() if cpus is None else cpus
    usable = memory - RESERVE_MB
    # The compiles beside it rarely all peak at once: they get half the memory at most.
    own = (usable - min(reserve_mb, usable // 2)) // max(1, share) - HOSTGEN_MAIN_MB
    return _clamp(own // HOSTGEN_WORKER_MB, 1, cpus)


def main(argv: list[str]) -> int:
    if argv[:1] != ["plan"]:
        print(__doc__, file=sys.stderr)
        return 2
    found = plan(disc="--disc" in argv)
    print(f"hostgen={found.hostgen} compile={found.compile} link={found.link} lto={found.lto} "
          f"memory={memory_mb()} cpus={cpu_count()}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
