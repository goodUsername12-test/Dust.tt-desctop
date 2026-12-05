#include "dustcode/github_cloud_compile.hpp"
#include "dustcode/os_sandbox.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

namespace dustcode {
namespace {

std::string trim_s(std::string_view sv) {
    size_t b = 0;
    while (b < sv.size() && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) ++b;
    size_t e = sv.size();
    while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) --e;
    return std::string(sv.substr(b, e - b));
}

std::string to_lower_s(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string norm_slashes(std::string s) {
    for (char& ch : s) {
        if (ch == '\\') ch = '/';
    }
    return s;
}

bool should_skip_upload_dir(const std::string& name, bool inside_dot_github) {
    std::string low = to_lower_s(name);
    if (low == ".github" && !inside_dot_github) return false;
    static const std::set<std::string> kSkip = {
        ".git", ".hg", ".svn", ".vs", ".vscode", ".idea", ".dustcode",
        "node_modules", "build", "dist", "out", "bin", "obj", "target",
        ".gradle", ".venv", "venv", "__pycache__", ".mypy_cache", ".pytest_cache"
    };
    return kSkip.count(low) > 0;
}

bool should_skip_upload_file(const std::string& fname) {
    std::string low = to_lower_s(fname);
    if (low == ".env" || low.rfind(".env.", 0) == 0) return true;
    if (low.ends_with(".pem") || low.ends_with(".key") || low.ends_with(".pfx") || low.ends_with(".p12")) return true;
    if (low.ends_with(".exe") || low.ends_with(".dll") || low.ends_with(".pdb") ||
        low.ends_with(".obj") || low.ends_with(".o") || low.ends_with(".a") ||
        low.ends_with(".so") || low.ends_with(".dylib") || low.ends_with(".zip") ||
        low.ends_with(".tar") || low.ends_with(".gz") || low.ends_with(".xz") ||
        low.ends_with(".apk") || low.ends_with(".jar")) {
        return true;
    }
    return false;
}

bool valid_owner_repo(const std::string& owner_repo) {
    size_t slash = owner_repo.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= owner_repo.size()) return false;
    if (owner_repo.find('/', slash + 1) != std::string::npos) return false;
    for (char c : owner_repo) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '/' || c == '-' || c == '_' || c == '.')) return false;
    }
    return true;
}

bool sleep_interruptible(int total_ms, std::atomic<bool>* cancel_flag) {
    int slept = 0;
    while (slept < total_ms) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return false;
        int step = std::min(200, total_ms - slept);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        slept += step;
    }
    return !(cancel_flag && cancel_flag->load(std::memory_order_relaxed));
}

std::string sanitize_filename(std::string s) {
    for (char& c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '-' || c == '_' || c == '.')) c = '_';
    }
    if (s.empty()) s = "artifact";
    return s;
}

std::string get_env_nonempty(const char* name) {
#ifdef _WIN32
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, name) == 0 && val) {
        std::string res(val);
        free(val);
        return res;
    }
    return "";
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
#endif
}

}  // namespace

// ============================================================
// JSON Serializers
// ============================================================

Json CloudArtifactInfo::to_json() const {
    Json j = Json::object();
    j.set("id", id);
    j.set("name", name);
    j.set("sizeBytes", size_bytes);
    j.set("downloadUrl", download_url);
    if (!local_saved_path.empty()) j.set("localSavedPath", local_saved_path);
    return j;
}

Json CloudJobInfo::to_json() const {
    Json j = Json::object();
    j.set("id", id);
    j.set("name", name);
    j.set("status", status);
    j.set("conclusion", conclusion);
    j.set("htmlUrl", html_url);
    Json fs = Json::array();
    for (const auto& s : failed_steps) fs.push_back(s);
    j.set("failedSteps", std::move(fs));
    return j;
}

Json CloudCompileResult::to_json() const {
    Json j = Json::object();
    j.set("ok", ok);
    j.set("cancelled", cancelled);
    j.set("action", action);
    j.set("repo", repo);
    j.set("branch", branch);
    j.set("workflow", workflow);
    j.set("commitSha", commit_sha);
    j.set("runId", run_id);
    j.set("runStatus", run_status);
    j.set("runConclusion", run_conclusion);
    j.set("runUrl", run_url);
    j.set("filesUploaded", files_uploaded);
    if (!workflow_yaml_generated.empty()) j.set("workflowYaml", workflow_yaml_generated);
    Json ja = Json::array();
    for (const auto& job : jobs) ja.push_back(job.to_json());
    j.set("jobs", std::move(ja));
    Json aa = Json::array();
    for (const auto& art : artifacts) aa.push_back(art.to_json());
    j.set("artifacts", std::move(aa));
    j.set("diagnostics", diagnostics.to_json());
    if (!raw_log_excerpt.empty()) j.set("rawLogExcerpt", raw_log_excerpt);
    j.set("summary", summary);
    if (!error.empty()) j.set("error", error);
    return j;
}

