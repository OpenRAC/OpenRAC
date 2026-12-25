// The browser preview's stand-in for the Rust side (`yarn dev` without
// Tauri). It reads the same files the desktop app reads (games/*/game.json,
// progress/summary.json, launcher/actions.json, bundled at build time), so
// the preview shows the real games and actions; the disc and tool states
// are made up, and jobs print a few lines and succeed.
//
// Add a case here for every new command in api.ts.
import summaryFile from "../../../progress/summary.json";
import actionsFile from "../../actions.json";
import packageFile from "../../package.json";
import type { AppInfo, DiscScan, GpuDriver, GpuDrivers } from "./api";
import { onAndroid } from "./api";
import type { ActionView } from "./generated/ActionView";
import type { Applied } from "./generated/Applied";
import type { BuildInfo } from "./generated/BuildInfo";
import type { Check } from "./generated/Check";
import type { Config } from "./generated/Config";
import type { ControlsScope } from "./generated/ControlsScope";
import type { ControlsView } from "./generated/ControlsView";
import type { Detected } from "./generated/Detected";
import type { Differences } from "./generated/Differences";
import type { DifferenceView } from "./generated/DifferenceView";
import type { DiscRow } from "./generated/DiscRow";
import type { EditorInstall } from "./generated/EditorInstall";
import type { EditorState } from "./generated/EditorState";
import type { ExportedSaves } from "./generated/ExportedSaves";
import type { GameView } from "./generated/GameView";
import type { InstallPlace } from "./generated/InstallPlace";
import type { InstallState } from "./generated/InstallState";
import type { InterfaceRun } from "./generated/InterfaceRun";
import type { InterfaceRunsView } from "./generated/InterfaceRunsView";
import type { JobEvent } from "./generated/JobEvent";
import type { Library } from "./generated/Library";
import type { ModLoadSummary } from "./generated/ModLoadSummary";
import type { ModProfile } from "./generated/ModProfile";
import type { ModSources } from "./generated/ModSources";
import type { PackView } from "./generated/PackView";
import type { Pcsx2PackCheck } from "./generated/Pcsx2PackCheck";
import type { Pcsx2PackView } from "./generated/Pcsx2PackView";
import type { Platform } from "./generated/Platform";
import type { PluginInstalled } from "./generated/PluginInstalled";
import type { PluginStatus } from "./generated/PluginStatus";
import type { PluginView } from "./generated/PluginView";
import type { Progress } from "./generated/Progress";
import type { Rac2ExtraFields } from "./generated/Rac2ExtraFields";
import type { Rac2ExtraView } from "./generated/Rac2ExtraView";
import type { Rac2ExtraWriteResult } from "./generated/Rac2ExtraWriteResult";
import type { Rac2SaveFields } from "./generated/Rac2SaveFields";
import type { Rac2SaveView } from "./generated/Rac2SaveView";
import type { Rac2WriteResult } from "./generated/Rac2WriteResult";
import type { Rac3SaveFields } from "./generated/Rac3SaveFields";
import type { Rac3SaveView } from "./generated/Rac3SaveView";
import type { Rac3WriteResult } from "./generated/Rac3WriteResult";
import type { RemoteInstalled } from "./generated/RemoteInstalled";
import type { RemotePreview } from "./generated/RemotePreview";
import type { ReportEntry } from "./generated/ReportEntry";
import type { ResetDone } from "./generated/ResetDone";
import type { ResetPreview } from "./generated/ResetPreview";
import type { Review } from "./generated/Review";
import type { SaveArchiveSlot } from "./generated/SaveArchiveSlot";
import type { SaveChange } from "./generated/SaveChange";
import type { SaveCopySource } from "./generated/SaveCopySource";
import type { SaveFields } from "./generated/SaveFields";
import type { SaveImportPreview } from "./generated/SaveImportPreview";
import type { SaveView } from "./generated/SaveView";
import type { Scope } from "./generated/Scope";
import type { Shared } from "./generated/Shared";
import type { SharePreview } from "./generated/SharePreview";
import type { Started } from "./generated/Started";
import type { StoragePart } from "./generated/StoragePart";
import type { StorageView } from "./generated/StorageView";
import type { TexturePackView } from "./generated/TexturePackView";
import type { TitleBarView } from "./generated/TitleBarView";
import type { UpdateChannel } from "./generated/UpdateChannel";
import type { VersionStatus } from "./generated/VersionStatus";
import type { VersionView } from "./generated/VersionView";
import type { WantedMod } from "./generated/WantedMod";
import type { WindowButton } from "./generated/WindowButton";
import type { WriteResult } from "./generated/WriteResult";
import {
  mockControlsCopy,
  mockControlsReset,
  mockControlsResetPlayer,
  mockControlsResetPlayers,
  mockControlsSet,
  mockControlsView,
} from "./mockControls";
import { mockEnhanced } from "./mockEnhanced";
import { mockFilePlaces, mockResetShortcuts, mockSetShortcut, mockShortcuts } from "./mockFiles";
import {
  mockApply,
  mockAutoUpdate,
  mockIndex,
  mockIndexView,
  mockLastUpdate,
  mockParse,
  mockResolve,
  mockUpdates,
} from "./mockIndex";
import { mockPlayerAccount, type MockPlayerRequest, mockPlayerSocial } from "./mockPlayer";
import { mockRac2Extra, mockWriteRac2Extra } from "./mockRac2Extra";
import type { UpdateInfo, UpdateProgressCallback } from "./updates";

// ---- the files, as the Rust side parses them --------------------------------------

interface RawAction {
  id: string;
  label: string;
  description?: string;
  kind: ActionView["kind"];
  area?: ActionView["area"];
  state?: ActionView["state"];
  program?: string;
  args?: string[];
  platforms?: Platform[];
  requires?: string[];
  artifact?: string;
  detached?: boolean;
  docs?: string;
  todo?: string;
  developer?: boolean;
  warning?: string;
}

interface RawVersion {
  region?: string;
  serial?: string;
  disc?: { file: string; size?: number; sha1?: string; version?: string };
  boot?: { file: string; size?: number; sha1?: string; version?: string };
  inputs?: { from: string; path: string; target?: string }[];
  target?: string;
  setup?: string;
  build?: { host?: string; readme?: string };
  source?: { name: string; repo: string; license?: string; commit?: string; date?: string };
}

interface RawGame {
  id: string;
  title: string;
  year?: number;
  short?: string;
  titles?: Record<string, string>;
  versions: Record<string, RawVersion>;
}

type RawSummary = Record<
  string,
  {
    progress: {
      matched_code: number;
      total_code: number;
      matched_functions: number | null;
      total_functions: number | null;
      fuzzy_percent: number | null;
      percent: number;
      date: string | null;
    } | null;
    note?: string;
  }
>;

const manifests = import.meta.glob<RawGame>("../../../games/*/game.json", {
  eager: true,
  import: "default",
});

/** port/game/<game>/differences.json, as core/src/differences.rs reads it. */
interface RawDifferences {
  game: string;
  differences: (Omit<DifferenceView, "on" | "refs" | "setting" | "group"> & {
    group?: DifferenceView["group"];
    discs: string[];
    refs?: string[];
    setting?: { key: string; default: boolean };
  })[];
}
const differenceLists = import.meta.glob<RawDifferences>("../../../port/game/*/differences.json", {
  eager: true,
  import: "default",
});
/** The preview's settings files: `rac1/pal` -> key -> on. */
const fixValues = new Map<string, Map<string, boolean>>();

function mockDifferences(game: string, version: string): Differences {
  const list = Object.values(differenceLists).find((l) => l.game === game);
  const values = fixValues.get(`${game}/${version}`) ?? new Map<string, boolean>();

  return {
    game,
    version,
    settingsFile: `~/.local/share/openrac/settings/${game}-${version}.ini`,
    entries: (list?.differences ?? [])
      .filter((d) => d.discs.includes(version))
      .map((d) => ({
        id: d.id,
        kind: d.kind,
        group: d.group ?? null,
        name: d.name,
        original: d.original,
        port: d.port,
        refs: d.refs ?? [],
        setting: d.setting ?? null,
        on: d.setting ? (values.get(d.setting.key) ?? d.setting.default) : null,
      })),
  };
}

const actions = actionsFile as {
  repository: RawAction[];
  versions: Record<string, RawAction[] | undefined>;
};

/** OpenRAC Editor in the preview: downloaded unless ?noeditor (core/src/editor_install.rs). */
let editorChosen = false;
let editorInstalled = !(
  typeof location !== "undefined" && new URLSearchParams(location.search).has("noeditor")
);

/** The steps OpenRAC Editor's manifest (openrac/editor.json, in its own repository) brings a
 *  version, as the preview has them: the levels read, opened and, for Ratchet & Clank's two main
 *  discs, packed back. */
function editorActions(key: string): RawAction[] {
  if (!editorInstalled || !actions.versions[key]?.some((a) => a.id === "assets-export")) return [];
  const projects = `assets/levels/${key}`;
  const base = { kind: "edit" as const, area: "editor" as const, state: "unverified" as const };
  const list: RawAction[] = [
    {
      ...base,
      id: "editor-extract",
      label: "Extract the levels",
      program: "{python}",
      requires: ["disc", "python", "editor"],
    },
    {
      ...base,
      id: "editor-reexport",
      label: "Rebuild your level projects",
      program: "{python}",
      requires: ["disc", "python", "editor"],
    },
    {
      ...base,
      id: "editor-preview",
      label: "Preview a level in OpenRAC Editor",
      program: "{editor}",
      detached: true,
      requires: ["editor", "artifact"],
      artifact: `${projects}/level_{level}/project.godot`,
    },
    {
      ...base,
      id: "editor-import",
      label: "Import a level into OpenRAC Editor",
      program: "{editor}",
      requires: ["editor", "artifact"],
      artifact: `${projects}/level_{level}/project.godot`,
    },
    {
      ...base,
      id: "editor-open",
      label: "Open a level in OpenRAC Editor",
      program: "{editor}",
      detached: true,
      requires: ["editor", "artifact"],
      artifact: `${projects}/level_{level}/project.godot`,
    },
  ];

  if (key === "rac1/pal" || key === "rac1/ntsc") {
    list.push({
      ...base,
      id: "editor-pack",
      label: "Pack your edited levels",
      program: "{python}",
      requires: ["disc", "python", "artifact"],
      artifact: `${projects}/level_00/project.godot`,
    });
    list.push({
      ...base,
      id: "editor-new-planet",
      label: "Add as a new planet",
      program: "{python}",
      requires: ["disc", "python", "artifact", "editor"],
      artifact: `${projects}/level_{level}/project.godot`,
    });
  }

  return list;
}

/** A version's actions: its own and OpenRAC Editor's. */
const versionActions = (key: string): RawAction[] => [
  ...(actions.versions[key] ?? []),
  ...editorActions(key),
];
const summary = summaryFile as RawSummary;

// ---- made-up state -------------------------------------------------------------------

const previewParams = new URLSearchParams(typeof location === "undefined" ? "" : location.search);
const platform: Platform = onAndroid
  ? "android"
  : previewParams.has("macos")
    ? "macos"
    : previewParams.has("windows")
      ? "windows"
      : "linux";

/** The title bar the preview draws (titleBar.svelte.ts): the launcher's, unless ?systembar.
 *  ?layout= is a GNOME button layout ("appmenu:minimize,maximize,close"); ?win10 is Windows 10. */
function mockTitleBar(): TitleBarView {
  const layout = previewParams.get("layout") ?? "appmenu:close";
  const side = (part: string): WindowButton[] =>
    part
      .split(",")
      .map((b) => b.trim())
      .filter((b): b is WindowButton => b === "minimize" || b === "maximize" || b === "close");
  const [start = "", end = ""] = layout.split(":");

  return {
    custom: platform !== "android" && !previewParams.has("systembar"),
    platform,
    layout:
      platform === "windows"
        ? { start: [], end: ["minimize", "maximize", "close"] }
        : platform === "macos"
          ? { start: ["close", "minimize", "maximize"], end: [] }
          : { start: side(start), end: side(end) },
    windows11: !previewParams.has("win10"),
    restart: false,
  };
}

/** ?android: the Android launcher's GPU driver packages. */
const turnip: GpuDriver = {
  id: "Turnip-25.2.0",
  name: "Turnip",
  description: "Mesa's open-source Vulkan driver for Adreno",
  author: "Mesa",
  version: "25.2.0",
  vendor: "Mesa",
  driverVersion: "Vulkan 1.4",
  minApi: 28,
  library: "vulkan.ad07XX.so",
};
let gpu: GpuDrivers = {
  drivers: [turnip],
  selected: null,
  device: { model: "Google Pixel (preview)", api: 35, soc: "Qualcomm SM8650", gpu: "adreno" },
};

// The launcher's update channels (core/src/update.rs): a release's build, and develop's development
// builds. ?fork: a fork's launcher (someone/OpenRAC), which may follow any of its branches.
const REPOSITORY = new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
  "fork",
)
  ? "someone/OpenRAC"
  : "OpenRAC/OpenRAC";
const STABLE = {
  repository: REPOSITORY,
  fork: REPOSITORY !== "OpenRAC/OpenRAC",
  channel: null,
  manifest: `https://git.openrac.dev/${REPOSITORY}/releases/download/launcher-stable/latest.json`,
  page: `https://git.openrac.dev/${REPOSITORY}/releases`,
};
const DEV = {
  ...STABLE,
  channel: "launcher-dev-develop",
  manifest: `https://git.openrac.dev/${REPOSITORY}/releases/download/launcher-dev-develop/latest.json`,
  page: `https://git.openrac.dev/${REPOSITORY}/releases`,
};

/** A fork's branches with development builds, as the preview has them (updates.ts, devBranches). */
export const MOCK_DEV_BRANCHES = ["develop", "feature-launcher-logo", "fix-pad-navigation"];

let config: Config = {
  // ?setup: a first start where no OpenRAC folder was found, so the welcome screen asks for one.
  root: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has("setup")
    ? null
    : "/home/you/OpenRAC",
  python: "/usr/bin/python3",
  docker: "/usr/bin/docker",
  // ?developer shows the contributor's pages.
  developer: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
    "developer",
  ),
  // ?advanced switches the advanced save editor on.
  saveEditorAdvanced: new URLSearchParams(
    typeof location === "undefined" ? "" : location.search,
  ).has("advanced"),
  incrementalBuilds: false,
  // ?setup opens the first-run screen.
  setupComplete: !new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
    "setup",
  ),
  installDir: "/home/you/.local/share/dev.openrac.launcher",
  installPlace: null,
  saveDir: null,
  // ?discs: a games folder is chosen.
  discsDir: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has("discs")
    ? "/home/you/Games/PS2"
    : null,
  lastVersion: null,
  discordRpc: false,
  checkUpdates: true,
  // ?modupdates: the mods are looked at when the launcher starts, and the lock-strafe has an update.
  // Off otherwise, so its prompt does not cover every page of the preview.
  checkModUpdates: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
    "modupdates",
  ),
  updateChannel: null,
  updateBranch: null,
  theme:
    new URLSearchParams(typeof location === "undefined" ? "" : location.search).get("theme") ??
    "openrac",
  discordClientId: null,
  // ?gold: Game colours off, every game in the launcher's gold.
  gameColors: !new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
    "gold",
  ),
  // ?nosnow: the Christmas theme off.
  christmasTheme: !new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
    "nosnow",
  ),
  detailedGameLog: false,
  gameRenderers: {},
  gameGpuDrivers: {},
  safeRendering: false,
  titleBar: "custom",
  // ?mods: the Mods switch under Play is on.
  playWithMods: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
    "mods",
  ),
  crashesSeen: {},
  discChoice: {},
  discImages: {},
  multiplayerName: "BraveLombax42",
  multiplayerKey: "0123456789abcdef0123456789abcdef",
  multiplayerServerHost: "hub.openrac.dev",
  multiplayerServerPort: 7177,
  modIndexes: [],
  prereleaseMods: null,
  pendingDeepLink: null,
  autoUpdateMods: true,
  cleanupUnusedDeps: true,
  trustedAuthors: [],
  modsIntroSeen: typeof location === "undefined" || !location.search.includes("modsintro"),
  checkedOnly: false,
};

/** A used slot as an exported file names it (Export and Import saves). */
function mockTransferSlot(
  serial: string,
  slotIndex: number,
  planetId: number,
  planetName: string,
  bolts: number,
) {
  return {
    folder: serial === "SCUS_972.68" ? "BASCUS-97268RATCHET" : "BESCES-50916RATCHET",
    slotIndex,
    file: `save${slotIndex}.bin`,
    empty: false,
    planetId,
    planetName,
    bolts,
    timestamp: "2026-10-09 17:21:44",
    mods: null,
  } satisfies SaveArchiveSlot;
}

const query = new URLSearchParams(typeof location === "undefined" ? "" : location.search);

/** The preview's logs and crash reports: ?crash makes Play stop with a crash; ?nologs shows none. */
const now = Math.floor(Date.now() / 1000);
const mockCrash: ReportEntry = {
  kind: "crash",
  file: "crashes/crash-2026-10-17_20-08-29.txt",
  program: "openrac-rac1-pal",
  time: now - 60,
  duration: null,
  reason: "access (SIGSEGV) at game address 0x0F000000, which is not mapped",
  level: 6,
  planet: "Batalia",
  crashed: true,
  session: "2026-10-17 20:01:09 -0600",
  size: 9120,
};
let mockReports: ReportEntry[] = query.has("nologs")
  ? []
  : [
      mockCrash,
      {
        ...mockCrash,
        kind: "session",
        file: "openrac-rac1-pal.log",
        time: now - 23 * 60 - 60,
        duration: 23 * 60,
        reason: null,
        size: 48211,
      },
      {
        kind: "session",
        file: "openrac-rac1-pal.1.log",
        program: "openrac-rac1-pal",
        time: now - 26 * 3600,
        duration: 74 * 60,
        reason: null,
        level: 3,
        planet: "Kerwan",
        crashed: false,
        session: "2026-10-16 18:00:00 -0600",
        size: 120400,
      },
      {
        kind: "session",
        file: "openrac-rac1-pal.2.log",
        program: "openrac-rac1-pal",
        time: now - 3 * 86400,
        duration: 40,
        reason: null,
        level: null,
        planet: null,
        crashed: false,
        session: "2026-10-14 10:00:00 -0600",
        size: 8200,
      },
    ];

/** Which games pretend to be set up from the player's disc, and as which version. */
const fresh = new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
  "fresh",
);
// ?fresh: nothing is set up yet, as on a player's first start.
const installs: Record<string, BuildInfo | undefined> = fresh
  ? {}
  : {
      rac1: {
        serial: "SCES_509.16",
        version: "rac1/pal",
        elfSha1: "79956931bd62fafd8d20fa2eae796dbaf2e15e83",
        files: 3,
        image: "Ratchet & Clank.iso",
      },
      // ?account= (mockPlayer.ts): Up Your Arsenal too, whose Play online starts the sign-in.
      ...(query.has("account")
        ? {
            rac3: {
              serial: "SCES_524.56",
              version: "rac3/pal",
              elfSha1: "0b1a4e8e7b3f4b8d0c4c6f9f1d2f3a4b5c6d7e8f",
              files: 3,
              image: "Ratchet & Clank 3.iso",
            },
          }
        : {}),
    };

/** ?built (and ?crash): the game is built and its levels are ready, so Play is the main button. */
const built = query.has("built") || query.has("crash");

/** The steps a built game and ready levels mean are done: the ones that made them. The rest
 *  (the editor's projects, the exports, the packs) are not, whatever the mock is asked to
 *  pretend. */
const BUILT_DONE = new Set([
  "play",
  "port-build",
  "port-rebuild",
  "port-levels",
  "port-levels-check",
]);

/** Where each game was put (put_game, move_game); none: the install folder. ?sdmissing: the
 *  first game is on an SD card that was taken out. */
const gamePlaces: Record<string, string | undefined> = {};
const missingPlace = query.has("sdmissing")
  ? "/storage/1A2B-3C4D/Android/data/dev.openrac.launcher/files/games"
  : null;

/** ?places: a second drive (an SD card with ?android), so the "Install to" dialog shows. */
function mockPlaces(): InstallPlace[] {
  const install = config.installDir ?? "";
  const gb = 1 << 30;
  const places: InstallPlace[] = [
    {
      path: install,
      label: onAndroid ? "Internal storage" : "This computer (default)",
      free: 21 * gb,
      removable: false,
      default: true,
      fat32: false,
      problem: null,
    },
  ];

  if (query.has("places")) {
    places.push(
      onAndroid
        ? {
            path: "/storage/1A2B-3C4D/Android/data/dev.openrac.launcher/files/games",
            label: "SD card",
            free: 180 * gb,
            removable: true,
            default: false,
            fat32: true,
            problem: null,
          }
        : {
            path: "/media/you/Games/OpenRAC",
            label: "Games",
            free: 640 * gb,
            removable: true,
            default: false,
            fat32: false,
            problem: null,
          },
    );

    // A small FAT32 stick: the dialog's warnings.
    if (!onAndroid) {
      places.push({
        path: "/media/you/STICK/OpenRAC",
        label: "STICK",
        free: 3 * gb,
        removable: true,
        default: false,
        fat32: true,
        problem: null,
      });
    }
  }

  // ?longplace: folders picked before, shown by their path: a deep one, and one that went read only.
  if (query.has("longplace") && !onAndroid) {
    const deep =
      "/home/you/Documents/Very long folder names happen/Ratchet and Clank collection 2002 to 2005/OpenRAC games";

    places.push(
      {
        path: deep,
        label: deep,
        free: 75 * gb,
        removable: false,
        default: false,
        fat32: false,
        problem: null,
      },
      {
        path: "/media/you/OLD_BACKUP/Games",
        label: "/media/you/OLD_BACKUP/Games",
        free: 2 * gb,
        removable: false,
        default: false,
        fat32: false,
        problem: "/media/you/OLD_BACKUP/Games is read only: choose another folder",
      },
    );
  }

  return places;
}

