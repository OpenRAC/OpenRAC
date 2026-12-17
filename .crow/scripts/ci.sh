#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# The checks on Crow CI (.crow/*.yaml). Each workflow runs one job in one step: every Docker step
# is a new container. The first thing each job does is install pixi's tools (lib.sh, setup_pixi).
#
#   .crow/scripts/ci.sh JOB [PART]
#
# JOB is lint-repo, repo-tests, lint-launcher, launcher, pages, port-linux PART,
# enhanced, port-windows PART, sdk-archive, sdk-build SYSTEM, sdk-release, macos-vulkan,
# dev-release, release-publish, stable-release, or scope (print what the run would check). A check first asks
# tools/ci_scope.py whether the change needs it, and ends with "not needed" when it does not, so
# its status stays green.
#
# What starts a run, and what it checks (pull requests run nothing):
#   push to queue/develop  a merge queue batch (OpenRAC/merge-queue): every check its change
#                        against develop can affect; develop moves to the tested commit, so its
#                        push runs nothing
#   push to master       only the SDK's release (sdk*.yaml); release/dev checked the same files
#   push to release/dev  and a manual run: everything
set -euo pipefail

job=${1:?usage: ci.sh JOB [PART]}
part=${2:-}

# shellcheck source=.crow/scripts/lib.sh
. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

# The oldest Python the launcher accepts (launcher/core config.rs), which players may have.
python310_version=3.10.22
# The Windows parts' Clang, which pixi.toml pins: a check that pixi.lock still gives it.
llvm_windows_version=22.1.8

case "$(uname -s)-$(uname -m)" in
    Linux-x86_64)
        python_target=x86_64-unknown-linux-gnu
        python_sha256=ffa8f85f1b56e88b687f08d743d817015524b86a9365fd921243132b80f1a36d
        python310_sha256=caa66b308e10f35b8114054df7d927903f971f631cfa3237b84c40d5d5f35549
        ;;
    Darwin-arm64)
        python_target=aarch64-apple-darwin
        python_sha256=233f8e15255b3e1d1fd47ea5dd5230dfed803f371138e896e54d98c60ae19f6f
        python310_sha256=056952e8ee266df0dc4e595a88a0d691efe0d6af7cd9e772b89e5efd276ead79
        ;;
    MINGW* | MSYS*)
        python_target=x86_64-pc-windows-msvc
        python_sha256=11ed9f8a6ac64fb1b5a55e40e305a6744a3f77a70863c8f8197a6e4349abc64a
        python310_sha256=f20288c45ff11e7fe026f40ddcfb2acfe695cec18860746639e289142a589745
        ;;
esac

event=${CI_PIPELINE_EVENT:-manual}
branch=${CI_COMMIT_BRANCH:-}

