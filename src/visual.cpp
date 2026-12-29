#include "visual.h"
#include "signal.h"

#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <utility>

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
    const float scale = std::max(.10f, preview ? shortSide / 350.f : dpi / 96.f);
    const float gap = std::min(20.f * scale, shortSide * .07f);
    const float span = std::max(1.f, std::min(w, h - (companion ? 46.f * scale : 0.f)));
    const float edgeWeight = std::clamp(o.thickness, 1, 64) * scale;
    // At full attack the fill reaches 0.58 widths on either side of its
    // path. Reserve room for that plus the stronger side's outline and glow.
    const float guard = edgeWeight * .58f + 6.f * scale;
    const float limit = std::max(1.f, span * .5f - std::max(gap, guard));
    const float desired = companion ? span * std::clamp(o.radius / 360.f, .14f, .44f)
                                    : std::clamp(o.radius, 12, 2000) * scale;
    const float r = std::min(limit, desired * (mini ? (companion ? .78f : .47f) : 1.f));
    const float weight = std::max(1.f, o.style == 1 ? std::min(shortSide * .05f, edgeWeight)
        : std::min(r * .25f, edgeWeight * (mini && !companion ? .73f : 1.f)));
    const float reach = std::min(shortSide * .5f, r + weight + 6.f * scale);
    Point c = {w * .5f, h * .5f - (companion ? 18.f * scale : 0.f)};
    if (!companion && o.style != 1) {
        if (mini) c = {w - reach - gap, reach + gap};
        c.x = std::clamp(c.x + scale * o.x, reach, w - reach);
        c.y = std::clamp(c.y + scale * o.y, reach, h - reach);
    }
    const float inset = std::max(weight * .5f + scale * 7.f, weight * .58f + 6.f * scale);
    return {w, h, scale, c, r, weight, inset, contrastTheme()};
}

