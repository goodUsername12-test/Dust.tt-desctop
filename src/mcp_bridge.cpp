#include "dustcode/mcp_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>

namespace dustcode {
namespace {

std::string timestamp_hms() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_val{};
#ifdef _WIN32
    localtime_s(&tm_val, &tt);
#else
    localtime_r(&tt, &tm_val);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return std::string(buf);
}

bool is_retryable_mcp_post_error(const DustApiResult& r) {
    if (r.ok) return false;
    if (r.status_code == 0 || r.status_code == 429 ||
        r.status_code == 500 || r.status_code == 502 ||
        r.status_code == 503 || r.status_code == 504) {
        return true;
    }
    return false;
}

}  // namespace

Json McpDiagnostics::to_json() const {
    Json j = Json::object();
    j.set("state", state);
    j.set("serverId", server_id);
    j.set("running", running);
    j.set("sseConnected", sse_connected);
    j.set("handshakeCompleted", handshake_completed);
    j.set("toolsListed", tools_listed);
    j.set("initializeCount", initialize_count);
    j.set("toolsListCount", tools_list_count);
    j.set("toolCallCount", tool_call_count);
    j.set("reconnectCount", reconnect_count);
    j.set("resultRetryCount", result_retry_count);
    j.set("lastSseStatus", last_sse_status);
    j.set("lastResultStatus", last_result_status);
    j.set("lastError", last_error);
    Json evs = Json::array();
    for (const auto& e : recent_events) evs.push_back(e);
    j.set("recentEvents", std::move(evs));
    return j;
}

McpBridge::McpBridge(const DustApiClient& api, LocalToolExecutor& tools, LogCallback log_cb)
    : api_(api), tools_(tools), log_cb_(std::move(log_cb)) {}

McpBridge::~McpBridge() {
    stop();
}

void McpBridge::set_tool_activity_callback(ToolActivityCallback cb) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    tool_cb_ = std::move(cb);
}

void McpBridge::set_status_callback(StatusCallback cb) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    status_cb_ = std::move(cb);
}

void McpBridge::record_event(const std::string& line) {
    std::string stamped = "[" + timestamp_hms() + "] " + line;
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (recent_events_.size() >= 120) {
        recent_events_.erase(recent_events_.begin());
    }
    recent_events_.push_back(std::move(stamped));
}

void McpBridge::log(const std::string& msg) {
    record_event(msg);
    if (log_cb_) log_cb_(msg);
}

void McpBridge::emit_status() {
    StatusCallback cb;
    McpDiagnostics diag;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        cb = status_cb_;
        diag.state = state_;
        diag.server_id = server_id_;
        diag.running = running_.load(std::memory_order_relaxed);
        diag.sse_connected = sse_connected_.load(std::memory_order_relaxed);
        diag.handshake_completed = handshake_completed_.load(std::memory_order_relaxed);
        diag.tools_listed = tools_listed_.load(std::memory_order_relaxed);
        diag.initialize_count = initialize_count_;
        diag.tools_list_count = tools_list_count_;
        diag.tool_call_count = tool_call_count_;
        diag.reconnect_count = reconnect_count_;
        diag.result_retry_count = result_retry_count_;
        diag.last_sse_status = last_sse_status_;
        diag.last_result_status = last_result_status_;
        diag.last_error = last_error_;
        diag.recent_events = recent_events_;
    }
    if (cb) cb(diag);
}

std::string McpBridge::server_id() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return server_id_;
}

McpDiagnostics McpBridge::diagnostics() const {
    McpDiagnostics diag;
    std::lock_guard<std::mutex> lock(state_mutex_);
    diag.state = state_;
    diag.server_id = server_id_;
    diag.running = running_.load(std::memory_order_relaxed);
    diag.sse_connected = sse_connected_.load(std::memory_order_relaxed);
    diag.handshake_completed = handshake_completed_.load(std::memory_order_relaxed);
    diag.tools_listed = tools_listed_.load(std::memory_order_relaxed);
    diag.initialize_count = initialize_count_;
    diag.tools_list_count = tools_list_count_;
    diag.tool_call_count = tool_call_count_;
    diag.reconnect_count = reconnect_count_;
    diag.result_retry_count = result_retry_count_;
    diag.last_sse_status = last_sse_status_;
    diag.last_result_status = last_result_status_;
    diag.last_error = last_error_;
    diag.recent_events = recent_events_;
    return diag;
}

