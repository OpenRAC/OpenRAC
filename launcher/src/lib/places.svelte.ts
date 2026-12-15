// Where a game goes: the "Install to" choice (InstallPlaceDialog.svelte). The places are the install
// folder, other drives and SD cards (core places.rs). The desktop always asks (any folder can be
// chosen, and the player sees where the game goes); Android asks only when an SD card is in.
import { api, type InstallPlace, onAndroid } from "./api";

export interface PlaceAsk {
  /** The dialog's title: "Install Going Commando to", "Move Going Commando to". */
  title: string;
  /** The button: "Install", "Move". */
  action: string;
  places: InstallPlace[];
  /** The picked place's path. */
  chosen: string;
  /** The game's id, for where exactly it goes; none when several games go there. */
  game: string | null;
}

/** The open "Install to" dialog, or null. */
export const placeAsk = $state<{ current: PlaceAsk | null }>({ current: null });

let answer: ((path: string | null) => void) | null = null;

/** Free space as the dialog shows it: "182 GB free". */
export function freeText(free: number | null): string {
  if (free === null) return "";
  const gb = free / 2 ** 30;

  return gb >= 10 ? `${Math.round(gb)} GB free` : `${gb.toFixed(1)} GB free`;
}

/**
 * Asks where a game goes. LAST: the place picked last time, offered first. NOT: the place the game
 * is in now (a move), left out. GAME: the game's id, to show its folder. Resolves to the place's
 * path; null when the player cancelled. On Android with one place, resolves to it without asking.
 */
export async function askPlace(
  title: string,
  action: string,
  last: string | null,
  not?: string,
  game?: string,
): Promise<string | null> {
  const all = await api.installPlaces();
  const places = all.filter((p) => p.path !== not);

  const first = places[0];

  // Android has nowhere else to go; the desktop can still choose a folder.
  if (!first && onAndroid) return null;
  if (first && places.length === 1 && !not && onAndroid) return first.path;
  const chosen =
    places.find((p) => p.path === last)?.path ??
    places.find((p) => p.default)?.path ??
    first?.path ??
    "";

  answer?.(null);

  return new Promise((resolve) => {
    answer = resolve;
    placeAsk.current = { title, action, places, chosen, game: game ?? null };
  });
}

/** The folder a game goes in at PLACE (core places.rs game_dir): `<place>/active/<game>`, in the
 *  place's own separator; `<place>/active` when GAME is not known yet. */
export function destination(place: string, game: string | null): string {
  const sep = place.includes("\\") ? "\\" : "/";
  const base = place.replace(/[\\/]+$/, "");

  return [base, "active", ...(game ? [game] : [])].join(sep);
}

/** Space a game needs, about: the biggest disc image with its levels and files (rac1 NTSC). */
export const NEEDS_BYTES = 8 * 2 ** 30;

/** The dialog closes: PATH picked, or null when cancelled. */
export function answerPlace(path: string | null) {
  placeAsk.current = null;
  const done = answer;

  answer = null;
  done?.(path);
}
