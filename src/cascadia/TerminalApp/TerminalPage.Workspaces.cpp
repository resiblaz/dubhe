// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TerminalPage.h"
#include "WorkspaceAgentResume.h"
#include "WorkspaceFeatureSet.h"

#include <TerminalCore/ControlKeyStates.hpp>
#include <TerminalThemeHelpers.h>
#include <til/hash.h>
#include <til/unicode.h>
#include <Utils.h>

#include "../../types/inc/ColorFix.hpp"
#include "../../types/inc/utils.hpp"
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"
#include "App.h"
#include "DebugTapConnection.h"
#include "MarkdownPaneContent.h"
#include "Remoting.h"
#include "ScratchpadContent.h"
#include "SettingsPaneContent.h"
#include "SnippetsPaneContent.h"
#include "TabRowControl.h"
#include "TerminalSettingsCache.h"
#include "WorkspaceListeningPorts.h"

using namespace winrt;
using namespace winrt::Microsoft::Management::Deployment;
using namespace winrt::Microsoft::Terminal::Control;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Microsoft::Terminal::TerminalConnection;
using namespace winrt::Microsoft::Terminal;
using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::Data::Json;
using namespace winrt::Windows::Foundation::Collections;
using namespace winrt::Windows::System;
using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::Text;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Media;
using namespace ::TerminalApp;
using namespace ::Microsoft::Console;
using namespace ::Microsoft::Terminal::Core;
using namespace std::chrono_literals;

#define HOOKUP_ACTION(action) _actionDispatch->action({ this, &TerminalPage::_Handle##action });

