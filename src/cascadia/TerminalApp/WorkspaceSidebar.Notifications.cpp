// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebar.h"
#include "WorkspaceItemViewModel.h"

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        constexpr uint32_t MaximumNotificationHistory{ 1000 };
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
}
