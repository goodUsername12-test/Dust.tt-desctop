#include "dustcode/config.hpp"
#include "dustcode/diff.hpp"
#include "dustcode/dust_api.hpp"
#include "dustcode/http_client.hpp"
#include "dustcode/json.hpp"
#include "dustcode/local_tools.hpp"
#include "dustcode/mcp_bridge.hpp"
#include "dustcode/sse_parser.hpp"
#include "dustcode/tool_loop.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketType = SOCKET;
#define INVALID_SOCK INVALID_SOCKET
#define CLOSE_SOCK(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketType = int;
#define INVALID_SOCK (-1)
#define CLOSE_SOCK(s) ::close(s)
#endif

using namespace dustcode;

namespace {

int g_passed = 0;
int g_failed = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (cond) {                                                                         \
            ++g_passed;                                                                     \
        } else {                                                                            \
            ++g_failed;                                                                     \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n"; \
        }                                                                                   \
    } while (0)

// Minimal embedded HTTP/1.1 + SSE Mock Dust Server for real end-to-end integration tests.
class MockDustServer {
public:
    MockDustServer() = default;
    ~MockDustServer() { stop(); }

    bool start() {
#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
#endif
        listen_sock_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_sock_ == INVALID_SOCK) return false;

        int yes = 1;
        ::setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&yes), sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;  // Ephemeral port

        if (::bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            CLOSE_SOCK(listen_sock_);
            listen_sock_ = INVALID_SOCK;
            return false;
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(listen_sock_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            CLOSE_SOCK(listen_sock_);
            listen_sock_ = INVALID_SOCK;
            return false;
        }
        port_ = ntohs(addr.sin_port);
        if (::listen(listen_sock_, 16) != 0) {
            CLOSE_SOCK(listen_sock_);
            listen_sock_ = INVALID_SOCK;
            return false;
        }

        stop_flag_.store(false);
        thread_ = std::thread(&MockDustServer::serve_loop, this);
        return true;
    }

    void stop() {
        stop_flag_.store(true);
        if (listen_sock_ != INVALID_SOCK) {
#ifdef _WIN32
            ::shutdown(listen_sock_, SD_BOTH);
#else
            ::shutdown(listen_sock_, SHUT_RDWR);
#endif
            CLOSE_SOCK(listen_sock_);
            listen_sock_ = INVALID_SOCK;
        }
        if (thread_.joinable()) thread_.join();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
        workers_.clear();
#ifdef _WIN32
        WSACleanup();
#endif
    }

    std::string base_url() const {
        return "http://127.0.0.1:" + std::to_string(port_);
    }

    // Observable telemetry verified by tests
    std::atomic<int> validate_action_calls{0};
    std::atomic<int> mcp_register_calls{0};
    std::atomic<int> mcp_heartbeat_calls{0};
    std::atomic<int> mcp_deregister_calls{0};
    std::atomic<int> mcp_results_calls{0};
    std::mutex data_mutex;
    std::vector<Json> mcp_results_received;
    std::string mcp_target_file_to_read;

private:
    static void send_all(SocketType fd, std::string_view data) {
        size_t off = 0;
        while (off < data.size()) {
            auto n = ::send(fd, data.data() + off, static_cast<int>(data.size() - off), 0);
            if (n <= 0) break;
            off += static_cast<size_t>(n);
        }
    }

    static void send_json(SocketType fd, int code, const std::string& body) {
        std::ostringstream oss;
        oss << "HTTP/1.1 " << code << " OK\r\n"
            << "Content-Type: application/json\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << body;
        send_all(fd, oss.str());
    }

    static void send_chunk(SocketType fd, std::string_view payload) {
        std::ostringstream oss;
        oss << std::hex << payload.size() << "\r\n";
        std::string hdr = oss.str();
        send_all(fd, hdr);
        send_all(fd, payload);
        send_all(fd, "\r\n");
    }

    void handle_client(SocketType client_fd) {
        std::string raw;
        char buf[4096];
        size_t hdr_end = std::string::npos;
        size_t content_len = 0;

        while (hdr_end == std::string::npos) {
            auto n = ::recv(client_fd, buf, static_cast<int>(sizeof(buf)), 0);
            if (n <= 0) {
                CLOSE_SOCK(client_fd);
                return;
            }
            raw.append(buf, static_cast<size_t>(n));
            hdr_end = raw.find("\r\n\r\n");
            if (raw.size() > 1024 * 1024) break;
        }
        if (hdr_end == std::string::npos) {
            CLOSE_SOCK(client_fd);
            return;
        }

        std::string hdrs = raw.substr(0, hdr_end);
        std::string body = raw.substr(hdr_end + 4);
        {
            std::istringstream iss(hdrs);
            std::string line;
            while (std::getline(iss, line)) {
                if (line.rfind("Content-Length:", 0) == 0 || line.rfind("content-length:", 0) == 0) {
                    content_len = static_cast<size_t>(std::stoull(line.substr(15)));
                }
            }
        }
        while (body.size() < content_len) {
            auto n = ::recv(client_fd, buf, static_cast<int>(sizeof(buf)), 0);
            if (n <= 0) break;
            body.append(buf, static_cast<size_t>(n));
        }

        std::istringstream fl(hdrs);
        std::string method, target;
        fl >> method >> target;

        if (method == "GET" && target.find("/assistant/agent_configurations") != std::string::npos) {
            Json resp = Json::object();
            Json arr = Json::array();
            Json a = Json::object();
            a.set("sId", "dust");
            a.set("name", "Dust");
            a.set("description", "General workspace assistant");
            a.set("status", "active");
            Json model = Json::object();
            model.set("providerId", "anthropic");
            model.set("modelId", "claude-sonnet-4");
            a.set("model", std::move(model));
            arr.push_back(std::move(a));
            resp.set("agentConfigurations", std::move(arr));
            send_json(client_fd, 200, resp.dump());
        } else if (method == "POST" && target.find("/assistant/conversations") != std::string::npos &&
                   target.find("/messages") == std::string::npos &&
                   target.find("/cancel") == std::string::npos) {
            conv_step_.store(1);
            Json resp = Json::object();
            Json conv = Json::object();
            conv.set("sId", "conv_test_001");
            resp.set("conversation", std::move(conv));
            Json msg = Json::object();
            msg.set("sId", "umsg_001");
            resp.set("message", std::move(msg));
            send_json(client_fd, 200, resp.dump());
        } else if (method == "POST" && target.find("/messages") != std::string::npos &&
                   target.find("/validate-action") == std::string::npos) {
            // Inspect tool result message to advance state machine
            if (body.find("dustcode_tool_result") != std::string::npos) {
                int s = conv_step_.load();
                conv_step_.store(s + 1);
            }
            Json resp = Json::object();
            Json msg = Json::object();
            msg.set("sId", "umsg_next");
            resp.set("message", std::move(msg));
            Json ams = Json::array();
            Json am = Json::object();
            am.set("sId", "amsg_next");
            ams.push_back(std::move(am));
            resp.set("agentMessages", std::move(ams));
            send_json(client_fd, 200, resp.dump());
        } else if (method == "POST" && target.find("/validate-action") != std::string::npos) {
            ++validate_action_calls;
            send_json(client_fd, 200, R"({"success":true})");
        } else if (method == "GET" && target.find("/assistant/conversations/conv_test_001/events") != std::string::npos) {
            std::string hdr = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
            send_all(client_fd, hdr);
            send_chunk(client_fd, ":connect\n\n");

            int step = conv_step_.load();
            if (step == 1) {
                // Step 1: ask server action approval, then emit write_file local tool call
                send_chunk(client_fd, "data: {\"eventId\":\"1-1\",\"data\":{\"type\":\"agent_message_new\",\"messageId\":\"amsg_1\"}}\n\n");
                send_chunk(client_fd, "data: {\"eventId\":\"1-2\",\"data\":{\"type\":\"tool_approve_execution\",\"messageId\":\"amsg_1\",\"actionId\":\"act_gh_1\",\"toolName\":\"github_search\"}}\n\n");
                std::string tok = "<dustcode_tool>{\"name\":\"write_file\",\"arguments\":{\"path\":\"hello.txt\",\"content\":\"line1\\nline2\\n\"}}</dustcode_tool>";
                Json ev = Json::object();
                ev.set("eventId", "1-3");
                Json d = Json::object();
                d.set("type", "generation_tokens");
                d.set("classification", "tokens");
                d.set("text", tok);
                ev.set("data", std::move(d));
                send_chunk(client_fd, "data: " + ev.dump() + "\n\n");
                send_chunk(client_fd, "data: {\"eventId\":\"1-4\",\"data\":{\"type\":\"agent_message_success\",\"message\":{\"sId\":\"amsg_1\"}}}\n\n");
            } else if (step == 2) {
                // Step 2: edit_file + run_command
                std::string tok = "<dustcode_tool>{\"name\":\"edit_file\",\"arguments\":{\"path\":\"hello.txt\",\"old_string\":\"line2\",\"new_string\":\"line2_edited\"}}</dustcode_tool>";
                Json ev = Json::object();
                ev.set("eventId", "2-1");
                Json d = Json::object();
                d.set("type", "generation_tokens");
                d.set("classification", "tokens");
                d.set("text", tok);
                ev.set("data", std::move(d));
                send_chunk(client_fd, "data: " + ev.dump() + "\n\n");
                send_chunk(client_fd, "data: {\"eventId\":\"2-2\",\"data\":{\"type\":\"agent_message_success\",\"message\":{\"sId\":\"amsg_2\"}}}\n\n");
            } else {
                // Step 3: final answer
                send_chunk(client_fd, "data: {\"eventId\":\"3-1\",\"data\":{\"type\":\"generation_tokens\",\"classification\":\"tokens\",\"text\":\"All local edits completed!\"}}\n\n");
                send_chunk(client_fd, "data: {\"eventId\":\"3-2\",\"data\":{\"type\":\"agent_message_success\",\"message\":{\"sId\":\"amsg_3\",\"content\":\"All local edits completed!\"}}}\n\n");
            }
            send_all(client_fd, "0\r\n\r\n");
        } else if (method == "POST" && target.find("/mcp/register") != std::string::npos) {
            ++mcp_register_calls;
            send_json(client_fd, 200, R"({"serverId":"srv_local_99","expiresAt":"2026-12-02T23:00:00Z"})");
        } else if (method == "POST" && target.find("/mcp/heartbeat") != std::string::npos) {
            ++mcp_heartbeat_calls;
            send_json(client_fd, 200, R"({"success":true,"expiresAt":"2026-12-02T23:05:00Z"})");
        } else if (method == "POST" && target.find("/mcp/deregister") != std::string::npos) {
            ++mcp_deregister_calls;
            send_json(client_fd, 200, R"({"success":true})");
        } else if (method == "POST" && target.find("/mcp/results") != std::string::npos) {
            ++mcp_results_calls;
            if (auto p = Json::parse(body)) {
                std::lock_guard<std::mutex> lock(data_mutex);
                mcp_results_received.push_back(*p);
            }
            send_json(client_fd, 200, R"({"success":true})");
        } else if (method == "GET" && target.find("/mcp/requests") != std::string::npos) {
            std::string hdr = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
            send_all(client_fd, hdr);
            send_chunk(client_fd, ":connect\n\n");

            if (!mcp_pushed_.exchange(true)) {
                // Push initialize, tools/list, and tools/call(read_file)
                send_chunk(client_fd, "data: {\"eventId\":\"m-1\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}}\n\n");
                send_chunk(client_fd, "data: {\"eventId\":\"m-2\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\",\"params\":{}}}\n\n");

                std::string fpath;
                {
                    std::lock_guard<std::mutex> lock(data_mutex);
                    fpath = mcp_target_file_to_read;
                }
                Json call_ev = Json::object();
                call_ev.set("eventId", "m-3");
                Json rpc = Json::object();
                rpc.set("jsonrpc", "2.0");
                rpc.set("id", 3);
                rpc.set("method", "tools/call");
                Json params = Json::object();
                params.set("name", "read_file");
                Json args = Json::object();
                args.set("path", fpath);
                params.set("arguments", std::move(args));
                rpc.set("params", std::move(params));
                call_ev.set("data", std::move(rpc));
                send_chunk(client_fd, "data: " + call_ev.dump() + "\n\n");
            }
            send_chunk(client_fd, "data: done\n\n");
            send_all(client_fd, "0\r\n\r\n");
        } else {
            send_json(client_fd, 404, R"({"error":{"message":"not found"}})");
        }

        CLOSE_SOCK(client_fd);
    }

    void serve_loop() {
        while (!stop_flag_.load()) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(listen_sock_, &rfds);
            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 100000;
            #ifdef _WIN32
            int nfds = 0;
#else
            int nfds = listen_sock_ + 1;
#endif
            int sr = ::select(nfds, &rfds, nullptr, nullptr, &tv);
            if (sr <= 0) continue;
            sockaddr_in cli{};
            socklen_t clen = sizeof(cli);
            SocketType cfd = ::accept(listen_sock_, reinterpret_cast<sockaddr*>(&cli), &clen);
            if (cfd == INVALID_SOCK) break;
            workers_.emplace_back(&MockDustServer::handle_client, this, cfd);
        }
    }

