<script lang="ts">
  import { onMount, tick } from "svelte";
  import { SvelteMap, SvelteSet } from "svelte/reactivity";

  import { api, errorText } from "$lib/api";
  import {
    canAccept,
    type DiscoveryRequest,
    type DiscoveryView,
    PAGE_SIZE,
    type ServerRow,
  } from "$lib/serverList";

  let view = $state<DiscoveryView | null>(null);
  let expanded = $state(false);
  let busy = $state(false);
  let checking = $state(false);
  let error = $state("");
  let address = $state("");
  let domain = $state("");
  let name = $state("");
  let key = $state("");
  let url = $state("");
  let mirror = $state("");
  let page = $state(0);
  let review = $state<ServerRow | null>(null);
  const pages = $derived(Math.max(1, Math.ceil((view?.rows.length ?? 0) / PAGE_SIZE)));
  const rows = $derived(view?.rows.slice(page * PAGE_SIZE, (page + 1) * PAGE_SIZE) ?? []);
  const first = $derived(view?.cities.find((c) => c.slot === view?.selected));
  const visible = new SvelteSet<string>();
  const lastProbe = new SvelteMap<string, number>();
  let refreshAt = 0;
  let generation = 0;

  function observe(at: string) {
    return (node: HTMLElement) => {
      const observer = new IntersectionObserver(([entry]) => {
        if (entry?.isIntersecting) visible.add(at);
        else visible.delete(at);
      });

      observer.observe(node);

      return () => {
        observer.disconnect();
        visible.delete(at);
      };
    };
  }

  async function run(request: DiscoveryRequest) {
    if (busy) return;
    const probe = request.action === "probe";
    const current = ++generation;

    if (probe) checking = true;
    else busy = true;
    error = "";

    try {
      const reply = await api.serverList(request);

      if (generation !== current) return;
      view = reply;

      if (!probe) {
        review = null;
        if (["open", "refresh", "dns", "dropDns", "follow", "unfollow"].includes(request.action))
          lastProbe.clear();
        refreshAt = performance.now() + reply.refreshIn * 1000;
        if (request.action === "add") address = "";
        if (request.action === "accept")
          void api
            .playerSocial({ action: "recent", value: request.address })
            .catch(() => undefined);
        if (request.action === "dns") domain = "";
        if (request.action === "follow") name = key = url = mirror = "";
        if (["add", "dns", "lan"].includes(request.action)) page = 0;
      }

      page = Math.min(page, pages - 1);
      if (
        request.action === "lan" &&
        !view.rows.some((r) => r.origins.includes("Local network (mDNS)"))
      )
        error = "No local servers replied. You can still add an address.";
    } catch (e) {
      if (generation === current) error = errorText(e);
    } finally {
      if (probe) checking = false;
      else busy = false;
    }
  }

  // Visibility includes the scrolling Settings pane. Stop when reading a policy so a
  // last-second change cannot replace the text underneath the player's OK button.
  function poll() {
    if (!expanded || document.hidden || busy || checking || review || !view) return;
    const now = performance.now();

    if (now >= refreshAt) {
      refreshAt = now + 600_000;
      void run({ action: "open" });

      return;
    }

    const addresses = rows
      .map((row) => row.address)
      .filter((at) => visible.has(at) && now - (lastProbe.get(at) ?? -Infinity) >= 10_000);

    if (!addresses.length) return;
    for (const at of addresses) lastProbe.set(at, now);
    void run({ action: "probe", addresses });
  }

  onMount(() => {
    void run({ action: "state" });
    const timer = window.setInterval(poll, 500);

    return () => {
      window.clearInterval(timer);
    };
  });

  async function show(row: ServerRow) {
    review = review?.address === row.address ? null : row;
    await tick();
    if (review) document.getElementById("city-policy")?.focus();
  }

  function changePage(by: number) {
    review = null;
    page += by;
  }
</script>

<div class="setting">
  <span class="text">
    <strong>Up Your Arsenal servers</strong>
    <small>
      {first
        ? "First city · " + (first.name || first.address)
        : "Find servers and play without a hub."}
    </small>
  </span>
  <button
    disabled={busy && !expanded}
    aria-expanded={expanded}
    onclick={() => {
      expanded = !expanded;
      review = null;
      if (expanded) void run({ action: "open" });
    }}
  >
    {expanded ? "Close list" : "Browse servers"}
  </button>
