// What the ASCII themes wear. Flowers: a rose vine that grows round the page titles, and roses on the sidebar icons.
// Koi: icons standing over a puddle that mirrors them. Eye: icons looking out of a blinking eye.
// The roses and leaves are 3D models rendered to assets/roses.png (assets/make-roses.py); everything else is Direct2D.
#include "pages.h"
#include <algorithm>
#include <cmath>

using namespace ui;

namespace page {
namespace {
const float kCell = 144, kPi = 3.14159265f;
const int kFrames = 6, kLeafRow = 3;   // rows 0-2: red rose from above, red rose from the side, blush rose (bud -> bloom); row 3: leaves
ComPtr<ID2D1Bitmap1> g_sheet[3];   // full, half and quarter size. (Direct2D's own high-quality scaling took 45 MB.)

D2D1_COLOR_F C(Color c, float a = 1) { return {c.r, c.g, c.b, c.a * a}; }
ComPtr<ID2D1SolidColorBrush> Solid(Ui& u, Color c, float a = 1) { ComPtr<ID2D1SolidColorBrush> b; u.Dc()->CreateSolidColorBrush(C(c, a), &b); return b; }
ComPtr<ID2D1RadialGradientBrush> Radial(Ui& u, float x, float y, float rx, float ry, std::initializer_list<D2D1_GRADIENT_STOP> st) {
    ComPtr<ID2D1GradientStopCollection> sc; ComPtr<ID2D1RadialGradientBrush> b;
    u.Dc()->CreateGradientStopCollection(st.begin(), (UINT32)st.size(), &sc);
    if (sc) u.Dc()->CreateRadialGradientBrush({{x, y}, {0, 0}, rx, ry}, sc.Get(), &b);
    return b;
}
// A shape from a list of points (straight lines), or drawn by `f` into the sink.
template <class F> ComPtr<ID2D1PathGeometry> Shape(Ui& u, F f) {
    ComPtr<ID2D1Factory> fac; u.Dc()->GetFactory(&fac);
    ComPtr<ID2D1PathGeometry> g; ComPtr<ID2D1GeometrySink> s;
    if (FAILED(fac->CreatePathGeometry(&g)) || FAILED(g->Open(&s))) return nullptr;
    f(s.Get());
    return SUCCEEDED(s->Close()) ? g : nullptr;
}

// One cell of the sheet with its point (ax, ay) (0..1) at x, y, turned by `deg`.
void Sprite(Ui& u, int col, int row, float ax, float ay, float x, float y, float size, float deg, float alpha, bool flip = false) {
    if (size < 1 || alpha <= 0.004f) return;
    float px = size * u.Dpi() / 96; int lv = px > kCell * 0.5f ? 0 : px > kCell * 0.25f ? 1 : 2;   // the smallest copy that's still sharp
    float cell = kCell / (1 << lv);
    if (!g_sheet[lv]) g_sheet[lv] = u.LoadBitmapRes(31, (UINT)(cell * kFrames));
    if (!g_sheet[lv]) return;
    ID2D1DeviceContext* dc = u.Dc();
    D2D1_MATRIX_3X2_F old; dc->GetTransform(&old);
    float k = size / cell;
    dc->SetTransform(D2D1::Matrix3x2F::Translation(-ax * cell, -ay * cell) * D2D1::Matrix3x2F::Scale(k, flip ? -k : k) * D2D1::Matrix3x2F::Rotation(deg) * D2D1::Matrix3x2F::Translation(x, y) * old);
    D2D1_RECT_F src{col * cell, row * cell, (col + 1) * cell, (row + 1) * cell}, dst{0, 0, cell, cell};
    dc->DrawBitmap(g_sheet[lv].Get(), &dst, alpha, D2D1_INTERPOLATION_MODE_LINEAR, &src);
    dc->SetTransform(old);
}
// A rose, open by q (0 bud .. 1 full bloom); `shade`: its soft shadow on the letters under it.
void Rose(Ui& u, int kind, float x, float y, float size, float q, float deg, float alpha, bool shade = false) {
    q = std::clamp(q, 0.f, 1.f);
    if (shade) {
        float r = size * (0.24f + 0.26f * q);
        if (auto b = Radial(u, x + size * 0.03f, y + size * 0.06f, r, r * 0.95f, {{0, {0, 0, 0, 0.7f * alpha}}, {0.72f, {0, 0, 0, 0.5f * alpha}}, {1, {0, 0, 0, 0}}}))
            u.Dc()->FillEllipse({{x + size * 0.03f, y + size * 0.06f}, r, r * 0.95f}, b.Get());
    }
    float f = q * (kFrames - 1); int a = (int)f;
    Sprite(u, a, kind, 0.5f, 0.49f, x, y, size, deg, alpha);
    if (f - a > 0.02f && a + 1 < kFrames) Sprite(u, a + 1, kind, 0.5f, 0.49f, x, y, size, deg, alpha * (f - a));
}
void Leaf(Ui& u, int which, float x, float y, float size, float deg, float alpha, bool flip = false) { Sprite(u, which, kLeafRow, 0.02f, 0.5f, x, y, size, deg, alpha, flip); }

struct Pt { float x, y, w; };   // a point on a stem and half its thickness there
void Stem(Ui& u, const std::vector<Pt>& v, size_t a, size_t b, float alpha, bool shade) {   // round-looking: dark rim, green body, a light along the top
    if (b >= v.size()) b = v.size() - 1;
    if (b <= a) return;
    auto layer = [&](float grow, float k, float shift, Color c, float al) {
        auto g = Shape(u, [&](ID2D1GeometrySink* s) {
            std::vector<D2D1_POINT_2F> L, R;
            for (size_t i = a; i <= b; i++) {
                const Pt &p = v[i], &q = v[i > a ? i - 1 : i], &n = v[i < b ? i + 1 : i];
                float dx = n.x - q.x, dy = n.y - q.y, l = std::max(0.001f, std::hypot(dx, dy)), nx = -dy / l, ny = dx / l, w = p.w * k + grow;
                float ox = p.x + shift * p.w * 0.5f, oy = p.y + shift * p.w;   // the light comes from the upper left
                L.push_back({ox + nx * w, oy + ny * w}); R.push_back({ox - nx * w, oy - ny * w});
            }
            s->SetFillMode(D2D1_FILL_MODE_WINDING);
            s->BeginFigure(L[0], D2D1_FIGURE_BEGIN_FILLED);
            s->AddLines(L.data() + 1, (UINT32)L.size() - 1);
            std::reverse(R.begin(), R.end()); s->AddLines(R.data(), (UINT32)R.size());
            s->EndFigure(D2D1_FIGURE_END_CLOSED);
        });
        auto br = Solid(u, c, al * alpha);
        if (g && br) u.Dc()->FillGeometry(g.Get(), br.Get());
    };
    if (shade) layer(0.7f, 1.1f, 0.9f, Hex(0x000000), 0.45f);
    layer(0.15f, 1, 0, Hex(0x24401A), 1);
    layer(0, 0.72f, -0.18f, Hex(0x4F7A34), 1);
    layer(0, 0.26f, -0.42f, Hex(0xA9CC7C), 0.8f);
}
std::vector<Pt> Curve(Pt a, float cx, float cy, Pt b, float t) {   // a side shoot, grown to t
    std::vector<Pt> v;
    for (int i = 0; i <= 12; i++) { float k = i / 12.f * t, m = 1 - k; v.push_back({m * m * a.x + 2 * m * k * cx + k * k * b.x, m * m * a.y + 2 * m * k * cy + k * k * b.y, a.w + (b.w - a.w) * k}); }
    return v;
}
float Pop(float t) { t = std::clamp(t, 0.f, 1.f); float s = t - 1; return 1 + 2.2f * s * s * s + 1.2f * s * s; }   // 0..1 with a small overshoot
}  // namespace

void ThemeArtRelease() { for (auto& s : g_sheet) s.Reset(); }

// The rose vine: it starts at a blush rose left of the word, winds round the letters (up behind them, down in front,
// through a gap between two letters) and ends in a bouquet on the right. One turn per ~2 letter heights, so it fits any
// length. Call before the text (front = false), then after it (front = true). grow 0..1: the vine's growth; bloom 0..1.
void RoseVine(Ui& u, const std::vector<float>& cx, float x0, float cap, float base, float gh, float grow, float bloom, uint32_t seed, float alpha, bool front) {
    if (cx.size() < 2 || grow <= 0) return;
    float tw = cx.back(), x1 = x0 + tw, xs = x0 - std::min(gh * 0.34f, 14.f), xe = x1 + gh * 0.47f;   // left: there's little room before the edge of the page
    int n = std::max(1, (int)std::lround(tw / (gh * 2.3f)));
    float full = 2 * kPi * n, mid = (cap + base) / 2, A = (base - cap) / 2 + gh * 0.15f;
    // where the vine is along x at each angle: it comes down in front of the word at a gap between letters
    std::vector<std::pair<float, float>> knots = {{0.f, xs}};
    for (int k = 0; k < n; k++) {
        float th = 2 * kPi * k + 1.5f * kPi, want = xs + (xe - xs) * th / full, best = want, d = gh * 0.45f;
        for (size_t i = 1; i + 1 < cx.size(); i++) if (std::fabs(x0 + cx[i] - want) < d) { d = std::fabs(x0 + cx[i] - want); best = x0 + cx[i]; }
        knots.push_back({th, best});
    }
    knots.push_back({full, xe});
    auto at = [&](float th) {
        size_t i = 0; while (i + 2 < knots.size() && th > knots[i + 1].first) i++;
        auto slope = [&](size_t j) { size_t a = j ? j - 1 : 0, b = std::min(j + 1, knots.size() - 1); return (knots[b].second - knots[a].second) / (knots[b].first - knots[a].first); };
        float h = knots[i + 1].first - knots[i].first, t = (th - knots[i].first) / h, t2 = t * t, t3 = t2 * t;
        float x = (2 * t3 - 3 * t2 + 1) * knots[i].second + (t3 - 2 * t2 + t) * h * slope(i) + (3 * t2 - 2 * t3) * knots[i + 1].second + (t3 - t2) * h * slope(i + 1);
        float y = mid + A * std::cos(th) + gh * 0.025f * std::sin(th * 1.7f + seed % 7);
        return Pt{x, y, gh * (0.034f - 0.012f * th / full)};
    };
    const int per = 26;   // points per half turn
    float tip = std::min(1.f, grow * 1.25f) * full;   // the stem is done a little before the last flowers
    for (int h = 0; h < 2 * n; h++) {
        bool in_front = h & 1;
        float a = h * kPi, b = std::min(tip, a + kPi);
        if (in_front != front || b <= a) continue;
        std::vector<Pt> v;
        for (int i = 0; i <= per; i++) v.push_back(at(a + (b - a) * i / per));
        Stem(u, v, 0, per, alpha, front);
        for (int k = 1; k < 4; k++) {   // thorns
            const Pt &p = v[k * per / 4], &q = v[k * per / 4 + 1];
            float dx = q.x - p.x, dy = q.y - p.y, l = std::max(0.001f, std::hypot(dx, dy)), sd = (seed >> (h + k)) & 1 ? 1.f : -1.f, nx = -dy / l * sd, ny = dx / l * sd, s = gh * 0.05f;
            auto g = Shape(u, [&](ID2D1GeometrySink* sk) {
                sk->BeginFigure({p.x + nx * p.w * 0.6f - dx / l * s * 0.5f, p.y + ny * p.w * 0.6f - dy / l * s * 0.5f}, D2D1_FIGURE_BEGIN_FILLED);
                sk->AddLine({p.x + nx * (p.w + s), p.y + ny * (p.w + s)}); sk->AddLine({p.x + nx * p.w * 0.6f + dx / l * s * 0.5f, p.y + ny * p.w * 0.6f + dy / l * s * 0.5f});
                sk->EndFigure(D2D1_FIGURE_END_CLOSED); });
            if (auto br = Solid(u, Hex(0x7A5A34), alpha); g && br) u.Dc()->FillGeometry(g.Get(), br.Get());
        }
    }
    // something growing at angle th: 0 until the vine gets there, then 0..1
    auto grown = [&](float th, float late = 0) { return std::clamp((grow * 1.25f - th / full - late) / 0.22f, 0.f, 1.f); };
    auto leaf = [&](float th, int which, float size, float deg, bool flip = false, float late = 0) {
        float g = Pop(grown(th, late)); Pt p = at(th);
        if (g > 0) Leaf(u, which, p.x, p.y, gh * size * g, deg, alpha, flip);
    };
    if (!front) {
        for (int k = 0; k < n; k++) {   // over the word: leaves (its small roses are in front, below)
            float th = 2 * kPi * k + kPi; bool alt = (seed + k) & 1;
            leaf(th - 0.55f, 1 + alt, 0.50f, -38, alt); leaf(th + 0.35f, 2 - alt, 0.46f, -8, !alt);
            if (k) { leaf(2 * kPi * k - 0.2f, 2, 0.42f, 14); leaf(2 * kPi * k + 0.15f, 3, 0.26f, -150); }   // under it
        }
        float ls = std::min(1.f, 38 / gh);   // round the first rose
        leaf(0.02f, 1, 0.62f * ls, -118); leaf(0.05f, 2, 0.55f * ls, 140, true); leaf(0.1f, 3, 0.36f * ls, 40);
        Pt e = at(full);
        float g = grown(full * 0.90f), s = gh;
        if (g > 0) {
            Stem(u, Curve({e.x, e.y - s * 0.1f, s * 0.022f}, e.x + s * 0.62f, e.y - s * 0.12f, {e.x + s * 0.86f, e.y - s * 0.52f, s * 0.014f}, g), 0, 12, alpha, false);
            Leaf(u, 0, e.x + s * 0.12f, e.y - s * 0.12f, s * 0.80f * Pop(g), 8, alpha); Leaf(u, 1, e.x, e.y - s * 0.3f, s * 0.70f * Pop(g), -62, alpha);
            Leaf(u, 2, e.x - s * 0.05f, e.y, s * 0.55f * Pop(g), 158, alpha, true); Leaf(u, 4, e.x + s * 0.70f, e.y - s * 0.24f, s * 0.26f * Pop(g), -10, alpha);
        }
        return;
    }
    Pt a = at(0), e = at(full);
    float ga = grown(0.0f), gb = grown(full * 0.92f), gc = grown(full * 0.96f, 0.03f), s = gh;
    for (int k = 0; k < n; k++) {
        float th = 2 * kPi * k + kPi, g = grown(th, 0.03f); bool alt = (seed + k) & 1; Pt p = at(th);
        if (g > 0) Rose(u, alt ? 1 : 0, p.x, p.y - s * 0.02f, s * 0.46f * (0.5f + 0.5f * g), g * bloom, alt ? -8.f : 10.f, alpha, true);
    }
    float rs = std::min(s * 0.68f, 36.f);
    if (ga > 0) Rose(u, 2, a.x, a.y - s * 0.12f - rs * 0.12f, rs * (0.45f + 0.55f * ga), ga * bloom, -14, alpha, true);
    if (gc > 0) {
        Rose(u, 1, e.x + s * 0.88f, e.y - s * 0.62f, s * 0.46f * (0.5f + 0.5f * gc), 0.30f * gc * bloom, 16, alpha);   // a bud on its own shoot
        Rose(u, 2, e.x + s * 0.50f, e.y - s * 0.06f, s * 0.56f * (0.45f + 0.55f * gc), gc * bloom, 18, alpha, true);
    }
    if (gb > 0) Rose(u, 0, e.x + s * 0.04f, e.y - s * 0.30f, s * 0.92f * (0.4f + 0.6f * gb), gb * bloom, -6, alpha, true);
}
float RoseVineRight(float gh) { return gh * 1.72f; }   // how far the bouquet reaches past the word

// ---------------------------------------------------------------- sidebar icons
namespace {
void Glyph(Ui& u, float x, float y, wchar_t g, Color c, float scale) {
    ID2D1DeviceContext* dc = u.Dc();
    D2D1_MATRIX_3X2_F old; dc->GetTransform(&old);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(x, y) * old);
    u.Icon({-16, -16, 32, 32}, g, c);
    dc->SetTransform(old);
}

// A rose grows on each icon, at the place that suits it: a bud, opening as you point at it, in full bloom when chosen.
void RoseIcon(Ui& u, float x, float y, int which, wchar_t g, Color c, float t) {
    struct Spot { float x, y, size, leaf, leaf2; } const spots[] = {
        {9, 7, 23, -35, 160}, {-3.4f, 0, 19, 150, 215}, {8, -8, 22, 20, 120}, {10, 6.5f, 22, -30, 165}, {0, 0, 19, -40, 140}, {9, 8, 22, -35, 170}};
    const Spot& s = spots[which % 6];
    float dim = 0.92f + 0.08f * t;
    bool inside = std::fabs(s.x) < 4;   // in the camera's lens or the gear's middle: the leaves stay behind the outline
    Leaf(u, 3, x + s.x, y + s.y, s.size * 0.68f * (0.75f + 0.25f * t), s.leaf, dim); Leaf(u, 4, x + s.x, y + s.y, s.size * 0.62f * (0.75f + 0.25f * t), s.leaf2, dim);
    Glyph(u, x, y, g, c, 1.28f);
    Rose(u, 0, x + s.x, y + s.y + (inside ? 0 : 0.5f), s.size, 0.40f + 0.60f * t, 0, dim, !inside);   // idle: exactly the third picture
}

// The icon stands over a puddle that mirrors it. Rings spread when it's pointed at, and when a drop falls on the chosen one.
void PuddleIcon(Ui& u, float x, float y, int which, wchar_t g, Color c, float t, bool on, bool alive) {
    ID2D1DeviceContext* dc = u.Dc();
    static int64_t drop[8] = {};
    static bool was[8] = {};
    which %= 8;
    int64_t now = NowMs();
    bool lit = t > 0.35f;
    if (alive && ((lit && !was[which]) || (on && now - drop[which] > 5200))) drop[which] = now;
    was[which] = lit;
    float q = (now - drop[which]) / 1500.f;
    if (alive && q < 1) u.RequestFrame(33); else if (alive && on) u.RequestFrame((int)std::max<int64_t>(16, 5210 - (now - drop[which])));
    float py = y + 13.5f, rx = 18, ry = 6.2f;
    auto blob = Shape(u, [&](ID2D1GeometrySink* s) {   // an uneven pool, not an oval
        s->BeginFigure({x - rx, py + 0.4f}, D2D1_FIGURE_BEGIN_FILLED);
        s->AddBezier({{x - rx - 0.5f, py - 3.2f}, {x - 9.5f, py - 4.4f}, {x - 4, py - 5.2f}}); s->AddBezier({{x + 2.5f, py - 6.6f}, {x + 8, py - 4.2f}, {x + 13, py - 4.3f}});
        s->AddBezier({{x + 18, py - 4.2f}, {x + rx + 1.5f, py - 0.6f}, {x + rx - 1, py + 1.6f}}); s->AddBezier({{x + 14, py + 5.6f}, {x + 7, py + 4.4f}, {x + 1, py + 6}});
        s->AddBezier({{x - 6, py + 7.2f}, {x - rx, py + 5}, {x - rx, py + 0.4f}}); s->EndFigure(D2D1_FIGURE_END_CLOSED); });
    if (!blob) return;
    Color deep = Mix(Hex(0x0A1430), u.th.accent, 0.10f + 0.25f * t), shine = u.th.accent2;
    if (auto b = Radial(u, x, py + 2, rx * 1.1f, ry * 1.4f, {{0, C(Mix(deep, u.th.accent, 0.35f + 0.3f * t))}, {0.65f, C(deep)}, {1, C(Mix(deep, shine, 0.22f))}})) dc->FillGeometry(blob.Get(), b.Get());
    ComPtr<ID2D1Layer> layer;
    dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), blob.Get()), nullptr);
    D2D1_MATRIX_3X2_F old; dc->GetTransform(&old);
    float wob = q < 1 ? std::sin(q * 22) * 1.3f * (1 - q) : 0;   // the reflection shivers while rings pass
    for (int i = 0; i < 4; i++) {   // in bands, each shifted its own way
        float top = py - 6.5f + i * 3.4f;
        dc->SetTransform(old);
        dc->PushAxisAlignedClip({x - 24, top, x + 24, top + 3.4f}, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(1.2f, -0.72f) * D2D1::Matrix3x2F::Translation(x + (i & 1 ? wob : -wob) + (i & 1 ? 0.3f : -0.3f), py + 2.6f) * old);
        u.Icon({-16, -16, 32, 32}, g, Alpha(Mix(c, shine, 0.35f), 0.30f + 0.30f * t));
        dc->SetTransform(old);
        dc->PopAxisAlignedClip();
    }
    if (q < 1) for (int k = 0; k < 3; k++) {   // rings
        float r = (q - k * 0.16f) * 1.25f;
        if (r <= 0 || r >= 1) continue;
        if (auto b = Solid(u, shine, (1 - r) * 0.85f)) dc->DrawEllipse({{x, py}, 3 + 20 * r, (3 + 20 * r) * 0.33f}, b.Get(), 1.f);
    }
    dc->PopLayer();
    if (auto b = Solid(u, shine, 0.28f + 0.30f * t)) dc->DrawGeometry(blob.Get(), b.Get(), 0.7f);
    auto glint = Shape(u, [&](ID2D1GeometrySink* s) { s->BeginFigure({x - 13.5f, py - 1.8f}, D2D1_FIGURE_BEGIN_HOLLOW); s->AddQuadraticBezier({{x - 10, py - 3.4f}, {x - 5.5f, py - 3.6f}}); s->EndFigure(D2D1_FIGURE_END_OPEN); });
    if (auto b = Solid(u, Hex(0xFFFFFF), 0.35f + 0.35f * t); glint && b) dc->DrawGeometry(glint.Get(), b.Get(), 1.f);
    Glyph(u, x, y - 4.5f, g, c, 1.2f);
}

