// In-app release updater for OpenRAC Launcher. On a desktop it is Tauri's updater; on
// Android the launcher's own (src-tauri/src/android.rs): the release's APK, checked against the
// same key, handed to Android's installer.
import { type DownloadEvent, Update } from "@tauri-apps/plugin-updater";

import {
  type AndroidRelease,
  api,
  type AppInfo,
  inTauri,
  onAndroid,
  onUpdateProgress,
  relaunchApp,
  type UpdateChannel,
  type UpdateCommit,
  type UpdateSource,
} from "./api";

export interface UpdateInfo {
  version: string;
  /** A build of a branch: its commit's short hash (the manifest's `commit`), or empty. */
  commit: string;
  tag: string;
  url: string;
  name: string;
  body: string;
  publishedAt: string;
  /** The bytes to download, or null when it is not known. */
  size: number | null;
  canInstallDirectly: boolean;
  /** The release has no build for this system yet: its build for it failed, and a fixed build or
   *  the next release brings one. Nothing to download until then. */
  missingBuild: boolean;
  /** The channel the player chose when it is the other one than this launcher's: this is that
   *  channel's build, which may be older than this one (a development build going back to the
   *  release). Null on the launcher's own channel. */
  switchTo: UpdateChannel | null;
}

export type UpdateProgressCallback = (progress: {
  stage: "downloading" | "installing" | "ready";
  percent: number;
  downloadedBytes: number;
  totalBytes: number;
}) => void;

/** What src-tauri's launcher_update_check answers when the newer release has no build for this
 *  system (lib.rs, NO_BUILD_FOR_PLATFORM). */
export const NO_BUILD_FOR_PLATFORM = "no build for this platform";

let activeTauriUpdate: Update | null = null;
let activeAndroidRelease: AndroidRelease | null = null;

/** "Later" on the update's window puts that version off for this long: the window opens by itself
 *  again at a start after it, and at once for a newer version. */
export const PUT_OFF_MS = 3 * 24 * 60 * 60 * 1000;

export interface PutOff {
  version: string;
  /** When, in ms since 1970. */
  at: number;
}

/** Whether the window that offers VERSION opens by itself at a start, after PUT_OFF. */
export function offerUpdate(version: string, putOff: PutOff | null, now: number): boolean {
  return putOff?.version !== version || now - putOff.at >= PUT_OFF_MS;
}

const PUT_OFF_KEY = "openrac-update-put-off";

export function readPutOff(): PutOff | null {
  try {
    const kept = JSON.parse(localStorage.getItem(PUT_OFF_KEY) ?? "null") as PutOff | null;

    return kept && typeof kept.version === "string" && typeof kept.at === "number" ? kept : null;
  } catch {
    return null;
  }
}

export function putOffUpdate(version: string, now = Date.now()) {
  try {
    localStorage.setItem(PUT_OFF_KEY, JSON.stringify({ version, at: now } satisfies PutOff));
  } catch {
    // Storage refused (a private window): the window opens again at the next start.
  }
}

/** The version as a player sees it: a build of a branch shows its commit, not its build number,
 *  which only orders the builds (`0.8.0-dev.1234567` with `ab12cd3` is `0.8.0-dev · ab12cd3`). */
export function versionLabel(version: string, commit?: string | null): string {
  const base = /^(.*-dev)\.\d+$/.exec(version)?.[1];

  if (!base) return version;

  return commit ? `${base} · ${commit}` : base;
}

/** The version without its build number: `1.2.1-dev.1040688` is `1.2.1`. */
export function releaseNumber(version: string): string {
  return version.replace(/-dev(\.\d+)?$/, "");
}

/** A build of a branch is numbered by the minutes from here to its commit
 *  (.crow/scripts/dev-build.sh). */
const BUILD_EPOCH_MS = Date.UTC(2025, 0, 1);

/** When VERSION's commit was made, in ms since 1970. Null for a release, and for the builds from
 *  before the move to Forgejo, whose number is only a count. */
