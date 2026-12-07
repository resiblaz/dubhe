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

        uint64_t TotalTokens() const noexcept
        {
            return ClaudeTokens + CodexTokens + AgyTokens;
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
            return TotalTokens();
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
        double EstimatedCostUsd{ 0.0 };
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
        uint64_t InputTokensWeek{ 0 };
        uint64_t OutputTokensWeek{ 0 };
        uint64_t CacheReadTokensWeek{ 0 };
        uint64_t CacheWriteTokensWeek{ 0 };
        uint32_t CacheHitPercent{ 0 };
        uint32_t Sessions7d{ 0 };
        uint32_t Turns7d{ 0 };
        double EstimatedCost24hUsd{ 0.0 };
        double EstimatedCostWeekUsd{ 0.0 };
        int64_t UpdatedAtMs{ 0 };
        int64_t RateLimitsUpdatedAtMs{ 0 };
        UsageRateLimitWindow PrimaryLimit{};
        UsageRateLimitWindow SecondaryLimit{};
    };

    struct WorkspaceUsageSnapshot
    {
        UsageProviderSummary Claude{ L"claude" };
        UsageProviderSummary Codex{ L"codex" };
        UsageProviderSummary Agy{ L"agy" };
        std::array<UsageTimeBucket, 24> Buckets24h{};
        std::array<UsageTimeBucket, 7> Buckets7d{};
        std::vector<UsageModelEntry> Models24h;
        std::vector<UsageModelEntry> Models7d;
        uint64_t TotalLast24hTokens{ 0 };
        uint64_t TotalWeekTokens{ 0 };
        double TotalEstimatedCost24hUsd{ 0.0 };
        double TotalEstimatedCostWeekUsd{ 0.0 };
        uint32_t TotalCacheHitPercent{ 0 };
        int64_t GeneratedAtMs{ 0 };
    };

    class WorkspaceUsageInspector final
    {
    public:
        static double EstimateCostUsd(std::wstring_view provider,
                                      std::wstring_view model,
                                      uint64_t input,
                                      uint64_t output,
                                      uint64_t cacheRead,
                                      uint64_t cacheWrite) noexcept;

        static std::wstring FormatTokens(uint64_t tokens);
        static std::wstring FormatUsd(double usd);
        static std::wstring FormatResetCountdown(int64_t resetsAtMs, int64_t nowMs);
        static std::wstring FormatRelativeAge(int64_t updatedAtMs, int64_t nowMs);
        static std::optional<int64_t> ParseIso8601TimestampMs(std::wstring_view text) noexcept;

        static WorkspaceUsageSnapshot InspectCurrentUser();
        static WorkspaceUsageSnapshot Inspect(const std::filesystem::path& homeDir, int64_t nowMs = 0);
    };
}
