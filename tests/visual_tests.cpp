#include "visual.h"
#include "blend.h"
#include "check.h"
#include "signal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

using namespace radar;
namespace {
constexpr int width = 424, height = 350;

void check(bool value, const char* description) {
    if (!value) {
        std::fprintf(stderr, "FAIL: %s (Win32 error %lu)\n", description, GetLastError());
        std::exit(1);
    }
}

void blendTests() {
    // Include every possible opacity and destination byte, as well as
    // different start alignments and tails shorter than a SIMD register.
    for (DWORD a = 0; a <= 255; ++a) {
        const DWORD src = (a << 24) | ((a / 3) << 16) | (a << 8) | (a / 2);
        for (int offset = 1; offset <= 4; ++offset) {
            std::array<DWORD, 268> pixels{};
            for (DWORD i = 0; i < pixels.size(); ++i)
                pixels[i] = ((i & 255) << 24) | ((i * 3 & 255) << 16) | ((i * 5 & 255) << 8) | (i * 7 & 255);
            auto expected = pixels;
            const int count = 255 + offset;
            for (int i = offset; i < offset + count; ++i) {
                expected[i] = src;
                for (int b = 0; b < 32; b += 8)
                    expected[i] += ((((pixels[i] >> b) & 255) * (255 - a) + 127) / 255) << b;
            }
            blendSpan(pixels.data() + offset, count, src);
            check(pixels == expected, "premultiplied blend matches rounded reference without overruns");
        }
    }
}

// Exercise the actual Direct2D renderer on a memory DC. Never read the desktop.
struct Image {
    int columns, rows;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap{};
    HGDIOBJ old{};
    DWORD* data{};
    bool high{};
    DWORD background = 0x101214;
    DWORD foreground{};
    Image(int w = width, int h = height) : columns(w), rows(h) {
        HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW), 0, nullptr};
        high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON);
        if (high) {
            const auto color = [](COLORREF c) { return RGB(GetBValue(c), GetGValue(c), GetRValue(c)); };
            background = color(GetSysColor(COLOR_WINDOW));
            foreground = color(GetSysColor(COLOR_WINDOWTEXT));
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = columns;
        info.bmiHeader.biHeight = -rows;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS,
                                  reinterpret_cast<void**>(&data), nullptr, 0);
        check(bitmap != nullptr && data, "create memory bitmap");
        old = SelectObject(dc, bitmap);
    }
    ~Image() {
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    int draw(const Frame& frame, const Options& opts, double* x = nullptr, double* y = nullptr) {
        drawPreview(dc, {0, 0, columns, rows}, frame, opts);
        GdiFlush();
        int count = 0;
        double sumX = 0, sumY = 0;
        for (int i = 0; i < columns * rows; ++i) {
            const auto pixel = data[i];
            const auto green = (pixel >> 8) & 255;
            const auto red = (pixel >> 16) & 255;
            const bool visible = high ? (pixel & 0xffffff) == foreground
                                      : green > 82 && green > red + 20;
            if (visible) {
                ++count;
                sumX += i % columns;
                sumY += i / columns;
            }
        }
        if (x && count) *x = sumX / count;
        if (y && count) *y = sumY / count;
        return count;
    }
};

void pixelTests() {
    Image bitmap;
    for (int style = 0; style < 3; ++style) {
        Options opts;
        opts.style = style;
        Frame frame;
        frame.running = true;
        frame.channels = 8;
        check(bitmap.draw(frame, opts) == 0, "silence has no colored cues");
        check((bitmap.data[3] & 0xffffff) == bitmap.background, "preview background");
        frame.level[8] = 1.f;
        double cx{}, cy{};
        check(bitmap.draw(frame, opts, &cx, &cy) > 100, "neutral activity ring");
        if (style == 2) check(cx > width * .66 && cy < height * .34, "mini in corner");
        else check(std::abs(cx - width / 2) < 2 && std::abs(cy - height / 2) < 2,
                   "neutral activity has no bias");
        constexpr int horizontal[]{-1, 0, 1, 1, 1, 0, -1, -1};
        constexpr int vertical[]{-1, -1, -1, 0, 1, 1, 1, 0};
        auto sign = [](double delta) { return (delta > 4) - (delta < -4); };
        for (int channel = 0; channel < 8; ++channel) {
            frame.level = {};
            frame.level[channel] = .95f;
            double x{}, y{};
            check(bitmap.draw(frame, opts, &x, &y) > 40, "directional cue visible");
            check(sign(x - cx) == horizontal[channel] && sign(y - cy) == vertical[channel],
                  "correct sector");
        }
        frame.channels = 2;
        frame.level = {};
        frame.level[7] = .2f;
        const int quiet = bitmap.draw(frame, opts);
        check(quiet > 0, "quiet left signal visible");
        frame.level[7] = 1;
        double x{}, y{};
        const int loud = bitmap.draw(frame, opts, &x, &y);
        check(loud > quiet && x < cx && std::abs(y - cy) < 2, "stereo stays lateral");
        frame.events = true;
        const int event = bitmap.draw(frame, opts, &x, &y);
        check(event > 0 && x < cx && std::abs(y - cy) < 2, "event preview stays lateral");
        if (style != 1) check(event < loud, "event preview uses a short arc");
        frame.events = false;
        frame.level[3] = .2f;
        check(bitmap.draw(frame, opts) > loud, "simultaneous quiet right cue");
        frame.failed = true;
        check(bitmap.draw(frame, opts) == 0, "failed capture clears stale cues despite running flag");
        frame.failed = false;
        frame.running = false;
        check(bitmap.draw(frame, opts) == 0, "pause clears stale data");
        frame.running = true;
        frame.level[3] = std::numeric_limits<float>::quiet_NaN();
        frame.level[7] = -1;
        check(bitmap.draw(frame, opts) == 0, "reject invalid levels");
        frame.level[0] = .7f;
        opts.x = -8192;
        opts.y = 8192;
        check(bitmap.draw(frame, opts) > 0, "clamp placement to visible area");
        frame.level = {};
        frame.level[7] = frame.accent[7] = 1;
        opts.radius = 300;
        opts.thickness = 30;
        opts.emphasis = 1;
        check(bitmap.draw(frame, opts) > 0, "extreme placement and maximum line width");
        std::vector<DWORD> border;
        for (int row = 0; row < height; ++row) border.push_back(bitmap.data[row * width]);
        frame.level = {};
        bitmap.draw(frame, opts);
        for (int row = 0; row < height; ++row)
            check(border[row] == bitmap.data[row * width], "wide cues keep an unclipped outline");
    }
    bitmap.data[0] = 0x123456;
    drawPreview(bitmap.dc, {10, 20, 220, 130}, {}, {});
    GdiFlush();
    check(bitmap.data[0] == 0x123456, "inset preview leaves parent untouched");
}

