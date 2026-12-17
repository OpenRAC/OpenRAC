# Crow CI

Pipelines for [Crow CI](https://ci.openrac.dev), OpenRAC's only CI. The launcher's releases are
made here and live on [Forgejo's releases](https://git.openrac.dev/OpenRAC/OpenRAC/releases)
(`tools/forge_release.py`). The mod SDK's still go to GitHub.

## Builds on demand

One workflow per system builds the launcher's installer:

| Workflow | System | Agent |
|---|---|---|
| `dev-build-linux` | Linux x86_64: .deb, .rpm, AppImage | docker or podman, `platform=linux/amd64` |
| `dev-build-windows` | Windows: NSIS and MSI | `backend=hyperv` (a fresh VM per run), `platform=windows/amd64` |
| `dev-build-macos` | macOS: .dmg for Apple silicon and Intel | tart (a fresh VM per run), `platform=darwin/arm64` |
| `dev-build-android` | Android: APK for arm64-v8a | docker or podman, `platform=linux/amd64` |

Windows' dev build, launcher check and SDK ask for the hyperv backend; the port check
(`port-windows`) asks for docker (Windows containers, below). A plain host agent runs none. macOS asks for tart:
hdiutil makes the .dmg only in a login session, which a local agent running as a service lacks. The steps are in `scripts/dev-build.sh`.

Each dev build has a `warnings` step: it lists the compiler warnings in our own files
(`tools/ci_warnings.py`) and turns red when there is one, but the upload still runs. The
`port-linux`, `port-windows` and `enhanced` checks fail on such a warning.

To run one: open the repository in Crow, click **Run pipeline**, pick the branch, tick the
systems, set the variables, and run. A system with no agent online waits in the queue.

| Variable | Default | What it does |
|---|---|---|
| `SIGN` | `false` | `true` signs the updater archives (and the APK with the launcher's key) |
| `UPLOAD` | `false` | `true` uploads the installers to the draft release `launcher-staging-branch-<branch>` (one per branch, replaced by the next upload) |
| `TEST_RELEASE` | `false` | `true` on a branch other than develop: a whole dev release of that branch to its own channel (below) |
| `HALT` | (empty) | `dev` or `stable`: only `halt` runs, and that channel goes back to its previous version (below) |
| `ONLY` | (all) | Run only these workflows, comma separated, no spaces. `name/SYSTEM` or `name/PART` picks one matrix row, for example `repo-tests,sdk-build/windows_x86_64,port-linux/rac2-pal` |
| `CCACHE_REMOTE` | `http://GATEWAY:8780/cc` | Windows and macOS: a ccache server; `GATEWAY` is the machine that runs the VM; no answer means no cache |

A runner that wants the Windows or macOS compiler cache runs a ccache HTTP server (any server
that takes GET, PUT and DELETE, for example nginx with WebDAV) on port 8780, path `/cc`, open only
to its VMs. A runner without one builds without the cache. The same path also keeps each VM's
pixi environment as `/cc/pixi/<system>-<hash>.tar` and the dev builds' tars (`/cc/sources/...`,
`/cc/prep/...`, `/cc/hostgen/...`), so a fresh VM unpacks them instead of making them again.

### The version

A dev build is `X.Y.Z-dev.N`. `N` is the number of minutes from 2025-01-01 00:00 UTC to the commit
time of `HEAD`: the same commit gives the same number on any CI, and a newer commit a larger one,
so updates always go forward. It is far above GitHub's old run numbers, so an Android build
installs over an APK GitHub built. The APK's version code is 1,000,000,000 + `N`. The launcher
shows `X.Y.Z-dev · <commit>` instead of the number.

## Releases on Forgejo

Two kinds of release:

- A version's release, `launcher-dev-X.Y.Z-dev.N` or `launcher-vX.Y.Z`, holds the build's files and
  its `latest.json`. Once published it never changes.
- A channel's release, `launcher-dev-develop` (Development) or `launcher-stable` (Stable), holds only
  `latest.json`, which launchers read. Publishing copies the new version's `latest.json` there.

Each channel keeps its newest two versions, so it can go back one. Older ones are deleted
(`forge_release.py prune`; the git tag stays), but never one that a channel, GitHub's old
`latest.json` files (launchers from before the move) or a stable draft still names. When one of
those can't be read, nothing is deleted.

## Dev release

1. Run a pipeline on `develop` (`DEV_RELEASE` is `true` by default; only `dev-release` runs). It merges
   develop into master's history on `release/dev` (develop's files as they are) and opens or
   updates the pull request to master. It stops when develop has nothing new.
2. The push to `release/dev` runs every check and the signed dev build of Linux, Android,
   Windows and macOS. Each uploads to the draft release `launcher-staging`, in place of
   its own files from an earlier run.
3. When all of them pass, `release-publish` checks the draft, adds `latest.json`, tags the commit
   `launcher-dev-X.Y.Z-dev.N`, publishes the draft under that tag, points `launcher-dev-develop`
   at it, deletes the channel's old versions and merges the pull request. A run again after a
   failure goes on from where it stopped.

It publishes nothing when `release/dev` moved on, the pull request is gone, a system is missing
or unsigned, or the channel already has a newer build. Start one dev release at a time: Crow has
no concurrency groups.

To try the whole thing on a branch: run a pipeline there with `TEST_RELEASE=true`. It builds and
signs every system, uploads to `launcher-staging-branch-<branch>`, and `release-publish`
publishes to the branch's own channel `launcher-dev-<branch>`, with no pull request. Its
launchers update from that channel, so a second run on a newer commit tests the update.

The staging draft: a failed run leaves no new draft, the next one replaces its files. Each build
lists its files (commit, version, size, SHA-256) on a second draft, `launcher-staging.meta`. The
draft is published only when every file on it is in this commit's lists and whole; any other file
(one uploaded by hand, say) stops the publish and stays. CI deletes a file only from a draft, and
only a file the same system put there (`remove` in `tools/forge_release.py`).

## Stable release

Run a pipeline with `STABLE_VERSION=X.Y.Z` (any branch). Nothing to commit or tag first.

1. `dev-build-*` for Linux, Android, Windows and macOS each check out the commit of the dev build
   `launcher-dev-develop` names, take that build's games (`openrac-games-<system>.tar.zst` on its
   release, every file checked) and build only the launcher, with version X.Y.Z in this checkout
   only. The installers go to the draft `launcher-vX.Y.Z`.
