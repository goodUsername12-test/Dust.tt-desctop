#include "dustcode/cli.hpp"
#include "dustcode/dust_api.hpp"
#include "dustcode/local_tools.hpp"
#include "dustcode/tool_loop.hpp"

#include <cctype>
#include <algorithm>
#include <atomic>
#include <csignal>
#include <iostream>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace dustcode {
namespace {

constexpr const char* kVersion = "3.0.0";

std::atomic<bool> g_turn_cancel{false};
std::atomic<bool> g_in_turn{false};

void handle_sigint(int) {
    if (g_in_turn.load(std::memory_order_relaxed)) {
        g_turn_cancel.store(true, std::memory_order_relaxed);
    } else {
        std::exit(0);
    }
}

void init_console() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        if (GetConsoleMode(hOut, &mode)) {
            SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }
#else
    std::signal(SIGPIPE, SIG_IGN);
#endif
    std::signal(SIGINT, handle_sigint);
}

std::string trim(std::string_view s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return std::string(s.substr(b, e - b));
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string mask_secret(const std::string& s) {
    if (s.size() <= 8) return "********";
    return s.substr(0, 4) + "..." + s.substr(s.size() - 4);
}

void print_help() {
    std::cout
        << "\033[1mDustCode v" << kVersion << "\033[0m — Local Coding Agent for Dust.tt\n\n"
        << "Usage:\n"
        << "  dustcode [command] [options]\n\n"
        << "Commands:\n"
        << "  chat                  Start interactive coding session (default)\n"
        << "  login                 Configure & verify Dust workspace credentials\n"
        << "  logout                Remove saved local credentials\n"
        << "  status                Show workspace, auth mode, and configuration\n"
        << "  agents                List active agents in your Dust workspace\n"
        << "  version               Print version\n"
        << "  help                  Show this help\n\n"
        << "Options:\n"
        << "  -a, --agent <id|name> Select Dust agent by sId or name (default: dust)\n"
        << "  -m, --message <text>  Non-interactive single-turn mode\n"
        << "  -c, --conversation <id> Continue an existing Dust conversation\n"
        << "  -d, --dir <path>      Workspace root directory (default: current directory)\n"
        << "  --auto                Enable full-auto approval inside workspace\n"
        << "  --approval <mode>     Approval mode: suggest | auto-edit | full-auto | unrestricted-auto\n"
        << "  --unrestricted        Enable unrestricted-auto mode (zero approval prompts)\n"
        << "  --allow-outside       Allow file access outside the workspace directory\n"
        << "  --thoughts            Show agent chain-of-thought tokens\n"
        << "  --json                Output JSON in non-interactive (-m) mode\n\n"
        << "Login Options:\n"
        << "  --key <sk-...>        Dust Workspace API Key (Admin > Developers)\n"
        << "  --token <token>       Dust OAuth Personal Access Token (enables Native Client-Side MCP)\n"
        << "  --workspace <wId>     Dust Workspace ID\n"
        << "  --region <us|eu>      Dust region (us -> https://dust.tt, eu -> https://eu.dust.tt)\n"
        << "  --api-url <url>       Custom Dust API base URL\n";
}

void print_chat_help() {
    std::cout
        << "\n\033[1mSlash Commands:\033[0m\n"
        << "  /agents                  List available agents in your workspace\n"
        << "  /switch <name|sId>       Switch active Dust agent\n"
        << "  /new                     Start a fresh conversation\n"
        << "  /resume <cId>            Resume an existing conversation ID\n"
        << "  /mode <suggest|auto-edit|full-auto|unrestricted-auto>  Set local tool approval policy\n"
        << "  /auto                    Toggle full-auto approval on/off\n"
        << "  /sandbox <on|off>        Restrict/allow file access outside workspace\n"
        << "  /thoughts <on|off>       Show/hide chain-of-thought streaming\n"
        << "  /tools                   Show local tools and bridge mode\n"
        << "  /status                  Show current session status\n"
        << "  /help                    Show this help\n"
        << "  /exit                    Exit DustCode cleanly\n\n";
}

bool parse_args(int argc, char** argv, CliOptions& opts, std::string& err) {
    int i = 1;
    if (i < argc && argv[i][0] != '-') {
        opts.subcommand = argv[i++];
    } else {
        opts.subcommand = "chat";
    }

    auto need_val = [&](const char* flag) -> std::optional<std::string> {
        if (i + 1 >= argc) {
            err = std::string("Missing value for ") + flag;
            return std::nullopt;
        }
        return std::string(argv[++i]);
    };

    for (; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            opts.subcommand = "help";
            return true;
        } else if (arg == "-v" || arg == "--version") {
            opts.subcommand = "version";
            return true;
        } else if (arg == "-a" || arg == "--agent" || arg == "--sId" || arg == "-s") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.agent = *v;
        } else if (arg == "-m" || arg == "--message") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.message = *v;
        } else if (arg == "-c" || arg == "--conversation" || arg == "--conversationId") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.conversation_id = *v;
        } else if (arg == "-d" || arg == "--dir") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.workdir = std::filesystem::path(*v);
        } else if (arg == "--auto") {
            opts.approval_override = ApprovalMode::FullAuto;
        } else if (arg == "--unrestricted") {
            opts.approval_override = ApprovalMode::UnrestrictedAuto;
        } else if (arg == "--approval") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            auto am = approval_mode_from_string(*v);
            if (!am) {
                err = "Invalid approval mode: " + *v + " (expected suggest, auto-edit, or full-auto)";
                return false;
            }
            opts.approval_override = *am;
        } else if (arg == "--allow-outside") {
            opts.allow_outside_override = true;
        } else if (arg == "--thoughts") {
            opts.show_thoughts = true;
        } else if (arg == "--json") {
            opts.json_output = true;
        } else if (arg == "--key") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.api_key = *v;
        } else if (arg == "--token") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.oauth_token = *v;
        } else if (arg == "--workspace" || arg == "--workspaceId") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.workspace_id = *v;
        } else if (arg == "--region") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.region = *v;
        } else if (arg == "--api-url") {
            auto v = need_val(arg.c_str());
            if (!v) return false;
            opts.custom_api_url = *v;
        } else {
            err = "Unknown option: " + arg;
            return false;
        }
    }
    return true;
}

