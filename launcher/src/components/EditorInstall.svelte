<script lang="ts">
  // The Level editor tab's OpenRAC Editor section, under Your levels (EditorFlow): which editor is
  // there (a download, a Mac app or a folder the player picked; core/src/editor_install.rs), a newer
  // one, and download, choose or remove. The level projects are never touched here.
  import { onMount } from "svelte";

  import { api } from "$lib/api";
  import {
    app,
    chooseEditor,
    forgetEditor,
    guardShown,
    installEditor,
    readEditor,
    removeEditor,
  } from "$lib/app.svelte";

  import Icon from "./Icon.svelte";
  import Menu, { type MenuItem } from "./Menu.svelte";

  let newest = $state<string | null>(null);
  let looking = $state(false);
  let lookFailed = $state(false);

  const installed = $derived(app.editor?.version ?? null);
  // An app the player installed, or a folder they picked: the launcher neither downloads into it
  // nor removes it.
  const own = $derived(!!app.editor?.installedApp || !!app.editor?.chosen);
  const newer = $derived(!!newest && !!installed && newest !== installed && installed !== "dev");

  async function look() {
    looking = true;
    lookFailed = false;

    try {
      newest = await api.editorNewest();
    } catch {
      lookFailed = true;
    } finally {
      looking = false;
    }
  }

  onMount(() => {
    void readEditor();
  });

  /** What is needed less often: under the dots. */
  const items = $derived<MenuItem[]>([
    ...(installed
      ? [{ label: "Check for updates", icon: "refresh" as const, run: () => void look() }]
      : []),
    ...(installed && !own && !newer
      ? [
          {
            label: "Download again",
            icon: "download" as const,
            run: () => void installEditor(),
          },
        ]
      : []),
    app.editor?.chosen
      ? { label: "Stop using this folder", icon: "x" as const, run: () => void forgetEditor() }
      : { label: "Use one I have…", icon: "folder" as const, run: () => void chooseEditor() },
    ...(app.editor
      ? [
          {
            label: "Releases",
            icon: "external" as const,
            run: () => void guardShown(api.openUrl(app.editor?.repository ?? "")),
          },
        ]
      : []),
    ...(installed && !own
      ? [
          {
            label: "Remove",
            icon: "trash" as const,
            danger: true,
            run: () => void removeEditor(),
          },
        ]
      : []),
  ]);
</script>

<section class="program" aria-labelledby="editor-install-title">
  <div class="setting">
    <span class="text">
      <strong id="editor-install-title">OpenRAC Editor</strong>
      <small class="status">
        {#if installed}
          {#if app.editor?.chosen}{installed}, from
            <span class="mono">
              {app.editor.folder}
            </span>{:else if app.editor?.installedApp}{installed}, installed{:else}{installed},
            downloaded{/if}
        {:else}
          Not downloaded
        {/if}
        {#if looking}· Looking…{:else if newer}· {newest} is out{:else if newest && installed}· Up
          to date{:else if lookFailed}· Could not check{/if}
        {#if app.editor?.problem}<span class="warn">· {app.editor.problem}</span>{/if}
      </small>
    </span>
    {#if !own && (!installed || newer)}
      <button
        class="small primary"
        disabled={app.editorDownloading}
        onclick={() => void installEditor()}
      >
        {#if app.editorDownloading}<span class="spinner"></span>Downloading…{:else}<Icon
            name="download"
            size={14}
          />{newer ? `Update to ${newest}` : "Download"}{/if}
      </button>
    {/if}
    <Menu label="OpenRAC Editor: more" {items} />
  </div>
</section>

<style>
  /* As Your levels above it: a line over it. */
  .program {
    border-top: 1px solid var(--line);
    padding-top: 4px;
  }

  .status {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .warn {
    color: var(--warn);
  }
</style>
