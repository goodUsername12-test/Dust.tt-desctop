#include "dustcode/dust_api.hpp"
#include "dustcode/sse_parser.hpp"

#include <chrono>
#include <thread>

namespace dustcode {

DustApiClient::DustApiClient(AppConfig config) : config_(std::move(config)) {}

HttpRequest DustApiClient::make_request(const std::string& method, const std::string& path,
                                        const std::string& body) const {
    HttpRequest req;
    req.method = method;
    req.url = config_.api_base_url() + path;
    req.headers["Authorization"] = "Bearer " + config_.access_token;
    req.headers["Accept"] = "application/json";
    if (!body.empty()) {
        req.headers["Content-Type"] = "application/json";
        req.body = body;
    }
    return req;
}

Json DustApiClient::build_context(const std::vector<std::string>& client_mcp_server_ids) const {
    Json ctx = Json::object();
    ctx.set("username", config_.username.empty() ? "dustcode_user" : config_.username);
    ctx.set("timezone", config_.timezone.empty() ? "UTC" : config_.timezone);
    ctx.set("origin", "api");
    if (!client_mcp_server_ids.empty()) {
        Json ids = Json::array();
        for (const auto& id : client_mcp_server_ids) {
            ids.push_back(id);
        }
        ctx.set("clientSideMCPServerIds", std::move(ids));
    }
    return ctx;
}

std::string DustApiClient::extract_api_error(const HttpResponse& resp) const {
    if (resp.cancelled) return "Request cancelled";
    if (!resp.error.empty()) return resp.error;
    auto parsed = Json::parse(resp.body);
    if (parsed && parsed->is_object()) {
        const Json& err = parsed->get("error");
        if (err.is_object()) {
            std::string type = err.get("type").as_string_or("");
            std::string msg = err.get("message").as_string_or("");
            if (!msg.empty()) {
                return "HTTP " + std::to_string(resp.status_code) +
                       (type.empty() ? "" : " (" + type + ")") + ": " + msg;
            }
        }
        if (parsed->contains("message") && parsed->get("message").is_string()) {
            return "HTTP " + std::to_string(resp.status_code) + ": " + parsed->get("message").as_string();
        }
    }
    std::string snippet = resp.body.substr(0, 300);
    return "HTTP " + std::to_string(resp.status_code) + (snippet.empty() ? "" : ": " + snippet);
}

DustApiResult DustApiClient::list_agents(std::vector<AgentInfo>& out_agents, const std::string& view) const {
    DustApiResult res;
    out_agents.clear();
    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) + "/assistant/agent_configurations";
    if (!view.empty()) {
        path += "?view=" + url_encode(view);
    }
    HttpResponse resp = http_.request(make_request("GET", path));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from list_agents: " + parse_err;
        return res;
    }
    const Json& arr = parsed->get("agentConfigurations");
    if (arr.is_array()) {
        for (const auto& item : arr.as_array()) {
            if (!item.is_object()) continue;
            AgentInfo info;
            info.sid = item.get("sId").as_string_or("");
            info.name = item.get("name").as_string_or("");
            info.description = item.get("description").as_string_or("");
            info.status = item.get("status").as_string_or("");
            info.scope = item.get("scope").as_string_or("");
            const Json& model = item.get("model");
            if (model.is_object()) {
                info.provider_id = model.get("providerId").as_string_or("");
                info.model_id = model.get("modelId").as_string_or("");
            }
            if (!info.sid.empty()) {
                out_agents.push_back(std::move(info));
            }
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::create_conversation(const std::string& content,
                                                 const std::string& agent_sid,
                                                 const std::vector<std::string>& client_mcp_server_ids,
                                                 ConversationRef& out_ref,
                                                 const std::string& title) const {
    DustApiResult res;
    Json payload = Json::object();
    if (!title.empty()) {
        payload.set("title", title);
    }
    payload.set("blocking", false);
    payload.set("skipToolsValidation", false);

    Json msg = Json::object();
    msg.set("content", content);
    Json mentions = Json::array();
    if (!agent_sid.empty()) {
        Json m = Json::object();
        m.set("configurationId", agent_sid);
        mentions.push_back(std::move(m));
    }
    msg.set("mentions", std::move(mentions));
    msg.set("context", build_context(client_mcp_server_ids));
    payload.set("message", std::move(msg));

    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) + "/assistant/conversations";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }

    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from create_conversation: " + parse_err;
        return res;
    }

    const Json& conv = parsed->get("conversation");
    out_ref.conversation_id = conv.get("sId").as_string_or("");
    out_ref.user_message_id = parsed->get("message").get("sId").as_string_or("");

    // Fallback: inspect conversation.content nested arrays for message IDs if top-level message is absent
    if (conv.get("content").is_array()) {
        for (const auto& group : conv.get("content").as_array()) {
            if (!group.is_array()) continue;
            for (const auto& m : group.as_array()) {
                if (!m.is_object()) continue;
                std::string t = m.get("type").as_string_or("");
                std::string sid = m.get("sId").as_string_or("");
                if (out_ref.user_message_id.empty() && (t == "user_message" || t == "human")) {
                    out_ref.user_message_id = sid;
                } else if (out_ref.agent_message_id.empty() && t == "agent_message") {
                    out_ref.agent_message_id = sid;
                }
            }
        }
    }

    if (out_ref.conversation_id.empty()) {
        res.error = "Dust API response missing conversation.sId";
        return res;
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::post_message(const std::string& conversation_id,
                                          const std::string& content,
                                          const std::string& agent_sid,
                                          const std::vector<std::string>& client_mcp_server_ids,
                                          ConversationRef& out_ref) const {
    DustApiResult res;
    Json payload = Json::object();
    payload.set("content", content);
    Json mentions = Json::array();
    if (!agent_sid.empty()) {
        Json m = Json::object();
        m.set("configurationId", agent_sid);
        mentions.push_back(std::move(m));
    }
    payload.set("mentions", std::move(mentions));
    payload.set("context", build_context(client_mcp_server_ids));

    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) + "/messages";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }

    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from post_message: " + parse_err;
        return res;
    }

    out_ref.conversation_id = conversation_id;
    out_ref.user_message_id = parsed->get("message").get("sId").as_string_or("");
    if (parsed->get("agentMessages").is_array() && !parsed->get("agentMessages").empty()) {
        out_ref.agent_message_id = parsed->get("agentMessages").at_index(0).get("sId").as_string_or("");
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::stream_conversation_events(
    const std::string& conversation_id,
    std::string& last_event_id,
    const std::function<bool(const DustStreamEvent&)>& on_event,
    std::atomic<bool>* cancel_flag,
    int max_reconnects) const {
    DustApiResult res;
    int reconnects = 0;

    while (reconnects <= max_reconnects) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            res.ok = false;
            res.error = "Stream cancelled";
            return res;
        }

        std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) +
                           "/assistant/conversations/" + url_encode(conversation_id) + "/events";
        if (!last_event_id.empty()) {
            path += "?lastEventId=" + url_encode(last_event_id);
        }

        HttpRequest req = make_request("GET", path);
        req.headers["Accept"] = "text/event-stream";
        req.headers["Cache-Control"] = "no-cache";
        req.cancel_flag = cancel_flag;

        bool consumer_stopped = false;
        bool saw_done_frame = false;

        SseParser parser([&](const SseEvent& ev) -> bool {
            if (ev.data == "done") {
                saw_done_frame = true;
                return false;
            }
            auto parsed = Json::parse(ev.data);
            if (!parsed || !parsed->is_object()) {
                return true;  // Ignore non-JSON keepalive frames safely
            }
            DustStreamEvent dse;
            dse.event_id = parsed->get("eventId").as_string_or(ev.id);
            if (!dse.event_id.empty()) {
                last_event_id = dse.event_id;
            }
            const Json& data = parsed->contains("data") && parsed->get("data").is_object()
                                   ? parsed->get("data")
                                   : *parsed;
            dse.raw_data = data;
            dse.type = data.get("type").as_string_or(ev.event);
            dse.classification = data.get("classification").as_string_or("");
            dse.text = data.get("text").as_string_or("");
            dse.message_id = data.get("messageId").as_string_or("");
            if (dse.message_id.empty() && data.get("message").is_object()) {
                dse.message_id = data.get("message").get("sId").as_string_or("");
            }
            dse.action_id = data.get("actionId").as_string_or("");
            if (dse.action_id.empty() && data.get("action").is_object()) {
                dse.action_id = data.get("action").get("sId").as_string_or("");
            }
            if (data.get("action").is_object()) {
                dse.action_name = data.get("action").get("functionCallName").as_string_or(
                    data.get("action").get("type").as_string_or(""));
            } else {
                dse.action_name = data.get("metadata").get("toolName").as_string_or(
                    data.get("toolName").as_string_or(""));
            }
            if (data.get("error").is_object()) {
                dse.error_code = data.get("error").get("code").as_string_or("");
                dse.error_message = data.get("error").get("message").as_string_or("");
            }
            if (!on_event(dse)) {
                consumer_stopped = true;
                return false;
            }
            return true;
        });

        HttpResponse resp = http_.stream(req, [&](std::string_view chunk) -> bool {
            return parser.feed(chunk);
        });
        parser.finish();

        res.status_code = resp.status_code;
        if (consumer_stopped) {
            res.ok = true;
            return res;
        }
        if (resp.cancelled) {
            res.ok = false;
            res.error = "Stream cancelled";
            return res;
        }
        if (!resp.ok()) {
            res.error = extract_api_error(resp);
            return res;
        }
        if (saw_done_frame) {
            // Dust closes SSE connections periodically with `data: done`; reconnect with lastEventId.
            ++reconnects;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }
        // Stream ended cleanly without requesting further reconnect
        res.ok = true;
        return res;
    }

    res.ok = false;
    res.error = "SSE stream exceeded maximum reconnect attempts";
    return res;
}

