#include "visual.h"
#include "blend.h"
#include "edge.h"
#include "halo.h"
#include "half.h"
#include "signal.h"

#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <new>
#include <numbers>
#include <utility>
#include <vector>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

namespace radar {
namespace {
using Microsoft::WRL::ComPtr;
using Point = D2D1_POINT_2F;
using Color = D2D1_COLOR_F;
constexpr float pi = std::numbers::pi_v<float>;
constexpr float threshold = .004f;
constexpr wchar_t className[] = L"TruongRadar.Display";
constexpr DWORD overlayFlags = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
                               WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
constexpr UINT refreshDisplay = WM_APP + 31;

bool contrastTheme() {
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW), 0, nullptr};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

float unit(float value) {
    return std::isfinite(value) ? std::clamp(value, 0.f, 1.f) : 0.f;
}
Color tint(COLORREF rgb, float opacity = 1.f) {
    return D2D1::ColorF(GetRValue(rgb) / 255.f, GetGValue(rgb) / 255.f,
                        GetBValue(rgb) / 255.f, unit(opacity));
}
Color ink(unsigned int hex, float opacity = 1.f) {
    return D2D1::ColorF(hex, unit(opacity));
}
Point radial(Point center, float angle, float distance) {
    return {center.x + std::sin(angle) * distance, center.y - std::cos(angle) * distance};
}

// Keep the factory, stroke style, text format and DC target warm across frames.
// DC targets can rebind to any preview or an individual alpha surface.
struct Graphics {
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1StrokeStyle> rounded;
    ComPtr<ID2D1DCRenderTarget> dc;
    ComPtr<IDWriteFactory> text;
    ComPtr<IDWriteTextFormat> label;
    float fontSize{};
    ComPtr<IDWriteTextLayout> panelText;
    std::wstring panelLabel;
    float panelFont{}, panelWidth{}, panelHeight{};
    Graphics() {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())))
            return;
        auto props = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
            D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        factory->CreateStrokeStyle(props, nullptr, 0, &rounded);
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(text.GetAddressOf()));
    }
    IDWriteTextFormat* format(float size) {
        if (text && (!label || size != fontSize)) {
            fontSize = size;
            label.Reset();
            if (SUCCEEDED(text->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_MEDIUM,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &label))) {
                label->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                label->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        }
        return label.Get();
    }
    // Companion status changes much less often than the audio. Text layouts
    // are device independent and can survive a render target replacement.
    IDWriteTextLayout* statusLayout(const std::wstring& value, float size, float w, float h) {
        if (panelText && value == panelLabel && size == panelFont && w == panelWidth && h == panelHeight)
            return panelText.Get();
        panelText.Reset();
        panelLabel = value;
        panelFont = size;
        panelWidth = w;
        panelHeight = h;
        if (auto* style = format(size))
            text->CreateTextLayout(value.c_str(), static_cast<UINT32>(value.size()), style, w, h, &panelText);
        return panelText.Get();
    }
    ID2D1RenderTarget* bind(HDC hdc, const RECT& bounds) {
        if (!factory) return nullptr;
        if (!dc) {
            // Each DC is a small CPU bitmap. Keep the draw on the CPU to avoid
            // a blocking GPU readback on every layered-window submission.
            auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.f, 96.f);
            if (FAILED(factory->CreateDCRenderTarget(&props, &dc))) return nullptr;
        }
        if (FAILED(dc->BindDC(hdc, &bounds))) {
            dc.Reset();
            return nullptr;
        }
        return dc.Get();
    }
};
Graphics& graphics() {
    static thread_local Graphics value;
    return value;
}

struct Canvas {
    ID2D1RenderTarget* target;
    ComPtr<ID2D1SolidColorBrush> brush;
    explicit Canvas(ID2D1RenderTarget* t) : target(t) {
        if (t) t->CreateSolidColorBrush(ink(0), &brush);
    }
    void line(Point a, Point b, Color color, float width, bool round = false) {
        brush->SetColor(color);
        target->DrawLine(a, b, brush.Get(), width, round ? graphics().rounded.Get() : nullptr);
    }
    void segment(Point a, Point b, Color color, float width) {
        line(a, b, color, width, true);
    }
    void ring(Point center, float radius, Color color, float width) {
        brush->SetColor(color);
        target->DrawEllipse(D2D1::Ellipse(center, radius, radius), brush.Get(), width);
    }
};

enum class View { Preview, Companion, Overlay };
struct Layout {
    float w, h, scale;
    Point center;
    float radius, weight, inset;
    bool highContrast;
};
Layout layout(float w, float h, View view, float dpi, const Options& o) {
    const bool mini = o.style == 2;
    const bool companion = view == View::Companion;
    const bool preview = view == View::Preview;
    const float shortSide = std::min(w, h);
    // At small preview sizes preserve the full composition, including the edge insets.
    const float scale = std::max(.10f, preview ? std::min(shortSide / 350.f, dpi / 96.f) : dpi / 96.f);
    const float gap = std::min(20.f * scale, shortSide * .07f);
    const float span = std::max(1.f, std::min(w, h - (companion ? 46.f * scale : 0.f)));
    const float edgeWeight = std::clamp(o.thickness, 1, 64) * scale;
    // At full attack the fill reaches 0.58 widths on either side of its
    // path. Reserve room for that plus the stronger side's outline and glow.
    const float guard = edgeWeight * .58f + 6.f * scale;
    const float limit = std::max(1.f, span * .5f - std::max(gap, guard));
    // Show the configured radius at native DPI when it fits a normal
    // companion. Continue scaling when enlarged or reduced, and keep the
    // mini companion magnified independently of its small overlay.
    float desired = std::clamp(o.radius, 12, 2000) * scale;
    if (companion) {
        desired = mini ? span * std::clamp(o.radius / 360.f, .14f, .44f) :
            std::clamp(float(o.radius), 50.4f, 158.4f) * std::clamp(scale, span / 420.f, span / 320.f);
    }
    const float r = std::min(limit, desired * (mini ? (companion ? .78f : .47f) : 1.f));
    const float weight = std::max(1.f, o.style == 1 ? std::min(shortSide * .05f, edgeWeight)
        : std::min(r * .25f, edgeWeight * (mini && !companion ? .73f : 1.f)));
    const float reach = std::min(shortSide * .5f, r + weight + 6.f * scale);
    Point c = {w * .5f, h * .5f - (companion ? 18.f * scale : 0.f)};
    if (companion || preview) c = {std::round(c.x), std::round(c.y)};
    if (!companion && o.style != 1) {
        if (mini) c = {w - reach - gap, reach + gap};
        c.x = std::clamp(c.x + scale * o.x, reach, w - reach);
        c.y = std::clamp(c.y + scale * o.y, reach, h - reach);
    }
    const float inset = std::max(weight * .5f + scale * 7.f, weight * .58f + 6.f * scale);
    return {w, h, scale, c, r, weight, inset, contrastTheme()};
}

void reference(Canvas& cv, const Layout& box, int style,bool gridOnly=false) {
    const auto [w, h, scale, c, r, weight, inset, high] = box;
    const float step = std::max(18.f, std::round(32.f * scale));
    const Color grid = ink(0x191c1e);
    if (!high) {
        const Point anchor=gridOnly ? c : Point{w*.5f,h*.5f};
        for (float x = std::fmod(std::floor(anchor.x), step) + .5f; x < w; x += step)
            cv.line({x, 0}, {x, h}, grid, 1.f);
        for (float y = std::fmod(std::floor(anchor.y), step) + .5f; y < h; y += step)
            cv.line({0, y}, {w, y}, grid, 1.f);
    }
    if (gridOnly) return;
    const auto guide = high ? tint(GetSysColor(COLOR_WINDOWTEXT), .36f) : ink(0x3e4649);

    if (style == 1) {
        cv.brush->SetColor(high ? guide : ink(0x303638));
        const auto bounds=D2D1::RectF(inset, inset, w - inset, h - inset);
        cv.target->DrawRoundedRectangle(D2D1::RoundedRect(
            bounds, 6.f * scale, 6.f * scale),
            cv.brush.Get(), 1.f);
        return;
    }
    // Short dashes and four slightly longer ticks supply orientation without
    // placing any marks in the central gameplay area.
    const int count = style == 2 ? 48 : 96;
    for (int i = 0; i < count; ++i) {
        const float angle = 2 * pi * i / count;
        const float half = .54f * pi / count;
        cv.line(radial(c, angle - half, r), radial(c, angle + half, r),
                guide, std::max(1.f, scale));
        if (i % (count / 4) == 0) {
            cv.line(radial(c, angle, r - 4.f * scale), radial(c, angle, r + 4.f * scale),
                    high ? guide : ink(0x657075), std::max(1.f, 1.5f * scale), true);
        }
    }
}

struct Cue {
    float level, width, outline;
    Color fill, glow, keyline, highlight;
    bool contrast, emphasize;
};
// Compare the displayed strengths, including gain and persistence. Ramp the
// outline in gradually so a nearly centered sound cannot alternate highlights.
// Center, rear center and undirected activity never supply a side.
float sideEmphasis(const Frame& frame, int channel, int mode) {
    const bool left = channel == 0 || channel == 6 || channel == 7;
    const bool right = channel >= 2 && channel <= 4;
    if (mode != 3)
        return (mode == 1 && left) || (mode == 2 && right) ? 1.f : 0.f;
    if (!left && !right) return 0.f;
    const auto& v = frame.level;
    const float opposite = left ? std::max({unit(v[2]), unit(v[3]), unit(v[4])})
                                : std::max({unit(v[0]), unit(v[6]), unit(v[7])});
    return unit((unit(v[channel]) - opposite - .04f) / .06f);
}
Cue cue(const Frame& frame, int channel, const Layout& box, const Options& o) {
    const float strength = unit(frame.level[channel]);
    const float attack = o.reduced ? 0.f : unit(frame.accent[channel]);
    const float extra = sideEmphasis(frame, channel, o.emphasis);
    const bool emphasize = extra > 0;
    const float alpha = std::clamp(o.opacity, 0, 100) / 100.f;
    const float width = std::max(1.f, box.weight * (.58f + .42f * strength + .16f * attack));
    if (box.highContrast) {
        const auto foreground = tint(GetSysColor(COLOR_WINDOWTEXT));
        auto highlight = foreground;
        highlight.a *= extra;
        return {strength, std::max(width, 3.f * box.scale), std::max(1.5f, box.scale * 1.5f),
                foreground, ink(0, 0), tint(GetSysColor(COLOR_WINDOW)), highlight, true, emphasize};
    }
    auto fill = tint(o.color, (.52f + .40f * strength + .14f * attack) * alpha);
    fill.r += (1.f - fill.r) * attack * .23f;
    fill.g += (1.f - fill.g) * attack * .23f;
    fill.b += (1.f - fill.b) * attack * .23f;
    auto glow = tint(o.color, (.075f + .075f * attack) * alpha);
    return {strength, width, std::max(1.f, box.scale) * (1.f + extra),
            fill, glow, ink(0x04080a, fill.a), ink(0xffffff, fill.a * .84f * extra), o.contrast, emphasize};
}

void paintRing(Canvas& cv, Point c, float r, const Cue& q) {
    cv.ring(c, r, q.glow, q.width + q.outline * 6);
    if (q.contrast)
        cv.ring(c, r, q.keyline, q.width + 2 * q.outline);
    cv.ring(c, r, q.fill, q.width);
}

void paintArc(Canvas& cv, const Layout& box, float angle, float half, const Cue& q) {
    // Two sampled curves taper gently toward the ends. Position and length
    // remain independent from visual emphasis and the transient accent.
    ComPtr<ID2D1PathGeometry> shape;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(graphics().factory->CreatePathGeometry(&shape)) ||
        FAILED(shape->Open(&sink))) return;
    // Approximate the two tapered curves with shorter chords near the
    // tips. On either half of the arc, |P''(x)| <= a + b*x^2, so a step h
    // toward the center has error <= h^2 * (a + b*x^2) / 8.
    constexpr int limit = 16;
    const float tolerance = std::min(.20f, .018f * q.width);
    const float a = (box.radius + q.width * .5f) * half * half;
    const float b = q.width * (4.92f + 3.28f * half);
    std::array<float, limit + 1> grid;
    grid[0] = 1;
    int n = 0;
    while (n < limit && grid[n] > 0) {
        const float x = grid[n];
        grid[++n] = std::max(0.f, x - std::sqrt(8.f * tolerance / (a + b * x * x)));
    }
    // Keep the original 32-segment path for large or wide-angle arcs.
    if (n == limit) {
        for (int i = 1; i <= limit; ++i) grid[i] = 1.f - i / float(limit);
    }
    std::array<Point, 2 * (2 * limit + 1)> points;
    const int count = 2 * (2 * n + 1);
    for (int j = 0; j <= 2 * n; ++j) {
        const float x = j < n ? -grid[j] : grid[2 * n - j];
        const float delta = q.width * .5f * (1.f - .82f * x * x * x * x);
        const float bearing = angle + half * x;
        points[j] = radial(box.center, bearing, box.radius + delta);
        points[count - j - 1] = radial(box.center, bearing, box.radius - delta);
    }
    sink->BeginFigure(points.front(), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(points.data() + 1, static_cast<UINT32>(count - 1));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return;
    auto stroke = [&](Color color, float width) {
        cv.brush->SetColor(color);
        cv.target->DrawGeometry(shape.Get(), cv.brush.Get(), width, graphics().rounded.Get());
    };
    stroke(q.glow, 5.f * q.outline);
    if (q.emphasize)
        stroke(q.highlight, 3.5f * q.outline);
    if (q.contrast)
        stroke(q.keyline, 2.f * q.outline);
    cv.brush->SetColor(q.fill);
    cv.target->FillGeometry(shape.Get(), cv.brush.Get());
}

