#include "ui.h"
#include "audio.h"
#include "visual.h"
#include "signal.h"
#include "check.h"
#include "cadence.h"

#include <roapi.h>
#include <cwchar>
#include <utility>
#include <chrono>
#include <future>
#include <optional>
#include <type_traits>

namespace radar {
constexpr wchar_t WindowClass[] = L"TruongRadar.Main";
constexpr UINT TrayMessage = WM_APP + 25;
constexpr UINT ShowMain = WM_APP + 26;
constexpr UINT GameForeground = WM_APP + 27;
constexpr UINT Timer = 1;
const vector<wstring> styles{L"Center arcs",L"Screen edges",L"Mini radar"};
const vector<wstring> modes{L"Balanced",L"Quiet",L"Continuous",L"Clear side",L"New sounds"};
const vector<wstring> detectionLevels{L"Strong only",L"Standard",L"Sensitive"};
const vector<wstring> destinations{L"Overlay",L"Separate window",L"Both"};
const vector<wstring> coverages{L"Left and right",L"Speaker map",L"Activity only"};
const vector<wstring> themes{L"Default",L"Graphite",L"Nord",L"Midnight",L"Ocean",L"Forest",L"Mocha",L"Plum",L"Rosé",L"Solar"};
const vector<wstring> demos{L"Mixed sounds",L"Left and right",L"Surround sweep",L"Overlapping sounds",L"Side check"};
const vector<wstring> shortcuts{L"Off",L"Ctrl + Alt + R",L"Ctrl + Shift + F9",L"Alt + Shift + R",L"Ctrl + Alt + F10"};
const vector<wstring> sides{L"Equal",L"Stronger left",L"Stronger right",L"Stronger cue"};
const vector<wstring> swatchNames{L"Mint",L"Sky",L"Amber",L"Coral",L"Lilac",L"White",L"Lime",L"Pink"};
constexpr COLORREF swatches[]{RGB(102,232,206),RGB(95,194,255),RGB(255,198,85),RGB(255,119,91),
                              RGB(187,163,255),RGB(255,255,255),RGB(185,252,85),RGB(255,143,197)};

static int colorIndex(COLORREF c) {
    for (int i=0; i<int(std::size(swatches)); ++i) if (swatches[i]==c) return i;
    return 0;
}

static void openUrl(HWND window,const wchar_t* url) {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(window,L"open",url,nullptr,nullptr,SW_SHOWNORMAL)) <= 32)
        MessageBoxW(window,url,L"Could not open this link",MB_OK|MB_ICONWARNING);
}

// Out-of-context events run on the subscribing UI thread. Defer work to
// the normal loop so an accessibility callback never reenters capture.
static void CALLBACK foregroundChanged(HWINEVENTHOOK subscription,DWORD,HWND,LONG,LONG,DWORD,DWORD) {
    PostThreadMessageW(GetCurrentThreadId(),GameForeground,reinterpret_cast<WPARAM>(subscription),0);
}

