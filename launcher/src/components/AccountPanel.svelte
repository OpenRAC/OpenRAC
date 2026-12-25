<script lang="ts">
  // One screen of the sign-in: a title, the content that scrolls, and a foot that stays in view with
  // what went wrong and the buttons (Back on the left, the main one on the right). Enter presses the
  // main one. A window too low for all three (a phone with its keyboard open) scrolls as a whole.
  import type { Snippet } from "svelte";

  import type { AccountFlow } from "$lib/accountFlow.svelte";
  import { gameArt, hideMissing } from "$lib/media";

  import Icon, { type IconName } from "./Icon.svelte";

  let {
    flow,
    icon,
    title,
    step,
    art = false,
    status = "",
    submit,
    tabs,
    foot,
    children,
  }: {
    flow: AccountFlow;
    icon: IconName;
    title: string;
    /** Which of the four steps of making a player this is. */
    step?: number;
    /** Up Your Arsenal's picture behind the title. */
    art?: boolean;
    /** Said in the foot while nothing is wrong. */
    status?: string;
    /** What the foot's main button does (type="submit"). */
    submit?: () => void;
    /** A row of tabs under the title. */
    tabs?: Snippet;
    foot: Snippet;
    children: Snippet;
  } = $props();
  const STEPS = 4;
  const picture = $derived(art ? gameArt("rac3") : null);
</script>

<form
  class="screen"
  novalidate
  autocomplete="off"
  onsubmit={(event) => {
    event.preventDefault();
    submit?.();
  }}
