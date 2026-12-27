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

    bool IsSupportedInteractiveResume(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept
    {
        const auto normalizedProvider = toLowerAscii(info.Provider);
        return info.Version == CurrentVersion &&
               !info.AutoResume &&
               info.RequiresConfirmation &&
               info.WorkspaceId != winrt::guid{} &&
               IsSupportedAutoResumeProvider(normalizedProvider) &&
               IsValidSessionId(normalizedProvider, info.SessionId);
    }

    std::wstring ProviderDisplayName(const std::wstring_view provider)
    {
        const auto lowered = toLowerAscii(provider);
        if (lowered == CodexProvider)
        {
            return L"Codex";
        }
        if (lowered == ClaudeProvider)
        {
            return L"Claude";
        }
        if (lowered == AgyProvider)
        {
            return L"AGY";
        }
        if (lowered == DshProvider)
        {
            return L"DSH";
        }
        return std::wstring{ provider };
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

        winrt::hstring wrapCommandInShell(const std::wstring_view commandName,
                                          const std::wstring_view cliArgs,
                                          const std::wstring_view originalShellCommandline,
                                          const std::wstring_view resolvedCliPath,
                                          const CapturedEnvironment& safeEnv)
        {
            if (commandName.empty() || !IsSafeAutoResumeCliPath(resolvedCliPath))
            {
                return {};
            }
            if (!cliArgs.empty() && hasUnsafeShellCharsOrControl(cliArgs))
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
                const auto invokeCmd = cliArgs.empty() ?
                                           fmt::format(
                                               FMT_COMPILE(L"if (Get-Command {} -ErrorAction SilentlyContinue) {{ & {} }} else {{ & '{}' }}"),
                                               commandName,
                                               commandName,
                                               resolvedCliPath) :
                                           fmt::format(
                                               FMT_COMPILE(L"if (Get-Command {} -ErrorAction SilentlyContinue) {{ & {} {} }} else {{ & '{}' {} }}"),
                                               commandName,
                                               commandName,
                                               cliArgs,
                                               resolvedCliPath,
                                               cliArgs);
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
                const auto cmdInvocation = cliArgs.empty() ?
                                               fmt::format(FMT_COMPILE(LR"("{}")"), resolvedCliPath) :
                                               fmt::format(FMT_COMPILE(LR"("{}" {})"), resolvedCliPath, cliArgs);
                if (safeEnv.empty())
                {
                    return winrt::hstring{ fmt::format(FMT_COMPILE(LR"({} /k "{}")"), shellPrefix, cmdInvocation) };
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
                    FMT_COMPILE(LR"({} /k ""{}" /d /v:off /s /c "{} & {}"")"),
                    shellPrefix,
                    innerCmd,
                    envSetup,
                    cmdInvocation) };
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
                const auto invokeCmd = cliArgs.empty() ?
                                           fmt::format(
                                               FMT_COMPILE(L"if type {} >/dev/null 2>&1; then {}; else '{}'; fi"),
                                               commandName,
                                               commandName,
                                               slashedCli) :
                                           fmt::format(
                                               FMT_COMPILE(L"if type {} >/dev/null 2>&1; then {} {}; else '{}' {}; fi"),
                                               commandName,
                                               commandName,
                                               cliArgs,
                                               slashedCli,
                                               cliArgs);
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

            return wrapCommandInShell(commandName, resumeArgs, originalShellCommandline, resolvedCliPath, safeEnv);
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

    winrt::hstring BuildInteractiveResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                     const std::wstring_view defaultShellCommandline,
                                                     const std::wstring_view commandProcessorPath,
                                                     const std::wstring_view resolvedCliPath,
                                                     const CapturedEnvironment& capturedEnvironment)
    {
        if (!IsSupportedInteractiveResume(info))
        {
            return {};
        }

        const auto normalizedProvider = toLowerAscii(info.Provider);
        if (normalizedProvider == CodexProvider && info.LaunchFlags.empty())
        {
            return BuildInteractiveCodexResumeCommandline(
                info,
                defaultShellCommandline,
                commandProcessorPath,
                resolvedCliPath,
                capturedEnvironment);
        }

        const auto normalizedId = NormalizeSessionId(normalizedProvider, info.SessionId);
        if (normalizedId.empty())
        {
            return {};
        }
        const auto sanitizedFlags = SanitizeLaunchFlags(normalizedProvider, info.LaunchFlags);
        return buildShellWrappedCommandline(
            normalizedProvider,
            normalizedId,
            sanitizedFlags,
            defaultShellCommandline,
            resolvedCliPath,
            capturedEnvironment);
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

    winrt::hstring BuildAgentPresetLaunchCommandline(const std::wstring_view provider,
                                                     const std::wstring_view cliFlags,
                                                     const std::wstring_view dshPermissionMode,
                                                     const std::wstring_view originalShellCommandline,
                                                     const std::wstring_view resolvedCliPath,
                                                     const CapturedEnvironment& capturedEnvironment)
    {
        const auto normalizedProvider = toLowerAscii(provider);
        if (!IsSupportedAutoResumeProvider(normalizedProvider) || !IsSafeAutoResumeCliPath(resolvedCliPath))
        {
            return {};
        }
        const auto trimmedFlags = trimWhitespace(cliFlags);
        if (!trimmedFlags.empty() && hasUnsafeShellCharsOrControl(trimmedFlags))
        {
            return {};
        }

        auto safeEnv = SanitizeCapturedEnvironment(normalizedProvider, capturedEnvironment);
        std::wstring_view commandName;
        std::wstring args{ trimmedFlags };
        if (normalizedProvider == ClaudeProvider)
        {
            commandName = ClaudeProvider;
        }
        else if (normalizedProvider == CodexProvider)
        {
            commandName = CodexProvider;
        }
        else if (normalizedProvider == AgyProvider)
        {
            commandName = AgyProvider;
        }
        else if (normalizedProvider == DshProvider)
        {
            const auto trimmedDshMode = trimWhitespace(dshPermissionMode);
            if (!trimmedDshMode.empty())
            {
                const auto canonicalMode = canonicalDshPermissionMode(trimmedDshMode);
                if (canonicalMode.empty())
                {
                    return {};
                }
                safeEnv.insert_or_assign(L"DSH_PERMISSION_MODE", canonicalMode);
            }
            const auto cliBase = lowerBaseExeName(resolvedCliPath);
            if (cliBase == L"dsh")
            {
                commandName = L"dsh";
                args = args.empty() ? std::wstring{ L"tui" } : fmt::format(FMT_COMPILE(L"tui {}"), args);
            }
            else if (cliBase == L"dsht")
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
        }
        else
        {
            return {};
        }

        return wrapCommandInShell(commandName, args, originalShellCommandline, resolvedCliPath, safeEnv);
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

    namespace
    {
        struct HistorySqliteDb;
        struct HistorySqliteStmt;

        constexpr int HistorySqliteOk = 0;
        constexpr int HistorySqliteRow = 100;
        constexpr int HistorySqliteOpenReadOnly = 0x00000001;
        constexpr int HistorySqliteOpenUri = 0x00000040;
        constexpr int HistorySqliteOpenNoMutex = 0x00008000;

        struct HistorySqliteApi
        {
            using OpenV2Fn = int(WINAPI*)(const char*, HistorySqliteDb**, int, const char*);
            using CloseFn = int(WINAPI*)(HistorySqliteDb*);
            using BusyTimeoutFn = int(WINAPI*)(HistorySqliteDb*, int);
            using PrepareV2Fn = int(WINAPI*)(HistorySqliteDb*, const char*, int, HistorySqliteStmt**, const char**);
            using BindIntFn = int(WINAPI*)(HistorySqliteStmt*, int, int);
            using StepFn = int(WINAPI*)(HistorySqliteStmt*);
            using FinalizeFn = int(WINAPI*)(HistorySqliteStmt*);
            using ColumnTextFn = const unsigned char*(WINAPI*)(HistorySqliteStmt*, int);
            using ColumnBytesFn = int(WINAPI*)(HistorySqliteStmt*, int);

            HMODULE Module{ nullptr };
            OpenV2Fn OpenV2{ nullptr };
            CloseFn Close{ nullptr };
            BusyTimeoutFn BusyTimeout{ nullptr };
            PrepareV2Fn PrepareV2{ nullptr };
            BindIntFn BindInt{ nullptr };
            StepFn Step{ nullptr };
            FinalizeFn Finalize{ nullptr };
            ColumnTextFn ColumnText{ nullptr };
            ColumnBytesFn ColumnBytes{ nullptr };

            bool Available() const noexcept
            {
                return OpenV2 && Close && BusyTimeout && PrepareV2 && BindInt && Step && Finalize && ColumnText && ColumnBytes;
            }
        };

        const HistorySqliteApi& getHistorySqliteApi() noexcept
        {
            static const HistorySqliteApi api = []() {
                HistorySqliteApi loaded{};
                loaded.Module = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (!loaded.Module)
                {
                    return loaded;
                }
                loaded.OpenV2 = reinterpret_cast<HistorySqliteApi::OpenV2Fn>(GetProcAddress(loaded.Module, "sqlite3_open_v2"));
                loaded.Close = reinterpret_cast<HistorySqliteApi::CloseFn>(GetProcAddress(loaded.Module, "sqlite3_close_v2"));
                if (!loaded.Close)
                {
                    loaded.Close = reinterpret_cast<HistorySqliteApi::CloseFn>(GetProcAddress(loaded.Module, "sqlite3_close"));
                }
                loaded.BusyTimeout = reinterpret_cast<HistorySqliteApi::BusyTimeoutFn>(GetProcAddress(loaded.Module, "sqlite3_busy_timeout"));
                loaded.PrepareV2 = reinterpret_cast<HistorySqliteApi::PrepareV2Fn>(GetProcAddress(loaded.Module, "sqlite3_prepare_v2"));
                loaded.BindInt = reinterpret_cast<HistorySqliteApi::BindIntFn>(GetProcAddress(loaded.Module, "sqlite3_bind_int"));
                loaded.Step = reinterpret_cast<HistorySqliteApi::StepFn>(GetProcAddress(loaded.Module, "sqlite3_step"));
                loaded.Finalize = reinterpret_cast<HistorySqliteApi::FinalizeFn>(GetProcAddress(loaded.Module, "sqlite3_finalize"));
                loaded.ColumnText = reinterpret_cast<HistorySqliteApi::ColumnTextFn>(GetProcAddress(loaded.Module, "sqlite3_column_text"));
                loaded.ColumnBytes = reinterpret_cast<HistorySqliteApi::ColumnBytesFn>(GetProcAddress(loaded.Module, "sqlite3_column_bytes"));
                return loaded;
            }();
            return api;
        }

        int64_t getFileWriteTimeMs(const std::filesystem::path& filePath) noexcept
        {
            WIN32_FILE_ATTRIBUTE_DATA data{};
            if (!GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &data))
            {
                return 0;
            }
            ULARGE_INTEGER uli{};
            uli.LowPart = data.ftLastWriteTime.dwLowDateTime;
            uli.HighPart = data.ftLastWriteTime.dwHighDateTime;
            constexpr uint64_t epochDiff100ns = 116444736000000000ULL;
            if (uli.QuadPart <= epochDiff100ns)
            {
                return 0;
            }
            return static_cast<int64_t>((uli.QuadPart - epochDiff100ns) / 10000ULL);
        }

        int64_t parseTimestampToEpochMs(const std::wstring_view raw) noexcept
        {
            const auto trimmed = trimWhitespace(raw);
            if (trimmed.size() < 19)
            {
                return 0;
            }
            auto readDigits = [&](const size_t offset, const size_t count, int& out) noexcept -> bool {
                if (offset + count > trimmed.size())
                {
                    return false;
                }
                int value = 0;
                for (size_t i = 0; i < count; ++i)
                {
                    const auto ch = trimmed[offset + i];
                    if (ch < L'0' || ch > L'9')
                    {
                        return false;
                    }
                    value = value * 10 + (ch - L'0');
                }
                out = value;
                return true;
            };

            int year{}, month{}, day{}, hour{}, minute{}, second{};
            if (!readDigits(0, 4, year) || trimmed[4] != L'-' ||
                !readDigits(5, 2, month) || trimmed[7] != L'-' ||
                !readDigits(8, 2, day) || (trimmed[10] != L'T' && trimmed[10] != L't' && trimmed[10] != L' ') ||
                !readDigits(11, 2, hour) || trimmed[13] != L':' ||
                !readDigits(14, 2, minute) || trimmed[16] != L':' ||
                !readDigits(17, 2, second))
            {
                return 0;
            }

            std::tm tmUtc{};
            tmUtc.tm_year = year - 1900;
            tmUtc.tm_mon = month - 1;
            tmUtc.tm_mday = day;
            tmUtc.tm_hour = hour;
            tmUtc.tm_min = minute;
            tmUtc.tm_sec = second;
            const auto sec = _mkgmtime64(&tmUtc);
            if (sec < 0)
            {
                return 0;
            }

            int64_t ms = static_cast<int64_t>(sec) * 1000LL;
            size_t pos = 19;
            if (pos < trimmed.size() && trimmed[pos] == L'.')
            {
                ++pos;
                int fracMs = 0;
                int scale = 100;
                while (pos < trimmed.size() && trimmed[pos] >= L'0' && trimmed[pos] <= L'9')
                {
                    if (scale > 0)
                    {
                        fracMs += (trimmed[pos] - L'0') * scale;
                        scale /= 10;
                    }
                    ++pos;
                }
                ms += fracMs;
            }
            if (pos < trimmed.size() && (trimmed[pos] == L'+' || trimmed[pos] == L'-'))
            {
                const int sign = trimmed[pos] == L'+' ? 1 : -1;
                int tzH = 0, tzM = 0;
                if (readDigits(pos + 1, 2, tzH))
                {
                    const size_t minOff = (pos + 3 < trimmed.size() && trimmed[pos + 3] == L':') ? pos + 4 : pos + 3;
                    readDigits(minOff, 2, tzM);
                    ms -= static_cast<int64_t>(sign) * (tzH * 3600LL + tzM * 60LL) * 1000LL;
                }
            }
            return ms;
        }

        std::wstring formatEpochMsLocal(const int64_t epochMs)
        {
            if (epochMs <= 0)
            {
                return {};
            }
            const __time64_t sec = static_cast<__time64_t>(epochMs / 1000LL);
            std::tm localTm{};
            if (_localtime64_s(&localTm, &sec) != 0)
            {
                return {};
            }
            return fmt::format(
                L"{:04d}-{:02d}-{:02d} {:02d}:{:02d}",
                localTm.tm_year + 1900,
                localTm.tm_mon + 1,
                localTm.tm_mday,
                localTm.tm_hour,
                localTm.tm_min);
        }

        std::wstring cleanHistoryTitle(const std::wstring_view raw, const size_t maxChars = 110)
        {
            std::wstring cleaned;
            cleaned.reserve(std::min(raw.size(), maxChars + 2));
            bool prevSpace = true;
            for (const auto ch : raw)
            {
                if (ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == L' ')
                {
                    if (!prevSpace)
                    {
                        cleaned.push_back(L' ');
                        prevSpace = true;
                    }
                    continue;
                }
                if (ch < L' ' || ch == 0x7F)
                {
                    continue;
                }
                cleaned.push_back(ch);
                prevSpace = false;
                if (cleaned.size() >= maxChars)
                {
                    // Avoid splitting a UTF-16 surrogate pair.
                    if (cleaned.back() >= 0xD800 && cleaned.back() <= 0xDBFF)
                    {
                        cleaned.pop_back();
                    }
                    cleaned.push_back(L'\u2026');
                    break;
                }
            }
            while (!cleaned.empty() && cleaned.back() == L' ')
            {
                cleaned.pop_back();
            }
            return cleaned;
        }

        std::wstring utf8ToWide(const std::string_view utf8)
        {
            if (utf8.empty())
            {
                return {};
            }
            const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), gsl::narrow_cast<int>(utf8.size()), nullptr, 0);
            if (needed <= 0)
            {
                return {};
            }
            std::wstring wide(static_cast<size_t>(needed), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), gsl::narrow_cast<int>(utf8.size()), wide.data(), needed);
            return wide;
        }

        std::string wideToUtf8(const std::wstring_view wide)
        {
            if (wide.empty())
            {
                return {};
            }
            const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), gsl::narrow_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
            if (needed <= 0)
            {
                return {};
            }
            std::string utf8(static_cast<size_t>(needed), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), gsl::narrow_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr);
            return utf8;
        }

        std::string makeSqliteFileUri(const std::filesystem::path& path)
        {
            const auto utf8 = wideToUtf8(path.wstring());
            std::string uri{ "file:" };
            uri.reserve(utf8.size() + 16);
            for (const unsigned char c : utf8)
            {
                if (c == '\\')
                {
                    uri.push_back('/');
                }
                else if (c == '?' || c == '#' || c == '%')
                {
                    static constexpr char hex[] = "0123456789ABCDEF";
                    uri.push_back('%');
                    uri.push_back(hex[(c >> 4) & 0xF]);
                    uri.push_back(hex[c & 0xF]);
                }
                else
                {
                    uri.push_back(static_cast<char>(c));
                }
            }
            return uri;
        }

        std::wstring decodeFileUriToWindowsPath(const std::wstring_view rawUri)
        {
            const auto utf8 = wideToUtf8(trimWhitespace(rawUri));
            std::string_view sv{ utf8 };
            constexpr std::string_view filePrefix{ "file://" };
            if (sv.size() > filePrefix.size() &&
                _strnicmp(sv.data(), filePrefix.data(), filePrefix.size()) == 0)
            {
                sv.remove_prefix(filePrefix.size());
            }
            std::string decoded;
            decoded.reserve(sv.size());
            auto hexVal = [](const char c) noexcept -> int {
                if (c >= '0' && c <= '9')
                {
                    return c - '0';
                }
                if (c >= 'a' && c <= 'f')
                {
                    return 10 + (c - 'a');
                }
                if (c >= 'A' && c <= 'F')
                {
                    return 10 + (c - 'A');
                }
                return -1;
            };
            for (size_t i = 0; i < sv.size(); ++i)
            {
                if (sv[i] == '%' && i + 2 < sv.size())
                {
                    const int hi = hexVal(sv[i + 1]);
                    const int lo = hexVal(sv[i + 2]);
                    if (hi >= 0 && lo >= 0)
                    {
                        decoded.push_back(static_cast<char>((hi << 4) | lo));
                        i += 2;
                        continue;
                    }
                }
                decoded.push_back(sv[i]);
            }

            std::wstring path = utf8ToWide(decoded);
            if (path.size() >= 3 && path[0] == L'/' &&
                ((path[1] >= L'A' && path[1] <= L'Z') || (path[1] >= L'a' && path[1] <= L'z')) &&
                path[2] == L':')
            {
                path.erase(0, 1);
            }
            std::replace(path.begin(), path.end(), L'/', L'\\');
            while (path.size() > 3 && path.back() == L'\\')
            {
                path.pop_back();
            }
            return isLocalDriveAbsolutePath(path) ? path : std::wstring{};
        }

        std::wstring extractFirstWorkspaceUriPath(const std::wstring_view workspaceUrisJson)
        {
            using namespace winrt::Windows::Data::Json;
            if (workspaceUrisJson.empty())
            {
                return {};
            }
            JsonArray arr{ nullptr };
            if (JsonArray::TryParse(winrt::hstring{ workspaceUrisJson }, arr) && arr)
            {
                for (uint32_t i = 0; i < arr.Size(); ++i)
                {
                    const auto val = arr.GetAt(i);
                    if (val.ValueType() == JsonValueType::String)
                    {
                        if (auto resolved = decodeFileUriToWindowsPath(val.GetString()); !resolved.empty())
                        {
                            return resolved;
                        }
                    }
                }
            }
            return {};
        }

        std::string readFileTailBounded(const std::filesystem::path& filePath, const size_t maxBytes)
        {
            std::ifstream file{ filePath, std::ios::binary | std::ios::ate };
            if (!file)
            {
                return {};
            }
            const std::streamoff end = file.tellg();
            if (end <= 0)
            {
                return {};
            }
            const auto size = std::min<std::streamoff>(end, static_cast<std::streamoff>(maxBytes));
            file.seekg(end - size);
            std::string data(static_cast<size_t>(size), '\0');
            file.read(data.data(), size);
            data.resize(static_cast<size_t>(file.gcount()));
            return data;
        }

        std::string readFileHeadBounded(const std::filesystem::path& filePath, const size_t maxBytes)
        {
            std::ifstream file{ filePath, std::ios::binary };
            if (!file)
            {
                return {};
            }
            std::string data(maxBytes, '\0');
            file.read(data.data(), static_cast<std::streamsize>(maxBytes));
            data.resize(static_cast<size_t>(file.gcount()));
            return data;
        }

        void loadCodexHistoryRecords(const std::filesystem::path& codexHome,
                                     const size_t maxPerProvider,
                                     std::vector<AgentHistoryRecord>& out)
        {
            using namespace winrt::Windows::Data::Json;
            if (codexHome.empty() || maxPerProvider == 0)
            {
                return;
            }
            const auto data = readFileTailBounded(codexHome / L"session_index.jsonl", 128 * 1024);
            if (data.empty())
            {
                return;
            }

            std::string_view remaining{ data };
            std::unordered_set<std::wstring> seen;
            size_t added = 0;
            while (!remaining.empty() && added < maxPerProvider)
            {
                const auto newline = remaining.rfind('\n');
                const auto line = remaining.substr(newline == std::string_view::npos ? 0 : newline + 1);
                remaining = remaining.substr(0, newline == std::string_view::npos ? 0 : newline);
                if (line.empty() || line.size() > 8192)
                {
                    continue;
                }
                JsonObject obj{ nullptr };
                if (!JsonObject::TryParse(winrt::hstring{ utf8ToWide(line) }, obj) || !obj)
                {
                    continue;
                }
                const auto rawId = readNamedStr(obj, L"id");
                const auto normalizedId = NormalizeSessionId(CodexProvider, rawId);
                if (normalizedId.empty() || !seen.insert(std::wstring{ normalizedId }).second)
                {
                    continue;
                }
                const auto title = cleanHistoryTitle(readNamedStr(obj, L"thread_name"));
                if (title.empty())
                {
                    continue;
                }
                const auto updatedRaw = readNamedStr(obj, L"updated_at");
                const auto updatedMs = parseTimestampToEpochMs(updatedRaw);
                const auto updatedText = updatedMs > 0 ? formatEpochMsLocal(updatedMs) : std::wstring{ updatedRaw };

                out.push_back(AgentHistoryRecord{
                    .Provider = std::wstring{ CodexProvider },
                    .SessionId = std::wstring{ normalizedId },
                    .Title = title,
                    .WorkingDirectory = {},
                    .UpdatedAtText = updatedText,
                    .UpdatedAtMs = updatedMs,
                });
                ++added;
            }
        }

        std::wstring parsePbtxtTitle(const std::string_view content)
        {
            size_t pos = content.find("title:");
            if (pos == std::string_view::npos)
            {
                return {};
            }
            pos = content.find('"', pos + 6);
            if (pos == std::string_view::npos)
            {
                return {};
            }
            ++pos;
            std::string decoded;
            while (pos < content.size())
            {
                const char c = content[pos++];
                if (c == '"')
                {
                    break;
                }
                if (c == '\\' && pos < content.size())
                {
                    const char esc = content[pos++];
                    if (esc >= '0' && esc <= '7' && pos + 1 < content.size() &&
                        content[pos] >= '0' && content[pos] <= '7' &&
                        content[pos + 1] >= '0' && content[pos + 1] <= '7')
                    {
                        const int val = ((esc - '0') << 6) | ((content[pos] - '0') << 3) | (content[pos + 1] - '0');
                        pos += 2;
                        decoded.push_back(static_cast<char>(val & 0xFF));
                    }
                    else if (esc == 'n' || esc == 'r' || esc == 't')
                    {
                        decoded.push_back(' ');
                    }
                    else
                    {
                        decoded.push_back(esc);
                    }
                }
                else
                {
                    decoded.push_back(c);
                }
            }
            return cleanHistoryTitle(utf8ToWide(decoded));
        }

        void loadAgyHistoryRecords(const std::vector<std::filesystem::path>& agyRoots,
                                   const size_t maxPerProvider,
                                   std::vector<AgentHistoryRecord>& out)
        {
            if (agyRoots.empty() || maxPerProvider == 0)
            {
                return;
            }
            std::unordered_set<std::wstring> seen;
            size_t added = 0;

            const auto& sqlite = getHistorySqliteApi();
            for (const auto& root : agyRoots)
            {
                if (added >= maxPerProvider)
                {
                    break;
                }
                const auto dbPath = root / L"conversation_summaries.db";
                std::error_code ec;
                if (sqlite.Available() && std::filesystem::is_regular_file(dbPath, ec) && !ec)
                {
                    HistorySqliteDb* db = nullptr;
                    const auto uri = makeSqliteFileUri(dbPath);
                    const int openRc = sqlite.OpenV2(
                        uri.c_str(),
                        &db,
                        HistorySqliteOpenReadOnly | HistorySqliteOpenUri | HistorySqliteOpenNoMutex,
                        nullptr);
                    if (openRc == HistorySqliteOk && db)
                    {
                        auto closeDb = wil::scope_exit([&]() noexcept { sqlite.Close(db); });
                        sqlite.BusyTimeout(db, 150);
                        constexpr const char* sql =
                            "SELECT conversation_id, title, preview, last_modified_time, workspace_uris "
                            "FROM conversation_summaries "
                            "WHERE non_top_level = 0 "
                            "ORDER BY last_modified_time DESC LIMIT ?1";
                        HistorySqliteStmt* stmt = nullptr;
                        if (sqlite.PrepareV2(db, sql, -1, &stmt, nullptr) == HistorySqliteOk && stmt)
                        {
                            auto finalizeStmt = wil::scope_exit([&]() noexcept { sqlite.Finalize(stmt); });
                            sqlite.BindInt(stmt, 1, gsl::narrow_cast<int>(maxPerProvider * 2));
                            auto readCol = [&](const int col) -> std::wstring {
                                const auto* ptr = sqlite.ColumnText(stmt, col);
                                const int bytes = sqlite.ColumnBytes(stmt, col);
                                if (!ptr || bytes <= 0)
                                {
                                    return {};
                                }
                                return utf8ToWide({ reinterpret_cast<const char*>(ptr), static_cast<size_t>(bytes) });
                            };
                            while (added < maxPerProvider && sqlite.Step(stmt) == HistorySqliteRow)
                            {
                                const auto normalizedId = NormalizeSessionId(AgyProvider, readCol(0));
                                if (normalizedId.empty() || !seen.insert(std::wstring{ normalizedId }).second)
                                {
                                    continue;
                                }
                                auto title = cleanHistoryTitle(readCol(1));
                                if (title.empty())
                                {
                                    title = cleanHistoryTitle(readCol(2));
                                }
                                if (title.empty())
                                {
                                    continue;
                                }
                                const auto updatedRaw = readCol(3);
                                const auto updatedMs = parseTimestampToEpochMs(updatedRaw);
                                const auto updatedText = updatedMs > 0 ? formatEpochMsLocal(updatedMs) : updatedRaw;
                                const auto cwd = extractFirstWorkspaceUriPath(readCol(4));
                                out.push_back(AgentHistoryRecord{
                                    .Provider = std::wstring{ AgyProvider },
                                    .SessionId = std::wstring{ normalizedId },
                                    .Title = std::move(title),
                                    .WorkingDirectory = cwd,
                                    .UpdatedAtText = updatedText,
                                    .UpdatedAtMs = updatedMs,
                                });
                                ++added;
                            }
                        }
                    }
                    else if (db)
                    {
                        sqlite.Close(db);
                    }
                }

                // Fallback: annotations/*.pbtxt when conversation_summaries.db is absent
                const auto annDir = root / L"annotations";
                if (added < maxPerProvider && std::filesystem::is_directory(annDir, ec) && !ec)
                {
                    struct FileEntry
                    {
                        std::filesystem::path Path;
                        int64_t MtimeMs{ 0 };
                    };
                    std::vector<FileEntry> files;
                    for (const auto& entry : std::filesystem::directory_iterator(annDir, std::filesystem::directory_options::skip_permission_denied, ec))
                    {
                        if (ec)
                        {
                            break;
                        }
                        std::error_code eec;
                        if (!entry.is_regular_file(eec) || eec ||
                            toLowerAscii(entry.path().extension().wstring()) != L".pbtxt")
                        {
                            continue;
                        }
                        files.push_back({ entry.path(), getFileWriteTimeMs(entry.path()) });
                    }
                    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.MtimeMs > b.MtimeMs; });
                    for (const auto& f : files)
                    {
                        if (added >= maxPerProvider)
                        {
                            break;
                        }
                        const auto normalizedId = NormalizeSessionId(AgyProvider, f.Path.stem().wstring());
                        if (normalizedId.empty() || !seen.insert(std::wstring{ normalizedId }).second)
                        {
                            continue;
                        }
                        const auto raw = readFileHeadBounded(f.Path, 4096);
                        const auto title = parsePbtxtTitle(raw);
                        if (title.empty())
                        {
                            continue;
                        }
                        out.push_back(AgentHistoryRecord{
                            .Provider = std::wstring{ AgyProvider },
                            .SessionId = std::wstring{ normalizedId },
                            .Title = title,
                            .WorkingDirectory = {},
                            .UpdatedAtText = formatEpochMsLocal(f.MtimeMs),
                            .UpdatedAtMs = f.MtimeMs,
                        });
                        ++added;
                    }
                }
            }
        }

        bool isClaudeBoilerplatePrompt(const std::wstring_view text) noexcept
        {
            const auto t = trimWhitespace(text);
            return t.empty() ||
                   t.starts_with(L"<command-name>") ||
                   t.starts_with(L"<local-command") ||
                   t.starts_with(L"<system-reminder>") ||
                   t.starts_with(L"[Request interrupted");
        }

        std::wstring extractClaudeUserText(const winrt::Windows::Data::Json::JsonObject& obj)
        {
            using namespace winrt::Windows::Data::Json;
            const auto message = tryGetNamedObj(obj, L"message");
            if (!message || !message.HasKey(L"content"))
            {
                return {};
            }
            const auto contentVal = message.GetNamedValue(L"content");
            if (contentVal.ValueType() == JsonValueType::String)
            {
                const auto s = contentVal.GetString();
                if (!isClaudeBoilerplatePrompt(s))
                {
                    return cleanHistoryTitle(s);
                }
                return {};
            }
            if (contentVal.ValueType() == JsonValueType::Array)
            {
                const auto arr = contentVal.GetArray();
                for (uint32_t i = 0; i < arr.Size(); ++i)
                {
                    const auto elem = arr.GetAt(i);
                    if (elem.ValueType() == JsonValueType::Object)
                    {
                        const auto block = elem.GetObject();
                        if (readNamedStr(block, L"type") == L"text")
                        {
                            const auto text = readNamedStr(block, L"text");
                            if (!isClaudeBoilerplatePrompt(text))
                            {
                                return cleanHistoryTitle(text);
                            }
                        }
                    }
                }
            }
            return {};
        }

        void loadClaudeHistoryRecords(const std::filesystem::path& claudeDir,
                                      const size_t maxPerProvider,
                                      std::vector<AgentHistoryRecord>& out)
        {
            using namespace winrt::Windows::Data::Json;
            if (claudeDir.empty() || maxPerProvider == 0)
            {
                return;
            }
            std::unordered_set<std::wstring> seen;
            size_t added = 0;

            const auto projectsDir = claudeDir / L"projects";
            std::error_code ec;
            if (std::filesystem::is_directory(projectsDir, ec) && !ec)
            {
                struct FileEntry
                {
                    std::filesystem::path Path;
                    int64_t MtimeMs{ 0 };
                };
                std::vector<FileEntry> files;
                for (const auto& projEntry : std::filesystem::directory_iterator(projectsDir, std::filesystem::directory_options::skip_permission_denied, ec))
                {
                    if (ec)
                    {
                        break;
                    }
                    std::error_code pec;
                    if (!projEntry.is_directory(pec) || pec)
                    {
                        continue;
                    }
                    for (const auto& fileEntry : std::filesystem::directory_iterator(projEntry.path(), std::filesystem::directory_options::skip_permission_denied, pec))
                    {
                        if (pec)
                        {
                            break;
                        }
                        std::error_code fec;
                        if (!fileEntry.is_regular_file(fec) || fec ||
                            toLowerAscii(fileEntry.path().extension().wstring()) != L".jsonl")
                        {
                            continue;
                        }
                        const auto stem = fileEntry.path().stem().wstring();
                        if (!IsValidSessionId(ClaudeProvider, stem))
                        {
                            continue;
                        }
                        files.push_back({ fileEntry.path(), getFileWriteTimeMs(fileEntry.path()) });
                    }
                }
                std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.MtimeMs > b.MtimeMs; });

                const size_t inspectLimit = std::min(files.size(), maxPerProvider * 2);
                for (size_t i = 0; i < inspectLimit && added < maxPerProvider; ++i)
                {
                    const auto& f = files[i];
                    const auto normalizedId = NormalizeSessionId(ClaudeProvider, f.Path.stem().wstring());
                    if (normalizedId.empty() || seen.contains(std::wstring{ normalizedId }))
                    {
                        continue;
                    }

                    std::wstring customTitle;
                    std::wstring summaryTitle;
                    std::wstring firstPrompt;
                    std::wstring cwd;

                    auto scanChunk = [&](const std::string_view chunk) {
                        size_t pos = 0;
                        while (pos < chunk.size())
                        {
                            const auto nl = chunk.find('\n', pos);
                            const auto line = chunk.substr(pos, nl == std::string_view::npos ? chunk.size() - pos : nl - pos);
                            pos = nl == std::string_view::npos ? chunk.size() : nl + 1;
                            if (line.empty() || line.size() > 65536 || line.front() != '{')
                            {
                                continue;
                            }
                            JsonObject obj{ nullptr };
                            if (!JsonObject::TryParse(winrt::hstring{ utf8ToWide(line) }, obj) || !obj)
                            {
                                continue;
                            }
                            if (cwd.empty())
                            {
                                const auto rawCwd = readNamedStr(obj, L"cwd");
                                if (isLocalDriveAbsolutePath(rawCwd))
                                {
                                    cwd = rawCwd;
                                }
                            }
                            const auto type = readNamedStr(obj, L"type");
                            if (const auto ct = cleanHistoryTitle(readNamedStr(obj, L"customTitle")); !ct.empty())
                            {
                                customTitle = ct;
                            }
                            if (type == L"summary")
                            {
                                if (const auto st = cleanHistoryTitle(readNamedStr(obj, L"summary")); !st.empty())
                                {
                                    summaryTitle = st;
                                }
                            }
                            else if (firstPrompt.empty() && type == L"user")
                            {
                                firstPrompt = extractClaudeUserText(obj);
                            }
                        }
                    };

                    const auto head = readFileHeadBounded(f.Path, 32 * 1024);
                    scanChunk(head);
                    if (customTitle.empty() && summaryTitle.empty())
                    {
                        const auto tail = readFileTailBounded(f.Path, 16 * 1024);
                        if (tail.size() > 0 && tail != head)
                        {
                            scanChunk(tail);
                        }
                    }

                    auto title = !customTitle.empty() ? customTitle : (!summaryTitle.empty() ? summaryTitle : firstPrompt);
                    if (title.empty())
                    {
                        continue;
                    }
                    seen.insert(std::wstring{ normalizedId });
                    out.push_back(AgentHistoryRecord{
                        .Provider = std::wstring{ ClaudeProvider },
                        .SessionId = std::wstring{ normalizedId },
                        .Title = std::move(title),
                        .WorkingDirectory = cwd,
                        .UpdatedAtText = formatEpochMsLocal(f.MtimeMs),
                        .UpdatedAtMs = f.MtimeMs,
                    });
                    ++added;
                }
            }

            // Secondary source: ~/.claude/history.jsonl (if entries include sessionId)
            if (added < maxPerProvider)
            {
                const auto tail = readFileTailBounded(claudeDir / L"history.jsonl", 128 * 1024);
                std::string_view remaining{ tail };
                while (!remaining.empty() && added < maxPerProvider)
                {
                    const auto newline = remaining.rfind('\n');
                    const auto line = remaining.substr(newline == std::string_view::npos ? 0 : newline + 1);
                    remaining = remaining.substr(0, newline == std::string_view::npos ? 0 : newline);
                    if (line.empty() || line.size() > 8192 || line.front() != '{')
                    {
                        continue;
                    }
                    JsonObject obj{ nullptr };
                    if (!JsonObject::TryParse(winrt::hstring{ utf8ToWide(line) }, obj) || !obj)
                    {
                        continue;
                    }
                    const auto normalizedId = NormalizeSessionId(ClaudeProvider, readNamedStr(obj, L"sessionId"));
                    if (normalizedId.empty() || !seen.insert(std::wstring{ normalizedId }).second)
                    {
                        continue;
                    }
                    const auto display = cleanHistoryTitle(readNamedStr(obj, L"display"));
                    if (display.empty() || isClaudeBoilerplatePrompt(display))
                    {
                        continue;
                    }
                    const auto rawProject = readNamedStr(obj, L"project");
                    const auto cwd = isLocalDriveAbsolutePath(rawProject) ? rawProject : std::wstring{};
                    const auto tsMs = static_cast<int64_t>(readNamedNum(obj, L"timestamp", 0.0));
                    out.push_back(AgentHistoryRecord{
                        .Provider = std::wstring{ ClaudeProvider },
                        .SessionId = std::wstring{ normalizedId },
                        .Title = display,
                        .WorkingDirectory = cwd,
                        .UpdatedAtText = formatEpochMsLocal(tsMs),
                        .UpdatedAtMs = tsMs,
                    });
                    ++added;
                }
            }
        }

        void loadDshHistoryRecords(const std::filesystem::path& dshHome,
                                   const size_t maxPerProvider,
                                   std::vector<AgentHistoryRecord>& out)
        {
            if (dshHome.empty() || maxPerProvider == 0)
            {
                return;
            }
            const auto sessionsDir = dshHome / L"storages" / L"session_projcache" / L"sessions";
            std::error_code ec;
            if (!std::filesystem::is_directory(sessionsDir, ec) || ec)
            {
                return;
            }
            struct FileEntry
            {
                std::filesystem::path Path;
                int64_t MtimeMs{ 0 };
            };
            std::vector<FileEntry> files;
            for (const auto& entry : std::filesystem::directory_iterator(sessionsDir, std::filesystem::directory_options::skip_permission_denied, ec))
            {
                if (ec)
                {
                    break;
                }
                std::error_code eec;
                if (!entry.is_regular_file(eec) || eec ||
                    toLowerAscii(entry.path().extension().wstring()) != L".json")
                {
                    continue;
                }
                const auto stem = entry.path().stem().wstring();
                if (!IsValidSessionId(DshProvider, stem))
                {
                    continue;
                }
                files.push_back({ entry.path(), getFileWriteTimeMs(entry.path()) });
            }
            std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.MtimeMs > b.MtimeMs; });

            std::unordered_set<std::wstring> seen;
            size_t added = 0;
            for (const auto& f : files)
            {
                if (added >= maxPerProvider)
                {
                    break;
                }
                const auto stem = f.Path.stem().wstring();
                const auto activity = ReadDshSessionActivity(dshHome, stem);
                if (!activity.Valid || activity.SessionId.empty() || !seen.insert(activity.SessionId).second)
                {
                    continue;
                }
                const auto title = cleanHistoryTitle(activity.Title);
                if (title.empty())
                {
                    continue;
                }
                out.push_back(AgentHistoryRecord{
                    .Provider = std::wstring{ DshProvider },
                    .SessionId = activity.SessionId,
                    .Title = title,
                    .WorkingDirectory = isLocalDriveAbsolutePath(activity.WorkingDirectory) ? activity.WorkingDirectory : std::wstring{},
                    .UpdatedAtText = formatEpochMsLocal(f.MtimeMs),
                    .UpdatedAtMs = f.MtimeMs,
                });
                ++added;
            }
        }
    }

    std::vector<AgentHistoryRecord> LoadAgentHistory(const AgentHistoryRoots& roots,
                                                     const size_t maxPerProvider,
                                                     const size_t maxTotal) noexcept
    try
    {
        std::vector<AgentHistoryRecord> records;
        records.reserve(maxPerProvider * 4);
        loadCodexHistoryRecords(roots.CodexHome, maxPerProvider, records);
        loadClaudeHistoryRecords(roots.ClaudeConfigDir, maxPerProvider, records);
        loadAgyHistoryRecords(roots.AgyRoots, maxPerProvider, records);
        loadDshHistoryRecords(roots.DshHome, maxPerProvider, records);

        std::stable_sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
            return a.UpdatedAtMs > b.UpdatedAtMs;
        });
        if (records.size() > maxTotal)
        {
            records.resize(maxTotal);
        }
        return records;
    }
    catch (...)
    {
        LOG_CAUGHT_EXCEPTION();
        return {};
    }

    std::vector<AgentHistoryRecord> LoadAgentHistory(const size_t maxPerProvider,
                                                     const size_t maxTotal) noexcept
    try
    {
        AgentHistoryRoots roots{};
        const auto userProfile = tryReadEnvVar(L"USERPROFILE");
        const std::filesystem::path homeDir{ userProfile };

        if (const auto codexEnv = tryReadEnvVar(L"CODEX_HOME"); !codexEnv.empty() && isLocalDriveAbsolutePath(codexEnv))
        {
            roots.CodexHome = codexEnv;
        }
        else if (!homeDir.empty())
        {
            roots.CodexHome = homeDir / L".codex";
        }

        if (const auto claudeEnv = tryReadEnvVar(L"CLAUDE_CONFIG_DIR"); !claudeEnv.empty() && isLocalDriveAbsolutePath(claudeEnv))
        {
            roots.ClaudeConfigDir = claudeEnv;
        }
        else if (!homeDir.empty())
        {
            roots.ClaudeConfigDir = homeDir / L".claude";
        }

        std::unordered_set<std::wstring> seenAgy;
        auto pushAgyRoot = [&](const std::filesystem::path& candidate) {
            if (candidate.empty())
            {
                return;
            }
            std::error_code ec;
            if (!std::filesystem::is_directory(candidate, ec) || ec)
            {
                return;
            }
            const auto key = toLowerAscii(candidate.wstring());
            if (seenAgy.insert(key).second)
            {
                roots.AgyRoots.push_back(candidate);
            }
        };
        if (const auto geminiEnv = tryReadEnvVar(L"GEMINI_CLI_HOME"); !geminiEnv.empty() && isLocalDriveAbsolutePath(geminiEnv))
        {
            pushAgyRoot(std::filesystem::path{ geminiEnv });
            pushAgyRoot(std::filesystem::path{ geminiEnv } / L".gemini" / L"antigravity-cli");
        }
        if (!homeDir.empty())
        {
            const auto geminiDir = homeDir / L".gemini";
            for (const auto* sub : { L"antigravity-cli", L"antigravity", L"antigravity-ide", L"antigravity-insiders", L"antigravity-acp" })
            {
                pushAgyRoot(geminiDir / sub);
            }
        }

        roots.DshHome = DefaultDshHomeDir();
        return LoadAgentHistory(roots, maxPerProvider, maxTotal);
    }
    catch (...)
    {
        LOG_CAUGHT_EXCEPTION();
        return {};
    }
}
