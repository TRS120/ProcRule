#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <string>
#include <vector>
#include <map>
#include <fstream>
#include <algorithm>
#include <cwctype>

#ifdef _MSC_VER
#pragma comment(linker, "/SUBSYSTEM:WINDOWS")
#endif

enum {
    ID_LIST_PROC = 101,
    ID_COMBO_PRIO,
    ID_BTN_SET,
    ID_BTN_REFRESH,
    ID_BTN_ADD_RULE,
    ID_BTN_DEL_RULE,
    ID_LIST_RULES,
    ID_CHK_AUTO,
    ID_STATUS,
    ID_TIMER_AUTO = 1,
    WM_TRAYICON = WM_APP + 1,
    ID_TRAY_OPEN = 201,
    ID_TRAY_ENFORCE,
    ID_TRAY_EXIT
};

struct ProcInfo {
    DWORD pid;
    std::wstring name;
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

HWND hListProc, hComboPrio, hListRules, hChkAuto, hStatus;
NOTIFYICONDATAW g_nid{};
bool g_trayAdded = false;
bool g_forceExit = false;

std::vector<ProcInfo> g_procs;
std::map<std::wstring, DWORD> g_rules;

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t ch) {
        return (wchar_t)std::towlower(ch);
    });
    return s;
}

std::wstring Trim(const std::wstring& s) {
    size_t start = s.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos) return L"";
    size_t end = s.find_last_not_of(L" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::wstring GetRulesPath() {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"rules.txt";
    std::wstring full(path);
    size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"rules.txt";
    return full.substr(0, slash + 1) + L"rules.txt";
}

const wchar_t* PrioToText(DWORD p) {
    for (int i = 0; i < PRIO_COUNT; ++i)
        if (PRIO_LIST[i].value == p) return PRIO_LIST[i].label;
    return L"Unknown";
}

void SetStatus(const std::wstring& msg) {
    if (hStatus) SetWindowTextW(hStatus, msg.c_str());
}

void SaveRules() {
    std::wofstream f(GetRulesPath());
    if (!f.is_open()) return;
    for (const auto& kv : g_rules) {
        f << kv.first << L"=" << kv.second << L"\n";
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
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;

        std::wstring name = ToLower(Trim(line.substr(0, eq)));
        std::wstring valStr = Trim(line.substr(eq + 1));
        if (name.empty() || valStr.empty()) continue;

        try {
            unsigned long raw = std::stoul(valStr);
            DWORD val = static_cast<DWORD>(raw);
            if (PrioToText(val)[0] != L'U' || val == NORMAL_PRIORITY_CLASS) {
                g_rules[name] = val;
            }
        } catch (...) {
            continue;
        }
    }
}

void RefreshRulesUI() {
    SendMessageW(hListRules, LB_RESETCONTENT, 0, 0);
    for (const auto& kv : g_rules) {
        std::wstring item = kv.first + L"  ->  " + PrioToText(kv.value);
        SendMessageW(hListRules, LB_ADDSTRING, 0, (LPARAM)item.c_str());
    }
}

void RefreshProcesses() {
    g_procs.clear();
    SendMessageW(hListProc, LB_RESETCONTENT, 0, 0);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0) continue;
            g_procs.push_back({ pe.th32ProcessID, pe.szExeFile });
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    std::sort(g_procs.begin(), g_procs.end(), [](const ProcInfo& a, const ProcInfo& b) {
        return ToLower(a.name) < ToLower(b.name);
    });

    for (const auto& p : g_procs) {
        std::wstring row = p.name + L"  (PID: " + std::to_wstring(p.pid) + L")";
        SendMessageW(hListProc, LB_ADDSTRING, 0, (LPARAM)row.c_str());
    }
}

bool ApplyPriority(DWORD pid, DWORD prio) {
    HANDLE hProc = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    DWORD cur = GetPriorityClass(hProc);
    bool ok = true;
    if (cur != prio) {
        ok = SetPriorityClass(hProc, prio) != 0;
    }
    CloseHandle(hProc);
    return ok;
}

