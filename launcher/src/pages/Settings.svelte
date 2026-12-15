<script lang="ts">
  // Settings in tabs, the same on desktop and Android: General, Games (where they are and how
  // they draw), Controls, Files, Updates, Advanced. Edits stay local until saved; the bar that
  // saves them stays in view at the bottom of the window. With `setup`,
  // the first-run screen: one question (the games folder), and what was found by itself, folded.
  import AddToSteam from "$components/AddToSteam.svelte";
  import ControlsBlock from "$components/ControlsBlock.svelte";
  import FilesBlock from "$components/FilesBlock.svelte";
  import GpuDrivers from "$components/GpuDrivers.svelte";
  import Icon from "$components/Icon.svelte";
  import KeyboardMousePage from "$components/KeyboardMousePage.svelte";
  import Logo from "$components/Logo.svelte";
  import MultiplayerServer from "$components/MultiplayerServer.svelte";
  import PathField from "$components/PathField.svelte";
  import {
    api,
    type Check,
    type Config,
    type Detected,
    errorText,
    onAndroid,
    relaunchApp,
    updateBranchOf,
    type UpdateChannel,
    updateChannelOf,
    updateSourceOf,
  } from "$lib/api";
  import {
    app,
    hdrOffForOpenGl,
    lookForUpdate,
    saveConfig,
    type SettingsTab,
    settingsView,
    toast,
  } from "$lib/app.svelte";
  import { supports } from "$lib/capabilities";
  import { DISCORD_URL, PYTHON_URL, REPO_URL, SITE_URL } from "$lib/links";
  import { SETTINGS_TEXT } from "$lib/modsText";
  import { nameProblem } from "$lib/multiplayerName";
  import { serverProblem } from "$lib/multiplayerServer";
  import { applyPalette, PALETTES } from "$lib/palettes";
  import { tablist } from "$lib/tabs";
  import { applyAccent } from "$lib/themes";
  import { applyTitleBar } from "$lib/titleBar.svelte";
  import { channelName, devBranches, versionLabel } from "$lib/updates";

  let { setup = false }: { setup?: boolean } = $props();

  /** Controls' Keyboard and mouse page, open for this version's key; null: Settings itself. */
  let keyboardPage = $state<string | null>(null);

  const TABS: {
    id: SettingsTab;
    label: string;
    icon: "gear" | "disc" | "bolt" | "folder" | "download" | "terminal";
  }[] = [
    { id: "general", label: "General", icon: "gear" },
    { id: "games", label: "Games", icon: "disc" },
    { id: "controls", label: "Controls", icon: "bolt" },
    { id: "files", label: "Files", icon: "folder" },
    { id: "updates", label: "Updates", icon: "download" },
    { id: "advanced", label: "Advanced", icon: "terminal" },
  ];
  // ?tab=files (or another tab's id) opens that tab at start: handy for screenshots, as ?page= is.
  const askedTab =
    typeof location === "undefined" ? null : new URLSearchParams(location.search).get("tab");
  if (TABS.some((t) => t.id === askedTab)) settingsView.tab = askedTab as SettingsTab;
  const tab = $derived(settingsView.tab);

  /** The saved settings; this page only shows once they are loaded. */
  function saved(): Config {
    if (!app.config) throw new Error("settings not loaded");

    return { ...app.config };
  }

  /** What this page edits. The rest of the config (the last game opened, the crash reports seen)
   *  changes elsewhere while the page is open, so it is neither compared nor saved from here. */
  const EDITED = [
    "root",
    "python",
    "docker",
    "discsDir",
    "installDir",
    "saveDir",
    "theme",
    "gameColors",
    "christmasTheme",
    "discordRpc",
    "checkUpdates",
    "updateChannel",
    "updateBranch",
    "detailedGameLog",
    "renderer",
    "safeRendering",
    "titleBar",
    "saveEditorAdvanced",
    "developer",
    "incrementalBuilds",
    "discordClientId",
    "multiplayerName",
    "multiplayerServerHost",
    "multiplayerServerPort",
    "checkModUpdates",
    "autoUpdateMods",
    "cleanupUnusedDeps",
  ] as const satisfies (keyof Config)[];
  type Edited = Pick<Config, (typeof EDITED)[number]>;

  function edited(config: Config): Edited {
    return Object.fromEntries(EDITED.map((k) => [k, config[k]])) as Edited;
  }

  // Edits stay local until saved.
  let draft = $state<Config>(saved());
  let found = $state<Detected | null>(null);
  let saving = $state(false);
  /** "Check now": what the last look for a new launcher found. */
  let looked = $state<"idle" | "looking" | "found" | "none" | "failed">("idle");
  let lookError = $state("");

  /** The OpenRAC folder is the first thing on the first run; after it, a player sees it only while
   *  it is missing (an installed launcher carries its own copy), and a contributor in Developer. */
  const rootHere = $derived(!app.info?.standalone && !draft.root);
  /** The game's Vulkan renderer, on the desktops (on macOS through the MoltenVK its bundle carries);
   *  Android chooses its own in Graphics (GpuDrivers). */
  const desktopRenderer = $derived(
    app.info?.platform === "windows" ||
      app.info?.platform === "linux" ||
      app.info?.platform === "macos",
  );
  const isIos = $derived(app.info?.platform === "ios");
  const rendererLabel = $derived(app.info?.platform === "macos" ? "Metal" : "Vulkan");

  /** The update channel as this page has it, saved or not. */
  const channel = $derived<UpdateChannel>(app.info ? updateChannelOf(app.info, draft) : "stable");
  /** Where the launcher looks for updates as this page has it: the channel, and a fork's branch. */
  const source = $derived(app.info ? updateSourceOf(app.info, draft) : null);
  /** The branch the development builds come from, as the release's tag names it. */
  const devBranch = $derived(source?.channel?.replace(/^launcher-dev-/, "") ?? "master");
  /** The branch the fork's development builds follow when none is named: the one it was built from. */
  const builtBranch = $derived(
    app.info?.updateChannels.dev.channel?.replace(/^launcher-dev-/, "") ?? "master",
  );
  /** A fork's branches with development builds, offered beside the field (asked once, when it shows). */
  let branches = $state<string[]>([]);
  $effect(() => {
    const dev = app.info?.updateChannels.dev;

    if (channel === "dev" && dev?.fork && !branches.length)
      void devBranches(dev).then((b) => (branches = b));
  });

  async function checkNow() {
    looked = "looking";

    try {
      // The channel and branch chosen here, before they are saved too.
      looked = (await lookForUpdate(draft)) ? "found" : "none";
    } catch (e) {
      lookError = errorText(e);
      looked = "failed";
    }
  }

  /** First run (shown only when the OpenRAC folder or Python was not found: firstRun in
   *  app.svelte.ts): what was not found is asked for beside the games folder, and stays there once
   *  chosen, so the field does not move away under the pointer. */
  let askRoot = $state(false);
  let askPython = $state(false);
  /** First run: what "Found for you" holds, in a line, so it can stay folded. */
  const foundSummary = $derived.by(() => {
    if (!found) return "Looking…";
    const names = [
      !askRoot && draft.root && "OpenRAC",
      !app.info?.standalone && !askPython && draft.python && "Python",
    ].filter(Boolean);

    return names.length
      ? `${names.join(", ")}. Change them here if they are wrong.`
      : "Nothing yet.";
  });

  $effect(() => {
    void api.detect().then((d) => {
      found = d;

      // First run: take what was found for anything not set yet.
      if (setup) {
        askRoot = !draft.root && !d.roots.length;
        askPython = !app.info?.standalone && !draft.python && !d.pythons.length;
        draft.root ??= d.roots[0]?.path ?? null;
        draft.python ??= d.pythons[0]?.path ?? null;
        draft.docker ??= d.dockers[0]?.path ?? null;
      }
    });
  });

  /** Android saves by itself, so a change still waiting when the page is left is saved then. */
  const kept = () => onAndroid && !setup && (saving || (changed && !formError));

  // A theme picked shows at once; left unsaved, the saved one comes back with the page's end.
  $effect(() => {
    applyPalette(draft.theme);

    return () => {
      if (!kept()) applyPalette(app.config?.theme);
    };
  });

  // Game colours too, on the game picked.
  $effect(() => {
    const game = app.version?.split("/")[0] ?? null;

    applyAccent(game, draft.gameColors);

    return () => {
      if (!kept()) applyAccent(game, app.config?.gameColors ?? true);
    };
  });

  const changed = $derived(
    !!app.config && JSON.stringify(edited(draft)) !== JSON.stringify(edited(app.config)),
  );
  /** What is wrong with the multiplayer name typed, if anything: nothing is saved until it is right. */
  const nameError = $derived(nameProblem(draft.multiplayerName));
  /** The multiplayer server likewise (MultiplayerServer says what is wrong). iOS plays with no
   *  online play, so it has no server to name. */
  const serverError = $derived(
    isIos ? null : serverProblem(draft.multiplayerServerHost, draft.multiplayerServerPort),
  );
  /** A Discord application ID is a number of 17 to 20 digits (empty: OpenRAC's own); another one
   *  would show nothing in Discord, and say nothing. */
  const discordIdError = $derived(
    /^(\d{17,20})?$/.test(draft.discordClientId?.trim() ?? "")
      ? null
      : "An application ID is a number of 17 to 20 digits.",
  );
  /** Anything typed that cannot be saved yet. */
  const formError = $derived(nameError ?? serverError ?? discordIdError);
  /** The Multiplayer name shows only while a mod that uses it (the multiplayer mod) is on in one
   *  of the games; hidden, it keeps its value. */
  let nameUsed = $state(false);
  $effect(() => {
    const games = [
      ...new Set(app.library?.games.flatMap((g) => g.versions.map((v) => v.game)) ?? []),
    ];

    if (setup || !games.length) return;
    void api.playerNameUsed(games).then(
      (used) => (nameUsed = used),
      () => (nameUsed = false),
    );
  });

  /** Android saves a change by itself, a moment after it is made (a field being typed in is
   *  saved once the typing stops), with no bar to press: a switch flipped is a setting changed.
   *  A change that could not be written is not tried again until it changes again. */
  let unwritten = $state<string | null>(null);
  $effect(() => {
    if (!onAndroid || setup || !changed || saving || formError) return;
    const now = JSON.stringify(edited(draft));

    if (now === unwritten) return;
    const timer = setTimeout(() => {
      void save(false).then(() => {
        const written = !!app.config && JSON.stringify(edited(app.config)) === now;

        unwritten = written ? null : now;
      });
    }, 600);

    return () => {
      clearTimeout(timer);
    };
  });
  // Left before the moment passed (a theme picked, then another tab at once): saved now.
  $effect(() => () => {
    if (kept() && !saving) void save(false);
  });
  const tool = (t: "python" | "docker") => (path: string) => api.checkTool(t, path);
  const root = (path: string): Promise<Check> => api.checkRoot(path);
  /** A folder field's check (core detect.rs check_folder), then what it is used for. */
  const folderCheck =
    (mayBeMissing: boolean, says: (path: string) => string) =>
    async (path: string): Promise<Check> => {
      const found = await api.checkFolder(path, mayBeMissing);

      return found.ok ? { ...found, message: says(path) } : found;
    };
  /** The install folder only has to be a place to write; the extractor makes what it needs inside. */
  const installFolder = folderCheck(true, (path) => `Setups go in ${path}/active/<game>/data`);
  /** The games folder is looked through when it is saved; what it holds shows on the Games page. */
  const gamesFolder = folderCheck(false, (path) => `Disc images (.iso) are looked for in ${path}`);
  /** The save folder only has to be a place to write; the games make a folder per disc in it. */
  const saveFolder = folderCheck(true, (path) => `Saves are kept in ${path}/<disc serial>`);

  /** OpenGL picked: HDR goes off in the games too, as HDR would start them with Vulkan. */
  async function pickOpenGl() {
    draft.renderer = "opengl";
    const said = await hdrOffForOpenGl();

    if (said) toast(said);
  }

  async function save(finish: boolean) {
    saving = true;
    let customId: string | null = draft.discordClientId?.trim() ?? null;

    if (customId === "") customId = null;
    const before = app.info ? updateSourceOf(app.info, app.config).manifest : null;
    const barChanged = draft.titleBar !== saved().titleBar;
    let restart = draft.safeRendering !== saved().safeRendering;
    const written = await saveConfig({
      ...saved(),
      ...edited(draft),
      discordClientId: customId,
      updateBranch: updateBranchOf(draft),
      setupComplete: (app.config?.setupComplete ?? false) || finish,
    });

    if (!written) {
      // The settings were not written (the toast says why): what was typed stays, and the
      // first run does not leave for a page with nothing in it.
      saving = false;

      return;
    }

    draft = saved();

    // Another channel or branch: what was found on the last one is not what this one offers.
    if (app.info && before !== updateSourceOf(app.info, app.config).manifest) {
      app.update = null;
      looked = "idle";
      if (app.config?.checkUpdates) lookForUpdate().catch(() => undefined);
    }

    saving = false;
    // Windows and Linux change the title bar at once; macOS sets it up as the window opens.
    if (barChanged && (await applyTitleBar().catch(() => false))) restart = true;
    // The window's renderer is set before it opens.
    if (restart) await relaunchApp();
    if (finish) app.page = "library";
  }
