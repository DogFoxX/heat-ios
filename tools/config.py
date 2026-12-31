"""The build's settings: toolchain.yml (where the toolchains and the game's packages are) and version.yml.

toolchain.yml is looked for at the project's root, or given to tools/build_ipa.py with --toolchains (to the
other tools: with the variable HEAT_TOOLCHAINS). Copy toolchain-example.yml to start one. Relative paths in it
are relative to the file itself.

    python tools/config.py version    prints version.yml's version (used by the workflow)
"""
import os
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[1]

# key in toolchain.yml: (what it is, something that must be in it, where it is if it is not set)
PATHS = {
    "game.pkg": ("the game's package, CUSA15081", None, None),
    "game.update": ("the package of update 1.07", None, None),
    "game.pipelines": ("a pipelines.bin of the app, or a folder with some", None, ""),
    "toolchains.ios_sdk": ("the iPhoneOS SDK", "SDKSettings.json", None),
    "toolchains.llvm": ("LLVM's bin folder", "clang.exe" if os.name == "nt" else "clang", None),
    "toolchains.go": ("Go's bin folder", "go.exe" if os.name == "nt" else "go", root / "toolchain/go/bin"),
}
# Without these there is no IPA.
NEEDED = [key for key in PATHS if key != "game.pipelines"]
VERSION = re.compile(r"\d+\.\d+\.\d+(-\d+)?")  # 0.1.0, or 0.1.0-1 for a test build of it


def read(path):
    try:
        import yaml
    except ImportError:
        sys.exit("PyYAML is missing: python -m pip install pyyaml pillow")
    return yaml.safe_load(path.read_text(encoding="utf-8")) or {}


def file():
    found = Path(os.environ.get("HEAT_TOOLCHAINS") or root / "toolchain.yml").resolve()
    if not found.is_file():
        sys.exit(f"{found} not found: copy toolchain-example.yml to toolchain.yml and fill it in, "
                 "or give another file to build_ipa.py with --toolchains")
    return found


def path(key):
    """The absolute path that toolchain.yml has under the key, checked to be there. None: one that need not be set."""
    what, inside, usual = PATHS[key]
    settings = file()
    value = read(settings)
    for part in key.split("."):
        value = value.get(part) if isinstance(value, dict) else None
    if not value:
        if usual == "":
            return None
        if usual is None:
            sys.exit(f"{settings}: {key} is not set ({what}); see toolchain-example.yml")
        value = usual
    found = Path(os.path.normpath(settings.parent / os.path.expandvars(str(value))))
    if not found.exists():
        sys.exit(f"{settings}: {key} is {found}, which does not exist ({what})")
    if inside and not (found / inside).exists():
        sys.exit(f"{settings}: {key} is {found}, which has no {inside} ({what})")
    return found


def version(given=None):
    """The given one, else version.yml's."""
    text = str(given or read(root / "version.yml").get("version", "")).strip()
    if not VERSION.fullmatch(text):
        sys.exit(f'The version "{text}" must look like 0.1.0, or 0.1.0-1 for a test build')
    return text


if __name__ == "__main__":
    if sys.argv[1:] != ["version"]:
        sys.exit("usage: python tools/config.py version")
    print(version())
