"""Compile the translated game (out/translated) for iOS into out/guest/obj.

Objects are only rebuilt when their source or the flags change.
The runtime is not built here. Of the translation's C files only those that list the functions are
used: main.c and guest_modules.c start PS4Recomp's runtime, and ours needs from them only what
tools/game_tables.py takes out.
"""
import concurrent.futures
import os
from pathlib import Path
import subprocess
import sys
import time

import config

root = config.root
translated = root / "out/translated"
out = root / "out/guest"
# The translated code uses FlagM and AltNZCV instructions, which start with the A14 (iPhone 12).
CPU = "apple-a14"
# The runtime tells the game's code from its own by address, and the iOS link merges the two
# (docs/IOS_PORT.md). So the game's code is linked in one piece between two marks: the first is put
# into the trampoline, which starts it, the second is src/ios/guest_text_end.s.
FIRST = "trampoline_arm64.s"
GUEST_SECTION = ".section __TEXT,__recomp_guest,regular,pure_instructions\n"
# .text first: the trampoline's host code must come before the mark.
START_MARK = ".text\n" + GUEST_SECTION + ".globl _heat_guest_text_start\n.no_dead_strip _heat_guest_text_start\n_heat_guest_text_start:\n"

# Heat hands out its own addresses from 64 GiB up to 1008 GiB, and puts one 16 KiB block it shares
# between its modules just above. An iPhone app gets 64 GiB in all, so both move down to 16-48 GiB
# (src/ios/Boot.mm has the same numbers). By address of the original instruction in version 1.07: what
# it was, its register, the old and new value. The last four are the block: each of the two modules
# starts looking for a free place there and goes down to that limit.
GAME_START, GAME_END = 0x400000000, 0xC00000000
MOVED = {
    0x172909: ("MOV RSI, 0x1000000000", 23, 0x1000000000, GAME_START),
    0x172913: ("MOV RDX, 0xebffe00000", 22, 0xEBFFE00000, GAME_END - 0x200000 - GAME_START),
    0x874446: ("MOV RAX, 0xfbefffbfff", 19, 0xFBEFFFBFFF, GAME_END - 0x10004001),
    0x8746BE: ("MOV RCX, 0xfbefffbfff", 21, 0xFBEFFFBFFF, GAME_END - 0x10004001),
    0x7DF1186: ("MOV RAX, 0xfbefffbfff", 19, 0xFBEFFFBFFF, GAME_END - 0x10004001),
    0x7DF13FE: ("MOV RCX, 0xfbefffbfff", 21, 0xFBEFFFBFFF, GAME_END - 0x10004001),
}

# Functions of ours that are called just before an instruction of the game, with its registers:
# address: (the instruction, the function). Only while something is being looked for.
PROBES = {}


def load(register, value):
    """The lines that put value into the register, as PS4Recomp writes them."""
    parts = [(value >> shift & 0xFFFF, shift) for shift in (0, 16, 32, 48) if value >> shift & 0xFFFF]
    return [f"    {'movk' if i else 'movz'} x{register}, #{part:#x}, lsl #{shift}" for i, (part, shift) in enumerate(parts)]


def move_addresses(assembly):
    """The sources that hold the MOVED instructions, with the new values: {source: text}."""
    texts, missing = {}, dict(MOVED)
    for source in assembly:
        text = None
        data = source.read_bytes()
        for address, (instruction, register, old, new) in MOVED.items():
            comment = f"    // {address:#x}: {instruction}"
            if comment.encode() not in data:
                continue
            text = text or data.decode("utf-8").replace("\r\n", "\n")
            before = "\n".join([comment, *load(register, old), "    // "])
            if text.count(before) != 1:
                sys.exit(f"{source.name}: {address:#x} is not translated as expected; check MOVED")
            text = text.replace(before, "\n".join([comment, *load(register, new), "    // "]))
            missing.pop(address, None)
        if text:
            texts[source] = text
    if missing:
        sys.exit("Not found in the translated code: " + ", ".join(map(hex, missing)) + "; check MOVED")
    return texts


def add_probes(assembly, texts):
    """Puts the calls of PROBES into texts. Only for the start of a block: the flags do not survive."""
    missing = dict(PROBES)
    for source in assembly if PROBES else []:
        data = source.read_bytes()
        for address, (instruction, function) in PROBES.items():
            comment = f"    // {address:#x}: "
            if comment.encode() not in data:
                continue
            text = texts.get(source) or data.decode("utf-8").replace("\r\n", "\n")
            label = f"_loc_{address:#x}:\n"
            at = text.find(label + comment)
            line = text[at + len(label):].split("\n", 1)[0]
            if at < 0 or text.count(comment) != 1 or not line.endswith(" " + instruction):
                sys.exit(f"{source.name}: {address:#x} is not translated as expected; check PROBES")
            call = [f"    adrp x0, _{function}@PAGE", f"    add x0, x0, _{function}@PAGEOFF",
                    *load(1, address), "    bl _recomp_call_shim", ""]
            texts[source] = text[:at + len(label)] + "\n".join(call) + text[at + len(label):]
            missing.pop(address, None)
    if missing:
        sys.exit("Not found in the translated code: " + ", ".join(map(hex, missing)) + "; check PROBES")


