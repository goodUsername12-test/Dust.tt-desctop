#include "dustcode/coding_engine.hpp"
#include "dustcode/local_tools.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

namespace dustcode {
namespace {

std::string trim_copy(std::string_view sv) {
    size_t b = 0;
    while (b < sv.size() && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) ++b;
    size_t e = sv.size();
    while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) --e;
    return std::string(sv.substr(b, e - b));
}

std::string to_lower_copy(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string normalize_slashes(std::string s) {
    for (char& ch : s) {
        if (ch == '\\') ch = '/';
    }
    return s;
}

std::string strip_ansi(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == '\x1b' && i + 1 < sv.size() && sv[i + 1] == '[') {
            i += 2;
            while (i < sv.size() && !(sv[i] >= '@' && sv[i] <= '~')) ++i;
            continue;
        }
        out.push_back(sv[i]);
    }
    return out;
}

bool is_ident_char(char c) {
    unsigned char uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '_';
}

bool is_digit_str(std::string_view sv) {
    if (sv.empty()) return false;
    for (char c : sv) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

int parse_positive_int(std::string_view sv) {
    if (!is_digit_str(sv) || sv.size() > 9) return 0;
    int val = 0;
    for (char c : sv) val = val * 10 + (c - '0');
    return val;
}

std::string make_rel_path(const std::string& raw_file, const std::filesystem::path& workspace_root) {
    std::string f = trim_copy(raw_file);
    if (f.size() >= 2 && ((f.front() == '"' && f.back() == '"') || (f.front() == '\'' && f.back() == '\''))) {
        f = f.substr(1, f.size() - 2);
    }
    if (f.rfind("file:///", 0) == 0) {
        f = f.substr(8);
    } else if (f.rfind("file://", 0) == 0) {
        f = f.substr(7);
    }
    if (f.rfind("./", 0) == 0 || f.rfind(".\\", 0) == 0) {
        f = f.substr(2);
    }
    std::string norm_f = normalize_slashes(f);
    if (!workspace_root.empty()) {
        std::string root_s = normalize_slashes(workspace_root.string());
        while (!root_s.empty() && root_s.back() == '/') root_s.pop_back();
        if (!root_s.empty()) {
            std::string f_low = to_lower_copy(norm_f);
            std::string r_low = to_lower_copy(root_s) + "/";
            if (f_low.rfind(r_low, 0) == 0 && norm_f.size() > r_low.size()) {
                return norm_f.substr(r_low.size());
            }
        }
    }
    return norm_f;
}

std::string extract_quoted_symbol(std::string_view msg) {
    const char quotes[] = {'\'', '`', '"'};
    for (char q : quotes) {
        size_t p1 = msg.find(q);
        if (p1 == std::string_view::npos) continue;
        size_t p2 = msg.find(q, p1 + 1);
        if (p2 != std::string_view::npos && p2 > p1 + 1 && (p2 - p1 - 1) <= 80) {
            std::string cand(msg.substr(p1 + 1, p2 - p1 - 1));
            if (!cand.empty() && cand.find('\n') == std::string::npos) return cand;
        }
    }
    return "";
}

void enrich_diagnostic(CodeDiagnostic& d) {
    if (d.symbol.empty()) {
        d.symbol = extract_quoted_symbol(d.message);
    }
    std::string low_msg = to_lower_copy(d.message);
    std::string low_code = to_lower_copy(d.code);
    std::string low_file = to_lower_copy(d.file);

    if (low_file.ends_with(".xaml") || low_code.rfind("mc", 0) == 0 || low_code.rfind("xaml", 0) == 0 ||
        low_msg.find("xaml") != std::string::npos) {
        d.category = "xaml";
        d.likely_cause = "XAML markup, binding, resource key, or event handler mismatch.";
        d.suggested_fix = "Verify the XAML element/attribute, resource key, and matching handler in code-behind or ViewModel.";
        d.verification_hint = "Validate XAML XML structure and rebuild the WPF project.";
        return;
    }

    if (low_code.rfind("lnk", 0) == 0 || low_msg.find("undefined reference") != std::string::npos ||
        low_msg.find("unresolved external symbol") != std::string::npos) {
        d.category = "linker";
        d.likely_cause = "Declared function or symbol has no compiled definition linked into the target.";
        d.suggested_fix = "Check that the .cpp file implementing the symbol is listed in CMakeLists.txt/Makefile and required system libraries are linked.";
        d.verification_hint = "Rebuild the target and verify all object files link cleanly.";
        return;
    }

    if (d.category == "sanitizer" || low_msg.find("addresssanitizer") != std::string::npos ||
        low_msg.find("undefinedbehavior") != std::string::npos || low_msg.find("runtime error:") != std::string::npos) {
        d.category = "sanitizer";
        d.likely_cause = "Memory safety issue (out-of-bounds access, use-after-free, leak) or undefined behavior.";
        d.suggested_fix = "Inspect bounds, pointer/reference lifetimes, and integer overflow around the reported line.";
        d.verification_hint = "Re-run the ASan/UBSan test target to confirm zero sanitizer findings.";
        return;
    }

    if (low_code == "c4456" || low_code == "c4457" || low_msg.find("shadows") != std::string::npos ||
        low_msg.find("hides previous local declaration") != std::string::npos) {
        d.likely_cause = "Local variable name shadows an outer variable or parameter under -Wshadow / MSVC C4456.";
        d.suggested_fix = "Rename the inner variable to a distinct name.";
        d.verification_hint = "Recompile with strict warning flags (-Werror / /WX).";
        return;
    }

    if (low_code == "c2065" || low_code == "cs0103" || low_code == "e0425" ||
        low_msg.find("was not declared") != std::string::npos ||
        low_msg.find("undeclared identifier") != std::string::npos ||
        low_msg.find("does not exist in the current context") != std::string::npos ||
        low_msg.find("nameerror") != std::string::npos) {
        d.likely_cause = "Identifier is misspelled, out of scope, or missing an include/import/using directive.";
        d.suggested_fix = d.symbol.empty()
                              ? "Check spelling, scope, and required header/import declarations."
                              : ("Define, import, or fix the spelling of '" + d.symbol + "'.");
        d.verification_hint = "Recompile the affected file and run focused tests.";
        return;
    }

    if (low_code == "cs1061" || low_msg.find("has no member") != std::string::npos ||
        low_msg.find("does not contain a definition for") != std::string::npos ||
        low_msg.find("attributeerror") != std::string::npos) {
        d.likely_cause = "Referenced member, property, or method does not exist on the target type.";
        d.suggested_fix = "Check the target class/struct definition or add the missing property/method.";
        d.verification_hint = "Recompile and re-run related unit tests.";
        return;
    }

    if (low_code == "c1083" || low_msg.find("no such file or directory") != std::string::npos ||
        low_msg.find("cannot open include file") != std::string::npos ||
        low_msg.find("modulenotfounderror") != std::string::npos) {
        d.likely_cause = "Missing header, wrong relative include path, or missing third-party package.";
        d.suggested_fix = "Verify the file path, include directories in build config, or install/add the missing dependency.";
        d.verification_hint = "Re-run configure/build after fixing the include or dependency.";
        return;
    }

    if (low_code == "ts2345" || low_code == "ts2322" || low_code == "e0308" || low_code == "c2664" ||
        low_code == "cs1503" || low_msg.find("cannot convert") != std::string::npos ||
        low_msg.find("incompatible types") != std::string::npos || low_msg.find("typeerror") != std::string::npos) {
        d.likely_cause = "Type mismatch between expected signature and supplied argument/expression.";
        d.suggested_fix = "Align the argument/return types or add an explicit safe conversion.";
        d.verification_hint = "Recompile and verify with unit tests covering edge values.";
        return;
    }

    if (d.category == "test" || d.severity == "test_failure") {
        d.likely_cause = "Test assertion failed due to a logic bug or outdated test expectation.";
        d.suggested_fix = "Inspect the failing assertion inputs/outputs and fix the underlying behavior (or update stale expectations if intentional).";
        d.verification_hint = "Re-run the failing test, then run the full test suite.";
        return;
    }

    if (d.category == "cmake") {
        d.likely_cause = "CMake configuration error (missing file, syntax error, or unavailable toolchain/package).";
        d.suggested_fix = "Inspect the referenced CMakeLists.txt line and verify all listed source paths exist.";
        d.verification_hint = "Re-run cmake configure step.";
        return;
    }

    d.likely_cause = "Compiler or tool reported an error at this location.";
    d.suggested_fix = "Inspect the code around the reported line and resolve the syntax/type/semantic issue.";
    d.verification_hint = "Rebuild and run focused tests after applying the fix.";
}

// Parse MSVC / MSBuild / TypeScript style:
//   path(line,col): error CODE: msg
//   path(line): fatal error CODE: msg
//   path(line,col): warning CODE: msg [project.csproj]
bool try_parse_paren_diagnostic(std::string_view line_sv,
                                const std::filesystem::path& workspace_root,
                                CodeDiagnostic& out) {
    // Find "): " followed by error/warning/fatal error
    size_t close_p = line_sv.find("): ");
    if (close_p == std::string_view::npos) close_p = line_sv.find(") : ");
    if (close_p == std::string_view::npos || close_p < 3) return false;

    size_t open_p = line_sv.rfind('(', close_p);
    if (open_p == std::string_view::npos || open_p == 0) return false;

    std::string_view loc = line_sv.substr(open_p + 1, close_p - open_p - 1);
    int ln = 0;
    int col = 0;
    size_t comma = loc.find(',');
    if (comma == std::string_view::npos) {
        ln = parse_positive_int(trim_copy(loc));
    } else {
        ln = parse_positive_int(trim_copy(loc.substr(0, comma)));
        // Handle MSBuild ranges like (12,5,12,18)
        std::string_view after_c = loc.substr(comma + 1);
        size_t comma2 = after_c.find(',');
        col = parse_positive_int(trim_copy(comma2 == std::string_view::npos ? after_c : after_c.substr(0, comma2)));
    }
    if (ln <= 0) return false;

    size_t after_pos = line_sv.find(':', close_p);
    if (after_pos == std::string_view::npos) return false;
    std::string rest = trim_copy(line_sv.substr(after_pos + 1));
    std::string rest_low = to_lower_copy(rest);

    std::string sev;
    size_t kw_len = 0;
    if (rest_low.rfind("fatal error", 0) == 0) {
        sev = "fatal";
        kw_len = 11;
    } else if (rest_low.rfind("error", 0) == 0) {
        sev = "error";
        kw_len = 5;
    } else if (rest_low.rfind("warning", 0) == 0) {
        sev = "warning";
        kw_len = 7;
    } else {
        return false;
    }

    std::string after_kw = trim_copy(rest.substr(kw_len));
    std::string code;
    std::string msg = after_kw;
    size_t colon2 = after_kw.find(':');
    if (colon2 != std::string::npos) {
        std::string maybe_code = trim_copy(after_kw.substr(0, colon2));
        if (!maybe_code.empty() && maybe_code.size() <= 20 && maybe_code.find(' ') == std::string::npos) {
            code = maybe_code;
            msg = trim_copy(after_kw.substr(colon2 + 1));
        }
    }
    // Strip trailing MSBuild [C:\...\proj.csproj]
    if (!msg.empty() && msg.back() == ']') {
        size_t lb = msg.rfind(" [");
        if (lb != std::string::npos && msg.find(".csproj", lb) != std::string::npos) {
            msg = trim_copy(msg.substr(0, lb));
        }
    }

    std::string file_part = trim_copy(line_sv.substr(0, open_p));
    // Strip leading MSBuild task index like "1>" or "  "
    if (size_t gt = file_part.find('>'); gt != std::string::npos && gt <= 4 && is_digit_str(file_part.substr(0, gt))) {
        file_part = trim_copy(file_part.substr(gt + 1));
    }
    if (file_part.empty()) return false;

    out.file = make_rel_path(file_part, workspace_root);
    out.line = ln;
    out.column = col;
    out.code = code;
    out.severity = sev;
    out.category = "compile";
    out.message = msg;
    enrich_diagnostic(out);
    return true;
}

// Parse GCC / Clang / Go / Kotlin / TypeScript-colon style:
//   path:line:col: error: msg
//   path:line:col: warning: msg
//   path:line: error: msg
//   e: file:///path:line:col msg
//   ./main.go:18:2: msg
bool try_parse_colon_diagnostic(std::string_view line_sv,
                                const std::filesystem::path& workspace_root,
                                CodeDiagnostic& out) {
    std::string trimmed = trim_copy(line_sv);
    bool kotlin_prefix = false;
    if (trimmed.rfind("e: ", 0) == 0) {
        kotlin_prefix = true;
        trimmed = trim_copy(trimmed.substr(3));
    } else if (trimmed.rfind("w: ", 0) == 0) {
        kotlin_prefix = true;
        out.severity = "warning";
        trimmed = trim_copy(trimmed.substr(3));
    }
    if (trimmed.size() < 5) return false;

    // Skip Windows drive colon like C:\... or file:///C:/...
    size_t search_from = 0;
    if (trimmed.rfind("file:///", 0) == 0) {
        search_from = 8;
        if (search_from + 1 < trimmed.size() && trimmed[search_from + 1] == ':') search_from += 2;
    } else if (trimmed.size() >= 2 && std::isalpha(static_cast<unsigned char>(trimmed[0])) && trimmed[1] == ':') {
        search_from = 2;
    }

    size_t c1 = trimmed.find(':', search_from);
    if (c1 == std::string::npos || c1 == 0) return false;

    std::string file_part = trim_copy(trimmed.substr(0, c1));
    // Basic check that file_part looks like a file path (has a dot or slash)
    if (file_part.find('.') == std::string::npos && file_part.find('/') == std::string::npos &&
        file_part.find('\\') == std::string::npos) {
        return false;
    }

    size_t c2 = trimmed.find(':', c1 + 1);
    if (c2 == std::string::npos) return false;
    int ln = parse_positive_int(trimmed.substr(c1 + 1, c2 - c1 - 1));
    if (ln <= 0) return false;

    int col = 0;
    size_t msg_start = c2 + 1;
    // Check optional column number
    size_t c3 = trimmed.find(':', c2 + 1);
    size_t sp_after_c2 = trimmed.find(' ', c2 + 1);
    if (c3 != std::string::npos && (sp_after_c2 == std::string::npos || c3 < sp_after_c2)) {
        int maybe_col = parse_positive_int(trimmed.substr(c2 + 1, c3 - c2 - 1));
        if (maybe_col > 0) {
            col = maybe_col;
            msg_start = c3 + 1;
        }
    } else if (kotlin_prefix && sp_after_c2 != std::string::npos) {
        int maybe_col = parse_positive_int(trimmed.substr(c2 + 1, sp_after_c2 - c2 - 1));
        if (maybe_col > 0) {
            col = maybe_col;
            msg_start = sp_after_c2 + 1;
        }
    }

    std::string rest = trim_copy(trimmed.substr(msg_start));
    if (rest.empty()) return false;
    std::string rest_low = to_lower_copy(rest);

    std::string sev;
    std::string code;
    std::string msg = rest;

    if (rest_low.rfind("fatal error:", 0) == 0) {
        sev = "fatal";
        msg = trim_copy(rest.substr(12));
    } else if (rest_low.rfind("error:", 0) == 0) {
        sev = "error";
        msg = trim_copy(rest.substr(6));
    } else if (rest_low.rfind("warning:", 0) == 0) {
        sev = "warning";
        msg = trim_copy(rest.substr(8));
    } else if (rest_low.rfind("- error ", 0) == 0) {
        // TypeScript CLI: file:line:col - error TS2345: ...
        sev = "error";
        std::string sub = trim_copy(rest.substr(8));
        size_t cc = sub.find(':');
        if (cc != std::string::npos && cc <= 16) {
            code = trim_copy(sub.substr(0, cc));
            msg = trim_copy(sub.substr(cc + 1));
        } else {
            msg = sub;
        }
    } else if (kotlin_prefix) {
        sev = out.severity.empty() ? "error" : out.severity;
    } else if (to_lower_copy(file_part).ends_with(".go")) {
        sev = "error";
    } else if (rest_low.find("undefined reference to") != std::string::npos) {
        sev = "error";
        out.category = "linker";
    } else if (rest_low.rfind("runtime error:", 0) == 0) {
        sev = "fatal";
        code = "UBSAN";
        out.category = "sanitizer";
        msg = trim_copy(rest.substr(14));
    } else {
        return false;
    }

    // Extract GCC/Clang [-Wflag] suffix as code if code empty
    if (code.empty() && !msg.empty() && msg.back() == ']') {
        size_t lb = msg.rfind("[-");
        if (lb != std::string::npos) {
            code = msg.substr(lb + 1, msg.size() - lb - 2);
        }
    }

    out.file = make_rel_path(file_part, workspace_root);
    out.line = ln;
    out.column = col;
    out.code = code;
    out.severity = sev;
    if (out.category.empty()) out.category = "compile";
    out.message = msg;
    enrich_diagnostic(out);
    return true;
}

bool should_skip_dir(const std::string& name) {
    static const std::set<std::string> kSkip = {
        ".git", ".hg", ".svn", ".vs", ".vscode", ".idea",
        "node_modules", "build", "dist", "out", "bin", "obj", "target",
        ".gradle", ".venv", "venv", "__pycache__", ".mypy_cache", ".pytest_cache",
        ".dustcode"
    };
    return kSkip.count(to_lower_copy(name)) > 0;
}

std::string detect_language_from_ext(const std::string& ext_low) {
    if (ext_low == ".cpp" || ext_low == ".cc" || ext_low == ".cxx" || ext_low == ".hpp" || ext_low == ".hh" || ext_low == ".hxx") return "C++";
    if (ext_low == ".c" || ext_low == ".h") return "C/C++";
    if (ext_low == ".cs" || ext_low == ".xaml" || ext_low == ".csproj") return "C#/.NET";
    if (ext_low == ".py") return "Python";
    if (ext_low == ".ts" || ext_low == ".tsx") return "TypeScript";
    if (ext_low == ".js" || ext_low == ".jsx" || ext_low == ".mjs") return "JavaScript";
    if (ext_low == ".rs") return "Rust";
    if (ext_low == ".go") return "Go";
    if (ext_low == ".kt" || ext_low == ".kts") return "Kotlin";
    if (ext_low == ".java") return "Java";
    if (ext_low == ".ps1" || ext_low == ".sh") return "Shell";
    return "";
}

void extract_top_symbols_from_file(const std::filesystem::path& full_path,
                                   const std::string& rel_path,
                                   const std::string& ext_low,
                                   std::vector<RepoSymbolEntry>& out,
                                   size_t max_symbols) {
    if (out.size() >= max_symbols) return;
    std::ifstream ifs(full_path, std::ios::binary);
    if (!ifs) return;

    std::string line;
    int line_no = 0;
    size_t added_here = 0;
    while (std::getline(ifs, line) && line_no < 600 && out.size() < max_symbols && added_here < 10) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = trim_copy(line);
        if (t.empty() || t.rfind("//", 0) == 0 || t.rfind("#", 0) == 0 || t.rfind("/*", 0) == 0) continue;

        auto push_sym = [&](const std::string& kind, const std::string& name) {
            if (name.size() < 2 || name.size() > 64) return;
            out.push_back({rel_path, line_no, kind, name});
            ++added_here;
        };

        auto take_ident_after = [&](const std::string& kw) -> std::string {
            size_t pos = t.find(kw);
            if (pos == std::string::npos) return "";
            if (pos > 0 && is_ident_char(t[pos - 1])) return "";
            size_t i = pos + kw.size();
            while (i < t.size() && t[i] == ' ') ++i;
            // Skip C++ export/final attributes or keywords
            size_t start = i;
            while (i < t.size() && is_ident_char(t[i])) ++i;
            if (i <= start) return "";
            return t.substr(start, i - start);
        };

        if (ext_low == ".hpp" || ext_low == ".h" || ext_low == ".cpp" || ext_low == ".cs" || ext_low == ".kt" || ext_low == ".java" || ext_low == ".ts" || ext_low == ".tsx") {
            if (auto nm = take_ident_after("class "); !nm.empty() && nm != "enum") {
                push_sym("class", nm);
                continue;
            }
            if (auto nm = take_ident_after("struct "); !nm.empty()) {
                push_sym("struct", nm);
                continue;
            }
            if (auto nm = take_ident_after("interface "); !nm.empty()) {
                push_sym("interface", nm);
                continue;
            }
        }
        if (ext_low == ".py") {
            if (t.rfind("class ", 0) == 0) {
                if (auto nm = take_ident_after("class "); !nm.empty()) push_sym("class", nm);
                continue;
            }
            if (t.rfind("def ", 0) == 0 || t.rfind("async def ", 0) == 0) {
                if (auto nm = take_ident_after("def "); !nm.empty()) push_sym("func", nm);
                continue;
            }
        }
        if (ext_low == ".rs") {
            if (auto nm = take_ident_after("struct "); !nm.empty()) { push_sym("struct", nm); continue; }
            if (auto nm = take_ident_after("trait "); !nm.empty()) { push_sym("interface", nm); continue; }
            if (auto nm = take_ident_after("fn "); !nm.empty()) { push_sym("func", nm); continue; }
        }
        if (ext_low == ".go") {
            if (t.rfind("func ", 0) == 0) {
                if (auto nm = take_ident_after("func "); !nm.empty()) push_sym("func", nm);
                continue;
            }
            if (t.rfind("type ", 0) == 0) {
                if (auto nm = take_ident_after("type "); !nm.empty()) push_sym("struct", nm);
                continue;
            }
        }
    }
}

