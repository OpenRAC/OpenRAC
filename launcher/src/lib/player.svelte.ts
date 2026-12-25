// What a player can do with a game right now: one answer, used by Android's disc
// shelf and the game's page, so the main button says and does the same thing in both.
import type { IconName } from "$components/Icon.svelte";

import { beforeOnline } from "./account.svelte";
import type { ActionView, GameView, VersionView } from "./api";
import { api, errorText, onAndroid, pickFolder, pickIso } from "./api";
import {
  acceptWarning,
  app,
  cancel,
  copyingDisc,
  failedKey,
  findDiscImage,
  forgetWarning,
  gameWindow,
  guard,
  installGame,
  jobs,
  refresh,
  run,
  runChain,
  saveConfig,
  showLaunch,
  toast,
} from "./app.svelte";
import { choiceFor, pickVersion } from "./discChoice";
import { onIOS } from "./ios";
import { beforePlay } from "./modAutoUpdate.svelte";
import { askPlace } from "./places.svelte";
import { phaseLabel } from "./progress";
import type { Job } from "./queue";
import { PLAY_ACTIONS } from "./reports";

export type PlayerKind =
  | "installing" // the disc is being read
  | "set-up" // nothing is set up yet: choose the disc image
  | "unavailable" // set up, but this game has no port to play yet
  | "other-disc" // the player's disc is another version of this game
  | "playing"
  | "return" // Android: the game runs beside the launcher, in a window of its own
  | "building"
  | "play"
  | "build"
  | "levels" // built, but the levels the game draws are not read from the disc yet
  | "rebuild" // not built, and Rebuild can make it again (rebuildSteps)
  | "find-disc" // a step that reads the disc image is next, and the image is gone
  | "blocked"; // a port exists but something it needs is missing

export interface PlayerState {
  kind: PlayerKind;
  /** The main button's words. */
  label: string;
  icon: IconName;
  /** One line under the button: what it will do, or why it cannot. While a job runs, its step in plain
   *  words (progress.ts); the page shows that with the job's progress instead (JobProgress.svelte). */
  hint: string;
  /** The button is the page's main action (orange), not a stop or a dead end. */
  primary: boolean;
  disabled: boolean;
  /** The job the button stops, while one runs. */
  job: Job | null;
  /** A few words for a list: "Ready to play", "Not available yet". */
  status: string;
  tone: "ok" | "warn" | "info";
}

const live = (j: Job) => j.state === "queued" || j.state === "running";

function jobOf(v: VersionView, ids: string[]): Job | null {
  return (
    jobs.list.find(
      (j) =>
        j.scope.kind === "version" && j.scope.key === v.key && ids.includes(j.actionId) && live(j),
    ) ?? null
  );
}

/** The launcher is running V's game, which writes its memory card too. The game with
 *  the player's mods counts too: it is the same program, writing the same card. */
export function isPlaying(v: VersionView): boolean {
  return jobOf(v, PLAY_ACTIONS) !== null;
}

const action = (v: VersionView, id: string): ActionView | null =>
  v.actions.find((a) => a.id === id && a.thisPlatform) ?? null;

/** The image of GAME to set it up from: the one in the player's games folder, if it holds one;
 *  the chosen disc when the launcher knows more than one, from the games folder or the
 *  image it was set up from before. */
export function foundDisc(game: string): { path: string; inFolder: boolean } | null {
  const choice = choiceFor(app.discChoices, game);
  const chosen = choice?.chosen;
  const found = app.discs.find((d) => d.game === game && (!chosen || d.version === chosen));

  if (found) return { path: found.path, inFolder: true };
  const picked = choice ? choice.images[choice.chosen] : undefined;

  return picked ? { path: picked, inFolder: false } : null;
}

const fileName = (path: string) => path.split(/[\\/]/).pop() ?? path;

/**
 * Sets a game up and goes on to what playing needs next without being asked (prepare: the build,
 * then the levels), stopping when it is ready to play. IMAGE: from the games folder; without one
 * the player picks the image.
 */
