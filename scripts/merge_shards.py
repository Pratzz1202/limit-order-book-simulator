import argparse
import csv
import heapq
import os
import re
import shutil
import sys
import tempfile

from lobtools import sharded_patterns

SHARD_RE = re.compile(r"\.t\d+(?:\.[^/\\]+)?$")

def find_shards(path):
    import glob as _glob
    files = []
    for pat in sharded_patterns(path):
        for match in _glob.glob(pat):
            if SHARD_RE.search(match):
                files.append(match)
    stem, suffix = os.path.splitext(path)
    parse_path = stem + ".parse" + suffix
    if files and os.path.isfile(parse_path):
        files.append(parse_path)
    return sorted(set(files))

def parse_seq(row):
    if not row:
        return None
    try:
        return int(row[0])
    except Exception:
        return None

def merge_by_seq(files, out_path):
    readers = []
    try:
        return _merge_by_seq(files, out_path, readers)
    finally:
        for f, _ in readers:
            try:
                f.close()
            except OSError:
                pass

def _merge_by_seq(files, out_path, readers):
    heap = []
    header = None

    # Heap entries index nonempty readers. A shard may contain only a header.
    for path in files:
        f = open(path, "r", newline="")
        r = csv.reader(f)
        h = next(r, None)
        if h is None:
            f.close()
            continue
        if header is None:
            header = h
        elif header != h:
            f.close()
            raise ValueError(f"inconsistent shard header in {path}")
        row = next(r, None)
        if row is None:
            f.close()   # empty shard: nothing to merge from it
            continue
        seq = parse_seq(row)
        if seq is None:
            f.close()
            return False
        readers.append((f, r))  # ownership transfers to the caller's finally
        heapq.heappush(heap, (seq, len(readers) - 1, row))

    out_dir = os.path.dirname(os.path.abspath(out_path)) or "."
    fd, tmp_path = tempfile.mkstemp(prefix=".merge_", suffix=".tmp", dir=out_dir)
    ok = False
    try:
        with os.fdopen(fd, "w", newline="") as out:
            w = csv.writer(out, lineterminator="\n")
            if header:
                w.writerow(header)
            while heap:
                seq, idx, row = heapq.heappop(heap)
                w.writerow(row)
                f, r = readers[idx]
                nxt = next(r, None)
                if nxt is not None:
                    nseq = parse_seq(nxt)
                    if nseq is None or nseq < seq:
                        return False
                    heapq.heappush(heap, (nseq, idx, nxt))
        os.replace(tmp_path, out_path)
        ok = True
        return True
    finally:
        if not ok and os.path.exists(tmp_path):
            os.unlink(tmp_path)

def concat_files(files, out_path):
    header = None
    out_dir = os.path.dirname(os.path.abspath(out_path)) or "."
    fd, tmp_path = tempfile.mkstemp(prefix=".concat_", suffix=".tmp", dir=out_dir)
    ok = False
    try:
        with os.fdopen(fd, "w", newline="") as out:
            w = csv.writer(out, lineterminator="\n")
            for path in files:
                with open(path, "r", newline="") as f:
                    r = csv.reader(f)
                    h = next(r, None)
                    if h is None:
                        continue
                    if header is None:
                        header = h
                        w.writerow(header)
                    elif header != h:
                        raise ValueError(f"inconsistent shard header in {path}")
                    for row in r:
                        w.writerow(row)
        os.replace(tmp_path, out_path)
        ok = True
    finally:
        if not ok and os.path.exists(tmp_path):
            os.unlink(tmp_path)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", required=True, help="Base path, e.g., data/quotes.csv")
    ap.add_argument("--out", default="", help="Output merged file (default: input + .merged.csv)")
    ap.add_argument("--no-merge", action="store_true", help="Concatenate instead of seq-merge")
    args = ap.parse_args()

    in_path = args.input
    shards = find_shards(in_path)
    if not shards:
        if os.path.exists(in_path):
            out_path = args.out or (in_path + ".merged.csv")
            if os.path.abspath(in_path) != os.path.abspath(out_path):
                shutil.copyfile(in_path, out_path)
            print(f"[merge] no shards found; copied -> {out_path}")
            return
        print(f"[merge] no input or shards found for {in_path}", file=sys.stderr)
        sys.exit(1)

    out_path = args.out or (in_path + ".merged.csv")
    if args.no_merge:
        concat_files(shards, out_path)
        print(f"[merge] concatenated {len(shards)} shards -> {out_path}")
        return

    ok = merge_by_seq(shards, out_path)
    if not ok:
        sys.exit("[merge] invalid or unordered sequence in input")
    print(f"[merge] merged {len(shards)} shards -> {out_path}")

if __name__ == "__main__":
    main()