2. `stable-release` checks the version (newer than the last `launcher-v*`, no skipped version
   unless `ALLOW_SKIP=true`), adds `latest.json` and notes (`launcher/release-notes/X.Y.Z.md`
   when it exists, else the commits since the last release), tags that commit, publishes the
   release, points `launcher-stable` at it and deletes old stable versions. `DRY_RUN=true` stops
   at the draft.

## Stop a bad release

Run a pipeline with `HALT=dev` or `HALT=stable`. That channel goes back to its previous version
(`forge_release.py rollback`). Launchers that already updated keep the bad version until the
next release; the others don't get it. Fix the bug and release again as usual.

## SDK release

Nothing to start by hand. A master push that changed the SDK (a merged dev release) publishes
`sdk-vX.Y.Z` with the next patch when the archive changed, and a stable release (its
`launcher-v*` tag) publishes the next minor when the interface grew (`sdk/tools/bump_api.py`).
A pipeline with `SDK_RELEASE=true` publishes the branch's SDK if it changed. The release is on
GitHub and is never the latest release.

## Set-up

### Secrets (settings in Crow)

| Secret | Needed for |
|---|---|
| `github_app_id`, `github_app_key` | `sdk-release`: OpenRAC's GitHub App (its id and private key, PEM), installed on OpenRAC/OpenRAC with Contents: read and write |
| `forgejo_repo_token` (an organization secret) | `UPLOAD=true` and every release: the `openrac-ci` bot's Forgejo token with repository read and write (it pushes `release/dev` and tags, makes the releases, opens and merges the pull request) |
| `tauri_signing_private_key` (no password) | `SIGN=true` and every release |
| `android_keystore` (base64), `android_keystore_password`, `android_key_password` (the key's alias, `openrac`, is in the workflow) | `SIGN=true` and releases on Android |

A release signs on whatever agent builds it, so the signing keys reach that machine. Give
release secrets only to a repository whose agents you trust.

Crow stops a workflow that names a secret it does not have, so the signed steps run only with
`SIGN=true` (or for a release) and the upload only with `UPLOAD=true` (or for a release).

### Forgejo and GitHub

- The push mirror to GitHub (repository settings, Mirror) copies every branch and tag and
  deletes on GitHub what Forgejo lacks. SDK releases wait up to 20 minutes for it. With an
  administrator's `forgejo_repo_token` CI starts it at once; otherwise set its interval short
  (10 minutes) or tick "sync when commits are pushed". Turn it on only when Forgejo's branches
  are the ones to keep: it overwrites GitHub's.
- `release/dev` and the `launcher-*` and `sdk-v*` tags must not be protected against the
  release bot. Releases must be on for the repository.
- The release pull request merges fast-forward only (master moves to the released commit): allow
  "Fast-forward only" in the repository's merge styles.

### Merge queue

Pull requests into `develop` merge through the queue in `OpenRAC/merge-queue`: click "Merge
when checks succeed". Every 5 minutes it merges up to 10 queued pull requests onto `develop` on
the branch `queue/develop`, which runs the checks the batch's change against `develop` needs
(`tools/ci_scope.py`). Pull requests run no CI of their own. When the checks pass, `develop`
moves to that commit. Set-up: `develop` protected with the required status `queue` and
`openrac-ci` allowed to push; "Autodetect manual merge" on; `OpenRAC/OpenRAC` in the matrix of
`merge-queue/.crow/tick.yaml`.

### Repository settings

- Timeout: 120 minutes, the server's default (`CROW_MAX_PIPELINE_TIMEOUT`). Build trees and
  caches kept on the agent (Caches below) keep a build inside it; the first build on a new agent
  starts cold and may need a second run.
- The Docker agents pull `ubuntu:22.04` and `ubuntu:24.04` from Docker Hub. Log the build box in
  to Docker Hub, or Docker Hub's pull limit stops a run.

### Tools: pixi

The first thing every job does is install its tools and libraries from [`pixi.toml`](../pixi.toml)
at the versions [`pixi.lock`](../pixi.lock) pins (`setup_pixi` in `scripts/lib.sh`); an
environment that is already there is used as it is. Every later command runs in that environment
(`.crow-out/env.sh`), and nothing else: Clang, CMake, Ninja, Python, git, ccache, Node, Rust,
Java, clang-format, tar, and on Linux the GTK, WebKit, SDL, X11, Wayland, audio and Mesa libraries.
The same packages on every agent and backend: local, Docker or Podman. pixi itself is fetched at
a pinned version and checked by SHA-256.

Every image (the clone plugin too) is pinned by digest, and every download by SHA-256. Yarn's
version in `launcher/package.json` carries its SHA-512, which corepack checks.

Nothing goes into the machine or the agent user's home: pixi, its environments and the tools'
downloads (cargo, npm, pip, Yarn) sit in the cache folder (Caches below), git's settings live
only in the job's process. One environment per `pixi.lock`; others unused for a week are removed.
Deleting the cache folder removes everything.

To change a version, edit `pixi.toml` and run `pixi lock`; commit both files.

What no package may carry is installed when missing, the smallest set only:

- macOS: Xcode's Command Line Tools (not Xcode), through `softwareupdate`, for Apple's SDK. The agent's user
  needs password-less `sudo` for that, or install them once by hand (`xcode-select --install`).
- Windows: Visual Studio's C++ compiler for x64 and the Windows 11 SDK, nothing else of Visual
  Studio, through Microsoft's `vs_BuildTools.exe` without a window. Put them in the golden image
  to save the minutes each fresh VM would spend.
- Android: the SDK's command-line tools and the pinned NDK, in the cache (`setup_android_sdk`).

Docker images need nothing: the script adds `curl` and `ca-certificates` with apt in the
throwaway container, only to fetch pixi. The workspace is fixed at `/w/openrac`, because CMake's cache holds
absolute paths.

### Caches

Caches live on the agents, never on the Crow server (its disk is small). The Crow `cache:`
sections are not used.

- Linux, docker or podman: make a folder on the host and mount it into every container at
  `/ci-cache`, in the agent's settings:
  `CROW_BACKEND_DOCKER_VOLUMES=/var/cache/openrac-ci:/ci-cache` (podman:
  `CROW_BACKEND_PODMAN_VOLUMES`). Jobs keep pixi's tools, the Android SDK and ccache there.
- Linux or macOS, local backend: `/var/cache/openrac-ci` if it is writable by the agent's user,
  else `~/.cache/openrac-ci` of that user. Nothing to set up.
- Windows and macOS VMs: a ccache server on the host (`CCACHE_REMOTE` above). A VM cannot see a
  host folder.
- The Windows check (`port-windows`) can also restore the dependency sources, CMake's configure
  results and hostgen's output as tars from the same host (`TAR_CACHE`, default
  `http://GATEWAY:8780`): GET and PUT on `/sources/<name>`, `/prep/<name>` and
  `/hostgen/<name>`, 404 when missing (`tools/tar_cache.py`). Any server that takes GET and PUT
  works. It is optional: without one the build makes everything itself. Only checks use the tars,
  never release builds, and a run saves them only after its build and tests pass.

