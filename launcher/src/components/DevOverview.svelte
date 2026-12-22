<script lang="ts">
  // Develop's first view: what a contributor does every day. Each game they have, with how far
  // its decompilation is and Build, Play and its page one press away; what ran last; then the
  // environment and the checkout's own steps.
  import { type GameView, type VersionView } from "$lib/api";
  import { app, jobs, openDevelop, refresh, run } from "$lib/app.svelte";
  import { pct } from "$lib/format";
  import { regionLabel, shortTitle } from "$lib/labels";
  import { isPlaying, playerAct, playerState } from "$lib/player.svelte";
  import type { JobState } from "$lib/queue";
  import { when } from "$lib/reports";

  import DevCheckout from "./DevCheckout.svelte";
  import DevEnvironment from "./DevEnvironment.svelte";
  import Icon from "./Icon.svelte";

  const games = $derived(app.library?.games ?? []);

  /** The versions in reach: set up, or with a disc image found. The one set up first. */
  const rows = $derived(
    games
      .flatMap((game) =>
        game.versions
          .filter(
            (v) => game.install?.extracted?.version === v.key || v.status.disc.state === "found",
          )
          .map((v) => ({ game, v, setUp: game.install?.extracted?.version === v.key })),
      )
      .toSorted((a, b) => Number(b.setUp) - Number(a.setUp)),
  );

  const step = (v: VersionView, id: string) =>
    v.actions.find((a) => a.id === id && a.thisPlatform) ?? null;
  const busy = (v: VersionView) =>
    jobs.list.some(
      (j) =>
        (j.state === "running" || j.state === "queued") &&
        j.scope.kind === "version" &&
        j.scope.key === v.key,
    );

  function build(v: VersionView) {
    const action = step(v, "port-build");

    if (action) void run({ kind: "version", key: v.key }, action);
  }

  function play(game: GameView, v: VersionView) {
    void playerAct(v, playerState(game, v));
  }

  const recent = $derived([...jobs.list].reverse().slice(0, 5));
  const TONE: Record<JobState, string> = {
    succeeded: "ok",
    failed: "err",
    cancelled: "dim",
    running: "warn",
    queued: "dim",
  };
  const WORD: Record<JobState, string> = {
    succeeded: "Done",
    failed: "Failed",
    cancelled: "Stopped",
    running: "Running",
    queued: "Waiting",
  };
</script>

<section class="panel" aria-labelledby="dev-games-title">
  <div class="row">
    <h2 id="dev-games-title" class="grow">Your games</h2>
    <button class="ghost small" onclick={() => void refresh()}>
      <Icon name="refresh" size={14} />Refresh
    </button>
  </div>
  {#if rows.length}
    <ul class="list">
      {#each rows as { game, v } (v.key)}
        {const state = $derived(playerState(game, v))}
        {const builds = $derived(step(v, "port-build"))}
        <li>
          <span class="what">
            <b>{shortTitle(game.title)} <span class="region">{regionLabel(v.name)}</span></b>
            <small>
              {[
                state.status,
                v.progress ? `${pct(v.progress.percent)} decompiled` : "",
                v.portCleanReason ?? "",
              ]
                .filter(Boolean)
                .join(" · ")}
            </small>
          </span>
          {#if builds}
            <button
              class="small"
              disabled={!builds.runnable || busy(v) || isPlaying(v)}
              title={builds.runnable ? undefined : builds.blockers.join(", ")}
              onclick={() => {
                build(v);
              }}
            >
              <Icon name="build" size={14} />Build
            </button>
          {/if}
          <button
            class="small"
            disabled={state.disabled || busy(v)}
            title={state.hint || undefined}
            onclick={() => {
              play(game, v);
            }}
          >
            <Icon name={state.icon} size={14} />{state.label}
          </button>
          <button
            class="small"
            aria-label={`All steps of ${game.title} ${regionLabel(v.name)}`}
            onclick={() => {
              openDevelop(v.key);
            }}
          >
            Steps<Icon name="next" size={14} />
          </button>
        </li>
      {/each}
    </ul>
  {:else}
    <p class="dim">No game yet. Set one up on Games, or put a disc image in baserom/.</p>
  {/if}
</section>

<section class="panel" aria-labelledby="dev-recent-title">
  <div class="row">
    <h2 id="dev-recent-title" class="grow">Last runs</h2>
    <button
      class="ghost small"
      onclick={() => {
        openDevelop("console");
      }}
    >
      <Icon name="terminal" size={14} />Console
    </button>
  </div>
  {#if recent.length}
    <ul class="list">
      {#each recent as job (job.key)}
        <li>
          <span class="what">
            <b>{job.title}</b>
            <small>
              <span class={TONE[job.state]}>{WORD[job.state]}</span>{[
                "",
                (job.endedAt ?? job.startedAt)
                  ? when((job.endedAt ?? job.startedAt ?? 0) / 1000)
                  : "",
                job.state === "failed" && job.code !== null ? `exit ${job.code}` : "",
              ]
                .filter((part, i) => i === 0 || part)
                .join(" · ")}
            </small>
          </span>
          <button
            class="small"
            onclick={() => {
              jobs.selected = job.key;
              openDevelop("console");
            }}
          >
            Output
          </button>
        </li>
      {/each}
    </ul>
  {:else}
    <p class="dim">Nothing has run yet.</p>
  {/if}
</section>

<DevEnvironment />
{#if app.config?.developer}<DevCheckout />{/if}

<style>
  .list {
    display: flex;
    flex-direction: column;
    gap: 2px;
    margin: 10px 0 0;
    padding: 0;
    list-style: none;
  }

  .list li {
    display: flex;
    align-items: center;
    gap: 8px;
    min-height: 52px;
    padding: 6px 10px;
    border-radius: var(--radius-sm);
  }

  .list li:nth-child(odd) {
    background: color-mix(in srgb, var(--panel-hi) 50%, transparent);
  }

  .what {
    flex: 1;
    display: flex;
    flex-direction: column;
    min-width: 0;
  }

  .what b {
    overflow: hidden;
    color: var(--text);
    font-size: 0.875rem;
    font-weight: 600;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .what small {
    overflow: hidden;
    color: var(--dim);
    font-size: 0.75rem;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .region {
    margin-left: 4px;
    color: var(--glow, var(--soft));
    font-size: 0.75rem;
    letter-spacing: 0.08em;
  }

  .dim {
    margin: 10px 0 0;
    color: var(--dim);
    font-size: 0.875rem;
  }

  .ok {
    color: var(--ok);
  }

  .err {
    color: var(--err);
  }

  .warn {
    color: var(--warn);
  }
</style>
