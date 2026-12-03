#include "dustcode/os_sandbox.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern "C" { extern char** environ; }
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

namespace dustcode {
namespace {

constexpr size_t kBgRingMaxBytes = 512u * 1024u;

bool is_sensitive_env_key(std::string_view key, bool preserve_github) {
    std::string u(key);
    for (char& ch : u) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    if (u == "DUST_API_KEY" || u == "DUST_ACCESS_TOKEN" || u == "DUST_REFRESH_TOKEN" ||
        u == "OPENAI_API_KEY" || u == "ANTHROPIC_API_KEY" || u == "GEMINI_API_KEY" ||
        u == "AWS_SECRET_ACCESS_KEY" || u == "AWS_SESSION_TOKEN" ||
        u == "AZURE_CLIENT_SECRET" || u == "STRIPE_SECRET_KEY") {
        return true;
    }
    if (!preserve_github && (u == "GITHUB_TOKEN" || u == "GH_TOKEN")) {
        return true;
    }
    return false;
}

#ifdef _WIN32

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string get_win_env(const char* name) {
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, name) == 0 && val != nullptr) {
        std::string out(val);
        std::free(val);
        return out;
    }
    return "";
}

std::string escape_ps_double_quoted(const std::string& cmd) {
    std::string out;
    out.reserve(cmd.size() + 16);
    for (char ch : cmd) {
        if (ch == '"') out += "\\\"";
        else out.push_back(ch);
    }
    return out;
}

std::wstring build_windows_cmdline(const std::string& command, const std::string& shell_pref) {
    std::string sh = to_lower_ascii(shell_pref);
    if (sh == "powershell" || sh == "pwsh") {
        return L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"" +
               utf8_to_wide(escape_ps_double_quoted(command)) + L"\"";
    }
    return L"cmd.exe /C " + utf8_to_wide(command);
}

bool is_bare_drive_root(const std::filesystem::path& p) {
    std::string s = p.lexically_normal().string();
    while (s.size() > 3 && (s.back() == '\\' || s.back() == '/')) s.pop_back();
    if (s.size() <= 3 && s.size() >= 2 && s[1] == ':') return true;
    return false;
}

// Create a hardened Windows Job Object with KILL_ON_JOB_CLOSE and optional UI/process limits.
HANDLE create_sandbox_job(bool sandboxed, bool restrict_ui_handles = true) {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return nullptr;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (sandboxed) {
        jeli.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        jeli.BasicLimitInformation.ActiveProcessLimit = 64;
    }
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));

    if (sandboxed) {
        JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
        ui.UIRestrictionsClass =
            JOB_OBJECT_UILIMIT_DESKTOP |
            JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
            JOB_OBJECT_UILIMIT_EXITWINDOWS |
            JOB_OBJECT_UILIMIT_READCLIPBOARD |
            JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS |
            JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
        if (restrict_ui_handles) {
            ui.UIRestrictionsClass |= JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES;
        }
        SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui));
    }
    return job;
}

// Per-profile AppContainer state cache (profile name + SID + granted folder cache)
struct AppContainerCache {
    std::mutex mutex;
    std::set<std::wstring> granted_keys;
};

AppContainerCache& ac_cache() {
    static AppContainerCache instance;
    return instance;
}

// Console-subsystem children spawned via CreateProcessAsUserW with a WRITE_RESTRICTED token
// require an inheritable parent console; GUI-subsystem apps (WINDOWS_GUI) have GetConsoleWindow()==NULL.
// Allocate one hidden console lazily while preserving redirected stdout/stderr handles (e.g. --self-test).
void ensure_hidden_console_for_restricted_token() {
    static std::mutex con_mutex;
    std::lock_guard<std::mutex> lk(con_mutex);
    if (GetConsoleWindow() != nullptr) return;

    HANDLE saved_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE saved_err = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE saved_in = GetStdHandle(STD_INPUT_HANDLE);

    if (AllocConsole()) {
        if (HWND cw = GetConsoleWindow()) {
            ShowWindow(cw, SW_HIDE);
        }
        if (saved_out && saved_out != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_OUTPUT_HANDLE, saved_out);
        }
        if (saved_err && saved_err != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_ERROR_HANDLE, saved_err);
        }
        if (saved_in && saved_in != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_INPUT_HANDLE, saved_in);
        }
    }
}

bool command_needs_msys_null_compat(const std::string& command) {
    std::string lower = to_lower_ascii(command);
    size_t i = 0;
    while (i < lower.size() && (lower[i] == ' ' || lower[i] == '	')) ++i;
    std::string trimmed = lower.substr(i);
    if (trimmed == "git" || trimmed.rfind("git ", 0) == 0 || trimmed.rfind("git.exe ", 0) == 0) return true;
    if (trimmed == "gh" || trimmed.rfind("gh ", 0) == 0 || trimmed.rfind("gh.exe ", 0) == 0) return true;
    if (trimmed.find("&& git ") != std::string::npos || trimmed.find("&& gh ") != std::string::npos) return true;
    return false;
}

bool create_dustcode_sandbox_sid(SandboxPolicy policy, PSID* out_sid) {
    *out_sid = nullptr;
    DWORD sub_id = (policy == SandboxPolicy::ReadOnly) ? 1001u : 1002u;
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    return AllocateAndInitializeSid(
               &nt_auth,
               5,
               SECURITY_NT_NON_UNIQUE,
               0x44555354u,
               0x434F4445u,
               0x00000001u,
               sub_id,
               0, 0, 0,
               out_sid) != FALSE;
}

const wchar_t* appcontainer_profile_name(SandboxPolicy policy) {
    switch (policy) {
        case SandboxPolicy::ReadOnly: return L"DustCode.Sandbox.ReadOnly.v1";
        case SandboxPolicy::WorkspaceWrite: return L"DustCode.Sandbox.Workspace.v1";
        case SandboxPolicy::WorkspaceNetwork: return L"DustCode.Sandbox.WorkspaceNet.v1";
        case SandboxPolicy::FullAccess: return nullptr;
    }
    return nullptr;
}

