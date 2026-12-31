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

enum {
    ID_EDIT_SEARCH = 100,
    ID_LIST_PROC,
    ID_COMBO_PRIO,
    ID_CHK_ECO,
    ID_CHK_STARTUP,
    ID_BTN_AFFINITY,
    ID_CHK_AUTO_TREE,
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
    ID_CTX_PROC_SAVE = 301,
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

struct ApplyStats {
    int applied = 0;
    int unchanged = 0;
    int denied = 0;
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

HWND hEditSearch, hListProc, hComboPrio, hChkEco, hChkStartup, hBtnAffinity, hChkAutoTree;
HWND hListRules, hEditManualExe, hStatus;
NOTIFYICONDATAW g_nid{};
bool g_trayAdded = false;
bool g_forceExit = false;
bool g_startInTray = false;

DWORD_PTR g_selectedAffinity = 0;
std::vector<std::wstring> g_allExes;
std::vector<std::wstring> g_filteredExes;
std::vector<std::wstring> g_ruleKeys;
std::map<std::wstring, RuleEntry> g_rules;

std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return "";
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string out(needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), (int)ws.size(), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (needed <= 0) return L"";
    std::wstring out(needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), needed);
    return out;
}

std::wstring XmlEscape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        switch (ch) {
        case L'&':  out += L"&amp;"; break;
        case L'<':  out += L"&lt;"; break;
        case L'>':  out += L"&gt;"; break;
        case L'"':  out += L"&quot;"; break;
        case L'\'': out += L"&apos;"; break;
        default:    out += ch; break;
        }
    }
    return out;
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
    if (len == 0 || len >= MAX_PATH) return std::filesystem::current_path() / L"ProcRule.exe";
    return std::filesystem::path(path);
}

std::filesystem::path GetExeDir() {
    return GetExePath().parent_path();
}

std::filesystem::path GetRulesPath() {
    return GetExeDir() / L"rules.txt";
}

