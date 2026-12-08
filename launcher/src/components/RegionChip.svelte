<script lang="ts">
  // The year and region over a game's name ("2002 · PAL"), the same on the desktop and Android.
  // When the launcher knows more than one disc of the game (PAL and NTSC-U), it opens a list to
  // switch: each disc keeps its own set-up, saves and logs (core/src/disc_choice.rs).
  import Menu, { type MenuItem } from "$components/Menu.svelte";
  import type { GameView, VersionView } from "$lib/api";
  import { app, chooseDisc } from "$lib/app.svelte";
  import { choiceFor } from "$lib/discChoice";
  import { regionLabel } from "$lib/labels";

  let {
    game,
    version,
    busy = false,
  }: { game: GameView; version: VersionView; busy?: boolean } = $props();

  const choice = $derived(choiceFor(app.discChoices, game.id));
  const text = $derived(
    [game.year, regionLabel(version.name)].filter((part) => !!part).join(" · "),
  );
  let switching = $state(false);

  const items = $derived<MenuItem[]>(
    choice
      ? game.versions
          .filter((v) => choice.versions.includes(v.key))
          .map((v) => ({
            label: `${regionLabel(v.name)} · ${v.serial}`,
            icon: "disc" as const,
            checked: v.key === choice.chosen,
            run: () => void pick(v.key),
          }))
      : [],
  );

  async function pick(key: string) {
    if (key === choice?.chosen || switching) return;
    switching = true;
    await chooseDisc(key);
    switching = false;
  }
</script>

{#if items.length}
  <span class="region">
    <Menu
      {items}
      {text}
      chip
      align="start"
      label={`${text}: change the region`}
      disabled={busy || switching}
    />
  </span>
{:else}
  <span class="region">{text}</span>
{/if}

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
