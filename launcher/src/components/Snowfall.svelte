<script lang="ts">
  // Christmas mode (Settings, General): snow and lights behind the pages ($lib/snow). It fades in
  // and out as the switch turns. still: the system asks for less motion, so it stands still.
  import { untrack } from "svelte";
  import { cubicIn, cubicOut } from "svelte/easing";
  import { fade } from "svelte/transition";

  import { onAndroid } from "$lib/api";
  import { startSnow } from "$lib/snow";

  let { still = false, shift = 0 }: { still?: boolean; shift?: number } = $props();

  let canvas: HTMLCanvasElement;
  // Slow and soft both ways, so the switch never makes the window flash.
  const shown = $derived({ duration: still ? 0 : 1200, easing: cubicOut });
  const hidden = $derived({ duration: still ? 0 : 700, easing: cubicIn });
  let deep: HTMLCanvasElement | undefined = $state();

  // On Android the lights hang on the disc (DiscGarland.svelte) and some snow falls behind the wave, for
  // depth (user decisions); the snow follows the wheel of discs as the wave does. `shift` is read
  // each frame, so a turn does not restart it.
  $effect(() =>
    startSnow(canvas, { still, rail: onAndroid, shift: () => untrack(() => shift), deep }),
  );
</script>

{#if onAndroid}
  <canvas
    bind:this={deep}
    class="snow deep"
    aria-hidden="true"
    in:fade|global={shown}
    out:fade|global={hidden}
  ></canvas>
{/if}
<canvas bind:this={canvas} class="snow" aria-hidden="true" in:fade={shown} out:fade={hidden}
></canvas>

<style>
  /* Under the pages, over the window's ground and Games' wave; never takes a click. */
  .snow {
    position: absolute;
    inset: 0;
    z-index: -1;
    width: 100%;
    height: 100%;
    pointer-events: none;
    /* The snow is the text's off-white. */
    color: var(--text);
  }

  /* Under Android's wave (z-index -1 too, earlier in the shell). */
  .deep {
    z-index: -2;
  }
</style>
