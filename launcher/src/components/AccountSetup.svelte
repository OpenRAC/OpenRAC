<script lang="ts">
  // Making a player, one thing at a time: what it is for, the 24 words, three of them back, a
  // passphrase, a name.
  import { type AccountFlow, PASSPHRASE_LENGTH } from "$lib/accountFlow.svelte";
  import { api, errorText } from "$lib/api";
  import { app } from "$lib/app.svelte";

  import AccountPanel from "./AccountPanel.svelte";
  import Icon, { type IconName } from "./Icon.svelte";
  import SecretField from "./SecretField.svelte";

  let { flow }: { flow: AccountFlow } = $props();
  const { form } = $derived(flow);
  const hub = $derived(app.config?.multiplayerServerHost ?? "hub.openrac.dev");

  const GAINS: { icon: IconName; title: string; line: string }[] = [
    { icon: "user", title: "Your own name", line: "Nobody else can play under it." },
    { icon: "chart", title: "Stats and rankings", line: "Kept on all your devices." },
    { icon: "users", title: "Friends and clans", line: "Invite them from the game." },
  ];

  const missing = $derived(PASSPHRASE_LENGTH - form.passphrase.trim().length);
  const unlike = $derived(!!form.repeated && form.repeated !== form.extra);

  // ---- the name: is it free? ----

  /** The hub's word on the name typed, or why it could not say. */
  let answer = $state("");
  let asking = $state(false);
  const free = $derived(answer === "Free");
  const refused = $derived(
    ["Taken", "Too close to a taken name", "Choose another name"].includes(answer),
  );
  /** Taken, perhaps by this player on the website: the password links it. */
  const linking = $derived(!flow.view?.name && answer === "Taken");
  const nameNote = $derived.by(() => {
    if (!flow.name) return "1 to 16 letters, digits or signs.";
    if (asking) return "Checking…";
    if (free) return "This name is free.";
    if (answer === "Taken") return "Somebody has this name.";

    return answer;
  });

  $effect(() => {
    if (flow.screen !== "name") return;
    const candidate = flow.name;

    flow.form.password = "";
    answer = "";
    asking = !!candidate;
    if (!candidate) return;
    let live = true;
    const timer = setTimeout(() => {
      void api
        .playerAccount({ action: "check", value: candidate })
        .then((view) => view.message, errorText)
        .then((text) => {
          if (!live) return;
          answer = text;
          asking = false;
        });
    }, 350);

    return () => {
      live = false;
      clearTimeout(timer);
    };
  });
</script>

