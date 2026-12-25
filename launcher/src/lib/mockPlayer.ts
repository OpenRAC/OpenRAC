// The browser preview's player key (core/src/player/) and profile (core/src/social/), kept in
// memory, so that signing in can be walked through without a hub. `?account=` says where it
// starts: guest (the default), locked, saved (locked, its unlock kept by the system), active,
// unnamed, warned (another device asks to take over) or removed. A passphrase, a word or a code
// that says "wrong" is refused. The real checks are the core's.

import type { PlayerView, SocialPerson, SocialView } from "./api";

export interface MockPlayerRequest {
  action: string;
  value?: string;
  passphrase?: string;
  password?: string;
  extra?: string;
  answers?: string[];
}

const WORDS =
  "abstract mechanic umbrella orphan split window decorate acoustic vintage tornado laundry hundred salmon elephant pioneer quantum gravity whisper mountain cupboard industry festival zebra sentence".split(
    " ",
  );
const DEVICE = "9f3c41d07be25a886d10c4e7b2f95a3361c8de04f7ab92561e3d70c8b4a5f612";
const OTHER_DEVICE = "2b7ed1905c4f3a68e9d207b1c6f8a45370be19dc82f6a4053d9ec7b1f0a86e24";
const DAY = 86400;
const now = Math.floor(Date.now() / 1000);

function view(state: PlayerView["state"], rest: Partial<PlayerView> = {}): PlayerView {
  const keyed = state === "active" || state === "revoked";

  return {
    state,
    name: "",
    tag: keyed ? "7D4A" : "",
    device: keyed ? DEVICE : "",
    devices: keyed ? [DEVICE, OTHER_DEVICE] : [],
    words: [],
    positions: [],
    message: "",
    code: "",
    recovered: 0,
    ready: 0,
    blocked: 0,
    replace: false,
    storage: "Secret Service",
    remembered: false,
    reason: "none",
    queued: false,
    claimResult: "",
    website: null,
    ...rest,
  };
}

function start(): PlayerView {
  const asked =
    typeof location === "undefined" ? null : new URLSearchParams(location.search).get("account");

  switch (asked) {
    case "locked":
      return view("locked");
    case "saved":
      return view("locked", { remembered: true });
    case "active":
      return view("active", { name: "CaptainQwark_01" });
    case "unnamed":
      return view("active", { message: "Choose a player name now. No wait is needed." });
    case "warned":
      return view("active", { name: "CaptainQwark_01", ready: now + 2 * DAY });
    case "removed":
      return view("revoked", { name: "CaptainQwark_01", reason: "words" });
    default:
      return view("guest");
  }
}

let player = start();

/** A page's answer: the words and the website question are said once, never kept. */
const answer = (once: Partial<PlayerView> = {}): PlayerView => ({ ...player, ...once });

export function mockPlayerAccount(request: MockPlayerRequest): PlayerView {
  const value = request.value ?? "";
  const refused = [value, request.passphrase, request.password, ...(request.answers ?? [])].some(
    (text) => text?.toLowerCase().includes("wrong"),
  );

  switch (request.action) {
    case "state":
    case "refresh":
    case "watch":
    case "decline":
      break;
    case "create":
      return view("setup", { words: WORDS, positions: [3, 11, 20] });
    case "answers":
    case "confirm":
      if (refused) throw new Error("Those words don't match your paper. Check their numbers.");
      if (request.action === "answers") return view("setup", { positions: [3, 11, 20] });
      player = view("active", { message: "Choose a player name now. No wait is needed." });
      break;
    case "unlock":
      if (refused) throw new Error("That passphrase doesn't open this key.");
      player = view("active", { name: "CaptainQwark_01", remembered: value === "remember" });
      break;
    case "system":
      player = view("active", { name: "CaptainQwark_01", remembered: true });
      break;
    case "recover":
      if (refused) throw new Error("Check your recovery words, extra passphrase and hub.");
      player = view("active", { name: "CaptainQwark_01", devices: [DEVICE], recovered: now });
      break;
    case "pair":
      player = { ...player, code: "4f1c90ab27de" };
      break;
    case "finish":
      if (refused) throw new Error("Approve the code on your other device first.");
      player = view("active", { name: "CaptainQwark_01" });
      break;
    case "link":
      if (refused) throw new Error("Check the 12 characters in the code.");
      break;
    case "revoke":
      player = { ...player, devices: player.devices.filter((device) => device !== value) };
      break;
    case "check":
      return answer({
        message: /^(clank|ratchet|qwark)$/i.test(value) ? "Taken" : "Free",
      });
    case "claim":
    case "migrate":
      if (refused) throw new Error("The hub didn't accept that name and password.");
      player = { ...player, name: value, message: "" };
      break;
    case "website":
      return answer({ website: { code: value, site: "https://openrac.dev", network: "far" } });
    case "approve":
      return answer({ message: "You're signed in on the website." });
    case "cancel":
      player = { ...player, ready: 0, blocked: now + 7 * DAY };
      break;
    case "replace":
      player = { ...player, replace: value === "yes" };
      break;
    case "forgetVault":
      player = { ...player, remembered: false };
      break;
    case "lock":
      player = view(player.state === "active" || player.state === "locked" ? "locked" : "guest");
      break;
    case "delete":
      player = view("guest", {
        message: "Your account was deleted. Its name stays reserved for 30 days.",
      });
      break;
    default:
      throw new Error("This action isn't available now.");
  }

  return answer();
}