# Whether this run is a merge queue batch.
batch() { [ "$event" = push ] && [[ $branch == queue/* ]]; }

# The commit a push is compared with: its first parent. A merge queue batch is develop plus one
# merge per pull request, made in one tick, so it is compared with develop: the first commit on
# the first-parent line that is not such a merge from that minute (develop's tip may be a merge
# from an earlier tick, at least 5 minutes older). A queue merge is known by its subject
# ("Merge pull request '<title>' (#N) from <branch> into <base>", merge_queue.py's merge_subject);
# its committer is whoever clicked merge. The clone must be deep enough (its depth).
push_base() {
    local sha=HEAD made
    batch || { git rev-parse HEAD^1; return; }
    made=$(git log -1 --format=%ct HEAD)
    while git log -1 --format=%s "$sha" | grep -Eq "^Merge pull request '.*' \(#[0-9]+\) from .+ into ${branch#queue/}$" \
        && git rev-parse -q --verify "$sha^2" > /dev/null \
        && [ $((made - $(git log -1 --format=%ct "$sha"))) -lt 60 ]; do
        sha=$(git rev-parse -q --verify "$sha^1") \
            || { echo "the clone is too shallow for this batch: raise its depth" >&2; exit 1; }
    done
    git rev-parse "$sha"
}

# The base the changed-lines checks compare with, or nothing for whole-file checks.
change_base() {
    case $event in
        push) [ "$branch" = master ] || push_base ;;
    esac
}

# What the change needs (tools/ci_scope.py), in .crow-out/scope.txt as key=value: a merge queue
# batch is its change against develop, a master push only the repository checks, anything else
# everything.
scope() {
    [ -e "$out/scope.txt" ] && return 0
    local since=
    if [ "$event" = push ] && [ "$branch" = master ]; then
        echo "docs_only=true" > "$out/scope.txt"
        return 0
    fi
    if batch; then since=$(push_base); fi
    "$(python_tools)" tools/ci_scope.py ${since:+--since "$since"} > "$out/scope.txt" \
        || { echo "ci_scope.py failed: checking everything" >&2; : > "$out/scope.txt"; }
    say "scope: $(tr '\n' ' ' < "$out/scope.txt")"
}

# A value of the scope, or DEFAULT when ci_scope left it out (everything is checked then).
scope_value() {
    local value
    value=$(sed -n "s/^$1=//p" "$out/scope.txt" | tail -1)
    echo "${value:-$2}"
}

# Stop here, green, when the change does not need this job.
need() {
    scope
    if [ "$(scope_value docs_only false)" = true ] && [ "${1:-}" != repository ]; then
        say "not needed: the change is documentation only"; exit 0
    fi
    case ${1:-} in
        launcher | pages | port | enhanced)
            if [ "$(scope_value "$1" true)" = false ]; then say "not needed: the change cannot affect it"; exit 0; fi ;;
        port-part)
            "$(python_tools)" - "$(scope_value port_parts null)" "$part" "$(programs_json)" <<'PY' \
                || { say "not needed: the change does not build $part"; exit 0; }
import json, sys
parts = json.loads(sys.argv[1]) if sys.argv[1] != "null" else ["common", *json.loads(sys.argv[3])]
sys.exit(0 if sys.argv[2] in parts else 1)
PY
            ;;
        windows-part)
            "$(python_tools)" - "$(scope_value windows_parts null)" "$part" <<'PY' \
                || { say "not needed: the change does not build $part on Windows"; exit 0; }
import json, sys
sys.path.insert(0, "tools")
from ci_scope import WINDOWS_PARTS
parts = json.loads(sys.argv[1]) if sys.argv[1] != "null" else list(WINDOWS_PARTS)
sys.exit(0 if sys.argv[2] in parts else 1)
PY
            ;;
    esac
}

# Each game program (port/game/*/hostgen.json "id"), as JSON.
programs_json() {
    "$(python_tools)" - "$root/port/game" <<'PY'
import json, pathlib, sys
print(json.dumps(sorted(json.loads(p.read_text())["id"] for p in pathlib.Path(sys.argv[1]).glob("*/hostgen.json"))))
PY
}

# Every tool and library a job needs, from pixi.toml at pixi.lock's versions, on every agent and
# backend (lib.sh, setup_pixi); macOS and Windows also get the system compiler.
setup_tools() {
    setup_system_compiler
    setup_pixi
    pixi_run_path
    python3 --version
}

# The launcher's toolchain: Node and Rust from pixi, Yarn through corepack.
setup_launcher() {
    setup_corepack
    node --version
    rustc --version
}

# Keeps the launcher's cargo target folder on an agent with a host cache, so a run builds only the
# crates that changed. Not for pull requests: like ccache, their builds leave nothing later runs use.
keep_cargo_target() {
    [ "$host_cache" = true ] && [ "${CI_PIPELINE_EVENT:-}" != pull_request ] || return 0
    local dir=$cache/cargo-target/$1 limit_mb=20000
    mkdir -p "$dir"
    # Old toolchains and dependencies pile up there: past 20 GB it starts again.
    if [ "$(du -sm "$dir" | cut -f1)" -gt "$limit_mb" ]; then
        say "the kept cargo target folder is over $limit_mb MB: starting it again"
        rm -rf "${dir:?}"
        mkdir -p "$dir"
    fi
    remember CARGO_TARGET_DIR "$dir"
}

# Runs cargo "$@". The agent's cargo home is only a cache, shared by the jobs on it, and its
# unpacked sources once missed files in several crates. A failure that names a file of a crate
# there, or a crate's failed build script, must not fail the job: that crate's folder goes (with cargo's .cargo-ok mark in it), cargo
# unpacks it again from its download and runs again, until no damaged crate is left.
cargo_cached() {
    local log=$out/cargo.log src=$CARGO_HOME/registry/src crate found tried=" "
    while true; do
        if cargo "$@" 2>&1 | tee "$log"; then return 0; fi
        found=false
        # <index>/<crate-version> of every file named under the unpacked sources, and of every
        # crate whose build script failed (it may read a file of its own that is gone).
        for crate in $( {
            grep -o "$src/[^/]*/[^/]*/" -- "$log" | sed "s|^$src/||; s|/\$||"
            sed -n 's/.*failed to run custom build command for `\([^ ]*\) v\([^`]*\)`.*/\1-\2/p' "$log" \
                | while read -r name; do (cd "$src" && ls -d -- */"$name" 2> /dev/null); done
        } | sort -u); do
            [[ $tried == *" $crate "* ]] && continue
            say "unpacking $crate again: its sources in the cargo cache are damaged"
            rm -rf "${src:?}/$crate"
            tried="$tried$crate "
            found=true
        done
        [ "$found" = true ] || return 1
    done
}

setup_ccache() {
    command -v ccache > /dev/null || return 0
    use_ccache "${1:-1G}"
    remember CMAKE_C_COMPILER_LAUNCHER ccache
    remember CMAKE_CXX_COMPILER_LAUNCHER ccache
}

# Mesa's shader cache in the cache folder. Mesa keys its entries on CPU features it tracks only in
# part, which once crashed a run with SIGILL on another CPU: the folder is wiped when the CPU
# differs from the one that filled it.
setup_mesa_cache() {
    local dir=$cache/mesa cpu
    cpu=$(grep -m2 -E '^(model name|flags)' /proc/cpuinfo | sha256sum | cut -c1-12)
    if [ "$(cat "$dir/cpu" 2> /dev/null)" != "$cpu" ]; then
        rm -rf "$dir"
    fi
    mkdir -p "$dir"
    echo "$cpu" > "$dir/cpu"
    remember MESA_SHADER_CACHE_DIR "$dir"
    remember MESA_SHADER_CACHE_MAX_SIZE 1G
}

# The pinned dependency sources of preset $1's build folder from the agent's cache folder
# (tools/tar_cache.py), so that CMake does not download them again. Only where the agent keeps a
# cache folder; VMs get theirs from the runner's server (port-windows).
restore_dependency_sources() {
    [ "$host_cache" = true ] || return 0
    python3 tools/tar_cache.py restore "$cache/tars" "${part:-$job}" --preset "$1" --zones sources \
        > "$out/tar-cache.txt" 2> /dev/null || true
    if grep -q '^sources=hit' "$out/tar-cache.txt"; then
        export OPENRAC_CI_DEPENDENCY_SOURCES=1
        echo "dependency sources from $cache/tars"
    fi
}

# Keeps the sources a configure downloaded, when restore_dependency_sources found none.
save_dependency_sources() {
    [ -e "$out/tar-cache.json" ] || return 0
    python3 tools/tar_cache.py save || true
}

ccache_report() {
    if command -v ccache > /dev/null; then ccache --show-log-stats; fi
}

# --- the jobs ---

job_lint_repo() {
    need repository
    decomp_sources
    local base games
    base=$(change_base)
    [ -z "$base" ] || git fetch -q --no-tags --depth=1 origin "$base" 2> /dev/null || true

    say "Decomp pins"
    if batch; then
        python3 tools/sources.py check --since "$base"
    else
        python3 tools/sources.py check
    fi

    say "Game versions' tables"
    python3 port/tools/versionmap/check_versions.py

    # The new-code rules on what the change adds; whole files only for a release to master.
    say "Port conventions"
    if [ -n "$base" ]; then
        python3 port/tools/conventions/check_conventions.py --since "$base" --touched --strict-touched --clang-format clang-format
    else
        python3 port/tools/conventions/check_conventions.py
    fi

    if [ "$event" = push ]; then
        say "C++ layout (report only)"
        python3 tools/cpp_style.py --report-only
    fi

    say "Repeated code"
    if [ "$event" = push ]; then
        python3 tools/dup_check.py --report-only
    elif [ -n "$base" ]; then
        python3 tools/dup_check.py --since "$base"
    else
        python3 tools/dup_check.py
    fi

    say "Crow's port parts match the game programs"
    python3 - "$(programs_json)" <<'PY'
import json, re, sys
programs = json.loads(sys.argv[1])
for file, key, wanted in ((".crow/port-linux.yaml", "PART", ["common", *programs]),):
    text = open(file, encoding="utf-8").read()
    listed = re.search(key + r": \[([^\]]*)\]", text).group(1).replace("\n", " ")
    parts = [part.strip() for part in listed.split(",")]
    if sorted(parts) != sorted(wanted):
        sys.exit(f"{file} lists {parts}, the programs need {wanted}")
PY

    say "Port layering"
    python3 port/tools/layering/layering.py

    say "Generated tables match games/*/game.json and the reports"
    python3 tools/openrac.py tables
    git diff --exit-code -- README.md baserom/README.md games/README.md docs/SOURCES.md

    say "Files the games share are still the same file"
    python3 tools/shared.py check

    games='["rac1", "rac2", "rac4", "rac5", "rac6"]'
    if batch; then
        games=$(python3 tools/ci_scope.py decomp-games --since "$base" | sed -n 's/^games=//p')
    fi
    if [[ $games == *'"rac1"'* ]]; then
        say "rac1/pal progress report is current with its source"
        (cd games/rac1/decomp && python3 tools/gen_progress_report.py --check)
    fi
    if [[ $games == *'"rac4"'* ]]; then
        say "rac4 progress reports are current with their source"
        # The tool prints the whole report table; the log keeps the rest.
        (cd games/rac4/decomp && for version in us pal; do
            python3 tools/progress.py --version "$version" --check | { grep -v '^|' || true; }
        done)
    fi
}

job_repo_tests() {
    need repository
    decomp_sources
    say "OpenRAC tools"
    python3 -m unittest discover -b -s tools -v
    say "PAL and NTSC rendering host-hook parity"
    python3 -m unittest discover -b -s port/tools/hostgen -p test_host_hook_parity.py -v
    say "Game versions' table tools"
    python3 -m unittest discover -b -s port/tools/versionmap -p test_parity.py -v
    python3 -m unittest discover -b -s port/tools/versionmap -p test_kbm_discs.py -v
    python3 -m unittest discover -b -s port/tools/hostgen -p test_release_carry_rac3.py -v
    say "Extractor (synthetic data only)"
    python3 -m unittest discover -b -s extractor -v
    say "Extractor on Python $python310_version"
    lock_cache
    if [ ! -x "$cache/python310/python/bin/python3" ]; then
        standalone_python "$cache/python310" "$python310_version" "$python310_sha256"
    fi
    unlock_cache
    "$cache/python310/python/bin/python3" -m unittest discover -b -s extractor
    say "Probe bake planning and water bake preparation (synthetic data only)"
    python3 -m unittest discover -b -s port/enhanced/tools/baker -v
    python3 -m unittest discover -b -s port/enhanced/tools/water -v
    say "Conventions and layering tools"
    python3 -m unittest discover -b -s port/tools/conventions -v
    python3 -m unittest discover -b -s port/tools/layering -v
    say "rac1/ntsc tools"
    (cd games/rac1/ntsc-decomp && python3 scripts/test_public_tools.py -v && python3 -m py_compile scripts/*.py)
    say "rac2 tools, layout and progress report"
    (cd games/rac2/decomp && python3 -m unittest discover -b -s tests -v && python3 tests/check_repository.py && python3 tools/progress.py --check)
    say "rac5 and rac6 tools and layout"
    (cd games/rac5/decomp && python3 -m unittest discover -b -s tests -v && python3 tools/check_repository.py)
    (cd games/rac6/decomp && python3 -m unittest discover -b -s tests -v && python3 tools/check_repository.py)
}

job_lint_launcher() {
    need launcher-or-pages
    if [ "$(scope_value launcher true)" = false ] && [ "$(scope_value pages true)" = false ]; then
        say "not needed: the change cannot affect the launcher"; exit 0
    fi
    decomp_sources
    setup_launcher rustfmt
    cd launcher
    say "Rust format"
    cargo fmt --all --check
    yarn install --immutable
    say "svelte-check, ESLint and Prettier"
    yarn typecheck
    yarn lint
    yarn format:check
}

# The launcher's Rust side (its tests also check actions.json against games/*/game.json). On
# Windows paths join with backslashes and files check out with CRLF.
job_launcher() {
    need launcher
    decomp_sources
    setup_launcher clippy
    keep_cargo_target launcher
    cd launcher
    say "Rust tests (the logic, and actions.json against the checkout)"
    cargo_cached test -p openrac-launcher-core
    say "Rust lints (the whole app)"
    yarn install --immutable
    yarn build
    cargo_cached clippy --workspace --all-targets -- -D warnings
}

# The launcher's pages, once: Vitest, then the Android layout in a headless Chromium.
job_pages() {
    need pages
    decomp_sources
    setup_launcher
    cd launcher
    yarn install --immutable
    say "Unit tests (Vitest)"
    yarn test
    say "A headless Chromium"
    export PLAYWRIGHT_BROWSERS_PATH=$cache/ms-playwright
    local try missing
    for try in 1 2 3; do
        timeout 180 yarn playwright-core install chromium-headless-shell && break
        [ "$try" = 3 ] && exit 1
        sleep $((try * 10))
    done
    # The cache may hold other versions too: every one is checked, the one in use among them.
    missing=$(find "$PLAYWRIGHT_BROWSERS_PATH" -type f \( -name chrome-headless-shell -o -name headless_shell \) \
        -exec ldd {} + | grep -c 'not found' || true)
    if [ "$missing" != 0 ]; then
        timeout 600 yarn playwright-core install-deps chromium-headless-shell
    fi
    say "Android pages"
    # A starved browser on a busy agent can miss a press: a failed check gets two more tries.
    yarn test:android --retry 2
}

# The image of program $1's disc on this agent (tools/ci_discs.py: <id>.iso in OPENRAC_DISCS or a
# discs folder beside the cache), checked whole once per copy; empty, with the reason in the log,
# when there is none or it is damaged. The disc is optional: everything works without one.
disc_image() {
    local dirs=() dir stamps=$cache/disc-checks
    for dir in "${disc_dirs[@]}"; do
        if command -v cygpath > /dev/null; then dir=$(cygpath -w "$dir"); fi
        dirs+=("$dir")
    done
    if command -v cygpath > /dev/null; then stamps=$(cygpath -w "$stamps"); fi
    "$(python_tools)" tools/ci_discs.py find "$1" --hash --stamps "$stamps" "${dirs[@]}" || true
}

# Runs "$@" (a part's build and tests) with the disc image $1 of $part. Nothing of it leaves the
# agent: its objects go to a ccache of their own, no remote cache, no tars. A failure here fails
# the step: the image was checked whole, so it is a bug that only the disc shows.
with_disc() {
    local image=$1 id
    shift
    id=$(echo "$part" | tr 'a-z-' 'A-Z_')
    say "Disc: $image"
    (
        export "OPENRAC_DISC_$id=$image" CCACHE_DIR=$cache/ccache-discs
        unset CCACHE_REMOTE_STORAGE
        mkdir -p "$CCACHE_DIR"
        [ -f "$CCACHE_DIR/ccache.conf" ] || echo "max_size = 10G" > "$CCACHE_DIR/ccache.conf"
        "$@"
    )
}

# The port with Clang and system SDL3, enhanced rendering compiled out, in parts: "common" builds
# all but the games' programs and runs every test without a game-* label; a program's part builds
# openrac-<id> and runs its game-<id> tests, from the program's disc when the agent has it
# (disc_image, with_disc), so the tests that need a disc run too.
job_port_linux() {
    local image="" id
    [ -n "$part" ] || { echo "usage: ci.sh port-linux PART" >&2; exit 2; }
    need port-part
    decomp_sources
    setup_ccache 1G
    setup_mesa_cache
    [ "$part" = common ] || image=$(disc_image "$part")
    id=$(echo "$part" | tr 'a-z-' 'A-Z_')
    if [ -n "$image" ]; then
        with_disc "$image" port_linux_part "-DOPENRAC_${id}_RETAIL_IMAGE=$image"
        return
    fi
    export OPENRAC_HOSTGEN_NO_DISC=1
    restore_dependency_sources release
    # shellcheck disable=SC2119 # without a disc: no extra CMake arguments
    port_linux_part
    save_dependency_sources
}

# The port's part $part: "common" or one game program. Extra arguments go to CMake's configure.
# shellcheck disable=SC2120 # with_disc passes the disc's
port_linux_part() {
    export OPENRAC_BUILD_JOBS=all
    if [ "$part" = common ]; then
        say "hostgen and build cache regressions"
        # Most of hostgen's tests wait for Clang: one at a time they take minutes.
        python3 tools/parallel_unittest.py -s port/tools/hostgen
        python3 -m unittest discover -b -s tools -p test_ci_cache.py -v
        python3 -m unittest discover -b -s tools -p test_hostgen_cache.py -v
    fi
    say "Build"
    (cd port && cmake --preset release -DOPENRAC_ENHANCED_RENDERING=OFF -DOPENRAC_PROBE_BAKER=OFF \
        -DOPENRAC_BAKE_LZ4=OFF -DOPENRAC_PORT_GAMES_IN_ALL=OFF "$@")
    if [ "$part" = common ]; then
        (cd port && logged port cmake --build --preset release)
        say "Verify compatibility build configuration"
        (cd port && PORT_PROGRAMS=$(programs_json) python3 - <<'PY'
import json, os, pathlib, subprocess
cache = pathlib.Path('build/release/CMakeCache.txt').read_text().splitlines()
assert 'OPENRAC_ENHANCED_RENDERING:BOOL=OFF' in cache
assert 'OPENRAC_PROBE_BAKER:BOOL=OFF' in cache
tests = json.loads(subprocess.check_output(['ctest', '--preset', 'release', '--show-only=json-v1']))['tests']
names = {test['name'] for test in tests}
enhanced = {'gtao_vulkan', 'probe_gpu_vulkan', 'early_lighting_vulkan', 'hero_shadow_vulkan',
            'sun_shadow_vulkan', 'shadow_scroll_vulkan', 'fsr3_frame', 'probe_bake'}
assert not names & enhanced, names & enhanced
# Every game label is a part's: no test is left out of every part.
programs = set(json.loads(os.environ['PORT_PROGRAMS']))
for test in tests:
    labels = [label for prop in test.get('properties', []) if prop['name'] == 'LABELS'
              for label in prop['value'] if label.startswith('game-')]
    assert len(labels) <= 1, (test['name'], labels)
    assert all(label[len('game-'):] in programs for label in labels), (test['name'], labels)
PY
        )
        say "Tests"
        (cd port && SDL_VIDEO_DRIVER=offscreen ctest --preset release --parallel 2 --stop-on-failure -LE '^game-')
    else
        (cd port && logged port cmake --build --preset release --target "openrac-$part")
        say "Tests"
        (cd port && SDL_VIDEO_DRIVER=offscreen ctest --preset release --parallel 2 --stop-on-failure --no-tests=error -L "^game-$part\$")
    fi
    ccache_report
    build_warnings --fail
}

# Enhanced Vulkan and the Embree baker: the build, then the tests without Vulkan and all Vulkan
# tests on Mesa's software renderer (tools/ci_port_tests.py).
job_enhanced() {
    need enhanced
    decomp_sources
    setup_ccache 1G
    setup_mesa_cache
    export OPENRAC_BUILD_JOBS=all
    say "Embree, as the dev builds build it (tools/build_port.py)"
    # Its options pin the instruction sets, so the baker's results do not change with the agent's
    # CPU (a packaged Embree picks AVX-512 where it can).
    python3 - "$out/embree-dir" <<'PY'
import os, pathlib, sys
sys.path.insert(0, "tools")
import build_port
found = build_port.build_embree("cmake", dict(os.environ), ("clang", "clang++", "ninja"), {})
pathlib.Path(sys.argv[1]).write_text(str(found))
PY
    local embree
    embree=$(cat "$out/embree-dir")
    say "Build enhanced lighting and baker"
    restore_dependency_sources enhanced
    (cd port && cmake --preset enhanced -DOPENRAC_PORT_GAMES=OFF -DOPENRAC_PROBE_BAKER=ON -Dembree_DIR="$embree" \
        -DOPENRAC_LIGHT_AUTHORING=ON -DOPENRAC_RENDER_EQUIVALENCE_FOUR_SHARDS=ON \
        -DOPENRAC_VULKAN_TEST_SEED_CACHE=ON && logged enhanced cmake --build --preset enhanced)
    save_dependency_sources
    say "The tests"
    export SDL_VIDEO_DRIVER=x11 LIBGL_ALWAYS_SOFTWARE=1 GALLIVM_PERF=nopt
    python3 tools/ci_port_tests.py port/build/enhanced plan
    # Both groups, even after the first fails, so that one run shows every failure.
    local failed="" group
    virtual_screen
    mesa_gles
    for group in host vulkan; do
        say "$group"
        python3 tools/ci_port_tests.py port/build/enhanced "$group" || failed="$failed $group"
    done
    ccache_report
    build_warnings --fail || failed="$failed warnings"
    [ -z "$failed" ] || {
        # What the virtual screen said, in case a test could not reach it.
        [ ! -s "$out/xvfb.log" ] || { echo "Xvfb's log:" >&2; tail -n 50 "$out/xvfb.log" >&2; }
        echo "failed test groups:$failed" >&2
        exit 1
    }
}

# The port on Windows, as the launcher builds it (tools/build_port.py: Visual Studio's C++
# libraries and the Windows SDK, Clang, Ninja), in parts: rac1-pal with the runtime and
# diagnostic tests and hostgen's, and each of Up Your Arsenal's programs with its game tests.
# The VM image carries the tools; Clang must be the pinned version.
job_port_windows() {
    local tars image=""
    [ -n "$part" ] || { echo "usage: ci.sh port-windows PART" >&2; exit 2; }
    need windows-part
    local clang_version
    clang_version=$("${OPENRAC_CLANG:-clang}" --version | sed -n 's/.*clang version \([0-9.]*\).*/\1/p' | head -1)
    if [ "$clang_version" != "$llvm_windows_version" ]; then
        echo "Clang $clang_version from pixi; the port's Windows build pins $llvm_windows_version (pixi.toml)" >&2
        exit 1
    fi
    decomp_sources
    setup_ccache 2G
    export OPENRAC_BUILD_JOBS=all
    remote_cache
    # From the disc when the agent has it, as port-linux; it never mixes with the cached tars.
    image=$(disc_image "$part")
    if [ -n "$image" ]; then
        with_disc "$image" windows_part --disc "$image"
        return
    fi
    export OPENRAC_HOSTGEN_NO_DISC=1
    # The sources, CMake's configure results and hostgen's output from the host, when it keeps
    # them (tools/tar_cache.py). A miss or an error only means a longer build.
    tars=$(tar_cache_url)
    if [ -n "$tars" ]; then
        say "Build preparation from $tars"
        python tools/tar_cache.py restore "$tars" "$part" > "$out/tar-cache.txt" || true
        cat "$out/tar-cache.txt"
        if grep -q '^sources=hit' "$out/tar-cache.txt"; then export OPENRAC_CI_DEPENDENCY_SOURCES=1; fi
    fi
    # shellcheck disable=SC2119 # without a disc
    windows_part
    # Only after a passing build and tests, and never from a pull request's code.
    if [ -n "$tars" ] && [ "$event" != pull_request ]; then
        python tools/tar_cache.py save || true
    fi
}

# port-windows' part $part; extra arguments go to tools/build_port.py (--disc IMAGE).
# shellcheck disable=SC2120 # with_disc passes the disc's
windows_part() {
    if [ "$part" = rac1-pal ]; then
        say "Build openrac-rac1-pal and the runtime and diagnostic tests"
        logged port python tools/build_port.py rac1-pal --no-install-deps "$@" --target runtime_test --target log_test --target crash_symbols_test \
            --target breadcrumbs_test --target breadcrumbs_no_alloc_test --target render_worker_test
        say "Windows build environment tests"
        python -m unittest discover -b -s tools -p test_build_port.py -v
        say "The runtime and Windows diagnostic tests"
        ctest --test-dir port/build/release -R "^(runtime|log|crash_symbols|crash_symbols_local|breadcrumbs|breadcrumbs_no_alloc|render_worker)$" --output-on-failure
        say "hostgen's tests"
        python -m unittest discover -b -s port/tools/hostgen -v
    else
        say "Build openrac-$part"
        logged port python tools/build_port.py "$part" --no-install-deps "$@"
        say "The game's tests"
        SDL_VIDEO_DRIVER=offscreen ctest --test-dir port/build/release --output-on-failure --no-tests=error -L "^game-$part\$"
    fi
    ccache_report
    build_warnings --fail
}

# --- the mod SDK (sdk.yml) ---

# Whether this run publishes the SDK, and its version, in .crow-out/sdk.env: a tag sdk-vX.Y.Z
# publishes that version; a push to master, a launcher-v tag or a manual run with
# SDK_RELEASE=true publishes what sdk/tools/bump_api.py gives, when the SDK changed.
sdk_version() {
    local version release=false stable="" repo=${CI_REPO:-}
    # Forgejo may give the name in another case (OpenRAC/openrac).
    repo=${repo,,}
    # The clone's own tags (the clone step fetches them): later steps have no forge sign-in.
    export OPENRAC_SDK_OFFLINE=1
    if [[ ${CI_COMMIT_TAG:-} == sdk-v* ]]; then
        version=${CI_COMMIT_TAG#sdk-v}
        release=true
    else
        [[ ${CI_COMMIT_TAG:-} == launcher-v* ]] && stable=--stable
        version=$(python3 sdk/tools/bump_api.py --release-version $stable)
        if [ "$repo" = openrac/openrac ] && [ -n "$version" ] && {
            { [ "$event" = push ] && [ "$branch" = master ]; } || [ -n "$stable" ] \
                || { [ "$event" = manual ] && [ "${SDK_RELEASE:-false}" = true ]; }; }; then
            release=true
        fi
    fi
    {
        echo "version=$version"
        echo "release=$release"
    } > "$out/sdk.env"
    say "SDK ${version:-(unchanged)}, publish: $release"
}

# Stop here, green, when a merge queue batch does not touch the SDK (ci_scope.py, SDK_READS). Other
# runs always check it: the workflows have no path filters, as Forgejo's push event lists only a
# push's newest commits.
need_sdk() {
    batch || return 0
    scope
    [ "$(scope_value sdk true)" = true ] || { say "not needed: the change does not touch the SDK"; exit 0; }
}

# The SDK's checks and its archive in dist/.
job_sdk_archive() {
    need_sdk
    # gen_api_lock.py reads the SDK headers through Clang.
    decomp_sources
    say "Test the SDK's tools"
    python3 -m unittest discover -b -s sdk/tools
    say "The API reference is what the sources give"
    python3 sdk/tools/gen_reference.py --check
    say "The SDK's version is the one the last release gives (bump_api.py)"
    # The clone's own tags, as in sdk_version.
    OPENRAC_SDK_OFFLINE=1 python3 sdk/tools/bump_api.py --check
    say "The ABI only grows (sdk/api locks)"
    python3 sdk/tools/gen_api_lock.py --check
    if batch; then
        say "The ABI only grows, against develop"
        python3 sdk/tools/gen_api_lock.py --check --against "$(push_base)"
    fi
    sdk_version
    local version
    version=$(sed -n 's/^version=//p' "$out/sdk.env")
    python3 sdk/tools/package_sdk.py -o dist ${version:+--version "$version"}
}

# The template and the examples built against the archive, away from the checkout, on one
# system: linux_x86_64, macos_arm64, windows_x86_64 or android_arm64.
job_sdk_build() {
    [ -n "$part" ] || { echo "usage: ci.sh sdk-build SYSTEM" >&2; exit 2; }
    need_sdk
    local toolchain=() sdk build mod src
    if [ "$part" = android_arm64 ]; then
        setup_android_sdk
        toolchain=("-DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake"
                   -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28)
    fi
    job_sdk_archive_quiet
    build=$out/sdk-build
    rm -rf "$build" && mkdir -p "$build/sdk"
    # Python's unzip: Git for Windows has none.
    python3 -m zipfile -e "$root"/dist/openrac-mod-sdk-*.zip "$build/sdk"
    sdk=$(ls -d "$build"/sdk/openrac-mod-sdk-*)
    if [ "$part" = windows_x86_64 ]; then
        msvc_environment
    fi
    say "Build the template and the examples"
    for mod in template examples/frame-counter examples/vendor-prompt; do
        src=$build/$(basename "$mod")
        cp -r "$sdk/$mod" "$src"
        cmake -S "$src" -B "$src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DOpenRACMod_DIR="$sdk/cmake" "${toolchain[@]}"
        cmake --build "$src/build"
        "$(python_tools)" "$sdk/tools/package_mod.py" -o "$build/dist" "$src"/build/package/*
    done
    if [ "$part" != android_arm64 ]; then
        say "Test the C++ layer"
        cmake -S "$sdk/tests" -B "$build/sdk-tests" -G Ninja -DCMAKE_BUILD_TYPE=Release
        cmake --build "$build/sdk-tests"
        ctest --test-dir "$build/sdk-tests" --output-on-failure
    fi
    say "Package the script template"
    "$(python_tools)" "$sdk/tools/package_mod.py" --check "$sdk/template-script"
    "$(python_tools)" "$sdk/tools/package_mod.py" -o "$build/dist" "$sdk/template-script"
    ls "$build/dist"
}

# The archive alone (no checks), for the build jobs: each workflow makes its own, since Crow
# passes no files between workflows.
job_sdk_archive_quiet() {
    decomp_sources
    sdk_version
    local version
    version=$(sed -n 's/^version=//p' "$out/sdk.env")
    "$(python_tools)" sdk/tools/package_sdk.py -o dist ${version:+--version "$version"}
}

# Visual Studio's compiler environment (vcvars64) into this shell.
msvc_environment() {
    local vs line path
    vs=$("/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" -latest -property installationPath | tr -d '\r')
    while IFS= read -r line; do
        line=${line%$'\r'}
        case $line in
            PATH=* | Path=*)
                path=$(cygpath -p "${line#*=}")
                export PATH="$path:$PATH"
                ;;
            *=*) export "${line%%=*}=${line#*=}" 2> /dev/null || true ;;
        esac
    done < <(cmd //c "\"$vs\\VC\\Auxiliary\\Build\\vcvars64.bat\" > nul && set")
}

# Publish the archive on its release sdk-vX.Y.Z on GitHub. A published release is never changed:
# a run that finds it published (its own tag push starts one) has nothing to do.
job_sdk_release() {
    : "${FORGEJO_REPO_TOKEN:?the secret forgejo_repo_token is missing}"
    job_sdk_archive_quiet
    [ "$(sed -n 's/^release=//p' "$out/sdk.env")" = true ] || { say "nothing to publish"; exit 0; }
    local version interface sha kind header=sdk/include/openrac/openrac_mod.h tag state
    version=$(sed -n 's/^version=//p' "$out/sdk.env")
    tag=sdk-v$version
    interface="$(sed -n 's/^#define OPENRAC_MOD_API_MAJOR \([0-9]*\)$/\1/p' $header).$(sed -n 's/^#define OPENRAC_MOD_API_MINOR \([0-9]*\)$/\1/p' $header)"
    [ -f "dist/openrac-mod-sdk-$version.zip" ] || { echo "no dist/openrac-mod-sdk-$version.zip" >&2; exit 1; }
    sha=$(cut -d' ' -f1 dist/*.sha256)
    if [ "${version##*.}" = 0 ]; then
        kind="A stable release: mods built for interface $interface load in the stable launcher made with it, and every newer one."
    else
        kind="A dev release: mods built for interface $interface load in every OpenRAC with it or newer (the Development channel has it now)."
    fi
    state=$(gh_release state "$tag")
    if [ "$state" = published ]; then
        say "$tag is published already: nothing to do"; exit 0
    fi
    printf '%s\n' "The OpenRAC mod SDK $version, for the mod interface $interface (docs/port/MODS.md). $kind SHA-256 of the archive: $sha" \
        > "$out/sdk-notes.md"
    gh_release draft "$tag" --title "Mod SDK $version" --notes-file "$out/sdk-notes.md"
    gh_release upload "$tag" dist/*
    tag_both "$tag" "$(git rev-parse HEAD)"
    gh_release publish "$tag" --title "Mod SDK $version" --notes-file "$out/sdk-notes.md"
    say "published $tag: https://github.com/OpenRAC/OpenRAC/releases/tag/$tag"
}

# MoltenVK on macOS: the presentation test copies frames and presents a window through it.
job_macos_vulkan() {
    local lib result=0
    lib=$CONDA_PREFIX/lib/libMoltenVK.dylib
    [ -f "$lib" ] || { echo "pixi's environment has no MoltenVK (pixi.toml)" >&2; exit 1; }
    xcodebuild -version
    (cd port && cmake --preset release -DOPENRAC_PORT_GAMES=OFF && cmake --build --preset release --target vulkan_present_test)
    export OPENRAC_GL_API=vulkan OPENRAC_VULKAN_PIPELINE_CACHE=0 OPENRAC_VULKAN_LIBRARY=$lib
    present() {
        local log=$out/$1.log
        shift
        port/build/release/vulkan_present_test "$@" 2>&1 | tee "$log" || return
        grep -Fq "vulkan: $OPENRAC_VULKAN_LIBRARY" "$log"
    }
    present vulkan_present || result=1
    present vulkan_present_swapchain --swapchain || result=1
    return "$result"
}

# --- releases (.crow/README.md, launcher/docs/RELEASING.md) ---

forge() { python3 tools/forge.py "$@"; }

forge_repo() { echo "${CI_FORGE_URL:-https://git.openrac.dev}/${CI_REPO:-OpenRAC/OpenRAC}.git"; }

# develop merged into master's history (-s ours: develop's tree as it is) on release/dev, and the
# pull request to master. Its push starts the release builds, the checks and release-publish.
job_dev_release() {
    if [ "${TEST_RELEASE:-false}" = true ] && [ "$branch" != develop ]; then
        job_test_release
        return
    fi
    [ "$branch" = develop ] || { echo "start a dev release on develop" >&2; exit 1; }
    : "${FORGEJO_REPO_TOKEN:?the secret forgejo_repo_token is missing}"
    local repo count number title
    repo=$(forge_repo)
    forge git fetch -q --unshallow --no-tags "$repo" \
        +refs/heads/develop:refs/remotes/release/develop +refs/heads/master:refs/remotes/release/master \
        '+refs/tags/sdk-v*:refs/tags/sdk-v*'
    count=$(git rev-list --count --first-parent release/master..release/develop)
    if [ "$count" = 0 ]; then
        say "develop has nothing master lacks: no dev release"
        exit 0
    fi
    say "The SDK's version is right"
    # The sdk-v tags fetched above: git alone has no sign-in to list them on the private repo.
    OPENRAC_SDK_OFFLINE=1 python3 sdk/tools/bump_api.py --check
    git checkout -q -B release/dev release/develop
    git -c user.name="OpenRAC CI" -c user.email="ci@openrac.dev" \
        merge -q -s ours --no-edit -m "chore(release): develop for master" release/master
    python3 - "$count" > "$out/body.md" <<'PY'
import re, subprocess, sys
subjects = subprocess.check_output(
    ["git", "log", "--first-parent", "--format=%s", "release/master..release/develop"], text=True).splitlines()
groups = {"New": [], "Fixes": [], "Performance": [], "Other": []}
kinds = {"feat": "New", "fix": "Fixes", "perf": "Performance"}
for subject in subjects:
    kind = re.match(r"(\w+)(\([^)]*\))?!?:", subject)
    groups[kinds.get(kind.group(1) if kind else "", "Other")].append(subject)
head = subprocess.check_output(["git", "rev-parse", "--short", "release/develop"], text=True).strip()
print("> [!WARNING]\n> # Do not merge by hand\n"
      "> **The push builds every system and runs every check. `release-publish` then publishes "
      "the launcher on the Development channel and merges this.**\n")
print(f"Develop at {head}: {sys.argv[1]} changes since master.\n")
for title, items in groups.items():
    if items:
        print(f"## {title}\n")
        print("\n".join(f"- {item}" for item in items) + "\n")
PY
    cat "$out/body.md"
    forge git push -q --force "$repo" HEAD:refs/heads/release/dev
    title="chore(release): dev build $(date -u +%Y-%m-%d)"
    number=$(forge pr-open release/dev master "$title" --body "$(cat "$out/body.md")")
    say "release pull request #$number: $(dirname "$repo")/$(basename "$repo" .git)/pulls/$number"
}

# The mod SDK's releases are still on GitHub (job_sdk_release); the launcher's are on Forgejo.
# A test release (dev-release with TEST_RELEASE=true on another branch): this commit goes to
# release/test, whose push builds every system and publishes to launcher-dev-test, as release/dev
# does for a dev release, without a pull request or checks.
job_test_release() {
    : "${FORGEJO_REPO_TOKEN:?the secret forgejo_repo_token is missing}"
    forge git push -q --force "$(forge_repo)" HEAD:refs/heads/release/test
    say "release/test is now $branch ($(git rev-parse --short HEAD)): its pipeline builds and publishes"
}

gh_release() { python3 tools/github_release.py "$@"; }
release() { python3 tools/forge_release.py "$@"; }

# The installers on the draft TAG, each signed, and the update signatures beside them in DIR:
# what updater_manifest.py reads. A release without one system would leave its players behind.
fetch_signatures() {
    local tag=$1 dir=$2 pattern have sigs
    release assets "$tag" > "$out/assets.txt"
    rm -rf "$dir" && mkdir -p "$dir"
    # The updater's file of each system, and the .sig it is checked with (the .deb and .dmg are
    # installed by hand and have none).
    for pattern in '*setup.exe' '*.msi' '*.AppImage' '*.app.tar.gz' '*.apk' '*.deb' '*.dmg'; do
        # An "if", not "[[ ]] &&": a loop whose last test failed fails, and pipefail stopped the job.
        have=
        while IFS= read -r f; do
            # shellcheck disable=SC2053
            if [[ $f == $pattern ]]; then have=$f; break; fi
        done < "$out/assets.txt"
        [ -n "$have" ] || { echo "$tag has no $pattern: nothing published" >&2; exit 1; }
        [[ $pattern == *.dmg || $pattern == *.deb ]] || grep -qxF "$have.sig" "$out/assets.txt" \
            || { echo "$have is not signed: nothing published" >&2; exit 1; }
    done
    mapfile -t sigs < <(grep '\.sig$' "$out/assets.txt")
    release files "$tag" "$dir" "${sigs[@]}"
}

# TAG on SHA on Forgejo, then on GitHub: the push mirror brings it (and deletes any tag Forgejo
# lacks, so GitHub never gets one first). A tag already on another commit stops the release.
tag_both() {
    local tag=$1 sha=$2 repo there
    repo=$(forge_repo)
    there=$(forge git ls-remote "$repo" "refs/tags/$tag" | cut -f1)
    if [ -z "$there" ]; then
        forge git push -q "$repo" "$sha:refs/tags/$tag"
    elif [ "$there" != "$sha" ]; then
        echo "$tag is on $there already, not on $sha" >&2; exit 1
    fi
    forge mirror-sync
    gh_release wait-tag "$tag" "$sha"
}

# The version in latest.json FILE.
manifest_version() {
    python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["version"])' "$1"
}

# The systems every dev release has (dev-build-*.yaml); release-publish wants all of them.
dev_systems=android,linux,macos,windows

# Where the launcher's releases are (forge_release.py, updater_manifest.py).
releases_url=https://git.openrac.dev/OpenRAC/OpenRAC/releases

# After every release build and check of a release/dev push: the staging draft launcher-staging
# holds every system's files of this commit, signed (dev-build.sh upload). It gets its latest.json
# and becomes the version's release launcher-dev-X.Y.Z-dev.N; the channel launcher-dev-develop
# then names it (forge_release.py channel), the channel's old versions go but the newest two
# (prune), and the release pull request is merged. A run again after a failure picks up where it
# stopped. A release/test push (job_test_release) does the same for launcher-dev-test, without a
# pull request.
job_release_publish() {
    : "${FORGEJO_REPO_TOKEN:?the secret forgejo_repo_token is missing}"
    local repo channel sha=${CI_COMMIT_SHA:-} number='' version tag staging live='' live_number rc branch
    local dir=$out/release
    repo=$(forge_repo)
    sha=${sha:-$(git rev-parse HEAD)}
    branch=${CI_COMMIT_BRANCH:-release/dev}
    if [ "$branch" != release/dev ]; then
        [ "$branch" = release/test ] || { echo "release-publish runs on release/dev or release/test" >&2; exit 1; }
    else
        # The pull request still waits on this very commit.
        if [ "$(forge git ls-remote "$repo" refs/heads/release/dev | cut -f1)" != "$sha" ]; then
            say "release/dev moved on: nothing published"; exit 0
        fi
        number=$(forge pr-find release/dev master)
        [ -n "$number" ] || { say "no open release pull request: nothing published"; exit 0; }
    fi

    CI_COMMIT_BRANCH=$branch bash .crow/scripts/dev-build.sh version linux > /dev/null
    # shellcheck source=/dev/null
    . "$out/env.sh"
    staging=$OPENRAC_STAGING_TAG
    channel=$OPENRAC_CHANNEL

    # Never an older build over a newer one (a wrong clock, an old commit).
    rc=0
    release file "$channel" latest.json "$out/live.json" || rc=$?
    [ "$rc" = 0 ] || [ "$rc" = 3 ] || exit "$rc"
    if [ "$rc" = 0 ]; then
        live=$(manifest_version "$out/live.json")
        live_number=${live##*-dev.}
        if [[ $live_number =~ ^[0-9]+$ ]] && [ "$live_number" -gt "$OPENRAC_DEV_NUMBER" ]; then
            echo "the channel has $live, newer than this build: nothing published" >&2; exit 1
        fi
    fi

    # The version's release, when a run before this one published it already.
    tag=$(release list "launcher-dev-*-dev.$OPENRAC_DEV_NUMBER" | awk '$2 == "published" { print $1; exit }')
    if [ -z "$tag" ]; then
        # The builds' version: the version base may have moved on since they ran (a stable
        # release meanwhile), the number not.
        version=$(release staged "$staging" "$sha" --systems "$dev_systems")
        [ "${version##*-dev.}" = "$OPENRAC_DEV_NUMBER" ] \
            || { echo "$staging holds build ${version##*-dev.}, not $OPENRAC_DEV_NUMBER" >&2; exit 1; }
        tag=launcher-dev-$version
        say "version $version"
        fetch_signatures "$staging" "$dir"
        python3 tools/updater_manifest.py "$dir" --tag "$tag" --version "$version" --commit "$OPENRAC_DEV_COMMIT" \
            --notes "Built from the dev release at $sha." --output "$out/latest.json"
        release upload "$staging" "$out/latest.json"
        release promote "$staging" "$tag" "$sha" "$channel" --systems "$dev_systems"
    fi
    version=${tag#launcher-dev-}
    release channel "$channel" "$tag" --title "v$version (${branch#release/})"
    # Old versions: a failure here leaves them for the next release, never stops this one.
    release prune "$channel" || say "old versions of $channel were left (see above)"
    if [ -n "$number" ]; then
        forge pr-merge "$number"
        say "merged #$number"
    fi
    say "published $version on $channel: $releases_url/tag/$tag"
}

# A stable version's checks: X.Y.Z, newer than the last launcher-v tag, no skipped version
# unless ALLOW_SKIP=true. Prints the previous release's tag (empty for the first). The version's own
# tag is left out: a run again after a failure may have pushed it.
stable_checks() {
    local repo skip=()
    repo=$(forge_repo)
    forge git fetch -q --unshallow --tags "$repo" 2> /dev/null || forge git fetch -q --tags "$repo"
    git tag -d "launcher-v$STABLE_VERSION" > /dev/null 2>&1 || true
    [ "${ALLOW_SKIP:-false}" != true ] || skip=(--allow-skip)
    python3 tools/stable_release.py check "$STABLE_VERSION" "${skip[@]}"
}

# A stable release (stable-release.yaml): after the four stable builds (dev-build-* with
# STABLE_VERSION) filled the draft launcher-vX.Y.Z, its latest.json and notes, the tag on the dev
# release's commit, the release published, then the channel launcher-stable names it and its old
# versions go but the newest two. Nothing is committed and no version is bumped by hand.
# DRY_RUN=true stops at the draft.
job_stable_release() {
    : "${FORGEJO_REPO_TOKEN:?the secret forgejo_repo_token is missing}"
    local version=${STABLE_VERSION:?} tag state sha previous number dev word dir=$out/stable
    tag=launcher-v$version
    state=$(release state "$tag")
    if [ "$state" != published ]; then
        [ "$state" = draft ] || { echo "there is no draft $tag: did every build upload?" >&2; exit 1; }
        # The dev release the builds took (dev-build.sh upload).
        read -r word sha dev < <(release notes "$tag" | head -1) || true
        [[ ${word:-} == source && -n ${dev:-} ]] || { echo "the draft $tag does not say its dev release" >&2; exit 1; }
        previous=$(stable_checks)
        number=${dev##*-dev.}
        say "stable $version: the games of $dev at $sha, after ${previous:-no release}"

        fetch_signatures "$tag" "$dir"
        python3 tools/updater_manifest.py "$dir" --tag "$tag" --version "$version" --output "$out/latest.json"
        python3 tools/stable_release.py notes "$version" "$sha" "$previous" "$number" --output "$out/notes.md"
        release upload "$tag" "$out/latest.json"
        if [ "${DRY_RUN:-false}" = true ]; then
            say "dry run: the draft $tag is ready, nothing published"; exit 0
        fi
        # A release made meanwhile wins: never publish an older version after a newer one.
        stable_checks > /dev/null
        release tag "$tag" "$sha"
        release publish "$tag" --channel launcher-stable --title "v$version" --notes-file "$out/notes.md"
    fi
    release channel launcher-stable "$tag" --title "v$version"
    release prune launcher-stable || say "old versions of launcher-stable were left (see above)"
    say "released $tag: $releases_url/tag/$tag"
}

say "$job${part:+ $part}"
if ! declare -F "job_${job//-/_}" > /dev/null && [ "$job" != scope ]; then
    echo "unknown job: $job" >&2
    exit 2
fi
# Every tool from pixi first (a run that has them skips the install); the rest uses them. The
# release jobs build nothing: a small environment (pixi.toml, feature publish).
case $job in
    release-publish | stable-release) export OPENRAC_PIXI_ENV=publish ;;
esac
setup_tools

case $job in
    lint-repo) job_lint_repo ;;
    repo-tests) job_repo_tests ;;
    lint-launcher) job_lint_launcher ;;
    launcher) job_launcher ;;
    pages) job_pages ;;
    port-linux) job_port_linux ;;
    enhanced) job_enhanced ;;
    port-windows) job_port_windows ;;
    sdk-archive) job_sdk_archive ;;
    sdk-build) job_sdk_build ;;
    sdk-release) job_sdk_release ;;
    macos-vulkan) job_macos_vulkan ;;
    dev-release) job_dev_release ;;
    release-publish) job_release_publish ;;
    stable-release) job_stable_release ;;
    # What a run would check, for trying the rules by hand.
    scope) scope && cat "$out/scope.txt" ;;
    *)
        echo "unknown job: $job" >&2
        exit 2
        ;;
esac