std::string utc_iso_now() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm gmt{};
#ifdef _WIN32
    gmtime_s(&gmt, &tt);
#else
    gmtime_r(&tt, &gmt);
#endif
    std::ostringstream oss;
    oss << std::put_time(&gmt, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

}  // namespace

// ============================================================
// JSON Serializers
// ============================================================

Json CodeDiagnostic::to_json() const {
    Json j = Json::object();
    j.set("file", file);
    j.set("line", line);
    j.set("column", column);
    j.set("code", code);
    j.set("severity", severity);
    j.set("category", category);
    j.set("symbol", symbol);
    j.set("message", message);
    j.set("likelyCause", likely_cause);
    j.set("suggestedFix", suggested_fix);
    j.set("verificationHint", verification_hint);
    return j;
}

Json FailureClassification::to_json() const {
    Json j = Json::object();
    j.set("layer", layer);
    j.set("summary", summary);
    j.set("recommendedAction", recommended_action);
    j.set("missingLocalCompiler", missing_local_compiler);
    j.set("suggestGitHubCloudCompile", suggest_github_cloud_compile);
    return j;
}

Json DiagnosticsReport::to_json() const {
    Json j = Json::object();
    j.set("errorCount", error_count);
    j.set("warningCount", warning_count);
    j.set("testFailureCount", test_failure_count);
    j.set("errorSignature", error_signature);
    j.set("compactSummary", compact_summary);
    j.set("failure", failure.to_json());
    Json arr = Json::array();
    for (const auto& d : diagnostics) arr.push_back(d.to_json());
    j.set("diagnostics", std::move(arr));
    return j;
}

