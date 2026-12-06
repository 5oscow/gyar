#!/usr/bin/env python3
"""Writes src/resources/fonts/MaterialIcons-Regular.ttf: the Material Icons font in this folder
(Apache License 2.0, https://github.com/google/material-design-icons) with only the icons gyar's
code uses (icons::kName, see src/aim/common/mat_icons.h). The app then ships about 20 KB of it
instead of 350 KB.

Run it after using an icon the shipped font does not have yet (IconFontTest says which):
  python3 tools/icons/subset_icons.py
Needs fontTools (pip install fonttools).
"""
import pathlib
import re
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

ROOT = pathlib.Path(__file__).resolve().parents[2]
FULL = ROOT / "tools/icons/MaterialIcons-Regular.ttf"
OUT = ROOT / "src/resources/fonts/MaterialIcons-Regular.ttf"


def icon_code_points():
    text = (ROOT / "src/aim/common/mat_icons.h").read_text()
    return {
        name: int(code, 16)
        for name, code in re.findall(r'inline const char\* (k\w+) = "\\u([0-9a-fA-F]{4})";', text)
    }


def used_icon_names():
    names = set()
    for path in (ROOT / "src").rglob("*"):
        if path.suffix in (".cc", ".h", ".mm") and path.name != "mat_icons.h":
            names.update(re.findall(r"icons::(k\w+)", path.read_text(errors="replace")))
    return names


def outline(font, code_point):
    glyf = font["glyf"]
    name = font.getBestCmap()[code_point]
    coordinates, end_points, flags = glyf[name].getCoordinates(glyf)
    return list(coordinates), list(end_points), list(flags), font["hmtx"][name]


def main():
    table = icon_code_points()
    used = used_icon_names()
    unknown = sorted(used - table.keys())
    if unknown:
        sys.exit(f"Not in mat_icons.h: {', '.join(unknown)}")
    code_points = {table[name] for name in used}

    options = subset.Options()
    options.layout_features = []  # ImGui looks glyphs up by code point (no ligatures).
    options.name_IDs = ["*"]  # Keep the font's names, its license notice among them.
    options.name_languages = ["*"]
    options.notdef_outline = True
    font = subset.load_font(str(FULL), options)
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=sorted(code_points))
    subsetter.subset(font)
    subset.save_font(font, str(OUT), options)

    # The icons kept are exactly the ones used, each drawn and spaced as in the full font, and the
    # font's metrics are unchanged.
    full, small = TTFont(str(FULL)), TTFont(str(OUT))
    missing = code_points - small.getBestCmap().keys()
    extra = small.getBestCmap().keys() - code_points
    if missing or extra:
        sys.exit(f"Subset code points differ: missing {sorted(missing)}, extra {sorted(extra)}")
    for code_point in sorted(code_points):
        if outline(full, code_point) != outline(small, code_point):
            sys.exit(f"U+{code_point:04X} differs from the full font")
    for table_name, fields in (("head", ["unitsPerEm"]),
                               ("hhea", ["ascent", "descent", "lineGap"]),
                               ("OS/2", ["sTypoAscender", "sTypoDescender", "sTypoLineGap",
                                         "usWinAscent", "usWinDescent"])):
        for field in fields:
            if getattr(full[table_name], field) != getattr(small[table_name], field):
                sys.exit(f"{table_name}.{field} differs from the full font")
    print(f"{OUT.relative_to(ROOT)}: {len(code_points)} icons, {OUT.stat().st_size} bytes "
          f"(full font {FULL.stat().st_size})")


if __name__ == "__main__":
    main()
