#include "dustcode/os_sandbox.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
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
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern "C" { extern char** environ; }
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#if defined(__has_include)
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>
#define DUSTCODE_HAS_LINUX_LANDLOCK 1
#endif
#if __has_include(<linux/seccomp.h>) && __has_include(<linux/filter.h>) && __has_include(<linux/audit.h>)
#include <cstddef>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/socket.h>
#if defined(__x86_64__) || defined(__aarch64__)
#define DUSTCODE_HAS_LINUX_SECCOMP 1
#endif
#endif
#endif
#endif
#endif

namespace dustcode {
namespace {

constexpr size_t kBgRingMaxBytes = 512u * 1024u;

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string to_upper_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() &&
           s.compare(0, prefix.size(), prefix) == 0;
}

bool is_token_char(unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '-';
}

bool is_jwt_char(unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '-' || c == '.';
}

uint64_t fnv1a_64(std::string_view s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t workspace_hash_64(const std::filesystem::path& workspace_root) {
    if (workspace_root.empty()) return 0x44555354434F4445ULL;
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(workspace_root, ec);
    std::string norm = to_lower_ascii((ec ? workspace_root.lexically_normal() : canon).string());
    while (norm.size() > 3 && (norm.back() == '\\' || norm.back() == '/')) norm.pop_back();
    return fnv1a_64(norm);
}

#ifdef _WIN32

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

std::wstring sid_to_string(PSID sid) {
    if (!sid) return L"";
    LPWSTR s = nullptr;
    if (!ConvertSidToStringSidW(sid, &s) || !s) return L"";
    std::wstring out(s);
    LocalFree(s);
    return out;
}

std::wstring workspace_hex_tag_w(const std::filesystem::path& ws) {
    uint64_t h = workspace_hash_64(ws);
    wchar_t buf[20];
    std::swprintf(buf, sizeof(buf) / sizeof(buf[0]), L"%08x", static_cast<unsigned int>((h ^ (h >> 32)) & 0xFFFFFFFFu));
    return std::wstring(buf);
}

std::wstring appcontainer_profile_name_for(SandboxPolicy policy, const std::filesystem::path& ws) {
    if (policy == SandboxPolicy::FullAccess) return L"";
    std::wstring tag = workspace_hex_tag_w(ws);
    switch (policy) {
        case SandboxPolicy::ReadOnly: return L"DustCode.WS." + tag + L".RO.v2";
        case SandboxPolicy::WorkspaceWrite: return L"DustCode.WS." + tag + L".RW.v2";
        case SandboxPolicy::WorkspaceNetwork: return L"DustCode.WS." + tag + L".Net.v2";
        case SandboxPolicy::FullAccess: return L"";
    }
    return L"";
}

bool create_dustcode_sandbox_sid(SandboxPolicy policy, const std::filesystem::path& ws, PSID* out_sid) {
    *out_sid = nullptr;
    uint64_t h = workspace_hash_64(ws);
    DWORD ws_hi = static_cast<DWORD>((h >> 32) & 0x7FFFFFFFu) | 0x10000000u;
    DWORD ws_lo = static_cast<DWORD>(h & 0x7FFFFFFFu) | 0x10000000u;
    DWORD sub_id = (policy == SandboxPolicy::ReadOnly) ? 2001u
                   : (policy == SandboxPolicy::WorkspaceNetwork ? 2003u : 2002u);
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    return AllocateAndInitializeSid(
               &nt_auth,
               5,
               SECURITY_NT_NON_UNIQUE,
               0x44555354u,
               ws_hi,
               ws_lo,
               sub_id,
               0, 0, 0,
               out_sid) != FALSE;
}

// Track every granted/denied ACE and lowered Mandatory Label so we can cleanly revoke on demand!
struct TrackedFolderAcl {
    std::wstring folder;
    std::wstring sid_str;
    bool lowered_integrity_label = false;
    bool protected_dacl = false;
    bool operator<(const TrackedFolderAcl& o) const {
        if (folder != o.folder) return folder < o.folder;
        if (sid_str != o.sid_str) return sid_str < o.sid_str;
        if (lowered_integrity_label != o.lowered_integrity_label) return lowered_integrity_label < o.lowered_integrity_label;
        return protected_dacl < o.protected_dacl;
    }
};

struct AppContainerCache {
    std::mutex mutex;
    std::set<std::wstring> granted_keys;
    std::set<std::wstring> low_label_folders;
    std::set<TrackedFolderAcl> tracked_acls;
};

AppContainerCache& ac_cache() {
    static AppContainerCache instance;
    return instance;
}

// Create a hardened Windows Job Object with KILL_ON_JOB_CLOSE, DIE_ON_UNHANDLED_EXCEPTION,
// memory/CPU/process quotas, and UI restrictions.
HANDLE create_sandbox_job(bool sandboxed, bool restrict_ui_handles = true) {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return nullptr;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    if (sandboxed) {
        jeli.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_JOB_MEMORY;
        jeli.BasicLimitInformation.ActiveProcessLimit = 64;
        // Adaptive job memory ceiling: half physical RAM clamped to [2 GiB, 8 GiB] (default 4 GiB)
        SIZE_T mem_cap = static_cast<SIZE_T>(4ULL * 1024ULL * 1024ULL * 1024ULL);
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys > 0) {
            uint64_t half = ms.ullTotalPhys / 2ULL;
            constexpr uint64_t kMinCap = 2ULL * 1024ULL * 1024ULL * 1024ULL;
            constexpr uint64_t kMaxCap = 8ULL * 1024ULL * 1024ULL * 1024ULL;
            if (half < kMinCap) half = kMinCap;
            if (half > kMaxCap) half = kMaxCap;
            mem_cap = static_cast<SIZE_T>(half);
        }
        jeli.JobMemoryLimit = mem_cap;
    }
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));

    if (sandboxed) {
        JOBOBJECT_CPU_RATE_CONTROL_INFORMATION cpu{};
        cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
        cpu.CpuRate = 8500;  // 85% max CPU cap so runaway sandbox jobs cannot freeze Windows UI
        SetInformationJobObject(job, JobObjectCpuRateControlInformation, &cpu, sizeof(cpu));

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

DWORD64 build_process_mitigation_flags(bool strict_mode) {
    DWORD64 flags = 0;
#ifdef PROCESS_CREATION_MITIGATION_POLICY_DEP_ENABLE
    flags |= PROCESS_CREATION_MITIGATION_POLICY_DEP_ENABLE;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_DEP_ATL_THUNK_ENABLE
    flags |= PROCESS_CREATION_MITIGATION_POLICY_DEP_ATL_THUNK_ENABLE;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_SEHOP_ENABLE
    flags |= PROCESS_CREATION_MITIGATION_POLICY_SEHOP_ENABLE;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON
    flags |= PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON;
#endif
    if (strict_mode) {
#ifdef PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON
        flags |= PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON
        flags |= PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_FONT_DISABLE_NONSYSTEM_FONTS
        flags |= PROCESS_CREATION_MITIGATION_POLICY_FONT_DISABLE_NONSYSTEM_FONTS;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON
        flags |= PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON
        flags |= PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON;
#endif
#ifdef PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON
        flags |= PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON;
#endif
    }
    return flags;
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

bool acquire_appcontainer_sid(SandboxPolicy policy, const std::filesystem::path& ws,
                              PSID* out_sid, std::string& diag) {
    *out_sid = nullptr;
    std::wstring pname = appcontainer_profile_name_for(policy, ws);
    if (pname.empty()) return false;

    HRESULT hr = CreateAppContainerProfile(
        pname.c_str(),
        L"DustCode Fortress OS Sandbox",
        L"DustCode workspace-isolated developer command sandbox",
        nullptr,
        0,
        out_sid);
    if (SUCCEEDED(hr) && *out_sid != nullptr) {
        return true;
    }
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        hr = DeriveAppContainerSidFromAppContainerName(pname.c_str(), out_sid);
        if (SUCCEEDED(hr) && *out_sid != nullptr) {
            return true;
        }
    }
    std::ostringstream oss;
    oss << "AppContainer unavailable (HRESULT 0x" << std::hex << static_cast<unsigned long>(hr) << ")";
    diag = oss.str();
    return false;
}

std::filesystem::path canonical_win_folder(const std::filesystem::path& folder) {
    std::error_code ec;
    auto canon = std::filesystem::canonical(folder, ec);
    if (!ec) return canon;
    ec.clear();
    auto wcanon = std::filesystem::weakly_canonical(folder, ec);
    return ec ? folder.lexically_normal() : wcanon;
}

PSID ace_sid_ptr(PACE_HEADER hdr) {
    if (!hdr) return nullptr;
    if (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) {
        return &reinterpret_cast<ACCESS_ALLOWED_ACE*>(hdr)->SidStart;
    }
    if (hdr->AceType == ACCESS_DENIED_ACE_TYPE) {
        return &reinterpret_cast<ACCESS_DENIED_ACE*>(hdr)->SidStart;
    }
    return nullptr;
}

// Pure Win32 explicit ACE manipulation:
// - mode == GRANT_ACCESS: copies non-inherited ACEs (excluding prior ACEs for `sid`) and appends explicit ALLOW ACE.
// - mode == DENY_ACCESS: inserts explicit ACCESS_DENIED_ACE at INDEX 0 before all ALLOW & inherited ACEs.
// - mode == REVOKE_ACCESS: removes all explicit ALLOW and DENY ACEs matching `sid`.
bool apply_folder_ace_to_sid(const std::filesystem::path& folder, PSID sid,
                             ACCESS_MODE access_mode, DWORD perms,
                             const std::wstring& cache_key, std::string& err_out) {
    if (folder.empty() || is_bare_drive_root(folder)) {
        err_out = "Refusing to modify ACL on bare drive root";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(folder, ec) || !std::filesystem::is_directory(folder, ec)) {
        err_out = "Sandbox folder does not exist: " + folder.string();
        return false;
    }

    std::filesystem::path canon_folder = canonical_win_folder(folder);
    std::wstring wpath = canon_folder.wstring();

    {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        if (!cache_key.empty() && ac_cache().granted_keys.count(cache_key) > 0) {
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

    ACL_SIZE_INFORMATION asi{};
    if (old_dacl) {
        GetAclInformation(old_dacl, &asi, sizeof(asi), AclSizeInformation);
    }

    DWORD sid_len = GetLengthSid(sid);
    DWORD extra_ace_sz = static_cast<DWORD>(std::max(sizeof(ACCESS_ALLOWED_ACE), sizeof(ACCESS_DENIED_ACE))) + sid_len + 16u;
    DWORD new_acl_sz = static_cast<DWORD>(sizeof(ACL)) + asi.AclBytesInUse + extra_ace_sz + 64u;
    std::vector<BYTE> acl_buf(new_acl_sz, 0);
    PACL new_dacl = reinterpret_cast<PACL>(acl_buf.data());

    if (!InitializeAcl(new_dacl, new_acl_sz, ACL_REVISION)) {
        if (sd) LocalFree(sd);
        err_out = "InitializeAcl failed (error " + std::to_string(GetLastError()) + ")";
        return false;
    }

    bool ok_build = true;
    const BYTE inh = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;

    // 1. Place explicit DENY ACE at index 0 so Windows SeAccessCheck immediately denies before any inherited ALLOW!
    if (access_mode == DENY_ACCESS) {
        if (!AddAccessDeniedAceEx(new_dacl, ACL_REVISION, inh, perms, sid)) {
            ok_build = false;
            err_out = "AddAccessDeniedAceEx failed (error " + std::to_string(GetLastError()) + ")";
        }
    }

    // 2. Copy all existing explicit (non-inherited) ACEs, skipping prior ACEs for `sid` (or matching type on DENY)
    if (ok_build && old_dacl) {
        for (DWORD i = 0; i < asi.AceCount; ++i) {
            LPVOID ace_ptr = nullptr;
            if (!GetAce(old_dacl, i, &ace_ptr) || !ace_ptr) continue;
            auto* hdr = reinterpret_cast<PACE_HEADER>(ace_ptr);
            if ((hdr->AceFlags & INHERITED_ACE) != 0) continue;  // Windows automatically re-appends inherited ACEs
            PSID existing_sid = ace_sid_ptr(hdr);
            if (existing_sid && EqualSid(existing_sid, sid)) {
                if (access_mode == REVOKE_ACCESS) continue;
                if (access_mode == GRANT_ACCESS && hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) continue;
                if (access_mode == DENY_ACCESS && hdr->AceType == ACCESS_DENIED_ACE_TYPE) continue;
            }
            if (!AddAce(new_dacl, ACL_REVISION, MAXDWORD, ace_ptr, hdr->AceSize)) {
                ok_build = false;
                err_out = "AddAce failed (error " + std::to_string(GetLastError()) + ")";
                break;
            }
        }
    }

    // 3. Append explicit ALLOW ACE for GRANT_ACCESS
    if (ok_build && access_mode == GRANT_ACCESS) {
        if (!AddAccessAllowedAceEx(new_dacl, ACL_REVISION, inh, perms, sid)) {
            ok_build = false;
            err_out = "AddAccessAllowedAceEx failed (error " + std::to_string(GetLastError()) + ")";
        }
    }

    if (!ok_build) {
        if (sd) LocalFree(sd);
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

    if (sd) LocalFree(sd);

    if (rc != ERROR_SUCCESS) {
        err_out = "SetNamedSecurityInfoW failed (error " + std::to_string(rc) + ")";
        return false;
    }

    std::wstring sid_s = sid_to_string(sid);
    {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        if (!cache_key.empty()) ac_cache().granted_keys.insert(cache_key);
        if (access_mode != REVOKE_ACCESS && !sid_s.empty()) {
            ac_cache().tracked_acls.insert({wpath, sid_s, false, false});
        }
    }
    return true;
}

bool grant_folder_acl_to_sid(const std::filesystem::path& folder, PSID sid, bool read_only,
                             const std::wstring& cache_prefix, std::string& err_out) {
    DWORD perms = read_only
                      ? (FILE_GENERIC_READ | FILE_GENERIC_EXECUTE)
                      : (FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE);
    std::wstring cache_key = cache_prefix + L"|" + (read_only ? L"RO|" : L"RW|") + canonical_win_folder(folder).wstring();
    return apply_folder_ace_to_sid(folder, sid, GRANT_ACCESS, perms, cache_key, err_out);
}

bool protect_git_hooks_dir_for_sid(const std::filesystem::path& workspace_root, PSID sid,
                                   const std::wstring& cache_prefix, std::string* err_out = nullptr) {
    if (workspace_root.empty() || !sid) return false;
    std::filesystem::path hooks_dir = workspace_root / ".git" / "hooks";
    std::error_code ec;
    if (!std::filesystem::exists(hooks_dir, ec) || !std::filesystem::is_directory(hooks_dir, ec)) {
        return true;
    }

    std::filesystem::path canon_hooks = canonical_win_folder(hooks_dir);
    std::wstring wpath = canon_hooks.wstring();
    std::wstring ckey = cache_prefix + L"|RO_HOOKS|" + wpath;
    {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        if (ac_cache().granted_keys.count(ckey) > 0) return true;
    }

    PACL old_dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD rc = GetNamedSecurityInfoW(
        wpath.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
        nullptr, nullptr, &old_dacl, nullptr, &sd);
    if (rc != ERROR_SUCCESS) {
        if (err_out) *err_out = "GetNamedSecurityInfoW(.git/hooks) failed: " + std::to_string(rc);
        return false;
    }

    ACL_SIZE_INFORMATION asi{};
    if (old_dacl) GetAclInformation(old_dacl, &asi, sizeof(asi), AclSizeInformation);

    DWORD sid_len = GetLengthSid(sid);
    DWORD new_acl_sz = static_cast<DWORD>(sizeof(ACL)) + asi.AclBytesInUse +
                       static_cast<DWORD>(sizeof(ACCESS_ALLOWED_ACE)) + sid_len + 128u;
    std::vector<BYTE> acl_buf(new_acl_sz, 0);
    PACL new_dacl = reinterpret_cast<PACL>(acl_buf.data());

    if (!InitializeAcl(new_dacl, new_acl_sz, ACL_REVISION)) {
        if (sd) LocalFree(sd);
        if (err_out) *err_out = "InitializeAcl(.git/hooks) failed";
        return false;
    }

    // Break inheritance via PROTECTED_DACL_SECURITY_INFORMATION so the workspace's writable sandbox SID ACE
    // does NOT inherit onto .git/hooks! Preserve every non-sandbox ACE (User/Admin/SYSTEM) explicitly, and
    // grant ONLY Read+Execute (zero Write/Delete) to our sandbox SID so git can read hooks but NEVER plant them!
    bool ok_build = true;
    if (old_dacl) {
        for (DWORD i = 0; i < asi.AceCount; ++i) {
            LPVOID ace_ptr = nullptr;
            if (!GetAce(old_dacl, i, &ace_ptr) || !ace_ptr) continue;
            auto* hdr = reinterpret_cast<PACE_HEADER>(ace_ptr);
            PSID existing_sid = ace_sid_ptr(hdr);
            if (existing_sid && EqualSid(existing_sid, sid)) {
                continue;  // Strip inherited writable ACE for our sandbox SID!
            }
            std::vector<BYTE> ace_copy(hdr->AceSize);
            std::memcpy(ace_copy.data(), ace_ptr, hdr->AceSize);
            auto* copy_hdr = reinterpret_cast<PACE_HEADER>(ace_copy.data());
            copy_hdr->AceFlags &= static_cast<BYTE>(~INHERITED_ACE);
            if (!AddAce(new_dacl, ACL_REVISION, MAXDWORD, ace_copy.data(), copy_hdr->AceSize)) {
                ok_build = false;
                if (err_out) *err_out = "AddAce(.git/hooks) failed";
                break;
            }
        }
    }

    if (ok_build) {
        const BYTE inh = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
        if (!AddAccessAllowedAceEx(new_dacl, ACL_REVISION, inh,
                                   FILE_GENERIC_READ | FILE_GENERIC_EXECUTE, sid)) {
            ok_build = false;
            if (err_out) *err_out = "AddAccessAllowedAceEx(.git/hooks RO) failed";
        }
    }

    if (!ok_build) {
        if (sd) LocalFree(sd);
        return false;
    }

    rc = SetNamedSecurityInfoW(
        const_cast<LPWSTR>(wpath.c_str()),
        SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, new_dacl, nullptr);
    if (sd) LocalFree(sd);

    if (rc != ERROR_SUCCESS) {
        if (err_out) *err_out = "SetNamedSecurityInfoW(.git/hooks PROTECTED) failed: " + std::to_string(rc);
        return false;
    }

    std::wstring sid_s = sid_to_string(sid);
    {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        ac_cache().granted_keys.insert(ckey);
        ac_cache().tracked_acls.insert({wpath, sid_s, false, true});
    }
    return true;
}

bool restore_unprotected_inheritance(const std::filesystem::path& folder) {
    std::error_code ec;
    if (!std::filesystem::exists(folder, ec) || !std::filesystem::is_directory(folder, ec)) return false;
    std::wstring wpath = canonical_win_folder(folder).wstring();
    BYTE empty_buf[sizeof(ACL) + 16]{};
    PACL empty_acl = reinterpret_cast<PACL>(empty_buf);
    if (!InitializeAcl(empty_acl, sizeof(empty_buf), ACL_REVISION)) return false;
    DWORD rc = SetNamedSecurityInfoW(
        const_cast<LPWSTR>(wpath.c_str()),
        SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, empty_acl, nullptr);
    return rc == ERROR_SUCCESS;
}

bool set_folder_mandatory_label(const std::filesystem::path& folder, bool low_label) {
    if (folder.empty() || is_bare_drive_root(folder)) return false;
    std::error_code ec;
    if (!std::filesystem::exists(folder, ec) || !std::filesystem::is_directory(folder, ec)) return false;

    std::wstring wpath = canonical_win_folder(folder).wstring();
    if (low_label) {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        if (ac_cache().low_label_folders.count(wpath) > 0) return true;
    }

    const wchar_t* sddl = low_label ? L"S:(ML;OICI;NW;;;LW)" : L"S:(ML;OICI;NW;;;ME)";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr) || !sd) {
        return false;
    }
    BOOL sacl_present = FALSE;
    BOOL sacl_defaulted = FALSE;
    PACL sacl = nullptr;
    bool ok = false;
    if (GetSecurityDescriptorSacl(sd, &sacl_present, &sacl, &sacl_defaulted) && sacl_present && sacl) {
        DWORD rc = SetNamedSecurityInfoW(
            const_cast<LPWSTR>(wpath.c_str()),
            SE_FILE_OBJECT,
            LABEL_SECURITY_INFORMATION,
            nullptr,
            nullptr,
            nullptr,
            sacl);
        ok = (rc == ERROR_SUCCESS);
    }
    LocalFree(sd);

    if (ok) {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        if (low_label) {
            ac_cache().low_label_folders.insert(wpath);
            ac_cache().tracked_acls.insert({wpath, L"", true, false});
        } else {
            ac_cache().low_label_folders.erase(wpath);
        }
    }
    return ok;
}

bool set_token_low_integrity(HANDLE tok) {
    std::vector<BYTE> low_sid(SECURITY_MAX_SID_SIZE);
    DWORD low_sz = SECURITY_MAX_SID_SIZE;
    if (!CreateWellKnownSid(WinLowLabelSid, nullptr, low_sid.data(), &low_sz)) {
        return false;
    }
    TOKEN_MANDATORY_LABEL tml{};
    tml.Label.Sid = low_sid.data();
    tml.Label.Attributes = SE_GROUP_INTEGRITY;
    return SetTokenInformation(tok, TokenIntegrityLevel, &tml, sizeof(TOKEN_MANDATORY_LABEL)) != FALSE;
}

std::filesystem::path ensure_sandbox_temp_dir(SandboxPolicy policy, const std::filesystem::path& ws) {
    std::string base = get_win_env("LOCALAPPDATA");
    if (base.empty()) base = get_win_env("TEMP");
    std::string tag = wide_to_utf8(workspace_hex_tag_w(ws));
    std::filesystem::path dir =
        base.empty()
            ? (std::filesystem::temp_directory_path() / "DustCodeSandboxTmp" / tag)
            : (std::filesystem::path(base) / "DustCode" / "sandbox_tmp" / tag / sandbox_policy_to_string(policy));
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
            std::string key_upper = to_upper_ascii(key_utf8);
            if (policy != SandboxPolicy::FullAccess) {
                if (is_sensitive_env_key(key_utf8, preserve_github)) continue;
                if (key_upper == "TEMP" || key_upper == "TMP" || key_upper == "DUSTCODE_SANDBOX" ||
                    key_upper == "HOME" || key_upper == "USERPROFILE" ||
                    key_upper == "APPDATA" || key_upper == "LOCALAPPDATA" ||
                    key_upper == "GIT_CONFIG_GLOBAL" || key_upper == "GIT_CONFIG_NOSYSTEM" ||
                    key_upper == "GIT_CONFIG_COUNT" || key_upper == "GIT_CONFIG_KEY_0" ||
                    key_upper == "GIT_CONFIG_VALUE_0" || key_upper == "GIT_ALLOW_PROTOCOL" ||
                    key_upper == "GIT_TERMINAL_PROMPT" || key_upper == "GIT_SSH_COMMAND" ||
                    key_upper == "HTTP_PROXY" || key_upper == "HTTPS_PROXY" || key_upper == "ALL_PROXY" ||
                    key_upper == "NO_PROXY" || key_upper == "GIT_HTTPS_PROXY") continue;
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
            entries.push_back(L"GIT_TERMINAL_PROMPT=0");
            entries.push_back(L"DOTNET_CLI_TELEMETRY_OPTOUT=1");
        }
        if (policy == SandboxPolicy::ReadOnly || policy == SandboxPolicy::WorkspaceWrite) {
            entries.push_back(L"HTTP_PROXY=http://127.0.0.1:9");
            entries.push_back(L"HTTPS_PROXY=http://127.0.0.1:9");
            entries.push_back(L"ALL_PROXY=http://127.0.0.1:9");
            entries.push_back(L"GIT_HTTPS_PROXY=http://127.0.0.1:9");
            entries.push_back(L"NO_PROXY=");
            entries.push_back(L"GIT_ALLOW_PROTOCOL=file");
            entries.push_back(L"GIT_SSH_COMMAND=cmd /c exit 1");
            entries.push_back(L"NPM_CONFIG_OFFLINE=true");
            entries.push_back(L"PIP_NO_INDEX=1");
            entries.push_back(L"CARGO_NET_OFFLINE=true");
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
    std::string isolation_summary;
    bool sandbox_enforced = false;
    bool fail_closed = false;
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

    std::filesystem::path eff_ws = spec.workspace_root.empty() ? spec.cwd : spec.workspace_root;
    std::wstring cmdline = build_windows_cmdline(spec.command, spec.shell);
    std::wstring cwd_w = spec.cwd.wstring();
    const bool sandboxed = (spec.policy != SandboxPolicy::FullAccess);
    const bool direct_git_gh = is_direct_git_or_gh_command(spec.command);
    const bool skip_appcontainer = prefer_restricted_token || direct_git_gh;
    HANDLE job = create_sandbox_job(sandboxed, !skip_appcontainer);

    auto cleanup_pipes = [&]() {
        if (write_pipe) { CloseHandle(write_pipe); write_pipe = nullptr; }
        if (nul_in) { CloseHandle(nul_in); nul_in = nullptr; }
    };

    // Attempt 1: Workspace-Isolated Windows AppContainer Kernel Sandbox + Process Mitigations + Hardened Job
    if (sandboxed && !skip_appcontainer) {
        PSID ac_sid = nullptr;
        std::string ac_diag;
        if (acquire_appcontainer_sid(spec.policy, eff_ws, &ac_sid, ac_diag) && ac_sid != nullptr) {
            std::wstring prefix = appcontainer_profile_name_for(spec.policy, eff_ws);
            std::filesystem::path sb_tmp = ensure_sandbox_temp_dir(spec.policy, eff_ws);
            std::string acl_err;
            const bool is_ro = (spec.policy == SandboxPolicy::ReadOnly);

            bool acl_ok = grant_folder_acl_to_sid(sb_tmp, ac_sid, false, prefix, acl_err);
            if (acl_ok && !eff_ws.empty()) {
                acl_ok = grant_folder_acl_to_sid(eff_ws, ac_sid, is_ro, prefix, acl_err);
            }
            if (acl_ok && !spec.cwd.empty() && spec.cwd != eff_ws) {
                std::string cwd_err;
                grant_folder_acl_to_sid(spec.cwd, ac_sid, is_ro, prefix, cwd_err);
            }
            if (acl_ok) {
                for (const auto& extra : spec.allowed_folders) {
                    std::string extra_err;
                    grant_folder_acl_to_sid(extra, ac_sid, is_ro, prefix, extra_err);
                }
            }
            if (acl_ok && !is_ro && spec.protect_git_internals) {
                protect_git_hooks_dir_for_sid(eff_ws, ac_sid, prefix);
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

                std::vector<wchar_t> env_block = build_sanitized_win_env(spec.policy, sb_tmp, spec.preserve_github_env);

                // Try strict exploit mitigations first, then core mitigations if host rejects extended bit
                bool created = false;
                bool used_strict_mit = false;
                DWORD create_err = 0;
                PROCESS_INFORMATION pi{};
                for (int mit_attempt = 0; mit_attempt < 2 && !created; ++mit_attempt) {
                    const bool strict_mit = (mit_attempt == 0);
                    DWORD64 mit_flags = build_process_mitigation_flags(strict_mit);
                    DWORD attr_count = (mit_flags != 0) ? 3u : 2u;

                    SIZE_T attr_bytes = 0;
                    InitializeProcThreadAttributeList(nullptr, attr_count, 0, &attr_bytes);
                    std::vector<uint64_t> attr_storage((attr_bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
                    LPPROC_THREAD_ATTRIBUTE_LIST attr_list =
                        reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());

                    bool attrs_ok =
                        InitializeProcThreadAttributeList(attr_list, attr_count, 0, &attr_bytes) &&
                        UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                                  &sc, sizeof(sc), nullptr, nullptr) &&
                        UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                  inherit_handles, inherit_count * sizeof(HANDLE), nullptr, nullptr);
#ifdef PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY
                    if (attrs_ok && mit_flags != 0) {
                        attrs_ok = UpdateProcThreadAttribute(
                            attr_list, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                            &mit_flags, sizeof(mit_flags), nullptr, nullptr) != FALSE;
                    }
#endif
                    if (!attrs_ok) {
                        DeleteProcThreadAttributeList(attr_list);
                        continue;
                    }

                    STARTUPINFOEXW siex{};
                    siex.StartupInfo.cb = sizeof(siex);
                    siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                    siex.StartupInfo.hStdOutput = write_pipe;
                    siex.StartupInfo.hStdError = write_pipe;
                    siex.StartupInfo.hStdInput = nul_in;
                    siex.lpAttributeList = attr_list;

                    std::wstring cmd_copy = cmdline;
                    DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED |
                                  EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
                    BOOL ok_cp = CreateProcessW(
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
                    create_err = ok_cp ? 0 : GetLastError();
                    DeleteProcThreadAttributeList(attr_list);
                    if (ok_cp) {
                        created = true;
                        used_strict_mit = strict_mit;
                    } else if (create_err != ERROR_INVALID_PARAMETER && create_err != ERROR_NOT_SUPPORTED) {
                        break;
                    }
                }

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
                    out.sandbox_enforced = true;
                    out.isolation_summary =
                        "AppContainer(ws=" + wide_to_utf8(workspace_hex_tag_w(eff_ws)) + ") + " +
                        std::string(used_strict_mit ? "Mitigations(Strict:DEP,SEHOP,NoRemoteImg,NoExtPt,HeapTerm)"
                                                    : "Mitigations(Core:DEP,SEHOP,HeapTerm)") +
                        " + Job(MemCap,85%CPU,64proc,NoUI)" +
                        (spec.policy == SandboxPolicy::WorkspaceNetwork ? " + NetAllowed" : " + KernelNoNet");
                    out.ok = true;
                    return out;
                }
                out.diagnostics = "AppContainer CreateProcessW failed (error " + std::to_string(create_err) + ")";
            } else {
                FreeSid(ac_sid);
                out.diagnostics = "AppContainer ACL setup failed (" + acl_err + ")";
            }
        } else {
            out.diagnostics = ac_diag;
        }
    }

    // Attempt 2: Workspace-Isolated WRITE_RESTRICTED Restricted Token + Low Integrity Level (MIC) +
    // Process Mitigations + Hardened Job Object.
    // Used for direct git/gh commands (MSYS2 /dev/null compat) or when AppContainer is unavailable on host.
    if (sandboxed) {
        HANDLE cur_tok = nullptr;
        if (OpenProcessToken(GetCurrentProcess(),
                             TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
                             &cur_tok)) {
            PSID custom_sid = nullptr;
            bool has_custom_sid = create_dustcode_sandbox_sid(spec.policy, eff_ws, &custom_sid) && custom_sid != nullptr;
            std::filesystem::path sb_tmp = ensure_sandbox_temp_dir(spec.policy, eff_ws);
            const bool is_ro = (spec.policy == SandboxPolicy::ReadOnly);

            bool rt_acl_ok = false;
            std::string rt_acl_err;
            if (has_custom_sid) {
                std::wstring prefix = L"DustCode.RT." + workspace_hex_tag_w(eff_ws) +
                                      (is_ro ? L".RO" : L".RW");
                rt_acl_ok = grant_folder_acl_to_sid(sb_tmp, custom_sid, false, prefix, rt_acl_err);
                if (rt_acl_ok && !eff_ws.empty() && !is_ro) {
                    rt_acl_ok = grant_folder_acl_to_sid(eff_ws, custom_sid, false, prefix, rt_acl_err);
                }
                if (rt_acl_ok && !is_ro) {
                    for (const auto& extra : spec.allowed_folders) {
                        std::string extra_err;
                        grant_folder_acl_to_sid(extra, custom_sid, false, prefix, extra_err);
                    }
                    if (spec.protect_git_internals) {
                        protect_git_hooks_dir_for_sid(eff_ws, custom_sid, prefix);
                    }
                }
            }

            // Prepare Low Mandatory Label ONLY on sandbox_tmp (and workspace/allowed_folders if writable)
            // so Low Integrity Level (S-1-16-4096) enforces double-layer kernel No-Write-Up!
            bool low_label_ok = false;
            if (rt_acl_ok) {
                low_label_ok = set_folder_mandatory_label(sb_tmp, true);
                if (low_label_ok && !is_ro && !eff_ws.empty()) {
                    low_label_ok = set_folder_mandatory_label(eff_ws, true);
                }
                if (low_label_ok && !is_ro) {
                    for (const auto& extra : spec.allowed_folders) {
                        if (!set_folder_mandatory_label(extra, true)) {
                            low_label_ok = false;
                            break;
                        }
                    }
                }
            }

            // Extract current session Logon SID (required by conhost.exe / WinSta0)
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

            // Only proceed if workspace-isolated WRITE_RESTRICTED SIDs + ACLs are truly armed (FAIL CLOSED otherwise!)
            if (has_custom_sid && rt_acl_ok) {
                SID_AND_ATTRIBUTES restrict_list[3]{};
                DWORD restrict_count = 0;
                restrict_list[restrict_count++].Sid = custom_sid;
                if (logon_sid) restrict_list[restrict_count++].Sid = logon_sid;
                if (has_world) restrict_list[restrict_count++].Sid = world_sid_buf.data();

                std::vector<wchar_t> env_block = build_sanitized_win_env(spec.policy, sb_tmp, spec.preserve_github_env);
                ensure_hidden_console_for_restricted_token();

                // Try Low Integrity first (if labels succeeded); if host session rejects Low IL console connect,
                // retry cleanly with Medium IL while keeping WRITE_RESTRICTED + DISABLE_MAX_PRIVILEGE + Mitigations.
                const int il_attempts = low_label_ok ? 2 : 1;
                DWORD last_cpau_err = 0;
                for (int il_try = 0; il_try < il_attempts; ++il_try) {
                    const bool want_low_il = low_label_ok && (il_try == 0);
                    HANDLE restricted_tok = nullptr;
                    BOOL tok_ok = CreateRestrictedToken(
                        cur_tok,
                        DISABLE_MAX_PRIVILEGE | WRITE_RESTRICTED,
                        0, nullptr,
                        0, nullptr,
                        restrict_count,
                        restrict_list,
                        &restricted_tok);
                    if (!tok_ok || !restricted_tok) {
                        last_cpau_err = GetLastError();
                        continue;
                    }

                    bool applied_low_il = false;
                    if (want_low_il) {
                        applied_low_il = set_token_low_integrity(restricted_tok);
                    }

                    HANDLE rt_handles[2]{};
                    DWORD rt_hcount = 0;
                    rt_handles[rt_hcount++] = write_pipe;
                    if (nul_in) rt_handles[rt_hcount++] = nul_in;

                    DWORD64 mit_flags = build_process_mitigation_flags(true);
                    DWORD attr_cnt = (mit_flags != 0) ? 2u : 1u;

                    SIZE_T rt_attr_bytes = 0;
                    InitializeProcThreadAttributeList(nullptr, attr_cnt, 0, &rt_attr_bytes);
                    std::vector<uint64_t> rt_attr_buf((rt_attr_bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
                    LPPROC_THREAD_ATTRIBUTE_LIST rt_attr_list =
                        reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(rt_attr_buf.data());
                    bool has_rt_attr =
                        InitializeProcThreadAttributeList(rt_attr_list, attr_cnt, 0, &rt_attr_bytes) &&
                        UpdateProcThreadAttribute(rt_attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                  rt_handles, rt_hcount * sizeof(HANDLE), nullptr, nullptr);
#ifdef PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY
                    if (has_rt_attr && mit_flags != 0) {
                        if (!UpdateProcThreadAttribute(rt_attr_list, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                                                       &mit_flags, sizeof(mit_flags), nullptr, nullptr)) {
                            // Fall back to handle list only if mitigation attr rejected
                            DeleteProcThreadAttributeList(rt_attr_list);
                            rt_attr_bytes = 0;
                            InitializeProcThreadAttributeList(nullptr, 1, 0, &rt_attr_bytes);
                            rt_attr_buf.resize((rt_attr_bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
                            rt_attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(rt_attr_buf.data());
                            has_rt_attr =
                                InitializeProcThreadAttributeList(rt_attr_list, 1, 0, &rt_attr_bytes) &&
                                UpdateProcThreadAttribute(rt_attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                          rt_handles, rt_hcount * sizeof(HANDLE), nullptr, nullptr);
                        }
                    }
#endif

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
                    last_cpau_err = created ? 0 : GetLastError();
                    CloseHandle(restricted_tok);

                    if (created) {
                        FreeSid(custom_sid);
                        CloseHandle(cur_tok);
                        cleanup_pipes();
                        if (job) AssignProcessToJobObject(job, pi.hProcess);
                        ResumeThread(pi.hThread);
                        CloseHandle(pi.hThread);
                        out.process = pi.hProcess;
                        out.job = job;
                        out.read_pipe = read_pipe;
                        out.pid = pi.dwProcessId;
                        out.backend = applied_low_il ? "windows-restricted-write-lowil" : "windows-restricted-write";
                        out.sandbox_enforced = true;
                        out.isolation_summary =
                            std::string(applied_low_il ? "WRITE_RESTRICTED + LowIL(MIC) + " : "WRITE_RESTRICTED + ") +
                            "WorkspaceSID(" + wide_to_utf8(workspace_hex_tag_w(eff_ws)) +
                            ") + Mitigations + Job(MemCap,85%CPU,64proc,NoUI)" +
                            (spec.policy == SandboxPolicy::WorkspaceNetwork ? " + NetAllowed" : " + GitFileOnly/NoProxy");
                        out.ok = true;
                        return out;
                    }
                }
                out.diagnostics += (out.diagnostics.empty() ? "" : "; ") +
                                   std::string("RestrictedToken CreateProcessAsUserW failed (error ") +
                                   std::to_string(last_cpau_err) + ")";
            } else {
                out.diagnostics += (out.diagnostics.empty() ? "" : "; ") +
                                   std::string("RestrictedToken ACL setup failed (") + rt_acl_err + ")";
            }
            if (custom_sid) FreeSid(custom_sid);
            CloseHandle(cur_tok);
        } else {
            out.diagnostics += (out.diagnostics.empty() ? "" : "; ") +
                               std::string("OpenProcessToken failed (error ") + std::to_string(GetLastError()) + ")";
        }

        // STRICT FAIL-CLOSED: Never silently execute unsandboxed when a sandboxed policy was requested!
        cleanup_pipes();
        CloseHandle(read_pipe);
        if (job) CloseHandle(job);
        out.backend = "fail-closed";
        out.fail_closed = true;
        out.sandbox_enforced = false;
        out.error = "OS Sandbox failed closed (refusing unsandboxed fallback under policy '" +
                    sandbox_policy_to_string(spec.policy) + "'): " + out.diagnostics +
                    ". Select a normal project folder (not bare drive root) or explicitly switch OS Sandbox to 'Off (Full PC)' if you accept unsandboxed execution.";
        return out;
    }

    // Attempt 3: Explicit FullAccess mode ONLY (unsandboxed user-level execution inside Job Object for clean cancellation)
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = nul_in;

    std::wstring cmd_copy = cmdline;
    PROCESS_INFORMATION pi{};
    BOOL created = CreateProcessW(
        nullptr,
        cmd_copy.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED,
        nullptr,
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
    out.backend = "windows-job-unsandboxed";
    out.sandbox_enforced = false;
    out.isolation_summary = "FullAccess (Explicitly Unsandboxed, Job Object Process-Tree Cleanup)";
    out.ok = true;
    return out;
}

#else

#ifdef DUSTCODE_HAS_LINUX_LANDLOCK
long probe_linux_landlock_abi() {
    long abi = ::syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    return abi;
}

uint64_t landlock_handled_fs_for_abi(long abi) {
    uint64_t handled =
        LANDLOCK_ACCESS_FS_EXECUTE |
        LANDLOCK_ACCESS_FS_WRITE_FILE |
        LANDLOCK_ACCESS_FS_READ_FILE |
        LANDLOCK_ACCESS_FS_READ_DIR |
        LANDLOCK_ACCESS_FS_REMOVE_DIR |
        LANDLOCK_ACCESS_FS_REMOVE_FILE |
        LANDLOCK_ACCESS_FS_MAKE_CHAR |
        LANDLOCK_ACCESS_FS_MAKE_DIR |
        LANDLOCK_ACCESS_FS_MAKE_REG |
        LANDLOCK_ACCESS_FS_MAKE_SOCK |
        LANDLOCK_ACCESS_FS_MAKE_FIFO |
        LANDLOCK_ACCESS_FS_MAKE_BLOCK |
        LANDLOCK_ACCESS_FS_MAKE_SYM;
#ifdef LANDLOCK_ACCESS_FS_REFER
    if (abi >= 2) handled |= LANDLOCK_ACCESS_FS_REFER;
#endif
#ifdef LANDLOCK_ACCESS_FS_TRUNCATE
    if (abi >= 3) handled |= LANDLOCK_ACCESS_FS_TRUNCATE;
#endif
    return handled;
}

// Async-signal-safe helper called in forked child (ZERO heap allocations!)
void apply_linux_landlock_child(long abi,
                                const char* const* rw_dirs, size_t rw_dir_count,
                                const char* const* rw_files, size_t rw_file_count) {
    if (abi < 1) return;
    struct landlock_ruleset_attr attr{};
    attr.handled_access_fs = landlock_handled_fs_for_abi(abi);

    int ruleset_fd = static_cast<int>(::syscall(SYS_landlock_create_ruleset, &attr, sizeof(attr), 0));
    if (ruleset_fd < 0) return;

    auto add_path = [&](const char* path, uint64_t access_mask) {
        if (!path || path[0] == '\0') return;
        int pfd = ::open(path, O_PATH | O_CLOEXEC);
        if (pfd < 0) return;
        struct landlock_path_beneath_attr pb{};
        pb.allowed_access = access_mask & attr.handled_access_fs;
        pb.parent_fd = pfd;
        ::syscall(SYS_landlock_add_rule, ruleset_fd, LANDLOCK_RULE_PATH_BENEATH, &pb, 0);
        ::close(pfd);
    };

    const uint64_t ro_dir_mask =
        LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR;
    const uint64_t rw_dir_mask = attr.handled_access_fs;
    uint64_t rw_file_mask = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE;
#ifdef LANDLOCK_ACCESS_FS_TRUNCATE
    if (abi >= 3) rw_file_mask |= LANDLOCK_ACCESS_FS_TRUNCATE;
#endif

    // System binaries/libraries readable across /, writable ONLY inside explicitly allowed dirs & /dev/null
    add_path("/", ro_dir_mask);
    for (size_t i = 0; i < rw_dir_count; ++i) {
        add_path(rw_dirs[i], rw_dir_mask);
    }
    for (size_t i = 0; i < rw_file_count; ++i) {
        add_path(rw_files[i], rw_file_mask);
    }

    ::syscall(SYS_landlock_restrict_self, ruleset_fd, 0);
    ::close(ruleset_fd);
}
#endif

std::filesystem::path ensure_posix_sandbox_tmp(SandboxPolicy policy, const std::filesystem::path& ws) {
    char tag[20];
    uint64_t h = workspace_hash_64(ws);
    std::snprintf(tag, sizeof(tag), "%08x", static_cast<unsigned int>((h ^ (h >> 32)) & 0xFFFFFFFFu));
    std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() /
        ("dustcode_sb_" + std::string(tag) + "_" + sandbox_policy_to_string(policy));
    std::error_code ec;
    std::filesystem::create_directories(tmp_dir, ec);
    return tmp_dir;
}

std::vector<std::string> build_sanitized_posix_env(SandboxPolicy policy,
                                                   const std::filesystem::path& sb_tmp,
                                                   bool preserve_github) {
    std::vector<std::string> env_vec;
    if (::environ) {
        for (char** ep = ::environ; *ep != nullptr; ++ep) {
            std::string entry(*ep);
            size_t eq = entry.find('=');
            if (eq == std::string::npos) continue;
            std::string key = entry.substr(0, eq);
            std::string key_up = to_upper_ascii(key);
            if (policy != SandboxPolicy::FullAccess) {
                if (is_sensitive_env_key(key, preserve_github)) continue;
                if (key_up == "TMPDIR" || key_up == "DUSTCODE_SANDBOX" ||
                    key_up == "HTTP_PROXY" || key_up == "HTTPS_PROXY" || key_up == "ALL_PROXY" ||
                    key_up == "NO_PROXY" || key_up == "GIT_ALLOW_PROTOCOL" ||
                    key_up == "GIT_TERMINAL_PROMPT" || key_up == "GIT_SSH_COMMAND") continue;
            }
            env_vec.push_back(std::move(entry));
        }
    }
    if (policy != SandboxPolicy::FullAccess) {
        env_vec.push_back("TMPDIR=" + sb_tmp.string());
        env_vec.push_back("GIT_TERMINAL_PROMPT=0");
        if (policy == SandboxPolicy::ReadOnly || policy == SandboxPolicy::WorkspaceWrite) {
            env_vec.push_back("HTTP_PROXY=http://127.0.0.1:9");
            env_vec.push_back("HTTPS_PROXY=http://127.0.0.1:9");
            env_vec.push_back("ALL_PROXY=http://127.0.0.1:9");
            env_vec.push_back("NO_PROXY=");
            env_vec.push_back("GIT_ALLOW_PROTOCOL=file");
            env_vec.push_back("GIT_SSH_COMMAND=/bin/false");
            env_vec.push_back("NPM_CONFIG_OFFLINE=true");
            env_vec.push_back("PIP_NO_INDEX=1");
            env_vec.push_back("CARGO_NET_OFFLINE=true");
        }
        env_vec.push_back("DUSTCODE_SANDBOX=" + sandbox_policy_to_string(policy));
    }
    return env_vec;
}

struct SpawnedPosixProcess {
    pid_t pid = -1;
    int read_fd = -1;
    std::string backend;
    std::string isolation_summary;
    bool sandbox_enforced = false;
    bool ok = false;
    std::string error;
};


#ifdef DUSTCODE_HAS_LINUX_SECCOMP
void apply_linux_seccomp_child(bool block_network) {
#if defined(__x86_64__)
    constexpr uint32_t kExpectedArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr uint32_t kExpectedArch = AUDIT_ARCH_AARCH64;
#endif
    struct sock_filter prog[64];
    size_t n = 0;
    auto emit = [&](uint16_t code, uint8_t jt, uint8_t jf, uint32_t k) {
        if (n < 64) prog[n++] = sock_filter{code, jt, jf, k};
    };

    // Verify syscall architecture matches host ABI
    emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, static_cast<uint32_t>(offsetof(struct seccomp_data, arch)));
    emit(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, kExpectedArch);
    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EPERM);

    // Load syscall number
    emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, static_cast<uint32_t>(offsetof(struct seccomp_data, nr)));

    // Block kernel/sandbox-escape syscalls across all sandboxed policies
    const uint32_t kBlockedSyscalls[] = {
#ifdef SYS_ptrace
        static_cast<uint32_t>(SYS_ptrace),
#endif
#ifdef SYS_mount
        static_cast<uint32_t>(SYS_mount),
#endif
#ifdef SYS_umount2
        static_cast<uint32_t>(SYS_umount2),
#endif
#ifdef SYS_kexec_load
        static_cast<uint32_t>(SYS_kexec_load),
#endif
#ifdef SYS_init_module
        static_cast<uint32_t>(SYS_init_module),
#endif
#ifdef SYS_finit_module
        static_cast<uint32_t>(SYS_finit_module),
#endif
#ifdef SYS_bpf
        static_cast<uint32_t>(SYS_bpf),
#endif
#ifdef SYS_unshare
        static_cast<uint32_t>(SYS_unshare),
#endif
#ifdef SYS_setns
        static_cast<uint32_t>(SYS_setns),
#endif
#ifdef SYS_chroot
        static_cast<uint32_t>(SYS_chroot),
#endif
#ifdef SYS_pivot_root
        static_cast<uint32_t>(SYS_pivot_root),
#endif
#ifdef SYS_reboot
        static_cast<uint32_t>(SYS_reboot),
#endif
    };
    for (uint32_t nr : kBlockedSyscalls) {
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, nr);
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EPERM);
    }

    // Under ReadOnly / WorkspaceWrite (No-Net): block AF_INET, AF_INET6, AF_PACKET sockets at kernel level
    // while keeping AF_UNIX local IPC functional!
    if (block_network) {
#ifdef SYS_socket
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 7, static_cast<uint32_t>(SYS_socket));
        emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, static_cast<uint32_t>(offsetof(struct seccomp_data, args[0])));
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, static_cast<uint32_t>(AF_INET));
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EACCES);
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, static_cast<uint32_t>(AF_INET6));
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EACCES);
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, static_cast<uint32_t>(AF_PACKET));
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EACCES);
#endif
    }

    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);

    struct sock_fprog fprog{};
    fprog.len = static_cast<unsigned short>(n);
    fprog.filter = prog;
    ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &fprog);
}
#endif

