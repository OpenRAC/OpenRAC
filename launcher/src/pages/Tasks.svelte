<script lang="ts">
  // Activity: what the launcher did for the player's games, in words. Each job is a row: what it
  // does or did, how long it took, Stop while it runs; what it printed folds under "Show output",
  // to copy and send us when something failed. With developer tools on, a finished
  // check or build can be run again.
  import Icon from "$components/Icon.svelte";
  import { type ActionView } from "$lib/api";
  import { app, cancel, clearFinished, clock, jobs, run } from "$lib/app.svelte";
  import { copyText } from "$lib/clipboard";
  import { jobDuration, jobTranscript, TRANSCRIPT_REFUSED } from "$lib/jobText";
  import { isGame, jobOutputLines, phaseLabel, readProgress } from "$lib/progress";
  import type { Job } from "$lib/queue";

  const developer = $derived(app.config?.developer ?? false);
  const list = $derived([...jobs.list].reverse());
  const finished = $derived(jobs.list.some((j) => j.state !== "queued" && j.state !== "running"));
  const live = (j: Job) => j.state === "queued" || j.state === "running";
  /** Which jobs' output is unfolded; a failed or selected one opens by itself. */
  const opened = $state<Record<number, boolean>>({});
  const showOutput = (job: Job) =>
    opened[job.key] ?? (job.key === jobs.selected || job.state === "failed");
  /** The most lines of output written out on the page. */
  const SHOWN = 400;

  /** What a finished job did, in the player's words. */
  function did(job: Job): string {
    if (job.actionId.startsWith("install:")) return "Setup from your disc done.";

    switch (job.actionId) {
      case "port-build":
        return "Built the game for this computer.";
      case "port-levels":
        return "Read the levels from your disc.";
      case "port-levels-check":
        return "Checked the levels: the game can draw every one.";
      case "play":
      case "play-edited":
        return "Played.";
      default:
        return "Done.";
    }
  }

  /** One line under the job's name: the step it is on, or how it ended. */
  function line(job: Job): string {
    if (live(job)) {
      const progress = readProgress(job.actionId, job.lines);
      const how =
        progress.percent !== null
          ? ` · ${Math.round(progress.percent)} %`
          : progress.note
            ? ` · ${progress.note}`
            : "";

      return `${phaseLabel(job, clock.now)}${how}`;
    }

    if (job.state === "succeeded") return did(job);
    if (job.state === "cancelled") return "Stopped before it finished.";
    // The game ended by itself: it may have crashed, or it may have been closed. Its page says
    // which, so this does not claim a crash.
    if (isGame(job)) return "The game stopped. Its page has what happened.";

    return "It did not finish. Copy what it printed and send it to us on GitHub or Discord.";
  }

  /** The action behind a finished job, when running it again needs nothing more: a set-up, build
   *  or check (an edit or a play can need a level or a file, and set-ups from a disc an image). */
  function again(job: Job): ActionView | null {
    if (job.state === "queued" || job.state === "running") return null;
    const scope = job.scope;
    const list =
      scope.kind === "repository"
        ? app.library?.repository
        : app.library?.games.flatMap((g) => g.versions).find((v) => v.key === scope.key)?.actions;
    const action = list?.find((a) => a.id === job.actionId && a.thisPlatform) ?? null;

    return action &&
      action.runnable &&
      !action.detached &&
      ["setup", "build", "check"].includes(action.kind)
      ? action
      : null;
  }

  const copy = (job: Job) => copyText(jobTranscript(job), TRANSCRIPT_REFUSED);
</script>