std::string DiagnosticsReport::format_for_agent(size_t max_items) const {
    std::ostringstream oss;
    oss << "Failure Layer: " << failure.layer << "\n";
    if (!failure.summary.empty()) oss << "Summary: " << failure.summary << "\n";
    if (!failure.recommended_action.empty()) oss << "Recommended Action: " << failure.recommended_action << "\n";
    if (failure.suggest_github_cloud_compile) {
        oss << "Cloud Compile Hint: Local compiler unavailable; call github_cloud_compile(action=\"sync_and_compile\") to build on GitHub Actions.\n";
    }
    oss << "Counts: " << error_count << " error(s), " << warning_count << " warning(s), " << test_failure_count << " test failure(s)\n";
    if (!error_signature.empty()) {
        oss << "Error Signature: " << error_signature.substr(0, std::min<size_t>(16, error_signature.size())) << "\n";
    }
    size_t shown = 0;
    for (const auto& d : diagnostics) {
        if (shown >= max_items) {
            oss << "... (" << (diagnostics.size() - shown) << " more diagnostic(s) omitted)\n";
            break;
        }
        oss << "- [" << d.severity;
        if (!d.code.empty()) oss << " " << d.code;
        oss << "] ";
        if (!d.file.empty()) {
            oss << d.file;
            if (d.line > 0) {
                oss << ":" << d.line;
                if (d.column > 0) oss << ":" << d.column;
            }
            oss << " -> ";
        }
        oss << d.message << "\n";
        if (!d.likely_cause.empty()) oss << "  Cause: " << d.likely_cause << "\n";
        if (!d.suggested_fix.empty()) oss << "  Fix: " << d.suggested_fix << "\n";
        ++shown;
    }
    return oss.str();
}

Json RepoSymbolEntry::to_json() const {
    Json j = Json::object();
    j.set("file", file);
    j.set("line", line);
    j.set("kind", kind);
    j.set("name", name);
    return j;
}

Json ToolchainAvailability::to_json() const {
    Json j = Json::object();
    j.set("name", name);
    j.set("available", available);
    j.set("path", resolved_path);
    return j;
}