/** A game's space as a set-up rac1 or rac2 takes it (measured sizes, openrac-android-storage). */
function mockStorage(game: string): StorageView {
  const mb = 1 << 20;
  const part = (id: string, label: string, help: string, size: number): StoragePart => ({
    id,
    label,
    help,
    bytes: Math.round(size * mb),
  });
  const parts = installs[game]
    ? [
        part("image", "Disc image", "A copy of your disc, kept to read its levels again.", 4310),
        part(
          "levels",
          "Game levels",
          "The levels from your disc, changed into the format OpenRAC plays.",
          950,
        ),
        part(
          "disc-files",
          "Game program",
          "The game's own program and files, unpacked from your disc.",
          610,
        ),
        part("lighting", "Enhanced lighting", "Lighting baked for Enhanced graphics.", 96),
        part("saves", "Saves", "Your memory cards for this game.", 0.25),
        part("textures", "Texture packs", "Texture and model packs.", 820),
        part("mods", "Mods", "This game's mods.", 41),
        part("logs", "Logs and crash reports", "A log each time you play, and crash reports.", 6.4),
      ]
    : [];

  return {
    parts,
    total: parts.reduce((a, p) => a + p.bytes, 0),
    shared: [
      part("cache", "Shader cache", "Saved shaders, so games start and run smoothly.", 212),
      part("mod-data", "Mod files", "Files mods keep for themselves.", 3.1),
    ],
    free: 21 * 1024 * mb,
  };
}

function installState(game: string): InstallState {
  const missing = !!missingPlace && game === "rac1";

  return {
    dir: `${config.installDir ?? ""}/active/${game}/data`,
    extracted: missing ? null : (installs[game] ?? null),
    decompiled: false,
    compiled: built && !!installs[game],
    place: { place: missing ? missingPlace : (gamePlaces[game] ?? null), missing },
  };
}

/** Which versions pretend to have their disc found and their inputs placed. */
const discs: Record<string, "found" | "missing" | "mismatch"> = {
  "rac1/pal": "found",
  "rac1/ntsc": "found",
  "rac3/ntsc": "mismatch",
  // ?early: Going Commando's disc is found, for the Mods tab's early access.
  ...(query.has("early") ? { "rac2/ntsc": "found" as const } : {}),
};
const placed = new Set(["rac1/pal"]);
const toolchains = false;

function status(key: string, v: RawVersion): VersionStatus {
  const disc = discs[key] ?? "missing";
  const file = v.disc?.file ?? null;
  const messages = {
    found: "found (size matches; Identify discs checks the checksums)",
    mismatch: `baserom/${file ?? "?"} is not the expected size: another version or a bad dump?`,
    missing: `put your own image in baserom/ (as ${file ?? "?"})`,
  };
  const inputs = (v.inputs ?? []).map((i) => ({
    from: i.from,
    path: i.path,
    present: placed.has(key),
    message: placed.has(key) ? "in place" : "not placed yet: run Place inputs",
  }));
  const boot = inputs.find((i) => i.from === "boot");

  return {
    disc: {
      state: disc,
      path: disc === "found" && file ? `${config.root ?? ""}/baserom/${file}` : null,
      expected: file,
      message: messages[disc],
    },
    boot: boot ? { path: boot.path, present: boot.present, message: boot.message } : null,
    inputs,
    inputsReady: inputs.every((i) => i.present),
  };
}

function view(action: RawAction, st: VersionStatus | null, version?: string): ActionView {
  const state = action.state ?? "planned";
  // The Android APK carries both RAC1 programs. The disc's levels still need preparing.
  const bundledPlay =
    platform === "android" && action.id === "play" && version?.startsWith("rac1/") === true;
  const artifactMissing = !built && !bundledPlay && (action.requires ?? []).includes("artifact");
  // As core/src/actions.rs (runs_on): Android runs only a play action, unless one names it.
  const thisPlatform = action.platforms?.length
    ? action.platforms.includes(platform)
    : platform !== "android" || action.kind === "play";
  const blockers: string[] = [];

  if (state === "planned") {
    blockers.push("not connected to the launcher yet");
  } else {
    if (!thisPlatform) {
      blockers.push(
        action.platforms?.length
          ? `runs on ${action.platforms.join(" and ")} only`
          : "runs on a computer only",
      );
    }

    for (const need of action.requires ?? []) {
      const missing: Record<string, boolean> = {
        disc: st?.disc.state !== "found",
        inputs: !st?.inputsReady,
        toolchains: !toolchains,
        python: !config.python,
        editor: !editorInstalled,
        docker: !config.docker,
        artifact: artifactMissing,
      };
      const words: Record<string, string> = {
        disc: "your disc image (choose it in Storage)",
        inputs: "the inputs Place inputs puts in the game",
        toolchains: "the compilers in toolchains/",
        python: "Python (Settings)",
        editor: "OpenRAC Editor (Mods, Level editor: Download)",
        docker: "Docker",
        artifact: `${action.artifact ?? "its artifact"}, which an earlier step makes`,
      };

      if (missing[need]) blockers.push(`needs ${words[need] ?? need}`);
    }

    if (bundledPlay && !built) blockers.push("needs a check of the levels (Check the levels)");
  }

  return {
    id: action.id,
    label: action.label,
    description: action.description ?? "",
    kind: action.kind,
    area: action.area ?? "decomp",
    state,
    detached: action.detached ?? false,
    docs: action.docs ?? null,
    todo: action.todo ?? null,
    thisPlatform,
    runnable: blockers.length === 0,
    blockers,
    // The mock tracks the bundled program and the files implied by ?built. Exports and editor
    // projects still need their own steps.
    // A set-up has the disc's files: the extractor writes them as it sets the disc up.
    done:
      bundledPlay ||
      (built && BUILT_DONE.has(action.id)) ||
      (action.id === "disc-files" && !!installs[version?.split("/")[0] ?? ""]),
    missingArtifact: state !== "planned" && artifactMissing,
    developer: action.developer ?? false,
    warning: action.warning ?? null,
  };
}

/** As core/src/library.rs: a developer's action is listed only with developer tools on. */
const shown = (action: RawAction) => !action.developer || config.developer;

function progress(key: string): Progress | null {
  const row = summary[key];

  // A version with no report yet (progress null) has no figures, as in catalog.rs.
  if (!row?.progress) return null;
  const p = row.progress;

  return {
    matchedCode: p.matched_code,
    totalCode: p.total_code,
    matchedFunctions: p.matched_functions,
    totalFunctions: p.total_functions,
    fuzzyPercent: p.fuzzy_percent,
    percent: p.percent,
    date: p.date,
    note: row.note ?? null,
    functional: null,
  };
}

function library(): Library {
  const games: GameView[] = Object.entries(manifests)
    .sort(([a], [b]) => a.localeCompare(b))
    .map(([, g]) => {
      const versions: VersionView[] = Object.entries(g.versions).map(([name, v]) => {
        const key = `${g.id}/${name}`;
        const st = status(key, v);

        return {
          key,
          game: g.id,
          name,
          title: g.titles?.[name] ?? g.title,
          region: v.region ?? "",
          serial: v.serial ?? "",
          dir: `games/${g.id}/${name}`,
          disc: v.disc
            ? {
                file: v.disc.file,
                size: v.disc.size ?? null,
                sha1: v.disc.sha1 ?? null,
                version: v.disc.version ?? null,
              }
            : null,
          boot: v.boot
            ? {
                file: v.boot.file,
                size: v.boot.size ?? null,
                sha1: v.boot.sha1 ?? null,
                version: v.boot.version ?? null,
              }
            : null,
          inputs: (v.inputs ?? []).map((i) => ({
            from: i.from,
            path: i.path,
            target: i.target ?? null,
          })),
          target: v.target ?? null,
          setup: v.setup ?? null,
          buildHost: v.build?.host ?? null,
          readme: v.build?.readme ?? null,
          source: v.source
            ? {
                name: v.source.name,
                repo: v.source.repo,
                license: v.source.license ?? null,
                commit: v.source.commit ?? null,
                date: v.source.date ?? null,
              }
            : null,
          progress: progress(key),
          status: st,
          actions: versionActions(key)
            .filter(shown)
            .map((a) => view(a, st, key)),
          portOutdated: false,
          portCleanReason: null,
        };
      });

      return {
        id: g.id,
        title: g.title,
        short: g.short ?? g.id,
        year: g.year ?? null,
        install: installState(g.id),
        versions,
      };
    });

  return {
    root: config.root ?? "",
    platform,
    toolchains,
    repository: actions.repository.filter(shown).map((a) => view(a, null)),
    games,
    actionsError: null,
  };
}

function mockEditorInstall(): EditorInstall {
  return {
    folder: "/home/you/.local/share/openrac/editor",
    installedApp: false,
    chosen: editorChosen,
    version: editorInstalled ? "v1.0.0" : null,
    problem: null,
    repository: "https://git.openrac.dev/OpenRAC/openrac-editor",
  };
}

// ---- jobs ----------------------------------------------------------------------------

type Listener = (event: JobEvent) => void;
const listeners = new Set<Listener>();
let nextJob = 0;
let gameRunning =
  typeof location !== "undefined" && new URLSearchParams(location.search).has("playing");
const timers = new Map<number, ReturnType<typeof setInterval>>();

export function mockListen(handler: Listener): () => void {
  listeners.add(handler);

  return () => listeners.delete(handler);
}

function emit(event: JobEvent) {
  for (const l of listeners) l(event);
}

function findAction(scope: Scope, id: string): RawAction | undefined {
  const list = scope.kind === "repository" ? actions.repository : versionActions(scope.key);

  return list.find((a) => a.id === id);
}

/** What a few actions print at the end in the preview, so the pages that read it can be tried. */
// The level editor's status panel (EditorFlow.svelte): ?editor=none|ready|unpacked|packed|outdated|
// broken|carried|repack picks where the player is; extracting and packing move it along as the real
// folders would. ?toolerror=<code> makes the next extract or pack stop with that code and a raw
// message (that must never show), e.g. ?editor=outdated&toolerror=project-outdated-gameplay.
// ?editor=reading has no levels yet; with ?progress=<step>:<done>/<total>[:<level>] the next
// editor job (read, export again, pack, read the game's levels) stops at that count and runs on,
// e.g. ?editor=reading&progress=read:3/18:4 then "Read the levels and open".
/** Mod codes in the browser: a saved set exists once one was applied. */
let mockCodeApplied = false;

function mockSharePreview(): SharePreview {
  const m = (id: string, name: string, version: string) => ({ id, name, version });

  return {
    mods: [m("multiplayer", "Multiplayer", "0.9.0"), m("difficulty-mod", "Difficulty", "1.4.0")],
    optional: [
      m("keyboard-mouse", "Keyboard and mouse", "2.0.1"),
      m("xbox-icons", "Xbox icons", "1.0.1"),
    ],
    manual: [m("my-tweak", "My tweak", "0.1.0")],
    solo: [],
  };
}

/** A code's review: an entry starting with A already matches, with B asks to trust a source, with
 *  C is for another game, with D has parts that cannot be applied; any other has a bit of it all. */
function mockReview(text: string): Review {
  const line = (
    id: string,
    name: string,
    version: string,
    action: string,
    more: Partial<Review["mods"][0]> = {},
  ) => ({
    id,
    name,
    version,
    action: action as Review["mods"][0]["action"],
    from: null,
    source: "OpenRAC/rac1-mods",
    native: true,
    optional: false,
    why: null,
    nearest: null,
    fresh: false,
    published: "2026-10-20T10:00:00Z",
    ...more,
  });
  const base: Review = {
    set: "{}",
    party: null,
    code: text.startsWith("ORMS1.") ? null : "K7M2-9QXR",
    name: "SwiftLombax427's mods",
    created: "2026-10-31T12:00:00Z",
    game: "rac1",
    wrongGame: false,
    mods: [
      line("multiplayer", "Multiplayer", "0.9.0", "keep", { from: "0.9.0" }),
      line("difficulty-mod", "Difficulty", "1.4.0", "update", { from: "1.3.0" }),
      line("ammo-max", "Ammo max", "1.0.0", "install"),
      line("keyboard-mouse", "Keyboard and mouse", "2.0.1", "install", { optional: true }),
    ],
    disable: [{ id: "lock-strafe", name: "Lock-strafe", version: "1.0.3" }],
    settings: [{ modName: "Difficulty", name: "Enemy count", from: 1, to: 2 }],
    manual: [],
    packs: [],
    ask: [],
    otherOpenrac: null,
    partial: false,
    nothing: false,
  };
  const first = text.trim().toUpperCase()[0];

  if (first === "A") {
    return {
      ...base,
      mods: [line("multiplayer", "Multiplayer", "0.9.0", "keep", { from: "0.9.0" })],
      disable: [],
      settings: [],
      nothing: true,
    };
  }

  if (first === "B") {
    const mods = [
      line("gravity", "Low gravity", "2.1.0", "install", {
        source: "someone/rac-mods",
        fresh: true,
      }),
    ];

    return {
      ...base,
      mods,
      ask: [{ url: "https://github.com/someone/rac-mods", label: "someone/rac-mods" }],
    };
  }

  if (first === "C")
    return {
      ...base,
      mods: [],
      disable: [],
      settings: [],
      game: "rac2",
      wrongGame: true,
      partial: true,
    };

  if (first === "D") {
    return {
      ...base,
      mods: [
        ...base.mods,
        line("old-thing", "Old thing", "1.2.0", "unavailable", {
          why: "Version 1.2.0 is gone from its repository.",
          nearest: "1.3.0",
        }),
      ],
      manual: [{ id: "my-tweak", name: "My tweak", version: "0.1.0" }],
      packs: ["hd-textures"],
      otherOpenrac: "0.9.9",
      partial: true,
    };
  }

  return base;
}

let mockEditor = query.get("editor") ?? "ready";
const mockHold = /^([a-z]+):(\d+)\/(\d+)(?::(\d+))?$/.exec(query.get("progress") ?? "");

/** What the editor's tools print as they go (extractor/progress_line.py), a few counts of each step. */
function progressLines(
  step: string,
  total: number,
  levels: (n: number) => number = (n) => n - 1,
): string[] {
  const counts = [0, ...[0.25, 0.5, 0.75].map((f) => Math.round(total * f)), total].filter(
    (n, i, all) => all.indexOf(n) === i,
  );

  return counts.map((n) => `openrac-progress: ${step} ${n}/${total}${n ? ` ${levels(n)}` : ""}`);
}

const EDITOR_JOBS = [
  "editor-extract",
  "editor-reexport",
  "editor-pack",
  "port-levels",
  "port-levels-visibility",
];

function mockEditorState(): EditorState {
  const all = Array.from({ length: 19 }, (_, i) => i);
  const now = Date.now();
  const state: EditorState = {
    levels: mockEditor === "none" || mockEditor === "reading" ? [] : all,
    outdated: [],
    unpacked: [],
    broken: [],
    packedAt: null,
    packedLevels: 0,
    packedExpandedLevels: [],
    packedOtherVersion: false,
    carried: [],
    backups: [],
    gameLevelsFound: true,
    formatKnown: true,
  };
  const backup = {
    name: "20261028-101500",
    path: "/home/you/OpenRAC/assets/levels/rac1/pal-backups/20261028-101500",
    levels: all,
  };

  switch (mockEditor) {
    case "unpacked":
      return { ...state, unpacked: [0, 3] };
    case "packed":
      return { ...state, packedAt: now - 60_000, packedLevels: 2 };
    case "repack":
      return { ...state, packedAt: now - 60_000, packedLevels: 2, packedOtherVersion: true };
    case "outdated":
      return { ...state, outdated: all.map((level) => ({ level, reason: "gameplay" as const })) };
    case "broken":
      return { ...state, broken: [5] };
    case "carried":
      return {
        ...state,
        unpacked: [0],
        backups: [backup],
        carried: [
          {
            level: 0,
            carried: ["Bolt_0002: moved", "Bolt_0003: deleted", "Bolt_0002_copy: added"],
            notCarried: ["Camera_0001: moved"],
            failed: false,
          },
          { level: 3, carried: [], notCarried: [], failed: false },
        ],
      };
    default:
      return state;
  }
}

function lastLines(id: string, args: Record<string, unknown>, scope?: Scope): string[] {
  const data = `${config.installDir ?? ""}/active/rac1/data`;
  const level = String(typeof args.level === "number" ? args.level : 0).padStart(2, "0");
  const path = typeof args.path === "string" ? args.path : "";
  const name =
    path
      .split(/[\\/]/)
      .at(-1)
      ?.replace(/\.zip$/i, "") ?? "pack";

  switch (id) {
    case "interface-export":
      return [
        '{"event": "start", "total": 565}',
        `{"event": "done", "folder": "${data}/exports/interface-${String(args.option)}", "written": {"font": 96, "interface": 412, "effects": 57}, "skipped": {"disc": 0, "different": 0, "unwritable": 0}}`,
        `openrac-output: ${data}/exports/interface-${String(args.option)}`,
      ];
    case "interface-run": {
      const key = scope?.kind === "version" ? scope.key.replace("/", "-") : "";
      // The kinds asked for are added to the earlier run (run.py --kinds).
      const kinds = (
        typeof args.option === "string" ? args.option : "font,interface,effects"
      ).split(",");
      const earlier = mockInterfaceRun[key];
      const full = [96, 430, 61];
      const has = (at: number) => kinds.includes(["font", "interface", "effects"][at] ?? "");
      const pick = <T>(at: number, now: T, then: T): T => (has(at) ? now : then);

      mockInterfaceRun[key] = {
        made: "2026-11-14",
        counts: [0, 1, 2].map((at) => pick(at, full[at] ?? 0, earlier?.counts[at] ?? 0)) as [
          number,
          number,
          number,
        ],
        clean: true,
        current: true,
        complete: [0, 1, 2].map((at) => pick(at, true, earlier?.complete[at] ?? false)) as [
          boolean,
          boolean,
          boolean,
        ],
        kindMade: [0, 1, 2].map((at) =>
          pick<string | null>(at, "2026-11-14", earlier?.kindMade[at] ?? null),
        ) as [string | null, string | null, string | null],
      };

      return [
        '{"event": "start", "game": "' + key + '", "routes": 3, "skipped": []}',
        '{"event": "route", "key": "00-long", "name": "Veldin", "status": "ok", "done": 1, "of": 3}',
        '{"event": "route", "key": "01-pause-0", "name": "Pause", "status": "ok", "done": 2, "of": 3}',
        '{"event": "route", "key": "title-new", "name": "Title", "status": "ok", "done": 3, "of": 3}',
        `openrac-output: ${data}/interface_runs/${key}.json`,
      ];
    }
    case "assets-export":
      return [
        `level ${level}: 215 models, 414 textures`,
        `Exported 215 models and 414 textures: ${data}/exports/level_${level}-${String(args.option)}`,
      ];
    case "assets-import":
      mockPacks.push({ ...samplePack(name), id: name.toLowerCase().replace(/[^a-z0-9]+/g, "-") });

      return [
        "texture moby_0000 (1024 x 1024) replaces the game's in 20 places (the same picture in 19 more)",
        "refused: level 00 texture tie_0004.png is 300 x 200, but the game's tie_0004 is 64 x 64 (1:1); keep that shape, for example 128 x 128, 256 x 256",
        `Imported 19 model file(s) and 80 texture file(s) into ${data}/overrides as ${name}; 1 refused (see above)`,
      ];
    case "audio-export":
    case "audio-export-all":
      return [
        ...progressLines("audio", 20),
        `Exported 290 sounds: ${data}/exports/audio-${id === "audio-export" ? `level_${level}-` : ""}${String(args.option)}-20261101T0900`,
      ];
    case "audio-import":
      mockPacks.push({
        ...samplePack(name),
        id: name.toLowerCase().replace(/[^a-z0-9]+/g, "-"),
        textures: 0,
        models: 0,
        sounds: 3,
      });

      return [`Imported 3 sound(s) into ${data}/overrides as ${name}`];
    case "audio-recipe": {
      const recipe = JSON.parse(String(args.option)) as { name: string };

      mockPacks.push({
        ...samplePack(recipe.name),
        id: "audio-recipe-" + crypto.randomUUID(),
        textures: 0,
        models: 0,
        sounds: 2,
      });

      return ["Created recipe for 2 sounds; no recordings included."];
    }
    case "overrides-add":
      mockPacks.push({ ...samplePack(name), id: name.toLowerCase().replace(/[^a-z0-9]+/g, "-") });

      return [`Added ${name} as ${name.toLowerCase()}, on, last in the order.`];
    case "editor-extract":
      return [
        "openrac-progress: project",
        ...progressLines("read", 19),
        "Level projects, one per level: done",
      ];
    case "editor-reexport":
      return [
        ...progressLines("read", 19),
        ...progressLines("carry", 19),
        "Level projects: 19 written again; the old ones, with any edits, are in the backups folder.",
      ];
    case "editor-pack":
      return [
        ...progressLines("pack", 2, (n) => (n === 1 ? 0 : 3)),
        "Packed 2 level(s), 3 moby edit(s)",
      ];
    case "port-levels":
      return progressLines("read", 19);
    case "port-levels-visibility":
      return progressLines("visibility", 19);
    case "overrides-stack":
      return [
        `Stacked ${mockPacks.filter((p) => p.enabled).length + 1} layer(s), 99 file(s): ${data}/mods/pal`,
      ];
    default:
      return ["\u2714 step one", "\u2714 step two", "done"];
  }
}

