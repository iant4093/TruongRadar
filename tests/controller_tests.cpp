#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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
    // Menu and sizing loops run without the normal message pump. Timers
    // should hand off cleanly without starting a real audio client here.
    c.live=true;
    c.timer();
    assert(c.cadence.handle() && !KillTimer(h,Timer));
    SendMessageW(h,WM_ENTERMENULOOP,1,0);
    assert(!c.cadence.handle() && KillTimer(h,Timer));
    SendMessageW(h,WM_EXITMENULOOP,1,0);
    assert(c.cadence.handle());
    SendMessageW(h,WM_ENTERSIZEMOVE,0,0);
    assert(!c.cadence.handle() && c.timerInterval==1000u/c.config.rate);
    // A resize must leave an already due tick available even when the
    // next resize arrives before Windows dispatches WM_TIMER.
    Sleep(100);
    SendMessageW(h,WM_SIZE,SIZE_RESTORED,MAKELPARAM(1024,675));
    MSG due{};
    assert(PeekMessageW(&due,h,WM_TIMER,WM_TIMER,PM_REMOVE) && due.hwnd==h && due.wParam==Timer);
    SendMessageW(h,WM_EXITSIZEMOVE,0,0);
    assert(c.cadence.handle() && !c.timerInterval && !KillTimer(h,Timer));
    const LONG away=GetSystemMetrics(SM_XVIRTUALSCREEN)+GetSystemMetrics(SM_CXVIRTUALSCREEN)+200;
    c.companion.show(h,{away,0,away+1280,720},true,c.opts());
    HWND companion=c.companion.handle();
    assert(companion);
    SendMessageW(companion,WM_ENTERSIZEMOVE,0,0);
    assert(c.companionModal && !c.cadence.handle() && KillTimer(h,Timer));
    SendMessageW(companion,WM_EXITSIZEMOVE,0,0);
    assert(c.cadence.handle());
    SendMessageW(companion,WM_ENTERMENULOOP,1,0);
    assert(!c.cadence.handle() && KillTimer(h,Timer));
    c.companion.hide();
    assert(!c.companionModal && c.cadence.handle());
    c.suspended=true; c.timer();
    assert(!c.cadence.handle() && KillTimer(h,Timer));
    c.stop();
    assert(!c.cadence.handle() && !KillTimer(h,Timer));
    for (int width : {810, 1024, 1550}) {
        SetWindowPos(h, nullptr, 0, 0, width, width*2/3, SWP_NOZORDER|SWP_NOACTIVATE);
        for (int page = 0; page < 5; ++page) {
            click(Radar+page);
            assert(c.page == page);
            if (page<2) {
                HWND pane=c.previewPanel.handle();
                assert(pane && GetParent(pane)==h && !(GetWindowLongPtrW(pane,GWL_STYLE)&WS_TABSTOP));
                RECT paneRect{};
                GetWindowRect(pane,&paneRect);
                MapWindowPoints(nullptr,h,reinterpret_cast<POINT*>(&paneRect),2);
                assert(EqualRect(&paneRect,&c.preview));
            } else assert(!c.previewPanel.handle());
            checkButtons(c);
        }
        c.config.readOnly=true;
        click(Settings);
        assert(GetDlgItem(h,SettingsFolder) && !c.notice().empty());
        checkButtons(c);
        c.config.readOnly=false;
        click(Settings);
        assert(!GetDlgItem(h,SettingsFolder));
    }
    click(Appearance);
    c.p().view.style=1; c.layout();
    assert(!GetDlgItem(h,Radius) && !GetDlgItem(h,Placement));
    click(ResetStyle);
    assert(GetDlgItem(h,Radius) && GetDlgItem(h,Placement));
    auto follows=[&](int before,int after) {
        assert(GetWindow(GetDlgItem(h,before),GW_HWNDNEXT)==GetDlgItem(h,after));
    };
    follows(Color,Radius); follows(Radius,Width);
    click(Radar);
    follows(DemoOut,SourcePick); follows(SourcePick,Destination);
    {
        const Profile before=c.p();
        c.p().application=false;
        c.p().device=L"device-id";
        c.p().sourceName=L"Speakers";
        assert(c.source()==L"All apps · Speakers" && c.trayTip().find(c.source())!=wstring::npos);
        c.setResponse(4);
        c.demo=3;
        c.demoPause=0;
        c.layout();
        assert(c.elements.at(Mode).value==L"New sounds" && c.elements.at(Gain).value==L"Standard");
        const auto onset=c.sample();
        assert(onset.events && onset.level[7]>0 && !onset.level[3]);
        c.p().detection=0;
        assert(!c.sample().level[7]);
        c.p().detection=1;
        c.demoPause=1000;
        assert(c.sample().level==Frame{}.level);
        c.setResponse(0);
        c.demo=2;
        constexpr int mapped[]{0,1,2,3,4,6,7};
        constexpr int lateral[]{7,8,3,3,3,7,7};
        for (int coverage : {0,1,2}) {
            c.p().coverage=coverage;
            for (size_t i=0; i<std::size(mapped); ++i) {
                c.demoPause=720*i;
                const auto f=c.sample();
                const int expected=coverage==1?mapped[i]:coverage==0?lateral[i]:8;
                for (int j=0; j<9; ++j) assert((f.level[j]>0)==(j==expected));
            }
        }
        c.demo=0; c.demoPause=0;
        c.p().mode=3;
        c.p().coverage=2;
        c.p().gain=50;
        const auto mixed=example(0,0);
        const auto neutral=c.sample();
        assert(neutral.level[8]==mixed.level[0]*.5f && neutral.accent[8]==mixed.accent[0]);
        for (int i=0; i<8; ++i) assert(!neutral.level[i] && !neutral.accent[i]);
        c.p().coverage=1;
        Frame mono=example(0,1);
        mono.channels=1; mono.mask=4;
        applyProfileCoverage(mono,c.p());
        assert(mono.level[8]==.83f && !mono.level[7]);
        c.demo=sideCheckDemo;
        assert(demos.at(c.demo)==L"Side check");
        c.p().coverage=0;
        c.p().gain=250;
        for (int i=0; i<=4; ++i) {
            c.demoPause=1200*i;
            const auto filtered=c.sample();
            assert((filtered.level[7]>0)==(i%4==0));
            assert((filtered.level[3]>0)==(i%4==2));
            assert(!filtered.level[8]);
            c.p().mode=0;
            const auto unfiltered=c.sample();
            assert(unfiltered.level[7]>0 && unfiltered.level[3]>0);
            c.p().mode=3;
        }
        c.demo=0; c.demoPause=0;
        c.p()=before;
    }
    {
        // A frozen overlapping stereo demo must reflect the selected
        // response without altering gain, persistence or visual emphasis.
        const Profile before=c.p();
        c.demo=3;
        c.p().gain=250;
        c.p().trail=700;
        c.p().view.emphasis=3;
        const auto both=c.sample();
        assert(both.level[3]>0 && both.level[7]>0);
        c.setResponse(3);
        c.layout();
        assert(c.elements.at(Mode).value==L"Clear side");
        const auto right=c.sample();
        assert(right.level[3]>0 && !right.level[7] && !right.accent[7]);

        // Simulate an active stream without opening an audio client.
        c.live=true;
        c.frame=example(0,1);
        c.frame.status=L"Live";
        c.frame.streamId=42;
        c.frame.accent[7]=1;
        c.frame.side=clearSide(c.frame.level,c.frame.accent);
        assert(c.envelope.update(c.frame,c.p(),1000).level[7]>0);
        c.setResponse(-1);
        c.setResponse(3);
        assert(c.frame.level[7]>0 && c.p().mode==3);
        c.setResponse(0);
        assert(c.live && c.frame.running && c.frame.channels==2 && c.frame.mask==3 &&
               c.frame.status==L"Live" && c.frame.streamId==42);
        assert(c.frame.level==Frame{}.level && c.frame.accent==Frame{}.accent && c.frame.side.index<0);
        assert(c.envelope.update(c.frame,c.p(),1001).level==Frame{}.level);
        assert(c.p().gain==250 && c.p().trail==700 && c.p().view.emphasis==3);
        c.stop();
        assert(c.sample().level==both.level);
        c.demo=0;
        c.p()=before;
        c.layout();
    }
    c.p().destination=2; c.layout();
    follows(Screen,Screen2); follows(Screen2,Style);
    c.p().destination=0; c.layout();
    follows(Screen,Style);
    click(Source);
    click(Guide);
    assert(c.guide && GetDlgItem(h, GuideBack));
    click(GuideBack);
    assert(!c.guide);
    std::puts("Checking profile editing and background shortcuts");
    click(Profiles);
    click(NewProfile);
    // A shortcut from the game must leave an unfinished edit in the
    // background, even when the saved game cannot be resolved.
    SetFocus(nullptr);
    SendMessageW(h,WM_HOTKEY,1,0);
    assert(!c.live && !IsWindowVisible(h) && c.input && GetFocus()!=c.input);
    assert(c.trayTip().find(c.note)!=std::wstring::npos && !c.note.empty());
    follows(ProfileName,CancelEdit); follows(CancelEdit,ProfileSave);
    SetWindowTextW(c.input, L"  Test  ");
    click(ProfileSave);
    assert(!c.input && c.config.profiles.size()==2 && c.p().name==L"Test");
    assert(c.trayTip().find(L"Choose a game or app")!=std::wstring::npos);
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
    const auto hardware=c.displays;
    std::puts("Checking missing displays and unresolved sources");
    c.displays={{{0,0,1280,720},L"test",L"Test",true}};
    c.p().monitor=L"removed";
    c.p().companionMonitor=L"test";
    assert(c.indexOf(L"removed",false)==-1 && c.indexOf(L"",true)==0);
    assert(c.indexOf(L"TEST",false)==0);
    click(Action);
    assert(!c.live && !c.capture.frame().running && !c.note.empty());
    click(DemoOut);
    assert(!c.previewOut && !c.overlay.handle() && !c.note.empty());
    assert(c.displayName(false)==L"Choose display");
    c.p().destination=1;
    assert(c.checkDisplays());
    c.p().destination=2;
    c.p().monitor=L"test"; c.p().companionMonitor=L"removed";
    click(DemoOut);
    assert(!c.previewOut && !c.overlay.handle() && !c.companion.handle());
    c.displays=hardware;
    c.p().monitor.clear(); c.p().companionMonitor.clear();
    c.p().destination=0;
    // Starting from a game with an unresolved profile must not surface
    // the controls or block the UI thread in the source picker.
    assert(!IsWindowVisible(h) && c.p().application && c.p().identity.empty());
    c.smoke=false;
    SendMessageW(h,WM_HOTKEY,1,0);
    assert(!IsWindowVisible(h) && !c.live && !c.pid && !c.note.empty());
    c.p().monitor=L"removed";
    SendMessageW(h,WM_HOTKEY,1,0);
    assert(!IsWindowVisible(h) && !c.live && !c.pid && c.note.find(L"display")!=wstring::npos);
    c.p().monitor.clear();
    c.smoke=true;
    std::puts("Checking one-shot wait for a saved game");
    c.enumerateSessions=[]() -> std::vector<App> { throw 1; };
    c.p().identity=L"C:\\Games\\Example.exe";
    c.p().sourceName=L"Example.exe";
    c.p().destination=2;
    SendMessageW(h,WM_HOTKEY,1,0);
    assert(c.waiting && c.live && c.suspended && !c.pid && !IsWindowVisible(h));
    assert(c.gameSearch.valid() && !c.overlay.handle() && !c.companion.handle());
    assert(!c.capture.frame().running && !c.cadence.handle() && c.coverage()==L"No capture");
    assert(c.trayTip().find(L"Waiting for game audio")!=wstring::npos);
    const auto cancelled=c.searchEpoch;
    c.gameSearch.wait();
    SendMessageW(h,WM_HOTKEY,1,0);
    assert(!c.live && !c.waiting && !c.timerInterval && !c.pid);
    c.enumerateSessions=[]() -> std::vector<App> { return {}; };
    click(Action);
    assert(c.waiting && c.searchEpoch!=cancelled && c.gameSearch.valid());
    c.gameSearch.wait(); c.tick();
    assert(c.timerInterval==2000 && c.waiting && !c.pid);
    assert(!c.resolveGame(c.searchEpoch,{{1,L"Example.exe",2,L"C:\\Other\\Example.exe"}}));
    assert(!c.resolveGame(c.searchEpoch,{{1,L"Example.exe",2,c.p().identity},{3,L"Example.exe",4,c.p().identity}}));
    assert(!c.capture.frame().running && !c.companion.handle());
    c.displays.front().rect.right+=100;
    SendMessageW(h,WM_DISPLAYCHANGE,32,MAKELPARAM(1280,720));
    assert(c.waiting && !c.companion.handle());
    SendMessageW(h,WM_POWERBROADCAST,PBT_APMSUSPEND,0);
    assert(!c.waiting && !c.timerInterval && !c.live);
    click(Action);
    c.displays.front().id=L"removed";
    SendMessageW(h,WM_DISPLAYCHANGE,32,0);
    assert(!c.waiting && !c.live);
    c.p().identity.clear(); c.p().sourceName.clear();
    c.p().destination=0;
    std::puts("Checking display demo and pause");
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
    click(DemoPlay);
    assert(c.previewOut && !c.playing && !KillTimer(h,Timer));
    auto still=c.sample();
    click(Appearance);
    click(Contrast);
    assert(c.sample().level==still.level && !c.playing && c.previewOut);
    click(Radar);
    click(DemoPlay);
    assert(c.previewOut && c.playing && c.timerInterval==33);
    c.handle(WM_APP+7,0,0);
    assert(c.p().destination==2 && !c.companion.handle() && c.overlay.handle());
    click(DemoOut);
    assert(!c.previewOut && !c.overlay.handle() && !c.companion.handle());
    std::puts("Checking process identity and app exit");
    // No process exists for this PID. No render stream may ever be opened.
    c.pid=0xffffffffu; c.selectedCreation=1; c.p().destination=0;
    click(Action);
    assert(!c.live && !c.hiddenApp && !c.capture.frame().running && !c.note.empty());
    // A game can exit while all views are hidden and the capture worker is off.
    auto eventName=L"Local\\TruongRadar.ExitTest."+std::to_wstring(GetCurrentProcessId());
    AppHandle exitEvent(CreateEventW(nullptr,TRUE,FALSE,eventName.c_str()));
    assert(exitEvent);
    wchar_t path[32768]{};
    assert(GetModuleFileNameW(nullptr,path,ARRAYSIZE(path)));
    auto command=L"\""+std::wstring(path)+L"\" --exit-event "+eventName;
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION child{};
    assert(CreateProcessW(path,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                          nullptr,nullptr,&startup,&child));
    CloseHandle(child.hThread);
    AppHandle process(child.hProcess);
    FILETIME created{},end{},kernel{},user{};
    assert(GetProcessTimes(process.get(),&created,&end,&kernel,&user));
    const auto childStart=(ULONGLONG(created.dwHighDateTime)<<32)|created.dwLowDateTime;
    assert(!watchApp(child.dwProcessId,childStart+1));
    c.p().identity=path;
    click(Profiles); click(RenameProfile);
    SetWindowTextW(c.input,L"Unfinished profile");
    SendMessageW(h,WM_HOTKEY,1,0);
    assert(c.waiting && !c.pid);
    if (c.pendingEpoch!=c.searchEpoch) {c.gameSearch.wait(); c.tick();}
    c.gameSearch.wait(); c.tick();
    assert(!c.gameSearch.valid() && c.waiting);
    assert(!c.resolveGame(cancelled,{{child.dwProcessId,L"Example",childStart,path}}));
    assert(!c.resolveGame(c.searchEpoch,{{child.dwProcessId,L"Example",childStart+1,path}}));
    assert(c.resolveGame(c.searchEpoch,{{child.dwProcessId,L"Example",childStart,path}}));
    assert(!c.waiting && c.pid==child.dwProcessId && c.selectedCreation==childStart);
    c.tick();
    wchar_t pending[64]{};
    GetWindowTextW(c.input,pending,64);
    assert(c.editing==RenameProfile && std::wstring(pending)==L"Unfinished profile");
    click(CancelEdit); click(Radar);
    assert(c.live && c.suspended && c.hiddenApp && !c.capture.frame().running);
    assert(c.timerInterval==180 && !c.cadence.handle());
    // Simulate notification delivery without bringing anything to the
    // foreground. Restricted desktops can reject event subscriptions.
    if (auto watch=c.foreground.get()) {
        foregroundChanged(watch,EVENT_SYSTEM_FOREGROUND,nullptr,0,0,0,0);
        MSG wake{};
        assert(PeekMessageW(&wake,nullptr,GameForeground,GameForeground,PM_REMOVE));
        assert(!wake.hwnd && wake.wParam==reinterpret_cast<WPARAM>(watch));
        c.tick();
        assert(c.foreground.get()==watch && c.suspended && !c.capture.frame().running);
    }
    assert(SetEvent(exitEvent.get()) && WaitForSingleObject(process.get(),10000)==WAIT_OBJECT_0);
    c.tick();
    assert(!c.live && !c.suspended && !c.hiddenApp && !c.pid && !c.note.empty());
    assert(!c.foreground && !c.timerInterval);
    c.p().identity.clear();
    std::puts("Checking display changes and suspend");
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
    // A held file disallows atomic replacement. Unchanged commands must
    // leave it alone, and a real change must retry once the lock is gone.
    c.smoke=false;
    c.persist();
    assert(c.saved && !c.saveFailed);
    auto pathToSettings=fs::path(dataFolder())/L"settings.json";
    HANDLE lock=CreateFileW(pathToSettings.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                            OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(lock!=INVALID_HANDLE_VALUE);
    c.persist();
    assert(!c.saveFailed);
    c.p().view.indicator=!c.p().view.indicator;
    c.persist();
    assert(c.saveFailed && !c.notice().empty());
    CloseHandle(lock);
    c.persist();
    assert(!c.saveFailed && load()==c.config);
    c.smoke=true;
}

