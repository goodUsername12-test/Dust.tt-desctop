#include "dustcode/local_tools.hpp"
#include "dustcode/diff.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <regex>
#include <sstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <unistd.h>
#endif

namespace dustcode {
namespace {

std::string get_env_local(const char* name) {
#ifdef _WIN32
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, name) == 0 && val != nullptr) {
        std::string out(val);
        std::free(val);
        return out;
    }
    return "";
#else
    const char* val = std::getenv(name);
    return val ? std::string(val) : std::string();
#endif
}

std::string expand_tilde_path(std::string_view raw) {
    if (raw == "~" || (raw.size() >= 2 && raw[0] == '~' && (raw[1] == '/' || raw[1] == '\\'))) {
#ifdef _WIN32
        std::string home = get_env_local("USERPROFILE");
#else
        std::string home = get_env_local("HOME");
#endif
        if (!home.empty()) {
            if (raw.size() == 1) return home;
            return home + std::string(raw.substr(1));
        }
    }
    return std::string(raw);
}

bool is_binary_buffer(std::string_view data) {
    size_t check = std::min<size_t>(data.size(), 4096);
    for (size_t i = 0; i < check; ++i) {
        if (data[i] == '\0') return true;
    }
    return false;
}

bool should_skip_dir_name(const std::string& name) {
    return name == ".git" || name == "node_modules" || name == ".vs" ||
           name == ".idea" || name == "__pycache__" || name == ".venv" ||
           name == "$Recycle.Bin" || name == "System Volume Information";
}

std::string normalize_slashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string to_lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return s;
}

bool is_subpath(const std::filesystem::path& candidate, const std::filesystem::path& root) {
    auto c_it = candidate.begin();
    auto r_it = root.begin();
    for (; r_it != root.end(); ++r_it, ++c_it) {
        if (c_it == candidate.end()) return false;
#ifdef _WIN32
        if (to_lower_copy(c_it->string()) != to_lower_copy(r_it->string())) return false;
#else
        if (*c_it != *r_it) return false;
#endif
    }
    return true;
}

bool is_same_drive_or_root(const std::filesystem::path& candidate, const std::filesystem::path& root) {
#ifdef _WIN32
    std::string cr = to_lower_copy(candidate.root_name().string());
    std::string rr = to_lower_copy(root.root_name().string());
    if (!rr.empty() && !cr.empty()) {
        return cr == rr;
    }
    return to_lower_copy(candidate.root_path().string()) == to_lower_copy(root.root_path().string());
#else
    return candidate.root_path() == root.root_path();
#endif
}

bool read_file_bytes(const std::filesystem::path& path, size_t max_bytes,
                     std::string& out, std::string& err) {
    std::error_code ec;
    auto fsize = std::filesystem::file_size(path, ec);
    if (ec) {
        err = "Failed to stat file: " + ec.message();
        return false;
    }
    if (fsize > max_bytes) {
        err = "File is too large (" + std::to_string(fsize) + " bytes; limit " +
              std::to_string(max_bytes) + " bytes)";
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        err = "Unable to open file for reading: " + path.string();
        return false;
    }
    out.resize(static_cast<size_t>(fsize));
    if (fsize > 0) {
        ifs.read(out.data(), static_cast<std::streamsize>(fsize));
        if (!ifs && !ifs.eof()) {
            err = "Error reading file: " + path.string();
            return false;
        }
        out.resize(static_cast<size_t>(ifs.gcount()));
    }
    return true;
}

bool write_file_atomic(const std::filesystem::path& path, std::string_view content, std::string& err) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            err = "Failed to create parent directory: " + ec.message();
            return false;
        }
    }
    std::filesystem::path tmp = path;
    tmp += ".dustcode_tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            err = "Failed to open temporary file for writing: " + tmp.string();
            return false;
        }
        if (!content.empty()) {
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        }
        ofs.flush();
        if (!ofs) {
            err = "Failed to write file contents";
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            err = "Failed to commit file write: " + ec.message();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    return true;
}

std::string quote_shell_arg(std::string_view arg) {
#ifdef _WIN32
    // Safe cmd.exe double-quoting: reject control chars & double quotes with escaping
    std::string out = "\"";
    for (char c : arg) {
        if (c == '\r' || c == '\n' || c == '\0') continue;
        if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
#else
    std::string out = "'";
    for (char c : arg) {
        if (c == '\0') continue;
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
#endif
}

bool is_safe_identifier_arg(std::string_view s) {
    if (s.empty() || s.size() > 256) return false;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '/' || c == ':' || c == '@') continue;
        return false;
    }
    return true;
}

// Pure C++20 SHA-256 implementation (FIPS 180-4) for get_file_info
inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

std::string compute_sha256_hex(std::string_view data) {
    static constexpr uint32_t kK[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t h[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };

    uint64_t bit_len = static_cast<uint64_t>(data.size()) * 8ULL;
    size_t padded_len = ((data.size() + 9 + 63) / 64) * 64;
    std::vector<uint8_t> buf(padded_len, 0);
    if (!data.empty()) std::memcpy(buf.data(), data.data(), data.size());
    buf[data.size()] = 0x80u;
    for (int i = 0; i < 8; ++i) {
        buf[padded_len - 1 - static_cast<size_t>(i)] = static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu);
    }

    uint32_t w[64];
    for (size_t chunk = 0; chunk < padded_len; chunk += 64) {
        for (int i = 0; i < 16; ++i) {
            size_t o = chunk + static_cast<size_t>(i) * 4;
            w[i] = (static_cast<uint32_t>(buf[o]) << 24) |
                   (static_cast<uint32_t>(buf[o + 1]) << 16) |
                   (static_cast<uint32_t>(buf[o + 2]) << 8) |
                   static_cast<uint32_t>(buf[o + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + kK[i] + w[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(64, '0');
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 8; ++j) {
            out[static_cast<size_t>(i * 8 + j)] = kHex[(h[i] >> ((7 - j) * 4)) & 0xFu];
        }
    }
    return out;
}

bool find_executable_on_path(const std::string& exe_name, std::string& found_path) {
    std::string path_env = get_env_local("PATH");
    if (path_env.empty()) return false;
#ifdef _WIN32
    const char sep = ';';
    std::vector<std::string> exts = {"", ".exe", ".cmd", ".bat"};
#else
    const char sep = ':';
    std::vector<std::string> exts = {""};
#endif
    size_t start = 0;
    while (start <= path_env.size()) {
        size_t end = path_env.find(sep, start);
        std::string dir = (end == std::string::npos) ? path_env.substr(start) : path_env.substr(start, end - start);
        if (!dir.empty()) {
            for (const auto& ext : exts) {
                std::filesystem::path cand = std::filesystem::path(dir) / (exe_name + ext);
                std::error_code ec;
                if (std::filesystem::exists(cand, ec) && std::filesystem::is_regular_file(cand, ec)) {
                    found_path = cand.string();
                    return true;
                }
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

Json make_tool_def(std::string name, std::string description, Json properties, std::vector<std::string> required) {
    Json tool = Json::object();
    tool.set("name", std::move(name));
    tool.set("description", std::move(description));
    Json schema = Json::object();
    schema.set("type", "object");
    schema.set("properties", std::move(properties));
    Json req = Json::array();
    for (auto& r : required) req.push_back(std::move(r));
    schema.set("required", std::move(req));
    tool.set("inputSchema", std::move(schema));
    return tool;
}

Json prop_string(std::string desc) {
    Json p = Json::object();
    p.set("type", "string");
    p.set("description", std::move(desc));
    return p;
}

Json prop_int(std::string desc) {
    Json p = Json::object();
    p.set("type", "integer");
    p.set("description", std::move(desc));
    return p;
}

Json prop_bool(std::string desc) {
    Json p = Json::object();
    p.set("type", "boolean");
    p.set("description", std::move(desc));
    return p;
}

Json prop_string_array(std::string desc) {
    Json p = Json::object();
    p.set("type", "array");
    p.set("description", std::move(desc));
    Json items = Json::object();
    items.set("type", "string");
    p.set("items", std::move(items));
    return p;
}

#ifdef _WIN32
std::wstring utf8_to_wide_lt(std::string_view utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8_lt(std::wstring_view wide) {
    if (wide.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}
#endif

// Split text into lines preserving whether a trailing newline existed.
std::vector<std::string> split_lines_exact(const std::string& text, bool& trailing_nl) {
    trailing_nl = !text.empty() && text.back() == '\n';
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            std::string l = text.substr(start);
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(std::move(l));
            break;
        }
        std::string l = text.substr(start, nl - start);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines.push_back(std::move(l));
        start = nl + 1;
    }
    return lines;
}

std::string join_lines_exact(const std::vector<std::string>& lines, bool trailing_nl) {
    std::ostringstream oss;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) oss << "\n";
        oss << lines[i];
    }
    if (trailing_nl && !lines.empty()) oss << "\n";
    return oss.str();
}

std::string audit_timestamp_now() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_val{};
#ifdef _WIN32
    localtime_s(&tm_val, &tt);
#else
    localtime_r(&tt, &tm_val);
#endif
    char buf[80];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                  tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return std::string(buf);
}

bool is_reserved_win_device_component(std::string_view comp) {
    std::string u;
    for (char c : comp) {
        if (c == '.' || c == ' ') break;
        u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    if (u == "CON" || u == "PRN" || u == "AUX" || u == "NUL") return true;
    if (u.size() == 4 && (u.rfind("COM", 0) == 0 || u.rfind("LPT", 0) == 0) &&
        u[3] >= '1' && u[3] <= '9') {
        return true;
    }
    return false;
}

bool should_redact_tool_output(std::string_view tool_name) {
    return tool_name == "read_file" || tool_name == "read_multiple_files" ||
           tool_name == "grep_search" || tool_name == "search_content" ||
           tool_name == "find_symbol" || tool_name == "run_command" ||
           tool_name == "get_background_output" || tool_name == "git_diff" ||
           tool_name == "git_log" || tool_name == "github_cli";
}

}  // namespace

Json AuditLogEntry::to_json() const {
    Json j = Json::object();
    j.set("timestamp", timestamp);
    j.set("toolName", tool_name);
    j.set("summary", summary);
    j.set("sandboxPolicy", sandbox_policy);
    j.set("sandboxBackend", sandbox_backend);
    j.set("riskLevel", risk_level);
    j.set("decision", decision);
    j.set("ok", ok);
    j.set("durationMs", duration_ms);
    return j;
}

LocalToolExecutor::LocalToolExecutor(std::filesystem::path workspace_root,
                                     ApprovalMode approval_mode,
                                     bool allow_outside_workspace,
                                     int default_timeout_sec,
                                     FilesystemScope scope,
                                     std::vector<std::string> allowed_folders,
                                     SandboxPolicy sandbox_policy)
    : approval_mode_(approval_mode),
      filesystem_scope_(allow_outside_workspace ? FilesystemScope::FullPc : scope),
      sandbox_policy_(allow_outside_workspace ? SandboxPolicy::FullAccess : sandbox_policy),
      allow_outside_workspace_(allow_outside_workspace || scope == FilesystemScope::FullPc),
      default_timeout_sec_(std::max(0, default_timeout_sec)),
      bg_manager_(std::make_unique<BackgroundProcessManager>()) {
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(workspace_root, ec);
    workspace_root_ = ec ? workspace_root.lexically_normal() : canon;
    for (const auto& f : allowed_folders) {
        if (f.empty()) continue;
        std::filesystem::path fp(expand_tilde_path(f));
        std::error_code fec;
        auto fc = std::filesystem::weakly_canonical(fp, fec);
        allowed_folders_.push_back(fec ? fp.lexically_normal() : fc);
    }
}

LocalToolExecutor::~LocalToolExecutor() {
    if (bg_manager_) bg_manager_->stop_all();
}

void LocalToolExecutor::set_approval_callback(ApprovalCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    approval_cb_ = std::move(cb);
}

Json VerificationSummary::to_json() const {
    Json j = Json::object();
    j.set("codeChanged", code_changed);
    j.set("buildOk", build_ok);
    j.set("buildStatus", build_status);
    j.set("focusedTestsStatus", focused_tests_status);
    j.set("fullTestsStatus", full_tests_status);
    j.set("staticCheckStatus", static_check_status);
    j.set("cloudBuildStatus", cloud_build_status);
    j.set("phase", phase);
    j.set("loopWarning", loop_warning);
    j.set("diagnostics", diagnostics.to_json());
    return j;
}

void LocalToolExecutor::set_todo_callback(TodoCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    todo_cb_ = std::move(cb);
}

void LocalToolExecutor::set_diagnostics_callback(DiagnosticsCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    diagnostics_cb_ = std::move(cb);
}

void LocalToolExecutor::set_cloud_compile_config(AppConfig cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    cloud_compile_cfg_ = std::move(cfg);
}

AppConfig LocalToolExecutor::cloud_compile_config() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cloud_compile_cfg_;
}

void LocalToolExecutor::publish_verification(const VerificationSummary& v) {
    DiagnosticsCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        latest_verification_ = v;
        cb = diagnostics_cb_;
    }
    if (cb) cb(v);
}

VerificationSummary LocalToolExecutor::latest_verification() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_verification_;
}

void LocalToolExecutor::set_coding_phase(const std::string& phase) {
    VerificationSummary snap;
    DiagnosticsCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        latest_verification_.phase = phase;
        snap = latest_verification_;
        cb = diagnostics_cb_;
    }
    if (cb) cb(snap);
}

void LocalToolExecutor::set_approval_mode(ApprovalMode mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    approval_mode_ = mode;
}

ApprovalMode LocalToolExecutor::approval_mode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return approval_mode_;
}

void LocalToolExecutor::set_allow_outside_workspace(bool allow) {
    std::lock_guard<std::mutex> lock(mutex_);
    allow_outside_workspace_ = allow;
    if (allow) {
        filesystem_scope_ = FilesystemScope::FullPc;
        sandbox_policy_ = SandboxPolicy::FullAccess;
    } else if (filesystem_scope_ == FilesystemScope::FullPc) {
        filesystem_scope_ = FilesystemScope::ProjectOnly;
        if (sandbox_policy_ == SandboxPolicy::FullAccess) {
            sandbox_policy_ = SandboxPolicy::WorkspaceWrite;
        }
    }
}

bool LocalToolExecutor::allow_outside_workspace() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return allow_outside_workspace_ || filesystem_scope_ == FilesystemScope::FullPc;
}

void LocalToolExecutor::set_filesystem_scope(FilesystemScope scope) {
    std::lock_guard<std::mutex> lock(mutex_);
    filesystem_scope_ = scope;
    allow_outside_workspace_ = (scope == FilesystemScope::FullPc);
    if (scope == FilesystemScope::FullPc) {
        sandbox_policy_ = SandboxPolicy::FullAccess;
    } else if (sandbox_policy_ == SandboxPolicy::FullAccess) {
        sandbox_policy_ = SandboxPolicy::WorkspaceWrite;
    }
}

FilesystemScope LocalToolExecutor::filesystem_scope() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return filesystem_scope_;
}

void LocalToolExecutor::set_sandbox_policy(SandboxPolicy policy) {
    std::lock_guard<std::mutex> lock(mutex_);
    sandbox_policy_ = policy;
    if (policy == SandboxPolicy::FullAccess) {
        filesystem_scope_ = FilesystemScope::FullPc;
        allow_outside_workspace_ = true;
    } else if (filesystem_scope_ == FilesystemScope::FullPc) {
        filesystem_scope_ = allowed_folders_.empty() ? FilesystemScope::ProjectOnly : FilesystemScope::AllowedFolders;
        allow_outside_workspace_ = false;
    }
}

SandboxPolicy LocalToolExecutor::sandbox_policy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sandbox_policy_;
}

void LocalToolExecutor::set_allowed_folders(std::vector<std::string> folders) {
    std::vector<std::filesystem::path> removed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::filesystem::path> next_folders;
        for (const auto& f : folders) {
            if (f.empty()) continue;
            std::filesystem::path fp(expand_tilde_path(f));
            std::error_code ec;
            auto fc = std::filesystem::weakly_canonical(fp, ec);
            next_folders.push_back(ec ? fp.lexically_normal() : fc);
        }
        for (const auto& old_f : allowed_folders_) {
            if (std::find(next_folders.begin(), next_folders.end(), old_f) == next_folders.end()) {
                removed.push_back(old_f);
            }
        }
        allowed_folders_ = std::move(next_folders);
        if (!allowed_folders_.empty() && filesystem_scope_ == FilesystemScope::ProjectOnly) {
            filesystem_scope_ = FilesystemScope::AllowedFolders;
        } else if (allowed_folders_.empty() && filesystem_scope_ == FilesystemScope::AllowedFolders) {
            filesystem_scope_ = FilesystemScope::ProjectOnly;
        }
    }
    for (const auto& r : removed) {
        revoke_sandbox_acls(r);
    }
}

std::vector<std::string> LocalToolExecutor::allowed_folders() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.reserve(allowed_folders_.size());
    for (const auto& p : allowed_folders_) out.push_back(p.string());
    return out;
}

void LocalToolExecutor::set_custom_instructions(std::string instructions) {
    std::lock_guard<std::mutex> lock(mutex_);
    custom_instructions_ = std::move(instructions);
}

std::string LocalToolExecutor::custom_instructions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return custom_instructions_;
}

void LocalToolExecutor::set_auto_load_project_instructions(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto_load_project_instructions_ = enabled;
}

bool LocalToolExecutor::auto_load_project_instructions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return auto_load_project_instructions_;
}

void LocalToolExecutor::set_redact_secrets(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    redact_secrets_ = enabled;
}

bool LocalToolExecutor::redact_secrets_enabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return redact_secrets_;
}

void LocalToolExecutor::set_protect_git_internals(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    protect_git_internals_ = enabled;
}

bool LocalToolExecutor::protect_git_internals_enabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return protect_git_internals_;
}

void LocalToolExecutor::set_github_automation(GitHubAutomationConfig cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    github_automation_ = cfg;
}

GitHubAutomationConfig LocalToolExecutor::github_automation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return github_automation_;
}

void LocalToolExecutor::set_audit_log_path(std::filesystem::path path) {
    std::lock_guard<std::mutex> lock(mutex_);
    audit_log_path_ = std::move(path);
}

std::vector<AuditLogEntry> LocalToolExecutor::audit_log(size_t max_entries) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (audit_entries_.size() <= max_entries) return audit_entries_;
    return std::vector<AuditLogEntry>(audit_entries_.end() - static_cast<std::ptrdiff_t>(max_entries),
                                      audit_entries_.end());
}