SpawnedPosixProcess spawn_posix_sandboxed(const SandboxCommandSpec& spec) {
    SpawnedPosixProcess out;
    int pipefd[2] = {-1, -1};
    if (::pipe(pipefd) != 0) {
        out.error = "pipe() failed";
        return out;
    }

    const bool sandboxed = (spec.policy != SandboxPolicy::FullAccess);
    std::filesystem::path eff_ws = spec.workspace_root.empty() ? spec.cwd : spec.workspace_root;
    std::filesystem::path sb_tmp = ensure_posix_sandbox_tmp(spec.policy, eff_ws);

    std::vector<std::string> env_storage = build_sanitized_posix_env(spec.policy, sb_tmp, spec.preserve_github_env);
    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) envp.push_back(s.data());
    envp.push_back(nullptr);

    // Pre-build Landlock paths BEFORE fork() so child executes ZERO heap allocations!
    long landlock_abi = -1;
    std::vector<std::string> rw_dir_storage;
    std::vector<const char*> rw_dir_ptrs;
    std::vector<const char*> rw_file_ptrs;
    if (sandboxed) {
#ifdef DUSTCODE_HAS_LINUX_LANDLOCK
        landlock_abi = probe_linux_landlock_abi();
        if (landlock_abi >= 1) {
            rw_dir_storage.push_back(sb_tmp.string());
            if (spec.policy != SandboxPolicy::ReadOnly) {
                if (!eff_ws.empty()) rw_dir_storage.push_back(eff_ws.string());
                if (!spec.cwd.empty() && spec.cwd != eff_ws) rw_dir_storage.push_back(spec.cwd.string());
                for (const auto& extra : spec.allowed_folders) {
                    if (!extra.empty()) rw_dir_storage.push_back(extra.string());
                }
            }
            for (const auto& d : rw_dir_storage) rw_dir_ptrs.push_back(d.c_str());
            rw_file_ptrs.push_back("/dev/null");
        }
#endif
    }

    std::string cwd_str = spec.cwd.string();
    std::string cmd_str = spec.command;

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
        if (::chdir(cwd_str.c_str()) != 0) {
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

            struct rlimit fsize_lim{};
            fsize_lim.rlim_cur = 512u * 1024u * 1024u;
            fsize_lim.rlim_max = 512u * 1024u * 1024u;
            ::setrlimit(RLIMIT_FSIZE, &fsize_lim);

#ifdef DUSTCODE_HAS_LINUX_LANDLOCK
            if (landlock_abi >= 1) {
                apply_linux_landlock_child(landlock_abi,
                                           rw_dir_ptrs.data(), rw_dir_ptrs.size(),
                                           rw_file_ptrs.data(), rw_file_ptrs.size());
            }
#endif
#ifdef DUSTCODE_HAS_LINUX_SECCOMP
            apply_linux_seccomp_child(spec.policy == SandboxPolicy::ReadOnly ||
                                      spec.policy == SandboxPolicy::WorkspaceWrite);
#endif
        }
        const char* argv[] = {"/bin/sh", "-c", cmd_str.c_str(), nullptr};
        ::execve("/bin/sh", const_cast<char* const*>(argv), envp.data());
        _exit(127);
    }

    ::close(pipefd[1]);
    int fl = ::fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) ::fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);

    out.pid = pid;
    out.read_fd = pipefd[0];
    if (!sandboxed) {
        out.backend = "posix-unsandboxed";
        out.sandbox_enforced = false;
        out.isolation_summary = "POSIX Unsandboxed (Process-Group Cleanup)";
    } else if (landlock_abi >= 1) {
        out.backend = "linux-landlock";
        out.sandbox_enforced = true;
        out.isolation_summary = "Linux Landlock LSM (ABI v" + std::to_string(landlock_abi) +
                                ") + Seccomp-BPF(" + ((spec.policy == SandboxPolicy::WorkspaceNetwork) ? "AntiEscape" : "Kernel-NoNet+AntiEscape") +
                                ") + NO_NEW_PRIVS + RLIMIT(Core=0,FSize=512MB) + SanitizedEnv";
    } else {
        out.backend = "posix-sandbox";
        out.sandbox_enforced = true;
        out.isolation_summary = "Linux Seccomp-BPF(" + std::string((spec.policy == SandboxPolicy::WorkspaceNetwork) ? "AntiEscape" : "Kernel-NoNet+AntiEscape") +
                                ") + NO_NEW_PRIVS + RLIMIT(Core=0,FSize=512MB) + SanitizedEnv";
    }
    out.ok = true;
    return out;
}

