#pragma once

#include "dustcode/config.hpp"
#include "dustcode/http_client.hpp"
#include "dustcode/json.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace dustcode {

struct ModelSelection {
    std::string provider_id;
    std::string model_id;
    std::string reasoning_effort;

    bool is_set() const noexcept { return !provider_id.empty() && !model_id.empty(); }
    Json to_json() const;
};

struct WorkspaceInfo {
    std::string sid;
    std::string name;
    std::string role;
};

struct UserProfile {
    std::string sid;
    std::string username;
    std::string email;
    std::string first_name;
    std::string last_name;
    std::string full_name;
    std::string image;
    std::string selected_workspace;
    std::vector<WorkspaceInfo> workspaces;
};

struct AgentInfo {
    std::string sid;
    std::string name;
    std::string description;
    std::string status;
    std::string scope;
    std::string provider_id;
    std::string model_id;
    std::string picture_url;
    bool user_favorite = false;
};

struct ConversationSummary {
    std::string sid;
    std::string title;
    std::string visibility;
    std::string space_id;
    int64_t created = 0;
    int64_t updated = 0;
};

struct GeneratedFileRef {
    std::string file_id;
    std::string file_path;
    std::string title;
    std::string content_type;
};

struct ConversationMessageRecord {
    std::string sid;
    std::string parent_message_id;
    std::string type;
    std::string author_name;
    std::string agent_sid;
    std::string content;
    std::string chain_of_thought;
    std::string status;
    int64_t created = 0;
    std::vector<std::string> tool_summaries;
    std::vector<GeneratedFileRef> generated_files;
};

struct ConsumptionToolItem {
    std::string label;
    std::string internal_mcp_server_name;
    std::string tool_name;
    int64_t call_count = 0;
    double attributed_credits = 0.0;
    double direct_credits = 0.0;
    bool pending = false;
};

struct ConsumptionModelItem {
    std::string provider_id;
    std::string model_id;
    std::string display_name;
    double attributed_credits = 0.0;
};

struct ConsumptionAgentItem {
    std::string agent_id;
    std::string name;
    double billed_credits = 0.0;
    double agent_work_credits = 0.0;
};

struct ConversationConsumption {
    double billed_credits = 0.0;
    bool has_details = false;
    double agent_work_credits = 0.0;
    std::vector<ConsumptionToolItem> tools;
    std::vector<ConsumptionModelItem> models;
    std::vector<ConsumptionAgentItem> agents;
    Json to_json() const;
};

struct SpaceInfo {
    std::string sid;
    std::string name;
    std::string kind;  // "system", "global", "regular", "project", "public"
    bool is_restricted = false;
};

struct PodFileEntry {
    std::string file_name;
    std::string path;
    std::string content_type;
    std::string file_id;
    int64_t size_bytes = 0;
    bool is_directory = false;
};

struct PodMetadata {
    std::string description;
    bool archived = false;
};

struct McpToolBrief {
    std::string name;
    std::string description;
    bool read_only = false;
};

struct McpServerViewInfo {
    std::string sid;
    std::string space_id;
    std::string name;
    std::string description;
    std::string server_type;
    std::string server_name;
    std::string icon;
    std::string auth_provider;
    std::vector<McpToolBrief> tools;
};

struct SkillInfo {
    std::string sid;
    std::string name;
    std::string description;
    std::string status;
    std::string availability;
};

struct UploadedFileInfo {
    std::string sid;
    std::string filename;
    std::string content_type;
    std::string upload_url;
    int64_t size = 0;
};

struct UserQuestionOption {
    std::string label;
    std::string description;
};

struct UserQuestionPayload {
    std::string question;
    std::string context;
    bool multi_select = false;
    std::vector<UserQuestionOption> options;
};

struct PersonalAuthErrorInfo {
    std::string mcp_server_id;
    std::string mcp_server_display_name;
    std::string provider;
    std::string scope;
    std::string tool_name;
    std::string message;
};

struct ConversationRef {
    std::string conversation_id;
    std::string user_message_id;
    std::string agent_message_id;
};

