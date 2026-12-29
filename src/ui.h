#pragma once
#include "config.h"
#include <algorithm>
#include <commctrl.h>
#include <dwmapi.h>
#include <initguid.h>
#include <oleacc.h>
#include <wrl/client.h>
#include <map>
#include <memory>
#include <shellapi.h>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "oleacc.lib")

namespace radar {
using std::wstring;
using std::vector;
using std::to_wstring;
enum Id {
    Radar=101, Appearance, Source, Profiles, Settings, Action, SourcePick, ProfilePick,
    Style, Mode, Destination, Screen, Screen2, Coverage, Guide, Check, Radius, Width,
    Color, Opacity, Horizontal, Vertical, Contrast, Emphasis, Reduced, Gain, Trail,
    Demo, DemoPlay, Theme, Speed, Shortcut, Login, Tray, NewProfile, DuplicateProfile,
    RenameProfile, RemoveProfile, Reset, ResetStyle, Releases, Repo, Exit, Open, DemoOut,
    BackToRadar, ProfileName, Version, ProfileSave, CancelEdit, SoundPanel, Placement,
    GuideBack, Notes, ControlStatus, SettingsFolder
};
enum class Role { Button, Primary, Nav, Selected, Value, Link, Subtle, Danger };
struct Element {
    wstring text, value, icon;
    RECT rect{};
    Role role{};
};
struct ScreenInfo { RECT rect{}; wstring id, title; bool primary = false; wstring systemName{}; };

inline wstring displayIdentity(const wchar_t* gdiName) {
    // Windows can reassign a display number after a dock or cable change.
    // Prefer its monitor interface path. Some virtual screens expose only GDI.
    DISPLAY_DEVICEW device{sizeof device};
    for (DWORD i=0; EnumDisplayDevicesW(gdiName,i,&device,EDD_GET_DEVICE_INTERFACE_NAME); ++i) {
        if ((device.StateFlags & DISPLAY_DEVICE_ACTIVE) && device.DeviceID[0]) return device.DeviceID;
        device={sizeof device};
    }
    return gdiName;
}

inline vector<ScreenInfo> monitors() {
    vector<ScreenInfo> result;
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR m, HDC, LPRECT, LPARAM param)->BOOL {
        auto& list = *reinterpret_cast<vector<ScreenInfo>*>(param);
        MONITORINFOEXW info{};
        info.cbSize = sizeof info;
        if (GetMonitorInfoW(m,&info)) {
            const bool primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
            const auto r = info.rcMonitor;
            list.push_back({r, displayIdentity(info.szDevice), {}, primary, info.szDevice});
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.primary && !b.primary;
    });
    for (size_t i=0; i<result.size(); ++i) {
        auto& d = result[i];
        d.title = (d.primary ? L"Main" : L"Display " + to_wstring(i + 1)) +
            L" · " + to_wstring(d.rect.right-d.rect.left) + L" × " + to_wstring(d.rect.bottom-d.rect.top);
    }
    return result;
}

inline int choose(HWND owner, RECT bounds, const vector<wstring>& choices, int selected=-1) {
    HMENU menu = CreatePopupMenu();
    for (size_t i=0; i<choices.size(); ++i) {
        wstring text;
        for (wchar_t c : choices[i]) {
            if (c == L'&') text += L'&';
            text += c;
        }
        AppendMenuW(menu, text.empty() ? MF_SEPARATOR :
            MF_STRING | (int(i)==selected ? MF_CHECKED : 0), i+1, text.c_str());
    }
    TPMPARAMS pp{sizeof(TPMPARAMS), bounds};
    const int item = TrackPopupMenuEx(menu, TPM_RETURNCMD|TPM_LEFTALIGN|TPM_RIGHTBUTTON,
                                     bounds.left,bounds.bottom,owner,&pp);
    DestroyMenu(menu);
    return item-1;
}

