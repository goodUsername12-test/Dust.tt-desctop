#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace dustcode {

struct ParsedUrl {
    std::string scheme;  // "http" or "https"
    std::string host;
    uint16_t port = 0;
    std::string target;  // path + optional ?query
    bool is_https = false;
};

std::optional<ParsedUrl> parse_url(std::string_view url);
std::string url_encode(std::string_view value);
std::string build_multipart_file_body(std::string_view field_name,
                                      std::string_view filename,
                                      std::string_view content_type,
                                      std::string_view file_bytes,
                                      std::string& boundary_out);

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
    int connect_timeout_ms = 15000;
    int read_timeout_ms = 120000;
    std::atomic<bool>* cancel_flag = nullptr;
};

struct HttpResponse {
    int status_code = 0;
    std::map<std::string, std::string> headers;
    std::string body;
    std::string error;
    bool cancelled = false;
    bool timed_out = false;

    bool ok() const noexcept { return error.empty() && !cancelled && status_code >= 200 && status_code < 300; }
};

class HttpClient {
public:
    using ChunkCallback = std::function<bool(std::string_view chunk)>;
    using StatusCallback = std::function<void(int status_code)>;

    HttpClient() = default;

    // Standard request/response (buffers response up to max_response_bytes).
    HttpResponse request(const HttpRequest& req) const;

    // Streaming request (e.g. SSE). Calls `on_chunk` as data arrives.
    // Returns HTTP status code and any transport error; `body` is populated only on non-2xx errors.
    HttpResponse stream(const HttpRequest& req, const ChunkCallback& on_chunk,
                        const StatusCallback& on_status = nullptr) const;

    static constexpr size_t kMaxResponseBytes = 32u * 1024u * 1024u;
};

}  // namespace dustcode
