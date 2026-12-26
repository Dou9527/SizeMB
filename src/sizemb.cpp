// SizeMB.dll - Explorer in-process hook that makes the native "Size" column
// show auto-scaled KB/MB/GB (e.g. 5,120 KB -> 5.00 MB) on Windows 10.
//
// Loaded into explorer.exe as a dummy shell icon-overlay handler, then patches
// the IAT of loaded shell modules for PROPSYS!PSFormatForDisplay /
// PSFormatForDisplayAlloc / PSFormatPropertyValue.
//
// Config: HKCU\Software\SizeMB  Enabled (DWORD, default 1), Logging (DWORD, default 0)
// Log:    C:\ProgramData\SizeMB\diag.log  (first 400 size-related calls per process)
//
// License: MIT (see LICENSE)

#define WIN32_LEAN_AND_MEAN
#define PSAPI_VERSION 2
#include <windows.h>
#include <psapi.h>
#include <propidl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

static const PROPERTYKEY kSizeKey = {
    {0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 12};

// CLSID_SizeMBOverlay for our dummy shell icon overlay: {7C2E5D0A-3B14-4F6E-9A8C-2D6B1F0E4A55}
static const CLSID kClsidOverlay = {
    0x7c2e5d0a, 0x3b14, 0x4f6e, {0x9a, 0x8c, 0x2d, 0x6b, 0x1f, 0x0e, 0x4a, 0x55}};

static const wchar_t kRegKey[] = L"Software\\SizeMB";
static const wchar_t kLogDir[] = L"C:\\ProgramData\\SizeMB";
static const wchar_t kLogPath[] = L"C:\\ProgramData\\SizeMB\\diag.log";

static HMODULE g_self = nullptr;
static CRITICAL_SECTION g_logCs;
static volatile LONG g_logCount = 0;
static const LONG kMaxLogLines = 400;

static volatile LONG g_enabled = 1;
static volatile LONG g_logging = 0;
static volatile ULONG64 g_lastCfgTick = 0;
static volatile LONG g_threadStarted = 0;

// ---------------------------------------------------------------------------
// Config (cached ~1s) + logging
// ---------------------------------------------------------------------------

static void RefreshConfig() {
    ULONGLONG now = GetTickCount64();
    if (now - g_lastCfgTick < 1000) return;
    g_lastCfgTick = now;
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"Enabled", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS)
        InterlockedExchange(&g_enabled, v ? 1 : 0);
    else
        InterlockedExchange(&g_enabled, 1);
    sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"Logging", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS)
        InterlockedExchange(&g_logging, v ? 1 : 0);
    else
        InterlockedExchange(&g_logging, 0);
}

static void LogLine(const char* fmt, ...) {
    if (!InterlockedCompareExchange(&g_logging, 0, 0)) return;
    LONG n = InterlockedIncrement(&g_logCount);
    if (n > kMaxLogLines) return;
    EnterCriticalSection(&g_logCs);
    FILE* f = _wfopen(kLogPath, L"a");
    if (f) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(f, "[%02d:%02d:%02d.%03d pid=%lu t=%lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                GetCurrentProcessId(), GetCurrentThreadId());
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fclose(f);
    }
    LeaveCriticalSection(&g_logCs);
}

// ---------------------------------------------------------------------------
// Formatting
// ---------------------------------------------------------------------------

static bool IsSizeKey(const PROPERTYKEY* k) {
    if (!k) return false;
    return k->pid == kSizeKey.pid && memcmp(&k->fmtid, &kSizeKey.fmtid, sizeof(GUID)) == 0;
}

static bool ExtractBytes(const PROPVARIANT* pv, ULONGLONG* out) {
    if (!pv || !out) return false;
    switch (pv->vt) {
        case VT_UI8: *out = pv->uhVal.QuadPart; return true;
        case VT_UI4: *out = pv->ulVal; return true;
        case VT_I8: *out = (ULONGLONG)pv->hVal.QuadPart; return true;
        case VT_I4: *out = (ULONGLONG)(LONG)pv->lVal; return true;
        case VT_UI2: *out = pv->uiVal; return true;
        case VT_UINT: *out = pv->uintVal; return true;
        case VT_INT: *out = (ULONGLONG)(LONG)pv->intVal; return true;
        default: return false;
    }
}

