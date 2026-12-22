<script lang="ts">
  // Develop's Environment: the settings only a contributor changes (developer details, how builds
  // run, the checkout and the tools). Where a game goes is chosen per game at its set-up. Each change is saved once it stands for a moment.
  import { api, type Check, type Config, type Detected, onAndroid } from "$lib/api";
  import { app, saveConfig } from "$lib/app.svelte";

  import PathField from "./PathField.svelte";

  const KEYS = [
    "developer",
    "incrementalBuilds",
    "root",
    "python",
    "docker",
    "discordClientId",
  ] as const;

  type Draft = Pick<Config, (typeof KEYS)[number]>;
  const of = (config: Config): Draft =>
    Object.fromEntries(KEYS.map((k) => [k, config[k]])) as Draft;

  // The draft starts from the settings as they are when the page opens; later it is the page's.
  let draft = $state<Draft | null>(app.config ? of(app.config) : null);
  let found = $state<Detected | null>(null);

  $effect(() => {
    void api.detect().then((d) => (found = d));
  });

  const idError = $derived(
    /^(\d{17,20})?$/.test(draft?.discordClientId?.trim() ?? "")
      ? null
      : "An application ID is 17 to 20 digits.",
  );
  const changed = $derived(
    !!draft && !!app.config && JSON.stringify(draft) !== JSON.stringify(of(app.config)),
  );

  $effect(() => {
    if (!changed || idError || !draft || !app.config) return;
    const id = draft.discordClientId?.trim() ?? "";
    const next = {
      ...app.config,
      ...$state.snapshot(draft),
      discordClientId: id === "" ? null : id,
    };
    const later = setTimeout(() => void saveConfig(next), 700);

    return () => {
      clearTimeout(later);
    };
  });

  const tool = (t: "python" | "docker") => (path: string) => api.checkTool(t, path);
  const root = (path: string): Promise<Check> => api.checkRoot(path);
</script>

{#if draft}
  <section class="panel" aria-labelledby="dev-env-title">
    <h2 id="dev-env-title">Environment</h2>
    <label class="setting">
      <span class="text">
        <strong>Developer details</strong>
        <small>Every build step here, and commands, serials and file names on other pages.</small>
      </span>
      <input type="checkbox" role="switch" class="switch" bind:checked={draft.developer} />
    </label>
    <label class="setting">
      <span class="text">
        <strong>Incremental builds</strong>
        <small>Build only what changed. Rebuild from scratch stays as its own step.</small>
      </span>
      <input type="checkbox" role="switch" class="switch" bind:checked={draft.incrementalBuilds} />
    </label>
    {#if !onAndroid}
      <PathField
        label="Source code"
        hint="Your OpenRAC checkout: the folder with games/ and tools/ in it."
        folder
        bind:value={draft.root}
        candidates={found?.roots}
        detail
        check={root}
      />
      <PathField
        label="Python"
        hint="Runs OpenRAC's tools. 3.10 or newer."
        bind:value={draft.python}
        candidates={found?.pythons}
        detail
        check={tool("python")}
      />
      <PathField
        label="Docker"
        hint="Builds some decompilations in a container, on Linux and macOS. Optional."
        bind:value={draft.docker}
        candidates={found?.dockers}
        detail
        check={tool("docker")}
      />
      <div class="setting">
        <span class="text">
          <strong>Discord application ID</strong>
          <small class={{ err: !!idError }}>
            {idError ?? "Your own name and art in Discord. Empty: OpenRAC's own."}
          </small>
        </span>
        <input
          type="text"
          class="mono id"
          aria-label="Discord application ID"
          aria-invalid={!!idError}
          placeholder="OpenRAC's own"
          bind:value={draft.discordClientId}
        />
      </div>
    {/if}
    {#if app.info}
      <dl class="facts">
        <dt>System</dt>
        <dd>{app.info.platform}</dd>
        {#if app.info.configFile}<dt>Settings file</dt>
          <dd class="mono">{app.info.configFile}</dd>{/if}
      </dl>
    {/if}
  </section>
{/if}

<style>
  .id {
    flex: none;
    width: 220px;
  }

  .err {
    color: var(--err);
  }

  .facts {
    display: grid;
    grid-template-columns: max-content minmax(0, 1fr);
    gap: 4px 16px;
    margin: 12px 0 0;
    font-size: 0.8125rem;
  }

  .facts dt {
    color: var(--dim);
  }

  .facts dd {
    margin: 0;
    overflow-wrap: anywhere;
    color: var(--soft);
  }
</style>
