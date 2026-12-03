#include "dustcode/local_tools.hpp"
#include "dustcode/diff.hpp"

#include <cctype>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace dustcode {
namespace {

bool is_binary_buffer(std::string_view data) {
    size_t check = std::min<size_t>(data.size(), 4096);
    for (size_t i = 0; i < check; ++i) {
        if (data[i] == '\0') return true;
    }
    return false;
}

bool should_skip_dir_name(const std::string& name) {
    return name == ".git" || name == "node_modules" || name == ".vs" ||
           name == ".idea" || name == "__pycache__" || name == ".venv";
}

std::string normalize_slashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

bool is_subpath(const std::filesystem::path& candidate, const std::filesystem::path& root) {
    auto c_it = candidate.begin();
    auto r_it = root.begin();
    for (; r_it != root.end(); ++r_it, ++c_it) {
        if (c_it == candidate.end()) return false;
#ifdef _WIN32
        std::string a = c_it->string();
        std::string b = r_it->string();
        std::transform(a.begin(), a.end(), a.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        std::transform(b.begin(), b.end(), b.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (a != b) return false;
#else
        if (*c_it != *r_it) return false;
#endif
    }
    return true;
}

bool read_file_bytes(const std::filesystem::path& path, size_t max_bytes,
                     std::string& out, std::string& err) {
    std::error_code ec;
    auto fsize = std::filesystem::file_size(path, ec);
    if (ec) {
        err = "Failed to stat file: " + ec.message();
        return false;
    }
    if (fsize > max_bytes) {
        err = "File is too large (" + std::to_string(fsize) + " bytes; limit " +
              std::to_string(max_bytes) + " bytes)";
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        err = "Unable to open file for reading: " + path.string();
        return false;
    }
    out.resize(static_cast<size_t>(fsize));
    if (fsize > 0) {
        ifs.read(out.data(), static_cast<std::streamsize>(fsize));
        if (!ifs && !ifs.eof()) {
            err = "Error reading file: " + path.string();
            return false;
        }
        out.resize(static_cast<size_t>(ifs.gcount()));
    }
    return true;
}

bool write_file_atomic(const std::filesystem::path& path, std::string_view content, std::string& err) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            err = "Failed to create parent directory: " + ec.message();
            return false;
        }
    }
    std::filesystem::path tmp = path;
    tmp += ".dustcode_tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            err = "Failed to open temporary file for writing: " + tmp.string();
            return false;
        }
        if (!content.empty()) {
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        }
        ofs.flush();
        if (!ofs) {
            err = "Failed to write file contents";
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            err = "Failed to commit file write: " + ec.message();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    return true;
}

Json make_tool_def(std::string name, std::string description, Json properties, std::vector<std::string> required, std::string stake = "low") {
    Json tool = Json::object();
    tool.set("name", std::move(name));
    tool.set("description", std::move(description));
    Json schema = Json::object();
    schema.set("type", "object");
    schema.set("properties", std::move(properties));
    Json req = Json::array();
    for (auto& r : required) req.push_back(std::move(r));
    schema.set("required", std::move(req));
    tool.set("inputSchema", std::move(schema));
    if (!stake.empty()) {
        Json dust_meta = Json::object();
        dust_meta.set("stake", std::move(stake));
        Json meta = Json::object();
        meta.set("dust", std::move(dust_meta));
        tool.set("_meta", std::move(meta));
    }
    return tool;
}

Json prop_string(std::string desc) {
    Json p = Json::object();
    p.set("type", "string");
    p.set("description", std::move(desc));
    return p;
}

Json prop_int(std::string desc) {
    Json p = Json::object();
    p.set("type", "integer");
    p.set("description", std::move(desc));
    return p;
}

Json prop_bool(std::string desc) {
    Json p = Json::object();
    p.set("type", "boolean");
    p.set("description", std::move(desc));
    return p;
}

#ifdef _WIN32
std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
}
#endif

}  // namespace

LocalToolExecutor::LocalToolExecutor(std::filesystem::path workspace_root,
                                     ApprovalMode approval_mode,
                                     bool allow_outside_workspace,
                                     int default_timeout_sec)
    : approval_mode_(approval_mode),
      allow_outside_workspace_(allow_outside_workspace),
      default_timeout_sec_(std::clamp(default_timeout_sec, 5, 600)) {
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(workspace_root, ec);
    workspace_root_ = ec ? workspace_root.lexically_normal() : canon;
}

