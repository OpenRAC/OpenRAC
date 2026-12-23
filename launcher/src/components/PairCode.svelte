<script lang="ts">
  import { onDestroy, tick } from "svelte";

  import { readPairingCode } from "$lib/pairing";

  let { code, scanned }: { code?: string; scanned?: (value: string) => void } = $props();
  let video = $state<HTMLVideoElement>();
  let scanning = $state(false);
  let message = $state("");
  let stream: MediaStream | undefined;
  let generation = 0;

  async function qr(value: string) {
    const { default: encoder } = await import("qrcode");

    return encoder.toDataURL("openrac-pair-v1:" + value, { width: 222, margin: 4 });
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
  {#await qr(code) then source}
    <img width="222" height="222" src={source} alt="Device linking QR code" />
  {:catch}
    <p>Type the code below on your linked device.</p>
  {/await}
{:else}
  {#if scanning}
    <video bind:this={video} muted playsinline></video>
    <button onclick={stop}>Stop camera</button>
  {:else}
    <button onclick={() => void camera()}>Scan QR code</button>
    <label>
      Or choose a photo
      <input
        type="file"
        accept="image/png,image/jpeg,image/webp"
        onchange={(event) => void photo(event.currentTarget.files?.[0])}
      />
    </label>
  {/if}
  <small role="status">{message}</small>
{/if}

<style>
  img,
  video {
    display: block;
    max-width: 100%;
    height: auto;
    margin: 0.75rem auto;
  }
  video {
    width: 20rem;
  }
  input {
    max-width: 100%;
  }
</style>
