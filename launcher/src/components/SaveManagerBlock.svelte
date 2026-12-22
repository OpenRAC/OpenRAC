<script lang="ts">
  import { tick, untrack } from "svelte";
  import { slide } from "svelte/transition";

  // A game's saves: the memory card's used slots as rows (planet, bolts, when it was saved), the
  // empty ones in one line, and the backups folded under a line of their own, each called by its
  // note. File names, sizes and the card's folder name are a contributor's details: a chip and
  // tooltips with developer tools on.
  import Icon from "$components/Icon.svelte";
  import Menu, { type MenuItem } from "$components/Menu.svelte";
  import {
    api,
    ask,
    type GameSaveStatus,
    onAndroid,
    pickFolder,
    pickMemoryCard,
    pickSavesFile,
    type SaveBackupInfo,
    type SaveCopySource,
    type VersionView,
  } from "$lib/api";
  import { app, moveSaves, toast } from "$lib/app.svelte";
  import { supports } from "$lib/capabilities";
  import { grouped, size } from "$lib/format";
  import { hasRead, keepRead, lastRead } from "$lib/lastRead";
  import { fold } from "$lib/motion";
  import { holdSlide } from "$lib/motion";
  import { isPlaying } from "$lib/player.svelte";
  import { when } from "$lib/reports";
  import { backupLabel, emptySlots, savedWithMods, stampSeconds } from "$lib/saves";
  import { copyButtonText } from "$lib/saveTransfer";

  // VIEW: the whole block (Android), or one part of it (the desktop's tiles: GameTiles.svelte).
  // ONSTATUS hears each read of the card, for the tiles' numbers.
  let {
    version,
    view = "all",
    onstatus,
  }: {
    version: VersionView;
    view?: "all" | "saves" | "backups";
    onstatus?: (status: GameSaveStatus | null) => void;
  } = $props();

  const developer = $derived(app.config?.developer ?? false);

  // The head stays on one line: when its buttons do not fit beside the title, they show their
  // icons only, until the panel is again as wide as they needed.
  let iconsOnly = $state(false);
  function fitRow(node: HTMLElement) {
    let needed = 0;
    const check = () => {
      if (!iconsOnly && node.scrollWidth > node.clientWidth + 1) {
        needed = node.scrollWidth;
        iconsOnly = true;
      } else if (iconsOnly && node.clientWidth >= needed) {
        iconsOnly = false;
      }
    };
    const watch = new ResizeObserver(check);

    watch.observe(node);
    for (const child of node.children) watch.observe(child);
    untrack(check);

    return () => {
      watch.disconnect();
    };
  }

  let loading = $state(true);
  // The card as the page last read it (lastRead.ts), shown at once as the tab opens, then read again.
  const savesKey = () => `saves:${version.serial}`;
  let status = $state<GameSaveStatus | null>(lastRead<GameSaveStatus | null>(savesKey(), null));
  let backupNote = $state("");
  let creatingBackup = $state(false);
  let restoringBackupName = $state<string | null>(null);
  let confirming = $state(false);
  /** The slot open in the save editor. */
  let editing = $state<number | null>(null);
  /** The backups are folded until asked for; their own view shows them open. */
  let foldOpen = $state(false);
  const showBackups = $derived(view === "backups" || foldOpen);
  /** "Back up now" asks for an optional name first, in the backups' own space. */
  let naming = $state(false);
  let noteInput = $state<HTMLInputElement | null>(null);
  /** Export, Import or Copy (SaveTransfer.svelte), while its dialog is open. */
  let transfer = $state<{ mode: "export" | "import" | "copy"; source: string | null } | null>(null);
  /** The game's other discs whose cards hold saves this one can copy (PAL and US). */
  let copySources = $state<SaveCopySource[]>([]);

  const used = $derived(status?.slots.filter((s) => !s.isEmpty) ?? []);
  const empty = $derived(
    emptySlots(status?.slots.filter((s) => s.isEmpty).map((s) => s.slotIndex + 1) ?? []),
  );

  /** A slot's save time in words ("9 October at 17:01"); the core's own text when it cannot be read. */
  function saved(stamp: string | null): string {
    const seconds = stampSeconds(stamp);

    return seconds === null ? (stamp ?? "") : when(seconds);
  }

  async function loadStatus() {
    loading = true;
    // The other discs' cards are read beside this one's; a failure there only hides Copy.
    const sources = supports(app.info, "saveTransfer")
      ? api.saveCopySources(version.serial).catch((): SaveCopySource[] => [])
      : Promise.resolve([]);

    try {
      status = await api.inspectSaves(version.serial);
      keepRead(savesKey(), $state.snapshot(status));
      copySources = await sources;
    } catch (e) {
      toast(`Failed to inspect saves: ${String(e)}`, "error");
    } finally {
      loading = false;
    }
  }

  async function startBackup() {
    foldOpen = true;
    naming = true;
    await tick();
    noteInput?.focus();
  }

  async function createBackup() {
    if (!status) return;
    creatingBackup = true;

    try {
      const res = await api.backupSaves(version.serial, backupNote.trim() || undefined);

      toast(`Backed up: ${backupLabel(res)}.`, "info");
      backupNote = "";
      naming = false;
      await loadStatus();
    } catch (e) {
      toast(`Backup failed: ${String(e)}`, "error");
    } finally {
      creatingBackup = false;
    }
  }

  async function restoreBackup(backup: SaveBackupInfo) {
    // A second press while the question is open, or while a restore runs, asks nothing again.
    if (restoringBackupName !== null || confirming) return;
    const label = `${backupLabel(backup)} (${when(backup.createdMillis / 1000)})`;

    confirming = true;
    const sure = await ask(
      `Restore the backup "${label}"? Your current saves are backed up first, then replaced.`,
      "Restore",
    ).finally(() => (confirming = false));

    if (!sure) return;
    restoringBackupName = backup.name;

    try {
      await api.restoreBackup(version.serial, backup.name);
      toast(`Restored ${label}.`, "info");
      await loadStatus();
    } catch (e) {
      toast(`Restore failed: ${String(e)}`, "error");
    } finally {
      restoringBackupName = null;
    }
  }

  /** Import: the file first, then the dialog reads it and shows what is in it. */
  async function startImport() {
    const source = await pickSavesFile("Choose an OpenRAC saves file").catch((e: unknown) => {
      toast(`Could not open the file: ${String(e)}`, "error");

      return null;
    });

    if (source) transfer = { mode: "import", source };
  }

  /** Import from PCSX2: its memory card's saves of this game onto OpenRAC's card, after a backup. */
  async function importPcsx2() {
    const dir = await api.pcsx2MemcardsDir().catch(() => null);
    const source = await pickMemoryCard("Choose a PCSX2 memory card", dir).catch((e: unknown) => {
      toast(`Could not open the file: ${String(e)}`, "error");

      return null;
    });

    if (!source) return;
    const yes = await ask(
      "Copy this game's saves from the PCSX2 memory card? The saves on OpenRAC's card are backed up first, then replaced.",
      "Import saves",
    );

    if (!yes) return;

    try {
      const done = await api.importPcsx2Saves(version.serial, source);
      const kept = done.backup ? " The saves that were there are in Backups." : "";

      toast(`Imported the saves from PCSX2.${kept}`, "info");
      app.savesChanged++; // the card is read again
    } catch (e) {
      toast(`Import failed: ${String(e)}`, "error");
    }
  }

  /** Import's menu: an OpenRAC saves file, or a PCSX2 memory card (on Android a card file only). */
  const importItems = $derived<MenuItem[]>([
    ...(supports(app.info, "saveTransfer")
      ? [
          {
            label: "An OpenRAC saves file (.zip)…",
            icon: "download" as const,
            run: () => void startImport(),
          },
        ]
      : []),
    ...(version.serial
      ? [{ label: "A PCSX2 memory card…", icon: "save" as const, run: () => void importPcsx2() }]
      : []),
  ]);

  /** Move's menu: the folder every game's saves are kept in, say one the player syncs between
   *  computers. The saves are copied there. Android keeps them in the app's own storage. */
  const moveItems = $derived<MenuItem[]>(
    onAndroid
      ? []
      : [
          {
            label: "Choose a folder…",
            icon: "folder" as const,
            run: () => void chooseSaveFolder(),
          },
          ...(app.config?.saveDir
            ? [
                {
                  label: "Back to the default folder",
                  icon: "reset" as const,
                  run: () => void moveSaves(null),
                },
              ]
            : []),
        ],
  );

  async function chooseSaveFolder() {
    const folder = await pickFolder("Keep every game's saves in this folder");

    if (folder) await moveSaves(folder);
  }

  $effect(() => {
    onstatus?.(status);
  });

  $effect(() => {
    // Again whenever the card changed elsewhere (app.savesChanged: an import, the game ending).
    // With nothing kept, the tab's slide waits a moment for the card, so the saves come in with the page.
    if (app.savesChanged >= 0) {
      const read = loadStatus();

      if (!hasRead(savesKey())) holdSlide(read);
    }
  });
