<script lang="ts">
  import Icon from "$components/Icon.svelte";
  import { account } from "$lib/account.svelte";
  import { recoveryNotice } from "$lib/accountWatch";

  const notice = $derived(recoveryNotice(account.view) || account.view?.claimResult);
</script>

{#if notice}
  <div class="panel notice" role="status">
    <Icon name="warn" />
    <p class="grow">{notice}</p>
    <button onclick={() => (account.page = { kind: "profile" })}>Profile</button>
  </div>
{/if}

<style>
  .notice {
    position: relative;
    z-index: 1;
    display: flex;
    align-items: center;
    gap: 12px;
    color: var(--amber);
  }
  p {
    flex: 1;
    margin: 0;
    color: var(--text);
    line-height: 1.4;
  }
</style>