export async function setUp(
  game: string,
  title: string,
  image?: string,
  place?: string,
): Promise<boolean> {
  if (!(await installGame(game, title, image, place))) return false;
  await refresh();
  const g = app.library?.games.find((x) => x.id === game);
  const v = g ? playerVersion(g) : null;

  if (v && action(v, "play")?.state !== "planned") await prepare(v);

  return true;
}

/**
 * The player names the folder their PlayStation 2 games are in; every game OpenRAC knows in it
 * that can be played and is not set up yet is set up, one after the other. Resolves to how many
 * games the folder holds (0: none found), or null when no folder was chosen.
 */
export async function chooseGamesFolder(): Promise<number | null> {
  // Where the games go: asked once, before the picker on Android (the disc is copied there).
  let place: string | undefined;

  if (onAndroid) {
    const chosen = await guard(
      askPlace("Install to", "Continue", app.config?.installPlace ?? null),
    );

    if (!chosen || !app.config) return null;
    place = chosen;
    const card = chosen !== app.config.installDir ? chosen : undefined;

    // The SD card's discs are looked through as well once it is the place (lib.rs scan).
    await saveConfig({ ...app.config, installPlace: card ?? null });
    // Android's picker gives files, not folders: the player picks a disc image, which is copied
    // into the app's own games folder (the Rust side's default there); its games are set up below.
    if (
      !(await copyingDisc((progress) =>
        guard(pickIso("Select your legitimately obtained disc image", progress, card)),
      ))
    )
      return null;
  } else {
    const dir = await pickFolder("Choose the folder with your PlayStation 2 games");

    if (!dir || !app.config) return null;
    await saveConfig({ ...app.config, discsDir: dir });
  }

  await refresh();
  const found = [...app.discs];

  if (!found.length) {
    toast("No Ratchet & Clank disc image (.iso or .chd) was found in that folder.", "error");

    return 0;
  }

  for (const disc of found) {
    const game = app.library?.games.find((g) => g.id === disc.game);
    const version = game?.versions.find((x) => x.key === disc.version);
    const play = version ? action(version, "play") : null;

    if (game && !game.install?.extracted && play && play.state !== "planned") {
      place ??=
        (await guard(askPlace("Install to", "Continue", app.config.installPlace ?? null))) ??
        undefined;
      if (!place) return found.length;
      // The game's disc the player chose, when two are known.
      await setUp(disc.game, disc.title, foundDisc(disc.game)?.path ?? disc.path, place);
    }
  }

  return found.length;
}

/** The version a player means by "this game": the one their set-up disc is, else the first one
 *  whose disc image was found, else the first one that can be played. With two of its
 *  discs known, the one chosen on the game's page (discChoice.ts). */
export function playerVersion(game: GameView): VersionView | null {
  return pickVersion(game.versions, {
    chosen: choiceFor(app.discChoices, game.id)?.chosen,
    own: game.install?.extracted?.version,
    found: app.discs.filter((d) => d.game === game.id).map((d) => d.version),
    playable: (v) => {
      const play = action(v, "play");

      return !!play && play.state !== "planned";
    },
  });
}

/** Play waits for the game's program, which is not there, and this launcher has no step that
 *  builds it (an installer that carries neither, such as Going Commando's in launcher 1.0.0). */
export function missingProgram(v: VersionView): boolean {
  const builds = [action(v, "port-rebuild"), action(v, "port-build")].filter(
    (a) => a?.thisPlatform,
  );

  return !!action(v, "play")?.missingArtifact && builds.length === 0;
}

/** The game is built for this computer: its program is there (on Android, the APK's), whether or
 *  not its levels are ready yet. */
export function isBuilt(game: GameView, v: VersionView): boolean {
  return !!game.install?.compiled || !!action(v, "play")?.done;
}

/**
 * What Rebuild runs: the build from scratch where this platform builds, else (Android, which plays
 * the game its APK carries) the levels read from the disc again and checked. Null when it cannot run,
 * and when the game's program is not there with nothing to build it (missingProgram): reading the
 * levels again would leave Play just as blocked, and Rebuild would be offered again, forever.
 */
