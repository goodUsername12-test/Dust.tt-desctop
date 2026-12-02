#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace dustcode {

struct SseEvent {
    std::string event;
    std::string id;
    std::string data;
};

class SseParser {
public:
    using Callback = std::function<bool(const SseEvent&)>;

    explicit SseParser(Callback callback) : callback_(std::move(callback)) {}

    // Feed arbitrary raw byte chunks; returns false if callback requested stop.
    bool feed(std::string_view chunk);

    // Flush any remaining buffered line/event at EOF.
    bool finish();

private:
    bool process_line(std::string_view line);
    bool dispatch();

    Callback callback_;
    std::string line_buf_;
    std::string cur_event_;
    std::string cur_id_;
    std::string cur_data_;
    bool has_data_ = false;
    bool stopped_ = false;
};

}  // namespace dustcode
