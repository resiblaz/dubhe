// Licensed under the MIT license.
#pragma once

#include "AgyAccountsPane.h"
#include <array>
#include <map>

namespace TerminalApp::AgyAccounts
{
    inline constexpr std::array<std::wstring_view, 5> QuotaTierIds{
        L"gemini-5h", L"gemini-weekly", L"gemini-argon-wtu-weekly", L"3p-5h", L"3p-weekly"
    };

    inline constexpr double LowQuotaWarningThreshold = 0.20;

    std::wstring AgyLoginCommandline(const std::map<std::wstring, std::wstring>& proxyEnvironment = {});
    std::vector<QuotaTier> ParseAgyUsage(std::string_view output);
    QuotaSnapshot QueryAgyQuota();

    std::wstring FormatCompactAccountLabel(std::wstring_view label, size_t maxChars = 16);
    std::wstring AccountInitial(std::wstring_view primary, std::wstring_view secondary = {});
    std::optional<double> AccountMinQuotaFraction(const Account& account) noexcept;
    std::optional<std::wstring> FindRecommendedSwitchTarget(const AccountList& list);
    std::optional<int64_t> ParseIso8601UtcMilliseconds(std::wstring_view iso) noexcept;
    std::optional<std::wstring> FormatQuotaResetCountdown(std::wstring_view resetTimeIso, int64_t nowMs);
}
