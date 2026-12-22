<script lang="ts">
  // The window buttons of the launcher's title bar (titleBar.svelte.ts), drawn as each system
  // draws its own, so that the bar does not look like an app's: Windows 11's caption buttons
  // (46 × 32 px at the window's top, red Close), GNOME's round buttons (libadwaita's
  // headerbar), and macOS' traffic lights. In the macOS app the system keeps its own buttons,
  // moved into the bar (src-tauri/src/title_bar.rs): this leaves room for them, and draws them only
  // in the browser preview. The glyphs are drawn here, on each system's grid.
  // `side`: the bar's start (left in a left to right language) or its end.
  import { api, inTauri, type WindowAction } from "$lib/api";
  import type { WindowButton } from "$lib/generated/WindowButton";
  import { customBar, titleBar } from "$lib/titleBar.svelte";

  let { side }: { side: "start" | "end" } = $props();

  const view = $derived(customBar() ? titleBar.view : null);
  // macOS keeps its room in full screen, folded, so that the logo glides to it and back.
  const mac = $derived(
    titleBar.view?.custom && titleBar.view.platform === "macos" && side === "start",
  );
  const buttons = $derived<WindowButton[]>(view ? view.layout[side] : []);
  const kind = $derived(view?.platform === "linux" ? "gnome" : (view?.platform ?? null));

  const LABELS: Record<WindowButton, string> = {
    minimize: "Minimize",
    maximize: "Maximize",
    close: "Close",
  };
  const label = (button: WindowButton) =>
    button === "maximize" && titleBar.maximized ? "Restore" : LABELS[button];

  // The browser preview's pictures: ?hover=<button> and ?pressed=<button> hold a state.
  const params = new URLSearchParams(typeof location === "undefined" ? "" : location.search);
  const held = (button: WindowButton, state: "hover" | "pressed") => params.get(state) === button;

  // Windows 11 opens its snap layouts over a maximize button the pointer rests on.
  let snapTimer: ReturnType<typeof setTimeout> | undefined;
  function enter(button: WindowButton) {
    if (button !== "maximize" || kind !== "windows" || !view?.windows11 || titleBar.maximized)
      return;
    snapTimer = setTimeout(() => void api.windowControl("snap"), 600);
  }
  function leave() {
    clearTimeout(snapTimer);
  }
  function press(button: WindowButton) {
    leave();
    void api.windowControl(button satisfies WindowAction);
  }
</script>

