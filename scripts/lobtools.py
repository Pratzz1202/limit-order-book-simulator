"""Shard discovery and bounded-memory latency statistics."""

import glob
import math
import re
import os
import tempfile

__all__ = [
    "init_matplotlib_cache",
    "shard_files",
    "find_latency_files",
    "iter_latency_values",
    "LatencyDigest",
    "ensure_dir",
]

def init_matplotlib_cache():
    """Point MPLCONFIGDIR at a temp dir before matplotlib is imported.

    The plotting scripts each set it to `data/plots/.mpl`, which wrote a font
    cache into the data directory and got it committed to the repository. The
    cache is a machine-local build artifact; it belongs in TMPDIR.
    """
    os.environ.setdefault(
        "MPLCONFIGDIR", os.path.join(tempfile.gettempdir(), "lob-mpl-cache")
    )

def _parts(path):
    # The C++ writer treats a leading dot as the start of the extension.
    dot = path.rfind(".")
    if dot > max(path.rfind("/"), path.rfind("\\")):
        return path[:dot], path[dot:]
    return path, ""


def _add_suffix(path, suffix):
    stem, extension = _parts(path)
    return stem + suffix + extension


def shard_files(path):
    """Match only the output name produced by the engine for a numeric worker."""
    stem, extension = _parts(path)
    pattern = glob.escape(stem) + ".t*" + glob.escape(extension)
    exact = re.compile(re.escape(stem) + r"\.t[0-9]+" + re.escape(extension))
    return sorted(f for f in glob.iglob(pattern) if exact.fullmatch(f) and os.path.isfile(f))


def find_latency_files(path, threads=None):
    if threads is not None:
        if threads == 1:
            return [path] if os.path.isfile(path) else []
        files = [_add_suffix(path, f".t{i}") for i in range(threads)]
        return files if all(os.path.isfile(f) for f in files) else []

    if os.path.exists(path):
        return [path]
    return shard_files(path)

def iter_latency_values(paths):
    """Yield latency values from `paths` one at a time (never materialised)."""
    if isinstance(paths, str):
        paths = [paths]
    for path in paths:
        if not os.path.exists(path):
            continue
        with open(path, "r") as f:
            f.readline()  # header
            for line in f:
                line = line.strip()
                if not line:
                    continue
                val = line.rsplit(",", 1)[-1]
                try:
                    yield float(val)
                except ValueError:
                    continue

class LatencyDigest:
    """Histogram of non-negative integer nanosecond samples.

    Nanosecond latencies are small non-negative integers, so a plain histogram
    is exact up to `max_ns` and needs constant memory. Samples above `max_ns`
    are counted in one overflow bucket. Quantiles in that bucket return the observed maximum.
    """

    def __init__(self, max_ns=1_000_000):
        self.max_ns = max_ns
        self._counts = [0] * (max_ns + 1)
        self._overflow = 0
        self.count = 0
        self.total = 0.0
        self.max = 0.0

    def add(self, value):
        if not math.isfinite(value) or value < 0:
            raise ValueError("latency must be finite and non-negative")
        i = int(value)
        self.count += 1
        self.total += value
        if value > self.max:
            self.max = value
        if 0 <= i <= self.max_ns:
            self._counts[i] += 1
        else:
            self._overflow += 1

    def update(self, values):
        for v in values:
            self.add(v)
        return self

    @property
    def mean(self):
        return (self.total / self.count) if self.count else 0.0

    def percentile(self, q):
        """Value at quantile q in [0,1]."""
        if not self.count:
            return 0.0
        target = q * (self.count - 1)
        seen = 0
        for value, c in enumerate(self._counts):
            if not c:
                continue
            if seen + c > target:
                return float(value)
            seen += c
        return float(self.max)

    def percentiles(self, quantiles):
        """Several quantiles in one pass over the histogram.

        percentile() scans up to max_ns buckets, so asking for four of them
        separately walked a million-entry list four times.
        """
        out = {}
        if not self.count:
            return {q: 0.0 for q in quantiles}
        targets = sorted((q * (self.count - 1), q) for q in quantiles)
        i = 0
        seen = 0
        for value, c in enumerate(self._counts):
            if not c:
                continue
            while i < len(targets) and seen + c > targets[i][0]:
                out[targets[i][1]] = float(value)
                i += 1
            if i == len(targets):
                return out
            seen += c
        while i < len(targets):
            out[targets[i][1]] = float(self.max)
            i += 1
        return out

    def summary(self):
        p = self.percentiles([0.50, 0.95, 0.99, 0.999])
        return {
            "count": self.count,
            "mean": self.mean,
            "p50": p[0.50],
            "p95": p[0.95],
            "p99": p[0.99],
            "p999": p[0.999],
            "max": self.max,
            "overflow": self._overflow,
        }

def ensure_dir(path):
    if path:
        os.makedirs(path, exist_ok=True)
