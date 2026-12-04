import sys
from PIL import Image, ImageDraw
d = sys.argv[1]; out = sys.argv[2]
rows = []
for f in (1150, 1429, 1600):
    a = Image.open(f'{d}/r2_f{f:06d}.png').convert('RGB').resize((640, 360))
    g = Image.open(f'cap/ingame/gl/gl_f{f:06d}.png').convert('RGB').resize((640, 360))
    rows.append((a, g, f))
c = Image.new('RGB', (1280 + (640 if True else 0), 360 * 3))
b = Image.open('oneframe/v2b/remaster_1920x1080.png').convert('RGB').resize((640, 360))
for i, (a, g, f) in enumerate(rows):
    c.paste(a, (0, i * 360)); c.paste(g, (640, i * 360))
    if f == 1429: c.paste(b, (1280, i * 360))
c.save(out)
