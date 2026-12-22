<script lang="ts">
  // Settings: the multiplayer hub every game's online play starts at (core/src/multiplayer.rs),
  // the official one unless the player names another, as anyone can host one (OpenRAC/Server).
  // The hub logs players in and lists the game servers they pick from. Play gives it to the game
  // as OPENRAC_SERVER=host:port; the multiplayer mod and Up Your Arsenal's online play read it.
  // "Test connection" makes a short TCP connection to it.
  import { api, errorText } from "$lib/api";
  import {
    hostProblem,
    isOfficial,
    OFFICIAL_HOST,
    OFFICIAL_PORT,
    portProblem,
    serverAddress,
  } from "$lib/multiplayerServer";

  import Icon from "./Icon.svelte";
  import ServerList from "./ServerList.svelte";

  let { host = $bindable(), port = $bindable() }: { host: string; port: number } = $props();

  const hostError = $derived(hostProblem(host));
  const portError = $derived(portProblem(port));
  const problem = $derived(hostError ?? portError);
  const official = $derived(isOfficial(host, port));

  /** What the last test found, for the server it tested; another server typed clears it. */
  let tested = $state<{ address: string; ok: boolean; text: string } | null>(null);
  let testing = $state(false);
  const address = $derived(problem ? "" : serverAddress(host, port));
  const shown = $derived(tested?.address === address ? tested : null);

  async function test() {
    const at = address;

    testing = true;

    try {
      await api.multiplayerServerTest(host.trim(), port);
      tested = { address: at, ok: true, text: `Connected to ${at}.` };
    } catch (e) {
      tested = { address: at, ok: false, text: `No answer: ${errorText(e)}` };
    }

    testing = false;
  }

  function reset() {
    host = OFFICIAL_HOST;
    port = OFFICIAL_PORT;
  }
</script>

<!-- A row as every setting: its name and one line on the left, the address on the right. The line
     is the note, a problem with what was typed, or what the test found; it never adds a line. -->
<div class="setting server">
  <span class="text">
    <strong id="multiplayer-server-label">Multiplayer server</strong>
    <small
      id="multiplayer-server-note"
      class={{ ok: !problem && shown?.ok, err: !!problem || shown?.ok === false }}
    >
      {#if problem}{problem}
      {:else if testing}Connecting…
      {:else if shown}{shown.text}
      {:else if official}The official OpenRAC server for online play.
      {:else}Your own server. Everyone you play with uses the same one.{/if}
    </small>
  </span>
  <div class="address" role="group" aria-labelledby="multiplayer-server-label">
    <input
      id="multiplayer-server-host"
      type="text"
      class="mono host"
      autocomplete="off"
      autocapitalize="off"
      spellcheck="false"
      maxlength="253"
      aria-label="Host"
      aria-invalid={!!hostError}
      aria-describedby="multiplayer-server-note"
      placeholder={OFFICIAL_HOST}
      bind:value={host}
    />
    <input
      id="multiplayer-server-port"
      type="text"
      class="mono port"
      inputmode="numeric"
      maxlength="5"
      autocomplete="off"
      aria-label="Port"
      aria-invalid={!!portError}
      aria-describedby="multiplayer-server-note"
      placeholder={String(OFFICIAL_PORT)}
      value={Number.isFinite(port) ? String(port) : ""}
      oninput={(e) => {
        const digits = e.currentTarget.value.replace(/\D/g, "");

        e.currentTarget.value = digits;
        port = digits ? Number(digits) : NaN;
      }}
    />
    <button disabled={!!problem || testing} onclick={() => void test()}>Test</button>
    <button
      class="icon"
      disabled={official}
      onclick={reset}
      aria-label="Reset to the official server"
      title="Reset to the official server"
    >
      <Icon name="reset" size={16} />
    </button>
  </div>
</div>

<ServerList />

<style>
  .address {
    display: flex;
    align-items: center;
    gap: 6px;
    flex: none;
  }

  .host {
    width: 220px;
  }

  /* Five digits. */
  .port {
    width: 76px;
    text-align: center;
  }

  .icon {
    width: 40px;
    padding: 0;
    justify-content: center;
  }

  .ok {
    color: var(--ok);
  }

  .err {
    color: var(--err);
  }

  /* A narrow window: the address under the name, as wide as the row. */
  @media (max-width: 720px) {
    .server {
      flex-wrap: wrap;
    }

    .server > .text {
      flex-basis: 100%;
    }

    .address {
      flex: 1;
    }

    .host {
      flex: 1;
      width: auto;
      min-width: 0;
    }
  }
</style>
