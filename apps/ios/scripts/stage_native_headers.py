#!/usr/bin/env python3
"""Expose the resolved JSON headers to Xcode without exporting crypto headers."""
import argparse
from pathlib import Path
import re
import shutil


def stage(target_info: str, destination: Path) -> None:
    clean = re.sub(r"\x1b\[[0-9;]*[a-zA-Z]", "", target_info)
    sources = []
    for line in clean.splitlines():
        match = re.search(r"-> (/.+?) -> package", line)
        if match:
            folder = Path(match[1]) / "nlohmann"
            if (folder / "json.hpp").is_file() and folder not in sources:
                sources.append(folder)
    if len(sources) != 1:
        raise ValueError("Unable to resolve unique nlohmann headers from Xmake target")
    destination.mkdir(parents=True, exist_ok=True)
    target = destination / "nlohmann"
    source_files = {file.relative_to(sources[0]): file for file in sources[0].rglob("*") if file.is_file()}
    # Preserve mtimes on a no-op build, and remove obsolete headers on upgrades.
    if target.exists():
        for file in target.rglob("*"):
            if file.is_file() and file.relative_to(target) not in source_files:
                file.unlink()
    for relative, source in source_files.items():
        output = target / relative
        if not output.is_file() or output.read_bytes() != source.read_bytes():
            output.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--target-info", required=True, type=Path)
    parser.add_argument("--destination", required=True, type=Path)
    args = parser.parse_args()
    stage(args.target_info.read_text(), args.destination)
