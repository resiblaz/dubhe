// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"

#include "../TerminalApp/WorkspaceSidebarTreeModel.h"
#include "../TerminalApp/WorkspaceUsageInspector.h"

#include <chrono>
#include <ctime>
#include <fstream>
#include <wil/resource.h>

using namespace WEX::Logging;
using namespace WEX::TestExecution;
using namespace WEX::Common;
using namespace winrt::TerminalApp::implementation;

namespace TerminalAppUnitTests
{
    class WorkspaceSidebarTreeModelTests
    {
        BEGIN_TEST_CLASS(WorkspaceSidebarTreeModelTests)
        END_TEST_CLASS()

        TEST_METHOD(ProjectsThreeLevelTreeWhenSurfaceHasMultiplePanes);
        TEST_METHOD(AutoAccordionExpandsOnlySelectedWorkspace);
        TEST_METHOD(CollapseAndExpandAllPreserveManualStateAcrossSearch);
        TEST_METHOD(StatusFiltersAndCountsMatchAttentionAndRunning);
        TEST_METHOD(DetectsTerminalClaudeCodexAndAgyIcons);
        TEST_METHOD(ExplicitIdleIconOverridesStaleAgentTitle);
        TEST_METHOD(PruneCollapsedRemovesClosedWorkspaces);
        TEST_METHOD(RollsUpAgentPhasesAndCountsByPriority);
        TEST_METHOD(ProjectsFlatWorkspaceCardsWithAgentAndStatusCounts);
        TEST_METHOD(InspectsLocalClaudeCodexAndAgyUsageBucketsAndCosts);

    private:
        static winrt::guid _makeGuid(uint32_t seed)
        {
            winrt::guid id{};
            id.Data1 = seed;
            id.Data2 = 0x1234;
            id.Data3 = 0x4567;
            id.Data4[0] = 0x89;
            return id;
        }
    };

    void WorkspaceSidebarTreeModelTests::ProjectsThreeLevelTreeWhenSurfaceHasMultiplePanes()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        std::vector<SidebarWorkspaceInput> inputs;

        SidebarWorkspaceInput ws{};
        ws.WorkspaceId = _makeGuid(1);
        ws.Title = L"Winmux Core";
        ws.Directory = L"F:\\codes\\win_terminal";
        ws.GitBranch = L"develop";
        ws.IsSelected = true;

        SidebarSurfaceInput sfMulti{};
        sfMulti.SurfaceId = _makeGuid(101);
        sfMulti.Title = L"codex · sidebar";
        sfMulti.IsActive = true;
        sfMulti.IsRunning = true;
        sfMulti.Panes.push_back(SidebarPaneInput{ 0, L"codex", true, false, true });
        sfMulti.Panes.push_back(SidebarPaneInput{ 1, L"pwsh build", false, true, false });
        ws.Surfaces.push_back(std::move(sfMulti));

        SidebarSurfaceInput sfSingle{};
        sfSingle.SurfaceId = _makeGuid(102);
        sfSingle.Title = L"git diff";
        sfSingle.Panes.push_back(SidebarPaneInput{ 0, L"pwsh", true, false, false });
        ws.Surfaces.push_back(std::move(sfSingle));

        model.SetSelectedWorkspace(ws.WorkspaceId);
        inputs.push_back(std::move(ws));

        const auto projection = model.Project(inputs);
        VERIFY_ARE_EQUAL(2u, projection.TotalSurfaceCount);
        VERIFY_ARE_EQUAL(1u, projection.AttentionSurfaceCount);
        VERIFY_ARE_EQUAL(1u, projection.RunningSurfaceCount);
        VERIFY_IS_TRUE(projection.AnyWorkspaceExpanded);
        VERIFY_IS_FALSE(projection.IsFiltered);