void paintEdge(auto& cv, const Layout& box, int index, const Cue& q) {
    const auto [w, h, scale, center, radius, weight, inset, high] = box;
    const float length = std::min(w, h) * (.046f + .165f * q.level);
    const float x = index == 0 || index >= 6 ? inset : w - inset;
    const float y = index <= 2 ? inset : h - inset;
    const float gap = std::min(length * .35f, q.width + 2.f * scale);
    auto strip = [&](Point a, Point b) {
        if constexpr (requires { cv.pixels; }) {
            // A centered strip and either corner arm can both extend
            // .211 short sides. Also exclude overlap at the elbow.
            const float reach=.5f*(q.width+5.f*q.outline+1);
            const float neighbor=.58f*weight+5.f*std::max(1.f,scale)+.5f;
            const bool clear=cv.transparent && .078f*std::min(w,h)>inset+neighbor+1.f &&
                (index%2 || gap>reach+1.f);
            if (paintStripBody(cv, a, b, q, clear)) return;
        }
        cv.line(a, b, q.glow, q.width + 5 * q.outline, true);
        if (q.emphasize)
            cv.line(a, b, q.highlight, q.width + 3.5f * q.outline, true);
        if (q.contrast)
            cv.line(a, b, q.keyline, q.width + 2 * q.outline, true);
        cv.line(a, b, q.fill, q.width, true);
    };
    if (index == 1 || index == 5) {
        strip({w * .5f - length, y}, {w * .5f + length, y});
    } else if (index == 3 || index == 7) {
        strip({x, h * .5f - length}, {x, h * .5f + length});
    } else {
        const float dx = x < w * .5f ? 1.f : -1.f;
        const float dy = y < h * .5f ? 1.f : -1.f;
        strip({x + dx * gap, y}, {x + dx * length, y});
        strip({x, y + dy * gap}, {x, y + dy * length});
    }
}

bool active(const Frame& frame) {
    return frame.running && !frame.failed && std::any_of(frame.level.begin(), frame.level.end(),
        [](float value) { return unit(value) > threshold; });
}
struct OverlayCanvas;
void paintRing(OverlayCanvas&, Point, float, const Cue&);
void paintArc(OverlayCanvas&, const Layout&, float, float, const Cue&);

// Edges use thin independent windows. Allow room behind a strip for the
// arrowhead, including its round ends and outline, only in New sounds.
LONG edgeBand(const Layout& box, bool events) {
    return static_cast<LONG>(std::min(std::floor(std::min(box.w, box.h) / 3.f),
        std::ceil(box.weight * 1.2f + (events ? 23.f : 14.f) * box.scale)));
}

void paintChevron(auto& cv, const Layout& box, int sector, const Cue& q, bool edges) {
    // Always point to the measured sector. Only the bar or arc grows with
    // loudness, so the player doesn't need to follow a moving midpoint.
    constexpr float d = .70710678f;
    constexpr Point axes[]{{-d,-d},{0,-1},{d,-d},{1,0},{d,d},{0,1},{-d,d},{-1,0}};
    const auto [nx, ny] = axes[sector];
    const float inner = .58f * box.weight;
    const float room = edges ? (edgeBand(box, true) - box.inset - inner - 1.f) * .5f
                             : box.radius * .14f;
    const float arm = std::min(8.f * box.scale, room);
    if (arm < 2.f) return;
    const float inset = inner + .55f * arm;
    Point tip{};
    if (edges) {
        const float margin = box.inset + inset;
        tip = {nx == 0 ? box.w * .5f : nx < 0 ? margin : box.w - margin,
               ny == 0 ? box.h * .5f : ny < 0 ? margin : box.h - margin};
    } else {
        tip = {box.center.x + nx * (box.radius - inset),
               box.center.y + ny * (box.radius - inset)};
    }
    const Point a{tip.x - arm * (nx + ny), tip.y - arm * (ny - nx)};
    const Point b{tip.x - arm * (nx - ny), tip.y - arm * (ny + nx)};
    const auto stroke = [&](Color color, float width) {
        cv.segment(a, tip, color, width);
        cv.segment(tip, b, color, width);
    };
    if (q.contrast) stroke(q.keyline, arm * .78f);
    stroke(box.highContrast ? q.fill : ink(0xf7fcff, q.fill.a), arm * .42f);
}

void paintCues(auto& cv, const Layout& box, const Frame& frame, const Options& o,
               unsigned sectors = 0x1ffu) {
    if (frame.running && !frame.failed && o.opacity > 0) {
        for (int i = 0; i < 9; ++i) {
            if (!(sectors & (1u << i)) || unit(frame.level[i]) <= threshold) continue;
            const Cue q = cue(frame, i, box, o);
            if (i == 8) {
                // Mono and unpositioned energy use a complete inner halo.
                const float r = box.radius * (.42f + .18f * q.level);
                paintRing(cv, box.center, r, q);
            } else if (o.style == 1) {
                paintEdge(cv, box, i, q);
            } else {
                const float span = frame.events ? .12f + .17f * q.level :
                    (frame.channels == 2 ? .78f : .346f) * (.21f + .79f * q.level);
                paintArc(cv, box, (i - 1) * pi / 4.f, span, q);
            }
        }
        // Draw last so undirected bass cannot cover a marker on a small radar.
        if (frame.events) {
            for (int i = 0; i < 8; ++i)
                if ((sectors & (1u << i)) && unit(frame.level[i]) > threshold)
                    paintChevron(cv, box, i, cue(frame, i, box, o), o.style == 1);
        }
    }
}

std::wstring panelLabel(const Frame& frame) {
    if (frame.failed) return L"Capture lost";
    if (!frame.status.empty()) return frame.status;
    if (!frame.running) return L"Paused";
    return active(frame) ? L"Live" : L"Live   \u00b7   Quiet";
}

