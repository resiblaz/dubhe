// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <winrt/Microsoft.Terminal.Settings.Model.h>
#include <winrt/Windows.Data.Json.h>

namespace winrt::TerminalApp::implementation::WorkspaceAgentResume
{
    inline constexpr uint32_t CurrentVersion{ 1 };
    inline constexpr std::wstring_view CodexProvider{ L"codex" };
    inline constexpr std::wstring_view ClaudeProvider{ L"claude" };
    inline constexpr std::wstring_view AgyProvider{ L"agy" };

    struct TrackedAgentSession
    {
        std::wstring Provider;
        std::wstring SessionId;
        std::wstring WorkingDirectory;
        std::wstring TranscriptPath;
        bool Active{ false };
        int64_t UpdatedAtMs{ 0 };
    };

    struct LivePaneInfo
    {
        winrt::guid WorkspaceId{};
        winrt::guid PaneSessionId{};
        uint32_t RootProcessId{ 0 };
        std::wstring WorkingDirectory;
    };

    namespace detail
    {
        inline std::wstring ToLowerAscii(const std::wstring_view text)
        {
            std::wstring lowered{ text };
            for (auto& ch : lowered)
            {
                if (ch >= L'A' && ch <= L'Z')
                {
                    ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
            }
            return lowered;
        }

        inline std::wstring_view TrimWhitespace(std::wstring_view text) noexcept
        {
            while (!text.empty() && (text.front() == L' ' || text.front() == L'\t' || text.front() == L'\r' || text.front() == L'\n'))
            {
                text.remove_prefix(1);
            }
            while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' || text.back() == L'\r' || text.back() == L'\n'))
            {
                text.remove_suffix(1);
            }
            return text;
        }

        inline bool IsLocalDriveAbsolutePath(const std::wstring_view path) noexcept
        {
            return path.size() >= 3 &&
                   ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
                   path[1] == L':' &&
                   (path[2] == L'\\' || path[2] == L'/') &&
                   !path.starts_with(L"\\\\") &&
                   !path.starts_with(L"//");
        }

        inline std::optional<winrt::guid> TryParsePlainGuid(std::wstring_view text) noexcept
        {
            text = TrimWhitespace(text);
            if (text.size() == 38 && text.front() == L'{' && text.back() == L'}')
            {
                text = text.substr(1, 36);
            }
            if (text.size() != 36)
            {
                return std::nullopt;
            }
            for (size_t i = 0; i < 36; ++i)
            {
                const auto ch = text[i];
                const auto isHyphen = i == 8 || i == 13 || i == 18 || i == 23;
                const auto isHex = (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f') || (ch >= L'A' && ch <= L'F');
                if (isHyphen ? ch != L'-' : !isHex)
                {
                    return std::nullopt;
                }
            }

            std::wstring braced;
            braced.reserve(38);
            braced.push_back(L'{');
            braced.append(text);
            braced.push_back(L'}');
            GUID parsed{};
            if (FAILED(CLSIDFromString(braced.c_str(), &parsed)) || parsed == GUID{})
            {
                return std::nullopt;
            }
            return winrt::guid{ parsed };
        }

        inline std::wstring ExpandEnvironmentTokens(const std::wstring_view raw)
        {
            if (raw.empty() || raw.find(L'%') == std::wstring_view::npos)
            {
                return std::wstring{ raw };
            }
            const std::wstring input{ raw };
            const auto required = ExpandEnvironmentStringsW(input.c_str(), nullptr, 0);
            if (required == 0 || required > 32767)
            {
                return input;
            }
            std::wstring expanded(required, L'\0');
            const auto written = ExpandEnvironmentStringsW(input.c_str(), expanded.data(), required);
            if (written == 0 || written > required)
            {
                return input;
            }
            expanded.resize(written - 1);
            return expanded;
        }

        inline std::vector<std::wstring> SplitCommandTokens(const std::wstring_view commandLine)
        {
            std::vector<std::wstring> tokens;
            size_t i = 0;
            while (i < commandLine.size())
            {
                while (i < commandLine.size() && (commandLine[i] == L' ' || commandLine[i] == L'\t'))
                {
                    ++i;
                }
                if (i >= commandLine.size())
                {
                    break;
                }
                std::wstring token;
                bool inQuotes = false;
                while (i < commandLine.size())
                {
                    const auto ch = commandLine[i];
                    if (ch == L'"')
                    {
                        inQuotes = !inQuotes;
                        ++i;
                        continue;
                    }
                    if (!inQuotes && (ch == L' ' || ch == L'\t'))
                    {
                        break;
                    }
                    token.push_back(ch);
                    ++i;
                }
                if (!token.empty())
                {
                    tokens.emplace_back(std::move(token));
                }
            }
            return tokens;
        }

        struct ParsedShellCommand
        {
            std::wstring Executable;
            std::wstring ArgumentsText;
            std::vector<std::wstring> ArgumentTokens;
        };

        inline std::optional<ParsedShellCommand> ParseShellCommand(const std::wstring_view trimmedShell)
        {
            if (trimmedShell.empty())
            {
                return std::nullopt;
            }

            ParsedShellCommand parsed{};
            std::wstring_view rest;

            if (trimmedShell.front() == L'"')
            {
                const auto closeQuote = trimmedShell.find(L'"', 1);
                if (closeQuote == std::wstring_view::npos || closeQuote == 1)
                {
                    return std::nullopt;
                }
                parsed.Executable = std::wstring{ trimmedShell.substr(1, closeQuote - 1) };
                rest = TrimWhitespace(trimmedShell.substr(closeQuote + 1));
            }
            else
            {
                const auto lowered = ToLowerAscii(trimmedShell);
                size_t splitAt = std::wstring::npos;
                size_t searchPos = 0;
                for (auto exePos = lowered.find(L".exe", searchPos); exePos != std::wstring::npos; exePos = lowered.find(L".exe", searchPos))
                {
                    const auto endPos = exePos + 4;
                    if (endPos == lowered.size() || lowered[endPos] == L' ' || lowered[endPos] == L'\t')
                    {
                        splitAt = endPos;
                        break;
                    }
                    searchPos = endPos;
                }
                if (splitAt == std::wstring::npos)
                {
                    splitAt = trimmedShell.find_first_of(L" \t");
                }
                if (splitAt == std::wstring::npos)
                {
                    parsed.Executable = std::wstring{ trimmedShell };
                }
                else
                {
                    parsed.Executable = std::wstring{ trimmedShell.substr(0, splitAt) };
                    rest = TrimWhitespace(trimmedShell.substr(splitAt));
                }
            }

            if (parsed.Executable.empty())
            {
                return std::nullopt;
            }
            parsed.ArgumentsText = std::wstring{ rest };
            parsed.ArgumentTokens = SplitCommandTokens(rest);
            return parsed;
        }

        inline std::wstring FormatShellPrefix(const ParsedShellCommand& parsed)
        {
            std::wstring prefix;
            if (parsed.Executable.find_first_of(L" \t") != std::wstring::npos)
            {
                prefix = fmt::format(FMT_COMPILE(L"\"{}\""), parsed.Executable);
            }
            else
            {
                prefix = parsed.Executable;
            }
            if (!parsed.ArgumentsText.empty())
            {
                prefix.push_back(L' ');
                prefix.append(parsed.ArgumentsText);
            }
            return prefix;
        }

        inline std::wstring LowerBaseExeName(const std::wstring_view rawExe)
        {
            const auto expanded = ExpandEnvironmentTokens(rawExe);
            std::wstring_view view{ expanded };
            if (const auto slash = view.find_last_of(L"\\/"); slash != std::wstring_view::npos)
            {
                view = view.substr(slash + 1);
            }
            auto lower = ToLowerAscii(view);
            if (lower.ends_with(L".exe") || lower.ends_with(L".cmd") || lower.ends_with(L".bat"))
            {
                lower.resize(lower.size() - 4);
            }
            return lower;
        }

        inline std::wstring TryReadEnvVar(const wchar_t* name)
        {
            const auto len = GetEnvironmentVariableW(name, nullptr, 0);
            if (len == 0 || len > 32767)
            {
                return {};
            }
            std::wstring val(len, L'\0');
            const auto written = GetEnvironmentVariableW(name, val.data(), len);
            if (written == 0 || written >= len)
            {
                return {};
            }
            val.resize(written);
            return val;
        }
    }

    inline bool IsValidCodexSessionId(const std::wstring_view sessionId) noexcept
    {
        if (sessionId.size() != 36)
        {
            return false;
        }

        for (size_t index = 0; index < sessionId.size(); ++index)
        {
            const auto ch = sessionId[index];
            const auto hyphen = index == 8 || index == 13 || index == 18 || index == 23;
            if (hyphen ? ch != L'-' : !((ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f') || (ch >= L'A' && ch <= L'F')))
            {
                return false;
            }
        }
        return true;
    }

    inline winrt::hstring NormalizeCodexSessionId(const std::wstring_view sessionId)
    {
        if (!IsValidCodexSessionId(sessionId))
        {
            return {};
        }

        std::wstring normalized{ sessionId };
        for (auto& ch : normalized)
        {
            if (ch >= L'A' && ch <= L'F')
            {
                ch += L'a' - L'A';
            }
        }
        return winrt::hstring{ normalized };
    }

    inline bool IsSupportedAutoResumeProvider(const std::wstring_view provider) noexcept
    {
        return provider == ClaudeProvider || provider == CodexProvider || provider == AgyProvider;
    }

    inline bool IsValidSessionId(const std::wstring_view provider, const std::wstring_view sessionId) noexcept
    {
        if (provider == CodexProvider || provider == AgyProvider)
        {
            return IsValidCodexSessionId(sessionId);
        }
        if (provider == ClaudeProvider)
        {
            if (IsValidCodexSessionId(sessionId))
            {
                return true;
            }
            if (sessionId.size() < 8 || sessionId.size() > 128)
            {
                return false;
            }
            const auto first = sessionId.front();
            const auto firstAlnum = (first >= L'0' && first <= L'9') ||
                                    (first >= L'a' && first <= L'z') ||
                                    (first >= L'A' && first <= L'Z');
            if (!firstAlnum)
            {
                return false;
            }
            for (const auto ch : sessionId)
            {
                const auto ok = (ch >= L'0' && ch <= L'9') ||
                                (ch >= L'a' && ch <= L'z') ||
                                (ch >= L'A' && ch <= L'Z') ||
                                ch == L'-' || ch == L'_';
                if (!ok)
                {
                    return false;
                }
            }
            return true;
        }
        return false;
    }

    inline winrt::hstring NormalizeSessionId(const std::wstring_view provider, const std::wstring_view sessionId)
    {
        if (!IsValidSessionId(provider, sessionId))
        {
            return {};
        }
        if (IsValidCodexSessionId(sessionId))
        {
            return NormalizeCodexSessionId(sessionId);
        }
        return winrt::hstring{ sessionId };
    }

    inline bool IsSupported(const uint32_t version,
                            const winrt::guid& workspaceId,
                            const std::wstring_view provider,
                            const std::wstring_view sessionId,
                            const bool requiresConfirmation) noexcept
    {
        return version == CurrentVersion &&
               provider == CodexProvider &&
               requiresConfirmation &&
               workspaceId != winrt::guid{} &&
               IsValidCodexSessionId(sessionId);
    }

    inline bool IsSupported(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept
    {
        return !info.AutoResume &&
               IsSupported(info.Version, info.WorkspaceId, info.Provider, info.SessionId, info.RequiresConfirmation);
    }

    inline bool IsSupportedAutoResume(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept
    {
        return info.Version == CurrentVersion &&
               info.AutoResume &&
               info.WorkspaceId != winrt::guid{} &&
               info.PaneSessionId != winrt::guid{} &&
               IsSupportedAutoResumeProvider(info.Provider) &&
               IsValidSessionId(info.Provider, info.SessionId);
    }

    inline bool IsSafeResolvedCliPath(const std::wstring_view path) noexcept
    {
        return !path.empty() &&
               path.find_first_of(L"\"%\r\n") == std::wstring_view::npos;
    }

    inline bool IsSafeAutoResumeCliPath(const std::wstring_view path) noexcept
    {
        return detail::IsLocalDriveAbsolutePath(path) &&
               path.find_first_of(L"\"'`%$;&|<>(){}\r\n") == std::wstring_view::npos;
    }

    inline winrt::hstring BuildCodexCommandline(const std::wstring_view sessionId,
                                                const std::wstring_view commandProcessorPath,
                                                const std::wstring_view resolvedCliPath)
    {
        if (!IsValidCodexSessionId(sessionId) ||
            !IsSafeResolvedCliPath(commandProcessorPath) ||
            !IsSafeResolvedCliPath(resolvedCliPath))
        {
            return {};
        }

        // The only interpolated value is a strictly validated UUID. Provider,
        // verb and flags are fixed and never loaded from state. The executable
        // is resolved from PATH before launch and quoted as one cmd token.
        return winrt::hstring{ fmt::format(FMT_COMPILE(LR"("{}" /d /v:off /s /c ""{}" resume {}")"), commandProcessorPath, resolvedCliPath, sessionId) };
    }

    inline winrt::hstring BuildCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                           const std::wstring_view commandProcessorPath,
                                           const std::wstring_view resolvedCliPath)
    {
        if (!IsSupported(info))
        {
            return {};
        }

        return BuildCodexCommandline(info.SessionId, commandProcessorPath, resolvedCliPath);
    }

    inline winrt::hstring BuildAutoResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                     const std::wstring_view originalShellCommandline,
                                                     const std::wstring_view resolvedCliPath)
    {
        if (!IsSupportedAutoResume(info) || !IsSafeAutoResumeCliPath(resolvedCliPath))
        {
            return {};
        }

        const auto trimmedShell = detail::TrimWhitespace(originalShellCommandline);
        if (trimmedShell.empty() || trimmedShell.find_first_of(L"\r\n") != std::wstring_view::npos)
        {
            return {};
        }

        const auto parsedShell = detail::ParseShellCommand(trimmedShell);
        if (!parsedShell)
        {
            return {};
        }

        const auto normalizedId = NormalizeSessionId(info.Provider, info.SessionId);
        if (normalizedId.empty())
        {
            return {};
        }

        std::wstring resumeArgs;
        if (info.Provider == ClaudeProvider)
        {
            resumeArgs = fmt::format(FMT_COMPILE(L"--resume {}"), normalizedId);
        }
        else if (info.Provider == CodexProvider)
        {
            resumeArgs = fmt::format(FMT_COMPILE(L"resume {}"), normalizedId);
        }
        else if (info.Provider == AgyProvider)
        {
            resumeArgs = fmt::format(FMT_COMPILE(L"--conversation {}"), normalizedId);
        }
        else
        {
            return {};
        }

        const auto shellPrefix = detail::FormatShellPrefix(*parsedShell);
        const auto shellBase = detail::LowerBaseExeName(parsedShell->Executable);
        if (shellBase == L"pwsh" || shellBase == L"powershell")
        {
            for (const auto& token : parsedShell->ArgumentTokens)
            {
                const auto arg = detail::ToLowerAscii(token);
                if (arg == L"-command" || arg == L"-c" || arg == L"-file" || arg == L"-f" ||
                    arg == L"-encodedcommand" || arg == L"-ec" || arg == L"-e")
                {
                    return {};
                }
            }
            return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} -NoExit -Command "& '{}' {}")"), shellPrefix, resolvedCliPath, resumeArgs) };
        }

        if (shellBase == L"cmd")
        {
            for (const auto& token : parsedShell->ArgumentTokens)
            {
                const auto arg = detail::ToLowerAscii(token);
                if (arg == L"/c" || arg == L"/k")
                {
                    return {};
                }
            }
            return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} /k ""{}" {}")"), shellPrefix, resolvedCliPath, resumeArgs) };
        }

        if (shellBase == L"bash" || shellBase == L"git-bash")
        {
            for (const auto& token : parsedShell->ArgumentTokens)
            {
                const auto arg = detail::ToLowerAscii(token);
                if (arg == L"-c" || arg == L"-lc" || arg == L"-ic")
                {
                    return {};
                }
            }
            std::wstring slashedCli{ resolvedCliPath };
            for (auto& ch : slashedCli)
            {
                if (ch == L'\\')
                {
                    ch = L'/';
                }
            }
            return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} -i -c "'{}' {}; exec bash -i")"), shellPrefix, slashedCli, resumeArgs) };
        }

