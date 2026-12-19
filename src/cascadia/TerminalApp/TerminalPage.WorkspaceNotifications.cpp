// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TerminalPage.h"
#include "WorkspaceFeatureSet.h"

#include "TabRowControl.h"
#include "Utils.h"

using namespace winrt;
using namespace winrt::Microsoft::Terminal::Control;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Microsoft::Terminal;
using namespace winrt::Windows::Foundation::Collections;
using namespace winrt::Windows::System;
using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::Text;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Media;
using namespace ::TerminalApp;

namespace winrt
{
    namespace MUX = Microsoft::UI::Xaml;
    namespace WUX = Windows::UI::Xaml;
    using IInspectable = Windows::Foundation::IInspectable;
    using VirtualKeyModifiers = Windows::System::VirtualKeyModifiers;
}

namespace winrt::TerminalApp::implementation
{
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
            if (prov == L"dsh")
            {
                return L"DeepSeek Harness";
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
}
