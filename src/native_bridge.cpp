#include "dustcode/native_bridge.hpp"

#include "dustcode/config.hpp"
#include "dustcode/diff.hpp"
#include "dustcode/dust_api.hpp"
#include "dustcode/http_client.hpp"
#include "dustcode/json.hpp"
#include "dustcode/local_tools.hpp"
#include "dustcode/oauth.hpp"
#include "dustcode/tool_loop.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace dustcode;

char* alloc_utf8(const std::string& s) {
    char* buf = new char[s.size() + 1];
    std::memcpy(buf, s.data(), s.size());
    buf[s.size()] = '\0';
    return buf;
}

std::string strip_ansi(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\033' && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) ++i;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string mask_token(const std::string& s) {
    if (s.empty()) return "";
    if (s.size() <= 8) return "********";
    return s.substr(0, 4) + "..." + s.substr(s.size() - 4);
}

struct PendingLocalApproval {
    bool resolved = false;
    ApprovalDecision decision = ApprovalDecision::Deny;
};

struct PendingServerApproval {
    bool resolved = false;
    std::string decision = "rejected";
};

struct PendingQuestion {
    bool resolved = false;
    UserQuestionAnswer answer;
};

}  // namespace

struct DcHandle {
    std::filesystem::path config_path;
    AppConfig cfg;
    HttpClient http;
    DustApiClient api;
    LocalToolExecutor tools;
    AgentSession session;

    std::mutex cb_mutex;
    DcEventCallback event_cb = nullptr;
    void* event_userdata = nullptr;

    std::mutex state_mutex;
    std::string mcp_note;
    std::string active_mcp_workspace_id;
    std::string active_mcp_token;
    std::map<std::string, std::vector<SpaceInfo>> known_pods_by_workspace;

    // Async turn worker
    std::mutex worker_mutex;
    std::thread turn_thread;
    std::atomic<bool> turn_running{false};
    std::atomic<bool> cancel_turn{false};
    std::atomic<bool> shutting_down{false};

    // Pending UI interaction queues
    std::mutex prompt_mutex;
    std::condition_variable prompt_cv;
    std::atomic<uint64_t> next_req_id{1};
    std::map<std::string, PendingLocalApproval> local_approvals;
    std::map<std::string, PendingServerApproval> server_approvals;
    std::map<std::string, PendingQuestion> questions;

    DcHandle(std::filesystem::path cfg_path, AppConfig initial_cfg, std::filesystem::path workdir)
        : config_path(std::move(cfg_path)),
          cfg(std::move(initial_cfg)),
          api(cfg),
          tools(std::move(workdir), cfg.approval_mode, cfg.allow_outside_workspace,
                cfg.command_timeout_sec, cfg.filesystem_scope, cfg.allowed_folders, cfg.sandbox_policy),
          session(api, tools) {
        tools.set_custom_instructions(cfg.custom_system_instructions);
        tools.set_auto_load_project_instructions(cfg.auto_load_project_instructions);
        tools.set_redact_secrets(cfg.redact_secrets);
        tools.set_protect_git_internals(cfg.protect_git_internals);
        tools.set_github_automation(cfg.github_automation);
        tools.set_cloud_compile_config(cfg);
        if (!config_path.empty() && config_path.has_parent_path()) {
            tools.set_audit_log_path(config_path.parent_path() / "audit.jsonl");
        }

        api.set_token_refresh_callback([this](const AppConfig& updated) {
            std::lock_guard<std::mutex> lock(state_mutex);
            cfg = updated;
            save_config(cfg, config_path);
        });

        tools.set_approval_callback([this](const ToolApprovalRequest& req) -> ApprovalDecision {
            return wait_local_approval(req);
        });

        tools.set_todo_callback([this](const std::vector<TodoItem>& items) {
            Json ev = Json::object();
            ev.set("event", "todo_updated");
            Json arr = Json::array();
            for (const auto& t : items) {
                Json o = Json::object();
                o.set("id", t.id);
                o.set("content", t.content);
                o.set("status", t.status);
                arr.push_back(std::move(o));
            }
            ev.set("todos", std::move(arr));
            emit_event(ev);
        });

        tools.set_diagnostics_callback([this](const VerificationSummary& vs) {
            Json ev = Json::object();
            ev.set("event", "coding_diagnostics");
            ev.set("verification", vs.to_json());
            emit_event(ev);
        });
    }

    ~DcHandle() {
        shutting_down.store(true);
        cancel_turn.store(true);
        prompt_cv.notify_all();
        if (turn_thread.joinable()) {
            turn_thread.join();
        }
        session.stop_bridge();
    }

    void emit_event(const Json& payload) {
        DcEventCallback cb = nullptr;
        void* ud = nullptr;
        {
            std::lock_guard<std::mutex> lock(cb_mutex);
            cb = event_cb;
            ud = event_userdata;
        }
        if (cb) {
            std::string dumped = payload.dump();
            cb(dumped.c_str(), ud);
        }
    }

    void emit_simple(const std::string& name, const std::string& field, const std::string& val) {
        Json ev = Json::object();
        ev.set("event", name);
        ev.set(field, val);
        emit_event(ev);
    }

    ApprovalDecision wait_local_approval(const ToolApprovalRequest& req) {
        std::string req_id = "loc_" + std::to_string(next_req_id.fetch_add(1));
        {
            std::lock_guard<std::mutex> lock(prompt_mutex);
            local_approvals[req_id] = PendingLocalApproval{};
        }

        Json ev = Json::object();
        ev.set("event", "local_approval_request");
        ev.set("requestId", req_id);
        ev.set("toolName", req.tool_name);
        ev.set("summary", req.summary);
        ev.set("preview", strip_ansi(req.preview_diff_or_cmd));
        ev.set("isMutating", req.is_mutating);
        ev.set("riskLevel", req.risk_level);
        ev.set("requiresExplicitConfirm", req.requires_explicit_confirm);
        emit_event(ev);

        std::unique_lock<std::mutex> lk(prompt_mutex);
        prompt_cv.wait(lk, [&]() {
            return shutting_down.load() || cancel_turn.load() || local_approvals[req_id].resolved;
        });
        ApprovalDecision dec = ApprovalDecision::Deny;
        if (local_approvals[req_id].resolved) {
            dec = local_approvals[req_id].decision;
        }
        local_approvals.erase(req_id);
        return dec;
    }

    std::string wait_server_approval(const ServerActionApprovalInfo& info) {
        std::string req_id = "srv_" + std::to_string(next_req_id.fetch_add(1));
        {
            std::lock_guard<std::mutex> lock(prompt_mutex);
            server_approvals[req_id] = PendingServerApproval{};
        }

        Json ev = Json::object();
        ev.set("event", "server_approval_request");
        ev.set("requestId", req_id);
        ev.set("conversationId", info.conversation_id);
        ev.set("messageId", info.message_id);
        ev.set("actionId", info.action_id);
        ev.set("toolName", info.tool_name);
        ev.set("serverName", info.server_name);
        ev.set("stake", info.stake);
        ev.set("inputs", info.inputs_json);
        emit_event(ev);

        std::unique_lock<std::mutex> lk(prompt_mutex);
        prompt_cv.wait(lk, [&]() {
            return shutting_down.load() || cancel_turn.load() || server_approvals[req_id].resolved;
        });
        std::string dec = "rejected";
        if (server_approvals[req_id].resolved) {
            dec = server_approvals[req_id].decision;
        }
        server_approvals.erase(req_id);
        return dec;
    }

    UserQuestionAnswer wait_user_question(const std::string& msg_id,
                                          const std::string& action_id,
                                          const UserQuestionPayload& q) {
        std::string req_id = "ask_" + std::to_string(next_req_id.fetch_add(1));
        {
            std::lock_guard<std::mutex> lock(prompt_mutex);
            questions[req_id] = PendingQuestion{};
        }

        Json ev = Json::object();
        ev.set("event", "user_question_request");
        ev.set("requestId", req_id);
        ev.set("messageId", msg_id);
        ev.set("actionId", action_id);
        ev.set("question", q.question);
        ev.set("context", q.context);
        ev.set("multiSelect", q.multi_select);
        Json opts = Json::array();
        for (const auto& o : q.options) {
            Json oo = Json::object();
            oo.set("label", o.label);
            oo.set("description", o.description);
            opts.push_back(std::move(oo));
        }
        ev.set("options", std::move(opts));
        emit_event(ev);

        std::unique_lock<std::mutex> lk(prompt_mutex);
        prompt_cv.wait(lk, [&]() {
            return shutting_down.load() || cancel_turn.load() || questions[req_id].resolved;
        });
        UserQuestionAnswer ans;
        if (questions[req_id].resolved) {
            ans = questions[req_id].answer;
        }
        questions.erase(req_id);
        return ans;
    }

