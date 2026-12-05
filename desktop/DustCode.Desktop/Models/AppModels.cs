using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Runtime.CompilerServices;

namespace DustCode.Desktop.Models;

public abstract class ObservableObject : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;

    protected bool SetProperty<T>(ref T field, T value, [CallerMemberName] string? name = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value)) return false;
        field = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
        return true;
    }

    protected void RaisePropertyChanged([CallerMemberName] string? name = null)
    {
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
    }
}



public sealed class SandboxPolicyOption
{
    public string Value { get; init; } = "workspace";
    public string Label { get; init; } = "Workspace (No Net)";
    public override string ToString() => Label;
}

public sealed class TodoPlanItem
{
    public string Id { get; init; } = "";
    public string Content { get; init; } = "";
    public string Status { get; init; } = "pending";
    public string Badge => Status == "completed" ? "[DONE]" : (Status == "in_progress" ? "[WIP]" : "[TODO]");
}

public sealed class BackgroundJobItem
{
    public string JobId { get; init; } = "";
    public string Command { get; init; } = "";
    public string SandboxBackend { get; init; } = "";
    public bool Running { get; init; }
    public int ExitCode { get; init; }
    public long TotalBytes { get; init; }
    public string StatusLabel => Running ? "RUNNING" : $"EXIT {ExitCode}";
    public string Summary => $"{JobId} [{StatusLabel}] ({SandboxBackend})  {Command}";
}

public sealed class ProjectInstructionItem
{
    public string Name { get; init; } = "";
    public string Path { get; init; } = "";
    public long Size { get; init; }
    public string Label => $"{Name} ({Size} B)";
}

public sealed class AccessScopeOption
{
    public string Value { get; init; } = "project";
    public string Label { get; init; } = "Project Folder";
    public override string ToString() => Label;
}

public sealed class WorkspaceItem
{
    public string SId { get; init; } = "";
    public string Name { get; init; } = "";
    public string Role { get; init; } = "";
    public string Label => string.IsNullOrEmpty(Role) ? Name : $"{Name} ({Role})";
    public override string ToString() => Label;
}

public sealed class AgentItem
{
    public string SId { get; init; } = "";
    public string Name { get; init; } = "";
    public string Description { get; init; } = "";
    public string Scope { get; init; } = "";
    public string ProviderId { get; init; } = "";
    public string ModelId { get; init; } = "";
    public bool UserFavorite { get; init; }
    public string Label => string.IsNullOrEmpty(ModelId) ? $"@{Name}" : $"@{Name}  ({ModelId})";
    public override string ToString() => Label;
}

public sealed class SpaceItem
{
    public string SId { get; init; } = "";
    public string Name { get; init; } = "";
    public string Kind { get; init; } = "";
    public bool IsRestricted { get; init; }
    public string Label => string.IsNullOrEmpty(SId) ? Name : $"[{Kind}] {Name}";
    public override string ToString() => Label;
}

public sealed class ConversationItem
{
    public string SId { get; init; } = "";
    public string Title { get; init; } = "Untitled conversation";
    public string SpaceId { get; init; } = "";
    public long Updated { get; init; }
    public string Subtitle => string.IsNullOrEmpty(SpaceId) ? SId : $"{SId}  |  Pod";
}

public sealed class WorkspaceToolItem
{
    public string SId { get; init; } = "";
    public string Name { get; init; } = "";
    public string ServerType { get; init; } = "";
    public string Description { get; init; } = "";
    public int ToolCount { get; init; }
    public string Badge => $"{ServerType}  ({ToolCount} tools)";
}

public sealed class ProjectFileItem
{
    public string RelativePath { get; init; } = "";
    public bool IsDir { get; init; }
    public long Size { get; init; }
    public string Icon => IsDir ? "[DIR]" : "FILE";
    public string SizeText => IsDir ? "" : (Size < 1024 ? $"{Size} B" : $"{Size / 1024.0:F1} KB");
}