bool McpBridge::start(const std::string& server_name, int heartbeat_interval_sec, std::string* error_out) {
    if (running_.load()) return true;

    McpRegistration reg = api_.mcp_register(server_name);
    if (!reg.ok()) {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            state_ = "error";
            last_error_ = reg.error;
        }
        log("[MCP] register failed (HTTP " + std::to_string(reg.http_status) + "): " + reg.error);
        emit_status();
        if (error_out) *error_out = reg.error;
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        server_name_ = server_name;
        server_id_ = reg.server_id;
        last_event_id_.clear();
        state_ = "registered";
        last_error_.clear();
        initialize_count_ = 0;
        tools_list_count_ = 0;
        tool_call_count_ = 0;
        reconnect_count_ = 0;
        result_retry_count_ = 0;
        last_sse_status_ = 0;
        last_result_status_ = 0;
        last_heartbeat_tp_ = std::chrono::steady_clock::now();
        last_heartbeat_sys_tp_ = std::chrono::system_clock::now();
    }
    sse_connected_.store(false);
    handshake_completed_.store(false);
    tools_listed_.store(false);
    stop_flag_.store(false);
    running_.store(true);

    log("[MCP] registered serverId=" + reg.server_id +
        (reg.expires_at.empty() ? "" : (" expiresAt=" + reg.expires_at)));
    emit_status();

    int interval = (heartbeat_interval_sec < 1) ? 1 : heartbeat_interval_sec;
    heartbeat_thread_ = std::thread(&McpBridge::heartbeat_loop, this, interval);
    sse_thread_ = std::thread(&McpBridge::sse_loop, this);

    // Wait briefly (up to 1.2s) for SSE /mcp/requests HTTP 200 so the first user message
    // never races ahead of our Redis stream subscription.
    {
        std::unique_lock<std::mutex> lk(cv_mutex_);
        cv_.wait_for(lk, std::chrono::milliseconds(1200), [this]() {
            return sse_connected_.load(std::memory_order_relaxed) ||
                   stop_flag_.load(std::memory_order_relaxed);
        });
    }
    return true;
}

void McpBridge::stop() {
    if (!running_.exchange(false)) return;

    stop_flag_.store(true);
    sse_connected_.store(false);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_stream_cancel_) active_stream_cancel_->store(true);
    }
    cv_.notify_all();

    if (heartbeat_thread_.joinable()) heartbeat_thread_.join();
    if (sse_thread_.joinable()) sse_thread_.join();

    {
        std::vector<std::unique_ptr<ToolWorker>> to_join;
        {
            std::lock_guard<std::mutex> lk(workers_mutex_);
            to_join.swap(tool_workers_);
        }
        for (auto& w : to_join) {
            if (w && w->thread.joinable()) w->thread.join();
        }
    }

    std::string sid = server_id();
    if (!sid.empty()) {
        api_.mcp_deregister(sid);
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        server_id_.clear();
        state_ = "disconnected";
    }
    handshake_completed_.store(false);
    tools_listed_.store(false);
    emit_status();
}