<div class="page">
  <div class="row">
    <h1 class="grow">Activity</h1>
    {#if finished}<button class="ghost small" onclick={clearFinished}>Clear finished</button>{/if}
  </div>
  <p class="muted lead">
    What the launcher did for your games: setting them up, building them, playing them.
  </p>

  {#if !jobs.list.length}
    <section class="panel empty">
      <Icon name="terminal" size={22} />
      <div class="grow">
        <h2>Nothing has run yet</h2>
        <p>When the launcher sets a game up, builds it or starts it, what it did shows here.</p>
      </div>
      <button onclick={() => (app.page = "library")}>
        <Icon name="library" size={16} />Your games
      </button>
    </section>
  {/if}

  <ul>
    {#each list as job (job.key)}
      {const progress = $derived(
        live(job) && !isGame(job) ? readProgress(job.actionId, job.lines) : null,
      )}
      {const action = $derived(again(job))}
      <li class={["panel job", { failed: job.state === "failed" }]}>
        <div class="row">
          <span
            class={[
              "mark",
              {
                ok: job.state === "succeeded",
                err: job.state === "failed",
                warn: job.state === "running",
              },
            ]}
          >
            {#if job.state === "running"}<span class="spinner"></span>
            {:else if job.state === "succeeded"}<Icon name="check" size={16} />
            {:else if job.state === "failed"}<Icon name="warn" size={16} />
            {:else if job.state === "cancelled"}<Icon name="x" size={16} />
            {:else}<span class="dot"></span>{/if}
          </span>
          <div class="grow">
            <strong class="clip">{job.title}</strong>
            <p class="line">{line(job)}</p>
          </div>
          <span class="dim time">{jobDuration(job, clock.now)}</span>
          {#if developer && action}
            <button class="small" onclick={() => void run(job.scope, action)}>
              <Icon name="refresh" size={14} />Run again
            </button>
          {/if}
          {#if live(job)}
            <button class="small" onclick={() => void cancel(job)}>
              <Icon name="x" size={14} />{job.state === "queued" ? "Don't run" : "Stop"}
            </button>
          {/if}
        </div>
        {#if progress && job.state === "running"}
          <div
            class="track"
            role="progressbar"
            aria-label={job.title}
            aria-valuenow={progress.percent ?? undefined}
          >
            {#if progress.percent !== null}<i style:width={`${progress.percent}%`}></i>{:else}<i
                class="moving"
              ></i>{/if}
          </div>
        {/if}
        {#if job.lines.length || job.command}
          <details
            open={showOutput(job)}
            ontoggle={(e) => (opened[job.key] = e.currentTarget.open)}
          >
            <summary>Show output</summary>
            <div class="row tools">
              <span class="dim mono clip grow" title={job.command}>{job.command}</span>
              <button class="small" onclick={() => void copy(job)}>Copy</button>
            </div>
            {#if showOutput(job)}
              {const lines = $derived(
                jobOutputLines(
                  job.lines,
                  job.actionId,
                  job.scope.kind === "version" ? (job.scope.key.split("/")[0] ?? "") : "",
                ),
              )}
              <!-- Only while open, and the last lines only: a long build prints thousands. -->
              {#if lines.length > SHOWN}<p class="dim cut">
                  The first {lines.length - SHOWN} lines are left out here; Copy takes them all.
                </p>{/if}
              <pre>{lines.slice(-SHOWN).join("\n") || "Nothing has been printed yet."}</pre>
            {/if}
          </details>
        {/if}
      </li>
    {/each}
  </ul>
</div>

<style>
  .empty {
    display: flex;
    align-items: center;
    gap: 16px;
    color: var(--soft);
  }

  .empty h2 {
    margin-bottom: 2px;
    font-size: 1rem;
  }

  .empty p {
    color: var(--body);
    font-size: 0.875rem;
  }

  @media (max-width: 600px) {
    .empty {
      flex-wrap: wrap;
    }
  }

  .cut {
    margin: 6px 0 0;
    font-size: 0.75rem;
  }

  .page {
    max-width: var(--page-max, 900px);
    margin: 0 auto;
    padding: var(--page-top, 28px) var(--page-x, 28px) var(--page-bottom, 60px);
    display: flex;
    flex-direction: column;
    gap: var(--page-gap, 14px);
  }

  h1 {
    margin: 0;
  }

  .lead {
    margin: -6px 0 6px;
  }

  ul {
    margin: 0;
    padding: 0;
    list-style: none;
    display: flex;
    flex-direction: column;
    gap: 10px;
  }

  .job {
    padding: 14px 18px;
    display: flex;
    flex-direction: column;
    gap: 10px;
  }

  .job.failed {
    background: color-mix(in srgb, var(--err) 8%, var(--panel));
  }

  .mark {
    width: 28px;
    height: 28px;
    flex: none;
    display: grid;
    place-items: center;
    border-radius: 50%;
    background: var(--ink-deep);
    color: var(--soft);
  }

  .mark .dot {
    width: 7px;
    height: 7px;
    border-radius: 50%;
    background: currentColor;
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

  strong {
    display: block;
    color: var(--text);
  }

  .line {
    margin: 0;
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .time {
    font-size: 0.8125rem;
    font-variant-numeric: tabular-nums;
    white-space: nowrap;
  }

  .track {
    height: 4px;
    border-radius: 999px;
    background: var(--ink-deep);
    overflow: hidden;
  }

  .track i {
    display: block;
    height: 100%;
    border-radius: 999px;
    background: var(--amber);
    box-shadow: none;
    transition: width 0.4s;
  }

  .track i.moving {
    width: 30%;
    animation: slide 1.4s ease-in-out infinite;
  }

  @keyframes slide {
    from {
      transform: translateX(-100%);
    }
    to {
      transform: translateX(340%);
    }
  }

  summary {
    cursor: pointer;
    font-size: 0.8125rem;
    font-weight: 600;
    color: var(--lav);
  }

  .tools {
    margin: 8px 0;
  }

  .tools .mono {
    font-size: 0.75rem;
  }

  pre {
    margin: 0;
    max-height: 280px;
    overflow: auto;
    background: var(--ink-deep);
    border-radius: var(--radius-sm);
    padding: 10px 12px;
    font-family: var(--font-mono);
    font-size: 0.75rem;
    line-height: 1.5;
    color: var(--body);
    white-space: pre-wrap;
    word-break: break-word;
  }
</style>
