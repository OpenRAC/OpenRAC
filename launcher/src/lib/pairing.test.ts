import scan from "jsqr";
import QRCode from "qrcode";
import { expect, it } from "vitest";

import { pairingCode } from "./pairing";

it("only fills a device commitment, never an approval or an external link", () => {
  expect(pairingCode("openrac-pair-v1:123456abcdef")).toBe("123456abcdef");
  for (const text of [
    "123456abcdef",
    "https://example.com",
    "openrac-pair-v1:123456abcdef0",
    "openrac-pair-v1:123456ABCDEF",
  ])
    expect(pairingCode(text)).toBeUndefined();
});

it("reads the device commitment from rendered QR pixels", () => {
  const matrix = QRCode.create("openrac-pair-v1:123456abcdef").modules;
  const width = (matrix.size + 8) * 5;
  const pixels = new Uint8ClampedArray(width * width * 4).fill(255);

  for (let y = 0; y < width; y++) {
    for (let x = 0; x < width; x++) {
      const row = Math.floor(y / 5) - 4;
      const col = Math.floor(x / 5) - 4;

      if (row >= 0 && col >= 0 && row < matrix.size && col < matrix.size && matrix.get(row, col)) {
        const index = (y * width + x) * 4;

        pixels.fill(0, index, index + 3);
      }
    }
  }

  const code = scan(pixels, width, width);

  expect(pairingCode(code?.data ?? "")).toBe("123456abcdef");
});
