#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Run unittest's tests in several processes at once, for test suites that spend their time in
Clang and other child programs (hostgen's). The same discovery as `python -m unittest discover`.

  python3 tools/parallel_unittest.py -s port/trespasser/tests [-p 'test*.py'] [-j N]

Each test runs on its own in a worker; a class's setUpClass runs again in each worker that takes
one of its tests. Prints one line per test, then every failure, and exits 1 when one failed.
Standard library only.
"""

import argparse
from concurrent.futures import ProcessPoolExecutor, as_completed
import multiprocessing
import os
import sys
import time
import unittest


def tests_of(suite):
    for item in suite:
        if isinstance(item, unittest.TestSuite):
            yield from tests_of(item)
        else:
            yield item


def discover(start, pattern):
    loader = unittest.defaultTestLoader
    suite = loader.discover(start, pattern=pattern, top_level_dir=start)
    if loader.errors:
        raise SystemExit("\n".join(loader.errors))
    return {test.id(): test for test in tests_of(suite)}


def run_one(test_id):
    """Runs one test of the worker's own discovery; gives its outcome and any trace."""
    result = unittest.TestResult()
    result.buffer = True
    start = time.monotonic()
    unittest.TestSuite([WORKER_TESTS[test_id]]).run(result)
    seconds = time.monotonic() - start
    for outcome, found in (("ERROR", result.errors), ("FAIL", result.failures),
                           ("unexpected success", [(None, "") for _ in result.unexpectedSuccesses])):
        if found:
            return test_id, outcome, seconds, "\n".join(trace for _, trace in found)
    if result.skipped:
        return test_id, "skipped", seconds, result.skipped[0][1]
    return test_id, "ok", seconds, ""


WORKER_TESTS = {}


def start_worker(start, pattern):
    WORKER_TESTS.update(discover(start, pattern))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-s", "--start", required=True, help="the folder to discover tests in")
    parser.add_argument("-p", "--pattern", default="test*.py")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 1)
    args = parser.parse_args()
    start = os.path.abspath(args.start)
    sys.path.insert(0, start)
    names = sorted(discover(start, args.pattern))
    begun = time.monotonic()
    failed = []
    counts = {}
    # Spawned workers, each importing the tests itself as a serial run would. Not a
    # multiprocessing.Pool: its workers are daemons, which may not start processes, and the tests
    # run hostgen, which does.
    context = multiprocessing.get_context("spawn")
    with ProcessPoolExecutor(max(1, min(args.jobs, len(names))), context, start_worker,
                             (start, args.pattern)) as pool:
        for done in as_completed([pool.submit(run_one, name) for name in names]):
            test_id, outcome, seconds, trace = done.result()
            counts[outcome] = counts.get(outcome, 0) + 1
            print(f"{test_id} ... {outcome}" + (f" ({trace})" if outcome == "skipped" else "")
                  + (f" [{seconds:.0f}s]" if seconds >= 10 else ""), flush=True)
            if trace and outcome != "skipped":
                failed.append((test_id, outcome, trace))
    for test_id, outcome, trace in failed:
        print(f"\n{'=' * 70}\n{outcome}: {test_id}\n{'-' * 70}\n{trace}")
    summary = ", ".join(f"{count} {outcome}" for outcome, count in sorted(counts.items()))
    print(f"\nRan {len(names)} tests in {time.monotonic() - begun:.1f}s on {args.jobs} workers: {summary}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
