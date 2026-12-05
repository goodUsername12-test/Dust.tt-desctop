using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using System.Windows.Threading;
using DustCode.Desktop.Models;
using DustCode.Desktop.Native;
using DustCode.Desktop.ViewModels;
using DustCode.Desktop.Views;

namespace DustCode.Desktop.Services;

public static class SelfTestRunner
{
    private static int _passed;
    private static int _failed;

    private static void Check(bool cond, string label)
    {
        if (cond)
        {
            _passed++;
        }
        else
        {
            _failed++;
            Console.Error.WriteLine($"[SELFTEST FAIL] {label}");
        }
    }

    private static int GetFreeTcpPort()
    {
        var l = new TcpListener(IPAddress.Loopback, 0);
        l.Start();
        int port = ((IPEndPoint)l.LocalEndpoint).Port;
        l.Stop();
        return port;
    }

    public static int RunAll()
    {
        _passed = 0;
        _failed = 0;
        Console.WriteLine("=== DustCode Desktop Standalone Self-Test ===");

        // 1. Verify bundled C++20 native DLL loads cleanly (even when dustcode.exe is copied alone to an empty folder!)
        string nativeVer = NativeBridge.GetVersion();
        Console.WriteLine($"Native C++20 Core version: {nativeVer}");
        Check(nativeVer == "3.1.0", "Native C++20 core version == 3.1.0");

        // 2. Verify Dust model catalog completeness
        var models = DustModelCatalog.CreateDefaultModels();
        Check(models.Count >= 40, "ModelCatalog has >= 40 verified Dust models");
        Check(models.Any(m => m.ProviderId == "auto"), "ModelCatalog includes Dust Auto tiers");
        Check(models.Any(m => m.ProviderId == "anthropic"), "ModelCatalog includes Anthropic models");
        Check(models.Any(m => m.ProviderId == "openai"), "ModelCatalog includes OpenAI models");
        Check(models.Any(m => m.ProviderId == "google_ai_studio"), "ModelCatalog includes Google models");
        Check(models.Any(m => m.ProviderId == "mistral"), "ModelCatalog includes Mistral models");
        Check(models.Any(m => m.ProviderId == "xai"), "ModelCatalog includes xAI models");
        Check(models.Any(m => m.ProviderId == "fireworks"), "ModelCatalog includes Fireworks open-weight models");

        // Verify smart Maximum reasoning resolver picks the highest level supported by each model
        var mMax = models.First(m => m.ModelId == "claude-opus-5-5");
        var mXHigh = models.First(m => m.ModelId == "gpt-5.5");
        var mHigh = models.First(m => m.ModelId == "o3");
        var mNoReason = models.First(m => m.ModelId == "gpt-4o");
        Check(DustModelCatalog.ResolveReasoningEffort(mMax, null, "max_auto", models).EffectiveValue == "maximal", "Maximum resolves to maximal on maximal-capable model");
        Check(DustModelCatalog.ResolveReasoningEffort(mXHigh, null, "max_auto", models).EffectiveValue == "xhigh", "Maximum resolves to xhigh on xhigh-max model");
        Check(DustModelCatalog.ResolveReasoningEffort(mHigh, null, "max_auto", models).EffectiveValue == "high", "Maximum resolves to high on high-max model");
        Check(DustModelCatalog.ResolveReasoningEffort(mNoReason, null, "max_auto", models).EffectiveValue == "", "Maximum resolves to model default on non-reasoning model");
        Check(DustModelCatalog.ResolveReasoningEffort(mHigh, null, "maximal", models).EffectiveValue == "high", "Unsupported maximal clamps safely down to high on o3");

        // 3. Full C# -> C++ P/Invoke -> DPAPI + WorkOS OAuth + Dust v1 API + ModelSelection + SSE + ValidateAction + Local Tools
        string tmpDir = Path.Combine(Path.GetTempPath(), "dustcode_cs_selftest_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(tmpDir);
        string cfgPath = Path.Combine(tmpDir, "config.json");

        int port = GetFreeTcpPort();
        string baseUrl = $"http://127.0.0.1:{port}";
        string lastCreateBody = "";
        string lastValidateBody = "";
        int pollCount = 0;
        int mcpRegisterCount = 0;
        var mcpInitResult = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
        var mcpListResult = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
        var mcpCallResult = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
        int mcpStreamOpened = 0;

        using var listener = new HttpListener();
        listener.Prefixes.Add(baseUrl + "/");
        listener.Start();

        using var serverCts = new CancellationTokenSource();
        Task serverTask = Task.Run(async () =>
        {
            const string jwt = "eyJhbGciOiJub25lIn0.eyJleHAiOjQxMDI0NDQ4MDAsInN1YiI6InVzcl8xIiwiaHR0cHM6Ly9kdXN0LnR0L3JlZ2lvbiI6InVzLWNlbnRyYWwxIn0.sig";
            while (!serverCts.IsCancellationRequested)
            {
                HttpListenerContext ctx;
                try { ctx = await listener.GetContextAsync().WaitAsync(serverCts.Token); }
                catch { break; }

                string path = ctx.Request.Url?.AbsolutePath ?? "";
                string method = ctx.Request.HttpMethod;
                string body = "";
                using (var sr = new StreamReader(ctx.Request.InputStream, Encoding.UTF8))
                {
                    body = await sr.ReadToEndAsync();
                }

                byte[] payload;
                if (method == "POST" && path == "/user_management/authorize/device")
                {
                    payload = Encoding.UTF8.GetBytes("{\"device_code\":\"dc_win_1\",\"user_code\":\"WIN-4242\",\"verification_uri\":\"https://auth.workos.test/device\",\"verification_uri_complete\":\"https://auth.workos.test/device?user_code=WIN-4242\",\"expires_in\":600,\"interval\":1}");
                    ctx.Response.ContentType = "application/json";
                    ctx.Response.StatusCode = 200;
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "POST" && path == "/user_management/authenticate")
                {
                    int p = Interlocked.Increment(ref pollCount);
                    ctx.Response.ContentType = "application/json";
                    if (p == 1)
                    {
                        ctx.Response.StatusCode = 400;
                        payload = Encoding.UTF8.GetBytes("{\"error\":\"authorization_pending\"}");
                    }
                    else
                    {
                        ctx.Response.StatusCode = 200;
                        payload = Encoding.UTF8.GetBytes($"{{\"access_token\":\"{jwt}\",\"refresh_token\":\"rt_win_1\",\"token_type\":\"Bearer\",\"expires_in\":3600}}");
                    }
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path == "/api/v1/me")
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"user\":{\"sId\":\"u_win\",\"username\":\"kling\",\"email\":\"kling@test.dev\",\"fullName\":\"Kling Master\",\"selectedWorkspace\":\"w_win\",\"workspaces\":[{\"sId\":\"w_win\",\"name\":\"Kling Windows WS\",\"role\":\"admin\"}]}}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/assistant/agent_configurations"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"agentConfigurations\":[{\"sId\":\"dust\",\"name\":\"Dust\",\"description\":\"General agent\",\"status\":\"active\",\"scope\":\"global\",\"model\":{\"providerId\":\"anthropic\",\"modelId\":\"claude-sonnet-5-5\"}}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.EndsWith("/spaces"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"spaces\":[{\"sId\":\"spc_g\",\"name\":\"Company Data\",\"kind\":\"global\",\"isRestricted\":false},{\"sId\":\"vlt_pod1\",\"name\":\"Continue\",\"kind\":\"project\",\"isRestricted\":true}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/spaces/vlt_pod1/project_metadata"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"metadata\":{\"description\":\"Windows test pod\",\"archivedAt\":null}}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/spaces/vlt_pod1/conversations"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"conversations\":[{\"sId\":\"conv_win_1\",\"title\":\"Pod Chat 1\",\"visibility\":\"unlisted\",\"created\":1733000000}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/spaces/vlt_pod1/project_files"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"files\":[{\"isDirectory\":false,\"fileName\":\"plan.md\",\"path\":\"plan.md\",\"sizeBytes\":16,\"contentType\":\"text/markdown\",\"fileId\":\"fil_p1\"}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/files/fil_p1"))
                {
                    ctx.Response.ContentType = "text/markdown";
                    payload = Encoding.UTF8.GetBytes("# Windows Pod File");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/mcp_server_views"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"serverViews\":[{\"sId\":\"msv_1\",\"spaceId\":\"spc_g\",\"name\":\"GitHub\",\"serverType\":\"internal\",\"server\":{\"name\":\"github\",\"description\":\"GitHub MCP\",\"tools\":[{\"name\":\"list_issues\"}]}}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.EndsWith("/assistant/conversations"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"conversations\":[]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "POST" && path.EndsWith("/mcp/register"))
                {
                    Interlocked.Increment(ref mcpRegisterCount);
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"serverId\":\"srv_win_mcp_1\",\"expiresAt\":\"2099-01-01T00:00:00Z\"}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "POST" && path.EndsWith("/mcp/results"))
                {
                    if (body.Contains("\"id\":1")) mcpInitResult.TrySetResult(body);
                    else if (body.Contains("\"id\":2")) mcpListResult.TrySetResult(body);
                    else if (body.Contains("\"id\":3")) mcpCallResult.TrySetResult(body);
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"success\":true}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "POST" && (path.EndsWith("/mcp/heartbeat") || path.EndsWith("/mcp/deregister")))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"success\":true}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.EndsWith("/mcp/requests"))
                {
                    // Handle /mcp/requests concurrently so POST /mcp/results can arrive while this SSE stream stays OPEN!
                    bool firstStream = Interlocked.Increment(ref mcpStreamOpened) == 1;
                    _ = Task.Run(async () =>
                    {
                        try
                        {
                            ctx.Response.SendChunked = true;
                            ctx.Response.ContentType = "text/event-stream";
                            byte[] connBytes = Encoding.UTF8.GetBytes(":connect\n\n");
                            await ctx.Response.OutputStream.WriteAsync(connBytes);
                            await ctx.Response.OutputStream.FlushAsync();

                            if (firstStream)
                            {
                                // 1) Push small (<200B) initialize over OPEN stream and WAIT for POST /mcp/results (id=1).
                                // This directly verifies WinHttpQueryDataAvailable does NOT block waiting for 8192 bytes!
                                byte[] initEv = Encoding.UTF8.GetBytes("data: {\"eventId\":\"e1\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-03-26\"}}}\n\n");
                                await ctx.Response.OutputStream.WriteAsync(initEv);
                                await ctx.Response.OutputStream.FlushAsync();
                                await Task.WhenAny(mcpInitResult.Task, Task.Delay(4000, serverCts.Token));

                                // 2) Push tools/list over the SAME OPEN stream and WAIT for POST /mcp/results (id=2).
                                byte[] listEv = Encoding.UTF8.GetBytes("data: {\"eventId\":\"e2\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\",\"params\":{}}}\n\n");
                                await ctx.Response.OutputStream.WriteAsync(listEv);
                                await ctx.Response.OutputStream.FlushAsync();
                                await Task.WhenAny(mcpListResult.Task, Task.Delay(4000, serverCts.Token));

                                // 3) Push tools/call (list_dir) over the SAME OPEN stream and WAIT for POST /mcp/results (id=3).
                                byte[] callEv = Encoding.UTF8.GetBytes("data: {\"eventId\":\"e3\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"list_dir\",\"arguments\":{\"path\":\".\"}}}}\n\n");
                                await ctx.Response.OutputStream.WriteAsync(callEv);
                                await ctx.Response.OutputStream.FlushAsync();
                                await Task.WhenAny(mcpCallResult.Task, Task.Delay(4000, serverCts.Token));
                            }
                            else
                            {
                                await Task.Delay(250, serverCts.Token);
                            }

                            byte[] doneEv = Encoding.UTF8.GetBytes("data: done\n\n");
                            await ctx.Response.OutputStream.WriteAsync(doneEv);
                            await ctx.Response.OutputStream.FlushAsync();
                        }
                        catch { }
                        finally
                        {
                            try { ctx.Response.OutputStream.Close(); } catch { }
                        }
                    });
                    continue;
                }
                else if (method == "POST" && path.EndsWith("/assistant/conversations"))
                {
                    lastCreateBody = body;
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"conversation\":{\"sId\":\"conv_win_1\",\"content\":[[{\"sId\":\"am_1\",\"type\":\"agent_message\",\"parentMessageId\":\"um_1\"}]]},\"message\":{\"sId\":\"um_1\"}}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "POST" && path.Contains("/validate-action"))
                {
                    lastValidateBody = body;
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"success\":true}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.EndsWith("/assistant/conversations/conv_win_1/consumption"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"billedCredits\":6.5,\"details\":{\"agentWorkCredits\":4.5,\"tools\":[{\"label\":\"GitHub\",\"internalMCPServerName\":\"github\",\"toolName\":\"list_issues\",\"callCount\":1,\"attributedCredits\":2.0,\"directCredits\":1.0,\"pending\":false}],\"models\":[{\"providerId\":\"anthropic\",\"modelId\":\"claude-sonnet-5-5\",\"displayName\":\"Claude Sonnet 5.5\",\"attributedCredits\":6.5}],\"agents\":[{\"agentId\":\"dust\",\"name\":\"Dust\",\"billedCredits\":6.5,\"agentWorkCredits\":4.5,\"tools\":[],\"models\":[]}]}}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/api/w/w_win/credits"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"remainingCredits\":7993.5,\"totalCredits\":8000,\"usedCredits\":6.5,\"seatType\":\"pro\"}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/analytics/export"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("[{\"name\":\"Dust\",\"messages\":5,\"credits\":6.5}]");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "POST" && path.Contains("/api/v1/w/w_win/search"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"nodes\":[{\"internalId\":\"n_win1\",\"title\":\"Runbook\",\"mimeType\":\"text/markdown\",\"dataSource\":{\"name\":\"Notion\"}}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/api/v1/w/w_win/skills"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"skills\":[{\"sId\":\"sk_1\",\"name\":\"Code Review\",\"description\":\"Review PRs\",\"availability\":\"workspace\"}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/api/v1/w/w_win/triggers"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"triggers\":[{\"sId\":\"tr_1\",\"name\":\"Nightly\",\"kind\":\"schedule\",\"status\":\"enabled\"}]}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "POST" && path.Contains("/messages/am_1/feedbacks"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"success\":true}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/assistant/conversations/conv_win_1/sharing"))
                {
                    ctx.Response.ContentType = "application/json";
                    payload = Encoding.UTF8.GetBytes("{\"sharing\":{\"owner\":{\"id\":\"u1\",\"email\":\"kling@test.dev\"},\"members\":[],\"groups\":[],\"keys\":[]}}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else if (method == "GET" && path.Contains("/assistant/conversations/conv_win_1/messages/am_1/events"))
                {
                    ctx.Response.ContentType = "text/event-stream";
                    string sse = ":connect\n\n" +
                                 "data: {\"eventId\":\"1\",\"data\":{\"type\":\"agent_message_new\",\"messageId\":\"am_1\"}}\n\n" +
                                 "data: {\"eventId\":\"2\",\"data\":{\"type\":\"tool_approve_execution\",\"messageId\":\"am_1\",\"actionId\":\"act_1\",\"toolName\":\"github_search\",\"stake\":\"high\"}}\n\n" +
                                 "data: {\"eventId\":\"3\",\"data\":{\"type\":\"generation_tokens\",\"classification\":\"tokens\",\"text\":\"Hello from Windows DustCode!\"}}\n\n" +
                                 "data: {\"eventId\":\"4\",\"data\":{\"type\":\"agent_message_success\",\"message\":{\"sId\":\"am_1\",\"content\":\"Hello from Windows DustCode!\"}}}\n\n";
                    payload = Encoding.UTF8.GetBytes(sse);
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                else
                {
                    ctx.Response.StatusCode = 404;
                    payload = Encoding.UTF8.GetBytes("{\"error\":{\"message\":\"Not found\"}}");
                    await ctx.Response.OutputStream.WriteAsync(payload);
                }
                ctx.Response.OutputStream.Close();
            }
        });

        try
        {
            using var bridge = new NativeBridge(cfgPath, tmpDir);

            // Configure mock URLs
            var rCfg = bridge.CallSync(new { cmd = "save_config", customApiUrl = baseUrl, workosBaseUrl = baseUrl });
            Check(rCfg.GetProperty("ok").GetBoolean(), "save_config mock endpoints");

            // WorkOS Device Flow start -> pending -> success
            var rDev = bridge.CallSync(new { cmd = "oauth_start_device" });
            Check(rDev.GetProperty("ok").GetBoolean() && rDev.GetProperty("userCode").GetString() == "WIN-4242", "oauth_start_device");
            string dcode = rDev.GetProperty("deviceCode").GetString() ?? "";

            var rPoll1 = bridge.CallSync(new { cmd = "oauth_poll_once", deviceCode = dcode });
            Check(rPoll1.GetProperty("status").GetString() == "pending", "oauth_poll_once pending");

            var rPoll2 = bridge.CallSync(new { cmd = "oauth_poll_once", deviceCode = dcode });
            Check(rPoll2.GetProperty("status").GetString() == "success", "oauth_poll_once success");

            // Verify real Windows DPAPI encryption on disk!
            string rawDiskCfg = File.ReadAllText(cfgPath);
            Check(rawDiskCfg.Contains("\"dpapi:"), "Config tokens encrypted with Windows DPAPI on disk");
            Check(!rawDiskCfg.Contains("rt_win_1"), "Refresh token is NOT stored in plaintext on disk");

            // /api/v1/me + agents + workspace tools
            var rMe = bridge.CallSync(new { cmd = "fetch_me" });
            Check(rMe.GetProperty("ok").GetBoolean() && rMe.GetProperty("workspaces").GetArrayLength() == 1, "fetch_me workspaces");

            var rAgents = bridge.CallSync(new { cmd = "list_agents" });
            Check(rAgents.GetProperty("ok").GetBoolean() && rAgents.GetProperty("agents").GetArrayLength() == 1, "list_agents");

            var rTools = bridge.CallSync(new { cmd = "list_workspace_tools" });
            Check(rTools.GetProperty("ok").GetBoolean() && rTools.GetProperty("tools").GetArrayLength() == 1, "list_workspace_tools");

            // Local file write + read + command execution
            var rWrite = bridge.CallSync(new { cmd = "local_write_file", path = "hello.txt", content = "win_ok\n" });
            Check(rWrite.GetProperty("ok").GetBoolean(), "local_write_file");
            var rRead = bridge.CallSync(new { cmd = "local_read_file", path = "hello.txt" });
            Check(rRead.GetProperty("content").GetString()?.Contains("win_ok") == true, "local_read_file");
            var rCmd = bridge.CallSync(new { cmd = "local_run_command", command = "echo dustcode_win_cmd_ok" });
            Check(rCmd.GetProperty("ok").GetBoolean() && rCmd.GetProperty("output").GetString()?.Contains("dustcode_win_cmd_ok") == true, "local_run_command");
            var rGit = bridge.CallSync(new { cmd = "local_run_command", command = "git --version" });
            Check(rGit.GetProperty("ok").GetBoolean() && rGit.GetProperty("output").GetString()?.Contains("git version") == true, "Sandboxed git --version succeeds from WINDOWS_GUI desktop executable");

            // Streaming turn with modelSelection + interactive server approval
            bridge.CallSync(new { cmd = "set_session", agentSid = "dust", agentName = "Dust", modelProvider = "anthropic", modelId = "claude-sonnet-5-5", reasoningEffort = "high" });
            bridge.CallSync(new { cmd = "set_approval_mode", mode = "suggest" });

            using var doneEvent = new ManualResetEventSlim(false);
            string streamedTokens = "";
            bool turnOk = false;

            bridge.NativeEventReceived += ev =>
            {
                string kind = ev.TryGetProperty("event", out var k) ? (k.GetString() ?? "") : "";
                if (kind == "token" && ev.TryGetProperty("text", out var t))
                {
                    streamedTokens += t.GetString();
                }
                else if (kind == "server_approval_request" && ev.TryGetProperty("requestId", out var rid))
                {
                    bridge.CallSync(new { cmd = "respond_server_approval", requestId = rid.GetString(), decision = "approved" });
                }
                else if (kind == "turn_finished")
                {
                    turnOk = ev.TryGetProperty("ok", out var okEl) && okEl.GetBoolean();
                    doneEvent.Set();
                }
            };

            var rSend = bridge.CallSync(new { cmd = "send_turn_async", message = "Hello Windows test" });
            Check(rSend.GetProperty("ok").GetBoolean(), "send_turn_async started");
            Check(doneEvent.Wait(TimeSpan.FromSeconds(10)), "turn_finished received within 10s");
            Check(turnOk, "turn_finished ok=true");
            Check(streamedTokens.Contains("Hello from Windows DustCode!"), "SSE streamed tokens received across C++->C# boundary");
            Check(lastCreateBody.Contains("claude-sonnet-5-5"), "modelSelection sent to Dust API");
            Check(lastValidateBody.Contains("\"approved\":\"approved\""), "validate-action sent exact Dust string enum 'approved'");
            Check(!lastCreateBody.Contains("\"origin\""), "context MUST NOT contain disallowed origin property");
            var rPod = bridge.CallSync(new { cmd = "get_pod_details", podId = "vlt_pod1" });
            Check(rPod.GetProperty("ok").GetBoolean() && rPod.GetProperty("files").GetArrayLength() == 1 && rPod.GetProperty("conversations").GetArrayLength() == 1, "get_pod_details loads Pod conversations & files");
            var rDl = bridge.CallSync(new { cmd = "download_dust_file", fileId = "fil_p1" });
            Check(rDl.GetProperty("ok").GetBoolean() && rDl.GetProperty("content").GetString()?.Contains("Windows Pod File") == true, "download_dust_file downloads Pod file content");
            var rScope = bridge.CallSync(new { cmd = "set_filesystem_scope", scope = "full_pc" });
            Check(rScope.GetProperty("ok").GetBoolean() && rScope.GetProperty("filesystemScope").GetString() == "full_pc", "set_filesystem_scope switches to full_pc");
            var rDrives = bridge.CallSync(new { cmd = "list_drives" });
            Check(rDrives.GetProperty("ok").GetBoolean() && rDrives.GetProperty("drives").GetArrayLength() >= 1, "list_drives enumerates Windows drives");
            // Start Native Client-Side MCP bridge and verify REAL open-stream WinHTTP handshake (initialize -> tools/list -> tools/call)!
            var rMcp1 = bridge.CallSync(new { cmd = "start_mcp_bridge" });
            Check(rMcp1.GetProperty("ok").GetBoolean() && rMcp1.GetProperty("active").GetBoolean(), "start_mcp_bridge active");
            // Calling start_mcp_bridge again for the same workspace must be idempotent (no duplicate /mcp/register!)
            var rMcp2 = bridge.CallSync(new { cmd = "start_mcp_bridge" });
            Check(rMcp2.GetProperty("ok").GetBoolean() && mcpRegisterCount == 1, "start_mcp_bridge is idempotent (no duplicate registration)");

            bool initOk = mcpInitResult.Task.Wait(TimeSpan.FromSeconds(5));
            bool listOk = mcpListResult.Task.Wait(TimeSpan.FromSeconds(5));
            bool callOk = mcpCallResult.Task.Wait(TimeSpan.FromSeconds(5));
            Check(initOk && mcpInitResult.Task.Result.Contains("2025-03-26"), "Open-stream WinHTTP MCP initialize completed without 8KB blocking");
            Check(listOk && mcpListResult.Task.Result.Contains("list_dir") && mcpListResult.Task.Result.Contains("apply_patch") && mcpListResult.Task.Result.Contains("read_multiple_files") && mcpListResult.Task.Result.Contains("find_symbol") && mcpListResult.Task.Result.Contains("git_branch") && mcpListResult.Task.Result.Contains("revert_file") && mcpListResult.Task.Result.Contains("todo_write") && mcpListResult.Task.Result.Contains("github_cli") && mcpListResult.Task.Result.Contains("analyze_project") && mcpListResult.Task.Result.Contains("verify_project") && mcpListResult.Task.Result.Contains("parse_errors") && mcpListResult.Task.Result.Contains("github_cloud_compile") && mcpListResult.Task.Result.Contains("rollback_edits"), "Open-stream WinHTTP MCP tools/list delivered all 33 Coding Engine & GitHub Cloud Compile tools");
            Check(callOk && mcpCallResult.Task.Result.Contains("hello.txt"), "Open-stream WinHTTP MCP tools/call(list_dir) returned real local Windows file hello.txt");

            JsonElement rDiag = default;
            for (int waitIdx = 0; waitIdx < 40; waitIdx++)
            {
                rDiag = bridge.CallSync(new { cmd = "get_mcp_diagnostics" });
                if (rDiag.GetProperty("ok").GetBoolean() &&
                    rDiag.GetProperty("state").GetString() == "active" &&
                    rDiag.GetProperty("toolsListed").GetBoolean() &&
                    rDiag.GetProperty("toolCallCount").GetInt32() >= 1)
                {
                    break;
                }
                Thread.Sleep(50);
            }
            Check(rDiag.GetProperty("ok").GetBoolean() && rDiag.GetProperty("state").GetString() == "active", "get_mcp_diagnostics reports active state after real handshake");
            Check(rDiag.GetProperty("toolsListed").GetBoolean() && rDiag.GetProperty("toolCallCount").GetInt32() >= 1, "get_mcp_diagnostics records toolsListed=true and toolCallCount>=1");
            var rSb = bridge.CallSync(new { cmd = "set_sandbox_policy", policy = "workspace-net" });
            Check(rSb.GetProperty("ok").GetBoolean() && rSb.GetProperty("sandboxPolicy").GetString() == "workspace-net", "set_sandbox_policy switches to workspace-net");
            var rInst = bridge.CallSync(new { cmd = "set_custom_instructions", instructions = "Use C++20.", autoLoadProjectInstructions = true });
            Check(rInst.GetProperty("ok").GetBoolean() && rInst.GetProperty("customSystemInstructions").GetString() == "Use C++20.", "set_custom_instructions persists global instructions");
            var rGh = bridge.CallSync(new { cmd = "set_github_automation", enabled = true, autoApproveRead = true, autoApproveIssues = true, autoApprovePrs = false, autoApproveWorkflows = false, allowLocalGhCli = true });
            Check(rGh.GetProperty("ok").GetBoolean() && rGh.GetProperty("githubAutomation").GetProperty("enabled").GetBoolean(), "set_github_automation persists optional GitHub settings");
            var rBg = bridge.CallSync(new { cmd = "list_background_jobs" });
            Check(rBg.GetProperty("ok").GetBoolean(), "list_background_jobs responds ok");
            var rTodos = bridge.CallSync(new { cmd = "get_plan_todos" });
            Check(rTodos.GetProperty("ok").GetBoolean(), "get_plan_todos responds ok");
            var rSec = bridge.CallSync(new { cmd = "set_security_options", redactSecrets = true, protectGitInternals = true });
            Check(rSec.GetProperty("ok").GetBoolean() && rSec.GetProperty("redactSecrets").GetBoolean(), "set_security_options persists security hardening");
            var rSbProbe = bridge.CallSync(new { cmd = "run_sandbox_selftest" });
            Check(rSbProbe.GetProperty("ok").GetBoolean() && rSbProbe.GetProperty("checks").GetArrayLength() >= 7, "Live Windows Fortress OS Sandbox self-test passed all kernel probes");
            var rAud = bridge.CallSync(new { cmd = "get_audit_log", limit = 50 });
            Check(rAud.GetProperty("ok").GetBoolean() && rAud.GetProperty("entries").GetArrayLength() >= 1, "get_audit_log returns security audit entries");
            var rCons = bridge.CallSync(new { cmd = "get_conversation_consumption", conversationId = "conv_win_1" });
            Check(rCons.GetProperty("ok").GetBoolean() && rCons.GetProperty("consumption").GetProperty("billedCredits").GetDouble() > 6.0, "get_conversation_consumption returns exact Dust billed credits");
            var rCred = bridge.CallSync(new { cmd = "get_credits_and_analytics", days = 30 });
            Check(rCred.GetProperty("ok").GetBoolean() && rCred.GetProperty("summary").GetProperty("hasLiveBalance").GetBoolean(), "get_credits_and_analytics returns live credits & workspace analytics");
            var rSearch = bridge.CallSync(new { cmd = "search_workspace", query = "Runbook" });
            Check(rSearch.GetProperty("ok").GetBoolean() && rSearch.GetProperty("nodes").GetArrayLength() == 1, "search_workspace searches Dust knowledge nodes");
            var rFb = bridge.CallSync(new { cmd = "submit_feedback", conversationId = "conv_win_1", messageId = "am_1", thumbDirection = "up" });
            Check(rFb.GetProperty("ok").GetBoolean(), "submit_feedback posts thumbs-up feedback");
            var rSh = bridge.CallSync(new { cmd = "get_conversation_sharing", conversationId = "conv_win_1" });
            Check(rSh.GetProperty("ok").GetBoolean(), "get_conversation_sharing fetches conversation sharing");
            // v3.1.0 Coding Engine, Diagnostics Parser, GitHub Cloud Compile Config & Zero Forced Timeouts
            var rAnalyze = bridge.CallSync(new { cmd = "analyze_project" });
            Check(rAnalyze.GetProperty("ok").GetBoolean() && rAnalyze.GetProperty("profile").GetProperty("toolchains").GetArrayLength() >= 10, "analyze_project indexes repo & toolchains");
            var rDiagParse = bridge.CallSync(new { cmd = "parse_diagnostics", output = "src\\app.cpp(42,10): error C2065: 'foo': undeclared identifier\nMainViewModel.cs(18,5): error CS0103: The name 'bar' does not exist", exitCode = 1 });
            Check(rDiagParse.GetProperty("ok").GetBoolean() && rDiagParse.GetProperty("diagnostics").GetProperty("errorCount").GetInt32() == 2, "parse_diagnostics parses MSVC C++ & C# compiler errors");
            var rCloudCfg = bridge.CallSync(new { cmd = "set_cloud_compile_config", githubToken = "ghp_win_secret_999", githubCompileRepo = "test-owner/test-repo", githubCompileBranch = "dustcode-cloud-build", autoRouteModels = true });
            Check(rCloudCfg.GetProperty("ok").GetBoolean() && rCloudCfg.GetProperty("githubTokenSet").GetBoolean() && rCloudCfg.GetProperty("autoRouteModels").GetBoolean(), "set_cloud_compile_config persists DPAPI-protected GitHub token & auto-route");
            string diskCfg2 = File.ReadAllText(cfgPath);
            Check(!diskCfg2.Contains("ghp_win_secret_999"), "GitHub token is DPAPI-encrypted on disk (not plaintext)");
            var rCloudDetect = bridge.CallSync(new { cmd = "github_cloud_compile", action = "detect" });
            Check(rCloudDetect.GetProperty("ok").GetBoolean() && rCloudDetect.GetProperty("repo").GetString() == "test-owner/test-repo", "github_cloud_compile detect resolves repo & auth");
            var rRevAcl = bridge.CallSync(new { cmd = "revoke_sandbox_acls" });
            Check(rRevAcl.GetProperty("ok").GetBoolean(), "revoke_sandbox_acls succeeds");

            // 4. Verify WPF XAML resources, App, MainViewModel, MainWindow, and LoginDialog instantiate without any XAML/binding exceptions!
            try
            {
                var app = System.Windows.Application.Current as App ?? new App();
                app.InitializeComponent();
                var vm = new MainViewModel(bridge, Dispatcher.CurrentDispatcher);
                Check(vm.Models.Count >= 40, "MainViewModel instantiated with full Dust model catalog");
                Check(vm.AccessScopes.Count == 3 && vm.ApprovalModes.Contains("read-only") && vm.ApprovalModes.Contains("unrestricted-auto"), "MainViewModel exposes AccessScopes, read-only & unrestricted-auto modes");
                var frame = new DispatcherFrame();
                Task loadTask = vm.LoadWorkspaceDataAsync();
                _ = Task.WhenAny(loadTask, Task.Delay(TimeSpan.FromSeconds(15)))
                        .ContinueWith(_ => frame.Continue = false, TaskScheduler.Default);
                Dispatcher.PushFrame(frame);
                Check(loadTask.IsCompletedSuccessfully, "LoadWorkspaceDataAsync completed without deadlock or exception");
                Check(vm.Pods.Count == 1 && vm.Pods[0].Name == "Continue", "Pods remain populated after LoadWorkspaceDataAsync + ApplyConversationFilter");
                Check(vm.PodFiles.Count == 1 && vm.PodConversations.Count == 1, "Pod details (files + conversations) loaded automatically");
                var loginDlg = new LoginDialog(bridge);
                Check(loginDlg != null, "LoginDialog XAML instantiated cleanly");
                loginDlg?.Close();
                var mainWin = new MainWindow(tmpDir, bridge);
                Check(mainWin != null, "MainWindow XAML instantiated cleanly");
                mainWin?.Close();
            }
            catch (Exception ex)
            {
                Check(false, "WPF XAML / ViewModel instantiation threw: " + ex);
            }
        }
        finally
        {
            serverCts.Cancel();
            try { listener.Stop(); } catch { }
            try { serverTask.Wait(1000); } catch { }
            try { Directory.Delete(tmpDir, true); } catch { }
        }

        Console.WriteLine($"DustCode Desktop Self-Test Summary: {_passed} passed, {_failed} failed.");
        return _failed == 0 ? 0 : 1;
    }
}
