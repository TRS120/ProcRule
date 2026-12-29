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
    ID_CHK_AUTO_TREE,
    ID_BTN_SET,
    ID_BTN_REFRESH,
    ID_BTN_ADD_RULE,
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
    ID_TRAY_EXIT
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

struct SnapProc {
    DWORD pid = 0;
    DWORD parentPid = 0;
    std::wstring exe;
};

HWND hEditSearch, hListProc, hComboPrio, hChkEco, hChkAutoTree, hListRules, hEditManualExe, hStatus;
NOTIFYICONDATAW g_nid{};
bool g_trayAdded = false;
bool g_forceExit = false;

std::vector<std::wstring> g_allExes;
std::vector<std::wstring> g_filteredExes;
std::map<std::wstring, RuleEntry> g_rules;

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

std::filesystem::path GetExeDir() {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return std::filesystem::current_path();
    return std::filesystem::path(path).parent_path();
}

std::filesystem::path GetRulesPath() {
    return GetExeDir() / L"rules.txt";
}

std::filesystem::path GetLockPath() {
    return GetExeDir() / L"MiniProcGov.lock";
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

void SetStatus(const std::wstring& msg) {
    if (hStatus) SetWindowTextW(hStatus, msg.c_str());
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

bool SaveRulesToFile(const std::filesystem::path& filePath) {
    std::wofstream f(filePath);
    if (!f.is_open()) return false;
    for (const auto& kv : g_rules) {
        f << kv.first << L"=" << kv.second.priority << L"|" << (kv.second.efficiency ? 1 : 0) << L"\n";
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

        size_t pipe = rest.find(L'|');
        std::wstring prioStr = (pipe == std::wstring::npos) ? rest : rest.substr(0, pipe);
        std::wstring ecoStr  = (pipe == std::wstring::npos) ? L"0"  : rest.substr(pipe + 1);

        try {
            DWORD prio = static_cast<DWORD>(std::stoul(Trim(prioStr)));
            bool eco = (Trim(ecoStr) == L"1");
            g_rules[exeName] = RuleEntry{ prio, eco };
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
    SendMessageW(hListRules, LB_RESETCONTENT, 0, 0);
    for (const auto& kv : g_rules) {
        std::wstring item = kv.first + L"  ->  " + PrioToText(kv.second.priority);
        if (kv.second.efficiency) item += L"  [Efficiency]";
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

int ApplyPolicyToExeTree(const std::wstring& exeName, DWORD prio, bool efficiency) {
    std::wstring target = NormalizeExeName(exeName);
    if (target.empty()) return 0;

    auto procs = CaptureProcessSnapshot();
    std::map<DWORD, std::vector<DWORD>> children;
    std::deque<std::pair<DWORD, RuleEntry>> queue;
    std::set<DWORD> visited;

    RuleEntry rootRule{ prio, efficiency };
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

        if (ApplyProcessPolicy(pid, rule.priority, rule.efficiency)) {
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
        if (ApplyProcessPolicy(kv.first, kv.second.priority, kv.second.efficiency)) {
            ++applied;
        }
    }
    return applied;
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
        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        auto Make = [&](LPCWSTR cls, LPCWSTR txt, DWORD style, int x, int y, int w, int h, int id) {
            HWND c = CreateWindowW(cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd, (HMENU)(INT_PTR)id, nullptr, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)hFont, TRUE);
            return c;
        };

        Make(L"STATIC", L"Search .exe:", 0, 12, 12, 75, 18, 0);
        hEditSearch = Make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 90, 9, 230, 22, ID_EDIT_SEARCH);
        hListProc = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 12, 38, 308, 200, ID_LIST_PROC);

        Make(L"STATIC", L"Priority:", 0, 12, 248, 52, 18, 0);
        hComboPrio = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 66, 245, 120, 160, ID_COMBO_PRIO);
        for (int i = 0; i < PRIO_COUNT; ++i)
            SendMessageW(hComboPrio, CB_ADDSTRING, 0, (LPARAM)PRIO_LIST[i].label);
        SendMessageW(hComboPrio, CB_SETCURSEL, 2, 0);

        hChkEco = Make(L"BUTTON", L"Efficiency Mode", BS_AUTOCHECKBOX, 198, 247, 122, 20, ID_CHK_ECO);

        Make(L"BUTTON", L"Set Tree", 0, 12, 276, 98, 26, ID_BTN_SET);
        Make(L"BUTTON", L"Save Rule", 0, 117, 276, 98, 26, ID_BTN_ADD_RULE);
        Make(L"BUTTON", L"Refresh", 0, 222, 276, 98, 26, ID_BTN_REFRESH);

        Make(L"STATIC", L"Rules (.exe tree):", 0, 340, 12, 145, 18, 0);
        hChkAutoTree = Make(L"BUTTON", L"Watch Sub-Procs", BS_AUTOCHECKBOX, 535, 11, 125, 20, ID_CHK_AUTO_TREE);
        SendMessageW(hChkAutoTree, BM_SETCHECK, BST_CHECKED, 0);

        hListRules = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 340, 38, 320, 168, ID_LIST_RULES);

        Make(L"STATIC", L"EXE Name:", 0, 340, 215, 65, 18, 0);
        hEditManualExe = Make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 408, 212, 152, 22, ID_EDIT_MANUAL_EXE);
        Make(L"BUTTON", L"Add", 0, 568, 212, 92, 23, ID_BTN_ADD_MANUAL);

        Make(L"BUTTON", L"Apply All Trees", 0, 340, 244, 102, 26, ID_BTN_APPLY_ALL);
        Make(L"BUTTON", L"Delete", 0, 449, 244, 102, 26, ID_BTN_DEL_RULE);
        Make(L"BUTTON", L"Export", 0, 340, 276, 155, 26, ID_BTN_EXPORT);
        Make(L"BUTTON", L"Import", 0, 505, 276, 155, 26, ID_BTN_IMPORT);

        hStatus = Make(L"STATIC", L"Ready. Admin + lock guard active.", 0, 12, 316, 648, 20, ID_STATUS);

        LoadRules();
        RefreshRulesUI();
        RefreshProcesses();
        if (!g_rules.empty()) {
            int n = EnforceRulesTreeOnce();
            SetStatus(L"Loaded rules & applied to " + std::to_wstring(n) + L" tree process(es).");
        }
        SetTimer(hwnd, ID_TIMER_TREE, 1500, nullptr);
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

        case ID_BTN_REFRESH:
            RefreshProcesses();
            SetStatus(L"Refreshed.");
            break;

        case ID_BTN_SET: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_filteredExes.size()) {
                SetStatus(L"Select an .exe first.");
                break;
            }
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            int n = ApplyPolicyToExeTree(g_filteredExes[sel], PRIO_LIST[pIdx].value, eco);
            SetStatus(L"Applied to " + std::to_wstring(n) + L" tree process(es) of " + g_filteredExes[sel]);
            break;
        }

        case ID_BTN_ADD_RULE: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_filteredExes.size()) {
                SetStatus(L"Select an .exe to save.");
                break;
            }
            std::wstring exe = NormalizeExeName(g_filteredExes[sel]);
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            g_rules[exe] = RuleEntry{ PRIO_LIST[pIdx].value, eco };
            SaveRules();
            RefreshRulesUI();
            int n = ApplyPolicyToExeTree(exe, PRIO_LIST[pIdx].value, eco);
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
            g_rules[exe] = RuleEntry{ PRIO_LIST[pIdx].value, eco };
            SaveRules();
            RefreshRulesUI();
            int n = ApplyPolicyToExeTree(exe, PRIO_LIST[pIdx].value, eco);
            SetWindowTextW(hEditManualExe, L"");
            SetStatus(L"Added " + exe + L" (applied to " + std::to_wstring(n) + L" tree process(es)).");
            break;
        }

        case ID_BTN_APPLY_ALL: {
            int n = EnforceRulesTreeOnce();
            SetStatus(L"Applied all rules to " + std::to_wstring(n) + L" tree process(es).");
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
        CW_USEDEFAULT, CW_USEDEFAULT, 684, 382,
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