class Controller : public Surface {
public:
    Config config;
    std::optional<Config> saved;
    Capture capture;
    AppHandle hiddenApp;
    // Never block the controls on a playback-session scan. A cancelled
    // search may finish later but cannot resume this or another profile.
    std::future<std::vector<App>> gameSearch;
    decltype(&apps) enumerateSessions=apps;
    uint64_t searchEpoch{}, pendingEpoch{};
    bool waiting=false;
    std::unique_ptr<std::remove_pointer_t<HWINEVENTHOOK>,decltype(&UnhookWinEvent)>
        foreground{nullptr,UnhookWinEvent};
    Envelope envelope;
    Visual overlay, companion, previewPanel;
    Cadence cadence;
    UINT timerInterval{};
    bool popup=false, sizing=false, modal=false, companionModal=false;
    Frame frame{};
    vector<ScreenInfo> displays;
    DWORD pid=0;
    ULONGLONG selectedCreation=0;
    int page=0, demo=0, editing=0;
    bool live=false, playing=false, previewOut=false, suspended=false, overlayVisible=false;
    bool smoke=false, registered=false, trayAdded=false, exiting=false, guide=false, reduced=false;
    bool companionClosed=false, saveFailed=false;
    uint64_t demoStart=0, demoPause=0;
    HICON icon{};
    RECT preview{};
    HWND input{};
    wstring note, lastStatus;
    int left=224, content=780, mid=660, end=994, btm=622;
    UINT trayRestart=RegisterWindowMessageW(L"TaskbarCreated");
    Profile& p(){return config.profile();}
    const Profile& p() const {return config.profile();}
    Options opts() {
        Options o=p().view;
        o.reduced |= reduced;
        if (pal.high) {o.color=pal.ink; o.contrast=true;}
        return o;
    }
    int indexOf(const wstring& id, bool second) const {
        if (displays.empty()) return -1;
        if (id.empty()) return (second && displays.size()>1)?1:0;
        for(int i=0;i<int(displays.size());++i)
            if(CompareStringOrdinal(displays[i].id.c_str(),-1,id.c_str(),-1,TRUE)==CSTR_EQUAL) return i;
        return -1;
    }
    wstring displayName(bool second) {
        if (displays.empty()) return L"No display";
        const int i=indexOf(second?p().companionMonitor:p().monitor,second);
        return i<0 ? L"Choose display" : displays[i].title;
    }
    bool checkDisplays() {
        const bool noOverlay=p().destination!=1 && indexOf(p().monitor,false)<0;
        const bool noWindow=p().destination!=0 && indexOf(p().companionMonitor,true)<0;
        if (!noOverlay && !noWindow) return true;
        note=noOverlay?L"Overlay display missing. Choose a display on Radar.":
                       L"Window display missing. Choose a display on Radar.";
        stop();
        return false;
    }
    wstring source() const {
        if (p().application) return p().sourceName.empty()?L"Choose a game or app":p().sourceName;
        return p().device.empty()?L"All apps · Default output":L"All apps · "+p().sourceName;
    }
    wstring status() const {
        if (previewOut) return L"Demo on display";
        if (!live) return L"Paused";
        if (waiting) return L"Waiting for game audio";
        if (suspended) return L"View hidden";
        return frame.status.empty()?L"Connecting…":frame.status;
    }
    const wchar_t* sidebarStatus() const {
        if (previewOut) return L"Demo";
        if (!live) return L"Paused";
        if (waiting) return L"Waiting";
        if (suspended) return L"View hidden";
        if (!frame.running) return L"Waiting";
        return frame.status==L"Waiting for sound" ? L"Quiet" : L"Listening";
    }
    wstring notice() const {
        if (!note.empty()) return note;
        if (config.readOnly) return L"Changes are temporary. See Settings for recovery.";
        if (saveFailed) return L"Could not save changes. Check your settings folder.";
        return {};
    }
    wstring coverage() {
        if (!live) return L"Silent preview";
        if (waiting) return L"No capture";
        if (!frame.running) return L"No signal";
        if (p().coverage==2 || !mappable(frame))
            return L"Activity only";
        if (frame.channels>2 && p().coverage==1) return to_wstring(frame.channels)+L" channels";
        return L"Left and right";
    }
    void bind() {
        if (registered) UnregisterHotKey(hwnd,1);
        registered=false;
        const int i=config.hotkey;
        if (smoke || i==0) return;
        const UINT modifiers[]{0,MOD_CONTROL|MOD_ALT,MOD_CONTROL|MOD_SHIFT,MOD_ALT|MOD_SHIFT,MOD_CONTROL|MOD_ALT};
        const UINT keys[]{0,'R',VK_F9,'R',VK_F10};
        registered=!!RegisterHotKey(hwnd,1,modifiers[i]|MOD_NOREPEAT,keys[i]);
        if (!registered) note=L"Shortcut in use. Choose another in Settings.";
    }
    wstring trayTip() const {
        return L"TruongRadar · "+status()+L"\n"+(!live&&!previewOut&&!note.empty()?note:source());
    }
    void tray(UINT op) {
        if (smoke || (op!=NIM_ADD && !trayAdded)) return;
        NOTIFYICONDATAW ni{sizeof(NOTIFYICONDATAW)};
        ni.hWnd=hwnd; ni.uID=1;
        ni.uFlags=NIF_ICON|NIF_MESSAGE|NIF_TIP;
        ni.uCallbackMessage=TrayMessage; ni.hIcon=icon;
        const auto tip=trayTip();
        wcsncpy_s(ni.szTip,tip.c_str(),_TRUNCATE);
        const bool ok=!!Shell_NotifyIconW(op,&ni);
        if (op==NIM_ADD) trayAdded=ok;
        if (op==NIM_DELETE) trayAdded=false;
    }
    void showMain() {
        ShowWindow(hwnd,IsIconic(hwnd)?SW_RESTORE:SW_SHOW);
        // A hidden tray launch can override the first ShowWindow call.
        // An explicit request to open the controls must still work.
        if (!IsWindowVisible(hwnd)) ShowWindow(hwnd,SW_SHOW);
        SetForegroundWindow(hwnd);
    }
    void trayMenu() {
        POINT point{}; GetCursorPos(&point);
        SetForegroundWindow(hwnd);
        const auto epoch=searchEpoch;
        const bool wasLive=live, wasWaiting=waiting, wasDemo=previewOut;
        int result=choose(hwnd,{point.x,point.y,point.x,point.y},
            {L"Open TruongRadar",waiting?L"Cancel wait":live?L"Pause radar":previewOut?L"Stop demo":L"Start radar",L"",L"Quit"});
        PostMessageW(hwnd,WM_NULL,0,0);
        if (result==0) showMain();
        // Menus pump hotkeys, suspend and display notifications. Never
        // interpret an obsolete pause/cancel command as a fresh start.
        if (result==1 && epoch==searchEpoch && wasLive==live &&
                wasWaiting==waiting && wasDemo==previewOut) command(Action);
        if (result==3) command(Exit);
    }
    void persist() {
        if (smoke || config.readOnly) return;
        WINDOWPLACEMENT placement{sizeof placement};
        if (GetWindowPlacement(hwnd,&placement)) {
            config.left=placement.rcNormalPosition.left; config.top=placement.rcNormalPosition.top;
        }
        config.page=page==4?0:page;
        // Pausing, resuming and playing demos do not need durable writes.
        if (saved && config==*saved) {saveFailed=false; return;}
        saveFailed=!save(config);
        if (!saveFailed) saved=config;
    }
    void windowTimer(UINT interval) {
        // Replacing a timer restarts its countdown. A stream of WM_SIZEs
        // during an interactive resize must not postpone the fallback tick.
        if (interval==timerInterval) return;
        if (timerInterval) KillTimer(hwnd,Timer);
        timerInterval=interval && SetTimer(hwnd,Timer,interval,nullptr)?interval:0;
    }
    void timer() {
        if (waiting) {
            cadence.stop();
            windowTimer(gameSearch.valid()?125:2000);
            return;
        }
        const bool needed=live || (playing && (previewOut || (page<2 && IsWindowVisible(hwnd) && !IsIconic(hwnd))));
        // Windows dispatches modal dialog, menu and resize messages in a
        // separate loop. Only use the precise clock in our own live loop.
        if (live && !suspended && !popup && !sizing && !modal && !companionModal && cadence.start(config.rate)) {
            windowTimer(0);
            return;
        }
        cadence.stop();
        windowTimer(!needed?0:suspended?180:live?std::max(8,1000/config.rate):33);
    }
    void onDeadline() {
        cadence.advance();
        if (!cadence.handle()) windowTimer(1000/config.rate);
        tick();
    }
    void stop(bool lost=false) {
        waiting=false;
        ++searchEpoch;
        // On the next manual start, re-resolve the executable instead of using a stale session.
        if (live && p().application) { pid=0; selectedCreation=0; }
        foreground.reset(); hiddenApp.reset();
        live=playing=previewOut=suspended=overlayVisible=companionClosed=false;
        cadence.stop();
        windowTimer(0);
        if (lost) overlay.captureLost(); else overlay.hide();
        companion.hide(); capture.stop(); envelope={}; frame={};
        demoPause=0; lastStatus.clear();
        tray(NIM_MODIFY);
    }
    bool gameFocused() const {
        DWORD focus{};
        GetWindowThreadProcessId(GetForegroundWindow(),&focus);
        return pid && focus==pid;
    }
    void displaysForRun() {
        if (waiting || (!live && !previewOut) || !checkDisplays()) return;
        const bool overlayWanted=p().destination!=1 && (previewOut || !p().application || gameFocused());
        if (overlayWanted) {
            const auto r=displays[indexOf(p().monitor,false)].rect;
            overlay.show(hwnd,r,false,opts());
            overlayVisible=overlay.handle()!=nullptr;
        } else {overlay.hide(); overlayVisible=false;}
        if (p().destination!=0 && !companionClosed) {
            const auto r=displays[indexOf(p().companionMonitor,true)].rect;
            companion.show(hwnd,r,true,opts());
        } else companion.hide();
        if ((overlayWanted&&!overlayVisible)||(p().destination!=0&&!companionClosed&&!companion.handle())) {
            note=L"Could not create the selected display."; stop();
        }
    }
    void screenChange() {
        auto next=monitors();
        const bool sameScreens=std::equal(displays.begin(),displays.end(),next.begin(),next.end(),
            [](const auto& a,const auto& b) {return a.id==b.id && a.primary==b.primary;});
        displays=std::move(next);
        // Launching in fullscreen can change only the resolution. While
        // waiting there are no active windows to displace on these screens.
        if ((live||previewOut) && !(waiting && sameScreens && !displays.empty())) {
            note=L"Displays changed. Check placement before restarting."; stop();
        }
        layout();
    }
    bool selectSource();
    void start(bool demoOnly, bool allowSetup=true) {
        if (live||previewOut) { stop(); return; }
        if (!checkDisplays()) {
            if (allowSetup && !smoke && (IsIconic(hwnd)||!IsWindowVisible(hwnd))) showMain();
            return;
        }
        if (!demoOnly && p().application) {
            // A session selected before a game restart may have a stale PID.
            if (pid && !p().identity.empty() && !watchApp(pid,selectedCreation)) {
                pid=0;
                selectedCreation=0;
            }
            if (!pid && p().identity.empty()) {
                // A global shortcut during gameplay must never activate the
                // settings window or drop a source picker over another app.
                if (!allowSetup) {
                    note=L"Choose a running game in TruongRadar before using the shortcut.";
                    tray(NIM_MODIFY);
                    return;
                }
                showMain();
                if (!selectSource()) return;
            }
        }
        note.clear(); envelope={}; frame={};
        if (demoOnly) {
            demoStart=GetTickCount64(); demoPause=0; playing=previewOut=true;
        } else {
            playing=false; live=true; suspended=true;
            waiting=p().application && !pid;
            capture.setMode(p().mode,p().detection);
        }
        displaysForRun(); timer(); tick(); tray(NIM_MODIFY);
    }
    bool resolveGame(uint64_t epoch, const std::vector<App>& available) {
        if (!waiting || epoch!=searchEpoch || !live || !p().application) return false;
        const auto found=matchApp(p().identity,available);
        if (!found || !watchApp(found->pid,found->created)) return false;
        pid=found->pid;
        selectedCreation=found->created;
        waiting=false;
        displaysForRun();
        timer();
        layout();
        return live;
    }
    bool pollGame() {
        if (popup || modal || sizing) return false;
        try {
            if (gameSearch.valid()) {
                if (gameSearch.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return false;
                if (pendingEpoch==searchEpoch) {
                    if (resolveGame(pendingEpoch,gameSearch.get())) return true;
                    timer();
                    return false;
                }
                // Ignore both results and exceptions from a cancelled scan.
                gameSearch={};
            }
            pendingEpoch=searchEpoch;
            gameSearch=std::async(std::launch::async,[scan=enumerateSessions]() -> std::vector<App> {
                if (FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED))) return {};
                struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
                return scan();
            });
            timer();
        } catch (...) {
            note=L"Could not check game audio. Choose the running app again.";
            stop(); layout();
        }
        return false;
    }
    void setResponse(int mode, int detection=-1) {
        if (mode<0 || mode>=int(modes.size())) return;
        if (detection<0 || detection>=int(detectionLevels.size())) detection=p().detection;
        if (p().mode==mode && p().detection==detection) return;
        p().detection=detection;
        p().mode=mode;
        capture.setMode(mode,detection);
        envelope={};
        if (live) {
            // Clear old cues immediately, preserving the stream and its status.
            frame.level=frame.accent={};
            frame.side={};
            frame.events=mode==4;
            const auto v=opts();
            overlay.update(frame,v,p().coverage);
            companion.update(frame,v,0,&overlay);
        }
    }
    Frame sample() {
        if (live) return frame;
        const uint64_t ms=playing?GetTickCount64()-demoStart:demoPause;
        auto f=p().mode==4?eventExample(ms,demo):example(ms,demo);
        // Each demo frame is a single instant, so its sides are comparable.
        if (p().mode==3) f.side=clearSide(f.level,f.accent);
        applyProfileCoverage(f,p());
        for (auto& v : f.level) v=std::min(1.f,v*p().gain/100.f);
        return f;
    }
    void tick() {
        if (waiting && !pollGame()) return;
        const bool visible=IsWindowVisible(hwnd) && !IsIconic(hwnd);
        const auto old=frame;
        if (live) {
            if (p().application && p().destination!=1 && gameFocused()!=overlayVisible) displaysForRun();
            if (!live) { layout(); return; }
            // Audio source has a live format and input-status panel of its own.
            const bool anyView=overlayVisible || (visible && (page<2 || (page==2 && !guide)))
                || (companion.visible() && !IsIconic(companion.handle()));
            if (suspended==anyView) {
                suspended=!anyView;
                hiddenApp.reset();
                if (suspended) {capture.stop(); frame={}; envelope={};}
                else if (p().application && (!pid || !selectedCreation)) {
                    note=L"Choose the running app again."; stop(); layout(); return;
                } else capture.start(p().device,p().application?pid:0,p().application?selectedCreation:0);
                timer();
            }
            // Detect app exit even when every view and audio capture are off.
            if (suspended && p().application) {
                if (!hiddenApp) hiddenApp=watchApp(pid,selectedCreation);
                if (!hiddenApp || WaitForSingleObject(hiddenApp.get(),0)!=WAIT_TIMEOUT) {
                    note=L"App closed or unavailable. Start again to reconnect."; stop(); layout(); return;
                }
            }
            // Listen only for the validated game's return. The slow timer
            // remains a fallback for missed notifications and process exit.
            if (!hiddenApp || p().destination==1) foreground.reset();
            else if (!foreground && pid) {
                foreground.reset(SetWinEventHook(EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND,
                    nullptr,foregroundChanged,pid,0,WINEVENT_OUTOFCONTEXT));
                // Focus may have returned between the first check and registration.
                if (foreground && gameFocused())
                    PostThreadMessageW(GetCurrentThreadId(),GameForeground,reinterpret_cast<WPARAM>(foreground.get()),0);
            }
            if (!suspended) {
                frame=envelope.update(capture.frame(),p(),GetTickCount64());
                if (frame.failed) {
                    note=frame.status; stop(true); layout(); return;
                }
            }
        }
        const bool showPanel=visible && page<2 && previewPanel.handle();
        if (live || previewOut || showPanel) {
            const auto v=opts();
            // Use one instant for every view, even if painting the overlay
            // crosses a demo transition. Live audio already has its frame.
            if (live) {
                overlay.update(frame,v,p().coverage); companion.update(frame,v,0,&overlay);
                if (showPanel) previewPanel.update(frame,v,0,&overlay);
            } else {
                auto f=sample();
                if (previewOut) {
                    auto status=std::move(f.status);
                    f.status=L"Visual demo";
                    overlay.update(f,v,p().coverage); companion.update(f,v,0,&overlay);
                    f.status=std::move(status);
                }
                if (showPanel) previewPanel.update(f,v,0,&overlay);
            }
        }
        if (lastStatus!=status() || old.channels!=frame.channels || old.mask!=frame.mask) {
            lastStatus=status();
            tray(NIM_MODIFY);
            if (live && page<2 && elements.contains(Demo)) {
                auto& item=elements.at(Demo);
                item.value=coverage();
                SetWindowTextW(GetDlgItem(hwnd,Demo),(L"Preview, "+item.value).c_str());
                InvalidateRect(GetDlgItem(hwnd,Demo),nullptr,FALSE);
            }
            if (visible) {
                SetWindowTextW(hwnd,(L"TruongRadar  ·  "+lastStatus).c_str());
                InvalidateRect(hwnd,nullptr,FALSE);
            }
        } else if (visible && page<2 && !previewPanel.handle() && (playing || old.level!=frame.level || old.accent!=frame.accent)) {
            InvalidateRect(hwnd,&preview,FALSE);
        }
    }
    void layout();
    void paint(HDC dc);
    void command(int id, bool shortcut=false);
    LRESULT handle(UINT msg, WPARAM w, LPARAM l);
    int menu(int id, const vector<wstring>& names, int selected=-1) {
        RECT r{};
        if (!GetWindowRect(GetDlgItem(hwnd,id),&r)) {
            GetWindowRect(hwnd,&r);
            r.left+=px(220); r.top+=px(100); r.bottom=r.top;
        }
        return choose(hwnd,r,names,selected);
    }
    void label(int id,int y,wstring title,wstring value) {
        button(id,box(mid,y,end-mid,42),title,Role::Value,value);
    }
    void editProfile(int kind);
    void saveProfile();
    void cancelEdit() {
        editing=0;
        if (input) { clearDescription(input); DestroyWindow(input); }
        input=nullptr;
    }
};