export function buildTime(version: string): number | null {
  const minutes = Number(/-dev\.(\d+)$/.exec(version)?.[1] ?? 0);

  return minutes < 100_000 ? null : BUILD_EPOCH_MS + minutes * 60_000;
}

/** core/src/update.rs's is_newer: a pre-release is older than its release, and of two
 *  pre-releases of one version the one whose last number is larger is newer (the builds of a
 *  branch, `0.8.0-dev.10` after `0.8.0-dev.9`). */
export function isNewerVersion(current: string, latest: string): boolean {
  const parse = (v: string): [number[], number | null] => {
    const text = v.replace(/^[^0-9]*/, "");
    const cut = text.search(/[-+]/);
    const core = cut < 0 ? text : text.slice(0, cut);
    const rest = cut < 0 ? "" : text.slice(cut + 1);
    const pre = rest ? parseInt(rest.split(".").pop() ?? "", 10) || 0 : null;
    const parts = core.split(".").map((part) => parseInt(part, 10) || 0);

    return [[parts[0] ?? 0, parts[1] ?? 0, parts[2] ?? 0], pre];
  };
  const [c, cPre] = parse(current);
  const [l, lPre] = parse(latest);

  for (let i = 0; i < 3; i++) {
    if (l[i] !== c[i]) return (l[i] ?? 0) > (c[i] ?? 0);
  }

  if (cPre === null) return false;

  return lPre === null || lPre > cPre;
}

/** OpenRAC's Forgejo, where the releases are (core/src/update.rs, FORGE). Launchers built before
 *  the move read GitHub's. */
export const FORGE = "https://git.openrac.dev";

/** The release that holds a Forgejo repository's Stable `latest.json` (core/src/update.rs). */
const STABLE_TAG = "launcher-stable";

/** The releases of the repository that built this launcher (OpenRAC's when it is not known). */
const DEFAULT_SOURCE: UpdateSource = {
  repository: "OpenRAC/OpenRAC",
  fork: false,
  channel: null,
  manifest: `${FORGE}/OpenRAC/OpenRAC/releases/download/${STABLE_TAG}/latest.json`,
  page: `${FORGE}/OpenRAC/OpenRAC/releases`,
};

/** The release API of SOURCE's server: Forgejo's, else GitHub's (a launcher from before the move). */
function releaseServer(source: UpdateSource): { api: string; host: string; github: boolean } {
  if ([source.page, source.manifest].some((url) => url.startsWith(`${FORGE}/`))) {
    return {
      api: `${FORGE}/api/v1/repos/${source.repository}`,
      host: "git.openrac.dev",
      github: false,
    };
  }

  return {
    api: `https://api.github.com/repos/${source.repository}`,
    host: "github.com",
    github: true,
  };
}

interface ReleaseResponse {
  tag_name?: string;
  html_url?: string;
  name?: string;
  body?: string;
  published_at?: string;
  draft?: boolean;
  prerelease?: boolean;
}

/** core/src/update.rs's offered: a newer build on the launcher's own channel, any other build on
 *  the other channel (SWITCHING), so a development build can go back to an older release. */
export function offeredVersion(current: string, latest: string, switching: boolean): boolean {
  return isNewerVersion(current, latest) || (switching && isNewerVersion(latest, current));
}

/** What the launcher's button says for UPDATE: "Switch to Stable 0.10.0" on the other channel,
 *  "Update 0.10.1" on its own. */
export function updateLabel(update: UpdateInfo): string {
  return update.switchTo
    ? `Switch to ${channelName(update.switchTo)} ${versionLabel(update.version, update.commit)}`
    : `Update ${versionLabel(update.version, update.commit)}`;
}

/** CHANNEL as Settings names it. */
export function channelName(channel: UpdateChannel): string {
  return channel === "dev" ? "Development" : "Stable";
}

/** Whether SOURCE is the other channel than the one BUILT (the source this launcher was built
 *  with) is: src-tauri/src/lib.rs, switching_channel. */
