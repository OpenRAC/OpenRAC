# scorecard

The renderer's scorecard: the rule "not worse in any category" as numbers. Two builds play the
same fixed routes, and every row of the new one must be as good as the base's.

The routes are the `scorecard` set of `port/tools/regress/routes.json` (rac1: Novalis, the Blarg
effect field) and `rac2-scorecard` of `routes_rac2.json` (Oozla, Siberius). The hero stands
still and the view is held, and the game runs one tick a frame (`OPENRAC_UNCAPPED`), so each
run of a build draws the same frames.

For each route, mode (Classic, Enhanced) and API, the first build plays once to read the level's
files into the system's file cache (not counted). Then each build plays:

- one **cold** run: empty pipeline cache and empty driver shader cache (NVIDIA and Mesa);
- `--runs` **warm** runs; their medians are the timings, without the first warm run when there
  are more (it holds more memory on both builds);
- two **picture** runs with shots every 300 frames after control, without FSR 3 (its output differs a
  little from run to run, so its own look is checked by eye).

The builds take turns (A B, then B A), so a machine that slowly gets faster or slower counts
against both. Runs use an unlimited frame rate in a 1920x1080 window, and each build has its own
pipeline, driver, cache and data folders under OUT.

```sh
# From the top of OpenRAC, with each build's game data in place (as for regress.py).
python3 port/tools/scorecard/scorecard.py run --build base=../develop/port/build/release \
    --build new=port/build/release --out build/scorecard --game rac1-ntsc --runs 3
python3 port/tools/scorecard/scorecard.py compare build/scorecard/base.json build/scorecard/new.json
python3 port/tools/scorecard/scorecard.py code origin/develop HEAD
python3 -m unittest discover -s port/tools/scorecard -v   # its tests
```

| Row | From | Pass |
|---|---|---|
| runs | each run's exit code and frame count | every run ends the route |
| CPU: render thread, game tick | the frame dump's `render` sections, `game_ms` | at most 2% higher |
| GPU, frame | `gpu_ms`, `frame_ms` | at most 2% higher |
| load, upload | the log's `level N: loaded in` and `uploaded in` lines (reading; sending to the GPU) | at most 5% higher |
| memory | the process's peak resident set; `vk device local allocation bytes` | at most 1% higher; not higher |
| draws | draw calls, triangles, Vulkan draws, descriptor writes | not higher (triangles: at most 0.1%, effects vary them) |
| stutter | cold run: pipelines made after the first frame, worst frame after control (not the first or last), worst frame of the whole level, frames over 100 ms of the level | not higher; worst after control: at most 2% and 2 ms higher; worst of the level and load: 5% and 50 ms (one run each) |
| picture | shots of both builds, pixel by pixel | at most 1.5 times the pixels a build's own two picture runs differ by |
| size | the program and the shader package | not higher |
| code | renderer lines, `is_vulkan()` outside the Vulkan backend (`code`) | lower by the end of Polaris |

`compare` exits 1 when a row is worse, or when the new build lacks a number the base has. Timings come from a real GPU only: run it on the
maintainers' machines, not in the container. Pictures are compared on the same driver only.
