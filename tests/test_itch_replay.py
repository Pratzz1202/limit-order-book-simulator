#!/usr/bin/env python3
"""End-to-end positive and negative tests for the C++ binary Nasdaq ITCH 5.0 replay tool."""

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


def msg_stock_directory(locate: int, sym: str, ts_ns: int = 1000) -> bytes:
    return frame(b"R" + struct.pack(">HH", locate, 0) + ts6(ts_ns) + pad8(sym) + b"\x00" * 20)


def msg_system_event(code: bytes = b"O", ts_ns: int = 500) -> bytes:
    return frame(b"S" + struct.pack(">HH", 0, 0) + ts6(ts_ns) + code)


def msg_add(
    locate: int, ref: int, side: bytes, shares: int, sym: str, price4: int, ts_ns: int = 2000
) -> bytes:
    return frame(
        b"A"
        + struct.pack(">HH", locate, 0)
        + ts6(ts_ns)
        + struct.pack(">Q", ref)
        + side
        + struct.pack(">I", shares)
        + pad8(sym)
        + struct.pack(">I", price4)
    )


def msg_add_mpid(
    locate: int,
    ref: int,
    side: bytes,
    shares: int,
    sym: str,
    price4: int,
    mpid: bytes,
    ts_ns: int = 2500,
) -> bytes:
    return frame(
        b"F"
        + struct.pack(">HH", locate, 0)
        + ts6(ts_ns)
        + struct.pack(">Q", ref)
        + side
        + struct.pack(">I", shares)
        + pad8(sym)
        + struct.pack(">I", price4)
        + mpid[:4].ljust(4, b" ")
    )


def msg_exec(locate: int, ref: int, shares: int, match_num: int, ts_ns: int = 3000) -> bytes:
    return frame(
        b"E" + struct.pack(">HH", locate, 0) + ts6(ts_ns) + struct.pack(">QIQ", ref, shares, match_num)
    )


def msg_exec_price(
    locate: int, ref: int, shares: int, match_num: int, price4: int, ts_ns: int = 3500
) -> bytes:
    return frame(
        b"C"
        + struct.pack(">HH", locate, 0)
        + ts6(ts_ns)
        + struct.pack(">QIQ", ref, shares, match_num)
        + b"Y"
        + struct.pack(">I", price4)
    )


def msg_cancel(locate: int, ref: int, shares: int, ts_ns: int = 4000) -> bytes:
    return frame(b"X" + struct.pack(">HH", locate, 0) + ts6(ts_ns) + struct.pack(">QI", ref, shares))


def msg_delete(locate: int, ref: int, ts_ns: int = 4500) -> bytes:
    return frame(b"D" + struct.pack(">HH", locate, 0) + ts6(ts_ns) + struct.pack(">Q", ref))


def msg_replace(
    locate: int, old_ref: int, new_ref: int, shares: int, price4: int, ts_ns: int = 5000
) -> bytes:
    return frame(
        b"U"
        + struct.pack(">HH", locate, 0)
        + ts6(ts_ns)
        + struct.pack(">QQII", old_ref, new_ref, shares, price4)
    )


def expect_failure(binary: str, path: pathlib.Path, extra_args: list[str], expected_substr: str) -> None:
    res = subprocess.run([binary, str(path), *extra_args], capture_output=True, text=True)
    assert res.returncode != 0, f"expected failure ({expected_substr}), got rc=0 stdout={res.stdout}"
    assert expected_substr in res.stderr, (
        f"expected {expected_substr!r} in stderr, got: {res.stderr!r}"
    )


