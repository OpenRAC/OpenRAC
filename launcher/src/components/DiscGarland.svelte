<script lang="ts">
  // The Christmas theme on Android's Games: a short string of lights across the picked disc that
  // turns with it; the lights hang on strings, swing as the disc and the wheel move, and knock
  // softly ($lib/discGarland). still: the system asks for less motion, so they hang still.
  import { startGarland } from "$lib/discGarland";

  let { stage, still = false }: { stage: HTMLElement; still?: boolean } = $props();

  let canvas: HTMLCanvasElement;

  $effect(() => startGarland(canvas, stage, still));
</script>

<canvas bind:this={canvas} class="garland" aria-hidden="true"></canvas>

<style>
  /* Over the wheel, under nothing that takes a touch: it never takes one itself. */
  .garland {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    pointer-events: none;
  }
</style>
