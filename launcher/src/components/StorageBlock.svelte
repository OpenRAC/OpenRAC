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
  // A game's Storage: how much space it takes (core storage.rs: one bar split by part, then each
  // part), where the game is with Move, its disc images by region, and every folder OpenRAC keeps
  // the player's files in (core files.rs), opened by its id. No other page opens a folder.
  import Icon from "$components/Icon.svelte";
  import {
    api,
    type DiscRow,
    type FilePlace,
    onAndroid,
    type StoragePart,
    type StorageView,
    type VersionView,
  } from "$lib/api";
  import { addRegion, app, findDiscImage, guard, guardShown, moveGame } from "$lib/app.svelte";
  import { supports } from "$lib/capabilities";
  import { regionLabel } from "$lib/labels";
  import { openMod } from "$lib/modNav.svelte";
  import { ENHANCED } from "$lib/modsText";
  import { isPlaying } from "$lib/player.svelte";

  let { version, onsummary }: { version: VersionView; onsummary?: (view: StorageView) => void } =
    $props();

  let view = $state<StorageView | null>(null);
  let discs = $state<DiscRow[]>([]);
  let places = $state<FilePlace[]>([]);
  let busy = $state(false);

  const game = $derived(app.library?.games.find((g) => g.id === version.game) ?? null);
  const place = $derived(game?.install?.place ?? null);
  const where = $derived(
    place?.place ? (onAndroid ? "on the SD card" : "on another drive") : "on this device",
  );
  const locked = $derived(busy || isPlaying(version));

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
    screenshots: "#6f9c97",
    settings: "#8e7655",
    controls: "#c98a4b",
    recordings: "#7d9466",
  };
  /** A folder's colour: its part's, so a folder that holds nothing yet has its colour too. */
  const PLACE_COLOR: Record<string, string> = {
    "texture-packs": "textures",
    "saved-textures": "dumps",
    overrides: "textures",
    "mod-files": "mod-data",
    "editor-projects": "editor",
    "packed-levels": "editor",
  };
  const placeColor = (id: string) => COLORS[PLACE_COLOR[id] ?? id] ?? "#5d5852";
  /** Folders only a contributor opens: shown with Developer details on. */
  const CONTRIBUTOR = new Set(["overrides", "settings", "controls"]);
  /** Folders a player opens only once they hold something. */
  const WHEN_USED = new Set(["exports", "saved-textures", "recordings"]);
  const wanted = (f: FilePlace) =>
    !!app.config?.developer || (!CONTRIBUTOR.has(f.id) && (f.count > 0 || !WHEN_USED.has(f.id)));
  const color = (p: StoragePart) => COLORS[p.id] ?? "#5d5852";

  let asked = 0;
  async function load(id: string, name: string) {
    const mine = ++asked;
    const [space, found, folders] = await Promise.all([
      guard(api.gameStorage(id)),
      guard(api.gameDiscs(id)),
      guard(api.filePlaces(id, name)),
    ]);

    if (mine !== asked) return;
    discs = found ?? [];
    places = folders ?? [];
    if (!space) return;
    view = space;
    onsummary?.(space);
  }

  /** What the game's folders are now: read again after a set-up, a move, a removal, another
   *  region or disc image, or Developer details switched. */
  const folderState = $derived(
    [
      version.key,
      game?.install?.extracted?.version ?? "",
      place?.place ?? "",
      JSON.stringify(app.config?.discImages ?? {}),
      app.config?.saveDir ?? "",
      app.config?.developer ?? false,
    ].join("|"),
  );

  $effect(() => {
    if (folderState) void load(version.game, version.name);
  });

  const percent = (bytes: number) => {
    const total = view?.total ?? 0;
    const p = total > 0 ? (bytes / total) * 100 : 0;

    return p >= 10 || p === 0 ? `${Math.round(p)}%` : p >= 1 ? `${p.toFixed(1)}%` : "<1%";
  };

  const counted = (n: number) =>
    n === 0 ? "Empty" : n >= 1000 ? "1000+ files" : n === 1 ? "1 file" : `${n} files`;

  const GROUPS: { id: FilePlace["group"]; title: string }[] = [
    { id: "yours", title: "Shared by all games" },
    { id: "developer", title: "Developer" },
  ];

  /** A shared folder's size, where the core measures it. */
  const sharedSize = (id: string) =>
    view?.shared.find((p) => p.id === (id === "mod-files" ? "mod-data" : id))?.bytes ?? null;

  /** The folder each part of the game's space is kept in. */
  const PLACE_OF: Record<string, string> = {
    textures: "texture-packs",
    mods: "mods",
    exports: "exports",
    logs: "logs",
    saves: "saves",
    dumps: "saved-textures",
    editor: "editor-projects",
  };

  interface Row {
    key: string;
    title: string;
    help: string;
    path: string | null;
    size: string;
    /** Counted in the game's total: its share shows. */
    bytes: number;
    color: string | null;
    /** Not in the bar: its colour is drawn as a ring. */
    faint: boolean;
    disc: boolean;
    place: FilePlace | null;
    /** Where the row's files are looked after, when not in a folder: the row's button. */
    manage: (() => void) | null;
  }

  /** The list's order: what the game needs first, then what the player added, then what only
   *  piles up (the core's storage.rs ORDER; a folder stands where its part does). */
  const ORDER = [
    "image",
    "levels",
    "disc-files",
    "built",
    "lighting",
    "saves",
    "textures",
    "mods",
    "editor",
    "exports",
    "dumps",
    "logs",
    "other",
  ];
  const PART_OF = (id: string) =>
    Object.entries(PLACE_OF).find(([, place]) => place === id)?.[0] ?? id;
  const rank = (r: Row) => {
    const at = ORDER.indexOf(r.disc ? "image" : r.place ? PART_OF(r.place.id) : r.key);

    return at < 0 ? ORDER.length : at;
  };

  /** Enhanced graphics' own page: its lighting is made and deleted there. */
  function openLighting() {
    app.page = "mods";
    openMod(ENHANCED.id);
  }

  /** The game's one list, in ORDER: its space by part, each with its folder; a disc image per
   *  region in place of the image's part; the game's folders that hold nothing yet too. */
  const rows = $derived.by<Row[]>(() => {
    const out: Row[] = [];
    const disc = (d: DiscRow, counted: StoragePart | null): Row => ({
      key: `disc:${d.version}`,
      title: `Disc image · ${regionLabel(d.version.split("/")[1] ?? d.version)} · ${d.serial}`,
      help: "Not found. The game plays without it; reading its levels again needs it.",
      path: d.image,
      size: d.image ? sizeText(counted?.bytes ?? d.bytes) : "",
      bytes: counted?.bytes ?? 0,
      color: COLORS.image ?? null,
      faint: !counted,
      disc: true,
      place: null,
      manage: null,
    });
    const inPlace = game?.install?.extracted?.version;
    const first = discs.find((d) => d.version === inPlace) ?? null;
    const image = view?.parts.find((p) => p.id === "image") ?? null;

    for (const p of view?.parts ?? []) {
      if (p.id === "image" && first) {
        out.push(disc(first, p));
        continue;
      }

      const place = places.find((f) => f.id === PLACE_OF[p.id]) ?? null;

      out.push({
        key: p.id,
        title: p.label,
        help: p.help,
        path: place?.path ?? null,
        size: sizeText(p.bytes),
        bytes: p.bytes,
        color: color(p),
        faint: false,
        disc: false,
        place,
        manage: p.id === "lighting" ? openLighting : null,
      });
    }

    // The other regions' images, and the one in place when its image is gone: after the first row.
    const others = discs.filter((d) => d !== first || !image).map((d) => disc(d, null));

    out.splice(image && first ? 1 : 0, 0, ...others);

    for (const f of places.filter((x) => x.group === "game" && wanted(x))) {
      if (out.some((r) => r.place?.id === f.id)) continue;
      out.push({
        key: `place:${f.id}`,
        title: f.title,
        help: f.help,
        path: f.path,
        size: counted(f.count),
        bytes: 0,
        color: placeColor(f.id),
        faint: true,
        disc: false,
        place: f,
        manage: null,
      });
    }

    // A stable sort: rows of one rank (the disc images) keep their order.
    return out.sort((a, b) => rank(a) - rank(b));
  });
  /** The folders the game's list already has. */
  const used = $derived(new Set(rows.flatMap((r) => (r.place ? [r.place.id] : []))));

  const open = (p: FilePlace) =>
    void guardShown(api.openFilePlace(p.id, version.game, version.name));

  async function during(work: Promise<unknown>) {
    busy = true;
    await work;
    busy = false;
  }
