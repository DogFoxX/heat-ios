"""Compile our runtime for iOS into out/runtime.

It is all in src/runtime (docs/RUNTIME.md) and src/ios. From PS4Recomp's repository comes only the
header minimp3, a library of its own there. Files that fail are listed with their errors in out/runtime/failures.txt. Each part leaves the list of its object
files in out/runtime/<part>.objects.rsp for tools/build_ipa.py.
"""
import concurrent.futures
import os
from pathlib import Path
import subprocess
import sys
import time

import build_guest
import pipeline_list

root = build_guest.root
out = root / "out/runtime"
third = root / "toolchain/PS4Recomp/3rdparty"
ios = root / "src/ios"
own = root / "src/runtime"

# For the test host on Windows (tools/run_pc.py).
WINDOWS = {"host_windows.cpp", "inflate_windows.cpp"}


def write_if_changed(path, text):
    if not path.is_file() or path.read_text(encoding="utf-8") != text:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")


def parts():
    """name -> (sources, flags)."""
    return {
        "own": ([*sorted(p for p in own.rglob("*") if p.suffix in (".c", ".mm", ".cpp") and "tests" not in p.parts and p.name not in WINDOWS),
                 build_guest.translated / "game_tables.cpp"],
                ["-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-I" + own.as_posix(),
                 "-isystem", (third / "minimp3").as_posix(), f"-DHEAT_TRANSLATOR={pipeline_list.translator()}u"]),
        "ios": (sorted(p for p in ios.glob("*") if p.suffix in (".m", ".mm")), ["-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"]),
    }


def main():
    llvm, sdk = build_guest.toolchain()
    jobs, objects = [], {}
    for name, (sources, flags) in parts().items():
        response = out / (name + ".rsp")
        base = [*build_guest.ios_flags(sdk), "-ferror-limit=0", "-fno-caret-diagnostics"]
        write_if_changed(response, "\n".join('"' + flag + '"' for flag in [*base, *flags]))
        common = Path(os.path.commonpath([s.parent for s in sources]))
        for source in sources:
            target = out / "obj" / name / (source.relative_to(common).as_posix().replace("/", "__") + ".o")
            target.parent.mkdir(parents=True, exist_ok=True)
            jobs.append((name, source, target, response))
            objects.setdefault(name, []).append(target)

    def up_to_date(target, response):
        depends = target.with_suffix(".d")
        if not target.is_file() or not depends.is_file():
            return False
        built = target.stat().st_mtime
        files = depends.read_text(encoding="utf-8", errors="replace").splitlines()
        return built >= response.stat().st_mtime and all(
            os.path.exists(file) and os.path.getmtime(file) <= built for file in files)

    def compile_one(job):
        name, source, target, response = job
        if up_to_date(target, response):
            return job, None
        target.unlink(missing_ok=True)
        depends = target.with_suffix(".d")
        raw = target.with_suffix(".mk")
        ours = {".m": ["-fobjc-arc"], ".mm": ["-fobjc-arc", "-std=c++20"], ".cpp": ["-std=c++20"]}
        flags = ours.get(source.suffix, [])
        result = subprocess.run([llvm / "clang", "@" + str(response), *flags, "-MD", "-MF", raw, "-c", source,
                                 "-o", target], capture_output=True, text=True, errors="replace")
        if result.returncode == 0:
            # Make syntax to one path per line: spaces inside a path are written "\\ ".
            text = raw.read_text(encoding="utf-8", errors="replace").split(".o:", 1)[1].replace("\\\n", " ")
            paths = [p.replace("\0", " ") for p in text.replace("\\ ", "\0").split()]
            sdk_path = sdk.as_posix().lower()
            depends.write_text("\n".join(p for p in paths if not p.replace("\\", "/").lower().startswith(sdk_path)),
                               encoding="utf-8")
        raw.unlink(missing_ok=True)
        return job, result

    workers = max(1, (os.cpu_count() or 4) - 4)
    print(f"Compiling {len(jobs)} files with {workers} workers", flush=True)
    start, failed = time.time(), {}
    with concurrent.futures.ThreadPoolExecutor(workers) as pool:
        for (name, source, _, _), result in pool.map(compile_one, jobs):
            if result is not None and result.returncode:
                failed.setdefault(name, []).append((source, result.stderr))

    report = []
    for name, files in objects.items():
        bad = failed.get(name, [])
        print(f"{name}: {len(files) - len(bad)} of {len(files)} files compiled")
        # Object lists, not libraries: from a library the linker would not take a function that a weak
        # stand-in (tools/build_guest.py) already defines.
        names = out / (name + ".objects.rsp")
        names.unlink(missing_ok=True)
        if not bad:
            names.write_text("\n".join('"' + o.as_posix() + '"' for o in files), encoding="utf-8")
        for source, errors in bad:
            wanted = [line for line in errors.splitlines() if "error:" in line]
            report += [f"=== {name}: {source.as_posix()} ({len(wanted)} errors)", *(wanted or [errors]), ""]
    (out / "failures.txt").write_text("\n".join(report), encoding="utf-8")
    print(f"{time.time() - start:.0f} s")
    if failed:
        sys.exit("Files that do not build for iOS are listed in " + str(out / "failures.txt"))


if __name__ == "__main__":
    main()
