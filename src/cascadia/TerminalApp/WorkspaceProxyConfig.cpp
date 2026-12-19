// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceProxyConfig.h"
#include "WorkspaceAgentResume.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <mutex>
#include <unordered_set>

#pragma comment(lib, "ws2_32.lib")

namespace winrt::TerminalApp::implementation::WorkspaceProxyConfig
{
    namespace
    {
        constexpr size_t MaximumProxyUrlLength{ 256 };
        constexpr size_t MaximumNoProxyLength{ 512 };
        constexpr size_t MaximumNoProxyTokenLength{ 128 };
        constexpr std::array<std::wstring_view, 3> MandatoryLoopbackEntries{
            L"localhost",
            L"127.0.0.1",
            L"::1",
        };
        constexpr std::array<std::wstring_view, 4> SupportedAgentProviders{
            WorkspaceAgentResume::AgyProvider,
            WorkspaceAgentResume::CodexProvider,
            WorkspaceAgentResume::ClaudeProvider,
            WorkspaceAgentResume::DshProvider,
        };

        std::mutex g_activeSettingsMutex;
        ProxySettingsSnapshot g_activeSettings;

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

        bool equalsIgnoreCaseAscii(const std::wstring_view left, const std::wstring_view right) noexcept
        {
            if (left.size() != right.size())
            {
                return false;
            }
            for (size_t i = 0; i < left.size(); ++i)
            {
                auto a = left[i];
                auto b = right[i];
                if (a >= L'A' && a <= L'Z')
                {
                    a = static_cast<wchar_t>(a - L'A' + L'a');
                }
                if (b >= L'A' && b <= L'Z')
                {
                    b = static_cast<wchar_t>(b - L'A' + L'a');
                }
                if (a != b)
                {
                    return false;
                }
            }
            return true;
        }

        bool isProxyEnvKey(const std::wstring_view key) noexcept
        {
            return equalsIgnoreCaseAscii(key, L"HTTP_PROXY") ||
                   equalsIgnoreCaseAscii(key, L"HTTPS_PROXY") ||
                   equalsIgnoreCaseAscii(key, L"ALL_PROXY") ||
                   equalsIgnoreCaseAscii(key, L"NO_PROXY");
        }

        bool hasDisallowedProxyChars(const std::wstring_view text) noexcept
        {
            for (const auto ch : text)
            {
                if (ch <= 0x1F || ch == 0x7F)
                {
                    return true;
                }
            }
            return text.find_first_of(L" \t\r\n@\"'`%$;&|<>(){}!\\?#") != std::wstring_view::npos;
        }

        bool tryParsePort(const std::wstring_view portText, uint16_t& portOut) noexcept
        {
            if (portText.empty() || portText.size() > 5)
            {
                return false;
            }
            uint32_t value = 0;
            for (const auto ch : portText)
            {
                if (ch < L'0' || ch > L'9')
                {
                    return false;
                }
                value = value * 10 + static_cast<uint32_t>(ch - L'0');
            }
            if (value == 0 || value > 65535)
            {
                return false;
            }
            portOut = static_cast<uint16_t>(value);
            return true;
        }

