# DustCode

Native C++20 local coding agent for **Dust.tt** with a workflow modeled after Claude Code and Codex CLI.

DustCode connects directly to your Dust.tt workspace (using your Dust agents and workspace-connected tools such as GitHub, Company Data, Notion, or Slack) while giving the AI safe, approval-gated access to files and shell commands on your local machine.

## Features

- **Real Dust.tt API v1 integration** (`https://dust.tt` US and `https://eu.dust.tt` EU):
  - List and switch workspace agents (`GET /api/v1/w/{wId}/assistant/agent_configurations`)
  - Create conversations, post messages, stream Server-Sent Events (`generation_tokens`, `chain_of_thought`, `tool_approve_execution`, `agent_action_success`, `agent_message_success`)
  - Approve/reject Dust workspace tool actions (`POST .../validate-action`) and cancel generations (`POST .../cancel`)
- **Dual-Mode Local PC Tool Bridge**:
  - **Native Client-Side MCP Server** (when authenticated with a Dust OAuth personal access token): registers with `POST /api/v1/w/{wId}/mcp/register`, runs a 90s heartbeat (`POST /mcp/heartbeat`), streams JSON-RPC 2.0 tool requests (`GET /mcp/requests`), posts outputs (`POST /mcp/results`), and cleanly deregisters (`POST /mcp/deregister`) on exit.
  - **Autonomous Local Tool Bridge** (when authenticated with a Dust Workspace API key `sk-...`, since Dust restricts `/mcp/register` to OAuth user tokens): automatically exposes the same 8 local PC tools (`read_file`, `write_file`, `edit_file`, `delete_file`, `list_dir`, `glob_files`, `grep_search`, `run_command`) in an autonomous multi-turn loop alongside your Dust agent's workspace tools.
- **Safety & Approval Controls**:
  - Colored unified diff previews before `write_file` and `edit_file`
  - Approval modes: `suggest` (default), `auto-edit`, and `full-auto` (`--auto`), plus per-tool session `[a]lways` approval
  - Workspace directory sandbox (blocks `../` traversal unless `--allow-outside` or `/sandbox off` is set)
  - Command execution timeouts with full process-tree termination (Windows Job Objects / POSIX process groups)
  - Windows DPAPI secret encryption (`%APPDATA%\DustCode\config.json`), `0600` file permissions on Linux/macOS
- **Clean Windows Binary Hygiene**:
  - Zero external DLL dependencies on Windows (uses native `WinHTTP`, `Crypt32`, `Advapi32`, and C++20 STL)
  - Compiled with standard MSVC security mitigations (`/sdl`, `/guard:cf`, `/DYNAMICBASE`, `/NXCOMPAT`), standard `asInvoker` UTF-8 manifest, and version metadata (`VERSIONINFO`)
  - No packing, obfuscation, or anti-analysis techniques

## Quick Start

### 1. Authenticate

```bash
dustcode login
```

Or pass flags / environment variables:

```bash
# Workspace API key (from Dust: Admin > Developers > API Keys)
dustcode login --key sk-YOUR_KEY --workspace YOUR_WORKSPACE_ID --region us

# OAuth personal access token (enables Native Client-Side MCP)
dustcode login --token YOUR_OAUTH_TOKEN --workspace YOUR_WORKSPACE_ID --region us
```

### 2. Start Coding

```bash
# Interactive coding session in current folder
dustcode

# Pick a specific Dust agent and project folder
dustcode chat --agent Dust --dir C:\Projects\MyApp

# Non-interactive single-turn mode with JSON output
dustcode chat --agent Dust --auto -m "Inspect src/ and summarize the architecture" --json
```

### In-Chat Slash Commands

| Command | Action |
|---|---|
| `/agents` | List active agents in your workspace |
| `/switch <name\|sId>` | Switch active Dust agent |
| `/new` | Start a new Dust conversation |
| `/resume <cId>` | Resume an existing conversation ID |
| `/mode <suggest\|auto-edit\|full-auto>` | Set approval mode |
| `/auto` | Toggle full-auto approval |
| `/sandbox <on\|off>` | Restrict or allow access outside workspace root |
| `/thoughts <on\|off>` | Show or hide chain-of-thought tokens |
| `/tools` | Show active bridge mode and local tools |
| `/status` | Show workspace, agent, conversation, and settings |
| `/exit` | Deregister MCP server and exit |

## Building from Source

### Windows (Visual Studio 2022 + CMake, x64)

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Output binary: `build\Release\dustcode.exe`

### Linux / macOS (GCC / Clang)

```bash
make
make test
make asan-test
```

### Building on GitHub Actions

Push this directory to a GitHub repository. The included workflow `.github/workflows/build-windows.yml` automatically builds **Windows x64 (`dustcode.exe`)** on `windows-latest`, runs the full unit + mock-server integration test suite on Windows and Linux (including AddressSanitizer/UBSan), and publishes `dustcode-windows-x64.zip` with `SHA256SUMS.txt` as a downloadable workflow artifact.