export function switchingChannel(built: UpdateSource, source: UpdateSource): boolean {
  return !!built.channel !== !!source.channel;
}

/** The launcher's own releases are tagged `launcher-v<version>`; the repository publishes others
 *  (the mod SDK's `sdk-v<version>`), and GitHub's "latest" can be one of those. */
const LAUNCHER_TAG = /^launcher-v\d/;

/** A channel's release, `launcher-dev-<branch>`; a version's is `launcher-dev-<version>`. */
const CHANNEL_TAG = /^launcher-dev-[A-Za-z]/;

/** Why GitHub refused RES: its hourly limit for this network (60 requests without a login, shared
 *  with the Mods tab's looks), said plainly with when it lifts, or else its status. */
export function gitHubRefusal(res: Response, where: string, now = Date.now()): string {
  if (
    (res.status === 403 || res.status === 429) &&
    res.headers.get("x-ratelimit-remaining") === "0"
  ) {
    const limit = res.headers.get("x-ratelimit-limit");
    const reset = Number(res.headers.get("x-ratelimit-reset"));
    const minutes = reset > 0 ? Math.max(1, Math.ceil((reset * 1000 - now) / 60_000)) : 60;
    const when = minutes === 1 ? "in a minute" : `in ${minutes} minutes`;
    const of = limit ? ` of ${limit} requests an hour` : "";

    return `GitHub's limit${of} from this network is used up; try again ${when} (${where})`;
  }

  return `GitHub answered ${res.status} (${where})`;
}

/** A Forgejo repository's release tagged TAG, or its newest releases (null). Forgejo sends no CORS
 *  header, so the launcher asks from Rust, outside the web view. */
async function askForge(source: UpdateSource, tag: string | null): Promise<Response> {
  const found = await api.forgeReleases(source.repository, tag);

  return new Response(JSON.stringify(found), { status: found === null ? 404 : 200 });
}

/** The newest release of SOURCE's channel from its server's API, when the updater could not say:
 *  a release with no build for this system, or no updater at all. */
export async function checkRelease(
  currentVersion: string,
  source: UpdateSource = DEFAULT_SOURCE,
  switching = false,
): Promise<UpdateInfo | null> {
  if (!/^[\w.-]+\/[\w.-]+$/.test(source.repository)) return null;
  const server = releaseServer(source);
  // A channel's release says its version in its title, "vX (branch)"; Forgejo's Stable is one too.
  const channel = source.channel ?? (server.github ? null : STABLE_TAG);
  const release = channel ? `tags/${encodeURIComponent(channel)}` : "latest";
  const where = `${server.host}/${source.repository} · ${source.channel ?? "latest release"}`;
  let res: Response;

  try {
    res =
      inTauri && !server.github
        ? await askForge(source, channel)
        : await fetch(`${server.api}/releases/${release}`, {
            headers: { Accept: "application/json" },
            signal: AbortSignal.timeout(4000),
          });
  } catch (e) {
    // Rust answers with the reason, as text.
    const why = typeof e === "string" ? e : `${server.host} could not be reached`;

    throw new Error(`${why} (${where})`, { cause: e });
  }

  // No release where this launcher looks is not "the latest": a fork's builds publish none until
  // it has the update key (TAURI_SIGNING_PRIVATE_KEY), and the player is told so.
  if (res.status === 404) throw new Error(`no release has been published there yet (${where})`);

  if (!res.ok) {
    throw new Error(
      server.github
        ? gitHubRefusal(res, where)
        : `${server.host} answered ${res.status} (${where})`,
    );
  }

  try {
    let data = (await res.json()) as ReleaseResponse;

    // GitHub's latest release that is not the launcher's (the mod SDK's, 1.0.1, was offered to every
    // launcher as "Update 1.0.1"): the newest of the launcher's own releases instead.
    if (!channel && !LAUNCHER_TAG.test(data.tag_name ?? "")) {
      const list = await fetch(`${server.api}/releases?per_page=30`, {
        headers: { Accept: "application/vnd.github.v3+json" },
        signal: AbortSignal.timeout(4000),
      });

      if (!list.ok) throw new Error(`GitHub answered ${list.status} (${where})`);
      const releases = (await list.json()) as ReleaseResponse[];
      const own = releases.find(
        (r) => !r.draft && !r.prerelease && LAUNCHER_TAG.test(r.tag_name ?? ""),
      );

      if (!own) return null;
      data = own;
    }

    const tag = data.tag_name ?? "";
    // A channel's release keeps its tag: its version is in its title, "vX (branch)".
    const cleanVersion = channel
      ? ((data.name ?? "").replace(/^[^0-9]*/, "").split(" ")[0] ?? "")
      : tag.replace(/^[^0-9]*/, "");

    if (offeredVersion(currentVersion, cleanVersion, switching)) {
      return {
        version: cleanVersion,
        commit: "",
        tag,
        // A Forgejo channel's release holds only latest.json: the list of releases instead.
        url: server.github ? (data.html_url ?? source.page) : source.page,
        name: data.name ?? tag,
        body: data.body ?? "",
        publishedAt: data.published_at ?? "",
        size: null,
        canInstallDirectly: false,
        missingBuild: false,
        switchTo: switching ? (source.channel ? "dev" : "stable") : null,
      };
    }

    return null;
  } catch {
    throw new Error(`the release's details could not be read (${where})`);
  }
}

