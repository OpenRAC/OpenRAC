# mpui

The multiplayer menus. Nothing here knows a game: a game fills plain tables or a plain state, and
gets back drawing calls and what the player chose.

There are two parts. `front/` is the online menus as players see them, every screen after the
login. The files beside it read a server's description and hold what the games' own screens and the
match overlays share.

## front/: the online menus

**Start with [docs/port/MULTIPLAYER_UI.md](../../docs/port/MULTIPLAYER_UI.md)**: how a frame works,
how to add a screen, a popup, an option or a command, and how to try it.

- `contract.h`: the C interface. A game fills an `openrac_front_state`, calls
  `openrac_front_frame()` and takes `openrac_front_command`s.
- `front.h`: `Front`, the open screen, the popups and what they keep; the list of screens.
- `screens/`: one file a screen.
- `common.h`, `chrome.h`: names, chat, option lists and popups; the frame, boxes and headings.
- `ui.h`: `Ui`, the controls and the selection. `text_edit.h`: the line being typed.
- `painter.h`, `geometry.h`: drawing, and cutting areas into pieces.
- `theme.h`, `icons.h`, `keys.h`: every colour and measure; the icons; the keyboard's keys.
- `canvas.h`, `input.h`: what a game's drawing and input have to give.

A game's C reaches it through `game/common/include/openrac/mp_front.h`, whose canvas on the native
2D layer is `game/common/lib/mp_front.cpp`. Up Your Arsenal's side is
`game/rac3-pal/host/mp_front*.c`.

## Descriptions, and what the games share

- `description.h`: `Description` and its parts, `parse_description`, `parse_action`: a server's JSON
  (schemas 1 and 2) of texts, limits, screens, columns and Tab order. Up Your Arsenal uses the texts and
  the player limit.
- `model.h`, `skin.h`, `screen_view.h`: a described screen laid out in an area: rows keyed so a cursor
  survives a refresh, the look a game gives, `ScreenView` that takes events and draws. No game opens one
  now.
- `edit.h` keeps selections on character boundaries for both UTF-8 and disc text. `pointer.h` maps
  window fractions to the picture and finds the list line under them.
- `scoreboard.h`: a match's ranking and its pages of eight. `badges.h`, `badge_sheet.h`,
  `badge_masks.h`: the marks of a player's input device and team.

The games' C reaches the descriptions, the touch and the clipboard through
`game/common/include/openrac/mp_ui.h`, implemented in `game/common/lib/mp_ui.cpp`. What a server can
describe and the game's own screens are in
[docs/port/MULTIPLAYER_LOBBY.md](../../docs/port/MULTIPLAYER_LOBBY.md).

## Depends on

`common` (the JSON reader, `Result`), and nanosvg for the icons.

## State and threads

A `ScreenView`, a `Model` and a `Front` are plain objects. There is one `Front`, which
`game/common/lib/mp_front.cpp` keeps; the others belong to the game's binding. Only the game's
thread uses them.

## Errors

`parse_description` returns `Result<Description>`: the message names the first key or value that
breaks the schema, and nothing of a refused description is kept. The rest cannot fail: an event a
screen has no use for comes back not consumed, and the online menus draw whatever state they get.
The contracts log a refused description or an exception as a warning.

## Configuration

None. The description comes from the server.

## Tests

- `mpui_front`: every screen of the online menus draws inside the picture at 4:3 and 16:9, empty
  and full; the screens follow the game's stage; presses in any order and the pointer anywhere
  leave it whole; messages, reports, bans, invitations and talking send the right commands; every
  key a prompt names does what the prompt says.
- `mpui_description`: a full description is read as written; other schemas, bad JSON, unknown keys
  and every limit are refused; actions are the closed set.
- `mpui_screen_view`: a table shows the rows that fit or the spec's; Down scrolls past a page,
  L1/R1 page, Up wraps; the cursor follows its row by key across refreshes; disabled rows refuse;
  an overlay passes unused events to the game; choices step; drawing shows the page, the bar, the
  page count and the marks; long cells are cut to their column.
