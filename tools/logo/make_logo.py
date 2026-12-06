"""Draws the gyar logo: a tilted, glitch-torn liquid-chrome crosshair on an acid gradient, with a
headshot starburst, a hitmarker sticker, tape, sparkles and a REC tag.

Run on macOS: python3 tools/logo/make_logo.py
It writes tools/logo/logo.svg (the master, with Chakra Petch from tools/logo/fonts embedded), renders it
with Quick Look (qlmanage, headless) and from that writes tools/logo/logo_large.png (the README image),
src/resources/images/logo.png (the app's), src/logo.ico (Windows) and packaging/macos/gyar.icns.
Needs Pillow.
"""
import base64, math, os, random, shutil, subprocess, sys, tempfile

from PIL import Image, ImageDraw

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
HERE = os.path.dirname(os.path.abspath(__file__))
FONTS = os.path.join(HERE, 'fonts')
PINK, LIME, PURP, CYAN, YEL, INK = '#FF2E93', '#C6FF00', '#6B2BFF', '#00F0FF', '#FFE600', '#0A0710'
TILT = -15  # degrees the main crosshair leans


def f(v):
    return f'{v:.1f}'


def pts(ps):
    return ' '.join(f'{f(x)},{f(y)}' for x, y in ps)


def sparkle(cx, cy, r, fill, opacity=1.0):
    k = r * 0.18
    d = (f'M{f(cx)} {f(cy - r)} Q{f(cx + k)} {f(cy - k)} {f(cx + r)} {f(cy)} '
         f'Q{f(cx + k)} {f(cy + k)} {f(cx)} {f(cy + r)} Q{f(cx - k)} {f(cy + k)} {f(cx - r)} {f(cy)} '
         f'Q{f(cx - k)} {f(cy - k)} {f(cx)} {f(cy - r)}Z')
    return f'<path d="{d}" fill="{fill}" opacity="{opacity}"/>'


def reticle(cx, cy, r, width, arm_in, arm_out):
    arms = ''.join(f'<line x1="{f(cx + dx * arm_in)}" y1="{f(cy + dy * arm_in)}" '
                   f'x2="{f(cx + dx * arm_out)}" y2="{f(cy + dy * arm_out)}"/>'
                   for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)))
    return (f'<g transform="rotate({TILT} {cx} {cy})"><circle cx="{cx}" cy="{cy}" r="{r}" fill="none" '
            f'stroke-width="{width}"/><g stroke-width="{width}" stroke-linecap="round">{arms}</g></g>')


def hitmarker(size, width, color):
    lines = ''.join(f'<line x1="{f(dx * size * 0.35)}" y1="{f(dy * size * 0.35)}" '
                    f'x2="{f(dx * size)}" y2="{f(dy * size)}"/>'
                    for dx, dy in ((1, 1), (-1, 1), (1, -1), (-1, -1)))
    return f'<g stroke="{color}" stroke-width="{width}" stroke-linecap="round">{lines}</g>'


def font_face(family, file_name):
    data = base64.b64encode(open(os.path.join(FONTS, file_name), 'rb').read()).decode()
    return f"@font-face{{font-family:'{family}';src:url(data:font/ttf;base64,{data}) format('truetype');}}"


def svg():
    cx, cy = 500, 520
    ret = reticle(cx, cy, 215, 60, 120, 330)
    ret_outline = ret.replace('stroke-width="60"', 'stroke-width="78"')
    core = (f'<g stroke="{CYAN}" transform="translate(-14 -2)">{ret}</g>'
            f'<g stroke="{PINK}" transform="translate(14 5)">{ret}</g>'
            f'<g stroke="{INK}">{ret_outline}</g><g stroke="url(#chrome)">{ret}</g>')
    bands = [(250, 30, -50), (430, 22, 40), (600, 40, -66), (760, 20, 52)]
    band_clips = ''.join(f'<clipPath id="band{i}"><rect x="0" y="{y}" width="1024" height="{h}"/></clipPath>'
                         for i, (y, h, _) in enumerate(bands))
    slices = ''.join(f'<g clip-path="url(#band{i})"><rect x="0" y="{y}" width="1024" height="{h}" '
                     f'fill="{PURP}" opacity="0.9"/><g transform="translate({dx} 0)">{core}</g></g>'
                     for i, (y, h, dx) in enumerate(bands))
    halftone = ''.join(f'<circle cx="{x * 28 + 14}" cy="{y * 28 + 14}" r="{f(1.5 + 6 * ((x + y) / 72))}"/>'
                       for x in range(37) for y in range(37) if x + y > 34)
    star = [((96 if i % 2 == 0 else 70) * math.cos(math.radians(i * 15 - 90)),
             (96 if i % 2 == 0 else 70) * math.sin(math.radians(i * 15 - 90))) for i in range(24)]
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">
<title>gyar</title>
<defs>
  <style>{font_face('gyar Chakra Bold', 'ChakraPetch-Bold.ttf')}{font_face('gyar Chakra', 'ChakraPetch-SemiBold.ttf')}</style>
  <clipPath id="icon"><rect x="100" y="100" width="824" height="824" rx="186"/></clipPath>
  <filter id="grain" x="0" y="0" width="100%" height="100%"><feTurbulence type="fractalNoise" baseFrequency="0.9" numOctaves="2" seed="3"/><feColorMatrix values="0 0 0 0 1  0 0 0 0 1  0 0 0 0 1  0 0 0 0.9 0"/></filter>
  <filter id="wobble" x="-10%" y="-10%" width="120%" height="120%"><feTurbulence type="turbulence" baseFrequency="0.012" numOctaves="2" seed="5" result="t"/><feDisplacementMap in="SourceGraphic" in2="t" scale="22" xChannelSelector="R" yChannelSelector="G"/></filter>
  <filter id="blur" x="-80%" y="-80%" width="260%" height="260%"><feGaussianBlur stdDeviation="50"/></filter>
  <filter id="shadow" x="-30%" y="-30%" width="160%" height="160%"><feDropShadow dx="10" dy="14" stdDeviation="8" flood-color="#000" flood-opacity="0.55"/></filter>
  <linearGradient id="chrome" x1="0" y1="230" x2="0" y2="800" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#FFFFFF"/><stop offset="0.3" stop-color="#C9D2E6"/><stop offset="0.48" stop-color="#5A4C8C"/><stop offset="0.52" stop-color="#2A1F4A"/><stop offset="0.6" stop-color="#FF9BD0"/><stop offset="0.8" stop-color="#E9F6FF"/><stop offset="1" stop-color="#8FA0C8"/></linearGradient>
  {band_clips}
