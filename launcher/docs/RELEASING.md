# Releasing the OpenRAC Launcher

This document describes the complete procedure for releasing a new version of the OpenRAC Launcher across all supported platforms (Windows, Linux x86_64, Linux ARM64, macOS Universal) and publishing the update to the GitHub Releases updater feed.

---

## 1. Pre-Release Verification

Before a stable release, these pass (CI runs them too):

```bash
# Launcher tests and lints
cd launcher
yarn install --immutable
yarn verify
cargo fmt --all --check
cargo test -p openrac-launcher-core
cd ..

# Repository tools and editor tests
python3 -m unittest discover -s tools
python3 -m unittest discover -s editor
```

Ensure your working directory is clean (`git status`).

---

## 2. Stable release

A stable release is the current dev release, with the launcher built again for a new version.
The games are the dev release's own files: nothing is built twice and nothing is pushed by hand
(`.github/workflows/stable-release.yml`).

1. Make a dev release first (Actions, `dev_release`), and let it merge. Write
   `launcher/release-notes/X.Y.Z.md` on `develop` before it, if the release should have
   hand-written notes.
2. Actions, `stable_release`, Run workflow, from `develop`. Give the version `X.Y.Z`. Leave
   **Dry run** ticked the first time: it stops at the draft release.
3. **preflight** checks the version (X.Y.Z, newer than every `launcher-v` tag, the next patch,
   minor or major unless **allow_skip**) and the dev release (green, on `master`, the same run in
   its tag and its `latest.json`, the games of all five systems still kept). Any failure stops
   here, before anything is made.
4. **build** runs `launcher.yml` for every system: it takes the dev release's commit and games
   (`openrac-copy-<system>`, `tools/release_copy.py`), checks every file's hash, sets the version
   in the launcher's four files in its checkout (`tools/launcher_version.py`) and builds only the
   launcher.
5. **draft** puts the installers, `latest.json` and the notes on the draft release
   `launcher-vX.Y.Z`. The notes are `launcher/release-notes/X.Y.Z.md` from the dev release's
   commit, or else the commits since the last release. Edit them on the draft if needed.
