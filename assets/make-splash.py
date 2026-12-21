# Packs an ASCII animation exported as HTML (const C,R,P=[palette],G=[frames of glyphs],K=[frames of colour indices])
# into assets/splash-<name>.bin for the startup screen, keeping frames first..last every `step`th (first = auto: the
# emptiest frame). LZMS-compressed with Windows' own Compression API (cabinet.dll), which the app also unpacks with.
#   python assets/make-splash.py "Desktop 1 ascii.html" flowers auto 179 1
#   python assets/make-splash.py "Desktop 2 ascii.html" koi 0 168 2
#   python assets/make-splash.py "Desktop 3 ascii.html" eye 40 130 1
# splash.bin (unpacked): "TDA1", u16 cols, rows, frames, colours; colours x RGB; 16 glyphs (index -> char, 0 = space);
# then per frame: cols*rows glyph indices, then cols*rows colour indices.
import ctypes, json, re, struct, sys
from pathlib import Path
s = Path(sys.argv[1]).read_text(encoding='utf-8')
def arr(name):
    return json.JSONDecoder().raw_decode(s, s.index(name + '=[') + len(name) + 1)[0]
C, R = (int(re.search(r'\b' + n + r'=(\d+)', s).group(1)) for n in ('C', 'R'))
P, G, K = arr('P'), arr('G'), arr('K')
nz = [sum(ch != ' ' for ch in g) for g in G]
first = min(range(len(G)), key=lambda i: nz[i]) if sys.argv[3] == 'auto' else int(sys.argv[3])
last, step = int(sys.argv[4]), int(sys.argv[5])
frames = list(range(first, last + 1, step))
glyphs = ' ' + ''.join(sorted(set(''.join(G)) - {' '}))
assert len(glyphs) <= 16 and len(P) <= 256
gi = {c: i for i, c in enumerate(glyphs)}
raw = bytearray(b'TDA1' + struct.pack('<4H', C, R, len(frames), len(P)))
for p in P: raw += bytes.fromhex(p[1:])
raw += glyphs.ljust(16).encode('ascii')
for f in frames:
    raw += bytes(gi[c] for c in G[f])
    raw += bytes(0 if G[f][i] == ' ' else ord(K[f][i]) - 48 for i in range(C * R))
cab = ctypes.WinDLL('cabinet')
cab.CreateCompressor.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
cab.Compress.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
cab.CloseCompressor.argtypes = [ctypes.c_void_p]
h, n = ctypes.c_void_p(), ctypes.c_size_t()
assert cab.CreateCompressor(5, None, ctypes.byref(h))   # COMPRESS_ALGORITHM_LZMS
cab.Compress(h, bytes(raw), len(raw), None, 0, ctypes.byref(n))   # asks for the output size
buf = ctypes.create_string_buffer(n.value)
assert cab.Compress(h, bytes(raw), len(raw), buf, n.value, ctypes.byref(n))
cab.CloseCompressor(h)
out = Path(__file__).parent / f'splash-{sys.argv[2]}.bin'
out.write_bytes(buf.raw[:n.value])
print(f'frames {first}..{last} step {step} ({len(frames)}), {C}x{R}, {len(P)} colours: {len(raw)} -> {n.value} bytes -> {out}')
