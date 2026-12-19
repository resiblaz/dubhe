// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace winrt::TerminalApp::implementation
{
    enum class SidebarFilterMode
    {
        All = 0,
        Attention = 1,
        Running = 2,
    };

    enum class SidebarNodeKind
    {
        Workspace = 0,
        Surface = 1,
        Pane = 2,
    };

    enum class AgentActivityPhase : uint32_t
    {
        None = 0,
        Idle = 1,
        Thinking = 2,
        WaitingApproval = 3,
        Completed = 4,
    };

    enum class SidebarStatusKind
    {
        Idle = 0,
        Running = 1,
        Attention = 2,
        Thinking = 3,
        WaitingApproval = 4,
        Completed = 5,
    };

    enum class SidebarIconKind
    {
        Terminal = 0,
        Claude = 1,
        Codex = 2,
        Agy = 3,
        Dsh = 4,
    };

    struct SidebarPaneInput
    {
        uint32_t PaneId{};
        std::wstring Title;
        bool IsActive{};
        bool HasAttention{};
        bool IsRunning{};
        SidebarIconKind Icon{ SidebarIconKind::Terminal };
        bool UseExplicitIcon{};
        std::wstring ActiveProcessName;
        AgentActivityPhase AgentPhase{ AgentActivityPhase::None };
        std::wstring AgentDetail;
    };

    struct SidebarSurfaceInput
    {
        winrt::guid SurfaceId{};
        std::wstring Title;
        std::wstring Subtitle;
        uint32_t UnreadCount{};
        bool IsActive{};
        bool IsRunning{};
        bool HasAttention{};
        bool IsVimActive{};
        SidebarIconKind Icon{ SidebarIconKind::Terminal };
        std::vector<SidebarPaneInput> Panes;
        bool UseExplicitIcon{};
        AgentActivityPhase AgentPhase{ AgentActivityPhase::None };
        std::wstring AgentDetail;
    };

    struct SidebarWorkspaceInput
    {
        winrt::guid WorkspaceId{};
        std::wstring Title;
        std::wstring Directory;
        std::wstring GitBranch;
        std::wstring ListeningPorts;
        uint32_t UnreadCount{};
        bool IsPinned{};
        bool IsSelected{};
        bool IsRunning{};
        bool HasAttention{};
        std::vector<SidebarSurfaceInput> Surfaces;
        AgentActivityPhase AgentPhase{ AgentActivityPhase::None };
    };

    struct SidebarProjectedNode
    {
        SidebarNodeKind Kind{ SidebarNodeKind::Workspace };
        size_t WorkspaceInputIndex{};
        size_t SurfaceInputIndex{};
        size_t PaneInputIndex{};
        winrt::guid WorkspaceId{};
        winrt::guid SurfaceId{};
        uint32_t PaneId{};
        uint32_t WorkspaceOrdinal{}; // 1-based ordinal in workspace list
        uint32_t SurfaceOrdinal{}; // 1-based ordinal within workspace
        bool IsCollapsed{};
        bool IsLastChild{};
        bool ShowCollapsedUnread{};
        SidebarStatusKind Status{ SidebarStatusKind::Idle };
        SidebarIconKind Icon{ SidebarIconKind::Terminal };
        AgentActivityPhase AgentPhase{ AgentActivityPhase::None };
        std::wstring AgentDetail;
        uint32_t TerminalCount{};
        uint32_t NeedsYouCount{};
        uint32_t RunningCount{};
        uint32_t CompletedCount{};
        uint32_t AgyCount{};
        uint32_t ClaudeCount{};
        uint32_t CodexCount{};
        uint32_t DshCount{};
        uint32_t PlainTerminalCount{};
    };

    struct SidebarProjection
    {
        uint32_t TotalWorkspaceCount{};
        uint32_t AttentionWorkspaceCount{};
        uint32_t RunningWorkspaceCount{};
        uint32_t TotalSurfaceCount{};
        uint32_t AttentionSurfaceCount{};
        uint32_t RunningSurfaceCount{};
        bool AnyWorkspaceExpanded{};
        bool IsFiltered{};
        std::vector<SidebarProjectedNode> Nodes;
        uint32_t WaitingApprovalCount{};
        uint32_t CompletedCount{};
        uint32_t ThinkingCount{};
    };

    class WorkspaceSidebarTreeModel final
    {
    public:
        static constexpr uint32_t AgentPhasePriority(const AgentActivityPhase phase) noexcept
        {
            switch (phase)
            {
            case AgentActivityPhase::WaitingApproval:
                return 4;
            case AgentActivityPhase::Completed:
                return 3;
            case AgentActivityPhase::Thinking:
                return 2;
            case AgentActivityPhase::Idle:
                return 1;
            case AgentActivityPhase::None:
            default:
                return 0;
            }
        }

        static constexpr AgentActivityPhase CombineAgentPhase(const AgentActivityPhase left, const AgentActivityPhase right) noexcept
        {
            return AgentPhasePriority(right) > AgentPhasePriority(left) ? right : left;
        }

        static constexpr bool IsAttentionAgentPhase(const AgentActivityPhase phase) noexcept
        {
            return phase == AgentActivityPhase::WaitingApproval || phase == AgentActivityPhase::Completed;
        }

        static SidebarIconKind DetectIconKind(std::wstring_view text);

        SidebarFilterMode FilterMode() const noexcept
        {
            return _filterMode;
        }

        void SetFilterMode(const SidebarFilterMode mode) noexcept
        {
            _filterMode = mode;
        }

        bool FlatWorkspaceMode() const noexcept
        {
            return _flatWorkspaceMode;
        }

        void SetFlatWorkspaceMode(const bool flat) noexcept
        {
            _flatWorkspaceMode = flat;
        }

        const std::wstring& SearchQuery() const noexcept
        {
            return _searchQuery;
        }

        void SetSearchQuery(std::wstring query);
        void SetSelectedWorkspace(const winrt::guid& workspaceId);
        bool IsWorkspaceCollapsed(const winrt::guid& workspaceId, bool isSelected) const noexcept;
        bool IsWorkspaceCollapsed(const winrt::guid& workspaceId) const noexcept;
        void SetWorkspaceCollapsed(const winrt::guid& workspaceId, bool collapsed, bool isSelected);
        void SetWorkspaceCollapsed(const winrt::guid& workspaceId, bool collapsed);
        bool ToggleWorkspaceCollapsed(const winrt::guid& workspaceId, bool isSelected);
        bool ToggleWorkspaceCollapsed(const winrt::guid& workspaceId);
        bool ToggleCollapseAll(const std::vector<winrt::guid>& workspaceIds);
        void PruneCollapsed(const std::vector<winrt::guid>& activeWorkspaceIds);
        SidebarProjection Project(const std::vector<SidebarWorkspaceInput>& workspaces) const;

    private:
        SidebarFilterMode _filterMode{ SidebarFilterMode::All };
        bool _flatWorkspaceMode{ true };
        std::wstring _searchQuery;
        std::wstring _normalizedQuery;
        winrt::guid _selectedWorkspaceId{};
        std::unordered_set<winrt::guid> _manuallyCollapsedWorkspaces;
        std::unordered_set<winrt::guid> _manuallyExpandedWorkspaces;

        bool _containsQuery(std::wstring_view haystack) const;
        bool _workspaceMatchesSearch(const SidebarWorkspaceInput& ws) const;
        bool _surfaceOrPaneMatchesSearch(const SidebarSurfaceInput& sf) const;
        bool _matchesFilterMode(bool sfAttention, bool sfRunning, bool wsAttention, bool wsRunning) const noexcept;
    };
}
