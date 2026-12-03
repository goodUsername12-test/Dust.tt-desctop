#include "dustcode/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace dustcode {
namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string trim_ascii(std::string_view s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return std::string(s.substr(b, e - b));
}

bool is_cancelled(std::atomic<bool>* flag) noexcept {
    return flag != nullptr && flag->load(std::memory_order_relaxed);
}

#ifdef _WIN32

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return L"";
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return L"";
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return "";
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

class WinHttpHandle {
public:
    WinHttpHandle() noexcept = default;
    explicit WinHttpHandle(HINTERNET h) noexcept : h_(h) {}
    ~WinHttpHandle() { reset(); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    WinHttpHandle(WinHttpHandle&& o) noexcept : h_(o.h_) { o.h_ = nullptr; }
    WinHttpHandle& operator=(WinHttpHandle&& o) noexcept {
        if (this != &o) {
            reset();
            h_ = o.h_;
            o.h_ = nullptr;
        }
        return *this;
    }
    void reset(HINTERNET h = nullptr) noexcept {
        if (h_) WinHttpCloseHandle(h_);
        h_ = h;
    }
    HINTERNET get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != nullptr; }

private:
    HINTERNET h_ = nullptr;
};

std::string format_win32_error(DWORD code) {
    return "WinHTTP error code " + std::to_string(code);
}