void scene(Canvas& cv, const Layout& box, const Frame& frame, const Options& o, View view,
           ID2D1Bitmap* backdrop=nullptr, bool captionOnly=false, bool gridOnly=false) {
    const bool overlay = view == View::Overlay;
    const auto background = box.highContrast ? tint(GetSysColor(COLOR_WINDOW)) : ink(0x101214);
    if (captionOnly) {
        cv.target->Clear(ink(0, 0.f));
    } else if (backdrop) {
        cv.target->DrawBitmap(backdrop, nullptr, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    } else {
        cv.target->Clear(overlay ? ink(0, 0.f) : background);
        if (!overlay) reference(cv, box, o.style,gridOnly);
    }
    if (!captionOnly) paintCues(cv, box, frame, o);
    if (view == View::Companion) {
        const float size = std::clamp(14.f * box.scale, 11.f, 36.f);
        // In edge mode keep the label below the maximum neutral ring. The
        // text stays fixed even when the activity level varies.
        const float y = o.style == 1 && !gridOnly ?
            box.center.y + .6f * (box.radius + box.weight) + size * 1.5f :
            box.h - 22.f * box.scale;
        const auto rect = D2D1::RectF(19.f * box.scale, y - 1.45f * size,
                                      box.w - 19.f * box.scale, y + 1.45f * size);
        const auto label = panelLabel(frame);
        auto& gfx = graphics();
        cv.brush->SetColor(box.highContrast ? tint(GetSysColor(COLOR_WINDOWTEXT)) : ink(0xc2c8ca));
        if (auto* text = gfx.statusLayout(label, size, rect.right - rect.left, rect.bottom - rect.top)) {
            cv.target->DrawTextLayout({rect.left, rect.top}, text, cv.brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        } else if (auto* format = gfx.format(size)) {
            cv.target->DrawText(label.c_str(), static_cast<UINT32>(label.size()), format, rect,
                                cv.brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
}

bool drawDC(HDC dc, const RECT& rect, const Layout& box, const Frame& frame,
            const Options& opts, View view, bool captionOnly = false, bool gridOnly=false) {
    auto& gfx = graphics();
    auto* target = gfx.bind(dc, rect);
    Canvas cv(target);
    if (!cv.brush) return false;
    target->BeginDraw();
    target->SetTransform(D2D1::Matrix3x2F::Identity());
    scene(cv, box, frame, opts, view, nullptr, captionOnly,gridOnly);
    const HRESULT hr = target->EndDraw();
    if (FAILED(hr)) gfx.dc.Reset();
    return SUCCEEDED(hr);
}
} // namespace

void drawPreview(HDC dc, RECT bounds, const Frame& frame, const Options& opts, UINT dpi) {
    if (!dc || IsRectEmpty(&bounds)) return;
    auto box = layout(static_cast<float>(bounds.right - bounds.left),
                      static_cast<float>(bounds.bottom - bounds.top), View::Preview, float(dpi), opts);
    if (!drawDC(dc, bounds, box, frame, opts, View::Preview))
        FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
}

namespace {
struct Placement {
    DWORD version = 1;
    LONG x{}, y{}, width{}, height{};
    UINT dpi{};
};

// Positions are relative to the monitor work area. A previous unplugged
// monitor must never leave the companion off-screen.
std::filesystem::path displaySettings() {
    wchar_t folder[4096];
    const DWORD size = GetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR", folder, ARRAYSIZE(folder));
    if (size) return size < ARRAYSIZE(folder) ? std::filesystem::path(folder) : std::filesystem::path();
    PWSTR raw{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw))) return {};
    std::filesystem::path result(raw);
    CoTaskMemFree(raw);
    return result / L"TruongRadar";
}
RECT workArea(RECT rect) {
    MONITORINFO info{};
    info.cbSize = sizeof info;
    const auto monitor = MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(monitor, &info)) return info.rcWork;
    return rect;
}
RECT restore(RECT screen, UINT dpi, bool mini) {
    const RECT area = workArea(screen);
    const LONG maxW = area.right - area.left, maxH = area.bottom - area.top;
    const LONG size = MulDiv(mini ? 290 : 480, dpi, 96);
    LONG w = size, h = size;
    LONG x = (maxW - w) / 2, y = (maxH - h) / 2;
    try {
        auto folder = displaySettings();
        Placement p;
        if (!folder.empty() && std::ifstream(folder / L"companion.bin", std::ios::binary)
                .read(reinterpret_cast<char*>(&p), sizeof p) && p.version == 1 &&
            p.dpi >= 48 && p.dpi <= 960 && p.width >= 100 && p.width < 65536 &&
            p.height >= 100 && p.height < 65536) {
            w = MulDiv(p.width, dpi, p.dpi);
            h = MulDiv(p.height, dpi, p.dpi);
            x = MulDiv(p.x, dpi, p.dpi);
            y = MulDiv(p.y, dpi, p.dpi);
        }
    } catch (...) { /* Use the default size if the preferences are unavailable. */ }
    w = std::min(maxW, std::max(w, static_cast<LONG>(MulDiv(210, dpi, 96))));
    h = std::min(maxH, std::max(h, static_cast<LONG>(MulDiv(210, dpi, 96))));
    x = area.left + std::clamp(x, 0L, maxW - w);
    y = area.top + std::clamp(y, 0L, maxH - h);
    return {x, y, x + w, y + h};
}
void remember(RECT bounds, UINT dpi) {
    if (IsRectEmpty(&bounds) || !dpi) return;
    try {
        const auto folder = displaySettings();
        if (folder.empty()) return;
        std::filesystem::create_directories(folder);
        const auto temp = folder / L"companion.tmp";
        const auto area = workArea(bounds);
        const Placement p{1, bounds.left - area.left, bounds.top - area.top,
                          bounds.right - bounds.left, bounds.bottom - bounds.top, dpi};
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(&p), sizeof p);
        out.close();
        if (out.good())
            MoveFileExW(temp.c_str(), (folder / L"companion.bin").c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } catch (...) { /* Display teardown must still complete. */ }
}

// Partition pixels by angular distance from their speaker. Most of each
// arc is far from the two tips. In that part only the taper changes, so
// distances can be evaluated four at a time without testing the end cap.
// The last few degrees use the same rounded tip as the uncached path.
struct ArcMap {
    struct Sample { float along, normal, theta, error, d2; int offset; };
    // One cache line for the four-lane body. Only the ends of an arc
    // need the two extra distances used by the rounded cap.
    struct alignas(16) Block {
        float theta[4], error[4], d2[4];
        int offset[4];
    };
    struct Cap { float along, normal; int row; };
    static constexpr unsigned buckets=48, radialBins=32;
    struct Sector {
        std::unique_ptr<Block[]> blocks;
        std::unique_ptr<Cap[]> caps;
        std::unique_ptr<int[]> mirrors;
        std::unique_ptr<unsigned[]> cut;
        std::array<unsigned,buckets+1> end{};
        bool attempted{};
        float step{};
    };
    std::array<Sector,8> sectors{};
    float cx{}, cy{}, radius=-1.f, pad{};
    int stride{}, height{};
    bool wide{};
    unsigned total{};

    Sector* prepare(float x, float y, const Layout& box, int w, int h, float angle, float nx, float ny,
                    bool emphasis, bool stereo, bool transparent) {
        // Size the annulus to the largest stroke this layout can actually
        // draw. Stereo spans more than one sector, but only on the sides.
        const float outline=box.highContrast ? 1.5f : (emphasis ? 2.f : 1.f);
        const float margin=std::max(.58f*box.weight,1.5f*box.scale)+2.5f*outline*std::max(1.f,box.scale)+.51f;
        if (cx!=x || cy!=y || radius!=box.radius || pad!=margin || stride!=w || height!=h || wide!=stereo) {
            sectors={}; total=0;
            cx=x; cy=y; radius=box.radius; pad=margin; stride=w; height=h; wide=stereo;
        }
        if (radius>500 || radius<3.f*margin) return nullptr;
        const int slot=static_cast<int>(std::round(angle*(4.f/pi)))+1;
        if (static_cast<unsigned>(slot)>=sectors.size()) return nullptr;
        auto& s=sectors[slot];
        if (s.attempted) return s.blocks ? &s : nullptr;
        s.attempted=true;
        const float outer=radius+pad, inner=radius-pad;
        const float maxSpan=wide && (slot==3 || slot==7) ? .781f : .347f;
        const float maxAngle=maxSpan+std::asin((2.5f*outline*std::max(1.f,box.scale)+.51f)/inner);
        s.step=maxAngle/buckets;
        // A thick, isolated overlay arc on a square pixel grid is symmetric
        // about its speaker axis. Only one half needs shading when even the
        // widest cap stays inside its octant. Panels have nonuniform guides,
        // and clipped or overlapping sectors need independent blending.
        const bool reflect=transparent && !wide && box.weight>=14 && maxAngle<pi/8.f &&
            w==h && 2.f*cx==w-1 && 2.f*cy==h-1 && outer<=cx;
        const auto mirror=[&](int col,int row) {
            switch (slot%4) {
            case 0: return col*w+row;
            case 1: return row*w+(w-1-col);
            case 2: return (h-1-col)*w+(w-1-row);
            default:return (h-1-row)*w+col;
            }
        };
        // Walk only the part of each scanline inside the annulus. Build
        // on first use of each speaker. Keep memory bounded per surface.
        // Bound the first draw by the maximum chord plus stroke padding.
        // Each new speaker only scans its own part of the ring.
        const float reach=pad+2.f*radius*std::sin(maxAngle*.5f)+1.f;
        const float apexX=cx+nx*radius, apexY=cy+ny*radius;
        const int left=std::max(0,int(std::floor(apexX-reach)));
        const int top=std::max(0,int(std::floor(apexY-reach)));
        const int last=std::min(h-1,int(std::ceil(apexY+reach)));
        const int endX=std::min(w-1,int(std::ceil(apexX+reach)));
        const float limit=std::tan(maxAngle);
        const auto walk=[&](auto visit) {
            for (int j=top;j<=last;++j) {
                const float dy=j-cy;
                const float farX=std::sqrt(std::max(0.f,outer*outer-dy*dy));
                const float nearX=std::sqrt(std::max(0.f,inner*inner-dy*dy));
                const int right=std::min(endX,int(std::ceil(cx+farX)));
                const int gap=int(std::ceil(cx-nearX)), resume=int(std::floor(cx+nearX));
                for (int i=std::max(left,int(std::floor(cx-farX)));i<=right;++i) {
                    if (i>gap && i<resume) { i=resume; if (i>right) break; }
                    const float dx=i-cx, d2=dx*dx+dy*dy;
                    const float along=std::abs(dx*ny-dy*nx), normal=dx*nx+dy*ny;
                    if (normal<=0 || along>limit*normal || d2<inner*inner || d2>outer*outer) continue;
                    if (reflect && j*w+i>mirror(i,j)) continue;
                    visit(along,normal,d2,j*w+i);
                }
            }
        };
        unsigned count=0;
        walk([&](float,float,float,int){++count;});
        if (!count || total+count>98304) return nullptr;
        std::unique_ptr<Sample[]> samples(new (std::nothrow) Sample[count]);
        if (!samples) return nullptr;
        if (reflect) {
            s.mirrors.reset(new(std::nothrow) int[count]);
            if (!s.mirrors) return nullptr;
        }
        s.caps.reset(new (std::nothrow) Cap[count]);
        if (!s.caps) return nullptr;
        s.blocks.reset(new (std::nothrow) Block[(count+3)/4]);
        if (!s.blocks) {s.caps.reset(); return nullptr;}
        total+=count;
        // In thick arcs, group the solid interior and outside pixels so
        // four neighboring samples often need only a fill or no work.
        const unsigned bins=box.weight>=14 ? radialBins : 1;
        std::array<unsigned,buckets*radialBins+1> starts{};
        const auto bucket=[&](float theta,float error) {
            const auto angular=std::min(buckets-1,unsigned(theta/s.step));
            if (bins==1) return angular;
            return angular*bins+std::min(bins-1,unsigned(error*(bins/pad)));
        };
        unsigned next=0;
        walk([&](float along,float normal,float d2,int offset){
            const float theta=std::atan(along/normal);
            const float error=std::abs(std::sqrt(d2)-radius);
            samples[next++]={along,normal,theta,error,d2,offset};
            ++starts[bucket(theta,error)+1];
        });
        for (unsigned k=1;k<=buckets*bins;++k) starts[k]+=starts[k-1];
        for (unsigned k=1;k<=buckets;++k) s.end[k]=starts[k*bins];
        if (bins>1) {
            s.cut.reset(new(std::nothrow) unsigned[buckets*radialBins+1]);
            if (s.cut) std::copy_n(starts.begin(),buckets*radialBins+1,s.cut.get());
        }
        for (unsigned k=0;k<count;++k) {
            const auto& sample=samples[k];
            const unsigned index=starts[bucket(sample.theta,sample.error)]++;
            if (reflect) s.mirrors[index]=mirror(sample.offset%w,sample.offset/w);
            auto& block=s.blocks[index/4];
            const unsigned lane=index%4;
            block.theta[lane]=sample.theta;
            block.error[lane]=sample.error;
            block.d2[lane]=sample.d2;
            block.offset[lane]=sample.offset;
            s.caps[index]={sample.along,sample.normal,sample.offset/w};
        }
        return &s;
    }
};
// Write into the layered window's existing premultiplied DIB to avoid
// Direct2D software path construction and DC copies on each submission.
// All three views share cue selection, placement, widths and palette.
struct OverlayCanvas {
    DWORD* pixels;
    int w, h;
    Point origin;
    ArcMap& arcs;
    bool emphasis, stereo;
    bool transparent{};
    bool sharedHalo{};

    static DWORD pack(Color c, float coverage = 1.f) {
        const float a = c.a * coverage * 255.f;
        return (DWORD(a + .5f) << 24) | (DWORD(c.r * a + .5f) << 16) |
               (DWORD(c.g * a + .5f) << 8) | DWORD(c.b * a + .5f);
    }
    static void span(DWORD* dst, int n, DWORD src) {
        if (n == 1) { *dst = blendPixel(*dst,src); return; }
        blendSpan(dst, n, src);
    }

    void line(Point a, Point b, Color color, float width, bool, bool capsOnly=false) const {
        if (color.a <= 0) return;
        // Integer coordinates represent pixel centers in this calculation.
        const float x0 = std::min(a.x, b.x) - origin.x - .5f;
        const float x1 = std::max(a.x, b.x) - origin.x - .5f;
        const float y0 = std::min(a.y, b.y) - origin.y - .5f;
        const float y1 = std::max(a.y, b.y) - origin.y - .5f;
        const float outer = .5f * (width + 1);
        const float inner = std::max(0.f, outer - 1);
        const int first = std::max(0, int(std::ceil(y0 - outer)));
        const int last = std::min(h - 1, int(std::floor(y1 + outer)));
        for (int y = first; y <= last; ++y) {
            const float dy = std::max(0.f, std::max(y0 - y, y - y1));
            const float dx = std::sqrt(std::max(0.f, outer * outer - dy * dy));
            const int l = std::max(0, int(std::ceil(x0 - dx)));
            const int r = std::min(w, int(std::floor(x1 + dx)) + 1);
            if (l >= r) continue;
            // Rows along a vertical bar share the same two edges and fill.
            // Compute their coverage only once, as for a horizontal strip.
            const int bottom = dy == 0 ? std::min(last, int(std::floor(y1))) : y;
            if (capsOnly && x0==x1 && dy==0) { y=bottom; continue; }
            auto block = [&](int x, int n, DWORD src) {
                for (int row = y; row <= bottom; ++row)
                    span(pixels + row * w + x, n, src);
            };
            const float full = std::sqrt(std::max(0.f, inner * inner - dy * dy));
            const int begin = std::clamp(int(std::ceil(x0 - full)), l, r);
            const int end = std::clamp(int(std::floor(x1 + full)) + 1, begin, r);
            auto shade = [&](int x) {
                const float d = std::max(0.f, std::max(x0 - x, x - x1));
                return pack(color, unit(outer - std::sqrt(d * d + dy * dy)));
            };
#if defined(_XM_SSE_INTRINSICS_) || defined(_XM_ARM_NEON_INTRINSICS_)
            // A vertical bar repeats the same four colors down every row,
            // including fractional coverage on the two outside columns.
            // Broadcast their blend factors once per group. Zero coverage
            // in the last group leaves adjacent pixels exactly unchanged.
            if (bottom-y >= 4 && x0 == x1 && w >= 4) {
                const DWORD solid = pack(color);
                for (int base = l; base < r; base += 4) {
                    const int start = std::min(base, w - 4);
                    DWORD paint[4], inverse[4];
                    for (int lane = 0; lane < 4; ++lane) {
                        const int x = start + lane;
                        paint[lane] = x < base || x >= r ? 0 :
                            x >= begin && x < end ? solid : shade(x);
                        inverse[lane] = (255u - (paint[lane] >> 24)) * 0x01010101u;
                    }
#if defined(_XM_SSE_INTRINSICS_)
                    const auto src = _mm_loadu_si128(reinterpret_cast<const __m128i*>(paint));
                    const auto inv = _mm_loadu_si128(reinterpret_cast<const __m128i*>(inverse));
                    const auto lo = _mm_unpacklo_epi8(inv, _mm_setzero_si128());
                    const auto hi = _mm_unpackhi_epi8(inv, _mm_setzero_si128());
                    const auto scale = [](__m128i words, __m128i factors) {
                        const auto m = _mm_add_epi16(_mm_mullo_epi16(words, factors), _mm_set1_epi16(128));
                        return _mm_srli_epi16(_mm_add_epi16(m, _mm_srli_epi16(m, 8)), 8);
                    };
                    for (int row = y; row <= bottom; ++row) {
                        auto* out = reinterpret_cast<__m128i*>(pixels + row * w + start);
                        const auto dst = _mm_loadu_si128(out);
                        const auto a0 = scale(_mm_unpacklo_epi8(dst, _mm_setzero_si128()), lo);
                        const auto a1 = scale(_mm_unpackhi_epi8(dst, _mm_setzero_si128()), hi);
                        _mm_storeu_si128(out, _mm_add_epi8(src, _mm_packus_epi16(a0, a1)));
                    }
#else
                    const auto src = vld1q_u8(reinterpret_cast<const unsigned char*>(paint));
                    const auto inv = vld1q_u8(reinterpret_cast<const unsigned char*>(inverse));
                    const auto scale = [](uint8x8_t bytes, uint8x8_t factors) {
                        const auto m = vaddq_u16(vmull_u8(bytes, factors), vdupq_n_u16(128));
                        return vshrn_n_u16(vaddq_u16(m, vshrq_n_u16(m, 8)), 8);
                    };
                    for (int row = y; row <= bottom; ++row) {
                        auto* out = reinterpret_cast<unsigned char*>(pixels + row * w + start);
                        const auto dst = vld1q_u8(out);
                        const auto a0 = scale(vget_low_u8(dst), vget_low_u8(inv));
                        const auto a1 = scale(vget_high_u8(dst), vget_high_u8(inv));
                        vst1q_u8(out, vaddq_u8(src, vcombine_u8(a0, a1)));
                    }
#endif
                }
                y = bottom;
                continue;
            }
#endif
            for (int x = l; x < begin; ++x) block(x, 1, shade(x));
            const DWORD body = pack(color, unit(outer - dy));
            if (capsOnly && x0!=x1) {
                const int left=std::clamp(int(std::ceil(x0)),begin,end);
                const int right=std::clamp(int(std::floor(x1))+1,left,end);
                block(begin,left-begin,body);
                block(right,end-right,body);
            } else block(begin,end-begin,body);
            for (int x = end; x < r; ++x) block(x, 1, shade(x));
            y = bottom;
        }
    }

    // The fast strip rasterizer above assumes horizontal or vertical lines.
    // Clip each short chevron arm to the current DIB, then antialias using
    // the distance to its finite segment (including the two round caps).
    void segment(Point a, Point b, Color color, float width) const {
        const float ax = a.x - origin.x - .5f, ay = a.y - origin.y - .5f;
        const float vx = b.x - a.x, vy = b.y - a.y;
        const float outer = .5f * (width + 1.f);
        const int left = std::max(0, int(std::ceil(std::min(ax, ax + vx) - outer)));
        const int right = std::min(w - 1, int(std::floor(std::max(ax, ax + vx) + outer)));
        const int top = std::max(0, int(std::ceil(std::min(ay, ay + vy) - outer)));
        const int bottom = std::min(h - 1, int(std::floor(std::max(ay, ay + vy) + outer)));
        if (left > right || top > bottom || color.a <= 0) return;
        const DWORD solid = pack(color);
        // Chevron geometry is fixed even while its opacity changes. Cache
        // fully covered runs and the exact fractional coverage of the rim.
        // Offsets are local to this stride and clipped rectangle, never
        // pointers into a previous window or pixels from a previous frame.
        struct Key {
            float ax, ay, vx, vy, outer;
            int left, right, top, bottom, stride;
            bool operator==(const Key&) const = default;
        };
        struct Stamp {
            struct Run { int offset, length; };
            struct Edge { int offset; float alpha; };
            Key key;
            unsigned runs, edges;
            Run body[32];
            Edge rim[128];
        };
        Stamp* stamp = nullptr;
        if (right - left < 24 && bottom - top < 24) {
            // At most 256 small stamps per drawing thread. Two possible
            // slots per key let the overlay, window and preview coexist.
            static thread_local std::array<std::unique_ptr<Stamp>, 256> slots;
            const Key key{ax, ay, vx, vy, outer, left, right, top, bottom, w};
            const unsigned hash = (std::bit_cast<unsigned>(ax) * 31u +
                                   std::bit_cast<unsigned>(ay) * 13u +
                                   std::bit_cast<unsigned>(outer) + 47u * w +
                                   97u * left + 179u * top) * 2654435761u;
            auto& primary = slots[hash >> 24];
            auto& secondary = slots[(hash >> 16) & 255];
            auto& slot = primary && !(primary->key == key) &&
                (!secondary || secondary->key == key) ? secondary : primary;
            if (slot && slot->key == key) {
                for (unsigned i = 0; i < slot->runs; ++i) {
                    const auto run = slot->body[i];
                    span(pixels + run.offset, run.length, solid);
                }
                for (unsigned i = 0; i < slot->edges; ++i) {
                    const auto edge = slot->rim[i];
                    span(pixels + edge.offset, 1, pack(color, edge.alpha));
                }
                return;
            }
            if (!slot) slot.reset(new (std::nothrow) Stamp);
            if ((stamp = slot.get()) != nullptr) {
                stamp->key = key;
                stamp->runs = stamp->edges = 0;
            }
        }
        const float inv = 1.f / (vx * vx + vy * vy);
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                const float u = std::clamp(((x - ax) * vx + (y - ay) * vy) * inv, 0.f, 1.f);
                const float dx = x - ax - u * vx, dy = y - ay - u * vy;
                const float square = dx * dx + dy * dy;
                if (square >= outer * outer) continue;
                const float alpha = outer - std::sqrt(square);
                const int offset = y * w + x;
                span(pixels + offset, 1, alpha >= 1.f ? solid : pack(color, alpha));
                if (!stamp) continue;
                if (alpha >= 1.f) {
                    if (stamp->runs) {
                        auto& last = stamp->body[stamp->runs - 1];
                        if (last.offset + last.length == offset) { ++last.length; continue; }
                    }
                    if (stamp->runs < std::size(stamp->body)) {
                        stamp->body[stamp->runs++] = {offset, 1};
                        continue;
                    }
                } else if (stamp->edges < std::size(stamp->rim)) {
                    stamp->rim[stamp->edges++] = {offset, alpha};
                    continue;
                }
                // An atypical shape that exceeds either capacity continues
                // down the ordinary rasterizer. Never reuse a partial stamp.
                stamp->key.stride = 0;
                stamp = nullptr;
            }
        }
    }
};