    SocketType listen_sock_ = INVALID_SOCK;
    uint16_t port_ = 0;
    std::atomic<bool> stop_flag_{false};
    std::atomic<int> conv_step_{0};
    std::atomic<bool> mcp_pushed_{false};
    std::thread thread_;
    std::vector<std::thread> workers_;
};

void test_json() {
    std::string err;
    auto parsed = Json::parse(R"({"str":"hello\n\"world\" \u041F\u0440\u0438\u0432\u0435\u0442 \uD83D\uDE00","num":42,"flt":3.5,"ok":true,"nil":null,"arr":[1,2,3]})", &err);
    CHECK(parsed.has_value());
    CHECK(err.empty());
    CHECK(parsed->get("num").as_int() == 42);
    CHECK(parsed->get("flt").as_double() == 3.5);
    CHECK(parsed->get("ok").as_bool() == true);
    CHECK(parsed->get("nil").is_null());
    CHECK(parsed->get("arr").size() == 3);
    CHECK(parsed->get("missing_key").is_null());
    CHECK(parsed->get("str").as_string().find("Привет") != std::string::npos);

    // Round-trip serialization
    auto reparsed = Json::parse(parsed->dump(2));
    CHECK(reparsed.has_value());
    CHECK(*reparsed == *parsed);

    // Depth limit crash protection (200 nested arrays must NOT stack overflow)
    std::string deep(200, '[');
    deep.append(200, ']');
    auto deep_res = Json::parse(deep, &err);
    CHECK(!deep_res.has_value());
    CHECK(!err.empty());

    // Malformed JSON rejected safely
    CHECK(!Json::parse("").has_value());
    CHECK(!Json::parse("{bad}").has_value());
    CHECK(!Json::parse("{\"a\":1} trailing").has_value());
    CHECK(!Json::parse("\"unterminated").has_value());
    CHECK(!Json::parse("01").has_value());
}