        bool parseValidatedUrlParts(const std::wstring_view sanitizedUrl,
                                    std::wstring& schemeOut,
                                    std::wstring& hostOut,
                                    uint16_t& portOut)
        {
            const auto schemePos = sanitizedUrl.find(L"://");
            if (schemePos == std::wstring_view::npos)
            {
                return false;
            }

            const auto scheme = toLowerAscii(sanitizedUrl.substr(0, schemePos));
            uint16_t defaultPort = 0;
            if (scheme == L"http")
            {
                defaultPort = 80;
            }
            else if (scheme == L"https")
            {
                defaultPort = 443;
            }
            else if (scheme == L"socks5" || scheme == L"socks5h" || scheme == L"socks4")
            {
                defaultPort = 1080;
            }
            else
            {
                return false;
            }

            auto authority = sanitizedUrl.substr(schemePos + 3);
            if (!authority.empty() && authority.back() == L'/')
            {
                authority.remove_suffix(1);
            }
            if (authority.empty() || authority.find(L'/') != std::wstring_view::npos)
            {
                return false;
            }

            std::wstring_view hostView;
            std::wstring_view portView;
            if (authority.front() == L'[')
            {
                const auto closeBracket = authority.find(L']');
                if (closeBracket == std::wstring_view::npos || closeBracket <= 1)
                {
                    return false;
                }
                hostView = authority.substr(1, closeBracket - 1);
                for (const auto ch : hostView)
                {
                    const auto ok = (ch >= L'0' && ch <= L'9') ||
                                    (ch >= L'a' && ch <= L'f') ||
                                    (ch >= L'A' && ch <= L'F') ||
                                    ch == L':' || ch == L'.';
                    if (!ok)
                    {
                        return false;
                    }
                }
                const auto tail = authority.substr(closeBracket + 1);
                if (!tail.empty())
                {
                    if (tail.front() != L':')
                    {
                        return false;
                    }
                    portView = tail.substr(1);
                    if (portView.empty())
                    {
                        return false;
                    }
                }
            }
            else
            {
                if (authority.find_first_of(L"[]") != std::wstring_view::npos)
                {
                    return false;
                }
                const auto colon = authority.find(L':');
                if (colon != std::wstring_view::npos)
                {
                    if (authority.find(L':', colon + 1) != std::wstring_view::npos)
                    {
                        return false;
                    }
                    hostView = authority.substr(0, colon);
                    portView = authority.substr(colon + 1);
                    if (portView.empty())
                    {
                        return false;
                    }
                }
                else
                {
                    hostView = authority;
                }

                if (hostView.empty() ||
                    hostView.front() == L'.' || hostView.back() == L'.' ||
                    hostView.front() == L'-' || hostView.back() == L'-' ||
                    hostView.find(L"..") != std::wstring_view::npos)
                {
                    return false;
                }
                for (const auto ch : hostView)
                {
                    const auto ok = (ch >= L'0' && ch <= L'9') ||
                                    (ch >= L'a' && ch <= L'z') ||
                                    (ch >= L'A' && ch <= L'Z') ||
                                    ch == L'.' || ch == L'-';
                    if (!ok)
                    {
                        return false;
                    }
                }
            }

            uint16_t parsedPort = defaultPort;
            if (!portView.empty() && !tryParsePort(portView, parsedPort))
            {
                return false;
            }

            schemeOut = scheme;
            hostOut = std::wstring{ hostView };
            portOut = parsedPort;
            return true;
        }

        bool isValidNoProxyToken(const std::wstring_view token) noexcept
        {
            if (token.empty() || token.size() > MaximumNoProxyTokenLength)
            {
                return false;
            }
            for (const auto ch : token)
            {
                const auto ok = (ch >= L'0' && ch <= L'9') ||
                                (ch >= L'a' && ch <= L'z') ||
                                (ch >= L'A' && ch <= L'Z') ||
                                ch == L'.' || ch == L'_' || ch == L':' ||
                                ch == L'/' || ch == L'*' || ch == L'-';
                if (!ok)
                {
                    return false;
                }
            }
            return true;
        }

        std::wstring readRegistryStringValue(const HKEY rootKey, const wchar_t* subKey, const wchar_t* valueName)
        {
            DWORD byteLength = 0;
            const auto probeStatus = RegGetValueW(
                rootKey,
                subKey,
                valueName,
                RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                nullptr,
                nullptr,
                &byteLength);
            if (probeStatus != ERROR_SUCCESS || byteLength < sizeof(wchar_t))
            {
                return {};
            }

            std::wstring buffer(byteLength / sizeof(wchar_t), L'\0');
            const auto readStatus = RegGetValueW(
                rootKey,
                subKey,
                valueName,
                RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                nullptr,
                buffer.data(),
                &byteLength);
            if (readStatus != ERROR_SUCCESS)
            {
                return {};
            }

            const auto charCount = byteLength / sizeof(wchar_t);
            if (charCount < buffer.size())
            {
                buffer.resize(charCount);
            }
            while (!buffer.empty() && buffer.back() == L'\0')
            {
                buffer.pop_back();
            }
            return buffer;
        }

