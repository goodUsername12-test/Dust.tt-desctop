#include "dustcode/tool_loop.hpp"

#include <sstream>

namespace dustcode {
namespace {

constexpr const char* kOpenTag = "<dustcode_tool>";
constexpr const char* kCloseTag = "</dustcode_tool>";

}  // namespace

std::vector<ParsedToolCall> extract_fallback_tool_calls(const std::string& text) {
    std::vector<ParsedToolCall> calls;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t start = text.find(kOpenTag, pos);
        if (start == std::string::npos) break;
        size_t body_start = start + std::char_traits<char>::length(kOpenTag);
        size_t end = text.find(kCloseTag, body_start);
        if (end == std::string::npos) break;

        std::string raw_json = text.substr(body_start, end - body_start);
        pos = end + std::char_traits<char>::length(kCloseTag);

        auto parsed = Json::parse(raw_json);
        if (!parsed || !parsed->is_object()) continue;
        std::string name = parsed->get("name").as_string_or("");
        if (name.empty()) continue;

        ParsedToolCall tc;
        tc.name = std::move(name);
        if (parsed->contains("arguments") && parsed->get("arguments").is_object()) {
            tc.arguments = parsed->get("arguments");
        } else {
            tc.arguments = Json::object();
        }
        calls.push_back(std::move(tc));
    }
    return calls;
}

std::string strip_fallback_tool_tags(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t pos = 0;
    while (pos < text.size()) {
        size_t start = text.find(kOpenTag, pos);
        if (start == std::string::npos) {
            out.append(text.substr(pos));
            break;
        }
        out.append(text.substr(pos, start - pos));
        size_t end = text.find(kCloseTag, start + std::char_traits<char>::length(kOpenTag));
        if (end == std::string::npos) {
            out.append(text.substr(start));
            break;
        }
        pos = end + std::char_traits<char>::length(kCloseTag);
    }
    return out;
}

AgentSession::AgentSession(DustApiClient& api, LocalToolExecutor& tools)
    : api_(api),
      tools_(tools),
      agent_sid_(api.config().default_agent_id),
      agent_name_(api.config().default_agent_name) {}

AgentSession::~AgentSession() {
    stop_bridge();
}

void AgentSession::start_bridge(std::string* mode_note_out) {
    stop_bridge();

    if (api_.config().auth_mode == AuthMode::OAuthToken) {
        mcp_bridge_ = std::make_unique<McpBridge>(api_, tools_);
        std::string err;
        if (mcp_bridge_->start("dustcode-local", 90, &err)) {
            if (mode_note_out) {
                *mode_note_out = "Native Client-Side MCP active (serverId=" + mcp_bridge_->server_id() + ")";
            }
            return;
        }
        mcp_bridge_.reset();
        if (mode_note_out) {
            *mode_note_out = "Native MCP unavailable (" + err + "); using Autonomous Local Tool Bridge";
        }
        return;
    }

    if (mode_note_out) {
        *mode_note_out = "API Key mode: Autonomous Local Tool Bridge active (use OAuth token for native Client-Side MCP)";
    }
}

void AgentSession::stop_bridge() {
    if (mcp_bridge_) {
        mcp_bridge_->stop();
        mcp_bridge_.reset();
    }
}

bool AgentSession::is_native_mcp_active() const noexcept {
    return mcp_bridge_ && mcp_bridge_->is_running();
}

std::string AgentSession::mcp_server_id() const {
    return mcp_bridge_ ? mcp_bridge_->server_id() : "";
}

void AgentSession::set_agent(std::string agent_sid, std::string agent_name) {
    agent_sid_ = std::move(agent_sid);
    agent_name_ = std::move(agent_name);
}

void AgentSession::set_conversation_id(std::string cid) {
    conversation_id_ = std::move(cid);
    last_event_id_.clear();
    fallback_preamble_sent_ = false;
}

void AgentSession::reset_conversation() {
    conversation_id_.clear();
    last_event_id_.clear();
    fallback_preamble_sent_ = false;
}