Json RepoProfile::to_json() const {
    Json j = Json::object();
    j.set("workspaceRoot", workspace_root);
    j.set("primaryLanguage", primary_language);
    j.set("primaryBuildSystem", primary_build_system);
    j.set("totalSourceFiles", total_source_files);
    j.set("requiredCompilerAvailable", required_compiler_available);
    j.set("missingCompilerName", missing_compiler_name);
    j.set("githubCloudCompileRecommended", github_cloud_compile_recommended);
    j.set("recommendedBuildCmd", recommended_build_cmd);
    j.set("recommendedFocusedTestCmd", recommended_focused_test_cmd);
    j.set("recommendedFullTestCmd", recommended_full_test_cmd);
    j.set("recommendedStaticCheckCmd", recommended_static_check_cmd);
    j.set("gitRemoteOwnerRepo", git_remote_owner_repo);
    j.set("gitBranch", git_branch);

    Json langs = Json::array();
    for (const auto& kv : language_counts) {
        Json lo = Json::object();
        lo.set("language", kv.first);
        lo.set("files", kv.second);
        langs.push_back(std::move(lo));
    }
    j.set("languages", std::move(langs));

    Json bs = Json::array();
    for (const auto& b : build_systems) bs.push_back(b);
    j.set("buildSystems", std::move(bs));

    Json tc = Json::array();
    for (const auto& t : toolchains) tc.push_back(t.to_json());
    j.set("toolchains", std::move(tc));

    Json wf = Json::array();
    for (const auto& w : github_workflows) wf.push_back(w);
    j.set("githubWorkflows", std::move(wf));

    Json ins = Json::array();
    for (const auto& f : instruction_files) ins.push_back(f);
    j.set("instructionFiles", std::move(ins));

    Json kf = Json::array();
    for (const auto& f : key_files) kf.push_back(f);
    j.set("keyFiles", std::move(kf));

    Json tf = Json::array();
    for (const auto& f : test_files) tf.push_back(f);
    j.set("testFiles", std::move(tf));

    Json syms = Json::array();
    for (const auto& s : symbols) syms.push_back(s.to_json());
    j.set("symbols", std::move(syms));
    return j;
}

std::string RepoProfile::format_summary() const {
    std::ostringstream oss;
    oss << "Workspace: " << workspace_root << "\n";
    oss << "Primary Language: " << (primary_language.empty() ? "Unknown" : primary_language)
        << " (" << total_source_files << " source files)\n";
    oss << "Build Systems: ";
    if (build_systems.empty()) {
        oss << "none detected\n";
    } else {
        for (size_t i = 0; i < build_systems.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << build_systems[i];
        }
        oss << " (primary: " << primary_build_system << ")\n";
    }
    oss << "Local Compiler Ready: " << (required_compiler_available ? "YES" : "NO");
    if (!missing_compiler_name.empty()) oss << " (missing: " << missing_compiler_name << ")";
    if (github_cloud_compile_recommended) oss << " -> GitHub Cloud Compile recommended!";
    oss << "\n";
    if (!git_remote_owner_repo.empty()) {
        oss << "GitHub Repo: " << git_remote_owner_repo;
        if (!git_branch.empty()) oss << " (branch: " << git_branch << ")";
        oss << "\n";
    }
    if (!github_workflows.empty()) {
        oss << "GitHub Workflows: ";
        for (size_t i = 0; i < github_workflows.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << github_workflows[i];
        }
        oss << "\n";
    }
    if (!recommended_build_cmd.empty()) oss << "Build Cmd: " << recommended_build_cmd << "\n";
    if (!recommended_focused_test_cmd.empty()) oss << "Focused Test Cmd: " << recommended_focused_test_cmd << "\n";
    if (!recommended_full_test_cmd.empty()) oss << "Full Test Cmd: " << recommended_full_test_cmd << "\n";
    if (!recommended_static_check_cmd.empty()) oss << "Static/Sanitizer Cmd: " << recommended_static_check_cmd << "\n";
    if (!instruction_files.empty()) {
        oss << "Project Instructions: ";
        for (size_t i = 0; i < instruction_files.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << instruction_files[i];
        }
        oss << "\n";
    }
    if (!symbols.empty()) {
        oss << "Indexed Top Symbols (" << symbols.size() << "):\n";
        size_t lim = std::min<size_t>(symbols.size(), 40);
        for (size_t i = 0; i < lim; ++i) {
            oss << "  " << symbols[i].kind << " " << symbols[i].name
                << " (" << symbols[i].file << ":" << symbols[i].line << ")\n";
        }
    }
    return oss.str();
}

Json ModelRouteDecision::to_json() const {
    Json j = Json::object();
    j.set("tier", tier);
    j.set("recommendedEffort", recommended_effort);
    j.set("reason", reason);
    return j;
}

Json TaskCheckpoint::to_json() const {
    Json j = Json::object();
    j.set("timestamp", timestamp);
    j.set("objective", objective);
    j.set("phase", phase);
    j.set("pauseReason", pause_reason);
    Json mf = Json::array();
    for (const auto& f : modified_files) mf.push_back(f);
    j.set("modifiedFiles", std::move(mf));
    j.set("lastBuildStatus", last_build_status);
    j.set("lastTestSummary", last_test_summary);
    j.set("lastErrorSignature", last_error_signature);
    j.set("lastDiagnosticsSummary", last_diagnostics_summary);
    j.set("nextStep", next_step);
    return j;
}

std::optional<TaskCheckpoint> TaskCheckpoint::from_json(const Json& j) {
    if (!j.is_object()) return std::nullopt;
    TaskCheckpoint cp;
    cp.timestamp = j.get("timestamp").as_string_or("");
    cp.objective = j.get("objective").as_string_or("");
    cp.phase = j.get("phase").as_string_or("idle");
    cp.pause_reason = j.get("pauseReason").as_string_or("");
    if (j.get("modifiedFiles").is_array()) {
        for (const auto& f : j.get("modifiedFiles").as_array()) {
            if (f.is_string() && !f.as_string().empty()) cp.modified_files.push_back(f.as_string());
        }
    }
    cp.last_build_status = j.get("lastBuildStatus").as_string_or("");
    cp.last_test_summary = j.get("lastTestSummary").as_string_or("");
    cp.last_error_signature = j.get("lastErrorSignature").as_string_or("");
    cp.last_diagnostics_summary = j.get("lastDiagnosticsSummary").as_string_or("");
    cp.next_step = j.get("nextStep").as_string_or("");
    return cp;
}

// ============================================================
// Loop Protection (stops identical blind loops, zero token cap)
// ============================================================

LoopTracker::LoopStatus LoopTracker::record_outcome(bool succeeded, const std::string& error_signature, int error_count) {
    LoopStatus st;
    if (succeeded || error_signature.empty()) {
        reset();
        return st;
    }
    if (error_signature == last_sig_ && error_count >= last_err_count_) {
        ++consecutive_count_;
    } else {
        last_sig_ = error_signature;
        last_err_count_ = error_count;
        consecutive_count_ = 1;
    }
    st.consecutive_count = consecutive_count_;
    st.signature = last_sig_;
    if (consecutive_count_ >= 3) {
        st.repeated_failure = true;
        st.warning = "Loop protection: the last " + std::to_string(consecutive_count_) +
                     " build/test attempts produced the exact same error signature without reducing errors. "
                     "Change strategy, inspect the root cause, or check if a dependency/compiler is missing.";
    }
    return st;
}

void LoopTracker::reset() {
    last_sig_.clear();
    last_err_count_ = 0;
    consecutive_count_ = 0;
}

// ============================================================
// Diagnostics & Failure Layer Parser
// ============================================================

