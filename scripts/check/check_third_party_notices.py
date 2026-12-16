#!/usr/bin/env python3
"""THIRD_PARTY_NOTICES.md is in step with the third-party code in this repository (pp-specs cpp-source-layout CS023).

Every FetchContent_Declare of a repository outside people-post, in a tracked CMake file, has a row naming the
component and its tag, and every row names a fetch that is still there. A vendored folder (third_party/, vendor/,
extern/) needs a section of its own: there is none today, so one appearing fails until its section is written.

  python3 scripts/check/check_third_party_notices.py
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NOTICES = ROOT / "THIRD_PARTY_NOTICES.md"
DECLARE = re.compile(r"FetchContent_Declare\s*\(\s*(\w+)([^)]*)\)", re.S)
REPO = re.compile(r"GIT_REPOSITORY\s+(\S+)")
TAG = re.compile(r"GIT_TAG\s+(\S+)")
ROW = re.compile(r"^\|\s*([\w.+-]+)\s*\|\s*(\S+)\s*\|")
VENDORED = re.compile(r"(^|/)(third_party|vendor|extern)/")


def tracked(*patterns: str) -> list[str]:
    out = subprocess.run(["git", "ls-files", *patterns], cwd=ROOT, capture_output=True, text=True, check=True)
    return [line for line in out.stdout.splitlines() if line]


def fetches() -> dict[str, tuple[str, str]]:
    """Third-party fetches: name -> (tag, file)."""
    found: dict[str, tuple[str, str]] = {}
    for path in tracked("*.cmake", "*CMakeLists.txt"):
        text = (ROOT / path).read_text(encoding="utf-8")
        for m in DECLARE.finditer(text):
            repo, tag = REPO.search(m.group(2)), TAG.search(m.group(2))
            if not repo or not tag or "people-post" in repo.group(1) or repo.group(1).startswith("${"):
                continue
            found[m.group(1).lower()] = (tag.group(1), path)
    return found


def rows() -> dict[str, str]:
    """The notices' table rows: component -> version (the header and its rule are not rows)."""
    out: dict[str, str] = {}
    for line in NOTICES.read_text(encoding="utf-8").splitlines():
        m = ROW.match(line)
        if m and m.group(1) != "Component" and not set(m.group(1)) <= set("-"):
            out[m.group(1).lower()] = m.group(2)
    return out


def main() -> int:
    if not NOTICES.exists():
        print("THIRD_PARTY_NOTICES.md is missing (CS023: every repository has one, even one that carries nothing)")
        return 1
    errors: list[str] = []
    listed = rows()
    for name, (tag, path) in sorted(fetches().items()):
        if name not in listed:
            errors.append(f"{path} fetches {name} {tag}: no row in THIRD_PARTY_NOTICES.md")
        elif listed[name] != tag:
            errors.append(f"{path} fetches {name} {tag}: THIRD_PARTY_NOTICES.md says {listed[name]}")
    for name in sorted(set(listed) - set(fetches())):
        errors.append(f"THIRD_PARTY_NOTICES.md lists {name}: nothing fetches it any more")
    vendored = sorted({VENDORED.search(p).group(0) for p in tracked() if VENDORED.search(p)})
    for folder in vendored:
        errors.append(f"{folder} is vendored: give it a section in THIRD_PARTY_NOTICES.md (and this check a rule)")
    for e in errors:
        print(e)
    if not errors:
        print("THIRD_PARTY_NOTICES.md is in step")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
