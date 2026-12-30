#pragma once

// Only the isolated, hosted child runs these checks, after scheduler::end.
#if defined(TRUONGRADAR_SCHEDULER) && defined(TRUONGRADAR_BENCHMARK)
#include "visual.h"
#include "scheduler.h"
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace composition {
inline void check(bool ok, const char* message) {
    if (!ok) {
        if (scheduler::timing.window)
            strcpy_s(scheduler::timing.window->failure,message);
        std::fprintf(stderr, "Composition check failed: %s\n", message);
        std::exit(1);
    }
}

inline void pump() {
    MSG msg{};
    while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
}

inline bool readable(HWND pane) {
    USEROBJECTFLAGS flags{};
    DWORD length{};
    BOOL enabled{};
    return IsWindowVisible(pane) && GetDpiForWindow(pane)==96 &&
        GetUserObjectInformationW(GetProcessWindowStation(),UOI_FLAGS,&flags,sizeof flags,&length) &&
        (flags.dwFlags&WSF_VISIBLE) && SUCCEEDED(DwmIsCompositionEnabled(&enabled)) && enabled;
}

// A client DC or WM_PRINTCLIENT only sees the backing store. Check the
// composited result at two owned client points, without copying a surface.
// Refuse hidden, covered or unreadable points on service desktops.
inline COLORREF sample(HWND pane, POINT point) {
    RECT client{};
    if (!GetClientRect(pane,&client) || !PtInRect(&client,point) ||
        !ClientToScreen(pane,&point)) return CLR_INVALID;
    const auto hit=WindowFromPoint(point);
    DWORD pid{};
    if (!hit || (hit!=pane && !IsChild(pane,hit)) ||
        !GetWindowThreadProcessId(hit,&pid) || pid!=GetCurrentProcessId()) return CLR_INVALID;
    const auto dc=GetDC(nullptr);
    if (!dc) return CLR_INVALID;
    const auto copy=CreateCompatibleDC(dc);
    const auto bitmap=CreateCompatibleBitmap(dc,1,1);
    const auto original=SelectObject(copy,bitmap);
    const auto color=original && BitBlt(copy,0,0,1,1,dc,point.x,point.y,SRCCOPY|CAPTUREBLT) ?
        GetPixel(copy,0,0) : CLR_INVALID;
    if (original) SelectObject(copy,original);
    DeleteObject(bitmap);
    DeleteDC(copy);
    ReleaseDC(nullptr,dc);
    return color;
}

inline bool matches(COLORREF color, bool lit) {
    const int g=GetGValue(color), b=GetBValue(color);
    return lit ? g>145 && b>130 && g>GetRValue(color)+30 : g<125 && b<125;
}

// A click-through overlay does not own the window hit at a cue. Put
// two tiny black test clients behind the cue centers and only sample
// while that exact client is under the point. No game or user window.
struct Targets {
    HWND left{},right{};
    ~Targets() {
        if (left) DestroyWindow(left);
        if (right) DestroyWindow(right);
    }
    void init(int style) {
        const int w=GetSystemMetrics(SM_CXSCREEN), h=GetSystemMetrics(SM_CYSCREEN);
        if (w<1600 || h<1000) return;
        const int x=style==2 ? w-189 : w/2, y=style==2 ? 189 : h/2;
        const int radius=style==2 ? 141 : style==1 ? w/2-23 : 300;
        WNDCLASSW wc{};
        wc.lpfnWndProc=DefWindowProcW;
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.hbrBackground=static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName=L"TruongRadar.OverlayTest";
        check(RegisterClassW(&wc)!=0,"register cue target");
        const auto target=[&](int center) {
            return CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,wc.lpszClassName,nullptr,
                WS_POPUP|WS_VISIBLE,center-4,y-4,9,9,nullptr,nullptr,wc.hInstance,nullptr);
        };
        left=target(x-radius);
        right=target(x+radius);
        check(left && right,"overlay test targets");
    }
    bool verify(int side) {
        if (!left) return false;
        bool available=false;
        char reason[128]="test targets unavailable";
        for (int i=0;i<10;++i) {
            pump();
            if (FAILED(DwmFlush())) break;
            const auto a=sample(left,{4,4}), b=sample(right,{4,4});
            if (a!=CLR_INVALID && b!=CLR_INVALID) {
                available=true;
                if (matches(a,side==7) && matches(b,side==3)) return true;
                sprintf_s(reason,"overlay expected %d, left %06lx right %06lx",side,a,b);
            }
            Sleep(16);
        }
        check(!available,reason);
        return false;
    }
};

