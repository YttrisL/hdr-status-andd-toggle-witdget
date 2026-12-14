// HdrToggleWidget — always-on-top HDR indicator and one-click switch (Windows 10 / 11).
//
// Shows "HDR OFF" (white) or "HDR ON" (green) for the monitors you choose; a click on the text turns HDR on
// when it is off, and off when it is on. Texts, colors and settings can be customized in
// %APPDATA%\HdrToggleWidget\settings.ini.
// Native Win32, static CRT: nothing to install, no admin rights needed.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WIN32_WINNT 0x0A00
#define WINVER 0x0A00

#include <windows.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
namespace Gdiplus { using std::min; using std::max; }
#include <objidl.h>
#include <gdiplus.h>
#include <wrl/client.h>
#include <uxtheme.h>
#include <d2d1.h>
#include <dwrite_3.h>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

using namespace Gdiplus;
using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- constants

static const wchar_t* kAppName  = L"HdrToggleWidget";
static const wchar_t* kRunKey   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const UINT     kTimerId  = 1;
static const UINT     kPollMs   = 1000;
static const int      kTopologyEvery = 10;            // monitors listed again from scratch every 10 ticks
static const UINT     WM_APP_TOGGLED = WM_APP + 1;    // HDR switch finished (worker thread -> window)
static const float    kSizesPt[] = { 11.f, 14.f, 20.f };

enum Theme { TH_DEFAULT = 0, TH_WIN10, TH_WIN11, TH_COUNT };
static const wchar_t* kThemeKeys[TH_COUNT]  = { L"Default", L"Windows10", L"Windows11" };      // settings.ini
static const wchar_t* kThemeNames[TH_COUNT] = { L"Default", L"Windows 10", L"Windows 11" };    // menu

enum Align { AL_LEFT = 0, AL_CENTER, AL_RIGHT, AL_COUNT };                      // text inside the widget's box
static const wchar_t* kAlignNames[AL_COUNT] = { L"Left", L"Center", L"Right" }; // settings.ini and menu
static const size_t   kMaxMenuMonitors = 32;

enum State { ST_OFF = 0, ST_ON, ST_NODATA, ST_COUNT };

struct LabelDef { const wchar_t* key; const wchar_t* defText; BYTE r, g, b; };
static const LabelDef kLabels[ST_COUNT] = {
    { L"HdrOff", L"HDR OFF", 255, 255, 255 },
    { L"HdrOn",  L"HDR ON",   60, 220,  90 },
    { L"NoData", L"HDR N/A", 160, 160, 160 },
};
static std::wstring g_labelText[ST_COUNT];   // effective texts ([Labels] of settings.ini, or default)
static COLORREF     g_labelColor[ST_COUNT];  // effective colors ([Colors] of settings.ini, or default)

enum MenuId {
    ID_TOGGLE = 1,
    ID_ALLMON = 2,
    ID_LOCK = 3,
    ID_SIZE0 = 10, ID_SIZE1, ID_SIZE2,
    ID_THEME0 = 15,   // + Theme
    ID_ALIGN0 = 60,   // + Align
    ID_SETTINGS = 25,
    ID_AUTOSTART = 30,
    ID_DIAG = 40,
    ID_GAMMA0 = 50,  // "No gamma correction"; the gamma curves follow (ID_GAMMA0 + 1 ...)
    ID_EXIT = 99,
    ID_MON0 = 100,   // + index of the monitor in the list
};

// ---------------------------------------------------------------- settings

struct Settings {
    int  right = INT_MIN;     // right edge of the box
    int  y = INT_MIN;         // top edge
    bool locked = false;
    int  size = 1;
    int  theme = TH_DEFAULT;
    int  align = AL_CENTER;   // where the text sits in its box (as wide as the longest label)
    std::wstring monitors;    // monitors whose HDR is shown and switched, separated by ; (empty = every HDR-capable one)
    double gamma = 0;         // gamma curve loaded while HDR is on (0 = no gamma correction)
    std::wstring hideOver;    // programs whose windows hide the widget (Hyper-V VM window by default)
};

// The curves of the right-click menu, after "No gamma correction". A hand-edited value from 1.0 to 4.0 also works.
static const double kGammas[] = { 2.2, 2.4, 2.6, 2.8, 3.0 };

// "none", "2.2", "3.0", "2.35"
static std::wstring GammaText(double g) {
    if (g <= 0) return L"none";
    wchar_t b[16];
    swprintf_s(b, std::fabs(g * 10 - std::round(g * 10)) < 1e-9 ? L"%.1f" : L"%g", g);
    return b;
}

static Settings     g_cfg;
static std::wstring g_iniPath;
static FILETIME     g_iniStamp{};      // settings.ini as last read or written by the widget

static bool FileStamp(const std::wstring& path, FILETIME& ft);

static void InitIniPath() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    std::wstring dir = (n && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L".");
    dir += L"\\HdrToggleWidget";
    CreateDirectoryW(dir.c_str(), nullptr);
    g_iniPath = dir + L"\\settings.ini";
}

static int IniGet(const wchar_t* key, int def) {
    wchar_t buf[32];
    GetPrivateProfileStringW(L"Widget", key, L"", buf, 32, g_iniPath.c_str());
    return buf[0] ? _wtoi(buf) : def;
}

static void IniSet(const wchar_t* key, int v) {
    wchar_t buf[32];
    swprintf_s(buf, L"%d", v);
    WritePrivateProfileStringW(L"Widget", key, buf, g_iniPath.c_str());
}

static std::wstring IniGetStr(const wchar_t* key, const wchar_t* def) {
    wchar_t buf[1024];
    GetPrivateProfileStringW(L"Widget", key, def, buf, ARRAYSIZE(buf), g_iniPath.c_str());
    return buf;
}

static void LoadSettings() {
    g_cfg.right    = IniGet(L"Right", INT_MIN);
    g_cfg.y        = IniGet(L"Y", INT_MIN);
    g_cfg.locked   = IniGet(L"Locked", 0) != 0;
    g_cfg.size     = std::clamp(IniGet(L"Size", 1), 0, 2);
    const std::wstring theme = IniGetStr(L"Theme", L"Default");
    g_cfg.theme = TH_DEFAULT;
    for (int i = 0; i < TH_COUNT; ++i)
        if (_wcsicmp(theme.c_str(), kThemeKeys[i]) == 0 || _wcsicmp(theme.c_str(), kThemeNames[i]) == 0) g_cfg.theme = i;
    const std::wstring align = IniGetStr(L"TextAlign", L"Center");
    g_cfg.align = AL_CENTER;
    for (int i = 0; i < AL_COUNT; ++i)
        if (_wcsicmp(align.c_str(), kAlignNames[i]) == 0) g_cfg.align = i;
    g_cfg.monitors = IniGetStr(L"Monitors", L"");               // empty = every HDR-capable monitor
    const double gamma = _wtof(IniGetStr(L"Gamma", L"none").c_str());   // "none" reads as 0
    g_cfg.gamma    = gamma >= 1.0 && gamma <= 4.0 ? gamma : 0;
    g_cfg.hideOver = IniGetStr(L"HideOver", L"vmconnect.exe");  // empty = never hide
}

static void SaveSettings() {
    if (g_cfg.right != INT_MIN) IniSet(L"Right", g_cfg.right);
    if (g_cfg.y != INT_MIN) IniSet(L"Y", g_cfg.y);
    IniSet(L"Locked", g_cfg.locked ? 1 : 0);
    IniSet(L"Size", g_cfg.size);
    WritePrivateProfileStringW(L"Widget", L"Theme", kThemeKeys[g_cfg.theme], g_iniPath.c_str());
    WritePrivateProfileStringW(L"Widget", L"TextAlign", kAlignNames[g_cfg.align], g_iniPath.c_str());
    WritePrivateProfileStringW(L"Widget", L"Monitors", g_cfg.monitors.c_str(), g_iniPath.c_str());
    WritePrivateProfileStringW(L"Widget", L"Gamma", GammaText(g_cfg.gamma).c_str(), g_iniPath.c_str());
    WritePrivateProfileStringW(L"Widget", L"HideOver", g_cfg.hideOver.c_str(), g_iniPath.c_str());
    FileStamp(g_iniPath, g_iniStamp);  // our own write must not trigger a reload
}

// ---------------------------------------------------------------- settings.ini file (also edited by hand)

static bool FileStamp(const std::wstring& path, FILETIME& ft) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return false;
    ft = a.ftLastWriteTime;
    return true;
}

static std::wstring Trim(const std::wstring& s) {
    size_t b = s.find_first_not_of(L" \t\r\n"), e = s.find_last_not_of(L" \t\r\n");
    return b == std::wstring::npos ? std::wstring() : s.substr(b, e - b + 1);
}

// "a; b ;c" -> { "a", "b", "c" } (empty items dropped).
static std::vector<std::wstring> SplitList(const std::wstring& list, const wchar_t* seps) {
    std::vector<std::wstring> out;
    for (size_t pos = 0; pos <= list.size();) {
        size_t end = list.find_first_of(seps, pos);
        if (end == std::wstring::npos) end = list.size();
        const std::wstring item = Trim(list.substr(pos, end - pos));
        if (!item.empty()) out.push_back(item);
        pos = end + 1;
    }
    return out;
}

static std::wstring JoinList(const std::vector<std::wstring>& items) {
    std::wstring s;
    for (const std::wstring& i : items) {
        if (!s.empty()) s += L";";
        s += i;
    }
    return s;
}

