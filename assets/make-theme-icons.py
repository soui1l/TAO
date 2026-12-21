# Icons for the three ASCII themes, drawn from the animations themselves: one frame's coloured cells (solid, so the
# icon stays readable small) on the theme's background, cropped square around the subject's centre of mass. -> assets/icon-<name>.ico (window/taskbar/tray) + .png (sidebar).
#   python assets/make-theme-icons.py "Desktop 1 ascii.html" flowers 179 0B0908
#   python assets/make-theme-icons.py "Desktop 2 ascii.html" koi 120 05070D
#   python assets/make-theme-icons.py "Desktop 3 ascii.html" eye 40 0A0706 0.6 0.58 0.84   (optional: centre x, y and side as fractions)
import json, re, sys
from pathlib import Path
from PIL import Image, ImageDraw
s = Path(sys.argv[1]).read_text(encoding='utf-8')
arr = lambda n: json.JSONDecoder().raw_decode(s, s.index(n + '=[') + len(n) + 1)[0]
C, R = (int(re.search(r'\b' + n + r'=(\d+)', s).group(1)) for n in ('C', 'R'))
P, G, K = arr('P'), arr('G'), arr('K')
g, k, bg = G[int(sys.argv[3])], K[int(sys.argv[3])], '#' + sys.argv[4]
cw, ch = 6, 10
im = Image.new('RGB', (C * cw, R * ch), bg)
d = ImageDraw.Draw(im)
xs, ys = [], []
for i, c in enumerate(g):
    if c == ' ': continue
    x, y = (i % C) * cw, (i // C) * ch
    d.rectangle([x, y, x + cw - 1, y + ch - 1], fill=P[ord(k[i]) - 48])
    xs.append(x); ys.append(y)
xs.sort(); ys.sort(); n = len(xs)
cx, cy = sum(xs) // n, sum(ys) // n
side = min(max(xs[n * 49 // 50] - xs[n // 50], ys[n * 49 // 50] - ys[n // 50]) + 24, im.width, im.height)
if len(sys.argv) > 7: cx, cy, side = int(im.width * float(sys.argv[5])), int(im.height * float(sys.argv[6])), int(im.height * float(sys.argv[7]))
box = (min(max(0, cx - side // 2), im.width - side), min(max(0, cy - side // 2), im.height - side))
icon = im.crop((box[0], box[1], box[0] + side, box[1] + side)).resize((256, 256), Image.LANCZOS)
out = Path(__file__).parent / f'icon-{sys.argv[2]}'
icon.save(out.with_suffix('.png'))
icon.save(out.with_suffix('.ico'), sizes=[(n, n) for n in (16, 20, 24, 32, 40, 48, 64, 128, 256)])
print('wrote', out.with_suffix('.ico'), out.with_suffix('.png'))
