#include "visual.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>

using namespace radar;
namespace {
constexpr int width = 424, height = 350;

void check(bool value, const char* description) {
    if (!value) {
        std::fprintf(stderr, "FAIL: %s (Win32 error %lu)\n", description, GetLastError());
        std::exit(1);
    }
}

// Exercise the actual Direct2D renderer on a memory DC. Never read the desktop.
struct Image {
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap{};
    HGDIOBJ old{};
    DWORD* data{};
    bool high{};
    DWORD background = 0x101214;
    DWORD foreground{};
    Image() {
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
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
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
        drawPreview(dc, {0, 0, width, height}, frame, opts);
        GdiFlush();
        int count = 0;
        double sumX = 0, sumY = 0;
        for (int i = 0; i < width * height; ++i) {
            const auto pixel = data[i];
            const auto green = (pixel >> 8) & 255;
            const auto red = (pixel >> 16) & 255;
            const bool visible = high ? (pixel & 0xffffff) == foreground
                                      : green > 82 && green > red + 20;
            if (visible) {
                ++count;
                sumX += i % width;
                sumY += i / width;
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
        frame.level[3] = .2f;
        check(bitmap.draw(frame, opts) > loud, "simultaneous quiet right cue");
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
    }
    bitmap.data[0] = 0x123456;
    drawPreview(bitmap.dc, {10, 20, 220, 130}, {}, {});
    GdiFlush();
    check(bitmap.data[0] == 0x123456, "inset preview leaves parent untouched");
}

void windowTests() {
    HWND owner = CreateWindowExW(0, L"STATIC", L"Test owner", 0, 0, 0, 1, 1, HWND_MESSAGE,
                                 nullptr, GetModuleHandleW(nullptr), nullptr);
    check(owner != nullptr, "create message-only owner");
    Visual overlay, companion;
    Options opts;
    const LONG left = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 40;
    const RECT virtualBounds{left, 0, left + 1920, 1080};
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
        check(area.bottom - area.top < 500, "bounded alpha surface");
        overlay.update({}, opts);
    }
    opts.style = 0;
    const RECT screen{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    companion.show(owner, screen, true, opts);
    check(companion.visible(), "show companion");
    const HWND pane = companion.handle();
    const auto style = GetWindowLongPtrW(pane, GWL_STYLE);
    check((style & WS_THICKFRAME) && (style & WS_CAPTION), "resizable companion");
    for (int i = 0; i < 3; ++i) {
        opts.style = i;
        companion.update(frame, opts);
        UpdateWindow(pane);
    }
    RECT current{};
    GetWindowRect(pane, &current);
    SetWindowPos(pane, nullptr, current.left, current.top, 386, 329, SWP_NOZORDER | SWP_NOACTIVATE);
    GetWindowRect(pane, &current);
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
    DestroyWindow(owner);
}
} // namespace

int wmain() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto testDir = std::filesystem::temp_directory_path() /
        (L"TruongRadar-visual-" + std::to_wstring(GetCurrentProcessId()));
    check(SetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR", testDir.c_str()) != 0, "test settings");
    pixelTests();
    windowTests();
    std::filesystem::remove(testDir / L"companion.bin");
    std::filesystem::remove(testDir);
    std::puts("PASS  all layouts, 9 positions, stereo, pause, input transparency and window lifecycle");
    return 0;
}
