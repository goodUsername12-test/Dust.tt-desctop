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
      agent_name_(api.config().default_agent_name) {
    AppConfig cfg = api.config();
    if (!cfg.default_model_provider.empty() && !cfg.default_model_id.empty()) {
        ModelSelection ms;
        ms.provider_id = cfg.default_model_provider;
        ms.model_id = cfg.default_model_id;
        ms.reasoning_effort = cfg.default_reasoning_effort;
        model_selection_ = std::move(ms);
    }
}

AgentSession::~AgentSession() {
    stop_bridge();
}

void AgentSession::start_bridge(std::string* mode_note_out,
                                McpBridge::LogCallback log_cb,
                                McpBridge::ToolActivityCallback tool_cb) {
    stop_bridge();

    if (api_.config().auth_mode == AuthMode::OAuthToken) {
        mcp_bridge_ = std::make_unique<McpBridge>(api_, tools_, std::move(log_cb));
        if (tool_cb) {
            mcp_bridge_->set_tool_activity_callback(std::move(tool_cb));
        }
        std::string err;
        if (mcp_bridge_->start("dustcode-desktop", 90, &err)) {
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
        *mode_note_out = "API Key mode: Autonomous Local Tool Bridge active (sign in with Dust.tt OAuth for native Client-Side MCP)";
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

void AgentSession::set_model_selection(std::optional<ModelSelection> sel) {
    model_selection_ = std::move(sel);
}

void AgentSession::set_space_id(std::string space_id) {
    space_id_ = std::move(space_id);
}

void AgentSession::set_conversation_id(std::string cid, const std::vector<std::string>& completed_msg_ids) {
    conversation_id_ = std::move(cid);
    last_event_id_.clear();
    completed_message_ids_.clear();
    for (const auto& id : completed_msg_ids) {
        if (!id.empty()) completed_message_ids_.insert(id);
    }
    fallback_preamble_sent_ = false;
}

void AgentSession::reset_conversation() {
    conversation_id_.clear();
    last_event_id_.clear();
    completed_message_ids_.clear();
    fallback_preamble_sent_ = false;
}

TurnResult AgentSession::send_turn(const std::string& user_message,
                                   const TurnCallbacks& cb,
                                   std::atomic<bool>* cancel_flag,
                                   const std::vector<UploadedFileInfo>& attachments) {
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
            std::string auto_title = user_message.substr(0, 60);
            for (char& ch : auto_title) {
                if (ch == '\r' || ch == '\n') ch = ' ';
            }
            if (auto_title.empty()) auto_title = "DustCode Session";
            send_res = api_.create_conversation(outgoing, agent_sid_, mcp_ids, ref, auto_title,
                                                model_selection_, space_id_,
                                                round == 0 ? attachments : std::vector<UploadedFileInfo>{});
            if (send_res.ok) {
                conversation_id_ = ref.conversation_id;
            }
        } else {
            if (round == 0 && !attachments.empty()) {
                for (const auto& att : attachments) {
                    if (!att.sid.empty()) {
                        api_.post_content_fragment(conversation_id_, att);
                    }
                }
            }
            send_res = api_.post_message(conversation_id_, outgoing, agent_sid_, mcp_ids, ref, model_selection_);
        }

        if (!send_res.ok) {
            result.error = send_res.error;
            result.conversation_id = conversation_id_;
            return result;
        }

        std::string active_agent_msg_id = ref.agent_message_id;
        if (active_agent_msg_id.empty()) {
            if (cb.on_status) cb.on_status("Waiting for agent message...");
            std::string resolved_id;
            DustApiResult res_id = api_.resolve_agent_message_id(
                conversation_id_, ref.user_message_id, resolved_id, cancel_flag);
            if (res_id.ok && !resolved_id.empty()) {
                active_agent_msg_id = resolved_id;
            }
        }

        std::string streamed_text;
        bool terminal_reached = false;
        bool failed = false;
        std::string stream_err;

        auto event_handler = [&](const DustStreamEvent& ev) -> bool {
            if (ev.type == "conversation_title" && !ev.conversation_title.empty()) {
                if (cb.on_conversation_title) cb.on_conversation_title(ev.conversation_title);
                return true;
            }
            if (ev.type == "agent_message_new") {
                if (active_agent_msg_id.empty() && !ev.message_id.empty()) {
                    active_agent_msg_id = ev.message_id;
                }
                if (cb.on_status) cb.on_status("Agent started...");
                return true;
            }
            if (!ev.message_id.empty() && completed_message_ids_.count(ev.message_id) > 0) {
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
                std::string label = !ev.action_display_label.empty()
                                        ? ev.action_display_label
                                        : (ev.action_name.empty() ? "workspace tool" : ev.action_name);
                if (cb.on_status) cb.on_status("Running Dust tool: " + label);
                if (cb.on_server_tool_event) {
                    cb.on_server_tool_event(ev.type, ev.action_name, ev.action_server_name,
                                            !ev.action_display_label.empty() ? ev.action_display_label : ev.action_inputs_json);
                }
                return true;
            }
            if (ev.type == "tool_approve_execution") {
                std::string mid = ev.message_id.empty() ? active_agent_msg_id : ev.message_id;
                std::string aid = ev.action_id;
                std::string aname = ev.action_name.empty() ? "Dust workspace action" : ev.action_name;
                std::string decision = "rejected";
                if (ev.action_stake == "never_ask" || tools_.approval_mode() == ApprovalMode::FullAuto) {
                    decision = "approved";
                } else if (cb.on_approve_server_action_ex) {
                    ServerActionApprovalInfo info;
                    info.conversation_id = conversation_id_;
                    info.message_id = mid;
                    info.action_id = aid;
                    info.tool_name = aname;
                    info.server_name = ev.action_server_name;
                    info.stake = ev.action_stake;
                    info.inputs_json = ev.action_inputs_json;
                    decision = cb.on_approve_server_action_ex(info);
                } else if (cb.on_approve_server_action) {
                    decision = cb.on_approve_server_action(aname, aid) ? "approved" : "rejected";
                }
                if (!mid.empty() && !aid.empty()) {
                    DustApiResult val = api_.validate_action_decision(conversation_id_, mid, aid, decision);
                    if (cb.on_status) {
                        cb.on_status((decision == "rejected" ? "Rejected Dust tool: " : "Approved Dust tool: ") + aname);
                        if (!val.ok) cb.on_status("Warning: validate-action failed: " + val.error);
                    }
                }
                return true;
            }
            if (ev.type == "tool_ask_user_question" && ev.question.has_value()) {
                std::string mid = ev.message_id.empty() ? active_agent_msg_id : ev.message_id;
                std::string aid = ev.action_id;
                if (cb.on_user_question && !mid.empty() && !aid.empty()) {
                    UserQuestionAnswer ans = cb.on_user_question(mid, aid, *ev.question);
                    if (ans.answered) {
                        DustApiResult ar = api_.answer_user_question(conversation_id_, mid, aid,
                                                                     ans.selected_options, ans.custom_response);
                        if (cb.on_status && !ar.ok) {
                            cb.on_status("Warning: answer-question failed: " + ar.error);
                        }
                    }
                }
                return true;
            }
            if (ev.type == "tool_personal_auth_required" && ev.personal_auth.has_value()) {
                std::string mid = ev.message_id.empty() ? active_agent_msg_id : ev.message_id;
                if (cb.on_personal_auth_required) {
                    cb.on_personal_auth_required(*ev.personal_auth, mid);
                }
                if (cb.on_status) {
                    cb.on_status("Personal authorization required for " + ev.personal_auth->mcp_server_display_name);
                }
                return true;
            }
            if (ev.type == "tool_error") {
                std::string msg = ev.error_message.empty() ? "Tool execution failed" : ev.error_message;
                if (cb.on_server_tool_event) {
                    cb.on_server_tool_event("tool_error", ev.action_name, ev.action_server_name, msg);
                }
                if (cb.on_status) cb.on_status("Tool error: " + msg);
                return true;
            }
            if (ev.type == "agent_action_success") {
                std::string label = ev.action_name.empty() ? "tool" : ev.action_name;
                if (cb.on_status) cb.on_status("Completed Dust tool: " + label);
                if (cb.on_server_tool_event) {
                    cb.on_server_tool_event("agent_action_success", label, ev.action_server_name, "completed");
                }
                return true;
            }
            if (ev.type == "agent_message_success" || ev.type == "agent_message_done" ||
                ev.type == "agent_message_gracefully_stopped") {
                if (ev.raw_data.get("message").is_object()) {
                    std::string final_content = ev.raw_data.get("message").get("content").as_string_or("");
                    if (!final_content.empty()) {
                        if (streamed_text.empty() && cb.on_token) {
                            cb.on_token(final_content);
                        }
                        streamed_text = final_content;
                    }
                }
                if (!ev.message_id.empty()) completed_message_ids_.insert(ev.message_id);
                if (!active_agent_msg_id.empty()) completed_message_ids_.insert(active_agent_msg_id);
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
        };

        // Primary Dust.tt streaming endpoint: message-level events (/messages/{agentMessageId}/events),
        // which carries generation_tokens, chain_of_thought, tool_params, tool_approve_execution, and agent_message_success.
        DustApiResult ev_res;
        if (!active_agent_msg_id.empty()) {
            std::string msg_cursor;
            ev_res = api_.stream_agent_message_events(
                conversation_id_, active_agent_msg_id, msg_cursor, event_handler, cancel_flag, 10);
            if (!ev_res.ok && ev_res.status_code == 404 && !terminal_reached) {
                // Fallback for mock or legacy servers that only serve conversation-level SSE
                ev_res = api_.stream_conversation_events(
                    conversation_id_, last_event_id_, event_handler, cancel_flag, 8);
            }
        } else {
            ev_res = api_.stream_conversation_events(
                conversation_id_, last_event_id_, event_handler, cancel_flag, 8);
        }

        result.agent_message_id = active_agent_msg_id;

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

        // Safety net: if the agent completed before SSE attached, read its final content from GET conversation
        if (streamed_text.empty() && !active_agent_msg_id.empty()) {
            std::string conv_title;
            std::vector<ConversationMessageRecord> conv_msgs;
            if (api_.get_conversation(conversation_id_, conv_title, conv_msgs).ok) {
                for (const auto& cm : conv_msgs) {
                    if (cm.sid == active_agent_msg_id && !cm.content.empty()) {
                        streamed_text = cm.content;
                        if (cb.on_token) cb.on_token(streamed_text);
                        break;
                    }
                }
            }
        }

        result.conversation_id = conversation_id_;
        result.final_text = streamed_text;

        if (native_mcp) {
            result.ok = !result.cancelled;
            return result;
        }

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
