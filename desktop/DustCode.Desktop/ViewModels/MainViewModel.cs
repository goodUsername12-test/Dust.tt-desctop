using System.Collections.ObjectModel;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Threading;
using DustCode.Desktop.Models;
using DustCode.Desktop.Native;

namespace DustCode.Desktop.ViewModels;

public sealed class MainViewModel : ObservableObject, IDisposable
{
    private readonly NativeBridge _bridge;
    private readonly Dispatcher _dispatcher;

    private bool _isAuthenticated;
    private bool _isStreaming;
    private bool _isMcpActive;
    private bool _isWorkbenchVisible = true;
    private bool _showThoughtsByDefault = true;
    private bool _allowOutsideWorkspace;
    private bool _isTerminalRunning;
    private bool _editorDirty;
    private bool _suppressSelectionSideEffects;

    private string _authModeLabel = "Not signed in";
    private string _userDisplayName = "Not signed in";
    private string _userEmail = "";
    private string _regionLabel = "US (dust.tt)";
    private string _apiBaseUrl = "https://dust.tt";
    private string _mcpStatusText = "Local Bridge: Idle";
    private string _mcpState = "disconnected";
    private string _mcpDiagnosticsSummary = "No MCP traffic yet.";
    private string _accessScopeLabel = "Project Folder";
    private AccessScopeOption? _selectedAccessScope;
    private SandboxPolicyOption? _selectedSandboxPolicy;
    private string _sandboxStatusText = "Windows AppContainer OS Sandbox";
    private string _resolvedReasoningText = "Reasoning: Default";
    private string _customSystemInstructions = "";
    private bool _autoLoadProjectInstructions = true;
    private bool _redactSecrets = true;
    private bool _protectGitInternals = true;
    private string _sandboxSelfTestResult = "Click 'Run Sandbox Test' to verify live OS kernel isolation on this PC.";
    private string _logFilterText = "";
    private readonly List<string> _logLines = new();
    private bool _gitHubAutoEnabled;
    private bool _gitHubAutoRead;
    private bool _gitHubAutoIssues;
    private bool _gitHubAutoPrs;
    private bool _gitHubAutoWorkflows;
    private bool _gitHubAllowLocalCli;
    private string? _selectedAllowedFolder;
    private BackgroundJobItem? _selectedBackgroundJob;
    private string _statusBarText = "Ready";
    private string _activeConversationId = "";
    private string _activeConversationTitle = "New conversation";
    private string _promptText = "";
    private string _projectRoot = "";
    private string _fileFilterText = "";
    private string _conversationFilterText = "";
    private string _approvalMode = "suggest";
    private string _selectedFilePath = "";
    private string _editorContent = "";
    private string _terminalCommand = "";
    private string _terminalOutput = "";
    private string _logsText = "";
    private string _customModelProvider = "";
    private string _customModelId = "";

    private WorkspaceItem? _selectedWorkspace;
    private AgentItem? _selectedAgent;
    private ModelOption? _selectedModel;
    private ReasoningEffortOption? _selectedReasoningEffort;
    private SpaceItem? _selectedSpace;
    private SpaceItem? _selectedPod;
    private string _podStatusText = "No Pods loaded yet.";
    private string _selectedPodDescription = "";
    private ConversationItem? _selectedConversation;
    private DiffRecord? _selectedDiff;
    private ChatMessageItem? _activeAssistantMsg;

    private readonly List<ProjectFileItem> _allProjectFiles = new();
    private readonly List<ConversationItem> _allConversations = new();

    public event Action? MessagesUpdated;

    public NativeBridge Bridge => _bridge;

    public ObservableCollection<WorkspaceItem> Workspaces { get; } = new();
    public ObservableCollection<AgentItem> Agents { get; } = new();
    public ObservableCollection<ModelOption> Models { get; } = new();
    public ObservableCollection<ReasoningEffortOption> ReasoningEfforts { get; } = new();
    public ObservableCollection<SpaceItem> Spaces { get; } = new();
    public ObservableCollection<SpaceItem> Pods { get; } = new();
    public ObservableCollection<ConversationItem> PodConversations { get; } = new();
    public ObservableCollection<PodFileItem> PodFiles { get; } = new();
    public ObservableCollection<ConversationItem> Conversations { get; } = new();
    public ObservableCollection<WorkspaceToolItem> WorkspaceTools { get; } = new();
    public ObservableCollection<ProjectFileItem> ProjectFiles { get; } = new();
    public ObservableCollection<ChatMessageItem> Messages { get; } = new();
    public ObservableCollection<AttachmentItem> PendingAttachments { get; } = new();
    public ObservableCollection<DiffRecord> SessionDiffs { get; } = new();
    public ObservableCollection<PendingApprovalItem> PendingApprovals { get; } = new();
    public ObservableCollection<PendingQuestionItem> PendingQuestions { get; } = new();
    public ObservableCollection<PersonalAuthPromptItem> PendingPersonalAuths { get; } = new();
    public ObservableCollection<string> AllowedFolders { get; } = new();
    public ObservableCollection<ProjectInstructionItem> ProjectInstructionFiles { get; } = new();
    public ObservableCollection<TodoPlanItem> PlanTodos { get; } = new();
    public ObservableCollection<BackgroundJobItem> BackgroundJobs { get; } = new();
    public ObservableCollection<string> OpenEditorTabs { get; } = new();
    public ObservableCollection<WorkspaceSkillItem> WorkspaceSkills { get; } = new();
    public ObservableCollection<WorkspaceTriggerItem> WorkspaceTriggers { get; } = new();
    public ObservableCollection<KnowledgeNodeItem> KnowledgeResults { get; } = new();
    public ObservableCollection<SharingEntryItem> SharingEntries { get; } = new();
    public ObservableCollection<ConsumptionModelRow> ConsumptionModels { get; } = new();
    public ObservableCollection<ConsumptionToolRow> ConsumptionTools { get; } = new();
    public ObservableCollection<ConsumptionAgentRow> ConsumptionAgents { get; } = new();
    public ObservableCollection<AnalyticsUsageRow> TopAnalyticsAgents { get; } = new();
    public ObservableCollection<AnalyticsUsageRow> TopAnalyticsUsers { get; } = new();
    public ObservableCollection<CreditSeatOption> CreditSeatOptions { get; } = new()
    {
        new CreditSeatOption { Value = "", Label = "Not set (API only)", DefaultBudget = 0 },
        new CreditSeatOption { Value = "free", Label = "Free Seat (500 cr)", DefaultBudget = 500 },
        new CreditSeatOption { Value = "pro", Label = "Pro Seat (8,000 cr/mo)", DefaultBudget = 8000 },
        new CreditSeatOption { Value = "max", Label = "Max Seat (40,000 cr/mo)", DefaultBudget = 40000 },
        new CreditSeatOption { Value = "custom", Label = "Custom Credit Budget", DefaultBudget = 10000 },
    };
    public ObservableCollection<CommandPaletteItem> FilteredPaletteCommands { get; } = new();
    public ObservableCollection<CodeDiagnosticItem> Diagnostics { get; } = new();
    public ObservableCollection<CloudArtifactViewItem> CloudArtifacts { get; } = new();
    private readonly List<CommandPaletteItem> _allPaletteCommands = new();

    private double _conversationBilledCredits;
    private double _conversationAgentWorkCredits;
    private double _conversationToolCredits;
    private double _sessionCreditsAccumulated;
    private double _apiRemainingCredits = -1;
    private double _apiTotalCredits = -1;
    private double _creditMonthlyBudget;
    private double _creditRemainingOverride = -1;
    private string _creditBudgetInput = "";
    private string _creditRemainingInput = "";
    private CreditSeatOption? _selectedCreditSeat;
    private string _creditsBalanceNote = "Refresh credits to query Dust.tt billing & workspace analytics.";
    private string _workspaceAnalyticsNote = "";
    private double _workspace30dCredits;
    private long _sessionPromptTokensEst;
    private long _sessionOutputTokensEst;
    private long _sessionReasoningTokensEst;
    private long _turnPromptTokensEst;
    private long _turnOutputTokensEst;
    private long _turnReasoningTokensEst;

    private string _knowledgeSearchQuery = "";
    private string _knowledgeStatusText = "Search Dust workspace data sources, Notion, Drive, Slack, GitHub & Pods.";
    private bool _isSharePanelOpen;
    private string _sharingSummary = "Open a conversation to inspect sharing.";
    private string _shareTargetInput = "";
    private bool _shareTargetIsGroup;
    private bool _isCommandPaletteOpen;
    private string _commandPaletteFilter = "";
    private string _codingPhase = "idle";
    private bool _verifCodeChanged;
    private string _verifBuildStatus = "Not run";
    private string _verifFocusedTests = "Not run";
    private string _verifFullTests = "Not run";
    private string _verifStaticCheck = "Not run";
    private string _verifCloudBuild = "Not run";
    private string _verifFailureLayer = "none";
    private string _verifLoopWarning = "";
    private int _diagErrorCount;
    private int _diagWarningCount;
    private int _diagTestFailureCount;
    private string _repoAnalysisSummary = "Click 'Analyze Repo' to index languages, build systems, local compilers, GitHub workflows, and top symbols.";
    private bool _localCompilerMissing;
    private string _cloudCompileOutput = "";
    private string _cloudLastRunUrl = "";
    private bool _githubTokenSet;
    private string _githubCompileRepo = "";
    private string _githubCompileBranch = "dustcode-cloud-build";
    private string _githubCompileWorkflow = "";
    private bool _autoRouteModels;

    public List<string> ApprovalModes { get; } = new() { "read-only", "suggest", "auto-edit", "full-auto", "unrestricted-auto" };
    public List<AccessScopeOption> AccessScopes { get; } = new()
    {
        new AccessScopeOption { Value = "project", Label = "Project Folder" },
        new AccessScopeOption { Value = "drive", Label = "Whole Drive" },
        new AccessScopeOption { Value = "full_pc", Label = "Full PC (All Drives)" },
    };
    public List<SandboxPolicyOption> SandboxPolicies { get; } = new()
    {
        new SandboxPolicyOption { Value = "read-only", Label = "Read-Only (No Net)" },
        new SandboxPolicyOption { Value = "workspace", Label = "Workspace (No Net)" },
        new SandboxPolicyOption { Value = "workspace-net", Label = "Workspace + Net" },
        new SandboxPolicyOption { Value = "full-access", Label = "Off (Full PC)" },
    };

    public bool IsAuthenticated { get => _isAuthenticated; set => SetProperty(ref _isAuthenticated, value); }
    public bool IsStreaming { get => _isStreaming; set => SetProperty(ref _isStreaming, value); }
    public bool IsMcpActive { get => _isMcpActive; set => SetProperty(ref _isMcpActive, value); }
    public bool IsWorkbenchVisible { get => _isWorkbenchVisible; set => SetProperty(ref _isWorkbenchVisible, value); }
    public bool ShowThoughtsByDefault { get => _showThoughtsByDefault; set => SetProperty(ref _showThoughtsByDefault, value); }
    public bool AllowOutsideWorkspace { get => _allowOutsideWorkspace; set => SetProperty(ref _allowOutsideWorkspace, value); }
    public bool IsTerminalRunning { get => _isTerminalRunning; set => SetProperty(ref _isTerminalRunning, value); }
    public bool EditorDirty { get => _editorDirty; set => SetProperty(ref _editorDirty, value); }

    public string AuthModeLabel { get => _authModeLabel; set => SetProperty(ref _authModeLabel, value); }
    public string UserDisplayName { get => _userDisplayName; set => SetProperty(ref _userDisplayName, value); }
    public string UserEmail { get => _userEmail; set => SetProperty(ref _userEmail, value); }
    public string RegionLabel { get => _regionLabel; set => SetProperty(ref _regionLabel, value); }
    public string ApiBaseUrl { get => _apiBaseUrl; set => SetProperty(ref _apiBaseUrl, value); }
    public string McpStatusText { get => _mcpStatusText; set => SetProperty(ref _mcpStatusText, value); }
    public string McpState { get => _mcpState; set => SetProperty(ref _mcpState, value); }
    public string McpDiagnosticsSummary { get => _mcpDiagnosticsSummary; set => SetProperty(ref _mcpDiagnosticsSummary, value); }
    public string AccessScopeLabel { get => _accessScopeLabel; set => SetProperty(ref _accessScopeLabel, value); }
    public AccessScopeOption? SelectedAccessScope
    {
        get => _selectedAccessScope;
        set
        {
            if (SetProperty(ref _selectedAccessScope, value) && !_suppressSelectionSideEffects && value != null)
            {
                _ = SetFilesystemScopeAsync(value.Value);
            }
        }
    }

    public string SandboxStatusText { get => _sandboxStatusText; set => SetProperty(ref _sandboxStatusText, value); }
    public string ResolvedReasoningText { get => _resolvedReasoningText; set => SetProperty(ref _resolvedReasoningText, value); }
    public string CustomSystemInstructions { get => _customSystemInstructions; set => SetProperty(ref _customSystemInstructions, value); }
    public bool AutoLoadProjectInstructions { get => _autoLoadProjectInstructions; set => SetProperty(ref _autoLoadProjectInstructions, value); }
    public bool RedactSecrets { get => _redactSecrets; set => SetProperty(ref _redactSecrets, value); }
    public bool ProtectGitInternals { get => _protectGitInternals; set => SetProperty(ref _protectGitInternals, value); }
    public string SandboxSelfTestResult { get => _sandboxSelfTestResult; set => SetProperty(ref _sandboxSelfTestResult, value); }
    public string LogFilterText
    {
        get => _logFilterText;
        set
        {
            if (SetProperty(ref _logFilterText, value))
            {
                RaisePropertyChanged(nameof(FilteredLogsText));
            }
        }
    }
    public string FilteredLogsText
    {
        get
        {
            if (string.IsNullOrWhiteSpace(_logFilterText)) return _logsText;
            var sb = new StringBuilder();
            foreach (var l in _logLines)
            {
                if (l.Contains(_logFilterText, StringComparison.OrdinalIgnoreCase))
                {
                    sb.AppendLine(l);
                }
            }
            return sb.ToString();
        }
    }
    public bool GitHubAutoEnabled { get => _gitHubAutoEnabled; set => SetProperty(ref _gitHubAutoEnabled, value); }
    public bool GitHubAutoRead { get => _gitHubAutoRead; set => SetProperty(ref _gitHubAutoRead, value); }
    public bool GitHubAutoIssues { get => _gitHubAutoIssues; set => SetProperty(ref _gitHubAutoIssues, value); }
    public bool GitHubAutoPrs { get => _gitHubAutoPrs; set => SetProperty(ref _gitHubAutoPrs, value); }
    public bool GitHubAutoWorkflows { get => _gitHubAutoWorkflows; set => SetProperty(ref _gitHubAutoWorkflows, value); }
    public bool GitHubAllowLocalCli { get => _gitHubAllowLocalCli; set => SetProperty(ref _gitHubAllowLocalCli, value); }
    public string? SelectedAllowedFolder { get => _selectedAllowedFolder; set => SetProperty(ref _selectedAllowedFolder, value); }
    public BackgroundJobItem? SelectedBackgroundJob { get => _selectedBackgroundJob; set => SetProperty(ref _selectedBackgroundJob, value); }

    public SandboxPolicyOption? SelectedSandboxPolicy
    {
        get => _selectedSandboxPolicy;
        set
        {
            if (SetProperty(ref _selectedSandboxPolicy, value) && !_suppressSelectionSideEffects && value != null)
            {
                _ = SetSandboxPolicyAsync(value.Value);
            }
        }
    }
    public string StatusBarText { get => _statusBarText; set => SetProperty(ref _statusBarText, value); }
    public string ActiveConversationId { get => _activeConversationId; set => SetProperty(ref _activeConversationId, value); }
    public string ActiveConversationTitle { get => _activeConversationTitle; set => SetProperty(ref _activeConversationTitle, value); }
    public string PromptText { get => _promptText; set => SetProperty(ref _promptText, value); }
    public string ProjectRoot { get => _projectRoot; set => SetProperty(ref _projectRoot, value); }
    public string SelectedFilePath { get => _selectedFilePath; set => SetProperty(ref _selectedFilePath, value); }
    public string TerminalCommand { get => _terminalCommand; set => SetProperty(ref _terminalCommand, value); }
    public string TerminalOutput { get => _terminalOutput; set => SetProperty(ref _terminalOutput, value); }
    public string LogsText { get => _logsText; set => SetProperty(ref _logsText, value); }
    public string CustomModelProvider { get => _customModelProvider; set => SetProperty(ref _customModelProvider, value); }
    public string CustomModelId { get => _customModelId; set => SetProperty(ref _customModelId, value); }

    public string EditorContent
    {
        get => _editorContent;
        set
        {
            if (SetProperty(ref _editorContent, value) && !string.IsNullOrEmpty(_selectedFilePath))
            {
                EditorDirty = true;
            }
        }
    }

    public string FileFilterText
    {
        get => _fileFilterText;
        set
        {
            if (SetProperty(ref _fileFilterText, value))
            {
                ApplyFileFilter();
            }
        }
    }

    public string ConversationFilterText
    {
        get => _conversationFilterText;
        set
        {
            if (SetProperty(ref _conversationFilterText, value))
            {
                ApplyConversationFilter();
            }
        }
    }

    public bool IsUnrestrictedAuto => string.Equals(_approvalMode, "unrestricted-auto", StringComparison.OrdinalIgnoreCase);

    public string AutonomyBadgeText => _approvalMode switch
    {
        "unrestricted-auto" => "ZERO-PROMPT AUTO",
        "full-auto" => "FULL AUTO",
        "auto-edit" => "AUTO-EDIT",
        "read-only" => "PLAN / READ-ONLY",
        _ => "SUGGEST",
    };

