#pragma once

#include "dustcode/config.hpp"
#include "dustcode/json.hpp"
#include "dustcode/coding_engine.hpp"
#include "dustcode/github_cloud_compile.hpp"
#include "dustcode/os_sandbox.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace dustcode {

struct ToolApprovalRequest {
    std::string tool_name;
    std::string summary;
    std::string preview_diff_or_cmd;
    bool is_mutating = false;
    bool requires_explicit_confirm = false;  // True for Critical commands or protected .git/hooks/.git/config writes
    std::string risk_level = "safe";         // safe | elevated | network | critical
};

enum class ApprovalDecision {
    AllowOnce,
    AllowAlwaysForTool,
    Deny
};

struct ToolExecutionResult {
    bool ok = false;
    bool denied = false;
    std::string output;
    std::string diff_preview;
    std::string edited_path;
    std::string previous_content;
    bool had_previous_file = false;
};

struct TodoItem {
    std::string id;
    std::string content;
    std::string status = "pending";  // "pending" | "in_progress" | "completed"
};

struct ProjectInstructionFile {
    std::string name;
    std::string path;
    std::string content;
};

struct AuditLogEntry {
    std::string timestamp;
    std::string tool_name;
    std::string summary;
    std::string sandbox_policy;
    std::string sandbox_backend;
    std::string risk_level;
    std::string decision;   // auto | approved | denied | blocked | error
    bool ok = false;
    int64_t duration_ms = 0;

    Json to_json() const;
};

struct FileUndoSnapshot {
    uint64_t transaction_id = 0;
    std::string transaction_label;
    std::string path;
    std::string previous_content;
    bool had_previous_file = false;
    std::string timestamp;
    std::string source_tool;
};

struct VerificationSummary {
    bool code_changed = false;
    bool build_ok = false;
    std::string build_status = "not_run";
    std::string focused_tests_status = "not_run";
    std::string full_tests_status = "not_run";
    std::string static_check_status = "not_run";
    std::string cloud_build_status = "not_run";
    std::string phase = "idle";
    std::string loop_warning;
    DiagnosticsReport diagnostics;

    Json to_json() const;
};

class LocalToolExecutor {
public:
    using ApprovalCallback = std::function<ApprovalDecision(const ToolApprovalRequest&)>;
    using TodoCallback = std::function<void(const std::vector<TodoItem>&)>;
    using DiagnosticsCallback = std::function<void(const VerificationSummary&)>;

    explicit LocalToolExecutor(std::filesystem::path workspace_root,
                               ApprovalMode approval_mode = ApprovalMode::Suggest,
                               bool allow_outside_workspace = false,
                               int default_timeout_sec = 0,
                               FilesystemScope scope = FilesystemScope::ProjectOnly,
                               std::vector<std::string> allowed_folders = {},
                               SandboxPolicy sandbox_policy = SandboxPolicy::WorkspaceWrite);
    ~LocalToolExecutor();

    void set_approval_callback(ApprovalCallback cb);
    void set_todo_callback(TodoCallback cb);
    void set_diagnostics_callback(DiagnosticsCallback cb);
    void set_cloud_compile_config(AppConfig cfg);
    AppConfig cloud_compile_config() const;

    void set_approval_mode(ApprovalMode mode);
    ApprovalMode approval_mode() const;

    void set_allow_outside_workspace(bool allow);
    bool allow_outside_workspace() const;

    void set_filesystem_scope(FilesystemScope scope);
    FilesystemScope filesystem_scope() const;

    void set_sandbox_policy(SandboxPolicy policy);
    SandboxPolicy sandbox_policy() const;

    void set_allowed_folders(std::vector<std::string> folders);
    std::vector<std::string> allowed_folders() const;

    void set_custom_instructions(std::string instructions);
    std::string custom_instructions() const;
    void set_auto_load_project_instructions(bool enabled);
    bool auto_load_project_instructions() const;

    void set_redact_secrets(bool enabled);
    bool redact_secrets_enabled() const;

    void set_protect_git_internals(bool enabled);
    bool protect_git_internals_enabled() const;

    void set_github_automation(GitHubAutomationConfig cfg);
    GitHubAutomationConfig github_automation() const;

    void set_audit_log_path(std::filesystem::path path);
    std::vector<AuditLogEntry> audit_log(size_t max_entries = 200) const;
    void clear_audit_log();

    void set_workspace_root(std::filesystem::path root);
    std::filesystem::path workspace_root() const;

    std::vector<TodoItem> todos() const;
    void clear_todos();

    std::vector<FileUndoSnapshot> file_undo_history() const;
    bool revert_last_edit_for_path(const std::string& raw_path, std::string& message_out);
    uint64_t begin_edit_transaction(std::string label = "turn");
    bool rollback_last_edit_transaction(std::string& message_out, std::vector<std::string>* reverted_paths_out = nullptr);
    std::vector<std::string> current_transaction_modified_files() const;
    VerificationSummary latest_verification() const;
    void set_coding_phase(const std::string& phase);

    std::vector<BackgroundJobStatus> list_background_jobs() const;
    bool stop_background_job(const std::string& job_id, std::string& error_out);

