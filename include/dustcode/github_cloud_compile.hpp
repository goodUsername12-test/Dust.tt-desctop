#pragma once

#include "dustcode/coding_engine.hpp"
#include "dustcode/config.hpp"
#include "dustcode/http_client.hpp"
#include "dustcode/json.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace dustcode {

struct CloudArtifactInfo {
    int64_t id = 0;
    std::string name;
    int64_t size_bytes = 0;
    std::string download_url;
    std::string local_saved_path;

    Json to_json() const;
};

struct CloudJobInfo {
    int64_t id = 0;
    std::string name;
    std::string status;
    std::string conclusion;
    std::string html_url;
    std::vector<std::string> failed_steps;

    Json to_json() const;
};

struct CloudCompileRequest {
    std::string action = "sync_and_compile"; // detect | generate_workflow | sync_and_compile | dispatch | status | download_artifact
    std::string repo;                        // "owner/repo" (optional; defaults to config or .git/config)
    std::string branch;                      // Target branch (default: config or "dustcode-cloud-build")
    std::string workflow;                    // Workflow filename (optional; auto-detect or "dustcode-cloud-build.yml")
    std::string runner_os = "windows-latest";// windows-latest | ubuntu-latest | macos-latest
    std::string build_command;               // Optional custom build command for generated workflow
    std::string test_command;                // Optional custom test command for generated workflow
    std::string artifact_path;               // Optional path/glob to upload as GitHub Actions artifact
    std::string commit_message;              // Optional commit message for sync_and_compile
    bool ensure_workflow = true;             // Auto-create dustcode-cloud-build.yml if repo has no workflows
    bool wait_for_completion = true;         // Poll Actions run until completed (no forced short timeout; respects cancel_flag)
    bool download_artifacts = false;         // Download artifacts into workspace/dist/github-artifacts/ on success
    int64_t run_id = 0;                      // Optional explicit run_id for status
    int64_t artifact_id = 0;                 // Optional explicit artifact_id for download_artifact
    std::string artifact_name;               // Optional artifact name filter
    std::string output_dir;                  // Optional relative dir for downloaded artifacts (default: dist/github-artifacts)
    int poll_interval_ms = 5000;             // Poll interval (can be reduced in tests)
};

struct CloudCompileResult {
    bool ok = false;
    bool cancelled = false;
    std::string action;
    std::string repo;
    std::string branch;
    std::string workflow;
    std::string commit_sha;
    int64_t run_id = 0;
    std::string run_status;
    std::string run_conclusion;
    std::string run_url;
    int files_uploaded = 0;
    std::string workflow_yaml_generated;
    std::vector<CloudJobInfo> jobs;
    std::vector<CloudArtifactInfo> artifacts;
    DiagnosticsReport diagnostics;
    std::string raw_log_excerpt;
    std::string summary;
    std::string error;

    Json to_json() const;
    std::string format_for_agent() const;
};

class GitHubCloudCompiler {
public:
    using ProgressCallback = std::function<void(const std::string& status_msg)>;

    GitHubCloudCompiler(const AppConfig& cfg, std::filesystem::path workspace_root);

    // Pure generator: creates a tailored GitHub Actions build workflow YAML for the detected project.
    static std::string generate_workflow_yaml(const RepoProfile& profile,
                                              const std::string& runner_os = "windows-latest",
                                              const std::string& custom_build_cmd = "",
                                              const std::string& custom_test_cmd = "",
                                              const std::string& custom_artifact_path = "");

    // Base64 encoder exposed for tests and GitHub blob uploads.
    static std::string base64_encode(std::string_view bytes);

    // Execute any cloud compile action using pure HTTP/HTTPS REST calls (no local compiler, git, or gh required).
    CloudCompileResult execute(const CloudCompileRequest& req,
                               std::atomic<bool>* cancel_flag = nullptr,
                               const ProgressCallback& progress_cb = nullptr) const;

private:
    std::string resolve_token() const;
    std::string resolve_repo(const CloudCompileRequest& req, const RepoProfile& prof) const;
    HttpResponse gh_request(const std::string& method,
                            const std::string& path_or_url,
                            const std::string& token,
                            const std::string& body,
                            std::atomic<bool>* cancel_flag,
                            bool accept_raw = false) const;
    HttpResponse gh_get_follow_redirect(const std::string& path_or_url,
                                        const std::string& token,
                                        std::atomic<bool>* cancel_flag) const;
    void fetch_run_jobs_logs_and_artifacts(const std::string& owner_repo,
                                           int64_t run_id,
                                           const std::string& token,
                                           bool download_artifacts,
                                           const std::string& artifact_name_filter,
                                           const std::string& output_dir,
                                           std::atomic<bool>* cancel_flag,
                                           const ProgressCallback& progress_cb,
                                           CloudCompileResult& out) const;

    AppConfig cfg_;
    std::filesystem::path workspace_root_;
    HttpClient http_;
};

}  // namespace dustcode
