// Hosted Windows CI only. Drive the packaged binary through its own native
// controls, with no input injection, shell menu interaction or live source.
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace fs = std::filesystem;
using std::wstring;

static void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

static bool environment(const wchar_t* key, const wchar_t* expected) {
    wchar_t value[64]{};
    const DWORD n=GetEnvironmentVariableW(key,value,ARRAYSIZE(value));
    return n && n<ARRAYSIZE(value) && !wcscmp(value,expected);
}

struct App {
    PROCESS_INFORMATION child{};
    HWND main{};

    ~App() {
        if (!child.hProcess) return;
        if (WaitForSingleObject(child.hProcess,0)==WAIT_TIMEOUT) {
            TerminateProcess(child.hProcess,1);
            WaitForSingleObject(child.hProcess,3000);
        }
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }

    DWORD_PTR send(HWND window, UINT msg, WPARAM w=0, LPARAM l=0) const {
        DWORD pid{};
        require(window && GetWindowThreadProcessId(window,&pid)==child.dwThreadId &&
                pid==child.dwProcessId,"Missing or foreign control");
        DWORD_PTR result{};
        require(SendMessageTimeoutW(window,msg,w,l,SMTO_BLOCK|SMTO_ABORTIFHUNG,5000,&result)!=0,
                "Packaged app did not respond");
        return result;
    }
    wstring text(HWND window) const {
        wchar_t buffer[256]{};
        send(window,WM_GETTEXT,ARRAYSIZE(buffer),reinterpret_cast<LPARAM>(buffer));
        return buffer;
    }
    HWND button(const wchar_t* name) const {
        HWND b{};
        while ((b=FindWindowExW(main,b,L"Button",nullptr)))
            if (text(b)==name) return b;
        std::fwprintf(stderr,L"Missing button '%ls', window '%ls'\n",name,text(main).c_str());
        throw std::runtime_error("Unexpected controls");
    }
    void click(const wchar_t* name) const { send(button(name),BM_CLICK); }

    struct Windows { HWND main{}, overlay{}, companion{}; };
    Windows windows() const {
        Windows found{};
        EnumThreadWindows(child.dwThreadId,[](HWND h, LPARAM data)->BOOL {
            auto& list=*reinterpret_cast<Windows*>(data);
            wchar_t cls[64]{};
            GetClassNameW(h,cls,ARRAYSIZE(cls));
            if (!wcscmp(cls,L"TruongRadar.Main")) list.main=h;
            if (!wcscmp(cls,L"TruongRadar.Display")) {
                if (GetWindowLongPtrW(h,GWL_STYLE)&WS_POPUP) {
                    wchar_t title[128]{};
                    GetWindowTextW(h,title,ARRAYSIZE(title));
                    if (std::wstring_view(title).ends_with(L"Overlay")) list.overlay=h;
                }
                else list.companion=h;
            }
            return TRUE;
        },reinterpret_cast<LPARAM>(&found));
        return found;
    }
    void noDisplays() const {
        const auto d=windows();
        require(!d.overlay && !d.companion,"Unexpected display while paused or waiting");
    }
    void launch(const fs::path& exe, const fs::path& scratch, const wchar_t* profile) {
        STARTUPINFOW startup{};
        startup.cb=sizeof startup;
        startup.dwFlags=STARTF_USESHOWWINDOW;
        startup.wShowWindow=SW_HIDE;
        wstring args=L"\""+exe.wstring()+L"\" --tray";
        require(CreateProcessW(exe.c_str(),args.data(),nullptr,nullptr,FALSE,0,nullptr,
                scratch.c_str(),&startup,&child)!=FALSE,"Cannot launch extracted executable");
        const auto until=GetTickCount64()+15000;
        while (GetTickCount64()<until && WaitForSingleObject(child.hProcess,30)==WAIT_TIMEOUT) {
            main=windows().main;
            if (main && FindWindowExW(main,nullptr,L"Button",nullptr) && text(main).ends_with(L"Paused")) break;
        }
        require(main && text(main).ends_with(L"Paused") && !IsWindowVisible(main),
                "Expected a hidden, paused tray startup");
        button(profile);
        button(L"Start radar");
        button(L"Listen to, MissingGame.exe");
        button(L"Show on, Both");
        noDisplays();
    }
    void quit() const {
        click(L"Settings");
        button(L"Pause key, Off");
        click(L"Quit TruongRadar");
        DWORD code{};
        require(WaitForSingleObject(child.hProcess,10000)==WAIT_OBJECT_0 &&
                GetExitCodeProcess(child.hProcess,&code) && !code,"Unclean exit");
    }
};

