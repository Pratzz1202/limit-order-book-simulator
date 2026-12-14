"""Build identity stays fixed when a binary runs in another checkout."""

import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


def check(engine, revision):
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        work = root / "work"
        cwd = work / "nested"
        cwd.mkdir(parents=True)
        feed = cwd / "orders"
        feed.write_text("09:30:00 LIMIT BUY 100 1 id=1\n")

        def run(expected):
            subprocess.run([engine, feed, "--run-meta", "meta.json", "--trades-csv", "-",
                            "--events-csv", "-", "--latency-csv", "-", "--quotes-csv", "-"],
                           cwd=cwd, check=True, stdout=subprocess.DEVNULL)
            meta = json.loads((cwd / "meta.json").read_text())
            if meta["git_commit"] != revision or meta["runtime_git_commit"] != expected:
                raise AssertionError(meta)

        git = root / "common"
        private = git / "worktrees" / "work"
        private.mkdir(parents=True)
        (work / ".git").write_text("gitdir: ../common/worktrees/work\n")
        (private / "commondir").write_text("../..\n")
        (private / "HEAD").write_text("ref: refs/heads/test\n")
        ref = git / "refs/heads/test"
        ref.parent.mkdir(parents=True)
        ref.write_text("a" * 40 + "\n")
        (git / "packed-refs").write_text("b" * 40 + " refs/heads/test\n")
        run("a" * 40)
        ref.unlink()
        run("b" * 40)
        (private / "HEAD").write_text("c" * 40 + "\n")
        run("c" * 40)


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).read_text().split('"')[1])