void EnforceRules() {
    if (g_rules.empty()) return;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            auto it = g_rules.find(ToLower(pe.szExeFile));
            if (it != g_rules.end()) {
                ApplyPriority(pe.th32ProcessID, it->second);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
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
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_ENFORCE, L"Apply Rules Now");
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
    if (pIdx < 0 || pIdx >= PRIO_COUNT) return 2; // Normal
    return pIdx;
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

        Make(L"STATIC", L"Running Processes:", 0, 10, 8, 200, 18, 0);
        hListProc = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 10, 28, 300, 220, ID_LIST_PROC);

        Make(L"STATIC", L"Priority:", 0, 10, 258, 60, 18, 0);
        hComboPrio = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 65, 254, 130, 160, ID_COMBO_PRIO);
        for (int i = 0; i < PRIO_COUNT; ++i)
            SendMessageW(hComboPrio, CB_ADDSTRING, 0, (LPARAM)PRIO_LIST[i].label);
        SendMessageW(hComboPrio, CB_SETCURSEL, 2, 0);

        Make(L"BUTTON", L"Set Now", 0, 205, 253, 105, 24, ID_BTN_SET);
        Make(L"BUTTON", L"Refresh List", 0, 10, 285, 145, 24, ID_BTN_REFRESH);
        Make(L"BUTTON", L"Save Auto-Rule", 0, 165, 285, 145, 24, ID_BTN_ADD_RULE);

        Make(L"STATIC", L"Saved Rules (auto-applied):", 0, 325, 8, 200, 18, 0);
        hListRules = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 325, 28, 235, 220, ID_LIST_RULES);

        hChkAuto = Make(L"BUTTON", L"Auto-Apply (every 3s)", BS_AUTOCHECKBOX, 325, 255, 160, 22, ID_CHK_AUTO);
        SendMessageW(hChkAuto, BM_SETCHECK, BST_CHECKED, 0);
        Make(L"BUTTON", L"Delete Selected Rule", 0, 325, 285, 235, 24, ID_BTN_DEL_RULE);

        hStatus = Make(L"STATIC", L"Ready. Minimize to run in tray.", 0, 10, 318, 550, 20, ID_STATUS);

        LoadRules();
        RefreshRulesUI();
        RefreshProcesses();
        SetTimer(hwnd, ID_TIMER_AUTO, 3000, nullptr);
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

    case WM_TIMER:
        if (wp == ID_TIMER_AUTO && SendMessageW(hChkAuto, BM_GETCHECK, 0, 0) == BST_CHECKED) {
            EnforceRules();
        }
        break;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_TRAY_OPEN:
            RestoreFromTray(hwnd);
            break;

        case ID_TRAY_ENFORCE:
            EnforceRules();
            SetStatus(L"Rules applied from tray.");
            break;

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
            if (sel < 0 || sel >= (int)g_procs.size()) {
                SetStatus(L"Select a process first.");
                break;
            }
            if (ApplyPriority(g_procs[sel].pid, PRIO_LIST[pIdx].value))
                SetStatus(L"Set " + g_procs[sel].name + L" -> " + PRIO_LIST[pIdx].label);
            else
                SetStatus(L"Failed (try running as Administrator).");
            break;
        }

        case ID_BTN_ADD_RULE: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            int pIdx = GetSelectedPriorityIndex();
            if (sel < 0 || sel >= (int)g_procs.size()) {
                SetStatus(L"Select a process to save as a rule.");
                break;
            }
            std::wstring key = ToLower(g_procs[sel].name);
            g_rules[key] = PRIO_LIST[pIdx].value;
            SaveRules();
            RefreshRulesUI();
            ApplyPriority(g_procs[sel].pid, PRIO_LIST[pIdx].value);
            SetStatus(L"Rule saved: " + key + L" -> " + PRIO_LIST[pIdx].label);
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
        KillTimer(hwnd, ID_TIMER_AUTO);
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
        CW_USEDEFAULT, CW_USEDEFAULT, 585, 380,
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
