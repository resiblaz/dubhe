// Licensed under the MIT license.
#pragma once

#include "AgyAccountsPane.h"
#include <array>

namespace TerminalApp::AgyAccounts
{
    inline constexpr std::array<std::wstring_view, 5> QuotaTierIds{
        L"gemini-5h", L"gemini-weekly", L"gemini-argon-wtu-weekly", L"3p-5h", L"3p-weekly"
    };

    std::wstring AgyLoginCommandline();
    std::vector<QuotaTier> ParseAgyUsage(std::string_view output);
    QuotaSnapshot QueryAgyQuota();
}
