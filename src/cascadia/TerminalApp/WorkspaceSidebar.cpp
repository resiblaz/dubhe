// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebar.h"
#include "AgyQuota.h"
#include "WorkspaceItemViewModel.h"
#include "Tab.h"
#include "Pane.h"

#include <robuffer.h>
#include <shellapi.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>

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
        constexpr uint32_t MaximumNotificationHistory{ 1000 };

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

        winrt::hstring _trimWhitespace(const winrt::hstring& text)
        {
            const std::wstring_view view{ text };
            const auto first = view.find_first_not_of(L" \t\r\n");
            if (first == std::wstring_view::npos)
            {
                return {};
            }
            const auto last = view.find_last_not_of(L" \t\r\n");
            return winrt::hstring{ view.substr(first, last - first + 1) };
        }

        FrameworkElement _findNamedDescendant(const DependencyObject& root, const std::wstring_view name)
        {
            if (!root)
            {
                return nullptr;
            }
            if (const auto element = root.try_as<FrameworkElement>(); element && element.Name() == name)
            {
                return element;
            }
            const auto count = VisualTreeHelper::GetChildrenCount(root);
            for (int32_t i = 0; i < count; ++i)
            {
                if (const auto found = _findNamedDescendant(VisualTreeHelper::GetChild(root, i), name))
                {
                    return found;
                }
            }
            return nullptr;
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
        if (_workspaces)
        {
            for (const auto& ws : _workspaces)
            {
                if (ws && ws.IsSelected())
                {
                    _treeModel.SetSelectedWorkspace(ws.WorkspaceId());
                    break;
                }
            }
        }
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
                rowData.PlainTerminalCountText = node.PlainTerminalCount > 0 ? winrt::to_hstring(node.PlainTerminalCount) : winrt::hstring{};
                const bool hasAiAgents = (node.AgyCount + node.ClaudeCount + node.CodexCount) > 0;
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

    void WorkspaceSidebar::_SyncNotificationHistoryList()
    {
        std::vector<TerminalApp::WorkspaceNotification> history;

        auto collectFromIterable = [&](const Windows::Foundation::Collections::IIterable<IInspectable>& workspaces) {
            for (const auto& value : workspaces)
            {
                if (const auto item = value.try_as<TerminalApp::WorkspaceItemViewModel>())
                {
                    for (const auto& notification : item.Notifications())
                    {
                        history.emplace_back(notification);
                    }
                }
            }
        };

        bool collectedFromListSource = false;
        if (const auto listSource = WorkspaceList().ItemsSource().try_as<Windows::Foundation::Collections::IIterable<IInspectable>>())
        {
            for (const auto& value : listSource)
            {
                if (value.try_as<TerminalApp::WorkspaceItemViewModel>())
                {
                    collectedFromListSource = true;
                }
                break;
            }
            if (collectedFromListSource)
            {
                collectFromIterable(listSource);
            }
        }

        if (!collectedFromListSource && _workspaces)
        {
            for (const auto& item : _workspaces)
            {
                if (item)
                {
                    for (const auto& notification : item.Notifications())
                    {
                        history.emplace_back(notification);
                    }
                }
            }
        }

        std::sort(history.begin(), history.end(), [](const auto& left, const auto& right) {
            return left.Timestamp() > right.Timestamp();
        });
        if (history.size() > MaximumNotificationHistory)
        {
            history.erase(history.begin() + MaximumNotificationHistory, history.end());
        }

        _notificationHistory.ReplaceAll({ history.data(), gsl::narrow_cast<uint32_t>(history.size()) });
        _notificationHistoryDirty = false;
    }

    void WorkspaceSidebar::RefreshNotifications()
    {
        uint32_t unreadCount = 0;
        bool hasHistory = false;

        bool countedFromListSource = false;
        if (const auto listSource = WorkspaceList().ItemsSource().try_as<Windows::Foundation::Collections::IIterable<IInspectable>>())
        {
            for (const auto& value : listSource)
            {
                if (const auto item = value.try_as<TerminalApp::WorkspaceItemViewModel>())
                {
                    countedFromListSource = true;
                    unreadCount += item.UnreadCount();
                    if (!hasHistory && item.Notifications().Size() > 0)
                    {
                        hasHistory = true;
                    }
                }
                else
                {
                    break;
                }
            }
        }

        if (!countedFromListSource && _workspaces)
        {
            for (const auto& item : _workspaces)
            {
                if (item)
                {
                    unreadCount += item.UnreadCount();
                    if (!hasHistory && item.Notifications().Size() > 0)
                    {
                        hasHistory = true;
                    }
                }
            }
        }

        _notificationHistoryDirty = true;
        if (_notificationCenterOpen)
        {
            _SyncNotificationHistoryList();
        }

        const bool summaryChanged = !_lastUnreadNotificationCount.has_value() ||
                                    *_lastUnreadNotificationCount != unreadCount ||
                                    !_lastHasNotificationHistory.has_value() ||
                                    *_lastHasNotificationHistory != hasHistory;
        if (!summaryChanged)
        {
            return;
        }
        _lastUnreadNotificationCount = unreadCount;
        _lastHasNotificationHistory = hasHistory;

        NotificationCenterBadgeText().Text(unreadCount == 0 ? winrt::hstring{} : winrt::to_hstring(unreadCount));
        NotificationCenterBadge().Visibility(unreadCount == 0 ? Visibility::Collapsed : Visibility::Visible);
        NotificationHistoryList().Visibility(hasHistory ? Visibility::Visible : Visibility::Collapsed);
        NotificationCenterEmptyState().Visibility(hasHistory ? Visibility::Collapsed : Visibility::Visible);
        MarkAllNotificationsReadButton().IsEnabled(unreadCount > 0);
        ClearAllNotificationHistoryButton().IsEnabled(hasHistory);

        const auto automationName = unreadCount == 0 ?
                                        RS_(L"WorkspaceSidebar_NotificationCenterAutomationName") :
                                        winrt::hstring{ RS_fmt(L"WorkspaceSidebar_NotificationCenterUnreadAutomationName", unreadCount) };
        Automation::AutomationProperties::SetName(NotificationCenterButton(), automationName);

        if (_workspaces)
        {
            _ScheduleRefreshTreeThrottled();
        }
    }

    void WorkspaceSidebar::OpenNotificationCenter(const FrameworkElement& target)
    {
        _notificationCenterOpen = true;
        RefreshNotifications();
        if (_notificationHistoryDirty)
        {
            _SyncNotificationHistoryList();
        }
        NotificationCenterFlyout().ShowAt(target);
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
        if (const auto headerButton = SidebarUsageButton())
        {
            headerButton.Visibility(visibility);
            headerButton.IsEnabled(_usageEntryVisible);
            headerButton.IsTabStop(_usageEntryVisible);
        }
        if (const auto footerButton = SidebarFooterUsageButton())
        {
            footerButton.Visibility(visibility);
            footerButton.IsEnabled(_usageEntryVisible);
        }
    }

    void WorkspaceSidebar::UpdateUsageFooterSummary(const winrt::hstring& text)
    {
        if (!_layoutElementsReady)
        {
            return;
        }
        SidebarFooterUsageText().Text(text.empty() ? RS_(L"WorkspaceSidebar_UsageFooterDefault") : text);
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

    void WorkspaceSidebar::_Chevron_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ToggleWorkspaceCollapsed(item.WorkspaceId());
        }
    }

    void WorkspaceSidebar::_AddSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            _treeModel.SetWorkspaceCollapsed(item.WorkspaceId(), false);
            NewSurfaceRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_OpenDirectory_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            const auto dir = item.WorkingDirectory();
            if (!dir.empty())
            {
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        }
    }

    void WorkspaceSidebar::_CopyPath_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            const auto dir = item.WorkingDirectory();
            if (!dir.empty())
            {
                DataPackage dataPackage{};
                dataPackage.SetText(dir);
                Clipboard::SetContent(dataPackage);
                Clipboard::Flush();
            }
        }
    }

    void WorkspaceSidebar::_CloseSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            CloseSurfaceRequested.raise(*this, surface);
        }
    }

    void WorkspaceSidebar::_RenameSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            RenameSurfaceRequested.raise(*this, surface);
        }
    }

    void WorkspaceSidebar::_WorkspaceTitle_DoubleTapped(const IInspectable& sender, const Input::DoubleTappedRoutedEventArgs& args)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            args.Handled(true);
            RenameRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_SurfaceTitle_DoubleTapped(const IInspectable& sender, const Input::DoubleTappedRoutedEventArgs& args)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            args.Handled(true);
            RenameSurfaceRequested.raise(*this, surface);
        }
    }

    bool WorkspaceSidebar::IsInlineRenaming() const noexcept
    {
        return _inlineRename.Active;
    }

    Controls::TextBox WorkspaceSidebar::ActiveInlineRenameTextBox() const noexcept
    {
        return _inlineRename.Active ? _inlineRename.TextBox : nullptr;
    }

    bool WorkspaceSidebar::_IsInlineRenamingRow(const TerminalApp::WorkspaceSidebarRow& row) const noexcept
    {
        if (!_inlineRename.Active || !row || row.Kind() != _inlineRename.Kind)
        {
            return false;
        }
        if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Workspace)
        {
            return row.Workspace() && _inlineRename.Workspace &&
                   row.Workspace().WorkspaceId() == _inlineRename.Workspace.WorkspaceId();
        }
        if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Surface)
        {
            return row.Surface() && _inlineRename.Surface && row.Surface() == _inlineRename.Surface;
        }
        return false;
    }

    void WorkspaceSidebar::_ValidateInlineRenameTarget()
    {
        if (!_inlineRename.Active)
        {
            return;
        }
        for (uint32_t i = 0; i < _treeRows.Size(); ++i)
        {
            if (_IsInlineRenamingRow(_treeRows.GetAt(i)))
            {
                return;
            }
        }
        CancelInlineRename(false);
    }

    bool WorkspaceSidebar::BeginRenameWorkspace(const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return false;
        }
        if (_inlineRename.Active)
        {
            if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Workspace &&
                _inlineRename.Workspace &&
                _inlineRename.Workspace.WorkspaceId() == item.WorkspaceId())
            {
                if (_inlineRename.TextBox)
                {
                    _inlineRename.TextBox.Focus(FocusState::Programmatic);
                    _inlineRename.TextBox.SelectAll();
                }
                return true;
            }
            CommitInlineRename(false);
        }
        if (!_layoutElementsReady || Visibility() != Visibility::Visible || _isWindowNarrow)
        {
            return false;
        }
        if (!_isExpanded)
        {
            IsExpanded(true);
        }

        const auto findRow = [&]() -> std::pair<TerminalApp::WorkspaceSidebarRow, uint32_t> {
            for (uint32_t i = 0; i < _treeRows.Size(); ++i)
            {
                const auto row = _treeRows.GetAt(i);
                if (row &&
                    row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace &&
                    row.Workspace() &&
                    row.Workspace().WorkspaceId() == item.WorkspaceId())
                {
                    return { row, i };
                }
            }
            return { nullptr, 0 };
        };

        auto [row, rowIndex] = findRow();
        if (!row)
        {
            RefreshTree();
            std::tie(row, rowIndex) = findRow();
        }
        if (!row)
        {
            return false;
        }
        return _BeginInlineRenameRow(row, rowIndex, item.Title());
    }

    bool WorkspaceSidebar::BeginRenameSurface(const TerminalApp::Tab& surface)
    {
        if (!surface)
        {
            return false;
        }
        if (_inlineRename.Active)
        {
            if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Surface &&
                _inlineRename.Surface &&
                _inlineRename.Surface == surface)
            {
                if (_inlineRename.TextBox)
                {
                    _inlineRename.TextBox.Focus(FocusState::Programmatic);
                    _inlineRename.TextBox.SelectAll();
                }
                return true;
            }
            CommitInlineRename(false);
        }
        if (!_layoutElementsReady || Visibility() != Visibility::Visible || _isWindowNarrow)
        {
            return false;
        }
        if (!_isExpanded)
        {
            IsExpanded(true);
        }

        const auto findRow = [&]() -> std::pair<TerminalApp::WorkspaceSidebarRow, uint32_t> {
            for (uint32_t i = 0; i < _treeRows.Size(); ++i)
            {
                const auto row = _treeRows.GetAt(i);
                if (row &&
                    row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface &&
                    row.Surface() == surface)
                {
                    return { row, i };
                }
            }
            return { nullptr, 0 };
        };

        auto [row, rowIndex] = findRow();
        if (!row && !_treeModel.FlatWorkspaceMode() && _workspaces)
        {
            for (const auto& ws : _workspaces)
            {
                uint32_t surfaceIdx{};
                if (ws && ws.Surfaces() && ws.Surfaces().IndexOf(surface, surfaceIdx))
                {
                    _treeModel.SetWorkspaceCollapsed(ws.WorkspaceId(), false);
                    RefreshTree();
                    std::tie(row, rowIndex) = findRow();
                    break;
                }
            }
        }
        if (!row)
        {
            return false;
        }
        return _BeginInlineRenameRow(row, rowIndex, surface.Title());
    }

    bool WorkspaceSidebar::_BeginInlineRenameRow(const TerminalApp::WorkspaceSidebarRow& row,
                                                 const uint32_t rowIndex,
                                                 const winrt::hstring& initialText)
    {
        const auto list = WorkspaceList();
        if (!list)
        {
            return false;
        }

        UpdateLayout();
        list.ScrollIntoView(row);
        list.UpdateLayout();

        auto container = list.ContainerFromItem(row).try_as<ListViewItem>();
        if (!container)
        {
            container = list.ContainerFromIndex(gsl::narrow_cast<int32_t>(rowIndex)).try_as<ListViewItem>();
        }
        if (!container)
        {
            return false;
        }

        const bool isWorkspace = row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace;
        const auto titleName = isWorkspace ? std::wstring_view{ L"WorkspaceRowTitleText" } : std::wstring_view{ L"SurfaceRowTitleText" };
        const auto textBoxName = isWorkspace ? std::wstring_view{ L"WorkspaceRowRenameTextBox" } : std::wstring_view{ L"SurfaceRowRenameTextBox" };
        const auto templateRoot = container.ContentTemplateRoot();
        const auto searchRoot = templateRoot ? templateRoot.as<DependencyObject>() : container.as<DependencyObject>();

        const auto titleElement = _findNamedDescendant(searchRoot, titleName);
        const auto textBoxElement = _findNamedDescendant(searchRoot, textBoxName);
        const auto textBox = textBoxElement ? textBoxElement.try_as<Controls::TextBox>() : nullptr;
        if (!titleElement || !textBox)
        {
            return false;
        }

        if (isWorkspace)
        {
            _SetWorkspaceItemHoverVisibility(templateRoot, Visibility::Collapsed);
        }
        else
        {
            _SetSurfaceItemHoverVisibility(templateRoot, Visibility::Collapsed);
        }

        _inlineRename.Active = true;
        _inlineRename.PressedEnter = false;
        _inlineRename.AwaitingInitialFocus = true;
        _inlineRename.RestoredCanDragItems = list.CanDragItems();
        ++_inlineRename.Generation;
        _inlineRename.Kind = row.Kind();
        _inlineRename.Workspace = row.Workspace();
        _inlineRename.Surface = row.Surface();
        _inlineRename.InitialText = initialText;
        _inlineRename.TitleElement = titleElement;
        _inlineRename.TextBox = textBox;

        list.CanDragItems(false);

        textBox.PlaceholderText(isWorkspace ? RS_(L"WorkspaceSidebar_RenameDialogPlaceholder") :
                                              RS_(L"WorkspaceSidebar_RenameSurfaceDialogPlaceholder"));
        Automation::AutomationProperties::SetName(textBox,
                                                  isWorkspace ? RS_(L"WorkspaceSidebar_RenameDialogTitle") :
                                                                RS_(L"WorkspaceSidebar_RenameSurfaceDialogTitle"));
        textBox.Text(initialText);

        titleElement.Visibility(Visibility::Collapsed);
        textBox.Visibility(Visibility::Visible);
        textBox.Focus(FocusState::Programmatic);
        textBox.SelectAll();

        // Re-assert focus on a low-priority tick so ContextMenu/MenuFlyout dismissal or
        // double-click PointerReleased cannot steal focus back to the underlying ListViewItem.
        if (const auto dispatcher = Dispatcher())
        {
            const auto weakThis = get_weak();
            const auto generation = _inlineRename.Generation;
            dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Low, [weakThis, generation]() {
                if (const auto self = weakThis.get();
                    self && self->_inlineRename.Active && self->_inlineRename.Generation == generation)
                {
                    self->_inlineRename.AwaitingInitialFocus = false;
                    if (const auto box = self->_inlineRename.TextBox; box && box.FocusState() == FocusState::Unfocused)
                    {
                        box.Focus(FocusState::Programmatic);
                        if (box.Text() == self->_inlineRename.InitialText)
                        {
                            box.SelectAll();
                        }
                    }
                }
            });
        }
        else
        {
            _inlineRename.AwaitingInitialFocus = false;
        }

        return true;
    }

    void WorkspaceSidebar::CommitInlineRename(const bool restoreFocus)
    {
        _EndInlineRename(true, restoreFocus);
    }

    void WorkspaceSidebar::CancelInlineRename(const bool restoreFocus)
    {
        _EndInlineRename(false, restoreFocus);
    }

    void WorkspaceSidebar::_EndInlineRename(const bool commit, const bool restoreFocus)
    {
        if (!_inlineRename.Active)
        {
            return;
        }

        auto state = std::exchange(_inlineRename, InlineRenameState{});
        _inlineRename.Generation = state.Generation + 1;

        winrt::hstring committedText;
        if (state.TextBox)
        {
            committedText = state.TextBox.Text();
            state.TextBox.Visibility(Visibility::Collapsed);
        }
        if (state.TitleElement)
        {
            state.TitleElement.Visibility(Visibility::Visible);
        }
        if (_layoutElementsReady)
        {
            WorkspaceList().CanDragItems(state.RestoredCanDragItems);
        }

        if (commit)
        {
            const auto trimmed = _trimWhitespace(committedText);
            if (trimmed != _trimWhitespace(state.InitialText))
            {
                if (state.Kind == TerminalApp::WorkspaceSidebarRowKind::Workspace && state.Workspace)
                {
                    WorkspaceRenameCommitted.raise(state.Workspace, trimmed);
                }
                else if (state.Kind == TerminalApp::WorkspaceSidebarRowKind::Surface && state.Surface)
                {
                    SurfaceRenameCommitted.raise(state.Surface, trimmed);
                }
            }
        }

        if (restoreFocus)
        {
            InlineRenameEnded.raise();
        }
    }

    void WorkspaceSidebar::_InlineRenameTextBox_DoubleTapped(const IInspectable&, const Input::DoubleTappedRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void WorkspaceSidebar::_InlineRenameTextBox_KeyDown(const IInspectable& sender, const Input::KeyRoutedEventArgs& args)
    {
        if (!_inlineRename.Active || sender.try_as<Controls::TextBox>() != _inlineRename.TextBox)
        {
            return;
        }
        _inlineRename.AwaitingInitialFocus = false;
        // Use Key() rather than OriginalKey() so active IME compositions (VirtualKey::ProcessKey)
        // commit/cancel cleanly without prematurely submitting or dismissing the inline editor.
        switch (args.Key())
        {
        case Windows::System::VirtualKey::Enter:
            _inlineRename.PressedEnter = true;
            args.Handled(true);
            break;
        case Windows::System::VirtualKey::Escape:
            args.Handled(true);
            CancelInlineRename(true);
            break;
        case Windows::System::VirtualKey::Left:
        case Windows::System::VirtualKey::Right:
        case Windows::System::VirtualKey::Up:
        case Windows::System::VirtualKey::Down:
        case Windows::System::VirtualKey::Home:
        case Windows::System::VirtualKey::End:
        case Windows::System::VirtualKey::Delete:
            args.Handled(true);
            break;
        default:
            break;
        }
    }

    void WorkspaceSidebar::_InlineRenameTextBox_KeyUp(const IInspectable& sender, const Input::KeyRoutedEventArgs& args)
    {
        if (!_inlineRename.Active || sender.try_as<Controls::TextBox>() != _inlineRename.TextBox)
        {
            return;
        }
        if (args.Key() == Windows::System::VirtualKey::Enter && _inlineRename.PressedEnter)
        {
            _inlineRename.PressedEnter = false;
            args.Handled(true);
            CommitInlineRename(true);
        }
    }

    void WorkspaceSidebar::_InlineRenameTextBox_LostFocus(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (!_inlineRename.Active)
        {
            return;
        }
        const auto textBox = sender.try_as<Controls::TextBox>();
        if (!textBox || textBox != _inlineRename.TextBox)
        {
            return;
        }
        if (const auto flyout = textBox.ContextFlyout(); flyout && flyout.IsOpen())
        {
            return;
        }
        if (_inlineRename.AwaitingInitialFocus)
        {
            textBox.Focus(FocusState::Programmatic);
            if (textBox.Text() == _inlineRename.InitialText)
            {
                textBox.SelectAll();
            }
            return;
        }
        CommitInlineRename(false);
    }

    void WorkspaceSidebar::_SplitSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            SplitSurfaceRequested.raise(*this, surface);
        }
    }

    void WorkspaceSidebar::_Pin_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            PinRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_Close_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            CloseRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_CloseOthers_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            CloseOthersRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_Rename_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            RenameRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_SaveSnapshot_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            SaveSnapshotRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_ConfigureAgentResume_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ConfigureAgentResumeRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_ResumeAgent_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ResumeAgentRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_ClearAgentResume_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ClearAgentResumeRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_Notification_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ActivateNotificationRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_MarkNotificationsRead_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            MarkNotificationsReadRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_ClearNotificationHistory_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ClearNotificationHistoryRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_NotificationCenter_Opening(const IInspectable&, const IInspectable&)
    {
        _notificationCenterOpen = true;
        RefreshNotifications();
        if (_notificationHistoryDirty)
        {
            _SyncNotificationHistoryList();
        }
    }

    void WorkspaceSidebar::_NotificationHistory_ItemClick(const IInspectable&, const ItemClickEventArgs& args)
    {
        if (const auto notification = args.ClickedItem().try_as<TerminalApp::WorkspaceNotification>())
        {
            _ActivateNotification(notification);
        }
    }

    void WorkspaceSidebar::_NotificationHistory_KeyDown(const IInspectable&, const Input::KeyRoutedEventArgs& args)
    {
        const auto key = args.OriginalKey();
        if (key != Windows::System::VirtualKey::Enter && key != Windows::System::VirtualKey::Space)
        {
            return;
        }

        if (const auto element = args.OriginalSource().try_as<FrameworkElement>())
        {
            if (const auto notification = element.DataContext().try_as<TerminalApp::WorkspaceNotification>())
            {
                _ActivateNotification(notification);
                args.Handled(true);
            }
        }
    }

    void WorkspaceSidebar::_ActivateNotification(const TerminalApp::WorkspaceNotification& notification)
    {
        NotificationCenterFlyout().Hide();
        ActivateNotificationItemRequested.raise(*this, notification);
    }

    void WorkspaceSidebar::_MarkAllNotificationsRead_Click(const IInspectable&, const RoutedEventArgs&)
    {
        MarkAllNotificationsReadRequested.raise(*this, nullptr);
    }

    void WorkspaceSidebar::_ClearAllNotificationHistory_Click(const IInspectable&, const RoutedEventArgs&)
    {
        ClearAllNotificationHistoryRequested.raise(*this, nullptr);
    }

    void WorkspaceSidebar::_RemoteBridgeFlyout_Opening(const IInspectable&, const IInspectable&)
    {
        if (_layoutElementsReady)
        {
            RemoteBridgeCopyFeedbackText().Visibility(Visibility::Collapsed);
            _ApplyRemoteBridgeStatus(_remoteBridgeStatus, _remoteBridgeBusy);
        }
        _RefreshRemoteBridgeAsync(false);
    }

    void WorkspaceSidebar::_SidebarFooterRemote_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (!_layoutElementsReady)
        {
            return;
        }
        RemoteBridgeFlyout().ShowAt(SidebarFooterRemoteButton());
    }

    void WorkspaceSidebar::_RemoteBridgeToggle_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _ToggleRemoteBridgeAsync();
    }

    void WorkspaceSidebar::_RemoteBridgeRefresh_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _RefreshRemoteBridgeAsync(true);
    }

    void WorkspaceSidebar::_RemoteBridgeCopyUri_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (_remoteBridgeStatus.PairUri.empty())
        {
            return;
        }
        DataPackage dataPackage{};
        dataPackage.SetText(_remoteBridgeStatus.PairUri);
        Clipboard::SetContent(dataPackage);
        Clipboard::Flush();

        if (_layoutElementsReady)
        {
            RemoteBridgeCopyFeedbackText().Text(RS_(L"WorkspaceSidebar_RemoteCopied"));
            RemoteBridgeCopyFeedbackText().Visibility(Visibility::Visible);
        }
    }

    void WorkspaceSidebar::_RemoteBridgeAutoStart_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (!_layoutElementsReady)
        {
            return;
        }
        const auto checked = RemoteBridgeAutoStartCheckBox().IsChecked();
        const bool enabled = checked && checked.Value();
        WorkspaceRemoteBridge::SaveAutoStartPreference(enabled);
        if (enabled && !_remoteBridgeStatus.Running && !_remoteBridgeBusy)
        {
            _ToggleRemoteBridgeAsync();
        }
    }

    void WorkspaceSidebar::_RemoteBridgeHooks_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _ToggleRemoteHooksAsync();
    }

    void WorkspaceSidebar::_RemoteBridgeTunnel_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _ToggleRemoteTunnelAsync();
    }

    void WorkspaceSidebar::_RemoteBridgeRevokeDevice_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto btn = sender.try_as<FrameworkElement>())
        {
            if (const auto id = btn.Tag().try_as<winrt::hstring>(); id && !id->empty())
            {
                _RevokeRemoteDeviceAsync(std::wstring{ *id });
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_AutoStartRemoteBridgeAsync()
    {
        if (_remoteBridgeBusy)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                std::wstring startError;
                if (self->_remoteBridge.Start(startError, WorkspaceRemoteBridge::DefaultPort))
                {
                    for (int attempt = 0; attempt < 20; ++attempt)
                    {
                        nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                        if (nextStatus.Running)
                        {
                            break;
                        }
                        Sleep(150);
                    }
                }
                else if (!startError.empty())
                {
                    nextStatus.ErrorMessage = std::move(startError);
                }
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_ToggleRemoteHooksAsync()
    {
        if (_remoteBridgeBusy || !_remoteBridgeStatus.Running)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const bool shouldInstall = !(_remoteBridgeStatus.ClaudeHookInstalled && _remoteBridgeStatus.CodexHookInstalled);
        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.InstallHooks(shouldInstall, WorkspaceRemoteBridge::DefaultPort);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_ToggleRemoteTunnelAsync()
    {
        if (_remoteBridgeBusy || !_remoteBridgeStatus.Running)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const bool shouldEnable = !_remoteBridgeStatus.TunnelRunning;
        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.ToggleTunnel(shouldEnable, WorkspaceRemoteBridge::DefaultPort);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_RevokeRemoteDeviceAsync(std::wstring deviceId)
    {
        if (_remoteBridgeBusy || !_remoteBridgeStatus.Running || deviceId.empty())
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.RevokeDevice(deviceId, WorkspaceRemoteBridge::DefaultPort);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_RefreshRemoteBridgeAsync(const bool refreshCode)
    {
        if (_remoteBridgeBusy)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, refreshCode);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation && !self->_remoteBridgeBusy)
            {
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, self->_remoteBridgeBusy);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_ToggleRemoteBridgeAsync()
    {
        if (_remoteBridgeBusy)
        {
            co_return;
        }

        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        const bool shouldStop = _remoteBridgeStatus.Running;
        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                if (shouldStop)
                {
                    if (self->_remoteBridge.IsOwnedRunning())
                    {
                        self->_remoteBridge.Stop();
                        nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                    }
                    else
                    {
                        nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                        if (nextStatus.Running)
                        {
                            nextStatus.ErrorMessage = std::wstring{ RS_(L"WorkspaceSidebar_RemoteExternalStopHint") };
                        }
                    }
                }
                else
                {
                    std::wstring startError;
                    if (!self->_remoteBridge.Start(startError, WorkspaceRemoteBridge::DefaultPort))
                    {
                        nextStatus.ErrorMessage = std::move(startError);
                    }
                    else
                    {
                        // Poll briefly until the newly spawned Node.js sidecar opens its HTTPS listener.
                        for (int attempt = 0; attempt < 20; ++attempt)
                        {
                            nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                            if (nextStatus.Running)
                            {
                                break;
                            }
                            Sleep(150);
                        }
                        if (!nextStatus.Running && nextStatus.ErrorMessage.empty())
                        {
                            nextStatus.ErrorMessage = L"Remote Bridge started but did not respond on 127.0.0.1:47710.";
                        }
                    }
                }
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    void WorkspaceSidebar::_ApplyRemoteBridgeStatus(const RemoteBridgeStatus& status, const bool busy)
    {
        if (!_layoutElementsReady)
        {
            return;
        }

        RemoteBridgeRunningDot().Visibility(status.Running ? Visibility::Visible : Visibility::Collapsed);
        SidebarFooterRemoteDot().Opacity(status.Running ? 1.0 : 0.35);
        if (const auto bg = status.Running ?
                                Resources().TryLookup(box_value(L"WorkspaceFooterRemoteBgBrush")).try_as<Brush>() :
                                Brush{ SolidColorBrush{ Windows::UI::Colors::Transparent() } })
        {
            SidebarFooterRemotePill().Background(bg);
        }
        if (const auto fg = status.Running ?
                                Resources().TryLookup(box_value(L"WorkspaceFooterRemoteFgBrush")).try_as<Brush>() :
                                Application::Current().Resources().TryLookup(box_value(L"WorkspaceChromeTextTertiaryBrush")).try_as<Brush>())
        {
            SidebarFooterRemoteText().Foreground(fg);
        }
        if (status.Running)
        {
            SidebarFooterRemoteText().Text(
                status.PairedDeviceCount > 0 ?
                    winrt::hstring{ L"Remote \u00B7 " + std::to_wstring(status.PairedDeviceCount) } :
                    winrt::hstring{ L"Remote" });
        }
        else
        {
            SidebarFooterRemoteText().Text(L"Remote Off");
        }
        SidebarFooterTunnelBadge().Visibility(
            status.Running && status.TunnelRunning && !status.TunnelPublicUrl.empty() ?
                Visibility::Visible :
                Visibility::Collapsed);
        RemoteBridgeToggleButton().IsEnabled(!busy);
        RemoteBridgeRefreshButton().IsEnabled(!busy && status.Running);

        if (busy)
        {
            RemoteBridgeStatusText().Text(RS_(L"WorkspaceSidebar_RemoteStarting"));
            RemoteBridgeToggleButton().Content(box_value(status.Running ? RS_(L"WorkspaceSidebar_RemoteStop") : RS_(L"WorkspaceSidebar_RemoteStart")));
        }
        else if (status.Running)
        {
            RemoteBridgeStatusText().Text(RS_(L"WorkspaceSidebar_RemoteRunning"));
            RemoteBridgeToggleButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteStop")));
        }
        else
        {
            RemoteBridgeStatusText().Text(RS_(L"WorkspaceSidebar_RemoteStopped"));
            RemoteBridgeToggleButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteStart")));
        }

        RemoteBridgeRunningPanel().Visibility(status.Running ? Visibility::Visible : Visibility::Collapsed);
        RemoteBridgeStoppedPanel().Visibility(status.Running ? Visibility::Collapsed : Visibility::Visible);

        if (status.Running)
        {
            RemoteBridgeCodeText().Text(status.PairingCode);
            RemoteBridgeLanUrlText().Text(status.LanUrl);
            RemoteBridgeRemoteUrlText().Text(status.RemoteUrl.empty() ? RS_(L"WorkspaceSidebar_RemoteNoIpv6") : winrt::hstring{ status.RemoteUrl });

            // Render crisp QR code bitmap when matrix changes.
            if (status.QrSize >= 21 && status.QrModules.size() == static_cast<size_t>(status.QrSize) * status.QrSize)
            {
                if (_renderedQrKey != status.QrModules)
                {
                    constexpr uint32_t quiet = 2;
                    const uint32_t totalModules = status.QrSize + quiet * 2;
                    const uint32_t scale = std::max<uint32_t>(3u, 168u / totalModules);
                    const uint32_t dim = totalModules * scale;

                    Windows::UI::Xaml::Media::Imaging::WriteableBitmap bitmap{ gsl::narrow_cast<int32_t>(dim), gsl::narrow_cast<int32_t>(dim) };
                    auto pixelBuffer = bitmap.PixelBuffer();
                    if (const auto byteAccess = pixelBuffer.try_as<::Windows::Storage::Streams::IBufferByteAccess>())
                    {
                        uint8_t* bytes = nullptr;
                        if (SUCCEEDED(byteAccess->Buffer(&bytes)) && bytes != nullptr)
                        {
                            // Fill white background (BGRA = FF FF FF FF).
                            std::memset(bytes, 0xFF, static_cast<size_t>(dim) * dim * 4);
                            for (uint32_t r = 0; r < status.QrSize; ++r)
                            {
                                for (uint32_t c = 0; c < status.QrSize; ++c)
                                {
                                    if (status.QrModules[static_cast<size_t>(r) * status.QrSize + c] != '1')
                                    {
                                        continue;
                                    }
                                    const uint32_t y0 = (r + quiet) * scale;
                                    const uint32_t x0 = (c + quiet) * scale;
                                    for (uint32_t dy = 0; dy < scale; ++dy)
                                    {
                                        uint8_t* rowPtr = bytes + (static_cast<size_t>(y0 + dy) * dim + x0) * 4;
                                        for (uint32_t dx = 0; dx < scale; ++dx)
                                        {
                                            rowPtr[dx * 4 + 0] = 0x00;
                                            rowPtr[dx * 4 + 1] = 0x00;
                                            rowPtr[dx * 4 + 2] = 0x00;
                                            rowPtr[dx * 4 + 3] = 0xFF;
                                        }
                                    }
                                }
                            }
                            bitmap.Invalidate();
                            RemoteBridgeQrImage().Source(bitmap);
                            _renderedQrKey = status.QrModules;
                        }
                    }
                }
            }

            if (!status.CertFingerprint.empty())
            {
                const auto preview = status.CertFingerprint.size() > 24 ?
                                         status.CertFingerprint.substr(0, 24) + L"…" :
                                         status.CertFingerprint;
                RemoteBridgeTlsFingerprintText().Text(preview);
                ToolTipService::SetToolTip(RemoteBridgeTlsFingerprintText(), box_value(status.CertFingerprint));
                RemoteBridgeTlsFingerprintText().Visibility(Visibility::Visible);
            }
            else
            {
                RemoteBridgeTlsFingerprintText().Text(L"HTTP (TLS disabled)");
                ToolTipService::SetToolTip(RemoteBridgeTlsFingerprintText(), nullptr);
                RemoteBridgeTlsFingerprintText().Visibility(Visibility::Visible);
            }

            // Hooks status & one-click button
            const bool allHooks = status.ClaudeHookInstalled && status.CodexHookInstalled;
            RemoteBridgeHooksStatusText().Text(
                allHooks ? RS_(L"WorkspaceSidebar_RemoteHooksStatusReady") :
                           winrt::hstring{ RS_fmt(L"WorkspaceSidebar_RemoteHooksStatusPartial",
                                                  status.ClaudeHookInstalled ? L"✓" : L"–",
                                                  status.CodexHookInstalled ? L"✓" : L"–") });
            RemoteBridgeHooksButton().Content(box_value(allHooks ? RS_(L"WorkspaceSidebar_RemoteHooksUninstall") : RS_(L"WorkspaceSidebar_RemoteHooksInstall")));
            RemoteBridgeHooksButton().IsEnabled(!busy);

            // Public Quick Tunnel status & toggle
            if (status.TunnelRunning && !status.TunnelPublicUrl.empty())
            {
                RemoteBridgeTunnelStatusText().Text(status.TunnelPublicUrl);
                RemoteBridgeTunnelButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteTunnelStop")));
                RemoteBridgeTunnelButton().IsEnabled(!busy);
            }
            else if (status.TunnelAvailable)
            {
                RemoteBridgeTunnelStatusText().Text(RS_(L"WorkspaceSidebar_RemoteTunnelReady"));
                RemoteBridgeTunnelButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteTunnelStart")));
                RemoteBridgeTunnelButton().IsEnabled(!busy);
            }
            else
            {
                RemoteBridgeTunnelStatusText().Text(RS_(L"WorkspaceSidebar_RemoteTunnelMissing"));
                RemoteBridgeTunnelButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteTunnelStart")));
                RemoteBridgeTunnelButton().IsEnabled(false);
            }

            // Paired devices list with Revoke buttons
            const auto devicesList = RemoteBridgeDevicesList();
            devicesList.Children().Clear();
            if (!status.Devices.empty())
            {
                RemoteBridgeDevicesSection().Visibility(Visibility::Visible);
                for (const auto& dev : status.Devices)
                {
                    Grid row{};
                    ColumnDefinition col0{};
                    col0.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                    ColumnDefinition col1{};
                    col1.Width(GridLengthHelper::Auto());
                    row.ColumnDefinitions().Append(col0);
                    row.ColumnDefinitions().Append(col1);

                    TextBlock nameText{};
                    nameText.Text(dev.Name);
                    nameText.FontSize(11.5);
                    nameText.VerticalAlignment(VerticalAlignment::Center);
                    nameText.TextTrimming(TextTrimming::CharacterEllipsis);
                    Grid::SetColumn(nameText, 0);

                    Button revokeBtn{};
                    revokeBtn.Content(box_value(RS_(L"WorkspaceSidebar_RemoteDeviceRevoke")));
                    revokeBtn.FontSize(10.5);
                    revokeBtn.Height(24);
                    revokeBtn.Padding(Thickness{ 8, 0, 8, 0 });
                    revokeBtn.IsEnabled(!busy);
                    revokeBtn.Tag(box_value(winrt::hstring{ dev.Id }));
                    revokeBtn.Click({ get_weak(), &WorkspaceSidebar::_RemoteBridgeRevokeDevice_Click });
                    Grid::SetColumn(revokeBtn, 1);

                    row.Children().Append(nameText);
                    row.Children().Append(revokeBtn);
                    devicesList.Children().Append(row);
                }
            }
            else
            {
                RemoteBridgeDevicesSection().Visibility(Visibility::Collapsed);
            }

            RemoteBridgePairedCountText().Text(RS_fmt(L"WorkspaceSidebar_RemotePairedDevices", status.PairedDeviceCount));
            RemoteBridgeCopyUriButton().IsEnabled(!status.PairUri.empty());
        }

        if (!status.ErrorMessage.empty())
        {
            RemoteBridgeErrorText().Text(status.ErrorMessage);
            RemoteBridgeErrorText().Visibility(Visibility::Visible);
        }
        else
        {
            RemoteBridgeErrorText().Text(L"");
            RemoteBridgeErrorText().Visibility(Visibility::Collapsed);
        }
    }

    void WorkspaceSidebar::SetAgyAccountProvider(std::shared_ptr<::TerminalApp::AgyAccounts::AccountProvider> provider)
    {
        _agyProvider = std::move(provider);
        _agySubscription = {};
        _agyAccounts.reset();
        _BindAgySubscription();
        if (_layoutElementsReady)
        {
            _ApplyAgyFooterState();
            if (_agyProvider)
            {
                _RefreshAgyAccountsAsync(false);
            }
        }
    }

    void WorkspaceSidebar::_BindAgySubscription()
    {
        _agySubscription = {};
        if (!_agyProvider)
        {
            return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            return;
        }
        _agySubscription = _agyProvider->Subscribe([weakThis, dispatcher]() {
            try
            {
                dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weakThis]() {
                    if (const auto self = weakThis.get(); self && self->_layoutElementsReady && !self->_agyBusy)
                    {
                        self->_RefreshAgyAccountsAsync(true);
                    }
                });
            }
            catch (...)
            {
            }
        });
    }

    void WorkspaceSidebar::_AgyQuickSwitchFlyout_Opening(const IInspectable&, const IInspectable&)
    {
        if (_layoutElementsReady)
        {
            _RenderAgyQuickSwitchList();
        }
        _RefreshAgyAccountsAsync(true);
    }

    void WorkspaceSidebar::_AgyQuickSwitchRefresh_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _RefreshAgyAccountsAsync(true);
    }

    void WorkspaceSidebar::_AgyQuickSwitchManage_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (_layoutElementsReady)
        {
            AgyQuickSwitchFlyout().Hide();
        }
        OpenAgyAccountsRequested.raise();
    }

    winrt::fire_and_forget WorkspaceSidebar::_RefreshAgyAccountsAsync(const bool renderFlyout)
    {
        const auto provider = _agyProvider;
        if (!provider)
        {
            _agyAccounts.reset();
            _ApplyAgyFooterState();
            if (renderFlyout)
            {
                _RenderAgyQuickSwitchList();
            }
            co_return;
        }

        const auto generation = ++_agyGeneration;
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        std::optional<::TerminalApp::AgyAccounts::AccountList> fetched;
        bool failed = false;
        co_await winrt::resume_background();
        try
        {
            fetched = provider->List();
        }
        catch (...)
        {
            failed = true;
        }

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_agyGeneration != generation || !self->_layoutElementsReady)
            {
                co_return;
            }
            if (fetched)
            {
                self->_agyAccounts = std::move(fetched);
            }
            self->_ApplyAgyFooterState();
            if (renderFlyout)
            {
                self->_RenderAgyQuickSwitchList(failed ? RS_(L"AgyAccounts_Failed") : winrt::hstring{}, failed);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_SwitchAgyAccountAsync(std::wstring accountId, std::wstring displayLabel)
    {
        using namespace ::TerminalApp::AgyAccounts;
        const auto provider = _agyProvider;
        if (!provider || _agyBusy)
        {
            co_return;
        }

        const auto generation = ++_agyGeneration;
        _agyBusy = true;
        _RenderAgyQuickSwitchList(RS_(L"AgyAccounts_Switching"), false);

        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            _agyBusy = false;
            co_return;
        }

        auto result = SwitchResult::AlreadyCurrent;
        bool failed = false;
        std::optional<AccountList> latest;
        co_await winrt::resume_background();
        try
        {
            auto transaction = provider->BeginSwitch();
            if (!transaction)
            {
                throw std::runtime_error("Account provider unavailable");
            }
            result = SwitchTo(*transaction, accountId);
        }
        catch (...)
        {
            failed = true;
        }
        try
        {
            latest = provider->List();
        }
        catch (...)
        {
            failed = true;
        }

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            self->_agyBusy = false;
            if (latest)
            {
                self->_agyAccounts = std::move(latest);
            }
            if (!self->_layoutElementsReady)
            {
                co_return;
            }
            self->_ApplyAgyFooterState();

            winrt::hstring feedback{};
            bool isWarning = false;
            if (result == SwitchResult::Unverified)
            {
                feedback = RS_(L"AgyAccounts_Unverified");
                isWarning = true;
            }
            else if (failed)
            {
                feedback = RS_(L"AgyAccounts_Failed");
                isWarning = true;
            }
            else if (result == SwitchResult::AccountMissing)
            {
                feedback = RS_(L"AgyAccounts_Missing");
                isWarning = true;
            }
            else if (result == SwitchResult::NeedsSignIn)
            {
                feedback = RS_(L"AgyAccounts_NeedsSignIn");
                isWarning = true;
            }
            else if (self->_agyGeneration == generation)
            {
                const auto compact = FormatCompactAccountLabel(displayLabel, 24);
                feedback = RS_fmt(L"AgyAccounts_Switched", compact.empty() ? displayLabel : compact);
            }
            self->_RenderAgyQuickSwitchList(feedback, isWarning);
        }
    }

    void WorkspaceSidebar::_ApplyAgyFooterState()
    {
        using namespace ::TerminalApp::AgyAccounts;
        if (!_layoutElementsReady)
        {
            return;
        }

        const Account* active = nullptr;
        if (_agyAccounts && _agyAccounts->Current)
        {
            for (const auto& account : _agyAccounts->Accounts)
            {
                if (account.Id == *_agyAccounts->Current)
                {
                    active = &account;
                    break;
                }
            }
        }

        const auto lookupLocal = [this](const wchar_t* key) -> Brush {
            if (const auto brush = Resources().TryLookup(box_value(key)).try_as<Brush>())
            {
                return brush;
            }
            return Application::Current().Resources().TryLookup(box_value(key)).try_as<Brush>();
        };

        if (!active)
        {
            SidebarFooterAgyText().Text(RS_(L"AgyAccounts_SidebarFallback"));
            SidebarFooterAgyPill().Background(SolidColorBrush{ Windows::UI::Colors::Transparent() });
            if (const auto border = lookupLocal(L"WorkspaceChromeDividerBrush"))
            {
                SidebarFooterAgyPill().BorderBrush(border);
            }
            if (const auto muted = lookupLocal(L"WorkspaceChromeTextTertiaryBrush"))
            {
                SidebarFooterAgyIcon().Foreground(muted);
                SidebarFooterAgyText().Foreground(muted);
            }
            ToolTipService::SetToolTip(SidebarFooterAgyButton(), box_value(RS_(L"AgyAccounts_SidebarEmptyTooltip")));
            Windows::UI::Xaml::Automation::AutomationProperties::SetName(SidebarFooterAgyButton(), RS_(L"AgyAccounts_QuickSwitchTitle"));
            return;
        }

        const auto displayName = active->Label.empty() ? active->Id : active->Label;
        const auto compact = FormatCompactAccountLabel(displayName, 14);
        const auto minQuota = AccountMinQuotaFraction(*active);
        const bool needsAttention = active->NeedsSignIn || (_agyAccounts && _agyAccounts->SwitchIncomplete) ||
                                    (minQuota.has_value() && *minQuota <= LowQuotaWarningThreshold);

        std::wstring pillLabel = compact.empty() ? std::wstring{ RS_(L"AgyAccounts_SidebarFallback") } : compact;
        if (minQuota.has_value() && *minQuota <= LowQuotaWarningThreshold)
        {
            pillLabel += fmt::format(L" \u00B7 {}%", static_cast<int>(std::lround(*minQuota * 100.0)));
        }
        SidebarFooterAgyText().Text(pillLabel);

        if (needsAttention)
        {
            if (const auto bg = lookupLocal(L"WorkspaceAgentApprovalBgBrush"))
            {
                SidebarFooterAgyPill().Background(bg);
            }
            if (const auto border = lookupLocal(L"WorkspaceAgentApprovalBorderBrush"))
            {
                SidebarFooterAgyPill().BorderBrush(border);
            }
            if (const auto fg = lookupLocal(L"WorkspaceAgentApprovalBrush"))
            {
                SidebarFooterAgyIcon().Foreground(fg);
                SidebarFooterAgyText().Foreground(fg);
            }
        }
        else
        {
            if (const auto bg = lookupLocal(L"WorkspaceAgentThinkingBgBrush"))
            {
                SidebarFooterAgyPill().Background(bg);
            }
            if (const auto border = lookupLocal(L"WorkspaceAgentThinkingBorderBrush"))
            {
                SidebarFooterAgyPill().BorderBrush(border);
            }
            if (const auto iconBrush = lookupLocal(L"WorkspaceIconAgyBrush"))
            {
                SidebarFooterAgyIcon().Foreground(iconBrush);
            }
            if (const auto textBrush = lookupLocal(L"WorkspaceFooterTunnelFgBrush"))
            {
                SidebarFooterAgyText().Foreground(textBrush);
            }
        }

        std::wstring tooltip = std::wstring{ RS_fmt(L"AgyAccounts_SidebarTooltip", displayName) };
        if (minQuota.has_value())
        {
            tooltip += fmt::format(L" ({}%)", static_cast<int>(std::lround(*minQuota * 100.0)));
        }
        ToolTipService::SetToolTip(SidebarFooterAgyButton(), box_value(tooltip));
        Windows::UI::Xaml::Automation::AutomationProperties::SetName(SidebarFooterAgyButton(), tooltip);
    }

    void WorkspaceSidebar::_RenderAgyQuickSwitchList(const winrt::hstring& feedbackMessage, const bool isWarning)
    {
        using namespace ::TerminalApp::AgyAccounts;
        if (!_layoutElementsReady)
        {
            return;
        }

        const auto lookupLocal = [this](const wchar_t* key) -> Brush {
            if (const auto brush = Resources().TryLookup(box_value(key)).try_as<Brush>())
            {
                return brush;
            }
            return Application::Current().Resources().TryLookup(box_value(key)).try_as<Brush>();
        };

        AgyQuickSwitchRefreshButton().IsEnabled(!_agyBusy);
        AgyQuickSwitchManageButton().IsEnabled(!_agyBusy);

        const auto recommendedId = _agyAccounts ? FindRecommendedSwitchTarget(*_agyAccounts) : std::nullopt;
        winrt::hstring bannerText = feedbackMessage;
        bool bannerWarn = isWarning;
        if (bannerText.empty() && recommendedId && _agyAccounts)
        {
            for (const auto& account : _agyAccounts->Accounts)
            {
                if (account.Id == *recommendedId)
                {
                    const auto label = account.Label.empty() ? account.Id : account.Label;
                    bannerText = RS_fmt(L"AgyAccounts_RecommendBanner", FormatCompactAccountLabel(label, 24));
                    bannerWarn = true;
                    break;
                }
            }
        }

        if (!bannerText.empty())
        {
            AgyQuickSwitchStatusText().Text(bannerText);
            if (const auto bg = lookupLocal(bannerWarn ? L"WorkspaceAgentApprovalBgBrush" : L"WorkspaceAgentThinkingBgBrush"))
            {
                AgyQuickSwitchBanner().Background(bg);
            }
            if (const auto border = lookupLocal(bannerWarn ? L"WorkspaceAgentApprovalBorderBrush" : L"WorkspaceAgentThinkingBorderBrush"))
            {
                AgyQuickSwitchBanner().BorderBrush(border);
            }
            AgyQuickSwitchBanner().Visibility(Visibility::Visible);
        }
        else
        {
            AgyQuickSwitchStatusText().Text(L"");
            AgyQuickSwitchBanner().Visibility(Visibility::Collapsed);
        }

        const auto listPanel = AgyQuickSwitchList();
        listPanel.Children().Clear();

        if (!_agyAccounts || _agyAccounts->Accounts.empty())
        {
            TextBlock emptyText{};
            emptyText.Text(RS_(L"AgyAccounts_QuickSwitchEmpty"));
            emptyText.FontSize(11.5);
            emptyText.TextWrapping(TextWrapping::Wrap);
            if (const auto muted = lookupLocal(L"WorkspaceChromeTextSecondaryBrush"))
            {
                emptyText.Foreground(muted);
            }
            emptyText.Margin(Thickness{ 2, 6, 2, 6 });
            listPanel.Children().Append(emptyText);
            return;
        }

        for (const auto& account : _agyAccounts->Accounts)
        {
            const bool isCurrent = _agyAccounts->Current && *_agyAccounts->Current == account.Id;
            const bool isIncomplete = isCurrent && _agyAccounts->SwitchIncomplete;
            const bool isRecommended = recommendedId && *recommendedId == account.Id;
            const auto displayName = account.Label.empty() ? account.Id : account.Label;
            const auto minQuota = AccountMinQuotaFraction(account);

            Button rowButton{};
            rowButton.HorizontalAlignment(HorizontalAlignment::Stretch);
            rowButton.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            rowButton.Padding(Thickness{ 8, 7, 8, 7 });
            rowButton.CornerRadius(CornerRadiusHelper::FromUniformRadius(8));
            rowButton.BorderThickness(Thickness{ 1, 1, 1, 1 });
            rowButton.IsEnabled(!_agyBusy && (!isCurrent || account.NeedsSignIn || isIncomplete));
            if (isCurrent)
            {
                if (const auto bg = lookupLocal(L"WorkspaceAgentThinkingBgBrush"))
                {
                    rowButton.Background(bg);
                }
                if (const auto border = lookupLocal(L"WorkspaceAgentThinkingBorderBrush"))
                {
                    rowButton.BorderBrush(border);
                }
            }
            else
            {
                if (const auto bg = lookupLocal(L"WorkspaceCardIdleBgBrush"))
                {
                    rowButton.Background(bg);
                }
                if (const auto border = lookupLocal(L"WorkspaceChromeDividerBrush"))
                {
                    rowButton.BorderBrush(border);
                }
            }

            Grid content{};
            ColumnDefinition avatarCol{};
            avatarCol.Width(GridLengthHelper::Auto());
            ColumnDefinition textCol{};
            textCol.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            ColumnDefinition rightCol{};
            rightCol.Width(GridLengthHelper::Auto());
            content.ColumnDefinitions().Append(avatarCol);
            content.ColumnDefinitions().Append(textCol);
            content.ColumnDefinitions().Append(rightCol);

            Border avatar{};
            avatar.Width(24);
            avatar.Height(24);
            avatar.CornerRadius(CornerRadiusHelper::FromUniformRadius(12));
            avatar.VerticalAlignment(VerticalAlignment::Center);
            avatar.Margin(Thickness{ 0, 0, 8, 0 });
            if (const auto bg = lookupLocal(isCurrent ? L"WorkspaceAgentThinkingBgBrush" : L"WorkspaceChromeStatusFillBrush"))
            {
                avatar.Background(bg);
            }
            TextBlock initial{};
            initial.Text(AccountInitial(displayName, account.SecondaryLabel));
            initial.FontSize(11);
            initial.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            initial.HorizontalAlignment(HorizontalAlignment::Center);
            initial.VerticalAlignment(VerticalAlignment::Center);
            if (const auto fg = lookupLocal(isCurrent ? L"WorkspaceIconAgyBrush" : L"WorkspaceChromeTextPrimaryBrush"))
            {
                initial.Foreground(fg);
            }
            avatar.Child(initial);
            Grid::SetColumn(avatar, 0);
            content.Children().Append(avatar);

            StackPanel textStack{};
            textStack.VerticalAlignment(VerticalAlignment::Center);
            textStack.Spacing(2);

            TextBlock primary{};
            primary.Text(displayName);
            primary.FontSize(11.5);
            primary.FontWeight(isCurrent ? Windows::UI::Text::FontWeights::SemiBold() : Windows::UI::Text::FontWeights::Medium());
            primary.TextTrimming(TextTrimming::CharacterEllipsis);
            textStack.Children().Append(primary);

            std::wstring subtitle;
            if (account.NeedsSignIn)
            {
                subtitle = std::wstring{ RS_(L"AgyAccounts_NeedsSignIn") };
            }
            else if (isIncomplete)
            {
                subtitle = std::wstring{ RS_(L"AgyAccounts_SyncIncompleteBadge") };
            }
            else if (isCurrent)
            {
                subtitle = std::wstring{ RS_(L"AgyAccounts_Current") };
            }
            else if (isRecommended)
            {
                subtitle = std::wstring{ RS_(L"AgyAccounts_Recommended") };
            }
            else if (!account.SecondaryLabel.empty())
            {
                subtitle = account.SecondaryLabel;
            }

            if (minQuota.has_value())
            {
                const auto pct = static_cast<int>(std::lround(*minQuota * 100.0));
                if (!subtitle.empty())
                {
                    subtitle += L" \u00B7 ";
                }
                subtitle += fmt::format(L"{}%", pct);
            }

            if (!subtitle.empty())
            {
                TextBlock secondary{};
                secondary.Text(subtitle);
                secondary.FontSize(10.5);
                secondary.TextTrimming(TextTrimming::CharacterEllipsis);
                if (account.NeedsSignIn || isIncomplete || (minQuota.has_value() && *minQuota <= LowQuotaWarningThreshold))
                {
                    if (const auto warnBrush = lookupLocal(L"WorkspaceAgentApprovalBrush"))
                    {
                        secondary.Foreground(warnBrush);
                    }
                }
                else if (isRecommended)
                {
                    if (const auto goodBrush = lookupLocal(L"WorkspaceStatusRunningBrush"))
                    {
                        secondary.Foreground(goodBrush);
                    }
                }
                else if (const auto muted = lookupLocal(L"WorkspaceChromeTextSecondaryBrush"))
                {
                    secondary.Foreground(muted);
                }
                textStack.Children().Append(secondary);
            }

            Grid::SetColumn(textStack, 1);
            content.Children().Append(textStack);

            if (isCurrent && !account.NeedsSignIn && !isIncomplete)
            {
                FontIcon check{};
                check.Glyph(L"\uE73E");
                check.FontSize(11);
                check.VerticalAlignment(VerticalAlignment::Center);
                check.Margin(Thickness{ 8, 0, 0, 0 });
                if (const auto fg = lookupLocal(L"WorkspaceIconAgyBrush"))
                {
                    check.Foreground(fg);
                }
                Grid::SetColumn(check, 2);
                content.Children().Append(check);
            }

            rowButton.Content(content);
            Windows::UI::Xaml::Automation::AutomationProperties::SetName(
                rowButton,
                fmt::format(L"{} \u00B7 {}", displayName, isCurrent ? RS_(L"AgyAccounts_Current") : RS_(L"AgyAccounts_Switch")));

            const auto idCopy = account.Id;
            const auto labelCopy = displayName;
            const bool openManagerInstead = account.NeedsSignIn;
            rowButton.Click([weakThis{ get_weak() }, idCopy, labelCopy, openManagerInstead](const auto&, const auto&) {
                if (const auto self = weakThis.get())
                {
                    if (openManagerInstead)
                    {
                        if (self->_layoutElementsReady)
                        {
                            self->AgyQuickSwitchFlyout().Hide();
                        }
                        self->OpenAgyAccountsRequested.raise();
                    }
                    else
                    {
                        self->_SwitchAgyAccountAsync(idCopy, labelCopy);
                    }
                }
            });

            listPanel.Children().Append(rowButton);
        }
    }
}
