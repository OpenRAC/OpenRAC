<script lang="ts">
  // Develop: everything a contributor runs, in one place, always in the header. The list on the
  // left is the overview (the games in reach, the last runs, the environment), every version of
  // every game with how far its decompilation is, and the console; beside it, the one chosen
  // (app.develop). Android has no list beside it: the page is for the game picked in Games (its
  // chip at the top right goes back there), with the overview, its versions, one per region, and
  // the console in a row of tabs. Only what Android runs is there (core/src/actions.rs, runs_on).
  import DevView from "$components/DevView.svelte";
  import GameChip from "$components/GameChip.svelte";
  import Icon from "$components/Icon.svelte";
  import SideFrame from "$components/SideFrame.svelte";
  import SideList from "$components/SideList.svelte";
  import { onAndroid } from "$lib/api";
  import { app, jobs, pendingJobs } from "$lib/app.svelte";
  import { pct } from "$lib/format";
  import { regionLabel, shortTitle, type SideEntry } from "$lib/labels";
  import { gameThumb } from "$lib/media";
  import { playerVersion } from "$lib/player.svelte";
  import { tablist } from "$lib/tabs";
  import { themeStyle } from "$lib/themes";

  const games = $derived(app.library?.games ?? []);
  const pending = $derived(pendingJobs());
  const failed = $derived(jobs.list.filter((j) => j.state === "failed").length);

  const entries = $derived<SideEntry[]>([
    {
      key: "checkout",
      name: "Overview",
      icon: "library",
      group: "Develop",
      state: {
        text: `${games.flatMap((g) => g.versions).filter((v) => v.status.disc.state === "found").length} of ${games.flatMap((g) => g.versions).length} discs found`,
        tone: "info",
      },
    },
    ...games.flatMap((game, gi) =>
      game.versions.map((v, vi) => ({
        key: v.key,
        name: shortTitle(game.title),
        art: gameThumb(game.id),
        // Each version its own disc: the NTSC-U or the PAL print (as Games' list).
        disc: { game: game.id, version: v.name, title: game.title },
        style: themeStyle(game.id),
        group: gi === 0 && vi === 0 ? "Versions" : undefined,
        state: v.progress
          ? { text: `${regionLabel(v.name)} · ${pct(v.progress.percent)}`, tone: "ok" as const }
          : { text: `${regionLabel(v.name)} · no report yet`, tone: "info" as const },
      })),
    ),
    {
      key: "console",
      name: "Console",
      icon: "terminal",
      group: "Jobs",
      state: pending
        ? { text: `${pending} running or waiting`, tone: "warn", busy: true }
        : failed
          ? { text: `${failed} failed`, tone: "warn" }
          : { text: jobs.list.length ? "Nothing running" : "Nothing has run yet", tone: "info" },
    },
  ]);

  /** Android: the game picked in Games, and the tab open, one of its versions or the console. */
  const picked = $derived(
    games.find((g) => g.id === app.version?.split("/")[0]) ?? games[0] ?? null,
  );
  const tab = $derived.by(() => {
    if (!picked || app.develop === "console" || app.develop === "checkout") return app.develop;
    if (picked.versions.some((v) => v.key === app.develop)) return app.develop;

    return (playerVersion(picked) ?? picked.versions[0])?.key ?? "console";
  });
  const selected = $derived(onAndroid ? tab : app.develop);
</script>

{#if onAndroid}
  <div class="page" style={picked ? themeStyle(picked.id) : ""}>
    <div class="intro">
      <h1 class="grow">Develop</h1>
      {#if picked}<GameChip title={picked.title} what="development" />{/if}
    </div>
    {#if picked}
      <div class="tabs" role="tablist" aria-label="Versions and the console" {@attach tablist}>
        <button
          role="tab"
          aria-selected={tab === "checkout"}
          tabindex={tab === "checkout" ? 0 : -1}
          class={{ on: tab === "checkout" }}
          onclick={() => (app.develop = "checkout")}
        >
          Overview
        </button>
        {#each picked.versions as v (v.key)}
          <button
            role="tab"
            aria-selected={tab === v.key}
            tabindex={tab === v.key ? 0 : -1}
            class={{ on: tab === v.key }}
            onclick={() => (app.develop = v.key)}
          >
            {regionLabel(v.name)}<span class="dim">
              {v.progress ? pct(v.progress.percent) : "–"}
            </span>
          </button>
        {/each}
        <button
          role="tab"
          aria-selected={tab === "console"}
          tabindex={tab === "console" ? 0 : -1}
          class={{ on: tab === "console" }}
          onclick={() => (app.develop = "console")}
        >
          <Icon name="terminal" size={16} />Console{#if pending}<span class="busy">
              {pending}
            </span>{/if}
        </button>
      </div>
    {/if}
    <DevView {selected} />
  </div>
{:else}
  <SideFrame>
    {#snippet list()}
      <SideList
        {entries}
        selected={app.develop}
        onpick={(key) => (app.develop = key)}
        label="Develop"
      />
    {/snippet}
    <div class="page">
      <h1 class="sr">Develop</h1>
      <DevView {selected} />
    </div>
  </SideFrame>
{/if}

<style>
  .page {
    max-width: var(--page-max, 1080px);
    margin: 0 auto;
    padding: var(--page-top, 24px) var(--page-x, 24px) var(--page-bottom, 48px);
    display: flex;
    flex-direction: column;
    gap: var(--page-gap, 18px);
  }

  .intro {
    display: flex;
    align-items: center;
    flex-wrap: wrap;
    gap: 12px 24px;
  }

  /* The page's name, as Mods' on Android: the game's own typeface is its chip's. */
  .intro h1 {
    font-weight: 600;
    color: var(--text);
  }

  /* Android: the game's versions and the console, as Mods' tabs. */
  .tabs {
    display: flex;
    align-self: flex-start;
    flex-wrap: wrap;
    /* Each tab a button of its own, with room between: no strip joining them. */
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

  .tabs button:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .tabs .dim {
    font-weight: 500;
    font-variant-numeric: tabular-nums;
  }

  .busy {
    min-width: 20px;
    padding: 0 6px;
    border-radius: var(--radius-sm);
    background: color-mix(in srgb, var(--warn) 22%, transparent);
    color: var(--warn);
    font-size: 0.75rem;
    text-align: center;
  }

  /* A heading for screen readers: the header's tab and the list already name the place. */
  .sr {
    position: absolute;
    width: 1px;
    height: 1px;
    overflow: hidden;
    clip-path: inset(50%);
  }
</style>
