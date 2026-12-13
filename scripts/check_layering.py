"""Check project include dependencies from the repository root."""

import os
import re
import sys

# What each layer is allowed to include from. A layer may always include itself.
ALLOWED = {
    "domain":  set(),                                   # the model depends on nothing
    "feed":    {"domain"},                              # decodes input into domain types
    "io":      {"domain"},                              # renders domain types outward
    "app":     {"domain", "feed", "io"},                # policy wires the others together
    "runtime": {"domain", "feed", "io", "app"},         # process concerns sit outermost
}

INCLUDE = re.compile(r'^\s*#include\s+"([^"]+)"', re.M)

def layer_of(path):
    parts = path.replace("\\", "/").split("/")
    for i, p in enumerate(parts):
        if p in ("include", "src") and i + 1 < len(parts):
            nxt = parts[i + 1]
            if nxt in ALLOWED:
                return nxt
            if p == "src" and nxt == "main.cpp":
                return "runtime"
    return None

def main():
    violations = []
    checked = 0
    for root, dirs, files in os.walk("."):
        dirs[:] = [
            d for d in dirs
            if d not in (".git", ".venv", "venv", "build")
            and not d.startswith(("build-", "cmake-build-"))
        ]
        for name in files:
            if not name.endswith((".h", ".cpp")):
                continue
            path = os.path.join(root, name)
            src_layer = layer_of(path)
            if src_layer is None:
                continue
            checked += 1
            with open(path, encoding="utf-8") as f:
                content = f.read()
            for inc in INCLUDE.findall(content):
                dep = inc.split("/")[0]
                if dep not in ALLOWED or dep == src_layer:
                    continue
                if dep not in ALLOWED[src_layer]:
                    violations.append(f"{path}: {src_layer}/ must not include {dep}/ ({inc})")

    for v in sorted(violations):
        print(v, file=sys.stderr)
    if violations:
        print(f"\n{len(violations)} layering violation(s)", file=sys.stderr)
        return 1
    print(f"[layering] {checked} files checked, no violations")
    print("[layering] domain <- feed, io <- app <- runtime")
    return 0

if __name__ == "__main__":
    sys.exit(main())
