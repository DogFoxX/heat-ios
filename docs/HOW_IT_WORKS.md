# How it works

Heat for iOS runs the PS4 version of Need for Speed Heat natively on an iPhone or iPad. It is not an emulator
that interprets the console's code as it runs: the game's own program is translated ahead of time into ARM64
code and linked with a runtime that stands in for the PS4's operating system, graphics chip and sound.

This page explains how, from the packages to a running game. It is early work in progress: see the
[README](../README.md).

## What the repo has, and what it doesn't

The repo holds no part of the game. To build the app you need your own copy of it: the package of the USA
version (`CUSA15081`) and update 1.07. The build reads the game's programs from them and translates them on your
machine. At launch the app reads everything else, the cars, the city, sounds and videos, from the same packages,
which you put on the phone.

What the repo does have:

| Folder | What |
| --- | --- |
| `src/runtime/` | The stand-in for the console, by part: `kernel`, `content` (packages and files), `system` (saves, users, dialogs, network), `audio`, `video`, `gpu` (the renderer), `gcn` (the shader translator), `game` (what is about Heat itself), `core` (log, crashes, calls) and `host` (what lies below: iOS, or Windows for the build's own tool) |
| `src/ios/` | Starts the runtime on iOS: memory, the game's files, controllers |
| `src/app/` | The iOS app: the launcher, settings, the game's screen and the menu over it |
| `recomp/` | Our changes to PS4Recomp, and the commit of it that they are for |
| `tools/` | The build: the scripts that go from the packages to the IPA |
| `assets/` | The app's icon and images |

## From the packages to the IPA

`tools/build_ipa.py` runs every step (see [BUILD.md](BUILD.md)):

1. **The game's programs.** `tools/take_programs.cpp` takes `eboot.bin` and the game's modules out of the two
   packages, the update's over the game's.
2. **Translating them.** [PS4Recomp](https://github.com/wie-project/PS4Recomp) turns their x86-64 code into ARM64
   assembly (`tools/translate.py`). This is called *static recompilation*: it happens once, at build time, rather
   than while the game runs. iOS does not let an app make code as it runs, so it is the only way at native speed.
3. **Compiling it for the phone.** LLVM assembles that code (`tools/build_guest.py`). It uses instructions that
   start with the A14, so older devices can't run it.
4. **The app.** The runtime, the renderer and the iOS app are compiled and linked with it, and it is all packed into
   an unsigned IPA together with the image of the program's memory.

All of this runs on Windows with LLVM and the iPhoneOS SDK, without a Mac.

## The translated code

The PS4's processor is an x86-64 one with eight cores. PS4Recomp follows the program from its entry points, finds
its functions, and writes ARM64 code that does the same with the console's registers. A call or jump
through a pointer goes through a table from the game's addresses to the translated functions.

`recomp/` holds what Heat needed on top: jump tables of switch statements that were not found, instructions that were
missing or wrong, names of system functions, and changes so that the translator runs on Windows.

**Memory.** The runtime reserves one piece of 64 GiB of the app's addresses, and an address of the game is an offset
into it. The game lays out its own memory from 64 GiB upwards, which does not fit into that. So the build changes the
few constants in the game that say so (`MOVED` in `tools/build_guest.py`), and stops if they are not as expected.

## The console, re-created

The game calls the console's system libraries for everything that is not its own code. Those calls land in the
runtime, which does the same thing with iOS. This is the same approach as *high-level emulation*:

- **Kernel** (`src/runtime/kernel`): the game's threads are real threads, and its locks, events, semaphores and
  memory maps go to the host's.
- **Files** (`src/runtime/content`, `kernel/files.cpp`): the packages are read in place and never unpacked, the
  update over the game. The game is told which DLC are there by what their packages say of themselves. The files
  inside the DLC packages can't be opened.
- **System** (`src/runtime/system`): users, saves, controllers and dialogs. The launcher's profiles are the console's
  users: the game gets the name and the saves of the one that plays. Network and PlayStation Network answer
  that they are offline.
- **Sound** (`src/runtime/audio`): the game mixes its own sound. The runtime decodes its MP3 streams, places the
  sounds that the console would place around the listener, and plays it all through iOS's audio output.
- **Videos** (`src/runtime/video`): most films are decoded by the game's own code. For H.264 it asks the console, and
  the phone's decoder does it here.

## Graphics

The game writes commands for the PS4's graphics chip into memory. The runtime reads them as the chip would
(`gpu/command_reader`) and draws what they ask for with Metal (`gpu/renderer`):

- **Shaders.** The game's shaders are in the chip's own code, GCN. `src/runtime/gcn` translates each one straight to
  Metal's language the first time it is used; Metal compiles it, and it is kept. That takes long enough to be seen,
  so what is known already is built before the game starts.
- **Memory.** The console's processor and graphics chip share one memory, and so do the iPhone's. Buffers are the
  game's own memory, not copies.
- **Textures** (`gpu/texture_store`). The console stores them in tiles, in 27 different layouts. They are unpacked
  for Metal (`gpu/surface`) and kept within a budget. What the game draws into stays on the graphics chip.
- **Order.** The console reads one queue of graphics and several of compute work at once, and they wait for each
  other. The renderer runs them one after the other, in an order in which every wait is met (`gpu/submissions`).
- **On top of the console's picture:** other resolutions, MetalFX upscaling, and the game's own settings for
  anti-aliasing, reflections, detail and textures, which the console version has but does not show
  (`src/runtime/game`).

## The app

- **The launcher** (`src/app/Launcher.m`, `Settings.m`) finds the packages in the app's folder (visible in the Files
  app), says what was found or refused and why, and holds the settings. It can be used with a controller.
- **Controls** (`src/app/Remap.mm`, `src/runtime/game/controls.cpp`): driving controls are remapped in the game's own
  lists of buttons, so its menus stay as they are. With an Xbox controller the renderer shows Xbox's buttons
  (`src/runtime/gpu/button_icons.cpp`).
- **The game's screen** (`src/app/Game.m`) builds the known shaders, runs the game, and shows the in-game menu and
  the performance overlay. Quitting ends the game's threads and gives its memory back, and the launcher is there
  again.
- **Memory** is the hard limit: the game alone takes most of what iOS gives an app. The launcher works out which
  settings fit (`src/runtime/core/memory_rule.h`) and greys out the rest.
