<script lang="ts">
  // The year and region over a game's name ("2002 · PAL"), the same on the desktop and Android.
  import type { GameView, VersionView } from "$lib/api";
  import { regionLabel } from "$lib/labels";

  let { game, version }: { game: GameView; version: VersionView } = $props();

  const text = $derived(
    [game.year, regionLabel(version.name)].filter((part) => !!part).join(" · "),
  );
</script>

<span class="region">{text}</span>

<style>
  /* One look on the desktop's band and beside Android's disc. */
  .region {
    display: inline-flex;
    max-width: 100%;
    overflow: hidden;
    font-family: var(--font-sans);
    font-size: 0.75rem;
    font-weight: 600;
    letter-spacing: 0.14em;
    text-transform: uppercase;
    color: var(--glow);
    text-overflow: ellipsis;
    white-space: nowrap;
  }
</style>
