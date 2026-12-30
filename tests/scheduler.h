#pragma once

// Separate opt-in benchmark on a disposable hosted runner. The observer
// consumes kernel events in memory so its own CPU is never in the workload.
#ifdef TRUONGRADAR_SCHEDULER
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace scheduler {
struct Window {
    LARGE_INTEGER first, last;
    double cpu;
    int late;
    unsigned composed, verification;
    char failure[128];
};

// Only the two processes for this case know the random mapping name.
// The parent reads it only after the child has exited.
struct Mapping {
    HANDLE handle{};
    Window* window{};
    bool open(const wchar_t* name, bool create) {
        handle = create ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Window), name)
                        : OpenFileMappingW(FILE_MAP_WRITE, FALSE, name);
        if (!handle || (create && GetLastError() == ERROR_ALREADY_EXISTS)) return false;
        window = static_cast<Window*>(MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, sizeof(Window)));
        return window != nullptr;
    }
    ~Mapping() {
        if (window) UnmapViewOfFile(window);
        if (handle) CloseHandle(handle);
    }
};
inline Mapping timing;
inline void begin() {
    if (timing.window) QueryPerformanceCounter(&timing.window->first);
}
inline void end(double cpu, int late) {
    if (!timing.window) return;
    QueryPerformanceCounter(&timing.window->last);
    timing.window->cpu = cpu;
    timing.window->late = late;
}