/** The native mods the preview pretends are installed: ?nomods shows none. */
/** Where the mock's mods came from (remote.rs's sources.json): the lock-strafe, from openrac-mods. */
const mockSources: ModSources = {
  format: 1,
  mods: query.has("nomods")
    ? {}
    : {
        "lock-strafe": {
          url: "https://github.com/OpenRAC/openrac-mods",
          path: "lock-strafe",
          version: "1.0.0",
          tag: "v1.0.0",
          commit: null,
          kind: "native",
          pin: false,
        },
      },
};

/** What openrac-mods holds, as remote.rs's preview gives it: the lock-strafe, and a mod for another game. */
function mockPreview(url: string): RemotePreview {
  return {
    url: "https://github.com/OpenRAC/openrac-mods",
    label: url.includes("openrac-mods")
      ? "OpenRAC/openrac-mods"
      : url.replace(/^https?:\/\/(www\.)?github\.com\//, ""),
    host: "github",
    owner: "OpenRAC",
    reference: "v1.1.0",
    commit: "7c11ca00e36c814b8e56d8d331df47852c3af271",
    note: null,
    mods: [
      {
        id: "lock-strafe",
        name: "Lock-strafe",
        version: "1.1.0",
        author: "OpenRAC contributors",
        description:
          "Strafe as in the later games: hold L2 or R2, or lock it on with a weapon in hand.",
        homepage: "https://github.com/OpenRAC/openrac-mods",
        path: "lock-strafe",
        kind: "native",
        games: { rac1: ["pal", "ntsc"] },
        api: "1.0",
        compatible: true,
        why: null,
        asset: "lock-strafe-1.1.0-macos-arm64.zip",
        tag: "v1.1.0",
        installed: mockSources.mods["lock-strafe"]?.version ?? null,
      },
      {
        id: "commando-hud",
        name: "Commando HUD",
        version: "0.2.0",
        author: "Someone",
        description: "Going Commando's HUD layout.",
        homepage: "",
        path: "commando-hud",
        kind: "native",
        games: { rac2: ["ntsc"] },
        api: "1.0",
        compatible: false,
        why: "This mod is for another game.",
        asset: null,
        tag: null,
        installed: null,
      },
      {
        id: "button-swap",
        name: "Button swap",
        version: "1.0.0",
        author: "OpenRAC contributors",
        description:
          "Swaps two buttons of the controller: Cross and Square, Circle and Triangle, or L1 and R1.",
        homepage: "https://github.com/OpenRAC/openrac-mods",
        path: "button-swap",
        kind: "script",
        games: { rac1: ["pal", "ntsc"] },
        api: "1.1",
        compatible: true,
        why: null,
        asset: null,
        tag: null,
        installed: null,
      },
    ],
  };
}

let mockPlugins: PluginView[] = query.has("nomods")
  ? []
  : [
      {
        id: "keyboard-mouse",
        name: "Keyboard and mouse",
        version: "1.0.0",
        author: "OpenRAC contributors",
        description:
          "Plays Ratchet & Clank with a keyboard and mouse: WASD moves, the mouse aims the camera, left click fires, holding right click opens the Quick Select and the mouse picks its slot, Space jumps, Escape pauses, the number keys and the wheel change weapons. Every action can be bound to any key, mouse button or wheel direction, two binds each, with Left-handed and Arrow keys presets. A gamepad keeps working beside it.",
        homepage: "https://github.com/OpenRAC/openrac-mods/tree/master/keyboard-mouse",
        license: "GPL-3.0-or-later",
        enabled: true,
        state: "ready",
        reason: "",
        blocked: "",
        presets: [
          {
            id: "left_handed",
            name: "Left-handed",
            values: {
              move_forward: "KeyI",
              move_back: "KeyK",
              move_left: "KeyJ",
              move_right: "KeyL",
              walk: "AltRight",
              wrench: "KeyH,MouseMiddle",
              crouch: "ControlRight,KeyN",
              strafe: "ShiftRight",
              first_person: "KeyU,MouseBack",
              r2: "Semicolon,MouseForward",
              map: "KeyM,Backslash",
              camera_reset: "KeyO",
              pause: "Escape,KeyP",
            },
          },
          {
            id: "arrows",
            name: "Arrow keys",
            values: {
              move_forward: "ArrowUp",
              move_back: "ArrowDown",
              move_left: "ArrowLeft",
              move_right: "ArrowRight",
              walk: "AltRight",
              crouch: "ControlRight,KeyC",
              strafe: "ShiftRight",
              menu_up: "",
              menu_down: "",
              menu_left: "",
              menu_right: "",
            },
          },
        ],
        settings: [
          {
            key: "mouse_sensitivity",
            name: "Horizontal sensitivity",
            section: "Mouse",
            type: "float",
            default: 1.0,
            min: 0.1,
            max: 10.0,
            step: 0.01,
            description: "How far the camera turns left and right when you move the mouse.",
            value: 1.0,
          },
          {
            key: "mouse_sensitivity_y",
            name: "Vertical sensitivity",
            section: "Mouse",
            type: "float",
            default: 1.0,
            min: 0.1,
            max: 10.0,
            step: 0.01,
            description: "How far the camera turns up and down when you move the mouse.",
            value: 1.0,
          },
          {
            key: "invert_y",
            name: "Invert vertical",
            section: "Mouse",
            type: "bool",
            default: false,
            description:
              "Mouse up looks down. The game's own invert options are for the controller.",
            value: false,
          },
          {
            key: "camera_tilt",
            name: "Camera tilt",
            section: "Mouse",
            type: "choice",
            default: "hold",
            choices: [
              { value: "hold", name: "Stays" },
              { value: "return", name: "Levels out" },
            ],
            description:
              "Whether the camera behind Ratchet keeps the tilt the mouse gives it, or levels out as the game does when the mouse rests.",
            value: "hold",
          },
          {
            key: "capture_cursor",
            name: "Lock the cursor in play",
            section: "Mouse",
            type: "bool",
            default: true,
            description:
              "Hides the cursor and keeps it in the window while you play; menus and pausing let it go.",
            value: true,
          },
          {
            key: "mouse_with_gamepad",
            name: "Mouse with a gamepad",
            section: "Mouse",
            type: "bool",
            default: true,
            description:
              "The mouse keeps turning the camera while you play on a gamepad, so you can use both at once. Needed for gyro that Steam Input or DS4Windows turns into a mouse.",
            value: true,
          },
          {
            key: "mouse_low_latency",
            name: "Low-latency mouse camera",
            section: "Mouse",
            type: "bool",
            default: false,
            description:
              "Frames between game ticks show your mouse turn before the game reads it: about 25 ms less delay at 60 ticks a second. If a fast turn looks uneven or doubled on your screen, turn it off. Off: smooth.",
            value: false,
          },
          {
            key: "gyro",
            name: "Gyro aiming",
            section: "Gyro",
            type: "choice",
            default: "off",
            choices: [
              { value: "off", name: "Off" },
              { value: "always", name: "Always" },
              { value: "aiming", name: "Only while aiming" },
            ],
            description:
              "Turn the camera by turning your controller. Read straight from its gyro: DualShock 4, DualSense, Switch Pro, Joy-Con, Steam Controller, Steam Deck, and a phone's or handheld's own gyro. Only while aiming: in first person and while strafing.",
            value: "off",
          },
          {
            key: "gyro_sensitivity",
            name: "Horizontal sensitivity",
            section: "Gyro",
            type: "float",
            default: 2.0,
            min: 0.1,
            max: 10.0,
            step: 0.05,
            description:
              "How far the camera turns for a turn of the controller. At 1 it turns as far as the controller.",
            value: 2.0,
          },
          {
            key: "gyro_sensitivity_y",
            name: "Vertical sensitivity",
            section: "Gyro",
            type: "float",
            default: 2.0,
            min: 0.1,
            max: 10.0,
            step: 0.05,
            description: "The same for looking up and down.",
            value: 2.0,
          },
          {
            key: "gyro_space",
            name: "Turn by",
            section: "Gyro",
            type: "choice",
            default: "player",
            choices: [
              { value: "player", name: "Player space" },
              { value: "yaw", name: "Yaw" },
              { value: "roll", name: "Roll" },
              { value: "local", name: "Yaw and roll" },
            ],
            description:
              "Which turn of the controller moves the camera left and right. Player space works however you hold it. Yaw: twist it flat. Roll: lean it like a wheel. Yaw and roll: both.",
            value: "player",
          },
          {
            key: "gyro_invert_x",
            name: "Invert horizontal",
            section: "Gyro",
            type: "bool",
            default: false,
            description: "Turning the controller left turns the camera right.",
            value: false,
          },
          {
            key: "gyro_invert_y",
            name: "Invert vertical",
            section: "Gyro",
            type: "bool",
            default: false,
            description: "Tilting the controller up looks down.",
            value: false,
          },
          {
            key: "gyro_button",
            name: "Gyro button",
            section: "Gyro",
            type: "choice",
            default: "none",
            choices: [
              { value: "none", name: "None" },
              { value: "touchpad", name: "Touchpad click" },
              { value: "rightstick", name: "R3" },
              { value: "leftstick", name: "L3" },
              { value: "rightshoulder", name: "R1" },
              { value: "leftshoulder", name: "L1" },
              { value: "paddle1", name: "Right paddle 1" },
              { value: "paddle2", name: "Left paddle 1" },
              { value: "paddle3", name: "Right paddle 2" },
              { value: "paddle4", name: "Left paddle 2" },
              { value: "misc1", name: "Share / Capture / Mic" },
            ],
            description:
              "A controller button for the gyro. It still presses its own button in the game.",
            value: "none",
          },
          {
            key: "gyro_button_action",
            name: "Gyro button does",
            section: "Gyro",
            type: "choice",
            default: "enable",
            choices: [
              { value: "enable", name: "Hold to aim" },
              { value: "pause", name: "Hold to pause" },
              { value: "toggle", name: "Press to switch" },
            ],
            description:
              "Hold to aim: the gyro works only while you hold it. Hold to pause: lift the controller back to the middle while you hold it. Press to switch: turns the gyro on and off.",
            value: "enable",
          },
          {
            key: "gyro_dead_zone",
            name: "Dead zone",
            section: "Gyro",
            type: "float",
            default: 0.0,
            min: 0.0,
            max: 10.0,
            step: 0.1,
            description:
              "Turns slower than this, in degrees a second, are ignored. Most players want 0.",
            value: 0.0,
          },
          {
            key: "gyro_smoothing",
            name: "Smoothing",
            section: "Gyro",
            type: "float",
            default: 3.0,
            min: 0.0,
            max: 20.0,
            step: 0.5,
            description:
              "Turns slower than this, in degrees a second, are smoothed to hide hand shake. Fast turns are never smoothed. 0 turns it off.",
            value: 3.0,
          },
          {
            key: "gyro_calibrate",
            name: "Calibrate when still",
            section: "Gyro",
            type: "bool",
            default: true,
            description:
              "Put the controller down for two seconds and the gyro learns its resting drift, so the camera does not creep.",
            value: true,
          },
          {
            key: "move_forward",
            name: "Move forward",
            section: "Movement",
            type: "keybind",
            default: "KeyW",
            group: "play",
            description: "Pushes the left stick forward.",
            value: "KeyW",
          },
          {
            key: "move_back",
            name: "Move back",
            section: "Movement",
            type: "keybind",
            default: "KeyS",
            group: "play",
            value: "KeyS",
          },
          {
            key: "move_left",
            name: "Move left",
            section: "Movement",
            type: "keybind",
            default: "KeyA",
            group: "play",
            value: "KeyA",
          },
          {
            key: "move_right",
            name: "Move right",
            section: "Movement",
            type: "keybind",
            default: "KeyD",
            group: "play",
            value: "KeyD",
          },
          {
            key: "jump",
            name: "Jump",
            section: "Movement",
            type: "keybind",
            default: "Space",
            group: "play",
            description: "Cross. Also confirms in menus and skips scenes and movies.",
            value: "Space",
          },
          {
            key: "crouch",
            name: "Crouch",
            section: "Movement",
            type: "keybind",
            default: "ControlLeft,KeyC",
            group: "play",
            description: "R1.",
            value: "ControlLeft,KeyC",
          },
          {
            key: "walk",
            name: "Walk (hold)",
            section: "Movement",
            type: "keybind",
            default: "AltLeft",
            group: "play",
            description: "Moves at the walk speed below while held.",
            value: "AltLeft",
          },
          {
            key: "walk_speed",
            name: "Walk speed",
            section: "Movement",
            type: "float",
            default: 0.5,
            min: 0.2,
            max: 0.9,
            step: 0.05,
            description: "How far the walk key pushes the stick.",
            value: 0.5,
          },
          {
            key: "stick_ramp_ms",
            name: "Ramp-up time (ms)",
            section: "Movement",
            type: "int",
            default: 60,
            min: 0,
            max: 300,
            description:
              "How long the movement keys take to push the stick all the way: a tap nudges, a hold runs.",
            value: 60,
          },
          {
            key: "fire",
            name: "Fire",
            section: "Combat",
            type: "keybind",
            default: "MouseLeft",
            group: "play",
            description: "Circle: fires the weapon or gadget in hand.",
            value: "MouseLeft",
          },
          {
            key: "wrench",
            name: "Melee (wrench)",
            section: "Combat",
            type: "keybind",
            default: "KeyF,MouseMiddle",
            group: "play",
            description: "Square.",
            value: "KeyF,MouseMiddle",
          },
          {
            key: "strafe",
            name: "Strafe (hold)",
            section: "Combat",
            type: "keybind",
            default: "ShiftLeft",
            group: "play",
            description:
              "L2. Ratchet & Clank: only with the lock-strafe mod (its Hold mode strafes with it).",
            value: "ShiftLeft",
          },
          {
            key: "r2",
            name: "Crouch and strafe (R2)",
            section: "Combat",
            type: "keybind",
            default: "KeyR,MouseForward",
            group: "play",
            description:
              "R2, held. Ratchet & Clank: crouches like R1, strafes in water. Going Commando: strafes and crouches.",
            value: "KeyR,MouseForward",
          },
          {
            key: "quick_select",
            name: "Quick Select (hold)",
            section: "Weapons",
            type: "keybind",
            default: "MouseRight",
            group: "play",
            description: "Triangle, held: move the mouse toward a slot and let go to take it.",
            value: "MouseRight",
          },
          {
            key: "quick_select_dead_zone",
            name: "Quick Select dead zone",
            section: "Weapons",
            type: "int",
            default: 30,
            min: 5,
            max: 200,
            description:
              "How far, in pixels, the mouse moves before the Quick Select points at a slot.",
            value: 30,
          },
          {
            key: "weapon_next",
            name: "Next weapon",
            section: "Weapons",
            type: "keybind",
            default: "WheelDown",
            group: "play",
            description: "The next Quick Select slot that holds something.",
            value: "WheelDown",
          },
          {
            key: "weapon_prev",
            name: "Previous weapon",
            section: "Weapons",
            type: "keybind",
            default: "WheelUp",
            group: "play",
            description: "The previous Quick Select slot that holds something.",
            value: "WheelUp",
          },
          {
            key: "weapon_1",
            name: "Slot 1",
            section: "Weapons",
            type: "keybind",
            default: "Digit1",
            group: "play",
            description:
              "Takes the item in that slot of the Quick Select at once (slot 1 is the top, then clockwise).",
            value: "Digit1",
          },
          {
            key: "weapon_2",
            name: "Slot 2",
            section: "Weapons",
            type: "keybind",
            default: "Digit2",
            group: "play",
            value: "Digit2",
          },
          {
            key: "weapon_3",
            name: "Slot 3",
            section: "Weapons",
            type: "keybind",
            default: "Digit3",
            group: "play",
            value: "Digit3",
          },
          {
            key: "weapon_4",
            name: "Slot 4",
            section: "Weapons",
            type: "keybind",
            default: "Digit4",
            group: "play",
            value: "Digit4",
          },
          {
            key: "weapon_5",
            name: "Slot 5",
            section: "Weapons",
            type: "keybind",
            default: "Digit5",
            group: "play",
            value: "Digit5",
          },
          {
            key: "weapon_6",
            name: "Slot 6",
            section: "Weapons",
            type: "keybind",
            default: "Digit6",
            group: "play",
            value: "Digit6",
          },
          {
            key: "weapon_7",
            name: "Slot 7",
            section: "Weapons",
            type: "keybind",
            default: "Digit7",
            group: "play",
            value: "Digit7",
          },
          {
            key: "weapon_8",
            name: "Slot 8",
            section: "Weapons",
            type: "keybind",
            default: "Digit8",
            group: "play",
            value: "Digit8",
          },
          {
            key: "first_person",
            name: "First-person view (hold)",
            section: "Camera",
            type: "keybind",
            default: "KeyV,MouseBack",
            group: "play",
            description: "L1, held.",
            value: "KeyV,MouseBack",
          },
          {
            key: "camera_reset",
            name: "Reset camera",
            section: "Camera",
            type: "keybind",
            default: "KeyQ",
            group: "play",
            description: "Swings the camera round behind him and levels it.",
            value: "KeyQ",
          },
          {
            key: "map",
            name: "Map",
            section: "Interface",
            type: "keybind",
            default: "Tab,KeyM",
            group: "play",
            description: "Select.",
            value: "Tab,KeyM",
          },
          {
            key: "pause",
            name: "Pause menu",
            section: "Interface",
            type: "keybind",
            default: "Escape,KeyP",
            group: "play",
            description:
              "Start in play: the pause menu. In menus it goes back; in a scene or a movie it skips.",
            value: "Escape,KeyP",
          },
          {
            key: "key_prompts",
            name: "Key icons on screen",
            section: "Interface",
            type: "bool",
            default: true,
            description:
              "While you play on the keyboard and mouse, the game's button icons show your keys (Space, LMB...).",
            value: true,
          },
          {
            key: "menu_mouse",
            name: "Mouse in menus",
            section: "Interface",
            type: "bool",
            default: true,
            description:
              "In menus the cursor points at the game's items, a click confirms, right click goes back and the wheel scrolls.",
            value: true,
          },
          {
            key: "menu_confirm",
            name: "Confirm",
            section: "Menus",
            type: "keybind",
            default: "Enter,MouseLeft",
            group: "menu",
            description:
              "Cross in menus and dialogs (Space does it too); on the map it travels (Circle). Skips a scene or a movie.",
            value: "Enter,MouseLeft",
          },
          {
            key: "menu_back",
            name: "Back",
            section: "Menus",
            type: "keybind",
            default: "Backspace,MouseRight",
            group: "menu",
            description: "Triangle in menus; Escape does it too. Skips a scene or a movie.",
            value: "Backspace,MouseRight",
          },
          {
            key: "menu_up",
            name: "Up",
            section: "Menus",
            type: "keybind",
            default: "ArrowUp,WheelUp",
            group: "menu",
            description: "The d-pad in menus (held, it repeats); WASD move there too.",
            value: "ArrowUp,WheelUp",
          },
          {
            key: "menu_down",
            name: "Down",
            section: "Menus",
            type: "keybind",
            default: "ArrowDown,WheelDown",
            group: "menu",
            description: "The d-pad down in menus.",
            value: "ArrowDown,WheelDown",
          },
          {
            key: "menu_left",
            name: "Left",
            section: "Menus",
            type: "keybind",
            default: "ArrowLeft",
            group: "menu",
            description: "The d-pad left in menus.",
            value: "ArrowLeft",
          },
          {
            key: "menu_right",
            name: "Right",
            section: "Menus",
            type: "keybind",
            default: "ArrowRight",
            group: "menu",
            description: "The d-pad right in menus.",
            value: "ArrowRight",
          },
          {
            key: "menu_circle",
            name: "Second action (Circle)",
            section: "Menus",
            type: "keybind",
            default: "KeyE",
            group: "menu",
            description:
              "Circle in menus and dialogs, where the game asks for it: yes to creating save data or formatting a memory card, the Quit page's quit, a value stepped back. On the map, Enter and a click already travel.",
            value: "KeyE",
          },
          {
            key: "menu_page_prev",
            name: "Previous page (L2)",
            section: "Menus",
            type: "keybind",
            default: "PageUp",
            group: "menu",
            description: "L2 in menus: the page or tab before.",
            value: "PageUp",
          },
          {
            key: "menu_page_next",
            name: "Next page (R2)",
            section: "Menus",
            type: "keybind",
            default: "PageDown",
            group: "menu",
            description: "R2 in menus: the page or tab after.",
            value: "PageDown",
          },
        ],
        hooks: ["FollowCamera_ApplyOverrides"],
        sharedHooks: [],
        native: true,
        kind: "native",
        path: "/home/you/OpenRAC/active/rac1/data/plugins/keyboard-mouse",
      },
      {
        id: "lock-strafe",
        name: "Lock-strafe",
        version: "1.0.0",
        author: "OpenRAC contributors",
        description:
          "Strafe as in the later games: with a weapon that fires ahead the camera stays behind Ratchet, the right stick turns him and the left stick strafes.",
        homepage: "https://github.com/OpenRAC/openrac-mods",
        license: "GPL-3.0-or-later",
        enabled: true,
        state: "ready",
        reason: "",
        blocked: "",
        settings: [
          {
            key: "mode",
            name: "Mode",
            type: "choice",
            default: "lock",
            description:
              "Lock: always, with a weapon that fires ahead. Hold: while L2 or R2 is held.",
            choices: [
              { value: "lock", name: "Lock with weapons" },
              { value: "hold", name: "Hold L2 or R2" },
            ],
            value: "lock",
          },
          { key: "trace", name: "Log each pad report", type: "bool", default: false, value: false },
        ],
        hooks: ["Pad_ProcessReport", "Hero_TurnToHeading", "FollowCamera_ApplyOverrides"],
        sharedHooks: [],
        native: true,
        kind: "native",
        path: "/home/you/.local/share/dev.openrac.launcher/active/rac1/data/plugins/lock-strafe",
      },
      {
        id: "camera-tweaks",
        name: "Camera tweaks",
        version: "0.3.0",
        author: "someone",
        description: "A wider field of view and a slower follow camera.",
        homepage: "",
        license: "",
        enabled: true,
        state: "refused",
        reason: "Needs OpenRAC with mod interface 2.0; this one has 1.0.",
        blocked: "",
        settings: [
          {
            key: "fov",
            name: "Field of view",
            type: "int",
            default: 70,
            min: 50,
            max: 110,
            value: 80,
          },
        ],
        hooks: ["FollowCamera_ApplyOverrides"],
        sharedHooks: [{ hook: "FollowCamera_ApplyOverrides", with: ["Lock-strafe"] }],
        native: true,
        kind: "native",
        path: "/home/you/.local/share/dev.openrac.launcher/active/rac1/data/plugins/camera-tweaks",
      },
      {
        id: "button-swap",
        name: "Button swap",
        version: "1.0.0",
        author: "OpenRAC contributors",
        description: "Swaps two buttons of the controller.",
        homepage: "https://github.com/OpenRAC/openrac-mods",
        license: "GPL-3.0-or-later",
        enabled: false,
        state: "off",
        reason: "",
        blocked: "",
        settings: [
          {
            key: "pair",
            name: "Swap",
            type: "choice",
            default: "cross-square",
            choices: [
              { value: "cross-square", name: "Cross and Square" },
              { value: "circle-triangle", name: "Circle and Triangle" },
              { value: "l1-r1", name: "L1 and R1" },
            ],
            value: "cross-square",
          },
        ],
        hooks: [],
        sharedHooks: [],
        native: false,
        kind: "script",
        path: "/home/you/OpenRAC/active/rac1/data/plugins/button-swap",
      },
      // The item randomizer (OpenRAC/openrac-mods), its manifest's settings.
      {
        id: "item-randomizer",
        name: "Item randomizer",
        version: "1.0.0",
        author: "OpenRAC contributors",
        description:
          "Shuffles what the game gives out: the gadgets and weapons from NPCs and pickups, the vendor's weapons, the gold bolts and the infobots' coordinates, so each seed is a new route through the game. The placement follows what each place needs, so every seed can be finished. Share a seed's code and a friend plays the same game. A spoiler log of each seed is written to the mod's data folder. A save made with a seed belongs to that seed.",
        homepage: "https://github.com/OpenRAC/openrac-mods/tree/master/item-randomizer",
        license: "GPL-3.0-or-later",
        enabled: true,
        state: "ready",
        reason: "",
        blocked: "",
        settings: [
          {
            key: "seed",
            name: "Seed",
            type: "string",
            default: "",
            description:
              "A seed code to play a shared game (it carries its settings), or any word. Blank: a random seed, rolled once and kept for your next starts (the log and the spoiler log show its code).",
            maxLength: 32,
            value: "K7QX-2M9P",
          },
          {
            key: "difficulty",
            name: "Logic",
            type: "choice",
            default: "standard",
            choices: [
              {
                value: "relaxed",
                name: "Relaxed",
              },
              {
                value: "standard",
                name: "Standard",
              },
              {
                value: "expert",
                name: "Expert",
              },
            ],
            description:
              "Standard: a gadget is placed only where you can get it without it, counting what each place uses. Relaxed: the same, with the gadgets early in the game and never in a gold bolt or an expensive purchase. Expert: only what a place cannot be done without counts.",
            value: "standard",
          },
          {
            key: "shuffle_gadgets",
            name: "Shuffle gadgets",
            type: "bool",
            default: true,
            description:
              "The gadgets NPCs and pickups give: the Swingshot, the Heli-Pack, the Magneboots, ...",
            value: true,
          },
          {
            key: "shuffle_weapons",
            name: "Shuffle weapons",
            type: "bool",
            default: true,
            description:
              "The weapons NPCs and pickups give: the Suck Cannon, the Morph-o-Ray, the R.Y.N.O.",
            value: true,
          },
          {
            key: "shuffle_vendor",
            name: "Shuffle the vendor",
            type: "bool",
            default: true,
            description:
              "Each weapon the Gadgetron vendor sells is a slot that gives something else when bought, at the slot's price.",
            value: true,
          },
          {
            key: "shuffle_gold_bolts",
            name: "Shuffle gold bolts",
            type: "bool",
            default: true,
            description:
              "Gold bolts join the pool: a gold bolt's place may hold a gadget, and a gold bolt may be anywhere.",
            value: true,
          },
          {
            key: "shuffle_infobots",
            name: "Shuffle infobots",
            type: "bool",
            default: true,
            description: "The planets' coordinates the infobots give join the pool.",
            value: true,
          },
          {
            key: "keep_starting_gear",
            name: "Keep the starting gear",
            type: "bool",
            default: true,
            description:
              "Start with the Bomb Glove, as the game does. Off: what Veldin gives at the start is shuffled too.",
            value: true,
          },
          {
            key: "spoiler_log",
            name: "Spoiler log",
            type: "bool",
            default: true,
            description: "Write where everything is, and a way through, to the mod's data folder.",
            value: true,
          },
        ],
        hooks: ["rac1.items.give", "rac1.vendor.stock"],
        sharedHooks: [],
        native: true,
        kind: "native",
        path: "/home/you/.local/share/dev.openrac.launcher/active/rac1/data/plugins/item-randomizer",
      },
      // The difficulty mod (OpenRAC/openrac-mods), its manifest's settings and presets.
      {
        id: "difficulty",
        name: "Difficulty",
        version: "1.1.0",
        author: "OpenRAC contributors",
        description:
          "A slider for everything that makes Ratchet & Clank hard or easy: how many enemies there are, the damage Ratchet takes and deals, how fast the enemies and Ratchet move, weapon and ammo prices, ammo per shot and max ammo, bolt drops, max health and health pickups. Presets fill them: Easy, Retail, Hard, Brutal, and Chaos, which rolls new values for each level from a seed (and, if you like, a random event every few minutes). Every slider at 1.0 plays as the original game.",
        homepage: "https://github.com/OpenRAC/openrac-mods/tree/master/difficulty-mod",
        license: "GPL-3.0-or-later",
        enabled: true,
        state: "ready",
        reason: "",
        blocked: "",
        presets: [
          {
            id: "easy",
            name: "Easy",
            values: {
              enemy_count: 0.75,
              damage_taken: 0.5,
              damage_dealt: 1.5,
              enemy_speed: 0.85,
              player_speed: 1.1,
              weapon_cost: 0.75,
              ammo_cost: 0.5,
              ammo_use: 0.75,
              max_ammo: 1.5,
              bolts: 1.5,
              max_health: 2.0,
              health_pickups: 2.0,
              chaos: false,
            },
          },
          {
            id: "default",
            name: "Retail",
            values: {
              enemy_count: 1.0,
              damage_taken: 1.0,
              damage_dealt: 1.0,
              enemy_speed: 1.0,
              player_speed: 1.0,
              weapon_cost: 1.0,
              ammo_cost: 1.0,
              ammo_use: 1.0,
              max_ammo: 1.0,
              bolts: 1.0,
              max_health: 1.0,
              health_pickups: 1.0,
              chaos: false,
            },
          },
          {
            id: "hard",
            name: "Hard",
            values: {
              enemy_count: 1.5,
              damage_taken: 2.0,
              damage_dealt: 0.75,
              enemy_speed: 1.2,
              player_speed: 1.0,
              weapon_cost: 1.5,
              ammo_cost: 1.5,
              ammo_use: 1.25,
              max_ammo: 0.75,
              bolts: 0.75,
              max_health: 1.0,
              health_pickups: 0.75,
              chaos: false,
            },
          },
          {
            id: "brutal",
            name: "Brutal",
            values: {
              enemy_count: 2.0,
              damage_taken: 3.0,
              damage_dealt: 0.5,
              enemy_speed: 1.4,
              player_speed: 1.0,
              weapon_cost: 2.5,
              ammo_cost: 2.5,
              ammo_use: 1.5,
              max_ammo: 0.5,
              bolts: 0.5,
              max_health: 0.5,
              health_pickups: 0.5,
              chaos: false,
            },
          },
          {
            id: "chaos",
            name: "Chaos",
            values: {
              enemy_count: 1.0,
              damage_taken: 1.0,
              damage_dealt: 1.0,
              enemy_speed: 1.0,
              player_speed: 1.0,
              weapon_cost: 1.0,
              ammo_cost: 1.0,
              ammo_use: 1.0,
              max_ammo: 1.0,
              bolts: 1.0,
              max_health: 1.0,
              health_pickups: 1.0,
              chaos: true,
            },
          },
        ],
        settings: [
          {
            key: "enemy_count",
            name: "Enemy count",
            type: "float",
            default: 1.0,
            description:
              "Above 1: copies of the enemies beside them, as room in the level allows (bosses, waves, turrets and scripted enemies never). Below 1: that share of the free-roaming enemies left out. Counts from the next level loaded.",
            min: 0.25,
            max: 4.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "damage_taken",
            name: "Damage to Ratchet",
            type: "float",
            default: 1.0,
            description:
              "Cells of health a hit takes, on average: 2 is two cells a hit, 0.5 a cell every other hit.",
            min: 0.25,
            max: 4.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "damage_dealt",
            name: "Damage to enemies",
            type: "float",
            default: 1.0,
            description:
              "The damage of every hit on an enemy or a boss: your weapons, the wrench, explosions.",
            min: 0.25,
            max: 4.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "enemy_speed",
            name: "Enemy speed",
            type: "float",
            default: 1.0,
            description:
              "How fast enemies and turrets move, turn, animate and fire (what their own clocks run on).",
            min: 0.5,
            max: 2.0,
            step: 0.05,
            value: 1.0,
          },
          {
            key: "player_speed",
            name: "Ratchet's speed",
            type: "float",
            default: 1.0,
            description: "Ratchet's walking and running speed.",
            min: 0.5,
            max: 2.0,
            step: 0.1,
            value: 1.0,
          },
          {
            key: "weapon_cost",
            name: "Weapon prices",
            type: "float",
            default: 1.0,
            description: "What the Gadgetron vendor and the NPCs ask for weapons and gadgets.",
            min: 0.1,
            max: 5.0,
            step: 0.05,
            value: 1.0,
          },
          {
            key: "ammo_cost",
            name: "Ammo prices",
            type: "float",
            default: 1.0,
            description: "The vendor's price for each round of ammo.",
            min: 0.1,
            max: 5.0,
            step: 0.1,
            value: 1.0,
          },
          {
            key: "ammo_use",
            name: "Ammo per shot",
            type: "float",
            default: 1.0,
            description: "Rounds each shot uses, on average.",
            min: 0.25,
            max: 4.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "max_ammo",
            name: "Max ammo",
            type: "float",
            default: 1.0,
            description: "How much ammo each weapon holds.",
            min: 0.25,
            max: 4.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "bolts",
            name: "Bolt drops",
            type: "float",
            default: 1.0,
            description: "Bolts from enemies and crates. 0: none.",
            min: 0.0,
            max: 5.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "max_health",
            name: "Max health",
            type: "float",
            default: 1.0,
            description:
              "Cells of health: the HUD shows 1 to 5 or 8, so the nearest of those at or below (4 cells at 2.0 make 8; with Ultra Nanotech 8 stays the most).",
            min: 0.25,
            max: 2.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "health_pickups",
            name: "Health pickups",
            type: "float",
            default: 1.0,
            description: "Cells each nanotech pickup gives, on average. 0: none.",
            min: 0.0,
            max: 4.0,
            step: 0.25,
            value: 1.0,
          },
          {
            key: "chaos",
            name: "Chaos",
            type: "bool",
            default: false,
            description:
              "Each level rolls its own value for every slider left at 1.0, from the seed (the Chaos preset). A slider moved off 1.0 holds on every level.",
            value: false,
          },
          {
            key: "seed",
            name: "Seed",
            type: "string",
            default: "",
            description:
              "For Chaos: the 8-character code from the log plays the same rolls again; any other word too. Blank: a new seed each start, shown in the log.",
            maxLength: 32,
            value: "",
          },
          {
            key: "chaos_events",
            name: "Chaos events",
            type: "bool",
            default: false,
            description:
              "Every few minutes, a random event for 45 seconds: Turbo Ratchet, slow motion, frenzy, glass cannon, bolt rain, ammo famine, ... (with any preset).",
            value: false,
          },
          {
            key: "chaos_minutes",
            name: "Minutes between events",
            type: "int",
            default: 3,
            description: "Of play, with Chaos events on.",
            min: 1,
            max: 30,
            value: 3,
          },
          {
            key: "trace",
            name: "Trace",
            type: "bool",
            default: false,
            description:
              "For bug reports: more lines in the game's log (each level's values, max health changes).",
            value: false,
          },
        ],
        hooks: [
          "rac1.player.take_damage",
          "rac1.combat.get_hit",
          "rac1.weapon.take_ammo",
          "rac1.moby.record_death",
          "rac1.level.load_gameplay",
          "rac1.player.approach_speed",
        ],
        sharedHooks: [],
        native: true,
        kind: "native",
        path: "/home/you/.local/share/dev.openrac.launcher/active/rac1/data/plugins/difficulty",
      },
      {
        id: "nanotech-upscaler",
        name: "Nanotech Upscaler",
        version: "0.1.0",
        author: "Mateusz Kłysz",
        description:
          "Upscales every texture of Ratchet & Clank on your own device into a texture pack, in the game's own style.",
        homepage: "https://github.com/mateuszklysz/Nanotech-Upscaler",
        license: "GPL-3.0-or-later",
        enabled: false,
        state: "ready",
        reason: "",
        blocked: "",
        settings: [],
        hooks: [],
        sharedHooks: [],
        native: false,
        kind: "tool",
        path: "/home/you/.local/share/dev.openrac.launcher/active/rac1/data/plugins/nanotech-upscaler",
        tool: "ui/index.html",
      },
    ];

/** The mods as plugins_list answers: keyboard-mouse is built in now, its own entry, not a mod. */
function listedPlugins(): PluginView[] {
  return mockPlugins.filter((p) => p.id !== "keyboard-mouse").map((p) => ({ ...p }));
}

// ?manymods: a long list, as a player with many mods has (My mods' toolbar, search and moving).
if (query.has("manymods")) {
  const more: [string, string, "native" | "script", boolean][] = [
    ["Bolt magnet", "Bolts fly to you from twice as far.", "script", true],
    ["Faster Clank", "Clank's backpack moves you a little quicker.", "script", true],
    ["Speedrun timer", "An in-game timer with splits per planet.", "native", true],
    ["Hard mode plus", "Enemies hit harder and drop fewer bolts.", "native", false],
    ["Skip intros", "Goes straight to the title screen.", "script", true],
    ["Infinite ammo", "Weapons never run dry. For fun runs only.", "script", false],
    ["Photo mode", "Freeze the game and fly the camera around.", "native", true],
    ["Classic HUD", "The HUD as the first release had it.", "script", true],
    ["Gadget hotkeys", "One key per gadget, no quick select.", "native", true],
    ["Practice tools", "Save and load a position anywhere.", "native", false],
    ["Colour blind HUD", "HUD colours that read for every eye.", "script", true],
    ["Vendor tweaks", "Prices and stock of Gadgetron's vendors.", "script", false],
  ];
  const at = mockPlugins.findIndex((p) => p.kind === "tool");

  mockPlugins.splice(
    at < 0 ? mockPlugins.length : at,
    0,
    ...more.map(([name, description, kind, enabled]) => ({
      id: name.toLowerCase().replace(/\s+/g, "-"),
      name,
      version: "1.0.0",
      author: "someone",
      description,
      homepage: "",
      license: "MIT",
      enabled,
      state: enabled ? ("ready" as const) : ("off" as const),
      reason: "",
      blocked: "",
      settings: [],
      hooks: [],
      sharedHooks: [],
      native: kind === "native",
      kind,
      path: `/home/you/.local/share/dev.openrac.launcher/active/rac1/data/plugins/${name}`,
    })),
  );
}

/** What the preview's game says it did with the mods at its last start. */
function mockPluginStatus(): PluginStatus | null {
  if (mockPlugins.length === 0) return null;

  return {
    time: new Date().toISOString(),
    version: "pal",
    api: "1.12",
    purist: !config.playWithMods,
    mods: mockPlugins
      .filter((p) => p.enabled)
      .map((p) => ({
        id: p.id,
        version: p.version,
        state: p.state === "ready" ? "loaded" : "refused",
        reason: p.reason,
        hooks: p.hooks,
      })),
    hookPoints: ["Pad_ProcessReport", "Hero_TurnToHeading", "FollowCamera_ApplyOverrides"],
  };
}

function samplePack(name: string): PackView {
  return {
    id: name,
    name,
    author: "you",
    description: "",
    enabled: true,
    isMap: false,
    isDestination: false,
    levels: 19,
    textures: 80,
    models: 19,
    levelFiles: 0,
    sounds: 0,
  };
}

/** What a picked PCSX2 pack holds, as the preview pretends. */
const mockPcsx2Check: Pcsx2PackCheck = {
  usable: 1840,
  skipped: 12,
  warning: "12 of 1852 pictures can't be used yet (12 other formats).",
};

/** A PCSX2 pack's row, as the preview pretends. */
function mockPcsx2Pack(name: string): Pcsx2PackView {
  return {
    name,
    path: `/home/you/Downloads/${name}/textures/SCUS-97199/replacements`,
    enabled: true,
    textures: mockPcsx2Check.usable,
    warning: mockPcsx2Check.warning,
    broken: false,
  };
}

/** A game's texture pack and saved textures, as the preview pretends (`?notextures`: none yet). */
/** The player's own interface runs, by version id, once "Make an interface run" ran. */
const mockInterfaceRun: Record<string, InterfaceRun> = {};
const mockTextures: TexturePackView = query.has("notextures")
  ? {
      id: "",
      enabled: true,
      ownEnabled: true,
      pcsx2: null,
      pcsx2Check: null,
      dumping: false,
      packCount: 0,
      packAnimated: 0,
      pack: [],
      dumpCount: 0,
      dump: [],
    }
  : {
      id: "",
      enabled: true,
      dumping: false,
      packCount: 38,
      ownEnabled: true,
      pcsx2: query.has("pcsx2pack") ? mockPcsx2Pack("HD Ratchet") : null,
      pcsx2Check: null,
      packAnimated: 2,
      pack: [
        { path: "Interface", label: "Interface", count: 12 },
        { path: "Planets/Oozla", label: "Oozla", count: 26 },
      ],
      dumpCount: 1342,
      dump: [
        { path: "Interface", label: "Interface", count: 214 },
        { path: "Shared", label: "Shared", count: 96 },
        { path: "Planets/Aranos (tutorial)", label: "Aranos (tutorial)", count: 402 },
        { path: "Planets/Oozla", label: "Oozla", count: 630 },
      ],
    };

/** The overrides packs the preview pretends are added. */
const mockPacks: PackView[] = [
  {
    ...samplePack("hd-textures"),
    name: "HD textures",
    author: "someone",
    description: "Every texture of Veldin, 4x.",
    levels: 1,
    textures: 414,
    models: 0,
  },
  { ...samplePack("green-ratchet"), name: "Green Ratchet", enabled: false },
];

if (query.has("manymods")) {
  mockPacks.push(
    {
      ...samplePack("new-sounds"),
      name: "Crunchier wrench",
      author: "someone",
      textures: 0,
      models: 0,
      levels: 0,
      sounds: 14,
    },
    {
      ...samplePack("ship-skins"),
      name: "Ship skins",
      author: "someone",
      textures: 36,
      models: 2,
      levels: 3,
    },
  );
}

if (query.has("summary")) {
  mockPacks.push({
    ...samplePack("veldin-remix"),
    name: "Veldin terrain remix",
    textures: 0,
    models: 1,
    levelFiles: 0,
    levels: 1,
  });
}

const summaryPreparedAt = Math.floor(Date.now() / 1000) - 120;
const summaryPreparedPacks = mockPacks
  .filter((p) => p.enabled)
  .map((p) => ({ id: p.id, files: p.textures + p.models + p.levelFiles }));

function start(scope: Scope, id: string, args: Record<string, unknown> = {}): Started {
  const action = findAction(scope, id);

  if (!action) throw new Error(`no action ${id}`);
  const lib = library();
  const list =
    scope.kind === "repository"
      ? lib.repository
      : (lib.games.flatMap((g) => g.versions).find((v) => v.key === scope.key)?.actions ?? []);
  const v = list.find((a) => a.id === id);

  if (!v?.runnable) throw new Error(`${action.label}: ${v?.blockers.join("; ") ?? "cannot run"}`);
  const command = [action.program ?? "?", ...(action.args ?? [])].join(" ");

  if (action.detached) return { id: 0, title: action.label, command, detached: true, output: null };

  const lines = [
    `$ ${command}`,
    "(browser preview: nothing really runs)",
    "working…",
    ...lastLines(id, args, scope),
  ];

  // The build prints ninja's counter and long paths, as the real one does: to try the progress strip.
  if (id === "port-build") {
    const total = 60;

    for (let n = 1; n <= total; n++) {
      lines.splice(
        2 + n,
        0,
        `[${n}/${total}] Building C object CMakeFiles/openrac-rac1-pal.dir/__w/OpenRAC/OpenRAC/games/rac1/decomp/src/level_${n}/func_001E99D8_generated_long_name.c.o`,
      );
    }
  }

  // ?toolerror=<code>: the editor's extract or pack stops as the tool does, its code first.
  const toolError = query.get("toolerror");

  if (toolError && ["editor-pack", "editor-extract", "editor-reexport"].includes(id)) {
    const raw = [
      ...lines.slice(0, 3),
      `openrac-error: ${toolError}`,
      "extract: level 00: this PAL project predates the 60 Hz gameplay fix. Extract the levels again to back up the old project and create a 60 Hz project, then reapply your intended edits. Do not copy the whole old scene.",
    ];

    return fakeJob(action.label, command, raw, () => undefined, 1);
  }

  // ?progress=…: an editor job stops at that count and runs on, to see the bar mid-way.
  if (mockHold && EDITOR_JOBS.includes(id)) {
    const [, step, done, total, level] = mockHold;
    const held = [
      ...lines.slice(0, 3),
      ...(step === "read" ? [] : ["openrac-progress: read 19/19 18"]),
      `openrac-progress: ${step} 0/${total}`,
      `openrac-progress: ${step} ${done}/${total}${level ? ` ${level}` : ""}`,
    ];

    return fakeJob(action.label, command, held, () => undefined, 0, [], true);
  }

  if (id === "probe-bake" && query.get("fail") === "bake") {
    const error = {
      version: 1,
      code: "input",
      title: "Lighting data is missing or out of date",
      explanation: "The exported level data cannot be read by this baker.",
      suggestion: "Read the levels from your disc again, then retry Prepare enhanced lighting.",
      detail: "manifest format 3 (this baker reads 4)",
      level: "level_01",
      stage: "Read baker profile",
      log: "/home/you/OpenRAC/lighting/rac1/ntsc/probe-bake.log",
    };

    return fakeJob(
      action.label,
      command,
      [...lines.slice(0, 3), "openrac-bake-error: " + JSON.stringify(error)],
      () => undefined,
      1,
    );
  }

  // ?fail: every job stops with an error, to see how a failure reads.
  if (query.has("fail")) {
    const failed = [...lines.slice(0, 3), "error: the step could not finish (browser preview)"];

    return fakeJob(action.label, command, failed, () => undefined, 1);
  }

  // ?crash: the game stops on a fault, as the port does (exit status 3, a report in crashes/).
  if (action.kind === "play" && query.has("crash")) {
    const crashed = [...lines, "[error] ==== the program stopped: fault ===="];

    return fakeJob(
      action.label,
      command,
      crashed,
      () => (mockCrash.time = Math.floor(Date.now() / 1000)),
      3,
    );
  }

  // The folder the editor's pack and the asset export write, for the Mods tab's "Open folder".
  const outputs =
    id === "editor-pack"
      ? [`/home/you/OpenRAC/assets/packed/${scope.kind === "version" ? scope.key : ""}`]
      : id === "audio-export" || id === "audio-export-all"
        ? [`/home/you/exports/audio-${String(args.option)}-20261101T0900`]
        : id === "interface-export"
          ? [`/home/you/exports/interface-${String(args.option)}`]
          : id === "assets-export"
            ? [
                `/home/you/exports/level_${String(Number(args.level ?? 0)).padStart(2, "0")}-${typeof args.option === "string" ? args.option : "mobys"}`,
              ]
            : [];
  const moved = () => {
    if (id === "editor-extract")
      mockEditor = ["outdated", "broken"].includes(mockEditor) ? "carried" : "ready";
    if (id === "editor-reexport") mockEditor = "carried";
    if (id === "editor-pack") mockEditor = "packed";
  };

  return fakeJob(action.label, command, lines, moved, 0, outputs);
}

/** A job that prints LINES one by one, then ends with CODE (0: it worked) and calls DONE. */
function fakeJob(
  title: string,
  command: string,
  lines: string[],
  done: () => void,
  code = 0,
  outputs: string[] = [],
  /** It prints its lines and then runs on, never ending (the bar mid-way, ?progress). */
  hold = false,
): Started {
  const job = ++nextJob;
  let i = 0;

  timers.set(
    job,
    setInterval(() => {
      const line = lines[i++];

      if (line !== undefined) {
        emit({ type: "output", id: job, stream: "stdout", line });

        return;
      }

      if (hold) return;
      clearInterval(timers.get(job));
      timers.delete(job);
      done();
      emit({ type: "exit", id: job, code, cancelled: false, outputs });
    }, 450),
  );

  return { id: job, title, command, detached: false, output: null };
}

function install(game: string, image: string): Started {
  const g = Object.values(manifests).find((m) => m.id === game);
  const [name, v] = Object.entries(g?.versions ?? {})[0] ?? [];

  if (!g || !name || !v) throw new Error(`no game ${game}`);
  const serial = v.serial ?? "";
  const command = `python3 tools/extractor.py ${image} --game ${game} --extract --validate`;
  const lines = [
    `${image}: 3 files on the disc, boot executable ${serial}`,
    "  SYSTEM.CNF: 58 bytes",
    `  ${serial}: ${v.boot?.size ?? 0} bytes`,
    `validated: ${g.title} (${v.region ?? ""}, ${serial}), boot executable SHA-1 matches games/${game}/game.json`,
    "  disc.iso: linked",
    "extracted (browser preview: nothing really runs)",
  ];

  return fakeJob(`Setup ${g.short ?? game} from your disc`, command, lines, () => {
    installs[game] = {
      serial,
      version: `${game}/${name}`,
      elfSha1: v.boot?.sha1 ?? "",
      files: 3,
      image,
    };
  });
}

// ---- the save editor ---------------------------------------------------------------

/** The items and planets as core/src/save_edit.rs lists them. */
const mockItems: [number, string, "weapon" | "gadget", number, boolean][] = [
  [2, "Heli-Pack", "gadget", 0, false],
  [3, "Thruster-Pack", "gadget", 0, false],
  [4, "Hydro-Pack", "gadget", 0, false],
  [5, "Sonic Summoner", "gadget", 0, false],
  [6, "O2 Mask", "gadget", 0, false],
  [7, "Pilot's Helmet", "gadget", 0, false],
  [9, "Suck Cannon", "weapon", 0, true],
  [10, "Bomb Glove", "weapon", 40, true],
  [11, "Devastator", "weapon", 20, true],
  [12, "Swingshot", "gadget", 0, false],
  [13, "Visibomb Gun", "weapon", 20, false],
  [14, "Taunter", "gadget", 0, false],
  [15, "Blaster", "weapon", 200, true],
  [16, "Pyrocitor", "weapon", 240, true],
  [17, "Mine Glove", "weapon", 50, true],
  [18, "Walloper", "weapon", 0, false],
  [19, "Tesla Claw", "weapon", 240, true],
  [20, "Glove of Doom", "weapon", 10, true],
  [21, "Morph-o-Ray", "weapon", 0, true],
  [22, "Hydrodisplacer", "gadget", 0, false],
  [23, "R.Y.N.O.", "weapon", 50, false],
  [24, "Drone Device", "weapon", 10, false],
  [25, "Decoy Glove", "weapon", 20, true],
  [26, "Trespasser", "gadget", 0, false],
  [27, "Metal Detector", "gadget", 0, false],
  [28, "Magneboots", "gadget", 0, false],
  [29, "Grindboots", "gadget", 0, false],
  [30, "Hoverboard", "gadget", 0, false],
  [31, "Hologuise", "gadget", 0, false],
  [32, "PDA", "gadget", 0, false],
  [33, "Map-o-Matic", "gadget", 0, false],
  [34, "Bolt Grabber", "gadget", 0, false],
  [35, "Persuader", "gadget", 0, false],
];
const mockPlanets: [number, string, string, number][] = [
  [1, "Novalis", "Tobruk Crater", 3],
  [2, "Aridia", "Outpost X11", 4],
  [3, "Kerwan", "Metropolis", 3],
  [4, "Eudora", "Logging Site", 1],
  [5, "Rilgar", "Blackwater City", 2],
  [6, "Nebula G34", "Blarg Station", 2],
  [7, "Umbris", "Qwark's HQ", 2],
  [8, "Batalia", "Fort Krontos", 2],
  [9, "Gaspar", "Blarg Depot", 2],
  [10, "Orxon", "Kogor Refinery", 2],
  [11, "Pokitaru", "Jowai Resort", 1],
  [12, "Hoven", "Bomb Factory", 2],
  [13, "Oltanis Orbit", "Gemlik Base", 1],
  [14, "Oltanis", "Gorda City Ruins", 4],
  [15, "Quartu", "Robot Plant", 2],
  [16, "Kalebo III", "Gadgetron Site", 2],
  [17, "Veldin Orbit", "Drek's Fleet", 2],
  [18, "Veldin", "Kyzil Plateau", 3],
];
const savedFields: Record<string, SaveFields> = {};

/** Going Commando's items as core/src/save_edit_rac2.rs lists them: id, name, kind, full ammo of
 *  the first version, upgrade name and experience, and whether it has later versions. */
const RAC2_ITEMS: [
  number,
  string,
  "weapon" | "gadget",
  number | null,
  string | null,
  number | null,
  boolean,
][] = [
  [2, "Heli-Pack", "gadget", null, null, null, false],
  [3, "Thruster-Pack", "gadget", null, null, null, false],
  [4, "Hydro-Pack", "gadget", null, null, null, false],
  [5, "Mapper", "gadget", null, null, null, false],
  [7, "Armor Magnetizer", "gadget", null, null, null, false],
  [8, "Levitator", "gadget", null, null, null, false],
  [9, "Clank Zapper", "weapon", 30, "Clank Shocker", 2500, true],
  [12, "Bomb Glove", "weapon", 40, null, null, true],
  [13, "Swingshot", "gadget", null, null, null, false],
  [14, "Visibomb Gun", "weapon", 20, null, null, true],
  [16, "Sheepinator", "weapon", null, "Black Sheepinator", 900, true],
  [17, "Decoy Glove", "weapon", 20, null, null, true],
  [18, "Tesla Claw", "weapon", 300, null, null, true],
  [19, "Gravity Boots", "gadget", null, null, null, false],
  [20, "Grindboots", "gadget", null, null, null, false],
  [21, "Glider", "gadget", null, null, null, false],
  [22, "Chopper", "weapon", 35, "Multi-Star", 400, true],
  [23, "Pulse Rifle", "weapon", 8, "Vaporizer", 150, true],
  [24, "Seeker Gun", "weapon", 25, "HK-22", 1050, true],
  [25, "Hoverbomb Gun", "weapon", 10, "Tetrabomb Gun", 3500, true],
  [26, "Blitz Gun", "weapon", 40, "Blitz Cannon", 750, true],
  [27, "Minirocket Tube", "weapon", 25, "Megarocket Cannon", 4000, true],
  [28, "Plasma Coil", "weapon", 15, "Plasma Storm", 2100, true],
  [29, "Lava Gun", "weapon", 200, "Meteor Gun", 1400, true],
  [30, "Lancer", "weapon", 200, "Heavy Lancer", 280, true],
  [31, "Synthenoid", "weapon", 12, "Kilonoid", 1200, true],
  [32, "Spiderbot Glove", "weapon", 8, "Tankbot Glove", 1000, true],
  [36, "Dynamo", "gadget", null, null, null, false],
  [37, "Bouncer", "weapon", 25, "Heavy Bouncer", 1700, true],
  [38, "Electrolyzer", "gadget", null, null, null, false],
  [39, "Thermanator", "gadget", null, null, null, false],
  [41, "Miniturret Glove", "weapon", 20, "Megaturret Glove", 750, true],
  [42, "Gravity Bomb", "weapon", 8, "Mini-Nuke", 200, true],
  [43, "Zodiac", "weapon", 4, null, null, false],
  [44, "RYNO II", "weapon", 100, null, null, false],
  [45, "Shield Charger", "weapon", 5, "Tesla Barrier", 450, true],
  [46, "Tractor Beam", "gadget", null, null, null, false],
  [49, "Qwark Statuette", "gadget", null, null, null, false],
  [50, "Box Breaker", "gadget", null, null, null, false],
  [51, "Infiltrator", "gadget", null, null, null, false],
  [53, "Walloper", "weapon", null, null, null, true],
  [54, "Charge Boots", "gadget", null, null, null, false],
  [55, "Hypnomatic", "gadget", null, null, null, false],
];

/** The platinum bolt bytes each Going Commando level uses (core/src/save_edit_rac2.rs). */
const RAC2_PLATINUM: Record<number, number[]> = {
  1: [1, 2],
  2: [1],
  3: [1, 3],
  4: [0, 1],
  5: [0],
  6: [0, 1, 2],
  7: [0, 1],
  8: [0, 1, 2],
  9: [1, 3],
  10: [0],
  11: [0, 1],
  12: [0, 1, 2],
  13: [0, 1, 3],
  14: [0],
  15: [0],
  16: [0],
  17: [1, 2],
  18: [0, 1],
  19: [1, 2, 3],
  20: [1, 2],
  26: [1],
};

const RAC2_LEVELS: [number, string][] = [
  [0, "Aranos Tutorial"],
  [1, "Oozla"],
  [2, "Maktar Nebula"],
  [3, "Endako"],
  [4, "Barlow"],
  [5, "Feltzin System"],
  [6, "Notak"],
  [7, "Siberius"],
  [8, "Tabora"],
  [9, "Dobbo"],
  [10, "Hrugis Cloud"],
  [11, "Joba"],
  [12, "Todano"],
  [13, "Boldan"],
  [14, "Aranos Prison"],
  [15, "Gorn"],
  [16, "Snivelak"],
  [17, "Smolg"],
  [18, "Damosel"],
  [19, "Grelbin"],
  [20, "Yeedil"],
  [22, "Dobbo Orbit"],
  [23, "Damosel Orbit"],
  [24, "Ship Shack"],
  [25, "Wupash Nebula"],
  [26, "Jamming Array"],
];
const RAC2_FLAGS: [string, number | null, string, string, "proven" | "fromCode"][] = [
  [
    "maktar-arena-entered",
    2,
    "Arena entered",
    "Off, the next visit opens the arena's gate and plays its first-visit scene again.",
    "proven",
  ],
  [
    "maktar-arena-intro-seen",
    2,
    "Arena intro scene seen",
    "The scene the first visit to the arena plays (cinematic 331).",
    "proven",
  ],
  [
    "mock-unverified",
    2,
    "A flag read from the code",
    "Shown with the unverified tag in the preview.",
    "fromCode",
  ],
];
const savedRac2: Record<string, Rac2SaveFields> = {};

/** A weapon's versions in the preview: the core's shape, with made-up later steps and ammo. */
function mockRac2Versions(
  id: number,
  name: string,
  ammo: number | null,
  up: string | null,
  xp: number | null,
): Rac2SaveView["items"][number]["versions"] {
  const v = (
    k: number,
    how: "first" | "experience" | "bought",
    min: number | null,
    max: number | null,
  ) => ({
    label: `V${String(k + 1)}`,
    name: k > 0 && up ? up : name,
    how,
    stepXp: how === "experience" ? min : null,
    challengeOnly: k >= 2 || (how === "bought" && xp === null),
    maxAmmo: ammo === null ? null : Math.round(ammo * (1 + k / 2)),
    minXp: min,
    maxXp: max,
  });

  // Every weapon counts experience; the last version takes any count (the core's rule).
  if (xp === null) return [v(0, "first", 0, 67_108_863), v(1, "bought", 0, 67_108_863)];
  if (id === 9)
    return [v(0, "first", 0, xp - 1), { ...v(1, "experience", xp, 67_108_863), minXp: 0 }];

  return [
    v(0, "first", 0, xp - 1),
    v(1, "experience", xp, 67_108_863),
    v(2, "bought", 0, xp * 10 - 1),
    { ...v(3, "experience", xp * 10, 67_108_863), minXp: 0 },
  ];
}

/** Up Your Arsenal's weapons as the save editor lists them: item, name, V1 full ammo. */
const RAC3_WEAPONS: [number, string, number][] = [
  [9, "OmniWrench", 0],
  [39, "Shock Blaster", 30],
  [119, "Nitro Launcher", 8],
  [47, "N60 Storm", 150],
  [127, "Plasma Whip", 25],
  [55, "Infector", 15],
  [135, "Suck Cannon", 0],
  [71, "Spitting Hydra", 15],
  [87, "Agents of Doom", 6],
  [111, "Flux Rifle", 10],
  [63, "Annihilator", 20],
  [103, "Holo Shield Glove", 8],
  [79, "Disc Blade Gun", 25],
  [95, "Rift Inducer", 8],
  [143, "Qwack-O-Ray", 0],
  [151, "RY3NO", 25],
  [21, "Miniturret Glove", 10],
  [17, "Lava Gun", 150],
  [22, "Shield Charger", 3],
  [19, "Bouncer", 10],
  [16, "Plasma Coil", 15],
];

/** The skill points' names and goals (core/src/save_edit_rac2.rs and save_edit_rac3.rs). */
const RAC2_SKILLS: [string, string][] = [
  ["That's impossible!", "Win the impossible challenge."],
  ["Wrench Ninja: Blade to Blade", "Defeat Chainblade with only the wrench."],
  ["Speed demon", "Beat 2:10 in Hoverbike Race."],
  ["How fast was that?", "Beat 2:27 in Hoverbike Race."],
  ["No shocking developments", "Ride the grind rail without a scratch."],
  ["Heal your chi", "Find all Crystals."],
  ["Be a Moon Child", "Mine all moonstones."],
  ["Midtown Insanity", "Go grinding and don't get hurt."],
  ["Dukes Up", "Defeat Mech with Melee Only."],
  ["Nothing to see here", "Destroy all Megacorp rockets along the tour."],
  ["You're my Hero", "Save all the tourists."],
  ["Moving Violation", "Shoot down 14 ships."],
  ["Old Skool", "Defeat all the enemies with RC1 weapons."],
  ["Prehistoric Rampage", "Shoot 4 Pterodactyls."],
  ["Vandalize", "Bust up the Maktar Resort."],
  ["Smash and Grab", "Smash up the Megacorp store."],
  ["You can break a Snow Dan", "Destroy the Snow Dan."],
  ["Planet Buster", "Destroy the big floating globe."],
  ["Wrench Ninja II: Massacre", "Take out all the enemies with only the wrench."],
  ["2B or not 2B hit", "Defeat B2 Brawler without a scratch."],
  ["Bye bye birdies", "Take out 12 birds"],
  ["Destroy all breakables", "Smash up the Circular City."],
  ["Try to Sleep", "Turn 16 squirrels into sheep."],
  ["Nano to the max!", "Max out Ratchet's nanotech!"],
  ["Robo Rampage", "Turn Lunar City into a parking lot."],
  ["Clank needs a new pair of shoes", "Win 300 bolts from a slot machine."],
  ["Weapon Envy", "Got all weapons. Got all upgrades."],
  ["Safety Deposit", "Save all the tourists in the bank."],
  ["Operate Heavy Machinery", "Smash 10 robots using the crane."],
  ["Nice Ride", "Upgrade all parts of Ratchet's Ship."],
];

const RAC3_SKILLS: [string, string][] = [
  ["Go for hang time", "Get 2 Seconds of air with the Turbo Slider"],
  ["Stay squeaky clean", "Complete the Path of Death without a hit"],
  ["Strive for arcade perfection", "Get 100% in all Qwark vid-comics"],
  ["Beat Helga's best time", "Complete the VR Hypershot training in under 0:50"],
  ["Turn up the heat", "Purchase the Infernox Armor"],
  ["Monkeying Around", "Hit Skrunch with the wrench onboard the Phoenix"],
  ["Reflect on how to score", "Kill 25 enemies with the Refractor"],
  ["Bugs to Birds", "Turn 15 Floranian Blood Flies into ducks"],
  ["Bash the bug", "Beat Scorpio using only the wrench"],
  ["Be an eight time champ", "Beat all the Gauntlet challenges"],
  ["Flee Flawlessly", "Complete the Gauntlet without taking a hit"],
  ["Lights, camera, action!", "Destroy 5 Floating Cameras in the gauntlet."],
  ["Search for sunken treasure", "Blow up 40 underwater crates"],
  ["Be a sharpshooter", "Snipe 10 Tyhrranoids in the towers"],
  ["Get to the belt", "Get onto the floating asteroid ring"],
  ["Bash the party", "Kill 20 enemies using only the wrench"],
  ["Feeling Lucky?", "Win the jackpot on the slot machines"],
  ["You break it, you win it", "Smash up the Robot Base"],
  ["2002 was a good year in the city", "Destroy the blimp in Metropolis"],
  ["Suck it up !", "Kill 40 enemies using only the Suck Cannon"],
  ["Aim High", "Kill 10 Skreeducks"],
  ["Zap back at ya'", "Kill 10 enemies with the Refractor"],
  ["Break the Dan", "Break the Dan"],
  ["Spread your germs", "Infect 30 enemies"],
  ["Hit the motherload", "Collect all the Sewer Crystals"],
  ["Set a new record for Qwark", "Beat 2:40 In vid-comic 1"],
  ["Set a new record for Qwark", "Beat 4:45 In vid-comic 4"],
  ["Set a new record for Qwark", "Beat 2:10 In vid-comic 2"],
  ["Set a new record for Qwark", "Beat 1:50 In vid-comic 3"],
  ["Set a new record for Qwark", "Beat 2:00 In vid-comic 5"],
];

/** Up Your Arsenal levels with titanium bolts and the save bytes they use (core/src/save_edit_rac3.rs). */
const RAC3_TITANIUM: [number, string, number[]][] = [
  [2, "Florana", [1, 2]],
  [3, "Starship Phoenix", [0, 1, 2, 3, 4, 5, 6]],
  [4, "Marcadia", [1, 2, 3]],
  [8, "Aquatos", [1, 2, 3]],
  [28, "Aquatos Sewers", [1, 2]],
];

const savedRac3: Record<string, Rac3SaveFields> = {};

/** An Up Your Arsenal slot: on Veldin, with the wrench, the Shock Blaster and the Nitro Launcher. */
function mockSaveRac3(serial: string, slot: number): Rac3SaveView {
  const owned = new Set([9, 39, 119]);
  const fields: Rac3SaveFields = savedRac3[`${serial}/${String(slot)}`] ?? {
    bolts: 12345,
    weapons: RAC3_WEAPONS.map(([id, , ammo]) => ({
      id,
      owned: owned.has(id),
      ammo: owned.has(id) ? ammo : 0,
    })),
    skillPoints: Array.from({ length: 30 }, (_, k) => k % 9 === 0),
    planets: RAC3_TITANIUM.map(([id]) => ({ id, titanium: Array<boolean>(8).fill(false) })),
  };

  return {
    serial,
    slot,
    fingerprint: "mock",
    planetName: "Veldin",
    savedAt: "2026-11-19 14:15:30",
    playSeconds: 3723,
    fields,
    weapons: RAC3_WEAPONS.map(([id, name, ammo]) => ({
      id,
      name,
      versionName: name,
      version: 1,
      maxAmmo: ammo,
      xp: 0,
    })),
    maxBolts: 2_147_483_647,
    planets: RAC3_TITANIUM.map(([id, name, places]) => ({ id, name, titaniumPlaces: places })),
    skillPoints: RAC3_SKILLS.map(([name, goal]) => ({ name, goal })),
    titaniumSpent: 0,
  };
}

/** A Going Commando slot: early in the game, on Oozla, with the Lancer in hand. */
function mockSaveRac2(serial: string, slot: number): Rac2SaveView {
  const owned = new Set([24, 30, 42]);
  const fields: Rac2SaveFields = savedRac2[`${serial}/${String(slot)}`] ?? {
    bolts: 123456,
    raritanium: 0,
    nanotechXp: 129,
    boosts: Array<boolean>(10).fill(false),
    armor: 0,
    hand: 30,
    pack: 2,
    chargeBoots: false,
    shipPaint: 0,
    items: RAC2_ITEMS.map(([id, , kind, ammo]) => ({
      id,
      owned: owned.has(id),
      ammo: ammo === null ? null : owned.has(id) ? ammo : 0,
      xp: kind === "weapon" ? (id === 30 ? 61 : 0) : null,
      version: RAC2_ITEMS.find((i) => i[0] === id)?.[6] ? 0 : null,
    })),
    planets: RAC2_LEVELS.map(([id]) => ({
      id,
      available: id === 1,
      visited: id <= 1,
      platinum: [false, false, false, false],
    })),
    skillPoints: Array<boolean>(30).fill(false),
    flags: RAC2_FLAGS.map(([id]) => ({ id, on: false })),
  };

  return {
    serial,
    slot,
    fingerprint: "mock",
    planetName: "Oozla",
    savedAt: "2026-11-02 21:54:00",
    maxHealth: 4,
    fields,
    items: RAC2_ITEMS.map(([id, name, kind, ammo, up, xp, versions]) => ({
      id,
      name,
      kind,
      maxAmmo: ammo,
      upgradeName: up,
      upgradeXp: xp,
      maxXp: kind !== "weapon" ? null : xp === null ? 67_108_863 : xp - 1,
      versions: versions ? mockRac2Versions(id, name, ammo, up, xp) : [],
      worn: false,
      holdable: kind === "weapon" && ![9, 31, 45].includes(id),
    })),
    planets: RAC2_LEVELS.map(([id, name]) => ({
      id,
      name,
      platinumPlaces: RAC2_PLATINUM[id] ?? [],
    })),
    maxBolts: 2_147_483_647,
    maxXp: 67_108_863,
    challengeMode: 1,
    bootsEditable: true,
    skillPoints: RAC2_SKILLS.map(([name, goal]) => ({ name, goal })),
    flags: RAC2_FLAGS.map(([id, level, name, description, confidence]) => ({
      id,
      level,
      name,
      description,
      confidence,
    })),
  };
}

const savedRaw: Record<string, Record<string, string>> = {};

/** The chunks as core/src/save_edit.rs lists them: id, size, name, decoded. */
const mockGlobalChunks: [number, number, string, boolean][] = [
  [0, 4, "Planet", true],
  [1, 4, "Bolts", true],
  [2, 4, "Times completed (challenge mode)", true],
  [3, 4, "Time played (1/60 s)", true],
  [4, 8, "When saved (clock)", true],
  [5, 128, "Story flags", false],
  [7, 12, "Cheats on", false],
  [8, 32, "Skill points", true],
  [9, 148, "Ammo by item", true],
  [10, 37, "Items owned", true],
  [11, 37, "Items ever had", true],
  [12, 12, "Vendor stock", true],
  [13, 32, "Quick select", true],
  [19, 4, "Max health", true],
  [14, 20, "Planets unlocked", true],
  [20, 80, "Galaxy map order", true],
  [15, 1936, "Map landmarks", false],
  [16, 1184, "Help messages seen", false],
  [17, 288, "Move help seen", false],
  [18, 296, "Gadget help seen", false],
  [21, 4, "Last item in hand", true],
  [22, 4, "Wrench in hand", true],
  [23, 4, "Thruster-Pack on the back", true],
  [24, 4, "Unused", false],
  [25, 4, "Camera left/right (1 normal)", true],
  [26, 4, "Camera up/down (1 normal)", true],
  [27, 4, "Camera speed (0 to 2)", true],
  [28, 1, "HelpDesk voice", true],
  [29, 1, "HelpDesk text", true],
  [30, 40, "Gold weapons", true],
  [31, 4, "Game beaten", true],
  [32, 28, "Equipped: hand, feet, head, back", true],
  [33, 1, "Subtitles", true],
  [34, 4, "Stereo (1) or mono", true],
  [35, 4, "Music volume (0 to 1024)", true],
  [36, 4, "Effects volume (0 to 1024)", true],
  [37, 12, "Cheats ever used", false],
  [1000, 148, "Ammo bought by item", true],
  [1001, 148, "Ammo picked up by item", true],
  [1002, 148, "Ammo used by item", true],
  [1003, 4, "Play time (ticks)", true],
  [1004, 4, "Hits taken", true],
  [1005, 4, "Deaths", true],
  [1008, 4, "Bolt rate: ticks", false],
  [1009, 4, "Bolt rate: bolts", false],
  [1010, 150, "Help log", false],
  [1011, 4, "Help log position", false],
];
const mockLevelChunks: [number, number, string, boolean][] = [
  [3001, 1, "Visited (0 never, 1 visited, 2 left)", true],
  [3002, 2048, "Map: the parts uncovered (packed)", false],
  [3003, 4, "Gold bolts found", true],
  [3004, 16, "Missions (0xff done)", true],
  [3005, 256, "Enemies and crates destroyed (bits)", false],
  [3006, 256, "Bolts from crates and enemies (pairs)", false],
  [3007, 8, "Arrivals: count, time, levels", false],
  [3008, 16, "Metal Detector spots", false],
  [4000, 4, "Bolts collected here", true],
  [4001, 4, "Hits taken here", true],
  [4002, 4, "Deaths here", true],
];
const levelNames: [string, string][] = [
  ["Veldin", "Kyzil Plateau"],
  ...mockPlanets.map(([, name, location]): [string, string] => [name, location]),
];

function word(n: number): string {
  return [0, 8, 16, 24].map((s) => ((n >>> s) & 0xff).toString(16).padStart(2, "0")).join(" ");
}

function mockChunks(serial: string, slot: number, f: SaveFields): SaveView["chunks"] {
  const raw = savedRaw[`${serial}/${String(slot)}`] ?? {};
  const zero = (n: number) => Array.from({ length: n }, () => "00").join(" ");
  const out: SaveView["chunks"] = [];

  for (const [id, size, name, known] of mockGlobalChunks) {
    let hex = zero(size);

    if (id === 0) hex = word(f.planet);
    if (id === 1) hex = word(f.bolts);
    if (id === 19) hex = word(f.nanotech === "ultra" ? 8 : f.nanotech === "premium" ? 5 : 4);
    out.push({ section: null, id, size, name, known, hex: raw[`g:${String(id)}`] ?? hex });
  }

  for (let l = 0; l < 20; l++) {
    for (const [id, size, name, known] of mockLevelChunks) {
      out.push({
        section: l,
        id,
        size,
        name,
        known,
        hex: raw[`${String(l)}:${String(id)}`] ?? zero(size),
      });
    }
  }

  return out;
}

function mockSave(serial: string, slot: number): SaveView {
  const owned = new Set([2, 10, 12, 15, 16, 28]);
  const fields: SaveFields = savedFields[`${serial}/${String(slot)}`] ?? {
    planet: slot === 1 ? 3 : 0,
    bolts: slot === 1 ? 4890 : 1250,
    nanotech: "premium",
    items: mockItems.map(([id, , , max, gold]) => ({
      id,
      owned: owned.has(id),
      ammo: max > 0 ? (owned.has(id) ? Math.floor(max / 2) : 0) : null,
      gold: gold ? id === 15 : null,
    })),
    planets: mockPlanets.map(([id, , , n]) => ({
      id,
      unlocked: id <= 4,
      goldBolts: Array.from({ length: n }, (_, k) => id <= 3 && k === 0),
    })),
    skillPoints: Array.from({ length: 30 }, (_, k) => k % 7 === 0),
  };

  return {
    serial,
    slot,
    fingerprint: "preview",
    planetName: levelNames[fields.planet]?.[0] ?? null,
    savedAt: "2026-10-09 17:21:44",
    fields: structuredClone(fields),
    items: mockItems.map(([id, name, kind, max, gold]) => ({
      id,
      name,
      kind,
      maxAmmo: max > 0 ? max : null,
      hasGold: gold,
    })),
    planets: mockPlanets.map(([id, name, location]) => ({
      id,
      name,
      location,
      canUnlock: id <= 16,
      canLand: id <= 16,
    })),
    levels: levelNames.map(([name, location], id) => ({
      id,
      name,
      location,
      canUnlock: id >= 1 && id <= 16,
      canLand: id >= 1 && id <= 16,
    })),
    maxBolts: 2_147_483_647,
    chunks: mockChunks(serial, slot, fields),
    playedSeconds: slot === 1 ? 3 * 3600 + 12 * 60 : 47 * 60,
    // The names come from the player's disc; the preview has none, so ?skillnames shows sample ones.
    skillNames: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
      "skillnames",
    )
      ? Array.from({ length: 30 }, (_, k) => `Skill point name ${String(k + 1)}`)
      : [],
  };
}