struct DustStreamEvent {
    std::string event_id;
    std::string type;
    std::string classification;
    std::string text;
    std::string message_id;
    std::string action_id;
    std::string action_name;
    std::string action_server_name;
    std::string action_server_id;
    std::string action_stake;
    std::string action_display_label;
    std::string action_inputs_json;
    std::string action_output_summary;
    std::string conversation_title;
    std::string error_code;
    std::string error_message;
    std::optional<UserQuestionPayload> question;
    std::optional<PersonalAuthErrorInfo> personal_auth;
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
    bool ended_with_done = false;
    std::string error;
    Json data;
};

class DustApiClient {
public:
    using TokenRefreshCallback = std::function<void(const AppConfig& updated_config)>;

    explicit DustApiClient(AppConfig config);

    void update_config(const AppConfig& config);
    AppConfig config() const;
    void set_token_refresh_callback(TokenRefreshCallback cb);

    bool ensure_fresh_token(std::string* error_out = nullptr) const;
    bool force_refresh_token(std::string* error_out = nullptr) const;

    // User & Workspaces
    DustApiResult get_me(UserProfile& out_user) const;

    // Agents
    DustApiResult list_agents(std::vector<AgentInfo>& out_agents, const std::string& view = "list") const;

    // Conversations & Messages
    DustApiResult list_conversations(std::vector<ConversationSummary>& out_convs) const;
    DustApiResult get_conversation(const std::string& conversation_id,
                                   std::string& out_title,
                                   std::vector<ConversationMessageRecord>& out_messages) const;
    DustApiResult update_conversation_title(const std::string& conversation_id,
                                            const std::string& title) const;

    DustApiResult create_conversation(const std::string& content,
                                      const std::string& agent_sid,
                                      const std::vector<std::string>& client_mcp_server_ids,
                                      ConversationRef& out_ref,
                                      const std::string& title = "",
                                      const std::optional<ModelSelection>& model_selection = std::nullopt,
                                      const std::string& space_id = "",
                                      const std::vector<UploadedFileInfo>& attachments = {}) const;

    DustApiResult post_content_fragment(const std::string& conversation_id,
                                        const UploadedFileInfo& attachment) const;

    DustApiResult post_message(const std::string& conversation_id,
                               const std::string& content,
                               const std::string& agent_sid,
                               const std::vector<std::string>& client_mcp_server_ids,
                               ConversationRef& out_ref,
                               const std::optional<ModelSelection>& model_selection = std::nullopt) const;

    // Resolve the created agent message ID for a given user message ID (matching @dust-tt/client waitForAgentMessage)
    DustApiResult resolve_agent_message_id(const std::string& conversation_id,
                                           const std::string& parent_user_message_id,
                                           std::string& out_agent_message_id,
                                           std::atomic<bool>* cancel_flag = nullptr) const;

    // Stream SSE events for a specific agent message (REAL Dust.tt token/tool/approval stream!)
    DustApiResult stream_agent_message_events(const std::string& conversation_id,
                                              const std::string& agent_message_id,
                                              std::string& last_event_id,
                                              const std::function<bool(const DustStreamEvent&)>& on_event,
                                              std::atomic<bool>* cancel_flag = nullptr,
                                              int max_reconnects = 10) const;

    // Stream conversation-level SSE events
    DustApiResult stream_conversation_events(const std::string& conversation_id,
                                             std::string& last_event_id,
                                             const std::function<bool(const DustStreamEvent&)>& on_event,
                                             std::atomic<bool>* cancel_flag = nullptr,
                                             int max_reconnects = 8) const;

    DustApiResult validate_action(const std::string& conversation_id,
                                  const std::string& message_id,
                                  const std::string& action_id,
                                  bool approved) const;
    DustApiResult validate_action_decision(const std::string& conversation_id,
                                           const std::string& message_id,
                                           const std::string& action_id,
                                           const std::string& decision) const;

    DustApiResult answer_user_question(const std::string& conversation_id,
                                       const std::string& message_id,
                                       const std::string& action_id,
                                       const std::vector<int>& selected_options,
                                       const std::string& custom_response = "") const;

    DustApiResult retry_message(const std::string& conversation_id,
                                const std::string& message_id,
                                bool blocked_only = false) const;

    DustApiResult cancel_messages(const std::string& conversation_id,
                                  const std::vector<std::string>& message_ids) const;

