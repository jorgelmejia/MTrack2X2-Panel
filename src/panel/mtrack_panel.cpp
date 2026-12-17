// mtrack_panel.cpp — Single-file Win32 + Direct2D Control Panel for M-Audio M-Track 2X2
//
// Features:
//   - Direct Kernel Streaming (IOCTL_KS_PROPERTY) control & ~30 Hz peak metering
//   - Device hot-plug / sleep-wake auto-reconnect
//   - Dark Windows 11 title bar (DWMWA_USE_IMMERSIVE_DARK_MODE)
//   - Custom built-in studio icon (window & system tray, zero external .ico needed)
//   - Single-instance mutex guard (re-launching brings existing window to front)
//   - Remember window X/Y position, PIN, MINI, and AUTO 128 in HKCU\Software\MTrack2X2Panel
//   - Start minimized to tray on Windows startup (--tray flag in HKCU Run key)
//   - Always-on-top PIN toggle button
//   - Borderless, draggable compact MINI meter mode (click background to drag)
//   - Clickable red Clip Indicator LEDs (>= -0.3 dBFS latch, click to clear)
//   - Main Windows audio volume slider + Mute toggle + Mouse-wheel (2% step, Shift=5%)
//   - Per-App Volume Mixer (live Core Audio sessions for Ableton, browsers, etc.)
//   - Hover hand cursor (IDC_HAND) over interactive controls
//   - dBFS scale ruler (-60 to 0 dB) with vertical gridlines and peak-hold ticks
//   - Round-trip latency readout in milliseconds and samples
//   - Ableton Live 12 Suite detection badge + optional AUTO 128 buffer profile toggle
//   - System tray icon (left-click show/hide, right-click quick menu)
//
// Build (x64 Native Tools Command Prompt for VS 2022):
//   taskkill /F /IM MTrackPanel.exe 2>nul
//   cl /nologo /std:c++20 /EHsc /O2 /W4 /utf-8 /DUNICODE /D_UNICODE src\panel\mtrack_panel.cpp /Fe:build\Release\MTrackPanel.exe /Fo:build\Release\mtrack_panel.obj /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib advapi32.lib shell32.lib d2d1.lib dwrite.lib ole32.lib uuid.lib dwmapi.lib

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "dwmapi.lib")

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

// ---- Direct KS constants & GUIDs ----
static constexpr DWORD IOCTL_KS_PROPERTY_CODE   = 0x002F0003;
static constexpr ULONG KSPROPERTY_TYPE_GET_FLAG = 1;
static constexpr ULONG KSPROPERTY_TYPE_SET_FLAG = 2;

static constexpr GUID GUID_MTRACK_A = {
    0x55A8C0F3, 0x67A0, 0x4AF8, {0x9C, 0x0D, 0xEC, 0x86, 0xAE, 0x3F, 0x67, 0x89}
};
static constexpr GUID GUID_MTRACK_B = {
    0xEC564D60, 0x879D, 0x44B9, {0x8A, 0xFF, 0x9B, 0x96, 0x56, 0xA8, 0x0B, 0x36}
};

#pragma pack(push, 1)
struct KsPropertyHeader {
    GUID  Set;
    ULONG Id;
    ULONG Flags;
};
struct Latencies {
    uint32_t inputSamples;
    uint32_t outputSamples;
};
#pragma pack(pop)

static const wchar_t* kInstancesKey =
    L"Software\\inMusic\\Audio\\Drivers\\{CA784DF8-1107-4E0A-85B1-B8B06538EB51}"
    L"\\01020304630700000B400000DECAFBAD\\Instances";

// ---- Registry constants ----
static const wchar_t* kStartupRunKey  = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kStartupValName = L"MTrack2X2Panel";
static const wchar_t* kSettingsKey    = L"Software\\MTrack2X2Panel";
static const wchar_t* kMutexName      = L"Local\\MTrack2X2Panel_SingleInstance";
static const wchar_t* kWndClassName   = L"MTrack2X2PanelWnd";

// ---- UI & Tray constants ----
static constexpr UINT     WM_TRAYICON   = WM_APP + 1;
static constexpr UINT     WM_SHOW_PANEL = WM_APP + 2;
static constexpr UINT_PTR TIMER_METERS  = 1;
static constexpr UINT_PTR TIMER_STATUS  = 2;
static constexpr int      WIN_W         = 540;
static constexpr int      WIN_H_FULL    = 508;
static constexpr int      WIN_H_MINI    = 286;
static constexpr int      APP_ROW_H     = 30;
static constexpr int      MAX_APP_ROWS  = 4;

static constexpr UINT IDM_SHOW          = 1001;
static constexpr UINT IDM_AUTO_128      = 1002;
static constexpr UINT IDM_PIN           = 1003;
static constexpr UINT IDM_MINI          = 1004;
static constexpr UINT IDM_STARTUP       = 1005;
static constexpr UINT IDM_EXIT          = 1006;
static constexpr UINT IDM_BUF_BASE      = 2000;
static constexpr UINT IDM_RATE_BASE     = 3000;

static constexpr uint32_t kBuffers[]      = { 32, 64, 128, 256, 512, 1024 };
static constexpr uint32_t kRates[]        = { 44100, 48000, 88200, 96000, 176400, 192000 };
static const wchar_t*     kRateLabels[]   = { L"44.1k", L"48k", L"88.2k", L"96k", L"176.4k", L"192k" };
static constexpr int      kScaleTicks[]   = { -60, -48, -36, -24, -12, -6, 0 };

// Master volume slider track geometry
static constexpr float VOL_TRACK_X1 = 104.0f;
static constexpr float VOL_TRACK_X2 = 468.0f;
static constexpr float VOL_TRACK_Y  = 251.0f;
static constexpr float VOL_TRACK_H  = 8.0f;

// Per-app slider geometry (X coords)
static constexpr float APP_SLIDER_X1 = 210.0f;
static constexpr float APP_SLIDER_X2 = 468.0f;
static constexpr float APP_CARD_TOP  = 502.0f;

enum class BtnKind { Buffer, Rate, AutoToggle, PinToggle, MiniToggle, MuteToggle, AppsToggle };

struct HitButton {
    D2D1_RECT_F    rect;
    BtnKind        kind;
    uint32_t       value;
    const wchar_t* label;
};

struct AppSessionItem {
    DWORD                  pid = 0;
    std::wstring           name;
    float                  volume = 1.0f;
    BOOL                   muted = FALSE;
    ISimpleAudioVolume*    vol = nullptr;
};

struct AppState {
    HWND                      hwnd = nullptr;
    HANDLE                    hDev = INVALID_HANDLE_VALUE;
    HICON                     hAppIcon = nullptr;
    NOTIFYICONDATAW           nid{};
    bool                      trayAdded = false;

    // Direct2D / DirectWrite
    ID2D1Factory*             d2dFactory = nullptr;
    ID2D1HwndRenderTarget*    rt = nullptr;
    IDWriteFactory*           dwFactory = nullptr;
    IDWriteTextFormat*        fmtTitle = nullptr;
    IDWriteTextFormat*        fmtLabel = nullptr;
    IDWriteTextFormat*        fmtSmall = nullptr;
    IDWriteTextFormat*        fmtTick  = nullptr;
    IDWriteTextFormat*        fmtBadge = nullptr;
    IDWriteTextFormat*        fmtBtn   = nullptr;
    ID2D1SolidColorBrush*     brush = nullptr;
    ID2D1LinearGradientBrush* meterGrad = nullptr;

    // Windows Core Audio master volume & session manager
    IMMDeviceEnumerator*      mmEnum = nullptr;
    IAudioEndpointVolume*     epVol = nullptr;
    IAudioSessionManager2*    sessMgr = nullptr;
    float                     masterVol = 1.0f;
    BOOL                      masterMuted = FALSE;
    bool                      draggingVol = false;

    // Per-app sessions
    bool                      showApps = false;
    std::vector<AppSessionItem> apps;
    int                       draggingAppIdx = -1;

    // Device state
    bool                      connected = false;
    int                       ksFailStreak = 0;
    uint32_t                  sampleRate = 0;
    uint32_t                  bufferSize = 0;
    uint32_t                  usbHighSpeed = 0;
    uint32_t                  latIn = 0;
    uint32_t                  latOut = 0;
    std::wstring              statusMsg = L"Ready";

    // Window mode toggles & saved position
    bool                      alwaysOnTop = false;
    bool                      miniMode = false;
    int                       savedX = CW_USEDEFAULT;
    int                       savedY = CW_USEDEFAULT;

    // Ableton Live 12 watcher state
    bool                      abletonRunning = false;
    bool                      prevAbletonRunning = false;
    bool                      autoProfile128 = true;
    uint32_t                  restoreBufferSize = 256;

