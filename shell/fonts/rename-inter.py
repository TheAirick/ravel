#!/usr/bin/env python3
"""Makes Ravel's copy of Inter from the official release: the same letters under the name "Ravel Inter".

Why another name: many people have some version of Inter installed. With two fonts of one name, Qt takes
some weights from theirs and some from ours. Only the `name` table changes; every other table is copied
byte for byte (and checked here).

    rename-inter.py <unpacked Inter-4.1.zip>/extras/ttf <output folder>      (needs fontTools)
"""
import sys
from pathlib import Path

from fontTools.ttLib import TTFont

FACES = ("Regular", "Medium", "SemiBold", "Bold", "Italic", "BoldItalic")


def main() -> int:
    source, out = Path(sys.argv[1]), Path(sys.argv[2])
    for face in FACES:
        font = TTFont(source / f"Inter-{face}.ttf", recalcBBoxes=False, recalcTimestamp=False)
        for record in font["name"].names:
            text = record.toUnicode()
            # 1, 16 and 21 family names, 4 full name; 3 unique id and 6 PostScript name have no spaces
            if record.nameID in (1, 4, 16, 21):
                record.string = text.replace("Inter", "Ravel Inter", 1)
            elif record.nameID in (3, 6):
                record.string = text.replace("Inter-", "RavelInter-", 1)
        target = out / f"RavelInter-{face}.ttf"
        font.save(target, reorderTables=None)

        before, after = TTFont(source / f"Inter-{face}.ttf").reader, TTFont(target).reader
        changed = {tag for tag in before.keys() if tag not in after or before[tag] != after[tag]}
        # head holds the file's checksum
        if changed - {"name", "head"} or set(after.keys()) != set(before.keys()):
            print(f"{face}: unexpected changes in {sorted(changed)}", file=sys.stderr)
            return 1
        print(f"{target.name}: {target.stat().st_size} bytes, changed: {sorted(changed)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