static const wchar_t* titles[]{L"Radar",L"Appearance",L"Audio source",L"Profiles",L"Settings"};
static const wchar_t* desc[]{
    L"See where sound is strongest in your mix.",
    L"Adjust how cues look without changing your audio.",
    L"Choose what the radar listens to and how to read it.",
    L"Keep different setups for different games.",
    L"Personalize the control window and startup behavior."};

void Controller::layout() {
    if (!hwnd) return;
    RECT rc{}; GetClientRect(hwnd,&rc);
    if (IsIconic(hwnd) || rc.right<50 || rc.bottom<50) return;
    screenW=MulDiv(rc.right,96,dpi); screenH=MulDiv(rc.bottom,96,dpi);
    const int rail=190;
    left=rail+30; end=screenW-30; btm=screenH-26;
    content=end-left;
    mid=end-std::clamp(content*43/100,325,440);
    preview=box(left+1,147,mid-left-24,btm-147-110);
    if (page<2) {
        previewPanel.showPreview(hwnd,preview,opts());
        previewPanel.update(sample(),opts(),0,&overlay);
    } else if (previewPanel.handle()) previewPanel.hide();
    auto previous=std::move(elements);
    elements.clear();
    lastTabStop=nullptr;
    const int focus=GetDlgCtrlID(GetFocus());
    auto& pr=p(); const auto& v=pr.view;
    const wchar_t* glyphs[]{L"\xE9D9",L"\xE790",L"\xE767",L"\xE8B7",L"\xE713"};
    for (int i=0;i<5;++i) button(Radar+i,box(12,i<4?93+i*48:btm-30,rail-24,41),titles[i],
        page==i?Role::Selected:Role::Nav,L"",glyphs[i]);
    if (page!=3) button(ProfilePick,box(end-196,30,196,38),L"",Role::Value,pr.name);
    if (page<2) {
        const int w=mid-left-22;
        button(Demo,box(left,btm-91,w-113,39),L"",Role::Value,live?coverage():demos[demo]);
        button(DemoPlay,box(mid-126,btm-91,104,39),
               waiting?L"Cancel wait":live?L"Pause":playing?L"Freeze":L"Play demo",Role::Button);
        button(DemoOut,box(left,btm-42,w,42),live?L"Audio source and coverage":previewOut?L"Stop display demo":L"Try on display",Role::Button);
    }
    if (page==0) {
        label(SourcePick,103,L"Listen to",source());
        label(Destination,155,L"Show on",destinations[pr.destination]);
        if (pr.destination!=1) label(Screen,207,L"Overlay",displayName(false));
        if (pr.destination!=0) label(Screen2,pr.destination==2?259:207,L"Window",displayName(true));
        const int y=pr.destination==2?320:268;
        label(Style,y,L"Style",styles[v.style]);
        label(Mode,y+52,L"Response",modes[pr.mode]);
        if (pr.mode==4) label(Gain,y+104,L"Detection",detectionLevels[pr.detection]);
        else label(Gain,y+104,L"Cue strength",to_wstring(pr.gain)+L"%");
        button(Action,box(mid,btm-48,end-mid,48),waiting?L"Cancel wait":live?L"Pause radar":previewOut?L"Stop demo":L"Start radar",
               Role::Primary,L"",live||previewOut?L"\xE769":L"\xE768");
    } else if (page==1) {
        label(Style,103,L"Style",styles[v.style]);
        label(Color,151,L"Cue color",swatchNames[colorIndex(v.color)]);
        if (v.style!=1) label(Radius,199,L"Radius",to_wstring(v.radius)+L" px");
        label(Width,247,L"Thickness",to_wstring(v.thickness)+L" px");
        label(Opacity,295,L"Opacity",to_wstring(v.opacity)+L"%");
        label(Trail,343,L"Persistence",to_wstring(pr.trail)+L" ms");
        label(Emphasis,391,L"Emphasis",sides[v.emphasis]);
        if (v.style!=1) label(Placement,439,L"Position",to_wstring(v.x)+L", "+to_wstring(v.y));
        const int half=(end-mid-10)/2;
        button(Contrast,box(mid,487,half,42),v.contrast?L"Outline on":L"Outline off");
        button(ControlStatus,box(mid+half+10,487,half,42),v.indicator?L"Status always":L"Status on change");
        button(ResetStyle,box(mid,btm-42,half,42),L"Reset style");
        button(BackToRadar,box(mid+half+10,btm-42,half,42),L"Done",Role::Primary);
    } else if (page==2) {
        if (guide) {
            button(GuideBack,box(left,btm-44,145,44),L"Back");
            button(SoundPanel,box(left+155,btm-44,195,44),L"Windows sound");
            button(Check,box(mid,btm-44,end-mid,44),L"Check output channels",Role::Primary);
        } else {
            button(SourcePick,box(left,138,content,48),L"Source",Role::Value,source());
            button(Coverage,box(left,243,content,48),L"Direction",Role::Value,coverages[pr.coverage]);
            button(Guide,box(left,btm-107,(content-12)/2,44),L"Get more directions");
            button(Check,box(left+(content+12)/2,btm-107,(content-12)/2,44),L"Check output channels");
            button(BackToRadar,box(left,btm-46,content,46),L"Back to radar",Role::Primary);
        }
    } else if (page==3) {
        if (editing) {
            if (!input) {
                input=CreateWindowExW(WS_EX_CLIENTEDGE,L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_AUTOHSCROLL,
                    0,0,0,0,hwnd,reinterpret_cast<HMENU>(INT_PTR(ProfileName)),nullptr,nullptr);
                SendMessageW(input,EM_SETLIMITTEXT,40,0);
                SetWindowTextW(input,editing==RenameProfile?pr.name.c_str():L"");
                SendMessageW(input,EM_SETSEL,0,-1);
            }
            RECT r=box(left,149,content,36);
            placeControl(input,r);
            SendMessageW(input,WM_SETFONT,reinterpret_cast<WPARAM>(font(18)),TRUE);
            button(CancelEdit,box(left,209,130,42),L"Cancel");
            button(ProfileSave,box(left+142,209,160,42),L"Save profile",Role::Primary);
        } else {
            button(ProfilePick,box(left,137,content,48),L"Profile",Role::Value,pr.name);
            const int w=(content-30)/4;
            button(NewProfile,box(left,207,w,41),L"New",Role::Primary);
            button(DuplicateProfile,box(left+w+10,207,w,41),L"Duplicate");
            button(RenameProfile,box(left+2*w+20,207,w,41),L"Rename");
            button(RemoveProfile,box(left+3*w+30,207,w,41),L"Delete",Role::Danger);
            button(Reset,box(left,btm-43,180,43),L"Reset this profile",Role::Subtle);
            button(BackToRadar,box(end-180,btm-43,180,43),L"Use profile",Role::Primary);
        }
    } else {
        auto pref=[&](int id,int y,wstring key,wstring val){button(id,box(left,y,content,44),key,Role::Value,val);};
        pref(Theme,108,L"Theme",themes[config.theme]);
        pref(Shortcut,161,L"Pause key",!registered && config.hotkey && !smoke ?
            shortcuts[config.hotkey]+L"  ·  Unavailable" : shortcuts[config.hotkey]);
        pref(Speed,214,L"Refresh rate",to_wstring(config.rate)+L" Hz");
        pref(Reduced,267,L"Motion",v.reduced?L"Reduced":L"Follow Windows");
        pref(Tray,320,L"On close",config.tray?L"Keep in tray":L"Quit");
        pref(Login,373,L"On login",startupEnabled()?L"Start paused in tray":L"Off");
        if (config.readOnly || saveFailed)
            button(SettingsFolder,box(end-195,434,195,42),L"Open settings folder");
        const int w=(content-20)/3;
        button(Repo,box(left,btm-44,w,44),L"Project on GitHub");
        button(Releases,box(left+w+10,btm-44,w,44),L"View releases");
        button(Exit,box(left+2*w+20,btm-44,w,44),L"Quit TruongRadar",Role::Danger);
    }
    for (const auto& [id,e] : previous) if (!elements.contains(id)) {
        HWND old=GetDlgItem(hwnd,id);
        clearDescription(old);
        DestroyWindow(old);
    }
    describe(ProfileName,L"Enter a unique profile name, up to forty characters.");
    describe(Action,waiting?L"Cancel waiting for the saved game. No audio is being captured.":
        live?L"Stop capture and clear the displays.":previewOut?L"End the visual demo and clear the displays.":
        L"Start visualizing the selected playback source. The headset audio stays unchanged.");
    describe(SourcePick,p().application?L"App-only capture includes the selected app and its child processes.":
        L"All applications playing on this output can trigger the radar, including chat.");
    describe(Coverage,L"Only a multichannel output can show separate directions in front or behind. Stereo shows left and right.");
    describe(Mode,L"New sounds points toward sudden increases above background sound. Clear side follows the stronger side. Equal stereo levels give no new direction.");
    describe(Gain,p().mode==4?L"Strong only filters quiet changes. Sensitive includes softer changes. The last item adjusts cue size.":
        L"Adjust the displayed strength of a sound. For fewer cues try New sounds or Clear side.");
    describe(Check,L"Opens an optional speaker test. No sound plays until you choose Play test sounds.");
    describe(ControlStatus,L"Switch between constant overlay status and a brief message on connection changes.");
    describe(DemoOut,live?L"Choose audio source and coverage.":previewOut?L"Close the demo on your display.":
        L"Try a silent overlay or separate window. The preview does not use audio.");
    describe(Emphasis,L"Highlight one side or choose Stronger cue to outline whichever side has a clearly stronger visual cue. Headphone volume stays unchanged.");
    describe(Placement,L"Move the overlay horizontally or vertically. The separate window stays centered.");
    describe(GuideBack,L"For surround, choose an output with separate channels. Check the route using the opt-in tests and compare a familiar scene. Use left and right for stereo.");
    if (focus>0 && !elements.contains(focus) && !editing && GetForegroundWindow()==hwnd)
        SetFocus(GetDlgItem(hwnd,Radar+page));
    SetWindowTextW(hwnd,(L"TruongRadar  ·  "+status()).c_str());
    InvalidateRect(hwnd,nullptr,FALSE);
}

