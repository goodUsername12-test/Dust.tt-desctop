#pragma once

#include "dustcode/config.hpp"
#include "dustcode/json.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dustcode {

struct SandboxCommandSpec {
    std::string command;
    std::filesystem::path cwd;
    std::string shell = "cmd";  // "cmd" or "powershell" on Windows; "/bin/sh" on POSIX
    int timeout_sec = 60;
    SandboxPolicy policy = SandboxPolicy::WorkspaceWrite;
    std::filesystem::path workspace_root;
    std::vector<std::filesystem::path> allowed_folders;
    bool preserve_github_env = false;
};

struct SandboxExecResult {
    bool ok = false;
    bool cancelled = false;
    bool timed_out = false;
    int exit_code = -1;
    std::string output;
    std::string backend;     // "windows-appcontainer", "windows-restricted-token", "windows-job-unsandboxed", "posix-sandbox", "posix-unsandboxed"
    std::string diagnostics; // Optional diagnostic note (e.g., fallback reason)
};

// Probe OS sandbox capabilities without spawning a command.
std::string describe_os_sandbox_support(SandboxPolicy policy);

// Execute a command synchronously inside the OS-enforced sandbox for `spec.policy`.
SandboxExecResult run_sandboxed_command(const SandboxCommandSpec& spec,
                                        std::atomic<bool>* cancel_flag = nullptr,
                                        size_t max_output_bytes = 256u * 1024u);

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
