"""Test row alignment over a hidden execution and exact visible depth checks."""

from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


def run(engine, work):
    messages = work / "messages.csv"
    messages.write_text("34200,1,1,5,1000000,1\n34200,5,10,3,1000000,1\n"
                        "34201,1,2,7,999900,1\n34202,4,1,2,1000000,1\n34203,3,1,3,1000000,1\n")
    book = work / "book.csv"
    empty = "9999999999,0,"
    first = empty + "1000000,5," + empty + "-9999999999,0\n"
    both = empty + "1000000,5," + empty + "999900,7\n"
    reduced = both.replace("1000000,5", "1000000,3")
    last = first.replace("1000000,5", "999900,7")
    reference = first * 2 + both + reduced + last
    script = Path(__file__).resolve().parents[1] / "scripts" / "regress_lobster.py"
    cmd = [sys.executable, script, "--engine", engine, "--messages", messages, "--orderbook",
           book, "--depth", "2", "--tolerance", "0", "--workdir", work]
    cases = [(reference, 0), (reference + last, 1), (reference[:-len(last)], 1),
             (reference.replace("999900,7", "999900,6"), 1),
             (reference.replace("999900,7", "999901,7"), 1),
             (reference.replace("999900,7", "-9999999999,0"), 1)]
    for data, expected in cases:
        book.write_text(data)
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=10)
        if result.returncode != expected:
            raise AssertionError(f"expected {expected}, got {result.returncode}: {result.stderr}")


if __name__ == "__main__":
    with TemporaryDirectory() as temp:
        run(sys.argv[1], Path(temp))