        bool tryConnectSocket(const int family, const sockaddr* address, const int addressLength, const std::chrono::milliseconds timeout) noexcept
        {
            const auto sock = socket(family, SOCK_STREAM, IPPROTO_TCP);
            if (sock == INVALID_SOCKET)
            {
                return false;
            }

            const auto closeSock = wil::scope_exit([sock]() noexcept {
                closesocket(sock);
            });

            u_long nonBlocking = 1;
            if (ioctlsocket(sock, FIONBIO, &nonBlocking) != 0)
            {
                return false;
            }

            const auto connectRc = connect(sock, address, addressLength);
            if (connectRc == 0)
            {
                return true;
            }

            const auto lastError = WSAGetLastError();
            if (lastError != WSAEWOULDBLOCK && lastError != WSAEINPROGRESS)
            {
                return false;
            }

            fd_set writeSet{};
            fd_set exceptSet{};
            FD_ZERO(&writeSet);
            FD_ZERO(&exceptSet);
            FD_SET(sock, &writeSet);
            FD_SET(sock, &exceptSet);

            const auto clampedMs = std::max<long long>(1, timeout.count());
            timeval tv{};
            tv.tv_sec = static_cast<long>(clampedMs / 1000);
            tv.tv_usec = static_cast<long>((clampedMs % 1000) * 1000);

            const auto ready = select(0, nullptr, &writeSet, &exceptSet, &tv);
            if (ready <= 0 || !FD_ISSET(sock, &writeSet))
            {
                return false;
            }

            int soError = 0;
            int soErrorLen = sizeof(soError);
            if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &soErrorLen) != 0)
            {
                return false;
            }
            return soError == 0;
        }

        bool tryConnectLoopbackIPv4(const uint16_t port, const std::chrono::milliseconds timeout) noexcept
        {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port);
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            return tryConnectSocket(AF_INET, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), timeout);
        }

        bool tryConnectLoopbackIPv6(const uint16_t port, const std::chrono::milliseconds timeout) noexcept
        {
            sockaddr_in6 addr{};
            addr.sin6_family = AF_INET6;
            addr.sin6_port = htons(port);
            addr.sin6_addr = in6addr_loopback;
            return tryConnectSocket(AF_INET6, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), timeout);
        }

        ResolvedProxyEnvironment resolveInternal(const ProxySettingsSnapshot& settings,
                                                 const std::optional<SystemProxySnapshot>& systemProxyOverride,
                                                 const bool probeLoopback)
        {
            ResolvedProxyEnvironment resolved;
            switch (settings.Mode)
            {
            case Microsoft::Terminal::Settings::Model::ProxyMode::Manual:
            {
                resolved.ProxyUrl = SanitizeProxyUrl(settings.Url);
                if (!resolved.ProxyUrl.empty())
                {
                    resolved.NoProxy = NormalizeNoProxyList(settings.NoProxy, false);
                }
                break;
            }
            case Microsoft::Terminal::Settings::Model::ProxyMode::System:
            {
                const auto sys = systemProxyOverride.value_or(ReadWindowsSystemProxy());
                if (sys.Enabled)
                {
                    resolved.ProxyUrl = SanitizeProxyUrl(sys.NormalizedUrl.empty() ? NormalizeWinInetProxyServer(sys.RawProxyServer) : sys.NormalizedUrl);
                    if (!resolved.ProxyUrl.empty())
                    {
                        std::wstring combinedNoProxy{ settings.NoProxy };
                        if (!sys.NormalizedNoProxy.empty())
                        {
                            if (!combinedNoProxy.empty())
                            {
                                combinedNoProxy.push_back(L',');
                            }
                            combinedNoProxy.append(sys.NormalizedNoProxy);
                        }
                        else if (!sys.RawProxyOverride.empty())
                        {
                            if (!combinedNoProxy.empty())
                            {
                                combinedNoProxy.push_back(L',');
                            }
                            combinedNoProxy.append(NormalizeNoProxyList(sys.RawProxyOverride, true));
                        }
                        resolved.NoProxy = NormalizeNoProxyList(combinedNoProxy, false);
                    }
                }
                break;
            }
            case Microsoft::Terminal::Settings::Model::ProxyMode::Off:
            default:
                break;
            }

            if (probeLoopback && resolved.HasProxy() && !IsLoopbackProxyReachable(resolved.ProxyUrl))
            {
                return {};
            }

            return resolved;
        }
    }

    ProxySettingsSnapshot CaptureFromGlobalSettings(const Microsoft::Terminal::Settings::Model::GlobalAppSettings& globals)
    {
        ProxySettingsSnapshot snapshot;
        if (!globals)
        {
            return snapshot;
        }

        snapshot.Mode = globals.ProxyMode();
        snapshot.Scope = globals.ProxyScope();
        snapshot.Url = std::wstring{ globals.ProxyUrl() };
        snapshot.NoProxy = std::wstring{ globals.ProxyNoProxy() };

        if (const auto agents = globals.ProxyAgents())
        {
            std::vector<std::wstring> normalizedAgents;
            for (const auto& entry : agents)
            {
                const auto trimmed = trimWhitespace(entry);
                if (!trimmed.empty())
                {
                    normalizedAgents.emplace_back(toLowerAscii(trimmed));
                }
            }
            snapshot.Agents = std::move(normalizedAgents);
        }

        return snapshot;
    }

    void UpdateActiveSettings(const Microsoft::Terminal::Settings::Model::GlobalAppSettings& globals)
    {
        UpdateActiveSettingsSnapshot(CaptureFromGlobalSettings(globals));
    }

    void UpdateActiveSettingsSnapshot(const ProxySettingsSnapshot& snapshot)
    {
        std::scoped_lock lock{ g_activeSettingsMutex };
        g_activeSettings = snapshot;
    }

    ProxySettingsSnapshot ActiveSettings()
    {
        std::scoped_lock lock{ g_activeSettingsMutex };
        return g_activeSettings;
    }

    std::wstring SanitizeProxyUrl(const std::wstring_view rawUrl)
    {
        const auto trimmed = trimWhitespace(rawUrl);
        if (trimmed.empty() || trimmed.size() > MaximumProxyUrlLength || hasDisallowedProxyChars(trimmed))
        {
            return {};
        }

        std::wstring scheme;
        std::wstring host;
        uint16_t port = 0;
        if (!parseValidatedUrlParts(trimmed, scheme, host, port))
        {
            return {};
        }

        const auto schemePos = trimmed.find(L"://");
        auto authority = trimmed.substr(schemePos + 3);
        if (!authority.empty() && authority.back() == L'/')
        {
            authority.remove_suffix(1);
        }

        std::wstring normalized;
        normalized.reserve(scheme.size() + 3 + authority.size());
        normalized.append(scheme);
        normalized.append(L"://");
        normalized.append(authority);
        return normalized;
    }

    std::wstring NormalizeWinInetProxyServer(const std::wstring_view rawProxyServer)
    {
        const auto trimmed = trimWhitespace(rawProxyServer);
        if (trimmed.empty())
        {
            return {};
        }

        if (trimmed.find(L'=') != std::wstring_view::npos)
        {
            std::wstring httpsCandidate;
            std::wstring httpCandidate;
            std::wstring socksCandidate;

            size_t start = 0;
            while (start <= trimmed.size())
            {
                const auto end = trimmed.find(L';', start);
                const auto segment = trimWhitespace(
                    end == std::wstring_view::npos ? trimmed.substr(start) : trimmed.substr(start, end - start));

                if (const auto eq = segment.find(L'='); eq != std::wstring_view::npos)
                {
                    const auto key = toLowerAscii(trimWhitespace(segment.substr(0, eq)));
                    const auto value = trimWhitespace(segment.substr(eq + 1));
                    if (!value.empty())
                    {
                        if (key == L"https" && httpsCandidate.empty())
                        {
                            httpsCandidate = std::wstring{ value };
                        }
                        else if (key == L"http" && httpCandidate.empty())
                        {
                            httpCandidate = std::wstring{ value };
                        }
                        else if (key == L"socks" && socksCandidate.empty())
                        {
                            socksCandidate = std::wstring{ value };
                        }
                    }
                }

                if (end == std::wstring_view::npos)
                {
                    break;
                }
                start = end + 1;
            }

            std::wstring selected;
            std::wstring_view defaultScheme{ L"http://" };
            if (!httpsCandidate.empty())
            {
                selected = std::move(httpsCandidate);
            }
            else if (!httpCandidate.empty())
            {
                selected = std::move(httpCandidate);
            }
            else if (!socksCandidate.empty())
            {
                selected = std::move(socksCandidate);
                defaultScheme = L"socks5://";
            }
            else
            {
                return {};
            }

            if (selected.find(L"://") == std::wstring::npos)
            {
                selected.insert(0, defaultScheme);
            }
            return SanitizeProxyUrl(selected);
        }

        std::wstring candidate{ trimmed };
        if (candidate.find(L"://") == std::wstring::npos)
        {
            candidate.insert(0, L"http://");
        }
        return SanitizeProxyUrl(candidate);
    }

    std::wstring NormalizeNoProxyList(const std::wstring_view rawNoProxy, const bool convertWinInetOverrides)
    {
        std::vector<std::wstring> customTokens;
        std::unordered_set<std::wstring> seenLower;

        size_t start = 0;
        while (start <= rawNoProxy.size())
        {
            const auto end = rawNoProxy.find_first_of(L",;", start);
            auto tokenView = trimWhitespace(
                end == std::wstring_view::npos ? rawNoProxy.substr(start) : rawNoProxy.substr(start, end - start));

            if (!tokenView.empty())
            {
                std::wstring token;
                if (convertWinInetOverrides && equalsIgnoreCaseAscii(tokenView, L"<local>"))
                {
                    token = L"localhost";
                }
                else
                {
                    token = std::wstring{ tokenView };
                }

                if (isValidNoProxyToken(token))
                {
                    const auto lowered = toLowerAscii(token);
                    if (seenLower.insert(lowered).second)
                    {
                        customTokens.emplace_back(std::move(token));
                    }
                }
            }

            if (end == std::wstring_view::npos)
            {
                break;
            }
            start = end + 1;
        }

        // Always keep mandatory loopback entries and ensure total length stays within limit.
        std::vector<std::wstring> mandatoryMissing;
        size_t mandatoryReservedChars = 0;
        for (const auto mandatory : MandatoryLoopbackEntries)
        {
            if (seenLower.find(std::wstring{ mandatory }) == seenLower.end())
            {
                mandatoryMissing.emplace_back(mandatory);
                mandatoryReservedChars += mandatory.size() + 1; // +1 for comma separator
            }
        }

        std::wstring joined;
        const auto appendWithComma = [&joined](const std::wstring_view entry) {
            if (!joined.empty())
            {
                joined.push_back(L',');
            }
            joined.append(entry);
        };

        for (const auto& token : customTokens)
        {
            const auto isMandatory = std::any_of(
                MandatoryLoopbackEntries.begin(),
                MandatoryLoopbackEntries.end(),
                [&token](const auto m) noexcept { return equalsIgnoreCaseAscii(token, m); });
            const auto addedLen = token.size() + (joined.empty() ? 0 : 1);
            if (!isMandatory && joined.size() + addedLen + mandatoryReservedChars > MaximumNoProxyLength)
            {
                continue;
            }
            appendWithComma(token);
        }

        for (const auto& missing : mandatoryMissing)
        {
            appendWithComma(missing);
        }

        return joined;
    }

    SystemProxySnapshot ReadWindowsSystemProxy()
    {
        static constexpr wchar_t InternetSettingsSubKey[] = LR"(Software\Microsoft\Windows\CurrentVersion\Internet Settings)";

        SystemProxySnapshot snapshot;
        DWORD proxyEnable = 0;
        DWORD proxyEnableSize = sizeof(proxyEnable);
        if (RegGetValueW(
                HKEY_CURRENT_USER,
                InternetSettingsSubKey,
                L"ProxyEnable",
                RRF_RT_REG_DWORD,
                nullptr,
                &proxyEnable,
                &proxyEnableSize) == ERROR_SUCCESS)
        {
            snapshot.Enabled = (proxyEnable != 0);
        }

        snapshot.RawProxyServer = readRegistryStringValue(HKEY_CURRENT_USER, InternetSettingsSubKey, L"ProxyServer");
        snapshot.RawProxyOverride = readRegistryStringValue(HKEY_CURRENT_USER, InternetSettingsSubKey, L"ProxyOverride");
        snapshot.NormalizedUrl = NormalizeWinInetProxyServer(snapshot.RawProxyServer);
        snapshot.NormalizedNoProxy = NormalizeNoProxyList(snapshot.RawProxyOverride, true);
        return snapshot;
    }

    bool IsLoopbackProxyUrl(const std::wstring_view proxyUrl, std::wstring* hostOut, uint16_t* portOut)
    {
        const auto sanitized = SanitizeProxyUrl(proxyUrl);
        if (sanitized.empty())
        {
            return false;
        }

        std::wstring scheme;
        std::wstring host;
        uint16_t port = 0;
        if (!parseValidatedUrlParts(sanitized, scheme, host, port))
        {
            return false;
        }

        const auto loweredHost = toLowerAscii(host);
        const auto isLoopback = loweredHost == L"127.0.0.1" ||
                                loweredHost == L"localhost" ||
                                loweredHost == L"::1";
        if (!isLoopback)
        {
            return false;
        }

        if (hostOut)
        {
            *hostOut = loweredHost;
        }
        if (portOut)
        {
            *portOut = port;
        }
        return true;
    }

    bool IsLoopbackProxyReachable(const std::wstring_view proxyUrl, const std::chrono::milliseconds timeout)
    {
        std::wstring host;
        uint16_t port = 0;
        if (!IsLoopbackProxyUrl(proxyUrl, &host, &port))
        {
            return true;
        }

        WSADATA wsaData{};
        if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
        {
            return false;
        }
        const auto cleanupWsa = wil::scope_exit([]() noexcept {
            WSACleanup();
        });

        if (host == L"127.0.0.1")
        {
            return tryConnectLoopbackIPv4(port, timeout);
        }
        if (host == L"::1")
        {
            return tryConnectLoopbackIPv6(port, timeout);
        }
        // localhost: try IPv4 loopback first, then IPv6 loopback.
        return tryConnectLoopbackIPv4(port, timeout) || tryConnectLoopbackIPv6(port, timeout);
    }

    bool AppliesToAgent(const ProxySettingsSnapshot& settings, const std::wstring_view provider) noexcept
    {
        if (settings.Mode == Microsoft::Terminal::Settings::Model::ProxyMode::Off)
        {
            return false;
        }

        const auto trimmedProvider = trimWhitespace(provider);
        if (trimmedProvider.empty())
        {
            return false;
        }

        if (settings.Scope == Microsoft::Terminal::Settings::Model::ProxyScope::All)
        {
            return true;
        }

        if (!settings.Agents.has_value())
        {
            return std::any_of(
                SupportedAgentProviders.begin(),
                SupportedAgentProviders.end(),
                [trimmedProvider](const auto supported) noexcept {
                    return equalsIgnoreCaseAscii(trimmedProvider, supported);
                });
        }

        return std::any_of(
            settings.Agents->begin(),
            settings.Agents->end(),
            [trimmedProvider](const auto& configured) noexcept {
                return equalsIgnoreCaseAscii(trimmedProvider, configured);
            });
    }

    ResolvedProxyEnvironment ResolveForAllTerminals(const ProxySettingsSnapshot& settings,
                                                    const std::optional<SystemProxySnapshot>& systemProxyOverride,
                                                    const bool probeLoopback)
    {
        if (settings.Mode == Microsoft::Terminal::Settings::Model::ProxyMode::Off ||
            settings.Scope != Microsoft::Terminal::Settings::Model::ProxyScope::All)
        {
            return {};
        }

        return resolveInternal(settings, systemProxyOverride, probeLoopback);
    }

    ResolvedProxyEnvironment ResolveForAgent(const ProxySettingsSnapshot& settings,
                                             const std::wstring_view provider,
                                             const std::optional<SystemProxySnapshot>& systemProxyOverride,
                                             const bool probeLoopback)
    {
        if (!AppliesToAgent(settings, provider))
        {
            return {};
        }

        return resolveInternal(settings, systemProxyOverride, probeLoopback);
    }

    std::map<std::wstring, std::wstring> ToEnvironmentMap(const ResolvedProxyEnvironment& resolved)
    {
        std::map<std::wstring, std::wstring> result;
        if (!resolved.HasProxy())
        {
            return result;
        }

        const auto sanitizedUrl = SanitizeProxyUrl(resolved.ProxyUrl);
        if (sanitizedUrl.empty())
        {
            return result;
        }

        result.emplace(L"HTTP_PROXY", sanitizedUrl);
        result.emplace(L"HTTPS_PROXY", sanitizedUrl);
        result.emplace(L"ALL_PROXY", sanitizedUrl);
        result.emplace(L"NO_PROXY", NormalizeNoProxyList(resolved.NoProxy, false));
        return result;
    }

    std::map<std::wstring, std::wstring> MergeAgentEnvironment(const ResolvedProxyEnvironment& configuredProxy,
                                                               const std::map<std::wstring, std::wstring>& capturedEnvironment)
    {
        auto merged = capturedEnvironment;
        const auto proxyVars = ToEnvironmentMap(configuredProxy);
        if (proxyVars.empty())
        {
            return merged;
        }

        for (auto it = merged.begin(); it != merged.end();)
        {
            if (isProxyEnvKey(it->first))
            {
                it = merged.erase(it);
            }
            else
            {
                ++it;
            }
        }

        for (const auto& [key, value] : proxyVars)
        {
            merged[key] = value;
        }

        return merged;
    }

    std::vector<wchar_t> BuildProcessEnvironmentBlock(const std::vector<std::wstring>& unsetKeys,
                                                      const std::map<std::wstring, std::wstring>& setEntries)
    {
        std::unordered_set<std::wstring> excludedUpper;
        for (const auto& key : unsetKeys)
        {
            if (!key.empty())
            {
                excludedUpper.insert(toUpperAscii(key));
            }
        }
        for (const auto& [key, value] : setEntries)
        {
            if (!key.empty())
            {
                excludedUpper.insert(toUpperAscii(key));
            }
        }

        std::vector<std::pair<std::wstring, std::wstring>> entries;
        if (auto* rawEnv = GetEnvironmentStringsW())
        {
            const auto freeEnv = wil::scope_exit([rawEnv]() noexcept {
                FreeEnvironmentStringsW(rawEnv);
            });

            for (const wchar_t* cursor = rawEnv; *cursor != L'\0';)
            {
                const std::wstring_view entry{ cursor };
                cursor += entry.size() + 1;

                // Win32 drive-current-directory entries begin with '=' (e.g. "=C:=C:\work").
                const auto eqPos = entry.find(L'=', entry.starts_with(L'=') ? 1 : 0);
                if (eqPos == std::wstring_view::npos || eqPos == 0)
                {
                    continue;
                }

                const auto name = entry.substr(0, eqPos);
                const auto value = entry.substr(eqPos + 1);
                if (excludedUpper.find(toUpperAscii(name)) != excludedUpper.end())
                {
                    continue;
                }

                entries.emplace_back(std::wstring{ name }, std::wstring{ value });
            }
        }

        for (const auto& [key, value] : setEntries)
        {
            if (!key.empty())
            {
                entries.emplace_back(key, value);
            }
        }

        std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) noexcept {
            return CompareStringOrdinal(
                       left.first.c_str(),
                       static_cast<int>(left.first.size()),
                       right.first.c_str(),
                       static_cast<int>(right.first.size()),
                       TRUE) == CSTR_LESS_THAN;
        });

        std::vector<wchar_t> block;
        size_t totalChars = 1;
        for (const auto& [key, value] : entries)
        {
            totalChars += key.size() + 1 + value.size() + 1;
        }
        block.reserve(std::max<size_t>(2, totalChars));

        for (const auto& [key, value] : entries)
        {
            block.insert(block.end(), key.begin(), key.end());
            block.push_back(L'=');
            block.insert(block.end(), value.begin(), value.end());
            block.push_back(L'\0');
        }
        if (block.empty())
        {
            block.push_back(L'\0');
        }
        block.push_back(L'\0');
        return block;
    }
}
