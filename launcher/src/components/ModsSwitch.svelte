<script module lang="ts">
  /** The last count read for each version: shown at once when the page comes back, which read it
   *  again and blinked the number in. */
  const lastCount: Record<string, number | null> = {};
</script>

<script lang="ts">
  // Whether Play brings the mods (config.playWithMods), with how many mods are on. Beside the disc
  // on Games (X turns it there).
  import type { VersionView } from "$lib/api";
  import { app } from "$lib/app.svelte";
  import { supports } from "$lib/capabilities";
  import { modsOnCount, setWithMods } from "$lib/gameMenu.svelte";
  import { WITH_MODS } from "$lib/modsText";

  import BandSwitch from "./BandSwitch.svelte";

  let {
    version,
    setUp,
    compact = false,
  }: { version: VersionView; setUp: boolean; compact?: boolean } = $props();

  const on = $derived(app.config?.playWithMods ?? false);

  /** How many mods are on for the game; null until read (or where they cannot be). */
  let count = $state<number | null>(null);

  $effect(() => {
    const target = version;

    count = lastCount[target.key] ?? null;
    if (!setUp) return;
    let current = true;

    void modsOnCount(target).then((n) => {
      lastCount[target.key] = n;
      if (current) count = n;
    });

    return () => {
      current = false;
    };
  });
</script>

<BandSwitch
  {compact}
  kind="with-mods"
  icon="mods"
  {on}
  {count}
  label={WITH_MODS.label}
  enable={WITH_MODS.enable}
  disable={WITH_MODS.disable}
  hint={WITH_MODS.hint}
  disabled={!supports(app.info, "mods")}
  onclick={() => void setWithMods(!on)}
/>