    Json build_config_json() {
        std::lock_guard<std::mutex> lock(state_mutex);
        Json out = Json::object();
        out.set("ok", true);
        out.set("hasCredentials", cfg.has_credentials());
        out.set("authMode", auth_mode_to_string(cfg.auth_mode));
        out.set("workspaceId", cfg.workspace_id);
        out.set("workspaceName", cfg.workspace_name);
        out.set("maskedToken", mask_token(cfg.access_token));
        out.set("hasRefreshToken", !cfg.refresh_token.empty());
        out.set("tokenExpiresAt", cfg.token_expires_at);
        out.set("region", cfg.region);
        out.set("apiBaseUrl", cfg.api_base_url());
        out.set("customApiUrl", cfg.custom_api_url);
        out.set("workosBaseUrl", cfg.workos_base_url);
        out.set("defaultAgentId", cfg.default_agent_id);
        out.set("defaultAgentName", cfg.default_agent_name);
        out.set("defaultModelProvider", cfg.default_model_provider);
        out.set("defaultModelId", cfg.default_model_id);
        out.set("defaultReasoningEffort", cfg.default_reasoning_effort);
        out.set("username", cfg.username);
        out.set("userEmail", cfg.user_email);
        out.set("userFullName", cfg.user_full_name);
        out.set("timezone", cfg.timezone);
        out.set("approvalMode", approval_mode_to_string(tools.approval_mode()));
        out.set("allowOutsideWorkspace", tools.allow_outside_workspace());
        out.set("filesystemScope", filesystem_scope_to_string(tools.filesystem_scope()));
        out.set("accessScopeLabel", tools.describe_access_scope());
        out.set("sandboxPolicy", sandbox_policy_to_string(tools.sandbox_policy()));
        out.set("sandboxStatus", tools.describe_sandbox_status());
        Json af = Json::array();
        for (const auto& f : tools.allowed_folders()) af.push_back(f);
        out.set("allowedFolders", std::move(af));
        out.set("customSystemInstructions", tools.custom_instructions());
        out.set("autoLoadProjectInstructions", tools.auto_load_project_instructions());
        Json pfiles = Json::array();
        for (const auto& pf : tools.discover_project_instruction_files()) {
            Json fo = Json::object();
            fo.set("name", pf.name);
            fo.set("path", pf.path);
            fo.set("size", static_cast<int64_t>(pf.content.size()));
            pfiles.push_back(std::move(fo));
        }
        out.set("projectInstructionFiles", std::move(pfiles));
        out.set("githubAutomation", tools.github_automation().to_json());
        out.set("redactSecrets", tools.redact_secrets_enabled());
        out.set("protectGitInternals", tools.protect_git_internals_enabled());
        out.set("creditSeatTier", cfg.credit_seat_tier);
        out.set("creditMonthlyBudget", cfg.credit_monthly_budget);
        out.set("creditRemainingOverride", cfg.credit_remaining_override);
        out.set("githubTokenSet", !cfg.github_token.empty());
        out.set("githubCompileRepo", cfg.github_compile_repo);
        out.set("githubCompileBranch", cfg.github_compile_branch);
        out.set("githubCompileWorkflow", cfg.github_compile_workflow);
        out.set("autoRouteModels", cfg.auto_route_models);
        out.set("verification", tools.latest_verification().to_json());
        Json todos_arr = Json::array();
        for (const auto& t : tools.todos()) {
            Json to = Json::object();
            to.set("id", t.id);
            to.set("content", t.content);
            to.set("status", t.status);
            todos_arr.push_back(std::move(to));
        }
        out.set("todos", std::move(todos_arr));
        out.set("maxToolRounds", cfg.max_tool_rounds);
        out.set("commandTimeoutSec", cfg.command_timeout_sec);
        out.set("workdir", tools.workspace_root().string());
        out.set("configPath", config_path.string());
        McpDiagnostics diag = session.mcp_diagnostics();
        out.set("mcpActive", session.is_native_mcp_active());
        out.set("mcpState", diag.state);
        out.set("mcpSseConnected", diag.sse_connected);
        out.set("mcpToolsListed", diag.tools_listed);
        out.set("mcpServerId", session.mcp_server_id());
        out.set("mcpNote", mcp_note);
        out.set("mcpDiagnostics", diag.to_json());
        return out;
    }

    void emit_mcp_status_event(const McpDiagnostics& d, const std::string& note) {
        Json st = Json::object();
        st.set("event", "mcp_status");
        st.set("active", d.running);
        st.set("state", d.state);
        st.set("sseConnected", d.sse_connected);
        st.set("handshakeCompleted", d.handshake_completed);
        st.set("toolsListed", d.tools_listed);
        st.set("initializeCount", d.initialize_count);
        st.set("toolsListCount", d.tools_list_count);
        st.set("toolCallCount", d.tool_call_count);
        st.set("reconnectCount", d.reconnect_count);
        st.set("resultRetryCount", d.result_retry_count);
        st.set("lastSseStatus", d.last_sse_status);
        st.set("lastResultStatus", d.last_result_status);
        st.set("lastError", d.last_error);
        st.set("serverId", d.server_id);
        st.set("note", note);
        emit_event(st);
    }