// The icon is what the eye sees: in its pupil. Each eye blinks in its own time, and only while the window is in front.
void EyeIcon(Ui& u, float x, float y, int which, wchar_t g, Color c, float t, bool alive) {
    ID2D1DeviceContext* dc = u.Dc();
    static int64_t next[8] = {};
    which %= 8;
    int64_t now = NowMs();
    if (!next[which]) next[which] = now + 1200 + which * 900;
    float b = (now - next[which]) / 280.f, open = 1;
    if (b > 1) { next[which] = now + 3600 + (now * 7 + which * 1931) % 5200; b = -1; }
    if (alive) { if (b >= 0) open = 1 - std::sin(b * kPi); u.RequestFrame(b >= 0 ? 16 : (int)std::max<int64_t>(16, next[which] - now)); }
    float up = -15.5f * open * (0.90f + 0.10f * t) + 6.5f * (1 - open), lo = 12.5f, W = 20;
    auto lids = [&](ID2D1GeometrySink* s, bool closed) {   // the almond: inner corner left, a little lower
        s->BeginFigure({x - W, y + 1.5f}, closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddBezier({{x - 11, y + up}, {x + 8, y + up * 1.05f}, {x + W, y - 0.5f}});
        if (closed) s->AddBezier({{x + 10, y + lo}, {x - 9, y + lo * 1.05f}, {x - W, y + 1.5f}});
        s->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN); };
    auto shape = Shape(u, [&](ID2D1GeometrySink* s) { lids(s, true); }), upper = Shape(u, [&](ID2D1GeometrySink* s) { lids(s, false); });
    if (!shape || !upper) return;
    float dim = 0.55f + 0.45f * t;
    dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), shape.Get()), nullptr);
    if (auto br = Radial(u, x, y, W, 11, {{0, C(Hex(0xE6DAC2), dim)}, {0.62f, C(Hex(0xB59F86), dim)}, {1, C(Hex(0x4A2A22), dim)}})) dc->FillRectangle({x - 24, y - 16, x + 24, y + 16}, br.Get());
    const float ir = 11.9f, pr = 9.4f;
    if (auto br = Radial(u, x, y, ir, ir, {{0.70f, C(Mix(u.th.accent, Hex(0xE89A5A), 0.45f), dim)}, {0.88f, C(u.th.accent, dim)}, {1, C(Hex(0x2A0C08), dim)}})) dc->FillEllipse({{x, y}, ir, ir}, br.Get());
    if (auto br = Solid(u, Hex(0x2A0C08), 0.55f * dim))   // the iris's fibres
        for (int i = 0; i < 28; i++) { float an = i * 2 * kPi / 28 + (i % 3) * 0.05f, r0 = pr + (i % 2) * 0.6f; dc->DrawLine({x + r0 * std::cos(an), y + r0 * std::sin(an)}, {x + ir * std::cos(an), y + ir * std::sin(an)}, br.Get(), 0.5f); }
    if (auto br = Solid(u, Hex(0x0A0504))) dc->FillEllipse({{x, y}, pr, pr}, br.Get());
    Glyph(u, x, y, g, c, 0.94f);
    if (auto br = Solid(u, Hex(0xFFFFFF), 0.75f * dim)) dc->FillEllipse({{x - 6.6f, y - 6.2f}, 1.5f, 1.2f}, br.Get());
    if (auto br = Solid(u, Hex(0x000000), 0.35f)) { D2D1_MATRIX_3X2_F old; dc->GetTransform(&old); dc->SetTransform(D2D1::Matrix3x2F::Translation(0, 1.2f) * old); dc->DrawGeometry(upper.Get(), br.Get(), 3.2f); dc->SetTransform(old); }   // the lid's shadow
    dc->PopLayer();
    Color rim = Mix(u.th.faint, u.th.accent2, t);
    if (auto br = Solid(u, rim)) {
        dc->DrawGeometry(shape.Get(), br.Get(), 0.8f); dc->DrawGeometry(upper.Get(), br.Get(), 1.5f);
        ComPtr<ID2D1PathGeometry> lid = upper; FLOAT len = 0;   // lashes along the upper lid
        lid->ComputeLength(nullptr, &len);
        for (int i = 1; i < 9; i++) {
            D2D1_POINT_2F p, d; if (FAILED(lid->ComputePointAtLength(len * i / 9, nullptr, &p, &d))) continue;
            float f = (i - 4.5f) / 4.5f, L = 3.2f, dir = open > 0.35f ? -1.f : 1.f;
            dc->DrawLine(p, {p.x + f * L * 0.8f, p.y + dir * L * (1 - 0.35f * std::fabs(f))}, br.Get(), 0.8f);
        }
    }
}
}  // namespace

// A sidebar icon in the theme's style, centred on x, y. which: its place in the list; t: 0 idle, 0.6 pointed at, 1 chosen.
void ThemeIcon(Ui& u, int theme, float x, float y, int which, wchar_t glyph, Color c, float t, bool on) {
    if (theme == 0) RoseIcon(u, x, y, which, glyph, c, t);
    else if (theme == 1) PuddleIcon(u, x, y, which, glyph, c, t, on, Alive(u));
    else EyeIcon(u, x, y, which, glyph, on ? u.th.text : c, t, Alive(u));
}
}  // namespace page