export function rebuildSteps(v: VersionView): ActionView[] | null {
  const builds = [action(v, "port-rebuild"), action(v, "port-build")].filter((a) => a !== null);

  if (builds.length) {
    const build = builds.find((a) => a.runnable);

    return build ? [build] : null;
  }

  if (missingProgram(v)) return null;
  const levels = action(v, "port-levels");
  const check = action(v, "port-levels-check");
  const part = action(v, "port-part");

  return levels?.runnable
    ? [...(part?.runnable ? [part] : []), levels, ...(check ? [check] : [])]
    : null;
}

/**
 * What the "an update is ready" notice runs for a game built by an older OpenRAC: the build from
 * scratch (port-rebuild), or with the Incremental builds setting (developers) the incremental one
 * (port-build), unless the build folder is unusable (VersionView.portCleanReason: no stamp from
 * OpenRAC's build, another OpenRAC version), when it is still from scratch and says why. Null when
 * neither can run.
 */
export function updateStep(
  v: VersionView,
  incremental: boolean,
): { action: ActionView; incremental: boolean; cleanBecause: string | null } | null {
  const full = action(v, "port-rebuild");
  const build = action(v, "port-build");
  const usable = (a: ActionView | null): a is ActionView => !!a?.thisPlatform && a.runnable;
  const cleanBecause = incremental && v.portCleanReason && usable(full) ? v.portCleanReason : null;

  if (incremental && !cleanBecause && usable(build))
    return { action: build, incremental: true, cleanBecause: null };

  return usable(full) ? { action: full, incremental: false, cleanBecause } : null;
}