</div>
{#if expanded}
  <section class="browser" aria-label="Up Your Arsenal servers">
    <div class="controls">
      <input
        type="text"
        class="mono"
        aria-label="Server address"
        autocomplete="off"
        autocapitalize="off"
        spellcheck="false"
        placeholder="Host or [IPv6]:port"
        maxlength="259"
        bind:value={address}
        onkeydown={(e) => {
          if (e.key === "Enter" && address.trim()) {
            e.preventDefault();
            void run({ action: "add", address });
          }
        }}
      />
      <button
        disabled={busy || !address.trim()}
        onclick={() => void run({ action: "add", address })}
      >
        Add address
      </button>
      <button disabled={busy} onclick={() => void run({ action: "lan" })}>Find on LAN</button>
      <button disabled={busy} onclick={() => void run({ action: "refresh" })}>Refresh</button>
    </div>
    {#if error}<p role="alert" class="problem">{error}</p>{/if}
    {#if busy}<p role="status">Updating servers…</p>{/if}
    {#if view}
      <div class="controls">
        <small>
          {first
            ? "Log in directly, then choose an approved city in the game."
            : "Using the saved hub. Choose a server to log in directly."}
        </small>
        {#if first}<button disabled={busy} onclick={() => void run({ action: "hub" })}>
            Use hub
          </button>{/if}
      </div>
      {#if view.warnings.length}
        <small role="status">Some sources need attention. See My cities and sources.</small>
      {/if}
      {#if !rows.length && !busy}
        <p>No servers found. Add a game address or check your list sources below.</p>
      {/if}
      {#each rows as row (row.address)}
        <div class="entry" {@attach observe(row.address)}>
          <div class="identity">
            <strong>{(row.live?.name ?? "") || row.label || row.address}</strong>
            {#if row.live}
              · {row.live.region}{/if}
            {#if row.city !== null && row.city === view.selected}<span class="current">
                First city
              </span>
            {:else if row.accepted}<span class="current">In cities</span>{/if}
            <small>{row.address}</small>
            <small>{row.origins.join(" / ")}</small>
          </div>
          <div class="numbers">
            {#if row.error}<small class="problem">{row.error}</small>
            {:else if row.live}
              {#if row.live.locked}<strong>Locked</strong>
              {:else}{row.live.players} {row.live.players === 1 ? "player" : "players"}{/if}
              <small>{row.live.ms} ms</small>
            {:else}<small>Checking…</small>{/if}
          </div>
          <button
            disabled={busy || !canAccept(row)}
            aria-expanded={review?.address === row.address}
            onclick={() => void show(row)}
          >
            {review?.address === row.address ? "Close" : row.accepted ? "Choose" : "Review"}
          </button>
        </div>
        {#if review?.address === row.address && canAccept(review)}
          <div
            class="policy"
            id="city-policy"
            tabindex="-1"
            role="region"
            aria-label="Server rules and privacy"
          >
            <strong>{review.live.name || review.address}</strong>
            <small>{review.address}</small>
            <small>TLS public key</small>
            <code>{review.live.key}</code>
            <strong>Rules</strong>
            <p>{review.live.rules}</p>
            <strong>Privacy</strong>
            <p>{review.live.privacy}</p>
            {#if review.live.locked}<small>
                Locked. The game asks for this server's password when you enter it.
              </small>{/if}
            <small>
              {review.accepted
                ? "Already accepted on this device."
                : "OK accepts these terms and adds this server to City Select."} Changes apply on your
              next start.
            </small>
            <div class="controls">
              <button
                class="primary"
                disabled={busy}
                onclick={() => {
                  if (review && canAccept(review))
                    void run({
                      action: "accept",
                      address: review.address,
                      key: review.live.key,
                      policy: review.live.policy,
                    });
                }}
              >
                {review.accepted ? "Use as first city" : "OK · Add and use"}
              </button>
              <button onclick={() => (review = null)}>Cancel</button>
            </div>
          </div>
        {/if}
      {/each}
      {#if pages > 1}
        <div class="controls pager">
          <button
            disabled={page === 0 || busy}
            onclick={() => {
              changePage(-1);
            }}
          >
            Previous
          </button>
          <span>Page {page + 1} of {pages}</span>
          <button
            disabled={page + 1 === pages || busy}
            onclick={() => {
              changePage(1);
            }}
          >
            Next
          </button>
        </div>
      {/if}
      <details class="more">
        <summary>My cities and sources{view.warnings.length ? " · Check sources" : ""}</summary>
        {#each view.warnings as warning, i (i)}<p class="problem">{warning}</p>{/each}
        {#each view.cities as city (city.slot)}
          <div class="controls">
            <small>
              City {city.slot + 1} · {city.address}
              {#if city.origins.length}<br />When added · {city.origins.join(" / ")}{/if}
            </small>
            <button disabled={busy} onclick={() => void run({ action: "forget", slot: city.slot })}>
              Forget city
            </button>
          </div>
        {/each}
        {#each view.typed as at (at)}
          <div class="controls">
            <small>{at}</small><button
              disabled={busy}
              onclick={() => void run({ action: "remove", address: at })}
            >
              Remove address
            </button>
          </div>
        {/each}
        <strong>DNS records</strong>
        <small>
          Look up TXT and SRV records through Cloudflare DNS over HTTPS every ten minutes while
          browsing.
        </small>
        {#each view.domains as d (d)}
          <div class="controls">
            <small>{d}</small><button
              disabled={busy}
              onclick={() => void run({ action: "dropDns", domain: d })}
            >
              Remove domain
            </button>
          </div>
        {/each}
        <div class="controls">
          <input
            type="text"
            aria-label="Domain"
            placeholder="example.org"
            maxlength="239"
            bind:value={domain}
          />
          <button
            disabled={busy || !domain.trim()}
            onclick={() => void run({ action: "dns", domain })}
          >
            Add domain
          </button>
        </div>
        <strong>Signed lists</strong>
        <small>
          OpenRAC checks Forgejo and GitHub. To follow a community list, verify its public key with
          the publisher first.
        </small>
        {#each view.lists as list (list.key)}
          <div class="controls">
            <small>{list.name} · {list.url}</small>
            <button disabled={busy} onclick={() => void run({ action: "unfollow", key: list.key })}>
              Unfollow
            </button>
          </div>
        {/each}
        <div class="fields">
          <input
            type="text"
            aria-label="List name"
            placeholder="List name"
            maxlength="48"
            bind:value={name}
          />
          <input
            type="text"
            aria-label="Signed list URL"
            placeholder="HTTPS URL of servers.json"
            maxlength="512"
            bind:value={url}
          />
          <input
            type="text"
            aria-label="Mirror URL"
            placeholder="Mirror URL (optional)"
            maxlength="512"
            bind:value={mirror}
          />
          <input
            type="text"
            aria-label="Publisher public key"
            placeholder="Public key line from minisign.pub"
            maxlength="56"
            bind:value={key}
          />
          <button
            disabled={busy || !name || !url || !key}
            onclick={() => void run({ action: "follow", name, url, mirror, key })}
          >
            Follow list
          </button>
        </div>
      </details>
    {/if}
  </section>
{/if}

<style>
  .browser {
    font-size: 0.875rem;
    overflow-wrap: anywhere;
    padding-bottom: 12px;
  }
  .controls,
  .entry {
    display: flex;
    gap: 8px;
    align-items: center;
    padding: 10px 0;
  }
  .controls {
    flex-wrap: wrap;
  }
  .controls input,
  .controls small {
    flex: 1 1 180px;
    min-width: 0;
  }
  .entry,
  summary {
    border-top: 1px solid var(--line);
  }
  .identity {
    flex: 1;
    min-width: 0;
  }
  .current {
    color: var(--amber);
    margin-inline-start: 8px;
  }
  .numbers {
    font-variant-numeric: tabular-nums;
    text-align: right;
    max-width: 35%;
  }
  .entry button {
    min-width: 92px;
    justify-content: center;
  }
  .pager {
    justify-content: space-between;
  }
  small,
  code {
    display: block;
    color: var(--soft);
    font-size: 0.8125rem;
  }
  code {
    user-select: text;
  }
  .policy {
    background: var(--card-hi);
    padding: 16px;
    border-radius: var(--radius-sm);
  }
  .policy p,
  .problem {
    margin: 4px 0 12px;
    max-width: 70ch;
  }
  .problem {
    color: var(--err);
  }
  summary {
    padding: 14px 0;
  }
  .policy strong,
  details strong {
    display: block;
    margin: 12px 0 4px;
  }
  .fields {
    display: grid;
    gap: 8px;
    margin-top: 10px;
    grid-template-columns: minmax(0, 1fr);
  }
  .fields button {
    justify-self: start;
  }
  @media (max-width: 600px) {
    .entry {
      flex-wrap: wrap;
    }
    .identity {
      flex-basis: 100%;
    }
    .numbers {
      max-width: none;
      flex: 1;
      text-align: left;
    }
    .controls input {
      flex-basis: 100%;
    }
  }
</style>