HttpResponse winhttp_execute(const HttpRequest& req, const HttpClient::ChunkCallback* on_chunk,
                             const HttpClient::StatusCallback* on_status) {
    HttpResponse resp;
    auto parsed = parse_url(req.url);
    if (!parsed) {
        resp.error = "Invalid URL: " + req.url;
        return resp;
    }
    if (is_cancelled(req.cancel_flag)) {
        resp.cancelled = true;
        return resp;
    }

    WinHttpHandle session(WinHttpOpen(L"DustCode/1.0",
                                      WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS,
                                      0));
    if (!session) {
        resp.error = "WinHttpOpen failed: " + format_win32_error(GetLastError());
        return resp;
    }

    int recv_timeout = req.read_timeout_ms > 0 ? req.read_timeout_ms : 0;
    WinHttpSetTimeouts(session.get(), req.connect_timeout_ms, req.connect_timeout_ms, 30000, recv_timeout);

    std::wstring host_w = utf8_to_wide(parsed->host);
    WinHttpHandle connect(WinHttpConnect(session.get(), host_w.c_str(), parsed->port, 0));
    if (!connect) {
        resp.error = "WinHttpConnect failed: " + format_win32_error(GetLastError());
        return resp;
    }

    std::wstring method_w = utf8_to_wide(req.method);
    std::wstring target_w = utf8_to_wide(parsed->target);
    DWORD flags = parsed->is_https ? WINHTTP_FLAG_SECURE : 0;

    WinHttpHandle request(WinHttpOpenRequest(connect.get(),
                                             method_w.c_str(),
                                             target_w.c_str(),
                                             nullptr,
                                             WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             flags));
    if (!request) {
        resp.error = "WinHttpOpenRequest failed: " + format_win32_error(GetLastError());
        return resp;
    }

    std::wstring header_block;
    for (const auto& kv : req.headers) {
        header_block += utf8_to_wide(kv.first);
        header_block += L": ";
        header_block += utf8_to_wide(kv.second);
        header_block += L"\r\n";
    }
    if (!header_block.empty()) {
        WinHttpAddRequestHeaders(request.get(),
                                 header_block.c_str(),
                                 static_cast<DWORD>(header_block.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const void* body_ptr = req.body.empty() ? WINHTTP_NO_REQUEST_DATA : req.body.data();
    DWORD body_len = static_cast<DWORD>(req.body.size());
    if (!WinHttpSendRequest(request.get(),
                            WINHTTP_NO_ADDITIONAL_HEADERS,
                            0,
                            const_cast<void*>(body_ptr),
                            body_len,
                            body_len,
                            0)) {
        resp.error = "WinHttpSendRequest failed: " + format_win32_error(GetLastError());
        return resp;
    }

    if (!WinHttpReceiveResponse(request.get(), nullptr)) {
        resp.error = "WinHttpReceiveResponse failed: " + format_win32_error(GetLastError());
        return resp;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (WinHttpQueryHeaders(request.get(),
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX,
                            &status,
                            &status_size,
                            WINHTTP_NO_HEADER_INDEX)) {
        resp.status_code = static_cast<int>(status);
    }

    // Read response headers
    DWORD raw_hdr_size = 0;
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                        nullptr, &raw_hdr_size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && raw_hdr_size > 0) {
        std::wstring raw_hdrs(raw_hdr_size / sizeof(wchar_t), L'\0');
        if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                raw_hdrs.data(), &raw_hdr_size, WINHTTP_NO_HEADER_INDEX)) {
            std::string utf8_hdrs = wide_to_utf8(raw_hdrs);
            std::istringstream iss(utf8_hdrs);
            std::string line;
            bool first = true;
            while (std::getline(iss, line)) {
                if (first) {
                    first = false;
                    continue;
                }
                size_t colon = line.find(':');
                if (colon != std::string::npos) {
                    resp.headers[to_lower_ascii(trim_ascii(line.substr(0, colon)))] =
                        trim_ascii(line.substr(colon + 1));
                }
            }
        }
    }

    // Cooperative cancellation watcher so blocking WinHttpReadData unblocks promptly on Ctrl+C / stop()
    std::mutex cancel_mtx;
    std::condition_variable cancel_cv;
    bool read_finished = false;
    std::thread cancel_watcher;
    if (req.cancel_flag != nullptr) {
        cancel_watcher = std::thread([&]() {
            std::unique_lock<std::mutex> lk(cancel_mtx);
            while (!read_finished) {
                if (is_cancelled(req.cancel_flag)) {
                    request.reset();
                    break;
                }
                cancel_cv.wait_for(lk, std::chrono::milliseconds(50));
            }
        });
    }
    struct WatcherJoiner {
        std::mutex& mtx;
        std::condition_variable& cv;
        bool& done;
        std::thread& t;
        ~WatcherJoiner() {
            {
                std::lock_guard<std::mutex> lk(mtx);
                done = true;
            }
            cv.notify_all();
            if (t.joinable()) t.join();
        }
    } joiner{cancel_mtx, cancel_cv, read_finished, cancel_watcher};

    if (on_status != nullptr && *on_status && resp.status_code > 0) {
        (*on_status)(resp.status_code);
    }

    const bool stream_mode = (on_chunk != nullptr && resp.status_code >= 200 && resp.status_code < 300);
    std::vector<char> buf(8192);
    size_t total_buffered = 0;

    while (true) {
        if (is_cancelled(req.cancel_flag)) {
            resp.cancelled = true;
            break;
        }
        HINTERNET hreq = nullptr;
        {
            std::lock_guard<std::mutex> lk(cancel_mtx);
            hreq = request.get();
        }
        if (!hreq) {
            resp.cancelled = true;
            break;
        }
        // CRITICAL on Windows: in synchronous WinHTTP, calling WinHttpReadData directly with an
        // 8192-byte buffer tries to fill all 8192 bytes before returning unless EOF is reached.
        // Calling WinHttpQueryDataAvailable first unblocks as soon as >= 1 byte arrives on SSE
        // streams (/mcp/requests and /events) and tells us the exact available byte count.
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hreq, &avail)) {
            DWORD err = GetLastError();
            if (is_cancelled(req.cancel_flag)) {
                resp.cancelled = true;
            } else if (err == ERROR_WINHTTP_TIMEOUT) {
                resp.timed_out = true;
                resp.error = "WinHTTP receive timeout";
            } else {
                resp.error = "WinHttpQueryDataAvailable failed: " + format_win32_error(err);
            }
            break;
        }
        if (avail == 0) {
            break;
        }

        DWORD remaining = avail;
        bool stop_loop = false;
        while (remaining > 0) {
            if (is_cancelled(req.cancel_flag)) {
                resp.cancelled = true;
                stop_loop = true;
                break;
            }
            DWORD to_read = std::min<DWORD>(remaining, static_cast<DWORD>(buf.size()));
            DWORD bytes_read = 0;
            if (!WinHttpReadData(hreq, buf.data(), to_read, &bytes_read)) {
                DWORD err = GetLastError();
                if (is_cancelled(req.cancel_flag)) {
                    resp.cancelled = true;
                } else if (err == ERROR_WINHTTP_TIMEOUT) {
                    resp.timed_out = true;
                    resp.error = "WinHTTP receive timeout";
                } else {
                    resp.error = "WinHttpReadData failed: " + format_win32_error(err);
                }
                stop_loop = true;
                break;
            }
            if (bytes_read == 0) {
                stop_loop = true;
                break;
            }
            remaining = (bytes_read <= remaining) ? (remaining - bytes_read) : 0;
            std::string_view chunk(buf.data(), bytes_read);
            if (stream_mode) {
                if (!(*on_chunk)(chunk)) {
                    stop_loop = true;
                    break;
                }
            } else {
                if (total_buffered + chunk.size() > HttpClient::kMaxResponseBytes) {
                    resp.error = "HTTP response exceeded maximum allowed size";
                    stop_loop = true;
                    break;
                }
                resp.body.append(chunk);
                total_buffered += chunk.size();
            }
        }
        if (stop_loop) {
            break;
        }
    }

    return resp;
}

