namespace DustCode.Desktop.Models;

public sealed class ModelOption
{
    public string ProviderId { get; init; } = "";
    public string ModelId { get; init; } = "";
    public string DisplayName { get; init; } = "";
    public string Group { get; init; } = "";
    public bool SupportsReasoningEffort { get; init; }
    public string[] SupportedReasoningEfforts { get; init; } = Array.Empty<string>();

    public bool IsAgentDefault => string.IsNullOrEmpty(ProviderId) || string.IsNullOrEmpty(ModelId);
    public string Label => IsAgentDefault ? DisplayName : $"[{Group}] {DisplayName}";
    public override string ToString() => Label;
}

public sealed class ReasoningEffortOption
{
    public string Value { get; init; } = "";
    public string DisplayName { get; init; } = "";
    public override string ToString() => DisplayName;
}

public static class DustModelCatalog
{
    private static readonly string[] EffortLadder = { "none", "minimal", "low", "medium", "high", "xhigh", "maximal" };
    private static readonly string[] EffortsHigh = { "low", "medium", "high" };
    private static readonly string[] EffortsXHigh = { "low", "medium", "high", "xhigh" };
    private static readonly string[] EffortsMaximal = { "low", "medium", "high", "xhigh", "maximal" };
    private static readonly string[] EffortsNone = Array.Empty<string>();

