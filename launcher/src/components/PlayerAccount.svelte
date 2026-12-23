<script lang="ts">
  import { onMount, tick } from "svelte";

  import PairCode from "$components/PairCode.svelte";
  import PlayerKeyboard from "$components/PlayerKeyboard.svelte";
  import Social from "$components/Social.svelte";
  import {
    account,
    type AccountLink,
    type AccountPage,
    finishProfile,
    manualSignIn,
    websiteCode,
  } from "$lib/account.svelte";
  import { recoveryNotice } from "$lib/accountWatch";
  import { api, ask, errorText, onAndroid, type PlayerView } from "$lib/api";
  import { app, toast } from "$lib/app.svelte";
  import { keyboardFor } from "$lib/playerKeyboard";
  import { modal } from "$lib/portal";

  let { page }: { page: AccountPage } = $props();
  const online = $derived(page.kind === "online");
  let intent = $state<AccountLink | null>(null);
  let accountId = $state("");
  let view = $state<PlayerView | null>(null);
  let screen = $state("");
  let busy = $state(false);
  let error = $state("");
  let remember = $state(false);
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
  const binding = $derived(screen === "migrate" || (!view?.name && availability === "Taken"));
  const active = $derived(view?.state === "active");
  const hub = $derived(app.config?.multiplayerServerHost ?? "hub.openrac.dev");

  let keyboard = $state<HTMLInputElement | null>(null);
  let restoring = false;

  function keyFields(node: HTMLElement) {
    const focus = (event: Event) => {
      const field = event.target;

      if (
        restoring ||
        keyboard ||
        !(field instanceof HTMLInputElement) ||
        !["text", "password"].includes(field.type) ||
        field.disabled ||
        field.readOnly
      )
        return;
      const kind = keyboardFor(
        document.documentElement.dataset.input === "pad",
        !!app.info?.handheld,
        onAndroid,
      );

      if (kind === "launcher") keyboard = field;
      else if (kind === "system" && event.type === "focusin") {
        void api
          .playerKeyboard()
          .catch(() => false)
          .then((shown) => {
            if (!shown && field === document.activeElement && field.isConnected) keyboard = field;
          });
      }
    };

    node.addEventListener("focusin", focus);
    node.addEventListener("click", focus);

    return () => {
      node.removeEventListener("focusin", focus);
      node.removeEventListener("click", focus);
    };
  }

  function finishTyping() {
    const field = keyboard;

    restoring = true;
    keyboard = null;
    void tick().then(() => {
      field?.focus();
      restoring = false;
    });
  }

  function clear() {
    keyboard = null;
    passphrase = extra = repeated = password = words = code = error = "";
    answers = ["", "", ""];
  }

  function show(page: string) {
    clear();
    if (view && page !== "words") view.words = [];
    screen = page;

    if (!page) {
      finishProfile("cancel");

      return;
    }

    void tick().then(() => {
      if (screen && panel) {
        panel.scrollTop = 0;
        if (screen === "words") panel.closest<HTMLElement>('[role="dialog"]')?.focus();
        else panel.querySelector<HTMLElement>("input, button")?.focus();
      }
    });
  }

  async function run(action: string, page = "home", value = "") {
    if (busy) return;
    busy = true;
    error = "";

    try {
      const response = api.playerAccount({
        ...(action === "website" && intent?.kind === "login" ? { origin: intent.origin } : {}),
        ...(action === "delete" || action === "claim" ? { device: view?.device } : {}),
        action,
        value,
        ...(action === "confirm" ? { answers: [...answers] } : {}),
        ...(["unlock", "recover", "finish", "confirm"].includes(action) ? { passphrase } : {}),
        ...(action === "migrate" ? { password } : {}),
        ...(["confirm", "recover"].includes(action) ? { extra } : {}),
      });

      password = "";
      const next = await response;

      if (next.state !== "setup" && !next.website) account.view = next;
      view = next;
      name = next.name;

      if (online && next.state === "active" && page === "home") {
        if (next.message) toast(next.message);
        finishProfile("play");

        return;
      }

      // A key restored at startup can be ready before its name arrives. Both link checks read the live profile.
      if (intent && next.state === "active" && (action === "state" || next.name)) {
        const link = intent;

        if (action !== "website" && action !== "linked") {
          busy = false;
          if (link.kind === "login") await run("website", "approve", link.value);
          else
            await run(
              "linked",
              link.kind === "rename" ? "name" : "delete",
              link.kind === "delete" ? link.value : "",
            );

          return;
        }

        if (link.kind === "rename") name = link.value;
        if (link.kind === "delete") accountId = link.value;
        intent = null;
      }

      if (action === "approve") toast(next.message);
      if (action === "decline") account.manual = "";
      show(page);
    } catch (e) {
      if (action !== "unlock" && action !== "system") intent = null;
      if (action === "website" || action === "approve") account.manual = "";

      if (!view) {
        toast(errorText(e), "error");
        show("");
      } else {
        if (!screen || action === "approve") show("home");
        error = errorText(e);
      }
    } finally {
      busy = false;
    }
  }

  async function playGuest() {
    if (busy) return;
    busy = true;

    try {
      if (view?.state === "setup" || view?.code || active)
        account.view = await api.playerAccount({ action: "lock" });
      clear();
      finishProfile("guest");
    } catch (e) {
      error = errorText(e);
    } finally {
      busy = false;
    }
  }

  function close() {
    if (busy) return;
    if (screen === "approve") void run("decline", "");
    else if (view?.state === "setup" || view?.code) void run("lock", "");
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
      await run("delete", "home", accountId);
    }
  }

  $effect(() => {
    const current = account.view;

    if (busy || !current || view?.state !== "active" || current.device !== view.device) return;
    if (current.state === "revoked") {
      view = current;
      show("home");
    } else if (screen === "home" && current.state === "active") view = current;
  });

  onMount(() => {
    if ("value" in page) intent = page;
    if (online) {
      void run("state").then(() => {
        if (view?.state === "guest") void run("create", "words");
      });
    } else void run(intent ? "state" : "refresh");
  });

  $effect(() => {
    if (screen !== "name") return;
    const candidate = name;

    password = "";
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
    if (screen && event.key === "Escape") {
      if (keyboard) finishTyping();
      else close();
    }
  }}