// The speaker order here is an independent expectation for the Windows mask.
// Exercise the real calibration signal through analysis, coverage, smoothing and
// rendered pixels. No audio device opens and no desktop pixels are sampled.
void channelToPixelTests() {
    struct Route { DWORD mask; unsigned count; int sector[8]; };
    constexpr Route routes[]{
        {0x004, 1, {8}},
        {0x003, 2, {7, 3}},
        {0x03f, 6, {0, 2, 1, 8, 6, 4}},
        {0x60f, 6, {0, 2, 1, 8, 7, 3}},
        {0x63f, 8, {0, 2, 1, 8, 6, 4, 7, 3}}
    };
    constexpr int lateral[]{7, 8, 3, 3, 3, 8, 7, 7, 8};
    constexpr int dx[]{-1, 0, 1, 1, 1, 0, -1, -1, 0};
    constexpr int dy[]{-1, -1, -1, 0, 1, 1, 1, 0, 0};
    auto sign = [](double d) { return (d > 4) - (d < -4); };
    Image image;
    constexpr unsigned rate = 48000;
    int checked = 0;
    for (int style = 0; style < 3; ++style) {
        Profile profile;
        profile.view.style = style;
        Frame neutral;
        neutral.running = true;
        neutral.level[8] = 1.f;
        double cx{}, cy{};
        check(image.draw(neutral, profile.view, &cx, &cy) > 0, "neutral activity visible");
        for (auto& route : routes) {
            std::vector<float> samples(rate / 5 * route.count);
            for (unsigned ch = 0; ch < route.count; ++ch) {
                channelCheck::makePulse(samples.data(), rate, route.count, route.mask, ch);
                audio::Analyzer analyzer(rate, route.count, route.mask);
                audio::Cues current, peaks;
                for (size_t i = 0; i < samples.size(); i += route.count)
                    if (analyzer.push(samples.data() + i, profile.mode, current)) peaks.include(current);
                Frame input;
                input.running = true;
                input.channels = static_cast<int>(route.count);
                input.mask = route.mask;
                input.level = peaks.level;
                input.accent = peaks.accent;
                for (int mode : {0, 1, 2}) {
                    profile.coverage = mode;
                    const Frame out = Envelope{}.update(input, profile, 1200);
                    const int sector = route.sector[ch];
                    const int expected = mode == 2 ? 8 : mode == 0 ? lateral[sector] : sector;
                    double x{}, y{};
                    check(image.draw(out, profile.view, &x, &y) > 0, "signal reached pixels");
                    check(sign(x - cx) == dx[expected] && sign(y - cy) == dy[expected],
                          "speaker signal matches expected visual direction");
                    ++checked;
                }
            }
        }
    }
    std::printf("PASS  %d silent channel-to-pixel comparisons across three displays and coverage modes\n", checked);
}