    // Verified model catalog from live @dust-tt/client v1.2.11 (src/types.ts) and docs.dust.tt model-selection
    public static List<ModelOption> CreateDefaultModels() => new()
    {
        new() { ProviderId = "", ModelId = "", DisplayName = "Agent Default (configured model)", Group = "Default", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },

        // Dust Auto Tiers
        new() { ProviderId = "auto", ModelId = "auto", DisplayName = "Auto - Standard", Group = "Dust Auto", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "auto_fast", ModelId = "auto_fast", DisplayName = "Auto - Basic (Fast)", Group = "Dust Auto", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "auto_complex", ModelId = "auto_complex", DisplayName = "Auto - Premium (Complex)", Group = "Dust Auto", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },

        // Anthropic
        new() { ProviderId = "anthropic", ModelId = "claude-opus-5-5", DisplayName = "Claude Opus 5.5", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-5-5", DisplayName = "Claude Sonnet 5.5", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "anthropic", ModelId = "claude-haiku-5-5", DisplayName = "Claude Haiku 5.5", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-5", DisplayName = "Claude Opus 5", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-5", DisplayName = "Claude Sonnet 5", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-8", DisplayName = "Claude Opus 4.8", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-7", DisplayName = "Claude Opus 4.7", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-6", DisplayName = "Claude Opus 4.6", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-4-6", DisplayName = "Claude Sonnet 4.6", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-5-20251101", DisplayName = "Claude Opus 4.5", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-4-5-20250929", DisplayName = "Claude Sonnet 4.5", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "anthropic", ModelId = "claude-haiku-4-5-20251001", DisplayName = "Claude Haiku 4.5", Group = "Anthropic", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "anthropic", ModelId = "claude-4-opus-20250514", DisplayName = "Claude 4 Opus", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "anthropic", ModelId = "claude-4-sonnet-20250514", DisplayName = "Claude 4 Sonnet", Group = "Anthropic", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },

        // OpenAI
        new() { ProviderId = "openai", ModelId = "gpt-6.2-astra", DisplayName = "GPT-6.2 Astra", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "openai", ModelId = "gpt-6.2-sol", DisplayName = "GPT-6.2 Sol", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "openai", ModelId = "gpt-6.1-sol", DisplayName = "GPT-6.1 Sol", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "openai", ModelId = "gpt-6.1-terra", DisplayName = "GPT-6.1 Terra", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "openai", ModelId = "gpt-6-astra", DisplayName = "GPT-6 Astra", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "openai", ModelId = "gpt-6-sol", DisplayName = "GPT-6 Sol", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "openai", ModelId = "gpt-6-luna", DisplayName = "GPT-6 Luna", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5.6-sol", DisplayName = "GPT-5.6 Sol", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5.6-terra", DisplayName = "GPT-5.6 Terra", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5.5", DisplayName = "GPT-5.5", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5.4", DisplayName = "GPT-5.4", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5.4-mini", DisplayName = "GPT-5.4 Mini", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5.2", DisplayName = "GPT-5.2", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5", DisplayName = "GPT-5", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "openai", ModelId = "gpt-5-mini", DisplayName = "GPT-5 Mini", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "openai", ModelId = "o3", DisplayName = "o3", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "openai", ModelId = "o4-mini", DisplayName = "o4-mini", Group = "OpenAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "openai", ModelId = "gpt-4.1-2025-04-14", DisplayName = "GPT-4.1", Group = "OpenAI", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "openai", ModelId = "gpt-4o", DisplayName = "GPT-4o", Group = "OpenAI", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },

        // Google
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-carbon", DisplayName = "Gemini 4 Carbon", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-argon", DisplayName = "Gemini 4 Argon", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsMaximal },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-neon", DisplayName = "Gemini 4 Neon", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-hydrogen", DisplayName = "Gemini 4 Hydrogen", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-3.8-flash", DisplayName = "Gemini 3.8 Flash", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-3.5-flash", DisplayName = "Gemini 3.5 Flash", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-3.1-pro-preview", DisplayName = "Gemini 3.1 Pro", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-2.5-pro", DisplayName = "Gemini 2.5 Pro", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-2.5-flash", DisplayName = "Gemini 2.5 Flash", Group = "Google", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },

        // Mistral
        new() { ProviderId = "mistral", ModelId = "mistral-large-4", DisplayName = "Mistral Large 4", Group = "Mistral", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "mistral", ModelId = "mistral-large-latest", DisplayName = "Mistral Large", Group = "Mistral", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "mistral", ModelId = "mistral-medium-3-5", DisplayName = "Mistral Medium 3.5", Group = "Mistral", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "mistral", ModelId = "mistral-small-latest", DisplayName = "Mistral Small", Group = "Mistral", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "mistral", ModelId = "codestral-latest", DisplayName = "Codestral", Group = "Mistral", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },

        // xAI
        new() { ProviderId = "xai", ModelId = "grok-4.7", DisplayName = "Grok 4.7", Group = "xAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "xai", ModelId = "grok-4.6", DisplayName = "Grok 4.6", Group = "xAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsXHigh },
        new() { ProviderId = "xai", ModelId = "grok-4.5", DisplayName = "Grok 4.5", Group = "xAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "xai", ModelId = "grok-4-latest", DisplayName = "Grok 4", Group = "xAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "xai", ModelId = "grok-4-1-fast-reasoning-latest", DisplayName = "Grok 4.1 Fast Reasoning", Group = "xAI", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "xai", ModelId = "grok-3-latest", DisplayName = "Grok 3", Group = "xAI", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },

        // Open Weights via Fireworks
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/deepseek-v4-pro", DisplayName = "DeepSeek V4 Pro", Group = "Open Weights", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/deepseek-v4p1-flash", DisplayName = "DeepSeek V4.1 Flash", Group = "Open Weights", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/kimi-k3p1-pro", DisplayName = "Kimi K3.1 Pro", Group = "Open Weights", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/glm-5p3", DisplayName = "GLM-5.3", Group = "Open Weights", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/glm-5p3-flash", DisplayName = "GLM-5.3 Flash", Group = "Open Weights", SupportsReasoningEffort = false, SupportedReasoningEfforts = EffortsNone },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/inkling", DisplayName = "Inkling", Group = "Open Weights", SupportsReasoningEffort = true, SupportedReasoningEfforts = EffortsHigh },
    };

    public static List<ReasoningEffortOption> CreateReasoningEfforts() => new()
    {
        new() { Value = "", DisplayName = "Effort: Default" },
        new() { Value = "max_auto", DisplayName = "Effort: Maximum (Auto)" },
        new() { Value = "none", DisplayName = "Effort: None" },
        new() { Value = "minimal", DisplayName = "Effort: Minimal" },
        new() { Value = "low", DisplayName = "Effort: Low" },
        new() { Value = "medium", DisplayName = "Effort: Medium" },
        new() { Value = "high", DisplayName = "Effort: High" },
        new() { Value = "xhigh", DisplayName = "Effort: X-High" },
        new() { Value = "maximal", DisplayName = "Effort: Maximal" },
    };

    public static (string EffectiveValue, string DisplayLabel) ResolveReasoningEffort(
        ModelOption? selectedModel,
        AgentItem? selectedAgent,
        string requestedEffort,
        IEnumerable<ModelOption> catalog)
    {
        if (string.IsNullOrWhiteSpace(requestedEffort))
        {
            return ("", "Reasoning: Default");
        }

        // Resolve the effective model metadata (if Agent Default is chosen, look up the agent's configured model).
        ModelOption? target = selectedModel;
        if (target == null || target.IsAgentDefault)
        {
            string agentModelId = selectedAgent?.ModelId ?? "";
            if (!string.IsNullOrEmpty(agentModelId))
            {
                target = catalog.FirstOrDefault(m =>
                    !m.IsAgentDefault &&
                    string.Equals(m.ModelId, agentModelId, StringComparison.OrdinalIgnoreCase));
            }
        }

        string[] supported = (target != null && !target.IsAgentDefault)
            ? target.SupportedReasoningEfforts
            : EffortsXHigh;

        // Sort supported values by ladder rank ascending
        var ranked = supported
            .Select(v => (Value: v, Rank: Array.IndexOf(EffortLadder, v)))
            .Where(x => x.Rank >= 0)
            .OrderBy(x => x.Rank)
            .ToList();

        if (string.Equals(requestedEffort, "max_auto", StringComparison.OrdinalIgnoreCase))
        {
            if (ranked.Count == 0)
            {
                return ("", "Reasoning: Maximum -> default");
            }
            string highest = ranked[^1].Value;
            return (highest, $"Reasoning: Maximum -> {highest}");
        }

        // Explicit effort requested: clamp safely if the chosen model does not support that level
        if (ranked.Count == 0)
        {
            return ("", $"Reasoning: {requestedEffort} -> default");
        }

        if (ranked.Any(x => string.Equals(x.Value, requestedEffort, StringComparison.OrdinalIgnoreCase)))
        {
            return (requestedEffort, $"Reasoning: {requestedEffort}");
        }

        int reqRank = Array.IndexOf(EffortLadder, requestedEffort.ToLowerInvariant());
        if (reqRank < 0)
        {
            return ("", "Reasoning: Default");
        }

        // Choose strongest supported effort <= requested rank, or lowest supported if all are higher
        var clamped = ranked.LastOrDefault(x => x.Rank <= reqRank);
        string chosen = !string.IsNullOrEmpty(clamped.Value) ? clamped.Value : ranked[0].Value;
        return (chosen, $"Reasoning: {requestedEffort} -> {chosen}");
    }
}