#else

class FdGuard {
public:
    FdGuard() noexcept = default;
    explicit FdGuard(int fd) noexcept : fd_(fd) {}
    ~FdGuard() { reset(); }
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
    void reset(int fd = -1) noexcept {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }
    int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }

private:
    int fd_ = -1;
};

bool write_all_fd(int fd, std::string_view data, std::atomic<bool>* cancel_flag, int timeout_ms, std::string& err) {
    size_t sent = 0;
    while (sent < data.size()) {
        if (is_cancelled(cancel_flag)) {
            err = "cancelled";
            return false;
        }
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        int wait_ms = std::min(timeout_ms, 250);
        int pr = ::poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            err = std::string("poll(write) failed: ") + std::strerror(errno);
            return false;
        }
        if (pr == 0) continue;
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            err = std::string("send failed: ") + std::strerror(errno);
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

// Native POSIX HTTP/1.1 client for plain http:// (supports Content-Length, chunked TE, and live SSE streaming).
HttpResponse posix_http_execute(const HttpRequest& req, const ParsedUrl& parsed,
                                const HttpClient::ChunkCallback* on_chunk,
                                const HttpClient::StatusCallback* on_status) {
    HttpResponse resp;
    if (is_cancelled(req.cancel_flag)) {
        resp.cancelled = true;
        return resp;
    }

    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    std::string port_str = std::to_string(parsed.port);
    struct addrinfo* res = nullptr;
    int gai = ::getaddrinfo(parsed.host.c_str(), port_str.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        resp.error = std::string("DNS resolution failed for ") + parsed.host + ": " + ::gai_strerror(gai);
        return resp;
    }

    FdGuard sock;
    for (struct addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
        int fd = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) continue;

        int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int cr = ::connect(fd, rp->ai_addr, rp->ai_addrlen);
        if (cr == 0) {
            sock.reset(fd);
            break;
        }
        if (errno == EINPROGRESS) {
            int elapsed = 0;
            bool connected = false;
            while (elapsed < req.connect_timeout_ms) {
                if (is_cancelled(req.cancel_flag)) {
                    ::close(fd);
                    ::freeaddrinfo(res);
                    resp.cancelled = true;
                    return resp;
                }
                struct pollfd pfd{};
                pfd.fd = fd;
                pfd.events = POLLOUT;
                int step = std::min(200, req.connect_timeout_ms - elapsed);
                int pr = ::poll(&pfd, 1, step);
                if (pr > 0) {
                    int so_err = 0;
                    socklen_t len = sizeof(so_err);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                        connected = true;
                    }
                    break;
                }
                if (pr < 0 && errno != EINTR) break;
                elapsed += step;
            }
            if (connected) {
                sock.reset(fd);
                break;
            }
        }
        ::close(fd);
    }
    ::freeaddrinfo(res);

    if (!sock) {
        resp.error = "Failed to connect to " + parsed.host + ":" + port_str;
        return resp;
    }

    // Build HTTP/1.1 request
    std::ostringstream req_ss;
    req_ss << req.method << " " << parsed.target << " HTTP/1.1\r\n";
    bool has_host = false;
    bool has_connection = false;
    bool has_content_length = false;
    for (const auto& kv : req.headers) {
        std::string lk = to_lower_ascii(kv.first);
        if (lk == "host") has_host = true;
        if (lk == "connection") has_connection = true;
        if (lk == "content-length") has_content_length = true;
        req_ss << kv.first << ": " << kv.second << "\r\n";
    }
    if (!has_host) {
        req_ss << "Host: " << parsed.host;
        if (parsed.port != 80) req_ss << ":" << parsed.port;
        req_ss << "\r\n";
    }
    if (!has_connection) req_ss << "Connection: close\r\n";
    if (!has_content_length && !req.body.empty()) {
        req_ss << "Content-Length: " << req.body.size() << "\r\n";
    }
    req_ss << "\r\n";
    std::string raw_req = req_ss.str();
    raw_req.append(req.body);

    std::string write_err;
    if (!write_all_fd(sock.get(), raw_req, req.cancel_flag, req.connect_timeout_ms, write_err)) {
        if (write_err == "cancelled") resp.cancelled = true;
        else resp.error = write_err;
        return resp;
    }

    // Read headers first
    std::string buffer;
    char tmp[8192];
    size_t hdr_end = std::string::npos;
    int idle_ms = 0;

    while (hdr_end == std::string::npos) {
        if (is_cancelled(req.cancel_flag)) {
            resp.cancelled = true;
            return resp;
        }
        struct pollfd pfd{};
        pfd.fd = sock.get();
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 150);
        if (pr < 0) {
            if (errno == EINTR) continue;
            resp.error = std::string("poll(read header) failed: ") + std::strerror(errno);
            return resp;
        }
        if (pr == 0) {
            idle_ms += 150;
            if (req.read_timeout_ms > 0 && idle_ms >= req.read_timeout_ms) {
                resp.error = "Timed out waiting for HTTP response headers";
                return resp;
            }
            continue;
        }
        idle_ms = 0;
        ssize_t n = ::recv(sock.get(), tmp, sizeof(tmp), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            resp.error = std::string("recv(header) failed: ") + std::strerror(errno);
            return resp;
        }
        if (n == 0) {
            resp.error = "Connection closed before HTTP headers were complete";
            return resp;
        }
        buffer.append(tmp, static_cast<size_t>(n));
        if (buffer.size() > 65536) {
            resp.error = "HTTP response headers exceeded 64 KiB limit";
            return resp;
        }
        hdr_end = buffer.find("\r\n\r\n");
    }

    std::string hdr_block = buffer.substr(0, hdr_end);
    std::string leftover = buffer.substr(hdr_end + 4);

    // Parse status line and headers
    {
        std::istringstream iss(hdr_block);
        std::string status_line;
        if (!std::getline(iss, status_line)) {
            resp.error = "Malformed HTTP status line";
            return resp;
        }
        size_t sp1 = status_line.find(' ');
        if (sp1 == std::string::npos) {
            resp.error = "Malformed HTTP status line: " + status_line;
            return resp;
        }
        resp.status_code = std::atoi(status_line.c_str() + sp1 + 1);
        std::string line;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                resp.headers[to_lower_ascii(trim_ascii(line.substr(0, colon)))] =
                    trim_ascii(line.substr(colon + 1));
            }
        }
    }

    if (on_status != nullptr && *on_status && resp.status_code > 0) {
        (*on_status)(resp.status_code);
    }

    const bool stream_mode = (on_chunk != nullptr && resp.status_code >= 200 && resp.status_code < 300);
    bool is_chunked = false;
    if (auto it = resp.headers.find("transfer-encoding"); it != resp.headers.end()) {
        is_chunked = to_lower_ascii(it->second).find("chunked") != std::string::npos;
    }
    std::optional<size_t> content_length;
    if (auto it = resp.headers.find("content-length"); it != resp.headers.end()) {
        try {
            content_length = static_cast<size_t>(std::stoull(it->second));
        } catch (...) {
        }
    }

    size_t total_delivered = 0;
    bool stop_requested = false;
    auto deliver = [&](std::string_view data) -> bool {
        if (data.empty()) return true;
        if (stream_mode) {
            if (!(*on_chunk)(data)) {
                stop_requested = true;
                return false;
            }
            return true;
        }
        if (total_delivered + data.size() > HttpClient::kMaxResponseBytes) {
            resp.error = "HTTP response exceeded maximum size";
            stop_requested = true;
            return false;
        }
        resp.body.append(data);
        total_delivered += data.size();
        return true;
    };

    // Incremental chunked decoder state
    enum class ChunkState { SizeLine, Data, DataCrlf, Done };
    ChunkState chunk_state = ChunkState::SizeLine;
    size_t chunk_remaining = 0;
    std::string chunk_buf;

    auto process_chunked = [&](std::string_view incoming) -> bool {
        chunk_buf.append(incoming);
        while (!chunk_buf.empty() && chunk_state != ChunkState::Done) {
            if (chunk_state == ChunkState::SizeLine) {
                size_t crlf = chunk_buf.find("\r\n");
                if (crlf == std::string::npos) break;
                std::string size_str = chunk_buf.substr(0, crlf);
                size_t semi = size_str.find(';');
                if (semi != std::string::npos) size_str.resize(semi);
                size_str = trim_ascii(size_str);
                chunk_buf.erase(0, crlf + 2);
                try {
                    chunk_remaining = static_cast<size_t>(std::stoull(size_str, nullptr, 16));
                } catch (...) {
                    resp.error = "Malformed HTTP chunk size: " + size_str;
                    return false;
                }
                if (chunk_remaining == 0) {
                    chunk_state = ChunkState::Done;
                    break;
                }
                chunk_state = ChunkState::Data;
            } else if (chunk_state == ChunkState::Data) {
                size_t take = std::min(chunk_remaining, chunk_buf.size());
                if (!deliver(std::string_view(chunk_buf.data(), take))) return false;
                chunk_buf.erase(0, take);
                chunk_remaining -= take;
                if (chunk_remaining == 0) {
                    chunk_state = ChunkState::DataCrlf;
                }
            } else if (chunk_state == ChunkState::DataCrlf) {
                if (chunk_buf.size() < 2) break;
                chunk_buf.erase(0, 2);
                chunk_state = ChunkState::SizeLine;
            }
        }
        return true;
    };

    size_t raw_received = 0;
    auto feed_raw = [&](std::string_view data) -> bool {
        if (is_chunked) {
            return process_chunked(data);
        }
        if (content_length.has_value()) {
            size_t rem = (*content_length > raw_received) ? (*content_length - raw_received) : 0;
            if (data.size() > rem) data = data.substr(0, rem);
            raw_received += data.size();
            return deliver(data);
        }
        raw_received += data.size();
        return deliver(data);
    };

    if (!leftover.empty()) {
        if (!feed_raw(leftover)) return resp;
    }

    idle_ms = 0;
    while (!stop_requested) {
        if (is_chunked && chunk_state == ChunkState::Done) break;
        if (content_length.has_value() && raw_received >= *content_length) break;
        if (is_cancelled(req.cancel_flag)) {
            resp.cancelled = true;
            break;
        }
        struct pollfd pfd{};
        pfd.fd = sock.get();
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 150);
        if (pr < 0) {
            if (errno == EINTR) continue;
            resp.error = std::string("poll(read body) failed: ") + std::strerror(errno);
            break;
        }
        if (pr == 0) {
            idle_ms += 150;
            if (req.read_timeout_ms > 0 && idle_ms >= req.read_timeout_ms) {
                resp.timed_out = true;
                resp.error = "Timed out reading HTTP response body";
                break;
            }
            continue;
        }
        idle_ms = 0;
        ssize_t n = ::recv(sock.get(), tmp, sizeof(tmp), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            resp.error = std::string("recv(body) failed: ") + std::strerror(errno);
            break;
        }
        if (n == 0) {
            break;
        }
        if (!feed_raw(std::string_view(tmp, static_cast<size_t>(n)))) break;
    }

    return resp;
}