// Auto-scaled byte size ("256 MB", "5.00 MB", "800 KB") using real shlwapi.
typedef LPWSTR(WINAPI* PFN_StrFormatByteSizeW)(LONGLONG, LPWSTR, UINT);
static PFN_StrFormatByteSizeW g_strFormatByteSizeW = nullptr;

static bool FormatAuto(ULONGLONG bytes, LPWSTR buf, int cch) {
    if (!g_strFormatByteSizeW || !buf || cch <= 0) return false;
    buf[0] = 0;
    return g_strFormatByteSizeW((LONGLONG)bytes, buf, (UINT)cch) != nullptr;
}

// ---------------------------------------------------------------------------
// Hook implementations
// ---------------------------------------------------------------------------

typedef HRESULT(WINAPI* PFN_PSFormatForDisplay)(const PROPERTYKEY*, const PROPVARIANT*, int, LPWSTR, DWORD);
typedef HRESULT(WINAPI* PFN_PSFormatForDisplayAlloc)(const PROPERTYKEY*, const PROPVARIANT*, int, LPWSTR*);
typedef HRESULT(WINAPI* PFN_PSFormatPropertyValue)(void*, void*, int, LPWSTR*);

static PFN_PSFormatForDisplay g_real_PFFD = nullptr;
static PFN_PSFormatForDisplayAlloc g_real_PFFDA = nullptr;
static PFN_PSFormatPropertyValue g_real_PFPV = nullptr;

// IPropertyDescription vtable[3] = GetPropertyKey; IPropertyStore vtable[5] = GetValue
typedef HRESULT(STDMETHODCALLTYPE* PFN_GetPropertyKey)(void*, PROPERTYKEY*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_StoreGetValue)(void*, const PROPERTYKEY*, PROPVARIANT*);

static PFN_GetPropertyKey VtGetPropertyKey(void* obj) { return (PFN_GetPropertyKey)(((void**)(*(void***)obj))[3]); }
static PFN_StoreGetValue VtStoreGetValue(void* obj) { return (PFN_StoreGetValue)(((void**)(*(void***)obj))[5]); }

static bool EnabledNow() { return InterlockedCompareExchange(&g_enabled, 0, 0) != 0; }

static char g_curMod[64] = "?";
static char g_curFn[48] = "?";
static volatile LONG g_nonSizeLogs = 0;

static HRESULT WINAPI My_PSFormatForDisplay(const PROPERTYKEY* key, const PROPVARIANT* pv, int flags, LPWSTR buf,
                                            DWORD cch) {
    HRESULT hr = g_real_PFFD(key, pv, flags, buf, cch);
    RefreshConfig();
    if (!IsSizeKey(key)) {
        if (InterlockedIncrement(&g_nonSizeLogs) <= 15)
            LogLine("PSFormatForDisplay NON-SIZE pid=%u vt=%d flags=0x%x (detour is live)", key ? key->pid : 0,
                    pv ? pv->vt : -1, flags);
        return hr;
    }
    ULONGLONG bytes = 0;
    bool hasBytes = ExtractBytes(pv, &bytes);
    wchar_t orig[128] = L"";
    if (SUCCEEDED(hr) && buf && cch) lstrcpynW(orig, buf, 128);
    if (EnabledNow() && hasBytes && buf && cch) {
        wchar_t now[64];
        if (FormatAuto(bytes, now, 64)) {
            lstrcpynW(buf, now, (int)cch);
            LogLine("PSFormatForDisplay SIZE vt=%d bytes=%llu flags=0x%x orig=\"%ls\" -> \"%ls\"", pv ? pv->vt : -1,
                    bytes, flags, orig, now);
            return S_OK;
        }
    }
    LogLine("PSFormatForDisplay SIZE vt=%d bytes=%llu flags=0x%x orig=\"%ls\" (passthrough) hr=0x%08lx",
            pv ? pv->vt : -1, hasBytes ? bytes : 0ULL, flags, orig, (unsigned long)hr);
    return hr;
}

