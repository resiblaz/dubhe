// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <winrt/Microsoft.Terminal.Settings.Model.h>

#include "WorkspaceListeningPorts.h"

namespace winrt::TerminalApp::implementation::WorkspaceAgentResume
{
    inline constexpr uint32_t CurrentVersion{ 1 };
    inline constexpr std::wstring_view CodexProvider{ L"codex" };
    inline constexpr std::wstring_view ClaudeProvider{ L"claude" };
    inline constexpr std::wstring_view AgyProvider{ L"agy" };
    inline constexpr std::wstring_view DshProvider{ L"dsh" };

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

    struct DshMountedOwner
    {
        uint32_t Pid{ 0 };
        int64_t StartedAtMs{ 0 };
        std::vector<std::wstring> SessionIds;
    };

    struct DshLastRunInfo
    {
        std::wstring BackendId;
        std::wstring SessionId;
        std::wstring WorkingDirectory;
        uint32_t Pid{ 0 };
        int64_t UpdatedAtMs{ 0 };
    };

    struct DshMountState
    {
        std::vector<DshMountedOwner> Owners;
        std::optional<DshLastRunInfo> LastRun;
        std::unordered_map<std::wstring, int64_t> LastUsedBySessionId;
    };

    struct DshSessionActivity
    {
        bool Valid{ false };
        std::wstring SessionId;
        std::wstring WorkingDirectory;
        std::wstring Title;
        bool HasOpenTurn{ false };
        bool HasActiveQuestion{ false };
        bool ApprovalTurnOpen{ false };
        uint64_t LastTurn{ 0 };
        uint64_t LastStepSeq{ 0 };
        bool LastStepEnded{ false };
    };

    enum class DshDerivedPhase : uint32_t
    {
        None = 0,
        Idle = 1,
        Thinking = 2,
        WaitingApproval = 3,
        Completed = 4,
    };

    struct DshPollTracker
    {
        std::wstring SessionId;
        uint64_t LastTurn{ 0 };
        uint64_t LastStepSeq{ 0 };
        bool WasActive{ false };
        DshDerivedPhase LastReportedPhase{ DshDerivedPhase::None };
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
    bool IsSupportedInteractiveResume(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept;
    bool IsSupportedAutoResume(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info) noexcept;
    std::wstring ProviderDisplayName(std::wstring_view provider);

    bool IsSafeResolvedCliPath(std::wstring_view path) noexcept;
    bool IsSafeAutoResumeCliPath(std::wstring_view path) noexcept;

    CapturedEnvironment SanitizeCapturedEnvironment(std::wstring_view provider,
                                                    const CapturedEnvironment& rawEnvironment);
    CapturedEnvironment FindTrackedEnvironment(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                               const std::unordered_map<winrt::guid, TrackedAgentSession>& trackedSessions);

    winrt::hstring ExtractLaunchFlags(std::wstring_view provider, std::wstring_view processCommandLine);
    winrt::hstring ExtractLaunchFlagsForProcessTree(
        std::wstring_view provider,
        std::span<const WorkspaceListeningPorts::RunningAgentCommand> runningCommands);
    winrt::hstring SanitizeLaunchFlags(std::wstring_view provider, std::wstring_view rawLaunchFlags);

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
    winrt::hstring BuildInteractiveResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                                     std::wstring_view defaultShellCommandline,
                                                     std::wstring_view commandProcessorPath,
                                                     std::wstring_view resolvedCliPath,
                                                     const CapturedEnvironment& capturedEnvironment = {});
    winrt::hstring BuildAutoResumeCommandline(const Microsoft::Terminal::Settings::Model::AgentResumeInfo& info,
                                              std::wstring_view originalShellCommandline,
                                              std::wstring_view resolvedCliPath,
                                              const CapturedEnvironment& capturedEnvironment = {});
    winrt::hstring BuildAgentPresetLaunchCommandline(std::wstring_view provider,
                                                     std::wstring_view cliFlags,
                                                     std::wstring_view dshPermissionMode,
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
        const std::unordered_map<uint32_t, std::vector<std::wstring>>& runningAgentsByRootPid,
        const WorkspaceListeningPorts::RunningAgentCommandsByRoot& runningAgentCommandsByRootPid = {});

    std::filesystem::path DefaultDshTuiDir() noexcept;
    std::filesystem::path DefaultDshHomeDir() noexcept;
    DshMountState LoadDshMountState(const std::filesystem::path& dshTuiDir) noexcept;
    DshMountState LoadDshMountState() noexcept;
    std::wstring ResolveDshSessionIdForPids(const DshMountState& mountState,
                                            std::span<const uint32_t> candidatePids);
    DshSessionActivity ReadDshSessionActivity(const std::filesystem::path& dshHomeDir,
                                              std::wstring_view sessionId) noexcept;
    DshSessionActivity ReadDshSessionActivity(std::wstring_view sessionId) noexcept;
    std::optional<DshDerivedPhase> AdvanceDshPollTracker(DshPollTracker& tracker,
                                                         const DshSessionActivity& current);
    std::vector<Microsoft::Terminal::Settings::Model::AgentResumeInfo> CollectDshAutoResumeEntries(
        const std::vector<LivePaneInfo>& livePanes,
        const std::unordered_map<uint32_t, std::vector<uint32_t>>& runningAgentPidsByRootPid,
        const DshMountState& mountState,
        const std::filesystem::path& dshHomeDir = {},
        const WorkspaceListeningPorts::RunningAgentCommandsByRoot& runningAgentCommandsByRootPid = {});

    struct AgentHistoryRecord
    {
        std::wstring Provider;
        std::wstring SessionId;
        std::wstring Title;
        std::wstring WorkingDirectory;
        std::wstring UpdatedAtText;
        int64_t UpdatedAtMs{ 0 };
    };

    struct AgentHistoryRoots
    {
        std::filesystem::path CodexHome;
        std::filesystem::path ClaudeConfigDir;
        std::vector<std::filesystem::path> AgyRoots;
        std::filesystem::path DshHome;
    };

    std::vector<AgentHistoryRecord> LoadAgentHistory(const AgentHistoryRoots& roots,
                                                     size_t maxPerProvider = 25,
                                                     size_t maxTotal = 80) noexcept;
    std::vector<AgentHistoryRecord> LoadAgentHistory(size_t maxPerProvider = 25,
                                                     size_t maxTotal = 80) noexcept;
}