inline bool pixels(HWND pane, int side, bool attached, int style, bool caption, bool visible) {
    RECT client{};
    check(GetClientRect(pane,&client)!=FALSE,"preview bounds");
    // A 300 px overlay becomes a 150 px ring in a half-scale preview.
    // A standalone panel fits its ring inside the 23.4 px margin.
    LONG x=(client.right+1)/2, y=(client.bottom+1)/2-(caption?18:0);
    LONG radius=attached ? 150 : std::lround(std::min(300.f,.5f*std::min(client.right,client.bottom)-23.4f));
    if (style==1) {
        radius=attached ? 159 : x-17;
    } else if (style==2) {
        radius=141;
        if (!caption) { x=client.right-189; y=189; }
    }
    // A service desktop can still check what the panel paints. Also
    // verify the actual screen points separately wherever readable.
    const auto dc=GetDC(pane);
    const auto mem=CreateCompatibleDC(dc);
    const auto bitmap=CreateCompatibleBitmap(dc,client.right,client.bottom);
    const auto original=SelectObject(mem,bitmap);
    check(dc && mem && original,"client snapshot allocation");
    SendMessageW(pane,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(mem),PRF_CLIENT);
    const auto l=GetPixel(mem,x-radius,y), r=GetPixel(mem,x+radius,y);
    SelectObject(mem,original);
    DeleteObject(bitmap);
    DeleteDC(mem);
    ReleaseDC(pane,dc);
    check(matches(l,side==7) && matches(r,side==3),"wrong direction in panel bitmap");
    if (!visible) return false;
    bool available=false;
    char reason[128]{};
    // Wait for asynchronous presentation, but never accept a persistent
    // wrong color on a readable client as a missing desktop.
    for (int i=0;i<8;++i) {
        pump();
        if (FAILED(DwmFlush())) break;
        const auto left=sample(pane,{x-radius,y}), right=sample(pane,{x+radius,y});
        if (left!=CLR_INVALID && right!=CLR_INVALID) {
            available=true;
            if (matches(left,side==7) && matches(right,side==3)) return true;
            sprintf_s(reason,"%s expected side %d, left %06lx right %06lx",
                      attached?"shared":"local",side,left,right);
        }
        Sleep(16);
    }
    check(!available,reason);
    return false;
}

// 0 = unavailable, 1 = transitions and client pixels, 2 = also screen pixels.
inline unsigned verify(radar::Visual& overlay, radar::Visual& window,
                       radar::Visual& preview, const radar::Options& opts) {
    check(scheduler::hosted() && scheduler::timing.window,"hosted benchmark child required");
    const bool companion=window.composed(), live=preview.composed();
    if (opts.radius!=300 || opts.thickness!=30) return 0;
    if (!companion && !live) {
        std::fputs("Composition unavailable on this runner.\n",stderr);
        return 0;
    }
    bool visible=live && readable(preview.handle()) && readable(window.handle());
    Targets targets;
    if (visible) targets.init(opts.style);
    radar::Frame f;
    f.running=true;
    f.status=L"Live";
    f.channels=8;
    f.mask=0x63f;
    const auto show=[&](int side, bool attached) {
        f.level={};
        f.accent={};
        if (side>=0) f.level[side]=f.accent[side]=1.f;
        if (attached) overlay.update(f,opts,1);
        window.update(f,opts,0,&overlay);
        preview.update(f,opts,0,&overlay);
        pump();
        check(window.visible() && preview.visible(),"panel hidden during transition");
        if (attached) {
            check((!live || preview.composed()) && (!companion || window.composed()),
                  "projection dropped during directional change");
        } else {
            check(!preview.composed() && !window.composed(),"hidden overlay still projected");
        }
        if (live) visible=pixels(preview.handle(),side,attached,opts.style,false,visible);
        if (companion && attached)
            visible=pixels(window.handle(),side,true,opts.style,true,visible);
        if (visible) visible=targets.verify(attached ? side : -1);
    };
    show(3,true);
    show(7,true);
    show(-1,true);
    show(3,true);
    // Force the smaller client to lose its layer, then require the same
    // direction change and blank frame through the ordinary window DC.
    const auto child=GetWindow(preview.handle(),GW_CHILD);
    if (live && child) {
        check(SetLayeredWindowAttributes(child,0,255,LWA_ALPHA)!=FALSE,"force upload failure");
        show(7,true);
        check(!GetWindow(preview.handle(),GW_CHILD),"retire failed tile");
        show(-1,true);
    }
    show(7,true);
    overlay.hide();
    show(7,false); // Unchanged audio must still detach a retired source.
    show(-1,false);
    show(3,false); // Independent panel drawing remains usable.
    std::fputs(visible ? "Composition transitions and pixels passed.\n" :
                         "Composition transitions passed. Visible samples unavailable.\n",stderr);
    return visible ? 2u : 1u;
}
} // namespace composition
#endif