    // Meter state (dBFS smoothed + peak hold + clip latch)
    float                     inDb[2]       = { -60.f, -60.f };
    float                     outDb[2]      = { -60.f, -60.f };
    float                     inHold[2]     = { -60.f, -60.f };
    float                     outHold[2]    = { -60.f, -60.f };
    int                       inHoldCnt[2]  = { 0, 0 };
    int                       outHoldCnt[2] = { 0, 0 };
    bool                      inClip[2]     = { false, false };
    bool                      outClip[2]    = { false, false };

    std::vector<HitButton>    buttons;
    int                       hoverIdx = -1;
    bool                      hoverInteractive = false;
};

static AppState g;

template<class T> static void SafeRelease(T** pp) {
    if (*pp) { (*pp)->Release(); *pp = nullptr; }
}

static void ClearAppSessions() {
    for (auto& s : g.apps) SafeRelease(&s.vol);
    g.apps.clear();
    g.draggingAppIdx = -1;
}

static int GetCurrentWindowHeight() {
    if (g.miniMode) return WIN_H_MINI;
    int h = WIN_H_FULL;
    if (g.showApps) {
        int rows = std::clamp(static_cast<int>(g.apps.size()), 1, MAX_APP_ROWS);
        h = static_cast<int>(APP_CARD_TOP) + 36 + rows * APP_ROW_H + 14;
    }
    return h;
}

// ---- Settings Persistence (HKCU\Software\MTrack2X2Panel) ----
static void LoadSettings() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return;

    auto readDword = [&](const wchar_t* name, DWORD def) -> DWORD {
        DWORD val = def, sz = sizeof(val), type = 0;
        if (RegQueryValueExW(hKey, name, nullptr, &type, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS &&
            type == REG_DWORD) {
            return val;
        }
        return def;
    };

    g.alwaysOnTop    = readDword(L"Pin", 0) != 0;
    g.miniMode       = readDword(L"Mini", 0) != 0;
    g.autoProfile128 = readDword(L"Auto128", 1) != 0;
    g.showApps       = readDword(L"ShowApps", 0) != 0;
    DWORD x = readDword(L"PosX", 0xFFFFFFFF);
    DWORD y = readDword(L"PosY", 0xFFFFFFFF);
    if (x != 0xFFFFFFFF && y != 0xFFFFFFFF) {
        int ix = static_cast<int>(x);
        int iy = static_cast<int>(y);
        // Basic sanity check so window doesn't spawn off-screen
        if (ix > -200 && ix < 6000 && iy > -200 && iy < 4000) {
            g.savedX = ix;
            g.savedY = iy;
        }
    }
    RegCloseKey(hKey);
}

static void SaveSettings() {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS)
        return;

    auto writeDword = [&](const wchar_t* name, DWORD val) {
        RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    };

    writeDword(L"Pin", g.alwaysOnTop ? 1 : 0);
    writeDword(L"Mini", g.miniMode ? 1 : 0);
    writeDword(L"Auto128", g.autoProfile128 ? 1 : 0);
    writeDword(L"ShowApps", g.showApps ? 1 : 0);

    if (g.hwnd) {
        RECT rc{};
        if (GetWindowRect(g.hwnd, &rc)) {
            writeDword(L"PosX", static_cast<DWORD>(rc.left));
            writeDword(L"PosY", static_cast<DWORD>(rc.top));
        }
    }
    RegCloseKey(hKey);
}

// ---- Launch at Windows Startup (HKCU Run, passes --tray) ----
static bool IsStartupEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return false;
    wchar_t val[1024]{};
    DWORD size = sizeof(val);
    DWORD type = 0;
    LONG rc = RegQueryValueExW(hKey, kStartupValName, nullptr, &type, reinterpret_cast<LPBYTE>(val), &size);
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && val[0] != L'\0');
}

static bool SetStartupEnabled(bool enable) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunKey, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return false;

    LONG rc = ERROR_SUCCESS;
    if (enable) {
        wchar_t exePath[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            RegCloseKey(hKey);
            return false;
        }
        std::wstring cmd = L"\"";
        cmd += exePath;
        cmd += L"\" --tray";
        rc = RegSetValueExW(hKey, kStartupValName, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(hKey, kStartupValName);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }

    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS);
}

// ---- Custom procedural studio icon (32x32 ARGB) ----
static HICON CreateStudioIcon() {
    const int sz = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size        = sizeof(bi);
    bi.bV5Width       = sz;
    bi.bV5Height      = -sz;
    bi.bV5Planes      = 1;
    bi.bV5BitCount    = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask     = 0x00FF0000;
    bi.bV5GreenMask   = 0x0000FF00;
    bi.bV5BlueMask    = 0x000000FF;
    bi.bV5AlphaMask   = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    auto* px = static_cast<uint32_t*>(bits);
    for (int y = 0; y < sz; ++y) {
        for (int x = 0; x < sz; ++x) {
            int dx = (x < 6) ? (6 - x) : (x > 25 ? x - 25 : 0);
            int dy = (y < 6) ? (6 - y) : (y > 25 ? y - 25 : 0);
            int dist2 = dx * dx + dy * dy;
            if (dist2 > 36) {
                px[y * sz + x] = 0x00000000;
            } else if (dist2 >= 25 || x == 0 || x == 31 || y == 0 || y == 31) {
                px[y * sz + x] = 0xFF38BDF8;
            } else {
                px[y * sz + x] = 0xFF0F172A;
            }
        }
    }

    auto drawBar = [&](int x0, int x1, int topY, int botY) {
        for (int y = topY; y <= botY; ++y) {
            uint32_t col = 0xFF10B981;
            if (y < 12)      col = 0xFFEF4444;
            else if (y < 17) col = 0xFFF59E0B;
            for (int x = x0; x <= x1; ++x) {
                px[y * sz + x] = col;
            }
        }
    };
    drawBar(7, 11, 14, 24);
    drawBar(14, 18, 8, 24);
    drawBar(21, 25, 11, 24);

    HBITMAP hMask = CreateBitmap(sz, sz, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = hColor;
    ii.hbmMask = hMask;
    HICON hIcon = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    DeleteObject(hMask);
    return hIcon ? hIcon : LoadIconW(nullptr, IDI_APPLICATION);
}

// ---- Windows Core Audio (Master Volume + Per-App Sessions) ----
static void InitCoreAudio() {
    SafeRelease(&g.epVol);
    SafeRelease(&g.sessMgr);
    if (!g.mmEnum) {
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&g.mmEnum));
        if (FAILED(hr)) return;
    }
    IMMDevice* dev = nullptr;
    if (SUCCEEDED(g.mmEnum->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
        dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&g.epVol));
        dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&g.sessMgr));
        dev->Release();
    }
}

static std::wstring GetProcessBaseName(DWORD pid) {
    if (pid == 0) return L"System Sounds";
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return L"App #" + std::to_wstring(pid);
    wchar_t buf[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    std::wstring name = L"App #" + std::to_wstring(pid);
    if (QueryFullProcessImageNameW(hProc, 0, buf, &sz)) {
        std::wstring full(buf);
        size_t pos = full.find_last_of(L"\\/");
        name = (pos != std::wstring::npos) ? full.substr(pos + 1) : full;
        if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0) {
            name.resize(name.size() - 4);
        }
        if (name.size() > 20) name = name.substr(0, 19) + L"\u2026";
    }
    CloseHandle(hProc);
    return name;
}

static void PollAppSessions() {
    if (!g.showApps || g.draggingAppIdx >= 0) return;
    if (!g.sessMgr) InitCoreAudio();
    if (!g.sessMgr) return;

    ClearAppSessions();

    IAudioSessionEnumerator* enumer = nullptr;
    if (FAILED(g.sessMgr->GetSessionEnumerator(&enumer)) || !enumer) return;

    int count = 0;
    enumer->GetCount(&count);
    for (int i = 0; i < count && static_cast<int>(g.apps.size()) < MAX_APP_ROWS; ++i) {
        IAudioSessionControl* ctl = nullptr;
        if (FAILED(enumer->GetSession(i, &ctl)) || !ctl) continue;

        AudioSessionState st = AudioSessionStateExpired;
        ctl->GetState(&st);

        IAudioSessionControl2* ctl2 = nullptr;
        ISimpleAudioVolume* sVol = nullptr;
        if (st == AudioSessionStateActive &&
            SUCCEEDED(ctl->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&ctl2))) &&
            SUCCEEDED(ctl->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&sVol)))) {
            DWORD pid = 0;
            ctl2->GetProcessId(&pid);

            bool dup = false;
            for (const auto& ex : g.apps) {
                if (ex.pid == pid) { dup = true; break; }
            }
            if (!dup) {
                AppSessionItem item{};
                item.pid = pid;
                item.vol = sVol;
                sVol->AddRef();
                sVol->GetMasterVolume(&item.volume);
                sVol->GetMute(&item.muted);
                item.name = GetProcessBaseName(pid);
                g.apps.push_back(std::move(item));
            }
        }
        SafeRelease(&sVol);
        SafeRelease(&ctl2);
        ctl->Release();
    }
    enumer->Release();
}

