#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <string>
#include <vector>
#include <map>
#include <fstream>
#include <algorithm>
#include <cwctype>
#include <filesystem>

#ifdef _MSC_VER
#pragma comment(linker, "/SUBSYSTEM:WINDOWS")
#endif

enum {
    ID_EDIT_SEARCH = 100,
    ID_LIST_PROC,
    ID_COMBO_PRIO,
    ID_CHK_ECO,
    ID_BTN_SET,
    ID_BTN_REFRESH,
    ID_BTN_ADD_RULE,
    ID_BTN_DEL_RULE,
    ID_BTN_APPLY_ALL,
    ID_LIST_RULES,
    ID_EDIT_MANUAL_EXE,
    ID_BTN_ADD_MANUAL,
    ID_STATUS,
    WM_TRAYICON = WM_APP + 1,
    ID_TRAY_OPEN = 201,
    ID_TRAY_ENFORCE,
    ID_TRAY_EXIT
};

struct ProcInfo {
    DWORD pid;
    std::wstring name;
    std::wstring fullPath;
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
};

HWND hEditSearch, hListProc, hComboPrio, hChkEco, hListRules, hEditManualExe, hStatus;
NOTIFYICONDATAW g_nid{};
bool g_trayAdded = false;
bool g_forceExit = false;

std::vector<ProcInfo> g_allProcs;
std::vector<ProcInfo> g_filteredProcs;
std::map<std::wstring, RuleEntry> g_rules; // key: lowercase full exe path or manual exe name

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

std::filesystem::path GetRulesPath() {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return std::filesystem::path(L"rules.txt");
    return std::filesystem::path(path).parent_path() / L"rules.txt";
}

const wchar_t* PrioToText(DWORD p) {
    for (int i = 0; i < PRIO_COUNT; ++i)
        if (PRIO_LIST[i].value == p) return PRIO_LIST[i].label;
    return L"Unknown";
}

void SetStatus(const std::wstring& msg) {
    if (hStatus) SetWindowTextW(hStatus, msg.c_str());
}

std::wstring QueryFullExePath(DWORD pid) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return L"";

    wchar_t buf[MAX_PATH * 2]{};
    DWORD size = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    std::wstring result;
    if (QueryFullProcessImageNameW(hProc, 0, buf, &size)) {
        result.assign(buf, size);
    }
    CloseHandle(hProc);
    return result;
}

bool SetEfficiencyMode(HANDLE hProc, bool enable) {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = enable ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    return SetProcessInformation(hProc, ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
}

bool ApplyProcessPolicy(DWORD pid, DWORD prio, bool efficiency) {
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

    CloseHandle(hProc);
    return ok;
}

void SaveRules() {
    std::wofstream f(GetRulesPath());
    if (!f.is_open()) return;
    for (const auto& kv : g_rules) {
        f << kv.first << L"=" << kv.second.priority << L"|" << (kv.second.efficiency ? 1 : 0) << L"\n";
    }
}

void LoadRules() {
    g_rules.clear();
    std::wifstream f(GetRulesPath());
    if (!f.is_open()) return;

    std::wstring line;
    while (std::getline(f, line)) {
        line = Trim(line);
        if (line.empty()) continue;

        size_t eq = line.rfind(L'=');
        if (eq == std::wstring::npos) continue;

        std::wstring pathKey = ToLower(Trim(line.substr(0, eq)));
        std::wstring rest = Trim(line.substr(eq + 1));
        if (pathKey.empty() || rest.empty()) continue;

        size_t pipe = rest.find(L'|');
        std::wstring prioStr = (pipe == std::wstring::npos) ? rest : rest.substr(0, pipe);
        std::wstring ecoStr  = (pipe == std::wstring::npos) ? L"0"  : rest.substr(pipe + 1);

        try {
            DWORD prio = static_cast<DWORD>(std::stoul(Trim(prioStr)));
            bool eco = (Trim(ecoStr) == L"1");
            RuleEntry entry{ prio, eco };
            g_rules[pathKey] = entry;
        } catch (...) {
            continue;
        }
    }
}

void RefreshRulesUI() {
    SendMessageW(hListRules, LB_RESETCONTENT, 0, 0);
    for (const auto& kv : g_rules) {
        std::wstring item = kv.first + L"  ->  " + PrioToText(kv.second.priority);
        if (kv.second.efficiency) item += L" [Efficiency Mode]";
        SendMessageW(hListRules, LB_ADDSTRING, 0, (LPARAM)item.c_str());
    }
}

void ApplySearchFilter() {
    wchar_t qBuf[MAX_PATH]{};
    GetWindowTextW(hEditSearch, qBuf, MAX_PATH);
    std::wstring query = ToLower(Trim(qBuf));

    g_filteredProcs.clear();
    SendMessageW(hListProc, LB_RESETCONTENT, 0, 0);

    for (const auto& p : g_allProcs) {
        std::wstring hayName = ToLower(p.name);
        std::wstring hayPath = ToLower(p.fullPath);
        if (query.empty() || hayName.find(query) != std::wstring::npos || hayPath.find(query) != std::wstring::npos) {
            g_filteredProcs.push_back(p);
            std::wstring display = p.fullPath.empty() ? p.name : p.fullPath;
            display += L"  (PID: " + std::to_wstring(p.pid) + L")";
            SendMessageW(hListProc, LB_ADDSTRING, 0, (LPARAM)display.c_str());
        }
    }
}

void RefreshProcesses() {
    g_allProcs.clear();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0) continue;
            std::wstring full = QueryFullExePath(pe.th32ProcessID);
            if (full.empty()) full = pe.szExeFile;
            g_allProcs.push_back({ pe.th32ProcessID, pe.szExeFile, full });
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    std::sort(g_allProcs.begin(), g_allProcs.end(), [](const ProcInfo& a, const ProcInfo& b) {
        return ToLower(a.fullPath) < ToLower(b.fullPath);
    });

    ApplySearchFilter();
}