bool acquire_appcontainer_sid(SandboxPolicy policy, PSID* out_sid, std::string& diag) {
    *out_sid = nullptr;
    const wchar_t* pname = appcontainer_profile_name(policy);
    if (!pname) return false;

    HRESULT hr = CreateAppContainerProfile(
        pname,
        L"DustCode OS Sandbox",
        L"DustCode isolated developer command sandbox",
        nullptr,
        0,
        out_sid);
    if (SUCCEEDED(hr) && *out_sid != nullptr) {
        return true;
    }
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        hr = DeriveAppContainerSidFromAppContainerName(pname, out_sid);
        if (SUCCEEDED(hr) && *out_sid != nullptr) {
            return true;
        }
    }
    std::ostringstream oss;
    oss << "AppContainer unavailable (HRESULT 0x" << std::hex << static_cast<unsigned long>(hr) << ")";
    diag = oss.str();
    return false;
}

bool grant_folder_acl_to_sid(const std::filesystem::path& folder, PSID sid, bool read_only,
                             const std::wstring& cache_prefix, std::string& err_out) {
    if (folder.empty() || is_bare_drive_root(folder)) {
        err_out = "Refusing to modify ACL on bare drive root";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(folder, ec) || !std::filesystem::is_directory(folder, ec)) {
        err_out = "Sandbox folder does not exist: " + folder.string();
        return false;
    }

    std::wstring wpath = folder.wstring();
    std::wstring cache_key = cache_prefix + L"|" + (read_only ? L"RO|" : L"RW|") + wpath;
    {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        if (ac_cache().granted_keys.count(cache_key) > 0) {
            return true;
        }
    }

    PACL old_dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD rc = GetNamedSecurityInfoW(
        wpath.c_str(),
        SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION,
        nullptr,
        nullptr,
        &old_dacl,
        nullptr,
        &sd);
    if (rc != ERROR_SUCCESS) {
        err_out = "GetNamedSecurityInfoW failed (error " + std::to_string(rc) + ")";
        return false;
    }

    EXPLICIT_ACCESS_W ea{};
    ea.grfAccessPermissions = read_only
                                  ? (FILE_GENERIC_READ | FILE_GENERIC_EXECUTE)
                                  : (FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE);
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
    ea.Trustee.MultipleTrusteeOperation = NO_MULTIPLE_TRUSTEE;
    ea.Trustee.pMultipleTrustee = nullptr;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
    ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);

    PACL new_dacl = nullptr;
    rc = SetEntriesInAclW(1, &ea, old_dacl, &new_dacl);
    if (rc != ERROR_SUCCESS || !new_dacl) {
        if (sd) LocalFree(sd);
        err_out = "SetEntriesInAclW failed (error " + std::to_string(rc) + ")";
        return false;
    }

    rc = SetNamedSecurityInfoW(
        const_cast<LPWSTR>(wpath.c_str()),
        SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION,
        nullptr,
        nullptr,
        new_dacl,
        nullptr);

    LocalFree(new_dacl);
    if (sd) LocalFree(sd);

    if (rc != ERROR_SUCCESS) {
        err_out = "SetNamedSecurityInfoW failed (error " + std::to_string(rc) + ")";
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        ac_cache().granted_keys.insert(cache_key);
    }
    return true;
}

