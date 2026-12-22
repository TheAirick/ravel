#!/usr/bin/env python3
"""Makes the three small fonts of test_ui_font.cpp from Liberation 2.1.5 (needs fontTools).

make-test-fonts.py <folder with the Liberation .ttf files>

Letters: ASCII and Hebrew. Like the real ones, all three have Hebrew, which Inter lacks. The name
"Liberation" is reserved (OFL), so they get names of their own.
"""

import sys
from pathlib import Path

from fontTools import subset
from fontTools.ttLib import TTFont

FACES = {
    "LiberationSans-Regular.ttf": ("Ravel Test Text", "TestText.ttf"),
    "LiberationSerif-Regular.ttf": ("Ravel Test Serif", "TestSerif.ttf"),
    "LiberationMono-Regular.ttf": ("Ravel Test Typewriter", "TestTypewriter.ttf"),
}

for source, (family, target) in FACES.items():
    font = TTFont(Path(sys.argv[1]) / source, recalcTimestamp=False)
    options = subset.Options(hinting=False, layout_features=[], name_IDs=[0, 1, 2, 3, 4, 5, 6, 13, 14])
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=[*range(0x20, 0x7F), *range(0x5D0, 0x5EB)])
    subsetter.subset(font)
    for record in font["name"].names:
        if record.nameID in (1, 3, 4):
            record.string = family
        elif record.nameID == 6:
            record.string = family.replace(" ", "")
    font.save(Path(__file__).parent / target)