export function playerState(game: GameView, v: VersionView): PlayerState {
  const play = action(v, "play");
  const build = action(v, "port-build");
  const levels = action(v, "port-levels");
  const check = action(v, "port-levels-check");
  /** A copy that carries the game built without the disc (an installer's Up Your Arsenal): its code
   *  still in assembly, translated from the disc and compiled on this machine (tools/asm_part.py),
   *  as a checkout's Build the game does with the whole game. */
  const part = action(v, "port-part");
  /** The disc's files the game reads (tools/extractor.py writes them and their sector map): a
   *  set-up made before the game read them has only the image. */
  const files = action(v, "disc-files");
  const setUp = game.install?.extracted ?? null;
  const other =
    setUp && setUp.version !== v.key
      ? (game.versions.find((o) => o.key === setUp.version) ?? null)
      : null;
  const installing = jobs.list.find((j) => j.actionId === `install:${v.game}` && live(j)) ?? null;
  const base = { primary: false, disabled: false, job: null as Job | null };
  /** Android: a game whose Play the APK leaves out, as it carries no library for it. */
  const notInApp =
    onAndroid && !play && v.actions.some((a) => a.id === "play" && a.state !== "planned");
  const noBuildHint = `This app does not carry ${game.title}: an APK built with it (tools/build_android.py) builds it from your disc.`;

  if (installing) {
    return {
      ...base,
      kind: "installing",
      label: installing.state === "queued" ? "Waiting…" : "Stop",
      icon: "x",
      hint: phaseLabel(installing),
      job: installing,
      status: "Setting up…",
      tone: "warn",
    };
  }

  // The drive or SD card the game was put on is not there: not "set it up again".
  if (game.install?.place.missing) {
    const [what, name] = onAndroid ? ["an SD card", "SD card"] : ["a drive", "drive"];

    return {
      ...base,
      kind: "blocked",
      label: onAndroid ? "SD card not found" : "Drive not found",
      icon: "disc",
      hint: `${game.title} is on ${what} that is not connected. Put it back, or choose "Forget the missing ${name}" in the menu to set it up again.`,
      disabled: true,
      status: onAndroid ? "SD card not found" : "Drive not found",
      tone: "warn",
    };
  }

  if (onIOS && !play) {
    return {
      ...base,
      kind: "unavailable",
      label: "Not available on iOS",
      icon: "play",
      hint: "This iOS version does not include an engine for this game.",
      disabled: true,
      status: "Not available on iOS",
      tone: "info",
    };
  }

  if (!setUp) {
    const planned = !play || play.state === "planned";
    const found = foundDisc(v.game);

    return {
      ...base,
      kind: "set-up",
      label: found ? "Setup" : "Setup from your disc",
      icon: "disc",
      hint: notInApp
        ? `${noBuildHint} You can run Setup now.`
        : planned
          ? "Not playable yet. You can run Setup now, so it is ready later."
          : found
            ? `${found.inFolder ? "Found in your games folder" : "Your disc image"}: ${fileName(found.path)}`
            : "Choose the image (.iso or .chd) of your own disc. OpenRAC never downloads a game.",
      primary: !planned,
      status: planned ? "Not playable yet" : "No setup yet",
      tone: planned ? "info" : "warn",
    };
  }

  if (!play || play.state === "planned") {
    return {
      ...base,
      kind: "unavailable",
      label: "Not playable yet",
      icon: "play",
      hint: "Setup done. The PC port is not ready yet.",
      disabled: true,
      status: "Not playable yet",
      tone: "info",
    };
  }

  if (notInApp) {
    return {
      ...base,
      kind: "unavailable",
      label: "Not playable here yet",
      icon: "play",
      hint: noBuildHint,
      disabled: true,
      status: "Not playable here yet",
      tone: "info",
    };
  }

  if (other) {
    return {
      ...base,
      kind: "other-disc",
      label: "Play",
      icon: "play",
      // Only a developer view shows another version than the disc's (playerVersion picks the
      // disc's): no region words, which a player never needs.
      hint: "Setup is from another disc. Run Setup from this one to play it.",
      disabled: true,
      status: "Setup from another disc",
      tone: "info",
    };
  }

  if (
    onAndroid &&
    app.game?.running &&
    (!app.game.library || app.game.library.startsWith(`openrac-${v.game}`))
  ) {
    return {
      ...base,
      kind: "return",
      label: "Return to game",
      icon: "play",
      hint: "The game is running. It waits where you left it while the launcher is open.",
      primary: true,
      status: "Running",
      tone: "ok",
    };
  }

  const playing = jobOf(v, PLAY_ACTIONS);

  if (playing) {
    return {
      ...base,
      kind: "playing",
      label: playing.state === "queued" ? "Waiting…" : "Stop the game",
      icon: "x",
      hint: phaseLabel(playing),
      job: playing,
      status: "Running",
      tone: "ok",
    };
  }

  const building = jobOf(v, [
    "disc-files",
    "port-build",
    "port-rebuild",
    "port-part",
    "port-levels",
    "port-levels-check",
  ]);

  if (building) {
    return {
      ...base,
      kind: "building",
      label: building.state === "queued" ? "Waiting…" : "Stop",
      icon: "x",
      hint: phaseLabel(building),
      job: building,
      status:
        building.actionId === "port-part" ||
        (building.actionId.startsWith("port-") && building.actionId.endsWith("build"))
          ? "Building…"
          : "Getting ready…",
      tone: "warn",
    };
  }

  if (play.runnable) {
    // Play never builds: an outdated game is recommended a rebuild, in a notice on its page.
    return {
      ...base,
      kind: "play",
      label: "Play",
      icon: "play",
      hint: "",
      primary: true,
      status: "Ready to play",
      tone: "ok",
    };
  }

  if (files?.runnable && !files.done) {
    return {
      ...base,
      kind: "levels",
      label: "Unpack and play",
      icon: "disc",
      hint: "Writes your disc's data out as the files the game reads, then gets the rest ready and starts it. A few minutes and about as much space as the disc, once.",
      primary: true,
      status: "Needs the disc's files",
      tone: "warn",
    };
  }

  if (part?.runnable && !part.done) {
    return {
      ...base,
      kind: "build",
      label: "Build and play",
      icon: "build",
      hint: "Makes the game's code that is still in assembly from your disc and compiles it on this device (nothing is downloaded), reads its levels, then starts it. A few minutes, the first time only.",
      primary: true,
      status: "Needs building",
      tone: "warn",
    };
  }

  // The levels are ready when the game itself has read every one of them (the check's stamp),
  // not when their folder is there: an export cut short was a black world behind the HUD.
  if (play.done && levelsNeeded(levels, check)) {
    const read = !!levels?.done;

    return {
      ...base,
      kind: "levels",
      label: read ? "Check and play" : "Get levels and play",
      icon: "disc",
      hint: read
        ? "Makes sure every level was read from your disc whole (reading them again if not), then starts the game. A few seconds."
        : "Reads the levels from your disc so the game can draw them, then starts the game. About half a minute and 1 GB, once.",
      primary: true,
      status: "Needs its levels",
      tone: "warn",
    };
  }

  if (build?.runnable && !play.done) {
    return {
      ...base,
      kind: "build",
      label: "Build and play",
      icon: "build",
      hint: "Makes the game for this computer from OpenRAC's code and your disc, reads its levels from your disc, then starts it. A few minutes, the first time only.",
      primary: true,
      status: "Needs building",
      tone: "warn",
    };
  }

  // The game is set up, and what is next reads the disc image, which is not where it was.
  const discGone = [files, levels].some(
    (a) => a && !a.done && !a.runnable && a.blockers.some((b) => b.includes("disc image")),
  );

  if (discGone && game.install?.extracted) {
    return {
      ...base,
      kind: "find-disc",
      label: "Find disc image",
      icon: "disc",
      hint: "The next step reads your disc image, and it is not where it was. Choose where it is now.",
      primary: true,
      status: "Disc image not found",
      tone: "warn",
    };
  }

  if (!isBuilt(game, v) && rebuildSteps(v)) {
    return {
      ...base,
      kind: "rebuild",
      label: "Rebuild",
      icon: "build",
      hint: "Makes the game again from the start, so it can be played. Your saves are kept.",
      primary: true,
      status: "Needs rebuilding",
      tone: "warn",
    };
  }

  // Not "update the launcher": a newer one may not have it either, and players reported that as a bug.
  if (missingProgram(v)) {
    return {
      ...base,
      kind: "blocked",
      label: "Not ready",
      icon: "play",
      hint: "This game is not ready on this device yet. This is on purpose, not a bug, so there is no need to report it.",
      disabled: true,
      status: "Not ready",
      tone: "warn",
    };
  }

  const needs = play.blockers.map((b) => b.replace(/^needs /, "")).join(", ");

  return {
    ...base,
    kind: "blocked",
    label: "Play",
    icon: "play",
    hint: needs ? `Not ready: it needs ${needs}.` : "Not ready yet.",
    disabled: true,
    status: "Not ready",
    tone: "warn",
  };
}