void LocalToolExecutor::clear_audit_log() {
    std::lock_guard<std::mutex> lock(mutex_);
    audit_entries_.clear();
}

void LocalToolExecutor::record_audit(const AuditLogEntry& entry) {
    std::filesystem::path log_file;
    AuditLogEntry clean = entry;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (redact_secrets_) {
            clean.summary = redact_secrets(clean.summary);
        }
        if (audit_entries_.size() >= 500) {
            audit_entries_.erase(audit_entries_.begin());
        }
        audit_entries_.push_back(clean);
        log_file = audit_log_path_;
    }
    if (!log_file.empty()) {
        std::error_code ec;
        if (log_file.has_parent_path()) std::filesystem::create_directories(log_file.parent_path(), ec);
        std::ofstream ofs(log_file, std::ios::binary | std::ios::app);
        if (ofs) {
            ofs << clean.to_json().dump() << "\n";
        }
    }
}

void LocalToolExecutor::push_undo_snapshot(const std::filesystem::path& target,
                                           const std::string& previous_content,
                                           bool had_previous_file,
                                           const std::string& source_tool) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (undo_history_.size() >= 60) {
        undo_history_.erase(undo_history_.begin());
    }
    FileUndoSnapshot snap;
    snap.transaction_id = active_tx_id_;
    snap.transaction_label = active_tx_label_;
    snap.path = target.string();
    snap.previous_content = previous_content;
    snap.had_previous_file = had_previous_file;
    snap.timestamp = audit_timestamp_now();
    snap.source_tool = source_tool;
    undo_history_.push_back(std::move(snap));
    latest_verification_.code_changed = true;
}

uint64_t LocalToolExecutor::begin_edit_transaction(std::string label) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++active_tx_id_;
    active_tx_label_ = label.empty() ? "turn" : std::move(label);
    return active_tx_id_;
}

std::vector<std::string> LocalToolExecutor::current_transaction_modified_files() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const auto& sn : undo_history_) {
        if (sn.transaction_id == active_tx_id_ && seen.insert(sn.path).second) {
            out.push_back(sn.path);
        }
    }
    return out;
}

bool LocalToolExecutor::rollback_last_edit_transaction(std::string& message_out,
                                                       std::vector<std::string>* reverted_paths_out) {
    std::vector<FileUndoSnapshot> batch;
    uint64_t target_tx = 0;
    std::string tx_label;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (undo_history_.empty()) {
            message_out = "No edit transactions recorded in this session.";
            return false;
        }
        target_tx = undo_history_.back().transaction_id;
        tx_label = undo_history_.back().transaction_label;
        while (!undo_history_.empty() && undo_history_.back().transaction_id == target_tx) {
            batch.push_back(std::move(undo_history_.back()));
            undo_history_.pop_back();
        }
    }

    int ok_count = 0;
    int fail_count = 0;
    std::ostringstream oss;
    for (const auto& snap : batch) {
        std::string err;
        std::filesystem::path target(snap.path);
        if (snap.had_previous_file) {
            if (write_file_atomic(target, snap.previous_content, err)) {
                ++ok_count;
                if (reverted_paths_out) reverted_paths_out->push_back(snap.path);
            } else {
                ++fail_count;
                oss << "Failed restoring " << snap.path << ": " << err << "\n";
            }
        } else {
            std::error_code ec;
            std::filesystem::remove(target, ec);
            if (!ec || !std::filesystem::exists(target, ec)) {
                ++ok_count;
                if (reverted_paths_out) reverted_paths_out->push_back(snap.path);
            } else {
                ++fail_count;
                oss << "Failed deleting created file " << snap.path << ": " << ec.message() << "\n";
            }
        }
    }
    oss << "Rolled back transaction #" << target_tx << " (" << tx_label << "): "
        << ok_count << " edit(s) reverted"
        << (fail_count > 0 ? (", " + std::to_string(fail_count) + " error(s)") : "") << ".";
    message_out = oss.str();
    return fail_count == 0;
}

std::vector<FileUndoSnapshot> LocalToolExecutor::file_undo_history() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return undo_history_;
}

bool LocalToolExecutor::revert_last_edit_for_path(const std::string& raw_path, std::string& message_out) {
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        message_out = err;
        return false;
    }
    std::string target_norm = to_lower_copy(normalize_slashes(target.string()));
    FileUndoSnapshot snap;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = undo_history_.rbegin(); it != undo_history_.rend(); ++it) {
            if (to_lower_copy(normalize_slashes(it->path)) == target_norm) {
                snap = *it;
                undo_history_.erase(std::next(it).base());
                found = true;
                break;
            }
        }
    }
    if (!found) {
        message_out = "No DustCode edit snapshot found in session history for " + target.string();
        return false;
    }
    if (snap.had_previous_file) {
        if (!write_file_atomic(target, snap.previous_content, err)) {
            message_out = "Failed restoring previous snapshot: " + err;
            return false;
        }
        message_out = "Reverted " + target.string() + " to snapshot before " + snap.source_tool + " (" + snap.timestamp + ")";
        return true;
    }
    std::error_code ec;
    std::filesystem::remove(target, ec);
    if (ec) {
        message_out = "Failed removing newly created file during revert: " + ec.message();
        return false;
    }
    message_out = "Removed newly created file " + target.string() + " (reverted " + snap.source_tool + ")";
    return true;
}

bool LocalToolExecutor::is_protected_git_path(const std::filesystem::path& path) {
    std::vector<std::string> parts;
    for (const auto& c : path) {
        parts.push_back(to_lower_copy(c.string()));
    }
    for (size_t i = 0; i < parts.size(); ++i) {
        if (parts[i] == ".git" && i + 1 < parts.size()) {
            const std::string& next = parts[i + 1];
            if (next == "hooks" || next == "config") return true;
        }
    }
    return false;
}

void LocalToolExecutor::set_workspace_root(std::filesystem::path root) {
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(root, ec);
    std::lock_guard<std::mutex> lock(mutex_);
    workspace_root_ = ec ? root.lexically_normal() : canon;
    session_always_allowed_.clear();
}

std::filesystem::path LocalToolExecutor::workspace_root() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return workspace_root_;
}

std::vector<TodoItem> LocalToolExecutor::todos() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return todos_;
}

void LocalToolExecutor::clear_todos() {
    TodoCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        todos_.clear();
        cb = todo_cb_;
    }
    if (cb) cb({});
}

std::vector<BackgroundJobStatus> LocalToolExecutor::list_background_jobs() const {
    return bg_manager_ ? bg_manager_->list_jobs() : std::vector<BackgroundJobStatus>{};
}

bool LocalToolExecutor::stop_background_job(const std::string& job_id, std::string& error_out) {
    if (!bg_manager_) {
        error_out = "Background manager not initialized";
        return false;
    }
    return bg_manager_->stop_job(job_id, error_out);
}

std::string LocalToolExecutor::describe_access_scope() const {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (filesystem_scope_) {
        case FilesystemScope::ProjectOnly:
            return "Project Folder (" + workspace_root_.string() + ")";
        case FilesystemScope::AllowedFolders: {
            std::ostringstream oss;
            oss << "Project + " << allowed_folders_.size() << " Allowed Folder(s) (" << workspace_root_.string();
            for (const auto& f : allowed_folders_) oss << ", " << f.string();
            oss << ")";
            return oss.str();
        }
        case FilesystemScope::WholeDrive: {
            std::string root_str = workspace_root_.root_path().string();
            if (root_str.empty()) root_str = workspace_root_.string();
            return "Whole Drive (" + root_str + ")";
        }
        case FilesystemScope::FullPc:
            return "Full PC (All Drives & Folders)";
    }
    return "Project Folder";
}

std::string LocalToolExecutor::describe_sandbox_status() const {
    return describe_os_sandbox_support(sandbox_policy(), workspace_root());
}

std::vector<std::string> LocalToolExecutor::enumerate_system_drives() {
    std::vector<std::string> drives;
#ifdef _WIN32
    wchar_t buf[512];
    DWORD len = GetLogicalDriveStringsW(static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]) - 1), buf);
    if (len > 0 && len < sizeof(buf) / sizeof(buf[0])) {
        const wchar_t* p = buf;
        while (*p) {
            std::wstring drv(p);
            drives.push_back(wide_to_utf8_lt(drv));
            p += drv.size() + 1;
        }
    }
#else
    drives.push_back("/");
    std::string home = get_env_local("HOME");
    if (!home.empty()) drives.push_back(home);
#endif
    return drives;
}

std::vector<ProjectInstructionFile> LocalToolExecutor::discover_project_instruction_files() const {
    std::vector<ProjectInstructionFile> out;
    bool enabled = true;
    std::filesystem::path root;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        enabled = auto_load_project_instructions_;
        root = workspace_root_;
    }
    if (!enabled || root.empty()) return out;

    static const char* const kCandidates[] = {
        "DUSTCODE.md",
        "AGENTS.md",
        "CLAUDE.md",
        ".dustcode/instructions.md",
    };

    size_t total_chars = 0;
    constexpr size_t kPerFileCap = 12u * 1024u;
    constexpr size_t kTotalCap = 24u * 1024u;
    std::error_code ec;
    for (const char* rel : kCandidates) {
        if (total_chars >= kTotalCap) break;
        std::filesystem::path full = root / rel;
        if (!std::filesystem::exists(full, ec) || !std::filesystem::is_regular_file(full, ec)) continue;
        std::string content, err;
        if (!read_file_bytes(full, 64u * 1024u, content, err)) continue;
        if (is_binary_buffer(content) || content.empty()) continue;
        size_t cap = std::min(kPerFileCap, kTotalCap - total_chars);
        if (content.size() > cap) {
            content.resize(cap);
            content += "\n... [truncated]";
        }
        total_chars += content.size();
        out.push_back({std::string(rel), full.string(), std::move(content)});
    }
    return out;
}

std::string LocalToolExecutor::build_combined_instructions() const {
    std::string global_inst = custom_instructions();
    auto proj_files = discover_project_instruction_files();
    if (global_inst.empty() && proj_files.empty()) return "";

    std::ostringstream oss;
    if (!global_inst.empty()) {
        oss << "[User Global System Instructions]\n" << global_inst << "\n[End Global Instructions]\n\n";
    }
    for (const auto& pf : proj_files) {
        oss << "[Project Instructions from " << pf.name << "]\n" << pf.content << "\n[End " << pf.name << "]\n\n";
    }
    return oss.str();
}

std::string LocalToolExecutor::sha256_hex(std::string_view data) {
    return compute_sha256_hex(data);
}

Json LocalToolExecutor::list_project_tree(size_t max_entries) const {
    Json arr = Json::array();
    std::filesystem::path root = workspace_root();
    std::error_code ec;
    if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) {
        return arr;
    }

    struct EntryInfo {
        std::string rel;
        bool is_dir;
        int64_t size;
    };
    std::vector<EntryInfo> items;
    auto opts = std::filesystem::directory_options::skip_permission_denied;
    std::filesystem::recursive_directory_iterator it(root, opts, ec);
    std::filesystem::recursive_directory_iterator end;
    while (!ec && it != end && items.size() < max_entries) {
        const auto& entry = *it;
        std::string fname = entry.path().filename().string();
        if (entry.is_directory(ec) && should_skip_dir_name(fname)) {
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        if (it.depth() >= 6) {
            if (entry.is_directory(ec)) it.disable_recursion_pending();
        }
        std::error_code rel_ec;
        auto rel = std::filesystem::relative(entry.path(), root, rel_ec);
        if (!rel_ec) {
            bool is_dir = entry.is_directory(rel_ec);
            int64_t fsz = 0;
            if (!is_dir) {
                auto sz = entry.file_size(rel_ec);
                if (!rel_ec) fsz = static_cast<int64_t>(sz);
            }
            items.push_back({normalize_slashes(rel.string()), is_dir, fsz});
        }
        it.increment(ec);
    }
    std::sort(items.begin(), items.end(), [](const EntryInfo& a, const EntryInfo& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
        return a.rel < b.rel;
    });
    for (const auto& item : items) {
        Json obj = Json::object();
        obj.set("path", item.rel);
        obj.set("isDir", item.is_dir);
        obj.set("size", item.size);
        arr.push_back(std::move(obj));
    }
    return arr;
}

bool LocalToolExecutor::glob_match(std::string_view pattern, std::string_view text) {
    size_t p = 0, t = 0;
    size_t star_p = std::string_view::npos;
    size_t star_t = 0;
    bool star_crosses_slash = false;

    while (t < text.size()) {
        if (p + 1 < pattern.size() && pattern[p] == '*' && pattern[p + 1] == '*') {
            while (p + 1 < pattern.size() && pattern[p + 1] == '*') ++p;
            star_p = p;
            star_t = t;
            star_crosses_slash = true;
            ++p;
            if (p < pattern.size() && pattern[p] == '/') {
                if (glob_match(pattern.substr(p + 1), text.substr(t))) return true;
            }
        } else if (p < pattern.size() && pattern[p] == '*') {
            star_p = p;
            star_t = t;
            star_crosses_slash = false;
            ++p;
        } else if (p < pattern.size() && (pattern[p] == '?' && text[t] != '/')) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == text[t]) {
            ++p;
            ++t;
        } else if (star_p != std::string_view::npos) {
            if (!star_crosses_slash && text[star_t] == '/') {
                return false;
            }
            ++star_t;
            t = star_t;
            p = star_p + 1;
        } else {
            return false;
        }
    }

    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

bool LocalToolExecutor::resolve_safe_path(std::string_view raw_path,
                                          std::filesystem::path& out_path,
                                          std::string& error_out) const {
    std::filesystem::path root;
    FilesystemScope scope;
    bool allow_outside = false;
    std::vector<std::filesystem::path> extras;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        root = workspace_root_;
        scope = filesystem_scope_;
        allow_outside = allow_outside_workspace_;
        extras = allowed_folders_;
    }

    if (raw_path.empty()) {
        out_path = root;
        return true;
    }

    // 1. Reject embedded NUL bytes, Windows device namespaces (\\?\, \\.\), NTFS ADS, UNC (unless FullPc), and reserved device names
    if (raw_path.find('\0') != std::string_view::npos) {
        error_out = "Access denied: path contains embedded NUL byte";
        return false;
    }
    if (raw_path.rfind("\\\\?\\", 0) == 0 || raw_path.rfind("\\\\.\\", 0) == 0 ||
        raw_path.rfind("//?/", 0) == 0 || raw_path.rfind("//./", 0) == 0) {
        error_out = "Access denied: Windows device namespace path is blocked: " + std::string(raw_path);
        return false;
    }
    bool is_unc = (raw_path.size() >= 2 &&
                   ((raw_path[0] == '\\' && raw_path[1] == '\\') ||
                    (raw_path[0] == '/' && raw_path[1] == '/')));
    if (is_unc && !(allow_outside || scope == FilesystemScope::FullPc)) {
        error_out = "Access denied: UNC/network share paths are blocked outside Full PC scope: " + std::string(raw_path);
        return false;
    }

    std::string expanded = expand_tilde_path(raw_path);
    size_t first_colon = expanded.find(':');
    if (first_colon != std::string::npos) {
        bool valid_drive_colon = (first_colon == 1 && std::isalpha(static_cast<unsigned char>(expanded[0])));
        size_t next_colon = expanded.find(':', first_colon + 1);
        if (!valid_drive_colon || next_colon != std::string::npos) {
            error_out = "Access denied: NTFS Alternate Data Stream or malformed colon in path: " + std::string(raw_path);
            return false;
        }
    }

    std::filesystem::path candidate(expanded);
    for (const auto& comp : candidate) {
        std::string cs = comp.string();
        if (!cs.empty() && cs != "." && cs != ".." && is_reserved_win_device_component(cs)) {
            error_out = "Access denied: reserved Windows device name in path: " + std::string(raw_path);
            return false;
        }
    }

    if (candidate.is_relative()) {
        candidate = root / candidate;
    }

    // 2. Fail-closed canonicalization resolving all symlinks & Windows junctions
    std::filesystem::path norm_cand = candidate.lexically_normal();
    std::filesystem::path probe = norm_cand;
    std::vector<std::filesystem::path> tail_parts;
    std::error_code ec;

    while (!probe.empty()) {
        ec.clear();
        auto st = std::filesystem::symlink_status(probe, ec);
        if (!ec && st.type() != std::filesystem::file_type::not_found) {
            break;
        }
        auto parent = probe.parent_path();
        if (parent == probe) break;
        tail_parts.push_back(probe.filename());
        probe = parent;
    }

    ec.clear();
    auto probe_st = std::filesystem::symlink_status(probe, ec);
    std::filesystem::path resolved;
    if (!ec && probe_st.type() == std::filesystem::file_type::symlink) {
        std::error_code can_ec;
        resolved = std::filesystem::canonical(probe, can_ec);
        if (can_ec) {
            std::error_code rl_ec;
            auto link_target = std::filesystem::read_symlink(probe, rl_ec);
            if (rl_ec) {
                error_out = "Access denied: failed to resolve symlink target for '" + std::string(raw_path) + "'";
                return false;
            }
            if (link_target.is_relative()) link_target = probe.parent_path() / link_target;
            resolved = link_target.lexically_normal();
        }
    } else {
        std::error_code can_ec;
        resolved = std::filesystem::canonical(probe, can_ec);
        if (can_ec) {
            error_out = "Access denied: cannot canonicalize existing ancestor for '" + std::string(raw_path) +
                        "' (" + can_ec.message() + ")";
            return false;
        }
    }

    for (auto it = tail_parts.rbegin(); it != tail_parts.rend(); ++it) {
        if (*it == "..") {
            error_out = "Access denied: path traversal component rejected in '" + std::string(raw_path) + "'";
            return false;
        }
        resolved /= *it;
    }
    resolved = resolved.lexically_normal();

    bool permitted = false;
    if (allow_outside || scope == FilesystemScope::FullPc) {
        permitted = true;
    } else if (scope == FilesystemScope::WholeDrive) {
        permitted = is_same_drive_or_root(resolved, root);
    } else if (scope == FilesystemScope::AllowedFolders) {
        permitted = is_subpath(resolved, root);
        if (!permitted) {
            for (const auto& extra : extras) {
                if (is_subpath(resolved, extra)) {
                    permitted = true;
                    break;
                }
            }
        }
    } else {
        permitted = is_subpath(resolved, root);
    }

    if (!permitted) {
        error_out = "Access denied: path '" + std::string(raw_path) +
                    "' resolves outside allowed scope '" + filesystem_scope_to_string(scope) +
                    "' (resolved: '" + resolved.string() + "', workspace root: '" + root.string() +
                    "'). Add the folder in Settings -> Allowed Folders or adjust OS Sandbox / PC File Access.";
        return false;
    }

    out_path = std::move(resolved);
    return true;
}

