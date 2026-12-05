using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Microsoft.Win32;
using DustCode.Desktop.Models;
using DustCode.Desktop.Native;
using DustCode.Desktop.Services;
using DustCode.Desktop.ViewModels;

namespace DustCode.Desktop.Views;

public partial class MainWindow : Window
{
    private readonly MainViewModel _vm;

    private readonly bool _ownsBridge;

    public MainWindow(string? initialWorkdir = null, NativeBridge? existingBridge = null)
    {
        InitializeComponent();

        _ownsBridge = existingBridge == null;
        var bridge = existingBridge ?? new NativeBridge(null, initialWorkdir);
        _vm = new MainViewModel(bridge, Dispatcher);
        DataContext = _vm;

        _vm.MessagesUpdated += () =>
        {
            Dispatcher.BeginInvoke(() => ChatScrollViewer.ScrollToEnd());
        };

        SourceInitialized += (_, _) => ThemeHelper.ApplyDarkTitleBar(this);
        Loaded += MainWindow_Loaded;
        PreviewKeyDown += MainWindow_PreviewKeyDown;
        Closed += (_, _) => { if (_ownsBridge) _vm.Dispose(); };
    }

    private async void MainWindow_PreviewKeyDown(object sender, KeyEventArgs e)
    {
        var mods = Keyboard.Modifiers;
        if (e.Key == Key.Escape)
        {
            if (_vm.IsCommandPaletteOpen) { e.Handled = true; _vm.IsCommandPaletteOpen = false; return; }
            if (_vm.IsSharePanelOpen) { e.Handled = true; _vm.IsSharePanelOpen = false; return; }
            if (_vm.IsStreaming) { e.Handled = true; await _vm.CancelTurnAsync(); return; }
        }
        if (mods == ModifierKeys.Control)
        {
            if (e.Key == Key.K)
            {
                e.Handled = true;
                _vm.IsCommandPaletteOpen = !_vm.IsCommandPaletteOpen;
                if (_vm.IsCommandPaletteOpen) Dispatcher.BeginInvoke(() => TxtPaletteFilter.Focus());
            }
            else if (e.Key == Key.N)
            {
                e.Handled = true;
                _vm.StartNewConversation();
            }
            else if (e.Key == Key.O)
            {
                e.Handled = true;
                BtnOpenFolder_Click(this, new RoutedEventArgs());
            }
            else if (e.Key == Key.L)
            {
                e.Handled = true;
                TxtPrompt.Focus();
            }
            else if (e.Key == Key.S && _vm.EditorDirty)
            {
                e.Handled = true;
                await _vm.SaveEditorFileAsync();
            }
        }
        else if (mods == (ModifierKeys.Control | ModifierKeys.Shift))
        {
            if (e.Key == Key.B)
            {
                e.Handled = true;
                BtnToggleWorkbench_Click(this, new RoutedEventArgs());
            }
            else if (e.Key == Key.D)
            {
                e.Handled = true;
                WorkbenchTabs.SelectedIndex = 6;
                await _vm.RefreshMcpDiagnosticsAsync();
            }
        }
    }

    private async void MainWindow_Loaded(object sender, RoutedEventArgs e)
    {
        await _vm.InitializeAsync();
        if (!_vm.IsAuthenticated)
        {
            OpenLoginDialog();
        }
    }

    private async void OpenLoginDialog()
    {
        var dlg = new LoginDialog(_vm.Bridge) { Owner = this };
        bool? ok = dlg.ShowDialog();
        if (ok == true || dlg.LoginSucceeded)
        {
            await _vm.RefreshFromConfigAsync();
        }
    }

    private void BtnAccount_Click(object sender, RoutedEventArgs e) => OpenLoginDialog();

    private async void BtnRefreshWorkspace_Click(object sender, RoutedEventArgs e)
    {
        await _vm.LoadWorkspaceDataAsync();
    }

