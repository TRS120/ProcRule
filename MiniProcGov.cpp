#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <deque>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cwctype>
#include <filesystem>

#ifdef _MSC_VER
#pragma comment(linker, "/SUBSYSTEM:WINDOWS")
#endif

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE_BEFORE_20H1
#define DWMWA_USE_IMMERSIVE_DARK_MODE_BEFORE_20H1 19
#endif

enum {
    ID_EDIT_SEARCH = 100,
    ID_LIST_PROC,
    ID_COMBO_PRIO,
    ID_CHK_ECO,
    ID_CHK_STARTUP,
    ID_BTN_AFFINITY,
    ID_CHK_AUTO_TREE,
    ID_BTN_SET,
    ID_BTN_REFRESH,
    ID_BTN_ADD_RULE,
    ID_BTN_MOD_RULE,
    ID_BTN_DEL_RULE,
    ID_BTN_APPLY_ALL,
    ID_BTN_EXPORT,
    ID_BTN_IMPORT,
    ID_LIST_RULES,
    ID_EDIT_MANUAL_EXE,
    ID_BTN_ADD_MANUAL,
    ID_STATUS,
    ID_TIMER_TREE = 1,
    WM_TRAYICON = WM_APP + 1,
    ID_TRAY_OPEN = 201,
    ID_TRAY_ENFORCE,
    ID_TRAY_EXIT,
    ID_CTX_PROC_SET = 301,
    ID_CTX_PROC_SAVE,
    ID_CTX_PROC_AFF,
    ID_CTX_RULE_MOD = 321,
    ID_CTX_RULE_APPLY,
    ID_CTX_RULE_DEL,
    ID_AFF_CHK_BASE = 500,
    ID_AFF_BTN_ALL = 900,
    ID_AFF_BTN_OK,
    ID_AFF_BTN_CANCEL,
    ID_MOD_COMBO_PRIO = 950,
    ID_MOD_CHK_ECO,
    ID_MOD_BTN_AFF,
    ID_MOD_BTN_SAVE,
    ID_MOD_BTN_CANCEL
};

struct PrioItem {
    const wchar_t* label;
    DWORD value;
};

static const PrioItem PRIO_LIST[] = {
    { L"Idle",         IDLE_PRIORITY_CLASS },
    { L"Below Normal", BELOW_NORMAL_PRIORITY_CLASS },
    { L"Normal",       NORMAL_PRIORITY_CLASS },
    { L"Above Normal", ABOVE_NORMAL_PRIORITY_CLASS },
    { L"High",         HIGH_PRIORITY_CLASS },
    { L"Realtime",     REALTIME_PRIORITY_CLASS }
};
static const int PRIO_COUNT = 6;

struct RuleEntry {
    DWORD priority = NORMAL_PRIORITY_CLASS;
    bool efficiency = false;
    DWORD_PTR affinity = 0; // 0 = All / unchanged
};

struct SnapProc {
    DWORD pid = 0;
    DWORD parentPid = 0;
    std::wstring exe;
};

struct AffinityDlgState {
    DWORD_PTR mask = 0;
    DWORD_PTR systemMask = 0;
    int cpuCount = 1;
    std::vector<HWND> checks;
    bool accepted = false;
};

struct ModifyRuleDlgState {
    std::wstring exeName;
    RuleEntry entry;
    HWND hCombo = nullptr;
    HWND hChkEco = nullptr;
    HWND hBtnAff = nullptr;
    bool accepted = false;
};

struct ThemePalette {
    bool dark = false;
    COLORREF bg = RGB(240, 240, 240);
    COLORREF surface = RGB(255, 255, 255);
    COLORREF btnBg = RGB(225, 225, 225);
    COLORREF border = RGB(160, 160, 160);
    COLORREF text = RGB(20, 20, 20);
    COLORREF muted = RGB(90, 90, 90);
    HBRUSH hBgBrush = nullptr;
    HBRUSH hSurfaceBrush = nullptr;
    HBRUSH hBtnBrush = nullptr;
};

HWND hEditSearch, hListProc, hComboPrio, hChkEco, hChkStartup, hBtnAffinity, hChkAutoTree;
HWND hListRules, hEditManualExe, hStatus;
NOTIFYICONDATAW g_nid{};
bool g_trayAdded = false;
bool g_forceExit = false;

ThemePalette g_theme{};
DWORD_PTR g_selectedAffinity = 0;
std::vector<std::wstring> g_allExes;
std::vector<std::wstring> g_filteredExes;
std::vector<std::wstring> g_ruleKeys;
std::map<std::wstring, RuleEntry> g_rules;

bool QuerySystemDarkMode() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    DWORD val = 1;
    DWORD size = sizeof(val);
    DWORD type = 0;
    LONG res = RegQueryValueExW(hKey, L"AppsUseLightTheme", nullptr, &type, reinterpret_cast<LPBYTE>(&val), &size);
    RegCloseKey(hKey);

    if (res == ERROR_SUCCESS && type == REG_DWORD) {
        return val == 0;
    }
    return false;
}

void RebuildThemeBrushes(bool dark) {
    if (g_theme.hBgBrush) { DeleteObject(g_theme.hBgBrush); g_theme.hBgBrush = nullptr; }
    if (g_theme.hSurfaceBrush) { DeleteObject(g_theme.hSurfaceBrush); g_theme.hSurfaceBrush = nullptr; }
    if (g_theme.hBtnBrush) { DeleteObject(g_theme.hBtnBrush); g_theme.hBtnBrush = nullptr; }

    g_theme.dark = dark;
    if (dark) {
        g_theme.bg = RGB(30, 32, 36);
        g_theme.surface = RGB(42, 45, 51);
        g_theme.btnBg = RGB(56, 60, 68);
        g_theme.border = RGB(82, 88, 98);
        g_theme.text = RGB(232, 235, 240);
        g_theme.muted = RGB(165, 172, 182);
    } else {
        g_theme.bg = RGB(240, 240, 240);
        g_theme.surface = RGB(255, 255, 255);
        g_theme.btnBg = RGB(228, 228, 228);
        g_theme.border = RGB(160, 160, 160);
        g_theme.text = RGB(20, 20, 20);
        g_theme.muted = RGB(85, 85, 85);
    }

    g_theme.hBgBrush = CreateSolidBrush(g_theme.bg);
    g_theme.hSurfaceBrush = CreateSolidBrush(g_theme.surface);
    g_theme.hBtnBrush = CreateSolidBrush(g_theme.btnBg);
}

