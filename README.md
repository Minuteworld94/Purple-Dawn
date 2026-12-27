# Purple Dawn

**A native PC port of *The Legend of Spyro: Dawn of the Dragon*, with extra PC options.**

<!-- TEMPLATE: put a screenshot in docs/media/ and show it here, for example:
![Purple Dawn](docs/media/purple-dawn.png) -->

Purple Dawn is built on [XDD0043's Dawn of the Dragon decompilation](https://github.com/XDD0043/dotd-decomp). The decompilation rebuilds the PS3 game's code so it runs natively on Windows (no
emulator). Purple Dawn adds the options from my Xbox 360 recompilation of the game, including the Xbox 360
version's own save screen and button prompts.

> **This recomp is made with claude with bugtesting, feature suggestions and overall guidance done by me.**
> if you have a problem with that, **ignore this project.** I will not tolerate outrage about AI usage in
> **any form** and issues pertaining to this will be swiftly closed.

> **No game files are included.** You need your own copy of the PS3 game (**BLUS30205**, USA). you also need the 360 iso if you want the official 360 button prompts.

## Features

All of these are in the game's own menus: **pause → Options → SELECT** (Xbox controller: **Back / View**, keyboard:
**Space**) opens **PC Settings**.  It works from the main menu's Options too. Every option starts as the original game
does it, and changes are saved to `dotd.ini`. Left / Right changes an option straight away; for **Resolution** and
**Screen shape**, pick one with Left / Right and press **Cross (A)** to switch to it on the spot, no restart. I will be looking into porting these options into the game menus like my recompilation.

| Option | What it does | Default |
|---|---|---|
| **Button prompts** | PS3, Xbox 360 or Claude button pictures in the menus, tutorials and quick-time events. Xbox 360 is the 360 version's own pictures, read from your Xbox 360 copy of the game (see [Xbox 360 button prompts](#xbox-360-button-prompts)); without it Xbox 360 is greyed out. Claude is Xbox-style look-alikes drawn by the port | PS3 |
| **Save screen** | PS3 (saves straight away) or Xbox 360 (the 360 version's screens: "Do you want to save your game?", five save slots with chapter, progress and play time, overwrite and erase), at save points and in Load game | PS3 |
| **Lock-on camera** | In a fight, R3 locks the camera on the nearest enemy; R3 again lets go | Off |
| **Draw distance** | Original, or Max: far objects, grass and props stay visible instead of fading out | Original |
| **Bloom** | The glow around bright things, on or off | On |
| **Motion blur** | On or off | On |
| **Screen shape** | Standard (16:9), Ultrawide (21:9) or Super ultrawide (32:9). The 3D view gets wider and the health bars and menus move out to the screen's edges; videos and the main menu's background stay 16:9 with black bars at the sides. It sets the resolution to the wide size (for example 2560x1080 or 3440x1440) and switches the moment you press Cross (A). On a 16:9 screen the picture shows with black bars above and below. Online co-op stays 16:9 | Standard |
| **Display** | Full screen or window, resolution, VSync, frame rate, anti-aliasing, FPS counter | |

From the decompilation: any resolution, MSAA / FXAA, unlocked frame rate, gamepads with no setup, keyboard controls,
and two-player co-op.

**Smooth 60 fps:** Purple Dawn also removes the small hitches. Music is read in the background instead of all at once,
a level's textures and models are prepared while its loading screen is still up (about a quarter of a second more of
it), and the shader preparation at start-up is spread over many frames. On the test PC (RTX 3080, Ryzen 9 7900X, 4K,
MSAA 2x) no frame of play went over 16.7 ms in the first area and ten more levels. The first start after installing or
after a graphics driver update builds the shaders from scratch: about 15 seconds at the main menu with some slow frames.

<!-- TEMPLATE: add more screenshots or a short video here. -->

## Download and play