public sealed class AttachmentItem
{
    public string SId { get; init; } = "";
    public string Filename { get; init; } = "";
    public string ContentType { get; init; } = "";
    public long Size { get; init; }
    public string DisplayLabel => $"{Filename} ({(Size < 1024 ? $"{Size} B" : $"{Size / 1024.0:F1} KB")})";
}

public sealed class ToolActivityItem : ObservableObject
{
    private string _status = "running";
    private string _output = "";
    private string _diff = "";

    public string Kind { get; init; } = "Dust Tool"; // "Dust Tool" or "Local Tool"
    public string ToolName { get; init; } = "";
    public string ServerName { get; init; } = "";
    public string Detail { get; set; } = "";

    public string Status
    {
        get => _status;
        set { if (SetProperty(ref _status, value)) RaisePropertyChanged(nameof(Header)); }
    }

    public string Output
    {
        get => _output;
        set { if (SetProperty(ref _output, value)) RaisePropertyChanged(nameof(HasOutput)); }
    }

    public string Diff
    {
        get => _diff;
        set { if (SetProperty(ref _diff, value)) RaisePropertyChanged(nameof(HasDiff)); }
    }

    public bool HasOutput => !string.IsNullOrWhiteSpace(_output);
    public bool HasDiff => !string.IsNullOrWhiteSpace(_diff);
    public string Header => string.IsNullOrEmpty(ServerName)
        ? $"[{Kind}] {ToolName}  -  {Status}"
        : $"[{Kind}: {ServerName}] {ToolName}  -  {Status}";
}

public sealed class ChatMessageItem : ObservableObject
{
    private string _content = "";
    private string _thoughts = "";
    private string _statusText = "";
    private bool _isStreaming;
    private bool _isError;
    private bool _showThoughts;

    public string Role { get; init; } = "assistant"; // "user", "assistant", "system"
    public string Author { get; init; } = "Dust";
    public string ModelBadge { get; init; } = "";
    public string Timestamp { get; init; } = DateTime.Now.ToString("HH:mm");
    public string MessageId { get; set; } = "";

    public bool IsUser => Role == "user";
    public bool IsAssistant => Role == "assistant";
    public bool IsSystem => Role == "system";

    public string Content
    {
        get => _content;
        set => SetProperty(ref _content, value);
    }

    public string Thoughts
    {
        get => _thoughts;
        set
        {
            if (SetProperty(ref _thoughts, value))
            {
                RaisePropertyChanged(nameof(HasThoughts));
            }
        }
    }

    public bool HasThoughts => !string.IsNullOrWhiteSpace(_thoughts);

    public bool ShowThoughts
    {
        get => _showThoughts;
        set => SetProperty(ref _showThoughts, value);
    }

    public string StatusText
    {
        get => _statusText;
        set
        {
            if (SetProperty(ref _statusText, value))
            {
                RaisePropertyChanged(nameof(HasStatusText));
            }
        }
    }

    public bool HasStatusText => !string.IsNullOrWhiteSpace(_statusText);

    public bool IsStreaming
    {
        get => _isStreaming;
        set => SetProperty(ref _isStreaming, value);
    }

    public bool IsError
    {
        get => _isError;
        set => SetProperty(ref _isError, value);
    }

    private string _feedbackThumb = "";
    private string _tokenSummary = "";

    public string FeedbackThumb
    {
        get => _feedbackThumb;
        set
        {
            if (SetProperty(ref _feedbackThumb, value))
            {
                RaisePropertyChanged(nameof(ThumbUpLabel));
                RaisePropertyChanged(nameof(ThumbDownLabel));
            }
        }
    }

    public string ThumbUpLabel => _feedbackThumb == "up" ? "Liked" : "Like";
    public string ThumbDownLabel => _feedbackThumb == "down" ? "Disliked" : "Dislike";

    public string TokenSummary
    {
        get => _tokenSummary;
        set
        {
            if (SetProperty(ref _tokenSummary, value))
            {
                RaisePropertyChanged(nameof(HasTokenSummary));
            }
        }
    }