        // Expect: Workspace, Surface1, Pane0, Pane1, Surface2 (single-pane surface emits no 3rd level)
        VERIFY_ARE_EQUAL(size_t{ 5 }, projection.Nodes.size());
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Workspace), static_cast<int>(projection.Nodes[0].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(projection.Nodes[1].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(projection.Nodes[1].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Pane), static_cast<int>(projection.Nodes[2].Kind));
        VERIFY_ARE_EQUAL(0u, projection.Nodes[2].PaneId);
        VERIFY_IS_FALSE(projection.Nodes[2].IsLastChild);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(projection.Nodes[2].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Pane), static_cast<int>(projection.Nodes[3].Kind));
        VERIFY_ARE_EQUAL(1u, projection.Nodes[3].PaneId);
        VERIFY_IS_TRUE(projection.Nodes[3].IsLastChild);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Attention), static_cast<int>(projection.Nodes[3].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(projection.Nodes[3].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(projection.Nodes[4].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(projection.Nodes[4].Icon));
    }

    void WorkspaceSidebarTreeModelTests::AutoAccordionExpandsOnlySelectedWorkspace()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        const auto ws1Id = _makeGuid(1);
        const auto ws2Id = _makeGuid(2);

        std::vector<SidebarWorkspaceInput> inputs(2);
        inputs[0].WorkspaceId = ws1Id;
        inputs[0].Title = L"Workspace 1";
        inputs[0].IsSelected = true;
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{ _makeGuid(11), L"PowerShell", L"", 0, true });

        inputs[1].WorkspaceId = ws2Id;
        inputs[1].Title = L"Workspace 2";
        inputs[1].IsSelected = false;
        inputs[1].UnreadCount = 2;
        inputs[1].Surfaces.push_back(SidebarSurfaceInput{ _makeGuid(21), L"claude", L"ready", 2, false, false, true });

        model.SetSelectedWorkspace(ws1Id);
        auto proj = model.Project(inputs);
        // ws1 expanded (+1 surface), ws2 collapsed (+collapsed unread badge) -> 3 nodes total.
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());
        VERIFY_IS_FALSE(proj.Nodes[0].IsCollapsed);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(proj.Nodes[1].Kind));
        VERIFY_ARE_EQUAL(ws2Id, proj.Nodes[2].WorkspaceId);
        VERIFY_IS_TRUE(proj.Nodes[2].IsCollapsed);
        VERIFY_IS_TRUE(proj.Nodes[2].ShowCollapsedUnread);

        // Switching selection to ws2 auto-collapses ws1 and auto-expands ws2.
        inputs[0].IsSelected = false;
        inputs[1].IsSelected = true;
        model.SetSelectedWorkspace(ws2Id);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(ws1Id, proj.Nodes[0].WorkspaceId);
        VERIFY_IS_TRUE(proj.Nodes[0].IsCollapsed);
        VERIFY_ARE_EQUAL(ws2Id, proj.Nodes[1].WorkspaceId);
        VERIFY_IS_FALSE(proj.Nodes[1].IsCollapsed);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(proj.Nodes[2].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Claude), static_cast<int>(proj.Nodes[2].Icon));
    }

    void WorkspaceSidebarTreeModelTests::CollapseAndExpandAllPreserveManualStateAcrossSearch()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        const auto ws1Id = _makeGuid(1);
        const auto ws2Id = _makeGuid(2);

        std::vector<SidebarWorkspaceInput> inputs(2);
        inputs[0].WorkspaceId = ws1Id;
        inputs[0].Title = L"Backend API";
        inputs[0].IsSelected = false;
        inputs[0].UnreadCount = 2;
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(11), L"claude · auth", L"awaiting approval", 2, false, false, true, false, SidebarIconKind::Terminal, { SidebarPaneInput{ 0, L"claude", true, true, false } }
        });

        inputs[1].WorkspaceId = ws2Id;
        inputs[1].Title = L"SSH Ops";
        inputs[1].IsSelected = true;
        inputs[1].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(21), L"ssh prod-gateway", L"", 0, true, false, false, false, SidebarIconKind::Terminal, { SidebarPaneInput{ 0, L"ssh", true, false, false } }
        });

        model.SetSelectedWorkspace(ws2Id);

        // By default ws1 (unselected) is collapsed and ws2 (selected) is expanded.
        auto proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());
        VERIFY_IS_TRUE(proj.Nodes[0].IsCollapsed);
        VERIFY_IS_TRUE(proj.Nodes[0].ShowCollapsedUnread);
        VERIFY_IS_FALSE(proj.Nodes[1].IsCollapsed);

        // Search matching ws1's child surface temporarily expands ws1 without erasing accordion state.
        model.SetSearchQuery(L"AUTH");
        proj = model.Project(inputs);
        VERIFY_IS_TRUE(proj.IsFiltered);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_IS_FALSE(proj.Nodes[0].IsCollapsed);
        VERIFY_ARE_EQUAL(ws1Id, proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(proj.Nodes[1].Kind));

        // Clearing search restores ws1 collapsed and ws2 expanded.
        model.SetSearchQuery(L"");
        proj = model.Project(inputs);
        VERIFY_IS_FALSE(proj.IsFiltered);
        VERIFY_IS_TRUE(model.IsWorkspaceCollapsed(ws1Id));
        VERIFY_IS_FALSE(model.IsWorkspaceCollapsed(ws2Id));
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());

        // ToggleCollapseAll collapses all since ws2 is expanded, then expands all on second call.
        VERIFY_IS_TRUE(model.ToggleCollapseAll({ ws1Id, ws2Id }));
        proj = model.Project(inputs);
        VERIFY_IS_FALSE(proj.AnyWorkspaceExpanded);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());

        VERIFY_IS_FALSE(model.ToggleCollapseAll({ ws1Id, ws2Id }));
        proj = model.Project(inputs);
        VERIFY_IS_TRUE(proj.AnyWorkspaceExpanded);
        VERIFY_ARE_EQUAL(size_t{ 4 }, proj.Nodes.size());
    }

    void WorkspaceSidebarTreeModelTests::StatusFiltersAndCountsMatchAttentionAndRunning()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        std::vector<SidebarWorkspaceInput> inputs(2);
        inputs[0].WorkspaceId = _makeGuid(10);
        inputs[0].Title = L"Alpha";
        inputs[0].IsSelected = true;
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(101), L"dev server", L"", 0, false, true, false, false, SidebarIconKind::Terminal, {}
        });
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(102), L"idle shell", L"", 0, false, false, false, false, SidebarIconKind::Terminal, {}
        });

        inputs[1].WorkspaceId = _makeGuid(20);
        inputs[1].Title = L"Beta";
        inputs[1].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(201), L"agent task", L"done", 1, false, false, true, false, SidebarIconKind::Terminal, {}
        });

        model.SetSelectedWorkspace(inputs[0].WorkspaceId);
        model.SetFilterMode(SidebarFilterMode::Running);
        auto proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(3u, proj.TotalSurfaceCount);
        VERIFY_ARE_EQUAL(1u, proj.AttentionSurfaceCount);
        VERIFY_ARE_EQUAL(1u, proj.RunningSurfaceCount);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(_makeGuid(10), proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(_makeGuid(101), proj.Nodes[1].SurfaceId);

        model.SetFilterMode(SidebarFilterMode::Attention);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(_makeGuid(20), proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(_makeGuid(201), proj.Nodes[1].SurfaceId);
    }

    void WorkspaceSidebarTreeModelTests::DetectsTerminalClaudeCodexAndAgyIcons()
    {
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"PowerShell")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"strategy-notes")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Claude), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"Claude Code")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Claude), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"claude.exe")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"codex · refactor")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"codex.exe")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Agy), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"agy")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Agy), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"agy.exe")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Agy), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"Antigravity CLI")));
    }

    void WorkspaceSidebarTreeModelTests::ExplicitIdleIconOverridesStaleAgentTitle()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        SidebarWorkspaceInput ws{};
        ws.WorkspaceId = _makeGuid(50);
        ws.Title = L"Agent Workspace";
        ws.IsSelected = true;

        // When a live native shell exits claude back to prompt, UseExplicitIcon=true keeps Terminal
        // even if the terminal title still says "claude".
        SidebarSurfaceInput sf{};
        sf.SurfaceId = _makeGuid(501);
        sf.Title = L"claude";
        sf.Icon = SidebarIconKind::Terminal;
        sf.UseExplicitIcon = true;
        sf.Panes.push_back(SidebarPaneInput{ 0, L"claude", true, false, false, SidebarIconKind::Terminal, true });
        ws.Surfaces.push_back(std::move(sf));

        model.SetSelectedWorkspace(ws.WorkspaceId);
        const auto proj = model.Project({ ws });
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(proj.Nodes[1].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Idle), static_cast<int>(proj.Nodes[1].Status));
    }

    void WorkspaceSidebarTreeModelTests::PruneCollapsedRemovesClosedWorkspaces()
    {
        WorkspaceSidebarTreeModel model;
        const auto keepId = _makeGuid(1);
        const auto closedId = _makeGuid(2);
        model.SetSelectedWorkspace(keepId);
        model.SetWorkspaceCollapsed(keepId, true, true);
        model.SetWorkspaceCollapsed(closedId, false, false);

        model.PruneCollapsed({ keepId });
        VERIFY_IS_TRUE(model.IsWorkspaceCollapsed(keepId, true));
        VERIFY_IS_TRUE(model.IsWorkspaceCollapsed(closedId, false));
    }

    void WorkspaceSidebarTreeModelTests::RollsUpAgentPhasesAndCountsByPriority()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        std::vector<SidebarWorkspaceInput> inputs(2);

        inputs[0].WorkspaceId = _makeGuid(80);
        inputs[0].Title = L"Agent Fleet";
        inputs[0].IsSelected = true;

        // Surface 0: two split panes — Thinking + WaitingApproval -> rolls up to WaitingApproval
        SidebarSurfaceInput sfApproval{};
        sfApproval.SurfaceId = _makeGuid(801);
        sfApproval.Title = L"claude · feature";
        SidebarPaneInput pThinking{ 0, L"claude", false, false, true, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Thinking, L"Running tests" };
        SidebarPaneInput pApproval{ 1, L"codex", true, true, false, SidebarIconKind::Codex, true, L"codex", AgentActivityPhase::WaitingApproval, L"Bash: git push" };
        sfApproval.Panes.push_back(std::move(pThinking));
        sfApproval.Panes.push_back(std::move(pApproval));
        inputs[0].Surfaces.push_back(std::move(sfApproval));

        // Surface 1: single pane Thinking
        SidebarSurfaceInput sfThinking{};
        sfThinking.SurfaceId = _makeGuid(802);
        sfThinking.Title = L"agy · refactor";
        sfThinking.Panes.push_back(SidebarPaneInput{ 0, L"agy", false, false, true, SidebarIconKind::Agy, true, L"agy", AgentActivityPhase::Thinking, L"Editing files" });
        inputs[0].Surfaces.push_back(std::move(sfThinking));

        // Workspace 1 (collapsed): Completed surface
        inputs[1].WorkspaceId = _makeGuid(90);
        inputs[1].Title = L"Completed Repo";
        inputs[1].IsSelected = false;
        SidebarSurfaceInput sfCompleted{};
        sfCompleted.SurfaceId = _makeGuid(901);
        sfCompleted.Title = L"claude · review";
        sfCompleted.Panes.push_back(SidebarPaneInput{ 0, L"claude", false, true, false, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Completed, L"Review finished" });
        inputs[1].Surfaces.push_back(std::move(sfCompleted));

        model.SetSelectedWorkspace(inputs[0].WorkspaceId);
        auto proj = model.Project(inputs);

        VERIFY_ARE_EQUAL(3u, proj.TotalSurfaceCount);
        VERIFY_ARE_EQUAL(2u, proj.AttentionSurfaceCount);
        VERIFY_ARE_EQUAL(2u, proj.RunningSurfaceCount);
        VERIFY_ARE_EQUAL(1u, proj.WaitingApprovalCount);
        VERIFY_ARE_EQUAL(1u, proj.CompletedCount);
        VERIFY_ARE_EQUAL(2u, proj.ThinkingCount);

        // Workspace 0 rolls up to WaitingApproval; Workspace 1 (collapsed) rolls up to Completed.
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::WaitingApproval), static_cast<int>(proj.Nodes[0].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::WaitingApproval), static_cast<int>(proj.Nodes[1].Status));
        VERIFY_ARE_EQUAL(std::wstring{ L"Bash: git push" }, proj.Nodes[1].AgentDetail);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Thinking), static_cast<int>(proj.Nodes[2].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::WaitingApproval), static_cast<int>(proj.Nodes[3].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Thinking), static_cast<int>(proj.Nodes[4].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Completed), static_cast<int>(proj.Nodes[5].Status));
        VERIFY_IS_TRUE(proj.Nodes[5].IsCollapsed);
        VERIFY_IS_TRUE(proj.Nodes[5].ShowCollapsedUnread);

        // Attention filter includes WaitingApproval + Completed surfaces.
        model.SetFilterMode(SidebarFilterMode::Attention);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 6 }, proj.Nodes.size()); // ws0, sf0, pane0, pane1, ws1, sfCompleted

        // Running filter includes Thinking surfaces.
        model.SetFilterMode(SidebarFilterMode::Running);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 5 }, proj.Nodes.size()); // ws0, sf0, pane0, pane1, sf1
    }

    void WorkspaceSidebarTreeModelTests::ProjectsFlatWorkspaceCardsWithAgentAndStatusCounts()
    {
        WorkspaceSidebarTreeModel model;
        VERIFY_IS_TRUE(model.FlatWorkspaceMode());

        std::vector<SidebarWorkspaceInput> inputs(2);

        // Workspace 0: OrionJS — 2 terminals (both Claude: 1 WaitingApproval, 1 Thinking)
        inputs[0].WorkspaceId = _makeGuid(201);
        inputs[0].Title = L"OrionJS";
        inputs[0].IsSelected = true;
        SidebarSurfaceInput orionSf1{};
        orionSf1.SurfaceId = _makeGuid(211);
        orionSf1.Title = L"claude auth";
        orionSf1.Panes.push_back(SidebarPaneInput{ 0, L"claude", true, true, false, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::WaitingApproval, L"Apply patch?" });
        inputs[0].Surfaces.push_back(std::move(orionSf1));
        SidebarSurfaceInput orionSf2{};
        orionSf2.SurfaceId = _makeGuid(212);
        orionSf2.Title = L"claude tests";
        orionSf2.Panes.push_back(SidebarPaneInput{ 0, L"claude", false, false, true, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Thinking, L"Running pnpm test" });
        inputs[0].Surfaces.push_back(std::move(orionSf2));

        // Workspace 1: 7 terminals across surfaces + split panes (1 AGY, 1 Claude, 1 Codex, 4 Plain; 4 running)
        inputs[1].WorkspaceId = _makeGuid(202);
        inputs[1].Title = L"Scratch Workspace";
        SidebarSurfaceInput scratchAgy{};
        scratchAgy.SurfaceId = _makeGuid(221);
        scratchAgy.Title = L"agy";
        scratchAgy.Panes.push_back(SidebarPaneInput{ 0, L"agy", true, false, true, SidebarIconKind::Agy, true, L"agy", AgentActivityPhase::Thinking });
        scratchAgy.Panes.push_back(SidebarPaneInput{ 1, L"claude", false, false, true, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Thinking });
        inputs[1].Surfaces.push_back(std::move(scratchAgy));

        SidebarSurfaceInput scratchCodex{};
        scratchCodex.SurfaceId = _makeGuid(222);
        scratchCodex.Title = L"codex";
        scratchCodex.Panes.push_back(SidebarPaneInput{ 0, L"codex", false, false, true, SidebarIconKind::Codex, true, L"codex", AgentActivityPhase::Thinking });
        inputs[1].Surfaces.push_back(std::move(scratchCodex));

        for (uint32_t i = 0; i < 4; ++i)
        {
            SidebarSurfaceInput sh{};
            sh.SurfaceId = _makeGuid(230 + i);
            sh.Title = L"pwsh";
            sh.Panes.push_back(SidebarPaneInput{ 0, L"pwsh", false, false, i == 0, SidebarIconKind::Terminal, true });
            inputs[1].Surfaces.push_back(std::move(sh));
        }

        model.SetSelectedWorkspace(inputs[0].WorkspaceId);
        auto proj = model.Project(inputs);

        // Flat mode emits ONLY Workspace rows (zero nested Surface or Pane rows).
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(2u, proj.TotalWorkspaceCount);
        VERIFY_ARE_EQUAL(1u, proj.AttentionWorkspaceCount);
        VERIFY_ARE_EQUAL(2u, proj.RunningWorkspaceCount);

        const auto& ws0 = proj.Nodes[0];
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Workspace), static_cast<int>(ws0.Kind));
        VERIFY_ARE_EQUAL(1u, ws0.WorkspaceOrdinal);
        VERIFY_ARE_EQUAL(2u, ws0.TerminalCount);
        VERIFY_ARE_EQUAL(1u, ws0.NeedsYouCount);
        VERIFY_ARE_EQUAL(1u, ws0.RunningCount);
        VERIFY_ARE_EQUAL(0u, ws0.AgyCount);
        VERIFY_ARE_EQUAL(2u, ws0.ClaudeCount);
        VERIFY_ARE_EQUAL(0u, ws0.CodexCount);
        VERIFY_ARE_EQUAL(0u, ws0.PlainTerminalCount);

        const auto& ws1 = proj.Nodes[1];
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Workspace), static_cast<int>(ws1.Kind));
        VERIFY_ARE_EQUAL(2u, ws1.WorkspaceOrdinal);
        VERIFY_ARE_EQUAL(7u, ws1.TerminalCount);
        VERIFY_ARE_EQUAL(0u, ws1.NeedsYouCount);
        VERIFY_ARE_EQUAL(4u, ws1.RunningCount);
        VERIFY_ARE_EQUAL(1u, ws1.AgyCount);
        VERIFY_ARE_EQUAL(1u, ws1.ClaudeCount);
        VERIFY_ARE_EQUAL(1u, ws1.CodexCount);
        VERIFY_ARE_EQUAL(4u, ws1.PlainTerminalCount);

        // Search matching child terminal title still surfaces parent workspace with zero child rows.
        model.SetSearchQuery(L"codex");
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 1 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(inputs[1].WorkspaceId, proj.Nodes[0].WorkspaceId);
        // Header totals remain global even while filtered.
        VERIFY_ARE_EQUAL(2u, proj.TotalWorkspaceCount);
        VERIFY_ARE_EQUAL(1u, proj.AttentionWorkspaceCount);

        // Attention filter shows only OrionJS while keeping global totals.
        model.SetSearchQuery(L"");
        model.SetFilterMode(SidebarFilterMode::Attention);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 1 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(inputs[0].WorkspaceId, proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(2u, proj.TotalWorkspaceCount);
    }

    void WorkspaceSidebarTreeModelTests::InspectsLocalClaudeCodexAndAgyUsageBucketsAndCosts()
    {
        const auto tempRoot = std::filesystem::temp_directory_path() /
                              (L"winmux-usage-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        auto cleanup = wil::scope_exit([&]() noexcept {
            std::error_code ec;
            std::filesystem::remove_all(tempRoot, ec);
        });

        const auto claudeDir = tempRoot / L".claude" / L"projects" / L"demo";
        const auto codexDir = tempRoot / L".codex" / L"sessions" / L"2026";
        const auto agyDir = tempRoot / L".gemini" / L"antigravity-cli" / L"brain" / L"conv-1" / L".system_generated" / L"logs";
        std::filesystem::create_directories(claudeDir);
        std::filesystem::create_directories(codexDir);
        std::filesystem::create_directories(agyDir);

        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
        const auto formatIsoUtc = [](const int64_t ms) {
            const std::time_t secs = static_cast<std::time_t>(ms / 1000ll);
            std::tm utcTm{};
            gmtime_s(&utcTm, &secs);
            char buf[64]{};
            sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", utcTm.tm_year + 1900, utcTm.tm_mon + 1, utcTm.tm_mday, utcTm.tm_hour, utcTm.tm_min, utcTm.tm_sec);
            return std::string{ buf };
        };
        const auto nowIso = formatIsoUtc(nowMs - 60'000ll);
        const auto resetIso = formatIsoUtc(nowMs + 2ll * 86'400'000ll + 3ll * 3'600'000ll);

        {
            std::ofstream out{ claudeDir / L"s1.jsonl", std::ios::binary };
            out << R"({"timestamp":")" << nowIso
                << R"(","message":{"model":"claude-opus-4-6","usage":{"input_tokens":100000,"output_tokens":20000,"cache_read_input_tokens":800000,"cache_creation_input_tokens":100000}}})"
                << "\n";
        }
        {
            std::ofstream out{ codexDir / L"c1.jsonl", std::ios::binary };
            out << R"({"timestamp":")" << nowIso << R"(","type":"turn_context","payload":{"model":"gpt-5.4"}})" << "\n";
            out << R"({"timestamp":")" << nowIso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"total_token_usage":{"input_tokens":40000,"cached_input_tokens":20000,"output_tokens":5000,"total_tokens":45000}},"rate_limits":{"primary":{"used_percent":22,"window_minutes":300,"resets_at":")"
                << resetIso
                << R"("},"secondary":{"used_percent":55,"window_minutes":10080,"resets_at":")"
                << resetIso << R"("}}}})" << "\n";
            out << R"({"timestamp":")" << nowIso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"total_token_usage":{"input_tokens":100000,"cached_input_tokens":60000,"output_tokens":15000,"total_tokens":115000}}}})"
                << "\n";
        }
        {
            std::ofstream out{ agyDir / L"transcript.jsonl", std::ios::binary };
            out << R"({"step_index":1,"type":"PLANNER_RESPONSE","created_at":")" << nowIso
                << R"(","model":"gemini-4-neon-xhigh","input_tokens":50000,"cache_read_tokens":150000,"output_tokens":10000})"
                << "\n";
        }

        const auto snap = WorkspaceUsageInspector::Inspect(tempRoot, nowMs);
        VERIFY_ARE_EQUAL(1'020'000ull, snap.Claude.Last24hTokens);
        VERIFY_ARE_EQUAL(80u, snap.Claude.CacheHitPercent);
        VERIFY_IS_TRUE(snap.Claude.EstimatedCostWeekUsd > 5.0);

        VERIFY_ARE_EQUAL(115'000ull, snap.Codex.Last24hTokens);
        VERIFY_IS_TRUE(snap.Codex.PrimaryLimit.Valid);
        VERIFY_IS_TRUE(snap.Codex.SecondaryLimit.Valid);
        VERIFY_ARE_EQUAL(22.0, snap.Codex.PrimaryLimit.UsedPercent);
        VERIFY_ARE_EQUAL(55.0, snap.Codex.SecondaryLimit.UsedPercent);

        VERIFY_ARE_EQUAL(210'000ull, snap.Agy.Last24hTokens);
        VERIFY_ARE_EQUAL(75u, snap.Agy.CacheHitPercent);
        VERIFY_ARE_EQUAL(1u, snap.Agy.Sessions7d);
        VERIFY_ARE_EQUAL(1u, snap.Agy.Turns7d);

        VERIFY_ARE_EQUAL(1'345'000ull, snap.TotalLast24hTokens);
        VERIFY_ARE_EQUAL(size_t{ 3 }, snap.Models24h.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"claude-opus-4-6" }, snap.Models24h[0].Model);
        VERIFY_ARE_EQUAL(std::wstring{ L"gemini-4-neon-xhigh" }, snap.Models24h[1].Model);
        VERIFY_ARE_EQUAL(std::wstring{ L"gpt-5.4" }, snap.Models24h[2].Model);

        VERIFY_ARE_EQUAL(std::wstring{ L"1.3M" }, WorkspaceUsageInspector::FormatTokens(snap.TotalLast24hTokens));
        VERIFY_ARE_EQUAL(std::wstring{ L"1.25B" }, WorkspaceUsageInspector::FormatTokens(1'250'000'000ull));
        VERIFY_ARE_EQUAL(std::wstring{ L"$48.20" }, WorkspaceUsageInspector::FormatUsd(48.2));
        VERIFY_IS_FALSE(WorkspaceUsageInspector::FormatResetCountdown(snap.Codex.SecondaryLimit.ResetsAtMs, nowMs).empty());
    }
}
