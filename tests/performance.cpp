// Opt-in Windows benchmark. No audio devices, capture, recording or input.
// Exercise the production analyzer, trail, layered windows and native panels.
#include "visual.h"
#include "cadence.h"
#include "analysis.h"
#include "signal.h"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <numeric>
#include <source_location>
#include <vector>
#include <roapi.h>
#ifdef TRUONGRADAR_SCHEDULER
#include "scheduler.h"
#include "composition.h"
#endif

namespace {
using namespace radar;
using Clock = std::chrono::steady_clock;
constexpr int sampleRate=48000;
const DWORD cpus=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
void require(bool ok, std::source_location site=std::source_location::current()) {
    if (!ok) {
        const auto error=GetLastError();
#ifdef TRUONGRADAR_SCHEDULER
        if (scheduler::timing.window)
            sprintf_s(scheduler::timing.window->failure,"line %u error %lu",site.line(),error);
#endif
        std::fprintf(stderr,"Benchmark failed at line %u (Windows error %lu)\n",site.line(),error);
        std::exit(1);
    }
}
double cpuTime() {
    FILETIME created{},ended{},kernel{},user{};
    require(GetProcessTimes(GetCurrentProcess(),&created,&ended,&kernel,&user)!=FALSE);
    auto ticks=[](FILETIME value){return (ULONGLONG(value.dwHighDateTime)<<32)|value.dwLowDateTime;};
    return (ticks(kernel)+ticks(user))/10000.;
}
ULONGLONG cycles() {
    ULONGLONG total{};
    require(QueryProcessCycleTime(GetCurrentProcess(),&total)!=FALSE);
    return total;
}
ULONGLONG threadCycles() {
    ULONGLONG total{};
    require(QueryThreadCycleTime(GetCurrentThread(),&total)!=FALSE);
    return total;
}
double milliseconds(Clock::duration d) {
    return std::chrono::duration<double,std::milli>(d).count();
}
void pump() {
    MSG m{};
    while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&m);
}
void checkBounds() {
#ifdef TRUONGRADAR_SCHEDULER
    require(scheduler::hosted() && scheduler::timing.window);
#else
    EnumThreadWindows(GetCurrentThreadId(),[](HWND h,LPARAM)->BOOL {
        require(!IsWindowVisible(h)||!MonitorFromWindow(h,MONITOR_DEFAULTTONULL));
        return TRUE;
    },0);
#endif
}
void wait(Cadence& cadence,Clock::duration& inWait) {
    const HANDLE timer=cadence.handle();
    for (;;) {
        const auto begin=Clock::now();
        const auto wake=MsgWaitForMultipleObjectsEx(1,&timer,3000,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        inWait+=Clock::now()-begin;
        if (wake==WAIT_OBJECT_0) break;
        require(wake==WAIT_OBJECT_0+1);
        pump();
    }
    cadence.advance();
    require(cadence.handle()!=nullptr);
}
// Continuously varying signals, including bass and overlapping transients.
// Synthesis is outside the measured interval. Every PCM sample is analyzed.
std::vector<float> input(int channels) {
    std::vector<float> data(sampleRate*channels);
    for (int i=0;i<sampleRate;++i) {
        for (int j=0;j<channels;++j) {
            const double phase=(i*(j+2)%sampleRate)/double(sampleRate);
            const double freq=channels>2 && j==3?70.:330.+270*j;
            data[i*channels+j]=static_cast<float>(std::sin(i*freq*6.283185307/sampleRate)
                *std::pow(10.,-2.65*phase));
        }
    }
    return data;
}
struct Workload {
    const int channels;
    const int samples;
    const DWORD mask;
    const std::vector<float> pcm;
    Profile p;
    Envelope envelope;
    audio::Analyzer analyzer;
    Visual overlay,window;
    Visual preview;
    HWND host{};
    const RECT panel{0,0,420,392};
    int offset{};
    const RECT area;
    Workload(int count,int hz,int style,int dest,int mode,bool showPreview,RECT bounds,bool large)
        :channels(count), samples(sampleRate/hz),mask(count==1?4:count==2?3:count==6?0x60f:0x63f),pcm(input(count)),
         analyzer(sampleRate,channels,mask),area(bounds) {
        p.mode=mode; p.coverage=1; p.destination=dest; p.view.style=style;
        if (large) {
            p.view.radius=300;
            p.view.thickness=30;
            p.view.emphasis=3;
            p.view.indicator=true;
        }
        if (dest!=1) {
            overlay.show(nullptr,area,false,p.view);
            require(overlay.visible());
        }
        if (dest!=0) {
            window.show(nullptr,area,true,p.view);
            require(window.visible());
        }
        if (showPreview) {
            const int x=area.left+(area.left==0 ? 500 : 0);
            host=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",L"",
                WS_POPUP|WS_CLIPCHILDREN,x,0,panel.right,panel.bottom,
                nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
            require(host!=nullptr);
            ShowWindow(host,SW_SHOWNOACTIVATE);
            preview.showPreview(host,panel,p.view);
            require(preview.visible());
        }
        pump();
        checkBounds();
    }
    ~Workload() {
        preview.hide();
        if (host) DestroyWindow(host);
    }
    void submit(uint64_t now) {
        const float* in=pcm.data()+offset*channels;
        audio::Cues current,peaks;
        require(analyzer.consume(reinterpret_cast<const unsigned char*>(in),samples,
            audio::Encoding::F32,sizeof(float),p.mode,current,peaks));
        offset=(offset+samples)%sampleRate;
        Frame frame;
        frame.running=true; frame.status=L"Live"; frame.channels=channels; frame.mask=mask;
        frame.level=peaks.level;
        frame.accent=peaks.accent;
        frame.side=peaks.side;
        frame=envelope.update(std::move(frame),p,now);
        overlay.update(frame,p.view,p.coverage);
        window.update(frame,p.view,0,&overlay);
        if (host) {
            preview.update(frame,p.view,0,&overlay);
        }
        pump();
    }
};
void run(bool paced,int hz,int seconds,int style,int dest,int mode,int channels,bool preview,RECT area,bool large) {
    Workload work(channels,hz,style,dest,mode,preview,area,large);
    int frame=0;
    auto draw=[&]{work.submit(++frame*1000ull/hz);};
    for (int i=0;i<45;++i) draw();
    checkBounds();
#ifdef TRUONGRADAR_SCHEDULER
    // A hidden or clipped panel can make the final transfer free. Verify
    // that both destinations have a real, fully drawable client area.
    const auto verifyPanels=[&] {
        for (auto* view : {&work.window,&work.preview}) {
            RECT visible{},client{};
            HWND h=view->handle();
            require(IsWindowVisible(h)!=FALSE);
            HDC dc=GetDC(h);
            require(dc!=nullptr);
            const int clip=GetClipBox(dc,&visible);
            ReleaseDC(h,dc);
            require(GetClientRect(h,&client) && !IsRectEmpty(&client));
            require(clip==SIMPLEREGION && EqualRect(&visible,&client));
            if (view->composed()) {
                const auto child=GetWindow(h,GW_CHILD);
                RECT layer{};
                MapWindowPoints(h,nullptr,reinterpret_cast<POINT*>(&client),2);
                require(IsWindowVisible(child) && !IsWindowEnabled(child) && GetWindowRect(child,&layer));
                const int side=style==1 ? 350 : style==2 ? 340 : 337;
                require(layer.left>=client.left && layer.right<=client.right &&
                        layer.top>=client.top && layer.bottom<=client.bottom &&
                        layer.right-layer.left==layer.bottom-layer.top);
                if (large && GetDpiForWindow(h)==96) require(std::abs(layer.right-layer.left-side)<=1);
            }
            if (view->usesBitmapPanel()) {
                const auto child=GetWindow(h,GW_CHILD);
                RECT layer{};
                MapWindowPoints(h,nullptr,reinterpret_cast<POINT*>(&client),2);
                require(IsWindowVisible(child) && GetWindowRect(child,&layer) && EqualRect(&client,&layer));
                const auto styles=GetWindowLongPtrW(child,GWL_EXSTYLE);
                constexpr auto expected=WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE;
                require((styles&expected)==expected);
            }
        }
    };
    verifyPanels();
#endif
    const int count=seconds*hz;
    std::vector<double> wall(count),gap(count);
    Cadence cadence;
    if (paced) require(cadence.start(hz));
    auto previous=Clock::now();
    auto cpu=cpuTime();
    auto workCycles=cycles();
#ifdef TRUONGRADAR_SCHEDULER
    scheduler::begin();
#endif
    const auto start=Clock::now();
    int late=0,longGaps=0;
    Clock::duration inWait{};
    ULONGLONG waitCycles{};
    for (int i=0;i<count;++i) {
        if (paced) {
            // Count thread cycles for wakeup, message dispatch and rearming.
            // The thread is asleep for most of the wall interval.
            const auto before=threadCycles();
            wait(cadence,inWait);
            waitCycles+=threadCycles()-before;
        }
        const auto begin=Clock::now();
        gap[i]=milliseconds(begin-previous);
        if (paced && gap[i]>1500./hz) ++longGaps;
        previous=begin;
        draw();
        wall[i]=milliseconds(Clock::now()-begin);
        if (wall[i]>1000./hz) ++late;
    }
    const double elapsed=milliseconds(Clock::now()-start);
    workCycles=cycles()-workCycles;
    cpu=cpuTime()-cpu;
#ifdef TRUONGRADAR_SCHEDULER
    scheduler::end(cpu,late);
    verifyPanels();
    scheduler::timing.window->composed=work.window.composed()+work.preview.composed();
    // Exercise the fallback outside the timed interval. Applying a fixed
    // alpha to our own layered child prevents another per-pixel upload.
    // The next update must retire it and continue on the parent bitmap.
    if (work.preview.usesBitmapPanel()) {
        const auto parent=work.preview.handle();
        const auto child=GetWindow(parent,GW_CHILD);
        require(SetLayeredWindowAttributes(child,0,255,LWA_ALPHA)!=FALSE);
        Frame update;
        update.running=true;
        update.events=mode==4;
        update.channels=8;
        update.mask=0x63f;
        update.level[7]=.87654f;
        work.preview.update(update,work.p.view);
        pump();
        require(!IsWindow(child) && !GetWindow(parent,GW_CHILD) && work.preview.usesBitmapPanel());
        update.level[7]=0.f;
        work.preview.update(update,work.p.view);
        pump();
        require(!GetWindow(parent,GW_CHILD) && work.preview.usesBitmapPanel());
    }
    scheduler::timing.window->verification=composition::verify(work.overlay,work.window,work.preview,work.p.view);
#endif
    checkBounds();
    const auto mean=std::accumulate(wall.begin(),wall.end(),0.)/count;
    std::sort(wall.begin(),wall.end());
    std::sort(gap.begin(),gap.end());
    const double active=paced?elapsed:count*1000./hz;
    // Unpaced replay reports CPU per frame projected to the target rate.
    // Paced runs use the measured wall interval, including waits.
    // Outside-wait wall time also counts preemption on this thread, but
    // excludes work inside the blocking API and on other threads. Keep
    // this diagnostic separate from process CPU and unscaled cycle counts.
    const auto outside=elapsed-milliseconds(inWait);
    std::printf("%s,%d,%d,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.2f,%d,%ld,%d,%d,%d,"
                "%d,%.4f,%.4f,%.4f,%.4f,%.4f,%d\n",
        paced?"paced":"replay",hz,channels,dest,style,mode,preview?1:0,
        cpu*100./(active*cpus),workCycles/1.e6/count,wall[count/2],wall[count*95/100],
        gap[count*95/100],1000.*count/elapsed,late,area.bottom-area.top,large?1:0,seconds,
        work.window.usesBitmapPanel()+work.preview.usesBitmapPanel(),
        count,elapsed,cpu,mean,outside*100./(active*cpus),waitCycles/1.e6/count,longGaps);
    std::fflush(stdout);
}
}