FailureClassification classify_failure(std::string_view raw_output,
                                       int exit_code,
                                       const DiagnosticsReport& partial_diag) {
    FailureClassification fc;
    if (exit_code == 0 && partial_diag.error_count == 0 && partial_diag.test_failure_count == 0) {
        fc.layer = "none";
        fc.summary = "Command succeeded cleanly.";
        return fc;
    }

    std::string low = to_lower_copy(strip_ansi(raw_output));

    // 1. Sandbox block
    if (low.find("[sandbox fail-closed]") != std::string::npos ||
        low.find("blocked in read-only mode/sandbox") != std::string::npos ||
        (low.find("appcontainer") != std::string::npos && low.find("denied") != std::string::npos) ||
        low.find("blocked by sandbox") != std::string::npos ||
        (low.find("seccomp") != std::string::npos && low.find("eacces") != std::string::npos)) {
        fc.layer = "sandbox_blocked";
        fc.summary = "Operation blocked by the active OS sandbox policy.";
        fc.recommended_action = "Switch OS Sandbox to Workspace + Net or allow the target folder if this command legitimately needs access.";
        return fc;
    }

    // 2. Missing local compiler / toolchain -> explicitly recommend GitHub Cloud Compile!
    bool missing_tool_phrase =
        low.find("is not recognized as an internal or external command") != std::string::npos ||
        low.find("command not found") != std::string::npos ||
        low.find("not recognized as the name of a cmdlet") != std::string::npos ||
        low.find("no c++ compiler") != std::string::npos ||
        low.find("cmake_cxx_compiler not set") != std::string::npos ||
        low.find("could not find any instance of visual studio") != std::string::npos ||
        low.find("sdk was not found") != std::string::npos ||
        low.find("no such file or directory: 'g++'") != std::string::npos ||
        low.find("no such file or directory: 'cl'") != std::string::npos;

    bool mentions_compiler =
        low.find("'cl'") != std::string::npos || low.find("cl.exe") != std::string::npos ||
        low.find("'g++'") != std::string::npos || low.find("g++:") != std::string::npos ||
        low.find("'clang") != std::string::npos || low.find("clang++") != std::string::npos ||
        low.find("'cmake'") != std::string::npos || low.find("cmake:") != std::string::npos ||
        low.find("'dotnet'") != std::string::npos || low.find("dotnet:") != std::string::npos ||
        low.find("'msbuild'") != std::string::npos || low.find("'cargo'") != std::string::npos ||
        low.find("'rustc'") != std::string::npos || low.find("'go'") != std::string::npos ||
        low.find("'gradle'") != std::string::npos || low.find("visual studio") != std::string::npos ||
        low.find("cmake_cxx_compiler") != std::string::npos;

    if (missing_tool_phrase && mentions_compiler) {
        fc.layer = "missing_compiler";
        fc.missing_local_compiler = true;
        fc.suggest_github_cloud_compile = true;
        fc.summary = "Required local compiler or build SDK is not installed on this PC.";
        fc.recommended_action = "Compile this project remotely on GitHub Actions using github_cloud_compile (or install the required compiler locally).";
        return fc;
    }

    // 3. Auth error
    if (low.find("http 401") != std::string::npos || low.find("http 403") != std::string::npos ||
        low.find("authentication failed") != std::string::npos || low.find("bad credentials") != std::string::npos ||
        low.find("unauthorized") != std::string::npos) {
        fc.layer = "auth_error";
        fc.summary = "Authentication or permission token rejected.";
        fc.recommended_action = "Verify credentials or token scopes in Settings (Dust / GitHub token).";
        return fc;
    }

    // 4. Network error
    if (low.find("could not resolve host") != std::string::npos ||
        low.find("name or service not known") != std::string::npos ||
        low.find("connection refused") != std::string::npos ||
        low.find("network is unreachable") != std::string::npos ||
        low.find("unable to connect to the remote server") != std::string::npos ||
        low.find("err_internet_disconnected") != std::string::npos) {
        fc.layer = "network_error";
        fc.summary = "Network request failed (offline, DNS failure, or No-Net sandbox active).";
        fc.recommended_action = "Check connectivity or switch OS Sandbox to Workspace + Net if downloading packages.";
        return fc;
    }

    // 5. Permission error
    if (low.find("permission denied") != std::string::npos || low.find("access is denied") != std::string::npos ||
        low.find("eacces") != std::string::npos) {
        fc.layer = "permission_error";
        fc.summary = "Filesystem or process permission denied.";
        fc.recommended_action = "Check file lock/permissions or verify the target path is inside the allowed workspace.";
        return fc;
    }

    // 6. Missing dependency / module
    if (low.find("modulenotfounderror") != std::string::npos ||
        low.find("cannot find module") != std::string::npos ||
        low.find("could not find a package configuration file") != std::string::npos ||
        (low.find("nuget package") != std::string::npos && low.find("not found") != std::string::npos)) {
        fc.layer = "missing_dependency";
        fc.summary = "Required library, package, or module is missing.";
        fc.recommended_action = "Install or restore project dependencies before rebuilding.";
        return fc;
    }

    // 7. Test failure vs code error
    if (partial_diag.test_failure_count > 0 && partial_diag.error_count == 0) {
        fc.layer = "test_failure";
        fc.summary = "Build succeeded, but " + std::to_string(partial_diag.test_failure_count) + " test check(s) failed.";
        fc.recommended_action = "Inspect the failing test assertion(s), fix the root cause, and re-run focused then full tests.";
        return fc;
    }

    if (partial_diag.error_count > 0) {
        fc.layer = "code_error";
        fc.summary = "Build or static analysis failed with " + std::to_string(partial_diag.error_count) + " error(s).";
        fc.recommended_action = "Fix the reported compiler/linker/syntax errors in order, then rebuild and verify.";
        return fc;
    }

    if (missing_tool_phrase) {
        fc.layer = "environment_error";
        fc.summary = "A required CLI tool was not found on PATH.";
        fc.recommended_action = "Check installed tools with get_system_info or use GitHub Cloud Compile for remote builds.";
        return fc;
    }

    fc.layer = "environment_error";
    fc.summary = "Command exited with non-zero status (" + std::to_string(exit_code) + ") without structured compiler diagnostics.";
    fc.recommended_action = "Inspect the raw output lines for runtime or tool configuration errors.";
    return fc;
}

