"""Check that Arduino's source tree can be installed on case-insensitive filesystems.

Usage: python3 -I tools/check_header_paths.py
"""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src"


def main():
    seen = {}
    for path in sorted(SRC.rglob("*")):
        name = path.relative_to(SRC).as_posix()
        key = name.casefold()
        if key in seen:
            sys.exit(f"case-insensitive path collision: {seen[key]} and {name}")
        seen[key] = name

    properties = dict(line.split("=", 1) for line in
                      (ROOT / "library.properties").read_text().splitlines()
                      if "=" in line and not line.startswith("#"))
    arduino = properties.get("includes")
    platformio = json.loads((ROOT / "library.json").read_text()).get("headers")
    if not arduino or arduino != platformio:
        sys.exit("Arduino and PlatformIO entry headers differ")
    if arduino not in {p.name for p in SRC.iterdir() if p.is_file()}:
        sys.exit(f"declared entry header does not exist with exact case: {arduino}")
    print(f"no case-insensitive source path collisions; entry header: {arduino}")


if __name__ == "__main__":
    main()
