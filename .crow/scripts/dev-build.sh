#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# The steps of a dev build on Crow CI (.crow/dev-build-*.yaml): the launcher's installer for one
# system, then uploaded to a draft release on Forgejo (tools/forge_release.py). Each Crow step is
# a new shell, so what one step learns goes to .crow-out/env.sh and the next step reads it back.
#
#   .crow/scripts/dev-build.sh COMMAND SYSTEM
#
# SYSTEM is linux, windows, macos or android. COMMAND, in the order a workflow runs
# them:
#   setup      every tool and library, from pixi.toml at pixi.lock's versions (lib.sh, setup_pixi),
#              into an environment of this checkout that the other steps use (.crow-out/env.sh)
#   version    the build's version and number (see "The build number" below)
#   sources    the games' decomps at their pins, with OpenRAC's patches
#   game       the games and their copy in the launcher's resources (on Android, its project)
#   installer  the installers around them, signed when the keys are in the environment
#   upload     the installers (and the games' archive) to a draft release
#   warnings   the compiler warnings game and installer saw in OpenRAC's own files; fails on one
#
# With STABLE_VERSION=X.Y.Z it builds a stable release instead (.crow/stable-release.yaml): the
# launcher of the last dev release's commit, around the very games that dev release built
# (openrac-games-SYSTEM.tar.zst on its release, tools/release_copy.py), with version X.Y.Z. Nothing is
# committed: the version goes into this checkout only (tools/launcher_version.py).
# ls | head picks the first match of a glob; the names it reads have no newlines.
# shellcheck disable=SC2012
set -euo pipefail

command=${1:?usage: dev-build.sh COMMAND SYSTEM}
system=${2:?usage: dev-build.sh COMMAND SYSTEM}
# shellcheck source=.crow/scripts/lib.sh
. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

# The discs the games' manifests ship on this system (games/*/game.json "ship", do_game), and the
# games among them whose part the player's computer builds from the disc (tools/asm_part.py parts).
games=""
parts=""
copy=launcher/src-tauri/resources/openrac
stable=${STABLE_VERSION:-}
dev_channel=launcher-dev-develop
forge_url=${CI_FORGE_URL:-https://git.openrac.dev}
forge_repo=${CI_REPO:-OpenRAC/OpenRAC}
releases_url=https://git.openrac.dev/OpenRAC/OpenRAC/releases

case $system in
    windows)
        python_target=x86_64-pc-windows-msvc
        python_sha256=11ed9f8a6ac64fb1b5a55e40e305a6744a3f77a70863c8f8197a6e4349abc64a
        zig_file="zig-x86_64-windows.zip"
        zig_sha256=554f5378228923ffd558eac35e21af020c73789d87afeabf4bfd16f2e6feed2c
        tauri_args=(build)
        ;;
    linux)
        python_target=x86_64-unknown-linux-gnu
        python_sha256=ffa8f85f1b56e88b687f08d743d817015524b86a9365fd921243132b80f1a36d
        zig_file="zig-x86_64-linux.tar.xz"
        zig_sha256=24aeeec8af16c381934a6cd7d95c807a8cb2cf7df9fa40d359aa884195c4716c
        tauri_args=(build --bundles "deb,rpm,appimage")
        ;;
    macos)
        python_target=aarch64-apple-darwin
        python_sha256=233f8e15255b3e1d1fd47ea5dd5230dfed803f371138e896e54d98c60ae19f6f
        zig_file="zig-aarch64-macos.tar.xz"
        zig_sha256=39f3dc5e79c22088ce878edc821dedb4ca5a1cd9f5ef915e9b3cc3053e8faefa
        # The dmg comes from make_dmg, not from Tauri.
        tauri_args=(build --target universal-apple-darwin --bundles app)
        ;;
    android)
        # The host's Python, for the tools; the APK carries Chaquopy's (tools/build_android.py).
        python_target=x86_64-unknown-linux-gnu
        python_sha256=ffa8f85f1b56e88b687f08d743d817015524b86a9365fd921243132b80f1a36d
        tauri_args=(android build --apk --target aarch64 --debug)
        ;;
    *)
        echo "unknown system: $system" >&2
        exit 2
        ;;
esac

# Every tool and library from pixi.toml at pixi.lock's versions (lib.sh, setup_pixi), on every
# system and backend; macOS and Windows also get the system compiler no package carries.
do_setup() {
    setup_system_compiler
    # Install curl with WebKit before pixi can pull a newer libnghttp2 from live mirrors.
    if [ "$system" = linux ]; then system_webkit; fi
    setup_pixi
    setup_corepack
    case $system in
        linux)
            # CMake reads these when it first configures: libc++ and the compiler's runtime built
            # into the game, from pixi's Clang (its own sysroot: glibc 2.28).
            remember CXXFLAGS "$CXXFLAGS -stdlib=libc++"
            remember LDFLAGS "$LDFLAGS -stdlib=libc++ -static-libstdc++ -static-libgcc -l:libc++abi.a"
            # The AppImage tools run without FUSE inside a container.
            remember APPIMAGE_EXTRACT_AND_RUN 1
            ;;
        android)
            setup_android_sdk
            ;;
    esac
}