static HRESULT WINAPI My_PSFormatForDisplayAlloc(const PROPERTYKEY* key, const PROPVARIANT* pv, int flags,
                                                 LPWSTR* ppsz) {
    HRESULT hr = g_real_PFFDA(key, pv, flags, ppsz);
    RefreshConfig();
    if (!IsSizeKey(key)) return hr;
    ULONGLONG bytes = 0;
    bool hasBytes = ExtractBytes(pv, &bytes);
    wchar_t logOrig[128] = L"";
    if (SUCCEEDED(hr) && ppsz && *ppsz) lstrcpynW(logOrig, *ppsz, 128);
    if (EnabledNow() && hasBytes && ppsz) {
        wchar_t now[64];
        if (FormatAuto(bytes, now, 64)) {
            LPWSTR s = (LPWSTR)CoTaskMemAlloc((lstrlenW(now) + 1) * sizeof(wchar_t));
            if (s) {
                lstrcpyW(s, now);
                if (*ppsz) CoTaskMemFree(*ppsz);
                *ppsz = s;
                LogLine("PSFormatForDisplayAlloc SIZE vt=%d bytes=%llu flags=0x%x orig=\"%ls\" -> \"%ls\"",
                        pv ? pv->vt : -1, bytes, flags, logOrig, now);
                return S_OK;
            }
        }
    }
    LogLine("PSFormatForDisplayAlloc SIZE vt=%d bytes=%llu flags=0x%x orig=\"%ls\" (passthrough) hr=0x%08lx",
            pv ? pv->vt : -1, hasBytes ? bytes : 0ULL, flags, logOrig, (unsigned long)hr);
    return hr;
}

static HRESULT WINAPI My_PSFormatPropertyValue(void* pps, void* ppd, int flags, LPWSTR* ppsz) {
    HRESULT hr = g_real_PFPV(pps, ppd, flags, ppsz);
    RefreshConfig();
    if (!ppd || !ppsz || !*ppsz) return hr;
    PROPERTYKEY pk = {};
    if (FAILED(VtGetPropertyKey(ppd)(ppd, &pk)) || !IsSizeKey(&pk)) return hr;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    ULONGLONG bytes = 0;
    bool hasBytes = false;
    if (pps && SUCCEEDED(VtStoreGetValue(pps)(pps, &pk, &pv))) hasBytes = ExtractBytes(&pv, &bytes);
    wchar_t logOrig[128];
    lstrcpynW(logOrig, *ppsz, 128);
    if (EnabledNow() && hasBytes) {
        wchar_t now[64];
        if (FormatAuto(bytes, now, 64)) {
            LPWSTR s = (LPWSTR)CoTaskMemAlloc((lstrlenW(now) + 1) * sizeof(wchar_t));
            if (s) {
                lstrcpyW(s, now);
                CoTaskMemFree(*ppsz);
                *ppsz = s;
                LogLine("PSFormatPropertyValue SIZE vt=%d bytes=%llu flags=0x%x orig=\"%ls\" -> \"%ls\"", pv.vt, bytes,
                        flags, logOrig, now);
                PropVariantClear(&pv);
                return S_OK;
            }
        }
    }
    LogLine("PSFormatPropertyValue SIZE vt=%d bytes=%llu flags=0x%x orig=\"%ls\" (passthrough)", pv.vt,
            hasBytes ? bytes : 0ULL, flags, logOrig);
    PropVariantClear(&pv);
    return hr;
}

// ---------------------------------------------------------------------------
// IAT patching
// ---------------------------------------------------------------------------

struct DelayDescr {
    DWORD grAttrs, rvaDLLName, rvaHmod, rvaIAT, rvaINT, rvaBoundIAT, rvaUnloadIAT, dwTimeStamp;
};

