"""Get PS4Recomp, at the commit in recomp/upstream.rev, into toolchain/PS4Recomp. The checkout is never changed."""
import subprocess
import sys

import config

repo = config.root / "toolchain/PS4Recomp"


def prepare():
    revision = (config.root / "recomp/upstream.rev").read_text().strip()
    git = ["git", "-C", repo]
    if not repo.exists():
        repo.parent.mkdir(exist_ok=True)
        subprocess.run(["git", "clone", "--no-checkout", "https://github.com/wie-project/PS4Recomp.git", repo], check=True)
        subprocess.run([*git, "checkout", "--detach", revision], check=True)
    actual = subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip()
    if actual != revision:
        sys.exit(f"{repo} is at another commit than recomp/upstream.rev; it is left as it is. "
                 "Move it away, or check out " + revision)
    # The one library of it that our runtime uses.
    if not (repo / "3rdparty/minimp3/minimp3.h").is_file():
        subprocess.run([*git, "submodule", "update", "--init", "3rdparty/minimp3"], check=True)
    print("PS4Recomp", actual)


if __name__ == "__main__":
    prepare()
