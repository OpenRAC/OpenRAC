# Releasing the OpenRAC Launcher

How the OpenRAC Launcher is released for every system (Windows, Linux, macOS, Android). Releases
are made on Crow CI and published on [Forgejo's releases](https://git.openrac.dev/OpenRAC/OpenRAC/releases),
where the updater reads them. Launchers from before the move read GitHub's `latest.json`, which
names files on Forgejo.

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
The games are the dev release's own files: nothing is built twice and nothing is committed or
tagged by hand. It runs on Crow CI ([.crow/README.md](../../.crow/README.md)).

1. Make a dev release first (section 3) and let it merge. Write
   `launcher/release-notes/X.Y.Z.md` on `develop` before it, if the release should have
   hand-written notes.
2. In Crow, **Run pipeline** on any branch with `STABLE_VERSION=X.Y.Z`. Set `DRY_RUN=true` the
   first time: it stops at the draft release.
3. Each system's build checks the version (X.Y.Z, newer than every `launcher-v` tag, the next
   patch, minor or major unless `ALLOW_SKIP=true`), checks out the commit of the dev build that
   `launcher-dev-develop` names, takes that dev build's games (`openrac-games-<system>.tar`,
   `tools/release_copy.py`, every file's hash checked), sets the version in the launcher's four
   files in its checkout (`tools/launcher_version.py`) and builds only the launcher. The
   installers go on the draft release `launcher-vX.Y.Z`.
4. `stable-release` adds `latest.json` and the notes: `launcher/release-notes/X.Y.Z.md` from
   the dev release's commit, or else the commits since the last release. Edit them on the draft
   if needed.
5. To publish a dry run's draft, run a pipeline again with the same version, `DRY_RUN=false`,
   and only the `stable-release` workflow. It tags the dev release's commit, publishes the draft
   and points the Stable channel (`launcher-stable`) at it. The tag starts `sdk-release`, which publishes `sdk-v1.N.0` if the mod interface grew
   ([MOD_API.md](../../docs/port/MOD_API.md#versions)).

Every step can run again: a run after a failure goes on from where it stopped, and a published
release is never changed. No version is committed: `scripts/dev_version.sh` starts the next dev
builds after the latest `launcher-v` tag.

---

## 3. Dev releases and what CI builds

1. **A dev release**: in Crow, run a pipeline on `develop` with `DEV_RELEASE=true`. It makes the
   branch `release/dev` (a snapshot of `develop` with `master` merged in by `-s ours`, so it never
   conflicts) and the pull request to `master` listing what changed. Do not merge it by hand.
   The push builds every system and runs every check. When all pass, `release-publish`
   publishes the release `launcher-dev-X.Y.Z-dev.N` as a pre-release, points the
   Development channel (`launcher-dev-develop`) at it and merges the pull request. If anything
   fails, nothing is published and nothing merges.

2. **One build per system** (`.crow/dev-build-*.yaml`, `.crow/scripts/dev-build.sh`), each
   building the games and the copy of OpenRAC the installer carries, then the installer:
   - **Windows** (a Hyper-V VM): NSIS (`.exe`) and MSI.
   - **Linux x86_64** (Ubuntu 22.04 in Docker, glibc 2.35): `.deb`, `.rpm` and `.AppImage`.
   - **macOS** (a Tart VM or a Mac): a universal `.dmg` and `.app.tar.gz`.
   - **Android**: the port with the NDK (`tools/build_android.py --no-apk`), then the APK,
     signed with the launcher's Android key (secrets `android_keystore`,
     `android_keystore_password`, `android_key_password`; the alias `openrac` is in the workflow).
     `python3 tools/android_keystore.py` makes the key once and prints the three values.

   Each build signs its update archives (and the APK) with minisign
   (`tauri_signing_private_key`). Build trees and ccache stay on the agent between runs.

3. **`latest.json`** (`tools/updater_manifest.py`) has an entry per installer, so each launcher
   updates with the kind it was installed from:
   - `windows-x86_64-nsis`, `windows-x86_64-msi`
   - `linux-x86_64-appimage`, `linux-x86_64-deb`, `linux-x86_64-rpm`
   - `darwin-x86_64-app`, `darwin-aarch64-app`
   - `android-aarch64` (read by the Android launcher's own updater, `launcher/core/src/update.rs`)

   A dev build's also names its commit. The release text is what the update prompt shows. The
   prompt opens by itself when a launcher finds the update at start (unless a game is running);
   "Later" puts that version off for three days (`src/lib/updates.ts`, `offerUpdate`).

4. **Channels.** A channel is a release that holds only `latest.json`: a stable launcher reads
   `launcher-stable`, a dev build `launcher-dev-develop`. Each channel keeps its newest two
   versions. The player can switch in Settings. On its own channel a launcher only
   takes a newer build; on the other channel it is offered that channel's build whatever its
   version (`update.rs`, `offered`), so a development build can go back to the older latest
   release ("Switch to Stable X.Y.Z"). A desktop installs it in place; Android installs no lower
   version code over a higher one, so its launcher sends the player to the release's APK, to
   install once the launcher is uninstalled (keeping its data).

   A dev build is `X.Y.Z-dev.N`: `N` is the minutes from 2025-01-01 UTC to its commit time, so a
   newer commit is always a newer build. `X.Y.Z` is the next patch after the newer of
   `tauri.conf.json`'s version and the latest `launcher-v` tag (`scripts/dev_version.sh`). The
   APK carries `X.Y.Z-dev.N` and the version code 1,000,000,000 + N; the desktop packages keep
   `X.Y.Z` (an MSI takes no `-dev`, an RPM no `-`) and carry `dev.N` and the commit in the
   program (`OPENRAC_LAUNCHER_BUILD`, `OPENRAC_LAUNCHER_COMMIT`). The launcher shows
   `X.Y.Z-dev · <commit>`.

---

## 4. After publishing, and taking it back

1. **Check the live updater manifest**:
   ```bash
   curl -sSfL "https://git.openrac.dev/OpenRAC/OpenRAC/releases/download/launcher-stable/latest.json"
   ```
   Its `version` is `X.Y.Z`, and its URLs have dots instead of spaces (the upload turns spaces in
   file names into dots, e.g. `OpenRAC.Launcher_X.Y.Z_amd64.AppImage`).
2. **A bad release**: run `python3 tools/forge_release.py rollback launcher-stable` (or
   `launcher-dev-develop`) with `FORGEJO_REPO_TOKEN` set. The channel goes back to its previous
   version, so new installs and updates get that one (installed launchers do not
   go back). Then fix it on `develop`, make a dev release, and release `X.Y.(Z+1)`.

---

## 5. Common Pitfalls & Notes

- **Spaces in filenames**: the upload (`tools/forge_release.py`) turns spaces into dots, and
  `tools/updater_manifest.py` names the files the same way.
- **The Android key**: Android installs an update only over an APK signed with the same key, so
  the keystore in `ANDROID_KEYSTORE` (base64 of a `.jks`, made once with
  `keytool -genkeypair -v -keystore openrac.jks -keyalg RSA -keysize 4096 -validity 10000 -alias openrac`)
  must never change: keep a copy offline. An APK built without it installs, but does not update
  an installed launcher, nor update to one.
- **Minisign key formatting**: the key is trimmed of spaces and newlines before Tauri reads it.
  `dev-build.sh` does it, through a temporary file it deletes afterwards.
