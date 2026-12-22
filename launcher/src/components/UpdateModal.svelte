<script lang="ts">
  // A newer launcher: what it brings, then one button that downloads it, installs it and starts it
  // again, with the download explained as it goes (how much of how much, what it is doing). When
  // it stops, it says why, that the launcher is unchanged, and what to try. A copy that cannot
  // update itself (one from GitHub's page, the browser preview's ?download) is sent to the release.
  // On the other channel than the launcher's (Settings) it switches to that channel's build, also an
  // older one: a development build going back to the release. A release whose build for this
  // system failed is announced, with nothing to download until a fixed build or the next release.
  import { api, type AppInfo, onAndroid } from "$lib/api";
  import { app, saveConfig } from "$lib/app.svelte";
  import { size } from "$lib/format";
  import { modal } from "$lib/portal";
  import { channelName, installUpdate, putOffUpdate, versionLabel } from "$lib/updates";

  import Icon from "./Icon.svelte";

  let stage = $state<"idle" | "downloading" | "installing" | "ready" | "failed">("idle");
  let percent = $state(0);
  let done = $state(0);
  let total = $state(0);
  let error = $state<string | null>(null);
  // Android's installer takes over once the package is downloaded: the launcher waits on nothing.
  const busy = $derived(
    stage === "downloading" || stage === "installing" || (stage === "ready" && !onAndroid),
  );

  /** What the update is doing, in words. */
  const doing = $derived.by(() => {
    if (stage === "downloading") {
      return total > 0
        ? `Downloading: ${size(done)} of ${size(total)}`
        : `Downloading: ${size(done)}`;
    }

    if (stage === "installing") return "Installing…";

    if (stage === "ready") {
      return onAndroid
        ? "Confirm the update in Android's installer."
        : "Installed. The launcher starts again now.";
    }

    return "";
  });

  const SYSTEM_NAMES: Record<AppInfo["platform"], string> = {
    linux: "Linux",
    macos: "macOS",
    windows: "Windows",
    android: "Android",
    ios: "iOS",
  };
  const systemName = $derived(app.info ? SYSTEM_NAMES[app.info.platform] : "your system");

  /** A switch found by Settings' "Check now" before the channel was saved: saved now, or the
   *  switched launcher would be offered the other channel's build back at its next start. */
  async function keepChannel(): Promise<boolean> {
    const switchTo = app.update?.switchTo;

    if (!switchTo || !app.config || app.config.updateChannel === switchTo) return true;

    return saveConfig({ ...app.config, updateChannel: switchTo });
  }

  async function download(url: string) {
    if (await keepChannel()) void api.openUrl(url);
  }

  async function install() {
    if (busy) return;
    error = null;
    if (!(await keepChannel())) return;
    stage = "downloading";
    percent = 0;

    try {
      await installUpdate((p) => {
        stage = p.stage;
        percent = p.percent;
        done = p.downloadedBytes;
        total = p.totalBytes;
      });
    } catch (e) {
      stage = "failed";
      error = e instanceof Error ? e.message : String(e);
    }
  }

  /** "Later": the window does not open by itself again for this version for a while (updates.ts). */
  function close() {
    if (busy) return;
    if (app.update) putOffUpdate(app.update.version);
    app.showUpdateModal = false;
  }

  function onkeydown(e: KeyboardEvent) {
    if (e.key === "Escape") close();
  }
</script>

<svelte:window {onkeydown} />