/** Something of the levels is still to do: reading them, or (where the version has it) the check. */
function levelsNeeded(levels: ActionView | null, check: ActionView | null): boolean {
  if (levels?.runnable && !levels.done) return true;

  return !!check && !check.done && (check.runnable || !!levels?.runnable);
}

const freshVersion = (v: VersionView) =>
  app.library?.games.flatMap((g) => g.versions).find((x) => x.key === v.key) ?? v;

/** The versions whose visibility could not be added: not tried again until the launcher starts again. */
// Not shown, so not reactive.
// eslint-disable-next-line svelte/prefer-svelte-reactivity
const noVisibility = new Set<string>();

/**
 * Levels read before OpenRAC kept the game's record of what each spot can see get it added
 * (port-levels-visibility: a few seconds, once), so the game draws only what can be seen. Playing
 * does not need it: when it fails the game draws everything in view, as before.
 */
async function addVisibility(v: VersionView): Promise<void> {
  const add = action(freshVersion(v), "port-levels-visibility");

  if (!add?.runnable || add.done || noVisibility.has(v.key)) return;
  if (!(await runChain({ kind: "version", key: v.key }, [add]))) noVisibility.add(v.key);
  await refresh();
}

/**
 * Everything playing still needs, in order: the game built for this computer if it is not built
 * yet, then the levels read and checked (prepareLevels). A game already built is not built again
 * here: only Rebuild now, in the update notice, or Rebuild the game, in the menu, does that. True
 * when the game can be played.
 */