// Inspect this test thread's own status window, never any game window.
HWND noticeWindow() {
    HWND result{};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM p) -> BOOL {
        wchar_t title[128]{};
        GetWindowTextW(h, title, ARRAYSIZE(title));
        if (IsWindowVisible(h) && std::wstring_view(title).starts_with(L"TruongRadar  ·  Status  ·  ")) {
            *reinterpret_cast<HWND*>(p) = h;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    return result;
}
bool noticeContains(const wchar_t* text) {
    wchar_t title[128]{};
    HWND h = noticeWindow();
    return h && GetWindowTextW(h, title, ARRAYSIZE(title)) && std::wcsstr(title, text);
}
void pumpFor(DWORD milliseconds) {
    const ULONGLONG end = GetTickCount64() + milliseconds;
    for (;;) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        const auto now = GetTickCount64();
        if (now >= end) break;
        MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(end - now), QS_ALLINPUT,
                                    MWMO_INPUTAVAILABLE);
    }
}
void statusTests(HWND owner, RECT area) {
    Visual overlay;
    Options opts;
    Frame next;
    next.running = true;
    next.channels = 2;
    next.mask = 3;
    next.status = L"Live";
    opts.reduced = true;
    overlay.captureLost();
    check(!noticeWindow(), "loss without a visible overlay cannot create a notice");
    overlay.show(owner, area, false, opts);
    overlay.update(next, opts);
    check(noticeContains(L"Left and right"), "announce initial coverage");
    HWND badge = noticeWindow();
    const UINT dpi = GetDpiForWindow(badge);
    const LONG_PTR flags = WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT;
    check((GetWindowLongPtrW(badge, GWL_EXSTYLE) & flags) == flags, "status never activates");
    check(SendMessageW(badge, WM_NCHITTEST, 0, 0) == HTTRANSPARENT, "status ignores input");
    check(SendMessageW(badge, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE, "status click-through");
    // A silent source sends no new frames at all. The notice still times out.
    pumpFor(2100);
    check(!noticeWindow(), "silent notice timed out");
    next.status = L"Waiting for sound";
    overlay.update(next, opts);
    next.status = L"Live";
    overlay.update(next, opts);
    check(!noticeWindow(), "quiet and live transitions cannot generate notices");
    opts.indicator = true;
    overlay.update(next, opts);
    check(noticeContains(L"LIVE"), "enable marker on stable source");
    next.status = L"Waiting for sound";
    overlay.update(next, opts);
    check(noticeContains(L"QUIET"), "distinguish quiet from disconnected");
    opts.indicator = false;
    overlay.update(next, opts);
    check(!noticeWindow(), "disable marker on stable source");
    next.channels = 8;
    next.mask = 0x63f;
    overlay.update(next, opts, 1);
    check(noticeContains(L"Speaker map") && noticeContains(L"8 channels"), "speaker map opt-in");
    overlay.update(next, opts, 0);
    check(noticeContains(L"Left and right"), "multichannel left and right mode");
    overlay.update(next, opts, 2);
    check(noticeContains(L"Activity only"), "activity-only selection");
    next.mask = 0;
    overlay.update(next, opts, 1);
    check(noticeContains(L"Activity only"), "unrecognized mask never claims mapped coverage");
    next.running = false;
    next.status = L"Reconnecting…";
    overlay.update(next, opts);
    check(noticeContains(L"Capture lost"), "lost capture notice");
    next.running = true;
    next.channels = 2;
    next.mask = 3;
    next.status = L"Live";
    overlay.update(next, opts);
    check(noticeContains(L"Restored") && noticeContains(L"Left and right"), "restored coverage");
    next.status = L"Visual demo";
    overlay.update(next, opts);
    check(noticeContains(L"DEMO"), "label visual demo regardless of marker preference");
    // Simulate a stale status surface. Theme/DPI notifications must repaint
    // even a steady demo that has stopped providing updated audio frames.
    SetWindowTextW(badge, L"stale");
    SendMessageW(overlay.handle(), WM_SYSCOLORCHANGE, 0, 0);
    pumpFor(20);
    check(noticeContains(L"DEMO"), "steady overlay repaints on system color change");
    pumpFor(2100);
    check(noticeContains(L"DEMO"), "demo label remains after transient timeout");
    next.status = L"Live";
    overlay.update(next, opts);
    opts.indicator = true;
    overlay.captureLost();
    check(!overlay.handle() && noticeContains(L"Capture lost"), "only terminal notice survives");
    pumpFor(2100);
    check(!noticeWindow() && !IsWindow(badge), "terminal message releases its window");
    overlay.show(owner, area, false, opts);
    next.failed = true;
    overlay.update(next, opts);
    check(!overlay.visible() && noticeContains(L"Capture lost"), "failed input clears directions");
    overlay.hide();
    check(!noticeWindow(), "shutdown cancels transient immediately");

    // A narrow display at high scaling has fewer logical pixels across.
    // Keep the full speaker-map notice readable and inside the display.
    const RECT narrow{area.left, area.top, area.left + MulDiv(180, dpi, 96), area.bottom};
    overlay.show(owner, narrow, false, opts);
    next.failed = false;
    next.channels = 8;
    next.mask = 0x63f;
    overlay.update(next, opts, 1);
    RECT bounds{};
    const HWND wrapped = noticeWindow();
    check(wrapped && GetWindowRect(wrapped, &bounds) && noticeContains(L"8 channels"),
          "narrow notice retains the channel count");
    check(bounds.left >= narrow.left && bounds.right <= narrow.right &&
          bounds.top >= narrow.top && bounds.bottom <= narrow.bottom &&
          bounds.bottom - bounds.top > MulDiv(29, GetDpiForWindow(wrapped), 96),
          "long status wraps instead of clipping on narrow displays");
}

// Reassemble only our own offscreen layered windows into a transparent DIB.
// Neither the desktop nor another process is a source of pixels.
void overlayPixels(Image& image, RECT area) {
    std::fill_n(image.data, width * height, 0u);
    struct Output { HDC dc; RECT area; } out{image.dc, area};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM p) -> BOOL {
        wchar_t title[128]{};
        GetWindowTextW(hwnd, title, ARRAYSIZE(title));
        if (!IsWindowVisible(hwnd) || std::wstring_view(title) != L"TruongRadar  ·  Overlay")
            return TRUE;
        const auto& dest = *reinterpret_cast<const Output*>(p);
        RECT r{};
        check(GetWindowRect(hwnd, &r) && r.left >= dest.area.left && r.right <= dest.area.right &&
              r.top >= dest.area.top && r.bottom <= dest.area.bottom, "overlay stays inside target");
        const auto saved = SaveDC(dest.dc);
        SetViewportOrgEx(dest.dc, r.left - dest.area.left, r.top - dest.area.top, nullptr);
        SendMessageW(hwnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dest.dc), PRF_CLIENT);
        RestoreDC(dest.dc, saved);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    GdiFlush();
}

// With the default teal palette, the bright, nearly white pixels isolate
// the chevron from the bar. Its tip must be farther out than both wings.
void checkMarker(const Image& image, double cx, double cy, int dx, int dy) {
    if (image.high) return; // System foreground and marker share a color.
    const auto marker = [](DWORD p) {
        const int r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
        return r > 145 && std::abs(r - g) < 22 && std::abs(r - b) < 22;
    };
    double x = 0, y = 0;
    int count = 0;
    for (int i = 0; i < width * height; ++i) {
        if (!marker(image.data[i])) continue;
        x += i % width;
        y += i / width;
        ++count;
    }
    check(count > 12, "visible event chevron");
    x /= count;
    y /= count;
    check((dx ? (x - cx) * dx > 4 : std::abs(x - cx) < 2) &&
          (dy ? (y - cy) * dy > 4 : std::abs(y - cy) < 2), "event chevron in the correct sector");
    double tip = 0, wingA = 0, wingB = 0;
    for (int i = 0; i < width * height; ++i) {
        if (!marker(image.data[i])) continue;
        const double u = i % width - x, v = i / width - y;
        const double axial = u * dx + v * dy, across = u * dy - v * dx;
        if (std::abs(across) < 2) tip = std::max(tip, axial);
        if (axial < 0) {
            wingA = std::max(wingA, across);
            wingB = std::max(wingB, -across);
        }
    }
    check(tip > 2 && wingA > 3 && wingB > 3, "outward tip and two distinct trailing wings");
}

