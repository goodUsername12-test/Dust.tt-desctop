#pragma once

#include "dustcode/dust_api.hpp"
#include "dustcode/local_tools.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace dustcode {

class McpBridge {
public:
    using LogCallback = std::function<void(const std::string&)>;
    using ToolActivityCallback = std::function<void(const std::string& phase,
                                                    const std::string& tool_name,
                                                    const Json& args,
                                                    const ToolExecutionResult* result)>;

    McpBridge(const DustApiClient& api, LocalToolExecutor& tools, LogCallback log_cb = nullptr);
    ~McpBridge();

    McpBridge(const McpBridge&) = delete;
    McpBridge& operator=(const McpBridge&) = delete;

    void set_tool_activity_callback(ToolActivityCallback cb);

    // Attempts to register a client-side MCP server with Dust (requires OAuth user token).
    // Returns true if native client-side MCP is active; false if unsupported (e.g. API key 401/403).
    bool start(const std::string& server_name = "dustcode-desktop", int heartbeat_interval_sec = 90,
               std::string* error_out = nullptr);

    void stop();

    bool is_running() const noexcept { return running_.load(std::memory_order_relaxed); }
    std::string server_id() const;

    // Pure JSON-RPC 2.0 handler (also callable directly in unit tests).
    std::optional<Json> handle_jsonrpc(const Json& request);

private:
    void heartbeat_loop(int interval_sec);
    void sse_loop();
    void log(const std::string& msg);

    const DustApiClient& api_;
    LocalToolExecutor& tools_;
    LogCallback log_cb_;
    ToolActivityCallback tool_cb_;

    mutable std::mutex state_mutex_;
    std::string server_name_;
    std::string server_id_;
    std::string last_event_id_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::mutex cv_mutex_;
    std::condition_variable cv_;

    std::thread heartbeat_thread_;
    std::thread sse_thread_;
};

}  // namespace dustcode