void ApplyTitleBarTheme(HWND hwnd, bool dark) {
    if (!hwnd || !IsWindow(hwnd)) return;
    HMODULE hDwm = GetModuleHandleW(L"dwmapi.dll");
    if (!hDwm) hDwm = LoadLibraryW(L"dwmapi.dll");
    if (!hDwm) return;

    using FnDwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto fn = reinterpret_cast<FnDwmSetWindowAttribute>(GetProcAddress(hDwm, "DwmSetWindowAttribute"));
    if (!fn) return;

    BOOL useDark = dark ? TRUE : FALSE;
    if (FAILED(fn(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark)))) {
        fn(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE_BEFORE_20H1, &useDark, sizeof(useDark));
    }
}

void RefreshWindowTheme(HWND hwnd) {
    bool dark = QuerySystemDarkMode();
    RebuildThemeBrushes(dark);
    ApplyTitleBarTheme(hwnd, dark);

    EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL {
        InvalidateRect(child, nullptr, TRUE);
        return TRUE;
    }, 0);
    InvalidateRect(hwnd, nullptr, TRUE);
    UpdateWindow(hwnd);
}

LRESULT HandleControlColor(UINT msg, HDC hdc, HWND hwndCtrl) {
    if (!g_theme.dark) {
        return DefWindowProcW(hwndCtrl, msg, reinterpret_cast<WPARAM>(hdc), 0);
    }

    SetBkMode(hdc, TRANSPARENT);
    switch (msg) {
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        SetTextColor(hdc, g_theme.text);
        SetBkColor(hdc, g_theme.surface);
        return reinterpret_cast<LRESULT>(g_theme.hSurfaceBrush);

    case WM_CTLCOLORBTN:
        SetTextColor(hdc, g_theme.text);
        SetBkColor(hdc, g_theme.bg);
        return reinterpret_cast<LRESULT>(g_theme.hBgBrush);

    case WM_CTLCOLORSTATIC:
        SetTextColor(hdc, (hwndCtrl == hStatus) ? g_theme.muted : g_theme.text);
        SetBkColor(hdc, g_theme.bg);
        return reinterpret_cast<LRESULT>(g_theme.hBgBrush);

    default:
        return 0;
    }
}

void DrawOwnerButton(const DRAWITEMSTRUCT* dis) {
    if (!dis) return;
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;

    bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    bool disabled = (dis->itemState & ODS_DISABLED) != 0;

    COLORREF fill = g_theme.dark
        ? (pressed ? RGB(74, 80, 90) : g_theme.btnBg)
        : (pressed ? RGB(204, 228, 247) : g_theme.btnBg);
    HBRUSH brush = CreateSolidBrush(fill);
    FillRect(hdc, &rc, brush);
    DeleteObject(brush);

    HPEN pen = CreatePen(PS_SOLID, 1, g_theme.border);
    HPEN oldPen = (HPEN)SelectObject(hdc, pen);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(pen);

    wchar_t text[256]{};
    GetWindowTextW(dis->hwndItem, text, 256);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, disabled ? g_theme.muted : g_theme.text);
    RECT textRc = rc;
    if (pressed) OffsetRect(&textRc, 1, 1);
    DrawTextW(hdc, text, -1, &textRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t ch) {
        return (wchar_t)std::towlower(ch);
    });
    return s;
}

std::wstring Trim(const std::wstring& s) {
    size_t start = s.find_first_not_of(L" \t\r\n\"");
    if (start == std::wstring::npos) return L"";
    size_t end = s.find_last_not_of(L" \t\r\n\"");
    return s.substr(start, end - start + 1);
}

std::wstring NormalizeExeName(const std::wstring& input) {
    std::wstring t = ToLower(Trim(input));
    if (t.empty()) return L"";
    std::filesystem::path p(t);
    std::wstring fname = p.filename().wstring();
    return Trim(fname);
}

std::filesystem::path GetExePath() {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return std::filesystem::current_path() / L"MiniProcGov.exe";
    return std::filesystem::path(path);
}

std::filesystem::path GetExeDir() {
    return GetExePath().parent_path();
}

std::filesystem::path GetRulesPath() {
    return GetExeDir() / L"rules.txt";
}

std::filesystem::path GetLockPath() {
    return GetExeDir() / L"MiniProcGov.lock";
}

int GetLogicalCpuCount() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    return n;
}

DWORD_PTR GetSystemAffinityMaskSafe() {
    DWORD_PTR procMask = 0, sysMask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask) && sysMask != 0) {
        return sysMask;
    }
    int n = GetLogicalCpuCount();
    if (n >= 64) return ~static_cast<DWORD_PTR>(0);
    return (static_cast<DWORD_PTR>(1) << n) - 1;
}

std::wstring AffinityToText(DWORD_PTR mask) {
    if (mask == 0) return L"All Cores";
    DWORD_PTR sysMask = GetSystemAffinityMaskSafe();
    if ((mask & sysMask) == sysMask) return L"All Cores";

    std::vector<int> cores;
    int n = GetLogicalCpuCount();
    for (int i = 0; i < n; ++i) {
        if (mask & (static_cast<DWORD_PTR>(1) << i)) {
            cores.push_back(i);
        }
    }
    if (cores.empty()) return L"All Cores";

    std::wstring out = L"CPU ";
    for (size_t i = 0; i < cores.size(); ++i) {
        if (i > 0) out += L",";
        out += std::to_wstring(cores[i]);
    }
    return out;
}

std::wstring MaskToHex(DWORD_PTR mask) {
    std::wstringstream ss;
    ss << std::hex << mask;
    return ss.str();
}

DWORD_PTR HexToMask(const std::wstring& s) {
    std::wstring t = Trim(s);
    if (t.empty()) return 0;
    if (t.rfind(L"0x", 0) == 0 || t.rfind(L"0X", 0) == 0) t = t.substr(2);
    try {
        return static_cast<DWORD_PTR>(std::stoull(t, nullptr, 16));
    } catch (...) {
        return 0;
    }
}