// Reads a UTF-8 (with or without BOM), UTF-16 LE (BOM) or ANSI text file.
static std::wstring ReadTextFile(const std::wstring& path, bool* utf16 = nullptr) {
    if (utf16) *utf16 = false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    std::string raw;
    LARGE_INTEGER sz{};
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart < 64 * 1024) {
        raw.resize((size_t)sz.QuadPart);
        DWORD rd = 0;
        if (!ReadFile(f, &raw[0], (DWORD)raw.size(), &rd, nullptr)) rd = 0;
        raw.resize(rd);
    }
    CloseHandle(f);

    if (raw.size() >= 2 && (BYTE)raw[0] == 0xFF && (BYTE)raw[1] == 0xFE) {
        if (utf16) *utf16 = true;
        return std::wstring((const wchar_t*)(raw.data() + 2), (raw.size() - 2) / sizeof(wchar_t));
    }
    size_t skip = (raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0) ? 3 : 0;
    const char* p = raw.data() + skip;
    int n = (int)(raw.size() - skip);
    if (n <= 0) return L"";
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int wn = MultiByteToWideChar(cp, flags, p, n, nullptr, 0);
    if (wn <= 0) {
        cp = CP_ACP;
        flags = 0;
        wn = MultiByteToWideChar(cp, flags, p, n, nullptr, 0);
    }
    if (wn <= 0) return L"";
    std::wstring w(wn, L'\0');
    MultiByteToWideChar(cp, flags, p, n, &w[0], wn);
    return w;
}

// One file for everything: [Widget] settings and [Labels] texts. The Windows profile API used to read it handles
// non-ASCII text (labels) only in UTF-16, so the file is kept in UTF-16 LE: Notepad keeps that encoding, and a
// file saved as UTF-8 or ANSI is converted back, content unchanged. Saved by hand, it is applied live.

static const wchar_t kIniSignature[] = L"; HdrToggleWidget settings.";   // first line of the help header
static const wchar_t kIniHeader[] =
    L"; HdrToggleWidget settings. Save this file: the widget applies the changes within a second.\r\n"
    L";\r\n"
    L"; [Labels]      text shown for each state. Empty = default text. Use \"quotes\" to keep leading/trailing spaces.\r\n"
    L"; [Colors]      text color for each state, as #RRGGBB (red, green, blue). Empty = default color.\r\n"
    L"; Monitors      the monitors whose HDR the widget shows and switches, separated by ;\r\n"
    L";               each one is a monitor id (right-click > Diagnostics lists them), a monitor name or a display\r\n"
    L";               number, e.g. Monitors=1;2 or Monitors=DELA1B2#4352. Empty = every HDR-capable monitor.\r\n"
    L";               The right-click menu > HDR monitors fills this in for you.\r\n"
    L"; Gamma         gamma curve loaded while HDR is on: none, 2.2, 2.4, 2.6, 2.8 or 3.0 (any value from 1.0 to 4.0).\r\n"
    L";               The right-click menu > Gamma correction sets it.\r\n"
    L"; HideOver      programs the widget hides behind when their window covers it, separated by ;\r\n"
    L";               e.g. vmconnect.exe;mstsc.exe for Hyper-V and Remote Desktop. Empty = never hide.\r\n"
    L"; Theme         Default, Windows10 or Windows11. The two Windows themes copy the font of the taskbar clock\r\n"
    L";               (no outline), and their white (#FFFFFF) turns black on a light taskbar.\r\n"
    L"; TextAlign     Left, Center (default) or Right: where the text sits in the widget, which is as wide as\r\n"
    L";               its longest label.\r\n"
    L"; Size          0 small, 1 medium, 2 large.\r\n";

static bool IsEmptyFile(const std::wstring& path) {   // empty or byte-order mark only
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) && a.nFileSizeHigh == 0 && a.nFileSizeLow <= 3;
}

// Written next to the file, then swapped in: an interrupted write never leaves half a file.
static bool WriteUtf16File(const std::wstring& path, const std::wstring& text) {
    const std::wstring tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const wchar_t bom = 0xFEFF;
    DWORD w = 0;
    BOOL ok = WriteFile(f, &bom, sizeof(bom), &w, nullptr) &&
              WriteFile(f, text.data(), (DWORD)(text.size() * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(f);
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

// Creates settings.ini (with its help header) if it is missing or empty; converts it to UTF-16 LE if needed.
// The help header is ours: added to a file that has none, and brought up to date when a newer version adds to it.
static void PrepareIniFile() {
    if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES || IsEmptyFile(g_iniPath)) {
        WriteUtf16File(g_iniPath, std::wstring(kIniHeader) + L"\r\n[Widget]\r\n\r\n[Labels]\r\n\r\n[Colors]\r\n");
        return;
    }
    bool utf16 = false;
    const std::wstring text = ReadTextFile(g_iniPath, &utf16);
    if (text.empty()) return;                                   // unreadable right now
    std::wstring fixed = text;
    if (fixed.rfind(kIniSignature, 0) == 0) {                   // our header: the leading ';' lines
        size_t end = 0;
        while (end < fixed.size() && fixed[end] == L';') {
            const size_t eol = fixed.find(L'\n', end);
            end = eol == std::wstring::npos ? fixed.size() : eol + 1;
        }
        fixed = kIniHeader + fixed.substr(end);
    } else if (fixed[0] != L';') {                               // file without a header
        fixed = std::wstring(kIniHeader) + L"\r\n" + fixed;
    }
    if (!utf16 || fixed != text) WriteUtf16File(g_iniPath, fixed);
}

// Missing keys are added with their default text, so every label is visible and editable.
static void LoadLabels() {
    for (int i = 0; i < ST_COUNT; ++i) {
        wchar_t buf[256];
        GetPrivateProfileStringW(L"Labels", kLabels[i].key, L"\x01", buf, ARRAYSIZE(buf), g_iniPath.c_str());
        std::wstring v = buf;
        if (v == L"\x01") {   // key missing (an empty value means the default text and stays empty)
            WritePrivateProfileStringW(L"Labels", kLabels[i].key, kLabels[i].defText, g_iniPath.c_str());
            v.clear();
        }
        if (v.size() > 64) v.resize(64);
        g_labelText[i] = v.empty() ? kLabels[i].defText : v;
    }
}

// "#RRGGBB" (the # is optional) -> color. false if the value is not such a color.
static bool ParseColor(const std::wstring& s, COLORREF& out) {
    std::wstring v = Trim(s);
    if (!v.empty() && v[0] == L'#') v.erase(0, 1);
    if (v.size() != 6 || v.find_first_not_of(L"0123456789abcdefABCDEF") != std::wstring::npos) return false;
    const unsigned long n = wcstoul(v.c_str(), nullptr, 16);
    out = RGB((n >> 16) & 0xFF, (n >> 8) & 0xFF, n & 0xFF);
    return true;
}

// [Colors]: missing keys are added with the default color. An empty or invalid value means the default color.
static void LoadColors() {
    for (int i = 0; i < ST_COUNT; ++i) {
        const LabelDef& d = kLabels[i];
        wchar_t buf[64];
        GetPrivateProfileStringW(L"Colors", d.key, L"\x01", buf, ARRAYSIZE(buf), g_iniPath.c_str());
        if (wcscmp(buf, L"\x01") == 0) {
            wchar_t hex[8];
            swprintf_s(hex, L"#%02X%02X%02X", d.r, d.g, d.b);
            WritePrivateProfileStringW(L"Colors", d.key, hex, g_iniPath.c_str());
        }
        if (!ParseColor(buf, g_labelColor[i])) g_labelColor[i] = RGB(d.r, d.g, d.b);
    }
}

// Reads settings.ini: at start, and again whenever the file is saved by hand.
static void LoadConfig() {
    PrepareIniFile();
    LoadSettings();
    LoadLabels();
    LoadColors();
    FileStamp(g_iniPath, g_iniStamp);   // our own writes above must not trigger a reload
}

// true if settings.ini changed since the widget last read or wrote it (checked on every tick).
static bool ConfigChanged() {
    FILETIME ft{};
    return FileStamp(g_iniPath, ft) && CompareFileTime(&ft, &g_iniStamp) != 0;
}

// ---------------------------------------------------------------- start with Windows (HKCU, no admin)

static std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
    return std::wstring(buf, n);
}

static bool IsAutostart() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    LSTATUS s = RegQueryValueExW(k, kAppName, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(k);
    return s == ERROR_SUCCESS;
}

static void SetAutostart(bool on) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring v = L"\"" + ExePath() + L"\"";
        RegSetValueExW(k, kAppName, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kAppName);
    }
    RegCloseKey(k);
}

// ---------------------------------------------------------------- HDR state of one monitor
//
// Windows 10 (1709) and 11 report and switch HDR through the "advanced color" display-config calls
// (DisplayConfigGetDeviceInfo / DisplayConfigSetDeviceInfo): per monitor, no admin rights.
// Windows 11 24H2 split "HDR" from "automatic color management": there, the new calls are used first, since
// "advanced color" alone can be on for SDR. They are declared here because older SDK headers do not have them
// (the names differ from the SDK ones, so a newer SDK does not clash).

static const int kGetColorInfo2 = 15;   // DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2
static const int kSetHdrState   = 16;   // DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE

enum : UINT32 {
    C2_LIMITED = 1u << 3,           // advancedColorLimitedByPolicy
    C2_HDR_SUPPORTED = 1u << 4,     // highDynamicRangeSupported
    C2_HDR_USER = 1u << 5,          // highDynamicRangeUserEnabled
};
static const UINT32 kModeHdr = 2;   // activeColorMode: 0 SDR, 1 wide color gamut, 2 HDR

struct HdrColorInfo2 {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    UINT32 value;                   // the C2_ flags
    UINT32 colorEncoding;
    UINT32 bitsPerColorChannel;
    UINT32 activeColorMode;
};
struct HdrSetState2 {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    UINT32 value;                   // bit 0: enable HDR
};
static_assert(sizeof(HdrColorInfo2) == 36, "unexpected layout");
static_assert(sizeof(HdrSetState2) == 24, "unexpected layout");

struct HdrInfo {
    bool   ok = false;          // the monitor answered
    bool   supported = false;   // HDR-capable: monitor, cable and graphics card
    bool   on = false;          // HDR is on: "Use HDR" in Windows settings (v2) or advanced color enabled (v1)
    bool   active = false;      // the monitor is really in HDR mode right now (what the gamma curve needs)
    bool   v2 = false;          // read with the Windows 11 24H2 calls
    bool   userOn = false;      // v2: "Use HDR" is on in Windows settings
    bool   limited = false;     // advanced color blocked by Windows
    int    mode = -1;           // v2: 0 SDR, 1 wide color gamut, 2 HDR
    UINT32 bits = 0;            // bits per color channel
};