1. Download the latest `PurpleDawn-...-windows-x64.zip` from
   [Releases](https://github.com/Minuteworld94/Purple-Dawn/releases).
2. Unzip it anywhere.
3. Double-click **`launcher.cmd`**.
4. Click **Game:** and pick your game: the disc dump's folder (the one holding `PS3_GAME`), or a decrypted `.iso`.
5. Click **Start**.

The launcher also has the graphics options and **Controls...** (keyboard keys).

**Your game dump:** a BLUS30205 (USA) disc dump. The disc's encrypted `EBOOT.BIN` is enough; RPCS3 is not needed.
An encrypted (redump-style) `.iso` must be decrypted with its disc key first, or use a folder dump. Game files are
only ever read.

**If Windows says `MSVCP140.dll` or `VCRUNTIME140.dll` is missing:** install Microsoft's
[Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).

### Xbox 360 button prompts

These are the Xbox 360 version's own pictures, so they can't be included: the launcher reads them from your own copy
of the Xbox 360 game (optional).

1. In the launcher, click **Xbox 360 game...** (in the Game box).
2. Pick the Xbox 360 disc image (`.iso`), or the folder of its files (the one holding `default.xex` and `Data`).
3. The launcher reads the pictures once and keeps them in `xbox360_icons.bin` next to `dotd.exe`. The disc image is
   only read.
4. In the game, open PC Settings and pick **Xbox 360** under **Button prompts**.

Without the Xbox 360 game, **Claude** gives Xbox-style look-alike pictures instead.

## Controls

Gamepads work with no setup and can be plugged in or out at any time. Playing alone, any connected pad controls the
game. In **2 Players**, the first pad is player 1 and the second is player 2; a pad unplugged and plugged back in keeps
its place. Pads also work while the game window is not the focused window.

Keyboard (RPCS3's default layout): **Enter** START, **X** cross, **C** circle, **Z**
square, **V** triangle, **WASD** move, **arrows** d-pad, **Q / E** L1 / R1, **R / T** L2 / R2, **Space** SELECT.
Change them in the launcher's **Controls...** or with `key_<button>` lines in `dotd.ini`.

In the game: **F11** (or Alt+Enter) full screen, **F3** steps MSAA, **F2** switches the 60 fps cap.

## Settings file

`dotd.ini` (next to `dotd.exe`) holds every setting. PC Settings and the launcher write it for you. See
[`dotd.ini.example`](dotd.ini.example) for every line, for example:

```ini
button_prompts = xbox360
save_screen = xbox360
lockon_camera = 1
draw_distance = max
bloom = 0
motion_blur = 0
```

## Build from source

Requires Windows, CMake 3.25 or newer, Ninja, and Visual Studio (or the free Build Tools) with the C++ tools. The
simplest way: double-click `launcher.cmd` and click **Build**. It offers to install what is missing, and downloads
the SDL and FFmpeg source archives itself, each checked by SHA-256.

By hand, from an x64 Visual Studio developer command prompt:

```sh
cmake --preset windows-msvc
cmake --build --preset windows-msvc-release
```

The game is `build/windows-msvc/Release/dotd.exe`. See [thirdparty/README.md](thirdparty/README.md) for the
dependencies. For **Room Code** online co-op, install Git for Windows before building (the WebRTC sources are
fetched with it).

Purple Dawn's own code is in [`src/spyro_port/`](src/spyro_port); every change to the decompilation's code is marked
`[spyro port]`. The feature tests are in [`tests/spyro_port/`](tests/spyro_port) (they need the game).

## Known issues

<!-- TEMPLATE: keep this list current. -->
- The Xbox 360 save screen's messages are in English only (the 360 version's own texts are stored compressed).
- The Xbox 360 save screen and the lock-on camera are off during online co-op.
- In the game's Yes / No boxes, Circle (B) does not choose "No": move to "No" and press Cross (A). The original game
  does the same.
- The release zip is built without Room Code online co-op (Direct IP co-op is in it). Build from source with Git
  installed for Room Code.
- The decompilation's web and Android builds are still in the source, but have not been tested with Purple Dawn's
  changes.

## Credits

- **XDD0043** for the [Dawn of the Dragon decompilation](https://github.com/XDD0043/dotd-decomp) this port is
  built on.
- **Minuteworld94** for Purple Dawn and the Xbox 360 recompilation its options come from.
- **Étranges Libellules** for the original game and its **K/Kal engine**, and **Sierra Entertainment** for
  publishing it.
- **AdrienTD** for [XXL-Editor](https://github.com/AdrienTD/XXL-Editor) and
  [elbtools](https://github.com/AdrienTD/elbtools), which helped explain the engine's classes and file formats.
- **Criterion Software** for **RenderWare 3.7.0.2**, the
  [SIGMA source archive](https://github.com/sigmaco/rwsrc-v3.7.0.2) maintainers, and **aap and contributors** for
  [librw](https://github.com/aap/librw).
- **OSome Studio / Microids** and the original **Étranges Libellules** developers for the *Asterix & Obelix XXL 2*
  Mac debug symbols used to recover original engine names.
- **clienthax** for [Ps3GhidraScripts](https://github.com/clienthax/Ps3GhidraScripts), and **ps3dev / PSL1GHT
  contributors** for the [open PS3 SDK references](https://github.com/ps3dev/PSL1GHT).
- **SDL** and **FFmpeg** contributors for the native platform, video, and audio dependencies.

See [the full credits](docs/CREDITS.md) for the decompilation's other tools and references.

## Legal

Purple Dawn is a fan project. It is not affiliated with or endorsed by Activision, Sierra Entertainment, Étranges
Libellules, Sony or Microsoft. *Spyro* is a trademark of Activision. This repository contains no game data: you need
your own copy of the game. Third-party licences: SDL3 (zlib) and FFmpeg 7.1.2 (LGPL-2.1-or-later), see
[thirdparty/README.md](thirdparty/README.md).
