<script module lang="ts">
  import type { TexturePackView } from "$lib/api";

  /** The last view read for each version: shown at once when the page comes back. */
  const lastView: Record<string, TexturePackView | null> = {};
</script>

<script lang="ts">
  // Whether Play uses the game's texture packs (the `texture_pack` setting), with how many are on.
  // Beside the Mods switch on Games.
  import { api, type VersionView } from "$lib/api";
  import { guardShown } from "$lib/app.svelte";
  import { WITH_TEXTURES } from "$lib/modsText";
  import { packsOn } from "$lib/texturePacks";

  import BandSwitch from "./BandSwitch.svelte";

  let { version, compact = false }: { version: VersionView; compact?: boolean } = $props();

  let view = $state<TexturePackView | null>(null);

  $effect(() => {
    const target = version;

    view = lastView[target.key] ?? null;
    // Read whether or not the disc is set up: a game set up elsewhere has its install folder too.
    // A version whose packs cannot be read shows no switch.
    let current = true;

    void api.texturePacks(target.game, target.name).then(
      (next) => {
        lastView[target.key] = next;
        if (current) view = next;
      },
      () => undefined,
    );

    return () => {
      current = false;
    };
  });

  async function toggle() {
    if (!view) return;
    const next = await guardShown(
      api.texturePacksSet(version.game, version.name, { enabled: !view.enabled }),
    );

    if (next) {
      lastView[version.key] = next;
      view = next;
    }
  }
</script>

<!-- Only for a game whose texture packs can be read (its port plays and its disc is set up). -->
{#if view}
  <BandSwitch
    {compact}
    kind="with-textures"
    icon="image"
    on={view.enabled}
    count={packsOn(view)}
    label={WITH_TEXTURES.label}
    enable={WITH_TEXTURES.enable}
    disable={WITH_TEXTURES.disable}
    hint={WITH_TEXTURES.hint}
    onclick={() => void toggle()}
  />
{/if}
