import { expect, it } from "vitest";

import { keyboardFor, letters, symbols } from "./playerKeyboard";

it("opens a keyboard on Deck, pad and Android, including Android TV", () => {
  expect(keyboardFor(false, true, false)).toBe("launcher");
  expect(keyboardFor(true, false, false)).toBe("launcher");
  expect(keyboardFor(true, false, true)).toBe("launcher");
  expect(keyboardFor(false, false, true)).toBe("system");
  expect(keyboardFor(false, false, false)).toBe("none");
  expect(new Set(letters + letters.toUpperCase() + symbols + " ").size).toBe(95);
});
