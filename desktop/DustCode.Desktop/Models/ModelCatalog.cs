namespace DustCode.Desktop.Models;

public sealed class ModelOption
{
    public string ProviderId { get; init; } = "";
    public string ModelId { get; init; } = "";
    public string DisplayName { get; init; } = "";
    public string Group { get; init; } = "";
    public bool SupportsReasoningEffort { get; init; }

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
    // Verified model catalog from live @dust-tt/client v1.2.11 (src/types.ts) and docs.dust.tt model-selection
    public static List<ModelOption> CreateDefaultModels() => new()
    {
        new() { ProviderId = "", ModelId = "", DisplayName = "Agent Default (configured model)", Group = "Default", SupportsReasoningEffort = true },

        // Dust Auto Tiers
        new() { ProviderId = "auto", ModelId = "auto", DisplayName = "Auto - Standard", Group = "Dust Auto", SupportsReasoningEffort = true },
        new() { ProviderId = "auto_fast", ModelId = "auto_fast", DisplayName = "Auto - Basic (Fast)", Group = "Dust Auto", SupportsReasoningEffort = false },
        new() { ProviderId = "auto_complex", ModelId = "auto_complex", DisplayName = "Auto - Premium (Complex)", Group = "Dust Auto", SupportsReasoningEffort = true },

        // Anthropic
        new() { ProviderId = "anthropic", ModelId = "claude-opus-5-5", DisplayName = "Claude Opus 5.5", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-5-5", DisplayName = "Claude Sonnet 5.5", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-haiku-5-5", DisplayName = "Claude Haiku 5.5", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-5", DisplayName = "Claude Opus 5", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-5", DisplayName = "Claude Sonnet 5", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-8", DisplayName = "Claude Opus 4.8", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-7", DisplayName = "Claude Opus 4.7", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-6", DisplayName = "Claude Opus 4.6", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-4-6", DisplayName = "Claude Sonnet 4.6", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-opus-4-5-20251101", DisplayName = "Claude Opus 4.5", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-sonnet-4-5-20250929", DisplayName = "Claude Sonnet 4.5", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-haiku-4-5-20251001", DisplayName = "Claude Haiku 4.5", Group = "Anthropic", SupportsReasoningEffort = false },
        new() { ProviderId = "anthropic", ModelId = "claude-4-opus-20250514", DisplayName = "Claude 4 Opus", Group = "Anthropic", SupportsReasoningEffort = true },
        new() { ProviderId = "anthropic", ModelId = "claude-4-sonnet-20250514", DisplayName = "Claude 4 Sonnet", Group = "Anthropic", SupportsReasoningEffort = true },

        // OpenAI
        new() { ProviderId = "openai", ModelId = "gpt-6.2-astra", DisplayName = "GPT-6.2 Astra", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-6.2-sol", DisplayName = "GPT-6.2 Sol", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-6.1-sol", DisplayName = "GPT-6.1 Sol", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-6.1-terra", DisplayName = "GPT-6.1 Terra", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-6-astra", DisplayName = "GPT-6 Astra", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-6-sol", DisplayName = "GPT-6 Sol", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-6-luna", DisplayName = "GPT-6 Luna", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5.6-sol", DisplayName = "GPT-5.6 Sol", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5.6-terra", DisplayName = "GPT-5.6 Terra", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5.5", DisplayName = "GPT-5.5", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5.4", DisplayName = "GPT-5.4", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5.4-mini", DisplayName = "GPT-5.4 Mini", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5.2", DisplayName = "GPT-5.2", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5", DisplayName = "GPT-5", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-5-mini", DisplayName = "GPT-5 Mini", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "o3", DisplayName = "o3", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "o4-mini", DisplayName = "o4-mini", Group = "OpenAI", SupportsReasoningEffort = true },
        new() { ProviderId = "openai", ModelId = "gpt-4.1-2025-04-14", DisplayName = "GPT-4.1", Group = "OpenAI", SupportsReasoningEffort = false },
        new() { ProviderId = "openai", ModelId = "gpt-4o", DisplayName = "GPT-4o", Group = "OpenAI", SupportsReasoningEffort = false },

        // Google
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-carbon", DisplayName = "Gemini 4 Carbon", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-argon", DisplayName = "Gemini 4 Argon", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-neon", DisplayName = "Gemini 4 Neon", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-4-hydrogen", DisplayName = "Gemini 4 Hydrogen", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-3.8-flash", DisplayName = "Gemini 3.8 Flash", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-3.5-flash", DisplayName = "Gemini 3.5 Flash", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-3.1-pro-preview", DisplayName = "Gemini 3.1 Pro", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-2.5-pro", DisplayName = "Gemini 2.5 Pro", Group = "Google", SupportsReasoningEffort = true },
        new() { ProviderId = "google_ai_studio", ModelId = "gemini-2.5-flash", DisplayName = "Gemini 2.5 Flash", Group = "Google", SupportsReasoningEffort = true },

        // Mistral
        new() { ProviderId = "mistral", ModelId = "mistral-large-4", DisplayName = "Mistral Large 4", Group = "Mistral", SupportsReasoningEffort = true },
        new() { ProviderId = "mistral", ModelId = "mistral-large-latest", DisplayName = "Mistral Large", Group = "Mistral", SupportsReasoningEffort = false },
        new() { ProviderId = "mistral", ModelId = "mistral-medium-3-5", DisplayName = "Mistral Medium 3.5", Group = "Mistral", SupportsReasoningEffort = false },
        new() { ProviderId = "mistral", ModelId = "mistral-small-latest", DisplayName = "Mistral Small", Group = "Mistral", SupportsReasoningEffort = false },
        new() { ProviderId = "mistral", ModelId = "codestral-latest", DisplayName = "Codestral", Group = "Mistral", SupportsReasoningEffort = false },

        // xAI
        new() { ProviderId = "xai", ModelId = "grok-4.7", DisplayName = "Grok 4.7", Group = "xAI", SupportsReasoningEffort = true },
        new() { ProviderId = "xai", ModelId = "grok-4.6", DisplayName = "Grok 4.6", Group = "xAI", SupportsReasoningEffort = true },
        new() { ProviderId = "xai", ModelId = "grok-4.5", DisplayName = "Grok 4.5", Group = "xAI", SupportsReasoningEffort = true },
        new() { ProviderId = "xai", ModelId = "grok-4-latest", DisplayName = "Grok 4", Group = "xAI", SupportsReasoningEffort = true },
        new() { ProviderId = "xai", ModelId = "grok-4-1-fast-reasoning-latest", DisplayName = "Grok 4.1 Fast Reasoning", Group = "xAI", SupportsReasoningEffort = true },
        new() { ProviderId = "xai", ModelId = "grok-3-latest", DisplayName = "Grok 3", Group = "xAI", SupportsReasoningEffort = false },

        // Open Weights via Fireworks
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/deepseek-v4-pro", DisplayName = "DeepSeek V4 Pro", Group = "Open Weights", SupportsReasoningEffort = true },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/deepseek-v4p1-flash", DisplayName = "DeepSeek V4.1 Flash", Group = "Open Weights", SupportsReasoningEffort = false },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/kimi-k3p1-pro", DisplayName = "Kimi K3.1 Pro", Group = "Open Weights", SupportsReasoningEffort = true },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/glm-5p3", DisplayName = "GLM-5.3", Group = "Open Weights", SupportsReasoningEffort = true },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/glm-5p3-flash", DisplayName = "GLM-5.3 Flash", Group = "Open Weights", SupportsReasoningEffort = false },
        new() { ProviderId = "fireworks", ModelId = "accounts/fireworks/models/inkling", DisplayName = "Inkling", Group = "Open Weights", SupportsReasoningEffort = true },
    };

    public static List<ReasoningEffortOption> CreateReasoningEfforts() => new()
    {
        new() { Value = "", DisplayName = "Effort: Default" },
        new() { Value = "none", DisplayName = "Effort: None" },
        new() { Value = "minimal", DisplayName = "Effort: Minimal" },
        new() { Value = "low", DisplayName = "Effort: Low" },
        new() { Value = "medium", DisplayName = "Effort: Medium" },
        new() { Value = "high", DisplayName = "Effort: High" },
        new() { Value = "xhigh", DisplayName = "Effort: X-High" },
        new() { Value = "maximal", DisplayName = "Effort: Maximal" },
    };
}