DiagnosticsReport parse_build_and_test_diagnostics(std::string_view raw_output,
                                                   int exit_code,
                                                   const std::filesystem::path& workspace_root) {
    DiagnosticsReport rep;
    std::string clean = strip_ansi(raw_output);
    std::vector<std::string> lines;
    {
        std::istringstream iss(clean);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            lines.push_back(std::move(ln));
        }
    }

    std::set<std::string> seen_keys;
    auto add_diag = [&](CodeDiagnostic d) {
        if (rep.diagnostics.size() >= 80) return;
        std::string key = d.severity + "|" + d.file + "|" + std::to_string(d.line) + "|" + d.code + "|" + d.message;
        if (!seen_keys.insert(key).second) return;
        if (d.severity == "warning") ++rep.warning_count;
        else if (d.severity == "test_failure") ++rep.test_failure_count;
        else ++rep.error_count;
        rep.diagnostics.push_back(std::move(d));
    };

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& ln = lines[i];
        std::string t = trim_copy(ln);
        if (t.empty()) continue;

        // 1. Rust multi-line diagnostic: error[E0425]: msg \n  --> file:line:col
        if (t.rfind("error[", 0) == 0 || t.rfind("warning[", 0) == 0) {
            size_t rb = t.find("]: ");
            if (rb != std::string::npos) {
                CodeDiagnostic d;
                d.severity = (t[0] == 'w') ? "warning" : "error";
                size_t lb = t.find('[');
                d.code = t.substr(lb + 1, rb - lb - 1);
                d.message = trim_copy(t.substr(rb + 3));
                d.category = "compile";
                if (i + 1 < lines.size()) {
                    std::string nxt = trim_copy(lines[i + 1]);
                    if (nxt.rfind("--> ", 0) == 0) {
                        std::string loc = trim_copy(nxt.substr(4));
                        size_t c2 = loc.rfind(':');
                        size_t c1 = (c2 != std::string::npos) ? loc.rfind(':', c2 - 1) : std::string::npos;
                        if (c1 != std::string::npos && c2 != std::string::npos) {
                            d.file = make_rel_path(loc.substr(0, c1), workspace_root);
                            d.line = parse_positive_int(loc.substr(c1 + 1, c2 - c1 - 1));
                            d.column = parse_positive_int(loc.substr(c2 + 1));
                        }
                    }
                }
                enrich_diagnostic(d);
                add_diag(std::move(d));
                continue;
            }
        }

        // 2. Python traceback frame: File "path", line N, in func
        if (t.rfind("File \"", 0) == 0) {
            size_t q2 = t.find("\", line ", 6);
            if (q2 != std::string::npos) {
                std::string fpath = t.substr(6, q2 - 6);
                size_t num_start = q2 + 8;
                size_t num_end = num_start;
                while (num_end < t.size() && std::isdigit(static_cast<unsigned char>(t[num_end]))) ++num_end;
                int lno = parse_positive_int(t.substr(num_start, num_end - num_start));
                std::string sym;
                size_t in_pos = t.find(", in ", num_end);
                if (in_pos != std::string::npos) sym = trim_copy(t.substr(in_pos + 5));
                // Peek ahead up to 3 lines for ExceptionType: message
                std::string exc_msg;
                for (size_t k = i + 1; k < std::min(lines.size(), i + 4); ++k) {
                    std::string kt = trim_copy(lines[k]);
                    if (kt.find("Error:") != std::string::npos || kt.find("Exception:") != std::string::npos) {
                        exc_msg = kt;
                        break;
                    }
                }
                if (!exc_msg.empty()) {
                    CodeDiagnostic d;
                    d.file = make_rel_path(fpath, workspace_root);
                    d.line = lno;
                    d.symbol = sym;
                    d.severity = "error";
                    d.category = (exc_msg.find("SyntaxError") != std::string::npos) ? "syntax" : "runtime";
                    d.message = exc_msg;
                    size_t colon = exc_msg.find(':');
                    if (colon != std::string::npos && colon <= 32) d.code = exc_msg.substr(0, colon);
                    enrich_diagnostic(d);
                    add_diag(std::move(d));
                    continue;
                }
            }
        }

        // 3. CMake Error at path:line (cmd):
        if (t.rfind("CMake Error at ", 0) == 0) {
            std::string sub = t.substr(15);
            size_t sp = sub.find(' ');
            std::string loc = (sp == std::string::npos) ? sub : sub.substr(0, sp);
            size_t col_p = loc.rfind(':');
            CodeDiagnostic d;
            d.severity = "error";
            d.category = "cmake";
            d.code = "CMAKE";
            if (col_p != std::string::npos) {
                d.file = make_rel_path(loc.substr(0, col_p), workspace_root);
                d.line = parse_positive_int(loc.substr(col_p + 1));
            }
            std::string msg = (i + 1 < lines.size()) ? trim_copy(lines[i + 1]) : t;
            d.message = msg.empty() ? t : msg;
            enrich_diagnostic(d);
            add_diag(std::move(d));
            continue;
        }

        // 4. ASan / UBSan summary lines
        if (t.find("SUMMARY: AddressSanitizer:") != std::string::npos ||
            t.find("SUMMARY: UndefinedBehaviorSanitizer:") != std::string::npos ||
            t.find("ERROR: AddressSanitizer:") != std::string::npos) {
            CodeDiagnostic d;
            d.severity = "fatal";
            d.category = "sanitizer";
            d.code = (t.find("UndefinedBehavior") != std::string::npos) ? "UBSAN" : "ASAN";
            d.message = t;
            enrich_diagnostic(d);
            add_diag(std::move(d));
            continue;
        }

        // 5. Paren style (MSVC / MSBuild / C# / XAML / TS)
        {
            CodeDiagnostic d;
            if (try_parse_paren_diagnostic(t, workspace_root, d)) {
                add_diag(std::move(d));
                continue;
            }
        }

        // 6. Colon style (GCC / Clang / Go / Kotlin / TS / UBSan)
        {
            CodeDiagnostic d;
            if (try_parse_colon_diagnostic(t, workspace_root, d)) {
                add_diag(std::move(d));
                continue;
            }
        }

        // 7. Standalone MSVC linker error: LINK : fatal error LNK1120: ...
        if (t.find(" error LNK") != std::string::npos) {
            CodeDiagnostic d;
            d.severity = "error";
            d.category = "linker";
            size_t lp = t.find("LNK");
            if (lp != std::string::npos && lp + 7 <= t.size()) d.code = t.substr(lp, 7);
            d.message = t;
            enrich_diagnostic(d);
            add_diag(std::move(d));
            continue;
        }

        // 8. Test failures (pytest FAILED, DustCode FAIL:, CTest Failed)
        if (t.rfind("FAIL:", 0) == 0 || t.rfind("FAILED ", 0) == 0 ||
            (t.find("] FAIL ") != std::string::npos) ||
            (t.find("***Failed") != std::string::npos)) {
            CodeDiagnostic d;
            d.severity = "test_failure";
            d.category = "test";
            d.code = "TEST_FAIL";
            d.message = t;
            if (t.rfind("FAILED ", 0) == 0) {
                size_t sep = t.find("::", 7);
                if (sep != std::string::npos) {
                    d.file = make_rel_path(t.substr(7, sep - 7), workspace_root);
                    size_t sp2 = t.find(' ', sep + 2);
                    d.symbol = t.substr(sep + 2, sp2 == std::string::npos ? std::string::npos : (sp2 - sep - 2));
                }
            }
            enrich_diagnostic(d);
            add_diag(std::move(d));
            continue;
        }
    }

    rep.failure = classify_failure(clean, exit_code, rep);

    // Canonical error signature for loop protection
    if (rep.error_count > 0 || rep.test_failure_count > 0 || exit_code != 0) {
        std::ostringstream sig_ss;
        sig_ss << rep.failure.layer << "|";
        int used = 0;
        for (const auto& d : rep.diagnostics) {
            if (d.severity == "warning") continue;
            sig_ss << d.file << ":" << d.line << ":" << d.code << ":" << d.message.substr(0, 80) << "\n";
            if (++used >= 12) break;
        }
        if (used == 0) {
            sig_ss << "exit=" << exit_code << "|" << clean.substr(0, std::min<size_t>(240, clean.size()));
        }
        rep.error_signature = LocalToolExecutor::sha256_hex(sig_ss.str());
    }

    if (exit_code == 0 && rep.error_count == 0 && rep.test_failure_count == 0) {
        rep.compact_summary = "OK (0 errors, " + std::to_string(rep.warning_count) + " warnings)";
    } else {
        rep.compact_summary = rep.failure.layer + ": " + std::to_string(rep.error_count) + " error(s), " +
                              std::to_string(rep.test_failure_count) + " test failure(s), " +
                              std::to_string(rep.warning_count) + " warning(s)";
    }
    return rep;
}

// ============================================================
// Fast PATH Lookup & GitHub Remote Parser
// ============================================================