static HdrInfo ReadHdr(const LUID& adapter, UINT32 target) {
    HdrInfo h;
    HdrColorInfo2 i2{};
    i2.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)kGetColorInfo2;
    i2.header.size = sizeof(i2);
    i2.header.adapterId = adapter;
    i2.header.id = target;
    if (DisplayConfigGetDeviceInfo(&i2.header) == ERROR_SUCCESS) {
        h.ok = h.v2 = true;
        h.supported = (i2.value & C2_HDR_SUPPORTED) != 0;
        h.mode = (int)i2.activeColorMode;
        h.userOn = (i2.value & C2_HDR_USER) != 0;
        h.on = h.userOn;   // "Use HDR" in Windows settings: the very switch this widget flips (Win+Alt+B does the same)
        h.active = i2.activeColorMode == kModeHdr;
        h.limited = (i2.value & C2_LIMITED) != 0;
        h.bits = i2.bitsPerColorChannel;
        return h;
    }

    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO i1{};
    i1.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
    i1.header.size = sizeof(i1);
    i1.header.adapterId = adapter;
    i1.header.id = target;
    if (DisplayConfigGetDeviceInfo(&i1.header) == ERROR_SUCCESS) {
        h.ok = true;
        h.supported = i1.advancedColorSupported != 0;
        h.on = h.active = i1.advancedColorEnabled != 0;
        h.userOn = h.on;
        h.limited = i1.advancedColorForceDisabled != 0;
        h.bits = i1.bitsPerColorChannel;
    }
    return h;
}

// Asks Windows to turn HDR on or off for one monitor; returns the Windows error code (0 = accepted).
static LONG SetHdrRaw(const LUID& adapter, UINT32 target, bool on, bool useV2) {
    if (useV2) {
        HdrSetState2 s{};
        s.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)kSetHdrState;
        s.header.size = sizeof(s);
        s.header.adapterId = adapter;
        s.header.id = target;
        s.value = on ? 1u : 0u;
        return DisplayConfigSetDeviceInfo(&s.header);
    }
    DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE s{};
    s.header.type = DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE;
    s.header.size = sizeof(s);
    s.header.adapterId = adapter;
    s.header.id = target;
    s.enableAdvancedColor = on ? 1 : 0;
    return DisplayConfigSetDeviceInfo(&s.header);
}

// The monitor takes a moment (it blanks) to change mode: wait until Windows reports the new state.
static bool WaitHdr(const LUID& adapter, UINT32 target, bool on, DWORD timeoutMs) {
    for (DWORD waited = 0;; waited += 100) {
        const HdrInfo h = ReadHdr(adapter, target);
        if (h.ok && h.on == on) return true;
        if (waited >= timeoutMs) return false;
        Sleep(100);
    }
}

// Turns HDR on or off for one monitor. On a Windows 11 24H2 system the new call is tried first, then the
// classic one. What counts is what Windows reports afterwards, not the answer of the call: a monitor that cannot
// really enter HDR mode (a virtual display, say) can answer with an error and still keep the setting.
static bool ApplyHdr(const LUID& adapter, UINT32 target, bool on, std::wstring& why) {
    const HdrInfo cur = ReadHdr(adapter, target);
    if (!cur.ok)        { why = L"the monitor did not answer"; return false; }
    if (!cur.supported) { why = L"HDR is not supported (monitor, cable or graphics card)"; return false; }
    if (cur.on == on) return true;
    LONG rc = ERROR_SUCCESS;
    for (int api = cur.v2 ? 0 : 1; api < 2; ++api) {
        rc = SetHdrRaw(adapter, target, on, api == 0);
        if (WaitHdr(adapter, target, on, rc == ERROR_SUCCESS ? 4000 : 1000)) return true;
    }
    why = cur.limited ? std::wstring(L"Windows blocks HDR on this monitor right now")
                      : L"Windows refused (error " + std::to_wstring(rc) + L")";
    return false;
}

// ---------------------------------------------------------------- monitors

struct Monitor {
    LUID         adapter{};
    UINT32       target = 0;
    std::wstring name;       // EDID name ("DELL AW3423DW")
    std::wstring hwId;       // hardware id ("DELA1B2")
    std::wstring id;         // hwId#target: tells two identical monitors apart, and stays the same after a reboot
    int          number = 0; // 1 for \\.\DISPLAY1: the number Windows shows in Settings > Display
    bool         primary = false;
    HdrInfo      hdr;
};

static std::vector<Monitor> g_mon;
static bool g_topoDirty = true;
static int  g_topoTick = 0;

static BOOL CALLBACK FindPrimary(HMONITOR h, HDC, LPRECT, LPARAM lp) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(h, &mi) && (mi.dwFlags & MONITORINFOF_PRIMARY)) *(std::wstring*)lp = mi.szDevice;
    return TRUE;
}

// Lists the monitors that are on right now. false = the system did not answer (the old list is kept).
static bool QueryMonitors(std::vector<Monitor>& out) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG rc = ERROR_INSUFFICIENT_BUFFER;
    for (int attempt = 0; attempt < 4 && rc == ERROR_INSUFFICIENT_BUFFER; ++attempt) {
        UINT32 np = 0, nm = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return false;
        if (np == 0) { out.clear(); return true; }
        paths.resize(np);
        modes.resize(nm);
        rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr);
        if (rc == ERROR_SUCCESS) paths.resize(np);
    }
    if (rc != ERROR_SUCCESS) return false;

    std::wstring primaryDev;
    EnumDisplayMonitors(nullptr, nullptr, FindPrimary, (LPARAM)&primaryDev);

    out.clear();
    for (const DISPLAYCONFIG_PATH_INFO& p : paths) {
        Monitor m;
        m.adapter = p.targetInfo.adapterId;
        m.target = p.targetInfo.id;

        DISPLAYCONFIG_TARGET_DEVICE_NAME tn{};
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tn.header.size = sizeof(tn);
        tn.header.adapterId = m.adapter;
        tn.header.id = m.target;
        std::wstring devPath;
        if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS) {
            m.name = tn.monitorFriendlyDeviceName;
            devPath = tn.monitorDevicePath;      // \\?\DISPLAY#DELA1B2#5&1a2b3c4d&0&UID4352#{guid}
        }
        const size_t h1 = devPath.find(L'#');
        if (h1 != std::wstring::npos) {
            const size_t h2 = devPath.find(L'#', h1 + 1);
            m.hwId = devPath.substr(h1 + 1, h2 == std::wstring::npos ? std::wstring::npos : h2 - h1 - 1);
        }
        if (m.hwId.empty()) m.hwId = L"UNKNOWN";
        if (m.name.empty()) m.name = L"Unnamed monitor";
        m.id = m.hwId + L"#" + std::to_wstring(m.target);

        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{};
        sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sn.header.size = sizeof(sn);
        sn.header.adapterId = p.sourceInfo.adapterId;
        sn.header.id = p.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sn.header) == ERROR_SUCCESS) {
            const wchar_t* digits = wcsstr(sn.viewGdiDeviceName, L"DISPLAY");
            m.number = digits ? _wtoi(digits + 7) : 0;
            m.primary = !primaryDev.empty() && _wcsicmp(primaryDev.c_str(), sn.viewGdiDeviceName) == 0;
        }
        out.push_back(m);
    }
    std::stable_sort(out.begin(), out.end(), [](const Monitor& a, const Monitor& b) { return a.number < b.number; });
    return true;
}

static void ReadStates() {
    for (Monitor& m : g_mon) {
        m.hdr = ReadHdr(m.adapter, m.target);
        if (!m.hdr.ok) g_topoDirty = true;    // unplugged or reconfigured: list the monitors again
    }
}

static void RefreshTopology() {
    std::vector<Monitor> v;
    if (QueryMonitors(v)) {
        g_mon = std::move(v);
        g_topoDirty = false;
        ReadStates();                          // (may set the flag again)
    } else {
        g_topoDirty = true;
    }
    g_topoTick = 0;
}

// "2", "Display 2", "DISPLAY2" or "\\.\DISPLAY2" -> 2; 0 if the entry is not a display number.
static int DisplayNumber(const std::wstring& tok) {
    const wchar_t* p = tok.c_str();
    if (_wcsnicmp(p, L"\\\\.\\", 4) == 0) p += 4;
    if (_wcsnicmp(p, L"display", 7) == 0) p += 7;
    while (*p == L' ') ++p;
    if (!*p || wcsspn(p, L"0123456789") != wcslen(p)) return 0;
    return _wtoi(p);
}

// One entry of the Monitors setting designates this monitor: its id, its hardware id (every monitor of that
// model), its name or its display number.
static bool MatchesToken(const Monitor& m, const std::wstring& tok) {
    if (_wcsicmp(tok.c_str(), m.id.c_str()) == 0 || _wcsicmp(tok.c_str(), m.hwId.c_str()) == 0 ||
        _wcsicmp(tok.c_str(), m.name.c_str()) == 0)
        return true;
    const int n = DisplayNumber(tok);
    return n > 0 && n == m.number;
}

static bool MatchesAny(const Monitor& m, const std::vector<std::wstring>& tokens) {
    for (const std::wstring& t : tokens)
        if (MatchesToken(m, t)) return true;
    return false;
}

// Monitors the widget shows and switches: those named in the Monitors setting (empty = all of them) that can do HDR.
static bool IsTarget(const Monitor& m, const std::vector<std::wstring>& tokens) {
    return m.hdr.ok && m.hdr.supported && (tokens.empty() || MatchesAny(m, tokens));
}

// HDR ON only when every targeted monitor is on; any monitor still off (or none usable) is not "on".
static State ComputeState() {
    const std::vector<std::wstring> tokens = SplitList(g_cfg.monitors, L";");
    int n = 0, on = 0;
    for (const Monitor& m : g_mon)
        if (IsTarget(m, tokens)) {
            ++n;
            if (m.hdr.on) ++on;
        }
    return n == 0 ? ST_NODATA : (on == n ? ST_ON : ST_OFF);
}

