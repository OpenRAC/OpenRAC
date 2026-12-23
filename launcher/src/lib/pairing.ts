// The QR carries only the short commitment displayed on the new device.
export function pairingCode(text: string): string | undefined {
  return /^openrac-pair-v1:[a-f0-9]{12}$/.test(text) ? text.slice(-12) : undefined;
}

export async function readPairingCode(source: CanvasImageSource, width: number, height: number) {
  const scale = Math.min(1, 1024 / Math.max(width, height));
  const canvas = document.createElement("canvas");

  canvas.width = Math.round(width * scale);
  canvas.height = Math.round(height * scale);
  const ctx = canvas.getContext("2d");

  if (!ctx || !canvas.width || !canvas.height) return;
  ctx.drawImage(source, 0, 0, canvas.width, canvas.height);
  const pixels = ctx.getImageData(0, 0, canvas.width, canvas.height);
  const { default: scan } = await import("jsqr");
  const code = scan(pixels.data, pixels.width, pixels.height);

  if (code) return pairingCode(code.data);
}
