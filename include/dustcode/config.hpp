#pragma once

#include "dustcode/json.hpp"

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
    ReadOnly,          // Plan mode: read/search only; block all mutations and shell commands
    Suggest,           // Auto-allow read-only tools; ask before writes, edits, moves, deletes, commands
    AutoEdit,          // Auto-allow reads + file writes/edits/moves/patches; ask before deletes and commands
    FullAuto,          // Auto-allow normal local tools; still prompts on critical-risk commands & .git internals
    UnrestrictedAuto   // Zero-prompt autonomous mode: auto-allows all local & server tools without approval dialogs
};

enum class FilesystemScope {
    ProjectOnly,     // Restricted strictly to the open project folder
    AllowedFolders,  // Open project folder + user-approved additional folders
    WholeDrive,      // Entire drive containing the open project folder (e.g. C:\)
    FullPc           // All drives and folders on this computer
};

enum class SandboxPolicy {
    ReadOnly,          // OS-enforced read-only workspace sandbox, no network
    WorkspaceWrite,    // OS-enforced workspace read+write sandbox, no network (Codex safe default)
    WorkspaceNetwork,  // OS-enforced workspace read+write sandbox + outbound network (git/compilers/packages)
    FullAccess         // Unsandboxed user-level execution (Full PC, explicit opt-in)
};

struct GitHubAutomationConfig {
    bool enabled = false;               // Master optional toggle (OFF by default)
    bool auto_approve_read = false;     // Auto-approve read-only GitHub tools (list/get issues, PRs, discussions)
    bool auto_approve_issues = false;   // Auto-approve creating/updating/commenting on issues & projects
    bool auto_approve_prs = false;      // Auto-approve creating/reviewing/merging pull requests
    bool auto_approve_workflows = false;// Auto-approve workflow runs, releases, and discussions
    bool allow_local_gh_cli = false;    // Allow local structured github_cli (`gh`) tool execution

    Json to_json() const;
    static GitHubAutomationConfig from_json(const Json& j);
    bool allows_github_action(std::string_view tool_name) const;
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
    std::string default_reasoning_effort; // Empty = Default; "max_auto" = Highest supported; else none/minimal/low/medium/high/xhigh/maximal
    std::string username;
    std::string user_email;
    std::string user_full_name;
    std::string timezone = "UTC";
    std::string last_project_dir;
    ApprovalMode approval_mode = ApprovalMode::Suggest;
    FilesystemScope filesystem_scope = FilesystemScope::ProjectOnly;
    SandboxPolicy sandbox_policy = SandboxPolicy::WorkspaceWrite;
    std::vector<std::string> allowed_folders;
    std::string custom_system_instructions;
    bool auto_load_project_instructions = true;
    GitHubAutomationConfig github_automation;
    bool redact_secrets = true;
    bool protect_git_internals = true;
    int max_tool_rounds = 25;
    int command_timeout_sec = 0;  // 0 = no forced command timeout (runs until exit or user Stop/Esc)
    bool allow_outside_workspace = false;
    std::string credit_seat_tier;          // "", "free" (500), "pro" (8000), "max" (40000), "custom"
    double credit_monthly_budget = 0.0;    // 0 = unset
    double credit_remaining_override = -1.0; // <0 = unset; >=0 = user-synced remaining credits baseline
    // GitHub Cloud Compilation (for compiling on GitHub Actions when local PC has no compiler)
    std::string github_token;              // DPAPI/0600-protected PAT (optional; falls back to GH_TOKEN / gh auth)
    std::string github_compile_repo;       // Optional default "owner/repo" (auto-detected from .git/config if blank)
    std::string github_compile_branch = "dustcode-cloud-build";
    std::string github_compile_workflow;   // Optional workflow filename (auto-detected or dustcode-cloud-build.yml)
    std::string github_api_base_url;       // Optional override for testing (default: https://api.github.com)
    bool auto_route_models = false;        // Optional automatic fast/coding/deep reasoning effort routing

    std::string api_base_url() const;
    std::string effective_workos_base_url() const;
    std::string effective_github_api_base_url() const;
    bool has_credentials() const noexcept { return !workspace_id.empty() && !access_token.empty(); }
};

std::string approval_mode_to_string(ApprovalMode m);
std::optional<ApprovalMode> approval_mode_from_string(std::string_view s);
std::string filesystem_scope_to_string(FilesystemScope s);
std::optional<FilesystemScope> filesystem_scope_from_string(std::string_view s);
std::string sandbox_policy_to_string(SandboxPolicy p);
std::optional<SandboxPolicy> sandbox_policy_from_string(std::string_view s);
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