Dev builds also keep their build folders there (`build/<system>/`, Embree too), so the next
build of a system redoes only what changed: a warm build is a fraction of a cold one. Give the
folder room: about 30 GB per system.

ccache in a shared folder starts at 30 GB; change `max_size` in its `ccache.conf`. A pull
request only reads ccache, so its code cannot leave objects for the builds that ship. Jobs on one
agent take turns while they fill the folder. Without a folder, each run starts from nothing.

### Disc runs

`port-linux` and `port-windows` build each game from its disc when the agent has the image, and
then also run the tests that need a disc. The disc is optional: without a good image the game is
built without one, so every agent works and only the ones with images check more.

Each image has one name: the program's id with `.iso`.

| File | Disc |
|---|---|
| `rac1-pal.iso` | Ratchet & Clank, PAL v2.00 (SCES_509.16) |
| `rac1-pal1.iso` | Ratchet & Clank, PAL v1.00 (SCES_509.16) |
| `rac1-ntsc.iso` | Ratchet & Clank, NTSC-U (SCUS_971.99) |
| `rac1-jp.iso` | Ratchet & Clank, NTSC-J (SCPS_150.37) |
| `rac2-ntsc.iso` | Going Commando, NTSC-U v1.01 (SCUS_972.68) |
| `rac2-ntsc2.iso` | Going Commando, NTSC-U v2.00 (SCUS_972.68) |
| `rac2-pal.iso` | Going Commando, PAL (SCES_516.07) |
| `rac3-ntsc.iso` | Up Your Arsenal, NTSC-U (SCUS_973.53) |
| `rac3-pal.iso` | Up Your Arsenal, PAL (SCES_524.56) |
| `rac4-ntsc.iso` | Deadlocked, NTSC-U (SCUS_974.65) |

