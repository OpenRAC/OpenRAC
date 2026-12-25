<script lang="ts">
  // The profile's friends, players, clan, servers and recovery: rows as in Settings, what is rarely
  // used folded away. The dialog's foot says what happened (flow.said) or went wrong.
  import { onMount } from "svelte";

  import type { AccountFlow, SocialPart } from "$lib/accountFlow.svelte";
  import { dateTime } from "$lib/accountWatch";
  import { api, ask, errorText, type SocialPerson, type SocialView } from "$lib/api";

  import PlayerName from "./PlayerName.svelte";
  import SecretField from "./SecretField.svelte";

  let { flow, part }: { flow: AccountFlow; part: SocialPart } = $props();
  /** The game takes the choice from here (core/src/social/mod.rs, `Target`). */
  const GO = "Go online in Up Your Arsenal within 10 minutes to see the server's rules and join.";
  /** A friend's status is old after this long. */
  const STALE = 120;
  const INPUTS = ["Xbox", "PlayStation", "Switch", "Controller", "Keyboard / mouse", "Touch"];
  const PLATFORMS = ["Windows", "Linux", "macOS", "Android"];

  let view = $state<SocialView>();
  let readAt = 0;
  let elapsed = $state(0);
  /** The latest request: an older one's answer is dropped. */
  let latest = 0;

  let player = $state("");
  let server = $state("");
  let homes = $state("");
  let oldHome = $state("");
  let relay = $state("");
  let words = $state("");
  let extraWords = $state("");
  let ranking = $state("");
  let notice = $state("");
  let clanTag = $state("");
  let trusted = $state<string[]>([]);
  let password = $state("");
  let request = $state("");
  let transfer = $state("");

  const friends = $derived(view?.roster.friends ?? []);
  const active = $derived(friends.filter((friend) => friend.online && elapsed < STALE));
  const eligible = $derived(
    friends.filter(
      (friend) =>
        friend.verified &&
        !view?.carried.includes(friend.root) &&
        friend.since + 30 * 86400 <= (view?.now ?? 0),
    ),
  );
  const waiting = $derived(
    view?.roster.inbox.filter((note) => note.expires > (view?.now ?? 0) + elapsed) ?? [],
  );
  const others = $derived(
    view?.voices.filter(
      (voice) =>
        !friends.some((friend) => friend.root === voice.root) &&
        !view?.players.some((one) => one.root === voice.root),
    ) ?? [],
  );
  const clan = $derived(view?.roster.clan);
  const leader = $derived(!!clan && clan.leader === view?.root);

  const tag = (key: string) => "#" + key.slice(0, 4).toUpperCase();
  const plural = (n: number, one: string) => `${String(n)} ${one}${n === 1 ? "" : "s"}`;

  const NOTES: Record<string, string> = { join: "Game invitation", invite: "Friend request" };

  function noteText(note: { kind: string; text: string }) {
    if (note.kind !== "join" || !/^(?:[0-9a-f]{2})+$/iu.test(note.text)) return note.text;

    return note.text.replace(/../gu, (byte) => String.fromCharCode(Number.parseInt(byte, 16)));
  }

  function status(friend: SocialPerson) {
    const card = friend.activity;

    if (elapsed >= STALE) return "Refresh for status";
    if (!friend.online) return card?.seen ? `Last seen ${dateTime(card.seen)}` : "Offline";
    if (!card) return "Online";
    const device = card.platform < 0 ? "" : (PLATFORMS[card.platform] ?? card.label);

    return [card.text || "Online", device, device && INPUTS[card.input]]
      .filter(Boolean)
      .join(" · ");
  }

  // Another tab starts empty.
  // svelte-ignore state_referenced_locally
  let shown = part;

  $effect(() => {
    if (part === shown) return;
    shown = part;
    player = server = words = extraWords = password = request = transfer = "";
    flow.said = "";
  });

  function show(next: SocialView) {
    view = next;
    readAt = performance.now();
    elapsed = 0;
    homes = next.homes.join(", ");
    ranking = next.indexer;
    notice = next.roster.clan?.message ?? "";
    trusted = next.roster.trusted;
  }

  function said(action: string, result: SocialView) {
    switch (action) {
      case "refresh":
        return "";
      case "invite":
        return "Friend request sent.";
      case "move":
      case "replay":
        return result.output;
      case "choose":
        return "Server selected. " + GO;
      case "open":
        return "Invitation opened. " + GO;
      case "discover":
        return "Checked for signed addresses. See Friends for updates.";
      case "join":
        return "Game invitation sent. It expires in 10 minutes.";
      default:
        return "Saved.";
    }
  }

  async function run(action: string, value = "", extra = "") {
    if (flow.busy) return;
    flow.busy = true;
    flow.error = flow.said = "";
    latest += 1;

    try {
      const result = await api.playerSocial({
        action,
        value: value.trim(),
        extra,
        ...(action === "move" ? { password: words.trim() } : {}),
        ...(action === "backup" ? { password } : {}),
      });

      show(result);
      flow.said = said(action, result);
      if (action === "invite") player = "";
      if (action === "join") server = "";
    } catch (e) {
      flow.error = errorText(e);
    } finally {
      words = extraWords = password = transfer = "";
      flow.busy = false;
    }
  }

  /** The list read again by itself: nothing is disabled, and a failure waits for the next one. */
  async function follow() {
    const mine = (latest += 1);
    const result = await api.playerSocial({ action: "refresh" }).catch(() => null);

    if (result && mine === latest) show(result);
    else readAt = performance.now() - elapsed * 1000;
  }

  onMount(() => {
    void run("refresh");
    let asked = 0;
    const timer = setInterval(() => {
      elapsed = Math.floor((performance.now() - readAt) / 1000);
      asked += 1;

      if (
        view &&
        part === "friends" &&
        elapsed >= 60 &&
        asked >= 60 &&
        !flow.busy &&
        !document.hidden &&
        !player &&
        !server
      ) {
        asked = 0;
        void follow();
      }
    }, 1000);

    return () => {
      clearInterval(timer);
      latest += 1;
      flow.said = "";
    };
  });

  async function confirmed(question: string, title: string, action: string, ...rest: string[]) {
    if (await ask(question, title)) await run(action, ...rest);
  }

  async function approve() {
    const target = friends.find((friend) => friend.root === request.trim().split("|")[1]);

    if (!target) flow.error = "This request does not match a friend.";
    else
      await confirmed(
        `Have you verified this exact request with ${target.name} ${tag(target.root)} in person or by a separate call? Your approval can replace all their devices.`,
        "Approve recovery",
        "approve",
        request,
      );
  }
