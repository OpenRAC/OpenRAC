<script lang="ts">
  // The signed-in player: who they are and what they can do with the key, beside their friends, clan
  // and servers (Social.svelte), one tab each. A website's question and a deletion have a screen of
  // their own.
  import { websiteCode } from "$lib/account.svelte";
  import { type AccountFlow, PROFILE_PARTS, type ProfilePart } from "$lib/accountFlow.svelte";
  import { dateTime, recoveryNotice } from "$lib/accountWatch";
  import { onAndroid } from "$lib/api";

  import AccountPanel from "./AccountPanel.svelte";
  import Icon from "./Icon.svelte";
  import PairCode from "./PairCode.svelte";
  import SaveEditorNav from "./SaveEditorNav.svelte";
  import Social from "./Social.svelte";

  let { flow }: { flow: AccountFlow } = $props();
  const { form, view } = $derived(flow);
  let part = $state<ProfilePart>("profile");
  const name = $derived(view?.name.length ? view.name : "Player");
  const others = $derived(view?.devices.filter((device) => device !== view.device) ?? []);
  const blocked = $derived((view?.blocked ?? 0) * 1000 > Date.now());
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

{#if !view}
  <span class="spinner"></span>
{:else if flow.screen === "profile"}
  <AccountPanel
    {flow}
    icon="user"
    title="Profile"
    status={part === "profile" ? view.message : flow.said}
  >
    {#snippet tabs()}
      <SaveEditorNav
        parts={[...PROFILE_PARTS]}
        bind:current={part}
        label="Parts of your profile"
        panel="account-part"
        oneRow
        onopen={() => {
          flow.error = "";
        }}
      />
    {/snippet}
    <div id="account-part" role="tabpanel" class="part">
      {#if part === "profile"}
        <div class="who">
          <span class="round"><Icon name="user" size={22} /></span>
          <span class="name">
            <strong>{name} <span class="mono">#{view.tag}</span></strong>
            <small>{view.queued ? "Waiting for your name" : "Signed in on this device"}</small>
          </span>
          <button
            type="button"
            class={{ primary: !view.name }}
            onclick={() => {
              flow.show("name");
            }}
          >
            {view.name ? "Change name" : "Choose a name"}
          </button>
        </div>
        {#if view.ready}
          <div class="alarm" role="alert">
            <p>
              Another device asks to take over your player. It can on {dateTime(view.ready)}. If
              that isn't you, stop it.
            </p>
            <button type="button" onclick={() => void flow.run("cancel")}>Stop it</button>
          </div>
        {:else if blocked}
          <p>Password and friend recovery are locked until {dateTime(view.blocked)}.</p>
        {:else if view.recovered}
          <p>{recoveryNotice(view)}</p>
        {/if}
        <div class="rows">
          {#if view.name}
            <div class="setting">
              <span class="text">
                <strong>Website</strong>
                <small>Sign in on openrac.dev with the code it shows.</small>
              </span>
              <button
                type="button"
                onclick={() => {
                  flow.show("website");
                }}
              >
                Sign in
              </button>
            </div>
          {/if}
          <div class="setting">
            <span class="text">
              <strong>Linked devices</strong>
              <small>
                {others.length
                  ? `This one and ${String(others.length)} more.`
                  : "Only this one. A second one is another way back."}
              </small>
            </span>
            <button type="button" onclick={() => void flow.run("refresh", "devices")}>
              Manage
            </button>
          </div>
          {#if !onAndroid}
            <label class="setting">
              <span class="text">
                <strong>Close my other game</strong>
                <small>If you're already playing somewhere else. Once, on the next server.</small>
              </span>
              <input
                type="checkbox"
                role="switch"
                class="switch"
                checked={view.replace}
                onchange={(e) =>
                  void flow.run("replace", "home", e.currentTarget.checked ? "yes" : "no")}
              />
            </label>
          {/if}
          {#if view.remembered}
            <div class="setting">
              <span class="text">
                <strong>Unlocks by itself</strong>
                <small>{view.storage} keeps the unlock on this device.</small>
              </span>
              <button type="button" onclick={() => void flow.run("forgetVault")}>Turn off</button>
            </div>
          {/if}
          <div class="setting">
            <span class="text">
              <strong>Lock</strong>
              <small>Play as a guest until you type your passphrase.</small>
            </span>
            <button type="button" onclick={() => void flow.run("lock")}>Lock</button>
          </div>
          <div class="setting">
            <span class="text">
              <strong>Delete my account</strong>
              <small>Your name and stats too.</small>
            </span>
            <button
              type="button"
              class="danger"
              onclick={() => {
                flow.show("delete");
              }}
            >
              Delete…
            </button>
          </div>
        </div>
      {:else}
        <Social {flow} {part} />
      {/if}
    </div>
    {#snippet foot()}
      <button
        type="button"
        onclick={() => {
          flow.close();
        }}
      >
        Close
      </button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "devices"}
  <AccountPanel
    {flow}
    icon="device"
    title="Linked devices"
    status={view.message}
    submit={() => void flow.run("link", "devices", form.code.replace(/\s/g, ""))}
  >
    <div class="rows">
      {#each view.devices as device (device)}
        <div class="setting">
          <span class="text">
            <strong>{device === view.device ? "This device" : "Another device"}</strong>
            <small class="mono">{device.slice(0, 12)}</small>
          </span>
          {#if device !== view.device}
            <button type="button" onclick={() => void flow.removeDevice(device)}>Remove</button>
          {/if}
        </div>
      {/each}
    </div>
    <h3>Link a new device</h3>
    <p>
      On the new device choose <b>I have a player</b>, then <b>Another device</b>. Only link a code
      you can see on your own screen.
    </p>
    <PairCode scanned={(value) => (form.code = value)} />
    <div class="stack">
      <label for="device-code">Code from the new device</label>
      <input
        id="device-code"
        type="text"
        class="mono"
        maxlength="13"
        autocomplete="off"
        autocapitalize="off"
        spellcheck="false"
        bind:value={form.code}
      />
    </div>
    {#snippet foot()}
      {@render back()}
      <button class="primary" disabled={form.code.replace(/\s/g, "").length !== 12}>
        Link it
      </button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "website"}
  <AccountPanel
    {flow}
    icon="globe"
    title="Sign in on the website"
    submit={() => void flow.checkWebsiteCode()}
  >
    <p>Press Sign in on openrac.dev. It shows a code of eight letters and digits.</p>
    <div class="stack">
      <label for="website-code">Code shown on the website</label>
      <input
        id="website-code"
        type="text"
        class="mono code"
        maxlength="8"
        autocomplete="off"
        autocapitalize="characters"
        spellcheck="false"
        bind:value={form.code}
      />
    </div>
    {#snippet foot()}
      {@render back()}
      <button class="primary" disabled={!websiteCode(form.code.toUpperCase())}>Next</button>
    {/snippet}
  </AccountPanel>
{:else if flow.screen === "approve" && view.website}
  <AccountPanel
    {flow}
    icon="globe"
    title="Is this you?"
    submit={() => {
      flow.close();
    }}
  >
    <p>Somebody asks to sign in as <b>{name} #{view.tag}</b> on {view.website.site}.</p>
    <strong class="asked mono">{view.website.code}</strong>
    {#if view.website.network === "far"}
      <p class="alarm">Different network. Someone else may be trying to sign in.</p>
    {:else if view.website.network === "near"}
      <p>Same network. Check that this is your browser.</p>
    {:else}
      <p>We couldn't check whether the browser is on your network.</p>
    {/if}
    <p>Say yes only if you just pressed Sign in on that site and it shows this same code.</p>
    {#snippet foot()}
      <button
        type="button"
        class="ghost"
        onclick={() => void flow.run("approve", null, view.website?.code)}
      >
        Yes, sign me in
      </button>
      <button class="primary">No</button>
    {/snippet}
  </AccountPanel>
{:else}
  <AccountPanel
    {flow}
    icon="trash"
    title="Delete your account?"
    submit={() => {
      flow.show("home");
    }}
  >
    <p>
      <b>{name} #{view.tag}</b> goes away for good, with its stats. The name stays reserved for 30 days.
    </p>
    {#if flow.accountId}<p>Website account {flow.accountId}</p>{/if}
    {#snippet foot()}
      <button type="button" class="ghost danger" onclick={() => void flow.deleteAccount()}>
        Delete my account
      </button>
      <button class="primary">Keep it</button>
    {/snippet}
  </AccountPanel>
{/if}

<style>
  .part {
    display: grid;
    gap: 16px;
    min-width: 0;
  }

  .who {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 12px;
  }

  .round {
    display: grid;
    flex: none;
    width: 44px;
    height: 44px;
    border-radius: 50%;
    background: var(--on-fill);
    color: var(--amber);
    place-items: center;
  }

  .name {
    display: grid;
    flex: 1 1 10rem;
    min-width: 0;
  }

  .name strong {
    color: var(--text);
    font-size: 1.125rem;
    font-weight: 600;
    line-height: 1.3;
  }

  .name .mono {
    color: var(--soft);
    font-size: 0.875rem;
    font-weight: 400;
  }

  .alarm {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 12px;
    padding: 12px 14px;
    border-radius: var(--radius-sm);
    background: color-mix(in srgb, var(--err) 10%, transparent);
  }

  .alarm p {
    flex: 1 1 14rem;
    color: var(--text);
  }

  .rows {
    display: grid;
    min-width: 0;
  }

  .setting button {
    flex: none;
  }

  .danger {
    color: var(--err);
  }

  .code,
  .asked {
    letter-spacing: 0.14em;
    text-transform: uppercase;
  }

  .asked {
    padding: 14px;
    border-radius: var(--radius-sm);
    background: var(--ink-deep);
    color: var(--gold);
    font-size: 1.5rem;
    text-align: center;
  }
</style>
