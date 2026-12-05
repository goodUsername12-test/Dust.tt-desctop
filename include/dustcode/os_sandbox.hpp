#pragma once

#include "dustcode/config.hpp"
#include "dustcode/json.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dustcode {

enum class CommandRiskLevel {
    Safe,
    Elevated,
    Network,
    Critical
};

struct CommandRiskReport {
    CommandRiskLevel level = CommandRiskLevel::Safe;
    std::string reason;
    bool blocks_auto_approval = false;  // Critical commands always require explicit confirmation
    bool attempts_network = false;
};

struct SandboxCommandSpec {
    std::string command;
    std::filesystem::path cwd;
    std::string shell = "cmd";  // "cmd" or "powershell" on Windows; "/bin/sh" on POSIX
    int timeout_sec = 0;  // 0 = no forced timeout (runs until exit or cancel)
    SandboxPolicy policy = SandboxPolicy::WorkspaceWrite;
    std::filesystem::path workspace_root;
    std::vector<std::filesystem::path> allowed_folders;
    bool preserve_github_env = false;
    bool protect_git_internals = true;
};

struct SandboxExecResult {
    bool ok = false;
    bool cancelled = false;
    bool timed_out = false;
    bool sandbox_enforced = false;
    bool fail_closed = false;
    int exit_code = -1;
    std::string output;
    std::string backend;     // "windows-appcontainer", "windows-restricted-write-lowil", "windows-restricted-write", "windows-job-unsandboxed", "linux-landlock", "posix-sandbox", "posix-unsandboxed", "fail-closed"
    std::string diagnostics; // Optional diagnostic note (e.g., mitigation/fallback detail)
    std::string isolation_summary;
};

struct SandboxSelfTestCheck {
    std::string name;
    bool passed = false;
    std::string detail;
};

struct SandboxSelfTestReport {
    bool ok = false;
    std::string platform;
    std::string primary_backend;
    std::vector<SandboxSelfTestCheck> checks;
    Json to_json() const;
};

// Probe OS sandbox capabilities without spawning a command.
std::string describe_os_sandbox_support(SandboxPolicy policy,
                                        const std::filesystem::path& workspace_root = {});

// Pure security helpers (exposed for tests and LocalToolExecutor).
bool is_sensitive_env_key(std::string_view key, bool preserve_github = false);
bool is_direct_git_or_gh_command(std::string_view command);
std::string redact_secrets(std::string_view text);
std::string command_risk_level_to_string(CommandRiskLevel level);
CommandRiskReport classify_command_risk(std::string_view command, SandboxPolicy policy);

// Revoke DustCode's tracked OS sandbox ACLs (for a specific folder, or all tracked folders if empty).
// Returns the number of folder ACL entries revoked.
int revoke_sandbox_acls(const std::filesystem::path& optional_folder = {},
                        std::string* diagnostics_out = nullptr);

// Execute a command synchronously inside the OS-enforced sandbox for `spec.policy` (strictly fail-closed).
SandboxExecResult run_sandboxed_command(const SandboxCommandSpec& spec,
                                        std::atomic<bool>* cancel_flag = nullptr,
                                        size_t max_output_bytes = 256u * 1024u);

// Run a live, non-destructive OS sandbox verification probe in the active workspace and clean up afterwards.
SandboxSelfTestReport run_os_sandbox_selftest(const std::filesystem::path& workspace_root);

struct BackgroundJobStatus {
    std::string job_id;
    std::string command;
    std::string cwd;
    std::string sandbox_backend;
    int64_t pid = 0;
    bool running = false;
    int exit_code = -1;
    size_t total_output_bytes = 0;
    std::string output_chunk;
};

class BackgroundProcessManager {
public:
    BackgroundProcessManager();
    ~BackgroundProcessManager();

    BackgroundProcessManager(const BackgroundProcessManager&) = delete;
    BackgroundProcessManager& operator=(const BackgroundProcessManager&) = delete;

    // Start a long-running sandboxed command in the background; returns job_id or empty on error.
    std::string start_job(const SandboxCommandSpec& spec, std::string& error_out, std::string& backend_out);

    // Poll captured stdout/stderr (either from `byte_offset` or tail bytes if `from_end` is true).
    bool poll_job(const std::string& job_id, size_t byte_offset, size_t max_bytes,
                  BackgroundJobStatus& out_status, std::string& error_out);

    // Terminate a running job and its entire child process tree.
    bool stop_job(const std::string& job_id, std::string& error_out);

    // List all tracked background jobs.
    std::vector<BackgroundJobStatus> list_jobs();

    // Stop and clean up all jobs.
    void stop_all();

private:
    struct JobEntry;
    std::mutex mutex_;
    std::vector<std::shared_ptr<JobEntry>> jobs_;
    int next_id_ = 1;
};

}  // namespace dustcode