</script>

<section class="panel storage" aria-label="Storage">
  {#if !view}
    <p class="dim">Measuring…</p>
  {:else}
    <div class="top">
      <div class="sum">
        <span class="total">{sizeText(view.total)}</span>
        <span class="dim">
          {where}{#if view.free !== null}, {sizeText(view.free)} free{/if}
        </span>
      </div>
      <div class="acts">
        {#if game && discs.length < game.versions.length}
          <button
            disabled={locked}
            onclick={() => void during(addRegion(version.game, game.title))}
          >
            <Icon name="plus" size={16} />Add a disc
          </button>
        {/if}
        {#if game?.install?.extracted}
          <button disabled={locked} onclick={() => void moveGame(version.game, game.title)}>
            Move
          </button>
        {/if}
      </div>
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
    {/if}
    {#if rows.length}
      <ul class="rows">
        {#each rows as r (r.key)}
          <li>
            <span class="lead">
              <span class={["dot", { faint: r.faint }]} style:--c={r.color}></span>
            </span>
            <span class="what">
              <b>{r.title}</b>
              {#if r.path}
                <small class="mono path" title={r.path}><bdo dir="ltr">{r.path}</bdo></small>
              {:else}
                <small>{r.help}</small>
              {/if}
            </span>
            <span class="size">{r.size}</span>
            <span class="pct">{r.bytes ? percent(r.bytes) : ""}</span>
            {#if r.disc}
              <button
                class="small"
                disabled={locked}
                aria-label={`${r.path ? "Change" : "Find"} the disc image of ${r.title}`}
                onclick={() => void during(findDiscImage(version.game, game?.title ?? ""))}
              >
                {r.path ? "Change" : "Find"}
              </button>
            {:else if r.place}
              {const place = $derived(r.place)}
              <button
                class="small"
                disabled={!supports(app.info, "openFolders")}
                aria-label={`Open ${r.title}`}
                onclick={() => {
                  open(place);
                }}
              >
                Open
              </button>
            {:else if r.manage}
              <button class="small" aria-label={`Manage ${r.title}`} onclick={r.manage}>
                Manage
              </button>
            {:else}
              <span></span>
            {/if}
          </li>
        {/each}
      </ul>
    {:else}
      <p class="dim">Nothing yet. Run Setup to add the game.</p>
    {/if}

    {#each GROUPS as group (group.id)}
      {const list = $derived(
        places.filter((f) => f.group === group.id && !used.has(f.id) && wanted(f)),
      )}
      {#if list.length}
        <div class="head"><h3>{group.title}</h3></div>
        <ul class="rows">
          {#each list as f (f.id)}
            {const bytes = $derived(sharedSize(f.id))}
            <li>
              <span class="lead">
                <span class={["dot", { faint: !bytes }]} style:--c={placeColor(f.id)}></span>
              </span>
              <span class="what">
                <b>{f.title}</b>
                <small class="mono path" title={`${f.help} ${f.path}`}>
                  <bdo dir="ltr">{f.path}</bdo>
                </small>
              </span>
              <span class="size">{bytes ? sizeText(bytes) : counted(f.count)}</span>
              <span></span>
              <button
                class="small"
                disabled={!supports(app.info, "openFolders")}
                aria-label={`Open ${f.title}`}
                onclick={() => {
                  open(f);
                }}
              >
                Open
              </button>
            </li>
          {/each}
          {#if group.id === "yours"}
            {#each view.shared.filter((x) => x.id === "cache") as c (c.id)}
              <li>
                <span class="lead"><span class="dot" style:--c={color(c)}></span></span>
                <span class="what"><b>{c.label}</b><small>{c.help}</small></span>
                <span class="size">{sizeText(c.bytes)}</span>
                <span></span>
                <span></span>
              </li>
            {/each}
          {/if}
        </ul>
      {/if}
    {/each}
    {#if onAndroid}
      <p class="dim note">
        Folders open in the Files app, under OpenRAC. Keep the app's data when you uninstall, and it
        is all back when you install OpenRAC again.
      </p>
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

  .rows {
    display: flex;
    flex-direction: column;
    gap: 2px;
    margin: 0;
    padding: 0;
    list-style: none;
  }

  .rows li {
    display: grid;
    grid-template-columns: 14px minmax(0, 1fr) auto 52px 68px;
    gap: 12px;
    align-items: center;
    padding: 8px 10px;
    border-radius: var(--radius-sm);
  }

  .rows li:nth-child(odd) {
    background: color-mix(in srgb, var(--panel-hi) 50%, transparent);
  }

  .dot {
    width: 12px;
    height: 12px;
    border-radius: 3px;
    background: var(--c);
  }

  /* Not in the bar above: the colour as a ring. */
  .dot.faint {
    background: none;
    box-shadow: inset 0 0 0 2px var(--c);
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

  .acts {
    display: flex;
    flex: none;
    gap: 8px;
  }

  .rows li {
    min-height: 52px;
  }

  /* Smaller than a page's buttons: one for every row. */
  .rows li > button {
    justify-self: stretch;
    justify-content: center;
    min-height: 30px;
    padding: 0 8px;
    font-size: 0.75rem;
  }

  .lead {
    display: flex;
    align-items: center;
    justify-content: center;
    color: var(--dim);
  }

  /* A long path keeps its end (the folder's name): it is cut at the start. */
  .what small.path {
    direction: rtl;
    text-align: left;
  }

  .head {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
    min-height: 32px;
    margin-top: 6px;
  }

  h3 {
    margin: 0;
    color: var(--soft);
    font-size: 0.8125rem;
    font-weight: 600;
  }

  .note {
    font-size: 0.8125rem;
  }
</style>
