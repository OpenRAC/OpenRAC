#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
#
# What the Crow scripts share (dev-build.sh, ci.sh): the checkout, pinned tool versions, checked
# downloads and the launcher's toolchain. Sourced, never run. Each Crow step is a new shell, so
# what one step learns goes to .crow-out/env.sh (remember) and the next step reads it back.
# The pins below are read by the scripts that source this file.
# shellcheck disable=SC2034

# The clone step may run as another user than the build steps, and git refuses such a checkout.
# For this process only: nothing goes into the agent user's git config.
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0='*'
# The checkout, from this file's place: git comes from pixi, which is not there yet.
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
out=$root/.crow-out
mkdir -p "$out"
touch "$out/env.sh"
# shellcheck source=/dev/null
. "$out/env.sh"
cd "$root" || exit 1

# Downloads and ccache kept between runs on the agent's own disk (.crow/README.md, Caches): a
# folder the owner mounts into the containers at /ci-cache, or /var/cache/openrac-ci on a local
# agent, else the agent user's own cache folder (a local agent: not a container, whose home goes
# with it). Without one they stay in the workspace and go with it.
host_dirs=(/ci-cache /var/cache/openrac-ci)
# Windows containers: Git's bash puts / in Git's own folder, so the mount is C:\ci-cache.
[[ $(uname -s) != MINGW* && $(uname -s) != MSYS* ]] || host_dirs=(/c/ci-cache "${host_dirs[@]:1}")
# A throwaway VM (Crow's hyperv and tart backends) keeps nothing either: its runner's cache server
# does (pixi_tar_server). OPENRAC_THROWAWAY_VM=true or false overrides the check.
throwaway_vm() {
    case ${OPENRAC_THROWAWAY_VM:-} in true) return 0 ;; false) return 1 ;; esac
    case $(uname -s) in
        Darwin) [ "$(sysctl -n kern.hv_vmm_present 2> /dev/null)" = 1 ] ;;
        MINGW* | MSYS*) reg query 'HKLM\SOFTWARE\Microsoft\Virtual Machine\Guest\Parameters' > /dev/null 2>&1 ;;
        *) return 1 ;;
    esac
}
if [ ! -e /.dockerenv ] && [ ! -e /run/.containerenv ] && ! throwaway_vm; then
    # The user's real home: Crow's local backend sets HOME to a folder that goes with the run.
    user_home=$(eval echo "~$(id -un)" 2> /dev/null || true)
    if [ -d "$user_home" ]; then
        host_dirs+=("$user_home/.cache/openrac-ci")
        mkdir -p "${host_dirs[-1]}" 2> /dev/null || true
    fi
    unset user_home
fi
host_cache=false
for dir in "${host_dirs[@]}"; do
    if [ -d "$dir" ] && [ -w "$dir" ]; then
        cache=$dir/openrac
        host_cache=true
        break
    fi
done
[ "$host_cache" = true ] || cache=$root/.crow-cache
mkdir -p "$cache"
# Disc images for the disc runs: a discs folder beside each of those (tools/ci_discs.py).
disc_dirs=()
for dir in "${host_dirs[@]}"; do disc_dirs+=("$dir/discs"); done
unset dir host_dirs

# pixi, which installs every tool and library the builds need at the versions pixi.lock pins
# (setup_pixi), each archive checked against its SHA-256.
pixi_version=0.86.0
# Yarn comes through corepack (launcher/package.json names Yarn's version and SHA-512).
corepack_version=0.36.0
corepack_sha256=9128cfe26aee0c99f4fc68c15c6b8b12309a68be0de2c012cdfea2a463cb722f
# python-build-standalone for the Python the launcher carries (the games' tools on a player's
# machine), a fixed release, each archive checked against its SHA-256.
python_release=20261009
python_version=3.12.15
# The NDK, pinned here instead of the runner's newest (sdkmanager checks its SHA-1).
ndk_version=29.0.14206865
cmdline_tools=commandlinetools-linux-17093898_latest.zip
cmdline_tools_sha256=c71a5ad028f8cd0ed744b0876beb0007f93d082a7ba3e215685bb2b6420da9d3
# Visual Studio's installer at a fixed build; it fetches only Microsoft-signed parts.
vs_installer=https://download.visualstudio.microsoft.com/download/pr/b56fea77-2133-4e37-9404-fb00a1e401b8/93badd0a5cd03cf0cd91b881a9c2e1f7513b5e7a8a698a2468bc2fa8b3de4f96/vs_BuildTools.exe
vs_installer_sha256=93badd0a5cd03cf0cd91b881a9c2e1f7513b5e7a8a698a2468bc2fa8b3de4f96

# Crow sets CI=crow; Tauri's --ci (read from CI) takes only true or false.
export CI=true

# Builds and exports keep their priority (tools/openrac_common/background.py): a CI machine is
# there for the job, and below normal can keep the work on a hybrid CPU's efficiency cores.
export OPENRAC_PRIORITY=${OPENRAC_PRIORITY:-normal}

# --- the log ---

# A line that stands out in the log: the time, then what starts.
say() { printf '\n== %s  %s\n' "$(date -u +%H:%M:%S)" "$*"; }

# Files removed when the step ends, however it ends.
cleanup_paths=()
on_exit_remove() { cleanup_paths+=("$@"); }
cleanup_pids=()

