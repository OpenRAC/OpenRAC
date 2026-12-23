import { beforeEach, describe, expect, it } from "vitest";

import {
  account,
  accountLink,
  beforeOnline,
  finishProfile,
  manualSignIn,
  nextAccountLink,
  receiveAccount,
  websiteCode,
} from "./account.svelte";

const code = "A234BCDE";
const site = "https://openrac.dev";
const link = (origin: string) =>
  `openrac://login?code=${code}&origin=${encodeURIComponent(origin)}`;

describe("account links", () => {
  beforeEach(() => {
    account.page = null;
    account.waiting = [];
    account.manual = "";
  });

  it("accepts only the exact site and an eight character code", () => {
    expect(accountLink(link(site), false)).toEqual({ kind: "login", value: code, origin: site });
    expect(accountLink(link("http://localhost:3000"), true)).toBeTruthy();

    for (const origin of [
      "http://localhost:3000",
      site + "/",
      site + ".example",
      site + "@example.com",
      "http://openrac.dev",
      "",
    ]) {
      expect(accountLink(link(origin), false)).toBeNull();
    }

    for (const invalid of ["ABC12345", "A234BCD", "ABCdefgh", "AB2345678"])
      expect(websiteCode(invalid)).toBe(false);

    for (const invalid of [
      link(site) + "&code=" + code,
      link(site) + "#other",
      link(site) + "&origin=x",
      link(site).split("&")[0] ?? "",
    ]) {
      expect(receiveAccount(invalid)).toBe(true);
    }

    expect(account.waiting).toEqual([]);
  });

  it("reads the website's escaped name and a positive decimal account id", () => {
    expect(accountLink("openrac://rename?name=Me+%26+You")).toEqual({
      kind: "rename",
      value: "Me & You",
    });
    expect(accountLink("openrac://LOGIN?account=123")).toBeNull();
    expect(accountLink("openrac://delete/?account=123")).toEqual({ kind: "delete", value: "123" });

    for (const url of [
      "delete?account=-1",
      "delete?account=0",
      "rename?name=+Me",
      "rename?name=%ff",
      "rename?name=x&account=1",
    ]) {
      expect(accountLink("openrac://" + url)).toBeNull();
    }
  });

  it("reviews a manually entered code just once if its link arrived during typing", () => {
    account.page = { kind: "profile" };
    receiveAccount(link(site));
    receiveAccount("openrac://rename?name=River");
    expect(manualSignIn(code.toLowerCase())).toBe(code);
    receiveAccount(link(site));
    expect(account.waiting).toEqual([{ kind: "rename", value: "River" }]);
  });

  it("waits behind another question and drops duplicates even with different escaping", () => {
    account.page = { kind: "profile" };
    receiveAccount(link(site));
    receiveAccount("openrac://login?origin=https://openrac.dev&code=" + code);
    receiveAccount("openrac://delete?account=17");
    nextAccountLink();
    expect(account.page.kind).toBe("profile");
    account.page = null;
    nextAccountLink();
    expect(account.page).toEqual(accountLink(link(site)));
    receiveAccount(link(site));
    expect(account.waiting).toEqual([{ kind: "delete", value: "17" }]);
    account.page = { kind: "profile" };
    account.manual = code;
    receiveAccount(link(site));
    expect(account.waiting).toHaveLength(1);
  });
});

it("pauses the first online start and resumes only on explicit play or guest", async () => {
  account.page = null;
  const first = beforeOnline("guest");

  expect(account.page).toEqual({ kind: "online" });
  expect(await beforeOnline("guest")).toBe(false);
  finishProfile("cancel");
  expect(await first).toBe(false);
  const retry = beforeOnline("guest");

  expect(account.page).toEqual({ kind: "online" });
  finishProfile("guest");
  expect(await retry).toBe(true);
  expect(await beforeOnline("guest")).toBe(true);
  expect(account.page).toBeNull();
  expect(await beforeOnline("active")).toBe(true);
});
