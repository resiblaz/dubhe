// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace winrt::TerminalApp::implementation
{
    struct UsageTimeBucket
    {
        int64_t StartMs{ 0 };
        std::wstring Label;
        std::wstring DateLabel;
        uint64_t ClaudeTokens{ 0 };
        uint64_t CodexTokens{ 0 };
        uint64_t AgyTokens{ 0 };
        uint64_t DshTokens{ 0 };

        uint64_t TotalTokens() const noexcept
        {
            return ClaudeTokens + CodexTokens + AgyTokens + DshTokens;
        }

        uint64_t TokensForProvider(const std::wstring_view provider) const noexcept
        {
            if (provider == L"claude")
            {
                return ClaudeTokens;
            }
            if (provider == L"codex")
            {
                return CodexTokens;
            }
            if (provider == L"agy")
            {
                return AgyTokens;
            }
            if (provider == L"dsh")
            {
                return DshTokens;
            }
            return TotalTokens();
        }
    };

    // Mutually-exclusive 4-part token breakdown (matching VibeBar invariant):
    //   UncachedInputTokens() + CacheReadTokens + OutputTokens + ReasoningTokens == TotalTokens
    // where UncachedInputTokens() == InputTokens + CacheWriteTokens (kept separate internally for accurate cost pricing).
    struct UsageTokenBreakdown
    {
        uint64_t InputTokens{ 0 };
        uint64_t CacheWriteTokens{ 0 };
        uint64_t CacheReadTokens{ 0 };
        uint64_t OutputTokens{ 0 };
        uint64_t ReasoningTokens{ 0 };
        uint64_t TotalTokens{ 0 };
        uint32_t Turns{ 0 };
        double EstimatedCostUsd{ 0.0 };

        uint64_t UncachedInputTokens() const noexcept
        {
            return InputTokens + CacheWriteTokens;
        }

        uint64_t PromptTokens() const noexcept
        {
            return InputTokens + CacheWriteTokens + CacheReadTokens;
        }

        uint32_t CacheHitPercent() const noexcept
        {
            const auto prompt = PromptTokens();
            if (prompt == 0)
            {
                return 0;
            }
            return static_cast<uint32_t>((CacheReadTokens * 100ull + prompt / 2ull) / prompt);
        }

        void Add(const UsageTokenBreakdown& other) noexcept
        {
            InputTokens += other.InputTokens;
            CacheWriteTokens += other.CacheWriteTokens;
            CacheReadTokens += other.CacheReadTokens;
            OutputTokens += other.OutputTokens;
            ReasoningTokens += other.ReasoningTokens;
            TotalTokens += other.TotalTokens;
            Turns += other.Turns;
            EstimatedCostUsd += other.EstimatedCostUsd;
        }
    };

    struct UsageModelEntry
    {
        std::wstring Model;
        std::wstring Provider;
        uint64_t TotalTokens{ 0 };
        uint64_t InputTokens{ 0 };
        uint64_t OutputTokens{ 0 };
        uint64_t CacheReadTokens{ 0 };
        uint64_t CacheWriteTokens{ 0 };
        uint64_t ReasoningTokens{ 0 };
        double EstimatedCostUsd{ 0.0 };

        uint64_t UncachedInputTokens() const noexcept
        {
            return InputTokens + CacheWriteTokens;
        }

        uint32_t CacheHitPercent() const noexcept
        {
            const auto prompt = InputTokens + CacheWriteTokens + CacheReadTokens;
            if (prompt == 0)
            {
                return 0;
            }
            return static_cast<uint32_t>((CacheReadTokens * 100ull + prompt / 2ull) / prompt);
        }
    };

    struct UsageRateLimitWindow
    {
        bool Valid{ false };
        double UsedPercent{ 0.0 };
        uint32_t WindowMinutes{ 0 };
        int64_t ResetsAtMs{ 0 };
    };

    struct UsageProviderSummary
    {
        std::wstring Provider;
        std::wstring CurrentModel;
        uint64_t Last24hTokens{ 0 };
        uint64_t WeekTokens{ 0 };
        uint64_t MonthTokens{ 0 };
        uint64_t InputTokensWeek{ 0 };
        uint64_t OutputTokensWeek{ 0 };
        uint64_t CacheReadTokensWeek{ 0 };
        uint64_t CacheWriteTokensWeek{ 0 };
        uint64_t ReasoningTokensWeek{ 0 };
        uint32_t CacheHitPercent{ 0 };
        uint32_t Sessions7d{ 0 };
        uint32_t Turns7d{ 0 };
        uint32_t Sessions30d{ 0 };
        uint32_t Turns30d{ 0 };
        double EstimatedCost24hUsd{ 0.0 };
        double EstimatedCostWeekUsd{ 0.0 };
        double EstimatedCostMonthUsd{ 0.0 };
        int64_t UpdatedAtMs{ 0 };
        int64_t RateLimitsUpdatedAtMs{ 0 };
        UsageRateLimitWindow PrimaryLimit{};
        UsageRateLimitWindow SecondaryLimit{};
        bool RateLimitsFromLiveRpc{ false };
        std::wstring PlanLabel;
        std::wstring ApiEndpointLabel;
        std::wstring ApiBaseUrlHost;
        bool IsThirdPartyEndpoint{ false };
        UsageTokenBreakdown Breakdown24h{};
        UsageTokenBreakdown Breakdown7d{};
        UsageTokenBreakdown Breakdown30d{};
    };

    struct WorkspaceUsageSnapshot
    {
        UsageProviderSummary Claude{ L"claude" };
        UsageProviderSummary Codex{ L"codex" };
        UsageProviderSummary Agy{ L"agy" };
        UsageProviderSummary Dsh{ L"dsh" };
        std::array<UsageTimeBucket, 24> Buckets24h{};
        std::array<UsageTimeBucket, 7> Buckets7d{};
        std::array<UsageTimeBucket, 30> Buckets30d{};
        std::vector<UsageModelEntry> Models24h;
        std::vector<UsageModelEntry> Models7d;
        std::vector<UsageModelEntry> Models30d;
        uint64_t TotalLast24hTokens{ 0 };
        uint64_t TotalWeekTokens{ 0 };
        uint64_t TotalMonthTokens{ 0 };
        double TotalEstimatedCost24hUsd{ 0.0 };
        double TotalEstimatedCostWeekUsd{ 0.0 };
        double TotalEstimatedCostMonthUsd{ 0.0 };
        uint32_t TotalCacheHitPercent{ 0 };
        uint32_t CacheHitFiles{ 0 };
        uint32_t ParsedFiles{ 0 };
        uint64_t ScanDurationMs{ 0 };
        int64_t GeneratedAtMs{ 0 };

        UsageTokenBreakdown BreakdownFor(const std::wstring_view range, const std::wstring_view provider) const noexcept
        {
            const auto pickRange = [range](const UsageProviderSummary& p) noexcept -> const UsageTokenBreakdown& {
                if (range == L"30d")
                {
                    return p.Breakdown30d;
                }
                if (range == L"7d")
                {
                    return p.Breakdown7d;
                }
                return p.Breakdown24h;
            };
            if (provider == L"claude")
            {
                return pickRange(Claude);
            }
            if (provider == L"codex")
            {
                return pickRange(Codex);
            }
            if (provider == L"agy")
            {
                return pickRange(Agy);
            }
            if (provider == L"dsh")
            {
                return pickRange(Dsh);
            }
            UsageTokenBreakdown sum{};
            sum.Add(pickRange(Claude));
            sum.Add(pickRange(Codex));
            sum.Add(pickRange(Agy));
            sum.Add(pickRange(Dsh));
            return sum;
        }
    };

    class WorkspaceUsageInspector final
    {
    public:
        static double EstimateCostUsd(std::wstring_view provider,
                                      std::wstring_view model,
                                      uint64_t input,
                                      uint64_t output,
                                      uint64_t cacheRead,
                                      uint64_t cacheWrite,
                                      uint64_t reasoning = 0) noexcept;

        static std::wstring FormatTokens(uint64_t tokens);
        static std::wstring FormatUsd(double usd);
        static std::wstring FormatResetCountdown(int64_t resetsAtMs, int64_t nowMs);
        static std::wstring FormatRelativeAge(int64_t updatedAtMs, int64_t nowMs);
        static std::optional<int64_t> ParseIso8601TimestampMs(std::wstring_view text) noexcept;

        static std::filesystem::path DefaultIndexCachePath() noexcept;
        static WorkspaceUsageSnapshot InspectCurrentUser(const std::filesystem::path& indexCachePath = {});
        static WorkspaceUsageSnapshot Inspect(const std::filesystem::path& homeDir,
                                              int64_t nowMs = 0,
                                              const std::filesystem::path& indexCachePath = {});
    };
}
