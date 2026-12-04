#pragma once

#include "dustcode/dust_api.hpp"
#include "dustcode/local_tools.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dustcode {

struct McpDiagnostics {
    std::string state = "disconnected";  // disconnected | registered | listening | active | error
    std::string server_id;
    bool running = false;
    bool sse_connected = false;
    bool handshake_completed = false;
    bool tools_listed = false;
    int initialize_count = 0;
    int tools_list_count = 0;
    int tool_call_count = 0;
    int reconnect_count = 0;
    int result_retry_count = 0;
    int last_sse_status = 0;
    int last_result_status = 0;
    std::string last_error;
    std::vector<std::string> recent_events;

    Json to_json() const;
};

class McpBridge {
public:
    using LogCallback = std::function<void(const std::string&)>;
    using StatusCallback = std::function<void(const McpDiagnostics&)>;
    using ToolActivityCallback = std::function<void(const std::string& phase,
                                                    const std::string& tool_name,
                                                    const Json& args,
                                                    const ToolExecutionResult* result)>;

    McpBridge(const DustApiClient& api, LocalToolExecutor& tools, LogCallback log_cb = nullptr);
    ~McpBridge();

    McpBridge(const McpBridge&) = delete;
    McpBridge& operator=(const McpBridge&) = delete;

    void set_tool_activity_callback(ToolActivityCallback cb);
    void set_status_callback(StatusCallback cb);

    bool start(const std::string& server_name = "dustcode-desktop", int heartbeat_interval_sec = 90,
               std::string* error_out = nullptr);

    void stop();
    bool ensure_ready_before_turn();

    bool is_running() const noexcept { return running_.load(std::memory_order_relaxed); }
    bool is_sse_connected() const noexcept { return sse_connected_.load(std::memory_order_relaxed); }
    bool has_served_tools_list() const noexcept { return tools_listed_.load(std::memory_order_relaxed); }
    std::string server_id() const;
    McpDiagnostics diagnostics() const;

    // Pure JSON-RPC 2.0 handler (also callable directly in unit tests).
    std::optional<Json> handle_jsonrpc(const Json& request);

private:
    struct ToolWorker {
        std::atomic<bool> finished{false};
        std::thread thread;
    };

    void heartbeat_loop(int interval_sec);
    void sse_loop();
    void dispatch_rpc_async(const std::string& sid, const Json& rpc);
    DustApiResult submit_result_with_retry(const std::string& sid, const Json& response, const std::string& rpc_method);
    void reap_finished_workers_locked();
    void log(const std::string& msg);
    void record_event(const std::string& line);
    void emit_status();

    const DustApiClient& api_;
    LocalToolExecutor& tools_;
    LogCallback log_cb_;
    StatusCallback status_cb_;
    ToolActivityCallback tool_cb_;

    mutable std::mutex state_mutex_;
    std::string server_name_;
    std::string server_id_;
    std::string last_event_id_;
    std::string state_ = "disconnected";
    std::string last_error_;
    int initialize_count_ = 0;
    int tools_list_count_ = 0;
    int tool_call_count_ = 0;
    int reconnect_count_ = 0;
    int result_retry_count_ = 0;
    int last_sse_status_ = 0;
    int last_result_status_ = 0;
    std::vector<std::string> recent_events_;
    std::chrono::steady_clock::time_point last_heartbeat_tp_{};
    std::chrono::system_clock::time_point last_heartbeat_sys_tp_{};
    std::atomic<bool>* active_stream_cancel_ = nullptr;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::atomic<bool> sse_connected_{false};
    std::atomic<bool> handshake_completed_{false};
    std::atomic<bool> tools_listed_{false};
    std::mutex cv_mutex_;
    std::condition_variable cv_;

    std::mutex workers_mutex_;
    std::vector<std::unique_ptr<ToolWorker>> tool_workers_;

    std::thread heartbeat_thread_;
    std::thread sse_thread_;
};

}  // namespace dustcode