    std::string describe_access_scope() const;
    std::string describe_sandbox_status() const;
    static std::vector<std::string> enumerate_system_drives();
    static bool is_protected_git_path(const std::filesystem::path& path);
    std::vector<ProjectInstructionFile> discover_project_instruction_files() const;
    std::string build_combined_instructions() const;

    Json list_project_tree(size_t max_entries = 600) const;

    // Execute a named local tool with JSON arguments. Thread-safe.
    ToolExecutionResult execute(const std::string& tool_name,
                                const Json& args,
                                std::atomic<bool>* cancel_flag = nullptr);

    // MCP `tools/list` definitions (exact JSON Schema matching Dust Client-Side MCP).
    static Json mcp_tool_definitions();
    static Json mcp_tool_definitions_for_workspace(const std::string& workspace_root_str,
                                                   FilesystemScope scope = FilesystemScope::ProjectOnly,
                                                   SandboxPolicy sandbox = SandboxPolicy::WorkspaceWrite);
    Json mcp_tool_definitions_for_session() const;
    std::string build_mcp_server_instructions() const;

    // Live factual local workspace snapshot (directory listing + project instructions + referenced local files).
    std::string build_live_workspace_context(const std::string& user_message = "") const;

    // Hybrid / fallback local-PC bridge prompt.
    std::string build_fallback_tool_prompt(bool hybrid_with_mcp = false) const;

    // Pure helpers (exposed for unit tests)
    static bool glob_match(std::string_view pattern, std::string_view text);
    static std::string sha256_hex(std::string_view data);
    bool resolve_safe_path(std::string_view raw_path,
                           std::filesystem::path& out_path,
                           std::string& error_out) const;

private:
    bool check_approval(const ToolApprovalRequest& req);
    void record_audit(const AuditLogEntry& entry);
    void push_undo_snapshot(const std::filesystem::path& target,
                            const std::string& previous_content,
                            bool had_previous_file,
                            const std::string& source_tool);
    SandboxCommandSpec make_sandbox_spec(std::string command,
                                         std::filesystem::path cwd,
                                         std::string shell,
                                         int timeout_sec,
                                         bool preserve_github_env = false) const;

    ToolExecutionResult tool_read_file(const Json& args);
    ToolExecutionResult tool_read_multiple_files(const Json& args);
    ToolExecutionResult tool_write_file(const Json& args);
    ToolExecutionResult tool_edit_file(const Json& args);
    ToolExecutionResult tool_apply_patch(const Json& args);
    ToolExecutionResult tool_move_file(const Json& args);
    ToolExecutionResult tool_delete_file(const Json& args);
    ToolExecutionResult tool_revert_file(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_get_file_info(const Json& args);
    ToolExecutionResult tool_list_dir(const Json& args);
    ToolExecutionResult tool_list_drives(const Json& args);
    ToolExecutionResult tool_glob_files(const Json& args);
    ToolExecutionResult tool_grep_search(const Json& args);
    ToolExecutionResult tool_find_symbol(const Json& args);
    ToolExecutionResult tool_run_command(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_start_background_command(const Json& args);
    ToolExecutionResult tool_get_background_output(const Json& args);
    ToolExecutionResult tool_stop_background_command(const Json& args);
    ToolExecutionResult tool_git_status(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_git_diff(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_git_log(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_git_branch(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_git_commit(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_github_cli(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_get_system_info(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_todo_write(const Json& args);
    ToolExecutionResult tool_todo_read(const Json& args);
    ToolExecutionResult tool_get_project_info(const Json& args);
    ToolExecutionResult tool_analyze_project(const Json& args);
    ToolExecutionResult tool_verify_project(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_parse_errors(const Json& args);
    ToolExecutionResult tool_github_cloud_compile(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_rollback_edits(const Json& args);

    std::filesystem::path workspace_root_;
    mutable std::mutex mutex_;
    ApprovalMode approval_mode_;
    FilesystemScope filesystem_scope_;
    SandboxPolicy sandbox_policy_;
    bool allow_outside_workspace_;
    std::vector<std::filesystem::path> allowed_folders_;
    std::string custom_instructions_;
    bool auto_load_project_instructions_ = true;
    bool redact_secrets_ = true;
    bool protect_git_internals_ = true;
    GitHubAutomationConfig github_automation_;
    int default_timeout_sec_;
    ApprovalCallback approval_cb_;
    TodoCallback todo_cb_;
    DiagnosticsCallback diagnostics_cb_;
    AppConfig cloud_compile_cfg_;
    std::set<std::string> session_always_allowed_;
    std::vector<TodoItem> todos_;
    std::vector<FileUndoSnapshot> undo_history_;
    uint64_t active_tx_id_ = 1;
    std::string active_tx_label_ = "session";
    VerificationSummary latest_verification_;
    LoopTracker loop_tracker_;
    std::vector<AuditLogEntry> audit_entries_;
    std::filesystem::path audit_log_path_;
    mutable std::unique_ptr<BackgroundProcessManager> bg_manager_;

    void publish_verification(const VerificationSummary& v);

    static constexpr size_t kMaxReadFileBytes = 2u * 1024u * 1024u;
    static constexpr size_t kMaxOutputChars = 64u * 1024u;
    static constexpr size_t kMaxCommandOutputBytes = 256u * 1024u;
};

}  // namespace dustcode