bool IsCurrentProcessAdmin() {
    BOOL isAdmin = FALSE;
    PSID adminGroup = nullptr;
    SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&ntAuthority, 2,
                                 SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS,
                                 0, 0, 0, 0, 0, 0, &adminGroup)) {
        CheckTokenMembership(nullptr, adminGroup, &isAdmin);
        FreeSid(adminGroup);
    }
    return isAdmin != FALSE;
}

bool RunHiddenProcess(const std::wstring& cmdLine, DWORD& exitCode) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = cmdLine;
    if (!CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, 10000);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool IsStartupTaskRegistered() {
    DWORD code = 1;
    if (!RunHiddenProcess(L"schtasks.exe /Query /TN \"MiniProcGov\"", code)) return false;
    return code == 0;
}

bool SetStartupTaskEnabled(bool enable, std::wstring& errMsg) {
    DWORD code = 1;
    if (enable) {
        std::wstring exePath = GetExePath().wstring();
        std::wstring cmd = L"schtasks.exe /Create /TN \"MiniProcGov\" /TR \"\\\"" + exePath +
                           L"\\\"\" /SC ONLOGON /RL HIGHEST /F";
        if (!RunHiddenProcess(cmd, code) || code != 0) {
            errMsg = L"Failed to register Task Scheduler startup.";
            return false;
        }
        errMsg = L"Task Scheduler startup enabled (OnLogon, Highest).";
        return true;
    } else {
        if (!RunHiddenProcess(L"schtasks.exe /Delete /TN \"MiniProcGov\" /F", code) || code != 0) {
            errMsg = L"Failed to remove Task Scheduler startup.";
            return false;
        }
        errMsg = L"Task Scheduler startup removed.";
        return true;
    }
}

struct LockGuard {
    std::filesystem::path path;
    bool acquired = false;

    explicit LockGuard(const std::filesystem::path& p) : path(p) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            acquired = false;
            return;
        }
        std::wofstream f(path);
        if (f.is_open()) {
            f << GetCurrentProcessId() << L"\n";
            acquired = true;
        }
    }

    ~LockGuard() {
        if (acquired) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }
};

const wchar_t* PrioToText(DWORD p) {
    for (int i = 0; i < PRIO_COUNT; ++i)
        if (PRIO_LIST[i].value == p) return PRIO_LIST[i].label;
    return L"Unknown";
}

int PrioToIndex(DWORD p) {
    for (int i = 0; i < PRIO_COUNT; ++i)
        if (PRIO_LIST[i].value == p) return i;
    return 2;
}

void SetStatus(const std::wstring& msg) {
    if (hStatus) SetWindowTextW(hStatus, msg.c_str());
}

void UpdateAffinityButtonText() {
    if (!hBtnAffinity) return;
    if (g_selectedAffinity == 0) {
        SetWindowTextW(hBtnAffinity, L"Cores: All");
    } else {
        SetWindowTextW(hBtnAffinity, AffinityToText(g_selectedAffinity).c_str());
    }
}

