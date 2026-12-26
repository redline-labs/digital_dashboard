#!/usr/bin/env python3
"""Upward includes inside the boards: a board's top/ may include its other directories, and those only themselves.

    sims/tools/check_layers.py

For a look by hand. Between the other layers (common, cpu, soc, host) the CMake targets say it: an upward include
does not compile.
"""
from __future__ import annotations

import os
import re
import sys
from pathlib import Path

BOARDS = Path(__file__).resolve().parent.parent / "boards"
LOWER = {"board", "plant", "config"}
INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.MULTILINE)


def resolve(includer: Path, name: str) -> Path | None:
    """The file an include reaches, as the compiler finds it."""
    for directory in (includer.parent, BOARDS):
        path = Path(os.path.normpath(directory / name))
        if path.is_file():
            return path
    return None


def violations() -> list[str]:
    found: list[str] = []
    for path in sorted(BOARDS.rglob("*")):
        parts = path.relative_to(BOARDS).parts
        if path.suffix not in (".cpp", ".h", ".inc") or len(parts) < 3 or parts[1] not in LOWER:
            continue
        for name in INCLUDE.findall(path.read_text()):
            target = resolve(path, name)
            if target is None or not target.is_relative_to(BOARDS):
                continue
            if target.relative_to(BOARDS).parts[:2] != parts[:2]:
                found.append(f"{path.relative_to(BOARDS)} -> {target.relative_to(BOARDS)}")
    return found


if __name__ == "__main__":
    upward = violations()
    for line in upward:
        print(f"upward include: {line}")
    sys.exit(1 if upward else 0)