# The launcher's window libraries from Ubuntu, not from pixi: Tauri's AppImage packs WebKit's
# helper programs only from the system's folders, and pixi's WebKit names its helpers at the CI
# path, so the AppImage aborted on start everywhere. A fixed snapshot of the image's release.
system_webkit() {
    local log=$out/system-webkit.log list=$out/system-webkit.list codename apt
    codename=$(. /etc/os-release && echo "$VERSION_CODENAME")
    if [ "$(id -u)" != 0 ] || ! command -v apt-get > /dev/null; then
        echo "the launcher's WebKitGTK needs the job's Ubuntu container (root and apt-get)" >&2
        exit 1
    fi
    # The bare image needs a trust store to reach the HTTPS snapshot. Leave curl and
    # its libraries to the snapshot so the runtime and development packages match.
    export DEBIAN_FRONTEND=noninteractive
    if [ ! -s /etc/ssl/certs/ca-certificates.crt ]; then
        retry apt-get update -qq
        retry apt-get install -y -qq --no-install-recommends ca-certificates > /dev/null
    fi
    # Only this list, given to apt here: the machine's own apt sources stay as they are.
    printf 'deb https://snapshot.ubuntu.com/ubuntu/%s %s main universe\n' \
        "$ubuntu_snapshot" "$codename" "$ubuntu_snapshot" "$codename-updates" \
        "$ubuntu_snapshot" "$codename-security" > "$list"
    apt=(apt-get -q -o "Dir::Etc::SourceList=$list" -o Dir::Etc::SourceParts=-)
    if ! { retry "${apt[@]}" -o APT::Update::Error-Mode=any update \
        && retry "${apt[@]}" install -y --no-install-recommends curl pkg-config libwebkit2gtk-4.1-dev libgtk-3-dev \
            librsvg2-dev libsoup-3.0-dev gcc libc6-dev; } > "$log" 2>&1; then
        tail -n 100 "$log" >&2
        exit 1
    fi
    echo "launcher window: Ubuntu's WebKitGTK $(dpkg-query -W -f '${Version}' libwebkit2gtk-4.1-0)"
}

# The build number: minutes from 2025-01-01 00:00 UTC to the commit time of HEAD. The same commit
# gives the same number on any CI, and it is above the GitHub run numbers (1341 and lower) that
# installed APKs carry, so Android installs a newer build over them. 1735689600 is that date in
# Unix time.
do_version() {
    local base number commit_time
    if [ -n "$stable" ]; then
        stable_source
        return
    fi
    commit_time=$(git log -1 --format=%ct HEAD)
    number=$(( (commit_time - 1735689600) / 60 ))
    base=$(launcher/scripts/dev_version.sh launcher/src-tauri/tauri.conf.json OpenRAC/OpenRAC)
    remember OPENRAC_DEV_BASE "$base"
    remember OPENRAC_DEV_NUMBER "$number"
    remember OPENRAC_DEV_COMMIT "$(git rev-parse --short=9 HEAD)"
    remember OPENRAC_RELEASE_TAG "launcher-dev-$base-dev.$number"
    remember OPENRAC_STAGING_TAG "$(staging_tag)"
    remember OPENRAC_PACKAGE_VERSION "$base-dev.$number"
    echo "version $base-dev.$number from $(git rev-parse HEAD)"
}

# The draft a dev build's files wait on (forge_release.py stage): one for the dev release
# (release/dev), one per branch for a build uploaded by hand, so that one never mixes into the
# other. Only letters, digits and "-": a "." would clash with the ".meta" drafts.
staging_tag() {
    local branch=${CI_COMMIT_BRANCH:-$(git rev-parse --abbrev-ref HEAD)}
    if [ "$branch" = release/dev ]; then
        echo launcher-staging
    else
        echo "launcher-staging-branch-$(printf '%s' "$branch" | tr -c 'A-Za-z0-9-' '-')"
    fi
}