{#if app.showUpdateModal && app.update}
  {const update = $derived(app.update)}
  <div class="overlay" role="presentation" {@attach modal}>
    <button class="backdrop" onclick={close} tabindex="-1" aria-label="Close"></button>
    <div
      class="modal rise"
      role="dialog"
      aria-modal="true"
      aria-labelledby="update-title"
      tabindex="-1"
    >
      <div class="header">
        <div class="title-row">
          <Icon name="refresh" size={20} />
          <h2 id="update-title">
            {update.missingBuild
              ? "A new launcher is on its way"
              : update.switchTo
                ? `Switch to the ${channelName(update.switchTo)} launcher`
                : "A new launcher is ready"}
          </h2>
        </div>
        {#if !busy}
          <button class="close-btn" onclick={close} aria-label="Close">
            <Icon name="x" size={16} />
          </button>
        {/if}
      </div>

      <div class="body">
        <div class="version-banner">
          <span class="from">{app.info?.version ?? "this version"}</span>
          <span class="arrow" aria-hidden="true">→</span>
          <span class="tag">{versionLabel(update.version, update.commit)}</span>
          {#if update.publishedAt}
            <span class="date">released {new Date(update.publishedAt).toLocaleDateString()}</span>
          {/if}
        </div>

        {#if update.body}
          <div class="notes-box">
            <h3>What's new</h3>
            <pre class="notes">{update.body}</pre>
          </div>
        {/if}

        {#if update.missingBuild}
          <div class="notice" role="status">
            <Icon name="info" size={16} />
            <span>
              Version {versionLabel(update.version, update.commit)} is not available for {systemName}
              yet, because its build did not complete. Nothing is wrong on your side and this launcher
              keeps working as it is. The update will be offered here as soon as a fixed build or the
              next release is out.
            </span>
          </div>
        {:else}
          <p class="kept">Your games, saves, mods and settings are kept.</p>
        {/if}

        {#if busy}
          <div class="progress-section" aria-live="polite">
            <div
              class="progress-bar-bg"
              role="progressbar"
              aria-label="Update"
              aria-valuenow={stage === "downloading" ? percent : 100}
            >
              <div
                class={["progress-fill", { indeterminate: stage === "downloading" && total === 0 }]}
                style:width={`${stage === "downloading" ? percent : 100}%`}
              ></div>
            </div>
            <div class="status-row">
              <span class="status-msg">{doing}</span>
              {#if stage === "downloading" && total > 0}<span class="percent-msg">
                  {percent} %
                </span>{/if}
            </div>
          </div>
        {/if}

        {#if stage === "failed"}
          <div class="error-msg" role="alert">
            <Icon name="warn" size={16} />
            <span>
              The update stopped: {error}. Your launcher is unchanged; try again, or download it
              from GitHub.
            </span>
          </div>
        {/if}
      </div>

      <div class="actions">
        {#if update.missingBuild}
          <button class="btn-primary" onclick={close}>OK</button>
        {:else if busy}
          <span class="installing-hint">Leave the launcher open until it starts again.</span>
        {:else}
          {#if !update.canInstallDirectly && update.switchTo && onAndroid}
            <!-- Android installs no older version over a newer one (updates.ts, checkForUpdate). -->
            <span class="installing-hint grow">
              Android cannot install an older version over this one: download it from GitHub,
              uninstall this launcher (keep its data when Android asks), then install the download.
            </span>
          {:else if !update.canInstallDirectly}
            <span class="installing-hint grow">
              This copy cannot update itself: get the new one from GitHub.
            </span>
          {/if}
          <button class="btn-cancel" onclick={close}>Later</button>
          {#if stage === "failed" || !update.canInstallDirectly}
            <button
              class={update.canInstallDirectly ? "btn-cancel" : "btn-primary"}
              onclick={() => void download(update.url)}
            >
              Download from GitHub
            </button>
          {/if}
          {#if update.canInstallDirectly}
            <button
              class={["btn-primary", { invite: stage === "idle" }]}
              onclick={() => void install()}
            >
              {stage === "failed"
                ? "Try again"
                : `${update.switchTo ? "Switch" : "Update"}${onAndroid ? "" : " and restart"}`}
            </button>
          {/if}
        {/if}
      </div>
    </div>
  </div>
{/if}

<style>
  .overlay {
    position: fixed;
    inset: 0;
    z-index: 100;
    display: flex;
    align-items: center;
    justify-content: center;
    padding: 24px;
  }

  @media (max-height: 500px) {
    .overlay {
      padding: 12px 24px;
    }
  }

  .backdrop {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    border: none;
    border-radius: 0;
    padding: 0;
    background: color-mix(in srgb, var(--ink-deep) 75%, transparent);
    backdrop-filter: blur(4px);
    cursor: default;
    animation: dim 0.2s ease-out both;
  }

  @keyframes dim {
    from {
      opacity: 0;
    }
  }

  .modal {
    position: relative;
    z-index: 1;
    width: 100%;
    max-width: 560px;
    /* Never taller than the window (a phone held sideways): the body scrolls, the title and
       the buttons stay. */
    max-height: 100%;
    background: var(--card);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
    border-radius: var(--radius);
    box-shadow: var(--shadow);
    display: flex;
    flex-direction: column;
    overflow: hidden;
  }

  .header {
    flex: none;
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding: 18px 24px;
    border-bottom: 1px solid var(--line);
    background: var(--card-hi);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
  }

  .title-row {
    display: flex;
    align-items: center;
    gap: 10px;
    color: var(--amber);
  }

  .title-row h2 {
    margin: 0;
    font-size: 1.125rem;
    font-family: var(--font-head);
    font-weight: 600;
    color: var(--text);
  }

  .close-btn {
    background: transparent;
    box-shadow: none;
    border: none;
    color: var(--dim);
    font-size: 1.125rem;
    cursor: pointer;
    padding: 4px 8px;
    border-radius: 4px;
    transition:
      color 0.15s,
      background 0.15s;
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .close-btn:hover {
      color: var(--text);
      background: var(--line);
    }
  }

  .body {
    padding: 20px 24px;
    display: flex;
    flex-direction: column;
    gap: 16px;
    max-height: 400px;
    min-height: 0;
    overflow-y: auto;
  }

  .version-banner {
    display: flex;
    align-items: center;
    gap: 12px;
  }

  .version-banner .tag {
    font-family: var(--font-mono);
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--amber);
    background: color-mix(in srgb, var(--amber) 12%, transparent);
    padding: 3px 10px;
    border-radius: 6px;
  }

  .version-banner .date {
    font-size: 0.8125rem;
    color: var(--dim);
  }

  .version-banner .from {
    font-family: var(--font-mono);
    font-size: 0.875rem;
    color: var(--soft);
  }

  .version-banner .arrow {
    color: var(--dim);
  }

  .kept {
    margin: 0;
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .grow {
    flex: 1;
  }

  .notes-box {
    display: flex;
    flex-direction: column;
    gap: 6px;
  }

  .notes-box h3 {
    margin: 0;
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--text);
  }

  .modal:focus {
    outline: none;
  }

  .notes {
    margin: 0;
    padding: 12px;
    background: var(--ink-deep);
    border-radius: var(--radius-sm);
    font-family: var(--font-sans);
    font-size: 0.8125rem;
    line-height: 1.5;
    color: var(--body);
    white-space: pre-wrap;
    max-height: 180px;
    overflow-y: auto;
  }

  .progress-section {
    display: flex;
    flex-direction: column;
    gap: 8px;
    margin-top: 8px;
  }

  .progress-bar-bg {
    width: 100%;
    height: 8px;
    background: var(--ink-deep);
    border-radius: 4px;
    overflow: hidden;
  }

  .progress-fill {
    height: 100%;
    background: linear-gradient(90deg, var(--bar-top), var(--amber));
    border-radius: 4px;
    transition: width 0.2s ease-out;
  }

  .progress-fill.indeterminate {
    width: 40%;
    animation: indeterminate-slide 1.4s ease-in-out infinite alternate;
  }

  /* From the start of the track to its end (60% of it, 150% of the 40% bar), moved with a
     transform so the page is not laid out again each frame. */
  @keyframes indeterminate-slide {
    from {
      transform: translateX(0);
    }
    to {
      transform: translateX(150%);
    }
  }

  .status-row {
    display: flex;
    justify-content: space-between;
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .percent-msg {
    font-family: var(--font-mono);
    color: var(--amber);
    font-weight: 600;
  }

  .notice {
    display: flex;
    align-items: flex-start;
    gap: 8px;
    padding: 10px 14px;
    background: color-mix(in srgb, var(--amber) 10%, transparent);
    border-radius: var(--radius-sm);
    color: var(--soft);
    font-size: 0.8125rem;
    line-height: 1.45;
  }

  .notice :global(svg) {
    flex: none;
    margin-top: 1px;
    color: var(--amber);
  }

  .error-msg {
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 10px 14px;
    background: color-mix(in srgb, var(--err) 12%, transparent);
    border-radius: var(--radius-sm);
    color: var(--err);
    font-size: 0.8125rem;
  }

  .actions {
    flex: none;
    display: flex;
    align-items: center;
    justify-content: flex-end;
    gap: 12px;
    padding: 16px 24px;
    border-top: 1px solid var(--line);
    background: var(--card-hi);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
  }

  .btn-cancel {
    background: transparent;
    box-shadow: none;
    color: var(--soft);
    padding: 8px 18px;
    border-radius: var(--radius-sm);
    font-size: 0.875rem;
    cursor: pointer;
    transition:
      background 0.15s,
      color 0.15s;
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .btn-cancel:hover {
      background: var(--line);
      color: var(--text);
    }
  }

  .btn-primary {
    background: var(--amber);
    border: none;
    color: var(--bar-ink-deep);
    font-weight: 600;
    font-size: 0.875rem;
    padding: 8px 20px;
    border-radius: var(--radius-sm);
    cursor: pointer;
    box-shadow: 0 4px 12px rgba(229, 160, 19, 0.25);
    transition:
      transform 0.1s,
      background-color 0.15s;
  }

  @media (hover: hover) {
    /* Gold like every main button (app.css), or the shared hover's dark control fill wins. */
    :global(html:where(:not([data-input="pad"]))) .btn-primary:hover {
      background-color: var(--gold);
    }
  }

  .btn-primary:active {
    transform: translateY(1px);
  }

  .installing-hint {
    font-size: 0.8125rem;
    color: var(--dim);
    margin-right: auto;
  }

  /* Update, the way on: a glow that swells twice as the window opens, then rests. */
  .btn-primary.invite {
    animation: invite 1.4s var(--ease) 0.5s 2;
  }

  @keyframes invite {
    50% {
      box-shadow: 0 0 0 7px color-mix(in srgb, var(--amber) 30%, transparent);
    }
  }

  @media (prefers-reduced-motion: reduce) {
    .btn-primary.invite {
      animation: none;
    }
  }
</style>