void test_sse_parser() {
    std::vector<SseEvent> events;
    SseParser parser([&](const SseEvent& ev) {
        events.push_back(ev);
        return true;
    });

    std::string raw = ":connect\r\n\r\nid: 1-0\nevent: msg\ndata: line1\ndata: line2\n\ndata: done\n\n";
    // Feed 1 byte at a time to stress chunk boundary handling
    for (char c : raw) {
        CHECK(parser.feed(std::string_view(&c, 1)));
    }
    CHECK(parser.finish());
    CHECK(events.size() == 2);
    CHECK(events[0].id == "1-0");
    CHECK(events[0].event == "msg");
    CHECK(events[0].data == "line1\nline2");
    CHECK(events[1].data == "done");
}

void test_diff_and_url() {
    std::string d = generate_unified_diff("a.txt", "alpha\nbeta\ngamma\n", "alpha\nBETA\ngamma\n", 1, false);
    CHECK(d.find("-beta") != std::string::npos);
    CHECK(d.find("+BETA") != std::string::npos);
    CHECK(generate_unified_diff("a.txt", "same\n", "same\n", 3, false).empty());

    auto u1 = parse_url("https://dust.tt/api/v1/w/abc/agents?view=all");
    CHECK(u1.has_value());
    CHECK(u1->is_https);
    CHECK(u1->host == "dust.tt");
    CHECK(u1->port == 443);
    CHECK(u1->target == "/api/v1/w/abc/agents?view=all");

    auto u2 = parse_url("http://127.0.0.1:9999/test");
    CHECK(u2.has_value());
    CHECK(!u2->is_https);
    CHECK(u2->port == 9999);

    CHECK(!parse_url("ftp://example.com").has_value());
    CHECK(!parse_url("not-a-url").has_value());
    CHECK(url_encode("a b/c?d") == "a%20b%2Fc%3Fd");
}

