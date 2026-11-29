<script module lang="ts">
  /** The last count read for each version: shown at once when the page comes back, which read it
   *  again and blinked the number in. */
  const lastCount: Record<string, number | null> = {};
</script>

<script lang="ts">
  // Whether Play brings the mods (config.playWithMods): one switch button, lit while it is on, with
  // how many mods are on. In the desktop's game page row and beside the disc on Android's Games
  // (X turns it there).
  import type { VersionView } from "$lib/api";
  import { app } from "$lib/app.svelte";
  import { supports } from "$lib/capabilities";
  import { modsOnCount, setWithMods } from "$lib/gameMenu.svelte";
  import { WITH_MODS } from "$lib/modsText";

  import Icon from "./Icon.svelte";

  let { version, setUp }: { version: VersionView; setUp: boolean } = $props();

  const on = $derived(app.config?.playWithMods ?? false);

  /** How many mods are on for the game; null until read (or where they cannot be). */
  let count = $state<number | null>(null);
  /** The last number worth showing: it stays while the badge folds away, so it does not empty first. */
  let last = $state(0);
  const shown = $derived(on && count !== null && count > 0);
  const text = $derived(last > 99 ? "99+" : String(last));

  $effect(() => {
    if (count !== null && count > 0) last = count;
  });
  $effect(() => {
    const target = version;

    count = lastCount[target.key] ?? null;
    if (!setUp) return;
    let current = true;

    void modsOnCount(target).then((n) => {
      lastCount[target.key] = n;
      if (current) count = n;
    });

    return () => {
      current = false;
    };
  });
</script>

<!-- One button that is the switch: the puzzle piece and "Mods", and, while mods are on, how many. The
     number's room opens and closes with the width, so the button grows smoothly, not in a jump. -->
<button
  type="button"
  class="with-mods"
  class:on
  role="switch"
  aria-checked={on}
  aria-label={WITH_MODS.label}
  disabled={!supports(app.info, "mods")}
  title={WITH_MODS.hint}
  onclick={() => void setWithMods(!on)}
>
  <Icon name="mods" size={18} />
  <!-- Both words in one cell, the wider sets the width: a press changes the word, not the size. -->
  <span class="word" aria-hidden="true">
    <span class:hidden={on}>{WITH_MODS.enable}</span>
    <span class:hidden={!on}>{WITH_MODS.disable}</span>
  </span>
  <span class="room" class:shown>
    <span class="clip"><span class="badge" aria-hidden={!shown}>{text}</span></span>
  </span>
</button>

<style>
  .with-mods {
    display: inline-flex;
    align-items: center;
    gap: 10px;
    margin: 0;
    padding: 0 16px;
    height: 44px;
    border-radius: var(--radius-sm);
    background: var(--control);
    color: var(--soft);
    font-size: 0.9375rem;
    font-weight: 600;
    white-space: nowrap;
    transition:
      background var(--fast) var(--ease),
      color var(--fast) var(--ease);
  }

  .with-mods :global(svg) {
    flex: none;
  }

  /* On: the tint of a control that is on, the piece in the accent. */
  .with-mods.on {
    background: var(--on-fill);
    color: var(--text);
  }

  .with-mods.on :global(svg) {
    color: var(--amber);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .with-mods.on:hover:not(:disabled) {
      background: var(--on-fill-hi);
    }
  }

  .word {
    display: grid;
  }

  .word > span {
    grid-area: 1 / 1;
  }

  .word > .hidden {
    visibility: hidden;
  }

  /* The badge's room is 0 wide until there is a number: 0fr to 1fr moves the button's width with it. */
  .room {
    display: grid;
    grid-template-columns: 0fr;
    margin-left: -10px;
    transition:
      grid-template-columns var(--medium) var(--ease),
      margin-left var(--medium) var(--ease);
  }

  .room.shown {
    grid-template-columns: 1fr;
    margin-left: 0;
  }

  .clip {
    min-width: 0;
    overflow: hidden;
  }

  .badge {
    display: block;
    min-width: 1.5em;
    padding: 2px 7px;
    border-radius: 999px;
    background: var(--amber);
    color: var(--bar-ink-deep);
    font-size: 0.75rem;
    font-weight: 700;
    line-height: 1.3;
    text-align: center;
    font-variant-numeric: tabular-nums;
    opacity: 0;
    transition: opacity var(--medium) var(--ease);
  }

  .room.shown .badge {
    opacity: 1;
  }

  @media (prefers-reduced-motion: reduce) {
    .room,
    .badge {
      transition: none;
    }
  }
</style>
