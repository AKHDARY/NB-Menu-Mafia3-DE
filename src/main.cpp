// ============================================================
// NB Menu v1.0.0 — Mafia III: Definitive Edition (x64)
// Author: AKHDARY
// License: MIT
// ============================================================
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ============================================================
// version.dll Proxy (forwards all 17 exports to System32\version.dll)
// ============================================================
static HMODULE g_realVersion = nullptr;

#define DEFINE_PROXY(name) \
    static FARPROC g_pfn_##name = nullptr; \
    extern "C" __attribute__((naked)) void Proxy_##name() { \
        __asm__ __volatile__("jmp *%0" : : "m"(g_pfn_##name)); \
    }

DEFINE_PROXY(GetFileVersionInfoA)
DEFINE_PROXY(GetFileVersionInfoByHandle)
DEFINE_PROXY(GetFileVersionInfoExA)
DEFINE_PROXY(GetFileVersionInfoExW)
DEFINE_PROXY(GetFileVersionInfoSizeA)
DEFINE_PROXY(GetFileVersionInfoSizeExA)
DEFINE_PROXY(GetFileVersionInfoSizeExW)
DEFINE_PROXY(GetFileVersionInfoSizeW)
DEFINE_PROXY(GetFileVersionInfoW)
DEFINE_PROXY(VerFindFileA)
DEFINE_PROXY(VerFindFileW)
DEFINE_PROXY(VerInstallFileA)
DEFINE_PROXY(VerInstallFileW)
DEFINE_PROXY(VerLanguageNameA)
DEFINE_PROXY(VerLanguageNameW)
DEFINE_PROXY(VerQueryValueA)
DEFINE_PROXY(VerQueryValueW)

static bool InitVersionProxy() {
    if (g_realVersion) return true;
    wchar_t sysDir[MAX_PATH] = {};
    UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 16) return false;
    std::wstring path(sysDir);
    path += L"\\version.dll";
    g_realVersion = LoadLibraryW(path.c_str());
    if (!g_realVersion) return false;

    #define RESOLVE_PROXY(name) g_pfn_##name = GetProcAddress(g_realVersion, #name)
    RESOLVE_PROXY(GetFileVersionInfoA);
    RESOLVE_PROXY(GetFileVersionInfoByHandle);
    RESOLVE_PROXY(GetFileVersionInfoExA);
    RESOLVE_PROXY(GetFileVersionInfoExW);
    RESOLVE_PROXY(GetFileVersionInfoSizeA);
    RESOLVE_PROXY(GetFileVersionInfoSizeExA);
    RESOLVE_PROXY(GetFileVersionInfoSizeExW);
    RESOLVE_PROXY(GetFileVersionInfoSizeW);
    RESOLVE_PROXY(GetFileVersionInfoW);
    RESOLVE_PROXY(VerFindFileA);
    RESOLVE_PROXY(VerFindFileW);
    RESOLVE_PROXY(VerInstallFileA);
    RESOLVE_PROXY(VerInstallFileW);
    RESOLVE_PROXY(VerLanguageNameA);
    RESOLVE_PROXY(VerLanguageNameW);
    RESOLVE_PROXY(VerQueryValueA);
    RESOLVE_PROXY(VerQueryValueW);
    #undef RESOLVE_PROXY
    return true;
}

static bool IsTargetGameProcess() {
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0) return false;
    std::wstring s(path, n);
    auto slash = s.find_last_of(L"\\/");
    std::wstring fname = (slash == std::wstring::npos) ? s : s.substr(slash + 1);
    for (auto& ch : fname) ch = static_cast<wchar_t>(towlower(ch));
    return fname == L"mafia3definitiveedition.exe";
}

// ============================================================
// Paths, Logging & Toast Notifications
// ============================================================
static HMODULE g_selfModule = nullptr;
static std::string g_customDir = "NBMenu";

static void InitCustomDir() {
    if (!g_selfModule) return;
    char path[MAX_PATH] = {};
    if (GetModuleFileNameA(g_selfModule, path, MAX_PATH) > 0) {
        std::string s(path);
        auto slash = s.find_last_of("\\/");
        if (slash != std::string::npos) {
            g_customDir = s.substr(0, slash) + "\\NBMenu";
        }
    }
    CreateDirectoryA(g_customDir.c_str(), nullptr);
}

static std::mutex g_logMutex;
static std::ofstream g_logFile;

struct ToastItem {
    std::string text;
    ULONGLONG   createdMs;
    ULONGLONG   durationMs;
};
static std::mutex g_toastMutex;
static std::deque<ToastItem> g_toasts;

static void PushToast(const std::string& msg, ULONGLONG durationMs = 2800) {
    std::lock_guard<std::mutex> lk(g_toastMutex);
    g_toasts.push_back({ msg, GetTickCount64(), durationMs });
    if (g_toasts.size() > 5) g_toasts.pop_front();
}

static void LogMsg(const std::string& msg, bool showToast = true) {
    {
        std::lock_guard<std::mutex> lk(g_logMutex);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
        if (g_logFile.is_open()) {
            g_logFile << buf << msg << "\n";
            g_logFile.flush();
        }
    }
    if (showToast) PushToast(msg);
}

// ============================================================
// Mafia III: DE (x64) AOB Scanner & HavokScript (HKS) Bridge
// ============================================================
using lua_State       = void;
using HksTick_t       = void(__fastcall*)(lua_State*);
using HksLoadBuffer_t = int(__fastcall*)(lua_State*, const char*, size_t, const char*);
using HksPCall_t      = int(__fastcall*)(lua_State*, int, int, int);
using HksToLString_t  = const char*(__fastcall*)(lua_State*, int, size_t*);

static HksTick_t       oHksTick       = nullptr;
static HksLoadBuffer_t pHksLoadBuffer = nullptr;
static HksPCall_t      pHksPCall      = nullptr;
static HksToLString_t  pHksToLString  = nullptr;
static uintptr_t       g_pMainScriptMachineAddr = 0;

static std::atomic<bool> g_luaAttached{ false };
static std::atomic<bool> g_inOurLuaCall{ false };

static bool IsReadablePtr(uintptr_t addr, size_t len = 8) {
    if (addr < 0x10000 || addr > 0x00007FFFFFFFFFFFULL) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    DWORD prot = mbi.Protect & 0xFF;
    if (prot == PAGE_NOACCESS || prot == PAGE_GUARD) return false;
    return (addr + len) <= (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize);
}

static uintptr_t FindUniqueAob(const uint8_t* base, size_t size, const char* pattern) {
    std::vector<int> bytes;
    const char* p = pattern;
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        if (*p == '?') {
            bytes.push_back(-1);
            while (*p == '?') ++p;
        } else {
            char hex[3] = { p[0], p[1], 0 };
            bytes.push_back(static_cast<int>(strtol(hex, nullptr, 16)));
            p += (p[1] ? 2 : 1);
        }
    }
    if (bytes.empty() || size < bytes.size()) return 0;

    uintptr_t found = 0;
    const size_t n = bytes.size();
    const int first = bytes[0];
    for (size_t i = 0; i <= size - n; ++i) {
        if (first != -1 && base[i] != static_cast<uint8_t>(first)) continue;
        bool ok = true;
        for (size_t j = 1; j < n; ++j) {
            if (bytes[j] != -1 && base[i + j] != static_cast<uint8_t>(bytes[j])) {
                ok = false;
                break;
            }
        }
        if (ok) {
            if (found != 0) return 0; // not unique
            found = reinterpret_cast<uintptr_t>(base + i);
        }
    }
    return found;
}

static bool ResolveMafia3HksAddresses(uintptr_t& outHksTick) {
    uintptr_t mod = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!mod) return false;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(mod + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const uint8_t* textBase = nullptr;
    size_t textSize = 0;
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (std::strncmp(reinterpret_cast<const char*>(sec->Name), ".text", 5) == 0) {
            textBase = reinterpret_cast<const uint8_t*>(mod + sec->VirtualAddress);
            textSize = sec->Misc.VirtualSize;
            break;
        }
    }
    if (!textBase || textSize == 0) return false;

    static const char* PAT_TICK =
        "40 53 48 83 EC 20 48 8B D9 48 8B 89 D0 00 00 00 48 85 C9 74 28 "
        "80 3D ?? ?? ?? ?? 00 74 1A 48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? "
        "48 8B 8B D0 00 00 00 C6 05 ?? ?? ?? ?? 00 E8 ?? ?? ?? ?? 48 8B CB";

    static const char* PAT_LOAD_PCALL =
        "48 8B 13 48 85 D2 48 0F 44 15 ?? ?? ?? ?? 4C 63 C0 4C 8D 0D ?? ?? ?? ?? "
        "48 8B 8F D0 00 00 00 E8 ?? ?? ?? ?? 45 33 C9 45 33 C0 33 D2 "
        "48 8B 8F D0 00 00 00 E8 ?? ?? ?? ?? 85 C0";

    static const char* PAT_TOLSTRING =
        "48 89 5C 24 08 57 48 83 EC 30 49 8B F8 48 8B D9 "
        "81 FA F0 D8 FF FF 7E 42 85 D2 7E 1A 48 63 D2";

    static const char* PAT_MAIN_MACHINE =
        "48 8D 5E 10 48 8B 3D ?? ?? ?? ?? 48 8B 07 48 8B CF FF 90 88 00 00 00 "
        "45 33 E4 44 89 64 24 28 48 8D 0D ?? ??";

    uintptr_t mTick = FindUniqueAob(textBase, textSize, PAT_TICK);
    uintptr_t mLP   = FindUniqueAob(textBase, textSize, PAT_LOAD_PCALL);
    uintptr_t mStr  = FindUniqueAob(textBase, textSize, PAT_TOLSTRING);
    uintptr_t mMach = FindUniqueAob(textBase, textSize, PAT_MAIN_MACHINE);

    if (!mTick || !mLP || !mStr || !mMach) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "AOB scan failed: tick=%p lp=%p str=%p mach=%p",
                      (void*)mTick, (void*)mLP, (void*)mStr, (void*)mMach);
        LogMsg(buf, false);
        return false;
    }

    int32_t relTick = *reinterpret_cast<int32_t*>(mTick + 0x39);
    outHksTick      = mTick + 0x3D + relTick;

    int32_t relLoad = *reinterpret_cast<int32_t*>(mLP + 0x20);
    pHksLoadBuffer  = reinterpret_cast<HksLoadBuffer_t>(mLP + 0x24 + relLoad);

    int32_t relPCall = *reinterpret_cast<int32_t*>(mLP + 0x34);
    pHksPCall        = reinterpret_cast<HksPCall_t>(mLP + 0x38 + relPCall);

    pHksToLString    = reinterpret_cast<HksToLString_t>(mStr);

    int32_t relMach = *reinterpret_cast<int32_t*>(mMach + 7);
    g_pMainScriptMachineAddr = mMach + 0xB + relMach;

    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "Resolved HKS: tick=+0x%llX load=+0x%llX pcall=+0x%llX tostr=+0x%llX mach=+0x%llX",
        (unsigned long long)(outHksTick - mod),
        (unsigned long long)(reinterpret_cast<uintptr_t>(pHksLoadBuffer) - mod),
        (unsigned long long)(reinterpret_cast<uintptr_t>(pHksPCall) - mod),
        (unsigned long long)(reinterpret_cast<uintptr_t>(pHksToLString) - mod),
        (unsigned long long)(g_pMainScriptMachineAddr - mod));
    LogMsg(buf, false);
    return true;
}

