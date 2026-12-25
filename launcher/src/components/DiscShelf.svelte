<script lang="ts">
  // Android's Games tab: a wheel of discs on the left (user decision, after Cartouche) and, beside
  // the one picked, its name, last save, Play, the "..." menu and the Mods switch (gameMenu.svelte.ts).
  // Up/down or a drag turns the wheel; A puts the disc into the console (DiscLaunch.svelte) and
  // plays; X turns the Mods switch, Y opens its page.
  import { backOut, cubicIn, cubicOut } from "svelte/easing";
  import { fly } from "svelte/transition";

  import type { GameView, SaveSlotInfo } from "$lib/api";
  import { api } from "$lib/api";
  import { app, dismissCrashes, openVersion, pickVersion } from "$lib/app.svelte";
  import { supports } from "$lib/capabilities";
  import { grouped, pct } from "$lib/format";
  import { gameMenu, setWithMods, startsPlay } from "$lib/gameMenu.svelte";
  import { regionLabel, titleLines } from "$lib/labels";
  import { keepRead, lastRead } from "$lib/lastRead";
  import { modUpdates } from "$lib/modUpdates.svelte";
  import { reduced } from "$lib/motion";
  import { news, type NewsItem } from "$lib/news";
  import {
    hasPort,
    offersStep,
    playerAct,
    playerState,
    playerVersion,
    playWarning,
    readyOnline,
  } from "$lib/player.svelte";
  import { readProgress, shortPhase } from "$lib/progress";
  import { when } from "$lib/reports";
  import { newestSave, savedSeconds } from "$lib/saves";
  import { shelfWave } from "$lib/shelfWave.svelte";
  import { ACCENTS, themeStyle } from "$lib/themes";

  import Disc from "./Disc.svelte";
  import DiscGarland from "./DiscGarland.svelte";
  import DiscLaunch from "./DiscLaunch.svelte";
  import Icon from "./Icon.svelte";
  import Menu from "./Menu.svelte";
  import ModsSwitch from "./ModsSwitch.svelte";
  import RegionChip from "./RegionChip.svelte";
  import RendererChip from "./RendererChip.svelte";
  import TexturesSwitch from "./TexturesSwitch.svelte";

  let { games }: { games: GameView[] } = $props();

  /** The game picked: the one picked last, else the first. */
  const at = $derived(
    Math.max(
      0,
      games.findIndex((g) => g.id === app.version?.split("/")[0]),
    ),
  );
  const game = $derived(games.at(at));
  const v = $derived(game ? playerVersion(game) : null);
  const next = $derived(game && v ? playerState(game, v) : null);
  const name = $derived(titleLines(game?.title ?? ""));
  const offers = $derived(offersStep(next));
  const playable = $derived(hasPort(v));
  const warning = $derived(playWarning(v));
  const crashed = $derived(game ? (app.crashes[game.id]?.recent ?? 0) > 0 : false);
  /** How far its code is rebuilt: said for a game not done yet. */
  const rebuilt = $derived(v?.progress && v.progress.percent < 100 ? v.progress.percent : null);
  const matched = $derived(
    app.config?.developer && game
      ? game.versions
          .map((o) => `${regionLabel(o.name)} ${o.progress ? pct(o.progress.percent) : "–"}`)
          .join(" · ")
      : "",
  );

  /** The game's "..." menu, as on its page. */
  const menu = $derived(game && v ? gameMenu(game, v, next) : []);

  /** The Mods switch (ModsSwitch), shown while Play would start the game. */
  const startsGame = $derived(startsPlay(next));

  /** Which way the wheel last turned: 1 down the list, -1 up; the words beside it follow. */
  let dir = $state(1);

  function pick(i: number) {
    const g = games.at(Math.min(games.length - 1, Math.max(0, i)));
    const gv = g ? playerVersion(g) : null;

    if (!gv || g?.id === game?.id) return;
    dir = i < at ? -1 : 1;
    pickVersion(gv.key);
  }

  /** The game's colour (palettes.json accents) for the shelf and its wave; the launcher's gold for
   *  a game without one. It changes slowly as the wheel turns (--glow is registered). */
  const glow = $derived(game ? ACCENTS[game.id]?.["--glow"] : undefined);

  // ---- the last save: where the player left off ----

  /** The newest save of each version read, by serial; a read that failed is tried again later. Kept
   *  from the tab's last visit (lastRead.ts): read anew each time, the line under the title and Play's
   *  "Continue" came in a moment after the shelf, mid-slide. */
  const saves = $state<Record<string, SaveSlotInfo | null>>(
    lastRead<Record<string, SaveSlotInfo | null>>("shelf-saves", {}),
  );
  const set = $derived(!!next && !["set-up", "installing", "other-disc"].includes(next.kind));
  $effect(() => {
    const serial = v?.serial;
    const changed = app.savesChanged;

    if (!serial || !set || !playable || changed < 0) return;
    api
      .inspectSaves(serial)
      .then((status) => {
        saves[serial] = newestSave(status.slots);
        keepRead("shelf-saves", $state.snapshot(saves));
      })
      .catch(() => undefined);
  });
  const last = $derived(v ? (saves[v.serial] ?? null) : null);
  const lastWhen = $derived.by(() => {
    const seconds = last ? savedSeconds(last) : null;

    return seconds ? when(seconds) : null;
  });
  const continues = $derived(next?.kind === "play" && !!last);

  // ---- what changed ----

  const TONE: Record<NewsItem["kind"], string> = {
    update: "var(--amber)",
    mods: "var(--ok)",
    crash: "var(--err)",
  };
  const changes = $derived(
    news({
      update: app.update,
      mods: Object.values(modUpdates.found),
      games: games.map((g) => ({
        id: g.id,
        title: g.title,
        version: playerVersion(g)?.key ?? null,
        crashes: app.crashes[g.id]?.recent ?? 0,
      })),
    }),
  );

  function follow(n: NewsItem) {
    if (n.kind === "update") app.showUpdateModal = true;
    else if (n.kind === "mods" && n.version) {
      pickVersion(n.version);
      app.page = "mods";
    } else if (n.version) openVersion(n.version);
  }

  // ---- the wheel ----

  /** How far a finger has dragged the wheel, in px, while it is down. */
  let drag = $state(0);
  let dragging = $state(false);
  let wheel = $state<HTMLElement | null>(null);
  /** The disc's size, read from the wheel (a CSS min of the screen's height). */
  let size = $state(400);
  $effect(() => {
    const el = wheel;

    if (!el) return;
    const read = () => (size = el.querySelector<HTMLElement>(".slot.on")?.offsetWidth ?? 400);

    read();
    const watch = new ResizeObserver(read);

    watch.observe(el);

    return () => {
      watch.disconnect();
    };
  });
  const step = $derived(size * 0.98);

  // Where the wheel stands, in discs (0 = the first game in the middle). It follows the game picked
  // on a spring moved frame by frame: a new turn asked mid-way keeps the wheel's speed and bends
  // its path, never a jump back to where a CSS transition would restart. 4 % past the mark.
  const STIFF = 77,
    DAMP = 12.7;
  let pos = $state(0);
  let speed = 0;
  let placed = false;
  let frame = 0;
  let then = 0;
  const goal = () => at - drag / step;

  function settle(now: number) {
    const dt = Math.min(1 / 30, (now - then) / 1000);

    then = now;
    const to = goal();

    speed += (-STIFF * (pos - to) - DAMP * speed) * dt;
    pos += speed * dt;

    if (Math.abs(pos - to) < 0.0008 && Math.abs(speed) < 0.002) {
      pos = to;
      speed = 0;
      frame = 0;

      return;
    }

    frame = requestAnimationFrame(settle);
  }

  $effect(() => {
    const to = goal();

    if (dragging || reduced || !placed) {
      // A finger moves the wheel itself; the first look has it in place.
      cancelAnimationFrame(frame);
      frame = 0;
      pos = to;
      speed = 0;
      placed = true;

      return;
    }

    if (!frame) {
      then = performance.now();
      frame = requestAnimationFrame(settle);
    }
  });
  $effect(() => () => {
    cancelAnimationFrame(frame);
  });

  /** Where the wave behind follows the wheel: where it is headed, inside its ends, so the spring's
   *  overshoot and the pull past the first or last disc never move the wave. */
  const calm = $derived(Math.max(0, Math.min(games.length - 1, at - drag / step)));

  // The wave itself is drawn behind the app (App.svelte, shelfWave.svelte.ts): on while the shelf shows.
  $effect(() => {
    shelfWave.on = Boolean(game && v && next);

    return () => {
      shelfWave.on = false;
    };
  });
  $effect(() => {
    shelfWave.shift = calm;
    shelfWave.glow = glow;
  });

  /** Where disc `i` stands: its offset from the middle of the wheel, and how it shows there. */
  function place(i: number) {
    const d = i - pos;
    const far = Math.abs(d);
    const y = Math.sign(d) * (far <= 1 ? far * step : step + (far - 1) * step * 0.9);
    const scale = far <= 1 ? 1 - 0.23 * far : 0.77 - 0.1 * (far - 1);
    const opacity = far <= 1 ? 1 - 0.65 * far : Math.max(0, 0.35 - 0.35 * (far - 1));
    // The shadow follows the wheel too: full in the middle, gone one disc away.
    const shade = Math.max(0, 1 - far);
    // Not seen at all (two discs away and more): not drawn either. Never the picked disc's
    // neighbours, which the controller's focus may be on its way to while the wheel turns.
    const hidden = opacity <= 0 && Math.abs(i - at) >= 2 ? "; visibility: hidden" : "";

    return `--y: ${y}px; --k: ${scale}; --r: ${d * 30}deg; --shade: ${shade.toFixed(3)}; opacity: ${opacity}${hidden}`;
  }

  // A finger anywhere on the stage turns the wheel (the rail beside it is not the stage). Let go, it
  // keeps the finger's speed: the wheel runs on and the spring stops it on the disc it reaches.
  // Held still on the disc picked, the finger takes the disc instead and turns it round; let go, it
  // turns on to its own place, label up.

  /** The finger down: where it started, the last places it moved through, and what it holds. */
  let touch: {
    id: number;
    y: number;
    moved: boolean;
    trail: { y: number; t: number }[];
    hold: number;
    spin: { cx: number; cy: number; last: number } | null;
    x: number;
    at: number;
  } | null = null;
  /** How far the finger has turned the disc picked, in degrees. */
  let twist = $state(0);
  let twisting = $state(false);
  /** The game whose disc was turned: the turn stays on that disc, never on the next one picked. */
  let twisted = $state<string | null>(null);
  let unwind = 0;
  /** The turn put back to 0 without a transition (it is a whole number of turns). */
  let snap = $state(false);
  /** The click after a drag or a turn is not a press. */
  let swallow = false;
  let stage = $state<HTMLElement | null>(null);

  /** How long a still finger waits before it takes the disc, in ms. */
  const HOLD = 260;
  /** How long the wheel runs on after a fling, in s: the distance is the speed times this. */
  const GLIDE = 0.32;

  const angle = (x: number, y: number, cx: number, cy: number) =>
    (Math.atan2(y - cy, x - cx) * 180) / Math.PI;

  function down(e: PointerEvent) {
    if ((e.pointerType === "mouse" && e.button !== 0) || touch || launching || covered()) return;
    swallow = false;
    touch = {
      id: e.pointerId,
      y: e.clientY,
      moved: false,
      trail: [{ y: e.clientY, t: e.timeStamp }],
      hold: 0,
      spin: null,
      x: e.clientX,
      at: e.clientY,
    };
    const roll = (e.target as Element).closest<HTMLElement>(".slot.on .roll");

    if (roll && !reduced)
      touch.hold = window.setTimeout(() => {
        grab(roll);
      }, HOLD);
  }

  /** The finger has stayed on the disc: it holds it now. */
  function grab(roll: HTMLElement) {
    if (!touch || touch.moved) return;
    const r = roll.getBoundingClientRect();
    const cx = r.left + r.width / 2,
      cy = r.top + r.height / 2;

    touch.spin = { cx, cy, last: angle(touch.x, touch.at, cx, cy) };
    clearTimeout(unwind);
    if (twisted !== game?.id) twist = 0;
    twisted = game?.id ?? null;
    twisting = true;
    stage?.setPointerCapture(touch.id);
  }

  function move(e: PointerEvent) {
    if (touch?.id !== e.pointerId) return;
    touch.x = e.clientX;
    touch.at = e.clientY;
    const spin = touch.spin;

    if (spin) {
      const a = angle(e.clientX, e.clientY, spin.cx, spin.cy);

      twist += ((a - spin.last + 540) % 360) - 180;
      spin.last = a;

      return;
    }

    const dy = e.clientY - touch.y;

    if (!touch.moved && Math.abs(dy) < 8) return;

    if (!touch.moved) {
      clearTimeout(touch.hold);
      stage?.setPointerCapture(e.pointerId);
    }

    touch.moved = true;
    dragging = true;
    touch.trail.push({ y: e.clientY, t: e.timeStamp });
    if (touch.trail.length > 6) touch.trail.shift();
    // Past the first and the last disc the wheel gives, but less: only the part beyond the end is
    // damped, so the wheel never jumps as the finger crosses it.
    const most = at * step,
      least = (at - (games.length - 1)) * step;

    drag = dy > most ? most + (dy - most) * 0.35 : dy < least ? least + (dy - least) * 0.35 : dy;
  }

  function up(e: PointerEvent) {
    if (touch?.id !== e.pointerId) return;
    const { moved, spin, trail, hold } = touch;

    touch = null;
    clearTimeout(hold);

    if (spin) {
      // Let go: the disc turns on to the nearest whole turn, its label up again.
      twist = Math.round(twist / 360) * 360;
      twisting = false;
      swallow = true;
      // Once it has settled, whole turns are no turn: back to 0 at once, nothing left to unwind.
      unwind = window.setTimeout(() => {
        snap = true;
        twisted = null;
        twist = 0;
        requestAnimationFrame(() => requestAnimationFrame(() => (snap = false)));
      }, 950);

      return;
    }

    dragging = false;
    if (!moved) return;
    swallow = true;
    // The finger's speed over its last moves (the newest within 100 ms), in discs a second.
    const end = trail.at(-1) ?? { y: 0, t: 0 };
    const first = trail.find((p) => end.t - p.t <= 100) ?? end;
    const ms = end.t - first.t;
    const fling =
      e.type === "pointerup" && ms > 0
        ? Math.max(-24, Math.min(24, ((first.y - end.y) / ms) * (1000 / step)))
        : 0;
    const now = at - drag / step;
    const target = Math.max(0, Math.min(games.length - 1, Math.round(now + fling * GLIDE)));

    drag = 0;
    pick(target);
    // The spring starts at the finger's speed: no stop between the finger and the wheel.
    speed = fling;
  }

  /** After a drag or a turn, the click it ends in presses nothing. */
  function click(e: MouseEvent) {
    if (!swallow) return;
    swallow = false;
    e.stopPropagation();
    e.preventDefault();
  }

  /** A disc pressed: the one picked plays (or does its step); another is picked. */
  function pressDisc(i: number) {
    if (i !== at) pick(i);
    else primary();
  }

  /** The controller's focus picks the disc it lands on; it stays on the disc as the wheel turns. */
  function focusDisc(i: number) {
    if (document.documentElement.dataset.input === "pad" && i !== at) pick(i);
  }

  // ---- what A does ----

  let launching = $state<{
    game: string;
    version: string;
    title: string;
    from: DOMRect;
    online: boolean;
  } | null>(null);

  /** Play online stands beside Play (user decision), for the game that has it. */
  const online = $derived(startsGame && playable && game?.id === "rac3");
  let asking = false;

  /** Signs in first: the disc goes in once the game is sure to start. */
  async function playOnline() {
    if (asking || launching || !v) return;
    const { key } = v;

    asking = true;
    const ready = await readyOnline();

    asking = false;
    if (ready && v.key === key) primary("ready");
  }

  function primary(as: false | "ready" = false) {
    if (!v || !next || !game) return;

    if (!offers) {
      openVersion(v.key);

      return;
    }

    const disc = wheel?.querySelector<HTMLElement>(".slot.on .roll");

    if (next.kind === "play" && !reduced && disc) {
      launching = {
        game: game.id,
        version: v.name,
        title: game.title,
        from: disc.getBoundingClientRect(),
        online: !!as,
      };

      return;
    }

    void playerAct(v, next, as);
  }

  /** The screen is black: the game starts; the black stays until the game has covered the launcher
   *  and the player is back (a fixed wait showed the shelf again when the game was slow to open). */
  let aside = 0;
  let back: (() => void) | null = null;
  function launched() {
    if (v && next) void playerAct(v, next, launching?.online ? "ready" : false);

    const clear = () => {
      clearTimeout(aside);
      if (back) document.removeEventListener("visibilitychange", back);
      back = null;
      launching = null;
    };

    back = () => {
      if (document.visibilityState === "hidden") clearTimeout(aside);
      else clear();
    };

    document.addEventListener("visibilitychange", back);
    // The game never came (it failed to start): the shelf comes back.
    aside = window.setTimeout(clear, 6000);
  }
  $effect(() => () => {
    clearTimeout(aside);
    if (back) document.removeEventListener("visibilitychange", back);
    clearTimeout(unwind);
  });

  /** A dialog or the "..." menu is open over the shelf: X and Y wait for it. */
  const covered = () => !!document.querySelector('[role="dialog"], [role="menu"]');

  /** X: the Mods switch, while it shows and nothing covers the shelf. */
  function toggleMods() {
    if (
      !startsGame ||
      !playable ||
      launching ||
      covered() ||
      !app.config ||
      !supports(app.info, "mods")
    )
      return;
    void setWithMods(!app.config.playWithMods);
  }

  function openPage() {
    if (v && !launching) openVersion(v.key);
  }

  /** Y: the game's page, unless a menu or dialog has the pad. */
  function padPage() {
    if (!covered()) openPage();
  }

  /** A set-up or build of this game: the button shows its step and how far along it is, filling
   *  from the left (user decision: not a bar along the foot). */
  const work = $derived(next?.kind === "installing" || next?.kind === "building" ? next.job : null);
  const workPercent = $derived.by(() => {
    if (work?.state !== "running") return null;
    const p = readProgress(work.actionId, work.lines).percent;

    return p === null ? null : Math.floor(p);
  });

  let root = $state<HTMLElement | null>(null);
  $effect(() => {
    const el = root;

    if (!el) return;
    // On the document: Y reaches the shelf wherever the focus is (or with none).
    document.addEventListener("padmore", padPage);
    document.addEventListener("padextra", toggleMods);

    return () => {
      document.removeEventListener("padmore", padPage);
      document.removeEventListener("padextra", toggleMods);
    };
  });

  /** The words beside the disc come in one after another, from the side the wheel turns from, while
   *  the last game's leave the other way: the two cross, so the place is never empty. */
  const enter = (i: number) => ({
    y: 18 * dir,
    duration: reduced ? 0 : 460,
    delay: reduced ? 0 : 70 + 45 * i,
    easing: cubicOut,
  });
  /** The shelf is on screen: from now on a new disc's words come in one after another. */
  let opened = $state(false);
  $effect(() => {
    const t = setTimeout(() => (opened = true));

    return () => {
      clearTimeout(t);
    };
  });
  const leave = () => ({ y: -14 * dir, duration: reduced ? 0 : 150, easing: cubicIn });