    public double ConversationBilledCredits
    {
        get => _conversationBilledCredits;
        private set { if (SetProperty(ref _conversationBilledCredits, value)) NotifyCreditComputed(); }
    }
    public double ConversationAgentWorkCredits { get => _conversationAgentWorkCredits; private set => SetProperty(ref _conversationAgentWorkCredits, value); }
    public double ConversationToolCredits { get => _conversationToolCredits; private set => SetProperty(ref _conversationToolCredits, value); }
    public double Workspace30dCredits { get => _workspace30dCredits; private set => SetProperty(ref _workspace30dCredits, value); }
    public string CreditsBalanceNote { get => _creditsBalanceNote; private set => SetProperty(ref _creditsBalanceNote, value); }
    public string WorkspaceAnalyticsNote { get => _workspaceAnalyticsNote; private set => SetProperty(ref _workspaceAnalyticsNote, value); }

    public long SessionPromptTokensEst { get => _sessionPromptTokensEst; private set { if (SetProperty(ref _sessionPromptTokensEst, value)) NotifyCreditComputed(); } }
    public long SessionOutputTokensEst { get => _sessionOutputTokensEst; private set { if (SetProperty(ref _sessionOutputTokensEst, value)) NotifyCreditComputed(); } }
    public long SessionReasoningTokensEst { get => _sessionReasoningTokensEst; private set { if (SetProperty(ref _sessionReasoningTokensEst, value)) NotifyCreditComputed(); } }
    public long SessionTotalTokensEst => _sessionPromptTokensEst + _sessionOutputTokensEst + _sessionReasoningTokensEst;

    public CreditSeatOption? SelectedCreditSeat
    {
        get => _selectedCreditSeat;
        set
        {
            if (SetProperty(ref _selectedCreditSeat, value) && value != null && !_suppressSelectionSideEffects)
            {
                if (value.DefaultBudget > 0 && value.Value != "custom")
                {
                    _creditMonthlyBudget = value.DefaultBudget;
                    CreditBudgetInput = value.DefaultBudget.ToString("0");
                }
                NotifyCreditComputed();
            }
        }
    }

    public string CreditBudgetInput { get => _creditBudgetInput; set => SetProperty(ref _creditBudgetInput, value); }
    public string CreditRemainingInput { get => _creditRemainingInput; set => SetProperty(ref _creditRemainingInput, value); }

    public double EffectiveBudgetCredits =>
        _apiTotalCredits > 0 ? _apiTotalCredits : (_creditMonthlyBudget > 0 ? _creditMonthlyBudget : (_selectedCreditSeat?.DefaultBudget ?? 0));

    public double EffectiveRemainingCredits
    {
        get
        {
            if (_apiRemainingCredits >= 0) return Math.Max(0, _apiRemainingCredits);
            if (_creditRemainingOverride >= 0) return Math.Max(0, _creditRemainingOverride - _sessionCreditsAccumulated);
            double bud = EffectiveBudgetCredits;
            if (bud > 0) return Math.Max(0, bud - Math.Max(_conversationBilledCredits, _sessionCreditsAccumulated));
            return -1;
        }
    }

    public double CreditsRemainingPercent
    {
        get
        {
            double bud = EffectiveBudgetCredits;
            double rem = EffectiveRemainingCredits;
            if (bud <= 0 || rem < 0) return 0;
            return Math.Clamp((rem / bud) * 100.0, 0.0, 100.0);
        }
    }


    public string CreditsRemainingDisplay
    {
        get
        {
            double rem = EffectiveRemainingCredits;
            double bud = EffectiveBudgetCredits;
            if (rem < 0) return "Set seat budget or open dust.tt";
            string src = _apiRemainingCredits >= 0 ? "live" : (_creditRemainingOverride >= 0 ? "synced" : "est");
            return bud > 0 ? $"{rem:N1} / {bud:N0} cr left ({src})" : $"{rem:N1} cr left ({src})";
        }
    }

    public string CreditsHudText
    {
        get
        {
            string tokStr = SessionTotalTokensEst >= 1000
                ? $"~{SessionTotalTokensEst / 1000.0:F1}k tok"
                : $"~{SessionTotalTokensEst} tok";
            double rem = EffectiveRemainingCredits;
            string leftPart = rem >= 0 ? $"  |  Left: {rem:N0} cr" : "";
            return $"Credits: {_conversationBilledCredits:F2} cr  |  {tokStr}{leftPart}";
        }
    }

    public string TokenBreakdownText =>
        $"Prompt: ~{_sessionPromptTokensEst:N0}   |   Output: ~{_sessionOutputTokensEst:N0}   |   Thinking: ~{_sessionReasoningTokensEst:N0}   |   Total: ~{SessionTotalTokensEst:N0} tok (local ~chars/4 est; Dust v1 consumption API reports exact billed credits)";

    public string KnowledgeSearchQuery { get => _knowledgeSearchQuery; set => SetProperty(ref _knowledgeSearchQuery, value); }
    public string KnowledgeStatusText { get => _knowledgeStatusText; private set => SetProperty(ref _knowledgeStatusText, value); }

    public bool IsSharePanelOpen { get => _isSharePanelOpen; set => SetProperty(ref _isSharePanelOpen, value); }
    public string SharingSummary { get => _sharingSummary; private set => SetProperty(ref _sharingSummary, value); }
    public string ShareTargetInput { get => _shareTargetInput; set => SetProperty(ref _shareTargetInput, value); }
    public bool ShareTargetIsGroup { get => _shareTargetIsGroup; set => SetProperty(ref _shareTargetIsGroup, value); }

    public bool IsCommandPaletteOpen
    {
        get => _isCommandPaletteOpen;
        set
        {
            if (SetProperty(ref _isCommandPaletteOpen, value) && value)
            {
                CommandPaletteFilter = "";
                RefreshPaletteFilter();
            }
        }
    }

    public string CommandPaletteFilter
    {
        get => _commandPaletteFilter;
        set
        {
            if (SetProperty(ref _commandPaletteFilter, value)) RefreshPaletteFilter();
        }
    }

    public string CodingPhase
    {
        get => _codingPhase;
        private set
        {
            if (SetProperty(ref _codingPhase, value))
            {
                RaisePropertyChanged(nameof(CodingPhaseLabel));
            }
        }
    }

    public string CodingPhaseLabel => _codingPhase switch
    {
        "indexing" => "INDEXING",
        "planning" => "PLANNING",
        "editing" => "EDITING",
        "building" => "BUILDING",
        "cloud_building" => "GITHUB BUILD",
        "testing" => "TESTING",
        "fixing" => "FIXING",
        "verified" => "VERIFIED",
        "blocked" => "BLOCKED",
        _ => "READY",
    };

    public string DiagnosticsBadgeText
    {
        get
        {
            int errs = _diagErrorCount + _diagTestFailureCount;
            if (errs > 0) return $"{errs} Error{(errs == 1 ? "" : "s")}";
            if (_diagWarningCount > 0) return $"0 Err / {_diagWarningCount} Warn";
            return "Checks: Clean";
        }
    }

    public bool HasDiagnosticsErrors => (_diagErrorCount + _diagTestFailureCount) > 0;
    public bool VerifCodeChanged { get => _verifCodeChanged; private set => SetProperty(ref _verifCodeChanged, value); }
    public string VerifBuildStatus { get => _verifBuildStatus; private set => SetProperty(ref _verifBuildStatus, value); }
    public string VerifFocusedTests { get => _verifFocusedTests; private set => SetProperty(ref _verifFocusedTests, value); }
    public string VerifFullTests { get => _verifFullTests; private set => SetProperty(ref _verifFullTests, value); }
    public string VerifStaticCheck { get => _verifStaticCheck; private set => SetProperty(ref _verifStaticCheck, value); }
    public string VerifCloudBuild { get => _verifCloudBuild; private set => SetProperty(ref _verifCloudBuild, value); }
    public string VerifFailureLayer { get => _verifFailureLayer; private set => SetProperty(ref _verifFailureLayer, value); }
    public string VerifLoopWarning { get => _verifLoopWarning; private set => SetProperty(ref _verifLoopWarning, value); }
    public string RepoAnalysisSummary { get => _repoAnalysisSummary; private set => SetProperty(ref _repoAnalysisSummary, value); }
    public bool LocalCompilerMissing { get => _localCompilerMissing; private set => SetProperty(ref _localCompilerMissing, value); }
    public string CloudCompileOutput { get => _cloudCompileOutput; private set => SetProperty(ref _cloudCompileOutput, value); }
    public string CloudLastRunUrl { get => _cloudLastRunUrl; private set => SetProperty(ref _cloudLastRunUrl, value); }
    public bool HasCloudRunUrl => !string.IsNullOrEmpty(_cloudLastRunUrl);
    public bool GitHubTokenSet
    {
        get => _githubTokenSet;
        private set
        {
            if (SetProperty(ref _githubTokenSet, value)) RaisePropertyChanged(nameof(GitHubTokenStatusText));
        }
    }
    public string GitHubTokenStatusText => _githubTokenSet ? "GitHub Token: Saved (DPAPI encrypted)" : "GitHub Token: Not set (uses GH_TOKEN or gh auth if available)";
    public string GitHubCompileRepo { get => _githubCompileRepo; set => SetProperty(ref _githubCompileRepo, value); }
    public string GitHubCompileBranch { get => _githubCompileBranch; set => SetProperty(ref _githubCompileBranch, value); }
    public string GitHubCompileWorkflow { get => _githubCompileWorkflow; set => SetProperty(ref _githubCompileWorkflow, value); }
    public bool AutoRouteModels { get => _autoRouteModels; set => SetProperty(ref _autoRouteModels, value); }

    private void NotifyCreditComputed()
    {
        RaisePropertyChanged(nameof(SessionTotalTokensEst));
        RaisePropertyChanged(nameof(EffectiveBudgetCredits));
        RaisePropertyChanged(nameof(EffectiveRemainingCredits));
        RaisePropertyChanged(nameof(CreditsRemainingPercent));
        RaisePropertyChanged(nameof(CreditsRemainingDisplay));
        RaisePropertyChanged(nameof(CreditsHudText));
        RaisePropertyChanged(nameof(TokenBreakdownText));
    }

    public string ApprovalMode
    {
        get => _approvalMode;
        set
        {
            if (SetProperty(ref _approvalMode, value))
            {
                RaisePropertyChanged(nameof(IsUnrestrictedAuto));
                RaisePropertyChanged(nameof(AutonomyBadgeText));
                if (!_suppressSelectionSideEffects)
                {
                    _ = _bridge.CallAsync(new { cmd = "set_approval_mode", mode = value });
                    StatusBarText = IsUnrestrictedAuto
                        ? "UNRESTRICTED AUTO ACTIVE (zero approval prompts for local & workspace tools)"
                        : $"Approval mode: {value}";
                    AppendLog($"Approval mode changed to: {value}");
                }
            }
        }
    }

    public WorkspaceItem? SelectedWorkspace
    {
        get => _selectedWorkspace;
        set
        {
            if (SetProperty(ref _selectedWorkspace, value) && !_suppressSelectionSideEffects && value != null)
            {
                _ = SwitchWorkspaceAsync(value);
            }
        }
    }

    public AgentItem? SelectedAgent
    {
        get => _selectedAgent;
        set
        {
            if (SetProperty(ref _selectedAgent, value) && !_suppressSelectionSideEffects && value != null)
            {
                _ = SyncSessionToNativeAsync();
            }
        }
    }

    public ModelOption? SelectedModel
    {
        get => _selectedModel;
        set
        {
            if (SetProperty(ref _selectedModel, value) && !_suppressSelectionSideEffects && value != null)
            {
                _ = SyncSessionToNativeAsync();
            }
        }
    }

    public ReasoningEffortOption? SelectedReasoningEffort
    {
        get => _selectedReasoningEffort;
        set
        {
            if (SetProperty(ref _selectedReasoningEffort, value) && !_suppressSelectionSideEffects && value != null)
            {
                _ = SyncSessionToNativeAsync();
            }
        }
    }

    public string PodStatusText { get => _podStatusText; set => SetProperty(ref _podStatusText, value); }
    public string SelectedPodDescription { get => _selectedPodDescription; set => SetProperty(ref _selectedPodDescription, value); }

    public SpaceItem? SelectedSpace
    {
        get => _selectedSpace;
        set
        {
            if (SetProperty(ref _selectedSpace, value) && !_suppressSelectionSideEffects)
            {
                _ = SyncSessionToNativeAsync();
                if (value != null && value.Kind == "project" && _selectedPod?.SId != value.SId)
                {
                    _selectedPod = value;
                    RaisePropertyChanged(nameof(SelectedPod));
                    _ = LoadPodDetailsAsync(value);
                }
            }
        }
    }

    public SpaceItem? SelectedPod
    {
        get => _selectedPod;
        set
        {
            if (SetProperty(ref _selectedPod, value) && !_suppressSelectionSideEffects && value != null)
            {
                _selectedSpace = Spaces.FirstOrDefault(s => s.SId == value.SId) ?? _selectedSpace;
                RaisePropertyChanged(nameof(SelectedSpace));
                _ = SyncSessionToNativeAsync();
                _ = LoadPodDetailsAsync(value);
            }
        }
    }

    public ConversationItem? SelectedConversation
    {
        get => _selectedConversation;
        set => SetProperty(ref _selectedConversation, value);
    }

    public DiffRecord? SelectedDiff
    {
        get => _selectedDiff;
        set => SetProperty(ref _selectedDiff, value);
    }

    public MainViewModel(NativeBridge bridge, Dispatcher dispatcher)
    {
        _bridge = bridge;
        _dispatcher = dispatcher;

        foreach (var m in DustModelCatalog.CreateDefaultModels()) Models.Add(m);
        foreach (var e in DustModelCatalog.CreateReasoningEfforts()) ReasoningEfforts.Add(e);
        _selectedModel = Models.FirstOrDefault();
        _selectedReasoningEffort = ReasoningEfforts.FirstOrDefault();

        Spaces.Add(new SpaceItem { SId = "", Name = "General (No Pod)", Kind = "none" });
        _selectedSpace = Spaces[0];
        _selectedAccessScope = AccessScopes[0];
        _selectedSandboxPolicy = SandboxPolicies[1];

        _bridge.NativeEventReceived += OnNativeEvent;
    }

    public async Task InitializeAsync()
    {
        InitCommandPalette();
        AppendLog($"DustCode Desktop 3.1.0 Studio initialized (C++20 Core {NativeBridge.GetVersion()})");
        await RefreshFromConfigAsync();
        await RefreshProjectTreeAsync();
    }

