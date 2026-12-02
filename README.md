# DustCode Desktop 2.0

Native **C++20 Core + C# WPF Desktop** coding agent for **Dust.tt**, combining a Claude Code / Codex local development workflow with full Dust.tt workspace parity.

## Highlights

- **Single standalone Windows x64 `.exe` (`dustcode.exe`)** with embedded C++20 native core (`dustcode_native.dll`), self-contained .NET 8 WPF desktop UI, custom multi-resolution Dust geometric `.ico`, and zero CMD flash on launch.
- **Official Dust.tt Account Sign-In (WorkOS OAuth Device Flow):** Sign in directly with your Dust.tt account in your browser, switch across all your Dust workspaces (`/api/v1/me`), auto-detect US (`dust.tt`) vs EU (`eu.dust.tt`) region from JWT claims, refresh tokens automatically, and encrypt credentials at rest with **Windows DPAPI**.
- **Optional Workspace API Key Auth:** Connect with a `sk-...` Workspace API key as an alternative, with automatic local tool-loop fallback.
- **Full Dust.tt Model Picker & Reasoning Effort:** Pick `Agent Default`, Dust Auto tiers (`Basic`, `Standard`, `Premium`), or specific models from Anthropic, OpenAI, Google, Mistral, xAI, and Fireworks Open Weights, plus `reasoningEffort` (`none` to `maximal`).
- **Workspace Agents, Pods/Spaces, Conversations & Connected Tools:** Resume real Dust.tt conversations, start conversations in Pods/Spaces, upload file attachments, inspect workspace-connected MCP tools, approve/reject Dust workspace tool actions (`validate-action`), and answer interactive agent questions (`answer-question`).
- **Claude Code / Codex Local Workbench:** Native Dust Client-Side MCP Server exposing `read_file`, `write_file`, `edit_file`, `delete_file`, `list_dir`, `glob_files`, `grep_search`, and `run_command` with `Suggest` / `Auto-Edit` / `Full-Auto` modes, project file explorer, code editor, unified diff viewer, and interactive terminal with one-click "Send Output to AI".

## Building from Source

### Windows x64 (Visual Studio + CMake + .NET 8 SDK)

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Output standalone desktop executable: `build\Release\dustcode.exe`.

### Linux (C++20 Core + CLI + ASan/UBSan Tests)

```bash
make
make test
make asan-test
```