// Clean HTTPS transport on POSIX via direct execvp("curl", ...) with no shell invocation.
HttpResponse posix_curl_https_execute(const HttpRequest& req, const HttpClient::ChunkCallback* on_chunk,
                                      const HttpClient::StatusCallback* on_status) {
    HttpResponse resp;
    if (is_cancelled(req.cancel_flag)) {
        resp.cancelled = true;
        return resp;
    }

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0) {
        if (in_pipe[0] >= 0) { ::close(in_pipe[0]); ::close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
        resp.error = "pipe() failed for HTTPS transport";
        return resp;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        resp.error = "fork() failed for HTTPS transport";
        return resp;
    }

    if (pid == 0) {
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);

        std::vector<std::string> args;
        args.push_back("curl");
        args.push_back("-sS");
        args.push_back("-i");
        args.push_back("-N");  // --no-buffer for SSE
        args.push_back("-X");
        args.push_back(req.method);
        args.push_back("--connect-timeout");
        args.push_back(std::to_string(std::max(1, req.connect_timeout_ms / 1000)));
        if (!on_chunk && req.read_timeout_ms > 0) {
            args.push_back("--max-time");
            args.push_back(std::to_string(std::max(1, req.read_timeout_ms / 1000)));
        }
        for (const auto& kv : req.headers) {
            args.push_back("-H");
            args.push_back(kv.first + ": " + kv.second);
        }
        if (!req.body.empty()) {
            args.push_back("--data-binary");
            args.push_back("@-");
        }
        args.push_back("--");
        args.push_back(req.url);

        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (auto& s : args) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execvp("curl", argv.data());
        _exit(127);
    }

    ::close(in_pipe[0]);
    ::close(out_pipe[1]);

    // Write request body if present
    if (!req.body.empty()) {
        size_t written = 0;
        while (written < req.body.size()) {
            ssize_t n = ::write(in_pipe[1], req.body.data() + written, req.body.size() - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            written += static_cast<size_t>(n);
        }
    }
    ::close(in_pipe[1]);

    // Make stdout non-blocking for cancellation checks
    int fl = ::fcntl(out_pipe[0], F_GETFL, 0);
    if (fl >= 0) ::fcntl(out_pipe[0], F_SETFL, fl | O_NONBLOCK);

    std::string header_accum;
    bool headers_done = false;
    bool stream_mode = false;
    size_t total_buffered = 0;
    char buf[8192];

    auto parse_headers = [&](const std::string& raw) {
        // Handle potential 100 Continue or proxy CONNECT headers by taking the last header block.
        std::istringstream iss(raw);
        std::string line;
        bool first = true;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (first) {
                first = false;
                size_t sp = line.find(' ');
                if (sp != std::string::npos) {
                    resp.status_code = std::atoi(line.c_str() + sp + 1);
                }
                continue;
            }
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                resp.headers[to_lower_ascii(trim_ascii(line.substr(0, colon)))] =
                    trim_ascii(line.substr(colon + 1));
            }
        }
    };

    bool stop_child = false;
    while (!stop_child) {
        if (is_cancelled(req.cancel_flag)) {
            resp.cancelled = true;
            stop_child = true;
            break;
        }
        struct pollfd pfd{};
        pfd.fd = out_pipe[0];
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 150);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        ssize_t n = ::read(out_pipe[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (n == 0) break;

        std::string_view chunk(buf, static_cast<size_t>(n));
        if (!headers_done) {
            header_accum.append(chunk);
            while (true) {
                size_t sep = header_accum.find("\r\n\r\n");
                if (sep == std::string::npos) break;
                std::string block = header_accum.substr(0, sep);
                header_accum.erase(0, sep + 4);
                parse_headers(block);
                if (resp.status_code == 100 || (resp.status_code == 200 && block.find("Connection established") != std::string::npos)) {
                    resp.status_code = 0;
                    resp.headers.clear();
                    continue;
                }
                headers_done = true;
                if (on_status != nullptr && *on_status && resp.status_code > 0) {
                    (*on_status)(resp.status_code);
                }
                stream_mode = (on_chunk != nullptr && resp.status_code >= 200 && resp.status_code < 300);
                if (!header_accum.empty()) {
                    if (stream_mode) {
                        if (!(*on_chunk)(header_accum)) stop_child = true;
                    } else {
                        resp.body.append(header_accum);
                        total_buffered += header_accum.size();
                    }
                    header_accum.clear();
                }
                break;
            }
        } else {
            if (stream_mode) {
                if (!(*on_chunk)(chunk)) {
                    stop_child = true;
                    break;
                }
            } else {
                if (total_buffered + chunk.size() > HttpClient::kMaxResponseBytes) {
                    resp.error = "HTTP response exceeded maximum size";
                    stop_child = true;
                    break;
                }
                resp.body.append(chunk);
                total_buffered += chunk.size();
            }
        }
    }

    ::close(out_pipe[0]);
    if (stop_child) {
        ::kill(pid, SIGTERM);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (!stop_child && !resp.cancelled && resp.status_code == 0 && resp.error.empty()) {
        resp.error = "HTTPS request failed (curl exited with status " + std::to_string(WEXITSTATUS(status)) + ")";
    }
    return resp;
}

#endif

}  // namespace

