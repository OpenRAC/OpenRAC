import type { PlayerView } from "./api";

// Schedule after the request settles. A slow or unreachable hub never accumulates more work.
export function accountWatch(
  queued: boolean,
  read: (action: "refresh" | "watch") => Promise<PlayerView>,
  update: (view: PlayerView) => void,
) {
  let delay = queued ? 5000 : 60000;
  let stopped = false;
  let timer: ReturnType<typeof setTimeout>;
  const check = async () => {
    try {
      const view = await read(queued ? "watch" : "refresh");

      if (!stopped) update(view);
    } catch {
      // The local key remains usable while the hub is down.
    }

    if (!stopped) {
      delay = Math.min(delay * 2, 60000);
      timer = setTimeout(() => void check(), delay);
    }
  };

  timer = setTimeout(() => void check(), delay);

  return () => {
    stopped = true;
    clearTimeout(timer);
  };
}

export const dateTime = (seconds: number) =>
  new Date(seconds * 1000).toLocaleString([], { dateStyle: "medium", timeStyle: "short" });

export function recoveryNotice(v: PlayerView | null) {
  if (!v) return "";

  if (v.state === "revoked") {
    switch (v.reason) {
      case "words":
        return "Your recovery words were used. This device was signed out.";
      case "delayed":
        return "Recovery finished on another device. This device was signed out.";
      case "deleted":
        return "This account was deleted. This device was signed out.";
      case "recovery":
        return "Your account was recovered. This device was signed out.";
      default:
        return "This device was removed from your account and signed out.";
    }
  }

  if (v.ready && v.ready * 1000 <= Date.now())
    return "Another device can finish recovery now. You can still cancel it in Profile.";
  if (v.ready)
    return `Another device requested recovery. You can cancel it in Profile before ${new Date(v.ready * 1000).toLocaleString()}.`;

  if (v.recovered) {
    const when = new Date(v.recovered * 1000).toLocaleString();

    if (v.reason === "words") return `Your recovery words were used on ${when}.`;

    return `Your account was recovered on ${when}.`;
  }

  if (v.blocked * 1000 > Date.now())
    return "Recovery cancelled. Password and friend recovery are locked for seven days.";

  return "";
}
