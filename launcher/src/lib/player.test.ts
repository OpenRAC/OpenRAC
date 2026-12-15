import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

import type { ActionView, GameView, VersionView } from "./api";
import { acceptWarning, extractorError, forgetWarning, jobs } from "./app.svelte";
import { isBuilt, isPlaying, playerState, rebuildSteps, updateStep } from "./player.svelte";
import type { Job } from "./queue";

const version = { key: "rac1/pal", game: "rac1" } as VersionView;

function job(actionId: string): Job {
  return {
    key: 1,
    scope: { kind: "version", key: "rac1/pal" },
    actionId,
    title: actionId,
    state: "running",
    id: 1,
    command: "cmd",
    lines: [],
    code: null,
    queuedAt: 0,
    startedAt: 0,
    endedAt: null,
    outputs: [],
    inputs: "",
  };
}

describe("isPlaying", () => {
  beforeEach(() => {
    jobs.list.length = 0;
  });

  it("is true while the game runs", () => {
    jobs.list.push(job("play"));
    expect(isPlaying(version)).toBe(true);
  });

  it("is true while the game with the player's mods runs: the same program, the same card", () => {
    jobs.list.push(job("play-edited"));
    expect(isPlaying(version)).toBe(true);
  });

  it("is false while another job of the version runs", () => {
    jobs.list.push(job("port-build"));
    expect(isPlaying(version)).toBe(false);
  });

  it("is false when the job has ended", () => {
    const ended = job("play-edited");

    ended.state = "succeeded";
    jobs.list.push(ended);
    expect(isPlaying(version)).toBe(false);
  });
});

/** An action of rac1/pal for this platform, ready to run unless told otherwise. */
function step(id: string, more: Partial<ActionView> = {}): ActionView {
  return {
    id,
    thisPlatform: true,
    runnable: true,
    done: false,
    missingArtifact: false,
    blockers: [],
    state: "unverified",
    ...more,
  } as ActionView;
}

function versionWith(actions: ActionView[]): VersionView {
  return { ...version, actions };
}

function gameOf(v: VersionView): GameView {
  const extracted = { version: v.key } as NonNullable<GameView["install"]>["extracted"];

  return {
    id: "rac1",
    versions: [v],
    install: { compiled: false, extracted, place: { place: null, missing: false } },
  } as unknown as GameView;
}

describe("rebuild", () => {
  beforeEach(() => {
    jobs.list.length = 0;
  });

  it("builds from scratch where the platform builds", () => {
    const v = versionWith([step("port-build"), step("port-rebuild"), step("port-levels")]);

    expect(rebuildSteps(v)?.map((a) => a.id)).toEqual(["port-rebuild"]);
  });

  it("reads and checks the levels again where nothing is built (Android)", () => {
    const v = versionWith([step("port-levels"), step("port-levels-check", { runnable: false })]);

    expect(rebuildSteps(v)?.map((a) => a.id)).toEqual(["port-levels", "port-levels-check"]);
  });

  it("is not offered when it cannot run", () => {
    expect(rebuildSteps(versionWith([step("port-build", { runnable: false })]))).toBeNull();
    expect(rebuildSteps(versionWith([step("port-levels", { thisPlatform: false })]))).toBeNull();
  });

  it("counts the game built once its program is there, levels or not", () => {
    const v = versionWith([step("play", { done: true, runnable: false })]);

    expect(isBuilt(gameOf(v), v)).toBe(true);
  });

  it("turns a Play that cannot start into Rebuild when the game is not built", () => {
    const blockers = ["needs a check of the levels (Check the levels)"];
    const v = versionWith([
      step("play", { runnable: false, blockers }),
      step("port-levels", { done: true }),
      step("port-levels-check", { done: true }),
    ]);
    const state = playerState(gameOf(v), v);

    expect(state.kind).toBe("rebuild");
    expect(state.label).toBe("Rebuild");
    expect(state.disabled).toBe(false);
  });
});

describe("a set-up made before the game read the disc's files", () => {
  beforeEach(() => {
    jobs.list.length = 0;
  });

  it("unpacks them first, from the image it kept, then gets the rest ready", () => {
    const blockers = ["needs the disc's files (Unpack the disc's files)"];
    const v = versionWith([
      step("disc-files"),
      step("play", { done: true, runnable: false, blockers }),
      step("port-levels", { done: true }),
      step("port-levels-check", { done: true }),
    ]);
    const state = playerState(gameOf(v), v);

    expect(state.kind).toBe("levels");
    expect(state.label).toBe("Unpack and play");
    expect(state.disabled).toBe(false);
  });

  it("is ready to play once they are there", () => {
    const v = versionWith([step("disc-files", { done: true }), step("play", { done: true })]);

    expect(playerState(gameOf(v), v).kind).toBe("play");
  });
});