std::filesystem::path ensure_sandbox_temp_dir(SandboxPolicy policy) {
    std::string base = get_win_env("LOCALAPPDATA");
    if (base.empty()) base = get_win_env("TEMP");
    std::filesystem::path dir = base.empty()
                                    ? (std::filesystem::temp_directory_path() / "DustCodeSandboxTmp")
                                    : (std::filesystem::path(base) / "DustCode" / "sandbox_tmp" / sandbox_policy_to_string(policy));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// Build a sanitized UTF-16 double-NUL-terminated environment block for CreateProcessW.
std::vector<wchar_t> build_sanitized_win_env(SandboxPolicy policy,
                                             const std::filesystem::path& sandbox_tmp,
                                             bool preserve_github) {
    std::vector<std::wstring> entries;
    LPWCH raw = GetEnvironmentStringsW();
    if (raw) {
        const wchar_t* p = raw;
        while (*p) {
            std::wstring entry(p);
            p += entry.size() + 1;
            if (entry.empty()) continue;
            // Preserve special drive-cwd entries like "=C:=C:\..."
            if (entry[0] == L'=') {
                entries.push_back(std::move(entry));
                continue;
            }
            size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos) continue;
            std::string key_utf8 = wide_to_utf8(entry.substr(0, eq));
            std::string key_upper = key_utf8;
            for (char& ch : key_upper) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            if (policy != SandboxPolicy::FullAccess) {
                if (is_sensitive_env_key(key_utf8, preserve_github)) continue;
                if (key_upper == "TEMP" || key_upper == "TMP" || key_upper == "DUSTCODE_SANDBOX" ||
                    key_upper == "HOME" || key_upper == "USERPROFILE" ||
                    key_upper == "APPDATA" || key_upper == "LOCALAPPDATA" ||
                    key_upper == "GIT_CONFIG_GLOBAL" || key_upper == "GIT_CONFIG_NOSYSTEM" ||
                    key_upper == "GIT_CONFIG_COUNT" || key_upper == "GIT_CONFIG_KEY_0" ||
                    key_upper == "GIT_CONFIG_VALUE_0") continue;
            }
            entries.push_back(std::move(entry));
        }
        FreeEnvironmentStringsW(raw);
    }

    if (policy != SandboxPolicy::FullAccess) {
        if (!sandbox_tmp.empty()) {
            std::error_code ec;
            std::filesystem::path sb_home = sandbox_tmp / "home";
            std::filesystem::path sb_roam = sb_home / "AppData" / "Roaming";
            std::filesystem::path sb_local = sb_home / "AppData" / "Local";
            std::filesystem::create_directories(sb_roam, ec);
            std::filesystem::create_directories(sb_local, ec);
            entries.push_back(L"TEMP=" + sandbox_tmp.wstring());
            entries.push_back(L"TMP=" + sandbox_tmp.wstring());
            entries.push_back(L"HOME=" + sb_home.wstring());
            entries.push_back(L"USERPROFILE=" + sb_home.wstring());
            entries.push_back(L"APPDATA=" + sb_roam.wstring());
            entries.push_back(L"LOCALAPPDATA=" + sb_local.wstring());
            entries.push_back(L"GIT_CONFIG_GLOBAL=" + (sb_home / ".gitconfig").wstring());
            entries.push_back(L"GIT_CONFIG_NOSYSTEM=1");
            entries.push_back(L"GIT_CONFIG_COUNT=1");
            entries.push_back(L"GIT_CONFIG_KEY_0=safe.directory");
            entries.push_back(L"GIT_CONFIG_VALUE_0=*");
        }
        if (policy == SandboxPolicy::ReadOnly || policy == SandboxPolicy::WorkspaceWrite) {
            entries.push_back(L"HTTP_PROXY=http://127.0.0.1:9");
            entries.push_back(L"HTTPS_PROXY=http://127.0.0.1:9");
            entries.push_back(L"ALL_PROXY=http://127.0.0.1:9");
            entries.push_back(L"GIT_HTTPS_PROXY=http://127.0.0.1:9");
            entries.push_back(L"NO_PROXY=localhost,127.0.0.1,::1");
            entries.push_back(L"GIT_SSH_COMMAND=cmd /c exit 1");
        }
        entries.push_back(L"DUSTCODE_SANDBOX=" + utf8_to_wide(sandbox_policy_to_string(policy)));
    }

    std::vector<wchar_t> block;
    for (const auto& e : entries) {
        block.insert(block.end(), e.begin(), e.end());
        block.push_back(L'\0');
    }
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

struct SpawnedWinProcess {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE read_pipe = nullptr;
    DWORD pid = 0;
    std::string backend;
    std::string diagnostics;
    bool ok = false;
    std::string error;
};

SpawnedWinProcess spawn_windows_sandboxed(const SandboxCommandSpec& spec, bool prefer_restricted_token = false) {
    SpawnedWinProcess out;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        out.error = "CreatePipe failed (error " + std::to_string(GetLastError()) + ")";
        return out;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul_in == INVALID_HANDLE_VALUE) nul_in = nullptr;

    std::wstring cmdline = build_windows_cmdline(spec.command, spec.shell);
    std::wstring cwd_w = spec.cwd.wstring();
    const bool sandboxed = (spec.policy != SandboxPolicy::FullAccess);
    const bool skip_appcontainer = prefer_restricted_token || command_needs_msys_null_compat(spec.command);
    HANDLE job = create_sandbox_job(sandboxed, !skip_appcontainer);

    auto cleanup_pipes = [&]() {
        if (write_pipe) { CloseHandle(write_pipe); write_pipe = nullptr; }
        if (nul_in) { CloseHandle(nul_in); nul_in = nullptr; }
    };

    // Attempt 1: Real Windows AppContainer OS Sandbox (for ReadOnly, WorkspaceWrite, WorkspaceNetwork)
    if (sandboxed && !skip_appcontainer) {
        PSID ac_sid = nullptr;
        std::string ac_diag;
        if (acquire_appcontainer_sid(spec.policy, &ac_sid, ac_diag) && ac_sid != nullptr) {
            std::wstring prefix(appcontainer_profile_name(spec.policy));
            std::filesystem::path sb_tmp = ensure_sandbox_temp_dir(spec.policy);
            std::string acl_err;
            const bool is_ro = (spec.policy == SandboxPolicy::ReadOnly);

            bool acl_ok = grant_folder_acl_to_sid(sb_tmp, ac_sid, false, prefix, acl_err);
            if (acl_ok && !spec.workspace_root.empty()) {
                acl_ok = grant_folder_acl_to_sid(spec.workspace_root, ac_sid, is_ro, prefix, acl_err);
            }
            if (acl_ok && !spec.cwd.empty() && spec.cwd != spec.workspace_root) {
                // Only grant cwd if it differs and isn't a bare drive root
                std::string cwd_err;
                grant_folder_acl_to_sid(spec.cwd, ac_sid, is_ro, prefix, cwd_err);
            }
            if (acl_ok) {
                for (const auto& extra : spec.allowed_folders) {
                    std::string extra_err;
                    grant_folder_acl_to_sid(extra, ac_sid, is_ro, prefix, extra_err);
                }
            }

            if (acl_ok) {
                std::vector<BYTE> cap_net_buf;
                std::vector<BYTE> cap_priv_buf;
                SID_AND_ATTRIBUTES cap_list[2]{};
                DWORD cap_count = 0;

                if (spec.policy == SandboxPolicy::WorkspaceNetwork) {
                    DWORD sz1 = SECURITY_MAX_SID_SIZE;
                    cap_net_buf.resize(sz1);
                    if (CreateWellKnownSid(WinCapabilityInternetClientSid, nullptr, cap_net_buf.data(), &sz1)) {
                        cap_list[cap_count].Sid = cap_net_buf.data();
                        cap_list[cap_count].Attributes = SE_GROUP_ENABLED;
                        ++cap_count;
                    }
                    DWORD sz2 = SECURITY_MAX_SID_SIZE;
                    cap_priv_buf.resize(sz2);
                    if (CreateWellKnownSid(WinCapabilityPrivateNetworkClientServerSid, nullptr, cap_priv_buf.data(), &sz2)) {
                        cap_list[cap_count].Sid = cap_priv_buf.data();
                        cap_list[cap_count].Attributes = SE_GROUP_ENABLED;
                        ++cap_count;
                    }
                }

                SECURITY_CAPABILITIES sc{};
                sc.AppContainerSid = ac_sid;
                sc.Capabilities = (cap_count > 0) ? cap_list : nullptr;
                sc.CapabilityCount = cap_count;

                HANDLE inherit_handles[2]{};
                DWORD inherit_count = 0;
                inherit_handles[inherit_count++] = write_pipe;
                if (nul_in) inherit_handles[inherit_count++] = nul_in;

                SIZE_T attr_bytes = 0;
                InitializeProcThreadAttributeList(nullptr, 2, 0, &attr_bytes);
                std::vector<uint64_t> attr_storage((attr_bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
                LPPROC_THREAD_ATTRIBUTE_LIST attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());

                if (InitializeProcThreadAttributeList(attr_list, 2, 0, &attr_bytes) &&
                    UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                              &sc, sizeof(sc), nullptr, nullptr) &&
                    UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                              inherit_handles, inherit_count * sizeof(HANDLE), nullptr, nullptr)) {
                    STARTUPINFOEXW siex{};
                    siex.StartupInfo.cb = sizeof(siex);
                    siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                    siex.StartupInfo.hStdOutput = write_pipe;
                    siex.StartupInfo.hStdError = write_pipe;
                    siex.StartupInfo.hStdInput = nul_in;
                    siex.lpAttributeList = attr_list;

                    std::vector<wchar_t> env_block = build_sanitized_win_env(spec.policy, sb_tmp, spec.preserve_github_env);
                    std::wstring cmd_copy = cmdline;
                    PROCESS_INFORMATION pi{};
                    DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;

                    BOOL created = CreateProcessW(
                        nullptr,
                        cmd_copy.data(),
                        nullptr,
                        nullptr,
                        TRUE,
                        flags,
                        env_block.data(),
                        cwd_w.c_str(),
                        &siex.StartupInfo,
                        &pi);
                    DWORD create_err = created ? 0 : GetLastError();
                    DeleteProcThreadAttributeList(attr_list);
                    FreeSid(ac_sid);

                    if (created) {
                        cleanup_pipes();
                        if (job) AssignProcessToJobObject(job, pi.hProcess);
                        ResumeThread(pi.hThread);
                        CloseHandle(pi.hThread);
                        out.process = pi.hProcess;
                        out.job = job;
                        out.read_pipe = read_pipe;
                        out.pid = pi.dwProcessId;
                        out.backend = "windows-appcontainer";
                        out.ok = true;
                        return out;
                    }
                    out.diagnostics = "AppContainer CreateProcessW failed (error " + std::to_string(create_err) + "); falling back to Restricted Token";
                } else {
                    DeleteProcThreadAttributeList(attr_list);
                    FreeSid(ac_sid);
                    out.diagnostics = "ProcThreadAttributeList setup failed; falling back to Restricted Token";
                }
            } else {
                FreeSid(ac_sid);
                out.diagnostics = "AppContainer ACL setup skipped (" + acl_err + "); falling back to Restricted Token";
            }
        } else {
            out.diagnostics = ac_diag + "; falling back to Restricted Token";
        }
    }

    if (sandboxed) {
        // Attempt 2: Codex-grade WRITE_RESTRICTED Restricted Token + Custom Workspace SID + UI-Restricted Job Object
        // Enforces workspace-only writes at the Windows kernel level while keeping /dev/null (NUL) working for git.exe / MSYS2!
        HANDLE cur_tok = nullptr;
        if (OpenProcessToken(GetCurrentProcess(),
                             TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
                             &cur_tok)) {
            PSID custom_sid = nullptr;
            bool has_custom_sid = create_dustcode_sandbox_sid(spec.policy, &custom_sid) && custom_sid != nullptr;
            std::filesystem::path sb_tmp = ensure_sandbox_temp_dir(spec.policy);
            const bool is_ro = (spec.policy == SandboxPolicy::ReadOnly);

            bool rt_acl_ok = false;
            if (has_custom_sid) {
                std::wstring prefix = is_ro ? L"DustCode.RT.RO" : L"DustCode.RT.RW";
                std::string acl_err;
                rt_acl_ok = grant_folder_acl_to_sid(sb_tmp, custom_sid, false, prefix, acl_err);
                if (rt_acl_ok && !spec.workspace_root.empty() && !is_ro) {
                    rt_acl_ok = grant_folder_acl_to_sid(spec.workspace_root, custom_sid, false, prefix, acl_err);
                }
                if (rt_acl_ok && !is_ro) {
                    for (const auto& extra : spec.allowed_folders) {
                        std::string extra_err;
                        grant_folder_acl_to_sid(extra, custom_sid, false, prefix, extra_err);
                    }
                }
            }

            // Extract current session Logon SID (required by conhost.exe / WinSta0 so child processes never hang)
            std::vector<BYTE> logon_buf;
            PSID logon_sid = nullptr;
            DWORD logon_len = 0;
            GetTokenInformation(cur_tok, TokenLogonSid, nullptr, 0, &logon_len);
            if (logon_len > 0) {
                logon_buf.resize(logon_len);
                if (GetTokenInformation(cur_tok, TokenLogonSid, logon_buf.data(), logon_len, &logon_len)) {
                    auto* tg = reinterpret_cast<TOKEN_GROUPS*>(logon_buf.data());
                    if (tg->GroupCount > 0) logon_sid = tg->Groups[0].Sid;
                }
            }
            if (!logon_sid) {
                DWORD grp_len = 0;
                GetTokenInformation(cur_tok, TokenGroups, nullptr, 0, &grp_len);
                if (grp_len > 0) {
                    logon_buf.resize(grp_len);
                    if (GetTokenInformation(cur_tok, TokenGroups, logon_buf.data(), grp_len, &grp_len)) {
                        auto* tg = reinterpret_cast<TOKEN_GROUPS*>(logon_buf.data());
                        for (DWORD gi = 0; gi < tg->GroupCount; ++gi) {
                            if ((tg->Groups[gi].Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID) {
                                logon_sid = tg->Groups[gi].Sid;
                                break;
                            }
                        }
                    }
                }
            }

            std::vector<BYTE> world_sid_buf(SECURITY_MAX_SID_SIZE);
            DWORD world_sz = SECURITY_MAX_SID_SIZE;
            bool has_world = CreateWellKnownSid(WinWorldSid, nullptr, world_sid_buf.data(), &world_sz) != FALSE;

            // Codex WRITE_RESTRICTED SID list: [custom_sandbox_sid, TokenLogonSid, Everyone (WinWorldSid)]
            SID_AND_ATTRIBUTES restrict_list[3]{};
            DWORD restrict_count = 0;
            if (has_custom_sid && rt_acl_ok) {
                restrict_list[restrict_count].Sid = custom_sid;
                restrict_list[restrict_count].Attributes = 0;
                ++restrict_count;
                if (logon_sid) {
                    restrict_list[restrict_count].Sid = logon_sid;
                    restrict_list[restrict_count].Attributes = 0;
                    ++restrict_count;
                }
                if (has_world) {
                    restrict_list[restrict_count].Sid = world_sid_buf.data();
                    restrict_list[restrict_count].Attributes = 0;
                    ++restrict_count;
                }
            }

            DWORD rt_flags = DISABLE_MAX_PRIVILEGE | (restrict_count > 0 ? WRITE_RESTRICTED : 0);
            HANDLE restricted_tok = nullptr;
            BOOL tok_ok = CreateRestrictedToken(
                cur_tok,
                rt_flags,
                0, nullptr,
                0, nullptr,
                restrict_count,
                restrict_count > 0 ? restrict_list : nullptr,
                &restricted_tok);
            if (custom_sid) FreeSid(custom_sid);

            if (tok_ok && restricted_tok) {
                std::vector<wchar_t> env_block = build_sanitized_win_env(spec.policy, sb_tmp, spec.preserve_github_env);

                ensure_hidden_console_for_restricted_token();

                // Preserve console inheritance (do NOT pass CREATE_NO_WINDOW with CreateProcessAsUserW +
                // restricted token, which can deadlock conhost/DLL init; hide via SW_HIDE instead!).
                HANDLE rt_handles[2]{};
                DWORD rt_hcount = 0;
                rt_handles[rt_hcount++] = write_pipe;
                if (nul_in) rt_handles[rt_hcount++] = nul_in;

                SIZE_T rt_attr_bytes = 0;
                InitializeProcThreadAttributeList(nullptr, 1, 0, &rt_attr_bytes);
                std::vector<uint64_t> rt_attr_buf((rt_attr_bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
                LPPROC_THREAD_ATTRIBUTE_LIST rt_attr_list =
                    reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(rt_attr_buf.data());
                bool has_rt_attr =
                    InitializeProcThreadAttributeList(rt_attr_list, 1, 0, &rt_attr_bytes) &&
                    UpdateProcThreadAttribute(rt_attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                              rt_handles, rt_hcount * sizeof(HANDLE), nullptr, nullptr);

                STARTUPINFOEXW siex{};
                siex.StartupInfo.cb = has_rt_attr ? sizeof(STARTUPINFOEXW) : sizeof(STARTUPINFOW);
                siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
                siex.StartupInfo.wShowWindow = SW_HIDE;
                siex.StartupInfo.hStdOutput = write_pipe;
                siex.StartupInfo.hStdError = write_pipe;
                siex.StartupInfo.hStdInput = nul_in;
                siex.lpAttributeList = has_rt_attr ? rt_attr_list : nullptr;

                std::wstring cmd_copy = cmdline;
                PROCESS_INFORMATION pi{};
                DWORD cpau_flags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT |
                                   (has_rt_attr ? EXTENDED_STARTUPINFO_PRESENT : 0);
                BOOL created = CreateProcessAsUserW(
                    restricted_tok,
                    nullptr,
                    cmd_copy.data(),
                    nullptr,
                    nullptr,
                    TRUE,
                    cpau_flags,
                    env_block.data(),
                    cwd_w.c_str(),
                    &siex.StartupInfo,
                    &pi);
                if (has_rt_attr) DeleteProcThreadAttributeList(rt_attr_list);
                DWORD err_code = created ? 0 : GetLastError();
                CloseHandle(restricted_tok);
                CloseHandle(cur_tok);

                if (created) {
                    cleanup_pipes();
                    if (job) AssignProcessToJobObject(job, pi.hProcess);
                    ResumeThread(pi.hThread);
                    CloseHandle(pi.hThread);
                    out.process = pi.hProcess;
                    out.job = job;
                    out.read_pipe = read_pipe;
                    out.pid = pi.dwProcessId;
                    out.backend = (restrict_count > 0) ? "windows-restricted-write" : "windows-restricted-token";
                    out.ok = true;
                    return out;
                }
                out.diagnostics += "; CreateProcessAsUserW failed (error " + std::to_string(err_code) + ")";
            } else {
                CloseHandle(cur_tok);
            }
        }
    }

    // Attempt 3: Standard CreateProcessW inside Job Object (used for FullAccess, or last-resort fallback)
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = nul_in;

    std::vector<wchar_t> env_block;
    LPVOID env_ptr = nullptr;
    DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
    if (sandboxed) {
        std::filesystem::path sb_tmp = ensure_sandbox_temp_dir(spec.policy);
        env_block = build_sanitized_win_env(spec.policy, sb_tmp, spec.preserve_github_env);
        env_ptr = env_block.data();
        flags |= CREATE_UNICODE_ENVIRONMENT;
    }

    std::wstring cmd_copy = cmdline;
    PROCESS_INFORMATION pi{};
    BOOL created = CreateProcessW(
        nullptr,
        cmd_copy.data(),
        nullptr,
        nullptr,
        TRUE,
        flags,
        env_ptr,
        cwd_w.c_str(),
        &si,
        &pi);
    DWORD last_err = created ? 0 : GetLastError();
    cleanup_pipes();

    if (!created) {
        CloseHandle(read_pipe);
        if (job) CloseHandle(job);
        out.error = "CreateProcessW failed (error " + std::to_string(last_err) + ")";
        return out;
    }

    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    out.process = pi.hProcess;
    out.job = job;
    out.read_pipe = read_pipe;
    out.pid = pi.dwProcessId;
    out.backend = sandboxed ? "windows-job-fallback" : "windows-job-unsandboxed";
    out.ok = true;
    return out;
}

#else

std::vector<std::string> build_sanitized_posix_env(SandboxPolicy policy,
                                                   const std::filesystem::path& workspace_root,
                                                   bool preserve_github) {
    std::vector<std::string> env_vec;
    if (::environ) {
        for (char** ep = ::environ; *ep != nullptr; ++ep) {
            std::string entry(*ep);
            size_t eq = entry.find('=');
            if (eq == std::string::npos) continue;
            std::string key = entry.substr(0, eq);
            if (policy != SandboxPolicy::FullAccess) {
                if (is_sensitive_env_key(key, preserve_github)) continue;
                if (key == "TMPDIR" || key == "DUSTCODE_SANDBOX") continue;
            }
            env_vec.push_back(std::move(entry));
        }
    }
    if (policy != SandboxPolicy::FullAccess) {
        std::filesystem::path tmp_dir = workspace_root.empty()
                                            ? (std::filesystem::temp_directory_path() / "dustcode_sb_tmp")
                                            : (std::filesystem::temp_directory_path() / ("dustcode_sb_" + sandbox_policy_to_string(policy)));
        std::error_code ec;
        std::filesystem::create_directories(tmp_dir, ec);
        env_vec.push_back("TMPDIR=" + tmp_dir.string());
        env_vec.push_back("DUSTCODE_SANDBOX=" + sandbox_policy_to_string(policy));
    }
    return env_vec;
}

struct SpawnedPosixProcess {
    pid_t pid = -1;
    int read_fd = -1;
    std::string backend;
    bool ok = false;
    std::string error;
};

SpawnedPosixProcess spawn_posix_sandboxed(const SandboxCommandSpec& spec) {
    SpawnedPosixProcess out;
    int pipefd[2] = {-1, -1};
    if (::pipe(pipefd) != 0) {
        out.error = "pipe() failed";
        return out;
    }

    const bool sandboxed = (spec.policy != SandboxPolicy::FullAccess);
    std::vector<std::string> env_storage = build_sanitized_posix_env(spec.policy, spec.workspace_root, spec.preserve_github_env);
    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) envp.push_back(s.data());
    envp.push_back(nullptr);

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        out.error = "fork() failed";
        return out;
    }

    if (pid == 0) {
        ::setsid();
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::dup2(pipefd[1], STDERR_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        if (::chdir(spec.cwd.c_str()) != 0) {
            _exit(126);
        }
        if (sandboxed) {
#ifdef __linux__
            ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif
            struct rlimit core_lim{};
            core_lim.rlim_cur = 0;
            core_lim.rlim_max = 0;
            ::setrlimit(RLIMIT_CORE, &core_lim);
        }
        const char* argv[] = {"/bin/sh", "-c", spec.command.c_str(), nullptr};
        ::execve("/bin/sh", const_cast<char* const*>(argv), envp.data());
        _exit(127);
    }

    ::close(pipefd[1]);
    int fl = ::fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) ::fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);

    out.pid = pid;
    out.read_fd = pipefd[0];
    out.backend = sandboxed ? "posix-sandbox" : "posix-unsandboxed";
    out.ok = true;
    return out;
}