static void PollMasterVolume() {
    if (!g.epVol) InitCoreAudio();
    if (!g.epVol || g.draggingVol) return;

    float v = 0.0f;
    BOOL m = FALSE;
    if (SUCCEEDED(g.epVol->GetMasterVolumeLevelScalar(&v))) g.masterVol = std::clamp(v, 0.0f, 1.0f);
    if (SUCCEEDED(g.epVol->GetMute(&m))) g.masterMuted = m;
}

static void SetMasterVolume(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    g.masterVol = v;
    if (!g.epVol) InitCoreAudio();
    if (g.epVol) {
        g.epVol->SetMasterVolumeLevelScalar(v, nullptr);
        if (g.masterMuted && v > 0.0f) {
            g.masterMuted = FALSE;
            g.epVol->SetMute(FALSE, nullptr);
        }
    }
}

static void ToggleMasterMute() {
    if (!g.epVol) InitCoreAudio();
    if (g.epVol) {
        g.masterMuted = !g.masterMuted;
        g.epVol->SetMute(g.masterMuted, nullptr);
    }
}

// ---- Process Watcher ----
static bool IsAbletonRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"Ableton Live 12 Suite.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"Ableton Live 12 Standard.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"Ableton Live 12 Intro.exe") == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// ---- Direct KS Helpers (with hot-plug / reconnect) ----
static std::wstring FindLastPath() {
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kInstancesKey, 0, KEY_READ | KEY_WOW64_32KEY, &hRoot) != ERROR_SUCCESS)
        return {};

    wchar_t subName[256];
    DWORD subLen = 256;
    std::wstring result;
    for (DWORD i = 0; RegEnumKeyExW(hRoot, i, subName, &subLen, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i) {
        HKEY hInst = nullptr;
        if (RegOpenKeyExW(hRoot, subName, 0, KEY_READ, &hInst) == ERROR_SUCCESS) {
            wchar_t pathBuf[1024]{};
            DWORD pathSize = sizeof(pathBuf);
            DWORD type = 0;
            if (RegQueryValueExW(hInst, L"LastPath", nullptr, &type, reinterpret_cast<LPBYTE>(pathBuf), &pathSize) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ)) {
                result = pathBuf;
                RegCloseKey(hInst);
                break;
            }
            RegCloseKey(hInst);
        }
        subLen = 256;
    }
    RegCloseKey(hRoot);
    return result;
}

static void CloseDeviceHandle() {
    if (g.hDev != INVALID_HANDLE_VALUE) {
        CloseHandle(g.hDev);
        g.hDev = INVALID_HANDLE_VALUE;
    }
    g.connected = false;
    g.ksFailStreak = 0;
}

static bool KsGet(const GUID& set, ULONG id, void* outBuf, DWORD outSize) {
    if (g.hDev == INVALID_HANDLE_VALUE) return false;
    KsPropertyHeader prop{ set, id, KSPROPERTY_TYPE_GET_FLAG };
    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(g.hDev, IOCTL_KS_PROPERTY_CODE,
                              &prop, sizeof(prop),
                              outBuf, outSize,
                              &bytes, nullptr);
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_FILE_NOT_FOUND || err == ERROR_INVALID_HANDLE) {
            CloseDeviceHandle();
            g.statusMsg = L"Device disconnected (retrying...)";
        }
    }
    return ok != FALSE;
}

