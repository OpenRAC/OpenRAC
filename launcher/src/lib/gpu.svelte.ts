// Android: the GPU driver packages the launcher keeps and what the device is (OpenracPlugin.kt),
// read once and shared by the renderer and driver chips beside each game.
import { api, type GpuDrivers, onAndroid } from "$lib/api";

export const gpu = $state<{ info: GpuDrivers | null }>({ info: null });

let reading: Promise<void> | null = null;

/** Reads the packages again, or the first time with `once`: a chip that opens reuses that read. */
export function readGpu(once = false): Promise<void> {
  if (!onAndroid) return Promise.resolve();
  if (once && reading) return reading;
  reading = api
    .gpuDrivers()
    .then((info) => {
      gpu.info = info;
    })
    .catch(() => undefined);

  return reading;
}