std::string CloudCompileResult::format_for_agent() const {
    std::ostringstream oss;
    oss << "[GitHub Cloud Compile: " << action << "]\n";
    if (!repo.empty()) oss << "Repo: " << repo << "\n";
    if (!branch.empty()) oss << "Branch: " << branch << "\n";
    if (!workflow.empty()) oss << "Workflow: " << workflow << "\n";
    if (!commit_sha.empty()) oss << "Commit: " << commit_sha << "\n";
    if (files_uploaded > 0) oss << "Files synced: " << files_uploaded << "\n";
    if (run_id > 0) {
        oss << "Actions Run #" << run_id << ": status=" << run_status
            << ", conclusion=" << (run_conclusion.empty() ? "pending" : run_conclusion) << "\n";
        if (!run_url.empty()) oss << "Run URL: " << run_url << "\n";
    }
    if (!jobs.empty()) {
        oss << "Jobs:\n";
        for (const auto& jb : jobs) {
            oss << "  - " << jb.name << ": " << jb.status
                << (jb.conclusion.empty() ? "" : (" (" + jb.conclusion + ")")) << "\n";
            for (const auto& fs : jb.failed_steps) {
                oss << "      failed step: " << fs << "\n";
            }
        }
    }
    if (!artifacts.empty()) {
        oss << "Artifacts (" << artifacts.size() << "):\n";
        for (const auto& art : artifacts) {
            oss << "  - [" << art.id << "] " << art.name << " (" << art.size_bytes << " bytes)";
            if (!art.local_saved_path.empty()) oss << " -> saved to " << art.local_saved_path;
            oss << "\n";
        }
    }
    if (diagnostics.error_count > 0 || diagnostics.test_failure_count > 0) {
        oss << "\nParsed Cloud Compiler Diagnostics:\n" << diagnostics.format_for_agent(20);
    }
    if (!summary.empty()) oss << "Summary: " << summary << "\n";
    if (!error.empty()) oss << "Error: " << error << "\n";
    return oss.str();
}

// ============================================================
// Base64 & Workflow Generator
// ============================================================