export async function prepare(v: VersionView): Promise<boolean> {
  const scope = { kind: "version" as const, key: v.key };
  // The disc's files first: the game reads them, never the image (a set-up made before has none).
  const files = action(v, "disc-files");

  if (files?.runnable && !files.done) {
    if (!(await runChain(scope, [files]))) return false;
    await refresh();
  }

  const build = action(freshVersion(v), "port-build");

  if (build?.runnable && !action(v, "play")?.done) {
    if (!(await runChain(scope, [build]))) return false;
    await refresh();
  }

  const part = action(freshVersion(v), "port-part");

  if (part?.runnable && !part.done) {
    if (!(await runChain(scope, [part]))) return false;
    await refresh();
  }

  const now = freshVersion(v);
  // Levels only when Play waits for them: a game that reads none starts as it is, and is not held
  // up by minutes of reading levels it does not draw. A game with no level check (Going
  // Commando's) waits for the export alone, so prepareLevels reads it and no more.
  const waits = !action(now, "play")?.runnable;

  if (
    waits &&
    levelsNeeded(action(now, "port-levels"), action(now, "port-levels-check")) &&
    !(await prepareLevels(now))
  ) {
    return false;
  }

  return !!action(freshVersion(v), "play")?.runnable;
}

/**
 * Reads the levels from the disc if that is still to do, then has the game check them. Levels that
 * are there but fail the check are read again, once, and checked again: a player is not left
 * with a button that fails the same way each time.
 */
async function prepareLevels(v: VersionView): Promise<boolean> {
  const scope = { kind: "version" as const, key: v.key };
  const fresh = () => freshVersion(v);
  const levels = action(v, "port-levels");
  const check = action(v, "port-levels-check");

  if (!check) {
    const ok = !!levels && (await runChain(scope, [levels]));

    await refresh();

    return ok;
  }

  if (levels && !levels.done && !(await runChain(scope, [levels]))) return false;
  await refresh();
  await addVisibility(v);
  let again = action(fresh(), "port-levels-check");

  if (again && (await runChain(scope, [again]))) {
    await refresh();

    return true;
  }

  // The check named levels it cannot draw: read them all again, in the old ones' place.
  const reread = action(fresh(), "port-levels");

  if (!reread?.runnable) return false;
  // Levels read by an older version of OpenRAC fail the check too (a newer game reads a newer format).
  toast(
    "Your levels need reading again (an older version read them, or some are incomplete). Reading them from your disc…",
  );
  if (!(await runChain(scope, [reread]))) return false;
  await refresh();
  again = action(fresh(), "port-levels-check");
  const ok = !!again && (await runChain(scope, [again]));

  await refresh();
  // It takes the place of the check's own failure toast: one message, not two.
  if (!ok)
    toast(
      "The levels still cannot be drawn: see Activity for which, and why.",
      "error",
      undefined,
      undefined,
      {
        key: failedKey("port-levels-check", v.key),
      },
    );

  return ok;
}

/** Does what the main button says. */
/** The versions whose main button has been pressed and whose request is still going (getting the
 *  game ready, then starting it): a second press waits on nothing and starts nothing. */
// Not shown, so not reactive.
// eslint-disable-next-line svelte/prefer-svelte-reactivity
const acting = new Set<string>();

/** Before an online game: the player signs in, or stays a guest. False to not start. */
export async function readyOnline(): Promise<boolean> {
  try {
    const view = await api.playerAccount({ action: "state" });

    return await beforeOnline(view.state);
  } catch (e) {
    toast(errorText(e), "error");

    return false;
  }
}