>
  <header class={{ art: picture, tabbed: tabs }}>
    {#if picture}<img src={picture} alt="" onerror={hideMissing} />{/if}
    <Icon name={icon} size={20} />
    <h2 id="account-title">{title}</h2>
    {#if step}<small>Step {step} of {STEPS}</small>{/if}
  </header>
  {#if step}
    <div class="progress" aria-hidden="true">
      {#each { length: STEPS }, i (i)}<i class={{ done: i < step }}></i>{/each}
    </div>
  {/if}
  {@render tabs?.()}
  <!-- The box scrolls, not the fieldset: Chromium never scrolls one. -->
  <div class="body" data-scroll>
    <fieldset disabled={flow.busy}>{@render children()}</fieldset>
  </div>
  <footer>
    {#if flow.error}
      <p class="problem" role="alert"><Icon name="warn" size={16} />{flow.error}</p>
    {:else if status}
      <p role="status">{status}</p>
    {/if}
    <fieldset class="buttons" disabled={flow.busy}>{@render foot()}</fieldset>
  </footer>
</form>

<style>
  .screen {
    display: flex;
    flex: 1;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
  }

  header {
    position: relative;
    display: flex;
    flex: none;
    align-items: center;
    gap: 10px;
    overflow: hidden;
    padding: 18px 24px;
    border-bottom: 1px solid var(--line);
    background: var(--card-hi);
    color: var(--amber);
  }

  header > :global(svg) {
    position: relative;
    flex: none;
  }

  h2 {
    position: relative;
    flex: 1;
    min-width: 0;
    margin: 0;
    overflow: hidden;
    color: var(--text);
    font-size: 1.125rem;
    font-weight: 600;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  header small {
    flex: none;
    color: var(--soft);
    font-size: 0.8125rem;
    font-variant-numeric: tabular-nums;
  }

  /* The game's picture, as on its page's band: dimmed, and sinking into the dialog. */
  header.art {
    padding-top: clamp(12px, 16dvh, 124px);
    border-bottom: 0;
    background: var(--card);
  }

  header img {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    object-fit: cover;
    object-position: 50% 25%;
    opacity: 0.6;
    mask-image: linear-gradient(to bottom, black 30%, transparent);
  }

  .progress {
    display: flex;
    flex: none;
    gap: 4px;
    padding: 0 24px;
    /* On the header's lower edge: the dialog is no taller for it. */
    height: 3px;
    margin-top: -3px;
  }

  .progress i {
    position: relative;
    flex: 1;
    border-radius: 2px;
    background: var(--ink-deep);
    transition: background var(--medium) var(--ease);
  }

  .progress i.done {
    background: var(--amber);
  }

  .body {
    flex: 1;
    min-height: 0;
    padding: 20px 24px;
    overflow-y: auto;
    overscroll-behavior: contain;
  }

  fieldset {
    min-width: 0;
    margin: 0;
    padding: 0;
    border: 0;
  }

  .body > fieldset {
    display: grid;
    gap: 16px;
    overflow-wrap: anywhere;
  }

  footer {
    display: grid;
    flex: none;
    gap: 12px;
    padding: 16px 24px;
    border-top: 1px solid var(--line);
    background: var(--card-hi);
    --control: var(--control-card-hi);
    --control-hi: color-mix(in srgb, var(--control-card-hi), var(--text) 6%);
  }

  footer p {
    display: flex;
    align-items: flex-start;
    gap: 8px;
    margin: 0;
    color: var(--soft);
    font-size: 0.8125rem;
    line-height: 1.45;
    overflow-wrap: anywhere;
  }

  footer p :global(svg) {
    flex: none;
    margin-top: 1px;
  }

  .problem {
    color: var(--err);
  }

  .buttons {
    display: flex;
    align-items: center;
    justify-content: flex-end;
    gap: 8px;
  }

  .buttons > :global(button) {
    flex: 0 1 auto;
    justify-content: center;
    min-width: 0;
    white-space: nowrap;
  }

  /* The quiet one on the left: its words line up with the text above, not its padding. */
  .buttons > :global(.ghost:first-child) {
    margin-right: auto;
    margin-left: -16px;
  }

  /* ---- what the screens share ---- */

  .body :global(:is(p, h3, ol, ul)) {
    margin: 0;
  }

  .body :global(p) {
    color: var(--body);
    font-size: 0.875rem;
    line-height: 1.5;
  }

  .body :global(small) {
    color: var(--soft);
    font-size: 0.8125rem;
    line-height: 1.45;
  }

  .body :global(h3) {
    color: var(--gold);
    font-size: 0.9375rem;
    font-weight: 600;
  }

  .body :global(label:not(.setting)) {
    color: var(--text);
    font-size: 0.875rem;
    font-weight: 500;
  }

  .body :global(.stack) {
    display: grid;
    gap: 6px;
    min-width: 0;
  }

  .body :global(:is(input[type="text"], input[type="password"], textarea)) {
    width: 100%;
    min-width: 0;
    min-height: 44px;
    padding: 8px 12px;
    border: 0;
    border-radius: var(--radius-sm);
    background-color: var(--control);
    color: var(--text);
    font: inherit;
    /* A phone zooms in on a field with smaller text. */
    font-size: 1rem;
  }

  .body :global(input[type="password"]:focus) {
    outline: none;
    box-shadow: inset 0 0 0 2px var(--amber);
  }

  .body :global(details.more > summary) {
    min-height: 40px;
    color: var(--soft);
    font-size: 0.875rem;
  }

  .body :global(details.more > :not(summary)) {
    margin-top: 12px;
  }

  /* ---- small windows ---- */

  @media (max-width: 560px), (max-height: 520px) {
    header {
      padding: 12px 18px;
    }

    .progress {
      padding: 0 18px;
    }

    .body {
      padding: 14px 18px;
    }

    .body > fieldset {
      gap: 12px;
    }

    footer {
      gap: 8px;
      padding: 10px 18px;
    }
  }

  /* The tabs say enough where there is little height. */
  @media (max-height: 520px) {
    header.tabbed {
      display: none;
    }
  }

  /* The main button on a line of its own, the others share the next. */
  @media (max-width: 480px) {
    .buttons {
      flex-wrap: wrap;
    }

    .buttons > :global(button) {
      flex: 1;
    }

    .buttons > :global(.primary) {
      order: -1;
      flex: 1 0 100%;
    }

    .buttons > :global(.ghost:first-child) {
      margin: 0;
    }
  }

  /* The keyboard is open on a phone held sideways: one page that scrolls, the field in the middle. */
  @media (max-height: 300px) {
    .screen {
      display: block;
      overflow-y: auto;
    }

    .body {
      overflow: visible;
    }
  }
</style>
