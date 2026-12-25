<script lang="ts" generics="K extends string">
  // The parts of a dialog (the save editors, the online profile) as a row of tabs, the same tabs as
  // Settings: one part shows at a time. A tab can carry a short count ("3/24") and the editors'
  // amber dot when it has changes; a tab that cannot open now says why on hover.
  import type { Snippet } from "svelte";

  import { tablist } from "$lib/tabs";

  let {
    parts,
    current = $bindable(),
    panel,
    onopen,
    label = "Parts of the save",
    oneRow = false,
    children,
  }: {
    parts: { key: K; label: string; detail?: string; edited?: boolean; locked?: string }[];
    current: K;
    /** The id of the element that shows the open part. */
    panel: string;
    /** Called when a part is opened from the tabs. */
    onopen?: (key: K) => void;
    /** What the tabs are, for a screen reader. */
    label?: string;
    /** Never a second row: a narrow window swipes the tabs sideways. */
    oneRow?: boolean;
    /** At the end of the row, such as a switch that adds a part. */
    children?: Snippet;
  } = $props();
</script>

<div class={["parts", { oneRow }]}>
  <div class="tabs" role="tablist" aria-label={label} {@attach tablist}>
    {#each parts as p (p.key)}
      <button
        role="tab"
        class={{ on: current === p.key }}
        aria-selected={current === p.key}
        aria-controls={panel}
        tabindex={current === p.key ? 0 : -1}
        aria-disabled={!!p.locked}
        title={p.locked}
        onclick={() => {
          if (p.locked) return;
          current = p.key;
          onopen?.(p.key);
        }}
      >
        {p.label}{#if p.detail}<span class="detail">{p.detail}</span>{/if}{#if p.edited}<span
            class="mark"
            role="img"
            aria-label="changed"
          ></span>{/if}
      </button>
    {/each}
  </div>
  {#if children}<div class="extra">{@render children()}</div>{/if}
</div>

<style>
  .parts {
    flex: none;
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 10px 16px;
    padding: 12px 22px;
    border-bottom: 1px solid var(--line);
  }

  /* Settings' tabs (pages/Settings.svelte). */
  .tabs {
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
  }

  .tabs button {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    border: 0;
    background: var(--control);
    padding: 8px 18px;
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--soft);
    transition:
      color var(--fast) var(--ease),
      background var(--fast) var(--ease);
  }

  .tabs button.on {
    background: var(--on-fill);
    color: var(--amber);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .tabs button:hover:not(.on) {
      background: var(--control-hi);
      color: var(--text);
    }
  }

  .tabs button[aria-disabled="true"] {
    opacity: 0.5;
    cursor: not-allowed;
  }

  .tabs button:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .detail {
    font-weight: 500;
    font-size: 0.75rem;
    color: var(--dim);
    font-variant-numeric: tabular-nums;
  }

  .mark {
    width: 6px;
    height: 6px;
    border-radius: 50%;
    background: var(--amber);
  }

  .oneRow .tabs {
    flex-wrap: nowrap;
    overflow-x: auto;
    scrollbar-width: none;
  }

  .oneRow .tabs button {
    flex: none;
    white-space: nowrap;
  }

  /* A short window keeps its height for the save: one row of tabs, swiped sideways. */
  @media (max-height: 640px) {
    .parts {
      flex-wrap: nowrap;
      padding: 8px 22px;
    }

    .tabs {
      flex-wrap: nowrap;
      overflow-x: auto;
      scrollbar-width: none;
    }

    .tabs button {
      flex: none;
      white-space: nowrap;
    }
  }

  .extra {
    margin-left: auto;
    display: flex;
    align-items: center;
    gap: 10px;
    font-size: 0.8125rem;
  }
</style>