static lua_State* GetMainGameLuaState() {
    if (!g_pMainScriptMachineAddr || !IsReadablePtr(g_pMainScriptMachineAddr, 8)) return nullptr;
    uintptr_t mgr = *reinterpret_cast<uintptr_t*>(g_pMainScriptMachineAddr);
    if (!IsReadablePtr(mgr, 0xD8)) return nullptr;
    uintptr_t L = *reinterpret_cast<uintptr_t*>(mgr + 0xD0);
    if (!IsReadablePtr(L, 0x58)) return nullptr;
    return reinterpret_cast<lua_State*>(L);
}

static bool ExecHksNow(lua_State* L, const std::string& code, bool wantResult = false, std::string* outResult = nullptr) {
    if (!L || !pHksLoadBuffer || !pHksPCall || code.empty()) return false;
    if (!IsReadablePtr(reinterpret_cast<uintptr_t>(L) + 0x48, 8)) return false;

    g_inOurLuaCall.store(true);
    void* savedTop = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(L) + 0x48);

    int loadRes = pHksLoadBuffer(L, code.c_str(), code.size(), "=NBMenu");
    if (loadRes != 0) {
        if (outResult && pHksToLString) {
            size_t len = 0;
            const char* err = pHksToLString(L, -1, &len);
            if (err && len > 0) outResult->assign(err, len);
        }
        *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(L) + 0x48) = savedTop;
        g_inOurLuaCall.store(false);
        return false;
    }

    int callRes = pHksPCall(L, 0, wantResult ? 1 : 0, 0);
    if (callRes != 0) {
        if (outResult && pHksToLString) {
            size_t len = 0;
            const char* err = pHksToLString(L, -1, &len);
            if (err && len > 0) outResult->assign(err, len);
        }
        *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(L) + 0x48) = savedTop;
        g_inOurLuaCall.store(false);
        return false;
    }

    if (wantResult && outResult && pHksToLString) {
        size_t len = 0;
        const char* res = pHksToLString(L, -1, &len);
        if (res && len > 0) outResult->assign(res, len);
    }

    *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(L) + 0x48) = savedTop;
    g_inOurLuaCall.store(false);
    return true;
}

// ============================================================
// Thread-Safe Lua Command Queue
// ============================================================
struct LuaJob {
    std::string code;
    bool wantResult = false;
    std::function<void(bool, const std::string&)> cb;
};
static std::mutex g_queueMutex;
static std::deque<LuaJob> g_luaQueue;

static void QueueLua(const std::string& code,
                     bool wantResult = false,
                     std::function<void(bool, const std::string&)> cb = nullptr) {
    std::lock_guard<std::mutex> lk(g_queueMutex);
    g_luaQueue.push_back({ code, wantResult, std::move(cb) });
}

// ============================================================
// Persistent Config & Bookmarks (NBMenu\config.ini & bookmarks.ini)
// ============================================================
struct ModConfig {
    bool godMode        = false;
    bool unlimitedAmmo  = false;
    bool noInjury       = false;
    bool hideModel      = false;
    bool neverWanted    = false;
    bool policeDisabled = false;
    bool noOffences     = false;
    bool noDispatch     = false;
    bool lockWanted     = false;
    bool vehGodMode     = false;
    bool alwaysCleanCar = false;
    bool bulletproofTires = false;
    bool sirenOn        = false;
    bool headlightsOn   = true;
    bool photoMode      = false;
    bool waterVisible   = true;
    bool trafficEnabled = true;
    bool openSeason     = false;
    bool showToasts     = true;

    float noClipSpeed   = 25.0f;
    float boostSpeed    = 55.0f;
    float gameSpeed     = 1.0f;
    float uiScale       = 1.0f;

    int keyMenu         = VK_INSERT;
    int keyMenuAlt      = VK_F4;
    int keyNoClip       = VK_F6;
    int keyClearWanted  = VK_F7;
    int keyRepairCar    = VK_F8;
    int keyPhotoMode    = VK_F9;
    int keyBoost        = VK_DECIMAL; // Numpad .
};

struct Bookmark {
    std::string name;
    float x, y, z;
};

static ModConfig g_cfg;
static std::vector<Bookmark> g_bookmarks;

static std::string VkToName(int vk) {
    if (vk == VK_INSERT)  return "Insert";
    if (vk == VK_DELETE)  return "Delete";
    if (vk == VK_HOME)    return "Home";
    if (vk == VK_END)     return "End";
    if (vk == VK_PRIOR)   return "PageUp";
    if (vk == VK_NEXT)    return "PageDown";
    if (vk == VK_DECIMAL) return "Numpad .";
    if (vk == VK_ADD)     return "Numpad +";
    if (vk == VK_SUBTRACT)return "Numpad -";
    if (vk == VK_MULTIPLY)return "Numpad *";
    if (vk == VK_DIVIDE)  return "Numpad /";
    if (vk >= VK_F1 && vk <= VK_F12) return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Numpad " + std::to_string(vk - VK_NUMPAD0);
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    char buf[16];
    std::snprintf(buf, sizeof(buf), "VK_0x%02X", vk);
    return buf;
}

static void SaveBookmarks() {
    std::ofstream f(g_customDir + "\\bookmarks.ini", std::ios::out | std::ios::trunc);
    if (!f.is_open()) return;
    for (const auto& b : g_bookmarks) {
        f << b.name << "|" << b.x << "|" << b.y << "|" << b.z << "\n";
    }
}

static void LoadBookmarks() {
    g_bookmarks.clear();
    std::ifstream f(g_customDir + "\\bookmarks.ini");
    if (!f.is_open()) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        std::stringstream ss(line);
        std::string nm, sx, sy, sz;
        if (std::getline(ss, nm, '|') && std::getline(ss, sx, '|') &&
            std::getline(ss, sy, '|') && std::getline(ss, sz, '|')) {
            try { g_bookmarks.push_back({ nm, std::stof(sx), std::stof(sy), std::stof(sz) }); } catch (...) {}
        }
    }
}

static void SaveConfig(bool silent = true) {
    std::ofstream f(g_customDir + "\\config.ini", std::ios::out | std::ios::trunc);
    if (!f.is_open()) return;
    f << "godMode="        << (g_cfg.godMode ? 1 : 0) << "\n";
    f << "unlimitedAmmo="  << (g_cfg.unlimitedAmmo ? 1 : 0) << "\n";
    f << "noInjury="       << (g_cfg.noInjury ? 1 : 0) << "\n";
    f << "neverWanted="    << (g_cfg.neverWanted ? 1 : 0) << "\n";
    f << "vehGodMode="     << (g_cfg.vehGodMode ? 1 : 0) << "\n";
    f << "alwaysCleanCar=" << (g_cfg.alwaysCleanCar ? 1 : 0) << "\n";
    f << "showToasts="     << (g_cfg.showToasts ? 1 : 0) << "\n";
    f << "noClipSpeed="    << g_cfg.noClipSpeed << "\n";
    f << "boostSpeed="     << g_cfg.boostSpeed << "\n";
    f << "uiScale="        << g_cfg.uiScale << "\n";
    f << "keyMenu="        << g_cfg.keyMenu << "\n";
    f << "keyMenuAlt="     << g_cfg.keyMenuAlt << "\n";
    f << "keyNoClip="      << g_cfg.keyNoClip << "\n";
    f << "keyClearWanted=" << g_cfg.keyClearWanted << "\n";
    f << "keyRepairCar="   << g_cfg.keyRepairCar << "\n";
    f << "keyPhotoMode="   << g_cfg.keyPhotoMode << "\n";
    f << "keyBoost="       << g_cfg.keyBoost << "\n";
    SaveBookmarks();
    if (!silent) LogMsg("Saved config & bookmarks to NBMenu\\config.ini");
}

static void LoadConfig() {
    std::ifstream f(g_customDir + "\\config.ini");
    if (f.is_open()) {
        std::string line;
        while (std::getline(f, line)) {
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            try {
                if (k == "godMode")        g_cfg.godMode        = (std::stoi(v) != 0);
                else if (k == "unlimitedAmmo")  g_cfg.unlimitedAmmo  = (std::stoi(v) != 0);
                else if (k == "noInjury")       g_cfg.noInjury       = (std::stoi(v) != 0);
                else if (k == "neverWanted")    g_cfg.neverWanted    = (std::stoi(v) != 0);
                else if (k == "vehGodMode")     g_cfg.vehGodMode     = (std::stoi(v) != 0);
                else if (k == "alwaysCleanCar") g_cfg.alwaysCleanCar = (std::stoi(v) != 0);
                else if (k == "showToasts")     g_cfg.showToasts     = (std::stoi(v) != 0);
                else if (k == "noClipSpeed")    g_cfg.noClipSpeed    = std::clamp(std::stof(v), 5.0f, 150.0f);
                else if (k == "boostSpeed")     g_cfg.boostSpeed     = std::clamp(std::stof(v), 20.0f, 150.0f);
                else if (k == "uiScale")        g_cfg.uiScale        = std::clamp(std::stof(v), 0.75f, 1.50f);
                else if (k == "keyMenu")        g_cfg.keyMenu        = std::stoi(v);
                else if (k == "keyMenuAlt")     g_cfg.keyMenuAlt     = std::stoi(v);
                else if (k == "keyNoClip")      g_cfg.keyNoClip      = std::stoi(v);
                else if (k == "keyClearWanted") g_cfg.keyClearWanted = std::stoi(v);
                else if (k == "keyRepairCar")   g_cfg.keyRepairCar   = std::stoi(v);
                else if (k == "keyPhotoMode")   g_cfg.keyPhotoMode   = std::stoi(v);
                else if (k == "keyBoost")       g_cfg.keyBoost       = std::stoi(v);
            } catch (...) {}
        }
    }
    LoadBookmarks();
}

// ============================================================
// Mafia III: DE Verified Data Catalogs
// ============================================================
struct WeaponEntry { const char* name; const char* id; };
static const WeaponEntry g_weapons[] = {
    { "Binya SMG",             "smg_binya" },
    { "CZ B65 SMG",            "smg_cz_b65" },
    { "Deut M11B SMG",         "smg_deut_m11b" },
    { "Trench 1938 SMG",       "smg_trench_1938" },
    { "Trench 1938 Drum",      "smg_trench_1938_drum" },
    { "Carter M33A SMG",       "smg_carter_m33a" },
    { "M1N8 SMG",              "smg_adj_m1n8" },
    { "Silenced M1N8 SMG",     "smg_sil_adj_m1n8" },
    { "Alfredsson M833",       "smg_alf_m833" },
    { "MK 1020 Suppressed",    "smg_mk1020_sup" },
    { "Masterson .45",         "p_mast_sa" },
    { "Silenced Masterson",    "p_sil_mast_sa" },
    { "Deacon .22 Silenced",   "p_sil_deacon_22" },
    { "Elling 9mm",            "p_elling_9mm" },
    { "Clipper .44",           "p_clipper_44" },
    { "Blackburn FAF-33",      "p_black_faf33" },
    { "Phoenix Revolver",      "rev_mast_phoenix" },
    { "Scoped Phoenix",        "rev_sco_mast_phoenix" },
    { "Alfredsson M200",       "rev_alf_m200" },
    { "Barker 1500 Shotgun",   "sg_barker_1500_t" },
    { "Barker 390 Shotgun",    "sg_barker_390" },
    { "Lupara Shotgun",        "sg_lupara" },
    { "Elmwood 1925",          "sg_elmwood_1925" },
    { "Cornell 40 Shotgun",    "sg_cornell_40" },
    { "Riot 550 Shotgun",      "sg_riot_550" },
    { "Gator Riot 550",        "sg_riot_550_gator" },
    { "Hartmann .30 Rifle",    "rif_hart_30" },
    { "Mayweather .30",        "rif_mayw_30" },
    { "Pasadena AR30",         "ar_pasa_ar30" },
    { "Pasadena AR30 Wrath",   "ar_pasa_ar30_wrath" },
    { "Stromer .223 (M16)",    "ar_stromer_223" },
    { "Automat SG",            "ar_automat_sg" },
    { "Mayweather M04A3",      "sn_mayw_m04a3" },
    { "Manitou M67 Sniper",    "sn_manit_m67" },
    { "Viper 55 Sniper",       "sn_viper_55" },
    { "Night Viper 4540",      "sn_nv_hawk_4540" },
    { "Korsky RPG",            "rpg_korsky" },
};
static constexpr int NUM_WEAPONS = sizeof(g_weapons) / sizeof(g_weapons[0]);

