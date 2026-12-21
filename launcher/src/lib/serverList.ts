// Mirrors core/src/server_list.rs. The page never supplies an authenticated observation.
export interface LiveStatus {
  name: string;
  region: string;
  players: number;
  ms: number;
  key: string;
  policy: string;
  rules: string;
  privacy: string;
  locked: boolean;
  hidden: boolean;
}

export interface ServerRow {
  address: string;
  origins: string[];
  label: string;
  expected: string | null;
  error: string | null;
  live: LiveStatus | null;
  city: number | null;
  accepted: boolean;
}

interface Publisher {
  name: string;
  key: string;
  url: string;
  mirror: string;
}

export interface DiscoveryView {
  rows: ServerRow[];
  refreshIn: number;
  warnings: string[];
  selected: number | null;
  lists: Publisher[];
  domains: string[];
  typed: string[];
  cities: { slot: number; address: string; name: string; origins: string[] }[];
}

export type DiscoveryRequest =
  | { action: "state" | "open" | "refresh" | "lan" | "hub" }
  | { action: "add" | "remove"; address: string }
  | { action: "dns" | "dropDns"; domain: string }
  | ({ action: "follow" } & Publisher)
  | { action: "unfollow"; key: string }
  | { action: "probe"; addresses: string[] }
  | { action: "accept"; address: string; key: string; policy: string }
  | { action: "forget"; slot: number };

export const PAGE_SIZE = 6;

/** A locked server can be reviewed too: the game asks for its password when you enter it. */
export function canAccept(row: ServerRow): row is ServerRow & { live: LiveStatus } {
  return !!row.live && !row.error;
}

const mock: DiscoveryView = {
  rows: [],
  refreshIn: 600,
  warnings: [],
  selected: null,
  lists: [],
  domains: [],
  typed: [],
  cities: [],
};

/** Local preview in the browser build. No real connections. */
export function mockDiscovery(request: DiscoveryRequest): DiscoveryView {
  if (request.action === "hub" || request.action === "forget") mock.selected = null;
  if (request.action === "forget") mock.cities = [];
  if (request.action === "add") mock.typed = [request.address];
  if (request.action === "remove") mock.typed = [];
  if (request.action === "follow") mock.lists = [request];
  if (request.action === "unfollow") mock.lists = [];
  if (request.action === "dns") mock.domains = [request.domain];
  if (request.action === "dropDns") mock.domains = [];

  if (request.action === "accept") {
    mock.cities = [
      { name: "Local game", slot: 0, address: request.address, origins: ["Typed address"] },
    ];
    mock.selected = 0;
  }

  mock.rows = [...mock.typed, "game.example.test:7770", "locked.example.test:7770"].map(
    (address, i) => ({
      address,
      label: "Local game",
      origins: [mock.typed.includes(address) ? "Typed address" : "Signed list · OpenRAC"],
      expected: null,
      error: null,
      city: mock.cities.find((c) => c.address === address)?.slot ?? null,
      accepted: mock.cities.some((c) => c.address === address),
      live: {
        name: "Local game",
        region: "EU",
        players: 4,
        ms: 35,
        key: String(i).repeat(64),
        policy: "1".repeat(64),
        rules: "Play fair.",
        privacy: "No chat logs.",
        locked: address.startsWith("locked."),
        hidden: false,
      },
    }),
  );

  return structuredClone(mock);
}