void Controller::paint(HDC dc) {
    RECT client{}; GetClientRect(hwnd,&client);
    fill(dc,client,pal.bg);
    fill(dc,box(0,0,190,screenH),pal.rail);
    fill(dc,box(189,0,1,screenH),pal.stroke);
    DrawIconEx(dc,px(21),px(32),icon,px(31),px(31),0,nullptr,DI_NORMAL);
    text(dc,L"TruongRadar",box(60,28,126,38),pal.ink,17,600);
    text(dc,titles[page],box(left,21,content-200,39),pal.ink,27,600);
    const wchar_t* subtitle=desc[page];
    if (page==0 && p().mode==4) {
        if (!live && demo==3 && p().detection==0)
            subtitle=L"Strong only filters out this quiet hit. Choose Standard to see it.";
        else if (p().coverage==2 || (live && frame.running && !mappable(frame)))
            subtitle=L"A ring marks new sounds. Activity only shows no direction.";
        else if (!live && demo==3)
            subtitle=L"A brief left sound stands out while a steady right sound fades into the background.";
        else if (!live && demo==sideCheckDemo)
            subtitle=L"Watch for left, dark, right, dark. Equal stereo gives no new direction.";
        else
            subtitle=L"Arrows mark sudden increases. Choose Strong only to filter out quieter sounds.";
    } else if (page==0 && !live && demo==sideCheckDemo && p().coverage!=2) {
        subtitle=p().mode==3
            ?L"Watch for left, dark, right, dark. Equal levels keep both sides dark."
            :L"Left and right take turns getting louder. Try Clear side to hide equal levels.";
    } else if (page==0 && p().mode==3) {
        if (p().coverage==2 || (live && frame.running && !mappable(frame)))
            subtitle=L"Clear side filters left and right cues. Activity only stays unchanged.";
        else if (p().coverage==1 && (!live || !frame.running || frame.channels>2))
            subtitle=L"Clear side filters left and right cues. Multichannel speaker maps stay unchanged.";
        else
            subtitle=L"Only the clearer side lights up. Both stay dark when levels are close or very quiet.";
    }
    text(dc,subtitle,box(left,61,content,26),pal.dim,14);
    panel(dc,box(14,btm-144,161,92),pal.panel,pal.stroke);
    const bool active=live&&frame.running&&!suspended;
    panel(dc,box(28,btm-125,9,9),active?pal.accent:pal.dim,pal.rail,5);
    text(dc,sidebarStatus(),box(46,btm-134,116,26),pal.ink,14,600);
    text(dc,live?coverage():L"No capture",box(28,btm-108,132,20),pal.dim,13);
    text(dc,registered?shortcuts[config.hotkey]:L"Shortcut off",box(28,btm-86,132,20),pal.dim,12);
    if (page<2) {
        panel(dc,box(left,103,mid-left-22,btm-103-109),pal.panel,pal.stroke);
        const int width=mid-left-50;
        text(dc,waiting?L"Waiting":live?L"Live preview":L"Silent preview",box(left+15,109,width/2,30),pal.ink,14,600);
        text(dc,live?coverage():L"Demo only",box(left+width/2+12,109,width/2,30),pal.accent,13,600,DT_RIGHT);
        if (!previewPanel.handle()||!IsWindowVisible(hwnd)) drawPreview(dc,preview,sample(),opts(),dpi);
        if (page==0) {
            wstring hint=live?status():previewOut?L"Visual demo only. No audio capture.":
                p().application?L"App capture includes child processes.":L"";
            if (waiting) hint=L"Waiting for one matching game. Open it and play audio, or choose it under Listen to.";
            else if (!live && !previewOut && p().application && !p().identity.empty())
                hint=L"Start now or before launch. The radar waits for your saved game.";
            if (!p().application && !previewOut && (!live || (frame.running && !suspended)))
                hint=L"Chat and notifications can light the radar. Choose your game under Listen to for game audio only.";
            if (live && !suspended && p().application && !gameFocused() && p().destination==0 && frame.running)
                hint=L"Switch to the selected game to see cues.";
            if (const auto message=notice(); !message.empty()) hint=message;
            text(dc,hint,box(mid,btm-97,end-mid,45),pal.dim,13,400,DT_LEFT,true);
        } else if (p().view.style==1) {
            text(dc,L"Bars fit the edges of your display.",box(mid+4,199,end-mid-8,42),pal.dim);
            text(dc,p().view.emphasis==3?L"A brighter outline marks the stronger cue.":L"Use Emphasis to highlight either side.",
                 box(mid+4,439,end-mid-8,42),pal.dim);
        }
    } else if (page==2) {
        if (guide) {
            auto section=[&](int i,const wchar_t* title,const wchar_t* body) {
                const int y=110+101*i;
                text(dc,title,box(left,y,content,27),pal.ink,17,600);
                text(dc,body,box(left,y+34,content,65),pal.dim,14,400,DT_LEFT,true);
            };
            section(0,L"1    Find a surround output",L"To show front and rear cues, the game must send separate speaker channels. Open Windows sound settings to see your devices. A two-channel headset on its own gives left and right.");
            section(1,L"2    Keep your listening preferences",L"An existing mixer can send surround to a stereo headset. Note your original game output first. Choose a discrete speaker layout if the game offers one. Turn off simulated expansion for the test.");
            section(2,L"3    Check the route",L"Choose that output as your source. Run the channel check when ready to play test sounds. Check that a stereo test stays left and right. The game can still send fewer channels.");
            section(3,L"4    Compare in a known scene",L"Use Speaker map only for independent channels. If rear cues appear during stereo playback, switch back to Left and right. Restore the original game output at any time.");
        } else {
            text(dc,L"Playback source",box(left,100,content,28),pal.ink,16,600);
            text(dc,p().application?L"Only the selected app and its child processes. Open a game and play audio to make it appear.":
                 L"All audio on this output can trigger cues, including voice chat and notifications.",
                 box(left,194,content,43),pal.dim,14,400,DT_LEFT,true);
            text(dc,L"Left and right is the default. Speaker map uses separate channels when present. Activity only hides direction.",
                 box(left,302,content,55),pal.dim,14,400,DT_LEFT,true);
            panel(dc,box(left,361,content,113),pal.panel,pal.stroke);
            text(dc,live?status():L"Ready when you are",box(left+18,371,content-36,28),pal.ink,16,600);
            const wstring signal=!live?L"Start from Radar to check your live signal. The visual preview uses no audio.":
                !frame.running?L"Waiting for an audio connection.":
                coverage()+L"  ·  "+to_wstring(frame.channels)+(frame.channels==1?L" input channel":L" input channels");
            text(dc,signal,box(left+18,403,content-36,23),pal.dim);
            text(dc,L"Changing sources pauses capture. Playback and volume stay unchanged.",box(left+18,432,content-36,30),pal.dim,13);
        }
    } else if (page==3) {
        text(dc,editing?L"Profile name":L"Current profile",box(left,101,content,28),pal.ink,16,600);
        if (!editing) {
            panel(dc,box(left,282,content,209),pal.panel,pal.stroke);
            auto row=[&](int line,const wchar_t* title,const wstring& value) {
                const int y=297+36*line;
                text(dc,title,box(left+20,y,160,30),pal.dim);
                text(dc,value,box(left+195,y,content-219,30),pal.ink,15,600,DT_RIGHT);
            };
            row(0,L"Source",source());
            row(1,L"Display",destinations[p().destination]); row(2,L"Appearance",styles[p().view.style]);
            row(3,L"Response",modes[p().mode]); row(4,L"Direction",coverages[p().coverage]);
            const auto hint=!p().application ? L"Every app on this output can trigger cues, including chat and notifications." :
                p().identity.empty() ? L"Choose a running game under Listen to on Radar to save it in this profile." :
                L"Start radar waits for one matching app. If several copies are open, choose one under Listen to.";
            text(dc,hint,box(left,506,content,42),pal.dim,14,400,DT_LEFT,true);
        } else text(dc,L"Use a unique name up to 40 characters long.",box(left,272,content,34),pal.dim);
    } else {
        text(dc,L"TruongRadar  ·  1.0.2",box(left,439,content-205,34),pal.ink,18,600);
        const wchar_t* info=config.readOnly?
            L"Could not read settings.json. Your original file is untouched. To start fresh, quit the app, rename the file in the settings folder and reopen TruongRadar.":
            saveFailed?L"Could not save changes. Make sure the settings folder is writable and has free space.":
            L"Audio stays in memory. No recordings or telemetry. Check each game's rules before use. Updates are manual through GitHub Releases.";
        text(dc,info,box(left,480,content,btm-528),pal.dim,14,400,DT_LEFT,true);
    }
    if (const auto message=notice(); !message.empty() && page!=0 && (page!=4 || !note.empty()))
        text(dc,message,box(left,btm+2,content,23),pal.accent,13,600);
}