/** Does what the state's button says. `online`: Play online; "ready" when readyOnline() said yes. */
export async function playerAct(
  v: VersionView,
  state: PlayerState,
  online: boolean | "ready" = false,
): Promise<void> {
  if (state.job) {
    await cancel(state.job);

    return;
  }

  if (acting.has(v.key)) return;
  acting.add(v.key);

  try {
    if (online === true && !(await readyOnline())) return;
    await act(v, state, !!online);
  } finally {
    acting.delete(v.key);
  }
}

async function act(v: VersionView, state: PlayerState, online: boolean): Promise<void> {
  if (state.kind === "return") {
    await gameWindow(false);

    return;
  }

  if (state.kind === "set-up") {
    await setUp(v.game, v.title, foundDisc(v.game)?.path);

    return;
  }

  if (state.kind === "build" || state.kind === "levels") {
    // One press gets the game ready (the build, then its levels) and starts it. A game that warns
    // before it starts (actions.json `warning`) asks first, before minutes of building.
    const scope = { kind: "version" as const, key: v.key };
    const start = action(v, "play");

    if (start && !(await acceptWarning(scope, start, true))) return;

    try {
      if (await prepare(v)) await play(v, online);
    } finally {
      forgetWarning(scope, "play");
    }

    return;
  }

  if (state.kind === "find-disc") {
    await findDiscImage(v.game, v.title);

    return;
  }

  if (state.kind === "rebuild") {
    await rebuild(v);

    return;
  }

  if (state.kind !== "play") return;
  await addVisibility(v);
  await play(v, online);
}

/** Rebuilds the version (rebuildSteps), on demand or when it is not built. True when every step ran. */
export async function rebuild(v: VersionView): Promise<boolean> {
  const steps = rebuildSteps(v);

  if (!steps) return false;
  const ok = await runChain({ kind: "version", key: v.key }, steps);

  await refresh();

  return ok;
}

/** Starts the version, its disc spinning meanwhile on Android (showLaunch). With the Mods switch under
 *  Play on (config.playWithMods), the mods the Mods tab switched on come too: the packed levels
 *  and the packs that are on are put together first (overrides-stack), then the game starts with
 *  them and its gameplay mods (play-edited). A version without those actions plays as it is, its
 *  gameplay mods following the switch (actions.rs). */
async function play(v: VersionView, online: boolean): Promise<void> {
  const fresh = freshVersion(v);
  const start = action(fresh, "play");

  if (!start?.runnable) return;

  // Keep the saved switch for ordinary Play. Online skips updates and edited level stacks.
  if (online) {
    if (app.config?.playWithMods) toast("Online play turns mods off for this session");
    showLaunch(v.game, v.title);
    await run({ kind: "version", key: v.key }, start, { option: "online" });

    return;
  }

  // Mods load: they are brought up to date first (lib/modAutoUpdate), never holding Play long.
  if (app.config?.playWithMods) {
    await beforePlay(v.key);
  }

  showLaunch(v.game, v.title);
  const modded = app.config?.playWithMods ? action(fresh, "play-edited") : undefined;

  if (modded?.runnable) {
    const stack = action(fresh, "overrides-stack");

    await runChain({ kind: "version", key: v.key }, stack ? [stack, modded] : [modded]);

    return;
  }

  await run({ kind: "version", key: v.key }, start);
}

/** Whether a version has a port to play (its Play is not only planned). */
export function hasPort(v: VersionView | null): boolean {
  return v?.actions.some((a) => a.id === "play" && a.state !== "planned") ?? false;
}

/** What Play warns of before it starts (actions.json `warning`), on this platform; null for none. */
export function playWarning(v: VersionView | null): string | null {
  return v?.actions.find((a) => a.id === "play" && a.thisPlatform)?.warning ?? null;
}

/** Whether the next step can be taken from beside a disc: on Android the game's page has no
 *  button for it, so every step shows there, a game not playable yet's set-up too. */
export function offersStep(next: PlayerState | null): boolean {
  return !!next && !next.disabled && next.kind !== "installing";
}