void LocalToolExecutor::set_approval_callback(ApprovalCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    approval_cb_ = std::move(cb);
}

void LocalToolExecutor::set_approval_mode(ApprovalMode mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    approval_mode_ = mode;
}

ApprovalMode LocalToolExecutor::approval_mode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return approval_mode_;
}

void LocalToolExecutor::set_allow_outside_workspace(bool allow) {
    std::lock_guard<std::mutex> lock(mutex_);
    allow_outside_workspace_ = allow;
}

bool LocalToolExecutor::allow_outside_workspace() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return allow_outside_workspace_;
}

void LocalToolExecutor::set_workspace_root(std::filesystem::path root) {
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(root, ec);
    std::lock_guard<std::mutex> lock(mutex_);
    workspace_root_ = ec ? root.lexically_normal() : canon;
    session_always_allowed_.clear();
}

std::filesystem::path LocalToolExecutor::workspace_root() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return workspace_root_;
}

Json LocalToolExecutor::list_project_tree(size_t max_entries) const {
    Json arr = Json::array();
    std::filesystem::path root = workspace_root();
    std::error_code ec;
    if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) {
        return arr;
    }

    struct EntryInfo {
        std::string rel;
        bool is_dir;
        int64_t size;
    };
    std::vector<EntryInfo> items;
    auto opts = std::filesystem::directory_options::skip_permission_denied;
    std::filesystem::recursive_directory_iterator it(root, opts, ec);
    std::filesystem::recursive_directory_iterator end;
    while (!ec && it != end && items.size() < max_entries) {
        const auto& entry = *it;
        std::string fname = entry.path().filename().string();
        if (entry.is_directory(ec) && should_skip_dir_name(fname)) {
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        std::error_code rel_ec;
        auto rel = std::filesystem::relative(entry.path(), root, rel_ec);
        if (!rel_ec) {
            bool is_dir = entry.is_directory(rel_ec);
            int64_t fsz = 0;
            if (!is_dir) {
                auto sz = entry.file_size(rel_ec);
                if (!rel_ec) fsz = static_cast<int64_t>(sz);
            }
            items.push_back({normalize_slashes(rel.string()), is_dir, fsz});
        }
        it.increment(ec);
    }
    std::sort(items.begin(), items.end(), [](const EntryInfo& a, const EntryInfo& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
        return a.rel < b.rel;
    });
    for (const auto& item : items) {
        Json obj = Json::object();
        obj.set("path", item.rel);
        obj.set("isDir", item.is_dir);
        obj.set("size", item.size);
        arr.push_back(std::move(obj));
    }
    return arr;
}


bool LocalToolExecutor::glob_match(std::string_view pattern, std::string_view text) {
    size_t p = 0, t = 0;
    size_t star_p = std::string_view::npos;
    size_t star_t = 0;
    bool star_crosses_slash = false;

    while (t < text.size()) {
        if (p + 1 < pattern.size() && pattern[p] == '*' && pattern[p + 1] == '*') {
            while (p + 1 < pattern.size() && pattern[p + 1] == '*') ++p;
            star_p = p;
            star_t = t;
            star_crosses_slash = true;
            ++p;
            if (p < pattern.size() && pattern[p] == '/') {
                // Allow "**/foo" to match "foo" at root as well
                if (glob_match(pattern.substr(p + 1), text.substr(t))) return true;
            }
        } else if (p < pattern.size() && pattern[p] == '*') {
            star_p = p;
            star_t = t;
            star_crosses_slash = false;
            ++p;
        } else if (p < pattern.size() && (pattern[p] == '?' && text[t] != '/')) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == text[t]) {
            ++p;
            ++t;
        } else if (star_p != std::string_view::npos) {
            if (!star_crosses_slash && text[star_t] == '/') {
                return false;
            }
            ++star_t;
            t = star_t;
            p = star_p + 1;
        } else {
            return false;
        }
    }

    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

