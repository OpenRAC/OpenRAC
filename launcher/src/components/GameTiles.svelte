<script module lang="ts">
  export type Tile = "saves" | "backups" | "logs" | "storage";
</script>

<script lang="ts">
  // The desktop's game page under the band: four tiles in a row (Saves, Backups, Logs, Storage), each with
  // a number and one line, and the picked one open under them, the page's full width.
  import Icon from "$components/Icon.svelte";
  import ReportsBlock from "$components/ReportsBlock.svelte";
  import SaveManagerBlock from "$components/SaveManagerBlock.svelte";
  import StorageBlock, { sizeText } from "$components/StorageBlock.svelte";
  import type { GameSaveStatus, StorageView, VersionView } from "$lib/api";
  import { app } from "$lib/app.svelte";
  import { when } from "$lib/reports";
  import { backupLabel, newestSave, savedSeconds } from "$lib/saves";

  let {
    version,
    program = null,
    tab = $bindable("saves"),
  }: { version: VersionView; program?: string | null; tab?: Tile } = $props();

  let status = $state<GameSaveStatus | null>(null);
  let logs = $state({ read: false, logs: 0, crashed: false });
  let space = $state<StorageView | null>(null);

  const latest = $derived(status ? newestSave(status.slots) : null);
  const usedCount = $derived(status?.slots.filter((s) => s.exists && !s.isEmpty).length ?? 0);
  const newestBackup = $derived(
    status?.backups.reduce<(typeof status.backups)[number] | null>(
      (a, b) => (a && a.createdMillis >= b.createdMillis ? a : b),
      null,
    ) ?? null,
  );

  /** `when` in the middle of a line: "today at 6:43 PM", but "October 9 at 5:01 PM" as it is. */
  const lower = (text: string) => text.replace(/^(Today|Yesterday)\b/, (w) => w.toLowerCase());

  const tiles = $derived.by(() => {
    const saves = !status
      ? { value: "…", line: "Reading the memory card" }
      : !status.exists || !latest
        ? { value: "None yet", line: "They show here once you save" }
        : {
            value: `${usedCount} of ${status.slots.length}`,
            line: `Latest: ${latest.planetName ?? "Unknown planet"}, ${lower(when(savedSeconds(latest) ?? 0))}`,
          };
    const backups = !status
      ? { value: "…", line: "" }
      : newestBackup
        ? {
            value: String(status.backups.length),
            line: `${backupLabel(newestBackup)}, ${lower(when(newestBackup.createdMillis / 1000))}`,
          }
        : { value: "0", line: "Back up your saves any time" };
    const detailed = app.config?.detailedGameLog ? "Detailed logs on" : "Detailed logs off";
    const reports = !logs.read
      ? { value: "…", line: detailed }
      : logs.crashed
        ? { value: "Crashed", line: "See what to send us" }
        : { value: logs.logs ? String(logs.logs) : "None yet", line: detailed };

    const biggest = space?.parts[0];
    const storage = !space
      ? { value: "…", line: "Measuring" }
      : biggest && space.total > 0
        ? {
            value: sizeText(space.total),
            line: `${biggest.label} ${Math.round((biggest.bytes / space.total) * 100)}%`,
          }
        : { value: "0", line: "Nothing installed yet" };

    return [
      { id: "saves" as const, name: "Saves", icon: "save" as const, ...saves, alert: false },
      { id: "backups" as const, name: "Backups", icon: "copy" as const, ...backups, alert: false },
      { id: "logs" as const, name: "Logs", icon: "book" as const, ...reports, alert: logs.crashed },
      {
        id: "storage" as const,
        name: "Storage",
        icon: "folder" as const,
        ...storage,
        alert: false,
      },
    ];
  });

  /** Left and right move between the tiles, as in any row of tabs. */
  function keys(e: KeyboardEvent) {
    const order: Tile[] = ["saves", "backups", "logs", "storage"];
    const step = e.key === "ArrowRight" ? 1 : e.key === "ArrowLeft" ? -1 : 0;

    if (!step) return;
    e.preventDefault();
    tab = order[(order.indexOf(tab) + step + order.length) % order.length] ?? "saves";
    document.getElementById(`tile-${tab}`)?.focus();
  }
</script>

<div
  class="tiles"
  role="tablist"
  aria-label="Saves, backups, logs and storage"
  tabindex="-1"
  onkeydown={keys}
>
  {#each tiles as t (t.id)}
    <button
      id={`tile-${t.id}`}
      class="tile"
      class:alert={t.alert}
      role="tab"
      aria-selected={tab === t.id}
      aria-controls={`tile-panel-${t.id}`}
      tabindex={tab === t.id ? 0 : -1}
      onclick={() => (tab = t.id)}
    >
      <span class="name"><Icon name={t.icon} size={16} />{t.name}</span>
      <span class="value">{t.value}</span>
      <span class="line">{t.line}</span>
    </button>
  {/each}
</div>

<!-- One card read for both views: Saves and Backups are two looks at the same block. -->
<div
  id={tab === "logs" || tab === "storage" ? undefined : `tile-panel-${tab}`}
  role="tabpanel"
  aria-labelledby={`tile-${tab}`}
  hidden={tab === "logs" || tab === "storage"}
>
  <SaveManagerBlock
    {version}
    view={tab === "backups" ? "backups" : "saves"}
    onstatus={(s) => (status = s)}
  />
</div>
<div id="tile-panel-logs" role="tabpanel" aria-labelledby="tile-logs" hidden={tab !== "logs"}>
  <ReportsBlock game={version.game} {program} title="Logs" onsummary={(s) => (logs = s)} />
</div>
<div
  id="tile-panel-storage"
  role="tabpanel"
  aria-labelledby="tile-storage"
  hidden={tab !== "storage"}
>
  <StorageBlock {version} onsummary={(s) => (space = s)} />
</div>

<style>
  .tiles {
    display: grid;
    grid-template-columns: repeat(4, minmax(0, 1fr));
    gap: 12px;
    outline: none;
  }

  /* A tile is a card: no edge, the picked one in the gold tint of what is on. Compact (user
     decision): the name and its value on one line, the detail under them. */
  .tile {
    display: grid;
    grid-template-columns: minmax(0, 1fr) auto;
    align-items: baseline;
    column-gap: 12px;
    row-gap: 2px;
    min-width: 0;
    padding: 11px 16px;
    border-radius: var(--radius);
    background: var(--panel);
    color: var(--soft);
    text-align: left;
  }

  .tile[aria-selected="true"] {
    background: var(--on-fill);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .tile:hover:not([aria-selected="true"]) {
      background: var(--panel-hi);
    }
  }

  .name {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    font-weight: 600;
  }

  .tile[aria-selected="true"] .name {
    color: var(--amber);
  }

  .value {
    font-family: var(--font-head);
    font-size: 1.0625rem;
    font-weight: 600;
    color: var(--gold);
    font-variant-numeric: tabular-nums;
  }

  .alert .value {
    color: var(--err);
  }

  .line {
    grid-column: 1 / -1;
    max-width: 100%;
    overflow: hidden;
    font-size: 0.8125rem;
    font-weight: 400;
    color: var(--dim);
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  [hidden] {
    display: none;
  }
</style>
