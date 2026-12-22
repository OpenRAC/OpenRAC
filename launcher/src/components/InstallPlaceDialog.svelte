<script lang="ts">
  // "Install to": where a game goes (places.svelte.ts askPlace). One row per place, with its free
  // space; the install folder, other drives, SD cards (core places.rs).
  import { api, onAndroid, pickFolder } from "$lib/api";
  import { guard } from "$lib/app.svelte";
  import { answerPlace, destination, freeText, NEEDS_BYTES, placeAsk } from "$lib/places.svelte";
  import { modal } from "$lib/portal";

  import Icon from "./Icon.svelte";

  const ask = $derived(placeAsk.current);
  const picked = $derived(ask?.places.find((p) => p.path === ask.chosen) ?? null);
  /** What to know before choosing it, or "". */
  const warning = $derived.by(() => {
    if (!picked) return "";
    if (picked.problem) return picked.problem;
    if (picked.fat32)
      return "This drive is FAT32: it cannot hold files over 4 GB, so some disc images do not fit. exFAT or NTFS work.";
    if (picked.free !== null && picked.free < NEEDS_BYTES)
      return `Only ${freeText(picked.free)}. A game needs up to 8 GB.`;
    if (onAndroid && picked.removable)
      return "Android may delete games on the SD card when you uninstall OpenRAC. Saves stay in the app.";

    return "";
  });

  /** Desktop: any folder the player picks. The game goes in `<folder>/active/<game>`. Android has
   *  no paths for other folders the game could read, so it offers its own places only. */
  async function chooseFolder() {
    const dir = await pickFolder("Choose where to install the game");
    const open = placeAsk.current;

    if (!dir || !open) return;

    if (!open.places.some((p) => p.path === dir)) {
      const place = await guard(api.describePlace(dir));

      if (!place) return;
      open.places.push(place);
    }

    open.chosen = dir;
  }

  function keydown(e: KeyboardEvent) {
    if (e.key === "Escape") answerPlace(null);
  }
</script>

<svelte:window onkeydown={ask ? keydown : undefined} />

{#if ask}
  <div class="overlay" role="presentation" {@attach modal}>
    <button
      class="backdrop"
      aria-label="Cancel"
      tabindex="-1"
      onclick={() => {
        answerPlace(null);
      }}
    ></button>
    <div class="modal rise" role="dialog" aria-modal="true" aria-labelledby="place-title">
      <div class="header">
        <Icon name="folder" size={20} />
        <h2 id="place-title">{ask.title}</h2>
      </div>
      <div class="body" role="radiogroup" aria-labelledby="place-title">
        {#each ask.places as p (p.path)}
          <button
            role="radio"
            aria-checked={ask.chosen === p.path}
            class={["place", { on: ask.chosen === p.path }]}
            onclick={() => {
              if (placeAsk.current) placeAsk.current.chosen = p.path;
            }}
          >
            <Icon name={p.removable ? "save" : "disc"} />
            <!-- A folder shown by its path keeps its end: the "…" goes at the start. -->
            <span class={["name", { path: p.label === p.path }]} title={p.path}>
              <bdi>{p.label}</bdi>
            </span>
            <span class="free">{p.problem ? "Cannot use" : freeText(p.free)}</span>
          </button>
        {/each}
        {#if !onAndroid}
          <button class="ghost pick" onclick={() => void chooseFolder()}>Choose a folder…</button>
        {/if}
        {#if ask.chosen}
          <p class="dest">
            <span>{ask.game ? "Goes to" : "Games go to"}</span>
            <code title={destination(ask.chosen, ask.game)}>
              {destination(ask.chosen, ask.game)}
            </code>
          </p>
        {/if}
        {#if warning}<p class="warn">{warning}</p>{/if}
        <p class="note">Saves and mods stay where they are.</p>
      </div>
      <div class="actions">
        <button
          onclick={() => {
            answerPlace(null);
          }}
        >
          Cancel
        </button>
        <button
          class="primary"
          disabled={!ask.chosen || !!picked?.problem}
          onclick={() => {
            answerPlace(ask.chosen);
          }}
        >
          {ask.action}
        </button>
      </div>
    </div>
  </div>
{/if}

<style>
  .overlay {
    position: fixed;
    inset: 0;
    z-index: 100;
    display: flex;
    align-items: center;
    justify-content: center;
    padding: 24px;
  }

  .backdrop {
    position: absolute;
    inset: 0;
    border: 0;
    border-radius: 0;
    background: color-mix(in srgb, var(--ink-deep) 75%, transparent);
    backdrop-filter: blur(4px);
  }

  .modal {
    position: relative;
    z-index: 1;
    display: flex;
    flex-direction: column;
    width: 100%;
    max-width: 480px;
    max-height: 100%;
    overflow: hidden;
    border-radius: var(--radius);
    background: var(--card);
    box-shadow: var(--shadow);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
  }

  .header {
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 18px 24px;
    border-bottom: 1px solid var(--line);
    background: var(--card-hi);
    color: var(--amber);
  }

  h2 {
    overflow: hidden;
    margin: 0;
    color: var(--text);
    font-family: var(--font-head);
    font-size: 1.125rem;
    font-weight: 600;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .body {
    display: flex;
    flex-direction: column;
    gap: 8px;
    padding: 20px 24px;
    overflow-y: auto;
  }

  .place {
    display: grid;
    grid-template-columns: auto 1fr auto;
    gap: 12px;
    align-items: center;
    width: 100%;
    text-align: left;
  }

  /* The picked place: as a segmented choice's picked value (app.css). */
  .place.on {
    background: var(--on-fill);
    color: var(--amber);
  }

  .name {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  /* Right to left only for where the cut goes; the path itself still reads left to right. */
  .name.path {
    direction: rtl;
    text-align: left;
  }

  .name.path bdi {
    direction: ltr;
    unicode-bidi: isolate;
  }

  .free {
    color: inherit;
    font-size: 0.8125rem;
    opacity: 0.75;
  }

  .pick {
    align-self: flex-start;
  }

  .dest {
    display: flex;
    flex-direction: column;
    gap: 4px;
    margin: 6px 0 0;
    color: var(--soft);
    font-size: 0.8125rem;
  }

  /* The whole path, broken anywhere: the end of it says the most. */
  .dest code {
    padding: 8px 10px;
    border-radius: var(--radius-sm);
    background: var(--card-hi);
    color: var(--text);
    font-size: 0.8125rem;
    overflow-wrap: anywhere;
  }

  .warn {
    margin: 0;
    color: var(--warn);
    font-size: 0.8125rem;
    line-height: 1.45;
  }

  .note {
    margin: 6px 0 0;
    color: var(--soft);
    font-size: 0.8125rem;
  }

  .actions {
    display: flex;
    justify-content: flex-end;
    gap: 12px;
    padding: 16px 24px;
    border-top: 1px solid var(--line);
    background: var(--card-hi);
  }
</style>