bool McpBridge::ensure_ready_before_turn() {
    if (!running_.load(std::memory_order_relaxed)) return false;

    std::string sid;
    std::string sname;
    bool need_hb = false;
    bool wake_detected = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        sid = server_id_;
        sname = server_name_.empty() ? "dustcode-desktop" : server_name_;
        auto steady_sec = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - last_heartbeat_tp_).count();
        auto sys_sec = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now() - last_heartbeat_sys_tp_).count();
        if (sys_sec - steady_sec >= 60) {
            wake_detected = true;
        }
        if (sid.empty() || steady_sec >= 25 || wake_detected || !sse_connected_.load(std::memory_order_relaxed)) {
            need_hb = true;
        }
    }

    if (wake_detected) {
        log("[MCP] system sleep/wake jump detected; verifying MCP session before turn...");
    }

    if (need_hb && !sid.empty()) {
        DustApiResult hb = api_.mcp_heartbeat(sid);
        bool hb_failed = !hb.ok || (hb.data.is_object() && hb.data.contains("success") && !hb.data.get("success").as_bool(true));
        if (!hb_failed) {
            std::lock_guard<std::mutex> lock(state_mutex_);
            last_heartbeat_tp_ = std::chrono::steady_clock::now();
            last_heartbeat_sys_tp_ = std::chrono::system_clock::now();
            if (wake_detected && active_stream_cancel_) {
                active_stream_cancel_->store(true);
            }
        } else {
            log("[MCP] pre-turn heartbeat expired (HTTP " + std::to_string(hb.status_code) + "); re-registering...");
            McpRegistration re_reg = api_.mcp_register(sname);
            if (re_reg.ok()) {
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    server_id_ = re_reg.server_id;
                    last_event_id_.clear();
                    state_ = "registered";
                    last_error_.clear();
                    ++reconnect_count_;
                    last_heartbeat_tp_ = std::chrono::steady_clock::now();
                    last_heartbeat_sys_tp_ = std::chrono::system_clock::now();
                    if (active_stream_cancel_) active_stream_cancel_->store(true);
                }
                sse_connected_.store(false);
                handshake_completed_.store(false);
                tools_listed_.store(false);
                cv_.notify_all();
                log("[MCP] pre-turn re-registered serverId=" + re_reg.server_id);
                emit_status();
            }
        }
    }

    if (!sse_connected_.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lk(cv_mutex_);
        cv_.wait_for(lk, std::chrono::milliseconds(1500), [this]() {
            return sse_connected_.load(std::memory_order_relaxed) ||
                   stop_flag_.load(std::memory_order_relaxed);
        });
    }
    return running_.load(std::memory_order_relaxed);
}

std::optional<Json> McpBridge::handle_jsonrpc(const Json& request) {
    if (!request.is_object()) return std::nullopt;
    std::string method = request.get("method").as_string_or("");
    if (method.empty()) return std::nullopt;

    bool has_id = request.contains("id") && !request.get("id").is_null();
    if (!has_id) {
        log("[MCP] <- notification: " + method);
        return std::nullopt;
    }

    std::string id_str = request.get("id").dump();
    log("[MCP] <- request: " + method + " (id=" + id_str + ")");

    Json resp = Json::object();
    resp.set("jsonrpc", "2.0");
    resp.set("id", request.get("id"));

    if (method == "initialize") {
        std::string req_ver;
        if (request.get("params").is_object()) {
            req_ver = request.get("params").get("protocolVersion").as_string_or("");
        }
        std::string negotiated_ver = req_ver.empty() ? "2025-03-26" : req_ver;

        Json result = Json::object();
        result.set("protocolVersion", negotiated_ver);
        Json caps = Json::object();
        caps.set("tools", Json::object());
        result.set("capabilities", std::move(caps));
        Json server_info = Json::object();
        server_info.set("name", "dustcode-desktop");
        server_info.set("version", "2.6.0");
        result.set("serverInfo", std::move(server_info));
        result.set("instructions", tools_.build_mcp_server_instructions());
        resp.set("result", std::move(result));

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            ++initialize_count_;
        }
        handshake_completed_.store(true);
        return resp;
    }

    if (method == "ping") {
        resp.set("result", Json::object());
        return resp;
    }

    if (method == "tools/list") {
        Json tool_defs = tools_.mcp_tool_definitions_for_session();
        size_t count = tool_defs.size();
        Json result = Json::object();
        result.set("tools", std::move(tool_defs));
        resp.set("result", std::move(result));
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            ++tools_list_count_;
        }
        log("[MCP] preparing tools/list response (" + std::to_string(count) + " local tools)");
        return resp;
    }

    if (method == "resources/list") {
        Json result = Json::object();
        result.set("resources", Json::array());
        resp.set("result", std::move(result));
        return resp;
    }

    if (method == "prompts/list") {
        Json result = Json::object();
        result.set("prompts", Json::array());
        resp.set("result", std::move(result));
        return resp;
    }

    if (method == "tools/call") {
        const Json& params = request.get("params");
        std::string tool_name = params.get("name").as_string_or("");
        const Json& args = params.get("arguments");

        ToolActivityCallback cb;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            cb = tool_cb_;
            ++tool_call_count_;
        }
        log("[MCP] executing local tool: " + tool_name);
        if (cb) cb("started", tool_name, args, nullptr);

        ToolExecutionResult exec = tools_.execute(tool_name, args, &stop_flag_);
        if (cb) cb("done", tool_name, args, &exec);

        Json content_arr = Json::array();
        Json text_block = Json::object();
        text_block.set("type", "text");
        text_block.set("text", exec.output);
        content_arr.push_back(std::move(text_block));

        Json result = Json::object();
        result.set("content", std::move(content_arr));
        result.set("isError", !exec.ok);
        resp.set("result", std::move(result));
        return resp;
    }

    Json err = Json::object();
    err.set("code", -32601);
    err.set("message", "Method not found: " + method);
    resp.set("error", std::move(err));
    return resp;
}