// Render the real, hidden control panel to a private bitmap. The generated
// guide uses a fictional screen, no user profiles and no desktop pixels.
static void snapshots(HINSTANCE instance) {
    wchar_t folder[4096]{};
    const auto length=GetEnvironmentVariableW(L"TRUONGRADAR_SNAPSHOT_DIR",folder,ARRAYSIZE(folder));
    if (!length) return;
    assert(length<ARRAYSIZE(folder));
    constexpr int width=1224, height=812;
    Controller c;
    c.smoke=true;
    c.icon=LoadIconW(instance,MAKEINTRESOURCEW(101));
    assert(c.icon);
    HWND h=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,WindowClass,L"TruongRadar",
        WS_POPUP|WS_CLIPCHILDREN,0,0,width,height,nullptr,nullptr,instance,&c);
    assert(h && !IsWindowVisible(h));
    c.dpi=115;
    c.clearFonts();
    c.displays={{{0,0,1920,1080},L"",L"Main · 1920 × 1080",true}};
    c.registered=true; // preview the default label without registering a key
    const auto render=[&](const wchar_t* name) {
        c.layout();
        checkButtons(c);
        BITMAPINFO info{};
        auto& header=info.bmiHeader;
        header.biSize=sizeof header; header.biPlanes=1;
        header.biWidth=width; header.biHeight=-height;
        header.biBitCount=24; header.biCompression=BI_RGB;
        header.biSizeImage=width*height*3; // row aligned
        void* pixels{};
        HDC dc=CreateCompatibleDC(nullptr);
        HBITMAP bmp=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        assert(dc && bmp && pixels);
        auto previous=SelectObject(dc,bmp);
        c.paint(dc);
        for (const auto& [id,element]:c.elements) {
            DRAWITEMSTRUCT item{};
            item.CtlType=ODT_BUTTON; item.CtlID=id;
            item.itemAction=ODA_DRAWENTIRE;
            item.hwndItem=GetDlgItem(h,id); item.hDC=dc;
            assert(GetClientRect(item.hwndItem,&item.rcItem));
            const int saved=SaveDC(dc);
            SetViewportOrgEx(dc,element.rect.left,element.rect.top,nullptr);
            IntersectClipRect(dc,0,0,item.rcItem.right,item.rcItem.bottom);
            c.drawButton(item);
            RestoreDC(dc,saved);
        }
        GdiFlush();
        BITMAPFILEHEADER file{};
        file.bfType=0x4d42;
        file.bfOffBits=sizeof file+sizeof header;
        file.bfSize=file.bfOffBits+header.biSizeImage;
        std::ofstream out(fs::path(folder)/name,std::ios::binary);
        out.write(reinterpret_cast<const char*>(&file),sizeof file);
        out.write(reinterpret_cast<const char*>(&header),sizeof header);
        out.write(static_cast<const char*>(pixels),header.biSizeImage);
        out.close();
        assert(out.good());
        SelectObject(dc,previous); DeleteObject(bmp); DeleteDC(dc);
    };
    c.p().mode=4;
    c.demo=3;
    render(L"controls-radar.bmp");
    c.page=1; c.p().view.style=1; c.p().view.color=swatches[1];
    c.p().view.thickness=10;
    render(L"controls-edges.bmp");
    c.p().view.style=2; c.p().view.color=swatches[2]; c.p().view.radius=180;
    c.p().application=false; c.p().coverage=1;
    c.demo=2; c.demoPause=4000;
    render(L"controls-mini.bmp");
    c.p()=Profile{}; c.page=2;
    render(L"controls-source.bmp");
    c.guide=true;
    render(L"controls-guide.bmp");
    c.guide=false; c.page=4;
    render(L"controls-settings.bmp");
    c.registered=false;
    assert(!c.live && !c.previewOut && !c.playing && !IsWindowVisible(h));
    DestroyWindow(h);
}

int wmain(int argc, wchar_t** argv) {
    // Keep assertions in the CI log even on hosts without a desktop.
    std::setvbuf(stdout,nullptr,_IONBF,0);
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0,_WRITE_ABORT_MSG|_CALL_REPORTFAULT);
    if (argc==3 && std::wstring(argv[1])==L"--exit-event") {
        AppHandle event(OpenEventW(SYNCHRONIZE,FALSE,argv[2]));
        return event && WaitForSingleObject(event.get(),15000)==WAIT_OBJECT_0 ? 0 : 1;
    }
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
        snapshots(wc.hInstance);
    }
    fs::remove(dir/L"settings.json"); fs::remove(dir/L"companion.bin"); fs::remove(dir);
    RoUninitialize();
    std::puts("PASS  native navigation, layout, profiles, preview and capture lifecycle");
}