static bool KsSet(const GUID& set, ULONG id, const void* inData, DWORD inSize) {
    if (g.hDev == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> buf(sizeof(KsPropertyHeader) + inSize);
    KsPropertyHeader prop{ set, id, KSPROPERTY_TYPE_SET_FLAG };
    std::memcpy(buf.data(), &prop, sizeof(prop));
    if (inData && inSize > 0) std::memcpy(buf.data() + sizeof(prop), inData, inSize);
    DWORD bytes = 0;
    return DeviceIoControl(g.hDev, IOCTL_KS_PROPERTY_CODE,
                           buf.data(), static_cast<DWORD>(buf.size()),
                           const_cast<void*>(inData), inSize,
                           &bytes, nullptr) != FALSE;
}

static void EnsureDevice() {
    if (g.hDev != INVALID_HANDLE_VALUE) return;
    std::wstring path = FindLastPath();
    if (path.empty()) {
        g.connected = false;
        g.statusMsg = L"Device path not found";
        return;
    }
    g.hDev = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
    g.connected = (g.hDev != INVALID_HANDLE_VALUE);
    if (g.connected) {
        g.ksFailStreak = 0;
        uint32_t tmp[64]{};
        KsGet(GUID_MTRACK_A, 0x16, tmp, sizeof(tmp));
        KsGet(GUID_MTRACK_A, 0x17, tmp, sizeof(tmp));
        g.statusMsg = L"Connected (Direct KS)";
    } else {
        g.statusMsg = L"Waiting for M-Track 2X2...";
    }
}

static void ApplyWindowMode();

static void PollStatus() {
    EnsureDevice();
    PollMasterVolume();

    int prevApps = static_cast<int>(g.apps.size());
    PollAppSessions();
    if (g.showApps && !g.miniMode && static_cast<int>(g.apps.size()) != prevApps) {
        ApplyWindowMode();
    }

    if (g.connected) {
        uint32_t v = 0;
        bool okAny = false;
        if (KsGet(GUID_MTRACK_A, 0x04, &v, sizeof(v))) { g.sampleRate = v; okAny = true; }
        if (KsGet(GUID_MTRACK_A, 0x05, &v, sizeof(v))) { g.bufferSize = v; okAny = true; }
        if (KsGet(GUID_MTRACK_A, 0x12, &v, sizeof(v))) { g.usbHighSpeed = v; okAny = true; }

        if (!okAny) {
            if (++g.ksFailStreak >= 3) {
                CloseDeviceHandle();
                g.statusMsg = L"Reconnecting to device...";
            }
        } else {
            g.ksFailStreak = 0;
        }

        Latencies lat{};
        if (KsGet(GUID_MTRACK_B, 0x13, &lat, sizeof(lat))) {
            g.latIn = lat.inputSamples;
            g.latOut = lat.outputSamples;
        }
    }

    // Ableton Live 12 state transitions
    g.abletonRunning = IsAbletonRunning();
    if (g.autoProfile128 && g.connected && g.abletonRunning != g.prevAbletonRunning) {
        if (g.abletonRunning) {
            if (g.bufferSize != 0 && g.bufferSize != 128) g.restoreBufferSize = g.bufferSize;
            uint32_t target = 128;
            if (KsSet(GUID_MTRACK_A, 0x05, &target, sizeof(target))) {
                g.bufferSize = target;
                g.statusMsg = L"Ableton detected -> auto 128 smp";
            }
        } else {
            uint32_t target = (g.restoreBufferSize >= 32 && g.restoreBufferSize <= 2048)
                                  ? g.restoreBufferSize : 256;
            if (KsSet(GUID_MTRACK_A, 0x05, &target, sizeof(target))) {
                g.bufferSize = target;
                g.statusMsg = L"Ableton closed -> restored " + std::to_wstring(target) + L" smp";
            }
        }
    }
    g.prevAbletonRunning = g.abletonRunning;
}

static float RawToDb(uint32_t raw) {
    if (raw == 0) return -60.0f;
    double lin = static_cast<double>(raw) / 2147483647.0;
    float db = static_cast<float>(20.0 * std::log10(std::max(lin, 1e-6)));
    return std::clamp(db, -60.0f, 0.0f);
}

static void PollMeters() {
    if (!g.connected) return;
    uint32_t inPeaks[64]{}, outPeaks[64]{};
    bool okIn  = KsGet(GUID_MTRACK_A, 0x16, inPeaks, sizeof(inPeaks));
    bool okOut = KsGet(GUID_MTRACK_A, 0x17, outPeaks, sizeof(outPeaks));

    for (int i = 0; i < 2; ++i) {
        if (okIn) {
            float target = RawToDb(inPeaks[i]);
            g.inDb[i] = (target > g.inDb[i]) ? target : std::max(-60.0f, g.inDb[i] - 1.8f);
            if (target >= -0.3f) g.inClip[i] = true;
            if (target >= g.inHold[i]) { g.inHold[i] = target; g.inHoldCnt[i] = 28; }
            else if (g.inHoldCnt[i] > 0) --g.inHoldCnt[i];
            else g.inHold[i] = std::max(-60.0f, g.inHold[i] - 0.8f);
        }
        if (okOut) {
            float target = RawToDb(outPeaks[i]);
            g.outDb[i] = (target > g.outDb[i]) ? target : std::max(-60.0f, g.outDb[i] - 1.8f);
            if (target >= -0.3f) g.outClip[i] = true;
            if (target >= g.outHold[i]) { g.outHold[i] = target; g.outHoldCnt[i] = 28; }
            else if (g.outHoldCnt[i] > 0) --g.outHoldCnt[i];
            else g.outHold[i] = std::max(-60.0f, g.outHold[i] - 0.8f);
        }
    }
}

static void ApplyBuffer(uint32_t samples) {
    EnsureDevice();
    if (KsSet(GUID_MTRACK_A, 0x05, &samples, sizeof(samples))) {
        g.bufferSize = samples;
        if (!g.abletonRunning) g.restoreBufferSize = samples;
        g.statusMsg = L"Buffer set to " + std::to_wstring(samples) + L" samples";
        PollStatus();
    } else {
        g.statusMsg = L"Buffer SET failed (err " + std::to_wstring(GetLastError()) + L")";
    }
    if (g.hwnd) InvalidateRect(g.hwnd, nullptr, FALSE);
}

static void ApplyRate(uint32_t hz) {
    EnsureDevice();
    if (KsSet(GUID_MTRACK_A, 0x04, &hz, sizeof(hz))) {
        g.sampleRate = hz;
        g.statusMsg = L"Sample rate set to " + std::to_wstring(hz) + L" Hz";
        PollStatus();
    } else {
        g.statusMsg = L"Rate SET failed (stop audio streams first)";
    }
    if (g.hwnd) InvalidateRect(g.hwnd, nullptr, FALSE);
}

static void ApplyWindowMode() {
    if (!g.hwnd) return;
    DWORD style = g.miniMode
        ? (WS_POPUP | WS_VISIBLE)
        : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | (IsWindowVisible(g.hwnd) ? WS_VISIBLE : 0));
    SetWindowLongW(g.hwnd, GWL_STYLE, static_cast<LONG>(style));

    int targetH = GetCurrentWindowHeight();
    RECT wr{ 0, 0, WIN_W, targetH };
    AdjustWindowRect(&wr, style, FALSE);

    SetWindowPos(
        g.hwnd,
        g.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
        0, 0, wr.right - wr.left, wr.bottom - wr.top,
        SWP_NOMOVE | SWP_NOACTIVATE | SWP_FRAMECHANGED
    );

    if (!g.miniMode) {
        BOOL useDark = TRUE;
        DwmSetWindowAttribute(g.hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
    }
    InvalidateRect(g.hwnd, nullptr, FALSE);
}

// ---- Direct2D Resources ----
static void BuildButtonLayout() {
    g.buttons.clear();
    const float startX = 24.0f;
    const float gap = 8.0f;
    const float btnW = 75.0f;
    const float btnH = 34.0f;

    // Header controls (PIN + MINI)
    g.buttons.push_back({ D2D1::RectF(330.0f, 17.0f, 376.0f, 41.0f), BtnKind::PinToggle,  0, L"PIN" });
    g.buttons.push_back({ D2D1::RectF(382.0f, 17.0f, 430.0f, 41.0f), BtnKind::MiniToggle, 0, L"MINI" });

    // Master Volume Mute button
    g.buttons.push_back({ D2D1::RectF(24.0f, 240.0f, 92.0f, 270.0f), BtnKind::MuteToggle, 0, L"VOL" });

    // Buffer row
    static wchar_t bufLbl[6][16];
    for (int i = 0; i < 6; ++i) {
        float x = startX + i * (btnW + gap);
        swprintf_s(bufLbl[i], L"%u", kBuffers[i]);
        g.buttons.push_back({ D2D1::RectF(x, 326.0f, x + btnW, 326.0f + btnH), BtnKind::Buffer, kBuffers[i], bufLbl[i] });
    }
    // Sample rate row
    for (int i = 0; i < 6; ++i) {
        float x = startX + i * (btnW + gap);
        g.buttons.push_back({ D2D1::RectF(x, 400.0f, x + btnW, 400.0f + btnH), BtnKind::Rate, kRates[i], kRateLabels[i] });
    }
    // AUTO 128 toggle button
    g.buttons.push_back({ D2D1::RectF(418.0f, 296.0f, 514.0f, 318.0f), BtnKind::AutoToggle, 0, L"AUTO 128" });
    // APPS mixer toggle button (footer right)
    g.buttons.push_back({ D2D1::RectF(452.0f, 460.0f, 516.0f, 482.0f), BtnKind::AppsToggle, 0, L"APPS" });
}

static HRESULT CreateDeviceResources() {
    if (g.rt) return S_OK;
    RECT rc{};
    GetClientRect(g.hwnd, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(rc.right - rc.left, rc.bottom - rc.top);

    HRESULT hr = g.d2dFactory->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(),
        D2D1::HwndRenderTargetProperties(g.hwnd, sz, D2D1_PRESENT_OPTIONS_IMMEDIATELY),
        &g.rt);
    if (FAILED(hr)) return hr;

    hr = g.rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF), &g.brush);
    if (FAILED(hr)) return hr;

    D2D1_GRADIENT_STOP stops[3] = {
        { 0.0f,  D2D1::ColorF(0x10B981) },
        { 0.75f, D2D1::ColorF(0xF59E0B) },
        { 1.0f,  D2D1::ColorF(0xEF4444) }
    };
    ID2D1GradientStopCollection* gsc = nullptr;
    if (SUCCEEDED(g.rt->CreateGradientStopCollection(stops, 3, &gsc))) {
        g.rt->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(96.f, 0.f), D2D1::Point2F(434.f, 0.f)),
            gsc, &g.meterGrad);
        gsc->Release();
    }
    return S_OK;
}

static void DiscardDeviceResources() {
    SafeRelease(&g.meterGrad);
    SafeRelease(&g.brush);
    SafeRelease(&g.rt);
}

static D2D1_RECT_F ClipLedRect(float y) {
    return D2D1::RectF(438.f, y + 3.f, 450.f, y + 15.f);
}

static void DrawMeterBar(const wchar_t* name, float db, float holdDb, bool clipped, float y) {
    const float barX = 96.f;
    const float barW = 336.f;
    const float barH = 18.f;

    g.brush->SetColor(D2D1::ColorF(0x9CA3AF));
    g.rt->DrawText(name, static_cast<UINT32>(wcslen(name)), g.fmtLabel,
                   D2D1::RectF(24.f, y - 1.f, barX - 8.f, y + barH + 2.f), g.brush);

    D2D1_ROUNDED_RECT track = D2D1::RoundedRect(D2D1::RectF(barX, y, barX + barW, y + barH), 4.f, 4.f);
    g.brush->SetColor(D2D1::ColorF(0x1E2532));
    g.rt->FillRoundedRectangle(track, g.brush);

    float norm = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
    if (norm > 0.005f && g.meterGrad) {
        D2D1_ROUNDED_RECT fill = D2D1::RoundedRect(D2D1::RectF(barX, y, barX + barW * norm, y + barH), 4.f, 4.f);
        g.rt->FillRoundedRectangle(fill, g.meterGrad);
    }

    g.brush->SetColor(D2D1::ColorF(0x0B0F17, 0.45f));
    for (int t : kScaleTicks) {
        if (t == -60 || t == 0) continue;
        float tx = barX + barW * ((static_cast<float>(t) + 60.0f) / 60.0f);
        g.rt->DrawLine(D2D1::Point2F(tx, y), D2D1::Point2F(tx, y + barH), g.brush, 1.0f);
    }

    float holdNorm = std::clamp((holdDb + 60.0f) / 60.0f, 0.0f, 1.0f);
    if (holdNorm > 0.01f) {
        float hx = barX + barW * holdNorm;
        g.brush->SetColor(D2D1::ColorF(holdDb >= -1.0f ? 0xFF4D4D : 0xF3F4F6));
        g.rt->FillRectangle(D2D1::RectF(hx - 1.5f, y, hx + 1.5f, y + barH), g.brush);
    }

    // Clip LED (clickable to clear)
    D2D1_RECT_F led = ClipLedRect(y);
    D2D1_ROUNDED_RECT ledRr = D2D1::RoundedRect(led, 3.f, 3.f);
    g.brush->SetColor(D2D1::ColorF(clipped ? 0xEF4444 : 0x1F2937));
    g.rt->FillRoundedRectangle(ledRr, g.brush);
    if (clipped) {
        g.brush->SetColor(D2D1::ColorF(0xFCA5A5));
        g.rt->DrawRoundedRectangle(ledRr, g.brush, 1.f);
    }

    wchar_t dbTxt[32];
    if (db <= -59.5f) swprintf_s(dbTxt, L"-inf dB");
    else              swprintf_s(dbTxt, L"%5.1f dB", db);

    g.brush->SetColor(D2D1::ColorF(0xE5E7EB));
    g.rt->DrawText(dbTxt, static_cast<UINT32>(wcslen(dbTxt)), g.fmtSmall,
                   D2D1::RectF(458.f, y + 1.f, 522.f, y + barH + 2.f), g.brush);
}

