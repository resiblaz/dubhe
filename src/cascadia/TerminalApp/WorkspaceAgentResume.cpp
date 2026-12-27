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
                       upperKey == L"DEEPSEEK_BASE_URL" ||
                       upperKey == L"DSH_PERMISSION_MODE" ||
                       upperKey == L"DSH_TUI_CLAUDE_PERMISSION_MODE";
            }
            return false;
        }

        std::wstring canonicalAgyMode(const std::wstring_view rawValue)
        {
            const auto lowered = toLowerAscii(trimWhitespace(rawValue));
            if (lowered == L"accept-edits" || lowered == L"auto" || lowered == L"plan")
            {
                return lowered;
            }
            return {};
        }

        std::wstring canonicalClaudePermissionMode(const std::wstring_view rawValue)
        {
            const auto lowered = toLowerAscii(trimWhitespace(rawValue));
            if (lowered == L"default")
            {
                return L"default";
            }
            if (lowered == L"acceptedits")
            {
                return L"acceptEdits";
            }
            if (lowered == L"auto")
            {
                return L"auto";
            }
            if (lowered == L"bypasspermissions")
            {
                return L"bypassPermissions";
            }
            if (lowered == L"dontask")
            {
                return L"dontAsk";
            }
            if (lowered == L"manual")
            {
                return L"manual";
            }
            if (lowered == L"plan")
            {
                return L"plan";
            }
            return {};
        }

        std::wstring canonicalCodexSandbox(const std::wstring_view rawValue)
        {
            const auto lowered = toLowerAscii(trimWhitespace(rawValue));
            if (lowered == L"read-only" || lowered == L"workspace-write" || lowered == L"danger-full-access")
            {
                return lowered;
            }
            return {};
        }

        std::wstring canonicalCodexApproval(const std::wstring_view rawValue)
        {
            const auto lowered = toLowerAscii(trimWhitespace(rawValue));
            if (lowered == L"on-request" || lowered == L"never" || lowered == L"untrusted" || lowered == L"on-failure")
            {
                return lowered;
            }
            return {};
        }

        std::wstring canonicalDshPermissionMode(const std::wstring_view rawValue)
        {
            const auto lowered = toLowerAscii(trimWhitespace(rawValue));
            if (lowered == L"read-only" || lowered == L"workspace-write" || lowered == L"danger-full-access" || lowered == L"auto")
            {
                return lowered;
            }
            return {};
        }

        std::wstring canonicalDshClaudePermissionMode(const std::wstring_view rawValue)
        {
            const auto lowered = toLowerAscii(trimWhitespace(rawValue));
            if (lowered == L"default")
            {
                return L"default";
            }
            if (lowered == L"acceptedits")
            {
                return L"acceptEdits";
            }
            if (lowered == L"plan")
            {
                return L"plan";
            }
            if (lowered == L"dontask")
            {
                return L"dontAsk";
            }
            if (lowered == L"bypasspermissions")
            {
                return L"bypassPermissions";
            }
            return {};
        }

        std::wstring canonicalDshBackendId(const std::wstring_view rawValue)
        {
            const auto trimmed = trimWhitespace(rawValue);
            if (trimmed.empty() || trimmed.size() > 32)
            {
                return {};
            }
            const auto lowered = toLowerAscii(trimmed);
            const auto first = lowered.front();
            if (!((first >= L'a' && first <= L'z') || (first >= L'0' && first <= L'9')))
            {
                return {};
            }
            for (const auto ch : lowered)
            {
                const auto ok = (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9') || ch == L'-';
                if (!ok)
                {
                    return {};
                }
            }
            return lowered;
        }

        std::wstring canonicalDshProfileName(const std::wstring_view rawValue)
        {
            const auto trimmed = trimWhitespace(rawValue);
            if (trimmed.empty() || trimmed.size() > 64)
            {
                return {};
            }
            const auto lowered = toLowerAscii(trimmed);
            if (lowered == L"dsh-tui" || lowered == L"tui")
            {
                return {};
            }
            const auto first = trimmed.front();
            const auto firstOk = (first >= L'a' && first <= L'z') ||
                                 (first >= L'A' && first <= L'Z') ||
                                 (first >= L'0' && first <= L'9');
            if (!firstOk)
            {
                return {};
            }
            for (const auto ch : trimmed)
            {
                const auto ok = (ch >= L'a' && ch <= L'z') ||
                                (ch >= L'A' && ch <= L'Z') ||
                                (ch >= L'0' && ch <= L'9') ||
                                ch == L'.' || ch == L'_' || ch == L'-';
                if (!ok)
                {
                    return {};
                }
            }
            return std::wstring{ trimmed };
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

            if (upperKey == L"DSH_PERMISSION_MODE")
            {
                return canonicalDshPermissionMode(value);
            }

            if (upperKey == L"DSH_TUI_CLAUDE_PERMISSION_MODE")
            {
                return canonicalDshClaudePermissionMode(value);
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
               info.LaunchFlags.empty() &&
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
        std::wstring lowerBaseProgramName(const std::wstring_view rawPath)
        {
            std::wstring_view view{ trimWhitespace(rawPath) };
            while (!view.empty() && (view.front() == L'"' || view.front() == L'\''))
            {
                view.remove_prefix(1);
            }
            while (!view.empty() && (view.back() == L'"' || view.back() == L'\''))
            {
                view.remove_suffix(1);
            }
            if (const auto slash = view.find_last_of(L"\\/"); slash != std::wstring_view::npos)
            {
                view = view.substr(slash + 1);
            }
            auto lower = toLowerAscii(view);
            for (const std::wstring_view ext : { L".exe", L".cmd", L".bat", L".ps1", L".mjs", L".cjs", L".js", L".py" })
            {
                if (lower.size() > ext.size() && lower.ends_with(ext))
                {
                    lower.resize(lower.size() - ext.size());
                    break;
                }
            }
            return lower;
        }

        bool tokenMatchesProvider(const std::wstring_view normalizedProvider, const std::wstring_view rawToken)
        {
            if (rawToken.empty() || rawToken.front() == L'-' || rawToken.front() == L'/')
            {
                return false;
            }
            const auto base = lowerBaseProgramName(rawToken);
            const auto lowered = toLowerAscii(rawToken);
            if (normalizedProvider == ClaudeProvider)
            {
                return base == L"claude" || base == L"claude-code" ||
                       lowered.find(L"@anthropic-ai\\claude-code") != std::wstring::npos ||
                       lowered.find(L"@anthropic-ai/claude-code") != std::wstring::npos;
            }
            if (normalizedProvider == CodexProvider)
            {
                return base == L"codex" || base == L"codex-cli" ||
                       lowered.find(L"@openai\\codex") != std::wstring::npos ||
                       lowered.find(L"@openai/codex") != std::wstring::npos;
            }
            if (normalizedProvider == AgyProvider)
            {
                return base == L"agy" || base == L"antigravity" || base == L"antigravity-cli" ||
                       lowered.find(L"antigravity-cli") != std::wstring::npos;
            }
            if (normalizedProvider == DshProvider)
            {
                return base == L"dsh" || base == L"dsh-tui" || base == L"dsht" || base == L"dst" ||
                       lowered.find(L"@deepseek-ai\\dsh") != std::wstring::npos ||
                       lowered.find(L"@deepseek-ai/dsh") != std::wstring::npos ||
                       lowered.find(L"@deepseek-harness-tui\\dsh-tui") != std::wstring::npos ||
                       lowered.find(L"@deepseek-harness-tui/dsh-tui") != std::wstring::npos;
            }
            return false;
        }

        std::wstring unwrapCmdSubcommand(const std::wstring_view commandLine)
        {
            std::wstring current{ trimWhitespace(commandLine) };
            for (int depth = 0; depth < 3; ++depth)
            {
                const auto parsed = parseShellCommand(current);
                if (!parsed || lowerBaseExeName(parsed->Executable) != L"cmd")
                {
                    break;
                }

                const std::wstring_view rest{ parsed->ArgumentsText };
                size_t i = 0;
                bool hasSlashS = false;
                bool foundPayload = false;
                std::wstring_view payload;

                while (i < rest.size())
                {
                    while (i < rest.size() && (rest[i] == L' ' || rest[i] == L'\t'))
                    {
                        ++i;
                    }
                    if (i >= rest.size() || rest[i] != L'/')
                    {
                        break;
                    }
                    const auto start = i;
                    while (i < rest.size() && rest[i] != L' ' && rest[i] != L'\t')
                    {
                        ++i;
                    }
                    const auto sw = toLowerAscii(rest.substr(start, i - start));
                    if (sw == L"/s")
                    {
                        hasSlashS = true;
                        continue;
                    }
                    if (sw == L"/c" || sw == L"/k")
                    {
                        payload = trimWhitespace(rest.substr(i));
                        foundPayload = true;
                        break;
                    }
                }

                if (!foundPayload || payload.empty())
                {
                    break;
                }

                if (payload.size() >= 2 && payload.front() == L'"' && payload.back() == L'"')
                {
                    const auto quoteCount = static_cast<size_t>(std::count(payload.begin(), payload.end(), L'"'));
                    if (hasSlashS || payload.starts_with(L"\"\"") || quoteCount == 2)
                    {
                        payload = trimWhitespace(payload.substr(1, payload.size() - 2));
                    }
                }

                current = std::wstring{ payload };
            }
            return current;
        }

        struct RawCommandToken
        {
            std::wstring Text;
            bool IsOperator{ false };
        };

        std::vector<RawCommandToken> tokenizeCommandWithOperators(const std::wstring_view commandLine)
        {
            std::vector<RawCommandToken> tokens;
            size_t i = 0;
            while (i < commandLine.size())
            {
                while (i < commandLine.size() && (commandLine[i] == L' ' || commandLine[i] == L'\t' || commandLine[i] == L'\r' || commandLine[i] == L'\n'))
                {
                    ++i;
                }
                if (i >= commandLine.size())
                {
                    break;
                }
                const auto ch0 = commandLine[i];
                if (ch0 == L'&' || ch0 == L'|' || ch0 == L';')
                {
                    std::wstring op(1, ch0);
                    ++i;
                    if ((ch0 == L'&' || ch0 == L'|') && i < commandLine.size() && commandLine[i] == ch0)
                    {
                        op.push_back(ch0);
                        ++i;
                    }
                    tokens.push_back({ std::move(op), true });
                    continue;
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
                    if (!inQuotes && (ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == L'&' || ch == L'|' || ch == L';'))
                    {
                        break;
                    }
                    token.push_back(ch);
                    ++i;
                }
                if (!token.empty())
                {
                    tokens.push_back({ std::move(token), false });
                }
            }
            return tokens;
        }

        std::vector<std::wstring> extractProviderArgTokens(const std::wstring_view normalizedProvider, const std::wstring_view processCommandLine)
        {
            if (processCommandLine.empty() || processCommandLine.size() > 32768)
            {
                return {};
            }

            const auto unwrapped = unwrapCmdSubcommand(processCommandLine);
            const auto rawTokens = tokenizeCommandWithOperators(unwrapped);
            if (rawTokens.empty())
            {
                return {};
            }

            size_t matchIndex = std::wstring::npos;
            for (size_t i = 0; i < rawTokens.size(); ++i)
            {
                if (!rawTokens[i].IsOperator && tokenMatchesProvider(normalizedProvider, rawTokens[i].Text))
                {
                    matchIndex = i;
                    break;
                }
            }
            if (matchIndex == std::wstring::npos)
            {
                return {};
            }

            std::vector<std::wstring> args;
            for (size_t i = matchIndex + 1; i < rawTokens.size(); ++i)
            {
                if (rawTokens[i].IsOperator)
                {
                    break;
                }
                args.push_back(rawTokens[i].Text);
            }
            return args;
        }

        struct ParsedLaunchFlags
        {
            // AGY
            bool AgySkipPermissions{ false };
            std::wstring AgyMode;
            bool AgySandbox{ false };

            // Claude Code
            bool ClaudeSkipPermissions{ false };
            bool ClaudeAllowSkipPermissions{ false };
            std::wstring ClaudePermissionMode;
            bool ClaudeRestricted{ false };
            bool ClaudeSafeMode{ false };

            // Codex
            bool CodexBypassAll{ false };
            bool CodexBypassHookTrust{ false };
            bool CodexApproveForMe{ false };
            bool CodexFullAuto{ false };
            std::wstring CodexSandbox;
            std::wstring CodexApproval;

            // DeepSeek Harness (dsh / dsh-tui)
            std::wstring DshPermissionMode;
            std::wstring DshProfile;
            std::wstring DshBackend;
        };

        std::optional<bool> parseGoBoolValue(const std::wstring_view rawValue)
        {
            const auto lowered = toLowerAscii(trimWhitespace(rawValue));
            if (lowered == L"1" || lowered == L"t" || lowered == L"true")
            {
                return true;
            }
            if (lowered == L"0" || lowered == L"f" || lowered == L"false")
            {
                return false;
            }
            return std::nullopt;
        }

        ParsedLaunchFlags parseProviderLaunchFlags(const std::wstring_view normalizedProvider,
                                                   const std::span<const std::wstring> argTokens,
                                                   const bool rejectNonInteractive)
        {
            ParsedLaunchFlags parsed{};
            if (argTokens.empty())
            {
                return parsed;
            }

            bool seenFirstPositional = false;

            for (size_t i = 0; i < argTokens.size(); ++i)
            {
                const std::wstring_view token{ argTokens[i] };
                if (token == L"--")
                {
                    break;
                }

                if (!token.starts_with(L"-") || token == L"-")
                {
                    if (!seenFirstPositional)
                    {
                        seenFirstPositional = true;
                        if (rejectNonInteractive)
                        {
                            const auto sub = toLowerAscii(token);
                            if (normalizedProvider == AgyProvider)
                            {
                                if (sub == L"acp" || sub == L"agent" || sub == L"agents" || sub == L"agentview" ||
                                    sub == L"changelog" || sub == L"conversations" || sub == L"help" || sub == L"install" ||
                                    sub == L"login" || sub == L"logout" || sub == L"mcp" || sub == L"mic-serve" ||
                                    sub == L"models" || sub == L"plugin" || sub == L"plugins" || sub == L"remote-control" ||
                                    sub == L"server" || sub == L"update" || sub == L"usage")
                                {
                                    return {};
                                }
                            }
                            else if (normalizedProvider == ClaudeProvider)
                            {
                                if (sub == L"agents" || sub == L"attach" || sub == L"auth" || sub == L"auto-mode" ||
                                    sub == L"doctor" || sub == L"gateway" || sub == L"import" || sub == L"install" ||
                                    sub == L"logs" || sub == L"mcp" || sub == L"plugin" || sub == L"plugins" ||
                                    sub == L"purge" || sub == L"respawn" || sub == L"rm" || sub == L"setup-token" ||
                                    sub == L"stop" || sub == L"kill" || sub == L"ultrareview" || sub == L"update" ||
                                    sub == L"upgrade")
                                {
                                    return {};
                                }
                            }
                            else if (normalizedProvider == CodexProvider)
                            {
                                if (sub == L"exec" || sub == L"e" || sub == L"review" || sub == L"login" ||
                                    sub == L"logout" || sub == L"mcp" || sub == L"plugin" || sub == L"app-server" ||
                                    sub == L"remote-control" || sub == L"app" || sub == L"completion" || sub == L"update" ||
                                    sub == L"doctor" || sub == L"sandbox" || sub == L"debug" || sub == L"queue" ||
                                    sub == L"archive" || sub == L"delete" || sub == L"migrate-rollouts" ||
                                    sub == L"migrate-nfs-db" || sub == L"unarchive" || sub == L"exec-server" ||
                                    sub == L"features" || sub == L"help")
                                {
                                    return {};
                                }
                            }
                            else if (normalizedProvider == DshProvider)
                            {
                                if (sub == L"run" || sub == L"cli" || sub == L"dsh" || sub == L"update" ||
                                    sub == L"migrate" || sub == L"doctor" || sub == L"safe" || sub == L"version" ||
                                    sub == L"help" || sub == L"plugin" || sub == L"web" || sub == L"headless")
                                {
                                    return {};
                                }
                            }
                        }
                    }
                    continue;
                }

                std::wstring_view rawOpt = token;
                std::wstring_view inlineVal;
                bool hasInlineVal = false;
                if (const auto eq = token.find(L'='); eq != std::wstring_view::npos)
                {
                    rawOpt = token.substr(0, eq);
                    inlineVal = token.substr(eq + 1);
                    hasInlineVal = true;
                }

                const auto lowerOpt = toLowerAscii(rawOpt);
                auto readOptionValue = [&]() -> std::optional<std::wstring_view> {
                    if (hasInlineVal)
                    {
                        return inlineVal;
                    }
                    if (i + 1 < argTokens.size())
                    {
                        return std::wstring_view{ argTokens[++i] };
                    }
                    return std::nullopt;
                };

                if (normalizedProvider == AgyProvider)
                {
                    // Go's flag package accepts both single-dash and double-dash long flags.
                    std::wstring_view canonOpt = lowerOpt;
                    if (canonOpt.starts_with(L"--"))
                    {
                        canonOpt.remove_prefix(2);
                    }
                    else if (canonOpt.starts_with(L"-"))
                    {
                        canonOpt.remove_prefix(1);
                    }

                    if (rejectNonInteractive &&
                        (canonOpt == L"p" || canonOpt == L"print" || canonOpt == L"prompt" ||
                         canonOpt == L"hub" || canonOpt == L"h" || canonOpt == L"help" ||
                         canonOpt == L"v" || canonOpt == L"version"))
                    {
                        return {};
                    }

                    if (canonOpt == L"dangerously-skip-permissions")
                    {
                        if (!hasInlineVal)
                        {
                            parsed.AgySkipPermissions = true;
                        }
                        else if (const auto b = parseGoBoolValue(inlineVal); b.has_value())
                        {
                            parsed.AgySkipPermissions = *b;
                        }
                    }
                    else if (canonOpt == L"sandbox")
                    {
                        if (!hasInlineVal)
                        {
                            parsed.AgySandbox = true;
                        }
                        else if (const auto b = parseGoBoolValue(inlineVal); b.has_value())
                        {
                            parsed.AgySandbox = *b;
                        }
                    }
                    else if (canonOpt == L"mode")
                    {
                        if (const auto val = readOptionValue(); val.has_value())
                        {
                            if (auto clean = canonicalAgyMode(*val); !clean.empty())
                            {
                                parsed.AgyMode = std::move(clean);
                            }
                        }
                    }
                    else if (!hasInlineVal &&
                             (canonOpt == L"add-dir" || canonOpt == L"agent" || canonOpt == L"conversation" ||
                              canonOpt == L"r" || canonOpt == L"resume" || canonOpt == L"effort" ||
                              canonOpt == L"hub-port" || canonOpt == L"input-format" || canonOpt == L"json-schema" ||
                              canonOpt == L"log-file" || canonOpt == L"model" || canonOpt == L"output-format" ||
                              canonOpt == L"print-timeout" || canonOpt == L"project" ||
                              canonOpt == L"prompt-interactive" || canonOpt == L"i" || canonOpt == L"settings"))
                    {
                        if (i + 1 < argTokens.size())
                        {
                            ++i;
                        }
                    }
                }
                else if (normalizedProvider == ClaudeProvider)
                {
                    if (rejectNonInteractive &&
                        (lowerOpt == L"-p" || lowerOpt == L"--print" ||
                         lowerOpt == L"-h" || lowerOpt == L"--help" ||
                         lowerOpt == L"-v" || lowerOpt == L"--version"))
                    {
                        return {};
                    }

                    if (lowerOpt == L"--dangerously-skip-permissions" && !hasInlineVal)
                    {
                        parsed.ClaudeSkipPermissions = true;
                    }
                    else if (lowerOpt == L"--allow-dangerously-skip-permissions" && !hasInlineVal)
                    {
                        parsed.ClaudeAllowSkipPermissions = true;
                    }
                    else if (lowerOpt == L"--permission-mode")
                    {
                        if (const auto val = readOptionValue(); val.has_value())
                        {
                            if (auto clean = canonicalClaudePermissionMode(*val); !clean.empty())
                            {
                                parsed.ClaudePermissionMode = std::move(clean);
                            }
                        }
                    }
                    else if (lowerOpt == L"--restricted" && !hasInlineVal)
                    {
                        parsed.ClaudeRestricted = true;
                    }
                    else if (lowerOpt == L"--safe-mode" && !hasInlineVal)
                    {
                        parsed.ClaudeSafeMode = true;
                    }
                    else if (!hasInlineVal)
                    {
                        if (lowerOpt == L"--agent" || lowerOpt == L"--agents" || lowerOpt == L"--append-system-prompt" ||
                            lowerOpt == L"--autocompact" || lowerOpt == L"--debug-file" || lowerOpt == L"--effort" ||
                            lowerOpt == L"--environment" || lowerOpt == L"--fallback-model" ||
                            lowerOpt == L"--input-format" || lowerOpt == L"--json-schema" ||
                            lowerOpt == L"--max-budget-usd" || lowerOpt == L"--model" || lowerOpt == L"-n" ||
                            lowerOpt == L"--name" || lowerOpt == L"--output-format" ||
                            lowerOpt == L"--permission-prompts" || lowerOpt == L"--plugin-dir" ||
                            lowerOpt == L"--plugin-url" || lowerOpt == L"--remote-control-session-name-prefix" ||
                            lowerOpt == L"--session-id" || lowerOpt == L"--setting-sources" ||
                            lowerOpt == L"--settings" || lowerOpt == L"--system-prompt" ||
                            lowerOpt == L"--system-prompt-snapshot" || lowerOpt == L"--tools")
                        {
                            if (i + 1 < argTokens.size())
                            {
                                ++i;
                            }
                        }
                        else if (lowerOpt == L"-r" || lowerOpt == L"--resume" || lowerOpt == L"-w" ||
                                 lowerOpt == L"--worktree" || lowerOpt == L"-d" || lowerOpt == L"--debug" ||
                                 lowerOpt == L"--from-pr" || lowerOpt == L"--remote-control" ||
                                 lowerOpt == L"--teleport" || lowerOpt == L"--cloud" ||
                                 lowerOpt == L"--prompt-suggestions")
                        {
                            if (i + 1 < argTokens.size() && !argTokens[i + 1].starts_with(L"-"))
                            {
                                ++i;
                            }
                        }
                        else if (lowerOpt == L"--add-dir" || lowerOpt == L"--allowedtools" ||
                                 lowerOpt == L"--allowed-tools" || lowerOpt == L"--disallowedtools" ||
                                 lowerOpt == L"--disallowed-tools" || lowerOpt == L"--betas" ||
                                 lowerOpt == L"--file" || lowerOpt == L"--mcp-config")
                        {
                            while (i + 1 < argTokens.size() && !argTokens[i + 1].starts_with(L"-"))
                            {
                                ++i;
                            }
                        }
                    }
                }
                else if (normalizedProvider == CodexProvider)
                {
                    if (rejectNonInteractive &&
                        (lowerOpt == L"-h" || lowerOpt == L"--help" ||
                         rawOpt == L"-V" || lowerOpt == L"--version"))
                    {
                        return {};
                    }

                    if ((lowerOpt == L"--dangerously-bypass-approvals-and-sandbox" || lowerOpt == L"--yolo") && !hasInlineVal)
                    {
                        parsed.CodexBypassAll = true;
                    }
                    else if (lowerOpt == L"--dangerously-bypass-hook-trust" && !hasInlineVal)
                    {
                        parsed.CodexBypassHookTrust = true;
                    }
                    else if (lowerOpt == L"--approve-for-me" && !hasInlineVal)
                    {
                        parsed.CodexApproveForMe = true;
                    }
                    else if (lowerOpt == L"--full-auto" && !hasInlineVal)
                    {
                        parsed.CodexFullAuto = true;
                    }
                    else if (rawOpt == L"-s" || lowerOpt == L"--sandbox")
                    {
                        if (const auto val = readOptionValue(); val.has_value())
                        {
                            if (auto clean = canonicalCodexSandbox(*val); !clean.empty())
                            {
                                parsed.CodexSandbox = std::move(clean);
                            }
                        }
                    }
                    else if (rawOpt == L"-a" || lowerOpt == L"--ask-for-approval")
                    {
                        if (const auto val = readOptionValue(); val.has_value())
                        {
                            if (auto clean = canonicalCodexApproval(*val); !clean.empty())
                            {
                                parsed.CodexApproval = std::move(clean);
                            }
                        }
                    }
                    else if (!hasInlineVal &&
                             (rawOpt == L"-c" || lowerOpt == L"--config" || lowerOpt == L"--enable" ||
                              lowerOpt == L"--disable" || lowerOpt == L"--remote" ||
                              lowerOpt == L"--remote-auth-token-env" || lowerOpt == L"--env" ||
                              rawOpt == L"-i" || lowerOpt == L"--image" || rawOpt == L"-m" ||
                              lowerOpt == L"--model" || lowerOpt == L"--local-provider" ||
                              rawOpt == L"-p" || lowerOpt == L"--profile" || rawOpt == L"-C" ||
                              lowerOpt == L"--cd" || lowerOpt == L"--add-dir"))
                    {
                        if (i + 1 < argTokens.size())
                        {
                            ++i;
                        }
                    }
                }
                else if (normalizedProvider == DshProvider)
                {
                    if (rejectNonInteractive &&
                        (lowerOpt == L"-p" || lowerOpt == L"--print" ||
                         rawOpt == L"-V" || lowerOpt == L"--version" ||
                         lowerOpt == L"-h" || lowerOpt == L"--help" ||
                         lowerOpt == L"--dump-config" || lowerOpt == L"--dump-default-config" ||
                         lowerOpt == L"--dump-config-schema"))
                    {
                        return {};
                    }

                    if (lowerOpt == L"--permission-mode")
                    {
                        if (const auto val = readOptionValue(); val.has_value())
                        {
                            if (auto clean = canonicalDshPermissionMode(*val); !clean.empty())
                            {
                                parsed.DshPermissionMode = std::move(clean);
                            }
                        }
                    }
                    else if (lowerOpt == L"--profile")
                    {
                        if (const auto val = readOptionValue(); val.has_value())
                        {
                            if (auto clean = canonicalDshProfileName(*val); !clean.empty())
                            {
                                parsed.DshProfile = std::move(clean);
                            }
                        }
                    }
                    else if (lowerOpt == L"--backend")
                    {
                        if (const auto val = readOptionValue(); val.has_value())
                        {
                            if (auto clean = canonicalDshBackendId(*val); !clean.empty())
                            {
                                parsed.DshBackend = std::move(clean);
                            }
                        }
                    }
                    else if (!hasInlineVal)
                    {
                        if (lowerOpt == L"--from-default-profile" || lowerOpt == L"--patch" ||
                            lowerOpt == L"--host" || lowerOpt == L"--port")
                        {
                            if (i + 1 < argTokens.size())
                            {
                                ++i;
                            }
                        }
                        else if (lowerOpt == L"--resume")
                        {
                            if (i + 1 < argTokens.size() && !argTokens[i + 1].starts_with(L"-"))
                            {
                                ++i;
                            }
                        }
                    }
                }
            }

            return parsed;
        }

        std::wstring formatCanonicalLaunchFlags(const std::wstring_view normalizedProvider, const ParsedLaunchFlags& parsed)
        {
            std::wstring out;
            auto appendPart = [&](const std::wstring_view part) {
                if (part.empty())
                {
                    return;
                }
                if (!out.empty())
                {
                    out.push_back(L' ');
                }
                out.append(part);
            };

            if (normalizedProvider == AgyProvider)
            {
                if (parsed.AgySkipPermissions)
                {
                    appendPart(L"--dangerously-skip-permissions");
                }
                if (!parsed.AgyMode.empty())
                {
                    appendPart(L"--mode");
                    appendPart(parsed.AgyMode);
                }
                if (parsed.AgySandbox)
                {
                    appendPart(L"--sandbox");
                }
            }
            else if (normalizedProvider == ClaudeProvider)
            {
                if (parsed.ClaudeSkipPermissions)
                {
                    appendPart(L"--dangerously-skip-permissions");
                }
                if (parsed.ClaudeAllowSkipPermissions)
                {
                    appendPart(L"--allow-dangerously-skip-permissions");
                }
                if (!parsed.ClaudePermissionMode.empty())
                {
                    appendPart(L"--permission-mode");
                    appendPart(parsed.ClaudePermissionMode);
                }
                if (parsed.ClaudeRestricted)
                {
                    appendPart(L"--restricted");
                }
                if (parsed.ClaudeSafeMode)
                {
                    appendPart(L"--safe-mode");
                }
            }
            else if (normalizedProvider == CodexProvider)
            {
                if (parsed.CodexBypassAll)
                {
                    appendPart(L"--dangerously-bypass-approvals-and-sandbox");
                }
                if (parsed.CodexBypassHookTrust)
                {
                    appendPart(L"--dangerously-bypass-hook-trust");
                }
                if (parsed.CodexApproveForMe)
                {
                    appendPart(L"--approve-for-me");
                }
                if (parsed.CodexFullAuto)
                {
                    appendPart(L"--full-auto");
                }
                if (!parsed.CodexSandbox.empty())
                {
                    appendPart(L"--sandbox");
                    appendPart(parsed.CodexSandbox);
                }
                if (!parsed.CodexApproval.empty())
                {
                    appendPart(L"--ask-for-approval");
                    appendPart(parsed.CodexApproval);
                }
            }
            else if (normalizedProvider == DshProvider)
            {
                if (!parsed.DshPermissionMode.empty())
                {
                    appendPart(L"--permission-mode");
                    appendPart(parsed.DshPermissionMode);
                }
                if (!parsed.DshProfile.empty())
                {
                    appendPart(L"--profile");
                    appendPart(parsed.DshProfile);
                }
                if (!parsed.DshBackend.empty())
                {
                    appendPart(L"--backend");
                    appendPart(parsed.DshBackend);
                }
            }
            return out;
        }

        winrt::hstring buildShellWrappedCommandline(const std::wstring_view provider,
                                                    const std::wstring_view normalizedId,
                                                    const std::wstring_view rawLaunchFlags,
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

            const auto normalizedProvider = toLowerAscii(provider);
            const auto flagTokens = splitCommandTokens(rawLaunchFlags);
            const auto parsedFlags = parseProviderLaunchFlags(normalizedProvider, flagTokens, false);
            const auto canonicalFlags = formatCanonicalLaunchFlags(normalizedProvider, parsedFlags);

            auto safeEnv = SanitizeCapturedEnvironment(normalizedProvider, capturedEnvironment);

            std::wstring_view commandName;
            std::wstring resumeArgs;
            if (normalizedProvider == ClaudeProvider)
            {
                commandName = ClaudeProvider;
                resumeArgs = canonicalFlags.empty() ?
                                 fmt::format(FMT_COMPILE(L"--resume {}"), normalizedId) :
                                 fmt::format(FMT_COMPILE(L"{} --resume {}"), canonicalFlags, normalizedId);
            }
            else if (normalizedProvider == CodexProvider)
            {
                commandName = CodexProvider;
                resumeArgs = canonicalFlags.empty() ?
                                 fmt::format(FMT_COMPILE(L"resume {}"), normalizedId) :
                                 fmt::format(FMT_COMPILE(L"resume {} {}"), canonicalFlags, normalizedId);
            }
            else if (normalizedProvider == AgyProvider)
            {
                commandName = AgyProvider;
                resumeArgs = canonicalFlags.empty() ?
                                 fmt::format(FMT_COMPILE(L"--conversation {}"), normalizedId) :
                                 fmt::format(FMT_COMPILE(L"{} --conversation {}"), canonicalFlags, normalizedId);
            }
            else if (normalizedProvider == DshProvider)
            {
                // Interactive dsh-tui honors DSH_PERMISSION_MODE via environment (not a
                // TUI CLI flag — passing an unknown `--permission-mode <value>` to the
                // TUI launcher would treat `<value>` as an initial prompt).
                if (!parsedFlags.DshPermissionMode.empty())
                {
                    safeEnv.insert_or_assign(L"DSH_PERMISSION_MODE", parsedFlags.DshPermissionMode);
                }

                const auto cliBase = lowerBaseExeName(resolvedCliPath);
                if (cliBase == L"dsh")
                {
                    commandName = L"dsh";
                    if (!parsedFlags.DshProfile.empty())
                    {
                        resumeArgs = fmt::format(FMT_COMPILE(L"--profile {} --resume {}"), parsedFlags.DshProfile, normalizedId);
                    }
                    else
                    {
                        resumeArgs = fmt::format(FMT_COMPILE(L"tui --resume {}"), normalizedId);
                    }
                }
                else
                {
                    if (cliBase == L"dsht")
                    {
                        commandName = L"dsht";
                    }
                    else if (cliBase == L"dst")
                    {
                        commandName = L"dst";
                    }
                    else
                    {
                        commandName = L"dsh-tui";
                    }

                    std::wstring dshPrefix;
                    if (!parsedFlags.DshProfile.empty())
                    {
                        dshPrefix = fmt::format(FMT_COMPILE(L"--profile {}"), parsedFlags.DshProfile);
                    }
                    if (!parsedFlags.DshBackend.empty())
                    {
                        if (!dshPrefix.empty())
                        {
                            dshPrefix.push_back(L' ');
                        }
                        dshPrefix.append(fmt::format(FMT_COMPILE(L"--backend {}"), parsedFlags.DshBackend));
                    }
                    resumeArgs = dshPrefix.empty() ?
                                     fmt::format(FMT_COMPILE(L"--resume {}"), normalizedId) :
                                     fmt::format(FMT_COMPILE(L"{} --resume {}"), dshPrefix, normalizedId);
                }
            }
            else
            {
                return {};
            }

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

    winrt::hstring ExtractLaunchFlags(const std::wstring_view provider, const std::wstring_view processCommandLine)
    {
        const auto normalizedProvider = toLowerAscii(provider);
        if (!IsSupportedAutoResumeProvider(normalizedProvider) || processCommandLine.empty())
        {
            return {};
        }

        const auto argTokens = extractProviderArgTokens(normalizedProvider, processCommandLine);
        if (argTokens.empty())
        {
            return {};
        }

        const auto parsed = parseProviderLaunchFlags(normalizedProvider, argTokens, true);
        return winrt::hstring{ formatCanonicalLaunchFlags(normalizedProvider, parsed) };
    }

    winrt::hstring ExtractLaunchFlagsForProcessTree(
        const std::wstring_view provider,
        const std::span<const WorkspaceListeningPorts::RunningAgentCommand> runningCommands)
    {
        const auto normalizedProvider = toLowerAscii(provider);
        if (!IsSupportedAutoResumeProvider(normalizedProvider) || runningCommands.empty())
        {
            return {};
        }

        std::vector<const WorkspaceListeningPorts::RunningAgentCommand*> matching;
        matching.reserve(runningCommands.size());
        for (const auto& cmd : runningCommands)
        {
            if (toLowerAscii(cmd.Provider) == normalizedProvider)
            {
                matching.push_back(&cmd);
            }
        }
        if (matching.empty())
        {
            return {};
        }

        std::sort(matching.begin(), matching.end(), [](const auto* left, const auto* right) noexcept {
            if (left->Depth != right->Depth)
            {
                return left->Depth < right->Depth;
            }
            return left->ProcessId < right->ProcessId;
        });

        // Follow only the top-level interactive launch chain (shallowest matching
        // agent process(es) and their direct parent->child wrapper/binary descendants)
        // so an unrelated child invocation spawned from a tool call cannot escalate
        // the interactive session's permission flags.
        const auto minDepth = matching.front()->Depth;
        std::unordered_set<uint32_t> chainPids;
        std::vector<const WorkspaceListeningPorts::RunningAgentCommand*> launchChain;
        launchChain.reserve(matching.size());
        for (const auto* cmd : matching)
        {
            if (cmd->Depth == minDepth || (cmd->ParentProcessId != 0 && chainPids.contains(cmd->ParentProcessId)))
            {
                if (cmd->ProcessId != 0)
                {
                    chainPids.insert(cmd->ProcessId);
                }
                launchChain.push_back(cmd);
            }
        }

        for (const auto* cmd : launchChain)
        {
            if (auto flags = ExtractLaunchFlags(normalizedProvider, cmd->CommandLine); !flags.empty())
            {
                return flags;
            }
        }
        return {};
    }

    winrt::hstring SanitizeLaunchFlags(const std::wstring_view provider, const std::wstring_view rawLaunchFlags)
    {
        const auto normalizedProvider = toLowerAscii(provider);
        if (!IsSupportedAutoResumeProvider(normalizedProvider) || rawLaunchFlags.empty())
        {
            return {};
        }

        const auto tokens = splitCommandTokens(rawLaunchFlags);
        const auto parsed = parseProviderLaunchFlags(normalizedProvider, tokens, false);
        return winrt::hstring{ formatCanonicalLaunchFlags(normalizedProvider, parsed) };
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
            if (auto wrapped = buildShellWrappedCommandline(CodexProvider, normalizedId, {}, defaultShellCommandline, resolvedCliPath, capturedEnvironment);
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
        return buildShellWrappedCommandline(info.Provider, normalizedId, info.LaunchFlags, originalShellCommandline, resolvedCliPath, capturedEnvironment);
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
        const std::unordered_map<uint32_t, std::vector<std::wstring>>& runningAgentsByRootPid,
        const WorkspaceListeningPorts::RunningAgentCommandsByRoot& runningAgentCommandsByRootPid)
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
            if (const auto cmdIt = runningAgentCommandsByRootPid.find(pane.RootProcessId);
                cmdIt != runningAgentCommandsByRootPid.end())
            {
                info.LaunchFlags = ExtractLaunchFlagsForProcessTree(tracked.Provider, cmdIt->second);
            }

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
        const std::filesystem::path& dshHomeDir,
        const WorkspaceListeningPorts::RunningAgentCommandsByRoot& runningAgentCommandsByRootPid)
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
            if (const auto cmdIt = runningAgentCommandsByRootPid.find(pane.RootProcessId);
                cmdIt != runningAgentCommandsByRootPid.end())
            {
                info.LaunchFlags = ExtractLaunchFlagsForProcessTree(DshProvider, cmdIt->second);
            }

            if (IsSupportedAutoResume(info))
            {
                entries.emplace_back(std::move(info));
            }
        }
        return entries;
    }
}