</script>

<div class="page">
  {#if setup}
    <section class="welcome rise">
      <Logo mark height={72} label="" />
      <div>
        <h1>Welcome to OpenRAC</h1>
        <p class="muted">Play the Ratchet &amp; Clank games natively, with your own discs.</p>
      </div>
    </section>

    <!-- One question; what the launcher found by itself waits under "Found for you". -->
    <section class="panel">
      {#if !onAndroid}
        <h2>Where are your PS2 disc images?</h2>
        <PathField
          label="Games folder"
          hint="The folder with your disc images (.iso). You can also choose it later, on the Games page."
          folder
          bind:value={draft.discsDir}
          check={gamesFolder}
        />
      {/if}
      {#if askRoot}
        <PathField
          label="OpenRAC folder"
          hint="Your copy of OpenRAC: the folder with games/ and tools/ in it. It was not found by itself."
          folder
          bind:value={draft.root}
          candidates={found?.roots}
          check={root}
        />
        {#if !draft.root}
          <p class="dim note">
            No copy yet? <button class="link" onclick={() => void api.openUrl(REPO_URL)}
              >Get OpenRAC</button
            >, then choose its folder here.
          </p>
        {/if}
      {/if}
      {#if askPython}
        <PathField
          label="Python"
          hint="Python 3.10 or newer: OpenRAC's tools run with it. It was not found by itself."
          bind:value={draft.python}
          check={tool("python")}
        />
        {#if !draft.python}
          <p class="dim note">
            No Python yet? <button class="link" onclick={() => void api.openUrl(PYTHON_URL)}
              >Get Python</button
            >, then choose it here.
          </p>
        {/if}
      {/if}
    </section>

    <section class="panel">
      <details class="more">
        <summary>
          <h2>Found for you</h2>
          <span class="dim note">{foundSummary}</span>
        </summary>
        {#if !askRoot}
          <PathField
            label="OpenRAC folder"
            hint="Your copy of OpenRAC: the folder with games/ and tools/ in it."
            folder
            bind:value={draft.root}
            candidates={found?.roots}
            check={root}
          />
        {/if}
        {#if !onAndroid}
          <PathField
            label="Install folder"
            hint="Where game setups go. A few GB per game."
            folder
            bind:value={draft.installDir}
            check={installFolder}
          />
        {/if}
        {#if !app.info?.standalone}
          {#if !askPython}
            <PathField
              label="Python"
              hint="Python 3.10 or newer: OpenRAC's tools run with it."
              bind:value={draft.python}
              candidates={found?.pythons}
              check={tool("python")}
            />
          {/if}
        {/if}
      </details>
    </section>

    <div class="row end start">
      {#if !draft.root && found}
        <p class="dim note" id="start-why">Choose your OpenRAC folder to start.</p>
      {/if}
      <button
        class="primary"
        disabled={saving || !draft.root}
        aria-describedby={!draft.root && found ? "start-why" : undefined}
        onclick={() => void save(true)}>{saving ? "Starting…" : "Start"}</button
      >
    </div>
  {:else if keyboardPage}
    <KeyboardMousePage version={keyboardPage} onback={() => (keyboardPage = null)} />
  {:else}
    <h1>Settings</h1>

    <div class="tabs" role="tablist" aria-label="Settings" use:tablist>
      {#each TABS as t (t.id)}
        <button
          role="tab"
          id={`settings-tab-${t.id}`}
          aria-controls="settings-panel"
          aria-selected={tab === t.id}
          tabindex={tab === t.id ? 0 : -1}
          class:on={tab === t.id}
          onclick={() => (settingsView.tab = t.id)}
          ><Icon name={t.icon} size={16} />{t.label}</button
        >
      {/each}
    </div>

    <div
      id="settings-panel"
      class="tabpanel"
      role="tabpanel"
      aria-labelledby={`settings-tab-${tab}`}
    >
      {#if tab === "games"}
        <!-- Android has no folders to choose: the app keeps its files in one place, which the Files app
         shows (FilesProvider.kt, Files below), and its picker copies discs there. -->
        {#if !onAndroid}
          <section class="panel">
            <h2>Your games</h2>
            {#if rootHere}
              <PathField
                label="OpenRAC folder"
                hint="Your copy of OpenRAC: the folder with games/ and tools/ in it."
                folder
                bind:value={draft.root}
                candidates={found?.roots}
                detail={draft.developer}
                check={root}
              />
              {#if !draft.root}
                <p class="dim note">
                  No copy yet? <button class="link" onclick={() => void api.openUrl(REPO_URL)}
                    >Get OpenRAC</button
                  >, then choose its folder here.
                </p>
              {/if}
            {/if}
            <PathField
              label="Games folder"
              hint="The folder with your PlayStation 2 disc images (.iso). OpenRAC finds its games in it."
              folder
              bind:value={draft.discsDir}
              detail={draft.developer}
              check={gamesFolder}
            />
            <PathField
              label="Install folder"
              hint="Where game setups go. A few GB per game."
              folder
              bind:value={draft.installDir}
              detail={draft.developer}
              check={installFolder}
            />
            <!-- The games' memory cards, in a folder the player can sync (Syncthing, a cloud drive). The
             saves already made are copied there when it is saved (save_config); Play gives the
             game --cards. Empty: the default, beside the games' settings. -->
            <PathField
              label="Save folder"
              hint="Where your games keep their saves, for example a folder you sync between computers. Your saves are copied there when you save. Empty: the default."
              folder
              bind:value={draft.saveDir}
              detail
              check={saveFolder}
            />
          </section>
        {:else}
          <GpuDrivers />
        {/if}
        {#if desktopRenderer || isIos}
          <section class="panel">
            <h2>Graphics</h2>
            {#if desktopRenderer}
              <div class="setting">
                <span class="text">
                  <strong>Renderer</strong>
                  <small>
                    {draft.renderer === "vulkan"
                      ? `${rendererLabel} is the default. The game falls back to OpenGL if it cannot start.`
                      : "OpenGL 4.1. Picking it turns HDR off in the games: HDR needs Vulkan."}
                    From the game's next start: a running game keeps its renderer.
                  </small>
                </span>
                <div class="segmented" role="radiogroup" aria-label="Renderer">
                  <button
                    role="radio"
                    aria-checked={draft.renderer === "vulkan"}
                    onclick={() => (draft.renderer = "vulkan")}>{rendererLabel}</button
                  >
                  <button
                    role="radio"
                    aria-checked={draft.renderer === "opengl"}
                    onclick={() => void pickOpenGl()}>OpenGL</button
                  >
                </div>
              </div>
            {:else if isIos}
              <div class="setting">
                <span class="text">
                  <strong>Renderer</strong>
                </span>
                <span>Metal</span>
              </div>
            {/if}
          </section>
        {/if}
        <!-- A player is asked for Python only when none was found; contributors find it in Developer. -->
        {#if !app.info?.standalone && !onAndroid && !draft.developer && !app.config?.python}
          <section class="panel">
            <h2>Programs</h2>
            <PathField
              label="Python"
              hint="Python 3.10 or newer: OpenRAC's tools run with it."
              bind:value={draft.python}
              candidates={found?.pythons}
              detail={draft.developer}
              check={tool("python")}
            />
          </section>
        {/if}
      {:else if tab === "controls"}
        <ControlsBlock onkeyboard={(key) => (keyboardPage = key)} />
      {:else if tab === "files"}
        <FilesBlock />
      {:else if tab === "general"}
        <section class="panel">
          <h2>General</h2>
          <div class="setting theme">
            <span class="text">
              <strong id="theme-label">Theme</strong>
              <small
                >The colours of the launcher and of the game's menu. The accent is the game's.</small
              >
            </span>
            <div class="themes" role="radiogroup" aria-labelledby="theme-label" use:tablist>
              {#each PALETTES as p (p.id)}
                <button
                  role="radio"
                  aria-checked={draft.theme === p.id}
                  tabindex={draft.theme === p.id ? 0 : -1}
                  class:on={draft.theme === p.id}
                  onclick={() => (draft.theme = p.id)}
                  ><span
                    class="swatch"
                    style={`--s-ink: ${p.swatch[0]}; --s-panel: ${p.swatch[1]}; --s-text: ${p.swatch[2]}`}
                    aria-hidden="true"><i></i></span
                  >{p.name}</button
                >
              {/each}
            </div>
          </div>
          <!-- The window's title bar (titleBar.svelte.ts): the launcher's, drawn as the system
               draws its own, or the system's. -->
          {#if desktopRenderer}
            <div class="setting">
              <span class="text">
                <strong id="title-bar-label">Title bar</strong>
                <small
                  >{draft.titleBar === "system"
                    ? "The system's own title bar above the launcher."
                    : draft.titleBar === "custom"
                      ? "The window buttons sit in the launcher's top bar, as your system draws them."
                      : "The window buttons sit in the launcher's top bar on Windows, macOS and GNOME. Other Linux desktops keep their own."}
                  {#if app.info?.platform === "macos"}The launcher restarts.{/if}</small
                >
              </span>
              <div class="segmented" role="radiogroup" aria-labelledby="title-bar-label">
                <button
                  role="radio"
                  aria-checked={draft.titleBar === "auto"}
                  onclick={() => (draft.titleBar = "auto")}>Auto</button
                >
                <button
                  role="radio"
                  aria-checked={draft.titleBar === "custom"}
                  onclick={() => (draft.titleBar = "custom")}>OpenRAC</button
                >
                <button
                  role="radio"
                  aria-checked={draft.titleBar === "system"}
                  onclick={() => (draft.titleBar = "system")}>System</button
                >
              </div>
            </div>
          {/if}
          <label class="setting">
            <span class="text">
              <strong>Game colours</strong>
              <small
                >The bar, buttons and panels in each game's own colour instead of the gold, here and
                in the game's menu.</small
              >
            </span>
            <input type="checkbox" role="switch" class="switch" bind:checked={draft.gameColors} />
          </label>
          <label class="setting">
            <span class="text">
              <strong>Christmas mode</strong>
              <small
                >Gentle snow, gold lights and a Santa hat. The snow stands still when your system
                asks for less motion.</small
              >
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              bind:checked={draft.christmasTheme}
            />
          </label>
          <!-- Android has neither: its Games tab is a shelf of discs, and no Discord app on the
           device reads a desktop's rich presence. -->
          {#if !onAndroid}
            <AddToSteam />
            <label class="setting">
              <span class="text">
                <strong>Show in Discord</strong>
                <small>Your status says when you are playing.</small>
              </span>
              <input type="checkbox" role="switch" class="switch" bind:checked={draft.discordRpc} />
            </label>
          {/if}
          <!-- The name online mods show the other players; the game gets it as OPENRAC_PLAYER_NAME. -->
          {#if nameUsed}
            <div class="field">
              <label for="multiplayer-name">Multiplayer name</label>
              <input
                id="multiplayer-name"
                type="text"
                class="mono"
                autocomplete="off"
                spellcheck="false"
                maxlength="16"
                aria-invalid={!!nameError}
                aria-describedby="multiplayer-name-note"
                bind:value={draft.multiplayerName}
              />
              <p id="multiplayer-name-note" class="dim note">
                {nameError ??
                  "What other players see in online mods. 3 to 16 letters, digits and underscores."}
              </p>
            </div>
          {/if}
          <!-- Where every game's online play goes; the game gets it as OPENRAC_SERVER. -->
          {#if !isIos}
            <MultiplayerServer
              bind:host={draft.multiplayerServerHost}
              bind:port={draft.multiplayerServerPort}
            />
          {/if}
        </section>
      {:else if tab === "updates"}
        <section class="panel">
          <h2>Updates</h2>
          {#if !supports(app.info, "updates")}<p class="muted">
              This build receives updates through its distribution channel, such as the App Store.
            </p>{/if}
          <label class="setting">
            <span class="text">
              <strong>Look for updates at start</strong>
              <small>Nothing is installed without your click.</small>
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              disabled={!supports(app.info, "updates")}
              bind:checked={draft.checkUpdates}
            />
          </label>
          <label class="setting">
            <span class="text">
              <strong>Look for mod updates at start</strong>
              <small
                >Once a day, for the mods you added from a link. The Mods tab still looks when you
                ask.</small
              >
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              disabled={!supports(app.info, "updates")}
              bind:checked={draft.checkModUpdates}
            />
          </label>
          <label class="setting">
            <span class="text">
              <strong>{SETTINGS_TEXT.autoUpdate}</strong>
              <small>{SETTINGS_TEXT.autoUpdateLine}</small>
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              disabled={!supports(app.info, "updates")}
              bind:checked={draft.autoUpdateMods}
            />
          </label>
          <label class="setting">
            <span class="text">
              <strong>{SETTINGS_TEXT.cleanUp}</strong>
              <small>{SETTINGS_TEXT.cleanUpLine}</small>
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              bind:checked={draft.cleanupUnusedDeps}
            />
          </label>
          {#if app.info?.updateChannels && supports(app.info, "updates")}
            <div class="setting">
              <span class="text">
                <strong>Channel</strong>
                <small>
                  {#if channel === "dev"}
                    The newest build of <span class="mono">{devBranch}</span>, tried less.
                  {:else}
                    The released versions.
                  {/if}
                </small>
              </span>
              <div class="segmented" role="radiogroup" aria-label="Update channel">
                <button
                  role="radio"
                  aria-checked={channel === "stable"}
                  onclick={() => (draft.updateChannel = "stable")}>Stable</button
                >
                <button
                  role="radio"
                  aria-checked={channel === "dev"}
                  onclick={() => (draft.updateChannel = "dev")}>Development</button
                >
              </div>
            </div>
            <!-- A fork's launcher may follow any branch of the fork that CI builds (launcher.yml publishes
             each one's rolling launcher-dev-<branch> release); OpenRAC's own follows master. -->
            {#if channel === "dev" && app.info.updateChannels.dev.fork}
              <div class="field">
                <label for="update-branch">Branch</label>
                <input
                  id="update-branch"
                  type="text"
                  class="mono"
                  list="update-branches"
                  autocomplete="off"
                  spellcheck="false"
                  placeholder={`Empty: ${builtBranch}`}
                  bind:value={draft.updateBranch}
                />
                <datalist id="update-branches">
                  {#each branches as branch (branch)}<option value={branch}></option>{/each}
                </datalist>
                <p class="dim note">
                  Development builds of this branch of <span class="mono"
                    >{app.info.updateChannels.dev.repository}</span
                  >; only a build newer than yours installs.
                </p>
              </div>
            {/if}
          {/if}
          <p class="dim note status">
            <button
              class="link"
              disabled={looked === "looking" || !supports(app.info, "updates")}
              onclick={() => void checkNow()}>Check now</button
            >
            {#if looked === "looking"}· Looking…{:else if app.update?.missingBuild}· {versionLabel(
                app.update.version,
                app.update.commit,
              )}
              is out, but not yet for this system.
              <button class="link" onclick={() => (app.showUpdateModal = true)}>Details</button
              >{:else if app.update?.switchTo}· {channelName(app.update.switchTo)}
              {versionLabel(app.update.version, app.update.commit)} can replace this build.
              <button class="link" onclick={() => (app.showUpdateModal = true)}>Switch</button
              >{:else if looked === "found" || app.update}· {app.update
                ? versionLabel(app.update.version, app.update.commit)
                : "A new version"} is out.
              <button class="link" onclick={() => (app.showUpdateModal = true)}>Update</button
              >{:else if looked === "none"}· You have the latest ({versionLabel(
                app.info?.version ?? "",
                app.info?.commit,
              )}).{:else if looked === "failed"}· Could not check: {lookError}.{/if}
            {#if source && supports(app.info, "updates")}
              · <button class="link" onclick={() => void api.openUrl(source.page)}>Releases</button>
              {#if draft.developer}
                · <span class="mono"
                  >github.com/{source.repository} · {source.channel ?? "latest release"}</span
                >
              {/if}
            {/if}
          </p>
        </section>
      {:else}
        <section class="panel">
          <h2>Advanced</h2>
          <label class="setting">
            <span class="text">
              <strong>Detailed game logs</strong>
              <small
                >More detail in the game's log, for a bug report. Turn on when we ask you to. The
                logs are in Files.</small
              >
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              bind:checked={draft.detailedGameLog}
            />
          </label>
          {#if app.info?.platform === "linux"}
            <!-- The launcher's own window without WebKitGTK's accelerated compositing
               (core/src/webkit.rs); on by itself after a start that crashed. -->
            <label class="setting">
              <span class="text">
                <strong>Safe rendering</strong>
                <small
                  >For a launcher that crashes or stays blank. No page slides. The launcher
                  restarts.</small
                >
              </span>
              <input
                type="checkbox"
                role="switch"
                class="switch"
                bind:checked={draft.safeRendering}
              />
            </label>
          {/if}
          <label class="setting">
            <span class="text">
              <strong>Advanced save editing</strong>
              <small
                >Every field of a save, raw bytes too. Your memory card is backed up first.</small
              >
            </span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              bind:checked={draft.saveEditorAdvanced}
            />
          </label>
          <label class="setting">
            <span class="text">
              <strong>Developer tools</strong>
              <small
                >The Develop tab (builds, checks, decompilation, the console), disc serials and file
                names.</small
              >
            </span>
            <input type="checkbox" role="switch" class="switch" bind:checked={draft.developer} />
          </label>
          {#if draft.developer}
            <!-- What developer tools add: under the switch, set in from it. -->
            <div class="dev">
              <label class="setting">
                <span class="text">
                  <strong>Incremental builds (for developers)</strong>
                  <small
                    >After a change to OpenRAC, build only what changed instead of the game from
                    scratch. A build folder OpenRAC cannot vouch for (another OpenRAC version, no
                    build stamp) is still built from scratch. The Rebuild from scratch action stays.</small
                  >
                </span>
                <input
                  type="checkbox"
                  role="switch"
                  class="switch"
                  bind:checked={draft.incrementalBuilds}
                />
              </label>
              {#if !rootHere && !onAndroid}
                <PathField
                  label="OpenRAC folder"
                  hint="Your copy of OpenRAC: the folder with games/ and tools/ in it."
                  folder
                  bind:value={draft.root}
                  candidates={found?.roots}
                  detail={draft.developer}
                  check={root}
                />
              {/if}
              {#if !onAndroid}
                <PathField
                  label="Python"
                  hint="Python 3.10 or newer: OpenRAC's tools run with it."
                  bind:value={draft.python}
                  candidates={found?.pythons}
                  detail={draft.developer}
                  check={tool("python")}
                />
                <PathField
                  label="Docker"
                  hint="The build container of Ratchet & Clank (PAL) and Deadlocked runs in it, on Linux and macOS. Optional."
                  bind:value={draft.docker}
                  candidates={found?.dockers}
                  detail={draft.developer}
                  check={tool("docker")}
                />
              {/if}
              {#if app.info}
                <dl class="facts">
                  <dt>System</dt>
                  <dd>{app.info.platform}</dd>
                  {#if app.info.configFile}<dt>Settings file</dt>
                    <dd class="mono">{app.info.configFile}</dd>{/if}
                </dl>
              {/if}
            </div>
          {/if}
          {#if draft.developer && draft.discordRpc && !onAndroid}
            <div class="field">
              <label for="discord-client-id">Discord application ID</label>
              <input
                id="discord-client-id"
                type="text"
                class="mono"
                placeholder="Empty: OpenRAC's own"
                aria-invalid={!!discordIdError}
                bind:value={draft.discordClientId}
              />
              {#if discordIdError}<p class="err note" role="alert">{discordIdError}</p>{/if}
              <p class="dim note">
                To show your own name and art, create an app at
                <button
                  class="link"
                  onclick={() => void api.openUrl("https://discord.com/developers/applications")}
                >
                  discord.com/developers/applications
                </button>.
              </p>
            </div>
          {/if}
        </section>
      {/if}
    </div>

    <p class="dim about">
      OpenRAC Launcher {versionLabel(app.info?.version ?? "", app.info?.commit)}
      <!-- The header's links, which Android's navigation has no room for. -->
      {#if onAndroid}
        · <button class="link" onclick={() => void api.openUrl(SITE_URL)}>openrac.dev</button>
        · <button class="link" onclick={() => void api.openUrl(DISCORD_URL)}>Discord</button>
      {/if}
    </p>
  {/if}
</div>

{#if !setup && changed && !onAndroid}
  <div class="save-bar" role="status">
    <span class="grow">You have unsaved changes.</span>
    <button disabled={saving} onclick={() => (draft = saved())}>Discard</button>
    <button class="primary" disabled={saving || !!formError} onclick={() => void save(false)}
      >Save</button
    >
  </div>
{/if}

<style>
  /* The tabs: as Mods' tabs, each a button of its own with an icon. */
  .tabs {
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
  }

  .tabs button {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    border: 0;
    background: var(--control);
    padding: 8px 18px;
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--soft);
    transition:
      color var(--fast) var(--ease),
      background var(--fast) var(--ease);
  }

  .tabs button.on {
    background: var(--on-fill);
    color: var(--amber);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .tabs button:hover:not(.on) {
      background: var(--control-hi);
      color: var(--text);
    }
  }

  .tabs button:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .tabpanel {
    display: flex;
    flex-direction: column;
    gap: var(--page-gap, 18px);
  }

  .page {
    max-width: var(--page-max, 820px);
    margin: 0 auto;
    /* Room at the bottom for the bar that saves. */
    padding: var(--page-top, 28px) var(--page-x, 28px) calc(var(--page-bottom, 54px) + 56px);
    display: flex;
    flex-direction: column;
    gap: var(--page-gap, 18px);
  }

  .welcome {
    display: flex;
    gap: 20px;
    align-items: center;
    padding: 24px;
    border-radius: var(--radius);
    background:
      radial-gradient(
        80% 90% at 80% 0,
        color-mix(in srgb, var(--brand) 28%, transparent),
        transparent 70%
      ),
      var(--panel);
  }

  /* The logo's mark in the accent, beside the welcome that names it. */
  .welcome :global(.logo) {
    color: var(--amber);
  }

  .welcome h1 {
    font-size: 1.75rem;
    margin-bottom: 6px;
  }

  .panel {
    display: flex;
    flex-direction: column;
  }

  .panel h2 {
    margin-bottom: 4px;
  }

  .note {
    font-size: 0.8125rem;
  }

  /* The themes, each a small picture of its page (a panel and text on it) and its name: in a row
     under the setting's name, as five do not fit beside a line of text. */
  .setting.theme {
    flex-wrap: wrap;
    row-gap: 10px;
  }

  .setting.theme > .text {
    flex-basis: 100%;
  }

  .themes {
    display: flex;
    flex-wrap: wrap;
    gap: 8px;
  }

  .themes button {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    padding: 6px 12px 6px 6px;
    border-radius: var(--radius-sm);
    background: var(--control);
    color: var(--soft);
    font-size: 0.8125rem;
    font-weight: 600;
    transition:
      background var(--fast) var(--ease),
      color var(--fast) var(--ease);
  }

  .themes button.on {
    background: var(--on-fill);
    color: var(--amber);
  }

  .swatch {
    position: relative;
    width: 26px;
    height: 26px;
    border-radius: 50%;
    background: linear-gradient(135deg, var(--s-ink) 50%, var(--s-panel) 50%);
    box-shadow: inset 0 0 0 1px rgb(255 255 255 / 0.18);
  }

  .swatch i {
    position: absolute;
    inset: 9px;
    border-radius: 50%;
    background: var(--s-text);
  }

  /* "Check now", what it found and where it looks, under the update settings. */
  .status {
    padding-top: 10px;
    border-top: 1px solid var(--line);
  }

  .dev {
    display: flex;
    flex-direction: column;
    margin: 4px 0 6px;
    padding-left: 16px;
    border-left: 1px solid var(--line);
  }

  .facts {
    display: grid;
    grid-template-columns: max-content minmax(0, 1fr);
    gap: 4px 14px;
    margin: 12px 0 4px;
    font-size: 0.8125rem;
  }

  .facts dt {
    color: var(--dim);
  }

  .facts dd {
    margin: 0;
    overflow-wrap: anywhere;
  }

  details.more > summary h2 {
    margin: 0;
  }

  details.more[open] > summary {
    margin-bottom: 6px;
  }

  .field {
    display: flex;
    flex-direction: column;
    gap: 6px;
    padding: 12px 0 2px;
    border-top: 1px solid var(--line);
  }

  .field label {
    font-size: 0.8125rem;
    font-weight: 600;
  }

  .field input {
    max-width: 400px;
  }

  .link {
    border: 0;
    background: none;
    box-shadow: none;
    padding: 0;
    min-height: 0;
    color: var(--amber);
    font-size: 0.8125rem;
  }

  .end {
    justify-content: flex-end;
  }

  /* First run: why Start waits, beside it. */
  .start {
    align-items: center;
    gap: 14px;
  }

  .start p {
    margin: 0;
  }

  /* First run: what was found, in a line beside its heading. */
  details.more > summary .note {
    min-width: 0;
  }

  .about {
    font-size: 0.75rem;
  }

  /* Stays in view while there is something to save. */
  .save-bar {
    position: fixed;
    /* The middle of the page, beside or above Android's navigation (app.css). */
    left: calc(50% + var(--nav-left) / 2);
    bottom: calc(22px + var(--nav-bottom));
    transform: translateX(-50%);
    z-index: 25;
    width: min(764px, calc(100% - var(--nav-left) - 2 * var(--page-x, 28px)));
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 12px 14px 12px 20px;
    background: var(--card-hi);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
    border-radius: var(--radius-sm);
    box-shadow: var(--shadow);
    font-size: 0.875rem;
    animation: bar-in var(--medium) var(--ease) both;
  }

  @keyframes bar-in {
    from {
      opacity: 0;
      transform: translate(-50%, 24px);
    }
  }
</style>
