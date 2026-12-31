"""Translate the game's programs to ARM64 assembly in out/translated.

The programs come out of the packages that toolchain.yml names (the update's over the game's) and are
kept in out/programs. Uses the PS4Recomp build from tools/build_recomp.py (built first if needed). The
packages are only read. The output holds the game's code and data: it stays under the ignored out/.
Nothing is done when neither the packages nor PS4Recomp nor its patches have changed since the last time.
"""
import hashlib
import shutil
import subprocess
import sys

import build_guest
import build_recomp
import config
import game_tables

root = config.root
out = root / "out/translated"
programs = root / "out/programs"
# Our reader of packages, on the PC.
LIBRARIES = ["-lbcrypt", "-lsynchronization", "-lonecore"]
WARNINGS = ["-O2", "-maes", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-D_CRT_SECURE_NO_WARNINGS",
            "-D_CRT_NONSTDC_NO_WARNINGS"]
HOST = ["host/host_windows.cpp", "host/inflate_windows.cpp", "core/log.cpp", "host/stop.cpp"]
PACKAGES = ["content/crypto.cpp", "content/package.cpp", *HOST]


def packages():
    return [config.path(key) for key in ("game.pkg", "game.update")]


def state():
    """What the translation depends on, as a text."""
    digest = hashlib.sha256((root / "recomp/upstream.rev").read_bytes().strip())
    for file in [*sorted((root / "recomp").glob("*.patch")), *(root / "tools" / name for name in ("translate.py", "game_tables.py", "take_programs.cpp"))]:
        digest.update(file.name.encode() + b"\0" + file.read_bytes())
    for package in packages():
        about = package.stat()
        digest.update(f"{package.name} {about.st_size} {about.st_mtime_ns}".encode())
    return digest.hexdigest()


def take_programs():
    """Fills out/programs and gives back the version of the programs ("01.07")."""
    llvm, _ = build_guest.toolchain()
    runtime = root / "src/runtime"
    program = root / "out/tests/take_programs.exe"
    program.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([llvm / "clang++", "-std=c++20", *WARNINGS, root / "tools/take_programs.cpp",
                    *(runtime / file for file in PACKAGES), *LIBRARIES, "-o", program], check=True)
    if programs.exists():
        shutil.rmtree(programs)
    taken = subprocess.run([program, programs, *packages()], capture_output=True, text=True, encoding="utf-8")
    if taken.returncode:
        sys.exit(taken.stdout + taken.stderr)
    return taken.stdout.strip()


def translate():
    stamp, now = out / "translated.sha256", state()
    if stamp.is_file() and stamp.read_text() == now:
        return print("The game is translated already")
    stamp.unlink(missing_ok=True)
    version = take_programs()
    print("Programs of version", version)
    exe = build_recomp.build()
    out.mkdir(parents=True, exist_ok=True)
    # A run with fewer chunks than the last one would leave old code behind.
    for pattern in ("code_*.s", "code_*_reg.c"):
        for old in out.glob(pattern):
            old.unlink()
    # -compile=false: only translate. PS4Recomp's own compile step targets macOS.
    command = [exe, "build", "-compile=false", "-o", out, programs]
    with open(out / "translate.log", "w", encoding="utf-8") as log:
        with subprocess.Popen(command, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True, encoding="utf-8", errors="replace") as process:
            for line in process.stdout:
                print(line, end="", flush=True)
                log.write(line)
    if process.returncode:
        sys.exit("Translation failed; see " + str(out / "translate.log"))
    game_tables.write(out, version)
    stamp.write_text(now)
    print("Translated to", out)


if __name__ == "__main__":
    translate()