// ---- the commands ------------------------------------------------------------------

const delay = <T>(value: T) =>
  new Promise<T>((resolve) =>
    setTimeout(() => {
      resolve(value);
    }, 120),
  );

const steamAsked = () =>
  new URLSearchParams(typeof location === "undefined" ? "" : location.search).get("steam");

export async function mockCall(
  command: string,
  args: Record<string, unknown> = {},
): Promise<unknown> {
  switch (command) {
    case "title_bar_view":
    case "title_bar_apply":
      return mockTitleBar();
    case "window_control":
      return undefined;
    case "app_info":
      return delay<AppInfo>({
        version: query.has("devbuild") ? "1.2.1-dev.1037600" : `${packageFile.version}-preview`,
        commit: query.has("devbuild") ? "136cfa544" : null,
        platform,
        configFile: "~/.config/dev.openrac.launcher/launcher.json",
        // ?standalone shows an installed launcher's pages: no checkout, nothing to find.
        standalone: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
          "standalone",
        ),
        // ?devbuild: a development build, whose Stable channel offers the older release.
        updates: new URLSearchParams(typeof location === "undefined" ? "" : location.search).has(
          "devbuild",
        )
          ? DEV
          : STABLE,
        updateChannels: { stable: STABLE, dev: DEV },
        // ?nocompositing: a Steam Deck's webview, without page slides.
        noCompositing: new URLSearchParams(
          typeof location === "undefined" ? "" : location.search,
        ).has("nocompositing"),
        safeRenderingAfterCrash: false,
      });
    case "get_config":
      return delay<Config>({ ...config });

    case "save_config": {
      config = { ...(args.config as Config) };
      // For the e2e tests: how many writes, and the last one (Games keeps a pick once it stops).
      const seen = window as unknown as { __openracConfigWrites?: { count: number; last: Config } };

      seen.__openracConfigWrites = {
        count: (seen.__openracConfigWrites?.count ?? 0) + 1,
        last: { ...config },
      };

      return delay<Config>({ ...config });
    }
    case "editor_install_status":
      return delay<EditorInstall>(mockEditorInstall());
    case "editor_newest":
      return delay<string>("v1.0.0");
    case "install_editor":
      editorInstalled = true;

      return delay<EditorInstall>(mockEditorInstall());
    case "choose_editor":
      editorInstalled = true;
      editorChosen = true;

      return delay<EditorInstall>(mockEditorInstall());
    case "forget_editor":
      editorChosen = false;

      return delay<EditorInstall>(mockEditorInstall());
    case "remove_editor":
      editorInstalled = false;

      return delay<EditorInstall>(mockEditorInstall());
    case "detect":
      return delay<Detected>({
        roots: query.has("setup")
          ? []
          : [{ path: "/home/you/OpenRAC", source: "next to the launcher" }],
        pythons: [{ path: "/usr/bin/python3", source: "PATH" }],
        dockers: [{ path: "/usr/bin/docker", source: "PATH" }],
      });
    case "check_root":
      return delay<Check>({
        ok: true,
        version: null,
        message: `${Object.keys(manifests).length} games, ${Object.values(manifests).flatMap((m) => Object.keys(m.versions)).length} versions`,
      });

    case "check_folder": {
      // As core/src/detect.rs checks one: a full path; a name with "file" in it stands for a file.
      const path = String(args.path);
      const refused = !/^(\/|[A-Za-z]:[\\/])/.test(path)
        ? "not a full path"
        : /file/i.test(path)
          ? "a file, not a folder"
          : null;

      return delay<Check>({ ok: !refused, version: null, message: refused ?? "a folder" });
    }

    case "check_tool": {
      // What each program says about itself, as core/src/detect.rs reads it.
      const versions: Record<string, string> = {
        python: "Python 3.12.4",
        docker: "Docker version 28.3.2",
      };
      const version = versions[String(args.tool)] ?? null;

      return delay<Check>({ ok: true, version, message: version ?? "found" });
    }

    case "library":
      // ?nolib: the OpenRAC folder cannot be read, as when none is set.
      if (query.has("nolib")) throw new Error("No OpenRAC folder is set: choose it in Settings.");

      return delay<Library>(library());
    case "install_game":
      return delay<Started>(install(args.game as string, args.image as string));
    case "prepare_disc":
      return delay((args.image as string).replace(/\.chd$/i, ".iso"));

    case "scan_discs": {
      // ?discs: the games folder holds the first game's PAL disc; ?discs=both, its NTSC-U disc too,
      // which offers the region switch (core/src/disc_choice.rs).
      const asked = new URLSearchParams(location.search).get("discs");
      const disc = (version: string, serial: string, region: string, file: string) => ({
        path: `${config.discsDir}/${file}`,
        serial,
        game: "rac1",
        version,
        title: "Ratchet & Clank",
        region,
      });
      const found =
        config.discsDir && asked !== null
          ? [
              disc("rac1/pal", "SCES_509.16", "PAL (Europe)", "Ratchet & Clank (Europe).iso"),
              ...(asked === "both"
                ? [
                    disc(
                      "rac1/ntsc",
                      "SCUS_971.99",
                      "NTSC-U (North America)",
                      "Ratchet & Clank (USA).iso",
                    ),
                  ]
                : []),
            ]
          : [];
      const versions = found.map((d) => d.version);
      const remembered = config.discChoice.rac1 ?? "";
      const choices =
        versions.length > 1
          ? [
              {
                game: "rac1",
                versions,
                chosen: versions.includes(remembered) ? remembered : (versions[0] ?? remembered),
                images: Object.fromEntries(found.map((d) => [d.version, d.path])),
              },
            ]
          : [];

      return delay<DiscScan>({ found, choices });
    }

    case "game_discs": {
      // The set-up region with its image; ?discs=both adds a second; ?nodisc: its image is gone.
      const game = args.game as string;
      const params = new URLSearchParams(location.search);
      const set = installs[game];

      if (!set) return delay<DiscRow[]>([]);
      const gone = params.has("nodisc");
      const rows: DiscRow[] = [
        {
          version: set.version,
          serial: set.serial,
          image: gone
            ? null
            : (config.discImages[set.version] ??
              `/home/you/Games/PlayStation 2/Ratchet and Clank/${set.serial}.iso`),
          bytes: gone ? 0 : 4310 * (1 << 20),
          setUp: true,
        },
      ];

      if (game === "rac1" && params.get("discs") === "both") {
        const other = set.version === "rac1/pal" ? "rac1/ntsc" : "rac1/pal";

        rows.push({
          version: other,
          serial: other === "rac1/pal" ? "SCES_509.16" : "SCUS_971.99",
          image: `${config.discsDir ?? "/home/you/Games"}/Ratchet & Clank (${other === "rac1/pal" ? "Europe" : "USA"}).iso`,
          bytes: 3980 * (1 << 20),
          setUp: false,
        });
      }

      return delay<DiscRow[]>(rows);
    }

    case "set_disc_image": {
      const set = installs[args.game as string];

      if (set) {
        config = {
          ...config,
          discImages: { ...config.discImages, [set.version]: args.image as string },
        };
      }

      return delay<Config>(config);
    }

    case "choose_disc": {
      const version = args.version as string;
      const game = version.split("/")[0] ?? version;

      config = { ...config, discChoice: { ...config.discChoice, [game]: version } };

      return delay<Config>(config);
    }

    case "choose_renderer": {
      const game = args.game as string;
      const gameRenderers = Object.fromEntries(
        Object.entries(config.gameRenderers).filter(([id]) => id !== game),
      );

      if (args.renderer) gameRenderers[game] = args.renderer as "opengl" | "vulkan";
      config = { ...config, gameRenderers };

      return delay<Config>(config);
    }

    case "choose_gpu_driver": {
      const game = args.game as string;
      const gameGpuDrivers = Object.fromEntries(
        Object.entries(config.gameGpuDrivers).filter(([id]) => id !== game),
      );

      if (args.driver) gameGpuDrivers[game] = args.driver as string;
      config = { ...config, gameGpuDrivers };

      return delay<Config>(config);
    }

    case "uninstall_game":
      installs[args.game as string] = undefined;

      return delay(null);
    case "install_places":
      return delay<InstallPlace[]>(mockPlaces());
    case "describe_place":
      return delay<InstallPlace>({
        path: args.place as string,
        label: args.place as string,
        free: 300 * 2 ** 30,
        removable: false,
        default: false,
        fat32: false,
        problem: null,
      });
    case "put_game": {
      const place = args.place as string;

      gamePlaces[args.game as string] = place === config.installDir ? undefined : place;
      config = { ...config, installPlace: place === config.installDir ? null : place };

      return delay<Config>(config);
    }
    case "move_game": {
      const place = args.place as string;

      gamePlaces[args.game as string] = place === config.installDir ? undefined : place;

      return delay(null);
    }
    case "forget_game_place":
      return delay(null);
    case "game_storage":
      return delay<StorageView>(mockStorage(args.game as string));
    case "sync_progress_from_web":
    case "apply_progress_json":
      return delay<Library>(library());
    case "run_action":
      return delay<Started>(start(args.scope as Scope, args.id as string, args));

    case "cancel_job": {
      const id = args.id as number;

      clearInterval(timers.get(id));
      timers.delete(id);
      emit({ type: "exit", id, code: null, cancelled: true, outputs: [] });

      return delay(null);
    }

    case "open_bake_log":
    case "open_path":
    case "open_url":
      console.info(`[preview] ${command}`, args);

      return delay(null);
    case "set_discord_status":
      return delay(null);
    case "overrides_list":
      return delay<PackView[]>([...mockPacks]);

    case "reset_preview": {
      // ?reset=error: the folders cannot be read; ?reset=empty: nothing is there.
      if (query.get("reset") === "error") throw new Error("permission denied");
      const there = query.get("reset") !== "empty";
      const part = (
        part: ResetPreview["parts"][number]["part"],
        theirs: boolean,
        bytes: number,
        files: number,
      ) => ({
        part,
        theirs,
        bytes: there ? bytes : 0,
        files: there ? files : 0,
        folders: there ? [`/home/player/OpenRAC/${part}`] : [],
      });
      const parts =
        args.reset === "levels"
          ? [part("gameLevels", false, 1_240_000_000, 2_310)]
          : [
              part("projects", false, 812_000_000, 9_420),
              part("exports", false, 46_000_000, 312),
              part("packed", true, 3_100_000, 4),
              part("overrides", true, 21_000_000, 88),
              part("backups", true, 0, 0),
            ];

      return delay<ResetPreview>({ reset: args.reset as ResetPreview["reset"], parts });
    }

    case "editor_state":
      return delay<EditorState>(mockEditorState());
    case "reset_apply":
      if (query.get("reset") === "fail")
        throw new Error("cannot remove /home/player/x: Directory not empty");

      return delay<ResetDone>({ bytes: 858_000_000, files: 9_732, folders: 2 });

    case "overrides_summary": {
      if (query.get("summary") === "error")
        throw new Error("The preparation record could not be read.");
      const version = String(args.version).split("/")[1];

      if (version !== "pal" && version !== "ntsc")
        throw new Error("Choose a supported RAC1 disc version");
      const missing = query.get("summary") === "empty";
      const stale =
        query.get("summary") === "stale" ||
        mockPacks
          .filter((p) => p.enabled)
          .map((p) => p.id)
          .join(",") !== summaryPreparedPacks.map((p) => p.id).join(",");

      return delay<ModLoadSummary>({
        version,
        packedVersion: version,
        packedChanges: [
          "level 00",
          "  BoltCrate_0031: moved",
          "  NanotechCrate_0048: added",
          "  Collision: 12 faces removed",
        ],
        changesTruncated: false,
        preparedAt: missing ? null : summaryPreparedAt,
        preparedVersion: missing ? null : version,
        stale: missing || stale,
        packs: mockPacks
          .filter((p) => p.enabled)
          .map((p) => ({
            id: p.id,
            name: p.name,
            appliedFiles: missing
              ? 0
              : (summaryPreparedPacks.find((s) => s.id === p.id)?.files ?? 0),
          })),
        packedFilesApplied: missing ? 0 : 2,
        gameplayLevels: missing ? [] : ["level_00"],
        sceneryLevels: [],
        terrainLevels:
          !missing && summaryPreparedPacks.some((p) => p.id === "veldin-remix") ? ["level_00"] : [],
        collisionLevels: missing ? [] : ["level_00"],
        notes: stale ? ["Your pack selection has changed since the last preparation."] : [],
      });
    }

    case "overrides_set_enabled":
    case "overrides_move":
    case "overrides_remove": {
      const at = mockPacks.findIndex((p) => p.id === args.id);
      const pack = mockPacks[at];

      if (!pack) throw new Error(`no pack ${String(args.id)}`);
      mockPacks.splice(at, 1);
      if (command === "overrides_set_enabled")
        mockPacks.splice(at, 0, { ...pack, enabled: !!args.enabled });

      if (command === "overrides_move") {
        mockPacks.splice(Math.max(0, Math.min(mockPacks.length, at + (args.up ? -1 : 1))), 0, pack);
      }

      return delay<PackView[]>([...mockPacks]);
    }
    case "map_add": {
      const path = String(args.path);
      const id = (path.split(/[\\/]/).at(-1) ?? "map")
        .replace(/\.openrac-map(\.zip)?$/i, "")
        .toLowerCase();

      mockPacks.push({
        id,
        name: "OpenRAC Museum",
        author: "OpenRAC",
        description: "A new planet in the ship's menu.",
        enabled: true,
        levels: 1,
        textures: 0,
        models: 0,
        levelFiles: 4,
        sounds: 0,
        isMap: false,
        isDestination: true,
      });

      return delay({ id, name: "OpenRAC Museum", author: "OpenRAC", credits: [], replaced: false });
    }
    case "interface_runs_view": {
      // The preview: no run until "Make a run" ran (the player makes their own).
      const id = `${String(args.game)}-${String(args.version)}`;
      const local = mockInterfaceRun[id] ?? null;

      return delay<InterfaceRunsView>({
        id,
        local,
        unreadable: [],
        available: [0, 1, 2].map(
          (at) => !!local && local.current && (local.counts[at] ?? 0) > 0,
        ) as [boolean, boolean, boolean],
        runnable: ["rac1-ntsc", "rac1-pal", "rac2-ntsc"].includes(id),
        localFile: `/home/you/.local/share/openrac/interface_runs/${id}.json`,
      });
    }

    case "texture_packs_view":
      return delay<TexturePackView>({
        ...mockTextures,
        id: `${String(args.game)}-${String(args.version)}`,
      });
    case "texture_packs_set":
      if (typeof args.pcsx2 === "string")
        mockTextures.pcsx2 = args.pcsx2
          ? mockPcsx2Pack(args.pcsx2.split(/[\\/]/).filter(Boolean).pop() ?? "PCSX2 pack")
          : null;
      if (typeof args.enabled === "boolean") mockTextures.enabled = args.enabled;
      if (typeof args.ownEnabled === "boolean") mockTextures.ownEnabled = args.ownEnabled;
      if (typeof args.pcsx2Enabled === "boolean" && mockTextures.pcsx2)
        mockTextures.pcsx2.enabled = args.pcsx2Enabled;

      if (args.removeOwn === true) {
        mockTextures.packCount = 0;
        mockTextures.packAnimated = 0;
        mockTextures.pack = [];
      }

      if (typeof args.dumping === "boolean") mockTextures.dumping = args.dumping;

      return delay<TexturePackView>({
        ...mockTextures,
        id: `${String(args.game)}-${String(args.version)}`,
        pcsx2Check: args.pcsx2 ? mockPcsx2Check : null,
      });
    case "texture_packs_import_pcsx2":
      mockTextures.pcsx2 = mockPcsx2Pack(
        String(args.source)
          .split("/")
          .pop()
          ?.replace(/\.zip$/i, "") ?? "PCSX2 pack",
      );

      return delay<TexturePackView>({
        ...mockTextures,
        id: `${String(args.game)}-${String(args.version)}`,
        pcsx2Check: mockPcsx2Check,
      });
    case "texture_packs_pcsx2_problem":
      return delay<string | null>(null);
    case "texture_packs_preview":
      // Only a file named like a texture pack is one; any other .zip is a mod or an overrides pack.
      if (!/texture/i.test(String(args.source)))
        throw new Error("This .zip holds no texture pictures.");

      if (String(args.source).includes("rac1")) {
        throw new Error(
          "This pack is for Ratchet & Clank (PAL), not Going Commando (NTSC-U). Add it on that game's Mods tab instead.",
        );
      }

      return delay({
        textures: 120,
        animated: 1,
        folders: [
          { path: "Interface", label: "Interface", count: 40 },
          { path: "Shared", label: "Shared", count: 80 },
        ],
        name: "Crisp HUD",
        current: mockTextures.packCount,
        replacing: 12,
        skipped: 1,
      });

    case "texture_packs_import": {
      const added = args.mode === "replace" ? 120 : mockTextures.packCount + 108;

      mockTextures.packCount = added;
      mockTextures.pack = [
        { path: "Interface", label: "Interface", count: 40 },
        { path: "Shared", label: "Shared", count: added - 40 },
      ];

      return delay({
        textures: 120,
        kept: args.mode === "replace" ? "rac2-ntsc (before import 2026-11-03-061500)" : null,
      });
    }

    case "mod_tool_list":
      return delay([{ path: "level_00/textures/moby_0001.png", size: 4096 }]);
    case "mod_tool_read":
    case "mod_tool_open":
      return delay(new ArrayBuffer(0));
    case "mod_tool_store_get":
      return delay(null);
    case "mod_tool_store_set":
      return delay(null);
    case "mod_tool_save":
      return delay("~/Downloads/Nanotech 4x.zip");
    case "mod_tool_save_start":
      return delay(1);
    case "mod_tool_save_write":
      return delay(null);
    case "mod_tool_save_end":
      return delay(args.keep ? "~/Downloads/Nanotech Upscaler rac1-pal.zip" : "");
    case "texture_packs_export":
      return delay({
        saved: "~/Downloads/rac2-ntsc-texture-pack.zip",
        textures: mockTextures.packCount,
        leftOut: 3,
      });
    case "enhanced_view":
    case "enhanced_set_enabled":
    case "enhanced_set_setting":
    case "enhanced_delete_bakes": {
      if (args.game !== "rac1") return delay(null);

      if (command === "enhanced_delete_bakes") {
        mockEnhanced.bake = { ...mockEnhanced.bake, ready: 0, partial: 0, failed: 0 };
      }

      if (command === "enhanced_set_enabled")
        mockEnhanced.mod = { ...mockEnhanced.mod, enabled: !!args.enabled };

      if (command === "enhanced_set_setting") {
        mockEnhanced.mod = {
          ...mockEnhanced.mod,
          settings: mockEnhanced.mod.settings.map((s) =>
            s.key === args.key ? { ...s, value: args.value } : s,
          ),
        };
      }

      return delay({
        ...mockEnhanced,
        mod: { ...mockEnhanced.mod, state: mockEnhanced.mod.enabled ? "ready" : "off" },
      });
    }

    case "modset_share_preview":
      return delay<SharePreview>(mockSharePreview());
    case "modset_share":
      return delay<Shared>({
        code: "K7M2-9QXR",
        long: "ORMS1.eNplkLtuwzAMRX-l4NIlfshR_NAW9AMKFJ0aZKAlyjFiW4YlBygC_3upJktRQAsvr3gueQfrlhEDKLGDCUcCBUeDr_5ldMbDDvRCGMiwXORFmQiR5OIzF0pW6rD_YkP3-LSgFlyZ3msP6gRT8JrrGQc478DNNLGDfXkq-HHnd7463aGPwwenr4kPC1ri3o0W37uJdZHm6Z6Vaz9FW4TNA36z4t26aCbfYV0Gbl1CmL3Ksq4Pl7VNtRuzd6Z-",
        link: "openrac://modset/K7M2-9QXR",
      });
    case "modset_review":
      return delay<Review>(mockReview(String(args.text)));
    case "modset_apply":
      mockCodeApplied = true;

      return delay<Applied>({
        profile: "20261031T120000Z",
        installed: 2,
        enabled: 2,
        disabled: 1,
        skipped: ["by-hand"],
        ignored: [],
      });
    case "modset_profiles":
      return delay<ModProfile[]>(
        mockCodeApplied
          ? [
              {
                id: "20261031T120000Z",
                code: "K7M2-9QXR",
                created: "2026-10-31T12:00:00Z",
                mods: 3,
              },
            ]
          : [],
      );
    case "modset_restore":
      mockCodeApplied = false;

      return delay(null);
    case "modset_take_link":
      return delay<string | null>(null);
    case "plugins_list":
      // keyboard-mouse is built in now: its own entry (keyboard_mouse_view), not a mod.
      return delay<PluginView[]>(listedPlugins());
    case "keyboard_mouse_view":
    case "keyboard_mouse_set_setting": {
      const at = mockPlugins.findIndex((p) => p.id === "keyboard-mouse");
      const found = mockPlugins[at];

      if (args.game !== "rac1" || !found) return delay(null);
      const mod: PluginView =
        command === "keyboard_mouse_set_setting"
          ? {
              ...found,
              settings: found.settings.map((s) =>
                s.key === args.key ? { ...s, value: args.value } : s,
              ),
            }
          : found;

      mockPlugins[at] = mod;

      return delay<PluginView>({
        ...mod,
        version: "Built in",
        author: "OpenRAC",
        enabled: true,
        state: "ready",
        kind: "always-on",
        native: false,
        hooks: [],
        path: "",
      });
    }
    case "multiplayer_server_test":
      // The official hub answers; any other does not, so both results can be seen.
      await delay(null);

      if (args.host !== "hub.openrac.dev")
        throw new Error(`no answer from ${String(args.host)}:${String(args.port)}`);

      return null;
    case "player_social":
      return delay(mockPlayerSocial(args.request as MockPlayerRequest));
    case "player_account":
      return delay(mockPlayerAccount(args.request as MockPlayerRequest));
    case "player_keyboard":
      // The browser's own keyboard types: the launcher's is for a controller.
      return delay(true);
    case "player_name_used":
      // A mod that uses the Multiplayer name is on, unless ?nomods.
      return delay(!query.has("nomods"));
    case "plugins_status":
      return delay<PluginStatus | null>(mockPluginStatus());
    case "plugins_set_enabled":
    case "plugins_move":
    case "plugins_set_setting":
    case "plugins_remove": {
      const at = mockPlugins.findIndex((p) => p.id === args.id);
      const mod = mockPlugins[at];

      if (!mod) throw new Error(`no mod ${String(args.id)}`);

      if (command === "plugins_set_enabled") {
        if (args.enabled && mod.state === "refused") throw new Error(mod.reason);
        mockPlugins[at] = {
          ...mod,
          enabled: !!args.enabled,
          state: args.enabled ? "ready" : "off",
        };
      } else if (command === "plugins_move") {
        mockPlugins.splice(at, 1);
        mockPlugins.splice(
          Math.max(0, Math.min(mockPlugins.length, at + (args.up ? -1 : 1))),
          0,
          mod,
        );
      } else if (command === "plugins_set_setting") {
        mockPlugins[at] = {
          ...mod,
          settings: mod.settings.map((s) => (s.key === args.key ? { ...s, value: args.value } : s)),
        };
      } else {
        mockPlugins = mockPlugins.filter((p) => p.id !== mod.id);
      }

      return delay<PluginView[]>(listedPlugins());
    }

    case "plugins_preview": {
      const url = typeof args.url === "string" ? args.url : "";

      if (!/github\.com\/[^/]+\/[^/]+/.test(url)) {
        throw new Error(
          `${url} is not a repository's address: paste one that starts with https://`,
        );
      }

      return delay<RemotePreview>(mockPreview(url));
    }

    case "plugins_install_remote": {
      const m = mockPreview(String(args.url)).mods.find((x) => x.id === args.id);

      if (!m) throw new Error(`no mod ${String(args.id)}`);
      if (!m.compatible) throw new Error(m.why ?? "it cannot be installed here");
      mockSources.mods[m.id] = {
        url: "https://github.com/OpenRAC/openrac-mods",
        path: m.path,
        version: m.version,
        tag: m.tag,
        commit: null,
        kind: m.kind,
        pin: mockSources.mods[m.id]?.pin ?? false,
      };

      return delay<RemoteInstalled>({
        kind: "plugin",
        id: m.id,
        name: m.name,
        version: m.version,
        replaced: true,
        enabled: true,
      });
    }

    case "plugins_check_updates":
      return delay({
        updates: Object.entries(mockSources.mods)
          .filter(([, s]) => !s.pin && s.version !== "1.1.0")
          .map(([id, s]) => ({
            id,
            installed: s.version,
            available: "1.1.0",
            tag: "v1.1.0",
            commit: null,
          })),
        errors: [],
      });

    case "plugins_update": {
      const s = mockSources.mods[String(args.id)];

      if (!s) throw new Error(`${String(args.id)} was not installed from a repository`);
      s.version = "1.1.0";

      return delay<RemoteInstalled>({
        kind: "plugin",
        id: String(args.id),
        name: "Lock-strafe",
        version: "1.1.0",
        replaced: true,
        enabled: true,
      });
    }

    case "deeplink_parse":
      return delay(mockParse(String(args.url)));
    // `?steam=noSteam`, `noUser`, `added`, `outdated`, `startedBySteam`, or `stuck` for a Steam
    // that does not close.
    case "steam_state":
      return delay(steamAsked() === "stuck" ? "notAdded" : (steamAsked() ?? "notAdded"));
    case "steam_add":
      if (steamAsked() === "stuck")
        throw new Error("Steam did not close. Close Steam, then try again.");

      return delay("added");
    case "shortcut_create":
      return delay(`/home/player/Desktop/${String(args.version).replace("/", "-")}.desktop`);
    case "startup_game":
      return delay(null);
    case "index_fetch":
      // Said, so a test sees that a page did not read the mod list by itself.
      console.info("[preview] index_fetch");

      return delay(mockIndexView());
    case "index_resolve":
      return delay(
        mockResolve(args.wanted as WantedMod[], (args.turnOff as string[] | undefined) ?? []),
      );
    case "mods_updates":
      return delay(mockUpdates());
    case "mods_auto_update":
      return delay(mockAutoUpdate((args.ids as string[] | null) ?? null, !!args.running));
    case "mods_last_update":
      return delay(mockLastUpdate());
    case "mods_crash_rollback":
      return delay<PluginView[]>(structuredClone(listedPlugins()));

    case "plugins_turn_on": {
      const views = mockPlugins.map((p) =>
        p.id === args.id ? { ...p, enabled: true, state: "ready" as const } : p,
      );

      mockPlugins = views;

      return delay({ views: structuredClone(views), alsoOn: [] });
    }

    case "plugins_dependents":
      return delay<[string, string][]>([]);
    case "plugins_orphans":
      return delay([]);
    case "plugins_remove_with":
      mockPlugins = mockPlugins.filter(
        (p) => p.id !== args.id && !(args.also as string[]).includes(p.id),
      );

      return delay<PluginView[]>(structuredClone(mockPlugins));
    case "index_details": {
      const m = mockIndex().mods.find((x) => x.id === args.id);

      return delay({
        id: String(args.id),
        readme: m?.readme ?? "",
        versions: (m?.versions ?? []).map((v) => ({ version: v.version, changelog: v.changelog })),
      });
    }
    case "index_apply":
      return mockApply(args.wanted as WantedMod[], (args.turnOff as string[] | undefined) ?? []);
    case "plugins_sources":
      return delay<ModSources>(structuredClone(mockSources));

    case "plugins_set_pin": {
      const s = mockSources.mods[String(args.id)];

      if (!s) throw new Error(`${String(args.id)} was not installed from a repository`);
      s.pin = !!args.pin;

      return delay<ModSources>(structuredClone(mockSources));
    }

    case "plugins_mod_folders":
      return delay<string[]>([typeof args.path === "string" ? args.path : ""]);

    case "plugins_install": {
      const path = typeof args.path === "string" ? args.path : "";

      // A name with "pack" in it stands for a data pack, which goes to the overrides.
      if (/pack/i.test(path)) return delay<PluginInstalled>({ kind: "pack" });
      const name =
        path
          .split(/[\\/]/)
          .at(-1)
          ?.replace(/\.zip$/i, "") ?? "mod";
      const id =
        name
          .toLowerCase()
          .replace(/[^a-z0-9]+/g, "-")
          .replace(/^-|-$/g, "") || "mod";
      const replaced = mockPlugins.some((p) => p.id === id);

      if (!replaced) {
        mockPlugins.push({
          ...mockPlugins[0],
          ...{
            id,
            name,
            settings: [],
            hooks: [],
            sharedHooks: [],
            path: `/home/you/plugins/${id}`,
          },
        } as PluginView);
      }

      return delay<PluginInstalled>({
        kind: "plugin",
        id,
        name,
        version: "1.0.0",
        replaced,
        enabled: true,
      });
    }

    case "open_level_in_editor":
      console.info(`[preview] ${command}`, args);

      return delay(null);

    case "inspect_saves": {
      const serial = typeof args.serial === "string" ? args.serial : "SCES_509.16";

      return delay({
        serial,
        memcardDir: `/home/you/.local/share/openrac/memcard/${serial}`,
        exists: true,
        gameFolderName: "BESCES-50916RATCHET",
        title: "Ratchet & Clank",
        coopSaves: [
          {
            slotIndex: 0,
            path: `/home/you/.local/share/openrac/memcard/${serial}/BESCES-50916RATCHET-coop/save0.bin`,
            bolts: 4200,
            planetName: "Novalis",
            timestamp: "2026-10-30 21:14:02",
            host: "Kero",
          },
        ],
        slots: [
          {
            slotIndex: 0,
            filename: "save0.bin",
            path: `/home/you/.local/share/openrac/memcard/${serial}/BESCES-50916RATCHET/save0.bin`,
            size: 59912,
            exists: true,
            isEmpty: false,
            editable: true,
            bolts: 1250,
            planetId: 0,
            planetName: "Veldin",
            timestamp: "2026-10-09 17:01:21",
            modifiedMillis: Date.now() - 3600000,
            // Played with mods: the mark beside the save (port/game/common/lib/mc.c).
            mods: [
              { id: "lock-strafe", version: "1.0.0" },
              { id: "camera-tweaks", version: "0.3.1" },
            ],
          },
          {
            slotIndex: 1,
            filename: "save1.bin",
            path: `/home/you/.local/share/openrac/memcard/${serial}/BESCES-50916RATCHET/save1.bin`,
            size: 59912,
            exists: true,
            isEmpty: false,
            editable: true,
            bolts: 4890,
            planetId: 3,
            planetName: "Kerwan",
            timestamp: "2026-10-09 17:21:44",
            modifiedMillis: Date.now() - 1800000,
            mods: null,
          },
          {
            slotIndex: 2,
            filename: "save2.bin",
            path: `/home/you/.local/share/openrac/memcard/${serial}/BESCES-50916RATCHET/save2.bin`,
            size: 59912,
            exists: true,
            isEmpty: true,
            editable: false,
            bolts: null,
            planetId: null,
            planetName: null,
            timestamp: null,
            modifiedMillis: null,
          },
          {
            slotIndex: 3,
            filename: "save3.bin",
            path: `/home/you/.local/share/openrac/memcard/${serial}/BESCES-50916RATCHET/save3.bin`,
            size: 59912,
            exists: true,
            isEmpty: true,
            editable: false,
            bolts: null,
            planetId: null,
            planetName: null,
            timestamp: null,
            modifiedMillis: null,
          },
          {
            slotIndex: 4,
            filename: "save4.bin",
            path: `/home/you/.local/share/openrac/memcard/${serial}/BESCES-50916RATCHET/save4.bin`,
            size: 59912,
            exists: true,
            isEmpty: true,
            editable: false,
            bolts: null,
            planetId: null,
            planetName: null,
            timestamp: null,
            modifiedMillis: null,
          },
        ],
        backups: [
          {
            name: ".backup_1791560000_checkpoint",
            path: `/home/you/.local/share/openrac/memcard/${serial}/.backup_1791560000_checkpoint`,
            note: "checkpoint",
            createdMillis: Date.now() - 86400000,
            totalSize: 364544,
          },
        ],
      });
    }

    case "backup_saves": {
      const serial = typeof args.serial === "string" ? args.serial : "SCES_509.16";
      const note = typeof args.note === "string" && args.note.trim() ? args.note.trim() : null;
      const name = `.backup_${Math.floor(Date.now() / 1000)}${note ? `_${note.replace(/\s+/g, "_")}` : ""}`;

      return delay({
        name,
        path: `/home/you/.local/share/openrac/memcard/${serial}/${name}`,
        note,
        createdMillis: Date.now(),
        totalSize: 364544,
      });
    }

    case "restore_backup":
      return delay(null);
    case "pcsx2_memcards_dir":
      return delay("/home/you/.config/PCSX2/memcards");
    case "import_pcsx2_saves":
      return delay({ folders: ["BESCES-50916RATCHET"], files: 8, backup: null });

    // An OpenRAC saves file (core/src/save_transfer.rs). `?saves=other` previews another game's
    // file, `?saves=damaged` a damaged one.
    case "export_saves": {
      const serial = typeof args.serial === "string" ? args.serial : "SCES_509.16";
      const slots = [
        mockTransferSlot(serial, 0, 0, "Veldin", 1250),
        mockTransferSlot(serial, 1, 3, "Kerwan", 4890),
      ].filter((s) => args.slot == null || s.slotIndex === args.slot);

      return delay<ExportedSaves>({
        saved: `~/Downloads/OpenRAC saves ${serial} 2026-11-02.zip`,
        slots,
      });
    }

    case "preview_save_import": {
      const serial = typeof args.serial === "string" ? args.serial : "SCES_509.16";

      if (query.get("saves") === "other")
        throw new Error(
          `These saves are from another game or disc (Ratchet & Clank, SCUS_971.99), not this one (${serial}): they can only be imported there.`,
        );
      if (query.get("saves") === "damaged")
        throw new Error(
          "saves.zip is damaged: BESCES-50916RATCHET/save1.bin is not the file that was exported",
        );

      return delay<SaveImportPreview>({
        serial,
        title: "Ratchet & Clank",
        launcherVersion: packageFile.version,
        created: "2026-11-02T14:05:00Z",
        slots: [
          {
            slot: mockTransferSlot(serial, 1, 8, "Batalia", 12650),
            replaces: mockTransferSlot(serial, 1, 3, "Kerwan", 4890),
          },
          { slot: mockTransferSlot(serial, 2, 12, "Hoven", 30210), replaces: null },
        ],
        cardHasSaves: true,
      });
    }

    case "import_saves":
      return delay({
        folders: ["BESCES-50916RATCHET"],
        files: 3,
        backup: {
          name: `.backup_${Math.floor(Date.now() / 1000)}_before_import`,
          path: "/home/you/.local/share/openrac/memcard/SCES_509.16/.backup_x_before_import",
          note: "before import",
          createdMillis: Date.now(),
          totalSize: 364544,
        },
      });

    // Copies between the discs of one game: Ratchet & Clank's PAL page offers the US card's
    // saves, the US page the PAL card's (`?saves=nocopy`: no other disc has any,
    // `?saves=twocopies`: the PAL page offers the US and Japanese cards).
    case "save_copy_sources": {
      if (query.get("saves") === "nocopy") return delay<SaveCopySource[]>([]);
      const us = { serial: "SCUS_971.99", region: "NTSC-U", saves: 2 };
      const japan = { serial: "SCPS_150.37", region: "NTSC-J", saves: 1 };

      return delay<SaveCopySource[]>(
        args.serial === "SCUS_971.99"
          ? [{ serial: "SCES_509.16", region: "PAL", saves: 2 }]
          : args.serial === "SCES_509.16"
            ? query.get("saves") === "twocopies"
              ? [us, japan]
              : [us]
            : [],
      );
    }

    case "preview_save_copy": {
      const serial = typeof args.serial === "string" ? args.serial : "SCUS_971.99";
      const from = typeof args.from === "string" ? args.from : "SCES_509.16";
      const folder = serial === "SCUS_971.99" ? "BASCUS-97199RATCHET" : "BESCES-50916RATCHET";
      const us = (s: SaveArchiveSlot) => ({ ...s, folder });

      return delay<SaveImportPreview>({
        serial: from,
        title: "Ratchet & Clank",
        launcherVersion: "",
        created: new Date().toISOString(),
        slots: [
          {
            slot: us(mockTransferSlot(serial, 0, 8, "Batalia", 12650)),
            replaces: us(mockTransferSlot(serial, 0, 3, "Kerwan", 4890)),
          },
          { slot: us(mockTransferSlot(serial, 1, 12, "Hoven", 30210)), replaces: null },
        ],
        cardHasSaves: true,
      });
    }

    case "copy_saves":
      return delay({
        folders: ["BASCUS-97199RATCHET"],
        files: 2,
        backup: {
          name: `.backup_${Math.floor(Date.now() / 1000)}_before_copy_from_PAL`,
          path: "/home/you/.local/share/openrac/memcard/SCUS_971.99/.backup_x_before_copy_from_PAL",
          note: "before copy from PAL",
          createdMillis: Date.now(),
          totalSize: 364544,
        },
      });
    case "reports_list":
      return delay<ReportEntry[]>(args.game === "rac1" ? mockReports : []);
    case "report_delete":
      mockReports = mockReports.filter((e) => e.file !== args.file);

      return delay(null);

    case "reports_delete_all": {
      const count = mockReports.length;

      mockReports = [];

      return delay(count);
    }

    case "latest_crash":
      return delay(
        query.has("crash") &&
          mockReports.includes(mockCrash) &&
          mockCrash.time >= Number(args.since ?? 0)
          ? mockCrash
          : null,
      );
    case "report_text":
      return delay(
        "**OpenRAC: the game stopped unexpectedly**\n\n- What happened: access (SIGSEGV) at game address 0x0F000000, which is not mapped\n- Where: Batalia (level 6)\n- OpenRAC: 0.7.1, commit ceffee00; launcher 0.7.1\n\n```\n4 Ratchet & Clank (PAL) 0x0000000104f1b3c0 func_0012DB18 + 68\n```\n",
      );
    case "report_save":
      return delay(
        `~/Downloads/OpenRAC-${String(args.file)
          .split("/")
          .pop()
          ?.replace(/\.(txt|log)$/, "")}.zip`,
      );
    case "differences":
      return delay<Differences>(mockDifferences(String(args.game), String(args.version)));

    case "set_game_fix": {
      const now = mockDifferences(String(args.game), String(args.version));
      const fix = now.entries.find((e) => e.id === args.id && e.kind === "fix" && e.setting);

      if (!fix?.setting)
        throw new Error(`${String(args.id)} is not something that can be switched off`);
      const key = `${now.game}/${now.version}`;
      const values = fixValues.get(key) ?? new Map<string, boolean>();

      values.set(fix.setting.key, Boolean(args.on));
      fixValues.set(key, values);

      return delay<Differences>(mockDifferences(now.game, now.version));
    }

    case "file_places":
      return delay(
        mockFilePlaces(
          typeof args.game === "string" ? args.game : null,
          typeof args.version === "string" ? args.version : null,
          config.developer,
        ),
      );
    case "open_file_place":
      console.info(`[preview] ${command}`, args);

      return delay(null);
    case "shortcuts_view":
      return delay(mockShortcuts());
    case "shortcuts_set":
      return delay(
        mockSetShortcut(String(args.id), typeof args.keys === "string" ? args.keys : null),
      );
    case "shortcuts_reset":
      return delay(mockResetShortcuts());
    case "controls_view":
      return delay<ControlsView>(
        mockControlsView(
          typeof args.game === "string" ? args.game : null,
          typeof args.player === "number" ? args.player : null,
        ),
      );
    case "controls_reset_player":
      return delay<ControlsView>(
        mockControlsResetPlayer(args.scope as ControlsScope, Number(args.player)),
      );
    case "controls_set":
      return delay<ControlsView>(
        mockControlsSet(
          args.scope as ControlsScope,
          String(args.key),
          typeof args.value === "string" ? args.value : null,
        ),
      );
    case "controls_reset":
      return delay<ControlsView>(mockControlsReset(args.scope as ControlsScope));
    case "controls_reset_players":
      return delay<ControlsView>(mockControlsResetPlayers());
    case "controls_export":
      return delay<null>(null);

    case "controls_import": {
      const scope = args.scope as ControlsScope;

      return delay<ControlsView>(mockControlsView(scope.kind === "game" ? scope.game : null));
    }

    case "controls_copy":
      return delay<ControlsView>(mockControlsCopy(String(args.from), String(args.to)));
    case "read_save":
      return delay<SaveView>(
        mockSave(
          typeof args.serial === "string" ? args.serial : "SCES_509.16",
          Number(args.slot ?? 0),
        ),
      );
    case "read_save_rac3":
      return delay<Rac3SaveView>(mockSaveRac3(String(args.serial), Number(args.slot ?? 0)));
    case "write_save_rac3": {
      const fields = args.fields as Rac3SaveFields;

      if (fields.bolts > 2_147_483_647) throw new Error("bolts go up to 2147483647");
      savedRac3[`${String(args.serial)}/${String(args.slot)}`] = structuredClone(fields);
      const name = `.backup_${String(Math.floor(Date.now() / 1000))}_before_edit_slot${String(Number(args.slot) + 1)}`;

      return delay<Rac3WriteResult>({
        backup: {
          name,
          path: `/home/you/.local/share/openrac/memcard/${String(args.serial)}/${name}`,
          note: `Before editing slot ${String(Number(args.slot) + 1)}`,
          createdMillis: Date.now(),
          totalSize: 552000,
        },
        view: mockSaveRac3(String(args.serial), Number(args.slot)),
      });
    }
    case "read_save_rac2":
      return delay<Rac2SaveView>(mockSaveRac2(String(args.serial), Number(args.slot ?? 0)));
    case "read_save_rac2_extra":
      return delay<Rac2ExtraView>(mockRac2Extra(String(args.serial), Number(args.slot ?? 0)));

    case "write_save_rac2_extra": {
      const name = `.backup_${String(Math.floor(Date.now() / 1000))}_before_edit_slot${String(Number(args.slot) + 1)}`;

      return delay<Rac2ExtraWriteResult>({
        backup: {
          name,
          path: `/home/you/.local/share/openrac/memcard/${String(args.serial)}/${name}`,
          note: `Before editing slot ${String(Number(args.slot) + 1)}`,
          createdMillis: Date.now(),
          totalSize: 456192,
        },
        view: mockWriteRac2Extra(
          String(args.serial),
          Number(args.slot),
          args.fields as Rac2ExtraFields,
        ),
      });
    }

    case "write_save_rac2": {
      const fields = args.fields as Rac2SaveFields;

      if (fields.bolts > 2_147_483_647) throw new Error("bolts go up to 2147483647");
      savedRac2[`${String(args.serial)}/${String(args.slot)}`] = structuredClone(fields);
      const name = `.backup_${Math.floor(Date.now() / 1000)}_before_edit_slot${Number(args.slot) + 1}`;

      return delay<Rac2WriteResult>({
        backup: {
          name,
          path: `/home/you/.local/share/openrac/memcard/${String(args.serial)}/${name}`,
          note: `Before editing slot ${Number(args.slot) + 1}`,
          createdMillis: Date.now(),
          totalSize: 456192,
        },
        view: mockSaveRac2(String(args.serial), Number(args.slot)),
      });
    }

    case "write_save": {
      const key = `${String(args.serial)}/${String(args.slot)}`;
      const change = args.change as SaveChange;

      if (change.kind === "fields") {
        if (change.fields.bolts > 2_147_483_647) throw new Error("bolts go up to 2147483647");
        savedFields[key] = structuredClone(change.fields);
      } else {
        if (!config.saveEditorAdvanced)
          throw new Error("raw edits need the advanced save editor (Settings)");
        const raw = (savedRaw[key] ??= {});

        for (const c of change.chunks)
          raw[`${c.section === null ? "g" : String(c.section)}:${String(c.id)}`] = c.hex;
      }

      const view = mockSave(String(args.serial), Number(args.slot));
      const name = `.backup_${Math.floor(Date.now() / 1000)}_before_edit_slot${Number(args.slot) + 1}`;

      return delay<WriteResult>({
        backup: {
          name,
          path: `/home/you/.local/share/openrac/memcard/${String(args.serial)}/${name}`,
          note: `Before editing slot ${Number(args.slot) + 1}`,
          createdMillis: Date.now(),
          totalSize: 364544,
        },
        view,
      });
    }

    case "pick_disc":
      return delay("/data/user/0/dev.openrac.launcher/files/discs/game.iso");
    case "tools_ready":
      // The APK's copy of OpenRAC, unpacked by the time the preview asks.
      return delay(null);
    case "gpu_drivers":
      return delay(structuredClone(gpu));

    case "gpu_driver_import": {
      const driver = { ...turnip, id: `Turnip-25.3.0`, version: "25.3.0" };

      gpu = { ...gpu, drivers: [...gpu.drivers.filter((d) => d.id !== driver.id), driver] };

      return delay({ driver });
    }

    case "gpu_driver_select":
      gpu = { ...gpu, selected: (args.id as string | null) ?? null };

      return delay(null);
    case "gpu_driver_remove":
      gpu = {
        ...gpu,
        drivers: gpu.drivers.filter((d) => d.id !== args.id),
        selected: gpu.selected === args.id ? null : gpu.selected,
      };

      return delay(null);
    case "background_status":
      return delay(null);
    // `?playing` in the preview: the Android game runs beside the launcher.
    case "game_status":
      return delay({ running: gameRunning, library: gameRunning ? "openrac-rac1-pal" : null });
    case "game_window":
      if (args.stop) gameRunning = false;

      return delay(null);
    case "update_check":
    case "launcher_update_check":
    case "forge_releases":
      return delay(null);
    case "forge_commits":
      if (query.has("nochanges")) throw new Error("git.openrac.dev could not be reached");

      return delay(
        MOCK_COMMITS.slice(0, Number(query.get("commits") ?? MOCK_COMMITS.length)).map((line) => ({
          hash: line.slice(0, 9),
          subject: line.slice(10),
        })),
      );
    case "launcher_python_busy":
      return delay(false);
    case "update_install":
      return delay(null);
    default:
      throw new Error(`the preview has no ${command}: add it to src/lib/mock.ts`);
  }
}

