// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <winrt/Microsoft.Terminal.Settings.Model.h>

namespace winrt::TerminalApp::implementation::WorkspaceProxyConfig
{
    inline constexpr std::wstring_view DefaultNoProxy{ L"localhost,127.0.0.1,::1" };
    inline constexpr std::chrono::milliseconds DefaultLoopbackProbeTimeout{ 150 };

    struct ProxySettingsSnapshot
    {
        Microsoft::Terminal::Settings::Model::ProxyMode Mode{ Microsoft::Terminal::Settings::Model::ProxyMode::Off };
        Microsoft::Terminal::Settings::Model::ProxyScope Scope{ Microsoft::Terminal::Settings::Model::ProxyScope::Agents };
        std::wstring Url;
        std::wstring NoProxy{ DefaultNoProxy };
        // std::nullopt means all supported agents (agy, codex, claude).
        // An engaged vector restricts proxy injection to the listed providers (possibly empty).
        std::optional<std::vector<std::wstring>> Agents;
    };

    struct SystemProxySnapshot
    {
        bool Enabled{ false };
        std::wstring RawProxyServer;
        std::wstring RawProxyOverride;
        std::wstring NormalizedUrl;
        std::wstring NormalizedNoProxy{ DefaultNoProxy };
    };

    struct ResolvedProxyEnvironment
    {
        std::wstring ProxyUrl;
        std::wstring NoProxy;

        [[nodiscard]] bool HasProxy() const noexcept
        {
            return !ProxyUrl.empty();
        }
    };

    ProxySettingsSnapshot CaptureFromGlobalSettings(const Microsoft::Terminal::Settings::Model::GlobalAppSettings& globals);
    void UpdateActiveSettings(const Microsoft::Terminal::Settings::Model::GlobalAppSettings& globals);
    void UpdateActiveSettingsSnapshot(const ProxySettingsSnapshot& snapshot);
    ProxySettingsSnapshot ActiveSettings();

    std::wstring SanitizeProxyUrl(std::wstring_view rawUrl);
    std::wstring NormalizeWinInetProxyServer(std::wstring_view rawProxyServer);
    std::wstring NormalizeNoProxyList(std::wstring_view rawNoProxy, bool convertWinInetOverrides = false);
    SystemProxySnapshot ReadWindowsSystemProxy();

    bool IsLoopbackProxyUrl(std::wstring_view proxyUrl, std::wstring* hostOut = nullptr, uint16_t* portOut = nullptr);
    bool IsLoopbackProxyReachable(std::wstring_view proxyUrl,
                                  std::chrono::milliseconds timeout = DefaultLoopbackProbeTimeout);

    bool AppliesToAgent(const ProxySettingsSnapshot& settings, std::wstring_view provider) noexcept;

    ResolvedProxyEnvironment ResolveForAllTerminals(const ProxySettingsSnapshot& settings,
                                                    const std::optional<SystemProxySnapshot>& systemProxyOverride = std::nullopt,
                                                    bool probeLoopback = false);
    ResolvedProxyEnvironment ResolveForAgent(const ProxySettingsSnapshot& settings,
                                             std::wstring_view provider,
                                             const std::optional<SystemProxySnapshot>& systemProxyOverride = std::nullopt,
                                             bool probeLoopback = false);

    std::map<std::wstring, std::wstring> ToEnvironmentMap(const ResolvedProxyEnvironment& resolved);
    std::map<std::wstring, std::wstring> MergeAgentEnvironment(const ResolvedProxyEnvironment& configuredProxy,
                                                               const std::map<std::wstring, std::wstring>& capturedEnvironment);

    std::vector<wchar_t> BuildProcessEnvironmentBlock(const std::vector<std::wstring>& unsetKeys,
                                                      const std::map<std::wstring, std::wstring>& setEntries);
}
