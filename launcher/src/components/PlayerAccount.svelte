<script lang="ts">
  import { onMount, tick } from "svelte";

  import Social from "$components/Social.svelte";
  import { api, ask, errorText, type PlayerView } from "$lib/api";
  import { app } from "$lib/app.svelte";
  import { modal } from "$lib/portal";

  let view = $state<PlayerView | null>(null);
  let screen = $state("");
  let busy = $state(false);
  let error = $state("");
  let passphrase = $state("");
  let extra = $state("");
  let repeated = $state("");
  let password = $state("");
  let words = $state("");
  let answers = $state(["", "", ""]);
  let name = $state("");
  let code = $state("");
  let availability = $state("");
  let panel = $state<HTMLFieldSetElement>();
  const active = $derived(view?.state === "active");
  const hub = $derived(app.config?.multiplayerServerHost ?? "hub.openrac.dev");

  function clear() {
    passphrase = extra = repeated = password = words = code = error = "";
    answers = ["", "", ""];
    if (view) view.words = [];
  }

  function show(page: string) {
    clear();
    screen = page;
    void tick().then(() => {
      if (screen && panel) {
        panel.scrollTop = 0;
        panel.querySelector<HTMLElement>("input, button")?.focus();
      }
    });
  }

  async function run(action: string, page = "home", value = "") {
    if (busy) return;
    busy = true;
    error = "";

    try {
      const next = await api.playerAccount({
        action,
        value,
        ...(action === "confirm" ? { answers: [...answers] } : {}),
        ...(["unlock", "recover", "finish", "confirm"].includes(action) ? { passphrase } : {}),
        ...(action === "migrate" ? { password } : {}),
        ...(["confirm", "recover"].includes(action) ? { extra } : {}),
      });

      show(page);
      view = next;
      name = next.name;
    } catch (e) {
      error = errorText(e);
    } finally {
      busy = false;
    }
  }

  function close() {
    if (busy) return;
    if (view?.state === "setup" || view?.code) void run("lock", "");
    else show("");
  }

  async function remove(device?: string) {
    if (device) {
      if (await ask("Remove this device? It will need a new code to play again.", "Remove device"))
        await run("revoke", "devices", device);
    } else if (
      await ask(
        "Delete your account and stats? Your name stays reserved for 30 days. This can't be undone.",
        "Delete account",
      )
    ) {
      await run("delete");
    }
  }

  onMount(() => {
    void run("state", "");
  });

  $effect(() => {
    if (screen !== "name") return;
    const candidate = name;

    availability = "";
    if (!candidate) return;
    let live = true;
    const timer = setTimeout(() => {
      void api.playerAccount({ action: "check", value: candidate }).then(
        (answer) => {
          if (live) availability = answer.message;
        },
        (e: unknown) => {
          if (live) availability = errorText(e);
        },
      );
    }, 350);

    return () => {
      live = false;
      clearTimeout(timer);
    };
  });
</script>

<svelte:window
  onkeydown={(event) => {
    if (screen && event.key === "Escape") close();
  }}
/>