SandboxCommandSpec LocalToolExecutor::make_sandbox_spec(std::string command,
                                                        std::filesystem::path cwd,
                                                        std::string shell,
                                                        int timeout_sec,
                                                        bool preserve_github_env) const {
    SandboxCommandSpec spec;
    spec.command = std::move(command);
    spec.cwd = std::move(cwd);
    spec.shell = std::move(shell);
    spec.timeout_sec = timeout_sec;
    spec.preserve_github_env = preserve_github_env;
    std::lock_guard<std::mutex> lock(mutex_);
    spec.policy = sandbox_policy_;
    spec.workspace_root = workspace_root_;
    spec.allowed_folders = allowed_folders_;
    spec.protect_git_internals = protect_git_internals_;
    return spec;
}

bool LocalToolExecutor::check_approval(const ToolApprovalRequest& req) {
    ApprovalCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!req.is_mutating) {
            return true;
        }
        if (approval_mode_ == ApprovalMode::ReadOnly || sandbox_policy_ == SandboxPolicy::ReadOnly) {
            return false;
        }
        if (approval_mode_ == ApprovalMode::UnrestrictedAuto) {
            return true;
        }
        if (!req.requires_explicit_confirm) {
            if (approval_mode_ == ApprovalMode::FullAuto) {
                return true;
            }
            if (approval_mode_ == ApprovalMode::AutoEdit &&
                (req.tool_name == "write_file" || req.tool_name == "edit_file" ||
                 req.tool_name == "apply_patch" || req.tool_name == "move_file")) {
                return true;
            }
            if (session_always_allowed_.count(req.tool_name) > 0) {
                return true;
            }
        }
        cb = approval_cb_;
    }

    if (!cb) {
        return false;
    }
    ApprovalDecision decision = cb(req);
    if (decision == ApprovalDecision::AllowAlwaysForTool) {
        if (!req.requires_explicit_confirm) {
            std::lock_guard<std::mutex> lock(mutex_);
            session_always_allowed_.insert(req.tool_name);
        }
        return true;
    }
    return decision == ApprovalDecision::AllowOnce;
}