/** The branches of SOURCE's repository with development builds (their channels'
 *  `launcher-dev-<branch>` releases), newest first, as their tags name them: what a fork's player
 *  may follow (Settings). Empty when the server cannot be asked. */
export async function devBranches(source: UpdateSource): Promise<string[]> {
  if (!inTauri) return (await import("./mock")).MOCK_DEV_BRANCHES;
  if (!/^[\w.-]+\/[\w.-]+$/.test(source.repository)) return [];
  const server = releaseServer(source);

  try {
    const res = server.github
      ? await fetch(`${server.api}/releases?per_page=100`, {
          headers: { Accept: "application/json" },
          signal: AbortSignal.timeout(4000),
        })
      : await askForge(source, null);

    if (!res.ok) return [];
    const releases = (await res.json()) as ReleaseResponse[];

    return releases.flatMap((r) =>
      CHANNEL_TAG.test(r.tag_name ?? "") ? [(r.tag_name ?? "").slice(13)] : [],
    );
  } catch {
    return [];
  }
}

/**
 * Checks for updates using the official Tauri updater plugin first.
 * Falls back to the release server's API (checkRelease) only if the updater fails.
 * Null when this launcher is the newest; throws when no release could be found to compare with.
 */
export async function checkForUpdate(
  currentVersion: string,
  source: UpdateSource = DEFAULT_SOURCE,
  channel: UpdateChannel = source.channel ? "dev" : "stable",
  branch: string | null = null,
  switching = false,
): Promise<UpdateInfo | null> {
  if (!inTauri) {
    // The browser preview's own answer (?update, ?latest, ?offline), when it has one.
    const { mockUpdate } = await import("./mock");
    const answer = mockUpdate(currentVersion, switching ? channel : null);

    if (answer instanceof Error) throw answer;
    if (answer !== undefined) return answer;
  }

  if (inTauri && onAndroid) {
    // The chosen channel's manifest in the repository that built it (a fork's) is the one answer:
    // The server's latest release may be another channel's, which this launcher cannot install from.
    activeAndroidRelease = null;
    const release = await api.updateCheck(channel, branch);

    activeAndroidRelease = release;
    if (!release) return null;
    // Android installs no older build over a newer one (its version code): the release is
    // downloaded from its page instead, and installed once this launcher is uninstalled. A
    // development build is always newer (android.rs, update_check, offers no other): installed as
    // any update, also from Stable.
    const older = channel === "stable" && isNewerVersion(release.version, currentVersion);

    return {
      version: release.version,
      commit: release.commit,
      tag: `v${release.version}`,
      url:
        older && !source.channel ? `${source.page}/tag/launcher-v${release.version}` : source.page,
      name: `OpenRAC Launcher v${release.version}`,
      body: release.notes,
      publishedAt: release.date,
      size: release.size,
      canInstallDirectly: !older,
      missingBuild: false,
      switchTo: switching ? channel : null,
    };
  } else if (inTauri) {
    activeTauriUpdate = null;

    try {
      // Asked at the chosen channel's manifest (src-tauri/src/lib.rs, launcher_update_check), not
      // only the one it was built with.
      const found = await api.launcherUpdateCheck(channel, branch);

      if (found) {
        const update = new Update(found);

        activeTauriUpdate = update;

        return {
          version: update.version,
          commit: typeof update.rawJson.commit === "string" ? update.rawJson.commit : "",
          tag: `v${update.version}`,
          url: source.page,
          name: `OpenRAC Launcher v${update.version}`,
          body: update.body ?? "",
          publishedAt: update.date ?? "",
          size: found.size,
          canInstallDirectly: true,
          missingBuild: false,
          switchTo: switching ? channel : null,
        };
      }

      // The updater read the manifest: this launcher is the newest.
      return null;
    } catch (e) {
      if (String(e).includes(NO_BUILD_FOR_PLATFORM)) {
        const release = await checkRelease(currentVersion, source, switching);

        return release && { ...release, missingBuild: true };
      }

      console.warn("Tauri updater check failed, falling back to the release server's API:", e);
    }
  }

  return checkRelease(currentVersion, source, switching);
}