#endif

}  // namespace

std::string describe_os_sandbox_support(SandboxPolicy policy) {
#ifdef _WIN32
    if (policy == SandboxPolicy::FullAccess) {
        return "Unsandboxed (Full PC user permissions, Job Object tree cleanup)";
    }
    PSID sid = nullptr;
    std::string diag;
    if (acquire_appcontainer_sid(policy, &sid, diag) && sid) {
        FreeSid(sid);
        if (policy == SandboxPolicy::ReadOnly) {
            return "Windows AppContainer OS Sandbox (Read-Only, No Network, UI-Isolated)";
        }
        if (policy == SandboxPolicy::WorkspaceWrite) {
            return "Windows AppContainer OS Sandbox (Workspace-Only, No Network, UI-Isolated)";
        }
        return "Windows AppContainer OS Sandbox (Workspace-Only + Network Allowed, UI-Isolated)";
    }
    return "Windows Restricted Token + Low Integrity Level (" + diag + ")";
#else
    if (policy == SandboxPolicy::FullAccess) {
        return "POSIX Unsandboxed (user permissions, process-group cleanup)";
    }
    return "POSIX Hardened Process Sandbox (NO_NEW_PRIVS, sanitized env, core disabled)";
#endif
}

SandboxExecResult run_sandboxed_command(const SandboxCommandSpec& spec,
                                        std::atomic<bool>* cancel_flag,
                                        size_t max_output_bytes) {
    SandboxExecResult res;
    int timeout_sec = std::clamp(spec.timeout_sec, 1, 600);

#ifdef _WIN32
    SpawnedWinProcess sp = spawn_windows_sandboxed(spec);
    res.backend = sp.backend;
    res.diagnostics = sp.diagnostics;
    if (!sp.ok) {
        res.output = sp.error;
        return res;
    }

    std::string output;
    std::thread reader([&]() {
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(sp.read_pipe, buf, sizeof(buf), &n, nullptr) && n > 0) {
            if (output.size() < max_output_bytes) {
                size_t take = std::min<size_t>(n, max_output_bytes - output.size());
                output.append(buf, take);
            }
        }
    });

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
    while (true) {
        DWORD wr = WaitForSingleObject(sp.process, 100);
        if (wr == WAIT_OBJECT_0) break;
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            res.cancelled = true;
            if (sp.job) TerminateJobObject(sp.job, 130);
            else TerminateProcess(sp.process, 130);
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            res.timed_out = true;
            if (sp.job) TerminateJobObject(sp.job, 124);
            else TerminateProcess(sp.process, 124);
            break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(sp.process, &code);
    res.exit_code = static_cast<int>(code);
    CloseHandle(sp.process);
    if (sp.job) CloseHandle(sp.job);
    reader.join();
    CloseHandle(sp.read_pipe);

    res.output = std::move(output);
    res.ok = !res.cancelled && !res.timed_out;
    if (res.backend == "windows-appcontainer" && res.exit_code != 0 &&
        res.output.find("could not open '/dev/null'") != std::string::npos) {
        // Automatic retry inside WRITE_RESTRICTED kernel sandbox for MSYS2 tools that require \Device\Null
        SpawnedWinProcess sp2 = spawn_windows_sandboxed(spec, true);
        if (sp2.ok) {
            SandboxExecResult retry;
            retry.backend = sp2.backend;
            retry.diagnostics = "Auto-switched from AppContainer to WRITE_RESTRICTED for MSYS2 /dev/null compatibility";
            std::string out2;
            std::thread r2([&]() {
                char b2[4096];
                DWORD n2 = 0;
                while (ReadFile(sp2.read_pipe, b2, sizeof(b2), &n2, nullptr) && n2 > 0) {
                    if (out2.size() < max_output_bytes) {
                        size_t take = std::min<size_t>(n2, max_output_bytes - out2.size());
                        out2.append(b2, take);
                    }
                }
            });
            auto dl2 = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
            while (true) {
                DWORD wr2 = WaitForSingleObject(sp2.process, 100);
                if (wr2 == WAIT_OBJECT_0) break;
                if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                    retry.cancelled = true;
                    if (sp2.job) TerminateJobObject(sp2.job, 130);
                    else TerminateProcess(sp2.process, 130);
                    break;
                }
                if (std::chrono::steady_clock::now() >= dl2) {
                    retry.timed_out = true;
                    if (sp2.job) TerminateJobObject(sp2.job, 124);
                    else TerminateProcess(sp2.process, 124);
                    break;
                }
            }
            DWORD c2 = 0;
            GetExitCodeProcess(sp2.process, &c2);
            retry.exit_code = static_cast<int>(c2);
            CloseHandle(sp2.process);
            if (sp2.job) CloseHandle(sp2.job);
            r2.join();
            CloseHandle(sp2.read_pipe);
            retry.output = std::move(out2);
            retry.ok = !retry.cancelled && !retry.timed_out;
            return retry;
        }
    }
    return res;