# A stable release: the dev build the dev channel names (its latest.json) and that build's commit
# (its version's tag), checked out here.
stable_source() {
    local sha dev number
    [[ $stable =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]] \
        || { echo "STABLE_VERSION '$stable' is not X.Y.Z" >&2; exit 1; }
    # The version's checks now, not after hours of building (ci.sh stable_checks runs them again).
    "$(python_tools)" tools/forge.py git fetch -q --depth 1 "$forge_url/$forge_repo.git" \
        '+refs/tags/launcher-v*:refs/tags/launcher-v*'
    git tag -d "launcher-v$stable" > /dev/null 2>&1 || true
    local skip=()
    [ "${ALLOW_SKIP:-false}" != true ] || skip=(--allow-skip)
    "$(python_tools)" tools/stable_release.py check "$stable" "${skip[@]}" > /dev/null
    "$(python_tools)" tools/forge_release.py file "$dev_channel" latest.json "$out/channel.json" \
        || { echo "$dev_channel has no latest.json: make a dev release first" >&2; exit 1; }
    dev=$("$(python_tools)" -c 'import json,sys; print(json.load(open(sys.argv[1]))["version"])' "$out/channel.json")
    number=${dev##*-dev.}
    [[ $number =~ ^[0-9]+$ ]] || { echo "$dev_channel's latest.json has no -dev.N version: $dev" >&2; exit 1; }
    sha=$("$(python_tools)" tools/forge.py git ls-remote "$forge_url/$forge_repo.git" "refs/tags/launcher-dev-$dev" | cut -f1)
    [ -n "$sha" ] || { echo "no tag launcher-dev-$dev: publish a dev release again" >&2; exit 1; }
    "$(python_tools)" tools/forge.py git fetch -q --depth 1 "$forge_url/$forge_repo.git" "$sha"
    git checkout -q --detach FETCH_HEAD
    if [ "$(( ($(git log -1 --format=%ct HEAD) - 1735689600) / 60 ))" != "$number" ]; then
        echo "the tag launcher-dev-$dev is not on the commit of $dev" >&2
        exit 1
    fi
    remember OPENRAC_DEV_BASE "$stable"
    remember OPENRAC_DEV_NUMBER "$number"
    remember OPENRAC_DEV_COMMIT "$(git rev-parse --short=9 HEAD)"
    remember OPENRAC_DEV_SHA "$sha"
    remember OPENRAC_DEV_VERSION "$dev"
    remember OPENRAC_RELEASE_TAG "launcher-v$stable"
    remember OPENRAC_PACKAGE_VERSION "$stable"
    stable_draft
    echo "stable $stable: the launcher of $sha with the games of $dev"
}

# The stable draft OPENRAC_RELEASE_TAG, which says the dev release the builds took: all must take
# the same, and stable-release.yaml publishes that one (the channel may move on while they build).
# Made when the builds start, so prune keeps that dev release while they run (forge_release.py).
stable_draft() {
    printf 'source %s %s\n' "$OPENRAC_DEV_SHA" "$OPENRAC_DEV_VERSION" > "$out/stable-source.txt"
    "$(python_tools)" tools/forge_release.py draft "$OPENRAC_RELEASE_TAG" --notes-file "$out/stable-source.txt"
    [ "$("$(python_tools)" tools/forge_release.py notes "$OPENRAC_RELEASE_TAG" | tr -d '\r' | head -1)" \
        = "$(cat "$out/stable-source.txt")" ] \
        || { echo "the draft $OPENRAC_RELEASE_TAG was built from another dev release: delete the draft by hand and run again" >&2; exit 1; }
}

do_sources() {
    # A stable release takes its games from the dev release: no decomps.
    [ -n "$stable" ] || decomp_sources
}

# The program as the launcher finds it: openrac-<id>, openrac-<id>.exe, or on macOS the program in
# its application bundle, apps/openrac-<id>/<title>.app (port/cmake/MacApp.cmake).
program() {
    local app
    app=$(ls -d "$(dirname "$1")/apps/$(basename "$1")"/*.app/Contents/MacOS/* 2> /dev/null | head -1)
    if [ -n "$app" ]; then echo "$app"; elif [ -f "$1" ]; then echo "$1"; else echo "$1.exe"; fi
}

# PROGRAM starts: its --help prints its usage (it exits non-zero for --help). Its output shows
# only when it did not start (a missing library, say).
starts() {
    local said
    said=$("$1" --help 2>&1) || true
    grep -q "usage:" <<< "$said" || { printf '%s\n' "$said" >&2; echo "$1 does not start" >&2; exit 1; }
}

# The copy, tried: every disc's program, the
# states program, the baker and the shaders are in the copy and start, with the runtime each
# system needs.
check_copy() {
    local release=$copy/port/build/release game us states baker shaders id disc need dll lib arches arch part py
    game=$(program "$release/openrac-rac1-pal")
    starts "$game"
    us=$(program "$release/openrac-rac1-ntsc")
    [ -f "$us" ] || { echo "the copy carries no openrac-rac1-ntsc" >&2; exit 1; }
    starts "$us"
    states=$release/openrac-rac1-pal-states; [ -f "$states" ] || states=$states.exe
    [ -f "$states" ] || { echo "the copy carries no openrac-rac1-pal-states" >&2; exit 1; }
    starts "$states"
    for id in $games; do
        disc=$(program "$release/openrac-$id")
        [ -f "$disc" ] || { echo "the copy carries no openrac-$id" >&2; exit 1; }
        starts "$disc"
    done
    # What builds each game's part from the player's disc: the copy's own tools run the kit's
    # check with the copy's own Zig.
    py=$copy/python/bin/python3; [ -x "$py" ] || py=$copy/python/python.exe
    for part in $parts; do
        "$py" "$copy/tools/asm_part.py" check "$part" --kit "$copy/port/asm-part/$part" \
            --out "$out/copy-check-$part"
    done
    baker=$release/openrac-enhanced-baker; [ -f "$baker" ] || baker=$baker.exe
    [ -f "$baker" ] || { echo "the copy carries no openrac-enhanced-baker" >&2; exit 1; }
    "$baker" --help > /dev/null || { echo "openrac-enhanced-baker does not start" >&2; exit 1; }
    "$baker" --print-interior-profile > /dev/null || { echo "interior inference does not start" >&2; exit 1; }
    "$baker" --print-water-profile > /dev/null || { echo "water baking does not start" >&2; exit 1; }
    shaders=$(ls "$release"/*openrac-shaders.* 2> /dev/null | head -1)
    [ -n "$shaders" ] || { echo "the copy carries no openrac-shaders library" >&2; exit 1; }
    # A new Windows has no Microsoft C++ runtime, so each program carries one.
    if [ "$system" = windows ]; then
        for dll in msvcp140.dll msvcp140_2.dll vcruntime140.dll vcruntime140_1.dll; do
            [ -f "$release/$dll" ] || { echo "the copy carries no $dll" >&2; exit 1; }
        done
    fi
    # On macOS each game carries MoltenVK for the Vulkan renderer, in every architecture it runs.
    if [ "$system" = macos ]; then
        "$(python_tools)" tools/check_macos_rpaths.py "$release"
        for id in $games; do
            game=$(program "$release/openrac-$id")
            lib="$(dirname "$game")/../Frameworks/libMoltenVK.dylib"
            [ -f "$lib" ] || { echo "$game's bundle carries no libMoltenVK.dylib" >&2; exit 1; }
            arches=$(lipo -archs "$game")
            for arch in $arches; do
                lipo "$lib" -verify_arch "$arch" || { echo "$game's MoltenVK has no $arch slice" >&2; exit 1; }
            done
        done
    fi
    # On Linux the game asks the system for libc and libm only, and on x86_64 for glibc 2.35 at most.
    case $system in linux)
        readelf -d "$game" | grep NEEDED
        # A RUNPATH is read after LD_LIBRARY_PATH, where another OpenRAC's shaders can be.
        for id in $games; do
            disc=$(program "$release/openrac-$id")
            if ! readelf -d "$disc" | grep -q '(RPATH)'; then
                echo "openrac-$id has no RPATH" >&2
                exit 1
            fi
        done
        need=$(objdump -T "$game" | grep -oE 'GLIBC_2\.[0-9]+' | sort -t. -k2 -n | tail -1)
        echo "needs $need"
        if readelf -d "$game" "$shaders" | grep -q 'libstdc++'; then
            echo "the game needs the system's libstdc++" >&2
            exit 1
        fi
        if [ "$system" = linux ]; then
            case $need in GLIBC_2.3[6-9] | GLIBC_2.[4-9]*)
                echo "the game needs a newer glibc than 2.35" >&2
                exit 1
                ;;
            esac
        fi
        ;;
    esac
}

# The build folders of this system kept on the agent's disk (lib.sh, the cache folder), so the next
# build of it only redoes what changed: Ninja and hostgen's input digests (gen/inputs.sha256) decide.
# Embree's build carries a stamp of its version and options. The workspace path never changes, so
# CMake's absolute paths stay right. One build of a system at a time uses them.
keep_build_trees() {
    [ "$host_cache" = true ] || return 0
    local tree kept
    # Next to the pixi environment: other tools make a new tree, and an old one goes with its tools.
    local trees=$OPENRAC_PIXI_ENVS/build/$system
    mkdir -p "$trees"
    lock "build-$system"
    for tree in "$@"; do
        kept=$trees/$(echo "$tree" | tr / _)
        mkdir -p "$kept" "$(dirname "$tree")"
        rm -rf "$tree"
        ln -s "$kept" "$tree"
        echo "kept on this agent: $tree"
    done
}

# A stable release's games: the dev release's archive, every file checked against its hash.
# Dev releases made before the archive was compressed have the plain .tar.
stable_games() {
    # The release of the dev build the stable is made from (unpack checks the commit).
    local tag=launcher-dev-$OPENRAC_DEV_VERSION
    rm -f "$out/copy.tar" "$out/copy.tar.zst"
    if "$(python_tools)" tools/forge_release.py file "$tag" "openrac-games-$system.tar.zst" "$out/copy.tar.zst"; then
        zstd -d -q --rm "$out/copy.tar.zst" -o "$out/copy.tar"
    else
        "$(python_tools)" tools/forge_release.py file "$tag" "openrac-games-$system.tar" "$out/copy.tar" \
            || { echo "$tag has no openrac-games-$system.tar.zst" >&2; exit 1; }
    fi
    "$(python_tools)" tools/release_copy.py unpack "$out/copy.tar" --commit "$OPENRAC_DEV_SHA" --system "$system"
}

# The files of the games for the archive above (release_copy.py pack).
copy_paths() {
    if [ "$system" = android ]; then
        local app=launcher/src-tauri/gen/android/app/src/main
        echo "$app/jniLibs" "$app/sdl-java" "$app/assets/openrac.zip"
    else
        echo "$copy"
    fi
}

# Zig's own release for this system (its Clang and lld, one program), which the copy carries to
# build a game's part on the player's computer, and each game's kit (its programs as hostgen left
# them before the assembly, and the headers the translations include). Each kit is built once
# here as the player's computer will build it. ZIG_VERSION is the one tools/build_android.py names.
part_kits() {
    local tools_python=$1 version name zig exe part
    version=$(sed -n 's/^ZIG_VERSION = "\(.*\)"$/\1/p' tools/build_android.py)
    name=${zig_file%%.*}-$version
    fetch "https://ziglang.org/download/$version/$name.${zig_file#*.}" "$out/$zig_file" "$zig_sha256"
    rm -rf "$out/zig" && mkdir -p "$out/zig"
    "$tools_python" - "$out/$zig_file" "$out/zig" << 'PY'
import sys, tarfile, zipfile
archive, dest = sys.argv[1:]
if archive.endswith(".zip"):
    zipfile.ZipFile(archive).extractall(dest)
else:
    with tarfile.open(archive) as tar:
        tar.extractall(dest, filter="tar")
PY
    zig=$out/zig/$name
    exe=$zig/zig; [ -f "$exe" ] || exe=$exe.exe
    for part in $parts; do
        "$tools_python" tools/asm_part.py kit "$part" --build port/build/standalone --out "$out/kit-$part" --zig "$zig"
        OPENRAC_PART_ZIG="$exe" "$tools_python" tools/asm_part.py check "$part" \
            --kit "$out/kit-$part" --out "$out/kit-check-$part"
    done
    part_zig=$zig
}

do_game() {
    local tools_python part_zig="" part_args=() part
    if [ -n "$stable" ]; then
        stable_games
        return
    fi
    # The runners have no disc: games whose code comes from it build with stubs on purpose
    # (port/tools/hostgen/asmc.py).
    export OPENRAC_HOSTGEN_NO_DISC=1 OPENRAC_BUILD_JOBS=all OPENRAC_BUILD_LOG=brief
    if command -v ccache > /dev/null; then
        export CMAKE_C_COMPILER_LAUNCHER=ccache CMAKE_CXX_COMPILER_LAUNCHER=ccache
        use_ccache 5G
        remote_cache
    fi
    if [ "$system" = android ]; then
        keep_build_trees port/build/android-arm64 build/android/embree
        # The libraries, SDL's Java and the copy, in the launcher's Android project.
        tools_python=$(python_tools)
        logged game "$tools_python" tools/build_android.py --no-apk || {
            echo "building again with a fresh configuration"
            rm -rf port/build/android-arm64/CMakeCache.txt port/build/android-arm64/CMakeFiles
            logged game "$tools_python" tools/build_android.py --no-apk
        }
    else
        keep_build_trees port/build/standalone port/build/embree
        # The copy's own Python (tools/bundle_standalone.py).
        standalone_python "$out/python"
        tools_python=$(python_tools)
        games=$("$tools_python" tools/openrac.py shipped "$system")
        # shellcheck disable=SC2086
        parts=$("$tools_python" tools/asm_part.py parts $games)
        # A VM keeps no build tree: the sources, CMake's configure results and hostgen's output
        # come from its runner's cache server instead, when it keeps them (tools/tar_cache.py).
        local tars=""
        if [ "$host_cache" != true ]; then tars=$(pixi_tar_server); fi
        if [ -n "$tars" ]; then
            "$tools_python" tools/tar_cache.py restore "$tars" dev --preset standalone > "$out/tar-cache.txt" || true
            cat "$out/tar-cache.txt"
            if grep -q '^sources=hit' "$out/tar-cache.txt"; then export OPENRAC_CI_DEPENDENCY_SOURCES=1; fi
        fi
        # A configuration the cache brought that CMake cannot use is made afresh, once.
        # $games is a word list on purpose.
        # shellcheck disable=SC2086
        logged game "$tools_python" tools/build_port.py $games --preset standalone --require-baker --no-install-deps || {
            echo "building again with a fresh configuration"
            rm -rf port/build/standalone/CMakeCache.txt port/build/standalone/CMakeFiles
            # shellcheck disable=SC2086
            logged game "$tools_python" tools/build_port.py $games --preset standalone --require-baker --no-install-deps
        }
        if [ -n "$parts" ]; then
            part_kits "$tools_python"
            part_args=(--part-zig "$part_zig")
            for part in $parts; do part_args+=(--asm-part-kit "$out/kit-$part"); done
        fi
        local bundled=$out/python/python/bin/python3
        [ -x "$bundled" ] || bundled=$out/python/python/python.exe
        "$tools_python" tools/bundle_standalone.py "$copy" --game-build port/build/standalone \
            --python "$out/python/python" "${part_args[@]}"
        "$bundled" "$copy/tools/extractor.py" --help > /dev/null
        "$bundled" "$copy/extractor/extract.py" --help > /dev/null
        check_copy
        if [ -n "$tars" ] && [ "${CI_PIPELINE_EVENT:-}" != pull_request ]; then
            "$tools_python" tools/tar_cache.py save || true
        fi
    fi
    if command -v ccache > /dev/null; then
        ccache --show-log-stats
    fi
}

# The update key and the Android key come from the environment (the signed step of a workflow).
# Without the update key Tauri makes no updater archives, as in a fork's run on GitHub.
do_installer() {
    local version base=$OPENRAC_DEV_BASE number=$OPENRAC_DEV_NUMBER create_updater=false config sig
    local endpoint keydir
    # In the checkout's own output folder, not mktemp's: on Windows pixi's git brings another
    # mktemp whose /tmp is not this shell's /tmp, so the folder it names did not exist here.
    keydir=$out/keys
    rm -rf "$keydir"
    on_exit_remove "$keydir"
    (umask 077 && mkdir "$keydir")
    rm -rf launcher/target/release/bundle launcher/target/universal-apple-darwin/release/bundle
    if [ -n "${TAURI_SIGNING_PRIVATE_KEY_RAW:-}" ]; then
        printf '%s' "$TAURI_SIGNING_PRIVATE_KEY_RAW" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' \
            > "$keydir/updater.key"
        unset TAURI_SIGNING_PRIVATE_KEY_RAW
        if [ "$system" != android ]; then
            export TAURI_SIGNING_PRIVATE_KEY=$keydir/updater.key
            # Tauri is a Windows program there: give it a Windows path.
            if command -v cygpath > /dev/null; then
                TAURI_SIGNING_PRIVATE_KEY=$(cygpath -w "$TAURI_SIGNING_PRIVATE_KEY")
            fi
            create_updater=true
        fi
    fi
    # Desktop packages keep X.Y.Z (an MSI takes no "-dev", RPM no "-"); a dev build's number goes
    # into the program, which its updater compares with. Updates come from Forgejo's releases: a
    # dev build from launcher-dev-develop, a stable release from launcher-stable.
    version=$base
    if [ -n "$stable" ]; then
        # Its version in the launcher's four files, in this checkout only (Cargo's is the one the
        # launcher tells the games).
        "$(python_tools)" tools/launcher_version.py "$stable"
        endpoint=$releases_url/download/launcher-stable/latest.json
    else
        # The launcher shows the commit, not the number (updates.ts, versionLabel).
        export OPENRAC_LAUNCHER_BUILD=dev.$number OPENRAC_LAUNCHER_COMMIT=$OPENRAC_DEV_COMMIT
        endpoint=$releases_url/download/$dev_channel/latest.json
    fi
    if [ "$system" = android ]; then
        [ -n "$stable" ] || version=$base-dev.$number
        export CARGO_PROFILE_DEV_DEBUG=0
        if [ -n "${ANDROID_KEYSTORE:-}" ]; then
            printf '%s' "$ANDROID_KEYSTORE" | base64 -d > "$keydir/openrac.jks"
            export OPENRAC_ANDROID_KEYSTORE=$keydir/openrac.jks
        fi
        unset ANDROID_KEYSTORE
    fi
    # Every build a version code of its own, above every earlier one (see do_version); a stable
    # release's is its dev release's.
    export OPENRAC_ANDROID_VERSION_CODE=$((1000000000 + number))
    # The AppImage packs Ubuntu's libfontconfig too: linuxdeploy leaves it to the player's system, and
    # the packed Pango stops at start (undefined symbol) where that one is older than it needs.
    config=$(VERSION="$version" ENDPOINT="$endpoint" CREATE="$create_updater" RPM_RELEASE="$number" \
        FONTCONFIG="/usr/lib/$(uname -m)-linux-gnu/libfontconfig.so.1" node -e '
const c = { version: process.env.VERSION,
            bundle: { createUpdaterArtifacts: process.env.CREATE === "true",
                      linux: { appimage: { files: { "/usr/lib/libfontconfig.so.1": process.env.FONTCONFIG } },
                               rpm: { release: process.env.RPM_RELEASE } } },
            plugins: { updater: { endpoints: [process.env.ENDPOINT] } } };
process.stdout.write(JSON.stringify(c));')
    echo "version $version, updates from $endpoint"
    (
        cd launcher
        export COREPACK_ENABLE_DOWNLOAD_PROMPT=0 CARGO_TERM_QUIET=true
        yarn install --immutable
        # --verbose: without it a failing bundler tool (linuxdeploy) says nothing.
        # Without SIGN: the pipeline's SIGN (true or false) makes linuxdeploy's AppImage plugin
        # sign with GPG whatever its value, and it fails with no key.
        # On Linux the launcher links Ubuntu's GTK and WebKit (system_webkit) with Ubuntu's own
        # linker and glibc, found through the system's pkg-config files only, never pixi's.
        # linuxdeploy's GTK plugin stops on Ubuntu without dpkg-architecture (dpkg-dev, not in
        # pixi): give it a small stand-in.
        if [ "$system" = linux ]; then
            shim=$(mktemp -d)
            if ! command -v dpkg-architecture > /dev/null; then
                printf '#!/bin/sh\necho %s-linux-gnu\n' "$(uname -m)" > "$shim/dpkg-architecture"
                chmod +x "$shim/dpkg-architecture"
            fi
            # pixi's relocatable pkg-config infers /usr/lib as the prefix of Ubuntu's
            # multiarch .pc files. linuxdeploy's GTK plugin asks pkgconf first.
            ln -s /usr/bin/pkg-config "$shim/pkg-config"
            ln -s /usr/bin/pkg-config "$shim/pkgconf"
            # The plugin writes the AppImage's GTK caches with the first of these on PATH. pixi's
            # list pixi's modules (its SVG loader has another name), and GTK aborts on the first
            # SVG icon, as in the folder dialog: use Ubuntu's, which match what it packs.
            for tool in /usr/lib/"$(uname -m)"-linux-gnu/gdk-pixbuf-2.0/gdk-pixbuf-query-loaders \
                /usr/lib/"$(uname -m)"-linux-gnu/libgtk-3-0*/gtk-query-immodules-3.0 \
                /usr/bin/glib-compile-schemas; do
                [ -x "$tool" ] || { echo "missing for the AppImage: $tool" >&2; exit 1; }
                ln -s "$tool" "$shim/${tool##*/}"
            done
            PKG_CONFIG_LIBDIR=/usr/lib/$(uname -m)-linux-gnu/pkgconfig:/usr/share/pkgconfig
            export PATH="$shim:$PATH" PKG_CONFIG=/usr/bin/pkg-config PKG_CONFIG_LIBDIR PKG_CONFIG_PATH="" RUSTFLAGS=""
            test -d "$(pkgconf --variable=schemasdir gio-2.0)" || {
                echo "missing GLib schemas for the AppImage" >&2
                exit 1
            }
            export CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER=/usr/bin/cc
        fi
        # The universal macOS app needs pixi's x86_64 Rust library. Tauri takes the targets from
        # `rustup target list` (an empty list when that fails): a stand-in lists pixi's.
        if [ "$system" = macos ]; then
            shim=$(mktemp -d)
            for target in "$(rustc --print sysroot)"/lib/rustlib/*/lib; do
                target=${target%/lib}
                echo "${target##*/} (installed)"
            done > "$shim/targets"
            printf '#!/bin/sh\ncat %q\n' "$shim/targets" > "$shim/rustup"
            chmod +x "$shim/rustup"
            export PATH="$shim:$PATH"
        fi
        # The shell's own unset, not env -u: on Windows `env` is pixi's git's (a second MSYS), the
        # likely place where TAURI_SIGNING_PRIVATE_KEY got lost before Tauri.
        (
            unset SIGN
            # Not on Linux: linuxdeploy would pack pixi's libraries instead of the system's.
            if [ -n "${CONDA_PREFIX:-}" ] && [ "$system" != linux ]; then
                export LD_LIBRARY_PATH="$CONDA_PREFIX/lib"
            fi
            if [ "$create_updater" = true ] && [ -z "${TAURI_SIGNING_PRIVATE_KEY:-}" ]; then
                echo "the update key went missing before Tauri" >&2
                exit 1
            fi
            build_installer yarn tauri "${tauri_args[@]}" --config "$config" --verbose
        )
        # A desktop build of a branch is announced as X.Y.Z-dev.<number>, and the updater refuses an
        # update whose signature names another version: sign each archive again for that one.
        if [ "$create_updater" = true ] && [ -z "$stable" ]; then
            find target -path '*/bundle/*' -name '*.sig' -print0 | while IFS= read -r -d '' sig; do
                rm "$sig"
                (
                    unset TAURI_SIGNING_PRIVATE_KEY
                    yarn tauri signer sign -f "$keydir/updater.key" \
                        -p "${TAURI_SIGNING_PRIVATE_KEY_PASSWORD:-}" --app-version "$base-dev.$number" "${sig%.sig}"
                )
            done
        fi
    )
    if [ "$system" = macos ]; then
        make_dmg "$version"
    fi
    collect "$keydir"
    if [ -n "$stable" ]; then
        # The launcher's build changed none of the dev release's games.
        "$(python_tools)" tools/release_copy.py verify "$out/copy.tar"
    fi
}