def toolchain():
    return config.path("toolchains.llvm"), config.path("toolchains.ios_sdk")


def ios_flags(sdk):
    # -ffp-contract=off: as upstream; a fused multiply-add would round differently from the PS4's CPU.
    return ["--target=arm64-apple-ios18.0", "-mcpu=" + CPU, "-isysroot", sdk.as_posix(), "-O2",
            "-ffp-contract=off", "-fvisibility=hidden", "-DRECOMP_ARM64_ASM=1"]


def stand_ins():
    """A C file for the PS4 functions that the game knows and never calls, as far as was seen: weak,
    so ours come first. Calling one writes a line to the log."""
    lines = [line for line in (translated / "guest_modules.c").read_text(encoding="utf-8").splitlines()
             if line.startswith("__attribute__((weak)) void shim_")]
    text = "\n".join(['#include "recomp_runtime.h"', "void recomp_register_guest_modules(void) {}", *lines, ""])
    target = out / "stand_ins.c"
    if not target.is_file() or target.read_text(encoding="utf-8") != text:
        target.write_text(text, encoding="utf-8")
    return target


def main():
    llvm, sdk = toolchain()
    assembly = sorted(translated.glob("*.s"), key=lambda s: (s.name != FIRST, s.name))
    sources = [*assembly, root / "src/runtime/core/hook_arm64.s", root / "src/ios/guest_text_end.s", *sorted(p for p in translated.glob("*.c") if p.name not in ("main.c", "guest_modules.c"))]
    if not assembly:
        sys.exit("Nothing to compile. Run: python tools/translate.py")
    out.mkdir(parents=True, exist_ok=True)
    sources.append(stand_ins())
    objects = out / "obj"
    objects.mkdir(parents=True, exist_ok=True)
    flags = [*ios_flags(sdk), "-w", "-I" + (root / "src/runtime/core/translated").as_posix()]
    # A response file: the include list is too long to repeat on Windows command lines.
    response = out / "flags.rsp"
    text = "\n".join('"' + flag + '"' for flag in flags)
    if not response.is_file() or response.read_text(encoding="utf-8") != text:
        response.write_text(text, encoding="utf-8")
    flags_time = response.stat().st_mtime

    changed = {FIRST: "trampoline_marked.o"}
    wanted = {source: objects / changed.get(source.name, source.name + ".o") for source in sources}
    for old in set(objects.glob("*.o")) - set(wanted.values()):
        old.unlink()
    # Sources that are changed on the way to the compiler; they also depend on this script.
    texts = move_addresses(assembly)
    add_probes(assembly, texts)
    first = assembly[0].read_text(encoding="utf-8")
    if assembly[0].name != FIRST or GUEST_SECTION not in first:
        sys.exit(f"{FIRST} no longer has the game's code section; check START_MARK")
    texts[assembly[0]] = START_MARK + first
    script_time = Path(__file__).stat().st_mtime
    # A source that is no longer changed must be compiled again too.
    listed = out / "changed.txt"
    before = set(listed.read_text(encoding="utf-8").split()) if listed.is_file() else set()
    names = {s.name for s in texts}
    todo = [(s, o) for s, o in wanted.items()
            if not o.exists() or s.name in before - names
            or o.stat().st_mtime < max(s.stat().st_mtime, flags_time, script_time if s in texts else 0)]

    def compile_one(job):
        source, target = job
        partial = target.with_suffix(".tmp")
        text = texts.get(source)
        given = ["-x", "assembler", "-c", "-"] if text else ["-c", source]
        result = subprocess.run([llvm / "clang", "@" + str(response), *given, "-o", partial],
                                input=text, capture_output=True, text=True, encoding="utf-8", errors="replace")
        if result.returncode == 0:
            partial.replace(target)
        return source, result

    workers = max(1, (os.cpu_count() or 4) - 4)
    print(f"Compiling {len(todo)} of {len(sources)} files with {workers} workers", flush=True)
    start, failed = time.time(), []
    with concurrent.futures.ThreadPoolExecutor(workers) as pool:
        for done, (source, result) in enumerate(pool.map(compile_one, todo), 1):
            if result.returncode:
                failed.append(source.name)
                print(result.stderr[:2000], file=sys.stderr, flush=True)
            if done % 250 == 0:
                print(f"  {done}/{len(todo)} in {time.time() - start:.0f} s", flush=True)
    if failed:
        sys.exit(f"{len(failed)} files failed: " + ", ".join(failed[:20]))
    listed.write_text("\n".join(sorted(names)), encoding="utf-8")

    # For tools/build_ipa.py, which links the objects themselves.
    objects_list = out / "objects.rsp"
    objects_list.write_text("\n".join('"' + o.as_posix() + '"' for o in wanted.values()), encoding="utf-8")
    size = sum(o.stat().st_size for o in wanted.values()) / 2**20
    print(f"{objects_list}: {len(wanted)} objects, {size:.0f} MiB, {time.time() - start:.0f} s")


if __name__ == "__main__":
    main()