{#if mac}
  {#if inTauri}
    <!-- The system's own buttons sit here. -->
    <span class={["lights-room", { folded: titleBar.fullscreen }]} aria-hidden="true"></span>
  {:else}
    <span class={["lights", { folded: titleBar.fullscreen, "hover-all": params.has("hover") }]}>
      {#each titleBar.view?.layout.start ?? [] as button (button)}
        <button
          class={[`light ${button}`, { "held-press": held(button, "pressed") }]}
          tabindex="-1"
          aria-label={label(button)}
          onclick={() => {
            press(button);
          }}
        >
          <svg viewBox="0 0 12 12" width="12" height="12" aria-hidden="true">
            {#if button === "close"}
              <path d="M3.5 3.5l5 5M8.5 3.5l-5 5" />
            {:else if button === "minimize"}
              <path d="M2.75 6h6.5" />
            {:else}
              <path class="fill" d="M3.4 3.4h3.8L3.4 7.2zM8.6 8.6H4.8l3.8-3.8z" />
            {/if}
          </svg>
        </button>
      {/each}
    </span>
  {/if}
{:else if kind && buttons.length > 0}
  <span class={[`controls ${kind} ${side}`, { win10: kind === "windows" && !view?.windows11 }]}>
    {#each buttons as button (button)}
      <button
        class={[
          `control ${button}`,
          { "held-hover": held(button, "hover"), "held-press": held(button, "pressed") },
        ]}
        tabindex="-1"
        aria-label={label(button)}
        title={kind === "windows" ? label(button) : undefined}
        onclick={() => {
          press(button);
        }}
        onpointerenter={() => {
          enter(button);
        }}
        onpointerleave={leave}
      >
        {#if kind === "windows"}
          <!-- Windows' 10 px glyphs, 1 px lines. -->
          <svg viewBox="0 0 10 10" width="10" height="10" aria-hidden="true">
            {#if button === "minimize"}
              <path d="M0 5.5h10" />
            {:else if button === "maximize" && titleBar.maximized}
              <rect x="0.5" y="2.5" width="7" height="7" rx="1" />
              <path d="M2.5 2.5v-1a1 1 0 0 1 1-1h5a1 1 0 0 1 1 1v5a1 1 0 0 1-1 1h-1" />
            {:else if button === "maximize"}
              <rect x="0.5" y="0.5" width="9" height="9" rx="1" />
            {:else}
              <path d="M0.35 0.35l9.3 9.3M9.65 0.35l-9.3 9.3" />
            {/if}
          </svg>
        {:else}
          <!-- GNOME's 16 px symbolic icons, in a 24 px circle. -->
          <span class="circle">
            <svg viewBox="0 0 16 16" width="16" height="16" aria-hidden="true">
              {#if button === "minimize"}
                <path class="fill" d="M4 10h8v2H4z" />
              {:else if button === "maximize" && titleBar.maximized}
                <path class="fill" d="M5 5h6v6H5zm2 2v2h2V7z" />
              {:else if button === "maximize"}
                <path class="fill" d="M4 4h8v8H4zm2 2v4h4V6z" />
              {:else}
                <path class="stroke" d="M5 5l6 6M11 5l-6 6" />
              {/if}
            </svg>
          </span>
        {/if}
      </button>
    {/each}
  </span>
{/if}

<style>
  /* Common: no fill, no edge, no lift of the launcher's own buttons. */
  .control,
  .light {
    all: unset;
    box-sizing: border-box;
    display: grid;
    place-items: center;
    cursor: default;
    -webkit-tap-highlight-color: transparent;
  }

  svg {
    display: block;
    fill: none;
    stroke: currentColor;
    overflow: visible;
  }

  /* ---- Windows 11 ---- */
  /* At the end of the bar, against the window's top right corner, 46 × 32 px as Windows 11's
     standard caption buttons (user decision: the bar's full height looked too square). */
  .windows {
    display: flex;
    align-self: flex-start;
    margin-inline-end: -18px;
  }

  .windows .control {
    width: 46px;
    height: 32px;
    color: var(--system-glyph);
    background: transparent;
    transition:
      background-color 83ms linear,
      color 83ms linear;
  }

  .windows svg {
    stroke-width: 1px;
    shape-rendering: crispEdges;
  }

  .windows .close svg {
    shape-rendering: geometricPrecision;
  }

  /* Windows 10 drew square glyphs. */
  .win10 rect {
    rx: 0;
  }

  /* No dimming press of the launcher's own buttons (app.css). */
  .controls .control:active {
    filter: none;
  }

  /* A window not in front: grey glyphs, white again under the pointer. */
  :global(html[data-window-inactive]) .windows .control {
    color: rgb(255 255 255 / 0.3628);
  }

  .windows .control.held-hover {
    background: rgb(255 255 255 / 0.0605);
    color: var(--system-glyph);
  }

  .windows .close.held-hover {
    background: var(--windows-close);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .windows .control:hover {
      background: rgb(255 255 255 / 0.0605);
      color: var(--system-glyph);
    }

    :global(html:where(:not([data-input="pad"]))) .windows .close:hover {
      background: var(--windows-close);
    }
  }

  .windows .control:active,
  .windows .control.held-press {
    background: rgb(255 255 255 / 0.0419);
    color: rgb(255 255 255 / 0.786);
  }

  .windows .close:active,
  .windows .close.held-press {
    background: color-mix(in srgb, var(--windows-close) 90%, transparent);
    color: rgb(255 255 255 / 0.7);
  }

  /* ---- GNOME ---- */
  /* libadwaita's windowcontrols: 34 px buttons (a 24 px circle and 5 px around it), 3 px apart,
     7 px from the window's edge. */
  .gnome {
    display: flex;
    gap: 3px;
  }

  .gnome.end {
    margin-inline-end: -11px;
  }

  .gnome.start {
    margin-inline-start: -11px;
  }

  .gnome .control {
    width: 34px;
    height: 34px;
    color: var(--system-glyph);
  }

  .circle {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border-radius: 50%;
    background-color: rgb(255 255 255 / 0.1);
    transition: background-color 200ms cubic-bezier(0.25, 0.46, 0.45, 0.94);
  }

  .gnome .fill {
    fill: currentColor;
    stroke: none;
  }

  .gnome .stroke {
    stroke-width: 2px;
    stroke-linecap: round;
  }

  .gnome .control.held-hover .circle {
    background-color: rgb(255 255 255 / 0.15);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .gnome .control:hover .circle {
      background-color: rgb(255 255 255 / 0.15);
    }
  }

  .gnome .control:active .circle,
  .gnome .control.held-press .circle {
    background-color: rgb(255 255 255 / 0.3);
  }

  /* A window not in front: its headerbar's content at half strength. */
  .gnome {
    transition: filter 200ms ease-out;
  }

  :global(html[data-window-inactive]) .gnome {
    filter: opacity(0.5);
  }

  /* ---- macOS ---- */
  /* The system's buttons: 20 px from the left, 12 px each, 8 px apart (title_bar.rs). */
  .lights-room,
  .lights {
    flex: none;
    width: 72px;
    margin-inline-start: -18px;
    /* Opens and folds with macOS' own full screen move (about half a second). */
    transition:
      width var(--slow) var(--ease),
      margin var(--slow) var(--ease),
      opacity var(--medium) var(--ease);
  }

  /* Full screen: no room left, and the header's gap after it taken back too. */
  .lights-room.folded,
  .lights.folded {
    width: 0;
    margin-inline-start: 0;
    margin-inline-end: -22px;
    padding: 0;
    overflow: hidden;
    opacity: 0;
  }

  .lights {
    display: flex;
    gap: 8px;
    padding-inline-start: 20px;
    box-sizing: border-box;
  }

  .light {
    width: 12px;
    height: 12px;
    border-radius: 50%;
    box-shadow: inset 0 0 0 0.5px rgb(0 0 0 / 0.2);
  }

  .light svg {
    opacity: 0;
    stroke-width: 1.1px;
    stroke-linecap: round;
  }

  .light .fill {
    fill: currentColor;
    stroke: none;
  }

  .light.close {
    background: var(--mac-close);
    color: var(--mac-close-glyph);
  }

  .light.minimize {
    background: var(--mac-minimize);
    color: var(--mac-minimize-glyph);
  }

  .light.maximize {
    background: var(--mac-zoom);
    color: var(--mac-zoom-glyph);
  }

  /* A window not in front: grey buttons, coloured again under the pointer (below). */
  :global(html[data-window-inactive]) .light {
    background: rgb(255 255 255 / 0.18);
    box-shadow: none;
  }

  /* The pointer over any of the three shows all three glyphs, in colour. */
  .lights.hover-all .light svg {
    opacity: 1;
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .lights:hover .light svg {
      opacity: 1;
    }

    :global(html:where(:not([data-input="pad"]))) .lights:hover .light.close {
      background: var(--mac-close);
    }

    :global(html:where(:not([data-input="pad"]))) .lights:hover .light.minimize {
      background: var(--mac-minimize);
    }

    :global(html:where(:not([data-input="pad"]))) .lights:hover .light.maximize {
      background: var(--mac-zoom);
    }
  }

  .light:active,
  .light.held-press {
    filter: brightness(0.8);
  }

  @media (prefers-reduced-motion: reduce) {
    .control,
    .circle,
    .gnome {
      transition: none;
    }
  }
</style>