bool SetEfficiencyMode(HANDLE hProc, bool enable) {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = enable ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    return SetProcessInformation(hProc, ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
}

bool ApplyProcessPolicy(DWORD pid, DWORD prio, bool efficiency, DWORD_PTR affinityMask) {
    HANDLE hProc = OpenProcess(
        PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION,
        FALSE,
        pid
    );
    if (!hProc) return false;

    bool ok = true;
    DWORD cur = GetPriorityClass(hProc);
    if (cur != prio) {
        if (!SetPriorityClass(hProc, prio)) ok = false;
    }

    if (efficiency) {
        if (!SetPriorityClass(hProc, IDLE_PRIORITY_CLASS)) ok = false;
        if (!SetEfficiencyMode(hProc, true)) ok = false;
    } else {
        SetEfficiencyMode(hProc, false);
    }

    if (affinityMask != 0) {
        DWORD_PTR sysMask = GetSystemAffinityMaskSafe();
        DWORD_PTR validMask = affinityMask & sysMask;
        if (validMask != 0) {
            if (!SetProcessAffinityMask(hProc, validMask)) ok = false;
        }
    }

    CloseHandle(hProc);
    return ok;
}

bool SaveRulesToFile(const std::filesystem::path& filePath) {
    std::wofstream f(filePath);
    if (!f.is_open()) return false;
    for (const auto& kv : g_rules) {
        f << kv.first << L"="
          << kv.second.priority << L"|"
          << (kv.second.efficiency ? 1 : 0) << L"|"
          << MaskToHex(kv.second.affinity) << L"\n";
    }
    return true;
}

int LoadRulesFromFile(const std::filesystem::path& filePath, bool merge) {
    std::wifstream f(filePath);
    if (!f.is_open()) return -1;

    if (!merge) g_rules.clear();

    int count = 0;
    std::wstring line;
    while (std::getline(f, line)) {
        line = Trim(line);
        if (line.empty()) continue;

        size_t eq = line.rfind(L'=');
        if (eq == std::wstring::npos) continue;

        std::wstring exeName = NormalizeExeName(line.substr(0, eq));
        std::wstring rest = Trim(line.substr(eq + 1));
        if (exeName.empty() || rest.empty()) continue;

        size_t p1 = rest.find(L'|');
        std::wstring prioStr = (p1 == std::wstring::npos) ? rest : rest.substr(0, p1);
        std::wstring ecoStr = L"0";
        std::wstring affStr = L"0";

        if (p1 != std::wstring::npos) {
            size_t p2 = rest.find(L'|', p1 + 1);
            if (p2 == std::wstring::npos) {
                ecoStr = rest.substr(p1 + 1);
            } else {
                ecoStr = rest.substr(p1 + 1, p2 - (p1 + 1));
                affStr = rest.substr(p2 + 1);
            }
        }

        try {
            DWORD prio = static_cast<DWORD>(std::stoul(Trim(prioStr)));
            bool eco = (Trim(ecoStr) == L"1");
            DWORD_PTR aff = HexToMask(affStr);
            g_rules[exeName] = RuleEntry{ prio, eco, aff };
            ++count;
        } catch (...) {
            continue;
        }
    }
    return count;
}

void SaveRules() {
    SaveRulesToFile(GetRulesPath());
}

void LoadRules() {
    LoadRulesFromFile(GetRulesPath(), false);
}

void RefreshRulesUI() {
    g_ruleKeys.clear();
    SendMessageW(hListRules, LB_RESETCONTENT, 0, 0);
    for (const auto& kv : g_rules) {
        g_ruleKeys.push_back(kv.first);
        std::wstring item = kv.first + L"  ->  " + PrioToText(kv.second.priority);
        if (kv.second.efficiency) item += L"  [Eco]";
        if (kv.second.affinity != 0) item += L"  [" + AffinityToText(kv.second.affinity) + L"]";
        SendMessageW(hListRules, LB_ADDSTRING, 0, (LPARAM)item.c_str());
    }
}

void ApplySearchFilter() {
    wchar_t qBuf[MAX_PATH]{};
    GetWindowTextW(hEditSearch, qBuf, MAX_PATH);
    std::wstring query = ToLower(Trim(qBuf));

    g_filteredExes.clear();
    SendMessageW(hListProc, LB_RESETCONTENT, 0, 0);

    for (const auto& exe : g_allExes) {
        if (query.empty() || exe.find(query) != std::wstring::npos) {
            g_filteredExes.push_back(exe);
            SendMessageW(hListProc, LB_ADDSTRING, 0, (LPARAM)exe.c_str());
        }
    }
}

std::vector<SnapProc> CaptureProcessSnapshot() {
    std::vector<SnapProc> procs;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return procs;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0) continue;
            std::wstring exe = NormalizeExeName(pe.szExeFile);
            if (!exe.empty()) {
                procs.push_back({ pe.th32ProcessID, pe.th32ParentProcessID, exe });
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return procs;
}

void RefreshProcesses() {
    auto procs = CaptureProcessSnapshot();
    std::set<std::wstring> uniqueExes;
    for (const auto& p : procs) {
        uniqueExes.insert(p.exe);
    }
    g_allExes.assign(uniqueExes.begin(), uniqueExes.end());
    ApplySearchFilter();
}

int ApplyPolicyToExeTree(const std::wstring& exeName, DWORD prio, bool efficiency, DWORD_PTR affinity) {
    std::wstring target = NormalizeExeName(exeName);
    if (target.empty()) return 0;

    auto procs = CaptureProcessSnapshot();
    std::map<DWORD, std::vector<DWORD>> children;
    std::deque<std::pair<DWORD, RuleEntry>> queue;
    std::set<DWORD> visited;

    RuleEntry rootRule{ prio, efficiency, affinity };
    for (const auto& p : procs) {
        children[p.parentPid].push_back(p.pid);
        if (p.exe == target) {
            queue.push_back({ p.pid, rootRule });
            visited.insert(p.pid);
        }
    }

    int applied = 0;
    while (!queue.empty()) {
        auto [pid, rule] = queue.front();
        queue.pop_front();

        if (ApplyProcessPolicy(pid, rule.priority, rule.efficiency, rule.affinity)) {
            ++applied;
        }

        auto itChild = children.find(pid);
        if (itChild != children.end()) {
            for (DWORD childPid : itChild->second) {
                if (visited.insert(childPid).second) {
                    queue.push_back({ childPid, rule });
                }
            }
        }
    }
    return applied;
}

int EnforceRulesTreeOnce() {
    if (g_rules.empty()) return 0;

    auto procs = CaptureProcessSnapshot();
    std::map<DWORD, std::vector<DWORD>> children;
    std::deque<std::pair<DWORD, RuleEntry>> queue;
    std::map<DWORD, RuleEntry> assigned;

    for (const auto& p : procs) {
        children[p.parentPid].push_back(p.pid);
        auto itRule = g_rules.find(p.exe);
        if (itRule != g_rules.end()) {
            assigned[p.pid] = itRule->second;
            queue.push_back({ p.pid, itRule->second });
        }
    }

    while (!queue.empty()) {
        auto [pid, rule] = queue.front();
        queue.pop_front();

        auto itChild = children.find(pid);
        if (itChild != children.end()) {
            for (DWORD childPid : itChild->second) {
                if (assigned.find(childPid) == assigned.end()) {
                    RuleEntry effective = rule;
                    for (const auto& p : procs) {
                        if (p.pid == childPid) {
                            auto itOwn = g_rules.find(p.exe);
                            if (itOwn != g_rules.end()) {
                                effective = itOwn->second;
                            }
                            break;
                        }
                    }
                    assigned[childPid] = effective;
                    queue.push_back({ childPid, effective });
                }
            }
        }
    }

    int applied = 0;
    for (const auto& kv : assigned) {
        if (ApplyProcessPolicy(kv.first, kv.second.priority, kv.second.efficiency, kv.second.affinity)) {
            ++applied;
        }
    }
    return applied;
}

LRESULT CALLBACK AffinityWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<AffinityDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        state = reinterpret_cast<AffinityDlgState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)state);
        ApplyTitleBarTheme(hwnd, g_theme.dark);

        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        const int cols = 4;
        const int startX = 14, startY = 14, cellW = 86, cellH = 24;

        for (int i = 0; i < state->cpuCount; ++i) {
            int col = i % cols;
            int row = i / cols;
            std::wstring label = L"CPU " + std::to_wstring(i);
            HWND chk = CreateWindowW(
                L"BUTTON", label.c_str(),
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                startX + col * cellW, startY + row * cellH, cellW - 6, 20,
                hwnd, (HMENU)(INT_PTR)(ID_AFF_CHK_BASE + i), nullptr, nullptr
            );
            SendMessageW(chk, WM_SETFONT, (WPARAM)hFont, TRUE);

            DWORD_PTR bit = static_cast<DWORD_PTR>(1) << i;
            bool enabled = (state->systemMask & bit) != 0;
            EnableWindow(chk, enabled ? TRUE : FALSE);

            bool checked = (state->mask == 0) ? enabled : ((state->mask & bit) != 0);
            SendMessageW(chk, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
            state->checks.push_back(chk);
        }

        int rows = (state->cpuCount + cols - 1) / cols;
        int btnY = startY + rows * cellH + 12;

        DWORD btnStyle = WS_CHILD | WS_VISIBLE | (g_theme.dark ? BS_OWNERDRAW : 0);
        HWND bAll = CreateWindowW(L"BUTTON", L"All Cores", btnStyle, 14, btnY, 96, 26, hwnd, (HMENU)ID_AFF_BTN_ALL, nullptr, nullptr);
        HWND bOk  = CreateWindowW(L"BUTTON", L"OK",        btnStyle, 184, btnY, 84, 26, hwnd, (HMENU)ID_AFF_BTN_OK, nullptr, nullptr);
        HWND bCan = CreateWindowW(L"BUTTON", L"Cancel",    btnStyle, 276, btnY, 84, 26, hwnd, (HMENU)ID_AFF_BTN_CANCEL, nullptr, nullptr);
        SendMessageW(bAll, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(bOk,  WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(bCan, WM_SETFONT, (WPARAM)hFont, TRUE);
        break;
    }

    case WM_ERASEBKGND:
        if (g_theme.dark && g_theme.hBgBrush) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, g_theme.hBgBrush);
            return 1;
        }
        break;

    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC: {
        LRESULT lr = HandleControlColor(msg, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp));
        if (lr != 0) return lr;
        break;
    }

    case WM_DRAWITEM:
        DrawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;

    case WM_COMMAND:
        if (!state) break;
        switch (LOWORD(wp)) {
        case ID_AFF_BTN_ALL:
            for (int i = 0; i < (int)state->checks.size(); ++i) {
                DWORD_PTR bit = static_cast<DWORD_PTR>(1) << i;
                if (state->systemMask & bit) {
                    SendMessageW(state->checks[i], BM_SETCHECK, BST_CHECKED, 0);
                }
            }
            break;

        case ID_AFF_BTN_OK: {
            DWORD_PTR built = 0;
            for (int i = 0; i < (int)state->checks.size(); ++i) {
                if (SendMessageW(state->checks[i], BM_GETCHECK, 0, 0) == BST_CHECKED) {
                    built |= (static_cast<DWORD_PTR>(1) << i);
                }
            }
            built &= state->systemMask;
            if (built == 0) {
                MessageBoxW(hwnd, L"Select at least one CPU core.", L"Affinity", MB_ICONWARNING | MB_OK);
                break;
            }
            state->mask = (built == state->systemMask) ? 0 : built;
            state->accepted = true;
            DestroyWindow(hwnd);
            break;
        }

        case ID_AFF_BTN_CANCEL:
            state->accepted = false;
            DestroyWindow(hwnd);
            break;
        }
        break;

    case WM_CLOSE:
        if (state) state->accepted = false;
        DestroyWindow(hwnd);
        break;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return 0;
}