// Right-click > HDR monitors: the selection after the user ticks or unticks monitor `idx`. Entries of monitors
// that are not connected right now (a docked screen, say) are kept as they are; the rest is saved as monitor ids.
static void ToggleMonitorSelection(size_t idx) {
    if (idx >= g_mon.size()) return;
    const std::vector<std::wstring> tokens = SplitList(g_cfg.monitors, L";");
    std::vector<bool> sel(g_mon.size(), false);
    for (size_t i = 0; i < g_mon.size(); ++i)
        sel[i] = tokens.empty() ? g_mon[i].hdr.supported : MatchesAny(g_mon[i], tokens);
    sel[idx] = !sel[idx];

    std::vector<std::wstring> out;
    for (const std::wstring& t : tokens) {
        bool connected = false;
        for (const Monitor& m : g_mon) connected = connected || MatchesToken(m, t);
        if (!connected) out.push_back(t);
    }
    for (size_t i = 0; i < g_mon.size(); ++i)
        if (sel[i]) out.push_back(g_mon[i].id);
    g_cfg.monitors = JoinList(out);   // nothing left = back to "every HDR-capable monitor"
}

// ---------------------------------------------------------------- switching HDR

struct ToggleTarget { LUID adapter; UINT32 id; std::wstring name; };
struct ToggleJob { std::vector<ToggleTarget> targets; bool on = false; };
struct ToggleResult { int ok = 0; int failed = 0; std::wstring summary; };

static volatile LONG g_toggling = 0;      // 1 while a switch is in progress
static ULONGLONG     g_toggleStart = 0;   // when it started (a switch that never comes back must not freeze the widget)
static std::wstring  g_lastSwitch;        // result of the last switch (diagnostics)

static void RunToggleJob(const ToggleJob& job, ToggleResult& res) {
    std::wstring problems;
    for (const ToggleTarget& t : job.targets) {
        std::wstring why;
        if (ApplyHdr(t.adapter, t.id, job.on, why)) {
            ++res.ok;
        } else {
            ++res.failed;
            problems += L"\r\n    " + t.name + L": " + why;
        }
    }
    res.summary = std::wstring(L"HDR ") + (job.on ? L"on" : L"off") + L": " + std::to_wstring(res.ok) + L" monitor(s) done";
    if (res.failed) res.summary += L", " + std::to_wstring(res.failed) + L" failed" + problems;
}

static std::unique_ptr<ToggleJob> BuildJob(bool on) {
    auto job = std::make_unique<ToggleJob>();
    job->on = on;
    const std::vector<std::wstring> tokens = SplitList(g_cfg.monitors, L";");
    for (const Monitor& m : g_mon)
        if (IsTarget(m, tokens)) job->targets.push_back({ m.adapter, m.target, m.name });
    return job;
}

// The monitor blanks for a second or more while it changes mode: done on a worker thread, so the widget
// (and the system's display-change messages to its window) never wait on it.
static HWND g_hwnd = nullptr;

static DWORD WINAPI ToggleThread(LPVOID p) {
    std::unique_ptr<ToggleJob> job((ToggleJob*)p);
    auto* res = new ToggleResult;
    RunToggleJob(*job, *res);
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_APP_TOGGLED, 0, (LPARAM)res)) delete res;
    return 0;
}

static State         g_state = ST_NODATA;
static bool          g_demo = false;
static int           g_demoTick = 0;
static int           g_w = 0, g_h = 0;
static void RenderInPlace();

static void StartToggle(bool on) {
    if (g_demo || g_toggling) return;
    std::unique_ptr<ToggleJob> job = BuildJob(on);
    if (job->targets.empty()) return;
    if (InterlockedCompareExchange(&g_toggling, 1, 0) != 0) return;
    g_toggleStart = GetTickCount64();
    ToggleJob* raw = job.release();
    HANDLE t = CreateThread(nullptr, 0, ToggleThread, raw, 0, nullptr);
    if (!t) {
        delete raw;
        InterlockedExchange(&g_toggling, 0);
        return;
    }
    CloseHandle(t);
    g_state = on ? ST_ON : ST_OFF;   // immediate feedback; the real state is read when the switch is done
    RenderInPlace();
}

// --on / --off / --toggle: switches the monitors of settings.ini without showing the widget. 0 done, 2 failed,
// 3 no HDR-capable monitor.
static int CommandLineSwitch(int mode /*0 off, 1 on, 2 toggle*/) {
    InitIniPath();
    LoadConfig();
    RefreshTopology();
    const State st = ComputeState();
    if (st == ST_NODATA) return 3;
    const bool on = mode == 2 ? st != ST_ON : mode == 1;
    std::unique_ptr<ToggleJob> job = BuildJob(on);
    ToggleResult res;
    RunToggleJob(*job, res);
    return res.failed ? 2 : 0;
}

// ---------------------------------------------------------------- gamma correction
//
// With HDR on, Windows shows SDR content (the desktop, most apps and games) with the piecewise sRGB curve instead of the
// pure gamma it was made for: the shadows come out lifted and washed out. When a gamma is chosen (right-click > Gamma
// correction), a 256-point correction curve is loaded into the graphics card's gamma ramp of every monitor that is in HDR
// mode and that the widget controls, and taken off again when HDR goes off or the widget exits. The curve is built from
// the monitor's SDR white level (the "SDR content brightness" slider), after dylanraga's sRGB-to-gamma LUT generator
// (https://dylanraga.github.io/gen-srgb-to-gamma-lut/), the same maths as the HDR Gamma Fix tray app.

// SMPTE ST 2084 (PQ)
static double PqEotf(double v) {
    const double p = std::pow(v, 1 / 78.84375);
    return 10000 * std::pow(std::max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125);
}
static double PqInvEotf(double nits) {
    const double p = std::pow(nits / 10000, 0.1593017578125);
    return std::pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375);
}
static double SrgbInvEotf(double l) { return l <= 0.00313066844250063 ? l * 12.92 : 1.055 * std::pow(l, 1 / 2.4) - 0.055; }

// What the ramp must output for the input v (0..1) so that SDR content follows a pure gamma instead of sRGB.
// NVIDIA (and Intel): the ramp works on the PQ signal, which depends on the SDR white level (nits).
// AMD: the ramp works before the PQ encoding, so the white level does not matter.
static double GammaCurve(double v, double white, double gamma, bool amd) {
    if (v <= 0) return 0;
    if (amd) return SrgbInvEotf(std::pow(v, gamma));
    const double nits = PqEotf(v);
    if (nits > white) return v;   // above SDR white it is HDR content: left alone
    return PqInvEotf(white * std::pow(SrgbInvEotf(nits / white), gamma));
}

typedef WORD Ramp[3][256];   // red, green, blue

static void BuildRamp(Ramp& r, double white, double gamma, bool amd) {
    for (int i = 0; i < 256; ++i)
        r[0][i] = r[1][i] = r[2][i] = (WORD)std::lround(std::clamp(GammaCurve(i / 255.0, white, gamma, amd), 0.0, 1.0) * 65535);
}

static void IdentityRamp(Ramp& r) {
    for (int i = 0; i < 256; ++i) r[0][i] = r[1][i] = r[2][i] = (WORD)(i * 257);
}

static bool IsIdentity(const Ramp& r) {
    for (int c = 0; c < 3; ++c)
        for (int i = 0; i < 256; ++i)
            if (std::abs((int)r[c][i] - i * 257) > 512) return false;
    return true;
}

// Reads (set = false) or loads (set = true) the gamma ramp of display \\.\DISPLAY<number>.
static bool RampIo(int number, bool set, Ramp& r) {
    wchar_t dev[32];
    swprintf_s(dev, L"\\\\.\\DISPLAY%d", number);
    HDC dc = CreateDCW(L"DISPLAY", dev, nullptr, nullptr);
    if (!dc) return false;
    const BOOL ok = set ? SetDeviceGammaRamp(dc, r) : GetDeviceGammaRamp(dc, r);
    DeleteDC(dc);
    return ok != 0;
}

// Windows' "SDR content brightness" of the monitor, in nits (the slider goes from 80 to 480).
static double SdrWhiteNits(const Monitor& m) {
    DISPLAYCONFIG_SDR_WHITE_LEVEL s{};
    s.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
    s.header.size = sizeof(s);
    s.header.adapterId = m.adapter;
    s.header.id = m.target;
    return DisplayConfigGetDeviceInfo(&s.header) == ERROR_SUCCESS && s.SDRWhiteLevel ? s.SDRWhiteLevel / 1000.0 * 80 : 80;
}

// true if the graphics card behind display \\.\DISPLAY<number> is an AMD one (PCI vendor 1002).
static bool IsAmdAdapter(int number) {
    wchar_t dev[32];
    swprintf_s(dev, L"\\\\.\\DISPLAY%d", number);
    DISPLAY_DEVICEW d{ sizeof(d) };
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); ++i)
        if (_wcsicmp(d.DeviceName, dev) == 0) return wcsstr(d.DeviceID, L"VEN_1002") != nullptr;
    return false;
}

struct GammaState {
    int number = 0;               // the display the curve is loaded on
    double white = 0, gamma = 0;  // what it was built for
    bool failed = false;          // the graphics driver refused it
    int  age = 0;                 // ticks since it was loaded
    std::vector<WORD> seen;       // the ramp as read back right after loading (empty: the read-back shows nothing usable)
};
static std::map<std::wstring, GammaState> g_gamma;   // by monitor id: the monitors our curve is loaded on
static bool g_gammaForce = false;                    // load it again at the next tick (the display mode changed)

static void ResetRamp(int number) {
    Ramp r;
    IdentityRamp(r);
    RampIo(number, true, r);
}