    private async void BtnSignOut_Click(object sender, RoutedEventArgs e)
    {
        if (MessageBox.Show("Sign out from Dust.tt and clear saved encrypted credentials?", "Sign Out",
                MessageBoxButton.YesNo, MessageBoxImage.Question) == MessageBoxResult.Yes)
        {
            await _vm.LogoutAsync();
        }
    }

    private void BtnNewChat_Click(object sender, RoutedEventArgs e) => _vm.StartNewConversation();

    private async void LstConversations_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (e.AddedItems.Count > 0 && e.AddedItems[0] is ConversationItem conv && conv.SId != _vm.ActiveConversationId)
        {
            await _vm.LoadConversationAsync(conv);
        }
    }

    private async void BtnOpenFolder_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFolderDialog
        {
            Title = "Select Project Workspace Folder",
            InitialDirectory = _vm.ProjectRoot,
        };
        if (dlg.ShowDialog(this) == true && !string.IsNullOrEmpty(dlg.FolderName))
        {
            await _vm.SetProjectFolderAsync(dlg.FolderName);
        }
    }

    private async void BtnReloadFiles_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RefreshProjectTreeAsync();
    }

    private async void LstFiles_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (sender is ListBox lb && lb.SelectedItem is ProjectFileItem file && !file.IsDir)
        {
            await _vm.OpenProjectFileAsync(file.RelativePath);
            WorkbenchTabs.SelectedIndex = 0;
        }
    }

    private async void BtnSend_Click(object sender, RoutedEventArgs e) => await _vm.SendPromptAsync();

    private async void BtnCancel_Click(object sender, RoutedEventArgs e) => await _vm.CancelTurnAsync();

    private async void TxtPrompt_PreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter && (Keyboard.Modifiers & ModifierKeys.Shift) == 0)
        {
            e.Handled = true;
            await _vm.SendPromptAsync();
        }
    }

    private async void BtnAttachFile_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "Attach File to Dust Conversation",
            Multiselect = true,
            InitialDirectory = _vm.ProjectRoot,
        };
        if (dlg.ShowDialog(this) == true)
        {
            foreach (string path in dlg.FileNames)
            {
                await _vm.AttachLocalFileAsync(path);
            }
        }
    }

    private void BtnRemoveAttachment_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is AttachmentItem item)
        {
            _vm.PendingAttachments.Remove(item);
        }
    }

    private void BtnCopyMessage_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string text && !string.IsNullOrEmpty(text))
        {
            Clipboard.SetText(text);
            _vm.StatusBarText = "Message copied to clipboard.";
        }
    }

    private async void BtnApproveOnce_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is PendingApprovalItem item)
        {
            await _vm.RespondApprovalAsync(item, item.IsServerAction ? "approved" : "allow_once");
        }
    }

    private async void BtnApproveAlways_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is PendingApprovalItem item)
        {
            await _vm.RespondApprovalAsync(item, item.IsServerAction ? "always_approved" : "allow_always");
        }
    }

    private async void BtnRejectApproval_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is PendingApprovalItem item)
        {
            await _vm.RespondApprovalAsync(item, item.IsServerAction ? "rejected" : "deny");
        }
    }

    private async void BtnSubmitQuestion_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is PendingQuestionItem item)
        {
            await _vm.SubmitQuestionAnswerAsync(item, cancelled: false);
        }
    }

    private async void BtnCancelQuestion_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is PendingQuestionItem item)
        {
            await _vm.SubmitQuestionAnswerAsync(item, cancelled: true);
        }
    }

    private async void BtnRetryPersonalAuth_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is PersonalAuthPromptItem item)
        {
            await _vm.RetryBlockedMessageAsync(item);
        }
    }

    private void BtnOpenWeb_Click(object sender, RoutedEventArgs e) => _vm.OpenDustInBrowser();

    private void BtnToggleWorkbench_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsWorkbenchVisible = !_vm.IsWorkbenchVisible;
        WorkbenchColumn.Width = _vm.IsWorkbenchVisible ? new GridLength(390) : new GridLength(0);
    }

    private async void ChkAllowOutside_Click(object sender, RoutedEventArgs e)
    {
        await _vm.ToggleAllowOutsideAsync(_vm.AllowOutsideWorkspace);
    }

    private async void BtnSaveFile_Click(object sender, RoutedEventArgs e) => await _vm.SaveEditorFileAsync();

    private async void BtnRunTerm_Click(object sender, RoutedEventArgs e) => await _vm.RunTerminalCommandAsync();

    private async void TxtTermCmd_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter)
        {
            e.Handled = true;
            await _vm.RunTerminalCommandAsync();
        }
    }

    private void BtnSendTermToAi_Click(object sender, RoutedEventArgs e)
    {
        _vm.SendTerminalOutputToAi();
        TxtPrompt.Focus();
    }


    private async void BtnNewPodChat_Click(object sender, RoutedEventArgs e)
    {
        await _vm.StartNewPodChatAsync(_vm.SelectedPod);
    }

    private async void BtnUploadPodFile_Click(object sender, RoutedEventArgs e)
    {
        if (_vm.SelectedPod == null)
        {
            _vm.StatusBarText = "Select a Pod first.";
            return;
        }
        var dlg = new OpenFileDialog
        {
            Title = $"Upload File to Pod '{_vm.SelectedPod.Name}'",
            InitialDirectory = _vm.ProjectRoot,
        };
        if (dlg.ShowDialog(this) == true)
        {
            await _vm.UploadFileToPodAsync(_vm.SelectedPod, dlg.FileName);
        }
    }

    private async void LstPodConversations_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (e.AddedItems.Count > 0 && e.AddedItems[0] is ConversationItem conv && conv.SId != _vm.ActiveConversationId)
        {
            await _vm.LoadConversationAsync(conv);
        }
    }

    private async void LstPodFiles_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (sender is ListBox lb && lb.SelectedItem is PodFileItem pf && !pf.IsDirectory)
        {
            await _vm.OpenPodFileAsync(pf);
            WorkbenchTabs.SelectedIndex = 0;
        }
    }

    private async void BtnRevertDiff_Click(object sender, RoutedEventArgs e)
    {
        if (_vm.SelectedDiff == null || !_vm.SelectedDiff.CanRevert)
        {
            _vm.StatusBarText = "Select a revertible AI edit diff first.";
            return;
        }
        if (MessageBox.Show($"Revert '{_vm.SelectedDiff.EditedPath}' to its state before this edit?",
                "Revert File", MessageBoxButton.YesNo, MessageBoxImage.Question) == MessageBoxResult.Yes)
        {
            await _vm.RevertDiffAsync(_vm.SelectedDiff);
        }
    }

    private void BtnCopyDiff_Click(object sender, RoutedEventArgs e)
    {
        if (!string.IsNullOrEmpty(_vm.SelectedDiff?.DiffText))
        {
            Clipboard.SetText(_vm.SelectedDiff.DiffText);
            _vm.StatusBarText = "Diff copied to clipboard.";
        }
    }

    private async void BtnGitStatus_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RunQuickTerminalCommandAsync("git status -sb");
    }

    private async void BtnGitDiff_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RunQuickTerminalCommandAsync("git diff --stat");
    }


    private async void BtnRefreshPods_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RefreshPodsAsync();
    }

    private async void BtnReconnectMcp_Click(object sender, RoutedEventArgs e)
    {
        await _vm.ReconnectMcpAsync();
    }

    private async void BtnRefreshDiagnostics_Click(object sender, RoutedEventArgs e)
    {
        string summary = await _vm.RefreshMcpDiagnosticsAsync();
        _vm.AppendLog("=== MCP Diagnostics ===\n" + summary);
        _vm.StatusBarText = "MCP diagnostics refreshed.";
    }

    private async void BtnCopyDiagnostics_Click(object sender, RoutedEventArgs e)
    {
        string summary = await _vm.RefreshMcpDiagnosticsAsync();
        Clipboard.SetText(summary);
        _vm.StatusBarText = "MCP diagnostics copied to clipboard.";
    }


    private async void BtnRefreshBgJobs_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RefreshBackgroundJobsAsync();
    }

    private async void BtnStopBgJob_Click(object sender, RoutedEventArgs e)
    {
        await _vm.StopBackgroundJobAsync(_vm.SelectedBackgroundJob);
    }

    private async void BtnClearPlan_Click(object sender, RoutedEventArgs e)
    {
        await _vm.ClearPlanTodosAsync();
    }

    private async void BtnAddAllowedFolder_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFolderDialog
        {
            Title = "Add Allowed Folder for OS Sandbox",
            InitialDirectory = _vm.ProjectRoot,
        };
        if (dlg.ShowDialog(this) == true && !string.IsNullOrEmpty(dlg.FolderName))
        {
            await _vm.AddAllowedFolderAsync(dlg.FolderName);
        }
    }

    private async void BtnRemoveAllowedFolder_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RemoveAllowedFolderAsync(_vm.SelectedAllowedFolder);
    }

    private async void BtnSaveInstructions_Click(object sender, RoutedEventArgs e)
    {
        await _vm.SaveCustomInstructionsAsync();
    }

    private async void BtnOpenDustcodeMd_Click(object sender, RoutedEventArgs e)
    {
        await _vm.CreateOrOpenDustcodeMdAsync();
        WorkbenchTabs.SelectedIndex = 0;
    }

    private async void ChkGitHubAuto_Click(object sender, RoutedEventArgs e)
    {
        await _vm.SaveGitHubAutomationAsync();
    }

    private async void BtnGitHubEnableAll_Click(object sender, RoutedEventArgs e)
    {
        await _vm.SetAllGitHubAutomationAsync(true);
    }

    private async void BtnGitHubDisableAll_Click(object sender, RoutedEventArgs e)
    {
        await _vm.SetAllGitHubAutomationAsync(false);
    }

    private void BtnCopyLogs_Click(object sender, RoutedEventArgs e)
    {
        if (!string.IsNullOrEmpty(_vm.LogsText))
        {
            Clipboard.SetText(_vm.LogsText);
            _vm.StatusBarText = "Logs copied to clipboard.";
        }
    }

    private void BtnClearTerm_Click(object sender, RoutedEventArgs e)
    {
        _vm.TerminalOutput = "";
    }

    private async void ChkSecurityOpt_Click(object sender, RoutedEventArgs e)
    {
        await _vm.SaveSecurityOptionsAsync();
    }

    private async void BtnRunSandboxTest_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RunSandboxSelfTestAsync();
    }

    private async void BtnRevokeAcls_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RevokeSandboxAclsAsync();
    }

    private async void BtnRefreshAudit_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RefreshAuditLogAsync();
    }

    private async void BtnRefreshGitDiff_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RefreshGitDiffAsync();
    }

    private void ChkUnrestrictedAuto_Click(object sender, RoutedEventArgs e)
    {
        if (!_vm.IsUnrestrictedAuto)
        {
            if (MessageBox.Show(
                    "Enable Unrestricted Auto Mode (Zero Approval Prompts)?\n\n" +
                    "DustCode will execute all local file edits, patches, commands, builds, Git operations, and workspace tools automatically without asking for approval.\n\n" +
                    "Continuous audit logging, secret redaction, and Esc/Cancel remain active (no forced command timeouts).",
                    "Enable Unrestricted Auto Mode",
                    MessageBoxButton.YesNo,
                    MessageBoxImage.Warning) == MessageBoxResult.Yes)
            {
                _vm.ApprovalMode = "unrestricted-auto";
            }
        }
        else
        {
            _vm.ApprovalMode = "suggest";
        }
    }

    private async void BtnSearchKnowledge_Click(object sender, RoutedEventArgs e)
    {
        await _vm.SearchWorkspaceAsync();
    }

    private async void TxtKnowledgeQuery_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter)
        {
            e.Handled = true;
            await _vm.SearchWorkspaceAsync();
        }
    }

    private void LstKnowledge_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (sender is ListBox lb && lb.SelectedItem is KnowledgeNodeItem node)
        {
            _vm.InsertKnowledgeReference(node);
            TxtPrompt.Focus();
        }
    }

    private async void BtnRefreshSkills_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RefreshSkillsAndTriggersAsync();
    }

    private void LstSkills_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (sender is ListBox lb && lb.SelectedItem is WorkspaceSkillItem sk)
        {
            _vm.InsertSkillIntoPrompt(sk);
            TxtPrompt.Focus();
        }
    }

    private async void BtnOpenCreditsTab_Click(object sender, RoutedEventArgs e)
    {
        if (!_vm.IsWorkbenchVisible)
        {
            _vm.IsWorkbenchVisible = true;
            WorkbenchColumn.Width = new GridLength(390);
        }
        WorkbenchTabs.SelectedIndex = 4;
        await _vm.RefreshConversationConsumptionAsync();
        await _vm.RefreshCreditsAndAnalyticsAsync();
    }

    private void BtnOpenCreditsWeb_Click(object sender, RoutedEventArgs e) => _vm.OpenDustCreditsInBrowser();

    private async void BtnSaveCreditBudget_Click(object sender, RoutedEventArgs e) => await _vm.SaveCreditBudgetAsync();

    private async void BtnRefreshCredits_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RefreshConversationConsumptionAsync();
        await _vm.RefreshCreditsAndAnalyticsAsync();
    }

    private void BtnOpenPalette_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsCommandPaletteOpen = true;
        Dispatcher.BeginInvoke(() => TxtPaletteFilter.Focus());
    }

    private void BtnClosePalette_Click(object sender, RoutedEventArgs e) => _vm.IsCommandPaletteOpen = false;

    private async void TxtPaletteFilter_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter && _vm.FilteredPaletteCommands.Count > 0)
        {
            e.Handled = true;
            await _vm.ExecutePaletteCommandAsync(_vm.FilteredPaletteCommands[0]);
        }
    }

    private async void LstPalette_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (LstPalette.SelectedItem is CommandPaletteItem item)
        {
            await _vm.ExecutePaletteCommandAsync(item);
        }
    }

    private async void BtnRenameConv_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_vm.ActiveConversationId))
        {
            _vm.StatusBarText = "Start or open a conversation before renaming.";
            return;
        }
        string? next = PromptInputDialog("Rename Conversation", "Enter a new title for this Dust conversation:", _vm.ActiveConversationTitle);
        if (!string.IsNullOrWhiteSpace(next))
        {
            await _vm.RenameConversationAsync(next);
        }
    }

    private async void BtnToggleShare_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsSharePanelOpen = !_vm.IsSharePanelOpen;
        if (_vm.IsSharePanelOpen) await _vm.RefreshSharingAsync();
    }

    private void BtnCloseShare_Click(object sender, RoutedEventArgs e) => _vm.IsSharePanelOpen = false;

    private async void BtnAddShare_Click(object sender, RoutedEventArgs e)
    {
        await _vm.ShareConversationAsync(_vm.ShareTargetInput, _vm.ShareTargetIsGroup, "write");
    }

    private async void BtnRevokeShare_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is SharingEntryItem entry)
        {
            await _vm.RevokeSharingEntryAsync(entry);
        }
    }

    private async void BtnBranchConv_Click(object sender, RoutedEventArgs e)
    {
        await _vm.BranchConversationFromAsync(null);
        TxtPrompt.Focus();
    }

    private async void BtnBranchFromMsg_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is ChatMessageItem msg)
        {
            await _vm.BranchConversationFromAsync(msg);
            TxtPrompt.Focus();
        }
    }

    private async void BtnExportConv_Click(object sender, RoutedEventArgs e)
    {
        await _vm.ExportConversationAsync("markdown");
        WorkbenchTabs.SelectedIndex = 0;
    }

    private async void BtnThumbUp_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is ChatMessageItem msg)
        {
            await _vm.SubmitMessageFeedbackAsync(msg, "up");
        }
    }

    private async void BtnThumbDown_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is ChatMessageItem msg)
        {
            await _vm.SubmitMessageFeedbackAsync(msg, "down");
        }
    }

    private async void BtnEditUserMsg_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is ChatMessageItem msg)
        {
            string? edited = PromptInputDialog("Edit Sent Message", "Edit message text and re-run on Dust.tt:", msg.Content);
            if (!string.IsNullOrWhiteSpace(edited) && edited != msg.Content)
            {
                await _vm.EditUserMessageAsync(msg, edited);
            }
        }
    }

    private async void BtnOpenGeneratedFile_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is GeneratedFileItem gf)
        {
            await _vm.OpenGeneratedFileAsync(gf);
            WorkbenchTabs.SelectedIndex = 0;
        }
    }

    private void BtnQuickChip_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string prompt)
        {
            _vm.PromptText = prompt;
            TxtPrompt.Focus();
            TxtPrompt.CaretIndex = prompt.Length;
        }
    }

    private async void BtnSelectEditorTab_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string path && !string.IsNullOrEmpty(path) && !path.StartsWith("[Dust]", StringComparison.Ordinal))
        {
            await _vm.OpenProjectFileAsync(path);
        }
    }

    private void BtnCloseEditorTab_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string path)
        {
            _vm.CloseEditorTab(path);
        }
    }

    private void BtnOpenChecksTab_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsWorkbenchVisible = true;
        WorkbenchColumn.Width = new GridLength(430);
        WorkbenchTabs.SelectedIndex = 3; // Checks tab
    }

    private async void BtnVerifyProject_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsWorkbenchVisible = true;
        WorkbenchColumn.Width = new GridLength(430);
        WorkbenchTabs.SelectedIndex = 3;
        await _vm.VerifyProjectLocallyAsync(false);
    }

    private async void BtnGitHubCloudCompile_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsWorkbenchVisible = true;
        WorkbenchColumn.Width = new GridLength(430);
        WorkbenchTabs.SelectedIndex = 3;
        await _vm.RunGitHubCloudCompileAsync("sync_and_compile", downloadArtifacts: false);
    }

    private async void BtnDownloadCloudArtifacts_Click(object sender, RoutedEventArgs e)
    {
        await _vm.RunGitHubCloudCompileAsync("download_artifact", downloadArtifacts: true);
    }

    private void BtnOpenCloudRun_Click(object sender, RoutedEventArgs e)
    {
        _vm.OpenCloudRunInBrowser();
    }

    private async void BtnAnalyzeProject_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsWorkbenchVisible = true;
        WorkbenchColumn.Width = new GridLength(430);
        WorkbenchTabs.SelectedIndex = 3;
        await _vm.AnalyzeProjectAsync();
    }

    private async void BtnRollbackTurn_Click(object sender, RoutedEventArgs e)
    {
        if (MessageBox.Show(
                "Atomically roll back all file modifications made in the latest edit transaction?",
                "Rollback Last Turn",
                MessageBoxButton.YesNo,
                MessageBoxImage.Question) == MessageBoxResult.Yes)
        {
            await _vm.RollbackLastTurnAsync();
        }
    }

    private void BtnFixErrorsWithAi_Click(object sender, RoutedEventArgs e)
    {
        _vm.SendDiagnosticsToAgentPrompt();
        TxtPrompt.Focus();
        TxtPrompt.CaretIndex = _vm.PromptText.Length;
    }

    private async void BtnOpenDiagnostic_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is CodeDiagnosticItem diag && !string.IsNullOrEmpty(diag.File))
        {
            await _vm.OpenProjectFileAsync(diag.File);
            _vm.IsWorkbenchVisible = true;
            WorkbenchColumn.Width = new GridLength(430);
            WorkbenchTabs.SelectedIndex = 0; // Editor tab
            if (diag.Line > 0 && TxtCodeEditor != null)
            {
                string text = _vm.EditorContent ?? "";
                int targetLine = Math.Max(1, diag.Line);
                int idx = 0;
                int curLine = 1;
                while (curLine < targetLine && idx < text.Length)
                {
                    int nl = text.IndexOf('\n', idx);
                    if (nl < 0) break;
                    idx = nl + 1;
                    curLine++;
                }
                int lineEnd = text.IndexOf('\n', idx);
                if (lineEnd < 0) lineEnd = text.Length;
                TxtCodeEditor.Focus();
                TxtCodeEditor.Select(idx, Math.Max(0, lineEnd - idx));
                TxtCodeEditor.ScrollToLine(Math.Max(0, targetLine - 1));
            }
        }
    }

    private async void BtnSaveCloudConfig_Click(object sender, RoutedEventArgs e)
    {
        string tok = PwdGitHubToken.Password;
        await _vm.SaveCloudCompileConfigAsync(string.IsNullOrWhiteSpace(tok) ? null : tok.Trim(), clearToken: false);
        if (!string.IsNullOrWhiteSpace(tok)) PwdGitHubToken.Clear();
    }

    private async void BtnClearGitHubToken_Click(object sender, RoutedEventArgs e)
    {
        PwdGitHubToken.Clear();
        await _vm.SaveCloudCompileConfigAsync(null, clearToken: true);
    }

    private async void BtnDetectCloudCompile_Click(object sender, RoutedEventArgs e)
    {
        _vm.IsWorkbenchVisible = true;
        WorkbenchColumn.Width = new GridLength(430);
        WorkbenchTabs.SelectedIndex = 3;
        await _vm.RunGitHubCloudCompileAsync("detect", downloadArtifacts: false);
    }

    private string? PromptInputDialog(string title, string label, string initialValue)
    {
        var dlg = new Window
        {
            Title = title,
            Width = 460,
            Height = 200,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = this,
            ResizeMode = ResizeMode.NoResize,
            Background = (System.Windows.Media.Brush)FindResource("BgPanel"),
            Foreground = (System.Windows.Media.Brush)FindResource("TextPrimary"),
        };
        var panel = new StackPanel { Margin = new Thickness(16) };
        panel.Children.Add(new TextBlock { Text = label, Margin = new Thickness(0, 0, 0, 8), FontSize = 12 });
        var tb = new TextBox
        {
            Text = initialValue,
            Style = (Style)FindResource("DarkTextBox"),
            AcceptsReturn = false,
            Margin = new Thickness(0, 0, 0, 12),
        };
        panel.Children.Add(tb);
        var row = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right };
        var okBtn = new Button { Content = "OK", Style = (Style)FindResource("PrimaryButton"), Width = 80, Margin = new Thickness(0, 0, 8, 0), IsDefault = true };
        var cancelBtn = new Button { Content = "Cancel", Style = (Style)FindResource("SecondaryButton"), Width = 80, IsCancel = true };
        string? result = null;
        okBtn.Click += (_, _) => { result = tb.Text; dlg.DialogResult = true; };
        row.Children.Add(okBtn);
        row.Children.Add(cancelBtn);
        panel.Children.Add(row);
        dlg.Content = panel;
        dlg.Loaded += (_, _) => { tb.Focus(); tb.SelectAll(); };
        return dlg.ShowDialog() == true ? result : null;
    }
}