struct OutfitEntry { const char* name; const char* profile; };
static const OutfitEntry g_outfits[] = {
    { "Combat (Default)",      "13546293836328833936" },
    { "Full Metal",            "13695063454723219780" },
    { "Full Metal II",         "227238963596767702" },
    { "The Wanderer",          "276811119743394145" },
    { "Jungle Camo",           "1420121795302167515" },
    { "Plain White Tee",       "10904652697460806104" },
    { "On Leave",              "17719802581919312157" },
    { "Business Hours",        "516609359098304433" },
    { "Mr. Clay (Suit)",       "1315712430612387450" },
    { "Pinstripe Suit",        "16444843590386344723" },
    { "Vito's Leather Jacket", "17463708937190486266" },
    { "Waiter",                "7857046439054256631" },
    { "Tee Time",              "13183689858796368338" },
    { "On The Prowl",          "5205194551335873197" },
    { "Party Animal",          "6471085120010536085" },
    { "Revolutionary",         "7026160602118234910" },
    { "Bad, Bad Mr. Burke",    "8289956390615013126" },
    { "Pro-Am",                "9559326250797431883" },
    { "Fed",                   "9591019701983843662" },
    { "Blue Genius",           "11493817331672932658" },
    { "The Experience",        "13279141975451223659" },
};
static constexpr int NUM_OUTFITS = sizeof(g_outfits) / sizeof(g_outfits[0]);

struct VehicleEntry { const char* name; const char* id; };
static const VehicleEntry g_vehicles[] = {
    { "Lincoln's Samson Drifter", "lincoln_car" },
    { "Lincoln's Offroad Truck",  "lincoln_offtruck" },
    { "De'Leo Stiletto (Super)",  "supersports_car" },
    { "De'Leo Traviata (Sport)",  "sports_car_a" },
    { "Muscle Car A",             "sports_muscle_a" },
    { "Muscle Car B",             "sports_muscle_b" },
    { "Muscle Car C",             "sports_muscle_c" },
    { "De'Leo Capulet",           "deleon_capulet" },
    { "Delizia 58",               "delizia_58" },
    { "Griffin Borneo Sport",     "griffin_borneo_sport" },
    { "Potomac Champion",         "potomac_champion" },
    { "Potomac Indian",           "potomac_indian" },
    { "Potomac Rapido",           "potomac_rapido" },
    { "Samson Duke",              "samson_duke" },
    { "Samson Opus",              "samson_opus" },
    { "Samson Vortex",            "samson_vortex" },
    { "Smith Moray",              "smith_moray" },
    { "Smith Moray V2",           "smith_moray_v2" },
    { "Smith Wildman",            "smith_wildman" },
    { "Shubert Frigate",          "m3_shubert_frigate" },
    { "Shubert Bandit",           "shubert_bandit" },
    { "Shubert Hearse",           "shubert_hearse" },
    { "Hotrod Bucket",            "hotrod_bucket" },
    { "Hotrod Hearse",            "hotrod_hearse" },
    { "Lassiter Nightcrawler",    "lassiter_nightcrawler" },
    { "Lassiter Magnate",         "lassiter_magnate" },
    { "Berkley Buzzard",          "berkley_buzzard" },
    { "Police Patrol Cruiser",    "police_patrol" },
    { "Sheriff Ravine",           "bruno_ravine_sheriff" },
    { "SWAT Armored Truck",       "swat_truck" },
    { "Military Hank Truck",      "hank_compact_military" },
    { "Walter Offroad",           "walter_offroad" },
};
static constexpr int NUM_VEHICLES = sizeof(g_vehicles) / sizeof(g_vehicles[0]);

static const VehicleEntry g_boats[] = {
    { "Player Speedboat",    "player_boat" },
    { "Offshore Boat",       "offshore_boat" },
    { "Air Boat",            "air_boat" },
    { "Small Speedboat",     "small_speedboat" },
    { "Fishing Motorboat",   "small_fish_motorboat" },
};
static constexpr int NUM_BOATS = sizeof(g_boats) / sizeof(g_boats[0]);

struct WeatherEntry { const char* label; const char* id; };
static const WeatherEntry g_weathers[] = {
    { "Default Game",       "_default_game" },
    { "Clean / Clear",      "fmv_clean" },
    { "No Rain",            "mission_game_norain" },
    { "Sunset Blue",        "fmv_sunset_blue" },
    { "Cloudy",             "fmv_cloudy" },
    { "Cloudy Low Fog",     "fmv_cloudy_lowfog" },
    { "Foggy",              "fmv_foggy" },
    { "Windy",              "fmv_windy" },
    { "Light Rain",         "mission_dlc2_dept_store_light_rain" },
    { "Heavy Rain",         "mission_dlc2_dept_store_heavy_rain" },
    { "Marcano Clear",      "mission_kill_marcano_clear" },
    { "Marcano Rain",       "mission_kill_marcano_rain" },
    { "Bayou Heist",        "mission_heist_bayou" },
    { "Caribbean Island",   "fmv_caribean_island" },
    { "Sanatorium",         "mission_dlc3_sanatorium" },
};
static constexpr int NUM_WEATHERS = sizeof(g_weathers) / sizeof(g_weathers[0]);

struct LocationPreset { const char* name; float x, y, z; };
static const LocationPreset g_locations[] = {
    { "Delray Hollow (Sammy's)",   -1212.0f, -1527.0f,  5.0f },
    { "French Ward (Center)",       -308.0f,   218.0f,  5.0f },
    { "Downtown New Bordeaux",       225.0f,  -415.0f,  5.0f },
    { "River Row (Vito's)",         -960.0f,  -780.0f,  5.0f },
    { "Pointe Verdun (Burke's)",    -155.0f,  1120.0f,  5.0f },
    { "Barclay Mills",             -1780.0f,  -450.0f,  8.0f },
    { "Frisco Fields",             -1150.0f,   980.0f, 12.0f },
    { "Southdowns",                  850.0f,  -150.0f,  5.0f },
    { "Tickfaw Harbor",              680.0f, -1480.0f,  5.0f },
    { "Bayou Fantom (North)",       -450.0f, -2450.0f,  4.0f },
};
static constexpr int NUM_LOCATIONS = sizeof(g_locations) / sizeof(g_locations[0]);

// ============================================================
// Live Telemetry & Feature Actions
// ============================================================
static std::mutex g_stateMutex;
static float g_playerX = 0.0f, g_playerY = 0.0f, g_playerZ = 0.0f;
static float g_walletDollars = 0.0f;
static bool  g_inVehicle = false;
static std::atomic<bool> g_noClip{ false };
static std::atomic<bool> g_menuOpen{ false };

static int g_selectedWeapon   = 30; // Stromer .223
static int g_selectedOutfit   = 0;
static int g_selectedVehicle  = 0;  // Lincoln's Samson Drifter
static int g_selectedBoat     = 0;
static int g_selectedWeather  = 0;
static int g_selectedLocation = 0;
static int g_wantedStars      = 1;

static void ApplyGodMode(bool on) {
    g_cfg.godMode = on;
    if (on) {
        QueueLua(
            "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
            "p:SetDemigod(true); p:EnableInjury(false); p:SetMaxHealth(); p.invulnerability=true end)");
    } else {
        QueueLua(
            "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
            "p:SetDemigod(false); p:EnableInjury(true); p.invulnerability=false end)");
    }
    LogMsg(std::string("God Mode: ") + (on ? "ON" : "OFF"));
    SaveConfig(true);
}

static void ApplyUnlimitedAmmo(bool on) {
    g_cfg.unlimitedAmmo = on;
    QueueLua(on
        ? "pcall(function() local p=game.game:GetActivePlayer(); if p then p:InventorySetUnlimitedAmmo(true); p:InventoryLoadWeapons() end end)"
        : "pcall(function() local p=game.game:GetActivePlayer(); if p then p:InventorySetUnlimitedAmmo(false) end end)");
    LogMsg(std::string("Unlimited Ammo: ") + (on ? "ON" : "OFF"));
    SaveConfig(true);
}

static void DoAddMoney(int amount, bool toSafe = false) {
    char buf[256];
    const char* container = toSafe ? "Safe" : "Wallet";
    std::snprintf(buf, sizeof(buf),
        "pcall(function() if gamestructure then "
        "gamestructure:GetPlayerMoneyHub():AddMoney(%d, script_enums.GameStructure.PlayerMoneyContainer.%s) end end)",
        amount, container);
    QueueLua(buf);
    LogMsg(std::string("Added $") + std::to_string(amount) + (toSafe ? " to Safe" : " to Wallet"));
}

static void DoGiveRelays(int count) {
    char buf[384];
    std::snprintf(buf, sizeof(buf),
        "pcall(function() local c=DatastoreGet('player_relay_collectible_count','CheckPointData') or 0; "
        "c=c+%d; DatastoreSet('player_relay_collectible_count',c,'CheckPointData'); "
        "if game.hud then game.hud:SetNumRelayComponents(c) end end)", count);
    QueueLua(buf);
    LogMsg("Added +" + std::to_string(count) + " Wiretap Relays");
}

static void DoClearWanted() {
    QueueLua("pcall(function() if game.police then game.police:ZoneDeleteAll() end end)");
    LogMsg("Cleared Wanted Level");
}

static void DoSetWanted(int level) {
    g_cfg.neverWanted = false;
    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "pcall(function() local p=game.game:GetActivePlayer(); if p and game.police then "
        "game.police:Enable(); game.police:DisableOffencesGlobal(false); "
        "game.police:ZoneDeleteAll(); game.police:ZoneCreate(p:GetPos(), enums.PoliceZoneType.HUNT, %d) end end)",
        level);
    QueueLua(buf);
    LogMsg("Wanted Level set to " + std::to_string(level));
}

static void DoTeleport(float x, float y, float z, const char* label) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
        "local t=p:GetOwner() or p; local pos=t:GetPos(); pos.x=%.2f; pos.y=%.2f; pos.z=%.2f; "
        "t:SetPos(pos) end)", x, y, z);
    QueueLua(buf);
    LogMsg(std::string("Teleported to ") + label);
}

