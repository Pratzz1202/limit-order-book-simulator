"""Exact offsets since midnight, shared by replay and market studies."""

NS = 10**9


def parse_ns(value, units=1):
    whole, dot, part = value.partition(".")
    if (not whole.isascii() or not whole.isdigit() or
            (dot and (not part.isascii() or not part.isdigit() or len(part) > 9))):
        raise ValueError(f"invalid timestamp {value!r}")
    nanos, remainder = divmod(int(whole) * NS + int(part.ljust(9, "0")), units)
    if remainder or nanos >= 86400 * NS:
        raise ValueError(f"timestamp outside day or finer than nanoseconds: {value!r}")
    return nanos


def clock(t):
    if not 0 <= t < 86400 * NS:
        raise ValueError("timestamp outside day")
    sec, ns = divmod(t, NS)
    base = f"{sec//3600:02}:{sec//60%60:02}:{sec%60:02}"
    return f"{base}.{ns:09}" if ns else base
