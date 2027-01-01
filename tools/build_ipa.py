"""Build the IPA from the game's packages: builds/Heat-<version>.ipa.

    python tools/build_ipa.py [--toolchains FILE] [--version VERSION]

Runs the other steps first (docs/BUILD.md); each does only what has changed since the last time. The IPA holds the
game's translated code and its memory image, not its assets.

version.yml holds the version. Without --version this is a test build of it, with the next free number behind it:
0.1.0-2. No number is used twice. The map of the build goes to out/maps.
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

import config

arguments = argparse.ArgumentParser(description="Builds builds/Heat-<version>.ipa.")
arguments.add_argument("--toolchains", metavar="FILE", help="the toolchain file (default: toolchain.yml at the project's root)")
arguments.add_argument("--version", help="the app's version (default: a test build of version.yml's)")
given = arguments.parse_args()
if given.toolchains:
    os.environ["HEAT_TOOLCHAINS"] = str(Path(given.toolchains).resolve())  # for the other steps too

try:
    from PIL import Image
except ImportError:
    sys.exit("Pillow is missing: python -m pip install pyyaml pillow")
import pipeline_list
import placeholder_signature

root = config.root
for key in config.NEEDED:  # all of them now, not in the middle of the build
    config.path(key)
base = config.version(given.version)
if given.version or "-" in base:
    version = base
else:
    used = [int(m[1]) for folder in ("builds", "out/maps") for file in (root / folder).glob("Heat-*")
            if (m := re.fullmatch(rf"Heat-{re.escape(base)}-(\d+)\.(?:ipa|map)", file.name))]
    version = f"{base}-{max(used, default=0) + 1}"
print(f"Heat {version}, with {config.file()}", flush=True)
for number, step in enumerate(("prepare_recomp", "translate", "build_guest", "build_runtime"), 1):
    print(f"\n[{number}/5] {step}", flush=True)
    if subprocess.run([sys.executable, root / "tools" / (step + ".py")], cwd=root).returncode:
        sys.exit(f"{step}.py failed")
print("\n[5/5] the app", flush=True)

sdk, clang = config.path("toolchains.ios_sdk"), config.path("toolchains.llvm") / "clang"
builds = root / "builds"
BUNDLE_ID = "com.nfsheat.ios"
image = root / "out/translated/guest_image.bin"
FRAMEWORKS = ["UIKit", "Foundation", "Metal", "MetalFX", "Security", "QuartzCore", "CoreGraphics", "CoreText", "ImageIO",
              "GameController", "CoreHaptics", "AudioToolbox", "AVFoundation", "CoreMedia", "CoreVideo", "VideoToolbox",
              "IOSurface", "UniformTypeIdentifiers"]
builds.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=builds) as tmp:
    stage = Path(tmp)
    app = stage / "Payload/Heat.app"
    app.mkdir(parents=True)
    sources = sorted((root / "src/app").glob("*.m*"))
    objects = [stage / (source.stem + ".o") for source in sources]

    def compile_one(source, target):
        subprocess.run([clang, "--target=arm64-apple-ios18.0", "-isysroot", sdk, "-fobjc-arc", "-Os", "-Wall", "-Wextra",
                        "-Wno-unused-parameter", "-Werror", *(["-std=c++20"] if source.suffix == ".mm" else []), "-I" + str(root / "src/ios"), "-c", source, "-o", target], check=True)

    with concurrent.futures.ThreadPoolExecutor() as pool:
        list(pool.map(compile_one, sources, objects))
    # Objects, not libraries: see tools/build_runtime.py. The rename lets the linker add long jumps
    # inside the 400 MB of code (docs/IOS_PORT.md).
    lists = [root / "out/guest/objects.rsp",
             *(root / "out/runtime" / (part + ".objects.rsp") for part in ("own", "ios"))]
    for file in [*lists, image]:
        if not file.is_file():
            raise SystemExit(f"{file} is missing. Run tools/build_guest.py and tools/build_runtime.py")
    subprocess.run([clang, "--target=arm64-apple-ios18.0", "-isysroot", sdk, "-fuse-ld=lld", "-Wl,-adhoc_codesign",
                    "-Wl,-rename_section,__TEXT,__recomp_guest,__TEXT,__text", "-Wl,-dead_strip",
                    f"-Wl,-map,{root / 'out/Heat.map'}", *objects, *("@" + str(file) for file in lists), "-lc++", "-lz", "-lobjc", "-lcompression",
                    *(part for name in FRAMEWORKS for part in ("-framework", name)), "-o", app / "Heat"], check=True)
    shutil.copyfile(image, app / image.name)
    shutil.copyfile(root / "assets/hero.png", app / "hero.png")
    shutil.copyfile(root / "assets/icons/controller.svg", app / "controller.svg")
    shutil.copyfile(root / "assets/icons/xbox-buttons.bin", app / "xbox-buttons.bin")  # tools/button_icons.py
    pipelines = pipeline_list.merge()
    if pipelines:
        shutil.copyfile(pipelines, app / "pipelines.bin")
    with Image.open(root / "assets/icon.png") as image:
        for name, size in [("AppIcon60x60@2x", 120), ("AppIcon60x60@3x", 180),
                           ("AppIcon76x76@2x~ipad", 152), ("AppIcon83.5x83.5@2x~ipad", 167)]:
            image.convert("RGB").resize((size, size), Image.Resampling.LANCZOS).save(app / (name + ".png"))
    # Room for the game: more memory, and more address space for the PS4's layout.
    placeholder_signature.sign(app / "Heat", BUNDLE_ID, [
        "com.apple.developer.kernel.increased-memory-limit",
        "com.apple.developer.kernel.extended-virtual-addressing"])
    info = dict(CFBundleExecutable="Heat", CFBundleIdentifier=BUNDLE_ID,
                CFBundleDisplayName="Heat", CFBundleName="Heat", CFBundlePackageType="APPL",
                CFBundleInfoDictionaryVersion="6.0", CFBundleShortVersionString=version,
                CFBundleVersion=version.replace("-", "."), MinimumOSVersion="18.0", UIDeviceFamily=[1, 2],
                CFBundleSupportedPlatforms=["iPhoneOS"], LSRequiresIPhoneOS=True,
                UIFileSharingEnabled=True, LSSupportsOpeningDocumentsInPlace=True, UILaunchScreen={}, UIUserInterfaceStyle="Dark",
                # Game Mode: an app can only say that it is a game that fills the screen; iOS turns it on.
                LSApplicationCategoryType="public.app-category.racing-games", GCSupportsGameMode=True,
                LSSupportsGameMode=True, UIRequiresFullScreen=True,
                UIApplicationSceneManifest=dict(
                    UIApplicationSupportsMultipleScenes=False,
                    UISceneConfigurations=dict(UIWindowSceneSessionRoleApplication=[
                        dict(UISceneConfigurationName="Default", UISceneDelegateClassName="HeatScene")])),
                UISupportedInterfaceOrientations=["UIInterfaceOrientationPortrait",
                    "UIInterfaceOrientationLandscapeRight", "UIInterfaceOrientationLandscapeLeft"],
                CFBundleIcons={"CFBundlePrimaryIcon":{"CFBundleIconFiles":["AppIcon60x60"]}})
    info["CFBundleIcons~ipad"] = {"CFBundlePrimaryIcon":{"CFBundleIconFiles":["AppIcon76x76", "AppIcon83.5x83.5"]}}
    (app / "Info.plist").write_bytes(plistlib.dumps(info))
    package = stage / ("Heat-" + version + ".ipa")
    output = builds / package.name
    with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED) as archive:
        for file in app.iterdir():
            # Windows has no executable bit, so set the Unix modes iOS needs explicitly.
            entry = zipfile.ZipInfo.from_file(file, file.relative_to(stage).as_posix())
            entry.compress_type = zipfile.ZIP_DEFLATED
            entry.create_system = 3
            entry.external_attr = (0o100755 if file.name == "Heat" else 0o100644) << 16
            archive.writestr(entry, file.read_bytes())
    with zipfile.ZipFile(package) as archive:
        if archive.testzip():
            raise SystemExit("IPA integrity check failed")
    # Copy, not move: a move keeps the temp directory's owner-only Windows ACL,
    # which hides the IPA from SMB clients. A new file inherits from builds/.
    shutil.copyfile(package, output)
    (root / "out/maps").mkdir(exist_ok=True)
    shutil.copyfile(root / "out/Heat.map", root / "out/maps" / f"Heat-{version}.map")
    print(output)

