<script lang="ts">
  // The year and region over a game's name ("2002 · PAL"), the same on the desktop and Android.
  // It opens the list of the game's regions the launcher knows, to switch between them, and
  // "Add a disc" sets another one up from its disc image. Each region keeps its own set-up,
  // saves and logs (core/src/disc_choice.rs).
  import Menu, { type MenuItem } from "$components/Menu.svelte";
  import type { GameView, VersionView } from "$lib/api";
  import { addRegion, app, chooseDisc } from "$lib/app.svelte";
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

  const known = $derived(
    choice ? game.versions.filter((v) => choice.versions.includes(v.key)) : [version],
  );
  const items = $derived<MenuItem[]>([
    ...known.map((v) => ({
      label: `${regionLabel(v.name)} · ${v.serial}`,
      icon: "disc" as const,
      checked: v.key === (choice?.chosen ?? version.key),
      run: () => void pick(v.key),
    })),
    ...(known.length < game.versions.length
      ? [
          {
            label: "Add a disc…",
            icon: "plus" as const,
            heading: "Another region",
            run: () => void during(addRegion(game.id, game.title)),
          },
        ]
      : []),
  ]);

  async function during(work: Promise<unknown>) {
    if (switching) return;
    switching = true;
    await work;
    switching = false;
  }

  async function pick(key: string) {
    if (key === (choice?.chosen ?? version.key)) return;
    await during(chooseDisc(key));
  }
</script>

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
