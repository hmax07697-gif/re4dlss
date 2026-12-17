// RE4DLSS: DLSS in place of FSR 2 in Resident Evil 4 (see upscaler.cpp). This file: logging, the
// crash catcher, shader ids, resource views and the plugin's entry point.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common.hpp"
#include "version.h"
#include <descriptor_tracking.hpp>  // rdx's (src/rdx)

// The rdx hook layer (src/rdx), in place of ReShade since 2.0.
reshade::api::device* rdx_GameDevice();
void rdx_InstallEarly(HMODULE self);
extern bool rdx_Blocked;  // 1.x still installed (rdx_overlay.cpp shows why nothing runs)

extern "C" __declspec(dllexport) const char* NAME = RD_PRODUCT;
extern "C" __declspec(dllexport) const char* DESCRIPTION = "DLSS for " RD_GAME;

namespace {

using namespace reshade::api;


// ---------------------------------------------------------------- logging

std::mutex g_logMutex;
FILE* g_log = nullptr;
ULONGLONG g_loadTick = 0;
std::wstring g_exeDir;

void LogV(const char* fmt, va_list ap) {
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02u:%02u:%02u.%03u [+%5.1f s] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
            (GetTickCount64() - g_loadTick) / 1000.0, buf);
    fflush(g_log);
}

void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(fmt, ap);
    va_end(ap);
}

void OpenLog() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    g_exeDir.assign(path, n);
    g_exeDir.resize(g_exeDir.find_last_of(L"\\/") + 1);
    g_log = _wfopen((g_exeDir + L"RE4DLSS.log").c_str(), L"w");
    Log(RD_PRODUCT " " RD_VERSION " loaded");
}

// ---------------------------------------------------------------- crash catcher
//
// Faults with this add-on on the stack: logged (module + offset and a stack, first three) and
// RE4DLSS-crash.dmp written next to the exe. Since 2.0.2 also faults elsewhere (each place once,
// may be handled) and, through the unhandled-exception filter, the crash that ends the game.

HMODULE g_self = nullptr;
void* g_veh = nullptr;
std::atomic<int> g_faults{0};

std::string ModuleOffset(const void* addr) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(addr), &m) || !m) {
        char b[32];
        snprintf(b, sizeof(b), "%p", addr);
        return b;
    }
    char name[MAX_PATH] = {};
    GetModuleFileNameA(m, name, MAX_PATH);
    const char* base = strrchr(name, '\\');
    char b[MAX_PATH + 32];
    snprintf(b, sizeof(b), "%s+0x%llx", base ? base + 1 : name,
             static_cast<unsigned long long>(reinterpret_cast<const uint8_t*>(addr) - reinterpret_cast<const uint8_t*>(m)));
    return b;
}

typedef BOOL(WINAPI* MiniDumpWriteDumpFn)(HANDLE, DWORD, HANDLE, int, void*, void*, void*);

// MINIDUMP_EXCEPTION_INFORMATION, which dbghelp declares with 4-byte packing (before 2.0.2 this
// was declared with default packing: the pointer sat at the wrong offset and every dump was empty).
#pragma pack(push, 4)
struct DumpExceptionInfo {
    DWORD ThreadId;
    EXCEPTION_POINTERS* ExceptionPointers;
    BOOL ClientPointers;
};
#pragma pack(pop)
static_assert(sizeof(DumpExceptionInfo) == 16, "MINIDUMP_EXCEPTION_INFORMATION layout");

#define RD_WIDE2(x) L##x
#define RD_WIDE(x) RD_WIDE2(x)

bool IsFatalCode(DWORD code) {
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_STACK_OVERFLOW ||
           code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_PRIV_INSTRUCTION || code == EXCEPTION_IN_PAGE_ERROR ||
           code == 0xC0000409 /* fail fast */ || code == 0xC0000374 /* heap corruption */;
}

void LogFault(const char* what, EXCEPTION_POINTERS* e, void* const* frames, USHORT count) {
    Log("%s 0x%08lx at %s (thread %lu), info %llx %llx", what, e->ExceptionRecord->ExceptionCode,
        ModuleOffset(e->ExceptionRecord->ExceptionAddress).c_str(), GetCurrentThreadId(),
        static_cast<unsigned long long>(e->ExceptionRecord->ExceptionInformation[0]),
        static_cast<unsigned long long>(e->ExceptionRecord->ExceptionInformation[1]));
    // The stack from the faulting frame on (the frames before it are this handler and ntdll's
    // exception dispatch).
    USHORT first = 0;
    for (USHORT i = 0; i < count; ++i)
        if (frames[i] == e->ExceptionRecord->ExceptionAddress) {
            first = i;
            break;
        }
    for (USHORT i = first; i < count; ++i) Log("  stack %2u: %s", i - first, ModuleOffset(frames[i]).c_str());
}

