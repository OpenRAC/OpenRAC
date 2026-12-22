<script lang="ts">
  // A game's differences from the original: what its PC port does otherwise than the PS2 game,
  // from port/game/<game>/differences.json (core/src/differences.rs). Grouped: the game fixes by
  // what they are about (widescreen, HUD and menus, gameplay, limits), each with a switch bound to
  // the port's own setting (only here: the game's menus do not list them), then the guards that
  // keep it from crashing, then what comes with being a PC program.
  // Each entry folds open to say what the original does and what the port does, and why. Where
  // in the code it is, and the settings file, are a contributor's details: with developer tools on.
  // Each group is closed under its title and a line of what it holds, until opened, so the page
  // stays short. `foldable` (Android): the whole panel folds the same way.
  import { fly, slide } from "svelte/transition";

  import { api, type Differences, type DifferenceView, type VersionView } from "$lib/api";
  import { app, toast } from "$lib/app.svelte";
  import {
    differencesSummary,
    groupDifferences,
    groupSummary,
    splitVersion,
  } from "$lib/differences";
  import { arrive, fold } from "$lib/motion";
  import { isPlaying } from "$lib/player.svelte";

  import FoldHead from "./FoldHead.svelte";
  import Icon from "./Icon.svelte";

  let { version, foldable = false }: { version: VersionView; foldable?: boolean } = $props();
  let unfolded = $state(false);

  const developer = $derived(app.config?.developer ?? false);
  const playing = $derived(isPlaying(version));

  let data = $state<Differences | null>(null);
  /** The entries folded open, by id. */
  let open = $state<Record<string, boolean>>({});
  /** The groups folded open, by id: all closed at first. */
  let shown = $state<Record<string, boolean>>({});
  /** The fix being written, by id. */
  let saving = $state<string | null>(null);

  /** The newest read wins: switching games while one is read drops the older answer. */
  let reading = 0;
  $effect(() => {
    const [game, disc] = splitVersion(version.key);
    const mine = ++reading;

    data = null;
    open = {};
    shown = {};
    void api
      .differences(game, disc)
      .then((d) => {
        if (mine === reading) data = d;
      })
      .catch(() => undefined);
  });

  const groups = $derived(groupDifferences(data?.entries ?? []));

  async function setFix(entry: DifferenceView, on: boolean) {
    if (!data || playing) return; // the running game would save over it
    saving = entry.id;

    try {
      data = await api.setGameFix(data.game, data.version, entry.id, on);
    } catch (e) {
      toast(`${entry.name} could not be changed: ${String(e)}`, "error");
    } finally {
      saving = null;
    }
  }
</script>