    public async Task RefreshFromConfigAsync()
    {
        JsonElement cfg = await _bridge.CallAsync(new { cmd = "get_config" });
        _suppressSelectionSideEffects = true;
        try
        {
            IsAuthenticated = GetBool(cfg, "hasCredentials");
            string authMode = GetStr(cfg, "authMode", "api_key");
            AuthModeLabel = IsAuthenticated
                ? (authMode == "oauth" ? "Dust.tt Account (OAuth)" : "Workspace API Key")
                : "Not signed in";

            string fullName = GetStr(cfg, "userFullName");
            string uname = GetStr(cfg, "username");
            UserDisplayName = IsAuthenticated
                ? (!string.IsNullOrEmpty(fullName) ? fullName : (!string.IsNullOrEmpty(uname) ? uname : "Connected User"))
                : "Not signed in";
            UserEmail = GetStr(cfg, "userEmail");
            ApiBaseUrl = GetStr(cfg, "apiBaseUrl", "https://dust.tt");
            string region = GetStr(cfg, "region", "us");
            RegionLabel = region.StartsWith("eu", StringComparison.OrdinalIgnoreCase) ? "EU (eu.dust.tt)" : "US (dust.tt)";
            ProjectRoot = GetStr(cfg, "workdir");
            ApprovalMode = GetStr(cfg, "approvalMode", "suggest");
            AllowOutsideWorkspace = GetBool(cfg, "allowOutsideWorkspace");
            string scopeVal = GetStr(cfg, "filesystemScope", AllowOutsideWorkspace ? "full_pc" : "project");
            SelectedAccessScope = AccessScopes.FirstOrDefault(s => s.Value == scopeVal) ?? AccessScopes[0];
            AccessScopeLabel = GetStr(cfg, "accessScopeLabel", SelectedAccessScope.Label);
            string sbPol = GetStr(cfg, "sandboxPolicy", AllowOutsideWorkspace ? "full-access" : "workspace");
            SelectedSandboxPolicy = SandboxPolicies.FirstOrDefault(p => p.Value == sbPol) ?? SandboxPolicies[1];
            SandboxStatusText = GetStr(cfg, "sandboxStatus", SelectedSandboxPolicy.Label);

            AllowedFolders.Clear();
            if (cfg.TryGetProperty("allowedFolders", out var afArr) && afArr.ValueKind == JsonValueKind.Array)
            {
                foreach (var f in afArr.EnumerateArray())
                {
                    if (f.ValueKind == JsonValueKind.String && !string.IsNullOrEmpty(f.GetString()))
                        AllowedFolders.Add(f.GetString()!);
                }
            }

            CustomSystemInstructions = GetStr(cfg, "customSystemInstructions");
            AutoLoadProjectInstructions = GetBool(cfg, "autoLoadProjectInstructions", true);
            RedactSecrets = GetBool(cfg, "redactSecrets", true);
            ProtectGitInternals = GetBool(cfg, "protectGitInternals", true);
            string seatTier = GetStr(cfg, "creditSeatTier");
            _creditMonthlyBudget = GetDouble(cfg, "creditMonthlyBudget", 0);
            _creditRemainingOverride = GetDouble(cfg, "creditRemainingOverride", -1);
            SelectedCreditSeat = CreditSeatOptions.FirstOrDefault(o => o.Value == seatTier) ?? CreditSeatOptions[0];
            CreditBudgetInput = _creditMonthlyBudget > 0 ? _creditMonthlyBudget.ToString("0") : "";
            CreditRemainingInput = _creditRemainingOverride >= 0 ? _creditRemainingOverride.ToString("0.##") : "";
            NotifyCreditComputed();
            PopulateProjectInstructionFiles(cfg);
            GitHubTokenSet = GetBool(cfg, "githubTokenSet");
            GitHubCompileRepo = GetStr(cfg, "githubCompileRepo");
            string ghBr = GetStr(cfg, "githubCompileBranch", "dustcode-cloud-build");
            GitHubCompileBranch = string.IsNullOrEmpty(ghBr) ? "dustcode-cloud-build" : ghBr;
            GitHubCompileWorkflow = GetStr(cfg, "githubCompileWorkflow");
            AutoRouteModels = GetBool(cfg, "autoRouteModels");
            if (cfg.TryGetProperty("verification", out var vObj) && vObj.ValueKind == JsonValueKind.Object)
            {
                ApplyVerificationJson(vObj);
            }

            if (cfg.TryGetProperty("githubAutomation", out var ghObj) && ghObj.ValueKind == JsonValueKind.Object)
            {
                GitHubAutoEnabled = GetBool(ghObj, "enabled");
                GitHubAutoRead = GetBool(ghObj, "autoApproveRead");
                GitHubAutoIssues = GetBool(ghObj, "autoApproveIssues");
                GitHubAutoPrs = GetBool(ghObj, "autoApprovePrs");
                GitHubAutoWorkflows = GetBool(ghObj, "autoApproveWorkflows");
                GitHubAllowLocalCli = GetBool(ghObj, "allowLocalGhCli");
            }
            if (cfg.TryGetProperty("todos", out var tArr) && tArr.ValueKind == JsonValueKind.Array)
            {
                PopulateTodos(tArr);
            }

            string wsId = GetStr(cfg, "workspaceId");
            string wsName = GetStr(cfg, "workspaceName");
            if (!string.IsNullOrEmpty(wsId) && Workspaces.All(w => w.SId != wsId))
            {
                Workspaces.Add(new WorkspaceItem { SId = wsId, Name = string.IsNullOrEmpty(wsName) ? wsId : wsName });
            }
            SelectedWorkspace = Workspaces.FirstOrDefault(w => w.SId == wsId) ?? Workspaces.FirstOrDefault();

            string defProv = GetStr(cfg, "defaultModelProvider");
            string defModel = GetStr(cfg, "defaultModelId");
            string defEffort = GetStr(cfg, "defaultReasoningEffort");
            var matchedModel = Models.FirstOrDefault(m =>
                string.Equals(m.ProviderId, defProv, StringComparison.OrdinalIgnoreCase) &&
                string.Equals(m.ModelId, defModel, StringComparison.OrdinalIgnoreCase));
            SelectedModel = matchedModel ?? Models.FirstOrDefault();
            SelectedReasoningEffort = ReasoningEfforts.FirstOrDefault(e => e.Value == defEffort) ?? ReasoningEfforts.FirstOrDefault();
            UpdateResolvedReasoningLabel();
        }
        finally
        {
            _suppressSelectionSideEffects = false;
        }

        if (IsAuthenticated)
        {
            StatusBarText = "Connecting to Dust.tt workspace...";
            await LoadWorkspaceDataAsync();
        }
        else
        {
            StatusBarText = "Sign in with your Dust.tt account or API key to begin.";
        }
    }

    public async Task LoadWorkspaceDataAsync()
    {
        JsonElement cfg = await _bridge.CallAsync(new { cmd = "get_config" });
        string authMode = GetStr(cfg, "authMode", "api_key");
        string activeWsId = GetStr(cfg, "workspaceId");
        string defAgentId = GetStr(cfg, "defaultAgentId", "dust");

        // 1. If OAuth, fetch /api/v1/me to load real user profile & all workspaces
        if (authMode == "oauth")
        {
            JsonElement me = await _bridge.CallAsync(new { cmd = "fetch_me" });
            if (GetBool(me, "ok"))
            {
                _suppressSelectionSideEffects = true;
                try
                {
                    if (me.TryGetProperty("user", out var u))
                    {
                        string fn = GetStr(u, "fullName");
                        if (!string.IsNullOrEmpty(fn)) UserDisplayName = fn;
                        UserEmail = GetStr(u, "email");
                    }
                    if (me.TryGetProperty("workspaces", out var wsArr) && wsArr.ValueKind == JsonValueKind.Array)
                    {
                        Workspaces.Clear();
                        foreach (var w in wsArr.EnumerateArray())
                        {
                            Workspaces.Add(new WorkspaceItem
                            {
                                SId = GetStr(w, "sId"),
                                Name = GetStr(w, "name"),
                                Role = GetStr(w, "role"),
                            });
                        }
                        cfg = await _bridge.CallAsync(new { cmd = "get_config" });
                        activeWsId = GetStr(cfg, "workspaceId");
                        SelectedWorkspace = Workspaces.FirstOrDefault(w => w.SId == activeWsId) ?? Workspaces.FirstOrDefault();
                    }
                }
                finally
                {
                    _suppressSelectionSideEffects = false;
                }
            }
            else
            {
                AppendLog("Warning: /api/v1/me returned: " + GetStr(me, "error"));
            }
        }

        // 2. Start Native Client-Side MCP Bridge (OAuth) or Autonomous Local Tool Bridge (API key)
        JsonElement mcp = await _bridge.CallAsync(new { cmd = "start_mcp_bridge" });
        ApplyMcpStatusJson(mcp);
        AppendLog(GetStr(mcp, "note"));

        // 3. Load Agents, Spaces/Pods, Workspace Connected Tools, and Recent Conversations in parallel
        var agentsTask = _bridge.CallAsync(new { cmd = "list_agents" });
        var spacesTask = _bridge.CallAsync(new { cmd = "list_spaces" });
        var toolsTask = _bridge.CallAsync(new { cmd = "list_workspace_tools" });
        var convsTask = _bridge.CallAsync(new { cmd = "list_conversations" });
        await Task.WhenAll(agentsTask, spacesTask, toolsTask, convsTask);

        // Populate Agents + dynamically discover any extra agent models
        JsonElement agentsRes = agentsTask.Result;
        if (GetBool(agentsRes, "ok") && agentsRes.TryGetProperty("agents", out var aArr))
        {
            _suppressSelectionSideEffects = true;
            try
            {
                Agents.Clear();
                foreach (var a in aArr.EnumerateArray())
                {
                    var item = new AgentItem
                    {
                        SId = GetStr(a, "sId"),
                        Name = GetStr(a, "name"),
                        Description = GetStr(a, "description"),
                        Scope = GetStr(a, "scope"),
                        ProviderId = GetStr(a, "providerId"),
                        ModelId = GetStr(a, "modelId"),
                        UserFavorite = GetBool(a, "userFavorite"),
                    };
                    Agents.Add(item);

                    if (!string.IsNullOrEmpty(item.ProviderId) && !string.IsNullOrEmpty(item.ModelId) &&
                        Models.All(m => !(m.ProviderId == item.ProviderId && m.ModelId == item.ModelId)))
                    {
                        Models.Add(new ModelOption
                        {
                            ProviderId = item.ProviderId,
                            ModelId = item.ModelId,
                            DisplayName = item.ModelId,
                            Group = item.ProviderId,
                            SupportsReasoningEffort = true,
                        });
                    }
                }
                SelectedAgent = Agents.FirstOrDefault(x => x.SId == defAgentId)
                    ?? Agents.FirstOrDefault(x => x.SId == "dust")
                    ?? Agents.FirstOrDefault();
            }
            finally
            {
                _suppressSelectionSideEffects = false;
            }
            AppendLog($"Loaded {Agents.Count} active workspace agents.");
        }
        else
        {
            AppendLog("Failed to load agents: " + GetStr(agentsRes, "error"));
        }

        // Populate Spaces & Pods
        JsonElement spacesRes = spacesTask.Result;
        if (GetBool(spacesRes, "ok") && spacesRes.TryGetProperty("spaces", out var sArr))
        {
            _suppressSelectionSideEffects = true;
            try
            {
                string prevSpaceId = SelectedSpace?.SId ?? "";
                Spaces.Clear();
                Pods.Clear();
                Spaces.Add(new SpaceItem { SId = "", Name = "General (No Pod)", Kind = "none" });
                foreach (var s in sArr.EnumerateArray())
                {
                    string kind = GetStr(s, "kind");
                    if (kind == "project")
                    {
                        var podItem = new SpaceItem
                        {
                            SId = GetStr(s, "sId"),
                            Name = GetStr(s, "name"),
                            Kind = kind,
                            IsRestricted = GetBool(s, "isRestricted"),
                        };
                        Spaces.Add(podItem);
                        Pods.Add(podItem);
                    }
                    else if (kind == "regular" || kind == "global")
                    {
                        Spaces.Add(new SpaceItem
                        {
                            SId = GetStr(s, "sId"),
                            Name = GetStr(s, "name"),
                            Kind = kind,
                            IsRestricted = GetBool(s, "isRestricted"),
                        });
                    }
                }
                SelectedSpace = Spaces.FirstOrDefault(x => x.SId == prevSpaceId) ?? Spaces[0];
                PodStatusText = Pods.Count > 0
                    ? $"{Pods.Count} Pod(s) available in this workspace"
                    : "No Pods found in this workspace (or restricted).";
                if (Pods.Count > 0 && (_selectedPod == null || Pods.All(p => p.SId != _selectedPod.SId)))
                {
                    _selectedPod = Pods[0];
                    RaisePropertyChanged(nameof(SelectedPod));
                }
                else if (Pods.Count == 0)
                {
                    _selectedPod = null;
                    RaisePropertyChanged(nameof(SelectedPod));
                    PodConversations.Clear();
                    PodFiles.Clear();
                    SelectedPodDescription = "";
                }
            }
            finally
            {
                _suppressSelectionSideEffects = false;
            }
            AppendLog($"Loaded {Spaces.Count - 1} workspace space(s), including {Pods.Count} Pod(s).");
        }
        else
        {
            string spErr = GetStr(spacesRes, "error", "Unknown spaces error");
            long spCode = GetLong(spacesRes, "statusCode");
            PodStatusText = spCode > 0 ? $"Failed to load Pods (HTTP {spCode}): {spErr}" : $"Failed to load Pods: {spErr}";
            AppendLog(PodStatusText);
        }

        // Populate Workspace Connected Tools (MCP Server Views)
        JsonElement toolsRes = toolsTask.Result;
        WorkspaceTools.Clear();
        WorkspaceTools.Add(new WorkspaceToolItem
        {
            SId = "local_coding",
            Name = "DustCode Local Coding Tools",
            ServerType = IsMcpActive ? "client-mcp" : "local-bridge",
            Description = "24 Claude Code/Codex tools: files, apply_patch, OS-sandboxed run_command & background jobs, git_*, optional github_cli, system/toolchain info, todo plan",
            ToolCount = 24,
        });
        if (GetBool(toolsRes, "ok") && toolsRes.TryGetProperty("tools", out var tArr))
        {
            foreach (var t in tArr.EnumerateArray())
            {
                int count = t.TryGetProperty("tools", out var sub) && sub.ValueKind == JsonValueKind.Array
                    ? sub.GetArrayLength()
                    : 0;
                WorkspaceTools.Add(new WorkspaceToolItem
                {
                    SId = GetStr(t, "sId"),
                    Name = GetStr(t, "name"),
                    ServerType = GetStr(t, "serverType", "workspace"),
                    Description = GetStr(t, "description"),
                    ToolCount = count,
                });
            }
            AppendLog($"Discovered {WorkspaceTools.Count - 1} connected Dust workspace tool servers.");
        }

        // Populate Recent Conversations (+ discover any Pod referenced by conversation.spaceId)
        JsonElement convsRes = convsTask.Result;
        if (GetBool(convsRes, "ok") && convsRes.TryGetProperty("conversations", out var cArr))
        {
            _allConversations.Clear();
            foreach (var c in cArr.EnumerateArray())
            {
                string sid = GetStr(c, "sId");
                string spaceId = GetStr(c, "spaceId");
                _allConversations.Add(new ConversationItem
                {
                    SId = sid,
                    Title = GetStr(c, "title", "Untitled conversation"),
                    SpaceId = spaceId,
                    Updated = GetLong(c, "updated"),
                });
                if (!string.IsNullOrEmpty(spaceId) && spaceId.StartsWith("vlt_", StringComparison.Ordinal) &&
                    Pods.All(p => p.SId != spaceId))
                {
                    var inferred = new SpaceItem { SId = spaceId, Name = $"Pod ({spaceId})", Kind = "project" };
                    Pods.Add(inferred);
                    if (Spaces.All(s => s.SId != spaceId)) Spaces.Add(inferred);
                    if (_selectedPod == null)
                    {
                        _selectedPod = inferred;
                        RaisePropertyChanged(nameof(SelectedPod));
                    }
                    PodStatusText = $"{Pods.Count} Pod(s) available in this workspace";
                }
            }
            ApplyConversationFilter();
        }

        await SyncSessionToNativeAsync();
        if (_selectedPod != null)
        {
            await LoadPodDetailsAsync(_selectedPod);
        }
        _ = RefreshSkillsAndTriggersAsync();
        _ = RefreshCreditsAndAnalyticsAsync();
        StatusBarText = $"Connected to {SelectedWorkspace?.Name ?? activeWsId} ({Agents.Count} agents, {Pods.Count} Pods, {WorkspaceTools.Count} tool servers)";
    }

    private async Task SwitchWorkspaceAsync(WorkspaceItem ws)
    {
        StatusBarText = $"Switching workspace to {ws.Name}...";
        await _bridge.CallAsync(new { cmd = "select_workspace", workspaceId = ws.SId, workspaceName = ws.Name });
        StartNewConversation();
        await LoadWorkspaceDataAsync();
    }

    public async Task SyncSessionToNativeAsync()
    {
        string prov = SelectedModel?.ProviderId ?? "";
        string mid = SelectedModel?.ModelId ?? "";
        if (!string.IsNullOrWhiteSpace(CustomModelProvider) && !string.IsNullOrWhiteSpace(CustomModelId))
        {
            prov = CustomModelProvider.Trim();
            mid = CustomModelId.Trim();
        }

        string spaceId = (SelectedSpace != null && SelectedSpace.Kind == "project") ? SelectedSpace.SId : "";
        string requestedEffort = SelectedReasoningEffort?.Value ?? "";
        var resolved = DustModelCatalog.ResolveReasoningEffort(SelectedModel, SelectedAgent, requestedEffort, Models);
        ResolvedReasoningText = resolved.DisplayLabel;

        await _bridge.CallAsync(new
        {
            cmd = "set_session",
            agentSid = SelectedAgent?.SId ?? "dust",
            agentName = SelectedAgent?.Name ?? "Dust",
            modelProvider = prov,
            modelId = mid,
            reasoningEffort = resolved.EffectiveValue,
            spaceId,
        });
    }

    public void StartNewConversation()
    {
        _ = _bridge.CallAsync(new { cmd = "reset_conversation" });
        ActiveConversationId = "";
        ActiveConversationTitle = "New conversation";
        SelectedConversation = null;
        Messages.Clear();
        PendingApprovals.Clear();
        PendingQuestions.Clear();
        PendingPersonalAuths.Clear();
        StatusBarText = "Started new conversation.";
    }

    public async Task LoadConversationAsync(ConversationItem conv)
    {
        if (IsStreaming) return;
        StatusBarText = $"Loading conversation '{conv.Title}'...";
        JsonElement res = await _bridge.CallAsync(new { cmd = "get_conversation", conversationId = conv.SId });
        if (!GetBool(res, "ok"))
        {
            StatusBarText = "Failed to load conversation: " + GetStr(res, "error");
            return;
        }

        ActiveConversationId = conv.SId;
        ActiveConversationTitle = GetStr(res, "title", conv.Title);
        Messages.Clear();
        PendingApprovals.Clear();
        PendingQuestions.Clear();
        PendingPersonalAuths.Clear();

        if (res.TryGetProperty("messages", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var m in arr.EnumerateArray())
            {
                string mtype = GetStr(m, "type");
                var msgItem = new ChatMessageItem
                {
                    MessageId = GetStr(m, "sId"),
                    Role = mtype == "user_message" ? "user" : (mtype == "agent_message" ? "assistant" : "system"),
                    Author = GetStr(m, "authorName", mtype == "user_message" ? "You" : "Dust"),
                    Content = GetStr(m, "content"),
                    Thoughts = GetStr(m, "chainOfThought"),
                    IsStreaming = false,
                };
                if (m.TryGetProperty("generatedFiles", out var gfArr) && gfArr.ValueKind == JsonValueKind.Array)
                {
                    foreach (var gf in gfArr.EnumerateArray())
                    {
                        msgItem.GeneratedFiles.Add(new GeneratedFileItem
                        {
                            FileId = GetStr(gf, "fileId"),
                            FilePath = GetStr(gf, "filePath"),
                            Title = GetStr(gf, "title"),
                            ContentType = GetStr(gf, "contentType"),
                        });
                    }
                    msgItem.NotifyFilesChanged();
                }
                if (m.TryGetProperty("tools", out var tArr) && tArr.ValueKind == JsonValueKind.Array)
                {
                    foreach (var t in tArr.EnumerateArray())
                    {
                        msgItem.ToolActivities.Add(new ToolActivityItem
                        {
                            Kind = "Dust Tool",
                            ToolName = t.GetString() ?? "tool",
                            Status = "completed",
                        });
                    }
                    msgItem.NotifyToolsChanged();
                }
                Messages.Add(msgItem);
            }
        }
        StatusBarText = $"Resumed conversation: {ActiveConversationTitle}";
        _ = RefreshConversationConsumptionAsync();
        MessagesUpdated?.Invoke();
    }