DustApiResult DustApiClient::validate_action(const std::string& conversation_id,
                                             const std::string& message_id,
                                             const std::string& action_id,
                                             bool approved) const {
    DustApiResult res;
    Json payload = Json::object();
    payload.set("actionId", action_id);
    payload.set("approved", approved);

    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) +
                       "/messages/" + url_encode(message_id) + "/validate-action";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    if (auto p = Json::parse(resp.body)) res.data = std::move(*p);
    return res;
}

DustApiResult DustApiClient::cancel_messages(const std::string& conversation_id,
                                             const std::vector<std::string>& message_ids) const {
    DustApiResult res;
    Json payload = Json::object();
    Json ids = Json::array();
    for (const auto& id : message_ids) ids.push_back(id);
    payload.set("messageIds", std::move(ids));

    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) + "/cancel";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

McpRegistration DustApiClient::mcp_register(const std::string& server_name) const {
    McpRegistration reg;
    Json payload = Json::object();
    payload.set("serverName", server_name);
    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) + "/mcp/register";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    reg.http_status = resp.status_code;
    if (!resp.ok()) {
        reg.error = extract_api_error(resp);
        return reg;
    }
    auto parsed = Json::parse(resp.body);
    if (!parsed || !parsed->is_object()) {
        reg.error = "Invalid JSON from mcp/register";
        return reg;
    }
    reg.server_id = parsed->get("serverId").as_string_or("");
    reg.expires_at = parsed->get("expiresAt").as_string_or("");
    if (reg.server_id.empty()) {
        reg.error = "mcp/register response missing serverId";
    }
    return reg;
}