std::optional<AgentInfo> resolve_agent(const std::vector<AgentInfo>& agents, const std::string& query) {
    std::string lq = to_lower(query);
    for (const auto& a : agents) {
        if (a.sid == query || to_lower(a.sid) == lq) return a;
    }
    for (const auto& a : agents) {
        if (to_lower(a.name) == lq) return a;
    }
    for (const auto& a : agents) {
        if (to_lower(a.name).find(lq) != std::string::npos) return a;
    }
    return std::nullopt;
}

int cmd_login(const CliOptions& opts) {
    AppConfig cfg = load_config();
    apply_env_overrides(cfg);

    if (!opts.workspace_id.empty()) cfg.workspace_id = opts.workspace_id;
    if (!opts.region.empty()) cfg.region = opts.region;
    if (!opts.custom_api_url.empty()) cfg.custom_api_url = opts.custom_api_url;
    if (!opts.oauth_token.empty()) {
        cfg.access_token = opts.oauth_token;
        cfg.auth_mode = AuthMode::OAuthToken;
    } else if (!opts.api_key.empty()) {
        cfg.access_token = opts.api_key;
        cfg.auth_mode = AuthMode::ApiKey;
    }

    if (opts.workspace_id.empty() && opts.api_key.empty() && opts.oauth_token.empty()) {
        std::cout << "\033[1mDustCode Login Setup\033[0m\n"
                  << "Find your Workspace ID and API Key in Dust: Admin > Developers > API Keys.\n"
                  << "(Or provide an OAuth personal access token to enable native Client-Side MCP.)\n\n";

        std::string line;
        std::cout << "Region [us/eu] (current: " << cfg.region << "): ";
        if (std::getline(std::cin, line) && !trim(line).empty()) {
            cfg.region = to_lower(trim(line));
        }

        std::cout << "Workspace ID (current: " << (cfg.workspace_id.empty() ? "none" : cfg.workspace_id) << "): ";
        if (std::getline(std::cin, line) && !trim(line).empty()) {
            cfg.workspace_id = trim(line);
        }

        std::cout << "Auth type [1 = API Key (sk-...), 2 = OAuth Access Token] (default 1): ";
        if (std::getline(std::cin, line) && trim(line) == "2") {
            cfg.auth_mode = AuthMode::OAuthToken;
        } else {
            cfg.auth_mode = AuthMode::ApiKey;
        }

        std::cout << (cfg.auth_mode == AuthMode::OAuthToken ? "OAuth Access Token: " : "Dust API Key: ");
        if (std::getline(std::cin, line) && !trim(line).empty()) {
            cfg.access_token = trim(line);
        }
    }

    if (!cfg.has_credentials()) {
        std::cerr << "\033[31mError:\033[0m Workspace ID and API key / token are required.\n";
        return 1;
    }

    std::cout << "Verifying credentials against " << cfg.api_base_url()
              << " (workspace: " << cfg.workspace_id << ")...\n";
    DustApiClient api(cfg);
    std::vector<AgentInfo> agents;
    DustApiResult res = api.list_agents(agents, "all");
    if (!res.ok) {
        std::cerr << "\033[31mAuthentication failed:\033[0m " << res.error << "\n";
        return 1;
    }

    std::string save_err;
    if (!save_config(cfg, default_config_path(), &save_err)) {
        std::cerr << "\033[31mFailed to save config:\033[0m " << save_err << "\n";
        return 1;
    }

    std::cout << "\033[32mAuthenticated successfully!\033[0m Found " << agents.size()
              << " agent(s) in workspace " << cfg.workspace_id << ".\n"
              << "Config saved to: " << default_config_path().string() << "\n";
    return 0;
}