std::optional<ParsedUrl> parse_url(std::string_view url) {
    ParsedUrl out;
    size_t scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos) return std::nullopt;
    out.scheme = to_lower_ascii(url.substr(0, scheme_end));
    if (out.scheme == "https") {
        out.is_https = true;
        out.port = 443;
    } else if (out.scheme == "http") {
        out.is_https = false;
        out.port = 80;
    } else {
        return std::nullopt;
    }

    std::string_view rest = url.substr(scheme_end + 3);
    if (rest.empty()) return std::nullopt;

    size_t path_pos = rest.find_first_of("/?");
    std::string_view authority = (path_pos == std::string_view::npos) ? rest : rest.substr(0, path_pos);
    if (path_pos == std::string_view::npos) {
        out.target = "/";
    } else if (rest[path_pos] == '?') {
        out.target = "/" + std::string(rest.substr(path_pos));
    } else {
        out.target = std::string(rest.substr(path_pos));
    }

    if (authority.empty()) return std::nullopt;

    // Handle IPv6 [::1]:8080 or host:port
    if (authority.front() == '[') {
        size_t close_b = authority.find(']');
        if (close_b == std::string_view::npos) return std::nullopt;
        out.host = std::string(authority.substr(1, close_b - 1));
        if (close_b + 1 < authority.size()) {
            if (authority[close_b + 1] != ':') return std::nullopt;
            int p = std::atoi(std::string(authority.substr(close_b + 2)).c_str());
            if (p <= 0 || p > 65535) return std::nullopt;
            out.port = static_cast<uint16_t>(p);
        }
    } else {
        size_t colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            out.host = std::string(authority.substr(0, colon));
            int p = std::atoi(std::string(authority.substr(colon + 1)).c_str());
            if (p <= 0 || p > 65535) return std::nullopt;
            out.port = static_cast<uint16_t>(p);
        } else {
            out.host = std::string(authority);
        }
    }
    if (out.host.empty()) return std::nullopt;
    return out;
}