// The four samples need not be adjacent in memory. Each lane contains
// one complete BGRA pixel. Keep stroke compositing in registers, using
// the same integer rounding as blendPixel at every layer.
namespace strokes {
using namespace DirectX;
#if defined(_XM_SSE_INTRINSICS_)
using Pixels=__m128i;
inline Pixels pack(Color c, FXMVECTOR cover) noexcept {
    const auto a=_mm_mul_ps(_mm_mul_ps(_mm_set1_ps(c.a),cover),_mm_set1_ps(255.f));
    const auto byte=[](__m128 v){return _mm_cvttps_epi32(_mm_add_ps(v,_mm_set1_ps(.5f)));};
    const auto b=byte(_mm_mul_ps(a,_mm_set1_ps(c.b)));
    const auto g=byte(_mm_mul_ps(a,_mm_set1_ps(c.g)));
    const auto r=byte(_mm_mul_ps(a,_mm_set1_ps(c.r)));
    return _mm_or_si128(_mm_or_si128(b,_mm_slli_epi32(g,8)),
                        _mm_or_si128(_mm_slli_epi32(r,16),_mm_slli_epi32(byte(a),24)));
}
inline Pixels over(Pixels dst,Pixels src) noexcept {
    const auto inv=_mm_sub_epi32(_mm_set1_epi32(255),_mm_srli_epi32(src,24));
    const auto factor=_mm_or_si128(inv,_mm_slli_epi32(inv,16));
    const auto scale=[factor](Pixels v){
        const auto t=_mm_add_epi16(_mm_mullo_epi16(v,factor),_mm_set1_epi16(128));
        return _mm_srli_epi16(_mm_add_epi16(t,_mm_srli_epi16(t,8)),8);
    };
    const auto rb=scale(_mm_and_si128(dst,_mm_set1_epi16(255)));
    const auto ga=scale(_mm_srli_epi16(dst,8));
    return _mm_add_epi8(src,_mm_or_si128(rb,_mm_slli_epi16(ga,8)));
}
#elif defined(_XM_ARM_NEON_INTRINSICS_)
using Pixels=uint32x4_t;
inline Pixels pack(Color c,FXMVECTOR cover) noexcept {
    const auto a=vmulq_n_f32(vmulq_n_f32(cover,c.a),255.f);
    const auto byte=[](float32x4_t v){return vcvtq_u32_f32(vaddq_f32(v,vdupq_n_f32(.5f)));};
    const auto b=byte(vmulq_n_f32(a,c.b)), g=byte(vmulq_n_f32(a,c.g)), r=byte(vmulq_n_f32(a,c.r));
    return vorrq_u32(vorrq_u32(b,vshlq_n_u32(g,8)),vorrq_u32(vshlq_n_u32(r,16),vshlq_n_u32(byte(a),24)));
}
inline Pixels over(Pixels dst,Pixels src) noexcept {
    // Broadcast each inverse alpha to BGRA. Two rounded shifts give the
    // same nearest-integer division by 255 as blendPixel for 0..65025.
    static constexpr unsigned char alpha[]{3,3,3,3,7,7,7,7,11,11,11,11,15,15,15,15};
    const auto s=vreinterpretq_u8_u32(src), d=vreinterpretq_u8_u32(dst);
    const auto inv=vmvnq_u8(vqtbl1q_u8(s,vld1q_u8(alpha)));
    const auto scale=[](uint8x8_t a,uint8x8_t b) {
        const auto m=vmull_u8(a,b);
        return vraddhn_u16(m,vrshrq_n_u16(m,8));
    };
    const auto lo=scale(vget_low_u8(d),vget_low_u8(inv));
    const auto hi=scale(vget_high_u8(d),vget_high_u8(inv));
    return vreinterpretq_u32_u8(vaddq_u8(s,vcombine_u8(lo,hi)));
}
#endif
} // namespace strokes

void paintArc(OverlayCanvas& cv, const Layout& box, float angle, float half, const Cue& q) {
    const float cx = box.center.x - cv.origin.x - .5f;
    const float cy = box.center.y - cv.origin.y - .5f;
    const float radius = box.radius, width = q.width * .5f;
    const float reach = 2.5f * q.outline + .5f;
    const float pad = width + reach;
    const float minD = std::max(0.f, radius - pad);
    const float maxD = radius + pad;
    // All axes are multiples of 45 degrees and the longest half-span is
    // less than 45 degrees. Both ends and the midpoint bound the arc.
    const float nx = std::sin(angle), ny = -std::cos(angle);
    const float tx = std::cos(half), ty = std::sin(half);
    const Point apex{cx + nx * radius, cy + ny * radius};
    const Point a = radial({cx, cy}, angle - half, radius);
    const Point b = radial({cx, cy}, angle + half, radius);
    const int l = std::max(0, int(std::ceil(std::min({a.x, apex.x, b.x}) - pad)));
    const int r = std::min(cv.w - 1, int(std::floor(std::max({a.x, apex.x, b.x}) + pad)));
    const int top = std::max(0, int(std::ceil(std::min({a.y, apex.y, b.y}) - pad)));
    const int bottom = std::min(cv.h - 1, int(std::floor(std::max({a.y, apex.y, b.y}) + pad)));
    const DWORD glow = cv.pack(q.glow), keyline = cv.pack(q.keyline);
    const DWORD highlight = cv.pack(q.highlight), fill = cv.pack(q.fill);
    const float taper = 3.28f * width / (radius * half);
    const float tipScale = std::sqrt(1.f + taper * taper);
    const float lo=minD*minD, hi=maxD*maxD;
    const auto shade=[&](int offset,float d) {
        const float boundary=std::abs(d);
        if (d>=reach) return;
        DWORD value=cv.pixels[offset];
        auto over=[&](float alpha, DWORD full, Color c) {
            if (alpha>0) value=blendPixel(value,alpha>=1 ? full : cv.pack(c,alpha));
        };
        over(reach-boundary,glow,q.glow);
        if (q.emphasize) over(1.75f*q.outline+.5f-boundary,highlight,q.highlight);
        if (q.contrast) over(q.outline+.5f-boundary,keyline,q.keyline);
        over(.5f-d,fill,q.fill);
        cv.pixels[offset]=value;
    };
    const auto project=[&](float along,float normal,float theta,float error,int offset) {
        const float end=along*tx-normal*ty;
        if (end>=reach || normal<=0) return;
        float d=end;
        if (end>=0) {
            const float off=std::abs(along*ty+normal*tx-radius)-width*.18f;
            if (off>0) d=end>taper*off ? std::sqrt(end*end+off*off) : (off+end*taper)/tipScale;
        } else {
            const float u=theta/half;
            const float slope=taper*u*u*u;
            const float delta=width*(1.f-.82f*u*u*u*u);
            d=std::max(end,(error-delta)/std::sqrt(1.f+slope*slope));
        }
        shade(offset,d);
    };
    auto* sector=cv.arcs.prepare(cx,cy,box,cv.w,cv.h,angle,nx,ny,cv.emphasis,cv.stereo,cv.transparent);
    if (sector && pad<=cv.arcs.pad) {
        const float margin=std::asin((reach+.005f)/minD);
        const auto& ends=sector->end;
        const unsigned firstTip=std::min(ArcMap::buckets,unsigned(std::max(0.f,half-margin)/sector->step));
        const unsigned pastTip=std::min(ArcMap::buckets,1u+unsigned((half+margin)/sector->step));
        const unsigned middle=ends[firstTip], last=ends[pastTip];
        const auto* const data=sector->blocks.get();
        const auto* mirror=sector->mirrors.get();
        unsigned i=0;
        using namespace DirectX;
        const auto halfV=XMVectorReplicate(half), taperV=XMVectorReplicate(taper);
        const auto widthV=XMVectorReplicate(width);
        auto bulk=[&](unsigned first,unsigned stop) {
            for (unsigned j=first;j<stop;j+=4) {
                const auto& p=data[j/4];
                XMVECTOR angleV, error, square;
                std::memcpy(&angleV,p.theta,sizeof angleV);
                std::memcpy(&error,p.error,sizeof error);
                std::memcpy(&square,p.d2,sizeof square);
                const auto u=XMVectorDivide(angleV,halfV);
                const auto slope=XMVectorMultiply(XMVectorMultiply(XMVectorMultiply(taperV,u),u),u);
                auto term=XMVectorMultiply(XMVectorReplicate(.82f),u);
                term=XMVectorMultiply(XMVectorMultiply(XMVectorMultiply(term,u),u),u);
                const auto delta=XMVectorMultiply(widthV,XMVectorSubtract(g_XMOne,term));
                const auto scale=XMVectorSqrt(XMVectorAdd(g_XMOne,XMVectorMultiply(slope,slope)));
                const auto distances=XMVectorDivide(XMVectorSubtract(error,delta),scale);
#if defined(_XM_SSE_INTRINSICS_) || defined(_XM_ARM_NEON_INTRINSICS_)
                const auto inside=XMVectorAndInt(XMVectorGreaterOrEqual(square,XMVectorReplicate(lo)),
                                                 XMVectorLessOrEqual(square,XMVectorReplicate(hi)));
                const auto d=XMVectorSelect(XMVectorReplicate(reach),distances,inside);
                const auto boundary=XMVectorAbs(d);
                // Wide, isolated sectors start on a clear surface. No
                // destination loads or blends are needed for the first ink.
                DWORD values[4];
                strokes::Pixels dst;
                const auto ink=[&](Color color,float thresholdV,FXMVECTOR distance) {
                    const auto cover=XMVectorSaturate(XMVectorSubtract(XMVectorReplicate(thresholdV),distance));
                    return strokes::pack(color,cover);
                };
                const auto light=ink(q.glow,reach,boundary);
                if (mirror) dst=light;
                else {
                    for (unsigned k=0;k<4;++k) values[k]=cv.pixels[p.offset[k]];
                    std::memcpy(&dst,values,sizeof dst);
                    dst=strokes::over(dst,light);
                }
                if(q.emphasize) dst=strokes::over(dst,ink(q.highlight,1.75f*q.outline+.5f,boundary));
                if(q.contrast) dst=strokes::over(dst,ink(q.keyline,q.outline+.5f,boundary));
                dst=strokes::over(dst,ink(q.fill,.5f,d));
                std::memcpy(values,&dst,sizeof values);
                for(unsigned k=0;k<4;++k) cv.pixels[p.offset[k]]=values[k];
                if (mirror) for(unsigned k=0;k<4;++k) cv.pixels[mirror[j+k]]=values[k];
#else
                float values[4];
                std::memcpy(values,&distances,sizeof values);
                for (unsigned k=0;k<4;++k)
                    if (p.d2[k]>=lo && p.d2[k]<=hi) shade(p.offset[k],values[k]);
                if (mirror) for(unsigned k=0;k<4;++k) cv.pixels[mirror[j+k]]=cv.pixels[p.offset[k]];
#endif
            }
        };
        if (sector->cut) {
            // Taper decreases monotonically, and slope increases, from
            // center toward the tip. Bound a whole angular interval by its
            // endpoints. Only skip a stroke if the entire group is clear
            // of its antialiasing ramp. Boundary groups use the exact path.
            constexpr unsigned bins=ArcMap::radialBins;
            const auto bin=[&](float distance) {
                return unsigned(std::clamp(distance*(bins/cv.arcs.pad),0.f,float(bins)));
            };
            float high=width;
            for (unsigned k=0;k<firstTip;++k) {
                const float u=(k+1)*sector->step/half;
                const float low=width*(1.f-.82f*u*u*u*u);
                const float slope=taper*u*u*u;
                const float guard=reach*std::sqrt(1.f+slope*slope)+.01f;
                const auto* offsets=sector->cut.get()+bins*k;
                const unsigned solid=offsets[bin(low-guard)] & ~3u;
                const unsigned mixed=(offsets[std::min(bins,1u+bin(high+guard))]+3u)&~3u;
                // A block straddling buckets belongs to both bounds.
                // Never skip those pixels or process the same one twice.
                const unsigned end=ends[k+1]&~3u;
                if (i<ends[k] && i<end) {bulk(i,i+4); i+=4;}
                if (mirror) for (;i<solid;i+=4) {
                    for (const auto offset:data[i/4].offset) cv.pixels[offset]=fill;
                    for (unsigned j=i;j<i+4;++j) cv.pixels[mirror[j]]=fill;
                }
                else for (;i<solid;i+=4)
                    for (const auto offset:data[i/4].offset)
                        cv.pixels[offset]=blendPixel(cv.pixels[offset],fill);
                bulk(i,std::min(end,mixed));
                i=end;
                high=low;
            }
        } else {
            i=middle&~3u;
            bulk(0,i);
        }
        const auto tip=[&](unsigned limit) {
            for (;i<limit;++i) {
                const auto& p=data[i/4];
                const unsigned k=i%4;
                if (p.d2[k]<lo || p.d2[k]>hi) continue;
                const auto cap=sector->caps[i];
                const int offset=p.offset[k], y=cap.row, x=offset-y*cv.w;
                if (x<l || x>r || y<top || y>bottom) continue;
                project(cap.along,cap.normal,p.theta[k],p.error[k],offset);
                if (mirror) cv.pixels[mirror[i]]=cv.pixels[offset];
            }
        };
        if (!sector->cut) {
            tip(last);
            return;
        }
        // A partial SIMD group may precede the tip. Inside the taper,
        // the first angle of a bucket gives its largest width. Past the
        // endpoint, the transverse distance is below reach, so the radius
        // differs from its projection by at most reach^2 / minD. Both
        // parts have slope factor <= tipScale. Skip only radial bins
        // entirely outside that bound, with slack for float rounding.
        tip(middle);
        constexpr unsigned bins=ArcMap::radialBins;
        const float guard=reach*tipScale+reach*reach/minD+.025f;
        for (unsigned k=firstTip;k<pastTip;++k) {
            const float u=std::min(1.f,k*sector->step/half);
            const float limit=width*(1.f-.82f*u*u*u*u)+guard;
            const unsigned bin=std::min(bins,1u+unsigned(limit*(bins/cv.arcs.pad)));
            tip(sector->cut[k*bins+bin]);
            i=ends[k+1];
        }
        return;
    }
    // Oversized views and allocation failures need no cache.
    for (int y=top;y<=bottom;++y) {
        const float dy=y-cy;
        const float nearX=std::sqrt(std::max(0.f,lo-dy*dy)), farX=std::sqrt(std::max(0.f,hi-dy*dy));
        const int innerLeft=int(cx-nearX)+1, innerRight=int(cx+nearX)-1;
        const int last=std::min(r,int(cx+farX)+1);
        for (int x=std::max(l,int(cx-farX));x<=last;++x) {
            if (x>innerLeft && x<innerRight) {x=innerRight; if (x>last) break;}
            const float dx=x-cx, d2=dx*dx+dy*dy;
            if (d2<lo || d2>hi) continue;
            const float along=std::abs(dx*ny-dy*nx), normal=dx*nx+dy*ny;
            if (normal>0 && along*tx-normal*ty<reach)
                project(along,normal,std::atan(along/normal),std::abs(std::sqrt(d2)-radius),y*cv.w+x);
        }
    }
}

