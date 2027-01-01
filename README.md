<p align="center">
  <img src="assets/hero.png" alt="Heat for iOS" width="640">
</p>

<h3 align="center">NFS Heat PS4 recompiled to run natively on iOS</h3>

> [!NOTE]
> This project was built with the help of [Claude Code](https://claude.com/claude-code).

> [!IMPORTANT]
> **Bring your own files.** This project does not redistribute any game files: no game package, no
> update and no DLC. You provide them yourself, from your own copy of the game.

> [!WARNING]
> **This is still early work in progress.** The game starts, and the menus and the first race can be
> played. The race runs close to 30 fps, but it can still freeze for good. Expect freezes, heat,
> wrong pictures and crashes. How far the career can be played has not been tested, so don't count on your
> saves.

## About

This project uses [PS4Recomp](https://github.com/wie-project/PS4Recomp) to translate the game's PS4
code (x86-64) into ARM64 code, ahead of time. Everything that runs that code on iOS is the project's
own custom runtime: the stand-in for the console's operating system, the Metal renderer for its
graphics chip, the audio, and the iOS app around it. [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md)
explains how it fits together.

## Running the game

You need:

- An iPhone or iPad with an A14 chip or newer, on iOS 18 or newer. Heat needs a lot of memory: it
  has only been run on a phone with 8 GB.
- About 35 GB of free space for the game's files.
- An Xbox or PlayStation controller. There are no touch controls for the game yet.
- Your own copy of Need for Speed Heat for the PS4, as the packages below.

### Supported packages

| Package | Which one | |
| --- | --- | --- |
| Game | Need for Speed Heat, USA, Title ID `CUSA15081` | Required |
| Update | Version 1.07 for `CUSA15081` | Required |
| DLC | Deluxe Edition Upgrade | Optional |
| DLC | Keys to the Map | Optional |
| DLC | McLaren F1 Black Market Delivery | Optional |
| DLC | Pre-order Bonus | Optional |

Other regions and other updates do not work: the app has the code of exactly this version. The game
and the update must be `.pkg` files that can be opened without a console's own keys; the app says so
if one can't be.

### Starting it

1. **Get the IPA.** Download `Heat-<version>.ipa` from the
   [Releases](https://github.com/DogFoxX/heat-ios/releases) page if there is one, or
   [build it yourself](#building-your-own-ipa).
2. **Sideload it.** The IPA is unsigned: install it with the signing app of your choice. The app must
   keep the **Increased Memory Limit** entitlement; without it the game does not fit into memory and
   Play stays off.
3. **Add the game files.** Either way works:
   - **In the Files app:** open **On My iPhone → Heat** and put the game's and the update's `.pkg`
     there, and any DLC in the `DLC` folder. They are found when the app opens.
   - **From the launcher:** open **Settings → System** and use **Choose PKG from Files**, **Choose
     Update from Files** and **Choose DLC from Files** (DLC as `.pkg` files, or `.zip` files with them).

   The files can have any name. They are read in place and never unpacked.
4. **Play.** The System tab shows what was found. Connect the controller and tap **Play** on the home
   screen. The first start takes longer, as it builds the game's shaders.

To quit, hold View and Menu (Create and Options on a PlayStation controller), or use **Quit Game** in
the in-game menu.

## Tested devices

Only one device has ever been tested with this project:

| Device | Chip | RAM | iOS |
| --- | --- | --- | --- |
| iPhone 17 | A19 | 8 GB | 27.2.1 |

The game runs at 29 to 30 fps there with the Balanced preset, drawn at 1132x636 and brought to
1920x1080 by MetalFX (Render Scale 100%, the upscaling target on Balanced). Without the upscaling the
graphics chip has three times as many pixels to draw.

## Known issues

- The graphics chip can hang during a race. The picture freezes, for a moment or for good; quit the game
  and start it again. The cause is not known yet.
- The screen can flicker black for an instant.
- The race can drop below 30 fps, and the phone gets warm.

## Features

**Graphics**
- Render Scale
- MetalFX Upscaling, with upscaling targets from Native to Ultra Performance
- Graphics Preset: Optimized, Balanced, Normal (the game's own) or Custom. Custom lets you choose each of
  these: Texture Quality, Anti-Aliasing, Anisotropic Filtering, Reflection Quality, Level of Detail,
  Terrain Quality, Draw Distance, Shadow Map Scale, Lighting Quality, Ambient Occlusion, Effects Detail
  and Post Process Quality. What doesn't fit in your device's memory is greyed out
- Motion Blur and Depth of Field
- 30 fps, as on the console, with Match Screen Refresh Rate, Frame Buffer, Triple Buffer and Hold
  frames when late
- An FPS counter and a performance overlay
- An in-game menu that changes most of these while you play

**Controls**
- Remap Controls for driving, in the launcher and while you play
- Rumble with its strength, and a deadzone for each stick
- Xbox or PlayStation buttons in the game, to match the controller

**Profiles**
- Each with its own save, play time and controls, with cash and Reputation Level on the home screen
- Export and import, to keep a copy or to move to another device

**Also:** the launcher can be used with a controller and shows Xbox or PlayStation icons to match it,
and there is a log with levels.

Cheats are planned.

## Building your own IPA

The IPA is built on Windows, without a Mac, from your own copy of the game. Follow the build guide
in [docs/BUILD.md](docs/BUILD.md). [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) explains how the
game is recompiled and run.

## Credits

Thanks to [PS4Recomp](https://github.com/wie-project/PS4Recomp), which translates the game's code, and
to [minimp3](https://github.com/lieff/minimp3), which decodes its MP3 sounds.

## License

GPLv3: see [LICENSE](LICENSE). The patches in `recomp/` change PS4Recomp, which is GPL-2.0-or-later.
Need for Speed Heat is a trademark of Electronic Arts. This project is not affiliated with or endorsed
by Electronic Arts or Sony Interactive Entertainment.