    public async Task SendPromptAsync()
    {
        string text = PromptText.Trim();
        if (string.IsNullOrEmpty(text) || IsStreaming) return;

        if (!IsAuthenticated)
        {
            Messages.Add(new ChatMessageItem
            {
                Role = "system",
                Author = "DustCode",
                Content = "Please sign in with your Dust.tt account (or enter a Workspace API key) first.",
                IsError = true,
            });
            return;
        }

        // Handle built-in Claude Code / Dust slash commands
        if (text.StartsWith('/'))
        {
            PromptText = "";
            if (await TryHandleSlashCommandAsync(text)) return;
        }

        PromptText = "";
        await SyncSessionToNativeAsync();

        string modelBadge = SelectedModel != null && !SelectedModel.IsAgentDefault
            ? SelectedModel.DisplayName
            : (string.IsNullOrEmpty(SelectedAgent?.ModelId) ? "Agent Default" : SelectedAgent!.ModelId);
        if (!string.IsNullOrWhiteSpace(CustomModelId))
        {
            modelBadge = $"{CustomModelProvider}/{CustomModelId}";
        }
        var resEff = DustModelCatalog.ResolveReasoningEffort(SelectedModel, SelectedAgent, SelectedReasoningEffort?.Value ?? "", Models);
        ResolvedReasoningText = resEff.DisplayLabel;
        if (!string.IsNullOrEmpty(resEff.EffectiveValue))
        {
            modelBadge += $" ({resEff.EffectiveValue})";
        }

        string displayUser = text;
        if (PendingAttachments.Count > 0)
        {
            displayUser += "\n\nAttached: " + string.Join(", ", PendingAttachments.Select(a => a.Filename));
        }

        Messages.Add(new ChatMessageItem
        {
            Role = "user",
            Author = UserDisplayName == "Not signed in" ? "You" : UserDisplayName,
            Content = displayUser,
        });

        _activeAssistantMsg = new ChatMessageItem
        {
            Role = "assistant",
            Author = SelectedAgent?.Name ?? "Dust",
            ModelBadge = modelBadge,
            IsStreaming = true,
            ShowThoughts = ShowThoughtsByDefault,
            StatusText = "Sending to Dust.tt...",
        };
        Messages.Add(_activeAssistantMsg);
        MessagesUpdated?.Invoke();

        var attPayload = PendingAttachments.Select(a => new
        {
            sId = a.SId,
            filename = a.Filename,
            contentType = a.ContentType,
        }).ToArray();
        PendingAttachments.Clear();

        _turnPromptTokensEst = Math.Max(1, text.Length / 4);
        _turnOutputTokensEst = 0;
        _turnReasoningTokensEst = 0;
        SessionPromptTokensEst += _turnPromptTokensEst;
        IsStreaming = true;
        StatusBarText = $"Streaming from @{SelectedAgent?.Name ?? "Dust"} ({modelBadge})...";

        JsonElement resp = await _bridge.CallAsync(new
        {
            cmd = "send_turn_async",
            message = text,
            attachments = attPayload,
        });

        if (!GetBool(resp, "ok"))
        {
            IsStreaming = false;
            if (_activeAssistantMsg != null)
            {
                _activeAssistantMsg.IsStreaming = false;
                _activeAssistantMsg.IsError = true;
                _activeAssistantMsg.StatusText = "";
                _activeAssistantMsg.Content = "Error: " + GetStr(resp, "error");
            }
            StatusBarText = "Failed to send message.";
        }
    }

    private async Task<bool> TryHandleSlashCommandAsync(string input)
    {
        string[] parts = input.Split(' ', 2, StringSplitOptions.RemoveEmptyEntries);
        string cmd = parts[0].ToLowerInvariant();
        string arg = parts.Length > 1 ? parts[1].Trim() : "";

        switch (cmd)
        {
            case "/new":
            case "/clear":
                StartNewConversation();
                return true;
            case "/readonly":
            case "/plan":
                ApprovalMode = "read-only";
                AddSystemNotice("Approval mode set to Read-Only (reads & searches allowed; writes & commands blocked).");
                return true;
            case "/suggest":
                ApprovalMode = "suggest";
                AddSystemNotice("Approval mode set to Suggest (asks before edits & commands).");
                return true;
            case "/scope":
            {
                string target = string.IsNullOrWhiteSpace(arg) ? "project" : arg.Trim().ToLowerInvariant();
                await SetFilesystemScopeAsync(target);
                AddSystemNotice($"Filesystem access scope set to: {AccessScopeLabel}");
                return true;
            }
            case "/mcp":
            {
                string diag = await RefreshMcpDiagnosticsAsync();
                AddSystemNotice(diag);
                return true;
            }
            case "/edit":
            case "/auto-edit":
                ApprovalMode = "auto-edit";
                AddSystemNotice("Approval mode set to Auto-Edit (auto-allows workspace edits; asks before deletes & commands).");
                return true;
            case "/auto":
            case "/full-auto":
                ApprovalMode = "full-auto";
                AddSystemNotice("Approval mode set to Full-Auto (autonomous Claude Code/Codex loop inside workspace).");
                return true;
            case "/sandbox":
            {
                string pol = string.IsNullOrWhiteSpace(arg) ? "workspace" : arg.Trim().ToLowerInvariant();
                if (pol == "off") pol = "full-access";
                else if (pol == "on") pol = "workspace";
                await SetSandboxPolicyAsync(pol);
                AddSystemNotice($"OS Sandbox set to: {SandboxStatusText}");
                return true;
            }
            case "/bg":
                await RefreshBackgroundJobsAsync();
                AddSystemNotice($"Background jobs tracked: {BackgroundJobs.Count} (open Workbench -> Terminal to inspect or stop).");
                return true;
            case "/github":
            {
                bool enable = arg.Equals("on", StringComparison.OrdinalIgnoreCase) || arg.Equals("all", StringComparison.OrdinalIgnoreCase);
                await SetAllGitHubAutomationAsync(enable);
                AddSystemNotice(enable ? "Optional GitHub Automation ENABLED (all categories)." : "Optional GitHub Automation DISABLED.");
                return true;
            }
            case "/refresh":
                await LoadWorkspaceDataAsync();
                await RefreshProjectTreeAsync();
                AddSystemNotice("Refreshed workspace agents, spaces, tools, conversations, and project files.");
                return true;
            case "/unrestricted":
            case "/yolo":
                ApprovalMode = "unrestricted-auto";
                AddSystemNotice("UNRESTRICTED AUTO enabled (zero approval prompts across local & workspace tools).");
                return true;
            case "/credits":
                await RefreshConversationConsumptionAsync();
                await RefreshCreditsAndAnalyticsAsync();
                AddSystemNotice($"{CreditsHudText} | {CreditsBalanceNote}");
                return true;
            case "/rename":
                if (!string.IsNullOrWhiteSpace(arg))
                {
                    await RenameConversationAsync(arg);
                }
                else
                {
                    AddSystemNotice("Usage: /rename <New Conversation Title>");
                }
                return true;
            case "/branch":
                await BranchConversationFromAsync(null);
                return true;
            case "/export":
                await ExportConversationAsync(arg.Equals("json", StringComparison.OrdinalIgnoreCase) ? "json" : "markdown");
                return true;
            case "/search":
                if (!string.IsNullOrWhiteSpace(arg))
                {
                    KnowledgeSearchQuery = arg;
                    await SearchWorkspaceAsync();
                    AddSystemNotice(KnowledgeStatusText);
                }
                else
                {
                    AddSystemNotice("Usage: /search <query across Dust workspace knowledge>");
                }
                return true;
            case "/share":
                IsSharePanelOpen = true;
                await RefreshSharingAsync();
                return true;
            case "/skills":
                await RefreshSkillsAndTriggersAsync();
                AddSystemNotice($"Loaded {WorkspaceSkills.Count} workspace skill(s) and {WorkspaceTriggers.Count} trigger(s).");
                return true;
            case "/verify":
            case "/check":
                await VerifyProjectLocallyAsync(false);
                AddSystemNotice($"Verification finished: Build={VerifBuildStatus} | FullTests={VerifFullTests} | {DiagnosticsBadgeText}");
                return true;
            case "/analyze":
                await AnalyzeProjectAsync();
                AddSystemNotice(RepoAnalysisSummary);
                return true;
            case "/cloudbuild":
            case "/ghcompile":
                await RunGitHubCloudCompileAsync(string.IsNullOrWhiteSpace(arg) ? "sync_and_compile" : arg.Trim(), downloadArtifacts: false);
                AddSystemNotice($"GitHub Cloud Compile: {VerifCloudBuild}");
                return true;
            case "/rollback":
                await RollbackLastTurnAsync();
                return true;
            case "/status":
                AddSystemNotice($"Workspace: {SelectedWorkspace?.Name ?? "none"} | Auth: {AuthModeLabel} | Agent: @{SelectedAgent?.Name ?? "Dust"} | Model: {SelectedModel?.DisplayName ?? "Default"} | {CreditsHudText} | {McpStatusText} | Folder: {ProjectRoot}");
                return true;
            default:
                return false;
        }
    }

    public void AddSystemNotice(string text)
    {
        Messages.Add(new ChatMessageItem
        {
            Role = "system",
            Author = "DustCode",
            Content = text,
        });
        MessagesUpdated?.Invoke();
    }

    public async Task CancelTurnAsync()
    {
        if (!IsStreaming) return;
        StatusBarText = "Cancelling...";
        await _bridge.CallAsync(new { cmd = "cancel_turn" });
    }

    public async Task RespondApprovalAsync(PendingApprovalItem item, string decision)
    {
        PendingApprovals.Remove(item);
        if (item.IsServerAction)
        {
            await _bridge.CallAsync(new
            {
                cmd = "respond_server_approval",
                requestId = item.RequestId,
                decision,
            });
        }
        else
        {
            await _bridge.CallAsync(new
            {
                cmd = "respond_local_approval",
                requestId = item.RequestId,
                decision,
            });
        }
    }

    public async Task SubmitQuestionAnswerAsync(PendingQuestionItem item, bool cancelled)
    {
        PendingQuestions.Remove(item);
        int[] selected = item.Options.Where(o => o.IsSelected).Select(o => o.Index).ToArray();
        await _bridge.CallAsync(new
        {
            cmd = "respond_user_question",
            requestId = item.RequestId,
            selectedOptions = selected,
            customResponse = item.CustomResponse,
            cancelled,
        });
    }

    public async Task RetryBlockedMessageAsync(PersonalAuthPromptItem item)
    {
        PendingPersonalAuths.Remove(item);
        if (string.IsNullOrEmpty(ActiveConversationId) || string.IsNullOrEmpty(item.MessageId)) return;
        JsonElement r = await _bridge.CallAsync(new
        {
            cmd = "retry_message",
            conversationId = ActiveConversationId,
            messageId = item.MessageId,
            blockedOnly = true,
        });
        AppendLog(GetBool(r, "ok") ? "Retried blocked message after personal tool authorization." : "Retry error: " + GetStr(r, "error"));
    }

    public async Task SetProjectFolderAsync(string folderPath)
    {
        JsonElement r = await _bridge.CallAsync(new { cmd = "set_workdir", path = folderPath });
        if (GetBool(r, "ok"))
        {
            ProjectRoot = GetStr(r, "workdir", folderPath);
            await RefreshMcpDiagnosticsAsync();
            await SaveCustomInstructionsAsync();
            SelectedFilePath = "";
            EditorContent = "";
            EditorDirty = false;
            await RefreshProjectTreeAsync();
            AppendLog("Project folder switched to: " + ProjectRoot);
            StatusBarText = "Project folder: " + ProjectRoot;
        }
        else
        {
            StatusBarText = "Cannot open folder: " + GetStr(r, "error");
        }
    }

    public async Task ToggleAllowOutsideAsync(bool allow)
    {
        AllowOutsideWorkspace = allow;
        JsonElement r = await _bridge.CallAsync(new { cmd = "set_allow_outside", allow });
        if (GetBool(r, "ok"))
        {
            string sc = GetStr(r, "filesystemScope", allow ? "full_pc" : "project");
            AccessScopeLabel = GetStr(r, "accessScopeLabel", sc);
            _suppressSelectionSideEffects = true;
            try
            {
                SelectedAccessScope = AccessScopes.FirstOrDefault(s => s.Value == sc) ?? AccessScopes[0];
                string spSync = GetStr(r, "sandboxPolicy", AllowOutsideWorkspace ? "full-access" : "workspace");
                SelectedSandboxPolicy = SandboxPolicies.FirstOrDefault(p => p.Value == spSync) ?? SelectedSandboxPolicy;
                string sbSt = GetStr(r, "sandboxStatus");
                if (!string.IsNullOrEmpty(sbSt)) SandboxStatusText = sbSt;
            }
            finally
            {
                _suppressSelectionSideEffects = false;
            }
        }
    }

    public async Task SetFilesystemScopeAsync(string scope)
    {
        JsonElement r = await _bridge.CallAsync(new { cmd = "set_filesystem_scope", scope });
        if (!GetBool(r, "ok"))
        {
            StatusBarText = "Scope update failed: " + GetStr(r, "error");
            return;
        }
        string sc = GetStr(r, "filesystemScope", scope);
        AllowOutsideWorkspace = GetBool(r, "allowOutsideWorkspace");
        AccessScopeLabel = GetStr(r, "accessScopeLabel", sc);
        _suppressSelectionSideEffects = true;
        try
        {
            SelectedAccessScope = AccessScopes.FirstOrDefault(s => s.Value == sc) ?? AccessScopes[0];
        }
        finally
        {
            _suppressSelectionSideEffects = false;
        }
        AppendLog($"Filesystem access scope updated: {AccessScopeLabel}");
        StatusBarText = $"Access scope: {AccessScopeLabel}";
    }

    private void UpdateResolvedReasoningLabel()
    {
        var r = DustModelCatalog.ResolveReasoningEffort(SelectedModel, SelectedAgent, SelectedReasoningEffort?.Value ?? "", Models);
        ResolvedReasoningText = r.DisplayLabel;
    }

    private void PopulateProjectInstructionFiles(JsonElement el)
    {
        ProjectInstructionFiles.Clear();
        if (el.TryGetProperty("projectInstructionFiles", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in arr.EnumerateArray())
            {
                ProjectInstructionFiles.Add(new ProjectInstructionItem
                {
                    Name = GetStr(item, "name"),
                    Path = GetStr(item, "path"),
                    Size = GetLong(item, "size"),
                });
            }
        }
    }

    private void PopulateTodos(JsonElement arr)
    {
        PlanTodos.Clear();
        foreach (var item in arr.EnumerateArray())
        {
            PlanTodos.Add(new TodoPlanItem
            {
                Id = GetStr(item, "id"),
                Content = GetStr(item, "content"),
                Status = GetStr(item, "status", "pending"),
            });
        }
    }

    public async Task SetSandboxPolicyAsync(string policy)
    {
        JsonElement r = await _bridge.CallAsync(new { cmd = "set_sandbox_policy", policy });
        if (!GetBool(r, "ok"))
        {
            StatusBarText = "Sandbox update failed: " + GetStr(r, "error");
            return;
        }
        string sp = GetStr(r, "sandboxPolicy", policy);
        string sc = GetStr(r, "filesystemScope", "project");
        SandboxStatusText = GetStr(r, "sandboxStatus", sp);
        AllowOutsideWorkspace = GetBool(r, "allowOutsideWorkspace");
        AccessScopeLabel = GetStr(r, "accessScopeLabel", sc);
        _suppressSelectionSideEffects = true;
        try
        {
            SelectedSandboxPolicy = SandboxPolicies.FirstOrDefault(p => p.Value == sp) ?? SandboxPolicies[1];
            SelectedAccessScope = AccessScopes.FirstOrDefault(s => s.Value == sc) ?? AccessScopes[0];
        }
        finally
        {
            _suppressSelectionSideEffects = false;
        }
        AppendLog($"OS Sandbox policy set to '{sp}': {SandboxStatusText}");
        StatusBarText = $"OS Sandbox: {SandboxStatusText}";
    }

    public async Task AddAllowedFolderAsync(string folderPath)
    {
        if (string.IsNullOrWhiteSpace(folderPath)) return;
        var list = AllowedFolders.ToList();
        if (!list.Any(f => string.Equals(f, folderPath, StringComparison.OrdinalIgnoreCase)))
        {
            list.Add(folderPath);
        }
        await SyncAllowedFoldersAsync(list);
    }

    public async Task RemoveAllowedFolderAsync(string? folderPath)
    {
        if (string.IsNullOrWhiteSpace(folderPath)) return;
        var list = AllowedFolders.Where(f => !string.Equals(f, folderPath, StringComparison.OrdinalIgnoreCase)).ToList();
        await SyncAllowedFoldersAsync(list);
    }

    private async Task SyncAllowedFoldersAsync(List<string> folders)
    {
        JsonElement r = await _bridge.CallAsync(new { cmd = "set_allowed_folders", folders });
        if (!GetBool(r, "ok"))
        {
            StatusBarText = "Failed to update allowed folders: " + GetStr(r, "error");
            return;
        }
        AllowedFolders.Clear();
        if (r.TryGetProperty("allowedFolders", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var f in arr.EnumerateArray())
            {
                if (f.ValueKind == JsonValueKind.String && !string.IsNullOrEmpty(f.GetString()))
                    AllowedFolders.Add(f.GetString()!);
            }
        }
        AccessScopeLabel = GetStr(r, "accessScopeLabel", AccessScopeLabel);
        AppendLog($"Allowed folders updated ({AllowedFolders.Count} extra folder(s)).");
        StatusBarText = $"Access scope: {AccessScopeLabel}";
    }