DustApiResult McpBridge::submit_result_with_retry(const std::string& sid, const Json& response,
                                                  const std::string& rpc_method) {
    static constexpr int kBackoffMs[] = {150, 400};
    DustApiResult post;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (stop_flag_.load(std::memory_order_relaxed)) break;
        post = api_.mcp_submit_result(sid, response);
        if (post.ok || !is_retryable_mcp_post_error(post) || attempt == 2) {
            break;
        }
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            ++result_retry_count_;
        }
        log("[MCP] transient /mcp/results error for " + rpc_method +
            " (HTTP " + std::to_string(post.status_code) + "), retrying in " +
            std::to_string(kBackoffMs[attempt]) + "ms...");
        std::unique_lock<std::mutex> lk(cv_mutex_);
        cv_.wait_for(lk, std::chrono::milliseconds(kBackoffMs[attempt]), [this]() {
            return stop_flag_.load(std::memory_order_relaxed);
        });
    }
    return post;
}

void McpBridge::reap_finished_workers_locked() {
    for (auto it = tool_workers_.begin(); it != tool_workers_.end();) {
        if ((*it) && (*it)->finished.load(std::memory_order_acquire)) {
            if ((*it)->thread.joinable()) (*it)->thread.join();
            it = tool_workers_.erase(it);
        } else {
            ++it;
        }
    }
}

