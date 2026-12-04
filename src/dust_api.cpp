#include "dustcode/dust_api.hpp"
#include "dustcode/oauth.hpp"
#include "dustcode/sse_parser.hpp"

#include <chrono>
#include <fstream>
#include <sstream>
#include <thread>

namespace dustcode {
namespace {

int64_t current_epoch_sec() {
    auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
}

std::string detect_mime_type(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".webp") return "image/webp";
    if (ext == ".gif") return "image/gif";
    if (ext == ".pdf") return "application/pdf";
    if (ext == ".csv") return "text/csv";
    if (ext == ".md" || ext == ".markdown") return "text/markdown";
    if (ext == ".json") return "application/json";
    if (ext == ".html" || ext == ".htm") return "text/html";
    if (ext == ".xml") return "application/xml";
    return "text/plain";
}

std::string encode_path_segments(std::string_view rel) {
    std::string out;
    size_t pos = 0;
    while (pos < rel.size()) {
        size_t slash = rel.find('/', pos);
        if (slash == std::string_view::npos) {
            out += url_encode(rel.substr(pos));
            break;
        }
        out += url_encode(rel.substr(pos, slash - pos));
        out.push_back('/');
        pos = slash + 1;
    }
    return out;
}

DustStreamEvent parse_stream_event(const Json& parsed, const std::string& sse_id, const std::string& sse_ev) {
    DustStreamEvent dse;
    dse.event_id = parsed.get("eventId").as_string_or(sse_id);
    const Json& data = parsed.contains("data") && parsed.get("data").is_object()
                           ? parsed.get("data")
                           : parsed;
    dse.raw_data = data;
    dse.type = data.get("type").as_string_or(sse_ev);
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
    dse.action_stake = data.get("stake").as_string_or("");
    if (data.get("action").is_object()) {
        const Json& act = data.get("action");
        dse.action_name = act.get("functionCallName").as_string_or(
            act.get("type").as_string_or(""));
        if (act.get("displayLabels").is_object()) {
            dse.action_display_label = act.get("displayLabels").get("running").as_string_or(
                act.get("displayLabels").get("done").as_string_or(""));
        }
        if (act.contains("params") && act.get("params").is_object()) {
            dse.action_inputs_json = act.get("params").dump();
        }
        dse.action_server_id = act.get("mcpServerId").as_string_or("");
    }
    if (data.get("metadata").is_object()) {
        const Json& meta = data.get("metadata");
        if (dse.action_name.empty()) {
            dse.action_name = meta.get("toolName").as_string_or("");
        }
        dse.action_server_name = meta.get("mcpServerDisplayName").as_string_or(
            meta.get("mcpServerName").as_string_or(""));
        if (dse.action_server_id.empty()) {
            dse.action_server_id = meta.get("mcpServerId").as_string_or("");
        }
    }
    if (dse.action_name.empty()) {
        dse.action_name = data.get("toolName").as_string_or("");
    }
    if (dse.action_inputs_json.empty() && data.contains("inputs") && data.get("inputs").is_object()) {
        dse.action_inputs_json = data.get("inputs").dump();
    }
    if (dse.type == "conversation_title") {
        dse.conversation_title = data.get("title").as_string_or("");
    }
    if (dse.type == "tool_notification" && data.get("notification").is_object()) {
        dse.action_display_label = data.get("notification").get("message").as_string_or(
            data.get("notification").get("description").as_string_or(""));
    }
    if (dse.type == "tool_ask_user_question" && data.get("question").is_object()) {
        const Json& q = data.get("question");
        UserQuestionPayload qp;
        qp.question = q.get("question").as_string_or("");
        qp.context = q.get("context").as_string_or("");
        qp.multi_select = q.get("multiSelect").as_bool(false);
        if (q.get("options").is_array()) {
            for (const auto& opt : q.get("options").as_array()) {
                if (!opt.is_object()) continue;
                UserQuestionOption uo;
                uo.label = opt.get("label").as_string_or("");
                uo.description = opt.get("description").as_string_or("");
                if (!uo.label.empty()) qp.options.push_back(std::move(uo));
            }
        }
        dse.question = std::move(qp);
    }
    if (dse.type == "tool_personal_auth_required" && data.get("authError").is_object()) {
        const Json& ae = data.get("authError");
        PersonalAuthErrorInfo pa;
        pa.mcp_server_id = ae.get("mcpServerId").as_string_or("");
        pa.provider = ae.get("provider").as_string_or("");
        pa.scope = ae.get("scope").as_string_or("");
        pa.tool_name = ae.get("toolName").as_string_or("");
        pa.message = ae.get("message").as_string_or("");
        pa.mcp_server_display_name = dse.action_server_name.empty() ? pa.provider : dse.action_server_name;
        dse.personal_auth = std::move(pa);
    }
    if (data.get("error").is_object()) {
        dse.error_code = data.get("error").get("code").as_string_or("");
        dse.error_message = data.get("error").get("message").as_string_or("");
    }
    return dse;
}

}  // namespace

Json ModelSelection::to_json() const {
    Json obj = Json::object();
    obj.set("providerId", provider_id);
    obj.set("modelId", model_id);
    if (!reasoning_effort.empty()) {
        obj.set("reasoningEffort", reasoning_effort);
    }
    return obj;
}

DustApiClient::DustApiClient(AppConfig config) : config_(std::move(config)) {}

void DustApiClient::update_config(const AppConfig& config) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    config_ = config;
}

AppConfig DustApiClient::config() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return config_;
}

void DustApiClient::set_token_refresh_callback(TokenRefreshCallback cb) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    token_refresh_cb_ = std::move(cb);
}