std::filesystem::path GetLockPath() {
    return GetExeDir() / L"ProcRule.lock";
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

bool RunHiddenProcessCapture(const std::wstring& cmdLine, DWORD& exitCode, std::string* output = nullptr) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hRead = nullptr, hWrite = nullptr;
    if (output) {
        if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
        SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW | (output ? STARTF_USESTDHANDLES : 0);
    si.wShowWindow = SW_HIDE;
    if (output) {
        si.hStdOutput = hWrite;
        si.hStdError = hWrite;
    }

    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = cmdLine;
    if (!CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, output ? TRUE : FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        if (hRead) CloseHandle(hRead);
        if (hWrite) CloseHandle(hWrite);
        return false;
    }

    if (hWrite) CloseHandle(hWrite);

    if (output) {
        char buf[512];
        DWORD bytesRead = 0;
        while (ReadFile(hRead, buf, sizeof(buf) - 1, &bytesRead, nullptr) && bytesRead > 0) {
            buf[bytesRead] = '\0';
            output->append(buf, bytesRead);
        }
        CloseHandle(hRead);
    }

    WaitForSingleObject(pi.hProcess, 10000);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool IsPidAlive(DWORD pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD exitCode = 0;
    bool alive = GetExitCodeProcess(h, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

bool IsStartupTaskRegistered() {
    DWORD code = 1;
    std::string out;
    if (!RunHiddenProcessCapture(L"schtasks.exe /Query /TN \"ProcRule\" /FO CSV /NH", code, &out)) {
        return false;
    }
    if (code != 0) return false;
    std::string lower = out;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return (char)std::tolower(c);
    });
    if (lower.find("disabled") != std::string::npos) return false;
    return lower.find("procrule") != std::string::npos;
}

bool SetStartupTaskEnabled(bool enable, std::wstring& errMsg) {
    DWORD code = 1;
    if (!enable) {
        if (!RunHiddenProcessCapture(L"schtasks.exe /Delete /TN \"ProcRule\" /F", code) || code != 0) {
            errMsg = L"Failed to remove Task Scheduler startup.";
            return false;
        }
        errMsg = L"Task Scheduler startup removed.";
        return true;
    }

    std::wstring exePathEscaped = XmlEscape(GetExePath().wstring());
    std::filesystem::path xmlPath = std::filesystem::temp_directory_path() / L"ProcRuleTask.xml";

    std::wstring xmlContent =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.4\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo>\r\n"
        L"    <URI>\\ProcRule</URI>\r\n"
        L"  </RegistrationInfo>\r\n"
        L"  <Triggers>\r\n"
        L"    <LogonTrigger>\r\n"
        L"      <Enabled>true</Enabled>\r\n"
        L"    </LogonTrigger>\r\n"
        L"  </Triggers>\r\n"
        L"  <Principals>\r\n"
        L"    <Principal id=\"Author\">\r\n"
        L"      <GroupId>S-1-5-32-544</GroupId>\r\n"
        L"      <RunLevel>HighestAvailable</RunLevel>\r\n"
        L"    </Principal>\r\n"
        L"  </Principals>\r\n"
        L"  <Settings>\r\n"
        L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
        L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
        L"    <StopIfGoingOnBatteries>true</StopIfGoingOnBatteries>\r\n"
        L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n"
        L"    <StartWhenAvailable>true</StartWhenAvailable>\r\n"
        L"    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\r\n"
        L"    <AllowStartOnDemand>true</AllowStartOnDemand>\r\n"
        L"    <Enabled>true</Enabled>\r\n"
        L"    <Hidden>false</Hidden>\r\n"
        L"    <RunOnlyIfIdle>false</RunOnlyIfIdle>\r\n"
        L"    <DisallowStartOnRemoteAppSession>false</DisallowStartOnRemoteAppSession>\r\n"
        L"    <UseUnifiedSchedulingEngine>true</UseUnifiedSchedulingEngine>\r\n"
        L"    <WakeToRun>false</WakeToRun>\r\n"
        L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\r\n"
        L"    <Priority>7</Priority>\r\n"
        L"  </Settings>\r\n"
        L"  <Actions Context=\"Author\">\r\n"
        L"    <Exec>\r\n"
        L"      <Command>" + exePathEscaped + L"</Command>\r\n"
        L"      <Arguments>--tray</Arguments>\r\n"
        L"    </Exec>\r\n"
        L"  </Actions>\r\n"
        L"</Task>\r\n";

    std::ofstream xml(xmlPath, std::ios::binary | std::ios::trunc);
    if (!xml.is_open()) {
        errMsg = L"Failed to create task XML.";
        return false;
    }

    const unsigned char bom[2] = { 0xFF, 0xFE };
    xml.write(reinterpret_cast<const char*>(bom), 2);
    xml.write(reinterpret_cast<const char*>(xmlContent.data()),
              static_cast<std::streamsize>(xmlContent.size() * sizeof(wchar_t)));
    xml.close();

    std::wstring cmd = L"schtasks.exe /Create /TN \"ProcRule\" /XML \"" + xmlPath.wstring() + L"\" /F";
    bool ok = RunHiddenProcessCapture(cmd, code) && (code == 0);

    std::error_code ec;
    std::filesystem::remove(xmlPath, ec);

    if (!ok) {
        errMsg = L"Failed to register Task Scheduler startup.";
        return false;
    }
    errMsg = L"Task Scheduler startup enabled (no time limit, battery-safe).";
    return true;
}

struct LockGuard {
    std::filesystem::path path;
    bool acquired = false;

    explicit LockGuard(const std::filesystem::path& p) : path(p) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            DWORD oldPid = 0;
            std::wifstream in(path);
            if (in.is_open()) in >> oldPid;
            if (IsPidAlive(oldPid)) {
                acquired = false;
                return;
            }
            std::filesystem::remove(path, ec);
        }
        std::wofstream f(path, std::ios::trunc);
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

void ApplyProcessPolicy(DWORD pid, DWORD prio, bool efficiency, DWORD_PTR affinityMask, ApplyStats& stats) {
    HANDLE hProc = OpenProcess(
        PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION,
        FALSE,
        pid
    );
    if (!hProc) {
        ++stats.denied;
        return;
    }

    bool changed = false;
    bool failed = false;

    DWORD targetPrio = efficiency ? IDLE_PRIORITY_CLASS : prio;
    DWORD cur = GetPriorityClass(hProc);
    if (cur != 0 && cur != targetPrio) {
        if (SetPriorityClass(hProc, targetPrio)) changed = true;
        else failed = true;
    }

    if (efficiency) {
        if (SetEfficiencyMode(hProc, true)) changed = true;
        else failed = true;
    } else {
        SetEfficiencyMode(hProc, false);
    }

    if (affinityMask != 0) {
        DWORD_PTR sysMask = GetSystemAffinityMaskSafe();
        DWORD_PTR validMask = affinityMask & sysMask;
        DWORD_PTR curProcMask = 0, curSysMask = 0;
        bool needAff = true;
        if (GetProcessAffinityMask(hProc, &curProcMask, &curSysMask)) {
            if (curProcMask == validMask) needAff = false;
        }
        if (validMask != 0 && needAff) {
            if (SetProcessAffinityMask(hProc, validMask)) changed = true;
            else failed = true;
        }
    }

    CloseHandle(hProc);

    if (changed && !failed) ++stats.applied;
    else if (failed) ++stats.denied;
    else ++stats.unchanged;
}

bool SaveRulesToFile(const std::filesystem::path& filePath) {
    std::ofstream f(filePath, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) return false;
    for (const auto& kv : g_rules) {
        std::wstring line = kv.first + L"=" +
                            std::to_wstring(kv.second.priority) + L"|" +
                            (kv.second.efficiency ? L"1" : L"0") + L"|" +
                            MaskToHex(kv.second.affinity) + L"\n";
        std::string utf8Line = WideToUtf8(line);
        f.write(utf8Line.data(), (std::streamsize)utf8Line.size());
    }
    return true;
}

int LoadRulesFromFile(const std::filesystem::path& filePath, bool merge) {
    std::ifstream f(filePath, std::ios::binary);
    if (!f.is_open()) return -1;

    if (!merge) g_rules.clear();

    int count = 0;
    std::string rawLine;
    while (std::getline(f, rawLine)) {
        std::wstring line = Trim(Utf8ToWide(rawLine));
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

// Rule-gated tree enforcement: only applies if a rule exists in g_rules.
ApplyStats ApplyRuleToExeTree(const std::wstring& exeName) {
    ApplyStats stats{};
    std::wstring target = NormalizeExeName(exeName);
    if (target.empty()) return stats;

    auto itRoot = g_rules.find(target);
    if (itRoot == g_rules.end()) return stats;

    auto procs = CaptureProcessSnapshot();
    std::map<DWORD, std::vector<DWORD>> children;
    std::deque<std::pair<DWORD, RuleEntry>> queue;
    std::set<DWORD> visited;

    for (const auto& p : procs) {
        children[p.parentPid].push_back(p.pid);
        if (p.exe == target) {
            queue.push_back({ p.pid, itRoot->second });
            visited.insert(p.pid);
        }
    }

    while (!queue.empty()) {
        auto [pid, rule] = queue.front();
        queue.pop_front();

        ApplyProcessPolicy(pid, rule.priority, rule.efficiency, rule.affinity, stats);

        auto itChild = children.find(pid);
        if (itChild != children.end()) {
            for (DWORD childPid : itChild->second) {
                if (visited.insert(childPid).second) {
                    RuleEntry nextRule = rule;
                    for (const auto& p : procs) {
                        if (p.pid == childPid) {
                            auto itOwn = g_rules.find(p.exe);
                            if (itOwn != g_rules.end()) nextRule = itOwn->second;
                            break;
                        }
                    }
                    queue.push_back({ childPid, nextRule });
                }
            }
        }
    }
    return stats;
}

ApplyStats EnforceRulesTreeOnce() {
    ApplyStats stats{};
    if (g_rules.empty()) return stats;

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

    for (const auto& kv : assigned) {
        ApplyProcessPolicy(kv.first, kv.second.priority, kv.second.efficiency, kv.second.affinity, stats);
    }
    return stats;
}

std::wstring FormatStats(const std::wstring& prefix, const ApplyStats& s) {
    return prefix + L" (applied: " + std::to_wstring(s.applied) +
           L", ok/same: " + std::to_wstring(s.unchanged) +
           L", denied: " + std::to_wstring(s.denied) + L")";
}

LRESULT CALLBACK AffinityWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<AffinityDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        state = reinterpret_cast<AffinityDlgState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)state);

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

        HWND bAll = CreateWindowW(L"BUTTON", L"All Cores", WS_CHILD | WS_VISIBLE, 14, btnY, 96, 26, hwnd, (HMENU)ID_AFF_BTN_ALL, nullptr, nullptr);
        HWND bOk  = CreateWindowW(L"BUTTON", L"OK",        WS_CHILD | WS_VISIBLE, 184, btnY, 84, 26, hwnd, (HMENU)ID_AFF_BTN_OK, nullptr, nullptr);
        HWND bCan = CreateWindowW(L"BUTTON", L"Cancel",    WS_CHILD | WS_VISIBLE, 276, btnY, 84, 26, hwnd, (HMENU)ID_AFF_BTN_CANCEL, nullptr, nullptr);
        SendMessageW(bAll, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(bOk,  WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(bCan, WM_SETFONT, (WPARAM)hFont, TRUE);
        break;
    }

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
        wc.lpszClassName = L"ProcRuleAffinityDlg";
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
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
        WS_EX_DLGMODALFRAME, L"ProcRuleAffinityDlg", L"CPU Affinity",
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

        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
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
        state->hBtnAff = Make(L"BUTTON", affLabel.c_str(), 0, 174, 75, 150, 24, ID_MOD_BTN_AFF);

        Make(L"BUTTON", L"Save & Apply", 0, 134, 118, 92, 26, ID_MOD_BTN_SAVE);
        Make(L"BUTTON", L"Cancel",       0, 234, 118, 90, 26, ID_MOD_BTN_CANCEL);
        break;
    }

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
        wc.lpszClassName = L"ProcRuleModRuleDlg";
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
        RegisterClassW(&wc);
        registered = true;
    }

    ModifyRuleDlgState state{};
    state.exeName = exeName;
    state.entry = inOutEntry;

    EnableWindow(owner, FALSE);
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"ProcRuleModRuleDlg", L"Modify Rule",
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
    wchar_t fileBuf[MAX_PATH] = L"procrule-rules.txt";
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
            SetStatus(L"Imported " + std::to_wstring(loaded) + L" rule(s) (not applied yet; click Apply All).");
        } else {
            SetStatus(L"Failed to import rules.");
        }
    }
}

