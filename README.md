# Force Commander Revived

*[Leggi in italiano](README.it.md)*

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/xsauroxplayer)

![A Skirmish on Tatooine at 21:9](docs/screenshot.png)

**Star Wars: Force Commander** (LucasArts / Ronin Entertainment, 2000), the 3D real-time strategy game, in English
and Italian, running on Windows 10 and 11. The game was made for Windows 95/98 with Direct3D 7 and two CDs. This
project gives it a new `dinput.dll`, placed next to the unchanged `Focom.exe` of the official 1.1 update: it draws the
game with Direct3D 9 at the resolution of your monitor, fixes the bugs that stop it on today's PCs and lets it run from
its folder without the discs.

## Play

1. Download `ForceCommander-Revived.zip` from the [Releases](../../releases) page and unzip it.
2. Run `ForceCommander\ForceCommander.exe` and choose the language: English or Italiano. Tick "Remember my choice"
   to skip the window next time; `ForceCommander.exe --ask` brings it back.

You don't need to install anything, mount an image or have the CDs, and nothing is written to the registry or outside
the game folder. The intro plays first (Esc skips it), then the game runs in a borderless full-screen window at the
resolution of your monitor. On a wide monitor the battlefield fills the whole screen; menus and the HUD keep their
4:3 shape in the middle.