bool PromptAffinityDialog(HWND owner, DWORD_PTR& inOutMask) {
    static bool registered = false;
    HINSTANCE hInst = (HINSTANCE)GetWindowLongPtrW(owner, GWLP_HINSTANCE);
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = AffinityWndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = L"MiniProcGovAffinityDlg";
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        registered = true;
    }

    AffinityDlgState state{};
    state.mask = inOutMask;
    state.cpuCount = GetLogicalCpuCount();
    state.systemMask = GetSystemAffinityMaskSafe();

    int cols = 4;
    int rows = (state.cpuCount + cols - 1) / cols;
    int width = 390;
    int height = 14 + rows * 24 + 12 + 26 + 46;

    EnableWindow(owner, FALSE);
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"MiniProcGovAffinityDlg", L"CPU Affinity",
        WS_CAPTION | WS_SYSMENU | WS_POPUP,
        CW_USEDEFAULT, CW_USEDEFAULT, width, height,
        owner, nullptr, hInst, &state
    );
    ShowWindow(dlg, SW_SHOW);

    MSG msg{};
    while (IsWindow(dlg) && GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);

    if (state.accepted) {
        inOutMask = state.mask;
        return true;
    }
    return false;
}

LRESULT CALLBACK ModifyRuleWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<ModifyRuleDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        state = reinterpret_cast<ModifyRuleDlgState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)state);
        ApplyTitleBarTheme(hwnd, g_theme.dark);

        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        DWORD btnStyle = g_theme.dark ? BS_OWNERDRAW : 0;
        auto Make = [&](LPCWSTR cls, LPCWSTR txt, DWORD style, int x, int y, int w, int h, int id) {
            HWND c = CreateWindowW(cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd, (HMENU)(INT_PTR)id, nullptr, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)hFont, TRUE);
            return c;
        };

        Make(L"STATIC", (L"Rule: " + state->exeName).c_str(), 0, 14, 14, 310, 20, 0);
        Make(L"STATIC", L"Priority:", 0, 14, 46, 70, 18, 0);
        state->hCombo = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 90, 43, 234, 160, ID_MOD_COMBO_PRIO);
        for (int i = 0; i < PRIO_COUNT; ++i)
            SendMessageW(state->hCombo, CB_ADDSTRING, 0, (LPARAM)PRIO_LIST[i].label);
        SendMessageW(state->hCombo, CB_SETCURSEL, PrioToIndex(state->entry.priority), 0);

        state->hChkEco = Make(L"BUTTON", L"Efficiency Mode", BS_AUTOCHECKBOX, 14, 76, 150, 22, ID_MOD_CHK_ECO);
        SendMessageW(state->hChkEco, BM_SETCHECK, state->entry.efficiency ? BST_CHECKED : BST_UNCHECKED, 0);

        std::wstring affLabel = (state->entry.affinity == 0) ? L"Cores: All" : AffinityToText(state->entry.affinity);
        state->hBtnAff = Make(L"BUTTON", affLabel.c_str(), btnStyle, 174, 75, 150, 24, ID_MOD_BTN_AFF);

        Make(L"BUTTON", L"Save & Apply", btnStyle, 134, 118, 92, 26, ID_MOD_BTN_SAVE);
        Make(L"BUTTON", L"Cancel",       btnStyle, 234, 118, 90, 26, ID_MOD_BTN_CANCEL);
        break;
    }

    case WM_ERASEBKGND:
        if (g_theme.dark && g_theme.hBgBrush) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, g_theme.hBgBrush);
            return 1;
        }
        break;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC: {
        LRESULT lr = HandleControlColor(msg, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp));
        if (lr != 0) return lr;
        break;
    }

    case WM_DRAWITEM:
        DrawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;

    case WM_COMMAND:
        if (!state) break;
        switch (LOWORD(wp)) {
        case ID_MOD_BTN_AFF:
            if (PromptAffinityDialog(hwnd, state->entry.affinity)) {
                std::wstring affLabel = (state->entry.affinity == 0) ? L"Cores: All" : AffinityToText(state->entry.affinity);
                SetWindowTextW(state->hBtnAff, affLabel.c_str());
            }
            break;

        case ID_MOD_BTN_SAVE: {
            int pIdx = (int)SendMessageW(state->hCombo, CB_GETCURSEL, 0, 0);
            if (pIdx < 0 || pIdx >= PRIO_COUNT) pIdx = 2;
            state->entry.priority = PRIO_LIST[pIdx].value;
            state->entry.efficiency = (SendMessageW(state->hChkEco, BM_GETCHECK, 0, 0) == BST_CHECKED);
            state->accepted = true;
            DestroyWindow(hwnd);
            break;
        }

        case ID_MOD_BTN_CANCEL:
            state->accepted = false;
            DestroyWindow(hwnd);
            break;
        }
        break;

    case WM_CLOSE:
        if (state) state->accepted = false;
        DestroyWindow(hwnd);
        break;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return 0;
}