void McpBridge::dispatch_rpc_async(const std::string& sid, const Json& rpc) {
    std::string method = rpc.get("method").as_string_or("");

    auto submit_and_track = [this, sid](const std::string& rpc_method, const Json& response) {
        DustApiResult post = submit_result_with_retry(sid, response, rpc_method);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            last_result_status_ = post.status_code;
            if (!post.ok) {
                last_error_ = "POST /mcp/results failed: " + post.error;
            } else {
                last_error_.clear();
                if (rpc_method == "tools/list" || rpc_method == "tools/call") {
                    state_ = "active";
                }
            }
        }
        if (!post.ok) {
            log("[MCP] -> /mcp/results FAILED for " + rpc_method +
                " (HTTP " + std::to_string(post.status_code) + "): " + post.error);
        } else {
            if (rpc_method == "tools/list") {
                tools_listed_.store(true);
            }
            log("[MCP] -> /mcp/results OK for " + rpc_method +
                " (HTTP " + std::to_string(post.status_code) + ")");
        }
        emit_status();
    };

    if (method != "tools/call") {
        auto response = handle_jsonrpc(rpc);
        if (response.has_value()) {
            submit_and_track(method, *response);
        }
        return;
    }

    // Run tools/call asynchronously on non-blocking reaped workers so long builds or approval cards
    // NEVER stall the MCP SSE reader loop!
    std::lock_guard<std::mutex> lk(workers_mutex_);
    if (stop_flag_.load(std::memory_order_relaxed)) return;
    reap_finished_workers_locked();

    // Only if 16 workers are simultaneously STILL running, join the oldest one to bound thread count.
    if (tool_workers_.size() >= 16) {
        auto oldest = std::move(tool_workers_.front());
        tool_workers_.erase(tool_workers_.begin());
        if (oldest && oldest->thread.joinable()) oldest->thread.join();
    }

    auto slot = std::make_unique<ToolWorker>();
    ToolWorker* raw_slot = slot.get();
    slot->thread = std::thread([this, sid, rpc, raw_slot]() {
        auto response = handle_jsonrpc(rpc);
        if (response.has_value() && !stop_flag_.load(std::memory_order_relaxed)) {
            DustApiResult post = submit_result_with_retry(sid, *response, "tools/call");
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                last_result_status_ = post.status_code;
                if (!post.ok) {
                    last_error_ = "POST /mcp/results (tools/call) failed: " + post.error;
                } else {
                    last_error_.clear();
                    state_ = "active";
                }
            }
            if (!post.ok) {
                log("[MCP] -> /mcp/results FAILED for tools/call (HTTP " +
                    std::to_string(post.status_code) + "): " + post.error);
            } else {
                log("[MCP] -> /mcp/results OK for tools/call (HTTP " +
                    std::to_string(post.status_code) + ")");
            }
            emit_status();
        }
        raw_slot->finished.store(true, std::memory_order_release);
    });
    tool_workers_.push_back(std::move(slot));
}

void McpBridge::heartbeat_loop(int interval_sec) {
    while (!stop_flag_.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lk(cv_mutex_);
        cv_.wait_for(lk, std::chrono::seconds(interval_sec), [this]() {
            return stop_flag_.load(std::memory_order_relaxed);
        });
        if (stop_flag_.load(std::memory_order_relaxed)) break;

        std::string sid = server_id();
        if (sid.empty()) break;
        DustApiResult hb = api_.mcp_heartbeat(sid);
        bool hb_failed = !hb.ok || (hb.data.is_object() && hb.data.contains("success") && !hb.data.get("success").as_bool(true));
        if (hb_failed) {
            log("[MCP] heartbeat failed (HTTP " + std::to_string(hb.status_code) + "): " +
                hb.error + "; re-registering");
            std::string sname;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                sname = server_name_.empty() ? "dustcode-desktop" : server_name_;
            }
            McpRegistration re_reg = api_.mcp_register(sname);
            if (re_reg.ok()) {
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    server_id_ = re_reg.server_id;
                    last_event_id_.clear();
                    state_ = "registered";
                    last_error_.clear();
                    ++reconnect_count_;
                    last_heartbeat_tp_ = std::chrono::steady_clock::now();
                    last_heartbeat_sys_tp_ = std::chrono::system_clock::now();
                    if (active_stream_cancel_) active_stream_cancel_->store(true);
                }
                sse_connected_.store(false);
                handshake_completed_.store(false);
                tools_listed_.store(false);
                cv_.notify_all();
                log("[MCP] re-registered with serverId=" + re_reg.server_id);
                emit_status();
            }
        } else {
            std::lock_guard<std::mutex> lock(state_mutex_);
            last_heartbeat_tp_ = std::chrono::steady_clock::now();
            last_heartbeat_sys_tp_ = std::chrono::system_clock::now();
        }
    }
}