/>

{#snippet localPass()}
  <label>
    Passphrase for this device
    <input type="password" autocomplete="off" bind:value={passphrase} />
  </label>
  <small>
    Use at least 12 characters. You'll need this again after a restart or if you lock your key.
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
  <div class="overlay" inert={!!keyboard} {@attach modal}>
    <button class="backdrop" tabindex="-1" aria-label="Close" onclick={close}></button>
    <div
      class="modal panel rise"
      role="dialog"
      aria-modal="true"
      aria-labelledby="key-title"
      tabindex="-1"
    >
      <header>
        <h2 id="key-title">{online ? "Set up online play" : "Profile"}</h2>
        {#if online}<button disabled={busy} onclick={() => void playGuest()}>
            Play as a guest
          </button>{/if}
        <button disabled={busy} onclick={close}>Close</button>
      </header>
      <fieldset disabled={busy} bind:this={panel} {@attach keyFields}>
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
          {#if online}
            <button onclick={() => void run("lock")}>I already have an account</button>
          {/if}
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
            On your other device, open Player key, then Linked devices. Scan or type this code there
            within five minutes.
          </p>
          <PairCode code={view.code} />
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
        {:else if screen === "website"}
          <h3>Sign in on the website</h3>
          <label>
            Code shown on the website
            <input
              class="mono"
              autocomplete="off"
              autocapitalize="characters"
              spellcheck="false"
              maxlength="8"
              bind:value={code}
            />
          </label>
          <div class="buttons">
            <button
              class="primary"
              disabled={!websiteCode(code.toUpperCase())}
              onclick={() => {
                void run("website", "approve", manualSignIn(code));
              }}
            >
              Check code
            </button>
            <button
              onclick={() => {
                show("home");
              }}
            >
              Back
            </button>
          </div>
        {:else if screen === "approve" && view.website}
          <h3>Sign in as {view.name} · {view.tag}?</h3>
          <p>{view.website.site}</p>
          <strong class="code">{view.website.code}</strong>
          {#if view.website.network === "far"}
            <p class="err">Different network. Someone else may be trying to sign in.</p>
          {:else if view.website.network === "near"}
            <p>Same network. Check that this is your browser.</p>
          {:else}
            <p>We couldn't check whether the browser is on your network.</p>
          {/if}
          <p>Only say yes if you just pressed Sign in on that site and it shows this same code.</p>
          <div class="buttons">
            <button class="primary" onclick={close}>No</button>
            <button onclick={() => void run("approve", "", view?.website?.code)}>Yes</button>
          </div>
        {:else if screen === "delete"}
          <h3>Delete {view.name} · {view.tag}?</h3>
          {#if accountId}<p>Website account {accountId}</p>{/if}
          <p>You'll lose your account and stats. Your name stays reserved for 30 days.</p>
          <div class="buttons">
            <button onclick={close}>Keep account</button>
            <button onclick={() => void remove()}>Delete my account</button>
          </div>
        {:else if screen === "name" || screen === "migrate"}
          <h3>
            {screen === "migrate"
              ? "Link your account"
              : view.name
                ? `Change your name from ${view.name}`
                : "Choose a name"}
          </h3>
          <label>
            {screen === "migrate" ? "Registered name, including capitals" : "Player name"}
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
              Website or old account password
              <input type="password" maxlength="72" autocomplete="off" bind:value={password} />
            </label>
            <p>
              Only {hub} will check this password. The launcher won't save it. You'll keep your name and
              stats.
            </p>
          {:else}
            <small aria-live="polite">{availability || "Use 1 to 16 game characters."}</small>
            {#if !view.name && availability === "Taken"}
              <p>Did you register this name on the website? Enter your password to link it.</p>
              <label>
                Website password
                <input type="password" maxlength="72" autocomplete="off" bind:value={password} />
              </label>
              <small>Only {hub} will check it. The launcher won't save it.</small>
            {/if}
            <p>
              {#if view.name}
                You can change your name once every 30 days. During that time, you can take your old
                name back once.
              {:else}
                Choose a name now. You don't have to wait.
              {/if}
            </p>
          {/if}
          <div class="buttons">
            <button
              class="primary"
              disabled={!name ||
                (screen === "name" && !availability) ||
                (binding
                  ? !password
                  : ["Taken", "Too close to a taken name", "Choose another name"].includes(
                      availability,
                    ))}
              onclick={() => void run(binding ? "migrate" : "claim", "home", name)}
            >
              {binding ? "Link account" : view.name ? "Change name" : "Claim name"}{online
                ? " and play"
                : ""}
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
          <PairCode scanned={(value) => (code = value)} />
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
        {:else if active && online}
          <button
            class="primary"
            onclick={() => {
              show("name");
            }}
          >
            Choose a name
          </button>
          <button
            onclick={() => {
              finishProfile("play");
            }}
          >
            Play as {view.name || "Player"} · {view.tag}
          </button>
        {:else if active}
          <h3>{view.name || "Player"} · {view.tag}</h3>
          <p>Your recovery words are set up. Link a second device for another way back.</p>
          {#if view.recovered && !view.ready}<p>{recoveryNotice(view)}</p>{/if}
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
            {#if view.name}
              <button
                onclick={() => {
                  show("website");
                }}
              >
                Sign in on the website
              </button>
            {/if}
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
          {#if !onAndroid}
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
                onchange={(e) =>
                  void run("replace", "home", e.currentTarget.checked ? "yes" : "no")}
              />
            </label>
          {/if}
          <div class="buttons">
            {#if view.remembered}<button onclick={() => void run("forgetVault")}>
                Remove from {view.storage}
              </button>{/if}
            <button onclick={() => void run("lock")}>Lock and play as guest</button>
            <button
              class="ghost"
              onclick={() => {
                show("delete");
              }}
            >
              Delete my account
            </button>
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
            {#if view.remembered}
              <button class="primary" onclick={() => void run("system")}>
                Unlock with {view.storage}
              </button>
            {:else if view.storage}
              <label class="setting">
                <input type="checkbox" bind:checked={remember} /> Save this key in {view.storage} for
                next time
              </label>
            {/if}
            <button
              onclick={() =>
                void run("unlock", "home", remember && !view?.remembered ? "remember" : "")}
            >
              Unlock with passphrase
            </button>
          {:else if view.state === "revoked"}
            <h3>Signed out</h3>
            <p>{recoveryNotice(view)}</p>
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
            {#if !online}<button onclick={() => void playGuest()}>Play as a guest</button>{/if}
          </div>
        {/if}
        {#if error}<p class="err" role="alert">{error}</p>
        {:else if busy}<p role="status">Working… This can take a few seconds.</p>
        {:else if view.message}<p role="status">{view.message}</p>{/if}
      </fieldset>
    </div>
  </div>
{/if}

{#if keyboard}<PlayerKeyboard field={keyboard} done={finishTyping} />{/if}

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
    flex-shrink: 0;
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
    min-height: 0;
    overflow-y: auto;
    overflow-wrap: anywhere;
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
  fieldset :global(input:is([type="password"], :not([type]))) {
    font: inherit;
    padding: 8px 12px;
    color: var(--text);
    background: var(--control);
    border: 0;
    border-radius: var(--radius-sm);
  }
  fieldset :global(input:is([type="password"], :not([type])):focus) {
    outline: none;
    box-shadow: inset 0 0 0 2px var(--amber);
  }
  input:not([type="checkbox"]) {
    width: 100%;
    min-width: 0;
    font-size: 1rem;
    min-height: 44px;
  }
  @media (max-width: 520px) {
    header {
      padding: 10px 14px;
    }
    header button:nth-last-child(2) {
      order: 1;
      flex-basis: 100%;
      justify-content: center;
    }
    fieldset {
      padding: 14px;
      gap: 10px;
    }
  }
  .code {
    font-family: var(--font-mono);
    font-size: 1.5rem;
    letter-spacing: 0.1em;
  }
</style>
