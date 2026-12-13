"""Restart from every boundary in a mixed feed, then damage the recorded session."""

from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


FEED = """# opens on two symbols
09:30:00 LIMIT SELL 100 12 id=1 peak=3 owner=seller
09:30:00 LIMIT SELL 100 6 id=2 tif=GTD gtd=09:31:00
09:30:00 LIMIT SELL 101 8 id=3 tif=GTD gtd=09:31:00
09:30:01 MARKET BUY 4 owner=buyer
09:30:02 LIMIT BUY 99 7 id=9
09:30:02 LIMIT BUY 0 3 id=10 peg=PRIMARY
09:30:03 MODIFY id=2 price=100 qty=9
09:30:03 LIMIT BUY 99 1 id=9

invalid
O,09:30:03,XYZ
A,09:30:04,11,BUY,104,9,GTC,XYZ
A,09:30:04,12,SELL,100,5,GTC,XYZ
09:30:05 MARKET BUY 2
C,09:30:06,XYZ
09:30:07 MODIFY id=9 price=99.5 qty=5
09:31:00 MARKET SELL 7
09:31:01 MARKET BUY 1"""


def test(exe, root):
    def run(*args, fail=False):
        result = subprocess.run([exe, *args], text=True, capture_output=True, timeout=10)
        if result.returncode != int(fail) or (fail and result.stdout):
            raise AssertionError(result)
        return result.stdout

    feed = root / "feed"
    feed.write_text(FEED)
    states = set()
    for i in range(len(FEED.splitlines()) + 1):
        directory = root / str(i)
        expected = run("record", feed, str(i), directory)
        actual = run("resume", directory)
        if actual != expected or "lines=19 " not in actual:
            raise AssertionError((actual, expected))
        states.add(actual.split("state=")[1].split()[0])
    if len(states) != 1:
        raise AssertionError("checkpoint changed the uninterrupted path")
    run("record", feed, "99", root / "invalid", fail=True)
    run("record", feed, "2", root / "2", fail=True)
    target = root / "7"
    for filename in ("snapshot", "journal", "seal"):
        path = target / filename
        data = path.read_bytes()
        lines = data.splitlines(keepends=True)
        for bad in [data[:-1], b"".join(lines[:-1]), data + b"extra\n",
                    data.replace(b"100", b"101", 1) if b"100" in data else b"X" + data[1:],
                    (root / "8" / filename).read_bytes()]:
            path.write_bytes(bad)
            run("resume", target, fail=True)
        path.write_bytes(data)
    run("resume", target)
    extra = root / "extra"
    extra.write_text("09:31:02 LIMIT SELL 120 5\n09:31:03 MARKET BUY 20")
    feed.write_text(FEED + "\n" + extra.read_text())
    expected = run("record", feed, "19", root / "whole")
    feed.unlink()
    actual = run("extend", target, extra, root / "extended")
    if actual != expected or actual != run("resume", root / "extended"):
        raise AssertionError("continuation differs from uninterrupted replay")
    (target / "seal").unlink()
    run("extend", target, extra, root / "broken", fail=True)
    if (root / "broken").exists():
        raise AssertionError("unverified session was extended")


if __name__ == "__main__":
    with TemporaryDirectory() as temp:
        test(sys.argv[1], Path(temp))