static void DoNudge(float fwd, float up) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
        "local t=p:GetOwner() or p; local pos=t:GetPos(); local d=t:GetDir(); "
        "pos.x=pos.x+d.x*%.2f; pos.y=pos.y+d.y*%.2f; pos.z=pos.z+%.2f; t:SetPos(pos) end)",
        fwd, fwd, up);
    QueueLua(buf);
    LogMsg(up > 1.5f ? "Nudged Up +5m" : "Nudged Forward +10m");
}

static void DoToggleNoClip(bool on) {
    g_noClip.store(on);
    if (on) {
        QueueLua(
            "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
            "if not p:GetOwner() then p:SetPhysState(enums.PhysicsState.DISABLED) end end)");
    } else {
        QueueLua(
            "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
            "if not p:GetOwner() then p:SetPhysState(enums.PhysicsState.DYNAMIC) end end)");
    }
    LogMsg(std::string("NoClip: ") + (on ? "ON (WASD + Space/Ctrl + Shift)" : "OFF"));
}

static void DoRepairCleanCar() {
    QueueLua(
        "pcall(function() local p=game.game:GetActivePlayer(); local v=p and p:GetOwner(); "
        "if not v then return end; local spd=v:GetSpeedFloat(); "
        "v:Repair(true); v:SetMotorDamage(0); v:SetDirty(0); v:SetRust(0); v:SetSpeed(spd) end)");
    LogMsg("Vehicle Repaired & Cleaned");
}

static void DoVehicleBoost() {
    char buf[384];
    std::snprintf(buf, sizeof(buf),
        "pcall(function() local p=game.game:GetActivePlayer(); local v=p and p:GetOwner(); "
        "if v then v:SetSpeed(%.1f) end end)", g_cfg.boostSpeed);
    QueueLua(buf);
    LogMsg("Vehicle Boost (" + std::to_string((int)g_cfg.boostSpeed) + ")");
}

static void ApplyVehGodMode(bool on) {
    g_cfg.vehGodMode = on;
    QueueLua(on
        ? "pcall(function() local p=game.game:GetActivePlayer(); local v=p and p:GetOwner(); if v then v:DisableExplosion(true); v:SetWheelsProtected(true); v:Repair(true) end end)"
        : "pcall(function() local p=game.game:GetActivePlayer(); local v=p and p:GetOwner(); if v then v:DisableExplosion(false); v:SetWheelsProtected(false) end end)");
    LogMsg(std::string("Vehicle God Mode: ") + (on ? "ON" : "OFF"));
    SaveConfig(true);
}

static void DoSpawnCar(const char* modelId, const char* label) {
    char buf[640];
    std::snprintf(buf, sizeof(buf),
        "pcall(function() StartThread(function() "
        "local p=game.game:GetActivePlayer(); if not p then return end; "
        "local so,id=game.traffic:ObtainSpecificCar('%s'); Wait(so); "
        "local pos=p:GetPos(); local dir=p:GetDir(); "
        "pos.x=pos.x+dir.x*5.0; pos.y=pos.y+dir.y*5.0; pos.z=pos.z+0.5; "
        "local so2=game.traffic:SpawnCar(id,pos,dir); Wait(so2); "
        "local veh=game.traffic:GetSpawnedEntity(id); if veh then p:MakeCarOwnership(veh) end "
        "end) end)", modelId);
    QueueLua(buf);
    LogMsg(std::string("Spawned: ") + label);
}

static void DoSpawnBoat(const char* modelId, const char* label) {
    char buf[640];
    std::snprintf(buf, sizeof(buf),
        "pcall(function() StartThread(function() "
        "local p=game.game:GetActivePlayer(); if not p then return end; "
        "local so,id=game.traffic:ObtainSpecificBoat('%s'); Wait(so); "
        "local pos=p:GetPos(); local dir=p:GetDir(); "
        "pos.x=pos.x+dir.x*10.0; pos.y=pos.y+dir.y*10.0; pos.z=pos.z+0.8; "
        "local so2=game.traffic:SpawnBoat(id,pos,dir); Wait(so2) end) end)", modelId);
    QueueLua(buf);
    LogMsg(std::string("Spawned Boat: ") + label);
}

static void DoTogglePhotoMode(bool on) {
    g_cfg.photoMode = on;
    QueueLua(on
        ? "pcall(function() if game.hud then game.hud:Show(false) end end)"
        : "pcall(function() if game.hud then game.hud:Show(true) end end)");
    LogMsg(std::string("Photo Mode / Hide HUD: ") + (on ? "ON" : "OFF"));
}

static void DoDisableAllCheats() {
    if (g_noClip.load()) DoToggleNoClip(false);
    g_cfg.godMode = false;
    g_cfg.unlimitedAmmo = false;
    g_cfg.noInjury = false;
    g_cfg.hideModel = false;
    g_cfg.neverWanted = false;
    g_cfg.policeDisabled = false;
    g_cfg.noOffences = false;
    g_cfg.noDispatch = false;
    g_cfg.lockWanted = false;
    g_cfg.vehGodMode = false;
    g_cfg.alwaysCleanCar = false;
    g_cfg.bulletproofTires = false;
    g_cfg.photoMode = false;
    g_cfg.gameSpeed = 1.0f;
    QueueLua(
        "pcall(function() local p=game.game:GetActivePlayer(); if p then "
        "p:SetDemigod(false); p:EnableInjury(true); p.invulnerability=false; "
        "p:InventorySetUnlimitedAmmo(false); p:ShowModel(true); "
        "local v=p:GetOwner(); if v then v:DisableExplosion(false); v:SetWheelsProtected(false) end end; "
        "if game.police then game.police:Enable(); game.police:DisableOffencesGlobal(false); "
        "game.police:PreventDispatchSpeech(false); game.police:PreventZonesDecay(false) end; "
        "if game.game then game.game:ModifyGameTime(1.0, 1) end; "
        "if game.hud then game.hud:Show(true) end end)");
    SaveConfig(true);
    LogMsg("Disabled ALL cheats & restored defaults");
}

// ============================================================
// HksTick Detour (runs on Mafia III's live HavokScript thread)
// ============================================================
static ULONGLONG g_lastPollMs     = 0;
static ULONGLONG g_lastPeriodicMs = 0;
static ULONGLONG g_lastNoClipMs   = 0;

static void __fastcall hkHksTick(lua_State* L) {
    if (oHksTick) oHksTick(L);
    if (g_inOurLuaCall.load() || !L) return;

    lua_State* mainL = GetMainGameLuaState();
    if (!mainL || L != mainL) return;

    if (!g_luaAttached.load()) {
        g_luaAttached.store(true);
        LogMsg("Attached to Mafia III HavokScript VM!", false);
    }

    // 1. Drain queued Lua jobs (cap per tick to avoid frame hitches)
    for (int i = 0; i < 8; ++i) {
        LuaJob job;
        {
            std::lock_guard<std::mutex> lk(g_queueMutex);
            if (g_luaQueue.empty()) break;
            job = std::move(g_luaQueue.front());
            g_luaQueue.pop_front();
        }
        std::string res;
        bool ok = ExecHksNow(L, job.code, job.wantResult, &res);
        if (job.cb) job.cb(ok, res);
    }

    ULONGLONG now = GetTickCount64();

    // 2. Smooth per-frame NoClip movement
    if (g_noClip.load()) {
        float dt = (g_lastNoClipMs == 0) ? 0.016f : std::clamp((now - g_lastNoClipMs) / 1000.0f, 0.002f, 0.05f);
        g_lastNoClipMs = now;

        float fwd = 0.0f, right = 0.0f, up = 0.0f;
        if (!g_menuOpen.load()) {
            if (GetAsyncKeyState('W') & 0x8000) fwd   += 1.0f;
            if (GetAsyncKeyState('S') & 0x8000) fwd   -= 1.0f;
            if (GetAsyncKeyState('D') & 0x8000) right += 1.0f;
            if (GetAsyncKeyState('A') & 0x8000) right -= 1.0f;
            if (GetAsyncKeyState(VK_SPACE) & 0x8000)   up += 1.0f;
            if (GetAsyncKeyState(VK_CONTROL) & 0x8000) up -= 1.0f;
        }
        float mult = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 2.5f : 1.0f;
        float step = g_cfg.noClipSpeed * mult * dt;

        char buf[640];
        std::snprintf(buf, sizeof(buf),
            "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
            "local t=p:GetOwner() or p; if t==p then p:SetPhysState(enums.PhysicsState.DISABLED) end; "
            "local c=game.cameramanager and game.cameramanager:GetPlayerCamera(); "
            "local d=c and c:GetDir() or t:GetDir(); local pos=t:GetPos(); "
            "pos.x=pos.x+(d.x*%.4f + d.y*%.4f); pos.y=pos.y+(d.y*%.4f - d.x*%.4f); "
            "pos.z=pos.z+(d.z*%.4f + %.4f); t:SetPos(pos) end)",
            fwd * step, right * step, fwd * step, right * step, fwd * step, up * step);
        ExecHksNow(L, buf);
    } else {
        g_lastNoClipMs = 0;
    }

    // 3. Periodic cheats maintenance (~350 ms)
    if (now - g_lastPeriodicMs >= 350) {
        g_lastPeriodicMs = now;
        if (g_cfg.godMode) {
            ExecHksNow(L, "pcall(function() local p=game.game:GetActivePlayer(); if p then p:SetDemigod(true); p:EnableInjury(false); p.invulnerability=true end end)");
        }
        if (g_cfg.unlimitedAmmo) {
            ExecHksNow(L, "pcall(function() local p=game.game:GetActivePlayer(); if p then p:InventorySetUnlimitedAmmo(true) end end)");
        }
        if (g_cfg.neverWanted) {
            ExecHksNow(L, "pcall(function() if game.police then game.police:ZoneDeleteAll() end end)");
        }
        if (g_cfg.vehGodMode || g_cfg.alwaysCleanCar) {
            char buf[320];
            std::snprintf(buf, sizeof(buf),
                "pcall(function() local p=game.game:GetActivePlayer(); local v=p and p:GetOwner(); if not v then return end; %s %s end)",
                g_cfg.vehGodMode ? "v:DisableExplosion(true); v:SetWheelsProtected(true); v:SetMotorDamage(0);" : "",
                g_cfg.alwaysCleanCar ? "v:SetDirty(0); v:SetRust(0);" : "");
            ExecHksNow(L, buf);
        }
    }

    // 4. Live telemetry poll (~400 ms)
    if (now - g_lastPollMs >= 400) {
        g_lastPollMs = now;
        std::string out;
        static const std::string POLL_CODE =
            "local ok,res=pcall(function() "
            "local p=game.game and game.game:GetActivePlayer(); if not p then return '' end; "
            "local pos=p:GetPos(); local inv=(p:GetOwner()~=nil) and 1 or 0; "
            "local m=0; pcall(function() if gamestructure then m=gamestructure:GetPlayerMoneyHub():GetMoney(script_enums.GameStructure.PlayerMoneyContainer.Wallet) or 0 end end); "
            "return string.format('%.1f|%.1f|%.1f|%.0f|%d',pos.x,pos.y,pos.z,m,inv) end); "
            "return ok and res or ''";
        if (ExecHksNow(L, POLL_CODE, true, &out) && !out.empty()) {
            float x = 0, y = 0, z = 0, m = 0;
            int iv = 0;
            if (std::sscanf(out.c_str(), "%f|%f|%f|%f|%d", &x, &y, &z, &m, &iv) == 5) {
                std::lock_guard<std::mutex> lk(g_stateMutex);
                g_playerX = x; g_playerY = y; g_playerZ = z;
                g_walletDollars = m; g_inVehicle = (iv != 0);
            }
        }
    }
}