int cmd_logout() {
    if (delete_config(default_config_path())) {
        std::cout << "Logged out. Removed " << default_config_path().string() << "\n";
    } else {
        std::cout << "No saved credentials found at " << default_config_path().string() << "\n";
    }
    return 0;
}

int cmd_status(const CliOptions& opts) {
    AppConfig cfg = load_config();
    apply_env_overrides(cfg);
    if (!opts.custom_api_url.empty()) cfg.custom_api_url = opts.custom_api_url;

    std::cout << "\033[1mDustCode Status\033[0m\n"
              << "  Config file:   " << default_config_path().string() << "\n"
              << "  API endpoint:  " << cfg.api_base_url() << "\n"
              << "  Workspace ID:  " << (cfg.workspace_id.empty() ? "(not set)" : cfg.workspace_id) << "\n"
              << "  Auth mode:     " << auth_mode_to_string(cfg.auth_mode) << "\n"
              << "  Token:         " << (cfg.access_token.empty() ? "(not set)" : mask_secret(cfg.access_token)) << "\n"
              << "  Default agent: " << cfg.default_agent_name << " (" << cfg.default_agent_id << ")\n"
              << "  Approval mode: " << approval_mode_to_string(cfg.approval_mode) << "\n"
              << "  Workspace dir: " << opts.workdir.string() << "\n";
    return 0;
}

int cmd_agents(const CliOptions& opts) {
    AppConfig cfg = load_config();
    apply_env_overrides(cfg);
    if (!opts.workspace_id.empty()) cfg.workspace_id = opts.workspace_id;
    if (!opts.custom_api_url.empty()) cfg.custom_api_url = opts.custom_api_url;
    if (!cfg.has_credentials()) {
        std::cerr << "Not logged in. Run `dustcode login` first.\n";
        return 1;
    }
    DustApiClient api(cfg);
    std::vector<AgentInfo> agents;
    DustApiResult res = api.list_agents(agents, "all");
    if (!res.ok) {
        std::cerr << "\033[31mError listing agents:\033[0m " << res.error << "\n";
        return 1;
    }
    std::cout << "\033[1mActive Agents (" << agents.size() << "):\033[0m\n";
    for (const auto& a : agents) {
        if (!a.status.empty() && a.status != "active") continue;
        std::cout << "  \033[36m@" << a.name << "\033[0m  (sId: " << a.sid << ")";
        if (!a.model_id.empty()) std::cout << "  [" << a.provider_id << "/" << a.model_id << "]";
        std::cout << "\n";
        if (!a.description.empty()) {
            std::string desc = a.description.size() > 100 ? a.description.substr(0, 97) + "..." : a.description;
            std::cout << "      " << desc << "\n";
        }
    }
    return 0;
}