struct Ledger {
    // Classic Thread provider. Thread/Start begins with PID, TID. CSwitch
    // (opcode 36) begins with incoming TID, outgoing TID on both platforms.
    static constexpr GUID provider{0x3d6fa8d1,0xfe05,0x11d0,{0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
    struct Thread { ULONG id; LONGLONG since; bool active; };
    struct Slice { LONGLONG in, out; size_t index; };
    DWORD process{}, primary{};
    ULONG error{};
    LONGLONG incomplete{};
    std::array<Thread,128> threads{};
    size_t count{};
    std::vector<Slice> slices;

    static void WINAPI event(EVENT_RECORD* record) noexcept {
        const auto& header = record->EventHeader;
        if (!IsEqualGUID(header.ProviderId, provider)) return;
        const auto opcode = header.EventDescriptor.Opcode;
        if (opcode != EVENT_TRACE_TYPE_START && opcode != 36) return;
        auto& self = *static_cast<Ledger*>(record->UserContext);
        if (self.error) return;
        if (record->UserDataLength < 8) { self.error = ERROR_INVALID_DATA; return; }
        ULONG ids[2];
        std::memcpy(ids, record->UserData, sizeof ids);
        if (opcode == EVENT_TRACE_TYPE_START) {
            // Retire a reused TID even when its new owner is unrelated.
            for (size_t i = 0; i < self.count; ++i)
                if (self.threads[i].id == ids[1]) self.threads[i].id = 0;
            if (ids[0] != self.process) return;
            if (self.count == self.threads.size()) { self.error = ERROR_TOO_MANY_TCBS; return; }
            self.threads[self.count++] = {ids[1], 0, false};
            return;
        }
        const auto now = header.TimeStamp.QuadPart;
        for (size_t i = 0; i < self.count; ++i) {
            auto& thread = self.threads[i];
            if (!thread.id) continue;
            if (thread.id == ids[1]) {
                // A first switch-in can precede the thread start event.
                // Ignore this only when the entire slice predates warmup's end.
                if (!thread.since) { self.incomplete = std::max(self.incomplete, now); continue; }
                if (now < thread.since) { self.error = ERROR_INVALID_DATA; return; }
                try { self.slices.push_back({thread.since, now, i}); }
                catch (...) { self.error = ERROR_OUTOFMEMORY; return; }
                thread.since = 0;
            }
            if (thread.id == ids[0]) {
                if (thread.since) { self.error = ERROR_INVALID_DATA; return; }
                thread.since = now;
            }
        }
    }

    // Only self intervals were retained. Clip after exit so real-time
    // delivery lag cannot move either boundary of the measured loop.
    LONGLONG ticks(LONGLONG first, LONGLONG last, unsigned& workers, unsigned& switches) {
        LONGLONG total = 0;
        bool opened = false, closed = false;
        const auto add = [&](Slice s) {
            auto& thread = threads[s.index];
            if (thread.id == primary) {
                opened |= s.in <= first && first <= s.out;
                closed |= s.in <= last && last <= s.out;
            }
            const auto overlap = std::min(last, s.out) - std::max(first, s.in);
            if (overlap <= 0) return;
            total += overlap;
            ++switches;
            if (!thread.active) { thread.active = true; ++workers; }
        };
        for (auto s : slices) add(s);
        for (size_t i = 0; i < count; ++i)
            if (threads[i].since) add({threads[i].since, last, i});
        return opened && closed ? total : 0;
    }
};

struct Session {
    struct Properties {
        EVENT_TRACE_PROPERTIES trace;
        wchar_t name[128];
    } props{};
    EVENT_TRACE_LOGFILEW source{};
    TRACEHANDLE controller{}, reader{INVALID_PROCESSTRACE_HANDLE};

    ULONG start(const GUID& id, wchar_t* name, Ledger& ledger) {
        auto& p = props.trace;
        p.Wnode.BufferSize = sizeof props;
        p.Wnode.Guid = id;
        p.Wnode.ClientContext = 1; // QPC, matched by RAW_TIMESTAMP below
        p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        p.LoggerNameOffset = offsetof(Properties, name);
        p.BufferSize = 64;
        p.MinimumBuffers = 16;
        p.MaximumBuffers = 128;
        p.FlushTimer = 1;
        p.LogFileMode = EVENT_TRACE_SYSTEM_LOGGER_MODE | EVENT_TRACE_REAL_TIME_MODE;
        p.EnableFlags = EVENT_TRACE_FLAG_THREAD | EVENT_TRACE_FLAG_CSWITCH | EVENT_TRACE_FLAG_NO_SYSCONFIG;
        TRACEHANDLE owned{};
        const ULONG status = StartTraceW(&owned, name, &p);
        if (status != ERROR_SUCCESS) return status;
        controller = owned;
        source.LoggerName = name;
        source.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_RAW_TIMESTAMP |
                                  PROCESS_TRACE_MODE_EVENT_RECORD;
        source.EventRecordCallback = Ledger::event;
        source.Context = &ledger;
        reader = OpenTraceW(&source);
        if (reader != INVALID_PROCESSTRACE_HANDLE) return ERROR_SUCCESS;
        const ULONG reason = GetLastError();
        return reason ? reason : ERROR_NOT_SUPPORTED;
    }
    static DWORD WINAPI consume(void* arg) {
        auto handle = *static_cast<TRACEHANDLE*>(arg);
        return ProcessTrace(&handle, 1, nullptr, nullptr);
    }
    ULONG stop() {
        if (!controller) return ERROR_SUCCESS;
        // Only the handle returned by our own successful StartTrace. Never
        // attach to, flush or stop an existing logger, even on name collision.
        const ULONG status = ControlTraceW(controller, nullptr, &props.trace, EVENT_TRACE_CONTROL_STOP);
        if (!status || status == ERROR_WMI_INSTANCE_NOT_FOUND || status == ERROR_MORE_DATA) controller = 0;
        return status;
    }
    void closeReader() {
        if (reader != INVALID_PROCESSTRACE_HANDLE) CloseTrace(reader);
        reader = INVALID_PROCESSTRACE_HANDLE;
    }
    ~Session() { stop(); closeReader(); }
};

inline bool hosted() {
    const auto match = [](const wchar_t* key, const wchar_t* expected) {
        wchar_t value[64]{};
        const DWORD n = GetEnvironmentVariableW(key, value, 64);
        return n && n < 64 && wcscmp(value, expected) == 0;
    };
    return match(L"GITHUB_ACTIONS", L"true") && match(L"RUNNER_ENVIRONMENT", L"github-hosted") &&
           match(L"TRUONGRADAR_SCHEDULER", L"1");
}

// Ten positional benchmark arguments followed by --scheduler. A normal
// invocation never starts a session, even in the instrumented executable.
inline int entry(int argc, wchar_t** argv) {
    if (argc != 12) return -1;
    const std::wstring_view command = argv[11];
    constexpr std::wstring_view child = L"--scheduler-child=";
    if (command.starts_with(child)) {
        if (!hosted() || !command.starts_with(L"--scheduler-child=Local\\TruongRadar-Scheduler-{") ||
            !timing.open(argv[11] + child.size(), false)) return 2;
        FILE* sink{};
        if (freopen_s(&sink, "NUL", "w", stdout)) return 2;
        return -1;
    }
    if (command != L"--scheduler") return -1;
    const DWORD processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    const int seconds = _wtoi(argv[1]), hz = _wtoi(argv[2]), channels = _wtoi(argv[8]);
    const int dest = _wtoi(argv[5]), style = _wtoi(argv[6]), response = _wtoi(argv[7]);
    const int preview = _wtoi(argv[4]);
    if (_wtoi(argv[3]) != 1 || seconds < 1 || seconds > 300 || (hz != 30 && hz != 60) ||
        !channels || dest < 0 || style < 0 || response < 0) return 2;
    std::puts("status,error,logical_processors,seconds,hz,channels,destination,style,response,preview,"
              "frames,elapsed_ms,hz_observed,submit_over_budget,cpu_ms,cpu_pct,scheduled_ms,scheduled_pct,threads,slices,"
              "large,composed,verification");
    const auto row = [&](ULONG error) {
        std::printf("%s,%lu,%lu,%d,%d,%d,%d,%d,%d,%d,%d,", error ? "skipped" : "ok", error,
                    processors, seconds, hz, channels, dest, style, response, preview, seconds * hz);
        if (error) std::puts(",,,,,,,,,,,");
        return 0;
    };
    if (!hosted()) return row(ERROR_ACCESS_DENIED);
    GUID id{};
    wchar_t suffix[40]{}, path[32768]{};
    LARGE_INTEGER frequency{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, 40) || !QueryPerformanceFrequency(&frequency))
        return row(ERROR_NOT_SUPPORTED);
    const DWORD length = GetModuleFileNameW(nullptr, path, 32768);
    if (!length || length >= 32768) return 2;
    std::wstring name = std::wstring(L"TruongRadar-Scheduler-") + suffix;
    const auto mapping = L"Local\\" + name;
    if (!timing.open(mapping.c_str(), true)) return row(GetLastError());
    std::wstring line = L"\"" + std::wstring(path) + L"\"";
    for (int i = 1; i <= 10; ++i) line += L" " + std::to_wstring(_wtoi(argv[i]));
    line += L" --scheduler-child=" + mapping;

    Ledger ledger;
    Session session;
    if (const auto error = session.start(id, name.data(), ledger)) return row(error);
    // The listener is open before process creation. Start consuming only
    // after the PID is known, so even the first Thread/Start is attributable.
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(path, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &startup, &pi)) return 2;
    CloseHandle(pi.hThread);
    ledger.process = pi.dwProcessId;
    ledger.primary = pi.dwThreadId;
    auto reader = session.reader;
    const HANDLE pump = CreateThread(nullptr, 0, Session::consume, &reader, 0, nullptr);
    const ULONG launchError = pump ? ERROR_SUCCESS : GetLastError();
    const DWORD wait = WaitForSingleObject(pi.hProcess, (seconds + 60) * 1000);
    DWORD code{};
    const bool passed = wait == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &code) && code == 0;
    CloseHandle(pi.hProcess);
    const ULONG stopped = session.stop();
    DWORD consumed = launchError;
    if (pump) {
        if (stopped || WaitForSingleObject(pump, 15000) != WAIT_OBJECT_0) {
            session.closeReader();
            WaitForSingleObject(pump, INFINITE);
            consumed = ERROR_TIMEOUT;
        } else if (!GetExitCodeThread(pump, &consumed)) consumed = GetLastError();
        CloseHandle(pump);
    }
    if (!passed) {
        std::fprintf(stderr,"Benchmark process %lu, style %d mode %d, exit %lu (%s)\n",
                     pi.dwProcessId,style,response,code,timing.window->failure);
        return 2;
    }
    if (stopped || consumed || ledger.error) return row(stopped ? stopped : consumed ? consumed : ledger.error);
    if (session.props.trace.EventsLost || session.props.trace.RealTimeBuffersLost || session.source.EventsLost)
        return row(ERROR_LOG_FULL);
    if (!ledger.count || ledger.slices.empty()) return row(ERROR_NOT_FOUND);
    const auto& window = *timing.window;
    const auto first = window.first.QuadPart, last = window.last.QuadPart;
    if (first <= 0 || last <= first || !processors || ledger.incomplete >= first) return row(ERROR_INVALID_DATA);
    unsigned workers = 0, slices = 0;
    const auto ticks = ledger.ticks(first, last, workers, slices);
    if (!ticks || ticks > (last - first) * processors) return row(ERROR_INVALID_DATA);
    const double ms = 1000. * (last - first) / frequency.QuadPart;
    const double scheduled = 1000. * ticks / frequency.QuadPart;
    row(ERROR_SUCCESS);
    std::printf("%.4f,%.2f,%d,%.4f,%.4f,%.4f,%.4f,%u,%u,%d,%u,%u\n", ms, seconds * hz * 1000. / ms, window.late,
                window.cpu, window.cpu * 100. / (ms * processors), scheduled, scheduled * 100. / (ms * processors),
                workers, slices, _wtoi(argv[10]), window.composed, window.verification);
    return 0;
}
} // namespace scheduler
#endif