std::string find_executable_on_path(std::string_view exe_name) {
    if (exe_name.empty()) return "";
    std::string path_str;
#ifdef _WIN32
    char* raw_path = nullptr;
    size_t raw_len = 0;
    if (_dupenv_s(&raw_path, &raw_len, "PATH") == 0 && raw_path) {
        path_str.assign(raw_path);
        free(raw_path);
    }
#else
    if (const char* path_env = std::getenv("PATH")) {
        path_str.assign(path_env);
    }
#endif
    if (path_str.empty()) return "";
#ifdef _WIN32
    const char sep = ';';
    std::vector<std::string> exts = {"", ".exe", ".cmd", ".bat"};
#else
    const char sep = ':';
    std::vector<std::string> exts = {""};
#endif
    size_t start = 0;
    while (start <= path_str.size()) {
        size_t end = path_str.find(sep, start);
        std::string dir = (end == std::string::npos) ? path_str.substr(start) : path_str.substr(start, end - start);
        if (!dir.empty()) {
            std::filesystem::path base(dir);
            for (const auto& ext : exts) {
                std::filesystem::path cand = base / (std::string(exe_name) + ext);
                std::error_code ec;
                if (std::filesystem::exists(cand, ec) && std::filesystem::is_regular_file(cand, ec)) {
                    return cand.string();
                }
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return "";
}

std::string parse_github_owner_repo_from_url(std::string_view url) {
    std::string u = trim_copy(url);
    if (u.empty()) return "";
    // Remove trailing .git or /
    while (!u.empty() && u.back() == '/') u.pop_back();
    if (u.size() > 4 && u.substr(u.size() - 4) == ".git") {
        u = u.substr(0, u.size() - 4);
    }
    std::string low = to_lower_copy(u);
    size_t gh = low.find("github.com");
    if (gh == std::string::npos) return "";
    size_t after = gh + 10;
    if (after >= u.size()) return "";
    if (u[after] == '/' || u[after] == ':') ++after;
    std::string tail = u.substr(after);
    size_t slash = tail.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= tail.size()) return "";
    std::string owner = tail.substr(0, slash);
    std::string rest = tail.substr(slash + 1);
    size_t slash2 = rest.find('/');
    std::string repo = (slash2 == std::string::npos) ? rest : rest.substr(0, slash2);
    if (owner.empty() || repo.empty()) return "";
    return owner + "/" + repo;
}

// ============================================================
// Fast Repository Profiler & Symbol Indexer
// ============================================================

RepoProfile analyze_repository(const std::filesystem::path& workspace_root,
                               size_t max_files,
                               size_t max_symbols) {
    RepoProfile prof;
    prof.workspace_root = workspace_root.string();

    // 1. Fast toolchain availability check (zero subprocess spawning!)
    const std::vector<std::string> kTools = {
        "git", "gh", "cmake", "ninja", "make", "cl", "msbuild",
        "g++", "clang++", "dotnet", "cargo", "rustc", "go",
        "node", "npm", "python3", "python", "gradle"
    };
    std::map<std::string, bool> has_tool;
    for (const auto& t : kTools) {
        std::string found = find_executable_on_path(t);
        has_tool[t] = !found.empty();
        prof.toolchains.push_back({t, !found.empty(), found});
    }

    // 2. Parse .git/HEAD and .git/config directly (works even if git is not installed!)
    std::error_code ec;
    if (std::filesystem::exists(workspace_root / ".git" / "HEAD", ec)) {
        std::ifstream hf(workspace_root / ".git" / "HEAD");
        std::string hl;
        if (hf && std::getline(hf, hl)) {
            hl = trim_copy(hl);
            const std::string ref_prefix = "ref: refs/heads/";
            if (hl.rfind(ref_prefix, 0) == 0) prof.git_branch = hl.substr(ref_prefix.size());
            else prof.git_branch = hl.substr(0, std::min<size_t>(12, hl.size()));
        }
    }
    if (std::filesystem::exists(workspace_root / ".git" / "config", ec)) {
        std::ifstream cf(workspace_root / ".git" / "config");
        std::string cl;
        bool in_origin = false;
        while (std::getline(cf, cl)) {
            std::string t = trim_copy(cl);
            if (!t.empty() && t.front() == '[') {
                in_origin = (t.find("remote \"origin\"") != std::string::npos);
                continue;
            }
            if (in_origin && t.rfind("url", 0) == 0) {
                size_t eq = t.find('=');
                if (eq != std::string::npos) {
                    prof.git_remote_owner_repo = parse_github_owner_repo_from_url(t.substr(eq + 1));
                    if (!prof.git_remote_owner_repo.empty()) break;
                }
            }
        }
    }

    // 3. Scan .github/workflows/*.yml|yaml
    std::filesystem::path wf_dir = workspace_root / ".github" / "workflows";
    if (std::filesystem::exists(wf_dir, ec) && std::filesystem::is_directory(wf_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(wf_dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string ext = to_lower_copy(entry.path().extension().string());
            if (ext == ".yml" || ext == ".yaml") {
                prof.github_workflows.push_back(entry.path().filename().string());
            }
        }
        std::sort(prof.github_workflows.begin(), prof.github_workflows.end());
    }

    // 4. Walk workspace files (bounded)
    std::map<std::string, int> lang_map;
    std::set<std::string> build_set;
    bool has_csproj = false;
    bool has_sln = false;
    bool has_cmake = false;
    bool has_makefile = false;
    bool has_cargo = false;
    bool has_gomod = false;
    bool has_pkgjson = false;
    bool has_pyproject = false;
    bool has_gradle = false;

    if (std::filesystem::exists(workspace_root, ec) && std::filesystem::is_directory(workspace_root, ec)) {
        std::filesystem::recursive_directory_iterator it(
            workspace_root, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        size_t scanned = 0;
        for (; !ec && it != end && scanned < max_files; it.increment(ec)) {
            std::error_code e2;
            std::string fname = it->path().filename().string();
            bool is_d = it->is_directory(e2);
            if (is_d) {
                if (should_skip_dir(fname)) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(e2)) continue;
            ++scanned;

            auto rel_p = std::filesystem::relative(it->path(), workspace_root, e2);
            if (e2) continue;
            std::string rel = normalize_slashes(rel_p.string());
            std::string fname_low = to_lower_copy(fname);
            std::string ext_low = to_lower_copy(it->path().extension().string());

            // Detect instruction files
            if (fname_low == "dustcode.md" || fname_low == "agents.md" || fname_low == "claude.md" ||
                fname_low == "readme.md" || rel == ".dustcode/instructions.md") {
                prof.instruction_files.push_back(rel);
            }

            // Detect build systems
            if (fname_low == "cmakelists.txt") { has_cmake = true; build_set.insert("cmake"); prof.key_files.push_back(rel); }
            else if (fname_low == "makefile" || fname_low == "gnumakefile") { has_makefile = true; build_set.insert("makefile"); prof.key_files.push_back(rel); }
            else if (ext_low == ".csproj") { has_csproj = true; build_set.insert("dotnet"); prof.key_files.push_back(rel); }
            else if (ext_low == ".sln") { has_sln = true; build_set.insert("dotnet"); prof.key_files.push_back(rel); }
            else if (fname_low == "cargo.toml") { has_cargo = true; build_set.insert("cargo"); prof.key_files.push_back(rel); }
            else if (fname_low == "go.mod") { has_gomod = true; build_set.insert("go"); prof.key_files.push_back(rel); }
            else if (fname_low == "package.json") { has_pkgjson = true; build_set.insert("node"); prof.key_files.push_back(rel); }
            else if (fname_low == "pyproject.toml" || fname_low == "requirements.txt" || fname_low == "setup.py") {
                has_pyproject = true; build_set.insert("python"); prof.key_files.push_back(rel);
            } else if (fname_low == "build.gradle" || fname_low == "build.gradle.kts") {
                has_gradle = true; build_set.insert("gradle"); prof.key_files.push_back(rel);
            }

            // Language counts
            std::string lang = detect_language_from_ext(ext_low);
            if (!lang.empty()) {
                ++lang_map[lang];
                ++prof.total_source_files;

                std::string rel_low = to_lower_copy(rel);
                if (rel_low.find("test") != std::string::npos || rel_low.find("spec.") != std::string::npos) {
                    if (prof.test_files.size() < 40) prof.test_files.push_back(rel);
                }
                if (prof.symbols.size() < max_symbols && it->file_size(e2) <= 256u * 1024u) {
                    extract_top_symbols_from_file(it->path(), rel, ext_low, prof.symbols, max_symbols);
                }
            }
        }
    }

    for (const auto& kv : lang_map) prof.language_counts.push_back(kv);
    std::sort(prof.language_counts.begin(), prof.language_counts.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    if (!prof.language_counts.empty()) prof.primary_language = prof.language_counts.front().first;

    for (const auto& b : build_set) prof.build_systems.push_back(b);

    // 5. Select primary build system, commands, and compiler availability
    if (has_cmake) {
        prof.primary_build_system = "cmake";
#ifdef _WIN32
        bool has_cpp = has_tool["cl"] || has_tool["g++"] || has_tool["clang++"];
        prof.required_compiler_available = has_tool["cmake"] && has_cpp;
        if (!has_tool["cmake"]) prof.missing_compiler_name = "cmake";
        else if (!has_cpp) prof.missing_compiler_name = "MSVC (cl.exe) / g++ / clang++";
        prof.recommended_build_cmd = "cmake -S . -B build && cmake --build build --config Release --parallel";
        prof.recommended_focused_test_cmd = "ctest --test-dir build -C Release --output-on-failure";
        prof.recommended_full_test_cmd = "ctest --test-dir build -C Release --output-on-failure";
#else
        bool has_cpp = has_tool["g++"] || has_tool["clang++"];
        if (has_makefile && has_tool["make"] && has_cpp) {
            prof.required_compiler_available = true;
            prof.recommended_build_cmd = "make -j4";
            prof.recommended_focused_test_cmd = "make test";
            prof.recommended_full_test_cmd = "make test";
            prof.recommended_static_check_cmd = "make asan-test";
        } else {
            prof.required_compiler_available = has_tool["cmake"] && has_cpp;
            if (!has_tool["cmake"]) prof.missing_compiler_name = "cmake";
            else if (!has_cpp) prof.missing_compiler_name = "g++ / clang++";
            prof.recommended_build_cmd = "cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel";
            prof.recommended_focused_test_cmd = "ctest --test-dir build --output-on-failure";
            prof.recommended_full_test_cmd = "ctest --test-dir build --output-on-failure";
        }
#endif
    } else if (has_makefile) {
        prof.primary_build_system = "makefile";
        bool has_cpp = has_tool["g++"] || has_tool["clang++"] || has_tool["cl"];
        prof.required_compiler_available = has_tool["make"] && has_cpp;
        if (!has_tool["make"]) prof.missing_compiler_name = "make";
        else if (!has_cpp) prof.missing_compiler_name = "g++ / clang++";
        prof.recommended_build_cmd = "make";
        prof.recommended_focused_test_cmd = "make test";
        prof.recommended_full_test_cmd = "make test";
    } else if (has_csproj || has_sln) {
        prof.primary_build_system = "dotnet";
        prof.required_compiler_available = has_tool["dotnet"];
        if (!prof.required_compiler_available) prof.missing_compiler_name = "dotnet SDK";
        prof.recommended_build_cmd = "dotnet build --nologo";
        prof.recommended_focused_test_cmd = "dotnet test --no-build --nologo";
        prof.recommended_full_test_cmd = "dotnet test --nologo";
    } else if (has_cargo) {
        prof.primary_build_system = "cargo";
        prof.required_compiler_available = has_tool["cargo"];
        if (!prof.required_compiler_available) prof.missing_compiler_name = "Rust (cargo/rustc)";
        prof.recommended_build_cmd = "cargo build";
        prof.recommended_focused_test_cmd = "cargo test";
        prof.recommended_full_test_cmd = "cargo test";
        prof.recommended_static_check_cmd = "cargo clippy --all-targets";
    } else if (has_gomod) {
        prof.primary_build_system = "go";
        prof.required_compiler_available = has_tool["go"];
        if (!prof.required_compiler_available) prof.missing_compiler_name = "Go toolchain (go)";
        prof.recommended_build_cmd = "go build ./...";
        prof.recommended_focused_test_cmd = "go test ./...";
        prof.recommended_full_test_cmd = "go test -race ./...";
        prof.recommended_static_check_cmd = "go vet ./...";
    } else if (has_pkgjson) {
        prof.primary_build_system = "node";
        prof.required_compiler_available = has_tool["node"] && has_tool["npm"];
        if (!prof.required_compiler_available) prof.missing_compiler_name = "Node.js / npm";
        prof.recommended_build_cmd = "npm run build";
        prof.recommended_focused_test_cmd = "npm test";
        prof.recommended_full_test_cmd = "npm test";
    } else if (has_gradle) {
        prof.primary_build_system = "gradle";
        bool has_gradlew = std::filesystem::exists(workspace_root / "gradlew", ec) ||
                           std::filesystem::exists(workspace_root / "gradlew.bat", ec);
        prof.required_compiler_available = has_tool["gradle"] || has_gradlew;
        if (!prof.required_compiler_available) prof.missing_compiler_name = "Gradle / JDK";
        prof.recommended_build_cmd = has_gradlew ? "./gradlew assembleDebug" : "gradle build";
        prof.recommended_focused_test_cmd = has_gradlew ? "./gradlew test" : "gradle test";
        prof.recommended_full_test_cmd = prof.recommended_focused_test_cmd;
    } else if (has_pyproject || prof.primary_language == "Python") {
        prof.primary_build_system = "python";
        bool has_py = has_tool["python3"] || has_tool["python"];
        prof.required_compiler_available = has_py;
        if (!has_py) prof.missing_compiler_name = "Python";
        std::string py_exe = has_tool["python3"] ? "python3" : "python";
        prof.recommended_build_cmd = py_exe + " -m compileall -q .";
        prof.recommended_focused_test_cmd = py_exe + " -m pytest -q";
        prof.recommended_full_test_cmd = py_exe + " -m pytest";
    } else {
        prof.primary_build_system = "unknown";
        prof.required_compiler_available = true;
    }

    prof.github_cloud_compile_recommended =
        (prof.primary_build_system != "unknown" && !prof.required_compiler_available);

    std::sort(prof.instruction_files.begin(), prof.instruction_files.end());
    std::sort(prof.key_files.begin(), prof.key_files.end());
    if (prof.key_files.size() > 30) prof.key_files.resize(30);
    return prof;
}

// ============================================================
// Smart Context Output Compactor
// ============================================================

std::string compact_tool_output(std::string_view raw,
                                const DiagnosticsReport* diag,
                                size_t max_chars) {
    if (raw.size() <= max_chars) return std::string(raw);
    std::ostringstream oss;
    if (diag && (diag->error_count > 0 || diag->test_failure_count > 0 || diag->failure.layer != "none")) {
        oss << "[Compacted Build/Command Output: " << raw.size() << " chars -> structured diagnostics + excerpts]\n"
            << diag->format_for_agent(25) << "\n--- Key Raw Excerpt ---\n";
    } else {
        oss << "[Compacted Output: " << raw.size() << " chars]\n";
    }
    size_t head_len = std::min<size_t>(max_chars / 3, raw.size());
    size_t tail_len = std::min<size_t>(max_chars / 2, raw.size() > head_len ? raw.size() - head_len : 0);
    oss << raw.substr(0, head_len);
    if (head_len + tail_len < raw.size()) {
        oss << "\n... [" << (raw.size() - head_len - tail_len) << " chars compacted] ...\n";
    }
    if (tail_len > 0) {
        oss << raw.substr(raw.size() - tail_len);
    }
    return oss.str();
}

// ============================================================
// Smart Model / Reasoning Effort Router
// ============================================================

ModelRouteDecision recommend_model_route(std::string_view prompt, const RepoProfile* repo) {
    ModelRouteDecision dec;
    std::string low = to_lower_copy(prompt);

    bool deep_signal =
        low.find("architect") != std::string::npos || low.find("refactor") != std::string::npos ||
        low.find("security") != std::string::npos || low.find("sandbox") != std::string::npos ||
        low.find("memory") != std::string::npos || low.find("race") != std::string::npos ||
        low.find("deadlock") != std::string::npos || low.find("asan") != std::string::npos ||
        low.find("crash") != std::string::npos || low.find("compile") != std::string::npos ||
        low.find("github") != std::string::npos || low.find("fix all") != std::string::npos ||
        low.find("debug") != std::string::npos || low.find("implement") != std::string::npos ||
        low.find("upgrade") != std::string::npos || low.find("rewrite") != std::string::npos ||
        prompt.size() > 350;

    bool fast_signal =
        !deep_signal && prompt.size() < 160 &&
        (low.find("list ") != std::string::npos || low.find("show ") != std::string::npos ||
         low.find("what is") != std::string::npos || low.find("where is") != std::string::npos ||
         low.find("find ") != std::string::npos || low.find("status") != std::string::npos ||
         low.find("explain") != std::string::npos || low.find("summarize") != std::string::npos ||
         low.find("rename ") != std::string::npos);

    if (fast_signal) {
        dec.tier = "fast";
        dec.recommended_effort = "low";
        dec.reason = "Short lookup, explanation, or simple edit routed to fast low-effort pass.";
    } else if (deep_signal) {
        dec.tier = "deep_reasoning";
        dec.recommended_effort = "max_auto";
        dec.reason = "Complex coding, debugging, build/security, or multi-file task routed to maximum supported reasoning.";
        if (repo && (repo->primary_language == "C++" || repo->primary_language == "Rust")) {
            dec.reason += " (" + repo->primary_language + " systems codebase).";
        }
    } else {
        dec.tier = "coding";
        dec.recommended_effort = "high";
        dec.reason = "Standard implementation/test task routed to high coding effort.";
    }
    return dec;
}

// ============================================================
// Real-Limit Task Checkpoint Store
// ============================================================

bool save_task_checkpoint(const std::filesystem::path& workspace_root,
                          const TaskCheckpoint& cp,
                          std::string* error_out) {
    if (workspace_root.empty()) {
        if (error_out) *error_out = "Empty workspace root";
        return false;
    }
    std::error_code ec;
    std::filesystem::path dir = workspace_root / ".dustcode";
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        if (error_out) *error_out = "Failed to create .dustcode directory: " + ec.message();
        return false;
    }
    TaskCheckpoint copy = cp;
    if (copy.timestamp.empty()) copy.timestamp = utc_iso_now();

    std::filesystem::path target = dir / "task_checkpoint.json";
    std::filesystem::path tmp = target;
    tmp += ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            if (error_out) *error_out = "Failed to write task checkpoint file";
            return false;
        }
        std::string data = copy.to_json().dump(2) + "\n";
        ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!ofs) {
            if (error_out) *error_out = "Failed while flushing task checkpoint";
            return false;
        }
    }
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(target, ec);
        ec.clear();
        std::filesystem::rename(tmp, target, ec);
        if (ec) {
            if (error_out) *error_out = "Failed to move task checkpoint into place: " + ec.message();
            return false;
        }
    }
    return true;
}

std::optional<TaskCheckpoint> load_task_checkpoint(const std::filesystem::path& workspace_root) {
    if (workspace_root.empty()) return std::nullopt;
    std::filesystem::path target = workspace_root / ".dustcode" / "task_checkpoint.json";
    std::ifstream ifs(target, std::ios::binary);
    if (!ifs) return std::nullopt;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    auto parsed = Json::parse(ss.str());
    if (!parsed) return std::nullopt;
    return TaskCheckpoint::from_json(*parsed);
}

}  // namespace dustcode
