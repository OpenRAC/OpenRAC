# Third-party notices: the launcher

What the launcher takes from others, and under which license. Libraries it
depends on (Tauri, Svelte, serde and the rest) keep their own licenses in
`node_modules/` and Cargo's registry; they are listed in `package-lock.json`
and `Cargo.lock`.

## The games' pictures

Each game's pictures in `public/img/` (`*-bg`, `*-tile`, `*-thumb`) are made by
`scripts/game_art.py` from that game's hero on
[SteamGridDB](https://www.steamgriddb.com), uploaded there by its users; the
script lists each file's link. The art is Sony Interactive
Entertainment's and Insomniac Games' (High Impact Games' for Size Matters and
Secret Agent Clank), shown to name the game the player owns.

## Cartouche

The discs follow [Hakimba/cartouche](https://github.com/Hakimba/cartouche)
(GPL-3.0-or-later, as the launcher): `src/lib/insertion.ts` takes its timings
from cartouche's `insertion.gd`. The disc prints in `public/img/discs/` are
scans from the LaunchBox games database (`images.launchbox-app.com`), the same
ones cartouche uses; `scripts/disc_prints.py` lists each one's link (Secret
Agent Clank's PAL disc is a photo of the disc instead). The art is
Sony Interactive Entertainment's and Insomniac Games' (High Impact Games' for
Size Matters and Secret Agent Clank), shown to name the game the player owns.

## The OpenRAC website

The colours, type, header bar, game cards and progress bar follow
[OpenRAC/openrac-site](https://github.com/OpenRAC/openrac-site) (`src/app/globals.css`,
`src/components/Header.tsx`, `src/components/Progress.tsx`, `src/lib/projects.ts`).
Steam's pictures (`src-tauri/steam/`, made by `scripts/steam_art.mjs`) are
OpenRAC's logo and each game's name set in Audiowide by Astigmatic (SIL Open
Font License, `scripts/fonts/OFL-Audiowide.txt`), as on openrac.dev.
The app icons are
OpenRAC's own: the logo's mark (`src/components/Logo.svelte`) in `--ink-deep` on
the bar's orange, drawn at 1024 px and made into `src-tauri/icons/` and
`public/icon.png` with `tauri icon`; `icon.icns` is `make_macos_icon.py`'s. The
Android icons (`src-tauri/gen/android/app/src/main/res/mipmap-*`) are `yarn tauri
icon src-tauri/icons/android.json -o <dir>`'s `android/` folder: the same icon,
and for Android's adaptive icon `android-foreground.png`, the mark at 55% on
the orange so that the system's mask never cuts it.

```
MIT License

Copyright (c) 2026 OpenRAC contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## The T3SDK launcher

The launcher's design (a Rust side that owns every file and process, a UI
that names jobs from a fixed list, a browser preview backed by a mock, one
job at a time with live output) follows the launcher of
[T3SDK](https://github.com/Veradictus/Thief3-Decomp) for Thief: Deadly Shadows.
Two small helpers are adapted from it: the bounded process probe
(`run` in `core/src/detect.rs`, from its `src-tauri/src/proc.rs`) and the
removal of terminal escape sequences from tool output (`plain` in
`core/src/jobs.rs`, from `strip_escapes` in its `src-tauri/src/tasks.rs`).

```
MIT License

Copyright (c) 2026 The T3SDK contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## ReRAC

The save editor (`core/src/save_edit.rs`) decodes the Ratchet & Clank save from
the game's own code in OpenRAC's decompilations, and checked what each chunk
means against ReRAC's notes on the save (`docs/plan/game_state.md`) and its
game state (`crates/rc-game/src/game_state.rs`), ISC license, which in turn
checked its chunk names against Wrench's `savegame.wtf`. Only facts about the
format were used (chunk ids, sizes and meanings); no code was taken.

## Fonts

Bundled into the app from npm (`@fontsource-variable/inter`), under the
[SIL Open Font License 1.1](https://openfontlicense.org), whose full text ships in
the package's `LICENSE`:

| Font  | Copyright                                                                |
| ----- | ------------------------------------------------------------------------ |
| Inter | Copyright 2016 The Inter Project Authors (https://github.com/rsms/inter) |

## Embree, in the carried probe baker

The game copy an installer carries includes `openrac-enhanced-baker`, the baker of
the Mods tab's Enhanced graphics, which runs on the player's computer over their
own extracted levels. It has [Embree](https://github.com/RenderKit/embree) 4.4.1
built in (Apache License 2.0, Copyright Intel Corporation; on ARM with SSE2NEON,
MIT License). Embree's `LICENSE.txt` and `third-party-programs.txt` are carried
beside it, in `port/build/release/licenses/embree/` of the copy; the details are
in OpenRAC's [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md#embree).

## zxcvbn

The launcher checks recovery password strength with the Rust zxcvbn library.

The MIT License (MIT)
Copyright (c) 2016 Joshua Holmer

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

- qrcode (MIT), https://github.com/soldair/node-qrcode, encodes device link codes.
- jsQR (Apache-2.0), https://github.com/cozmo/jsQR, reads device link codes locally.
- security-framework (MIT or Apache-2.0) provides access to macOS Keychain.
- zbus (MIT) contacts the Flatpak Secret portal.
