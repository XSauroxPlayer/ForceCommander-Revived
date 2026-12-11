# Force Commander Revived: notes

How the game works where the port touches it, and the findings behind each fix. Addresses are those of `Focom.exe`
1.1 (PE time stamp `38d928bc`, the same for every language, from the official update `FocomUpdate1_1.exe`).

## The game

- Discs: CD1 has the program, `forcecommand.rpk` (Ronin PakFile: models, maps, scripts, English text), movies and
  music; CD2 has `Voice Lines.rpk` and the rest of the movies and music. The 1.1 update adds `Focom.exe` and
  `fcv1p1.rpk`. Its installer is a PE with a scrambled cabinet appended (`tools/lec_unpack.py`).
- Layout (the installer's): `Resource\Focom.exe`, `Resource\forcecommand\*.rpk`, `Resource\Movies\*.znm` (Smush),
  `Resource\Music\*.imu` (iMUSE), Miles Sound System, `Smush.dll`, `MSVCP60.DLL`.
- Language: the packs carry English text. The Italian disc adds `Focom Translation` (focom.txt, subtext.txt,
  keyboard.txt, info.pro) and swaps `appname.ini` (loading panel strings).
- Renderer: RE3D on Direct3D 7 (`IDirect3DDevice7`), DrawIndexedPrimitive with user pointers, vertex fog.
- Settings: `HKLM\Software\LucasArts Entertainment Company LLC\Force Commander\v1.0` (Settings\Screen, Settings\Game).

## The port's DLL

`Resource\dinput.dll`: the game imports DirectInputCreateA from it; it forwards DirectInput to the system DLL and, at
load, patches `Focom.exe` in memory (each patch checks the original bytes first) and hooks imports.

- `registry.c`: the registry functions keep keys below the LucasArts key in `ForceCommander.ini` sections
  (`[reg:Force Commander\v1.0\Settings\Screen]`, values `dword:`, `sz:`, `hex:`).
- `files.c`: `Focom.ini` is rewritten without CheckCD; `lang\<language>\Focom Translation` and `appname.ini` are
  mapped into `Resource`. The game finds the translation folder by listing `Resource\forcecommand\*.*`, so
  FindNextFileA adds the folder to that listing; without it neither the text nor `keyboard.txt` (default key
  assignments, action id -> key) loaded, and every key meant action 0, camMoveLeft.
- Disc checks: the volume label check (0x402410) gets the label `FOCOM_1`; the script call "Check CD" at 0x578385 is
  redirected: it answers disc 2 first, then the other disc if asked again within 5 s (the script polls for the disc
  it wants). Every change of the answer reopens the music from the start, as a real disc swap would.

## Black screen: too much video memory

0x732860 lists the driver's modes and keeps one only if w*h*bpp/8 <= free video memory, compared as signed ints:
with 2 GB or more free the value is negative, no mode is valid, the mode choice 0x733cc0 fails and Smush waits for
ever for its first frame. IDirectDraw7::GetAvailableVidMem reports at most 1 GB.

## Renderer: Direct3D 7 on Direct3D 9Ex

`ddraw7.c`, `dd7_ddraw.c`, `dd7_device.c`, `gpu9.c`: IDirectDraw7, surfaces kept in memory, IDirect3DDevice7 with
state shadows translated to a D3D9Ex device on the game window, dynamic textures, render target with a system memory
twin for locks, present with StretchRect. Windows' D3D7 HAL refuses render targets wider than 2048 pixels.

- Mip levels: uploading every level with DISCARD threw away the levels written before; only level 0 discards.
- Picking: the game finds what is under the cursor from clip status extents (0x752a60: SetClipStatus to an empty
  rect, draw the object with D3DRENDERSTATE_EXTENTS on, GetClipStatus). The device projects the vertices of such
  draws and keeps the extents.
- Screen size: 0x667f16/0x667f1e (Size entry 4 of the full-screen mode table), 0x667f6a (window size) and 0x667fbc
  (back buffer size) become the chosen size. Borderless is a popup window covering the monitor.
- Movie scaler 0x68ccb0: a repeated line is written to a ~2040-pixel stack buffer (alloca 0x2044) and copied to the
  screen lines; wider screens overran it. The line goes straight to the first screen line (0x68d2b0, 0x68d44c,
  0x68d342, 0x68d4de). It also writes up to 2 lines past the surface end: surfaces get 4 spare lines.
- The mouse/2D code (0x749b80) takes the pixel shape from GetSystemMetrics(SM_CXSCREEN/SM_CYSCREEN): in a window it
  gets the window's size.

## Music stuck in a loop

iMUSE fills a DirectSound ring buffer from a 20 ms timer (0x6b5560 -> 0x6ae700), skipped while the counter at
0x858df0 is not 0. Lock 0x6ae4e0 (inc) and unlock 0x6ae4f0 (read, dec, write) run on the main thread and on the
timer thread: on several cores an update got lost, the counter stuck at 1 and DirectSound looped its last blocks.
Both jump to interlocked versions.

## Screen shape and widescreen

The engine takes every screen for a 4:3 one: the pixel aspect is width * 0.75 / height (0x73b626, 0x749be6) and the
camera makes its view 4/3 as wide as tall (constants 0x7db7e8 = 4/3, 0x7d9154 = 0.75). Both become the screen's real
shape. The projection builders 0x7714d0 (perspective) and 0x771640 (flat) are called at 0x74ed7d and 0x74edef with the
camera (flag +0x57, size +0x58, near +0x34, far +0x38, pixel aspect +0xf8, rect +0x10c); a stub multiplies the size
argument by aspect * 0.75 when the flag is set (Hor+).

- `widescreen=0` (pillarbox): the game gets a 4:3 client rect (GetClientRect from 0x749bb7/0x749cb7, GetSystemMetrics
  from 0x749b80) and the picture is shown in the middle of the window.
- `widescreen=1`: the battlefield uses the full width. Menu frames still have their sides blacked out (pieces the
  menus keep out of the 4:3 picture); a frame that draws a map tile (FVF 0x152) is a battlefield frame.
- Culling: the camera set-up at 0x7433b5..0x7433f3 computes the frustum half-sizes (x = size at [esp+1c],
  y = pixel aspect * size * h/w at [esp+40]) for the frustum objects 0x784610 (perspective) and 0x7826a0 (ortho);
  the sphere test (0x785fb0 -> 0x782b00) dropped terrain pieces at the sides of a wide view. Both half-sizes are
  multiplied by the same factor at 0x7433f3. Widening the camera's own size instead raced with the per-frame copy of
  the camera parameters at 0x7453d4 (frustums were sometimes built 4:3: holes flickered at the sides). The LOD factors
  at 0x7437a3 (2 * size) stay as they are, the vertical field of view does not change.
- Cursor: the mouse object keeps its range at +0x28..+0x34 (0, 0, 800, 600 units, drawn on the 4:3 part) and clamps x
  at 0x67a313. On the battlefield the range grows by the extra width on each side.
- Edge scrolling is done by the game's scripts (`GameCamPanLeft/Right`, `CameraMouseVel`) when the cursor is within 8
  units of x = 0 or 800, which on a wide screen are the HUD's sides: the cursor skips those bands, and at the screen's
  sides the port posts the camera keys (A, D; W, S at the top and bottom outside the 4:3 part) while the cursor stays
  against the edge. The game reads the keyboard through window messages.
- The jagged fog-coloured horizon seen past a map corner happens in 4:3 too: it is the game's own.

## Testing

The game is deterministic from a given start: the same commands give the same frames, so a change can be compared
exactly. `tools/play.ps1` runs it in the background (`FCR_BACKGROUND`: no activation, bottom of the z-order) with
input from a command file (`FCR_INPUT`, `wrapper/src/input.c`); frames are saved with `shot` (`FCR_FRAMES_DIR`).
Background windows get no sound (DirectSound mutes a window without the focus).
