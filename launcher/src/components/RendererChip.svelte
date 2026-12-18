<script lang="ts">
  // How a game draws, as one chip beside its year and region ("Vulkan"), on the desktop's band
  // and beside Android's disc. Its list picks the game's own renderer or the default: Vulkan, or
  // on Android what suits the GPU (core config.rs, OpenracPlugin.kt). On Android with an Adreno
  // GPU and Vulkan, the same list picks the GPU driver too: the system's, or a package the player
  // adds (the zip Android emulators take, loaded through libadrenotools; docs/port/ANDROID.md).
  import Menu, { type MenuItem } from "$components/Menu.svelte";
  import { api, ask, type Config, onAndroid } from "$lib/api";
  import {
    app,
    chooseGpuDriver,
    chooseRenderer,
    guard,
    hdrOffForOpenGl,
    removalBlocked,
    toast,
  } from "$lib/app.svelte";
  import { gpu, readGpu } from "$lib/gpu.svelte";

  let { game, busy = false }: { game: string; busy?: boolean } = $props();

  type Pick = Config["renderer"];

  const platform = $derived(app.info?.platform);
  /** iOS draws with Metal only: nothing to pick. */
  const shown = $derived(
    platform === "windows" ||
      platform === "linux" ||
      platform === "macos" ||
      platform === "android",
  );
  /** Android's default depends on the GPU, or on an older launcher's pick (OpenracPlugin.kt). */
  $effect(() => {
    void readGpu(true);
  });
  const androidDefault = $derived<Pick>(gpu.info?.renderer === "gles" ? "opengl" : "vulkan");

  const own = $derived<Pick | null>(app.config?.gameRenderers[game] ?? null);
  const fallback = $derived<Pick>(onAndroid ? androidDefault : (app.config?.renderer ?? "vulkan"));
  const used = $derived<Pick>(own ?? fallback);
  let saving = $state(false);

  function nameOf(pick: Pick): string {
    if (pick === "opengl") return onAndroid ? "OpenGL ES" : "OpenGL";

    return platform === "macos" ? "Metal" : "Vulkan";
  }

  /** The driver list shows with Vulkan on Adreno, where packages load. */
  const drivers = $derived(onAndroid && gpu.info?.device.gpu === "adreno" && used === "vulkan");
  /** The game's own driver, else the one picked before per-game drivers, else the system's. */
  const driverId = $derived(app.config?.gameGpuDrivers[game] ?? gpu.info?.selected ?? "system");
  const driver = $derived(gpu.info?.drivers.find((d) => d.id === driverId) ?? null);
  const text = $derived(drivers && driver ? `${nameOf(used)} · ${driver.name}` : nameOf(used));

  const rendererItems = $derived<MenuItem[]>([
    {
      label: `Default (${nameOf(fallback)})`,
      icon: "reset",
      checked: own === null,
      heading: drivers ? "Renderer" : undefined,
      run: () => void pick(null),
    },
    {
      label: nameOf("vulkan"),
      icon: "image",
      checked: own === "vulkan",
      run: () => void pick("vulkan"),
    },
    {
      label: nameOf("opengl"),
      icon: "image",
      checked: own === "opengl",
      run: () => void pick("opengl"),
    },
  ]);
  const driverItems = $derived<MenuItem[]>(
    drivers
      ? [
          {
            label: "System driver",
            icon: "gear",
            checked: !driver,
            heading: "GPU driver",
            run: () => void pickDriver("system"),
          },
          ...(gpu.info?.drivers ?? []).map((d) => ({
            label: `${d.name} ${d.version}`,
            icon: "download" as const,
            checked: d.id === driver?.id,
            run: () => void pickDriver(d.id),
          })),
          { label: "Add driver (.zip)", icon: "upload", run: () => void addDriver() },
          ...(gpu.info?.drivers ?? []).map((d) => ({
            label: `Remove ${d.name} ${d.version}`,
            icon: "trash" as const,
            danger: true,
            run: () => void removeDriver(d.id, `${d.name} ${d.version}`),
          })),
        ]
      : [],
  );
  const items = $derived([...rendererItems, ...driverItems]);

  async function pickDriver(id: string) {
    if (saving || id === (driver?.id ?? "system")) return;
    saving = true;
    const saved = await chooseGpuDriver(game, id);

    saving = false;

    if (saved) {
      toast(app.game?.running ? "Used after the game restarts." : "Used from the next start.");
    }
  }

  async function addDriver() {
    saving = true;
    const added = await guard(api.gpuDriverImport());

    await readGpu();
    saving = false;
    if (added) toast(`Added ${added.name} ${added.version}.`);
  }

  async function removeDriver(id: string, name: string) {
    if (removalBlocked()) return;
    if (!(await ask(`Remove ${name}?`, "Remove"))) return;
    saving = true;
    await guard(api.gpuDriverRemove(id));
    await readGpu();
    saving = false;
  }

  async function pick(choice: Pick | null) {
    if (choice === own || saving) return;
    saving = true;
    const saved = await chooseRenderer(game, choice);

    saving = false;
    if (!saved) return;
    const now = choice ?? fallback;
    // HDR on would start the game with Vulkan anyway.
    const hdr = now === "opengl" ? await hdrOffForOpenGl(game) : "";
    const said = app.game?.running
      ? `${nameOf(now)} after the game restarts.`
      : `${nameOf(now)} from the next start.`;

    toast(hdr ? `${said} ${hdr}` : said);
  }
</script>

{#if shown}
  <span class="renderer">
    <Menu
      {items}
      {text}
      chip
      align="start"
      label={`Renderer: ${text}. Change it for this game`}
      dense
      disabled={busy || saving}
    />
  </span>
{/if}

<style>
  /* A chip beside the year and region, in plain letters. It keeps the line as tall as those words,
     so the chip's extra height goes out above and below; the line's own margin keeps it off the name. */
  .renderer {
    display: inline-flex;
    min-width: 0;
    max-width: 100%;
    margin-block: calc((1lh - 26px) / 2);
    font-family: var(--font-sans);
    font-size: 0.75rem;
    font-weight: 600;
    letter-spacing: 0.02em;
    text-transform: none;
    white-space: nowrap;
  }

  :global(html[data-platform="android"]) .renderer {
    margin-block: calc((1lh - 30px) / 2);
  }
</style>