    public bool HasTokenSummary => !string.IsNullOrWhiteSpace(_tokenSummary);
    public bool CanGiveFeedback => IsAssistant && !string.IsNullOrEmpty(MessageId);
    public bool CanEditMessage => IsUser && !string.IsNullOrEmpty(MessageId);

    public ObservableCollection<ToolActivityItem> ToolActivities { get; } = new();
    public bool HasToolActivities => ToolActivities.Count > 0;

    public ObservableCollection<GeneratedFileItem> GeneratedFiles { get; } = new();
    public bool HasGeneratedFiles => GeneratedFiles.Count > 0;

    public void NotifyToolsChanged() => RaisePropertyChanged(nameof(HasToolActivities));
    public void NotifyFilesChanged() => RaisePropertyChanged(nameof(HasGeneratedFiles));
}

public sealed class PodFileItem
{
    public string FileName { get; init; } = "";
    public string Path { get; init; } = "";
    public string ContentType { get; init; } = "";
    public string FileId { get; init; } = "";
    public long SizeBytes { get; init; }
    public bool IsDirectory { get; init; }
    public string Icon => IsDirectory ? "[DIR]" : "POD";
    public string SizeText => IsDirectory || SizeBytes <= 0 ? "" : (SizeBytes < 1024 ? $"{SizeBytes} B" : $"{SizeBytes / 1024.0:F1} KB");
}

public sealed class DiffRecord
{
    public string Timestamp { get; init; } = DateTime.Now.ToString("HH:mm:ss");
    public string Source { get; init; } = "";
    public string DiffText { get; init; } = "";
    public string EditedPath { get; init; } = "";
    public string PreviousContent { get; init; } = "";
    public bool HadPreviousFile { get; init; }
    public bool CanRevert => !string.IsNullOrEmpty(EditedPath);
    public string Title => $"{Timestamp}  -  {Source}";
}

public sealed class PendingApprovalItem
{
    public string RequestId { get; init; } = "";
    public bool IsServerAction { get; init; }
    public string Title { get; init; } = "";
    public string Subtitle { get; init; } = "";
    public string Preview { get; init; } = "";
    public string RiskLevel { get; init; } = "safe";
    public bool RequiresExplicitConfirm { get; init; }
    public string Badge => IsServerAction
        ? "DUST WORKSPACE TOOL"
        : (RequiresExplicitConfirm || RiskLevel == "critical" ? "CRITICAL RISK - EXPLICIT CONFIRM" : "LOCAL PC TOOL");
}

public sealed class QuestionChoiceItem : ObservableObject
{
    private bool _isSelected;
    public int Index { get; init; }
    public string Label { get; init; } = "";
    public string Description { get; init; } = "";

    public bool IsSelected
    {
        get => _isSelected;
        set => SetProperty(ref _isSelected, value);
    }
}

public sealed class PendingQuestionItem : ObservableObject
{
    private string _customResponse = "";
    public string RequestId { get; init; } = "";
    public string Question { get; init; } = "";
    public string Context { get; init; } = "";
    public bool MultiSelect { get; init; }
    public ObservableCollection<QuestionChoiceItem> Options { get; } = new();

    public string CustomResponse
    {
        get => _customResponse;
        set => SetProperty(ref _customResponse, value);
    }
}

public sealed class PersonalAuthPromptItem
{
    public string MessageId { get; init; } = "";
    public string ServerName { get; init; } = "";
    public string Provider { get; init; } = "";
    public string ToolName { get; init; } = "";
    public string Message { get; init; } = "";
}


public sealed class GeneratedFileItem
{
    public string FileId { get; init; } = "";
    public string FilePath { get; init; } = "";
    public string Title { get; init; } = "";
    public string ContentType { get; init; } = "";
    public string DisplayLabel => !string.IsNullOrEmpty(Title) ? Title : (!string.IsNullOrEmpty(FilePath) ? FilePath : FileId);
}

public sealed class CreditSeatOption
{
    public string Value { get; init; } = "";
    public string Label { get; init; } = "Not set";
    public double DefaultBudget { get; init; } = 0;
    public override string ToString() => Label;
}

