# Building the IPA

The IPA is built on Windows, without a Mac. The build translates the game from your own copy of it,
so it needs the game's package and update 1.07 as well as the toolchains.
[HOW_IT_WORKS.md](HOW_IT_WORKS.md) explains what each step does.

## 1. Install the tools

| Tool | Notes |
| --- | --- |
| Windows 10 or 11, x64 | About 10 GB of free space for the build, besides the game |
| [Python](https://www.python.org/) 3.12 or newer | then `python -m pip install pyyaml pillow` |
| [LLVM](https://github.com/llvm/llvm-project/releases) | clang and lld; tested with 23.1 |
| [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) | the "Desktop development with C++" workload, with a Windows SDK. LLVM uses its headers and libraries for the small tool that reads the packages |
| [Go](https://go.dev/dl/) 1.27.1 or newer | builds PS4Recomp; the zip for Windows amd64 is enough. Nothing of it goes into the app |
| [Git for Windows](https://git-scm.com/) | `git` on PATH |

## 2. Get the toolchains

Put them anywhere; `toolchain/` in the project folder is ignored by git, so it is a good place.

**Go**: unpack the zip so that `toolchain/go/bin/go.exe` exists, or use an installed one.

**PS4Recomp** needs nothing from you: the build clones it into `toolchain/PS4Recomp`, at the commit in
`recomp/upstream.rev`, and builds a patched copy of it in `out/`.

**The iPhoneOS SDK** (27.2), from Xcode. Download `Xcode_27.2.xip` from
[Apple's developer downloads](https://developer.apple.com/download/all/) (an Apple account is enough),
then take the SDK out of it:

```powershell
python tools/extract_sdk.py Xcode_27.2.xip toolchain/sdk
```

That makes `toolchain/sdk/iPhoneOS27.2.sdk`.

## 3. The game

- **The game's package**: Need for Speed Heat for the USA, Title ID `CUSA15081`, as a `.pkg`.
- **Update 1.07** for it, as a `.pkg`. The app runs the update's program, so no other version works.

Both must be packages that can be opened without a console's own keys. The build only reads them. DLC is
not needed to build.

## 4. toolchain.yml

Copy `toolchain-example.yml` to `toolchain.yml` at the project root and set where each of the above is.
Relative paths are relative to the file itself. `toolchain.yml` isn't committed. A toolchain file kept
elsewhere is passed with `--toolchains <file>`.

## 5. version.yml

The app's version is in `version.yml` at the project root:

```yaml
version: 0.1.0
```

A build on your own machine is a test build of that version and gets the next free number behind it:
`0.1.0-1`, `0.1.0-2` and so on. `--version` sets the version for one build, without a number.

## 6. Build

```powershell
python tools/build_ipa.py
```

Or, with a toolchain file elsewhere and a version:

```powershell
python tools/build_ipa.py --toolchains D:/Heat/toolchain.yml --version 0.1.0
```

The IPA is `builds/Heat-<version>.ipa`. The first build takes a while: it translates the whole game and
compiles the result. After that, a step only runs again when what it reads has changed. Build output is in
`out/`; deleting it starts over.

The steps, in order. Each can be run by itself too:

1. `tools/prepare_recomp.py`: clones PS4Recomp
2. `tools/translate.py`: takes the game's programs out of the packages, applies `recomp/*.patch` to a copy of
   PS4Recomp, builds it, and translates the programs to ARM64 assembly in `out/translated`
3. `tools/build_guest.py`: that code compiled for iOS
4. `tools/build_runtime.py`: the runtime and the renderer. If a file fails, `out/runtime/failures.txt` says why
5. The app, linked and packed into the IPA

**Shaders.** The app translates the game's shaders on the phone as it meets them, which can be seen as short
stops, and keeps them in `cache/pipelines.bin`, in the app's folder in the Files app. With that file in the
project root, or named as `pipelines` in `toolchain.yml`, the next build puts it into the IPA, and the app builds
them all before the game starts. The file holds shaders of the game, so git ignores it: don't share it.

**The IPA holds the game's translated code**, though none of its assets.

## 7. Install

The IPA is unsigned. Its placeholder signature only asks for two entitlements, Increased Memory Limit and
Extended Virtual Addressing. Sign and install it with your sideloading tool of choice, and make sure that it
keeps them: Heat does not fit into memory without the first. Then put the packages in the app's folder in the
Files app: see the [README](../README.md#running-the-game).

## Building with GitHub Actions

`.github/workflows/build-ipa.yml` builds the IPA on a self-hosted Windows runner with the labels `self-hosted`,
`Windows` and `X64`, and makes a draft release with the IPA attached. The runner's machine needs everything
above, with `python` and `git` on the PATH of the account that it runs as.

1. In the repository, open **Settings → Actions → Runners → New self-hosted runner** and follow GitHub's steps on
   that machine.
2. Set `version` in `version.yml` and push it. The workflow stops if that version has a release or tag already.
3. Open **Actions → build-ipa → Run workflow** and give the full path of `toolchain.yml` on that machine.
4. The draft appears under **Releases**, seen only by you until you publish it.

The workflow starts by hand only. Keep it that way in a public repository: a workflow that runs for pull requests
would let anyone run code on the runner's machine.