    public async Task SaveCustomInstructionsAsync()
    {
        JsonElement r = await _bridge.CallAsync(new
        {
            cmd = "set_custom_instructions",
            instructions = CustomSystemInstructions,
            autoLoadProjectInstructions = AutoLoadProjectInstructions,
        });
        if (!GetBool(r, "ok"))
        {
            StatusBarText = "Failed to save instructions: " + GetStr(r, "error");
            return;
        }
        PopulateProjectInstructionFiles(r);
        AppendLog($"Saved global system instructions ({CustomSystemInstructions.Length} chars; {ProjectInstructionFiles.Count} project instruction file(s) active).");
        StatusBarText = "System instructions saved.";
    }

    public async Task CreateOrOpenDustcodeMdAsync()
    {
        if (string.IsNullOrEmpty(ProjectRoot)) return;
        string full = Path.Combine(ProjectRoot, "DUSTCODE.md");
        if (!File.Exists(full))
        {
            string starter = "# Project Instructions for DustCode\n\n- Build command:\n- Test command:\n- Coding rules:\n";
            await _bridge.CallAsync(new { cmd = "local_write_file", path = "DUSTCODE.md", content = starter });
            await RefreshProjectTreeAsync();
            await SaveCustomInstructionsAsync();
        }
        await OpenProjectFileAsync("DUSTCODE.md");
    }

    public async Task SaveGitHubAutomationAsync()
    {
        JsonElement r = await _bridge.CallAsync(new
        {
            cmd = "set_github_automation",
            enabled = GitHubAutoEnabled,
            autoApproveRead = GitHubAutoRead,
            autoApproveIssues = GitHubAutoIssues,
            autoApprovePrs = GitHubAutoPrs,
            autoApproveWorkflows = GitHubAutoWorkflows,
            allowLocalGhCli = GitHubAllowLocalCli,
        });
        if (GetBool(r, "ok"))
        {
            AppendLog($"GitHub Automation updated: enabled={GitHubAutoEnabled}, read={GitHubAutoRead}, issues={GitHubAutoIssues}, prs={GitHubAutoPrs}, workflows={GitHubAutoWorkflows}, local_gh={GitHubAllowLocalCli}");
            StatusBarText = GitHubAutoEnabled ? "Optional GitHub Automation saved (ENABLED)." : "Optional GitHub Automation saved (DISABLED).";
        }
    }

    public async Task SetAllGitHubAutomationAsync(bool enabled)
    {
        GitHubAutoEnabled = enabled;
        GitHubAutoRead = enabled;
        GitHubAutoIssues = enabled;
        GitHubAutoPrs = enabled;
        GitHubAutoWorkflows = enabled;
        GitHubAllowLocalCli = enabled;
        await SaveGitHubAutomationAsync();
    }

    public async Task SaveSecurityOptionsAsync()
    {
        JsonElement r = await _bridge.CallAsync(new
        {
            cmd = "set_security_options",
            redactSecrets = RedactSecrets,
            protectGitInternals = ProtectGitInternals,
        });
        if (GetBool(r, "ok"))
        {
            SandboxStatusText = GetStr(r, "sandboxStatus", SandboxStatusText);
            StatusBarText = $"Security updated: Secret Redaction={(RedactSecrets ? "ON" : "OFF")}, .git Guard={(ProtectGitInternals ? "ON" : "OFF")}";
            AppendLog(StatusBarText);
        }
    }

    public async Task RunSandboxSelfTestAsync()
    {
        SandboxSelfTestResult = "Running live OS kernel sandbox probes...";
        StatusBarText = "Running live OS sandbox self-test...";
        JsonElement r = await _bridge.CallAsync(new { cmd = "run_sandbox_selftest" });
        bool allOk = GetBool(r, "ok");
        string backend = GetStr(r, "primaryBackend", "unknown");
        var sb = new StringBuilder();
        sb.AppendLine($"Verdict: {(allOk ? "PASS" : "CHECK WARNINGS")}  (Backend: {backend})");
        if (r.TryGetProperty("checks", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var c in arr.EnumerateArray())
            {
                bool pass = GetBool(c, "passed");
                sb.AppendLine($"  [{(pass ? "OK" : "FAIL")}] {GetStr(c, "name")}: {GetStr(c, "detail")}");
            }
        }
        SandboxSelfTestResult = sb.ToString().TrimEnd();
        StatusBarText = allOk ? $"OS Sandbox self-test PASSED ({backend})" : "OS Sandbox self-test reported warnings (see Settings)";
        AppendLog("[Sandbox Self-Test]\n" + SandboxSelfTestResult);
    }

    public async Task RevokeSandboxAclsAsync()
    {
        JsonElement r = await _bridge.CallAsync(new { cmd = "revoke_sandbox_acls" });
        int count = r.TryGetProperty("revokedCount", out var rc) && rc.TryGetInt32(out var iv) ? iv : 0;
        string diag = GetStr(r, "diagnostics");
        StatusBarText = $"Revoked {count} DustCode sandbox ACL/label entries." + (string.IsNullOrEmpty(diag) ? "" : $" ({diag})");
        AppendLog(StatusBarText);
    }