// A live overlay is painted before either panel. Reuse its premultiplied
// square only when the exact same cue pixels can be placed without scaling.
// The owning layer clears this non-owning view before any write or release.
struct CueImage {
    const DWORD* pixels{};
    int width{}, height{};
    Point center{};
    float radius{}, weight{}, scale{};
    Options opts{};
    std::array<float,9> levels{}, accents{};
    int channels{};
    bool events{};

    bool matches(const Layout& box, const Frame& frame, const Options& o) const {
        return pixels && frame.running && !frame.failed && !box.highContrast &&
            radius==box.radius && weight==box.weight && scale==box.scale &&
            opts==o && channels==frame.channels && events==frame.events &&
            (o.style==1 ? levels[8]==frame.level[8] && accents[8]==frame.accent[8] :
                          levels==frame.level && accents==frame.accent) &&
            box.center.x-center.x==std::floor(box.center.x-center.x) &&
            box.center.y-center.y==std::floor(box.center.y-center.y);
    }

    void composite(DWORD* out,const DWORD* background,int x,int y,int count) const {
        if (y<0 || y>=height || x>=width || x+count<=0) {
            if (background!=out) std::copy_n(background,count,out);
            return;
        }
        const int begin=std::max(0,-x), end=std::min(count,width-x);
        if (begin && background!=out) std::copy_n(background,begin,out);
        const auto* src=pixels+y*width+(x+begin);
        int i=begin;
#if defined(_XM_SSE_INTRINSICS_)
        for (;i+4<=end;i+=4,src+=4) {
            const auto b=_mm_loadu_si128(reinterpret_cast<const __m128i*>(background+i));
            const auto a=_mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out+i),strokes::over(b,a));
        }
#elif defined(_XM_ARM_NEON_INTRINSICS_)
        for (;i+4<=end;i+=4,src+=4) {
            const auto b=vld1q_u32(reinterpret_cast<const uint32_t*>(background+i));
            const auto a=vld1q_u32(reinterpret_cast<const uint32_t*>(src));
            vst1q_u32(reinterpret_cast<uint32_t*>(out+i),strokes::over(b,a));
        }
#endif
        for (;i<end;++i) out[i]=blendPixel(background[i],*src++);
        if (end<count && background!=out) std::copy_n(background+end,count-end,out+end);
    }
};
thread_local CueImage cueImage;

void paintRing(OverlayCanvas& cv, Point c, float r, const Cue& q) {
    if (!cv.sharedHalo) {
        halo::draw(cv,c,r,q);
        return;
    }
    // In edge mode the fifth layer contains only the neutral halo. Reuse
    // its exact scanlines after the bars and before the event markers.
    const int offsetX=int(cueImage.center.x-c.x), offsetY=int(cueImage.center.y-c.y);
    const float pad=.5f*(q.width+6*q.outline+1)+.01f;
    const float outer=r+pad,inner=std::max(0.f,r-pad);
    const int first=std::max(0,int(std::floor(c.y-outer)));
    const int bottom=std::min(cv.h,int(std::ceil(c.y+outer)));
    for (int y=first;y<bottom;++y) {
        const float dy=y+.5f-c.y;
        const auto extent=[&](float radius) {
            return std::sqrt(std::max(0.f,radius*radius-dy*dy));
        };
        const float a=extent(outer),b=extent(inner);
        const auto blend=[&](int left,int right) {
            left=std::max(0,left);
            right=std::min(cv.w,right);
            if (right<=left) return;
            auto* row=cv.pixels+y*cv.w+left;
            cueImage.composite(row,row,left+offsetX,y+offsetY,right-left);
        };
        const int mid=int(std::ceil(c.x-b));
        blend(int(std::floor(c.x-a)),mid);
        blend(std::max(mid,int(std::floor(c.x+b))),int(std::ceil(c.x+a)));
    }
}

// Map the fitted image's active rows back to the full-resolution source.
// Each run stays inside a single destination row.
struct CueRun { int start, input, count; };
std::vector<CueRun> circleRuns(int side,const Layout& from,int step,bool events) {
    std::vector<CueRun> activeRows;
    activeRows.reserve(size_t(side)*3);
    // Outside the halo and the arc/arrow bands the guides never
    // change. Include both samples of every filtered pixel, offsets
    // from edge clamping and fractional centers on odd-size screens.
    const float r=from.radius/step, mid=(side-1)*.5f;
    const float scale=std::max(1.f,from.scale);
    const float width=.58f*from.weight;
    const float pad=(width+8.f*scale)/step+2.f;
    const float tips=events ? (width+22.f*scale)/step+2.f : pad;
    for(int y=0;y<side;++y) {
        const float dy=y-mid;
        const auto extent=[&](float value) {
            return value>std::abs(dy) ? std::sqrt(value*value-dy*dy) : 0.f;
        };
        const auto add=[&](float start,float end) {
            int l=std::max(0,int(std::floor(mid+start)))&~7;
            int h=std::min(side,(int(std::ceil(mid+end))+8)&~7);
            if (h<=l) return;
            const int index=y*side+l;
            if (!activeRows.empty()) {
                auto& prev=activeRows.back();
                if (prev.start>=y*side && prev.start+prev.count>=index) {
                    prev.count=std::max(prev.count,y*side+h-prev.start);
                    return;
                }
            }
            activeRows.push_back({index,step*(step*y*side+l),h-l});
        };
        const float a=extent(r+pad), b=extent(r-tips);
        const float c=extent(r*.60f+pad), d=extent(r*.42f-pad);
        if (a>0) {
            add(-a,-b);
            if (c>0) { add(-c,-d); add(d,c); }
            add(b,a);
        }
    }
    return activeRows;
}

// UpdateLayeredWindow copies an entire surface. A ring owns just its bounding
// square. Edges use thin, non-overlapping strips and one small neutral region.
struct Layer {
    HWND hwnd{};
    HDC dc{};
    HBITMAP bitmap{};
    DWORD* bits{};
    HGDIOBJ previous{};
    SIZE size{};
    bool lit{};
    bool placed{};
    POINT position{};
    unsigned long long identity{};
    ArcMap arcs;
    int lastExtent{};

    void release() {
        placed=false;
        identity=0;
        if (cueImage.pixels==bits) cueImage.pixels=nullptr;
        arcs = {};
        lastExtent=0;
        if (previous) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        dc = nullptr;
        previous = nullptr;
        bitmap = nullptr;
        bits = nullptr;
        size = {};
    }
    void reset() {
        if (hwnd) DestroyWindow(hwnd);
        hwnd = nullptr;
        lit = false;
        release();
    }
    bool resize(SIZE next) {
        if (next.cx == size.cx && next.cy == size.cy && dc) return true;
        release();
        if (next.cx <= 0 || next.cy <= 0) return false;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = next.cx;
        info.bmiHeader.biHeight = -next.cy;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels{};
        dc = CreateCompatibleDC(nullptr);
        if (dc) bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (bitmap) previous = SelectObject(dc, bitmap);
        if (!previous || !pixels) {
            release();
            return false;
        }
        bits = static_cast<DWORD*>(pixels);
        size = next;
        static thread_local unsigned long long serial{};
        identity=++serial;
        return true;
    }
    bool present(RECT screen, RECT region, const Layout& box, const Frame& frame, const Options& o,
                 unsigned sectors) {
        if (!resize({region.right - region.left, region.bottom - region.top})) return false;
        if (cueImage.pixels==bits) cueImage.pixels=nullptr;
        // Horizontal strips on wide screens have two long, empty gaps.
        // Include the maximum bar length, inset, glow and chevron arms.
        const int extent=o.style==1 && sectors!=(1u<<8) && size.cx==box.w ?
            int(std::ceil(.211f*std::min(box.w,box.h)+box.inset+
                          .58f*box.weight+20.f*std::max(1.f,box.scale)+2.f)) : 0;
        if (extent && lastExtent==extent && 4*extent<size.cx) {
            for (int y=0;y<size.cy;++y) {
                auto* row=bits+y*size.cx;
                std::fill_n(row,extent,0u);
                std::fill_n(row+size.cx/2-extent,2*extent+1,0u);
                std::fill_n(row+size.cx-extent,extent,0u);
            }
        } else {
            std::fill_n(bits, static_cast<size_t>(size.cx) * size.cy, 0u);
        }
        lastExtent=extent;
        OverlayCanvas cv{bits, static_cast<int>(size.cx), static_cast<int>(size.cy),
                         {static_cast<float>(region.left), static_cast<float>(region.top)},
                         arcs,o.emphasis!=0,frame.channels==2,true};
        paintCues(cv, box, frame, o, sectors);
        const bool square=o.style==1 ? sectors==(1u<<8) : sectors==0x1ffu;
        if (square && frame.running && !frame.failed && !box.highContrast) {
            cueImage={bits,cv.w,cv.h,{box.center.x-cv.origin.x,box.center.y-cv.origin.y},
                      box.radius,box.weight,box.scale,o,frame.level,frame.accent,frame.channels,frame.events};
        }
        return submit({screen.left + region.left, screen.top + region.top});
    }
    bool submit(POINT dest) {
        POINT source{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        // Windows can report success yet leave stale pixels if the DIB
        // size is omitted. Only the position is optional between moves.
        const bool stationary=placed && position.x==dest.x && position.y==dest.y;
        placed=false;
        if (!UpdateLayeredWindow(hwnd, nullptr, stationary?nullptr:&dest, &size,
                                 dc, &source, 0, &blend, ULW_ALPHA))
            return false;
        if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        position=dest;
        placed=true;
        return true;
    }
};

// This separate, small surface stays fixed while the directional layers move.
// The only transitions are a direct label change or dismissal. No pulses,
// animated fades, arrows, or reliance on color to communicate state.
struct Notice {
    enum class State { Idle, Live, Lost, Demo };
    static constexpr UINT_PTR timer = 1;
    static constexpr UINT duration = 1800;
    Layer layer;
    State state = State::Idle;
    int mode = -1;
    DWORD speakerMask{};
    bool quiet{}, indicator{};
    ULONGLONG deadline{};
    std::wstring message;

    void cancel() {
        if (layer.hwnd) KillTimer(layer.hwnd, timer);
        deadline = 0;
        message.clear();
    }
    void reset() {
        cancel();
        layer.reset();
        state = State::Idle;
        mode = -1;
        speakerMask = 0;
        quiet = indicator = false;
    }
    const wchar_t* marker() const {
        if (state == State::Demo) return L"DEMO";
        if (!indicator) return L"";
        if (state == State::Lost) return L"LOST";
        if (state == State::Live) return quiet ? L"QUIET" : L"LIVE";
        return L"WAIT";
    }
    bool draw(const RECT& screen, const std::wstring& label) {
        const LONG width = screen.right - screen.left, height = screen.bottom - screen.top;
        const auto dpi = GetDpiForWindow(layer.hwnd);
        const float scale = dpi / 96.f;
        const LONG margin = std::min<LONG>({MulDiv(52, dpi, 96), width / 10, height / 10});
        const LONG available = std::max(1L, width - 2 * margin);
        const LONG maxHeight = height - 2 * margin;
        const float padding = std::min(13.f * scale, (available - 1) * .5f);
        auto& gfx = graphics();
        auto* format = gfx.format(13.f * scale);
        if (!format) return false;
        // Measure at the actual reading width. A narrow, high-DPI display
        // can need a second line for the speaker map and channel count.
        ComPtr<IDWriteTextLayout> text;
        if (FAILED(gfx.text->CreateTextLayout(label.c_str(), static_cast<UINT32>(label.size()), format,
            available - 2 * padding, static_cast<float>(maxHeight), &text))) return false;
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(text->GetMetrics(&metrics))) return false;
        const bool wrapped = metrics.lineCount > 1;
        const LONG w = wrapped ? available : std::min(available, static_cast<LONG>(
            std::ceil(std::max(72.f * scale, metrics.width + 26.f * scale))));
        const LONG h = std::min<LONG>(maxHeight, wrapped ?
            static_cast<LONG>(std::ceil(metrics.height + 10.f * scale)) : MulDiv(29, dpi, 96));
        if (!wrapped) text->SetMaxWidth(static_cast<float>(w));
        text->SetMaxHeight(static_cast<float>(h));
        if (!layer.resize({w, h})) return false;
        auto* target = gfx.bind(layer.dc, RECT{0, 0, w, h});
        Canvas cv(target);
        if (!cv.brush) return false;
        const bool high = contrastTheme();
        const auto foreground = high ? tint(GetSysColor(COLOR_WINDOWTEXT)) :
            state == State::Lost || state == State::Demo ? ink(0xffcf86) : ink(0xf4f7fa);
        const float r = 7.f * scale;
        const auto badge = D2D1::RoundedRect(D2D1::RectF(scale, scale, w - scale, h - scale), r, r);
        target->BeginDraw();
        target->SetTransform(D2D1::Matrix3x2F::Identity());
        target->Clear(ink(0, 0));
        cv.brush->SetColor(high ? tint(GetSysColor(COLOR_WINDOW)) : ink(0x101214, .94f));
        target->FillRoundedRectangle(badge, cv.brush.Get());
        cv.brush->SetColor(high ? foreground : ink(0x899795, .70f));
        target->DrawRoundedRectangle(badge, cv.brush.Get(), scale);
        cv.brush->SetColor(foreground);
        target->DrawTextLayout({wrapped ? padding : 0.f, 0}, text.Get(), cv.brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        if (FAILED(target->EndDraw())) {
            gfx.dc.Reset();
            return false;
        }
        SetWindowTextW(layer.hwnd, (L"TruongRadar  \u00b7  Status  \u00b7  " + label).c_str());
        return layer.submit({screen.left + margin, screen.top + margin});
    }
};
bool sameOptions(const Options& a, const Options& b) {
    return a.style == b.style && a.radius == b.radius && a.thickness == b.thickness &&
        a.opacity == b.opacity && a.x == b.x && a.y == b.y && a.color == b.color &&
        a.contrast == b.contrast && a.reduced == b.reduced && a.emphasis == b.emphasis;
}

// A pair of small panels can use the same native bitmap. The overlay
// keeps its configured resolution. Large circles are filtered at 2x in
// both axes. Edge bars are drawn at panel DPI to keep the arrows legible.
struct Tile {
    Layer guides, bitmap;
    BITMAPINFO info{};
    unsigned long long generation{};
    Layout box{};
    Options options{};
    float dpiScale{};
    float sourceScale{},sourceWeight{};
    bool filtered{};
    bool events{};
    std::vector<CueRun> activeRows;
    ~Tile() { bitmap.release(); guides.release(); }