# The step's last line says how it ended. A failure names the command and line, and shows the
# free disk and memory, the usual causes on an agent.
step_started=$(date +%s) failed_command='' failed_at=''
step_ended() {
    local status=$1 took
    took=$(( $(date +%s) - step_started ))
    [ ${#cleanup_pids[@]} -eq 0 ] || kill "${cleanup_pids[@]}" 2> /dev/null || true
    [ ${#cleanup_paths[@]} -eq 0 ] || rm -rf "${cleanup_paths[@]}"
    release_locks
    if [ "$status" = 0 ]; then
        printf '\n== %s  done in %dm %ds\n' "$(date -u +%H:%M:%S)" $((took / 60)) $((took % 60))
        return
    fi
    printf '\n== %s  FAILED (exit %s) after %dm %ds' "$(date -u +%H:%M:%S)" "$status" $((took / 60)) $((took % 60))
    if [ -z "$failed_command" ]; then printf '\n'; return; fi
    printf ': %s (%s)\n' "$failed_command" "$failed_at"
    df -h "$root" "$cache" 2> /dev/null | awk 'NR == 1 || !seen[$0]++' || true
    case $(uname -s) in
        Linux) free -m 2> /dev/null | head -2 || true ;;
        Darwin) vm_stat 2> /dev/null | head -4 || true ;;
    esac
}
set -o errtrace
trap 'failed_command=$BASH_COMMAND failed_at="${BASH_SOURCE[0]##*/}:$LINENO"' ERR
trap 'step_ended $?' EXIT

# A build command whose output also goes to .crow-out/build-log/NAME.log, for build_warnings.
logged() {
    local name=$1
    shift
    mkdir -p "$out/build-log"
    "$@" 2>&1 | tee -a "$out/build-log/$name.log"
}

# Tauri runs Cargo internally. A shared registry can have a .cargo-ok marker
# but lack source files. Retry just the installer once with a fresh Cargo home.
# Never remove a crate from under other builds or use log text as a path.
build_installer() {
    local log=$out/build-log/installer.log status fresh
    if logged installer "$@"; then
        return 0
    else
        status=$?
    fi
    if ! grep -Fq -- "$CARGO_HOME/registry/src/" "$log" ||
       ! grep -Eq "file not found for module|couldn.t find file|No such file or directory" "$log"; then
        return "$status"
    fi
    fresh=$(mktemp -d "$out/cargo-retry.XXXXXX")
    say "Missing Cargo sources: retrying the installer with a private registry"
    # Reuse downloaded archives, never the incomplete unpacked sources.
    if [ -d "$CARGO_HOME/registry/cache" ]; then
        mkdir -p "$fresh/registry"
        cp -R "$CARGO_HOME/registry/cache" "$fresh/registry/"
    fi
    CARGO_HOME="$fresh" logged installer "$@"
}

# The compiler warnings in OpenRAC's own files from the logs logged kept (tools/ci_warnings.py).
# --fail makes a warning fail the step. The logs are removed after.
build_warnings() {
    local logs=("$out"/build-log/*.log) status=0
    say "Compiler warnings in OpenRAC's own files"
    if [ ! -e "${logs[0]}" ]; then
        echo "no build log kept"
        return 0
    fi
    "$(python_tools)" tools/ci_warnings.py "$@" "${logs[@]}" || status=$?
    rm -rf "$out/build-log"
    return "$status"
}

# A network command, tried three times, 10 and 30 seconds apart.
retry() {
    local wait
    for wait in 10 30; do
        "$@" && return 0
        echo "failed, again in ${wait}s: $*" >&2
        sleep "$wait"
    done
    "$@" && return 0
    echo "failed three times: $*" >&2
    return 1
}

# --- locks ---

# Runs of one agent may share the cache at the same time: one at a time fills it. flock where
# there is one (Linux), else a lock folder that names its host, process and start (macOS,
# Windows); a folder left by a process that is gone is taken over.
held_locks=()
lock() {
    local name=$1 dir host pid since now
    if command -v flock > /dev/null; then
        exec {fd}> "$cache/.$name.lock"
        flock "$fd"
        held_locks+=("fd:$fd")
        return
    fi
    # The system Bash on macOS has no printf time conversion.
    dir=$cache/.$name.lock.d
    until mkdir "$dir" 2> /dev/null; do
        # A process is checked only on its own host: containers sharing the cache folder (Windows'
        # docker backend) do not see each other's processes, so another host's folder is taken
        # over only once it is two hours old (a run that died).
        host='' pid='' since=''
        read -r host pid since 2> /dev/null < "$dir/pid" || true
        now=$(date +%s)
        if { [ "$host" = "$HOSTNAME" ] && [ -n "$pid" ] && ! kill -0 "$pid" 2> /dev/null; } \
            || { [[ $since =~ ^[0-9]+$ ]] && [ $((now - since)) -gt 7200 ]; }; then
            echo "taking over $name's lock from process ${pid:-?} on ${host:-?}, which is gone"
            rm -rf "$dir"
            continue
        fi
        sleep 2
    done
    printf '%s %s %s\n' "$HOSTNAME" $$ "$(date +%s)" > "$dir/pid"
    held_locks+=("dir:$dir")
}

unlock() {
    local last=$(( ${#held_locks[@]} - 1 )) held
    [ "$last" -ge 0 ] || return 0
    held=${held_locks[$last]}
    unset "held_locks[$last]"
    case $held in
        fd:*) eval "exec ${held#fd:}>&-" ;;
        dir:*) rm -rf "${held#dir:}" ;;
    esac
}

release_locks() {
    while [ ${#held_locks[@]} -gt 0 ]; do unlock; done
}

lock_cache() { lock cache; }
unlock_cache() { unlock; }

# ccache in the cache folder. A pull request only reads it, so that its code cannot leave
# objects for the builds that ship. A shared folder keeps its own size (ccache.conf, 30 GB at
# first), else DEFAULT.
use_ccache() {
    remember CCACHE_DIR "$cache/ccache"
    if [ "$host_cache" = true ]; then
        mkdir -p "$cache/ccache"
        [ -f "$cache/ccache/ccache.conf" ] || echo "max_size = 30G" > "$cache/ccache/ccache.conf"
    else
        remember CCACHE_MAXSIZE "$1"
    fi
    if [ "${CI_PIPELINE_EVENT:-}" = pull_request ]; then
        remember CCACHE_READONLY true
    fi
    # Reinstalling identical compiler bytes must not invalidate all cached objects.
    remember CCACHE_COMPILERCHECK content
    # This job's own counts: jobs running at once on an agent share the cache and its counters.
    remember CCACHE_STATSLOG "$out/ccache-stats.log"
    rm -f "$out/ccache-stats.log"
}

remember() {
    printf 'export %s=%q\n' "$1" "$2" >> "$out/env.sh"
    export "$1=$2"
}

python_tools() {
    command -v python3 || command -v python
}

# The decomps at their pins, with LF endings, and OpenRAC's patches (tools/sources.py init).
decomp_sources() {
    retry git -c core.autocrlf=false submodule --quiet update --init --depth 1 --jobs 4
    "$(python_tools)" tools/sources.py apply
}

# A virtual screen (pixi's Xvfb) on a free display number, for this step: sets DISPLAY.
virtual_screen() {
    local file=$out/xvfb-display tries=0
    rm -f "$file"
    # Where Xvfb writes the keymaps it compiles (lib.sh's pixi install may have removed it).
    mkdir -p "$CONDA_PREFIX/share/X11/xkb/compiled"
    # Its keymaps: xkeyboard-config's own folder (share/X11/xkb holds only Xvfb's compiled ones).
    Xvfb -xkbdir "$CONDA_PREFIX/share/xkeyboard-config-2" -displayfd 3 -screen 0 1920x1080x24 -nolisten tcp 3> "$file" 2> "$out/xvfb.log" &
    cleanup_pids+=($!)
    until [ -s "$file" ]; do
        tries=$((tries + 1))
        [ $tries -le 100 ] || { cat "$out/xvfb.log" >&2; echo "Xvfb did not start" >&2; return 1; }
        sleep 0.1
    done
    DISPLAY=:$(head -n1 "$file")
    export DISPLAY
    echo "virtual screen: DISPLAY=$DISPLAY"
}

# pixi's Mesa has no OpenGL ES; Ubuntu's has (opengl_backend_es). Its EGL comes from
# snapshot.ubuntu.com at a fixed date, in the job's throwaway container, and only EGL uses it:
# GLX and Vulkan stay pixi's.
# Not older than the ubuntu images the workflows pin: apt cannot install beside newer packages than
# the snapshot has. Move it along with them.
ubuntu_snapshot=20261215T000000Z
mesa_gles() {
    local log=$out/mesa-gles.log vendor=$out/egl-mesa.json lib
    if [ "$(id -u)" != 0 ] || ! command -v apt-get > /dev/null; then
        echo "OpenGL ES needs the job's Ubuntu container (root and apt-get)" >&2
        exit 1
    fi
    export DEBIAN_FRONTEND=noninteractive
    # By default apt can return success with missing indexes after a 503.
    if ! { retry apt-get -q --snapshot "$ubuntu_snapshot" -o APT::Update::Error-Mode=any update \
        && retry apt-get -q --snapshot "$ubuntu_snapshot" install -y --no-install-recommends libegl-mesa0; } > "$log" 2>&1; then
        tail -n 100 "$log" >&2
        exit 1
    fi
    lib=$(dpkg -L libegl-mesa0 | grep '/libEGL_mesa\.so\.0$' | head -n1)
    printf '{"file_format_version": "1.0.0", "ICD": {"library_path": "%s"}}\n' "$lib" > "$vendor"
    export __EGL_VENDOR_LIBRARY_FILENAMES=$vendor
    echo "OpenGL ES: Ubuntu's Mesa EGL ($ubuntu_snapshot)"
}

# macOS has shasum and no sha256sum.
sha256_of() {
    if command -v sha256sum > /dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1
}

# A download, retried, then checked against its SHA-256 before anything reads it.
fetch() {
    local url=$1 file=$2 sha256=$3 got
    curl -sSfL --retry 5 --retry-delay 5 --connect-timeout 20 -o "$file" "$url"
    got=$(sha256_of "$file")
    [ "$got" = "$sha256" ] || { echo "$url: the SHA-256 is $got, not $sha256" >&2; exit 1; }
}

# Every tool and library of the builds, from pixi.toml at the versions pixi.lock pins, the same on
# every agent: local, Docker or Podman, Linux, macOS or Windows. pixi keeps them in the cache
# folder, one environment per pixi.lock, so the next run starts at once; the three newest stay.
# Nothing is installed on the machine itself: deleting the cache folder takes it all away.
# OPENRAC_PIXI_ENV names a smaller environment of pixi.toml for a job that builds nothing.
setup_pixi() {
    local asset sha256 exe=pixi dir envs key env=${OPENRAC_PIXI_ENV:-default}
    say "tools from pixi.lock"
    case "$(uname -s)-$(uname -m)" in
        Linux-x86_64) asset=pixi-x86_64-unknown-linux-musl.tar.gz
            sha256=2cc953162d7e5d2023d2063743c7c7a1a1f3230d603e25203943246309803479 ;;
        Darwin-arm64) asset=pixi-aarch64-apple-darwin.tar.gz
            sha256=ea7b162dc8be92d8d7aa104cf8e4a8f53864535dc4c06f9c00d8ae302012414f ;;
        MINGW*-x86_64 | MSYS*-x86_64) asset=pixi-x86_64-pc-windows-msvc.zip exe=pixi.exe
            sha256=55da369cbc62518294ac73b182edf7f80ac55d9742e87a90ea6166572d61770c ;;
        *) echo "pixi.toml has no environment for $(uname -sm)" >&2; exit 1 ;;
    esac
    bootstrap_download_tools
    export PIXI_NO_TELEMETRY=1 PIXI_HOME=$cache/pixi-home PIXI_CACHE_DIR=$cache/rattler
    dir=$cache/pixi-$pixi_version
    key=$(sha256_of pixi.lock | cut -c1-16)
    envs=$cache/pixi-envs/$key
    lock_cache
    if [ ! -x "$dir/$exe" ]; then
        mkdir -p "$dir"
        fetch "https://github.com/prefix-dev/pixi/releases/download/v$pixi_version/$asset" "$dir/$asset" "$sha256"
        case $asset in
            # Windows' own tar (bsdtar) reads zip files; Git for Windows has no unzip.
            *.zip) (cd "$dir" && "$(cygpath -u "$SYSTEMROOT")/System32/tar.exe" -xf "$asset") ;;
            *) (cd "$dir" && tar -xzf "$asset") ;;
        esac
        rm "$dir/$asset"
    fi
    mkdir -p "$PIXI_HOME" "$envs"
    local native=$envs
    # pixi reads Windows paths (C:/...) in its config; Git for Windows' bash gives /c/....
    if command -v cygpath > /dev/null; then native=$(cygpath -m "$envs"); fi
    printf 'detached-environments = "%s"\n' "$native" > "$PIXI_HOME/config.toml"
    # Quiet: errors only. Its one warning is about the post-link scripts it skips, which
    # gtk_caches below stands in for. A pixi.lock behind pixi.toml is not tried again.
    local log=$out/pixi-install.log server="" tar_name="" restored=false
    # A VM keeps no cache folder: its runner's cache server (GATEWAY:8780) keeps the environment
    # as a tar, one per pixi.lock and folder, so the next VM unpacks it instead of installing.
    if [ "$host_cache" != true ] && [ -z "$(ls -A "$envs")" ]; then
        server=$(pixi_tar_server)
        tar_name=$(uname -s | cut -d_ -f1)-$( { cat pixi.lock; echo "$native $env"; } | sha256_of - | cut -c1-16).tar
        if [ -n "$server" ] && curl -sSf -m 600 -o "$out/pixi-env.tar" "$server/pixi/$tar_name" 2> /dev/null; then
            if tar -xf "$out/pixi-env.tar" -C "$envs"; then
                restored=true
                echo "pixi environment from $server"
            else
                rm -rf "${envs:?}"/*
            fi
        fi
        rm -f "$out/pixi-env.tar"
    fi
    if ! "$dir/$exe" install --locked --quiet -e "$env" 2> "$log"; then
        cat "$log" >&2
        # Only a download is worth trying again.
        if grep -q "not up-to-date" "$log"; then
            echo "pixi.lock does not match pixi.toml: run \`pixi lock\` and commit pixi.lock." >&2
            exit 1
        fi
        # xkeyboard-config links share/X11/xkb as a link, Xvfb's package as a folder: in one
        # order pixi cannot replace the folder. The folder holds only an empty compiled/ that
        # virtual_screen makes again, so it goes and the install runs again.
        local clobbered
        # shellcheck disable=SC2016 # the backquotes are pixi's, not a command
        clobbered=$(sed -n 's/.*failed to remove file `\(.*\)`: Is a directory.*/\1/p' "$log" | head -n1)
        if [[ $clobbered == */share/X11/xkb ]]; then
            rm -rf "$clobbered"
            if ! "$dir/$exe" install --locked --quiet -e "$env"; then
                echo "pixi could not install pixi.lock's packages (above)." >&2
                exit 1
            fi
        elif ! grep -qiE "download|request|connect|timed out|network" "$log" \
            || ! retry "$dir/$exe" install --locked --quiet -e "$env"; then
            echo "pixi could not install pixi.lock's packages (above)." >&2
            exit 1
        fi
    fi
    # A job killed while pixi linked files can leave a package listed as installed with files
    # missing (seen: libsoup-3.0.so). pixi install trusts its list; pixi reinstall puts them back.
    # A cache must never fail a job.
    # Twice: a damaged Python goes back first, then it checks the rest.
    local broken broken_env packages round
    for round in 1 2; do
        broken=$(pixi_missing "$dir/$exe") || broken=""
        [ -n "$broken" ] || break
        # One line per environment: the packages, then pixi's own messages only when it fails.
        while read -r broken_env packages; do
            echo "pixi environment $broken_env: files missing, installing again: $packages"
            # shellcheck disable=SC2086 # one word per package
            "$dir/$exe" reinstall --locked --quiet -e "$broken_env" $packages > "$log" 2>&1 \
                || { cat "$log" >&2; echo "pixi could not install $packages again." >&2; exit 1; }
        done <<< "$broken"
    done
    touch "$envs"
    # A pull request only reads the server, as with ccache.
    if [ -n "$server" ] && [ "$restored" = false ] && [ "${CI_PIPELINE_EVENT:-}" != pull_request ]; then
        if tar -cf "$out/pixi-env.tar" -C "$envs" . \
            && curl -sSf -m 1800 -T "$out/pixi-env.tar" "$server/pixi/$tar_name" > /dev/null; then
            echo "pixi environment saved to $server"
        else
            echo "pixi environment not saved to $server (only the next VM's install is slower)"
        fi
        rm -f "$out/pixi-env.tar"
    fi
    # Build trees kept on the agent belong to these tools (dev-build.sh keep_build_trees).
    remember OPENRAC_PIXI_ENVS "$envs"
    # Environments of other pixi.locks beyond the three newest, unused for a week (a run of another
    # branch may still use one).
    # shellcheck disable=SC2012
    ls -dt "$cache"/pixi-envs/*/ 2> /dev/null | tail -n +4 | while IFS= read -r old; do
        [ -z "$(find "$old" -maxdepth 0 -mtime +7)" ] || rm -rf "$old"
    done
    unlock_cache
    "$dir/$exe" shell-hook --locked --no-completions --shell bash -e "$env" > "$out/pixi-env.sh"
    if [[ $(uname -s) == MINGW* || $(uname -s) == MSYS* ]]; then
        # Git for Windows' bash wants a PATH of its own form, which pixi may give in Windows'.
        # shellcheck disable=SC2016
        echo 'case $PATH in *\;*) PATH=$(cygpath -u -p "$PATH") ;; esac' >> "$out/pixi-env.sh"
    fi
    # A machine's own rustup (~/.cargo/bin) off PATH: Rust is pixi's, and Tauri asks rustup for
    # the targets when it finds one.
    # shellcheck disable=SC2016,SC2028
    echo 'PATH=$(printf %s "$PATH" | tr : "\n" | grep -v "/\.cargo/bin/*$" | paste -sd: -)' \
        >> "$out/pixi-env.sh"
    {
        printf 'export PIXI_NO_TELEMETRY=1 PIXI_HOME=%q PIXI_CACHE_DIR=%q\n' "$PIXI_HOME" "$PIXI_CACHE_DIR"
        printf '. %q\n' "$out/pixi-env.sh"
    } >> "$out/env.sh"
    # shellcheck source=/dev/null
    . "$out/pixi-env.sh"
    # pip installs go to the workspace, never into the shared environment. Every tool's own
    # downloads go to the cache folder, never the agent user's home.
    remember PIP_USER 1
    remember PYTHONUSERBASE "$out/python-user"
    remember PIP_CACHE_DIR "$cache/pip"
    # Not "$cache/cargo": cargo runs subcommands from $CARGO_HOME/bin first, and older runs left
    # rustup's there.
    remember CARGO_HOME "$cache/cargo-home"
    remember npm_config_cache "$cache/npm"
    remember YARN_GLOBAL_FOLDER "$cache/yarn"
    # Runtime files of tests (browser audio cookie, vitest token) stay in the workspace too.
    remember XDG_CONFIG_HOME "$out/xdg/config"
    remember XDG_DATA_HOME "$out/xdg/data"
    # The rest sets up the build environment's compilers.
    [ "$env" = default ] || return 0
    # A machine's rustup may still be found by a program that looks cargo up itself (Tauri on
    # Windows): pointed at pixi's toolchain folder, it runs pixi's cargo.
    local toolchain
    toolchain=$(dirname "$(dirname "$(command -v rustc)")")
    if command -v cygpath > /dev/null; then toolchain=$(cygpath -w "$toolchain"); fi
    remember RUSTUP_TOOLCHAIN "$toolchain"
    # A program that starts cargo itself may not pass that on (Tauri on Windows): in a throwaway
    # VM pixi's toolchain becomes rustup's default too. Always, since `rustup default` succeeds
    # even when no default is set.
    local rustup
    rustup=$(command -v rustup || command -v "$HOME/.cargo/bin/rustup" || true)
    if [ "$host_cache" != true ] && [ -n "$rustup" ]; then
        env -u RUSTUP_TOOLCHAIN "$rustup" toolchain link openrac-pixi "$toolchain" > /dev/null \
            && env -u RUSTUP_TOOLCHAIN "$rustup" default openrac-pixi > /dev/null \
            || echo "rustup: pixi's toolchain could not be made the default" >&2
    fi
    case $(uname -s) in
        Linux)
            # pixi's Clang looks only in its own sysroot (glibc 2.28): the environment's headers
            # and libraries too.
            remember CFLAGS "-isystem $CONDA_PREFIX/include"
            remember CXXFLAGS "-isystem $CONDA_PREFIX/include"
            remember LDFLAGS "-L$CONDA_PREFIX/lib -Wl,-rpath-link,$CONDA_PREFIX/lib"
            # Rust and its C parts build with that Clang too, not a system cc.
            remember CC_x86_64_unknown_linux_gnu clang
            remember CXX_x86_64_unknown_linux_gnu clang++
            remember CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER clang
            # pixi's WebKitGTK asks for a newer glibc than that sysroot: the system's gives it at
            # run time (the launcher's floor is Ubuntu 22.04), so the link does not check it.
            remember RUSTFLAGS "-C link-arg=-Wl,-rpath-link,$CONDA_PREFIX/lib -C link-arg=-Wl,--allow-shlib-undefined"
            gtk_caches
            ;;
        Darwin)
            # pixi's Clang with Apple's SDK, and the SDK's C++ library (the one every Mac has),
            # not the environment's.
            remember SDKROOT "$(xcrun --sdk macosx --show-sdk-path)"
            remember CXXFLAGS "-nostdinc++ -isystem $SDKROOT/usr/include/c++/v1"
            local target
            for target in aarch64_apple_darwin x86_64_apple_darwin; do
                remember "CC_$target" clang
                remember "CXX_$target" clang++
                remember "CARGO_TARGET_$(echo "$target" | tr '[:lower:]' '[:upper:]')_LINKER" clang
            done
            # The games carry MoltenVK with its license (port/cmake/Dependencies.cmake looks in
            # share/doc/MoltenVK). conda keeps that license only in its package cache.
            moltenvk_license
            ;;
        MINGW* | MSYS*)
            # build_port.py would take an LLVM installed on the machine before the one on PATH.
            remember OPENRAC_CLANG "$(cygpath -w "$(command -v clang)")"
            # Python on Windows is python.exe only; the scripts call python3.
            local prefix
            prefix=$(cygpath -u "$CONDA_PREFIX")
            [ -e "$prefix/python3.exe" ] || cp "$prefix/python.exe" "$prefix/python3.exe"
            ;;
    esac
}

# The module lists GTK, GdkPixbuf and GLib read (the launcher's window, its AppImage), which
# their packages' own scripts would make: pixi does not run those. Only these five commands, from
# the environment, once per environment.
gtk_caches() {
    local done=$CONDA_PREFIX/.openrac-gtk-caches
    [ -e "$done" ] && return 0
    lock_cache
    if [ ! -e "$done" ]; then
        "$CONDA_PREFIX/bin/gdk-pixbuf-query-loaders" --update-cache
        "$CONDA_PREFIX/bin/gio-querymodules" "$CONDA_PREFIX/lib/gio/modules"
        "$CONDA_PREFIX/bin/glib-compile-schemas" "$CONDA_PREFIX/share/glib-2.0/schemas"
        "$CONDA_PREFIX/bin/gtk-update-icon-cache" -f -t -q "$CONDA_PREFIX/share/icons/hicolor"
        "$CONDA_PREFIX/bin/gtk-query-immodules-3.0" --update-cache
        touch "$done"
    fi
    unlock_cache
}

# The packages of this checkout's pixi environments that miss a file they installed, one
# "ENVIRONMENT PACKAGE..." line per environment; nothing when all are whole. Only this checkout's
# environments: the cache may hold another checkout's, which pixi reinstall here cannot fix.
pixi_missing() {
    local prefix python
    "$1" info --json | sed -n 's/^ *"prefix": "\(.*\)",\{0,1\}$/\1/p' | while IFS= read -r prefix; do
        prefix=${prefix//\\\\/\\}
        if command -v cygpath > /dev/null; then prefix=$(cygpath -u "$prefix"); fi
        [ -d "$prefix/conda-meta" ] || continue
        python=$prefix/bin/python3
        [ -x "$python" ] || python=$prefix/python.exe
        # Its own Python is the one damaged: that goes back first, the rest on the next run.
        [ -x "$python" ] || { echo "$(basename "$prefix") python"; continue; }
        "$python" - "$prefix" << 'EOF'
import glob, json, os, sys
prefix = sys.argv[1]
broken = []
for meta in sorted(glob.glob(os.path.join(prefix, "conda-meta", "*.json"))):
    with open(meta, encoding="utf-8") as file:
        record = json.load(file)
    files = record.get("files") or [p["_path"] for p in record.get("paths_data", {}).get("paths", [])]
    if any(not os.path.lexists(os.path.join(prefix, f)) for f in files):
        broken.append(record["name"])
if broken:
    print(os.path.basename(os.path.normpath(prefix)), *broken)
EOF
    done
}

moltenvk_license() {
    local doc=$CONDA_PREFIX/share/doc/MoltenVK
    [ -f "$doc/LICENSE" ] && return 0
    python3 - "$CONDA_PREFIX" "$doc" << 'EOF'
import glob, json, os, shutil, sys
prefix, doc = sys.argv[1:]
for meta in glob.glob(os.path.join(prefix, "conda-meta", "moltenvk-*.json")):
    with open(meta) as file:
        pkg = json.load(file).get("extracted_package_dir", "")
    for name in ("LICENSE", "LICENSE.txt"):
        src = os.path.join(pkg, "info", "licenses", name)
        if os.path.isfile(src):
            os.makedirs(doc, exist_ok=True)
            shutil.copyfile(src, os.path.join(doc, "LICENSE"))
            sys.exit(0)
sys.exit("pixi's MoltenVK package has no license file")
EOF
}

# The checks' programs (tests, the launcher's tests) run straight from the build: they find the
# environment's libraries through their run path. Never for what ships.
pixi_run_path() {
    # The publish environment has no compiler and setup_pixi sets no linker flags there.
    [ "${OPENRAC_PIXI_ENV:-default}" = default ] || return 0
    [ "$(uname -s)" = Linux ] || return 0
    remember LDFLAGS "$LDFLAGS -Wl,-rpath,$CONDA_PREFIX/lib"
    remember RUSTFLAGS "$RUSTFLAGS -C link-arg=-Wl,-rpath,$CONDA_PREFIX/lib"
}

# curl and certificates to fetch pixi with. A plain Ubuntu image has neither; it is a throwaway
# container, so apt adds them there. Any other machine has them.
bootstrap_download_tools() {
    command -v curl > /dev/null && return 0
    if [ "$(id -u)" = 0 ] && command -v apt-get > /dev/null; then
        # Ubuntu's servers can be out of step for hours: one's index does not fit another's files.
        retry env DEBIAN_FRONTEND=noninteractive apt-get update -qq
        retry env DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends curl ca-certificates > /dev/null
    else
        echo "missing on this machine: curl" >&2
        exit 1
    fi
}

# Yarn through corepack at the pinned version, in the cache (pixi's Node carries no corepack).
setup_corepack() {
    local dir=$cache/corepack-$corepack_version bin
    # npm puts a global prefix's programs in bin/, but on Windows in the prefix itself.
    bin=$dir/bin
    [[ $(uname -s) != MINGW* && $(uname -s) != MSYS* ]] || bin=$dir
    remember npm_config_update_notifier false
    lock_cache
    if [ ! -x "$bin/corepack" ]; then
        fetch "https://registry.npmjs.org/corepack/-/corepack-$corepack_version.tgz" "$out/corepack.tgz" "$corepack_sha256"
        npm install --global --no-fund --no-audit --no-update-notifier --prefix "$dir" "$out/corepack.tgz" > /dev/null
        rm "$out/corepack.tgz"
    fi
    unlock_cache
    mkdir -p "$cache/corepack-bin"
    "$bin/corepack" enable --install-directory "$cache/corepack-bin"
    remember PATH "$cache/corepack-bin:$bin:$PATH"
    remember COREPACK_HOME "$cache/corepack"
    remember COREPACK_ENABLE_DOWNLOAD_PROMPT 0
}

# What no package may carry. macOS: Xcode's Command Line Tools (the compiler and the SDK), from
# Apple's software update without a window, when the agent may use sudo. Windows: Visual Studio's
# C++ compiler and the Windows SDK, nothing else of Visual Studio, from Microsoft's installer
# without a window. Both stay on the machine (their own uninstallers remove them).
setup_system_compiler() {
    case $(uname -s) in
        Darwin)
            if ! xcrun --sdk macosx --show-sdk-path > /dev/null 2>&1; then
                say "installing Xcode's Command Line Tools (Apple's SDK)"
                sudo -n true 2> /dev/null || { echo "this agent's user may not use sudo: install the Command Line Tools by hand (xcode-select --install)" >&2; exit 1; }
                local marker=/tmp/.com.apple.dt.CommandLineTools.installondemand.in-progress label
                touch "$marker"
                label=$(softwareupdate -l 2> /dev/null | sed -n 's/^\* Label: \(Command Line Tools for Xcode-.*\)$/\1/p' | sort -V | tail -1)
                [ -n "$label" ] || { rm -f "$marker"; echo "softwareupdate offers no Command Line Tools: install them by hand (xcode-select --install)" >&2; exit 1; }
                sudo -n softwareupdate -i "$label"
                rm -f "$marker"
                xcrun --sdk macosx --show-sdk-path > /dev/null || { echo "the Command Line Tools installed, but have no macOS SDK" >&2; exit 1; }
            fi
            echo "Apple SDK: $(xcrun --sdk macosx --show-sdk-path)"
            ;;
        MINGW* | MSYS*)
            local installer rc=0
            if [ -z "$(msvc_path)" ]; then
                say "installing Visual Studio's C++ build tools and Windows SDK (nothing else)"
                installer=$out/vs_BuildTools.exe
                fetch "$vs_installer" "$installer" "$vs_installer_sha256"
                "$installer" --quiet --wait --norestart --nocache \
                    --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 \
                    --add Microsoft.VisualStudio.Component.Windows11SDK.22621 || rc=$?
                rm -f "$installer"
                # 3010: installed, a restart pending; the compiler works without it.
                if [ "$rc" != 0 ] && [ "$rc" != 3010 ]; then
                    echo "Visual Studio's build tools did not install (exit $rc)" >&2
                    exit 1
                fi
                [ -n "$(msvc_path)" ] || { echo "Visual Studio's build tools installed, but vswhere does not find them" >&2; exit 1; }
            fi
            echo "Visual Studio build tools: $(msvc_path)"
            ;;
    esac
}

# Where Visual Studio's C++ build tools and a Windows SDK are, or nothing.
msvc_path() {
    local vswhere="/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
    [ -x "$vswhere" ] || return 0
    # Any Windows 10 or 11 SDK will do.
    compgen -G "/c/Program Files (x86)/Windows Kits/10/Include/10.*/um/windows.h" > /dev/null || return 0
    "$vswhere" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 \
        -property installationPath | tr -d '\r'
}

# python-build-standalone, unpacked into DEST/python: VERSION with its SHA256, or by default
# python_version for python_target with python_sha256 (both set by the caller).
standalone_python() {
    local dest=$1 version=${2:-$python_version} sha256=${3:-${python_sha256:-}} file
    : "${python_target:?set by the caller}" "${sha256:?set by the caller}"
    file=cpython-$version+$python_release-$python_target-install_only_stripped.tar.gz
    rm -rf "$dest" && mkdir -p "$dest"
    fetch "https://github.com/astral-sh/python-build-standalone/releases/download/$python_release/$file" \
        "$dest/python.tar.gz" "$sha256"
    # From inside the folder: on Windows tar reads "D:\..." as a host named D.
    (cd "$dest" && tar -xzf python.tar.gz && rm python.tar.gz)
}

# The machine that runs the VM: its default gateway, seen from inside it.
vm_gateway() {
    case $(uname -s) in
        MINGW* | MSYS*) powershell -NoProfile -Command "(Get-NetRoute -DestinationPrefix '0.0.0.0/0' |
            Sort-Object RouteMetric | Select-Object -First 1).NextHop" | tr -d '\r' ;;
        Darwin) route -n get default | awk '/gateway:/ { print $2 }' ;;
        *) ip route show default | awk '{ print $3; exit }' ;;
    esac
}