Where the job looks, in order (the first good image wins):

1. `OPENRAC_DISCS`: folders, `:` between them (`;` on Windows). Set it in a local agent's
   environment. A container sees only folders mounted into it.
2. `discs` beside the cache folder. This is the default place:
   - Linux docker or podman: `<host cache folder>/discs`, which the containers see as
     `/ci-cache/discs`
   - Windows docker: `<host cache folder>\discs`, which the containers see as `C:\ci-cache\discs`
   - local backend: `/var/cache/openrac-ci/discs`, else `~/.cache/openrac-ci/discs` of the
     agent's user

An image counts only when its size, boot program and SHA-1 match `games/<game>/game.json`
(`python3 tools/ci_discs.py list <folder>` shows what a folder holds). The SHA-1 is read once per
copy and remembered in the cache folder (`disc-checks`). Images may be there for any games and
regions, one or all: each game looks only for its own. A game with no good image (missing, wrong
or damaged) is built without a disc, and the log says why. With a good image a failing build or
test fails the step: it is a bug only the disc shows.

Nothing built from a disc leaves the agent: it uploads nothing and keeps its objects in a ccache
of its own (`ccache-discs`). Any job on that agent can read the disc folder, merge queue batches
too. Windows and macOS VMs cannot see a host folder,
so they never build from a disc.

### Windows agent

The hyperv backend: each run gets a fresh VM from a golden image (Crow's
`contrib/hyperv/build-golden-image.ps1`). Use a Desktop Experience edition. The image needs Git
for Windows, its `bash` on `PATH`, with `git config --system core.autocrlf true`. Everything else
comes from pixi; Visual Studio's compiler and SDK are installed when missing (above).

The guest needs internet access (an internal switch with NAT, `contrib/hyperv/setup-nat-network.ps1`).

The docker backend (process-isolated Windows containers, no VM) runs `port-windows`. The CI names
one image, `openrac-windows-build:ltsc2022`; each agent's owner makes their own image and gives it
that name once (`docker tag <your image> openrac-windows-build:ltsc2022`). The image needs
PowerShell 7 as `pwsh` (Crow runs a step's commands with it) and Git for Windows' `bash` on `PATH`,
with `core.autocrlf true`. Visual Studio's compiler and SDK install when missing, at each run:
put them in the image to save that time. Everything else comes from pixi. For the caches, mount a
host folder at `C:\ci-cache`.

### macOS agent

The tart backend (each run gets a fresh VM cloned from an image, for example
`ghcr.io/cirruslabs/macos-tahoe-xcode`) or the local backend. The machine needs `bash` 4 or
newer first on `PATH` (macOS ships 3.2: `brew install bash`). Everything else comes from pixi;
the Command Line Tools are installed when missing (above).