// In a loaded (mapped) module, RVA == offset from the module base.
static BYTE* RvaToPtr(BYTE* base, DWORD rva) {
    if (!rva) return nullptr;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    if (rva >= nt->OptionalHeader.SizeOfImage) return nullptr;
    return base + rva;
}

static void* ReplacementFor(const char* nm) {
    if (strcmp(nm, "PSFormatForDisplay") == 0) return (void*)My_PSFormatForDisplay;
    if (strcmp(nm, "PSFormatForDisplayAlloc") == 0) return (void*)My_PSFormatForDisplayAlloc;
    if (strcmp(nm, "PSFormatPropertyValue") == 0) return (void*)My_PSFormatPropertyValue;
    return nullptr;
}

static int PatchSlot(void** slot, void* repl) {
    if (*slot == repl) return 0; // already patched
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return 0;
    void* before = *slot;
    *slot = repl;
    VirtualProtect(slot, sizeof(void*), old, &old);
    LogLine("IAT patched %s!%s slot=%p old=%p new=%p", g_curMod, g_curFn, (void*)slot, before, repl);
    return 1;
}

static int PatchModuleImports(HMODULE mod) {
    BYTE* base = (BYTE*)mod;
    if (base[0] != 'M' || base[1] != 'Z') return 0;
    wchar_t wfn[MAX_PATH] = L"";
    GetModuleFileNameW(mod, wfn, MAX_PATH);
    const wchar_t* wbase = wcsrchr(wfn, L'\\');
    wbase = wbase ? wbase + 1 : wfn;
    WideCharToMultiByte(CP_ACP, 0, wbase, -1, g_curMod, sizeof(g_curMod), nullptr, nullptr);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
    int patched = 0;

    IMAGE_DATA_DIRECTORY imp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (imp.VirtualAddress) {
        IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)RvaToPtr(base, imp.VirtualAddress);
        for (; d && d->Name; d++) {
            const char* dll = (const char*)RvaToPtr(base, d->Name);
            if (!dll || _stricmp(dll, "propsys.dll") != 0) continue;
            IMAGE_THUNK_DATA* oft = (IMAGE_THUNK_DATA*)RvaToPtr(base, d->OriginalFirstThunk);
            IMAGE_THUNK_DATA* ft = (IMAGE_THUNK_DATA*)RvaToPtr(base, d->FirstThunk);
            if (!oft) oft = ft;
            if (!oft || !ft) continue;
            for (DWORD i = 0; oft[i].u1.AddressOfData; i++) {
                if (IMAGE_SNAP_BY_ORDINAL64(oft[i].u1.Ordinal)) continue;
                IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)RvaToPtr(base, (DWORD)oft[i].u1.AddressOfData);
                if (!ibn) continue;
                void* repl = ReplacementFor((const char*)ibn->Name);
                if (repl) {
                    lstrcpynA(g_curFn, (const char*)ibn->Name, sizeof(g_curFn));
                    patched += PatchSlot((void**)&ft[i].u1.Function, repl);
                }
            }
        }
    }

    IMAGE_DATA_DIRECTORY dimp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (dimp.VirtualAddress) {
        DelayDescr* dd = (DelayDescr*)RvaToPtr(base, dimp.VirtualAddress);
        for (; dd && dd->rvaDLLName; dd++) {
            const bool byRva = (dd->grAttrs & 1) != 0;
            // Old-style (pre-VS2015) descriptors store absolute VAs instead of RVAs.
            const char* dll = byRva ? (const char*)RvaToPtr(base, dd->rvaDLLName) : (const char*)(ULONG_PTR)dd->rvaDLLName;
            if (!dll) continue;
            if (_stricmp(dll, "propsys.dll") != 0) continue;
            // On x64 the delay INT is an array of pointer-sized IMAGE_THUNK_DATA.
            IMAGE_THUNK_DATA64* intThunks =
                byRva ? (IMAGE_THUNK_DATA64*)RvaToPtr(base, dd->rvaINT) : (IMAGE_THUNK_DATA64*)(ULONG_PTR)dd->rvaINT;
            void** iat = byRva ? (void**)RvaToPtr(base, dd->rvaIAT) : (void**)(ULONG_PTR)dd->rvaIAT;
            if (!intThunks || !iat) continue;
            for (DWORD i = 0; intThunks[i].u1.AddressOfData; i++) {
                ULONGLONG v = intThunks[i].u1.AddressOfData;
                if (IMAGE_SNAP_BY_ORDINAL64(v)) continue;
                DWORD nameRva = (DWORD)(byRva ? v : (v - (ULONGLONG)(ULONG_PTR)base));
                IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)RvaToPtr(base, nameRva);
                if (!ibn) continue;
                void* repl = ReplacementFor((const char*)ibn->Name);
                if (repl) {
                    lstrcpynA(g_curFn, (const char*)ibn->Name, sizeof(g_curFn));
                    patched += PatchSlot(&iat[i], repl);
                }
            }
        }
    }
    return patched;
}