6. Run it again without **Dry run**. **publish** waits for approval (the `stable` environment),
   then tags the dev release's commit with `DEV_RELEASE_TOKEN` and makes the draft the latest
   release. The tag starts `sdk.yml`, which publishes `sdk-v1.N.0` if the mod interface grew
   ([MOD_API.md](../../docs/port/MOD_API.md#versions)).

Every step can run again. A draft is made again; a tag already on the same commit is kept; a tag
on another commit stops the run. No version is committed: `scripts/dev_version.sh` starts the
next dev builds after the latest `launcher-v` tag.

Set up once: the environment `stable` (Settings, Environments) with a required reviewer and only
`develop` allowed, and the secret `DEV_RELEASE_TOKEN` (a fine-grained token with Contents and
Workflows write).

---

## 3. What CI does

1. **One `installer` job per system** (`launcher.yml`, a matrix row), each building the game
   and the copy of OpenRAC the installer carries straight into the launcher's resources, then
   the installer (a stable release takes the dev release's copy instead):
   - **Windows** (`windows-latest`): `openrac-rac1-pal.exe` with a standalone Python; NSIS
     (`.exe`) and MSI.
   - **Linux x86_64** (`ubuntu-22.04`): the game against LLVM 19's libc++ (glibc 2.35
     compatible); `.deb`, `.rpm` (zstd) and `.AppImage`.
   - **Linux ARM64** (`ubuntu-24.04-arm`): the same for `aarch64`.
   - **macOS** (`macos-latest`): the game for Apple silicon; a universal `.dmg` and `.app.tar.gz`.
   - **Android** (`ubuntu-latest`): the port with the runner's NDK (`tools/build_android.py
--no-apk`), then the debug APK, signed with the launcher's Android key (the
     `ANDROID_KEYSTORE`, `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS` and
     `ANDROID_KEY_PASSWORD` secrets; without them, the runner's debug key, new each run, so
     that APK installs over no earlier one: Android refuses an update of another key).
     `python3 tools/android_keystore.py` makes the key once and prints the four secrets; the
     run's summary shows the APK's certificate, and warns when the secrets are missing.

   Kept between runs: hostgen's output (skipped when its inputs are unchanged), CMake's
   configuration (its cache, without the objects), ccache, the Rust dependencies
   (Swatinem/rust-cache, saved by a job that succeeded) and Gradle's. The Linux games are
   carried without their debug info, and the launcher is built without LTO across crates.
   Each row signs its update archives (and the APK) with minisign (`TAURI_SIGNING_PRIVATE_KEY`).

2. **Stable release** (`stable-release.yml`), after every row:
   - Runs `tools/updater_manifest.py` to produce `latest.json`, an entry per installer, so each
     launcher updates with the kind it was installed from:
     - `windows-x86_64-nsis`, `windows-x86_64-msi`
     - `linux-x86_64-appimage`, `linux-x86_64-deb`, `linux-x86_64-rpm`
     - `linux-aarch64-appimage`, `linux-aarch64-deb`, `linux-aarch64-rpm`
     - `darwin-x86_64-app`, `darwin-aarch64-app`
     - `android-aarch64` (read by the Android launcher's own updater, `launcher/core/src/update.rs`)
   - Creates a draft release titled `vX.Y.Z` with all installer assets and signatures.
     Its text (which the launcher's update prompt shows) is `launcher/release-notes/X.Y.Z.md`,
     or the commits since the last release, then the dev release it comes from.
     The prompt opens by itself when a launcher finds the update at start (unless a game is
     running); "Later" puts that version off for three days (`src/lib/updates.ts`, `offerUpdate`).

3. **Development channel** (a build of a branch, here or in a fork; not a stable release, not a pull
   request). A dev release is started by hand: Actions, `dev_release`, Run workflow
   (`.github/workflows/dev-release.yml`). It opens a pull request from a snapshot of `develop`
   (branch `release/dev`, with `master` merged in by `-s ours`, so it never conflicts) to `master`
   listing what changed. The pull request runs only the lint. Add it to the merge queue
   ("Merge when ready"): master's queue builds everything (hostgen, every game in every version,
   Windows, every system's installers), puts the installers on `launcher-dev-develop` (the
   Development channel below) once every check is green, and then merges. If anything fails, it
   does not merge and nothing is published. Another branch builds by hand (Run workflow). The
   `publish_dev_channel` job replaces the pre-release `launcher-dev-<branch>` with every
   system's installers, their signatures and a `latest.json` of version `X.Y.Z-dev.<run>`. The
   launchers built from a branch read that pre-release; a stable release's reads the
   repository's latest release. Either way the updater asks the repository that built it
   (`github.repository`), so a fork's builds update from the fork's releases with no setting.
   The player can switch channels in Settings: Stable (the latest release, tagged on `master`) or
   Development (`launcher-dev-develop`, the builds of `develop`, for OpenRAC's own launcher
   whatever branch it was built from; `update.rs`, `DEV_BRANCH`). A fork's launcher follows the
   branch it was built from (`develop` for a release's build) and can pick another branch of the
   fork (Settings, Branch). On its own channel a launcher only takes a newer build; on the other
   channel it is offered that channel's build whatever its version (`update.rs`, `offered`), so a
   development build switches back to the older latest release ("Switch to Stable X.Y.Z"). A
   desktop installs it in place; Android installs no lower version code over a higher one, so its
   launcher sends the player to the release's APK on GitHub, to install once the launcher is
   uninstalled (keeping its data). Development stays ahead of the latest release by itself:
   a branch's builds take the next patch after the newer of `tauri.conf.json`'s version and the
   latest `launcher-v` tag (`scripts/dev_version.sh`). The APK carries `X.Y.Z-dev.<run>` as its version; the
   desktop packages keep `X.Y.Z` (an MSI takes no `-dev`, an RPM no `-`) and carry the run in the
   program (`OPENRAC_LAUNCHER_BUILD`, which their updater compares with).
   A fork needs its own `TAURI_SIGNING_PRIVATE_KEY` (and, when its key is not the project's,
   the repository variable `TAURI_UPDATER_PUBKEY` with the public key) and an
   `ANDROID_KEYSTORE`; without the signing key no update is published.

Monitor the CI status:

```bash
gh run list --workflow=launcher.yml --limit 3
```

---

## 4. After publishing, and taking it back

1. **Check the live updater manifest**:
   ```bash
   curl -sSfL "https://github.com/OpenRAC/OpenRAC/releases/latest/download/latest.json"
   ```
   Its `version` is `X.Y.Z`, and its URLs have dots instead of spaces (GitHub turns spaces in
   file names into dots, e.g. `OpenRAC.Launcher_X.Y.Z_amd64.AppImage`).
2. **A bad release** is never deleted or moved: players may have it. Make the previous one the
   latest again, so new installs and updates get it (installed launchers do not go back):
   ```bash
   gh release edit launcher-vPREVIOUS --latest
   ```
   Then fix it on `develop`, make a dev release, and release `X.Y.(Z+1)`.

---

## 5. Common Pitfalls & Notes

- **Spaces in filenames**: GitHub Releases replaces spaces with dots when files are uploaded. `tools/updater_manifest.py` sanitizes URLs with `.replace(" ", ".")` to prevent 404 Not Found errors in the in-app updater.
- **The Android key**: Android installs an update only over an APK signed with the same key, so
  the keystore in `ANDROID_KEYSTORE` (base64 of a `.jks`, made once with
  `keytool -genkeypair -v -keystore openrac.jks -keyalg RSA -keysize 4096 -validity 10000 -alias openrac`)
  must never change: keep a copy offline. An APK built without it (a fork's run) installs, but
  does not update an installed launcher, nor update to one.
- **Minisign key formatting**: `TAURI_SIGNING_PRIVATE_KEY` secret must be trimmed of trailing newlines before passing to Tauri CLI. The CI workflow handles this automatically via a temporary file in `$RUNNER_TEMP/updater.key`.