void McpBridge::sse_loop() {
    int backoff_ms = 200;
    while (!stop_flag_.load(std::memory_order_relaxed)) {
        std::string sid = server_id();
        if (sid.empty()) break;

        std::string cursor;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            cursor = last_event_id_;
        }

        std::atomic<bool> local_cancel{false};
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (stop_flag_.load(std::memory_order_relaxed)) break;
            active_stream_cancel_ = &local_cancel;
        }
        struct StreamCancelGuard {
            std::mutex& mtx;
            std::atomic<bool>*& ptr;
            ~StreamCancelGuard() {
                std::lock_guard<std::mutex> lock(mtx);
                ptr = nullptr;
            }
        } cancel_guard{state_mutex_, active_stream_cancel_};

        auto stream_start = std::chrono::steady_clock::now();
        std::string initial_cursor = cursor;
        DustApiResult r = api_.mcp_stream_requests(
            sid,
            cursor,
            [&](const std::string& event_id, const Json& payload) -> bool {
                backoff_ms = 200;
                if (!event_id.empty()) {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    if (server_id_ == sid) {
                        last_event_id_ = event_id;
                    }
                }
                const Json& rpc = (payload.is_object() && payload.contains("request") && payload.get("request").is_object())
                                      ? payload.get("request")
                                      : payload;
                dispatch_rpc_async(sid, rpc);
                return !stop_flag_.load(std::memory_order_relaxed) &&
                       !local_cancel.load(std::memory_order_relaxed) &&
                       (server_id() == sid);
            },
            &local_cancel,
            [this](int status_code) {
                bool first_connect = !sse_connected_.exchange(true);
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    last_sse_status_ = status_code;
                    last_error_.clear();
                    if (state_ != "active") state_ = "listening";
                }
                cv_.notify_all();
                if (first_connect) {
                    log("[MCP] SSE /mcp/requests connected (HTTP " + std::to_string(status_code) + ")");
                }
                emit_status();
            });

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (r.status_code != 0) last_sse_status_ = r.status_code;
            // Only advance last_event_id_ if cursor actually moved forward on the SAME serverId
            if (!cursor.empty() && cursor != initial_cursor && server_id_ == sid) {
                last_event_id_ = cursor;
            }
        }

        if (stop_flag_.load(std::memory_order_relaxed)) break;
        if (local_cancel.load(std::memory_order_relaxed)) {
            backoff_ms = 50;
            continue;
        }

        // Clean Dust SSE stream cycle ("data: done" or 45s keepalive rollover) -> reconnect immediately
        if (r.ok && r.ended_with_done) {
            backoff_ms = 200;
            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - stream_start).count();
            int pace_ms = (elapsed_ms >= 200) ? 10 : 50;
            std::unique_lock<std::mutex> lk(cv_mutex_);
            cv_.wait_for(lk, std::chrono::milliseconds(pace_ms), [this]() {
                return stop_flag_.load(std::memory_order_relaxed);
            });
            continue;
        }

        if (!r.ok) {
            sse_connected_.store(false);
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                last_error_ = r.error;
                if (state_ != "active") state_ = "error";
            }
            log("[MCP] SSE error (HTTP " + std::to_string(r.status_code) + "): " + r.error);
            emit_status();

            // Registration expired or rejected -> immediately re-register and reset handshake state honestly!
            if (r.status_code == 403 || r.status_code == 404) {
                std::string sname;
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    sname = server_name_.empty() ? "dustcode-desktop" : server_name_;
                }
                McpRegistration re_reg = api_.mcp_register(sname);
                if (re_reg.ok()) {
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        server_id_ = re_reg.server_id;
                        last_event_id_.clear();
                        state_ = "registered";
                        last_error_.clear();
                        ++reconnect_count_;
                        last_heartbeat_tp_ = std::chrono::steady_clock::now();
                        last_heartbeat_sys_tp_ = std::chrono::system_clock::now();
                    }
                    handshake_completed_.store(false);
                    tools_listed_.store(false);
                    log("[MCP] re-registered after HTTP " + std::to_string(r.status_code) +
                        " -> serverId=" + re_reg.server_id);
                    emit_status();
                    backoff_ms = 200;
                    continue;
                }
            }
        }

        std::unique_lock<std::mutex> lk(cv_mutex_);
        cv_.wait_for(lk, std::chrono::milliseconds(backoff_ms), [this]() {
            return stop_flag_.load(std::memory_order_relaxed);
        });
        backoff_ms = std::min(backoff_ms * 2, 5000);
    }
}

}  // namespace dustcode