bool PromptModifyRuleDialog(HWND owner, const std::wstring& exeName, RuleEntry& inOutEntry) {
    static bool registered = false;
    HINSTANCE hInst = (HINSTANCE)GetWindowLongPtrW(owner, GWLP_HINSTANCE);
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = ModifyRuleWndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = L"MiniProcGovModRuleDlg";
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        registered = true;
    }

    ModifyRuleDlgState state{};
    state.exeName = exeName;
    state.entry = inOutEntry;

    EnableWindow(owner, FALSE);
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"MiniProcGovModRuleDlg", L"Modify Rule",
        WS_CAPTION | WS_SYSMENU | WS_POPUP,
        CW_USEDEFAULT, CW_USEDEFAULT, 354, 194,
        owner, nullptr, hInst, &state
    );
    ShowWindow(dlg, SW_SHOW);

    MSG msg{};
    while (IsWindow(dlg) && GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);

    if (state.accepted) {
        inOutEntry = state.entry;
        return true;
    }
    return false;
}

void ExportRulesDialog(HWND hwnd) {
    wchar_t fileBuf[MAX_PATH] = L"miniprocgov-rules.txt";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    ofn.lpstrDefExt = L"txt";

    if (GetSaveFileNameW(&ofn)) {
        if (SaveRulesToFile(fileBuf)) {
            SetStatus(L"Exported rules to " + std::wstring(fileBuf));
        } else {
            SetStatus(L"Failed to export rules.");
        }
    }
}

void ImportRulesDialog(HWND hwnd) {
    wchar_t fileBuf[MAX_PATH] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (GetOpenFileNameW(&ofn)) {
        int loaded = LoadRulesFromFile(fileBuf, true);
        if (loaded >= 0) {
            SaveRules();
            RefreshRulesUI();
            int n = EnforceRulesTreeOnce();
            SetStatus(L"Imported " + std::to_wstring(loaded) + L" rule(s), applied to " + std::to_wstring(n) + L" tree process(es).");
        } else {
            SetStatus(L"Failed to import rules.");
        }
    }
}

void AddTrayIcon(HWND hwnd) {
    if (g_trayAdded) return;
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"Mini Process Governor");
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
}

void RemoveTrayIcon() {
    if (!g_trayAdded) return;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayAdded = false;
}

void RestoreFromTray(HWND hwnd) {
    ShowWindow(hwnd, SW_SHOW);
    ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    RemoveTrayIcon();
}

void ShowTrayMenu(HWND hwnd) {
    HMENU hMenu = CreatePopupMenu();
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_OPEN, L"Open");
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_ENFORCE, L"Force Apply Rules Now");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