bool Controller::selectSource() {
    auto choices=apps();
    auto outputs=devices();
    vector<wstring> names;
    for (auto& a:choices) names.push_back(L"App   ·   "+a.name+L"   ("+to_wstring(a.pid)+L")");
    if (!choices.empty()) names.emplace_back();
    const int firstOutput=int(names.size());
    names.push_back(L"All apps   ·   Follow default output");
    for (auto& d:outputs) names.push_back(L"All apps   ·   "+d.name);
    int i=menu(SourcePick,names);
    if (i<0) return false;
    stop();
    if (i<firstOutput) {
        if (i>=int(choices.size())) return false;
        pid=choices[i].pid; selectedCreation=choices[i].created;
        p().application=true; p().device.clear(); p().sourceName=choices[i].name;
        p().identity=choices[i].identity;
    } else {
        pid=0; p().application=false; p().identity.clear();
        p().device=i==firstOutput?L"":outputs[i-firstOutput-1].id;
        p().sourceName=i==firstOutput?L"":outputs[i-firstOutput-1].name;
    }
    p().coverage=0;
    return true;
}

void Controller::editProfile(int kind) {
    if (kind!=RenameProfile && config.profiles.size()>=32) {note=L"Up to 32 profiles can be saved.";return;}
    editing=kind;
}