# The macOS dmg, made without mounting anything: Tauri's bundle_dmg.sh runs hdiutil create, which
# mounts the image, and macOS refuses that to an agent with no user session ("Operation not
# permitted"). The app and a link to Applications, as Tauri's dmg holds.
make_dmg() {
    # LZMA (ULMO), much smaller than zlib (UDZO). macOS 10.15 and later open it; the games need 12.
    local bundle=launcher/target/universal-apple-darwin/release/bundle stage dmg format=ULMO
    stage=$(mktemp -d)
    dmg="$bundle/dmg/OpenRAC Launcher_$1_universal.dmg"
    ditto "$bundle/macos/OpenRAC Launcher.app" "$stage/OpenRAC Launcher.app"
    ln -s /Applications "$stage/Applications"
    mkdir -p "$bundle/dmg"
    # hdiutil create mounts the image, which a background agent (no login session) may not do.
    # makehybrid writes it without mounting; it has crashed on some Macs, once maybe on the
    # Applications link, so the last try leaves that link out.
    if hdiutil create -volname "OpenRAC Launcher" -srcfolder "$stage" -fs HFS+ -format "$format" -ov "$dmg"; then
        :
    elif echo "hdiutil create failed: making the dmg without mounting it" >&2 &&
        hdiutil makehybrid -hfs -hfs-volume-name "OpenRAC Launcher" -ov -o "$stage.raw.dmg" "$stage"; then
        hdiutil convert "$stage.raw.dmg" -format "$format" -ov -o "$dmg"
    else
        echo "hdiutil makehybrid failed: again without the Applications link" >&2
        rm -f "$stage/Applications" "$stage.raw.dmg"
        hdiutil makehybrid -hfs -hfs-volume-name "OpenRAC Launcher" -ov -o "$stage.raw.dmg" "$stage"
        hdiutil convert "$stage.raw.dmg" -format "$format" -ov -o "$dmg"
    fi
    rm -rf "$stage" "$stage.raw.dmg"
}