bool LocalToolExecutor::resolve_safe_path(std::string_view raw_path,
                                          std::filesystem::path& out_path,
                                          std::string& error_out) const {
    std::filesystem::path root;
    bool allow_outside = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        root = workspace_root_;
        allow_outside = allow_outside_workspace_;
    }

    if (raw_path.empty()) {
        out_path = root;
        return true;
    }
    std::filesystem::path candidate(raw_path);
    if (candidate.is_relative()) {
        candidate = root / candidate;
    }

    std::error_code ec;
    std::filesystem::path resolved = std::filesystem::weakly_canonical(candidate, ec);
    if (ec) {
        resolved = candidate.lexically_normal();
    }

    if (!allow_outside && !is_subpath(resolved, root)) {
        error_out = "Access denied: path '" + std::string(raw_path) +
                    "' resolves outside workspace root '" + root.string() +
                    "' (use /sandbox off or --allow-outside to permit)";
        return false;
    }

    out_path = std::move(resolved);
    return true;
}

bool LocalToolExecutor::check_approval(const ToolApprovalRequest& req) {
    ApprovalCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!req.is_mutating) {
            return true;  // Read-only tools are allowed inside workspace
        }
        if (approval_mode_ == ApprovalMode::FullAuto) {
            return true;
        }
        if (approval_mode_ == ApprovalMode::AutoEdit &&
            (req.tool_name == "write_file" || req.tool_name == "edit_file")) {
            return true;
        }
        if (session_always_allowed_.count(req.tool_name) > 0) {
            return true;
        }
        cb = approval_cb_;
    }

    if (!cb) {
        return false;  // Fail closed when no approval UI is attached
    }
    ApprovalDecision decision = cb(req);
    if (decision == ApprovalDecision::AllowAlwaysForTool) {
        std::lock_guard<std::mutex> lock(mutex_);
        session_always_allowed_.insert(req.tool_name);
        return true;
    }
    return decision == ApprovalDecision::AllowOnce;
}

ToolExecutionResult LocalToolExecutor::execute(const std::string& tool_name,
                                               const Json& args,
                                               std::atomic<bool>* cancel_flag) {
    try {
        if (tool_name == "read_file") return tool_read_file(args);
        if (tool_name == "write_file") return tool_write_file(args);
        if (tool_name == "edit_file") return tool_edit_file(args);
        if (tool_name == "delete_file") return tool_delete_file(args);
        if (tool_name == "list_dir") return tool_list_dir(args);
        if (tool_name == "glob_files") return tool_glob_files(args);
        if (tool_name == "grep_search") return tool_grep_search(args);
        if (tool_name == "run_command") return tool_run_command(args, cancel_flag);
    if (tool_name == "get_project_info") return tool_get_project_info(args);

        ToolExecutionResult res;
        res.ok = false;
        res.output = "Unknown local tool: " + tool_name;
        return res;
    } catch (const std::exception& ex) {
        ToolExecutionResult res;
        res.ok = false;
        res.output = std::string("Tool execution exception: ") + ex.what();
        return res;
    }
}

