<script module lang="ts">
  /** "4.2 GB", "950 MB", "250 KB". */
  export function sizeText(bytes: number): string {
    const gb = bytes / 2 ** 30;

    if (gb >= 1) return `${gb >= 10 ? Math.round(gb) : gb.toFixed(1)} GB`;
    const mb = bytes / 2 ** 20;

    if (mb >= 1) return `${mb >= 10 ? Math.round(mb) : mb.toFixed(1)} MB`;

    return `${Math.max(1, Math.round(bytes / 1024))} KB`;
  }
</script>

<script lang="ts">
  // How much space a game takes (core storage.rs): one bar split by part, then each part with its
  // size and share. What every game shares (the shader cache, the mods' own files) is listed under
  // it and counts in no game's total. Where the game is, with Move beside it.
  import { api, onAndroid, type StoragePart, type StorageView, type VersionView } from "$lib/api";
  import { app, guard, moveGame } from "$lib/app.svelte";

  let { version, onsummary }: { version: VersionView; onsummary?: (view: StorageView) => void } =
    $props();

  let view = $state<StorageView | null>(null);

  const game = $derived(app.library?.games.find((g) => g.id === version.game) ?? null);
  const place = $derived(game?.install?.place ?? null);
  const where = $derived(
    place?.place ? (onAndroid ? "on the SD card" : "on another drive") : "on this device",
  );

  /** Each part's colour: warm, calm, told apart by lightness and hue, none glaring. */
  const COLORS: Record<string, string> = {
    image: "var(--amber)",
    levels: "#c98a4b",
    "disc-files": "#8e7655",
    built: "#7d9466",
    textures: "#b9716b",
    mods: "#9c82b5",
    lighting: "#e3cf8a",
    editor: "#6f9c97",
    exports: "#a59a7f",
    logs: "#7d7468",
    saves: "#d9a05b",
    dumps: "#8c6d8a",
    other: "#5d5852",
    cache: "#77868a",
    "mod-data": "#9c82b5",
  };
  const color = (p: StoragePart) => COLORS[p.id] ?? "#5d5852";

  async function load(id: string) {
    const got = await guard(api.gameStorage(id));

    if (!got || id !== version.game) return;
    view = got;
    onsummary?.(got);
  }

  /** What the game's folder is now: read again after a set-up, a move or a removal changes it. */
  const folderState = $derived(
    `${version.game}|${game?.install?.extracted?.version ?? ""}|${place?.place ?? ""}`,
  );

  $effect(() => {
    if (folderState) void load(version.game);
  });

  const percent = (bytes: number) => {
    const total = view?.total ?? 0;
    const p = total > 0 ? (bytes / total) * 100 : 0;

    return p >= 10 || p === 0 ? `${Math.round(p)}%` : p >= 1 ? `${p.toFixed(1)}%` : "<1%";
  };
</script>

<section class="panel storage" aria-label="Storage">
  {#if !view}
    <p class="dim">Measuring…</p>
  {:else}
    <div class="top">
      <div class="sum">
        <span class="total">{sizeText(view.total)}</span>
        <span class="dim"
          >{where}{#if view.free !== null}, {sizeText(view.free)} free{/if}</span
        >
      </div>
      {#if game?.install?.extracted}
        <button onclick={() => void moveGame(version.game, game.title)}>Move</button>
      {/if}
    </div>

    {#if view.parts.length}
      <div class="bar" role="img" aria-label="Space by part">
        {#each view.parts as p (p.id)}
          <span
            style:flex-grow={p.bytes}
            style:background={color(p)}
            title={`${p.label}: ${sizeText(p.bytes)}`}
          ></span>
        {/each}
      </div>
      <ul class="parts">
        {#each view.parts as p (p.id)}
          <li>
            <span class="dot" style:background={color(p)}></span>
            <span class="what"><b>{p.label}</b><small>{p.help}</small></span>
            <span class="size">{sizeText(p.bytes)}</span>
            <span class="pct">{percent(p.bytes)}</span>
          </li>
        {/each}
      </ul>
    {:else}
      <p class="dim">Nothing yet. Run Setup to add the game.</p>
    {/if}

    {#if view.shared.length}
      <h3>Shared by all games</h3>
      <ul class="parts shared">
        {#each view.shared as p (p.id)}
          <li>
            <span class="dot" style:background={color(p)}></span>
            <span class="what"><b>{p.label}</b><small>{p.help}</small></span>
            <span class="size">{sizeText(p.bytes)}</span>
            <span class="pct"></span>
          </li>
        {/each}
      </ul>
    {/if}
  {/if}
</section>

<style>
  .storage {
    display: flex;
    flex-direction: column;
    gap: 14px;
  }

  .top {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
  }

  .sum {
    display: flex;
    align-items: baseline;
    gap: 10px;
    min-width: 0;
    white-space: nowrap;
  }

  .sum .dim {
    overflow: hidden;
    text-overflow: ellipsis;
  }

  .total {
    color: var(--text);
    font-family: var(--font-head);
    font-size: 1.5rem;
    font-weight: 600;
    font-variant-numeric: tabular-nums;
  }

  .dim {
    margin: 0;
    color: var(--dim);
    font-size: 0.875rem;
  }

  /* One bar, a segment per part; a thin gap keeps neighbours apart. */
  .bar {
    display: flex;
    gap: 2px;
    height: 14px;
    overflow: hidden;
    border-radius: 7px;
    background: var(--control);
  }

  .bar span {
    flex-basis: 0;
    min-width: 3px;
  }

  .parts {
    display: flex;
    flex-direction: column;
    gap: 2px;
    margin: 0;
    padding: 0;
    list-style: none;
  }

  .parts li {
    display: grid;
    grid-template-columns: 12px minmax(0, 1fr) auto 52px;
    gap: 12px;
    align-items: center;
    padding: 8px 10px;
    border-radius: var(--radius-sm);
  }

  .parts li:nth-child(odd) {
    background: color-mix(in srgb, var(--panel-hi) 50%, transparent);
  }

  .dot {
    width: 12px;
    height: 12px;
    border-radius: 3px;
  }

  .what {
    display: flex;
    flex-direction: column;
    min-width: 0;
  }

  .what b {
    color: var(--text);
    font-weight: 600;
    font-size: 0.875rem;
  }

  .what small {
    overflow: hidden;
    color: var(--dim);
    font-size: 0.75rem;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .size {
    color: var(--body);
    font-size: 0.875rem;
    font-variant-numeric: tabular-nums;
    text-align: right;
  }

  .pct {
    color: var(--gold);
    font-family: var(--font-head);
    font-size: 0.875rem;
    font-weight: 600;
    font-variant-numeric: tabular-nums;
    text-align: right;
  }

  h3 {
    margin: 4px 0 0;
    color: var(--soft);
    font-size: 0.8125rem;
    font-weight: 600;
  }
</style>