// Let a single cache age over an entire sequence before comparing against
// independent cold draws. This catches even a single stale pixel in an old
// sector, a fading accent, an antialiased overlap or a companion caption.
void checkMotion(const char* view, bool large, auto capture) {
    std::vector<Frame> frames;
    Frame f;
    f.running = true;
    f.status = L"Live";
    f.channels = 2;
    f.mask = 3;
    f.level[3] = f.level[7] = 1.f;
    frames.push_back(f);
    // A level change can change the opposite side's emphasis too.
    for (float left : {.93f, .28f, .0041f, .004f, 0.f}) {
        f.level[7] = left;
        frames.push_back(f);
    }
    f.channels = 8;
    f.mask = 0x63f;
    f.level = {.95f,.36f,.81f,.56f,.84f,0.f,.96f,.48f,.73f};
    f.accent.fill(.8f);
    frames.push_back(f);
    for (bool events : {false, true}) {
        f.events = events;
        // Update every sector over a few draws. Some levels remain fixed
        // while their accent or a neighboring sector changes.
        for (int i = 0; i < 5; ++i) {
            f.accent[7] = i * .25f;
            f.level[i] = .1f * (i + 1);
            f.level[8] = 1.f - i * .25f;
            frames.push_back(f);
        }
        f.level = {};
        f.level[0] = .92f;
        f.level[4] = .48f;
        frames.push_back(f);
        frames.push_back(f); // no change, including the caption
    }
    f.status = L"Waiting for sound";
    frames.push_back(f);
    f.level = {};
    frames.push_back(f);
    f.status = L"Live";
    f.level[6] = .64f;
    frames.push_back(f);

    for (int style : {0, 1, 2}) {
        Options opts;
        opts.style = style;
        opts.emphasis = 3;
        if (large) {
            opts.radius = 300;
            opts.thickness = 30;
            opts.x = -67;
            opts.y = 31;
        }
        std::vector<std::vector<DWORD>> warm;
        for (const auto& frame : frames)
            warm.push_back(capture(frame, opts, false));
        check(warm.front() != warm.back(), "motion sequence changes the image");
        for (size_t i = 0; i < frames.size(); ++i) {
            const auto fresh = capture(frames[i], opts, true);
            const auto mismatch = std::mismatch(warm[i].begin(), warm[i].end(), fresh.begin());
            if (mismatch.first == warm[i].end()) continue;
            const auto pixel = mismatch.first - warm[i].begin();
            std::fprintf(stderr, "%s style %d large %d frame %zu at (%td,%td): cached %08lx fresh %08lx\n",
                         view, style, int(large), i, pixel % width, pixel / width,
                         *mismatch.first, *mismatch.second);
            check(false, "moving cues match a full redraw at every pixel");
        }
    }
    std::printf("PASS  %zu %s frames compared to fresh renders, large %d\n",
                frames.size() * 3, view, int(large));
}

void overlayPixelTests(HWND owner, LONG left, bool large) {
    const RECT area{left, 0, left + width, height};
    check(!MonitorFromRect(&area, MONITOR_DEFAULTTONULL), "overlay test is offscreen");
    Visual overlay;
    Options opts;
    opts.style = 1;
    overlay.show(owner, area, false, opts);
    Frame f;
    f.channels = 8;
    f.mask = 0x63f;
    f.running = true;
    f.accent.fill(.65f);
    Image image;
    auto draw = [&] {
        overlay.update(f, opts, 1);
        overlayPixels(image, area);
    };
    auto blank = [&] {
        return std::all_of(image.data, image.data + width * height, [](DWORD p) { return !p; });
    };
    constexpr int dx[]{-1, 0, 1, 1, 1, 0, -1, -1, 0};
    constexpr int dy[]{-1, -1, -1, 0, 1, 1, 1, 0, 0};
    auto sign = [](double d) { return (d > 4) - (d < -4); };
    if (large) {
        opts.radius = 300;
        opts.thickness = 30;
        opts.emphasis = 1;
    }
    for (int style : {0, 2, 1}) {
        opts.style = style;
        double cx{}, cy{};
        // A move imposed by Windows must cancel pixel-only submissions.
        // Verify both the main square and the top strip with a live front cue.
        f.level={};
        f.level[1]=.7f;
        draw();
        RECT originalBounds{}, restoredBounds{};
        check(GetWindowRect(overlay.handle(),&originalBounds)!=0,"initial overlay placement");
        check(SetWindowPos(overlay.handle(),nullptr,originalBounds.left+11,originalBounds.top+5,
                           0,0,SWP_NOZORDER|SWP_NOSIZE|SWP_NOACTIVATE)!=0,"external overlay movement");
        f.level[1]=.6f;
        draw();
        check(GetWindowRect(overlay.handle(),&restoredBounds) &&
              EqualRect(&originalBounds,&restoredBounds),"overlay repairs its position on the next frame");
        for (int s = 8; s >= 0; --s) {
            f.level = {};
            f.level[s] = .9f;
            draw();
            double x{}, y{}, weight{};
            for (int i = 0; i < width * height; ++i) {
                const DWORD p = image.data[i], a = p >> 24;
                check((p & 255) <= a && ((p >> 8) & 255) <= a && ((p >> 16) & 255) <= a,
                      "layered overlay uses premultiplied BGRA");
                weight += a;
                x += a * (i % width);
                y += a * (i / width);
            }
            check(weight > 0, "overlay cue visible");
            if (s == 8) {
                cx = x / weight;
                cy = y / weight;
            }
            check(sign(x / weight - cx) == dx[s] && sign(y / weight - cy) == dy[s],
                  "layered overlay direction");
            if (!large) {
                const std::vector<DWORD> original(image.data, image.data + width * height);
                f.events = true;
                draw();
                if (s == 8) {
                    check(std::equal(original.begin(), original.end(), image.data),
                          "undirected activity never gains a marker");
                } else {
                    checkMarker(image, cx, cy, dx[s], dy[s]);
                }
                f.events = false;
                draw();
                check(std::equal(original.begin(), original.end(), image.data),
                      "switching off event markers clears all their pixels at unchanged levels");
            }
        }
        f.events = true;
        opts.opacity = 0;
        draw();
        check(blank(), "zero opacity clears live overlay");
        f.events = false;
        opts.opacity = 90;
        if (style != 1) {
            // Wide stereo arcs visit some pixels that a different axis uses
            // in surround. Compare the warmed surface to a fresh rasterization.
            f.channels = 2;
            f.mask = 3;
            f.level = {};
            f.level[3] = f.level[7] = 1.f;
            draw();
            f.channels = 8;
            f.mask = 0x63f;
            f.level = {.95f,.36f,.81f,.56f,.84f,.25f,.96f,.48f,0.f};
            for (bool events : {false, true}) {
                f.events = events;
                draw();
                const std::vector<DWORD> warm(image.data, image.data + width * height);
                overlay.hide();
                overlay.show(owner, area, false, opts);
                draw();
                check(std::equal(warm.begin(), warm.end(), image.data),
                      "cached arc geometry matches a fresh draw at every pixel");
            }
            f.events = false;
        }
    }
    f.level.fill(.7f);
    opts.emphasis = 1;
    opts.reduced = true;
    f.events = true;
    draw();
    const std::vector<DWORD> dense(image.data, image.data + width * height);
    f.accent.fill(0);
    draw();
    check(std::equal(dense.begin(), dense.end(), image.data), "reduced motion ignores accent");
    f.level[7] = .1f;
    draw();
    check(!std::equal(dense.begin(), dense.end(), image.data), "left strip reflects level changes");
    for (int row = 0; row < height; ++row) {
        const int end = (row + 1) * width;
        check(std::equal(dense.begin() + end - width / 2, dense.begin() + end,
                         image.data + end - width / 2), "unchanged right side stays intact");
    }
    f.events = false;
    // In Stronger cue mode the far strip can gain or lose an outline even
    // when its own level is unchanged. Exercise incremental updates in place.
    const auto halfMatches = [&](const std::vector<DWORD>& reference, int x) {
        for (int row = 0; row < height; ++row) {
            const auto start = row * width + x;
            if (!std::equal(reference.begin() + start, reference.begin() + start + width / 2,
                            image.data + start)) return false;
        }
        return true;
    };
    for (bool reduced : {false, true}) {
        opts.style = 1;
        opts.reduced = reduced;
        opts.emphasis = 0;
        f.level = {};
        f.level[7] = f.level[3] = .60f;
        draw();
        const std::vector<DWORD> equal(image.data, image.data + width * height);
        opts.emphasis = 3;
        draw();
        check(std::equal(equal.begin(), equal.end(), image.data), "tied levels match Equal emphasis");
        f.level[7] = .57f;
        draw();
        check(halfMatches(equal, width / 2), "small imbalance leaves right outline alone");
        f.level[7] = .40f;
        draw();
        check(!halfMatches(equal, width / 2), "weaker left adds emphasis to unchanged right");
        f.level[0] = .60f;
        draw();
        check(halfMatches(equal, width / 2), "front left tie cancels right emphasis");
        f.level[0] = 0;
        draw();
        check(!halfMatches(equal, width / 2), "right emphasis returns when opposite corner clears");
        f.level[7] = .80f;
        draw();
        check(halfMatches(equal, width / 2), "dominance reversal removes unchanged right outline");
        const std::vector<DWORD> leftStrong(image.data, image.data + width * height);
        f.level[3] = .95f;
        draw();
        check(!halfMatches(leftStrong, 0), "right takeover refreshes unchanged left strip");
        f.level[3] = .60f;
        draw();
        check(std::equal(leftStrong.begin(), leftStrong.end(), image.data), "dominance flip is reversible");
    }
    f.level = {};
    draw();
    check(blank(), "silence clears every layered cue");
    f.level[3] = .8f;
    draw();
    check(!blank(), "audio after silence restores cue");
    f.failed = true;
    draw();
    check(blank(), "failed input clears all strips");
    checkMotion("overlay", large, [&](const Frame& next, const Options& options, bool reset) {
        if (reset) overlay.hide();
        if (!overlay.handle()) overlay.show(owner, area, false, options);
        overlay.update(next, options, 1);
        overlayPixels(image, area);
        return std::vector<DWORD>(image.data, image.data + width * height);
    });
}