static void DrawScaleRuler(float y) {
    const float barX = 96.f;
    const float barW = 336.f;

    g.brush->SetColor(D2D1::ColorF(0x4B5563));
    g.rt->DrawLine(D2D1::Point2F(barX, y), D2D1::Point2F(barX + barW, y), g.brush, 1.0f);

    for (int t : kScaleTicks) {
        float tx = barX + barW * ((static_cast<float>(t) + 60.0f) / 60.0f);
        g.brush->SetColor(D2D1::ColorF(0x4B5563));
        g.rt->DrawLine(D2D1::Point2F(tx, y), D2D1::Point2F(tx, y + 4.f), g.brush, 1.0f);

        wchar_t lbl[16];
        swprintf_s(lbl, L"%d", t);
        g.brush->SetColor(D2D1::ColorF(t == 0 ? 0xEF4444 : 0x6B7280));
        g.rt->DrawText(lbl, static_cast<UINT32>(wcslen(lbl)), g.fmtTick,
                       D2D1::RectF(tx - 16.f, y + 5.f, tx + 16.f, y + 20.f), g.brush);
    }

    const wchar_t* unit = L"dBFS";
    g.brush->SetColor(D2D1::ColorF(0x6B7280));
    g.rt->DrawText(unit, static_cast<UINT32>(wcslen(unit)), g.fmtSmall,
                   D2D1::RectF(458.f, y + 2.f, 522.f, y + 18.f), g.brush);
}

