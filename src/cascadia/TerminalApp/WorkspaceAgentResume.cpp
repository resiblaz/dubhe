// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceAgentResume.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <unordered_set>

#include <winrt/Windows.Data.Json.h>

namespace winrt::TerminalApp::implementation::WorkspaceAgentResume
{
    namespace
    {
        std::wstring toLowerAscii(const std::wstring_view text)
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

        std::wstring toUpperAscii(const std::wstring_view text)
        {
            std::wstring upper{ text };
            for (auto& ch : upper)
            {
                if (ch >= L'a' && ch <= L'z')
                {
                    ch = static_cast<wchar_t>(ch - L'a' + L'A');
                }
            }
            return upper;
        }

        std::wstring_view trimWhitespace(std::wstring_view text) noexcept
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

        bool isLocalDriveAbsolutePath(const std::wstring_view path) noexcept
        {
            return path.size() >= 3 &&
                   ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
                   path[1] == L':' &&
                   (path[2] == L'\\' || path[2] == L'/') &&
                   !path.starts_with(L"\\\\") &&
                   !path.starts_with(L"//");
        }

        bool hasUnsafeShellCharsOrControl(const std::wstring_view text) noexcept
        {
            for (const auto ch : text)
            {
                if (ch <= 0x1F || ch == 0x7F)
                {
                    return true;
                }
            }
            return text.find_first_of(L"\"'`%$;&|<>(){}\r\n!") != std::wstring_view::npos;
        }

        bool isProxyEnvKey(const std::wstring_view upperKey) noexcept
        {
            return upperKey == L"HTTP_PROXY" ||
                   upperKey == L"HTTPS_PROXY" ||
                   upperKey == L"ALL_PROXY" ||
                   upperKey == L"NO_PROXY";
        }

        bool isAllowedEnvKeyForProvider(const std::wstring_view provider, const std::wstring_view upperKey) noexcept
        {
            if (isProxyEnvKey(upperKey))
            {
                return true;
            }
            if (provider == ClaudeProvider)
            {
                return upperKey == L"CLAUDE_CONFIG_DIR" ||
                       upperKey == L"ANTHROPIC_BASE_URL" ||
                       upperKey == L"ANTHROPIC_MODEL" ||
                       upperKey == L"ANTHROPIC_SMALL_FAST_MODEL" ||
                       upperKey == L"CLAUDE_CODE_USE_BEDROCK" ||
                       upperKey == L"CLAUDE_CODE_USE_VERTEX";
            }
            if (provider == CodexProvider)
            {
                return upperKey == L"CODEX_HOME";
            }
            if (provider == AgyProvider)
            {
                return upperKey == L"GEMINI_CLI_HOME";
            }
            if (provider == DshProvider)
            {
                return upperKey == L"DSH_HOME" ||
                       upperKey == L"DEEPSEEK_BASE_URL";
            }
            return false;
        }

        std::wstring sanitizeCapturedEnvValue(const std::wstring_view upperKey, const std::wstring_view rawValue)
        {
            const auto value = trimWhitespace(rawValue);
            if (value.empty() || hasUnsafeShellCharsOrControl(value))
            {
                return {};
            }

            if (upperKey == L"HTTP_PROXY" || upperKey == L"HTTPS_PROXY" || upperKey == L"ALL_PROXY" ||
                upperKey == L"ANTHROPIC_BASE_URL" || upperKey == L"DEEPSEEK_BASE_URL")
            {
                if (value.size() > 256 ||
                    value.find_first_of(L" \t@") != std::wstring_view::npos)
                {
                    return {};
                }
                const bool isApiBaseUrl = (upperKey == L"ANTHROPIC_BASE_URL" || upperKey == L"DEEPSEEK_BASE_URL");
                const auto lowered = toLowerAscii(value);
                size_t schemeEnd = std::wstring::npos;
                if (lowered.starts_with(L"http://"))
                {
                    schemeEnd = 7;
                }
                else if (lowered.starts_with(L"https://"))
                {
                    schemeEnd = 8;
                }
                else if (!isApiBaseUrl && lowered.starts_with(L"socks5://"))
                {
                    schemeEnd = 9;
                }
                else if (!isApiBaseUrl && lowered.starts_with(L"socks5h://"))
                {
                    schemeEnd = 10;
                }
                else if (!isApiBaseUrl && lowered.starts_with(L"socks4://"))
                {
                    schemeEnd = 9;
                }
                if (schemeEnd == std::wstring::npos || schemeEnd >= value.size())
                {
                    return {};
                }
                return std::wstring{ value };
            }

            if (upperKey == L"NO_PROXY")
            {
                if (value.size() > 512)
                {
                    return {};
                }
                for (const auto ch : value)
                {
                    const auto ok = (ch >= L'0' && ch <= L'9') ||
                                    (ch >= L'a' && ch <= L'z') ||
                                    (ch >= L'A' && ch <= L'Z') ||
                                    ch == L'.' || ch == L'_' || ch == L':' ||
                                    ch == L',' || ch == L'/' || ch == L'*' || ch == L'-';
                    if (!ok)
                    {
                        return {};
                    }
                }
                return std::wstring{ value };
            }

            if (upperKey == L"CLAUDE_CONFIG_DIR" || upperKey == L"CODEX_HOME" || upperKey == L"GEMINI_CLI_HOME" || upperKey == L"DSH_HOME")
            {
                if (value.size() > 512 || !isLocalDriveAbsolutePath(value))
                {
                    return {};
                }
                return std::wstring{ value };
            }

            if (upperKey == L"ANTHROPIC_MODEL" || upperKey == L"ANTHROPIC_SMALL_FAST_MODEL")
            {
                if (value.size() > 128)
                {
                    return {};
                }
                for (const auto ch : value)
                {
                    const auto ok = (ch >= L'0' && ch <= L'9') ||
                                    (ch >= L'a' && ch <= L'z') ||
                                    (ch >= L'A' && ch <= L'Z') ||
                                    ch == L'.' || ch == L'_' || ch == L':' ||
                                    ch == L'/' || ch == L'-';
                    if (!ok)
                    {
                        return {};
                    }
                }
                return std::wstring{ value };
            }

            if (upperKey == L"CLAUDE_CODE_USE_BEDROCK" || upperKey == L"CLAUDE_CODE_USE_VERTEX")
            {
                const auto lowered = toLowerAscii(value);
                if (lowered == L"0" || lowered == L"1" || lowered == L"true" || lowered == L"false")
                {
                    return lowered;
                }
                return {};
            }

            return {};
        }

