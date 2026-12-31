"""Build the patched PS4Recomp translator on this machine, from a disposable copy of the pinned source.

The reference checkout is only read. Its pinned commit is exported to out/recompiler/src, the
patches in recomp/ are applied there, and Go builds it. Go's caches stay under toolchain/.
"""
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile

import config

root = config.root
source = root / "out/recompiler/src"
exe = source / "bin" / ("ps4-recomp.exe" if os.name == "nt" else "ps4-recomp")


def go_env():
    cache = root / "toolchain/go-cache"
    return dict(os.environ, GOTOOLCHAIN="local", GOWORK="off", GOFLAGS="",
                GOPATH=str(cache / "path"), GOCACHE=str(cache / "build"))


def build():
    go = shutil.which("go", path=str(config.path("toolchains.go")))
    repo = root / "toolchain/PS4Recomp"
    if not repo.is_dir():
        sys.exit("PS4Recomp is missing. Run: python tools/prepare_recomp.py")
    revision = (root / "recomp/upstream.rev").read_text().strip()
    patches = sorted((root / "recomp").glob("*.patch"))

    # Export and patch again only when the pin or a patch changed.
    digest = hashlib.sha256(revision.encode())
    for patch in patches:
        digest.update(patch.name.encode() + b"\0" + patch.read_bytes())
    stamp = root / "out/recompiler/source.sha256"
    if not stamp.is_file() or stamp.read_text() != digest.hexdigest():
        stamp.unlink(missing_ok=True)
        if source.exists():
            shutil.rmtree(source)
        source.mkdir(parents=True)
        # autocrlf off: the runtime and patches are LF, whatever this machine's git setting is.
        tar = subprocess.check_output(["git", "-C", repo, "-c", "core.autocrlf=false", "archive", revision,
                                       "cmd", "pkg", "vendor", "go.mod", "go.sum"])
        with tarfile.open(fileobj=io.BytesIO(tar)) as archive:
            archive.extractall(source, filter="data")
        for patch in patches:
            # --directory: inside a repository, git apply takes paths from the repository root.
            subprocess.run(["git", "apply", "--whitespace=nowarn", "--directory=out/recompiler/src", patch],
                           cwd=root, check=True)
            print("Applied", patch.name)
        stamp.write_text(digest.hexdigest())

    subprocess.run([go, "build", "-trimpath", "-buildvcs=false", "-o", exe, "./cmd/ps4-recomp"],
                   cwd=source, env=go_env(), check=True)
    return exe


if __name__ == "__main__":
    print(build())