</script>

{#if editing !== null}
  <!-- The save editor loads the first time a slot is edited. -->
  {#await version.game === "rac2" ? import("$components/SaveEditorRac2.svelte") : version.game === "rac3" ? import("$components/SaveEditorRac3.svelte") : import("$components/SaveEditor.svelte") then { default: SaveEditor }}
    <SaveEditor
      serial={version.serial}
      slot={editing}
      playing={isPlaying(version)}
      onclose={(changedCard) => {
        editing = null;
        if (changedCard) void loadStatus();
      }}
    />
  {/await}
{/if}

{#if transfer}
  {#await import("$components/SaveTransfer.svelte") then { default: SaveTransfer }}
    <SaveTransfer
      serial={version.serial}
      mode={transfer.mode}
      source={transfer.source}
      sources={copySources}
      {used}
      onclose={(changedCard) => {
        transfer = null;
        if (changedCard) void loadStatus();
      }}
    />
  {/await}
{/if}

<section
  class={["panel saves", { "only-backups": view === "backups" }]}
  aria-label={view === "backups" ? "Backups" : "Saves"}
>
  {#if view === "backups"}
    <div class="row top">
      <h2>Backups</h2>
      <button
        class="small"
        style="margin-left: auto"
        disabled={!status?.exists || creatingBackup || naming}
        onclick={() => void startBackup()}
      >
        <Icon name="save" size={14} />Back up now
      </button>
    </div>
  {/if}
  <div class={["row top", { icons: iconsOnly }]} {@attach fitRow} hidden={view === "backups"}>
    <h2>Saves</h2>
    {#if developer && status?.exists}
      <span class="chip mono folder" title="The memory card's folder">
        {status.gameFolderName ?? version.serial}
      </span>
    {/if}
    <div class="actions">
      {#if developer && status?.exists}
        <button
          class="small"
          onclick={loadStatus}
          disabled={loading}
          title="Read the memory card again"
        >
          {#if loading}<span class="spinner"></span>{:else}<Icon
              name="refresh"
              size={14}
            />{/if}<span class="label">Refresh</span>
        </button>
      {/if}
      {#if used.length}
        <button
          class="small"
          disabled={!supports(app.info, "saveTransfer")}
          onclick={() => (transfer = { mode: "export", source: null })}
          title={iconsOnly ? "Export" : undefined}
        >
          <Icon name="upload" size={14} /><span class="label">Export</span>
        </button>
      {/if}
      {#if importItems.length}
        <Menu text="Import" icon="download" label="Import saves" compact items={importItems} />
      {/if}
      {#if moveItems.length}
        <Menu text="Move" icon="folder" label="Move the save folder" compact items={moveItems} />
      {/if}
      {#if copySources.length}
        <!-- The same game's saves on another disc's card (PAL and US): their own card each. -->
        <button
          class="small"
          disabled={!supports(app.info, "saveTransfer")}
          onclick={() => (transfer = { mode: "copy", source: null })}
          title={iconsOnly ? copyButtonText(copySources) : undefined}
        >
          <Icon name="copy" size={14} /><span class="label">{copyButtonText(copySources)}</span>
        </button>
      {/if}
    </div>
  </div>

  {#if loading && !status}
    <p class="muted row"><span class="spinner"></span>Reading the memory card…</p>
  {:else if status && !status.exists}
    <p class="muted">Your saves show here once you have played and saved.</p>
  {:else if status}
    {#if view === "backups"}
      <!-- The backups' own view: the saves are on the Saves tile. -->
    {:else if used.length}
      <ul class="slots">
        {#each used as slot (slot.slotIndex)}
          <li>
            <span
              class="slot"
              title={developer ? `${slot.filename} · ${size(slot.size)}` : undefined}
            >
              Slot {slot.slotIndex + 1}
            </span>
            <span class="planet">{slot.planetName ?? "Unknown planet"}</span>
            <span class="bolts"><Icon name="bolt" size={14} />{grouped(slot.bolts ?? 0)}</span>
            <span class="when" title={developer ? (slot.timestamp ?? undefined) : undefined}>
              {saved(slot.timestamp)}
            </span>
            {#if slot.mods?.length}
              <!-- Written while mods were loaded (the mark beside the save: port/game/common/lib/mc.c).
                   The names are in the tooltip; the row stays one line. -->
              <span class="modded" title={savedWithMods(slot.mods)}>Mods</span>
            {:else}
              <span></span>
            {/if}
            {#if slot.editable}
              <button
                class="small edit"
                disabled={!supports(app.info, "saveEditing")}
                onclick={() => (editing = slot.slotIndex)}
              >
                <Icon name="edit" size={14} />Edit
              </button>
            {:else}
              <span></span>
            {/if}
          </li>
        {/each}
      </ul>
      {#if empty}<p class="empty">{empty}</p>{/if}
    {:else}
      <p class="muted">
        No saves on this card yet: they show here once you have saved in the game.
      </p>
    {/if}

    {#if status.coopSaves.length && view !== "backups"}
      <!-- A party's saves: never the player's own slots. They are hosted from the game's Multiplayer page. -->
      <h4 class="coop-title">Co-op saves</h4>
      <p class="coop-note">From your parties. Your own saves above are left as they are.</p>
      <ul class="slots">
        {#each status.coopSaves as slot (slot.slotIndex)}
          <li>
            <span class="slot">Co-op {slot.slotIndex + 1}</span>
            <span class="planet">{slot.planetName ?? "Unknown planet"}</span>
            <span class="bolts"><Icon name="bolt" size={14} />{grouped(slot.bolts ?? 0)}</span>
            <span class="when">{saved(slot.timestamp)}</span>
            <span class="modded" title="Whose party this was">{slot.host ?? ""}</span>
            <span></span>
          </li>
        {/each}
      </ul>
    {/if}

    <div class="backups" hidden={view === "saves"}>
      <div class="row" hidden={view === "backups"}>
        <button
          class={["fold grow", { open: showBackups }]}
          aria-expanded={showBackups}
          aria-controls="backups-list"
          onclick={() => (foldOpen = !foldOpen)}
        >
          Backups ({status.backups.length})
        </button>
        <button
          class="small"
          disabled={creatingBackup || naming}
          onclick={() => void startBackup()}
        >
          <Icon name="save" size={14} />Back up now
        </button>
      </div>
      {#if showBackups}
        <div id="backups-list" class="open-list" transition:slide={fold}>
          {#if naming}
            <div class="row take">
              <input
                bind:this={noteInput}
                type="text"
                aria-label="A name for the backup"
                placeholder="Name it, if you like: before the last boss"
                bind:value={backupNote}
                disabled={creatingBackup}
                onkeydown={(e) => {
                  if (e.key === "Enter") void createBackup();
                  if (e.key === "Escape") naming = false;
                }}
              />
              <button class="primary small" disabled={creatingBackup} onclick={createBackup}>
                {#if creatingBackup}<span class="spinner"></span>{/if}Back up
              </button>
              <button
                class="ghost small"
                disabled={creatingBackup}
                onclick={() => (naming = false)}
              >
                Cancel
              </button>
            </div>
          {/if}
          {#if status.backups.length}
            <ul class="list">
              {#each status.backups as backup (backup.name)}
                <li>
                  <!-- The date under the name, so a long name does not hide it on a narrow screen. -->
                  <span class="grow named">
                    <strong class="clip">{backupLabel(backup)}</strong>
                    <span class="dim clip">{when(backup.createdMillis / 1000)}</span>
                  </span>
                  {#if developer}
                    <span class="chip mono" title={backup.name}>{size(backup.totalSize)}</span>
                  {/if}
                  <button
                    class="ghost small restore"
                    disabled={restoringBackupName === backup.name ||
                      !supports(app.info, "saveEditing")}
                    onclick={() => void restoreBackup(backup)}
                  >
                    {#if restoringBackupName === backup.name}<span class="spinner"
                      ></span>{/if}Restore
                  </button>
                </li>
              {/each}
            </ul>
          {:else if !naming}
            <p class="muted small-text">
              No backups yet. The launcher also takes one by itself before the save editor writes.
            </p>
          {/if}
        </div>
      {/if}
    </div>
  {/if}
</section>

<style>
  .saves {
    display: flex;
    flex-direction: column;
    gap: 12px;
  }

  .saves {
    container-type: inline-size;
  }

  /* One line: the title and the buttons keep their width, the card's folder shortens. */
  .top {
    flex-wrap: nowrap;
    gap: 8px;
  }

  .top h2 {
    flex: none;
    margin: 0;
  }

  .folder {
    flex: 0 1 auto;
    min-width: 6em;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .actions {
    display: flex;
    flex: none;
    margin-left: auto;
    gap: 6px;
  }

  /* Icons only: the words are still read out. */
  .icons .actions :global(.label) {
    position: absolute;
    width: 1px;
    height: 1px;
    overflow: hidden;
    clip-path: inset(50%);
    white-space: nowrap;
  }

  /* Two lines a slot, at any width: the planet over its bolts, time and mods; Edit beside both.
     One line spread over a wide panel left the numbers far from their planet. */
  /* .saves: over the row's base columns, which come later in the file. The mods badge follows
     the time. */
  .saves .slots li {
    grid-template-columns: 52px auto auto minmax(0, 1fr) auto;
    grid-template-areas:
      "slot planet planet planet edit"
      "slot bolts when mods edit";
    gap: 2px 12px;
    padding: 10px 2px;
  }

  .slots li > :nth-child(1) {
    grid-area: slot;
    align-self: start;
    padding-top: 2px;
  }

  .slots li > :nth-child(2) {
    grid-area: planet;
  }

  .slots li > :nth-child(3) {
    grid-area: bolts;
  }

  .slots li > :nth-child(4) {
    grid-area: when;
  }

  .slots li > :nth-child(5) {
    grid-area: mods;
    justify-self: start;
  }

  .slots li > :nth-child(6) {
    grid-area: edit;
    justify-self: end;
  }

  ul {
    margin: 0;
    padding: 0;
    list-style: none;
  }

  /* One used slot per row, the columns aligned down the list. */
  .coop-title {
    margin: 8px 0 0;
    font-size: inherit;
  }

  .coop-note {
    margin: 0;
    font-size: 0.8125rem;
    color: var(--dim);
  }

  .slots li {
    display: grid;
    grid-template-columns: 60px minmax(0, 1fr) auto minmax(0, auto) auto auto;
    align-items: center;
    gap: 14px;
    padding: 9px 2px;
    border-bottom: 1px solid var(--line);
    font-variant-numeric: tabular-nums;
  }

  .slot {
    font-size: 0.8125rem;
    color: var(--dim);
    /* "Co-op 1" on one line. */
    white-space: nowrap;
  }

  .planet {
    font-weight: 600;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  /* A save written while mods were loaded; the mods themselves are in the tooltip. */
  .modded {
    font-size: 0.6875rem;
    font-weight: 600;
    letter-spacing: 0.04em;
    text-transform: uppercase;
    color: var(--amber);
    background: color-mix(in srgb, var(--amber) 12%, transparent);
    border-radius: 6px;
    padding: 2px 7px;
    cursor: help;
  }

  .bolts {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    color: var(--amber);
    font-weight: 600;
  }

  .when {
    font-size: 0.8125rem;
    color: var(--soft);
    white-space: nowrap;
  }

  .empty {
    margin: 0;
    font-size: 0.8125rem;
    color: var(--dim);
  }

  /* A contributor's detail: a small mono chip, never glued to a player's words. */
  .chip {
    font-size: 0.75rem;
    color: var(--soft);
    background: var(--control);
    border-radius: 7px;
    padding: 2px 8px;
    white-space: nowrap;
  }

  .backups[hidden],
  .top[hidden],
  .row[hidden] {
    display: none;
  }

  /* The backups' own view: no line over them, the list from the panel's edge. */
  .only-backups .backups {
    padding-top: 0;
    border-top: 0;
  }

  .only-backups .open-list {
    padding-left: 0;
  }

  .backups {
    display: flex;
    flex-direction: column;
    gap: 10px;
    padding-top: 12px;
    border-top: 1px solid var(--line);
  }

  /* The backups' fold: a line that opens, like the logs' in Help. */
  .fold {
    justify-content: flex-start;
    gap: 8px;
    border: 0;
    background: none;
    box-shadow: none;
    color: var(--lav);
    font-weight: 600;
    /* Room on both sides, so the triangle sits inside the fill a hover gives it; the negative
     margin keeps the words in line with the text around. */
    padding: 8px 12px;
    margin-left: -12px;
  }

  .fold::before {
    content: "";
    border-left: 5px solid currentColor;
    border-top: 4px solid transparent;
    border-bottom: 4px solid transparent;
    transition: transform 0.15s;
  }

  .fold.open::before {
    transform: rotate(90deg);
  }

  .open-list {
    display: flex;
    flex-direction: column;
    gap: 8px;
    padding-left: 14px;
  }

  .take input {
    flex: 1;
    min-width: 0;
  }

  .list li {
    display: flex;
    align-items: center;
    gap: 12px;
    padding: 4px 0;
  }

  .list strong {
    font-weight: 600;
  }

  .named {
    display: flex;
    flex-direction: column;
    line-height: 1.35;
  }

  .named .dim {
    font-size: 0.8125rem;
  }

  .restore {
    color: var(--amber);
  }

  .small-text {
    font-size: 0.8125rem;
  }
</style>
