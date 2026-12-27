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
        SplitPane,
        ClearAndJump,
        CopyCommand,
        NewTab,
        NewWorkspace,
        Edit,
        Remove
    };

    enum class JumpShellKind
    {
        Unknown,
        PowerShell,
        Cmd,
        Bash,
        Wsl
    };

    enum class JumpInPlaceState
    {
        Ready,
        HasDraft,
        Busy,
        Unsupported
    };

    enum class JumpStatusTone
    {
        None,
        Ready,
        Warning
    };

    struct JumpTerminalInspectionInput
    {
        bool HasControl{ false };
        bool Connected{ false };
        bool ReadOnly{ false };
        bool HasSelection{ false };
        bool InputBroadcastActive{ false };
        bool IsGlobalTab{ false };
        bool CanSplitPane{ false };
        bool IsAtEmptyShellPrompt{ false };
        bool ProcessTreeQueried{ false };
        bool HasActiveChild{ false };
        JumpShellKind Shell{ JumpShellKind::Unknown };
        std::wstring ShellName;
        std::wstring ActiveProcessName;
        std::wstring CurrentCommandline;
    };

    struct JumpTerminalContext
    {
        JumpInPlaceState State{ JumpInPlaceState::Unsupported };
        JumpShellKind Shell{ JumpShellKind::Unknown };
        std::wstring ShellName;
        std::wstring ActiveProcessName;
        std::wstring DraftText;
        bool CanSplitPane{ false };

        bool CanCdInPlace() const noexcept
        {
            return State == JumpInPlaceState::Ready && Shell != JumpShellKind::Unknown;
        }

        bool CanClearAndCd() const noexcept
        {
            return State == JumpInPlaceState::HasDraft &&
                   (Shell == JumpShellKind::PowerShell ||
                    Shell == JumpShellKind::Cmd ||
                    Shell == JumpShellKind::Bash);
        }
    };

    inline JumpTerminalContext ClassifyTerminalForQuickJump(const JumpTerminalInspectionInput& input)
    {
        JumpTerminalContext context{};
        context.Shell = input.Shell;
        context.ShellName = input.ShellName;
        context.ActiveProcessName = input.ActiveProcessName;
        context.CanSplitPane = input.CanSplitPane && !input.IsGlobalTab;

        if (!input.HasControl || !input.Connected || input.IsGlobalTab ||
            input.ReadOnly || input.HasSelection || input.InputBroadcastActive)
        {
            context.State = JumpInPlaceState::Unsupported;
            return context;
        }

        if (input.Shell == JumpShellKind::Unknown)
        {
            context.State = JumpInPlaceState::Unsupported;
            return context;
        }

        if (input.Shell == JumpShellKind::Wsl)
        {
            // Toolhelp cannot observe Linux child processes inside WSL. Only allow
            // in-place cd when OSC 133 confirms an empty main-buffer shell prompt.
            if (input.IsAtEmptyShellPrompt && (!input.ProcessTreeQueried || !input.HasActiveChild))
            {
                context.State = JumpInPlaceState::Ready;
            }
            else
            {
                context.State = JumpInPlaceState::Unsupported;
            }
            return context;
        }

        // Local interactive Windows shells (PowerShell, CMD, Git Bash).
        // Always check active child processes first so a nested process (e.g. agy, vim,
        // ssh, wsl, or a nested cmd inside pwsh) never receives root-shell cd syntax.
        if (input.ProcessTreeQueried)
        {
            if (input.HasActiveChild)
            {
                context.State = JumpInPlaceState::Busy;
                return context;
            }

            if (input.IsAtEmptyShellPrompt)
            {
                context.State = JumpInPlaceState::Ready;
                return context;
            }

            const auto firstNonSpace = input.CurrentCommandline.find_first_not_of(L" \t\r\n");
            if (firstNonSpace != std::wstring::npos)
            {
                const auto lastNonSpace = input.CurrentCommandline.find_last_not_of(L" \t\r\n");
                context.DraftText = input.CurrentCommandline.substr(firstNonSpace, lastNonSpace - firstNonSpace + 1);
                context.State = JumpInPlaceState::HasDraft;
                return context;
            }

            // No active child and no pending command before cursor. This safely supports
            // Oh-My-Posh right prompts, PSReadLine ghost predictions, and shells without OSC 133.
            context.State = JumpInPlaceState::Ready;
            return context;
        }

        context.State = input.IsAtEmptyShellPrompt ? JumpInPlaceState::Ready : JumpInPlaceState::Unsupported;
        return context;
    }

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
        winrt::hstring StatusBadge;
        JumpStatusTone StatusTone{ JumpStatusTone::None };
        winrt::hstring CommandPreview;
        winrt::hstring PrimaryActionLabel;
        bool PrimaryActionAccent{ false };
        bool CanClearAndCd{ false };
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
        bool PreviousDirectory{};
        winrt::hstring Provider;
        winrt::hstring Identity;
    };

    struct JumpDirectory
    {
        std::wstring Alias;
        std::wstring Path;

        static std::wstring_view BaseExecutableName(const std::wstring_view executablePath) noexcept
        {
            const auto slash = executablePath.find_last_of(L"\\/");
            auto file = slash == std::wstring_view::npos ? executablePath : executablePath.substr(slash + 1);
            if (file.size() > 4 && til::equals_insensitive_ascii(file.substr(file.size() - 4), L".exe"))
            {
                file.remove_suffix(4);
            }
            return file;
        }

        static JumpShellKind DetectShellKind(const std::wstring_view executableName) noexcept
        {
            const auto base = BaseExecutableName(executableName);
            if (til::equals_insensitive_ascii(base, L"pwsh") ||
                til::equals_insensitive_ascii(base, L"powershell"))
            {
                return JumpShellKind::PowerShell;
            }
            if (til::equals_insensitive_ascii(base, L"cmd"))
            {
                return JumpShellKind::Cmd;
            }
            if (til::equals_insensitive_ascii(base, L"bash") ||
                til::equals_insensitive_ascii(base, L"sh") ||
                til::equals_insensitive_ascii(base, L"zsh") ||
                til::equals_insensitive_ascii(base, L"git-bash"))
            {
                return JumpShellKind::Bash;
            }
            if (til::equals_insensitive_ascii(base, L"wsl") ||
                til::equals_insensitive_ascii(base, L"ubuntu") ||
                til::equals_insensitive_ascii(base, L"debian") ||
                til::equals_insensitive_ascii(base, L"kali") ||
                til::equals_insensitive_ascii(base, L"arch") ||
                til::equals_insensitive_ascii(base, L"alpine"))
            {
                return JumpShellKind::Wsl;
            }
            return JumpShellKind::Unknown;
        }

        static std::wstring_view ShellDisplayName(const JumpShellKind shell) noexcept
        {
            switch (shell)
            {
            case JumpShellKind::PowerShell:
                return L"pwsh";
            case JumpShellKind::Cmd:
                return L"cmd";
            case JumpShellKind::Bash:
                return L"bash";
            case JumpShellKind::Wsl:
                return L"wsl";
            default:
                return L"shell";
            }
        }

        static std::wstring NormalizeShellName(const std::wstring_view executableName, const JumpShellKind shell)
        {
            const auto base = BaseExecutableName(executableName);
            if (base.empty())
            {
                return std::wstring{ ShellDisplayName(shell) };
            }
            std::wstring normalized{ base };
            for (auto& ch : normalized)
            {
                if (ch >= L'A' && ch <= L'Z')
                {
                    ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
            }
            return normalized;
        }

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

        std::wstring CdCommandForShell(const JumpShellKind shell, const bool shortPreview = false) const
        {
            if (shell == JumpShellKind::Unknown || Path.size() < 3 || Path[1] != L':' || Path[2] != L'\\' ||
                !((Path[0] >= L'A' && Path[0] <= L'Z') || (Path[0] >= L'a' && Path[0] <= L'z')))
            {
                return {};
            }
            if (std::any_of(Path.begin(), Path.end(), [](const wchar_t c) {
                    return c < L' ' || c == 0x7f || c == L'\u0085' || c == L'\u2028' || c == L'\u2029';
                }))
            {
                return {};
            }

            switch (shell)
            {
            case JumpShellKind::PowerShell:
            {
                // PowerShell also accepts typographic single quotes as delimiters.
                if (Path.find_first_of(L"\u2018\u2019\u201a\u201b") != std::wstring::npos)
                {
                    return {};
                }
                std::wstring command{ shortPreview ? L"Set-Location -LiteralPath '" : L"Microsoft.PowerShell.Management\\Set-Location -LiteralPath '" };
                for (const auto c : Path)
                {
                    if (c == L'\'')
                    {
                        command.push_back(c);
                    }
                    command.push_back(c);
                }
                command.push_back(L'\'');
                if (!shortPreview)
                {
                    command.push_back(L'\r');
                }
                return command;
            }
            case JumpShellKind::Cmd:
            {
                // cmd.exe expands %VAR% and (under /v:on) !VAR! even inside double quotes.
                if (Path.find_first_of(L"\"%!") != std::wstring::npos)
                {
                    return {};
                }
                std::wstring command{ L"cd /d \"" };
                command.append(Path);
                command.push_back(L'"');
                if (!shortPreview)
                {
                    command.push_back(L'\r');
                }
                return command;
            }
            case JumpShellKind::Bash:
            {
                std::wstring posix;
                posix.reserve(Path.size() + 2);
                posix.push_back(L'/');
                const auto drive = Path[0];
                posix.push_back(drive >= L'A' && drive <= L'Z' ? static_cast<wchar_t>(drive - L'A' + L'a') : drive);
                posix.push_back(L'/');
                for (size_t i = 3; i < Path.size(); ++i)
                {
                    posix.push_back(Path[i] == L'\\' ? L'/' : Path[i]);
                }

                std::wstring command{ L"cd '" };
                for (const auto c : posix)
                {
                    if (c == L'\'')
                    {
                        command.append(L"'\\''");
                    }
                    else
                    {
                        command.push_back(c);
                    }
                }
                command.push_back(L'\'');
                if (!shortPreview)
                {
                    command.push_back(L'\r');
                }
                return command;
            }
            case JumpShellKind::Wsl:
            {
                std::wstring command{ L"cd \"$(wslpath -u '" };
                for (const auto c : Path)
                {
                    if (c == L'\'')
                    {
                        command.append(L"'\\''");
                    }
                    else
                    {
                        command.push_back(c);
                    }
                }
                command.append(L"')\"");
                if (!shortPreview)
                {
                    command.push_back(L'\r');
                }
                return command;
            }
            default:
                return {};
            }
        }

        std::wstring PowerShellCommand() const
        {
            return CdCommandForShell(JumpShellKind::PowerShell, false);
        }
    };

    inline std::wstring FormatQuickJumpDirectoryHotkey(const size_t oneBasedIndex, const bool filtering)
    {
        if (oneBasedIndex < 1 || oneBasedIndex > 9)
        {
            return {};
        }
        const auto digit = static_cast<wchar_t>(L'0' + oneBasedIndex);
        if (filtering)
        {
            std::wstring label{ L"Alt+" };
            label.push_back(digit);
            return label;
        }
        return std::wstring(1, digit);
    }

    inline std::optional<JumpDirectory> FindPreviousJumpDirectory(
        const std::wstring_view currentWorkingDirectory,
        const std::vector<std::wstring>& recentDirectories)
    {
        const auto current = JumpDirectory::Parse(currentWorkingDirectory);
        for (const auto& entry : recentDirectories)
        {
            const auto candidate = JumpDirectory::Parse(entry);
            if (!candidate)
            {
                continue;
            }
            if (current && til::equals_insensitive_ascii(current->Path, candidate->Path))
            {
                continue;
            }
            return candidate;
        }
        return std::nullopt;
    }
}