void Controller::saveProfile() {
    wchar_t buf[42]{}; GetWindowTextW(input,buf,42);
    wstring name=buf;
    name.erase(0,name.find_first_not_of(L" \t\r\n"));
    if (!name.empty()) name.erase(name.find_last_not_of(L" \t\r\n")+1);
    if (name.empty()) { note=L"Enter a name."; return; }
    for(int i=0;i<int(config.profiles.size());++i) {
        if (editing==RenameProfile&&i==config.active) continue;
        if (_wcsicmp(name.c_str(),config.profiles[i].name.c_str())==0) {
            note=L"That name is already in use."; return;
        }
    }
    if(editing!=RenameProfile) {
        auto next=editing==DuplicateProfile?p():Profile{};
        stop(); pid=0; config.profiles.push_back(next); config.active=int(config.profiles.size())-1;
    }
    p().name=name;
    cancelEdit();
}

void Controller::command(int id, bool shortcut) {
    note.clear();
    if (id>=Radar && id<=Settings) {
        page=id-Radar; guide=false; cancelEdit();
    }
    auto choice=[&](int& field,const vector<wstring>& list) {
        int idx=menu(id,list,field);
        if(idx<0) return false;
        field=idx;
        return true;
    };
    auto numeric=[&](int& field,const vector<int>& values,const wchar_t* suffix) {
        vector<wstring> list; int sel=-1;
        for (int v:values) {
            if (v==field) sel=int(list.size());
            list.push_back(to_wstring(v)+suffix);
        }
        int idx=menu(id,list,sel); if (idx>=0) field=values[idx];
    };
    auto& v=p().view;
    switch(id) {
    case SourcePick: selectSource(); break;
    case ProfilePick: {
        vector<wstring> list;
        for (auto& item:config.profiles) list.push_back(item.name);
        int i=menu(id,list,config.active);
        if (i>=0 && i!=config.active) {stop(); pid=0; config.active=i;}
        break;
    }
    case Action: start(false, !shortcut); break;
    case BackToRadar: page=0; guide=false; break;
    case DemoOut: if (live) page=2; else start(true); break;
    case Demo:
        if (live) {page=2; break;}
        if (choice(demo,demos)) {demoPause=0; demoStart=GetTickCount64(); playing=true;}
        break;
    case DemoPlay:
        if (live) stop();
        else {
            if (playing) demoPause=GetTickCount64()-demoStart;
            else demoStart=GetTickCount64()-demoPause;
            playing=!playing;
        }
        break;
    case Destination:
        if (choice(p().destination,destinations)) {companionClosed=false; displaysForRun();}
        break;
    case Screen:
    case Screen2: {
        const auto choices=displays;
        const bool second=id==Screen2;
        vector<wstring> names{second?L"Automatic · Prefer second display":L"Automatic · Main display",L""};
        for (const auto& d:choices) names.push_back(d.title+L"   "+d.systemName);
        auto& key=id==Screen?p().monitor:p().companionMonitor;
        const auto current=indexOf(key,second);
        const int sel=menu(id,names,key.empty()?0:current<0?-1:current+2);
        // The popup runs a message loop. A monitor may disappear or move
        // in the list before the user picks an item.
        if (sel==0 || (sel>=2 && sel-2<int(choices.size()))) {
            const auto chosen=sel==0?wstring{}:choices[sel-2].id;
            if (indexOf(chosen,second)<0) { note=L"Display disconnected. Choose another display."; break; }
            key=chosen;
            if (id==Screen2) companionClosed=false;
            displaysForRun();
        }
        break;
    }
    case Mode: setResponse(menu(id,modes,p().mode)); break;
    case Style: choice(v.style,styles); break;
    case Radius: numeric(v.radius,{48,64,80,100,120,150,180,220,260,300},L" px"); break;
    case Width: numeric(v.thickness,{2,3,4,5,6,7,8,10,12,16,20,24,30},L" px"); break;
    case Opacity: numeric(v.opacity,{15,25,35,50,60,70,80,90,100},L"%"); break;
    case Trail: numeric(p().trail,{0,60,100,140,180,240,320,500,700},L" ms"); break;
    case Gain: {
        if (p().mode==4) {
            auto list=detectionLevels;
            list.push_back(L"");
            list.push_back(L"Cue strength  ·  "+to_wstring(p().gain)+L"%…");
            const int index=menu(id,list,p().detection);
            if (index>=0 && index<int(detectionLevels.size())) setResponse(4,index);
            if (index!=int(list.size())-1) break;
        }
        numeric(p().gain,{25,50,65,80,90,100,110,125,150,175,200,250},L"%");
        break;
    }
    case Placement: {
        const int sel=menu(id,{L"Horizontal offset",L"Vertical offset",L"Reset position"});
        if(sel==2) {v.x=0; v.y=0;}
        if(sel==0||sel==1) numeric(sel==0?v.x:v.y,{-800,-500,-320,-180,-100,-60,-30,-15,-5,0,5,15,30,60,100,180,320,500,800},L" px");
        break;
    }
    case Color: {
        int next=menu(id,swatchNames,colorIndex(v.color)); if(next>=0) v.color=swatches[next]; break;
    }
    case Contrast: v.contrast=!v.contrast; break;
    case ControlStatus: v.indicator=!v.indicator; break;
    case Reduced: v.reduced=!v.reduced; break;
    case ResetStyle: v={}; p().trail=180; break;
    case Emphasis: choice(v.emphasis,sides); break;
    case Coverage: {
        const auto sel=menu(id,coverages,p().coverage);
        if (sel>=0) {
            if (sel==1 && p().application) {
                MessageBoxW(hwnd,L"App-only capture gives left and right. To check for additional directions, choose an All apps output first. This will include every app on that output.",
                    L"Choose a surround output",MB_OK);
                break;
            }
            if (sel==1 && MessageBoxW(hwnd,
                L"Speaker map shows the channels Windows provides. Some mixers create surround from stereo. Use the channel check and a known game scene before relying on rear cues.\n\nUse speaker map when channels are available?",
                L"Speaker map",MB_OKCANCEL|MB_DEFBUTTON2)!=IDOK) break;
            p().coverage=sel; envelope={};
        }
        break;
    }
    case Guide: guide=true; break;
    case GuideBack: guide=false; break;
    case SoundPanel: openUrl(hwnd,L"ms-settings:sound"); break;
    case Check:
        if (p().application) {
            MessageBoxW(hwnd,L"Choose an All apps output under Source first. The channel check can test a playback device, not another app's private mix.",
                L"Select an output",MB_OK);
            guide=false;
        } else {
            stop();
            checkDirections(hwnd,p().device);
        }
        break;
    case Theme: choice(config.theme,themes); colors(config.theme); break;
    case Shortcut: if (choice(config.hotkey,shortcuts)) bind(); break;
    case Speed: numeric(config.rate,{30,60},L" Hz"); break;
    case Tray: config.tray=!config.tray; break;
    case Login: if (!smoke&&!setStartup(!startupEnabled())) note=L"Windows could not change startup."; break;
    case NewProfile: case DuplicateProfile: case RenameProfile: editProfile(id); break;
    case CancelEdit: cancelEdit(); break;
    case ProfileSave: saveProfile(); break;
    case Reset: case RemoveProfile:
        if (id==RemoveProfile && config.profiles.size()==1) {note=L"Keep at least one profile."; break;}
        if (MessageBoxW(hwnd,id==Reset?L"Restore the current profile's default settings?":L"Delete this profile?",
                        L"TruongRadar",MB_OKCANCEL|MB_DEFBUTTON2)==IDOK) {
            stop(); pid=0;
            if(id==Reset) {auto name=p().name; p()=Profile{}; p().name=name;}
            else {config.profiles.erase(config.profiles.begin()+config.active);config.active=0;}
        }
        break;
    case Releases: openUrl(hwnd,L"https://github.com/iant4093/TruongRadar/releases"); break;
    case SettingsFolder: {
        const auto dir=dataFolder();
        if (dir.empty()) note=L"Settings folder unavailable.";
        else openUrl(hwnd,dir.c_str());
        break;
    }
    case Repo: openUrl(hwnd,L"https://github.com/iant4093/TruongRadar"); break;
    case Exit: DestroyWindow(hwnd); return;
    }
    if (previewOut && !playing) tick();
    timer(); persist(); layout();
    // stop() updates the tray before a replacement profile or source is
    // committed. Refresh the paused tooltip with the final selection.
    if (!live && !previewOut && (id==SourcePick || id==ProfilePick || id==ProfileSave ||
            id==Reset || id==RemoveProfile)) tray(NIM_MODIFY);
    if (!shortcut && editing && input && GetForegroundWindow()==hwnd) SetFocus(input);
}