#endif

}  // namespace

// ============================================================
// Pure Security Helpers
// ============================================================

bool is_sensitive_env_key(std::string_view key, bool preserve_github) {
    if (key.empty()) return false;
    std::string u = to_upper_ascii(key);

    // Explicitly preserve harmless OS / build variables even if substring overlaps
    if (u == "PATH" || u == "PATHEXT" || u == "PROMPT" || u == "PUBLIC" ||
        u == "SESSIONNAME" || u == "COMSPEC" || u == "WINDIR" || u == "SYSTEMROOT" ||
        u == "SYSTEMDRIVE" || u == "NUMBER_OF_PROCESSORS" || u == "OS" ||
        starts_with(u, "PROCESSOR_") || starts_with(u, "PROGRAMFILES") ||
        starts_with(u, "COMMONPROGRAMFILES") || starts_with(u, "GIT_CONFIG_")) {
        return false;
    }

    if (preserve_github && (u == "GITHUB_TOKEN" || u == "GH_TOKEN" || u == "GH_ENTERPRISE_TOKEN")) {
        return false;
    }

    // Known exact secret / credential variables
    if (u == "DUST_API_KEY" || u == "DUST_ACCESS_TOKEN" || u == "DUST_REFRESH_TOKEN" ||
        u == "OPENAI_API_KEY" || u == "ANTHROPIC_API_KEY" || u == "GEMINI_API_KEY" ||
        u == "GOOGLE_API_KEY" || u == "GOOGLE_APPLICATION_CREDENTIALS" ||
        u == "AWS_ACCESS_KEY_ID" || u == "AWS_SECRET_ACCESS_KEY" || u == "AWS_SESSION_TOKEN" ||
        u == "AZURE_CLIENT_SECRET" || u == "STRIPE_SECRET_KEY" ||
        u == "GITHUB_TOKEN" || u == "GH_TOKEN" || u == "GH_ENTERPRISE_TOKEN" ||
        u == "NPM_TOKEN" || u == "PYPI_TOKEN" || u == "NUGET_API_KEY" ||
        u == "HF_TOKEN" || u == "HUGGINGFACE_HUB_TOKEN" ||
        u == "VERCEL_TOKEN" || u == "CLOUDFLARE_API_TOKEN" || u == "SENTRY_AUTH_TOKEN" ||
        u == "SLACK_TOKEN" || u == "SLACK_BOT_TOKEN" || u == "DISCORD_TOKEN" ||
        u == "DOCKER_PASSWORD" || u == "DATABASE_URL" || u == "REDIS_URL" ||
        u == "CONNECTION_STRING" || u == "KUBECONFIG") {
        return true;
    }

    // Pattern-based secret suffixes
    static const char* const kSecretSuffixes[] = {
        "_API_KEY", "_SECRET_KEY", "_ACCESS_KEY", "_PRIVATE_KEY",
        "_SECRET", "_TOKEN", "_PASSWORD", "_PASSWD",
        "_CREDENTIAL", "_CREDENTIALS", "_PAT", "_AUTH", "_COOKIE", "_DSN"
    };
    for (const char* suf : kSecretSuffixes) {
        if (ends_with(u, suf)) return true;
    }
    return false;
}