void test_local_tools_and_config() {
    auto tmp_dir = std::filesystem::temp_directory_path() / "dustcode_unit_test_ws";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    // Config save/load
    AppConfig cfg;
    cfg.workspace_id = "ws_123";
    cfg.access_token = "sk-secret-test-token";
    cfg.auth_mode = AuthMode::ApiKey;
    cfg.region = "eu";
    cfg.approval_mode = ApprovalMode::AutoEdit;
    auto cfg_path = tmp_dir / "cfg.json";
    CHECK(save_config(cfg, cfg_path));
    AppConfig loaded = load_config(cfg_path);
    CHECK(loaded.workspace_id == "ws_123");
    CHECK(loaded.access_token == "sk-secret-test-token");
    CHECK(loaded.region == "eu");
    CHECK(loaded.api_base_url() == "https://eu.dust.tt");
    CHECK(loaded.approval_mode == ApprovalMode::AutoEdit);

    // LocalToolExecutor tests
    LocalToolExecutor tools(tmp_dir, ApprovalMode::FullAuto, false, 5);

    // Path traversal blocked
    Json bad_args = Json::object();
    bad_args.set("path", "../../etc/passwd");
    auto trav = tools.execute("read_file", bad_args);
    CHECK(!trav.ok);
    CHECK(trav.output.find("Access denied") != std::string::npos);

    // write_file + read_file
    Json wargs = Json::object();
    wargs.set("path", "sub/sample.cpp");
    wargs.set("content", "int main() {\n    return 0;\n}\n");
    auto wr = tools.execute("write_file", wargs);
    CHECK(wr.ok);

    Json rargs = Json::object();
    rargs.set("path", "sub/sample.cpp");
    rargs.set("offset", 2);
    rargs.set("limit", 1);
    auto rr = tools.execute("read_file", rargs);
    CHECK(rr.ok);
    CHECK(rr.output.find("2:     return 0;") != std::string::npos);

    // edit_file unique match
    Json eargs = Json::object();
    eargs.set("path", "sub/sample.cpp");
    eargs.set("old_string", "return 0;");
    eargs.set("new_string", "return 42;");
    auto er = tools.execute("edit_file", eargs);
    CHECK(er.ok);
    CHECK(er.diff_preview.find("+    return 42;") != std::string::npos);

    // Binary file refused cleanly
    {
        std::ofstream bin(tmp_dir / "bin.dat", std::ios::binary);
        const char bytes[] = {'E', 'L', 'F', '\0', 1, 2, 3};
        bin.write(bytes, sizeof(bytes));
    }
    Json bargs = Json::object();
    bargs.set("path", "bin.dat");
    auto br = tools.execute("read_file", bargs);
    CHECK(!br.ok);
    CHECK(br.output.find("binary") != std::string::npos);

    // glob_files & grep_search
    CHECK(LocalToolExecutor::glob_match("**/*.cpp", "sub/sample.cpp"));
    CHECK(!LocalToolExecutor::glob_match("*.cpp", "sub/sample.cpp"));
    Json gargs = Json::object();
    gargs.set("pattern", "**/*.cpp");
    auto gr = tools.execute("glob_files", gargs);
    CHECK(gr.ok);
    CHECK(gr.output.find("sub/sample.cpp") != std::string::npos);

    Json grepa = Json::object();
    grepa.set("pattern", "return 42");
    auto grepr = tools.execute("grep_search", grepa);
    CHECK(grepr.ok);
    CHECK(grepr.output.find("sub/sample.cpp:2:") != std::string::npos);

    // Invalid regex must NOT throw or crash
    Json bad_re = Json::object();
    bad_re.set("pattern", "[unclosed");
    auto bad_re_res = tools.execute("grep_search", bad_re);
    CHECK(!bad_re_res.ok);
    CHECK(bad_re_res.output.find("Invalid regular expression") != std::string::npos);

    // run_command stdout capture + exit code
    Json cmd_ok = Json::object();
    cmd_ok.set("command", "echo dustcode_hello");
    auto cr = tools.execute("run_command", cmd_ok);
    CHECK(cr.ok);
    CHECK(cr.output.find("exit_code: 0") != std::string::npos);
    CHECK(cr.output.find("dustcode_hello") != std::string::npos);

    // run_command timeout enforcement (must kill child cleanly!)
    Json cmd_slow = Json::object();
#ifdef _WIN32
    cmd_slow.set("command", "ping -n 10 127.0.0.1 >nul");
#else
    cmd_slow.set("command", "sleep 10");
#endif
    cmd_slow.set("timeout_sec", 1);
    auto t0 = std::chrono::steady_clock::now();
    auto slow_r = tools.execute("run_command", cmd_slow);
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    CHECK(!slow_r.ok);
    CHECK(slow_r.output.find("timed out") != std::string::npos);
    CHECK(elapsed_ms < 5000);

    // delete_file
    Json dargs = Json::object();
    dargs.set("path", "bin.dat");
    auto dr = tools.execute("delete_file", dargs);
    CHECK(dr.ok);
    CHECK(!std::filesystem::exists(tmp_dir / "bin.dat"));

    std::filesystem::remove_all(tmp_dir, ec);
}

