# Texture packs

A texture pack replaces the game's textures with your own pictures, at any
size: an upscaled or repainted set. It works for the levels' textures (the
world, the models, the sky) and for the 2D layer (the HUD, the menus, the
font). Code: [`port/polaris/assets/textures/texture_pack.cpp`](../../port/polaris/assets/textures/texture_pack.cpp);
the launcher's side: [`launcher/core/src/texture_packs.rs`](../../launcher/core/src/texture_packs.rs).

## Where it goes

`<data>/texture_packs/<game id>/`, where `<data>` is the folder the launcher
gives the game (`--data`) and the game id is the port's:

| Game | Game id |
|---|---|
| Ratchet & Clank (PAL) | `rac1-pal` |
| Ratchet & Clank (NTSC-U) | `rac1-ntsc` |
| Going Commando (USA v1.01) | `rac2-ntsc` |
| Going Commando (USA v2.00) | `rac2-ntsc2` |
| Going Commando (Europe) | `rac2-pal` |
| Up Your Arsenal (Europe) | `rac3-pal` |

Every picture in it or in its sub-folders whose name is a texture's hash is
used: a `.png`, `.ktx2` or `.svg` (see [Picture formats](#picture-formats)).
Other files are left alone, and the folders are only for you. The
setting `texture_pack` (on by default, [SETTINGS.md](SETTINGS.md)) turns all
texture packs off; it is the launcher's **Textures** switch beside **Mods**.
`own_texture_pack` turns off only your own pack. `--no-mods` does not turn
texture packs off: pictures never change the game's logic. The log says how
many textures the pack has at the start.

## In the launcher

Your pack is a mod. It is the first row of **Graphics and sound packs** on
**Mods → My mods**, with a switch (the `own_texture_pack` setting), a
remove button (it deletes your pack) and a menu:

- **Share my pack…** saves it as a `.zip`. Pictures that are still exactly the
  game's own are left out (they come from your disc).
- **Replace with a pack…** puts in another pack and keeps the old one as
  `<game id> (before import <date>)`.

To add a shared pack, use **Add a mod** (a file or a drop). It is checked,
another game's pack is refused, and its pictures are added to yours.

**Make your own** opens the steps (Models and textures; on Android a fold):

1. **Save the game's textures while you play.** Switch it on and play. Each
   picture the game shows is saved once.
2. **Make your own pictures.** Edit or upscale a saved picture, keep its file
   name, and put it in your pack (**Open your pack**), in any folder.

Saved pictures go to `texture_dumps/<game id>/` in the launcher's data folder,
not into your pack.

## Export without playing

**Make your own → Models and textures → Interface textures** saves the HUD,
menu, font and effect textures from your disc, with no need to play. They go
into a new folder under `<data>/exports/`, sorted into `Font/`,
`HUD and menus/` and `Effects/`, with the same file names a dump uses.

It works in two steps:

1. **Make** plays the game's test routes once, hidden, and notes which
   textures it draws and where they come from on the disc. This takes a few
   minutes, and **Stop** ends it. You can make one kind at a time; a later run
   adds to the first. The result is `<data>/interface_runs/<id>.json`. It holds
   no game data, only hashes and disc positions.
2. **Export** rebuilds each texture from your disc and keeps it only if it
   matches. This takes about a second.

Available for Ratchet & Clank NTSC-U and PAL, Going Commando NTSC-U and Up Your
Arsenal PAL (its HUD, menus and effects; not its font yet, whose text colours the
game makes as it runs, so they are not on the disc). The game must be set up and its levels ready. A run made by an older port shows as
out of date: make it again. Textures the game draws from code (a fade, a
screen effect) are not on the disc, so they can't be exported.

From the command line:

```
python3 port/tools/interface_runs/run.py run --game rac1-ntsc --out run.json --exe <program> --data <data> --levels <levels> [--kinds font,interface,effects] [--fresh]
openrac-rac1-ntsc --data <data> --interface-export <folder> --interface-runs run.json [--only font,interface,effects]
```

## Making one by hand

1. Dump the textures: start the game with
   `OPENRAC_DUMP_TEXTURES=<folder>`, and play the places you want to cover.
   Every texture the game shows is written once as `<hash>.png`: 16 hex
   digits, the hash of its size and texels as the port converted them. They
   are sorted into folders:
   - `Interface/`: the 2D layer, which the port converts as the game uploads
     it: the HUD (bolt counter, health, the weapon icons), the menus, the
     pause screens and the font. It is one folder: the port cannot tell a HUD
     icon from a menu's picture.
   - `Planets/<planet>/`: the textures a level's scenery and models use, under
     the game's own name of the level (`Oozla`, `Aranos (tutorial)`).
   - `Shared/`: a level's texture that a second planet uses too is moved
     there from the first planet's folder.

   A second run into the same folder writes only what is new, and still moves
   textures to `Shared/`.
   Fully transparent uploads are omitted only when the draw's texture function
   and source-over blend make their colours invisible. Unknown draw states,
   RGB-only textures and blank animation frames are kept. Texture hashes and
   replacement names are unchanged.
2. Edit or upscale the pictures you want. Keep the file name. Any size works:
   the game samples a replacement over the same area as the original.
3. Put the edited files in `<data>/texture_packs/<game id>/`, in any folders,
   and start the game.

Leave out the pictures you did not change: an unchanged copy only costs memory.

**Key icons.** On the keyboard and mouse, the game's button icons show your
keys. They are drawn into the font, but the font is still found by its file as
the game made it, with the keys drawn over your picture.

Letters, digits and the signs the font has (`- = + / \ ; , . '` and the
backquote; `\` is `/` mirrored, `=` two `-`) come straight from your picture
of the flat font (`ec5ea9d925c138f8.png` in rac1). Edit the font and the keys
follow, colours included. A grey edge is added after each letter.

The rest comes from one picture, `Interface/3df8f8168d0a7163.png` (224 x 64),
at the font's own size: one square of 16 x 16 texels a glyph, a cell of the
font.

| Row | Glyphs |
|---|---|
| 1 | the signs the font has not, such as `[`, `]`, `#` and `*` |
| 2 | return, shift, backspace, space, and the arrows (up, right, down, left) |
| 3 | the mouse (alone, then left, right, middle and side button lit), and the wheel's ways (up, right, down, left) |
| 4 | the key plates, 24 x 16 each: wide, then narrow |

Any size with the same shape works. Alpha 128 is opaque. A square you leave
fully clear, or as it was dumped, looks as it does without a pack. A plate you
draw takes the place of the game's plate.

A pack with the older picture of all key icons (`727338c69845d62e.png`,
672 x 352, letters too) still works: it is used when the pack has no
`3df8f8168d0a7163.png`.

In UYA the letters and digits come from its narrower font picture (the one
with the letters). Its signs are the port's, so row 1 of the dump holds them
all. The narrow plate is the left 16 columns of its box.

**The map.** The pause menu's map (rac1, rac2) shows the places you have been
in yellow and the rest in gray. The game makes a new map picture each time you
explore, so the dump does not write it. It writes the level's two full maps
instead: one all gray, one all yellow, both in `Interface/`. Replace either or
both. The game then takes each texel from your yellow map where you have been,
and from your gray map elsewhere. Give both the same size.

**Compare with the game.** The Texture pack switch in the menu's Developer tab, or its key (Ctrl+F2; change it in the same tab), hides and shows the pack. The HUD, menus
and font change at once; world textures change at the next level.
Textures the game makes while it runs (a fade, an animated screen) change from
frame to frame, so each frame is a texture of its own; replacing those is not
useful.

## Picture formats

Use only formats that work on every GPU:

| Format | Use it for |
|---|---|
| `.png` | Anything. Works in every version of the port. |
| `.ktx2` | Big packs. Basis Universal (UASTC or ETC1S), or plain RGBA8. |
| `.svg` | Sharp, simple art: HUD icons, text, logos, menu parts. |

**KTX2.** The game turns a Basis KTX2 into what the GPU reads: BC7, else
ASTC 4x4, else RGBA8. BC7 and ASTC use a quarter of the GPU memory of a PNG.
Metal uses RGBA8 for now. The log line `texture pack KTX2 pictures kept as`
tells you which one is used.

World and model textures need mip levels in the file, or they stay RGBA8.
Make files like this:

```
basisu -ktx2 -uastc -mipmap 0123456789abcdef.png
```

UASTC looks best; ETC1S makes the smallest file. A KTX2 may be up to 8192
texels a side and 4096 x 4096 in all. BC1-BC7, ASTC and ETC2 files are refused
because only some GPUs read them.

**SVG.** The game draws it at eight times the texture's size (four to six
times for big textures, at most 4096 a side). Texels it leaves clear take the
colour of the nearest drawn texel, so its edges blend without a dark fringe.
In the HUD and menus, a picture bigger than its texture is averaged over each
screen pixel. So an SVG looks as if it was drawn at the size you see. Give it
the texture's shape (the same `viewBox` ratio). Shapes, fills, strokes,
gradients, blur, masks, text and pictures kept inside the file (PNG or JPEG,
as Inkscape embeds them) are drawn. Hidden objects are not. Mesh gradients are
not drawn: turn that object into a picture (Inkscape: Edit > Make a Bitmap
Copy) and delete the mesh. Links to other files and scripts are not read, and
the launcher refuses an SVG that has them. A group's or layer's opacity
applies to all of it. Up to 16 MB. Not for photos or painted textures.

**SVG text.** Put the fonts your SVGs use in the pack's `fonts/` folder, as
`.ttf` or `.otf` files. Name each file after the `font-family` the SVG uses:
`font-family:SimianDisplay` needs `fonts/SimianDisplay.ttf`. Text whose font
is not there uses Inter. Only share fonts whose license allows it. Up to 64
fonts, 16 MB each.

**SVG transparency.** The game's textures use alpha 0 to 128, and 128 is
opaque. So an SVG's full opacity becomes 128, and 50% becomes 64. Draw the SVG
as it should look. A few textures want alpha above 128 (brighter blends). For
those, add `data-max-alpha` to the `<svg>` tag, with the alpha that full
opacity should give, from 0 to 255:

```xml
<svg data-max-alpha="255" viewBox="0 0 64 64" ...>
```

In Inkscape: Edit > XML Editor, select the top `svg` node, and add the
attribute.

**Size and speed.** The game reads each picture from disk once. A level's
pictures are read while it loads, several at a time. HUD, menu and effect
pictures are read in the background from the start, smallest first, and kept
in memory (up to 1 GB, 512 MB on Android). A HUD or menu picture past that is
read the first time it shows, in the background: the original shows for a few
frames until it is ready, so the game never waits for it. The game remembers
which pictures were HUD, menus or effects (in its cache folder), and from the
next run reads ahead only those. Keep HUD pictures no bigger than they need to
be, and keep level pictures in a `Planets/` folder (as the dump does), so the
first run does not read them ahead too. A replaced font is drawn as
the picture is, without the sharpening the game gives the original font.

**Several formats for one texture.** The game tries SVG, then KTX2, then PNG.
If one cannot be read, it uses the next. Keep a PNG beside an SVG or KTX2 so
older versions of the port still work.

## A pack's .zip

A shared pack is a `.zip` of the pack folder's contents, folders kept, with
`openrac-texture-pack.json` at its top:

```json
{ "format": 1, "game": "rac2-ntsc", "name": "Crisp HUD", "textures": 120, "madeWith": "OpenRAC launcher 0.10.1" }
```

The launcher accepts a `.zip` without the manifest, and one whose contents
sit in a single folder of their own. It refuses one whose manifest names
another game, a file outside the `.zip`'s folder, a link, a picture not named
by a texture (except an animation's frames, in a folder named by a texture),
two pictures of one format for one texture, an animation and a still picture
for one texture, a file that is not the picture its name says, a KTX2 that only
some GPUs read, and an SVG with a script or a link. Fonts in `fonts/` are
kept. Other files (a readme) are left out. Adding a texture replaces all of its pictures in your pack.

## PCSX2 packs

On desktop, open **Mods > My mods**, then **Import** beside **Your texture
pack**, and choose **A PCSX2 texture pack (folder)**. Select the extracted
pack's `textures` folder, the matching disc-serial folder, or its
`replacements` folder. The game reads the pictures straight from that folder.

On Android, choose **A PCSX2 texture pack (.zip)** in the same menu and pick
the pack's `.zip`. The launcher unpacks only the pictures for this disc into
the app's files (extra mipmap levels are left out). Unpack a `.7z` or `.rar`
pack and zip it first.

The pack then has its own row, like a mod: a switch, its name and how many
textures it has. Its remove button forgets the folder on desktop (your files
stay) and deletes the unpacked copy on Android. Adding another pack takes
its place. The **Textures** switch beside **Mods** on Games turns all texture
packs on or off.

The launcher checks the pack when you pick it. It refuses a pack made for
another disc serial and a pack with no picture OpenRAC can use, and it tells
you how many pictures it cannot use yet. After a game, it reads the game's log
and tells you when the pack replaced nothing (for example, a pack made for
another version or region).

For a game started outside the launcher, set `OPENRAC_PCSX2_TEXTURE_PACK` to
the `replacements` folder. A PCSX2 pack is loaded only from an explicitly
selected folder. Clearing the selection disables it from the next game start.

OpenRAC works out the same names PCSX2 does: for 4-bit and 8-bit textures
with a palette, and for 16, 24 and 32-bit textures without one. A 16 or 24-bit
name also holds TEXA, so it must match the game's. Region names (`-rWxH`)
match the part of a texture a draw limits itself to with CLAMP. The picture
is put over that part, and the rest of the texture stays as it is.
Old 8-bit names with the source rectangle (`-r<hex>`) are crops. Crops are
placed back in the interface atlas, so a crop changes only its rectangle.
OpenRAC loads PNG and DDS replacements (DXT1, DXT3, DXT5, and 32-bit RGB/RGBA).
A picture the cache lacks is read on another thread, and the original shows until it is
ready (setting `pcsx2_pack_background`, on by default). The game remembers the pictures that
showed while playing (HUD, menus, effects) in its cache folder, and reads them ahead at the
next start, up to 1 GB (512 MB on Android), so they show at once. A frame sends up to 16 MB
of new pictures to the GPU (4 MB on Android), or one bigger picture alone; the rest follow
in the next frames. The cache gets the device's memory less 3 GB on Android (4 GB on
desktop), at most a quarter of it (half on desktop). It shrinks when less than 2 GB of memory
is available, down to 256 MB (512 MB on desktop). `pcsx2_pack_precache`
fills it at the start, smallest files first. Both switches are also in the Developer tab.
When the cache is full the log says so once: a DDS (DXT) pack takes 4 to 8 times less memory
than PNG.
Regular OpenRAC texture packs take priority. Mip level files (`-mip1`) are
not needed: the game makes its own. A region that reaches past the texture's
edge, depth formats, and movie frames keep the original textures. Some older level exports lost raw palette alpha values above
`0x80`. If a matching level texture is skipped, re-export the levels to
preserve those values.

## Animated textures

A replacement can move: a few pictures shown one after another, like a flip
book. The game's own moving textures can be found in a dump, and any texture,
moving or not, can be given frames of your own.

### How the games move their textures

The games make a texture move in four ways. Only the first two can be replaced,
frame by frame.

- **Frames swapped in turn.** The game has a few separate pictures and shows
  them one after another in the same place. Each frame is a texture of its own,
  with its own name in a dump.
- **Colours cycled.** The picture stays the same and only its colours change
  (its palette). The port sees a new texture for each set of colours, so each
  step again has its own name.
- **Scrolling.** The same picture slides across a surface (water, conveyor
  belts). It is one texture, so replacing it replaces it everywhere it slides;
  there are no frames to replace.
- **Made while the game runs.** Fades, the picture drawn into a screen (the
  vendor's screen, the ship's cockpit display) and other textures the game
  draws itself change every frame. They cannot be replaced reliably. Dumps
  skip the interpolated effects in Ratchet & Clank from their first frame,
  including Kerwan and Gaspar. In the 2D layer, if a place gets a new texture
  on almost every tick for about a second, the dump drops those first frames
  and skips subsequent ones.

Examples from Going Commando (NTSC-U):

- Frames swapped: the ship's 18 paint jobs are separate textures the game
  loads over the ship's (one at a time, picked in the Ship Shack, not
  animated). Among the effects, a dump of Maktar (level 2) found two effect
  textures that each alternate with a second picture of the same size, held
  for several ticks each (`Animated/6c69a5b16d5290e5/` and
  `Animated/73172b9529f8c4b4/`).
- Colours cycled: the effects' and particles' pictures are 256-colour images
  with their palette in the game's memory, so a palette the game changes
  gives a new texture each time. A dump of levels 0 to 13 found none doing it
  while standing at the start.
- Scrolling: the sea (levels 6, 8, 11, 13, 16 and 18), the water sheets,
  the waterfalls and the scrolling light bands are drawn with moving texture
  coordinates over one texture.
- Made while the game runs: the Fizzwidget cockpit display (a picture drawn
  into a texture each tick), the vendor's item previews and the fades.

### Finding the frames in a dump

When you dump textures (see [Making one by hand](#making-one-by-hand)), the
port watches each place a texture is drawn (a spot of the HUD, an effect). When
one place shows the same few pictures in turn, twice over, each for at least
two ticks, it writes all of them together into the dump's `Animated` folder:

```
dump/
  Animated/
    3f2a91c07be45d10/      named after one of its frames
      3f2a91c07be45d10.png
      8c01d2e6a9f3b744.png
      e19b07c3d5a26f80.png
      order.txt            the frames, in the order the game shows them
```

The pictures keep their texture names, so each one is still a texture of its
own: a picture named by a hash is always replaced on its own, wherever it lies
in a pack. The folder only tells you they belong together. Effects' and
particles' textures, which the port makes from the game's memory, go into
`Shared/`.
The log says what changed between them: `texels of their own` (frames swapped
in turn) or `the same texels with new palettes` (colours cycled).

### Making your own animation

Any texture can be animated, whether the game moves it or not. Make a folder
in your pack named after the texture (its 16 hex digits, without `.png`), and
put the frames in it, numbered from `0001.png`. A folder counts as an
animation only when it holds such numbered pictures; pictures named by a hash
in it are still textures of their own:

```
texture_packs/<game id>/
  3f2a91c07be45d10/
    0001.png
    0002.png
    0003.png
    0004.png
    animation.json         optional
```

`animation.json` says how fast and how the frames play. Both settings are
optional:

```json
{ "fps": 12, "mode": "pingpong" }
```

- `fps`: frames a second. Without it, 10.
- `mode`: `loop` (start again from the first frame, the default), `pingpong`
  (play backwards to the first, then forwards again) or `once` (stop on the
  last frame).

Instead of a folder, an animated GIF named after the texture works too
(`3f2a91c07be45d10.gif`). Its own frame delays are used.

Some rules:

- All frames of one animation must be the same size. When they are not, the
  log says which frame differs and the texture is not animated (a still
  `<hash>.png` beside it is used if there is one).
- The frames can be any size, as still replacements can.
- The frames follow the game's clock, not the wall clock: they stop when the
  game is paused, and run at the same speed at 30, 60 or 240 frames a second.
- An animation starts when its texture is first drawn.
- Frames are shown one at a time, never blended into each other.
- The frames of all animations together may hold up to 256 MB. An animation
  past that shows only its first frame; the log says so, and gives the total
  each time an animation is read.

### Worked example: a blinking bolt icon

1. Start the game with `OPENRAC_DUMP_TEXTURES=<folder>` and play until the
   bolt counter shows on the HUD (pick up a few bolts).
2. Quit and open the dump folder. Look in `Interface/` for the bolt icon. Say it is `5d0c7a1b2e3f4a96.png`.
3. In your pack folder, make a folder `5d0c7a1b2e3f4a96`.
4. Make four pictures from the icon: copy it into an image editor and save
   four versions, for example the icon brighter and brighter, as `0001.png`,
   `0002.png`, `0003.png` and `0004.png` in that folder.
5. Optionally add `animation.json` with `{ "fps": 8, "mode": "pingpong" }`.
6. Start the game. The log says
   `texture pack: 5d0c7a1b2e3f4a96.png animated, 4 frame(s) of 32x32` when the
   icon is first shown, and it pulses. Pause the game and it holds still.