void stereoOverlayTests(HWND owner, LONG left) {
    const RECT area{left, 0, left + width, height};
    check(!MonitorFromRect(&area, MONITOR_DEFAULTTONULL), "stereo overlay test is offscreen");
    Image image;
    Profile profile;
    profile.trail = 700;
    profile.gain = 250;
    for (int style : {0, 1, 2}) {
        profile.mode = 3;
        profile.view.emphasis = 3;
        profile.view.style = style;
        Visual overlay;
        overlay.show(owner, area, false, profile.view);
        // The mini radar has its own center near a corner of the screen.
        // Locate it using the neutral ring, independently of the layout code.
        Frame neutral;
        neutral.running = true;
        neutral.channels = 2;
        neutral.mask = 3;
        neutral.level[8] = 1.f;
        overlay.update(neutral, profile.view, profile.coverage);
        overlayPixels(image, area);
        int lo = width, hi = -1, top = height, bottom = -1;
        for (int i = 0; i < width * height; ++i) {
            if (!(image.data[i] >> 24)) continue;
            lo = std::min(lo, i % width);
            hi = std::max(hi, i % width);
            top = std::min(top, i / width);
            bottom = std::max(bottom, i / width);
        }
        check(hi > lo, "visible center reference");
        const int center = (lo + hi + 1) / 2;
        const double centerY = (top + bottom) * .5;
        audio::Analyzer analyzer(48000, 2, 3);
        Envelope envelope;
        uint64_t now = 0;
        auto feed = [&](float l, float r) {
            audio::Cues current, peaks;
            for (int i = 0; i < 768; ++i) {
                // New sounds uses a 1 kHz square wave with 16 whole cycles per draw.
                const float sign = profile.mode == 4 && i % 48 >= 24 ? -1.f : 1.f;
                const float pair[]{l * sign, r * sign};
                if (analyzer.push(pair, profile.mode, current)) peaks.include(current);
            }
            Frame input;
            input.running = true;
            input.channels = 2;
            input.mask = 3;
            input.level = peaks.level;
            input.accent = peaks.accent;
            input.side = peaks.side;
            return envelope.update(input, profile, now += 16);
        };
        auto submit = [&](float l, float r, int blocks = 1) {
            while (--blocks > 0) feed(l, r);
            overlay.update(feed(l, r), profile.view, profile.coverage);
            overlayPixels(image, area);
            int illuminated = 0;
            for (int i = 0; i < width * height; ++i)
                if (image.data[i] >> 24) illuminated |= (i % width < center) ? 1 : 2;
            return illuminated;
        };
        check(submit(.25f, .25f) == 0, "equal stereo leaves every overlay pixel transparent");
        check(submit(.4f, .1f) == 1, "clear left lights only the left half");
        check(submit(.1f, .4f) == 2, "clear right replaces all left pixels without a trail");
        submit(.25f, .25f); // the first overlapping 16 ms window still contains the right cue
        check(submit(.25f, .25f) == 0, "equal stereo clears the old direction despite gain and persistence");
        check(submit(.28f, .25f) == 0, "a small imbalance stays dark");

        profile.mode = 4;
        profile.view.emphasis = 0;
        analyzer.reset();
        analyzer.setDetection(profile.detection);
        envelope = {};
        check(submit(.4f, 0) == 1, "left onset lights only the left side");
        checkMarker(image, center, centerY, -1, 0);
        // Advance the full analysis and trail clock by 800 ms without sleeping.
        check(submit(.4f, 0, 50) == 0, "steady left sound fades to transparent");
        check(submit(.4f, .12f) == 2, "quieter right onset stands out over steady left sound");
        checkMarker(image, center, centerY, 1, 0);
        check(submit(0, 0, 50) == 0, "silence clears all event pixels");
        check(submit(.4f, .4f) == 0, "a centered onset leaves the entire overlay transparent");
    }
    std::puts("PASS  Clear side and New sounds PCM to overlay pixels across all three styles");
}

