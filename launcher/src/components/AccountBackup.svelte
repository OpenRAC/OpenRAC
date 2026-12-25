<script lang="ts">
  // A new key for a player whose device and paper are both gone: with the backup password, or with
  // three trusted friends (core/src/social/). It always takes 72 hours.
  import { type AccountFlow, PASSPHRASE_LENGTH } from "$lib/accountFlow.svelte";
  import { dateTime } from "$lib/accountWatch";
  import { api, ask, errorText } from "$lib/api";

  import AccountPanel from "./AccountPanel.svelte";
  import SecretField from "./SecretField.svelte";

  let { flow }: { flow: AccountFlow } = $props();
  const STEPS = [
    { key: "password", label: "Use my backup password", go: "Start the 72 hours" },
    { key: "prepare", label: "Ask trusted friends", go: "Make a request" },
    { key: "submit", label: "Send three approvals", go: "Start the 72 hours" },
    { key: "complete", label: "Check or finish a request", go: "Check and finish" },
    { key: "discard", label: "Discard a request made here", go: "Discard" },
  ] as const;

  let step = $state<(typeof STEPS)[number]["key"]>("password");
  let player = $state("");
  let password = $state("");
  let passphrase = $state("");
  let request = $state("");
  let approvals = $state("");
  const current = $derived(STEPS.find((one) => one.key === step) ?? STEPS[0]);
  const ready = $derived(
    passphrase.trim().length >= PASSPHRASE_LENGTH &&
      (step === "password"
        ? !!player.trim() && !!password
        : step === "prepare"
          ? !!player.trim()
          : step !== "submit" || (!!request.trim() && !!approvals.trim())),
  );

  async function run() {
    if (flow.busy) return;
    if (
      step === "discard" &&
      !(await ask(
        "Remove this replacement key? You can't finish this request afterwards.",
        "Discard key",
      ))
    )
      return;
    if (
      step === "complete" &&
      !(await ask(
        "If the wait is over, this replaces the player key saved on this device and signs out your other devices.",
        "Check and finish",
      ))
    )
      return;
    flow.busy = true;
    flow.error = flow.said = "";
    const action = step;

    try {
      const result = await api.playerSocial({
        action,
        value: (action === "submit" ? request : player).trim(),
        extra: approvals,
        passphrase,
        ...(action === "password" ? { password } : {}),
      });

      if (action === "prepare") {
        request = result.output;
        step = "submit";
        flow.said =
          "Send the request to your trusted friends. Keep a copy until you have their approvals.";
      } else if (result.ready) {
        step = "complete";
        flow.said = `Come back to this device after ${dateTime(result.ready)} to finish.`;
      } else if (action === "discard") flow.said = "The request is gone.";
      else {
        // Finished: the new key is on this device, waiting for its passphrase.
        flow.busy = false;
        await flow.run("refresh");
      }
    } catch (e) {
      flow.error = errorText(e);
    } finally {
      password = "";
      flow.busy = false;
    }
  }
</script>

<AccountPanel
  {flow}
  icon="users"
  title="Backup password or friends"
  status={flow.said}
  submit={() => void run()}
>
  <p>
    You wait 72 hours, and a linked device can stop it. Your other devices are signed out at the
    end. Saved servers and history come back only with your list key.
  </p>
  <div class="stack">
    <label for="backup-step">What do you want to do?</label>
    <select id="backup-step" bind:value={step}>
      {#each STEPS as one (one.key)}<option value={one.key}>{one.label}</option>{/each}
    </select>
  </div>
  {#if step === "password" || step === "prepare"}
    <div class="stack">
      <label for="backup-player">Player name or account key</label>
      <input
        id="backup-player"
        type="text"
        maxlength="64"
        autocomplete="off"
        autocapitalize="off"
        spellcheck="false"
        bind:value={player}
      />
    </div>
  {/if}
  {#if step === "password"}
    <SecretField label="Backup password" bind:value={password} />
  {:else if step === "submit"}
    <div class="stack">
      <label for="backup-request">The request, good for one day</label>
      <textarea id="backup-request" rows="3" spellcheck="false" bind:value={request}></textarea>
    </div>
    <div class="stack">
      <label for="backup-approvals">Three approvals, one on each line</label>
      <textarea id="backup-approvals" rows="4" spellcheck="false" bind:value={approvals}></textarea>
    </div>
  {:else if step === "discard"}
    <p>
      Only the new key made here goes away. To stop a takeover that already waits, use a linked
      device.
    </p>
  {/if}
  <SecretField
    label="Passphrase for this device"
    bind:value={passphrase}
    note={`At least ${String(PASSPHRASE_LENGTH)} characters. The same one until you finish.`}
  />
  {#snippet foot()}
    <button
      type="button"
      class="ghost"
      onclick={() => {
        flow.back();
      }}
    >
      Back
    </button>
    <button class="primary" disabled={!ready}>{current.go}</button>
  {/snippet}
</AccountPanel>

<style>
  select {
    width: 100%;
    min-height: 44px;
  }
</style>
