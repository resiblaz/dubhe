// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebarTreeModel.h"

#include <algorithm>

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        bool isAsciiAlphaNum(const wchar_t ch) noexcept
        {
            return (ch >= L'a' && ch <= L'z') ||
                   (ch >= L'A' && ch <= L'Z') ||
                   (ch >= L'0' && ch <= L'9');
        }

        bool containsWord(const std::wstring_view lowered, const std::wstring_view needle) noexcept
        {
            if (needle.empty() || lowered.size() < needle.size())
            {
                return false;
            }
            size_t pos = 0;
            while ((pos = lowered.find(needle, pos)) != std::wstring_view::npos)
            {
                const auto leftOk = pos == 0 || !isAsciiAlphaNum(lowered[pos - 1]);
                const auto rightPos = pos + needle.size();
                const auto rightOk = rightPos == lowered.size() || !isAsciiAlphaNum(lowered[rightPos]);
                if (leftOk && rightOk)
                {
                    return true;
                }
                ++pos;
            }
            return false;
        }

        std::wstring normalizeQuery(const std::wstring_view input)
        {
            size_t start = 0;
            while (start < input.size() && (input[start] == L' ' || input[start] == L'\t' || input[start] == L'\r' || input[start] == L'\n'))
            {
                ++start;
            }
            size_t end = input.size();
            while (end > start && (input[end - 1] == L' ' || input[end - 1] == L'\t' || input[end - 1] == L'\r' || input[end - 1] == L'\n'))
            {
                --end;
            }
            std::wstring value{ input.substr(start, end - start) };
            for (auto& ch : value)
            {
                if (ch >= L'A' && ch <= L'Z')
                {
                    ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
            }
            return value;
        }

        AgentActivityPhase surfaceAgentPhase(const SidebarSurfaceInput& sf) noexcept
        {
            auto phase = sf.AgentPhase;
            for (const auto& pane : sf.Panes)
            {
                phase = WorkspaceSidebarTreeModel::CombineAgentPhase(phase, pane.AgentPhase);
            }
            return phase;
        }

        std::wstring surfaceAgentDetail(const SidebarSurfaceInput& sf, const AgentActivityPhase targetPhase)
        {
            if (targetPhase != AgentActivityPhase::None)
            {
                for (const auto& pane : sf.Panes)
                {
                    if (pane.AgentPhase == targetPhase && !pane.AgentDetail.empty())
                    {
                        return pane.AgentDetail;
                    }
                }
            }
            return sf.AgentDetail;
        }

        bool surfaceHasThinking(const SidebarSurfaceInput& sf) noexcept
        {
            if (sf.AgentPhase == AgentActivityPhase::Thinking)
            {
                return true;
            }
            return std::ranges::any_of(sf.Panes, [](const auto& pane) {
                return pane.AgentPhase == AgentActivityPhase::Thinking;
            });
        }

        constexpr SidebarStatusKind computeStatus(const AgentActivityPhase phase,
                                                  const bool hasAttention,
                                                  const bool isRunning) noexcept
        {
            if (phase == AgentActivityPhase::WaitingApproval)
            {
                return SidebarStatusKind::WaitingApproval;
            }
            if (phase == AgentActivityPhase::Completed)
            {
                return SidebarStatusKind::Completed;
            }
            if (hasAttention)
            {
                return SidebarStatusKind::Attention;
            }
            if (phase == AgentActivityPhase::Thinking)
            {
                return SidebarStatusKind::Thinking;
            }
            if (isRunning)
            {
                return SidebarStatusKind::Running;
            }
            return SidebarStatusKind::Idle;
        }

        bool surfaceNeedsAttention(const SidebarSurfaceInput& sf) noexcept
        {
            if (sf.UnreadCount > 0 || sf.HasAttention || WorkspaceSidebarTreeModel::IsAttentionAgentPhase(sf.AgentPhase))
            {
                return true;
            }
            return std::ranges::any_of(sf.Panes, [](const auto& pane) {
                return pane.HasAttention || WorkspaceSidebarTreeModel::IsAttentionAgentPhase(pane.AgentPhase);
            });
        }

        bool surfaceIsRunning(const SidebarSurfaceInput& sf) noexcept
        {
            if (sf.IsRunning || sf.AgentPhase == AgentActivityPhase::Thinking)
            {
                return true;
            }
            return std::ranges::any_of(sf.Panes, [](const auto& pane) {
                return pane.IsRunning || pane.AgentPhase == AgentActivityPhase::Thinking;
            });
        }
    }

    SidebarIconKind WorkspaceSidebarTreeModel::DetectIconKind(const std::wstring_view text)
    {
        if (text.empty())
        {
            return SidebarIconKind::Terminal;
        }
        const auto lowered = normalizeQuery(text);
        if (containsWord(lowered, L"claude"))
        {
            return SidebarIconKind::Claude;
        }
        if (containsWord(lowered, L"codex"))
        {
            return SidebarIconKind::Codex;
        }
        if (containsWord(lowered, L"agy") || containsWord(lowered, L"antigravity"))
        {
            return SidebarIconKind::Agy;
        }
        if (containsWord(lowered, L"dsh") ||
            containsWord(lowered, L"dsht") ||
            containsWord(lowered, L"deepseek"))
        {
            return SidebarIconKind::Dsh;
        }
        return SidebarIconKind::Terminal;
    }

    void WorkspaceSidebarTreeModel::SetSearchQuery(std::wstring query)
    {
        _searchQuery = std::move(query);
        _normalizedQuery = normalizeQuery(_searchQuery);
    }

    void WorkspaceSidebarTreeModel::SetSelectedWorkspace(const winrt::guid& workspaceId)
    {
        if (workspaceId != winrt::guid{} && workspaceId != _selectedWorkspaceId)
        {
            _selectedWorkspaceId = workspaceId;
            _manuallyCollapsedWorkspaces.clear();
            _manuallyExpandedWorkspaces.clear();
        }
    }

    bool WorkspaceSidebarTreeModel::IsWorkspaceCollapsed(const winrt::guid& workspaceId, const bool isSelected) const noexcept
    {
        if (isSelected)
        {
            return _manuallyCollapsedWorkspaces.contains(workspaceId);
        }
        return !_manuallyExpandedWorkspaces.contains(workspaceId);
    }

    bool WorkspaceSidebarTreeModel::IsWorkspaceCollapsed(const winrt::guid& workspaceId) const noexcept
    {
        return IsWorkspaceCollapsed(workspaceId, workspaceId != winrt::guid{} && workspaceId == _selectedWorkspaceId);
    }

    void WorkspaceSidebarTreeModel::SetWorkspaceCollapsed(const winrt::guid& workspaceId, const bool collapsed, const bool isSelected)
    {
        if (workspaceId == winrt::guid{})
        {
            return;
        }
        if (isSelected)
        {
            _manuallyExpandedWorkspaces.erase(workspaceId);
            if (collapsed)
            {
                _manuallyCollapsedWorkspaces.insert(workspaceId);
            }
            else
            {
                _manuallyCollapsedWorkspaces.erase(workspaceId);
            }
        }
        else
        {
            _manuallyCollapsedWorkspaces.erase(workspaceId);
            if (collapsed)
            {
                _manuallyExpandedWorkspaces.erase(workspaceId);
            }
            else
            {
                _manuallyExpandedWorkspaces.insert(workspaceId);
            }
        }
    }

    void WorkspaceSidebarTreeModel::SetWorkspaceCollapsed(const winrt::guid& workspaceId, const bool collapsed)
    {
        SetWorkspaceCollapsed(workspaceId, collapsed, workspaceId != winrt::guid{} && workspaceId == _selectedWorkspaceId);
    }

    bool WorkspaceSidebarTreeModel::ToggleWorkspaceCollapsed(const winrt::guid& workspaceId, const bool isSelected)
    {
        const auto nextCollapsed = !IsWorkspaceCollapsed(workspaceId, isSelected);
        SetWorkspaceCollapsed(workspaceId, nextCollapsed, isSelected);
        return nextCollapsed;
    }

    bool WorkspaceSidebarTreeModel::ToggleWorkspaceCollapsed(const winrt::guid& workspaceId)
    {
        return ToggleWorkspaceCollapsed(workspaceId, workspaceId != winrt::guid{} && workspaceId == _selectedWorkspaceId);
    }

    bool WorkspaceSidebarTreeModel::ToggleCollapseAll(const std::vector<winrt::guid>& workspaceIds)
    {
        bool anyExpanded = false;
        for (const auto& id : workspaceIds)
        {
            if (id != winrt::guid{} && !IsWorkspaceCollapsed(id))
            {
                anyExpanded = true;
                break;
            }
        }

        _manuallyCollapsedWorkspaces.clear();
        _manuallyExpandedWorkspaces.clear();

        if (anyExpanded)
        {
            if (_selectedWorkspaceId != winrt::guid{})
            {
                _manuallyCollapsedWorkspaces.insert(_selectedWorkspaceId);
            }
            return true;
        }

        for (const auto& id : workspaceIds)
        {
            if (id != winrt::guid{} && id != _selectedWorkspaceId)
            {
                _manuallyExpandedWorkspaces.insert(id);
            }
        }
        return false;
    }

    void WorkspaceSidebarTreeModel::PruneCollapsed(const std::vector<winrt::guid>& activeWorkspaceIds)
    {
        std::unordered_set<winrt::guid> activeSet(activeWorkspaceIds.begin(), activeWorkspaceIds.end());
        if (!_manuallyCollapsedWorkspaces.empty())
        {
            std::erase_if(_manuallyCollapsedWorkspaces, [&](const auto& id) {
                return !activeSet.contains(id);
            });
        }
        if (!_manuallyExpandedWorkspaces.empty())
        {
            std::erase_if(_manuallyExpandedWorkspaces, [&](const auto& id) {
                return !activeSet.contains(id);
            });
        }
        if (_selectedWorkspaceId != winrt::guid{} && !activeSet.contains(_selectedWorkspaceId))
        {
            _selectedWorkspaceId = {};
        }
    }

    SidebarProjection WorkspaceSidebarTreeModel::Project(const std::vector<SidebarWorkspaceInput>& workspaces) const
    {
        SidebarProjection result{};
        const auto hasSearch = !_normalizedQuery.empty();
        const auto hasStatusFilter = _filterMode != SidebarFilterMode::All;
        result.IsFiltered = hasSearch || hasStatusFilter;

        for (size_t wsIndex = 0; wsIndex < workspaces.size(); ++wsIndex)
        {
            const auto& ws = workspaces[wsIndex];
            const auto wsMatchesSearch = !hasSearch || _workspaceMatchesSearch(ws);
            const auto wsDefaultCollapsed = IsWorkspaceCollapsed(ws.WorkspaceId, ws.IsSelected);
            if (!wsDefaultCollapsed)
            {
                result.AnyWorkspaceExpanded = true;
            }

            std::vector<size_t> matchedSurfaceIndices;
            matchedSurfaceIndices.reserve(ws.Surfaces.size());

            for (size_t sfIndex = 0; sfIndex < ws.Surfaces.size(); ++sfIndex)
            {
                const auto& sf = ws.Surfaces[sfIndex];
                ++result.TotalSurfaceCount;

                const auto sfPhase = surfaceAgentPhase(sf);
                const auto sfAttention = surfaceNeedsAttention(sf);
                const auto sfRunning = surfaceIsRunning(sf);
                if (sfAttention)
                {
                    ++result.AttentionSurfaceCount;
                }
                if (sfRunning)
                {
                    ++result.RunningSurfaceCount;
                }
                if (sfPhase == AgentActivityPhase::WaitingApproval)
                {
                    ++result.WaitingApprovalCount;
                }
                else if (sfPhase == AgentActivityPhase::Completed)
                {
                    ++result.CompletedCount;
                }
                if (surfaceHasThinking(sf))
                {
                    ++result.ThinkingCount;
                }

                if (!_matchesFilterMode(sfAttention,
                                        sfRunning,
                                        ws.HasAttention || ws.UnreadCount > 0 || IsAttentionAgentPhase(ws.AgentPhase),
                                        ws.IsRunning || ws.AgentPhase == AgentActivityPhase::Thinking))
                {
                    continue;
                }

                if (!wsMatchesSearch && !_surfaceOrPaneMatchesSearch(sf))
                {
                    continue;
                }

                matchedSurfaceIndices.push_back(sfIndex);
            }

            auto wsPhase = ws.AgentPhase;
            for (const auto& sf : ws.Surfaces)
            {
                wsPhase = CombineAgentPhase(wsPhase, surfaceAgentPhase(sf));
            }
            const auto wsAttention = ws.HasAttention || ws.UnreadCount > 0 || IsAttentionAgentPhase(wsPhase) ||
                                     std::ranges::any_of(ws.Surfaces, [](const auto& sf) { return surfaceNeedsAttention(sf); });
            const auto wsRunning = ws.IsRunning || wsPhase == AgentActivityPhase::Thinking ||
                                   std::ranges::any_of(ws.Surfaces, [](const auto& sf) { return surfaceIsRunning(sf); });

            ++result.TotalWorkspaceCount;
            if (wsAttention)
            {
                ++result.AttentionWorkspaceCount;
            }
            if (wsRunning)
            {
                ++result.RunningWorkspaceCount;
            }

            // When filtering/searching, hide workspaces that have no matching surfaces
            // (or in empty-surface edge cases, don't match search/filter).
            const bool wsDirectlyMatches = ws.Surfaces.empty() && wsMatchesSearch &&
                                           _matchesFilterMode(false, false, wsAttention, wsRunning);
            if (result.IsFiltered && matchedSurfaceIndices.empty() && !wsDirectlyMatches)
            {
                continue;
            }

            // Temporarily expand matching workspaces while searching or filtering
            // without mutating the user's accordion/manual collapse state.
            const auto effectivelyCollapsed = _flatWorkspaceMode ? true : (wsDefaultCollapsed && !result.IsFiltered);
            uint32_t wsTerminalCount = 0;
            uint32_t wsNeedsYouCount = 0;
            uint32_t wsRunningCount = 0;
            uint32_t wsCompletedCount = 0;
            uint32_t wsAgyCount = 0;
            uint32_t wsClaudeCount = 0;
            uint32_t wsCodexCount = 0;
            uint32_t wsDshCount = 0;
            uint32_t wsPlainTerminalCount = 0;

            const auto countIcon = [&](const SidebarIconKind icon) noexcept {
                switch (icon)
                {
                case SidebarIconKind::Agy:
                    ++wsAgyCount;
                    break;
                case SidebarIconKind::Claude:
                    ++wsClaudeCount;
                    break;
                case SidebarIconKind::Codex:
                    ++wsCodexCount;
                    break;
                case SidebarIconKind::Dsh:
                    ++wsDshCount;
                    break;
                case SidebarIconKind::Terminal:
                default:
                    ++wsPlainTerminalCount;
                    break;
                }
            };

            for (const auto& sf : ws.Surfaces)
            {
                if (!sf.Panes.empty())
                {
                    const bool singlePane = sf.Panes.size() == 1;
                    for (const auto& pane : sf.Panes)
                    {
                        ++wsTerminalCount;
                        auto paneIcon = (pane.UseExplicitIcon || pane.Icon != SidebarIconKind::Terminal) ?
                                            pane.Icon :
                                            DetectIconKind(pane.Title);
                        if (singlePane && paneIcon == SidebarIconKind::Terminal && !pane.UseExplicitIcon)
                        {
                            paneIcon = (sf.UseExplicitIcon || sf.Icon != SidebarIconKind::Terminal) ?
                                           sf.Icon :
                                           DetectIconKind(sf.Title);
                        }
                        countIcon(paneIcon);

                        const bool paneNeedsYou = pane.AgentPhase == AgentActivityPhase::WaitingApproval ||
                                                  pane.HasAttention ||
                                                  (singlePane && (sf.UnreadCount > 0 || sf.HasAttention || sf.AgentPhase == AgentActivityPhase::WaitingApproval));
                        const bool paneRunning = !paneNeedsYou &&
                                                 (pane.AgentPhase == AgentActivityPhase::Thinking ||
                                                  pane.IsRunning ||
                                                  (singlePane && (sf.IsRunning || sf.AgentPhase == AgentActivityPhase::Thinking)));
                        const bool paneCompleted = !paneNeedsYou && !paneRunning &&
                                                   (pane.AgentPhase == AgentActivityPhase::Completed ||
                                                    (singlePane && sf.AgentPhase == AgentActivityPhase::Completed));
                        if (paneNeedsYou)
                        {
                            ++wsNeedsYouCount;
                        }
                        else if (paneRunning)
                        {
                            ++wsRunningCount;
                        }
                        else if (paneCompleted)
                        {
                            ++wsCompletedCount;
                        }
                    }
                }
                else
                {
                    ++wsTerminalCount;
                    const auto sfIcon = (sf.UseExplicitIcon || sf.Icon != SidebarIconKind::Terminal) ?
                                            sf.Icon :
                                            DetectIconKind(sf.Title);
                    countIcon(sfIcon);

                    const auto sfPhase = surfaceAgentPhase(sf);
                    const bool sfNeedsYou = sfPhase == AgentActivityPhase::WaitingApproval || sf.UnreadCount > 0 || sf.HasAttention;
                    const bool sfRunning = !sfNeedsYou && (sfPhase == AgentActivityPhase::Thinking || sf.IsRunning);
                    const bool sfCompleted = !sfNeedsYou && !sfRunning && sfPhase == AgentActivityPhase::Completed;
                    if (sfNeedsYou)
                    {
                        ++wsNeedsYouCount;
                    }
                    else if (sfRunning)
                    {
                        ++wsRunningCount;
                    }
                    else if (sfCompleted)
                    {
                        ++wsCompletedCount;
                    }
                }
            }
            if (wsNeedsYouCount == 0 && (ws.UnreadCount > 0 || ws.HasAttention || ws.AgentPhase == AgentActivityPhase::WaitingApproval))
            {
                wsNeedsYouCount = 1;
            }
            if (wsRunningCount == 0 && wsNeedsYouCount == 0 && ws.AgentPhase == AgentActivityPhase::Thinking)
            {
                wsRunningCount = 1;
            }

            SidebarProjectedNode wsNode{};
            wsNode.Kind = SidebarNodeKind::Workspace;
            wsNode.WorkspaceInputIndex = wsIndex;
            wsNode.WorkspaceId = ws.WorkspaceId;
            wsNode.WorkspaceOrdinal = static_cast<uint32_t>(wsIndex + 1);
            wsNode.IsCollapsed = effectivelyCollapsed;
            wsNode.ShowCollapsedUnread = effectivelyCollapsed && (ws.UnreadCount > 0 || wsAttention);
            wsNode.AgentPhase = wsPhase;
            wsNode.Status = computeStatus(wsPhase, wsAttention, wsRunning);
            wsNode.TerminalCount = wsTerminalCount;
            wsNode.NeedsYouCount = wsNeedsYouCount;
            wsNode.RunningCount = wsRunningCount;
            wsNode.CompletedCount = wsCompletedCount;
            wsNode.AgyCount = wsAgyCount;
            wsNode.ClaudeCount = wsClaudeCount;
            wsNode.CodexCount = wsCodexCount;
            wsNode.DshCount = wsDshCount;
            wsNode.PlainTerminalCount = wsPlainTerminalCount;
            result.Nodes.push_back(wsNode);

            if (effectivelyCollapsed)
            {
                continue;
            }

            for (const auto sfIndex : matchedSurfaceIndices)
            {
                const auto& sf = ws.Surfaces[sfIndex];
                const auto sfPhase = surfaceAgentPhase(sf);
                const auto sfAttention = surfaceNeedsAttention(sf);
                const auto sfRunning = surfaceIsRunning(sf);

                auto sfIcon = sf.Icon;
                if (!sf.UseExplicitIcon && sfIcon == SidebarIconKind::Terminal)
                {
                    sfIcon = DetectIconKind(sf.Title);
                    if (sfIcon == SidebarIconKind::Terminal)
                    {
                        for (const auto& pane : sf.Panes)
                        {
                            const auto paneIcon = (pane.UseExplicitIcon || pane.Icon != SidebarIconKind::Terminal) ?
                                                      pane.Icon :
                                                      DetectIconKind(pane.Title);
                            if (paneIcon != SidebarIconKind::Terminal)
                            {
                                sfIcon = paneIcon;
                                break;
                            }
                        }
                    }
                }

                SidebarProjectedNode sfNode{};
                sfNode.Kind = SidebarNodeKind::Surface;
                sfNode.WorkspaceInputIndex = wsIndex;
                sfNode.SurfaceInputIndex = sfIndex;
                sfNode.WorkspaceId = ws.WorkspaceId;
                sfNode.SurfaceId = sf.SurfaceId;
                sfNode.WorkspaceOrdinal = static_cast<uint32_t>(wsIndex + 1);
                sfNode.SurfaceOrdinal = static_cast<uint32_t>(sfIndex + 1);
                sfNode.AgentPhase = sfPhase;
                sfNode.AgentDetail = surfaceAgentDetail(sf, sfPhase);
                sfNode.Status = computeStatus(sfPhase, sfAttention, sfRunning);
                sfNode.Icon = sfIcon;
                result.Nodes.push_back(sfNode);

                // 3rd level: expand split pane leaf rows when a surface has >1 leaf panes.
                if (sf.Panes.size() > 1)
                {
                    for (size_t paneIndex = 0; paneIndex < sf.Panes.size(); ++paneIndex)
                    {
                        const auto& pane = sf.Panes[paneIndex];
                        const auto paneIcon = (pane.UseExplicitIcon || pane.Icon != SidebarIconKind::Terminal) ?
                                                  pane.Icon :
                                                  DetectIconKind(pane.Title);

                        SidebarProjectedNode paneNode{};
                        paneNode.Kind = SidebarNodeKind::Pane;
                        paneNode.WorkspaceInputIndex = wsIndex;
                        paneNode.SurfaceInputIndex = sfIndex;
                        paneNode.PaneInputIndex = paneIndex;
                        paneNode.WorkspaceId = ws.WorkspaceId;
                        paneNode.SurfaceId = sf.SurfaceId;
                        paneNode.PaneId = pane.PaneId;
                        paneNode.WorkspaceOrdinal = static_cast<uint32_t>(wsIndex + 1);
                        paneNode.SurfaceOrdinal = static_cast<uint32_t>(sfIndex + 1);
                        paneNode.IsLastChild = (paneIndex + 1 == sf.Panes.size());
                        paneNode.AgentPhase = pane.AgentPhase;
                        paneNode.AgentDetail = pane.AgentDetail;
                        paneNode.Status = computeStatus(pane.AgentPhase,
                                                        pane.HasAttention || IsAttentionAgentPhase(pane.AgentPhase),
                                                        pane.IsRunning || pane.AgentPhase == AgentActivityPhase::Thinking);
                        paneNode.Icon = paneIcon;
                        result.Nodes.push_back(paneNode);
                    }
                }
            }
        }

        return result;
    }

    bool WorkspaceSidebarTreeModel::_containsQuery(const std::wstring_view haystack) const
    {
        if (_normalizedQuery.empty())
        {
            return true;
        }
        if (haystack.empty())
        {
            return false;
        }
        const auto lowered = normalizeQuery(haystack);
        return lowered.find(_normalizedQuery) != std::wstring::npos;
    }

    bool WorkspaceSidebarTreeModel::_workspaceMatchesSearch(const SidebarWorkspaceInput& ws) const
    {
        return _containsQuery(ws.Title) ||
               _containsQuery(ws.Directory) ||
               _containsQuery(ws.GitBranch) ||
               _containsQuery(ws.ListeningPorts);
    }

    bool WorkspaceSidebarTreeModel::_surfaceOrPaneMatchesSearch(const SidebarSurfaceInput& sf) const
    {
        if (_containsQuery(sf.Title) || _containsQuery(sf.Subtitle))
        {
            return true;
        }
        for (const auto& pane : sf.Panes)
        {
            if (_containsQuery(pane.Title))
            {
                return true;
            }
        }
        return false;
    }

    bool WorkspaceSidebarTreeModel::_matchesFilterMode(const bool sfAttention,
                                                       const bool sfRunning,
                                                       const bool wsAttention,
                                                       const bool wsRunning) const noexcept
    {
        switch (_filterMode)
        {
        case SidebarFilterMode::Attention:
            return sfAttention || wsAttention;
        case SidebarFilterMode::Running:
            return sfRunning || wsRunning;
        case SidebarFilterMode::All:
        default:
            return true;
        }
    }
}