// WM_PRINTCLIENT uses the CPU path even on systems with graphics acceleration.
// Render the app's client area into memory without sampling the desktop.
void panelPixelTests(Visual& panel, bool caption) {
    Image image;
    const auto window = panel.handle();
    RECT r{};
    check(GetClientRect(window, &r) && !IsRectEmpty(&r), "panel bounds");
    Options opts;
    Frame frame;
    frame.running = true;
    frame.channels = 2;
    frame.mask = 3;
    frame.status = L"Live";
    auto pixels = [&] {
        panel.update(frame, opts);
        std::fill_n(image.data, width * height, 0u);
        SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(image.dc), PRF_CLIENT);
        GdiFlush();
        check(std::any_of(image.data,image.data + width * height,
              [&](DWORD px) { return (px & 0xffffff) == image.background; }), "opaque panel backdrop");
        return std::vector<DWORD>(image.data, image.data + width * height);
    };
    for (int style : {0, 1, 2}) {
        opts.style = style;
        const auto quiet = pixels();
        frame.level[7] = .86f;
        const auto left = pixels();
        check(left != quiet, "panel displays a left cue");
        frame.events = true;
        check(pixels() != left, "software panel draws an event arrow on unchanged audio");
        frame.events = false;
        check(pixels() == left, "leaving event mode restores the panel");
        frame.level[7] = 0;
        frame.level[3] = .86f;
        const auto right = pixels();
        check(right != left && (r.right > width || right != quiet), "panel replaces a left cue with a right cue");
        frame.level[3] = 0;
        check(pixels() == quiet, "panel restores the original guides after the final cue");
        frame.status = L"Waiting for sound";
        const auto waiting = pixels();
        if (r.bottom <= height && r.right <= width)
            check((waiting != quiet) == caption, "only the companion draws a changing caption");
        frame.status = L"Live";
        check(pixels() == quiet, "caption changes leave no old glyphs");
        SendMessageW(window, WM_SYSCOLORCHANGE, 0, 0);
        check(pixels() == quiet, "rebuilt guides and caption match at the same palette");
    }
    // Compare a reused DIB with a forced complete rebuild, including old
    // directions, the inner ring, overlapping outlines and caption pixels.
    for (int style : {0, 2}) {
        opts.style = style;
        opts.thickness = 30;
        opts.emphasis = 3;
        frame.events = true;
        frame.channels = 8;
        frame.mask = 0x63f;
        frame.status = L"Live";
        frame.level.fill(.93f);
        frame.accent.fill(.8f);
        const auto dense = pixels();
        check(pixels() == dense, "repeated panel paints leave caption and cue alpha unchanged");
        frame.level = {};
        frame.level[0] = .72f;
        frame.level[4] = .41f;
        const auto sparse = pixels();
        check(sparse != dense, "panel removes old sectors when activity changes");
        SendMessageW(window, WM_SYSCOLORCHANGE, 0, 0);
        check(pixels() == sparse, "partial cue restoration matches a full panel redraw");
        frame.status = L"Waiting for sound";
        const auto waiting = pixels();
        frame.level = {};
        const auto clear = pixels();
        check(clear != waiting, "last event clears after a caption change");
        SendMessageW(window, WM_SYSCOLORCHANGE, 0, 0);
        check(pixels() == clear, "idle caption and guides survive a partial redraw");
    }
    for (bool large : {false, true}) {
        checkMotion(caption ? "companion" : "preview", large,
                    [&](const Frame& next, const Options& options, bool reset) {
            if (reset) SendMessageW(window, WM_SYSCOLORCHANGE, 0, 0);
            frame = next;
            opts = options;
            return pixels();
        });
    }
}

// Print both software panels while an overlay provides a matching DIB.
// Recreate the panels after the overlay is gone to obtain independent pixels.
void sharedOverlayTests(HWND owner, RECT area) {
    check(!MonitorFromRect(&area, MONITOR_DEFAULTTONULL), "shared overlay is offscreen");
    Options opts;
    opts.thickness = 14;
    opts.emphasis = 3;
    opts.x = 8;
    opts.y = -4;
    Visual overlay;
    overlay.show(owner, area, false, opts);
    check(overlay.visible(), "overlay for shared panels");
    const auto dpi = GetDpiForWindow(overlay.handle());
    Visual companion, preview;
    const auto open = [&] {
        companion.show(owner, area, true, opts);
        const auto pane = companion.handle();
        // A normal-sized companion and preview both use the overlay's
        // native radius. Their centers differ, including the caption offset.
        check(SetWindowPos(pane, nullptr, area.left, area.top, MulDiv(452,dpi,96),
                           MulDiv(468,dpi,96), SWP_NOZORDER | SWP_NOACTIVATE) != 0,
              "size shared companion");
        RECT bounds{};
        check(GetClientRect(pane, &bounds) && !IsRectEmpty(&bounds), "shared panel bounds");
        preview.showPreview(pane, bounds, opts);
        check(preview.visible() && companion.visible(), "both shared panels visible");
        return bounds;
    };
    const RECT bounds = open();
    Image image(bounds.right, bounds.bottom);
    const auto count = static_cast<size_t>(bounds.right) * bounds.bottom;
    const auto print = [&](Visual& panel, const Frame& frame, const Options& options) {
        panel.update(frame, options, 1);
        std::fill_n(image.data, count, 0u);
        SendMessageW(panel.handle(), WM_PRINTCLIENT, reinterpret_cast<WPARAM>(image.dc), PRF_CLIENT);
        GdiFlush();
        return std::vector<DWORD>(image.data, image.data + count);
    };
    struct Sample {
        Frame frame;
        Options options;
        int tolerance;
        std::vector<DWORD> captioned, plain;
    };
    std::vector<Sample> samples;
    const auto record = [&](const Frame& frame, const Options& options, bool share) {
        if (share) overlay.update(frame, options, 1);
        samples.push_back({frame, options, share ? 3 : 0, print(companion, frame, options),
                           print(preview, frame, options)});
    };
    Frame f;
    f.running = f.events = true;
    f.status = L"Live";
    f.channels = 8;
    f.mask = 0x63f;
    f.level = {.95f,.36f,.81f,.56f,.84f,0.f,.96f,.48f,.73f};
    f.accent.fill(.8f);
    record(f, opts, true);
    f.level = {};
    f.level[3] = .83f;
    record(f, opts, true);
    check(samples[0].plain != samples[1].plain && samples[0].captioned != samples[1].captioned,
          "both panels change with the shared image");

    // Leave the overlay on the previous frame. Each changed input below
    // must independently prevent reuse, even with identical geometry.
    Frame next = f;
    next.level[7] = .92f;
    record(next, opts, false);
    next = f;
    next.accent[3] = 0.f;
    record(next, opts, false);
    next = f;
    next.running = false;
    record(next, opts, false);
    next = f;
    next.failed = true;
    record(next, opts, false);
    Options recolored = opts;
    recolored.color = RGB(255, 128, 30);
    record(f, recolored, false);
    f.events = false;
    record(f, opts, false);
    record(f, opts, true);
    f.channels = 2;
    f.mask = 3;
    record(f, opts, false);
    record(f, opts, true);
    // While the edge bars move, the unpositioned layer can stay unchanged.
    // Compare both its reuse on new bars and its removal against cold draws.
    Options edge=opts;
    edge.style=1;
    Frame surround;
    surround.running=surround.events=true;
    surround.channels=8;
    surround.mask=0x63f;
    surround.level={.92f,.68f,.95f,.44f,.21f,0.f,.86f,.88f,.79f};
    surround.accent.fill(.75f);
    record(surround,edge,true);
    surround.level[0]=0.f;
    surround.level[5]=1.f;
    record(surround,edge,true);
    surround.level[8]=.24f;
    record(surround,edge,false);
    record(surround,edge,true);
    surround.level[8]=0.f;
    record(surround,edge,true);
    record(f,opts,true);
    overlay.hide();
    record(f, opts, false); // identical key after the source bitmap was released

    preview.hide();
    companion.hide();
    const auto fresh = open();
    check(EqualRect(&fresh, &bounds) != 0, "fresh panel matches shared layout");
    for (const auto& sample : samples) {
        const auto compare = [&](Visual& panel, const std::vector<DWORD>& cached) {
            SendMessageW(panel.handle(), WM_SYSCOLORCHANGE, 0, 0);
            const auto direct = print(panel, sample.frame, sample.options);
            for (size_t i = 0; i < count; ++i) {
                if (direct[i] == cached[i]) continue;
                // Shared draws round the premultiplied strokes before
                // compositing onto the guides. Fallbacks must be exact.
                for (int shift = 0; shift < 32; shift += 8) {
                    const int a = (direct[i] >> shift) & 255, b = (cached[i] >> shift) & 255;
                    check(std::abs(a-b) <= sample.tolerance, "shared panel matches fresh BGRA pixels");
                }
            }
        };
        compare(companion, sample.captioned);
        compare(preview, sample.plain);
    }
    std::printf("PASS  %zu overlay and panel comparisons, including stale inputs and release\n",
                2 * samples.size());
}