    public async Task RefreshAuditLogAsync()
    {
        JsonElement r = await _bridge.CallAsync(new { cmd = "get_audit_log", limit = 100 });
        if (!GetBool(r, "ok")) return;
        var sb = new StringBuilder();
        sb.AppendLine("=== Security & Tool Audit Trail (latest entries) ===");
        if (r.TryGetProperty("entries", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            int n = 0;
            foreach (var e in arr.EnumerateArray())
            {
                string ts = GetStr(e, "timestamp");
                string tn = GetStr(e, "toolName");
                string dec = GetStr(e, "decision");
                string risk = GetStr(e, "riskLevel", "safe");
                string pol = GetStr(e, "sandboxPolicy");
                string sum = GetStr(e, "summary");
                long ms = GetLong(e, "durationMs");
                sb.AppendLine($"  {ts} | {tn} [{dec}/{risk}] ({pol}, {ms}ms) {sum}");
                n++;
            }
            if (n == 0) sb.AppendLine("  (no local tool executions recorded yet)");
        }
        AppendLog(sb.ToString().TrimEnd());
        StatusBarText = "Security audit trail loaded into Logs.";
    }

    public async Task RefreshGitDiffAsync()
    {
        StatusBarText = "Refreshing workspace Git diff...";
        JsonElement r = await _bridge.CallAsync(new { cmd = "local_git_diff", staged = false });
        string st = GetStr(r, "status");
        string df = GetStr(r, "diff");
        string combined = $"# Git Status\n{st}\n\n# Unstaged Diff\n{df}";
        var rec = new DiffRecord
        {
            Source = "Git Workspace Diff",
            DiffText = combined,
            EditedPath = "",
        };
        SessionDiffs.Insert(0, rec);
        SelectedDiff = rec;
        StatusBarText = "Workspace Git diff refreshed.";
    }

    public async Task ClearPlanTodosAsync()
    {
        await _bridge.CallAsync(new { cmd = "clear_plan_todos" });
        PlanTodos.Clear();
        StatusBarText = "Cleared active coding plan.";
    }

    public async Task RefreshBackgroundJobsAsync()
    {
        JsonElement r = await _bridge.CallAsync(new { cmd = "list_background_jobs" });
        if (!GetBool(r, "ok") || !r.TryGetProperty("jobs", out var arr)) return;
        BackgroundJobs.Clear();
        foreach (var j in arr.EnumerateArray())
        {
            BackgroundJobs.Add(new BackgroundJobItem
            {
                JobId = GetStr(j, "jobId"),
                Command = GetStr(j, "command"),
                SandboxBackend = GetStr(j, "sandboxBackend"),
                Running = GetBool(j, "running"),
                ExitCode = (int)GetLong(j, "exitCode", -1),
                TotalBytes = GetLong(j, "totalBytes"),
            });
        }
    }

    public async Task StopBackgroundJobAsync(BackgroundJobItem? job)
    {
        if (job == null) return;
        JsonElement r = await _bridge.CallAsync(new { cmd = "stop_background_job", jobId = job.JobId });
        StatusBarText = GetBool(r, "ok") ? $"Stopped {job.JobId}." : ("Stop failed: " + GetStr(r, "error"));
        await RefreshBackgroundJobsAsync();
    }

    public async Task RefreshPodsAsync()
    {
        if (!IsAuthenticated) return;
        PodStatusText = "Loading Pods...";
        JsonElement spacesRes = await _bridge.CallAsync(new { cmd = "list_spaces" });
        if (!GetBool(spacesRes, "ok") || !spacesRes.TryGetProperty("spaces", out var sArr))
        {
            string spErr = GetStr(spacesRes, "error", "Failed to fetch spaces");
            long spCode = GetLong(spacesRes, "statusCode");
            PodStatusText = spCode > 0 ? $"Failed to load Pods (HTTP {spCode}): {spErr}" : $"Failed to load Pods: {spErr}";
            AppendLog(PodStatusText);
            return;
        }

        _suppressSelectionSideEffects = true;
        try
        {
            string prevSpaceId = SelectedSpace?.SId ?? "";
            string prevPodId = SelectedPod?.SId ?? "";
            Spaces.Clear();
            Pods.Clear();
            Spaces.Add(new SpaceItem { SId = "", Name = "General (No Pod)", Kind = "none" });
            foreach (var s in sArr.EnumerateArray())
            {
                string kind = GetStr(s, "kind");
                var item = new SpaceItem
                {
                    SId = GetStr(s, "sId"),
                    Name = GetStr(s, "name"),
                    Kind = kind,
                    IsRestricted = GetBool(s, "isRestricted"),
                };
                if (kind == "project")
                {
                    Spaces.Add(item);
                    Pods.Add(item);
                }
                else if (kind == "regular" || kind == "global")
                {
                    Spaces.Add(item);
                }
            }
            SelectedSpace = Spaces.FirstOrDefault(x => x.SId == prevSpaceId) ?? Spaces[0];
            _selectedPod = Pods.FirstOrDefault(p => p.SId == prevPodId) ?? Pods.FirstOrDefault();
            RaisePropertyChanged(nameof(SelectedPod));
            PodStatusText = Pods.Count > 0
                ? $"{Pods.Count} Pod(s) available in this workspace"
                : "No Pods found in this workspace.";
        }
        finally
        {
            _suppressSelectionSideEffects = false;
        }

        if (_selectedPod != null)
        {
            await LoadPodDetailsAsync(_selectedPod);
        }
        else
        {
            PodConversations.Clear();
            PodFiles.Clear();
            SelectedPodDescription = "";
        }
    }

    public async Task ReconnectMcpAsync()
    {
        if (!IsAuthenticated) return;
        StatusBarText = "Reconnecting local MCP bridge...";
        JsonElement mcp = await _bridge.CallAsync(new { cmd = "start_mcp_bridge", force = true });
        ApplyMcpStatusJson(mcp);
        AppendLog("Reconnected MCP: " + GetStr(mcp, "note"));
        await RefreshMcpDiagnosticsAsync();
        StatusBarText = McpStatusText;
    }

    public async Task<string> RefreshMcpDiagnosticsAsync()
    {
        JsonElement d = await _bridge.CallAsync(new { cmd = "get_mcp_diagnostics" });
        if (!GetBool(d, "ok")) return "Failed to read MCP diagnostics.";
        ApplyMcpStatusJson(d);
        var sb = new System.Text.StringBuilder();
        sb.AppendLine($"MCP State: {GetStr(d, "state", "disconnected")}");
        sb.AppendLine($"Server ID: {GetStr(d, "serverId", "(none)")}");
        sb.AppendLine($"SSE Connected: {GetBool(d, "sseConnected")} (HTTP {GetLong(d, "lastSseStatus")})");
        sb.AppendLine($"Handshake / tools/list: init={GetLong(d, "initializeCount")}, tools/list={GetLong(d, "toolsListCount")}, calls={GetLong(d, "toolCallCount")} (last /results HTTP {GetLong(d, "lastResultStatus")})");
        sb.AppendLine($"Workspace: {GetStr(d, "workdir")}");
        sb.AppendLine($"Access Scope: {GetStr(d, "accessScopeLabel")}");
        sb.AppendLine($"Approval Mode: {GetStr(d, "approvalMode")}");
        string lastErr = GetStr(d, "lastError");
        if (!string.IsNullOrEmpty(lastErr)) sb.AppendLine($"Last Error: {lastErr}");
        if (d.TryGetProperty("recentEvents", out var evs) && evs.ValueKind == JsonValueKind.Array && evs.GetArrayLength() > 0)
        {
            sb.AppendLine("Recent MCP Wire Events:");
            foreach (var item in evs.EnumerateArray())
            {
                if (item.ValueKind == JsonValueKind.String) sb.AppendLine("  " + item.GetString());
            }
        }
        string summary = sb.ToString().Trim();
        McpDiagnosticsSummary = summary;
        return summary;
    }

    private void ApplyMcpStatusJson(JsonElement ev)
    {
        string state = GetStr(ev, "state", GetBool(ev, "active") ? "registered" : "disconnected");
        string sid = GetStr(ev, "serverId");
        bool sseOk = GetBool(ev, "sseConnected");
        bool toolsOk = GetBool(ev, "toolsListed");
        long initCnt = GetLong(ev, "initializeCount");
        long listCnt = GetLong(ev, "toolsListCount");
        long callCnt = GetLong(ev, "toolCallCount");
        string lastErr = GetStr(ev, "lastError");

        McpState = state;
        IsMcpActive = GetBool(ev, "active") || GetBool(ev, "running");

        if (state == "active" || toolsOk)
        {
            McpStatusText = callCnt > 0
                ? $"Native MCP Active (24 tools, {callCnt} calls)"
                : "Native MCP Active (24 local tools connected)";
        }
        else if (state == "listening" || sseOk)
        {
            McpStatusText = "Native MCP Ready (SSE Connected, awaiting first turn)";
        }
        else if (state == "registered")
        {
            McpStatusText = "MCP Registered (Connecting SSE...)";
        }
        else if (state == "error")
        {
            McpStatusText = "MCP Error - Hybrid Local Bridge Active";
        }
        else
        {
            McpStatusText = "Local Tool Bridge Active";
        }

        McpDiagnosticsSummary = $"State: {state} | SSE: {(sseOk ? "OK" : "pending")} | init: {initCnt} | tools/list: {listCnt} | calls: {callCnt}" +
            (string.IsNullOrEmpty(sid) ? "" : $"\nServer: {sid}") +
            (string.IsNullOrEmpty(lastErr) ? "" : $"\nError: {lastErr}");
    }

    public async Task RefreshProjectTreeAsync()
    {
        JsonElement res = await _bridge.CallAsync(new { cmd = "local_list_tree", maxEntries = 800 });
        if (!GetBool(res, "ok")) return;
        ProjectRoot = GetStr(res, "root", ProjectRoot);
        _allProjectFiles.Clear();
        if (res.TryGetProperty("entries", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var e in arr.EnumerateArray())
            {
                _allProjectFiles.Add(new ProjectFileItem
                {
                    RelativePath = GetStr(e, "path"),
                    IsDir = GetBool(e, "isDir"),
                    Size = GetLong(e, "size"),
                });
            }
        }
        ApplyFileFilter();
    }

    private void ApplyFileFilter()
    {
        ProjectFiles.Clear();
        string q = _fileFilterText.Trim();
        foreach (var item in _allProjectFiles)
        {
            if (string.IsNullOrEmpty(q) || item.RelativePath.Contains(q, StringComparison.OrdinalIgnoreCase))
            {
                ProjectFiles.Add(item);
            }
        }
    }

    private void ApplyConversationFilter()
    {
        Conversations.Clear();
        string q = _conversationFilterText.Trim();
        foreach (var item in _allConversations)
        {
            if (string.IsNullOrEmpty(q) || item.Title.Contains(q, StringComparison.OrdinalIgnoreCase))
            {
                Conversations.Add(item);
            }
        }
    }

    public async Task OpenProjectFileAsync(string relativePath)
    {
        JsonElement res = await _bridge.CallAsync(new { cmd = "local_read_file", path = relativePath });
        if (!GetBool(res, "ok"))
        {
            StatusBarText = "Cannot open file: " + GetStr(res, "error");
            return;
        }
        SelectedFilePath = relativePath;
        if (!OpenEditorTabs.Contains(relativePath)) OpenEditorTabs.Insert(0, relativePath);
        _editorContent = GetStr(res, "content");
        RaisePropertyChanged(nameof(EditorContent));
        EditorDirty = false;
        IsWorkbenchVisible = true;
        StatusBarText = $"Opened {relativePath}";
    }

    public async Task SaveEditorFileAsync()
    {
        if (string.IsNullOrEmpty(SelectedFilePath)) return;
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "local_write_file",
            path = SelectedFilePath,
            content = EditorContent,
        });
        if (!GetBool(res, "ok"))
        {
            StatusBarText = "Save failed: " + GetStr(res, "error");
            return;
        }
        EditorDirty = false;
        string diff = GetStr(res, "diff");
        if (!string.IsNullOrWhiteSpace(diff))
        {
            var rec = new DiffRecord { Source = $"Editor: {SelectedFilePath}", DiffText = diff };
            SessionDiffs.Insert(0, rec);
            SelectedDiff = rec;
        }
        StatusBarText = $"Saved {SelectedFilePath}";
    }

    public async Task AttachLocalFileAsync(string fullPath)
    {
        if (!IsAuthenticated)
        {
            StatusBarText = "Sign in first to upload attachments to Dust.tt.";
            return;
        }
        StatusBarText = $"Uploading {Path.GetFileName(fullPath)} to Dust.tt...";
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "upload_file",
            path = fullPath,
            conversationId = ActiveConversationId,
        });
        if (!GetBool(res, "ok") || !res.TryGetProperty("file", out var f))
        {
            StatusBarText = "Upload failed: " + GetStr(res, "error");
            return;
        }
        PendingAttachments.Add(new AttachmentItem
        {
            SId = GetStr(f, "sId"),
            Filename = GetStr(f, "filename"),
            ContentType = GetStr(f, "contentType"),
            Size = GetLong(f, "size"),
        });
        StatusBarText = $"Attached {GetStr(f, "filename")}";
    }

    public async Task RunTerminalCommandAsync()
    {
        string cmd = TerminalCommand.Trim();
        if (string.IsNullOrEmpty(cmd) || IsTerminalRunning) return;

        IsTerminalRunning = true;
        TerminalOutput += $"\n$ {cmd}\n";
        StatusBarText = $"Running: {cmd}";
        try
        {
            JsonElement res = await _bridge.CallAsync(new
            {
                cmd = "local_run_command",
                command = cmd,
                cwd = ".",
                timeoutSec = 0,
            });
            string output = GetStr(res, "output");
            TerminalOutput += output + "\n";
            StatusBarText = GetBool(res, "ok") ? "Terminal command finished." : "Terminal command failed.";
        }
        finally
        {
            IsTerminalRunning = false;
        }
    }

    public void SendTerminalOutputToAi()
    {
        if (string.IsNullOrWhiteSpace(TerminalOutput)) return;
        string tail = TerminalOutput.Length > 8000
            ? TerminalOutput[^8000..]
            : TerminalOutput;
        PromptText = $"Diagnose and fix the errors from this terminal output in my project:\n\n```\n{tail.Trim()}\n```";
    }


    public async Task LoadPodDetailsAsync(SpaceItem pod)
    {
        if (pod == null || string.IsNullOrEmpty(pod.SId)) return;
        PodStatusText = $"Loading Pod '{pod.Name}'...";
        JsonElement res = await _bridge.CallAsync(new { cmd = "get_pod_details", podId = pod.SId });
        if (!GetBool(res, "ok"))
        {
            PodStatusText = "Failed to load Pod: " + GetStr(res, "error");
            return;
        }
        SelectedPodDescription = GetStr(res, "description");
        PodConversations.Clear();
        if (res.TryGetProperty("conversations", out var cArr) && cArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var c in cArr.EnumerateArray())
            {
                PodConversations.Add(new ConversationItem
                {
                    SId = GetStr(c, "sId"),
                    Title = GetStr(c, "title", "Untitled conversation"),
                    SpaceId = pod.SId,
                    Updated = GetLong(c, "updated"),
                });
            }
        }
        PodFiles.Clear();
        if (res.TryGetProperty("files", out var fArr) && fArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var f in fArr.EnumerateArray())
            {
                PodFiles.Add(new PodFileItem
                {
                    FileName = GetStr(f, "fileName"),
                    Path = GetStr(f, "path"),
                    ContentType = GetStr(f, "contentType"),
                    FileId = GetStr(f, "fileId"),
                    SizeBytes = GetLong(f, "sizeBytes"),
                    IsDirectory = GetBool(f, "isDirectory"),
                });
            }
        }
        PodStatusText = $"Pod '{pod.Name}': {PodConversations.Count} chat(s), {PodFiles.Count} file(s)";
    }

    public async Task StartNewPodChatAsync(SpaceItem? pod)
    {
        if (pod != null && pod.Kind == "project")
        {
            SelectedSpace = Spaces.FirstOrDefault(s => s.SId == pod.SId) ?? pod;
            await SyncSessionToNativeAsync();
        }
        StartNewConversation();
        if (pod != null)
        {
            ActiveConversationTitle = $"New chat in Pod: {pod.Name}";
            StatusBarText = $"New conversation scoped to Pod '{pod.Name}'.";
        }
    }

    public async Task OpenPodFileAsync(PodFileItem file)
    {
        if (file == null || file.IsDirectory) return;
        if (string.IsNullOrEmpty(file.FileId))
        {
            StatusBarText = $"Pod file '{file.Path}' has no downloadable fileId (use a Pod agent to read it).";
            return;
        }
        StatusBarText = $"Downloading Pod file {file.Path}...";
        JsonElement res = await _bridge.CallAsync(new { cmd = "download_dust_file", fileId = file.FileId });
        if (!GetBool(res, "ok"))
        {
            StatusBarText = "Pod file download failed: " + GetStr(res, "error");
            return;
        }
        SelectedFilePath = $"[Pod] {file.Path}";
        _editorContent = GetStr(res, "content");
        RaisePropertyChanged(nameof(EditorContent));
        EditorDirty = false;
        IsWorkbenchVisible = true;
        StatusBarText = $"Opened Pod file preview: {file.Path}";
    }

    public async Task UploadFileToPodAsync(SpaceItem pod, string localFilePath)
    {
        if (pod == null || string.IsNullOrEmpty(pod.SId)) return;
        string relName = Path.GetFileName(localFilePath);
        StatusBarText = $"Uploading {relName} to Pod '{pod.Name}'...";
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "upload_pod_file",
            podId = pod.SId,
            localPath = localFilePath,
            podPath = relName,
        });
        if (!GetBool(res, "ok"))
        {
            StatusBarText = "Pod upload failed: " + GetStr(res, "error");
            return;
        }
        StatusBarText = $"Uploaded {relName} into Pod '{pod.Name}'.";
        await LoadPodDetailsAsync(pod);
    }

    public async Task RevertDiffAsync(DiffRecord? diff)
    {
        if (diff == null || !diff.CanRevert) return;
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "local_revert_file",
            path = diff.EditedPath,
            previousContent = diff.PreviousContent,
            hadPreviousFile = diff.HadPreviousFile,
        });
        if (!GetBool(res, "ok"))
        {
            StatusBarText = "Revert failed: " + GetStr(res, "error");
            return;
        }
        StatusBarText = $"Reverted {diff.EditedPath} ({GetStr(res, "reverted")}).";
        AppendLog(StatusBarText);
        await RefreshProjectTreeAsync();
        if (SelectedFilePath == diff.EditedPath && diff.HadPreviousFile)
        {
            await OpenProjectFileAsync(diff.EditedPath);
        }
    }

    public async Task RunQuickTerminalCommandAsync(string command)
    {
        TerminalCommand = command;
        await RunTerminalCommandAsync();
    }

    public async Task LogoutAsync()
    {
        await _bridge.CallAsync(new { cmd = "logout" });
        Workspaces.Clear();
        Agents.Clear();
        Spaces.Clear();
        Spaces.Add(new SpaceItem { SId = "", Name = "General (No Pod)", Kind = "none" });
        SelectedSpace = Spaces[0];
        Pods.Clear();
        PodConversations.Clear();
        PodFiles.Clear();
        SelectedPod = null;
        SelectedPodDescription = "";
        PodStatusText = "Signed out.";
        WorkspaceTools.Clear();
        Conversations.Clear();
        _allConversations.Clear();
        StartNewConversation();
        await RefreshFromConfigAsync();
    }

    private void OnNativeEvent(JsonElement ev)
    {
        _dispatcher.BeginInvoke(() => HandleNativeEventOnUiThread(ev));
    }

    private void HandleNativeEventOnUiThread(JsonElement ev)
    {
        string kind = GetStr(ev, "event");
        switch (kind)
        {
            case "token":
                if (_activeAssistantMsg != null)
                {
                    string chunk = GetStr(ev, "text");
                    _activeAssistantMsg.StatusText = "";
                    _activeAssistantMsg.Content += chunk;
                    long dt = Math.Max(1, (chunk.Length + 2) / 4);
                    _turnOutputTokensEst += dt;
                    SessionOutputTokensEst += dt;
                    MessagesUpdated?.Invoke();
                }
                break;

            case "thought":
                if (_activeAssistantMsg != null)
                {
                    string chunk = GetStr(ev, "text");
                    _activeAssistantMsg.Thoughts += chunk;
                    long dt = Math.Max(1, (chunk.Length + 2) / 4);
                    _turnReasoningTokensEst += dt;
                    SessionReasoningTokensEst += dt;
                }
                break;

            case "status":
            {
                string st = GetStr(ev, "text");
                StatusBarText = st;
                if (_activeAssistantMsg != null) _activeAssistantMsg.StatusText = st;
                break;
            }

            case "conversation_title":
                ActiveConversationTitle = GetStr(ev, "title", ActiveConversationTitle);
                break;

            case "server_tool":
                if (_activeAssistantMsg != null)
                {
                    string phase = GetStr(ev, "phase");
                    string tname = GetStr(ev, "toolName", "workspace_tool");
                    string sname = GetStr(ev, "serverName");
                    string detail = GetStr(ev, "detail");
                    var existing = _activeAssistantMsg.ToolActivities.LastOrDefault(t => t.ToolName == tname && t.Status == "running");
                    if (phase == "agent_action_success" && existing != null)
                    {
                        existing.Status = "completed";
                    }
                    else if (phase == "tool_error")
                    {
                        if (existing != null) { existing.Status = "error"; existing.Output = detail; }
                        else _activeAssistantMsg.ToolActivities.Add(new ToolActivityItem { Kind = "Dust Tool", ToolName = tname, ServerName = sname, Status = "error", Output = detail });
                    }
                    else
                    {
                        _activeAssistantMsg.ToolActivities.Add(new ToolActivityItem
                        {
                            Kind = "Dust Tool",
                            ToolName = tname,
                            ServerName = sname,
                            Detail = detail,
                            Status = phase == "agent_action_success" ? "completed" : "running",
                        });
                    }
                    _activeAssistantMsg.NotifyToolsChanged();
                    MessagesUpdated?.Invoke();
                }
                break;

            case "local_tool":
            {
                string phase = GetStr(ev, "phase");
                string tname = GetStr(ev, "toolName");
                string diff = GetStr(ev, "diff");
                string output = GetStr(ev, "output");
                bool ok = GetBool(ev, "ok");
                bool denied = GetBool(ev, "denied");

                if (_activeAssistantMsg != null)
                {
                    var existing = _activeAssistantMsg.ToolActivities.LastOrDefault(t => t.Kind == "Local Tool" && t.ToolName == tname && t.Status == "running");
                    if (phase == "started")
                    {
                        _activeAssistantMsg.ToolActivities.Add(new ToolActivityItem
                        {
                            Kind = "Local Tool",
                            ToolName = tname,
                            Detail = GetStr(ev, "args"),
                            Status = "running",
                        });
                    }
                    else
                    {
                        var target = existing ?? new ToolActivityItem { Kind = "Local Tool", ToolName = tname };
                        target.Status = denied ? "denied" : (ok ? "completed" : "error");
                        target.Output = output.Length > 2000 ? output[..2000] + "\n... [truncated]" : output;
                        target.Diff = diff;
                        if (existing == null) _activeAssistantMsg.ToolActivities.Add(target);
                    }
                    _activeAssistantMsg.NotifyToolsChanged();
                    MessagesUpdated?.Invoke();
                }

                if (!string.IsNullOrWhiteSpace(diff))
                {
                    var rec = new DiffRecord
                    {
                        Source = $"AI: {tname}" + (string.IsNullOrEmpty(GetStr(ev, "editedPath")) ? "" : $" ({GetStr(ev, "editedPath")})"),
                        DiffText = diff,
                        EditedPath = GetStr(ev, "editedPath"),
                        PreviousContent = GetStr(ev, "previousContent"),
                        HadPreviousFile = GetBool(ev, "hadPreviousFile", true),
                    };
                    SessionDiffs.Insert(0, rec);
                    SelectedDiff = rec;
                    _ = RefreshProjectTreeAsync();
                }
                break;
            }

            case "local_approval_request":
                PendingApprovals.Add(new PendingApprovalItem
                {
                    RequestId = GetStr(ev, "requestId"),
                    IsServerAction = false,
                    Title = $"Allow local tool: {GetStr(ev, "toolName")}",
                    Subtitle = GetStr(ev, "summary"),
                    Preview = GetStr(ev, "preview"),
                    RiskLevel = GetStr(ev, "riskLevel", "safe"),
                    RequiresExplicitConfirm = GetBool(ev, "requiresExplicitConfirm"),
                });
                MessagesUpdated?.Invoke();
                break;

            case "server_approval_request":
                PendingApprovals.Add(new PendingApprovalItem
                {
                    RequestId = GetStr(ev, "requestId"),
                    IsServerAction = true,
                    Title = $"Allow Dust workspace tool: {GetStr(ev, "toolName")}",
                    Subtitle = $"Server: {GetStr(ev, "serverName", "Dust")}   Stake: {GetStr(ev, "stake", "action")}",
                    Preview = GetStr(ev, "inputs"),
                });
                MessagesUpdated?.Invoke();
                break;

            case "user_question_request":
            {
                var q = new PendingQuestionItem
                {
                    RequestId = GetStr(ev, "requestId"),
                    Question = GetStr(ev, "question"),
                    Context = GetStr(ev, "context"),
                    MultiSelect = GetBool(ev, "multiSelect"),
                };
                if (ev.TryGetProperty("options", out var opts) && opts.ValueKind == JsonValueKind.Array)
                {
                    int idx = 0;
                    foreach (var o in opts.EnumerateArray())
                    {
                        q.Options.Add(new QuestionChoiceItem
                        {
                            Index = idx++,
                            Label = GetStr(o, "label"),
                            Description = GetStr(o, "description"),
                        });
                    }
                }
                PendingQuestions.Add(q);
                MessagesUpdated?.Invoke();
                break;
            }

            case "personal_auth_required":
                PendingPersonalAuths.Add(new PersonalAuthPromptItem
                {
                    MessageId = GetStr(ev, "messageId"),
                    ServerName = GetStr(ev, "serverName"),
                    Provider = GetStr(ev, "provider"),
                    ToolName = GetStr(ev, "toolName"),
                    Message = GetStr(ev, "message"),
                });
                MessagesUpdated?.Invoke();
                break;

            case "mcp_status":
                ApplyMcpStatusJson(ev);
                break;

            case "log":
                AppendLog(GetStr(ev, "text"));
                break;

            case "todo_updated":
                if (ev.TryGetProperty("todos", out var tArr) && tArr.ValueKind == JsonValueKind.Array)
                {
                    PopulateTodos(tArr);
                }
                break;

            case "coding_diagnostics":
                if (ev.TryGetProperty("verification", out var vEv) && vEv.ValueKind == JsonValueKind.Object)
                {
                    ApplyVerificationJson(vEv);
                }
                break;

            case "turn_finished":
            {
                IsStreaming = false;
                bool ok = GetBool(ev, "ok");
                bool cancelled = GetBool(ev, "cancelled");
                string cid = GetStr(ev, "conversationId");
                string errMsg = GetStr(ev, "error");
                if (!string.IsNullOrEmpty(cid)) ActiveConversationId = cid;

                if (_activeAssistantMsg != null)
                {
                    _activeAssistantMsg.IsStreaming = false;
                    _activeAssistantMsg.StatusText = "";
                    _activeAssistantMsg.MessageId = GetStr(ev, "agentMessageId");
                    if (!ok && !cancelled && !string.IsNullOrEmpty(errMsg))
                    {
                        _activeAssistantMsg.IsError = true;
                        if (string.IsNullOrWhiteSpace(_activeAssistantMsg.Content))
                        {
                            _activeAssistantMsg.Content = "Error: " + errMsg;
                        }
                        else
                        {
                            _activeAssistantMsg.Content += "\n\n[Error: " + errMsg + "]";
                        }
                    }
                    else if (cancelled)
                    {
                        _activeAssistantMsg.Content += "\n\n[Generation cancelled]";
                    }
                }
                if (_activeAssistantMsg != null)
                {
                    long turnTot = _turnPromptTokensEst + _turnOutputTokensEst + _turnReasoningTokensEst;
                    _activeAssistantMsg.TokenSummary = $"~{turnTot:N0} tok (in ~{_turnPromptTokensEst} / out ~{_turnOutputTokensEst}" +
                                                       (_turnReasoningTokensEst > 0 ? $" / think ~{_turnReasoningTokensEst})" : ")");
                }
                StatusBarText = ok ? "Ready" : (cancelled ? "Cancelled" : "Error: " + errMsg);
                MessagesUpdated?.Invoke();
                _ = RefreshConversationsListOnlyAsync();
                _ = RefreshConversationConsumptionAsync();
                break;
            }
        }
    }

    private async Task RefreshConversationsListOnlyAsync()
    {
        JsonElement convsRes = await _bridge.CallAsync(new { cmd = "list_conversations" });
        if (GetBool(convsRes, "ok") && convsRes.TryGetProperty("conversations", out var cArr))
        {
            _allConversations.Clear();
            foreach (var c in cArr.EnumerateArray())
            {
                _allConversations.Add(new ConversationItem
                {
                    SId = GetStr(c, "sId"),
                    Title = GetStr(c, "title", "Untitled conversation"),
                    SpaceId = GetStr(c, "spaceId"),
                    Updated = GetLong(c, "updated"),
                });
            }
            ApplyConversationFilter();
        }
    }

    public void AppendLog(string line)
    {
        if (string.IsNullOrWhiteSpace(line)) return;
        string stamped = $"[{DateTime.Now:HH:mm:ss}] {line}";
        _logLines.Add(stamped);
        if (_logLines.Count > 600)
        {
            _logLines.RemoveRange(0, _logLines.Count - 400);
        }
        string entry = stamped + "\n";
        if (LogsText.Length > 25000)
        {
            LogsText = LogsText[^15000..] + entry;
        }
        else
        {
            LogsText += entry;
        }
        RaisePropertyChanged(nameof(FilteredLogsText));
    }

    private void InitCommandPalette()
    {
        _allPaletteCommands.Clear();
        _allPaletteCommands.AddRange(new[]
        {
            new CommandPaletteItem { CommandId = "unrestricted", Title = "Toggle Unrestricted Auto (Zero Prompts)", Subtitle = "Auto-execute local files, commands, Git, and Dust workspace tools without prompts", Shortcut = "/yolo" },
            new CommandPaletteItem { CommandId = "credits", Title = "Refresh Credits, Token Usage & Analytics", Subtitle = "Fetch exact Dust.tt conversation consumption & workspace analytics", Shortcut = "/credits" },
            new CommandPaletteItem { CommandId = "open_credits_web", Title = "Open Dust.tt Credits & Billing in Browser", Subtitle = "Inspect personal seat balance & top-ups on dust.tt", Shortcut = "Web" },
            new CommandPaletteItem { CommandId = "sandbox_selftest", Title = "Run Live OS Sandbox Self-Test", Subtitle = "Verify AppContainer / Landlock / Seccomp-BPF kernel isolation", Shortcut = "Shield" },
            new CommandPaletteItem { CommandId = "branch", Title = "Branch Conversation", Subtitle = "Start a new conversation seeded with context summary from this chat", Shortcut = "/branch" },
            new CommandPaletteItem { CommandId = "share", Title = "Manage Conversation Sharing", Subtitle = "View & edit members/groups with access to this Dust conversation", Shortcut = "/share" },
            new CommandPaletteItem { CommandId = "export_md", Title = "Export Conversation to Markdown", Subtitle = "Save full conversation + reasoning to your project folder", Shortcut = "/export" },
            new CommandPaletteItem { CommandId = "new_chat", Title = "New Conversation", Subtitle = "Start a fresh Dust conversation", Shortcut = "Ctrl+N" },
            new CommandPaletteItem { CommandId = "verify_local", Title = "Build & Verify Project Locally", Subtitle = "Incremental build, structured error parser, and tests (no forced timeout)", Shortcut = "/verify" },
            new CommandPaletteItem { CommandId = "github_compile", Title = "Compile Project on GitHub Actions", Subtitle = "Sync source to GitHub, run cloud build, parse errors & fetch artifacts", Shortcut = "/cloudbuild" },
            new CommandPaletteItem { CommandId = "analyze_repo", Title = "Analyze Repository & Compilers", Subtitle = "Index languages, build systems, local compilers, GitHub workflows & symbols", Shortcut = "/analyze" },
            new CommandPaletteItem { CommandId = "rollback_turn", Title = "Rollback Last Turn Edits", Subtitle = "Atomically revert all files modified in the latest edit transaction", Shortcut = "/rollback" },
            new CommandPaletteItem { CommandId = "git_diff", Title = "Refresh Live Git Diff", Subtitle = "Inspect current workspace git diff in Workbench -> Diffs", Shortcut = "Git" },
            new CommandPaletteItem { CommandId = "mcp_diag", Title = "Inspect Local MCP Diagnostics", Subtitle = "View live Client-Side MCP handshake, SSE & tool call metrics", Shortcut = "Ctrl+Shift+D" },
            new CommandPaletteItem { CommandId = "refresh_all", Title = "Refresh Workspace, Pods, Skills & Files", Subtitle = "Reload agents, Pods, tools, skills, triggers, and local files", Shortcut = "/refresh" },
        });
        RefreshPaletteFilter();
    }

    private void RefreshPaletteFilter()
    {
        FilteredPaletteCommands.Clear();
        string q = _commandPaletteFilter.Trim();
        foreach (var item in _allPaletteCommands)
        {
            if (string.IsNullOrEmpty(q) ||
                item.Title.Contains(q, StringComparison.OrdinalIgnoreCase) ||
                item.Subtitle.Contains(q, StringComparison.OrdinalIgnoreCase) ||
                item.Shortcut.Contains(q, StringComparison.OrdinalIgnoreCase))
            {
                FilteredPaletteCommands.Add(item);
            }
        }
    }

    public async Task ExecutePaletteCommandAsync(CommandPaletteItem? item)
    {
        if (item == null) return;
        IsCommandPaletteOpen = false;
        switch (item.CommandId)
        {
            case "unrestricted":
                ApprovalMode = IsUnrestrictedAuto ? "suggest" : "unrestricted-auto";
                break;
            case "credits":
                await RefreshConversationConsumptionAsync();
                await RefreshCreditsAndAnalyticsAsync();
                break;
            case "open_credits_web":
                OpenDustCreditsInBrowser();
                break;
            case "sandbox_selftest":
                await RunSandboxSelfTestAsync();
                break;
            case "branch":
                await BranchConversationFromAsync(null);
                break;
            case "share":
                IsSharePanelOpen = true;
                await RefreshSharingAsync();
                break;
            case "export_md":
                await ExportConversationAsync("markdown");
                break;
            case "new_chat":
                StartNewConversation();
                break;
            case "verify_local":
                await VerifyProjectLocallyAsync(false);
                break;
            case "github_compile":
                await RunGitHubCloudCompileAsync("sync_and_compile", downloadArtifacts: false);
                break;
            case "analyze_repo":
                await AnalyzeProjectAsync();
                break;
            case "rollback_turn":
                await RollbackLastTurnAsync();
                break;
            case "git_diff":
                await RefreshGitDiffAsync();
                break;
            case "mcp_diag":
                await RefreshMcpDiagnosticsAsync();
                break;
            case "refresh_all":
                await LoadWorkspaceDataAsync();
                await RefreshProjectTreeAsync();
                break;
        }
    }

    public void CloseEditorTab(string path)
    {
        OpenEditorTabs.Remove(path);
        if (SelectedFilePath == path)
        {
            SelectedFilePath = OpenEditorTabs.FirstOrDefault() ?? "";
            if (!string.IsNullOrEmpty(SelectedFilePath))
            {
                _ = OpenProjectFileAsync(SelectedFilePath);
            }
            else
            {
                _editorContent = "";
                RaisePropertyChanged(nameof(EditorContent));
                EditorDirty = false;
            }
        }
    }

    public async Task RefreshConversationConsumptionAsync()
    {
        if (!IsAuthenticated || string.IsNullOrEmpty(ActiveConversationId)) return;
        JsonElement res = await _bridge.CallAsync(new { cmd = "get_conversation_consumption", conversationId = ActiveConversationId });
        if (!GetBool(res, "ok") || !res.TryGetProperty("consumption", out var cons)) return;

        double prev = _conversationBilledCredits;
        double billed = GetDouble(cons, "billedCredits", 0);
        if (billed > prev) _sessionCreditsAccumulated += (billed - prev);
        ConversationBilledCredits = billed;
        ConversationAgentWorkCredits = GetDouble(cons, "agentWorkCredits", 0);

        ConsumptionModels.Clear();
        if (cons.TryGetProperty("models", out var mArr) && mArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var m in mArr.EnumerateArray())
            {
                ConsumptionModels.Add(new ConsumptionModelRow
                {
                    DisplayName = GetStr(m, "displayName", GetStr(m, "modelId")),
                    ProviderId = GetStr(m, "providerId"),
                    AttributedCredits = GetDouble(m, "attributedCredits", 0),
                });
            }
        }

        double toolSum = 0;
        ConsumptionTools.Clear();
        if (cons.TryGetProperty("tools", out var tArr) && tArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var t in tArr.EnumerateArray())
            {
                double ac = GetDouble(t, "attributedCredits", 0);
                toolSum += ac;
                ConsumptionTools.Add(new ConsumptionToolRow
                {
                    Label = GetStr(t, "label", GetStr(t, "toolName", "tool")),
                    ToolName = GetStr(t, "toolName"),
                    CallCount = GetLong(t, "callCount", 0),
                    AttributedCredits = ac,
                    DirectCredits = GetDouble(t, "directCredits", 0),
                });
            }
        }
        ConversationToolCredits = toolSum;

        ConsumptionAgents.Clear();
        if (cons.TryGetProperty("agents", out var aArr) && aArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var a in aArr.EnumerateArray())
            {
                ConsumptionAgents.Add(new ConsumptionAgentRow
                {
                    Name = GetStr(a, "name", GetStr(a, "agentId")),
                    BilledCredits = GetDouble(a, "billedCredits", 0),
                    AgentWorkCredits = GetDouble(a, "agentWorkCredits", 0),
                });
            }
        }
        NotifyCreditComputed();
    }

    public async Task RefreshCreditsAndAnalyticsAsync(int days = 30)
    {
        if (!IsAuthenticated) return;
        JsonElement res = await _bridge.CallAsync(new { cmd = "get_credits_and_analytics", days });
        if (!GetBool(res, "ok") || !res.TryGetProperty("summary", out var sum)) return;

        if (GetBool(sum, "hasLiveBalance"))
        {
            _apiRemainingCredits = GetDouble(sum, "apiRemainingCredits", -1);
            _apiTotalCredits = GetDouble(sum, "apiTotalCredits", -1);
        }
        else
        {
            _apiRemainingCredits = -1;
            _apiTotalCredits = -1;
        }
        CreditsBalanceNote = GetStr(sum, "balanceNote");
        WorkspaceAnalyticsNote = GetStr(sum, "analyticsNote");
        Workspace30dCredits = GetDouble(sum, "workspaceTotalCredits", 0);

        TopAnalyticsAgents.Clear();
        if (sum.TryGetProperty("topAgents", out var aArr) && aArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var a in aArr.EnumerateArray())
            {
                TopAnalyticsAgents.Add(new AnalyticsUsageRow
                {
                    Name = GetStr(a, "name"),
                    Messages = GetLong(a, "messages", 0),
                    Credits = GetDouble(a, "credits", 0),
                });
            }
        }

        TopAnalyticsUsers.Clear();
        if (sum.TryGetProperty("topUsers", out var uArr) && uArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var u in uArr.EnumerateArray())
            {
                TopAnalyticsUsers.Add(new AnalyticsUsageRow
                {
                    Name = GetStr(u, "name", GetStr(u, "email")),
                    Messages = GetLong(u, "messages", 0),
                    Credits = GetDouble(u, "credits", 0),
                });
            }
        }
        NotifyCreditComputed();
    }

    public async Task SaveCreditBudgetAsync()
    {
        double bud = 0;
        double.TryParse(CreditBudgetInput.Trim(), System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out bud);
        if (bud <= 0 && SelectedCreditSeat != null && SelectedCreditSeat.DefaultBudget > 0)
        {
            bud = SelectedCreditSeat.DefaultBudget;
        }
        double rem = -1;
        if (!string.IsNullOrWhiteSpace(CreditRemainingInput) &&
            double.TryParse(CreditRemainingInput.Trim(), System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double parsedRem) &&
            parsedRem >= 0)
        {
            rem = parsedRem;
            _sessionCreditsAccumulated = 0;
        }
        _creditMonthlyBudget = bud;
        _creditRemainingOverride = rem;
        await _bridge.CallAsync(new
        {
            cmd = "set_credit_budget",
            seatTier = SelectedCreditSeat?.Value ?? "",
            monthlyBudget = bud,
            remainingOverride = rem,
        });
        NotifyCreditComputed();
        StatusBarText = $"Saved credit budget tracker ({CreditsRemainingDisplay}).";
    }

    public void OpenDustCreditsInBrowser()
    {
        try
        {
            string ws = SelectedWorkspace?.SId ?? "";
            string url = string.IsNullOrEmpty(ws) ? ApiBaseUrl : $"{ApiBaseUrl}/w/{ws}/members";
            Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
        }
        catch { }
    }

    public async Task SubmitMessageFeedbackAsync(ChatMessageItem msg, string direction)
    {
        if (string.IsNullOrEmpty(ActiveConversationId) || string.IsNullOrEmpty(msg.MessageId)) return;
        if (msg.FeedbackThumb == direction)
        {
            JsonElement del = await _bridge.CallAsync(new { cmd = "delete_feedback", conversationId = ActiveConversationId, messageId = msg.MessageId });
            if (GetBool(del, "ok"))
            {
                msg.FeedbackThumb = "";
                StatusBarText = "Feedback removed.";
            }
            return;
        }
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "submit_feedback",
            conversationId = ActiveConversationId,
            messageId = msg.MessageId,
            thumbDirection = direction,
        });
        if (GetBool(res, "ok"))
        {
            msg.FeedbackThumb = direction;
            StatusBarText = direction == "up" ? "Sent thumbs-up feedback to Dust.tt." : "Sent thumbs-down feedback to Dust.tt.";
        }
        else
        {
            StatusBarText = "Feedback failed: " + GetStr(res, "error");
        }
    }

    public async Task EditUserMessageAsync(ChatMessageItem msg, string newContent)
    {
        if (string.IsNullOrEmpty(ActiveConversationId) || string.IsNullOrEmpty(msg.MessageId) || string.IsNullOrWhiteSpace(newContent)) return;
        StatusBarText = "Editing message on Dust.tt...";
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "edit_message",
            conversationId = ActiveConversationId,
            messageId = msg.MessageId,
            content = newContent.Trim(),
            agentSid = SelectedAgent?.SId ?? "dust",
        });
        if (GetBool(res, "ok"))
        {
            msg.Content = newContent.Trim();
            StatusBarText = "Message edited on Dust.tt. Reloading conversation...";
            await LoadConversationAsync(new ConversationItem { SId = ActiveConversationId, Title = ActiveConversationTitle });
        }
        else
        {
            StatusBarText = "Edit message failed: " + GetStr(res, "error");
        }
    }

    public async Task RenameConversationAsync(string newTitle)
    {
        if (string.IsNullOrEmpty(ActiveConversationId) || string.IsNullOrWhiteSpace(newTitle)) return;
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "rename_conversation",
            conversationId = ActiveConversationId,
            title = newTitle.Trim(),
        });
        if (GetBool(res, "ok"))
        {
            ActiveConversationTitle = newTitle.Trim();
            StatusBarText = $"Renamed conversation to '{ActiveConversationTitle}'.";
            _ = RefreshConversationsListOnlyAsync();
        }
        else
        {
            StatusBarText = "Rename failed: " + GetStr(res, "error");
        }
    }

    public async Task BranchConversationFromAsync(ChatMessageItem? upTo)
    {
        if (Messages.Count == 0)
        {
            StartNewConversation();
            return;
        }
        var sb = new System.Text.StringBuilder();
        sb.AppendLine($"Branched from conversation \"{ActiveConversationTitle}\" ({ActiveConversationId}).");
        sb.AppendLine("Context summary of prior turns:");
        int count = 0;
        foreach (var m in Messages)
        {
            if (m.IsSystem) continue;
            string snippet = m.Content.Length > 600 ? m.Content[..600] + "..." : m.Content;
            sb.AppendLine($"- [{m.Author}]: {snippet.Replace("\r", "").Replace("\n", " ")}");
            count++;
            if (upTo != null && ReferenceEquals(m, upTo)) break;
            if (count >= 12) break;
        }
        sb.AppendLine("\nContinue from this branched context with my next instruction:");
        StartNewConversation();
        PromptText = sb.ToString();
        StatusBarText = $"Branched {count} turn(s) into a new conversation draft. Edit or press Send.";
    }

    public async Task ExportConversationAsync(string format = "markdown")
    {
        if (string.IsNullOrEmpty(ActiveConversationId))
        {
            StatusBarText = "Open or start a conversation before exporting.";
            return;
        }
        string ext = format == "json" ? "json" : "md";
        string safeId = ActiveConversationId.Replace("/", "_").Replace("\\", "_");
        string relPath = $"dustcode_export_{safeId}.{ext}";
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "export_conversation",
            conversationId = ActiveConversationId,
            format,
            destPath = relPath,
        });
        if (GetBool(res, "ok"))
        {
            StatusBarText = $"Exported conversation to {relPath}";
            await RefreshProjectTreeAsync();
            await OpenProjectFileAsync(relPath);
        }
        else
        {
            StatusBarText = "Export failed: " + GetStr(res, "error");
        }
    }

    public async Task RefreshSharingAsync()
    {
        SharingEntries.Clear();
        if (string.IsNullOrEmpty(ActiveConversationId))
        {
            SharingSummary = "No active conversation selected.";
            return;
        }
        JsonElement res = await _bridge.CallAsync(new { cmd = "get_conversation_sharing", conversationId = ActiveConversationId });
        if (!GetBool(res, "ok"))
        {
            SharingSummary = "Sharing unavailable: " + GetStr(res, "error");
            return;
        }
        if (res.TryGetProperty("sharing", out var sh) && sh.ValueKind == JsonValueKind.Object)
        {
            if (sh.TryGetProperty("owner", out var own) && own.ValueKind == JsonValueKind.Object)
            {
                SharingEntries.Add(new SharingEntryItem { Kind = "owner", Id = GetStr(own, "id"), Display = GetStr(own, "email", GetStr(own, "id")) });
            }
            if (sh.TryGetProperty("members", out var mems) && mems.ValueKind == JsonValueKind.Array)
            {
                foreach (var m in mems.EnumerateArray())
                {
                    SharingEntries.Add(new SharingEntryItem { Kind = "member", Id = GetStr(m, "id"), Display = GetStr(m, "email", GetStr(m, "id")) });
                }
            }
            if (sh.TryGetProperty("groups", out var grps) && grps.ValueKind == JsonValueKind.Array)
            {
                foreach (var g in grps.EnumerateArray())
                {
                    SharingEntries.Add(new SharingEntryItem { Kind = "group", Id = GetStr(g, "id"), Display = GetStr(g, "name", GetStr(g, "id")) });
                }
            }
            if (sh.TryGetProperty("keys", out var keys) && keys.ValueKind == JsonValueKind.Array)
            {
                foreach (var k in keys.EnumerateArray())
                {
                    SharingEntries.Add(new SharingEntryItem { Kind = "key", Id = GetStr(k, "id"), Display = GetStr(k, "name", GetStr(k, "id")) });
                }
            }
            SharingSummary = $"{SharingEntries.Count} principal(s) have access to this conversation.";
        }
    }

    public async Task ShareConversationAsync(string target, bool isGroup, string permission = "write")
    {
        if (string.IsNullOrEmpty(ActiveConversationId) || string.IsNullOrWhiteSpace(target)) return;
        object change = isGroup
            ? new { groupName = target.Trim(), permission }
            : new { email = target.Trim(), permission };
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "update_conversation_sharing",
            conversationId = ActiveConversationId,
            changes = new[] { change },
        });
        if (GetBool(res, "ok"))
        {
            ShareTargetInput = "";
            StatusBarText = permission == "none" ? $"Removed access for {target}." : $"Shared conversation with {target}.";
            await RefreshSharingAsync();
        }
        else
        {
            SharingSummary = "Share update failed: " + GetStr(res, "error");
        }
    }

    public async Task RevokeSharingEntryAsync(SharingEntryItem entry)
    {
        if (!entry.CanRevoke || string.IsNullOrEmpty(ActiveConversationId)) return;
        object change = entry.Kind switch
        {
            "group" => new { groupName = entry.Display, permission = "none" },
            "key" => new { keyId = entry.Id, permission = "none" },
            _ => new { email = entry.Display, permission = "none" },
        };
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "update_conversation_sharing",
            conversationId = ActiveConversationId,
            changes = new[] { change },
        });
        if (GetBool(res, "ok"))
        {
            StatusBarText = $"Revoked access for {entry.Display}.";
            await RefreshSharingAsync();
        }
        else
        {
            SharingSummary = "Revoke failed: " + GetStr(res, "error");
        }
    }

    public async Task OpenGeneratedFileAsync(GeneratedFileItem gf)
    {
        if (string.IsNullOrEmpty(ActiveConversationId)) return;
        StatusBarText = $"Downloading {gf.DisplayLabel}...";
        JsonElement res = !string.IsNullOrEmpty(gf.FilePath)
            ? await _bridge.CallAsync(new { cmd = "download_conversation_file", conversationId = ActiveConversationId, filePath = gf.FilePath })
            : await _bridge.CallAsync(new { cmd = "download_dust_file", fileId = gf.FileId });
        if (!GetBool(res, "ok"))
        {
            StatusBarText = "Download failed: " + GetStr(res, "error");
            return;
        }
        SelectedFilePath = $"[Dust] {gf.DisplayLabel}";
        if (!OpenEditorTabs.Contains(SelectedFilePath)) OpenEditorTabs.Insert(0, SelectedFilePath);
        _editorContent = GetStr(res, "content");
        RaisePropertyChanged(nameof(EditorContent));
        EditorDirty = false;
        IsWorkbenchVisible = true;
        StatusBarText = $"Opened generated file {gf.DisplayLabel}";
    }

    public async Task SearchWorkspaceAsync()
    {
        if (!IsAuthenticated) return;
        string q = KnowledgeSearchQuery.Trim();
        if (string.IsNullOrEmpty(q))
        {
            KnowledgeStatusText = "Enter a search query across workspace data sources & Pods.";
            return;
        }
        KnowledgeStatusText = $"Searching workspace for '{q}'...";
        KnowledgeResults.Clear();
        JsonElement res = await _bridge.CallAsync(new { cmd = "search_workspace", query = q });
        if (!GetBool(res, "ok"))
        {
            KnowledgeStatusText = "Search failed: " + GetStr(res, "error");
            return;
        }
        if (res.TryGetProperty("nodes", out var arr) && arr.ValueKind == JsonValueKind.Array)
        {
            foreach (var n in arr.EnumerateArray())
            {
                string dsName = "";
                if (n.TryGetProperty("dataSource", out var ds) && ds.ValueKind == JsonValueKind.Object)
                {
                    dsName = GetStr(ds, "name");
                }
                KnowledgeResults.Add(new KnowledgeNodeItem
                {
                    NodeId = GetStr(n, "internalId", GetStr(n, "nodeId")),
                    Title = GetStr(n, "title", "Untitled"),
                    MimeType = GetStr(n, "mimeType", GetStr(n, "type")),
                    SourceUrl = GetStr(n, "sourceUrl"),
                    DataSourceName = dsName,
                    SpaceId = GetStr(n, "spaceId"),
                });
            }
        }
        KnowledgeStatusText = $"Found {KnowledgeResults.Count} workspace node(s) for '{q}'.";
    }

    public void InsertKnowledgeReference(KnowledgeNodeItem node)
    {
        string refLine = string.IsNullOrEmpty(node.SourceUrl)
            ? $"Reference Dust knowledge node \"{node.Title}\" (id: {node.NodeId}): "
            : $"Reference Dust knowledge \"{node.Title}\" ({node.SourceUrl}): ";
        PromptText = string.IsNullOrWhiteSpace(PromptText) ? refLine : PromptText + "\n" + refLine;
        StatusBarText = $"Inserted reference to '{node.Title}'.";
    }

    public async Task RefreshSkillsAndTriggersAsync()
    {
        if (!IsAuthenticated) return;
        JsonElement skRes = await _bridge.CallAsync(new { cmd = "list_skills" });
        WorkspaceSkills.Clear();
        if (GetBool(skRes, "ok") && skRes.TryGetProperty("skills", out var sArr) && sArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var sk in sArr.EnumerateArray())
            {
                WorkspaceSkills.Add(new WorkspaceSkillItem
                {
                    SId = GetStr(sk, "sId"),
                    Name = GetStr(sk, "name"),
                    Description = GetStr(sk, "description"),
                    Availability = GetStr(sk, "availability"),
                });
            }
        }
        JsonElement trRes = await _bridge.CallAsync(new { cmd = "list_triggers" });
        WorkspaceTriggers.Clear();
        if (GetBool(trRes, "ok") && trRes.TryGetProperty("triggers", out var tArr) && tArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var tr in tArr.EnumerateArray())
            {
                WorkspaceTriggers.Add(new WorkspaceTriggerItem
                {
                    SId = GetStr(tr, "sId"),
                    Name = GetStr(tr, "name"),
                    Kind = GetStr(tr, "kind", "schedule"),
                    Status = GetStr(tr, "status", "enabled"),
                });
            }
        }
    }

    public void InsertSkillIntoPrompt(WorkspaceSkillItem skill)
    {
        string tag = $"Use workspace skill \"{skill.Name}\": ";
        PromptText = string.IsNullOrWhiteSpace(PromptText) ? tag : PromptText + "\n" + tag;
        StatusBarText = $"Inserted skill '{skill.Name}' into prompt.";
    }

    private static double GetDouble(JsonElement el, string prop, double fallback = 0.0)
    {
        if (el.ValueKind == JsonValueKind.Object && el.TryGetProperty(prop, out var v) && v.ValueKind == JsonValueKind.Number)
        {
            if (v.TryGetDouble(out double d)) return d;
        }
        return fallback;
    }

    public void OpenDustInBrowser()
    {
        try
        {
            string url = string.IsNullOrEmpty(ActiveConversationId)
                ? ApiBaseUrl
                : $"{ApiBaseUrl}/w/{SelectedWorkspace?.SId}/assistant/{ActiveConversationId}";
            Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
        }
        catch { }
    }

    private static string GetStr(JsonElement el, string prop, string fallback = "")
    {
        if (el.ValueKind == JsonValueKind.Object && el.TryGetProperty(prop, out var v) && v.ValueKind == JsonValueKind.String)
        {
            return v.GetString() ?? fallback;
        }
        return fallback;
    }

    private static bool GetBool(JsonElement el, string prop, bool fallback = false)
    {
        if (el.ValueKind == JsonValueKind.Object && el.TryGetProperty(prop, out var v))
        {
            if (v.ValueKind == JsonValueKind.True) return true;
            if (v.ValueKind == JsonValueKind.False) return false;
        }
        return fallback;
    }

    private static long GetLong(JsonElement el, string prop, long fallback = 0)
    {
        if (el.ValueKind == JsonValueKind.Object && el.TryGetProperty(prop, out var v) && v.ValueKind == JsonValueKind.Number)
        {
            if (v.TryGetInt64(out long n)) return n;
        }
        return fallback;
    }

    private void ApplyVerificationJson(JsonElement v)
    {
        VerifCodeChanged = GetBool(v, "codeChanged");
        VerifBuildStatus = GetStr(v, "buildStatus", "not_run");
        VerifFocusedTests = GetStr(v, "focusedTestsStatus", "not_run");
        VerifFullTests = GetStr(v, "fullTestsStatus", "not_run");
        VerifStaticCheck = GetStr(v, "staticCheckStatus", "not_run");
        VerifCloudBuild = GetStr(v, "cloudBuildStatus", "not_run");
        VerifLoopWarning = GetStr(v, "loopWarning");
        CodingPhase = GetStr(v, "phase", "idle");

        Diagnostics.Clear();
        _diagErrorCount = 0;
        _diagWarningCount = 0;
        _diagTestFailureCount = 0;
        VerifFailureLayer = "none";

        if (v.TryGetProperty("diagnostics", out var dObj) && dObj.ValueKind == JsonValueKind.Object)
        {
            _diagErrorCount = (int)GetLong(dObj, "errorCount");
            _diagWarningCount = (int)GetLong(dObj, "warningCount");
            _diagTestFailureCount = (int)GetLong(dObj, "testFailureCount");
            if (dObj.TryGetProperty("failure", out var fObj) && fObj.ValueKind == JsonValueKind.Object)
            {
                VerifFailureLayer = GetStr(fObj, "layer", "none");
                if (GetBool(fObj, "missingLocalCompiler")) LocalCompilerMissing = true;
            }
            if (dObj.TryGetProperty("diagnostics", out var arr) && arr.ValueKind == JsonValueKind.Array)
            {
                foreach (var d in arr.EnumerateArray())
                {
                    Diagnostics.Add(new CodeDiagnosticItem
                    {
                        File = GetStr(d, "file"),
                        Line = (int)GetLong(d, "line"),
                        Column = (int)GetLong(d, "column"),
                        Code = GetStr(d, "code"),
                        Severity = GetStr(d, "severity", "error"),
                        Category = GetStr(d, "category", "compile"),
                        Symbol = GetStr(d, "symbol"),
                        Message = GetStr(d, "message"),
                        LikelyCause = GetStr(d, "likelyCause"),
                        SuggestedFix = GetStr(d, "suggestedFix"),
                    });
                }
            }
        }
        RaisePropertyChanged(nameof(DiagnosticsBadgeText));
        RaisePropertyChanged(nameof(HasDiagnosticsErrors));
    }

    public async Task AnalyzeProjectAsync()
    {
        CodingPhase = "indexing";
        StatusBarText = "Analyzing workspace structure, compilers, and GitHub workflows...";
        JsonElement res = await _bridge.CallAsync(new { cmd = "analyze_project", maxFiles = 4000, maxSymbols = 120 });
        if (GetBool(res, "ok"))
        {
            RepoAnalysisSummary = GetStr(res, "summary");
            if (res.TryGetProperty("profile", out var prof) && prof.ValueKind == JsonValueKind.Object)
            {
                LocalCompilerMissing = GetBool(prof, "githubCloudCompileRecommended");
                if (string.IsNullOrWhiteSpace(GitHubCompileRepo))
                {
                    string detRepo = GetStr(prof, "gitRemoteOwnerRepo");
                    if (!string.IsNullOrEmpty(detRepo)) GitHubCompileRepo = detRepo;
                }
            }
            StatusBarText = LocalCompilerMissing
                ? "Repo analyzed: local compiler missing — use GitHub Cloud Compile!"
                : "Repository analysis complete.";
        }
        else
        {
            StatusBarText = "Repository analysis failed: " + GetStr(res, "error");
        }
        CodingPhase = "idle";
    }

    public async Task VerifyProjectLocallyAsync(bool includeStaticChecks = false)
    {
        CodingPhase = "building";
        StatusBarText = "Running local build & test verification (no forced timeout)...";
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "verify_project",
            runTests = true,
            runStaticChecks = includeStaticChecks,
        });
        if (res.TryGetProperty("verification", out var vObj) && vObj.ValueKind == JsonValueKind.Object)
        {
            ApplyVerificationJson(vObj);
        }
        string output = GetStr(res, "output");
        if (!string.IsNullOrEmpty(output))
        {
            TerminalOutput += $"\n=== Local Verify ===\n{output}\n";
        }
        StatusBarText = GetBool(res, "ok")
            ? $"Verified cleanly ({DiagnosticsBadgeText})"
            : $"Verification reported issues: {VerifFailureLayer} ({DiagnosticsBadgeText})";
        AppendLog(StatusBarText);
    }

    public async Task SaveCloudCompileConfigAsync(string? newGithubToken = null, bool clearToken = false)
    {
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "set_cloud_compile_config",
            githubToken = newGithubToken ?? "",
            clearToken,
            githubCompileRepo = GitHubCompileRepo?.Trim() ?? "",
            githubCompileBranch = string.IsNullOrWhiteSpace(GitHubCompileBranch) ? "dustcode-cloud-build" : GitHubCompileBranch.Trim(),
            githubCompileWorkflow = GitHubCompileWorkflow?.Trim() ?? "",
            autoRouteModels = AutoRouteModels,
        });
        if (GetBool(res, "ok"))
        {
            GitHubTokenSet = GetBool(res, "githubTokenSet");
            GitHubCompileRepo = GetStr(res, "githubCompileRepo");
            GitHubCompileBranch = GetStr(res, "githubCompileBranch", "dustcode-cloud-build");
            GitHubCompileWorkflow = GetStr(res, "githubCompileWorkflow");
            AutoRouteModels = GetBool(res, "autoRouteModels");
            StatusBarText = "Saved GitHub Cloud Compile & Auto-Route settings.";
        }
        else
        {
            StatusBarText = "Failed saving cloud compile settings: " + GetStr(res, "error");
        }
    }

    public async Task RunGitHubCloudCompileAsync(string action = "sync_and_compile", bool downloadArtifacts = false)
    {
        CodingPhase = "cloud_building";
        StatusBarText = $"Running GitHub Cloud Compile ({action})...";
        JsonElement res = await _bridge.CallAsync(new
        {
            cmd = "github_cloud_compile",
            action,
            repo = GitHubCompileRepo?.Trim() ?? "",
            branch = string.IsNullOrWhiteSpace(GitHubCompileBranch) ? "dustcode-cloud-build" : GitHubCompileBranch.Trim(),
            workflow = GitHubCompileWorkflow?.Trim() ?? "",
            ensureWorkflow = true,
            waitForCompletion = true,
            downloadArtifacts,
        });

        CloudCompileOutput = GetStr(res, "formatted", GetStr(res, "summary", GetStr(res, "error")));
        CloudLastRunUrl = GetStr(res, "runUrl");
        RaisePropertyChanged(nameof(HasCloudRunUrl));

        CloudArtifacts.Clear();
        if (res.TryGetProperty("artifacts", out var aArr) && aArr.ValueKind == JsonValueKind.Array)
        {
            foreach (var a in aArr.EnumerateArray())
            {
                CloudArtifacts.Add(new CloudArtifactViewItem
                {
                    Id = GetLong(a, "id"),
                    Name = GetStr(a, "name"),
                    SizeBytes = GetLong(a, "sizeBytes"),
                    LocalSavedPath = GetStr(a, "localSavedPath"),
                });
            }
        }

        bool ok = GetBool(res, "ok");
        StatusBarText = ok
            ? GetStr(res, "summary", "GitHub Cloud Compile succeeded.")
            : ("GitHub Cloud Compile: " + GetStr(res, "error", GetStr(res, "summary", "failed")));
        AppendLog(StatusBarText);
        if (ok) CodingPhase = "verified";
    }

    public async Task RollbackLastTurnAsync()
    {
        JsonElement res = await _bridge.CallAsync(new { cmd = "rollback_last_turn" });
        string msg = GetStr(res, "message", GetStr(res, "error", "Rollback finished"));
        StatusBarText = msg;
        AddSystemNotice(msg);
        await RefreshProjectTreeAsync();
        await RefreshGitDiffAsync();
    }

    public void SendDiagnosticsToAgentPrompt()
    {
        if (Diagnostics.Count == 0)
        {
            PromptText = "Run verify_project on the workspace (or github_cloud_compile if the local compiler is missing), fix any compiler/test errors, and re-verify until everything passes.";
            return;
        }
        var sb = new StringBuilder();
        sb.AppendLine("Fix all of these structured compiler/test diagnostics cleanly, then rebuild and verify everything passes:");
        int shown = 0;
        foreach (var d in Diagnostics)
        {
            sb.AppendLine($"- {d.Header}: {d.Message}");
            if (!string.IsNullOrEmpty(d.SuggestedFix)) sb.AppendLine($"  Hint: {d.SuggestedFix}");
            if (++shown >= 15) break;
        }
        PromptText = sb.ToString().TrimEnd();
    }

    public void OpenCloudRunInBrowser()
    {
        if (string.IsNullOrEmpty(CloudLastRunUrl)) return;
        try { Process.Start(new ProcessStartInfo(CloudLastRunUrl) { UseShellExecute = true }); } catch { }
    }

    public void Dispose()
    {
        _bridge.NativeEventReceived -= OnNativeEvent;
        _bridge.Dispose();
    }
}