inline COLORREF mix(COLORREF a, COLORREF b, int pct) {
    auto lerp = [=](int i,int j){ return (i*(100-pct) + j*pct) / 100; };
    return RGB(lerp(GetRValue(a),GetRValue(b)),lerp(GetGValue(a),GetGValue(b)),lerp(GetBValue(a),GetBValue(b)));
}
struct Palette {
    COLORREF bg,rail,panel,stroke,ink,dim,accent,btn,action,paper,hover;
    bool high=false;
    void apply(int theme) {
        constexpr COLORREF themes[] = {
            RGB(113,229,209),RGB(184,197,212),RGB(146,184,218),RGB(162,163,247),
            RGB(95,206,242),RGB(148,213,147),RGB(229,193,153),RGB(202,157,231),
            RGB(247,152,185),RGB(242,199,103)};
        HIGHCONTRASTW hc{sizeof(HIGHCONTRASTW),0,nullptr};
        high = SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof hc,&hc,0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
        if (high) {
            bg=rail=panel=btn=hover=GetSysColor(COLOR_WINDOW);
            ink=dim=accent=stroke=GetSysColor(COLOR_WINDOWTEXT);
            action=GetSysColor(COLOR_HIGHLIGHT); paper=GetSysColor(COLOR_HIGHLIGHTTEXT);
            return;
        }
        accent = themes[theme];
        auto gray = [&](int v){return mix(RGB(v,v,v),accent,theme? 5:0);};
        bg=gray(31); rail=gray(23); panel=gray(37); stroke=gray(59); btn=gray(46); hover=gray(57);
        ink=RGB(243,243,244); dim=RGB(181,182,186); action=theme?accent:RGB(237,237,238); paper=RGB(22,24,25);
    }
};
class Surface {
public:
    HWND hwnd{};
    Palette pal{};
    int dpi=96;
    int screenW=1024,screenH=655;
    std::map<int, Element> elements;
    HWND lastTabStop{};
    std::map<std::pair<int,int>,HFONT> fonts;
    Microsoft::WRL::ComPtr<IAccPropServices> accessibility;
    void describe(int id, const wstring& description) {
        if (!accessibility) return;
        HWND child=GetDlgItem(hwnd,id);
        if (child) accessibility->SetHwndPropStr(child, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
            PROPID_ACC_DESCRIPTION, description.c_str());
    }
    void clearDescription(HWND child) {
        if (accessibility && child)
            accessibility->ClearHwndProps(child,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,&PROPID_ACC_DESCRIPTION,1);
    }
    int hover=0;
    HBRUSH editBrush{};
    int px(int n) const { return MulDiv(n,dpi,96); }
    RECT box(int x,int y,int w,int h)const {return {px(x),px(y),px(x+w),px(y+h)};}
    ~Surface() { clearFonts(); if (editBrush) DeleteObject(editBrush); }
    void clearFonts() {for (auto& f : fonts) DeleteObject(f.second); fonts.clear();}
    void colors(int theme) {
        pal.apply(theme);
        if (editBrush) DeleteObject(editBrush);
        editBrush=CreateSolidBrush(pal.btn);
    }
    HFONT font(int size, int weight=400) {
        auto& f = fonts[{size,weight}];
        if (!f) f=CreateFontW(-px(size),0,0,0,weight==1?400:weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,
                            weight==1?L"Segoe MDL2 Assets":L"Segoe UI");
        return f;
    }
    void text(HDC dc,const wstring& str,RECT rect,COLORREF color,int size=14,int weight=400,
              UINT align=DT_LEFT,bool wrap=false) {
        auto old=SelectObject(dc,font(size,weight));
        SetTextColor(dc,color); SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,str.c_str(),-1,&rect,DT_NOPREFIX|align|(wrap?DT_WORDBREAK:DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS));
        SelectObject(dc,old);
    }
    void fill(HDC dc, RECT rect, COLORREF color) {
        SetDCBrushColor(dc,color);
        FillRect(dc,&rect,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    void panel(HDC dc, RECT rect, COLORREF color, COLORREF border, int radius=9) {
        auto brush=SelectObject(dc,GetStockObject(DC_BRUSH));
        auto pen=SelectObject(dc,GetStockObject(DC_PEN));
        SetDCBrushColor(dc,color); SetDCPenColor(dc,border);
        RoundRect(dc,rect.left,rect.top,rect.right,rect.bottom,px(radius*2),px(radius*2));
        SelectObject(dc,brush); SelectObject(dc,pen);
    }
    static LRESULT CALLBACK hoverProc(HWND h,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
        auto s=reinterpret_cast<Surface*>(data);
        if (msg==WM_MOUSEMOVE && s->hover!=GetDlgCtrlID(h)) {
            TRACKMOUSEEVENT track{sizeof track,TME_LEAVE,h,0}; TrackMouseEvent(&track);
            s->hover=GetDlgCtrlID(h); InvalidateRect(h,nullptr,FALSE);
        } else if (msg==WM_MOUSELEAVE) {
            if (s->hover==GetDlgCtrlID(h)) s->hover=0;
            InvalidateRect(h,nullptr,FALSE);
        } else if (msg==WM_NCDESTROY) {
            if (s->hover==GetDlgCtrlID(h)) s->hover=0;
            RemoveWindowSubclass(h,hoverProc,1);
        }
        return DefSubclassProc(h,msg,w,l);
    }
    void drawButton(const DRAWITEMSTRUCT& di) {
        const int id=static_cast<int>(di.CtlID);
        auto it=elements.find(id);
        if (it==elements.end()) return;
        const auto& e=it->second;
        const bool hot=hover==id, down=(di.itemState&ODS_SELECTED)!=0;
        auto dc=di.hDC; auto r=di.rcItem;
        const bool nav=e.role==Role::Nav||e.role==Role::Selected;
        COLORREF bg=nav?pal.rail:pal.bg;
        fill(dc,r,bg);
        auto ink=pal.ink;
        auto color=pal.btn;
        if (nav) {
            color=e.role==Role::Selected ? pal.btn : bg;
            if (e.role==Role::Selected && pal.high) {color=pal.action; ink=pal.paper;}
            if (e.role==Role::Nav) ink=pal.dim;
        }
        if (e.role==Role::Link) {color=bg; ink=pal.accent;}
        if (e.role==Role::Primary) {color=pal.action; ink=pal.paper;}
        if (e.role==Role::Danger) ink=pal.high?pal.ink:RGB(255,164,153);
        if (e.role==Role::Subtle) ink=pal.dim;
        if (hot||down) color=mix(color,ink,down?17:9);
        const bool focused=(di.itemState & ODS_FOCUS) && !(di.itemState & ODS_NOFOCUSRECT);
        const auto border=focused ? pal.accent : (pal.high ? pal.stroke :
            ((nav||e.role==Role::Link||e.role==Role::Primary)?color:pal.stroke));
        panel(dc,r,color,border,7);
        if (focused) {
            RECT inner=r; InflateRect(&inner,-px(3),-px(3)); DrawFocusRect(dc,&inner);
        }
        if (nav) {
            RECT icon=r; icon.left+=px(12); icon.right=icon.left+px(24);
            text(dc,e.icon,icon,e.role==Role::Selected&&!pal.high?pal.accent:ink,17,1,DT_CENTER);
            r.left+=px(46); text(dc,e.text,r,ink,15,e.role==Role::Selected?600:400);
        } else if (e.role==Role::Value) {
            RECT label=r, val=r, arrow=r;
            label.left+=px(13); label.right=label.left+px(105);
            val.left=label.right; val.right-=px(34);
            arrow.left=arrow.right-px(32);
            if (e.text.empty()) val.left=label.left;
            text(dc,e.text,label,pal.dim,14);
            text(dc,e.value,val,ink,14,600,e.text.empty()?DT_LEFT:DT_RIGHT);
            text(dc,L"\xE70D",arrow,pal.dim,11,1,DT_CENTER);
        } else {
            if (!e.icon.empty()) {
                RECT ic=r; ic.left+=px(9); ic.right=ic.left+px(29);
                text(dc,e.icon,ic,ink,16,1,DT_CENTER);
                r.left+=px(20);
            }
            text(dc,e.text,r,ink,14,600,DT_CENTER);
        }
    }
    void placeControl(HWND control, RECT r) {
        // Dialog keyboard navigation follows sibling order. Reused controls
        // must stay in reading order after page and layout changes.
        if (!control) return;
        const UINT keep=GetWindow(control,GW_HWNDPREV)==lastTabStop?SWP_NOZORDER:0;
        SetWindowPos(control,lastTabStop,r.left,r.top,r.right-r.left,r.bottom-r.top,
                     keep|SWP_NOACTIVATE|SWP_SHOWWINDOW);
        lastTabStop=control;
    }
    void button(int id, RECT r, wstring name, Role role=Role::Button, wstring value={}, wstring glyph={}) {
        wstring access=name+(value.empty()?L"":(name.empty()?L"":L", ")+value);
        if (id==ProfilePick && name.empty()) access=L"Profile, "+value;
        if (id==Demo && name.empty()) access=L"Preview, "+value;
        HWND b=GetDlgItem(hwnd,id);
        if (!b) {
            b=CreateWindowExW(0,L"BUTTON",access.c_str(),WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,
                              0,0,0,0,hwnd,reinterpret_cast<HMENU>(INT_PTR(id)),nullptr,nullptr);
            SetWindowSubclass(b,hoverProc,1,reinterpret_cast<DWORD_PTR>(this));
        } else SetWindowTextW(b,access.c_str());
        elements[id]={name,value,glyph,r,role};
        placeControl(b,r);
        InvalidateRect(b,nullptr,FALSE);
    }
};
}