// Keep changing the live image while the second panel is resized or
// repainted. A visible Windows desktop is not required for WM_PRINTCLIENT.
void fittedPanelTests(HWND owner, RECT area) {
    Visual overlay, first, second;
    Options o;
    o.radius=300;
    o.thickness=30;
    o.emphasis=3;
    overlay.show(owner,area,false,o);
    constexpr RECT full{0,0,420,392};
    first.showPreview(owner,full,o);
    second.showPreview(owner,{0,0,396,378},o);
    Image result(full.right,full.bottom);
    const auto snapshot=[&]() {
        std::fill_n(result.data,full.right*full.bottom,0u);
        SendMessageW(first.handle(),WM_PRINTCLIENT,reinterpret_cast<WPARAM>(result.dc),PRF_CLIENT);
        GdiFlush();
        return std::vector<DWORD>(result.data,result.data+full.right*full.bottom);
    };
    Frame f;
    f.running=true; f.channels=8; f.mask=0x63f; f.status=L"Live";
    int frames=0;
    for (int style:{0,1,2}) {
        o.style=style;
        for (bool events:{false,true}) {
            f.events=events;
            for (int i=0;i<8;++i) {
                f.level.fill(0); f.accent.fill(0);
                if (i<7) {
                    f.level[i]=f.accent[i]=1;
                    f.level[8]=.2f+.1f*i;
                    f.level[7]=.87f;
                }
                overlay.update(f,o,1);
                first.update(f,o,1,&overlay);
                second.update(f,o,1,&overlay);
                const auto before=snapshot();
                SendMessageW(first.handle(),WM_SYSCOLORCHANGE,0,0);
                // Retire both source cache entries. The second preview
                // deliberately keeps its reference to the previous tile.
                overlay.hide();
                overlay.show(owner,area,false,o);
                overlay.update(f,o,1);
                first.update(f,o,1,&overlay);
                check(before==snapshot(),"fresh panel has the same guide, cue and caption pixels");
                ++frames;
            }
        }
    }
    o.style=0;
    f.events=false;
    f.level[3]=1.f;
    overlay.update(f,o,1);
    first.update(f,o,1,&overlay);
    const auto right=snapshot();
    f.level={};
    f.level[7]=1.f;
    first.update(f,o,1,&overlay); // the source still shows right
    const auto left=snapshot();
    check(left!=right,"mismatched source cannot present the old direction");
    overlay.hide();
    first.update(f,o,1,&overlay);
    check(left==snapshot(),"detached panel preserves the independent image");
    first.showPreview(owner,{0,0,280,245},o);
    first.showPreview(owner,full,o);
    first.update(f,o);
    check(left==snapshot(),"panel resize preserves current cue");
    std::printf("PASS  %d live fitted panel repaints, stale direction, detach and resize\n",frames);
}