    bool init(int side,Layout layout,const Options& opts,const Layout& from,bool reduce) {
        options=opts;
        box=layout;
        filtered=reduce;
        sourceScale=from.scale;
        sourceWeight=from.weight;
        auto& h=info.bmiHeader;
        h.biSize=sizeof(h);
        h.biWidth=side; h.biHeight=-side;
        h.biPlanes=1; h.biBitCount=32; h.biCompression=BI_RGB;
        if (!bitmap.resize({side,side}) || !guides.resize({side,side})) return false;
        if (!drawDC(guides.dc,{0,0,side,side},box,{},opts,View::Preview)) return false;
        GdiFlush();
        std::copy_n(guides.bits,size_t(side)*side,bitmap.bits);
        if (opts.style!=1) activeRows=circleRuns(side,from,reduce ? 2 : 1,events);
        return true;
    }

    bool render(const Layer& source,const Frame& frame,bool reduce,unsigned long long tick) {
        if (generation==tick) return true;
        const auto side=guides.size.cx;
        const int n=side*side;
        if (options.style==1) {
            std::copy_n(guides.bits,n,bitmap.bits);
            OverlayCanvas cv{bitmap.bits,side,side,{},bitmap.arcs,options.emphasis!=0,frame.channels==2};
            paintCues(cv,box,frame,options);
        } else if (reduce) {
            for (const auto row:activeRows)
                halfOver(bitmap.bits+row.start,guides.bits+row.start,
                         source.bits+row.input,row.count*2,2*side);
        } else {
            CueImage stamp{};
            stamp.pixels=source.bits;
            stamp.width=n; stamp.height=1;
            for (const auto row:activeRows) {
                stamp.composite(bitmap.bits+row.start,guides.bits+row.start,row.start,0,row.count);
            }
        }
        generation=tick;
        return true;
    }
};

struct Projection {
    std::shared_ptr<Tile> image;
    HWND child{};
    int x{},y{};
    unsigned long long tick{};
    bool blocked{}, useBlit{};
    void reset() {
        if (child) DestroyWindow(child);
        *this={};
    }
    bool draw(HDC dc) {
        const int size=image->guides.size.cx;
        if (SetDIBitsToDevice(dc,x,y,size,size,0,0,0,size,image->bitmap.bits,
                              &image->info,DIB_RGB_COLORS)) return true;
        // A completely clipped destination can report zero scan lines.
        // Retry the latest frame on uncover, including a held direction.
        const RECT destination{x,y,x+size,y+size};
        if (RectVisible(dc,&destination)) return false;
        tick=0;
        return true;
    }
    bool update(HWND window,const std::shared_ptr<Tile>& next,Point center,bool repaint) {
        const auto side=next->guides.size.cx;
        const int left=int(std::lround(center.x-.5f*side)),top=int(std::lround(center.y-.5f*side));
        repaint |= next!=image || left!=x || top!=y;
        if (!repaint && tick==next->generation) return true;
        image=next;
        tick=image->generation;
        x=left; y=top;
        // Submit the same DIB directly to the two clients. Disabled
        // children leave all input with the panel. Always give Windows
        // the exact bitmap size. Move the child only when needed.
        if (!useBlit) {
            if (!child)
                child=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_LAYERED,L"STATIC",nullptr,
                    WS_CHILD|WS_DISABLED,x,y,side,side,window,nullptr,GetModuleHandleW(nullptr),nullptr);
            POINT dest{x,y}, origin{};
            if (child && UpdateLayeredWindow(child,nullptr,repaint?&dest:nullptr,&image->bitmap.size,
                                             image->bitmap.dc,&origin,0,nullptr,ULW_OPAQUE)) {
                if (repaint) {
                    ShowWindow(child,SW_SHOWNOACTIVATE);
                    InvalidateRect(window,nullptr,FALSE);
                }
                return true;
            }
            if (child) DestroyWindow(child);
            child=nullptr;
            useBlit=true;
            repaint=true;
        }
        if (repaint) {
            InvalidateRect(window,nullptr,FALSE);
            return true;
        }
        const auto dc=GetDC(window);
        if (!dc) return false;
        const bool ok=draw(dc);
        ReleaseDC(window,dc);
        return ok;
    }
};

// Keep the shared image alive through panel paints, even if focus changes
// and the overlay closes before the next controller update.
struct PanelImage {
    // Two panels can have different DPI or sizes. Keep one tile per
    // layout and share the same pixels whenever both layouts match.
    std::shared_ptr<Tile> image,other;
    void reset() { image.reset(); other.reset(); }

    bool prepare(const Layer& source,const Layout& from,const Layout& to,const Frame& frame,
                 const Options& o,unsigned long long current,bool caption) {
        const float span=std::min(to.w,to.h-(caption?46.f*to.scale:0.f));
        const bool edge=o.style==1;
        const auto [w,h]=source.size;
        const bool reduce=!edge && to.radius<.8f*from.radius;
        const float factor=reduce?.5f:1.f;
        const float radius=factor*from.radius;
        const int side=edge ? int(std::lround(350.f*to.scale)) : reduce ? w/2 : w;
        if (side<1 || side>span || side>1024) return false;
        if (edge) {
            if (span>1.28f*side) return false;
        } else if (w!=h || (reduce && (w&1)) || radius>to.radius*1.08f ||
                   radius<to.radius*.83f || factor*from.scale<.48f*to.scale) return false;

        const auto fits=[&](const std::shared_ptr<Tile>& t) {
            return t && t->guides.size.cx==side && sameOptions(t->options,o) &&
                   t->dpiScale==to.scale && (edge || (t->box.radius==radius && t->events==frame.events &&
                   t->filtered==reduce && t->sourceScale==from.scale && t->sourceWeight==from.weight));
        };
        if (!fits(image) && fits(other)) image.swap(other);
        if (!fits(image)) {
            Layout tile=to;
            tile.w=tile.h=float(side);
            tile.center={side*.5f,side*.5f};
            if (edge) tile=layout(tile.w,tile.h,View::Preview,96.f*to.scale,o);
            else tile.radius=radius;
            try {
                auto next=std::make_shared<Tile>();
                next->dpiScale=to.scale;
                next->events=frame.events;
                if (!next->init(side,tile,o,from,reduce)) return false;
                other=std::move(image);
                image=std::move(next);
            } catch (const std::bad_alloc&) { return false; }
        }
        return image->render(source,frame,reduce,current);
    }
};
} // namespace

struct Visual::Impl {
    HWND owner{}, window{};
    std::array<Layer, 5> surfaces{};
    Notice notice;
    int coverage{};
    ComPtr<ID2D1HwndRenderTarget> target;
    ComPtr<ID2D1Bitmap> backdrop;
    bool cacheAttempted{};
    // Small panels without hardware acceleration can draw their moving cues
    // directly into an opaque bitmap using the layered overlay rasterizer.
    Layer guides, panel;
    struct GlyphPixel { unsigned index; DWORD value; };
    struct RestoreRun { LONG start,end,y; };
    std::vector<RestoreRun> restoreRuns;
    std::vector<GlyphPixel> glyphs;
    std::wstring caption;
    static constexpr size_t panelPixelLimit=1048576;
    bool softwarePanel{}, fallbackTarget{};
    RECT cueBounds{};
    bool useBlit{};
    bool panelPresented{};
    unsigned slowDraws{};
    RECT screen{}, normal{};
    UINT savedDpi{};
    bool companion{}, preview{}, retry{}, refreshPending{}, panelDeferred{};
    bool menuOpen{}, moving{};
    Options opts;
    Frame frame;
    Layout cachedBox{};
    Projection live;
    PanelImage fitted;
    unsigned long long generation{};