std::atomic<bool> g_dumped{false};

void WriteDump(EXCEPTION_POINTERS* e) {
    if (g_dumped.exchange(true)) return;
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);  // Windows' dbghelp, not an older copy something else ships
    HMODULE dbghelp = LoadLibraryW((std::wstring(sys) + L"\\dbghelp.dll").c_str());
    if (!dbghelp) dbghelp = LoadLibraryW(L"dbghelp.dll");
    auto write = dbghelp ? reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump")) : nullptr;
    if (!write) {
        Log("crash dump not written: dbghelp.dll unavailable");
        return;
    }
    const std::wstring path = g_exeDir + RD_WIDE(RD_PRODUCT) L"-crash.dmp";
    DumpExceptionInfo info = {GetCurrentThreadId(), e, FALSE};
    // MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo, then plain MiniDumpNormal.
    for (const int flags : {0x40 | 0x1000, 0}) {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            Log("crash dump not written: couldn't create the file (%lu)", GetLastError());
            g_dumped = false;
            return;
        }
        const BOOL ok = write(GetCurrentProcess(), GetCurrentProcessId(), f, flags, &info, nullptr, nullptr);
        const DWORD err = ok ? 0 : GetLastError();
        LARGE_INTEGER size = {};
        GetFileSizeEx(f, &size);
        CloseHandle(f);
        if (ok && size.QuadPart > 0) {
            Log("wrote " RD_PRODUCT "-crash.dmp (%lld KB)", size.QuadPart / 1024);
            return;
        }
        Log("crash dump attempt failed (flags 0x%x, error 0x%08lx)", flags, err);
    }
    g_dumped = false;  // the last-chance filter may try again
}

LONG CALLBACK OnException(EXCEPTION_POINTERS* e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (!IsFatalCode(code)) return EXCEPTION_CONTINUE_SEARCH;
    void* frames[32];
    const USHORT count = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    bool ours = false;  // this add-on on the stack (frame 0 is this handler, so it's skipped)
    for (USHORT i = 1; i < count && !ours; ++i) {
        HMODULE m = nullptr;
        ours = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  static_cast<LPCWSTR>(frames[i]), &m) && m == g_self;
    }
    if (ours) {
        const int n = ++g_faults;
        if (n > 3) return EXCEPTION_CONTINUE_SEARCH;
        LogFault("EXCEPTION", e, frames, count);
        if (n == 1) WriteDump(e);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // 2.0.2: faults elsewhere too (the game, its driver, other mods), each place once, with a short
    // stack. Seen before any handler runs, so some are handled (REFramework's at startup): the
    // last one before the log ends is the one that ended the game. The unhandled filter below
    // confirms it and writes the dump.
    static std::mutex m;
    static std::vector<void*> seen;
    {
        std::lock_guard<std::mutex> lock(m);
        void* at = e->ExceptionRecord->ExceptionAddress;
        if (seen.size() >= 24 || std::find(seen.begin(), seen.end(), at) != seen.end()) return EXCEPTION_CONTINUE_SEARCH;
        seen.push_back(at);
    }
    LogFault("fault outside " RD_PRODUCT " (may be handled)", e, frames, count < 16 ? count : 16);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Last chance: nothing handled it, the game is ending. Logs it, writes the dump, then hands it to
// the filter that was there before (REFramework's or the game's crash reporter). Installed at
// load and again when REFramework starts the plugin, since others may install their own later.
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;

LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* e) {
    void* frames[32];
    const USHORT count = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    LogFault("UNHANDLED (the game ends)", e, frames, count);
    WriteDump(e);
    return g_prevFilter ? g_prevFilter(e) : EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void rd_InstallCrashFilter() {
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(&OnUnhandled);
    if (prev != &OnUnhandled) g_prevFilter = prev;
}

namespace {

struct PipeIds {
    uint32_t cs = 0, ps = 0, vs = 0;
};

std::mutex g_pipeMutex;
std::unordered_map<uint64_t, PipeIds> g_pipes;

uint32_t Fnv(const void* data, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

uint32_t ShaderHash(const pipeline_subobject& s) {
    if (!s.data) return 0;
    const shader_desc& d = *static_cast<const shader_desc*>(s.data);
    return d.code && d.code_size ? Fnv(d.code, d.code_size) : 0;
}

void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipe) {
    PipeIds ids;
    for (uint32_t i = 0; i < count; ++i) {
        switch (subobjects[i].type) {
            case pipeline_subobject_type::compute_shader: ids.cs = ShaderHash(subobjects[i]); break;
            case pipeline_subobject_type::pixel_shader: ids.ps = ShaderHash(subobjects[i]); break;
            case pipeline_subobject_type::vertex_shader: ids.vs = ShaderHash(subobjects[i]); break;
            default: break;
        }
    }
    if (!ids.cs && !ids.ps && !ids.vs) return;
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    g_pipes[pipe.handle] = ids;
}

void OnDestroyPipeline(device*, pipeline pipe) {
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    g_pipes.erase(pipe.handle);
}

PipeIds Pipe(pipeline pipe) {
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    auto it = g_pipes.find(pipe.handle);
    return it == g_pipes.end() ? PipeIds{} : it->second;
}

struct ViewInfo {
    resource res;
    resource_view_desc desc;
};

std::mutex g_resMutex;
std::unordered_map<uint64_t, ViewInfo> g_views;

void OnInitView(device*, resource r, resource_usage, const resource_view_desc& desc, resource_view v) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    g_views[v.handle] = {r, desc};
}

void OnDestroyView(device*, resource_view v) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    g_views.erase(v.handle);
}

