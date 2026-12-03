#pragma once

#include "dustcode/config.hpp"
#include "dustcode/json.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

namespace dustcode {

struct ToolApprovalRequest {
    std::string tool_name;
    std::string summary;
    std::string preview_diff_or_cmd;
    bool is_mutating = false;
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

class LocalToolExecutor {
public:
    using ApprovalCallback = std::function<ApprovalDecision(const ToolApprovalRequest&)>;

    explicit LocalToolExecutor(std::filesystem::path workspace_root,
                               ApprovalMode approval_mode = ApprovalMode::Suggest,
                               bool allow_outside_workspace = false,
                               int default_timeout_sec = 60);

    void set_approval_callback(ApprovalCallback cb);
    void set_approval_mode(ApprovalMode mode);
    ApprovalMode approval_mode() const;
    void set_allow_outside_workspace(bool allow);
    bool allow_outside_workspace() const;
    void set_workspace_root(std::filesystem::path root);
    std::filesystem::path workspace_root() const;
    Json list_project_tree(size_t max_entries = 600) const;

    // Execute a named local tool with JSON arguments. Thread-safe.
    ToolExecutionResult execute(const std::string& tool_name,
                                const Json& args,
                                std::atomic<bool>* cancel_flag = nullptr);

    // MCP `tools/list` definitions (exact JSON Schema for Dust Client-Side MCP).
    static Json mcp_tool_definitions();
    static Json mcp_tool_definitions_for_workspace(const std::string& workspace_root_str);

    // Concise protocol prompt for API-key fallback autonomous tool loop.
    std::string build_fallback_tool_prompt() const;

    // Pure helpers (exposed for unit tests)
    static bool glob_match(std::string_view pattern, std::string_view text);
    bool resolve_safe_path(std::string_view raw_path,
                           std::filesystem::path& out_path,
                           std::string& error_out) const;

private:
    bool check_approval(const ToolApprovalRequest& req);

    ToolExecutionResult tool_read_file(const Json& args);
    ToolExecutionResult tool_write_file(const Json& args);
    ToolExecutionResult tool_edit_file(const Json& args);
    ToolExecutionResult tool_delete_file(const Json& args);
    ToolExecutionResult tool_list_dir(const Json& args);
    ToolExecutionResult tool_glob_files(const Json& args);
    ToolExecutionResult tool_grep_search(const Json& args);
    ToolExecutionResult tool_run_command(const Json& args, std::atomic<bool>* cancel_flag);
    ToolExecutionResult tool_get_project_info(const Json& args);

    std::filesystem::path workspace_root_;
    mutable std::mutex mutex_;
    ApprovalMode approval_mode_;
    bool allow_outside_workspace_;
    int default_timeout_sec_;
    ApprovalCallback approval_cb_;
    std::set<std::string> session_always_allowed_;

    static constexpr size_t kMaxReadFileBytes = 2u * 1024u * 1024u;
    static constexpr size_t kMaxOutputChars = 64u * 1024u;
    static constexpr size_t kMaxCommandOutputBytes = 256u * 1024u;
};

}  // namespace dustcode