Default camera keys (they can be changed in the game's options):

| Key | Action |
| --- | --- |
| W / S | camera forward / back |
| A / D | camera left / right |
| Q / E | orbit the camera |
| Z / C | camera up / down |
| G / B | zoom in / out |
| mouse at the screen edges | scroll the view |

## What it fixes

- **Black screen at start.** The game compares the free video memory as a signed number: with 2 GB or more free it
  found no usable video mode and never opened its screen. The memory reported to it is capped at 1 GB.
- **Graphics.** Direct3D 7 is drawn with Direct3D 9 at the size of your monitor (Windows' own Direct3D 7 stops at
  2048 pixels), in a borderless full-screen window or a window.
- **Widescreen** (`widescreen=1`, on by default). The battlefield fills a 16:9 or 21:9 screen with a wider view
  instead of a stretched picture; the terrain at the sides is no longer culled as if the view were 4:3, the cursor
  reaches the screen's sides and the view scrolls there. Menus, the HUD and movies stay 4:3. With `widescreen=0` the
  game is shown 4:3 in the middle of the screen.
- **The CDs.** Both discs and the 1.1 update are in one folder: the disc checks are answered without a disc, and the
  game no longer asks for disc 2.
- **Movies.** The game crashed when the first movie started on screens wider than about 2000 pixels (a line buffer on
  the stack overflowed).
- **Music.** On multi-core processors the music could stop and loop its last second for ever (two threads updated the
  same lock counter without synchronisation).
- **Two languages.** The Italian text is shown when chosen in the launcher, with the matching key assignments.
- **Settings.** The game wrote its settings under `HKEY_LOCAL_MACHINE`, which needs administrator rights on Windows
  10/11: they are kept in `ForceCommander.ini` instead.
- **Unit selection.** The game finds what is under the cursor through a Direct3D 7 feature (clip status extents) that
  the new renderer provides.

Multiplayer (DirectPlay) has not been tested.

## Settings

`ForceCommander.ini`, next to `ForceCommander.exe`:

| Section | Key | Values (default first) | Effect |
| --- | --- | --- | --- |
| `[port]` | `language` | `en`, `it` | the language of the game's text (the launcher writes it) |
| `[port]` | `log` | `1`, `0`, `2` | `ForceCommander.log`: 0 none, 1 problems, 2 more |
| `[launcher]` | `language` | `ask`, `en`, `it` | ask the language at every start, or always start this one |
| `[display]` | `mode` | `borderless`, `window`, `fullscreen` | borderless covers the monitor |
| `[display]` | `width`, `height` | `0`, *pixels* | the game's size: 0 = the monitor (a window: 3/4 of it) |
| `[display]` | `widescreen` | `1`, `0` | the battlefield fills a screen wider than 4:3 with a wider view |
| `[display]` | `renderer` | `d3d9`, `system` | the port's Direct3D 9 renderer, or Windows' own Direct3D 7 (at most 2048 pixels) |
| `[display]` | `vsync` | `1`, `0` | wait for the monitor's refresh |

The game's own settings are in the `[reg:...]` sections of the same file; the players and their saved games are in
`Resource\Players`.

## Building

Needs Python 3, 7-Zip and Visual Studio 2022 with C++. The disc images and the update are not in this repository:
put `Star Wars Force Commander CD1.iso` and `CD2.iso` in the repository folder and the official update
`FocomUpdate1_1.exe` in `downloads\patch11\`, or pass their paths.

```
powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 [-Cd1 "CD1.iso"] [-Cd2 "CD2.iso"] [-Patch "FocomUpdate1_1.exe"]
```

It runs `build.bat` (the DLL and the launcher) and `tools\build.py` (the game folder, read straight from the disc
images; the update is unpacked without running it), then writes `dist\ForceCommander\` and
`dist\ForceCommander-Revived.zip`. For development, `python tools\build.py` and `build.bat` make the game in `game\`.

| Path | Contents |
| --- | --- |
| `wrapper\src\` | the `dinput.dll` sources (C): `main.c` start-up and DirectInput forwarding, `game.c` the patches to `Focom.exe`, `registry.c` the settings in the ini, `files.c` the language and the start-up files, `ddraw7.c` `dd7_ddraw.c` `dd7_device.c` `gpu9.c` DirectDraw and Direct3D 7 on Direct3D 9, `input.c` scripted input for tests, `diag.c` diagnostics |
| `wrapper\ForceCommander.ini` | the default settings |
| `launcher\` | `ForceCommander.exe`, the language launcher |
| `tools\` | `build.py`, `make_dist.ps1`, `play.ps1` and `run_test.ps1` (test runs), `shot.ps1`, `lec_unpack.py` (the update installer), `rpk.py` (the game's packs), `disasm.py`, `ghidra\` export script |
| `NOTES.md` | how the game and the port work, and the findings behind each fix |

## Testing

`tools\play.ps1` starts the game in a window behind your other windows that never takes the focus, driven by commands
appended to `scratch\input.txt` (keys, mouse moves and clicks, waits, screenshots: see `wrapper\src\input.c`):

```
powershell -File tools/play.ps1 -Width 1720 -Height 720 -Seconds 120
Add-Content scratch\input.txt "key ESC"
Add-Content scratch\input.txt "shot menu"
```

Environment variables read by `dinput.dll`:

| Variable | Effect |
| --- | --- |
| `FCR_LOG_LEVEL=n` | log level, overrides `[port] log` |
| `FCR_INPUT=path` | read the commands from this file instead of the real keyboard and mouse |
| `FCR_BACKGROUND=1` | the game window stays behind the others and never takes the focus |
| `FCR_FRAMES_DIR=path`, `FCR_FRAMES=n` | where `shot` saves frames; also save one every n seconds |
| `FCR_MODE`, `FCR_WIDTH`, `FCR_HEIGHT`, `FCR_RENDERER`, `FCR_WIDESCREEN=1` | replace the `[display]` settings |
| `FCR_MUSICLOG=1`, `FCR_INPUTLOG=1`, `FCR_MSGLOG=1`, `FCR_DDLOG=1`, `FCR_XFORMLOG=1` | log the music, the input, the window messages, DirectDraw calls, projections |
| `FCR_TRACE=hex,...` | log the registers and arguments at these code addresses |

## License

The code in this repository is under the [MIT License](LICENSE). Star Wars: Force Commander and its data belong to
their rights holders.

## Support

This project is free. If it is useful to you, you can [buy me a coffee on Ko-fi](https://ko-fi.com/xsauroxplayer).
