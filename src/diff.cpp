#include "dustcode/diff.hpp"

#include <algorithm>
#include <sstream>
#include <vector>

namespace dustcode {
namespace {

std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> lines;
    if (text.empty()) return lines;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            std::string line(text.substr(pos));
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(std::move(line));
            break;
        }
        std::string line(text.substr(pos, nl - pos));
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        pos = nl + 1;
    }
    return lines;
}

struct DiffOp {
    char kind;  // ' ', '-', '+'
    int old_line;
    int new_line;
    std::string text;
};

}  // namespace

std::string generate_unified_diff(std::string_view path,
                                  std::string_view old_text,
                                  std::string_view new_text,
                                  int context_lines,
                                  bool ansi_color) {
    auto a = split_lines(old_text);
    auto b = split_lines(new_text);
    if (a == b) return "";

    const char* c_reset = ansi_color ? "\033[0m" : "";
    const char* c_red = ansi_color ? "\033[31m" : "";
    const char* c_green = ansi_color ? "\033[32m" : "";
    const char* c_cyan = ansi_color ? "\033[36m" : "";
    const char* c_bold = ansi_color ? "\033[1m" : "";

    std::vector<DiffOp> ops;

    // Trim common prefix and suffix to keep LCS table small and fast.
    size_t prefix = 0;
    while (prefix < a.size() && prefix < b.size() && a[prefix] == b[prefix]) {
        ++prefix;
    }
    size_t suffix = 0;
    while (suffix < (a.size() - prefix) && suffix < (b.size() - prefix) &&
           a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
        ++suffix;
    }

    for (size_t i = 0; i < prefix; ++i) {
        ops.push_back({' ', static_cast<int>(i + 1), static_cast<int>(i + 1), a[i]});
    }

    size_t n = a.size() - prefix - suffix;
    size_t m = b.size() - prefix - suffix;

    // Guard DP memory for very large modified blocks (> 2000x2000 -> fallback to simple block diff).
    if (n * m <= 4000000) {
        std::vector<int> dp((n + 1) * (m + 1), 0);
        auto at = [&](size_t i, size_t j) -> int& { return dp[i * (m + 1) + j]; };
        for (size_t i = n; i-- > 0;) {
            for (size_t j = m; j-- > 0;) {
                if (a[prefix + i] == b[prefix + j]) {
                    at(i, j) = at(i + 1, j + 1) + 1;
                } else {
                    at(i, j) = std::max(at(i + 1, j), at(i, j + 1));
                }
            }
        }
        size_t i = 0, j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && a[prefix + i] == b[prefix + j]) {
                ops.push_back({' ', static_cast<int>(prefix + i + 1), static_cast<int>(prefix + j + 1), a[prefix + i]});
                ++i;
                ++j;
            } else if (j < m && (i == n || at(i, j + 1) >= at(i + 1, j))) {
                ops.push_back({'+', static_cast<int>(prefix + i + 1), static_cast<int>(prefix + j + 1), b[prefix + j]});
                ++j;
            } else {
                ops.push_back({'-', static_cast<int>(prefix + i + 1), static_cast<int>(prefix + j + 1), a[prefix + i]});
                ++i;
            }
        }
    } else {
        for (size_t i = 0; i < n; ++i) {
            ops.push_back({'-', static_cast<int>(prefix + i + 1), static_cast<int>(prefix + 1), a[prefix + i]});
        }
        for (size_t j = 0; j < m; ++j) {
            ops.push_back({'+', static_cast<int>(prefix + n + 1), static_cast<int>(prefix + j + 1), b[prefix + j]});
        }
    }

    for (size_t k = 0; k < suffix; ++k) {
        size_t ai = a.size() - suffix + k;
        size_t bi = b.size() - suffix + k;
        ops.push_back({' ', static_cast<int>(ai + 1), static_cast<int>(bi + 1), a[ai]});
    }

    // Group changed ops into hunks with `context_lines`.
    std::vector<size_t> changed;
    for (size_t idx = 0; idx < ops.size(); ++idx) {
        if (ops[idx].kind != ' ') changed.push_back(idx);
    }
    if (changed.empty()) return "";

    std::ostringstream out;
    out << c_bold << "--- a/" << path << "\n+++ b/" << path << c_reset << "\n";

    size_t ci = 0;
    while (ci < changed.size()) {
        size_t start = changed[ci] > static_cast<size_t>(context_lines)
                           ? changed[ci] - static_cast<size_t>(context_lines)
                           : 0;
        size_t end = std::min(ops.size(), changed[ci] + static_cast<size_t>(context_lines) + 1);
        ++ci;
        while (ci < changed.size()) {
            size_t next_start = changed[ci] > static_cast<size_t>(context_lines)
                                    ? changed[ci] - static_cast<size_t>(context_lines)
                                    : 0;
            if (next_start <= end) {
                end = std::min(ops.size(), changed[ci] + static_cast<size_t>(context_lines) + 1);
                ++ci;
            } else {
                break;
            }
        }

        int old_start = ops[start].old_line;
        int new_start = ops[start].new_line;
        int old_count = 0;
        int new_count = 0;
        for (size_t k = start; k < end; ++k) {
            if (ops[k].kind != '+') ++old_count;
            if (ops[k].kind != '-') ++new_count;
        }

        out << c_cyan << "@@ -" << old_start << "," << old_count
            << " +" << new_start << "," << new_count << " @@" << c_reset << "\n";
        for (size_t k = start; k < end; ++k) {
            if (ops[k].kind == '-') {
                out << c_red << "-" << ops[k].text << c_reset << "\n";
            } else if (ops[k].kind == '+') {
                out << c_green << "+" << ops[k].text << c_reset << "\n";
            } else {
                out << " " << ops[k].text << "\n";
            }
        }
    }

    return out.str();
}

}  // namespace dustcode
