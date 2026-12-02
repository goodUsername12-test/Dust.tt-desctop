#include "dustcode/sse_parser.hpp"

namespace dustcode {

bool SseParser::feed(std::string_view chunk) {
    if (stopped_) return false;
    for (char c : chunk) {
        if (c == '\n') {
            if (!line_buf_.empty() && line_buf_.back() == '\r') {
                line_buf_.pop_back();
            }
            if (!process_line(line_buf_)) {
                stopped_ = true;
                return false;
            }
            line_buf_.clear();
        } else {
            line_buf_.push_back(c);
        }
    }
    return !stopped_;
}

bool SseParser::finish() {
    if (stopped_) return false;
    if (!line_buf_.empty()) {
        if (line_buf_.back() == '\r') line_buf_.pop_back();
        if (!process_line(line_buf_)) {
            stopped_ = true;
            return false;
        }
        line_buf_.clear();
    }
    if (has_data_) {
        return dispatch();
    }
    return true;
}

bool SseParser::process_line(std::string_view line) {
    if (line.empty()) {
        if (has_data_) {
            return dispatch();
        }
        return true;
    }
    // Comment line (e.g. ":connect" or keepalive)
    if (line[0] == ':') {
        return true;
    }
    size_t colon = line.find(':');
    std::string_view field;
    std::string_view value;
    if (colon == std::string_view::npos) {
        field = line;
    } else {
        field = line.substr(0, colon);
        value = line.substr(colon + 1);
        if (!value.empty() && value[0] == ' ') {
            value.remove_prefix(1);
        }
    }

    if (field == "data") {
        if (has_data_) {
            cur_data_.push_back('\n');
        }
        cur_data_.append(value);
        has_data_ = true;
    } else if (field == "event") {
        cur_event_.assign(value);
    } else if (field == "id") {
        cur_id_.assign(value);
    }
    return true;
}

bool SseParser::dispatch() {
    SseEvent ev;
    ev.event = std::move(cur_event_);
    ev.id = std::move(cur_id_);
    ev.data = std::move(cur_data_);
    cur_event_.clear();
    cur_id_.clear();
    cur_data_.clear();
    has_data_ = false;
    if (callback_) {
        return callback_(ev);
    }
    return true;
}

}  // namespace dustcode