<div class="setting">
  <span class="text">
    <strong>Online play</strong>
    <small>
      {#if active && view}{view.name || "Player"} · {view.tag}
      {:else if view?.state === "locked"}Unlock your key before you start, or play as a guest.
      {:else}Guests play without rankings or friends.{/if}
    </small>
  </span>
  <button
    disabled={busy}
    onclick={() => {
      void run("refresh");
    }}
  >
    {view?.state === "guest" ? "Set up online play" : "Player key"}
  </button>
</div>

{#snippet localPass()}
  <label>
    Passphrase for this device
    <input type="password" autocomplete="off" bind:value={passphrase} />
  </label>
  <small>
    Use at least 12 characters. This opens the encrypted key file once each time you start the
    launcher.
  </small>
{/snippet}

{#snippet recoveryPass()}
  <label>
    Extra passphrase for the words (optional)
    <input type="password" autocomplete="off" bind:value={extra} />
  </label>
  <small>If you use one, you'll need it with your paper every time you recover.</small>
{/snippet}

{#if screen && view}
  <div class="overlay" {@attach modal}>
    <button class="backdrop" tabindex="-1" aria-label="Close" onclick={close}></button>
    <div
      class="modal panel rise"
      role="dialog"
      aria-modal="true"
      aria-labelledby="key-title"
      tabindex="-1"
    >
      <header>
        <h2 id="key-title">Player key</h2>
        <button disabled={busy} onclick={close}>Close</button>
      </header>
      <fieldset disabled={busy} bind:this={panel}>
        {#if screen === "social" || screen === "delayed"}
          <Social recovering={screen === "delayed"} back={() => void run("refresh")} />
        {:else if screen === "words"}
          <h3>Write down these 24 words in order</h3>
          <p>
            You'll see them once. Keep the paper somewhere private. Anyone with the words can take
            your account.
          </p>
          <ol>
            {#each view.words as word, i (i)}
              <li><span>{i + 1}</span>{word}</li>
            {/each}
          </ol>
          <p>
            Only enter these words here in the launcher's recovery screen. No server or player needs
            them.
          </p>
          <button
            class="primary"
            onclick={() => {
              show("check");
            }}
          >
            I've written them down
          </button>
        {:else if screen === "check"}
          <h3>Check your paper</h3>
          <div class="answers">
            {#each view.positions as pos, i (pos)}
              <label>
                Word {pos}
                <input
                  type="password"
                  autocomplete="off"
                  autocapitalize="off"
                  spellcheck="false"
                  bind:value={answers[i]}
                />
              </label>
            {/each}
          </div>
          {@render recoveryPass()}
          {#if extra}
            <label>
              Repeat the extra passphrase
              <input type="password" autocomplete="off" bind:value={repeated} />
            </label>
            {#if repeated && repeated !== extra}
              <small class="err">The extra passphrases don't match.</small>
            {/if}
          {/if}
          {@render localPass()}
          <button
            class="primary"
            disabled={answers.some((word) => !word) ||
              (!!extra && extra !== repeated) ||
              passphrase.trim().length < 12}
            onclick={() => void run("confirm", "name")}
          >
            Check words and save key
          </button>
        {:else if screen === "recover"}
          <h3>Get your account back</h3>
          <p>
            Only enter your words on this launcher screen. They stay on this device. Recovery
            replaces this device's key and signs out all your other devices.
          </p>
          <label>
            24 words in order, separated by spaces
            <input
              type="password"
              autocomplete="off"
              autocapitalize="off"
              spellcheck="false"
              bind:value={words}
            />
          </label>
          {@render recoveryPass()}
          {@render localPass()}
          <button
            class="primary"
            disabled={words.trim().split(/\s+/).length !== 24 || passphrase.trim().length < 12}
            onclick={() => void run("recover", "home", words)}
          >
            Recover and sign out other devices
          </button>
        {:else if screen === "pair"}
          <h3>Link this device</h3>
          <p>
            On your other device, open Player key, then Linked devices. Enter this code there within
            five minutes.
          </p>
          <strong class="code">{view.code.slice(0, 6)} {view.code.slice(6)}</strong>
          {@render localPass()}
          <div class="buttons">
            <button
              class="primary"
              disabled={passphrase.trim().length < 12}
              onclick={() => void run("finish")}
            >
              Finish linking
            </button>
            <button onclick={() => void run("pair", "pair")}>New code</button>
          </div>
        {:else if screen === "name" || screen === "migrate"}
          <h3>
            {screen === "migrate"
              ? "Keep your old account"
              : view.name
                ? "Change your name"
                : "Choose a name"}
          </h3>
          <label>
            {screen === "migrate" ? "Old name, including capitals" : "Player name"}
            <input
              maxlength="16"
              autocomplete="off"
              autocapitalize="off"
              spellcheck="false"
              bind:value={name}
            />
          </label>
          {#if screen === "migrate"}
            <label>
              Old password
              <input type="password" maxlength="32" autocomplete="off" bind:value={password} />
            </label>
            <p>
              Only {hub} will check this password, once. You'll keep your name and stats. After that,
              sign in with your key.
            </p>
          {:else}
            <small aria-live="polite">{availability || "Use 1 to 16 game characters."}</small>
            <p>
              You can change your name once every 30 days. During that time, you can take your old
              name back once.
            </p>
          {/if}
          <div class="buttons">
            <button
              class="primary"
              disabled={!name ||
                (screen === "migrate"
                  ? !password
                  : ["Taken", "Too close to a taken name", "Choose another name"].includes(
                      availability,
                    ))}
              onclick={() => void run(screen === "migrate" ? "migrate" : "claim", "home", name)}
            >
              {screen === "migrate" ? "Link old account" : "Claim name"}
            </button>
            {#if !view.name && screen === "name"}<button
                onclick={() => {
                  show("migrate");
                }}
              >
                I have an old account
              </button>{/if}
            <button
              onclick={() => {
                show("home");
              }}
            >
              Back
            </button>
          </div>
        {:else if screen === "devices"}
          <h3>Linked devices</h3>
          {#each view.devices as device (device)}
            <div class="setting">
              <span class="mono">{device.slice(0, 12)}</span>
              {#if device === view.device}<small>This device</small>
              {:else}<button onclick={() => void remove(device)}>Remove</button>{/if}
            </div>
          {/each}
          <p>
            On your new device, choose Link this device. Only approve a code you can see on your own
            screen.
          </p>
          <label>
            Code from the new device
            <input
              type="text"
              autocomplete="off"
              maxlength="13"
              autocapitalize="off"
              spellcheck="false"
              bind:value={code}
            />
          </label>
          <div class="buttons">
            <button
              class="primary"
              disabled={code.replace(/\s/g, "").length !== 12}
              onclick={() => void run("link", "devices", code.replace(/\s/g, ""))}
            >
              Approve device
            </button>
            <button
              onclick={() => {
                show("home");
              }}
            >
              Back
            </button>
          </div>
        {:else if active}
          <h3>{view.name || "Player"} · {view.tag}</h3>
          <p>Your recovery words are set up. Link a second device for another way back.</p>
          {#if view.recovered}<p>
              Your account was recovered on {new Date(view.recovered * 1000).toLocaleString()}.
            </p>{/if}
          {#if view.blocked * 1000 > Date.now()}
            <p>
              Password and friend recovery are locked until {new Date(
                view.blocked * 1000,
              ).toLocaleString()}.
            </p>
          {/if}
          {#if view.ready}
            <p>Another device can take over on {new Date(view.ready * 1000).toLocaleString()}.</p>
            <button onclick={() => void run("cancel")}>Cancel recovery</button>
          {/if}
          <div class="buttons">
            <button
              class="primary"
              onclick={() => {
                show("social");
              }}
            >
              Friends and recovery
            </button>
            <button onclick={() => void run("refresh", "devices")}>Linked devices</button>
            <button
              onclick={() => {
                show("name");
              }}
            >
              {view.name ? "Change name" : "Choose name"}
            </button>
            {#if !view.name}<button
                onclick={() => {
                  show("migrate");
                }}
              >
                Link old account
              </button>{/if}
          </div>
          <label class="setting">
            <span class="text">
              <strong>Close my other game if I'm already playing</strong><small>
                Allow this once on the next game server you join.
              </small>
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              checked={view.replace}
              onchange={(e) => void run("replace", "home", e.currentTarget.checked ? "yes" : "no")}
            />
          </label>
          <div class="buttons">
            <button onclick={() => void run("lock")}>Lock and play as guest</button>
            <button class="ghost" onclick={() => void remove()}>Delete my account</button>
          </div>
        {:else}
          {#if view.state === "locked"}
            <h3>Unlock your player key</h3>
            <label>
              Passphrase for this device<input
                type="password"
                autocomplete="off"
                bind:value={passphrase}
              />
            </label>
            <button class="primary" onclick={() => void run("unlock")}>Unlock</button>
          {:else if view.state === "revoked"}
            <h3>This device was removed</h3>
            <p>Use your recovery words or link it again from a device you trust.</p>
          {:else}
            <h3>Keep your name and stats</h3>
            <p>
              Your key signs you in. Have paper ready for 24 recovery words. You'll need them if you
              lose this device.
            </p>
            <button class="primary" onclick={() => void run("create", "words")}>
              Make my player key
            </button>
          {/if}
          <div class="buttons">
            {#if view.state !== "locked"}<button onclick={() => void run("pair", "pair")}>
                Link this device
              </button>{/if}
            <button
              onclick={() => {
                show("recover");
              }}
            >
              Use recovery words
            </button>
            <button
              onclick={() => {
                show("delayed");
              }}
            >
              Use a backup or friends
            </button>
            <button onclick={close}>Play as guest</button>
          </div>
        {/if}
        {#if error}<p class="err" role="alert">{error}</p>
        {:else if busy}<p role="status">Working… This can take a few seconds.</p>
        {:else if view.message}<p role="status">{view.message}</p>{/if}
      </fieldset>
    </div>
  </div>
{/if}

<style>
  .overlay {
    position: fixed;
    inset: 0;
    z-index: 100;
    display: grid;
    place-items: center;
    padding: 16px;
  }
  .backdrop {
    position: absolute;
    inset: 0;
    background: color-mix(in srgb, var(--ink-deep) 75%, transparent);
    backdrop-filter: blur(4px);
    border-radius: 0;
  }
  .modal {
    position: relative;
    width: min(100%, 580px);
    max-height: calc(100dvh - 32px);
    display: flex;
    flex-direction: column;
    box-shadow: var(--shadow);
    padding: 0;
    overflow: hidden;
  }
  header,
  .buttons {
    display: flex;
    align-items: center;
    gap: 6px;
    flex-wrap: wrap;
  }
  header {
    justify-content: space-between;
    padding: 12px 20px;
    background: var(--card-hi);
  }
  fieldset {
    border: 0;
    margin: 0;
    padding: 20px;
    display: flex;
    flex-direction: column;
    gap: 14px;
    overflow-y: auto;
    min-width: 0;
  }
  h2,
  h3,
  p,
  ol {
    margin: 0;
  }
  h2,
  h3 {
    font-size: 1.125rem;
    font-weight: 600;
  }
  h3,
  .code {
    color: var(--gold);
  }
  p,
  small {
    color: var(--body);
    line-height: 1.5;
  }
  .err {
    color: var(--err);
  }
  .answers,
  ol {
    display: grid;
    gap: 6px;
    grid-template-columns: repeat(3, minmax(0, 1fr));
  }
  ol {
    padding: 0;
    grid-template-columns: repeat(auto-fit, minmax(116px, 1fr));
    list-style: none;
  }
  li {
    display: flex;
    gap: 8px;
    align-items: center;
    background: var(--ink-deep);
    padding: 8px;
    border-radius: var(--radius-sm);
    font-size: 0.9rem;
  }
  li span {
    font-size: 0.75rem;
    color: var(--amber);
    min-width: 1.4em;
    text-align: right;
  }
  label:not(.setting) {
    display: grid;
    gap: 6px;
    min-width: 0;
  }
  input:not(.switch) {
    width: 100%;
    min-width: 0;
    font-size: 1rem;
    min-height: 44px;
  }
  .code {
    font-family: var(--font-mono);
    font-size: 1.5rem;
    letter-spacing: 0.1em;
  }
</style>