ToolExecutionResult LocalToolExecutor::tool_read_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty()) {
        res.output = "Missing required argument: path";
        return res;
    }
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    if (!std::filesystem::exists(target) || std::filesystem::is_directory(target)) {
        res.output = "File not found (or is a directory): " + target.string();
        return res;
    }
    std::string content;
    if (!read_file_bytes(target, kMaxReadFileBytes, content, err)) {
        res.output = err;
        return res;
    }
    if (is_binary_buffer(content)) {
        res.output = "Refusing to display binary file (" + std::to_string(content.size()) + " bytes): " + target.string();
        return res;
    }

    int64_t offset = std::max<int64_t>(1, args.get("offset").as_int(1));
    int64_t limit = std::clamp<int64_t>(args.get("limit").as_int(250), 1, 2000);

    std::istringstream iss(content);
    std::ostringstream oss;
    std::string line;
    int64_t line_no = 0;
    int64_t shown = 0;
    bool truncated = false;
    while (std::getline(iss, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line_no < offset) continue;
        if (shown >= limit) {
            truncated = true;
            continue;
        }
        std::string formatted = std::to_string(line_no) + ": " + line + "\n";
        if (oss.tellp() + static_cast<std::streamoff>(formatted.size()) > static_cast<std::streamoff>(kMaxOutputChars)) {
            truncated = true;
            break;
        }
        oss << formatted;
        ++shown;
    }
    if (truncated) {
        oss << "... [truncated; total lines: " << line_no << ", next offset: " << (offset + shown) << "]\n";
    }
    res.ok = true;
    res.output = oss.str();
    if (res.output.empty()) {
        res.output = "(empty file or offset past EOF; total lines: " + std::to_string(line_no) + ")";
    }
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_write_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty() || !args.contains("content") || !args.get("content").is_string()) {
        res.output = "Missing required arguments: path (string) and content (string)";
        return res;
    }
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    const std::string& new_content = args.get("content").as_string();
    std::string old_content;
    bool existed = std::filesystem::exists(target) && std::filesystem::is_regular_file(target);
    if (existed) {
        read_file_bytes(target, kMaxReadFileBytes, old_content, err);
    }

    std::string diff_plain = generate_unified_diff(raw_path, old_content, new_content, 3, false);
    std::string diff_color = generate_unified_diff(raw_path, old_content, new_content, 3, true);
    res.diff_preview = diff_plain;
    res.edited_path = raw_path;
    res.previous_content = old_content;
    res.had_previous_file = existed;

    ToolApprovalRequest req;
    req.tool_name = "write_file";
    req.summary = (existed ? "Overwrite " : "Create ") + target.string() +
                  " (" + std::to_string(new_content.size()) + " bytes)";
    req.preview_diff_or_cmd = diff_color.empty() ? "(identical content)" : diff_color;
    req.is_mutating = true;

    if (!check_approval(req)) {
        res.denied = true;
        res.output = "User denied write_file on " + raw_path;
        return res;
    }

    if (!write_file_atomic(target, new_content, err)) {
        res.output = err;
        return res;
    }
    res.ok = true;
    res.output = std::string(existed ? "Updated " : "Created ") + target.string() +
                 " (" + std::to_string(new_content.size()) + " bytes)";
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_edit_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty() || !args.get("old_string").is_string() || !args.get("new_string").is_string()) {
        res.output = "Missing required arguments: path, old_string, new_string";
        return res;
    }
    const std::string& old_str = args.get("old_string").as_string();
    const std::string& new_str = args.get("new_string").as_string();
    bool replace_all = args.get("replace_all").as_bool(false);

    if (old_str.empty()) {
        res.output = "old_string must not be empty (use write_file to create or replace a file)";
        return res;
    }

    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    std::string content;
    if (!read_file_bytes(target, kMaxReadFileBytes, content, err)) {
        res.output = err;
        return res;
    }
    if (is_binary_buffer(content)) {
        res.output = "Refusing to edit binary file: " + target.string();
        return res;
    }

    size_t count = 0;
    size_t pos = 0;
    while ((pos = content.find(old_str, pos)) != std::string::npos) {
        ++count;
        pos += old_str.size();
    }
    if (count == 0) {
        res.output = "old_string not found in " + raw_path;
        return res;
    }
    if (count > 1 && !replace_all) {
        res.output = "old_string matched " + std::to_string(count) +
                     " times in " + raw_path + "; provide more context or set replace_all=true";
        return res;
    }

    std::string updated;
    updated.reserve(content.size());
    size_t cur = 0;
    while (true) {
        size_t found = content.find(old_str, cur);
        if (found == std::string::npos) {
            updated.append(content.substr(cur));
            break;
        }
        updated.append(content.substr(cur, found - cur));
        updated.append(new_str);
        cur = found + old_str.size();
        if (!replace_all) {
            updated.append(content.substr(cur));
            break;
        }
    }

    std::string diff_plain = generate_unified_diff(raw_path, content, updated, 3, false);
    std::string diff_color = generate_unified_diff(raw_path, content, updated, 3, true);
    res.diff_preview = diff_plain;
    res.edited_path = raw_path;
    res.previous_content = content;
    res.had_previous_file = true;

    ToolApprovalRequest req;
    req.tool_name = "edit_file";
    req.summary = "Edit " + target.string() + " (" + std::to_string(replace_all ? count : 1) + " replacement(s))";
    req.preview_diff_or_cmd = diff_color;
    req.is_mutating = true;

    if (!check_approval(req)) {
        res.denied = true;
        res.output = "User denied edit_file on " + raw_path;
        return res;
    }

    if (!write_file_atomic(target, updated, err)) {
        res.output = err;
        return res;
    }
    res.ok = true;
    res.output = "Edited " + target.string() + " (" + std::to_string(replace_all ? count : 1) +
                 " replacement(s))\n" + diff_plain;
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_delete_file(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or("");
    if (raw_path.empty()) {
        res.output = "Missing required argument: path";
        return res;
    }
    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    if (target == workspace_root_) {
        res.output = "Refusing to delete workspace root directory";
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(target, ec)) {
        res.output = "File does not exist: " + target.string();
        return res;
    }
    if (std::filesystem::is_directory(target, ec)) {
        res.output = "Refusing to delete directory with delete_file (use run_command explicitly if intended)";
        return res;
    }

    ToolApprovalRequest req;
    req.tool_name = "delete_file";
    req.summary = "Delete file " + target.string();
    req.preview_diff_or_cmd = "REMOVE " + target.string();
    req.is_mutating = true;

    if (!check_approval(req)) {
        res.denied = true;
        res.output = "User denied delete_file on " + raw_path;
        return res;
    }

    if (!std::filesystem::remove(target, ec) || ec) {
        res.output = "Failed to delete file: " + ec.message();
        return res;
    }
    res.ok = true;
    res.output = "Deleted " + target.string();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_list_dir(const Json& args) {
    ToolExecutionResult res;
    std::string raw_path = args.get("path").as_string_or(".");
    int64_t max_entries = std::clamp<int64_t>(args.get("max_entries").as_int(200), 1, 2000);

    std::filesystem::path target;
    std::string err;
    if (!resolve_safe_path(raw_path, target, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(target, ec) || !std::filesystem::is_directory(target, ec)) {
        res.output = "Directory not found: " + target.string();
        return res;
    }

    struct Entry {
        std::string name;
        bool is_dir;
        uintmax_t size;
    };
    std::vector<Entry> entries;
    for (const auto& de : std::filesystem::directory_iterator(target, std::filesystem::directory_options::skip_permission_denied, ec)) {
        std::error_code e2;
        bool is_d = de.is_directory(e2);
        uintmax_t sz = is_d ? 0 : de.file_size(e2);
        entries.push_back({de.path().filename().string(), is_d, sz});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
        return a.name < b.name;
    });

    std::ostringstream oss;
    int64_t shown = 0;
    for (const auto& e : entries) {
        if (shown >= max_entries) {
            oss << "... (" << (entries.size() - static_cast<size_t>(shown)) << " more entries)\n";
            break;
        }
        if (e.is_dir) {
            oss << e.name << "/\n";
        } else {
            oss << e.name << " (" << e.size << " B)\n";
        }
        ++shown;
    }
    res.ok = true;
    res.output = oss.str().empty() ? "(empty directory)" : oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_glob_files(const Json& args) {
    ToolExecutionResult res;
    std::string pattern = args.get("pattern").as_string_or("**/*");
    std::string raw_path = args.get("path").as_string_or(".");
    int64_t max_results = std::clamp<int64_t>(args.get("max_results").as_int(200), 1, 2000);

    std::filesystem::path root;
    std::string err;
    if (!resolve_safe_path(raw_path, root, err)) {
        res.output = err;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        res.output = "Base directory not found: " + root.string();
        return res;
    }

    pattern = normalize_slashes(pattern);
    std::vector<std::string> matches;
    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    std::filesystem::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) {
            if (should_skip_dir_name(it->path().filename().string())) {
                it.disable_recursion_pending();
            }
            continue;
        }
        auto rel = std::filesystem::relative(it->path(), root, e2);
        if (e2) continue;
        std::string rel_s = normalize_slashes(rel.string());
        if (glob_match(pattern, rel_s)) {
            matches.push_back(std::move(rel_s));
            if (static_cast<int64_t>(matches.size()) >= max_results) break;
        }
    }
    std::sort(matches.begin(), matches.end());
    std::ostringstream oss;
    for (const auto& m : matches) oss << m << "\n";
    res.ok = true;
    res.output = matches.empty() ? "(no matching files)" : oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_grep_search(const Json& args) {
    ToolExecutionResult res;
    std::string pattern_str = args.get("pattern").as_string_or("");
    if (pattern_str.empty()) {
        res.output = "Missing required argument: pattern";
        return res;
    }
    std::string raw_path = args.get("path").as_string_or(".");
    int64_t max_results = std::clamp<int64_t>(args.get("max_results").as_int(100), 1, 1000);
    bool icase = args.get("case_insensitive").as_bool(false);

    std::regex re;
    try {
        auto flags = std::regex::ECMAScript;
        if (icase) flags |= std::regex::icase;
        re = std::regex(pattern_str, flags);
    } catch (const std::regex_error& ex) {
        res.output = std::string("Invalid regular expression: ") + ex.what();
        return res;
    }

    std::filesystem::path root;
    std::string err;
    if (!resolve_safe_path(raw_path, root, err)) {
        res.output = err;
        return res;
    }

    std::ostringstream oss;
    int64_t hits = 0;

    auto scan_file = [&](const std::filesystem::path& file_path, const std::string& display) {
        std::string content;
        std::string read_err;
        if (!read_file_bytes(file_path, 1024u * 1024u, content, read_err)) return;
        if (is_binary_buffer(content)) return;

        std::istringstream iss(content);
        std::string line;
        int64_t line_no = 0;
        while (std::getline(iss, line) && hits < max_results) {
            ++line_no;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (std::regex_search(line, re)) {
                if (line.size() > 300) line = line.substr(0, 300) + "...";
                oss << display << ":" << line_no << ": " << line << "\n";
                ++hits;
            }
        }
    };

    std::error_code ec;
    if (std::filesystem::is_regular_file(root, ec)) {
        scan_file(root, normalize_slashes(root.filename().string()));
    } else if (std::filesystem::is_directory(root, ec)) {
        std::filesystem::recursive_directory_iterator it(
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; !ec && it != end && hits < max_results; it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2)) {
                if (should_skip_dir_name(it->path().filename().string())) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!it->is_regular_file(e2)) continue;
            auto rel = std::filesystem::relative(it->path(), root, e2);
            scan_file(it->path(), e2 ? it->path().string() : normalize_slashes(rel.string()));
        }
    } else {
        res.output = "Path not found: " + root.string();
        return res;
    }

    res.ok = true;
    res.output = (hits == 0) ? "(no matches)" : oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_run_command(const Json& args, std::atomic<bool>* cancel_flag) {
    ToolExecutionResult res;
    std::string command = args.get("command").as_string_or("");
    if (command.empty()) {
        res.output = "Missing required argument: command";
        return res;
    }
    std::string raw_cwd = args.get("cwd").as_string_or(".");
    int timeout_sec = static_cast<int>(std::clamp<int64_t>(args.get("timeout_sec").as_int(default_timeout_sec_), 1, 600));

    std::filesystem::path cwd;
    std::string err;
    if (!resolve_safe_path(raw_cwd, cwd, err)) {
        res.output = err;
        return res;
    }
    if (!std::filesystem::is_directory(cwd)) {
        res.output = "Working directory does not exist: " + cwd.string();
        return res;
    }

    ToolApprovalRequest req;
    req.tool_name = "run_command";
    req.summary = "Run shell command in " + cwd.string() + " (timeout " + std::to_string(timeout_sec) + "s)";
    req.preview_diff_or_cmd = "$ " + command;
    req.is_mutating = true;

    if (!check_approval(req)) {
        res.denied = true;
        res.output = "User denied run_command: " + command;
        return res;
    }

    std::string output;
    int exit_code = -1;
    bool timed_out = false;
    bool cancelled = false;

#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        res.output = "CreatePipe failed";
        return res;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    std::wstring cmdline = L"cmd.exe /C " + utf8_to_wide(command);
    std::wstring cwd_w = cwd.wstring();

    BOOL created = CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                  nullptr, cwd_w.c_str(), &si, &pi);
    CloseHandle(write_pipe);
    if (!created) {
        CloseHandle(read_pipe);
        if (job) CloseHandle(job);
        res.output = "CreateProcessW failed (error " + std::to_string(GetLastError()) + ")";
        return res;
    }
    if (job) {
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    std::thread reader([&]() {
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(read_pipe, buf, sizeof(buf), &n, nullptr) && n > 0) {
            if (output.size() < kMaxCommandOutputBytes) {
                size_t take = std::min<size_t>(n, kMaxCommandOutputBytes - output.size());
                output.append(buf, take);
            }
        }
    });

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
    while (true) {
        DWORD wr = WaitForSingleObject(pi.hProcess, 100);
        if (wr == WAIT_OBJECT_0) break;
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            cancelled = true;
            if (job) TerminateJobObject(job, 130);
            else TerminateProcess(pi.hProcess, 130);
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            timed_out = true;
            if (job) TerminateJobObject(job, 124);
            else TerminateProcess(pi.hProcess, 124);
            break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    exit_code = static_cast<int>(code);
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    reader.join();
    CloseHandle(read_pipe);
#else
    int pipefd[2] = {-1, -1};
    if (::pipe(pipefd) != 0) {
        res.output = "pipe() failed";
        return res;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        res.output = "fork() failed";
        return res;
    }

    if (pid == 0) {
        ::setsid();
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::dup2(pipefd[1], STDERR_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        if (::chdir(cwd.c_str()) != 0) {
            _exit(126);
        }
        const char* argv[] = {"/bin/sh", "-c", command.c_str(), nullptr};
        ::execv("/bin/sh", const_cast<char* const*>(argv));
        _exit(127);
    }

    ::close(pipefd[1]);
    int fl = ::fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) ::fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
    bool pipe_open = true;
    bool child_exited = false;
    int status = 0;
    char buf[4096];

    while (pipe_open || !child_exited) {
        if (!child_exited) {
            pid_t w = ::waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                child_exited = true;
            }
        }
        if (pipe_open) {
            struct pollfd pfd{};
            pfd.fd = pipefd[0];
            pfd.events = POLLIN;
            int pr = ::poll(&pfd, 1, 100);
            if (pr > 0) {
                while (true) {
                    ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
                    if (n > 0) {
                        if (output.size() < kMaxCommandOutputBytes) {
                            size_t take = std::min<size_t>(static_cast<size_t>(n), kMaxCommandOutputBytes - output.size());
                            output.append(buf, take);
                        }
                    } else if (n == 0) {
                        pipe_open = false;
                        break;
                    } else {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        pipe_open = false;
                        break;
                    }
                }
            }
        } else if (!child_exited) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        if (!child_exited && cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            cancelled = true;
            ::kill(-pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            child_exited = true;
            break;
        }
        if (!child_exited && std::chrono::steady_clock::now() >= deadline) {
            timed_out = true;
            ::kill(-pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            child_exited = true;
            break;
        }
    }
    ::close(pipefd[0]);
    if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) exit_code = 128 + WTERMSIG(status);
#endif

    std::ostringstream oss;
    if (cancelled) {
        oss << "[cancelled by user]\n";
    } else if (timed_out) {
        oss << "[timed out after " << timeout_sec << "s]\n";
    }
    oss << "exit_code: " << exit_code << "\n";
    if (!output.empty()) {
        if (output.size() > kMaxOutputChars) {
            oss << output.substr(0, kMaxOutputChars) << "\n... [output truncated]";
        } else {
            oss << output;
        }
    }
    res.ok = !cancelled && !timed_out;
    res.output = oss.str();
    return res;
}