static void Render() {
    if (FAILED(CreateDeviceResources())) return;

    g.rt->BeginDraw();
    g.rt->Clear(D2D1::ColorF(0x0B0F17));

    // Subtle border in borderless MINI mode
    if (g.miniMode) {
        g.brush->SetColor(D2D1::ColorF(0x374151));
        g.rt->DrawRectangle(D2D1::RectF(0.5f, 0.5f, static_cast<float>(WIN_W) - 0.5f, static_cast<float>(WIN_H_MINI) - 0.5f), g.brush, 1.f);
    }

    // Header bar
    g.brush->SetColor(D2D1::ColorF(0x111827));
    g.rt->FillRectangle(D2D1::RectF(0.f, 0.f, static_cast<float>(WIN_W), 58.f), g.brush);
    g.brush->SetColor(D2D1::ColorF(0x1F2937));
    g.rt->DrawLine(D2D1::Point2F(0.f, 58.f), D2D1::Point2F(static_cast<float>(WIN_W), 58.f), g.brush, 1.f);

    // Status LED + title
    g.brush->SetColor(D2D1::ColorF(g.connected ? 0x10B981 : 0xEF4444));
    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(28.f, 29.f), 5.f, 5.f), g.brush);

    g.brush->SetColor(D2D1::ColorF(0xF9FAFB));
    const wchar_t* title = L"M-Track 2X2  //  Direct KS";
    g.rt->DrawText(title, static_cast<UINT32>(wcslen(title)), g.fmtTitle,
                   D2D1::RectF(42.f, 16.f, 240.f, 44.f), g.brush);

    // Ableton Live 12 badge
    if (g.abletonRunning) {
        D2D1_ROUNDED_RECT abBadge = D2D1::RoundedRect(D2D1::RectF(248.f, 17.f, 322.f, 41.f), 5.f, 5.f);
        g.brush->SetColor(D2D1::ColorF(0xF59E0B, 0.16f));
        g.rt->FillRoundedRectangle(abBadge, g.brush);
        g.brush->SetColor(D2D1::ColorF(0xF59E0B));
        g.rt->DrawRoundedRectangle(abBadge, g.brush, 1.0f);
        const wchar_t* abTxt = L"ABLETON";
        g.rt->DrawText(abTxt, static_cast<UINT32>(wcslen(abTxt)), g.fmtBadge,
                       D2D1::RectF(248.f, 17.f, 322.f, 41.f), g.brush);
    }

    // USB speed badge
    D2D1_ROUNDED_RECT usbBadge = D2D1::RoundedRect(D2D1::RectF(438.f, 17.f, 524.f, 41.f), 5.f, 5.f);
    g.brush->SetColor(D2D1::ColorF(g.connected ? 0x0284C7 : 0x374151, 0.18f));
    g.rt->FillRoundedRectangle(usbBadge, g.brush);
    g.brush->SetColor(D2D1::ColorF(g.connected ? 0x38BDF8 : 0x6B7280));
    g.rt->DrawRoundedRectangle(usbBadge, g.brush, 1.0f);
    const wchar_t* usb = g.connected ? (g.usbHighSpeed ? L"USB 2.0 HS" : L"USB 1.1 FS") : L"OFFLINE";
    g.rt->DrawText(usb, static_cast<UINT32>(wcslen(usb)), g.fmtBadge,
                   D2D1::RectF(438.f, 17.f, 524.f, 41.f), g.brush);

    // Meters panel
    D2D1_ROUNDED_RECT meterCard = D2D1::RoundedRect(D2D1::RectF(14.f, 70.f, 526.f, 224.f), 8.f, 8.f);
    g.brush->SetColor(D2D1::ColorF(0x111827));
    g.rt->FillRoundedRectangle(meterCard, g.brush);
    g.brush->SetColor(D2D1::ColorF(0x1F2937));
    g.rt->DrawRoundedRectangle(meterCard, g.brush, 1.f);

    DrawMeterBar(L"IN 1",  g.inDb[0],  g.inHold[0],  g.inClip[0],  86.f);
    DrawMeterBar(L"IN 2",  g.inDb[1],  g.inHold[1],  g.inClip[1],  112.f);
    DrawMeterBar(L"OUT 1", g.outDb[0], g.outHold[0], g.outClip[0], 144.f);
    DrawMeterBar(L"OUT 2", g.outDb[1], g.outHold[1], g.outClip[1], 170.f);
    DrawScaleRuler(196.f);

    // Master System Volume Card
    D2D1_ROUNDED_RECT volCard = D2D1::RoundedRect(D2D1::RectF(14.f, 234.f, 526.f, 276.f), 8.f, 8.f);
    g.brush->SetColor(D2D1::ColorF(0x111827));
    g.rt->FillRoundedRectangle(volCard, g.brush);
    g.brush->SetColor(D2D1::ColorF(0x1F2937));
    g.rt->DrawRoundedRectangle(volCard, g.brush, 1.f);

    D2D1_ROUNDED_RECT vTrack = D2D1::RoundedRect(
        D2D1::RectF(VOL_TRACK_X1, VOL_TRACK_Y, VOL_TRACK_X2, VOL_TRACK_Y + VOL_TRACK_H), 4.f, 4.f);
    g.brush->SetColor(D2D1::ColorF(0x1E2532));
    g.rt->FillRoundedRectangle(vTrack, g.brush);

    float volW = (VOL_TRACK_X2 - VOL_TRACK_X1) * (g.masterMuted ? 0.0f : g.masterVol);
    if (volW > 1.0f) {
        D2D1_ROUNDED_RECT vFill = D2D1::RoundedRect(
            D2D1::RectF(VOL_TRACK_X1, VOL_TRACK_Y, VOL_TRACK_X1 + volW, VOL_TRACK_Y + VOL_TRACK_H), 4.f, 4.f);
        g.brush->SetColor(D2D1::ColorF(0x38BDF8));
        g.rt->FillRoundedRectangle(vFill, g.brush);
    }

    float thumbX = VOL_TRACK_X1 + (VOL_TRACK_X2 - VOL_TRACK_X1) * g.masterVol;
    float thumbY = VOL_TRACK_Y + VOL_TRACK_H * 0.5f;
    g.brush->SetColor(D2D1::ColorF(g.masterMuted ? 0x6B7280 : 0xF9FAFB));
    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, thumbY), 7.5f, 7.5f), g.brush);
    g.brush->SetColor(D2D1::ColorF(0x0284C7));
    g.rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, thumbY), 7.5f, 7.5f), g.brush, 1.5f);

    wchar_t volTxt[16];
    if (g.masterMuted) swprintf_s(volTxt, L"MUTE");
    else               swprintf_s(volTxt, L"%d%%", static_cast<int>(std::round(g.masterVol * 100.0f)));
    g.brush->SetColor(D2D1::ColorF(g.masterMuted ? 0xEF4444 : 0xE5E7EB));
    g.rt->DrawText(volTxt, static_cast<UINT32>(wcslen(volTxt)), g.fmtLabel,
                   D2D1::RectF(VOL_TRACK_X2 + 12.f, 246.f, 522.f, 266.f), g.brush);

    // Section headers (full mode only)
    if (!g.miniMode) {
        g.brush->SetColor(D2D1::ColorF(0x9CA3AF));
        const wchar_t* bufHdr = L"BUFFER SIZE (SAMPLES) \u2014 LIVE SAFE";
        g.rt->DrawText(bufHdr, static_cast<UINT32>(wcslen(bufHdr)), g.fmtSmall,
                       D2D1::RectF(24.f, 302.f, 400.f, 320.f), g.brush);

        const wchar_t* rateHdr = L"SAMPLE RATE (HZ) \u2014 REQUIRES STOPPED STREAM";
        g.rt->DrawText(rateHdr, static_cast<UINT32>(wcslen(rateHdr)), g.fmtSmall,
                       D2D1::RectF(24.f, 376.f, 460.f, 394.f), g.brush);
    }

    // Buttons
    for (size_t i = 0; i < g.buttons.size(); ++i) {
        const auto& b = g.buttons[i];
        if (g.miniMode && (b.kind == BtnKind::Buffer || b.kind == BtnKind::Rate ||
                           b.kind == BtnKind::AutoToggle || b.kind == BtnKind::AppsToggle)) {
            continue;
        }

        bool hover = (static_cast<int>(i) == g.hoverIdx);
        bool active = false;
        if (b.kind == BtnKind::Buffer)          active = (g.bufferSize == b.value);
        else if (b.kind == BtnKind::Rate)       active = (g.sampleRate == b.value);
        else if (b.kind == BtnKind::AutoToggle) active = g.autoProfile128;
        else if (b.kind == BtnKind::PinToggle)  active = g.alwaysOnTop;
        else if (b.kind == BtnKind::MiniToggle) active = g.miniMode;
        else if (b.kind == BtnKind::MuteToggle) active = (g.masterMuted != FALSE);
        else if (b.kind == BtnKind::AppsToggle) active = g.showApps;

        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(b.rect, 5.f, 5.f);
        if (b.kind == BtnKind::AutoToggle) {
            if (active)     g.brush->SetColor(D2D1::ColorF(0xF59E0B, 0.22f));
            else if (hover) g.brush->SetColor(D2D1::ColorF(0x1F2937));
            else            g.brush->SetColor(D2D1::ColorF(0x111827));
            g.rt->FillRoundedRectangle(rr, g.brush);
            g.brush->SetColor(D2D1::ColorF(active ? 0xF59E0B : 0x4B5563));
            g.rt->DrawRoundedRectangle(rr, g.brush, 1.f);
            g.brush->SetColor(D2D1::ColorF(active ? 0xFBBF24 : 0x9CA3AF));
            g.rt->DrawText(b.label, static_cast<UINT32>(wcslen(b.label)), g.fmtBadge, b.rect, g.brush);
        } else if (b.kind == BtnKind::PinToggle || b.kind == BtnKind::MiniToggle || b.kind == BtnKind::AppsToggle) {
            if (active)     g.brush->SetColor(D2D1::ColorF(0x10B981, 0.20f));
            else if (hover) g.brush->SetColor(D2D1::ColorF(0x1F2937));
            else            g.brush->SetColor(D2D1::ColorF(0x111827));
            g.rt->FillRoundedRectangle(rr, g.brush);
            g.brush->SetColor(D2D1::ColorF(active ? 0x10B981 : 0x374151));
            g.rt->DrawRoundedRectangle(rr, g.brush, 1.f);
            g.brush->SetColor(D2D1::ColorF(active ? 0x34D399 : 0x9CA3AF));
            g.rt->DrawText(b.label, static_cast<UINT32>(wcslen(b.label)), g.fmtBadge, b.rect, g.brush);
        } else if (b.kind == BtnKind::MuteToggle) {
            if (active)     g.brush->SetColor(D2D1::ColorF(0xEF4444, 0.22f));
            else if (hover) g.brush->SetColor(D2D1::ColorF(0x1F2937));
            else            g.brush->SetColor(D2D1::ColorF(0x111827));
            g.rt->FillRoundedRectangle(rr, g.brush);
            g.brush->SetColor(D2D1::ColorF(active ? 0xEF4444 : 0x374151));
            g.rt->DrawRoundedRectangle(rr, g.brush, 1.f);
            g.brush->SetColor(D2D1::ColorF(active ? 0xFCA5A5 : 0xE5E7EB));
            const wchar_t* lbl = active ? L"MUTED" : L"SYS VOL";
            g.rt->DrawText(lbl, static_cast<UINT32>(wcslen(lbl)), g.fmtBadge, b.rect, g.brush);
        } else {
            if (active)     g.brush->SetColor(D2D1::ColorF(0x0284C7));
            else if (hover) g.brush->SetColor(D2D1::ColorF(0x1F2937));
            else            g.brush->SetColor(D2D1::ColorF(0x111827));
            g.rt->FillRoundedRectangle(rr, g.brush);
            g.brush->SetColor(D2D1::ColorF(active ? 0x38BDF8 : 0x374151));
            g.rt->DrawRoundedRectangle(rr, g.brush, 1.f);
            g.brush->SetColor(D2D1::ColorF(active ? 0xFFFFFF : 0xD1D5DB));
            g.rt->DrawText(b.label, static_cast<UINT32>(wcslen(b.label)), g.fmtBtn, b.rect, g.brush);
        }
    }

    // Footer + Per-App Volume Mixer (full mode only)
    if (!g.miniMode) {
        g.brush->SetColor(D2D1::ColorF(0x1F2937));
        g.rt->DrawLine(D2D1::Point2F(14.f, 450.f), D2D1::Point2F(526.f, 450.f), g.brush, 1.f);

        double rtlMs = 0.0;
        if (g.sampleRate > 0) {
            rtlMs = (static_cast<double>(g.latIn + g.latOut) * 1000.0) / static_cast<double>(g.sampleRate);
        }

        g.brush->SetColor(D2D1::ColorF(0x6B7280));
        g.rt->DrawText(g.statusMsg.c_str(), static_cast<UINT32>(g.statusMsg.size()), g.fmtSmall,
                       D2D1::RectF(24.f, 463.f, 270.f, 486.f), g.brush);

        wchar_t latTxt[128];
        swprintf_s(latTxt, L"RTL: %.1f ms (%u/%u)", rtlMs, g.latIn, g.latOut);
        g.brush->SetColor(D2D1::ColorF(0x9CA3AF));
        g.rt->DrawText(latTxt, static_cast<UINT32>(wcslen(latTxt)), g.fmtSmall,
                       D2D1::RectF(278.f, 463.f, 446.f, 486.f), g.brush);

        if (g.showApps) {
            int rows = std::clamp(static_cast<int>(g.apps.size()), 1, MAX_APP_ROWS);
            float cardBot = APP_CARD_TOP + 34.f + rows * static_cast<float>(APP_ROW_H) + 8.f;
            D2D1_ROUNDED_RECT aCard = D2D1::RoundedRect(D2D1::RectF(14.f, APP_CARD_TOP, 526.f, cardBot), 8.f, 8.f);
            g.brush->SetColor(D2D1::ColorF(0x111827));
            g.rt->FillRoundedRectangle(aCard, g.brush);
            g.brush->SetColor(D2D1::ColorF(0x1F2937));
            g.rt->DrawRoundedRectangle(aCard, g.brush, 1.f);

            const wchar_t* hdr = L"PER-APP VOLUME MIXER (ACTIVE AUDIO SESSIONS)";
            g.brush->SetColor(D2D1::ColorF(0x9CA3AF));
            g.rt->DrawText(hdr, static_cast<UINT32>(wcslen(hdr)), g.fmtSmall,
                           D2D1::RectF(24.f, APP_CARD_TOP + 10.f, 460.f, APP_CARD_TOP + 26.f), g.brush);

            if (g.apps.empty()) {
                const wchar_t* empty = L"No active audio streams right now";
                g.brush->SetColor(D2D1::ColorF(0x6B7280));
                g.rt->DrawText(empty, static_cast<UINT32>(wcslen(empty)), g.fmtSmall,
                               D2D1::RectF(24.f, APP_CARD_TOP + 36.f, 400.f, APP_CARD_TOP + 56.f), g.brush);
            } else {
                for (size_t i = 0; i < g.apps.size(); ++i) {
                    const auto& s = g.apps[i];
                    float ry = APP_CARD_TOP + 36.f + static_cast<float>(i) * APP_ROW_H;

                    // Clickable app name acts as mute toggle
                    g.brush->SetColor(D2D1::ColorF(s.muted ? 0xEF4444 : 0xD1D5DB));
                    g.rt->DrawText(s.name.c_str(), static_cast<UINT32>(s.name.size()), g.fmtSmall,
                                   D2D1::RectF(24.f, ry + 2.f, APP_SLIDER_X1 - 8.f, ry + 22.f), g.brush);

                    // Track
                    float ty = ry + 8.f;
                    D2D1_ROUNDED_RECT tr = D2D1::RoundedRect(D2D1::RectF(APP_SLIDER_X1, ty, APP_SLIDER_X2, ty + 6.f), 3.f, 3.f);
                    g.brush->SetColor(D2D1::ColorF(0x1E2532));
                    g.rt->FillRoundedRectangle(tr, g.brush);

                    float fw = (APP_SLIDER_X2 - APP_SLIDER_X1) * (s.muted ? 0.0f : s.volume);
                    if (fw > 1.0f) {
                        D2D1_ROUNDED_RECT fl = D2D1::RoundedRect(D2D1::RectF(APP_SLIDER_X1, ty, APP_SLIDER_X1 + fw, ty + 6.f), 3.f, 3.f);
                        g.brush->SetColor(D2D1::ColorF(0x10B981));
                        g.rt->FillRoundedRectangle(fl, g.brush);
                    }

                    float tx = APP_SLIDER_X1 + (APP_SLIDER_X2 - APP_SLIDER_X1) * s.volume;
                    g.brush->SetColor(D2D1::ColorF(s.muted ? 0x6B7280 : 0xF9FAFB));
                    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, ty + 3.f), 5.5f, 5.5f), g.brush);

                    wchar_t pct[16];
                    if (s.muted) swprintf_s(pct, L"MUTE");
                    else         swprintf_s(pct, L"%d%%", static_cast<int>(std::round(s.volume * 100.0f)));
                    g.brush->SetColor(D2D1::ColorF(s.muted ? 0xEF4444 : 0x9CA3AF));
                    g.rt->DrawText(pct, static_cast<UINT32>(wcslen(pct)), g.fmtSmall,
                                   D2D1::RectF(APP_SLIDER_X2 + 12.f, ry + 2.f, 520.f, ry + 22.f), g.brush);
                }
            }
        }
    }

    HRESULT hr = g.rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) DiscardDeviceResources();
}