int wmain(int argc,wchar_t** argv) {
#ifdef TRUONGRADAR_SCHEDULER
    if (const int rc=scheduler::entry(argc,argv);rc>=0) return rc;
    checkBounds();
#endif
    require(SUCCEEDED(RoInitialize(RO_INIT_SINGLETHREADED)));
    const auto dir=std::filesystem::temp_directory_path()/
        (L"TruongRadar-perf-"+std::to_wstring(GetCurrentProcessId()));
    require(std::filesystem::create_directory(dir));
    require(SetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR",dir.c_str())!=FALSE);
    auto arg=[&](int i,int def){return i<argc?_wtoi(argv[i]):def;};
    const int seconds=arg(1,10), hz=arg(2,60);
    const bool paced=arg(3,0)!=0, preview=arg(4,1)!=0;
    const int destination=arg(5,-1), style=arg(6,-1), mode=arg(7,-1), channels=arg(8,0);
    require(seconds>=1 && seconds<=300 && (hz==30||hz==60));
    require(destination>=-1 && destination<3 && style>=-1 && style<3 && mode>=-1 && mode<5);
    require(channels==0||channels==1||channels==2||channels==6||channels==8);
    const int height=arg(9,1080);
    require(height>=720 && height<=4320);
    const bool large=arg(10,0)!=0;
#ifdef TRUONGRADAR_SCHEDULER
    RECT area{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
    require(area.bottom==height && area.right>=920 && area.bottom>=480);
    require(destination==2 && preview && style>=0 && mode>=0 && channels==8 && paced);
#else
    const LONG left=GetSystemMetrics(SM_XVIRTUALSCREEN)+GetSystemMetrics(SM_CXVIRTUALSCREEN)+512;
    RECT area{left,0,left+height*16/9,height};
    require(!MonitorFromRect(&area,MONITOR_DEFAULTTONULL));
#endif
    std::puts("timing,hz,channels,destination,style,response,preview,cpu_pct,mcycles_per_frame,"
              "median_ms,p95_ms,p95_gap_ms,hz_observed,submit_over_budget,height,large,seconds,bitmap_panels,"
              "frames,elapsed_ms,cpu_ms,mean_draw_ms,outside_wait_wall_pct,wait_mcycles_per_frame,gaps_over_1_5_frames");
    for (int count : {1,2,6,8}) if (!channels||count==channels)
        for (int d : {0,1,2}) if (destination<0||d==destination)
            for (int s : {0,1,2}) if (style<0||s==style)
                for (int m : {0,1,2,3,4}) if (mode<0||m==mode)
                    run(paced,hz,seconds,s,d,m,count,preview,area,large);
    std::filesystem::remove(dir/L"companion.bin");
    std::filesystem::remove(dir);
    RoUninitialize();
    return 0;
}
