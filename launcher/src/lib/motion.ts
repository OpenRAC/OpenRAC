// The launcher's motion: short, eased, and only on what changed (a game opened, a view switched,
// something unfolded), moving with transform and opacity alone so it stays smooth. Svelte's
// transitions run outside CSS, so app.css's reduced-motion rule cannot reach them: with the
// system's "reduce motion" on, every duration here is 0.
import { tick } from "svelte";
import { cubicOut } from "svelte/easing";
import type { FlyParams, SlideParams } from "svelte/transition";

/** The player asked their system for less motion. */
export const reduced =
  typeof matchMedia === "function" && matchMedia("(prefers-reduced-motion: reduce)").matches;

/** Whether a page, or the game on it, gives way to the next in one slide (the browser's view
 *  transitions, app.css), rather than simply changing. Off for good once the app says its webview
 *  draws without accelerated compositing (stopSlides). */
export let slides =
  !reduced && typeof document !== "undefined" && "startViewTransition" in document;

/** No more page slides: WebKitGTK without its accelerated compositing mode (a Steam Deck, where the
 *  launcher turns it off) crashed in a view transition whenever a page was opened. */
export function stopSlides(): void {
  slides = false;
  if (typeof document !== "undefined") delete document.documentElement.dataset.motion;
}

/** Which way a slide goes: to a tab further along the bar (or down the rail on Android) or back,
 *  or to a game further down the game list or up it. */
type Way = "forward" | "back" | "down" | "up";

/** The slide under way, if any. */
let sliding: ViewTransition | null = null;

// While a slide runs, the browser shows pictures of the pages and sends every press to the root
// element, not to what is under the pointer: a tab pressed then was lost. Such a press ends the
// slide where it was going and is passed on to what it was meant for.
if (slides) {
  document.addEventListener(
    "click",
    (e) => {
      const transition = sliding;

      if (!transition || e.target !== document.documentElement) return;
      e.stopPropagation();
      const { clientX: x, clientY: y } = e;

      transition.skipTransition();
      void transition.finished.finally(() => {
        const target = document
          .elementFromPoint(x, y)
          ?.closest<HTMLElement>("button, a, [role='button']");

        target?.click();
      });
    },
    true,
  );
}

/** How long a slide waits for the code of the page coming in, with the window standing still. */
const CODE_WAIT_MS = 1000;

/** How long a slide waits for what the page coming in reads as it opens (holdSlide). */
const READ_WAIT_MS = 300;

/** What the page coming in is still reading, held by holdSlide while its slide starts. */
let reads: Promise<unknown>[] = [];

/** Lets the slide under way wait, briefly, for READ: a list the page reads as it opens. The browser
 *  takes its picture of the page then, so the list comes in with the page instead of popping in
 *  after it. Outside a slide it does nothing. */
export function holdSlide(read: Promise<unknown>): void {
  if (sliding) reads.push(read.catch(() => undefined));
}

/** Makes CHANGE (a page or a game opened) as one slide, going WAY; at once where slides are off.
 *  A change while a slide is still under way goes into that slide's page as it is: a second slide
 *  would cut the first short and start again from a picture of the page it was leaving, which
 *  showed as the page jumping back and forth. CODE is the page's code, if it is still being
 *  fetched: the browser takes its picture of the next page when the change is done, and a list not
 *  there yet (SideFrame) would arrive with the page rather than stay put or fade in place. */
export function slide(change: () => void, way: Way, code?: Promise<unknown>) {
  if (!slides || sliding) {
    change();

    return;
  }

  const root = document.documentElement;

  root.dataset.nav = way;
  // Before the browser takes its picture of the page leaving: what draws with WebGL (Games' wave)
  // puts a still copy in its place, as Android's WebView leaves WebGL out of the pictures.
  root.dataset.sliding = "";
  document.dispatchEvent(new Event("slidestart"));
  const transition = document.startViewTransition(async () => {
    if (code)
      await Promise.race([
        code.catch(() => undefined),
        new Promise((done) => setTimeout(done, CODE_WAIT_MS)),
      ]);
    reads = [];
    change();
    await tick();
    const held = reads;

    reads = [];
    if (held.length)
      await Promise.race([
        Promise.all(held),
        new Promise((done) => setTimeout(done, READ_WAIT_MS)),
      ]);
    await tick();
    await pictures();
  });

  sliding = transition;
  void transition.finished.finally(() => {
    if (sliding !== transition) return;
    sliding = null;
    delete root.dataset.sliding;
  });
}

/** Waits, briefly, for the pictures of the page coming in: the slide shows the page as it is when
 *  this settles, and a picture still loading would pop in after the page had slid in without it. */
function pictures(): Promise<void> {
  const pending = [...document.querySelectorAll("main img")].filter(
    (img): img is HTMLImageElement => img instanceof HTMLImageElement && !img.complete,
  );

  if (!pending.length) return Promise.resolve();
  // Loaded, not decoded: decode() does not finish while the slide holds the page's drawing, so on
  // Android (where the app's pictures are fetched again on each visit) every Games visit waited the
  // whole 120 ms. A loaded picture is decoded as the slide draws it.
  const loaded = Promise.all(
    pending.map(
      (img) =>
        new Promise<void>((done) => {
          const settle = () => {
            done();
          };

          img.addEventListener("load", settle, { once: true });
          img.addEventListener("error", settle, { once: true });
        }),
    ),
  );

  return Promise.race([loaded, new Promise((done) => setTimeout(done, 120))]).then(() => undefined);
}

/** What comes into view: up from 10 px below, fading in; DELAY staggers what follows. */
export function enter(delay = 0): FlyParams {
  return {
    y: 10,
    opacity: 0,
    duration: reduced ? 0 : 260,
    delay: reduced ? 0 : delay,
    easing: cubicOut,
  };
}

/** What comes in with its page, staggered as enter(). Where the page itself slides in, its parts
 *  come with it rather than popping in one by one after it. */
export function arrive(delay = 0): FlyParams {
  return slides ? { duration: 0 } : enter(delay);
}

/** A tab's panel inside a page (Settings, Mods), or a page inside one (Keyboard and mouse): in
 *  from the side it lies on, fading in. WAY is 1 for a tab further along (from the right), -1 for
 *  one before it. */
export function tabIn(way: 1 | -1): FlyParams {
  return { x: 24 * way, opacity: 0, duration: reduced ? 0 : 240, easing: cubicOut };
}

/** What unfolds and folds away. */
export const fold: SlideParams = { duration: reduced ? 0 : 180, easing: cubicOut };