{#if data && groups.length}
  <section class="panel differences" aria-labelledby="differences-title" in:fly|global={arrive()}>
    {#if foldable}
      <FoldHead
        title="Fixes and changes"
        id="differences-title"
        controls="differences-list"
        line={differencesSummary(data.entries)}
        bind:open={unfolded}
      />
    {:else}
      <div class="row top">
        <h2 id="differences-title" class="grow">Fixes and changes</h2>
        {#if developer}<span class="chip mono" title="The game's settings file">
            {data.settingsFile}
          </span>{/if}
      </div>
    {/if}
    {#if !foldable || unfolded}
      <div id="differences-list" class="list" transition:slide={fold}>
        {#if foldable && developer}<span class="chip mono" title="The game's settings file">
            {data.settingsFile}
          </span>{/if}
        <p class="muted">
          What this PC version does otherwise than the PlayStation 2 game, and why. A fix that is on
          is the port's; off plays as on a PlayStation 2.
        </p>
        {#if playing && groups.some((g) => g.fixes)}
          <p class="about warn">
            The game is running, so the fixes are locked: it would save over a change made now.
            Change them here once it has closed.
          </p>
        {/if}

        {#each groups as group (group.id)}
          {const listId = $derived(`differences-group-${group.id}`)}
          <div class="group">
            <button
              class="group-head"
              aria-expanded={!!shown[group.id]}
              aria-controls={listId}
              onclick={() => (shown[group.id] = !shown[group.id])}
            >
              <h3>{group.title}</h3>
              <span class="count">{groupSummary(group)}</span>
              <span class={["chevron", { open: shown[group.id] }]}>
                <Icon name="down" size={16} />
              </span>
            </button>
            {#if shown[group.id]}
              <div id={listId} transition:slide={fold}>
                <p class="about">{group.about}</p>
                <ul>
                  {#each group.entries as entry (entry.id)}
                    {const id = $derived(`difference-${entry.id}`)}
                    <li>
                      <div class="head">
                        <button
                          class={["fold grow", { open: open[entry.id] }]}
                          aria-expanded={!!open[entry.id]}
                          aria-controls={id}
                          onclick={() => (open[entry.id] = !open[entry.id])}
                        >
                          {entry.name}
                        </button>
                        {#if entry.kind === "fix"}
                          <span class={["state", { original: entry.on === false }]}>
                            {entry.on ? "On" : "Original"}
                          </span>
                          <input
                            type="checkbox"
                            class="switch"
                            role="switch"
                            aria-label={`${entry.name}: on is the port's fix, off plays as the original`}
                            checked={entry.on ?? true}
                            disabled={playing || saving === entry.id}
                            onchange={(ev) => void setFix(entry, ev.currentTarget.checked)}
                          />
                        {:else if entry.kind === "guard" || entry.kind === "always"}
                          <span class="state">Always on</span>
                        {/if}
                      </div>
                      {#if open[entry.id]}
                        <div {id} class="explain" transition:slide={fold}>
                          <p><strong>On a PlayStation 2</strong>{entry.original}</p>
                          <p><strong>In OpenRAC</strong>{entry.port}</p>
                          {#if developer && entry.refs.length}
                            <p class="refs mono">
                              {#if entry.setting}{entry.setting.key} ·
                              {/if}{entry.refs.join(" · ")}
                            </p>
                          {/if}
                        </div>
                      {/if}
                    </li>
                  {/each}
                </ul>
              </div>
            {/if}
          </div>
        {/each}
      </div>
    {/if}
  </section>
{/if}

<style>
  .differences {
    position: relative;
    z-index: 1;
    display: flex;
    flex-direction: column;
    gap: 12px;
  }

  /* One line: the title and the file's chip shorten with "…" rather than wrap. */
  .top {
    flex-wrap: nowrap;
  }

  .top h2 {
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .top .chip {
    flex: 0 1 auto;
    min-width: 6em;
  }

  .list {
    display: flex;
    flex-direction: column;
    gap: 12px;
  }

  /* A contributor's detail: a small mono chip. */
  .chip {
    max-width: 100%;
    overflow: hidden;
    text-overflow: ellipsis;
    font-size: 0.75rem;
    color: var(--soft);
    background: var(--control);
    border-radius: 7px;
    padding: 2px 8px;
    white-space: nowrap;
  }

  .group {
    display: flex;
    flex-direction: column;
    gap: 4px;
    padding-top: 12px;
    border-top: 1px solid var(--line);
  }

  /* A group's title row: the whole row folds it; what it holds on the right, one line.
     Room on both sides inside a hover's fill, as an entry's row below. */
  .group-head {
    display: flex;
    align-items: center;
    gap: 12px;
    width: calc(100% + 24px);
    min-height: 40px;
    padding: 0 12px;
    margin-inline: -12px;
    border: 0;
    background: none;
    box-shadow: none;
    color: inherit;
    text-align: left;
  }

  .group-head h3 {
    flex: 1;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .count {
    flex: 0 1 auto;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .chevron {
    flex: none;
    display: grid;
    place-items: center;
    color: var(--lav);
    transition: transform var(--fast) var(--ease);
  }

  .chevron.open {
    transform: rotate(180deg);
  }

  .group-head:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
    border-radius: 6px;
  }

  .about {
    font-size: 0.8125rem;
    color: var(--soft);
    max-width: 68ch;
  }

  .about.warn {
    color: var(--amber);
  }

  ul {
    margin: 4px 0 0;
    padding: 0;
    list-style: none;
  }

  /* A row an entry: its name, which folds the explanation open, and a fix's switch. */
  li + li {
    border-top: 1px solid var(--line);
  }

  .head {
    display: flex;
    align-items: center;
    gap: 12px;
    min-height: 48px;
  }

  .fold {
    justify-content: flex-start;
    gap: 8px;
    border: 0;
    background: none;
    box-shadow: none;
    color: var(--text);
    font-weight: 600;
    text-align: left;
    /* Room on both sides, so the triangle sits inside the fill a hover gives it; the negative
     margin keeps the words in line with the text around. */
    padding: 8px 12px;
    margin-left: -12px;
  }

  .fold::before {
    content: "";
    flex: none;
    border-left: 5px solid var(--lav);
    border-top: 4px solid transparent;
    border-bottom: 4px solid transparent;
    transition: transform var(--fast) var(--ease);
  }

  .fold.open::before {
    transform: rotate(90deg);
  }

  .fold:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .state {
    flex: none;
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .state.original {
    color: var(--amber);
  }

  .explain {
    display: flex;
    flex-direction: column;
    gap: 6px;
    padding: 0 0 12px 13px;
    font-size: 0.875rem;
    color: var(--body);
    max-width: 72ch;
  }

  .explain strong {
    display: block;
    font-size: 0.75rem;
    font-weight: 600;
    letter-spacing: 0.02em;
    color: var(--lav);
  }

  .refs {
    color: var(--dim);
    overflow-wrap: anywhere;
  }
</style>
