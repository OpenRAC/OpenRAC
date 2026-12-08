// A game's differences from the original (core/src/differences.rs), grouped as its page shows
// them: the game fixes first, by what they are about (some switch back, some are always on), then
// the guards, then the PC's own differences.
import type { DifferenceView, FixGroup } from "./api";

export interface DifferenceGroup {
  /** A fix group (`widescreen`), `guard` or `port`. */
  id: FixGroup | "guard" | "port";
  title: string;
  /** One line under the group's title. */
  about: string;
  /** Game fixes: their switches lock while the game runs. */
  fixes: boolean;
  entries: DifferenceView[];
}

const GROUPS: Omit<DifferenceGroup, "entries">[] = [
  {
    id: "widescreen",
    title: "Widescreen fixes",
    about: "What a picture wider than 4:3 would lose at its sides. At 4:3 they change nothing.",
    fixes: true,
  },
  {
    id: "hud",
    title: "HUD and menu fixes",
    about: "What the HUD and the menus show, and how.",
    fixes: true,
  },
  {
    id: "gameplay",
    title: "Gameplay fixes",
    about: "Bugs and soft locks in how the game plays.",
    fixes: true,
  },
  {
    id: "limits",
    title: "Engine limits",
    about: "More room than a PlayStation 2 has, for busy effects and mods.",
    fixes: true,
  },
  {
    id: "guard",
    title: "Kept from crashing",
    about:
      "Where a PlayStation 2 carried on unnoticed but a PC would crash. Always on: off would only bring the crash back.",
    fixes: false,
  },
  {
    id: "port",
    title: "Playing on a PC",
    about: "What comes with the game being a PC program.",
    fixes: false,
  },
];

/** The entries in their groups, in that order; a group with none is left out. */
export function groupDifferences(entries: DifferenceView[]): DifferenceGroup[] {
  // A fix, switched or always on, is listed in its group; the others by their kind.
  const groupOf = (e: DifferenceView): DifferenceGroup["id"] | null =>
    e.kind === "fix" || e.kind === "always" ? e.group : e.kind;

  return GROUPS.map((g) => ({
    ...g,
    entries: entries.filter((e) => groupOf(e) === g.id),
  })).filter((g) => g.entries.length > 0);
}

/** A folded group in a line: "6 fixes, all on", "2 of 3 fixes on", "1 always on", "4 changes". */
export function groupSummary(group: DifferenceGroup): string {
  const plural = (n: number, one: string, many: string) => `${n} ${n === 1 ? one : many}`;

  if (!group.fixes) return plural(group.entries.length, "change", "changes");

  const switched = group.entries.filter((e) => e.kind === "fix");
  const off = switched.filter((e) => e.on === false).length;
  const always = group.entries.length - switched.length;
  const parts: string[] = [];

  if (switched.length) {
    const fixes = plural(switched.length, "fix", "fixes");

    parts.push(
      off
        ? `${switched.length - off} of ${fixes} on`
        : switched.length === 1
          ? `${fixes}, on`
          : `${fixes}, all on`,
    );
  }

  if (always) parts.push(`${always} always on`);

  return parts.join(" · ");
}

/** The folded list in a line (Android's game page): "3 game fixes on · 7 more changes", with how
 *  many of the fixes are off when some are. */
export function differencesSummary(entries: DifferenceView[]): string {
  const fixes = entries.filter((e) => e.kind === "fix");
  const off = fixes.filter((e) => e.on === false).length;
  const others = entries.length - fixes.length;
  const parts: string[] = [];

  if (fixes.length) {
    const noun = fixes.length === 1 ? "game fix" : "game fixes";

    parts.push(
      off ? `${fixes.length - off} of ${fixes.length} ${noun} on` : `${fixes.length} ${noun} on`,
    );
  }

  if (others)
    parts.push(`${others} ${fixes.length ? "more " : ""}${others === 1 ? "change" : "changes"}`);

  return parts.join(" · ");
}

/** A version key's two halves: `rac1/pal` -> [`rac1`, `pal`]. */
export function splitVersion(key: string): [string, string] {
  const at = key.indexOf("/");

  return at < 0 ? [key, ""] : [key.slice(0, at), key.slice(at + 1)];
}