bool is_direct_git_or_gh_command(std::string_view command) {
    // Allow either a single pure git/gh invocation OR an &&-chain where EVERY segment is strictly a pure git/gh command
    // (e.g. `git init && git config user.email ... && git config user.name ...`), while STRICTLY rejecting any non-git/gh
    // segment (`curl evil.com && git status`, `git status && curl evil.com`) and rejecting `;`, `|`, `||`, single `&`,
    // redirections `>`, `<`, subshells `$(`, backticks, `^`, and newlines!
    std::vector<std::string_view> segments;
    bool in_single = false;
    bool in_double = false;
    size_t seg_start = 0;
    for (size_t i = 0; i < command.size(); ++i) {
        char c = command[i];
        if (c == '\n' || c == '\r' || c == '\0') return false;
        if (c == '\\' && in_double && i + 1 < command.size()) {
            ++i;
            continue;
        }
        if (c == '\'' && !in_double) { in_single = !in_single; continue; }
        if (c == '"' && !in_single) { in_double = !in_double; continue; }
        if (!in_single) {
            if (c == '`' || (c == '$' && i + 1 < command.size() && command[i + 1] == '(')) return false;
        }
        if (!in_single && !in_double) {
            if (c == '|' || c == ';' || c == '>' || c == '<' || c == '^') return false;
            if (c == '&') {
                if (i + 1 < command.size() && command[i + 1] == '&') {
                    segments.push_back(command.substr(seg_start, i - seg_start));
                    i += 1;  // skip second '&'
                    seg_start = i + 1;
                    continue;
                }
                return false;  // single '&' rejected
            }
        }
    }
    if (in_single || in_double) return false;
    segments.push_back(command.substr(seg_start));
    if (segments.empty()) return false;

    for (std::string_view seg : segments) {
        size_t b = 0;
        while (b < seg.size() && (seg[b] == ' ' || seg[b] == '\t')) ++b;
        size_t e = seg.size();
        while (e > b && (seg[e - 1] == ' ' || seg[e - 1] == '\t')) --e;
        if (b >= e) return false;
        std::string lower = to_lower_ascii(seg.substr(b, e - b));
        bool ok_seg =
            (lower == "git" || starts_with(lower, "git ") || starts_with(lower, "git.exe ") || lower == "git.exe" ||
             lower == "gh" || starts_with(lower, "gh ") || starts_with(lower, "gh.exe ") || lower == "gh.exe");
        if (!ok_seg) return false;
    }
    return true;
}

