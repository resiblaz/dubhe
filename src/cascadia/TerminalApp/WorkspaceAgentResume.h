// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <winrt/Microsoft.Terminal.Settings.Model.h>

namespace winrt::TerminalApp::implementation::WorkspaceAgentResume
{
    inline constexpr uint32_t CurrentVersion{ 1 };
    inline constexpr std::wstring_view CodexProvider{ L"codex" };
    inline constexpr std::wstring_view ClaudeProvider{ L"claude" };
    inline constexpr std::wstring_view AgyProvider{ L"agy" };

    using CapturedEnvironment = std::map<std::wstring, std::wstring>;

    struct TrackedAgentSession
    {
        std::wstring Provider;
        std::wstring SessionId;
        std::wstring WorkingDirectory;
        std::wstring TranscriptPath;
        CapturedEnvironment Environment;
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

    bool IsValidCodexSessionId(std::wstring_view sessionId) noexcept;
    winrt::hstring NormalizeCodexSessionId(std::wstring_view sessionId);
    bool IsSupportedAutoResumeProvider(std::wstring_view provider) noexcept;
    bool IsValidSessionId(std::wstring_view provider, std::wstring_view sessionId) noexcept;
    winrt::hstring NormalizeSessionId(std::wstring_view provider, std::wstring_view sessionId);

    bool IsSupported(uint32_t version,
                     const winrt::guid& workspaceId,
                     std::wstring_view provider,
                     std::wstring_view sessionId,
                     bool requiresConfirmation) noexcept;
    bool IsSupported(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept;
    bool IsSupportedAutoResume(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept;

    bool IsSafeResolvedCliPath(std::wstring_view path) noexcept;
    bool IsSafeAutoResumeCliPath(std::wstring_view path) noexcept;

    CapturedEnvironment SanitizeCapturedEnvironment(std::wstring_view provider,
                                                    const CapturedEnvironment& rawEnvironment);
    CapturedEnvironment FindTrackedEnvironment(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                               const std::unordered_map<winrt::guid, TrackedAgentSession>& trackedSessions);

    winrt::hstring BuildCodexCommandline(std::wstring_view sessionId,
                                         std::wstring_view commandProcessorPath,
                                         std::wstring_view resolvedCliPath);
    winrt::hstring BuildCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                    std::wstring_view commandProcessorPath,
                                    std::wstring_view resolvedCliPath);
    winrt::hstring BuildInteractiveCodexResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                          std::wstring_view defaultShellCommandline,
                                                          std::wstring_view commandProcessorPath,
                                                          std::wstring_view resolvedCliPath,
                                                          const CapturedEnvironment& capturedEnvironment = {});
    winrt::hstring BuildAutoResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                              std::wstring_view originalShellCommandline,
                                              std::wstring_view resolvedCliPath,
                                              const CapturedEnvironment& capturedEnvironment = {});

    winrt::hstring ResolveSystemCommandProcessorPath() noexcept;
    winrt::hstring ResolveAgentCliPath(std::wstring_view provider, bool requireAutoResumeSafe = true) noexcept;
    winrt::hstring ResolveCodexCliPath() noexcept;

    bool PassesAutoResumePreflight(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                   std::wstring_view resolvedCliPath) noexcept;
    winrt::hstring TryBuildAutoResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                 std::wstring_view originalShellCommandline,
                                                 const CapturedEnvironment& capturedEnvironment = {}) noexcept;

    std::filesystem::path DefaultAgentSessionsPath() noexcept;
    std::unordered_map<winrt::guid, TrackedAgentSession> LoadTrackedAgentSessions(const std::filesystem::path& filePath) noexcept;
    std::unordered_map<winrt::guid, TrackedAgentSession> LoadTrackedAgentSessions() noexcept;
    std::vector<Microsoft::Terminal::Settings::Model::AgentResumeInfo> CollectAutoResumeEntries(
        const std::vector<LivePaneInfo>& livePanes,
        const std::unordered_map<winrt::guid, TrackedAgentSession>& trackedSessions,
        const std::unordered_map<uint32_t, std::vector<std::wstring>>& runningAgentsByRootPid);
}
