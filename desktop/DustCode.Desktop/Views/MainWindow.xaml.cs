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
        Closed += (_, _) => { if (_ownsBridge) _vm.Dispose(); };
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

    private void BtnClearTerm_Click(object sender, RoutedEventArgs e)
    {
        _vm.TerminalOutput = "";
    }
}
