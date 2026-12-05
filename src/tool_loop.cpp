#include "dustcode/tool_loop.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>
#include <thread>

namespace dustcode {
namespace {

constexpr const char* kOpenTag = "<dustcode_tool>";
constexpr const char* kCloseTag = "</dustcode_tool>";

std::string to_lower_ascii_str(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return s;
}

bool is_local_mcp_server_action(const DustStreamEvent& ev, const std::string& our_server_id) {
    if (!our_server_id.empty() && ev.action_server_id == our_server_id) {
        return true;
    }
    if (ev.action_server_id.rfind("mcp-client-side:", 0) == 0) {
        return true;
    }
    std::string sname = to_lower_ascii_str(ev.action_server_name);
    if (sname.find("dustcode") != std::string::npos || sname.find("fs-cli") != std::string::npos) {
        return true;
    }
    std::string aname = to_lower_ascii_str(ev.action_name);
    if (aname.find("dustcode_desktop__") == 0) {
        return true;
    }
    return false;
}

bool is_github_mcp_action(const DustStreamEvent& ev) {
    std::string sname = to_lower_ascii_str(ev.action_server_name);
    if (sname.find("github") != std::string::npos) return true;
    std::string aname = to_lower_ascii_str(ev.action_name);
    if (aname.rfind("github__", 0) == 0 || aname.rfind("github_", 0) == 0) return true;
    return false;
}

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
                                McpBridge::ToolActivityCallback tool_cb,
                                McpBridge::StatusCallback status_cb) {
    stop_bridge();

    if (api_.config().auth_mode == AuthMode::OAuthToken) {
        mcp_bridge_ = std::make_unique<McpBridge>(api_, tools_, std::move(log_cb));
        if (tool_cb) {
            mcp_bridge_->set_tool_activity_callback(std::move(tool_cb));
        }
        if (status_cb) {
            mcp_bridge_->set_status_callback(std::move(status_cb));
        }
        std::string err;
        if (mcp_bridge_->start("dustcode-desktop", 90, &err)) {
            if (mode_note_out) {
                McpDiagnostics d = mcp_bridge_->diagnostics();
                if (d.sse_connected) {
                    *mode_note_out = "MCP SSE Listening (serverId=" + d.server_id + ", hybrid fallback armed until Dust handshake)";
                } else {
                    *mode_note_out = "MCP Registered (serverId=" + d.server_id + ", connecting SSE...)";
                }
            }
            return;
        }
        mcp_bridge_.reset();
        if (mode_note_out) {
            *mode_note_out = "Native MCP unavailable (" + err + "); Autonomous Local Tool Bridge active";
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

McpDiagnostics AgentSession::mcp_diagnostics() const {
    if (mcp_bridge_) return mcp_bridge_->diagnostics();
    McpDiagnostics d;
    d.state = "disconnected";
    return d;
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
    last_preamble_signature_.clear();
}

void AgentSession::reset_conversation() {
    conversation_id_.clear();
    last_event_id_.clear();
    completed_message_ids_.clear();
    fallback_preamble_sent_ = false;
    last_preamble_signature_.clear();
}

TurnResult AgentSession::send_turn(const std::string& user_message,
                                   const TurnCallbacks& cb,
                                   std::atomic<bool>* cancel_flag,
                                   const std::vector<UploadedFileInfo>& attachments) {
    TurnResult result;
    tools_.begin_edit_transaction("turn");

    // Optional automatic fast/coding/deep reasoning effort routing when auto_route_models is enabled
    std::optional<ModelSelection> turn_model = model_selection_;
    if (api_.config().auto_route_models && turn_model.has_value() && !turn_model->model_id.empty()) {
        ModelRouteDecision route = recommend_model_route(user_message, nullptr);
        if (turn_model->reasoning_effort.empty() || turn_model->reasoning_effort == "auto") {
            turn_model->reasoning_effort = route.recommended_effort;
        }
        if (cb.on_status) {
            cb.on_status("Auto-Route: " + route.tier + " (effort=" + route.recommended_effort + ")");
        }
    }

    auto save_failure_checkpoint = [&](const std::string& reason, const std::string& next_hint) {
        TaskCheckpoint cp;
        cp.objective = user_message.substr(0, std::min<size_t>(400, user_message.size()));
        cp.phase = "blocked";
        cp.pause_reason = reason;
        cp.modified_files = tools_.current_transaction_modified_files();
        VerificationSummary lv = tools_.latest_verification();
        cp.last_build_status = lv.build_status;
        cp.last_test_summary = lv.full_tests_status;
        cp.last_error_signature = lv.diagnostics.error_signature;
        cp.last_diagnostics_summary = lv.diagnostics.compact_summary;
        cp.next_step = next_hint;
        save_task_checkpoint(tools_.workspace_root(), cp, nullptr);
    };

    if (is_native_mcp_active()) {
        mcp_bridge_->ensure_ready_before_turn();
    }
    const bool native_mcp = is_native_mcp_active();
    std::string local_mcp_sid = native_mcp ? mcp_bridge_->server_id() : "";
    std::vector<std::string> mcp_ids;
    if (!local_mcp_sid.empty()) {
        mcp_ids.push_back(local_mcp_sid);
    }

    // Build a workspace+scope signature so if the user switches folder or access scope
    // mid-conversation, the agent immediately receives the updated local workspace snapshot.
    std::string current_sig = tools_.workspace_root().string() + "|" +
                              filesystem_scope_to_string(tools_.filesystem_scope()) + "|" +
                              sandbox_policy_to_string(tools_.sandbox_policy()) + "|" +
                              approval_mode_to_string(tools_.approval_mode()) + "|" +
                              std::to_string(tools_.custom_instructions().size()) + "|" +
                              (tools_.auto_load_project_instructions() ? "1" : "0");

    std::string outgoing = user_message;
    if (native_mcp) {
        // In OAuth Native Client-Side MCP mode, do NOT inject `<dustcode_tool>` XML directives,
        // which can trigger cloud models to refuse external tags. Instead, attach the real live
        // local workspace snapshot (directory listing + any referenced files) while Dust's
        // Client-Side MCP provides the 11 native tools directly in the model's tool declarations.
        if (!fallback_preamble_sent_ || last_preamble_signature_ != current_sig) {
            outgoing = tools_.build_live_workspace_context(user_message) + "User request:\n" + user_message;
            fallback_preamble_sent_ = true;
            last_preamble_signature_ = current_sig;
        }
    } else {
        // In API-Key mode (where Dust does not support clientSideMCPServerIds), attach both the
        // IDE JSON tool bridge and the live local workspace snapshot.
        if (!fallback_preamble_sent_ || last_preamble_signature_ != current_sig) {
            outgoing = tools_.build_fallback_tool_prompt(false) +
                       tools_.build_live_workspace_context(user_message) +
                       "User request:\n" + user_message;
            fallback_preamble_sent_ = true;
            last_preamble_signature_ = current_sig;
        }
    }

    const int max_rounds = api_.config().max_tool_rounds;
    for (int round = 0; round < max_rounds; ++round) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            result.cancelled = true;
            result.error = "Cancelled by user";
            return result;
        }

        // Refresh MCP server ID on every round in case heartbeat/SSE re-registered it
        if (is_native_mcp_active()) {
            local_mcp_sid = mcp_bridge_->server_id();
            mcp_ids.clear();
            if (!local_mcp_sid.empty()) mcp_ids.push_back(local_mcp_sid);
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
                                                turn_model, space_id_,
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
            send_res = api_.post_message(conversation_id_, outgoing, agent_sid_, mcp_ids, ref, turn_model);
        }

        if (!send_res.ok) {
            result.error = send_res.error;
            result.conversation_id = conversation_id_;
            save_failure_checkpoint(result.error.empty() ? "Dust API request failed" : result.error,
                                    "Resume task from saved checkpoint once API/credits/network are ready.");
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
                if (cb.on_status) cb.on_status("Running tool: " + label);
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

                // For OUR OWN local Client-Side MCP server, immediately approve Dust's cloud-side
                // gate so the tool dispatches cleanly to our PC, where LocalToolExecutor enforces
                // the user's exact coding mode (Read-Only / Suggest / Auto-Edit / Full-Auto) with
                // a single clean diff approval card and zero double-prompts!
                bool auto_github = is_github_mcp_action(ev) &&
                                   tools_.github_automation().allows_github_action(ev.action_name);
                if (is_local_mcp_server_action(ev, local_mcp_sid) ||
                    auto_github ||
                    ev.action_stake == "never_ask" ||
                    tools_.approval_mode() == ApprovalMode::FullAuto ||
                    tools_.approval_mode() == ApprovalMode::UnrestrictedAuto) {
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
                        if (is_local_mcp_server_action(ev, local_mcp_sid)) {
                            cb.on_status("Dispatching local tool: " + aname);
                        } else if (auto_github) {
                            cb.on_status("Auto-approved GitHub tool (optional automation): " + aname);
                        } else {
                            cb.on_status((decision == "rejected" ? "Rejected Dust tool: " : "Approved Dust tool: ") + aname);
                        }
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
                if (cb.on_status) cb.on_status("Completed tool: " + label);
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

        DustApiResult ev_res;
        if (!active_agent_msg_id.empty()) {
            std::string msg_cursor;
            ev_res = api_.stream_agent_message_events(
                conversation_id_, active_agent_msg_id, msg_cursor, event_handler, cancel_flag, 10);
            if (!ev_res.ok && !terminal_reached && !(cancel_flag && cancel_flag->load(std::memory_order_relaxed))) {
                if (ev_res.status_code == 404) {
                    ev_res = api_.stream_conversation_events(
                        conversation_id_, last_event_id_, event_handler, cancel_flag, 8);
                } else {
                    if (cb.on_status) cb.on_status("Stream interrupted; reconnecting to recover response...");
                    std::this_thread::sleep_for(std::chrono::milliseconds(350));
                    ev_res = api_.stream_agent_message_events(
                        conversation_id_, active_agent_msg_id, msg_cursor, event_handler, cancel_flag, 10);
                }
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
            // Recovery safety net: check whether the agent completed server-side during a transient disconnect
            if (!active_agent_msg_id.empty()) {
                std::string conv_title;
                std::vector<ConversationMessageRecord> conv_msgs;
                if (api_.get_conversation(conversation_id_, conv_title, conv_msgs).ok) {
                    for (const auto& cm : conv_msgs) {
                        if (cm.sid == active_agent_msg_id && !cm.content.empty()) {
                            if (streamed_text.empty() && cb.on_token) cb.on_token(cm.content);
                            streamed_text = cm.content;
                            terminal_reached = true;
                            ev_res.ok = true;
                            break;
                        }
                    }
                }
            }
            if (!ev_res.ok && !terminal_reached) {
                result.error = ev_res.error;
                result.conversation_id = conversation_id_;
                return result;
            }
        }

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

        // Always inspect for fallback `<dustcode_tool>` calls:
        // - If Native MCP handled all local actions, `calls` is empty -> turn finishes immediately.
        // - If Native MCP was not invoked by Dust (or API-key mode), execute them locally and loop!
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
