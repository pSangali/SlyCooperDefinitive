<p align="center">
  <img src="docs/img/capa-mesa-city.jpg" alt="Sly Cooper and the Thievius Raccoonus: Definitive Edition, a native Windows port" width="100%">
</p>

<p align="center">
  <b>The first Sly Cooper, from the PlayStation 2, running natively on PC. No emulator.</b>
  <br>Windows 10 and 11 · Vulkan · 60 FPS · English and Portuguese
</p>

<p align="center">
  <a href="../../releases/latest">Download</a> &nbsp;·&nbsp;
  <a href="#how-to-play">How to play</a> &nbsp;·&nbsp;
  <a href="#controls">Controls</a> &nbsp;·&nbsp;
  <a href="docs/COMPILAR.md#building-in-english">Building</a> &nbsp;·&nbsp;
  <a href="README.md">Português</a>
</p>

> [!IMPORTANT]
> **The game is not included.** You need an image (`.iso`) of **your own disc**, the US version (**SCUS-97198**). Levels, textures, sounds and videos are read from it. Please don't ask for or share ISOs here.

<p align="center">
  <img src="docs/img/jogo.webp" alt="Gameplay clips: Paris, Mesa City, the swamp and the volcano" width="80%">
</p>

## Why I made this

This game was a big part of my childhood, back in the PS2 days. I wanted to play it again on PC, in Portuguese, in widescreen and with a cleaner picture, without losing the feel of the original. That's how this port started.

The picture was the hardest part, because the PS2 draws in a very different way from today's graphics cards. All sorts of things went wrong along the way: invisible scenery, an invisible Sly, and a level that threw him off the map as soon as it opened.

If Sly was part of your childhood too, I hope you enjoy going back to Paris with him.

## What it is

This is a port: the game's code was compiled for Windows, and the parts that talked to the PlayStation 2 (graphics, sound, controller, disc and memory card) were rewritten for PC. Physics, camera, levels and enemies follow the original logic.

It is based on the decompilation of the game by the OpenThievius team ([sly1-decomp](https://github.com/OpenThievius/sly1-decomp)). The part that makes it run on Windows was written in this project.

<p align="center">
  <img src="docs/img/comparacao.jpg" alt="The same scene in Original PS2 mode and in the Definitive Edition" width="100%">
  <br><sub>The same scene at the same moment. Left: this port's "Original PS2" preset. Right: the "Maximum" preset.</sub>
</p>

## What's new

| | |
|---|---|
| Picture | Internal resolution up to 1920x1120 or 2560x896, true widescreen (16:10, 16:9, 21:9 and 32:9, showing more of the level), smooth edges and shadows, sharpening and a CRT filter |
| 4K textures and HD videos | Made on your PC from your own disc, with one button and no internet |
| Clear sound | A better filter than the PS2's: more treble and less hiss |
| Portuguese | Menus, hints and conversations, with subtitles for speech and story videos |
| Mouse and keyboard | Camera, aiming and menus. In-game hints show the right key. Xbox, PlayStation and Switch controllers work too |
| Saves | Continue straight from your last save, with automatic backups, export and import |
| Photo Mode | Free camera, zoom, brightness and colors |
| 22 achievements | Including a platinum |

Prefer it the way it was? The "Original PS2" preset turns the picture enhancements off at once.

<table>
  <tr>
    <td width="50%"><img src="docs/img/kunlun.jpg" alt="The snowy mountains"></td>
    <td width="50%"><img src="docs/img/vulcao.jpg" alt="The van between rivers of lava"></td>
  </tr>
  <tr>
    <td><img src="docs/img/submarino.jpg" alt="The submarine and the crabs"></td>
    <td><img src="docs/img/gales.jpg" alt="Sly on the grass, in the rain"></td>
  </tr>
</table>

## How to play

You need Windows 10 or 11, a graphics card with Vulkan and the `.iso` of your US disc (SCUS-97198).

1. Download **`Sly.Cooper.zip`** from [Releases](../../releases/latest) and extract the whole folder.
2. Put your `.iso` inside it. The game also looks in Downloads, and you can drag the file onto the window.
3. Open **`Sly Cooper.exe`**. The first time, it helps you pick the language, the disc and the quality.
4. Select Play.

> [!NOTE]
> Windows may show a SmartScreen warning because the program is not digitally signed. To open it, click "More info" and then "Run anyway". The SHA-256 of the download is in the release notes.

### 4K textures and HD videos (optional)

On the first screen, choose "Install Everything in HD". The launcher upscales the textures and videos from your own disc, on your PC. It takes about 15 minutes for the textures and half an hour for the videos, depending on your graphics card, and needs 10 GB of free space. If you stop halfway, it picks up where it left off.

### Settings

Start with a preset (Slow PC, Recommended, Maximum or Original PS2) and adjust the rest if you like. Almost everything can also be changed in-game, under Options.

## Controls

| Action | Keyboard and mouse | PS2 button |
|---|---|---|
| Move | `W` `A` `S` `D` | Left stick |
| Walk slowly | Left `Shift` + direction | Left stick, gently |
| Camera | Mouse or `I` `J` `K` `L` | Right stick |
| Jump | `Space` | ✕ |
| Cane | Left click or `U` | □ |
| Thief move | Right click or `O` | ○ |
| Power | Middle click or `P` | △ |
| Shoulders | `Q` `E` / `1` `3` | L1 R1 / L2 R2 |
| Binocucom zoom | Mouse wheel | Right stick |
| Pause | `Enter` or `Esc` | START |
| SELECT | `Backspace` | SELECT |
| Photo Mode | `F10` | L3 + R3 |
| Take a photo | `F12` | |
| Fullscreen | `F11` | |

Keys and buttons can be changed under Options > Controls.

## Common questions

**The game won't take my ISO.** It must be an `.iso` file of the US version (SCUS-97198). European and Japanese discs don't work, and neither do `.bin`, `.chd` or `.cso` files. If the version is right, use Settings > Game and Files > Check the Files to see whether the copy is damaged.

**It runs slowly.** Under Settings, choose the Slow PC preset. Updating your graphics driver may help too.

**Linux or Steam Deck?** Not tested yet. The program is made for Windows 10 and 11.

## Known limits

All 46 levels load and run at 58-60 FPS on the test PC, but nobody has played the whole campaign from start to finish yet, and AMD and Intel cards are untested.

## Found a bug?

[Report it here](../../issues/new/choose), in English or Portuguese. It helps to say which level, which graphics card you have, and to add a screenshot (`F12`). If the game crashed, attach `falhas.txt`, which is next to the executable.

## Credits

- Windows port: [pSangali](https://github.com/pSangali)
- Base game code (decompilation): the OpenThievius team, [sly1-decomp](https://github.com/OpenThievius/sly1-decomp)
- Research and documentation: [sly1](https://github.com/TheOnlyZac/sly1), by TheOnlyZac and contributors
- Libraries: [SDL3](https://github.com/libsdl-org/SDL), [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN), stb, xxHash and bcdec
- Original game: Sucker Punch Productions and Sony Interactive Entertainment, 2002

## Notice

Fan-made, free and unofficial. *Sly Cooper* is a trademark of Sony Interactive Entertainment, owner of the original game. Neither Sony nor Sucker Punch Productions is affiliated with or endorses this project.

The code written for this port is under the [MIT license](LICENSE). It does not cover anything owned by Sony (name, logo, characters and images) or third-party libraries, which have their own licenses.