// ============================================================
// Menu Navigation State & WndProc Input Handling
// ============================================================
enum class MenuPage {
    Main = 0,
    PlayerMoney,
    WeaponsOutfits,
    PoliceWanted,
    TeleportNoClip,
    Vehicles,
    VehicleSpawner,
    WorldWeather,
    CameraHud,
    Settings,
    COUNT
};

static const char* g_pageTitles[] = {
    "MAIN MENU",
    "PLAYER & MONEY",
    "WEAPONS & OUTFITS",
    "POLICE & WANTED",
    "TELEPORT & NOCLIP",
    "VEHICLES",
    "VEHICLE & BOAT SPAWNER",
    "WORLD, WEATHER & TIME",
    "CAMERA & HUD",
    "KEYBINDS & SETTINGS"
};

static MenuPage g_page = MenuPage::Main;
static int g_selIdx[static_cast<int>(MenuPage::COUNT)] = {};
static int* g_rebindingKey = nullptr;

enum class NavCmd { Up, Down, Left, Right, Select, Back };
static std::mutex g_navMutex;
static std::deque<NavCmd> g_navQueue;

static void SetMenuOpen(bool open) {
    bool prev = g_menuOpen.exchange(open);
    if (prev == open) return;
    QueueLua(open
        ? "pcall(function() local p=game.game and game.game:GetActivePlayer(); if p then p:LockControls(true) end end)"
        : "pcall(function() local p=game.game and game.game:GetActivePlayer(); if p then p:LockControls(false) end end)");
}

static WNDPROC g_origWndProc = nullptr;
static HWND    g_hwnd        = nullptr;

static LRESULT CALLBACK hkWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        int vk = static_cast<int>(wParam);

        if (g_rebindingKey) {
            if (vk != VK_ESCAPE) {
                *g_rebindingKey = vk;
                SaveConfig(true);
                LogMsg("Key rebound to " + VkToName(vk));
            }
            g_rebindingKey = nullptr;
            return 1;
        }

        if (vk == g_cfg.keyMenu || vk == g_cfg.keyMenuAlt) {
            SetMenuOpen(!g_menuOpen.load());
            return 1;
        }

        if (g_menuOpen.load()) {
            auto pushNav = [](NavCmd c) {
                std::lock_guard<std::mutex> lk(g_navMutex);
                g_navQueue.push_back(c);
            };
            if (vk == VK_UP || vk == VK_NUMPAD8)        { pushNav(NavCmd::Up);     return 1; }
            if (vk == VK_DOWN || vk == VK_NUMPAD2)      { pushNav(NavCmd::Down);   return 1; }
            if (vk == VK_LEFT || vk == VK_NUMPAD4)      { pushNav(NavCmd::Left);   return 1; }
            if (vk == VK_RIGHT || vk == VK_NUMPAD6)     { pushNav(NavCmd::Right);  return 1; }
            if (vk == VK_RETURN || vk == VK_NUMPAD5)    { pushNav(NavCmd::Select); return 1; }
            if (vk == VK_BACK || vk == VK_NUMPAD0 || vk == VK_ESCAPE) { pushNav(NavCmd::Back); return 1; }
        } else {
            if (vk == g_cfg.keyNoClip)      { DoToggleNoClip(!g_noClip.load()); return 1; }
            if (vk == g_cfg.keyClearWanted) { DoClearWanted(); return 1; }
            if (vk == g_cfg.keyRepairCar)   { DoRepairCleanCar(); return 1; }
            if (vk == g_cfg.keyPhotoMode)   { DoTogglePhotoMode(!g_cfg.photoMode); return 1; }
            if (vk == g_cfg.keyBoost)       { DoVehicleBoost(); return 1; }
        }
    }

    if (g_menuOpen.load()) {
        ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            int vk = static_cast<int>(wParam);
            if (vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT ||
                vk == VK_RETURN || vk == VK_BACK || vk == VK_ESCAPE ||
                (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)) {
                return 1;
            }
        }
    }
    return CallWindowProcA(g_origWndProc, hWnd, msg, wParam, lParam);
}

// ============================================================
// DirectX 11 + Dear ImGui Overlay
// ============================================================
using Present_t       = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1_t      = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffers_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

static Present_t       oPresent       = nullptr;
static Present1_t      oPresent1      = nullptr;
static ResizeBuffers_t oResizeBuffers = nullptr;

static ID3D11Device*           g_pd3dDevice  = nullptr;
static ID3D11DeviceContext*    g_pd3dContext = nullptr;
static ID3D11RenderTargetView* g_mainRTV     = nullptr;
static bool    g_imguiInit = false;
static ImFont* g_fontUI    = nullptr;
static ImFont* g_fontSmall = nullptr;
static ImFont* g_fontMono  = nullptr;

static void CleanupRTV() {
    if (g_mainRTV) { g_mainRTV->Release(); g_mainRTV = nullptr; }
}

static void CreateRTV(IDXGISwapChain* pSwapChain) {
    CleanupRTV();
    ID3D11Texture2D* pBack = nullptr;
    if (SUCCEEDED(pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBack))) && pBack) {
        g_pd3dDevice->CreateRenderTargetView(pBack, nullptr, &g_mainRTV);
        pBack->Release();
    }
}

static void DrawToasts() {
    if (!g_cfg.showToasts) return;
    ULONGLONG now = GetTickCount64();
    std::vector<std::pair<std::string, float>> active;
    {
        std::lock_guard<std::mutex> lk(g_toastMutex);
        while (!g_toasts.empty() && (now - g_toasts.front().createdMs) >= g_toasts.front().durationMs) {
            g_toasts.pop_front();
        }
        for (const auto& t : g_toasts) {
            ULONGLONG age = now - t.createdMs;
            float alpha = 1.0f;
            if (age > t.durationMs - 500) {
                alpha = std::clamp((t.durationMs - age) / 500.0f, 0.0f, 1.0f);
            }
            active.emplace_back(t.text, alpha);
        }
    }
    if (active.empty()) return;

    ImGuiIO& io = ImGui::GetIO();
    float pad = 18.0f;
    float y = pad;
    for (size_t i = 0; i < active.size(); ++i) {
        const auto& [txt, alpha] = active[i];
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.09f, 0.12f, 0.92f * alpha));
        ImGui::PushStyleColor(ImGuiCol_Border,   ImVec4(0.25f, 0.55f, 0.98f, 0.95f * alpha));
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - pad, y), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        char wid[32];
        std::snprintf(wid, sizeof(wid), "##nb_toast_%zu", i);
        if (ImGui::Begin(wid, nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
            ImGui::TextColored(ImVec4(0.35f, 0.68f, 1.0f, 1.0f), "[NB]");
            ImGui::SameLine();
            ImGui::TextUnformatted(txt.c_str());
            y += ImGui::GetWindowHeight() + 8.0f;
        }
        ImGui::End();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
    }
}

struct MenuRow {
    std::string label;
    std::string value;
    bool isToggle  = false;
    bool toggleVal = false;
    bool isSubmenu = false;
    std::function<void()> onSelect;
    std::function<void(int)> onStep;
};

