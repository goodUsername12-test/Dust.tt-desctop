#pragma once

#include "dustcode/json.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dustcode {

struct CodeDiagnostic {
    std::string file;
    int line = 0;
    int column = 0;
    std::string code;               // e.g. C2065, CS0103, LNK2019, TS2345, E0425, ASAN
    std::string severity = "error"; // "error" | "fatal" | "warning" | "test_failure"
    std::string category = "compile"; // "compile" | "linker" | "test" | "sanitizer" | "syntax" | "xaml" | "cmake" | "runtime"
    std::string symbol;             // Extracted identifier/symbol if detected
    std::string message;
    std::string likely_cause;
    std::string suggested_fix;
    std::string verification_hint;

    Json to_json() const;
};

struct FailureClassification {
    std::string layer = "none"; // none | code_error | test_failure | missing_compiler | missing_dependency | permission_error | sandbox_blocked | network_error | auth_error | environment_error
    std::string summary;
    std::string recommended_action;
    bool missing_local_compiler = false;
    bool suggest_github_cloud_compile = false;

    Json to_json() const;
};

struct DiagnosticsReport {
    std::vector<CodeDiagnostic> diagnostics;
    int error_count = 0;
    int warning_count = 0;
    int test_failure_count = 0;
    FailureClassification failure;
    std::string error_signature; // Canonical fingerprint of active errors for loop protection
    std::string compact_summary;

    Json to_json() const;
    std::string format_for_agent(size_t max_items = 20) const;
};

struct RepoSymbolEntry {
    std::string file;
    int line = 0;
    std::string kind; // class | struct | func | interface | view | target
    std::string name;

    Json to_json() const;
};

struct ToolchainAvailability {
    std::string name;
    bool available = false;
    std::string resolved_path;

    Json to_json() const;
};

struct RepoProfile {
    std::string workspace_root;
    std::string primary_language;
    std::string primary_build_system; // cmake | makefile | dotnet | cargo | go | node | python | gradle | unknown
    int total_source_files = 0;
    std::vector<std::pair<std::string, int>> language_counts;
    std::vector<std::string> build_systems;
    std::vector<ToolchainAvailability> toolchains;
    bool required_compiler_available = false;
    std::string missing_compiler_name;
    bool github_cloud_compile_recommended = false;
    std::string recommended_build_cmd;
    std::string recommended_focused_test_cmd;
    std::string recommended_full_test_cmd;
    std::string recommended_static_check_cmd;
    std::string git_remote_owner_repo; // e.g. "owner/repo" parsed from .git/config
    std::string git_branch;            // parsed from .git/HEAD
    std::vector<std::string> github_workflows;
    std::vector<std::string> instruction_files;
    std::vector<std::string> key_files;
    std::vector<std::string> test_files;
    std::vector<RepoSymbolEntry> symbols;

    Json to_json() const;
    std::string format_summary() const;
};

struct ModelRouteDecision {
    std::string tier = "coding";       // fast | coding | deep_reasoning
    std::string recommended_effort;    // low | medium | high | max_auto
    std::string reason;

    Json to_json() const;
};

struct TaskCheckpoint {
    std::string timestamp;
    std::string objective;
    std::string phase = "idle";
    std::string pause_reason;
    std::vector<std::string> modified_files;
    std::string last_build_status;
    std::string last_test_summary;
    std::string last_error_signature;
    std::string last_diagnostics_summary;
    std::string next_step;

    Json to_json() const;
    static std::optional<TaskCheckpoint> from_json(const Json& j);
};

class LoopTracker {
public:
    struct LoopStatus {
        bool repeated_failure = false;
        int consecutive_count = 0;
        std::string signature;
        std::string warning;
    };

    LoopStatus record_outcome(bool succeeded, const std::string& error_signature, int error_count);
    void reset();
    int consecutive_same_error() const noexcept { return consecutive_count_; }
    const std::string& last_signature() const noexcept { return last_sig_; }

private:
    std::string last_sig_;
    int last_err_count_ = 0;
    int consecutive_count_ = 0;
};

// Parse compiler, linker, test runner, XAML, CMake, and sanitizer output into structured diagnostics.
DiagnosticsReport parse_build_and_test_diagnostics(std::string_view raw_output,
                                                   int exit_code,
                                                   const std::filesystem::path& workspace_root = {});

// Classify the failure layer (code error, missing compiler, sandbox block, network, auth, etc.).
FailureClassification classify_failure(std::string_view raw_output,
                                       int exit_code,
                                       const DiagnosticsReport& partial_diag);

// Fast local repository intelligence: languages, build systems, local compilers, GitHub repo/workflows, symbols.
RepoProfile analyze_repository(const std::filesystem::path& workspace_root,
                               size_t max_files = 4000,
                               size_t max_symbols = 120);

// Fast PATH check for a developer tool (no subprocess spawning).
std::string find_executable_on_path(std::string_view exe_name);

// Parse owner/repo from a git remote URL (https or ssh).
std::string parse_github_owner_repo_from_url(std::string_view url);

// Intelligently compact large build/command output while keeping diagnostics and error lines intact.
std::string compact_tool_output(std::string_view raw,
                                const DiagnosticsReport* diag = nullptr,
                                size_t max_chars = 16000);

// Recommend fast/coding/deep reasoning effort tier for a user prompt.
ModelRouteDecision recommend_model_route(std::string_view prompt,
                                         const RepoProfile* repo = nullptr);

// Save/load real-limit task checkpoint under <workspace>/.dustcode/task_checkpoint.json.
bool save_task_checkpoint(const std::filesystem::path& workspace_root,
                          const TaskCheckpoint& cp,
                          std::string* error_out = nullptr);
std::optional<TaskCheckpoint> load_task_checkpoint(const std::filesystem::path& workspace_root);

}  // namespace dustcode