// Once per tick: loads the curve on the monitors that are in HDR mode, loads it again when the SDR white level or the
// chosen gamma changed or when Windows reset the ramp (it does that when HDR is switched, after sleep, with Settings open...),
// and takes it off monitors that left HDR mode, are no longer controlled by the widget, or when no gamma is chosen.
// Some graphics drivers read back an untouched ramp whatever was loaded: for those the curve cannot be checked, so it is
// simply sent again every 10 seconds (harmless, it is the same curve).
static void UpdateGamma() {
    const std::vector<std::wstring> tokens = SplitList(g_cfg.monitors, L";");
    for (const Monitor& m : g_mon) {
        if (!m.hdr.ok) continue;   // no answer right now: leave it as it is
        auto it = g_gamma.find(m.id);
        const bool wanted = g_cfg.gamma > 0 && m.hdr.active && m.number > 0 && IsTarget(m, tokens);
        if (!wanted) {
            if (it != g_gamma.end()) {
                ResetRamp(it->second.number);
                g_gamma.erase(it);
            }
            continue;
        }
        const bool amd = IsAmdAdapter(m.number);
        const double white = amd ? 0 : SdrWhiteNits(m);
        bool reload = it == g_gamma.end() || g_gammaForce;
        if (!reload) {
            const GammaState& s = it->second;
            Ramp cur;
            reload = s.failed || s.number != m.number || s.gamma != g_cfg.gamma || s.white != white ||
                     (s.seen.empty() ? ++it->second.age >= 10
                                     : RampIo(m.number, false, cur) && memcmp(cur, s.seen.data(), sizeof(Ramp)) != 0);
        }
        if (!reload) continue;
        if (it != g_gamma.end() && it->second.number != m.number) ResetRamp(it->second.number);   // the display was renumbered
        GammaState s;
        s.number = m.number;
        s.white = white;
        s.gamma = g_cfg.gamma;
        Ramp r, cur;
        BuildRamp(r, white, g_cfg.gamma, amd);
        s.failed = !RampIo(m.number, true, r);
        if (!s.failed && RampIo(m.number, false, cur) && !IsIdentity(cur)) s.seen.assign(&cur[0][0], &cur[0][0] + 3 * 256);
        g_gamma[m.id] = std::move(s);
    }
    g_gammaForce = false;
}

static void RevertGamma() {
    for (auto& kv : g_gamma) ResetRamp(kv.second.number);
    g_gamma.clear();
}

// ---------------------------------------------------------------- Windows 10 / Windows 11 themes
//
// The taskbar clock's own font, size and smoothing, without outline. Medium is the clock's size; Small and Large are
// the same style, one step down and up. Windows 10: Segoe UI drawn by the theme engine (DrawThemeTextEx). Windows 11:
// Segoe UI Variable drawn by DirectWrite, with fixed-width digits. Both smooth in shades of gray and give real
// transparency, so the text sits on the taskbar the way the clock does. Their DLLs are only loaded for these themes.

static const float kClockPx[] = { 11.f, 12.f, 14.f };   // text size at 100 % scaling (the clock is 12)

// The label box in a Windows theme, ready to be copied into the layered window.
struct ClockLabel {
    int W = 0, H = 0;          // same size for every state: the widest label
    std::vector<BYTE> px;      // W x H premultiplied BGRA
};

// true when the taskbar is in light mode: the clock is then written in black.
static bool TaskbarIsLight() {
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS && v != 0;
}

// Windows 10 clock: Segoe UI, drawn by the theme engine.
class ThemeText {
public:
    explicit ThemeText(float px)
        : theme_(OpenThemeData(nullptr, L"Window")),
          font_(CreateFontW(-std::lround(px), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI")) {}
    ~ThemeText() {
        if (font_) DeleteObject(font_);
        if (theme_) CloseThemeData(theme_);
    }
    ThemeText(const ThemeText&) = delete;
    ThemeText& operator=(const ThemeText&) = delete;

    bool Valid() const { return theme_ && font_; }   // no theme engine in high contrast mode

    SIZE Measure(const std::wstring& s) const {
        SIZE size{};
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ old = SelectObject(dc, font_);
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &size);
        SelectObject(dc, old);
        DeleteDC(dc);
        return size;
    }

    // dc holds a transparent top-down 32-bit bitmap of w x h pixels.
    void Draw(HDC dc, int x, int y, int w, int h, const std::wstring& s, COLORREF color) const {
        HGDIOBJ old = SelectObject(dc, font_);
        DTTOPTS o{ sizeof(o) };
        o.dwFlags = DTT_COMPOSITED | DTT_TEXTCOLOR;
        o.crText = color;
        RECT r{ x, y, w, h };
        DrawThemeTextEx(theme_, dc, 0, 0, s.c_str(), -1, DT_SINGLELINE | DT_LEFT | DT_TOP | DT_NOPREFIX, &r, &o);
        SelectObject(dc, old);
    }

private:
    HTHEME theme_;
    HFONT  font_;
};

static ComPtr<IDWriteFactory> g_dwrite;
static ComPtr<ID2D1Factory>   g_d2d;

// Windows 11 clock: Segoe UI Variable at the optical size of its point size (12 px = 9 pt). Plain Segoe UI where
// the variable font does not exist (Windows 10), or when asked for.
static ComPtr<IDWriteTextFormat> ClockFormat(float px, bool variable) {
    ComPtr<IDWriteTextFormat> format;
    ComPtr<IDWriteFactory6> factory6;
    ComPtr<IDWriteFontCollection2> fonts;
    UINT32 index = 0;
    BOOL found = FALSE;
    if (variable && SUCCEEDED(g_dwrite.As(&factory6)) &&
        SUCCEEDED(factory6->GetSystemFontCollection(FALSE, DWRITE_FONT_FAMILY_MODEL_TYPOGRAPHIC, &fonts)) &&
        SUCCEEDED(fonts->FindFamilyName(L"Segoe UI Variable", &index, &found)) && found) {
        const DWRITE_FONT_AXIS_VALUE axes[] = { { DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, px * 0.75f },
                                                { DWRITE_FONT_AXIS_TAG_WEIGHT, 400.f } };
        ComPtr<IDWriteTextFormat3> format3;
        if (SUCCEEDED(factory6->CreateTextFormat(L"Segoe UI Variable", nullptr, axes, ARRAYSIZE(axes), px, L"en-us", &format3))) {
            format3->SetAutomaticFontAxes(DWRITE_AUTOMATIC_FONT_AXES_NONE);
            format = format3;
        }
    }
    if (!format)
        g_dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                   DWRITE_FONT_STRETCH_NORMAL, px, L"en-us", &format);
    return format;
}

static ComPtr<IDWriteTextLayout> ClockLayout(IDWriteTextFormat* format, const std::wstring& s) {
    ComPtr<IDWriteTextLayout> layout;
    if (!format || FAILED(g_dwrite->CreateTextLayout(s.c_str(), (UINT32)s.size(), format, 4096.f, 256.f, &layout)))
        return nullptr;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteTypography> typography;   // fixed-width digits, like the clock
    if (SUCCEEDED(g_dwrite->CreateTypography(&typography))) {
        typography->AddFontFeature({ DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1 });
        layout->SetTypography(typography.Get(), { 0, (UINT32)s.size() });
    }
    return layout;
}

// Draws a layout with its top left corner at pixel (x, y) of the w x h bitmap selected in dc.
static bool DrawClockLayout(HDC dc, int w, int h, UINT dpi, int x, int y, IDWriteTextLayout* layout, COLORREF color) {
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,   // no GPU driver to load
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), (float)dpi, (float)dpi);
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    const RECT r{ 0, 0, w, h };
    if (!g_d2d && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_d2d.GetAddressOf()))) return false;
    if (FAILED(g_d2d->CreateDCRenderTarget(&props, &target)) || FAILED(target->BindDC(dc, &r))) return false;
    const D2D1_COLOR_F c = D2D1::ColorF(GetRValue(color) / 255.f, GetGValue(color) / 255.f, GetBValue(color) / 255.f);
    if (FAILED(target->CreateSolidColorBrush(c, &brush))) return false;
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->BeginDraw();
    target->DrawTextLayout(D2D1::Point2F(x * 96.f / dpi, y * 96.f / dpi), layout, brush.Get());
    return SUCCEEDED(target->EndDraw());
}

// Left edge of a text w wide in a box boxW wide that keeps pad free on each side, as TextAlign says.
static float AlignedX(float boxW, float pad, float w) {
    if (g_cfg.align == AL_LEFT) return pad;
    if (g_cfg.align == AL_RIGHT) return boxW - pad - w;
    return (boxW - w) / 2.f;
}

// Builds the label of state st in the current Windows theme: aligned in a box of fixed size, with the
// clickable area already in it. false = it could not be drawn (the Default look is used instead).
static bool BuildClockLabel(State st, UINT dpi, bool light, ClockLabel& out) {
    const float scale = dpi / 96.f;
    const float px = kClockPx[g_cfg.size];
    COLORREF color = g_labelColor[st];
    if (light && color == RGB(255, 255, 255)) color = RGB(0, 0, 0);   // white is the clock's color on a dark taskbar

    std::unique_ptr<ThemeText> gdi;
    if (g_cfg.theme == TH_WIN10) {
        gdi = std::make_unique<ThemeText>(px * scale);
        if (!gdi->Valid()) gdi.reset();   // DirectWrite with Segoe UI instead
    }
    ComPtr<IDWriteTextFormat> format;
    if (!gdi) {
        if (!g_dwrite && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                    reinterpret_cast<IUnknown**>(g_dwrite.GetAddressOf()))))
            return false;
        format = ClockFormat(px, g_cfg.theme == TH_WIN11);
    }

    ComPtr<IDWriteTextLayout> layout;   // of the state to show
    SIZE widest{}, shown{};
    for (int i = 0; i < ST_COUNT; ++i) {
        SIZE size{};
        if (gdi) {
            size = gdi->Measure(g_labelText[i]);
        } else {
            ComPtr<IDWriteTextLayout> l = ClockLayout(format.Get(), g_labelText[i]);
            DWRITE_TEXT_METRICS m{};
            if (!l || FAILED(l->GetMetrics(&m))) return false;
            size = { (LONG)std::ceil(m.widthIncludingTrailingWhitespace * scale), (LONG)std::ceil(m.height * scale) };
            if (i == st) layout = l;
        }
        widest.cx = std::max(widest.cx, size.cx);
        widest.cy = std::max(widest.cy, size.cy);
        if (i == st) shown = size;
    }

    const int pad = (int)std::lround(2 * scale);
    const int W = widest.cx + 2 * pad, H = widest.cy + 2 * pad;
    const int x = (int)AlignedX((float)W, (float)pad, (float)shown.cx), y = pad;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);   // starts fully transparent
    bool ok = dib && bits;
    if (ok) {
        HGDIOBJ old = SelectObject(dc, dib);
        if (gdi) gdi->Draw(dc, x, y, W, H, g_labelText[st], color);
        else     ok = DrawClockLayout(dc, W, H, dpi, x, y, layout.Get(), color);
        GdiFlush();
        if (ok) out.px.assign((const BYTE*)bits, (const BYTE*)bits + (size_t)W * H * 4);
        SelectObject(dc, old);
    }
    if (dib) DeleteObject(dib);
    DeleteDC(dc);
    if (!ok) return false;

    // Alpha = 0: clicks go through. Alpha = 1 around the displayed text: invisible but clickable.
    const int hitRight = std::min(W, x + (int)shown.cx + pad);
    for (int row = 0; row < H; ++row)
        for (int col = std::max(0, x - pad); col < hitRight; ++col) {
            BYTE& alpha = out.px[((size_t)row * W + col) * 4 + 3];
            if (alpha == 0) alpha = 1;
        }
    out.W = W;
    out.H = H;
    return true;
}