// After the IAT is patched, folder views that rendered before the patch keep
// showing the cached KB strings. Post a "Refresh" (F5) command to every
// CabinetWClass window of this process so they re-query the display strings.
static BOOL CALLBACK FindDefViewProc(HWND hwnd, LPARAM lParam) {
    wchar_t cls[64] = L"";
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"SHELLDLL_DefView") == 0) {
        *(HWND*)lParam = hwnd;
        return FALSE;
    }
    return TRUE;
}

static HWND g_refreshed[64];
static int g_refreshedCount = 0;

static BOOL CALLBACK RefreshEnumProc(HWND hwnd, LPARAM) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    wchar_t cls[64] = L"";
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"CabinetWClass") != 0 && wcscmp(cls, L"ExploreWClass") != 0) return TRUE;
    for (int i = 0; i < g_refreshedCount; i++)
        if (g_refreshed[i] == hwnd) return TRUE; // already nudged this window
    HWND view = nullptr;
    EnumChildWindows(hwnd, FindDefViewProc, (LPARAM)&view);
    if (view) {
        PostMessageW(view, WM_COMMAND, 0x7103, 0); // FCIDM_SHVIEW_REFRESH
        if (g_refreshedCount < 64) g_refreshed[g_refreshedCount++] = hwnd;
        LogLine("posted refresh to view %p (frame %p)", (void*)view, (void*)hwnd);
    }
    return TRUE;
}

static void RefreshOwnWindows() { EnumWindows(RefreshEnumProc, 0); }

static void PatchAllModules() {
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
        LogLine("EnumProcessModules failed: %lu", GetLastError());
        return;
    }
    DWORD count = needed / sizeof(HMODULE);
    int patched = 0;
    for (DWORD i = 0; i < count && i < 1024; i++) {
        if (mods[i] == g_self) continue;
        patched += PatchModuleImports(mods[i]);
    }
    static int lastTotal = -1;
    if (patched != 0 || lastTotal == -1) {
        LogLine("PatchAllModules: %lu modules scanned, %d slots patched this round", count, patched);
        lastTotal += patched;
    }
    // Nudge any folder window of this process that is not showing hooked text yet.
    if (lastTotal > 0) RefreshOwnWindows();
}

static bool ResolveReals() {
    HMODULE hPropsys = GetModuleHandleW(L"propsys.dll");
    HMODULE hShlwapi = GetModuleHandleW(L"shlwapi.dll");
    if (hPropsys && !g_real_PFFD) {
        g_real_PFFD = (PFN_PSFormatForDisplay)GetProcAddress(hPropsys, "PSFormatForDisplay");
        g_real_PFFDA = (PFN_PSFormatForDisplayAlloc)GetProcAddress(hPropsys, "PSFormatForDisplayAlloc");
        g_real_PFPV = (PFN_PSFormatPropertyValue)GetProcAddress(hPropsys, "PSFormatPropertyValue");
    }
    if (hShlwapi && !g_strFormatByteSizeW)
        g_strFormatByteSizeW = (PFN_StrFormatByteSizeW)GetProcAddress(hShlwapi, "StrFormatByteSizeW");
    return g_real_PFFD && g_real_PFFDA && g_real_PFPV && g_strFormatByteSizeW;
}

