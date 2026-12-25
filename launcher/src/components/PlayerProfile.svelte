<script lang="ts">
  // The online player as a row (Settings, the game's page): who is signed in, and the way to change
  // it. The game's page adds Play online.
  import type { Snippet } from "svelte";

  import { account } from "$lib/account.svelte";

  let { children }: { children?: Snippet } = $props();
  const view = $derived(account.view);
</script>

<div class="setting profile">
  <span class="text">
    <strong>
      {#if view?.state === "active"}{view.name.length ? view.name : "Player"}
        <span class="mono muted">#{view.tag}</span>{:else}Online profile{/if}
    </strong>
    <small>
      {#if view?.state === "active"}
        {view.queued ? "Waiting for your name" : "Signed in to Up Your Arsenal's multiplayer."}
      {:else if view?.state === "locked"}Locked. Unlock it, or play as a guest.
      {:else}A name, stats and friends for multiplayer. Guests play without them.{/if}
    </small>
  </span>
  <span class="buttons">
    <button
      disabled={!!account.page}
      onclick={() => {
        account.page = { kind: "profile" };
      }}
    >
      {view?.state === "active" ? "Profile" : view?.state === "locked" ? "Unlock" : "Set up"}
    </button>
    {@render children?.()}
  </span>
</div>

<style>
  .profile {
    flex-wrap: wrap;
    gap: 10px 16px;
  }

  .profile > .text {
    flex: 1 1 14rem;
  }

  .buttons {
    display: flex;
    flex-wrap: wrap;
    gap: 8px;
  }
</style>