/** One change in an update: a commit, in words a player can read. */
export interface Change {
  hash: string;
  /** What kind of change it is and what it is about: "Fix · Up Your Arsenal". */
  about: string;
  text: string;
}

/** The kinds of Conventional Commits, as the update screen names them. */
const KINDS: Record<string, string> = {
  feat: "New",
  fix: "Fix",
  perf: "Faster",
  docs: "Docs",
  test: "Tests",
  ci: "CI",
  build: "Build",
  refactor: "Cleanup",
  chore: "Upkeep",
};
/** The scopes whose own word says little. */
const SCOPES: Record<string, string> = {
  rac1: "Ratchet & Clank",
  rac2: "Going Commando",
  rac3: "Up Your Arsenal",
  rac4: "Deadlocked",
  sdk: "Mod SDK",
  ci: "CI",
  deps: "Dependencies",
};
const capital = (text: string) => text.replace(/^./, (c) => c.toUpperCase());

/** A commit as a change. Null for the merge a release is made of. */
function readChange({ hash, subject }: UpdateCommit): Change | null {
  if (/^(chore\(release\)|Merge )/.test(subject)) return null;
  const [, kind = "", scope = "", rest = subject] =
    /^([a-z]+)(?:\(([^)]+)\))?!?: (.+)$/.exec(subject) ?? [];
  const known = KINDS[kind];

  return {
    hash,
    about: known ? [known, SCOPES[scope] ?? capital(scope)].filter(Boolean).join(" · ") : "",
    // The pull request's number says nothing to a player.
    text: capital((known ? rest : subject).replace(/ \(#\d+\)$/, "")),
  };
}

/** What a build is found by in its repository: its commit, else its release's tag. */
function buildRef(version: string, commit: string | null): string {
  if (commit) return commit;

  return version.includes("-dev") ? `launcher-dev-${version}` : `launcher-v${version}`;
}

/** Core's update.rs lists no more commits than this. */
const MOST_COMMITS = 100;

/** The last update's commits, kept: the ones between two builds never change, so the server is asked
 *  once for an update, however often the launcher starts before it is installed. */
const COMMITS_KEY = "openrac-update-commits";

function keptCommits(of: string): UpdateCommit[] | null {
  try {
    const kept = JSON.parse(localStorage.getItem(COMMITS_KEY) ?? "null") as {
      of: string;
      commits: UpdateCommit[];
    } | null;

    return kept?.of === of && kept.commits.every((c) => c.hash && c.subject) ? kept.commits : null;
  } catch {
    return null;
  }
}

/** What UPDATE changes in the launcher INFO describes, newest first; ALL of it, or only the newest.
 *  Nothing when it cannot be told: another channel's build, a server other than Forgejo, or no
 *  answer. */
export async function updateChanges(
  update: UpdateInfo,
  info: AppInfo,
): Promise<{ list: Change[]; all: boolean }> {
  const nothing = { list: [], all: true };

  if (update.switchTo || releaseServer(info.updates).github) return nothing;
  const from = buildRef(info.version, info.commit);
  const to = buildRef(update.version, update.commit);
  const of = `${info.updates.repository} ${from} ${to}`;
  let commits = keptCommits(of);

  if (!commits) {
    try {
      commits = await api.forgeCommits(info.updates.repository, from, to);
    } catch (e) {
      console.warn("The update's commits could not be read:", e);

      return nothing;
    }

    try {
      localStorage.setItem(COMMITS_KEY, JSON.stringify({ of, commits }));
    } catch {
      // Storage refused (a private window): asked again at the next start.
    }
  }

  return {
    list: commits.map(readChange).filter((change) => change !== null),
    all: commits.length < MOST_COMMITS,
  };
}

async function checkBundledPython() {
  if (await api.launcherPythonBusy()) {
    throw new Error(
      "OpenRAC's Python is still in use. Finish or close mod tools such as Import Looks before updating",
    );
  }
}

/**
 * Downloads and installs the update in-place, then restarts the application.
 */
export async function installUpdate(onProgress?: UpdateProgressCallback): Promise<void> {
  if (!inTauri) {
    const { mockInstall } = await import("./mock");

    await mockInstall(onProgress);

    return;
  }

  if (onAndroid && activeAndroidRelease) {
    await installAndroidUpdate(activeAndroidRelease, onProgress);

    return;
  }

  const update = activeTauriUpdate;

  if (!update) {
    throw new Error("No downloaded update available to install");
  }

  let totalBytes = 0;
  let downloadedBytes = 0;

  await checkBundledPython();
  await update.download((event: DownloadEvent) => {
    if (event.event === "Started") {
      totalBytes = event.data.contentLength ?? 0;
      onProgress?.({
        stage: "downloading",
        percent: 0,
        downloadedBytes: 0,
        totalBytes,
      });
    } else if (event.event === "Progress") {
      downloadedBytes += event.data.chunkLength;
      const percent =
        totalBytes > 0 ? Math.min(100, Math.round((downloadedBytes / totalBytes) * 100)) : 0;

      onProgress?.({
        stage: "downloading",
        percent,
        downloadedBytes,
        totalBytes,
      });
    } else {
      onProgress?.({
        stage: "installing",
        percent: 100,
        downloadedBytes,
        totalBytes,
      });
    }
  });

  // A tool can start while the package downloads. Check again before
  // Tauri exits the launcher and hands the update to the installer.
  await checkBundledPython();
  await update.install();

  onProgress?.({
    stage: "ready",
    percent: 100,
    downloadedBytes,
    totalBytes,
  });

  await relaunchApp();
}

/** Android: the APK is downloaded and checked, then Android's installer asks the player to confirm
 *  and restarts the launcher itself; "ready" here means that dialog is up. */
async function installAndroidUpdate(
  release: AndroidRelease,
  onProgress?: UpdateProgressCallback,
): Promise<void> {
  const off = await onUpdateProgress(({ downloaded, total }) => {
    const percent = total > 0 ? Math.min(100, Math.round((downloaded / total) * 100)) : 0;

    onProgress?.({ stage: "downloading", percent, downloadedBytes: downloaded, totalBytes: total });
  });

  try {
    await api.updateInstall(release.url, release.signature);
  } finally {
    off();
  }

  onProgress?.({ stage: "ready", percent: 100, downloadedBytes: 0, totalBytes: 0 });
}