int wmain(int argc, wchar_t** argv) try {
    require(argc==3 && environment(L"GITHUB_ACTIONS",L"true") &&
            environment(L"RUNNER_ENVIRONMENT",L"github-hosted"),"Hosted Windows CI only");
    const fs::path exe=argv[1], scratch=argv[2];
    require(exe.is_absolute() && fs::is_regular_file(exe) &&
            !_wcsicmp(exe.filename().c_str(),L"TruongRadar.exe"),"Expected an extracted TruongRadar.exe");
    require(scratch.is_absolute() && scratch.native().size()<4096 && fs::is_directory(scratch) &&
            fs::is_empty(scratch) && SetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR",scratch.c_str()),
            "Expected an absolute empty scratch directory");
    std::ofstream settings(scratch/L"settings.json");
    settings << R"({"version":1,"hotkey":0,"tray":true,"profiles":[{"name":"Fixture","appOnly":true,)"
                R"("source":"MissingGame.exe","identity":"C:\\TruongRadar-CI\\MissingGame.exe","destination":2}]})";
    settings.close();
    require(settings.good(),"Cannot create isolated settings");
    {
        App app;
        app.launch(exe,scratch,L"Profile, Fixture");
        app.click(L"Appearance");
        app.click(L"Status on change");
        app.button(L"Status always");
        app.click(L"Audio source");
        app.button(L"Source, MissingGame.exe");
        app.click(L"Get more directions");
        app.click(L"Back");
        app.click(L"Profiles");
        app.click(L"Rename");
        auto edit=FindWindowExW(app.main,nullptr,L"Edit",nullptr);
        app.send(edit,WM_SETTEXT,0,reinterpret_cast<LPARAM>(L"Saved profile"));
        app.click(L"Save profile");
        app.click(L"Radar");
        app.button(L"Profile, Saved profile");
        const auto action=app.button(L"Start radar");
        app.send(action,BM_CLICK);
        require(app.text(app.main).ends_with(L"Waiting for game audio"),"Missing game did not wait");
        require(app.text(action)==L"Cancel wait","Missing cancellation action");
        app.button(L"Preview, No capture");
        app.noDisplays();
        app.send(action,BM_CLICK);
        require(app.text(app.main).ends_with(L"Paused"),"Cancellation did not pause the radar");
        app.button(L"Start radar");
        app.click(L"Play demo");
        app.click(L"Freeze");
        app.click(L"Try on display");
        const auto d=app.windows();
        require(d.overlay && IsWindowVisible(d.overlay) && d.companion && IsWindowVisible(d.companion) &&
                app.text(d.companion).ends_with(L"Companion") &&
                app.text(app.main).ends_with(L"Demo on display"),"Demo displays missing");
        app.click(L"Stop display demo");
        app.noDisplays();
        app.button(L"Start radar");
        app.quit();
    }
    {
        App app;
        app.launch(exe,scratch,L"Profile, Saved profile");
        app.click(L"Appearance");
        app.button(L"Status always");
        app.quit();
    }
    std::puts("Packaged UI passed: tray startup, five pages, game wait, demo displays, saved profile and restart.");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr,"Packaged UI failed: %s\n",e.what());
    return 1;
}
