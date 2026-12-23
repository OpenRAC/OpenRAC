<script lang="ts">
  // A game's page. One main button, always in the same place,
  // says the next thing to do (set up from your disc, build, play); what is done
  // less often is in the menu beside it. Below: the saves and, beside them, Help
  // (a recent crash, the logs); the level editor is under Mods. Each button runs
  // the actions the Develop tab lists (launcher/actions.json), found by their ids.
  // With developer tools on, one row of chips under the band leads there.
  import { tick } from "svelte";
  import { cubicOut } from "svelte/easing";
  import { fly, slide } from "svelte/transition";

  import CountUp from "$components/CountUp.svelte";
  import CrashNotice from "$components/CrashNotice.svelte";
  import DifferencesBlock from "$components/DifferencesBlock.svelte";
  import FolderPrompt from "$components/FolderPrompt.svelte";
  import GamesFrame from "$components/GamesFrame.svelte";
  import GameShortcuts from "$components/GameShortcuts.svelte";
  import GameTiles, { type Tile } from "$components/GameTiles.svelte";
  import Icon from "$components/Icon.svelte";
  import JobProgress from "$components/JobProgress.svelte";
  import Menu from "$components/Menu.svelte";
  import ModsSwitch from "$components/ModsSwitch.svelte";
  import PlayerNotice from "$components/PlayerNotice.svelte";
  import PlayerProfile from "$components/PlayerProfile.svelte";
  import ProgressBar from "$components/ProgressBar.svelte";
  import RegionChip from "$components/RegionChip.svelte";
  import RendererChip from "$components/RendererChip.svelte";
  import SaveManagerBlock from "$components/SaveManagerBlock.svelte";
  import TexturesSwitch from "$components/TexturesSwitch.svelte";
  import { type ActionView, api, onAndroid } from "$lib/api";
  import { app, clock, currentVersion, gamePage, guard, openDevelop, run } from "$lib/app.svelte";
  import { choiceFor, programOf } from "$lib/discChoice";
  import { pct } from "$lib/format";
  import { gameMenu, pageAsks, startsPlay } from "$lib/gameMenu.svelte";
  import { titleLines } from "$lib/labels";
  import { SITE_URL } from "$lib/links";
  import { gameArt, hideMissing } from "$lib/media";
  import { arrive, reduced } from "$lib/motion";
  import { isBuilt, playerAct, playerState, playerVersion, updateStep } from "$lib/player.svelte";
  import { fitName } from "$lib/sideList.svelte";
  import { themeStyle } from "$lib/themes";

  // One game, whatever the region: the page plays the version your disc is (playerVersion),
  // always. Each disc's decompilation and actions are in the Develop tab.
  const developer = $derived(app.config?.developer ?? false);
  const opened = $derived(currentVersion());
  const game = $derived(app.library?.games.find((g) => g.id === opened?.game) ?? null);
  const v = $derived(game ? playerVersion(game) : opened);
  const scope = $derived({ kind: "version" as const, key: v?.key ?? "" });
  // Two of the game's discs known: the region chip over the name switches (RegionChip).
  const choice = $derived(game ? choiceFor(app.discChoices, game.id) : null);
  const action = (id: string): ActionView | null =>
    v?.actions.find((a) => a.id === id && a.thisPlatform) ?? null;

  const levels = $derived(action("port-levels"));
  const levelsCheck = $derived(action("port-levels-check"));
  /** The levels were read from the disc and, where the version has the check, the game read them all. */
  const levelsReady = $derived(levelsCheck ? levelsCheck.done : !!levels?.done);

  // Each game's still picture, under its band and behind the page.
  const art = $derived(v ? gameArt(v.game) : null);
  const name = $derived(titleLines(v?.title ?? ""));

  /** The game has a PC port to play (or to build and play); without one, the page says how far it is. */
  const portReady = $derived(!!action("play") && action("play")?.state !== "planned");
  /** What Play warns of before it starts (actions.json `warning`: a game far from finished), said on the page too. */
  const playWarning = $derived(action("play")?.warning ?? null);

  const next = $derived(v && game ? playerState(game, v) : null);
  /** Built by an OpenRAC from before an update that changed it (port_build.rs), and nothing runs. */
  const update = $derived(v ? updateStep(v, app.config?.incrementalBuilds ?? false) : null);
  const updateReady = $derived(!!v?.portOutdated && !!update && next?.kind === "play");
  const setUp = $derived(game?.install?.extracted ?? null);
  const built = $derived(!!v && !!game && isBuilt(game, v));
  /** The steps are shown while there is one left that the player can take. */
  const showSteps = $derived(
    !!next && next.kind !== "play" && next.kind !== "playing" && next.kind !== "return",
  );

  // The name never breaks inside a line (desktop): the list beside the page shows only its discs
  // when the widest line of any game's name would not fit (sideList.svelte.ts).
  const allLines = $derived(
    (app.library?.games ?? []).flatMap((g) => {
      const lines = titleLines(g.title);

      return lines.game ? [lines.series, lines.game] : [lines.series];
    }),
  );
  let hero = $state<HTMLElement | null>(null);
  let measure = $state<HTMLElement | null>(null);
  $effect(() => {
    if (onAndroid || !hero || !measure) return;
    const band = hero;
    const lines = measure;
    const fit = () => {
      // The room a name has with Play's column beside it (compact.css), whether this game has
      // that column or not: the list changes at one width for every game.
      const style = getComputedStyle(band);
      const inner =
        band.clientWidth - parseFloat(style.paddingLeft) - parseFloat(style.paddingRight);
      const beside = style.gridTemplateColumns.trim().split(/\s+/).length > 1;
      const go = parseFloat(style.getPropertyValue("--go-width")) || 0;
      const avail = beside ? inner - go - parseFloat(style.columnGap || "0") : inner;
      const needed = Math.max(
        0,
        ...[...lines.children].map((e) => e.getBoundingClientRect().width),
      );

      if (inner > 0) fitName(Math.ceil(needed), avail);
    };
    const resized = new ResizeObserver(fit);

    resized.observe(band);
    resized.observe(lines);
    void document.fonts.ready.then(fit);

    return () => {
      resized.disconnect();
    };
  });

  /** The open tile under the band (GameTiles). */
  let tile = $state<Tile>("saves");

  // Another page asked for a tile (openStorage).
  $effect(() => {
    if (!gamePage.tile) return;
    tile = gamePage.tile;
    gamePage.tile = null;
  });

  /** The menu's way to the logs: the Logs tile. */
  async function showLogs() {
    tile = "logs";
    await tick();
    const logs = document.getElementById("logs");

    logs?.scrollIntoView({ behavior: "smooth", block: "start" });
    logs?.focus({ preventScroll: true });
  }

  // Opened from Games' "..." menu on its logs. The ask is used once, so it never opens another
  // game's logs later.
  $effect(() => {
    if (!pageAsks.logs) return;
    pageAsks.logs = false;
    if (setUp) void showLogs();
  });

  /** How the lines under the main button open and close. */
  const GROW = { duration: reduced ? 0 : 260, easing: cubicOut };

  /** The Mods switch under Play while Play would start the game (ModsSwitch). */
  const startsGame = $derived(startsPlay(next));

  /** What is done less often than playing, in the menu beside the main button. */
  const menu = $derived(game && v ? gameMenu(game, v, next, () => void showLogs()) : []);
