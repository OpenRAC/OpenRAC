<script lang="ts">
  import { untrack } from "svelte";
  import { cubicIn, cubicOut } from "svelte/easing";
  import { fade } from "svelte/transition";

  import BareBar from "$components/BareBar.svelte";
  import DeepLinkInstall from "$components/DeepLinkInstall.svelte";
  import GameRunning from "$components/GameRunning.svelte";
  import Header from "$components/Header.svelte";
  import InstallPlaceDialog from "$components/InstallPlaceDialog.svelte";
  import LaunchScreen from "$components/LaunchScreen.svelte";
  import ModSetReview from "$components/ModSetReview.svelte";
  import ModUpdateModal from "$components/ModUpdateModal.svelte";
  import PlayerAccount from "$components/PlayerAccount.svelte";
  import Snowfall from "$components/Snowfall.svelte";
  import Toasts from "$components/Toasts.svelte";
  import UpdateScreen from "$components/UpdateScreen.svelte";
  import WaveBackdrop from "$components/WaveBackdrop.svelte";
  import { account, nextAccountLink } from "$lib/account.svelte";
  import { accountWatch, recoveryNotice } from "$lib/accountWatch";
  import { api, errorText, onAndroid } from "$lib/api";
  import {
    app,
    openDevelop,
    openVersion,
    type Page,
    refresh,
    showLaunch,
    start,
    toast,
    updateDiscordPresence,
  } from "$lib/app.svelte";
  import { changeSet, receive, startDeepLinks } from "$lib/deepLink.svelte";
  import { startGameRequests } from "$lib/gameRequest";
  import { preloadArt } from "$lib/media";
  import { startAutoUpdates } from "$lib/modAutoUpdate.svelte";
  import { followCodeLinks } from "$lib/modCodes.svelte";
  import { modNav } from "$lib/modNav.svelte";
  import { lookForModUpdates } from "$lib/modUpdates.svelte";
  import { reduced, slide, slides } from "$lib/motion";
  import { applyPalette } from "$lib/palettes";
  import { shelfWave } from "$lib/shelfWave.svelte";
  import { applyAccent } from "$lib/themes";

  import Game from "./pages/Game.svelte";
  import Library from "./pages/Library.svelte";
  import Settings from "./pages/Settings.svelte";

  // Mods, Activity and Develop load the first time they are opened, so starting the launcher reads
  // only what the game page needs; they are fetched while the launcher idles after it starts, so
  // opening them later is instant. Opened before that, the page's slide waits for them.
  const once = <T,>(load: () => Promise<T>) => {
    let loaded: Promise<T> | null = null;

    return () => (loaded ??= load());
  };
  // Wait for the current question, including a mod or update dialog, to close.
  $effect(() => {
    if (
      !app.config ||
      !app.info ||
      app.info.platform === "ios" ||
      account.page ||
      changeSet.link ||
      (!account.waiting.length && !changeSet.queued)
    )
      return;

    const openNext = () => {
      if (document.querySelector('[role="dialog"], [role="alertdialog"], dialog[open]')) return;

      if (account.waiting.length) nextAccountLink();
      else if (changeSet.queued) {
        const link = changeSet.queued;

        changeSet.queued = null;
        receive(link);
      }
    };
    const observer = new MutationObserver(openNext);

    observer.observe(document.body, { subtree: true, childList: true });
    openNext();

    return () => {
      observer.disconnect();
    };
  });
  // The selected hub controls the watch. Saving an unrelated setting must not reset the timer.
  const accountHub = $derived(
    app.config && app.info && app.info.platform !== "ios"
      ? `${app.config.multiplayerServerHost}:${app.config.multiplayerServerPort}`
      : "",
  );
  $effect(() => {
    if (!accountHub) return;
    let live = true;

    void api
      .playerAccount({ action: "watch" })
      .then((v) => {
        if (live) account.view = v;
      })
      .catch(() => undefined);

    return () => {
      live = false;
    };
  });
  const queued = $derived(!!account.view?.queued);
  $effect(() => {
    if (!accountHub) return;

    return accountWatch(
      queued,
      (action) => api.playerAccount({ action }),
      (v) => {
        account.view = v;
      },
    );
  });
  const claimResult = $derived(account.view?.claimResult);
  $effect(() => {
    const message = claimResult;

    if (message)
      untrack(() => {
        toast(message);
      });
  });
  const recovery = $derived(recoveryNotice(account.view));
  $effect(() => {
    if (recovery)
      untrack(() => {
        toast(recovery, "error");
      });
  });
  const modsPage = once(() => import("./pages/Mods.svelte"));
  const tasksPage = once(() => import("./pages/Tasks.svelte"));
  const developPage = once(() => import("./pages/Develop.svelte"));
  const lazyPages: Partial<Record<Page, () => Promise<unknown>>> = {
    mods: modsPage,
    tasks: tasksPage,
    develop: developPage,
  };
  $effect(() => {
    const later = setTimeout(() => {
      void modsPage();
      void tasksPage();
      void developPage();
    }, 2000);

    return () => {
      clearTimeout(later);
    };
  });

  // A mod code's link: listened for once the library knows the games it can apply to.
  let linksFollowed = false;
  $effect(() => {
    if (linksFollowed || !app.library || !app.config?.setupComplete) return;
    linksFollowed = true;
    void followCodeLinks();
  });

  // Android: the Games tab's pictures ready before it is first shown (media.ts).
  preloadArt();

  $effect(() => {
    // The launcher's accent is the picked game's own (themes.ts), the colour easing from one to the
    // next (app.css). main.ts put the last one on; it stays until the settings say which game shows,
    // and that first one goes on at once too (a first start, or another game than the kept one).
    // On Android's Games tab the disc picked brings its game's colours only when they are on
    // (Settings, General); else the shelf stays in the launcher's own gold.
    const shelf = onAndroid && app.page === "library" && !(app.config?.gameColors ?? true);
    const game = shelf ? null : (app.version?.split("/")[0] ?? null);

    if (!app.config && !game) return;
    applyAccent(game, app.config?.gameColors ?? true);
    const root = document.documentElement;

    if ("starting" in root.dataset)
      requestAnimationFrame(() => requestAnimationFrame(() => delete root.dataset.starting));
  });

  $effect(() => {
    // The theme (Settings → General); main.ts put the last one on before the settings loaded.
    if (app.config) applyPalette(app.config.theme);
  });

  // The page shown. One page gives way to the next in a slide (motion.ts, app.css): the one leaving
  // fades away as the next comes in, in the order of the tabs (from the right for a tab further
  // along the bar; on Android from below for one further down the rail).
  const ORDER: Record<Page, number> = {
    library: 0,
    game: 1,
    mods: 2,
    tasks: 3,
    develop: 4,
    settings: 5,
  };
  let page = $state<Page>(app.page);
  $effect(() => {
    const next = app.page;

    if (next === page) return;
    // On a desktop the Games tab and a game's page are one tab: the game list opens the game in place.
    const sameTab = !onAndroid && Math.max(ORDER[next], ORDER[page]) <= ORDER.game;

    if (sameTab) page = next;
    else
      slide(
        () => {
          // Another tab pressed while this page's code was on its way: that tab's change is the one.
          if (app.page === next) page = next;
        },
        ORDER[next] >= ORDER[page] ? "forward" : "back",
        lazyPages[next]?.(),
      );
  });
  $effect(() => {
    if (slides) document.documentElement.dataset.motion = "slides";
  });

  // The update screen (UpdateScreen.svelte) takes the whole window: the page fades out under it, and
  // only the ground stays, with Games' wave in the launcher's own gold.
  const updating = $derived(app.showUpdateModal && !!app.update);
  $effect(() => {
    document.documentElement.toggleAttribute("data-updating", updating);
  });

  // Another page starts at its top, as it arrives (app.css: its sections rise in turn), and so does
  // a page inside it: a mod's own page (Enhanced graphics' Settings), Develop's tabs. Back from a
  // mod's page, the list is where it was left.
  let view = $state<HTMLElement | null>(null);
  const place = $derived(
    page === "mods"
      ? `mods:${modNav.mod ?? ""}`
      : page === "develop"
        ? `develop:${app.develop}`
        : page,
  );
  let shown: string | null = null;
  let listAt = 0;
  $effect.pre(() => {
    // Before the new page replaces the list: where the list stood.
    if (place !== shown && shown === "mods:") listAt = view?.scrollTop ?? 0;
  });
  $effect(() => {
    if (place === shown) return;
    const back = place === "mods:" && !!shown?.startsWith("mods:");

    shown = place;
    view?.scrollTo({ top: back ? listAt : 0 });
  });

  $effect(() => {
    // Sync Discord Rich Presence when page or game changes
    updateDiscordPresence(app.page, app.version);
  });

  $effect(() => {
    // ?page=tasks (and ?version=rac1/pal) open a page directly: handy for screenshots.
    // ?page=develop opens Develop on ?version, or on ?develop=checkout.
    const params = new URLSearchParams(location.search);
    const version = params.get("version");
    const page = params.get("page") as Page | null;

    // The game and the page now, before start() reads the settings (it keeps a game already
    // named). Set once the start was over, they undid a disc picked or a page opened meanwhile.
    if (version) app.version = version;
    if (page && page !== "develop") app.page = page;
    else if (version && !page) app.page = "game";

    void start()
      .then(() => {
        if (page === "develop") openDevelop(params.get("develop") ?? version ?? undefined);
        // ?update&modal=update: the update window open on the preview's update (mock.ts).
        if (params.get("modal") === "update") app.showUpdateModal = true;
        // The installed mods are looked at once a day, where they came from a link: what is found
        // is offered in one window and read by the Mods tab, so GitHub is not asked twice.
        if (app.config?.checkModUpdates) void lookForModUpdates().catch(() => undefined);
        // openrac:// links (the website's Install buttons): the start's own, then each one sent.
        void startDeepLinks().catch(() => undefined);
        // A shortcut's game that could not start: the page for it (gameRequest.ts).
        void startGameRequests(openVersion).catch(() => undefined);
        // Mods from the index kept current: now, then every 6 hours (lib/modAutoUpdate).
        stopAutoUpdates = startAutoUpdates();

        // ?launch: the version's start (Android's spinning disc), as Play shows it.
        if (params.has("launch") && version) {
          const game = app.library?.games.find((g) => g.id === version.split("/")[0]);

          if (game) showLaunch(game.id, game.title);
        }
      })
      .catch((e: unknown) => {
        // start() says what went wrong itself; this is the last word for anything else.
        app.startError = errorText(e);
      });
    // Pick up what changed outside the launcher (a build in a terminal, a new disc).
    const onFocus = () => void refresh();

    window.addEventListener("focus", onFocus);
    let stopAutoUpdates: () => void = () => undefined;

    return () => {
      stopAutoUpdates();
      window.removeEventListener("focus", onFocus);
    };
  });