        std::optional<winrt::guid> tryParsePlainGuid(std::wstring_view text) noexcept
        {
            text = trimWhitespace(text);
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

        std::wstring expandEnvironmentTokens(const std::wstring_view raw)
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

        std::vector<std::wstring> splitCommandTokens(const std::wstring_view commandLine)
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

        std::optional<ParsedShellCommand> parseShellCommand(const std::wstring_view trimmedShell)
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
                rest = trimWhitespace(trimmedShell.substr(closeQuote + 1));
            }
            else
            {
                const auto lowered = toLowerAscii(trimmedShell);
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
                    rest = trimWhitespace(trimmedShell.substr(splitAt));
                }
            }

            if (parsed.Executable.empty())
            {
                return std::nullopt;
            }
            parsed.ArgumentsText = std::wstring{ rest };
            parsed.ArgumentTokens = splitCommandTokens(rest);
            return parsed;
        }

        std::wstring formatShellPrefix(const ParsedShellCommand& parsed)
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

        std::wstring lowerBaseExeName(const std::wstring_view rawExe)
        {
            const auto expanded = expandEnvironmentTokens(rawExe);
            std::wstring_view view{ expanded };
            if (const auto slash = view.find_last_of(L"\\/"); slash != std::wstring_view::npos)
            {
                view = view.substr(slash + 1);
            }
            auto lower = toLowerAscii(view);
            if (lower.ends_with(L".exe") || lower.ends_with(L".cmd") || lower.ends_with(L".bat"))
            {
                lower.resize(lower.size() - 4);
            }
            return lower;
        }

        std::wstring tryReadEnvVar(const wchar_t* name)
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

    bool IsValidCodexSessionId(const std::wstring_view sessionId) noexcept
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

    winrt::hstring NormalizeCodexSessionId(const std::wstring_view sessionId)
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

    bool IsSupportedAutoResumeProvider(const std::wstring_view provider) noexcept
    {
        return provider == ClaudeProvider || provider == CodexProvider || provider == AgyProvider || provider == DshProvider;
    }

    bool IsValidSessionId(const std::wstring_view provider, const std::wstring_view sessionId) noexcept
    {
        if (provider == CodexProvider || provider == AgyProvider || provider == DshProvider)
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

    winrt::hstring NormalizeSessionId(const std::wstring_view provider, const std::wstring_view sessionId)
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

    bool IsSupported(const uint32_t version,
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

    bool IsSupported(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept
    {
        return !info.AutoResume &&
               IsSupported(info.Version, info.WorkspaceId, info.Provider, info.SessionId, info.RequiresConfirmation);
    }

    bool IsSupportedAutoResume(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept
    {
        return info.Version == CurrentVersion &&
               info.AutoResume &&
               info.WorkspaceId != winrt::guid{} &&
               info.PaneSessionId != winrt::guid{} &&
               IsSupportedAutoResumeProvider(info.Provider) &&
               IsValidSessionId(info.Provider, info.SessionId);
    }

    bool IsSafeResolvedCliPath(const std::wstring_view path) noexcept
    {
        return !path.empty() &&
               path.find_first_of(L"\"%\r\n") == std::wstring_view::npos;
    }

    bool IsSafeAutoResumeCliPath(const std::wstring_view path) noexcept
    {
        return isLocalDriveAbsolutePath(path) &&
               path.find_first_of(L"\"'`%$;&|<>(){}\r\n") == std::wstring_view::npos;
    }

    winrt::hstring BuildCodexCommandline(const std::wstring_view sessionId,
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

    winrt::hstring BuildCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                    const std::wstring_view commandProcessorPath,
                                    const std::wstring_view resolvedCliPath)
    {
        if (!IsSupported(info))
        {
            return {};
        }

        return BuildCodexCommandline(info.SessionId, commandProcessorPath, resolvedCliPath);
    }

    CapturedEnvironment SanitizeCapturedEnvironment(const std::wstring_view provider,
                                                    const CapturedEnvironment& rawEnvironment)
    {
        CapturedEnvironment sanitized;
        const auto normalizedProvider = toLowerAscii(provider);
        if (!IsSupportedAutoResumeProvider(normalizedProvider) || rawEnvironment.empty())
        {
            return sanitized;
        }

        for (const auto& [rawKey, rawValue] : rawEnvironment)
        {
            const auto upperKey = toUpperAscii(trimWhitespace(rawKey));
            if (!isAllowedEnvKeyForProvider(normalizedProvider, upperKey))
            {
                continue;
            }
            if (auto cleanValue = sanitizeCapturedEnvValue(upperKey, rawValue); !cleanValue.empty())
            {
                // Prefer canonical uppercase keys when both cases are present.
                if (rawKey == upperKey || !sanitized.contains(upperKey))
                {
                    sanitized.insert_or_assign(upperKey, std::move(cleanValue));
                }
            }
        }
        return sanitized;
    }

    CapturedEnvironment FindTrackedEnvironment(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                               const std::unordered_map<winrt::guid, TrackedAgentSession>& trackedSessions)
    {
        if (!IsSupportedAutoResume(info))
        {
            return {};
        }
        const auto it = trackedSessions.find(info.PaneSessionId);
        if (it == trackedSessions.end())
        {
            return {};
        }
        const auto& tracked = it->second;
        const auto normalizedInfoId = NormalizeSessionId(info.Provider, info.SessionId);
        if (toLowerAscii(tracked.Provider) != toLowerAscii(info.Provider) ||
            NormalizeSessionId(tracked.Provider, tracked.SessionId) != normalizedInfoId)
        {
            return {};
        }
        return SanitizeCapturedEnvironment(info.Provider, tracked.Environment);
    }

    namespace
    {
        winrt::hstring buildShellWrappedCommandline(const std::wstring_view provider,
                                                    const std::wstring_view normalizedId,
                                                    const std::wstring_view originalShellCommandline,
                                                    const std::wstring_view resolvedCliPath,
                                                    const CapturedEnvironment& capturedEnvironment)
        {
            if (normalizedId.empty() || !IsSafeAutoResumeCliPath(resolvedCliPath))
            {
                return {};
            }

            const auto trimmedShell = trimWhitespace(originalShellCommandline);
            if (trimmedShell.empty() || trimmedShell.find_first_of(L"\r\n") != std::wstring_view::npos)
            {
                return {};
            }

            const auto parsedShell = parseShellCommand(trimmedShell);
            if (!parsedShell)
            {
                return {};
            }

            std::wstring_view commandName;
            std::wstring resumeArgs;
            if (provider == ClaudeProvider)
            {
                commandName = ClaudeProvider;
                resumeArgs = fmt::format(FMT_COMPILE(L"--resume {}"), normalizedId);
            }
            else if (provider == CodexProvider)
            {
                commandName = CodexProvider;
                resumeArgs = fmt::format(FMT_COMPILE(L"resume {}"), normalizedId);
            }
            else if (provider == AgyProvider)
            {
                commandName = AgyProvider;
                resumeArgs = fmt::format(FMT_COMPILE(L"--conversation {}"), normalizedId);
            }
            else if (provider == DshProvider)
            {
                const auto cliBase = lowerBaseExeName(resolvedCliPath);
                if (cliBase == L"dsh")
                {
                    commandName = L"dsh";
                    resumeArgs = fmt::format(FMT_COMPILE(L"tui --resume {}"), normalizedId);
                }
                else if (cliBase == L"dsht")
                {
                    commandName = L"dsht";
                    resumeArgs = fmt::format(FMT_COMPILE(L"--resume {}"), normalizedId);
                }
                else if (cliBase == L"dst")
                {
                    commandName = L"dst";
                    resumeArgs = fmt::format(FMT_COMPILE(L"--resume {}"), normalizedId);
                }
                else
                {
                    commandName = L"dsh-tui";
                    resumeArgs = fmt::format(FMT_COMPILE(L"--resume {}"), normalizedId);
                }
            }
            else
            {
                return {};
            }

            const auto safeEnv = SanitizeCapturedEnvironment(provider, capturedEnvironment);
            const auto shellPrefix = formatShellPrefix(*parsedShell);
            const auto shellBase = lowerBaseExeName(parsedShell->Executable);
            if (shellBase == L"pwsh" || shellBase == L"powershell")
            {
                for (const auto& token : parsedShell->ArgumentTokens)
                {
                    const auto arg = toLowerAscii(token);
                    if (arg == L"-command" || arg == L"-c" || arg == L"-file" || arg == L"-f" ||
                        arg == L"-encodedcommand" || arg == L"-ec" || arg == L"-e")
                    {
                        return {};
                    }
                }
                // Prefer the shell's own command resolution (functions/aliases in $PROFILE,
                // then PATH) so user wrappers (e.g. proxy or launcher functions) run on
                // resume, falling back to the verified absolute CLI path only if needed.
                const auto invokeCmd = fmt::format(
                    FMT_COMPILE(L"if (Get-Command {} -ErrorAction SilentlyContinue) {{ & {} {} }} else {{ & '{}' {} }}"),
                    commandName,
                    commandName,
                    resumeArgs,
                    resolvedCliPath,
                    resumeArgs);
                if (safeEnv.empty())
                {
                    return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} -NoExit -Command "{}")"), shellPrefix, invokeCmd) };
                }

                std::wstring envSetup;
                for (const auto& [key, value] : safeEnv)
                {
                    if (!envSetup.empty())
                    {
                        envSetup.push_back(L';');
                    }
                    if (isProxyEnvKey(key))
                    {
                        envSetup.append(fmt::format(
                            FMT_COMPILE(L"if(-not [Environment]::GetEnvironmentVariable('{}','Process')){{$__d['{}']=[Environment]::GetEnvironmentVariable('{}','Process');[Environment]::SetEnvironmentVariable('{}','{}','Process')}}"),
                            key,
                            key,
                            key,
                            key,
                            value));
                    }
                    else
                    {
                        envSetup.append(fmt::format(
                            FMT_COMPILE(L"$__d['{}']=[Environment]::GetEnvironmentVariable('{}','Process');[Environment]::SetEnvironmentVariable('{}','{}','Process')"),
                            key,
                            key,
                            key,
                            value));
                    }
                }
                return winrt::hstring{ fmt::format(
                    FMT_COMPILE(LR"({} -NoExit -Command "$__d=@{{}};try{{{};{}}}finally{{foreach($__k in @($__d.Keys)){{if($null -eq $__d[$__k]){{Remove-Item ('Env:'+$__k) -ErrorAction SilentlyContinue}}else{{[Environment]::SetEnvironmentVariable($__k,$__d[$__k],'Process')}}}};Remove-Variable __d,__k -ErrorAction SilentlyContinue}}")"),
                    shellPrefix,
                    envSetup,
                    invokeCmd) };
            }

            if (shellBase == L"cmd")
            {
                for (const auto& token : parsedShell->ArgumentTokens)
                {
                    const auto arg = toLowerAscii(token);
                    if (arg == L"/c" || arg == L"/k")
                    {
                        return {};
                    }
                }
                if (safeEnv.empty())
                {
                    return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} /k ""{}" {}")"), shellPrefix, resolvedCliPath, resumeArgs) };
                }

                std::wstring envSetup;
                for (const auto& [key, value] : safeEnv)
                {
                    if (!envSetup.empty())
                    {
                        envSetup.append(L" & ");
                    }
                    if (isProxyEnvKey(key))
                    {
                        envSetup.append(fmt::format(FMT_COMPILE(LR"(if not defined {} set "{}={}")"), key, key, value));
                    }
                    else
                    {
                        envSetup.append(fmt::format(FMT_COMPILE(LR"(set "{}={}")"), key, value));
                    }
                }
                const auto innerCmd = parsedShell->Executable.find_first_of(L"\"&|<>;\r\n") == std::wstring::npos ?
                                          parsedShell->Executable :
                                          std::wstring{ L"cmd.exe" };
                return winrt::hstring{ fmt::format(
                    FMT_COMPILE(LR"({} /k ""{}" /d /v:off /s /c "{} & "{}" {}"")"),
                    shellPrefix,
                    innerCmd,
                    envSetup,
                    resolvedCliPath,
                    resumeArgs) };
            }

            if (shellBase == L"bash" || shellBase == L"git-bash")
            {
                for (const auto& token : parsedShell->ArgumentTokens)
                {
                    const auto arg = toLowerAscii(token);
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
                const auto invokeCmd = fmt::format(
                    FMT_COMPILE(L"if type {} >/dev/null 2>&1; then {} {}; else '{}' {}; fi"),
                    commandName,
                    commandName,
                    resumeArgs,
                    slashedCli,
                    resumeArgs);
                if (safeEnv.empty())
                {
                    return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} -i -c "{}; exec bash -i")"), shellPrefix, invokeCmd) };
                }

                std::wstring envSetup;
                for (const auto& [key, value] : safeEnv)
                {
                    if (!envSetup.empty())
                    {
                        envSetup.append(L"; ");
                    }
                    if (isProxyEnvKey(key))
                    {
                        envSetup.append(fmt::format(FMT_COMPILE(L"[ -z ${{{}:+1}} ] && export {}='{}'"), key, key, value));
                    }
                    else
                    {
                        envSetup.append(fmt::format(FMT_COMPILE(L"export {}='{}'"), key, value));
                    }
                }
                return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} -i -c "({}; {}); exec bash -i")"), shellPrefix, envSetup, invokeCmd) };
            }

            return {};
        }
    }

    winrt::hstring BuildInteractiveCodexResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                          const std::wstring_view defaultShellCommandline,
                                                          const std::wstring_view commandProcessorPath,
                                                          const std::wstring_view resolvedCliPath,
                                                          const CapturedEnvironment& capturedEnvironment)
    {
        if (!IsSupported(info))
        {
            return {};
        }

        const auto normalizedId = NormalizeCodexSessionId(info.SessionId);
        if (normalizedId.empty())
        {
            return {};
        }

        if (!defaultShellCommandline.empty())
        {
            if (auto wrapped = buildShellWrappedCommandline(CodexProvider, normalizedId, defaultShellCommandline, resolvedCliPath, capturedEnvironment);
                !wrapped.empty())
            {
                return wrapped;
            }
        }

        if (!IsSafeResolvedCliPath(commandProcessorPath) || !IsSafeResolvedCliPath(resolvedCliPath))
        {
            return {};
        }

        const auto safeEnv = SanitizeCapturedEnvironment(CodexProvider, capturedEnvironment);
        if (safeEnv.empty())
        {
            return BuildCodexCommandline(normalizedId, commandProcessorPath, resolvedCliPath);
        }

        std::wstring envSetup;
        for (const auto& [key, value] : safeEnv)
        {
            if (!envSetup.empty())
            {
                envSetup.append(L" & ");
            }
            if (isProxyEnvKey(key))
            {
                envSetup.append(fmt::format(FMT_COMPILE(LR"(if not defined {} set "{}={}")"), key, key, value));
            }
            else
            {
                envSetup.append(fmt::format(FMT_COMPILE(LR"(set "{}={}")"), key, value));
            }
        }
        return winrt::hstring{ fmt::format(
            FMT_COMPILE(LR"("{}" /d /v:off /s /c "{} & "{}" resume {}")"),
            commandProcessorPath,
            envSetup,
            resolvedCliPath,
            normalizedId) };
    }

    winrt::hstring BuildAutoResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                              const std::wstring_view originalShellCommandline,
                                              const std::wstring_view resolvedCliPath,
                                              const CapturedEnvironment& capturedEnvironment)
    {
        if (!IsSupportedAutoResume(info))
        {
            return {};
        }

        const auto normalizedId = NormalizeSessionId(info.Provider, info.SessionId);
        return buildShellWrappedCommandline(info.Provider, normalizedId, originalShellCommandline, resolvedCliPath, capturedEnvironment);
    }

    winrt::hstring ResolveSystemCommandProcessorPath() noexcept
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

    winrt::hstring ResolveAgentCliPath(const std::wstring_view provider, const bool requireAutoResumeSafe) noexcept
    {
        try
        {
            std::vector<std::wstring_view> candidateNames;
            std::vector<std::filesystem::path> fallbackPaths;

            const auto userProfile = tryReadEnvVar(L"USERPROFILE");
            const auto appData = tryReadEnvVar(L"APPDATA");
            const auto localAppData = tryReadEnvVar(L"LOCALAPPDATA");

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
            else if (provider == DshProvider)
            {
                candidateNames = { L"dsh-tui.cmd", L"dsh-tui.exe", L"dsht.cmd", L"dst.cmd", L"dsh.cmd" };
                if (!appData.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ appData } / L"npm" / L"dsh-tui.cmd");
                    fallbackPaths.emplace_back(std::filesystem::path{ appData } / L"npm" / L"dsht.cmd");
                    fallbackPaths.emplace_back(std::filesystem::path{ appData } / L"npm" / L"dsh.cmd");
                }
                if (!userProfile.empty())
                {
                    fallbackPaths.emplace_back(std::filesystem::path{ userProfile } / L".local" / L"bin" / L"dsh-tui.exe");
                }
            }
            else
            {
                return {};
            }

            const auto checkCandidate = [provider, requireAutoResumeSafe](const std::filesystem::path& p) -> winrt::hstring {
                const auto normalized = p.lexically_normal().native();
                const bool safe = (!requireAutoResumeSafe && provider == AgyProvider) ?
                                      isLocalDriveAbsolutePath(normalized) && IsSafeResolvedCliPath(normalized) :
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

            const auto searchPath = tryReadEnvVar(L"PATH");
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
                if (isLocalDriveAbsolutePath(entry) && directory.is_absolute())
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

    winrt::hstring ResolveCodexCliPath() noexcept
    {
        return ResolveAgentCliPath(CodexProvider);
    }

    bool PassesAutoResumePreflight(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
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

    winrt::hstring TryBuildAutoResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                 const std::wstring_view originalShellCommandline,
                                                 const CapturedEnvironment& capturedEnvironment) noexcept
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
            return BuildAutoResumeCommandline(info, originalShellCommandline, cliPath, capturedEnvironment);
        }
        catch (...)
        {
            return {};
        }
    }

    std::filesystem::path DefaultAgentSessionsPath() noexcept
    {
        try
        {
            if (const auto overridePath = tryReadEnvVar(L"WINMUX_AGENT_SESSIONS_PATH"); !overridePath.empty())
            {
                return std::filesystem::path{ overridePath };
            }
            if (const auto localAppData = tryReadEnvVar(L"LOCALAPPDATA"); !localAppData.empty())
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

    std::unordered_map<winrt::guid, TrackedAgentSession> LoadTrackedAgentSessions(const std::filesystem::path& filePath) noexcept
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
                const auto paneGuid = tryParsePlainGuid(pair.Key());
                if (!paneGuid || pair.Value().ValueType() != winrt::Windows::Data::Json::JsonValueType::Object)
                {
                    continue;
                }

                const auto obj = pair.Value().GetObject();
                const auto provider = toLowerAscii(obj.GetNamedString(L"provider", L""));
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
                if (obj.HasKey(L"env") &&
                    obj.GetNamedValue(L"env").ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                {
                    CapturedEnvironment rawEnv;
                    const auto envObj = obj.GetNamedObject(L"env");
                    for (const auto& envPair : envObj)
                    {
                        if (envPair.Value().ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                        {
                            rawEnv.insert_or_assign(std::wstring{ envPair.Key() }, std::wstring{ envPair.Value().GetString() });
                        }
                    }
                    session.Environment = SanitizeCapturedEnvironment(provider, rawEnv);
                }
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

    std::unordered_map<winrt::guid, TrackedAgentSession> LoadTrackedAgentSessions() noexcept
    {
        return LoadTrackedAgentSessions(DefaultAgentSessionsPath());
    }

    std::vector<Microsoft::Terminal::Settings::Model::AgentResumeInfo> CollectAutoResumeEntries(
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
                return toLowerAscii(agent) == tracked.Provider;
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

    namespace
    {
        winrt::Windows::Data::Json::JsonObject tryReadJsonObjectFile(const std::filesystem::path& filePath, const size_t maxBytes) noexcept
        {
            using namespace winrt::Windows::Data::Json;
            try
            {
                std::error_code ec;
                if (filePath.empty() || !std::filesystem::is_regular_file(filePath, ec) || ec)
                {
                    return nullptr;
                }
                std::ifstream in(filePath, std::ios::binary | std::ios::ate);
                if (!in)
                {
                    return nullptr;
                }
                const auto size = in.tellg();
                if (size <= 0 || static_cast<size_t>(size) > maxBytes)
                {
                    return nullptr;
                }
                in.seekg(0);
                std::string content(static_cast<size_t>(size), '\0');
                in.read(content.data(), size);
                content.resize(static_cast<size_t>(in.gcount()));
                JsonObject obj{ nullptr };
                if (JsonObject::TryParse(winrt::to_hstring(content), obj) && obj)
                {
                    return obj;
                }
            }
            catch (...)
            {
            }
            return nullptr;
        }

        winrt::Windows::Data::Json::JsonObject tryGetNamedObj(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj || !obj.HasKey(key))
            {
                return nullptr;
            }
            const auto val = obj.GetNamedValue(key);
            return val.ValueType() == JsonValueType::Object ? val.GetObject() : JsonObject{ nullptr };
        }

        std::wstring readNamedStr(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj || !obj.HasKey(key))
            {
                return {};
            }
            const auto val = obj.GetNamedValue(key);
            if (val.ValueType() == JsonValueType::String)
            {
                const auto s = val.GetString();
                return std::wstring{ s.c_str(), s.size() };
            }
            return {};
        }

        double readNamedNum(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key, const double fallback = 0.0)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj || !obj.HasKey(key))
            {
                return fallback;
            }
            const auto val = obj.GetNamedValue(key);
            return val.ValueType() == JsonValueType::Number ? val.GetNumber() : fallback;
        }
    }

    std::filesystem::path DefaultDshTuiDir() noexcept
    {
        try
        {
            if (const auto userProfile = tryReadEnvVar(L"USERPROFILE"); !userProfile.empty())
            {
                return std::filesystem::path{ userProfile } / L".dsh-tui";
            }
        }
        catch (...)
        {
        }
        return {};
    }

    std::filesystem::path DefaultDshHomeDir() noexcept
    {
        try
        {
            if (const auto dshHome = tryReadEnvVar(L"DSH_HOME"); !dshHome.empty() && isLocalDriveAbsolutePath(dshHome))
            {
                return std::filesystem::path{ dshHome };
            }
            if (const auto userProfile = tryReadEnvVar(L"USERPROFILE"); !userProfile.empty())
            {
                return std::filesystem::path{ userProfile } / L".dsh";
            }
        }
        catch (...)
        {
        }
        return {};
    }

    DshMountState LoadDshMountState(const std::filesystem::path& dshTuiDir) noexcept
    {
        using namespace winrt::Windows::Data::Json;
        DshMountState state{};
        try
        {
            if (dshTuiDir.empty())
            {
                return state;
            }

            if (const auto mountsRoot = tryReadJsonObjectFile(dshTuiDir / L"session-mounts.json", 2 * 1024 * 1024))
            {
                if (mountsRoot.HasKey(L"owners") &&
                    mountsRoot.GetNamedValue(L"owners").ValueType() == JsonValueType::Array)
                {
                    for (const auto& ownerVal : mountsRoot.GetNamedArray(L"owners"))
                    {
                        if (ownerVal.ValueType() != JsonValueType::Object)
                        {
                            continue;
                        }
                        const auto ownerObj = ownerVal.GetObject();
                        const auto pidNum = readNamedNum(ownerObj, L"pid", 0.0);
                        if (pidNum <= 0.0)
                        {
                            continue;
                        }
                        DshMountedOwner owner{};
                        owner.Pid = static_cast<uint32_t>(pidNum);
                        owner.StartedAtMs = static_cast<int64_t>(readNamedNum(ownerObj, L"startedAt", 0.0));
                        if (ownerObj.HasKey(L"sessionIds") &&
                            ownerObj.GetNamedValue(L"sessionIds").ValueType() == JsonValueType::Array)
                        {
                            for (const auto& sidVal : ownerObj.GetNamedArray(L"sessionIds"))
                            {
                                if (sidVal.ValueType() != JsonValueType::String)
                                {
                                    continue;
                                }
                                const auto normalized = NormalizeSessionId(DshProvider, sidVal.GetString());
                                if (!normalized.empty())
                                {
                                    owner.SessionIds.emplace_back(std::wstring{ normalized });
                                }
                            }
                        }
                        if (!owner.SessionIds.empty())
                        {
                            state.Owners.emplace_back(std::move(owner));
                        }
                    }
                }
            }

            if (const auto lastRunObj = tryReadJsonObjectFile(dshTuiDir / L"last-run.json", 256 * 1024))
            {
                const auto rawSessionId = readNamedStr(lastRunObj, L"sessionId");
                const auto normalized = NormalizeSessionId(DshProvider, rawSessionId);
                if (!normalized.empty())
                {
                    DshLastRunInfo info{};
                    info.BackendId = toLowerAscii(trimWhitespace(readNamedStr(lastRunObj, L"backendId")));
                    info.SessionId = std::wstring{ normalized };
                    info.WorkingDirectory = readNamedStr(lastRunObj, L"cwd");
                    const auto pidNum = readNamedNum(lastRunObj, L"pid", 0.0);
                    info.Pid = pidNum > 0.0 ? static_cast<uint32_t>(pidNum) : 0u;
                    info.UpdatedAtMs = static_cast<int64_t>(readNamedNum(lastRunObj, L"updatedAt", 0.0));
                    state.LastRun = std::move(info);
                }
            }

            if (const auto lastUsedObj = tryReadJsonObjectFile(dshTuiDir / L"last-used.json", 2 * 1024 * 1024))
            {
                for (const auto& pair : lastUsedObj)
                {
                    if (pair.Value().ValueType() != JsonValueType::Number)
                    {
                        continue;
                    }
                    const auto normalized = NormalizeSessionId(DshProvider, pair.Key());
                    if (!normalized.empty())
                    {
                        state.LastUsedBySessionId[std::wstring{ normalized }] = static_cast<int64_t>(pair.Value().GetNumber());
                    }
                }
            }
        }
        catch (...)
        {
            return {};
        }
        return state;
    }

    DshMountState LoadDshMountState() noexcept
    {
        return LoadDshMountState(DefaultDshTuiDir());
    }

    std::wstring ResolveDshSessionIdForPids(const DshMountState& mountState,
                                            const std::span<const uint32_t> candidatePids)
    {
        if (candidatePids.empty())
        {
            return {};
        }

        const auto containsPid = [&](const uint32_t pid) noexcept {
            return pid != 0 && std::ranges::find(candidatePids, pid) != candidatePids.end();
        };

        // If last-run.json identifies this exact PID as running a non-dsh backend (e.g. claude/codex inside dsh-tui),
        // do not treat it as a native DSH session.
        if (mountState.LastRun.has_value() &&
            containsPid(mountState.LastRun->Pid) &&
            !mountState.LastRun->BackendId.empty() &&
            mountState.LastRun->BackendId != DshProvider)
        {
            return {};
        }

        const DshMountedOwner* matchedOwner = nullptr;
        for (const auto& owner : mountState.Owners)
        {
            if (containsPid(owner.Pid) && !owner.SessionIds.empty())
            {
                if (!matchedOwner || owner.StartedAtMs >= matchedOwner->StartedAtMs)
                {
                    matchedOwner = &owner;
                }
            }
        }

        if (matchedOwner)
        {
            if (matchedOwner->SessionIds.size() == 1)
            {
                return matchedOwner->SessionIds.front();
            }

            if (mountState.LastRun.has_value() &&
                mountState.LastRun->Pid == matchedOwner->Pid &&
                std::ranges::find(matchedOwner->SessionIds, mountState.LastRun->SessionId) != matchedOwner->SessionIds.end())
            {
                return mountState.LastRun->SessionId;
            }

            std::wstring bestId = matchedOwner->SessionIds.back();
            int64_t bestTs = -1;
            for (const auto& sid : matchedOwner->SessionIds)
            {
                if (const auto it = mountState.LastUsedBySessionId.find(sid); it != mountState.LastUsedBySessionId.end())
                {
                    if (it->second >= bestTs)
                    {
                        bestTs = it->second;
                        bestId = sid;
                    }
                }
            }
            return bestId;
        }

        if (mountState.LastRun.has_value() &&
            containsPid(mountState.LastRun->Pid) &&
            (mountState.LastRun->BackendId.empty() || mountState.LastRun->BackendId == DshProvider) &&
            IsValidSessionId(DshProvider, mountState.LastRun->SessionId))
        {
            return mountState.LastRun->SessionId;
        }

        return {};
    }

    DshSessionActivity ReadDshSessionActivity(const std::filesystem::path& dshHomeDir,
                                              const std::wstring_view sessionId) noexcept
    {
        using namespace winrt::Windows::Data::Json;
        DshSessionActivity activity{};
        try
        {
            const auto normalized = NormalizeSessionId(DshProvider, sessionId);
            if (dshHomeDir.empty() || normalized.empty())
            {
                return activity;
            }

            const auto projPath = dshHomeDir / L"storages" / L"session_projcache" / L"sessions" / (std::wstring{ normalized } + L".json");
            const auto root = tryReadJsonObjectFile(projPath, 4 * 1024 * 1024);
            const auto record = tryGetNamedObj(root, L"record");
            if (!record)
            {
                return activity;
            }

            activity.Valid = true;
            activity.SessionId = std::wstring{ normalized };

            if (const auto identity = tryGetNamedObj(record, L"identity"))
            {
                activity.WorkingDirectory = readNamedStr(identity, L"cwd");
            }

            if (const auto rows = tryGetNamedObj(record, L"rows"))
            {
                if (const auto titleRow = tryGetNamedObj(rows, L"title"))
                {
                    activity.Title = std::wstring{ trimWhitespace(readNamedStr(titleRow, L"val")) };
                }

                if (const auto tbRow = tryGetNamedObj(rows, L"turnBoundary"))
                {
                    if (const auto tbVal = tryGetNamedObj(tbRow, L"val"))
                    {
                        if (tbVal.HasKey(L"openTurnStartSeq"))
                        {
                            const auto openVal = tbVal.GetNamedValue(L"openTurnStartSeq");
                            activity.HasOpenTurn = openVal.ValueType() == JsonValueType::Number;
                        }
                        const auto lastTurnNum = readNamedNum(tbVal, L"lastTurn", 0.0);
                        if (lastTurnNum > 0.0)
                        {
                            activity.LastTurn = static_cast<uint64_t>(lastTurnNum);
                        }
                        if (const auto lastBoundary = tryGetNamedObj(tbVal, L"lastStepBoundary"))
                        {
                            const auto seqNum = readNamedNum(lastBoundary, L"seq", 0.0);
                            if (seqNum > 0.0)
                            {
                                activity.LastStepSeq = static_cast<uint64_t>(seqNum);
                            }
                            activity.LastStepEnded = toLowerAscii(readNamedStr(lastBoundary, L"kind")) == L"end";
                        }
                    }
                }

                if (const auto uqRow = tryGetNamedObj(rows, L"userQuestions"))
                {
                    if (const auto uqVal = tryGetNamedObj(uqRow, L"val"))
                    {
                        if (const auto qObj = tryGetNamedObj(uqVal, L"questions"))
                        {
                            if (qObj.HasKey(L"active") &&
                                qObj.GetNamedValue(L"active").ValueType() == JsonValueType::Array)
                            {
                                activity.HasActiveQuestion = qObj.GetNamedArray(L"active").Size() > 0;
                            }
                        }
                    }
                }

                if (const auto apRow = tryGetNamedObj(rows, L"approvalState"))
                {
                    if (const auto apVal = tryGetNamedObj(apRow, L"val"))
                    {
                        if (apVal.HasKey(L"turnOpen") &&
                            apVal.GetNamedValue(L"turnOpen").ValueType() == JsonValueType::Boolean)
                        {
                            activity.ApprovalTurnOpen = apVal.GetNamedBoolean(L"turnOpen");
                        }
                    }
                }
            }
        }
        catch (...)
        {
            return {};
        }
        return activity;
    }

    DshSessionActivity ReadDshSessionActivity(const std::wstring_view sessionId) noexcept
    {
        return ReadDshSessionActivity(DefaultDshHomeDir(), sessionId);
    }

    std::optional<DshDerivedPhase> AdvanceDshPollTracker(DshPollTracker& tracker,
                                                         const DshSessionActivity& current)
    {
        if (!current.Valid || current.SessionId.empty())
        {
            return std::nullopt;
        }

        if (tracker.SessionId != current.SessionId)
        {
            tracker.SessionId = current.SessionId;
            tracker.LastTurn = current.LastTurn;
            tracker.LastStepSeq = current.LastStepSeq;
            tracker.WasActive = false;
            tracker.LastReportedPhase = DshDerivedPhase::None;
        }

        const bool advancedTurn = (current.LastTurn > tracker.LastTurn) ||
                                  (current.LastStepEnded && current.LastStepSeq > tracker.LastStepSeq);

        DshDerivedPhase nextPhase = DshDerivedPhase::Idle;
        if (current.HasActiveQuestion)
        {
            nextPhase = DshDerivedPhase::WaitingApproval;
            tracker.WasActive = true;
        }
        else if (current.HasOpenTurn)
        {
            nextPhase = DshDerivedPhase::Thinking;
            tracker.WasActive = true;
        }
        else if (tracker.WasActive || advancedTurn)
        {
            nextPhase = DshDerivedPhase::Completed;
            tracker.WasActive = false;
        }
        else if (tracker.LastReportedPhase == DshDerivedPhase::Completed)
        {
            nextPhase = DshDerivedPhase::Completed;
        }

        tracker.LastTurn = std::max(tracker.LastTurn, current.LastTurn);
        tracker.LastStepSeq = std::max(tracker.LastStepSeq, current.LastStepSeq);

        const bool shouldReport = (nextPhase != tracker.LastReportedPhase) ||
                                  (nextPhase == DshDerivedPhase::Completed && advancedTurn);
        if (!shouldReport)
        {
            return std::nullopt;
        }

        tracker.LastReportedPhase = nextPhase;
        return nextPhase;
    }

    std::vector<Microsoft::Terminal::Settings::Model::AgentResumeInfo> CollectDshAutoResumeEntries(
        const std::vector<LivePaneInfo>& livePanes,
        const std::unordered_map<uint32_t, std::vector<uint32_t>>& runningAgentPidsByRootPid,
        const DshMountState& mountState,
        const std::filesystem::path& dshHomeDir)
    {
        std::vector<Microsoft::Terminal::Settings::Model::AgentResumeInfo> entries;
        if (livePanes.empty() || runningAgentPidsByRootPid.empty())
        {
            return entries;
        }
        if (mountState.Owners.empty() && !mountState.LastRun.has_value())
        {
            return entries;
        }

        const auto effectiveDshHome = dshHomeDir.empty() ? DefaultDshHomeDir() : dshHomeDir;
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

            const auto pidsIt = runningAgentPidsByRootPid.find(pane.RootProcessId);
            if (pidsIt == runningAgentPidsByRootPid.end() || pidsIt->second.empty())
            {
                continue;
            }

            const auto sessionId = ResolveDshSessionIdForPids(mountState, pidsIt->second);
            if (sessionId.empty())
            {
                continue;
            }

            std::wstring workingDir;
            if (!effectiveDshHome.empty())
            {
                if (const auto activity = ReadDshSessionActivity(effectiveDshHome, sessionId);
                    activity.Valid && !activity.WorkingDirectory.empty())
                {
                    workingDir = activity.WorkingDirectory;
                }
            }
            if (workingDir.empty() &&
                mountState.LastRun.has_value() &&
                mountState.LastRun->SessionId == sessionId &&
                (mountState.LastRun->BackendId.empty() || mountState.LastRun->BackendId == DshProvider) &&
                std::ranges::find(pidsIt->second, mountState.LastRun->Pid) != pidsIt->second.end() &&
                !mountState.LastRun->WorkingDirectory.empty())
            {
                workingDir = mountState.LastRun->WorkingDirectory;
            }
            if (workingDir.empty())
            {
                workingDir = pane.WorkingDirectory;
            }

            Microsoft::Terminal::Settings::Model::AgentResumeInfo info{};
            info.Version = CurrentVersion;
            info.WorkspaceId = pane.WorkspaceId;
            info.PaneSessionId = pane.PaneSessionId;
            info.Provider = winrt::hstring{ DshProvider };
            info.SessionId = winrt::hstring{ sessionId };
            info.WorkingDirectory = winrt::hstring{ workingDir };
            info.RequiresConfirmation = false;
            info.AutoResume = true;

            if (IsSupportedAutoResume(info))
            {
                entries.emplace_back(std::move(info));
            }
        }
        return entries;
    }
}
