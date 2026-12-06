# Generates the app icons: the dark rounded chip with a white "rf" wordmark
# used by the admin console (relay/master/admin.css .brand-mark). The mark is
# drawn as real text in Consolas Bold, so it matches the browser at any size.
# 16px is hinted as 1-bit to stay legible instead of turning into grey mush.
#
# Outputs the Avalonia window/tray icon, the ICO embedded in both Windows exes,
# and the Android launcher icon set: legacy PNG mipmaps plus an adaptive icon
# whose background is the chip colour and whose foreground is the wordmark.
from pathlib import Path
import os

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / 'avalonia' / 'src' / 'RemoteFlash.App' / 'Assets'
HOST = ROOT / 'host'
ANDROID = ROOT / 'avalonia' / 'src' / 'RemoteFlash.Android' / 'Resources'

INK = (23, 23, 23, 255)  # admin.css --ink
PAPER = (255, 255, 255, 255)
FONT_PATH = Path(os.environ.get('WINDIR', r'C:\Windows')) / 'Fonts' / 'consolab.ttf'

ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
DENSITIES = {'mdpi': 1, 'hdpi': 1.5, 'xhdpi': 2, 'xxhdpi': 3, 'xxxhdpi': 4}
LEGACY_DP = 48          # launcher icon size before adaptive icons
FOREGROUND_DP = 108     # adaptive icon layer size

EM = 0.54               # glyph em as a fraction of the tile
TRACKING = -0.02        # letter-spacing, as a fraction of the em
RADIUS = 0.30           # corner radius, as a fraction of the tile
SAFE_INK = 0.46         # wordmark width as a fraction of the 108dp foreground


def tile(size, circle=False):
    """Tile background drawn supersampled so edges stay smooth."""
    scale = 4
    n = size * scale
    img = Image.new('RGBA', (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    if circle:
        d.ellipse([0, 0, n - 1, n - 1], fill=INK)
    else:
        d.rounded_rectangle([0, 0, n - 1, n - 1], radius=round(n * RADIUS), fill=INK)
    return img.resize((size, size), Image.LANCZOS)


def glyphs(size, hint=False):
    """The inked "rf" wordmark, cropped tight, white on a transparent mask."""
    font = ImageFont.truetype(str(FONT_PATH), max(1, round(size * EM)))
    tracking = size * EM * TRACKING
    text = 'rf'
    advances = [font.getlength(ch) for ch in text]
    x = (size * 3 - sum(advances) - tracking * (len(text) - 1)) / 2

    # Draw on a padded layer, so nothing clips, then crop to the ink.
    layer = Image.new('L', (size * 3, size * 3), 0)
    for ch, advance in zip(text, advances):
        mask, offset = font.getmask2(ch, mode='1' if hint else 'L')
        layer.paste(Image.Image()._new(mask), (round(x) + offset[0], size + offset[1]))
        x += advance + tracking

    inked = layer.crop(layer.getbbox())
    mark = Image.new('RGBA', inked.size, PAPER)
    mark.putalpha(inked)
    return mark


def render(size, hint=False, circle=False):
    img = tile(size, circle)
    mark = glyphs(size, hint)
    img.alpha_composite(mark, ((size - mark.width) // 2, (size - mark.height) // 2))
    return img


def wordmark(size, ink=SAFE_INK):
    """White "rf" on transparency, its ink spanning `ink` of the canvas."""
    scale = 4
    mark = glyphs(size * scale)
    width = max(1, round(ink * size * scale))
    mark = mark.resize((width, round(mark.height * width / mark.width)), Image.LANCZOS)
    img = Image.new('RGBA', (size * scale, size * scale), (0, 0, 0, 0))
    img.alpha_composite(mark, ((img.width - mark.width) // 2,
                               (img.height - mark.height) // 2))
    return img.resize((size, size), Image.LANCZOS)


if not FONT_PATH.exists():
    raise SystemExit(f'missing font: {FONT_PATH}')

png = render(256)
ico = [render(s, hint=s <= 16) for s in ICO_SIZES]
ico[-1].save(ASSETS / 'appicon.ico', format='ICO',
             sizes=[(s, s) for s in ICO_SIZES], append_images=ico[:-1])
png.save(ASSETS / 'appicon.png')
(HOST / 'appicon.ico').write_bytes((ASSETS / 'appicon.ico').read_bytes())

for density, factor in DENSITIES.items():
    legacy = ANDROID / f'mipmap-{density}'
    drawable = ANDROID / f'drawable-{density}'
    legacy.mkdir(parents=True, exist_ok=True)
    drawable.mkdir(parents=True, exist_ok=True)
    size = round(LEGACY_DP * factor)
    render(size).save(legacy / 'ic_launcher.png', optimize=True)
    render(size, circle=True).save(legacy / 'ic_launcher_round.png', optimize=True)
    wordmark(round(FOREGROUND_DP * factor)).save(
        drawable / 'ic_launcher_foreground.png', optimize=True)

print('icon written')
