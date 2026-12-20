// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <til/string.h>

namespace winrt::TerminalApp::implementation
{
    enum class JumpScope
    {
        All,
        Actions,
        Workspaces,
        Terminals,
        Directories,
        Usage,
        History,
        Count
    };

    enum class JumpIntent
    {
        Open,
        NewTab,
        NewWorkspace,
        Edit,
        Remove
    };

    struct JumpQuery
    {
        JumpScope Scope;
        std::wstring Text;
        std::wstring_view Range;

        static JumpQuery Parse(std::wstring_view input, JumpScope scope, std::wstring_view range)
        {
            constexpr std::wstring_view prefixes{ L">@#/?~" };
            if (!input.empty())
            {
                if (const auto pos = prefixes.find(input.front()); pos != std::wstring_view::npos)
                {
                    scope = static_cast<JumpScope>(pos + 1);
                    input.remove_prefix(1);
                }
            }

            JumpQuery query{ scope, {}, range };
            while (!input.empty())
            {
                const auto end = input.find_first_of(L" \t");
                const auto word = input.substr(0, end);
                input.remove_prefix(end == std::wstring_view::npos ? input.size() : end + 1);
                if (word.empty())
                {
                    continue;
                }

                // Only treat whole tokens as periods. A path, terminal or branch can contain "7d".
                if (scope == JumpScope::Usage || scope == JumpScope::All)
                {
                    std::wstring_view period;
                    if (til::equals_insensitive_ascii(word, L"7d") || word == L"7天" || word == L"近7天")
                    {
                        period = L"7d";
                    }
                    else if (til::equals_insensitive_ascii(word, L"30d") || word == L"30天" || word == L"近30天")
                    {
                        period = L"30d";
                    }
                    else if (til::equals_insensitive_ascii(word, L"24h") || word == L"24小时" || word == L"近24小时")
                    {
                        period = L"24h";
                    }
                    if (!period.empty())
                    {
                        query.Scope = JumpScope::Usage;
                        query.Range = period;
                        continue;
                    }
                }

                if (!query.Text.empty())
                {
                    query.Text.push_back(L' ');
                }
                query.Text.append(word);
            }
            return query;
        }
    };

    struct JumpMetric
    {
        winrt::hstring Label;
        winrt::hstring Value;
        double Percent{};
        winrt::hstring Provider;
    };

    struct JumpPreview
    {
        winrt::hstring Summary;
        winrt::hstring Details;
        std::vector<uint64_t> Trend;
        winrt::hstring Estimate;
        std::vector<JumpMetric> Metrics;
    };

    struct JumpEntry
    {
        JumpScope Scope{};
        winrt::hstring Name;
        winrt::hstring Subtitle;
        winrt::hstring Icon;
        winrt::hstring Keywords;
        winrt::hstring Hint;
        std::function<void(JumpIntent, std::wstring_view)> Invoke;
        std::function<JumpPreview(std::wstring_view)> Preview;
        bool Directory{};
        bool Favorite{};
        winrt::hstring Provider;
        winrt::hstring Identity;
    };

    struct JumpDirectory
    {
        std::wstring Alias;
        std::wstring Path;

        // A vertical bar cannot occur in a Windows path. Store one entry per
        // string in local ApplicationState so portable and installed builds stay separate.
        static std::optional<JumpDirectory> Parse(const std::wstring_view text)
        {
            const auto trim = [](std::wstring_view s) {
                const auto start = s.find_first_not_of(L" \t");
                return start == std::wstring_view::npos ? std::wstring_view{} : s.substr(start, s.find_last_not_of(L" \t") + 1 - start);
            };
            const auto separator = text.find(L'|');
            const auto alias = separator == std::wstring_view::npos ? std::wstring_view{} : trim(text.substr(0, separator));
            const auto path = trim(separator == std::wstring_view::npos ? text : text.substr(separator + 1));
            if (path.size() < 3 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/') ||
                !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
                path.find_first_of(L"<>:\"|?*", 2) != std::wstring_view::npos ||
                std::any_of(text.begin(), text.end(), [](auto c) { return c < L' '; }))
            {
                return std::nullopt;
            }
            JumpDirectory result{ std::wstring{ alias }, std::wstring{ path } };
            std::replace(result.Path.begin(), result.Path.end(), L'/', L'\\');
            while (result.Path.size() > 3 && result.Path.back() == L'\\')
            {
                result.Path.pop_back();
            }
            return result;
        }

        std::wstring PowerShellCommand() const
        {
            // PowerShell also accepts typographic single quotes as delimiters.
            if (Path.find_first_of(L"\u2018\u2019\u201a\u201b\u0085\u2028\u2029") != std::wstring::npos)
            {
                return {};
            }
            std::wstring command{ L"Microsoft.PowerShell.Management\\Set-Location -LiteralPath '" };
            for (const auto c : Path)
            {
                if (c == L'\'')
                {
                    command.push_back(c);
                }
                command.push_back(c);
            }
            command.append(L"'\r");
            return command;
        }
    };
}