TurnResult AgentSession::send_turn(const std::string& user_message,
                                   const TurnCallbacks& cb,
                                   std::atomic<bool>* cancel_flag) {
    TurnResult result;
    const bool native_mcp = is_native_mcp_active();
    std::vector<std::string> mcp_ids;
    if (native_mcp) {
        mcp_ids.push_back(mcp_bridge_->server_id());
    }

    std::string outgoing = user_message;
    if (!native_mcp && !fallback_preamble_sent_) {
        outgoing = tools_.build_fallback_tool_prompt() + "User request:\n" + user_message;
        fallback_preamble_sent_ = true;
    }

    const int max_rounds = api_.config().max_tool_rounds;
    for (int round = 0; round < max_rounds; ++round) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            result.cancelled = true;
            result.error = "Cancelled by user";
            return result;
        }

        ConversationRef ref;
        DustApiResult send_res;
        if (conversation_id_.empty()) {
            send_res = api_.create_conversation(outgoing, agent_sid_, mcp_ids, ref, "DustCode Session");
            if (send_res.ok) {
                conversation_id_ = ref.conversation_id;
            }
        } else {
            send_res = api_.post_message(conversation_id_, outgoing, agent_sid_, mcp_ids, ref);
        }

        if (!send_res.ok) {
            result.error = send_res.error;
            result.conversation_id = conversation_id_;
            return result;
        }

        std::string active_agent_msg_id = ref.agent_message_id;
        std::string streamed_text;
        bool terminal_reached = false;
        bool failed = false;
        std::string stream_err;

        DustApiResult ev_res = api_.stream_conversation_events(
            conversation_id_,
            last_event_id_,
            [&](const DustStreamEvent& ev) -> bool {
                if (ev.type == "agent_message_new") {
                    if (!ev.message_id.empty()) active_agent_msg_id = ev.message_id;
                    if (cb.on_status) cb.on_status("Agent started...");
                    return true;
                }
                if (ev.type == "generation_tokens") {
                    if (ev.classification == "tokens") {
                        streamed_text.append(ev.text);
                        if (cb.on_token) cb.on_token(ev.text);
                    } else if (ev.classification == "chain_of_thought") {
                        if (cb.on_thought) cb.on_thought(ev.text);
                    }
                    return true;
                }
                if (ev.type == "tool_params" || ev.type == "tool_notification") {
                    if (cb.on_status) {
                        std::string label = ev.action_name.empty() ? "workspace tool" : ev.action_name;
                        cb.on_status("Running Dust tool: " + label);
                    }
                    return true;
                }
                if (ev.type == "tool_approve_execution") {
                    std::string mid = ev.message_id.empty() ? active_agent_msg_id : ev.message_id;
                    std::string aid = ev.action_id;
                    std::string aname = ev.action_name.empty() ? "Dust workspace action" : ev.action_name;
                    bool approved = false;
                    if (tools_.approval_mode() == ApprovalMode::FullAuto) {
                        approved = true;
                    } else if (cb.on_approve_server_action) {
                        approved = cb.on_approve_server_action(aname, aid);
                    }
                    if (!mid.empty() && !aid.empty()) {
                        DustApiResult val = api_.validate_action(conversation_id_, mid, aid, approved);
                        if (cb.on_status) {
                            cb.on_status(approved ? ("Approved Dust tool: " + aname)
                                                  : ("Rejected Dust tool: " + aname));
                            if (!val.ok) cb.on_status("Warning: validate-action failed: " + val.error);
                        }
                    }
                    return true;
                }
                if (ev.type == "agent_action_success") {
                    if (cb.on_status) {
                        std::string label = ev.action_name.empty() ? "tool" : ev.action_name;
                        cb.on_status("Completed Dust tool: " + label);
                    }
                    return true;
                }
                if (ev.type == "agent_message_success") {
                    if (ev.raw_data.get("message").is_object()) {
                        std::string final_content = ev.raw_data.get("message").get("content").as_string_or("");
                        if (!final_content.empty()) {
                            if (streamed_text.empty() && cb.on_token) {
                                cb.on_token(final_content);
                            }
                            streamed_text = final_content;
                        }
                    }
                    terminal_reached = true;
                    return false;
                }
                if (ev.type == "agent_generation_cancelled") {
                    result.cancelled = true;
                    terminal_reached = true;
                    return false;
                }
                if (ev.type == "agent_error" || ev.type == "user_message_error") {
                    failed = true;
                    stream_err = ev.type + (ev.error_code.empty() ? "" : " [" + ev.error_code + "]") +
                                 ": " + (ev.error_message.empty() ? "unknown error" : ev.error_message);
                    terminal_reached = true;
                    return false;
                }
                return true;
            },
            cancel_flag);

        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            if (!active_agent_msg_id.empty()) {
                api_.cancel_messages(conversation_id_, {active_agent_msg_id});
            }
            result.cancelled = true;
            result.conversation_id = conversation_id_;
            result.final_text = streamed_text;
            return result;
        }

        if (failed) {
            result.error = stream_err;
            result.conversation_id = conversation_id_;
            return result;
        }
        if (!ev_res.ok && !terminal_reached) {
            result.error = ev_res.error;
            result.conversation_id = conversation_id_;
            return result;
        }

        result.conversation_id = conversation_id_;
        result.final_text = streamed_text;

        if (native_mcp) {
            result.ok = !result.cancelled;
            return result;
        }

        // Fallback API-Key mode: check if the agent requested local PC tool calls.
        auto calls = extract_fallback_tool_calls(streamed_text);
        if (calls.empty()) {
            result.ok = !result.cancelled;
            return result;
        }

        std::ostringstream reply_ss;
        for (const auto& tc : calls) {
            if (cb.on_status) {
                cb.on_status("Executing local tool: " + tc.name);
            }
            ToolExecutionResult exec = tools_.execute(tc.name, tc.arguments, cancel_flag);
            ++result.local_tool_calls_executed;
            if (cb.on_local_tool_done) {
                cb.on_local_tool_done(tc.name, exec);
            }
            Json res_obj = Json::object();
            res_obj.set("name", tc.name);
            res_obj.set("ok", exec.ok);
            res_obj.set("denied", exec.denied);
            res_obj.set("output", exec.output);
            reply_ss << "<dustcode_tool_result>" << res_obj.dump() << "</dustcode_tool_result>\n";
        }
        outgoing = reply_ss.str();
    }

    result.ok = false;
    result.error = "Reached maximum autonomous local tool rounds (" + std::to_string(max_rounds) + ")";
    return result;
}

}  // namespace dustcode
