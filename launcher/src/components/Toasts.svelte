<script lang="ts">
  // What the launcher says for a moment, at the window's corner. Information goes after a few
  // seconds and waits while the pointer or the focus is on it; an error stays until it is
  // dismissed, and is read out at once (an assertive region), not after what is being read.
  import { flip } from "svelte/animate";
  import { cubicOut } from "svelte/easing";
  import { fade, fly } from "svelte/transition";

  import { api, onAndroid } from "$lib/api";
  import { app, type BakeNotice, dismissToast, guard, holdToasts } from "$lib/app.svelte";
  import { reduced } from "$lib/motion";
  import { hidePaths } from "$lib/paths";

  import Icon from "./Icon.svelte";

  // Android: in from below, out by fading, and the others slide into the place one leaves. A
  // desktop's arrive as they did (app.css .rise) and go at once.
  const still = reduced || !onAndroid;
  const into = { y: 16, opacity: 0, duration: still ? 0 : 240, easing: cubicOut };
  const away = { duration: still ? 0 : 160 };
  const move = { duration: still ? 0 : 220, easing: cubicOut };

  function openLog(bake?: BakeNotice) {
    if (bake?.failure.log) void guard(api.openBakeLog(bake.version, bake.failure.log));
  }

  const infos = $derived(app.toasts.filter((t) => t.kind !== "error"));
  const errors = $derived(app.toasts.filter((t) => t.kind === "error"));

  // The pointer and the focus each hold the toasts, and each lets them go: the two are counted
  // apart, so that moving the pointer out while the focus is still on them (or the other way
  // round) does not let a message go before it is read.
  let pointerOver = false;
  let focusWithin = false;
  let held = $state(false);
  const hold = () => {
    held = pointerOver || focusWithin;
    holdToasts(held);
  };
</script>

<!-- data-pad-aside: a controller's d-pad comes here only when the page has nothing further that
     way (pad.ts), not as it passes the corner the toasts float over. -->
<div
  class={["toasts", { held }]}
  role="presentation"
  data-pad-aside
  onpointerenter={() => {
    pointerOver = true;
    hold();
  }}
  onpointerleave={() => {
    pointerOver = false;
    hold();
  }}
  onfocusin={() => {
    focusWithin = true;
    hold();
  }}
  onfocusout={() => {
    focusWithin = false;
    hold();
  }}