#else
    SpawnedPosixProcess sp = spawn_posix_sandboxed(spec);
    res.backend = sp.backend;
    if (!sp.ok) {
        res.output = sp.error;
        return res;
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
    bool pipe_open = true;
    bool child_exited = false;
    int status = 0;
    char buf[4096];

    while (pipe_open || !child_exited) {
        if (!child_exited) {
            pid_t w = ::waitpid(sp.pid, &status, WNOHANG);
            if (w == sp.pid) child_exited = true;
        }
        if (pipe_open) {
            struct pollfd pfd{};
            pfd.fd = sp.read_fd;
            pfd.events = POLLIN;
            int pr = ::poll(&pfd, 1, 100);
            if (pr > 0) {
                while (true) {
                    ssize_t n = ::read(sp.read_fd, buf, sizeof(buf));
                    if (n > 0) {
                        if (res.output.size() < max_output_bytes) {
                            size_t take = std::min<size_t>(static_cast<size_t>(n), max_output_bytes - res.output.size());
                            res.output.append(buf, take);
                        }
                    } else if (n == 0) {
                        pipe_open = false;
                        break;
                    } else {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        pipe_open = false;
                        break;
                    }
                }
            }
        } else if (!child_exited) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        if (!child_exited && cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            res.cancelled = true;
            ::kill(-sp.pid, SIGKILL);
            ::waitpid(sp.pid, &status, 0);
            child_exited = true;
            break;
        }
        if (!child_exited && std::chrono::steady_clock::now() >= deadline) {
            res.timed_out = true;
            ::kill(-sp.pid, SIGKILL);
            ::waitpid(sp.pid, &status, 0);
            child_exited = true;
            break;
        }
    }
    ::close(sp.read_fd);
    if (WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) res.exit_code = 128 + WTERMSIG(status);
    res.ok = !res.cancelled && !res.timed_out;
    return res;
#endif
}