void AddTrayIcon(HWND hwnd) {
    if (g_trayAdded) return;
    HINSTANCE hInst = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);
    HICON hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    if (!hIcon) hIcon = LoadIconW(nullptr, IDI_APPLICATION);

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = hIcon;
    wcscpy_s(g_nid.szTip, L"ProcRule");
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
        AppendMenuW(hMenu, MF_STRING, ID_CTX_PROC_SAVE, L"Add Rule");
        AppendMenuW(hMenu, MF_STRING, ID_CTX_PROC_AFF, L"Affinity (For Rule)...");
    } else {
        AppendMenuW(hMenu, MF_STRING, ID_CTX_RULE_MOD, L"Modify Rule...");
        AppendMenuW(hMenu, MF_STRING, ID_CTX_RULE_APPLY, L"Apply Rule Tree Now");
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

bool HasTrayFlag(PWSTR cmdLine) {
    if (!cmdLine || !*cmdLine) return false;
    int argc = 0;
    PWSTR* argv = CommandLineToArgvW(cmdLine, &argc);
    if (!argv) return false;

    bool found = false;
    for (int i = 0; i < argc; ++i) {
        std::wstring arg = ToLower(Trim(argv[i]));
        if (arg == L"--tray" || arg == L"/tray" || arg == L"-tray" || arg == L"--silent") {
            found = true;
            break;
        }
    }
    LocalFree(argv);
    return found;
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
        hListProc = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 12, 38, 308, 194, ID_LIST_PROC);

        Make(L"STATIC", L"Priority:", 0, 12, 240, 50, 18, 0);
        hComboPrio = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 64, 237, 118, 160, ID_COMBO_PRIO);
        for (int i = 0; i < PRIO_COUNT; ++i)
            SendMessageW(hComboPrio, CB_ADDSTRING, 0, (LPARAM)PRIO_LIST[i].label);
        SendMessageW(hComboPrio, CB_SETCURSEL, 2, 0);

        hChkEco = Make(L"BUTTON", L"Efficiency Mode", BS_AUTOCHECKBOX, 190, 239, 130, 20, ID_CHK_ECO);
        hBtnAffinity = Make(L"BUTTON", L"Cores: All", 0, 12, 266, 308, 23, ID_BTN_AFFINITY);

        Make(L"BUTTON", L"Add Rule", 0, 12, 295, 150, 26, ID_BTN_ADD_RULE);
        Make(L"BUTTON", L"Refresh",  0, 170, 295, 150, 26, ID_BTN_REFRESH);

        Make(L"STATIC", L"Rules (.exe tree):", 0, 340, 12, 130, 18, 0);
        hChkAutoTree = Make(L"BUTTON", L"Watch Sub-Procs", BS_AUTOCHECKBOX, 535, 11, 125, 20, ID_CHK_AUTO_TREE);
        SendMessageW(hChkAutoTree, BM_SETCHECK, BST_CHECKED, 0);

        hListRules = Make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 340, 38, 320, 168, ID_LIST_RULES);

        Make(L"STATIC", L"EXE Name:", 0, 340, 215, 65, 18, 0);
        hEditManualExe = Make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 408, 212, 152, 22, ID_EDIT_MANUAL_EXE);
        Make(L"BUTTON", L"Add", 0, 568, 212, 92, 23, ID_BTN_ADD_MANUAL);

        Make(L"BUTTON", L"Apply All", 0, 340, 244, 102, 26, ID_BTN_APPLY_ALL);
        Make(L"BUTTON", L"Modify",    0, 449, 244, 102, 26, ID_BTN_MOD_RULE);
        Make(L"BUTTON", L"Delete",    0, 558, 244, 102, 26, ID_BTN_DEL_RULE);

        Make(L"BUTTON", L"Export", 0, 340, 276, 102, 26, ID_BTN_EXPORT);
        Make(L"BUTTON", L"Import", 0, 449, 276, 102, 26, ID_BTN_IMPORT);
        hChkStartup = Make(L"BUTTON", L"Task Startup", BS_AUTOCHECKBOX, 558, 279, 105, 20, ID_CHK_STARTUP);
        SendMessageW(hChkStartup, BM_SETCHECK, IsStartupTaskRegistered() ? BST_CHECKED : BST_UNCHECKED, 0);

        hStatus = Make(L"STATIC", L"Ready. Rules-only enforcement active.", 0, 12, 332, 648, 20, ID_STATUS);

        LoadRules();
        RefreshRulesUI();
        RefreshProcesses();
        UpdateAffinityButtonText();
        if (!g_rules.empty()) {
            ApplyStats s = EnforceRulesTreeOnce();
            SetStatus(FormatStats(L"Loaded rules", s));
        }
        SetTimer(hwnd, ID_TIMER_TREE, 2500, nullptr);
        break;
    }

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
        if (LOWORD(wp) == ID_LIST_RULES && HIWORD(wp) == LBN_DBLCLK) {
            SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(ID_BTN_MOD_RULE, 0), 0);
            break;
        }

        switch (LOWORD(wp)) {
        case ID_TRAY_OPEN:
            RestoreFromTray(hwnd);
            break;

        case ID_TRAY_ENFORCE: {
            ApplyStats s = EnforceRulesTreeOnce();
            SetStatus(FormatStats(L"Enforced rules", s));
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
                SetStatus(L"Rule affinity draft: " + AffinityToText(g_selectedAffinity));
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

        case ID_BTN_ADD_RULE:
        case ID_CTX_PROC_SAVE: {
            int sel = (int)SendMessageW(hListProc, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_filteredExes.size()) {
                SetStatus(L"Select an .exe to add rule.");
                break;
            }
            std::wstring exe = NormalizeExeName(g_filteredExes[sel]);
            int pIdx = GetSelectedPriorityIndex();
            bool eco = IsEfficiencyChecked();
            g_rules[exe] = RuleEntry{ PRIO_LIST[pIdx].value, eco, g_selectedAffinity };
            SaveRules();
            RefreshRulesUI();
            SetStatus(L"Added rule for " + exe + L" (not applied yet; click Apply All).");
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
            SetWindowTextW(hEditManualExe, L"");
            SetStatus(L"Added rule for " + exe + L" (not applied yet; click Apply All).");
            break;
        }

        case ID_BTN_APPLY_ALL: {
            ApplyStats s = EnforceRulesTreeOnce();
            SetStatus(FormatStats(L"Applied all rules", s));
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
                ApplyStats s = ApplyRuleToExeTree(key);
                SetStatus(FormatStats(L"Updated " + key, s));
            }
            break;
        }

        case ID_CTX_RULE_APPLY: {
            int sel = (int)SendMessageW(hListRules, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_ruleKeys.size()) break;
            const std::wstring& key = g_ruleKeys[sel];
            ApplyStats s = ApplyRuleToExeTree(key);
            SetStatus(FormatStats(L"Applied " + key, s));
            break;
        }

        case ID_BTN_DEL_RULE:
        case ID_CTX_RULE_DEL: {
            int sel = (int)SendMessageW(hListRules, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= (int)g_ruleKeys.size()) break;
            g_rules.erase(g_ruleKeys[sel]);
            SaveRules();
            RefreshRulesUI();
            SetStatus(L"Rule deleted (active processes are not reverted).");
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

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int nShow) {
    g_startInTray = HasTrayFlag(cmdLine);

    if (!IsCurrentProcessAdmin()) {
        if (!g_startInTray) {
            MessageBoxW(
                nullptr,
                L"This program requires administrator privileges to run.\nPlease run the program as an administrator to ensure proper functionality.",
                L"ProcRule",
                MB_ICONERROR | MB_OK
            );
        }
        return 1;
    }

    LockGuard lock(GetLockPath());
    if (!lock.acquired) {
        if (!g_startInTray) {
            MessageBoxW(
                nullptr,
                L"Another instance of ProcRule is already running.",
                L"ProcRule",
                MB_ICONWARNING | MB_OK
            );
        }
        return 1;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"ProcRule";
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0, L"ProcRule", L"ProcRule",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 684, 398,
        nullptr, nullptr, hInst, nullptr
    );

    if (g_startInTray) {
        AddTrayIcon(hwnd);
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nShow);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
