<script lang="ts">
  import { onMount } from "svelte";

  import Icon from "$components/Icon.svelte";
  import { editField, letters, symbols } from "$lib/playerKeyboard";
  import { modal } from "$lib/portal";

  let { field, done }: { field: HTMLInputElement; done: () => void } = $props();
  let shift = $state(false);
  let punctuation = $state(false);
  let keys = $state<HTMLDivElement>();
  let before = $state("");
  let after = $state("");

  // Four rows of ten on both pages, the digits always on top. The two symbols left over take
  // Shift's place in the last row, so the keyboard keeps its height.
  const ROWS = 40;
  const signs = letters.slice(0, 10) + symbols.replace(/[\d`~]/g, "") + "`~";
  const layout = $derived(
    Array.from(punctuation ? signs : shift ? letters.toUpperCase() : letters),
  );

  function update() {
    const text = field.type === "password" ? "•".repeat(field.value.length) : field.value;
    // Where the next key goes: a tap in the field can leave it in the middle of the text.
    const caret = field.selectionEnd ?? text.length;

    before = text.slice(0, caret);
    after = text.slice(caret);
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

{#snippet character(key: string)}
  <button
    onclick={() => {
      enter(key);
    }}
  >
    {key}
  </button>
{/snippet}

<div class="keyboard" {@attach modal}>
  <div class="panel" role="dialog" aria-modal="true" aria-label="On-screen keyboard" tabindex="-1">
    <div class="entry">
      <span class="label clip">
        {field.labels?.[0]?.firstChild?.textContent?.trim() ?? field.ariaLabel ?? "Enter text"}
      </span>
      <div class="field">
        <span class="before"><span>{before}</span></span>
        <i class="caret"></i>
        <span class="after">{after}</span>
      </div>
    </div>
    <div class="keys" bind:this={keys}>
      {#each layout.slice(0, ROWS) as key, index (index)}
        {@render character(key)}
      {/each}
      <!-- Its wide keys reach past the one above: held right stops on Done, not on the slash. -->
      <div class="last" data-pad-left="none" data-pad-right="none">
        {#if punctuation}
          {#each layout.slice(ROWS) as key (key)}
            {@render character(key)}
          {/each}
        {:else}
          <button
            class="named two"
            aria-label="Shift"
            aria-pressed={shift}
            onclick={() => (shift = !shift)}
          >
            <Icon name="shift" />
            <span class="word">Shift</span>
          </button>
        {/if}
        <button class="named" onclick={() => (punctuation = !punctuation)}>
          {punctuation ? "ABC" : "#+="}
        </button>
        <button
          class="named space"
          onclick={() => {
            enter(" ");
          }}
        >
          Space
        </button>
        <button
          class="named"
          aria-label="Backspace"
          onclick={() => {
            enter("Backspace");
          }}
        >
          <Icon name="backspace" size={20} />
        </button>
        <button class="named two primary" onclick={done}>Done</button>
      </div>
    </div>
  </div>
</div>

<style>
  .keyboard {
    position: fixed;
    inset: 0;
    z-index: 110;
    display: grid;
    /* At the foot of the window, where a keyboard is: the dialog it types into stays in view. */
    place-items: end center;
    background: color-mix(in srgb, var(--ink-deep) 55%, transparent);
  }
  .panel {
    display: grid;
    grid-template-columns: minmax(0, 1fr);
    gap: 10px;
    width: min(100%, 760px);
    max-height: 100dvh;
    overflow: auto;
    padding: 12px;
    border-radius: var(--radius) var(--radius) 0 0;
    box-shadow: var(--shadow);
    animation: rise var(--medium) var(--ease) both;
  }
  .entry {
    display: grid;
    grid-template-columns: minmax(0, 1fr);
    gap: 6px;
  }
  .label {
    font-size: 0.8125rem;
    line-height: 1.3;
    color: var(--soft);
  }
  .field {
    display: flex;
    align-items: center;
    min-width: 0;
    height: 40px;
    padding: 0 12px;
    border-radius: var(--radius-sm);
    background: var(--ink-deep);
    font-size: 1rem;
    line-height: 1.5;
    white-space: pre;
  }
  /* Text too long for the field is cut at its far ends, never at the caret. */
  .before,
  .after {
    min-width: 0;
    overflow: hidden;
  }
  .before {
    display: flex;
    justify-content: flex-end;
  }
  .caret {
    flex: none;
    width: 2px;
    height: 1.35em;
    margin-inline: 1px;
    border-radius: 1px;
    background: var(--amber);
    animation: blink 1.1s steps(1) infinite;
  }
  @keyframes blink {
    50% {
      opacity: 0;
    }
  }
  /* Ten columns of two halves each, so that the last row's keys can be a column and a half. */
  .keys {
    display: grid;
    grid-template-columns: repeat(20, minmax(0, 1fr));
    grid-auto-rows: clamp(30px, 9dvh, 48px);
    gap: clamp(4px, 1dvh, 6px) clamp(3px, 0.8vw, 6px);
  }
  .last {
    display: contents;
  }
  /* The row says how tall a key is: Android's 44 px for a button (app.css) would push the
     keyboard out of a phone held sideways. */
  .keyboard .keys button {
    grid-column: span 2;
    position: relative;
    min-width: 0;
    min-height: 0;
    padding: 0;
    justify-content: center;
    font-size: 1rem;
    font-weight: 500;
    line-height: 1;
  }
  .keyboard .keys .named {
    grid-column: span 3;
    gap: 6px;
    font-size: 0.8125rem;
    font-weight: 600;
  }
  .keyboard .keys .two {
    grid-column: span 4;
  }
  .keyboard .keys .space {
    grid-column: span 6;
  }
  /* The focus ring lies over the keys beside it. */
  .keyboard .keys button:focus {
    z-index: 1;
    outline-offset: 1px;
  }
  @media (max-width: 480px) {
    .panel {
      padding: 10px 6px;
    }
    .word {
      display: none;
    }
  }
  /* A phone held sideways: the label beside the field saves a line. */
  @media (max-height: 480px) {
    .panel {
      gap: 8px;
      padding-block: 8px;
    }
    .entry {
      grid-template-columns: fit-content(45%) minmax(0, 1fr);
      align-items: center;
      gap: 12px;
      padding-left: 4px;
    }
    .field {
      height: 36px;
    }
  }
</style>
