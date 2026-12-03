#!/usr/bin/env python3
"""Test folders come in through pp_add_test_subdirectory only (cpp-source-layout CS008).

A bare add_subdirectory() of a tests/ folder is added whether the tests are on or not, and a configure with them off
(an app's release and phone builds) then meets a test target it cannot build (pp-cpp-core v1.0.1:
people/peers/tests). pp_add_test_subdirectory is pp-cpp-core's (its PpCoreTesting).

  python3 scripts/check/check_test_subdirs.py
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CALL = re.compile(r"(?<![\w])add_subdirectory\s*\(\s*\"?([^\s\")]+)")


def main() -> int:
    files = subprocess.run(
        ["git", "ls-files", "CMakeLists.txt", "*/CMakeLists.txt", "*.cmake"],
        cwd=ROOT, capture_output=True, text=True, check=True,
    ).stdout.split()
    bad: list[str] = []
    for name in files:
        if name.startswith("third_party/"):
            continue
        for number, line in enumerate((ROOT / name).read_text(errors="ignore").splitlines(), 1):
            if line.lstrip().startswith("#"):
                continue
            for match in CALL.finditer(line):
                if "tests" in match.group(1).split("/"):
                    bad.append(f"{name}:{number}: {line.strip()}")
    for site in bad:
        print(f"FAIL: a test folder added without pp_add_test_subdirectory: {site}")
    if bad:
        return 1
    print("test subdirectories: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