namespace winrt
{
    namespace MUX = Microsoft::UI::Xaml;
    namespace WUX = Windows::UI::Xaml;
    using IInspectable = Windows::Foundation::IInspectable;
    using VirtualKeyModifiers = Windows::System::VirtualKeyModifiers;
}

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        winrt::hstring _trimWorkspaceTitle(const winrt::hstring& text)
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

        DependencyObject _findNamedDescendant(const DependencyObject& root, const std::wstring_view name)
        {
            if (!root)
            {
                return nullptr;
            }
            if (const auto fe = root.try_as<FrameworkElement>(); fe && fe.Name() == name)
            {
                return root;
            }
            const auto count = VisualTreeHelper::GetChildrenCount(root);
            for (int32_t i = 0; i < count; ++i)
            {
                if (const auto match = _findNamedDescendant(VisualTreeHelper::GetChild(root, i), name))
                {
                    return match;
                }
            }
            return nullptr;
        }
    }

    void TerminalPage::_UpdateWorkspaceSidebar()
    {
        if (!_workspaceSidebar || !_workspaceList)
        {
            return;
        }
        const auto enabled = _currentWindowSettings().TabLayout() == Settings::Model::TabLayout::WorkspaceSidebar;

        _tabRow.WorkspaceSidebarMode(enabled);

        // The titlebar keeps hosting TabRow in both layouts. In sidebar mode,
        // TabRow replaces the horizontal tabs with the compact workspace
        // controls while retaining the existing new-terminal flyout.
        if (_currentWindowSettings().ShowTabsInTitlebar() &&
            (!_SidebarController().LayoutInitialized || enabled != _SidebarController().Enabled))
        {
            uint32_t tabRowIndex{};
            const auto tabRowIsInPage = Root().Children().IndexOf(_tabRow, tabRowIndex);
            if (tabRowIsInPage)
            {
                Root().Children().RemoveAt(tabRowIndex);
            }
            SetTitleBarContent.raise(*this, _tabRow);
        }

        _SidebarController().Enabled = enabled;
        if (!enabled)
        {
            _SidebarController().NumberInput.Reset();
        }
        _SidebarController().LayoutInitialized = true;
        _UpdateWorkspaceTitleBar();
        _UpdateWorkspaceListeningPortsTimer();
        if (_desktopUsageFeatureEnabled)
        {
            if (_SidebarController().Enabled && _usageSnapshot.GeneratedAtMs == 0)
            {
                _RefreshUsageOverlayAsync(false);
            }
        }
        _workspaceFeatures->Automation().Update(_SidebarController().Enabled);
        _UpdateTabView();
    }


    void TerminalPage::_UpdateWorkspaceTitleBar()
    {
        if (!_tabRow || !_workspaceSidebarToggleButton || !_workspaceNotificationButton)
        {
            return;
        }

        _tabRow.WorkspaceSidebarMode(_SidebarController().Enabled);
        if (!_SidebarController().Enabled)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->ShowSwitchHints(false);
            return;
        }

        const auto sidebar = winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar);
        const auto expanded = sidebar->IsEffectivelyExpanded();
        const auto toggleName = sidebar->IsWindowNarrow() ?
                                    RS_(L"WorkspaceSidebar_NarrowAutomationName") :
                                    expanded ? RS_(L"WorkspaceSidebar_CollapseAutomationName") :
                                               RS_(L"WorkspaceSidebar_ExpandAutomationName");

        _workspaceSidebarToggleButton.Content(box_value(expanded ? L"\uE76B" : L"\uE76C"));
        _workspaceSidebarToggleButton.IsEnabled(!sidebar->IsWindowNarrow());
        Automation::AutomationProperties::SetName(_workspaceSidebarToggleButton, toggleName);
        ToolTipService::SetToolTip(_workspaceSidebarToggleButton, box_value(toggleName));

        const auto notificationName = RS_(L"WorkspaceSidebar_NotificationCenterAutomationName");
        Automation::AutomationProperties::SetName(_workspaceNotificationButton, notificationName);
        ToolTipService::SetToolTip(_workspaceNotificationButton, box_value(notificationName));
    }

    void TerminalPage::_UpdateWorkspaceListeningPortsTimer()
    {
        if (_SidebarController().Enabled)
        {
            if (!_SidebarController().ListeningPortsTimer.IsEnabled())
            {
                _SidebarController().ListeningPortsTimer.Start();
                _RefreshWorkspaceListeningPorts();
            }
            return;
        }

        _SidebarController().ListeningPortsTimer.Stop();
        _SidebarController().ListeningPortsRefreshPending = false;
        ++_SidebarController().ListeningPortsGeneration;
        for (const auto& item : _WorkspaceItems())
        {
            winrt::get_self<WorkspaceItemViewModel>(item)->UpdateListeningPorts({});
        }
        if (_workspaceSidebar)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->UpdateProcessStates({});
        }
    }

    void TerminalPage::_RefreshWorkspaceListeningPorts()
    {
        if (!_SidebarController().Enabled)
        {
            return;
        }
        if (_SidebarController().ListeningPortsRefreshInFlight)
        {
            _SidebarController().ListeningPortsRefreshPending = true;
            return;
        }

        _SidebarController().ListeningPortsRefreshPending = false;

        std::vector<WorkspaceProcessRoots> workspaces;
        std::vector<uint32_t> allRootProcessIds;
        workspaces.reserve(_WorkspaceItems().Size());

        for (const auto& item : _WorkspaceItems())
        {
            WorkspaceProcessRoots workspace{ item.WorkspaceId() };
            for (const auto& surface : item.Surfaces())
            {
                if (const auto tab = _GetTabImpl(surface); tab && tab->GetRootPane())
                {
                    tab->GetRootPane()->WalkTree([&](const auto& pane) {
                        if (const auto control = pane->GetTerminalControl())
                        {
                            if (const auto connection = control.Connection())
                            {
                                if (const auto conpty = connection.try_as<TerminalConnection::ConptyConnection>())
                                {
                                    const auto handle = reinterpret_cast<HANDLE>(conpty.RootProcessHandle());
                                    if (handle)
                                    {
                                        if (const auto processId = GetProcessId(handle); processId != 0)
                                        {
                                            workspace.RootProcessIds.emplace_back(processId);
                                            allRootProcessIds.emplace_back(processId);
                                        }
                                    }
                                }
                            }
                        }
                    });
                }
            }

            std::sort(workspace.RootProcessIds.begin(), workspace.RootProcessIds.end());
            workspace.RootProcessIds.erase(std::unique(workspace.RootProcessIds.begin(), workspace.RootProcessIds.end()),
                                           workspace.RootProcessIds.end());
            workspaces.emplace_back(std::move(workspace));
        }

        std::sort(allRootProcessIds.begin(), allRootProcessIds.end());
        allRootProcessIds.erase(std::unique(allRootProcessIds.begin(), allRootProcessIds.end()), allRootProcessIds.end());
        const auto generation = ++_SidebarController().ListeningPortsGeneration;
        if (allRootProcessIds.empty())
        {
            for (const auto& item : _WorkspaceItems())
            {
                winrt::get_self<WorkspaceItemViewModel>(item)->UpdateListeningPorts({});
            }
            if (_workspaceSidebar)
            {
                winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->UpdateProcessStates({});
            }
            return;
        }

        _SidebarController().ListeningPortsRefreshInFlight = true;
        _RefreshWorkspaceListeningPortsAsync(generation, std::move(workspaces), std::move(allRootProcessIds));
    }

    safe_void_coroutine TerminalPage::_RefreshWorkspaceListeningPortsAsync(const uint64_t generation,
                                                                           std::vector<WorkspaceProcessRoots> workspaces,
                                                                           std::vector<uint32_t> rootProcessIds)
    {
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        co_await winrt::resume_background();
        const auto snapshot = WorkspaceListeningPorts::Query(rootProcessIds);
        co_await wil::resume_foreground(dispatcher);

        if (const auto page = weakThis.get())
        {
            page->_SidebarController().ListeningPortsRefreshInFlight = false;
            const auto refreshPending = std::exchange(page->_SidebarController().ListeningPortsRefreshPending, false);
            if (snapshot.Succeeded &&
                generation == page->_SidebarController().ListeningPortsGeneration &&
                page->_SidebarController().Enabled)
            {
                for (const auto& workspace : workspaces)
                {
                    std::vector<uint16_t> ports;
                    for (const auto processId : workspace.RootProcessIds)
                    {
                        if (const auto entry = snapshot.Ports.find(processId); entry != snapshot.Ports.end())
                        {
                            ports.insert(ports.end(), entry->second.begin(), entry->second.end());
                        }
                    }
                    std::sort(ports.begin(), ports.end());
                    ports.erase(std::unique(ports.begin(), ports.end()), ports.end());

                    for (const auto& item : page->_WorkspaceItems())
                    {
                        if (item.WorkspaceId() == workspace.WorkspaceId)
                        {
                            winrt::get_self<WorkspaceItemViewModel>(item)->UpdateListeningPorts(std::move(ports));
                            break;
                        }
                    }
                }

                bool clearedStaleAgentPhase = false;
                const auto nowTicks = winrt::clock::now().time_since_epoch().count();
                constexpr int64_t AgentExitGraceTicks{ 2 * 10'000'000 };
                for (const auto& item : page->_WorkspaceItems())
                {
                    for (const auto& surface : item.Surfaces())
                    {
                        if (const auto tab = page->_GetTabImpl(surface); tab && tab->GetRootPane())
                        {
                            tab->GetRootPane()->WalkTree([&](const auto& pane) {
                                if (!pane || pane->AgentPhase() == AgentActivityPhase::None)
                                {
                                    return;
                                }
                                if (nowTicks - pane->AgentStateUpdatedAt() < AgentExitGraceTicks)
                                {
                                    return;
                                }
                                uint32_t rootPid = 0;
                                if (const auto control = pane->GetTerminalControl())
                                {
                                    if (const auto connection = control.Connection())
                                    {
                                        if (const auto conpty = connection.try_as<TerminalConnection::ConptyConnection>())
                                        {
                                            if (const auto handle = reinterpret_cast<HANDLE>(conpty.RootProcessHandle()))
                                            {
                                                rootPid = GetProcessId(handle);
                                            }
                                        }
                                    }
                                }
                                if (rootPid == 0)
                                {
                                    return;
                                }
                                if (const auto it = snapshot.ProcessActivities.find(rootPid);
                                    it != snapshot.ProcessActivities.end() &&
                                    !it->second.HasActiveChild &&
                                    !it->second.AllowsTitleFallbackWhenIdle)
                                {
                                    pane->ClearAgentActivity();
                                    pane->SetAttention(false);
                                    clearedStaleAgentPhase = true;
                                }
                            });
                        }
                    }
                }

                if (page->_workspaceSidebar)
                {
                    std::unordered_map<uint32_t, SidebarProcessState> processStates;
                    processStates.reserve(snapshot.ProcessActivities.size());
                    for (const auto& [rootPid, activity] : snapshot.ProcessActivities)
                    {
                        SidebarProcessState state{};
                        state.HasActiveChild = activity.HasActiveChild;
                        state.AllowsTitleFallbackWhenIdle = activity.AllowsTitleFallbackWhenIdle;
                        state.ActiveProcessName = activity.ActiveProcessName;
                        if (!activity.ActiveProcessName.empty())
                        {
                            state.Icon = WorkspaceSidebarTreeModel::DetectIconKind(activity.ActiveProcessName);
                        }
                        processStates.emplace(rootPid, std::move(state));
                    }
                    const auto sidebarImpl = winrt::get_self<implementation::WorkspaceSidebar>(page->_workspaceSidebar);
                    sidebarImpl->UpdateProcessStates(std::move(processStates));
                    if (clearedStaleAgentPhase)
                    {
                        sidebarImpl->ScheduleRefreshTree();
                    }
                }
            }

            if (refreshPending)
            {
                page->_RefreshWorkspaceListeningPorts();
            }
        }
    }

    void TerminalPage::_UpdateWorkspaceSidebarForWindowWidth(const double width)
    {
        if (_workspaceSidebar)
        {
            const auto sidebar = winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar);
            sidebar->SetWindowNarrow(width < implementation::WorkspaceSidebar::NarrowWindowThreshold);
            _UpdateWorkspaceTitleBar();
        }
    }

    void TerminalPage::_Root_SizeChanged(const IInspectable&, const SizeChangedEventArgs& args)
    {
        _UpdateWorkspaceSidebarForWindowWidth(args.NewSize().Width);
    }

    void TerminalPage::_SyncWorkspaceSelection(const winrt::TerminalApp::Tab& tab)
    {
        if (!_workspaceList || !_workspaceSurfaceTabs || !tab)
        {
            return;
        }

        auto& workspaces = _workspaceFeatures->Workspaces();
        const auto workspaceIndex = workspaces.IndexOfTab(tab);
        if (!workspaceIndex)
        {
            return;
        }

        workspaces.SetActiveTab(tab);

        for (uint32_t index = 0; index < _WorkspaceItems().Size(); ++index)
        {
            _WorkspaceItems().GetAt(index).IsSelected(index == workspaceIndex.value());
        }

        const auto wasSyncingSelection = std::exchange(_SidebarController().SyncingSelection, true);
        auto restoreSyncingSelection = wil::scope_exit([&]() noexcept { _SidebarController().SyncingSelection = wasSyncingSelection; });

        const auto item = _WorkspaceItems().GetAt(workspaceIndex.value());
        const bool itemsSourceChanged = _workspaceSurfaceTabs.ItemsSource().try_as<Windows::Foundation::Collections::IObservableVector<TerminalApp::Tab>>() != item.Surfaces();
        const bool selectionChanged = _workspaceSurfaceTabs.SelectedItem() != tab;
        if (_surfaceTabInlineRename.Active &&
            (itemsSourceChanged || (selectionChanged && _surfaceTabInlineRename.Surface != tab)))
        {
            _CommitInlineRenameSurfaceTab(false);
        }
        if (itemsSourceChanged)
        {
            _workspaceSurfaceTabs.ItemsSource(item.Surfaces());
        }
        if (selectionChanged)
        {
            _workspaceSurfaceTabs.SelectedItem(tab);
        }

        const auto tabImpl = _GetTabImpl(tab);
        const auto activePane = tabImpl ? tabImpl->GetActivePane() : nullptr;
        winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->SetActiveSelection(tab, activePane ? activePane->Id() : std::nullopt);
        if (const auto selectedRow = _workspaceList.SelectedItem())
        {
            if (const auto container = _workspaceList.ContainerFromItem(selectedRow).try_as<FrameworkElement>())
            {
                container.StartBringIntoView();
            }
        }
    }

    void TerminalPage::_ApplyRestoredWorkspaceActiveSurfaces()
    {
        auto& workspaces = _workspaceFeatures->Workspaces();
        for (const auto& [workspaceId, surfaceId] : _SessionRestore().ActiveSurfaceIds)
        {
            if (const auto workspaceIndex = workspaces.IndexOf(workspaceId))
            {
                const auto item = _WorkspaceItems().GetAt(workspaceIndex.value());
                const auto itemImpl = winrt::get_self<WorkspaceItemViewModel>(item);
                if (const auto tab = itemImpl->TabForSurfaceId(surfaceId))
                {
                    itemImpl->SetActiveTab(tab);
                }
            }
        }

        // The persisted SwitchToTab action is authoritative for the selected
        // Workspace, even when partial/corrupt metadata had to be ignored.
        if (const auto focusedTab = _GetFocusedTab())
        {
            if (workspaces.ItemForTab(focusedTab))
            {
                workspaces.SetActiveTab(focusedTab);
            }
        }
    }

    bool TerminalPage::_SelectWorkspace(const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return false;
        }

        if (const auto tabIndex = _workspaceFeatures->Workspaces().ActiveFlatTabIndex(item.WorkspaceId()))
        {
            return _SelectTab(tabIndex.value());
        }
        return false;
    }

    bool TerminalPage::_StepActiveWorkspaceTerminal(const int32_t delta)
    {
        if (delta == 0)
        {
            return false;
        }

        const auto focusedTab = _GetFocusedTab();
        const auto item = _WorkspaceItemForTab(focusedTab);
        if (!item)
        {
            return false;
        }

        struct TerminalTarget
        {
            TerminalApp::Tab Surface{ nullptr };
            std::optional<uint32_t> PaneId;
        };

        std::vector<TerminalTarget> targets;
        for (const auto& surface : item.Surfaces())
        {
            const auto tabImpl = _GetTabImpl(surface);
            if (tabImpl && tabImpl->GetRootPane() && tabImpl->GetLeafPaneCount() > 1)
            {
                tabImpl->GetRootPane()->WalkTree([&](const auto& pane) {
                    if (pane && pane->Id().has_value() && pane->GetContent())
                    {
                        targets.push_back(TerminalTarget{ surface, pane->Id() });
                    }
                });
            }
            else if (surface)
            {
                targets.push_back(TerminalTarget{ surface, std::nullopt });
            }
        }

        if (targets.size() <= 1)
        {
            return false;
        }

        const auto focusedTabImpl = _GetTabImpl(focusedTab);
        const auto focusedPane = focusedTabImpl ? focusedTabImpl->GetActivePane() : nullptr;
        const auto focusedPaneId = focusedPane ? focusedPane->Id() : std::nullopt;

        int32_t currentIndex = 0;
        for (size_t i = 0; i < targets.size(); ++i)
        {
            if (targets[i].Surface == focusedTab &&
                (!targets[i].PaneId.has_value() || targets[i].PaneId == focusedPaneId))
            {
                currentIndex = gsl::narrow_cast<int32_t>(i);
                break;
            }
        }

        const auto count = gsl::narrow_cast<int32_t>(targets.size());
        const auto nextIndex = ((currentIndex + delta) % count + count) % count;
        const auto& target = targets[gsl::narrow_cast<size_t>(nextIndex)];

        if (const auto tabIndex = _GetTabIndex(target.Surface))
        {
            _SelectTab(tabIndex.value());
        }
        if (target.PaneId.has_value())
        {
            if (const auto targetImpl = _GetTabImpl(target.Surface))
            {
                if (targetImpl->FocusPane(target.PaneId.value()))
                {
                    _MarkWorkspaceNotificationsReadForActivePane(targetImpl);
                }
            }
        }
        _SyncWorkspaceSelection(target.Surface);
        return true;
    }

    void TerminalPage::_SynchronizeFlatTabOrder()
    {
        std::vector<TerminalApp::Tab> desiredOrder;
        desiredOrder.reserve(_tabs.Size());
        for (const auto& workspace : _WorkspaceItems())
        {
            for (const auto& surface : workspace.Surfaces())
            {
                desiredOrder.emplace_back(surface);
            }
        }
        THROW_HR_IF(E_UNEXPECTED, desiredOrder.size() != _tabs.Size());

        const auto selectedItem = _tabView.SelectedItem();
        const auto wasRemoving = std::exchange(_removing, true);
        auto restoreRemoving = wil::scope_exit([&]() noexcept { _removing = wasRemoving; });

        for (uint32_t targetIndex = 0; targetIndex < desiredOrder.size(); ++targetIndex)
        {
            if (_tabs.GetAt(targetIndex) == desiredOrder[targetIndex])
            {
                continue;
            }

            uint32_t sourceIndex{};
            THROW_HR_IF(E_UNEXPECTED, !_tabs.IndexOf(desiredOrder[targetIndex], sourceIndex));
            const auto tab = _tabs.GetAt(sourceIndex);
            _tabs.RemoveAt(sourceIndex);
            _tabs.InsertAt(targetIndex, tab);
        }

        for (uint32_t targetIndex = 0; targetIndex < desiredOrder.size(); ++targetIndex)
        {
            const auto tabViewItem = desiredOrder[targetIndex].TabViewItem();
            if (_tabView.TabItems().GetAt(targetIndex) == tabViewItem)
            {
                continue;
            }

            uint32_t visualSourceIndex{};
            THROW_HR_IF(E_UNEXPECTED, !_tabView.TabItems().IndexOf(tabViewItem, visualSourceIndex));
            _tabView.TabItems().RemoveAt(visualSourceIndex);
            _tabView.TabItems().InsertAt(targetIndex, tabViewItem);
        }

        _UpdateTabIndices();
        if (selectedItem)
        {
            _tabView.SelectedItem(selectedItem);
        }
        _workspaceFeatures->Workspaces().AssertInvariants(_tabs);
        _SyncWorkspaceSelection(_GetFocusedTab());
    }

    std::optional<uint32_t> TerminalPage::_FindWorkspaceIndex(const winrt::guid& workspaceId) const
    {
        return _workspaceFeatures->Workspaces().IndexOf(workspaceId);
    }

    void TerminalPage::_RecordWorkspaceNavigation(const winrt::TerminalApp::Tab& tab)
    {
        const auto item = _WorkspaceItemForTab(tab);
        if (!item)
        {
            return;
        }

        const auto workspaceId = item.WorkspaceId();
        if (!_SidebarController().NavigationCurrent)
        {
            _SidebarController().NavigationCurrent = workspaceId;
            return;
        }
        if (_SidebarController().NavigationCurrent.value() == workspaceId)
        {
            return;
        }

        if (_FindWorkspaceIndex(_SidebarController().NavigationCurrent.value()))
        {
            _SidebarController().BackHistory.emplace_back(_SidebarController().NavigationCurrent.value());
            if (_SidebarController().BackHistory.size() > WorkspaceSidebarController::MaximumNavigationHistory)
            {
                _SidebarController().BackHistory.erase(_SidebarController().BackHistory.begin());
            }
        }

        _SidebarController().NavigationCurrent = workspaceId;
        _SidebarController().ForwardHistory.clear();
    }

    bool TerminalPage::_NavigateWorkspaceHistory(const bool forward)
    {
        auto& source = forward ? _SidebarController().ForwardHistory : _SidebarController().BackHistory;
        auto& destination = forward ? _SidebarController().BackHistory : _SidebarController().ForwardHistory;

        while (!source.empty())
        {
            const auto target = source.back();
            source.pop_back();
            if ((_SidebarController().NavigationCurrent && _SidebarController().NavigationCurrent.value() == target) || !_FindWorkspaceIndex(target))
            {
                continue;
            }

            if (_SidebarController().NavigationCurrent && _FindWorkspaceIndex(_SidebarController().NavigationCurrent.value()))
            {
                destination.emplace_back(_SidebarController().NavigationCurrent.value());
                if (destination.size() > WorkspaceSidebarController::MaximumNavigationHistory)
                {
                    destination.erase(destination.begin());
                }
            }

            _SidebarController().NavigationCurrent = target;
            return _SelectWorkspace(_WorkspaceItems().GetAt(_FindWorkspaceIndex(target).value()));
        }
        return false;
    }

    uint32_t TerminalPage::_PinnedTabCount() const
    {
        uint32_t count = 0;
        for (const auto& tab : _tabs)
        {
            if (tab.IsPinned())
            {
                ++count;
            }
        }
        return count;
    }

    int32_t TerminalPage::_ClampTabIndexForPinnedState(const winrt::TerminalApp::Tab& tab, const int32_t suggestedIndex) const
    {
        const auto pinnedCount = gsl::narrow_cast<int32_t>(_PinnedTabCount());
        const auto lastIndex = gsl::narrow_cast<int32_t>(_tabs.Size()) - 1;
        const auto minimumIndex = tab.IsPinned() ? 0 : pinnedCount;
        const auto maximumIndex = tab.IsPinned() ? pinnedCount - 1 : lastIndex;
        return std::clamp(suggestedIndex, minimumIndex, maximumIndex);
    }

    void TerminalPage::_ToggleWorkspacePin(const winrt::TerminalApp::Tab& tab)
    {
        const auto item = _WorkspaceItemForTab(tab);
        if (!item)
        {
            return;
        }

        auto& workspaces = _workspaceFeatures->Workspaces();
        const auto currentIndex = workspaces.IndexOf(item.WorkspaceId());
        if (!currentIndex)
        {
            return;
        }

        item.IsPinned(!item.IsPinned());
        uint32_t pinnedWorkspaceCount{};
        for (const auto& workspace : _WorkspaceItems())
        {
            pinnedWorkspaceCount += workspace.IsPinned() ? 1u : 0u;
        }
        const auto targetIndex = item.IsPinned() ? pinnedWorkspaceCount - 1 : pinnedWorkspaceCount;
        const auto wasReordering = std::exchange(_SidebarController().Reordering, true);
        auto restoreReordering = wil::scope_exit([&]() noexcept { _SidebarController().Reordering = wasReordering; });
        workspaces.Move(currentIndex.value(), targetIndex);
        _SynchronizeFlatTabOrder();
    }

    void TerminalPage::_WorkspacePinRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (item)
        {
            _ToggleWorkspacePin(item.SourceTab());
        }
    }

    void TerminalPage::_WorkspaceCloseRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (item)
        {
            if (item.SurfaceCount() == 1)
            {
                _HandleCloseTabRequested(item.SourceTab());
                return;
            }
            std::vector<TerminalApp::Tab> tabsToClose;
            tabsToClose.reserve(item.SurfaceCount());
            for (const auto& tab : item.Surfaces())
            {
                tabsToClose.emplace_back(tab);
            }
            _RemoveTabs(std::move(tabsToClose));
        }
    }

    void TerminalPage::_WorkspaceCloseOthersRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (item)
        {
            std::vector<TerminalApp::Tab> tabsToClose;
            for (const auto& tab : _tabs)
            {
                const auto belongsToWorkspace = std::ranges::any_of(item.Surfaces(), [&](const auto& surface) {
                    return surface == tab;
                });
                if (!belongsToWorkspace)
                {
                    tabsToClose.emplace_back(tab);
                }
            }
            _RemoveTabs(std::move(tabsToClose));
        }
    }

    void TerminalPage::_WorkspaceRenameRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (item)
        {
            _RenameWorkspace(item);
        }
    }

    void TerminalPage::_WorkspaceActivateRowRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceSidebarRow& row)
    {
        if (!row)
        {
            return;
        }

        switch (row.Kind())
        {
        case TerminalApp::WorkspaceSidebarRowKind::Workspace:
            if (const auto item = row.Workspace())
            {
                _SelectWorkspace(item);
            }
            break;
        case TerminalApp::WorkspaceSidebarRowKind::Surface:
            if (const auto surface = row.Surface())
            {
                if (const auto tabIndex = _GetTabIndex(surface))
                {
                    _SelectTab(tabIndex.value());
                }
            }
            break;
        case TerminalApp::WorkspaceSidebarRowKind::Pane:
            if (const auto surface = row.Surface())
            {
                if (const auto tabIndex = _GetTabIndex(surface))
                {
                    _SelectTab(tabIndex.value());
                }
                if (const auto tabImpl = _GetTabImpl(surface))
                {
                    if (tabImpl->FocusPane(row.PaneId()))
                    {
                        _MarkWorkspaceNotificationsReadForActivePane(tabImpl);
                    }
                    _SyncWorkspaceSelection(surface);
                }
            }
            break;
        }
    }

    void TerminalPage::_ApplyWorkspaceRename(const TerminalApp::WorkspaceItemViewModel& item, const winrt::hstring& newTitle)
    {
        if (!item)
        {
            return;
        }
        const auto index = _FindWorkspaceIndex(item.WorkspaceId());
        if (index && _WorkspaceItems().GetAt(index.value()) == item)
        {
            winrt::get_self<WorkspaceItemViewModel>(item)->CustomName(_trimWorkspaceTitle(newTitle));
        }
    }

    void TerminalPage::_ApplySurfaceRename(const TerminalApp::Tab& surface, const winrt::hstring& newTitle)
    {
        if (!surface || !_GetTabIndex(surface))
        {
            return;
        }
        if (const auto tabImpl = _GetTabImpl(surface))
        {
            const auto trimmed = _trimWorkspaceTitle(newTitle);
            if (trimmed.empty())
            {
                tabImpl->ResetTabText();
            }
            else
            {
                tabImpl->SetTabText(trimmed);
            }
        }
    }

    void TerminalPage::_WorkspaceRenameSurfaceRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::Tab& surface)
    {
        if (!surface)
        {
            return;
        }
        if (_workspaceSidebar && _SidebarController().Enabled)
        {
            _CommitInlineRenameSurfaceTab(false);
            const auto sidebar = winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar);
            const auto wasExpanded = sidebar->IsExpanded();
            if (sidebar->BeginRenameSurface(surface))
            {
                if (wasExpanded != sidebar->IsExpanded())
                {
                    _UpdateWorkspaceTitleBar();
                }
                return;
            }
        }
        if (_BeginInlineRenameSurfaceTab(surface))
        {
            return;
        }
        const auto surfaceCopy = surface;
        const auto initialTitle = surfaceCopy.Title();
        const auto weakThis = get_weak();
        _OpenWorkspaceInputModal(
            L"\xE8AC",
            RS_(L"WorkspaceSidebar_RenameSurfaceDialogTitle"),
            RS_(L"WorkspaceSidebar_RenameDialogHint"),
            {},
            RS_(L"WorkspaceSidebar_RenameSurfaceDialogPlaceholder"),
            initialTitle,
            RS_(L"WorkspaceSidebar_RenameDialogSave"),
            RS_(L"WorkspaceSidebar_RenameDialogCancel"),
            [weakThis, surfaceCopy, initialTitle](const winrt::hstring& newTitle, winrt::hstring&) {
                if (const auto page = weakThis.get())
                {
                    const auto trimmed = _trimWorkspaceTitle(newTitle);
                    if (trimmed != _trimWorkspaceTitle(initialTitle))
                    {
                        page->_ApplySurfaceRename(surfaceCopy, trimmed);
                    }
                }
                return true;
            });
    }

    void TerminalPage::_WorkspaceSplitSurfaceRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::Tab& surface)
    {
        if (!surface)
        {
            return;
        }
        if (const auto tabIndex = _GetTabIndex(surface))
        {
            _SelectTab(tabIndex.value());
            _actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Duplicate } });
        }
    }

    void TerminalPage::_WorkspaceReorderRequested(const TerminalApp::WorkspaceItemViewModel& item, const uint32_t targetIndex)
    {
        if (!item)
        {
            return;
        }

        auto& workspaces = _workspaceFeatures->Workspaces();
        const auto currentIndex = workspaces.IndexOf(item.WorkspaceId());
        if (!currentIndex || targetIndex >= _WorkspaceItems().Size())
        {
            return;
        }

        uint32_t pinnedWorkspaceCount{};
        for (const auto& workspace : _WorkspaceItems())
        {
            pinnedWorkspaceCount += workspace.IsPinned() ? 1u : 0u;
        }
        const auto maximumPinnedIndex = pinnedWorkspaceCount == 0 ? 0u : pinnedWorkspaceCount - 1;
        const auto clampedIndex = item.IsPinned() ?
                                      std::min(targetIndex, maximumPinnedIndex) :
                                      std::max(targetIndex, pinnedWorkspaceCount);
        if (currentIndex.value() == clampedIndex)
        {
            return;
        }

        const auto wasReordering = std::exchange(_SidebarController().Reordering, true);
        auto restoreReordering = wil::scope_exit([&]() noexcept { _SidebarController().Reordering = wasReordering; });
        workspaces.Move(currentIndex.value(), clampedIndex);
        _SynchronizeFlatTabOrder();
    }

    void TerminalPage::_WorkspaceMoveSurfaceRequested(const TerminalApp::Tab& surface,
                                                      const TerminalApp::WorkspaceItemViewModel& targetWorkspace,
                                                      const std::optional<uint32_t> targetIndex)
    {
        if (!surface || !targetWorkspace)
        {
            return;
        }

        const auto wasReordering = std::exchange(_SidebarController().Reordering, true);
        auto restoreReordering = wil::scope_exit([&]() noexcept { _SidebarController().Reordering = wasReordering; });

        if (_workspaceFeatures->Workspaces().MoveSurfaceToWorkspace(surface, targetWorkspace.WorkspaceId(), targetIndex))
        {
            _SynchronizeFlatTabOrder();
            if (const auto tabIndex = _GetTabIndex(surface))
            {
                _SelectTab(tabIndex.value());
            }
            _RefreshWorkspaceNotifications();
            _RefreshWorkspaceListeningPorts();
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabs_SelectionChanged(const IInspectable& sender, const SelectionChangedEventArgs&)
    {
        if (_SidebarController().SyncingSelection || _removing || _rearranging)
        {
            return;
        }

        if (const auto list = sender.try_as<ListView>())
        {
            if (const auto tab = list.SelectedItem().try_as<TerminalApp::Tab>())
            {
                if (_surfaceTabInlineRename.Active)
                {
                    if (_surfaceTabInlineRename.Surface == tab)
                    {
                        return;
                    }
                    _CommitInlineRenameSurfaceTab(false);
                }
                if (const auto tabIndex = _GetTabIndex(tab))
                {
                    _SelectTab(tabIndex.value());
                }
            }
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabs_KeyDown(const IInspectable&, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (_surfaceTabInlineRename.Active)
        {
            return;
        }
        if (args.Key() == VirtualKey::F2 && _workspaceSurfaceTabs)
        {
            TerminalApp::Tab targetTab{ nullptr };
            if (const auto root = XamlRoot())
            {
                if (const auto focusedItem = WUX::Input::FocusManager::GetFocusedElement(root).try_as<ListViewItem>())
                {
                    targetTab = _workspaceSurfaceTabs.ItemFromContainer(focusedItem).try_as<TerminalApp::Tab>();
                }
            }
            if (!targetTab)
            {
                targetTab = _workspaceSurfaceTabs.SelectedItem().try_as<TerminalApp::Tab>();
            }
            if (targetTab)
            {
                args.Handled(true);
                if (!_BeginInlineRenameSurfaceTab(targetTab))
                {
                    _WorkspaceRenameSurfaceRequested(nullptr, targetTab);
                }
            }
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRename_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto tab = element.Tag().try_as<TerminalApp::Tab>())
            {
                if (!_BeginInlineRenameSurfaceTab(tab))
                {
                    _WorkspaceRenameSurfaceRequested(nullptr, tab);
                }
            }
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabSplit_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto tab = element.Tag().try_as<TerminalApp::Tab>())
            {
                _CommitInlineRenameSurfaceTab(false);
                _WorkspaceSplitSurfaceRequested(nullptr, tab);
            }
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabTitle_DoubleTapped(const IInspectable& sender, const WUX::Input::DoubleTappedRoutedEventArgs& args)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto tab = element.Tag().try_as<TerminalApp::Tab>())
            {
                args.Handled(true);
                if (!_BeginInlineRenameSurfaceTab(tab))
                {
                    _WorkspaceRenameSurfaceRequested(nullptr, tab);
                }
            }
        }
    }

    bool TerminalPage::_IsInlineRenamingSurfaceTab() const noexcept
    {
        return _surfaceTabInlineRename.Active;
    }

    Controls::TextBox TerminalPage::_ActiveSurfaceTabInlineRenameTextBox() const noexcept
    {
        return _surfaceTabInlineRename.Active ? _surfaceTabInlineRename.TextBox : nullptr;
    }

    bool TerminalPage::_BeginInlineRenameSurfaceTab(const TerminalApp::Tab& surface)
    {
        if (!surface)
        {
            return false;
        }
        if (_surfaceTabInlineRename.Active)
        {
            if (_surfaceTabInlineRename.Surface == surface)
            {
                if (_surfaceTabInlineRename.TextBox)
                {
                    _surfaceTabInlineRename.TextBox.Focus(FocusState::Programmatic);
                    _surfaceTabInlineRename.TextBox.SelectAll();
                }
                return true;
            }
            _CommitInlineRenameSurfaceTab(false);
        }
        if (!_SidebarController().Enabled ||
            !_workspaceSurfaceTabBar ||
            _workspaceSurfaceTabBar.Visibility() != Visibility::Visible ||
            !_workspaceSurfaceTabs)
        {
            return false;
        }

        const auto items = _workspaceSurfaceTabs.ItemsSource().try_as<Windows::Foundation::Collections::IVector<TerminalApp::Tab>>();
        uint32_t surfaceIndex{};
        if (!items || !items.IndexOf(surface, surfaceIndex))
        {
            return false;
        }

        if (_workspaceSidebar)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->CommitInlineRename(false);
        }

        _workspaceSurfaceTabBar.UpdateLayout();
        _workspaceSurfaceTabs.ScrollIntoView(surface);
        _workspaceSurfaceTabs.UpdateLayout();

        auto container = _workspaceSurfaceTabs.ContainerFromItem(surface).try_as<ListViewItem>();
        if (!container)
        {
            container = _workspaceSurfaceTabs.ContainerFromIndex(gsl::narrow_cast<int32_t>(surfaceIndex)).try_as<ListViewItem>();
        }
        if (!container)
        {
            return false;
        }

        const auto templateRoot = container.ContentTemplateRoot();
        const auto searchRoot = templateRoot ? templateRoot.as<DependencyObject>() : container.as<DependencyObject>();
        const auto titleElement = _findNamedDescendant(searchRoot, L"WorkspaceSurfaceTabTitleText").try_as<UIElement>();
        const auto textBox = _findNamedDescendant(searchRoot, L"WorkspaceSurfaceTabRenameTextBox").try_as<Controls::TextBox>();
        if (!titleElement || !textBox)
        {
            return false;
        }

        const auto initialTitle = surface.Title();
        _surfaceTabInlineRename.Active = true;
        _surfaceTabInlineRename.PressedEnter = false;
        _surfaceTabInlineRename.AwaitingInitialFocus = true;
        ++_surfaceTabInlineRename.Generation;
        _surfaceTabInlineRename.Surface = surface;
        _surfaceTabInlineRename.InitialText = initialTitle;
        _surfaceTabInlineRename.TitleElement = titleElement;
        _surfaceTabInlineRename.TextBox = textBox;

        textBox.PlaceholderText(RS_(L"WorkspaceSidebar_RenameSurfaceDialogPlaceholder"));
        Automation::AutomationProperties::SetName(textBox, RS_(L"WorkspaceSidebar_RenameSurfaceDialogTitle"));
        textBox.Text(initialTitle);

        titleElement.Visibility(Visibility::Collapsed);
        textBox.Visibility(Visibility::Visible);
        textBox.Focus(FocusState::Programmatic);
        textBox.SelectAll();

        // Re-assert focus on a low-priority tick so ContextMenu/MenuFlyout dismissal or
        // double-click PointerReleased cannot steal focus back to the ListViewItem.
        if (const auto dispatcher = Dispatcher())
        {
            const auto weakThis = get_weak();
            const auto generation = _surfaceTabInlineRename.Generation;
            dispatcher.RunAsync(CoreDispatcherPriority::Low, [weakThis, generation]() {
                if (const auto page = weakThis.get();
                    page && page->_surfaceTabInlineRename.Active && page->_surfaceTabInlineRename.Generation == generation)
                {
                    page->_surfaceTabInlineRename.AwaitingInitialFocus = false;
                    if (const auto box = page->_surfaceTabInlineRename.TextBox; box && box.FocusState() == FocusState::Unfocused)
                    {
                        box.Focus(FocusState::Programmatic);
                        if (box.Text() == page->_surfaceTabInlineRename.InitialText)
                        {
                            box.SelectAll();
                        }
                    }
                }
            });
        }
        else
        {
            _surfaceTabInlineRename.AwaitingInitialFocus = false;
        }

        return true;
    }

    void TerminalPage::_CommitInlineRenameSurfaceTab(const bool restoreFocus)
    {
        _EndInlineRenameSurfaceTab(true, restoreFocus);
    }

    void TerminalPage::_CancelInlineRenameSurfaceTab(const bool restoreFocus)
    {
        _EndInlineRenameSurfaceTab(false, restoreFocus);
    }

    void TerminalPage::_EndInlineRenameSurfaceTab(const bool commit, const bool restoreFocus)
    {
        if (!_surfaceTabInlineRename.Active)
        {
            return;
        }

        auto state = std::exchange(_surfaceTabInlineRename, SurfaceTabInlineRenameState{});
        _surfaceTabInlineRename.Generation = state.Generation + 1;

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

        if (commit && state.Surface)
        {
            const auto trimmed = _trimWorkspaceTitle(committedText);
            if (trimmed != _trimWorkspaceTitle(state.InitialText))
            {
                _ApplySurfaceRename(state.Surface, trimmed);
            }
        }

        if (restoreFocus)
        {
            _FocusCurrentTab(true);
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_DoubleTapped(const IInspectable&, const WUX::Input::DoubleTappedRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_KeyDown(const IInspectable& sender, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (!_surfaceTabInlineRename.Active || sender.try_as<Controls::TextBox>() != _surfaceTabInlineRename.TextBox)
        {
            return;
        }
        _surfaceTabInlineRename.AwaitingInitialFocus = false;
        // Use Key() rather than OriginalKey() so active IME compositions (VirtualKey::ProcessKey)
        // commit/cancel cleanly without prematurely submitting or dismissing the inline editor.
        switch (args.Key())
        {
        case VirtualKey::Enter:
            _surfaceTabInlineRename.PressedEnter = true;
            args.Handled(true);
            break;
        case VirtualKey::Escape:
            args.Handled(true);
            _CancelInlineRenameSurfaceTab(true);
            break;
        case VirtualKey::Left:
        case VirtualKey::Right:
        case VirtualKey::Up:
        case VirtualKey::Down:
        case VirtualKey::Home:
        case VirtualKey::End:
        case VirtualKey::Delete:
            args.Handled(true);
            break;
        default:
            break;
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_KeyUp(const IInspectable& sender, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (!_surfaceTabInlineRename.Active || sender.try_as<Controls::TextBox>() != _surfaceTabInlineRename.TextBox)
        {
            return;
        }
        if (args.Key() == VirtualKey::Enter && _surfaceTabInlineRename.PressedEnter)
        {
            _surfaceTabInlineRename.PressedEnter = false;
            args.Handled(true);
            _CommitInlineRenameSurfaceTab(true);
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_LostFocus(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (!_surfaceTabInlineRename.Active)
        {
            return;
        }
        const auto textBox = sender.try_as<Controls::TextBox>();
        if (!textBox || textBox != _surfaceTabInlineRename.TextBox)
        {
            return;
        }
        if (const auto flyout = textBox.ContextFlyout(); flyout && flyout.IsOpen())
        {
            return;
        }
        if (_surfaceTabInlineRename.AwaitingInitialFocus)
        {
            textBox.Focus(FocusState::Programmatic);
            if (textBox.Text() == _surfaceTabInlineRename.InitialText)
            {
                textBox.SelectAll();
            }
            return;
        }
        _CommitInlineRenameSurfaceTab(false);
    }

    void TerminalPage::_WorkspaceSurfaceTabClose_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto tab = element.Tag().try_as<TerminalApp::Tab>())
            {
                _HandleCloseTabRequested(tab);
            }
        }
    }

    void TerminalPage::_WorkspaceSurfaceNewTab_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (const auto item = _WorkspaceItemForTab(_GetFocusedTab()))
        {
            _OpenNewWorkspaceSurface(item);
        }
    }

    void TerminalPage::_WorkspaceConfigureAgentResumeRequested(const TerminalApp::WorkspaceSidebar&,
                                                               const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return;
        }

        const auto workspaceItem = item;
        const auto weakThis = get_weak();
        _OpenWorkspaceInputModal(
            L"\xE943",
            RS_(L"WorkspaceSidebar_AgentConfigureDialogTitle"),
            RS_(L"WorkspaceSidebar_AgentConfigureDialogHint"),
            RS_(L"WorkspaceSidebar_AgentConfigureDialogHeader"),
            RS_(L"WorkspaceSidebar_AgentConfigureDialogPlaceholder"),
            workspaceItem.AgentResumeSessionId(),
            RS_(L"WorkspaceSidebar_AgentConfigureDialogSave"),
            RS_(L"WorkspaceSidebar_AgentDialogCancel"),
            [weakThis, workspaceItem](const winrt::hstring& inputText, winrt::hstring& errorOut) {
                const auto sessionId = WorkspaceAgentResume::NormalizeCodexSessionId(inputText);
                if (sessionId.empty())
                {
                    errorOut = RS_(L"WorkspaceSidebar_AgentInvalidSessionDialogBody");
                    return false;
                }

                if (const auto page = weakThis.get())
                {
                    const auto index = page->_FindWorkspaceIndex(workspaceItem.WorkspaceId());
                    if (index && page->_WorkspaceItems().GetAt(index.value()) == workspaceItem)
                    {
                        auto workingDirectory = workspaceItem.WorkingDirectory();
                        if (!Utils::IsValidDirectory(workingDirectory.c_str()))
                        {
                            workingDirectory.clear();
                        }
                        workspaceItem.ConfigureAgentResume(WorkspaceAgentResume::CodexProvider, sessionId, workingDirectory);
                    }
                }
                return true;
            });
    }

    safe_void_coroutine TerminalPage::_WorkspaceResumeAgentRequested(const TerminalApp::WorkspaceSidebar&,
                                                                     const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            co_return;
        }

        AgentResumeInfo info{};
        info.Version = WorkspaceAgentResume::CurrentVersion;
        info.WorkspaceId = item.WorkspaceId();
        info.Provider = item.AgentResumeProvider();
        info.SessionId = item.AgentResumeSessionId();
        info.WorkingDirectory = item.AgentResumeWorkingDirectory();
        info.RequiresConfirmation = true;
        if (!WorkspaceAgentResume::IsSupported(info))
        {
            co_return;
        }

        const auto presenter = _dialogPresenter.get();
        if (!presenter)
        {
            co_return;
        }

        const auto workingDirectory = info.WorkingDirectory.empty() ? item.WorkingDirectory() : info.WorkingDirectory;
        const auto workspaceId = info.WorkspaceId;
        const auto weakThis = get_weak();

        ContentDialog dialog{};
        dialog.Title(box_value(RS_(L"WorkspaceSidebar_AgentResumeDialogTitle")));
        dialog.Content(box_value(RS_fmt(L"WorkspaceSidebar_AgentResumeDialogBody", info.SessionId)));
        dialog.PrimaryButtonText(RS_(L"WorkspaceSidebar_AgentResumeDialogConfirm"));
        dialog.CloseButtonText(RS_(L"WorkspaceSidebar_AgentDialogCancel"));
        dialog.DefaultButton(ContentDialogButton::Close);
        if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary)
        {
            co_return;
        }

        const auto codexCliPath = WorkspaceAgentResume::ResolveCodexCliPath();
        const auto commandProcessorPath = WorkspaceAgentResume::ResolveSystemCommandProcessorPath();
        if (codexCliPath.empty() || commandProcessorPath.empty())
        {
            ContentDialog errorDialog{};
            errorDialog.Title(box_value(RS_(L"WorkspaceSidebar_AgentCliMissingDialogTitle")));
            errorDialog.Content(box_value(RS_(L"WorkspaceSidebar_AgentCliMissingDialogBody")));
            errorDialog.CloseButtonText(RS_(L"Ok"));
            co_await presenter.ShowDialog(errorDialog);
            co_return;
        }

        const auto page = weakThis.get();
        if (!page)
        {
            co_return;
        }

        TerminalApp::WorkspaceItemViewModel workspaceItem{ nullptr };
        for (const auto& candidate : page->_WorkspaceItems())
        {
            if (candidate.WorkspaceId() == workspaceId)
            {
                workspaceItem = candidate;
                break;
            }
        }
        if (!workspaceItem)
        {
            co_return;
        }

        const auto tab = workspaceItem.SourceTab();
        uint32_t tabIndex{};
        if (!tab || !page->_tabs.IndexOf(tab, tabIndex))
        {
            co_return;
        }

        NewTerminalArgs args{};
        args.Commandline(WorkspaceAgentResume::BuildCommandline(info, commandProcessorPath, codexCliPath));
        args.Elevate(false);
        if (Utils::IsValidDirectory(workingDirectory.c_str()))
        {
            args.StartingDirectory(workingDirectory);
        }

        page->_SelectTab(tabIndex);
        if (const auto newPane = page->_MakePane(args, nullptr, nullptr, true, workspaceId))
        {
            page->_SplitPane(TerminalPage::_GetTabImpl(tab), SplitDirection::Automatic, 0.5f, newPane, workspaceId);
        }
        co_return;
    }


    void TerminalPage::_WorkspaceClearAgentResumeRequested(const TerminalApp::WorkspaceSidebar&,
                                                           const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (item)
        {
            item.ClearAgentResume();
        }
    }

    void TerminalPage::_WorkspaceActivateNotificationRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceItemViewModel& item)
    {
        _FocusWorkspaceNotification(item);
    }

    void TerminalPage::_WorkspaceActivateNotificationItemRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceNotification& notification)
    {
        if (const auto item = _WorkspaceItemForNotification(notification))
        {
            _FocusWorkspaceNotification(item, notification);
        }
    }

    void TerminalPage::_WorkspaceMarkNotificationsReadRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceItemViewModel& item)
    {
        _MarkWorkspaceNotificationsRead(item);
    }

    void TerminalPage::_WorkspaceClearNotificationHistoryRequested(const TerminalApp::WorkspaceSidebar&, const TerminalApp::WorkspaceItemViewModel& item)
    {
        _ClearWorkspaceNotificationHistory(item);
    }

    void TerminalPage::_WorkspaceMarkAllNotificationsReadRequested(const TerminalApp::WorkspaceSidebar&, const IInspectable&)
    {
        _MarkAllWorkspaceNotificationsRead();
    }

    void TerminalPage::_WorkspaceClearAllNotificationHistoryRequested(const TerminalApp::WorkspaceSidebar&, const IInspectable&)
    {
        _ClearAllWorkspaceNotificationHistory();
    }

    void TerminalPage::_WorkspaceJumpToNextAttentionRequested(const TerminalApp::WorkspaceSidebar&, const IInspectable&)
    {
        _FocusLatestWorkspaceNotification();
    }

    bool TerminalPage::_IsDesktopUsageFeatureEnabled() noexcept
    {
        wchar_t envBuf[32]{};
        const auto envLen = GetEnvironmentVariableW(L"DUBHE_ENABLE_USAGE", envBuf, static_cast<DWORD>(std::size(envBuf)));
        if (envLen > 0 && envLen < std::size(envBuf))
        {
            std::wstring_view raw{ envBuf, envLen };
            while (!raw.empty() && (raw.front() == L' ' || raw.front() == L'\t'))
            {
                raw.remove_prefix(1);
            }
            while (!raw.empty() && (raw.back() == L' ' || raw.back() == L'\t'))
            {
                raw.remove_suffix(1);
            }
            if (til::equals_insensitive_ascii(raw, L"1") ||
                til::equals_insensitive_ascii(raw, L"true") ||
                til::equals_insensitive_ascii(raw, L"yes") ||
                til::equals_insensitive_ascii(raw, L"on"))
            {
                return true;
            }
            if (til::equals_insensitive_ascii(raw, L"0") ||
                til::equals_insensitive_ascii(raw, L"false") ||
                til::equals_insensitive_ascii(raw, L"no") ||
                til::equals_insensitive_ascii(raw, L"off"))
            {
                return false;
            }
        }

        try
        {
            const auto settingsDir = CascadiaSettings::SettingsDirectory();
            if (!settingsDir.empty())
            {
                std::error_code ec;
                const auto marker = std::filesystem::path{ std::wstring_view{ settingsDir } } / L".enable-usage";
                if (std::filesystem::exists(marker, ec) && !ec)
                {
                    return true;
                }
            }
        }
        catch (...)
        {
        }

        return false;
    }

    void TerminalPage::_ToggleUsageOverlay()
    {
        if (!_desktopUsageFeatureEnabled)
        {
            return;
        }
        _SetUsageOverlayOpen(!_usageOverlayOpen);
    }

    void TerminalPage::_SetUsageOverlayOpen(const bool open)
    {
        if (open)
        {
            if (!_desktopUsageFeatureEnabled)
            {
                return;
            }
            if (_workspaceSidebar)
            {
                winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->CommitInlineRename(false);
            }
            _CommitInlineRenameSurfaceTab(false);
            if (_workspaceInputOverlayOpen)
            {
                _CloseWorkspaceInputModal(false);
            }
            if (!_usageOverlayLoaded)
            {
                // Materialize the lazy x:Load="False" floating overlay on first open.
                FindName(L"UsageOverlayRoot");
                _usageOverlayLoaded = true;
            }
            _usageOverlayOpen = true;
            UsageOverlayRoot().Visibility(Visibility::Visible);
            _RenderUsageOverlay();
            _RefreshUsageOverlayAsync(true);
            UsageCloseButton().Focus(FocusState::Programmatic);
        }
        else
        {
            _usageOverlayOpen = false;
            if (_usageOverlayLoaded)
            {
                UsageOverlayRoot().Visibility(Visibility::Collapsed);
            }
            _FocusCurrentTab(true);
        }
    }

    safe_void_coroutine TerminalPage::_RefreshUsageOverlayAsync(const bool updateOverlayUi)
    {
        if (!_desktopUsageFeatureEnabled)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        const auto generation = ++_usageRefreshGeneration;
        co_await winrt::resume_background();
        auto snapshot = WorkspaceUsageInspector::InspectCurrentUser();
        co_await wil::resume_foreground(dispatcher);

        if (const auto page = weakThis.get())
        {
            if (generation != page->_usageRefreshGeneration)
            {
                co_return;
            }
            page->_usageSnapshot = std::move(snapshot);
            if (page->_workspaceSidebar)
            {
                const auto sidebarImpl = winrt::get_self<implementation::WorkspaceSidebar>(page->_workspaceSidebar);
                if (page->_usageSnapshot.TotalLast24hTokens > 0)
                {
                    sidebarImpl->UpdateUsageFooterSummary(winrt::hstring{ RS_fmt(L"WorkspaceSidebar_UsageFooterWithTokens", WorkspaceUsageInspector::FormatTokens(page->_usageSnapshot.TotalLast24hTokens)) });
                }
                else
                {
                    sidebarImpl->UpdateUsageFooterSummary({});
                }
            }
            if (updateOverlayUi && page->_usageOverlayLoaded && page->_usageOverlayOpen)
            {
                page->_RenderUsageOverlay();
            }
        }
    }

    void TerminalPage::_RenderUsageOverlay()
    {
        if (!_usageOverlayLoaded)
        {
            return;
        }

        const auto& snap = _usageSnapshot;
        const auto activePillBg = SolidColorBrush{ ColorHelper::FromArgb(0x20, 0xFF, 0xFF, 0xFF) };
        const auto transparentBg = SolidColorBrush{ Colors::Transparent() };
        const auto primaryFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0xEE, 0xF2, 0xF8) };
        const auto mutedFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x66, 0x70, 0x85) };

        const auto styleToggle = [&](const Button& btn, const bool active) {
            btn.Background(active ? activePillBg : transparentBg);
            btn.Foreground(active ? primaryFg : mutedFg);
        };

        UsageTitleText().Text(RS_(L"UsageOverlay_Title"));
        UsageFilterAllButton().Content(box_value(RS_(L"UsageOverlay_FilterAll")));
        styleToggle(UsageRange1dButton(), !_usageRange7d);
        styleToggle(UsageRange7dButton(), _usageRange7d);
        styleToggle(UsageFilterAllButton(), _usageProviderFilter == L"all");
        styleToggle(UsageFilterClaudeButton(), _usageProviderFilter == L"claude");
        styleToggle(UsageFilterCodexButton(), _usageProviderFilter == L"codex");
        styleToggle(UsageFilterAgyButton(), _usageProviderFilter == L"agy");

        UsageTokensKickerText().Text(_usageRange7d ? RS_(L"UsageOverlay_TokensLast7d") : RS_(L"UsageOverlay_TokensLast24h"));
        UsageScopeBadgeText().Text(_usageProviderFilter == L"all"    ? L"3 agents" :
                                   _usageProviderFilter == L"claude" ? L"CLAUDE" :
                                   _usageProviderFilter == L"codex"  ? L"CODEX" :
                                                                       L"AGY");

        // Build bar chart from 24h or 7d buckets
        const auto barChartGrid = UsageBarChartGrid();
        const auto axisGrid = UsageChartAxisGrid();
        barChartGrid.Children().Clear();
        barChartGrid.ColumnDefinitions().Clear();
        axisGrid.Children().Clear();
        axisGrid.ColumnDefinitions().Clear();

        const size_t bucketCount = _usageRange7d ? snap.Buckets7d.size() : snap.Buckets24h.size();
        std::vector<uint64_t> values(bucketCount, 0);
        uint64_t totalWindowTokens = 0;
        uint64_t maxVal = 0;
        size_t peakIdx = 0;
        for (size_t i = 0; i < bucketCount; ++i)
        {
            const auto& bucket = _usageRange7d ? snap.Buckets7d[i] : snap.Buckets24h[i];
            const auto v = bucket.TokensForProvider(_usageProviderFilter);
            values[i] = v;
            totalWindowTokens += v;
            if (v > maxVal)
            {
                maxVal = v;
                peakIdx = i;
            }
        }

        UsageHeroTokensText().Text(WorkspaceUsageInspector::FormatTokens(totalWindowTokens));
        const auto& peakBucket = _usageRange7d ? snap.Buckets7d[peakIdx] : snap.Buckets24h[peakIdx];
        const auto peakLabel = peakBucket.Label.empty() ? std::wstring{ L"--" } : peakBucket.Label;
        UsagePeakSubtitleText().Text(winrt::hstring{ RS_fmt(_usageRange7d ? L"UsageOverlay_PeakDay" : L"UsageOverlay_PeakHour",
                                                            peakLabel,
                                                            WorkspaceUsageInspector::FormatTokens(maxVal)) });

        const auto makeBarBrush = [](const bool isPeak) {
            LinearGradientBrush brush{};
            brush.StartPoint({ 0.0, 0.0 });
            brush.EndPoint({ 0.0, 1.0 });
            GradientStop s0{};
            s0.Offset(0.0);
            s0.Color(isPeak ? ColorHelper::FromArgb(0xFF, 0xC3, 0xD6, 0xFF) : ColorHelper::FromArgb(0xFF, 0x9D, 0xB9, 0xFF));
            GradientStop s1{};
            s1.Offset(0.55);
            s1.Color(isPeak ? ColorHelper::FromArgb(0xFF, 0x7A, 0xA2, 0xF7) : ColorHelper::FromArgb(0xFF, 0x68, 0x8A, 0xE8));
            GradientStop s2{};
            s2.Offset(1.0);
            s2.Color(isPeak ? ColorHelper::FromArgb(0xFF, 0x4D, 0x6F, 0xD6) : ColorHelper::FromArgb(0xFF, 0x3D, 0x56, 0xA8));
            brush.GradientStops().Append(s0);
            brush.GradientStops().Append(s1);
            brush.GradientStops().Append(s2);
            return brush;
        };
        const auto zeroDotBrush = SolidColorBrush{ ColorHelper::FromArgb(0x40, 0x94, 0xA3, 0xB8) };

        for (size_t i = 0; i < bucketCount; ++i)
        {
            ColumnDefinition col{};
            col.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            barChartGrid.ColumnDefinitions().Append(col);

            const auto& bucket = _usageRange7d ? snap.Buckets7d[i] : snap.Buckets24h[i];
            const auto val = values[i];
            Grid barSlot{};
            barSlot.Background(transparentBg);
            Grid::SetColumn(barSlot, gsl::narrow_cast<int32_t>(i));

            const auto tipText = fmt::format(L"{} · {} tokens (Claude {} · Codex {} · AGY {})",
                                             bucket.DateLabel.empty() ? bucket.Label : bucket.DateLabel,
                                             WorkspaceUsageInspector::FormatTokens(val),
                                             WorkspaceUsageInspector::FormatTokens(bucket.ClaudeTokens),
                                             WorkspaceUsageInspector::FormatTokens(bucket.CodexTokens),
                                             WorkspaceUsageInspector::FormatTokens(bucket.AgyTokens));
            ToolTipService::SetToolTip(barSlot, box_value(winrt::hstring{ tipText }));

            if (val == 0 || maxVal == 0)
            {
                Border dot{};
                dot.Width(_usageRange7d ? 10.0 : 5.0);
                dot.Height(3.0);
                dot.CornerRadius({ 1.5, 1.5, 1.5, 1.5 });
                dot.HorizontalAlignment(HorizontalAlignment::Center);
                dot.VerticalAlignment(VerticalAlignment::Bottom);
                dot.Background(zeroDotBrush);
                barSlot.Children().Append(dot);
            }
            else
            {
                const double pct = std::clamp(static_cast<double>(val) * 100.0 / static_cast<double>(maxVal), 8.0, 100.0);
                RowDefinition emptyRow{};
                emptyRow.Height(GridLengthHelper::FromValueAndType(std::max(0.0, 100.0 - pct), GridUnitType::Star));
                RowDefinition fillRow{};
                fillRow.Height(GridLengthHelper::FromValueAndType(pct, GridUnitType::Star));
                barSlot.RowDefinitions().Append(emptyRow);
                barSlot.RowDefinitions().Append(fillRow);

                Border pill{};
                pill.MaxWidth(_usageRange7d ? 22.0 : 10.0);
                pill.HorizontalAlignment(HorizontalAlignment::Stretch);
                pill.VerticalAlignment(VerticalAlignment::Stretch);
                pill.Margin({ 1.5, 0.0, 1.5, 0.0 });
                pill.CornerRadius({ 5.0, 5.0, 2.0, 2.0 });
                pill.Background(makeBarBrush(i == peakIdx));
                Grid::SetRow(pill, 1);
                barSlot.Children().Append(pill);
            }
            barChartGrid.Children().Append(barSlot);
        }

        // Sparse x-axis labels
        const std::vector<size_t> axisIndices = _usageRange7d ?
                                                    std::vector<size_t>{ 0, 1, 2, 3, 4, 5, 6 } :
                                                    std::vector<size_t>{ 0, 6, 12, 18, 23 };
        for (size_t idx = 0; idx < axisIndices.size(); ++idx)
        {
            ColumnDefinition col{};
            col.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            axisGrid.ColumnDefinitions().Append(col);

            const auto& bucket = _usageRange7d ? snap.Buckets7d[axisIndices[idx]] : snap.Buckets24h[axisIndices[idx]];
            TextBlock label{};
            label.FontFamily(Windows::UI::Xaml::Media::FontFamily{ L"Consolas" });
            label.FontSize(10.0);
            label.Foreground(mutedFg);
            label.Text(bucket.Label);
            label.HorizontalAlignment(idx == 0 ? HorizontalAlignment::Left :
                                      idx + 1 == axisIndices.size() ? HorizontalAlignment::Right :
                                                                      HorizontalAlignment::Center);
            Grid::SetColumn(label, gsl::narrow_cast<int32_t>(idx));
            axisGrid.Children().Append(label);
        }

        // Build By Model list
        UsageByModelKickerText().Text(RS_(L"UsageOverlay_ByModel"));
        const auto modelsPanel = UsageModelsListPanel();
        modelsPanel.Children().Clear();

        const auto& rawModels = _usageRange7d ? snap.Models7d : snap.Models24h;
        std::vector<const UsageModelEntry*> filteredModels;
        uint64_t maxModelTokens = 0;
        for (const auto& entry : rawModels)
        {
            if (_usageProviderFilter == L"all" || entry.Provider == _usageProviderFilter)
            {
                filteredModels.push_back(&entry);
                maxModelTokens = std::max(maxModelTokens, entry.TotalTokens);
                if (filteredModels.size() >= 6)
                {
                    break;
                }
            }
        }

        UsageModelCountText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_ModelCount", filteredModels.size()) });
        if (filteredModels.empty())
        {
            TextBlock emptyText{};
            emptyText.Text(RS_(L"UsageOverlay_NoModels"));
            emptyText.FontSize(11.5);
            emptyText.Foreground(mutedFg);
            emptyText.Margin({ 0.0, 28.0, 0.0, 0.0 });
            emptyText.HorizontalAlignment(HorizontalAlignment::Center);
            modelsPanel.Children().Append(emptyText);
        }
        else
        {
            const auto trackBg = SolidColorBrush{ ColorHelper::FromArgb(0x12, 0xFF, 0xFF, 0xFF) };
            const auto secondaryFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x98, 0xA2, 0xB3) };

            for (size_t i = 0; i < filteredModels.size(); ++i)
            {
                const auto& m = *filteredModels[i];
                Color swatchColor = ColorHelper::FromArgb(0xFF, 0x7A, 0xA2, 0xF7);
                if (m.Provider == L"claude")
                {
                    swatchColor = (i == 0) ? ColorHelper::FromArgb(0xFF, 0xE0, 0x82, 0x56) : ColorHelper::FromArgb(0xFF, 0xE7, 0xA3, 0x4B);
                }
                else if (m.Provider == L"codex")
                {
                    swatchColor = ColorHelper::FromArgb(0xFF, 0x3D, 0xDC, 0x97);
                }
                const auto swatchBrush = SolidColorBrush{ swatchColor };

                StackPanel row{};
                row.Spacing(4.0);
                const auto modelTip = fmt::format(L"{} ({})\nIn: {} · Out: {} · Cache: {} · Est. {}",
                                                  m.Model,
                                                  m.Provider,
                                                  WorkspaceUsageInspector::FormatTokens(m.InputTokens),
                                                  WorkspaceUsageInspector::FormatTokens(m.OutputTokens),
                                                  WorkspaceUsageInspector::FormatTokens(m.CacheReadTokens),
                                                  WorkspaceUsageInspector::FormatUsd(m.EstimatedCostUsd));
                ToolTipService::SetToolTip(row, box_value(winrt::hstring{ modelTip }));

                Grid head{};
                ColumnDefinition c0{};
                c0.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                ColumnDefinition c1{};
                c1.Width(GridLengthHelper::Auto());
                head.ColumnDefinitions().Append(c0);
                head.ColumnDefinitions().Append(c1);

                StackPanel nameWrap{};
                nameWrap.Orientation(Orientation::Horizontal);
                nameWrap.Spacing(7.0);
                Border swatch{};
                swatch.Width(8.0);
                swatch.Height(8.0);
                swatch.CornerRadius({ 2.5, 2.5, 2.5, 2.5 });
                swatch.VerticalAlignment(VerticalAlignment::Center);
                swatch.Background(swatchBrush);
                TextBlock nameText{};
                nameText.FontFamily(Windows::UI::Xaml::Media::FontFamily{ L"Consolas" });
                nameText.FontSize(11.5);
                nameText.Foreground(primaryFg);
                nameText.Text(m.Model);
                nameText.TextTrimming(TextTrimming::CharacterEllipsis);
                nameWrap.Children().Append(swatch);
                nameWrap.Children().Append(nameText);
                Grid::SetColumn(nameWrap, 0);

                TextBlock valText{};
                valText.FontFamily(Windows::UI::Xaml::Media::FontFamily{ L"Consolas" });
                valText.FontSize(11.5);
                valText.FontWeight(FontWeights::SemiBold());
                valText.Foreground(secondaryFg);
                valText.Text(WorkspaceUsageInspector::FormatTokens(m.TotalTokens));
                Grid::SetColumn(valText, 1);

                head.Children().Append(nameWrap);
                head.Children().Append(valText);

                const double pct = maxModelTokens > 0 ? std::clamp(static_cast<double>(m.TotalTokens) * 100.0 / static_cast<double>(maxModelTokens), 4.0, 100.0) : 0.0;
                Grid track{};
                track.Height(4.0);
                track.CornerRadius({ 2.0, 2.0, 2.0, 2.0 });
                track.Background(trackBg);
                ColumnDefinition fCol{};
                fCol.Width(GridLengthHelper::FromValueAndType(pct, GridUnitType::Star));
                ColumnDefinition rCol{};
                rCol.Width(GridLengthHelper::FromValueAndType(std::max(0.0, 100.0 - pct), GridUnitType::Star));
                track.ColumnDefinitions().Append(fCol);
                track.ColumnDefinitions().Append(rCol);
                Border fill{};
                fill.CornerRadius({ 2.0, 2.0, 2.0, 2.0 });
                fill.Background(swatchBrush);
                Grid::SetColumn(fill, 0);
                track.Children().Append(fill);

                row.Children().Append(head);
                row.Children().Append(track);
                modelsPanel.Children().Append(row);
            }
        }

        const auto setBarPct = [](const ColumnDefinition& fillCol, const ColumnDefinition& restCol, const double pct) {
            const auto clamped = std::clamp(pct, 0.0, 100.0);
            fillCol.Width(GridLengthHelper::FromValueAndType(clamped, GridUnitType::Star));
            restCol.Width(GridLengthHelper::FromValueAndType(100.0 - clamped, GridUnitType::Star));
        };

        // Bottom Card 1: Claude
        UsageClaudeBadgeText().Text(RS_(L"UsageOverlay_BadgeEstimate"));
        UsageClaudeUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(snap.Claude.UpdatedAtMs, snap.GeneratedAtMs));
        UsageClaudeCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
        setBarPct(UsageClaudeCacheFillCol(), UsageClaudeCacheRestCol(), static_cast<double>(snap.Claude.CacheHitPercent));
        UsageClaudeCachePctText().Text(fmt::format(L"{}%", snap.Claude.CacheHitPercent));
        UsageClaudeCostLabel().Text(RS_(L"UsageOverlay_EstWeeklyCost"));
        UsageClaudeCostText().Text(WorkspaceUsageInspector::FormatUsd(snap.Claude.EstimatedCostWeekUsd));
        UsageClaudeTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageClaudeTokensText().Text(fmt::format(L"{} / {}",
                                                 WorkspaceUsageInspector::FormatTokens(snap.Claude.Last24hTokens),
                                                 WorkspaceUsageInspector::FormatTokens(snap.Claude.WeekTokens)));

        // Bottom Card 2: Codex
        const bool hasLiveCodexQuota = snap.Codex.SecondaryLimit.Valid || snap.Codex.PrimaryLimit.Valid;
        UsageCodexBadgeText().Text(hasLiveCodexQuota ? RS_(L"UsageOverlay_BadgeLiveQuota") : RS_(L"UsageOverlay_BadgeEstimate"));
        const auto codexAgeTs = snap.Codex.RateLimitsUpdatedAtMs > 0 ? snap.Codex.RateLimitsUpdatedAtMs : snap.Codex.UpdatedAtMs;
        UsageCodexUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(codexAgeTs, snap.GeneratedAtMs));

        UsageCodexWeeklyRow().Visibility(snap.Codex.SecondaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (snap.Codex.SecondaryLimit.Valid)
        {
            UsageCodexWeeklyLabel().Text(RS_(L"UsageOverlay_WeeklyQuota"));
            setBarPct(UsageCodexWeeklyFillCol(), UsageCodexWeeklyRestCol(), snap.Codex.SecondaryLimit.UsedPercent);
            UsageCodexWeeklyPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(snap.Codex.SecondaryLimit.UsedPercent))));
            UsageCodexWeeklyResetText().Text(WorkspaceUsageInspector::FormatResetCountdown(snap.Codex.SecondaryLimit.ResetsAtMs, snap.GeneratedAtMs));
        }
        UsageCodex5hRow().Visibility(snap.Codex.PrimaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (snap.Codex.PrimaryLimit.Valid)
        {
            UsageCodex5hLabel().Text(RS_(L"UsageOverlay_Window5h"));
            setBarPct(UsageCodex5hFillCol(), UsageCodex5hRestCol(), snap.Codex.PrimaryLimit.UsedPercent);
            UsageCodex5hPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(snap.Codex.PrimaryLimit.UsedPercent))));
            UsageCodex5hResetText().Text(WorkspaceUsageInspector::FormatResetCountdown(snap.Codex.PrimaryLimit.ResetsAtMs, snap.GeneratedAtMs));
        }
        UsageCodexCacheFallbackRow().Visibility(hasLiveCodexQuota ? Visibility::Collapsed : Visibility::Visible);
        if (!hasLiveCodexQuota)
        {
            UsageCodexCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
            setBarPct(UsageCodexCacheFillCol(), UsageCodexCacheRestCol(), static_cast<double>(snap.Codex.CacheHitPercent));
            UsageCodexCachePctText().Text(fmt::format(L"{}%", snap.Codex.CacheHitPercent));
        }
        UsageCodexCostLabel().Text(RS_(L"UsageOverlay_EstWeeklyCost"));
        UsageCodexCostText().Text(fmt::format(L"{} · {}",
                                              WorkspaceUsageInspector::FormatUsd(snap.Codex.EstimatedCostWeekUsd),
                                              WorkspaceUsageInspector::FormatTokens(snap.Codex.WeekTokens)));

        // Bottom Card 3: Antigravity
        UsageAgyBadgeText().Text(RS_(L"UsageOverlay_BadgeLocal"));
        UsageAgyUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(snap.Agy.UpdatedAtMs, snap.GeneratedAtMs));
        UsageAgyCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
        setBarPct(UsageAgyCacheFillCol(), UsageAgyCacheRestCol(), static_cast<double>(snap.Agy.CacheHitPercent));
        UsageAgyCachePctText().Text(fmt::format(L"{}%", snap.Agy.CacheHitPercent));
        UsageAgyActivityLabel().Text(RS_(L"UsageOverlay_Activity7d"));
        UsageAgyActivityText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_ActivityFormat", snap.Agy.Turns7d, snap.Agy.Sessions7d) });
        UsageAgyTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageAgyTokensText().Text(fmt::format(L"{} / {}",
                                              WorkspaceUsageInspector::FormatTokens(snap.Agy.Last24hTokens),
                                              WorkspaceUsageInspector::FormatTokens(snap.Agy.WeekTokens)));

        // Footer Strip
        UsageFooterSourceText().Text(RS_(L"UsageOverlay_FooterSource"));
        UsageFooterTotalText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_FooterTotal",
                                                           WorkspaceUsageInspector::FormatUsd(snap.TotalEstimatedCostWeekUsd),
                                                           snap.TotalCacheHitPercent) });
    }

    void TerminalPage::_UsageOverlayBackdrop_PointerPressed(const IInspectable&, const Windows::UI::Xaml::Input::PointerRoutedEventArgs& args)
    {
        if (!args.Handled())
        {
            _SetUsageOverlayOpen(false);
            args.Handled(true);
        }
    }

    void TerminalPage::_UsageOverlayCard_PointerPressed(const IInspectable&, const Windows::UI::Xaml::Input::PointerRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void TerminalPage::_UsageOverlay_KeyDown(const IInspectable&, const Windows::UI::Xaml::Input::KeyRoutedEventArgs& args)
    {
        if (args.Key() == VirtualKey::Escape)
        {
            _SetUsageOverlayOpen(false);
            args.Handled(true);
        }
    }

    void TerminalPage::_UsageRefresh_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _RefreshUsageOverlayAsync(true);
    }

    void TerminalPage::_UsageClose_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _SetUsageOverlayOpen(false);
    }

    void TerminalPage::_UsageRange1d_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageRange7d = false;
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageRange7d_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageRange7d = true;
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterAll_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"all";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterClaude_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"claude";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterCodex_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"codex";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterAgy_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"agy";
        _RenderUsageOverlay();
    }

    void TerminalPage::_HandleAgentStateUpdate(const TerminalApp::WorkspaceItemViewModel& item,
                                               const winrt::com_ptr<Tab>& tab,
                                               const std::shared_ptr<Pane>& pane,
                                               const winrt::hstring& provider,
                                               const AgentActivityPhase phase,
                                               const winrt::hstring& title,
                                               const winrt::hstring& detail)
    {
        if (!item || !tab || !pane)
        {
            return;
        }

        const auto surfaceId = winrt::get_self<WorkspaceItemViewModel>(item)->SurfaceIdForTab(*tab);
        const auto paneId = pane->Id();
        const bool isFocusedPane = _activated &&
                                   tab == _GetFocusedTabImpl() &&
                                   tab->GetActivePane() == pane;

        const auto defaultTitle = [&]() -> winrt::hstring {
            if (!title.empty())
            {
                return title;
            }
            const std::wstring_view prov{ provider };
            if (prov == L"claude")
            {
                return L"Claude Code";
            }
            if (prov == L"codex")
            {
                return L"Codex";
            }
            if (prov == L"agy")
            {
                return L"Antigravity";
            }
            return L"Agent";
        };

        switch (phase)
        {
        case AgentActivityPhase::None:
            pane->ClearAgentActivity();
            pane->SetAttention(false);
            if (paneId.has_value())
            {
                item.MarkNotificationsReadForSurfacePane(surfaceId, paneId.value());
            }
            break;

        case AgentActivityPhase::WaitingApproval:
            pane->SetAgentActivity(AgentActivityPhase::WaitingApproval, provider, detail);
            if (!isFocusedPane)
            {
                const auto msg = detail.empty() ? RS_(L"WorkspaceSidebar_AgentPhaseApproval") : detail;
                _RecordWorkspaceNotification(tab, pane->GetContent(), defaultTitle(), msg);
            }
            break;

        case AgentActivityPhase::Completed:
            if (isFocusedPane)
            {
                pane->SetAgentActivity(AgentActivityPhase::Idle, provider, {});
                pane->SetAttention(false);
            }
            else
            {
                pane->SetAgentActivity(AgentActivityPhase::Completed, provider, detail);
                const auto msg = detail.empty() ? RS_(L"WorkspaceSidebar_AgentPhaseCompleted") : detail;
                _RecordWorkspaceNotification(tab, pane->GetContent(), defaultTitle(), msg);
            }
            break;

        case AgentActivityPhase::Thinking:
        case AgentActivityPhase::Idle:
            pane->SetAgentActivity(phase, provider, detail);
            pane->SetAttention(false);
            if (paneId.has_value())
            {
                item.MarkNotificationsReadForSurfacePane(surfaceId, paneId.value());
            }
            break;
        }

        _RefreshWorkspaceNotifications();
        if (_workspaceSidebar)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->ScheduleRefreshTree();
        }
    }

    TerminalApp::WorkspaceItemViewModel TerminalPage::_WorkspaceItemForTab(const TerminalApp::Tab& tab) const
    {
        return _workspaceFeatures->Workspaces().ItemForTab(tab);
    }

    winrt::guid TerminalPage::_ReserveWorkspaceIdForNewTab() const
    {
        const auto isAvailable = [&](const winrt::guid& candidate) {
            return candidate != winrt::guid{} &&
                   std::ranges::none_of(_WorkspaceItems(), [&](const auto& item) {
                       return item.WorkspaceId() == candidate;
                   });
        };

        // Workspace restoration is positional. Peek at the ID here, before the
        // Pane creates its ConPTY connection; _InitializeTab consumes the same
        // position only after the Pane was successfully created.
        if (_SessionRestore().Restoring && _SessionRestore().RestoreIndex < _SessionRestore().StartupWorkspaceIds.size())
        {
            const auto restoredId = _SessionRestore().StartupWorkspaceIds.at(_SessionRestore().RestoreIndex);
            if ((_SessionRestore().StateVersion == CurrentWorkspaceStateVersion && restoredId != winrt::guid{}) || isAvailable(restoredId))
            {
                return restoredId;
            }
        }

        for (;;)
        {
            GUID generated{};
            THROW_IF_FAILED(CoCreateGuid(&generated));
            if (isAvailable(generated))
            {
                return generated;
            }
        }
    }

    winrt::guid TerminalPage::_WorkspaceIdForNewTab() const
    {
        // Snapshot replay and content attachment can restore into an already
        // initialized window. Their saved identity takes precedence over the
        // interactive New Tab behavior.
        if (_SessionRestore().Restoring)
        {
            return _ReserveWorkspaceIdForNewTab();
        }

        // Startup actions retain their historical one-Tab-per-Workspace
        // semantics. Once the window is live, New Tab in Sidebar mode creates
        // a Surface inside the active Workspace.
        if (_SidebarController().Enabled && _startupState == StartupState::Initialized)
        {
            if (const auto activeTab = _GetFocusedTab())
            {
                if (const auto workspaceId = _WorkspaceIdForTab(activeTab); workspaceId != winrt::guid{})
                {
                    return workspaceId;
                }
            }
        }
        return _ReserveWorkspaceIdForNewTab();
    }

    INewContentArgs TerminalPage::_ResolveWorkspaceTerminalArgs(const INewContentArgs& contentArgs,
                                                               const winrt::guid& workspaceId) const
    {
        if (!_SidebarController().Enabled || _startupState != StartupState::Initialized || _SessionRestore().Restoring)
        {
            return contentArgs;
        }

        const auto terminalArgs = contentArgs.try_as<NewTerminalArgs>();
        if ((contentArgs && !terminalArgs) ||
            (terminalArgs && (!terminalArgs.StartingDirectory().empty() || terminalArgs.ContentId() != 0 || terminalArgs.SessionId() != winrt::guid{})))
        {
            return contentArgs;
        }

        const auto workspaceIndex = _FindWorkspaceIndex(workspaceId);
        if (!workspaceIndex)
        {
            return contentArgs;
        }

        // The sidebar's directory follows the first surface. A new terminal
        // instead follows the active pane of its own Workspace's active surface.
        const auto tab = _GetTabImpl(_WorkspaceItems().GetAt(workspaceIndex.value()).SourceTab());
        const auto control = tab ? tab->GetActiveTerminalControl() : nullptr;
        if (!control)
        {
            return contentArgs;
        }
        const auto directory = control.WorkingDirectory();
        if (!Utils::IsValidDirectory(directory.c_str()))
        {
            return contentArgs;
        }

        // Action arguments are shared across invocations. Derive launch args
        // without freezing the shortcut to the directory of its first use.
        const auto resolved = terminalArgs ? terminalArgs.Copy().as<NewTerminalArgs>() : NewTerminalArgs{};
        resolved.StartingDirectory(directory);
        return resolved;
    }

    void TerminalPage::_OpenNewWorkspace()
    {
        const auto workspaceId = _ReserveWorkspaceIdForNewTab();
        if (const auto pane = _MakePane(NewTerminalArgs(), nullptr, nullptr, true, workspaceId))
        {
            _CreateNewTabFromPane(pane, -1, workspaceId);
        }
    }

    void TerminalPage::_OpenNewWorkspaceSurface(const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item || !_FindWorkspaceIndex(item.WorkspaceId()))
        {
            return;
        }

        const auto contentArgs = _ResolveWorkspaceTerminalArgs(NewTerminalArgs(), item.WorkspaceId());
        if (const auto pane = _MakePane(contentArgs, nullptr, nullptr, true, item.WorkspaceId()))
        {
            _CreateNewTabFromPane(pane, -1, item.WorkspaceId());
        }
    }

    winrt::guid TerminalPage::_WorkspaceIdForTab(const TerminalApp::Tab& tab) const
    {
        if (const auto item = _WorkspaceItemForTab(tab))
        {
            return item.WorkspaceId();
        }
        return {};
    }

    winrt::guid TerminalPage::_WorkspaceIdForPaneContent(const TerminalApp::TerminalPaneContent& paneContent) const
    {
        if (!paneContent)
        {
            return {};
        }

        for (const auto& item : _WorkspaceItems())
        {
            for (const auto& surface : item.Surfaces())
            {
                if (const auto tab = _GetTabImpl(surface); tab && tab->GetRootPane())
                {
                    const auto matchingPane = tab->GetRootPane()->WalkTree([&](const auto& pane) -> std::shared_ptr<Pane> {
                        const auto terminalContent = pane->GetContent().try_as<TerminalApp::TerminalPaneContent>();
                        return terminalContent == paneContent ? pane : nullptr;
                    });
                    if (matchingPane)
                    {
                        return item.WorkspaceId();
                    }
                }
            }
        }
        return {};
    }

    TerminalApp::WorkspaceItemViewModel TerminalPage::_WorkspaceItemForNotification(const TerminalApp::WorkspaceNotification& notification) const
    {
        if (notification)
        {
            for (const auto& item : _WorkspaceItems())
            {
                if (item.WorkspaceId() == notification.WorkspaceId())
                {
                    return item;
                }
            }
        }
        return nullptr;
    }

    bool TerminalPage::_RecordWorkspaceNotification(const winrt::com_ptr<Tab>& tab,
                                                    const TerminalApp::IPaneContent& content,
                                                    const winrt::hstring& title,
                                                    const winrt::hstring& message)
    {
        if (!tab || !content)
        {
            return false;
        }

        // The user is already looking at this pane, so its bell is not unread.
        if (_activated && tab == _GetFocusedTabImpl())
        {
            if (const auto activePane = tab->GetActivePane(); activePane && activePane->GetContent() == content)
            {
                return false;
            }
        }

        const auto sourcePane = tab->GetRootPane()->WalkTree([&](const auto& pane) -> std::shared_ptr<Pane> {
            return pane->GetContent() == content ? pane : nullptr;
        });
        const auto item = _WorkspaceItemForTab(*tab);
        if (!sourcePane || !item)
        {
            return false;
        }

        if (const auto paneId = sourcePane->Id())
        {
            sourcePane->SetAttention(true);
            const auto surfaceId = winrt::get_self<WorkspaceItemViewModel>(item)->SurfaceIdForTab(*tab);
            item.AddNotification(surfaceId, paneId.value(), title, message);
            _RefreshWorkspaceNotifications();
            return true;
        }
        return false;
    }

    bool TerminalPage::_FocusWorkspaceNotification(const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return false;
        }

        return _FocusWorkspaceNotification(item, item.LatestUnreadNotification());
    }

    bool TerminalPage::_FocusWorkspaceNotification(const TerminalApp::WorkspaceItemViewModel& item, const TerminalApp::WorkspaceNotification& notification)
    {
        if (!item || !notification)
        {
            return false;
        }

        const auto itemImpl = winrt::get_self<WorkspaceItemViewModel>(item);
        const auto tab = itemImpl->TabForSurfaceId(notification.SurfaceId());
        const auto tabImpl = _GetTabImpl(tab);
        const auto tabIndex = _GetTabIndex(tab);
        if (!tabImpl || !tabIndex)
        {
            return false;
        }

        const auto paneId = notification.PaneId();
        _SelectTab(tabIndex.value());
        if (tabImpl->FocusPane(paneId))
        {
            if (const auto pane = tabImpl->GetRootPane()->FindPane(paneId))
            {
                pane->SetAttention(false);
                if (pane->AgentPhase() == AgentActivityPhase::Completed)
                {
                    pane->SetAgentActivity(AgentActivityPhase::Idle, pane->AgentProvider(), {});
                }
            }
            item.MarkNotificationsReadForSurfacePane(notification.SurfaceId(), paneId);
            _RefreshWorkspaceNotifications();
            if (_workspaceSidebar)
            {
                winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->ScheduleRefreshTree();
            }
            return true;
        }

        // The source pane may have been closed while its notification was unread.
        item.MarkNotificationsReadForSurfacePane(notification.SurfaceId(), paneId);
        _RefreshWorkspaceNotifications();
        return false;
    }

    bool TerminalPage::_FocusLatestWorkspaceNotification()
    {
        struct AttentionCandidate
        {
            TerminalApp::WorkspaceItemViewModel Workspace{ nullptr };
            TerminalApp::Tab Surface{ nullptr };
            winrt::com_ptr<Tab> TabImpl;
            std::shared_ptr<Pane> PanePtr;
            winrt::guid SurfaceId{};
            uint32_t PaneId{};
            uint32_t Priority{ 0 };
            int64_t Timestamp{ 0 };
        };

        std::vector<AttentionCandidate> candidates;
        for (const auto& item : _WorkspaceItems())
        {
            const auto itemImpl = winrt::get_self<WorkspaceItemViewModel>(item);
            const auto notifications = item.Notifications();

            for (const auto& surface : item.Surfaces())
            {
                const auto tabImpl = _GetTabImpl(surface);
                if (!tabImpl || !tabImpl->GetRootPane())
                {
                    continue;
                }
                const auto surfaceId = itemImpl->SurfaceIdForTab(surface);
                tabImpl->GetRootPane()->WalkTree([&](const auto& pane) {
                    if (!pane || !pane->Id().has_value())
                    {
                        return;
                    }
                    const auto paneId = pane->Id().value();
                    int64_t latestUnreadTs = 0;
                    bool hasUnreadNotification = false;
                    for (uint32_t idx = notifications.Size(); idx > 0; --idx)
                    {
                        const auto notification = notifications.GetAt(idx - 1);
                        if (!notification.IsRead() &&
                            notification.SurfaceId() == surfaceId &&
                            notification.PaneId() == paneId)
                        {
                            hasUnreadNotification = true;
                            latestUnreadTs = std::max(latestUnreadTs, notification.Timestamp().time_since_epoch().count());
                            break;
                        }
                    }

                    const auto phase = pane->AgentPhase();
                    uint32_t priority = 0;
                    if (phase == AgentActivityPhase::WaitingApproval)
                    {
                        priority = 3;
                    }
                    else if (phase == AgentActivityPhase::Completed)
                    {
                        priority = 2;
                    }
                    else if (pane->HasAttention() || hasUnreadNotification)
                    {
                        priority = 1;
                    }

                    if (priority > 0)
                    {
                        candidates.push_back(AttentionCandidate{
                            .Workspace = item,
                            .Surface = surface,
                            .TabImpl = tabImpl,
                            .PanePtr = pane,
                            .SurfaceId = surfaceId,
                            .PaneId = paneId,
                            .Priority = priority,
                            .Timestamp = std::max(pane->AgentStateUpdatedAt(), latestUnreadTs),
                        });
                    }
                });
            }
        }

        if (candidates.empty())
        {
            // Fall back to cleaning up any orphaned unread notification whose pane closed.
            TerminalApp::WorkspaceItemViewModel latestItem{ nullptr };
            int64_t latestTimestamp = std::numeric_limits<int64_t>::min();
            for (const auto& item : _WorkspaceItems())
            {
                if (const auto notification = item.LatestUnreadNotification())
                {
                    if (const auto timestamp = notification.Timestamp().time_since_epoch().count(); !latestItem || timestamp > latestTimestamp)
                    {
                        latestItem = item;
                        latestTimestamp = timestamp;
                    }
                }
            }
            return _FocusWorkspaceNotification(latestItem);
        }

        std::stable_sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
            if (left.Priority != right.Priority)
            {
                return left.Priority > right.Priority;
            }
            return left.Timestamp > right.Timestamp;
        });

        size_t chosenIndex = 0;
        const auto focusedTab = _GetFocusedTab();
        const auto focusedTabImpl = _GetTabImpl(focusedTab);
        const auto focusedPane = focusedTabImpl ? focusedTabImpl->GetActivePane() : nullptr;
        const auto focusedPaneId = focusedPane ? focusedPane->Id() : std::nullopt;
        if (candidates.size() > 1 && focusedTab && focusedPaneId.has_value())
        {
            for (size_t i = 0; i < candidates.size(); ++i)
            {
                if (candidates[i].Surface == focusedTab && candidates[i].PaneId == focusedPaneId.value())
                {
                    chosenIndex = (i + 1) % candidates.size();
                    break;
                }
            }
        }

        const auto& target = candidates[chosenIndex];
        const auto tabIndex = _GetTabIndex(target.Surface);
        if (!tabIndex)
        {
            return false;
        }

        _SelectTab(tabIndex.value());
        const bool focused = target.TabImpl->FocusPane(target.PaneId);
        target.PanePtr->SetAttention(false);
        if (target.PanePtr->AgentPhase() == AgentActivityPhase::Completed)
        {
            target.PanePtr->SetAgentActivity(AgentActivityPhase::Idle, target.PanePtr->AgentProvider(), {});
        }
        target.Workspace.MarkNotificationsReadForSurfacePane(target.SurfaceId, target.PaneId);
        _RefreshWorkspaceNotifications();
        _SyncWorkspaceSelection(target.Surface);
        if (_workspaceSidebar)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->ScheduleRefreshTree();
        }
        return focused;
    }

    void TerminalPage::_ClearWorkspaceAttention(const TerminalApp::WorkspaceItemViewModel& item) const
    {
        if (!item)
        {
            return;
        }

        for (const auto& surface : item.Surfaces())
        {
            if (const auto tab = _GetTabImpl(surface); tab && tab->GetRootPane())
            {
                tab->GetRootPane()->WalkTree([](const auto& pane) {
                    pane->SetAttention(false);
                    if (pane->AgentPhase() == AgentActivityPhase::Completed)
                    {
                        pane->SetAgentActivity(AgentActivityPhase::Idle, pane->AgentProvider(), {});
                    }
                });
            }
        }
    }

    void TerminalPage::_MarkWorkspaceNotificationsRead(const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return;
        }

        item.MarkAllNotificationsRead();
        _ClearWorkspaceAttention(item);
        _RefreshWorkspaceNotifications();
    }

    void TerminalPage::_ClearWorkspaceNotificationHistory(const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return;
        }

        item.ClearNotificationHistory();
        _ClearWorkspaceAttention(item);
        _RefreshWorkspaceNotifications();
    }

    void TerminalPage::_MarkAllWorkspaceNotificationsRead()
    {
        for (const auto& item : _WorkspaceItems())
        {
            item.MarkAllNotificationsRead();
            _ClearWorkspaceAttention(item);
        }
        _RefreshWorkspaceNotifications();
    }

    void TerminalPage::_ClearAllWorkspaceNotificationHistory()
    {
        for (const auto& item : _WorkspaceItems())
        {
            item.ClearNotificationHistory();
            _ClearWorkspaceAttention(item);
        }
        _RefreshWorkspaceNotifications();
    }

    void TerminalPage::_MarkWorkspaceNotificationsReadForActivePane(const winrt::com_ptr<Tab>& tab)
    {
        if (!tab)
        {
            return;
        }

        const auto pane = tab->GetActivePane();
        const auto item = _WorkspaceItemForTab(*tab);
        if (pane && item)
        {
            if (const auto paneId = pane->Id())
            {
                pane->SetAttention(false);
                bool phaseChanged = false;
                if (pane->AgentPhase() == AgentActivityPhase::Completed)
                {
                    pane->SetAgentActivity(AgentActivityPhase::Idle, pane->AgentProvider(), {});
                    phaseChanged = true;
                }
                const auto surfaceId = winrt::get_self<WorkspaceItemViewModel>(item)->SurfaceIdForTab(*tab);
                item.MarkNotificationsReadForSurfacePane(surfaceId, paneId.value());
                _RefreshWorkspaceNotifications();
                if (phaseChanged && _workspaceSidebar)
                {
                    winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->ScheduleRefreshTree();
                }
            }
        }
    }

    void TerminalPage::_RefreshWorkspaceNotifications()
    {
        if (_workspaceSidebar)
        {
            _workspaceSidebar.RefreshNotifications();
        }

        if (_tabRow && _workspaceNotificationButton)
        {
            uint32_t unreadCount = 0;
            for (const auto& item : _WorkspaceItems())
            {
                unreadCount += item.UnreadCount();
            }

            const auto tabRow = winrt::get_self<implementation::TabRowControl>(_tabRow);
            tabRow->WorkspaceNotificationBadgeText().Text(unreadCount == 0 ? winrt::hstring{} : winrt::to_hstring(unreadCount));
            tabRow->WorkspaceNotificationBadge().Visibility(unreadCount == 0 ? Visibility::Collapsed : Visibility::Visible);

            const auto automationName = unreadCount == 0 ?
                                            RS_(L"WorkspaceSidebar_NotificationCenterAutomationName") :
                                            winrt::hstring{ RS_fmt(L"WorkspaceSidebar_NotificationCenterUnreadAutomationName", unreadCount) };
            Automation::AutomationProperties::SetName(_workspaceNotificationButton, automationName);
        }
    }

    void TerminalPage::_OpenWorkspaceInputModal(std::wstring_view iconGlyph,
                                                const winrt::hstring& title,
                                                const winrt::hstring& subtitle,
                                                const winrt::hstring& fieldLabel,
                                                const winrt::hstring& placeholder,
                                                const winrt::hstring& initialText,
                                                const winrt::hstring& saveLabel,
                                                const winrt::hstring& cancelLabel,
                                                std::function<bool(const winrt::hstring&, winrt::hstring&)> submitHandler)
    {
        if (_usageOverlayOpen)
        {
            _SetUsageOverlayOpen(false);
        }

        if (_workspaceSidebar)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->CommitInlineRename(false);
        }
        _CommitInlineRenameSurfaceTab(false);
        if (!_workspaceInputOverlayLoaded)
        {
            FindName(L"WorkspaceInputOverlayRoot");
            _workspaceInputOverlayLoaded = true;
        }

        _workspaceInputOverlayOpen = true;
        _workspaceInputPressedEnter = false;
        _workspaceInputSubmitHandler = std::move(submitHandler);

        WorkspaceInputIcon().Glyph(winrt::hstring{ iconGlyph });
        WorkspaceInputTitleText().Text(title);
        WorkspaceInputSubtitleText().Text(subtitle);
        WorkspaceInputSubtitleText().Visibility(subtitle.empty() ? Visibility::Collapsed : Visibility::Visible);

        WorkspaceInputLabelText().Text(fieldLabel);
        WorkspaceInputLabelText().Visibility(fieldLabel.empty() ? Visibility::Collapsed : Visibility::Visible);

        WorkspaceInputErrorText().Text(L"");
        WorkspaceInputErrorText().Visibility(Visibility::Collapsed);

        WorkspaceInputSaveButton().Content(box_value(saveLabel));
        WorkspaceInputCancelButton().Content(box_value(cancelLabel));

        const auto box = WorkspaceInputTextBox();
        box.PlaceholderText(placeholder);
        Automation::AutomationProperties::SetName(box, fieldLabel.empty() ? placeholder : fieldLabel);
        box.Text(initialText);

        WorkspaceInputOverlayRoot().Visibility(Visibility::Visible);
        box.Focus(FocusState::Programmatic);
        box.SelectAll();

        // Re-assert focus on a low-priority UI tick so closing a ContextMenu/MenuFlyout
        // cannot steal keyboard focus back to the underlying ListViewItem.
        if (const auto dispatcher = Dispatcher())
        {
            const auto weakThis = get_weak();
            dispatcher.RunAsync(CoreDispatcherPriority::Low, [weakThis]() {
                if (const auto page = weakThis.get(); page && page->_workspaceInputOverlayOpen && page->_workspaceInputOverlayLoaded)
                {
                    const auto inputBox = page->WorkspaceInputTextBox();
                    inputBox.Focus(FocusState::Programmatic);
                    inputBox.SelectAll();
                }
            });
        }
    }

    void TerminalPage::_CloseWorkspaceInputModal(const bool restoreFocus)
    {
        _workspaceInputOverlayOpen = false;
        _workspaceInputPressedEnter = false;
        _workspaceInputSubmitHandler = nullptr;
        if (_workspaceInputOverlayLoaded)
        {
            WorkspaceInputErrorText().Text(L"");
            WorkspaceInputErrorText().Visibility(Visibility::Collapsed);
            WorkspaceInputOverlayRoot().Visibility(Visibility::Collapsed);
        }
        if (restoreFocus)
        {
            _FocusCurrentTab(true);
        }
    }

    void TerminalPage::_CommitWorkspaceInputModal()
    {
        if (!_workspaceInputOverlayOpen || !_workspaceInputOverlayLoaded)
        {
            return;
        }

        const auto text = WorkspaceInputTextBox().Text();
        winrt::hstring errorText{};
        if (_workspaceInputSubmitHandler && !_workspaceInputSubmitHandler(text, errorText))
        {
            WorkspaceInputErrorText().Text(errorText);
            WorkspaceInputErrorText().Visibility(errorText.empty() ? Visibility::Collapsed : Visibility::Visible);
            WorkspaceInputTextBox().Focus(FocusState::Programmatic);
            WorkspaceInputTextBox().SelectAll();
            return;
        }

        _CloseWorkspaceInputModal(true);
    }

    void TerminalPage::_WorkspaceInputBackdrop_PointerPressed(const IInspectable&, const WUX::Input::PointerRoutedEventArgs& args)
    {
        args.Handled(true);
        _CloseWorkspaceInputModal(true);
    }

    void TerminalPage::_WorkspaceInputCard_PointerPressed(const IInspectable&, const WUX::Input::PointerRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void TerminalPage::_WorkspaceInputOverlay_KeyDown(const IInspectable&, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (args.Key() == VirtualKey::Escape)
        {
            args.Handled(true);
            _CloseWorkspaceInputModal(true);
        }
    }

    void TerminalPage::_WorkspaceInputTextBox_KeyDown(const IInspectable&, const WUX::Input::KeyRoutedEventArgs& args)
    {
        // Use Key() rather than OriginalKey() so active IME compositions (VirtualKey::ProcessKey)
        // commit/cancel cleanly without prematurely submitting or dismissing the modal.
        if (args.Key() == VirtualKey::Enter)
        {
            _workspaceInputPressedEnter = true;
            args.Handled(true);
        }
        else if (args.Key() == VirtualKey::Escape)
        {
            _CloseWorkspaceInputModal(true);
            args.Handled(true);
        }
    }

    void TerminalPage::_WorkspaceInputTextBox_KeyUp(const IInspectable&, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (args.Key() == VirtualKey::Enter && _workspaceInputPressedEnter)
        {
            _workspaceInputPressedEnter = false;
            args.Handled(true);
            _CommitWorkspaceInputModal();
        }
    }

    void TerminalPage::_WorkspaceInputTextBox_TextChanged(const IInspectable&, const TextChangedEventArgs&)
    {
        if (_workspaceInputOverlayLoaded && WorkspaceInputErrorText().Visibility() == Visibility::Visible)
        {
            WorkspaceInputErrorText().Text(L"");
            WorkspaceInputErrorText().Visibility(Visibility::Collapsed);
        }
    }

    void TerminalPage::_WorkspaceInputSave_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _CommitWorkspaceInputModal();
    }

    void TerminalPage::_WorkspaceInputCancel_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _CloseWorkspaceInputModal(true);
    }

    void TerminalPage::_RenameWorkspace(TerminalApp::WorkspaceItemViewModel item)
    {
        if (!item)
        {
            return;
        }
        _CommitInlineRenameSurfaceTab(false);
        if (_workspaceSidebar && _SidebarController().Enabled)
        {
            const auto sidebar = winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar);
            const auto wasExpanded = sidebar->IsExpanded();
            if (sidebar->BeginRenameWorkspace(item))
            {
                if (wasExpanded != sidebar->IsExpanded())
                {
                    _UpdateWorkspaceTitleBar();
                }
                return;
            }
        }
        const auto initialTitle = item.Title();
        const auto weakThis = get_weak();
        _OpenWorkspaceInputModal(
            L"\xE8AC",
            RS_(L"WorkspaceSidebar_RenameDialogTitle"),
            RS_(L"WorkspaceSidebar_RenameDialogHint"),
            {},
            RS_(L"WorkspaceSidebar_RenameDialogPlaceholder"),
            initialTitle,
            RS_(L"WorkspaceSidebar_RenameDialogSave"),
            RS_(L"WorkspaceSidebar_RenameDialogCancel"),
            [weakThis, item, initialTitle](const winrt::hstring& newTitle, winrt::hstring&) {
                if (const auto page = weakThis.get())
                {
                    const auto trimmed = _trimWorkspaceTitle(newTitle);
                    if (trimmed != _trimWorkspaceTitle(initialTitle))
                    {
                        page->_ApplyWorkspaceRename(item, trimmed);
                    }
                }
                return true;
            });
    }

    void TerminalPage::_WorkspaceList_SelectionChanged(const IInspectable& sender, const SelectionChangedEventArgs&)
    {
        if (_SidebarController().SyncingSelection || _removing || _SidebarController().Reordering)
        {
            return;
        }

        if (const auto list = sender.try_as<ListView>())
        {
            if (const auto item = list.SelectedItem().try_as<TerminalApp::WorkspaceItemViewModel>())
            {
                _SelectWorkspace(item);
            }
        }
    }

    void TerminalPage::_WorkspaceList_DragItemsStarting(const IInspectable&, const DragItemsStartingEventArgs& args)
    {
        _SidebarController().Reordering = false;
        _SidebarController().ReorderFrom = std::nullopt;
        _SidebarController().ReorderItem = nullptr;

        if (args.Items().Size() == 1)
        {
            if (const auto item = args.Items().GetAt(0).try_as<TerminalApp::WorkspaceItemViewModel>())
            {
                if (const auto index = _workspaceFeatures->Workspaces().IndexOf(item.WorkspaceId()))
                {
                    _SidebarController().ReorderFrom = index;
                    _SidebarController().ReorderItem = item;
                    _SidebarController().Reordering = true;
                }
            }
        }
    }

    void TerminalPage::_WorkspaceList_DragItemsCompleted(const IInspectable&, const DragItemsCompletedEventArgs&)
    {
        auto resetReorderState = wil::scope_exit([&]() noexcept {
            _SidebarController().Reordering = false;
            _SidebarController().ReorderFrom = std::nullopt;
            _SidebarController().ReorderItem = nullptr;
        });

        if (_SidebarController().ReorderFrom.has_value() && _SidebarController().ReorderItem)
        {
            uint32_t newIndex{};
            if (_WorkspaceItems().IndexOf(_SidebarController().ReorderItem, newIndex))
            {
                _SidebarController().Reordering = true;

                uint32_t pinnedWorkspaceCount{};
                for (const auto& item : _WorkspaceItems())
                {
                    pinnedWorkspaceCount += item.IsPinned() ? 1u : 0u;
                }
                const auto maximumPinnedIndex = pinnedWorkspaceCount == 0 ? 0u : pinnedWorkspaceCount - 1;
                const auto clampedIndex = _SidebarController().ReorderItem.IsPinned() ?
                                              std::min(newIndex, maximumPinnedIndex) :
                                              std::max(newIndex, pinnedWorkspaceCount);
                if (newIndex != clampedIndex)
                {
                    _workspaceFeatures->Workspaces().Move(newIndex, clampedIndex);
                }
                _SynchronizeFlatTabOrder();
            }
        }
    }

}