const root = (start: string) => start.repeat(16).slice(0, 64);

const person = (
  id: number,
  name: string,
  key: string,
  rest: Partial<SocialPerson> = {},
): SocialPerson => ({
  root: root(key),
  id,
  name,
  online: false,
  since: now - 90 * DAY,
  verified: true,
  ...rest,
});

const FRIENDS = [
  person(2, "Skidd McMarxxx99", "a41f", {
    online: true,
    activity: {
      text: "Siege on Bakisi Isles",
      seen: now,
      server: "frankfurt.game.openrac.dev:7770",
      joinable: true,
      platform: 3,
      input: 5,
      label: "Android",
    },
  }),
  person(3, "Helga", "0c5e", { online: true }),
  person(4, "BigAl", "77b2", {
    activity: {
      text: "",
      seen: now - 2 * DAY,
      server: "",
      joinable: false,
      platform: 0,
      input: 4,
      label: "Windows",
    },
  }),
  person(5, "Al's Roboshack 5", "d930", { verified: false }),
  person(6, "Plumber", "5a5a"),
  person(7, "Slim Cognito", "e6e7"),
];

let social: SocialView = {
  root: root("7d4a"),
  name: "CaptainQwark_01",
  now,
  ready: 0,
  blocked: 0,
  backup: false,
  locked: false,
  homes: ["hub.openrac.dev:7177"],
  favourites: ["frankfurt.game.openrac.dev:7770"],
  recent: ["chicago.game.openrac.dev:7770", "play.a-rather-long-server-name.example.org:7770"],
  devices: [DEVICE, OTHER_DEVICE],
  players: [
    {
      root: root("c9d8"),
      name: "Dr. Nefarious",
      played: now - 3600,
      map: "Metropolis",
      games: 7,
      wins: 3,
    },
    {
      root: root("1b2c"),
      name: "",
      played: now - DAY,
      map: "Blackwater City",
      games: 1,
      wins: 1,
    },
  ],
  voices: [{ root: root("a41f"), volume: 130, muted: false }],
  indexer: "",
  moved: false,
  locations: { [root("0c5e")]: "hub.friends.example.org:7177" },
  carried: [],
  recovered: 0,
  output: "",
  roster: {
    visible: true,
    friends: FRIENDS,
    outgoing: [person(8, "Lawrence", "4e4e")],
    blocks: [person(9, "Shiv Helix", "6f6f")],
    trusted: [],
    unsynced: 0,
    clan: {
      id: 1,
      name: "Galactic Rangers",
      leader: root("7d4a"),
      tag: "GRNGR",
      messageId: 4,
      members: [person(1, "CaptainQwark_01", "7d4a"), person(2, "Skidd McMarxxx99", "a41f")],
      invited: [person(3, "Helga", "0c5e")],
      message: "Siege every Friday at 20:00. Bring the Flux Rifle.",
    },
    inbox: [
      {
        from: person(10, "Sasha Phyronix", "b8b8"),
        id: "invite-1",
        kind: "invite",
        text: "",
        expires: now + DAY,
      },
      {
        from: person(2, "Skidd McMarxxx99", "a41f"),
        id: "join-1",
        kind: "join",
        text: "frankfurt.game.openrac.dev:7770 ABC234",
        expires: now + 600,
      },
    ],
  },
};

/** A profile's answer. What changes a row only leaves it as it is: the preview shows the pages. */
export function mockPlayerSocial(request: MockPlayerRequest): SocialView {
  if ([request.value, request.password].some((text) => text?.toLowerCase().includes("wrong")))
    throw new Error("The hub couldn't do that. Try again.");
  if (request.action === "visible")
    social = { ...social, roster: { ...social.roster, visible: request.value === "1" } };
  if (request.action === "backup" || request.action === "removeBackup")
    social = { ...social, backup: request.action === "backup" };
  const output: Partial<Record<string, string>> = {
    export: root("5e1d"),
    prepare: `openrac-recover-v1|${root("7d4a")}|${DEVICE}`,
  };

  return { ...social, output: output[request.action] ?? "" };
}