// ---- Tray Icon ----
static void AddTrayIcon(HWND hwnd) {
    g.nid.cbSize = sizeof(g.nid);
    g.nid.hWnd = hwnd;
    g.nid.uID = 1;
    g.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g.nid.uCallbackMessage = WM_TRAYICON;
    g.nid.hIcon = g.hAppIcon ? g.hAppIcon : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g.nid.szTip, L"M-Track 2X2 Control Panel");
    Shell_NotifyIconW(NIM_ADD, &g.nid);
    g.trayAdded = true;
}

static void RemoveTrayIcon() {
    if (g.trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        g.trayAdded = false;
    }
}

static void ShowTrayMenu(HWND hwnd) {
    HMENU hMenu = CreatePopupMenu();
    AppendMenuW(hMenu, MF_STRING, IDM_SHOW, IsWindowVisible(hwnd) ? L"Hide Panel" : L"Show Panel");
    AppendMenuW(hMenu, MF_STRING | (g.alwaysOnTop ? MF_CHECKED : 0), IDM_PIN, L"Always on Top");
    AppendMenuW(hMenu, MF_STRING | (g.miniMode ? MF_CHECKED : 0), IDM_MINI, L"Mini Meter Mode");
    AppendMenuW(hMenu, MF_STRING | (g.autoProfile128 ? MF_CHECKED : 0), IDM_AUTO_128, L"Auto 128 for Ableton");
    AppendMenuW(hMenu, MF_STRING | (IsStartupEnabled() ? MF_CHECKED : 0), IDM_STARTUP, L"Launch at Windows Startup");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    HMENU hBuf = CreatePopupMenu();
    for (int i = 0; i < 6; ++i) {
        wchar_t lbl[32];
        swprintf_s(lbl, L"%u samples", kBuffers[i]);
        UINT flags = MF_STRING | (g.bufferSize == kBuffers[i] ? MF_CHECKED : 0);
        AppendMenuW(hBuf, flags, IDM_BUF_BASE + i, lbl);
    }
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hBuf), L"Buffer Size");

    HMENU hRate = CreatePopupMenu();
    for (int i = 0; i < 6; ++i) {
        UINT flags = MF_STRING | (g.sampleRate == kRates[i] ? MF_CHECKED : 0);
        AppendMenuW(hRate, flags, IDM_RATE_BASE + i, kRateLabels[i]);
    }
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hRate), L"Sample Rate");

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_EXIT, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(hMenu);
}

static bool InVolSlider(float x, float y) {
    return (x >= VOL_TRACK_X1 - 10.f && x <= VOL_TRACK_X2 + 10.f &&
            y >= VOL_TRACK_Y - 12.f && y <= VOL_TRACK_Y + VOL_TRACK_H + 12.f);
}

static bool InRect(const D2D1_RECT_F& r, float x, float y) {
    return (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom);
}

