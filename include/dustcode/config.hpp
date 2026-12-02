#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace dustcode {

enum class AuthMode {
    ApiKey,
    OAuthToken
};

enum class ApprovalMode {
    Suggest,   // Auto-allow read-only tools; ask before writes, edits, deletes, commands
    AutoEdit,  // Auto-allow reads + workspace writes/edits; ask before deletes and commands
    FullAuto   // Auto-allow all local tools inside workspace
};

struct AppConfig {
    std::string workspace_id;
    std::string access_token;  // API key (sk-...) or OAuth personal access token
    AuthMode auth_mode = AuthMode::ApiKey;
    std::string region = "us";  // "us" (https://dust.tt) or "eu" (https://eu.dust.tt)
    std::string custom_api_url;  // Optional override (e.g. http://127.0.0.1:8080 for testing)
    std::string default_agent_id = "dust";
    std::string default_agent_name = "Dust";
    std::string username;
    std::string timezone = "UTC";
    ApprovalMode approval_mode = ApprovalMode::Suggest;
    int max_tool_rounds = 20;
    int command_timeout_sec = 60;
    bool allow_outside_workspace = false;

    std::string api_base_url() const;
    bool has_credentials() const noexcept { return !workspace_id.empty() && !access_token.empty(); }
};

std::string approval_mode_to_string(ApprovalMode m);
std::optional<ApprovalMode> approval_mode_from_string(std::string_view s);
std::string auth_mode_to_string(AuthMode m);
AuthMode auth_mode_from_string(std::string_view s);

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
