#pragma once

#include "dustcode/config.hpp"
#include "dustcode/http_client.hpp"
#include "dustcode/json.hpp"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace dustcode {

struct AgentInfo {
    std::string sid;
    std::string name;
    std::string description;
    std::string status;
    std::string scope;
    std::string provider_id;
    std::string model_id;
};

struct ConversationRef {
    std::string conversation_id;
    std::string user_message_id;
    std::string agent_message_id;
};

struct DustStreamEvent {
    std::string event_id;
    std::string type;
    std::string classification;  // For generation_tokens: "tokens", "chain_of_thought", etc.
    std::string text;
    std::string message_id;
    std::string action_id;
    std::string action_name;
    std::string error_code;
    std::string error_message;
    Json raw_data;
};

struct McpRegistration {
    std::string server_id;
    std::string expires_at;
    int http_status = 0;
    std::string error;
    bool ok() const noexcept { return error.empty() && !server_id.empty(); }
};

struct DustApiResult {
    bool ok = false;
    int status_code = 0;
    std::string error;
    Json data;
};

class DustApiClient {
public:
    explicit DustApiClient(AppConfig config);

    void update_config(const AppConfig& config) { config_ = config; }
    const AppConfig& config() const noexcept { return config_; }

    // Agents
    DustApiResult list_agents(std::vector<AgentInfo>& out_agents, const std::string& view = "all") const;

    // Conversations & Messages
    DustApiResult create_conversation(const std::string& content,
                                      const std::string& agent_sid,
                                      const std::vector<std::string>& client_mcp_server_ids,
                                      ConversationRef& out_ref,
                                      const std::string& title = "") const;

    DustApiResult post_message(const std::string& conversation_id,
                               const std::string& content,
                               const std::string& agent_sid,
                               const std::vector<std::string>& client_mcp_server_ids,
                               ConversationRef& out_ref) const;

    // Stream SSE events for a conversation (returns when on_event returns false, stream finishes, or cancelled).
    // Automatically reconnects with lastEventId if server emits `data: done` while callback wants more events.
    DustApiResult stream_conversation_events(const std::string& conversation_id,
                                             std::string& last_event_id,
                                             const std::function<bool(const DustStreamEvent&)>& on_event,
                                             std::atomic<bool>* cancel_flag = nullptr,
                                             int max_reconnects = 8) const;

    // Approve/reject a pending server-side or client-side action in a conversation
    DustApiResult validate_action(const std::string& conversation_id,
                                  const std::string& message_id,
                                  const std::string& action_id,
                                  bool approved) const;

    // Cancel running agent message generation
    DustApiResult cancel_messages(const std::string& conversation_id,
                                  const std::vector<std::string>& message_ids) const;

    // Native Client-Side MCP endpoints (OAuth Personal Access Token)
    McpRegistration mcp_register(const std::string& server_name) const;
    DustApiResult mcp_heartbeat(const std::string& server_id) const;
    DustApiResult mcp_deregister(const std::string& server_id) const;
    DustApiResult mcp_submit_result(const std::string& server_id, const Json& rpc_result) const;
    DustApiResult mcp_stream_requests(const std::string& server_id,
                                      std::string& last_event_id,
                                      const std::function<bool(const std::string& event_id, const Json& payload)>& on_request,
                                      std::atomic<bool>* cancel_flag = nullptr) const;

private:
    HttpRequest make_request(const std::string& method, const std::string& path,
                             const std::string& body = "") const;
    Json build_context(const std::vector<std::string>& client_mcp_server_ids) const;
    std::string extract_api_error(const HttpResponse& resp) const;

    AppConfig config_;
    HttpClient http_;
};

}  // namespace dustcode
