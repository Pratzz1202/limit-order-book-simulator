#!/usr/bin/env python3
"""End-to-end test for the C++ binary Nasdaq ITCH 5.0 replay tool."""

import pathlib
import struct
import subprocess
import sys
import tempfile


def frame(payload: bytes) -> bytes:
    return struct.pack(">H", len(payload)) + payload


def ts6(ns: int) -> bytes:
    return ns.to_bytes(6, "big")


def pad8(sym: str) -> bytes:
    return sym.encode("ascii").ljust(8, b" ")[:8]


def msg_stock_directory(locate: int, sym: str) -> bytes:
    # R: 1 + 2 + 2 + 6 + 8 + 20 = 39 bytes
    return frame(b"R" + struct.pack(">HH", locate, 0) + ts6(1000) + pad8(sym) + b"\x00" * 20)


def msg_system_event(code: bytes = b"O") -> bytes:
    # S: 1 + 2 + 2 + 6 + 1 = 12 bytes (should be cleanly skipped)
    return frame(b"S" + struct.pack(">HH", 0, 0) + ts6(500) + code)


def msg_add(locate: int, ref: int, side: bytes, shares: int, sym: str, price4: int) -> bytes:
    # A: 1 + 2 + 2 + 6 + 8 + 1 + 4 + 8 + 4 = 36 bytes
    return frame(
        b"A"
        + struct.pack(">HH", locate, 0)
        + ts6(2000)
        + struct.pack(">Q", ref)
        + side
        + struct.pack(">I", shares)
        + pad8(sym)
        + struct.pack(">I", price4)
    )


def msg_add_mpid(locate: int, ref: int, side: bytes, shares: int, sym: str, price4: int, mpid: bytes) -> bytes:
    # F: 36 + 4 = 40 bytes
    return frame(
        b"F"
        + struct.pack(">HH", locate, 0)
        + ts6(2500)
        + struct.pack(">Q", ref)
        + side
        + struct.pack(">I", shares)
        + pad8(sym)
        + struct.pack(">I", price4)
        + mpid[:4].ljust(4, b" ")
    )


def msg_exec(locate: int, ref: int, shares: int, match_num: int) -> bytes:
    # E: 1 + 2 + 2 + 6 + 8 + 4 + 8 = 31 bytes
    return frame(
        b"E" + struct.pack(">HH", locate, 0) + ts6(3000) + struct.pack(">QIQ", ref, shares, match_num)
    )


def msg_exec_price(locate: int, ref: int, shares: int, match_num: int, price4: int) -> bytes:
    # C: 31 + 1 + 4 = 36 bytes
    return frame(
        b"C"
        + struct.pack(">HH", locate, 0)
        + ts6(3500)
        + struct.pack(">QIQ", ref, shares, match_num)
        + b"Y"
        + struct.pack(">I", price4)
    )


def msg_cancel(locate: int, ref: int, shares: int) -> bytes:
    # X: 1 + 2 + 2 + 6 + 8 + 4 = 23 bytes
    return frame(b"X" + struct.pack(">HH", locate, 0) + ts6(4000) + struct.pack(">QI", ref, shares))


def msg_delete(locate: int, ref: int) -> bytes:
    # D: 1 + 2 + 2 + 6 + 8 = 19 bytes
    return frame(b"D" + struct.pack(">HH", locate, 0) + ts6(4500) + struct.pack(">Q", ref))


def msg_replace(locate: int, old_ref: int, new_ref: int, shares: int, price4: int) -> bytes:
    # U: 1 + 2 + 2 + 6 + 8 + 8 + 4 + 4 = 35 bytes
    return frame(
        b"U"
        + struct.pack(">HH", locate, 0)
        + ts6(5000)
        + struct.pack(">QQII", old_ref, new_ref, shares, price4)
    )


def main() -> int:
    if len(sys.argv) != 2:
        sys.stderr.write("usage: test_itch_replay.py <itch_replay_binary>\n")
        return 2
    binary = sys.argv[1]

    # Build a synthetic ITCH 5.0 stream covering R, S, A, F, E, C, X, D, U
    # across two symbols (AAPL locate=1, MSFT locate=2) with 64-bit order refs.
    stream = b"".join(
        [
            msg_system_event(b"O"),
            msg_stock_directory(1, "AAPL"),
            msg_stock_directory(2, "MSFT"),
            # AAPL:
            msg_add(1, 10**12 + 1, b"B", 100, "AAPL", 1502500),  # bid 150.25 x 100
            msg_add_mpid(1, 10**12 + 2, b"S", 200, "AAPL", 1505000, b"NSDQ"),  # ask 150.50 x 200
            msg_exec(1, 10**12 + 2, 40, 1),  # ask -> 160
            msg_exec_price(1, 10**12 + 2, 10, 2, 1505000),  # ask -> 150
            msg_cancel(1, 10**12 + 1, 25),  # bid -> 75
            msg_add(1, 10**12 + 3, b"B", 50, "AAPL", 1503000),  # new best bid 150.30 x 50
            msg_delete(1, 10**12 + 3),  # deleted -> best bid back to 150.25 x 75
            msg_replace(1, 10**12 + 1, 10**12 + 4, 80, 1503500),  # bid moved to 150.35 x 80
            # MSFT (should be ignored when --symbol AAPL is passed):
            msg_add(2, 20**12 + 1, b"B", 500, "MSFT", 3000000),
            msg_add(2, 20**12 + 2, b"S", 500, "MSFT", 3010000),
        ]
    )

    with tempfile.TemporaryDirectory() as td:
        itch_path = pathlib.Path(td) / "sample.itch"
        itch_path.write_bytes(stream)

        for backend in ("map", "flat", "ladder"):
            cmd = [
                binary,
                str(itch_path),
                "--symbol",
                "AAPL",
                "--backend",
                backend,
                "--check-invariants-every",
                "1",
            ]
            if backend == "ladder":
                cmd += ["--ladder-min", "149.00", "--ladder-max", "152.00"]
            res = subprocess.run(cmd, capture_output=True, text=True, check=True)
            out = res.stdout
            assert "messages=13 book_ops=8 adds=3 execs=2 cancels=1 deletes=1 replaces=1" in out, out
            assert "symbol=AAPL orders=2 bestBid=150.3500 (80) bestAsk=150.5000 (150)" in out, out

        # Unfiltered replay should build both AAPL and MSFT books cleanly.
        res_all = subprocess.run(
            [binary, str(itch_path), "--backend", "flat", "--check-invariants-every", "1"],
            capture_output=True,
            text=True,
            check=True,
        )
        assert "books=2" in res_all.stdout, res_all.stdout
        assert "symbol=MSFT orders=2 bestBid=300.0000 (500) bestAsk=301.0000 (500)" in res_all.stdout, (
            res_all.stdout
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
