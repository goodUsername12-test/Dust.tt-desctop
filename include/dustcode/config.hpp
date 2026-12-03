#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dustcode {

enum class AuthMode {
    ApiKey,
    OAuthToken
};

enum class ApprovalMode {
    ReadOnly,  // Plan mode: read/search only; block all mutations and shell commands
    Suggest,   // Auto-allow read-only tools; ask before writes, edits, moves, deletes, commands
    AutoEdit,  // Auto-allow reads + file writes/edits/moves; ask before deletes and commands
    FullAuto   // Auto-allow all local tools within the active filesystem access scope
};

enum class FilesystemScope {
    ProjectOnly,     // Restricted strictly to the open project folder
    AllowedFolders,  // Open project folder + user-approved additional folders
    WholeDrive,      // Entire drive containing the open project folder (e.g. C:\)
    FullPc           // All drives and folders on this computer
};

struct AppConfig {
    std::string workspace_id;
    std::string workspace_name;
    std::string access_token;   // API key (sk-...) or WorkOS OAuth access token
    std::string refresh_token;  // WorkOS OAuth refresh token (encrypted at rest with DPAPI on Windows)
    int64_t token_expires_at = 0;  // Unix timestamp (seconds) from JWT exp claim
    AuthMode auth_mode = AuthMode::ApiKey;
    std::string region = "us";  // "us" / "us-central1" (https://dust.tt) or "eu" / "europe-west1" (https://eu.dust.tt)
    std::string custom_api_url;  // Optional override (e.g. http://127.0.0.1:8080 for testing)
    std::string workos_base_url; // Optional override for WorkOS OAuth tests (default: https://api.workos.com)
    std::string default_agent_id = "dust";
    std::string default_agent_name = "Dust";
    std::string default_model_provider;   // Empty = Agent default
    std::string default_model_id;         // Empty = Agent default
    std::string default_reasoning_effort; // Empty = Default; else none/minimal/low/medium/high/xhigh/maximal
    std::string username;
    std::string user_email;
    std::string user_full_name;
    std::string timezone = "UTC";
    std::string last_project_dir;
    ApprovalMode approval_mode = ApprovalMode::Suggest;
    FilesystemScope filesystem_scope = FilesystemScope::ProjectOnly;
    std::vector<std::string> allowed_folders;
    int max_tool_rounds = 25;
    int command_timeout_sec = 60;
    bool allow_outside_workspace = false;

    std::string api_base_url() const;
    std::string effective_workos_base_url() const;
    bool has_credentials() const noexcept { return !workspace_id.empty() && !access_token.empty(); }
};

std::string approval_mode_to_string(ApprovalMode m);
std::optional<ApprovalMode> approval_mode_from_string(std::string_view s);
std::string filesystem_scope_to_string(FilesystemScope s);
std::optional<FilesystemScope> filesystem_scope_from_string(std::string_view s);
std::string auth_mode_to_string(AuthMode m);
AuthMode auth_mode_from_string(std::string_view s);

bool is_unsuitable_default_workdir(const std::filesystem::path& p);
std::filesystem::path resolve_default_workdir(const std::string& explicit_workdir,
                                              const std::string& saved_last_dir);

std::filesystem::path default_config_path();
AppConfig load_config(const std::filesystem::path& path = default_config_path());
bool save_config(const AppConfig& cfg, const std::filesystem::path& path = default_config_path(),
                 std::string* error_out = nullptr);
bool delete_config(const std::filesystem::path& path = default_config_path());
void apply_env_overrides(AppConfig& cfg);

// Secret protection helpers (DPAPI on Windows, plain UTF-8 with 0600 file perms on POSIX)
std::string protect_secret(const std::string& plain);
std::string unprotect_secret(const std::string& stored);

}  // namespace dustcode