</script>

{#snippet more()}
  <button onclick={openPage}>
    <span class="glyph" aria-hidden="true">Y</span><span class="label">Game page</span>
  </button>
  {#if menu.length}<Menu items={menu} />{/if}
{/snippet}

{#if game && v && next}
  <div class="shelf" bind:this={root} style={glow ? `--glow: ${glow}` : undefined}>
    <div
      class={["stage", { twisting, snap }]}
      bind:this={stage}
      onpointerdown={down}
      onpointermove={move}
      onpointerup={up}
      onpointercancel={up}
      onclickcapture={click}
      oncontextmenu={(e) => {
        e.preventDefault();
      }}
      role="presentation"
    >
      <!-- Down past the last disc stays on it, not on the words' buttons beside it. -->
      <div
        class="wheel"
        data-pad-right=".info .acts button"
        data-pad-down="none"
        data-pad-move-first
        bind:this={wheel}
        aria-label="Your games"
        role="group"
      >
        {#each games as g, i (g.id)}
          {const gv = $derived(playerVersion(g))}
          {const near = $derived(Math.abs(i - at) <= 1)}
          <button
            class={[
              "slot",
              { on: i === at, far: Math.abs(i - at) >= 2, away: i === at && !!launching },
            ]}
            aria-current={i === at ? "true" : undefined}
            style={place(i)}
            inert={!near}
            aria-label={i === at ? `${g.title}: ${next.status}` : g.title}
            onclick={() => {
              pressDisc(i);
            }}
            onfocus={() => {
              focusDisc(i);
            }}
          >
            <span class="roll" style={`animation-delay: ${Math.abs(i - at) * 90}ms`}>
              <span
                class="twist"
                style={g.id === twisted && twist ? `rotate: ${twist}deg` : undefined}
              >
                <Disc
                  game={g.id}
                  version={gv?.name ?? "ntsc"}
                  title={g.title}
                  idle={Math.abs(i - at) <= 2}
                />
              </span>
              {#if i === at && app.config?.christmasTheme}<DiscGarland still={reduced} />{/if}
            </span>
          </button>
        {/each}
      </div>

      {#key game.id}
        <!-- A controller leaves the words only left, to the disc, or up, to what changed. -->
        <div
          class="info"
          style={themeStyle(game.id)}
          data-pad-left=".slot.on"
          data-pad-up={changes.length ? ".news button" : "none"}
          data-pad-right="none"
          data-pad-down="none"
          out:fly={leave()}
        >
          <p class="over" in:fly={enter(0)}>
            <RegionChip {game} version={v} busy={!!next.job} /><RendererChip
              game={game.id}
              busy={!!next.job}
            />
          </p>
          <h1 in:fly={enter(1)}>
            <span>{name.series}</span>{#if name.game}<span>{name.game}</span>{/if}
          </h1>
          <div class="facts" in:fly={enter(2)}>
            {#if last}
              <p class="save">
                {#if last.planetName}<b>{last.planetName}</b> · slot {last.slotIndex + 1}{/if}
                {#if last.bolts !== null}· <b>{grouped(last.bolts)}</b> bolts{/if}
                {#if lastWhen}· {lastWhen}{/if}
              </p>
            {:else if rebuilt !== null && !playable}
              <p class="save">Not playable yet · <b>{pct(rebuilt)}</b> of its code rebuilt</p>
            {:else}
              <!-- Not a class from the tone: "info" would match the .info box above. -->
              <p class={["save", { ok: next.tone === "ok", warn: next.tone === "warn" }]}>
                {next.status}
              </p>
            {/if}
            {#if crashed}<p class="note err">It crashed last time: a report is on its page.</p>{/if}
            {#if game.install?.place.missing}<p class="note warn">
                {next.status}. Put it back in.
              </p>{/if}
            {#if warning}<p class="note warn" title={warning}>Early and unstable</p>{/if}
            {#if last?.mods?.length}<p class="note">
                Saved with {last.mods.length} mod{last.mods.length === 1 ? "" : "s"}
              </p>{/if}
            {#if matched}<p class="note mono">{matched} matched</p>{/if}
          </div>
          <!-- The buttons and the switches under them share one width: the switches split it. -->
          <div class="buttons">
            <div class="acts" in:fly={enter(3)}>
              {#if work}
                <!-- The page has the step's details and its Stop. -->
                <button
                  class="go primary work"
                  style={`--done: ${workPercent ?? 0}%`}
                  onclick={openPage}
                  aria-label={`${shortPhase(work)}${workPercent === null ? "" : `, ${workPercent} %`}: open the game's page`}
                >
                  {#each [false, true] as ink (ink)}
                    <span class={["fill", { ink }]} aria-hidden="true">
                      <span class="label">{shortPhase(work)}</span><span class="num">
                        {workPercent === null ? "" : `${workPercent} %`}
                      </span>
                    </span>
                  {/each}
                </button>
              {:else if offers}
                <button
                  class={["go", { primary: next.primary }]}
                  onclick={() => {
                    primary();
                  }}
                >
                  <span class="glyph a" aria-hidden="true">A</span><span class="label">
                    {continues ? "Continue" : next.label}
                  </span>
                </button>
              {/if}
              {#if online}
                <button onclick={() => void playOnline()}>
                  <Icon name="globe" /><span class="label">Play online</span>
                </button>
              {:else}
                {@render more()}
              {/if}
            </div>
            {#if startsGame && playable}
              <!-- |global: a local intro in an {#if} plays only when the {#if} changes, not with the
                 words around it on a new disc. Not as the page opens, where the words above it
                 show at once: alone it came in late and blinked. -->
              <div class="extra" in:fly|global={opened ? enter(4) : { duration: 0 }}>
                <!-- Short names: with their counts, "Enable mods" and "Enable textures" took a
                     second row beside the disc. -->
                <ModsSwitch compact version={v} setUp={!!game.install?.extracted} />
                <TexturesSwitch compact version={v} />
              </div>
            {/if}
            {#if online}
              <div class="acts more" in:fly|global={opened ? enter(5) : { duration: 0 }}>
                {@render more()}
              </div>
            {/if}
          </div>
        </div>
      {/key}

      {#if changes.length}
        <div
          class="news"
          role="group"
          aria-label="What's new"
          data-pad-down=".info .acts button"
          data-pad-left="none"
        >
          {#each changes as n, i (n.key)}
            <span
              class="chip"
              style={`--c: ${TONE[n.kind]}`}
              in:fly={{ y: -10, duration: 420, delay: 300 + 60 * i, easing: backOut }}
            >
              <button
                class="main"
                onclick={() => {
                  follow(n);
                }}
              >
                <i></i>{n.title}
              </button>
              {#if n.kind === "crash" && n.game}
                {const crashedGame = $derived(n.game)}
                <button
                  class="x"
                  aria-label="Dismiss"
                  onclick={() => void dismissCrashes(crashedGame)}
                >
                  <Icon name="x" size={12} />
                </button>
              {/if}
            </span>
          {/each}
        </div>
      {/if}
    </div>

    <footer class="foot">
      <div class="hints" aria-hidden="true">
        <!-- Up and down on the pad: two solid arrows, plainer than a ↕ in the font. -->
        <span>
          <span class="glyph">
            <svg width="16" height="16" viewBox="0 0 24 24" fill="currentColor">
              <path d="M12 2.5l5.5 6.5h-11zM12 21.5l5.5-6.5h-11z" />
            </svg>
          </span>Games
        </span>
        <span><span class="glyph wide">LB</span><span class="glyph wide">RB</span>Tabs</span>
      </div>
    </footer>

    {#if launching}
      <DiscLaunch
        game={launching.game}
        version={launching.version}
        title={launching.title}
        from={launching.from}
        ondone={launched}
        oncancel={() => (launching = null)}
      />
    {/if}
  </div>
{/if}

<style>
  .shelf {
    --spring: cubic-bezier(0.34, 1.45, 0.64, 1);
    --ease-out: cubic-bezier(0.22, 1, 0.36, 1);
    position: relative;
    transition: --glow 900ms var(--ease-out);
    min-height: 100%;
    display: flex;
    flex-direction: column;
    --foot-h: 44px;
  }

  /* A disc two away cannot be seen: its sway and float wait where they are (no work each frame) and
     go on from there as the wheel brings it near. */
  .slot.far :global(:is(.disc, .face, .sheen)) {
    animation-play-state: paused;
  }

  /* clip, not hidden: a disc taking the focus must not scroll the stage under the wheel. */
  .stage {
    position: relative;
    flex: 1 0 360px;
    /* On under the foot, so the discs below fade out at the screen's edge, not at the foot. */
    margin-bottom: calc(-1 * var(--foot-h));
    overflow: clip;
    /* The finger turns the wheel here: no scrolling, no text picked, no long-press menu. */
    touch-action: none;
    user-select: none;
    -webkit-user-select: none;
    -webkit-touch-callout: none;
  }

  /* ---- the wheel: the discs stand one above the other, the one picked in the middle ---- */

  .wheel {
    position: absolute;
    left: 0;
    top: 0;
    bottom: 0;
    width: 50%;
    /* The discs above and below fade out at the edges instead of being cut; below, from just
       under the picked disc to the screen's edge. */
    mask-image: linear-gradient(
      to bottom,
      transparent 0,
      black 16%,
      black calc(100% - var(--foot-h) - 60px),
      transparent 100%
    );
  }

  .slot {
    position: absolute;
    left: 50%;
    /* The middle above the foot. */
    top: calc(50% - var(--foot-h) / 2);
    width: min(390px, 55vh);
    aspect-ratio: 1;
    margin: 0;
    padding: 0;
    border: 0;
    border-radius: 50%;
    background: none;
    box-shadow: none;
    min-height: 0;
    transform: translate(-50%, -50%) translateY(var(--y)) scale(var(--k)) rotate(var(--r));
    will-change: transform, opacity;
  }

  /* Taken into the console: the shelf keeps no copy of it. */
  .slot.away {
    opacity: 0 !important;
  }

  .slot.on {
    z-index: 1;
  }

  .slot:focus-visible,
  :global(html[data-input="pad"]) .slot:focus {
    outline: none;
  }

  /* A pressed disc gives a little, and comes back with a bounce; held, it comes up to the finger. */
  .slot:active .roll {
    scale: 0.97;
    transition-duration: 90ms;
  }

  .twisting .slot.on .roll {
    scale: 1.03;
    transition-duration: 200ms;
  }

  /* Let go, the disc turns on to its place and settles there. */
  .twist {
    display: block;
    width: 100%;
    height: 100%;
    transition: rotate 900ms cubic-bezier(0.2, 1.15, 0.35, 1);
  }

  .twisting .twist,
  .snap .twist {
    transition: none;
  }

  .roll {
    /* The Christmas lights' canvas lies in it (DiscGarland.svelte). */
    position: relative;
    display: block;
    width: 100%;
    height: 100%;
    transition: scale 300ms var(--spring);
    animation: roll-in 760ms var(--spring) both;
  }

  /* The discs roll in from the left as the tab opens. */
  @keyframes roll-in {
    from {
      opacity: 0;
      translate: -70% 0;
      rotate: -120deg;
    }
  }

  /* ---- the words beside it ---- */

  .info {
    position: absolute;
    left: 47%;
    right: var(--page-x);
    top: calc(50% - var(--foot-h) / 2);
    translate: 0 -50%;
    max-width: 560px;
    /* One scale for the words and buttons beside the disc, from the screen's height: a phone held
       sideways (about 410 px) gets the small end, a tablet or a desktop window the large one. */
    --ctl: clamp(42px, 7vh, 52px);
    --ctl-font: clamp(0.9375rem, 2.3vh, 1.0625rem);
    /* The secondary buttons: a light veil, so they show on the page's dark ground. */
    --veil: color-mix(in srgb, var(--text) 9%, transparent);
    /* Its width sets how tight the buttons sit (.acts). */
    container-type: inline-size;
  }

  /* The year and region, then the renderer, on one line. */
  .over {
    display: flex;
    align-items: center;
    gap: 8px;
    min-width: 0;
    /* 4 px more than the words alone: room for the chips, which stand out of the line. */
    margin: 0 0 calc(clamp(4px, 1.4vh, 10px) + 4px);
    font-size: clamp(0.75rem, 1.8vh, 0.8125rem);
    text-transform: uppercase;
    letter-spacing: 0.1em;
    color: var(--dim);
  }

  h1 {
    margin: 0;
    display: flex;
    flex-direction: column;
    font-family: var(--title-font);
    font-weight: var(--title-weight);
    font-size: clamp(1.875rem, 5.6vh, 2.875rem);
    line-height: 1.08;
    color: var(--on-game);
  }

  .facts {
    margin-top: clamp(8px, 2vh, 14px);
  }

  .facts p {
    margin: 0;
  }

  /* One line: a short screen ends it with "…". */
  .save {
    overflow: hidden;
    font-size: clamp(0.9375rem, 2.5vh, 1.125rem);
    color: var(--soft);
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .save b {
    color: var(--text);
    font-weight: 600;
  }

  .save.ok {
    color: var(--ok);
  }

  .save.warn {
    color: var(--amber);
  }

  .note {
    margin-top: 4px !important;
    font-size: clamp(0.8125rem, 1.9vh, 0.875rem);
    color: var(--dim);
  }

  .note.err {
    color: var(--err);
  }

  .note.warn {
    color: var(--amber);
  }

  .note.mono {
    font-variant-numeric: tabular-nums;
  }

  /* The buttons stay on one line: tighter when the words are narrow, and the label shortened with
     "..." only if even that is not enough. */
  .acts {
    display: flex;
    gap: 10px;
    margin-top: clamp(16px, 4vh, 28px);
  }

  .acts button {
    flex: 0 1 auto;
    min-width: 0;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    gap: 10px;
    height: var(--ctl);
    padding: 0 16px;
    border-radius: var(--radius);
    /* Filled, as the buttons on Mods' cards: the wave behind never shows through. */
    background: var(--control-card);
    color: var(--text);
    font-size: var(--ctl-font);
    font-weight: 600;
    box-shadow: none;
    transition:
      transform 300ms var(--spring),
      background var(--fast);
  }

  .label {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  @container (max-width: 420px) {
    .acts {
      gap: 6px;
    }

    .acts button {
      gap: 8px;
      padding: 0 10px;
    }
  }

  /* Pressed: down at once, back with a bounce. */
  /* Where the controller's focus is, the button breathes. */
  :global(html[data-input="pad"]) .acts button:focus {
    animation: breathe 1.6s ease-in-out infinite alternate;
  }

  @keyframes breathe {
    to {
      transform: scale(1.03);
    }
  }

  /* The "..." menu's button, as tall and round as the buttons beside it. */
  /* The two ways to play share the row, as the switches under them do. */
  .acts:has(+ .extra + .more) button {
    flex: 1 1 0;
  }

  .more {
    margin-top: clamp(8px, 1.8vh, 12px);
  }

  .more > button {
    flex: 1;
  }

  .acts :global(.menu) {
    flex: none;
  }

  .acts :global(.trigger) {
    width: var(--ctl);
    height: var(--ctl);
    border-radius: var(--radius);
    background: var(--control-card);
    box-shadow: none;
  }

  /* As wide as the row of buttons, no wider: the switches under it fill that width. */
  .buttons {
    display: inline-flex;
    flex-direction: column;
    max-width: 100%;
  }

  /* Two equal columns, each at least as wide as its words; anything else takes a row of its own. */
  .extra {
    display: grid;
    grid-template-columns: repeat(2, minmax(max-content, 1fr));
    align-items: center;
    gap: 10px;
    margin-top: clamp(8px, 1.8vh, 12px);
  }

  .extra > :global(:not(.band-switch)) {
    grid-column: 1 / -1;
  }

  /* The Mods and Textures switches: half the row each, as round and filled as the buttons above. */
  .extra :global(.band-switch) {
    justify-content: center;
    padding: 0 12px;
    height: max(44px, calc(var(--ctl) - 8px));
    border-radius: var(--radius);
    background: var(--control-card);
    font-size: var(--ctl-font);
  }

  .extra :global(.band-switch.on) {
    background: var(--on-fill);
  }

  .go.primary {
    background: var(--amber);
    color: var(--bar-ink-deep);
    font-weight: 700;
  }

  /* A step running: the button's own fill, the gold growing from the left under the words. The
     words are drawn twice, light on the fill and dark on the gold, the dark copy cut to the gold. */
  .go.work {
    position: relative;
    overflow: hidden;
    padding: 0;
    background: var(--control-card);
    color: var(--text);
  }

  .work .fill {
    display: flex;
    align-items: center;
    justify-content: center;
    gap: 10px;
    width: 100%;
    height: 100%;
    padding: 0 20px;
  }

  .work .fill.ink {
    position: absolute;
    inset: 0;
    background: var(--amber);
    color: var(--bar-ink-deep);
    clip-path: inset(0 calc(100% - var(--done)) 0 0);
    transition: clip-path 400ms var(--ease-out);
  }

  /* Room for "100 %" from the start: the button keeps its width as the count appears. */
  .work .num {
    min-width: 4.5ch;
    font-variant-numeric: tabular-nums;
  }

  /* ---- what changed ---- */

  .news {
    position: absolute;
    top: 14px;
    right: var(--page-x);
    display: flex;
    gap: 8px;
  }

  .chip {
    display: inline-flex;
    align-items: center;
    border-radius: 99px;
    background: var(--panel);
  }

  .chip button {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    min-height: 0;
    padding: 6px 12px;
    border-radius: 99px;
    background: none;
    box-shadow: none;
    font-size: 0.8125rem;
    color: var(--text);
    transition: transform 300ms var(--spring);
  }

  .chip i {
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--c);
  }

  .chip .x {
    padding: 6px 10px 6px 0;
    color: var(--soft);
  }

  /* ---- the foot ---- */

  .foot {
    position: sticky;
    bottom: 0;
    z-index: 3;
    flex: none;
    height: var(--foot-h);
    display: flex;
    align-items: center;
    justify-content: flex-end;
    gap: 16px;
    padding: 0 var(--page-x);
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .hints {
    flex: none;
    display: flex;
    align-items: center;
    gap: 16px;
    transition: opacity var(--medium);
  }

  :global(html:not([data-input="pad"])) .hints {
    color: var(--dim);
  }

  /* The pad's buttons along the foot, filled as the buttons above. */
  .hints .glyph {
    background: var(--control-card);
  }

  .hints > span {
    display: inline-flex;
    align-items: center;
    gap: 6px;
  }

  .glyph {
    flex: none;
    display: inline-grid;
    place-items: center;
    width: 22px;
    height: 22px;
    border-radius: 50%;
    background: color-mix(in srgb, var(--text) 14%, transparent);
    color: var(--text);
    font-family: var(--font-sans);
    font-size: 0.6875rem;
    font-weight: 800;
    line-height: 1;
  }

  .glyph.wide {
    width: auto;
    padding: 0 6px;
    border-radius: 6px;
  }

  .glyph.a {
    background: var(--amber);
    color: var(--bar-ink-deep);
  }

  .go.primary .glyph.a {
    background: var(--bar-ink-deep);
    color: var(--amber);
  }

  /* A small phone held sideways (about 740 to 820 px across): the wheel narrower and the words
     further left, so the buttons stay on one line and the facts on theirs. */
  @media (max-width: 820px) {
    .wheel {
      width: 42%;
    }

    .info {
      left: 40%;
    }
  }

  /* A phone held sideways: a lower foot (the words and buttons follow the height: .info). */
  @media (max-height: 500px) {
    .shelf {
      --foot-h: 38px;
    }

    /* Over the wheel: the words beside the disc reach the top here. */
    .news {
      top: 10px;
      right: auto;
      left: 12px;
      flex-direction: column;
      align-items: flex-start;
    }
  }

  @media (prefers-reduced-motion: reduce) {
    .slot,
    .roll {
      transition: none;
      animation: none;
    }
  }
</style>
