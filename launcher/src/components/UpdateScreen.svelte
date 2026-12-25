<script lang="ts">
  // A newer launcher, on a screen of its own over the whole window: our logo, what is new
  // about it in a few words, and one button that downloads it, installs it and starts it again.
  // Beside it, or under it on a tall window, the list of what the update changes; until
  // that is there the words have the middle. The button becomes the download's bar. The same screen on Android and on a desktop; the wave
  // under the words and the page fading out are App.svelte's. When it stops, it says why and that the launcher is unchanged. A copy that cannot update itself (the browser preview's
  // ?download) is sent to the release.
  // On the other channel than the launcher's (Settings) it switches to that channel's build, also an
  // older one: a development build going back to the release. A release whose build for this
  // system failed is announced, with nothing to download until a fixed build or the next release.
  import { untrack } from "svelte";
  import { cubicInOut, cubicOut, quintOut } from "svelte/easing";
  import { fade, fly } from "svelte/transition";

  import { api, type AppInfo, onAndroid } from "$lib/api";
  import { app, saveConfig } from "$lib/app.svelte";
  import { reduced } from "$lib/motion";
  import { modal } from "$lib/portal";
  import { day, when } from "$lib/reports";
  import { follow } from "$lib/updateMotion";
  import {
    buildTime,
    channelName,
    installUpdate,
    putOffUpdate,
    releaseNumber,
    updateChanges,
    versionLabel,
  } from "$lib/updates";

  import BareBar from "./BareBar.svelte";
  import Logo from "./Logo.svelte";
  import UpdateChanges from "./UpdateChanges.svelte";

  let stage = $state<"idle" | "downloading" | "installing" | "ready" | "failed">("idle");
  let percent = $state(0);
  let done = $state(0);
  let total = $state(0);
  let error = $state("");
  // Android's installer takes over once the package is downloaded: the launcher waits on nothing.
  const busy = $derived(
    stage === "downloading" || stage === "installing" || (stage === "ready" && !onAndroid),
  );
  const open = $derived(app.showUpdateModal && !!app.update);

  const SYSTEM_NAMES: Record<AppInfo["platform"], string> = {
    linux: "Linux",
    macos: "macOS",
    windows: "Windows",
    android: "Android",
    ios: "iOS",
  };
  const systemName = $derived(app.info ? SYSTEM_NAMES[app.info.platform] : "your system");

  /** "Today" and "Yesterday" inside a sentence; a month keeps its capital. */
  const inside = (text: string) => text.replace(/^(Today|Yesterday)/, (d) => d.toLowerCase());
  const megabytes = (bytes: number) => Math.round(bytes / 1e6);

  // ---- the words ---------------------------------------------------------------------------

  const update = $derived(app.update);
  /** A build of a branch goes by its commit, a release by its number. */
  const name = $derived(update ? update.commit || versionLabel(update.version) : "");
  const over = $derived.by(() => {
    if (!update) return "";

    return update.commit ? `Development · ${releaseNumber(update.version)}` : "Stable";
  });
  /** When it came out and how much there is to download, as far as they are known. */
  const facts = $derived.by(() => {
    const out = update?.publishedAt ? new Date(update.publishedAt).getTime() / 1000 : NaN;

    return [
      Number.isNaN(out) ? "" : inside(when(out)),
      update?.size ? `${megabytes(update.size)} MB` : "",
    ]
      .filter(Boolean)
      .map((fact) => ` · ${fact}`)
      .join("");
  });
  const have = $derived.by(() => {
    const info = app.info;

    if (!info) return "";
    const made = buildTime(info.version);
    const from = made === null ? "" : ` from ${inside(day(made / 1000))}`;

    return `You have ${info.commit ?? versionLabel(info.version)}${from}`;
  });
  const offer = $derived.by(() => {
    if (update?.missingBuild) return "New launcher on its way";

    return update?.switchTo ? `Switch to ${channelName(update.switchTo)}` : "New launcher";
  });
  const title = $derived.by(() => {
    if (stage === "failed") return "Update stopped";
    if (stage === "downloading") return "Updating";
    if (stage === "installing") return "Installing";
    if (stage === "ready") return onAndroid ? "Confirm the update" : "Restarting";

    return offer;
  });
  const note = $derived.by(() => {
    if (stage === "failed") return `${error}. Your launcher is unchanged.`;

    if (stage === "downloading") {
      return onAndroid
        ? "Keep the launcher open while it downloads"
        : "Keep the launcher open until it restarts";
    }

    if (stage === "ready" && onAndroid) return "Android's installer asks you to confirm";
    if (busy) return "Your games, saves and mods are kept";

    if (update?.missingBuild) {
      return `The build for ${systemName} did not complete. Nothing is wrong on your side. The update is offered here as soon as it is fixed.`;
    }

    if (update && !update.canInstallDirectly) {
      // Android installs no older version over a newer one (updates.ts, checkForUpdate).
      return update.switchTo && onAndroid
        ? "Android cannot install an older version over this one. Download it, uninstall this launcher (keep its data when Android asks), then install the download."
        : `This copy cannot update itself. ${have}.`;
    }

    return have;
  });

  // ---- what it changes ----------------------------------------------------------------------

  let found = $state.raw<Awaited<ReturnType<typeof updateChanges>> & { version: string }>();
  /** Kept while the same update is found again, so an open screen stays as it is. */
  const changes = $derived(found && found.version === update?.version ? found : null);

  // Asked for as soon as an update is found, so the list is there when the screen opens.
  $effect(() => {
    const info = untrack(() => app.info);
    let current = true;

    if (update && info) {
      const { version } = update;

      void updateChanges(update, info).then((answer) => {
        if (current) found = { ...answer, version };
      });
    }

    return () => {
      current = false;
    };
  });

  // ---- the bar -----------------------------------------------------------------------------

  /** The main button's share of the row, in percent; the bar starts from it. */
  const share = $derived.by(() => {
    if (update?.missingBuild) return 100;

    return update?.canInstallDirectly ? 58 : 68;
  });
  /** The whole download: as it says itself, or as the check found it. */
  const whole = $derived(total > 0 ? total : (update?.size ?? 0));
  const unknown = $derived(stage === "downloading" && whole === 0);
  /** Where the gold should end: the button's edge, or how far the download is. */
  const goal = $derived.by(() => {
    if (!busy) return share;
    if (stage !== "downloading" || unknown) return 100;

    return total ? percent : (done / whole) * 100;
  });
  /** How fast the gold follows `goal`. Followed twice, so it starts softly too. */
  const PACE = 8;
  let shown = $state(58);
  let mid = 58;
  let frame = 0;

  $effect.pre(() => {
    if (!open) return;
    // Opened again after a failure or after Android's installer: from the start.
    stage = "idle";
    shown = mid = untrack(() => share);
  });

  $effect(() => {
    if (reduced || !open) {
      shown = mid = goal;

      return;
    }

    if (frame || Math.abs(goal - mid) < 0.05) return;
    let last = performance.now();
    const step = (now: number) => {
      const dt = Math.min(0.05, Math.max(0, now - last) / 1000);

      last = now;
      mid = follow(mid, goal, dt, PACE);
      shown = follow(shown, mid, dt, PACE);

      if (Math.abs(goal - shown) < 0.05 && Math.abs(goal - mid) < 0.05) {
        shown = mid = goal;
        frame = 0;
      } else frame = requestAnimationFrame(step);
    };

    frame = requestAnimationFrame(step);
  });

  /** The numbers on the bar go with its gold, never ahead of the download. */
  const counted = $derived(Math.min(shown, goal));
  const left = $derived.by(() => {
    if (stage === "installing" && shown > 99.5) return "Installing…";
    if (stage === "ready") return "Installed";

    return unknown ? "Downloading…" : `${Math.round(counted)} %`;
  });
  const right = $derived.by(() => {
    if (stage === "ready" || (stage === "installing" && shown > 99.5)) return "";
    if (unknown) return `${megabytes(done)} MB`;

    return whole ? `${megabytes((counted / 100) * whole)} of ${megabytes(whole)} MB` : "";
  });

  // ---- what the buttons do -----------------------------------------------------------------

  /** A switch found by Settings' "Check now" before the channel was saved: saved now, or the
   *  switched launcher would be offered the other channel's build back at its next start. */
  async function keepChannel(): Promise<boolean> {
    const switchTo = update?.switchTo;

    if (!switchTo || !app.config || app.config.updateChannel === switchTo) return true;

    return saveConfig({ ...app.config, updateChannel: switchTo });
  }

  async function download() {
    const url = update?.url;

    if (url && (await keepChannel())) void api.openUrl(url);
  }

  async function install() {
    if (busy || !(await keepChannel())) return;
    // The button goes: the focus stays on the screen.
    dialog?.focus();
    percent = done = total = 0;
    stage = "downloading";

    try {
      await installUpdate((p) => {
        stage = p.stage;
        percent = p.percent;
        done = p.downloadedBytes;
        total = p.totalBytes;
      });
    } catch (e) {
      stage = "failed";
      error = (e instanceof Error ? e.message : String(e))
        .replace(/^./, (c) => c.toUpperCase())
        .replace(/\.$/, "");
    }
  }

  /** "Later": the screen does not open by itself again for this version for a while (updates.ts). */
  function close() {
    if (busy) return;
    if (update) putOffUpdate(update.version);
    app.showUpdateModal = false;
  }

  function onkeydown(e: KeyboardEvent) {
    if (open && e.key === "Escape") close();
  }

  // ---- how it comes and goes ---------------------------------------------------------------

  let dialog = $state<HTMLElement | null>(null);
  let noteHeight = $state(0);
  /** The size of the words, which the list goes beside or under. */
  let wide = $state(0);
  let tall = $state(0);
  const time = (ms: number) => (reduced ? 0 : ms);
  /** The words come in one line after the other. */
  const line = (i: number) => ({
    y: 28,
    duration: time(800),
    delay: time(120 + i * 55),
    easing: quintOut,
  });
  const gone = { y: 20, duration: time(320), easing: cubicInOut };
  /** One text gives way to the next in its place. */
  const next = { y: 10, duration: time(550), easing: quintOut };
  const before = { duration: time(250), easing: cubicOut };