// ---- launcher updates ----------------------------------------------------------------

/** The preview's answer to "is a newer launcher out?": ?update (one is, and installs itself;
 *  with ?download only from its page, with ?nobuild none for this system yet, with ?nochanges without its commits), ?latest (none), ?offline (the server cannot be reached); on the
 *  other channel (SWITCHTO; ?devbuild with Stable chosen) the older release.
 *  Undefined: no switch, so the real check runs. */
export function mockUpdate(
  current: string,
  switchTo: UpdateChannel | null = null,
): UpdateInfo | null | Error | undefined {
  if (query.has("offline")) return new Error("git.openrac.dev could not be reached");
  if (query.has("latest")) return null;
  if (!query.has("update") && !switchTo) return undefined;
  const [major = 0, minor = 0] = current
    .replace(/^[^0-9]*/, "")
    .split(".")
    .map((n) => parseInt(n, 10) || 0);
  const version =
    switchTo === "stable" ? `${major}.${Math.max(0, minor - 1)}.0` : `${major}.${minor + 1}.0`;

  const dev = query.has("devbuild") && !switchTo;

  return {
    version: dev ? "1.2.1-dev.1040688" : version,
    commit: dev ? "1555c093f" : "",
    tag: `v${version}`,
    url: "https://git.openrac.dev/OpenRAC/OpenRAC/releases",
    name: `OpenRAC Launcher v${version}`,
    body: [
      "- Every game has the same page; the list on the left switches between them.",
      "- Develop: the checkout and each version's decompilation in one tab.",
      "- Ratchet & Clank: Size Matters joins the games.",
      "- Help beside your saves: a crash report to send in two clicks.",
    ].join("\n"),
    publishedAt: new Date(Date.now() - 86400000).toISOString(),
    size: query.has("nobuild") ? null : MOCK_PACKAGE,
    canInstallDirectly: !query.has("download") && !query.has("nobuild"),
    missingBuild: query.has("nobuild"),
    switchTo,
  };
}