</script>

<GamesFrame>
  {#if !v || !game || !next}
    <div class="page">
      <p class="muted">That game is not in this OpenRAC folder.</p>
      <button
        onclick={() => {
          app.version = null;
          app.page = "library";
        }}
      >
        Open the first game
      </button>
    </div>
  {:else}
    <!-- Keyed by the game: switching games builds its page afresh (its saves are read again) and
         brings it in, the band first, then what is under it. -->
    {#key v.key}
      <div class="page" style={themeStyle(v.game)}>
        {#if art}
          <div class="page-ambient-bg" aria-hidden="true">
            <img src={art} alt="" decoding="sync" onerror={hideMissing} />
          </div>
        {/if}

        <PlayerNotice />
        <FolderPrompt primary={false} />
        {#if app.library?.actionsError}
          <div class="panel notice">
            <Icon name="warn" />
            <p class="grow">The games show, but no actions: {app.library.actionsError}</p>
          </div>
        {/if}
        {#if playWarning}
          <div class="panel notice" role="alert">
            <Icon name="warn" />
            <p class="grow">{playWarning}</p>
          </div>
        {/if}
        {#if updateReady && update}
          <!-- Recommended, never forced: Play still starts the build there is. -->
          <div class="panel notice" role="status">
            <Icon name="warn" />
            <p class="grow">
              {#if update.incremental}
                An update is ready. Build {v.title} again to play the latest version: only what changed
                is built (the Incremental builds setting), and your saves and levels are kept.
              {:else}
                An update is ready. Rebuild {v.title} to play the latest version: it takes a few minutes,
                and your saves and levels are kept.
                {#if update.cleanBecause}
                  From scratch even with Incremental builds on, because {update.cleanBecause}.
                {/if}
              {/if}
            </p>
            <button class="primary" onclick={() => void run(scope, update.action)}>
              {update.incremental ? "Build now" : "Rebuild now"}
            </button>
          </div>
        {/if}
        {#if app.stopped?.game === v.game}
          <CrashNotice notice={app.stopped} title={v.title} />
        {/if}

        <!-- |global like the rest of the page: a local intro inside {#key} could leave the band at its
             starting opacity when the key changed (switching discs), so the band stayed invisible. -->
        <section class="hero" aria-label={v.title} bind:this={hero} in:fly|global={arrive()}>
          {#if art}
            <div class="hero-backdrop" aria-hidden="true">
              <img
                src={art}
                alt=""
                class="hero-bg"
                decoding="sync"
                fetchpriority="high"
                onerror={hideMissing}
              />
              <div class="hero-overlay"></div>
            </div>
          {/if}
          <div class="title box">
            <!-- The series, then the game's own name: on its own line on Android (as on Games' banner);
                 on the desktop it goes to a line of its own, whole, when both do not fit on one. -->
            <span class="part">{name.series}</span>
            {#if name.game}<span class="part">{name.game}</span>{/if}
            {#if !onAndroid}<span class="measure" aria-hidden="true" bind:this={measure}>
                {#each allLines as line, i (i)}<span>{line}</span>{/each}
              </span>{/if}
            <small>
              <RegionChip {game} version={v} busy={!!next.job} /><RendererChip
                game={game.id}
                busy={!!next.job}
              />
            </small>
          </div>

          {#if onAndroid}
            <!-- Android: Play, the Mods switch and the menu are beside the disc on Games; the band only
                 leads back there. -->
            <button class="back" onclick={() => (app.page = "library")}>
              <Icon name="arrow" size={16} />Games
            </button>
          {:else}
            <div class="go">
              <div class="go-row">
                <button
                  class={["big", { primary: next.primary }]}
                  disabled={next.disabled}
                  onclick={() => void playerAct(v, next)}
                >
                  {#if next.job}<span class="spinner"></span>{:else}<Icon
                      name={next.icon}
                      size={22}
                    />{/if}{next.label}
                </button>
                <!-- An empty menu is not shown, but keeps its place: the button does not move when it fills. -->
                {#if menu.length}<Menu items={menu} />{:else}<span
                    class="menu-slot"
                    aria-hidden="true"
                  ></span>{/if}
              </div>
              <!-- What comes and goes under the button (a read that arrives late, a job's end)
                   opens out, so the band grows smoothly rather than jumping. -->
              {#if startsGame}
                <div class="switches" transition:slide={GROW}>
                  <ModsSwitch compact version={v} setUp={!!setUp} />
                  <TexturesSwitch compact version={v} />
                </div>
              {/if}
              {#if next.hint && (next.disabled || !next.primary) && !next.job}<p
                  class="line"
                  transition:slide={GROW}
                >
                  {next.hint}
                </p>{/if}
            </div>
          {/if}

          {#if next.job}<JobProgress job={next.job} now={clock.now} />{/if}

          {#if showSteps}
            <ol class="steps" aria-label="Setting the game up">
              <li class={{ done: !!setUp }}>Setup done</li>
              {#if next.kind !== "unavailable" && (next.kind !== "set-up" || next.primary)}
                <li class={{ done: built }}>Game built</li>
                {#if levels}<li class={{ done: levelsReady }}>Levels ready</li>{/if}
              {/if}
            </ol>
          {/if}
        </section>

        {#if v.game === "rac3" && app.info?.platform !== "ios"}
          <section class="panel">
            {#if startsGame}
              <button
                class="primary"
                disabled={next.disabled}
                onclick={() => void playerAct(v, next, true)}
              >
                <Icon name="play" />Play online
              </button>
            {/if}
            <PlayerProfile />
          </section>
        {/if}

        {#if developer}
          <!-- A contributor's facts about this disc, as chips; the rest is in Develop. -->
          <div class="chips" aria-label="Developer details" in:fly|global={arrive(60)}>
            <span class="chip mono">{v.key}</span>
            {#if v.serial}<span class="chip mono">{v.serial}</span>{/if}
            {#if v.progress}<span class="chip mono">{pct(v.progress.percent)} matched</span>{/if}
            <button
              class="chip link"
              onclick={() => {
                openDevelop(v.key);
              }}
            >
              Open in Develop ›
            </button>
          </div>
        {/if}
        {#if !portReady}
          <!-- Every game has this page; one without a port yet says so, and how far it is. -->
          <section class="panel coming" aria-labelledby="coming-title" in:fly|global={arrive(90)}>
            <h2 id="coming-title">Not playable yet</h2>
            <p class="muted">
              OpenRAC is rebuilding {v.title} so it runs natively on your computer. Play appears here
              when it is ready{setUp
                ? "; your setup is already done."
                : ". You can run Setup now, so it is ready too."}
            </p>
            {#if v.progress}
              <div class="progress">
                <span class="grow">Code rebuilt so far</span>
                <strong><CountUp value={v.progress.percent} format={pct} /></strong>
              </div>
              <ProgressBar percent={v.progress.percent} label={`${v.title}: code rebuilt so far`} />
            {/if}
            <p>
              <button class="link" onclick={() => void guard(api.openUrl(SITE_URL))}>
                Follow the progress on openrac.dev
              </button>
            </p>
          </section>
        {/if}
        {#if setUp}
          <!-- Saves, Backups, Logs and Storage as four tiles, the picked one open under them. -->
          <div class="below" in:fly|global={arrive(90)}>
            <GameTiles version={v} program={choice ? programOf(v.key) : null} bind:tab={tile} />
          </div>
        {:else if portReady}
          <!-- Not set up yet, but playable: the saves alone. -->
          <div class="below" in:fly|global={arrive(90)}>
            <SaveManagerBlock version={v} />
          </div>
        {/if}
        {#if portReady && !onAndroid}
          <!-- Start this game without the launcher's window: Steam's own entry, a desktop shortcut. -->
          <div in:fly|global={arrive(100)}><GameShortcuts version={v.key} /></div>
        {/if}
        {#if portReady}
          <!-- What the port does otherwise than the PS2 game; the game fixes switch back. Folded on
               Android, under a line of what it holds. -->
          <DifferencesBlock version={v} foldable={onAndroid} />
        {/if}
      </div>
    {/key}
  {/if}
</GamesFrame>

<style>
  /* Mods and Textures side by side under Play. */
  .switches {
    display: flex;
    flex-wrap: wrap;
    gap: 10px;
  }

  /* What is left to do, as one line: done steps are ticked, the rest are plain. */
  .steps {
    display: flex;
    flex-wrap: wrap;
    gap: 6px 22px;
    margin: 0;
    padding: 0;
    list-style: none;
    font-size: 0.8125rem;
    color: var(--tx2);
  }

  .steps li {
    display: flex;
    align-items: center;
    gap: 7px;
  }

  .steps li::before {
    content: "";
    width: 14px;
    height: 14px;
    border-radius: 50%;
    background: color-mix(in srgb, currentColor 14%, transparent);
    opacity: 0.7;
  }

  .steps li.done {
    color: var(--ok);
  }

  .steps li.done::before {
    background: var(--ok)
      url("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 14 14'%3E%3Cpath d='M3.5 7.3l2.2 2.2 4.8-5' fill='none' stroke='%2312121a' stroke-width='1.8' stroke-linecap='round' stroke-linejoin='round'/%3E%3C/svg%3E")
      center / 14px no-repeat;
    opacity: 1;
  }

  .page {
    position: relative;
    max-width: var(--page-max, 920px);
    margin: 0 auto;
    padding: var(--page-top, 20px) var(--page-x, 28px) var(--page-bottom, 60px);
    display: flex;
    flex-direction: column;
    gap: var(--page-gap, 20px);
  }

  /* Up past the window's top, under a desktop's header (no bar there: its edge would show). */
  .page-ambient-bg {
    position: absolute;
    top: calc(-20px - var(--nav-top));
    left: 0;
    width: 100%;
    height: calc(480px + var(--nav-top));
    pointer-events: none;
    z-index: 0;
    overflow: hidden;
    /* Hidden for now (user: trying the page without it). */
    display: none;
    opacity: 0.2;
    /* Screen: the picture only adds light, so the light under the bar (app.css body::after) still
       shows through it. It fades out at its edges rather than under a coat of the page's colour,
       which covered that light. */
    mix-blend-mode: screen;
  }

  /* Gone before the sides: the game list beside it has no panel of its own, so an edge left here
     shows as a cut line along the list. The mask is on the picture, not on the screened box:
     WebKit (Safari, the Linux app) left a box with both its edge. */
  .page-ambient-bg img {
    width: 100%;
    height: 100%;
    object-fit: cover;
    mask-image: radial-gradient(ellipse 50% 80% at 50% 20%, black 20%, transparent 98%);
  }

  /* Over the game's picture the menu's button is a dark shade, so it shows on any picture. */
  .hero :global(.trigger) {
    background: rgb(0 0 0 / 0.45);
  }

  .hero {
    position: relative;
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: 16px;
    padding: 34px 28px 30px;
    border-radius: var(--radius);
    background:
      radial-gradient(90% 70% at 70% 0, var(--from), transparent 70%),
      linear-gradient(160deg, var(--from), var(--to));
    /* Down more than out: the column beside the game list cuts what passes its edge, and the usual
       shadow's sides showed there as a dark band along the list. This one ends inside the margin. */
    box-shadow: 0 22px 36px -20px rgb(0 0 0 / 0.6);
    overflow: hidden;
  }

  .hero-backdrop {
    position: absolute;
    inset: 0;
    pointer-events: none;
    overflow: hidden;
    z-index: 0;
  }

  .hero-bg {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    object-fit: cover;
    /* Above the middle: the band is wider than the picture, and the faces are in its upper part. */
    object-position: 50% 25%;
    opacity: 0.6;
    /* The game's picture settles into the band as the page opens. */
    animation: settle 1.4s cubic-bezier(0.2, 0.8, 0.2, 1) both;
    will-change: transform, opacity;
  }

  @keyframes settle {
    from {
      opacity: 0;
      transform: scale(1.08);
    }
  }

  /* Where the page slides in whole (app.css's view transition), its pictures come with it. */
  :global(html[data-motion="slides"]) .hero-bg,
  :global(html[data-motion="slides"]) .page-ambient-bg img {
    animation: none;
  }

  /* The picture behind the page fades in. */
  .page-ambient-bg img {
    animation: ambient 0.8s ease-out both;
  }

  @keyframes ambient {
    from {
      opacity: 0;
    }
  }

  .hero-overlay {
    position: absolute;
    inset: 0;
    background:
      radial-gradient(
        ellipse 90% 80% at 50% 20%,
        transparent 20%,
        color-mix(in srgb, var(--ink) 70%, transparent) 100%
      ),
      linear-gradient(
        180deg,
        color-mix(in srgb, var(--ink) 30%, transparent) 0%,
        color-mix(in srgb, var(--ink) 65%, transparent) 100%
      );
  }

  /* :global: a component's root (JobProgress) carries no class of this page's, and would stay
     under the picture and its shade. */
  .hero > :global(:not(.hero-backdrop)) {
    position: relative;
    z-index: 1;
  }

  .box {
    background: var(--box);
    color: var(--tx);
    text-align: center;
    box-shadow: var(--shadow-sm);
  }

  .title {
    font-family: var(--title-font);
    font-weight: var(--title-weight);
    font-size: clamp(26px, 3.4vw, 40px);
    line-height: 1.15;
    padding: 18px 30px;
  }

  /* Each part stays whole: the game's own name moves to a line of its own instead of breaking.
     A one-part name ("Secret Agent Clank") may still wrap, so it never runs under the buttons. */
  .title .part {
    display: inline-block;
  }

  .title .part:has(+ .part),
  .title .part + .part {
    white-space: nowrap;
  }

  /* Every game's name lines, unseen, in the name's own font: the widest says when the list beside
     the page shows only its discs. */
  .title .measure {
    position: absolute;
    top: 0;
    left: 0;
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    visibility: hidden;
    pointer-events: none;
    white-space: nowrap;
  }

  .title .measure > span {
    width: max-content;
  }

  /* The year and region, then the renderer, on one line. */
  .title small {
    display: flex;
    align-items: center;
    gap: 8px;
    min-width: 0;
    margin-top: 6px;
    font-size: 0.8125rem;
    letter-spacing: 0.04em;
    color: var(--tx2);
  }

  .go {
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: 10px;
    margin-top: 8px;
    max-width: 100%;
  }

  .go-row {
    display: flex;
    align-items: center;
    gap: 10px;
  }

  /* The menu's place while it has nothing in it (Menu.svelte's trigger is 44 px). */
  .menu-slot {
    flex: none;
    width: 44px;
    height: 44px;
  }

  .big {
    /* Play, Rebuild and Stop are one width: the button keeps its place from one to the next. */
    min-width: 13.5rem;
    justify-content: center;
    white-space: nowrap;
    font-size: 1.375rem;
    font-weight: 700;
    padding: 16px 46px;
    border-radius: var(--radius-sm);
    gap: 12px;
    transition:
      transform 0.15s ease,
      box-shadow 0.2s ease,
      filter 0.15s ease;
  }

  /* The main button lifts towards the pointer, and gives under it. */
  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .big.primary:hover:not(:disabled) {
      transform: translateY(-2px);
      box-shadow: 0 12px 28px color-mix(in srgb, var(--bar-top) 38%, transparent);
    }
  }

  .big:active:not(:disabled) {
    transform: none;
    box-shadow: none;
  }

  /* ---- Android: the band in the look of the Games tab ----
     The picture and its shade as on the desktop's band; the name
     written on it in two lines, no box. Play and its menu are beside the disc on Games; the band
     only leads back there. */
  :global(html[data-platform="android"]) .hero {
    min-height: 168px;
    /* The name at the band's foot, level with the Games button (the band is a grid: compact.css). */
    align-content: end;
    padding: 20px 28px;
    border-radius: var(--radius);
  }

  :global(html[data-platform="android"]) .hero > .title.box {
    display: flex;
    flex-direction: column;
    padding: 0;
    border: 0;
    background: none;
    box-shadow: none;
    text-align: left;
    font-size: 2rem;
    line-height: 1.1;
    color: var(--on-game);
    text-shadow: 0 2px 18px rgb(0 0 0 / 0.45);
  }

  :global(html[data-platform="android"]) .hero > .title small {
    order: -1;
    /* 4 px more than the words alone: room for the chips, which stand out of the line. */
    margin: 0 0 10px;
    font-family: var(--font-sans);
    font-size: 0.75rem;
    font-weight: 600;
    letter-spacing: 0.14em;
    color: var(--glow);
    text-shadow: none;
  }

  /* Back to the shelf of discs: a plain button in the band's bottom right corner. */
  .hero > .back {
    position: absolute;
    right: 24px;
    bottom: 20px;
    padding-left: 10px;
  }

  .notice {
    position: relative;
    z-index: 1;
    display: flex;
    align-items: center;
    gap: 12px;
    color: var(--amber);
  }

  .notice p {
    margin: 0;
    color: var(--text);
  }

  /* A game without a port yet: what is happening, how far it is, and where to follow it. */
  .coming {
    position: relative;
    z-index: 1;
    display: flex;
    flex-direction: column;
    gap: 12px;
  }

  .coming p {
    margin: 0;
    max-width: 68ch;
  }

  .coming .progress {
    display: flex;
    align-items: baseline;
    gap: 12px;
    font-size: 0.875rem;
    color: var(--soft);
  }

  .coming .progress strong {
    font-family: var(--font-head);
    font-size: 1.125rem;
    color: var(--gold);
    font-variant-numeric: tabular-nums;
  }

  .link {
    padding: 0;
    min-height: 0;
    border: 0;
    background: none;
    box-shadow: none;
    color: var(--amber);
    font-weight: 600;
  }

  /* With developer tools on: one row of small chips, the last one a way to Develop. */
  .chips {
    position: relative;
    z-index: 1;
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
    margin-top: -6px;
  }

  .chip {
    font-size: 0.75rem;
    color: var(--soft);
    background: var(--control);
    border-radius: 7px;
    padding: 3px 9px;
    white-space: nowrap;
  }

  button.chip {
    font-family: var(--font-sans);
    font-weight: 600;
    color: var(--amber);
  }

  /* The saves (and on the desktop the tiles over them), one under the other. */
  .below {
    position: relative;
    z-index: 1;
    display: grid;
    grid-template-columns: minmax(0, 1fr);
    gap: 12px;
    align-items: start;
  }

  .line {
    font-size: 0.875rem;
    color: var(--tx2);
    text-align: center;
    max-width: 640px;
  }
</style>