ToolExecutionResult LocalToolExecutor::execute(const std::string& tool_name,
                                               const Json& args,
                                               std::atomic<bool>* cancel_flag) {
    auto t0 = std::chrono::steady_clock::now();
    ToolExecutionResult res;
    std::string risk_label = "safe";
    if (tool_name == "run_command" || tool_name == "start_background_command") {
        auto risk = classify_command_risk(args.get("command").as_string_or(""), sandbox_policy());
        risk_label = command_risk_level_to_string(risk.level);
    }

    try {
        if (tool_name == "read_file") res = tool_read_file(args);
        else if (tool_name == "read_multiple_files") res = tool_read_multiple_files(args);
        else if (tool_name == "write_file") res = tool_write_file(args);
        else if (tool_name == "edit_file") res = tool_edit_file(args);
        else if (tool_name == "apply_patch") res = tool_apply_patch(args);
        else if (tool_name == "move_file") res = tool_move_file(args);
        else if (tool_name == "delete_file") res = tool_delete_file(args);
        else if (tool_name == "revert_file") res = tool_revert_file(args, cancel_flag);
        else if (tool_name == "get_file_info") res = tool_get_file_info(args);
        else if (tool_name == "list_dir") res = tool_list_dir(args);
        else if (tool_name == "list_drives") res = tool_list_drives(args);
        else if (tool_name == "glob_files" || tool_name == "search_files") res = tool_glob_files(args);
        else if (tool_name == "grep_search" || tool_name == "search_content") res = tool_grep_search(args);
        else if (tool_name == "find_symbol") res = tool_find_symbol(args);
        else if (tool_name == "run_command") res = tool_run_command(args, cancel_flag);
        else if (tool_name == "start_background_command") res = tool_start_background_command(args);
        else if (tool_name == "get_background_output") res = tool_get_background_output(args);
        else if (tool_name == "stop_background_command") res = tool_stop_background_command(args);
        else if (tool_name == "git_status") res = tool_git_status(args, cancel_flag);
        else if (tool_name == "git_diff") res = tool_git_diff(args, cancel_flag);
        else if (tool_name == "git_log") res = tool_git_log(args, cancel_flag);
        else if (tool_name == "git_branch") res = tool_git_branch(args, cancel_flag);
        else if (tool_name == "git_commit") res = tool_git_commit(args, cancel_flag);
        else if (tool_name == "github_cli") res = tool_github_cli(args, cancel_flag);
        else if (tool_name == "get_system_info") res = tool_get_system_info(args, cancel_flag);
        else if (tool_name == "todo_write") res = tool_todo_write(args);
        else if (tool_name == "todo_read") res = tool_todo_read(args);
        else if (tool_name == "get_project_info") res = tool_get_project_info(args);
        else if (tool_name == "analyze_project") res = tool_analyze_project(args);
        else if (tool_name == "verify_project") res = tool_verify_project(args, cancel_flag);
        else if (tool_name == "parse_errors") res = tool_parse_errors(args);
        else if (tool_name == "github_cloud_compile") res = tool_github_cloud_compile(args, cancel_flag);
        else if (tool_name == "rollback_edits") res = tool_rollback_edits(args);
        else {
            res.ok = false;
            res.output = "Unknown local tool: " + tool_name;
        }
    } catch (const std::exception& ex) {
        res.ok = false;
        res.output = std::string("Tool execution exception: ") + ex.what();
    }

    if (redact_secrets_enabled() && should_redact_tool_output(tool_name) && !res.output.empty()) {
        res.output = redact_secrets(res.output);
    }

    auto dur_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
    AuditLogEntry ae;
    ae.timestamp = audit_timestamp_now();
    ae.tool_name = tool_name;
    std::string sum = args.get("path").as_string_or(
        args.get("command").as_string_or(
            args.get("pattern").as_string_or(
                args.get("symbol").as_string_or(
                    args.get("action").as_string_or("")))));
    if (sum.size() > 140) sum = sum.substr(0, 140) + "...";
    ae.summary = sum;
    ae.sandbox_policy = sandbox_policy_to_string(sandbox_policy());
    ae.risk_level = risk_label;
    if (res.output.rfind("sandbox: ", 0) == 0) {
        size_t nl = res.output.find('\n');
        ae.sandbox_backend = res.output.substr(9, nl == std::string::npos ? std::string::npos : nl - 9);
    }
    ae.decision = res.denied
                      ? "denied"
                      : (res.ok ? (approval_mode() == ApprovalMode::UnrestrictedAuto ? "auto_unrestricted" : "ok") : "error");
    ae.ok = res.ok;
    ae.duration_ms = dur_ms;
    record_audit(ae);
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_read_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty()) {
        res.output = "Missing required argument: path";
        return res;
    }
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(target, ec) || std::filesystem::is_directory(target, ec)) {
        res.output = "File not found (or is a directory): " + target.string();
        return res;
    }
    std::string content;
    if (!read_file_bytes(target, kMaxReadFileBytes, content, err)) {
        res.output = err;
        return res;
    }
    if (is_binary_buffer(content)) {
        res.output = "Refusing to display binary file (" + std::to_string(content.size()) + " bytes): " + target.string();
        return res;
    }

    int64_t offset = std::max<int64_t>(1, args.get("offset").as_int(1));
    int64_t limit = std::clamp<int64_t>(args.get("limit").as_int(250), 1, 2000);

    std::istringstream iss(content);
    std::ostringstream oss;
    std::string line;
    int64_t line_no = 0;
    int64_t shown = 0;
    bool truncated = false;
    while (std::getline(iss, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line_no < offset) continue;
        if (shown >= limit) {
            truncated = true;
            continue;
        }
        std::string formatted = std::to_string(line_no) + ": " + line + "\n";
        if (oss.tellp() + static_cast<std::streamoff>(formatted.size()) > static_cast<std::streamoff>(kMaxOutputChars)) {
            truncated = true;
            break;
        }
        oss << formatted;
        ++shown;
    }
    if (truncated) {
        oss << "... [truncated; total lines: " << line_no << ", next offset: " << (offset + shown) << "]\n";
    }
    res.ok = true;
    res.output = oss.str();
    if (res.output.empty()) {
        res.output = "(empty file or offset past EOF; total lines: " + std::to_string(line_no) + ")";
    }
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_write_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty() || !args.contains("content") || !args.get("content").is_string()) {
        res.output = "Missing required arguments: path (string) and content (string)";
        return res;
    }
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    const std::string& new_content = args.get("content").as_string();
    std::string old_content;
    std::error_code ec;
    bool existed = std::filesystem::exists(target, ec) && std::filesystem::is_regular_file(target, ec);
    if (existed) {
        read_file_bytes(target, kMaxReadFileBytes, old_content, err);
    }

    std::string diff_plain = generate_unified_diff(raw_path, old_content, new_content, 3, false);
    std::string diff_color = generate_unified_diff(raw_path, old_content, new_content, 3, true);
    res.diff_preview = diff_plain;
    res.edited_path = raw_path;
    res.previous_content = old_content;
    res.had_previous_file = existed;

    ToolApprovalRequest req;
    req.tool_name = "write_file";
    req.summary = (existed ? "Overwrite " : "Create ") + target.string() +
                  " (" + std::to_string(new_content.size()) + " bytes)";
    req.preview_diff_or_cmd = diff_color.empty() ? "(identical content)" : diff_color;
    req.is_mutating = true;
    if (protect_git_internals_enabled() && is_protected_git_path(target)) {
        req.requires_explicit_confirm = true;
        req.risk_level = "critical";
        req.summary = "[PROTECTED .git INTERNALS] " + req.summary;
    }

    if (!check_approval(req)) {
        res.denied = true;
        res.output = (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                         ? ("Blocked in read-only mode/sandbox: write_file on " + raw_path)
                         : ("User denied write_file on " + raw_path);
        return res;
    }

    if (!write_file_atomic(target, new_content, err)) {
        res.output = err;
        return res;
    }
    push_undo_snapshot(target, old_content, existed, "write_file");
    res.ok = true;
    res.output = std::string(existed ? "Updated " : "Created ") + target.string() +
                 " (" + std::to_string(new_content.size()) + " bytes)";
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_edit_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty() || !args.get("old_string").is_string() || !args.get("new_string").is_string()) {
        res.output = "Missing required arguments: path, old_string, new_string";
        return res;
    }
    const std::string& old_str = args.get("old_string").as_string();
    const std::string& new_str = args.get("new_string").as_string();
    bool replace_all = args.get("replace_all").as_bool(false);
    int64_t expected_repl = args.contains("expected_replacements") ? args.get("expected_replacements").as_int(0) : 0;

    if (old_str.empty()) {
        res.output = "old_string must not be empty (use write_file to create or replace a file)";
        return res;
    }

    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    std::string content;
    if (!read_file_bytes(target, kMaxReadFileBytes, content, err)) {
        res.output = err;
        return res;
    }
    if (is_binary_buffer(content)) {
        res.output = "Refusing to edit binary file: " + target.string();
        return res;
    }

    size_t count = 0;
    size_t pos = 0;
    while ((pos = content.find(old_str, pos)) != std::string::npos) {
        ++count;
        pos += old_str.size();
    }
    if (count == 0) {
        res.output = "old_string not found in " + raw_path + " (read the file first to match exact whitespace/newlines)";
        return res;
    }
    if (expected_repl > 0) {
        if (static_cast<int64_t>(count) != expected_repl) {
            res.output = "Expected " + std::to_string(expected_repl) + " occurrences of old_string in " +
                         raw_path + ", found " + std::to_string(count);
            return res;
        }
        replace_all = true;
    } else if (count > 1 && !replace_all) {
        res.output = "old_string matched " + std::to_string(count) +
                     " times in " + raw_path + "; provide more context or set replace_all=true";
        return res;
    }

    std::string updated;
    updated.reserve(content.size());
    size_t cur = 0;
    while (true) {
        size_t found = content.find(old_str, cur);
        if (found == std::string::npos) {
            updated.append(content.substr(cur));
            break;
        }
        updated.append(content.substr(cur, found - cur));
        updated.append(new_str);
        cur = found + old_str.size();
        if (!replace_all) {
            updated.append(content.substr(cur));
            break;
        }
    }

    std::string diff_plain = generate_unified_diff(raw_path, content, updated, 3, false);
    std::string diff_color = generate_unified_diff(raw_path, content, updated, 3, true);
    res.diff_preview = diff_plain;
    res.edited_path = raw_path;
    res.previous_content = content;
    res.had_previous_file = true;

    ToolApprovalRequest req;
    req.tool_name = "edit_file";
    req.summary = "Edit " + target.string() + " (" + std::to_string(replace_all ? count : 1) + " replacement(s))";
    req.preview_diff_or_cmd = diff_color;
    req.is_mutating = true;
    if (protect_git_internals_enabled() && is_protected_git_path(target)) {
        req.requires_explicit_confirm = true;
        req.risk_level = "critical";
        req.summary = "[PROTECTED .git INTERNALS] " + req.summary;
    }

    if (!check_approval(req)) {
        res.denied = true;
        res.output = (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                         ? ("Blocked in read-only mode/sandbox: edit_file on " + raw_path)
                         : ("User denied edit_file on " + raw_path);
        return res;
    }

    if (!write_file_atomic(target, updated, err)) {
        res.output = err;
        return res;
    }
    push_undo_snapshot(target, content, true, "edit_file");
    res.ok = true;
    res.output = "Edited " + target.string() + " (" + std::to_string(replace_all ? count : 1) +
                 " replacement(s))\n" + diff_plain;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_apply_patch(const Json& args) {
    ToolExecutionResult res;
    std::string patch_text = args.get("patch").as_string_or("");
    if (patch_text.empty()) {
        res.output = "Missing required argument: patch (Codex *** Begin Patch ... *** End Patch format)";
        return res;
    }

    bool dummy_nl = false;
    std::vector<std::string> plines = split_lines_exact(patch_text, dummy_nl);

    size_t idx = 0;
    while (idx < plines.size() && plines[idx].empty()) ++idx;
    if (idx < plines.size() && plines[idx] == "*** Begin Patch") ++idx;

    enum class OpKind { Add, Update, Delete };
    struct PlannedOp {
        OpKind kind;
        std::string raw_path;
        std::string move_raw_path;
        std::filesystem::path target;
        std::filesystem::path move_target;
        std::string old_content;
        std::string new_content;
        bool existed = false;
    };
    std::vector<PlannedOp> plan;

    auto starts_with = [](const std::string& s, const char* prefix) {
        return s.rfind(prefix, 0) == 0;
    };

    while (idx < plines.size()) {
        const std::string& line = plines[idx];
        if (line == "*** End Patch") break;
        if (line.empty()) { ++idx; continue; }

        if (starts_with(line, "*** Add File: ")) {
            PlannedOp op;
            op.kind = OpKind::Add;
            op.raw_path = line.substr(14);
            std::string err;
            if (!resolve_safe_path(op.raw_path, op.target, err)) {
                res.output = "Patch rejected: " + err;
                return res;
            }
            ++idx;
            std::vector<std::string> added;
            while (idx < plines.size() && !starts_with(plines[idx], "*** ")) {
                if (!plines[idx].empty() && plines[idx][0] == '+') {
                    added.push_back(plines[idx].substr(1));
                } else {
                    added.push_back(plines[idx]);
                }
                ++idx;
            }
            op.new_content = join_lines_exact(added, !added.empty());
            std::error_code ec;
            op.existed = std::filesystem::exists(op.target, ec) && std::filesystem::is_regular_file(op.target, ec);
            if (op.existed) read_file_bytes(op.target, kMaxReadFileBytes, op.old_content, err);
            plan.push_back(std::move(op));
        } else if (starts_with(line, "*** Delete File: ")) {
            PlannedOp op;
            op.kind = OpKind::Delete;
            op.raw_path = line.substr(17);
            std::string err;
            if (!resolve_safe_path(op.raw_path, op.target, err)) {
                res.output = "Patch rejected: " + err;
                return res;
            }
            std::error_code ec;
            if (!std::filesystem::exists(op.target, ec) || !std::filesystem::is_regular_file(op.target, ec)) {
                res.output = "Patch failed: file to delete does not exist: " + op.raw_path;
                return res;
            }
            op.existed = true;
            read_file_bytes(op.target, kMaxReadFileBytes, op.old_content, err);
            ++idx;
            plan.push_back(std::move(op));
        } else if (starts_with(line, "*** Update File: ")) {
            PlannedOp op;
            op.kind = OpKind::Update;
            op.raw_path = line.substr(17);
            std::string err;
            if (!resolve_safe_path(op.raw_path, op.target, err)) {
                res.output = "Patch rejected: " + err;
                return res;
            }
            ++idx;
            if (idx < plines.size() && starts_with(plines[idx], "*** Move to: ")) {
                op.move_raw_path = plines[idx].substr(13);
                if (!resolve_safe_path(op.move_raw_path, op.move_target, err)) {
                    res.output = "Patch move target rejected: " + err;
                    return res;
                }
                ++idx;
            }
            if (!read_file_bytes(op.target, kMaxReadFileBytes, op.old_content, err)) {
                res.output = "Patch failed reading " + op.raw_path + ": " + err;
                return res;
            }
            if (is_binary_buffer(op.old_content)) {
                res.output = "Patch refused on binary file: " + op.raw_path;
                return res;
            }
            op.existed = true;

            bool had_nl = false;
            std::vector<std::string> cur_lines = split_lines_exact(op.old_content, had_nl);

            // Parse one or more hunks until next "*** " header
            while (idx < plines.size() && !starts_with(plines[idx], "*** ")) {
                if (starts_with(plines[idx], "@@")) {
                    ++idx;
                }
                std::vector<std::string> old_seq;
                std::vector<std::string> new_seq;
                while (idx < plines.size() && !starts_with(plines[idx], "*** ") && !starts_with(plines[idx], "@@")) {
                    const std::string& hl = plines[idx];
                    if (hl == "*** End of File") {
                        ++idx;
                        break;
                    }
                    if (!hl.empty() && hl[0] == ' ') {
                        old_seq.push_back(hl.substr(1));
                        new_seq.push_back(hl.substr(1));
                    } else if (!hl.empty() && hl[0] == '-') {
                        old_seq.push_back(hl.substr(1));
                    } else if (!hl.empty() && hl[0] == '+') {
                        new_seq.push_back(hl.substr(1));
                    } else if (hl.empty()) {
                        old_seq.push_back("");
                        new_seq.push_back("");
                    } else {
                        res.output = "Invalid patch hunk line in " + op.raw_path + ": '" + hl + "'";
                        return res;
                    }
                    ++idx;
                }
                if (old_seq.empty() && new_seq.empty()) continue;

                // Locate exact match of old_seq in cur_lines
                if (old_seq.empty()) {
                    cur_lines.insert(cur_lines.end(), new_seq.begin(), new_seq.end());
                    continue;
                }
                size_t match_pos = std::string::npos;
                for (size_t i = 0; i + old_seq.size() <= cur_lines.size(); ++i) {
                    bool eq = true;
                    for (size_t j = 0; j < old_seq.size(); ++j) {
                        if (cur_lines[i + j] != old_seq[j]) { eq = false; break; }
                    }
                    if (eq) {
                        match_pos = i;
                        break;
                    }
                }
                if (match_pos == std::string::npos) {
                    res.output = "Patch hunk failed to match context in " + op.raw_path +
                                 " (first expected line: '" + old_seq[0] + "')";
                    return res;
                }
                cur_lines.erase(cur_lines.begin() + static_cast<std::ptrdiff_t>(match_pos),
                                cur_lines.begin() + static_cast<std::ptrdiff_t>(match_pos + old_seq.size()));
                cur_lines.insert(cur_lines.begin() + static_cast<std::ptrdiff_t>(match_pos),
                                 new_seq.begin(), new_seq.end());
            }

            op.new_content = join_lines_exact(cur_lines, had_nl || !cur_lines.empty());
            plan.push_back(std::move(op));
        } else {
            res.output = "Unrecognized patch directive: '" + line + "'";
            return res;
        }
    }

    if (plan.empty()) {
        res.output = "Patch contained no file operations";
        return res;
    }

    std::ostringstream combined_diff_plain;
    std::ostringstream combined_diff_color;
    for (const auto& op : plan) {
        if (op.kind == OpKind::Delete) {
            combined_diff_plain << generate_unified_diff(op.raw_path, op.old_content, "", 3, false);
            combined_diff_color << generate_unified_diff(op.raw_path, op.old_content, "", 3, true);
        } else {
            std::string label = op.move_raw_path.empty() ? op.raw_path : (op.raw_path + " -> " + op.move_raw_path);
            combined_diff_plain << generate_unified_diff(label, op.old_content, op.new_content, 3, false);
            combined_diff_color << generate_unified_diff(label, op.old_content, op.new_content, 3, true);
        }
    }

    res.diff_preview = combined_diff_plain.str();
    if (plan.size() == 1 && plan[0].move_raw_path.empty()) {
        res.edited_path = plan[0].raw_path;
        res.previous_content = plan[0].old_content;
        res.had_previous_file = plan[0].existed;
    }

    ToolApprovalRequest req;
    req.tool_name = "apply_patch";
    req.summary = "Apply patch across " + std::to_string(plan.size()) + " file(s)";
    req.preview_diff_or_cmd = combined_diff_color.str();
    req.is_mutating = true;
    if (protect_git_internals_enabled()) {
        for (const auto& op : plan) {
            if (is_protected_git_path(op.target) ||
                (!op.move_raw_path.empty() && is_protected_git_path(op.move_target))) {
                req.requires_explicit_confirm = true;
                req.risk_level = "critical";
                req.summary = "[PROTECTED .git INTERNALS] " + req.summary;
                break;
            }
        }
    }

    if (!check_approval(req)) {
        res.denied = true;
        res.output = (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                         ? "Blocked in read-only mode/sandbox: apply_patch"
                         : "User denied apply_patch";
        return res;
    }

    std::ostringstream summary;
    summary << "Applied patch cleanly (" << plan.size() << " file operation(s)):\n";
    std::error_code ec;
    for (const auto& op : plan) {
        std::string err;
        if (op.kind == OpKind::Delete) {
            if (!std::filesystem::remove(op.target, ec) || ec) {
                res.output = "Failed deleting " + op.raw_path + ": " + ec.message();
                return res;
            }
            push_undo_snapshot(op.target, op.old_content, true, "apply_patch");
            summary << "  D " << op.raw_path << "\n";
        } else if (op.kind == OpKind::Add) {
            if (!write_file_atomic(op.target, op.new_content, err)) {
                res.output = "Failed creating " + op.raw_path + ": " + err;
                return res;
            }
            push_undo_snapshot(op.target, "", false, "apply_patch");
            summary << "  A " << op.raw_path << "\n";
        } else {
            std::filesystem::path dest = op.move_raw_path.empty() ? op.target : op.move_target;
            if (!write_file_atomic(dest, op.new_content, err)) {
                res.output = "Failed updating " + dest.string() + ": " + err;
                return res;
            }
            push_undo_snapshot(dest, op.old_content, true, "apply_patch");
            if (!op.move_raw_path.empty() && dest != op.target) {
                std::filesystem::remove(op.target, ec);
                summary << "  R " << op.raw_path << " -> " << op.move_raw_path << "\n";
            } else {
                summary << "  M " << op.raw_path << "\n";
            }
        }
    }

    res.ok = true;
    res.output = summary.str() + "\n" + res.diff_preview;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_move_file(const Json& args) {
    ToolExecutionResult res;
    std::string src_raw = args.get("source").as_string_or("");
    std::string dst_raw = args.get("destination").as_string_or("");
    if (src_raw.empty() || dst_raw.empty()) {
        res.output = "Missing required arguments: source and destination";
        return res;
    }

    std::filesystem::path src, dst;
    std::string err;
    if (!resolve_safe_path(src_raw, src, err)) {
        res.output = err;
        return res;
    }
    if (!resolve_safe_path(dst_raw, dst, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(src, ec)) {
        res.output = "Source path does not exist: " + src.string();
        return res;
    }

    ToolApprovalRequest req;
    req.tool_name = "move_file";
    req.summary = "Move " + src.string() + " -> " + dst.string();
    req.preview_diff_or_cmd = "MOVE " + src.string() + " -> " + dst.string();
    req.is_mutating = true;
    if (protect_git_internals_enabled() && (is_protected_git_path(src) || is_protected_git_path(dst))) {
        req.requires_explicit_confirm = true;
        req.risk_level = "critical";
        req.summary = "[PROTECTED .git INTERNALS] " + req.summary;
    }

    if (!check_approval(req)) {
        res.denied = true;
        res.output = (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                         ? ("Blocked in read-only mode/sandbox: move_file " + src_raw)
                         : ("User denied move_file " + src_raw + " -> " + dst_raw);
        return res;
    }

    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
    }
    std::filesystem::rename(src, dst, ec);
    if (ec) {
        if (std::filesystem::is_regular_file(src)) {
            ec.clear();
            std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
            if (!ec) {
                std::filesystem::remove(src, ec);
            }
        }
    }
    if (ec) {
        res.output = "Failed to move path: " + ec.message();
        return res;
    }
    res.ok = true;
    res.output = "Moved " + src.string() + " -> " + dst.string();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_delete_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty()) {
        res.output = "Missing required argument: path";
        return res;
    }
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    if (target == workspace_root()) {
        res.output = "Refusing to delete workspace root directory";
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(target, ec)) {
        res.output = "File does not exist: " + target.string();
        return res;
    }
    if (std::filesystem::is_directory(target, ec)) {
        res.output = "Refusing to delete directory with delete_file (use run_command explicitly if intended)";
        return res;
    }

    std::string old_content;
    std::string read_err;
    if (read_file_bytes(target, kMaxReadFileBytes, old_content, read_err) && !is_binary_buffer(old_content)) {
        res.edited_path = raw_path;
        res.previous_content = old_content;
        res.had_previous_file = true;
        res.diff_preview = generate_unified_diff(raw_path, old_content, "", 3, false);
    }

    ToolApprovalRequest req;
    req.tool_name = "delete_file";
    req.summary = "Delete file " + target.string();
    req.preview_diff_or_cmd = "REMOVE " + target.string();
    req.is_mutating = true;
    if (protect_git_internals_enabled() && is_protected_git_path(target)) {
        req.requires_explicit_confirm = true;
        req.risk_level = "critical";
        req.summary = "[PROTECTED .git INTERNALS] " + req.summary;
    }

    if (!check_approval(req)) {
        res.denied = true;
        res.output = (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                         ? ("Blocked in read-only mode/sandbox: delete_file on " + raw_path)
                         : ("User denied delete_file on " + raw_path);
        return res;
    }

    if (!std::filesystem::remove(target, ec) || ec) {
        res.output = "Failed to delete file: " + ec.message();
        return res;
    }
    if (res.had_previous_file) {
        push_undo_snapshot(target, old_content, true, "delete_file");
    }
    res.ok = true;
    res.output = "Deleted " + target.string();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_get_file_info(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty()) {
        res.output = "Missing required argument: path";
        return res;
    }
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(target, ec)) {
        res.output = "Path does not exist: " + target.string();
        return res;
    }

    bool is_dir = std::filesystem::is_directory(target, ec);
    bool is_reg = std::filesystem::is_regular_file(target, ec);
    bool is_sym = std::filesystem::is_symlink(target, ec);

    std::ostringstream oss;
    oss << "Path: " << target.string() << "\n"
        << "Type: " << (is_dir ? "directory" : (is_reg ? "file" : "other"))
        << (is_sym ? " (symlink)" : "") << "\n";

    if (is_reg) {
        auto sz = std::filesystem::file_size(target, ec);
        oss << "Size: " << (ec ? 0 : sz) << " bytes\n";
        if (!ec && sz <= 8u * 1024u * 1024u) {
            std::string content, rerr;
            if (read_file_bytes(target, 8u * 1024u * 1024u, content, rerr)) {
                bool bin = is_binary_buffer(content);
                oss << "Binary: " << (bin ? "yes" : "no") << "\n";
                oss << "SHA-256: " << compute_sha256_hex(content) << "\n";
                if (!bin) {
                    size_t lines = content.empty() ? 0 : static_cast<size_t>(std::count(content.begin(), content.end(), '\n')) + (content.back() == '\n' ? 0 : 1);
                    oss << "Lines: " << lines << "\n";
                }
            }
        }
    }
    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_list_dir(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or(".");
    int64_t max_entries = std::clamp<int64_t>(args.get("max_entries").as_int(200), 1, 2000);
    bool recursive = args.get("recursive").as_bool(false);
    int64_t max_depth = std::clamp<int64_t>(args.get("max_depth").as_int(2), 1, 8);
    bool include_hidden = args.get("include_hidden").as_bool(false);

    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(target, ec) || !std::filesystem::is_directory(target, ec)) {
        res.output = "Directory not found: " + target.string();
        return res;
    }

    struct Entry {
        std::string name;
        bool is_dir;
        uintmax_t size;
    };
    std::vector<Entry> entries;

    if (recursive) {
        std::filesystem::recursive_directory_iterator it(
            target, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; !ec && it != end && static_cast<int64_t>(entries.size()) < max_entries + 50; it.increment(ec)) {
            std::error_code e2;
            std::string fname = it->path().filename().string();
            bool is_d = it->is_directory(e2);
            if (!include_hidden && !fname.empty() && fname[0] == '.') {
                if (is_d) it.disable_recursion_pending();
                continue;
            }
            if (is_d && should_skip_dir_name(fname)) {
                it.disable_recursion_pending();
                continue;
            }
            if (is_d && it.depth() + 1 >= max_depth) {
                it.disable_recursion_pending();
            }
            auto rel = std::filesystem::relative(it->path(), target, e2);
            if (e2) continue;
            uintmax_t sz = is_d ? 0 : it->file_size(e2);
            entries.push_back({normalize_slashes(rel.string()), is_d, sz});
        }
    } else {
        for (const auto& de : std::filesystem::directory_iterator(
                 target, std::filesystem::directory_options::skip_permission_denied, ec)) {
            std::error_code e2;
            std::string fname = de.path().filename().string();
            if (!include_hidden && !fname.empty() && fname[0] == '.') continue;
            bool is_d = de.is_directory(e2);
            uintmax_t sz = is_d ? 0 : de.file_size(e2);
            entries.push_back({fname, is_d, sz});
        }
    }

    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
        return a.name < b.name;
    });

    std::ostringstream oss;
    oss << "Directory: " << target.string() << "\n";
    int64_t shown = 0;
    for (const auto& e : entries) {
        if (shown >= max_entries) {
            oss << "... (" << (entries.size() - static_cast<size_t>(shown)) << " more entries)\n";
            break;
        }
        if (e.is_dir) {
            oss << e.name << "/\n";
        } else {
            oss << e.name << " (" << e.size << " B)\n";
        }
        ++shown;
    }
    if (shown == 0) oss << "(empty directory)\n";
    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_list_drives(const Json&) {
    ToolExecutionResult res;
    std::ostringstream oss;
    oss << "Active workspace: " << workspace_root().string() << "\n";
    oss << "Filesystem access scope: " << describe_access_scope() << "\n";
    oss << "OS Sandbox: " << describe_sandbox_status() << "\n";
    oss << "Available drives / roots:\n";

#ifdef _WIN32
    auto drives = enumerate_system_drives();
    for (const auto& drv : drives) {
        std::wstring drv_w = utf8_to_wide_lt(drv);
        UINT dtype = GetDriveTypeW(drv_w.c_str());
        const char* kind = "Unknown";
        switch (dtype) {
            case DRIVE_FIXED: kind = "Fixed"; break;
            case DRIVE_REMOVABLE: kind = "Removable"; break;
            case DRIVE_REMOTE: kind = "Network"; break;
            case DRIVE_CDROM: kind = "CD-ROM"; break;
            case DRIVE_RAMDISK: kind = "RAM"; break;
            default: break;
        }
        ULARGE_INTEGER avail{}, total{};
        oss << "  " << drv << " [" << kind << "]";
        if (GetDiskFreeSpaceExW(drv_w.c_str(), &avail, &total, nullptr) && total.QuadPart > 0) {
            double total_gb = static_cast<double>(total.QuadPart) / (1024.0 * 1024.0 * 1024.0);
            double free_gb = static_cast<double>(avail.QuadPart) / (1024.0 * 1024.0 * 1024.0);
            oss << "  " << std::fixed << std::setprecision(1) << free_gb << " GB free / " << total_gb << " GB total";
        }
        oss << "\n";
    }
#else
    for (const auto& d : enumerate_system_drives()) {
        oss << "  " << d << "\n";
    }
#endif
    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_glob_files(const Json& args) {
    ToolExecutionResult res;
    std::string pattern = args.get("pattern").as_string_or("**/*");
    std::string raw_path = args.get("path").as_string_or(args.get("directory").as_string_or("."));
    int64_t max_results = std::clamp<int64_t>(args.get("max_results").as_int(args.get("limit").as_int(200)), 1, 2000);

    std::filesystem::path root;
    std::string err;
    if (!resolve_safe_path(raw_path, root, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        res.output = "Base directory not found: " + root.string();
        return res;
    }

    pattern = normalize_slashes(pattern);
    std::vector<std::string> matches;
    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    std::filesystem::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) {
            if (should_skip_dir_name(it->path().filename().string())) {
                it.disable_recursion_pending();
            }
            continue;
        }
        auto rel = std::filesystem::relative(it->path(), root, e2);
        if (e2) continue;
        std::string rel_s = normalize_slashes(rel.string());
        if (glob_match(pattern, rel_s)) {
            matches.push_back(std::move(rel_s));
            if (static_cast<int64_t>(matches.size()) >= max_results) break;
        }
    }
    std::sort(matches.begin(), matches.end());
    std::ostringstream oss;
    for (const auto& m : matches) oss << m << "\n";
    res.ok = true;
    res.output = matches.empty() ? "(no matching files)" : oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_read_multiple_files(const Json& args) {
    ToolExecutionResult res;
    if (!args.get("paths").is_array() || args.get("paths").as_array().empty()) {
        res.output = "Missing required argument: paths (array of up to 10 file paths)";
        return res;
    }
    int64_t max_lines = std::clamp<int64_t>(args.get("max_lines_per_file").as_int(200), 10, 1000);
    std::ostringstream oss;
    size_t count = 0;
    size_t ok_count = 0;
    for (const auto& item : args.get("paths").as_array()) {
        if (!item.is_string() || item.as_string().empty()) continue;
        if (count >= 10) {
            oss << "\n... [capped at 10 files per read_multiple_files call]\n";
            break;
        }
        ++count;
        Json sub = Json::object();
        sub.set("path", item.as_string());
        sub.set("offset", static_cast<int64_t>(1));
        sub.set("limit", max_lines);
        ToolExecutionResult r = tool_read_file(sub);
        oss << "=== FILE: " << item.as_string() << (r.ok ? "" : " [ERROR]") << " ===\n"
            << r.output << "\n";
        if (r.ok) ++ok_count;
        if (oss.tellp() > static_cast<std::streamoff>(kMaxOutputChars - 1024)) {
            oss << "... [combined batch output truncated]\n";
            break;
        }
    }
    res.ok = (ok_count > 0);
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_revert_file(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty()) {
        res.output = "Missing required argument: path";
        return res;
    }
    std::string mode = to_lower_copy(args.get("mode").as_string_or("auto"));
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }

    ToolApprovalRequest req;
    req.tool_name = "revert_file";
    req.summary = "Revert " + target.string() + " (mode=" + mode + ")";
    req.preview_diff_or_cmd = "REVERT (" + mode + ") " + target.string();
    req.is_mutating = true;
    if (!check_approval(req)) {
        res.denied = true;
        res.output = (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                         ? ("Blocked in read-only mode/sandbox: revert_file on " + raw_path)
                         : ("User denied revert_file on " + raw_path);
        return res;
    }

    if (mode == "snapshot" || mode == "auto") {
        std::string msg;
        if (revert_last_edit_for_path(raw_path, msg)) {
            res.ok = true;
            res.edited_path = raw_path;
            res.output = msg;
            return res;
        }
        if (mode == "snapshot") {
            res.output = msg;
            return res;
        }
    }

    std::filesystem::path root = workspace_root();
    std::error_code ec;
    auto rel = std::filesystem::relative(target, root, ec);
    std::string git_target = (!ec && !rel.empty()) ? normalize_slashes(rel.string()) : target.string();
    std::string cmd = "git -c safe.directory=* checkout -- " + quote_shell_arg(git_target);
    SandboxExecResult sr = run_sandboxed_command(make_sandbox_spec(cmd, root, "cmd", 30), cancel_flag);
    res.ok = sr.ok && sr.exit_code == 0;
    res.edited_path = raw_path;
    res.output = res.ok ? ("Reverted via git checkout: " + git_target)
                        : ("Failed reverting file (no session snapshot and git checkout exited " +
                           std::to_string(sr.exit_code) + "): " + sr.output);
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_grep_search(const Json& args) {
    ToolExecutionResult res;
    std::string pattern_str = args.get("pattern").as_string_or("");
    if (pattern_str.empty()) {
        res.output = "Missing required argument: pattern";
        return res;
    }
    std::string raw_path = args.get("path").as_string_or(".");
    std::string file_pattern = normalize_slashes(args.get("file_pattern").as_string_or(""));
    int64_t max_results = std::clamp<int64_t>(args.get("max_results").as_int(100), 1, 1000);
    bool icase = args.get("case_insensitive").as_bool(false);
    bool literal = args.get("literal").as_bool(false);
    bool files_only = args.get("files_only").as_bool(false);
    int64_t ctx_lines = std::clamp<int64_t>(args.get("context_lines").as_int(0), 0, 5);

    std::regex re;
    std::string literal_needle = icase ? to_lower_copy(pattern_str) : pattern_str;
    if (!literal) {
        try {
            auto flags = std::regex::ECMAScript;
            if (icase) flags |= std::regex::icase;
            re = std::regex(pattern_str, flags);
        } catch (const std::regex_error& ex) {
            res.output = std::string("Invalid regular expression (tip: pass literal=true for exact string search): ") + ex.what();
            return res;
        }
    }

    std::filesystem::path root;
    std::string err;
    if (!resolve_safe_path(raw_path, root, err)) {
        res.output = err;
        return res;
    }

    std::ostringstream oss;
    int64_t hits = 0;

    auto line_matches = [&](const std::string& line) -> bool {
        if (literal) {
            if (icase) return to_lower_copy(line).find(literal_needle) != std::string::npos;
            return line.find(literal_needle) != std::string::npos;
        }
        return std::regex_search(line, re);
    };

    auto scan_file = [&](const std::filesystem::path& file_path, const std::string& display) {
        if (!file_pattern.empty()) {
            std::string fname = file_path.filename().string();
            if (!glob_match(file_pattern, display) && !glob_match(file_pattern, fname)) {
                return;
            }
        }
        std::string content;
        std::string read_err;
        if (!read_file_bytes(file_path, 1024u * 1024u, content, read_err)) return;
        if (is_binary_buffer(content)) return;

        bool trailing_nl = false;
        std::vector<std::string> lines = split_lines_exact(content, trailing_nl);
        bool file_reported = false;
        for (size_t idx = 0; idx < lines.size() && hits < max_results; ++idx) {
            if (!line_matches(lines[idx])) continue;
            if (files_only) {
                if (!file_reported) {
                    oss << display << "\n";
                    file_reported = true;
                    ++hits;
                }
                break;
            }
            size_t b = (idx >= static_cast<size_t>(ctx_lines)) ? (idx - static_cast<size_t>(ctx_lines)) : 0;
            size_t e = std::min(lines.size() - 1, idx + static_cast<size_t>(ctx_lines));
            for (size_t k = b; k <= e; ++k) {
                std::string text_line = lines[k];
                if (text_line.size() > 300) text_line = text_line.substr(0, 300) + "...";
                char sep = (k == idx) ? ':' : '-';
                oss << display << ":" << (k + 1) << sep << " " << text_line << "\n";
            }
            if (ctx_lines > 0) oss << "--\n";
            ++hits;
        }
    };

    std::error_code ec;
    if (std::filesystem::is_regular_file(root, ec)) {
        scan_file(root, normalize_slashes(root.filename().string()));
    } else if (std::filesystem::is_directory(root, ec)) {
        std::filesystem::recursive_directory_iterator it(
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; !ec && it != end && hits < max_results; it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2)) {
                if (should_skip_dir_name(it->path().filename().string())) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!it->is_regular_file(e2)) continue;
            auto rel = std::filesystem::relative(it->path(), root, e2);
            scan_file(it->path(), e2 ? it->path().string() : normalize_slashes(rel.string()));
        }
    } else {
        res.output = "Path not found: " + root.string();
        return res;
    }

    res.ok = true;
    res.output = (hits == 0) ? "(no matches)" : oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_find_symbol(const Json& args) {
    ToolExecutionResult res;
    std::string symbol = args.get("symbol").as_string_or("");
    if (symbol.empty()) {
        res.output = "Missing required argument: symbol";
        return res;
    }
    std::string raw_path = args.get("path").as_string_or(".");
    std::string file_pattern = normalize_slashes(args.get("file_pattern").as_string_or(""));
    int64_t max_results = std::clamp<int64_t>(args.get("max_results").as_int(60), 1, 300);

    std::string esc;
    for (char c : symbol) {
        if (std::string(".^$|()[]{}+*?\\").find(c) != std::string::npos) esc.push_back('\\');
        esc.push_back(c);
    }

    std::string pat =
        "(^|[^A-Za-z0-9_])("
        "(class|struct|enum(\\s+class)?|interface|trait|namespace|record|type|def|fn|func|function|sub)\\s+" + esc + "\\b"
        "|[A-Za-z0-9_:<>*&\\[\\]]+\\s+([A-Za-z0-9_]+::)?" + esc + "\\s*\\("
        "|(const|let|var|export\\s+(default\\s+)?(async\\s+)?(function|class|const))\\s+" + esc + "\\b"
        ")";
    std::regex re;
    try {
        re = std::regex(pat, std::regex::ECMAScript);
    } catch (const std::regex_error& ex) {
        res.output = std::string("Symbol regex error: ") + ex.what();
        return res;
    }

    std::filesystem::path root;
    std::string err;
    if (!resolve_safe_path(raw_path, root, err)) {
        res.output = err;
        return res;
    }

    std::ostringstream oss;
    int64_t hits = 0;
    auto scan = [&](const std::filesystem::path& file_path, const std::string& display) {
        if (!file_pattern.empty()) {
            std::string fname = file_path.filename().string();
            if (!glob_match(file_pattern, display) && !glob_match(file_pattern, fname)) return;
        }
        std::string content, rerr;
        if (!read_file_bytes(file_path, 1024u * 1024u, content, rerr)) return;
        if (is_binary_buffer(content)) return;
        if (content.find(symbol) == std::string::npos) return;

        bool trailing_nl = false;
        auto lines = split_lines_exact(content, trailing_nl);
        for (size_t i = 0; i < lines.size() && hits < max_results; ++i) {
            if (lines[i].find(symbol) == std::string::npos) continue;
            if (std::regex_search(lines[i], re)) {
                std::string l = lines[i];
                if (l.size() > 260) l = l.substr(0, 260) + "...";
                oss << display << ":" << (i + 1) << ": " << l << "\n";
                ++hits;
            }
        }
    };

    std::error_code ec;
    if (std::filesystem::is_regular_file(root, ec)) {
        scan(root, normalize_slashes(root.filename().string()));
    } else if (std::filesystem::is_directory(root, ec)) {
        std::filesystem::recursive_directory_iterator it(
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; !ec && it != end && hits < max_results; it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2)) {
                if (should_skip_dir_name(it->path().filename().string())) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(e2)) continue;
            auto rel = std::filesystem::relative(it->path(), root, e2);
            scan(it->path(), e2 ? it->path().string() : normalize_slashes(rel.string()));
        }
    } else {
        res.output = "Path not found: " + root.string();
        return res;
    }

    res.ok = true;
    res.output = (hits == 0) ? ("(no symbol definitions found for '" + symbol + "')") : oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_run_command(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string command = args.get("command").as_string_or("");
    if (command.empty()) {
        res.output = "Missing required argument: command";
        return res;
    }
    std::string raw_cwd = args.get("cwd").as_string_or(".");
    std::string shell_pref = to_lower_copy(args.get("shell").as_string_or("cmd"));
    int timeout_sec = 0;  // No forced command timeout; runs until completion or user Cancel/Esc
    if (args.contains("timeout_sec") && args.get("timeout_sec").as_int(0) > 0) {
        timeout_sec = static_cast<int>(args.get("timeout_sec").as_int(0));
    } else if (default_timeout_sec_ > 0) {
        timeout_sec = default_timeout_sec_;
    }

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(cwd, ec)) {
        res.output = "Working directory does not exist: " + cwd.string();
        return res;
    }

    CommandRiskReport risk = classify_command_risk(command, sandbox_policy());
    ToolApprovalRequest req;
    req.tool_name = "run_command";
    req.risk_level = command_risk_level_to_string(risk.level);
    req.requires_explicit_confirm = risk.blocks_auto_approval;
    req.summary = (risk.blocks_auto_approval ? ("[CRITICAL RISK: " + risk.reason + "] ") : "") +
                  "Run " + shell_pref + " command in " + cwd.string() +
                  " [sandbox: " + sandbox_policy_to_string(sandbox_policy()) +
                  (timeout_sec > 0 ? (", timeout " + std::to_string(timeout_sec) + "s]") : ", no timeout]") +
                  (!risk.reason.empty() && !risk.blocks_auto_approval ? (" (" + risk.reason + ")") : "");
    req.preview_diff_or_cmd = "$ " + command;
    req.is_mutating = true;

    if (!check_approval(req)) {
        res.denied = true;
        res.output = risk.blocks_auto_approval
                         ? ("Blocked critical-risk command (" + risk.reason + "): " + command)
                         : ((approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                                ? ("Blocked in read-only mode/sandbox: run_command: " + command)
                                : ("User denied run_command: " + command));
        return res;
    }

    SandboxCommandSpec spec = make_sandbox_spec(command, cwd, shell_pref, timeout_sec, false);
    SandboxExecResult sr = run_sandboxed_command(spec, cancel_flag, kMaxCommandOutputBytes);

    DiagnosticsReport diag = parse_build_and_test_diagnostics(sr.output, sr.exit_code, workspace_root());
    LoopTracker::LoopStatus loop_st;
    if (sr.exit_code != 0 || diag.error_count > 0 || diag.test_failure_count > 0) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            loop_st = loop_tracker_.record_outcome(false, diag.error_signature, diag.error_count + diag.test_failure_count);
            latest_verification_.diagnostics = diag;
            latest_verification_.loop_warning = loop_st.warning;
            latest_verification_.phase = loop_st.repeated_failure ? "blocked" : "fixing";
        }
        publish_verification(latest_verification());
    } else if (sr.ok && sr.exit_code == 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        loop_tracker_.reset();
    }

    std::ostringstream oss;
    if (sr.fail_closed) {
        oss << "[SANDBOX FAIL-CLOSED]\n";
    } else if (sr.cancelled) {
        oss << "[cancelled by user]\n";
    } else if (sr.timed_out) {
        oss << "[timed out after " << timeout_sec << "s]\n";
    }
    oss << "sandbox: " << sr.backend << " (" << sandbox_policy_to_string(spec.policy) << ")"
        << (!sr.isolation_summary.empty() ? (" [" + sr.isolation_summary + "]") : "") << "\n";
    oss << "exit_code: " << sr.exit_code << "\n";
    if (sr.exit_code != 0 || diag.error_count > 0 || diag.test_failure_count > 0) {
        oss << "\n[Structured Diagnostics]\n" << diag.format_for_agent(15);
        if (loop_st.repeated_failure) {
            oss << "[Loop Protection] " << loop_st.warning << "\n";
        }
        oss << "\n";
    }
    if (!sr.output.empty()) {
        oss << compact_tool_output(sr.output, (sr.exit_code != 0 ? &diag : nullptr), kMaxOutputChars);
    }
    res.ok = sr.ok;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_start_background_command(const Json& args) {
    ToolExecutionResult res;
    std::string command = args.get("command").as_string_or("");
    if (command.empty()) {
        res.output = "Missing required argument: command";
        return res;
    }
    std::string raw_cwd = args.get("cwd").as_string_or(".");
    std::string shell_pref = to_lower_copy(args.get("shell").as_string_or("cmd"));

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(cwd, ec)) {
        res.output = "Working directory does not exist: " + cwd.string();
        return res;
    }

    CommandRiskReport risk = classify_command_risk(command, sandbox_policy());
    ToolApprovalRequest req;
    req.tool_name = "start_background_command";
    req.risk_level = command_risk_level_to_string(risk.level);
    req.requires_explicit_confirm = risk.blocks_auto_approval;
    req.summary = (risk.blocks_auto_approval ? ("[CRITICAL RISK: " + risk.reason + "] ") : "") +
                  "Start background " + shell_pref + " command in " + cwd.string() +
                  " [sandbox: " + sandbox_policy_to_string(sandbox_policy()) + "]";
    req.preview_diff_or_cmd = "$ " + command + " &";
    req.is_mutating = true;

    if (!check_approval(req)) {
        res.denied = true;
        res.output = "User denied or read-only blocked start_background_command: " + command;
        return res;
    }

    SandboxCommandSpec spec = make_sandbox_spec(command, cwd, shell_pref, 0, false);
    std::string start_err, backend;
    std::string jid = bg_manager_->start_job(spec, start_err, backend);
    if (jid.empty()) {
        res.output = "Failed to start background command: " + start_err;
        return res;
    }

    res.ok = true;
    res.output = "Started background job_id=" + jid + " (sandbox=" + backend + ", cwd=" + cwd.string() +
                 "). Use get_background_output(job_id=\"" + jid + "\") to read logs or stop_background_command(job_id=\"" + jid + "\") to stop it.";
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_get_background_output(const Json& args) {
    ToolExecutionResult res;
    std::string jid = args.get("job_id").as_string_or("");
    if (jid.empty() || jid == "list") {
        auto jobs = bg_manager_->list_jobs();
        std::ostringstream oss;
        oss << "Background jobs (" << jobs.size() << "):\n";
        for (const auto& j : jobs) {
            oss << "  " << j.job_id << " | " << (j.running ? "RUNNING" : ("EXITED(" + std::to_string(j.exit_code) + ")"))
                << " | pid=" << j.pid << " | sandbox=" << j.sandbox_backend
                << " | bytes=" << j.total_output_bytes << " | cmd=" << j.command << "\n";
        }
        res.ok = true;
        res.output = oss.str();
        return res;
    }

    size_t offset = static_cast<size_t>(std::max<int64_t>(0, args.get("byte_offset").as_int(0)));
    size_t max_bytes = static_cast<size_t>(std::clamp<int64_t>(args.get("max_bytes").as_int(16384), 256, 65536));
    BackgroundJobStatus st;
    std::string err;
    if (!bg_manager_->poll_job(jid, offset, max_bytes, st, err)) {
        res.output = err;
        return res;
    }

    std::ostringstream oss;
    oss << "job_id: " << st.job_id << "\n"
        << "status: " << (st.running ? "running" : "exited") << "\n"
        << "exit_code: " << st.exit_code << "\n"
        << "sandbox: " << st.sandbox_backend << "\n"
        << "total_output_bytes: " << st.total_output_bytes << "\n"
        << "next_byte_offset: " << (offset + st.output_chunk.size()) << "\n";
    if (!st.output_chunk.empty()) {
        oss << "--- output ---\n" << st.output_chunk << "\n";
    }
    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_stop_background_command(const Json& args) {
    ToolExecutionResult res;
    std::string jid = args.get("job_id").as_string_or("");
    if (jid.empty()) {
        res.output = "Missing required argument: job_id";
        return res;
    }
    std::string err;
    if (!bg_manager_->stop_job(jid, err)) {
        res.output = err;
        return res;
    }
    res.ok = true;
    res.output = "Stopped background job " + jid + " and its child process tree.";
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_git_status(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string raw_cwd = args.get("path").as_string_or(".");
    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }
    SandboxCommandSpec spec = make_sandbox_spec("git -c safe.directory=* status --porcelain=v1 -b", cwd, "cmd", 30, false);
    if (spec.policy == SandboxPolicy::ReadOnly) {
        // git status is read-only and works in ReadOnly sandbox
    }
    SandboxExecResult sr = run_sandboxed_command(spec, cancel_flag, kMaxOutputChars);
    res.ok = sr.ok && sr.exit_code == 0;
    res.output = "exit_code: " + std::to_string(sr.exit_code) + "\n" +
                 (sr.output.empty() ? "(clean working tree)" : sr.output);
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_git_diff(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string raw_cwd = args.get("path").as_string_or(".");
    std::string file_filter = args.get("file").as_string_or("");
    bool staged = args.get("staged").as_bool(false);
    bool stat_only = args.get("stat").as_bool(false);

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }
    std::string cmd = "git -c safe.directory=* diff";
    if (staged) cmd += " --cached";
    if (stat_only) cmd += " --stat";
    if (!file_filter.empty()) {
        cmd += " -- " + quote_shell_arg(file_filter);
    }

    SandboxCommandSpec spec = make_sandbox_spec(cmd, cwd, "cmd", 30, false);
    SandboxExecResult sr = run_sandboxed_command(spec, cancel_flag, kMaxOutputChars);
    res.ok = sr.ok && sr.exit_code == 0;
    res.output = sr.output.empty() ? "(no diff)" : sr.output;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_git_log(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string raw_cwd = args.get("path").as_string_or(".");
    std::string file_filter = args.get("file").as_string_or("");
    int64_t count = std::clamp<int64_t>(args.get("count").as_int(15), 1, 100);

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }
    std::string cmd = "git -c safe.directory=* log -n " + std::to_string(count) + " --oneline --decorate";
    if (!file_filter.empty()) {
        cmd += " -- " + quote_shell_arg(file_filter);
    }

    SandboxCommandSpec spec = make_sandbox_spec(cmd, cwd, "cmd", 30, false);
    SandboxExecResult sr = run_sandboxed_command(spec, cancel_flag, kMaxOutputChars);
    res.ok = sr.ok && sr.exit_code == 0;
    res.output = sr.output.empty() ? "(no commits)" : sr.output;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_git_branch(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string raw_cwd = args.get("path").as_string_or(".");
    std::string action = to_lower_copy(args.get("action").as_string_or("list"));
    std::string name = args.get("name").as_string_or("");

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }

    std::string cmd;
    bool is_mut = false;
    if (action == "list") {
        cmd = "git -c safe.directory=* branch -a -v";
    } else if (action == "current") {
        cmd = "git -c safe.directory=* branch --show-current";
    } else if (action == "create" || action == "switch" || action == "delete") {
        if (name.empty() || !is_safe_identifier_arg(name) || name[0] == '-') {
            res.output = "Invalid or missing branch name: " + name;
            return res;
        }
        is_mut = true;
        if (action == "create") cmd = "git -c safe.directory=* checkout -b " + quote_shell_arg(name);
        else if (action == "switch") cmd = "git -c safe.directory=* checkout " + quote_shell_arg(name);
        else cmd = "git -c safe.directory=* branch -d " + quote_shell_arg(name);
    } else {
        res.output = "Unsupported git_branch action (use: list, current, create, switch, delete)";
        return res;
    }

    if (is_mut) {
        ToolApprovalRequest req;
        req.tool_name = "git_branch";
        req.summary = "Git branch (" + action + " " + name + ") in " + cwd.string();
        req.preview_diff_or_cmd = "$ " + cmd;
        req.is_mutating = true;
        if (!check_approval(req)) {
            res.denied = true;
            res.output = "User denied or read-only blocked git_branch " + action;
            return res;
        }
    }

    SandboxExecResult sr = run_sandboxed_command(make_sandbox_spec(cmd, cwd, "cmd", 30, false), cancel_flag, kMaxOutputChars);
    res.ok = sr.ok && sr.exit_code == 0;
    res.output = sr.output.empty() ? "(ok)" : sr.output;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_git_commit(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string message = args.get("message").as_string_or("");
    if (message.empty()) {
        res.output = "Missing required argument: message";
        return res;
    }
    std::string raw_cwd = args.get("path").as_string_or(".");
    bool stage_all = args.get("all").as_bool(false);
    std::vector<std::string> files;
    if (args.get("files").is_array()) {
        for (const auto& f : args.get("files").as_array()) {
            if (f.is_string() && !f.as_string().empty()) files.push_back(f.as_string());
        }
    }

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }

    std::ostringstream prev;
    prev << "Commit in " << cwd.string() << "\nMessage: " << message << "\n";
    if (stage_all) prev << "Stage: git add -A\n";
    else if (!files.empty()) {
        prev << "Stage files: ";
        for (size_t i = 0; i < files.size(); ++i) {
            if (i > 0) prev << ", ";
            prev << files[i];
        }
        prev << "\n";
    }

    ToolApprovalRequest req;
    req.tool_name = "git_commit";
    req.summary = "Git commit in " + cwd.string();
    req.preview_diff_or_cmd = prev.str();
    req.is_mutating = true;

    if (!check_approval(req)) {
        res.denied = true;
        res.output = (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)
                         ? "Blocked in read-only mode/sandbox: git_commit"
                         : "User denied git_commit";
        return res;
    }

    if (stage_all) {
        SandboxExecResult add_r = run_sandboxed_command(make_sandbox_spec("git -c safe.directory=* add -A", cwd, "cmd", 30), cancel_flag);
        if (!add_r.ok || add_r.exit_code != 0) {
            res.output = "git add -A failed (exit " + std::to_string(add_r.exit_code) + "):\n" + add_r.output;
            return res;
        }
    } else if (!files.empty()) {
        std::string add_cmd = "git -c safe.directory=* add --";
        for (const auto& f : files) add_cmd += " " + quote_shell_arg(f);
        SandboxExecResult add_r = run_sandboxed_command(make_sandbox_spec(add_cmd, cwd, "cmd", 30), cancel_flag);
        if (!add_r.ok || add_r.exit_code != 0) {
            res.output = "git add failed (exit " + std::to_string(add_r.exit_code) + "):\n" + add_r.output;
            return res;
        }
    }

    // Write commit message safely to a temp file inside workspace/.git (or cwd) to avoid shell-escaping issues
    std::filesystem::path msg_file = cwd / ".dustcode_commit_msg.tmp";
    if (!write_file_atomic(msg_file, message + "\n", err)) {
        res.output = "Failed writing temporary commit message file: " + err;
        return res;
    }
    std::string commit_cmd = "git -c safe.directory=* commit -F " + quote_shell_arg(msg_file.filename().string());
    SandboxExecResult cr = run_sandboxed_command(make_sandbox_spec(commit_cmd, cwd, "cmd", 60), cancel_flag);
    std::error_code rm_ec;
    std::filesystem::remove(msg_file, rm_ec);

    res.ok = cr.ok && cr.exit_code == 0;
    res.output = "exit_code: " + std::to_string(cr.exit_code) + "\n" + cr.output;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_github_cli(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    GitHubAutomationConfig gh = github_automation();
    const bool unrestricted = (approval_mode() == ApprovalMode::UnrestrictedAuto);
    if (!unrestricted && (!gh.enabled || !gh.allow_local_gh_cli)) {
        res.denied = true;
        res.output = "Optional GitHub CLI automation is currently disabled. Enable 'GitHub Automation' + 'Allow Local gh CLI' in Workbench -> Settings (or switch to unrestricted-auto mode) to allow automated GitHub CLI commands.";
        return res;
    }

    std::string action = to_lower_copy(args.get("action").as_string_or(""));
    std::string repo = args.get("repo").as_string_or("");
    std::string number = args.get("number").as_string_or("");
    if (number.empty() && args.contains("number") && args.get("number").is_int()) {
        number = std::to_string(args.get("number").as_int(0));
    }
    std::string title = args.get("title").as_string_or("");
    std::string body = args.get("body").as_string_or("");
    std::string extra = args.get("extra_args").as_string_or("");
    std::string raw_cwd = args.get("cwd").as_string_or(".");

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }

    if (!repo.empty() && !is_safe_identifier_arg(repo)) {
        res.output = "Invalid repo identifier (expected owner/repo): " + repo;
        return res;
    }
    if (!number.empty() && !is_safe_identifier_arg(number)) {
        res.output = "Invalid issue/PR/workflow identifier: " + number;
        return res;
    }

    std::string cmd;
    bool is_mutating = false;
    if (action == "auth_status") {
        cmd = "gh auth status";
    } else if (action == "repo_clone") {
        if (repo.empty()) { res.output = "repo_clone requires repo (owner/name)"; return res; }
        cmd = "gh repo clone " + quote_shell_arg(repo);
        if (!extra.empty() && is_safe_identifier_arg(extra)) cmd += " " + quote_shell_arg(extra);
        is_mutating = true;
    } else if (action == "issue_list") {
        cmd = "gh issue list" + (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
    } else if (action == "issue_view") {
        if (number.empty()) { res.output = "issue_view requires number"; return res; }
        cmd = "gh issue view " + quote_shell_arg(number) + (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
    } else if (action == "issue_create") {
        if (title.empty()) { res.output = "issue_create requires title"; return res; }
        cmd = "gh issue create --title " + quote_shell_arg(title) +
              " --body " + quote_shell_arg(body) +
              (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
        is_mutating = true;
    } else if (action == "issue_comment") {
        if (number.empty() || body.empty()) { res.output = "issue_comment requires number and body"; return res; }
        cmd = "gh issue comment " + quote_shell_arg(number) + " --body " + quote_shell_arg(body) +
              (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
        is_mutating = true;
    } else if (action == "pr_list") {
        cmd = "gh pr list" + (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
    } else if (action == "pr_view") {
        if (number.empty()) { res.output = "pr_view requires number"; return res; }
        cmd = "gh pr view " + quote_shell_arg(number) + (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
    } else if (action == "pr_create") {
        if (title.empty()) { res.output = "pr_create requires title"; return res; }
        cmd = "gh pr create --title " + quote_shell_arg(title) +
              " --body " + quote_shell_arg(body) +
              (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
        is_mutating = true;
    } else if (action == "pr_review") {
        if (number.empty()) { res.output = "pr_review requires number"; return res; }
        std::string mode = to_lower_copy(extra.empty() ? "comment" : extra);
        std::string flag = (mode == "approve") ? "--approve" : ((mode == "request-changes") ? "--request-changes" : "--comment");
        cmd = "gh pr review " + quote_shell_arg(number) + " " + flag +
              (body.empty() ? "" : (" --body " + quote_shell_arg(body))) +
              (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
        is_mutating = true;
    } else if (action == "pr_merge") {
        if (number.empty()) { res.output = "pr_merge requires number"; return res; }
        cmd = "gh pr merge " + quote_shell_arg(number) + " --merge" +
              (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
        is_mutating = true;
    } else if (action == "workflow_list") {
        cmd = "gh workflow list" + (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
    } else if (action == "workflow_run") {
        if (number.empty()) { res.output = "workflow_run requires number (workflow file or name)"; return res; }
        cmd = "gh workflow run " + quote_shell_arg(number) + (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
        is_mutating = true;
    } else if (action == "release_list") {
        cmd = "gh release list" + (repo.empty() ? "" : (" -R " + quote_shell_arg(repo)));
    } else {
        res.output = "Unsupported github_cli action: '" + action +
                     "' (supported: auth_status, repo_clone, issue_list, issue_view, issue_create, issue_comment, pr_list, pr_view, pr_create, pr_review, pr_merge, workflow_list, workflow_run, release_list)";
        return res;
    }

    // Respect granular GitHub Automation flags: auto-approve if the user opted in for this category,
    // otherwise request explicit approval via DustCode's approval prompt.
    if (!unrestricted && !gh.allows_github_action(action)) {
        ToolApprovalRequest req;
        req.tool_name = "github_cli:" + action;
        req.summary = "Run GitHub CLI (" + action + ") in " + cwd.string();
        req.preview_diff_or_cmd = "$ " + cmd;
        req.is_mutating = true;
        if (!check_approval(req)) {
            res.denied = true;
            res.output = "User denied or read-only blocked github_cli action: " + action;
            return res;
        }
    } else if (is_mutating && (approval_mode() == ApprovalMode::ReadOnly || sandbox_policy() == SandboxPolicy::ReadOnly)) {
        res.denied = true;
        res.output = "Blocked mutating github_cli action '" + action + "' in read-only mode/sandbox";
        return res;
    }

    SandboxCommandSpec spec = make_sandbox_spec(cmd, cwd, "cmd", 60, true);
    if (spec.policy == SandboxPolicy::WorkspaceWrite) {
        // GitHub CLI needs outbound network; upgrade command sandbox to WorkspaceNetwork while keeping NTFS workspace isolation!
        spec.policy = SandboxPolicy::WorkspaceNetwork;
    }
    SandboxExecResult sr = run_sandboxed_command(spec, cancel_flag, kMaxOutputChars);
    res.ok = sr.ok && sr.exit_code == 0;
    res.output = "sandbox: " + sr.backend + "\nexit_code: " + std::to_string(sr.exit_code) + "\n" + sr.output;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_get_system_info(const Json& args, std::atomic<bool>*) {
    ToolExecutionResult res;
    bool include_toolchains = args.get("include_toolchains").as_bool(true);
    bool include_processes = args.get("include_processes").as_bool(false);

    std::ostringstream oss;
#ifdef _WIN32
    oss << "OS: Windows (x64)\n";
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        double total_gb = static_cast<double>(mem.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
        double avail_gb = static_cast<double>(mem.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
        oss << "Memory: " << std::fixed << std::setprecision(1) << avail_gb
            << " GB available / " << total_gb << " GB total (" << mem.dwMemoryLoad << "% used)\n";
    }
#else
    oss << "OS: Linux/POSIX (x64)\n";
    std::ifstream meminfo("/proc/meminfo");
    if (meminfo) {
        std::string line;
        int shown = 0;
        while (std::getline(meminfo, line) && shown < 2) {
            if (line.rfind("MemTotal:", 0) == 0 || line.rfind("MemAvailable:", 0) == 0) {
                oss << line << "\n";
                ++shown;
            }
        }
    }
#endif
    oss << "CPU Logical Cores: " << std::thread::hardware_concurrency() << "\n";
    oss << "Active Workspace: " << workspace_root().string() << "\n";
    oss << "Access Scope: " << describe_access_scope() << "\n";
    oss << "OS Sandbox: " << describe_sandbox_status() << "\n";
    oss << "Approval Mode: " << approval_mode_to_string(approval_mode()) << "\n";

    if (include_toolchains) {
        oss << "Detected Developer Toolchains (on PATH):\n";
        static const char* const kTools[] = {
            "git", "gh", "cmake", "ninja", "dotnet", "cl", "msbuild",
            "gcc", "g++", "clang", "python", "python3", "node", "npm",
            "cargo", "rustc", "go", "winget", "powershell", "pwsh"
        };
        int found_cnt = 0;
        for (const char* t : kTools) {
            std::string p;
            if (find_executable_on_path(t, p)) {
                oss << "  [OK] " << t << " -> " << p << "\n";
                ++found_cnt;
            }
        }
        if (found_cnt == 0) oss << "  (none detected on PATH)\n";
    }

    if (include_processes) {
        oss << "Running Processes (summary):\n";
#ifdef _WIN32
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            int count = 0;
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (count < 60) {
                        oss << "  PID " << pe.th32ProcessID << ": " << wide_to_utf8_lt(pe.szExeFile) << "\n";
                    }
                    ++count;
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
            if (count > 60) oss << "  ... (" << (count - 60) << " more processes)\n";
        }
#else
        oss << "  Current PID: " << ::getpid() << "\n";
#endif
    }

    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_todo_write(const Json& args) {
    ToolExecutionResult res;
    if (!args.get("todos").is_array()) {
        res.output = "Missing required argument: todos (array of {id?, content, status})";
        return res;
    }

    std::vector<TodoItem> next_todos;
    int auto_id = 1;
    for (const auto& item : args.get("todos").as_array()) {
        if (!item.is_object()) continue;
        std::string content = item.get("content").as_string_or("");
        if (content.empty()) continue;
        std::string status = to_lower_copy(item.get("status").as_string_or("pending"));
        if (status != "pending" && status != "in_progress" && status != "completed") {
            status = "pending";
        }
        std::string id = item.get("id").as_string_or(std::to_string(auto_id++));
        next_todos.push_back({std::move(id), std::move(content), std::move(status)});
    }

    TodoCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        todos_ = next_todos;
        cb = todo_cb_;
    }
    if (cb) cb(next_todos);

    std::ostringstream oss;
    oss << "Updated plan (" << next_todos.size() << " item(s)):\n";
    for (const auto& t : next_todos) {
        const char* mark = (t.status == "completed") ? "[x]" : ((t.status == "in_progress") ? "[~]" : "[ ]");
        oss << "  " << mark << " (" << t.id << ") " << t.content << "\n";
    }
    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_todo_read(const Json&) {
    ToolExecutionResult res;
    auto list = todos();
    std::ostringstream oss;
    if (list.empty()) {
        oss << "(plan is empty; use todo_write to create tasks)\n";
    } else {
        oss << "Current plan (" << list.size() << " item(s)):\n";
        for (const auto& t : list) {
            const char* mark = (t.status == "completed") ? "[x]" : ((t.status == "in_progress") ? "[~]" : "[ ]");
            oss << "  " << mark << " (" << t.id << ") " << t.content << "\n";
        }
    }
    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_get_project_info(const Json&) {
    ToolExecutionResult res;
    std::filesystem::path root = workspace_root();
    std::ostringstream oss;
    oss << "Project root: " << root.string() << "\n";
#ifdef _WIN32
    oss << "OS: Windows (x64)\n";
#else
    oss << "OS: Linux/POSIX\n";
#endif
    oss << "Filesystem access scope: " << describe_access_scope() << "\n";
    oss << "OS Sandbox: " << describe_sandbox_status() << "\n";
    oss << "Approval mode: " << approval_mode_to_string(approval_mode()) << "\n";
    auto drives = enumerate_system_drives();
    if (!drives.empty()) {
        oss << "System drives: ";
        for (size_t i = 0; i < drives.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << drives[i];
        }
        oss << "\n";
    }
    auto pfiles = discover_project_instruction_files();
    if (!pfiles.empty()) {
        oss << "Loaded project instruction files: ";
        for (size_t i = 0; i < pfiles.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << pfiles[i].name;
        }
        oss << "\n";
    }
    std::error_code ec;
    if (std::filesystem::exists(root / ".git", ec)) {
        std::ifstream head(root / ".git" / "HEAD");
        std::string head_line;
        if (head && std::getline(head, head_line)) {
            oss << "Git HEAD: " << head_line << "\n";
        }
    }
    oss << "Top-level entries:\n";
    int shown = 0;
    for (const auto& entry : std::filesystem::directory_iterator(
             root, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (ec || shown >= 50) break;
        std::string name = entry.path().filename().string();
        if (should_skip_dir_name(name)) continue;
        std::error_code e2;
        oss << (entry.is_directory(e2) ? "  [dir]  " : "  [file] ") << name << "\n";
        ++shown;
    }
    res.ok = true;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_analyze_project(const Json& args) {
    ToolExecutionResult res;
    set_coding_phase("indexing");
    size_t max_files = static_cast<size_t>(std::clamp<int64_t>(args.get("max_files").as_int(4000), 100, 20000));
    size_t max_symbols = static_cast<size_t>(std::clamp<int64_t>(args.get("max_symbols").as_int(120), 10, 500));
    RepoProfile prof = analyze_repository(workspace_root(), max_files, max_symbols);
    res.ok = true;
    std::ostringstream oss;
    oss << prof.format_summary() << "\nJSON:\n" << prof.to_json().dump(2);
    res.output = oss.str();
    set_coding_phase("idle");
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_parse_errors(const Json& args) {
    ToolExecutionResult res;
    std::string raw_text = args.get("output").as_string_or("");
    int exit_code = static_cast<int>(args.get("exit_code").as_int(1));
    if (raw_text.empty()) {
        res.output = "Missing required argument: output";
        return res;
    }
    DiagnosticsReport rep = parse_build_and_test_diagnostics(raw_text, exit_code, workspace_root());
    VerificationSummary v = latest_verification();
    v.diagnostics = rep;
    publish_verification(v);
    res.ok = true;
    res.output = rep.format_for_agent(30) + "\nJSON:\n" + rep.to_json().dump(2);
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_verify_project(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    RepoProfile prof = analyze_repository(workspace_root(), 3000, 60);

    std::string build_cmd = args.get("build_command").as_string_or(prof.recommended_build_cmd);
    std::string focused_cmd = args.get("focused_test_command").as_string_or("");
    std::string full_test_cmd = args.get("test_command").as_string_or(prof.recommended_full_test_cmd);
    std::string static_cmd = args.get("static_check_command").as_string_or("");
    bool run_tests = args.get("run_tests").as_bool(true);
    bool run_static = args.get("run_static_checks").as_bool(false);
    if (run_static && static_cmd.empty()) static_cmd = prof.recommended_static_check_cmd;
    std::string shell_pref = to_lower_copy(args.get("shell").as_string_or("cmd"));

    VerificationSummary vs = latest_verification();
    vs.code_changed = !file_undo_history().empty() || vs.code_changed;
    vs.build_status = "running";
    vs.focused_tests_status = "not_run";
    vs.full_tests_status = "not_run";
    vs.static_check_status = "not_run";
    vs.loop_warning.clear();
    vs.phase = "building";
    publish_verification(vs);

    if (prof.github_cloud_compile_recommended && args.get("build_command").as_string_or("").empty()) {
        DiagnosticsReport miss;
        miss.failure.layer = "missing_compiler";
        miss.failure.missing_local_compiler = true;
        miss.failure.suggest_github_cloud_compile = true;
        miss.failure.summary = "Required local compiler (" + prof.missing_compiler_name + ") is not installed on this PC.";
        miss.failure.recommended_action = "Call github_cloud_compile(action=\"sync_and_compile\") to compile and test this project on GitHub Actions.";
        miss.compact_summary = "missing_compiler: " + prof.missing_compiler_name;
        vs.build_ok = false;
        vs.build_status = "missing_compiler (" + prof.missing_compiler_name + ")";
        vs.phase = "blocked";
        vs.diagnostics = miss;
        publish_verification(vs);

        res.ok = false;
        res.output = "Local compiler missing for " + prof.primary_build_system + " (" + prof.missing_compiler_name + ").\n" +
                     miss.format_for_agent(10) +
                     "\nUse github_cloud_compile(action=\"sync_and_compile\") to compile on GitHub Actions instead.";
        return res;
    }

    if (build_cmd.empty() && full_test_cmd.empty()) {
        vs.phase = "idle";
        vs.build_status = "no_build_system";
        publish_verification(vs);
        res.ok = false;
        res.output = "No build or test command detected for workspace '" + workspace_root().string() +
                     "'. Pass build_command / test_command explicitly.";
        return res;
    }

    std::ostringstream log;
    auto run_step = [&](const std::string& label, const std::string& cmd,
                        std::string& step_status, DiagnosticsReport& diag_out) -> bool {
        if (cmd.empty()) return true;
        CommandRiskReport crisk = classify_command_risk(cmd, sandbox_policy());
        ToolApprovalRequest req;
        req.tool_name = "verify_project";
        req.risk_level = command_risk_level_to_string(crisk.level);
        req.requires_explicit_confirm = crisk.blocks_auto_approval;
        req.summary = "Verify project [" + label + "]: " + cmd + " [no timeout]";
        req.preview_diff_or_cmd = "$ " + cmd;
        req.is_mutating = true;
        if (!check_approval(req)) {
            res.denied = true;
            step_status = "denied";
            log << "[" << label << "] Denied by approval/sandbox policy.\n";
            return false;
        }
        SandboxCommandSpec sp = make_sandbox_spec(cmd, workspace_root(), shell_pref, 0, false);
        SandboxExecResult sr = run_sandboxed_command(sp, cancel_flag, kMaxCommandOutputBytes);
        diag_out = parse_build_and_test_diagnostics(sr.output, sr.exit_code, workspace_root());
        if (sr.cancelled) {
            step_status = "cancelled";
            log << "[" << label << "] Cancelled by user.\n";
            return false;
        }
        if (!sr.ok || sr.exit_code != 0) {
            step_status = "failed (exit " + std::to_string(sr.exit_code) + ", " +
                          std::to_string(diag_out.error_count) + " err, " +
                          std::to_string(diag_out.test_failure_count) + " test fail)";
            log << "[" << label << "] FAILED (exit " << sr.exit_code << "):\n"
                << diag_out.format_for_agent(15) << "\n"
                << compact_tool_output(sr.output, &diag_out, 6000) << "\n";
            return false;
        }
        step_status = "passed (" + std::to_string(diag_out.warning_count) + " warnings)";
        log << "[" << label << "] PASSED (exit 0, " << diag_out.warning_count << " warnings)\n";
        return true;
    };

    DiagnosticsReport active_diag;
    bool all_ok = true;

    if (!build_cmd.empty()) {
        all_ok = run_step("build", build_cmd, vs.build_status, active_diag);
        vs.build_ok = all_ok;
    } else {
        vs.build_ok = true;
        vs.build_status = "skipped";
    }

    if (all_ok && run_tests && !focused_cmd.empty()) {
        vs.phase = "testing";
        publish_verification(vs);
        all_ok = run_step("focused_tests", focused_cmd, vs.focused_tests_status, active_diag);
    }

    if (all_ok && run_tests && !full_test_cmd.empty() && full_test_cmd != build_cmd && full_test_cmd != focused_cmd) {
        vs.phase = "testing";
        publish_verification(vs);
        all_ok = run_step("full_tests", full_test_cmd, vs.full_tests_status, active_diag);
    }

    if (all_ok && run_static && !static_cmd.empty()) {
        vs.phase = "testing";
        publish_verification(vs);
        all_ok = run_step("static_check", static_cmd, vs.static_check_status, active_diag);
    }

    vs.diagnostics = active_diag;
    if (!all_ok) {
        LoopTracker::LoopStatus ls;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ls = loop_tracker_.record_outcome(false, active_diag.error_signature,
                                              active_diag.error_count + active_diag.test_failure_count);
        }
        vs.loop_warning = ls.warning;
        vs.phase = (ls.repeated_failure || active_diag.failure.missing_local_compiler) ? "blocked" : "fixing";
        if (ls.repeated_failure) {
            log << "\n[Loop Protection] " << ls.warning << "\n";
        }
    } else {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            loop_tracker_.reset();
        }
        vs.phase = "verified";
    }
    publish_verification(vs);

    std::ostringstream out;
    out << "Verification Summary:\n"
        << "- Code changed: " << (vs.code_changed ? "yes" : "no") << "\n"
        << "- Build: " << vs.build_status << "\n"
        << "- Focused tests: " << vs.focused_tests_status << "\n"
        << "- Full tests: " << vs.full_tests_status << "\n"
        << "- Static/sanitizer checks: " << vs.static_check_status << "\n"
        << "- Failure layer: " << vs.diagnostics.failure.layer << "\n"
        << "- Status: " << vs.phase << "\n\n"
        << log.str();
    res.ok = all_ok;
    res.output = out.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_github_cloud_compile(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string action = to_lower_copy(args.get("action").as_string_or("sync_and_compile"));
    bool is_read_only = (action == "detect" || action == "status");

    GitHubAutomationConfig gh = github_automation();
    const bool unrestricted = (approval_mode() == ApprovalMode::UnrestrictedAuto);
    bool auto_allowed = unrestricted || is_read_only ||
                        (gh.enabled && gh.auto_approve_workflows);

    if (!auto_allowed) {
        ToolApprovalRequest req;
        req.tool_name = "github_cloud_compile";
        req.risk_level = "network";
        req.is_mutating = true;
        std::string cfg_repo = cloud_compile_config().github_compile_repo;
        req.summary = "GitHub Cloud Compile (" + action + ") on " +
                      args.get("repo").as_string_or(cfg_repo.empty() ? "auto-detected repo" : cfg_repo);
        req.preview_diff_or_cmd = "github_cloud_compile action=" + action +
                                  " branch=" + args.get("branch").as_string_or(cloud_compile_config().github_compile_branch);
        if (!check_approval(req)) {
            res.denied = true;
            res.output = "GitHub Cloud Compile requires approval (or enable GitHub Automation -> Workflows in Settings).";
            return res;
        }
    }

    CloudCompileRequest cr;
    cr.action = action;
    cr.repo = args.get("repo").as_string_or("");
    cr.branch = args.get("branch").as_string_or("");
    cr.workflow = args.get("workflow").as_string_or("");
    cr.runner_os = args.get("runner_os").as_string_or("windows-latest");
    cr.build_command = args.get("build_command").as_string_or("");
    cr.test_command = args.get("test_command").as_string_or("");
    cr.artifact_path = args.get("artifact_path").as_string_or("");
    cr.commit_message = args.get("commit_message").as_string_or("");
    cr.ensure_workflow = args.get("ensure_workflow").as_bool(true);
    cr.wait_for_completion = args.get("wait_for_completion").as_bool(true);
    cr.download_artifacts = args.get("download_artifacts").as_bool(false);
    cr.run_id = args.get("run_id").as_int(0);
    cr.artifact_id = args.get("artifact_id").as_int(0);
    cr.artifact_name = args.get("artifact_name").as_string_or("");
    cr.output_dir = args.get("output_dir").as_string_or("");
    if (args.contains("poll_interval_ms")) {
        cr.poll_interval_ms = static_cast<int>(args.get("poll_interval_ms").as_int(5000));
    }

    VerificationSummary vs = latest_verification();
    if (!is_read_only) {
        vs.phase = "cloud_building";
        vs.cloud_build_status = "running (" + action + ")";
        publish_verification(vs);
    }

    GitHubCloudCompiler compiler(cloud_compile_config(), workspace_root());
    CloudCompileResult ccr = compiler.execute(cr, cancel_flag, nullptr);

    if (!is_read_only || ccr.diagnostics.error_count > 0 || ccr.run_id > 0) {
        vs.cloud_build_status = ccr.ok
                                    ? ("passed (Run #" + std::to_string(ccr.run_id) + ")")
                                    : ("failed: " + (ccr.error.empty() ? ccr.run_conclusion : ccr.error));
        if (ccr.diagnostics.error_count > 0 || ccr.diagnostics.test_failure_count > 0) {
            vs.diagnostics = ccr.diagnostics;
        }
        vs.build_ok = ccr.ok;
        vs.phase = ccr.ok ? "verified" : "fixing";
        publish_verification(vs);
    }

    res.ok = ccr.ok;
    res.output = ccr.format_for_agent();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_rollback_edits(const Json& args) {
    ToolExecutionResult res;
    std::string mode = to_lower_copy(args.get("mode").as_string_or("last_turn"));
    if (mode == "list") {
        auto hist = file_undo_history();
        std::ostringstream oss;
        oss << "Recorded edit snapshots (" << hist.size() << "):\n";
        for (const auto& sn : hist) {
            oss << "- tx#" << sn.transaction_id << " (" << sn.transaction_label << ") "
                << sn.source_tool << " -> " << sn.path
                << (sn.had_previous_file ? " [modified]" : " [created]") << " at " << sn.timestamp << "\n";
        }
        if (auto cp = load_task_checkpoint(workspace_root())) {
            oss << "\nSaved Task Checkpoint:\n" << cp->to_json().dump(2) << "\n";
        }
        res.ok = true;
        res.output = oss.str();
        return res;
    }

    ToolApprovalRequest req;
    req.tool_name = "rollback_edits";
    req.summary = "Rollback all file edits from the last transaction";
    req.preview_diff_or_cmd = "Revert last edit transaction in " + workspace_root().string();
    req.is_mutating = true;
    if (!check_approval(req)) {
        res.denied = true;
        res.output = "User denied or read-only blocked rollback_edits";
        return res;
    }

    std::string msg;
    std::vector<std::string> paths;
    res.ok = rollback_last_edit_transaction(msg, &paths);
    res.output = msg;
    return res;
}

Json LocalToolExecutor::mcp_tool_definitions() {
    return mcp_tool_definitions_for_workspace("", FilesystemScope::ProjectOnly, SandboxPolicy::WorkspaceWrite);
}

Json LocalToolExecutor::mcp_tool_definitions_for_workspace(const std::string& workspace_root_str,
                                                           FilesystemScope scope,
                                                           SandboxPolicy sandbox) {
    Json tools = Json::array();
    std::string ctx_note = " [Scope: " + filesystem_scope_to_string(scope) +
                           ", Sandbox: " + sandbox_policy_to_string(sandbox);
    if (!workspace_root_str.empty()) {
        ctx_note += ", Root: " + workspace_root_str;
    }
    ctx_note += "]";

    // Core workspace & file tools (12)
    tools.push_back(make_tool_def("get_project_info",
        "Inspect the user's open local PC workspace folder, OS sandbox, drives, loaded DUSTCODE.md/AGENTS.md/CLAUDE.md files, Git HEAD, and top-level files." + ctx_note,
        Json::object(), {}));

    tools.push_back(make_tool_def("list_drives",
        "List available local PC drives/roots, free disk space, access scope, and active OS sandbox." + ctx_note,
        Json::object(), {}));

    {
        Json p = Json::object();
        p.set("path", prop_string("Directory path (default: '.')."));
        p.set("recursive", prop_bool("Recursively list subdirectories up to max_depth (default: false)."));
        p.set("max_depth", prop_int("Maximum recursion depth when recursive=true (default: 2, max: 8)."));
        p.set("include_hidden", prop_bool("Include dotfiles/hidden entries (default: false)."));
        p.set("max_entries", prop_int("Maximum entries to list (default: 200, max: 2000)."));
        tools.push_back(make_tool_def("list_dir",
            "List files and subdirectories directly on the user's local PC." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to the local file (relative to workspace root or absolute path)."));
        p.set("offset", prop_int("1-based starting line number (default: 1)."));
        p.set("limit", prop_int("Maximum lines to read (default: 250, max: 2000)."));
        tools.push_back(make_tool_def("read_file",
            "Read a text file from the user's local PC with 1-based line numbers." + ctx_note,
            std::move(p), {"path"}));
    }
    {
        Json p = Json::object();
        p.set("paths", prop_string_array("Array of up to 10 local file paths to read in one batch."));
        p.set("max_lines_per_file", prop_int("Maximum lines to read per file (default: 200, max: 1000)."));
        tools.push_back(make_tool_def("read_multiple_files",
            "Read up to 10 local files in a single tool call to minimize round-trips." + ctx_note,
            std::move(p), {"paths"}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to create or overwrite on the local PC."));
        p.set("content", prop_string("Complete UTF-8 text content to write."));
        tools.push_back(make_tool_def("write_file",
            "Create or overwrite a local file atomically on the user's PC." + ctx_note,
            std::move(p), {"path", "content"}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to the file to edit."));
        p.set("old_string", prop_string("Exact literal text to replace (include surrounding lines for uniqueness)."));
        p.set("new_string", prop_string("Exact literal replacement text."));
        p.set("replace_all", prop_bool("Replace all occurrences (default: false)."));
        p.set("expected_replacements", prop_int("Optional exact expected replacement count."));
        tools.push_back(make_tool_def("edit_file",
            "Perform an exact surgical search-and-replace edit on a local file and return a unified diff." + ctx_note,
            std::move(p), {"path", "old_string", "new_string"}));
    }
    {
        Json p = Json::object();
        p.set("patch", prop_string("Codex-format multi-file patch ('*** Begin Patch', '*** Update File:', '*** Add File:', '*** Delete File:', '*** Move to:', '@@', '*** End Patch')."));
        tools.push_back(make_tool_def("apply_patch",
            "Atomically apply a multi-file, multi-hunk Codex patch across local files with unified diff preview and rollback safety." + ctx_note,
            std::move(p), {"patch"}));
    }
    {
        Json p = Json::object();
        p.set("source", prop_string("Existing file or directory path."));
        p.set("destination", prop_string("New destination path."));
        tools.push_back(make_tool_def("move_file",
            "Move or rename a local file or directory." + ctx_note,
            std::move(p), {"source", "destination"}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to the file to delete."));
        tools.push_back(make_tool_def("delete_file",
            "Delete a single regular file on the local PC (captures text snapshot for revert)." + ctx_note,
            std::move(p), {"path"}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to the modified or deleted file to revert."));
        p.set("mode", prop_string("Revert source: 'auto' (DustCode snapshot then git), 'snapshot', or 'git'."));
        tools.push_back(make_tool_def("revert_file",
            "Safely revert a local file using DustCode's multi-level edit snapshot history or git checkout." + ctx_note,
            std::move(p), {"path"}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to inspect."));
        tools.push_back(make_tool_def("get_file_info",
            "Inspect file metadata on the local PC: type, byte size, binary flag, line count, and SHA-256 hash." + ctx_note,
            std::move(p), {"path"}));
    }
    {
        Json p = Json::object();
        p.set("pattern", prop_string("Glob pattern such as '**/*.cpp', '**/*.cs', or 'src/*.hpp'."));
        p.set("path", prop_string("Base directory to search from (default: '.')."));
        p.set("max_results", prop_int("Maximum matching files (default: 200, max: 2000)."));
        tools.push_back(make_tool_def("glob_files",
            "Find files matching a glob pattern on the user's local PC." + ctx_note,
            std::move(p), {"pattern"}));
    }
    {
        Json p = Json::object();
        p.set("pattern", prop_string("ECMAScript regex or exact substring (when literal=true) to search for."));
        p.set("path", prop_string("File or directory to search in (default: '.')."));
        p.set("file_pattern", prop_string("Optional filename glob filter such as '*.cpp' or '*.cs'."));
        p.set("case_insensitive", prop_bool("Case-insensitive matching (default: false)."));
        p.set("literal", prop_bool("Treat pattern as a literal fixed string instead of regex (default: false)."));
        p.set("context_lines", prop_int("Lines of before/after context around each match (0 to 5, default: 0)."));
        p.set("files_only", prop_bool("Return only matching file paths (default: false)."));
        p.set("max_results", prop_int("Maximum matching lines or files (default: 100, max: 1000)."));
        tools.push_back(make_tool_def("grep_search",
            "Search local PC text files with regex or literal matching and optional context lines." + ctx_note,
            std::move(p), {"pattern"}));
    }
    {
        Json p = Json::object();
        p.set("symbol", prop_string("Class, struct, function, method, interface, or type symbol name to locate."));
        p.set("path", prop_string("File or directory to search in (default: '.')."));
        p.set("file_pattern", prop_string("Optional filename glob filter such as '*.cpp' or '*.cs'."));
        p.set("max_results", prop_int("Maximum symbol definition hits (default: 60, max: 300)."));
        tools.push_back(make_tool_def("find_symbol",
            "Locate symbol definitions (classes, structs, functions, methods, interfaces) across the local project." + ctx_note,
            std::move(p), {"symbol"}));
    }

    // Sandboxed command & background process tools (4)
    {
        Json p = Json::object();
        p.set("command", prop_string("Shell command to execute locally inside the active OS sandbox."));
        p.set("cwd", prop_string("Working directory (default: '.')."));
        p.set("shell", prop_string("Shell on Windows: 'cmd' (default) or 'powershell'."));
        p.set("timeout_sec", prop_int("Optional timeout in seconds. Default 0 = no timeout (runs until exit or user Stop/Esc)."));
        tools.push_back(make_tool_def("run_command",
            "Run a build, test, compiler, git, PowerShell, or CMD command inside DustCode's Windows/POSIX OS sandbox." + ctx_note,
            std::move(p), {"command"}));
    }
    {
        Json p = Json::object();
        p.set("command", prop_string("Long-running command (dev server, watcher, build) to run in the background."));
        p.set("cwd", prop_string("Working directory (default: '.')."));
        p.set("shell", prop_string("Shell on Windows: 'cmd' (default) or 'powershell'."));
        tools.push_back(make_tool_def("start_background_command",
            "Start a sandboxed background command and return a job_id for streaming/polling output and stopping later." + ctx_note,
            std::move(p), {"command"}));
    }
    {
        Json p = Json::object();
        p.set("job_id", prop_string("Background job_id returned by start_background_command, or 'list' to list all jobs."));
        p.set("byte_offset", prop_int("Byte offset to read incremental output from (default: 0)."));
        p.set("max_bytes", prop_int("Maximum bytes to return (default: 16384, max: 65536)."));
        tools.push_back(make_tool_def("get_background_output",
            "Poll status, exit code, and stdout/stderr output of a background command (or list all background jobs)." + ctx_note,
            std::move(p), {"job_id"}));
    }
    {
        Json p = Json::object();
        p.set("job_id", prop_string("Background job_id to terminate."));
        tools.push_back(make_tool_def("stop_background_command",
            "Terminate a running background job and its entire child process tree cleanly." + ctx_note,
            std::move(p), {"job_id"}));
    }

    // Structured Git & optional GitHub CLI tools (5)
    {
        Json p = Json::object();
        p.set("path", prop_string("Repository directory path (default: '.')."));
        tools.push_back(make_tool_def("git_status",
            "Inspect structured Git branch and working-tree status in the workspace (read-only)." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Repository directory path (default: '.')."));
        p.set("staged", prop_bool("If true, show staged diff (--cached); default false shows unstaged diff."));
        p.set("stat", prop_bool("If true, show compact --stat summary."));
        p.set("file", prop_string("Optional relative file path to filter diff."));
        tools.push_back(make_tool_def("git_diff",
            "Show Git diff for unstaged or staged changes in the local repository (read-only)." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Repository directory path (default: '.')."));
        p.set("count", prop_int("Number of commits to show (default: 15, max: 100)."));
        p.set("file", prop_string("Optional relative file path filter."));
        tools.push_back(make_tool_def("git_log",
            "Show recent Git commit history in the local repository (read-only)." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("action", prop_string("Action: 'list' (default), 'current', 'create', 'switch', or 'delete'."));
        p.set("name", prop_string("Branch name for create, switch, or delete."));
        p.set("path", prop_string("Repository directory path (default: '.')."));
        tools.push_back(make_tool_def("git_branch",
            "Inspect, create, switch, or safely delete Git branches in the local repository." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("message", prop_string("Commit message."));
        p.set("all", prop_bool("Stage all modified/untracked files with git add -A (default: false)."));
        p.set("files", prop_string_array("Optional list of specific files to stage before committing."));
        p.set("path", prop_string("Repository directory path (default: '.')."));
        tools.push_back(make_tool_def("git_commit",
            "Stage selected files and create a Git commit in the local workspace." + ctx_note,
            std::move(p), {"message"}));
    }
    {
        Json p = Json::object();
        p.set("action", prop_string("GitHub CLI action: auth_status, repo_clone, issue_list, issue_view, issue_create, issue_comment, pr_list, pr_view, pr_create, pr_review, pr_merge, workflow_list, workflow_run, release_list."));
        p.set("repo", prop_string("Optional owner/repo target (e.g. 'org/repo')."));
        p.set("number", prop_string("Optional issue number, PR number, or workflow name/file."));
        p.set("title", prop_string("Title for issue_create or pr_create."));
        p.set("body", prop_string("Body text for issue_create, issue_comment, pr_create, or pr_review."));
        p.set("extra_args", prop_string("Optional mode/target (e.g. 'approve'/'comment'/'request-changes' for pr_review, or clone dir for repo_clone)."));
        p.set("cwd", prop_string("Working directory (default: '.')."));
        tools.push_back(make_tool_def("github_cli",
            "Run structured GitHub CLI (gh) automation when optional GitHub Automation is enabled by the user." + ctx_note,
            std::move(p), {"action"}));
    }

    // System diagnostics & Plan/Todo tracker tools (3)
    {
        Json p = Json::object();
        p.set("include_toolchains", prop_bool("Detect installed compilers & tools on PATH (git, gh, cmake, dotnet, cl, python, node, winget, etc.; default: true)."));
        p.set("include_processes", prop_bool("Include read-only summary of running processes (default: false)."));
        tools.push_back(make_tool_def("get_system_info",
            "Inspect local PC OS, CPU cores, RAM, active OS sandbox, installed developer toolchains, and optional process summary." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        Json items_obj = Json::object();
        items_obj.set("type", "object");
        Json item_props = Json::object();
        item_props.set("id", prop_string("Short task identifier."));
        item_props.set("content", prop_string("Task description."));
        item_props.set("status", prop_string("One of: pending, in_progress, completed."));
        items_obj.set("properties", std::move(item_props));
        Json item_req = Json::array();
        item_req.push_back("content");
        item_req.push_back("status");
        items_obj.set("required", std::move(item_req));
        Json arr_prop = Json::object();
        arr_prop.set("type", "array");
        arr_prop.set("description", "Full list of structured plan items to display in DustCode's Plan panel.");
        arr_prop.set("items", std::move(items_obj));
        p.set("todos", std::move(arr_prop));
        tools.push_back(make_tool_def("todo_write",
            "Update the structured multi-step coding plan shown in DustCode Desktop's Plan panel (Claude Code TodoWrite / Codex update_plan)." + ctx_note,
            std::move(p), {"todos"}));
    }
    tools.push_back(make_tool_def("todo_read",
        "Read the current structured coding plan items." + ctx_note,
        Json::object(), {}));

    // Local Coding Engine, Diagnostics, Rollback & GitHub Cloud Compile tools (5)
    {
        Json p = Json::object();
        p.set("max_files", prop_int("Maximum files to index (default: 4000)."));
        p.set("max_symbols", prop_int("Maximum top-level symbols to index (default: 120)."));
        tools.push_back(make_tool_def("analyze_project",
            "Fast repository analyzer: detects languages, build systems, local compiler availability vs missing compiler, GitHub remote/workflows, recommended build/test commands, project instructions, and top-level symbol index in one call." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("build_command", prop_string("Optional override build command (auto-detected if omitted)."));
        p.set("focused_test_command", prop_string("Optional focused/fast test command to run before full tests."));
        p.set("test_command", prop_string("Optional override full test command (auto-detected if omitted)."));
        p.set("static_check_command", prop_string("Optional static analysis or sanitizer command."));
        p.set("run_tests", prop_bool("Run tests after build succeeds (default: true)."));
        p.set("run_static_checks", prop_bool("Also run detected static analysis/sanitizer check (default: false)."));
        p.set("shell", prop_string("Shell: 'cmd' or 'powershell' (default: 'cmd')."));
        tools.push_back(make_tool_def("verify_project",
            "Run the automatic local build -> structured error parse -> focused test -> full test verification loop (with NO forced command timeout). Automatically detects if the local compiler is missing and recommends github_cloud_compile." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("output", prop_string("Raw compiler, linker, test runner, XAML, CMake, or sanitizer output to parse."));
        p.set("exit_code", prop_int("Process exit code (default: 1)."));
        tools.push_back(make_tool_def("parse_errors",
            "Parse raw compiler/linker/test/sanitizer output into structured file/line/code/symbol/likelyCause/suggestedFix diagnostics and classify the failure layer." + ctx_note,
            std::move(p), {"output"}));
    }
    {
        Json p = Json::object();
        p.set("action", prop_string("Action: 'detect', 'generate_workflow', 'sync_and_compile', 'dispatch', 'status', or 'download_artifact'. Default: 'sync_and_compile'."));
        p.set("repo", prop_string("GitHub 'owner/repo' (optional; auto-detected from Settings or .git/config)."));
        p.set("branch", prop_string("Target build branch (default: 'dustcode-cloud-build')."));
        p.set("workflow", prop_string("Workflow filename (auto-detected or 'dustcode-cloud-build.yml')."));
        p.set("runner_os", prop_string("Runner OS for generated workflow: 'windows-latest', 'ubuntu-latest', or 'macos-latest'."));
        p.set("build_command", prop_string("Optional custom build command when auto-generating workflow."));
        p.set("test_command", prop_string("Optional custom test command when auto-generating workflow."));
        p.set("artifact_path", prop_string("Optional build output path/glob for uploaded GitHub Actions artifacts."));
        p.set("commit_message", prop_string("Optional commit message for sync_and_compile."));
        p.set("ensure_workflow", prop_bool("Auto-generate .github/workflows/dustcode-cloud-build.yml if repo has no workflows (default: true)."));
        p.set("wait_for_completion", prop_bool("Poll GitHub Actions until the build finishes and parse any compiler errors from failing logs (default: true)."));
        p.set("download_artifacts", prop_bool("Download compiled artifacts into dist/github-artifacts/ after a successful cloud build (default: false)."));
        p.set("run_id", prop_int("Optional explicit GitHub Actions run ID for 'status'."));
        p.set("artifact_id", prop_int("Optional explicit GitHub artifact ID for 'download_artifact'."));
        p.set("artifact_name", prop_string("Optional artifact name filter."));
        p.set("output_dir", prop_string("Optional workspace-relative directory for downloaded artifacts (default: 'dist/github-artifacts')."));
        tools.push_back(make_tool_def("github_cloud_compile",
            "Compile and test the local workspace remotely on GitHub Actions via pure HTTPS API (works even when the user's PC has NO compiler, git, or gh installed), parse cloud compiler errors automatically, and download build artifacts." + ctx_note,
            std::move(p), {}));
    }
    {
        Json p = Json::object();
        p.set("mode", prop_string("'last_turn' to atomically rollback all edits from the latest turn, or 'list' to inspect edit transactions and saved task checkpoint."));
        tools.push_back(make_tool_def("rollback_edits",
            "Atomically roll back all file modifications from the latest edit transaction or inspect saved edit/checkpoint state." + ctx_note,
            std::move(p), {}));
    }

    return tools;
}

Json LocalToolExecutor::mcp_tool_definitions_for_session() const {
    return mcp_tool_definitions_for_workspace(workspace_root().string(), filesystem_scope(), sandbox_policy());
}

std::string LocalToolExecutor::build_mcp_server_instructions() const {
    std::ostringstream oss;
    oss << "DustCode Desktop Local PC Bridge is connected directly to the user's Windows/local machine. "
        << "Open workspace root: " << workspace_root().string() << ". "
        << "Active filesystem scope: " << describe_access_scope() << ". "
        << "Active OS Sandbox: " << describe_sandbox_status() << ". "
        << "Approval mode: " << approval_mode_to_string(approval_mode()) << ". "
        << "Whenever the user asks about files, folders, drives, code, patches, git, GitHub CLI, builds, toolchains, background tasks, or commands on their PC, "
        << "USE THESE 33 LOCAL TOOLS (analyze_project, verify_project, parse_errors, github_cloud_compile, rollback_edits, get_project_info, list_drives, list_dir, read_file, read_multiple_files, write_file, edit_file, apply_patch, move_file, delete_file, revert_file, get_file_info, glob_files, grep_search, find_symbol, run_command, start_background_command, get_background_output, stop_background_command, git_status, git_diff, git_log, git_branch, git_commit, github_cli, get_system_info, todo_write, todo_read) "
        << "instead of Dust cloud conversation/pod file tools like files__list.\n"
        << "Engineering workflow: 1) Call analyze_project to inspect structure, build system, instructions, symbols, and compiler availability; "
        << "2) Edit surgically and run verify_project (commands run with NO forced timeout); "
        << "3) If the required compiler is missing on the user's PC OR the user asks to compile on GitHub, call github_cloud_compile to compile remotely on GitHub Actions, inspect parsed diagnostics, fix errors, and re-verify; "
        << "4) Never stop artificially mid-task and always report honest verification results (changed files, build status, tests passed/failed, remaining issues).\n";
    std::string combined = build_combined_instructions();
    if (!combined.empty()) {
        oss << "\n" << combined;
    }
    return oss.str();
}

std::string LocalToolExecutor::build_live_workspace_context(const std::string& user_message) const {
    std::filesystem::path root = workspace_root();
    std::ostringstream oss;
    oss << "[Local Workspace Snapshot captured by DustCode Desktop IDE on the user's PC]\n"
        << "Active local folder: " << root.string() << "\n"
        << "Filesystem access scope: " << describe_access_scope() << "\n"
        << "OS Sandbox: " << describe_sandbox_status() << "\n"
        << "Approval mode: " << approval_mode_to_string(approval_mode()) << "\n";

    auto drives = enumerate_system_drives();
    if (!drives.empty()) {
        oss << "Local drives: ";
        for (size_t i = 0; i < drives.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << drives[i];
        }
        oss << "\n";
    }

    std::error_code ec;
    if (std::filesystem::exists(root / ".git" / "HEAD", ec)) {
        std::ifstream head(root / ".git" / "HEAD");
        std::string head_line;
        if (head && std::getline(head, head_line)) {
            oss << "Git HEAD: " << head_line << "\n";
        }
    }

    // List real files and subdirectories in the active workspace root
    if (std::filesystem::exists(root, ec) && std::filesystem::is_directory(root, ec)) {
        struct SnapEntry {
            std::string rel;
            bool is_dir;
            uintmax_t size;
            std::filesystem::path full;
        };
        std::vector<SnapEntry> items;
        std::filesystem::recursive_directory_iterator it(
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; !ec && it != end && items.size() < 120; it.increment(ec)) {
            std::error_code e2;
            std::string fname = it->path().filename().string();
            bool is_d = it->is_directory(e2);
            if (!fname.empty() && fname[0] == '.') {
                if (is_d) it.disable_recursion_pending();
                continue;
            }
            if (is_d && should_skip_dir_name(fname)) {
                it.disable_recursion_pending();
                continue;
            }
            if (is_d && it.depth() >= 1) {
                it.disable_recursion_pending();
            }
            auto rel = std::filesystem::relative(it->path(), root, e2);
            if (e2) continue;
            uintmax_t sz = is_d ? 0 : it->file_size(e2);
            items.push_back({normalize_slashes(rel.string()), is_d, sz, it->path()});
        }
        std::sort(items.begin(), items.end(), [](const SnapEntry& a, const SnapEntry& b) {
            if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
            return a.rel < b.rel;
        });

        oss << "Files & folders in '" << root.string() << "' (" << items.size() << " entries shown):\n";
        if (items.empty()) {
            oss << "  (empty directory)\n";
        } else {
            for (const auto& item : items) {
                if (item.is_dir) {
                    oss << "  [dir]  " << item.rel << "/\n";
                } else {
                    oss << "  [file] " << item.rel << " (" << item.size << " B)\n";
                }
            }
        }

        if (!user_message.empty()) {
            std::string msg_lower = to_lower_copy(user_message);
            int attached_files = 0;
            for (const auto& item : items) {
                if (item.is_dir || item.size == 0 || item.size > 128u * 1024u) continue;
                std::string rel_l = to_lower_copy(item.rel);
                std::string fname_l = to_lower_copy(item.full.filename().string());
                if (fname_l.size() < 3) continue;
                if (msg_lower.find(rel_l) != std::string::npos || msg_lower.find(fname_l) != std::string::npos) {
                    std::string fbytes, ferr;
                    if (read_file_bytes(item.full, 16u * 1024u, fbytes, ferr) && !is_binary_buffer(fbytes)) {
                        oss << "\n--- Local File Content: " << item.rel << " ---\n";
                        std::istringstream fiss(fbytes);
                        std::string fline;
                        int lno = 0;
                        while (std::getline(fiss, fline) && lno < 100) {
                            ++lno;
                            if (!fline.empty() && fline.back() == '\r') fline.pop_back();
                            oss << lno << ": " << fline << "\n";
                        }
                        if (lno >= 100) oss << "... [truncated preview; use read_file for remaining lines]\n";
                        if (++attached_files >= 3) break;
                    }
                }
            }
        }
    }

    std::string combined = build_combined_instructions();
    if (!combined.empty()) {
        oss << "\n" << combined;
    }

    oss << "[End Local Workspace Snapshot]\n\n";
    return oss.str();
}

std::string LocalToolExecutor::build_fallback_tool_prompt(bool hybrid_with_mcp) const {
    (void)hybrid_with_mcp;
    std::ostringstream oss;
    oss << "Note from user's DustCode Desktop IDE (local workspace: " << workspace_root().string()
        << ", scope: " << describe_access_scope()
        << ", sandbox: " << sandbox_policy_to_string(sandbox_policy())
        << ", mode: " << approval_mode_to_string(approval_mode()) << "):\n"
        << "My local IDE parses your reply on my PC and automatically executes any `<dustcode_tool>{...}</dustcode_tool>` JSON block you output, "
        << "then sends you the output in the next message (`<dustcode_tool_result>...`). "
        << "Whenever you need to work on my PC, output one or more blocks in this exact format and wait for `<dustcode_tool_result>`:\n"
        << "<dustcode_tool>{\"name\":\"TOOL_NAME\",\"arguments\":{...}}</dustcode_tool>\n"
        << "Supported local IDE tools (33):\n"
        << "- analyze_project(max_files?, max_symbols?), verify_project(build_command?, focused_test_command?, test_command?, run_tests?, run_static_checks?), parse_errors(output, exit_code?), github_cloud_compile(action?, repo?, branch?, workflow?, runner_os?, wait_for_completion?, download_artifacts?), rollback_edits(mode?)\n"
        << "- get_project_info(), list_drives(), list_dir(path?, recursive?, max_depth?), get_file_info(path)\n"
        << "- read_file(path, offset?, limit?), read_multiple_files(paths, max_lines_per_file?), write_file(path, content), edit_file(path, old_string, new_string, replace_all?, expected_replacements?), apply_patch(patch)\n"
        << "- move_file(source, destination), delete_file(path), revert_file(path, mode?), glob_files(pattern, path?), grep_search(pattern, path?, file_pattern?, literal?, context_lines?, files_only?), find_symbol(symbol, path?, file_pattern?)\n"
        << "- run_command(command, cwd?, shell?), start_background_command(command, cwd?, shell?), get_background_output(job_id), stop_background_command(job_id)\n"
        << "- git_status(path?), git_diff(path?, staged?, stat?, file?), git_log(path?, count?, file?), git_branch(action?, name?, path?), git_commit(message, all?, files?, path?)\n"
        << "- github_cli(action, repo?, number?, title?, body?, extra_args?), get_system_info(include_toolchains?, include_processes?)\n"
        << "- todo_write(todos), todo_read()\n"
        << "Note: Commands have NO forced timeout. If no local compiler is installed or the user asks to compile on GitHub, call github_cloud_compile.\n\n";
    return oss.str();
}

}  // namespace dustcode
