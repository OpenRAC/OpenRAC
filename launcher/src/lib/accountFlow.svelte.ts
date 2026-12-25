// The sign-in's steps (PlayerAccount.svelte shows them): which screen is open, what was typed on it
// and what the core answered. The core decides (core/src/player/); a screen only asks.
import {
  account,
  type AccountLink,
  type AccountPage,
  finishProfile,
  manualSignIn,
} from "./account.svelte";
import { api, ask, errorText, type PlayerView } from "./api";
import { toast } from "./app.svelte";

export type AccountScreen =
  | "welcome"
  | "words"
  | "check"
  | "passphrase"
  | "name"
  | "migrate"
  | "unlock"
  | "return"
  | "recover"
  | "pair"
  | "backup"
  | "profile"
  | "devices"
  | "website"
  | "approve"
  | "delete";

/** The profile's tabs. All but the first come from the hub (Social.svelte). */
export const PROFILE_PARTS = [
  { key: "profile", label: "Profile" },
  { key: "friends", label: "Friends" },
  { key: "players", label: "Players" },
  { key: "clan", label: "Clan" },
  { key: "servers", label: "Servers" },
  { key: "recovery", label: "Recovery" },
] as const;

export type ProfilePart = (typeof PROFILE_PARTS)[number]["key"];

export type SocialPart = Exclude<ProfilePart, "profile">;

/** Making a player: the screens that share what was typed, so Back loses nothing. */
const SETUP: readonly AccountScreen[] = ["words", "check", "passphrase"];

/** The passphrase that opens the key on this device (core/src/player/vault.rs). */
export const PASSPHRASE_LENGTH = 12;

const blank = () => ({
  passphrase: "",
  extra: "",
  repeated: "",
  password: "",
  phrase: "",
  answers: ["", "", ""],
  code: "",
});

/** Where a player stands decides which screen the dialog opens on. */
function home(view: PlayerView): AccountScreen {
  switch (view.state) {
    case "active":
      return "profile";
    case "locked":
      return "unlock";
    case "revoked":
      return "return";
    default:
      return "welcome";
  }
}

export class AccountFlow {
  screen = $state<AccountScreen | null>(null);
  view = $state<PlayerView | null>(null);
  busy = $state(false);
  error = $state("");
  /** What a profile tab just did (Social.svelte), said in the foot. */
  said = $state("");
  form = $state(blank());
  name = $state("");
  /** A name from the website: it is linked with its password once the key is there. */
  oldAccount = $state(false);
  /** The recovery words, only until the three asked for are right. */
  words = $state<string[]>([]);
  /** The website account a deletion link names. */
  accountId = $state("");
  /** Opened by Play online: the game starts once the player is signed in or stays a guest. */
  readonly online: boolean;
  /** What a website link asked for, waiting for a signed-in player. */
  #intent: AccountLink | null;

  constructor(page: AccountPage) {
    this.online = page.kind === "online";
    this.#intent = "value" in page ? page : null;
  }

  readonly active = $derived(this.view?.state === "active");