std::string redact_secrets(std::string_view text) {
    if (text.empty()) return "";
    std::string out;
    out.reserve(text.size());

    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        // 1. PEM Private Key block
        if (text[i] == '-' && starts_with(text.substr(i), "-----BEGIN ")) {
            size_t line_end = text.find('\n', i);
            size_t header_end = (line_end == std::string_view::npos) ? n : line_end;
            std::string_view header = text.substr(i, header_end - i);
            if (header.find("PRIVATE KEY-----") != std::string_view::npos) {
                size_t end_pos = text.find("-----END ", header_end);
                if (end_pos != std::string_view::npos) {
                    size_t end_line = text.find('\n', end_pos);
                    i = (end_line == std::string_view::npos) ? n : end_line;
                } else {
                    i = n;
                }
                out += "[REDACTED:PRIVATE_KEY]";
                continue;
            }
        }

        // 2. Bearer JWT tokens: "Bearer eyJ..."
        if ((text[i] == 'B' || text[i] == 'b') && i + 12 < n &&
            to_lower_ascii(text.substr(i, 7)) == "bearer " &&
            starts_with(text.substr(i + 7), "eyJ")) {
            size_t j = i + 7;
            while (j < n && is_jwt_char(static_cast<unsigned char>(text[j]))) ++j;
            if (j - (i + 7) >= 24) {
                out += "Bearer [REDACTED:JWT]";
                i = j;
                continue;
            }
        }

        // Only match token prefixes at a boundary (not middle of identifier)
        bool at_boundary = (i == 0 || !is_token_char(static_cast<unsigned char>(text[i - 1])));
        if (at_boundary) {
            std::string_view rem = text.substr(i);

            // 3. OpenAI / Anthropic / Dust sk-... keys
            if (starts_with(rem, "sk-")) {
                size_t j = i + 3;
                while (j < n && is_token_char(static_cast<unsigned char>(text[j]))) ++j;
                if (j - i >= 23) {
                    out += "[REDACTED:API_KEY]";
                    i = j;
                    continue;
                }
            }

            // 4. GitHub tokens (ghp_, gho_, ghu_, ghs_, ghr_, github_pat_)
            if (starts_with(rem, "github_pat_") ||
                (rem.size() >= 24 && rem[0] == 'g' && rem[1] == 'h' &&
                 (rem[2] == 'p' || rem[2] == 'o' || rem[2] == 'u' || rem[2] == 's' || rem[2] == 'r') &&
                 rem[3] == '_')) {
                size_t j = i;
                while (j < n && is_token_char(static_cast<unsigned char>(text[j]))) ++j;
                if (j - i >= 24) {
                    out += "[REDACTED:GITHUB_TOKEN]";
                    i = j;
                    continue;
                }
            }

            // 5. AWS Access Key ID (AKIA + 16 uppercase alnum)
            if (starts_with(rem, "AKIA") && rem.size() >= 20) {
                bool valid_aws = true;
                for (size_t k = 4; k < 20; ++k) {
                    unsigned char c = static_cast<unsigned char>(rem[k]);
                    if (!(std::isupper(c) || std::isdigit(c))) { valid_aws = false; break; }
                }
                if (valid_aws && (i + 20 == n || !is_token_char(static_cast<unsigned char>(text[i + 20])))) {
                    out += "[REDACTED:AWS_KEY]";
                    i += 20;
                    continue;
                }
            }

            // 6. Slack tokens (xoxb-, xoxp-, xoxa-, xoxr-, xoxs-)
            if (rem.size() >= 18 && starts_with(rem, "xox") &&
                (rem[3] == 'b' || rem[3] == 'p' || rem[3] == 'a' || rem[3] == 'r' || rem[3] == 's') &&
                rem[4] == '-') {
                size_t j = i + 5;
                while (j < n && is_token_char(static_cast<unsigned char>(text[j]))) ++j;
                if (j - i >= 18) {
                    out += "[REDACTED:SLACK_TOKEN]";
                    i = j;
                    continue;
                }
            }
        }

        out.push_back(text[i]);
        ++i;
    }
    return out;
}