</script>

{#if !app.config}
  <!-- Before the header: the launcher's title bar alone, so the window still moves and closes. -->
  <BareBar />
  <div class="loading">
    {#if app.startError}
      <p>The launcher could not start: {app.startError}</p>
      <button class="primary" onclick={() => void start()}>Try again</button>
    {:else}
      <span class="spinner"></span>
      {#if app.preparing}<p>
          Preparing OpenRAC's tools. This happens once after installing or updating.
        </p>{/if}
    {/if}
  </div>
{:else}
  <div class={["shell", { updating }]}>
    <!-- The update screen's dark, over the window's own ground and its light. -->
    {#if updating}
      <div
        class="dark-ground"
        aria-hidden="true"
        in:fade={{ duration: reduced ? 0 : 700, easing: cubicOut }}
        out:fade={{ duration: reduced ? 0 : 450, easing: cubicIn }}
      ></div>
    {/if}
    <!-- Behind the rail and the page: the wave of Android's Games (shelfWave.svelte.ts) and of the
         update screen, on every system. It fades in place as the tab changes, inside the window's own
         picture of the slide. One for both: opened over Games, the screen keeps the wave there is. -->
    {#if updating || (onAndroid && shelfWave.on)}
      <div
        class={["wave-ground", { "launcher-gold": updating }]}
        aria-hidden="true"
        style={shelfWave.glow && !updating ? `--glow: ${shelfWave.glow}` : undefined}
        in:fade={{ duration: reduced ? 0 : updating ? 900 : 450, easing: cubicOut }}
        out:fade={{ duration: reduced ? 0 : onAndroid ? 200 : 450, easing: cubicIn }}
      >
        <WaveBackdrop shift={shelfWave.shift} still={reduced} alone={updating || !onAndroid} />
      </div>
    {/if}
    <!-- The Christmas theme's snow, behind the pages and over the wave; none on the update screen (user decision). -->
    {#if app.config.christmasTheme && !updating}<Snowfall
        still={reduced}
        shift={shelfWave.shift}
      />{/if}
    <!-- The first run has the bar with only the name (Android's rail is only its tabs). -->
    {#if app.config.setupComplete}<Header shown={page} />{:else if !onAndroid}<Header setup />{/if}
    <main bind:this={view}>
      {#if !app.config.setupComplete}<Settings setup />
      {:else if page === "game"}<Game />
      {:else if page === "mods"}{#await modsPage() then loaded}<loaded.default />{/await}
      {:else if page === "tasks"}{#await tasksPage() then loaded}<loaded.default />{/await}
      {:else if page === "develop"}{#await developPage() then loaded}<loaded.default />{/await}
      {:else if page === "settings"}<Settings />
      {:else}<Library />
      {/if}
    </main>
  </div>
{/if}
<LaunchScreen />
<GameRunning />
<Toasts />
<UpdateScreen />
<ModUpdateModal />
<ModSetReview />
<DeepLinkInstall />
{#if account.page}{#key account.page}<PlayerAccount page={account.page} />{/key}{/if}
<InstallPlaceDialog />

<style>
  .loading {
    height: 100%;
    display: grid;
    place-items: center;
    place-content: center;
    gap: 16px;
    padding: 0 24px;
    text-align: center;
    color: var(--amber);
  }

  .loading p {
    margin: 0;
    color: var(--dim);
  }

  .shell {
    position: relative;
    /* The wave's and the snow's z-index: -1 stay above the window's ground. */
    isolation: isolate;
    height: 100%;
    display: flex;
    flex-direction: column;
  }

  .updating .wave-ground {
    --deep-light: 5%;
  }

  .dark-ground {
    position: absolute;
    inset: 0;
    z-index: -1;
    background: var(--update-ground);
  }

  /* Under everything in the shell, over the window's ground. On under the rail, frosted there
     (WaveBackdrop.svelte). */
  .wave-ground {
    position: absolute;
    inset: 0;
    z-index: -1;
    --frost: var(--nav-left);
    overflow: hidden;
    pointer-events: none;
    transition: --glow 900ms cubic-bezier(0.22, 1, 0.36, 1);
  }

  /* Under the update screen the page and the bar step back and fade out, and come back after it.
     Around the window's middle, so they move as one. */
  .shell > :global(:is(main, .site-header)) {
    transform-origin: 50% 50%;
    transition:
      opacity 0.45s cubic-bezier(0.4, 0, 0.2, 1),
      transform 0.7s cubic-bezier(0.22, 1, 0.36, 1);
  }

  .shell > :global(.site-header) {
    transform-origin: 50vw 50vh;
  }

  .shell.updating > :global(:is(main, .site-header, .haze)) {
    opacity: 0;
    visibility: hidden;
    transform: scale(0.965);
    transition:
      opacity 0.45s cubic-bezier(0.4, 0, 0.2, 1),
      transform 0.7s cubic-bezier(0.22, 1, 0.36, 1),
      visibility 0s 0.7s;
  }

  /* A desktop's header lies over the page (Header.svelte): the page starts at the window's top and
     scrolls under it, its first line kept below it. A tab with a list takes the room back for its
     two columns (SideFrame.svelte). */
  :global(html:not([data-platform="android"])) main {
    padding-top: var(--nav-top);
  }

  /* Its scroll bar starts under the header, clear of its buttons (Close in the corner). */
  :global(html:not([data-platform="android"])) main::-webkit-scrollbar-track {
    margin-top: var(--nav-top);
  }

  /* Android: the navigation rail beside the page, or its bar under it on a narrow window
     (Header.svelte). */
  :global(html[data-platform="android"]) .shell {
    flex-direction: row;
    /* Nothing beside the page scrolls the window: no strip of the background under the rail. */
    overflow: hidden;
  }

  @media (max-width: 599px) {
    :global(html[data-platform="android"]) .shell {
      flex-direction: column-reverse;
    }
  }

  /* The rail lies over the page's left edge (Header.svelte): the page's ground and Games' wave run
     under it, its first column kept beside it. */
  @media (min-width: 600px) {
    :global(html[data-platform="android"]) main {
      padding-left: var(--nav-left);
    }
  }

  /* A page scrolls down, never sideways: what is wider than the window is the page's to fit. */
  main {
    flex: 1;
    min-height: 0;
    min-width: 0;
    overflow: hidden auto;
  }
</style>