void reference(Canvas& cv, const Layout& box, int style) {
    const auto [w, h, scale, c, r, weight, inset, high] = box;
    const float step = std::max(18.f, std::round(32.f * scale));
    const Color grid = ink(0x191c1e);
    if (!high) {
        for (float x = std::fmod(std::floor(w * .5f), step) + .5f; x < w; x += step)
            cv.line({x, 0}, {x, h}, grid, 1.f);
        for (float y = std::fmod(std::floor(h * .5f), step) + .5f; y < h; y += step)
            cv.line({0, y}, {w, y}, grid, 1.f);
    }
    const auto guide = high ? tint(GetSysColor(COLOR_WINDOWTEXT), .36f) : ink(0x3e4649);

    if (style == 1) {
        cv.brush->SetColor(high ? guide : ink(0x303638));
        cv.target->DrawRoundedRectangle(D2D1::RoundedRect(
            D2D1::RectF(inset, inset, w - inset, h - inset), 6.f * scale, 6.f * scale),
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
Cue cue(const Frame& frame, int channel, const Layout& box, const Options& o) {
    const float strength = unit(frame.level[channel]);
    const float attack = o.reduced ? 0.f : unit(frame.accent[channel]);
    const bool emphasize = (o.emphasis == 1 && (channel == 0 || channel == 6 || channel == 7))
        || (o.emphasis == 2 && channel >= 2 && channel <= 4);
    const float alpha = std::clamp(o.opacity, 0, 100) / 100.f;
    const float width = std::max(1.f, box.weight * (.58f + .42f * strength + .16f * attack));
    if (box.highContrast) {
        const auto foreground = tint(GetSysColor(COLOR_WINDOWTEXT));
        return {strength, std::max(width, 3.f * box.scale), std::max(1.5f, box.scale * 1.5f),
                foreground, ink(0, 0), tint(GetSysColor(COLOR_WINDOW)), foreground, true, emphasize};
    }
    auto fill = tint(o.color, (.52f + .40f * strength + .14f * attack) * alpha);
    fill.r += (1.f - fill.r) * attack * .23f;
    fill.g += (1.f - fill.g) * attack * .23f;
    fill.b += (1.f - fill.b) * attack * .23f;
    auto glow = tint(o.color, (.075f + .075f * attack) * alpha);
    return {strength, width, std::max(1.f, box.scale) * (emphasize ? 2.f : 1.f),
            fill, glow, ink(0x04080a, fill.a), ink(0xffffff, fill.a * .84f), o.contrast, emphasize};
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
    constexpr int segments = 32;
    std::array<Point, 2 * (segments + 1)> points;
    for (int j = 0; j <= segments; ++j) {
        const float x = 2.f * j / segments - 1.f;
        const float delta = q.width * .5f * (1.f - .82f * x * x * x * x);
        const float a = angle + half * x;
        points[j] = radial(box.center, a, box.radius + delta);
        points[points.size() - j - 1] = radial(box.center, a, box.radius - delta);
    }
    sink->BeginFigure(points.front(), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(points.data() + 1, static_cast<UINT32>(points.size() - 1));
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

void paintEdge(Canvas& cv, const Layout& box, int index, const Cue& q) {
    const auto [w, h, scale, center, radius, weight, inset, high] = box;
    const float length = std::min(w, h) * (.046f + .165f * q.level);
    const float x = index == 0 || index >= 6 ? inset : w - inset;
    const float y = index <= 2 ? inset : h - inset;
    auto strip = [&](Point a, Point b) {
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
        const float gap = std::min(length * .35f, q.width + 2.f * scale);
        strip({x + dx * gap, y}, {x + dx * length, y});
        strip({x, y + dy * gap}, {x, y + dy * length});
    }
}

bool active(const Frame& frame) {
    return frame.running && !frame.failed && std::any_of(frame.level.begin(), frame.level.end(),
        [](float value) { return unit(value) > threshold; });
}
void scene(Canvas& cv, const Layout& box, const Frame& frame, const Options& o, View view) {
    const bool overlay = view == View::Overlay;
    const auto background = box.highContrast ? tint(GetSysColor(COLOR_WINDOW)) : ink(0x101214);
    cv.target->Clear(overlay ? ink(0, 0.f) : background);
    if (!overlay) reference(cv, box, o.style);
    if (frame.running && !frame.failed && o.opacity > 0) {
        for (int i = 0; i < 9; ++i) {
            if (unit(frame.level[i]) <= threshold) continue;
            const Cue q = cue(frame, i, box, o);
            if (i == 8) {
                // Mono and unpositioned energy use a complete inner halo.
                const float r = box.radius * (.42f + .18f * q.level);
                paintRing(cv, box.center, r, q);
            } else if (o.style == 1) {
                paintEdge(cv, box, i, q);
            } else {
                const float span = (frame.channels == 2 ? .78f : .346f) * (.21f + .79f * q.level);
                paintArc(cv, box, (i - 1) * pi / 4.f, span, q);
            }
        }
    }
    if (view == View::Companion) {
        const float size = std::clamp(14.f * box.scale, 11.f, 36.f);
        // In edge mode keep the label below the maximum neutral ring. The
        // text stays fixed even when the activity level varies.
        const float y = o.style == 1 ?
            box.center.y + .6f * (box.radius + box.weight) + size * 1.5f :
            box.h - 22.f * box.scale;
        const auto rect = D2D1::RectF(19.f * box.scale, y - 1.45f * size,
                                      box.w - 19.f * box.scale, y + 1.45f * size);
        std::wstring label = frame.failed ? L"Capture lost" : frame.status;
        if (!frame.running && label.empty()) label = L"Paused";
        if (frame.running && label.empty()) label = active(frame) ? L"Live" : L"Live   \u00b7   Quiet";
        if (auto* format = graphics().format(size)) {
            cv.brush->SetColor(box.highContrast ? tint(GetSysColor(COLOR_WINDOWTEXT)) : ink(0xc2c8ca));
            cv.target->DrawText(label.c_str(), static_cast<UINT32>(label.size()), format, rect,
                                cv.brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
}

bool drawDC(HDC dc, const RECT& rect, const Layout& box, const Frame& frame,
            const Options& opts, View view, float offsetX = 0, float offsetY = 0) {
    auto& gfx = graphics();
    auto* target = gfx.bind(dc, rect);
    Canvas cv(target);
    if (!cv.brush) return false;
    target->BeginDraw();
    target->SetTransform(D2D1::Matrix3x2F::Translation(-offsetX, -offsetY));
    scene(cv, box, frame, opts, view);
    const HRESULT hr = target->EndDraw();
    if (FAILED(hr)) gfx.dc.Reset();
    return SUCCEEDED(hr);
}
} // namespace

void drawPreview(HDC dc, RECT bounds, const Frame& frame, const Options& opts) {
    if (!dc || IsRectEmpty(&bounds)) return;
    auto box = layout(static_cast<float>(bounds.right - bounds.left),
                      static_cast<float>(bounds.bottom - bounds.top), View::Preview, 96, opts);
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

// UpdateLayeredWindow copies an entire surface. A ring owns just its bounding
// square. Edges use thin, non-overlapping strips and one small neutral region.
struct Layer {
    HWND hwnd{};
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    SIZE size{};
    bool lit{};

    void release() {
        if (previous) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        dc = nullptr;
        previous = nullptr;
        bitmap = nullptr;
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
        size = next;
        return true;
    }
    bool present(RECT screen, RECT region, const Layout& box, const Frame& frame, const Options& o) {
        if (!resize({region.right - region.left, region.bottom - region.top})) return false;
        const RECT target{0, 0, size.cx, size.cy};
        if (!drawDC(dc, target, box, frame, o, View::Overlay,
                    static_cast<float>(region.left), static_cast<float>(region.top))) return false;
        return submit({screen.left + region.left, screen.top + region.top});
    }
    bool submit(POINT dest) {
        POINT source{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        if (!UpdateLayeredWindow(hwnd, nullptr, &dest, &size, dc, &source, 0, &blend, ULW_ALPHA))
            return false;
        if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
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
        const LONG h = std::min(height - 2 * margin, static_cast<LONG>(MulDiv(29, dpi, 96)));
        auto& gfx = graphics();
        auto* format = gfx.format(13.f * scale);
        if (!format) return false;
        ComPtr<IDWriteTextLayout> text;
        if (FAILED(gfx.text->CreateTextLayout(label.c_str(), static_cast<UINT32>(label.size()), format,
            static_cast<float>(available), static_cast<float>(h), &text))) return false;
        text->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(text->GetMetrics(&metrics))) return false;
        const LONG w = std::min(available, static_cast<LONG>(
            std::ceil(std::max(72.f * scale, metrics.width + 26.f * scale))));
        text->SetMaxWidth(static_cast<float>(w));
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
        target->DrawTextLayout({0, 0}, text.Get(), cv.brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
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
} // namespace

struct Visual::Impl {
    HWND owner{}, window{};
    std::array<Layer, 5> surfaces{};
    Notice notice;
    int coverage{};
    ComPtr<ID2D1HwndRenderTarget> target;
    RECT screen{}, normal{};
    UINT savedDpi{};
    bool companion{}, retry{}, refreshPending{};
    Options opts;
    Frame frame;

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        const bool palette = msg == WM_SETTINGCHANGE || msg == WM_SYSCOLORCHANGE ||
            msg == WM_THEMECHANGED;
        if (!self->companion) {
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
        if (palette) {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        switch (msg) {
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
            if (self->owner) PostMessageW(self->owner, WM_APP + 7, 0, 0);
            return 0;
        case WM_GETMINMAXINFO: {
            const auto minimum = MulDiv(210, GetDpiForWindow(hwnd), 96);
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {minimum, minimum};
            return 0;
        }
        case WM_DPICHANGED: {
            const auto& r = *reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_WINDOWPOSCHANGED:
            if (!IsIconic(hwnd) && !IsZoomed(hwnd)) {
                GetWindowRect(hwnd, &self->normal);
                self->savedDpi = GetDpiForWindow(hwnd);
            }
            break;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                if (self->target && FAILED(self->target->Resize(
                        D2D1::SizeU(LOWORD(lp), HIWORD(lp))))) self->target.Reset();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            if (dc && !IsIconic(hwnd)) self->paintCompanion(hwnd, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void paintCompanion(HWND hwnd, HDC dc) {
        RECT r{};
        if (!GetClientRect(hwnd, &r) || IsRectEmpty(&r)) return;
        const auto box = layout(static_cast<float>(r.right), static_cast<float>(r.bottom),
                                View::Companion, static_cast<float>(GetDpiForWindow(hwnd)), opts);
        if (!target && graphics().factory) {
            auto props = D2D1::RenderTargetProperties();
            props.dpiX = props.dpiY = 96;
            // The app controls the update rate. Avoid waiting for this
            // monitor's refresh while the overlay is on another display.
            const auto windowProps = D2D1::HwndRenderTargetProperties(
                hwnd, D2D1::SizeU(r.right, r.bottom), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
            graphics().factory->CreateHwndRenderTarget(props, windowProps, &target);
        }
        Canvas cv(target.Get());
        if (cv.brush) {
            target->BeginDraw();
            scene(cv, box, frame, opts, View::Companion);
            if (SUCCEEDED(target->EndDraw())) return;
            target.Reset();
        }
        drawDC(dc, r, box, frame, opts, View::Companion);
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
        // These are independent top-level windows. Minimizing the control panel
        // must not minimize the display or activate it over the game.
        return CreateWindowExW(companion ? WS_EX_APPWINDOW : overlayFlags,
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

    void drawOverlay(bool force) {
        const LONG w = screen.right - screen.left, h = screen.bottom - screen.top;
        const auto box = layout(static_cast<float>(w), static_cast<float>(h), View::Overlay,
                                static_cast<float>(GetDpiForWindow(window)), opts);
        const auto square = [&](float radius) {
            const float size = radius + box.weight + 7 * box.scale;
            return RECT{std::max(0L, static_cast<LONG>(std::floor(box.center.x - size))),
                        std::max(0L, static_cast<LONG>(std::floor(box.center.y - size))),
                        std::min(w, static_cast<LONG>(std::ceil(box.center.x + size))),
                        std::min(h, static_cast<LONG>(std::ceil(box.center.y + size)))};
        };
        const LONG pad = std::min(std::min(w, h) / 3,
            static_cast<LONG>(std::ceil(box.weight * 1.2f + 14.f * box.scale)));
        const bool edges = opts.style == 1 && pad > 0;
        const std::array<RECT, 5> regions{{
            edges ? RECT{0, 0, w, pad} : square(box.radius),
            {0, h - pad, w, h}, {0, pad, pad, h - pad}, {w - pad, pad, w, h - pad},
            square(box.radius * .6f)
        }};
        const auto lit = [&](int i) { return frame.running && unit(frame.level[i]) > threshold; };
        const std::array<bool, 5> needed{{
            edges ? lit(0) || lit(1) || lit(2) : active(frame),
            lit(4) || lit(5) || lit(6), lit(0) || lit(6) || lit(7),
            lit(2) || lit(3) || lit(4), lit(8)
        }};
        retry = false;
        for (size_t i = 0; i < surfaces.size(); ++i) {
            auto& s = surfaces[i];
            if (!edges && i != 0) {
                if (s.hwnd) s.reset();
                continue;
            }
            if (i && !needed[i]) {
                if (s.lit) ShowWindow(s.hwnd, SW_HIDE);
                s.lit = false;
                continue;
            }
            if (!force && !s.lit && !needed[i]) continue;
            if (!s.hwnd) s.hwnd = create();
            s.lit = needed[i];
            if (!s.hwnd || !s.present(screen, regions[i], box, frame, opts)) {
                if (s.hwnd) ShowWindow(s.hwnd, SW_HIDE);
                retry = true;
            }
        }
    }

    void close() {
        notice.reset();
        if (companion && window) {
            remember(normal, savedDpi);
            target.Reset();
            DestroyWindow(window);
        }
        for (auto& s : surfaces) s.reset();
        owner = window = nullptr;
        normal = screen = {};
        savedDpi = 0;
        coverage = 0;
        frame = {};
        retry = refreshPending = false;
    }
};

Visual::Visual() : impl_(std::make_unique<Impl>()) {}
Visual::~Visual() { hide(); }
HWND Visual::handle() const { return impl_->window; }
bool Visual::visible() const { return handle() && IsWindowVisible(handle()); }
void Visual::hide() { impl_->close(); }

void Visual::captureLost() {
    auto& v = *impl_;
    if (v.companion || !visible()) {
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
    if (v.window && v.companion == companion && EqualRect(&v.screen, &screenBounds)) {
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
        const auto r = restore(v.screen, GetDpiForWindow(v.window), opts.style == 2);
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

void Visual::update(const Frame& frame, const Options& opts, int coverage) {
    auto& v = *impl_;
    if (!v.window) return;
    v.coverage = coverage;
    if (!v.companion) {
        if (frame.failed) {
            captureLost();
            return;
        }
        v.updateNotice(frame, opts.indicator);
    }
    const bool redraw = v.retry || !sameOptions(opts, v.opts);
    const bool same = frame.running == v.frame.running && frame.failed == v.frame.failed &&
        frame.channels == v.frame.channels &&
        (!frame.running || (frame.level == v.frame.level && frame.accent == v.frame.accent));
    if (!redraw && same && v.frame.status == frame.status && v.frame.mask == frame.mask) return;
    v.frame = frame;
    v.opts = opts;
    if (v.companion) {
        if (!IsIconic(v.window)) InvalidateRect(v.window, nullptr, FALSE);
    } else if (!same || redraw) {
        v.drawOverlay(redraw);
    }
}
} // namespace radar
