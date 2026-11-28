# Generates a placeholder app icon: dark rounded square with a lightning
# bolt (the "flash" in remoteflash). Outputs a multi-size .ico for the exe
# resource and a 256px .png for the Qt tray icon. User will replace later.
from PIL import Image, ImageDraw

def render(size):
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    m = size * 0.04  # margin
    r = size * 0.22  # corner radius
    d.rounded_rectangle([m, m, size - m, size - m], radius=r, fill=(24, 24, 28, 255))
    # Lightning bolt polygon, centered, slightly stylized.
    cx, cy = size / 2, size / 2
    w, h = size * 0.30, size * 0.62
    pts = [
        (cx + w * 0.25, cy - h / 2),      # top right of bolt head
        (cx - w * 0.45, cy + h * 0.08),   # left notch
        (cx - w * 0.02, cy + h * 0.08),   # inner notch
        (cx - w * 0.25, cy + h / 2),      # bottom tip
        (cx + w * 0.45, cy - h * 0.10),   # right notch
        (cx + w * 0.02, cy - h * 0.10),   # inner top
    ]
    d.polygon(pts, fill=(96, 165, 250, 255))  # blue accent
    return img

img256 = render(256)
img256.save('client/appicon.png')
img256.save('client/appicon.ico', sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
print('icon written')