    void start_mcp_bridge_internal(bool force_restart = false) {
        std::string cur_ws;
        std::string cur_tok;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            cur_ws = cfg.workspace_id;
            cur_tok = cfg.access_token;
            if (!force_restart && session.is_native_mcp_active() &&
                !session.mcp_server_id().empty() &&
                active_mcp_workspace_id == cur_ws &&
                active_mcp_token == cur_tok) {
                emit_mcp_status_event(session.mcp_diagnostics(), mcp_note);
                return;
            }
        }
        std::string note;
        session.start_bridge(
            &note,
            [this](const std::string& log_msg) {
                emit_simple("log", "text", log_msg);
            },
            [this](const std::string& phase, const std::string& tool_name,
                   const Json& args, const ToolExecutionResult* res) {
                Json ev = Json::object();
                ev.set("event", "local_tool");
                ev.set("phase", phase);
                ev.set("toolName", tool_name);
                ev.set("args", args.dump());
                if (res) {
                    ev.set("ok", res->ok);
                    ev.set("denied", res->denied);
                    ev.set("output", res->output);
                    ev.set("diff", res->diff_preview);
                    if (!res->edited_path.empty()) {
                        ev.set("editedPath", res->edited_path);
                        ev.set("previousContent", res->previous_content);
                        ev.set("hadPreviousFile", res->had_previous_file);
                    }
                }
                emit_event(ev);
            },
            [this](const McpDiagnostics& diag) {
                std::string cur_note;
                {
                    std::lock_guard<std::mutex> lock(state_mutex);
                    cur_note = mcp_note;
                }
                emit_mcp_status_event(diag, cur_note);
            });
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            mcp_note = note;
            active_mcp_workspace_id = cur_ws;
            active_mcp_token = cur_tok;
        }
        emit_mcp_status_event(session.mcp_diagnostics(), note);
    }

    Json handle_command(const Json& req) {
        std::string cmd = req.get("cmd").as_string_or("");
        Json err = Json::object();
        err.set("ok", false);

        if (cmd == "get_config") {
            return build_config_json();
        }

        if (cmd == "save_config") {
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                if (req.contains("workspaceId")) cfg.workspace_id = req.get("workspaceId").as_string_or("");
                if (req.contains("workspaceName")) cfg.workspace_name = req.get("workspaceName").as_string_or("");
                if (req.contains("accessToken") && !req.get("accessToken").as_string_or("").empty()) {
                    cfg.access_token = req.get("accessToken").as_string();
                }
                if (req.contains("refreshToken")) cfg.refresh_token = req.get("refreshToken").as_string_or("");
                if (req.contains("tokenExpiresAt")) cfg.token_expires_at = req.get("tokenExpiresAt").as_int(0);
                if (req.contains("authMode")) cfg.auth_mode = auth_mode_from_string(req.get("authMode").as_string_or("api_key"));
                if (req.contains("region")) cfg.region = req.get("region").as_string_or("us");
                if (req.contains("customApiUrl")) cfg.custom_api_url = req.get("customApiUrl").as_string_or("");
                if (req.contains("workosBaseUrl")) cfg.workos_base_url = req.get("workosBaseUrl").as_string_or("");
                if (req.contains("defaultAgentId")) cfg.default_agent_id = req.get("defaultAgentId").as_string_or("dust");
                if (req.contains("defaultAgentName")) cfg.default_agent_name = req.get("defaultAgentName").as_string_or("Dust");
                if (req.contains("defaultModelProvider")) cfg.default_model_provider = req.get("defaultModelProvider").as_string_or("");
                if (req.contains("defaultModelId")) cfg.default_model_id = req.get("defaultModelId").as_string_or("");
                if (req.contains("defaultReasoningEffort")) cfg.default_reasoning_effort = req.get("defaultReasoningEffort").as_string_or("");
                if (req.contains("username")) cfg.username = req.get("username").as_string_or(cfg.username);
                if (req.contains("userEmail")) cfg.user_email = req.get("userEmail").as_string_or("");
                if (req.contains("userFullName")) cfg.user_full_name = req.get("userFullName").as_string_or("");
                if (req.contains("timezone")) cfg.timezone = req.get("timezone").as_string_or("UTC");
                if (req.contains("approvalMode")) {
                    if (auto am = approval_mode_from_string(req.get("approvalMode").as_string_or(""))) {
                        cfg.approval_mode = *am;
                        tools.set_approval_mode(*am);
                    }
                }
                if (req.contains("allowOutsideWorkspace")) {
                    cfg.allow_outside_workspace = req.get("allowOutsideWorkspace").as_bool(false);
                    tools.set_allow_outside_workspace(cfg.allow_outside_workspace);
                    cfg.filesystem_scope = tools.filesystem_scope();
                }
                if (req.contains("filesystemScope")) {
                    if (auto fs = filesystem_scope_from_string(req.get("filesystemScope").as_string_or(""))) {
                        cfg.filesystem_scope = *fs;
                        tools.set_filesystem_scope(*fs);
                        cfg.allow_outside_workspace = tools.allow_outside_workspace();
                    }
                }
                if (req.contains("maxToolRounds")) {
                    cfg.max_tool_rounds = std::clamp(static_cast<int>(req.get("maxToolRounds").as_int(20)), 1, 100);
                }
                if (req.contains("commandTimeoutSec")) {
                    cfg.command_timeout_sec = std::max(0, static_cast<int>(req.get("commandTimeoutSec").as_int(0)));
                }
                if (req.contains("githubToken") && req.get("githubToken").is_string()) {
                    cfg.github_token = req.get("githubToken").as_string();
                }
                if (req.contains("githubCompileRepo") && req.get("githubCompileRepo").is_string()) {
                    cfg.github_compile_repo = req.get("githubCompileRepo").as_string();
                }
                if (req.contains("githubCompileBranch") && req.get("githubCompileBranch").is_string()) {
                    std::string br = req.get("githubCompileBranch").as_string();
                    cfg.github_compile_branch = br.empty() ? "dustcode-cloud-build" : br;
                }
                if (req.contains("githubCompileWorkflow") && req.get("githubCompileWorkflow").is_string()) {
                    cfg.github_compile_workflow = req.get("githubCompileWorkflow").as_string();
                }
                if (req.contains("githubApiBaseUrl") && req.get("githubApiBaseUrl").is_string()) {
                    cfg.github_api_base_url = req.get("githubApiBaseUrl").as_string();
                }
                if (req.contains("autoRouteModels")) {
                    cfg.auto_route_models = req.get("autoRouteModels").as_bool(false);
                }
                tools.set_cloud_compile_config(cfg);
                if (req.contains("lastProjectDir")) {
                    cfg.last_project_dir = req.get("lastProjectDir").as_string_or("");
                }
                std::string save_err;
                if (!save_config(cfg, config_path, &save_err)) {
                    err.set("error", save_err);
                    return err;
                }
                api.update_config(cfg);
            }
            return build_config_json();
        }

        if (cmd == "logout") {
            session.stop_bridge();
            session.reset_conversation();
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                delete_config(config_path);
                cfg = AppConfig{};
                cfg.last_project_dir = tools.workspace_root().string();
                api.update_config(cfg);
                mcp_note = "Signed out";
                active_mcp_workspace_id.clear();
                active_mcp_token.clear();
            }
            Json ok = Json::object();
            ok.set("ok", true);
            return ok;
        }

        if (cmd == "set_workdir") {
            std::string dir = req.get("path").as_string_or("");
            if (dir.empty()) {
                err.set("error", "Missing path");
                return err;
            }
            std::error_code ec;
            std::filesystem::path p(dir);
            if (!std::filesystem::exists(p, ec) || !std::filesystem::is_directory(p, ec)) {
                err.set("error", "Directory does not exist: " + dir);
                return err;
            }
            tools.set_workspace_root(p);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.last_project_dir = tools.workspace_root().string();
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("workdir", tools.workspace_root().string());
            return out;
        }

        if (cmd == "set_approval_mode") {
            auto am = approval_mode_from_string(req.get("mode").as_string_or(""));
            if (!am) {
                err.set("error", "Invalid approval mode");
                return err;
            }
            tools.set_approval_mode(*am);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.approval_mode = *am;
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("approvalMode", approval_mode_to_string(*am));
            return out;
        }

        if (cmd == "set_allow_outside") {
            bool allow = req.get("allow").as_bool(false);
            tools.set_allow_outside_workspace(allow);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.allow_outside_workspace = allow;
                cfg.filesystem_scope = tools.filesystem_scope();
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("allowOutsideWorkspace", tools.allow_outside_workspace());
            out.set("filesystemScope", filesystem_scope_to_string(tools.filesystem_scope()));
            out.set("accessScopeLabel", tools.describe_access_scope());
            return out;
        }

        if (cmd == "set_filesystem_scope") {
            auto sc = filesystem_scope_from_string(req.get("scope").as_string_or(""));
            if (!sc) {
                err.set("error", "Invalid filesystem scope (use project, allowed_folders, drive, or full_pc)");
                return err;
            }
            if (req.get("allowedFolders").is_array()) {
                std::vector<std::string> extras;
                for (const auto& item : req.get("allowedFolders").as_array()) {
                    if (item.is_string() && !item.as_string().empty()) extras.push_back(item.as_string());
                }
                tools.set_allowed_folders(extras);
            }
            tools.set_filesystem_scope(*sc);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.filesystem_scope = *sc;
                cfg.sandbox_policy = tools.sandbox_policy();
                cfg.allow_outside_workspace = tools.allow_outside_workspace();
                cfg.allowed_folders = tools.allowed_folders();
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("filesystemScope", filesystem_scope_to_string(tools.filesystem_scope()));
            out.set("sandboxPolicy", sandbox_policy_to_string(tools.sandbox_policy()));
            out.set("sandboxStatus", tools.describe_sandbox_status());
            out.set("allowOutsideWorkspace", tools.allow_outside_workspace());
            out.set("accessScopeLabel", tools.describe_access_scope());
            Json af = Json::array();
            for (const auto& f : tools.allowed_folders()) af.push_back(f);
            out.set("allowedFolders", std::move(af));
            return out;
        }

        if (cmd == "set_sandbox_policy") {
            auto sp = sandbox_policy_from_string(req.get("policy").as_string_or(""));
            if (!sp) {
                err.set("error", "Invalid sandbox policy (use read-only, workspace, workspace-net, or full-access)");
                return err;
            }
            tools.set_sandbox_policy(*sp);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.sandbox_policy = *sp;
                cfg.filesystem_scope = tools.filesystem_scope();
                cfg.allow_outside_workspace = tools.allow_outside_workspace();
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("sandboxPolicy", sandbox_policy_to_string(tools.sandbox_policy()));
            out.set("sandboxStatus", tools.describe_sandbox_status());
            out.set("filesystemScope", filesystem_scope_to_string(tools.filesystem_scope()));
            out.set("allowOutsideWorkspace", tools.allow_outside_workspace());
            out.set("accessScopeLabel", tools.describe_access_scope());
            return out;
        }

        if (cmd == "set_allowed_folders") {
            std::vector<std::string> extras;
            if (req.get("folders").is_array()) {
                for (const auto& item : req.get("folders").as_array()) {
                    if (item.is_string() && !item.as_string().empty()) extras.push_back(item.as_string());
                }
            }
            tools.set_allowed_folders(extras);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.allowed_folders = tools.allowed_folders();
                cfg.filesystem_scope = tools.filesystem_scope();
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            Json af = Json::array();
            for (const auto& f : tools.allowed_folders()) af.push_back(f);
            out.set("allowedFolders", std::move(af));
            out.set("filesystemScope", filesystem_scope_to_string(tools.filesystem_scope()));
            out.set("accessScopeLabel", tools.describe_access_scope());
            return out;
        }

        if (cmd == "set_custom_instructions") {
            if (req.contains("instructions") && req.get("instructions").is_string()) {
                tools.set_custom_instructions(req.get("instructions").as_string());
            }
            if (req.contains("autoLoadProjectInstructions")) {
                tools.set_auto_load_project_instructions(req.get("autoLoadProjectInstructions").as_bool(true));
            }
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.custom_system_instructions = tools.custom_instructions();
                cfg.auto_load_project_instructions = tools.auto_load_project_instructions();
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("customSystemInstructions", tools.custom_instructions());
            out.set("autoLoadProjectInstructions", tools.auto_load_project_instructions());
            Json pfiles = Json::array();
            for (const auto& pf : tools.discover_project_instruction_files()) {
                Json fo = Json::object();
                fo.set("name", pf.name);
                fo.set("path", pf.path);
                fo.set("size", static_cast<int64_t>(pf.content.size()));
                pfiles.push_back(std::move(fo));
            }
            out.set("projectInstructionFiles", std::move(pfiles));
            return out;
        }

        if (cmd == "set_github_automation") {
            GitHubAutomationConfig gh = GitHubAutomationConfig::from_json(req);
            tools.set_github_automation(gh);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.github_automation = gh;
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("githubAutomation", gh.to_json());
            return out;
        }

        if (cmd == "set_security_options") {
            if (req.contains("redactSecrets")) {
                tools.set_redact_secrets(req.get("redactSecrets").as_bool(true));
            }
            if (req.contains("protectGitInternals")) {
                tools.set_protect_git_internals(req.get("protectGitInternals").as_bool(true));
            }
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.redact_secrets = tools.redact_secrets_enabled();
                cfg.protect_git_internals = tools.protect_git_internals_enabled();
                save_config(cfg, config_path);
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("redactSecrets", tools.redact_secrets_enabled());
            out.set("protectGitInternals", tools.protect_git_internals_enabled());
            out.set("sandboxStatus", tools.describe_sandbox_status());
            return out;
        }

        if (cmd == "run_sandbox_selftest") {
            SandboxSelfTestReport rep = run_os_sandbox_selftest(tools.workspace_root());
            Json out = rep.to_json();
            out.set("sandboxStatus", tools.describe_sandbox_status());
            return out;
        }

        if (cmd == "revoke_sandbox_acls") {
            std::string diag;
            std::filesystem::path target_p;
            std::string raw_folder = req.get("folder").as_string_or("");
            if (!raw_folder.empty()) target_p = std::filesystem::path(raw_folder);
            int revoked = revoke_sandbox_acls(target_p, &diag);
            Json out = Json::object();
            out.set("ok", true);
            out.set("revokedCount", revoked);
            out.set("diagnostics", diag);
            return out;
        }

        if (cmd == "get_audit_log") {
            if (req.get("clear").as_bool(false)) {
                tools.clear_audit_log();
            }
            size_t limit = static_cast<size_t>(std::clamp<int64_t>(req.get("limit").as_int(150), 1, 500));
            Json out = Json::object();
            out.set("ok", true);
            Json arr = Json::array();
            for (const auto& e : tools.audit_log(limit)) {
                arr.push_back(e.to_json());
            }
            out.set("entries", std::move(arr));
            return out;
        }

        if (cmd == "local_git_diff") {
            Json st_args = Json::object();
            st_args.set("path", ".");
            ToolExecutionResult st = tools.execute("git_status", st_args);
            Json df_args = Json::object();
            df_args.set("path", ".");
            df_args.set("staged", req.get("staged").as_bool(false));
            ToolExecutionResult df = tools.execute("git_diff", df_args);
            Json out = Json::object();
            out.set("ok", st.ok || df.ok);
            out.set("status", st.output);
            out.set("diff", df.output);
            return out;
        }

        if (cmd == "get_plan_todos") {
            Json out = Json::object();
            out.set("ok", true);
            Json arr = Json::array();
            for (const auto& t : tools.todos()) {
                Json to = Json::object();
                to.set("id", t.id);
                to.set("content", t.content);
                to.set("status", t.status);
                arr.push_back(std::move(to));
            }
            out.set("todos", std::move(arr));
            return out;
        }

        if (cmd == "clear_plan_todos") {
            tools.clear_todos();
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "list_background_jobs") {
            Json out = Json::object();
            out.set("ok", true);
            Json arr = Json::array();
            for (const auto& j : tools.list_background_jobs()) {
                Json jo = Json::object();
                jo.set("jobId", j.job_id);
                jo.set("command", j.command);
                jo.set("cwd", j.cwd);
                jo.set("sandboxBackend", j.sandbox_backend);
                jo.set("pid", j.pid);
                jo.set("running", j.running);
                jo.set("exitCode", j.exit_code);
                jo.set("totalBytes", static_cast<int64_t>(j.total_output_bytes));
                arr.push_back(std::move(jo));
            }
            out.set("jobs", std::move(arr));
            return out;
        }

        if (cmd == "stop_background_job") {
            std::string jid = req.get("jobId").as_string_or("");
            std::string serr;
            bool ok = tools.stop_background_job(jid, serr);
            Json out = Json::object();
            out.set("ok", ok);
            if (!ok) out.set("error", serr);
            return out;
        }

        if (cmd == "get_mcp_diagnostics") {
            McpDiagnostics diag = session.mcp_diagnostics();
            Json out = diag.to_json();
            out.set("ok", true);
            out.set("workdir", tools.workspace_root().string());
            out.set("filesystemScope", filesystem_scope_to_string(tools.filesystem_scope()));
            out.set("accessScopeLabel", tools.describe_access_scope());
            out.set("sandboxPolicy", sandbox_policy_to_string(tools.sandbox_policy()));
            out.set("sandboxStatus", tools.describe_sandbox_status());
            out.set("approvalMode", approval_mode_to_string(tools.approval_mode()));
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                out.set("note", mcp_note);
            }
            return out;
        }

        if (cmd == "list_drives") {
            Json out = Json::object();
            out.set("ok", true);
            Json arr = Json::array();
            for (const auto& d : LocalToolExecutor::enumerate_system_drives()) arr.push_back(d);
            out.set("drives", std::move(arr));
            return out;
        }

        if (cmd == "oauth_start_device") {
            std::string wos_url;
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                wos_url = req.get("workosBaseUrl").as_string_or(cfg.effective_workos_base_url());
            }
            DeviceAuthStartResult r = oauth_start_device_flow(http, wos_url);
            Json out = Json::object();
            out.set("ok", r.ok);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            out.set("deviceCode", r.device_code);
            out.set("userCode", r.user_code);
            out.set("verificationUri", r.verification_uri);
            out.set("verificationUriComplete", r.verification_uri_complete);
            out.set("expiresIn", r.expires_in);
            out.set("interval", r.interval);
            return out;
        }

        if (cmd == "oauth_poll_once") {
            std::string dcode = req.get("deviceCode").as_string_or("");
            if (dcode.empty()) {
                err.set("error", "Missing deviceCode");
                return err;
            }
            std::string wos_url;
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                wos_url = req.get("workosBaseUrl").as_string_or(cfg.effective_workos_base_url());
            }
            OAuthTokenResult r = oauth_poll_device_token(http, dcode, wos_url);
            Json out = Json::object();
            if (r.status == OAuthPollStatus::Pending) {
                out.set("ok", true);
                out.set("status", "pending");
                return out;
            }
            if (r.status == OAuthPollStatus::SlowDown) {
                out.set("ok", true);
                out.set("status", "slow_down");
                return out;
            }
            if (r.status == OAuthPollStatus::Success) {
                {
                    std::lock_guard<std::mutex> lock(state_mutex);
                    cfg.auth_mode = AuthMode::OAuthToken;
                    cfg.access_token = r.access_token;
                    cfg.refresh_token = r.refresh_token;
                    cfg.token_expires_at = r.expires_at;
                    if (cfg.custom_api_url.empty()) {
                        cfg.region = r.region;
                    }
                    api.update_config(cfg);
                    save_config(cfg, config_path);
                }
                out.set("ok", true);
                out.set("status", "success");
                out.set("region", r.region);
                out.set("expiresAt", r.expires_at);
                return out;
            }
            out.set("ok", false);
            out.set("status", "failed");
            out.set("error", r.error);
            return out;
        }

        if (cmd == "oauth_refresh") {
            std::string ref_err;
            bool ok = api.force_refresh_token(&ref_err);
            Json out = Json::object();
            out.set("ok", ok);
            if (!ok) out.set("error", ref_err);
            return out;
        }

        if (cmd == "fetch_me") {
            UserProfile profile;
            DustApiResult r = api.get_me(profile);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                if (!profile.username.empty()) cfg.username = profile.username;
                if (!profile.email.empty()) cfg.user_email = profile.email;
                if (!profile.full_name.empty()) cfg.user_full_name = profile.full_name;
                bool ws_in_profile = false;
                for (const auto& ws : profile.workspaces) {
                    if (!cfg.workspace_id.empty() && ws.sid == cfg.workspace_id) {
                        ws_in_profile = true;
                        break;
                    }
                }
                if (cfg.workspace_id.empty() || (!profile.workspaces.empty() && !ws_in_profile)) {
                    bool matched_sel = false;
                    if (!profile.selected_workspace.empty()) {
                        for (const auto& ws : profile.workspaces) {
                            if (ws.sid == profile.selected_workspace) {
                                cfg.workspace_id = ws.sid;
                                cfg.workspace_name = ws.name;
                                matched_sel = true;
                                break;
                            }
                        }
                    }
                    if (!matched_sel && !profile.workspaces.empty()) {
                        cfg.workspace_id = profile.workspaces[0].sid;
                        cfg.workspace_name = profile.workspaces[0].name;
                    }
                }
                for (const auto& ws : profile.workspaces) {
                    if (ws.sid == cfg.workspace_id) {
                        cfg.workspace_name = ws.name;
                        break;
                    }
                }
                api.update_config(cfg);
                save_config(cfg, config_path);
            }
            Json u = Json::object();
            u.set("sId", profile.sid);
            u.set("username", profile.username);
            u.set("email", profile.email);
            u.set("firstName", profile.first_name);
            u.set("lastName", profile.last_name);
            u.set("fullName", profile.full_name);
            u.set("selectedWorkspace", profile.selected_workspace);
            out.set("user", std::move(u));

            Json ws_arr = Json::array();
            for (const auto& ws : profile.workspaces) {
                Json w = Json::object();
                w.set("sId", ws.sid);
                w.set("name", ws.name);
                w.set("role", ws.role);
                ws_arr.push_back(std::move(w));
            }
            out.set("workspaces", std::move(ws_arr));
            return out;
        }

        if (cmd == "select_workspace") {
            std::string wsid = req.get("workspaceId").as_string_or("");
            std::string wsname = req.get("workspaceName").as_string_or("");
            if (wsid.empty()) {
                err.set("error", "Missing workspaceId");
                return err;
            }
            session.stop_bridge();
            session.reset_conversation();
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.workspace_id = wsid;
                if (!wsname.empty()) cfg.workspace_name = wsname;
                api.update_config(cfg);
                save_config(cfg, config_path);
            }
            start_mcp_bridge_internal();
            return build_config_json();
        }

        if (cmd == "list_agents") {
            std::string view = req.get("view").as_string_or("");
            std::vector<AgentInfo> agents;
            DustApiResult r = api.list_agents(agents, view);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            Json arr = Json::array();
            for (const auto& a : agents) {
                if (a.status != "active") continue;
                Json item = Json::object();
                item.set("sId", a.sid);
                item.set("name", a.name);
                item.set("description", a.description);
                item.set("scope", a.scope);
                item.set("providerId", a.provider_id);
                item.set("modelId", a.model_id);
                item.set("userFavorite", a.user_favorite);
                arr.push_back(std::move(item));
            }
            out.set("agents", std::move(arr));
            return out;
        }

        if (cmd == "list_conversations") {
            std::vector<ConversationSummary> convs;
            DustApiResult r = api.list_conversations(convs);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            Json arr = Json::array();
            for (const auto& c : convs) {
                Json item = Json::object();
                item.set("sId", c.sid);
                item.set("title", c.title);
                item.set("visibility", c.visibility);
                item.set("spaceId", c.space_id);
                item.set("created", c.created);
                item.set("updated", c.updated);
                arr.push_back(std::move(item));
            }
            out.set("conversations", std::move(arr));
            return out;
        }

        if (cmd == "get_conversation") {
            std::string cid = req.get("conversationId").as_string_or("");
            if (cid.empty()) {
                err.set("error", "Missing conversationId");
                return err;
            }
            std::string title;
            std::vector<ConversationMessageRecord> msgs;
            DustApiResult r = api.get_conversation(cid, title, msgs);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            std::vector<std::string> done_ids;
            for (const auto& hm : msgs) { if (!hm.sid.empty()) done_ids.push_back(hm.sid); }
            session.set_conversation_id(cid, done_ids);
            out.set("conversationId", cid);
            out.set("title", title);
            Json arr = Json::array();
            for (const auto& m : msgs) {
                Json item = Json::object();
                item.set("sId", m.sid);
                item.set("type", m.type);
                item.set("authorName", m.author_name);
                item.set("agentSid", m.agent_sid);
                item.set("content", m.content);
                item.set("status", m.status);
                item.set("created", m.created);
                Json tools_arr = Json::array();
                for (const auto& ts : m.tool_summaries) tools_arr.push_back(ts);
                item.set("tools", std::move(tools_arr));
                item.set("chainOfThought", m.chain_of_thought);
                Json gfiles = Json::array();
                for (const auto& gf : m.generated_files) {
                    Json go = Json::object();
                    go.set("fileId", gf.file_id);
                    go.set("filePath", gf.file_path);
                    go.set("title", gf.title);
                    go.set("contentType", gf.content_type);
                    gfiles.push_back(std::move(go));
                }
                item.set("generatedFiles", std::move(gfiles));
                arr.push_back(std::move(item));
            }
            out.set("messages", std::move(arr));
            return out;
        }

        if (cmd == "list_spaces") {
            std::vector<SpaceInfo> spaces;
            DustApiResult r = api.list_spaces(spaces, true);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                std::string wsid = cfg.workspace_id;
                if (!wsid.empty()) {
                    auto& cached_pods = known_pods_by_workspace[wsid];
                    for (const auto& s : spaces) {
                        if (s.kind != "project") continue;
                        bool exists = false;
                        for (auto& cp : cached_pods) {
                            if (cp.sid == s.sid) {
                                cp = s;
                                exists = true;
                                break;
                            }
                        }
                        if (!exists) cached_pods.push_back(s);
                    }
                    // Preserve known workspace Pods across refreshes in the same workspace
                    for (const auto& cp : cached_pods) {
                        bool present = false;
                        for (const auto& s : spaces) {
                            if (s.sid == cp.sid) { present = true; break; }
                        }
                        if (!present) spaces.push_back(cp);
                    }
                }
            }
            Json arr = Json::array();
            for (const auto& s : spaces) {
                Json item = Json::object();
                item.set("sId", s.sid);
                item.set("name", s.name);
                item.set("kind", s.kind);
                item.set("isRestricted", s.is_restricted);
                arr.push_back(std::move(item));
            }
            out.set("spaces", std::move(arr));
            return out;
        }

        if (cmd == "list_workspace_tools") {
            std::string requested_space = req.get("spaceId").as_string_or("");
            std::vector<std::string> space_ids;
            if (!requested_space.empty()) {
                space_ids.push_back(requested_space);
            } else {
                std::vector<SpaceInfo> spaces;
                DustApiResult sr = api.list_spaces(spaces, false);
                if (!sr.ok) {
                    err.set("error", sr.error);
                    return err;
                }
                for (const auto& s : spaces) {
                    if (s.kind == "global" || s.kind == "regular" || s.kind == "system") {
                        space_ids.push_back(s.sid);
                    }
                }
            }

            std::set<std::string> seen_ids;
            Json arr = Json::array();
            for (const auto& sid : space_ids) {
                std::vector<McpServerViewInfo> views;
                DustApiResult vr = api.list_mcp_server_views(sid, views, true);
                if (!vr.ok) continue;
                for (const auto& v : views) {
                    if (!seen_ids.insert(v.sid).second) continue;
                    Json item = Json::object();
                    item.set("sId", v.sid);
                    item.set("spaceId", v.space_id);
                    item.set("name", v.name);
                    item.set("serverName", v.server_name);
                    item.set("description", v.description);
                    item.set("serverType", v.server_type);
                    item.set("authProvider", v.auth_provider);
                    Json tarr = Json::array();
                    for (const auto& t : v.tools) {
                        Json to = Json::object();
                        to.set("name", t.name);
                        to.set("description", t.description);
                        to.set("readOnly", t.read_only);
                        tarr.push_back(std::move(to));
                    }
                    item.set("tools", std::move(tarr));
                    arr.push_back(std::move(item));
                }
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("tools", std::move(arr));
            return out;
        }

        if (cmd == "list_skills") {
            std::vector<SkillInfo> skills;
            DustApiResult r = api.list_skills(skills);
            Json out = Json::object();
            out.set("ok", r.ok);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            Json arr = Json::array();
            for (const auto& sk : skills) {
                Json item = Json::object();
                item.set("sId", sk.sid);
                item.set("name", sk.name);
                item.set("description", sk.description);
                item.set("status", sk.status);
                item.set("availability", sk.availability);
                arr.push_back(std::move(item));
            }
            out.set("skills", std::move(arr));
            return out;
        }

        if (cmd == "get_pod_details") {
            std::string pid = req.get("podId").as_string_or("");
            if (pid.empty()) {
                err.set("error", "Missing podId");
                return err;
            }
            PodMetadata meta;
            api.get_space_metadata(pid, meta);

            std::vector<ConversationSummary> convs;
            DustApiResult cr = api.list_space_conversations(pid, convs, 50);

            std::vector<PodFileEntry> files;
            DustApiResult fr = api.list_space_project_files(pid, files);

            Json out = Json::object();
            out.set("ok", true);
            out.set("podId", pid);
            out.set("description", meta.description);
            out.set("archived", meta.archived);
            out.set("conversationsOk", cr.ok);
            out.set("filesOk", fr.ok);

            Json carr = Json::array();
            for (const auto& c : convs) {
                Json item = Json::object();
                item.set("sId", c.sid);
                item.set("title", c.title);
                item.set("visibility", c.visibility);
                item.set("spaceId", pid);
                item.set("created", c.created);
                item.set("updated", c.updated);
                carr.push_back(std::move(item));
            }
            out.set("conversations", std::move(carr));

            Json farr = Json::array();
            for (const auto& f : files) {
                Json item = Json::object();
                item.set("fileName", f.file_name);
                item.set("path", f.path);
                item.set("sizeBytes", f.size_bytes);
                item.set("contentType", f.content_type);
                item.set("fileId", f.file_id);
                item.set("isDirectory", f.is_directory);
                farr.push_back(std::move(item));
            }
            out.set("files", std::move(farr));
            return out;
        }

        if (cmd == "upload_pod_file") {
            std::string pid = req.get("podId").as_string_or("");
            std::string local_p = req.get("localPath").as_string_or("");
            std::string pod_p = req.get("podPath").as_string_or("");
            if (pid.empty() || local_p.empty()) {
                err.set("error", "Missing podId or localPath");
                return err;
            }
            std::string fid;
            DustApiResult r = api.upload_pod_file(pid, std::filesystem::path(local_p), pod_p, &fid);
            Json out = Json::object();
            out.set("ok", r.ok);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            out.set("fileId", fid);
            return out;
        }

        if (cmd == "download_dust_file") {
            std::string fid = req.get("fileId").as_string_or("");
            if (fid.empty()) {
                err.set("error", "Missing fileId");
                return err;
            }
            std::string content;
            DustApiResult r = api.download_file(fid, content);
            Json out = Json::object();
            out.set("ok", r.ok);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            if (content.size() > 512u * 1024u) {
                content.resize(512u * 1024u);
                content += "\n... [truncated preview]";
            }
            out.set("content", std::move(content));
            return out;
        }

        if (cmd == "local_revert_file") {
            std::string raw_path = req.get("path").as_string_or("");
            std::string prev = req.get("previousContent").as_string_or("");
            bool had_prev = req.get("hadPreviousFile").as_bool(true);
            std::filesystem::path resolved;
            std::string perr;
            if (!tools.resolve_safe_path(raw_path, resolved, perr)) {
                err.set("error", perr);
                return err;
            }
            std::error_code ec;
            if (!had_prev) {
                std::filesystem::remove(resolved, ec);
                Json out = Json::object();
                out.set("ok", !ec);
                if (ec) out.set("error", ec.message());
                out.set("reverted", "deleted_created_file");
                return out;
            }
            std::ofstream ofs(resolved, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                err.set("error", "Cannot write file for revert: " + raw_path);
                return err;
            }
            ofs.write(prev.data(), static_cast<std::streamsize>(prev.size()));
            Json out = Json::object();
            out.set("ok", static_cast<bool>(ofs));
            out.set("reverted", "restored_previous_content");
            return out;
        }

        if (cmd == "list_pod_files") {
            std::string pid = req.get("podId").as_string_or("");
            if (pid.empty()) {
                err.set("error", "Missing podId");
                return err;
            }
            std::vector<std::string> files;
            DustApiResult r = api.list_pod_files(pid, files);
            Json out = Json::object();
            out.set("ok", r.ok);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            Json arr = Json::array();
            for (const auto& f : files) arr.push_back(f);
            out.set("files", std::move(arr));
            return out;
        }

        if (cmd == "start_mcp_bridge") {
            bool force_restart = req.get("force").as_bool(false);
            start_mcp_bridge_internal(force_restart);
            McpDiagnostics diag = session.mcp_diagnostics();
            Json out = Json::object();
            out.set("ok", true);
            out.set("active", session.is_native_mcp_active());
            out.set("state", diag.state);
            out.set("sseConnected", diag.sse_connected);
            out.set("toolsListed", diag.tools_listed);
            out.set("serverId", session.mcp_server_id());
            out.set("diagnostics", diag.to_json());
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                out.set("note", mcp_note);
            }
            return out;
        }

        if (cmd == "stop_mcp_bridge") {
            session.stop_bridge();
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "set_session") {
            if (req.contains("agentSid")) {
                std::string asid = req.get("agentSid").as_string_or("dust");
                std::string aname = req.get("agentName").as_string_or(asid);
                session.set_agent(asid, aname);
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.default_agent_id = asid;
                cfg.default_agent_name = aname;
                save_config(cfg, config_path);
            }
            if (req.contains("modelProvider") || req.contains("modelId") || req.contains("reasoningEffort")) {
                std::string prov = req.get("modelProvider").as_string_or("");
                std::string mid = req.get("modelId").as_string_or("");
                std::string eff = req.get("reasoningEffort").as_string_or("");
                if (!prov.empty() && !mid.empty()) {
                    ModelSelection ms;
                    ms.provider_id = prov;
                    ms.model_id = mid;
                    ms.reasoning_effort = eff;
                    session.set_model_selection(ms);
                } else {
                    session.set_model_selection(std::nullopt);
                }
                std::lock_guard<std::mutex> lock(state_mutex);
                cfg.default_model_provider = prov;
                cfg.default_model_id = mid;
                cfg.default_reasoning_effort = eff;
                save_config(cfg, config_path);
            }
            if (req.contains("spaceId")) {
                session.set_space_id(req.get("spaceId").as_string_or(""));
            }
            if (req.contains("conversationId")) {
                session.set_conversation_id(req.get("conversationId").as_string_or(""));
            }
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "reset_conversation") {
            session.reset_conversation();
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "upload_file") {
            std::string fpath = req.get("path").as_string_or("");
            std::string mime = req.get("contentType").as_string_or("");
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            if (fpath.empty()) {
                err.set("error", "Missing path");
                return err;
            }
            UploadedFileInfo info;
            DustApiResult r = api.upload_file(std::filesystem::path(fpath), mime, info, cid);
            Json out = Json::object();
            out.set("ok", r.ok);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            Json f = Json::object();
            f.set("sId", info.sid);
            f.set("filename", info.filename);
            f.set("contentType", info.content_type);
            f.set("size", info.size);
            out.set("file", std::move(f));
            return out;
        }

        if (cmd == "send_turn_async") {
            std::string message = req.get("message").as_string_or("");
            if (message.empty()) {
                err.set("error", "Message cannot be empty");
                return err;
            }
            if (turn_running.exchange(true)) {
                err.set("error", "A response is already streaming");
                return err;
            }

            std::vector<UploadedFileInfo> attachments;
            if (req.get("attachments").is_array()) {
                for (const auto& a : req.get("attachments").as_array()) {
                    if (!a.is_object()) continue;
                    UploadedFileInfo ui;
                    ui.sid = a.get("sId").as_string_or("");
                    ui.filename = a.get("filename").as_string_or("");
                    ui.content_type = a.get("contentType").as_string_or("");
                    if (!ui.sid.empty()) attachments.push_back(std::move(ui));
                }
            }

            {
                std::lock_guard<std::mutex> lock(worker_mutex);
                if (turn_thread.joinable()) turn_thread.join();
                cancel_turn.store(false);
                turn_thread = std::thread([this, message = std::move(message), attachments = std::move(attachments)]() {
                    TurnCallbacks cb;
                    cb.on_token = [this](std::string_view tok) {
                        emit_simple("token", "text", std::string(tok));
                    };
                    cb.on_thought = [this](std::string_view th) {
                        emit_simple("thought", "text", std::string(th));
                    };
                    cb.on_status = [this](const std::string& st) {
                        emit_simple("status", "text", st);
                    };
                    cb.on_conversation_title = [this](const std::string& title) {
                        emit_simple("conversation_title", "title", title);
                    };
                    cb.on_server_tool_event = [this](const std::string& phase, const std::string& tool_name,
                                                     const std::string& server_name, const std::string& detail) {
                        Json ev = Json::object();
                        ev.set("event", "server_tool");
                        ev.set("phase", phase);
                        ev.set("toolName", tool_name);
                        ev.set("serverName", server_name);
                        ev.set("detail", detail);
                        emit_event(ev);
                    };
                    cb.on_local_tool_done = [this](const std::string& tool_name, const ToolExecutionResult& res) {
                        Json ev = Json::object();
                        ev.set("event", "local_tool");
                        ev.set("phase", "done");
                        ev.set("toolName", tool_name);
                        ev.set("ok", res.ok);
                        ev.set("denied", res.denied);
                        ev.set("output", res.output);
                        ev.set("diff", res.diff_preview);
                        if (!res.edited_path.empty()) {
                            ev.set("editedPath", res.edited_path);
                            ev.set("previousContent", res.previous_content);
                            ev.set("hadPreviousFile", res.had_previous_file);
                        }
                        emit_event(ev);
                    };
                    cb.on_approve_server_action_ex = [this](const ServerActionApprovalInfo& info) -> std::string {
                        return wait_server_approval(info);
                    };
                    cb.on_user_question = [this](const std::string& mid, const std::string& aid,
                                                 const UserQuestionPayload& q) -> UserQuestionAnswer {
                        return wait_user_question(mid, aid, q);
                    };
                    cb.on_personal_auth_required = [this](const PersonalAuthErrorInfo& pa, const std::string& mid) {
                        Json ev = Json::object();
                        ev.set("event", "personal_auth_required");
                        ev.set("messageId", mid);
                        ev.set("mcpServerId", pa.mcp_server_id);
                        ev.set("serverName", pa.mcp_server_display_name);
                        ev.set("provider", pa.provider);
                        ev.set("toolName", pa.tool_name);
                        ev.set("message", pa.message);
                        emit_event(ev);
                    };

                    TurnResult tr = session.send_turn(message, cb, &cancel_turn, attachments);
                    turn_running.store(false);

                    Json fin = Json::object();
                    fin.set("event", "turn_finished");
                    fin.set("ok", tr.ok);
                    fin.set("cancelled", tr.cancelled);
                    fin.set("conversationId", tr.conversation_id);
                    fin.set("agentMessageId", tr.agent_message_id);
                    fin.set("finalText", tr.final_text);
                    fin.set("error", tr.error);
                    fin.set("localToolCalls", tr.local_tool_calls_executed);
                    emit_event(fin);
                });
            }

            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "cancel_turn") {
            cancel_turn.store(true);
            prompt_cv.notify_all();
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "retry_message") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            std::string mid = req.get("messageId").as_string_or("");
            bool blocked_only = req.get("blockedOnly").as_bool(false);
            if (cid.empty() || mid.empty()) {
                err.set("error", "Missing conversationId or messageId");
                return err;
            }
            DustApiResult r = api.retry_message(cid, mid, blocked_only);
            Json out = Json::object();
            out.set("ok", r.ok);
            if (!r.ok) out.set("error", r.error);
            return out;
        }

        if (cmd == "respond_local_approval") {
            std::string rid = req.get("requestId").as_string_or("");
            std::string dec = req.get("decision").as_string_or("deny");
            {
                std::lock_guard<std::mutex> lock(prompt_mutex);
                auto it = local_approvals.find(rid);
                if (it != local_approvals.end()) {
                    it->second.resolved = true;
                    if (dec == "allow_once") it->second.decision = ApprovalDecision::AllowOnce;
                    else if (dec == "allow_always") it->second.decision = ApprovalDecision::AllowAlwaysForTool;
                    else it->second.decision = ApprovalDecision::Deny;
                }
            }
            prompt_cv.notify_all();
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "respond_server_approval") {
            std::string rid = req.get("requestId").as_string_or("");
            std::string dec = req.get("decision").as_string_or("rejected");
            if (dec != "approved" && dec != "always_approved" && dec != "rejected") {
                dec = "rejected";
            }
            {
                std::lock_guard<std::mutex> lock(prompt_mutex);
                auto it = server_approvals.find(rid);
                if (it != server_approvals.end()) {
                    it->second.resolved = true;
                    it->second.decision = dec;
                }
            }
            prompt_cv.notify_all();
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "respond_user_question") {
            std::string rid = req.get("requestId").as_string_or("");
            bool cancelled = req.get("cancelled").as_bool(false);
            UserQuestionAnswer ans;
            ans.answered = !cancelled;
            if (req.get("selectedOptions").is_array()) {
                for (const auto& v : req.get("selectedOptions").as_array()) {
                    ans.selected_options.push_back(static_cast<int>(v.as_int(0)));
                }
            }
            ans.custom_response = req.get("customResponse").as_string_or("");
            {
                std::lock_guard<std::mutex> lock(prompt_mutex);
                auto it = questions.find(rid);
                if (it != questions.end()) {
                    it->second.resolved = true;
                    it->second.answer = std::move(ans);
                }
            }
            prompt_cv.notify_all();
            Json out = Json::object();
            out.set("ok", true);
            return out;
        }

        if (cmd == "local_list_tree") {
            size_t max_entries = static_cast<size_t>(std::clamp<int64_t>(req.get("maxEntries").as_int(600), 10, 5000));
            Json out = Json::object();
            out.set("ok", true);
            out.set("root", tools.workspace_root().string());
            out.set("entries", tools.list_project_tree(max_entries));
            return out;
        }

        if (cmd == "local_read_file") {
            std::string raw_path = req.get("path").as_string_or("");
            std::filesystem::path resolved;
            std::string perr;
            if (!tools.resolve_safe_path(raw_path, resolved, perr)) {
                err.set("error", perr);
                return err;
            }
            std::error_code ec;
            if (!std::filesystem::exists(resolved, ec) || !std::filesystem::is_regular_file(resolved, ec)) {
                err.set("error", "File not found: " + raw_path);
                return err;
            }
            auto sz = std::filesystem::file_size(resolved, ec);
            if (ec || sz > 2u * 1024u * 1024u) {
                err.set("error", "File too large (> 2 MB)");
                return err;
            }
            std::ifstream ifs(resolved, std::ios::binary);
            if (!ifs) {
                err.set("error", "Cannot open file: " + raw_path);
                return err;
            }
            std::ostringstream ss;
            ss << ifs.rdbuf();
            Json out = Json::object();
            out.set("ok", true);
            out.set("path", raw_path);
            out.set("content", ss.str());
            return out;
        }

        if (cmd == "local_write_file") {
            std::string raw_path = req.get("path").as_string_or("");
            std::string content = req.get("content").as_string_or("");
            std::filesystem::path resolved;
            std::string perr;
            if (!tools.resolve_safe_path(raw_path, resolved, perr)) {
                err.set("error", perr);
                return err;
            }
            std::string old_text;
            {
                std::ifstream ifs(resolved, std::ios::binary);
                if (ifs) {
                    std::ostringstream ss;
                    ss << ifs.rdbuf();
                    old_text = ss.str();
                }
            }
            std::error_code ec;
            if (resolved.has_parent_path()) {
                std::filesystem::create_directories(resolved.parent_path(), ec);
            }
            std::ofstream ofs(resolved, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                err.set("error", "Failed to open file for writing: " + raw_path);
                return err;
            }
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
            if (!ofs) {
                err.set("error", "Write error: " + raw_path);
                return err;
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("diff", generate_unified_diff(raw_path, old_text, content, 3, false));
            return out;
        }

        if (cmd == "local_run_command") {
            // Direct user-initiated terminal execution in project workbench (no forced timeout)
            std::string command = req.get("command").as_string_or("");
            std::string cwd = req.get("cwd").as_string_or(".");
            int timeout_sec = std::max(0, static_cast<int>(req.get("timeoutSec").as_int(0)));
            LocalToolExecutor direct_exec(tools.workspace_root(), ApprovalMode::FullAuto,
                                          tools.allow_outside_workspace(), timeout_sec,
                                          tools.filesystem_scope(), tools.allowed_folders(),
                                          tools.sandbox_policy());
            direct_exec.set_diagnostics_callback([this](const VerificationSummary& vs) {
                Json ev = Json::object();
                ev.set("event", "coding_diagnostics");
                ev.set("verification", vs.to_json());
                emit_event(ev);
            });
            Json args = Json::object();
            args.set("command", command);
            args.set("cwd", cwd);
            if (timeout_sec > 0) args.set("timeout_sec", timeout_sec);
            ToolExecutionResult r = direct_exec.execute("run_command", args);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("output", r.output);
            out.set("verification", direct_exec.latest_verification().to_json());
            return out;
        }

        if (cmd == "local_generate_diff") {
            std::string path = req.get("path").as_string_or("file");
            std::string old_t = req.get("oldText").as_string_or("");
            std::string new_t = req.get("newText").as_string_or("");
            Json out = Json::object();
            out.set("ok", true);
            out.set("diff", generate_unified_diff(path, old_t, new_t, 3, false));
            return out;
        }


        if (cmd == "set_credit_budget") {
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                if (req.contains("seatTier")) cfg.credit_seat_tier = req.get("seatTier").as_string_or("");
                if (req.contains("monthlyBudget")) cfg.credit_monthly_budget = req.get("monthlyBudget").as_double(0.0);
                if (req.contains("remainingOverride")) cfg.credit_remaining_override = req.get("remainingOverride").as_double(-1.0);
                save_config(cfg, config_path);
                api.update_config(cfg);
            }
            return build_config_json();
        }

        if (cmd == "get_conversation_consumption") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            if (cid.empty()) {
                err.set("error", "Missing conversationId");
                return err;
            }
            ConversationConsumption cons;
            DustApiResult r = api.get_conversation_consumption(cid, cons);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            out.set("conversationId", cid);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            out.set("consumption", cons.to_json());
            return out;
        }

        if (cmd == "get_credits_and_analytics") {
            int days = static_cast<int>(req.get("days").as_int(30));
            Json summary;
            DustApiResult r = api.get_workspace_credits_and_analytics(days, summary);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                summary.set("seatTier", cfg.credit_seat_tier);
                summary.set("monthlyBudget", cfg.credit_monthly_budget);
                summary.set("remainingOverride", cfg.credit_remaining_override);
            }
            out.set("summary", std::move(summary));
            return out;
        }

        if (cmd == "submit_feedback") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            std::string mid = req.get("messageId").as_string_or("");
            std::string dir = req.get("thumbDirection").as_string_or("up");
            std::string txt = req.get("feedbackContent").as_string_or("");
            if (cid.empty() || mid.empty()) {
                err.set("error", "Missing conversationId or messageId");
                return err;
            }
            DustApiResult r = api.submit_message_feedback(cid, mid, dir, txt);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            return out;
        }

        if (cmd == "delete_feedback") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            std::string mid = req.get("messageId").as_string_or("");
            DustApiResult r = api.delete_message_feedback(cid, mid);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            return out;
        }

        if (cmd == "get_conversation_feedbacks") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            Json fbs;
            DustApiResult r = api.get_conversation_feedbacks(cid, fbs);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            else out.set("feedbacks", std::move(fbs));
            return out;
        }

        if (cmd == "edit_message") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            std::string mid = req.get("messageId").as_string_or("");
            std::string content = req.get("content").as_string_or("");
            std::string asid = req.get("agentSid").as_string_or(cfg.default_agent_id);
            if (cid.empty() || mid.empty() || content.empty()) {
                err.set("error", "Missing conversationId, messageId, or content");
                return err;
            }
            Json resp_data;
            DustApiResult r = api.edit_message(cid, mid, content, asid, resp_data);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            else out.set("data", std::move(resp_data));
            return out;
        }

        if (cmd == "rename_conversation") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            std::string title = req.get("title").as_string_or("");
            if (cid.empty() || title.empty()) {
                err.set("error", "Missing conversationId or title");
                return err;
            }
            DustApiResult r = api.update_conversation_title(cid, title);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            out.set("title", title);
            if (!r.ok) out.set("error", r.error);
            return out;
        }

        if (cmd == "get_conversation_sharing") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            if (cid.empty()) {
                err.set("error", "Missing conversationId");
                return err;
            }
            Json sharing;
            DustApiResult r = api.get_conversation_sharing(cid, sharing);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            else out.set("sharing", std::move(sharing));
            return out;
        }

        if (cmd == "update_conversation_sharing") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            Json changes = req.get("changes");
            if (cid.empty() || !changes.is_array() || changes.empty()) {
                err.set("error", "Missing conversationId or changes array");
                return err;
            }
            DustApiResult r = api.update_conversation_sharing(cid, changes);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            return out;
        }

        if (cmd == "search_workspace") {
            std::string query = req.get("query").as_string_or("");
            if (query.empty()) {
                err.set("error", "Missing query");
                return err;
            }
            std::vector<std::string> sp_ids;
            if (req.get("spaceIds").is_array()) {
                for (const auto& x : req.get("spaceIds").as_array()) {
                    if (x.is_string() && !x.as_string().empty()) sp_ids.push_back(x.as_string());
                }
            }
            Json results;
            DustApiResult r = api.search_workspace_nodes(query, sp_ids, results);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            else out.set("nodes", std::move(results));
            return out;
        }

        if (cmd == "download_conversation_file") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            std::string fpath = req.get("filePath").as_string_or("");
            if (cid.empty() || fpath.empty()) {
                err.set("error", "Missing conversationId or filePath");
                return err;
            }
            std::string content;
            DustApiResult r = api.download_conversation_file(cid, fpath, content);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) {
                out.set("error", r.error);
                return out;
            }
            std::string save_rel = req.get("saveRelativePath").as_string_or("");
            if (!save_rel.empty()) {
                std::filesystem::path dest;
                std::string perr;
                if (tools.resolve_safe_path(save_rel, dest, perr)) {
                    std::error_code ec;
                    if (dest.has_parent_path()) std::filesystem::create_directories(dest.parent_path(), ec);
                    std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
                    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
                    out.set("savedPath", dest.string());
                } else {
                    out.set("saveError", perr);
                }
            }
            out.set("size", static_cast<int64_t>(content.size()));
            if (content.size() > 512u * 1024u) {
                content.resize(512u * 1024u);
                out.set("truncated", true);
            }
            out.set("content", content);
            return out;
        }

        if (cmd == "get_mention_suggestions") {
            std::string q = req.get("query").as_string_or("");
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            Json sugg;
            DustApiResult r = api.get_mention_suggestions(q, cid, sugg);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            else out.set("suggestions", std::move(sugg));
            return out;
        }

        if (cmd == "list_triggers") {
            Json trigs;
            DustApiResult r = api.list_triggers(trigs);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("statusCode", r.status_code);
            if (!r.ok) out.set("error", r.error);
            else out.set("triggers", std::move(trigs));
            return out;
        }

        if (cmd == "export_conversation") {
            std::string cid = req.get("conversationId").as_string_or(session.conversation_id());
            std::string fmt = req.get("format").as_string_or("markdown");
            std::string dest_rel = req.get("destPath").as_string_or("");
            if (cid.empty()) {
                err.set("error", "Missing conversationId");
                return err;
            }
            std::string title;
            std::vector<ConversationMessageRecord> msgs;
            DustApiResult r = api.get_conversation(cid, title, msgs);
            if (!r.ok) {
                err.set("error", r.error);
                return err;
            }
            std::string exported;
            if (fmt == "json") {
                exported = r.data.dump(2);
            } else {
                std::ostringstream md;
                md << "# " << title << "\n\n";
                md << "- Conversation ID: `" << cid << "`\n\n---\n\n";
                for (const auto& m : msgs) {
                    md << "## " << (m.author_name.empty() ? m.type : m.author_name) << "\n\n";
                    if (!m.chain_of_thought.empty()) {
                        md << "<details><summary>Reasoning</summary>\n\n" << m.chain_of_thought << "\n\n</details>\n\n";
                    }
                    md << m.content << "\n\n";
                }
                exported = md.str();
            }
            Json out = Json::object();
            out.set("ok", true);
            out.set("title", title);
            out.set("size", static_cast<int64_t>(exported.size()));
            if (!dest_rel.empty()) {
                std::filesystem::path dest;
                std::string perr;
                if (!tools.resolve_safe_path(dest_rel, dest, perr)) {
                    out.set("ok", false);
                    out.set("error", perr);
                    return out;
                }
                std::error_code ec;
                if (dest.has_parent_path()) std::filesystem::create_directories(dest.parent_path(), ec);
                std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
                ofs.write(exported.data(), static_cast<std::streamsize>(exported.size()));
                out.set("savedPath", dest.string());
            } else {
                out.set("content", exported);
            }
            return out;
        }

        if (cmd == "analyze_project") {
            size_t max_files = static_cast<size_t>(std::clamp<int64_t>(req.get("maxFiles").as_int(4000), 100, 20000));
            size_t max_symbols = static_cast<size_t>(std::clamp<int64_t>(req.get("maxSymbols").as_int(120), 10, 500));
            RepoProfile prof = analyze_repository(tools.workspace_root(), max_files, max_symbols);
            Json out = Json::object();
            out.set("ok", true);
            out.set("profile", prof.to_json());
            out.set("summary", prof.format_summary());
            return out;
        }

        if (cmd == "verify_project") {
            LocalToolExecutor direct_exec(tools.workspace_root(), ApprovalMode::FullAuto,
                                          tools.allow_outside_workspace(), 0,
                                          tools.filesystem_scope(), tools.allowed_folders(),
                                          tools.sandbox_policy());
            direct_exec.set_cloud_compile_config(tools.cloud_compile_config());
            direct_exec.set_diagnostics_callback([this](const VerificationSummary& vs) {
                Json ev = Json::object();
                ev.set("event", "coding_diagnostics");
                ev.set("verification", vs.to_json());
                emit_event(ev);
            });
            Json args = Json::object();
            if (req.contains("buildCommand")) args.set("build_command", req.get("buildCommand").as_string_or(""));
            if (req.contains("focusedTestCommand")) args.set("focused_test_command", req.get("focusedTestCommand").as_string_or(""));
            if (req.contains("testCommand")) args.set("test_command", req.get("testCommand").as_string_or(""));
            if (req.contains("staticCheckCommand")) args.set("static_check_command", req.get("staticCheckCommand").as_string_or(""));
            args.set("run_tests", req.get("runTests").as_bool(true));
            args.set("run_static_checks", req.get("runStaticChecks").as_bool(false));
            ToolExecutionResult r = direct_exec.execute("verify_project", args);
            Json out = Json::object();
            out.set("ok", r.ok);
            out.set("output", r.output);
            out.set("verification", direct_exec.latest_verification().to_json());
            return out;
        }

        if (cmd == "parse_diagnostics") {
            std::string raw_text = req.get("output").as_string_or("");
            int exit_code = static_cast<int>(req.get("exitCode").as_int(1));
            DiagnosticsReport rep = parse_build_and_test_diagnostics(raw_text, exit_code, tools.workspace_root());
            Json out = Json::object();
            out.set("ok", true);
            out.set("diagnostics", rep.to_json());
            out.set("formatted", rep.format_for_agent(30));
            return out;
        }

        if (cmd == "set_cloud_compile_config") {
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                if (req.contains("githubToken") && req.get("githubToken").is_string()) {
                    std::string tok = req.get("githubToken").as_string();
                    if (!tok.empty() || req.get("clearToken").as_bool(false)) {
                        cfg.github_token = tok;
                    }
                } else if (req.get("clearToken").as_bool(false)) {
                    cfg.github_token.clear();
                }
                if (req.contains("githubCompileRepo") && req.get("githubCompileRepo").is_string()) {
                    cfg.github_compile_repo = req.get("githubCompileRepo").as_string();
                }
                if (req.contains("githubCompileBranch") && req.get("githubCompileBranch").is_string()) {
                    std::string br = req.get("githubCompileBranch").as_string();
                    cfg.github_compile_branch = br.empty() ? "dustcode-cloud-build" : br;
                }
                if (req.contains("githubCompileWorkflow") && req.get("githubCompileWorkflow").is_string()) {
                    cfg.github_compile_workflow = req.get("githubCompileWorkflow").as_string();
                }
                if (req.contains("githubApiBaseUrl") && req.get("githubApiBaseUrl").is_string()) {
                    cfg.github_api_base_url = req.get("githubApiBaseUrl").as_string();
                }
                if (req.contains("autoRouteModels")) {
                    cfg.auto_route_models = req.get("autoRouteModels").as_bool(false);
                }
                save_config(cfg, config_path);
                api.update_config(cfg);
                tools.set_cloud_compile_config(cfg);
            }
            return build_config_json();
        }

        if (cmd == "github_cloud_compile") {
            AppConfig snap_cfg;
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                snap_cfg = cfg;
            }
            CloudCompileRequest cr;
            cr.action = req.get("action").as_string_or("sync_and_compile");
            cr.repo = req.get("repo").as_string_or("");
            cr.branch = req.get("branch").as_string_or("");
            cr.workflow = req.get("workflow").as_string_or("");
            cr.runner_os = req.get("runnerOs").as_string_or("windows-latest");
            cr.build_command = req.get("buildCommand").as_string_or("");
            cr.test_command = req.get("testCommand").as_string_or("");
            cr.artifact_path = req.get("artifactPath").as_string_or("");
            cr.commit_message = req.get("commitMessage").as_string_or("");
            cr.ensure_workflow = req.get("ensureWorkflow").as_bool(true);
            cr.wait_for_completion = req.get("waitForCompletion").as_bool(true);
            cr.download_artifacts = req.get("downloadArtifacts").as_bool(false);
            cr.run_id = req.get("runId").as_int(0);
            cr.artifact_id = req.get("artifactId").as_int(0);
            cr.artifact_name = req.get("artifactName").as_string_or("");
            cr.output_dir = req.get("outputDir").as_string_or("");
            if (req.contains("pollIntervalMs")) {
                cr.poll_interval_ms = static_cast<int>(req.get("pollIntervalMs").as_int(5000));
            }

            GitHubCloudCompiler compiler(snap_cfg, tools.workspace_root());
            CloudCompileResult ccr = compiler.execute(cr, &cancel_turn, [this](const std::string& msg) {
                Json ev = Json::object();
                ev.set("event", "status");
                ev.set("text", msg);
                emit_event(ev);
            });

            if (ccr.diagnostics.error_count > 0 || ccr.run_id > 0) {
                VerificationSummary vs = tools.latest_verification();
                vs.cloud_build_status = ccr.ok ? ("passed (Run #" + std::to_string(ccr.run_id) + ")")
                                               : ("failed: " + (ccr.error.empty() ? ccr.run_conclusion : ccr.error));
                if (ccr.diagnostics.error_count > 0 || ccr.diagnostics.test_failure_count > 0) {
                    vs.diagnostics = ccr.diagnostics;
                }
                vs.build_ok = ccr.ok;
                vs.phase = ccr.ok ? "verified" : "fixing";
                Json ev = Json::object();
                ev.set("event", "coding_diagnostics");
                ev.set("verification", vs.to_json());
                emit_event(ev);
            }

            Json out = ccr.to_json();
            out.set("formatted", ccr.format_for_agent());
            return out;
        }

        if (cmd == "rollback_last_turn") {
            std::string msg;
            std::vector<std::string> reverted;
            bool ok = tools.rollback_last_edit_transaction(msg, &reverted);
            Json out = Json::object();
            out.set("ok", ok);
            out.set("message", msg);
            Json arr = Json::array();
            for (const auto& rp : reverted) arr.push_back(rp);
            out.set("revertedFiles", std::move(arr));
            return out;
        }

        if (cmd == "get_task_checkpoint") {
            Json out = Json::object();
            if (auto cp = load_task_checkpoint(tools.workspace_root())) {
                out.set("ok", true);
                out.set("hasCheckpoint", true);
                out.set("checkpoint", cp->to_json());
            } else {
                out.set("ok", true);
                out.set("hasCheckpoint", false);
            }
            return out;
        }

        err.set("error", "Unknown command: " + cmd);
        return err;
    }
};

