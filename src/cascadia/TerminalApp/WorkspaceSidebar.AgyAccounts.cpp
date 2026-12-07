// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebar.h"
#include "AgyQuota.h"

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;

namespace winrt::TerminalApp::implementation
{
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
