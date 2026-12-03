using System.Diagnostics;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using DustCode.Desktop.Models;
using DustCode.Desktop.Native;
using DustCode.Desktop.Services;

namespace DustCode.Desktop.Views;

public partial class LoginDialog : Window
{
    private readonly NativeBridge _bridge;
    private CancellationTokenSource? _pollCts;
    private string _verificationUrl = "";
    private readonly List<WorkspaceItem> _workspaces = new();

    public bool LoginSucceeded { get; private set; }

    public LoginDialog(NativeBridge bridge)
    {
        _bridge = bridge;
        InitializeComponent();
        SourceInitialized += (_, _) => ThemeHelper.ApplyDarkTitleBar(this);
        Closed += (_, _) => _pollCts?.Cancel();
    }

    private async void BtnStartOAuth_Click(object sender, RoutedEventArgs e)
    {
        _pollCts?.Cancel();
        _pollCts = new CancellationTokenSource();
        CancellationToken ct = _pollCts.Token;

        BtnStartOAuth.IsEnabled = false;
        PanelWorkspacePick.Visibility = Visibility.Collapsed;
        TxtStatus.Text = "Requesting Dust.tt login code from WorkOS...";

        try
        {
            JsonElement start = await _bridge.CallAsync(new { cmd = "oauth_start_device" });
            if (!start.TryGetProperty("ok", out var okEl) || !okEl.GetBoolean())
            {
                string err = start.TryGetProperty("error", out var er) ? (er.GetString() ?? "Unknown error") : "OAuth start failed";
                TxtStatus.Text = "Error: " + err;
                BtnStartOAuth.IsEnabled = true;
                return;
            }

            string deviceCode = start.GetProperty("deviceCode").GetString() ?? "";
            string userCode = start.GetProperty("userCode").GetString() ?? "";
            _verificationUrl = start.GetProperty("verificationUriComplete").GetString() ?? "";
            int intervalSec = start.TryGetProperty("interval", out var iv) ? Math.Max(2, iv.GetInt32()) : 5;
            int expiresInSec = start.TryGetProperty("expiresIn", out var ex) ? ex.GetInt32() : 600;

            TxtUserCode.Text = userCode;
            PanelDeviceCode.Visibility = Visibility.Visible;
            TxtOAuthPollStatus.Text = "Browser opened. Complete sign-in to connect automatically...";
            TxtStatus.Text = "Waiting for Dust.tt sign-in confirmation...";

            OpenVerificationBrowser();

            DateTime deadline = DateTime.UtcNow.AddSeconds(expiresInSec);
            while (!ct.IsCancellationRequested && DateTime.UtcNow < deadline)
            {
                await Task.Delay(TimeSpan.FromSeconds(intervalSec), ct);
                JsonElement poll = await _bridge.CallAsync(new { cmd = "oauth_poll_once", deviceCode });
                string status = poll.TryGetProperty("status", out var st) ? (st.GetString() ?? "failed") : "failed";

                if (status == "pending")
                {
                    continue;
                }
                if (status == "slow_down")
                {
                    intervalSec += 5;
                    continue;
                }
                if (status == "success")
                {
                    TxtOAuthPollStatus.Text = "Authenticated! Loading your Dust workspaces...";
                    await FinishOAuthWorkspaceSelectionAsync();
                    return;
                }

                string perr = poll.TryGetProperty("error", out var pe) ? (pe.GetString() ?? "Sign-in failed") : "Sign-in failed";
                TxtOAuthPollStatus.Text = "Failed: " + perr;
                TxtStatus.Text = "Error: " + perr;
                BtnStartOAuth.IsEnabled = true;
                return;
            }

            if (!ct.IsCancellationRequested)
            {
                TxtOAuthPollStatus.Text = "Login code expired. Click Sign in again.";
                BtnStartOAuth.IsEnabled = true;
            }
        }
        catch (OperationCanceledException)
        {
            // Cancelled cleanly.
        }
        catch (Exception ex)
        {
            TxtStatus.Text = "Error: " + ex.Message;
            BtnStartOAuth.IsEnabled = true;
        }
    }