/** The commits of the preview's update. */
const MOCK_COMMITS = [
  "1555c093f chore(release): develop for master",
  "c94e60ba6 fix(rac3): Veldin's flying carrier no longer crashes the game when it is destroyed (#1481)",
  "48e203ed2 fix(rac3): the multiplayer HUD and menus have their frames and places again (#1480)",
  "a0ed2c062 fix(baker): keep Embree's thread count still while a scene is built (#1478)",
  "096bdf692 chore(release): develop for master",
  "15e9c709c fix: two checks the dev build failed on (water_gpu, hostgen's file order on Windows) (#1476)",
  "d496ad81b fix(port): archive with llvm-ar on macOS (#1475)",
  "cea58cc17 fix(rac3): no cast warnings in the multiplayer menus' keyboard and pointer (#1474)",
  "62b617c76 feat(rac3): replace the assembly from the disc with C (#1452)",
  "22fe035ba fix(rac3): smooth background behind the multiplayer menus, typing on NTSC-U's on-screen keyboard (#1470)",
  "e948ca293 fix(rac3): one picture behind the multiplayer menus, keys in the prompts, typing on the on-screen keyboard (#1469)",
  "efbc14853 chore(import): move rac2-decomp to its named and sorted source (#1468)",
  "e49076f98 chore(import): move rac3-decomp to its named and sorted source (#1467)",
  "2e53d8f01 feat(sdk): give mods game memory that lasts across level loads (#1466)",
  "796e03a8a feat(rac3): let a server put pages of its own in the online menus (#1465)",
  "46f3f0244 feat(rac3): live multiplayer maps behind the online menus (#1454)",
  "f3278f872 fix(port): keep a loaded save's mod data when the game saves it again (#1464)",
  "c08da4a30 feat(rac3): a new native online menu for Up Your Arsenal (#1447)",
  "ebba4a728 fix: widen the view as soon as a cutscene ends (#1463)",
  "9c759801d fix: soften the metal shine in HDR (#1462)",
  "bf4911f61 feat: keep cutscenes in their own frame, add blurred bars (#1461)",
  "90ba93eb6 fix(port): keep movies in 16:9 inside the chosen picture (#1459)",
  "93cb11818 fix(port): keep still glass panes still between ticks on Blarg (#1460)",
  "1a4e7de75 fix(textures): draw SVG pack pictures as if made at the screen's size (#1458)",
  "605876122 fix(launcher): say up to date when the updater finds nothing newer (#1456)",
  "f960395fe fix(launcher): install a release's Android build and explain install errors (#1455)",
  "1dea6f7e3 fix(port): use a common safe SPIR-V optimization pass set (#1453)",
  "be8429f9e fix(rac3): call the port's wrappers from the levels' main loop (#1450)",
  "323bc6960 feat(rac3): run objects of other multiplayer maps, and editor skins in rac2 and rac3 (#1405)",
  "d93546344 fix(textures): keep big PCSX2 packs within a phone's memory (#1449)",
  "245d92cf8 fix(port): keep a movie's sound ahead of the device (#1446)",
  "0ddccb4c4 fix(launcher): read progress from openrac.dev instead of bytematch.dev (#1448)",
  "28e2a6268 fix(ci): the AppImage carries libfontconfig (#1445)",
  "182cb663e fix(rac2): keep arena trap bases out of Maktar's and Joba's sky (#1444)",
  "6d19f7b41 chore(deps): update npm packages (#1409)",
  "6d82ce9ee fix(rac2): hide a far room's ceiling from Yeedil's sky (#1443)",
  "a5eb6376f ci: run the Vulkan and baker tests only for a dev release (#1451)",
  "30c053e26 feat(port): hide the ship, fine turning and a panorama lens in photo mode (#1437)",
  "1e27c1f55 feat(port): nicer on-screen button editing, menu headings in Inter (#1440)",
];

/** The size of the preview's package. */
const MOCK_PACKAGE = 260_634_195;

/** The preview's install: a download of a few seconds, then installing; ?updatefail stops
 *  it part way, as a lost connection would. Nothing restarts in a browser. */
export async function mockInstall(onProgress?: UpdateProgressCallback): Promise<void> {
  const total = MOCK_PACKAGE;

  for (let done = 0; done <= total; done += total / 20) {
    await new Promise((r) => setTimeout(r, 120));
    if (query.has("updatefail") && done > total * 0.4)
      throw new Error("the download stopped: the connection was lost");
    onProgress?.({
      stage: "downloading",
      percent: Math.round((done / total) * 100),
      downloadedBytes: done,
      totalBytes: total,
    });
  }

  onProgress?.({ stage: "installing", percent: 100, downloadedBytes: total, totalBytes: total });
  await new Promise((r) => setTimeout(r, 900));
  onProgress?.({ stage: "ready", percent: 100, downloadedBytes: total, totalBytes: total });
}