void test_live_mock_dust_integration() {
    MockDustServer server;
    CHECK(server.start());

    auto ws_dir = std::filesystem::temp_directory_path() / "dustcode_e2e_ws";
    std::error_code ec;
    std::filesystem::remove_all(ws_dir, ec);
    std::filesystem::create_directories(ws_dir, ec);

    // 1. Test API-Key mode: list_agents + multi-round autonomous local tool loop + server action approval
    {
        AppConfig cfg;
        cfg.workspace_id = "w_mock";
        cfg.access_token = "sk-mock-key";
        cfg.auth_mode = AuthMode::ApiKey;
        cfg.custom_api_url = server.base_url();
        cfg.approval_mode = ApprovalMode::FullAuto;

        DustApiClient api(cfg);
        std::vector<AgentInfo> agents;
        auto lr = api.list_agents(agents);
        CHECK(lr.ok);
        CHECK(agents.size() == 1);
        CHECK(agents[0].sid == "dust");

        LocalToolExecutor tools(ws_dir, ApprovalMode::FullAuto, false, 15);
        AgentSession session(api, tools);
        std::string mode_note;
        session.start_bridge(&mode_note);
        CHECK(!session.is_native_mcp_active());

        std::string collected_tokens;
        TurnCallbacks cb;
        cb.on_token = [&](std::string_view t) { collected_tokens.append(t); };

        TurnResult tr = session.send_turn("Create hello.txt and update line2", cb);
        CHECK(tr.ok);
        CHECK(tr.conversation_id == "conv_test_001");
        CHECK(tr.local_tool_calls_executed == 2);
        CHECK(tr.final_text.find("All local edits completed!") != std::string::npos);
        CHECK(server.validate_action_calls.load() == 1);

        // Confirm real file on disk reflects both write_file and edit_file!
        std::ifstream ifs(ws_dir / "hello.txt");
        std::ostringstream ss;
        ss << ifs.rdbuf();
        CHECK(ss.str() == "line1\nline2_edited\n");
    }

    // 2. Test Native Client-Side MCP mode (OAuth token): register -> heartbeat -> SSE requests -> results -> deregister
    {
        server.mcp_target_file_to_read = "hello.txt";

        AppConfig cfg;
        cfg.workspace_id = "w_mock";
        cfg.access_token = "oauth_mock_token";
        cfg.auth_mode = AuthMode::OAuthToken;
        cfg.custom_api_url = server.base_url();

        DustApiClient api(cfg);
        LocalToolExecutor tools(ws_dir, ApprovalMode::FullAuto, false, 15);
        McpBridge bridge(api, tools);
        std::string err;
        CHECK(bridge.start("dustcode-test", 1, &err));
        CHECK(bridge.is_running());
        CHECK(bridge.server_id() == "srv_local_99");

        // Wait up to 3s for initialize + tools/list + tools/call(read_file) results and >= 1 heartbeat
        for (int i = 0; i < 60; ++i) {
            if (server.mcp_results_calls.load() >= 3 && server.mcp_heartbeat_calls.load() >= 1) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        bridge.stop();

        CHECK(server.mcp_register_calls.load() == 1);
        CHECK(server.mcp_heartbeat_calls.load() >= 1);
        CHECK(server.mcp_deregister_calls.load() == 1);
        CHECK(server.mcp_results_calls.load() >= 3);

        // Verify the read_file tool call actually returned "line2_edited" back to Dust!
        bool found_read_file_result = false;
        {
            std::lock_guard<std::mutex> lock(server.data_mutex);
            for (const auto& payload : server.mcp_results_received) {
                std::string dumped = payload.dump();
                if (dumped.find("line2_edited") != std::string::npos) {
                    found_read_file_result = true;
                }
            }
        }
        CHECK(found_read_file_result);
    }

    server.stop();
    std::filesystem::remove_all(ws_dir, ec);
}

}  // namespace

int main() {
    std::cout << "Running test_json...\n" << std::flush;
    test_json();
    std::cout << "Running test_sse_parser...\n" << std::flush;
    test_sse_parser();
    std::cout << "Running test_diff_and_url...\n" << std::flush;
    test_diff_and_url();
    std::cout << "Running test_local_tools_and_config...\n" << std::flush;
    test_local_tools_and_config();
    std::cout << "Running test_live_mock_dust_integration...\n" << std::flush;
    test_live_mock_dust_integration();

    std::cout << "DustCode test summary: " << g_passed << " passed, " << g_failed << " failed.\n";
    return (g_failed == 0) ? 0 : 1;
}