    private async Task FinishOAuthWorkspaceSelectionAsync()
    {
        JsonElement me = await _bridge.CallAsync(new { cmd = "fetch_me" });
        if (!me.TryGetProperty("ok", out var okEl) || !okEl.GetBoolean())
        {
            string err = me.TryGetProperty("error", out var er) ? (er.GetString() ?? "Failed to fetch workspaces") : "Failed to fetch workspaces";
            TxtStatus.Text = "Authenticated, but /api/v1/me failed: " + err;
            BtnStartOAuth.IsEnabled = true;
            return;
        }

        _workspaces.Clear();
        if (me.TryGetProperty("workspaces", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var w in arr.EnumerateArray())
            {
                _workspaces.Add(new WorkspaceItem
                {
                    SId = w.GetProperty("sId").GetString() ?? "",
                    Name = w.GetProperty("name").GetString() ?? "",
                    Role = w.TryGetProperty("role", out var r) ? (r.GetString() ?? "") : "",
                });
            }
        }

        if (_workspaces.Count == 0)
        {
            TxtStatus.Text = "No Dust workspaces found on this account. Create one at dust.tt first.";
            BtnStartOAuth.IsEnabled = true;
            return;
        }

        if (_workspaces.Count == 1)
        {
            await _bridge.CallAsync(new { cmd = "select_workspace", workspaceId = _workspaces[0].SId, workspaceName = _workspaces[0].Name });
            LoginSucceeded = true;
            DialogResult = true;
            Close();
            return;
        }

        string preferredWs = "";
        if (me.TryGetProperty("user", out var uObj) && uObj.TryGetProperty("selectedWorkspace", out var selEl) &&
            selEl.ValueKind == JsonValueKind.String)
        {
            preferredWs = selEl.GetString() ?? "";
        }
        int preferredIdx = _workspaces.FindIndex(w => w.SId == preferredWs);
        CmbWorkspaces.ItemsSource = _workspaces;
        CmbWorkspaces.SelectedIndex = preferredIdx >= 0 ? preferredIdx : 0;
        PanelWorkspacePick.Visibility = Visibility.Visible;
        TxtOAuthPollStatus.Text = "Signed in! Pick a workspace below.";
        TxtStatus.Text = $"Found {_workspaces.Count} workspaces.";
    }

    private async void BtnConfirmWorkspace_Click(object sender, RoutedEventArgs e)
    {
        if (CmbWorkspaces.SelectedItem is not WorkspaceItem ws) return;
        await _bridge.CallAsync(new { cmd = "select_workspace", workspaceId = ws.SId, workspaceName = ws.Name });
        LoginSucceeded = true;
        DialogResult = true;
        Close();
    }

    private async void BtnConnectApiKey_Click(object sender, RoutedEventArgs e)
    {
        string wsId = TxtWorkspaceId.Text.Trim();
        string apiKey = TxtApiKey.Password.Trim();
        string region = (CmbRegion.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "us";
        string customUrl = TxtCustomUrl.Text.Trim();

        if (string.IsNullOrEmpty(wsId) || string.IsNullOrEmpty(apiKey))
        {
            TxtStatus.Text = "Enter both Workspace ID and API Key.";
            return;
        }

        BtnConnectApiKey.IsEnabled = false;
        TxtStatus.Text = "Verifying API key against Dust.tt...";

        try
        {
            await _bridge.CallAsync(new
            {
                cmd = "save_config",
                workspaceId = wsId,
                workspaceName = wsId,
                accessToken = apiKey,
                refreshToken = "",
                tokenExpiresAt = 0,
                authMode = "api_key",
                region,
                customApiUrl = customUrl,
            });

            JsonElement check = await _bridge.CallAsync(new { cmd = "list_agents", view = "all" });
            if (check.TryGetProperty("ok", out var okEl) && okEl.GetBoolean())
            {
                LoginSucceeded = true;
                DialogResult = true;
                Close();
                return;
            }

            string err = check.TryGetProperty("error", out var er) ? (er.GetString() ?? "Verification failed") : "Verification failed";
            TxtStatus.Text = "Verification failed: " + err;
        }
        finally
        {
            BtnConnectApiKey.IsEnabled = true;
        }
    }

    private void BtnCopyCode_Click(object sender, RoutedEventArgs e)
    {
        if (!string.IsNullOrEmpty(TxtUserCode.Text))
        {
            Clipboard.SetText(TxtUserCode.Text);
            TxtStatus.Text = "Code copied to clipboard.";
        }
    }

    private void BtnOpenBrowser_Click(object sender, RoutedEventArgs e)
    {
        OpenVerificationBrowser();
    }

    private void OpenVerificationBrowser()
    {
        if (string.IsNullOrEmpty(_verificationUrl)) return;
        try
        {
            Process.Start(new ProcessStartInfo(_verificationUrl) { UseShellExecute = true });
        }
        catch (Exception ex)
        {
            TxtStatus.Text = "Open manually: " + _verificationUrl + " (" + ex.Message + ")";
        }
    }

    private void BtnClose_Click(object sender, RoutedEventArgs e)
    {
        _pollCts?.Cancel();
        DialogResult = LoginSucceeded;
        Close();
    }
}