# The installers in .crow-out/installers, each name without spaces (GitHub turns them into
# dots, which latest.json must match), and on Android what the APK must carry.
collect() {
    local keydir=$1 dest=$out/installers file built apk signer cert
    rm -rf "$dest" && mkdir -p "$dest"
    case $system in
        windows) set -- launcher/target/release/bundle/nsis/*.exe launcher/target/release/bundle/msi/*.msi \
            launcher/target/release/bundle/nsis/*.zip launcher/target/release/bundle/nsis/*.sig \
            launcher/target/release/bundle/msi/*.sig ;;
        linux) set -- launcher/target/release/bundle/deb/*.deb launcher/target/release/bundle/deb/*.sig \
            launcher/target/release/bundle/rpm/*.rpm launcher/target/release/bundle/rpm/*.sig \
            launcher/target/release/bundle/appimage/*.AppImage launcher/target/release/bundle/appimage/*.tar.gz \
            launcher/target/release/bundle/appimage/*.sig ;;
        macos) set -- launcher/target/universal-apple-darwin/release/bundle/dmg/*.dmg \
            launcher/target/universal-apple-darwin/release/bundle/macos/*.tar.gz \
            launcher/target/universal-apple-darwin/release/bundle/macos/*.sig ;;
        android)
            built=$(ls launcher/src-tauri/gen/android/app/build/outputs/apk/*/debug/*.apk | head -1)
            apk=$dest/OpenRAC.Launcher_${OPENRAC_PACKAGE_VERSION}_android-arm64-debug.apk
            cp "$built" "$apk"
            check_apk "$apk"
            signer=$(ls "$ANDROID_HOME"/build-tools/*/apksigner | sort -V | tail -1)
            cert=$("$signer" verify --print-certs "$apk" | sed -n 's/.*certificate SHA-256 digest: //p' | head -1)
            echo "APK signing certificate (SHA-256): $cert"
            if [ -f "$keydir/updater.key" ] && [ -n "${OPENRAC_ANDROID_KEYSTORE:-}" ]; then
                (cd launcher && yarn tauri signer sign -f "$keydir/updater.key" "$apk")
            fi
            ls -l "$dest"
            return
            ;;
    esac
    for file in "$@"; do
        [ -f "$file" ] || continue
        cp "$file" "$dest/$(basename "$file" | tr ' ' '.')"
    done
    [ -n "$(ls -A "$dest")" ] || { echo "no installer was built" >&2; exit 1; }
    ls -l "$dest"
}

