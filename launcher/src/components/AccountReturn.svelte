<script lang="ts">
  // Coming back to a player you already have: open the key kept on this device, or bring it here from
  // another device, from the paper, or from the website.
  import { type AccountFlow, PASSPHRASE_LENGTH } from "$lib/accountFlow.svelte";
  import { recoveryNotice } from "$lib/accountWatch";

  import AccountPanel from "./AccountPanel.svelte";
  import Icon, { type IconName } from "./Icon.svelte";
  import PairCode from "./PairCode.svelte";
  import SecretField from "./SecretField.svelte";

  let { flow }: { flow: AccountFlow } = $props();
  const { form } = $derived(flow);
  let remember = $state(false);
  /** The system keeps the unlock: the passphrase is only the other way in. */
  let typed = $state(false);
  const saved = $derived(!!flow.view?.remembered && !typed);
  const count = $derived(form.phrase.trim().split(/\s+/).filter(Boolean).length);
  const long = $derived(form.passphrase.trim().length >= PASSPHRASE_LENGTH);

  const ways = $derived.by(() => {
    const list: { icon: IconName; title: string; line: string; go: () => void }[] = [];
    const state = flow.view?.state;

    if (state !== "locked")
      list.push({
        icon: "device",
        title: "Another device",
        line: "Scan a code with a device where you're signed in.",
        go: () => void flow.run("pair", "pair"),
      });
    list.push(
      {
        icon: "paper",
        title: "24 recovery words",
        line: "The words you wrote on paper.",
        go: () => {
          flow.show("recover");
        },
      },
      {
        icon: "users",
        title: "Backup password or friends",
        line: "If you set one up. It takes 72 hours.",
        go: () => {
          flow.show("backup");
        },
      },
    );
    if (state === "guest")
      list.push({
        icon: "globe",
        title: "A name from the website",
        line: "Make a player first, then link the name with its password.",
        go: () => {
          flow.oldAccount = true;
          void flow.run("create", "words");
        },
      });

    return list;
  });

  function unlock() {
    if (saved) void flow.run("system");
    else void flow.run("unlock", "home", remember && !flow.view?.remembered ? "remember" : "");
  }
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

{#snippet localPass()}
  <SecretField
    label="New passphrase for this device"
    bind:value={form.passphrase}
    note={`At least ${String(PASSPHRASE_LENGTH)} characters. You need it after a restart.`}
  />
{/snippet}

{#if flow.screen === "unlock"}
  <AccountPanel
    {flow}
    icon="lock"
    title={flow.online ? "Unlock to play online" : "Unlock your player"}
    status={flow.view?.message}
    submit={unlock}
  >
    {#if saved}
      <p>This device keeps your unlock in {flow.view?.storage}.</p>
      <div>
        <button
          type="button"
          onclick={() => {
            typed = true;
          }}
        >
          Type the passphrase instead
        </button>
      </div>
    {:else}
      <SecretField label="Passphrase for this device" bind:value={form.passphrase} />
      {#if flow.view?.storage && !flow.view.remembered}
        <label class="setting">
          <span class="text">
            <strong>Unlock by itself next time</strong>
            <small>Kept in {flow.view.storage}. Leave it off on a shared device.</small>
          </span>
          <input type="checkbox" role="switch" class="switch" bind:checked={remember} />
        </label>
      {/if}
    {/if}
    {#snippet foot()}
      <button type="button" class="ghost" onclick={() => void flow.playGuest()}>
        Play as a guest
      </button>
      <button
        type="button"
        onclick={() => {
          flow.show("return");
        }}
      >
        I can't unlock it
      </button>
      <button class="primary" disabled={!saved && !form.passphrase}>Unlock</button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "return"}
  <AccountPanel
    {flow}
    icon="key"
    title={flow.view?.state === "revoked" ? "Signed out" : "Bring your player here"}
    status={flow.view?.message}
  >
    {#if flow.view?.state === "revoked"}
      <p>{recoveryNotice(flow.view)}</p>
    {/if}
    <ul class="ways">
      {#each ways as way (way.title)}
        <li>
          <button type="button" onclick={way.go}>
            <Icon name={way.icon} size={20} />
            <span><strong>{way.title}</strong><small>{way.line}</small></span>
            <Icon name="next" />
          </button>
        </li>
      {/each}
    </ul>
    {#snippet foot()}
      {#if flow.previous}
        {@render back()}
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
        <button type="button" onclick={() => void flow.playGuest()}>Play as a guest</button>
      {/if}
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "recover"}
  <AccountPanel
    {flow}
    icon="paper"
    title="Use your 24 words"
    submit={() => void flow.run("recover", "home", form.phrase.toLowerCase())}
  >
    <p>The words stay on this device. Your other devices are signed out.</p>
    <SecretField
      label="The words in order, with spaces between"
      bind:value={form.phrase}
      note={`${String(count)} of 24 words`}
      problem={count > 24 ? `${String(count)} words: that's too many.` : ""}
    />
    {@render localPass()}
    <details class="more">
      <summary>I protected the words with an extra passphrase</summary>
      <SecretField label="Extra passphrase for the words" bind:value={form.extra} />
    </details>
    {#snippet foot()}
      {@render back()}
      <button class="primary" disabled={count !== 24 || !long}>Bring it back</button>
    {/snippet}
  </AccountPanel>
{:else}
  <AccountPanel
    {flow}
    icon="device"
    title="Link this device"
    submit={() => void flow.run("finish")}
  >
    <div class="pair">
      <div class="stack">
        <PairCode code={flow.view?.code} />
        <strong class="code">{flow.view?.code.slice(0, 6)} {flow.view?.code.slice(6)}</strong>
      </div>
      <div class="stack how">
        <ol>
          <li>On your other device open <b>Profile</b>, then <b>Linked devices</b>.</li>
          <li>Scan or type this code there within five minutes.</li>
          <li>Choose a passphrase here and finish.</li>
        </ol>
        {@render localPass()}
      </div>
    </div>
    {#snippet foot()}
      {@render back()}
      <button type="button" onclick={() => void flow.run("pair", "pair")}>New code</button>
      <button class="primary" disabled={!long}>Finish</button>
    {/snippet}
  </AccountPanel>
{/if}

<style>
  .ways {
    display: grid;
    gap: 6px;
    padding: 0;
    list-style: none;
  }

  .ways button {
    width: 100%;
    gap: 14px;
    padding: 12px 14px;
    text-align: left;
  }

  .ways button > :global(svg) {
    flex: none;
    color: var(--amber);
  }

  .ways button > :global(svg:last-child) {
    color: var(--dim);
  }

  .ways span {
    display: grid;
    flex: 1;
    gap: 2px;
    min-width: 0;
  }

  .ways small {
    font-weight: 400;
  }

  /* The code beside its steps, or over them where the window is narrow. */
  .pair {
    display: grid;
    gap: 16px 20px;
    grid-template-columns: minmax(0, 200px) minmax(0, 1fr);
  }

  .how {
    align-content: start;
    gap: 14px;
  }

  .how ol {
    display: grid;
    gap: 6px;
    padding-left: 1.25em;
    color: var(--body);
    font-size: 0.875rem;
    line-height: 1.45;
  }

  .code {
    color: var(--gold);
    font-family: var(--font-mono);
    font-size: 1.125rem;
    letter-spacing: 0.08em;
    text-align: center;
    user-select: text;
  }

  @media (max-width: 480px) {
    .pair {
      grid-template-columns: minmax(0, 1fr);
    }
  }
</style>