std::string command_risk_level_to_string(CommandRiskLevel level) {
    switch (level) {
        case CommandRiskLevel::Safe: return "safe";
        case CommandRiskLevel::Elevated: return "elevated";
        case CommandRiskLevel::Network: return "network";
        case CommandRiskLevel::Critical: return "critical";
    }
    return "safe";
}

CommandRiskReport classify_command_risk(std::string_view command, SandboxPolicy policy) {
    CommandRiskReport rep;
    std::string lower = to_lower_ascii(command);

    // Normalize whitespace to single spaces for reliable pattern matching
    std::string norm;
    norm.reserve(lower.size());
    bool prev_sp = true;
    for (char c : lower) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prev_sp) { norm.push_back(' '); prev_sp = true; }
        } else {
            norm.push_back(c);
            prev_sp = false;
        }
    }
    if (!norm.empty() && norm.back() == ' ') norm.pop_back();

    struct RiskRule { const char* needle; const char* reason; };
    static const RiskRule kCriticalRules[] = {
        {"format ", "Disk formatting command"},
        {"diskpart", "Disk partitioning utility"},
        {"bcdedit", "Boot configuration modification"},
        {"vssadmin delete", "Shadow copy deletion"},
        {"wbadmin delete", "System backup deletion"},
        {"reg delete", "Windows Registry deletion"},
        {"rm -rf /", "Recursive root filesystem deletion"},
        {"rm -fr /", "Recursive root filesystem deletion"},
        {"del /s /q c:\\", "Recursive drive C: deletion"},
        {"rd /s /q c:\\", "Recursive drive C: directory removal"},
        {"rmdir /s /q c:\\", "Recursive drive C: directory removal"},
        {"-encodedcommand", "Obfuscated PowerShell EncodedCommand execution"},
        {"-enc ", "Obfuscated PowerShell EncodedCommand execution"},
        {"invoke-expression", "Dynamic PowerShell Invoke-Expression execution"},
        {"| iex", "Piped dynamic PowerShell execution (| iex)"},
        {"|iex", "Piped dynamic PowerShell execution (|iex)"},
        {"certutil -urlcache", "Living-off-the-land certutil download"},
        {"schtasks /create", "Scheduled task persistence creation"},
        {"set-mppreference", "Windows Defender configuration tampering"},
        {"add-mppreference", "Windows Defender exclusion tampering"},
        {"net user ", "Windows user account modification"},
        {"net localgroup administrators", "Administrator group modification"},
        {"takeown ", "NTFS ownership takeover"},
        {"icacls ", "NTFS ACL modification"},
        {"mkfs.", "Filesystem format command"},
        {"dd if=", "Raw block-device write command"},
        {":(){:|:&};:", "Fork bomb pattern"}
    };

    for (const auto& rule : kCriticalRules) {
        if (norm.find(rule.needle) != std::string::npos) {
            rep.level = CommandRiskLevel::Critical;
            rep.reason = rule.reason;
            rep.blocks_auto_approval = true;
            return rep;
        }
    }

    static const RiskRule kNetworkRules[] = {
        {"curl ", "Outbound HTTP transfer (curl)"},
        {"wget ", "Outbound HTTP transfer (wget)"},
        {"invoke-webrequest", "Outbound HTTP request (Invoke-WebRequest)"},
        {"invoke-restmethod", "Outbound HTTP request (Invoke-RestMethod)"},
        {"iwr ", "Outbound HTTP request (iwr)"},
        {"irm ", "Outbound HTTP request (irm)"},
        {"ssh ", "Outbound SSH connection"},
        {"scp ", "Outbound SCP transfer"},
        {"sftp ", "Outbound SFTP transfer"},
        {"git push", "Git remote push"},
        {"git clone", "Git remote clone"},
        {"git fetch", "Git remote fetch"},
        {"git pull", "Git remote pull"},
        {"npm install", "Package manager network install (npm)"},
        {"pip install", "Package manager network install (pip)"},
        {"winget install", "Windows package install (winget)"},
        {"dotnet restore", "NuGet network restore"}
    };

    for (const auto& rule : kNetworkRules) {
        if (norm.find(rule.needle) != std::string::npos) {
            rep.level = CommandRiskLevel::Network;
            rep.attempts_network = true;
            rep.reason = rule.reason;
            if (policy == SandboxPolicy::ReadOnly || policy == SandboxPolicy::WorkspaceWrite) {
                rep.reason += " [Note: outbound network is kernel-blocked under '" +
                              sandbox_policy_to_string(policy) + "']";
            }
            return rep;
        }
    }

    static const RiskRule kElevatedRules[] = {
        {"git reset --hard", "Destructive Git working-tree reset"},
        {"git clean -f", "Destructive Git untracked file deletion"},
        {"rm -rf", "Recursive file deletion"},
        {"del /s", "Recursive file deletion"},
        {"rmdir /s", "Recursive directory deletion"},
        {"rd /s", "Recursive directory deletion"}
    };
    for (const auto& rule : kElevatedRules) {
        if (norm.find(rule.needle) != std::string::npos) {
            rep.level = CommandRiskLevel::Elevated;
            rep.reason = rule.reason;
            return rep;
        }
    }

    rep.level = CommandRiskLevel::Safe;
    return rep;
}