static std::vector<MenuRow> BuildPageRows(MenuPage page, float px, float py, float pz) {
    std::vector<MenuRow> rows;
    switch (page) {
    case MenuPage::Main:
        rows.push_back({ "Player & Money",           "", false, false, true, []{ g_page = MenuPage::PlayerMoney; }, nullptr });
        rows.push_back({ "Weapons & Outfits",        "", false, false, true, []{ g_page = MenuPage::WeaponsOutfits; }, nullptr });
        rows.push_back({ "Police & Wanted",          "", false, false, true, []{ g_page = MenuPage::PoliceWanted; }, nullptr });
        rows.push_back({ "Teleport & NoClip",        "", false, false, true, []{ g_page = MenuPage::TeleportNoClip; }, nullptr });
        rows.push_back({ "Vehicles",                 "", false, false, true, []{ g_page = MenuPage::Vehicles; }, nullptr });
        rows.push_back({ "Vehicle & Boat Spawner",   "", false, false, true, []{ g_page = MenuPage::VehicleSpawner; }, nullptr });
        rows.push_back({ "World, Weather & Time",    "", false, false, true, []{ g_page = MenuPage::WorldWeather; }, nullptr });
        rows.push_back({ "Camera & HUD",             "", false, false, true, []{ g_page = MenuPage::CameraHud; }, nullptr });
        rows.push_back({ "Keybinds & Settings",      "", false, false, true, []{ g_page = MenuPage::Settings; }, nullptr });
        rows.push_back({ "Disable ALL Cheats",       "", false, false, false, []{ DoDisableAllCheats(); }, nullptr });
        break;

    case MenuPage::PlayerMoney:
        rows.push_back({ "Add Wallet  +$10,000",     "", false, false, false, []{ DoAddMoney(10000, false); }, nullptr });
        rows.push_back({ "Add Wallet  +$100,000",    "", false, false, false, []{ DoAddMoney(100000, false); }, nullptr });
        rows.push_back({ "Add Wallet  +$1,000,000",  "", false, false, false, []{ DoAddMoney(1000000, false); }, nullptr });
        rows.push_back({ "Add Safe    +$100,000",    "", false, false, false, []{ DoAddMoney(100000, true); }, nullptr });
        rows.push_back({ "Add +5 Wiretap Relays",    "", false, false, false, []{ DoGiveRelays(5); }, nullptr });
        rows.push_back({ "God Mode (Invincible)",    "", true, g_cfg.godMode, false, []{ ApplyGodMode(!g_cfg.godMode); }, [](int){ ApplyGodMode(!g_cfg.godMode); } });
        rows.push_back({ "Unlimited Ammo",           "", true, g_cfg.unlimitedAmmo, false, []{ ApplyUnlimitedAmmo(!g_cfg.unlimitedAmmo); }, [](int){ ApplyUnlimitedAmmo(!g_cfg.unlimitedAmmo); } });
        rows.push_back({ "No Injury",                "", true, g_cfg.noInjury, false,
            []{ g_cfg.noInjury=!g_cfg.noInjury; QueueLua(g_cfg.noInjury?"pcall(function() game.game:GetActivePlayer():EnableInjury(false) end)":"pcall(function() game.game:GetActivePlayer():EnableInjury(true) end)"); LogMsg(std::string("No Injury: ")+(g_cfg.noInjury?"ON":"OFF")); SaveConfig(true); }, nullptr });
        rows.push_back({ "Restore Full Health",      "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); if p then p:SetMaxHealth() end end)"); LogMsg("Health Restored"); }, nullptr });
        rows.push_back({ "Hide Player Model",        "", true, g_cfg.hideModel, false,
            []{ g_cfg.hideModel=!g_cfg.hideModel; QueueLua(g_cfg.hideModel?"pcall(function() game.game:GetActivePlayer():ShowModel(false) end)":"pcall(function() game.game:GetActivePlayer():ShowModel(true) end)"); LogMsg(std::string("Hide Model: ")+(g_cfg.hideModel?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Unlock Stuck Input",       "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); if p then p:LockControls(false); p:SetPhysState(enums.PhysicsState.DYNAMIC) end end)"); LogMsg("Unlocked player input"); }, nullptr });
        break;

    case MenuPage::WeaponsOutfits:
        rows.push_back({ "Give Weapon", std::string("< ") + g_weapons[g_selectedWeapon].name + " >", false, false, false,
            []{ const auto& w = g_weapons[g_selectedWeapon]; char buf[384];
                std::snprintf(buf, sizeof(buf),
                    "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
                    "local cur=p:InventoryGetSelected(); if cur and cur~='empty' then p:InventoryRemoveWeapon(cur) end; "
                    "p:InventoryAddWeapon('%s',500); p:InventorySelect('%s',true) end)", w.id, w.id);
                QueueLua(buf); LogMsg(std::string("Equipped: ") + w.name); },
            [](int d){ g_selectedWeapon = (g_selectedWeapon + d + NUM_WEAPONS) % NUM_WEAPONS; } });
        rows.push_back({ "Refill Max Ammo",          "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); if p then p:InventoryLoadWeapons() end end)"); LogMsg("Refilled max ammo"); }, nullptr });
        rows.push_back({ "Give +2 Grenades",         "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); if p then p:InventoryAddGrenades(2) end end)"); LogMsg("Gave +2 Grenades"); }, nullptr });
        rows.push_back({ "Give +2 Molotovs",         "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); if p then p:InventoryAddAmmoByCategory(71, 2) end end)"); LogMsg("Gave +2 Molotovs"); }, nullptr });
        rows.push_back({ "Clear Inventory",          "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); if p then p:ClearInventory() end end)"); LogMsg("Cleared inventory"); }, nullptr });
        rows.push_back({ "Lincoln Outfit", std::string("< ") + g_outfits[g_selectedOutfit].name + " >", false, false, false,
            []{ const auto& o = g_outfits[g_selectedOutfit]; char buf[384];
                std::snprintf(buf, sizeof(buf),
                    "pcall(function() local p=game.game:GetActivePlayer(); if not p then return end; "
                    "p:SwitchOverridePlayerSpawnProfile('%s'); p:SwitchDefaultPlayerSpawnProfile('%s'); p:SwitchPlayerSpawnProfile('%s') end)",
                    o.profile, o.profile, o.profile);
                QueueLua(buf); LogMsg(std::string("Outfit: ") + o.name); },
            [](int d){ g_selectedOutfit = (g_selectedOutfit + d + NUM_OUTFITS) % NUM_OUTFITS; } });
        break;

    case MenuPage::PoliceWanted:
        rows.push_back({ "Never Wanted",             "", true, g_cfg.neverWanted, false,
            []{ g_cfg.neverWanted=!g_cfg.neverWanted; if (g_cfg.neverWanted) DoClearWanted(); LogMsg(std::string("Never Wanted: ")+(g_cfg.neverWanted?"ON":"OFF")); SaveConfig(true); }, nullptr });
        rows.push_back({ "Clear Wanted Level (F7)",  "", false, false, false, []{ DoClearWanted(); }, nullptr });
        rows.push_back({ "Set Wanted Level", "< " + std::to_string(g_wantedStars) + " Star >", false, false, false,
            []{ DoSetWanted(g_wantedStars); },
            [](int d){ g_wantedStars = std::clamp(g_wantedStars + d, 1, 5); } });
        rows.push_back({ "Disable Police System",    "", true, g_cfg.policeDisabled, false,
            []{ g_cfg.policeDisabled=!g_cfg.policeDisabled; QueueLua(g_cfg.policeDisabled?"pcall(function() if game.police then game.police:Disable() end end)":"pcall(function() if game.police then game.police:Enable() end end)"); LogMsg(std::string("Police Disabled: ")+(g_cfg.policeDisabled?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Disable Offences",         "", true, g_cfg.noOffences, false,
            []{ g_cfg.noOffences=!g_cfg.noOffences; QueueLua(g_cfg.noOffences?"pcall(function() if game.police then game.police:DisableOffencesGlobal(true) end end)":"pcall(function() if game.police then game.police:DisableOffencesGlobal(false) end end)"); LogMsg(std::string("Disable Offences: ")+(g_cfg.noOffences?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Mute Police Dispatch",     "", true, g_cfg.noDispatch, false,
            []{ g_cfg.noDispatch=!g_cfg.noDispatch; QueueLua(g_cfg.noDispatch?"pcall(function() if game.police then game.police:PreventDispatchSpeech(true) end end)":"pcall(function() if game.police then game.police:PreventDispatchSpeech(false) end end)"); LogMsg(std::string("Mute Dispatch: ")+(g_cfg.noDispatch?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Lock Wanted Decay",        "", true, g_cfg.lockWanted, false,
            []{ g_cfg.lockWanted=!g_cfg.lockWanted; QueueLua(g_cfg.lockWanted?"pcall(function() if game.police then game.police:PreventZonesDecay(true) end end)":"pcall(function() if game.police then game.police:PreventZonesDecay(false) end end)"); LogMsg(std::string("Lock Wanted: ")+(g_cfg.lockWanted?"ON":"OFF")); }, nullptr });
        break;

    case MenuPage::TeleportNoClip:
        rows.push_back({ "NoClip / Free-Fly (F6)",   "", true, g_noClip.load(), false, []{ DoToggleNoClip(!g_noClip.load()); }, [](int){ DoToggleNoClip(!g_noClip.load()); } });
        rows.push_back({ "NoClip Fly Speed",         "< " + std::to_string((int)g_cfg.noClipSpeed) + " m/s >", false, false, false, nullptr,
            [](int d){ g_cfg.noClipSpeed = std::clamp(g_cfg.noClipSpeed + d * 5.0f, 5.0f, 150.0f); SaveConfig(true); } });
        rows.push_back({ "New Bordeaux Spot", std::string("< ") + g_locations[g_selectedLocation].name + " >", false, false, false,
            []{ const auto& l = g_locations[g_selectedLocation]; DoTeleport(l.x, l.y, l.z, l.name); },
            [](int d){ g_selectedLocation = (g_selectedLocation + d + NUM_LOCATIONS) % NUM_LOCATIONS; } });
        rows.push_back({ "Nudge Up +5m",             "", false, false, false, []{ DoNudge(0.0f, 5.0f); }, nullptr });
        rows.push_back({ "Nudge Forward +10m",       "", false, false, false, []{ DoNudge(10.0f, 1.0f); }, nullptr });
        rows.push_back({ "Save Current Pos Bookmark","", false, false, false,
            [px, py, pz]{ std::string nm = "Spot #" + std::to_string(g_bookmarks.size() + 1); g_bookmarks.push_back({ nm, px, py, pz }); SaveBookmarks(); LogMsg("Saved " + nm); }, nullptr });
        for (size_t i = 0; i < g_bookmarks.size(); ++i) {
            auto b = g_bookmarks[i];
            rows.push_back({ "TP: " + b.name, "(Left=Del)", false, false, false,
                [b]{ DoTeleport(b.x, b.y, b.z, b.name.c_str()); },
                [i](int d){ if (d < 0 && i < g_bookmarks.size()) { g_bookmarks.erase(g_bookmarks.begin() + (ptrdiff_t)i); SaveBookmarks(); LogMsg("Deleted bookmark"); } } });
        }
        break;

    case MenuPage::Vehicles:
        rows.push_back({ "Vehicle Boost (Numpad .)", "", false, false, false, []{ DoVehicleBoost(); }, nullptr });
        rows.push_back({ "Boost Speed",              "< " + std::to_string((int)g_cfg.boostSpeed) + " >", false, false, false, []{ DoVehicleBoost(); },
            [](int d){ g_cfg.boostSpeed = std::clamp(g_cfg.boostSpeed + d * 10.0f, 20.0f, 150.0f); SaveConfig(true); } });
        rows.push_back({ "Instant Brake / Stop Car", "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); local v=p and p:GetOwner(); if v then v:SetSpeed(0.0) end end)"); LogMsg("Stopped vehicle"); }, nullptr });
        rows.push_back({ "Repair & Clean Car (F8)",  "", false, false, false, []{ DoRepairCleanCar(); }, nullptr });
        rows.push_back({ "Vehicle God Mode",         "", true, g_cfg.vehGodMode, false, []{ ApplyVehGodMode(!g_cfg.vehGodMode); }, [](int){ ApplyVehGodMode(!g_cfg.vehGodMode); } });
        rows.push_back({ "Always Clean Car",         "", true, g_cfg.alwaysCleanCar, false,
            []{ g_cfg.alwaysCleanCar=!g_cfg.alwaysCleanCar; LogMsg(std::string("Always Clean: ")+(g_cfg.alwaysCleanCar?"ON":"OFF")); SaveConfig(true); }, nullptr });
        rows.push_back({ "Bulletproof Tires",        "", true, g_cfg.bulletproofTires, false,
            []{ g_cfg.bulletproofTires=!g_cfg.bulletproofTires; QueueLua(g_cfg.bulletproofTires?"pcall(function() local v=game.game:GetActivePlayer():GetOwner(); if v then v:SetWheelsProtected(true) end end)":"pcall(function() local v=game.game:GetActivePlayer():GetOwner(); if v then v:SetWheelsProtected(false) end end)"); LogMsg(std::string("Bulletproof Tires: ")+(g_cfg.bulletproofTires?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Toggle Siren",             "", true, g_cfg.sirenOn, false,
            []{ g_cfg.sirenOn=!g_cfg.sirenOn; QueueLua(g_cfg.sirenOn?"pcall(function() local v=game.game:GetActivePlayer():GetOwner(); if v then v:SetSirenOn(true) end end)":"pcall(function() local v=game.game:GetActivePlayer():GetOwner(); if v then v:SetSirenOn(false) end end)"); LogMsg(std::string("Siren: ")+(g_cfg.sirenOn?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Toggle Headlights",        "", true, g_cfg.headlightsOn, false,
            []{ g_cfg.headlightsOn=!g_cfg.headlightsOn; QueueLua(g_cfg.headlightsOn?"pcall(function() local v=game.game:GetActivePlayer():GetOwner(); if v then v:SetLightState(true,true) end end)":"pcall(function() local v=game.game:GetActivePlayer():GetOwner(); if v then v:SetLightState(true,false) end end)"); LogMsg(std::string("Headlights: ")+(g_cfg.headlightsOn?"ON":"OFF")); }, nullptr });
        break;

    case MenuPage::VehicleSpawner:
        rows.push_back({ "Spawn Car", std::string("< ") + g_vehicles[g_selectedVehicle].name + " >", false, false, false,
            []{ DoSpawnCar(g_vehicles[g_selectedVehicle].id, g_vehicles[g_selectedVehicle].name); },
            [](int d){ g_selectedVehicle = (g_selectedVehicle + d + NUM_VEHICLES) % NUM_VEHICLES; } });
        rows.push_back({ "Spawn Boat", std::string("< ") + g_boats[g_selectedBoat].name + " >", false, false, false,
            []{ DoSpawnBoat(g_boats[g_selectedBoat].id, g_boats[g_selectedBoat].name); },
            [](int d){ g_selectedBoat = (g_selectedBoat + d + NUM_BOATS) % NUM_BOATS; } });
        for (int i = 0; i < NUM_VEHICLES; ++i) {
            const auto& v = g_vehicles[i];
            rows.push_back({ v.name, "Spawn", false, false, false, [v]{ DoSpawnCar(v.id, v.name); }, nullptr });
        }
        break;

    case MenuPage::WorldWeather:
        rows.push_back({ "Weather", std::string("< ") + g_weathers[g_selectedWeather].label + " >", false, false, false,
            []{ char buf[256]; std::snprintf(buf, sizeof(buf), "pcall(function() if game.gfx then game.gfx:SetWeatherSet('%s',0,0) end end)", g_weathers[g_selectedWeather].id); QueueLua(buf); LogMsg(std::string("Weather: ") + g_weathers[g_selectedWeather].label); },
            [](int d){ g_selectedWeather = (g_selectedWeather + d + NUM_WEATHERS) % NUM_WEATHERS; } });
        rows.push_back({ "Time: +1 Hour",            "", false, false, false,
            []{ QueueLua("pcall(function() if game.gfx then local t=game.gfx:GetTime(); if t>23 then t=t-24 end; game.gfx:SetTime(t+1,0.0) end end)"); LogMsg("Time +1 Hour"); }, nullptr });
        rows.push_back({ "Time: -1 Hour",            "", false, false, false,
            []{ QueueLua("pcall(function() if game.gfx then local t=game.gfx:GetTime(); if t<1 then t=t+24 end; game.gfx:SetTime(t-1,0.0) end end)"); LogMsg("Time -1 Hour"); }, nullptr });
        rows.push_back({ "Set Time: Noon (12:00)",   "", false, false, false,
            []{ QueueLua("pcall(function() if game.gfx then game.gfx:SetTime(12,0.0) end end)"); LogMsg("Time: 12:00"); }, nullptr });
        rows.push_back({ "Set Time: Sunset (18:00)", "", false, false, false,
            []{ QueueLua("pcall(function() if game.gfx then game.gfx:SetTime(18,0.0) end end)"); LogMsg("Time: 18:00"); }, nullptr });
        rows.push_back({ "Set Time: Midnight (00:00)","", false, false, false,
            []{ QueueLua("pcall(function() if game.gfx then game.gfx:SetTime(0,0.0) end end)"); LogMsg("Time: 00:00"); }, nullptr });
        rows.push_back({ "Game Speed", "< " + std::to_string((int)(g_cfg.gameSpeed * 100)) + "% >", false, false, false, nullptr,
            [](int d){ g_cfg.gameSpeed = std::clamp(g_cfg.gameSpeed + d * 0.25f, 0.25f, 2.0f); char b[192]; std::snprintf(b,sizeof(b),"pcall(function() if game.game then game.game:ModifyGameTime(%.2f,1) end end)",g_cfg.gameSpeed); QueueLua(b); } });
        rows.push_back({ "Traffic & Population",     "", true, g_cfg.trafficEnabled, false,
            []{ g_cfg.trafficEnabled=!g_cfg.trafficEnabled; QueueLua(g_cfg.trafficEnabled?"pcall(function() if game.traffic then game.traffic:SwitchGenerators(true); game.traffic:Populate(100) end end)":"pcall(function() if game.traffic then game.traffic:SwitchGenerators(false) end end)"); LogMsg(std::string("Population: ")+(g_cfg.trafficEnabled?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Open Season (Chaos)",      "", true, g_cfg.openSeason, false,
            []{ g_cfg.openSeason=!g_cfg.openSeason; QueueLua(g_cfg.openSeason?"pcall(function() if game.traffic then game.traffic:CloseSeason(); game.traffic:OpenSeason(1) end end)":"pcall(function() if game.traffic then game.traffic:CloseSeason() end end)"); LogMsg(std::string("Open Season: ")+(g_cfg.openSeason?"ON":"OFF")); }, nullptr });
        rows.push_back({ "Clear Dropped Weapons",    "", false, false, false,
            []{ QueueLua("pcall(function() local p=game.game:GetActivePlayer(); if p then game.game:ClearWeaponsInRadius(p:GetPos(),30) end end)"); LogMsg("Cleared dropped weapons"); }, nullptr });
        break;

    case MenuPage::CameraHud:
        rows.push_back({ "Photo Mode / Hide HUD (F9)","", true, g_cfg.photoMode, false, []{ DoTogglePhotoMode(!g_cfg.photoMode); }, nullptr });
        rows.push_back({ "Water Visibility",          "", true, g_cfg.waterVisible, false,
            []{ g_cfg.waterVisible=!g_cfg.waterVisible; QueueLua(g_cfg.waterVisible?"pcall(function() game.game:SetWaterVisibility(true) end)":"pcall(function() game.game:SetWaterVisibility(false) end)"); LogMsg(std::string("Water: ")+(g_cfg.waterVisible?"Visible":"Hidden")); }, nullptr });
        break;

    case MenuPage::Settings: {
        auto addKb = [&](const char* lbl, int* ptr) {
            std::string val = (g_rebindingKey == ptr) ? "[Press Key...]" : VkToName(*ptr);
            rows.push_back({ lbl, val, false, false, false, [ptr]{ g_rebindingKey = ptr; }, nullptr });
        };
        addKb("Open Menu Key",      &g_cfg.keyMenu);
        addKb("Open Menu Alt Key",  &g_cfg.keyMenuAlt);
        addKb("Toggle NoClip Key",  &g_cfg.keyNoClip);
        addKb("Clear Wanted Key",   &g_cfg.keyClearWanted);
        addKb("Repair Car Key",     &g_cfg.keyRepairCar);
        addKb("Photo Mode Key",     &g_cfg.keyPhotoMode);
        addKb("Vehicle Boost Key",  &g_cfg.keyBoost);
        rows.push_back({ "Show Notifications", "", true, g_cfg.showToasts, false, []{ g_cfg.showToasts = !g_cfg.showToasts; SaveConfig(true); }, nullptr });
        rows.push_back({ "UI Scale", "< " + std::to_string((int)(g_cfg.uiScale * 100.0f)) + "% >", false, false, false, nullptr,
            [](int d){ g_cfg.uiScale = std::clamp(g_cfg.uiScale + d * 0.05f, 0.75f, 1.50f); ImGui::GetIO().FontGlobalScale = g_cfg.uiScale; SaveConfig(true); } });
        rows.push_back({ "Save Config Now", "", false, false, false, []{ SaveConfig(false); }, nullptr });
        rows.push_back({ "Reset Defaults",  "", false, false, false, []{ g_cfg = ModConfig{}; ImGui::GetIO().FontGlobalScale = g_cfg.uiScale; SaveConfig(false); }, nullptr });
        break;
    }
    default: break;
    }
    return rows;
}

static void DrawMenuUI() {
    DrawToasts();

    float px, py, pz, mon;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        px = g_playerX; py = g_playerY; pz = g_playerZ;
        mon = g_walletDollars;
    }

    if (g_noClip.load() && !g_menuOpen.load()) {
        ImGui::SetNextWindowPos(ImVec2(18, 18), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.88f);
        ImGui::Begin("##nb_nc_hud", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::TextColored(ImVec4(0.25f, 0.56f, 0.98f, 1.0f), "NOCLIP ON");
        ImGui::SameLine();
        ImGui::Text("|  WASD: Fly  |  Space/Ctrl: Up/Down  |  Shift: Fast  |  %s: Off",
            VkToName(g_cfg.keyNoClip).c_str());
        if (g_fontMono) ImGui::PushFont(g_fontMono);
        ImGui::TextColored(ImVec4(0.65f, 0.67f, 0.72f, 1.0f), "Pos: (%.1f, %.1f, %.1f)", px, py, pz);
        if (g_fontMono) ImGui::PopFont();
        ImGui::End();
    }

    if (!g_menuOpen.load()) return;

    int pageIdx = static_cast<int>(g_page);
    auto rows = BuildPageRows(g_page, px, py, pz);
    int count = static_cast<int>(rows.size());
    if (count > 0) g_selIdx[pageIdx] = std::clamp(g_selIdx[pageIdx], 0, count - 1);

    std::deque<NavCmd> cmds;
    {
        std::lock_guard<std::mutex> lk(g_navMutex);
        cmds.swap(g_navQueue);
    }
    for (NavCmd c : cmds) {
        if (c == NavCmd::Back) {
            if (g_page != MenuPage::Main) {
                g_page = MenuPage::Main;
                pageIdx = 0;
                rows = BuildPageRows(g_page, px, py, pz);
                count = static_cast<int>(rows.size());
            } else {
                SetMenuOpen(false);
                return;
            }
        } else if (count > 0) {
            int& sel = g_selIdx[pageIdx];
            if (c == NavCmd::Up)         sel = (sel - 1 + count) % count;
            else if (c == NavCmd::Down)  sel = (sel + 1) % count;
            else if (c == NavCmd::Left)  {
                if (rows[sel].onStep) rows[sel].onStep(-1);
                else if (rows[sel].isToggle && rows[sel].onSelect) rows[sel].onSelect();
            }
            else if (c == NavCmd::Right) {
                if (rows[sel].onStep) rows[sel].onStep(+1);
                else if (rows[sel].isToggle && rows[sel].onSelect) rows[sel].onSelect();
            }
            else if (c == NavCmd::Select) {
                if (rows[sel].onSelect) rows[sel].onSelect();
                if (static_cast<int>(g_page) != pageIdx) {
                    pageIdx = static_cast<int>(g_page);
                    rows = BuildPageRows(g_page, px, py, pz);
                    count = static_cast<int>(rows.size());
                }
            }
        }
    }
    if (count > 0) g_selIdx[pageIdx] = std::clamp(g_selIdx[pageIdx], 0, count - 1);

    float scale   = g_cfg.uiScale;
    float panelW  = 540.0f * scale;
    float bannerH = 88.0f * scale;
    float subH    = 38.0f * scale;
    float rowH    = 44.0f * scale;
    float footerH = 58.0f * scale;
    int   maxVis  = std::min(count, 14);
    float listH   = maxVis * rowH + 8.0f;
    float totalH  = bannerH + subH + listH + footerH;

    ImGui::SetNextWindowPos(ImVec2(36.0f, 36.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, totalH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    bool open = true;
    if (ImGui::Begin("##NBMenu", &open,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 wp = ImGui::GetWindowPos();

        // 1. BANNER: NB MENU + small "by AKHDARY"
        dl->AddRectFilledMultiColor(
            wp, ImVec2(wp.x + panelW, wp.y + bannerH),
            IM_COL32(28, 68, 150, 250), IM_COL32(16, 36, 86, 250),
            IM_COL32(12, 22, 52, 250),  IM_COL32(18, 42, 102, 250));
        ImGui::SetCursorPos(ImVec2(20.0f, 11.0f * scale));
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "NB MENU");

        if (g_fontSmall) ImGui::PushFont(g_fontSmall);
        ImGui::SetCursorPos(ImVec2(21.0f, 40.0f * scale));
        ImGui::TextColored(ImVec4(0.70f, 0.82f, 1.0f, 0.90f), "by AKHDARY");
        if (g_fontSmall) ImGui::PopFont();

        if (g_fontMono) ImGui::PushFont(g_fontMono);
        ImGui::SetCursorPos(ImVec2(20.0f, 60.0f * scale));
        if (g_luaAttached.load()) {
            ImGui::TextColored(ImVec4(0.82f, 0.90f, 1.0f, 0.95f), "$%.0f  |  %.0f, %.0f, %.0f", mon, px, py, pz);
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.35f, 1.0f), "Waiting for gameplay...");
        }
        if (g_fontMono) ImGui::PopFont();

        // 2. SUBHEADER BAR
        float subY = bannerH;
        dl->AddRectFilled(ImVec2(wp.x, wp.y + subY), ImVec2(wp.x + panelW, wp.y + subY + subH), IM_COL32(8, 9, 12, 245));
        dl->AddLine(ImVec2(wp.x, wp.y + subY + subH), ImVec2(wp.x + panelW, wp.y + subY + subH), IM_COL32(48, 96, 200, 180));
        if (g_fontMono) ImGui::PushFont(g_fontMono);
        ImGui::SetCursorPos(ImVec2(14.0f, subY + (subH - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextColored(ImVec4(0.45f, 0.72f, 1.0f, 1.0f), "%s", g_pageTitles[pageIdx]);

        char cntBuf[32];
        std::snprintf(cntBuf, sizeof(cntBuf), "%d / %d", (count > 0 ? g_selIdx[pageIdx] + 1 : 0), count);
        float cw = ImGui::CalcTextSize(cntBuf).x;
        ImGui::SetCursorPos(ImVec2(panelW - cw - 14.0f, subY + (subH - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextColored(ImVec4(0.75f, 0.78f, 0.85f, 1.0f), "%s", cntBuf);
        if (g_fontMono) ImGui::PopFont();

        // 3. SCROLLABLE VERTICAL LIST
        float listY = subY + subH;
        ImGui::SetCursorPos(ImVec2(0.0f, listY));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.058f, 0.072f, 0.94f));
        if (ImGui::BeginChild("##NBVList", ImVec2(panelW, listH), false, ImGuiWindowFlags_NoScrollbar)) {
            int sel = g_selIdx[pageIdx];
            for (int i = 0; i < count; ++i) {
                bool isSel = (i == sel);
                const auto& r = rows[i];

                ImVec2 p0 = ImGui::GetCursorScreenPos();
                ImVec2 p1(p0.x + panelW, p0.y + rowH);

                if (isSel) {
                    dl->AddRectFilled(p0, p1, IM_COL32(238, 242, 250, 245));
                    dl->AddRectFilled(p0, ImVec2(p0.x + 5.0f, p1.y), IM_COL32(59, 130, 246, 255));
                    if (p1.y > wp.y + listY + listH || p0.y < wp.y + listY) {
                        ImGui::SetScrollHereY(0.5f);
                    }
                } else if (i % 2 == 1) {
                    dl->AddRectFilled(p0, p1, IM_COL32(18, 20, 26, 180));
                }

                char idBuf[32];
                std::snprintf(idBuf, sizeof(idBuf), "##nbr_%d", i);
                if (ImGui::InvisibleButton(idBuf, ImVec2(panelW, rowH))) {
                    g_selIdx[pageIdx] = i;
                    if (r.onSelect) r.onSelect();
                }

                float ty = p0.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
                ImU32 txtCol = isSel ? IM_COL32(12, 14, 20, 255) : IM_COL32(226, 230, 238, 255);
                dl->AddText(ImVec2(p0.x + 16.0f, ty), txtCol, r.label.c_str());

                if (r.isSubmenu) {
                    const char* arrow = ">";
                    float aw = ImGui::CalcTextSize(arrow).x;
                    dl->AddText(ImVec2(p1.x - aw - 16.0f, ty),
                        isSel ? IM_COL32(37, 99, 235, 255) : IM_COL32(130, 140, 160, 255), arrow);
                } else if (r.isToggle) {
                    const char* badge = r.toggleVal ? "ON" : "OFF";
                    ImU32 bCol = r.toggleVal
                        ? (isSel ? IM_COL32(22, 120, 55, 255) : IM_COL32(74, 222, 128, 255))
                        : (isSel ? IM_COL32(140, 45, 45, 255) : IM_COL32(148, 163, 184, 255));
                    float bw = ImGui::CalcTextSize(badge).x;
                    dl->AddText(ImVec2(p1.x - bw - 16.0f, ty), bCol, badge);
                } else if (!r.value.empty()) {
                    float vw = ImGui::CalcTextSize(r.value.c_str()).x;
                    dl->AddText(ImVec2(p1.x - vw - 16.0f, ty),
                        isSel ? IM_COL32(30, 64, 175, 255) : IM_COL32(147, 197, 253, 255),
                        r.value.c_str());
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // 4. FOOTER CONTROLS BAR
        float footY = listY + listH;
        dl->AddRectFilled(ImVec2(wp.x, wp.y + footY), ImVec2(wp.x + panelW, wp.y + totalH), IM_COL32(8, 9, 12, 248));
        dl->AddLine(ImVec2(wp.x, wp.y + footY), ImVec2(wp.x + panelW, wp.y + footY), IM_COL32(42, 46, 58, 255));
        if (g_fontMono) ImGui::PushFont(g_fontMono);
        ImGui::SetCursorPos(ImVec2(14.0f, footY + 7.0f * scale));
        ImGui::TextColored(ImVec4(0.60f, 0.64f, 0.72f, 1.0f), "Up/Down:Move  Left/Right:Edit");
        ImGui::SetCursorPos(ImVec2(14.0f, footY + 31.0f * scale));
        ImGui::TextColored(ImVec4(0.60f, 0.64f, 0.72f, 1.0f), "Enter:Select  Backspace:%s",
            (g_page == MenuPage::Main) ? "Close" : "Back");
        if (g_fontMono) ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

static void RenderOverlay(IDXGISwapChain* pSwapChain) {
    if (!g_imguiInit) {
        if (FAILED(pSwapChain->GetDevice(IID_PPV_ARGS(&g_pd3dDevice)))) return;
        g_pd3dDevice->GetImmediateContext(&g_pd3dContext);
        DXGI_SWAP_CHAIN_DESC sd{};
        pSwapChain->GetDesc(&sd);
        g_hwnd = sd.OutputWindow;
        CreateRTV(pSwapChain);

        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;

        ImFontConfig fontCfg;
        fontCfg.OversampleH = 2;
        fontCfg.OversampleV = 2;
        g_fontUI = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 26.0f, &fontCfg);
        if (!g_fontUI) g_fontUI = io.Fonts->AddFontDefault();
        g_fontSmall = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.0f, &fontCfg);
        if (!g_fontSmall) g_fontSmall = g_fontUI;
        g_fontMono = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 20.0f, &fontCfg);
        if (!g_fontMono) g_fontMono = g_fontUI;
        io.FontGlobalScale = g_cfg.uiScale;

        ImGui::StyleColorsDark();
        ImGuiStyle& st = ImGui::GetStyle();
        st.WindowRounding    = 8.0f;
        st.ChildRounding     = 6.0f;
        st.FrameRounding     = 5.0f;
        st.ScrollbarRounding = 6.0f;
        st.WindowBorderSize  = 1.0f;
        st.FrameBorderSize   = 1.0f;
        st.FramePadding      = ImVec2(12.0f, 6.0f);
        st.ItemSpacing       = ImVec2(8.0f, 6.0f);
        ImVec4* col = st.Colors;
        col[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.075f, 0.090f, 0.96f);
        col[ImGuiCol_Border]   = ImVec4(0.180f, 0.180f, 0.215f, 1.00f);

        ImGui_ImplWin32_Init(g_hwnd);
        ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dContext);

        g_origWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(hkWndProc)));
        g_imguiInit = true;
        LogMsg("NB Menu v1.0.0 by AKHDARY ready! Press Insert or F4 to open.");
    }

    if (!g_mainRTV) CreateRTV(pSwapChain);
    if (!g_mainRTV) return;

    ImGui::GetIO().MouseDrawCursor = false;

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    DrawMenuUI();

    ImGui::Render();
    g_pd3dContext->OMSetRenderTargets(1, &g_mainRTV, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

static HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    RenderOverlay(pSwapChain);
    return oPresent(pSwapChain, SyncInterval, Flags);
}

static HRESULT STDMETHODCALLTYPE hkPresent1(
    IDXGISwapChain1* pSwapChain, UINT SyncInterval, UINT Flags, const DXGI_PRESENT_PARAMETERS* pParams) {
    RenderOverlay(pSwapChain);
    return oPresent1(pSwapChain, SyncInterval, Flags, pParams);
}

static HRESULT STDMETHODCALLTYPE hkResizeBuffers(
    IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    CleanupRTV();
    return oResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

static bool InitDXGIHooks() {
    WNDCLASSEXA wc = { sizeof(WNDCLASSEXA), CS_CLASSDC, DefWindowProcA, 0, 0,
                       GetModuleHandleA(nullptr), nullptr, nullptr, nullptr, nullptr, "M3CM_Dummy", nullptr };
    RegisterClassExA(&wc);
    HWND hWnd = CreateWindowA(wc.lpszClassName, "", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100,
                              nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* pSC = nullptr;
    ID3D11Device* pDev = nullptr;
    ID3D11DeviceContext* pCtx = nullptr;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &sd, &pSC, &pDev, &fl, &pCtx);

    if (FAILED(hr) || !pSC) {
        DestroyWindow(hWnd);
        UnregisterClassA(wc.lpszClassName, wc.hInstance);
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(pSC);
    void* pPresent       = vtable[8];
    void* pResizeBuffers = vtable[13];

    void* pPresent1 = nullptr;
    IDXGISwapChain1* pSC1 = nullptr;
    if (SUCCEEDED(pSC->QueryInterface(IID_PPV_ARGS(&pSC1))) && pSC1) {
        void** vtable1 = *reinterpret_cast<void***>(pSC1);
        pPresent1 = vtable1[22];
        pSC1->Release();
    }

    pSC->Release();
    pCtx->Release();
    pDev->Release();
    DestroyWindow(hWnd);
    UnregisterClassA(wc.lpszClassName, wc.hInstance);

    MH_CreateHook(pPresent, reinterpret_cast<void*>(&hkPresent), reinterpret_cast<void**>(&oPresent));
    MH_CreateHook(pResizeBuffers, reinterpret_cast<void*>(&hkResizeBuffers), reinterpret_cast<void**>(&oResizeBuffers));
    if (pPresent1) {
        MH_CreateHook(pPresent1, reinterpret_cast<void*>(&hkPresent1), reinterpret_cast<void**>(&oPresent1));
    }
    return true;
}

static DWORD WINAPI InitThread(LPVOID) {
    InitCustomDir();
    g_logFile.open(g_customDir + "\\menu.log", std::ios::out | std::ios::trunc);
    LogMsg("NB Menu v1.0.0 by AKHDARY starting...", false);
    LoadConfig();

    Sleep(1200);

    if (MH_Initialize() != MH_OK) {
        LogMsg("MH_Initialize failed!", false);
        return 1;
    }

    uintptr_t hksTickAddr = 0;
    if (ResolveMafia3HksAddresses(hksTickAddr)) {
        MH_CreateHook(reinterpret_cast<void*>(hksTickAddr),
                      reinterpret_cast<void*>(&hkHksTick),
                      reinterpret_cast<void**>(&oHksTick));
    } else {
        LogMsg("Failed to resolve Mafia III HKS addresses!", false);
    }

    for (int attempt = 1; attempt <= 10; ++attempt) {
        if (InitDXGIHooks()) {
            LogMsg("DXGI hooks initialized on attempt " + std::to_string(attempt), false);
            break;
        }
        Sleep(500);
    }

    MH_EnableHook(MH_ALL_HOOKS);
    LogMsg("All hooks enabled.", false);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_selfModule = hModule;
        DisableThreadLibraryCalls(hModule);
        if (!InitVersionProxy()) return FALSE;
        if (IsTargetGameProcess()) {
            CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
        }
    }
    return TRUE;
}