describe("a game this launcher can neither find nor build", () => {
  beforeEach(() => {
    jobs.list.length = 0;
  });

  // Going Commando in launcher 1.0.0: the installer carried no program for it and no build step,
  // so Rebuild read the levels again, which left Play blocked, and offered Rebuild again, forever.
  const blockers = ["needs port/build/release/openrac-rac2-ntsc.exe, which an earlier step makes"];
  const v = versionWith([
    step("port-levels", { done: true }),
    step("play", { runnable: false, missingArtifact: true, blockers }),
  ]);

  it("is not offered a Rebuild that only reads the levels again", () => {
    expect(rebuildSteps(v)).toBeNull();
    const state = playerState(gameOf(v), v);

    expect(state.kind).toBe("blocked");
    expect(state.disabled).toBe(true);
    expect(state.status).toBe("Not ready");
    expect(state.label).toBe("Not ready");
    expect(state.hint).toContain("on purpose");
  });

  it("is offered its build once the launcher has one", () => {
    const buildable = versionWith([...v.actions, step("port-build")]);

    expect(rebuildSteps(buildable)?.map((a) => a.id)).toEqual(["port-build"]);
    expect(playerState(gameOf(buildable), buildable).kind).toBe("build");
  });
});

describe("extractorError", () => {
  it("is the reason of the extractor's last error line", () => {
    const lines = [
      { line: "disc.iso: 3 files on the disc, boot executable SCES_509.16" },
      {
        line: "error 4001: the image is not a version of this game that OpenRAC knows (SLUS_123.45)",
      },
    ];

    expect(extractorError(lines)).toBe(
      "The image is not a version of this game that OpenRAC knows (SLUS_123.45)",
    );
  });

  it("is nothing when the extractor named no error", () => {
    expect(extractorError([{ line: "Traceback (most recent call last):" }])).toBeUndefined();
  });
});

describe("acceptWarning", () => {
  const scope = { kind: "version" as const, key: "rac2/ntsc" };
  const play = step("play", { kind: "play", warning: "For development only." });
  let answer = true;
  const confirm = vi.fn(() => answer);

  beforeEach(() => {
    // The browser preview asks with the page's confirm() (api.ts, ask).
    vi.stubGlobal("window", { confirm });
    confirm.mockClear();
    answer = true;
    forgetWarning(scope, "play");
  });
  afterEach(() => vi.unstubAllGlobals());

  it("starts an action that warns of nothing without asking", async () => {
    expect(await acceptWarning(scope, step("play", { kind: "play", warning: null }))).toBe(true);
    expect(confirm).not.toHaveBeenCalled();
  });

  it("asks before an action with a warning, with its words, and stops on Cancel", async () => {
    answer = false;
    expect(await acceptWarning(scope, play)).toBe(false);
    expect(confirm).toHaveBeenCalledWith("For development only.");
    answer = true;
    expect(await acceptWarning(scope, play)).toBe(true);
  });

  it("asks once for a build and the start that follows it, and again next time", async () => {
    expect(await acceptWarning(scope, play, true)).toBe(true);
    expect(await acceptWarning(scope, play)).toBe(true);
    expect(confirm).toHaveBeenCalledTimes(1);
    expect(await acceptWarning(scope, play)).toBe(true);
    expect(confirm).toHaveBeenCalledTimes(2);
  });
});

describe("updateStep", () => {
  const both = [step("port-build"), step("port-rebuild")];

  it("rebuilds from scratch by default", () => {
    const got = updateStep(versionWith(both), false);

    expect(got).toMatchObject({ incremental: false, cleanBecause: null });
    expect(got?.action.id).toBe("port-rebuild");
  });

  it("builds incrementally with the Incremental builds setting", () => {
    const got = updateStep(versionWith(both), true);

    expect(got).toMatchObject({ incremental: true, cleanBecause: null });
    expect(got?.action.id).toBe("port-build");
  });

  it("still builds from scratch, and says why, when the build folder is unusable", () => {
    const v = { ...versionWith(both), portCleanReason: "it was built by another OpenRAC version" };
    const got = updateStep(v, true);

    expect(got?.action.id).toBe("port-rebuild");
    expect(got?.incremental).toBe(false);
    expect(got?.cleanBecause).toBe("it was built by another OpenRAC version");
    // Off, the reason is not needed: it is from scratch anyway.
    expect(updateStep(v, false)?.cleanBecause).toBeNull();
  });

  it("falls back to what can run", () => {
    expect(
      updateStep(
        versionWith([step("port-build"), step("port-rebuild", { runnable: false })]),
        false,
      ),
    ).toBeNull();
    expect(updateStep(versionWith([step("port-rebuild")]), true)?.action.id).toBe("port-rebuild");
    expect(updateStep(versionWith([]), true)).toBeNull();
  });
});