ToolExecutionResult LocalToolExecutor::tool_get_project_info(const Json&) {
    ToolExecutionResult res;
    std::filesystem::path root = workspace_root();
    std::ostringstream oss;
    oss << "Project root: " << root.string() << "\n";
#ifdef _WIN32
    oss << "OS: Windows (x64)\n";
#else
    oss << "OS: Linux/POSIX\n";
#endif
    oss << "Approval mode: " << approval_mode_to_string(approval_mode()) << "\n";
    oss << "Top-level entries:\n";
    std::error_code ec;
    int shown = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (ec || shown >= 40) break;
        std::string name = entry.path().filename().string();
        if (should_skip_dir_name(name)) continue;
        oss << (entry.is_directory(ec) ? "  [dir]  " : "  [file] ") << name << "\n";
        ++shown;
    }
    res.ok = true;
    res.output = oss.str();
    return res;
}

Json LocalToolExecutor::mcp_tool_definitions() {
    return mcp_tool_definitions_for_workspace("");
}

Json LocalToolExecutor::mcp_tool_definitions_for_workspace(const std::string& workspace_root_str) {
    Json tools = Json::array();
    std::string ctx_suffix = workspace_root_str.empty()
                                 ? ""
                                 : (" (Local PC workspace root: " + workspace_root_str + ")");

    // Set stake="never_ask" on local Client-Side MCP tools so Dust dispatches them directly
    // to DustCode Desktop, where our local approval card (with full unified diffs and
    // Suggest / Auto-Edit / Full-Auto modes) provides a single clean approval gate with zero double-prompts.
    {
        Json p = Json::object();
        tools.push_back(make_tool_def("get_project_info",
            "Get the user's open local PC project folder path, OS, and top-level files." + ctx_suffix,
            std::move(p), {}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to the file relative to the workspace root (or absolute inside workspace)."));
        p.set("offset", prop_int("1-based starting line number (default: 1)."));
        p.set("limit", prop_int("Maximum number of lines to read (default: 250, max: 2000)."));
        tools.push_back(make_tool_def("read_file",
            "Read a text file from the user's local PC project with line numbers." + ctx_suffix,
            std::move(p), {"path"}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to create or overwrite."));
        p.set("content", prop_string("Complete UTF-8 text content to write."));
        tools.push_back(make_tool_def("write_file",
            "Create a new file or overwrite an existing file atomically on the user's local PC." + ctx_suffix,
            std::move(p), {"path", "content"}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to the file to edit."));
        p.set("old_string", prop_string("Exact existing text to replace."));
        p.set("new_string", prop_string("Replacement text."));
        p.set("replace_all", prop_bool("If true, replace all occurrences; default false requires a unique match."));
        tools.push_back(make_tool_def("edit_file",
            "Perform an exact surgical search-and-replace edit on a local file and return a unified diff." + ctx_suffix,
            std::move(p), {"path", "old_string", "new_string"}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Path to the file to delete."));
        tools.push_back(make_tool_def("delete_file",
            "Delete a single regular file inside the user's local workspace." + ctx_suffix,
            std::move(p), {"path"}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("path", prop_string("Directory path (default: '.')."));
        p.set("max_entries", prop_int("Maximum entries to list (default: 200)."));
        tools.push_back(make_tool_def("list_dir",
            "List files and subdirectories in a directory on the user's local PC." + ctx_suffix,
            std::move(p), {}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("pattern", prop_string("Glob pattern such as '**/*.cpp' or 'src/*.hpp'."));
        p.set("path", prop_string("Base directory to search from (default: '.')."));
        p.set("max_results", prop_int("Maximum matching files (default: 200)."));
        tools.push_back(make_tool_def("glob_files",
            "Find files matching a glob pattern inside the user's local project." + ctx_suffix,
            std::move(p), {"pattern"}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("pattern", prop_string("ECMAScript regular expression to search for."));
        p.set("path", prop_string("File or directory to search in (default: '.')."));
        p.set("case_insensitive", prop_bool("Case-insensitive matching (default: false)."));
        p.set("max_results", prop_int("Maximum matching lines (default: 100)."));
        tools.push_back(make_tool_def("grep_search",
            "Search local project text files for a regular expression." + ctx_suffix,
            std::move(p), {"pattern"}, "never_ask"));
    }
    {
        Json p = Json::object();
        p.set("command", prop_string("Shell command to execute locally (cmd.exe /C on Windows, /bin/sh -c on POSIX)."));
        p.set("cwd", prop_string("Working directory (default: '.')."));
        p.set("timeout_sec", prop_int("Command timeout in seconds (default: 60, max: 600)."));
        tools.push_back(make_tool_def("run_command",
            "Execute a build, test, git, or shell command on the user's local PC and return exit code and output." + ctx_suffix,
            std::move(p), {"command"}, "never_ask"));
    }

    return tools;
}

std::string LocalToolExecutor::build_fallback_tool_prompt() const {
    std::ostringstream oss;
    oss << "[DustCode Local PC Bridge Active]\n"
        << "Workspace root: " << workspace_root().string() << "\n"
        << "You can continue using all your Dust workspace tools (such as GitHub, company data, web search) normally.\n"
        << "In addition, to inspect/edit files or run commands on the user's local PC, emit one or more blocks using this exact XML tag format:\n"
        << "<dustcode_tool>{\"name\":\"TOOL_NAME\",\"arguments\":{...}}</dustcode_tool>\n"
        << "Wait for the user's local client to reply with <dustcode_tool_result> before assuming any local tool succeeded.\n"
        << "Available local tools:\n"
        << "- get_project_info()\n"
        << "- read_file(path, offset?, limit?)\n"
        << "- write_file(path, content)\n"
        << "- edit_file(path, old_string, new_string, replace_all?)\n"
        << "- delete_file(path)\n"
        << "- list_dir(path?, max_entries?)\n"
        << "- glob_files(pattern, path?, max_results?)\n"
        << "- grep_search(pattern, path?, case_insensitive?, max_results?)\n"
        << "- run_command(command, cwd?, timeout_sec?)\n"
        << "When finished with local actions, answer the user directly without emitting <dustcode_tool> tags.\n"
        << "[End Local PC Bridge]\n\n";
    return oss.str();
}

}  // namespace dustcode