DustApiResult DustApiClient::mcp_heartbeat(const std::string& server_id) const {
    DustApiResult res;
    Json payload = Json::object();
    payload.set("serverId", server_id);
    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) + "/mcp/heartbeat";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

DustApiResult DustApiClient::mcp_deregister(const std::string& server_id) const {
    DustApiResult res;
    Json payload = Json::object();
    payload.set("serverId", server_id);
    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) + "/mcp/deregister";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

DustApiResult DustApiClient::mcp_submit_result(const std::string& server_id, const Json& rpc_result) const {
    DustApiResult res;
    Json payload = Json::object();
    payload.set("serverId", server_id);
    payload.set("result", rpc_result);
    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) + "/mcp/results";
    HttpResponse resp = http_.request(make_request("POST", path, payload.dump()));
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

DustApiResult DustApiClient::mcp_stream_requests(
    const std::string& server_id,
    std::string& last_event_id,
    const std::function<bool(const std::string& event_id, const Json& payload)>& on_request,
    std::atomic<bool>* cancel_flag) const {
    DustApiResult res;
    std::string path = "/api/v1/w/" + url_encode(config_.workspace_id) +
                       "/mcp/requests?serverId=" + url_encode(server_id);
    if (!last_event_id.empty()) {
        path += "&lastEventId=" + url_encode(last_event_id);
    }
    HttpRequest req = make_request("GET", path);
    req.headers["Accept"] = "text/event-stream";
    req.headers["Cache-Control"] = "no-cache";
    req.cancel_flag = cancel_flag;

    SseParser parser([&](const SseEvent& ev) -> bool {
        if (ev.data == "done") return false;
        auto parsed = Json::parse(ev.data);
        if (!parsed || !parsed->is_object()) return true;
        std::string eid = parsed->get("eventId").as_string_or(ev.id);
        if (!eid.empty()) last_event_id = eid;
        const Json& data = parsed->contains("data") ? parsed->get("data") : *parsed;
        return on_request(eid, data);
    });

    HttpResponse resp = http_.stream(req, [&](std::string_view chunk) -> bool {
        return parser.feed(chunk);
    });
    parser.finish();
    res.status_code = resp.status_code;
    if (resp.cancelled) {
        res.ok = false;
        res.error = "MCP stream cancelled";
        return res;
    }
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

}  // namespace dustcode