extern "C" {

DUSTCODE_API const char* dc_version(void) {
    return "3.1.0";
}

DUSTCODE_API DcHandle* dc_create(const char* config_path_utf8, const char* workdir_utf8) {
    try {
        std::filesystem::path cfg_path = (config_path_utf8 && *config_path_utf8)
                                             ? std::filesystem::path(config_path_utf8)
                                             : default_config_path();
        AppConfig loaded = load_config(cfg_path);
        apply_env_overrides(loaded);

        std::string explicit_wd = (workdir_utf8 && *workdir_utf8) ? std::string(workdir_utf8) : std::string();
        std::filesystem::path wd = resolve_default_workdir(explicit_wd, loaded.last_project_dir);
        if (!loaded.last_project_dir.empty() && is_unsuitable_default_workdir(loaded.last_project_dir)) {
            loaded.last_project_dir = wd.string();
        }

        return new DcHandle(std::move(cfg_path), std::move(loaded), std::move(wd));
    } catch (...) {
        return nullptr;
    }
}

DUSTCODE_API void dc_destroy(DcHandle* handle) {
    delete handle;
}

DUSTCODE_API void dc_set_event_callback(DcHandle* handle, DcEventCallback callback, void* userdata) {
    if (!handle) return;
    std::lock_guard<std::mutex> lock(handle->cb_mutex);
    handle->event_cb = callback;
    handle->event_userdata = userdata;
}

DUSTCODE_API char* dc_call_json(DcHandle* handle, const char* command_json_utf8) {
    if (!handle) {
        Json err = Json::object();
        err.set("ok", false);
        err.set("error", "Null handle");
        return alloc_utf8(err.dump());
    }
    try {
        std::string parse_err;
        auto parsed = Json::parse(command_json_utf8 ? std::string_view(command_json_utf8) : std::string_view(""),
                                  &parse_err);
        if (!parsed || !parsed->is_object()) {
            Json err = Json::object();
            err.set("ok", false);
            err.set("error", "Invalid command JSON: " + parse_err);
            return alloc_utf8(err.dump());
        }
        Json resp = handle->handle_command(*parsed);
        return alloc_utf8(resp.dump());
    } catch (const std::exception& ex) {
        Json err = Json::object();
        err.set("ok", false);
        err.set("error", std::string("Native exception: ") + ex.what());
        return alloc_utf8(err.dump());
    } catch (...) {
        Json err = Json::object();
        err.set("ok", false);
        err.set("error", "Unknown native exception");
        return alloc_utf8(err.dump());
    }
}

DUSTCODE_API void dc_free_string(char* str) {
    delete[] str;
}

}  // extern "C"