# The APK carries the game's activity, SDL's, every library the programs need, and no debug info.
check_apk() {
    local apk=$1 lib llvm libs
    unzip -p "$apk" 'classes*.dex' | grep -ac "dev/openrac/game/GameActivity"
    unzip -p "$apk" 'classes*.dex' | grep -ac "org/libsdl/app/SDLActivity"
    for lib in libopenrac-rac1-pal.so libopenrac-rac1-pal-cli.so libopenrac-rac1-ntsc.so \
               libopenrac-rac1-ntsc-cli.so libopenrac-rac1-pal1.so libopenrac-rac1-pal1-cli.so \
               libopenrac-rac1-jp.so libopenrac-rac1-jp-cli.so libopenrac-rac2-ntsc.so libopenrac-rac2-ntsc-cli.so \
               libopenrac-rac2-pal.so libopenrac-rac2-pal-cli.so libopenrac-rac2-ntsc2.so libopenrac-rac2-ntsc2-cli.so \
               libopenrac-shaders.so libSDL3.so libc++_shared.so libopenrac-python.so libpython3.13.so \
               libhook_impl.so libmain_hook.so libfile_redirect_hook.so libgsl_alloc_hook.so \
               libopenrac_launcher_lib.so; do
        unzip -l "$apk" "lib/arm64-v8a/$lib" > /dev/null || { echo "the APK has no $lib" >&2; exit 1; }
    done
    llvm=$(ls -d "$ANDROID_NDK_HOME"/toolchains/llvm/prebuilt/*/bin | head -1)
    libs=$(mktemp -d)
    unzip -q "$apk" 'lib/arm64-v8a/*.so' -d "$libs"
    for lib in "$libs"/lib/arm64-v8a/*.so; do
        if "$llvm/llvm-readelf" -S "$lib" | grep -q '\.debug_info'; then
            echo "$(basename "$lib") carries debug information" >&2
            exit 1
        fi
    done
    du -sh "$libs"/lib/arm64-v8a/*.so | sort -h
    rm -rf "$libs"
}

# The build's files on Forgejo. A dev build's go on the staging draft OPENRAC_STAGING_TAG in place
# of this system's files from an earlier run; dev-publish publishes them. A stable build's go on
# the draft OPENRAC_RELEASE_TAG (launcher-vX.Y.Z). A published release is never changed.
do_upload() {
    local files
    files=("$out"/installers/*)
    if [ -z "$stable" ]; then
        # The games too, for a stable release made from this build (stable_games).
        # shellcheck disable=SC2046
        "$(python_tools)" tools/release_copy.py pack "$out/openrac-games-$system.tar" \
            --commit "$(git rev-parse HEAD)" --system "$system" $(copy_paths)
        # Compressed, about a third of the size: the upload is most of this step's time.
        zstd -q -f --rm -T0 -10 "$out/openrac-games-$system.tar" -o "$out/openrac-games-$system.tar.zst"
        files+=("$out/openrac-games-$system.tar.zst")
        "$(python_tools)" tools/forge_release.py stage "$OPENRAC_STAGING_TAG" "$system" \
            "$(git rev-parse HEAD)" "$OPENRAC_PACKAGE_VERSION" "${files[@]}"
        echo "the build: $releases_url (draft $OPENRAC_STAGING_TAG)"
        return
    fi
    stable_draft
    "$(python_tools)" tools/forge_release.py upload "$OPENRAC_RELEASE_TAG" "${files[@]}"
    echo "the build: $releases_url (draft $OPENRAC_RELEASE_TAG)"
}

say "$command, $system"
case $command in
    setup) do_setup ;;
    version) do_version ;;
    sources) do_sources ;;
    game) do_game ;;
    installer) do_installer ;;
    upload) do_upload ;;
    warnings) build_warnings --fail ;;
    *)
        echo "unknown command: $command" >&2
        exit 2
        ;;
esac
