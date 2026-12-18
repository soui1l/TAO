# Builds TAO icons from source-cat.png:
#   tao-mark.png      transparent black silhouette (white background removed, soft fur edges kept)
#   tao-mark-white.png same silhouette in white, for dark UI
#   tao.ico           app icon: black ears rising out of a rounded white tile, 16..256 px
# Run: powershell -ExecutionPolicy Bypass -File assets\make-icon.ps1
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging; using System.Drawing.Drawing2D;
using System.IO; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class TaoIcon {
    // Luminance -> alpha: white becomes transparent, black opaque, grey fur edges semi-transparent.
    public static Bitmap Mask(Bitmap src, Color ink, out Rectangle bbox) {
        int w = src.Width, h = src.Height;
        var dst = new Bitmap(w, h, PixelFormat.Format32bppArgb);
        var r = new Rectangle(0, 0, w, h);
        var sd = src.LockBits(r, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        var dd = dst.LockBits(r, ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
        var p = new byte[w * h * 4]; Marshal.Copy(sd.Scan0, p, 0, p.Length);
        int x0 = w, y0 = h, x1 = 0, y1 = 0;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            int i = (y * w + x) * 4;
            double lum = 0.114 * p[i] + 0.587 * p[i + 1] + 0.299 * p[i + 2];
            // stretch: >=235 fully clear (removes off-white noise), <=40 fully solid
            double a = Math.Max(0, Math.Min(1, (235 - lum) / 195.0));
            byte A = (byte)(a * 255);
            p[i] = ink.B; p[i + 1] = ink.G; p[i + 2] = ink.R; p[i + 3] = A;
            if (A > 128) { if (x < x0) x0 = x; if (y < y0) y0 = y; if (x > x1) x1 = x; if (y > y1) y1 = y; }
        }
        Marshal.Copy(p, 0, dd.Scan0, p.Length);
        src.UnlockBits(sd); dst.UnlockBits(dd);
        bbox = Rectangle.FromLTRB(x0, y0, x1 + 1, y1 + 1);
        return dst;
    }
    static GraphicsPath Round(RectangleF r, float rad) {
        var g = new GraphicsPath(); float d = rad * 2;
        g.AddArc(r.X, r.Y, d, d, 180, 90); g.AddArc(r.Right - d, r.Y, d, d, 270, 90);
        g.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90); g.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        g.CloseFigure(); return g;
    }
    public static Bitmap Tile(Bitmap mark, Rectangle bbox, int size) {
        var bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using (var g = Graphics.FromImage(bmp)) {
            g.SmoothingMode = SmoothingMode.AntiAlias; g.InterpolationMode = InterpolationMode.HighQualityBicubic;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality; g.Clear(Color.Transparent);
            var tile = new RectangleF(0, 0, size, size);
            using (var path = Round(tile, size * 0.22f))
            using (var br = new SolidBrush(Color.White)) {
                g.FillPath(br, path);
                g.SetClip(path);
                // ears fill ~88% of width, anchored to the bottom edge so they "peek" out of it
                float scale = size * 0.88f / bbox.Width;
                float dw = bbox.Width * scale, dh = bbox.Height * scale;
                var dst = new RectangleF((size - dw) / 2, size - dh, dw, dh);
                g.DrawImage(mark, dst, bbox, GraphicsUnit.Pixel);
            }
        }
        return bmp;
    }
    public static void WriteIco(string path, List<Bitmap> imgs) {
        var pngs = new List<byte[]>();
        foreach (var b in imgs) { var ms = new MemoryStream(); b.Save(ms, ImageFormat.Png); pngs.Add(ms.ToArray()); }
        using (var w = new BinaryWriter(File.Create(path))) {
            w.Write((short)0); w.Write((short)1); w.Write((short)imgs.Count);
            int off = 6 + 16 * imgs.Count;
            for (int i = 0; i < imgs.Count; i++) {
                int s = imgs[i].Width;
                w.Write((byte)(s >= 256 ? 0 : s)); w.Write((byte)(s >= 256 ? 0 : s));
                w.Write((byte)0); w.Write((byte)0); w.Write((short)1); w.Write((short)32);
                w.Write(pngs[i].Length); w.Write(off); off += pngs[i].Length;
            }
            foreach (var p in pngs) w.Write(p);
        }
    }
}
'@
$dir = $PSScriptRoot
$src = [System.Drawing.Bitmap]::FromFile("$dir\source-cat.png")
$bb = [System.Drawing.Rectangle]::Empty
$black = [TaoIcon]::Mask($src, [System.Drawing.Color]::FromArgb(14, 14, 18), [ref]$bb)
$white = [TaoIcon]::Mask($src, [System.Drawing.Color]::White, [ref]$bb)
$black.Clone($bb, $black.PixelFormat).Save("$dir\tao-mark.png")
$white.Clone($bb, $white.PixelFormat).Save("$dir\tao-mark-white.png")
$imgs = New-Object 'System.Collections.Generic.List[System.Drawing.Bitmap]'
foreach ($s in 16, 20, 24, 32, 40, 48, 64, 128, 256) { $imgs.Add([TaoIcon]::Tile($black, $bb, $s)) }
[TaoIcon]::WriteIco("$dir\tao.ico", $imgs)
$imgs[$imgs.Count - 1].Save("$dir\tao-256.png")
[TaoIcon]::Tile($black, $bb, 1024).Save("$dir\tao-1024.png")   # Discord Rich Presence art (min 512 px)
"bbox=$bb  wrote tao.ico, tao-256.png, tao-1024.png, tao-mark.png, tao-mark-white.png"