</script>

<svelte:window {onkeydown} />

{#snippet numbers()}
  <span>{left}</span><span>{right}</span>
{/snippet}

{#snippet glyph(key: "A" | "B")}
  {#if onAndroid}<span class="glyph" aria-hidden="true">{key}</span>{/if}
{/snippet}

{#if open}
  <div
    class={["over-all launcher-gold", { listed: changes?.list.length }]}
    style={`--wide: ${wide}px; --tall: ${tall}px`}
    role="presentation"
    {@attach modal}
  >
    <div
      class="screen"
      role="dialog"
      aria-modal="true"
      aria-labelledby="update-title"
      tabindex="-1"
      bind:this={dialog}
      out:fade={{ duration: time(400), easing: cubicInOut }}
    >
      <div class="info" bind:clientWidth={wide} bind:clientHeight={tall}>
        <div class="brand" in:fly={line(0)} out:fly={gone}>
          <Logo label="" hat={app.config?.christmasTheme} />
        </div>
        <p class="over" in:fly={line(1)} out:fly={gone}>{over}</p>
        <h2 id="update-title" style:--letters={offer.length} in:fly={line(2)} out:fly={gone}>
          <!-- The offer keeps its room, so the screen stays still as the title changes. -->
          <span class="room" aria-hidden="true">{offer}</span>
          {#key title}<span class="now" in:fly={next} out:fade={before}>{title}</span>{/key}
        </h2>
        <p class="facts" style:--letters={(name + facts).length} in:fly={line(3)} out:fly={gone}>
          <b>{name}</b>{facts}
        </p>
        <div
          class="note"
          in:fly={line(4)}
          out:fly={gone}
          style:height={noteHeight ? `${noteHeight}px` : "1.5em"}
        >
          <span class="room" aria-hidden="true">{have}</span>
          {#key note}
            <p
              class={["now", { failed: stage === "failed" }]}
              role={stage === "failed" ? "alert" : "status"}
              bind:clientHeight={noteHeight}
              in:fly={next}
              out:fade={before}
            >
              {note}
            </p>
          {/key}
        </div>

        <div
          class={["acts", { busy }]}
          style={`--gold-end: ${100 - shown}%; --share: ${share}%`}
          in:fly={line(5)}
          out:fly={gone}
        >
          <div
            class="groove"
            role={busy ? "progressbar" : undefined}
            aria-label={busy ? "Update" : undefined}
            aria-valuenow={busy && !unknown ? Math.round(goal) : undefined}
          >
            <div class="numbers light">{@render numbers()}</div>
          </div>
          <div class={["fill", { unknown }]}></div>
          <div class="numbers dark" aria-hidden="true">{@render numbers()}</div>
          {#if !busy}
            <div
              class="buttons"
              in:fade={{ duration: time(300) }}
              out:fade={{ duration: time(300) }}
            >
              {#if update?.missingBuild}
                <button class="btn-primary" onclick={close}>{@render glyph("A")}OK</button>
              {:else}
                {#if update?.canInstallDirectly}
                  <button class="btn-primary" onclick={() => void install()}>
                    {@render glyph("A")}{stage === "failed"
                      ? "Try again"
                      : update.switchTo
                        ? "Switch"
                        : "Update"}
                  </button>
                {:else}
                  <button class="btn-primary" onclick={() => void download()}>
                    {@render glyph("A")}Download it yourself
                  </button>
                {/if}
                <button class="later" onclick={close}>{@render glyph("B")}Later</button>
              {/if}
            </div>
          {/if}
          {#if stage === "failed"}
            <button
              class="yourself"
              onclick={() => void download()}
              in:fly={next}
              out:fade={before}
            >
              Download it yourself
            </button>
          {/if}
        </div>
      </div>
      {#if changes?.list.length}
        <div class="changes">
          <div
            in:fade={{ duration: time(900), delay: time(300), easing: cubicOut }}
            out:fade={{ duration: time(250) }}
          >
            <UpdateChanges list={changes.list} all={changes.all} />
          </div>
        </div>
      {/if}
    </div>
    <!-- The window's own buttons, over the screen. -->
    {#if !onAndroid}<BareBar />{/if}
  </div>
{/if}

<style>
  .over-all {
    position: fixed;
    inset: 0;
    z-index: 100;
    /* Everything on it scales with the window: one --u is a pixel of the design's own size (a
       window of 1280 x 760, a phone of 960 x 540). It grows about half as fast as the window, so a
       big screen gets more room rather than huge letters. */
    --u: clamp(0.8px, 0.45px + 0.55 * min(100vw / 1280, 100vh / 760), 1.8px);
    --title: calc(34 * var(--u));
    --words: calc(15 * var(--u));
    --small: max(12px, 13 * var(--u));
    --label: max(11px, 11 * var(--u));
    --act: max(40px, 40 * var(--u));
    --side: 24px;
    --logo: calc(34 * var(--u));
    --apart: calc(28 * var(--u));
    --room: calc(100vw - 2 * var(--side));
    /* The list of changes: its distance from the words, its size, and how far the two move out of
       each other's way (`translate`) from the middle, where the words are without it. */
    --between: calc(64 * var(--u));
    --list-w: min(360 * var(--u), 100vw - 2 * var(--side) - var(--wide) - var(--between));
    --list-h: min(320 * var(--u), 56vh);
    --words-by: calc((var(--list-w) + var(--between)) / -2) 0;
    --list-by: calc((var(--wide) + var(--between)) / 2) 0;
  }

  .listed {
    --room: calc(100vw - 2 * var(--side) - var(--between) - 200px);
  }

  :global(html[data-platform="android"]) .over-all {
    --u: clamp(0.8px, 0.45px + 0.55 * min(100vw / 960, 100vh / 540), 1.8px);
    --title: calc(32 * var(--u));
    --words: calc(15 * var(--u));
    --small: max(12px, 13 * var(--u));
    --label: max(11px, 12 * var(--u));
    --act: max(44px, 44 * var(--u));
  }

  /* A window taller than wide: a phone's sizes. */
  @media (max-aspect-ratio: 1/1) {
    .over-all,
    :global(html[data-platform="android"]) .over-all {
      --u: clamp(0.8px, 0.45px + 0.55 * min(100vw / 390, 100vh / 720), 1.8px);
      --title: calc(32 * var(--u));
      --words: calc(15 * var(--u));
      --small: max(12px, 13 * var(--u));
      --label: max(11px, 12 * var(--u));
      --act: max(44px, 44 * var(--u));
      /* The list is under the words, and ends where the wave begins. */
      --room: calc(100vw - 2 * var(--side));
      --between: calc(36px + 20 * var(--u));
      --list-w: min(340 * var(--u), 100vw - 2 * var(--side));
      --list-h: min(300 * var(--u), 66vh - var(--tall) - var(--between));
      --words-by: 0 calc((var(--list-h) + var(--between)) / -2);
      --list-from: flex-start;
      --list-by: 0 calc((var(--tall) + var(--between)) / 2);
    }
  }

  /* A phone on its side has little height: less air. */
  @media (max-height: 440px) {
    .over-all,
    :global(html[data-platform="android"]) .over-all {
      --side: 12px;
      --logo: calc(28 * var(--u));
      --apart: calc(16 * var(--u));
      --between: calc(32 * var(--u));
    }
  }

  .screen {
    position: absolute;
    inset: 0;
    display: flex;
    align-items: safe center;
    justify-content: safe center;
    /* A little above the middle: the wave has the foot of the window (WaveBackdrop.svelte). */
    padding: var(--side) var(--side) 14vh;
    overflow: hidden auto;
  }

  .screen:focus {
    outline: none;
  }

  .info {
    flex: none;
    width: max-content;
    min-width: min(290 * var(--u), var(--room));
    max-width: var(--room);
    text-align: center;
    transition: translate 0.9s cubic-bezier(0.22, 1, 0.36, 1);
  }

  .listed .info {
    translate: var(--words-by);
  }

  /* Its middle on the words' own. */
  .changes {
    position: absolute;
    top: calc((100% - 14vh + var(--side)) / 2);
    left: 50%;
    width: var(--list-w);
    height: var(--list-h);
    margin: calc(var(--list-h) / -2) 0 0 calc(var(--list-w) / -2);
    translate: var(--list-by);
  }

  .changes > div {
    display: flex;
    flex-direction: column;
    justify-content: var(--list-from, center);
    height: 100%;
  }

  .brand {
    margin-bottom: var(--apart);
    color: var(--amber);
  }

  .brand :global(svg) {
    display: block;
    width: auto;
    height: var(--logo);
    margin: 0 auto;
  }

  .info :is(h2, p) {
    margin: 0;
  }

  .over {
    font-size: var(--label);
    font-weight: 600;
    letter-spacing: 0.1em;
    text-transform: uppercase;
    color: var(--soft);
  }

  h2 {
    position: relative;
    margin-top: calc(10 * var(--u)) !important;
    font-size: min(var(--title), var(--room) / (var(--letters) * 0.56));
    font-weight: 600;
    line-height: 1.1;
    white-space: nowrap;
    color: var(--text);
  }

  .room {
    visibility: hidden;
  }

  .now {
    position: absolute;
    inset: 0 0 auto;
  }

  /* On one line, always: a long one (`--letters`) is drawn smaller where it has no room. */
  .facts {
    margin-top: calc(10 * var(--u)) !important;
    font-size: min(var(--words), var(--room) / (var(--letters) * 0.54));
    line-height: 1.5;
    white-space: nowrap;
    color: var(--soft);
  }

  .facts b {
    font-weight: 600;
    color: var(--text);
  }

  /* As tall as its text, easing from one to the next. */
  .note {
    position: relative;
    margin-top: 3px;
    font-size: var(--small);
    line-height: 1.5;
    color: var(--dim);
    transition: height 0.5s var(--ease);
  }

  .note .room {
    display: block;
    height: 0;
    white-space: nowrap;
  }

  .note .failed {
    color: var(--err);
  }

  /* As wide as the line above it. The gold is the button first, then the download's bar. */
  .acts {
    position: relative;
    height: var(--act);
    margin-top: calc(var(--apart) * 0.85);
    font-size: var(--small);
  }

  .groove,
  .fill,
  .numbers,
  .buttons {
    position: absolute;
    inset: 0;
    border-radius: var(--radius-sm);
  }

  .groove {
    background: color-mix(in srgb, var(--amber) 16%, var(--ink-deep));
    opacity: 0;
    transition: opacity 0.4s linear;
  }

  .busy .groove {
    opacity: 1;
  }

  .fill {
    background: var(--amber);
    clip-path: inset(0 var(--gold-end) 0 0 round var(--radius-sm));
    transition: background-color 0.15s;
  }

  /* No total: a piece of it goes to and fro. */
  .fill.unknown {
    animation: to-and-fro 1.4s ease-in-out infinite alternate;
  }

  @keyframes to-and-fro {
    from {
      clip-path: inset(0 70% 0 0 round var(--radius-sm));
    }
    to {
      clip-path: inset(0 0 0 70% round var(--radius-sm));
    }
  }

  .numbers {
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding: 0 calc(18 * var(--u));
    font-weight: 600;
    font-variant-numeric: tabular-nums;
    white-space: nowrap;
    opacity: 0;
    transition: opacity 0.3s linear;
  }

  .busy .numbers {
    opacity: 1;
    transition-delay: 0.15s;
  }

  .light {
    color: var(--gold);
  }

  /* The same words in dark ink, only where the gold is under them. */
  .dark {
    color: var(--bar-ink-deep);
    clip-path: inset(0 var(--gold-end) 0 0);
  }

  .unknown + .dark {
    visibility: hidden;
  }

  .buttons {
    display: flex;
    gap: 10px;
  }

  .buttons button {
    justify-content: center;
    gap: calc(10 * var(--u));
    height: 100%;
    padding: 0 calc(12 * var(--u));
    font-size: inherit;
    font-weight: 600;
    white-space: nowrap;
  }

  /* Its gold is the bar's (.fill), so the button itself has none. */
  .btn-primary {
    flex: 0 0 var(--share);
    background: transparent !important;
    box-shadow: none;
    color: var(--bar-ink-deep);
  }

  .later {
    flex: 1;
    min-width: 0;
    /* A step lighter than the page, as on Games: it lies on the wave's glow. */
    background: var(--control-card);
    color: var(--text);
  }

  .acts:has(.btn-primary:active) .fill {
    filter: brightness(0.88);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .acts:has(.btn-primary:hover) .fill {
      background: var(--gold);
    }
  }

  .glyph {
    flex: none;
    display: inline-grid;
    place-items: center;
    width: calc(22 * var(--u));
    height: calc(22 * var(--u));
    border-radius: 50%;
    background: color-mix(in srgb, var(--text) 14%, transparent);
    color: var(--text);
    font-size: calc(11 * var(--u));
    font-weight: 800;
    line-height: 1;
  }

  .btn-primary .glyph {
    background: var(--bar-ink-deep);
    color: var(--amber);
  }

  /* Under the buttons without moving them. */
  .yourself {
    position: absolute;
    inset: calc(100% + 6px) 0 auto;
    justify-content: center;
    padding: 6px 0;
    background: none !important;
    font-size: var(--small);
    font-weight: 500;
    color: var(--soft);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .yourself:hover {
      color: var(--gold);
    }
  }
</style>