// Optional snapshots use the same isolated, premultiplied overlay pixels as
// the assertions above. No game, audio device or desktop capture is involved.
void eventSnapshots(HWND owner, LONG left) {
    constexpr auto variable = L"TRUONGRADAR_SNAPSHOT_DIR";
    const auto length = GetEnvironmentVariableW(variable, nullptr, 0);
    if (!length) return;
    std::vector<wchar_t> value(length);
    check(GetEnvironmentVariableW(variable, value.data(), length) == length - 1, "read snapshot folder");
    const std::filesystem::path folder(value.data());
    check(std::filesystem::is_directory(folder), "snapshot folder exists");
    const RECT area{left, 0, left + width, height};
    check(!MonitorFromRect(&area, MONITOR_DEFAULTTONULL), "snapshots stay offscreen");
    Image image;
    auto save = [&](const wchar_t* name, int style, int primary, int secondary = -1) {
        Options opts;
        opts.style = style;
        Frame frame;
        frame.running = frame.events = true;
        frame.channels = secondary < 0 ? 2 : 8;
        frame.mask = secondary < 0 ? 3 : 0x63f;
        frame.level[primary] = .91f;
        frame.accent[primary] = .78f;
        if (secondary >= 0) {
            frame.level[secondary] = .57f;
            frame.accent[secondary] = .32f;
        }
        Visual overlay;
        overlay.show(owner, area, false, opts);
        overlay.update(frame, opts, secondary < 0 ? 0 : 1);
        overlayPixels(image, area);
        check(std::any_of(image.data, image.data + width * height, [](DWORD p) { return p >> 24; }),
              "nonempty snapshot");

        BITMAPINFOHEADER info{};
        info.biSize = sizeof(info);
        info.biWidth = width;
        info.biHeight = height;
        info.biPlanes = 1;
        info.biBitCount = 32;
        info.biCompression = BI_RGB;
        info.biSizeImage = width * height * sizeof(DWORD);
        BITMAPFILEHEADER header{};
        header.bfType = 0x4d42;
        header.bfOffBits = sizeof(header) + sizeof(info);
        header.bfSize = header.bfOffBits + info.biSizeImage;
        std::ofstream file(folder / name, std::ios::binary);
        file.write(reinterpret_cast<const char*>(&header), sizeof(header));
        file.write(reinterpret_cast<const char*>(&info), sizeof(info));
        // Composite onto #181818 and write opaque BGRA rows bottom to top.
        DWORD row[width];
        for (int y = height - 1; y >= 0; --y) {
            for (int x = 0; x < width; ++x) {
                const DWORD p = image.data[y * width + x];
                const DWORD gray = ((255 - (p >> 24)) * 24 + 127) / 255;
                row[x] = 0xff000000u | ((p & 0xffffffu) + gray * 0x010101u);
            }
            file.write(reinterpret_cast<const char*>(row), sizeof(row));
        }
        file.close();
        check(file.good(), "write event snapshot");
    };
    save(L"event-arcs.bmp", 0, 7);
    save(L"event-edges.bmp", 1, 7);
    save(L"event-mini.bmp", 2, 6, 3);
    save(L"event-surround.bmp", 0, 0, 4);
}

void windowTests() {
    HWND owner = CreateWindowExW(0, L"STATIC", L"Test owner", 0, 0, 0, 1, 1, HWND_MESSAGE,
                                 nullptr, GetModuleHandleW(nullptr), nullptr);
    check(owner != nullptr, "create message-only owner");
    Visual overlay, companion;
    Options opts;
    const LONG left = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 40;
    const RECT virtualBounds{left, 0, left + 1920, 1080};
    for (bool large : {false, true}) overlayPixelTests(owner, left, large);
    stereoOverlayTests(owner, left);
    eventSnapshots(owner, left);
    statusTests(owner, virtualBounds);
    Frame frame;
    frame.running = true;
    frame.channels = 8;
    frame.level.fill(.8f);
    overlay.show(owner, virtualBounds, false, opts);
    check(overlay.visible(), "show overlay");
    const HWND first = overlay.handle();
    const LONG_PTR needed = WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT;
    check((GetWindowLongPtrW(first, GWL_EXSTYLE) & needed) == needed, "overlay styles");
    check(SendMessageW(first, WM_NCHITTEST, 0, 0) == HTTRANSPARENT, "overlay ignores input");
    check(SendMessageW(first, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE, "no activation");
    for (int i = 0; i < 12; ++i) {
        opts.style = i % 3;
        overlay.update(frame, opts);
        check(overlay.handle() == first && overlay.visible(), "live style changes");
        RECT area{};
        check(GetWindowRect(first, &area) != 0, "read overlay bounds");
        check(area.bottom - area.top < MulDiv(500, GetDpiForWindow(first), 96),
              "bounded alpha surface at the display's DPI");
        overlay.update({}, opts);
    }
    opts.style = 0;
    const RECT screen{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    companion.show(owner, screen, true, opts);
    check(companion.visible(), "show companion");
    const HWND pane = companion.handle();
    const auto style = GetWindowLongPtrW(pane, GWL_STYLE);
    check((style & WS_THICKFRAME) && (style & WS_CAPTION), "resizable companion");
    ValidateRect(pane, nullptr);
    SendMessageW(pane, WM_SETTINGCHANGE, SPI_SETHIGHCONTRAST, 0);
    check(GetUpdateRect(pane, nullptr, FALSE) != 0, "companion repaints on contrast change");
    for (int i = 0; i < 3; ++i) {
        opts.style = i;
        companion.update(frame, opts);
        UpdateWindow(pane);
    }
    RECT current{};
    GetWindowRect(pane, &current);
    SetWindowPos(pane, nullptr, current.left, current.top, 386, 329, SWP_NOZORDER | SWP_NOACTIVATE);
    GetWindowRect(pane, &current);
    panelPixelTests(companion, true);
    Visual preview;
    preview.showPreview(pane, {0,0,width - 3,height - 5}, {});
    panelPixelTests(preview, false);
    // Exceed the small-panel cache limit, then return to the original size.
    preview.showPreview(pane, {0,0,1200,960}, {});
    preview.update(frame, opts);
    UpdateWindow(preview.handle());
    preview.showPreview(pane, {0,0,width,height}, {});
    panelPixelTests(preview, false);
    preview.hide();
    SendMessageW(pane, WM_CLOSE, 0, 0);
    MSG msg{};
    check(!companion.visible() && IsWindow(owner) && overlay.visible(), "independent close");
    check(PeekMessageW(&msg, owner, WM_APP + 7, WM_APP + 7, PM_REMOVE) != 0, "close notice");
    companion.hide();
    companion.show(owner, screen, true, opts);
    RECT restored{};
    GetWindowRect(companion.handle(), &restored);
    check(EqualRect(&current, &restored) != 0, "restore companion bounds");
    companion.hide();
    overlay.hide();
    check(!overlay.visible() && !companion.visible() && !IsWindow(first), "destroy display windows");
    sharedOverlayTests(owner, virtualBounds);
    fittedPanelTests(owner, virtualBounds);
    DestroyWindow(owner);
}
} // namespace

int wmain() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto testDir = std::filesystem::temp_directory_path() /
        (L"TruongRadar-visual-" + std::to_wstring(GetCurrentProcessId()));
    check(SetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR", testDir.c_str()) != 0, "test settings");
    blendTests();
    pixelTests();
    channelToPixelTests();
    windowTests();
    std::filesystem::remove(testDir / L"companion.bin");
    std::filesystem::remove(testDir);
    std::puts("PASS  all layouts, 9 positions, stereo, pause, input transparency, status and window lifecycle");
    return 0;
}
