# The tone deaf icon is the user's picture (assets/icon-source.png) as it is: only scaled, nothing redrawn or cropped.
#   tao.ico       16..256 px      tao-256.png   sidebar logo + clip popup      tao-1024.png  Discord Rich Presence art
# Run: python assets/make-icon.py   (needs Pillow)
from pathlib import Path
from PIL import Image
d = Path(__file__).parent
im = Image.open(d / 'icon-source.png').convert('RGBA')
sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
im.resize((256, 256), Image.LANCZOS).save(d / 'tao-256.png')
im.resize((1024, 1024), Image.LANCZOS).save(d / 'tao-1024.png')
im.save(d / 'tao.ico', sizes=[(s, s) for s in sizes])
print('wrote tao.ico, tao-256.png, tao-1024.png')
