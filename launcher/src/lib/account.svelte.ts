import { SvelteURLSearchParams } from "svelte/reactivity";

import type { PlayerView } from "./api";
import { SITE_URL } from "./links";

export type AccountLink =
  { kind: "login"; value: string; origin: string } | { kind: "rename" | "delete"; value: string };

export type AccountPage = AccountLink | { kind: "profile" | "online" };

export const account = $state<{
  page: AccountPage | null;
  waiting: AccountLink[];
  view: PlayerView | null;
  manual: string;
}>({ page: null, waiting: [], view: null, manual: "" });

let resume: ((play: boolean) => void) | undefined;
let guest = false;

// Only an explicit guest choice survives closing the dialog, and only in this launcher run.
export function beforeOnline(state: PlayerView["state"]): Promise<boolean> {
  if (account.page) return Promise.resolve(false);
  if (state === "active" || guest) return Promise.resolve(true);

  return new Promise((resolve) => {
    resume = resolve;
    account.page = { kind: "online" };
  });
}

export function finishProfile(result: "cancel" | "guest" | "play") {
  if (result === "guest") guest = true;
  if (account.view?.state === "active") guest = false;
  const done = resume;

  resume = undefined;
  account.manual = "";
  account.page = null;
  done?.(result !== "cancel");
}

export function websiteCode(value: string) {
  return /^[A-Z2-7]{8}$/.test(value);
}

// A browser link can arrive while the same code is being typed.
export function manualSignIn(code: string) {
  account.manual = code.toUpperCase();
  account.waiting = account.waiting.filter(
    (link) => link.kind !== "login" || link.value !== account.manual,
  );

  return account.manual;
}

export function accountLink(url: string, development = import.meta.env.DEV): AccountLink | null {
  if (url.length > 512 || /%(?![0-9a-f]{2})/i.test(url) || /[\s#\\]/.test(url)) return null;
  const parts = /^openrac:\/\/(login|rename|delete)\/?\?(.+)$/i.exec(url);

  if (!parts) return null;
  const kind = parts[1]?.toLowerCase();
  const fields = new SvelteURLSearchParams(parts[2]);
  const origin = fields.get("origin");

  if (
    origin !== null &&
    origin !== SITE_URL &&
    !(development && origin === "http://localhost:3000")
  )
    return null;

  if (kind === "login") {
    const code = fields.get("code");

    if (fields.size === 2 && code && websiteCode(code) && origin)
      return { kind: "login", value: code, origin };
  } else if (fields.size === 1) {
    const value = fields.get(kind === "rename" ? "name" : "account");

    if (value && kind === "rename" && /^[ -~]{1,16}$/.test(value) && value === value.trim())
      return { kind: "rename", value };

    if (value && kind === "delete" && /^[1-9][0-9]{0,18}$/.test(value))
      return { kind: "delete", value };
  }

  return null;
}

// Validate before opening a window or starting a hub request. Keep the queue in memory only.
export function receiveAccount(url: string) {
  if (!/^openrac:\/\/(login|rename|delete)/i.test(url)) return false;
  const link = accountLink(url);

  if (!link) return true;

  if (
    account.waiting.length < 8 &&
    !(link.kind === "login" && account.manual === link.value) &&
    ![account.page, ...account.waiting].some((p) => p?.kind === link.kind && p.value === link.value)
  )
    account.waiting.push(link);

  return true;
}

export function nextAccountLink() {
  if (!account.page && account.waiting.length) account.page = account.waiting.shift() ?? null;
}
