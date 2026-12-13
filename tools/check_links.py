"""Check relative Markdown links in the repository (M8 release tooling).

Skips build directories and the vendored renderer/mpc-vr submodule. Exits
non-zero when a relative link points at a missing file, so CI can run it.
"""
import os
import re
import sys
from urllib.parse import unquote

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP = {".git", "build", "build-frc", "build-vk", "build-samples", "build-ref",
        "node_modules", "mpc-vr"}
LINK = re.compile(r"!?\[[^\]]*\]\(([^)]+)\)")


def main():
    documents = []
    for base, dirs, names in os.walk(ROOT):
        dirs[:] = [d for d in dirs if d not in SKIP]
        for name in names:
            if name.endswith(".md"):
                documents.append(os.path.join(base, name))
    broken = []
    for document in documents:
        relative = os.path.relpath(document, ROOT)
        text = open(document, encoding="utf-8").read()
        for match in LINK.finditer(text):
            target = match.group(1).strip()
            if target.startswith(("http://", "https://", "mailto:", "#", "<")):
                continue
            target = target.split("#")[0]
            if not target:
                continue
            path = os.path.normpath(os.path.join(os.path.dirname(document), unquote(target)))
            if not os.path.exists(path):
                broken.append((relative, target))
    print(f"files={len(documents)} broken={len(broken)}")
    for document, target in broken:
        print(f"  {document} -> {target}")
    return 1 if broken else 0


if __name__ == "__main__":
    sys.exit(main())
