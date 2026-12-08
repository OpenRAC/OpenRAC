<script lang="ts">
  // The Christmas theme (Settings, General): snow, lights and a snow bank behind the pages
  // ($lib/snow). still: the system asks for less motion, so it is drawn once and stands still.
  import { onAndroid } from "$lib/api";
  import { startSnow } from "$lib/snow";

  let { still = false }: { still?: boolean } = $props();

  let canvas: HTMLCanvasElement;

  // On Android the lights hang down the rail's side, under the logo (user decision).
  $effect(() => startSnow(canvas, still, onAndroid));
</script>

<canvas bind:this={canvas} class="snow" aria-hidden="true"></canvas>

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
</style>