bool DustApiClient::ensure_fresh_token(std::string* error_out) const {
    AppConfig snap = config();
    if (snap.auth_mode != AuthMode::OAuthToken || snap.refresh_token.empty()) {
        return true;
    }
    if (snap.token_expires_at > 0 && current_epoch_sec() + 30 < snap.token_expires_at) {
        return true;
    }
    if (snap.token_expires_at == 0 && !snap.access_token.empty()) {
        JwtClaims claims = extract_jwt_claims(snap.access_token);
        if (claims.valid && claims.exp > 0) {
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                config_.token_expires_at = claims.exp;
            }
            if (current_epoch_sec() + 30 < claims.exp) {
                return true;
            }
        } else {
            return true;
        }
    }
    return force_refresh_token(error_out);
}

bool DustApiClient::force_refresh_token(std::string* error_out) const {
    AppConfig snap = config();
    if (snap.auth_mode != AuthMode::OAuthToken || snap.refresh_token.empty()) {
        if (error_out) *error_out = "No OAuth refresh token configured";
        return false;
    }
    OAuthTokenResult ref = oauth_refresh_tokens(http_, snap.refresh_token, snap.effective_workos_base_url());
    if (!ref.ok()) {
        if (error_out) *error_out = ref.error;
        return false;
    }
    TokenRefreshCallback cb;
    AppConfig updated;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        config_.access_token = ref.access_token;
        if (!ref.refresh_token.empty()) config_.refresh_token = ref.refresh_token;
        config_.token_expires_at = ref.expires_at;
        if (!ref.region.empty() && config_.custom_api_url.empty()) {
            config_.region = ref.region;
        }
        updated = config_;
        cb = token_refresh_cb_;
    }
    if (cb) {
        cb(updated);
    }
    return true;
}

HttpRequest DustApiClient::make_request(const std::string& method, const std::string& path,
                                        const std::string& body) const {
    AppConfig snap = config();
    HttpRequest req;
    req.method = method;
    req.url = snap.api_base_url() + path;
    req.headers["Authorization"] = "Bearer " + snap.access_token;
    req.headers["Accept"] = "application/json";
    req.headers["User-Agent"] = "DustCode Desktop/2.6.0";
    if (!body.empty()) {
        req.headers["Content-Type"] = "application/json";
        req.body = body;
    }
    return req;
}

HttpResponse DustApiClient::execute_with_auth_retry(const std::string& method,
                                                    const std::string& path,
                                                    const std::string& body) const {
    ensure_fresh_token();
    HttpResponse resp = http_.request(make_request(method, path, body));
    if (resp.status_code == 401) {
        AppConfig snap = config();
        if (snap.auth_mode == AuthMode::OAuthToken && !snap.refresh_token.empty()) {
            if (force_refresh_token()) {
                resp = http_.request(make_request(method, path, body));
            }
        }
    }
    // Automatic bounded retry for transient 429/5xx/connection drops on idempotent GET requests
    if (method == "GET" && !resp.ok() && !resp.cancelled) {
        static constexpr int kRetryMs[] = {200, 500};
        for (int attempt = 0; attempt < 2; ++attempt) {
            bool transient = (resp.status_code == 0 || resp.status_code == 429 ||
                              resp.status_code == 502 || resp.status_code == 503 || resp.status_code == 504);
            if (!transient) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(kRetryMs[attempt]));
            resp = http_.request(make_request(method, path, body));
            if (resp.ok() || resp.cancelled) break;
        }
    }
    return resp;
}

Json DustApiClient::build_context(const std::vector<std::string>& client_mcp_server_ids) const {
    AppConfig snap = config();
    Json ctx = Json::object();
    // Dust public API v1 Context schema requires only `username` and `timezone`.
    // Do NOT send `origin`: Dust rejects non-allowlisted origins with HTTP 400
    // ("This origin is not allowed. Remove the origin from the context property.").
    ctx.set("username", snap.username.empty() ? "dustcode_user" : snap.username);
    ctx.set("timezone", snap.timezone.empty() ? "UTC" : snap.timezone);
    if (!snap.user_full_name.empty()) ctx.set("fullName", snap.user_full_name);
    if (!snap.user_email.empty()) ctx.set("email", snap.user_email);
    if (!client_mcp_server_ids.empty()) {
        Json ids = Json::array();
        for (const auto& id : client_mcp_server_ids) {
            if (!id.empty()) ids.push_back(id);
        }
        if (!ids.empty()) {
            ctx.set("clientSideMCPServerIds", std::move(ids));
        }
    }
    return ctx;
}

std::string DustApiClient::extract_api_error(const HttpResponse& resp) const {
    if (resp.cancelled) return "Request cancelled";
    if (!resp.error.empty()) return resp.error;
    std::string hint;
    if (resp.status_code == 401) hint = " (session expired; open Account -> Sign in again)";
    else if (resp.status_code == 403) hint = " (check workspace/Pod permissions)";
    else if (resp.status_code == 429) hint = " (rate limited; wait briefly and retry)";
    else if (resp.status_code >= 500) hint = " (Dust service temporarily unavailable)";

    auto parsed = Json::parse(resp.body);
    if (parsed && parsed->is_object()) {
        const Json& err = parsed->get("error");
        if (err.is_object()) {
            std::string type = err.get("type").as_string_or("");
            std::string msg = err.get("message").as_string_or("");
            if (!msg.empty()) {
                return "HTTP " + std::to_string(resp.status_code) +
                       (type.empty() ? "" : " (" + type + ")") + ": " + msg + hint;
            }
        }
        if (parsed->contains("message") && parsed->get("message").is_string()) {
            return "HTTP " + std::to_string(resp.status_code) + ": " + parsed->get("message").as_string() + hint;
        }
    }
    std::string snippet = resp.body.substr(0, 300);
    return "HTTP " + std::to_string(resp.status_code) + (snippet.empty() ? "" : ": " + snippet) + hint;
}

