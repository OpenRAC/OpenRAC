<script lang="ts">
  import { onDestroy, tick } from "svelte";

  import Icon from "$components/Icon.svelte";
  import { readPairingCode } from "$lib/pairing";

  let { code, scanned }: { code?: string; scanned?: (value: string) => void } = $props();
  let video = $state<HTMLVideoElement>();
  let photos = $state<HTMLInputElement>();
  let scanning = $state(false);
  let message = $state("");
  let stream: MediaStream | undefined;
  let generation = 0;

  async function qr(value: string) {
    const { default: encoder } = await import("qrcode");

    // Twice the size it is shown at, so that its squares stay sharp on a phone's screen.
    return encoder.toDataURL("openrac-pair-v1:" + value, { width: 444, margin: 4 });
  }

  function stop() {
    generation++;
    stream?.getTracks().forEach((t) => {
      t.stop();
    });
    stream = undefined;
    scanning = false;
  }
  onDestroy(stop);

  function accept(value?: string) {
    stop();
    message = value
      ? "Check the code on your other screen before approving."
      : "No device code found. Try another photo or type the code.";
    if (value) scanned?.(value);
  }

  async function camera() {
    stop();
    const token = generation;

    scanning = true;
    message = "";

    try {
      const feed = await navigator.mediaDevices.getUserMedia({
        video: { facingMode: "environment" },
        audio: false,
      });

      if (generation !== token) {
        feed.getTracks().forEach((t) => {
          t.stop();
        });

        return;
      }

      stream = feed;
      await tick();
      if (!video) return;
      // On a low window the picture opens under the edge of the dialog that scrolls.
      video.scrollIntoView({ block: "nearest" });
      video.srcObject = feed;
      await video.play();

      while (generation === token) {
        const value = await readPairingCode(video, video.videoWidth, video.videoHeight);

        if (token !== generation) return;

        if (value) {
          accept(value);

          return;
        }

        await new Promise((resolve) => setTimeout(resolve, 220));
      }
    } catch {
      if (token === generation) {
        stop();
        message = "Camera unavailable. Choose a photo or type the code.";
      }
    }
  }
  async function photo(file?: File) {
    if (!file) return;
    stop();
    const token = generation;

    try {
      if (file.size > 12 * 1024 * 1024) throw new Error();
      const image = await createImageBitmap(file);

      try {
        const value = await readPairingCode(image, image.width, image.height);

        if (generation === token) accept(value);
      } finally {
        image.close();
      }
    } catch {
      if (token === generation) accept();
    }
  }
</script>

{#if code}
  {#await qr(code)}
    <div class="qr"></div>
  {:then source}
    <img class="qr" src={source} alt="Device linking QR code" />
  {:catch}
    <p>Type the code below on your linked device.</p>
  {/await}
{:else}
  <div class="scan">
    <div class="ways">
      <!-- One button that starts and stops: the focus stays on it. -->
      <button
        onclick={() => {
          if (scanning) stop();
          else void camera();
        }}
      >
        <Icon name={scanning ? "x" : "camera"} />
        {scanning ? "Stop the camera" : "Scan with the camera"}
      </button>
      <button onclick={() => photos?.click()}>
        <Icon name="image" />
        Choose a photo
      </button>
      <input
        bind:this={photos}
        type="file"
        hidden
        aria-label="Photo of the code"
        accept="image/png,image/jpeg,image/webp"
        onchange={(event) => void photo(event.currentTarget.files?.[0])}
      />
    </div>
    {#if scanning}
      <video bind:this={video} muted playsinline></video>
    {/if}
    <small role="status">{message}</small>
  </div>
{/if}

<style>
  /* The code's own white margin is the tile. Its place is kept while it is drawn. */
  .qr {
    display: block;
    width: min(200px, 42dvh, 100%);
    aspect-ratio: 1;
    margin-inline: auto;
    border-radius: var(--radius);
  }
  p {
    color: var(--body);
  }
  .scan {
    min-width: 0;
  }
  .ways {
    display: grid;
    /* Side by side, or one under the other where the words need the width. */
    grid-template-columns: repeat(auto-fit, minmax(min(100%, 13.5rem), 1fr));
    gap: 6px;
  }
  button {
    justify-content: center;
  }
  video {
    display: block;
    width: 100%;
    /* Set at once, so that nothing moves when the picture comes. */
    height: min(38dvh, 320px);
    margin-top: 6px;
    border-radius: var(--radius);
    background: var(--ink-deep);
    object-fit: cover;
  }
  small {
    display: block;
    font-size: 0.8125rem;
    line-height: 1.5;
    color: var(--body);
  }
  /* The status is always there for a screen reader, but takes room only when it says something. */
  small:not(:empty) {
    margin-top: 8px;
  }
</style>
