#pragma once

#include "dustcode/dust_api.hpp"
#include "dustcode/local_tools.hpp"
#include "dustcode/mcp_bridge.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace dustcode {

struct ParsedToolCall {
    std::string name;
    Json arguments;
};

// Extract all valid `<dustcode_tool>{...}</dustcode_tool>` blocks from assistant text.
std::vector<ParsedToolCall> extract_fallback_tool_calls(const std::string& text);

// Strip `<dustcode_tool>...</dustcode_tool>` blocks from text for clean display.
std::string strip_fallback_tool_tags(const std::string& text);

struct ServerActionApprovalInfo {
    std::string conversation_id;
    std::string message_id;
    std::string action_id;
    std::string tool_name;
    std::string server_name;
    std::string stake;
    std::string inputs_json;
};

struct UserQuestionAnswer {
    bool answered = false;
    std::vector<int> selected_options;
    std::string custom_response;
};

struct TurnCallbacks {
    std::function<void(std::string_view token)> on_token;
    std::function<void(std::string_view thought)> on_thought;
    std::function<void(const std::string& status)> on_status;
    std::function<void(const std::string& tool_name, const ToolExecutionResult& result)> on_local_tool_done;
    std::function<bool(const std::string& action_name, const std::string& action_id)> on_approve_server_action;
    // Extended callbacks for Desktop UI (all optional)
    std::function<std::string(const ServerActionApprovalInfo& info)> on_approve_server_action_ex;  // returns "approved", "always_approved", or "rejected"
    std::function<UserQuestionAnswer(const std::string& message_id, const std::string& action_id, const UserQuestionPayload& q)> on_user_question;
    std::function<void(const PersonalAuthErrorInfo& auth_info, const std::string& message_id)> on_personal_auth_required;
    std::function<void(const std::string& title)> on_conversation_title;
    std::function<void(const std::string& phase, const std::string& tool_name, const std::string& server_name, const std::string& detail)> on_server_tool_event;
};

struct TurnResult {
    bool ok = false;
    bool cancelled = false;
    std::string final_text;
    std::string conversation_id;
    std::string agent_message_id;
    std::string error;
    int local_tool_calls_executed = 0;
};

class AgentSession {
public:
    AgentSession(DustApiClient& api, LocalToolExecutor& tools);
    ~AgentSession();

    // Initialize local bridge: attempts native Dust Client-Side MCP first (for OAuth tokens);
    // automatically falls back to structured autonomous tool-loop mode for Workspace API keys.
    void start_bridge(std::string* mode_note_out = nullptr,
                      McpBridge::LogCallback log_cb = nullptr,
                      McpBridge::ToolActivityCallback tool_cb = nullptr,
                      McpBridge::StatusCallback status_cb = nullptr);
    void stop_bridge();

    bool is_native_mcp_active() const noexcept;
    std::string mcp_server_id() const;
    McpDiagnostics mcp_diagnostics() const;

    void set_agent(std::string agent_sid, std::string agent_name);
    std::string agent_sid() const { return agent_sid_; }
    std::string agent_name() const { return agent_name_; }

    void set_model_selection(std::optional<ModelSelection> sel);
    std::optional<ModelSelection> model_selection() const { return model_selection_; }

    void set_space_id(std::string space_id);
    std::string space_id() const { return space_id_; }

    void set_conversation_id(std::string cid, const std::vector<std::string>& completed_msg_ids = {});
    std::string conversation_id() const { return conversation_id_; }
    void reset_conversation();

    // Send a user turn and run the full streaming + tool execution loop until complete.
    TurnResult send_turn(const std::string& user_message,
                         const TurnCallbacks& cb,
                         std::atomic<bool>* cancel_flag = nullptr,
                         const std::vector<UploadedFileInfo>& attachments = {});

private:
    DustApiClient& api_;
    LocalToolExecutor& tools_;
    std::unique_ptr<McpBridge> mcp_bridge_;

    std::string agent_sid_;
    std::string agent_name_;
    std::optional<ModelSelection> model_selection_;
    std::string space_id_;
    std::string conversation_id_;
    std::string last_event_id_;
    std::set<std::string> completed_message_ids_;
    bool fallback_preamble_sent_ = false;
    std::string last_preamble_signature_;
};

}  // namespace dustcode
