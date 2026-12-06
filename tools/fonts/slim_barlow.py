#!/usr/bin/env python3
"""Writes src/resources/fonts/Barlow-*.ttf: the Barlow fonts in this folder (SIL Open Font License
1.1, https://github.com/jpt/barlow; see src/resources/fonts/OFL-Barlow.txt) with only what Dear
ImGui's font loader (stb_truetype) reads. Every character keeps its glyph, outline and advance;
gone are hinting (stb_truetype ignores it), kerning and OpenType layout (ImGui uses neither),
glyphs only reachable through layout (small caps, ligatures), and glyph names. About half the
bytes.

Run it after changing a font in this folder:
  python3 tools/fonts/slim_barlow.py
Needs fontTools (pip install fonttools).
"""
import pathlib
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

ROOT = pathlib.Path(__file__).resolve().parents[2]
WEIGHTS = ["Medium", "SemiBold", "Bold", "ExtraBold"]


def drawn(font, glyph_name):
    glyf = font["glyf"]
    coordinates, end_points, flags = glyf[glyph_name].getCoordinates(glyf)
    return list(coordinates), list(end_points), list(flags), font["hmtx"][glyph_name]


def main():
    for weight in WEIGHTS:
        full_path = ROOT / f"tools/fonts/Barlow-{weight}.ttf"
        out_path = ROOT / f"src/resources/fonts/Barlow-{weight}.ttf"
        options = subset.Options()
        options.layout_features = []
        options.drop_tables += ["GPOS", "GSUB", "GDEF", "DSIG", "hdmx", "LTSH", "VDMX", "kern",
                                "gasp"]
        options.hinting = False
        options.glyph_names = False
        options.name_IDs = ["*"]  # Keep the font's names, its copyright and license among them.
        options.name_languages = ["*"]
        options.notdef_outline = True
        font = subset.load_font(str(full_path), options)
        subsetter = subset.Subsetter(options)
        subsetter.populate(unicodes=font.getBestCmap().keys())
        subsetter.subset(font)
        subset.save_font(font, str(out_path), options)

        # Every character drawn and spaced as in the full font, with the same metrics.
        full, slim = TTFont(str(full_path)), TTFont(str(out_path))
        full_cmap, slim_cmap = full.getBestCmap(), slim.getBestCmap()
        if full_cmap.keys() != slim_cmap.keys():
            sys.exit(f"{out_path.name}: the characters differ from the full font")
        for code_point, glyph_name in full_cmap.items():
            if drawn(full, glyph_name) != drawn(slim, slim_cmap[code_point]):
                sys.exit(f"{out_path.name}: U+{code_point:04X} differs from the full font")
        for table_name, fields in (("head", ["unitsPerEm"]),
                                   ("hhea", ["ascent", "descent", "lineGap"]),
                                   ("OS/2", ["sTypoAscender", "sTypoDescender", "sTypoLineGap",
                                             "usWinAscent", "usWinDescent"])):
            for field in fields:
                if getattr(full[table_name], field) != getattr(slim[table_name], field):
                    sys.exit(f"{out_path.name}: {table_name}.{field} differs from the full font")
        print(f"{out_path.relative_to(ROOT)}: {len(slim_cmap)} characters, "
              f"{out_path.stat().st_size} bytes (full font {full_path.stat().st_size})")


if __name__ == "__main__":
    main()