    // Size, DPI, color theme and style are stable across audio updates.
    // Windows notifies the view of each change independently of the audio.
    Layout currentLayout(HWND hwnd, LONG w, LONG h, View view) {
        if (cachedBox.w!=w || cachedBox.h!=h)
            cachedBox=layout(static_cast<float>(w),static_cast<float>(h),view,
                             static_cast<float>(GetDpiForWindow(hwnd)),opts);
        return cachedBox;
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        const bool palette = msg == WM_SETTINGCHANGE || msg == WM_SYSCOLORCHANGE ||
            msg == WM_THEMECHANGED;
        if (!self->companion && !self->preview) {
            if (msg==WM_WINDOWPOSCHANGED) {
                for (auto& s:self->surfaces) if (s.hwnd==hwnd) s.placed=false;
                if (hwnd==self->notice.layer.hwnd) self->notice.layer.placed=false;
            }
            if (msg == WM_PRINTCLIENT && wp) {
                for (const auto& surface : self->surfaces) {
                    if (surface.hwnd == hwnd && surface.dc) {
                        BitBlt(reinterpret_cast<HDC>(wp), 0, 0, surface.size.cx, surface.size.cy,
                               surface.dc, 0, 0, SRCCOPY);
                        break;
                    }
                }
                return 0;
            }
            // A layered window is never repainted by WM_PAINT. Refresh even
            // when the stream is silent or a stationary DEMO marker is all
            // that's visible. Defer until the DPI/position change completes.
            if (hwnd == self->window && (palette || msg == WM_DPICHANGED)) {
                if (!self->refreshPending)
                    self->refreshPending = PostMessageW(hwnd, refreshDisplay, 0, 0) != 0;
                return 0;
            }
            if (hwnd == self->window && msg == refreshDisplay) {
                self->refreshPending = false;
                self->drawOverlay(true);
                self->refreshNotice();
                return 0;
            }
            if (msg == WM_DISPLAYCHANGE && !self->window && hwnd == self->notice.layer.hwnd) {
                self->notice.reset();
                return 0;
            }
            if (msg == WM_TIMER && wp == Notice::timer && hwnd == self->notice.layer.hwnd) {
                // A queued timer from an earlier label must not dismiss its successor.
                if (self->notice.deadline && GetTickCount64() + 16 >= self->notice.deadline) {
                    self->notice.cancel();
                    if (self->window) self->refreshNotice();
                    else self->notice.reset();
                }
                return 0;
            }
            if (msg == WM_NCHITTEST) return HTTRANSPARENT;
            if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            if (msg == WM_CLOSE) return 0;
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        if (palette || (self->preview && msg==WM_DPICHANGED_AFTERPARENT)) {
            self->discardBackdrop();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        switch (msg) {
        case WM_PRINT:
            // Printing the parent already includes the complete bitmap.
            // Do not let the internal STATIC paint over that copy.
            if (self->panel.hwnd || self->live.child) lp&=~LPARAM(PRF_CHILDREN);
            break;
        case WM_PRINTCLIENT:
            // A caller-supplied DC cannot be the window's swap chain.
            if (wp) self->paintPanel(hwnd,reinterpret_cast<HDC>(wp),true);
            return 0;
        case WM_ENTERMENULOOP: case WM_EXITMENULOOP:
        case WM_ENTERSIZEMOVE: case WM_EXITSIZEMOVE:
            if (self->companion && self->owner) {
                if (msg==WM_ENTERMENULOOP || msg==WM_EXITMENULOOP)
                    self->menuOpen=msg==WM_ENTERMENULOOP;
                else self->moving=msg==WM_ENTERSIZEMOVE;
                // The OS is about to run a nested loop for this top-level
                // window. Keep the controller's audio pump alive during it.
                SendMessageW(self->owner,Visual::modalMessage,self->menuOpen||self->moving,0);
            }
            break;
        case WM_CLOSE:
            if (self->preview) return 0;
            ShowWindow(hwnd, SW_HIDE);
            if (self->owner) PostMessageW(self->owner, WM_APP + 7, 0, 0);
            return 0;
        case WM_GETMINMAXINFO: {
            if (self->preview) break;
            const auto minimum = MulDiv(210, GetDpiForWindow(hwnd), 96);
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {minimum, minimum};
            return 0;
        }
        case WM_DPICHANGED: {
            self->discardBackdrop();
            if (self->preview) break;
            const auto& r = *reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_WINDOWPOSCHANGED:
            if (!self->preview && !IsIconic(hwnd) && !IsZoomed(hwnd)) {
                GetWindowRect(hwnd, &self->normal);
                self->savedDpi = GetDpiForWindow(hwnd);
            }
            break;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                self->discardBackdrop();
                const auto size=D2D1::SizeU(LOWORD(lp), HIWORD(lp));
                // A large software-rendered panel may now fit the DIB cache.
                const bool retrySmall=self->fallbackTarget &&
                    static_cast<size_t>(size.width)*size.height<=panelPixelLimit;
                if (self->target && (retrySmall || FAILED(self->target->Resize(size))))
                    self->target.Reset();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            if (dc && !IsIconic(hwnd)) self->paintPanel(hwnd, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void discardBackdrop() {
        live.reset();
        cachedBox={};
        backdrop.Reset();
        cacheAttempted=false;
        guides.release();
        panel.reset();
        useBlit=false;
        glyphs.clear();
        caption.clear();
        cueBounds={};
        panelPresented=false;
        softwarePanel=false;
        slowDraws=0;
    }

    // The software panel owns a full, opaque bitmap. Transfer that image in
    // one submission to a child confined to the panel client area. Keeping
    // the frame and captions on the parent preserves its normal controls.
    bool presentBitmap() {
        if (useBlit) return false;
        if (!panel.hwnd) {
            panel.hwnd=CreateWindowExW(WS_EX_TRANSPARENT|WS_EX_LAYERED|WS_EX_NOACTIVATE,
                L"STATIC",L"",WS_CHILD,0,0,panel.size.cx,panel.size.cy,window,nullptr,
                GetModuleHandleW(nullptr),nullptr);
        }
        POINT source{};
        if (!panel.hwnd || !UpdateLayeredWindow(panel.hwnd,nullptr,nullptr,&panel.size,
                                                panel.dc,&source,0,nullptr,ULW_OPAQUE)) {
            if (panel.hwnd) DestroyWindow(panel.hwnd);
            panel.hwnd=nullptr;
            useBlit=true;
            // A WM_PAINT DC may be clipped to only a small exposure. A
            // full paint is needed once the opaque child is gone.
            InvalidateRect(window,nullptr,FALSE);
            return false;
        }
        if (!(GetWindowLongPtrW(panel.hwnd,GWL_STYLE)&WS_VISIBLE))
            ShowWindow(panel.hwnd,SW_SHOWNOACTIVATE);
        return true;
    }

    bool paintSoftwarePanel(HDC dc, const RECT& r, const Layout& box, View view,
                            bool cuesOnly=false, bool printing=false) try {
        const SIZE size{r.right, r.bottom};
        const auto count=static_cast<size_t>(size.cx)*size.cy;
        // Two top-down bitmaps, 8 MiB combined at the upper bound.
        if (count>panelPixelLimit) return false;
        if (!guides.dc || guides.size.cx!=size.cx || guides.size.cy!=size.cy) {
            if (!guides.resize(size) || !panel.resize(size)) return false;
            // Use the actual panel's layout for the guides, omitting the
            // caption. Its glyphs are composited above the cues below.
            if (!drawDC(guides.dc,r,box,{},opts,View::Preview)) return false;
            GdiFlush();
            caption.clear();
            glyphs.clear();
            cueBounds={};
        }
        if (view==View::Companion) {
            const auto label=panelLabel(frame);
            if (label!=caption) {
                if (!drawDC(panel.dc,r,box,frame,opts,view,true)) return false;
                GdiFlush();
                glyphs.clear();
                for (unsigned i=0; i<count; ++i) {
                    if (panel.bits[i]>>24) glyphs.push_back({i,panel.bits[i]});
                }
                caption=label;
                cueBounds={}; // drawing the caption used the entire working DIB
            }
        }
        // A full image stays available for exposures and WM_PRINTCLIENT.
        // Precompute scanlines for every pixel a moving cue can reach:
        // outer arcs and arrows (or edge strips), plus the inner halo.
        const bool match=cueImage.matches(box,frame,opts);
        const bool shared=match && opts.style!=1;
        const bool full=IsRectEmpty(&cueBounds);
        if (full) {
            std::copy_n(guides.bits,count,panel.bits);
            const bool edges=opts.style==1;
            const float scale=std::max(1.f,box.scale);
            const float reach=box.radius+box.weight+7.f*scale;
            const RECT bounds{
                LONG(std::floor(box.center.x-reach)),LONG(std::floor(box.center.y-reach)),
                LONG(std::ceil(box.center.x+reach)),LONG(std::ceil(box.center.y+reach))};
            if (edges) cueBounds=r;
            else IntersectRect(&cueBounds,&r,&bounds);
            restoreRuns.clear();
            const float stroke=std::max(.58f*box.weight,1.5f*scale);
            const float halo=stroke+6.f*scale+1.f;
            const float arrow=stroke+(frame.events ? 20.f : 5.f)*scale+1.f;
            const LONG band=edges ? LONG(std::ceil(box.inset+arrow)) : 0;
            const auto append=[&](LONG y, LONG left, LONG right) {
                left=std::max(0L,left);
                right=std::min(size.cx,right);
                if (right<=left) return;
                const auto start=y*size.cx+left, end=y*size.cx+right;
                if (!restoreRuns.empty() && restoreRuns.back().end>=start &&
                    (edges || restoreRuns.back().y==y))
                    restoreRuns.back().end=std::max(end,restoreRuns.back().end);
                else restoreRuns.push_back({start,end,y});
            };
            const float cx=box.center.x-.5f, cy=box.center.y-.5f;
            for (LONG y=cueBounds.top;y<cueBounds.bottom;++y) {
                if (y<band || y>=size.cy-band) {
                    append(y,0,size.cx);
                    continue;
                }
                const float dy=cy-y;
                const auto half=[&](float radius) {
                    return std::sqrt(std::max(0.f,radius*radius-dy*dy));
                };
                const float farHalo=half(.60f*box.radius+halo);
                const float outside=half(box.radius+stroke+6.f*scale+1.f);
                const float inside=half(std::max(0.f,box.radius-arrow));
                // On a tiny panel the arrows can extend inside the halo.
                // Emit intervals in increasing order even when they overlap.
                const float inner=half(std::max(0.f,.42f*box.radius-halo));
                const float nearHalo=edges ? inner : std::min(inner,inside);
                if (edges) append(y,0,band);
                else if (outside>0) append(y,LONG(std::floor(cx-outside)),LONG(std::ceil(cx-inside))+1);
                if (farHalo>0) {
                    append(y,LONG(std::floor(cx-farHalo)),LONG(std::ceil(cx-nearHalo))+1);
                    append(y,LONG(std::floor(cx+nearHalo)),LONG(std::ceil(cx+farHalo))+1);
                }
                if (edges) append(y,size.cx-band,size.cx);
                else if (outside>0) append(y,LONG(std::floor(cx+inside)),LONG(std::ceil(cx+outside))+1);
            }
        } else if (!shared) {
            for (const auto& run:restoreRuns)
                std::copy_n(guides.bits+run.start,run.end-run.start,panel.bits+run.start);
            // Caption strokes can straddle any part of the dirty area.
            for (const auto pixel:glyphs) panel.bits[pixel.index]=guides.bits[pixel.index];
        }
        OverlayCanvas cv{panel.bits,static_cast<int>(size.cx),static_cast<int>(size.cy),{},
                         panel.arcs,opts.emphasis!=0,frame.channels==2};
        cv.sharedHalo=match && opts.style==1;
        if (shared) {
            const int x=int(cueImage.center.x-box.center.x);
            const int y=int(cueImage.center.y-box.center.y);
            for (const auto pixel:glyphs) panel.bits[pixel.index]=guides.bits[pixel.index];
            for (const auto& run:restoreRuns)
                cueImage.composite(panel.bits+run.start,guides.bits+run.start,
                                   run.start-run.y*size.cx+x,run.y+y,run.end-run.start);
        } else paintCues(cv,box,frame,opts);
        for (const auto pixel:glyphs)
            cv.span(panel.bits+pixel.index,1,pixel.value);
        const bool alreadyBlitting=useBlit;
        if (!printing && presentBitmap()) return true;
        const RECT& area=cuesOnly && !full && alreadyBlitting ? cueBounds : r;
        const bool copied=BitBlt(dc,area.left,area.top,area.right-area.left,area.bottom-area.top,
                                 panel.dc,area.left,area.top,SRCCOPY)!=FALSE;
        GdiFlush(); // finish queued reads before the next CPU write to this DIB
        return copied;
    } catch (const std::bad_alloc&) {
        // A partial glyph or scanline list is unusable. Both callers
        // discard the cached panel and use the Direct2D fallback.
        return false;
    }

    // Once the bitmap has been shown, submit the next cue directly from
    // this tick. Exposures, resizing, palette and caption changes still
    // go through WM_PAINT, which always has the full panel to draw from.
    bool submitCues() {
        if (!softwarePanel || !panelPresented || IsRectEmpty(&cueBounds) ||
            (companion && caption!=panelLabel(frame))) return false;
        const auto dc=GetDC(window);
        if (!dc) return false;
#if !defined(TRUONGRADAR_BENCHMARK) || defined(TRUONGRADAR_SCHEDULER)
        RECT clip{};
        if (GetClipBox(dc,&clip)==NULLREGION) {
            ReleaseDC(window,dc);
            panelDeferred=true;
            return true;
        }
#endif
        const RECT r{0,0,panel.size.cx,panel.size.cy};
        const bool drawn=paintSoftwarePanel(dc,r,cachedBox,preview?View::Preview:View::Companion,true);
        ReleaseDC(window,dc);
        if (!drawn) discardBackdrop();
        return drawn;
    }

    // Grid, guides and tick marks only depend on layout. Drawing them once
    // removes up to 100+ line submissions on every animated frame.
    void prepareBackdrop(const Layout& box) {
        if (cacheAttempted) return;
        cacheAttempted=true;
        if (box.w*box.h>4194304.f) return; // bound the optional cache to 16 MiB
        ComPtr<ID2D1BitmapRenderTarget> buffer;
        if (FAILED(target->CreateCompatibleRenderTarget(&buffer))) return;
        Canvas cv(buffer.Get());
        if (!cv.brush) return;
        buffer->BeginDraw();
        buffer->Clear(box.highContrast?tint(GetSysColor(COLOR_WINDOW)):ink(0x101214));
        reference(cv,box,opts.style);
        if (SUCCEEDED(buffer->EndDraw())) buffer->GetBitmap(&backdrop);
    }

    void paintPanel(HWND hwnd, HDC dc, bool printing=false) {
        RECT r{};
        if (!GetClientRect(hwnd, &r) || IsRectEmpty(&r)) return;
        const auto view=preview?View::Preview:View::Companion;
        auto box = currentLayout(hwnd,r.right,r.bottom,view);
        if (live.image) {
            const int mid=live.image->guides.size.cx/2;
            box.center={float(live.x+mid),float(live.y+mid)};
            Frame background{};
            background.status=panelLabel(frame);
            if (drawDC(dc,r,box,background,opts,view,false,true) && live.draw(dc)) return;
            discardBackdrop();
            live.blocked=true;
            InvalidateRect(hwnd,nullptr,FALSE);
        }
        if (printing) {
            // Printing can change the cached caption without changing any
            // window pixels. Only a normal paint enables partial invalidation.
            panelPresented=false;
            if (!paintSoftwarePanel(dc,r,box,view,false,true)) {
                discardBackdrop();
                InvalidateRect(hwnd,nullptr,FALSE);
                drawDC(dc,r,box,frame,opts,view);
            }
            return;
        }
        // Some drivers accept an accelerated target but spend more CPU on
        // these small panels than the direct bitmap path. Only switch after
        // repeated slow submissions. Leave large targets to Direct2D.
        if (target && slowDraws>=12) {
            target.Reset();
            backdrop.Reset();
            softwarePanel=true;
        }
        if (!target && !softwarePanel && graphics().factory) {
            fallbackTarget=false;
            auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_HARDWARE);
            props.dpiX = props.dpiY = 96;
            // The app controls the update rate. Avoid waiting for this
            // monitor's refresh while the overlay is on another display.
            const auto windowProps = D2D1::HwndRenderTargetProperties(
                hwnd, D2D1::SizeU(r.right, r.bottom), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
#ifdef TRUONGRADAR_BENCHMARK
            softwarePanel=GetEnvironmentVariableW(L"TRUONGRADAR_BENCHMARK_BITMAP",nullptr,0)>0;
#endif
            if (!softwarePanel)
                softwarePanel=FAILED(graphics().factory->CreateHwndRenderTarget(props,windowProps,&target));
        }
        if (softwarePanel) {
#if !defined(TRUONGRADAR_BENCHMARK) || defined(TRUONGRADAR_SCHEDULER)
            RECT clip{};
            if (GetClipBox(dc,&clip)==NULLREGION) return;
#endif
            if (paintSoftwarePanel(dc,r,box,view)) {
                panelDeferred=false;
                panelPresented=true;
                return;
            }
            // Keep the previous Direct2D fallback for very large panels or
            // a failed bitmap allocation. Retry hardware after a reset.
            discardBackdrop();
            const auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(),96.f,96.f);
            const auto windowProps=D2D1::HwndRenderTargetProperties(
                hwnd,D2D1::SizeU(r.right,r.bottom),D2D1_PRESENT_OPTIONS_IMMEDIATELY);
            fallbackTarget=SUCCEEDED(graphics().factory->CreateHwndRenderTarget(props,windowProps,&target));
        }
        Canvas cv(target.Get());
        if (cv.brush) {
            prepareBackdrop(box);
            const auto start=std::chrono::steady_clock::now();
            target->BeginDraw();
            scene(cv, box, frame, opts, view, backdrop.Get());
            if (SUCCEEDED(target->EndDraw())) {
                // Consume the result for this presentation. A subsequent
                // CheckWindowState then reports current occlusion.
                const auto state=target->CheckWindowState();
                bool eligible=!fallbackTarget && box.w*box.h<=320000.f;
#ifdef TRUONGRADAR_BENCHMARK
                (void)state;
                static const bool fixed=GetEnvironmentVariableW(L"TRUONGRADAR_BENCHMARK_FIXED",nullptr,0)>0;
                eligible=eligible && !fixed;
#else
                eligible=eligible && !(state & D2D1_WINDOW_STATE_OCCLUDED);
#endif
                if (eligible) {
                    const auto duration=std::chrono::steady_clock::now()-start;
                    // Budget for two live panels and an overlay. Keep
                    // accelerated drawing when the driver submits quickly.
                    constexpr auto limit=std::chrono::microseconds(170);
                    if (duration>limit) ++slowDraws;
                    else if (slowDraws) --slowDraws;
                }
                panelDeferred = false;
                return;
            }
            discardBackdrop();
            target.Reset();
        }
        if (!drawDC(dc, r, box, frame, opts, view))
            FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }

    HWND create() {
        static const bool ready = [] {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof wc;
            wc.lpfnWndProc = dispatch;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = className;
            return RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
        }();
        if (!ready) return nullptr;
        if (preview) {
            return CreateWindowExW(0,className,L"Sound preview",WS_CHILD|WS_VISIBLE,
                screen.left,screen.top,screen.right-screen.left,screen.bottom-screen.top,
                owner,nullptr,GetModuleHandleW(nullptr),this);
        }
        // These are independent top-level windows. Minimizing the control panel
        // must not minimize the display or activate it over the game.
#ifdef TRUONGRADAR_BENCHMARK
        constexpr DWORD companionFlags=WS_EX_TOOLWINDOW;
#else
        constexpr DWORD companionFlags=WS_EX_APPWINDOW;
#endif
        return CreateWindowExW(companion ? companionFlags : overlayFlags,
            className, companion ? L"TruongRadar  \u00b7  Companion" : L"TruongRadar  \u00b7  Overlay",
            companion ? WS_OVERLAPPEDWINDOW : WS_POPUP, screen.left + 1, screen.top + 1,
            1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    }

    void refreshNotice() {
        const std::wstring text = notice.message.empty() ? notice.marker() : notice.message;
        if (text.empty()) {
            if (notice.layer.hwnd) ShowWindow(notice.layer.hwnd, SW_HIDE);
            return;
        }
        auto& handle = notice.layer.hwnd;
        if (!handle) handle = create();
        if (!handle || !notice.draw(screen, text)) {
            notice.layer.reset();
            notice.cancel();
            return;
        }
        if (!notice.message.empty() && !notice.deadline) {
            notice.deadline = GetTickCount64() + Notice::duration;
            if (!SetTimer(handle, Notice::timer, Notice::duration, nullptr)) {
                notice.cancel();
                refreshNotice();
            }
        }
    }

    void updateNotice(const Frame& next, bool indicator) {
        using State = Notice::State;
        const bool demo = next.status == L"Visual demo" || next.status == L"Silent preview";
        const bool dropped = next.failed || (!next.running && next.status != L"Paused" &&
            (notice.state == State::Live || notice.state == State::Lost ||
             next.status.starts_with(L"Reconnecting")));
        const auto state = dropped ? State::Lost : demo ? State::Demo :
            next.running ? State::Live : State::Idle;
        const bool quiet = state == State::Live && next.status == L"Waiting for sound";
        // Use the same channel validation and explicit coverage selection as
        // the analyzer. Equal stereo samples are never a mode change.
        const int mode = state != State::Live ? -1 : coverage == 2 || !mappable(next) ? 2 :
            coverage == 1 && next.channels > 2 ? 1 : 0;
        const DWORD map = mode == 1 ? next.mask : 0;
        const bool transition = state != notice.state || mode != notice.mode || map != notice.speakerMask;
        const bool markerChanged = indicator != notice.indicator || (indicator && quiet != notice.quiet);
        const bool restored = state == State::Live && notice.state == State::Lost;
        notice.state = state;
        notice.mode = mode;
        notice.speakerMask = map;
        notice.indicator = indicator;
        notice.quiet = quiet;
        if (!transition) {
            // Silence and resumed activity may update a persistent marker,
            // but neither starts a notice nor prolongs a running timer.
            if (markerChanged && notice.message.empty()) refreshNotice();
            return;
        }
        notice.cancel();
        if (state == State::Lost) notice.message = L"Capture lost";
        if (state == State::Live) {
            notice.message = restored ? L"Restored  \u00b7  " : L"Radar  \u00b7  ";
            if (mode == 0) notice.message += L"Left and right";
            if (mode == 1) notice.message += L"Speaker map  \u00b7  " +
                std::to_wstring(next.channels) + L" channels";
            if (mode == 2) notice.message += L"Activity only";
        }
        refreshNotice();
    }

    void drawOverlay(bool force, unsigned changed = 0x1ffu) {
        ++generation;
        const LONG w = screen.right - screen.left, h = screen.bottom - screen.top;
        if (force) cachedBox={};
        const auto box=currentLayout(window,w,h,View::Overlay);
        const auto square = [&](float radius) {
            const float size = radius + box.weight + 7 * box.scale;
            return RECT{std::max(0L, static_cast<LONG>(std::floor(box.center.x - size))),
                        std::max(0L, static_cast<LONG>(std::floor(box.center.y - size))),
                        std::min(w, static_cast<LONG>(std::ceil(box.center.x + size))),
                        std::min(h, static_cast<LONG>(std::ceil(box.center.y + size)))};
        };
        const LONG pad = edgeBand(box, frame.events);
        const bool edges = opts.style == 1 && pad > 0;
        const std::array<RECT, 5> regions{{
            edges ? RECT{0, 0, w, pad} : square(box.radius),
            {0, h - pad, w, h}, {0, pad, pad, h - pad}, {w - pad, pad, w, h - pad},
            square(box.radius * .6f)
        }};
        // Only the two adjacent strips share a corner cue. A change in one
        // side's level should not redraw or upload unrelated strips.
        constexpr auto group = [](int a, int b, int c) {
            return (1u << a) | (1u << b) | (1u << c);
        };
        constexpr std::array<unsigned, 5> groups{
            group(0, 1, 2), group(4, 5, 6), group(0, 6, 7), group(2, 3, 4), 1u << 8
        };
        unsigned lit = 0;
        if (frame.running && !frame.failed) {
            for (unsigned i = 0; i < 9; ++i)
                if (unit(frame.level[i]) > threshold) lit |= 1u << i;
        }
        GdiFlush(); // Finish any queued GDI reads before writing the DIBs directly.
        retry = false;
        for (size_t i = 0; i < surfaces.size(); ++i) {
            auto& s = surfaces[i];
            if (!edges && i != 0) {
                if (s.hwnd) s.reset();
                continue;
            }
            const unsigned mask = edges ? groups[i] : 0x1ffu;
            if (!force && !(mask & changed)) continue;
            const bool needed = (mask & lit) != 0;
            // Clear a spent strip once. Keep its transparent, click-through
            // window ready for the next onset without hiding and reshowing
            // the surface on every short transient.
            if (i && !needed && (force || !s.lit)) {
                if (force && s.hwnd) ShowWindow(s.hwnd,SW_HIDE);
                s.lit=false;
                continue;
            }
            if (!force && !s.lit && !needed) continue;
            if (!s.hwnd) s.hwnd = create();
            s.lit = needed;
            if (!s.hwnd || !s.present(screen, regions[i], box, frame, opts, mask)) {
                if (s.hwnd) ShowWindow(s.hwnd, SW_HIDE);
                retry = true;
            }
        }
    }

    void close() {
        fitted.reset();
        notice.reset();
        if (owner && (menuOpen || moving)) SendMessageW(owner,Visual::modalMessage,FALSE,0);
        menuOpen=moving=false;
        if ((companion || preview) && window) {
            if (companion) remember(normal, savedDpi);
            discardBackdrop();
            target.Reset();
            DestroyWindow(window);
        }
        preview=companion=false;
        cachedBox={};
        for (auto& s : surfaces) s.reset();
        owner = window = nullptr;
        normal = screen = {};
        savedDpi = 0;
        coverage = 0;
        frame = {};
        retry = refreshPending = panelDeferred = false;
    }
};

Visual::Visual() : impl_(std::make_unique<Impl>()) {}
Visual::~Visual() { hide(); }
HWND Visual::handle() const { return impl_->window; }
bool Visual::visible() const { return handle() && IsWindowVisible(handle()); }
#ifdef TRUONGRADAR_BENCHMARK
bool Visual::usesBitmapPanel() const { return impl_->softwarePanel && impl_->panel.bits; }
bool Visual::composed() const { return impl_->live.image!=nullptr; }
#endif
void Visual::hide() { impl_->close(); }

void Visual::captureLost() {
    auto& v = *impl_;
    if (v.companion || v.preview || !visible()) {
        hide();
        return;
    }
    // Leave just the existing overlay's one-shot notice. No source, cue
    // windows, controller timer, or indicator survives a terminal failure.
    for (auto& s : v.surfaces) s.reset();
    v.window = nullptr;
    v.frame = {};
    v.notice.cancel();
    v.notice.indicator = false;
    v.notice.state = Notice::State::Lost;
    v.notice.message = L"Capture lost";
    v.refreshNotice();
}

void Visual::show(HWND owner, RECT screenBounds, bool companion, const Options& opts) {
    auto& v = *impl_;
    if (IsRectEmpty(&screenBounds)) {
        hide();
        return;
    }
    if (v.window && !v.preview && v.companion == companion && EqualRect(&v.screen, &screenBounds)) {
        v.owner = owner;
        if (!IsWindowVisible(v.window)) ShowWindow(v.window, SW_SHOWNOACTIVATE);
        update(v.frame, opts, v.coverage);
        return;
    }
    hide();
    v.owner = owner;
    v.screen = screenBounds;
    v.companion = companion;
    v.opts = opts;
    v.window = v.create();
    if (!v.window) return;
    if (companion) {
        auto r = restore(v.screen, GetDpiForWindow(v.window), opts.style == 2);
#ifdef TRUONGRADAR_BENCHMARK
        // Use one panel size for every case, independent of previous layout.
        r={v.screen.left,0,v.screen.left+480,480};
#endif
        const BOOL dark = !contrastTheme();
        DwmSetWindowAttribute(v.window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        if (owner) {
            const auto icon = SendMessageW(owner, WM_GETICON, ICON_SMALL, 0);
            if (icon) SendMessageW(v.window, WM_SETICON, ICON_SMALL, icon);
        }
        SetWindowPos(v.window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
    } else {
        v.surfaces[0].hwnd = v.window;
        v.drawOverlay(true);
        if (v.retry) hide();
    }
}

void Visual::showPreview(HWND owner, RECT bounds, const Options& opts) {
    auto& v=*impl_;
    if (!owner || IsRectEmpty(&bounds)) { hide(); return; }
    if (!v.window || !v.preview || v.owner!=owner) {
        hide();
        v.owner=owner;
        v.preview=true;
        v.screen=bounds;
        v.opts=opts;
        v.window=v.create();
    } else if (!EqualRect(&v.screen,&bounds)) {
        v.screen=bounds;
        SetWindowPos(v.window,nullptr,bounds.left,bounds.top,bounds.right-bounds.left,
                     bounds.bottom-bounds.top,SWP_NOACTIVATE|SWP_NOZORDER);
    }
}

void Visual::update(const Frame& frame, const Options& opts, int coverage, const Visual* overlay) {
    auto& v = *impl_;
    if (!v.window) return;
    v.coverage = coverage;
    if (!v.companion && !v.preview) {
        if (frame.failed) {
            captureLost();
            return;
        }
        v.updateNotice(frame, opts.indicator);
    }
    const bool redraw = v.retry || frame.events != v.frame.events || !sameOptions(opts, v.opts);
    const bool same = frame.running == v.frame.running && frame.failed == v.frame.failed &&
        frame.channels == v.frame.channels &&
        (!frame.running || (frame.level == v.frame.level && (opts.reduced || frame.accent == v.frame.accent)));
    if (redraw && (v.companion||v.preview)) {
        v.discardBackdrop();
        v.opts=opts;
    }
    // Share only matching foreground cues. The caller can remove the source
    // at any tick (game loses focus, monitor change, capture loss, hide).
    // Do this before the unchanged-frame check, including during silence.
    const bool projected=v.live.image!=nullptr;
    if (overlay && (v.companion || v.preview) && opts.thickness>=14 &&
        frame.running && !frame.failed && !v.live.blocked) {
        auto& origin=*overlay->impl_;
        const auto& layer=origin.surfaces[0];
        RECT r{};
        if (layer.identity && layer.placed && !origin.retry && sameOptions(origin.opts,opts) &&
            origin.frame.running && !origin.frame.failed && origin.frame.level==frame.level &&
            (opts.reduced || origin.frame.accent==frame.accent) && origin.frame.channels==frame.channels &&
            origin.frame.events==frame.events && origin.cachedBox.radius>0 &&
            !origin.cachedBox.highContrast && IsWindowVisible(layer.hwnd) &&
            GetClientRect(v.window,&r) && !IsRectEmpty(&r)) {
            auto box=v.currentLayout(v.window,r.right,r.bottom,v.preview?View::Preview:View::Companion);
            if (!box.highContrast && origin.fitted.prepare(layer,origin.cachedBox,box,
                    frame,opts,origin.generation,v.companion)) {
                const bool repaint=!projected ||
                    (v.companion && panelLabel(v.frame)!=panelLabel(frame));
                if (!projected) {
                    v.discardBackdrop();
                    v.target.Reset();
                    v.cachedBox=box;
                }
                if (v.live.update(v.window,origin.fitted.image,box.center,repaint)) {
                    v.opts=opts;
                    v.frame=frame;
                    v.panelDeferred=false;
                    return;
                }
                v.live.blocked=true;
            }
        }
    }
    if (projected) {
        const bool blocked=v.live.blocked;
        v.discardBackdrop();
        v.live.blocked=blocked;
        v.panelDeferred=true;
    }
    if (!redraw && !v.panelDeferred && same && v.frame.status == frame.status && v.frame.mask == frame.mask) return;
    unsigned changed = 0x1ffu;
    if (!v.companion && !v.preview && !redraw && frame.running == v.frame.running &&
        frame.channels == v.frame.channels && (opts.style == 1 || opts.reduced)) {
        changed = 0;
        for (unsigned i = 0; i < 9; ++i) {
            if (frame.level[i] != v.frame.level[i] ||
                (opts.emphasis == 3 && sideEmphasis(frame, i, 3) != sideEmphasis(v.frame, i, 3)) ||
                (!opts.reduced && frame.accent[i] != v.frame.accent[i]))
                changed |= 1u << i;
        }
    }
    v.frame = frame;
    v.opts = opts;
    if (v.companion||v.preview) {
        // A covered live panel can keep its latest data without submitting
        // another frame. Recheck every tick, even after the signal settles.
        // Offscreen benchmarks must still perform all drawing work.
#if !defined(TRUONGRADAR_BENCHMARK) || defined(TRUONGRADAR_SCHEDULER)
        if (v.target && frame.running && frame.status != L"Visual demo" &&
            frame.status != L"Silent preview" &&
            (v.target->CheckWindowState() & D2D1_WINDOW_STATE_OCCLUDED)) {
            v.panelDeferred = true;
            return;
        }
#endif
        v.panelDeferred = false;
        if (!IsIconic(v.window) && !v.submitCues()) InvalidateRect(v.window,nullptr,FALSE);
    } else if ((!same && changed) || redraw) {
        v.drawOverlay(redraw, changed);
    }
}
} // namespace radar
