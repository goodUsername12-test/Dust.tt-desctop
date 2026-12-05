#include "dustcode/config.hpp"
#include "dustcode/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>
#else
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace dustcode {
namespace {

std::string get_env_str(const char* name) {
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

std::string default_username() {
#ifdef _WIN32
    std::string u = get_env_str("USERNAME");
    return u.empty() ? "dustcode_user" : u;
#else
    std::string u = get_env_str("USER");
    if (!u.empty()) return u;
    struct passwd* pw = ::getpwuid(::getuid());
    if (pw && pw->pw_name) return pw->pw_name;
    return "dustcode_user";
#endif
}

std::string to_lower_slashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

#ifdef _WIN32
static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const uint8_t* data, size_t len) {
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kB64[(v >> 18) & 0x3F]);
        out.push_back(kB64[(v >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kB64[(v >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kB64[v & 0x3F] : '=');
    }
    return out;
}

std::vector<uint8_t> base64_decode(std::string_view s) {
    std::vector<int> T(256, -1);
    for (int i = 0; i < 64; ++i) T[static_cast<unsigned char>(kB64[i])] = i;
    std::vector<uint8_t> out;
    int val = 0, valb = -8;
    for (unsigned char c : s) {
        if (T[c] == -1) break;
        val = (val << 6) + T[c];
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<uint8_t>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}
#endif

}  // namespace

Json GitHubAutomationConfig::to_json() const {
    Json j = Json::object();
    j.set("enabled", enabled);
    j.set("autoApproveRead", auto_approve_read);
    j.set("autoApproveIssues", auto_approve_issues);
    j.set("autoApprovePrs", auto_approve_prs);
    j.set("autoApproveWorkflows", auto_approve_workflows);
    j.set("allowLocalGhCli", allow_local_gh_cli);
    return j;
}

GitHubAutomationConfig GitHubAutomationConfig::from_json(const Json& j) {
    GitHubAutomationConfig cfg;
    if (!j.is_object()) return cfg;
    cfg.enabled = j.get("enabled").as_bool(false);
    cfg.auto_approve_read = j.get("autoApproveRead").as_bool(false);
    cfg.auto_approve_issues = j.get("autoApproveIssues").as_bool(false);
    cfg.auto_approve_prs = j.get("autoApprovePrs").as_bool(false);
    cfg.auto_approve_workflows = j.get("autoApproveWorkflows").as_bool(false);
    cfg.allow_local_gh_cli = j.get("allowLocalGhCli").as_bool(false);
    return cfg;
}

bool GitHubAutomationConfig::allows_github_action(std::string_view tool_name) const {
    if (!enabled) return false;
    std::string lower = to_lower_ascii(tool_name);
    // Strip server prefix like "github__"
    size_t sep = lower.rfind("__");
    if (sep != std::string::npos) {
        lower = lower.substr(sep + 2);
    }

    // Read-only GitHub operations
    if (lower.rfind("get_", 0) == 0 || lower.rfind("list_", 0) == 0 ||
        lower.rfind("search_", 0) == 0 || lower == "auth_status" ||
        lower == "repo_view" || lower == "repo_clone" ||
        lower == "issue_list" || lower == "issue_view" ||
        lower == "pr_list" || lower == "pr_view" ||
        lower == "workflow_list" || lower == "release_list") {
        return auto_approve_read;
    }

    // Pull requests & reviews & merges
    if (lower.find("pull_request") != std::string::npos ||
        lower.rfind("pr_", 0) == 0 || lower.find("review") != std::string::npos ||
        lower.find("merge") != std::string::npos) {
        return auto_approve_prs;
    }

    // Issues, comments, labels, projects
    if (lower.find("issue") != std::string::npos ||
        lower.find("project") != std::string::npos ||
        lower.find("comment") != std::string::npos) {
        return auto_approve_issues;
    }

    // Workflows, discussions, releases, pushes
    if (lower.find("workflow") != std::string::npos ||
        lower.find("discussion") != std::string::npos ||
        lower.find("release") != std::string::npos ||
        lower.find("action") != std::string::npos) {
        return auto_approve_workflows;
    }

    return false;
}

std::string AppConfig::api_base_url() const {
    if (!custom_api_url.empty()) {
        std::string u = custom_api_url;
        size_t api_pos = u.find("/api/v1");
        if (api_pos != std::string::npos) {
            u.resize(api_pos);
        }
        while (!u.empty() && u.back() == '/') u.pop_back();
        return u;
    }
    if (region == "eu" || region == "EU" || region == "europe-west1") {
        return "https://eu.dust.tt";
    }
    return "https://dust.tt";
}

std::string AppConfig::effective_workos_base_url() const {
    if (!workos_base_url.empty()) {
        std::string u = workos_base_url;
        while (!u.empty() && u.back() == '/') u.pop_back();
        return u;
    }
    return "https://api.workos.com";
}

std::string AppConfig::effective_github_api_base_url() const {
    if (!github_api_base_url.empty()) {
        std::string u = github_api_base_url;
        while (!u.empty() && u.back() == '/') u.pop_back();
        return u;
    }
    return "https://api.github.com";
}

std::string approval_mode_to_string(ApprovalMode m) {
    switch (m) {
        case ApprovalMode::ReadOnly: return "read-only";
        case ApprovalMode::Suggest: return "suggest";
        case ApprovalMode::AutoEdit: return "auto-edit";
        case ApprovalMode::FullAuto: return "full-auto";
        case ApprovalMode::UnrestrictedAuto: return "unrestricted-auto";
    }
    return "suggest";
}

std::optional<ApprovalMode> approval_mode_from_string(std::string_view s) {
    if (s == "read-only" || s == "read_only" || s == "plan") return ApprovalMode::ReadOnly;
    if (s == "suggest" || s == "ask") return ApprovalMode::Suggest;
    if (s == "auto-edit" || s == "auto_edit") return ApprovalMode::AutoEdit;
    if (s == "full-auto" || s == "full_auto" || s == "auto") return ApprovalMode::FullAuto;
    if (s == "unrestricted-auto" || s == "unrestricted_auto" ||
        s == "unrestricted" || s == "yolo") return ApprovalMode::UnrestrictedAuto;
    return std::nullopt;
}

std::string filesystem_scope_to_string(FilesystemScope s) {
    switch (s) {
        case FilesystemScope::ProjectOnly: return "project";
        case FilesystemScope::AllowedFolders: return "allowed_folders";
        case FilesystemScope::WholeDrive: return "drive";
        case FilesystemScope::FullPc: return "full_pc";
    }
    return "project";
}

std::optional<FilesystemScope> filesystem_scope_from_string(std::string_view s) {
    if (s == "project" || s == "project_only" || s == "workspace") return FilesystemScope::ProjectOnly;
    if (s == "allowed_folders" || s == "folders") return FilesystemScope::AllowedFolders;
    if (s == "drive" || s == "whole_drive") return FilesystemScope::WholeDrive;
    if (s == "full_pc" || s == "full-pc" || s == "all" || s == "unrestricted") return FilesystemScope::FullPc;
    return std::nullopt;
}

std::string sandbox_policy_to_string(SandboxPolicy p) {
    switch (p) {
        case SandboxPolicy::ReadOnly: return "read-only";
        case SandboxPolicy::WorkspaceWrite: return "workspace";
        case SandboxPolicy::WorkspaceNetwork: return "workspace-net";
        case SandboxPolicy::FullAccess: return "full-access";
    }
    return "workspace";
}

std::optional<SandboxPolicy> sandbox_policy_from_string(std::string_view s) {
    if (s == "read-only" || s == "read_only" || s == "readonly") return SandboxPolicy::ReadOnly;
    if (s == "workspace" || s == "workspace-write" || s == "workspace_write") return SandboxPolicy::WorkspaceWrite;
    if (s == "workspace-net" || s == "workspace_net" || s == "workspace-network") return SandboxPolicy::WorkspaceNetwork;
    if (s == "full-access" || s == "full_access" || s == "danger-full-access" || s == "off") return SandboxPolicy::FullAccess;
    return std::nullopt;
}

std::string auth_mode_to_string(AuthMode m) {
    return (m == AuthMode::OAuthToken) ? "oauth" : "api_key";
}

AuthMode auth_mode_from_string(std::string_view s) {
    return (s == "oauth") ? AuthMode::OAuthToken : AuthMode::ApiKey;
}

bool is_unsuitable_default_workdir(const std::filesystem::path& p) {
    if (p.empty()) return true;
    std::string norm = to_lower_slashes(p.lexically_normal().string());
    while (norm.size() > 1 && norm.back() == '/') norm.pop_back();

    static const char* const kBadSubstrings[] = {
        "/microsoft/edge",
        "/google/chrome",
        "/mozilla firefox",
        "/bravesoftware/",
        "/opera software/",
        "/appdata/local/temp",
        "/appdata/local/microsoft",
        "/appdata/local/programs",
        "/appdata/roaming/microsoft",
        "/program files (x86)",
        "/program files/",
        "/programdata",
        "/windows/system32",
        "/windows/syswow64",
        "/windows/winsxs",
        "/$recycle.bin",
    };
    for (const char* bad : kBadSubstrings) {
        if (norm.find(bad) != std::string::npos) return true;
    }
    if (norm.size() >= 10 && norm.substr(norm.size() - 8) == "/windows") return true;
    if (norm.size() >= 14 && norm.substr(norm.size() - 14) == "/program files") return true;
    if (norm == "/usr" || norm == "/bin" || norm == "/sbin" || norm == "/etc" || norm == "/var") return true;
    return false;
}

std::filesystem::path resolve_default_workdir(const std::string& explicit_workdir,
                                              const std::string& saved_last_dir) {
    std::error_code ec;
    if (!explicit_workdir.empty()) {
        std::filesystem::path p(explicit_workdir);
        if (std::filesystem::exists(p, ec) && std::filesystem::is_directory(p, ec)) {
            return p;
        }
    }

    if (!saved_last_dir.empty()) {
        std::filesystem::path p(saved_last_dir);
        if (!is_unsuitable_default_workdir(p) &&
            std::filesystem::exists(p, ec) && std::filesystem::is_directory(p, ec)) {
            return p;
        }
    }

    std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (!ec && !cwd.empty() && !is_unsuitable_default_workdir(cwd) &&
        std::filesystem::exists(cwd, ec) && std::filesystem::is_directory(cwd, ec)) {
        return cwd;
    }

#ifdef _WIN32
    std::string profile = get_env_str("USERPROFILE");
    if (!profile.empty()) {
        std::filesystem::path docs = std::filesystem::path(profile) / "Documents";
        if (std::filesystem::exists(docs, ec) && std::filesystem::is_directory(docs, ec)) {
            return docs;
        }
        std::filesystem::path home(profile);
        if (std::filesystem::exists(home, ec) && std::filesystem::is_directory(home, ec)) {
            return home;
        }
    }
    std::filesystem::path cdrive("C:\\");
    if (std::filesystem::exists(cdrive, ec)) return cdrive;
#else
    std::string home = get_env_str("HOME");
    if (!home.empty()) {
        std::filesystem::path docs = std::filesystem::path(home) / "Documents";
        if (std::filesystem::exists(docs, ec) && std::filesystem::is_directory(docs, ec)) {
            return docs;
        }
        std::filesystem::path hp(home);
        if (std::filesystem::exists(hp, ec) && std::filesystem::is_directory(hp, ec)) {
            return hp;
        }
    }
#endif
    return cwd.empty() ? std::filesystem::path(".") : cwd;
}

std::filesystem::path default_config_path() {
#ifdef _WIN32
    std::string appdata = get_env_str("APPDATA");
    if (!appdata.empty()) {
        return std::filesystem::path(appdata) / "DustCode" / "config.json";
    }
    std::string profile = get_env_str("USERPROFILE");
    if (!profile.empty()) {
        return std::filesystem::path(profile) / ".dustcode" / "config.json";
    }
    return std::filesystem::path("dustcode_config.json");
#else
    std::string xdg = get_env_str("XDG_CONFIG_HOME");
    if (!xdg.empty()) {
        return std::filesystem::path(xdg) / "dustcode" / "config.json";
    }
    std::string home = get_env_str("HOME");
    if (!home.empty()) {
        return std::filesystem::path(home) / ".config" / "dustcode" / "config.json";
    }
    return std::filesystem::path(".dustcode_config.json");
#endif
}

std::string protect_secret(const std::string& plain) {
    if (plain.empty()) return "";
#ifdef _WIN32
    DATA_BLOB in_blob{};
    in_blob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
    in_blob.cbData = static_cast<DWORD>(plain.size());
    DATA_BLOB out_blob{};
    if (CryptProtectData(&in_blob, L"DustCodeToken", nullptr, nullptr, nullptr,
                         CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
        std::string encoded = "dpapi:" + base64_encode(out_blob.pbData, out_blob.cbData);
        LocalFree(out_blob.pbData);
        return encoded;
    }
#endif
    return "plain:" + plain;
}

std::string unprotect_secret(const std::string& stored) {
    if (stored.empty()) return "";
    if (stored.rfind("plain:", 0) == 0) {
        return stored.substr(6);
    }
#ifdef _WIN32
    if (stored.rfind("dpapi:", 0) == 0) {
        auto bytes = base64_decode(stored.substr(6));
        if (bytes.empty()) return "";
        DATA_BLOB in_blob{};
        in_blob.pbData = bytes.data();
        in_blob.cbData = static_cast<DWORD>(bytes.size());
        DATA_BLOB out_blob{};
        if (CryptUnprotectData(&in_blob, nullptr, nullptr, nullptr, nullptr,
                               CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
            std::string plain(reinterpret_cast<char*>(out_blob.pbData), out_blob.cbData);
            SecureZeroMemory(out_blob.pbData, out_blob.cbData);
            LocalFree(out_blob.pbData);
            return plain;
        }
        return "";
    }
#endif
    return stored;
}

AppConfig load_config(const std::filesystem::path& path) {
    AppConfig cfg;
    cfg.username = default_username();

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return cfg;

    std::ostringstream ss;
    ss << ifs.rdbuf();
    auto parsed = Json::parse(ss.str());
    if (!parsed || !parsed->is_object()) return cfg;

    const Json& j = *parsed;
    cfg.workspace_id = j.get("workspace_id").as_string_or("");
    cfg.workspace_name = j.get("workspace_name").as_string_or("");
    cfg.access_token = unprotect_secret(j.get("access_token").as_string_or(""));
    cfg.refresh_token = unprotect_secret(j.get("refresh_token").as_string_or(""));
    cfg.token_expires_at = j.get("token_expires_at").as_int(0);
    cfg.auth_mode = auth_mode_from_string(j.get("auth_mode").as_string_or("api_key"));
    cfg.region = j.get("region").as_string_or("us");
    cfg.custom_api_url = j.get("custom_api_url").as_string_or("");
    cfg.workos_base_url = j.get("workos_base_url").as_string_or("");
    cfg.default_agent_id = j.get("default_agent_id").as_string_or("dust");
    cfg.default_agent_name = j.get("default_agent_name").as_string_or("Dust");
    cfg.default_model_provider = j.get("default_model_provider").as_string_or("");
    cfg.default_model_id = j.get("default_model_id").as_string_or("");
    cfg.default_reasoning_effort = j.get("default_reasoning_effort").as_string_or("");
    if (j.contains("username") && j.get("username").is_string() && !j.get("username").as_string().empty()) {
        cfg.username = j.get("username").as_string();
    }
    cfg.user_email = j.get("user_email").as_string_or("");
    cfg.user_full_name = j.get("user_full_name").as_string_or("");
    cfg.timezone = j.get("timezone").as_string_or("UTC");
    cfg.last_project_dir = j.get("last_project_dir").as_string_or("");
    if (auto am = approval_mode_from_string(j.get("approval_mode").as_string_or("suggest"))) {
        cfg.approval_mode = *am;
    }
    cfg.max_tool_rounds = static_cast<int>(j.get("max_tool_rounds").as_int(25));
    if (cfg.max_tool_rounds < 1) cfg.max_tool_rounds = 1;
    if (cfg.max_tool_rounds > 100) cfg.max_tool_rounds = 100;

    cfg.command_timeout_sec = static_cast<int>(j.get("command_timeout_sec").as_int(0));
    if (cfg.command_timeout_sec < 0) cfg.command_timeout_sec = 0;

    cfg.allow_outside_workspace = j.get("allow_outside_workspace").as_bool(false);
    if (j.contains("filesystem_scope")) {
        if (auto fs = filesystem_scope_from_string(j.get("filesystem_scope").as_string_or("project"))) {
            cfg.filesystem_scope = *fs;
            cfg.allow_outside_workspace = (*fs == FilesystemScope::FullPc);
        }
    } else if (cfg.allow_outside_workspace) {
        cfg.filesystem_scope = FilesystemScope::FullPc;
    }

    if (j.contains("sandbox_policy")) {
        if (auto sp = sandbox_policy_from_string(j.get("sandbox_policy").as_string_or("workspace"))) {
            cfg.sandbox_policy = *sp;
        }
    } else if (cfg.filesystem_scope == FilesystemScope::FullPc) {
        cfg.sandbox_policy = SandboxPolicy::FullAccess;
    }

    if (j.get("allowed_folders").is_array()) {
        for (const auto& item : j.get("allowed_folders").as_array()) {
            if (item.is_string() && !item.as_string().empty()) {
                cfg.allowed_folders.push_back(item.as_string());
            }
        }
    }

    cfg.custom_system_instructions = j.get("custom_system_instructions").as_string_or("");
    cfg.auto_load_project_instructions = j.get("auto_load_project_instructions").as_bool(true);
    if (j.get("github_automation").is_object()) {
        cfg.github_automation = GitHubAutomationConfig::from_json(j.get("github_automation"));
    }
    cfg.redact_secrets = j.get("redact_secrets").as_bool(true);
    cfg.protect_git_internals = j.get("protect_git_internals").as_bool(true);
    cfg.credit_seat_tier = j.get("credit_seat_tier").as_string_or("");
    cfg.credit_monthly_budget = j.get("credit_monthly_budget").as_double(0.0);
    cfg.credit_remaining_override = j.get("credit_remaining_override").as_double(-1.0);
    cfg.github_token = unprotect_secret(j.get("github_token").as_string_or(""));
    cfg.github_compile_repo = j.get("github_compile_repo").as_string_or("");
    if (j.contains("github_compile_branch") && j.get("github_compile_branch").is_string() &&
        !j.get("github_compile_branch").as_string().empty()) {
        cfg.github_compile_branch = j.get("github_compile_branch").as_string();
    }
    cfg.github_compile_workflow = j.get("github_compile_workflow").as_string_or("");
    cfg.github_api_base_url = j.get("github_api_base_url").as_string_or("");
    cfg.auto_route_models = j.get("auto_route_models").as_bool(false);
    return cfg;
}

bool save_config(const AppConfig& cfg, const std::filesystem::path& path, std::string* error_out) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            if (error_out) *error_out = "Failed to create config directory: " + ec.message();
            return false;
        }
    }

    Json j = Json::object();
    j.set("workspace_id", cfg.workspace_id);
    if (!cfg.workspace_name.empty()) j.set("workspace_name", cfg.workspace_name);
    j.set("access_token", protect_secret(cfg.access_token));
    if (!cfg.refresh_token.empty()) j.set("refresh_token", protect_secret(cfg.refresh_token));
    if (cfg.token_expires_at > 0) j.set("token_expires_at", cfg.token_expires_at);
    j.set("auth_mode", auth_mode_to_string(cfg.auth_mode));
    j.set("region", cfg.region);
    if (!cfg.custom_api_url.empty()) j.set("custom_api_url", cfg.custom_api_url);
    if (!cfg.workos_base_url.empty()) j.set("workos_base_url", cfg.workos_base_url);
    j.set("default_agent_id", cfg.default_agent_id);
    j.set("default_agent_name", cfg.default_agent_name);
    if (!cfg.default_model_provider.empty()) j.set("default_model_provider", cfg.default_model_provider);
    if (!cfg.default_model_id.empty()) j.set("default_model_id", cfg.default_model_id);
    if (!cfg.default_reasoning_effort.empty()) j.set("default_reasoning_effort", cfg.default_reasoning_effort);
    j.set("username", cfg.username);
    if (!cfg.user_email.empty()) j.set("user_email", cfg.user_email);
    if (!cfg.user_full_name.empty()) j.set("user_full_name", cfg.user_full_name);
    j.set("timezone", cfg.timezone);
    if (!cfg.last_project_dir.empty()) j.set("last_project_dir", cfg.last_project_dir);
    j.set("approval_mode", approval_mode_to_string(cfg.approval_mode));
    j.set("filesystem_scope", filesystem_scope_to_string(cfg.filesystem_scope));
    j.set("sandbox_policy", sandbox_policy_to_string(cfg.sandbox_policy));
    if (!cfg.allowed_folders.empty()) {
        Json af = Json::array();
        for (const auto& f : cfg.allowed_folders) {
            if (!f.empty()) af.push_back(f);
        }
        j.set("allowed_folders", std::move(af));
    }
    if (!cfg.custom_system_instructions.empty()) {
        j.set("custom_system_instructions", cfg.custom_system_instructions);
    }
    j.set("auto_load_project_instructions", cfg.auto_load_project_instructions);
    j.set("github_automation", cfg.github_automation.to_json());
    j.set("redact_secrets", cfg.redact_secrets);
    j.set("protect_git_internals", cfg.protect_git_internals);
    j.set("max_tool_rounds", cfg.max_tool_rounds);
    j.set("command_timeout_sec", cfg.command_timeout_sec);
    j.set("allow_outside_workspace", cfg.allow_outside_workspace);
    if (!cfg.credit_seat_tier.empty()) j.set("credit_seat_tier", cfg.credit_seat_tier);
    if (cfg.credit_monthly_budget > 0.0) j.set("credit_monthly_budget", cfg.credit_monthly_budget);
    if (cfg.credit_remaining_override >= 0.0) j.set("credit_remaining_override", cfg.credit_remaining_override);
    if (!cfg.github_token.empty()) j.set("github_token", protect_secret(cfg.github_token));
    if (!cfg.github_compile_repo.empty()) j.set("github_compile_repo", cfg.github_compile_repo);
    if (!cfg.github_compile_branch.empty()) j.set("github_compile_branch", cfg.github_compile_branch);
    if (!cfg.github_compile_workflow.empty()) j.set("github_compile_workflow", cfg.github_compile_workflow);
    if (!cfg.github_api_base_url.empty()) j.set("github_api_base_url", cfg.github_api_base_url);
    j.set("auto_route_models", cfg.auto_route_models);

    std::filesystem::path tmp_path = path;
    tmp_path += ".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            if (error_out) *error_out = "Failed to open config file for writing: " + tmp_path.string();
            return false;
        }
        std::string serialized = j.dump(2) + "\n";
        ofs.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        if (!ofs) {
            if (error_out) *error_out = "Failed while writing config file";
            return false;
        }
    }

#ifndef _WIN32
    ::chmod(tmp_path.c_str(), 0600);
#endif

    std::filesystem::rename(tmp_path, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp_path, path, ec);
        if (ec) {
            if (error_out) *error_out = "Failed to replace config file: " + ec.message();
            return false;
        }
    }
    return true;
}