public sealed class ConsumptionModelRow
{
    public string DisplayName { get; init; } = "";
    public string ProviderId { get; init; } = "";
    public double AttributedCredits { get; init; }
    public string Summary => $"{DisplayName} ({ProviderId})  -  {AttributedCredits:F2} cr";
}

public sealed class ConsumptionToolRow
{
    public string Label { get; init; } = "";
    public string ToolName { get; init; } = "";
    public long CallCount { get; init; }
    public double AttributedCredits { get; init; }
    public double DirectCredits { get; init; }
    public string Summary => $"{Label} x{CallCount}  -  {AttributedCredits:F2} cr (direct {DirectCredits:F2})";
}

public sealed class ConsumptionAgentRow
{
    public string Name { get; init; } = "";
    public double BilledCredits { get; init; }
    public double AgentWorkCredits { get; init; }
    public string Summary => $"@{Name}  -  {BilledCredits:F2} cr (work {AgentWorkCredits:F2})";
}

public sealed class AnalyticsUsageRow
{
    public string Name { get; init; } = "";
    public long Messages { get; init; }
    public double Credits { get; init; }
    public string Summary => $"{Name}  -  {Credits:F2} cr ({Messages} msgs)";
}

public sealed class WorkspaceSkillItem
{
    public string SId { get; init; } = "";
    public string Name { get; init; } = "";
    public string Description { get; init; } = "";
    public string Availability { get; init; } = "";
    public string Badge => string.IsNullOrEmpty(Availability) ? SId : $"{Availability}  |  {SId}";
}

public sealed class WorkspaceTriggerItem
{
    public string SId { get; init; } = "";
    public string Name { get; init; } = "";
    public string Kind { get; init; } = "";
    public string Status { get; init; } = "";
    public string Summary => $"{Name} [{Kind}] ({Status})";
}

public sealed class KnowledgeNodeItem
{
    public string NodeId { get; init; } = "";
    public string Title { get; init; } = "";
    public string MimeType { get; init; } = "";
    public string SourceUrl { get; init; } = "";
    public string DataSourceName { get; init; } = "";
    public string SpaceId { get; init; } = "";
    public string Subtitle => string.IsNullOrEmpty(DataSourceName) ? MimeType : $"{DataSourceName}  |  {MimeType}";
}

public sealed class SharingEntryItem
{
    public string Kind { get; init; } = "member"; // owner | member | group | key
    public string Id { get; init; } = "";
    public string Display { get; init; } = "";
    public bool CanRevoke => Kind != "owner";
    public string Badge => Kind.ToUpperInvariant();
}

public sealed class CommandPaletteItem
{
    public string CommandId { get; init; } = "";
    public string Title { get; init; } = "";
    public string Subtitle { get; init; } = "";
    public string Shortcut { get; init; } = "";
}

public sealed class CodeDiagnosticItem
{
    public string File { get; init; } = "";
    public int Line { get; init; }
    public int Column { get; init; }
    public string Code { get; init; } = "";
    public string Severity { get; init; } = "error";
    public string Category { get; init; } = "compile";
    public string Symbol { get; init; } = "";
    public string Message { get; init; } = "";
    public string LikelyCause { get; init; } = "";
    public string SuggestedFix { get; init; } = "";
    public string Location => string.IsNullOrEmpty(File) ? "(build)" : (Line > 0 ? $"{File}:{Line}" : File);
    public string Header => $"[{(string.IsNullOrEmpty(Code) ? Severity.ToUpperInvariant() : $"{Severity.ToUpperInvariant()} {Code}")}] {Location}";
    public bool CanOpenFile => !string.IsNullOrEmpty(File);
}

public sealed class CloudArtifactViewItem
{
    public long Id { get; init; }
    public string Name { get; init; } = "";
    public long SizeBytes { get; init; }
    public string LocalSavedPath { get; init; } = "";
    public string Summary => string.IsNullOrEmpty(LocalSavedPath)
        ? $"{Name} ({SizeBytes:N0} B)"
        : $"{Name} ({SizeBytes:N0} B) -> saved";
}