int cmd_chat(const CliOptions& opts) {
    AppConfig cfg = load_config();
    apply_env_overrides(cfg);
    if (!opts.workspace_id.empty()) cfg.workspace_id = opts.workspace_id;
    if (!opts.region.empty()) cfg.region = opts.region;
    if (!opts.custom_api_url.empty()) cfg.custom_api_url = opts.custom_api_url;
    if (!opts.oauth_token.empty()) {
        cfg.access_token = opts.oauth_token;
        cfg.auth_mode = AuthMode::OAuthToken;
    } else if (!opts.api_key.empty()) {
        cfg.access_token = opts.api_key;
        cfg.auth_mode = AuthMode::ApiKey;
    }
    if (opts.approval_override.has_value()) cfg.approval_mode = *opts.approval_override;
    if (opts.allow_outside_override.has_value()) cfg.allow_outside_workspace = *opts.allow_outside_override;

    if (!cfg.has_credentials()) {
        std::cerr << "\033[33mNot authenticated.\033[0m Run `dustcode login` or set DUST_API_KEY and DUST_WORKSPACE_ID.\n";
        return 1;
    }

    DustApiClient api(cfg);
    LocalToolExecutor tools(opts.workdir, cfg.approval_mode, cfg.allow_outside_workspace, cfg.command_timeout_sec);
    std::mutex io_mutex;

    const bool non_interactive = !opts.message.empty();
    tools.set_approval_callback([&](const ToolApprovalRequest& req) -> ApprovalDecision {
        if (non_interactive) {
            return ApprovalDecision::Deny;
        }
        std::lock_guard<std::mutex> lock(io_mutex);
        std::cout << "\n\033[33m┌─ Permission Required: " << req.tool_name << " ─\033[0m\n"
                  << "│ " << req.summary << "\n";
        if (!req.preview_diff_or_cmd.empty()) {
            std::cout << req.preview_diff_or_cmd << "\n";
        }
        std::cout << "\033[33m└─ Allow? [y]es / [n]o / [a]lways (this tool): \033[0m" << std::flush;
        std::string ans;
        if (!std::getline(std::cin, ans)) return ApprovalDecision::Deny;
        std::string la = to_lower(trim(ans));
        if (la == "y" || la == "yes") return ApprovalDecision::AllowOnce;
        if (la == "a" || la == "always") return ApprovalDecision::AllowAlwaysForTool;
        return ApprovalDecision::Deny;
    });

    AgentSession session(api, tools);
    if (!opts.conversation_id.empty()) {
        session.set_conversation_id(opts.conversation_id);
    }

    // Resolve requested agent against workspace agents if specified
    std::vector<AgentInfo> cached_agents;
    if (!opts.agent.empty()) {
        if (api.list_agents(cached_agents, "all").ok) {
            if (auto found = resolve_agent(cached_agents, opts.agent)) {
                session.set_agent(found->sid, found->name);
            } else {
                session.set_agent(opts.agent, opts.agent);
            }
        } else {
            session.set_agent(opts.agent, opts.agent);
        }
    }

    std::string bridge_note;
    session.start_bridge(&bridge_note);

    bool show_thoughts = opts.show_thoughts;

    auto make_callbacks = [&]() -> TurnCallbacks {
        TurnCallbacks cb;
        cb.on_token = [&](std::string_view tok) {
            if (non_interactive && opts.json_output) return;
            std::lock_guard<std::mutex> lock(io_mutex);
            std::cout << tok << std::flush;
        };
        cb.on_thought = [&](std::string_view thought) {
            if (!show_thoughts || (non_interactive && opts.json_output)) return;
            std::lock_guard<std::mutex> lock(io_mutex);
            std::cout << "\033[90m" << thought << "\033[0m" << std::flush;
        };
        cb.on_status = [&](const std::string& st) {
            if (non_interactive && opts.json_output) return;
            std::lock_guard<std::mutex> lock(io_mutex);
            std::cerr << "\n\033[36m[dustcode]\033[0m " << st << "\n" << std::flush;
        };
        cb.on_local_tool_done = [&](const std::string& tool_name, const ToolExecutionResult& exec) {
            if (non_interactive && opts.json_output) return;
            std::lock_guard<std::mutex> lock(io_mutex);
            const char* color = exec.ok ? "\033[32m" : (exec.denied ? "\033[33m" : "\033[31m");
            std::cerr << color << "[local:" << tool_name << "] "
                      << (exec.ok ? "ok" : (exec.denied ? "denied" : "error")) << "\033[0m\n"
                      << std::flush;
        };
        cb.on_approve_server_action = [&](const std::string& action_name, const std::string& action_id) -> bool {
            if (non_interactive) return false;
            std::lock_guard<std::mutex> lock(io_mutex);
            std::cout << "\n\033[35m[Dust Tool Approval]\033[0m Approve workspace tool '"
                      << action_name << "' (" << action_id << ")? [y/N]: " << std::flush;
            std::string ans;
            if (!std::getline(std::cin, ans)) return false;
            std::string la = to_lower(trim(ans));
            return (la == "y" || la == "yes");
        };
        return cb;
    };

    if (non_interactive) {
        g_turn_cancel.store(false);
        g_in_turn.store(true);
        TurnResult tr = session.send_turn(opts.message, make_callbacks(), &g_turn_cancel);
        g_in_turn.store(false);
        session.stop_bridge();

        if (opts.json_output) {
            Json out = Json::object();
            out.set("ok", tr.ok);
            out.set("cancelled", tr.cancelled);
            out.set("conversationId", tr.conversation_id);
            out.set("text", strip_fallback_tool_tags(tr.final_text));
            out.set("localToolCalls", tr.local_tool_calls_executed);
            if (!tr.error.empty()) out.set("error", tr.error);
            std::cout << out.dump(2) << "\n";
        } else {
            std::cout << "\n";
            if (!tr.ok && !tr.error.empty()) {
                std::cerr << "\033[31mError:\033[0m " << tr.error << "\n";
            }
        }
        return tr.ok ? 0 : 1;
    }

    // Interactive REPL banner
    std::cout << "\033[1;36m╭───────────────────────────────────────────────────────────╮\033[0m\n"
              << "\033[1;36m│\033[0m  \033[1mDustCode v" << kVersion << "\033[0m  — Local Coding Agent for Dust.tt        \033[1;36m│\033[0m\n"
              << "\033[1;36m╰───────────────────────────────────────────────────────────╯\033[0m\n"
              << "  Workspace: " << cfg.workspace_id << " (" << cfg.api_base_url() << ")\n"
              << "  Agent:     @" << session.agent_name() << " (" << session.agent_sid() << ")\n"
              << "  Directory: " << tools.workspace_root().string() << "\n"
              << "  Approval:  " << approval_mode_to_string(tools.approval_mode()) << "\n"
              << "  Bridge:    " << bridge_note << "\n"
              << "  Type \033[1m/help\033[0m for commands, Ctrl+C to cancel a running turn, \033[1m/exit\033[0m to quit.\n\n";

    std::string line;
    while (true) {
        std::cout << "\033[1;32mdustcode\033[0m(\033[36m@" << session.agent_name() << "\033[0m)> " << std::flush;
        if (!std::getline(std::cin, line)) {
            std::cout << "\n";
            break;
        }
        std::string input = trim(line);
        if (input.empty()) continue;

        if (input[0] == '/') {
            std::istringstream iss(input);
            std::string cmd;
            iss >> cmd;
            std::string rest;
            std::getline(iss, rest);
            rest = trim(rest);

            if (cmd == "/exit" || cmd == "/quit") {
                break;
            } else if (cmd == "/help") {
                print_chat_help();
            } else if (cmd == "/new") {
                session.reset_conversation();
                std::cout << "Started new conversation.\n";
            } else if (cmd == "/resume") {
                if (rest.empty()) {
                    std::cout << "Usage: /resume <conversationId>\n";
                } else {
                    session.set_conversation_id(rest);
                    std::cout << "Attached to conversation: " << rest << "\n";
                }
            } else if (cmd == "/agents") {
                DustApiResult r = api.list_agents(cached_agents, "all");
                if (!r.ok) {
                    std::cerr << "\033[31mError:\033[0m " << r.error << "\n";
                } else {
                    for (const auto& a : cached_agents) {
                        if (!a.status.empty() && a.status != "active") continue;
                        std::cout << "  @" << a.name << "  (" << a.sid << ")\n";
                    }
                }
            } else if (cmd == "/switch") {
                if (rest.empty()) {
                    std::cout << "Usage: /switch <agent_name_or_sId>\n";
                } else {
                    if (cached_agents.empty()) api.list_agents(cached_agents, "all");
                    if (auto found = resolve_agent(cached_agents, rest)) {
                        session.set_agent(found->sid, found->name);
                        std::cout << "Switched to @" << found->name << " (" << found->sid << ")\n";
                    } else {
                        session.set_agent(rest, rest);
                        std::cout << "Switched to agent sId: " << rest << "\n";
                    }
                }
            } else if (cmd == "/auto") {
                ApprovalMode next = (tools.approval_mode() == ApprovalMode::FullAuto)
                                        ? ApprovalMode::Suggest
                                        : ApprovalMode::FullAuto;
                tools.set_approval_mode(next);
                std::cout << "Approval mode set to: " << approval_mode_to_string(next) << "\n";
            } else if (cmd == "/mode") {
                if (auto am = approval_mode_from_string(rest)) {
                    tools.set_approval_mode(*am);
                    std::cout << "Approval mode set to: " << approval_mode_to_string(*am) << "\n";
                } else {
                    std::cout << "Usage: /mode read-only | suggest | auto-edit | full-auto | unrestricted-auto\n";
                }
            } else if (cmd == "/sandbox") {
                if (rest == "off") {
                    tools.set_allow_outside_workspace(true);
                    std::cout << "Workspace path restriction OFF (can access paths outside workspace).\n";
                } else if (rest == "on") {
                    tools.set_allow_outside_workspace(false);
                    std::cout << "Workspace path restriction ON (confined to " << tools.workspace_root().string() << ").\n";
                } else {
                    std::cout << "Sandbox is currently " << (tools.allow_outside_workspace() ? "OFF" : "ON")
                              << ". Usage: /sandbox on|off\n";
                }
            } else if (cmd == "/thoughts") {
                if (rest == "on") show_thoughts = true;
                else if (rest == "off") show_thoughts = false;
                else show_thoughts = !show_thoughts;
                std::cout << "Chain-of-thought display: " << (show_thoughts ? "ON" : "OFF") << "\n";
            } else if (cmd == "/tools") {
                std::cout << "Bridge: " << bridge_note << "\n"
                          << "Local tools: read_file, write_file, edit_file, delete_file, list_dir, glob_files, grep_search, run_command\n";
            } else if (cmd == "/status") {
                std::cout << "  Workspace:    " << cfg.workspace_id << "\n"
                          << "  Endpoint:     " << cfg.api_base_url() << "\n"
                          << "  Agent:        @" << session.agent_name() << " (" << session.agent_sid() << ")\n"
                          << "  Conversation: " << (session.conversation_id().empty() ? "(new)" : session.conversation_id()) << "\n"
                          << "  Approval:     " << approval_mode_to_string(tools.approval_mode()) << "\n"
                          << "  Sandbox:      " << (tools.allow_outside_workspace() ? "OFF" : "ON") << "\n"
                          << "  Directory:    " << tools.workspace_root().string() << "\n";
            } else {
                std::cout << "Unknown command: " << cmd << " (type /help)\n";
            }
            continue;
        }

        g_turn_cancel.store(false);
        g_in_turn.store(true);
        TurnResult tr = session.send_turn(input, make_callbacks(), &g_turn_cancel);
        g_in_turn.store(false);
        std::cout << "\n";
        if (tr.cancelled) {
            std::cout << "\033[33m[Cancelled]\033[0m\n";
        } else if (!tr.ok) {
            std::cerr << "\033[31mError:\033[0m " << tr.error << "\n";
        }
        std::cout << "\n";
    }

    session.stop_bridge();
    return 0;
}

}  // namespace

int run_cli(int argc, char** argv) {
    init_console();

    CliOptions opts;
    std::string err;
    if (!parse_args(argc, argv, opts, err)) {
        std::cerr << "\033[31mError:\033[0m " << err << "\nRun `dustcode --help` for usage.\n";
        return 2;
    }

    if (opts.subcommand == "help") {
        print_help();
        return 0;
    }
    if (opts.subcommand == "version") {
        std::cout << "DustCode " << kVersion << "\n";
        return 0;
    }
    if (opts.subcommand == "login") return cmd_login(opts);
    if (opts.subcommand == "logout") return cmd_logout();
    if (opts.subcommand == "status") return cmd_status(opts);
    if (opts.subcommand == "agents") return cmd_agents(opts);
    if (opts.subcommand == "chat") return cmd_chat(opts);

    std::cerr << "\033[31mUnknown command:\033[0m " << opts.subcommand << "\nRun `dustcode --help` for usage.\n";
    return 2;
}

}  // namespace dustcode