LRESULT Controller::handle(UINT msg,WPARAM w,LPARAM l) {
    if (msg==trayRestart && trayRestart!=0) {
        tray(NIM_ADD); if (!trayAdded) showMain(); return 0;
    }
    switch (msg) {
    case WM_CREATE: {
        dpi=GetDpiForWindow(hwnd);
        CoCreateInstance(CLSID_AccPropServices,nullptr,CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(accessibility.GetAddressOf()));
        colors(config.theme);
        BOOL dark=TRUE;
        DwmSetWindowAttribute(hwnd,DWMWA_USE_IMMERSIVE_DARK_MODE,&dark,sizeof dark);
        SendMessageW(hwnd,WM_SETICON,ICON_SMALL,reinterpret_cast<LPARAM>(icon));
        BOOL animations=TRUE;
        if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animations,0)) reduced=!animations;
        displays=monitors();
        bind(); tray(NIM_ADD); layout();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto info=reinterpret_cast<MINMAXINFO*>(l);
        const UINT actual=GetDpiForWindow(hwnd);
        RECT min{0,0,MulDiv(931,actual,96),MulDiv(624,actual,96)};
        AdjustWindowRectExForDpi(&min,WS_OVERLAPPEDWINDOW,FALSE,0,actual);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&mi);
        info->ptMinTrackSize={std::min(min.right-min.left,mi.rcWork.right-mi.rcWork.left),
                              std::min(min.bottom-min.top,mi.rcWork.bottom-mi.rcWork.top)};
        return 0;
    }
    case WM_THEMECHANGED: case WM_SYSCOLORCHANGE: case WM_SETTINGCHANGE: {
        BOOL animations=TRUE;
        if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animations,0)) reduced=!animations;
        colors(config.theme);
        if (previewPanel.handle()) SendMessageW(previewPanel.handle(),msg,w,l);
        layout();
        if (previewOut && !playing) tick();
        return 0;
    }
    case WM_DISPLAYCHANGE: screenChange(); return 0;
    case WM_DPICHANGED: {
        dpi=HIWORD(w); clearFonts();
        auto r=reinterpret_cast<RECT*>(l);
        SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);
        layout(); return 0;
    }
    case WM_SHOWWINDOW: case WM_SIZE:
        if (msg==WM_SIZE && w!=SIZE_MINIMIZED) {
            const int fit=std::max(24,std::min({int(GetDpiForWindow(hwnd)),LOWORD(l)*96/931,HIWORD(l)*96/624}));
            if (dpi!=fit) {dpi=fit;clearFonts();}
            layout();
        }
        timer(); break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC out=BeginPaint(hwnd,&ps);
        if (ps.rcPaint.right>ps.rcPaint.left && ps.rcPaint.bottom>ps.rcPaint.top) {
            if (page<2 && EqualRect(&ps.rcPaint,&preview)) drawPreview(out,preview,sample(),opts(),dpi);
            else {
                RECT rc{}; GetClientRect(hwnd,&rc);
                auto dc=CreateCompatibleDC(out);
                auto bitmap=CreateCompatibleBitmap(out,rc.right,rc.bottom);
                if (bitmap && dc) {
                    auto previous=SelectObject(dc,bitmap);
                    paint(dc);
                    BitBlt(out,0,0,rc.right,rc.bottom,dc,0,0,SRCCOPY);
                    SelectObject(dc,previous);
                } else paint(out);
                if (bitmap) DeleteObject(bitmap);
                if (dc) DeleteDC(dc);
            }
        }
        EndPaint(hwnd,&ps); return 0;
    }
    case WM_CTLCOLOREDIT: {
        auto dc=reinterpret_cast<HDC>(w); SetTextColor(dc,pal.ink);SetBkColor(dc,pal.btn);
        return reinterpret_cast<LRESULT>(editBrush);
    }
    case WM_DRAWITEM: drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(l)); return TRUE;
    case WM_COMMAND:
        if (HIWORD(w)==BN_CLICKED && elements.contains(LOWORD(w))) command(LOWORD(w));
        return 0;
    case WM_ENTERMENULOOP: case WM_EXITMENULOOP:
        popup=msg==WM_ENTERMENULOOP; timer(); break;
    case WM_ENTERSIZEMOVE: case WM_EXITSIZEMOVE:
        sizing=msg==WM_ENTERSIZEMOVE; timer(); break;
    case WM_ENABLE: modal=!w; timer(); break;
    case Visual::modalMessage: companionModal=w!=0; timer(); return 0;
    case WM_TIMER: if (w==Timer && timerInterval) tick(); return 0;
    case WM_HOTKEY: if (w==1 && IsWindowEnabled(hwnd)) command(Action,true); return 0;
    case WM_APP+7:
        if (p().destination==2) {companionClosed=true; companion.hide();}
        else stop();
        layout(); return 0;
    case ShowMain: showMain(); return 0;
    case TrayMessage:
        if ((l==WM_LBUTTONUP || l==WM_RBUTTONUP) && IsWindowEnabled(hwnd)) trayMenu();
        return 0;
    case WM_POWERBROADCAST:
        if (w==PBT_APMSUSPEND) {stop(); layout();}
        return TRUE;
    case WM_CLOSE:
        if (config.tray && trayAdded) {ShowWindow(hwnd,SW_HIDE); timer(); persist();}
        else DestroyWindow(hwnd);
        return 0;
    case WM_ENDSESSION: if (w) DestroyWindow(hwnd); return 0;
    case WM_DESTROY:
        exiting=true;
        for (auto& [id,element]:elements) clearDescription(GetDlgItem(hwnd,id));
        clearDescription(input);
        persist(); stop(); previewPanel.hide();
        if (registered) UnregisterHotKey(hwnd,1);
        tray(NIM_DELETE);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,w,l);
}