# CCACHE_REMOTE_STORAGE may say GATEWAY for the machine that runs the VM, so every runner finds
# its own cache server at the same address. A server that does not answer is skipped.
remote_cache() {
    local url=${CCACHE_REMOTE_STORAGE:-} gateway
    [ -n "$url" ] || return 0
    if [[ $url == *GATEWAY* ]]; then
        gateway=$(vm_gateway 2> /dev/null) || gateway=
        if [ -n "$gateway" ]; then url=${url//GATEWAY/$gateway}; else url=; fi
    fi
    if [ -n "$url" ] && [ "$(curl -s -o /dev/null -m 2 -w '%{http_code}' "${url%%|*}/" || true)" != 000 ]; then
        # ccache waits 100 ms for a connection by default: short for a VM whose host is busy.
        [[ $url == *connect-timeout=* ]] || url="$url|connect-timeout=500"
        export CCACHE_REMOTE_STORAGE=$url
        echo "ccache server: $url"
    else
        unset CCACHE_REMOTE_STORAGE
        echo "no ccache server answers: building without it"
    fi
}

# The cache server for a VM's tars (pixi environment, dev build): TAR_CACHE, else the ccache
# server's address, else the runner's usual one (http://GATEWAY:8780/cc). Empty when none answers.
pixi_tar_server() {
    local url=${CCACHE_REMOTE_STORAGE:-}
    if [ -z "${TAR_CACHE:-}" ]; then
        # Under the ccache path, which every runner's server takes (some only that path).
        url=${url%%|*}
        [[ $url == http://* ]] || url=http://GATEWAY:8780/cc
    fi
    TAR_CACHE=${TAR_CACHE:-$url} tar_cache_url
}

# The base address of a cache server for build preparation tars (tools/tar_cache.py), from
# TAR_CACHE with GATEWAY as in remote_cache; empty when none answers. Optional: without it the
# build makes everything itself.
tar_cache_url() {
    local url=${TAR_CACHE:-} gateway
    [ -n "$url" ] || return 0
    if [[ $url == *GATEWAY* ]]; then
        gateway=$(vm_gateway 2> /dev/null) || gateway=
        [ -n "$gateway" ] || return 0
        url=${url//GATEWAY/$gateway}
    fi
    [ "$(curl -s -o /dev/null -m 2 -w '%{http_code}' "$url/" || true)" = 000 ] || echo "$url"
}

# The Android SDK's command-line tools and the pinned NDK; Gradle fetches the platform and the
# build tools it names once the licences are accepted.
setup_android_sdk() {
    local sdk=$cache/android-sdk
    lock_cache
    if [ ! -x "$sdk/cmdline-tools/latest/bin/sdkmanager" ]; then
        fetch "https://dl.google.com/android/repository/$cmdline_tools" "$out/$cmdline_tools" "$cmdline_tools_sha256"
        mkdir -p "$sdk/cmdline-tools"
        unzip -q "$out/$cmdline_tools" -d "$sdk/cmdline-tools"
        mv "$sdk/cmdline-tools/cmdline-tools" "$sdk/cmdline-tools/latest"
        rm "$out/$cmdline_tools"
    fi
    # Its notes that it is deprecated and that --licenses is no longer needed go; the licences
    # are still accepted for older command-line tools in a kept cache.
    yes | "$sdk/cmdline-tools/latest/bin/sdkmanager" --licenses > /dev/null 2>&1 || true
    "$sdk/cmdline-tools/latest/bin/sdkmanager" "platform-tools" "ndk;$ndk_version" 2>&1 > /dev/null \
        | { grep -v -e "sdkmanager) is deprecated" -e "is no longer needed" || true; } >&2
    remember GRADLE_USER_HOME "$cache/gradle"
    remember ANDROID_HOME "$sdk"
    remember ANDROID_NDK_HOME "$sdk/ndk/$ndk_version"
    remember NDK_HOME "$sdk/ndk/$ndk_version"
    unlock_cache
}