        return {};
    }

    inline winrt::hstring ResolveSystemCommandProcessorPath() noexcept
    {
        std::array<wchar_t, MAX_PATH> systemDirectory{};
        const auto length = GetSystemDirectoryW(systemDirectory.data(), gsl::narrow_cast<UINT>(systemDirectory.size()));
        if (length == 0 || length >= systemDirectory.size())
        {
            return {};
        }

        const auto path = fmt::format(FMT_COMPILE(L"{}\\cmd.exe"), std::wstring_view{ systemDirectory.data(), length });
        return IsSafeResolvedCliPath(path) ? winrt::hstring{ path } : winrt::hstring{};
    }

    inline winrt::hstring ResolveAgentCliPath(const std::wstring_view provider, const bool requireAutoResumeSafe = true) noexcept
    {
        try
        {
            std::vector<std::wstring_view> candidateNames;
            std::vector<std::filesystem::path> fallbackPaths;

            const auto userProfile = detail::TryReadEnvVar(L"USERPROFILE");
            const auto appData = detail::TryReadEnvVar(L"APPDATA");
            const auto localAppData = detail::TryReadEnvVar(L"LOCALAPPDATA");

            if (provider == ClaudeProvider)
            {
                candidateNames = { L"claude.exe", L"claude.cmd" };
                if (!userProfile.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ userProfile } / L".local" / L"bin" / L"claude.exe");
                }
                if (!appData.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ appData } / L"npm" / L"claude.cmd");
                }
            }
            else if (provider == CodexProvider)
            {
                candidateNames = { L"codex.cmd", L"codex.exe" };
                if (!appData.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ appData } / L"npm" / L"codex.cmd");
                }
                if (!userProfile.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ userProfile } / L".local" / L"bin" / L"codex.exe");
                }
            }
            else if (provider == AgyProvider)
            {
                candidateNames = { L"agy.exe", L"agy.cmd" };
                if (!localAppData.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ localAppData } / L"agy" / L"bin" / L"agy.exe");
                }
                if (!userProfile.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ userProfile } / L".gemini" / L"bin" / L"agy.exe");
                    fallbackPaths.emplace_back(std::filesystem::path{ userProfile } / L".local" / L"bin" / L"agy.exe");
                }
            }
            else
            {
                return {};
            }

            const auto checkCandidate = [provider, requireAutoResumeSafe](const std::filesystem::path& p) -> winrt::hstring {
                const auto normalized = p.lexically_normal().native();
                const bool safe = (!requireAutoResumeSafe && provider == AgyProvider) ?
                    detail::IsLocalDriveAbsolutePath(normalized) && IsSafeResolvedCliPath(normalized) :
                    IsSafeAutoResumeCliPath(normalized);
                if (!safe)
                {
                    return {};
                }
                const auto attributes = GetFileAttributesW(normalized.c_str());
                if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
                {
                    return winrt::hstring{ normalized };
                }
                return {};
            };

            const auto searchPath = detail::TryReadEnvVar(L"PATH");
            size_t offset = 0;
            while (!searchPath.empty() && offset <= searchPath.size())
            {
                const auto separator = searchPath.find(L';', offset);
                auto entry = searchPath.substr(offset, separator == std::wstring::npos ? std::wstring::npos : separator - offset);
                if (entry.size() >= 2 && entry.front() == L'"' && entry.back() == L'"')
                {
                    entry = entry.substr(1, entry.size() - 2);
                }

                const std::filesystem::path directory{ entry };
                if (detail::IsLocalDriveAbsolutePath(entry) && directory.is_absolute())
                {
                    for (const auto name : candidateNames)
                    {
                        if (const auto found = checkCandidate(directory / name); !found.empty())
                        {
                            return found;
                        }
                    }
                }

                if (separator == std::wstring::npos)
                {
                    break;
                }
                offset = separator + 1;
            }

            for (const auto& fallback : fallbackPaths)
            {
                if (const auto found = checkCandidate(fallback); !found.empty())
                {
                    return found;
                }
            }
            return {};
        }
        catch (...)
        {
            return {};
        }
    }

    inline winrt::hstring ResolveCodexCliPath() noexcept
    {
        return ResolveAgentCliPath(CodexProvider);
    }

    inline bool PassesAutoResumePreflight(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                          const std::wstring_view resolvedCliPath) noexcept
    {
        try
        {
            if (!IsSupportedAutoResume(info) || !IsSafeAutoResumeCliPath(resolvedCliPath))
            {
                return false;
            }
            const auto cliAttrs = GetFileAttributesW(std::wstring{ resolvedCliPath }.c_str());
            if (cliAttrs == INVALID_FILE_ATTRIBUTES || (cliAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
            {
                return false;
            }
            if (info.Provider == ClaudeProvider && !info.TranscriptPath.empty())
            {
                std::error_code ec;
                const std::filesystem::path transcript{ std::wstring_view{ info.TranscriptPath } };
                if (!std::filesystem::is_regular_file(transcript, ec))
                {
                    return false;
                }
            }
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    inline winrt::hstring TryBuildAutoResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                        const std::wstring_view originalShellCommandline) noexcept
    {
        try
        {
            if (!IsSupportedAutoResume(info))
            {
                return {};
            }
            const auto cliPath = ResolveAgentCliPath(info.Provider);
            if (!PassesAutoResumePreflight(info, cliPath))
            {
                return {};
            }
            return BuildAutoResumeCommandline(info, originalShellCommandline, cliPath);
        }
        catch (...)
        {
            return {};
        }
    }

    inline std::filesystem::path DefaultAgentSessionsPath() noexcept
    {
        try
        {
            if (const auto overridePath = detail::TryReadEnvVar(L"WINMUX_AGENT_SESSIONS_PATH"); !overridePath.empty())
            {
                return std::filesystem::path{ overridePath };
            }
            if (const auto localAppData = detail::TryReadEnvVar(L"LOCALAPPDATA"); !localAppData.empty())
            {
                return std::filesystem::path{ localAppData } / L"Winmux" / L"agent-sessions.json";
            }
            return {};
        }
        catch (...)
        {
            return {};
        }
    }

    inline std::unordered_map<winrt::guid, TrackedAgentSession> LoadTrackedAgentSessions(const std::filesystem::path& filePath) noexcept
    {
        std::unordered_map<winrt::guid, TrackedAgentSession> result;
        try
        {
            std::error_code ec;
            if (filePath.empty() || !std::filesystem::is_regular_file(filePath, ec))
            {
                return result;
            }

            std::ifstream in(filePath, std::ios::binary);
            if (!in)
            {
                return result;
            }
            std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (content.empty() || content.size() > 2 * 1024 * 1024)
            {
                return result;
            }

            winrt::Windows::Data::Json::JsonObject root{ nullptr };
            if (!winrt::Windows::Data::Json::JsonObject::TryParse(winrt::to_hstring(content), root) || !root)
            {
                return result;
            }
            if (!root.HasKey(L"sessionsByPane") ||
                root.GetNamedValue(L"sessionsByPane").ValueType() != winrt::Windows::Data::Json::JsonValueType::Object)
            {
                return result;
            }

            const auto sessionsByPane = root.GetNamedObject(L"sessionsByPane");
            for (const auto& pair : sessionsByPane)
            {
                const auto paneGuid = detail::TryParsePlainGuid(pair.Key());
                if (!paneGuid || pair.Value().ValueType() != winrt::Windows::Data::Json::JsonValueType::Object)
                {
                    continue;
                }

                const auto obj = pair.Value().GetObject();
                const auto provider = detail::ToLowerAscii(obj.GetNamedString(L"provider", L""));
                const auto rawSessionId = obj.GetNamedString(L"sessionId", L"");
                const auto normalizedSessionId = NormalizeSessionId(provider, rawSessionId);
                if (!IsSupportedAutoResumeProvider(provider) || normalizedSessionId.empty())
                {
                    continue;
                }

                TrackedAgentSession session{};
                session.Provider = provider;
                session.SessionId = std::wstring{ normalizedSessionId };
                session.WorkingDirectory = std::wstring{ obj.GetNamedString(L"cwd", L"") };
                session.TranscriptPath = std::wstring{ obj.GetNamedString(L"transcriptPath", L"") };
                session.Active = obj.GetNamedBoolean(L"active", false);
                session.UpdatedAtMs = static_cast<int64_t>(obj.GetNamedNumber(L"updatedAt", 0.0));
                result.insert_or_assign(*paneGuid, std::move(session));
            }
        }
        catch (...)
        {
            result.clear();
        }
        return result;
    }

    inline std::unordered_map<winrt::guid, TrackedAgentSession> LoadTrackedAgentSessions() noexcept
    {
        return LoadTrackedAgentSessions(DefaultAgentSessionsPath());
    }

    inline std::vector<Microsoft::Terminal::Settings::Model::AgentResumeInfo> CollectAutoResumeEntries(
        const std::vector<LivePaneInfo>& livePanes,
        const std::unordered_map<winrt::guid, TrackedAgentSession>& trackedSessions,
        const std::unordered_map<uint32_t, std::vector<std::wstring>>& runningAgentsByRootPid)
    {
        std::vector<Microsoft::Terminal::Settings::Model::AgentResumeInfo> entries;
        if (livePanes.empty() || trackedSessions.empty() || runningAgentsByRootPid.empty())
        {
            return entries;
        }

        std::unordered_set<winrt::guid> seenPaneSessions;
        for (const auto& pane : livePanes)
        {
            if (pane.WorkspaceId == winrt::guid{} || pane.PaneSessionId == winrt::guid{} || pane.RootProcessId == 0)
            {
                continue;
            }
            if (!seenPaneSessions.insert(pane.PaneSessionId).second)
            {
                continue;
            }

            const auto trackedIt = trackedSessions.find(pane.PaneSessionId);
            if (trackedIt == trackedSessions.end() || !trackedIt->second.Active)
            {
                continue;
            }

            const auto runningIt = runningAgentsByRootPid.find(pane.RootProcessId);
            if (runningIt == runningAgentsByRootPid.end())
            {
                continue;
            }

            const auto& tracked = trackedIt->second;
            const auto providerRunning = std::ranges::any_of(runningIt->second, [&](const std::wstring& agent) {
                return detail::ToLowerAscii(agent) == tracked.Provider;
            });
            if (!providerRunning)
            {
                continue;
            }

            Microsoft::Terminal::Settings::Model::AgentResumeInfo info{};
            info.Version = CurrentVersion;
            info.WorkspaceId = pane.WorkspaceId;
            info.PaneSessionId = pane.PaneSessionId;
            info.Provider = winrt::hstring{ tracked.Provider };
            info.SessionId = NormalizeSessionId(tracked.Provider, tracked.SessionId);
            info.WorkingDirectory = winrt::hstring{ !tracked.WorkingDirectory.empty() ? tracked.WorkingDirectory : pane.WorkingDirectory };
            info.RequiresConfirmation = false;
            info.AutoResume = true;
            info.TranscriptPath = winrt::hstring{ tracked.TranscriptPath };

            if (IsSupportedAutoResume(info))
            {
                entries.emplace_back(std::move(info));
            }
        }
        return entries;
    }
}