LRESULT CALLBACK mainProc(HWND window,UINT msg,WPARAM w,LPARAM l) {
    auto c=reinterpret_cast<Controller*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if (msg==WM_NCCREATE) {
        c=static_cast<Controller*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        c->hwnd=window; SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(c));
    }
    if (c) return c->handle(msg,w,l);
    return DefWindowProcW(window,msg,w,l);
}

int run(HINSTANCE instance,const wstring& args) {
    Controller c;
    c.smoke=args==L"--smoke-test";
    const bool test=GetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR",nullptr,0)>0;
    if (!c.smoke) {
        HANDLE mutex=CreateMutexW(nullptr,FALSE,test?L"Local\\TruongRadar.Test":L"Local\\TruongRadar.App");
        if (mutex && GetLastError()==ERROR_ALREADY_EXISTS) {
            HWND open=FindWindowW(WindowClass,nullptr);
            if (open) PostMessageW(open,ShowMain,0,0);
            CloseHandle(mutex);
            return 0;
        }
        c.config=load();
        c.saved=c.config;
        c.page=c.config.page;
    }
    INITCOMMONCONTROLSEX ic{sizeof(ic),ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    c.icon=LoadIconW(instance,MAKEINTRESOURCEW(101));
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc=mainProc; wc.hInstance=instance; wc.hIcon=c.icon; wc.hIconSm=c.icon;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW); wc.lpszClassName=WindowClass;
    if (!RegisterClassExW(&wc)) return 3;
    c.dpi=GetDpiForSystem();
    constexpr DWORD style=WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN;
    RECT work{}; SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    RECT r=c.box(0,0,1024,675);
    AdjustWindowRectExForDpi(&r,style,FALSE,0,c.dpi);
    int width=std::min(r.right-r.left,work.right-work.left);
    int height=std::min(r.bottom-r.top,work.bottom-work.top);
    int x=c.config.left,y=c.config.top;
    RECT title{x,y,x==CW_USEDEFAULT?0:x+160,y==CW_USEDEFAULT?0:y+30};
    if(x==CW_USEDEFAULT || y==CW_USEDEFAULT || !MonitorFromRect(&title,MONITOR_DEFAULTTONULL)) {
        x=work.left+std::max(0L,(work.right-work.left-width)/2);
        y=work.top+std::max(0L,(work.bottom-work.top-height)/2);
    }
    HWND h=CreateWindowExW(0,WindowClass,L"TruongRadar",style,x,y,width,height,nullptr,nullptr,instance,&c);
    if (!h) return 4;
    if (c.smoke) {
        for (int i=0;i<5;++i) {
            c.command(Radar+i);
            if (!GetDlgItem(h,Settings)||!GetDlgItem(h,Radar)) return 5;
        }
        c.command(Radar); c.command(DemoPlay);
        c.tick(); c.command(DemoPlay);
        if (c.live||c.playing||c.previewOut||!GetDlgItem(h,Action)) return 6;
        DestroyWindow(h);
        return 0;
    }
    if (args!=L"--tray" || !c.trayAdded) ShowWindow(h,SW_SHOWNORMAL);
    MSG msg{};
    unsigned pending=0;
    for (;;) {
        // Give both panels and pending input a chance to run after a slow
        // frame. Bound the batch so a busy queue cannot starve the next tick.
        if (pending && PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            --pending;
        } else {
            pending=0;
            HANDLE deadline=c.cadence.handle();
            const DWORD result=MsgWaitForMultipleObjectsEx(deadline?1:0,deadline?&deadline:nullptr,
                INFINITE,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
            if (result==WAIT_FAILED) {
                if (deadline) {
                    c.cadence.stop();
                    c.windowTimer(1000/c.config.rate);
                }
                if (GetMessageW(&msg,nullptr,0,0)<=0) break;
            } else {
                if (deadline && result==WAIT_OBJECT_0) c.onDeadline();
                pending=16;
                continue;
            }
        }
        if (msg.message==WM_QUIT) break;
        if (!msg.hwnd && msg.message==GameForeground) {
            if (c.suspended && c.foreground && msg.wParam==reinterpret_cast<WPARAM>(c.foreground.get())
                    && c.gameFocused()) c.tick();
            continue;
        }
        if (msg.message==WM_KEYDOWN && IsWindowEnabled(h) && (msg.hwnd==h||IsChild(h,msg.hwnd))) {
            if (GetKeyState(VK_CONTROL)<0) {
                if (msg.wParam=='Q') {c.command(Exit);continue;}
                if (msg.wParam==VK_OEM_COMMA) {c.command(Settings);continue;}
                if (msg.wParam>='1'&&msg.wParam<='5') {c.command(Radar+int(msg.wParam-'1'));continue;}
            }
            if (msg.wParam==VK_ESCAPE && c.editing) {c.command(CancelEdit);continue;}
            if (msg.wParam==VK_RETURN) {
                if (msg.hwnd==c.input) {c.command(ProfileSave);continue;}
                if (c.elements.contains(GetDlgCtrlID(msg.hwnd))) {
                    SendMessageW(msg.hwnd,BM_CLICK,0,0); continue;
                }
            }
        }
        if (!IsDialogMessageW(h,&msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    return int(msg.wParam);
}
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR args,int) {
    if (FAILED(RoInitialize(RO_INIT_SINGLETHREADED))) return 1;
    int code=1;
    try { code=radar::run(instance,args); }
    catch (...) { if (wcscmp(args,L"--smoke-test")) MessageBoxW(nullptr,L"TruongRadar could not start.",L"TruongRadar",MB_OK|MB_ICONERROR); }
    RoUninitialize();
    return code;
}