std::string GitHubCloudCompiler::base64_encode(std::string_view bytes) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < bytes.size()) {
        uint32_t v = (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
                     (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8) |
                     static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 2]));
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back(kTable[v & 0x3F]);
        i += 3;
    }
    size_t rem = bytes.size() - i;
    if (rem == 1) {
        uint32_t v = static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16;
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        uint32_t v = (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
                     (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string GitHubCloudCompiler::generate_workflow_yaml(const RepoProfile& profile,
                                                        const std::string& runner_os,
                                                        const std::string& custom_build_cmd,
                                                        const std::string& custom_test_cmd,
                                                        const std::string& custom_artifact_path) {
    std::string runner = runner_os.empty() ? "windows-latest" : runner_os;
    bool is_win = (to_lower_s(runner).find("windows") != std::string::npos);
    std::string bs = profile.primary_build_system;

    std::ostringstream y;
    y << "name: DustCode Cloud Compile\n\n"
      << "on:\n"
      << "  push:\n"
      << "    branches: [ dustcode-cloud-build ]\n"
      << "  workflow_dispatch:\n\n"
      << "jobs:\n"
      << "  compile:\n"
      << "    runs-on: " << runner << "\n"
      << "    steps:\n"
      << "      - name: Checkout source\n"
      << "        uses: actions/checkout@v4\n\n";

    std::string art_path = custom_artifact_path;

    if (!custom_build_cmd.empty()) {
        y << "      - name: Build\n"
          << "        run: " << custom_build_cmd << "\n\n";
        if (!custom_test_cmd.empty()) {
            y << "      - name: Test\n"
              << "        run: " << custom_test_cmd << "\n\n";
        }
        if (art_path.empty()) art_path = "build/\ndist/";
    } else if (bs == "cmake") {
        if (is_win) {
            y << "      - name: Setup MSVC x64\n"
              << "        uses: ilammy/msvc-dev-cmd@v1\n"
              << "        with:\n"
              << "          arch: x64\n\n"
              << "      - name: Configure CMake\n"
              << "        run: cmake -S . -B build -A x64\n\n"
              << "      - name: Build Release\n"
              << "        run: cmake --build build --config Release --parallel\n\n"
              << "      - name: Run Tests\n"
              << "        run: ctest --test-dir build -C Release --output-on-failure\n\n";
        } else {
            y << "      - name: Configure CMake\n"
              << "        run: cmake -S . -B build -DCMAKE_BUILD_TYPE=Release\n\n"
              << "      - name: Build Release\n"
              << "        run: cmake --build build --parallel\n\n"
              << "      - name: Run Tests\n"
              << "        run: ctest --test-dir build --output-on-failure\n\n";
        }
        if (art_path.empty()) art_path = "build/";
    } else if (bs == "makefile") {
        y << "      - name: Build\n"
          << "        run: make -j4\n\n"
          << "      - name: Test\n"
          << "        run: make test\n\n";
        if (art_path.empty()) art_path = "build/";
    } else if (bs == "dotnet") {
        y << "      - name: Setup .NET 8\n"
          << "        uses: actions/setup-dotnet@v4\n"
          << "        with:\n"
          << "          dotnet-version: '8.0.x'\n\n"
          << "      - name: Restore & Build\n"
          << "        run: dotnet build --configuration Release --nologo\n\n"
          << "      - name: Test\n"
          << "        run: dotnet test --configuration Release --no-build --nologo\n\n";
        if (art_path.empty()) art_path = "**/bin/Release/**";
    } else if (bs == "cargo") {
        y << "      - name: Build Release\n"
          << "        run: cargo build --release\n\n"
          << "      - name: Run Tests\n"
          << "        run: cargo test\n\n";
        if (art_path.empty()) art_path = "target/release/";
    } else if (bs == "go") {
        y << "      - name: Setup Go\n"
          << "        uses: actions/setup-go@v5\n"
          << "        with:\n"
          << "          go-version: stable\n\n"
          << "      - name: Build & Test\n"
          << "        run: |\n"
          << "          go build ./...\n"
          << "          go test ./...\n\n";
        if (art_path.empty()) art_path = "dist/";
    } else if (bs == "node") {
        y << "      - name: Setup Node\n"
          << "        uses: actions/setup-node@v4\n"
          << "        with:\n"
          << "          node-version: '20'\n\n"
          << "      - name: Install, Build & Test\n"
          << "        run: |\n"
          << "          npm ci || npm install\n"
          << "          npm run build --if-present\n"
          << "          npm test --if-present\n\n";
        if (art_path.empty()) art_path = "dist/";
    } else if (bs == "gradle") {
        y << "      - name: Setup Java 17\n"
          << "        uses: actions/setup-java@v4\n"
          << "        with:\n"
          << "          distribution: temurin\n"
          << "          java-version: '17'\n\n"
          << "      - name: Build & Test\n"
          << "        run: ./gradlew build\n\n";
        if (art_path.empty()) art_path = "**/build/outputs/**";
    } else {
        y << "      - name: Check & Test\n"
          << "        run: python -m compileall . && (python -m pytest || true)\n\n";
        if (art_path.empty()) art_path = "dist/";
    }

    y << "      - name: Upload Build Artifacts\n"
      << "        if: always()\n"
      << "        uses: actions/upload-artifact@v4\n"
      << "        with:\n"
      << "          name: dustcode-build-output\n"
      << "          path: |\n";
    std::istringstream aiss(art_path);
    std::string aline;
    while (std::getline(aiss, aline)) {
        std::string at = trim_s(aline);
        if (!at.empty()) y << "            " << at << "\n";
    }
    y << "          if-no-files-found: ignore\n";
    return y.str();
}

// ============================================================
// GitHub Cloud Compiler Execution
// ============================================================

GitHubCloudCompiler::GitHubCloudCompiler(const AppConfig& cfg, std::filesystem::path workspace_root)
    : cfg_(cfg), workspace_root_(std::move(workspace_root)) {}

std::string GitHubCloudCompiler::resolve_token() const {
    if (!cfg_.github_token.empty()) return cfg_.github_token;
    if (auto v = get_env_nonempty("DUSTCODE_GITHUB_TOKEN"); !v.empty()) return v;
    if (auto v = get_env_nonempty("GH_TOKEN"); !v.empty()) return v;
    if (auto v = get_env_nonempty("GITHUB_TOKEN"); !v.empty()) return v;

    // Optional fallback: if `gh` CLI is installed locally and signed in, read `gh auth token`
    if (!find_executable_on_path("gh").empty()) {
        SandboxCommandSpec sp;
        sp.command = "gh auth token";
        sp.cwd = workspace_root_;
        sp.workspace_root = workspace_root_;
        sp.policy = SandboxPolicy::FullAccess;
        sp.timeout_sec = 10;
        sp.preserve_github_env = true;
        SandboxExecResult sr = run_sandboxed_command(sp, nullptr, 4096);
        if (sr.ok && sr.exit_code == 0) {
            std::string tok = trim_s(sr.output);
            if (!tok.empty() && tok.find('\n') == std::string::npos) return tok;
        }
    }
    return "";
}

std::string GitHubCloudCompiler::resolve_repo(const CloudCompileRequest& req, const RepoProfile& prof) const {
    if (!req.repo.empty()) return trim_s(req.repo);
    if (!cfg_.github_compile_repo.empty()) return trim_s(cfg_.github_compile_repo);
    return prof.git_remote_owner_repo;
}

HttpResponse GitHubCloudCompiler::gh_request(const std::string& method,
                                             const std::string& path_or_url,
                                             const std::string& token,
                                             const std::string& body,
                                             std::atomic<bool>* cancel_flag,
                                             bool accept_raw) const {
    HttpRequest r;
    r.method = method;
    if (path_or_url.rfind("http://", 0) == 0 || path_or_url.rfind("https://", 0) == 0) {
        r.url = path_or_url;
    } else {
        r.url = cfg_.effective_github_api_base_url() + path_or_url;
    }
    r.headers["User-Agent"] = "DustCode-Desktop/3.1.0";
    r.headers["Accept"] = accept_raw ? "*/*" : "application/vnd.github+json";
    r.headers["X-GitHub-Api-Version"] = "2022-11-28";
    if (!token.empty()) {
        r.headers["Authorization"] = "Bearer " + token;
    }
    if (!body.empty()) {
        r.headers["Content-Type"] = "application/json";
        r.body = body;
    }
    r.connect_timeout_ms = 20000;
    r.read_timeout_ms = 120000;
    r.cancel_flag = cancel_flag;
    return http_.request(r);
}

HttpResponse GitHubCloudCompiler::gh_get_follow_redirect(const std::string& path_or_url,
                                                         const std::string& token,
                                                         std::atomic<bool>* cancel_flag) const {
    HttpResponse resp = gh_request("GET", path_or_url, token, "", cancel_flag, true);
    int redirects = 0;
    while ((resp.status_code == 301 || resp.status_code == 302 || resp.status_code == 303 ||
            resp.status_code == 307 || resp.status_code == 308) &&
           redirects < 4) {
        auto it = resp.headers.find("location");
        if (it == resp.headers.end() || it->second.empty()) break;
        std::string next_url = trim_s(it->second);
        // Strip Authorization when redirecting to a different host (e.g. GitHub -> Azure Blob Storage)
        auto base_parsed = parse_url(cfg_.effective_github_api_base_url());
        auto next_parsed = parse_url(next_url);
        bool same_host = base_parsed && next_parsed &&
                         to_lower_s(base_parsed->host) == to_lower_s(next_parsed->host);
        resp = gh_request("GET", next_url, same_host ? token : "", "", cancel_flag, true);
        ++redirects;
    }
    return resp;
}

void GitHubCloudCompiler::fetch_run_jobs_logs_and_artifacts(const std::string& owner_repo,
                                                            int64_t run_id,
                                                            const std::string& token,
                                                            bool download_artifacts,
                                                            const std::string& artifact_name_filter,
                                                            const std::string& output_dir,
                                                            std::atomic<bool>* cancel_flag,
                                                            const ProgressCallback& progress_cb,
                                                            CloudCompileResult& out) const {
    // 1. Fetch jobs
    HttpResponse jr = gh_request("GET", "/repos/" + owner_repo + "/actions/runs/" + std::to_string(run_id) + "/jobs",
                                 token, "", cancel_flag);
    std::string combined_logs;
    if (jr.ok()) {
        if (auto jp = Json::parse(jr.body); jp && jp->get("jobs").is_array()) {
            for (const auto& jo : jp->get("jobs").as_array()) {
                CloudJobInfo jb;
                jb.id = jo.get("id").as_int(0);
                jb.name = jo.get("name").as_string_or("");
                jb.status = jo.get("status").as_string_or("");
                jb.conclusion = jo.get("conclusion").as_string_or("");
                jb.html_url = jo.get("html_url").as_string_or("");
                if (jo.get("steps").is_array()) {
                    for (const auto& st : jo.get("steps").as_array()) {
                        if (st.get("conclusion").as_string_or("") == "failure") {
                            jb.failed_steps.push_back(st.get("name").as_string_or(""));
                        }
                    }
                }
                bool failed_job = (jb.conclusion == "failure" || jb.conclusion == "timed_out" || jb.conclusion == "cancelled");
                if (failed_job && jb.id > 0) {
                    if (progress_cb) progress_cb("Downloading failed GitHub job log (" + jb.name + ")...");
                    HttpResponse lr = gh_get_follow_redirect(
                        "/repos/" + owner_repo + "/actions/jobs/" + std::to_string(jb.id) + "/logs",
                        token, cancel_flag);
                    if (lr.ok() && !lr.body.empty()) {
                        combined_logs += "\n=== Job: " + jb.name + " ===\n" + lr.body;
                    }
                }
                out.jobs.push_back(std::move(jb));
            }
        }
    }

    if (!combined_logs.empty()) {
        out.diagnostics = parse_build_and_test_diagnostics(combined_logs, 1, workspace_root_);
        out.raw_log_excerpt = compact_tool_output(combined_logs, &out.diagnostics, 8000);
    }

    // 2. Fetch artifacts
    HttpResponse ar = gh_request("GET", "/repos/" + owner_repo + "/actions/runs/" + std::to_string(run_id) + "/artifacts",
                                 token, "", cancel_flag);
    if (ar.ok()) {
        if (auto ap = Json::parse(ar.body); ap && ap->get("artifacts").is_array()) {
            for (const auto& ao : ap->get("artifacts").as_array()) {
                if (ao.get("expired").as_bool(false)) continue;
                CloudArtifactInfo ai;
                ai.id = ao.get("id").as_int(0);
                ai.name = ao.get("name").as_string_or("");
                ai.size_bytes = ao.get("size_in_bytes").as_int(0);
                ai.download_url = ao.get("archive_download_url").as_string_or("");
                out.artifacts.push_back(std::move(ai));
            }
        }
    }

    // 3. Optionally download matching artifacts into workspace
    if (download_artifacts && !out.artifacts.empty()) {
        std::filesystem::path save_dir = workspace_root_ / (output_dir.empty() ? "dist/github-artifacts" : output_dir);
        std::error_code ec;
        std::filesystem::create_directories(save_dir, ec);
        for (auto& art : out.artifacts) {
            if (!artifact_name_filter.empty() &&
                to_lower_s(art.name).find(to_lower_s(artifact_name_filter)) == std::string::npos) {
                continue;
            }
            if (art.id <= 0) continue;
            if (progress_cb) progress_cb("Downloading GitHub artifact '" + art.name + "'...");
            HttpResponse dr = gh_get_follow_redirect(
                "/repos/" + owner_repo + "/actions/artifacts/" + std::to_string(art.id) + "/zip",
                token, cancel_flag);
            if (dr.ok() && !dr.body.empty()) {
                std::filesystem::path dest = save_dir / (sanitize_filename(art.name) + ".zip");
                std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
                if (ofs) {
                    ofs.write(dr.body.data(), static_cast<std::streamsize>(dr.body.size()));
                    if (ofs) {
                        art.local_saved_path = dest.string();
                    }
                }
            }
        }
    }
}

CloudCompileResult GitHubCloudCompiler::execute(const CloudCompileRequest& req,
                                                std::atomic<bool>* cancel_flag,
                                                const ProgressCallback& progress_cb) const {
    CloudCompileResult res;
    res.action = req.action.empty() ? "sync_and_compile" : to_lower_s(req.action);

    RepoProfile prof = analyze_repository(workspace_root_, 2000, 40);
    std::string owner_repo = resolve_repo(req, prof);
    std::string branch = !req.branch.empty() ? trim_s(req.branch)
                         : (!cfg_.github_compile_branch.empty() ? cfg_.github_compile_branch : "dustcode-cloud-build");
    std::string workflow = !req.workflow.empty() ? trim_s(req.workflow) : cfg_.github_compile_workflow;
    if (workflow.empty() && !prof.github_workflows.empty()) {
        // Prefer build/compile workflow over update/apply helper workflows
        for (const auto& wf : prof.github_workflows) {
            std::string l = to_lower_s(wf);
            if (l.find("build") != std::string::npos || l.find("compile") != std::string::npos || l.find("ci") != std::string::npos) {
                workflow = wf;
                break;
            }
        }
        if (workflow.empty()) workflow = prof.github_workflows.front();
    }

    res.repo = owner_repo;
    res.branch = branch;
    res.workflow = workflow;

    std::string token = resolve_token();

    // Action 1: detect
    if (res.action == "detect") {
        res.ok = true;
        std::ostringstream ss;
        ss << "Primary build system: " << prof.primary_build_system
           << " | Local compiler ready: " << (prof.required_compiler_available ? "yes" : "no");
        if (!prof.missing_compiler_name.empty()) ss << " (missing " << prof.missing_compiler_name << ")";
        ss << " | GitHub repo: " << (owner_repo.empty() ? "(not configured)" : owner_repo)
           << " | Branch: " << branch
           << " | Workflow: " << (workflow.empty() ? "dustcode-cloud-build.yml (auto-generate)" : workflow)
           << " | GitHub token configured: " << (token.empty() ? "NO (set GitHub Token in Settings -> GitHub Cloud Compile or GH_TOKEN)" : "YES");
        res.summary = ss.str();
        return res;
    }

    // Action 2: generate_workflow (writes .github/workflows/dustcode-cloud-build.yml locally!)
    if (res.action == "generate_workflow") {
        std::string wf_name = workflow.empty() ? "dustcode-cloud-build.yml" : workflow;
        std::string yaml = generate_workflow_yaml(prof, req.runner_os, req.build_command, req.test_command, req.artifact_path);
        std::filesystem::path wf_dir = workspace_root_ / ".github" / "workflows";
        std::error_code ec;
        std::filesystem::create_directories(wf_dir, ec);
        if (ec) {
            res.error = "Failed to create .github/workflows directory: " + ec.message();
            return res;
        }
        std::filesystem::path wf_path = wf_dir / wf_name;
        std::ofstream ofs(wf_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            res.error = "Failed to write workflow file: " + wf_path.string();
            return res;
        }
        ofs.write(yaml.data(), static_cast<std::streamsize>(yaml.size()));
        res.ok = static_cast<bool>(ofs);
        res.workflow = wf_name;
        res.workflow_yaml_generated = yaml;
        res.summary = "Generated GitHub Actions workflow at .github/workflows/" + wf_name +
                      " (runner: " + (req.runner_os.empty() ? "windows-latest" : req.runner_os) +
                      ", build system: " + prof.primary_build_system + ").";
        return res;
    }

    // All remaining actions call GitHub REST API
    if (owner_repo.empty() || !valid_owner_repo(owner_repo)) {
        res.error = "GitHub repository 'owner/repo' is required. Configure Default Repo in Settings -> GitHub Cloud Compile or open a cloned GitHub repository.";
        return res;
    }
    if (token.empty()) {
        res.error = "GitHub authentication token is missing. Add a GitHub Personal Access Token (repo + workflow scopes) in Settings -> GitHub Cloud Compile, or set GH_TOKEN / sign in with `gh auth login`.";
        return res;
    }

    // Action 3: download_artifact directly by artifact_id or latest run
    if (res.action == "download_artifact") {
        if (req.artifact_id > 0) {
            std::filesystem::path save_dir = workspace_root_ / (req.output_dir.empty() ? "dist/github-artifacts" : req.output_dir);
            std::error_code ec;
            std::filesystem::create_directories(save_dir, ec);
            if (progress_cb) progress_cb("Downloading GitHub artifact #" + std::to_string(req.artifact_id) + "...");
            HttpResponse dr = gh_get_follow_redirect(
                "/repos/" + owner_repo + "/actions/artifacts/" + std::to_string(req.artifact_id) + "/zip",
                token, cancel_flag);
            if (!dr.ok()) {
                res.error = "Artifact download failed (HTTP " + std::to_string(dr.status_code) + "): " +
                            (dr.error.empty() ? dr.body.substr(0, 300) : dr.error);
                return res;
            }
            std::string fname = sanitize_filename(req.artifact_name.empty() ? ("artifact-" + std::to_string(req.artifact_id)) : req.artifact_name) + ".zip";
            std::filesystem::path dest = save_dir / fname;
            std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                res.error = "Failed to open destination file: " + dest.string();
                return res;
            }
            ofs.write(dr.body.data(), static_cast<std::streamsize>(dr.body.size()));
            CloudArtifactInfo ai;
            ai.id = req.artifact_id;
            ai.name = fname;
            ai.size_bytes = static_cast<int64_t>(dr.body.size());
            ai.local_saved_path = dest.string();
            res.artifacts.push_back(std::move(ai));
            res.ok = true;
            res.summary = "Downloaded artifact to " + dest.string() + " (" + std::to_string(dr.body.size()) + " bytes).";
            return res;
        }
        // Otherwise fall through to status with download_artifacts=true
    }

    // Action 4: status (or download_artifact for latest run)
    if (res.action == "status" || res.action == "download_artifact") {
        int64_t target_run = req.run_id;
        if (target_run <= 0) {
            std::string q = "/repos/" + owner_repo + "/actions/runs?per_page=5";
            if (!branch.empty()) q += "&branch=" + url_encode(branch);
            HttpResponse rr = gh_request("GET", q, token, "", cancel_flag);
            if (!rr.ok()) {
                res.error = "Failed to query GitHub Actions runs (HTTP " + std::to_string(rr.status_code) + "): " +
                            (rr.error.empty() ? rr.body.substr(0, 300) : rr.error);
                return res;
            }
            auto rp = Json::parse(rr.body);
            if (!rp || !rp->get("workflow_runs").is_array() || rp->get("workflow_runs").as_array().empty()) {
                res.error = "No GitHub Actions workflow runs found for " + owner_repo + " (branch: " + branch + ").";
                return res;
            }
            const Json& latest = rp->get("workflow_runs").as_array().front();
            target_run = latest.get("id").as_int(0);
            res.run_status = latest.get("status").as_string_or("");
            res.run_conclusion = latest.get("conclusion").as_string_or("");
            res.run_url = latest.get("html_url").as_string_or("");
            res.commit_sha = latest.get("head_sha").as_string_or("");
        } else {
            HttpResponse rr = gh_request("GET", "/repos/" + owner_repo + "/actions/runs/" + std::to_string(target_run),
                                         token, "", cancel_flag);
            if (!rr.ok()) {
                res.error = "Failed to query GitHub Actions run #" + std::to_string(target_run) +
                            " (HTTP " + std::to_string(rr.status_code) + ")";
                return res;
            }
            if (auto rp = Json::parse(rr.body)) {
                res.run_status = rp->get("status").as_string_or("");
                res.run_conclusion = rp->get("conclusion").as_string_or("");
                res.run_url = rp->get("html_url").as_string_or("");
                res.commit_sha = rp->get("head_sha").as_string_or("");
            }
        }
        res.run_id = target_run;
        bool dl = (res.action == "download_artifact") || req.download_artifacts;
        fetch_run_jobs_logs_and_artifacts(owner_repo, target_run, token, dl, req.artifact_name, req.output_dir,
                                          cancel_flag, progress_cb, res);
        res.ok = (res.run_conclusion == "success" || res.run_status != "completed");
        res.summary = "Run #" + std::to_string(target_run) + " status=" + res.run_status +
                      (res.run_conclusion.empty() ? "" : (" conclusion=" + res.run_conclusion)) +
                      " (" + std::to_string(res.artifacts.size()) + " artifact(s)).";
        return res;
    }

    // Action 5: sync_and_compile (uploads local files via pure REST API -> commit -> branch -> Actions run!)
    if (res.action == "sync_and_compile") {
        if (progress_cb) progress_cb("Inspecting GitHub repository " + owner_repo + "...");
        HttpResponse repo_r = gh_request("GET", "/repos/" + owner_repo, token, "", cancel_flag);
        if (!repo_r.ok()) {
            res.error = "GitHub repository access failed (HTTP " + std::to_string(repo_r.status_code) + "): " +
                        (repo_r.error.empty() ? repo_r.body.substr(0, 300) : repo_r.error);
            return res;
        }
        std::string default_branch = "main";
        if (auto rp = Json::parse(repo_r.body)) {
            default_branch = rp->get("default_branch").as_string_or("main");
        }

        // Resolve parent commit SHA on target branch (or create from default branch)
        bool branch_exists = false;
        std::string parent_sha;
        HttpResponse ref_r = gh_request("GET", "/repos/" + owner_repo + "/git/ref/heads/" + url_encode(branch),
                                        token, "", cancel_flag);
        if (ref_r.ok()) {
            if (auto rjp = Json::parse(ref_r.body)) {
                parent_sha = rjp->get("object").get("sha").as_string_or("");
                branch_exists = !parent_sha.empty();
            }
        }
        if (parent_sha.empty()) {
            HttpResponse def_r = gh_request("GET", "/repos/" + owner_repo + "/git/ref/heads/" + url_encode(default_branch),
                                            token, "", cancel_flag);
            if (!def_r.ok()) {
                res.error = "Failed to resolve base branch '" + default_branch + "' (HTTP " + std::to_string(def_r.status_code) + "). Ensure the repository has at least one initial commit.";
                return res;
            }
            if (auto djp = Json::parse(def_r.body)) {
                parent_sha = djp->get("object").get("sha").as_string_or("");
            }
        }
        if (parent_sha.empty()) {
            res.error = "Could not determine parent commit SHA on GitHub.";
            return res;
        }

        std::string base_tree_sha;
        HttpResponse pc_r = gh_request("GET", "/repos/" + owner_repo + "/git/commits/" + parent_sha,
                                       token, "", cancel_flag);
        if (pc_r.ok()) {
            if (auto pcp = Json::parse(pc_r.body)) {
                base_tree_sha = pcp->get("tree").get("sha").as_string_or("");
            }
        }

        // Collect workspace source files safely
        struct UploadFile {
            std::string rel_path;
            std::string content;
        };
        std::vector<UploadFile> files;
        bool has_any_workflow = !prof.github_workflows.empty();

        std::error_code ec;
        if (std::filesystem::exists(workspace_root_, ec) && std::filesystem::is_directory(workspace_root_, ec)) {
            std::filesystem::recursive_directory_iterator it(
                workspace_root_, std::filesystem::directory_options::skip_permission_denied, ec);
            std::filesystem::recursive_directory_iterator end;
            for (; !ec && it != end && files.size() < 500; it.increment(ec)) {
                if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                    res.cancelled = true;
                    res.error = "Cancelled by user";
                    return res;
                }
                std::error_code e2;
                std::string fname = it->path().filename().string();
                auto rel_p = std::filesystem::relative(it->path(), workspace_root_, e2);
                if (e2) continue;
                std::string rel = norm_slashes(rel_p.string());
                bool in_github = (rel == ".github" || rel.rfind(".github/", 0) == 0);
                if (it->is_directory(e2)) {
                    if (should_skip_upload_dir(fname, in_github)) it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file(e2)) continue;
                if (should_skip_upload_file(fname)) continue;
                uintmax_t sz = it->file_size(e2);
                if (e2 || sz > 5u * 1024u * 1024u) continue;
                std::ifstream ifs(it->path(), std::ios::binary);
                if (!ifs) continue;
                std::string data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                if (rel.rfind(".github/workflows/", 0) == 0) has_any_workflow = true;
                files.push_back({std::move(rel), std::move(data)});
            }
        }

        // Auto-ensure a cloud build workflow if requested and none exists
        if (req.ensure_workflow && !has_any_workflow) {
            std::string wf_name = workflow.empty() ? "dustcode-cloud-build.yml" : workflow;
            std::string yaml = generate_workflow_yaml(prof, req.runner_os, req.build_command, req.test_command, req.artifact_path);
            files.push_back({".github/workflows/" + wf_name, yaml});
            res.workflow = wf_name;
            res.workflow_yaml_generated = yaml;
            workflow = wf_name;
        }

        if (files.empty()) {
            res.error = "No eligible source files found in workspace to upload for GitHub compilation.";
            return res;
        }

        if (progress_cb) {
            progress_cb("Uploading " + std::to_string(files.size()) + " file(s) to GitHub (" + owner_repo + "@" + branch + ")...");
        }

        // Create Git blobs and build tree entries
        Json tree_entries = Json::array();
        for (size_t i = 0; i < files.size(); ++i) {
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                res.cancelled = true;
                res.error = "Cancelled by user";
                return res;
            }
            Json blob_req = Json::object();
            blob_req.set("content", base64_encode(files[i].content));
            blob_req.set("encoding", "base64");
            HttpResponse br = gh_request("POST", "/repos/" + owner_repo + "/git/blobs",
                                         token, blob_req.dump(), cancel_flag);
            if (!br.ok()) {
                res.error = "Failed uploading blob '" + files[i].rel_path + "' (HTTP " +
                            std::to_string(br.status_code) + "): " +
                            (br.error.empty() ? br.body.substr(0, 260) : br.error);
                return res;
            }
            auto bp = Json::parse(br.body);
            std::string blob_sha = bp ? bp->get("sha").as_string_or("") : "";
            if (blob_sha.empty()) {
                res.error = "GitHub blob response missing SHA for " + files[i].rel_path;
                return res;
            }
            Json te = Json::object();
            te.set("path", files[i].rel_path);
            te.set("mode", "100644");
            te.set("type", "blob");
            te.set("sha", blob_sha);
            tree_entries.push_back(std::move(te));
        }
        res.files_uploaded = static_cast<int>(files.size());

        Json tree_req = Json::object();
        if (!base_tree_sha.empty()) tree_req.set("base_tree", base_tree_sha);
        tree_req.set("tree", std::move(tree_entries));
        HttpResponse tr = gh_request("POST", "/repos/" + owner_repo + "/git/trees",
                                     token, tree_req.dump(), cancel_flag);
        if (!tr.ok()) {
            res.error = "Failed creating GitHub tree (HTTP " + std::to_string(tr.status_code) + "): " +
                        (tr.error.empty() ? tr.body.substr(0, 260) : tr.error);
            return res;
        }
        auto tp = Json::parse(tr.body);
        std::string new_tree_sha = tp ? tp->get("sha").as_string_or("") : "";
        if (new_tree_sha.empty()) {
            res.error = "GitHub tree response missing SHA";
            return res;
        }

        Json commit_req = Json::object();
        commit_req.set("message", req.commit_message.empty() ? "DustCode cloud compile sync" : req.commit_message);
        commit_req.set("tree", new_tree_sha);
        Json parents = Json::array();
        parents.push_back(parent_sha);
        commit_req.set("parents", std::move(parents));
        HttpResponse cr = gh_request("POST", "/repos/" + owner_repo + "/git/commits",
                                     token, commit_req.dump(), cancel_flag);
        if (!cr.ok()) {
            res.error = "Failed creating GitHub commit (HTTP " + std::to_string(cr.status_code) + "): " +
                        (cr.error.empty() ? cr.body.substr(0, 260) : cr.error);
            return res;
        }
        auto cp = Json::parse(cr.body);
        std::string new_commit_sha = cp ? cp->get("sha").as_string_or("") : "";
        if (new_commit_sha.empty()) {
            res.error = "GitHub commit response missing SHA";
            return res;
        }
        res.commit_sha = new_commit_sha;

        // Update or create branch ref
        if (branch_exists) {
            Json upd = Json::object();
            upd.set("sha", new_commit_sha);
            bool allow_force = (branch != default_branch && branch != "main" && branch != "master");
            upd.set("force", allow_force);
            HttpResponse ur = gh_request("PATCH", "/repos/" + owner_repo + "/git/refs/heads/" + url_encode(branch),
                                         token, upd.dump(), cancel_flag);
            if (!ur.ok()) {
                res.error = "Failed updating branch '" + branch + "' (HTTP " + std::to_string(ur.status_code) + "): " +
                            (ur.error.empty() ? ur.body.substr(0, 260) : ur.error);
                return res;
            }
        } else {
            Json cref = Json::object();
            cref.set("ref", "refs/heads/" + branch);
            cref.set("sha", new_commit_sha);
            HttpResponse ur = gh_request("POST", "/repos/" + owner_repo + "/git/refs",
                                         token, cref.dump(), cancel_flag);
            if (!ur.ok()) {
                res.error = "Failed creating build branch '" + branch + "' (HTTP " + std::to_string(ur.status_code) + "): " +
                            (ur.error.empty() ? ur.body.substr(0, 260) : ur.error);
                return res;
            }
        }

        // Dispatch workflow explicitly if we know its filename (gracefully ignore 422 if push-only)
        if (!workflow.empty()) {
            if (progress_cb) progress_cb("Triggering GitHub Actions workflow '" + workflow + "' on branch '" + branch + "'...");
            Json disp = Json::object();
            disp.set("ref", branch);
            gh_request("POST", "/repos/" + owner_repo + "/actions/workflows/" + url_encode(workflow) + "/dispatches",
                       token, disp.dump(), cancel_flag);
        }
    } else if (res.action == "dispatch") {
        if (workflow.empty()) {
            res.error = "Workflow filename is required for dispatch (e.g. build-windows.yml or dustcode-cloud-build.yml).";
            return res;
        }
        if (progress_cb) progress_cb("Dispatching GitHub Actions workflow '" + workflow + "' on branch '" + branch + "'...");
        Json disp = Json::object();
        disp.set("ref", branch);
        HttpResponse dr = gh_request("POST", "/repos/" + owner_repo + "/actions/workflows/" + url_encode(workflow) + "/dispatches",
                                     token, disp.dump(), cancel_flag);
        if (!dr.ok()) {
            res.error = "Workflow dispatch failed (HTTP " + std::to_string(dr.status_code) + "): " +
                        (dr.error.empty() ? dr.body.substr(0, 260) : dr.error);
            return res;
        }
    } else {
        res.error = "Unsupported github_cloud_compile action: " + res.action;
        return res;
    }

    if (!req.wait_for_completion) {
        res.ok = true;
        res.summary = "Synced and triggered GitHub Actions compilation on " + owner_repo + "@" + branch +
                      (res.commit_sha.empty() ? "" : (" (commit " + res.commit_sha.substr(0, 7) + ")")) + ".";
        return res;
    }

    // Poll until GitHub Actions run completes (respects cancel_flag; NO forced short timeout!)
    int poll_ms = std::clamp(req.poll_interval_ms, 50, 15000);
    int64_t matched_run_id = 0;
    int no_run_polls = 0;
    while (true) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            res.cancelled = true;
            res.error = "Cancelled by user while waiting for GitHub Actions run";
            return res;
        }

        std::string runs_url = "/repos/" + owner_repo + "/actions/runs?branch=" + url_encode(branch) + "&per_page=5";
        HttpResponse rr = gh_request("GET", runs_url, token, "", cancel_flag);
        if (rr.ok()) {
            if (auto rp = Json::parse(rr.body); rp && rp->get("workflow_runs").is_array()) {
                const auto& runs = rp->get("workflow_runs").as_array();
                for (const auto& run : runs) {
                    std::string sha = run.get("head_sha").as_string_or("");
                    int64_t rid = run.get("id").as_int(0);
                    if (rid <= 0) continue;
                    if (!res.commit_sha.empty() && sha != res.commit_sha && matched_run_id == 0) {
                        continue;
                    }
                    if (matched_run_id != 0 && rid != matched_run_id) continue;
                    matched_run_id = rid;
                    res.run_id = rid;
                    res.run_status = run.get("status").as_string_or("");
                    res.run_conclusion = run.get("conclusion").as_string_or("");
                    res.run_url = run.get("html_url").as_string_or("");
                    if (progress_cb) {
                        progress_cb("GitHub Actions Run #" + std::to_string(rid) + ": " + res.run_status +
                                    (res.run_conclusion.empty() ? "" : (" (" + res.run_conclusion + ")")));
                    }
                    break;
                }
            }
        }

        if (matched_run_id > 0 && res.run_status == "completed") {
            break;
        }
        if (matched_run_id == 0 && ++no_run_polls >= 18) {
            res.error = "GitHub Actions did not start a workflow run for branch '" + branch +
                        "'. Check that Actions are enabled on " + owner_repo + " and the workflow triggers on push or workflow_dispatch.";
            return res;
        }

        if (!sleep_interruptible(poll_ms, cancel_flag)) {
            res.cancelled = true;
            res.error = "Cancelled by user while waiting for GitHub Actions run";
            return res;
        }
    }

    fetch_run_jobs_logs_and_artifacts(owner_repo, matched_run_id, token, req.download_artifacts,
                                      req.artifact_name, req.output_dir, cancel_flag, progress_cb, res);

    res.ok = (res.run_conclusion == "success");
    if (res.ok) {
        res.summary = "GitHub Cloud Compile SUCCEEDED (Run #" + std::to_string(res.run_id) + ", " +
                      std::to_string(res.artifacts.size()) + " artifact(s)).";
    } else {
        res.summary = "GitHub Cloud Compile FAILED (Run #" + std::to_string(res.run_id) +
                      ", conclusion=" + res.run_conclusion + ", " +
                      std::to_string(res.diagnostics.error_count) + " parsed compiler error(s)).";
    }
    return res;
}

}  // namespace dustcode