def main() -> int:
    if len(sys.argv) != 2:
        sys.stderr.write("usage: test_itch_replay.py <itch_replay_binary>\n")
        return 2
    binary = sys.argv[1]

    # 1. Valid multi-symbol stream covering S, R, A, F, E, C, X, D, U with 64-bit refs.
    stream = b"".join(
        [
            msg_system_event(b"O", ts_ns=500),
            msg_stock_directory(1, "AAPL", ts_ns=1000),
            msg_stock_directory(2, "MSFT", ts_ns=1100),
            msg_add(1, 10**12 + 1, b"B", 100, "AAPL", 1502500, ts_ns=2000),
            msg_add_mpid(1, 10**12 + 2, b"S", 200, "AAPL", 1505000, b"NSDQ", ts_ns=2500),
            msg_exec(1, 10**12 + 2, 40, 1, ts_ns=3000),
            msg_exec_price(1, 10**12 + 2, 10, 2, 1505000, ts_ns=3500),
            msg_cancel(1, 10**12 + 1, 25, ts_ns=4000),
            msg_add(1, 10**12 + 3, b"B", 50, "AAPL", 1503000, ts_ns=4200),
            msg_delete(1, 10**12 + 3, ts_ns=4500),
            msg_replace(1, 10**12 + 1, 10**12 + 4, 80, 1503500, ts_ns=5000),
            msg_add(2, 20**12 + 1, b"B", 500, "MSFT", 3000000, ts_ns=6000),
            msg_add(2, 20**12 + 2, b"S", 500, "MSFT", 3010000, ts_ns=6500),
        ]
    )

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        itch_path = tmp / "sample.itch"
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
            assert "book_ops/s=" in out and "ts_range_ns=500..6500" in out, out
            assert "symbol=AAPL orders=2 bestBid=150.3500 (80) bestAsk=150.5000 (150)" in out, out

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

        # 2. Negative tests: all 6 corruption / semantic failure cases must exit non-zero.
        # (a) Truncated 1-byte frame header at EOF
        bad_trunc = tmp / "truncated_header.itch"
        bad_trunc.write_bytes(msg_system_event(b"O") + b"\x00")
        expect_failure(binary, bad_trunc, [], "truncated ITCH 5.0 frame header")

        # (b) Zero-length frame followed by another message
        bad_zero = tmp / "zero_frame.itch"
        bad_zero.write_bytes(b"\x00\x00" + msg_system_event(b"O"))
        expect_failure(binary, bad_zero, [], "zero-length ITCH 5.0 frame")

        # (c) Execution larger than resting quantity
        bad_overexec = tmp / "overexec.itch"
        bad_overexec.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_add(1, 1001, b"B", 50, "AAPL", 1500000)
            + msg_exec(1, 1001, 60, 1)
        )
        expect_failure(binary, bad_overexec, [], "exceeds resting qty")

        # (d) Duplicate exchange order reference
        bad_dup = tmp / "dup_ref.itch"
        bad_dup.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_add(1, 1001, b"B", 50, "AAPL", 1500000)
            + msg_add(1, 1001, b"B", 25, "AAPL", 1500100)
        )
        expect_failure(binary, bad_dup, [], "duplicate ITCH order_ref")

        # (e) Unknown execution reference
        bad_unknown = tmp / "unknown_ref.itch"
        bad_unknown.write_bytes(msg_stock_directory(1, "AAPL") + msg_exec(1, 9999, 10, 1))
        expect_failure(binary, bad_unknown, ["--symbol", "AAPL"], "unknown ITCH order_ref")

        # (f) Crossing displayed-order addition (must not simulate matching)
        bad_cross = tmp / "crossing_add.itch"
        bad_cross.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_add(1, 1001, b"S", 100, "AAPL", 1500000)
            + msg_add(1, 1002, b"B", 100, "AAPL", 1500000)
        )
        expect_failure(binary, bad_cross, [], "crossing displayed ITCH add")

        # (g) Inconsistent stock_locate on E, C, X, D, U (with and without --symbol filter)
        bad_loc_exec = tmp / "bad_locate_exec.itch"
        bad_loc_exec.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_stock_directory(2, "MSFT")
            + msg_add(1, 1001, b"B", 100, "AAPL", 1500000)
            + msg_exec(2, 1001, 20, 1)
        )
        expect_failure(binary, bad_loc_exec, [], "stock_locate mismatch")
        expect_failure(binary, bad_loc_exec, ["--symbol", "AAPL"], "stock_locate mismatch")

        bad_loc_del = tmp / "bad_locate_del.itch"
        bad_loc_del.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_stock_directory(2, "MSFT")
            + msg_add(1, 1001, b"B", 100, "AAPL", 1500000)
            + msg_delete(2, 1001)
        )
        expect_failure(binary, bad_loc_del, ["--symbol", "AAPL"], "stock_locate mismatch")

        bad_loc_rep = tmp / "bad_locate_rep.itch"
        bad_loc_rep.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_stock_directory(2, "MSFT")
            + msg_add(1, 1001, b"B", 100, "AAPL", 1500000)
            + msg_replace(2, 1001, 1002, 50, 1500100)
        )
        expect_failure(binary, bad_loc_rep, ["--symbol", "AAPL"], "stock_locate mismatch")

        # (h) Add (A / F) with symbol contradicting R stock directory
        bad_sym_add = tmp / "bad_sym_add.itch"
        bad_sym_add.write_bytes(
            msg_stock_directory(1, "AAPL") + msg_add(1, 1001, b"B", 100, "MSFT", 1500000)
        )
        expect_failure(binary, bad_sym_add, [], "stock symbol mismatch")
        expect_failure(binary, bad_sym_add, ["--symbol", "AAPL"], "stock symbol mismatch")

        # (i) Replace (U) reusing original order_ref (new_order_ref == orig_order_ref)
        bad_self_rep = tmp / "bad_self_replace.itch"
        bad_self_rep.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_add(1, 1001, b"B", 100, "AAPL", 1500000)
            + msg_replace(1, 1001, 1001, 50, 1500100)
        )
        expect_failure(binary, bad_self_rep, [], "reuses original order_ref")

        # (j) Timestamp outside the 24-hour trading day (>= 86,400,000,000,000 ns)
        bad_ts = tmp / "bad_ts.itch"
        bad_ts.write_bytes(msg_system_event(b"O", ts_ns=86_400_000_000_000))
        expect_failure(binary, bad_ts, [], "timestamp outside trading day")

        # (k) Oversized fixed-length ITCH message (extra trailing byte on 'A' and 'E')
        bad_oversized_add = tmp / "bad_oversized_add.itch"
        raw_add = msg_add(1, 1001, b"B", 100, "AAPL", 1500000)[2:] + b"\x00"
        bad_oversized_add.write_bytes(msg_stock_directory(1, "AAPL") + frame(raw_add))
        expect_failure(binary, bad_oversized_add, [], "invalid ITCH 5.0 'A' message length")

        bad_oversized_exec = tmp / "bad_oversized_exec.itch"
        raw_exec = msg_exec(1, 1001, 10, 1)[2:] + b"\x00"
        bad_oversized_exec.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_add(1, 1001, b"B", 100, "AAPL", 1500000)
            + frame(raw_exec)
        )
        expect_failure(binary, bad_oversized_exec, [], "invalid ITCH 5.0 'E' message length")

        # (l) Same symbol assigned to two different stock locates
        bad_dup_sym = tmp / "bad_dup_sym.itch"
        bad_dup_sym.write_bytes(
            msg_stock_directory(1, "AAPL") + msg_stock_directory(2, "AAPL")
        )
        expect_failure(binary, bad_dup_sym, [], "duplicate symbol 'AAPL'")

        # (m) Empty stock symbol on R or A
        bad_empty_sym = tmp / "bad_empty_sym.itch"
        bad_empty_sym.write_bytes(msg_stock_directory(1, ""))
        expect_failure(binary, bad_empty_sym, [], "empty ITCH 'R' stock symbol")

        # (n) Truncated 1-byte unsupported message (e.g. 'H') must fail common header check
        bad_short_h = tmp / "bad_short_h.itch"
        bad_short_h.write_bytes(frame(b"H"))
        expect_failure(binary, bad_short_h, [], "truncated ITCH 5.0 common header")

        # (o) Directory supplied as input file must fail loudly (not 0 messages)
        expect_failure(binary, tmp, [], "is a directory")

        # (p) Day-wide order_ref uniqueness under --strict-unique-refs (reuse after D or U)
        bad_reuse_del = tmp / "bad_reuse_del.itch"
        bad_reuse_del.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_add(1, 1001, b"B", 100, "AAPL", 1500000)
            + msg_delete(1, 1001)
            + msg_add(1, 1001, b"B", 50, "AAPL", 1500000)
        )
        expect_failure(binary, bad_reuse_del, ["--strict-unique-refs"], "reused retired ITCH order_ref")

        bad_reuse_rep = tmp / "bad_reuse_rep.itch"
        bad_reuse_rep.write_bytes(
            msg_stock_directory(1, "AAPL")
            + msg_add(1, 1001, b"B", 100, "AAPL", 1500000)
            + msg_delete(1, 1001)
            + msg_add(1, 1002, b"B", 100, "AAPL", 1500000)
            + msg_replace(1, 1002, 1001, 50, 1500100)
        )
        expect_failure(
            binary, bad_reuse_rep, ["--strict-unique-refs"], "reused retired replacement ITCH order_ref"
        )

        # Strict reference validation covers the entire consumed feed even
        # when reconstruction is restricted to a single symbol.
        directories = msg_stock_directory(1, "AAPL") + msg_stock_directory(2, "MSFT")
        strict_filter = ["--symbol", "AAPL", "--strict-unique-refs"]
        cross_ref = tmp / "cross_symbol_ref.itch"
        cross_ref.write_bytes(
            directories + msg_add(2, 1001, b"B", 10, "MSFT", 3000000)
            + msg_delete(2, 1001) + msg_add(1, 1001, b"B", 10, "AAPL", 1500000)
        )
        expect_failure(binary, cross_ref, strict_filter, "reused retired ITCH order_ref")

        cross_mpid = tmp / "cross_symbol_mpid.itch"
        cross_mpid.write_bytes(
            directories + msg_add(1, 1001, b"B", 10, "AAPL", 1500000)
            + msg_add_mpid(2, 1001, b"B", 10, "MSFT", 3000000, b"NSDQ")
        )
        expect_failure(binary, cross_mpid, strict_filter, "duplicate ITCH order_ref")

        cross_replace = tmp / "cross_symbol_replace.itch"
        cross_replace.write_bytes(
            directories + msg_add(2, 1001, b"B", 10, "MSFT", 3000000)
            + msg_replace(2, 1001, 1002, 10, 3000100)
            + msg_add(1, 1002, b"B", 10, "AAPL", 1500000)
        )
        expect_failure(binary, cross_replace, strict_filter, "reused retired ITCH order_ref")

        filtered_replace = tmp / "filtered_replace.itch"
        filtered_replace.write_bytes(
            directories + msg_add(1, 1001, b"B", 10, "AAPL", 1500000)
            + msg_add(2, 1002, b"B", 10, "MSFT", 3000000)
            + msg_replace(2, 1002, 1001, 10, 3000100)
        )
        expect_failure(binary, filtered_replace, strict_filter, "duplicate replacement ITCH order_ref")

        # The well-formed multi-symbol stream remains valid in strict mode.
        result = subprocess.run(
            [binary, str(itch_path), *strict_filter], capture_output=True, text=True, check=True
        )
        assert "books=1" in result.stdout, result.stdout

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
