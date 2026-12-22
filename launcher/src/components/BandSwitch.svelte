<script lang="ts">
  // A switch button of the game band (Mods, Textures): an icon and what a press does, lit while it
  // is on, with how many of its things are on. Its words change on a press, not its size.
  import type { IconName } from "./Icon.svelte";
  import Icon from "./Icon.svelte";

  let {
    kind,
    icon,
    on,
    count,
    label,
    enable,
    disable,
    hint,
    disabled = false,
    compact = false,
    onclick,
  }: {
    /** A class for the page's own rules (`with-mods`, `with-textures`). */
    kind: string;
    icon: IconName;
    on: boolean;
    /** How many are on; null until read. */
    count: number | null;
    label: string;
    enable: string;
    disable: string;
    hint: string;
    disabled?: boolean;
    /** Only the name (Mods, Textures): the lit icon says whether it is on. For a narrow row. */
    compact?: boolean;
    onclick: () => void;
  } = $props();

  /** The last number worth showing: it stays while the badge folds away, so it does not empty first. */
  let last = $state(0);
  const shown = $derived(on && count !== null && count > 0);
  const text = $derived(last > 99 ? "99+" : String(last));

  $effect(() => {
    if (count !== null && count > 0) last = count;
  });
</script>

<!-- One button that is the switch. The number's room opens and closes with the width, so the button
     grows smoothly, not in a jump. -->
<button
  type="button"
  class={[`${kind} band-switch`, { on }]}
  role="switch"
  aria-checked={on}
  aria-label={label}
  {disabled}
  title={compact ? `${on ? disable : enable}. ${hint}` : hint}
  {onclick}
>
  <Icon name={icon} size={18} />
  <!-- Both words in one cell, the wider sets the width: a press changes the word, not the size. -->
  <span class="word" aria-hidden="true">
    {#if compact}
      <span>{label}</span>
    {:else}
      <span class={{ hidden: on }}>{enable}</span>
      <span class={{ hidden: !on }}>{disable}</span>
    {/if}
  </span>
  <span class={["room", { shown }]}>
    <span class="clip"><span class="badge" aria-hidden={!shown}>{text}</span></span>
  </span>
</button>

<style>
  .band-switch {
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

  .band-switch :global(svg) {
    flex: none;
  }

  /* On: the tint of a control that is on, the piece in the accent. */
  .band-switch.on {
    background: var(--on-fill);
    color: var(--text);
  }

  .band-switch.on :global(svg) {
    color: var(--amber);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .band-switch.on:hover:not(:disabled) {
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
