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
            _UpdateWorkspaceSurfaceSwitchHints(false);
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
        _UpdateWorkspaceGlobalTabsBar();
    }

    void TerminalPage::_UpdateWorkspaceSurfaceSwitchHints(const bool show)
    {
        if (!_workspaceFeatures)
        {
            return;
        }

        const bool visible = show && _SidebarController().Enabled && !_surfaceTabInlineRename.Active;
        _SidebarController().SurfaceSwitchHintsVisible = visible;

        const auto setTabHintState = [](const TerminalApp::Tab& targetTab,
                                        const winrt::hstring& text,
                                        const bool isVisible,
                                        const bool isActiveTab,
                                        const bool isHighlighted,
                                        const double opacity) {
            if (!targetTab)
            {
                return;
            }
            const auto status = targetTab.TabStatus();
            if (!status)
            {
                return;
            }
            if (status.SurfaceSwitchHintText() != text)
            {
                status.SurfaceSwitchHintText(text);
            }
            if (status.IsSurfaceSwitchHintVisible() != isVisible)
            {
                status.IsSurfaceSwitchHintVisible(isVisible);
            }
            if (status.IsSurfaceSwitchHintActiveTab() != isActiveTab)
            {
                status.IsSurfaceSwitchHintActiveTab(isActiveTab);
            }
            if (status.IsSurfaceSwitchHintHighlighted() != isHighlighted)
            {
                status.IsSurfaceSwitchHintHighlighted(isHighlighted);
            }
            if (status.SurfaceSwitchTabOpacity() != opacity)
            {
                status.SurfaceSwitchTabOpacity(opacity);
            }
        };

        const auto focusedTab = _GetFocusedTab();
        const auto activeWorkspace = visible ? _WorkspaceItemForTab(focusedTab) : TerminalApp::WorkspaceItemViewModel{ nullptr };
        const auto surfaces = activeWorkspace ? activeWorkspace.Surfaces() : nullptr;

        std::unordered_set<void*> activeSurfacePtrs;
        if (visible && surfaces)
        {
            const auto count = surfaces.Size();
            const auto pendingPrefix = count >= 10 ?
                                           _SidebarController().NumberInput.PendingPrefixText(WorkspaceNumberInput::Target::Surface) :
                                           std::wstring{};
            const auto actionMap = _settings ? _settings.ActionMap() : nullptr;

            for (uint32_t i = 0; i < count; ++i)
            {
                const auto surface = surfaces.GetAt(i);
                if (!surface)
                {
                    continue;
                }
                activeSurfacePtrs.insert(winrt::get_abi(surface));

                const uint32_t ordinal = i + 1;
                if (ordinal > WorkspaceNumberInput::MaximumNumber)
                {
                    setTabHintState(surface, {}, false, false, false, pendingPrefix.empty() ? 1.0 : 0.35);
                    continue;
                }

                const auto numStr = std::to_wstring(ordinal);
                const auto firstDigit = static_cast<int32_t>(numStr.front() - L'0');
                const bool explicitlyUnbound = actionMap &&
                                               actionMap.IsKeyChordExplicitlyUnbound(KeyChord{ false, true, false, false, '0' + firstDigit, 0 });
                if (explicitlyUnbound)
                {
                    setTabHintState(surface, {}, false, false, false, pendingPrefix.empty() ? 1.0 : 0.35);
                    continue;
                }

                const bool hasPrefix = !pendingPrefix.empty();
                const bool prefixMatches = hasPrefix && numStr.starts_with(pendingPrefix);
                const bool isActiveTab = (surface == focusedTab) && !prefixMatches;
                const double opacity = (hasPrefix && !prefixMatches) ? 0.35 : 1.0;
                setTabHintState(surface, winrt::hstring{ numStr }, true, isActiveTab, prefixMatches, opacity);
            }
        }

        // Clear any tabs not in the active workspace's shown hint set (or all tabs when hiding).
        for (const auto& tab : _tabs)
        {
            if (!visible || !activeSurfacePtrs.contains(winrt::get_abi(tab)))
            {
                setTabHintState(tab, {}, false, false, false, 1.0);
            }
        }

        // In-place 'N' hint over the title-bar '+' button when Alt+N is bound to NewTab.
        bool showNewTabHint = false;
        if (visible && _settings)
        {
            if (const auto actionMap = _settings.ActionMap())
            {
                if (const auto cmd = actionMap.GetActionByKeyChord(KeyChord{ false, true, false, false, 'N', 0 }))
                {
                    if (cmd.ActionAndArgs().Action() == ShortcutAction::NewTab)
                    {
                        showNewTabHint = true;
                    }
                }
            }
        }
        if (_workspaceNewTabIcon)
        {
            _workspaceNewTabIcon.Opacity(showNewTabHint ? 0.0 : 1.0);
        }
        if (_workspaceNewTabHintBadge)
        {
            _workspaceNewTabHintBadge.Visibility(showNewTabHint ? Visibility::Visible : Visibility::Collapsed);
        }

        // In-place key hint over the title-bar Quick Jump search button when bound to Alt+<key>.
        bool showQuickJumpHint = false;
        std::wstring quickJumpHintText;
        if (visible && _settings)
        {
            if (const auto actionMap = _settings.ActionMap())
            {
                if (const auto chord = actionMap.GetKeyBindingForAction(L"Terminal.QuickJump"))
                {
                    if (chord.Modifiers() == VirtualKeyModifiers::Menu)
                    {
                        const auto keyText = KeyChordSerialization::ToString(chord);
                        const std::wstring_view view{ keyText };
                        const auto sep = view.find_last_of(L'+');
                        const auto suffix = sep == std::wstring_view::npos ? view : view.substr(sep + 1);
                        if (!suffix.empty() && suffix.size() <= 2)
                        {
                            quickJumpHintText.assign(suffix);
                            std::transform(quickJumpHintText.begin(), quickJumpHintText.end(), quickJumpHintText.begin(), [](const wchar_t ch) {
                                return static_cast<wchar_t>(::towupper(ch));
                            });
                            showQuickJumpHint = true;
                        }
                    }
                }
            }
        }
        if (_workspaceQuickJumpIcon)
        {
            _workspaceQuickJumpIcon.Opacity(showQuickJumpHint ? 0.0 : 1.0);
        }
        if (_workspaceQuickJumpHintText && showQuickJumpHint)
        {
            _workspaceQuickJumpHintText.Text(quickJumpHintText);
        }
        if (_workspaceQuickJumpHintBadge)
        {
            _workspaceQuickJumpHintBadge.Visibility(showQuickJumpHint ? Visibility::Visible : Visibility::Collapsed);
        }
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
        _SidebarController().PortsByRoot.clear();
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
            _SidebarController().PortsByRoot.clear();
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
        std::unordered_map<uint32_t, WorkspaceAgentResume::DshSessionActivity> dshActivitiesByRoot;
        if (snapshot.Succeeded)
        {
            bool anyDshRunning = false;
            for (const auto& [rootPid, activity] : snapshot.ProcessActivities)
            {
                if (activity.ActiveProcessName == WorkspaceAgentResume::DshProvider && !activity.AgentProcessIds.empty())
                {
                    anyDshRunning = true;
                    break;
                }
            }
            if (anyDshRunning)
            {
                const auto mountState = WorkspaceAgentResume::LoadDshMountState();
                const auto dshHomeDir = WorkspaceAgentResume::DefaultDshHomeDir();
                for (const auto& [rootPid, activity] : snapshot.ProcessActivities)
                {
                    if (activity.ActiveProcessName != WorkspaceAgentResume::DshProvider || activity.AgentProcessIds.empty())
                    {
                        continue;
                    }
                    const auto sessionId = WorkspaceAgentResume::ResolveDshSessionIdForPids(mountState, activity.AgentProcessIds);
                    if (!sessionId.empty())
                    {
                        auto dshActivity = WorkspaceAgentResume::ReadDshSessionActivity(dshHomeDir, sessionId);
                        if (dshActivity.Valid)
                        {
                            dshActivitiesByRoot.emplace(rootPid, std::move(dshActivity));
                        }
                    }
                }
            }
        }
        co_await wil::resume_foreground(dispatcher);

        if (const auto page = weakThis.get())
        {
            page->_SidebarController().ListeningPortsRefreshInFlight = false;
            const auto refreshPending = std::exchange(page->_SidebarController().ListeningPortsRefreshPending, false);
            if (snapshot.Succeeded &&
                generation == page->_SidebarController().ListeningPortsGeneration &&
                page->_SidebarController().Enabled)
            {
                page->_SidebarController().PortsByRoot = snapshot.Ports;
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

                // Prune DSH poll trackers for root processes that are no longer running DSH.
                auto& dshTrackers = page->_SidebarController().DshPollTrackers;
                for (auto it = dshTrackers.begin(); it != dshTrackers.end();)
                {
                    if (!dshActivitiesByRoot.contains(it->first))
                    {
                        it = dshTrackers.erase(it);
                    }
                    else
                    {
                        ++it;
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
                                if (!pane)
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

                                // Zero-invasion DeepSeek Harness live status polling via session_projcache.
                                if (const auto dshIt = dshActivitiesByRoot.find(rootPid); dshIt != dshActivitiesByRoot.end())
                                {
                                    auto& tracker = dshTrackers[rootPid];
                                    if (const auto derived = WorkspaceAgentResume::AdvanceDshPollTracker(tracker, dshIt->second);
                                        derived.has_value())
                                    {
                                        AgentActivityPhase phase = AgentActivityPhase::Idle;
                                        switch (*derived)
                                        {
                                        case WorkspaceAgentResume::DshDerivedPhase::WaitingApproval:
                                            phase = AgentActivityPhase::WaitingApproval;
                                            break;
                                        case WorkspaceAgentResume::DshDerivedPhase::Thinking:
                                            phase = AgentActivityPhase::Thinking;
                                            break;
                                        case WorkspaceAgentResume::DshDerivedPhase::Completed:
                                            phase = AgentActivityPhase::Completed;
                                            break;
                                        case WorkspaceAgentResume::DshDerivedPhase::Idle:
                                        case WorkspaceAgentResume::DshDerivedPhase::None:
                                        default:
                                            phase = AgentActivityPhase::Idle;
                                            break;
                                        }
                                        page->_HandleAgentStateUpdate(
                                            item,
                                            tab,
                                            pane,
                                            winrt::hstring{ WorkspaceAgentResume::DshProvider },
                                            phase,
                                            {},
                                            winrt::hstring{ dshIt->second.Title });
                                    }
                                    return;
                                }

                                if (pane->AgentPhase() == AgentActivityPhase::None)
                                {
                                    return;
                                }
                                if (nowTicks - pane->AgentStateUpdatedAt() < AgentExitGraceTicks)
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

    bool TerminalPage::_IsTitlebarGlobalContentType(const std::wstring_view contentType) noexcept
    {
        return contentType == L"settings" || contentType == L"agy-accounts";
    }

    bool TerminalPage::_IsTitlebarGlobalPane(const std::shared_ptr<Pane>& pane) noexcept
    {
        if (!pane)
        {
            return false;
        }
        if (const auto content = pane->GetContent())
        {
            if (const auto args = content.GetNewTerminalArgs(BuildStartupKind::None))
            {
                return _IsTitlebarGlobalContentType(args.Type());
            }
        }
        return false;
    }

    bool TerminalPage::_IsTitlebarGlobalTab(const TerminalApp::Tab& tab) const noexcept
    {
        if (!tab)
        {
            return false;
        }
        if (tab == _settingsTab || tab == _agyAccountsTab)
        {
            return true;
        }
        if (const auto tabImpl = _GetTabImpl(tab))
        {
            return _IsTitlebarGlobalPane(tabImpl->GetRootPane());
        }
        return false;
    }

    bool TerminalPage::_IsViewingTitlebarGlobalTab() const noexcept
    {
        return _IsTitlebarGlobalTab(_GetFocusedTab());
    }

    TerminalApp::WorkspaceItemViewModel TerminalPage::_LastActiveWorkspaceItem() const
    {
        if (!_workspaceFeatures)
        {
            return nullptr;
        }

        const auto& workspaces = _workspaceFeatures->Workspaces();
        if (_lastActiveWorkspaceId != winrt::guid{})
        {
            if (const auto index = workspaces.IndexOf(_lastActiveWorkspaceId))
            {
                return _WorkspaceItems().GetAt(index.value());
            }
        }

        return _WorkspaceItems().Size() > 0 ? _WorkspaceItems().GetAt(0) : nullptr;
    }

    TerminalApp::WorkspaceItemViewModel TerminalPage::_ActiveOrLastWorkspaceItem() const
    {
        if (const auto item = _WorkspaceItemForTab(_GetFocusedTab()))
        {
            return item;
        }
        return _LastActiveWorkspaceItem();
    }

    bool TerminalPage::_ReturnToLastActiveWorkspace()
    {
        if (const auto item = _LastActiveWorkspaceItem())
        {
            return _SelectWorkspace(item);
        }
        return false;
    }

    void TerminalPage::_UpdateWorkspaceGlobalTabsBar()
    {
        const bool show = _workspaceFeatures && _SidebarController().Enabled && _workspaceGlobalTabs && _workspaceGlobalTabs.Size() > 0;
        const auto visibility = show ? Visibility::Visible : Visibility::Collapsed;
        if (_workspaceGlobalTabsDivider)
        {
            _workspaceGlobalTabsDivider.Visibility(visibility);
        }
        if (_workspaceGlobalTabsList)
        {
            _workspaceGlobalTabsList.Visibility(visibility);
        }
    }

    void TerminalPage::_WorkspaceGlobalTabs_ItemClick(const IInspectable&, const ItemClickEventArgs& args)
    {
        if (_SidebarController().SyncingSelection || _removing)
        {
            return;
        }

        if (const auto tab = args.ClickedItem().try_as<TerminalApp::Tab>())
        {
            if (tab == _GetFocusedTab())
            {
                // Scheme B: clicking the already-active titlebar global tab toggles back to the workspace.
                if (!_ReturnToLastActiveWorkspace())
                {
                    _SyncWorkspaceSelection(tab);
                }
                return;
            }

            if (const auto tabIndex = _GetTabIndex(tab))
            {
                _SelectTab(tabIndex.value());
            }
        }
    }

    void TerminalPage::_WorkspaceGlobalTabCloseRequested(const TerminalApp::Tab& tab)
    {
        if (tab)
        {
            _HandleCloseTabRequested(tab);
        }
    }

    void TerminalPage::_SyncWorkspaceSelection(const winrt::TerminalApp::Tab& tab)
    {
        if (!_workspaceList || !_workspaceSurfaceTabs || !tab)
        {
            return;
        }

        if (_IsTitlebarGlobalTab(tab))
        {
            if (_surfaceTabInlineRename.Active)
            {
                _CommitInlineRenameSurfaceTab(false);
            }

            for (uint32_t index = 0; index < _WorkspaceItems().Size(); ++index)
            {
                _WorkspaceItems().GetAt(index).IsSelected(false);
            }

            {
                const auto wasSyncingSelection = std::exchange(_SidebarController().SyncingSelection, true);
                auto restoreSyncingSelection = wil::scope_exit([&]() noexcept { _SidebarController().SyncingSelection = wasSyncingSelection; });
                if (_workspaceGlobalTabsList && _workspaceGlobalTabsList.SelectedItem() != tab)
                {
                    _workspaceGlobalTabsList.SelectedItem(tab);
                }
            }

            if (_workspaceSidebar)
            {
                winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->SetActiveSelection(nullptr, std::nullopt);
            }
            if (_SidebarController().SurfaceSwitchHintsVisible)
            {
                _UpdateWorkspaceSurfaceSwitchHints(true);
            }
            _UpdateTabView();
            return;
        }

        auto& workspaces = _workspaceFeatures->Workspaces();
        const auto workspaceIndex = workspaces.IndexOfTab(tab);
        if (!workspaceIndex)
        {
            return;
        }

        workspaces.SetActiveTab(tab);
        const auto item = _WorkspaceItems().GetAt(workspaceIndex.value());
        _lastActiveWorkspaceId = item.WorkspaceId();

        for (uint32_t index = 0; index < _WorkspaceItems().Size(); ++index)
        {
            _WorkspaceItems().GetAt(index).IsSelected(index == workspaceIndex.value());
        }

        const auto wasSyncingSelection = std::exchange(_SidebarController().SyncingSelection, true);
        auto restoreSyncingSelection = wil::scope_exit([&]() noexcept { _SidebarController().SyncingSelection = wasSyncingSelection; });

        if (_workspaceGlobalTabsList && _workspaceGlobalTabsList.SelectedItem())
        {
            _workspaceGlobalTabsList.SelectedItem(nullptr);
        }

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
        if (_SidebarController().SurfaceSwitchHintsVisible)
        {
            _UpdateWorkspaceSurfaceSwitchHints(true);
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
        _UpdateTabView();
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
        for (const auto& globalTab : _workspaceGlobalTabs)
        {
            desiredOrder.emplace_back(globalTab);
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
        _workspaceFeatures->Workspaces().AssertInvariants(_tabs, _workspaceGlobalTabs.Size());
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

    void TerminalPage::_WorkspaceResumeAgentRequested(const TerminalApp::WorkspaceSidebar&,
                                                       const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return;
        }

        AgentResumeInfo info{};
        info.Version = WorkspaceAgentResume::CurrentVersion;
        info.WorkspaceId = item.WorkspaceId();
        info.Provider = item.AgentResumeProvider();
        info.SessionId = item.AgentResumeSessionId();
        info.WorkingDirectory = item.AgentResumeWorkingDirectory().empty() ? item.WorkingDirectory() : item.AgentResumeWorkingDirectory();
        info.RequiresConfirmation = true;
        _ResumeWorkspaceAgent(std::move(info));
    }

    safe_void_coroutine TerminalPage::_ResumeWorkspaceAgent(AgentResumeInfo info)
    {
        if (!WorkspaceAgentResume::IsSupportedInteractiveResume(info))
        {
            co_return;
        }

        const auto presenter = _dialogPresenter.get();
        if (!presenter)
        {
            co_return;
        }

        const auto workingDirectory = info.WorkingDirectory;
        const auto workspaceId = info.WorkspaceId;
        const auto providerName = WorkspaceAgentResume::ProviderDisplayName(info.Provider);
        const auto displayDir = workingDirectory.empty() ? RS_(L"WorkspaceSidebar_AgentDefaultDirectory") : workingDirectory;
        const auto weakThis = get_weak();

        ContentDialog dialog{};
        dialog.Title(box_value(RS_fmt(L"WorkspaceSidebar_AgentResumeProviderTitle", providerName)));
        dialog.Content(box_value(RS_fmt(L"WorkspaceSidebar_AgentResumeProviderBody", providerName, info.SessionId, displayDir)));
        dialog.PrimaryButtonText(RS_(L"WorkspaceSidebar_AgentResumeDialogConfirm"));
        dialog.CloseButtonText(RS_(L"WorkspaceSidebar_AgentDialogCancel"));
        dialog.DefaultButton(ContentDialogButton::Close);
        if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary)
        {
            co_return;
        }

        const auto cliPath = WorkspaceAgentResume::ResolveAgentCliPath(info.Provider, false);
        const auto commandProcessorPath = WorkspaceAgentResume::ResolveSystemCommandProcessorPath();
        if (cliPath.empty() || commandProcessorPath.empty())
        {
            ContentDialog errorDialog{};
            errorDialog.Title(box_value(RS_fmt(L"WorkspaceSidebar_AgentCliMissingProviderTitle", providerName)));
            errorDialog.Content(box_value(RS_fmt(L"WorkspaceSidebar_AgentCliMissingProviderBody", providerName)));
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

        const auto defaultProfile = page->_settings.FindProfile(page->_currentWindowSettings().DefaultProfile());
        const auto defaultShellCommandline = defaultProfile ? defaultProfile.Commandline() : winrt::hstring{};
        const auto proxyEnv = WorkspaceProxyConfig::ToEnvironmentMap(
            WorkspaceProxyConfig::ResolveForAgent(
                WorkspaceProxyConfig::CaptureFromGlobalSettings(page->_settings.GlobalSettings()),
                info.Provider));
        const auto resumeCommandline = WorkspaceAgentResume::BuildInteractiveResumeCommandline(
            info,
            defaultShellCommandline,
            commandProcessorPath,
            cliPath,
            proxyEnv);
        if (resumeCommandline.empty())
        {
            co_return;
        }

        NewTerminalArgs args{};
        args.Commandline(resumeCommandline);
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
            if (const auto lastItem = _LastActiveWorkspaceItem())
            {
                return lastItem.WorkspaceId();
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
