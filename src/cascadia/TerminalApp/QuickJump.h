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
        OpenExplorer,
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
        Warning,
        Danger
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
        std::function<JumpPreview(const winrt::hstring&)> PreviewInDirectory;
        bool Directory{};
        bool Favorite{};
        bool PreviousDirectory{};
        bool AgentPreset{};
        winrt::hstring Provider;
        winrt::hstring Identity;
        winrt::hstring DirectoryPath;
        winrt::hstring RememberedPresetId;
        winrt::hstring RememberedPresetName;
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

    struct JumpDirectoryFrecency
    {
        std::wstring Path;
        uint32_t Visits{ 1 };
        int64_t LastEpochSec{ 0 };

        static std::optional<JumpDirectoryFrecency> Parse(const std::wstring_view raw)
        {
            constexpr std::wstring_view prefix{ L"frec|" };
            if (raw.starts_with(prefix))
            {
                const auto rest = raw.substr(prefix.size());
                const auto sep1 = rest.find(L'|');
                if (sep1 == std::wstring_view::npos)
                {
                    return std::nullopt;
                }
                const auto sep2 = rest.find(L'|', sep1 + 1);
                if (sep2 == std::wstring_view::npos)
                {
                    return std::nullopt;
                }
                const auto visitsView = rest.substr(0, sep1);
                const auto epochView = rest.substr(sep1 + 1, sep2 - sep1 - 1);
                const auto pathView = rest.substr(sep2 + 1);
                const auto dir = JumpDirectory::Parse(pathView);
                if (!dir)
                {
                    return std::nullopt;
                }
                auto parseU64 = [](const std::wstring_view sv) noexcept -> std::optional<uint64_t> {
                    if (sv.empty() || sv.size() > 18)
                    {
                        return std::nullopt;
                    }
                    uint64_t v = 0;
                    for (const auto ch : sv)
                    {
                        if (ch < L'0' || ch > L'9')
                        {
                            return std::nullopt;
                        }
                        v = v * 10 + static_cast<uint64_t>(ch - L'0');
                    }
                    return v;
                };
                const auto parsedVisits = parseU64(visitsView);
                const auto parsedEpoch = parseU64(epochView);
                if (!parsedVisits || !parsedEpoch)
                {
                    return std::nullopt;
                }
                const auto visits = static_cast<uint32_t>(std::clamp<uint64_t>(*parsedVisits, 1ULL, 9999ULL));
                return JumpDirectoryFrecency{
                    .Path = dir->Path,
                    .Visits = visits,
                    .LastEpochSec = static_cast<int64_t>(*parsedEpoch),
                };
            }

            // Backwards-compatible legacy plain-path entry.
            if (const auto dir = JumpDirectory::Parse(raw))
            {
                return JumpDirectoryFrecency{
                    .Path = dir->Path,
                    .Visits = 1,
                    .LastEpochSec = 0,
                };
            }
            return std::nullopt;
        }

        std::wstring Serialize() const
        {
            return L"frec|" + std::to_wstring(std::max<uint32_t>(1u, Visits)) + L"|" +
                   std::to_wstring(std::max<int64_t>(0, LastEpochSec)) + L"|" + Path;
        }

        double Score(const int64_t nowEpochSec) const noexcept
        {
            const double weight = static_cast<double>(std::max<uint32_t>(1u, Visits));
            if (LastEpochSec <= 0 || nowEpochSec <= 0)
            {
                return weight * 0.5;
            }
            const int64_t ageSec = std::max<int64_t>(0, nowEpochSec - LastEpochSec);
            if (ageSec <= 3600)
            {
                return weight * 4.0;
            }
            if (ageSec <= 86400)
            {
                return weight * 2.0;
            }
            if (ageSec <= 604800)
            {
                return weight * 1.0;
            }
            return weight * 0.5;
        }
    };

    inline bool RecordQuickJumpFrecency(
        std::vector<std::wstring>& entries,
        const std::wstring_view rawPath,
        const int64_t nowEpochSec,
        const size_t maxEntries = 64)
    {
        const auto parsedDir = JumpDirectory::Parse(rawPath);
        if (!parsedDir)
        {
            return false;
        }

        uint32_t visits = 1;
        int64_t prevEpoch = 0;
        bool found = false;
        size_t foundIndex = 0;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            if (const auto rec = JumpDirectoryFrecency::Parse(entries[i]);
                rec && til::equals_insensitive_ascii(rec->Path, parsedDir->Path))
            {
                visits = rec->Visits;
                prevEpoch = rec->LastEpochSec;
                found = true;
                foundIndex = i;
                break;
            }
        }

        if (found && foundIndex == 0 && prevEpoch > 0 && nowEpochSec >= prevEpoch && (nowEpochSec - prevEpoch) < 3)
        {
            return false;
        }

        if (found)
        {
            if (prevEpoch <= 0 || nowEpochSec < prevEpoch || (nowEpochSec - prevEpoch) >= 3)
            {
                visits = std::min<uint32_t>(visits + 1u, 9999u);
            }
        }

        std::erase_if(entries, [&](const std::wstring& value) {
            const auto rec = JumpDirectoryFrecency::Parse(value);
            return rec && til::equals_insensitive_ascii(rec->Path, parsedDir->Path);
        });

        JumpDirectoryFrecency updated{
            .Path = parsedDir->Path,
            .Visits = visits,
            .LastEpochSec = std::max<int64_t>(0, nowEpochSec),
        };
        entries.insert(entries.begin(), updated.Serialize());
        if (entries.size() > maxEntries)
        {
            entries.resize(maxEntries);
        }
        return true;
    }

    inline std::vector<JumpDirectoryFrecency> SortQuickJumpFrecency(
        const std::vector<std::wstring>& rawEntries,
        const int64_t nowEpochSec)
    {
        std::vector<JumpDirectoryFrecency> ranked;
        ranked.reserve(rawEntries.size());
        for (const auto& raw : rawEntries)
        {
            const auto rec = JumpDirectoryFrecency::Parse(raw);
            if (!rec)
            {
                continue;
            }
            const bool dup = std::any_of(ranked.begin(), ranked.end(), [&](const auto& existing) {
                return til::equals_insensitive_ascii(existing.Path, rec->Path);
            });
            if (!dup)
            {
                ranked.push_back(*rec);
            }
        }
        std::stable_sort(ranked.begin(), ranked.end(), [&](const auto& a, const auto& b) {
            const auto sa = a.Score(nowEpochSec);
            const auto sb = b.Score(nowEpochSec);
            if (sa != sb)
            {
                return sa > sb;
            }
            return a.LastEpochSec > b.LastEpochSec;
        });
        return ranked;
    }

    inline bool ReorderJumpDirectoryBookmark(
        std::vector<std::wstring>& entries,
        const std::wstring_view targetPath,
        const int delta)
    {
        if (delta == 0 || entries.size() < 2)
        {
            return false;
        }
        const auto target = JumpDirectory::Parse(targetPath);
        if (!target)
        {
            return false;
        }
        for (size_t i = 0; i < entries.size(); ++i)
        {
            if (const auto candidate = JumpDirectory::Parse(entries[i]);
                candidate && til::equals_insensitive_ascii(candidate->Path, target->Path))
            {
                const int nextIdx = static_cast<int>(i) + (delta < 0 ? -1 : 1);
                if (nextIdx < 0 || nextIdx >= static_cast<int>(entries.size()))
                {
                    return false;
                }
                std::swap(entries[i], entries[static_cast<size_t>(nextIdx)]);
                return true;
            }
        }
        return false;
    }

    inline std::optional<JumpDirectory> FindPreviousJumpDirectory(
        const std::wstring_view currentWorkingDirectory,
        const std::vector<std::wstring>& recentDirectories)
    {
        const auto current = JumpDirectory::Parse(currentWorkingDirectory);
        for (const auto& entry : recentDirectories)
        {
            const auto rec = JumpDirectoryFrecency::Parse(entry);
            if (!rec)
            {
                continue;
            }
            if (current && til::equals_insensitive_ascii(current->Path, rec->Path))
            {
                continue;
            }
            return JumpDirectory{ {}, rec->Path };
        }
        return std::nullopt;
    }

    enum class JumpAgentTarget
    {
        Smart,
        SplitPane,
        NewTab,
        NewWorkspace
    };

    enum class JumpAgentRisk
    {
        Safe,
        Auto,
        Danger
    };

    struct JumpAgentPreset
    {
        std::wstring Id;
        std::wstring Name;
        std::wstring Provider;
        std::wstring PermissionMode;
        JumpAgentTarget Target{ JumpAgentTarget::Smart };
        std::wstring WorkingDirectory;
        std::wstring ExtraArgs;

        static std::wstring NormalizeProvider(const std::wstring_view raw)
        {
            std::wstring lower{ raw };
            for (auto& ch : lower)
            {
                if (ch >= L'A' && ch <= L'Z')
                {
                    ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
            }
            if (lower == L"agy" || lower == L"claude" || lower == L"codex" || lower == L"dsh")
            {
                return lower;
            }
            return {};
        }

        static std::wstring NormalizePermissionMode(const std::wstring_view provider, const std::wstring_view raw)
        {
            std::wstring lower{ raw };
            for (auto& ch : lower)
            {
                if (ch >= L'A' && ch <= L'Z')
                {
                    ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
            }
            if (provider == L"agy")
            {
                if (lower == L"skip" || lower == L"auto" || lower == L"default")
                {
                    return lower;
                }
                return L"default";
            }
            if (provider == L"claude")
            {
                if (lower == L"skip" || lower == L"default")
                {
                    return lower;
                }
                if (lower == L"acceptedits")
                {
                    return L"acceptEdits";
                }
                return L"default";
            }
            if (provider == L"codex")
            {
                if (lower == L"yolo" || lower == L"full-auto" || lower == L"default")
                {
                    return lower;
                }
                return L"default";
            }
            if (provider == L"dsh")
            {
                if (lower == L"danger" || lower == L"auto" || lower == L"default")
                {
                    return lower;
                }
                return L"default";
            }
            return L"default";
        }

        static std::wstring_view TargetToString(const JumpAgentTarget target) noexcept
        {
            switch (target)
            {
            case JumpAgentTarget::SplitPane:
                return L"split";
            case JumpAgentTarget::NewTab:
                return L"tab";
            case JumpAgentTarget::NewWorkspace:
                return L"workspace";
            case JumpAgentTarget::Smart:
            default:
                return L"smart";
            }
        }

        static JumpAgentTarget ParseTarget(const std::wstring_view raw) noexcept
        {
            if (til::equals_insensitive_ascii(raw, L"split"))
            {
                return JumpAgentTarget::SplitPane;
            }
            if (til::equals_insensitive_ascii(raw, L"tab"))
            {
                return JumpAgentTarget::NewTab;
            }
            if (til::equals_insensitive_ascii(raw, L"workspace"))
            {
                return JumpAgentTarget::NewWorkspace;
            }
            return JumpAgentTarget::Smart;
        }

        static bool IsSafeExtraArgs(const std::wstring_view raw) noexcept
        {
            for (const auto ch : raw)
            {
                if (ch < L' ' || ch == 0x7F)
                {
                    return false;
                }
            }
            return raw.find_first_of(L"\"'`%$;&|<>(){}!\r\n") == std::wstring_view::npos;
        }

        static std::wstring SanitizeExtraArgs(const std::wstring_view raw)
        {
            const auto start = raw.find_first_not_of(L" \t");
            if (start == std::wstring_view::npos)
            {
                return {};
            }
            const auto trimmed = raw.substr(start, raw.find_last_not_of(L" \t") + 1 - start);
            if (!IsSafeExtraArgs(trimmed))
            {
                return {};
            }
            std::wstring collapsed;
            collapsed.reserve(trimmed.size());
            bool prevSpace = false;
            for (const auto ch : trimmed)
            {
                if (ch == L' ' || ch == L'\t')
                {
                    if (!prevSpace)
                    {
                        collapsed.push_back(L' ');
                        prevSpace = true;
                    }
                }
                else
                {
                    collapsed.push_back(ch);
                    prevSpace = false;
                }
            }
            return collapsed;
        }

        static std::wstring SanitizeLabel(const std::wstring_view raw)
        {
            std::wstring cleaned;
            cleaned.reserve(raw.size());
            for (const auto ch : raw)
            {
                if (ch < L' ' || ch == 0x7F)
                {
                    continue;
                }
                cleaned.push_back(ch == L'|' ? L'-' : ch);
            }
            const auto start = cleaned.find_first_not_of(L" \t");
            if (start == std::wstring::npos)
            {
                return {};
            }
            return cleaned.substr(start, cleaned.find_last_not_of(L" \t") + 1 - start);
        }

        static std::optional<JumpAgentPreset> Parse(const std::wstring_view raw)
        {
            constexpr std::wstring_view prefix{ L"preset|" };
            if (!raw.starts_with(prefix))
            {
                return std::nullopt;
            }
            std::array<std::wstring_view, 7> parts{};
            std::wstring_view rem = raw.substr(prefix.size());
            for (size_t i = 0; i < 6; ++i)
            {
                const auto sep = rem.find(L'|');
                if (sep == std::wstring_view::npos)
                {
                    return std::nullopt;
                }
                parts[i] = rem.substr(0, sep);
                rem.remove_prefix(sep + 1);
            }
            parts[6] = rem;

            const auto id = SanitizeLabel(parts[0]);
            const auto provider = NormalizeProvider(parts[1]);
            const auto name = SanitizeLabel(parts[4]);
            if (id.empty() || provider.empty() || name.empty())
            {
                return std::nullopt;
            }
            std::wstring workingDir;
            if (!parts[5].empty())
            {
                const auto parsedDir = JumpDirectory::Parse(parts[5]);
                if (!parsedDir)
                {
                    return std::nullopt;
                }
                workingDir = parsedDir->Path;
            }
            if (!parts[6].empty() && !IsSafeExtraArgs(parts[6]))
            {
                return std::nullopt;
            }

            return JumpAgentPreset{
                .Id = id,
                .Name = name,
                .Provider = provider,
                .PermissionMode = NormalizePermissionMode(provider, parts[2]),
                .Target = ParseTarget(parts[3]),
                .WorkingDirectory = std::move(workingDir),
                .ExtraArgs = SanitizeExtraArgs(parts[6]),
            };
        }

        std::wstring Serialize() const
        {
            const auto id = SanitizeLabel(Id);
            const auto provider = NormalizeProvider(Provider);
            const auto perm = NormalizePermissionMode(provider, PermissionMode);
            const auto name = SanitizeLabel(Name);
            std::wstring dir;
            if (!WorkingDirectory.empty())
            {
                if (const auto parsed = JumpDirectory::Parse(WorkingDirectory))
                {
                    dir = parsed->Path;
                }
            }
            const auto extra = SanitizeExtraArgs(ExtraArgs);
            return L"preset|" + id + L"|" + provider + L"|" + perm + L"|" +
                   std::wstring{ TargetToString(Target) } + L"|" + name + L"|" + dir + L"|" + extra;
        }

        JumpAgentRisk Risk() const noexcept
        {
            if (PermissionMode == L"skip" || PermissionMode == L"yolo" || PermissionMode == L"danger")
            {
                return JumpAgentRisk::Danger;
            }
            if (PermissionMode == L"auto" || PermissionMode == L"acceptEdits" || PermissionMode == L"full-auto")
            {
                return JumpAgentRisk::Auto;
            }
            return JumpAgentRisk::Safe;
        }

        std::wstring_view CommandName() const noexcept
        {
            if (Provider == L"claude")
            {
                return L"claude";
            }
            if (Provider == L"codex")
            {
                return L"codex";
            }
            if (Provider == L"dsh")
            {
                return L"dsh-tui";
            }
            return L"agy";
        }

        std::wstring DshPermissionEnvValue() const
        {
            if (Provider != L"dsh")
            {
                return {};
            }
            if (PermissionMode == L"danger")
            {
                return L"danger-full-access";
            }
            if (PermissionMode == L"auto")
            {
                return L"auto";
            }
            return {};
        }

        std::wstring CliFlags() const
        {
            std::wstring flags;
            if (Provider == L"agy")
            {
                if (PermissionMode == L"skip")
                {
                    flags = L"--dangerously-skip-permissions";
                }
                else if (PermissionMode == L"auto")
                {
                    flags = L"--mode auto";
                }
            }
            else if (Provider == L"claude")
            {
                if (PermissionMode == L"skip")
                {
                    flags = L"--dangerously-skip-permissions";
                }
                else if (PermissionMode == L"acceptEdits")
                {
                    flags = L"--permission-mode acceptEdits";
                }
            }
            else if (Provider == L"codex")
            {
                if (PermissionMode == L"yolo")
                {
                    flags = L"--dangerously-bypass-approvals-and-sandbox";
                }
                else if (PermissionMode == L"full-auto")
                {
                    flags = L"--full-auto";
                }
            }

            const auto extra = SanitizeExtraArgs(ExtraArgs);
            if (!extra.empty())
            {
                if (!flags.empty())
                {
                    flags.push_back(L' ');
                }
                flags.append(extra);
            }
            return flags;
        }

        std::wstring PreviewCommand() const
        {
            const auto cmd = CommandName();
            const auto flags = CliFlags();
            const auto dshEnv = DshPermissionEnvValue();
            std::wstring out;
            if (!dshEnv.empty())
            {
                out.append(L"$env:DSH_PERMISSION_MODE='");
                out.append(dshEnv);
                out.append(L"'; ");
            }
            out.append(cmd);
            if (!flags.empty())
            {
                out.push_back(L' ');
                out.append(flags);
            }
            return out;
        }

        std::wstring InPlaceCommandForShell(const JumpShellKind shell) const
        {
            if (shell != JumpShellKind::PowerShell && shell != JumpShellKind::Cmd && shell != JumpShellKind::Bash)
            {
                return {};
            }
            const auto cmd = CommandName();
            const auto flags = CliFlags();
            const auto dshEnv = DshPermissionEnvValue();
            std::wstring invocation{ cmd };
            if (!flags.empty())
            {
                invocation.push_back(L' ');
                invocation.append(flags);
            }
            std::wstring line;
            if (!dshEnv.empty())
            {
                if (shell == JumpShellKind::PowerShell)
                {
                    line = L"$env:DSH_PERMISSION_MODE='" + dshEnv + L"'; " + invocation;
                }
                else if (shell == JumpShellKind::Cmd)
                {
                    line = L"set \"DSH_PERMISSION_MODE=" + dshEnv + L"\" & " + invocation;
                }
                else
                {
                    line = L"DSH_PERMISSION_MODE='" + dshEnv + L"' " + invocation;
                }
            }
            else
            {
                line = std::move(invocation);
            }
            line.push_back(L'\r');
            return line;
        }

        std::wstring InPlaceCommandForShellInDirectory(const JumpShellKind shell, const std::wstring_view targetDir, const bool needCd) const
        {
            if (!needCd || targetDir.empty())
            {
                return InPlaceCommandForShell(shell);
            }
            if (shell != JumpShellKind::PowerShell && shell != JumpShellKind::Cmd && shell != JumpShellKind::Bash)
            {
                return {};
            }
            const auto dir = JumpDirectory::Parse(targetDir);
            if (!dir)
            {
                return {};
            }
            auto cdCmd = dir->CdCommandForShell(shell, false);
            auto agentCmd = InPlaceCommandForShell(shell);
            if (cdCmd.empty() || agentCmd.empty())
            {
                return {};
            }
            if (cdCmd.back() == L'\r')
            {
                cdCmd.pop_back();
            }
            if (agentCmd.back() == L'\r')
            {
                agentCmd.pop_back();
            }
            if (shell == JumpShellKind::PowerShell)
            {
                return cdCmd + L"; if ($?) { " + agentCmd + L" }\r";
            }
            if (shell == JumpShellKind::Cmd)
            {
                if (!DshPermissionEnvValue().empty())
                {
                    return cdCmd + L" && (" + agentCmd + L")\r";
                }
                return cdCmd + L" && " + agentCmd + L"\r";
            }
            return cdCmd + L" && " + agentCmd + L"\r";
        }

        std::wstring PreviewCommandInDirectory(const JumpShellKind shell, const std::wstring_view targetDir, const bool needCd) const
        {
            if (!needCd || targetDir.empty())
            {
                return PreviewCommand();
            }
            const auto displayShell = (shell == JumpShellKind::Cmd || shell == JumpShellKind::Bash) ?
                                          shell :
                                          JumpShellKind::PowerShell;
            const auto dir = JumpDirectory::Parse(targetDir);
            if (!dir)
            {
                return PreviewCommand();
            }
            auto cdPreview = dir->CdCommandForShell(displayShell, true);
            auto agentCmd = InPlaceCommandForShell(displayShell);
            if (cdPreview.empty() || agentCmd.empty())
            {
                return PreviewCommand();
            }
            if (agentCmd.back() == L'\r')
            {
                agentCmd.pop_back();
            }
            if (displayShell == JumpShellKind::PowerShell)
            {
                return cdPreview + L"; " + agentCmd;
            }
            if (displayShell == JumpShellKind::Cmd && !DshPermissionEnvValue().empty())
            {
                return cdPreview + L" && (" + agentCmd + L")";
            }
            return cdPreview + L" && " + agentCmd;
        }

        static std::vector<JumpAgentPreset> DefaultPresets()
        {
            return {
                { L"builtin:agy-skip", L"AGY · 免审批", L"agy", L"skip", JumpAgentTarget::Smart, {}, {} },
                { L"builtin:claude-skip", L"Claude · 免审批", L"claude", L"skip", JumpAgentTarget::Smart, {}, {} },
                { L"builtin:codex-full-auto", L"Codex · 全自动", L"codex", L"full-auto", JumpAgentTarget::Smart, {}, {} },
                { L"builtin:dsh-auto", L"DSH · 自动模式", L"dsh", L"auto", JumpAgentTarget::Smart, {}, {} },
                { L"builtin:codex-yolo", L"Codex · 免审批", L"codex", L"yolo", JumpAgentTarget::Smart, {}, {} },
                { L"builtin:agy-safe", L"AGY · 标准安全", L"agy", L"default", JumpAgentTarget::SplitPane, {}, {} },
                { L"builtin:claude-safe", L"Claude · 标准安全", L"claude", L"default", JumpAgentTarget::SplitPane, {}, {} },
            };
        }

        static bool ReorderPresets(std::vector<JumpAgentPreset>& presets, const std::wstring_view id, const int delta)
        {
            if (delta == 0 || presets.size() < 2)
            {
                return false;
            }
            for (size_t i = 0; i < presets.size(); ++i)
            {
                if (presets[i].Id == id)
                {
                    const int nextIdx = static_cast<int>(i) + (delta < 0 ? -1 : 1);
                    if (nextIdx < 0 || nextIdx >= static_cast<int>(presets.size()))
                    {
                        return false;
                    }
                    std::swap(presets[i], presets[static_cast<size_t>(nextIdx)]);
                    return true;
                }
            }
            return false;
        }
    };

    inline constexpr std::wstring_view QuickJumpPresetsCustomizedMarker{ L"presets_customized" };

    struct JumpDirectoryAgentBinding
    {
        std::wstring DirectoryPath;
        std::wstring PresetId;

        static std::optional<JumpDirectoryAgentBinding> Parse(const std::wstring_view raw)
        {
            constexpr std::wstring_view prefix{ L"diragent|" };
            if (!raw.starts_with(prefix))
            {
                return std::nullopt;
            }
            const auto rest = raw.substr(prefix.size());
            const auto sep = rest.find(L'|');
            if (sep == std::wstring_view::npos)
            {
                return std::nullopt;
            }
            const auto presetId = JumpAgentPreset::SanitizeLabel(rest.substr(0, sep));
            const auto dir = JumpDirectory::Parse(rest.substr(sep + 1));
            if (presetId.empty() || !dir)
            {
                return std::nullopt;
            }
            return JumpDirectoryAgentBinding{
                .DirectoryPath = dir->Path,
                .PresetId = presetId,
            };
        }

        std::wstring Serialize() const
        {
            const auto presetId = JumpAgentPreset::SanitizeLabel(PresetId);
            const auto dir = JumpDirectory::Parse(DirectoryPath);
            if (presetId.empty() || !dir)
            {
                return {};
            }
            return L"diragent|" + presetId + L"|" + dir->Path;
        }
    };

    inline std::vector<JumpAgentPreset> ParseStoredAgentPresets(
        const std::vector<std::wstring>& rawEntries,
        const bool hasStoredValue)
    {
        if (!hasStoredValue)
        {
            return JumpAgentPreset::DefaultPresets();
        }
        bool customized = false;
        std::vector<JumpAgentPreset> list;
        for (const auto& item : rawEntries)
        {
            if (item == QuickJumpPresetsCustomizedMarker)
            {
                customized = true;
                continue;
            }
            if (std::wstring_view{ item }.starts_with(L"preset|"))
            {
                customized = true;
                if (auto parsed = JumpAgentPreset::Parse(item))
                {
                    list.emplace_back(std::move(*parsed));
                }
            }
        }
        if (!customized)
        {
            return JumpAgentPreset::DefaultPresets();
        }
        return list;
    }

    inline std::vector<std::wstring> BuildStoredAgentPresetsState(
        const std::vector<JumpAgentPreset>& presets,
        const std::vector<std::wstring>& existingRaw)
    {
        std::vector<std::wstring> out;
        out.reserve(presets.size() + existingRaw.size() + 1);
        out.emplace_back(QuickJumpPresetsCustomizedMarker);
        for (const auto& preset : presets)
        {
            out.emplace_back(preset.Serialize());
        }
        for (const auto& item : existingRaw)
        {
            if (JumpDirectoryAgentBinding::Parse(item).has_value())
            {
                out.emplace_back(item);
            }
        }
        return out;
    }

    inline std::optional<std::wstring> FindRememberedAgentForDirectory(
        const std::vector<std::wstring>& rawEntries,
        const std::wstring_view dirPath)
    {
        const auto dir = JumpDirectory::Parse(dirPath);
        if (!dir)
        {
            return std::nullopt;
        }
        for (const auto& item : rawEntries)
        {
            if (const auto binding = JumpDirectoryAgentBinding::Parse(item);
                binding && til::equals_insensitive_ascii(binding->DirectoryPath, dir->Path))
            {
                return binding->PresetId;
            }
        }
        return std::nullopt;
    }

    inline bool RecordDirectoryAgentMemory(
        std::vector<std::wstring>& rawEntries,
        const std::wstring_view dirPath,
        const std::wstring_view presetId,
        const size_t maxEntries = 64)
    {
        const auto dir = JumpDirectory::Parse(dirPath);
        const auto id = JumpAgentPreset::SanitizeLabel(presetId);
        if (!dir || id.empty() || maxEntries == 0)
        {
            return false;
        }
        std::vector<std::wstring> nonBindings;
        std::vector<std::wstring> bindings;
        for (const auto& item : rawEntries)
        {
            if (const auto parsed = JumpDirectoryAgentBinding::Parse(item))
            {
                if (!til::equals_insensitive_ascii(parsed->DirectoryPath, dir->Path))
                {
                    bindings.emplace_back(item);
                }
            }
            else
            {
                nonBindings.emplace_back(item);
            }
        }
        const JumpDirectoryAgentBinding fresh{ .DirectoryPath = dir->Path, .PresetId = id };
        bindings.insert(bindings.begin(), fresh.Serialize());
        if (bindings.size() > maxEntries)
        {
            bindings.resize(maxEntries);
        }
        rawEntries.clear();
        rawEntries.reserve(nonBindings.size() + bindings.size());
        for (auto& item : nonBindings)
        {
            rawEntries.emplace_back(std::move(item));
        }
        for (auto& item : bindings)
        {
            rawEntries.emplace_back(std::move(item));
        }
        return true;
    }

    inline std::vector<JumpAgentPreset> OrderPresetsForDirectory(
        std::vector<JumpAgentPreset> presets,
        const std::wstring_view rememberedPresetId)
    {
        if (rememberedPresetId.empty() || presets.size() < 2)
        {
            return presets;
        }
        for (size_t i = 1; i < presets.size(); ++i)
        {
            if (presets[i].Id == rememberedPresetId)
            {
                std::rotate(presets.begin(), presets.begin() + i, presets.begin() + i + 1);
                break;
            }
        }
        return presets;
    }
}