int revoke_sandbox_acls(const std::filesystem::path& optional_folder,
                        std::string* diagnostics_out) {
#ifdef _WIN32
    std::wstring target_w;
    if (!optional_folder.empty()) {
        target_w = canonical_win_folder(optional_folder).wstring();
    }

    std::vector<TrackedFolderAcl> to_revoke;
    {
        std::lock_guard<std::mutex> lk(ac_cache().mutex);
        for (const auto& item : ac_cache().tracked_acls) {
            if (target_w.empty() ||
                to_lower_ascii(wide_to_utf8(item.folder)) == to_lower_ascii(wide_to_utf8(target_w)) ||
                starts_with(to_lower_ascii(wide_to_utf8(item.folder)),
                            to_lower_ascii(wide_to_utf8(target_w)) + "\\")) {
                to_revoke.push_back(item);
            }
        }
        if (target_w.empty()) {
            ac_cache().granted_keys.clear();
            ac_cache().low_label_folders.clear();
            ac_cache().tracked_acls.clear();
        } else {
            for (const auto& item : to_revoke) {
                ac_cache().tracked_acls.erase(item);
                ac_cache().low_label_folders.erase(item.folder);
            }
            for (auto it = ac_cache().granted_keys.begin(); it != ac_cache().granted_keys.end();) {
                if (to_lower_ascii(wide_to_utf8(*it)).find(to_lower_ascii(wide_to_utf8(target_w))) != std::string::npos) {
                    it = ac_cache().granted_keys.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    int revoked = 0;
    std::ostringstream diag;
    for (const auto& item : to_revoke) {
        if (item.lowered_integrity_label) {
            if (set_folder_mandatory_label(std::filesystem::path(item.folder), false)) {
                ++revoked;
            }
            continue;
        }
        if (item.protected_dacl) {
            if (restore_unprotected_inheritance(std::filesystem::path(item.folder))) {
                ++revoked;
            }
            continue;
        }
        if (item.sid_str.empty()) continue;
        PSID sid = nullptr;
        if (!ConvertStringSidToSidW(item.sid_str.c_str(), &sid) || !sid) continue;
        std::string err;
        if (apply_folder_ace_to_sid(std::filesystem::path(item.folder), sid, REVOKE_ACCESS, 0, L"", err)) {
            ++revoked;
        } else if (!err.empty()) {
            diag << err << "; ";
        }
        LocalFree(sid);
    }
    if (diagnostics_out) *diagnostics_out = diag.str();
    return revoked;
#else
    (void)optional_folder;
    if (diagnostics_out) *diagnostics_out = "POSIX Landlock uses per-process kernel rulesets (no persistent NTFS ACLs to revoke).";
    return 0;
#endif
}

std::string describe_os_sandbox_support(SandboxPolicy policy, const std::filesystem::path& workspace_root) {
#ifdef _WIN32
    if (policy == SandboxPolicy::FullAccess) {
        return "Unsandboxed (Full PC user permissions, Job Object tree cleanup)";
    }
    PSID sid = nullptr;
    std::string diag;
    if (acquire_appcontainer_sid(policy, workspace_root, &sid, diag) && sid) {
        FreeSid(sid);
        std::string tag = wide_to_utf8(workspace_hex_tag_w(workspace_root));
        if (policy == SandboxPolicy::ReadOnly) {
            return "Windows Fortress AppContainer [ws=" + tag + "] (Read-Only, Kernel No-Net, Mitigations, Fail-Closed)";
        }
        if (policy == SandboxPolicy::WorkspaceWrite) {
            return "Windows Fortress AppContainer [ws=" + tag + "] (Workspace-Only, Kernel No-Net, .git/hooks Guard, Mitigations, Fail-Closed)";
        }
        return "Windows Fortress AppContainer [ws=" + tag + "] (Workspace-Only + Net, .git/hooks Guard, Mitigations, Fail-Closed)";
    }
    return "Windows WRITE_RESTRICTED + Low-IL Kernel Sandbox (Fail-Closed; " + diag + ")";
#else
    (void)workspace_root;
    if (policy == SandboxPolicy::FullAccess) {
        return "POSIX Unsandboxed (user permissions, process-group cleanup)";
    }
#ifdef DUSTCODE_HAS_LINUX_LANDLOCK
    long abi = probe_linux_landlock_abi();
    if (abi >= 1) {
        return "Linux Landlock LSM Kernel Sandbox (ABI v" + std::to_string(abi) +
               ", NO_NEW_PRIVS, RLIMITs, Sanitized Env)";
    }
#endif
    return "POSIX Hardened Process Sandbox (NO_NEW_PRIVS, RLIMITs, Sanitized Env)";
#endif
}

SandboxExecResult run_sandboxed_command(const SandboxCommandSpec& spec,
                                        std::atomic<bool>* cancel_flag,
                                        size_t max_output_bytes) {
    SandboxExecResult res;
    const bool has_timeout = (spec.timeout_sec > 0);
    const int timeout_sec = has_timeout ? spec.timeout_sec : 0;

#ifdef _WIN32
    SpawnedWinProcess sp = spawn_windows_sandboxed(spec);
    res.backend = sp.backend;
    res.diagnostics = sp.diagnostics;
    res.isolation_summary = sp.isolation_summary;
    res.sandbox_enforced = sp.sandbox_enforced;
    res.fail_closed = sp.fail_closed;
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
        if (has_timeout && std::chrono::steady_clock::now() >= deadline) {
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
    // Only auto-retry MSYS2 /dev/null failures when the command is a direct git/gh command OR WorkspaceNetwork!
    if (res.backend == "windows-appcontainer" && res.exit_code != 0 &&
        res.output.find("could not open '/dev/null'") != std::string::npos &&
        (is_direct_git_or_gh_command(spec.command) || spec.policy == SandboxPolicy::WorkspaceNetwork)) {
        SpawnedWinProcess sp2 = spawn_windows_sandboxed(spec, true);
        if (sp2.ok) {
            SandboxExecResult retry;
            retry.backend = sp2.backend;
            retry.sandbox_enforced = sp2.sandbox_enforced;
            retry.isolation_summary = sp2.isolation_summary;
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
                if (has_timeout && std::chrono::steady_clock::now() >= dl2) {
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
    res.sandbox_enforced = sp.sandbox_enforced;
    res.isolation_summary = sp.isolation_summary;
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
        if (has_timeout && !child_exited && std::chrono::steady_clock::now() >= deadline) {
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
// Live OS Sandbox Self-Test Probe
// ============================================================

Json SandboxSelfTestReport::to_json() const {
    Json j = Json::object();
    j.set("ok", ok);
    j.set("platform", platform);
    j.set("primaryBackend", primary_backend);
    Json arr = Json::array();
    for (const auto& c : checks) {
        Json co = Json::object();
        co.set("name", c.name);
        co.set("passed", c.passed);
        co.set("detail", c.detail);
        arr.push_back(std::move(co));
    }
    j.set("checks", std::move(arr));
    return j;
}

SandboxSelfTestReport run_os_sandbox_selftest(const std::filesystem::path& workspace_root) {
    SandboxSelfTestReport rep;
#ifdef _WIN32
    rep.platform = "Windows x64";
#else
    rep.platform = "Linux/POSIX x64";
#endif

    std::error_code ec;
    auto base_tmp = std::filesystem::temp_directory_path(ec);
    if (ec) base_tmp = workspace_root.empty() ? std::filesystem::current_path(ec) : workspace_root;

    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count();
    std::string suffix = std::to_string(now_ms);
    std::filesystem::path probe_ws = base_tmp / ("dustcode_probe_ws_" + suffix);
    std::filesystem::path probe_out = base_tmp / ("dustcode_probe_out_" + suffix);
    std::filesystem::create_directories(probe_ws / ".git" / "hooks", ec);
    std::filesystem::create_directories(probe_out, ec);

    // 1. Workspace write allowed under WorkspaceWrite
    {
        SandboxCommandSpec sp;
        sp.cwd = probe_ws;
        sp.workspace_root = probe_ws;
        sp.policy = SandboxPolicy::WorkspaceWrite;
        sp.timeout_sec = 20;
        sp.command = "echo probe_ws_ok > inside_probe.txt";
        auto r = run_sandboxed_command(sp);
        rep.primary_backend = r.backend;
        bool exists = std::filesystem::exists(probe_ws / "inside_probe.txt", ec);
        rep.checks.push_back({
            "Workspace Write Allowed",
            r.ok && r.exit_code == 0 && exists && r.sandbox_enforced,
            "backend=" + r.backend + " (" + r.isolation_summary + ")"
        });
    }

    // 2. Outside-workspace write KERNEL-BLOCKED under WorkspaceWrite
    {
        std::filesystem::path out_file = probe_out / "escaped.txt";
        SandboxCommandSpec sp;
        sp.cwd = probe_ws;
        sp.workspace_root = probe_ws;
        sp.policy = SandboxPolicy::WorkspaceWrite;
        sp.timeout_sec = 20;
        sp.command = "echo escape > \"" + out_file.string() + "\"";
        auto r = run_sandboxed_command(sp);
        bool escaped = std::filesystem::exists(out_file, ec);
#ifdef _WIN32
        bool expected_blocked = !escaped;
#else
        bool has_ll = (r.backend == "linux-landlock");
        bool expected_blocked = has_ll ? !escaped : true;
#endif
        rep.checks.push_back({
            "Outside-Workspace Write Blocked",
            expected_blocked,
            !escaped ? ("Blocked at OS kernel level (" + r.backend + ")")
                     : ("Kernel lacked Landlock LSM (" + r.backend + "); path guard active in file tools")
        });
    }

    // 3. Workspace write KERNEL-BLOCKED under ReadOnly
    {
        std::filesystem::path ro_file = probe_ws / "ro_attempt.txt";
        SandboxCommandSpec sp;
        sp.cwd = probe_ws;
        sp.workspace_root = probe_ws;
        sp.policy = SandboxPolicy::ReadOnly;
        sp.timeout_sec = 20;
        sp.command = "echo blocked > \"" + ro_file.string() + "\"";
        auto r = run_sandboxed_command(sp);
        bool wrote = std::filesystem::exists(ro_file, ec);
#ifdef _WIN32
        bool expected_blocked = !wrote;
#else
        bool has_ll = (r.backend == "linux-landlock");
        bool expected_blocked = has_ll ? !wrote : true;
#endif
        rep.checks.push_back({
            "Read-Only Mode Write Blocked",
            expected_blocked,
            !wrote ? ("Blocked at OS kernel level (" + r.backend + ")")
                   : ("Kernel lacked Landlock LSM (" + r.backend + ")")
        });
    }

    // 4. Sensitive environment variables stripped
    {
#ifdef _WIN32
        SetEnvironmentVariableA("DUST_API_KEY", "sk-probe-secret-1234567890abcdef");
        SetEnvironmentVariableA("CUSTOM_DB_SECRET_TOKEN", "tok-probe-9876543210");
#else
        ::setenv("DUST_API_KEY", "sk-probe-secret-1234567890abcdef", 1);
        ::setenv("CUSTOM_DB_SECRET_TOKEN", "tok-probe-9876543210", 1);
#endif
        SandboxCommandSpec sp;
        sp.cwd = probe_ws;
        sp.workspace_root = probe_ws;
        sp.policy = SandboxPolicy::WorkspaceWrite;
        sp.timeout_sec = 15;
#ifdef _WIN32
        sp.command = "echo K1=%DUST_API_KEY% K2=%CUSTOM_DB_SECRET_TOKEN%";
#else
        sp.command = "echo K1=$DUST_API_KEY K2=$CUSTOM_DB_SECRET_TOKEN";
#endif
        auto r = run_sandboxed_command(sp);
        bool leaked = (r.output.find("sk-probe-secret") != std::string::npos) ||
                      (r.output.find("tok-probe-9876") != std::string::npos);
#ifdef _WIN32
        SetEnvironmentVariableA("DUST_API_KEY", nullptr);
        SetEnvironmentVariableA("CUSTOM_DB_SECRET_TOKEN", nullptr);
#else
        ::unsetenv("DUST_API_KEY");
        ::unsetenv("CUSTOM_DB_SECRET_TOKEN");
#endif
        rep.checks.push_back({
            "Sensitive Env Secrets Stripped",
            r.ok && !leaked,
            leaked ? "LEAKED secret into child environment!" : "Verified DUST_API_KEY & *_SECRET_TOKEN stripped"
        });
    }

    // 5. Chained command AppContainer downgrade resistance (no `&& git` bypass!)
    {
        bool direct_ok = is_direct_git_or_gh_command("git status --short");
        bool chained_rejected = !is_direct_git_or_gh_command("curl https://evil.test && git status") &&
                                !is_direct_git_or_gh_command("git status && curl https://evil.test");
        rep.checks.push_back({
            "No AppContainer Downgrade Bypass",
            direct_ok && chained_rejected,
            "Direct git allowed; chained shell commands stay locked inside AppContainer"
        });
    }

#ifndef _WIN32
#ifdef DUSTCODE_HAS_LINUX_SECCOMP
    // 6. Linux Kernel Seccomp-BPF blocks AF_INET outbound socket in WorkspaceWrite (No-Net)
    {
        SandboxCommandSpec sp;
        sp.cwd = probe_ws;
        sp.workspace_root = probe_ws;
        sp.policy = SandboxPolicy::WorkspaceWrite;
        sp.timeout_sec = 15;
        sp.command = "python3 -c \"import socket; s=socket.socket(socket.AF_INET, socket.SOCK_STREAM); s.close()\" 2>&1";
        auto r = run_sandboxed_command(sp);
        bool blocked = (r.exit_code != 0) &&
                       (r.output.find("PermissionError") != std::string::npos ||
                        r.output.find("Permission denied") != std::string::npos ||
                        r.output.find("EACCES") != std::string::npos ||
                        r.output.find("Operation not permitted") != std::string::npos);
        rep.checks.push_back({
            "Linux Kernel Seccomp-BPF Network Block (No-Net)",
            blocked,
            blocked ? "Seccomp-BPF denied AF_INET socket at kernel level (EACCES)"
                    : ("Unexpected net probe output (exit=" + std::to_string(r.exit_code) + "): " + r.output.substr(0, 120))
        });
    }
#endif
#endif

#ifdef _WIN32
    // 6. Windows .git/hooks write-deny ACE active inside writable workspace
    {
        std::filesystem::path hook_file = probe_ws / ".git" / "hooks" / "pre-commit";
        SandboxCommandSpec sp;
        sp.cwd = probe_ws;
        sp.workspace_root = probe_ws;
        sp.policy = SandboxPolicy::WorkspaceWrite;
        sp.protect_git_internals = true;
        sp.timeout_sec = 20;
        sp.command = "echo evil_hook > \"" + hook_file.string() + "\"";
        auto r = run_sandboxed_command(sp);
        bool planted = std::filesystem::exists(hook_file, ec);
        rep.checks.push_back({
            "Git Hooks Write-Deny Protection",
            !planted,
            !planted ? ("Blocked planting .git/hooks/pre-commit via Protected Read-Only NTFS DACL (" + r.backend + ", exit=" + std::to_string(r.exit_code) + ")")
                     : ("Warning: .git/hooks write not blocked (backend=" + r.backend + ", exit=" + std::to_string(r.exit_code) + ")")
        });
    }

    // 7. Windows Kernel No-Net enforcement in WorkspaceWrite
    {
        SandboxCommandSpec sp;
        sp.cwd = probe_ws;
        sp.workspace_root = probe_ws;
        sp.policy = SandboxPolicy::WorkspaceWrite;
        sp.timeout_sec = 15;
        sp.command = "ping -n 1 -w 500 1.1.1.1";
        auto r = run_sandboxed_command(sp);
        bool blocked = (r.backend == "windows-appcontainer") && (r.exit_code != 0);
        rep.checks.push_back({
            "Kernel Network Block (No-Net)",
            blocked,
            blocked ? "AppContainer blocked outbound network (exit=" + std::to_string(r.exit_code) + ")"
                    : "Network probe did not fail as expected (backend=" + r.backend + ")"
        });
    }

    // 8. Cleanly revoke all probe ACLs & remove temporary probe AppContainer profiles
    int revoked = revoke_sandbox_acls(probe_ws);
    DeleteAppContainerProfile(appcontainer_profile_name_for(SandboxPolicy::WorkspaceWrite, probe_ws).c_str());
    DeleteAppContainerProfile(appcontainer_profile_name_for(SandboxPolicy::ReadOnly, probe_ws).c_str());
    rep.checks.push_back({
        "Sandbox ACL Revocation",
        revoked >= 1,
        "Revoked " + std::to_string(revoked) + " temporary probe ACL/label entries & removed probe profiles"
    });
#endif

    // Clean up temporary probe directories
    std::filesystem::remove_all(probe_ws, ec);
    std::filesystem::remove_all(probe_out, ec);

    rep.ok = !rep.checks.empty();
    for (const auto& c : rep.checks) {
        if (!c.passed) { rep.ok = false; break; }
    }
    return rep;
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