int EnforceRulesOnce() {
    if (g_rules.empty()) return 0;
    RefreshProcesses();

    int applied = 0;
    for (const auto& p : g_allProcs) {
        std::wstring fullKey = ToLower(p.fullPath);
        std::wstring nameKey = ToLower(p.name);

        auto it = g_rules.find(fullKey);
        if (it == g_rules.end()) {
            it = g_rules.find(nameKey);
        }
        if (it != g_rules.end()) {
            if (ApplyProcessPolicy(p.pid, it->second.priority, it->second.efficiency)) {
                ++applied;
            }
        }
    }
    return applied;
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

int GetSelectedPriorityIndex() {
    int pIdx = (int)SendMessageW(hComboPrio, CB_GETCURSEL, 0, 0);
    if (pIdx < 0 || pIdx >= PRIO_COUNT) return 2;
    return pIdx;
}

bool IsEfficiencyChecked() {
    return SendMessageW(hChkEco, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        auto Make = [&](LPCWSTR cls, LPCWSTR txt, DWORD style, int x, int y, int w, int h, int id) {
            HWND c = CreateWindowW(cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd, (HMENU)(INT_PTR)id, nullptr, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)hFont, TRUE);
            return c;
        };

        Make(L"STATIC", L"Search (.exe / path):", 0, 10, 8, 130, 18, 0);
        hEditSearch = Make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 140, 5, 250, 22, ID_EDIT_SEARCH);

        hListProc = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 10, 34, 380, 220, ID_LIST_PROC);

        Make(L"STATIC", L"Priority:", 0, 10, 264, 55, 18, 0);
        hComboPrio = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 65, 260, 125, 160, ID_COMBO_PRIO);
        for (int i = 0; i < PRIO_COUNT; ++i)
            SendMessageW(hComboPrio, CB_ADDSTRING, 0, (LPARAM)PRIO_LIST[i].label);
        SendMessageW(hComboPrio, CB_SETCURSEL, 2, 0);

        hChkEco = Make(L"BUTTON", L"Efficiency Mode", BS_AUTOCHECKBOX, 200, 262, 130, 22, ID_CHK_ECO);
        Make(L"BUTTON", L"Force Set Now", 0, 10, 292, 120, 25, ID_BTN_SET);
        Make(L"BUTTON", L"Save Rule & Apply", 0, 138, 292, 132, 25, ID_BTN_ADD_RULE);
        Make(L"BUTTON", L"Refresh List", 0, 278, 292, 112, 25, ID_BTN_REFRESH);

        Make(L"STATIC", L"Saved Rules (full path or .exe):", 0, 405, 8, 240, 18, 0);
        hListRules = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 405, 34, 310, 182, ID_LIST_RULES);

        Make(L"STATIC", L"Manual .exe / path:", 0, 405, 224, 110, 18, 0);
        hEditManualExe = Make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 515, 221, 200, 22, ID_EDIT_MANUAL_EXE);

        Make(L"BUTTON", L"Add Manual Rule", 0, 405, 252, 145, 25, ID_BTN_ADD_MANUAL);
        Make(L"BUTTON", L"Force Apply All Rules", 0, 560, 252, 155, 25, ID_BTN_APPLY_ALL);
        Make(L"BUTTON", L"Delete Rule", 0, 405, 284, 310, 25, ID_BTN_DEL_RULE);

        hStatus = Make(L"STATIC", L"Ready. Full-path + manual .exe matching.", 0, 10, 326, 705, 20, ID_STATUS);

        LoadRules();
        RefreshRulesUI();
        RefreshProcesses();
        if (!g_rules.empty()) {
            int n = EnforceRulesOnce();
            SetStatus(L"Loaded rules & applied to " + std::to_wstring(n) + L" process(es).");
        }
        break;
    }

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
            int n = EnforceRulesOnce();
            SetStatus(L"Force applied rules to " + std::to_wstring(n) + L" process(es).");
            break;
        }

        case ID_TRAY_EXIT:
            g_forceExit = true;
            DestroyWindow(hwnd);
            break;

        case ID_BTN_REFRESH:
            RefreshProcesses();
            SetStatus(L"Process list refreshed.");
            break;

        case ID_BTN_SET: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            if (sel < 0 || sel >= (int)g_filteredProcs.size()) {
                SetStatus(L"Select a process first.");
                break;
            }
            const auto& proc = g_filteredProcs[sel];
            if (ApplyProcessPolicy(proc.pid, PRIO_LIST[pIdx].value, eco)) {
                std::wstring msg = L"Applied " + proc.fullPath + L" -> " + PRIO_LIST[pIdx].label;
                if (eco) msg += L" + Efficiency";
                SetStatus(msg);
            } else {
                SetStatus(L"Failed (try running as Administrator).");
            }
            break;
        }

        case ID_BTN_ADD_RULE: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            if (sel < 0 || sel >= (int)g_filteredProcs.size()) {
                SetStatus(L"Select a process to save as a rule.");
                break;
            }
            const auto& proc = g_filteredProcs[sel];
            std::wstring key = ToLower(proc.fullPath);
            g_rules[key] = RuleEntry{ PRIO_LIST[pIdx].value, eco };
            SaveRules();
            RefreshRulesUI();
            int n = EnforceRulesOnce();
            SetStatus(L"Saved & forced on " + std::to_wstring(n) + L" matching process(es).");
            break;
        }

        case ID_BTN_ADD_MANUAL: {
            wchar_t buf[MAX_PATH * 2]{};
            GetWindowTextW(hEditManualExe, buf, (int)(sizeof(buf) / sizeof(buf[0])));
            std::wstring key = ToLower(Trim(buf));
            if (key.empty()) {
                SetStatus(L"Enter an .exe name or full path first.");
                break;
            }
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            g_rules[key] = RuleEntry{ PRIO_LIST[pIdx].value, eco };
            SaveRules();
            RefreshRulesUI();
            int n = EnforceRulesOnce();
            SetWindowTextW(hEditManualExe, L"");
            SetStatus(L"Manual rule saved & applied to " + std::to_wstring(n) + L" process(es).");
            break;
        }

        case ID_BTN_APPLY_ALL: {
            int n = EnforceRulesOnce();
            SetStatus(L"Force applied all rules to " + std::to_wstring(n) + L" process(es).");
            break;
        }

        case ID_BTN_DEL_RULE: {
            int sel = (int)SendMessageW(hListRules, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_rules.size()) break;
            auto it = g_rules.begin();
            std::advance(it, sel);
            g_rules.erase(it);
            SaveRules();
            RefreshRulesUI();
            SetStatus(L"Rule deleted.");
            break;
        }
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
        RemoveTrayIcon();
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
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
        CW_USEDEFAULT, CW_USEDEFAULT, 740, 390,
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