static DWORD WINAPI WatcherThread(LPVOID) {
    CreateDirectoryW(kLogDir, nullptr);
    RefreshConfig(); // honor Logging=0 from the very first line
    wchar_t exe[MAX_PATH] = L"";
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* exeName = wcsrchr(exe, L'\\');
    exeName = exeName ? exeName + 1 : exe;
    const bool isExplorer = _wcsicmp(exeName, L"explorer.exe") == 0;
    if (!isExplorer) return 0;

    for (int i = 0; i < 100 && !ResolveReals(); i++) Sleep(100);
    if (!ResolveReals()) {
        LogLine("SizeMB: could not resolve real functions");
        return 0;
    }
    LogLine("SizeMB watcher start: pid=%lu PFFD=%p PFFDA=%p PFPV=%p SFB=%p", GetCurrentProcessId(),
            (void*)g_real_PFFD, (void*)g_real_PFFDA, (void*)g_real_PFPV, (void*)g_strFormatByteSizeW);
    for (;;) {
        PatchAllModules();
        static int round = 0;
        round++;
        Sleep(round <= 20 ? 700 : 30000);
    }
}

static void EnsureWatcher() {
    if (InterlockedCompareExchange(&g_threadStarted, 1, 0) == 0) {
        HANDLE h = CreateThread(nullptr, 0, WatcherThread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
}

// ---------------------------------------------------------------------------
// Minimal COM: class factory + dummy icon overlay handler
// ---------------------------------------------------------------------------

struct IOverlay : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE IsMemberOf(LPCWSTR pwszPath, DWORD dwAttrib) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetOverlayInfo(LPWSTR pwszIconFile, int cchMax, int* pIndex, DWORD* pdwFlags) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPriority(int* pPriority) = 0;
};

class Overlay final : public IOverlay {
    LONG m_ref = 1;
    ~Overlay() {}

public:
    Overlay() { EnsureWatcher(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IShellIconOverlayIdentifier) {
            *ppv = static_cast<IOverlay*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG c = InterlockedDecrement(&m_ref);
        if (c == 0) delete this;
        return (ULONG)c;
    }
    HRESULT STDMETHODCALLTYPE IsMemberOf(LPCWSTR, DWORD) override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE GetOverlayInfo(LPWSTR pwszIconFile, int cchMax, int* pIndex, DWORD* pdwFlags) override {
        if (!pwszIconFile || !pIndex || !pdwFlags) return E_POINTER;
        GetModuleFileNameW(g_self, pwszIconFile, (DWORD)cchMax);
        *pIndex = 0;
        *pdwFlags = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPriority(int* pPriority) override {
        if (!pPriority) return E_POINTER;
        *pPriority = 100;
        return S_OK;
    }
};

class ClassFactory final : public IClassFactory {
    LONG m_ref = 1;

public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG c = InterlockedDecrement(&m_ref);
        if (c == 0) delete this;
        return (ULONG)c;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        Overlay* o = new Overlay();
        if (!o) return E_OUTOFMEMORY;
        HRESULT hr = o->QueryInterface(riid, ppv);
        o->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

extern "C" HRESULT STDMETHODCALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (rclsid == kClsidOverlay) {
        ClassFactory* f = new ClassFactory();
        if (!f) return E_OUTOFMEMORY;
        HRESULT hr = f->QueryInterface(riid, ppv);
        f->Release();
        return hr;
    }
    return CLASS_E_CLASSNOTAVAILABLE;
}

extern "C" HRESULT STDMETHODCALLTYPE DllCanUnloadNow() { return S_FALSE; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        InitializeCriticalSection(&g_logCs);
        DisableThreadLibraryCalls(inst);
        EnsureWatcher();
    }
    return TRUE;
}
