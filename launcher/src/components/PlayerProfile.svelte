<script lang="ts">
  import { account } from "$lib/account.svelte";
  const view = $derived(account.view);
  const active = $derived(view?.state === "active");
</script>

<div class="setting">
  <span class="text">
    <strong>Profile</strong>
    <small>
      {#if active && view}{view.name || "Player"} · {view.tag}{view.queued
          ? " · Waiting for your name"
          : ""}
      {:else if view?.state === "locked"}Unlock your key before you start, or play as a guest.
      {:else}Guests play without rankings or friends.{/if}
    </small>
  </span>
  <button
    disabled={!!account.page}
    onclick={() => {
      account.page = { kind: "profile" };
    }}
  >
    {view?.state === "guest" ? "Set up online play" : "Player key"}
  </button>
</div>