  async open() {
    await this.run(this.online || this.#intent ? "state" : "refresh");
  }

  show(page: AccountScreen | "home" | null) {
    const next = page === "home" ? this.view && home(this.view) : page;

    this.error = "";

    if (!next || !SETUP.includes(next)) {
      this.form = blank();
      this.words = [];
    }

    this.screen = next;
    if (!next) finishProfile("cancel");
  }

  /** The step before this one, or null on the first. */
  readonly previous = $derived.by<AccountScreen | "home" | null>(() => {
    switch (this.screen) {
      case "check":
        return "words";
      case "passphrase":
        return "check";
      case "words":
      case "devices":
      case "website":
        return "home";
      case "name":
        return this.view?.name ? "home" : null;
      case "migrate":
        return "name";
      case "recover":
      case "pair":
      case "backup":
        return "return";
      case "return":
        return this.view?.state === "revoked" ? null : "home";
      default:
        return null;
    }
  });

  back() {
    if (this.busy) return;

    if (!this.previous) this.close();
    // The core forgets the words with the unfinished key: the next ones are new.
    else if (this.screen === "words") void this.run("lock");
    else this.show(this.previous);
  }

  close() {
    if (this.busy) return;
    if (this.screen === "approve") void this.run("decline", null);
    else if (this.view?.state === "setup" || this.view?.code) void this.run("lock", null);
    else this.show(null);
  }

  /** Asks the core for `action`, then opens `page`. */
  async run(action: string, page: AccountScreen | "home" | null = "home", value = "") {
    if (this.busy) return;
    this.busy = true;
    this.error = "";
    const { form } = this;

    try {
      const response = api.playerAccount({
        ...(action === "website" && this.#intent?.kind === "login"
          ? { origin: this.#intent.origin }
          : {}),
        ...(action === "delete" || action === "claim" ? { device: this.view?.device } : {}),
        action,
        value,
        ...(["answers", "confirm"].includes(action) ? { answers: [...form.answers] } : {}),
        ...(["unlock", "recover", "finish", "confirm"].includes(action)
          ? { passphrase: form.passphrase }
          : {}),
        ...(action === "migrate" ? { password: form.password } : {}),
        ...(["confirm", "recover"].includes(action) ? { extra: form.extra } : {}),
      });

      form.password = "";
      const next = await response;

      // Only a yes: the words asked for stay as they are.
      if (action === "answers") {
        this.show(page);

        return;
      }

      if (next.state !== "setup" && !next.website) account.view = next;
      this.view = next;
      this.name = next.name;
      if (action === "create") this.words = next.words;

      if (this.online && next.state === "active" && page === "home") {
        if (next.message) toast(next.message);
        finishProfile("play");

        return;
      }

      // A key restored at startup can be ready before its name arrives. Both link checks read the live profile.
      if (this.#intent && next.state === "active" && (action === "state" || next.name)) {
        const link = this.#intent;

        if (action !== "website" && action !== "linked") {
          this.busy = false;
          if (link.kind === "login") await this.run("website", "approve", link.value);
          else
            await this.run(
              "linked",
              link.kind === "rename" ? "name" : "delete",
              link.kind === "delete" ? link.value : "",
            );

          return;
        }

        if (link.kind === "rename") this.name = link.value;
        if (link.kind === "delete") this.accountId = link.value;
        this.#intent = null;
      }

      if (action === "approve") toast(next.message);
      if (action === "decline") account.manual = "";
      this.show(page);
    } catch (e) {
      if (action !== "unlock" && action !== "system") this.#intent = null;
      if (action === "website" || action === "approve") account.manual = "";

      if (!this.view) {
        toast(errorText(e), "error");
        this.show(null);
      } else {
        if (!this.screen || action === "approve") this.show("home");
        this.error = errorText(e);
      }
    } finally {
      this.busy = false;
    }
  }

  /** The words were right: the key is saved, then named. */
  confirm() {
    return this.run("confirm", this.oldAccount ? "migrate" : "name");
  }

  checkWebsiteCode() {
    return this.run("website", "approve", manualSignIn(this.form.code));
  }

  /** The first name can wait: the player goes by their key's tag until then. */
  later() {
    if (this.online) finishProfile("play");
    else this.show("profile");
  }

  async playGuest() {
    if (this.busy) return;
    this.busy = true;

    try {
      if (this.view?.state === "setup" || this.view?.code || this.active)
        account.view = await api.playerAccount({ action: "lock" });
      this.form = blank();
      finishProfile("guest");
    } catch (e) {
      this.error = errorText(e);
    } finally {
      this.busy = false;
    }
  }

  async removeDevice(device: string) {
    if (await ask("Remove this device? It will need a new code to play again.", "Remove device"))
      await this.run("revoke", "devices", device);
  }

  async deleteAccount() {
    if (
      await ask(
        "Delete your account and stats? Your name stays reserved for 30 days. This can't be undone.",
        "Delete account",
      )
    )
      await this.run("delete", "home", this.accountId);
  }

  /** The launcher's own watch read the profile again (accountWatch.ts). */
  follow(current: PlayerView | null) {
    if (this.busy || !current || !this.active || current.device !== this.view?.device) return;

    if (current.state === "revoked") {
      this.view = current;
      this.show("home");
    } else if (this.screen === "profile" && current.state === "active") this.view = current;
  }
}