// ---- Window Procedure ----
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g.hwnd = hwnd;
        BuildButtonLayout();
        InitCoreAudio();
        AddTrayIcon(hwnd);
        PollStatus();
        SetTimer(hwnd, TIMER_METERS, 33, nullptr);
        SetTimer(hwnd, TIMER_STATUS, 1000, nullptr);
        return 0;

    case WM_SHOW_PANEL:
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        return 0;

    case WM_TIMER:
        if (wp == TIMER_METERS) {
            if (IsWindowVisible(hwnd)) {
                PollMeters();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (wp == TIMER_STATUS) {
            PollStatus();
            if (IsWindowVisible(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        Render();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SIZE:
        if (g.rt) {
            g.rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g.hoverInteractive) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;

    case WM_MOUSEWHEEL: {
        POINT pt{ static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) };
        ScreenToClient(hwnd, &pt);
        float x = static_cast<float>(pt.x);
        float y = static_cast<float>(pt.y);
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        float step = (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ? 0.05f : 0.02f;
        float dir = (delta > 0) ? 1.0f : -1.0f;

        if (y >= 232.f && y <= 278.f && x >= 14.f && x <= 526.f) {
            SetMasterVolume(g.masterVol + dir * step);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g.showApps && !g.miniMode) {
            for (size_t i = 0; i < g.apps.size(); ++i) {
                float ry = APP_CARD_TOP + 36.f + static_cast<float>(i) * APP_ROW_H;
                if (y >= ry && y <= ry + APP_ROW_H && x >= 14.f && x <= 526.f) {
                    auto& s = g.apps[i];
                    s.volume = std::clamp(s.volume + dir * step, 0.0f, 1.0f);
                    if (s.vol) {
                        s.vol->SetMasterVolume(s.volume, nullptr);
                        if (s.muted && s.volume > 0.f) { s.muted = FALSE; s.vol->SetMute(FALSE, nullptr); }
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        float x = static_cast<float>(static_cast<short>(LOWORD(lp)));
        float y = static_cast<float>(static_cast<short>(HIWORD(lp)));
        if (g.draggingVol) {
            float norm = (x - VOL_TRACK_X1) / (VOL_TRACK_X2 - VOL_TRACK_X1);
            SetMasterVolume(norm);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g.draggingAppIdx >= 0 && g.draggingAppIdx < static_cast<int>(g.apps.size())) {
            auto& s = g.apps[g.draggingAppIdx];
            float norm = std::clamp((x - APP_SLIDER_X1) / (APP_SLIDER_X2 - APP_SLIDER_X1), 0.0f, 1.0f);
            s.volume = norm;
            if (s.vol) {
                s.vol->SetMasterVolume(norm, nullptr);
                if (s.muted && norm > 0.f) { s.muted = FALSE; s.vol->SetMute(FALSE, nullptr); }
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        int newHover = -1;
        bool interactive = InVolSlider(x, y);

        // Clip LEDs hover
        if (InRect(ClipLedRect(86.f), x, y) || InRect(ClipLedRect(112.f), x, y) ||
            InRect(ClipLedRect(144.f), x, y) || InRect(ClipLedRect(170.f), x, y)) {
            interactive = true;
        }

        for (size_t i = 0; i < g.buttons.size(); ++i) {
            const auto& b = g.buttons[i];
            if (g.miniMode && (b.kind == BtnKind::Buffer || b.kind == BtnKind::Rate ||
                               b.kind == BtnKind::AutoToggle || b.kind == BtnKind::AppsToggle)) continue;
            if (InRect(b.rect, x, y)) {
                newHover = static_cast<int>(i);
                interactive = true;
                break;
            }
        }
        if (g.showApps && !g.miniMode) {
            for (size_t i = 0; i < g.apps.size(); ++i) {
                float ry = APP_CARD_TOP + 36.f + static_cast<float>(i) * APP_ROW_H;
                if (y >= ry && y <= ry + APP_ROW_H && x >= 20.f && x <= APP_SLIDER_X2 + 10.f) {
                    interactive = true;
                    break;
                }
            }
        }

        g.hoverInteractive = interactive;
        if (newHover != g.hoverIdx) {
            g.hoverIdx = newHover;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        float x = static_cast<float>(static_cast<short>(LOWORD(lp)));
        float y = static_cast<float>(static_cast<short>(HIWORD(lp)));

        // Clip LEDs click-to-clear
        if (InRect(ClipLedRect(86.f), x, y))  { g.inClip[0]  = false; InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        if (InRect(ClipLedRect(112.f), x, y)) { g.inClip[1]  = false; InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        if (InRect(ClipLedRect(144.f), x, y)) { g.outClip[0] = false; InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        if (InRect(ClipLedRect(170.f), x, y)) { g.outClip[1] = false; InvalidateRect(hwnd, nullptr, FALSE); return 0; }

        if (InVolSlider(x, y)) {
            g.draggingVol = true;
            SetCapture(hwnd);
            float norm = (x - VOL_TRACK_X1) / (VOL_TRACK_X2 - VOL_TRACK_X1);
            SetMasterVolume(norm);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        for (const auto& b : g.buttons) {
            if (g.miniMode && (b.kind == BtnKind::Buffer || b.kind == BtnKind::Rate ||
                               b.kind == BtnKind::AutoToggle || b.kind == BtnKind::AppsToggle)) continue;
            if (InRect(b.rect, x, y)) {
                if (b.kind == BtnKind::Buffer) {
                    ApplyBuffer(b.value);
                } else if (b.kind == BtnKind::Rate) {
                    ApplyRate(b.value);
                } else if (b.kind == BtnKind::AutoToggle) {
                    g.autoProfile128 = !g.autoProfile128;
                    g.statusMsg = g.autoProfile128 ? L"Ableton Auto 128 enabled" : L"Ableton Auto 128 disabled";
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (b.kind == BtnKind::PinToggle) {
                    g.alwaysOnTop = !g.alwaysOnTop;
                    ApplyWindowMode();
                } else if (b.kind == BtnKind::MiniToggle) {
                    g.miniMode = !g.miniMode;
                    ApplyWindowMode();
                } else if (b.kind == BtnKind::AppsToggle) {
                    g.showApps = !g.showApps;
                    if (g.showApps) PollAppSessions();
                    ApplyWindowMode();
                } else if (b.kind == BtnKind::MuteToggle) {
                    ToggleMasterMute();
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
        }

        // Per-app volume mixer clicks (name = mute, slider = drag)
        if (g.showApps && !g.miniMode) {
            for (size_t i = 0; i < g.apps.size(); ++i) {
                float ry = APP_CARD_TOP + 36.f + static_cast<float>(i) * APP_ROW_H;
                if (y >= ry && y <= ry + APP_ROW_H) {
                    auto& s = g.apps[i];
                    if (x >= 20.f && x < APP_SLIDER_X1 - 4.f) {
                        s.muted = !s.muted;
                        if (s.vol) s.vol->SetMute(s.muted, nullptr);
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                    if (x >= APP_SLIDER_X1 - 10.f && x <= APP_SLIDER_X2 + 10.f) {
                        g.draggingAppIdx = static_cast<int>(i);
                        SetCapture(hwnd);
                        float norm = std::clamp((x - APP_SLIDER_X1) / (APP_SLIDER_X2 - APP_SLIDER_X1), 0.0f, 1.0f);
                        s.volume = norm;
                        if (s.vol) {
                            s.vol->SetMasterVolume(norm, nullptr);
                            if (s.muted && norm > 0.f) { s.muted = FALSE; s.vol->SetMute(FALSE, nullptr); }
                        }
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                }
            }
        }

        // In borderless MINI mode, dragging anywhere empty moves the window
        if (g.miniMode) {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g.draggingVol || g.draggingAppIdx >= 0) {
            g.draggingVol = false;
            g.draggingAppIdx = -1;
            ReleaseCapture();
        }
        return 0;

    case WM_TRAYICON:
        if (lp == WM_LBUTTONUP) {
            if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
            else { ShowWindow(hwnd, SW_SHOW); SetForegroundWindow(hwnd); }
        } else if (lp == WM_RBUTTONUP) {
            ShowTrayMenu(hwnd);
        }
        return 0;

    case WM_COMMAND: {
        UINT id = LOWORD(wp);
        if (id == IDM_SHOW) {
            if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
            else { ShowWindow(hwnd, SW_SHOW); SetForegroundWindow(hwnd); }
        } else if (id == IDM_PIN) {
            g.alwaysOnTop = !g.alwaysOnTop;
            ApplyWindowMode();
        } else if (id == IDM_MINI) {
            g.miniMode = !g.miniMode;
            ApplyWindowMode();
        } else if (id == IDM_AUTO_128) {
            g.autoProfile128 = !g.autoProfile128;
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (id == IDM_STARTUP) {
            bool target = !IsStartupEnabled();
            if (SetStartupEnabled(target)) {
                g.statusMsg = target ? L"Startup enabled (--tray)" : L"Startup disabled";
            } else {
                g.statusMsg = L"Failed to update startup key";
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (id == IDM_EXIT) {
            SaveSettings();
            RemoveTrayIcon();
            DestroyWindow(hwnd);
        } else if (id >= IDM_BUF_BASE && id < IDM_BUF_BASE + 6) {
            ApplyBuffer(kBuffers[id - IDM_BUF_BASE]);
        } else if (id >= IDM_RATE_BASE && id < IDM_RATE_BASE + 6) {
            ApplyRate(kRates[id - IDM_RATE_BASE]);
        }
        return 0;
    }

    case WM_CLOSE:
        SaveSettings();
        ShowWindow(hwnd, SW_HIDE);
        return 0;

    case WM_DESTROY:
        SaveSettings();
        KillTimer(hwnd, TIMER_METERS);
        KillTimer(hwnd, TIMER_STATUS);
        RemoveTrayIcon();
        CloseDeviceHandle();
        ClearAppSessions();
        SafeRelease(&g.sessMgr);
        SafeRelease(&g.epVol);
        SafeRelease(&g.mmEnum);
        DiscardDeviceResources();
        if (g.hAppIcon) { DestroyIcon(g.hAppIcon); g.hAppIcon = nullptr; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    // Single-instance guard
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kWndClassName, nullptr);
        if (existing) PostMessageW(existing, WM_SHOW_PANEL, 0, 0);
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    bool startHidden = (cmdLine && wcsstr(cmdLine, L"--tray") != nullptr);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    LoadSettings();

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g.d2dFactory))) return 1;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&g.dwFactory)))) return 1;

    g.hAppIcon = CreateStudioIcon();

    g.dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                  15.5f, L"en-us", &g.fmtTitle);
    g.dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                  12.0f, L"en-us", &g.fmtLabel);
    g.dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                  11.0f, L"en-us", &g.fmtSmall);
    g.dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                  9.5f, L"en-us", &g.fmtTick);
    g.dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                  10.0f, L"en-us", &g.fmtBadge);
    g.dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                  12.5f, L"en-us", &g.fmtBtn);

    if (g.fmtTick)  g.fmtTick->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    if (g.fmtBadge) {
        g.fmtBadge->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        g.fmtBadge->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (g.fmtBtn) {
        g.fmtBtn->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        g.fmtBtn->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = g.hAppIcon;
    wc.hIconSm = g.hAppIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWndClassName;
    RegisterClassExW(&wc);

    int targetH = GetCurrentWindowHeight();
    RECT wr{ 0, 0, WIN_W, targetH };
    DWORD style = g.miniMode
        ? WS_POPUP
        : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX);
    AdjustWindowRect(&wr, style, FALSE);

    HWND hwnd = CreateWindowExW(
        g.alwaysOnTop ? WS_EX_TOPMOST : 0,
        wc.lpszClassName, L"M-Track 2X2 Control Panel",
        style, g.savedX, g.savedY,
        wr.right - wr.left, wr.bottom - wr.top,
        nullptr, nullptr, hInst, nullptr);

    if (!g.miniMode) {
        BOOL useDark = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
    }

    ShowWindow(hwnd, startHidden ? SW_HIDE : SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    SafeRelease(&g.fmtBtn);
    SafeRelease(&g.fmtBadge);
    SafeRelease(&g.fmtTick);
    SafeRelease(&g.fmtSmall);
    SafeRelease(&g.fmtLabel);
    SafeRelease(&g.fmtTitle);
    SafeRelease(&g.dwFactory);
    SafeRelease(&g.d2dFactory);
    CoUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
