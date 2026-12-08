import { describe, expect, it } from "vitest";

import rac1 from "../../../port/game/rac1/differences.json";
import rac2 from "../../../port/game/rac2/differences.json";
import rac3 from "../../../port/game/rac3/differences.json";
import type { DifferenceView, FixGroup } from "./api";
import { differencesSummary, groupDifferences, groupSummary, splitVersion } from "./differences";

const entry = (
  id: string,
  kind: DifferenceView["kind"],
  on: boolean | null = null,
  group: FixGroup = "widescreen",
): DifferenceView => ({
  id,
  kind,
  group: kind === "fix" || kind === "always" ? group : null,
  name: id,
  original: "o",
  port: "p",
  refs: [],
  setting: kind === "fix" ? { key: `fix_${id}`, default: true } : null,
  on,
});

describe("groupDifferences", () => {
  it("puts the fixes first, then the guards, then the PC's own, and leaves empty groups out", () => {
    const groups = groupDifferences([
      entry("p", "port"),
      entry("f", "fix", true),
      entry("q", "port"),
    ]);

    expect(groups.map((g) => g.id)).toEqual(["widescreen", "port"]);
    expect(groups[1]?.entries.map((e) => e.id)).toEqual(["p", "q"]);
  });

  it("lists the fixes by what they are about, in a fixed order", () => {
    const groups = groupDifferences([
      entry("m", "fix", true, "gameplay"),
      entry("g", "guard"),
      entry("w", "fix", true, "widescreen"),
      entry("l", "fix", true, "limits"),
      entry("h", "fix", false, "hud"),
    ]);

    expect(groups.map((g) => g.id)).toEqual(["widescreen", "hud", "gameplay", "limits", "guard"]);
    expect(groups.map((g) => g.fixes)).toEqual([true, true, true, true, false]);
  });
});

describe("a fix that is always on", () => {
  it("is listed in its group with the fixes that switch, in the list's order", () => {
    const groups = groupDifferences([
      entry("s", "always", null, "gameplay"),
      entry("f", "fix", true, "gameplay"),
      entry("p", "port"),
    ]);

    expect(groups.map((g) => g.id)).toEqual(["gameplay", "port"]);
    expect(groups[0]?.entries.map((e) => e.id)).toEqual(["s", "f"]);
  });
});

describe("groupSummary", () => {
  it("says in a line what a closed group holds", () => {
    const groups = groupDifferences([
      entry("a", "fix", true),
      entry("b", "fix", true),
      entry("c", "fix", true, "gameplay"),
      entry("d", "fix", false, "gameplay"),
      entry("e", "always", null, "gameplay"),
      entry("p", "port"),
    ]);

    expect(groups.map(groupSummary)).toEqual([
      "2 fixes, all on",
      "1 of 2 fixes on · 1 always on",
      "1 change",
    ]);
  });
});

describe("differencesSummary", () => {
  it("counts the fixes that are on, and the rest", () => {
    const fixes = [entry("a", "fix", true), entry("b", "fix", true), entry("c", "fix", false)];

    expect(differencesSummary([...fixes, entry("g", "guard"), entry("p", "port")])).toBe(
      "2 of 3 game fixes on · 2 more changes",
    );
    expect(differencesSummary([entry("a", "fix", true)])).toBe("1 game fix on");
    expect(differencesSummary([entry("a", "fix", null), entry("p", "port")])).toBe(
      "1 game fix on · 1 more change",
    );
    expect(differencesSummary([entry("p", "port"), entry("q", "port")])).toBe("2 changes");
    expect(differencesSummary([])).toBe("");
  });
});

describe("rac1's list", () => {
  it("has each kind, and a setting for every fix and only for them", () => {
    const kinds = new Set(rac1.differences.map((d) => d.kind));

    expect([...kinds].sort()).toEqual(["fix", "guard", "port"]);

    for (const d of rac1.differences) {
      expect("setting" in d, d.id).toBe(d.kind === "fix");
    }
  });
});

describe("every game's list", () => {
  it("puts every fix in a group, and every wide-screen fix in the widescreen group", () => {
    for (const list of [rac1, rac2, rac3]) {
      for (const d of list.differences) {
        const fix = d.kind === "fix" || d.kind === "always";
        const group = "group" in d ? d.group : undefined;

        expect(group !== undefined, `${list.game} ${d.id}`).toBe(fix);
        if (fix && d.id.startsWith("wide-"))
          expect(group, `${list.game} ${d.id}`).toBe("widescreen");
      }
    }
  });
});

describe("splitVersion", () => {
  it("splits a version key", () => {
    expect(splitVersion("rac1/pal")).toEqual(["rac1", "pal"]);
    expect(splitVersion("rac1")).toEqual(["rac1", ""]);
  });
});