void ShowListContextMenu(HWND hwnd, HWND listHwnd, bool isRulesList) {
    POINT pt{};
    GetCursorPos(&pt);
    POINT clientPt = pt;
    ScreenToClient(listHwnd, &clientPt);
    LRESULT hit = SendMessageW(listHwnd, LB_ITEMFROMPOINT, 0, MAKELPARAM(clientPt.x, clientPt.y));
    if (HIWORD(hit) == 0) {
        SendMessageW(listHwnd, LB_SETCURSEL, (WPARAM)LOWORD(hit), 0);
    }

    HMENU hMenu = CreatePopupMenu();
    if (!isRulesList) {
        AppendMenuW(hMenu, MF_STRING, ID_CTX_PROC_SET, L"Set Tree Now");
        AppendMenuW(hMenu, MF_STRING, ID_CTX_PROC_SAVE, L"Save Rule");
        AppendMenuW(hMenu, MF_STRING, ID_CTX_PROC_AFF, L"Affinity...");
    } else {
        AppendMenuW(hMenu, MF_STRING, ID_CTX_RULE_MOD, L"Modify Rule...");
        AppendMenuW(hMenu, MF_STRING, ID_CTX_RULE_APPLY, L"Apply Tree Now");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(hMenu, MF_STRING, ID_CTX_RULE_DEL, L"Delete Rule");
    }

    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

int GetSelectedPriorityIndex() {
    int pIdx = (int)SendMessageW(hComboPrio, CB_GETCURSEL, 0, 0);
    if (pIdx < 0 || pIdx >= PRIO_COUNT) return 2;
    return pIdx;
}

bool IsEfficiencyChecked() {
    return SendMessageW(hChkEco, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

bool IsAutoTreeChecked() {
    return SendMessageW(hChkAutoTree, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        RebuildThemeBrushes(QuerySystemDarkMode());
        ApplyTitleBarTheme(hwnd, g_theme.dark);

        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        DWORD btnStyle = g_theme.dark ? BS_OWNERDRAW : 0;
        auto Make = [&](LPCWSTR cls, LPCWSTR txt, DWORD style, int x, int y, int w, int h, int id) {
            HWND c = CreateWindowW(cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd, (HMENU)(INT_PTR)id, nullptr, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)hFont, TRUE);
            return c;
        };

        Make(L"STATIC", L"Search .exe:", 0, 12, 12, 75, 18, 0);
        hEditSearch = Make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 90, 9, 230, 22, ID_EDIT_SEARCH);
        hListProc = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 12, 38, 308, 194, ID_LIST_PROC);

        Make(L"STATIC", L"Priority:", 0, 12, 240, 50, 18, 0);
        hComboPrio = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 64, 237, 118, 160, ID_COMBO_PRIO);
        for (int i = 0; i < PRIO_COUNT; ++i)
            SendMessageW(hComboPrio, CB_ADDSTRING, 0, (LPARAM)PRIO_LIST[i].label);
        SendMessageW(hComboPrio, CB_SETCURSEL, 2, 0);

        hChkEco = Make(L"BUTTON", L"Efficiency Mode", BS_AUTOCHECKBOX, 190, 239, 130, 20, ID_CHK_ECO);
        hBtnAffinity = Make(L"BUTTON", L"Cores: All", btnStyle, 12, 266, 308, 23, ID_BTN_AFFINITY);

        Make(L"BUTTON", L"Set Tree", btnStyle, 12, 295, 98, 26, ID_BTN_SET);
        Make(L"BUTTON", L"Save Rule", btnStyle, 117, 295, 98, 26, ID_BTN_ADD_RULE);
        Make(L"BUTTON", L"Refresh", btnStyle, 222, 295, 98, 26, ID_BTN_REFRESH);

        Make(L"STATIC", L"Rules (.exe tree):", 0, 340, 12, 130, 18, 0);
        hChkAutoTree = Make(L"BUTTON", L"Watch Sub-Procs", BS_AUTOCHECKBOX, 535, 11, 125, 20, ID_CHK_AUTO_TREE);
        SendMessageW(hChkAutoTree, BM_SETCHECK, BST_CHECKED, 0);

        hListRules = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 340, 38, 320, 168, ID_LIST_RULES);

        Make(L"STATIC", L"EXE Name:", 0, 340, 215, 65, 18, 0);
        hEditManualExe = Make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 408, 212, 152, 22, ID_EDIT_MANUAL_EXE);
        Make(L"BUTTON", L"Add", btnStyle, 568, 212, 92, 23, ID_BTN_ADD_MANUAL);

        Make(L"BUTTON", L"Apply All", btnStyle, 340, 244, 102, 26, ID_BTN_APPLY_ALL);
        Make(L"BUTTON", L"Modify", btnStyle, 449, 244, 102, 26, ID_BTN_MOD_RULE);
        Make(L"BUTTON", L"Delete", btnStyle, 558, 244, 102, 26, ID_BTN_DEL_RULE);

        Make(L"BUTTON", L"Export", btnStyle, 340, 276, 102, 26, ID_BTN_EXPORT);
        Make(L"BUTTON", L"Import", btnStyle, 449, 276, 102, 26, ID_BTN_IMPORT);
        hChkStartup = Make(L"BUTTON", L"Task Startup", BS_AUTOCHECKBOX, 558, 279, 105, 20, ID_CHK_STARTUP);
        SendMessageW(hChkStartup, BM_SETCHECK, IsStartupTaskRegistered() ? BST_CHECKED : BST_UNCHECKED, 0);

        hStatus = Make(L"STATIC", L"Ready. Auto system theme + rules active.", 0, 12, 332, 648, 20, ID_STATUS);

        LoadRules();
        RefreshRulesUI();
        RefreshProcesses();
        UpdateAffinityButtonText();
        if (!g_rules.empty()) {
            int n = EnforceRulesTreeOnce();
            SetStatus(L"Loaded rules & applied to " + std::to_wstring(n) + L" tree process(es).");
        }
        SetTimer(hwnd, ID_TIMER_TREE, 1500, nullptr);
        break;
    }

    case WM_ERASEBKGND:
        if (g_theme.dark && g_theme.hBgBrush) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, g_theme.hBgBrush);
            return 1;
        }
        break;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC: {
        LRESULT lr = HandleControlColor(msg, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp));
        if (lr != 0) return lr;
        break;
    }

    case WM_DRAWITEM:
        DrawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;

    case WM_DWMCOLORIZATIONCHANGE:
        RefreshWindowTheme(hwnd);
        break;

    case WM_SETTINGCHANGE:
        if (!lp || lstrcmpiW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet") == 0) {
            RefreshWindowTheme(hwnd);
        }
        break;

    case WM_CONTEXTMENU: {
        HWND target = (HWND)wp;
        if (target == hListProc) {
            ShowListContextMenu(hwnd, hListProc, false);
            return 0;
        }
        if (target == hListRules) {
            ShowListContextMenu(hwnd, hListRules, true);
            return 0;
        }
        break;
    }

    case WM_TIMER:
        if (wp == ID_TIMER_TREE && IsAutoTreeChecked() && !g_rules.empty()) {
            EnforceRulesTreeOnce();
        }
        break;

    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) {
            AddTrayIcon(hwnd);
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        break;

    case WM_TRAYICON:
        if (lp == WM_LBUTTONDBLCLK) {
            RestoreFromTray(hwnd);
        } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            ShowTrayMenu(hwnd);
        }
        break;

    case WM_COMMAND:
        if (LOWORD(wp) == ID_EDIT_SEARCH && HIWORD(wp) == EN_CHANGE) {
            ApplySearchFilter();
            break;
        }

        switch (LOWORD(wp)) {
        case ID_TRAY_OPEN:
            RestoreFromTray(hwnd);
            break;

        case ID_TRAY_ENFORCE: {
            int n = EnforceRulesTreeOnce();
            SetStatus(L"Applied rules to " + std::to_wstring(n) + L" tree process(es).");
            break;
        }

        case ID_TRAY_EXIT:
            g_forceExit = true;
            DestroyWindow(hwnd);
            break;

        case ID_BTN_AFFINITY:
        case ID_CTX_PROC_AFF:
            if (PromptAffinityDialog(hwnd, g_selectedAffinity)) {
                UpdateAffinityButtonText();
                SetStatus(L"Selected affinity: " + AffinityToText(g_selectedAffinity));
            }
            break;

        case ID_CHK_STARTUP: {
            bool enable = (SendMessageW(hChkStartup, BM_GETCHECK, 0, 0) == BST_CHECKED);
            std::wstring statusMsg;
            if (!SetStartupTaskEnabled(enable, statusMsg)) {
                SendMessageW(hChkStartup, BM_SETCHECK, enable ? BST_UNCHECKED : BST_CHECKED, 0);
            }
            SetStatus(statusMsg);
            break;
        }

        case ID_BTN_REFRESH:
            RefreshProcesses();
            SetStatus(L"Refreshed.");
            break;

        case ID_BTN_SET:
        case ID_CTX_PROC_SET: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_filteredExes.size()) {
                SetStatus(L"Select an .exe first.");
                break;
            }
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            int n = ApplyPolicyToExeTree(g_filteredExes[sel], PRIO_LIST[pIdx].value, eco, g_selectedAffinity);
            SetStatus(L"Applied to " + std::to_wstring(n) + L" tree process(es) of " + g_filteredExes[sel]);
            break;
        }

        case ID_BTN_ADD_RULE:
        case ID_CTX_PROC_SAVE: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_filteredExes.size()) {
                SetStatus(L"Select an .exe to save.");
                break;
            }
            std::wstring exe = NormalizeExeName(g_filteredExes[sel]);
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            g_rules[exe] = RuleEntry{ PRIO_LIST[pIdx].value, eco, g_selectedAffinity };
            SaveRules();
            RefreshRulesUI();
            int n = ApplyPolicyToExeTree(exe, PRIO_LIST[pIdx].value, eco, g_selectedAffinity);
            SetStatus(L"Saved " + exe + L" (applied to " + std::to_wstring(n) + L" tree process(es)).");
            break;
        }

        case ID_BTN_ADD_MANUAL: {
            wchar_t buf[MAX_PATH]{};
            GetWindowTextW(hEditManualExe, buf, MAX_PATH);
            std::wstring exe = NormalizeExeName(buf);
            if (exe.empty()) {
                SetStatus(L"Enter an .exe name.");
                break;
            }
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            g_rules[exe] = RuleEntry{ PRIO_LIST[pIdx].value, eco, g_selectedAffinity };
            SaveRules();
            RefreshRulesUI();
            int n = ApplyPolicyToExeTree(exe, PRIO_LIST[pIdx].value, eco, g_selectedAffinity);
            SetWindowTextW(hEditManualExe, L"");
            SetStatus(L"Added " + exe + L" (applied to " + std::to_wstring(n) + L" tree process(es)).");
            break;
        }

        case ID_BTN_APPLY_ALL: {
            int n = EnforceRulesTreeOnce();
            SetStatus(L"Applied all rules to " + std::to_wstring(n) + L" tree process(es).");
            break;
        }

        case ID_BTN_MOD_RULE:
        case ID_CTX_RULE_MOD: {
            int sel = (int)SendMessageW(hListRules, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_ruleKeys.size()) {
                SetStatus(L"Select a rule to modify.");
                break;
            }
            const std::wstring& key = g_ruleKeys[sel];
            auto it = g_rules.find(key);
            if (it == g_rules.end()) break;

            RuleEntry edited = it->second;
            if (PromptModifyRuleDialog(hwnd, key, edited)) {
                it->second = edited;
                SaveRules();
                RefreshRulesUI();
                int n = ApplyPolicyToExeTree(key, edited.priority, edited.efficiency, edited.affinity);
                SetStatus(L"Updated " + key + L" (applied to " + std::to_wstring(n) + L" tree process(es)).");
            }
            break;
        }

        case ID_CTX_RULE_APPLY: {
            int sel = (int)SendMessageW(hListRules, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_ruleKeys.size()) break;
            const std::wstring& key = g_ruleKeys[sel];
            auto it = g_rules.find(key);
            if (it == g_rules.end()) break;
            int n = ApplyPolicyToExeTree(key, it->second.priority, it->second.efficiency, it->second.affinity);
            SetStatus(L"Applied " + key + L" to " + std::to_wstring(n) + L" tree process(es).");
            break;
        }

        case ID_BTN_DEL_RULE:
        case ID_CTX_RULE_DEL: {
            int sel = (int)SendMessageW(hListRules, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_ruleKeys.size()) break;
            g_rules.erase(g_ruleKeys[sel]);
            SaveRules();
            RefreshRulesUI();
            SetStatus(L"Rule deleted.");
            break;
        }

        case ID_BTN_EXPORT:
            ExportRulesDialog(hwnd);
            break;

        case ID_BTN_IMPORT:
            ImportRulesDialog(hwnd);
            break;
        }
        break;

    case WM_CLOSE:
        if (!g_forceExit) {
            AddTrayIcon(hwnd);
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        DestroyWindow(hwnd);
        break;

    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER_TREE);
        RemoveTrayIcon();
        RebuildThemeBrushes(false);
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    if (!IsCurrentProcessAdmin()) {
        MessageBoxW(
            nullptr,
            L"This program requires administrator privileges to run.\nPlease run the program as an administrator to ensure proper functionality.",
            L"MiniProcGov",
            MB_ICONERROR | MB_OK
        );
        return 1;
    }

    LockGuard lock(GetLockPath());
    if (!lock.acquired) {
        MessageBoxW(
            nullptr,
            L"Another instance of MiniProcGov is already running.",
            L"MiniProcGov",
            MB_ICONWARNING | MB_OK
        );
        return 1;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"MiniProcGov";
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0, L"MiniProcGov", L"Mini Process Governor",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 684, 398,
        nullptr, nullptr, hInst, nullptr
    );

    ShowWindow(hwnd, nShow);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