std::string url_encode(std::string_view value) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3 / 2);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}


std::string build_multipart_file_body(std::string_view field_name,
                                      std::string_view filename,
                                      std::string_view content_type,
                                      std::string_view file_bytes,
                                      std::string& boundary_out) {
    boundary_out = "----DustCodeMultipartBoundary7f9a3c2e1b";
    while (file_bytes.find(boundary_out) != std::string_view::npos) {
        boundary_out += "X";
    }
    std::string clean_name(filename);
    for (char& ch : clean_name) {
        if (ch == '"' || ch == '\r' || ch == '\n') ch = '_';
    }
    std::string body;
    body.reserve(file_bytes.size() + 256);
    body += "--" + boundary_out + "\r\n";
    body += "Content-Disposition: form-data; name=\"" + std::string(field_name) +
            "\"; filename=\"" + clean_name + "\"\r\n";
    body += "Content-Type: " + (content_type.empty() ? std::string("application/octet-stream")
                                                     : std::string(content_type)) + "\r\n\r\n";
    body.append(file_bytes.data(), file_bytes.size());
    body += "\r\n--" + boundary_out + "--\r\n";
    return body;
}

HttpResponse HttpClient::request(const HttpRequest& req) const {
#ifdef _WIN32
    return winhttp_execute(req, nullptr, nullptr);
#else
    auto parsed = parse_url(req.url);
    if (!parsed) {
        HttpResponse r;
        r.error = "Invalid URL: " + req.url;
        return r;
    }
    if (parsed->is_https) {
        return posix_curl_https_execute(req, nullptr, nullptr);
    }
    return posix_http_execute(req, *parsed, nullptr, nullptr);
#endif
}

HttpResponse HttpClient::stream(const HttpRequest& req, const ChunkCallback& on_chunk,
                                const StatusCallback& on_status) const {
#ifdef _WIN32
    return winhttp_execute(req, &on_chunk, &on_status);
#else
    auto parsed = parse_url(req.url);
    if (!parsed) {
        HttpResponse r;
        r.error = "Invalid URL: " + req.url;
        return r;
    }
    if (parsed->is_https) {
        return posix_curl_https_execute(req, &on_chunk, &on_status);
    }
    return posix_http_execute(req, *parsed, &on_chunk, &on_status);
#endif
}

}  // namespace dustcode