bool FindView(resource_view v, ViewInfo* out) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    auto it = g_views.find(v.handle);
    if (it == g_views.end()) return false;
    *out = it->second;
    return true;
}

// The game's compute and draw calls go to the upscaler (true: replaced, so not run).
bool OnDispatch(command_list* cl, uint32_t, uint32_t, uint32_t) {
    return rd::UpscalerOnDispatch(cl);
}

bool OnDraw(command_list* cl, uint32_t vertices, uint32_t instances, uint32_t, uint32_t) {
    return rd::UpscalerOnDraw(cl, vertices, instances);
}

void OnPresent(command_queue*, swapchain* sc, const rect*, const rect*, uint32_t, const rect*) {
    rd::UpscalerPresent(sc);
}

void DrawOverlay(effect_runtime*) { rd::UpscalerOverlay(); }

}  // namespace

namespace rd {

void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(fmt, ap);
    va_end(ap);
}

std::wstring ExeDir() { return g_exeDir; }

uint32_t PipelinePs(pipeline pipe) {
    const PipeIds ids = Pipe(pipe);
    return ids.ps ? ids.ps : ids.cs;
}

uint32_t PipelineCs(pipeline pipe) { return Pipe(pipe).cs; }

resource ViewResource(resource_view view) {
    // 2.0: the rdx layer follows every descriptor (copies included), as the game wrote it.
    if (device* dev = rdx_GameDevice()) {
        const resource r = dev->get_resource_from_view(view);
        if (r.handle) return r;
    }
    ViewInfo info;
    return FindView(view, &info) ? info.res : resource{0};
}

}  // namespace rd

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            g_loadTick = GetTickCount64();
            OpenLog();
            g_self = module;
            // 1.x (the ReShade add-on) still installed: it would replace FSR 2 too. 2.0 stays out of
            // the way (no hooks) and says so in its menu until RE4DLSS.addon64 is removed.
            if (GetFileAttributesW((g_exeDir + L"RE4DLSS.addon64").c_str()) != INVALID_FILE_ATTRIBUTES) {
                Log("RE4DLSS 1.x (RE4DLSS.addon64, ReShade add-on) is still installed: 2.0 is off until it's removed");
                rdx_Blocked = true;
                break;
            }
            rdx_InstallEarly(module);  // the game's D3D12 calls (REFramework loads us before it makes its device)
            g_veh = AddVectoredExceptionHandler(1, &OnException);
            rd_InstallCrashFilter();
            descriptor_tracking::register_events();
            reshade::register_event<reshade::addon_event::init_resource_view>(&OnInitView);
            reshade::register_event<reshade::addon_event::destroy_resource_view>(&OnDestroyView);
            reshade::register_event<reshade::addon_event::init_pipeline>(&OnInitPipeline);
            reshade::register_event<reshade::addon_event::destroy_pipeline>(&OnDestroyPipeline);
            reshade::register_event<reshade::addon_event::dispatch>(&OnDispatch);
            reshade::register_event<reshade::addon_event::draw>(&OnDraw);
            reshade::register_event<reshade::addon_event::present>(&OnPresent);
            reshade::register_overlay(RD_PRODUCT, &DrawOverlay);
            rd::UpscalerInit();
            break;
        case DLL_PROCESS_DETACH:
            // A log that ends without this line (or an UNHANDLED one) means the process was killed
            // outright: a fail-fast, the driver, or a crash reporter that terminated it.
            Log("unloading (%s)", reserved ? "the game is exiting" : "plugin unloaded");
            if (g_log) fflush(g_log);
            rd::UpscalerShutdown();
            if (g_veh) RemoveVectoredExceptionHandler(g_veh);
            descriptor_tracking::unregister_events();
            if (g_log) fclose(g_log);
            break;
    }
    return TRUE;
}
