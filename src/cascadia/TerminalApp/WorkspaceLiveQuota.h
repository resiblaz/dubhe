// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "WorkspaceUsageInspector.h"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace winrt::TerminalApp::implementation::WorkspaceLiveQuota
{
    inline constexpr std::chrono::seconds DefaultFreshnessTtl{ 150 };
    inline constexpr std::chrono::seconds DefaultCodexTimeout{ 10 };
    inline constexpr std::chrono::seconds DefaultClaudeTimeout{ 12 };

    struct LiveQuotaResult
    {
        bool Valid{ false };
        std::wstring PlanLabel;
        std::wstring AccountLabel;
        UsageRateLimitWindow PrimaryLimit{};   // 5h window
        UsageRateLimitWindow SecondaryLimit{}; // 7d window
        int64_t UpdatedAtMs{ 0 };
    };

    // Pure parsers exposed for deterministic unit testing.
    std::optional<LiveQuotaResult> ParseCodexAppServerResponses(std::string_view accountResponseJson,
                                                                std::string_view limitsResponseJson,
                                                                int64_t nowMs);
    std::optional<LiveQuotaResult> ParseClaudeUsageOutput(std::string_view rawStdoutUtf8,
                                                          int64_t nowMs);

    // Cached reads & live refresh helpers (safe to call from background threads).
    std::optional<LiveQuotaResult> CachedCodexQuota();
    std::optional<LiveQuotaResult> CachedClaudeQuota();

    std::optional<LiveQuotaResult> RefreshCodexLiveQuota(bool force = false,
                                                         std::chrono::milliseconds timeout = DefaultCodexTimeout);
    std::optional<LiveQuotaResult> RefreshClaudeLiveQuota(bool isThirdPartyEndpoint,
                                                          bool force = false,
                                                          std::chrono::milliseconds timeout = DefaultClaudeTimeout);
}