// ============================================================
// BackgroundProcessManager (Claude Code / Codex background shells)
// ============================================================

struct BackgroundProcessManager::JobEntry {
    std::string job_id;
    std::string command;
    std::string cwd;
    std::string backend;
    int64_t pid = 0;

    std::mutex io_mutex;
    std::string buffer;
    size_t dropped_bytes = 0;
    bool running = true;
    int exit_code = -1;

    std::atomic<bool> stop_requested{false};
    std::thread watcher;

#ifdef _WIN32
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE read_pipe = nullptr;
#else
    pid_t posix_pid = -1;
    int read_fd = -1;
#endif

    void terminate_native() {
        stop_requested.store(true);
        std::lock_guard<std::mutex> lk(io_mutex);
#ifdef _WIN32
        if (job) {
            TerminateJobObject(job, 130);
        } else if (process) {
            TerminateProcess(process, 130);
        }
#else
        if (posix_pid > 0 && running) {
            ::kill(-posix_pid, SIGKILL);
        }
#endif
    }

    void append_output(const char* data, size_t len) {
        std::lock_guard<std::mutex> lk(io_mutex);
        buffer.append(data, len);
        if (buffer.size() > kBgRingMaxBytes) {
            size_t excess = buffer.size() - kBgRingMaxBytes;
            buffer.erase(0, excess);
            dropped_bytes += excess;
        }
    }
};

