<script lang="ts">
  // What a game draws with, as one chip beside its year and region ("Vulkan"). Its list picks the
  // renderer: automatic is Vulkan, or OpenGL on a device without Vulkan 1.1. On Android with an
  // Adreno GPU the list picks the GPU driver too: the system's, or a package the player adds (the
  // zip Android emulators take, loaded through libadrenotools; docs/port/ANDROID.md). Apple's
  // systems have Metal only, so nothing there.
  import Menu, { type MenuItem } from "$components/Menu.svelte";
  import { api, ask, type Config, onAndroid } from "$lib/api";
  import {
    app,
    chooseGpuDriver,
    chooseRenderer,
    guard,
    removalBlocked,
    toast,
  } from "$lib/app.svelte";
  import { gpu, readGpu } from "$lib/gpu.svelte";

  let { game, busy = false }: { game: string; busy?: boolean } = $props();

  type Pick = Config["gameRenderers"][string] | null;

  $effect(() => {
    void readGpu(true);
  });

  const platform = $derived(app.info?.platform);
  const shown = $derived(platform === "windows" || platform === "linux" || platform === "android");
  const picked = $derived<Pick>(app.config?.gameRenderers[game] ?? null);
  /** Packages load on Adreno's kernel driver only, and only Vulkan uses them. */
  const drivers = $derived(onAndroid && gpu.info?.device.gpu === "adreno" && picked !== "opengl");
  const openGl = onAndroid ? "OpenGL ES" : "OpenGL";
  let saving = $state(false);
  /** The game's own driver, else the one picked before per-game drivers, else the system's. */
  const driverId = $derived(app.config?.gameGpuDrivers[game] ?? gpu.info?.selected ?? "system");
  const driver = $derived(gpu.info?.drivers.find((d) => d.id === driverId) ?? null);
  const renderer = $derived(
    picked === "opengl" ? openGl : picked === "vulkan" ? "Vulkan" : "Auto renderer",
  );
  const text = $derived(drivers && driver ? `${renderer} · ${driver.name}` : renderer);
  const rendererItems = $derived<MenuItem[]>([
    {
      label: "Automatic",
      icon: "reset",
      checked: picked === null,
      heading: "Renderer",
      run: () => void pickRenderer(null),
    },
    {
      label: "Vulkan",
      icon: "image",
      checked: picked === "vulkan",
      run: () => void pickRenderer("vulkan"),
    },
    {
      label: `${openGl} (old graphics cards)`,
      icon: "image",
      checked: picked === "opengl",
      run: () => void pickRenderer("opengl"),
    },
  ]);
  const driverItems = $derived<MenuItem[]>([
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
  ]);

  const items = $derived(drivers ? [...rendererItems, ...driverItems] : rendererItems);

  /** Runs one save at a time and says when the game takes it. */
  async function save(change: () => Promise<boolean>) {
    saving = true;
    const saved = await change();

    saving = false;

    if (saved) {
      toast(app.game?.running ? "Used after the game restarts." : "Used from the next start.");
    }
  }

  async function pickRenderer(choice: Pick) {
    if (saving || choice === picked) return;
    await save(() => chooseRenderer(game, choice));
  }

  async function pickDriver(id: string) {
    if (saving || id === (driver?.id ?? "system")) return;
    await save(() => chooseGpuDriver(game, id));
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
