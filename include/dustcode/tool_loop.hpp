#pragma once

#include "dustcode/dust_api.hpp"
#include "dustcode/local_tools.hpp"
#include "dustcode/mcp_bridge.hpp"

#include <atomic>
#include <functional>
#include <memory>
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

struct TurnCallbacks {
    std::function<void(std::string_view token)> on_token;
    std::function<void(std::string_view thought)> on_thought;
    std::function<void(const std::string& status)> on_status;
    std::function<void(const std::string& tool_name, const ToolExecutionResult& result)> on_local_tool_done;
    std::function<bool(const std::string& action_name, const std::string& action_id)> on_approve_server_action;
};

struct TurnResult {
    bool ok = false;
    bool cancelled = false;
    std::string final_text;
    std::string conversation_id;
    std::string error;
    int local_tool_calls_executed = 0;
};

class AgentSession {
public:
    AgentSession(DustApiClient& api, LocalToolExecutor& tools);
    ~AgentSession();

    // Initialize local bridge: attempts native Dust Client-Side MCP first (for OAuth tokens);
    // automatically falls back to structured autonomous tool-loop mode for Workspace API keys.
    void start_bridge(std::string* mode_note_out = nullptr);
    void stop_bridge();

    bool is_native_mcp_active() const noexcept;
    std::string mcp_server_id() const;

    void set_agent(std::string agent_sid, std::string agent_name);
    std::string agent_sid() const { return agent_sid_; }
    std::string agent_name() const { return agent_name_; }

    void set_conversation_id(std::string cid);
    std::string conversation_id() const { return conversation_id_; }
    void reset_conversation();

    // Send a user turn and run the full streaming + tool execution loop until complete.
    TurnResult send_turn(const std::string& user_message,
                         const TurnCallbacks& cb,
                         std::atomic<bool>* cancel_flag = nullptr);

private:
    DustApiClient& api_;
    LocalToolExecutor& tools_;
    std::unique_ptr<McpBridge> mcp_bridge_;

    std::string agent_sid_;
    std::string agent_name_;
    std::string conversation_id_;
    std::string last_event_id_;
    bool fallback_preamble_sent_ = false;
};

}  // namespace dustcode
