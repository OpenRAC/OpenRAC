<script lang="ts">
  let { name, root }: { name: string; root: string } = $props();
  const tag = $derived("#" + root.slice(0, 4).toUpperCase());
</script>

{name === "Key " + tag || !name ? "Key" : name} <span class="mono">{tag}</span>

<style>
  span {
    color: var(--soft);
    font-size: 0.875rem;
    white-space: nowrap;
  }
</style>