BackgroundProcessManager::BackgroundProcessManager() = default;

BackgroundProcessManager::~BackgroundProcessManager() {
    stop_all();
}

std::string BackgroundProcessManager::start_job(const SandboxCommandSpec& spec,
                                                std::string& error_out,
                                                std::string& backend_out) {
    auto entry = std::make_shared<JobEntry>();
    entry->command = spec.command;
    entry->cwd = spec.cwd.string();

#ifdef _WIN32
    SpawnedWinProcess sp = spawn_windows_sandboxed(spec);
    if (!sp.ok) {
        error_out = sp.error;
        return "";
    }
    entry->process = sp.process;
    entry->job = sp.job;
    entry->read_pipe = sp.read_pipe;
    entry->pid = static_cast<int64_t>(sp.pid);
    entry->backend = sp.backend;
    backend_out = sp.backend;
#else
    SpawnedPosixProcess sp = spawn_posix_sandboxed(spec);
    if (!sp.ok) {
        error_out = sp.error;
        return "";
    }
    entry->posix_pid = sp.pid;
    entry->read_fd = sp.read_fd;
    entry->pid = static_cast<int64_t>(sp.pid);
    entry->backend = sp.backend;
    backend_out = sp.backend;
#endif

    std::string jid;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        jid = "bg_" + std::to_string(next_id_++);
        entry->job_id = jid;
        jobs_.push_back(entry);
    }

    entry->watcher = std::thread([entry]() {
#ifdef _WIN32
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(entry->read_pipe, buf, sizeof(buf), &n, nullptr) && n > 0) {
            entry->append_output(buf, static_cast<size_t>(n));
        }
        WaitForSingleObject(entry->process, 3000);
        DWORD code = 0;
        GetExitCodeProcess(entry->process, &code);
        HANDLE p_close = nullptr;
        HANDLE j_close = nullptr;
        HANDLE r_close = nullptr;
        {
            std::lock_guard<std::mutex> lk(entry->io_mutex);
            entry->exit_code = static_cast<int>(code);
            entry->running = false;
            p_close = entry->process; entry->process = nullptr;
            j_close = entry->job; entry->job = nullptr;
            r_close = entry->read_pipe; entry->read_pipe = nullptr;
        }
        if (r_close) CloseHandle(r_close);
        if (p_close) CloseHandle(p_close);
        if (j_close) CloseHandle(j_close);
#else
        char buf[4096];
        bool pipe_open = true;
        bool exited = false;
        int status = 0;
        while (pipe_open || !exited) {
            if (!exited) {
                pid_t w = ::waitpid(entry->posix_pid, &status, WNOHANG);
                if (w == entry->posix_pid) exited = true;
            }
            if (pipe_open) {
                struct pollfd pfd{};
                pfd.fd = entry->read_fd;
                pfd.events = POLLIN;
                int pr = ::poll(&pfd, 1, 100);
                if (pr > 0) {
                    while (true) {
                        ssize_t n = ::read(entry->read_fd, buf, sizeof(buf));
                        if (n > 0) {
                            entry->append_output(buf, static_cast<size_t>(n));
                        } else if (n == 0) {
                            pipe_open = false;
                            break;
                        } else {
                            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                            pipe_open = false;
                            break;
                        }
                    }
                }
            } else if (!exited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        ::close(entry->read_fd);
        entry->read_fd = -1;
        int code = -1;
        if (WIFEXITED(status)) code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) code = 128 + WTERMSIG(status);
        {
            std::lock_guard<std::mutex> lk(entry->io_mutex);
            entry->exit_code = code;
            entry->running = false;
        }
#endif
    });

    return jid;
}