>
  <div class="list" role="alert">
    {#each errors as t (t.id)}
      <div
        class={["toast error", { rise: !onAndroid }]}
        in:fly={into}
        out:fade={away}
        animate:flip={move}
      >
        <i class="timer" style:--ms="{t.ms}ms" aria-hidden="true"></i>
        <Icon name="warn" size={16} />
        <div class="grow message">
          <strong>{t.text}</strong>
          {#if t.bake}
            <p>{t.bake.failure.explanation}</p>
            <p class="fix"><strong>Try this:</strong> {t.bake.failure.suggestion}</p>
            <details class="error-details">
              <summary>Error details</summary>
              {#if t.bake.failure.stage}<p>{t.bake.failure.stage}</p>{/if}
              <pre>{hidePaths(t.bake.failure.detail).text}</pre>
            </details>
            <div class="actions">
              {#if t.bake.failure.log && !onAndroid}
                <button
                  class="small"
                  onclick={() => {
                    openLog(t.bake);
                  }}
                >
                  Open log
                </button>
              {/if}
              <button
                class="ghost small"
                onclick={() => {
                  app.page = "tasks";
                }}
              >
                View details
              </button>
            </div>
            <small>
              {t.bake.failure.level ? `${t.bake.failure.level} - ` : ""}{t.bake.failure.code}
            </small>
          {:else if t.reason}
            <p class="reason">{t.reason}</p>
            <div class="actions">
              <button
                class="small"
                onclick={() => {
                  app.page = "tasks";
                }}
              >
                View details
              </button>
            </div>
          {/if}
        </div>
        <button
          class="ghost small"
          onclick={() => {
            dismissToast(t.id);
          }}
          aria-label="Dismiss"
        >
          <Icon name="x" size={14} />
        </button>
      </div>
    {/each}
  </div>
  <div class="list" role="status" aria-live="polite">
    {#each infos as t (t.id)}
      <div
        class={["toast", { rise: !onAndroid }]}
        in:fly={into}
        out:fade={away}
        animate:flip={move}
      >
        <i class="timer" style:--ms="{t.ms}ms" aria-hidden="true"></i>
        <Icon name="info" size={16} />
        <span class="grow">{t.text}</span>
        <button
          class="ghost small"
          onclick={() => {
            dismissToast(t.id);
          }}
          aria-label="Dismiss"
        >
          <Icon name="x" size={14} />
        </button>
      </div>
    {/each}
  </div>
</div>

<style>
  .toasts {
    position: fixed;
    right: 20px;
    bottom: calc(20px + var(--nav-bottom));
    display: flex;
    flex-direction: column;
    gap: 8px;
    /* Over the full-screen launch and running screens (LaunchScreen, GameRunning). */
    z-index: 70;
    /* Wide enough for a one-line message ("Updated 2 mods. See what changed on the Mods tab."). */
    max-width: min(520px, calc(100vw - 40px));
  }

  /* Not display: contents, which takes a live region out of what a screen reader hears. */
  .list {
    display: flex;
    flex-direction: column;
    align-items: inherit;
    gap: 8px;
  }

  .toast {
    /* Wide enough for a title, a line of reason and a button without crowding. */
    min-width: min(380px, calc(100vw - 40px));
    box-sizing: border-box;
    position: relative;
    overflow: hidden;
    display: flex;
    gap: 10px;
    align-items: flex-start;
    background: var(--card-hi);
    /* One step lighter than a panel's buttons: the toast is itself a step lighter than a panel, so
       its buttons keep the same contrast as Export or Import on a card. */
    --control: var(--control-card-hi);
    --control-hi: color-mix(in srgb, var(--control-card-hi) 92%, white);
    border-radius: var(--radius-sm);
    padding: 10px 8px 10px 14px;
    font-size: 0.875rem;
    box-shadow: var(--shadow-sm);
  }

  /* The time left: a thin line along the top that runs down; it waits with the toast while the
     pointer or the focus is on the toasts. */
  .timer {
    position: absolute;
    top: 0;
    left: 0;
    right: 0;
    height: 3px;
    background: var(--amber);
    opacity: 0.8;
    transform-origin: left;
    animation: run var(--ms) linear forwards;
  }

  .toasts.held .timer {
    animation-play-state: paused;
  }

  @keyframes run {
    to {
      transform: scaleX(0);
    }
  }

  @media (prefers-reduced-motion: reduce) {
    .timer {
      animation: none;
    }
  }

  .message {
    min-width: 0;
  }
  .message p {
    margin: 6px 0;
    line-height: 1.45;
  }
  .error-details {
    margin-top: 8px;
  }
  .error-details summary {
    cursor: pointer;
  }
  .error-details pre {
    max-height: 160px;
    overflow: auto;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    font-size: 0.75rem;
  }
  .message > strong {
    display: block;
  }
  .message small {
    display: block;
    margin-top: 8px;
    color: var(--soft);
  }
  .actions {
    display: flex;
    flex-wrap: wrap;
    gap: 8px;
    margin-top: 12px;
  }
  .toast .actions button {
    margin: 0;
    padding: 6px 10px;
  }

  .toast > :global(svg) {
    flex: none;
    margin-top: 2px;
    color: var(--amber);
  }

  /* A failure is the same card as the rest; only its icon is red, so it reads as a notice, not an
     alarm. */
  .toast.error > :global(svg) {
    color: var(--err);
  }

  .message .reason {
    margin: 2px 0 0;
    color: var(--soft);
  }

  /* Dismiss: a 40 px target that reaches over the toast's padding, so a one-line toast stays one
     line tall and its text sits in the middle, level with the icon and the cross. */
  .toast button {
    flex: none;
    min-height: 32px;
    min-width: 32px;
    justify-content: center;
    margin: -6px 0;
    padding: 4px 6px;
  }

  .list[role="status"] .toast {
    align-items: center;
  }

  .list[role="status"] .toast > :global(svg) {
    margin-top: 0;
  }

  /* Android: centred over the bottom of the page, as its snackbars are. */
  :global(html[data-platform="android"]) .toasts {
    right: 16px;
    left: calc(var(--nav-left) + 16px);
    bottom: calc(16px + var(--nav-bottom));
    align-items: center;
    max-width: none;
    pointer-events: none;
  }

  :global(html[data-platform="android"]) .toast {
    align-items: center;
    width: min(100%, 520px);
    max-width: 560px;
    border-radius: var(--radius);
    pointer-events: auto;
  }

  :global(html[data-platform="android"]) .toast > :global(svg) {
    margin-top: 0;
  }

  /* A failure has several lines: its icon and cross stay at the top, level with the title. */
  :global(html[data-platform="android"]) .list[role="alert"] .toast {
    align-items: flex-start;
  }

  :global(html[data-platform="android"]) .list[role="alert"] .toast > :global(svg) {
    margin-top: 10px;
  }

  /* Its Dismiss keeps a finger's size (app.css gives small buttons 44 px) without making the toast
     a line taller than its text: the button reaches over the toast's padding. */
  :global(html[data-platform="android"]) .toast button {
    min-height: 40px;
    min-width: 40px;
    margin: -10px -4px -10px 0;
  }

  /* An action button is a plain button in the text column, not the cross that reaches over padding. */
  :global(html[data-platform="android"]) .toast .actions button {
    margin: 0;
  }
</style>