{#snippet back()}
  <button
    type="button"
    class="ghost"
    onclick={() => {
      flow.back();
    }}
  >
    Back
  </button>
{/snippet}

{#if flow.screen === "welcome"}
  <AccountPanel
    {flow}
    art
    icon="globe"
    title={flow.online ? "Play online" : "Your online player"}
    status={flow.view?.message}
    submit={() => {
      flow.oldAccount = false;
      void flow.run("create", "words");
    }}
  >
    <p>Make a player for Up Your Arsenal's multiplayer. It takes about two minutes.</p>
    <ul class="gains">
      {#each GAINS as gain (gain.title)}
        <li>
          <span class="round"><Icon name={gain.icon} size={20} /></span>
          <strong>{gain.title}</strong>
          <small>{gain.line}</small>
        </li>
      {/each}
    </ul>
    {#snippet foot()}
      {#if flow.online}
        <button type="button" class="ghost" onclick={() => void flow.playGuest()}>
          Play as a guest
        </button>
      {:else}
        <button
          type="button"
          class="ghost"
          onclick={() => {
            flow.close();
          }}
        >
          Close
        </button>
      {/if}
      <button
        type="button"
        onclick={() => {
          flow.show("return");
        }}
      >
        I have a player
      </button>
      <button class="primary">Make a player</button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "words"}
  <AccountPanel
    {flow}
    icon="paper"
    title="Write down your 24 words"
    step={1}
    submit={() => {
      flow.show("check");
    }}
  >
    <p>
      They bring your player back if you lose this device. Keep the paper private: anyone with these
      words can take your player.
    </p>
    <ol class="words">
      {#each flow.words as word, i (i)}<li><span>{i + 1}</span>{word}</li>{/each}
    </ol>
    {#snippet foot()}
      {@render back()}
      <button class="primary">I wrote them down</button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "check"}
  <AccountPanel
    {flow}
    icon="paper"
    title="Check your paper"
    step={2}
    submit={() => void flow.run("answers", "passphrase")}
  >
    <p>Type these three words from it.</p>
    <div class="answers">
      {#each flow.view?.positions ?? [] as position, i (position)}
        <SecretField
          label={`Word ${String(position)}`}
          bind:value={() => form.answers[i] ?? "", (word) => (form.answers[i] = word)}
        />
      {/each}
    </div>
    <small>No server or player ever needs your words. Type them only in this launcher.</small>
    {#snippet foot()}
      {@render back()}
      <button class="primary" disabled={form.answers.some((word) => !word.trim())}>Next</button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "passphrase"}
  <AccountPanel
    {flow}
    icon="lock"
    title="Choose a passphrase"
    step={3}
    submit={() => void flow.confirm()}
  >
    <p>It opens your player on this device. You need it after a restart.</p>
    <SecretField
      label="Passphrase for this device"
      bind:value={form.passphrase}
      note={!form.passphrase
        ? `At least ${String(PASSPHRASE_LENGTH)} characters. A few words are easy to remember.`
        : missing > 0
          ? `${String(missing)} more ${missing === 1 ? "character" : "characters"}`
          : "Long enough."}
    />
    <details class="more">
      <summary>Protect the 24 words too</summary>
      <div class="stack">
        <SecretField
          label="Extra passphrase for the words"
          bind:value={form.extra}
          note="Optional. You then need it with the paper every time. Lose it and the paper is useless."
        />
        {#if form.extra}
          <SecretField
            label="The extra passphrase again"
            bind:value={form.repeated}
            problem={unlike ? "The two are not the same." : ""}
          />
        {/if}
      </div>
    </details>
    {#snippet foot()}
      {@render back()}
      <button class="primary" disabled={missing > 0 || form.extra !== form.repeated}>
        Save my player
      </button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "name"}
  <AccountPanel
    {flow}
    icon="user"
    title={flow.view?.name ? "Change your name" : "Choose a name"}
    step={flow.view?.name ? undefined : 4}
    submit={() => void flow.run(linking ? "migrate" : "claim", "home", flow.name)}
  >
    <div class="stack">
      <label for="player-name">Player name</label>
      <input
        id="player-name"
        type="text"
        maxlength="16"
        autocomplete="off"
        autocapitalize="off"
        spellcheck="false"
        aria-describedby="player-name-note"
        bind:value={flow.name}
      />
      <small id="player-name-note" class={["note", { free, refused }]} aria-live="polite">
        {#if free}<Icon name="check" size={16} />{/if}{nameNote}
      </small>
    </div>
    {#if linking}
      <SecretField
        label="Is it yours from the website? Its password links it"
        bind:value={form.password}
        maxlength={72}
        note={`Only ${hub} checks it. The launcher doesn't save it.`}
      />
    {:else}
      <p>
        {#if flow.view?.name}
          You can change it once every 30 days, and take the old name back once in that time.
        {:else}
          Other players see it. You can change it once every 30 days.
        {/if}
      </p>
    {/if}
    {#snippet foot()}
      {#if flow.view?.name}
        {@render back()}
      {:else}
        <button
          type="button"
          class="ghost"
          onclick={() => {
            flow.later();
          }}
        >
          Later
        </button>
        <button
          type="button"
          onclick={() => {
            flow.show("migrate");
          }}
        >
          I have a name
        </button>
      {/if}
      <button
        class="primary"
        disabled={!flow.name || !answer || (linking ? !form.password : refused)}
      >
        {linking ? "Link it" : flow.view?.name ? "Change name" : "Take this name"}
      </button>
    {/snippet}
  </AccountPanel>
{:else}
  <AccountPanel
    {flow}
    icon="user"
    title="Link your website name"
    step={4}
    submit={() => void flow.run("migrate", "home", flow.name)}
  >
    <p>You keep the name and its stats. Use the password from the website or your old account.</p>
    <div class="stack">
      <label for="old-name">Registered name</label>
      <input
        id="old-name"
        type="text"
        maxlength="16"
        autocomplete="off"
        autocapitalize="off"
        spellcheck="false"
        aria-describedby="old-name-note"
        bind:value={flow.name}
      />
      <small id="old-name-note">Exactly as you registered it, with the same capitals.</small>
    </div>
    <SecretField
      label="Password"
      bind:value={form.password}
      maxlength={72}
      note={`Only ${hub} checks it. The launcher doesn't save it.`}
    />
    {#snippet foot()}
      {@render back()}
      <button class="primary" disabled={!flow.name || !form.password}>Link it</button>
    {/snippet}
  </AccountPanel>
{/if}

<style>
  .gains {
    display: grid;
    gap: 8px;
    grid-template-columns: repeat(3, minmax(0, 1fr));
    padding: 0;
    list-style: none;
  }

  .gains li {
    display: grid;
    align-content: start;
    gap: 2px 12px;
    padding: 14px;
    border-radius: var(--radius-sm);
    background: var(--card-hi);
  }

  .gains strong {
    font-size: 0.875rem;
    font-weight: 600;
  }

  .round {
    display: grid;
    width: 40px;
    height: 40px;
    margin-bottom: 8px;
    border-radius: 50%;
    background: var(--on-fill);
    color: var(--amber);
    place-items: center;
  }

  /* One under the other, the icon beside the words. */
  @media (max-width: 560px), (max-height: 520px) {
    .gains li {
      grid-template-columns: auto minmax(0, 1fr);
      align-items: center;
      padding: 10px 12px;
    }

    .round {
      grid-row: span 2;
      width: 36px;
      height: 36px;
      margin: 0;
    }
  }

  @media (max-width: 560px) {
    .gains {
      grid-template-columns: minmax(0, 1fr);
    }
  }

  .words {
    display: grid;
    gap: 6px;
    /* As many columns as the longest words (8 letters) leave room for. */
    grid-template-columns: repeat(auto-fill, minmax(7.25rem, 1fr));
    padding: 0;
    list-style: none;
  }

  .words li {
    display: flex;
    align-items: baseline;
    gap: 8px;
    min-width: 0;
    padding: 8px;
    border-radius: var(--radius-sm);
    background: var(--ink-deep);
    font-size: 0.9375rem;
    font-weight: 500;
    line-height: 1.35;
  }

  .words span {
    flex: none;
    min-width: 1.5em;
    color: var(--brand);
    font-size: 0.75rem;
    font-variant-numeric: tabular-nums;
    text-align: right;
  }

  @media (max-height: 520px) {
    .words {
      gap: 4px;
    }

    .words li {
      padding: 4px 8px;
    }
  }

  .answers {
    display: grid;
    gap: 12px 8px;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, 9rem), 1fr));
  }

  .note {
    display: flex;
    align-items: center;
    gap: 6px;
    /* As tall with the tick as without it. */
    min-height: 1.45em;
  }

  .note.free {
    color: var(--ok);
  }

  .note.refused {
    color: var(--err);
  }
</style>