// ---------------------------------------------------------------- window

static HWINEVENTHOOK g_fgHook = nullptr;
static bool          g_busy = false;        // menu or dialog box open
static bool          g_pressed = false;     // left button pressed on the text
static bool          g_dragging = false;
static POINT         g_pressPt{};
static POINT         g_dragOff{};
static int           g_noDataTicks = 0;

// Builds the text outline (placed in a fixed-size box) and the size of that box.
static void BuildLabel(State st, UINT dpi, GraphicsPath& path, int& W, int& H, float& outline) {
    const float emPx = kSizesPt[g_cfg.size] * dpi / 72.f;
    outline = std::max(1.5f, emPx * 0.11f);
    const float pad = outline + 2.f * dpi / 96.f;

    FontFamily semibold(L"Segoe UI Semibold"), regular(L"Segoe UI");
    const FontFamily* fam = &semibold;
    INT style = FontStyleRegular;
    if (semibold.GetLastStatus() != Ok) {
        fam = regular.GetLastStatus() == Ok ? &regular : FontFamily::GenericSansSerif();
        style = FontStyleBold;
    }
    const StringFormat* fmt = StringFormat::GenericTypographic();

    // Fixed-size box (the widest of the labels): the text does not "jump" when the state changes.
    float maxW = 0, maxH = 0;
    for (int i = 0; i < ST_COUNT; ++i) {
        GraphicsPath p;
        p.AddString(g_labelText[i].c_str(), -1, fam, style, emPx, PointF(0, 0), fmt);
        RectF b;
        p.GetBounds(&b);
        maxW = std::max(maxW, b.Width);
        maxH = std::max(maxH, b.Height);
    }
    W = (int)std::ceil(maxW + 2 * pad);
    H = (int)std::ceil(maxH + 2 * pad);

    path.AddString(g_labelText[st].c_str(), -1, fam, style, emPx, PointF(0, 0), fmt);
    RectF cb;
    path.GetBounds(&cb);
    // Placed as TextAlign says. The box does not move, so the text keeps its left edge, its center or its right edge
    // when the state changes. Vertically centered.
    Matrix m;
    m.Translate(std::round(AlignedX((float)W, pad, cb.Width) - cb.X), std::round((H - cb.Height) / 2.f - cb.Y));
    path.Transform(&m);
}

// Semi-opaque dark outline + colored fill: readable on light and dark backgrounds alike.
static void PaintLabel(Graphics& g, GraphicsPath& path, float outline, State st) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    Pen pen(Color(200, 0, 0, 0), outline * 2);
    pen.SetLineJoin(LineJoinRound);
    g.DrawPath(&pen, &path);
    const COLORREF c = g_labelColor[st];
    SolidBrush brush(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)));
    g.FillPath(&brush, &path);
}

// Draws the current state; the window is placed by its RIGHT edge (right) and top edge (y), so that
// changing the text, size or screen never moves the right edge of the box.
static void Render(int right, int y) {
    UINT dpi = GetDpiForWindow(g_hwnd);
    if (!dpi) dpi = 96;
    GraphicsPath path;
    int W = 0, H = 0;
    float outline = 0;
    ClockLabel clock;   // Windows 10 / 11 themes (stays empty with the Default look)
    if (g_cfg.theme != TH_DEFAULT && BuildClockLabel(g_state, dpi, TaskbarIsLight(), clock)) {
        W = clock.W;
        H = clock.H;
    } else {
        BuildLabel(g_state, dpi, path, W, H, outline);
    }
    const int x = right - W;

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        if (!clock.px.empty()) {
            memcpy(bits, clock.px.data(), clock.px.size());
        } else {
            Bitmap bmp(W, H, W * 4, PixelFormat32bppPARGB, (BYTE*)bits);
            Graphics g(&bmp);
            // Alpha = 0: clicks go through (the box is as wide as the longest text and may cover
            // taskbar icons). Alpha = 1 around the displayed text: invisible but clickable, otherwise
            // only the pixels of the letters would catch the mouse.
            g.Clear(Color(0, 0, 0, 0));
            RectF tb;
            path.GetBounds(&tb);
            const REAL hitPad = outline + 2.f * dpi / 96.f;
            tb.Inflate(hitPad, hitPad);
            const INT hx = std::max(0, (INT)std::floor(tb.X)), hy = std::max(0, (INT)std::floor(tb.Y));
            const INT hr = std::min(W, (INT)std::ceil(tb.GetRight())), hb = std::min(H, (INT)std::ceil(tb.GetBottom()));
            SolidBrush hit(Color(1, 0, 0, 0));
            g.FillRectangle(&hit, hx, hy, hr - hx, hb - hy);
            PaintLabel(g, path, outline, g_state);
        }
        POINT dst{ x, y }, src{ 0, 0 };
        SIZE sz{ W, H };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_hwnd, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
        DeleteObject(dib);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    g_w = W;
    g_h = H;
}

// --render <file.png>: preview of every state on a dark and a light background (used for tests and docs).
static int RenderPreview(const wchar_t* file) {
    const UINT dpi = 144;
    GraphicsPath probe;
    int W = 0, H = 0;
    float outline = 0;
    BuildLabel(ST_OFF, dpi, probe, W, H, outline);
    ClockLabel clock;
    const bool themed = g_cfg.theme != TH_DEFAULT && BuildClockLabel(ST_OFF, dpi, false, clock);
    if (themed) {
        W = clock.W;
        H = clock.H;
    }
    Bitmap out(W * 2, H * ST_COUNT, PixelFormat32bppARGB);
    Graphics g(&out);
    SolidBrush dark(Color(255, 30, 30, 30)), light(Color(255, 235, 235, 235));
    g.FillRectangle(&dark, 0, 0, W, H * ST_COUNT);
    g.FillRectangle(&light, W, 0, W, H * ST_COUNT);
    for (int st = 0; st < ST_COUNT; ++st)
        for (int c = 0; c < 2; ++c) {
            if (themed) {   // left: on a dark taskbar, right: on a light one
                BuildClockLabel((State)st, dpi, c == 1, clock);
                Bitmap label(W, H, W * 4, PixelFormat32bppPARGB, clock.px.data());
                g.DrawImage(&label, c * W, st * H, W, H);
                continue;
            }
            GraphicsPath p;
            BuildLabel((State)st, dpi, p, W, H, outline);
            Matrix m;
            m.Translate((REAL)(c * W), (REAL)(st * H));
            p.Transform(&m);
            PaintLabel(g, p, outline, (State)st);
        }
    static const CLSID kPng = { 0x557cf406, 0x1a04, 0x11d3, { 0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e } };
    return out.Save(file, &kPng, nullptr) == Ok ? 0 : 2;
}

static void RenderInPlace() {
    RECT r;
    GetWindowRect(g_hwnd, &r);
    Render(r.right, r.top);
}

static void SavePosition() {
    RECT r;
    GetWindowRect(g_hwnd, &r);
    g_cfg.right = r.right;
    g_cfg.y = r.top;
    SaveSettings();
}

// If the saved position is no longer on a screen (monitor unplugged...), go back to the top center of the primary
// screen. On a first start the widget goes one line below that, so it does not sit on top of CcdParkWidget.
static void EnsureOnScreen(bool forceDefault) {
    RECT r;
    GetWindowRect(g_hwnd, &r);
    RECT probe{ r.left, r.top, r.left + g_w, r.top + g_h };
    if (!forceDefault && MonitorFromRect(&probe, MONITOR_DEFAULTTONULL)) return;
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - g_w) / 2;
    int y = mi.rcWork.top + 8 + g_h;
    Render(x + g_w, y);
}

// ---------------------------------------------------------------- hiding over VM windows
//
// The widget stays on top of everything, including a Hyper-V virtual machine window (vmconnect.exe) when the
// widget runs on the host. While the foreground window belongs to one of the HideOver programs and covers the
// widget, the widget hides; it comes back as soon as another window is in front or the VM window moves away.

static bool g_hiddenOver = false;

static std::wstring ProcessExeName(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t path[MAX_PATH * 2];
    DWORD n = ARRAYSIZE(path);
    std::wstring name;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        const wchar_t* slash = wcsrchr(path, L'\\');
        name = slash ? slash + 1 : path;
    }
    CloseHandle(h);
    return name;
}

// true if exe is in the HideOver list ("vmconnect.exe; mstsc.exe", case-insensitive).
static bool InHideOverList(const std::wstring& exe) {
    if (exe.empty()) return false;
    for (const std::wstring& item : SplitList(g_cfg.hideOver, L";,"))
        if (_wcsicmp(item.c_str(), exe.c_str()) == 0) return true;
    return false;
}