DustApiResult DustApiClient::get_me(UserProfile& out_user) const {
    DustApiResult res;
    out_user = UserProfile{};
    HttpResponse resp = execute_with_auth_retry("GET", "/api/v1/me");
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from /api/v1/me: " + parse_err;
        return res;
    }
    const Json& u = parsed->contains("user") && parsed->get("user").is_object()
                        ? parsed->get("user")
                        : *parsed;
    out_user.sid = u.get("sId").as_string_or("");
    out_user.username = u.get("username").as_string_or("");
    out_user.email = u.get("email").as_string_or("");
    out_user.first_name = u.get("firstName").as_string_or("");
    out_user.last_name = u.get("lastName").as_string_or("");
    out_user.full_name = u.get("fullName").as_string_or("");
    out_user.image = u.get("image").as_string_or("");
    out_user.selected_workspace = u.get("selectedWorkspace").as_string_or("");
    const Json& ws_arr = u.get("workspaces");
    if (ws_arr.is_array()) {
        for (const auto& ws : ws_arr.as_array()) {
            if (!ws.is_object()) continue;
            WorkspaceInfo wi;
            wi.sid = ws.get("sId").as_string_or("");
            wi.name = ws.get("name").as_string_or(wi.sid);
            wi.role = ws.get("role").as_string_or("user");
            if (!wi.sid.empty()) out_user.workspaces.push_back(std::move(wi));
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::list_agents(std::vector<AgentInfo>& out_agents, const std::string& view) const {
    DustApiResult res;
    out_agents.clear();
    AppConfig snap = config();
    std::string effective_view = view;
    if (effective_view.empty()) {
        effective_view = (snap.auth_mode == AuthMode::OAuthToken) ? "list" : "all";
    }

    auto fetch_view = [&](const std::string& v) -> HttpResponse {
        std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/assistant/agent_configurations";
        if (!v.empty()) {
            path += "?view=" + url_encode(v);
        }
        return execute_with_auth_retry("GET", path);
    };

    HttpResponse resp = fetch_view(effective_view);
    if (!resp.ok() && (resp.status_code == 400 || resp.status_code == 401) && effective_view == "list") {
        resp = fetch_view("all");
    }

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
            info.picture_url = item.get("pictureUrl").as_string_or("");
            info.user_favorite = item.get("userFavorite").as_bool(false);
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

DustApiResult DustApiClient::list_conversations(std::vector<ConversationSummary>& out_convs) const {
    DustApiResult res;
    out_convs.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/assistant/conversations";
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from list_conversations: " + parse_err;
        return res;
    }
    const Json& arr = parsed->get("conversations");
    if (arr.is_array()) {
        for (const auto& c : arr.as_array()) {
            if (!c.is_object()) continue;
            std::string vis = c.get("visibility").as_string_or("");
            if (vis == "deleted") continue;
            ConversationSummary cs;
            cs.sid = c.get("sId").as_string_or("");
            cs.title = c.get("title").as_string_or("Untitled conversation");
            if (cs.title.empty()) cs.title = "Untitled conversation";
            cs.visibility = vis;
            cs.space_id = c.get("spaceId").as_string_or("");
            cs.created = c.get("created").as_int(0);
            cs.updated = c.get("updated").as_int(cs.created);
            if (!cs.sid.empty()) out_convs.push_back(std::move(cs));
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::get_conversation(const std::string& conversation_id,
                                              std::string& out_title,
                                              std::vector<ConversationMessageRecord>& out_messages) const {
    DustApiResult res;
    out_title.clear();
    out_messages.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id);
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from get_conversation: " + parse_err;
        return res;
    }
    const Json& conv = parsed->get("conversation");
    out_title = conv.get("title").as_string_or("Untitled conversation");
    const Json& groups = conv.get("content");
    if (groups.is_array()) {
        for (const auto& group : groups.as_array()) {
            if (!group.is_array() || group.empty()) continue;
            const Json& m = group.at_index(group.size() - 1);
            if (!m.is_object()) continue;
            std::string mtype = m.get("type").as_string_or("");
            if (mtype != "user_message" && mtype != "human" && mtype != "agent_message" && mtype != "content_fragment") {
                continue;
            }
            ConversationMessageRecord rec;
            rec.sid = m.get("sId").as_string_or("");
            rec.parent_message_id = m.get("parentMessageId").as_string_or("");
            rec.type = (mtype == "human") ? "user_message" : mtype;
            rec.content = m.get("content").as_string_or("");
            rec.status = m.get("status").as_string_or("");
            rec.created = m.get("created").as_int(0);
            if (rec.type == "user_message") {
                if (m.get("user").is_object()) {
                    rec.author_name = m.get("user").get("fullName").as_string_or(
                        m.get("user").get("firstName").as_string_or("You"));
                } else {
                    rec.author_name = m.get("context").get("username").as_string_or("You");
                }
            } else if (rec.type == "agent_message") {
                const Json& cfg_obj = m.get("configuration");
                if (cfg_obj.is_object()) {
                    rec.author_name = cfg_obj.get("name").as_string_or("Agent");
                    rec.agent_sid = cfg_obj.get("sId").as_string_or("");
                } else {
                    rec.author_name = "Agent";
                }
                const Json& acts = m.get("actions");
                if (acts.is_array()) {
                    for (const auto& act : acts.as_array()) {
                        if (!act.is_object()) continue;
                        std::string aname = act.get("functionCallName").as_string_or(
                            act.get("type").as_string_or("tool"));
                        rec.tool_summaries.push_back(aname);
                    }
                }
            } else if (rec.type == "content_fragment") {
                rec.author_name = "Attachment";
                rec.content = m.get("title").as_string_or("Attached file");
            }
            out_messages.push_back(std::move(rec));
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::update_conversation_title(const std::string& conversation_id,
                                                       const std::string& title) const {
    DustApiResult res;
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("title", title);
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id);
    HttpResponse resp = execute_with_auth_retry("PATCH", path, payload.dump());
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

DustApiResult DustApiClient::create_conversation(const std::string& content,
                                                 const std::string& agent_sid,
                                                 const std::vector<std::string>& client_mcp_server_ids,
                                                 ConversationRef& out_ref,
                                                 const std::string& title,
                                                 const std::optional<ModelSelection>& model_selection,
                                                 const std::string& space_id,
                                                 const std::vector<UploadedFileInfo>& attachments) const {
    DustApiResult res;
    AppConfig snap = config();
    Json payload = Json::object();
    if (!title.empty()) {
        payload.set("title", title);
    }
    if (!space_id.empty()) {
        payload.set("spaceId", space_id);
    }
    payload.set("visibility", "unlisted");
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
    if (model_selection.has_value() && model_selection->is_set()) {
        msg.set("modelSelection", model_selection->to_json());
    }
    payload.set("message", std::move(msg));

    if (!attachments.empty()) {
        Json frags = Json::array();
        for (const auto& att : attachments) {
            if (att.sid.empty()) continue;
            Json cf = Json::object();
            cf.set("title", att.filename.empty() ? att.sid : att.filename);
            cf.set("fileId", att.sid);
            cf.set("context", build_context({}));
            frags.push_back(std::move(cf));
        }
        if (!frags.empty()) {
            payload.set("contentFragments", std::move(frags));
        }
    }

    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/assistant/conversations";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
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

    if (conv.get("content").is_array()) {
        for (const auto& group : conv.get("content").as_array()) {
            if (!group.is_array() || group.empty()) continue;
            const Json& m = group.at_index(group.size() - 1);
            if (!m.is_object()) continue;
            std::string t = m.get("type").as_string_or("");
            std::string sid = m.get("sId").as_string_or("");
            std::string parent_id = m.get("parentMessageId").as_string_or("");
            if (out_ref.user_message_id.empty() && (t == "user_message" || t == "human")) {
                out_ref.user_message_id = sid;
            } else if (t == "agent_message") {
                if (out_ref.agent_message_id.empty() ||
                    (!out_ref.user_message_id.empty() && parent_id == out_ref.user_message_id)) {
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

DustApiResult DustApiClient::post_content_fragment(const std::string& conversation_id,
                                                   const UploadedFileInfo& attachment) const {
    DustApiResult res;
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("title", attachment.filename.empty() ? attachment.sid : attachment.filename);
    payload.set("fileId", attachment.sid);
    payload.set("context", build_context({}));

    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) + "/content_fragments";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    if (auto p = Json::parse(resp.body)) res.data = std::move(*p);
    return res;
}

DustApiResult DustApiClient::post_message(const std::string& conversation_id,
                                          const std::string& content,
                                          const std::string& agent_sid,
                                          const std::vector<std::string>& client_mcp_server_ids,
                                          ConversationRef& out_ref,
                                          const std::optional<ModelSelection>& model_selection) const {
    DustApiResult res;
    AppConfig snap = config();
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
    if (model_selection.has_value() && model_selection->is_set()) {
        payload.set("modelSelection", model_selection->to_json());
    }

    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) + "/messages";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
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

DustApiResult DustApiClient::resolve_agent_message_id(const std::string& conversation_id,
                                                      const std::string& parent_user_message_id,
                                                      std::string& out_agent_message_id,
                                                      std::atomic<bool>* cancel_flag) const {
    out_agent_message_id.clear();

    auto find_in_conv = [&]() -> DustApiResult {
        std::string title;
        std::vector<ConversationMessageRecord> msgs;
        DustApiResult cr = get_conversation(conversation_id, title, msgs);
        if (!cr.ok) return cr;
        // Prefer exact parentMessageId match; fall back to newest agent_message
        for (auto it = msgs.rbegin(); it != msgs.rend(); ++it) {
            if (it->type == "agent_message" && !it->sid.empty()) {
                if (!parent_user_message_id.empty() && it->parent_message_id == parent_user_message_id) {
                    out_agent_message_id = it->sid;
                    return cr;
                }
            }
        }
        if (parent_user_message_id.empty()) {
            for (auto it = msgs.rbegin(); it != msgs.rend(); ++it) {
                if (it->type == "agent_message" && !it->sid.empty()) {
                    out_agent_message_id = it->sid;
                    return cr;
                }
            }
        }
        return cr;
    };

    // Immediate lookup first (Dust usually creates the agent_message synchronously)
    DustApiResult first = find_in_conv();
    if (!out_agent_message_id.empty()) {
        first.ok = true;
        return first;
    }

    // Wait briefly for agent_message_new / user_message_promoted on conversation events, then re-fetch
    std::string conv_cursor;
    stream_conversation_events(
        conversation_id,
        conv_cursor,
        [&](const DustStreamEvent& ev) -> bool {
            if (ev.type == "agent_message_new" && !ev.message_id.empty()) {
                std::string parent_id = ev.raw_data.get("message").get("parentMessageId").as_string_or("");
                if (parent_user_message_id.empty() || parent_id.empty() || parent_id == parent_user_message_id) {
                    out_agent_message_id = ev.message_id;
                    return false;
                }
            }
            if ((ev.type == "user_message_new" || ev.type == "user_message_promoted") &&
                !parent_user_message_id.empty() && ev.message_id == parent_user_message_id) {
                return false;
            }
            return true;
        },
        cancel_flag,
        2);

    if (!out_agent_message_id.empty()) {
        DustApiResult ok_res;
        ok_res.ok = true;
        return ok_res;
    }

    // Final poll up to 5 times with short sleep
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) break;
        DustApiResult r = find_in_conv();
        if (!out_agent_message_id.empty()) {
            r.ok = true;
            return r;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    DustApiResult err_res;
    err_res.ok = false;
    err_res.error = "Agent message did not appear for conversation " + conversation_id;
    return err_res;
}

DustApiResult DustApiClient::stream_sse_path(
    const std::string& base_path,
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

        ensure_fresh_token();
        AppConfig snap = config();
        std::string path = base_path;
        if (!last_event_id.empty()) {
            path += (path.find('?') == std::string::npos ? "?lastEventId=" : "&lastEventId=") +
                    url_encode(last_event_id);
        }

        HttpRequest req = make_request("GET", path);
        req.headers["Accept"] = "text/event-stream";
        req.headers["Cache-Control"] = "no-cache";
        req.headers["Accept-Encoding"] = "identity";
        req.read_timeout_ms = 90000;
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
                return true;
            }
            DustStreamEvent dse = parse_stream_event(*parsed, ev.id, ev.event);
            if (!dse.event_id.empty()) {
                last_event_id = dse.event_id;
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
        if (resp.status_code == 401 && snap.auth_mode == AuthMode::OAuthToken && !snap.refresh_token.empty()) {
            if (force_refresh_token()) {
                ++reconnects;
                continue;
            }
        }
        if (resp.status_code >= 200 && resp.status_code < 300 && resp.timed_out) {
            ++reconnects;
            continue;
        }
        if (!resp.ok()) {
            res.error = extract_api_error(resp);
            return res;
        }
        if (saw_done_frame) {
            ++reconnects;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }
        res.ok = true;
        return res;
    }

    res.ok = false;
    res.error = "SSE stream exceeded maximum reconnect attempts";
    return res;
}

DustApiResult DustApiClient::stream_agent_message_events(
    const std::string& conversation_id,
    const std::string& agent_message_id,
    std::string& last_event_id,
    const std::function<bool(const DustStreamEvent&)>& on_event,
    std::atomic<bool>* cancel_flag,
    int max_reconnects) const {
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) +
                       "/messages/" + url_encode(agent_message_id) + "/events";
    return stream_sse_path(path, last_event_id, on_event, cancel_flag, max_reconnects);
}

DustApiResult DustApiClient::stream_conversation_events(
    const std::string& conversation_id,
    std::string& last_event_id,
    const std::function<bool(const DustStreamEvent&)>& on_event,
    std::atomic<bool>* cancel_flag,
    int max_reconnects) const {
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) + "/events";
    return stream_sse_path(path, last_event_id, on_event, cancel_flag, max_reconnects);
}

DustApiResult DustApiClient::validate_action(const std::string& conversation_id,
                                             const std::string& message_id,
                                             const std::string& action_id,
                                             bool approved) const {
    return validate_action_decision(conversation_id, message_id, action_id,
                                    approved ? "approved" : "rejected");
}

DustApiResult DustApiClient::validate_action_decision(const std::string& conversation_id,
                                                      const std::string& message_id,
                                                      const std::string& action_id,
                                                      const std::string& decision) const {
    DustApiResult res;
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("actionId", action_id);
    payload.set("approved", decision);

    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) +
                       "/messages/" + url_encode(message_id) + "/validate-action";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    if (auto p = Json::parse(resp.body)) res.data = std::move(*p);
    return res;
}

DustApiResult DustApiClient::answer_user_question(const std::string& conversation_id,
                                                  const std::string& message_id,
                                                  const std::string& action_id,
                                                  const std::vector<int>& selected_options,
                                                  const std::string& custom_response) const {
    DustApiResult res;
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("actionId", action_id);
    Json ans = Json::object();
    Json opts = Json::array();
    for (int idx : selected_options) opts.push_back(idx);
    ans.set("selectedOptions", std::move(opts));
    if (!custom_response.empty()) {
        ans.set("customResponse", custom_response);
    }
    payload.set("answer", std::move(ans));

    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) +
                       "/messages/" + url_encode(message_id) + "/answer-question";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    if (auto p = Json::parse(resp.body)) res.data = std::move(*p);
    return res;
}

DustApiResult DustApiClient::retry_message(const std::string& conversation_id,
                                           const std::string& message_id,
                                           bool blocked_only) const {
    DustApiResult res;
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) +
                       "/messages/" + url_encode(message_id) + "/retry";
    if (blocked_only) {
        path += "?blocked_only=true";
    }
    HttpResponse resp = execute_with_auth_retry("POST", path, "{}");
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
    AppConfig snap = config();
    Json payload = Json::object();
    Json ids = Json::array();
    for (const auto& id : message_ids) ids.push_back(id);
    payload.set("messageIds", std::move(ids));

    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/assistant/conversations/" + url_encode(conversation_id) + "/cancel";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

DustApiResult DustApiClient::list_spaces(std::vector<SpaceInfo>& out_spaces, bool include_projects) const {
    DustApiResult res;
    out_spaces.clear();
    AppConfig snap = config();
    std::string base = "/api/v1/w/" + url_encode(snap.workspace_id) + "/spaces";

    auto parse_into = [&](const std::string& body, std::vector<SpaceInfo>& dest, Json* data_out, std::string& perr) -> bool {
        auto parsed = Json::parse(body, &perr);
        if (!parsed || !parsed->is_object()) return false;
        const Json& arr = parsed->get("spaces");
        if (arr.is_array()) {
            for (const auto& s : arr.as_array()) {
                if (!s.is_object()) continue;
                SpaceInfo si;
                si.sid = s.get("sId").as_string_or("");
                si.name = s.get("name").as_string_or(si.sid);
                si.kind = s.get("kind").as_string_or("regular");
                si.is_restricted = s.get("isRestricted").as_bool(false);
                if (si.sid.empty()) continue;
                bool dup = false;
                for (const auto& ex : dest) {
                    if (ex.sid == si.sid) { dup = true; break; }
                }
                if (!dup) dest.push_back(std::move(si));
            }
        }
        if (data_out) *data_out = std::move(*parsed);
        return true;
    };

    std::vector<std::string> attempts;
    if (include_projects) {
        attempts.push_back(base + "?kinds=system,global,regular,project");
        attempts.push_back(base + "?kinds=global,regular,project");
        attempts.push_back(base + "?kinds=project");
    } else {
        attempts.push_back(base);
    }

    HttpResponse last_resp;
    bool got_ok = false;
    for (size_t i = 0; i < attempts.size(); ++i) {
        HttpResponse resp = execute_with_auth_retry("GET", attempts[i]);
        last_resp = resp;
        res.status_code = resp.status_code;
        if (resp.ok()) {
            std::string perr;
            if (!parse_into(resp.body, out_spaces, &res.data, perr)) {
                res.error = "Invalid JSON from list_spaces: " + perr;
                return res;
            }
            got_ok = true;
            // If we had to fall back to ?kinds=project only, also merge default non-project spaces.
            if (include_projects && i == 2) {
                HttpResponse def_resp = execute_with_auth_retry("GET", base);
                if (def_resp.ok()) {
                    std::string ignore_err;
                    parse_into(def_resp.body, out_spaces, nullptr, ignore_err);
                }
            }
            break;
        }
        // Only fall back when the server rejected the kinds parameter (400/403)
        if (resp.status_code != 400 && resp.status_code != 403) {
            break;
        }
    }

    if (!got_ok) {
        res.error = extract_api_error(last_resp);
        return res;
    }

    if (include_projects) {
        bool has_project = false;
        for (const auto& sp : out_spaces) {
            if (sp.kind == "project") {
                has_project = true;
                break;
            }
        }
        // Fallback 1: check /api/v1/w/{wId}/pods/export?format=json when available
        if (!has_project) {
            HttpResponse exp_resp = execute_with_auth_retry(
                "GET", "/api/v1/w/" + url_encode(snap.workspace_id) + "/pods/export?format=json");
            if (exp_resp.ok()) {
                if (auto exp_json = Json::parse(exp_resp.body); exp_json && exp_json->is_object()) {
                    const Json& pods_arr = exp_json->get("pods");
                    if (pods_arr.is_array()) {
                        for (const auto& pod : pods_arr.as_array()) {
                            if (!pod.is_object()) continue;
                            std::string st = pod.get("status").as_string_or("active");
                            if (st == "archived" || st == "deleted") continue;
                            SpaceInfo si;
                            si.sid = pod.get("podId").as_string_or(pod.get("sId").as_string_or(""));
                            si.name = pod.get("name").as_string_or(si.sid);
                            si.kind = "project";
                            si.is_restricted = (pod.get("access").as_string_or("restricted") == "restricted");
                            if (si.sid.empty()) continue;
                            bool dup = false;
                            for (const auto& ex : out_spaces) {
                                if (ex.sid == si.sid) { dup = true; break; }
                            }
                            if (!dup) out_spaces.push_back(std::move(si));
                        }
                    }
                }
            }
        }
    }

    res.ok = true;
    return res;
}

DustApiResult DustApiClient::get_space_metadata(const std::string& space_id, PodMetadata& out_meta) const {
    DustApiResult res;
    out_meta = PodMetadata{};
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/spaces/" + url_encode(space_id) + "/project_metadata";
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    auto parsed = Json::parse(resp.body);
    if (parsed && parsed->is_object() && parsed->get("metadata").is_object()) {
        const Json& md = parsed->get("metadata");
        out_meta.description = md.get("description").as_string_or("");
        out_meta.archived = !md.get("archivedAt").is_null() && !md.get("archivedAt").as_string_or("").empty();
    }
    res.ok = true;
    if (parsed) res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::list_space_conversations(const std::string& space_id,
                                                      std::vector<ConversationSummary>& out_convs,
                                                      int limit) const {
    DustApiResult res;
    out_convs.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/spaces/" + url_encode(space_id) + "/conversations";
    if (limit > 0) {
        path += "?limit=" + std::to_string(limit);
    }
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    auto parsed = Json::parse(resp.body);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from list_space_conversations";
        return res;
    }
    const Json& arr = parsed->get("conversations");
    if (arr.is_array()) {
        for (const auto& c : arr.as_array()) {
            if (!c.is_object()) continue;
            std::string vis = c.get("visibility").as_string_or("");
            if (vis == "deleted") continue;
            ConversationSummary cs;
            cs.sid = c.get("sId").as_string_or("");
            cs.title = c.get("title").as_string_or("Untitled conversation");
            if (cs.title.empty()) cs.title = "Untitled conversation";
            cs.visibility = vis;
            cs.space_id = space_id;
            cs.created = c.get("created").as_int(0);
            cs.updated = c.get("updated").as_int(cs.created);
            if (!cs.sid.empty()) out_convs.push_back(std::move(cs));
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::list_space_project_files(const std::string& space_id,
                                                      std::vector<PodFileEntry>& out_files) const {
    DustApiResult res;
    out_files.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/spaces/" + url_encode(space_id) + "/project_files?fields=metadata";
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (resp.ok()) {
        auto parsed = Json::parse(resp.body);
        if (parsed && parsed->is_object() && parsed->get("files").is_array()) {
            for (const auto& f : parsed->get("files").as_array()) {
                if (!f.is_object()) continue;
                PodFileEntry e;
                e.is_directory = f.get("isDirectory").as_bool(false);
                e.file_name = f.get("fileName").as_string_or("");
                e.path = f.get("path").as_string_or(e.file_name);
                e.size_bytes = f.get("sizeBytes").as_int(0);
                e.content_type = f.get("contentType").as_string_or("");
                e.file_id = f.get("fileId").as_string_or("");
                if (!e.path.empty()) out_files.push_back(std::move(e));
            }
            res.ok = true;
            res.data = std::move(*parsed);
            return res;
        }
    }

    // Fallback to public /pods/{podId}/files endpoint
    std::vector<std::string> rel_paths;
    DustApiResult fb = list_pod_files(space_id, rel_paths);
    if (!fb.ok) {
        res.error = !resp.ok() ? extract_api_error(resp) : fb.error;
        return res;
    }
    for (const auto& rel : rel_paths) {
        PodFileEntry e;
        e.path = rel;
        size_t sl = rel.rfind('/');
        e.file_name = (sl == std::string::npos) ? rel : rel.substr(sl + 1);
        out_files.push_back(std::move(e));
    }
    res.ok = true;
    res.status_code = fb.status_code;
    return res;
}

DustApiResult DustApiClient::list_mcp_server_views(const std::string& space_id,
                                                   std::vector<McpServerViewInfo>& out_views,
                                                   bool include_auto) const {
    DustApiResult res;
    out_views.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/spaces/" + url_encode(space_id) +
                       "/mcp_server_views?includeAuto=" + (include_auto ? "true" : "false");
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    std::string parse_err;
    auto parsed = Json::parse(resp.body, &parse_err);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from list_mcp_server_views: " + parse_err;
        return res;
    }
    const Json& arr = parsed->contains("serverViews") ? parsed->get("serverViews") : parsed->get("spaces");
    if (arr.is_array()) {
        for (const auto& item : arr.as_array()) {
            if (!item.is_object()) continue;
            McpServerViewInfo v;
            v.sid = item.get("sId").as_string_or("");
            v.space_id = item.get("spaceId").as_string_or(space_id);
            v.server_type = item.get("serverType").as_string_or("internal");
            const Json& srv = item.get("server");
            if (srv.is_object()) {
                v.server_name = srv.get("name").as_string_or("");
                v.name = item.get("name").as_string_or(v.server_name);
                v.description = item.get("description").as_string_or(srv.get("description").as_string_or(""));
                v.icon = srv.get("icon").as_string_or("");
                if (srv.get("authorization").is_object()) {
                    v.auth_provider = srv.get("authorization").get("provider").as_string_or("");
                }
                if (srv.get("tools").is_array()) {
                    for (const auto& t : srv.get("tools").as_array()) {
                        if (!t.is_object()) continue;
                        McpToolBrief tb;
                        tb.name = t.get("name").as_string_or("");
                        tb.description = t.get("description").as_string_or("");
                        tb.read_only = t.get("readOnlyHint").as_bool(false);
                        if (!tb.name.empty()) v.tools.push_back(std::move(tb));
                    }
                }
            } else {
                v.name = item.get("name").as_string_or(v.sid);
                v.description = item.get("description").as_string_or("");
            }
            if (!v.sid.empty()) out_views.push_back(std::move(v));
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::list_skills(std::vector<SkillInfo>& out_skills) const {
    DustApiResult res;
    out_skills.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/skills";
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    auto parsed = Json::parse(resp.body);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from list_skills";
        return res;
    }
    const Json& arr = parsed->get("skills");
    if (arr.is_array()) {
        for (const auto& sk : arr.as_array()) {
            if (!sk.is_object()) continue;
            SkillInfo info;
            info.sid = sk.get("sId").as_string_or("");
            info.name = sk.get("name").as_string_or("");
            info.description = sk.get("userFacingDescription").as_string_or(
                sk.get("agentFacingDescription").as_string_or(""));
            info.status = sk.get("status").as_string_or("active");
            info.availability = sk.get("availability").as_string_or("");
            if (!info.sid.empty()) out_skills.push_back(std::move(info));
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::list_pod_files(const std::string& pod_id, std::vector<std::string>& out_files) const {
    DustApiResult res;
    out_files.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/pods/" + url_encode(pod_id) + "/files";
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    auto parsed = Json::parse(resp.body);
    if (!parsed || !parsed->is_object()) {
        res.error = "Invalid JSON from list_pod_files";
        return res;
    }
    if (parsed->get("files").is_array()) {
        for (const auto& item : parsed->get("files").as_array()) {
            if (item.is_string()) out_files.push_back(item.as_string());
        }
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

DustApiResult DustApiClient::upload_pod_file(const std::string& pod_id,
                                             const std::filesystem::path& local_file,
                                             const std::string& pod_relative_path,
                                             std::string* out_file_id) const {
    DustApiResult res;
    std::error_code ec;
    if (!std::filesystem::exists(local_file, ec) || !std::filesystem::is_regular_file(local_file, ec)) {
        res.error = "Local file not found: " + local_file.string();
        return res;
    }
    auto fsize = std::filesystem::file_size(local_file, ec);
    if (ec || fsize > 16u * 1024u * 1024u) {
        res.error = "File unreadable or exceeds 16 MB limit";
        return res;
    }
    std::ifstream ifs(local_file, std::ios::binary);
    if (!ifs) {
        res.error = "Cannot open file: " + local_file.string();
        return res;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string bytes = ss.str();

    std::string rel = pod_relative_path.empty() ? local_file.filename().string() : pod_relative_path;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());

    ensure_fresh_token();
    AppConfig snap = config();
    HttpRequest req;
    req.method = "POST";
    req.url = snap.api_base_url() + "/api/v1/w/" + url_encode(snap.workspace_id) +
              "/pods/" + url_encode(pod_id) + "/files/" + encode_path_segments(rel);
    req.headers["Authorization"] = "Bearer " + snap.access_token;
    req.headers["Content-Type"] = detect_mime_type(local_file);
    req.headers["Accept"] = "application/json";
    req.body = std::move(bytes);

    HttpResponse resp = http_.request(req);
    if (resp.status_code == 401 && snap.auth_mode == AuthMode::OAuthToken && !snap.refresh_token.empty()) {
        if (force_refresh_token()) {
            req.headers["Authorization"] = "Bearer " + config().access_token;
            resp = http_.request(req);
        }
    }
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    if (auto p = Json::parse(resp.body)) {
        if (out_file_id && p->is_object() && p->get("file").is_object()) {
            *out_file_id = p->get("file").get("sId").as_string_or("");
        }
        res.data = std::move(*p);
    }
    return res;
}

DustApiResult DustApiClient::download_file(const std::string& file_id, std::string& out_content) const {
    DustApiResult res;
    out_content.clear();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/files/" + url_encode(file_id) + "?action=download";
    HttpResponse resp = execute_with_auth_retry("GET", path);
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    out_content = std::move(resp.body);
    res.ok = true;
    return res;
}

DustApiResult DustApiClient::upload_file(const std::filesystem::path& file_path,
                                         const std::string& content_type,
                                         UploadedFileInfo& out_info,
                                         const std::string& conversation_id) const {
    DustApiResult res;
    out_info = UploadedFileInfo{};
    std::error_code ec;
    if (!std::filesystem::exists(file_path, ec) || !std::filesystem::is_regular_file(file_path, ec)) {
        res.error = "File does not exist: " + file_path.string();
        return res;
    }
    auto fsize = std::filesystem::file_size(file_path, ec);
    if (ec || fsize > 16u * 1024u * 1024u) {
        res.error = "File unreadable or exceeds 16 MB upload limit";
        return res;
    }
    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs) {
        res.error = "Failed to open file: " + file_path.string();
        return res;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string bytes = ss.str();

    std::string fname = file_path.filename().string();
    std::string mime = content_type.empty() ? detect_mime_type(file_path) : content_type;

    Json payload = Json::object();
    payload.set("contentType", mime);
    payload.set("fileName", fname);
    payload.set("fileSize", static_cast<int64_t>(bytes.size()));
    payload.set("useCase", "conversation");
    if (!conversation_id.empty()) {
        Json meta = Json::object();
        meta.set("conversationId", conversation_id);
        payload.set("useCaseMetadata", std::move(meta));
    }

    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/files";
    HttpResponse init_resp = execute_with_auth_retry("POST", path, payload.dump());
    res.status_code = init_resp.status_code;
    if (!init_resp.ok()) {
        res.error = extract_api_error(init_resp);
        return res;
    }
    auto parsed = Json::parse(init_resp.body);
    if (!parsed || !parsed->is_object() || !parsed->get("file").is_object()) {
        res.error = "Invalid JSON from /files upload init";
        return res;
    }
    const Json& fobj = parsed->get("file");
    out_info.sid = fobj.get("sId").as_string_or("");
    out_info.upload_url = fobj.get("uploadUrl").as_string_or("");
    out_info.filename = fname;
    out_info.content_type = mime;
    out_info.size = static_cast<int64_t>(bytes.size());
    if (out_info.sid.empty() || out_info.upload_url.empty()) {
        res.error = "Upload init response missing sId or uploadUrl";
        return res;
    }

    std::string boundary;
    std::string mp_body = build_multipart_file_body("file", fname, mime, bytes, boundary);
    HttpRequest up_req;
    up_req.method = "POST";
    up_req.url = out_info.upload_url;
    if (up_req.url.rfind("/", 0) == 0) {
        up_req.url = snap.api_base_url() + up_req.url;
    }
    up_req.headers["Authorization"] = "Bearer " + config().access_token;
    up_req.headers["Content-Type"] = "multipart/form-data; boundary=" + boundary;
    up_req.body = std::move(mp_body);

    HttpResponse up_resp = http_.request(up_req);
    if (up_resp.status_code == 401 && snap.auth_mode == AuthMode::OAuthToken && !snap.refresh_token.empty()) {
        if (force_refresh_token()) {
            up_req.headers["Authorization"] = "Bearer " + config().access_token;
            up_resp = http_.request(up_req);
        }
    }
    res.status_code = up_resp.status_code;
    if (!up_resp.ok()) {
        res.error = extract_api_error(up_resp);
        return res;
    }
    res.ok = true;
    res.data = std::move(*parsed);
    return res;
}

McpRegistration DustApiClient::mcp_register(const std::string& server_name) const {
    McpRegistration reg;
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("serverName", server_name);
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/mcp/register";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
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
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("serverId", server_id);
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/mcp/heartbeat";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
    res.status_code = resp.status_code;
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    if (auto p = Json::parse(resp.body)) res.data = std::move(*p);
    return res;
}

DustApiResult DustApiClient::mcp_deregister(const std::string& server_id) const {
    DustApiResult res;
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("serverId", server_id);
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/mcp/deregister";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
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
    AppConfig snap = config();
    Json payload = Json::object();
    payload.set("serverId", server_id);
    payload.set("result", rpc_result);
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) + "/mcp/results";
    HttpResponse resp = execute_with_auth_retry("POST", path, payload.dump());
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
    std::atomic<bool>* cancel_flag,
    const std::function<void(int status_code)>& on_connected) const {
    DustApiResult res;
    ensure_fresh_token();
    AppConfig snap = config();
    std::string path = "/api/v1/w/" + url_encode(snap.workspace_id) +
                       "/mcp/requests?serverId=" + url_encode(server_id);
    if (!last_event_id.empty()) {
        path += "&lastEventId=" + url_encode(last_event_id);
    }
    HttpRequest req = make_request("GET", path);
    req.headers["Accept"] = "text/event-stream";
    req.headers["Cache-Control"] = "no-cache";
    req.headers["Accept-Encoding"] = "identity";
    req.read_timeout_ms = 45000;  // Match DustMcpServerTransport eventSourceHeartbeat = 45000ms
    req.cancel_flag = cancel_flag;

    bool notified_connected = false;
    bool got_done = false;
    SseParser parser([&](const SseEvent& ev) -> bool {
        if (ev.data == "done") {
            got_done = true;
            return false;
        }
        auto parsed = Json::parse(ev.data);
        if (!parsed || !parsed->is_object()) return true;
        std::string eid = parsed->get("eventId").as_string_or(ev.id);
        if (!eid.empty()) last_event_id = eid;
        const Json& data = parsed->contains("data") ? parsed->get("data") : *parsed;
        return on_request(eid, data);
    });

    HttpResponse resp = http_.stream(
        req,
        [&](std::string_view chunk) -> bool {
            if (!notified_connected) {
                notified_connected = true;
                if (on_connected) on_connected(200);
            }
            return parser.feed(chunk);
        },
        [&](int status_code) {
            if (status_code >= 200 && status_code < 300 && !notified_connected) {
                notified_connected = true;
                if (on_connected) on_connected(status_code);
            }
        });
    parser.finish();
    res.status_code = resp.status_code;
    bool idle_rollover = (resp.status_code >= 200 && resp.status_code < 300 && resp.timed_out);
    res.ended_with_done = got_done || idle_rollover;
    if (resp.cancelled) {
        res.ok = false;
        res.error = "MCP stream cancelled";
        return res;
    }
    if (idle_rollover) {
        res.ok = true;
        return res;
    }
    if (resp.status_code == 401 && snap.auth_mode == AuthMode::OAuthToken && !snap.refresh_token.empty()) {
        force_refresh_token();
    }
    if (!resp.ok()) {
        res.error = extract_api_error(resp);
        return res;
    }
    res.ok = true;
    return res;
}

}  // namespace dustcode