</defs>
<g clip-path="url(#icon)">
<rect width="1024" height="1024" fill="{PURP}"/>
<circle cx="230" cy="220" r="420" fill="{PINK}" filter="url(#blur)"/>
<circle cx="880" cy="900" r="380" fill="{LIME}" filter="url(#blur)" opacity="0.95"/>
<circle cx="900" cy="250" r="200" fill="{CYAN}" filter="url(#blur)" opacity="0.7"/>
<g fill="{INK}" opacity="0.28">{halftone}</g>
<g filter="url(#wobble)"><g stroke="{INK}" transform="translate(16 20)" opacity="0.8">{ret}</g>{core}{slices}</g>
<circle cx="{cx}" cy="{cy}" r="44" fill="{LIME}" stroke="{INK}" stroke-width="10"/>
<g transform="translate(805 235) rotate(16)" filter="url(#shadow)"><polygon points="{pts([(x * 1.12, y * 1.12) for x, y in star])}" fill="#fff"/><polygon points="{pts(star)}" fill="{YEL}"/><text x="0" y="19" font-family="gyar Chakra Bold" font-weight="bold" font-size="54" text-anchor="middle" fill="{INK}">HS</text></g>
<g transform="translate(240 820) rotate(-16)" filter="url(#shadow)"><circle r="78" fill="#fff"/><circle r="64" fill="{PINK}"/>{hitmarker(44, 13, INK)}</g>
<rect x="700" y="770" width="190" height="52" fill="#F3EBD8" opacity="0.75" transform="rotate(30 795 796)"/>
<text x="150" y="190" font-family="gyar Chakra" font-weight="600" font-size="32" fill="#fff">REC</text><circle cx="234" cy="179" r="8" fill="#fff"/>
{sparkle(205, 330, 54, '#fff')}{sparkle(860, 620, 40, '#fff')}{sparkle(640, 170, 26, '#fff', 0.9)}
<rect width="1024" height="1024" filter="url(#grain)" opacity="0.16" style="mix-blend-mode:overlay"/>
</g>
</svg>
'''


def render(svg_path):
    """Renders the SVG at 1024px with Quick Look and cuts the rounded square out of it."""
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(['qlmanage', '-t', '-s', '1024', '-o', tmp, svg_path], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        im = Image.open(os.path.join(tmp, os.path.basename(svg_path) + '.png')).convert('RGBA')
    s = 4
    mask = Image.new('L', (1024 * s, 1024 * s), 0)
    ImageDraw.Draw(mask).rounded_rectangle([100 * s, 100 * s, 924 * s, 924 * s], radius=186 * s, fill=255)
    im.putalpha(mask.resize((1024, 1024), Image.LANCZOS))
    return im


def main():
    if not shutil.which('qlmanage'):
        sys.exit('This script renders with macOS Quick Look (qlmanage).')
    images = os.path.join(ROOT, 'src', 'resources', 'images')
    svg_path = os.path.join(HERE, 'logo.svg')
    open(svg_path, 'w').write(svg())
    icon = render(svg_path)
    size = lambda n: icon.resize((n, n), Image.LANCZOS)
    icon.save(os.path.join(HERE, 'logo_large.png'))
    size(128).save(os.path.join(images, 'logo.png'))
    size(256).save(os.path.join(ROOT, 'src', 'logo.ico'),
                   sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
    with tempfile.TemporaryDirectory() as tmp:
        iconset = os.path.join(tmp, 'gyar.iconset')
        os.mkdir(iconset)
        for n in (16, 32, 128, 256, 512):
            size(n).save(os.path.join(iconset, f'icon_{n}x{n}.png'))
            size(n * 2).save(os.path.join(iconset, f'icon_{n}x{n}@2x.png'))
        out = os.path.join(ROOT, 'packaging', 'macos', 'gyar.icns')
        os.makedirs(os.path.dirname(out), exist_ok=True)
        subprocess.run(['iconutil', '-c', 'icns', iconset, '-o', out], check=True)


if __name__ == '__main__':
    main()
