#include "dustcode/mcp_bridge.hpp"

#include <algorithm>
#include <chrono>

namespace dustcode {

McpBridge::McpBridge(const DustApiClient& api, LocalToolExecutor& tools, LogCallback log_cb)
    : api_(api), tools_(tools), log_cb_(std::move(log_cb)) {}

McpBridge::~McpBridge() {
    stop();
}

void McpBridge::set_tool_activity_callback(ToolActivityCallback cb) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    tool_cb_ = std::move(cb);
}

void McpBridge::log(const std::string& msg) {
    if (log_cb_) log_cb_(msg);
}

std::string McpBridge::server_id() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return server_id_;
}

bool McpBridge::start(const std::string& server_name, int heartbeat_interval_sec, std::string* error_out) {
    if (running_.load()) return true;

    McpRegistration reg = api_.mcp_register(server_name);
    if (!reg.ok()) {
        if (error_out) *error_out = reg.error;
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        server_name_ = server_name;
        server_id_ = reg.server_id;
        last_event_id_.clear();
    }
    stop_flag_.store(false);
    running_.store(true);

    int interval = (heartbeat_interval_sec < 1) ? 1 : heartbeat_interval_sec;
    heartbeat_thread_ = std::thread(&McpBridge::heartbeat_loop, this, interval);
    sse_thread_ = std::thread(&McpBridge::sse_loop, this);
    return true;
}

void McpBridge::stop() {
    if (!running_.exchange(false)) return;

    stop_flag_.store(true);
    cv_.notify_all();

    if (heartbeat_thread_.joinable()) heartbeat_thread_.join();
    if (sse_thread_.joinable()) sse_thread_.join();

    {
        std::vector<std::thread> to_join;
        {
            std::lock_guard<std::mutex> lk(workers_mutex_);
            to_join.swap(tool_workers_);
        }
        for (auto& t : to_join) {
            if (t.joinable()) t.join();
        }
    }

    std::string sid = server_id();
    if (!sid.empty()) {
        api_.mcp_deregister(sid);
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    server_id_.clear();
}

std::optional<Json> McpBridge::handle_jsonrpc(const Json& request) {
    if (!request.is_object()) return std::nullopt;
    std::string method = request.get("method").as_string_or("");
    if (method.empty()) return std::nullopt;

    bool has_id = request.contains("id") && !request.get("id").is_null();
    if (!has_id) {
        return std::nullopt;
    }

    Json resp = Json::object();
    resp.set("jsonrpc", "2.0");
    resp.set("id", request.get("id"));

    if (method == "initialize") {
        Json result = Json::object();
        result.set("protocolVersion", "2025-03-26");
        Json caps = Json::object();
        caps.set("tools", Json::object());
        result.set("capabilities", std::move(caps));
        Json server_info = Json::object();
        server_info.set("name", "dustcode-desktop");
        server_info.set("version", "2.1.0");
        result.set("serverInfo", std::move(server_info));
        resp.set("result", std::move(result));
        return resp;
    }

    if (method == "ping") {
        resp.set("result", Json::object());
        return resp;
    }

    if (method == "tools/list") {
        Json result = Json::object();
        result.set("tools", LocalToolExecutor::mcp_tool_definitions_for_workspace(tools_.workspace_root().string()));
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
        }
        log("[MCP] tool call: " + tool_name);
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

void McpBridge::dispatch_rpc_async(const std::string& sid, const Json& rpc) {
    std::string method = rpc.get("method").as_string_or("");
    if (method != "tools/call") {
        auto response = handle_jsonrpc(rpc);
        if (response.has_value()) {
            DustApiResult post = api_.mcp_submit_result(sid, *response);
            if (!post.ok) {
                log("[MCP] failed to submit result: " + post.error);
            }
        }
        return;
    }

    // Run tools/call asynchronously so parallel file reads, edits awaiting UI approval,
    // or long builds never stall the MCP SSE reader loop.
    std::lock_guard<std::mutex> lk(workers_mutex_);
    if (stop_flag_.load(std::memory_order_relaxed)) return;
    if (tool_workers_.size() >= 16) {
        for (auto& t : tool_workers_) {
            if (t.joinable()) t.join();
        }
        tool_workers_.clear();
    }
    tool_workers_.emplace_back([this, sid, rpc]() {
        auto response = handle_jsonrpc(rpc);
        if (response.has_value() && !stop_flag_.load(std::memory_order_relaxed)) {
            DustApiResult post = api_.mcp_submit_result(sid, *response);
            if (!post.ok) {
                log("[MCP] failed to submit tool result: " + post.error);
            }
        }
    });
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
            log("[MCP] heartbeat warning: " + hb.error + "; attempting re-registration");
            std::string sname;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                sname = server_name_.empty() ? "dustcode-desktop" : server_name_;
            }
            McpRegistration re_reg = api_.mcp_register(sname);
            if (re_reg.ok()) {
                std::lock_guard<std::mutex> lock(state_mutex_);
                server_id_ = re_reg.server_id;
                last_event_id_.clear();
                log("[MCP] re-registered with serverId=" + re_reg.server_id);
            }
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

        DustApiResult r = api_.mcp_stream_requests(
            sid,
            cursor,
            [&](const std::string& event_id, const Json& payload) -> bool {
                backoff_ms = 200;
                if (!event_id.empty()) {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    last_event_id_ = event_id;
                }
                const Json& rpc = (payload.is_object() && payload.contains("request") && payload.get("request").is_object())
                                      ? payload.get("request")
                                      : payload;
                dispatch_rpc_async(sid, rpc);
                return !stop_flag_.load(std::memory_order_relaxed) && (server_id() == sid);
            },
            &stop_flag_);

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!cursor.empty() && server_id_ == sid) last_event_id_ = cursor;
        }

        if (stop_flag_.load(std::memory_order_relaxed)) break;
        if (!r.ok && r.status_code != 0) {
            log("[MCP] stream reconnecting after error: " + r.error);
        }

        std::unique_lock<std::mutex> lk(cv_mutex_);
        cv_.wait_for(lk, std::chrono::milliseconds(backoff_ms), [this]() {
            return stop_flag_.load(std::memory_order_relaxed);
        });
        backoff_ms = std::min(backoff_ms * 2, 5000);
    }
}

}  // namespace dustcode
