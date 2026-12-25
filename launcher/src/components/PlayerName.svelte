<script lang="ts">
  let { name, root }: { name: string; root: string } = $props();
  const tag = $derived("#" + root.slice(0, 4).toUpperCase());
  // Older servers call an account without a name "Key".
  const unnamed = $derived(!name || name === "Player " + tag || name === "Key " + tag);
</script>

{unnamed ? "Player" : name} <span class="mono">{tag}</span>

<style>
  span {
    color: var(--soft);
    font-size: 0.875rem;
    white-space: nowrap;
  }
</style>