// true if fg belongs to a HideOver program and overlaps the widget.
static bool ShouldHideOver(HWND fg) {
    if (g_cfg.hideOver.empty() || !fg || !g_hwnd || fg == g_hwnd || IsIconic(fg)) return false;
    RECT fr, wr, both;
    if (!GetWindowRect(fg, &fr) || !GetWindowRect(g_hwnd, &wr) || !IntersectRect(&both, &fr, &wr)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid && pid != GetCurrentProcessId() && InHideOverList(ProcessExeName(pid));
}

static void UpdateVisibility(HWND fg) {
    const bool hide = ShouldHideOver(fg);
    if (hide == g_hiddenOver) return;
    g_hiddenOver = hide;
    ShowWindow(g_hwnd, hide ? SW_HIDE : SW_SHOWNOACTIVATE);
}

static void BringToTop() {
    if (g_busy || g_dragging || g_hiddenOver || !g_hwnd) return;
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

// ---------------------------------------------------------------- diagnostics

static std::wstring DiagnosticText() {
    RefreshTopology();
    const std::vector<std::wstring> tokens = SplitList(g_cfg.monitors, L";");
    std::wstring t;
    wchar_t buf[512];

    t += L"Monitors setting: ";
    t += tokens.empty() ? std::wstring(L"(empty) every HDR-capable monitor") : g_cfg.monitors;
    t += L"\r\nGamma correction: " + (g_cfg.gamma > 0 ? L"gamma " + GammaText(g_cfg.gamma) : std::wstring(L"none")) + L"\r\n\r\n";
    if (g_mon.empty()) t += L"No active monitor found.\r\n";
    for (size_t i = 0; i < g_mon.size(); ++i) {
        const Monitor& m = g_mon[i];
        swprintf_s(buf, L"%s  -  Display %d%s\r\n", m.name.c_str(), m.number, m.primary ? L", primary" : L"");
        t += buf;
        t += L"    id (for the Monitors setting): " + m.id + L"\r\n";
        t += L"    HDR: ";
        if (!m.hdr.ok) {
            t += L"unreadable";
        } else if (!m.hdr.supported) {
            t += L"not supported (monitor, cable or graphics card)";
        } else {
            t += m.hdr.on ? L"ON" : L"OFF";
            if (m.hdr.v2) {
                static const wchar_t* kMode[] = { L"SDR", L"wide color gamut", L"HDR" };
                swprintf_s(buf, L"   [Windows 11 24H2 API: mode %s, %u bits, \"Use HDR\" %s]",
                           (m.hdr.mode >= 0 && m.hdr.mode <= 2) ? kMode[m.hdr.mode] : L"?", m.hdr.bits,
                           m.hdr.userOn ? L"on" : L"off");
            } else {
                swprintf_s(buf, L"   [advanced color API, %u bits]", m.hdr.bits);
            }
            t += buf;
            if (m.hdr.v2 && m.hdr.on && m.hdr.mode != (int)kModeHdr)
                t += L"\r\n    \"Use HDR\" is on, but this monitor is not in HDR mode (virtual display, or Windows cannot use HDR on it right now)";
            if (m.hdr.limited) t += L"  (blocked by Windows)";
        }
        if (g_cfg.gamma > 0 && m.hdr.active) {
            const auto it = g_gamma.find(m.id);
            swprintf_s(buf, L"\r\n    gamma curve: %s   [SDR white level %.0f nits, %s curve]",
                       it == g_gamma.end() ? L"not loaded" : it->second.failed ? L"refused by the graphics driver" : L"loaded",
                       SdrWhiteNits(m), IsAmdAdapter(m.number) ? L"AMD" : L"NVIDIA / other");
            t += buf;
        }
        t += L"\r\n    shown and switched by the widget: ";
        t += IsTarget(m, tokens) ? L"yes" : L"no";
        t += L"\r\n\r\n";
    }
    for (const std::wstring& tok : tokens) {
        bool connected = false;
        for (const Monitor& m : g_mon) connected = connected || MatchesToken(m, tok);
        if (!connected) t += L"Monitors entry \"" + tok + L"\" matches no monitor right now.\r\n";
    }
    t += L"Displayed: " + g_labelText[ComputeState()];
    if (!g_lastSwitch.empty()) t += L"\r\nLast switch: " + g_lastSwitch;
    t += L"\r\nSettings file: " + g_iniPath;
    return t;
}

static void ShowDiagnostic() {
    std::wstring t = DiagnosticText();
    g_busy = true;
    MessageBoxW(g_hwnd, t.c_str(), L"HdrToggleWidget — diagnostics", MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
    g_busy = false;
}

// --dump <file>: writes the diagnostics (UTF-8) to a file and exits, without showing any window.
static int DumpDiagnostic(const wchar_t* path) {
    std::wstring t = DiagnosticText();
    int n = WideCharToMultiByte(CP_UTF8, 0, t.c_str(), (int)t.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, t.c_str(), (int)t.size(), &u[0], n, nullptr, nullptr);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 2;
    DWORD w = 0;
    BOOL ok = WriteFile(f, u.data(), (DWORD)u.size(), &w, nullptr);
    CloseHandle(f);
    return ok ? 0 : 2;
}

// ---------------------------------------------------------------- tick, menu, window procedure

// settings.ini saved by hand: everything is applied live. The widget stays where it is unless Right / Y changed.
static void ReloadConfig() {
    if (IsEmptyFile(g_iniPath)) {             // emptied, or caught in the middle of a save: keep the current settings
        FileStamp(g_iniPath, g_iniStamp);
        return;
    }
    RECT r;
    GetWindowRect(g_hwnd, &r);
    LoadConfig();
    if (g_cfg.right == INT_MIN) g_cfg.right = r.right;
    if (g_cfg.y == INT_MIN)     g_cfg.y = r.top;
    Render(g_cfg.right, g_cfg.y);
    EnsureOnScreen(false);
}

static void Tick() {
    if (!g_dragging && ConfigChanged()) ReloadConfig();   // settings.ini saved by hand: applied live
    State st = g_state;
    if (g_toggling && GetTickCount64() - g_toggleStart > 30000) InterlockedExchange(&g_toggling, 0);   // stuck: carry on
    if (g_demo) {
        st = (State)((g_demoTick++ / 2) % ST_COUNT);      // OFF, ON, N/A
    } else if (!g_toggling) {                             // while switching, the switch decides: no flicker
        if (g_topoDirty || ++g_topoTick >= kTopologyEvery) RefreshTopology();
        else ReadStates();
        UpdateGamma();
        st = ComputeState();
        // A monitor that blinks out for a moment (mode change) must not flash "N/A": it takes two ticks in a row.
        if (st == ST_NODATA && g_noDataTicks < 2) {
            ++g_noDataTicks;
            if (g_noDataTicks < 2) st = g_state;
        } else if (st != ST_NODATA) {
            g_noDataTicks = 0;
        }
    }
    if (st != g_state) {
        g_state = st;
        RenderInPlace();
    }
    UpdateVisibility(GetForegroundWindow());   // also catches a VM window moved over / away from the widget
    BringToTop();
}

static std::wstring MenuText(const std::wstring& s) {   // '&' would become an accelerator
    std::wstring o;
    for (wchar_t c : s) {
        o += c;
        if (c == L'&') o += L'&';
    }
    return o;
}

static void ShowMenu() {
    RefreshTopology();   // the monitors as they are right now
    HMENU m = CreatePopupMenu();
    HMENU mSize = CreatePopupMenu();
    HMENU mTheme = CreatePopupMenu();
    HMENU mAlign = CreatePopupMenu();
    HMENU mMon = CreatePopupMenu();
    HMENU mGamma = CreatePopupMenu();

    const bool canSwitch = !g_demo && !g_toggling && ComputeState() != ST_NODATA;
    AppendMenuW(m, MF_STRING | (canSwitch ? 0 : MF_GRAYED), ID_TOGGLE, g_state == ST_ON ? L"Turn HDR off" : L"Turn HDR on");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    const std::vector<std::wstring> tokens = SplitList(g_cfg.monitors, L";");
    AppendMenuW(mMon, MF_STRING | (tokens.empty() ? MF_CHECKED : 0), ID_ALLMON, L"All HDR-capable monitors");
    AppendMenuW(mMon, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < g_mon.size() && i < kMaxMenuMonitors; ++i) {
        const Monitor& mo = g_mon[i];
        std::wstring text = MenuText(mo.name) + L"  \u2014  Display " + std::to_wstring(mo.number);
        if (mo.primary) text += L", primary";
        UINT flags = MF_STRING;
        if (!mo.hdr.supported) {
            flags |= MF_GRAYED;
            text += L"  (no HDR)";
        } else if (IsTarget(mo, tokens)) {
            flags |= MF_CHECKED;
        }
        AppendMenuW(mMon, flags, ID_MON0 + i, text.c_str());
    }
    if (g_mon.empty()) AppendMenuW(mMon, MF_STRING | MF_GRAYED, 0, L"No monitor found");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mMon, L"HDR monitors");

    AppendMenuW(mGamma, MF_STRING, ID_GAMMA0, L"No gamma correction");
    AppendMenuW(mGamma, MF_SEPARATOR, 0, nullptr);
    int gammaSel = g_cfg.gamma <= 0 ? 0 : -1;   // (a hand-edited value that is not in the menu ticks nothing)
    for (int i = 0; i < (int)ARRAYSIZE(kGammas); ++i) {
        AppendMenuW(mGamma, MF_STRING, ID_GAMMA0 + 1 + i, (L"Gamma " + GammaText(kGammas[i])).c_str());
        if (std::fabs(kGammas[i] - g_cfg.gamma) < 1e-9) gammaSel = 1 + i;
    }
    if (gammaSel >= 0) CheckMenuRadioItem(mGamma, ID_GAMMA0, ID_GAMMA0 + (UINT)ARRAYSIZE(kGammas), ID_GAMMA0 + gammaSel, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mGamma, L"Gamma correction");

    AppendMenuW(m, MF_STRING | (g_cfg.locked ? MF_CHECKED : 0), ID_LOCK, L"Lock position");
    for (int i = 0; i < TH_COUNT; ++i) AppendMenuW(mTheme, MF_STRING, ID_THEME0 + i, kThemeNames[i]);
    CheckMenuRadioItem(mTheme, ID_THEME0, ID_THEME0 + TH_COUNT - 1, ID_THEME0 + g_cfg.theme, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mTheme, L"Theme");
    AppendMenuW(mSize, MF_STRING, ID_SIZE0, L"Small");
    AppendMenuW(mSize, MF_STRING, ID_SIZE1, L"Medium");
    AppendMenuW(mSize, MF_STRING, ID_SIZE2, L"Large");
    CheckMenuRadioItem(mSize, ID_SIZE0, ID_SIZE2, ID_SIZE0 + g_cfg.size, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mSize, L"Text size");
    for (int i = 0; i < AL_COUNT; ++i) AppendMenuW(mAlign, MF_STRING, ID_ALIGN0 + i, kAlignNames[i]);
    CheckMenuRadioItem(mAlign, ID_ALIGN0, ID_ALIGN0 + AL_COUNT - 1, ID_ALIGN0 + g_cfg.align, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mAlign, L"Text align");
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Edit settings…");
    AppendMenuW(m, MF_STRING | (IsAutostart() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_STRING, ID_DIAG, L"Diagnostics…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    g_busy = true;
    SetForegroundWindow(g_hwnd);
    UINT cmd = (UINT)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, nullptr);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    g_busy = false;
    DestroyMenu(m);  // also destroys the submenus

    switch (cmd) {
    case ID_TOGGLE:
        StartToggle(g_state != ST_ON);
        break;
    case ID_ALLMON:
        g_cfg.monitors.clear();
        SaveSettings();
        Tick();
        break;
    case ID_LOCK:
        g_cfg.locked = !g_cfg.locked;
        SaveSettings();
        break;
    case ID_THEME0 + TH_DEFAULT: case ID_THEME0 + TH_WIN10: case ID_THEME0 + TH_WIN11:
        g_cfg.theme = (int)cmd - ID_THEME0;
        SaveSettings();
        RenderInPlace();
        break;
    case ID_ALIGN0 + AL_LEFT: case ID_ALIGN0 + AL_CENTER: case ID_ALIGN0 + AL_RIGHT:
        g_cfg.align = (int)cmd - ID_ALIGN0;
        SaveSettings();
        RenderInPlace();
        break;
    case ID_SIZE0: case ID_SIZE1: case ID_SIZE2:
        g_cfg.size = (int)cmd - ID_SIZE0;
        SaveSettings();
        RenderInPlace();
        break;
    case ID_SETTINGS:
        // The file is first written out in full: every setting with its current value, even when the file was
        // deleted or comes from an older version. A hand edit not applied yet is read first, not overwritten.
        if (ConfigChanged()) ReloadConfig();
        PrepareIniFile();
        SavePosition();   // also writes every other setting
        LoadLabels();
        LoadColors();
        FileStamp(g_iniPath, g_iniStamp);
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + g_iniPath + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        break;
    case ID_AUTOSTART:
        SetAutostart(!IsAutostart());
        break;
    case ID_DIAG:
        ShowDiagnostic();
        break;
    case ID_EXIT:
        DestroyWindow(g_hwnd);
        break;
    default:
        if (cmd >= ID_GAMMA0 && cmd <= ID_GAMMA0 + ARRAYSIZE(kGammas)) {
            g_cfg.gamma = cmd == ID_GAMMA0 ? 0 : kGammas[cmd - ID_GAMMA0 - 1];
            SaveSettings();
            Tick();   // loaded (or taken off) right away
        } else if (cmd >= ID_MON0 && cmd < ID_MON0 + kMaxMenuMonitors) {
            ToggleMonitorSelection(cmd - ID_MON0);
            SaveSettings();
            Tick();
        }
        break;
    }
    BringToTop();
}

static void CALLBACK OnForegroundChanged(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD) {
    // A click on the taskbar brings it to the front: take the top spot back right away,
    // or hide if the new foreground window is a VM window covering the widget.
    if (hwnd == g_hwnd) return;
    UpdateVisibility(hwnd);
    BringToTop();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // never steals focus

    case WM_SETCURSOR:
        // Locked: hand; unlocked: move arrows (a click still switches HDR, a drag moves the widget).
        SetCursor(LoadCursorW(nullptr, g_cfg.locked ? IDC_HAND : IDC_SIZEALL));
        return TRUE;

    case WM_LBUTTONDOWN: {
        GetCursorPos(&g_pressPt);
        RECT r;
        GetWindowRect(hwnd, &r);
        g_dragOff = { g_pressPt.x - r.left, g_pressPt.y - r.top };
        g_pressed = true;
        g_dragging = false;
        SetCapture(hwnd);
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g_pressed && !g_cfg.locked) {
            POINT pt;
            GetCursorPos(&pt);
            // The widget only starts to move once the mouse has gone beyond the drag threshold: a plain click stays a click.
            if (!g_dragging && (std::abs(pt.x - g_pressPt.x) > GetSystemMetrics(SM_CXDRAG) ||
                                std::abs(pt.y - g_pressPt.y) > GetSystemMetrics(SM_CYDRAG)))
                g_dragging = true;
            if (g_dragging)
                SetWindowPos(hwnd, nullptr, pt.x - g_dragOff.x, pt.y - g_dragOff.y, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_pressed) {
            // Full click = button released over the text, without a drag: switches HDR (moving away before
            // releasing cancels it).
            const bool click = !g_dragging && GET_X_LPARAM(lp) >= 0 && GET_X_LPARAM(lp) < g_w &&
                               GET_Y_LPARAM(lp) >= 0 && GET_Y_LPARAM(lp) < g_h;
            g_pressed = false;
            ReleaseCapture();   // (WM_CAPTURECHANGED saves the position after a drag)
            if (click && g_state != ST_NODATA) StartToggle(g_state != ST_ON);
        }
        return 0;

    case WM_CAPTURECHANGED:
        g_pressed = false;
        if (g_dragging) {
            g_dragging = false;
            SavePosition();
            BringToTop();
        }
        return 0;

    case WM_RBUTTONUP:
        if (!g_dragging) ShowMenu();
        return 0;

    case WM_TIMER:
        if (wp == kTimerId) Tick();
        return 0;

    case WM_APP_TOGGLED: {
        std::unique_ptr<ToggleResult> r((ToggleResult*)lp);
        g_lastSwitch = r->summary;
        InterlockedExchange(&g_toggling, 0);
        RefreshTopology();            // what Windows says now, whatever the switch reported
        g_noDataTicks = 0;
        g_state = ComputeState();
        RenderInPlace();
        return 0;
    }

    case WM_SETTINGCHANGE:
        if (g_cfg.theme != TH_DEFAULT && lp && wcscmp((const wchar_t*)lp, L"ImmersiveColorSet") == 0)
            RenderInPlace();   // light / dark taskbar switched
        break;

    case WM_DPICHANGED:
        RenderInPlace();  // moved to another screen: redraw at the new scale, without moving
        return 0;

    case WM_DISPLAYCHANGE:
        g_topoDirty = true;   // a monitor came or went, or HDR / the mode changed: look again at the next tick
        g_gammaForce = true;  // and load the gamma curve again, Windows may have reset it
        EnsureOnScreen(false);
        return 0;

    case WM_DESTROY:
        RevertGamma();        // do not leave a curve behind that nothing looks after any more
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- entry point

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    g_demo = cmdLine && wcsstr(cmdLine, L"--demo") != nullptr;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::wstring dumpPath, renderPath;
    int switchMode = -1;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i < argc; ++i) {
            if (wcscmp(argv[i], L"--off") == 0)    switchMode = 0;
            if (wcscmp(argv[i], L"--on") == 0)     switchMode = 1;
            if (wcscmp(argv[i], L"--toggle") == 0) switchMode = 2;
            if (i + 1 >= argc) continue;
            if (wcscmp(argv[i], L"--dump") == 0)   dumpPath = argv[i + 1];
            if (wcscmp(argv[i], L"--render") == 0) renderPath = argv[i + 1];
        }
        if (argv) LocalFree(argv);
    }
    if (switchMode >= 0) return CommandLineSwitch(switchMode);
    if (!dumpPath.empty() || !renderPath.empty()) {
        InitIniPath();
        LoadConfig();
        if (!dumpPath.empty()) return DumpDiagnostic(dumpPath.c_str());
        GdiplusStartupInput gsi;
        ULONG_PTR tok = 0;
        if (GdiplusStartup(&tok, &gsi, nullptr) != Ok) return 1;
        int rc = RenderPreview(renderPath.c_str());
        GdiplusShutdown(tok);
        return rc;
    }

    // Work from the exe's own folder, never from the one it was started from (e.g. the extracted download):
    // a process keeps its current folder in use, so that folder could not be renamed or deleted.
    {
        std::wstring dir = ExePath();
        const size_t slash = dir.find_last_of(L'\\');
        if (slash != std::wstring::npos) SetCurrentDirectoryW(dir.substr(0, slash + 1).c_str());
    }

    HANDLE mutex = nullptr;
    if (!g_demo) {
        mutex = CreateMutexW(nullptr, FALSE, L"Local\\HdrToggleWidget.SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    }

    InitIniPath();
    LoadConfig();

    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    if (GdiplusStartup(&gdipToken, &gsi, nullptr) != Ok) return 1;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"HdrToggleWidgetWnd";
    RegisterClassExW(&wc);

    const bool hasPos = g_cfg.right != INT_MIN && g_cfg.y != INT_MIN;
    const int  y0     = hasPos ? g_cfg.y : 0;
    // Window created (1 px) where it must appear: GetDpiForWindow then returns the DPI of the right screen.
    const int  probeX = hasPos ? g_cfg.right - 1 : 0;
    g_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                             wc.lpszClassName, kAppName, WS_POPUP, probeX, y0, 1, 1,
                             nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;

    if (!g_demo) {
        RefreshTopology();
        g_state = ComputeState();
    } else {
        g_state = ST_OFF;
    }
    Render(hasPos ? g_cfg.right : 1, y0);
    EnsureOnScreen(!hasPos);
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    UpdateVisibility(GetForegroundWindow());
    BringToTop();

    SetTimer(g_hwnd, kTimerId, kPollMs, nullptr);
    g_fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                               OnForegroundChanged, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_fgHook) UnhookWinEvent(g_fgHook);
    GdiplusShutdown(gdipToken);
    if (mutex) CloseHandle(mutex);
    return 0;
}
