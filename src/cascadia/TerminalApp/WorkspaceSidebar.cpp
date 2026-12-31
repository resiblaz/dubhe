// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebar.h"
#include "WorkspaceItemViewModel.h"
#include "Tab.h"
#include "Pane.h"


#include "WorkspaceSidebar.g.cpp"

using namespace winrt;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;
using namespace winrt::Windows::UI::Xaml::Media::Animation;

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        bool _isTabRunning(const TerminalApp::Tab& tab)
        {
            if (!tab)
            {
                return false;
            }
            if (const auto status = tab.TabStatus())
            {
                if (status.IsProgressRingActive() || status.IsProgressRingIndeterminate())
                {
                    return true;
                }
            }
            return false;
        }

        bool _isTabVimActive(const winrt::com_ptr<Tab>& /*tabImpl*/)
        {
            return false;
        }

        uint32_t _rootProcessIdForPane(const std::shared_ptr<Pane>& pane) noexcept
        {
            if (!pane)
            {
                return 0;
            }
            try
            {
                if (const auto control = pane->GetTerminalControl())
                {
                    if (const auto connection = control.Connection())
                    {
                        if (const auto conpty = connection.try_as<Microsoft::Terminal::TerminalConnection::ConptyConnection>())
                        {
                            if (const auto handle = reinterpret_cast<HANDLE>(conpty.RootProcessHandle()))
                            {
                                return GetProcessId(handle);
                            }
                        }
                    }
                }
            }
            catch (...)
            {
            }
            return 0;
        }

        bool _containsIgnoreCase(const std::wstring_view haystack, const std::wstring_view needle)
        {
            if (needle.empty() || haystack.size() < needle.size())
            {
                return false;
            }
            auto lower = [](const std::wstring_view text) {
                std::wstring out{ text };
                for (auto& ch : out)
                {
                    if (ch >= L'A' && ch <= L'Z')
                    {
                        ch = static_cast<wchar_t>(ch - L'A' + L'a');
                    }
                }
                return out;
            };
            return lower(haystack).find(lower(needle)) != std::wstring::npos;
        }

        winrt::hstring _badgeTextForAgentPhase(const AgentActivityPhase phase)
        {
            switch (phase)
            {
            case AgentActivityPhase::WaitingApproval:
                return RS_(L"WorkspaceSidebar_AgentPhaseApproval");
            case AgentActivityPhase::Completed:
                return RS_(L"WorkspaceSidebar_AgentPhaseCompleted");
            case AgentActivityPhase::Thinking:
                return RS_(L"WorkspaceSidebar_AgentPhaseThinking");
            case AgentActivityPhase::Idle:
            case AgentActivityPhase::None:
            default:
                return {};
            }
        }

        std::vector<SidebarPaneInput> _collectLeafPanes(const winrt::com_ptr<Tab>& tabImpl,
                                                        const std::optional<uint32_t> activePaneId,
                                                        const std::unordered_map<uint32_t, SidebarProcessState>& processStates)
        {
            std::vector<SidebarPaneInput> panes;
            if (!tabImpl || !tabImpl->GetRootPane())
            {
                return panes;
            }

            const auto focusedPane = tabImpl->GetActivePane();
            const auto focusedId = activePaneId.has_value() ? activePaneId : (focusedPane ? focusedPane->Id() : std::nullopt);

            tabImpl->GetRootPane()->WalkTree([&](const auto& pane) {
                if (!pane || !pane->Id().has_value())
                {
                    return;
                }
                const auto content = pane->GetContent();
                if (!content)
                {
                    return;
                }

                SidebarPaneInput entry{};
                entry.PaneId = pane->Id().value();
                const auto title = content.Title();
                entry.Title = title.empty() ?
                                  std::wstring{ RS_fmt(L"WorkspaceSidebar_PaneFallbackTitle", entry.PaneId + 1) } :
                                  std::wstring{ title };
                entry.IsActive = focusedId.has_value() && focusedId.value() == entry.PaneId;
                entry.HasAttention = pane->HasAttention();
                entry.AgentPhase = pane->AgentPhase();
                entry.AgentDetail = std::wstring{ pane->AgentDetail() };
                const auto state = content.TaskbarState();
                entry.IsRunning = state == 1 || state == 3;
                bool hasLiveProcessState = false;
                bool allowTitleFallback = true;
                if (const auto rootPid = _rootProcessIdForPane(pane); rootPid != 0)
                {
                    if (const auto it = processStates.find(rootPid); it != processStates.end())
                    {
                        hasLiveProcessState = true;
                        const auto& procState = it->second;
                        if (procState.HasActiveChild)
                        {
                            entry.IsRunning = true;
                            entry.ActiveProcessName = procState.ActiveProcessName;
                        }
                        if (procState.Icon != SidebarIconKind::Terminal)
                        {
                            entry.Icon = procState.Icon;
                            entry.UseExplicitIcon = true;
                            allowTitleFallback = false;
                        }
                        else if (!procState.HasActiveChild &&
                                 !procState.AllowsTitleFallbackWhenIdle &&
                                 entry.AgentPhase == AgentActivityPhase::None)
                        {
                            // Native Windows shell confirmed idle at prompt: revert stale agent title icons to Terminal.
                            entry.Icon = SidebarIconKind::Terminal;
                            entry.UseExplicitIcon = true;
                            allowTitleFallback = false;
                        }
                    }
                }
                if (entry.Icon == SidebarIconKind::Terminal &&
                    entry.AgentPhase != AgentActivityPhase::None &&
                    !pane->AgentProvider().empty())
                {
                    const auto providerIcon = WorkspaceSidebarTreeModel::DetectIconKind(pane->AgentProvider());
                    if (providerIcon != SidebarIconKind::Terminal)
                    {
                        entry.Icon = providerIcon;
                        entry.UseExplicitIcon = true;
                        allowTitleFallback = false;
                    }
                }
                if (allowTitleFallback && (!hasLiveProcessState || entry.Icon == SidebarIconKind::Terminal))
                {
                    entry.Icon = WorkspaceSidebarTreeModel::DetectIconKind(entry.Title);
                }
                panes.emplace_back(std::move(entry));
            });

            return panes;
        }
    }

    WorkspaceSidebar::WorkspaceSidebar() :
        _notificationHistory{ winrt::single_threaded_observable_vector<TerminalApp::WorkspaceNotification>() },
        _treeRows{ winrt::single_threaded_observable_vector<TerminalApp::WorkspaceSidebarRow>() }
    {
        InitializeComponent();

        const auto state = ApplicationState::SharedInstance();
        const auto savedWidth = state.WorkspaceSidebarWidth();
        const auto usesPreviousDefault = savedWidth == PreviousFloatingDefaultExpandedWidth ||
                                         savedWidth == PreviousDefaultExpandedWidth ||
                                         savedWidth == Legacy200DefaultExpandedWidth ||
                                         savedWidth == LegacyDefaultExpandedWidth ||
                                         savedWidth == CompactLegacyDefaultExpandedWidth;
        _expandedWidth = NormalizeExpandedWidth(savedWidth);
        if (usesPreviousDefault)
        {
            state.WorkspaceSidebarWidth(_expandedWidth);
        }
        _isExpanded = state.WorkspaceSidebarExpanded();
        _ApplyLayout();

        Loaded([weakThis{ get_weak() }](auto&&, auto&&) {
            if (const auto self = weakThis.get())
            {
                self->_layoutElementsReady = true;
                self->_chromeSlideTransform = TranslateTransform{};
                self->SidebarChrome().RenderTransform(self->_chromeSlideTransform);
                self->NotificationCenterFlyout().Closed([weakThis](auto&&, auto&&) {
                    if (const auto s = weakThis.get())
                    {
                        s->_notificationCenterOpen = false;
                    }
                });
                self->_ApplyLayout();
                self->_ApplyUsageEntryVisibility();
                self->_ApplyUsageSummary();
                self->_layoutAnimationsEnabled = true;
                self->RefreshTree();
                self->AgyQuickSwitchTitleText().Text(RS_(L"AgyAccounts_QuickSwitchTitle"));
                self->AgyQuickSwitchManageButton().Content(box_value(RS_(L"AgyAccounts_Manage")));
                self->AgyQuickSwitchHintText().Text(RS_(L"AgyAccounts_Scope"));
                ToolTipService::SetToolTip(self->AgyQuickSwitchRefreshButton(), box_value(RS_(L"AgyAccounts_Refresh")));
                Windows::UI::Xaml::Automation::AutomationProperties::SetName(self->AgyQuickSwitchRefreshButton(), RS_(L"AgyAccounts_Refresh"));
                self->_BindAgySubscription();
                self->_ApplyAgyFooterState();
                if (self->_agyProvider)
                {
                    self->_RefreshAgyAccountsAsync(false);
                }
                const auto autoStart = WorkspaceRemoteBridge::LoadAutoStartPreference();
                self->RemoteBridgeAutoStartCheckBox().IsChecked(autoStart);
                if (autoStart)
                {
                    self->_AutoStartRemoteBridgeAsync();
                }
            }
        });
        Unloaded([weakThis{ get_weak() }](auto&&, auto&&) {
            if (const auto self = weakThis.get())
            {
                self->_agySubscription = {};
            }
        });
    }

    bool WorkspaceSidebar::IsExpanded() const noexcept
    {
        return _isExpanded;
    }

    void WorkspaceSidebar::IsExpanded(const bool value)
    {
        if (_isExpanded == value)
        {
            return;
        }

        _isExpanded = value;
        _ApplyLayout();
        ApplicationState::SharedInstance().WorkspaceSidebarExpanded(value);
        PropertyChanged.raise(*this, Windows::UI::Xaml::Data::PropertyChangedEventArgs{ L"IsExpanded" });
    }

    double WorkspaceSidebar::ExpandedWidth() const noexcept
    {
        return _expandedWidth;
    }

    void WorkspaceSidebar::ExpandedWidth(const double value)
    {
        const auto clamped = std::clamp(value, MinimumExpandedWidth, MaximumExpandedWidth);
        if (_expandedWidth == clamped)
        {
            return;
        }

        _expandedWidth = clamped;
        if (IsEffectivelyExpanded())
        {
            Width(_expandedWidth);
        }
        ApplicationState::SharedInstance().WorkspaceSidebarWidth(clamped);
        PropertyChanged.raise(*this, Windows::UI::Xaml::Data::PropertyChangedEventArgs{ L"ExpandedWidth" });
    }

    void WorkspaceSidebar::SetWindowNarrow(const bool value)
    {
        if (_isWindowNarrow != value)
        {
            _isWindowNarrow = value;
            _ApplyLayout();
        }
    }

    bool WorkspaceSidebar::IsWindowNarrow() const noexcept
    {
        return _isWindowNarrow;
    }

    bool WorkspaceSidebar::IsEffectivelyExpanded() const noexcept
    {
        return _isExpanded && !_isWindowNarrow;
    }

    double WorkspaceSidebar::NormalizeExpandedWidth(const double value) noexcept
    {
        const auto usesPreviousDefault = value == PreviousFloatingDefaultExpandedWidth ||
                                         value == PreviousDefaultExpandedWidth ||
                                         value == Legacy200DefaultExpandedWidth ||
                                         value == LegacyDefaultExpandedWidth ||
                                         value == CompactLegacyDefaultExpandedWidth;
        return std::clamp(usesPreviousDefault ? DefaultExpandedWidth : value,
                          MinimumExpandedWidth,
                          MaximumExpandedWidth);
    }

    void WorkspaceSidebar::SetFlatWorkspaceModeForTests(const bool flat)
    {
        _treeModel.SetFlatWorkspaceMode(flat);
        RefreshTree();
    }

    Windows::Foundation::Collections::IObservableVector<TerminalApp::WorkspaceNotification> WorkspaceSidebar::NotificationHistory() const noexcept
    {
        if (_notificationHistoryDirty)
        {
            try
            {
                const_cast<WorkspaceSidebar*>(this)->_SyncNotificationHistoryList();
            }
            CATCH_LOG();
        }
        return _notificationHistory;
    }

    Windows::Foundation::Collections::IObservableVector<TerminalApp::WorkspaceSidebarRow> WorkspaceSidebar::TreeRows() const noexcept
    {
        return _treeRows;
    }

    void WorkspaceSidebar::SetWorkspaces(const Windows::Foundation::Collections::IObservableVector<TerminalApp::WorkspaceItemViewModel>& workspaces)
    {
        _workspacesChangedRevoker.revoke();
        _subscriptions.clear();
        _workspaces = workspaces;

        if (_workspaces)
        {
            _workspacesChangedRevoker = _workspaces.VectorChanged(winrt::auto_revoke, [weakThis{ get_weak() }](auto&&, auto&&) {
                if (const auto self = weakThis.get())
                {
                    self->_RebindWorkspaceSubscriptions();
                    self->ScheduleRefreshTree();
                }
            });
            _RebindWorkspaceSubscriptions();
        }

        WorkspaceList().ItemsSource(_treeRows);
        RefreshTree();
    }

    void WorkspaceSidebar::SetActiveSelection(const TerminalApp::Tab& activeTab, const std::optional<uint32_t> activePaneId)
    {
        _activeTab = activeTab ? winrt::make_weak(activeTab) : winrt::weak_ref<TerminalApp::Tab>{ nullptr };
        _activePaneId = activePaneId;
        winrt::guid selectedWorkspaceId{};
        if (_workspaces)
        {
            for (const auto& ws : _workspaces)
            {
                if (ws && ws.IsSelected())
                {
                    selectedWorkspaceId = ws.WorkspaceId();
                    break;
                }
            }
        }
        _treeModel.SetSelectedWorkspace(selectedWorkspaceId);
        RefreshTree();
    }

    void WorkspaceSidebar::UpdateProcessStates(std::unordered_map<uint32_t, SidebarProcessState> processStates)
    {
        if (_processStates == processStates)
        {
            return;
        }
        _processStates = std::move(processStates);
        _ScheduleRefreshTreeThrottled();
    }

    void WorkspaceSidebar::SetSearchQueryForTests(winrt::hstring query)
    {
        _treeModel.SetSearchQuery(std::wstring{ query });
        if (_layoutElementsReady && SidebarSearchBox().Text() != query)
        {
            SidebarSearchBox().Text(query);
        }
        RefreshTree();
    }

    void WorkspaceSidebar::SetFilterModeForTests(const SidebarFilterMode mode)
    {
        _treeModel.SetFilterMode(mode);
        RefreshTree();
    }

    bool WorkspaceSidebar::ToggleWorkspaceCollapsed(const winrt::guid& workspaceId)
    {
        const auto collapsed = _treeModel.ToggleWorkspaceCollapsed(workspaceId);
        RefreshTree();
        return collapsed;
    }

    bool WorkspaceSidebar::IsWorkspaceCollapsed(const winrt::guid& workspaceId) const noexcept
    {
        return _treeModel.IsWorkspaceCollapsed(workspaceId);
    }

    void WorkspaceSidebar::ScheduleRefreshTree()
    {
        if (_refreshScheduled)
        {
            return;
        }
        _refreshScheduled = true;
        const auto weakThis = get_weak();
        if (const auto dispatcher = Dispatcher())
        {
            dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weakThis]() {
                if (const auto self = weakThis.get())
                {
                    self->_refreshScheduled = false;
                    self->RefreshTree();
                }
            });
        }
        else
        {
            _refreshScheduled = false;
            RefreshTree();
        }
    }

    void WorkspaceSidebar::_ScheduleRefreshTreeThrottled()
    {
        if (_refreshScheduled || _refreshThrottlePending)
        {
            return;
        }
        if (!Dispatcher())
        {
            RefreshTree();
            return;
        }
        if (!_refreshThrottleTimer)
        {
            _refreshThrottleTimer = DispatcherTimer{};
            _refreshThrottleTimer.Interval(std::chrono::milliseconds{ 60 });
            const auto weakThis = get_weak();
            _refreshThrottleTimer.Tick([weakThis](auto&&, auto&&) {
                if (const auto self = weakThis.get())
                {
                    self->_refreshThrottleTimer.Stop();
                    self->_refreshThrottlePending = false;
                    self->RefreshTree();
                }
            });
        }
        _refreshThrottlePending = true;
        _refreshThrottleTimer.Start();
    }

    void WorkspaceSidebar::_RebindWorkspaceSubscriptions()
    {
        for (auto& wsSub : _subscriptions)
        {
            for (auto& sfSub : wsSub.Surfaces)
            {
                if (const auto tab = sfSub.WeakTab.get())
                {
                    if (const auto tabImpl = winrt::get_self<Tab>(tab); tabImpl && sfSub.PaneTreeChangedToken)
                    {
                        tabImpl->PaneTreeChanged(sfSub.PaneTreeChangedToken);
                    }
                }
            }
        }
        _subscriptions.clear();

        if (!_workspaces)
        {
            return;
        }

        const auto weakThis = get_weak();
        _subscriptions.reserve(_workspaces.Size());
        for (const auto& ws : _workspaces)
        {
            if (!ws)
            {
                continue;
            }
            WorkspaceSubscriptions wsSub{};
            wsSub.WorkspaceChanged = ws.PropertyChanged(winrt::auto_revoke, [weakThis](auto&&, const auto& args) {
                if (const auto self = weakThis.get())
                {
                    const auto name = args.PropertyName();
                    // Ignore derived/non-rendered properties (e.g. IsGitBranchLoading, AutomationName)
                    // to avoid redundant full sidebar tree refreshes on every tab or git query transition.
                    if (name == L"SwitchShortcutHintText" ||
                        name == L"IsGitBranchLoading" ||
                        name == L"AutomationName" ||
                        name == L"PinAutomationName" ||
                        name == L"NotificationAutomationName" ||
                        name == L"SurfaceCountText" ||
                        name == L"HasMultipleSurfaces")
                    {
                        return;
                    }
                    if (name == L"IsSelected" || name == L"IsPinned" || name == L"SourceTab")
                    {
                        self->ScheduleRefreshTree();
                    }
                    else
                    {
                        self->_ScheduleRefreshTreeThrottled();
                    }
                }
            });
            wsSub.SurfacesChanged = ws.Surfaces().VectorChanged(winrt::auto_revoke, [weakThis](auto&&, auto&&) {
                if (const auto self = weakThis.get())
                {
                    self->_RebindWorkspaceSubscriptions();
                    self->ScheduleRefreshTree();
                }
            });

            for (const auto& surface : ws.Surfaces())
            {
                if (!surface)
                {
                    continue;
                }
                SurfaceSubscriptions sfSub{};
                sfSub.WeakTab = winrt::make_weak(surface);
                sfSub.TabChanged = surface.PropertyChanged(winrt::auto_revoke, [weakThis](auto&&, const auto& args) {
                    if (const auto self = weakThis.get())
                    {
                        const auto name = args.PropertyName();
                        if (name == L"Title" || name == L"ReadOnly" || name == L"WorkingDirectory")
                        {
                            self->_ScheduleRefreshTreeThrottled();
                        }
                    }
                });
                if (const auto status = surface.TabStatus())
                {
                    sfSub.StatusChanged = status.PropertyChanged(winrt::auto_revoke, [weakThis](auto&&, const auto& args) {
                        if (const auto self = weakThis.get())
                        {
                            const auto name = args.PropertyName();
                            if (name == L"IsProgressRingActive" ||
                                name == L"IsProgressRingIndeterminate" ||
                                name == L"UnreadNotificationCount" ||
                                name == L"NotificationText" ||
                                name == L"BellIndicator")
                            {
                                self->_ScheduleRefreshTreeThrottled();
                            }
                        }
                    });
                }
                if (const auto tabImpl = winrt::get_self<Tab>(surface))
                {
                    sfSub.PaneTreeChangedToken = tabImpl->PaneTreeChanged([weakThis](auto&&, auto&&) {
                        if (const auto self = weakThis.get())
                        {
                            self->ScheduleRefreshTree();
                        }
                    });
                }
                wsSub.Surfaces.emplace_back(std::move(sfSub));
            }

            _subscriptions.emplace_back(std::move(wsSub));
        }
    }

    void WorkspaceSidebar::RefreshTree()
    {
        if (_refreshThrottlePending && _refreshThrottleTimer)
        {
            _refreshThrottleTimer.Stop();
            _refreshThrottlePending = false;
        }
        if (!_workspaces)
        {
            _treeRows.Clear();
            return;
        }

        const auto activeTab = _activeTab.get();
        std::vector<winrt::guid> activeWorkspaceIds;
        std::vector<SidebarWorkspaceInput> inputs;
        activeWorkspaceIds.reserve(_workspaces.Size());
        inputs.reserve(_workspaces.Size());

        for (const auto& ws : _workspaces)
        {
            if (!ws)
            {
                continue;
            }
            const auto wsImpl = winrt::get_self<WorkspaceItemViewModel>(ws);
            activeWorkspaceIds.push_back(ws.WorkspaceId());

            if (ws.IsSelected())
            {
                _treeModel.SetSelectedWorkspace(ws.WorkspaceId());
            }

            SidebarWorkspaceInput wsInput{};
            wsInput.WorkspaceId = ws.WorkspaceId();
            wsInput.Title = std::wstring{ ws.Title() };
            wsInput.Directory = std::wstring{ ws.WorkingDirectory() };
            wsInput.GitBranch = std::wstring{ ws.GitBranch() };
            wsInput.ListeningPorts = std::wstring{ ws.ListeningPortsDisplay() };
            wsInput.UnreadCount = ws.UnreadCount();
            wsInput.IsPinned = ws.IsPinned();
            wsInput.IsSelected = ws.IsSelected();
            wsInput.IsRunning = !ws.ListeningPortsDisplay().empty() ||
                                (wsImpl && wsImpl->AutomationProgressState() != 0);
            wsInput.HasAttention = ws.UnreadCount() > 0;

            for (const auto& surface : ws.Surfaces())
            {
                if (!surface)
                {
                    continue;
                }
                const auto tabImpl = winrt::get_self<Tab>(surface)->get_strong();
                const auto isCurrentSurface = activeTab && surface == activeTab;

                SidebarSurfaceInput sfInput{};
                sfInput.SurfaceId = wsImpl ? wsImpl->SurfaceIdForTab(surface) : winrt::guid{};
                sfInput.Title = std::wstring{ surface.Title() };
                if (const auto status = surface.TabStatus())
                {
                    sfInput.UnreadCount = status.UnreadNotificationCount();
                    sfInput.Subtitle = std::wstring{ status.NotificationText() };
                    sfInput.HasAttention = sfInput.UnreadCount > 0 || status.BellIndicator();
                }
                sfInput.IsActive = isCurrentSurface;
                sfInput.IsRunning = _isTabRunning(surface);
                sfInput.IsVimActive = _isTabVimActive(tabImpl);
                sfInput.Panes = _collectLeafPanes(tabImpl, isCurrentSurface ? _activePaneId : std::nullopt, _processStates);

                bool allPanesUseExplicitIcon = !sfInput.Panes.empty();
                std::wstring surfaceActiveProcess;
                SidebarIconKind activePaneIcon = SidebarIconKind::Terminal;
                SidebarIconKind firstAgentIcon = SidebarIconKind::Terminal;

                for (const auto& pane : sfInput.Panes)
                {
                    if (!pane.UseExplicitIcon)
                    {
                        allPanesUseExplicitIcon = false;
                    }
                    if (pane.HasAttention)
                    {
                        sfInput.HasAttention = true;
                    }
                    if (pane.IsRunning)
                    {
                        sfInput.IsRunning = true;
                    }
                    if (pane.IsActive && pane.Icon != SidebarIconKind::Terminal)
                    {
                        activePaneIcon = pane.Icon;
                    }
                    if (firstAgentIcon == SidebarIconKind::Terminal && pane.Icon != SidebarIconKind::Terminal)
                    {
                        firstAgentIcon = pane.Icon;
                    }
                    if (pane.IsActive && !pane.ActiveProcessName.empty())
                    {
                        surfaceActiveProcess = pane.ActiveProcessName;
                    }
                    else if (surfaceActiveProcess.empty() && !pane.ActiveProcessName.empty())
                    {
                        surfaceActiveProcess = pane.ActiveProcessName;
                    }
                }

                sfInput.Icon = activePaneIcon != SidebarIconKind::Terminal ? activePaneIcon : firstAgentIcon;
                if (sfInput.Icon != SidebarIconKind::Terminal || allPanesUseExplicitIcon)
                {
                    sfInput.UseExplicitIcon = true;
                }
                else
                {
                    sfInput.Icon = WorkspaceSidebarTreeModel::DetectIconKind(sfInput.Title);
                }
                if (sfInput.Subtitle.empty() &&
                    !surfaceActiveProcess.empty() &&
                    !_containsIgnoreCase(sfInput.Title, surfaceActiveProcess))
                {
                    sfInput.Subtitle = std::move(surfaceActiveProcess);
                }
                wsInput.Surfaces.emplace_back(std::move(sfInput));
            }
            inputs.emplace_back(std::move(wsInput));
        }

        _treeModel.PruneCollapsed(activeWorkspaceIds);
        const auto projection = _treeModel.Project(inputs);

        std::vector<WorkspaceSidebarRowData> nextRows;
        nextRows.reserve(projection.Nodes.size());

        for (const auto& node : projection.Nodes)
        {
            const auto ws = _workspaces.GetAt(gsl::narrow_cast<uint32_t>(node.WorkspaceInputIndex));
            const auto& wsInput = inputs[node.WorkspaceInputIndex];
            WorkspaceSidebarRowData rowData{};
            rowData.Workspace = ws;
            rowData.IsWaitingApproval = node.Status == SidebarStatusKind::WaitingApproval;
            rowData.IsCompleted = node.Status == SidebarStatusKind::Completed;
            rowData.IsThinking = node.Status == SidebarStatusKind::Thinking;
            rowData.HasAttention = node.Status == SidebarStatusKind::Attention;
            rowData.IsRunning = node.Status == SidebarStatusKind::Running;
            rowData.AgentPhaseBadgeText = _badgeTextForAgentPhase(node.AgentPhase);
            rowData.AgentPhaseDetail = winrt::hstring{ node.AgentDetail };
            rowData.IsTerminalIcon = node.Icon == SidebarIconKind::Terminal;
            rowData.IsClaudeIcon = node.Icon == SidebarIconKind::Claude;
            rowData.IsCodexIcon = node.Icon == SidebarIconKind::Codex;
            rowData.IsAgyIcon = node.Icon == SidebarIconKind::Agy;
            rowData.IsDshIcon = node.Icon == SidebarIconKind::Dsh;

            if (node.Kind == SidebarNodeKind::Workspace)
            {
                rowData.Kind = TerminalApp::WorkspaceSidebarRowKind::Workspace;
                rowData.Title = ws.Title();
                rowData.DirectoryDisplay = ws.WorkingDirectoryDisplay();
                rowData.WorkingDirectory = ws.WorkingDirectory();
                rowData.GitBranch = ws.GitBranch();
                rowData.GitRepositoryRoot = ws.GitRepositoryRoot();
                rowData.ListeningPortsDisplay = ws.ListeningPortsDisplay();
                rowData.ListeningPortsTooltip = ws.ListeningPortsTooltip();
                rowData.StatusText = ws.StatusText();
                rowData.UnreadBadgeText = ws.UnreadBadgeText();
                rowData.LatestNotification = ws.LatestNotification();
                rowData.SurfaceCountText = winrt::to_hstring(ws.SurfaceCount());
                rowData.SwitchShortcutHintText = _showWorkspaceSwitchHints ? ws.SwitchShortcutHintText() : winrt::hstring{};
                rowData.ChevronGlyph = node.IsCollapsed ? L"\uE76C" : L"\uE70D";
                rowData.PinIconGlyph = ws.PinIconGlyph();
                rowData.PinActionText = ws.PinActionText();
                rowData.PinAutomationName = ws.PinAutomationName();
                rowData.NotificationAutomationName = ws.NotificationAutomationName();
                rowData.NotificationHistoryCountText = ws.NotificationHistoryCountText();
                rowData.AutomationName = ws.AutomationName();
                rowData.IsPinned = ws.IsPinned();
                rowData.IsSelected = ws.IsSelected();
                rowData.IsActive = ws.IsSelected();
                rowData.IsCollapsed = node.IsCollapsed;
                rowData.ShowCollapsedUnread = node.ShowCollapsedUnread && !ws.UnreadBadgeText().empty();
                rowData.HasAgentResume = ws.HasAgentResume();
                rowData.OrdinalText = winrt::to_hstring(node.WorkspaceOrdinal);
                rowData.TerminalCountText = node.TerminalCount == 1 ?
                                                RS_(L"WorkspaceSidebar_TerminalCountSingle") :
                                                winrt::hstring{ RS_fmt(L"WorkspaceSidebar_TerminalCountFormat", node.TerminalCount) };
                rowData.NeedsYouBadgeText = node.NeedsYouCount > 0 ?
                                                winrt::hstring{ RS_fmt(L"WorkspaceSidebar_NeedsYouCountFormat", node.NeedsYouCount) } :
                                                winrt::hstring{};
                rowData.RunningBadgeText = node.RunningCount > 0 ?
                                               winrt::hstring{ RS_fmt(L"WorkspaceSidebar_RunningCountFormat", node.RunningCount) } :
                                               winrt::hstring{};
                rowData.CompletedBadgeText = (node.NeedsYouCount == 0 && node.RunningCount == 0 && node.CompletedCount > 0) ?
                                                 winrt::hstring{ RS_fmt(L"WorkspaceSidebar_CompletedCountFormat", node.CompletedCount) } :
                                                 winrt::hstring{};
                rowData.AgyCountText = node.AgyCount > 0 ? winrt::to_hstring(node.AgyCount) : winrt::hstring{};
                rowData.ClaudeCountText = node.ClaudeCount > 0 ? winrt::to_hstring(node.ClaudeCount) : winrt::hstring{};
                rowData.CodexCountText = node.CodexCount > 0 ? winrt::to_hstring(node.CodexCount) : winrt::hstring{};
                rowData.DshCountText = node.DshCount > 0 ? winrt::to_hstring(node.DshCount) : winrt::hstring{};
                rowData.PlainTerminalCountText = node.PlainTerminalCount > 0 ? winrt::to_hstring(node.PlainTerminalCount) : winrt::hstring{};
                const bool hasAiAgents = (node.AgyCount + node.ClaudeCount + node.CodexCount + node.DshCount) > 0;
                rowData.ShowAgentStripSeparator = hasAiAgents && node.PlainTerminalCount > 0;
                rowData.HasAgentStrip = hasAiAgents || node.PlainTerminalCount > 0 || !rowData.ListeningPortsDisplay.empty() || !rowData.GitBranch.empty();
            }
            else if (node.Kind == SidebarNodeKind::Surface)
            {
                const auto surface = ws.Surfaces().GetAt(gsl::narrow_cast<uint32_t>(node.SurfaceInputIndex));
                const auto& sfInput = wsInput.Surfaces[node.SurfaceInputIndex];

                rowData.Kind = TerminalApp::WorkspaceSidebarRowKind::Surface;
                rowData.Surface = surface;
                rowData.Title = surface.Title();
                const auto preferAgentDetail = !node.AgentDetail.empty() &&
                                               (node.AgentPhase == AgentActivityPhase::WaitingApproval ||
                                                node.AgentPhase == AgentActivityPhase::Thinking ||
                                                node.AgentPhase == AgentActivityPhase::Completed);
                rowData.Subtitle = preferAgentDetail ?
                                       winrt::hstring{ node.AgentDetail } :
                                       winrt::hstring{ sfInput.Subtitle };
                rowData.UnreadBadgeText = sfInput.UnreadCount == 0 ? winrt::hstring{} :
                                          sfInput.UnreadCount > 99 ? winrt::hstring{ L"99+" } :
                                                                     winrt::to_hstring(sfInput.UnreadCount);
                rowData.PaneCountBadgeText = sfInput.Panes.size() > 1 ?
                                                 winrt::hstring{ RS_fmt(L"WorkspaceSidebar_PaneCountBadge", sfInput.Panes.size()) } :
                                                 winrt::hstring{};
                rowData.SwitchShortcutHintText = (_showSurfaceSwitchHints && ws.IsSelected()) ?
                                                     winrt::to_hstring(node.SurfaceOrdinal) :
                                                     winrt::hstring{};
                rowData.IsActive = sfInput.IsActive;
                rowData.IsSelected = sfInput.IsActive;
                rowData.IsVimActive = sfInput.IsVimActive;
                rowData.AutomationName = surface.Title();
            }
            else
            {
                const auto surface = ws.Surfaces().GetAt(gsl::narrow_cast<uint32_t>(node.SurfaceInputIndex));
                const auto& sfInput = wsInput.Surfaces[node.SurfaceInputIndex];
                const auto& paneInput = sfInput.Panes[node.PaneInputIndex];

                rowData.Kind = TerminalApp::WorkspaceSidebarRowKind::Pane;
                rowData.Surface = surface;
                rowData.PaneId = paneInput.PaneId;
                rowData.Title = winrt::hstring{ paneInput.Title };
                rowData.TreeBranchGlyph = node.IsLastChild ? L"\u2514" : L"\u251C";
                rowData.IsActive = sfInput.IsActive && paneInput.IsActive;
                rowData.IsSelected = rowData.IsActive;
                rowData.AutomationName = rowData.Title;
            }

            nextRows.emplace_back(std::move(rowData));
        }

        const auto wasSyncing = std::exchange(_syncingSelection, true);
        auto restoreSyncing = wil::scope_exit([&]() noexcept { _syncingSelection = wasSyncing; });

        // Incremental reconciliation: preserve existing WorkspaceSidebarRow instances and
        // ListViewItem containers across refreshes with zero COM allocations on the same-shape fast path.
        const auto existingSize = _treeRows.Size();
        const auto nextSize = gsl::narrow_cast<uint32_t>(nextRows.size());
        bool sameShape = existingSize == nextSize;
        if (sameShape)
        {
            for (uint32_t i = 0; i < nextSize; ++i)
            {
                const auto existingImpl = winrt::get_self<WorkspaceSidebarRow>(_treeRows.GetAt(i));
                if (!existingImpl || !existingImpl->HasSameIdentityAs(nextRows[i]))
                {
                    sameShape = false;
                    break;
                }
            }
        }

        if (sameShape)
        {
            for (uint32_t i = 0; i < nextSize; ++i)
            {
                winrt::get_self<WorkspaceSidebarRow>(_treeRows.GetAt(i))->UpdateFrom(nextRows[i]);
            }
        }
        else if (nextRows.empty())
        {
            if (_treeRows.Size() > 0)
            {
                _treeRows.Clear();
            }
        }
        else
        {
            // Pass 1: remove rows that no longer exist in the new projection.
            for (uint32_t i = _treeRows.Size(); i > 0; --i)
            {
                const auto existingImpl = winrt::get_self<WorkspaceSidebarRow>(_treeRows.GetAt(i - 1));
                bool stillPresent = false;
                if (existingImpl)
                {
                    for (const auto& nextRow : nextRows)
                    {
                        if (existingImpl->HasSameIdentityAs(nextRow))
                        {
                            stillPresent = true;
                            break;
                        }
                    }
                }
                if (!stillPresent)
                {
                    _treeRows.RemoveAt(i - 1);
                }
            }

            // Pass 2: align surviving rows in-place and insert newly visible rows.
            for (uint32_t targetIdx = 0; targetIdx < nextSize; ++targetIdx)
            {
                auto& desired = nextRows[targetIdx];
                if (targetIdx < _treeRows.Size())
                {
                    const auto currentImpl = winrt::get_self<WorkspaceSidebarRow>(_treeRows.GetAt(targetIdx));
                    if (currentImpl && currentImpl->HasSameIdentityAs(desired))
                    {
                        currentImpl->UpdateFrom(desired);
                        continue;
                    }
                }

                std::optional<uint32_t> foundIdx;
                for (uint32_t searchIdx = targetIdx + 1; searchIdx < _treeRows.Size(); ++searchIdx)
                {
                    const auto candidateImpl = winrt::get_self<WorkspaceSidebarRow>(_treeRows.GetAt(searchIdx));
                    if (candidateImpl && candidateImpl->HasSameIdentityAs(desired))
                    {
                        foundIdx = searchIdx;
                        break;
                    }
                }

                if (foundIdx.has_value())
                {
                    const auto existingRow = _treeRows.GetAt(*foundIdx);
                    winrt::get_self<WorkspaceSidebarRow>(existingRow)->UpdateFrom(desired);
                    _treeRows.RemoveAt(*foundIdx);
                    _treeRows.InsertAt(targetIdx, existingRow);
                }
                else
                {
                    auto rowImpl = winrt::make_self<WorkspaceSidebarRow>();
                    rowImpl->ApplyInitialData(std::move(desired));
                    _treeRows.InsertAt(targetIdx, *rowImpl);
                }
            }

            while (_treeRows.Size() > nextSize)
            {
                _treeRows.RemoveAtEnd();
            }
        }

        _UpdateFilterHeader(projection);
        _ValidateInlineRenameTarget();
        _SyncListSelection();
    }

    void WorkspaceSidebar::_UpdateFilterHeader(const SidebarProjection& projection)
    {
        if (!_layoutElementsReady)
        {
            return;
        }

        const FilterHeaderState nextState{
            projection.TotalWorkspaceCount,
            projection.AttentionWorkspaceCount,
            projection.RunningWorkspaceCount,
            projection.TotalSurfaceCount,
            projection.AttentionSurfaceCount,
            projection.RunningSurfaceCount,
            projection.WaitingApprovalCount,
            projection.CompletedCount,
            projection.ThinkingCount,
            _treeModel.FilterMode(),
            projection.AnyWorkspaceExpanded,
            projection.IsFiltered && projection.Nodes.empty(),
        };
        if (_lastFilterHeaderState.has_value() && *_lastFilterHeaderState == nextState)
        {
            return;
        }
        _lastFilterHeaderState = nextState;

        SidebarWorkspaceCountText().Text(winrt::to_hstring(projection.TotalWorkspaceCount));
        const auto allCount = _treeModel.FlatWorkspaceMode() ? projection.TotalWorkspaceCount : projection.TotalSurfaceCount;
        const auto attentionCount = _treeModel.FlatWorkspaceMode() ? projection.AttentionWorkspaceCount : projection.AttentionSurfaceCount;
        const auto runningCount = _treeModel.FlatWorkspaceMode() ? projection.RunningWorkspaceCount : projection.RunningSurfaceCount;
        FilterAllButton().Content(box_value(winrt::hstring{ RS_fmt(L"WorkspaceSidebar_FilterAll", allCount) }));
        FilterAttentionButton().Content(box_value(winrt::hstring{ RS_fmt(L"WorkspaceSidebar_FilterAttention", attentionCount) }));
        FilterRunningButton().Content(box_value(winrt::hstring{ RS_fmt(L"WorkspaceSidebar_FilterRunning", runningCount) }));

        const auto activeBg = Application::Current().Resources().TryLookup(box_value(L"WorkspaceChromeButtonPressedBrush")).try_as<Brush>();
        const auto activeBorder = Application::Current().Resources().TryLookup(box_value(L"WorkspaceChromeDividerBrush")).try_as<Brush>();
        const auto activeFg = Application::Current().Resources().TryLookup(box_value(L"WorkspaceChromeTextPrimaryBrush")).try_as<Brush>();
        const auto inactiveFg = Application::Current().Resources().TryLookup(box_value(L"WorkspaceChromeTextSecondaryBrush")).try_as<Brush>();
        const auto transparent = SolidColorBrush{ Windows::UI::Colors::Transparent() };

        const auto applyPillState = [&](const Button& button, const bool active) {
            button.Background(active && activeBg ? activeBg : transparent);
            button.BorderBrush(active && activeBorder ? activeBorder : transparent);
            if (active && activeFg)
            {
                button.Foreground(activeFg);
            }
            else if (!active && inactiveFg)
            {
                button.Foreground(inactiveFg);
            }
        };

        const auto mode = _treeModel.FilterMode();
        applyPillState(FilterAllButton(), mode == SidebarFilterMode::All);
        applyPillState(FilterAttentionButton(), mode == SidebarFilterMode::Attention);
        applyPillState(FilterRunningButton(), mode == SidebarFilterMode::Running);

        if (projection.AttentionSurfaceCount == 0)
        {
            NextAttentionBannerButton().Visibility(Visibility::Collapsed);
        }
        else
        {
            const bool hasApproval = projection.WaitingApprovalCount > 0;
            const auto bannerBg = Resources().TryLookup(box_value(hasApproval ? L"WorkspaceAgentApprovalBgBrush" : L"WorkspaceAgentCompletedBgBrush")).try_as<Brush>();
            const auto bannerBorder = Resources().TryLookup(box_value(hasApproval ? L"WorkspaceAgentApprovalBorderBrush" : L"WorkspaceAgentCompletedBorderBrush")).try_as<Brush>();
            const auto bannerAccent = Resources().TryLookup(box_value(hasApproval ? L"WorkspaceAgentApprovalBrush" : L"WorkspaceAgentCompletedBrush")).try_as<Brush>();
            if (bannerBg)
            {
                NextAttentionBannerButton().Background(bannerBg);
            }
            if (bannerBorder)
            {
                NextAttentionBannerButton().BorderBrush(bannerBorder);
            }
            if (bannerAccent)
            {
                NextAttentionBannerDot().Fill(bannerAccent);
                NextAttentionBannerText().Foreground(bannerAccent);
            }
            const auto bannerText = hasApproval ?
                                        winrt::hstring{ RS_fmt(L"WorkspaceSidebar_NextAttentionApprovalBanner", projection.WaitingApprovalCount) } :
                                        winrt::hstring{ RS_fmt(L"WorkspaceSidebar_NextAttentionBanner", projection.AttentionSurfaceCount) };
            NextAttentionBannerText().Text(bannerText);
            const auto tooltip = RS_(L"WorkspaceSidebar_NextAttentionTooltip");
            ToolTipService::SetToolTip(NextAttentionBannerButton(), box_value(tooltip));
            Automation::AutomationProperties::SetName(NextAttentionBannerButton(), bannerText);
            NextAttentionBannerButton().Visibility(Visibility::Visible);
        }

        SidebarFilterEmptyState().Visibility(projection.IsFiltered && projection.Nodes.empty() ?
                                                 Visibility::Visible :
                                                 Visibility::Collapsed);
    }

    void WorkspaceSidebar::_SyncListSelection()
    {
        if (!_layoutElementsReady || _inlineRename.Active)
        {
            return;
        }

        // Only update selection if WorkspaceList is currently bound to _treeRows.
        if (WorkspaceList().ItemsSource().try_as<Windows::Foundation::Collections::IObservableVector<TerminalApp::WorkspaceSidebarRow>>() != _treeRows)
        {
            return;
        }

        int32_t targetIndex = -1;
        int32_t fallbackSurfaceIndex = -1;
        int32_t fallbackWorkspaceIndex = -1;
        for (uint32_t i = 0; i < _treeRows.Size(); ++i)
        {
            const auto row = _treeRows.GetAt(i);
            if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Pane && row.IsActive())
            {
                targetIndex = gsl::narrow_cast<int32_t>(i);
                break;
            }
            if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface && row.IsActive())
            {
                fallbackSurfaceIndex = gsl::narrow_cast<int32_t>(i);
            }
            if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace && row.IsSelected())
            {
                fallbackWorkspaceIndex = gsl::narrow_cast<int32_t>(i);
            }
        }
        if (targetIndex < 0)
        {
            targetIndex = fallbackSurfaceIndex >= 0 ? fallbackSurfaceIndex : fallbackWorkspaceIndex;
        }

        const auto wasSyncing = std::exchange(_syncingSelection, true);
        auto restoreSyncing = wil::scope_exit([&]() noexcept { _syncingSelection = wasSyncing; });
        if (WorkspaceList().SelectedIndex() != targetIndex)
        {
            WorkspaceList().SelectedIndex(targetIndex);
        }
    }

    void WorkspaceSidebar::ShowSwitchHints(const bool value, const bool surfaceHints)
    {
        if (surfaceHints)
        {
            _showSurfaceSwitchHints = value;
        }
        else
        {
            _showWorkspaceSwitchHints = value;
            if (!value)
            {
                _showSurfaceSwitchHints = false;
            }
        }

        if (_workspaces)
        {
            for (const auto& item : _workspaces)
            {
                if (item)
                {
                    winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item)->ShowSwitchShortcutHint(_showWorkspaceSwitchHints);
                }
            }
        }
        else if (const auto workspaces = WorkspaceList().ItemsSource().try_as<Windows::Foundation::Collections::IIterable<IInspectable>>())
        {
            for (const auto& workspace : workspaces)
            {
                if (const auto item = workspace.try_as<TerminalApp::WorkspaceItemViewModel>())
                {
                    winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item)->ShowSwitchShortcutHint(_showWorkspaceSwitchHints);
                }
            }
        }

        uint32_t activeSurfaceOrdinal = 0;
        for (const auto& row : _treeRows)
        {
            const auto rowImpl = winrt::get_self<WorkspaceSidebarRow>(row);
            if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace)
            {
                activeSurfaceOrdinal = 0;
                rowImpl->SetSwitchShortcutHintText(_showWorkspaceSwitchHints && row.Workspace() ?
                                                       row.Workspace().SwitchShortcutHintText() :
                                                       winrt::hstring{});
            }
            else if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface)
            {
                ++activeSurfaceOrdinal;
                rowImpl->SetSwitchShortcutHintText(_showSurfaceSwitchHints && row.Workspace() && row.Workspace().IsSelected() ?
                                                       winrt::to_hstring(activeSurfaceOrdinal) :
                                                       winrt::hstring{});
            }
        }
    }

    void WorkspaceSidebar::_SetExpandedContentVisibility(const Windows::UI::Xaml::Visibility visibility)
    {
        SidebarHeader().Visibility(visibility);
        SidebarTitle().Visibility(visibility);
        WorkspaceList().Visibility(visibility);
        SidebarFooter().Visibility(visibility);
    }

    void WorkspaceSidebar::_ApplyLayout()
    {
        const auto expanded = IsEffectivelyExpanded();
        if (!expanded && _inlineRename.Active)
        {
            CommitInlineRename(false);
        }
        const auto targetWidth = expanded ? _expandedWidth : CollapsedWidth;
        const auto targetOpacity = expanded ? 1.0 : 0.0;

        if (!_layoutElementsReady)
        {
            Width(targetWidth);
            return;
        }

        ResizeHandle().Visibility(expanded ? Visibility::Visible : Visibility::Collapsed);
        _SetExpandedContentVisibility(expanded ? Visibility::Visible : Visibility::Collapsed);

        if (_layoutStoryboard)
        {
            _layoutStoryboard.Stop();
            _layoutStoryboard = nullptr;
        }

        // Apply layout width once immediately so terminal panes only resize once instead of
        // re-measuring ConPTY/AtlasEngine on every frame of a dependent Width animation.
        Width(targetWidth);
        SidebarChrome().Opacity(targetOpacity);

        if (_layoutAnimationsEnabled && expanded)
        {
            if (!_chromeSlideTransform)
            {
                _chromeSlideTransform = TranslateTransform{};
                SidebarChrome().RenderTransform(_chromeSlideTransform);
            }
            _chromeSlideTransform.X(0.0);

            const auto duration = DurationHelper::FromTimeSpan(Windows::Foundation::TimeSpan{ std::chrono::milliseconds{ 120 } });
            _layoutStoryboard = Storyboard{};
            _layoutStoryboard.Duration(duration);

            DoubleAnimation slideAnimation{};
            slideAnimation.Duration(duration);
            slideAnimation.From(-18.0);
            slideAnimation.To(0.0);
            slideAnimation.EasingFunction(QuadraticEase{});
            slideAnimation.FillBehavior(FillBehavior::Stop);
            _layoutStoryboard.Children().Append(slideAnimation);
            _layoutStoryboard.SetTarget(slideAnimation, _chromeSlideTransform);
            _layoutStoryboard.SetTargetProperty(slideAnimation, L"X");

            DoubleAnimation opacityAnimation{};
            opacityAnimation.Duration(DurationHelper::FromTimeSpan(Windows::Foundation::TimeSpan{ std::chrono::milliseconds{ 100 } }));
            opacityAnimation.From(0.0);
            opacityAnimation.To(1.0);
            opacityAnimation.FillBehavior(FillBehavior::Stop);
            _layoutStoryboard.Children().Append(opacityAnimation);
            _layoutStoryboard.SetTarget(opacityAnimation, SidebarChrome());
            _layoutStoryboard.SetTargetProperty(opacityAnimation, L"Opacity");

            _layoutStoryboard.Begin();
        }
        else if (_chromeSlideTransform)
        {
            _chromeSlideTransform.X(0.0);
        }

        ToggleButton().Content(box_value(expanded ? L"\uE76B" : L"\uE76C"));
        ToggleButton().IsEnabled(!_isWindowNarrow);
        Automation::AutomationProperties::SetName(ToggleButton(),
                                                  _isWindowNarrow ? RS_(L"WorkspaceSidebar_NarrowAutomationName") :
                                                  expanded        ? RS_(L"WorkspaceSidebar_CollapseAutomationName") :
                                                                    RS_(L"WorkspaceSidebar_ExpandAutomationName"));
        Automation::AutomationProperties::SetHelpText(ToggleButton(), _isWindowNarrow ? RS_(L"WorkspaceSidebar_NarrowHelpText") : winrt::hstring{});
    }

    TerminalApp::WorkspaceSidebarRow WorkspaceSidebar::_RowFromSender(const IInspectable& sender) const
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            return element.Tag().try_as<TerminalApp::WorkspaceSidebarRow>();
        }
        return nullptr;
    }

    TerminalApp::WorkspaceItemViewModel WorkspaceSidebar::_ItemFromSender(const IInspectable& sender) const
    {
        if (const auto row = _RowFromSender(sender))
        {
            return row.Workspace();
        }
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            return element.Tag().try_as<TerminalApp::WorkspaceItemViewModel>();
        }
        return nullptr;
    }

    TerminalApp::Tab WorkspaceSidebar::_SurfaceFromSender(const IInspectable& sender) const
    {
        if (const auto row = _RowFromSender(sender))
        {
            return row.Surface();
        }
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            return element.Tag().try_as<TerminalApp::Tab>();
        }
        return nullptr;
    }

    void WorkspaceSidebar::_Toggle_Click(const IInspectable&, const RoutedEventArgs&)
    {
        IsExpanded(!_isExpanded);
    }

    void WorkspaceSidebar::_CollapseAll_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (!_workspaces)
        {
            return;
        }
        std::vector<winrt::guid> ids;
        ids.reserve(_workspaces.Size());
        for (const auto& ws : _workspaces)
        {
            if (ws)
            {
                ids.push_back(ws.WorkspaceId());
            }
        }
        _treeModel.ToggleCollapseAll(ids);
        RefreshTree();
    }

    void WorkspaceSidebar::_CreateWorkspace_Click(const IInspectable&, const RoutedEventArgs&)
    {
        NewWorkspaceRequested.raise(*this, nullptr);
    }

    void WorkspaceSidebar::_SearchBox_TextChanged(const IInspectable&, const TextChangedEventArgs&)
    {
        const auto query = SidebarSearchBox().Text();
        SidebarSearchClearButton().Visibility(query.empty() ? Visibility::Collapsed : Visibility::Visible);
        _treeModel.SetSearchQuery(std::wstring{ query });
        RefreshTree();
    }

    void WorkspaceSidebar::_SearchClear_Click(const IInspectable&, const RoutedEventArgs&)
    {
        SidebarSearchBox().Text(L"");
    }

    void WorkspaceSidebar::_FilterAll_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _treeModel.SetFilterMode(SidebarFilterMode::All);
        RefreshTree();
    }

    void WorkspaceSidebar::_FilterAttention_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _treeModel.SetFilterMode(SidebarFilterMode::Attention);
        RefreshTree();
    }

    void WorkspaceSidebar::_FilterRunning_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _treeModel.SetFilterMode(SidebarFilterMode::Running);
        RefreshTree();
    }

    void WorkspaceSidebar::_NextAttention_Click(const IInspectable&, const RoutedEventArgs&)
    {
        JumpToNextAttentionRequested.raise(*this, nullptr);
    }

    void WorkspaceSidebar::_SidebarUsage_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (!_usageEntryVisible)
        {
            return;
        }
        if (_layoutElementsReady)
        {
            AgyQuickSwitchFlyout().Hide();
        }
        ToggleUsageOverlayRequested.raise();
    }

    void WorkspaceSidebar::SetUsageEntryVisible(const bool visible)
    {
        _usageEntryVisible = visible;
        _ApplyUsageEntryVisibility();
    }

    void WorkspaceSidebar::_ApplyUsageEntryVisibility()
    {
        const auto visibility = _usageEntryVisible ? Visibility::Visible : Visibility::Collapsed;
        if (const auto usageButton = AgyQuickSwitchUsageButton())
        {
            usageButton.Visibility(visibility);
            usageButton.IsEnabled(_usageEntryVisible);
        }
        if (const auto usageDivider = AgyQuickSwitchUsageDivider())
        {
            usageDivider.Visibility(visibility);
        }
        _ApplyAgyFooterState();
    }

    void WorkspaceSidebar::UpdateUsageFooterSummary(const winrt::hstring& text)
    {
        _usageSummaryText = text;
        _ApplyUsageSummary();
    }

    void WorkspaceSidebar::_ApplyUsageSummary()
    {
        if (const auto summaryText = AgyQuickSwitchUsageSummaryText())
        {
            summaryText.Text(_usageSummaryText.empty() ? RS_(L"WorkspaceSidebar_UsageSummaryDefault") : _usageSummaryText);
        }
    }

    void WorkspaceSidebar::_ThinkingIndicator_Loaded(const IInspectable& sender, const RoutedEventArgs&)
    {
        const auto element = sender.try_as<FrameworkElement>();
        if (!element)
        {
            return;
        }
        try
        {
            winrt::Windows::UI::ViewManagement::UISettings uiSettings;
            if (!uiSettings.AnimationsEnabled())
            {
                element.Opacity(1.0);
                return;
            }
            if (const auto existing = element.Tag().try_as<Storyboard>())
            {
                existing.Stop();
            }
            DoubleAnimation pulse{};
            pulse.From(1.0);
            pulse.To(0.28);
            pulse.Duration(DurationHelper::FromTimeSpan(Windows::Foundation::TimeSpan{ std::chrono::milliseconds{ 850 } }));
            pulse.AutoReverse(true);
            pulse.RepeatBehavior(RepeatBehaviorHelper::Forever());

            Storyboard sb{};
            sb.Children().Append(pulse);
            Storyboard::SetTarget(pulse, element);
            Storyboard::SetTargetProperty(pulse, L"Opacity");
            element.Tag(sb);
            sb.Begin();
        }
        catch (...)
        {
        }
    }

    void WorkspaceSidebar::_ThinkingIndicator_Unloaded(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto sb = element.Tag().try_as<Storyboard>())
            {
                sb.Stop();
            }
            element.Tag(nullptr);
            element.Opacity(1.0);
        }
    }

    void WorkspaceSidebar::_Resize_DragDelta(const IInspectable&, const Controls::Primitives::DragDeltaEventArgs& args)
    {
        if (IsEffectivelyExpanded())
        {
            ExpandedWidth(_expandedWidth + args.HorizontalChange());
        }
    }

    void WorkspaceSidebar::_Resize_PreviewKeyDown(const IInspectable&, const Input::KeyRoutedEventArgs& args)
    {
        switch (args.OriginalKey())
        {
        case Windows::System::VirtualKey::Left:
            ExpandedWidth(_expandedWidth - 8.0);
            break;
        case Windows::System::VirtualKey::Right:
            ExpandedWidth(_expandedWidth + 8.0);
            break;
        case Windows::System::VirtualKey::Home:
            ExpandedWidth(MinimumExpandedWidth);
            break;
        case Windows::System::VirtualKey::End:
            ExpandedWidth(MaximumExpandedWidth);
            break;
        default:
            return;
        }
        args.Handled(true);
    }

    void WorkspaceSidebar::_SelectRelativeRow(const int32_t delta)
    {
        const auto count = gsl::narrow_cast<int32_t>(_treeRows.Size());
        if (count == 0)
        {
            return;
        }
        auto current = WorkspaceList().SelectedIndex();
        if (current < 0)
        {
            current = 0;
        }
        const auto next = (current + delta + count) % count;
        const auto row = _treeRows.GetAt(gsl::narrow_cast<uint32_t>(next));
        WorkspaceList().SelectedIndex(next);
        if (const auto container = WorkspaceList().ContainerFromIndex(next).try_as<FrameworkElement>())
        {
            container.StartBringIntoView();
        }
        ActivateRowRequested.raise(*this, row);
    }

    void WorkspaceSidebar::_WorkspaceList_KeyDown(const IInspectable&, const Input::KeyRoutedEventArgs& args)
    {
        if (_inlineRename.Active)
        {
            return;
        }
        const auto row = WorkspaceList().SelectedItem().try_as<TerminalApp::WorkspaceSidebarRow>();
        if (!row)
        {
            return;
        }

        switch (args.OriginalKey())
        {
        case Windows::System::VirtualKey::J:
            _SelectRelativeRow(1);
            break;
        case Windows::System::VirtualKey::K:
            _SelectRelativeRow(-1);
            break;
        case Windows::System::VirtualKey::Left:
            if (row.Workspace())
            {
                const auto wsId = row.Workspace().WorkspaceId();
                if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace && !row.IsCollapsed())
                {
                    _treeModel.SetWorkspaceCollapsed(wsId, true);
                    RefreshTree();
                }
                else if (row.Kind() != TerminalApp::WorkspaceSidebarRowKind::Workspace)
                {
                    for (uint32_t i = 0; i < _treeRows.Size(); ++i)
                    {
                        const auto candidate = _treeRows.GetAt(i);
                        if (candidate.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace &&
                            candidate.Workspace() &&
                            candidate.Workspace().WorkspaceId() == wsId)
                        {
                            WorkspaceList().SelectedIndex(gsl::narrow_cast<int32_t>(i));
                            break;
                        }
                    }
                }
            }
            break;
        case Windows::System::VirtualKey::Right:
            if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace && row.Workspace())
            {
                const auto wsId = row.Workspace().WorkspaceId();
                if (row.IsCollapsed())
                {
                    _treeModel.SetWorkspaceCollapsed(wsId, false);
                    RefreshTree();
                }
                else
                {
                    _SelectRelativeRow(1);
                }
            }
            break;
        case Windows::System::VirtualKey::Enter:
            ActivateRowRequested.raise(*this, row);
            break;
        case Windows::System::VirtualKey::F2:
            if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface && row.Surface())
            {
                RenameSurfaceRequested.raise(*this, row.Surface());
            }
            else if (row.Workspace())
            {
                RenameRequested.raise(*this, row.Workspace());
            }
            break;
        case Windows::System::VirtualKey::Delete:
            if (row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface && row.Surface())
            {
                CloseSurfaceRequested.raise(*this, row.Surface());
            }
            else if (row.Workspace())
            {
                CloseRequested.raise(*this, row.Workspace());
            }
            break;
        default:
            return;
        }
        args.Handled(true);
    }

    void WorkspaceSidebar::_WorkspaceList_ItemClick(const IInspectable&, const ItemClickEventArgs& args)
    {
        if (const auto row = args.ClickedItem().try_as<TerminalApp::WorkspaceSidebarRow>())
        {
            if (_inlineRename.Active)
            {
                if (_IsInlineRenamingRow(row))
                {
                    return;
                }
                CommitInlineRename(false);
            }
            if (!_treeModel.FlatWorkspaceMode() &&
                row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace &&
                row.Workspace() &&
                row.Workspace().IsSelected())
            {
                ToggleWorkspaceCollapsed(row.Workspace().WorkspaceId());
                return;
            }
            ActivateRowRequested.raise(*this, row);
        }
    }

    void WorkspaceSidebar::_WorkspaceList_DragItemsStarting(const IInspectable&, const DragItemsStartingEventArgs& args)
    {
        _dragRow = nullptr;
        if (_inlineRename.Active || args.Items().Size() != 1)
        {
            args.Cancel(true);
            return;
        }

        const auto row = args.Items().GetAt(0).try_as<TerminalApp::WorkspaceSidebarRow>();
        if (!row || row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Pane)
        {
            args.Cancel(true);
            return;
        }

        _dragRow = row;
        args.Data().RequestedOperation(DataPackageOperation::Move);
    }

    void WorkspaceSidebar::_WorkspaceList_DragItemsCompleted(const IInspectable&, const DragItemsCompletedEventArgs&)
    {
        _dragRow = nullptr;
    }

    void WorkspaceSidebar::_TreeRow_DragOver(const IInspectable& sender, const DragEventArgs& args)
    {
        if (!_dragRow)
        {
            return;
        }
        const auto targetRow = _RowFromSender(sender);
        if (!targetRow || !targetRow.Workspace())
        {
            return;
        }

        if (_dragRow.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace)
        {
            if (_dragRow.Workspace() && _dragRow.Workspace() != targetRow.Workspace())
            {
                args.AcceptedOperation(DataPackageOperation::Move);
                args.Handled(true);
            }
        }
        else if (_dragRow.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface)
        {
            if (_dragRow.Surface() && _dragRow.Surface() != targetRow.Surface())
            {
                args.AcceptedOperation(DataPackageOperation::Move);
                args.Handled(true);
            }
        }
    }

    void WorkspaceSidebar::_TreeRow_Drop(const IInspectable& sender, const DragEventArgs& args)
    {
        const auto dragRow = std::exchange(_dragRow, nullptr);
        if (!dragRow || !_workspaces)
        {
            return;
        }
        const auto targetRow = _RowFromSender(sender);
        if (!targetRow || !targetRow.Workspace())
        {
            return;
        }

        if (dragRow.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace && dragRow.Workspace())
        {
            uint32_t targetIndex{};
            if (_workspaces.IndexOf(targetRow.Workspace(), targetIndex))
            {
                ReorderWorkspaceRequested.raise(dragRow.Workspace(), targetIndex);
                args.Handled(true);
            }
        }
        else if (dragRow.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface && dragRow.Surface())
        {
            std::optional<uint32_t> targetSurfaceIndex;
            if (targetRow.Surface())
            {
                uint32_t idx{};
                if (targetRow.Workspace().Surfaces().IndexOf(targetRow.Surface(), idx))
                {
                    targetSurfaceIndex = idx;
                }
            }
            _treeModel.SetWorkspaceCollapsed(targetRow.Workspace().WorkspaceId(), false);
            MoveSurfaceRequested.raise(dragRow.Surface(), targetRow.Workspace(), targetSurfaceIndex);
            args.Handled(true);
        }
    }

    void WorkspaceSidebar::_SetWorkspaceItemHoverVisibility(const IInspectable& sender, const Windows::UI::Xaml::Visibility visibility) const
    {
        if (const auto itemRoot = sender.try_as<FrameworkElement>())
        {
            if (const auto actions = itemRoot.FindName(L"WorkspaceRowHoverActions").try_as<UIElement>())
            {
                actions.Visibility(visibility);
            }
            if (const auto countBadge = itemRoot.FindName(L"WorkspaceRowCountBadge").try_as<UIElement>())
            {
                countBadge.Visibility(visibility == Windows::UI::Xaml::Visibility::Visible ? Windows::UI::Xaml::Visibility::Collapsed : Windows::UI::Xaml::Visibility::Visible);
            }
        }
    }

    void WorkspaceSidebar::_SetSurfaceItemHoverVisibility(const IInspectable& sender, const Windows::UI::Xaml::Visibility visibility) const
    {
        if (const auto itemRoot = sender.try_as<FrameworkElement>())
        {
            if (const auto closeBtn = itemRoot.FindName(L"SurfaceRowCloseButton").try_as<UIElement>())
            {
                closeBtn.Visibility(visibility);
            }
        }
    }

    void WorkspaceSidebar::_WorkspaceItem_PointerEntered(const IInspectable& sender, const Input::PointerRoutedEventArgs&)
    {
        if (_inlineRename.Active && _IsInlineRenamingRow(_RowFromSender(sender)))
        {
            return;
        }
        _SetWorkspaceItemHoverVisibility(sender, Visibility::Visible);
    }

    void WorkspaceSidebar::_WorkspaceItem_PointerExited(const IInspectable& sender, const Input::PointerRoutedEventArgs& args)
    {
        if (const auto itemRoot = sender.try_as<FrameworkElement>())
        {
            const auto position = args.GetCurrentPoint(itemRoot).Position();
            if (position.X < 0.0 || position.Y < 0.0 ||
                position.X > itemRoot.ActualWidth() || position.Y > itemRoot.ActualHeight())
            {
                _SetWorkspaceItemHoverVisibility(sender, Visibility::Collapsed);
            }
        }
    }

    void WorkspaceSidebar::_WorkspaceItemCloseButton_PointerExited(const IInspectable& sender, const Input::PointerRoutedEventArgs& args)
    {
        if (auto current = sender.try_as<FrameworkElement>())
        {
            for (int depth = 0; depth < 8 && current; ++depth)
            {
                if (current.Tag().try_as<TerminalApp::WorkspaceSidebarRow>())
                {
                    const auto position = args.GetCurrentPoint(current).Position();
                    if (position.X < 0.0 || position.Y < 0.0 ||
                        position.X > current.ActualWidth() || position.Y > current.ActualHeight())
                    {
                        _SetWorkspaceItemHoverVisibility(current, Visibility::Collapsed);
                    }
                    break;
                }
                current = current.Parent().try_as<FrameworkElement>();
            }
        }
    }

    void WorkspaceSidebar::_SurfaceItem_PointerEntered(const IInspectable& sender, const Input::PointerRoutedEventArgs&)
    {
        if (_inlineRename.Active && _IsInlineRenamingRow(_RowFromSender(sender)))
        {
            return;
        }
        _SetSurfaceItemHoverVisibility(sender, Visibility::Visible);
    }

    void WorkspaceSidebar::_SurfaceItem_PointerExited(const IInspectable& sender, const Input::PointerRoutedEventArgs& args)
    {
        if (const auto itemRoot = sender.try_as<FrameworkElement>())
        {
            const auto position = args.GetCurrentPoint(itemRoot).Position();
            if (position.X < 0.0 || position.Y < 0.0 ||
                position.X > itemRoot.ActualWidth() || position.Y > itemRoot.ActualHeight())
            {
                _SetSurfaceItemHoverVisibility(sender, Visibility::Collapsed);
            }
        }
    }

}