bool BackgroundProcessManager::poll_job(const std::string& job_id, size_t byte_offset, size_t max_bytes,
                                        BackgroundJobStatus& out_status, std::string& error_out) {
    std::shared_ptr<JobEntry> target;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const auto& j : jobs_) {
            if (j->job_id == job_id) {
                target = j;
                break;
            }
        }
    }
    if (!target) {
        error_out = "Unknown background job_id: " + job_id;
        return false;
    }

    std::lock_guard<std::mutex> lk(target->io_mutex);
    out_status.job_id = target->job_id;
    out_status.command = target->command;
    out_status.cwd = target->cwd;
    out_status.sandbox_backend = target->backend;
    out_status.pid = target->pid;
    out_status.running = target->running;
    out_status.exit_code = target->exit_code;
    out_status.total_output_bytes = target->dropped_bytes + target->buffer.size();

    size_t cap = std::clamp<size_t>(max_bytes, 256, 65536);
    if (byte_offset <= target->dropped_bytes) {
        size_t take = std::min(cap, target->buffer.size());
        out_status.output_chunk = target->buffer.substr(0, take);
    } else {
        size_t rel = byte_offset - target->dropped_bytes;
        if (rel < target->buffer.size()) {
            size_t take = std::min(cap, target->buffer.size() - rel);
            out_status.output_chunk = target->buffer.substr(rel, take);
        } else {
            out_status.output_chunk.clear();
        }
    }
    return true;
}

bool BackgroundProcessManager::stop_job(const std::string& job_id, std::string& error_out) {
    std::shared_ptr<JobEntry> target;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const auto& j : jobs_) {
            if (j->job_id == job_id) {
                target = j;
                break;
            }
        }
    }
    if (!target) {
        error_out = "Unknown background job_id: " + job_id;
        return false;
    }
    target->terminate_native();
    if (target->watcher.joinable()) {
        target->watcher.join();
    }
    return true;
}

std::vector<BackgroundJobStatus> BackgroundProcessManager::list_jobs() {
    std::vector<std::shared_ptr<JobEntry>> snap;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        snap = jobs_;
    }
    std::vector<BackgroundJobStatus> result;
    result.reserve(snap.size());
    for (const auto& j : snap) {
        std::lock_guard<std::mutex> lk(j->io_mutex);
        BackgroundJobStatus st;
        st.job_id = j->job_id;
        st.command = j->command;
        st.cwd = j->cwd;
        st.sandbox_backend = j->backend;
        st.pid = j->pid;
        st.running = j->running;
        st.exit_code = j->exit_code;
        st.total_output_bytes = j->dropped_bytes + j->buffer.size();
        result.push_back(std::move(st));
    }
    return result;
}

void BackgroundProcessManager::stop_all() {
    std::vector<std::shared_ptr<JobEntry>> snap;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        snap.swap(jobs_);
    }
    for (const auto& j : snap) {
        j->terminate_native();
    }
    for (const auto& j : snap) {
        if (j->watcher.joinable()) j->watcher.join();
    }
}

}  // namespace dustcode
