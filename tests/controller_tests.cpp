#include <cassert>
#include <cstdio>
#include <filesystem>
#define wWinMain testEntryPoint
#include "../src/main.cpp"
#undef wWinMain

using namespace radar;
namespace fs = std::filesystem;

static void checkButtons(Controller& c) {
    RECT bounds{};
    GetClientRect(c.hwnd, &bounds);
    for (const auto& [id, button] : c.elements) {
        const auto r = button.rect;
        assert(GetDlgItem(c.hwnd, id) && !IsRectEmpty(&r));
        assert(r.left >= 0 && r.top >= 0 && r.right <= bounds.right && r.bottom <= bounds.bottom);
        for (const auto& [other, item] : c.elements) {
            RECT overlap{};
            assert(other == id || !IntersectRect(&overlap,&r,&item.rect));
        }
    }
}

static void exercise(Controller& c) {
    const auto h = c.hwnd;
    // Exercise the window procedure with the same command IDs used by the
    // real native buttons. Do not read the user's preferences or open audio.
    auto click = [&](int id) {
        HWND button = GetDlgItem(h, id);
        assert(button);
        SendMessageW(button, BM_CLICK, 0, 0);
    };
    for (int width : {810, 1024, 1550}) {
        SetWindowPos(h, nullptr, 0, 0, width, width*2/3, SWP_NOZORDER|SWP_NOACTIVATE);
        for (int page = 0; page < 5; ++page) {
            click(Radar+page);
            assert(c.page == page);
            checkButtons(c);
        }
    }
    click(Source);
    click(Guide);
    assert(c.guide && GetDlgItem(h, GuideBack));
    click(GuideBack);
    assert(!c.guide);
    click(Profiles);
    click(NewProfile);
    SetWindowTextW(c.input, L"  Test  ");
    click(ProfileSave);
    assert(!c.input && c.config.profiles.size()==2 && c.p().name==L"Test");
    click(RenameProfile);
    SetWindowTextW(c.input, L"Default");
    click(ProfileSave);
    assert(c.editing && !c.note.empty());
    click(CancelEdit);
    click(DuplicateProfile);
    SetWindowTextW(c.input, L"Second");
    click(ProfileSave);
    assert(c.config.profiles.size()==3 && c.p().name==L"Second");
    click(Radar);
    click(DemoPlay);
    assert(c.playing && !c.live && !c.capture.frame().running);
    click(DemoPlay);
    assert(!c.playing);
    c.p().destination = 2;
    c.layout();
    checkButtons(c);
    click(DemoOut);
    assert(c.previewOut && c.overlay.handle() && c.companion.handle());
    assert(!c.capture.frame().running);
    c.handle(WM_APP+7,0,0);
    assert(c.p().destination==2 && !c.companion.handle() && c.overlay.handle());
    click(DemoOut);
    assert(!c.previewOut && !c.overlay.handle() && !c.companion.handle());
    // No process exists for this PID. No render stream may ever be opened.
    c.pid=0xffffffffu; c.selectedCreation=1; c.p().destination=0;
    click(Action);
    assert(c.suspended && !c.capture.frame().running);
    click(Action);
    assert(!c.live && !c.suspended);
    // A display change or suspend must tear down all cues. Resuming must
    // never implicitly restore capture, including while using the demo.
    click(DemoOut);
    assert(c.previewOut && c.overlay.handle());
    SendMessageW(h,WM_DISPLAYCHANGE,32,0);
    assert(!c.live && !c.previewOut && !c.overlay.handle());
    click(DemoOut);
    assert(c.previewOut && c.overlay.handle());
    SendMessageW(h,WM_POWERBROADCAST,PBT_APMSUSPEND,0);
    SendMessageW(h,WM_POWERBROADCAST,PBT_APMRESUMEAUTOMATIC,0);
    assert(!c.live && !c.previewOut && !c.overlay.handle() && !c.capture.frame().running);
    click(Appearance);
    click(ControlStatus);
    assert(c.p().view.indicator);
    assert(save(c.config) && load().profile().view.indicator);
    c.p().view.style=2; click(ResetStyle);
    assert(c.p().view.style==0 && !c.p().view.indicator);
    assert(save(c.config));
    assert(load().profile().name==L"Second");
}

int wmain() {
    if (FAILED(RoInitialize(RO_INIT_SINGLETHREADED))) return 1;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto dir=fs::temp_directory_path()/(L"TruongRadar-test-"+std::to_wstring(GetCurrentProcessId()));
    if (!SetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR", dir.c_str())) return 2;
    {
        Controller c;
        c.smoke=true;
        INITCOMMONCONTROLSEX init{sizeof init,ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&init);
        WNDCLASSW wc{};
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpfnWndProc=mainProc;
        wc.lpszClassName=WindowClass;
        assert(RegisterClassW(&wc));
        HWND h=CreateWindowExW(0,WindowClass,L"TruongRadar tests",WS_OVERLAPPEDWINDOW,
            0,0,1050,760,nullptr,nullptr,wc.hInstance,&c);
        assert(h);
        exercise(c);
        DestroyWindow(h);
    }
    fs::remove(dir/L"settings.json"); fs::remove(dir/L"companion.bin"); fs::remove(dir);
    RoUninitialize();
    std::puts("PASS  native navigation, layout, profiles, preview and capture lifecycle");
}