bool delete_config(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::remove(path, ec);
}

void apply_env_overrides(AppConfig& cfg) {
    if (auto v = get_env_str("DUST_WORKSPACE_ID"); !v.empty()) cfg.workspace_id = v;
    if (auto v = get_env_str("DUST_ACCESS_TOKEN"); !v.empty()) {
        cfg.access_token = v;
        cfg.auth_mode = AuthMode::OAuthToken;
    } else if (auto api_key = get_env_str("DUST_API_KEY"); !api_key.empty()) {
        cfg.access_token = api_key;
        cfg.auth_mode = AuthMode::ApiKey;
    }
    if (auto v = get_env_str("DUST_REGION"); !v.empty()) cfg.region = v;
    if (auto v = get_env_str("DUST_API_URL"); !v.empty()) cfg.custom_api_url = v;
    if (auto v = get_env_str("DUST_AGENT"); !v.empty()) {
        cfg.default_agent_id = v;
        cfg.default_agent_name = v;
    }
    if (cfg.github_token.empty()) {
        if (auto v = get_env_str("DUSTCODE_GITHUB_TOKEN"); !v.empty()) cfg.github_token = v;
        else if (auto v2 = get_env_str("GH_TOKEN"); !v2.empty()) cfg.github_token = v2;
        else if (auto v3 = get_env_str("GITHUB_TOKEN"); !v3.empty()) cfg.github_token = v3;
    }
    if (auto v = get_env_str("DUSTCODE_GITHUB_API_URL"); !v.empty()) cfg.github_api_base_url = v;
}

}  // namespace dustcode
