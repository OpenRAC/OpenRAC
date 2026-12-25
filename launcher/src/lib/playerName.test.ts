import { render } from "svelte/server";
import { expect, it } from "vitest";

import PlayerName from "../components/PlayerName.svelte";

it("keeps the full name and a separate root tag, even before a recent player is named", () => {
  const row = (name: string, root: string) =>
    render(PlayerName, { props: { name, root } }).body.replace(/<!--[^>]*-->/g, "");

  expect(row("SixteenCharsName", "7f3a".repeat(16))).toMatch(
    /SixteenCharsName <span[^>]*>#7F3A<\/span>/,
  );
  expect(row("Player #ABCD", "abcd".repeat(16)).match(/#ABCD/g)).toHaveLength(1);
  expect(row("Nick", "a0b1".repeat(16))).not.toBe(row("Nick", "a0b2".repeat(16)));
});
