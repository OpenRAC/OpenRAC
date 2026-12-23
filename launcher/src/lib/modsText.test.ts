import { describe, expect, it } from "vitest";

import type { ModError } from "./api";
import {
  ADD,
  added,
  appliedText,
  ASSETS,
  COMPATIBLE_LABEL,
  crashModsLine,
  EDITOR,
  failureText,
  installedFrom,
  KIND_LABEL,
  type Label,
  MOD_PAGE,
  PACKS,
  PAGE,
  PANEL,
  rangeText,
  SAVE,
  SETTING,
  sharesWith,
  STATE_LABEL,
  updatedAll,
  updatesFound,
  whyText,
  WITH_MODS,
} from "./modsText";

describe("the label maps", () => {
  it("give every state, kind and compatibility a few words and a tone of the palette", () => {
    const tones = new Set(["ok", "off", "warn", "err"]);
    const labels: Label[] = [
      ...Object.values(STATE_LABEL),
      ...Object.values(KIND_LABEL),
      ...Object.values(COMPATIBLE_LABEL),
    ];

    for (const label of labels) {
      expect(label.text.length).toBeGreaterThan(0);
      expect(label.text.length).toBeLessThanOrEqual(30);
      expect(tones.has(label.tone)).toBe(true);
    }
  });

  it("keep the words players already see", () => {
    expect(STATE_LABEL.on).toEqual({ text: "On", tone: "ok" });
    expect(STATE_LABEL.purist.text).toBe("Mods off at Play");
    expect(STATE_LABEL.refused).toEqual({ text: "Cannot load", tone: "err" });
    expect(KIND_LABEL.native.tone).toBe("warn");
    expect(KIND_LABEL.script.text).toBe("Sandboxed script");
    expect(COMPATIBLE_LABEL.no.text).toBe("Cannot be installed");
  });
});

describe("why a mod could not be installed", () => {
  const fail = (kind: ModError["kind"], detail = "x (os error 5)") =>
    failureText({ kind, modId: "m", detail, action: null });

  it("shows a sentence for the player as it is", () => {
    const why = "This mod has no Android version. It is made for: Linux, Windows.";

    expect(fail("userFixable", why)).toEqual({ text: why, detail: null });
    expect(failureText("plain text")).toEqual({ text: "plain text", detail: null });
  });

  it("keeps a technical reason under Details", () => {
    for (const kind of ["badMod", "diskFull", "fileInUse", "noAccess", "bug"] as const) {
      expect(fail(kind).text).not.toContain("os error");
      expect(fail(kind).detail).toBe("x (os error 5)");
    }
  });

  it("names the missing platform", () => {
    expect(whyText("Seeker Fix", { kind: "notForPlatform", platform: "android-arm64" })).toBe(
      "Seeker Fix has no Android version yet.",
    );
  });

  it("says what was installed, and never that others are on when none is", () => {
    expect(appliedText(0, 1, "Seeker Fix")).toBe("Seeker Fix couldn't be installed.");
    expect(appliedText(2, 3, "Seeker Fix")).toBe(
      "Installed 2 of 3. Seeker Fix couldn't be installed.",
    );
  });
});

describe("the page's words", () => {
  it("stay short: a line each, the longer why in a tooltip", () => {
    for (const group of [
      ADD,
      ASSETS,
      EDITOR,
      PACKS,
      PAGE,
      PANEL,
      WITH_MODS,
      MOD_PAGE,
      SAVE,
      SETTING,
    ]) {
      for (const [key, text] of Object.entries(group)) {
        if (typeof text !== "string" || key.endsWith("Url") || key.endsWith("Title")) continue;
        expect(text.length, `${key}: ${text}`).toBeLessThanOrEqual(120);
      }
    }
  });
});

describe("the sentences", () => {
  it("count updates and name what was not checked", () => {
    expect(updatesFound(0, [])).toBe("Every mod from a link is up to date.");
    expect(updatedAll(2, 0)).toBe("Updated 2 mods; their settings are kept.");
    expect(updatedAll(1, 1)).toBe(
      "Updated 1 mod; their settings are kept. 1 could not be updated: open each for why.",
    );
    expect(PANEL.updateAll(3)).toBe("Update all (3)");
    expect(updatesFound(1, [])).toBe("1 update found.");
    expect(updatesFound(2, ["a: down"])).toBe("2 updates found. Not checked: a: down");
  });

  it("count what the mod list's look found too", () => {
    const none = { updated: 0, waiting: 0, held: 0 };

    expect(updatesFound(0, [], none)).toBe("Every mod is up to date.");
    expect(updatesFound(0, [], { ...none, waiting: 1 })).toBe("1 update is available below.");
    expect(updatesFound(1, [], { updated: 2, waiting: 0, held: 1 })).toBe(
      "Updated 2 mods; their settings are kept. 1 update waits: see below for why. 1 update found.",
    );
  });

  it("say what an install came to", () => {
    expect(installedFrom.on("Lock-strafe", "OpenRAC/openrac-mods")).toBe(
      "Installed Lock-strafe from OpenRAC/openrac-mods. It is on from the game's next start.",
    );
    expect(added.replaced("Lock-strafe", "1.1.0")).toBe(
      "Updated Lock-strafe to 1.1.0; its settings are kept.",
    );
    expect(added.packFailed("pack.zip", "")).toBe("pack.zip: it could not be added");
  });

  it("list shared mods and ranges", () => {
    expect(sharesWith([])).toBe("");
    expect(sharesWith(["A", "B", "C"])).toContain("A, B and C");
    expect(rangeText(50, 110)).toBe("50 to 110");
    expect(rangeText(undefined, 3)).toBe("up to 3");
    expect(crashModsLine(["lock-strafe"])).toMatch(/^Gameplay mods were on \(lock-strafe\)\./);
  });
});