</script>

{#snippet voice(root: string, name: string)}
  {const setting = $derived(view?.voices.find((one) => one.root === root))}
  {const volume = $derived(setting?.volume ?? 100)}
  {const muted = $derived(setting?.muted ?? false)}
  {#if !view?.locked}
    <div class="line voice">
      <label>
        Voice
        <span class="slider" style={`--at: ${String(volume / 2)}%`}>
          <input
            type="range"
            min="0"
            max="200"
            step="5"
            value={volume}
            aria-label={name + " voice volume"}
            oninput={(event) => {
              const { parentElement: track, valueAsNumber: at } = event.currentTarget;

              track?.style.setProperty("--at", `${String(at / 2)}%`);
              if (track?.nextElementSibling)
                track.nextElementSibling.textContent = `${String(at)}%`;
            }}
            onchange={(event) =>
              void run("voice", root, event.currentTarget.value + "," + (muted ? "1" : "0"))}
          />
        </span><output>{volume}%</output>
      </label>
      <button
        type="button"
        aria-pressed={muted}
        onclick={() => void run("voice", root, String(volume) + "," + (muted ? "0" : "1"))}
      >
        {muted ? "Unmute" : "Mute"}
      </button>
    </div>
  {/if}
{/snippet}

{#snippet moveHome()}
  <details class="more fold">
    <summary><span class="text"><strong>Move from an offline home</strong></span></summary>
    <div class="inside">
      <p>
        First save the new hub in Settings. Use the device that has your last copy. Your words stay
        on this device.
      </p>
      <div class="stack">
        <label for="old-home">Previous home</label>
        <input id="old-home" type="text" bind:value={oldHome} placeholder="old.example.org:7177" />
      </div>
      <SecretField label="24 recovery words" bind:value={words} />
      <SecretField label="Extra passphrase for the words, if you set one" bind:value={extraWords} />
      <div>
        <button
          type="button"
          disabled={!oldHome.trim() || words.trim().split(/\s+/u).length !== 24}
          onclick={() =>
            void confirmed(
              "Copy your signed friends, blocks and encrypted lists to this hub and share its address with your previous mirrors? Names, clans and recovery settings stay at the old hub.",
              "Move profile",
              "move",
              oldHome,
              extraWords,
            )}
        >
          Move profile
        </button>
      </div>
    </div>
  </details>
{/snippet}

{#if !view}
  {#if flow.error}
    <div><button type="button" onclick={() => void run("refresh")}>Try again</button></div>
    <div class="list">{@render moveHome()}</div>
  {:else}
    <span class="spinner"></span>
  {/if}
{:else if part === "friends"}
  <div class="stack">
    <label for="friend-name">Player name or account key</label>
    <div class="line">
      <input
        id="friend-name"
        type="text"
        maxlength="64"
        autocapitalize="off"
        spellcheck="false"
        bind:value={player}
      />
      <button type="button" disabled={!player.trim()} onclick={() => void run("invite", player)}>
        Add friend
      </button>
      <button type="button" disabled={!player.trim()} onclick={() => void run("block", player)}>
        Block
      </button>
    </div>
  </div>
  {#if waiting.length || view.roster.outgoing.length}
    <section>
      <h3>Requests and invitations</h3>
      {#each waiting as note (note.id)}
        <div class="setting row">
          <span class="text">
            <strong><PlayerName name={note.from.name} root={note.from.root} /></strong>
            <small>{NOTES[note.kind] ?? "Clan invitation"} · until {dateTime(note.expires)}</small>
            {#if note.text}<small class="mono">{noteText(note)}</small>{/if}
          </span>
          <span class="line">
            <button
              type="button"
              class="primary"
              onclick={() => void run(note.kind === "join" ? "open" : "accept", note.id)}
            >
              {note.kind === "join" ? "Join game" : "Accept"}
            </button>
            <button type="button" onclick={() => void run("dismiss", note.id)}>
              {note.kind === "join" ? "Dismiss" : "Decline"}
            </button>
            <button type="button" onclick={() => void run("block", note.from.root)}>Block</button>
          </span>
        </div>
      {/each}
      {#each view.roster.outgoing as sent (sent.root)}
        <div class="setting row">
          <span class="text">
            <strong><PlayerName name={sent.name} root={sent.root} /></strong>
            <small>You asked. No answer yet.</small>
          </span>
          <button type="button" onclick={() => void run("revoke", sent.root)}>Withdraw</button>
        </div>
      {/each}
    </section>
  {/if}
  <section>
    <div class="head">
      <h3>{active.length} of {plural(friends.length, "friend")} online</h3>
      <button type="button" onclick={() => void run("refresh")}>Refresh</button>
    </div>
    <div class="list">
      {#each [...active, ...friends.filter((one) => !active.includes(one))] as friend (friend.root)}
        {const card = $derived(friend.activity)}
        {const online = $derived(active.includes(friend))}
        {const home = $derived(view.locations[friend.root])}
        <details class="more fold" name="friend">
          <summary>
            <i class={{ online }}></i>
            <span class="text">
              <strong><PlayerName name={friend.name} root={friend.root} /></strong>
              <small>{status(friend)}</small>
            </span>
          </summary>
          <div class="inside">
            {#if online && card?.server}
              <div class="line">
                <span class="text">
                  <small>Plays on</small><span class="mono">{card.server}</span>
                </span>
                {#if card.joinable}
                  <button type="button" onclick={() => void run("choose", card.server)}>
                    Select server
                  </button>
                {/if}
              </div>
            {/if}
            <div class="stack">
              <label for={"join-" + friend.root}>Invite to a game: server and room code</label>
              <div class="line">
                <input
                  id={"join-" + friend.root}
                  type="text"
                  autocapitalize="off"
                  spellcheck="false"
                  placeholder="game.example.org:7770 ABC234"
                  bind:value={server}
                />
                <button
                  type="button"
                  disabled={!server.trim()}
                  onclick={() => void run("join", friend.root, server)}
                >
                  Invite
                </button>
              </div>
            </div>
            {@render voice(friend.root, friend.name)}
            {#if home}
              <div class="line">
                <span class="text"><small>Signed home</small><span class="mono">{home}</span></span>
                <button type="button" onclick={() => void run("discover", home)}>
                  Check status
                </button>
              </div>
            {/if}
            <small>
              {friend.verified ? "Signed friendship" : "Earlier friendship"} since {dateTime(
                friend.since,
              )}. Account key:
              <span class="mono">{friend.root}</span>
            </small>
            <div class="line">
              <button
                type="button"
                onclick={() =>
                  void confirmed(
                    `Remove ${friend.name} ${tag(friend.root)} from your friends?`,
                    "Remove friend",
                    "revoke",
                    friend.root,
                  )}
              >
                Remove
              </button>
              <button type="button" onclick={() => void run("block", friend.root)}>Block</button>
            </div>
          </div>
        </details>
      {:else}
        <p>Accepted friends show here and in your game.</p>
      {/each}
    </div>
  </section>
  <section class="list">
    <label class="setting">
      <span class="text">
        <strong>Invisible</strong>
        <small>Friends don't see your status, server and player card. Discord is paused.</small>
      </span>
      <input
        type="checkbox"
        role="switch"
        class="switch"
        checked={!view.roster.visible}
        onchange={(event) => void run("visible", event.currentTarget.checked ? "0" : "1")}
      />
    </label>
    {#if view.roster.blocks.length}
      <details class="more fold">
        <summary>
          <span class="text"><strong>Blocked · {view.roster.blocks.length}</strong></span>
        </summary>
        <div class="inside">
          {#each view.roster.blocks as person (person.root)}
            <div class="line">
              <span class="text">
                <strong><PlayerName name={person.name} root={person.root} /></strong>
                <small class="mono">{person.root}</small>
              </span>
              <button type="button" onclick={() => void run("unblock", person.root)}>
                Unblock
              </button>
            </div>
          {/each}
        </div>
      </details>
    {/if}
  </section>
{:else if part === "players"}
  {#if view.locked}
    <p>Import your list key in Recovery to see shared games and voice settings.</p>
  {:else}
    <section>
      <h3>Recently played with</h3>
      <div class="list">
        {#each view.players as person (person.root)}
          <details class="more fold" name="player">
            <summary>
              <span class="text">
                <strong><PlayerName name={person.name} root={person.root} /></strong>
                <small>
                  {plural(person.games, "game")} and {plural(person.wins, "win")} together · {person.map}
                </small>
              </span>
            </summary>
            <div class="inside">
              {@render voice(person.root, person.name || tag(person.root))}
              <small>
                Last game {dateTime(person.played)}. Account key:
                <span class="mono">{person.root}</span>
              </small>
              <div class="line">
                {#if view.roster.blocks.some((one) => one.root === person.root)}
                  <button type="button" onclick={() => void run("unblock", person.root)}>
                    Unblock
                  </button>
                {:else}
                  {#if ![...friends, ...view.roster.outgoing].some((one) => one.root === person.root)}
                    <button type="button" onclick={() => void run("invite", person.root)}>
                      Add friend
                    </button>
                  {/if}
                  <button type="button" onclick={() => void run("block", person.root)}>
                    Block
                  </button>
                {/if}
                <button type="button" onclick={() => void run("forgetPlayer", person.root)}>
                  Forget history
                </button>
              </div>
            </div>
          </details>
        {:else}
          <p>Finish an online game to see who you played with.</p>
        {/each}
      </div>
    </section>
    {#if others.length}
      <section>
        <h3>More voice settings</h3>
        {#each others as one (one.root)}
          <div class="stack">
            <small class="mono">{one.root}</small>
            {@render voice(one.root, tag(one.root))}
          </div>
        {/each}
      </section>
    {/if}
  {/if}
{:else if part === "clan"}
  {#if clan}
    <section>
      <h3>
        {clan.tag ? `[${clan.tag}] ` : ""}{clan.name} · {plural(clan.members.length, "member")}
      </h3>
      {#if leader}
        <div class="stack">
          <label for="clan-message">Clan message</label>
          <div class="line">
            <input id="clan-message" type="text" maxlength="199" bind:value={notice} />
            <button
              type="button"
              disabled={notice === clan.message}
              onclick={() => void run("notice", notice, String(clan.messageId))}
            >
              {notice.trim() ? "Post" : "Clear"}
            </button>
          </div>
        </div>
      {:else if clan.message}
        <p>{clan.message}</p>
      {/if}
      <div class="list">
        {#each clan.members as member (member.root)}
          <div class="setting row">
            <span class="text">
              <strong><PlayerName name={member.name} root={member.root} /></strong>
              <small>{member.root === clan.leader ? "Leader" : "Member"}</small>
            </span>
            {#if leader && member.root !== view.root}
              <span class="line">
                <button
                  type="button"
                  onclick={() =>
                    void confirmed(
                      `Give ${member.name} control of the clan?`,
                      "Make leader",
                      "leader",
                      member.root,
                    )}
                >
                  Make leader
                </button>
                <button type="button" onclick={() => void run("kick", member.root)}>Remove</button>
              </span>
            {/if}
          </div>
        {/each}
        {#if leader}
          {#each clan.invited as invited (invited.root)}
            <div class="setting row">
              <span class="text">
                <strong><PlayerName name={invited.name} root={invited.root} /></strong>
                <small>Invited</small>
              </span>
              <button type="button" onclick={() => void run("withdraw", invited.root)}>
                Withdraw
              </button>
            </div>
          {/each}
        {/if}
      </div>
    </section>
    {#if leader}
      <div class="stack">
        <label for="clan-invite">Player to invite</label>
        <div class="line">
          <input
            id="clan-invite"
            type="text"
            maxlength="64"
            autocapitalize="off"
            spellcheck="false"
            bind:value={player}
          />
          <button
            type="button"
            disabled={!player.trim()}
            onclick={() => void run("clanInvite", player)}
          >
            Invite to clan
          </button>
        </div>
      </div>
    {/if}
    <div class="line">
      <button
        type="button"
        onclick={() =>
          void confirmed(`Leave ${clan.name}?`, "Leave clan", "kick", view?.root ?? "")}
      >
        Leave clan
      </button>
      {#if leader}
        <button
          type="button"
          class="danger"
          onclick={() =>
            void confirmed("Disband this clan for every member?", "Disband", "disband")}
        >
          Disband clan
        </button>
      {/if}
    </div>
  {:else}
    <p>Make a clan of up to 16 players. Invitations from other clans show under Friends.</p>
    <div class="line">
      <div class="stack grow">
        <label for="clan-name">Clan name</label>
        <input id="clan-name" type="text" maxlength="16" bind:value={player} />
      </div>
      <div class="stack">
        <label for="clan-tag">Tag, up to 5 letters</label>
        <input id="clan-tag" type="text" maxlength="5" bind:value={clanTag} />
      </div>
    </div>
    <div>
      <button
        type="button"
        disabled={!player.trim()}
        onclick={() => void run("clan", player, clanTag)}
      >
        Create clan
      </button>
    </div>
  {/if}
{:else if part === "servers"}
  {#if view.locked}
    <p>This device needs the list key to read your saved servers. Import it in Recovery.</p>
  {:else}
    <div class="stack">
      <label for="favourite">Favourite server</label>
      <div class="line">
        <input
          id="favourite"
          type="text"
          autocapitalize="off"
          spellcheck="false"
          bind:value={server}
          placeholder="game.example.org:7770"
        />
        <button
          type="button"
          disabled={!server.trim()}
          onclick={() => void run("favourite", server)}
        >
          Save
        </button>
      </div>
    </div>
    <div class="list">
      {#each view.favourites as entry (entry)}
        <div class="setting row">
          <span class="text"><span class="mono">{entry}</span><small>Favourite</small></span>
          <span class="line">
            <button type="button" onclick={() => void run("choose", entry)}>Select</button>
            <button type="button" onclick={() => void run("forget", entry)}>Remove</button>
          </span>
        </div>
      {/each}
      {#each view.recent.filter((one) => !view?.favourites.includes(one)) as entry (entry)}
        <div class="setting row">
          <span class="text"><span class="mono">{entry}</span><small>Recent</small></span>
          <span class="line">
            <button type="button" onclick={() => void run("choose", entry)}>Select</button>
            <button type="button" onclick={() => void run("favourite", entry)}>Favourite</button>
            <button type="button" onclick={() => void run("forgetRecent", entry)}>Forget</button>
          </span>
        </div>
      {/each}
    </div>
  {/if}
  <section>
    <h3>Where your profile lives</h3>
    {#if view.roster.unsynced}
      <p>{plural(view.roster.unsynced, "mirror update")} waiting. Your hub will try again.</p>
    {/if}
    <div class="list">
      <details class="more fold">
        <summary>
          <span class="text"><strong>Homes</strong><small>{view.homes.join(", ")}</small></span>
        </summary>
        <div class="inside">
          <div class="stack">
            <label for="homes">Your hub first, then up to two approved mirrors</label>
            <div class="line">
              <input id="homes" type="text" autocapitalize="off" bind:value={homes} />
              <button type="button" onclick={() => void run("profile", homes)}>Save homes</button>
            </div>
          </div>
        </div>
      </details>
      {@render moveHome()}
      <details class="more fold">
        <summary><span class="text"><strong>Find friends after a move</strong></span></summary>
        <div class="inside">
          <p>
            Check a trusted home for new addresses signed by your friends. This shares your friend
            keys with that home.
          </p>
          <div class="stack">
            <label for="relay">Home address</label>
            <input
              id="relay"
              type="text"
              autocapitalize="off"
              placeholder="hub.example.org:7177"
              bind:value={relay}
            />
          </div>
          <div class="line">
            <button
              type="button"
              disabled={!relay.trim()}
              onclick={() => void run("discover", relay)}
            >
              Find friends
            </button>
            {#if view.moved}
              <button
                type="button"
                disabled={!relay.trim()}
                onclick={() => void run("announce", relay)}
              >
                Share my new address
              </button>
            {/if}
          </div>
        </div>
      </details>
      <details class="more fold">
        <summary>
          <span class="text">
            <strong>Ranking hub</strong><small>
              {view.indexer ? view.indexer : "The game's own rankings"}
            </small>
          </span>
        </summary>
        <div class="inside">
          <div class="stack">
            <label for="ranking">Address. Empty uses the game's rankings</label>
            <div class="line">
              <input id="ranking" type="text" autocapitalize="off" bind:value={ranking} />
              <button type="button" onclick={() => void run("indexer", ranking)}>Save</button>
            </div>
          </div>
          <div>
            <button
              type="button"
              disabled={ranking.trim() !== view.indexer}
              onclick={() =>
                void confirmed(
                  `Send your signed match results, including the other players' keys, to ${ranking.trim() ? ranking.trim() : (view?.homes[0] ?? "the selected hub")}?`,
                  "Send results",
                  "replay",
                )}
            >
              Send saved results
            </button>
          </div>
        </div>
      </details>
      <div class="setting row">
        <span class="text">
          <strong>Clear saved lists and career</strong>
          <small>Servers, player history, voice settings and career data, on every device.</small>
        </span>
        <button
          type="button"
          class="danger"
          onclick={() =>
            void confirmed(
              "Clear saved servers, player history, voice settings and cosmetic career data on every device and home?",
              "Clear lists",
              "clear",
            )}
        >
          Clear…
        </button>
      </div>
    </div>
  </section>
{:else}
  <p>
    Ways back when you lose the device and the paper. Each one makes you wait 72 hours, and a linked
    device can stop it. Stopping it locks both for seven days.
  </p>
  {#if view.blocked > view.now}<p>Recovery is locked until {dateTime(view.blocked)}.</p>{/if}
  {#if view.recovered}<p>Last recovered {dateTime(view.recovered)}.</p>{/if}
  <section>
    <h3>Backup password · {view.backup ? "on" : "off"}</h3>
    <SecretField
      label={view.backup ? "New backup password" : "Backup password"}
      bind:value={password}
      note="Several words that don't belong together. Not your passphrase."
    />
    <div class="line">
      <button type="button" disabled={!password} onclick={() => void run("backup")}>
        {view.backup ? "Replace backup" : "Make backup"}
      </button>
      {#if view.backup}
        <button type="button" onclick={() => void run("removeBackup")}>Remove backup</button>
      {/if}
    </div>
  </section>
  <section>
    <h3>Trusted friends · {trusted.length} of 5</h3>
    <p>
      Choose five friends of at least 30 days. Any three of them can bring you back. Removing one
      clears the group.
    </p>
    <div class="list">
      {#each eligible as friend (friend.root)}
        <label class="setting">
          <span class="text"><PlayerName name={friend.name} root={friend.root} /></span>
          <input
            type="checkbox"
            role="switch"
            class="switch"
            value={friend.root}
            bind:group={trusted}
          />
        </label>
      {/each}
    </div>
    <div class="line">
      <button
        type="button"
        disabled={trusted.length !== 5}
        onclick={() => void run("trust", trusted.join(","))}
      >
        Save five friends
      </button>
      <button
        type="button"
        disabled={!view.roster.trusted.length}
        onclick={() => void run("trust")}
      >
        Remove group
      </button>
    </div>
  </section>
  <section>
    <h3>Help a friend</h3>
    <div class="stack">
      <label for="request">Your friend's request</label>
      <textarea id="request" rows="3" spellcheck="false" bind:value={request}></textarea>
    </div>
    <div>
      <button type="button" disabled={!request.trim()} onclick={() => void approve()}>
        Approve replacement
      </button>
    </div>
  </section>
  <section>
    <h3>List key</h3>
    <p>
      It opens your saved lists on a new device. No recovery brings it back, so keep a copy. Anyone
      who has it can read the lists.
    </p>
    {#if view.output}
      <div class="stack">
        <label for="output">Copy this somewhere private</label>
        <textarea id="output" rows="3" readonly value={view.output}></textarea>
      </div>
    {:else if !view.locked}
      <div><button type="button" onclick={() => void run("export")}>Show list key</button></div>
    {/if}
    <SecretField label="Key from another device" bind:value={transfer} />
    <div>
      <button type="button" disabled={!transfer} onclick={() => void run("import", transfer)}>
        Import list key
      </button>
    </div>
  </section>
  <section>
    <h3>Account key</h3>
    <p>Not a secret. Keep it with your recovery instructions.</p>
    <span class="mono">{view.root}</span>
  </section>
{/if}

<style>
  section {
    display: grid;
    gap: 12px;
    min-width: 0;
  }

  .list {
    display: block;
    min-width: 0;
  }

  .head,
  .line {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 8px;
    min-width: 0;
  }

  .head h3 {
    flex: 1;
  }

  .line > input,
  .line > .text,
  .grow {
    flex: 1 1 11rem;
    min-width: 0;
  }

  .text .mono,
  .text strong,
  .text small {
    display: block;
  }

  .mono {
    color: var(--body);
    user-select: text;
  }

  /* The buttons go under the name where the two do not fit side by side. */
  .row {
    flex-wrap: wrap;
    gap: 8px 16px;
  }

  .row > .text {
    flex: 1 1 11rem;
  }

  /* A row that opens. */
  .fold > summary {
    gap: 12px;
    min-height: 56px;
    padding: 8px 0;
    font-size: 0.875rem;
  }

  .fold + .fold,
  .fold + .setting,
  .setting + .fold {
    border-top: 1px solid var(--line);
  }

  .fold strong {
    font-weight: 600;
    color: var(--text);
  }

  .fold > summary > .text {
    flex: 1;
    min-width: 0;
  }

  .fold > summary small {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .inside {
    display: grid;
    gap: 14px;
    min-width: 0;
    padding-bottom: 16px;
  }

  i {
    flex: none;
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--dim);
  }

  i.online {
    background: var(--ok);
  }

  .voice label {
    display: flex;
    flex: 1 1 11rem;
    align-items: center;
    gap: 10px;
    min-width: 0;
  }

  output {
    min-width: 4ch;
    font-variant-numeric: tabular-nums;
    text-align: end;
  }

  .danger {
    color: var(--err);
  }
</style>
