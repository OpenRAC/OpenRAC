// When the list beside Games, Mods and Develop shows only its discs (SideFrame.svelte): when the
// longest game name in the game page's band would no longer fit on its lines with the whole list
// beside it. The same for every game, so the list never changes as another game is picked, and the
// name never breaks inside a line.

/** The list's widths, whole and discs only (SideFrame.svelte). */
const WIDE = 248;
const NARROW = 76;

/** Where the last band measured put the change, kept for a start on another tab. */
const KEPT = "openrac.sideListBelow";

/** The window width under which the list shows only its discs: the last one measured, else 1000 px. */
let below = 1000;

export const sideList = $state({ narrow: false });

function follow() {
  sideList.narrow = window.innerWidth < below;
}

/** The band's name: NEEDED px for the widest line of any game's name, AVAIL px for the name now. */
export function fitName(needed: number, avail: number): void {
  const wide = sideList.narrow ? avail - (WIDE - NARROW) : avail;

  below = window.innerWidth - wide + needed;
  follow();

  try {
    localStorage.setItem(KEPT, String(Math.round(below)));
  } catch {
    // Storage off: measured again on the next game page.
  }
}

if (typeof window !== "undefined") {
  try {
    const kept = Number(localStorage.getItem(KEPT));

    if (kept > 0) below = kept;
  } catch {
    // Storage off: the default width stands until a game page measures.
  }

  follow();
  window.addEventListener("resize", follow);
}
