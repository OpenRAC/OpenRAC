<script lang="ts">
  // What an update changes, commit by commit, beside its words (UpdateScreen.svelte). The list
  // scrolls slowly by itself, like credits, and starts again after its end. A player who scrolls
  // has it to themselves until they have left it alone for a while.
  //
  // By itself it moves as one animation of a transform, which the compositor runs: no script and no
  // painting per frame, and smooth between two pixels, where a scroll would tick. When the player
  // takes it, the animation's place becomes the list's own scroll.
  import { reduced } from "$lib/motion";
  import type { Change } from "$lib/updates";

  let { list, all }: { list: Change[]; all: boolean } = $props();

  /** Its pace, in heights of its text a second. */
  const SPEED = 1.6;
  /** How long it takes to start and to stop, in ms. */
  const SOFT = 1500;
  /** How long it waits, in ms: before it starts, and after the player's last touch. */
  const FIRST = 2500;
  const TOUCHED = 5000;
  /** Its end: it stays there, then fades out, and in again at the top. */
  const END = 3000;
  const FADE = 450;

  function scrollItself(list: HTMLElement) {
    if (reduced) return;
    const rows = list.firstElementChild as HTMLElement;
    let running: Animation | null = null;
    let fading: Animation | null = null;
    let timer = 0;
    let held = false;

    const wait = (ms: number) => {
      clearTimeout(timer);
      timer = window.setTimeout(roll, ms);
    };

    /** Its place as the list's own scroll. */
    function stop() {
      fading?.cancel();
      fading = null;
      if (!running) return;
      const at = -new DOMMatrix(getComputedStyle(rows).transform).m42;

      running.cancel();
      running = null;
      list.scrollTop += at;
    }

    function touched() {
      stop();
      wait(TOUCHED);
    }

    function roll() {
      // Focused by the controller or the keyboard, it is theirs until the focus goes on.
      if (held || list.matches(":focus-visible")) {
        wait(TOUCHED);

        return;
      }

      const way = list.scrollHeight - list.clientHeight - list.scrollTop;
      const speed = (SPEED * parseFloat(getComputedStyle(list).fontSize)) / 1000;

      if (way > 1) {
        // It covers half as much while it starts and stops: the curves are parabolas.
        const soft = Math.min(SOFT, way / speed);
        const near = (speed * soft) / 2;
        const time = way / speed + soft;
        const at = (y: number) => `translateY(${-y}px)`;

        running = rows.animate(
          [
            { transform: at(0), easing: "cubic-bezier(0.33, 0, 0.67, 0.33)" },
            { transform: at(near), offset: soft / time },
            {
              transform: at(way - near),
              offset: 1 - soft / time,
              easing: "cubic-bezier(0.33, 0.67, 0.67, 1)",
            },
            { transform: at(way) },
          ],
          { duration: time, fill: "forwards" },
        );
        running.onfinish = again;
      } else if (list.scrollTop > 0) again();
    }

    function again() {
      clearTimeout(timer);
      timer = window.setTimeout(() => {
        fading = list.animate({ opacity: 0 }, { duration: FADE, fill: "forwards" });

        fading.onfinish = () => {
          running?.cancel();
          running = null;
          list.scrollTop = 0;
          fading?.cancel();
          fading = null;
          list.animate({ opacity: [0, 1] }, FADE);
          wait(FIRST);
        };
      }, END);
    }

    const hold = () => {
      held = true;
      touched();
    };
    const release = () => {
      if (held) wait(TOUCHED);
      held = false;
    };
    // Also a scroll that goes on after the finger, or the controller's.
    const scrolled = () => {
      if (!running && list.scrollTop > 0) wait(TOUCHED);
    };
    const resized = new ResizeObserver(() => {
      stop();
      wait(FIRST);
    });
    const off = new AbortController();
    const passive = { passive: true, signal: off.signal };

    resized.observe(list);
    list.addEventListener("wheel", touched, passive);
    list.addEventListener("touchstart", hold, passive);
    list.addEventListener("focus", touched, passive);
    list.addEventListener("scroll", scrolled, passive);
    window.addEventListener("touchend", release, passive);
    window.addEventListener("touchcancel", release, passive);

    return () => {
      clearTimeout(timer);
      running?.cancel();
      fading?.cancel();
      resized.disconnect();
      off.abort();
    };
  }
</script>

<h3>{all ? (list.length === 1 ? "1 change" : `${list.length} changes`) : "Latest changes"}</h3>
<!-- In the tab order, so the controller and the keyboard can scroll it. -->
<!-- svelte-ignore a11y_no_noninteractive_tabindex -->
<div class="list" role="region" aria-label="Changes" tabindex="0" {@attach scrollItself}>
  <ul>
    {#each list as change, i (i)}
      <li>
        <p class="about"><span>{change.about}</span><span>{change.hash}</span></p>
        <p>{change.text}</p>
      </li>
    {/each}
  </ul>
</div>

<style>
  h3 {
    flex: none;
    margin: 0;
    font-size: var(--label);
    font-weight: 600;
    letter-spacing: 0.1em;
    text-transform: uppercase;
    color: var(--soft);
  }

  .list {
    flex: 0 1 auto;
    min-height: 0;
    overflow: hidden auto;
    overscroll-behavior: contain;
    scrollbar-width: none;
    border-radius: var(--radius-sm);
    font-size: var(--small);
    line-height: 1.45;
    /* The rows come and go softly at both ends. */
    --soft-end: calc(26 * var(--u));
    mask-image: linear-gradient(
      transparent,
      black var(--soft-end),
      black calc(100% - var(--soft-end)),
      transparent
    );
  }

  ul {
    display: grid;
    grid-template-columns: minmax(0, 1fr);
    gap: calc(14 * var(--u));
    margin: 0;
    padding: calc(16 * var(--u)) 0 calc(28 * var(--u));
    list-style: none;
    will-change: transform;
  }

  p {
    margin: 0;
    overflow-wrap: anywhere;
    color: var(--text);
  }

  .about {
    display: flex;
    justify-content: space-between;
    gap: 12px;
    font-size: var(--label);
    font-variant-numeric: tabular-nums;
    white-space: nowrap;
    color: var(--dim);
  }

  .about span:first-child {
    overflow: hidden;
    text-overflow: ellipsis;
  }
</style>
