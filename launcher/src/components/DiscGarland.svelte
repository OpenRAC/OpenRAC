<script lang="ts">
  // The Christmas theme on Android's Games: a short string of lights across the picked disc that
  // turns with it; the lights hang on strings, swing as the disc and the wheel move, and knock
  // softly ($lib/discGarland). It lies inside the disc, so it moves with it exactly. still: the
  // system asks for less motion, so they hang still.
  import { cubicIn } from "svelte/easing";
  import { fade } from "svelte/transition";

  import { startGarland } from "$lib/discGarland";

  let { still = false }: { still?: boolean } = $props();

  let canvas: HTMLCanvasElement;

  $effect(() => startGarland(canvas, still));
</script>

<!-- It fades in on its own (startGarland) and out here, as the disc changes or Christmas mode ends. -->
<canvas
  bind:this={canvas}
  class="garland"
  aria-hidden="true"
  out:fade={{ duration: still ? 0 : 500, easing: cubicIn }}
></canvas>

<style>
  /* Over the disc and a little past it, room for the lights to swing out; it never takes a touch. */
  .garland {
    position: absolute;
    inset: -17.5%;
    width: 135%;
    height: 135%;
    pointer-events: none;
  }
</style>
