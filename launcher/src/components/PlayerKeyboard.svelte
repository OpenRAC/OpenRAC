<script lang="ts">
  import { onMount } from "svelte";

  import { editField, letters, symbols } from "$lib/playerKeyboard";
  import { modal } from "$lib/portal";

  let { field, done }: { field: HTMLInputElement; done: () => void } = $props();
  let shift = $state(false);
  let punctuation = $state(false);
  let keys = $state<HTMLDivElement>();
  let display = $state("");
  const layout = $derived(punctuation ? symbols : shift ? letters.toUpperCase() : letters);

  function update() {
    display =
      field.type === "password" ? "•".repeat(Math.min(field.value.length, 32)) : field.value;
  }

  function enter(key: string) {
    editField(field, key);
    update();
  }

  onMount(() => {
    update();
    keys?.querySelector("button")?.focus();
  });
</script>

<div class="keyboard" {@attach modal}>
  <div class="panel" role="dialog" aria-modal="true" aria-label="On-screen keyboard" tabindex="-1">
    <div class="entry">
      <span>{field.labels?.[0]?.firstChild?.textContent?.trim() ?? "Enter text"}</span>
      <span class="mono">{display}</span>
    </div>
    <div class="keys" bind:this={keys}>
      {#each Array.from(layout) as key, index (index)}
        <button
          onclick={() => {
            enter(key);
          }}
        >
          {key}
        </button>
      {/each}
    </div>
    <div class="actions">
      <button
        aria-pressed={shift}
        onclick={() => {
          shift = !shift;
          punctuation = false;
        }}
      >
        Shift
      </button>
      <button onclick={() => (punctuation = !punctuation)}>{punctuation ? "ABC" : "#+="}</button>
      <button
        onclick={() => {
          enter(" ");
        }}
      >
        Space
      </button>
      <button
        onclick={() => {
          enter("Backspace");
        }}
      >
        Backspace
      </button>
      <button class="primary" onclick={done}>Done</button>
    </div>
  </div>
</div>

<style>
  .keyboard {
    position: fixed;
    inset: 0;
    display: grid;
    place-items: center;
    background: color-mix(in srgb, var(--ink-deep) 82%, transparent);
    padding: 8px;
    z-index: 110;
  }
  .panel {
    display: grid;
    gap: 10px;
    padding: 14px;
    width: min(100%, 680px);
    min-width: 0;
    max-height: calc(100dvh - 16px);
    overflow: auto;
  }
  .keys,
  .actions {
    display: grid;
    gap: 6px;
    grid-template-columns: repeat(10, minmax(0, 1fr));
  }
  .actions {
    grid-template-columns: 1fr 1fr 2fr 1.5fr 1fr;
  }
  button {
    min-width: 0;
    padding: 0;
    min-height: clamp(34px, 9dvh, 48px);
  }
  .entry {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 8px;
    min-height: 36px;
  }
  .mono {
    min-width: 0;
    overflow: hidden;
    white-space: pre;
    color: var(--gold);
    text-align: right;
  }
  @media (max-width: 500px) {
    .actions {
      grid-template-columns: 1fr 1fr 1.2fr 2fr 1fr;
    }
    .keys,
    .actions {
      gap: 3px;
    }
    .panel {
      padding: 10px;
    }
    button {
      font-size: 0.8rem;
    }
  }
</style>