    // Conversation Consumption (Exact Dust.tt browser credits), Feedback, Edit, Sharing, Generated Files
    DustApiResult get_conversation_consumption(const std::string& conversation_id,
                                               ConversationConsumption& out_consumption) const;
    DustApiResult get_workspace_credits_and_analytics(int days, Json& out_summary) const;
    DustApiResult submit_message_feedback(const std::string& conversation_id,
                                          const std::string& message_id,
                                          const std::string& thumb_direction,
                                          const std::string& feedback_content = "") const;
    DustApiResult delete_message_feedback(const std::string& conversation_id,
                                          const std::string& message_id) const;
    DustApiResult get_conversation_feedbacks(const std::string& conversation_id,
                                             Json& out_feedbacks) const;
    DustApiResult edit_message(const std::string& conversation_id,
                               const std::string& message_id,
                               const std::string& content,
                               const std::string& agent_sid,
                               Json& out_response) const;
    DustApiResult get_conversation_sharing(const std::string& conversation_id,
                                           Json& out_sharing) const;
    DustApiResult update_conversation_sharing(const std::string& conversation_id,
                                              const Json& changes_array) const;
    DustApiResult download_conversation_file(const std::string& conversation_id,
                                             const std::string& rel_path,
                                             std::string& out_content) const;
    DustApiResult search_workspace_nodes(const std::string& query,
                                         const std::vector<std::string>& space_ids,
                                         Json& out_results) const;
    DustApiResult get_mention_suggestions(const std::string& query,
                                          const std::string& conversation_id,
                                          Json& out_suggestions) const;
    DustApiResult list_triggers(Json& out_triggers) const;

    // Spaces / Pods, Workspace Tools (MCP Server Views), Skills, Files
    DustApiResult list_spaces(std::vector<SpaceInfo>& out_spaces, bool include_projects = true) const;
    DustApiResult get_space_metadata(const std::string& space_id, PodMetadata& out_meta) const;
    DustApiResult list_space_conversations(const std::string& space_id,
                                           std::vector<ConversationSummary>& out_convs,
                                           int limit = 50) const;
    DustApiResult list_space_project_files(const std::string& space_id,
                                           std::vector<PodFileEntry>& out_files) const;
    DustApiResult list_mcp_server_views(const std::string& space_id,
                                        std::vector<McpServerViewInfo>& out_views,
                                        bool include_auto = true) const;
    DustApiResult list_skills(std::vector<SkillInfo>& out_skills) const;
    DustApiResult list_pod_files(const std::string& pod_id, std::vector<std::string>& out_files) const;
    DustApiResult upload_pod_file(const std::string& pod_id,
                                  const std::filesystem::path& local_file,
                                  const std::string& pod_relative_path,
                                  std::string* out_file_id = nullptr) const;
    DustApiResult download_file(const std::string& file_id, std::string& out_content) const;
    DustApiResult upload_file(const std::filesystem::path& file_path,
                              const std::string& content_type,
                              UploadedFileInfo& out_info,
                              const std::string& conversation_id = "") const;

    // Native Client-Side MCP endpoints (OAuth User Access Token)
    McpRegistration mcp_register(const std::string& server_name) const;
    DustApiResult mcp_heartbeat(const std::string& server_id) const;
    DustApiResult mcp_deregister(const std::string& server_id) const;
    DustApiResult mcp_submit_result(const std::string& server_id, const Json& rpc_result) const;
    DustApiResult mcp_stream_requests(const std::string& server_id,
                                      std::string& last_event_id,
                                      const std::function<bool(const std::string& event_id, const Json& payload)>& on_request,
                                      std::atomic<bool>* cancel_flag = nullptr,
                                      const std::function<void(int status_code)>& on_connected = nullptr) const;

private:
    HttpRequest make_request(const std::string& method, const std::string& path,
                             const std::string& body = "") const;
    HttpResponse execute_with_auth_retry(const std::string& method,
                                         const std::string& path,
                                         const std::string& body = "") const;
    DustApiResult stream_sse_path(const std::string& base_path,
                                  std::string& last_event_id,
                                  const std::function<bool(const DustStreamEvent&)>& on_event,
                                  std::atomic<bool>* cancel_flag,
                                  int max_reconnects) const;
    Json build_context(const std::vector<std::string>& client_mcp_server_ids) const;
    std::string extract_api_error(const HttpResponse& resp) const;

    mutable std::mutex config_mutex_;
    mutable AppConfig config_;
    TokenRefreshCallback token_refresh_cb_;
    HttpClient http_;
};

}  // namespace dustcode
