// Licensed under the MIT license.
#include "pch.h"
#include "AgyAccountsPane.h"
#include "AgyQuota.h"
#include <winrt/Windows.Globalization.DateTimeFormatting.h>
#include "BasicPaneEvents.h"
#include <Utils.h>
#include <chrono>
#include <cmath>
#include <stdexcept>

using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;
using namespace ::TerminalApp::AgyAccounts;

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        SolidColorBrush MakeBrush(uint8_t a, uint8_t r, uint8_t g, uint8_t b)
        {
            return SolidColorBrush{ ColorHelper::FromArgb(a, r, g, b) };
        }

        struct AgyAccountsPane : winrt::implements<AgyAccountsPane, IPaneContent>, BasicPaneEvents
        {
            enum class Action
            {
                Refresh,
                Add,
                Select,
                Remove,
                Cancel,
                Quota
            };

            enum class StatusTone
            {
                Neutral,
                Success,
                Warning,
                Error
            };

            AgyAccountsPane(std::function<bool()> openAgy, std::shared_ptr<AccountProvider> provider) :
                _openAgy{ std::move(openAgy) },
                _provider{ std::move(provider) }
            {
                StackPanel panel;
                panel.Padding({ 32, 28, 32, 32 });
                panel.Spacing(14);
                panel.MaxWidth(760);
                panel.HorizontalAlignment(HorizontalAlignment::Left);

                StackPanel header;
                header.Spacing(4);

                TextBlock title;
                title.Text(Title());
                title.FontSize(26);
                title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                header.Children().Append(title);

                _subtitle.Text(L"Antigravity CLI");
                _subtitle.FontSize(13.5);
                header.Children().Append(_subtitle);
                panel.Children().Append(header);

                _statusBanner.CornerRadius(CornerRadiusHelper::FromUniformRadius(8));
                _statusBanner.BorderThickness(Thickness{ 1, 1, 1, 1 });
                _statusBanner.Padding({ 12, 9, 12, 9 });
                _status.Text(_provider ? RS_(L"AgyAccounts_Scope") : RS_(L"AgyAccounts_NoConnection"));
                _status.FontSize(13);
                _status.TextWrapping(TextWrapping::Wrap);
                Automation::AutomationProperties::SetLiveSetting(_status, Automation::Peers::AutomationLiveSetting::Polite);
                _statusBanner.Child(_status);
                panel.Children().Append(_statusBanner);

                _recommendBanner.Name(L"AgyRecommendBanner");
                _recommendBanner.CornerRadius(CornerRadiusHelper::FromUniformRadius(8));
                _recommendBanner.BorderThickness(Thickness{ 1, 1, 1, 1 });
                _recommendBanner.Padding({ 12, 9, 12, 9 });
                _recommendBanner.Background(MakeBrush(0x22, 0xF5, 0x9E, 0x0B));
                _recommendBanner.BorderBrush(MakeBrush(0x66, 0xF5, 0x9E, 0x0B));
                _recommendBanner.Visibility(Visibility::Collapsed);

                Grid recommendGrid;
                ColumnDefinition recTextCol;
                recTextCol.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                ColumnDefinition recBtnCol;
                recBtnCol.Width(GridLengthHelper::Auto());
                recommendGrid.ColumnDefinitions().Append(recTextCol);
                recommendGrid.ColumnDefinitions().Append(recBtnCol);

                _recommendText.VerticalAlignment(VerticalAlignment::Center);
                _recommendText.FontSize(12.5);
                _recommendText.TextWrapping(TextWrapping::Wrap);
                _recommendText.Margin({ 0, 0, 12, 0 });
                Grid::SetColumn(_recommendText, 0);
                recommendGrid.Children().Append(_recommendText);

                _recommendButton.Name(L"AgyRecommendSwitchButton");
                _recommendButton.Content(box_value(RS_(L"AgyAccounts_SwitchNow")));
                _recommendButton.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
                _recommendButton.Click([weak = get_weak()](const auto&, const auto&) {
                    if (const auto page = weak.get(); page && !page->_recommendedAccountId.empty())
                    {
                        page->_run(Action::Select, page->_recommendedAccountId);
                    }
                });
                Grid::SetColumn(_recommendButton, 1);
                recommendGrid.Children().Append(_recommendButton);
                _recommendBanner.Child(recommendGrid);
                panel.Children().Append(_recommendBanner);

                _open.Content(box_value(RS_(L"AgyAccounts_OpenTerminal")));
                _open.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
                _open.Click([weak = get_weak()](const auto&, const auto&) {
                    if (const auto page = weak.get())
                    {
                        page->_openTerminal();
                    }
                });

                if (_provider)
                {
                    _commands.Orientation(Orientation::Horizontal);
                    _commands.Spacing(8);
                    _add = _button(RS_(L"AgyAccounts_Add"), Action::Add);
                    _commands.Children().Append(_add);
                    _cancel = _button(RS_(L"AgyAccounts_Cancel"), Action::Cancel);
                    _cancel.Visibility(Visibility::Collapsed);
                    _commands.Children().Append(_cancel);
                    _refresh = _button(RS_(L"AgyAccounts_Refresh"), Action::Refresh);
                    _commands.Children().Append(_refresh);
                    panel.Children().Append(_commands);

                    _rows.Name(L"AgyAccountsList");
                    _rows.Spacing(10);
                    panel.Children().Append(_rows);

                    _bindSubscription();
                }

                panel.Children().Append(_open);
                _root.Content(panel);
                _root.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
                _root.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
                _applyStatusStyle();
                _applyThemeBrushes();
            }

            FrameworkElement GetRoot() { return _root; }
            Size MinimumSize() const noexcept { return { 1, 1 }; }
            hstring Title() const { return RS_(L"AgyAccounts_Title"); }
            hstring Icon() const { return L"\uE77B"; }
            uint64_t TaskbarState() const noexcept { return 0; }
            uint64_t TaskbarProgress() const noexcept { return 0; }
            bool ReadOnly() const noexcept { return false; }
            Windows::Foundation::IReference<Windows::UI::Color> TabColor() const noexcept { return nullptr; }
            Media::Brush BackgroundBrush() const { return _root.Background(); }

            void UpdateSettings(const CascadiaSettings& settings, const WindowSettings& window)
            {
                _theme = settings.GlobalSettings().CurrentTheme(window).RequestedTheme();
                _root.RequestedTheme(_theme);
                _root.Background(_lookupBrush(L"SettingsUiTabBrush"));
                _applyThemeBrushes();
                if (_lastList)
                {
                    _render(*_lastList);
                }
            }

            void Close()
            {
                _closed = true;
                _subscription = {};
                _signInTimer.Stop();
                if (const auto flow = std::exchange(_flow, {}); !flow.empty() && _provider)
                {
                    try
                    {
                        _provider->CancelLogin(flow);
                    }
                    CATCH_LOG()
                }
            }

            void LoadAccounts()
            {
                if (_provider)
                {
                    _run(Action::Refresh, {});
                }
            }

            void Focus(const FocusState reason)
            {
                if (reason != FocusState::Unfocused)
                {
                    _open.Focus(reason);
                }
            }

            INewContentArgs GetNewTerminalArgs(BuildStartupKind) const { return BaseContentArgs(L"agy-accounts"); }

        private:
            Brush _lookupBrush(const wchar_t* key) const
            {
                try
                {
                    const auto app = Application::Current();
                    if (!app)
                    {
                        return nullptr;
                    }
                    if (const auto themed = ThemeLookup(app.Resources(), _theme, box_value(key)).try_as<Brush>())
                    {
                        return themed;
                    }
                    return app.Resources().TryLookup(box_value(key)).try_as<Brush>();
                }
                catch (...)
                {
                    return nullptr;
                }
            }

            void _applyThemeBrushes()
            {
                if (const auto secondary = _lookupBrush(L"WorkspaceChromeTextSecondaryBrush"))
                {
                    _subtitle.Foreground(secondary);
                }
                _applyStatusStyle();
            }

            void _setStatus(const hstring& text, StatusTone tone)
            {
                _statusTone = tone;
                _status.Text(text);
                _applyStatusStyle();
            }

            void _applyStatusStyle()
            {
                switch (_statusTone)
                {
                case StatusTone::Success:
                    _statusBanner.Background(MakeBrush(0x1E, 0x3D, 0xDC, 0x97));
                    _statusBanner.BorderBrush(MakeBrush(0x55, 0x3D, 0xDC, 0x97));
                    break;
                case StatusTone::Warning:
                    _statusBanner.Background(MakeBrush(0x22, 0xF5, 0x9E, 0x0B));
                    _statusBanner.BorderBrush(MakeBrush(0x66, 0xF5, 0x9E, 0x0B));
                    break;
                case StatusTone::Error:
                    _statusBanner.Background(MakeBrush(0x22, 0xEF, 0x44, 0x44));
                    _statusBanner.BorderBrush(MakeBrush(0x66, 0xEF, 0x44, 0x44));
                    break;
                case StatusTone::Neutral:
                default:
                    if (const auto bg = _lookupBrush(L"WorkspaceChromeSurfaceBrush"))
                    {
                        _statusBanner.Background(bg);
                    }
                    else
                    {
                        _statusBanner.Background(MakeBrush(0x12, 0xFF, 0xFF, 0xFF));
                    }
                    if (const auto border = _lookupBrush(L"WorkspaceChromeDividerBrush"))
                    {
                        _statusBanner.BorderBrush(border);
                    }
                    else
                    {
                        _statusBanner.BorderBrush(MakeBrush(0x22, 0xFF, 0xFF, 0xFF));
                    }
                    break;
                }
            }

            void _bindSubscription()
            {
                if (!_provider)
                {
                    return;
                }
                const auto weak = get_weak();
                const auto dispatcher = _root.Dispatcher();
                if (!dispatcher)
                {
                    return;
                }
                _subscription = _provider->Subscribe([weak, dispatcher]() {
                    try
                    {
                        dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak]() {
                            if (const auto page = weak.get(); page && !page->_closed && !page->_busy && page->_flow.empty())
                            {
                                page->_refreshFromExternalChange();
                            }
                        });
                    }
                    catch (...)
                    {
                    }
                });
            }

            safe_void_coroutine _refreshFromExternalChange()
            {
                const auto provider = _provider;
                if (!provider || _closed || _busy || !_flow.empty())
                {
                    co_return;
                }
                const auto generation = ++_externalSyncGeneration;
                const auto weak = get_weak();
                const auto dispatcher = _root.Dispatcher();
                std::optional<AccountList> latest;
                co_await winrt::resume_background();
                try
                {
                    latest = provider->List();
                }
                catch (...)
                {
                    co_return;
                }
                co_await wil::resume_foreground(dispatcher);
                if (const auto page = weak.get(); page && !page->_closed && !page->_busy && page->_flow.empty() &&
                    page->_externalSyncGeneration == generation && latest)
                {
                    page->_lastList = *latest;
                    page->_render(*latest);
                }
            }

            Button _button(const hstring& label, Action action, std::wstring id = {})
            {
                Button button;
                button.Content(box_value(label));
                button.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
                button.Click([weak = get_weak(), action, id = std::move(id)](const auto&, const auto&) {
                    if (const auto page = weak.get())
                    {
                        page->_run(action, id);
                    }
                });
                return button;
            }

            static Border _makePill(const hstring& text, Brush bg, Brush border, Brush fg)
            {
                Border pill;
                pill.Padding({ 8, 2, 8, 2 });
                pill.CornerRadius(CornerRadiusHelper::FromUniformRadius(10));
                pill.BorderThickness(Thickness{ 1, 1, 1, 1 });
                pill.Background(bg);
                pill.BorderBrush(border);
                pill.VerticalAlignment(VerticalAlignment::Center);

                TextBlock label;
                label.Text(text);
                label.FontSize(11);
                label.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                label.Foreground(fg);
                pill.Child(label);
                return pill;
            }

            bool _openTerminal()
            {
                try
                {
                    if (_openAgy && _openAgy())
                    {
                        return true;
                    }
                }
                CATCH_LOG()
                _setStatus(RS_(L"AgyAccounts_LaunchFailed"), StatusTone::Error);
                return false;
            }

            void _updateRecommendationBanner(const AccountList& list)
            {
                _recommendedAccountId.clear();
                const auto recommended = FindRecommendedSwitchTarget(list);
                if (!recommended)
                {
                    _recommendBanner.Visibility(Visibility::Collapsed);
                    return;
                }
                for (const auto& account : list.Accounts)
                {
                    if (account.Id == *recommended)
                    {
                        _recommendedAccountId = account.Id;
                        const auto display = account.Label.empty() ? account.Id : account.Label;
                        _recommendText.Text(RS_fmt(L"AgyAccounts_RecommendBanner", display));
                        _recommendButton.IsEnabled(!_busy && _flow.empty());
                        _recommendBanner.Visibility(Visibility::Visible);
                        return;
                    }
                }
                _recommendBanner.Visibility(Visibility::Collapsed);
            }

            void _render(const AccountList& list)
            {
                if (!_lastList || &_lastList.value() != &list)
                {
                    _lastList = list;
                }
                if (!_pendingRemoveId.empty())
                {
                    const bool stillExists = std::ranges::any_of(list.Accounts, [&](const Account& item) {
                        return item.Id == _pendingRemoveId;
                    });
                    if (!stillExists)
                    {
                        _pendingRemoveId.clear();
                    }
                }

                _updateRecommendationBanner(list);
                _rows.Children().Clear();

                const auto cardBg = _lookupBrush(L"WorkspaceChromeSurfaceBrush");
                const auto activeCardBg = _lookupBrush(L"WorkspaceChromeSurfaceRaisedBrush");
                const auto cardBorder = _lookupBrush(L"WorkspaceChromeDividerBrush");
                const auto secondaryTextBrush = _lookupBrush(L"WorkspaceChromeTextSecondaryBrush");
                const auto recommended = FindRecommendedSwitchTarget(list);
                const bool enabled = _flow.empty();

                for (const auto& account : list.Accounts)
                {
                    const bool current = list.Current && *list.Current == account.Id;
                    const bool incomplete = current && list.SwitchIncomplete;
                    const bool isRecommended = recommended && *recommended == account.Id;
                    const auto displayName = account.Label.empty() ? hstring{ account.Id } : hstring{ account.Label };
                    const auto minQuota = AccountMinQuotaFraction(account);
                    const bool isLowQuota = minQuota.has_value() && *minQuota <= LowQuotaWarningThreshold;

                    Border card;
                    card.Name(L"AgyAccountCard");
                    card.CornerRadius(CornerRadiusHelper::FromUniformRadius(10));
                    card.BorderThickness(Thickness{ 1, 1, 1, 1 });
                    card.Padding({ 16, 14, 16, 14 });
                    card.Background(current ? (activeCardBg ? activeCardBg : MakeBrush(0x18, 0x7A, 0xA2, 0xF7)) :
                                              (cardBg ? cardBg : MakeBrush(0x0C, 0xFF, 0xFF, 0xFF)));
                    card.BorderBrush(current ? MakeBrush(0x66, 0x7A, 0xA2, 0xF7) :
                                               (cardBorder ? cardBorder : MakeBrush(0x20, 0xFF, 0xFF, 0xFF)));

                    StackPanel body;
                    body.Spacing(10);

                    Grid header;
                    ColumnDefinition avatarCol;
                    avatarCol.Width(GridLengthHelper::Auto());
                    ColumnDefinition infoCol;
                    infoCol.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                    header.ColumnDefinitions().Append(avatarCol);
                    header.ColumnDefinitions().Append(infoCol);

                    Border avatar;
                    avatar.Width(36);
                    avatar.Height(36);
                    avatar.CornerRadius(CornerRadiusHelper::FromUniformRadius(18));
                    avatar.Margin({ 0, 0, 12, 0 });
                    avatar.VerticalAlignment(VerticalAlignment::Top);
                    avatar.Background(current ? MakeBrush(0x28, 0x7A, 0xA2, 0xF7) : MakeBrush(0x16, 0xFF, 0xFF, 0xFF));
                    avatar.BorderThickness(Thickness{ 1, 1, 1, 1 });
                    avatar.BorderBrush(current ? MakeBrush(0x66, 0x7A, 0xA2, 0xF7) : MakeBrush(0x24, 0xFF, 0xFF, 0xFF));

                    TextBlock initial;
                    initial.Text(AccountInitial(displayName, account.SecondaryLabel));
                    initial.FontSize(14);
                    initial.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                    initial.HorizontalAlignment(HorizontalAlignment::Center);
                    initial.VerticalAlignment(VerticalAlignment::Center);
                    if (current)
                    {
                        initial.Foreground(MakeBrush(0xFF, 0x93, 0xB4, 0xFA));
                    }
                    avatar.Child(initial);
                    Grid::SetColumn(avatar, 0);
                    header.Children().Append(avatar);

                    StackPanel infoStack;
                    infoStack.Spacing(4);
                    infoStack.VerticalAlignment(VerticalAlignment::Center);

                    TextBlock name;
                    name.Name(L"AgyAccountPrimaryLabel");
                    name.Text(displayName);
                    name.FontSize(14.5);
                    name.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                    name.TextWrapping(TextWrapping::Wrap);
                    infoStack.Children().Append(name);

                    StackPanel metaRow;
                    metaRow.Orientation(Orientation::Horizontal);
                    metaRow.Spacing(6);
                    if (!account.SecondaryLabel.empty())
                    {
                        TextBlock secondary;
                        secondary.Text(account.SecondaryLabel);
                        secondary.FontSize(12);
                        secondary.VerticalAlignment(VerticalAlignment::Center);
                        if (secondaryTextBrush)
                        {
                            secondary.Foreground(secondaryTextBrush);
                        }
                        metaRow.Children().Append(secondary);
                    }
                    if (current && !account.NeedsSignIn && !incomplete)
                    {
                        metaRow.Children().Append(_makePill(RS_(L"AgyAccounts_Current"),
                                                            MakeBrush(0x24, 0x7A, 0xA2, 0xF7),
                                                            MakeBrush(0x55, 0x7A, 0xA2, 0xF7),
                                                            MakeBrush(0xFF, 0x93, 0xB4, 0xFA)));
                    }
                    if (account.NeedsSignIn)
                    {
                        metaRow.Children().Append(_makePill(RS_(L"AgyAccounts_NeedsSignIn"),
                                                            MakeBrush(0x24, 0xF5, 0x9E, 0x0B),
                                                            MakeBrush(0x66, 0xF5, 0x9E, 0x0B),
                                                            MakeBrush(0xFF, 0xFB, 0xBF, 0x24)));
                    }
                    else if (incomplete)
                    {
                        metaRow.Children().Append(_makePill(RS_(L"AgyAccounts_SyncIncompleteBadge"),
                                                            MakeBrush(0x24, 0xF5, 0x9E, 0x0B),
                                                            MakeBrush(0x66, 0xF5, 0x9E, 0x0B),
                                                            MakeBrush(0xFF, 0xFB, 0xBF, 0x24)));
                    }
                    if (isRecommended)
                    {
                        metaRow.Children().Append(_makePill(RS_(L"AgyAccounts_Recommended"),
                                                            MakeBrush(0x22, 0x3D, 0xDC, 0x97),
                                                            MakeBrush(0x55, 0x3D, 0xDC, 0x97),
                                                            MakeBrush(0xFF, 0x6E, 0xE7, 0xB7)));
                    }
                    if (isLowQuota)
                    {
                        metaRow.Children().Append(_makePill(RS_(L"AgyAccounts_QuotaLow"),
                                                            MakeBrush(0x24, 0xEF, 0x44, 0x44),
                                                            MakeBrush(0x66, 0xEF, 0x44, 0x44),
                                                            MakeBrush(0xFF, 0xFC, 0xA5, 0xA5)));
                    }
                    if (metaRow.Children().Size() > 0)
                    {
                        infoStack.Children().Append(metaRow);
                    }

                    Grid::SetColumn(infoStack, 1);
                    header.Children().Append(infoStack);
                    body.Children().Append(header);

                    if (_pendingRemoveId == account.Id)
                    {
                        Border confirmBox;
                        confirmBox.Name(L"AgyAccountConfirmRemoveBox");
                        confirmBox.CornerRadius(CornerRadiusHelper::FromUniformRadius(8));
                        confirmBox.BorderThickness(Thickness{ 1, 1, 1, 1 });
                        confirmBox.Padding({ 12, 10, 12, 10 });
                        confirmBox.Background(MakeBrush(0x1E, 0xEF, 0x44, 0x44));
                        confirmBox.BorderBrush(MakeBrush(0x66, 0xEF, 0x44, 0x44));

                        StackPanel confirmStack;
                        confirmStack.Spacing(8);

                        TextBlock prompt;
                        prompt.Text(RS_(L"AgyAccounts_ConfirmRemovePrompt"));
                        prompt.FontSize(12.5);
                        prompt.TextWrapping(TextWrapping::Wrap);
                        confirmStack.Children().Append(prompt);

                        StackPanel confirmButtons;
                        confirmButtons.Orientation(Orientation::Horizontal);
                        confirmButtons.Spacing(8);

                        auto confirmBtn = _button(RS_(L"AgyAccounts_ConfirmRemove"), Action::Remove, account.Id);
                        confirmBtn.Name(L"AgyAccountConfirmRemoveButton");
                        confirmBtn.IsEnabled(enabled);
                        confirmBtn.Background(MakeBrush(0x38, 0xEF, 0x44, 0x44));
                        confirmBtn.BorderBrush(MakeBrush(0x88, 0xEF, 0x44, 0x44));
                        Automation::AutomationProperties::SetName(confirmBtn, fmt::format(L"{} · {}", displayName, RS_(L"AgyAccounts_ConfirmRemove")));
                        confirmButtons.Children().Append(confirmBtn);

                        Button cancelBtn;
                        cancelBtn.Name(L"AgyAccountCancelRemoveButton");
                        cancelBtn.Content(box_value(RS_(L"AgyAccounts_CancelAction")));
                        cancelBtn.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
                        cancelBtn.IsEnabled(enabled);
                        Automation::AutomationProperties::SetName(cancelBtn, fmt::format(L"{} · {}", displayName, RS_(L"AgyAccounts_CancelAction")));
                        cancelBtn.Click([weak = get_weak()](const auto&, const auto&) {
                            if (const auto page = weak.get())
                            {
                                page->_pendingRemoveId.clear();
                                if (page->_lastList)
                                {
                                    page->_render(*page->_lastList);
                                }
                            }
                        });
                        confirmButtons.Children().Append(cancelBtn);

                        confirmStack.Children().Append(confirmButtons);
                        confirmBox.Child(confirmStack);
                        body.Children().Append(confirmBox);
                    }
                    else
                    {
                        StackPanel actions;
                        actions.Name(L"AgyAccountActions");
                        actions.Orientation(Orientation::Horizontal);
                        actions.Spacing(8);

                        const auto label = account.NeedsSignIn ? RS_(L"AgyAccounts_NeedsSignIn") :
                                           incomplete ? RS_(L"AgyAccounts_RetrySwitch") :
                                           current ? RS_(L"AgyAccounts_Current") : RS_(L"AgyAccounts_Switch");
                        const bool selectEnabled = !current || account.NeedsSignIn || incomplete;
                        auto select = _button(label, account.NeedsSignIn ? Action::Add : Action::Select, account.Id);
                        select.Name(L"AgyAccountSelectButton");
                        select.Tag(box_value(selectEnabled));
                        select.IsEnabled(selectEnabled && enabled);
                        Automation::AutomationProperties::SetName(select, fmt::format(L"{} · {}", displayName, label));
                        actions.Children().Append(select);

                        if (current && !account.NeedsSignIn)
                        {
                            auto quota = _button(RS_(L"AgyAccounts_QueryQuota"), Action::Quota, account.Id);
                            quota.Name(L"AgyAccountQuotaButton");
                            quota.IsEnabled(enabled);
                            Automation::AutomationProperties::SetName(quota, fmt::format(L"{} · {}", displayName, RS_(L"AgyAccounts_QueryQuota")));
                            actions.Children().Append(quota);
                        }

                        Button remove;
                        remove.Name(L"AgyAccountRemoveButton");
                        remove.Content(box_value(RS_(L"AgyAccounts_Remove")));
                        remove.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
                        remove.IsEnabled(enabled);
                        Automation::AutomationProperties::SetName(remove, fmt::format(L"{} · {}", displayName, RS_(L"AgyAccounts_Remove")));
                        const auto idCopy = account.Id;
                        remove.Click([weak = get_weak(), idCopy](const auto&, const auto&) {
                            if (const auto page = weak.get(); page && !page->_busy && page->_flow.empty())
                            {
                                page->_pendingRemoveId = idCopy;
                                if (page->_lastList)
                                {
                                    page->_render(*page->_lastList);
                                }
                            }
                        });
                        actions.Children().Append(remove);

                        body.Children().Append(actions);
                    }

                    if (account.LastQuota)
                    {
                        _showQuota(body, *account.LastQuota);
                    }

                    card.Child(body);
                    _rows.Children().Append(card);
                }
            }

            void _showQuota(const StackPanel& body, const QuotaSnapshot& quota) const
            {
                using Windows::Globalization::DateTimeFormatting::DateTimeFormatter;
                const std::array names{ RS_(L"AgyAccounts_Gemini5h"), RS_(L"AgyAccounts_GeminiWeek"), RS_(L"AgyAccounts_ArgonWeek"),
                                        RS_(L"AgyAccounts_Third5h"), RS_(L"AgyAccounts_ThirdWeek") };
                const auto secondaryBrush = _lookupBrush(L"WorkspaceChromeTextSecondaryBrush");
                const auto dividerBrush = _lookupBrush(L"WorkspaceChromeDividerBrush");
                const auto trackBrush = _lookupBrush(L"WorkspaceChromeStatusFillBrush");
                const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count();

                StackPanel section;
                section.Name(L"AgyAccountQuotaSection");
                section.Spacing(8);

                Border divider;
                divider.Height(1);
                divider.Background(dividerBrush ? dividerBrush : MakeBrush(0x1E, 0xFF, 0xFF, 0xFF));
                section.Children().Append(divider);

                if (quota.QueriedAt > 0)
                {
                    try
                    {
                        const auto timestamp = winrt::clock::from_time_t(static_cast<time_t>(quota.QueriedAt / 1000));
                        TextBlock asOf;
                        asOf.Text(RS_fmt(L"AgyAccounts_QuotaAsOf", DateTimeFormatter::ShortDate().Format(timestamp),
                                         DateTimeFormatter::ShortTime().Format(timestamp)));
                        asOf.FontSize(11.5);
                        if (secondaryBrush)
                        {
                            asOf.Foreground(secondaryBrush);
                        }
                        section.Children().Append(asOf);
                    }
                    catch (...)
                    {
                    }
                }

                bool hasAnyTier = false;
                for (const auto& tier : quota.Tiers)
                {
                    const auto pos = std::ranges::find(QuotaTierIds, tier.Id);
                    if (pos == QuotaTierIds.end())
                    {
                        continue;
                    }
                    hasAnyTier = true;
                    const auto fraction = std::clamp(tier.RemainingFraction, 0.0, 1.0);
                    const int pct = std::clamp(static_cast<int>(std::lround(fraction * 100.0)), 0, 100);
                    const auto fillBrush = pct <= 20 ? MakeBrush(0xFF, 0xEF, 0x44, 0x44) :
                                           pct <= 50 ? MakeBrush(0xFF, 0xF5, 0x9E, 0x0B) :
                                                       MakeBrush(0xFF, 0x3D, 0xDC, 0x97);

                    StackPanel tierRow;
                    tierRow.Spacing(4);

                    Grid labelRow;
                    ColumnDefinition leftCol;
                    leftCol.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                    ColumnDefinition rightCol;
                    rightCol.Width(GridLengthHelper::Auto());
                    labelRow.ColumnDefinitions().Append(leftCol);
                    labelRow.ColumnDefinitions().Append(rightCol);

                    TextBlock tierLabel;
                    tierLabel.Text(names[static_cast<size_t>(pos - QuotaTierIds.begin())]);
                    tierLabel.FontSize(12);
                    Grid::SetColumn(tierLabel, 0);
                    labelRow.Children().Append(tierLabel);

                    std::wstring rightText = fmt::format(L"{}%", pct);
                    if (!tier.ResetTime.empty())
                    {
                        if (const auto countdown = FormatQuotaResetCountdown(tier.ResetTime, nowMs))
                        {
                            rightText += L" \u00B7 " + std::wstring{ RS_fmt(L"AgyAccounts_QuotaResetsIn", *countdown) };
                        }
                        else
                        {
                            rightText += L" \u00B7 " + std::wstring{ RS_fmt(L"AgyAccounts_QuotaResets", tier.ResetTime) };
                        }
                    }

                    TextBlock pctLabel;
                    pctLabel.Text(rightText);
                    pctLabel.FontSize(11.5);
                    if (pct <= 20)
                    {
                        pctLabel.Foreground(MakeBrush(0xFF, 0xFC, 0xA5, 0xA5));
                    }
                    else if (secondaryBrush)
                    {
                        pctLabel.Foreground(secondaryBrush);
                    }
                    Grid::SetColumn(pctLabel, 1);
                    labelRow.Children().Append(pctLabel);
                    tierRow.Children().Append(labelRow);

                    Border track;
                    track.Height(6);
                    track.CornerRadius(CornerRadiusHelper::FromUniformRadius(3));
                    track.Background(trackBrush ? trackBrush : MakeBrush(0x1C, 0xFF, 0xFF, 0xFF));

                    if (pct >= 100)
                    {
                        Border fill;
                        fill.CornerRadius(CornerRadiusHelper::FromUniformRadius(3));
                        fill.Background(fillBrush);
                        track.Child(fill);
                    }
                    else if (pct > 0)
                    {
                        Grid barGrid;
                        ColumnDefinition fillCol;
                        fillCol.Width(GridLengthHelper::FromValueAndType(static_cast<double>(pct), GridUnitType::Star));
                        ColumnDefinition restCol;
                        restCol.Width(GridLengthHelper::FromValueAndType(static_cast<double>(100 - pct), GridUnitType::Star));
                        barGrid.ColumnDefinitions().Append(fillCol);
                        barGrid.ColumnDefinitions().Append(restCol);

                        Border fill;
                        fill.CornerRadius(CornerRadiusHelper::FromUniformRadius(3));
                        fill.Background(fillBrush);
                        Grid::SetColumn(fill, 0);
                        barGrid.Children().Append(fill);
                        track.Child(barGrid);
                    }

                    tierRow.Children().Append(track);
                    section.Children().Append(tierRow);
                }

                if (hasAnyTier)
                {
                    body.Children().Append(section);
                }
            }

            static void _setButtonsEnabledInElement(const UIElement& element, const bool enabled)
            {
                if (const auto button = element.try_as<Button>())
                {
                    const bool baseEnabled = button.Tag() ? unbox_value<bool>(button.Tag()) : true;
                    button.IsEnabled(enabled && baseEnabled);
                    return;
                }
                if (const auto border = element.try_as<Border>())
                {
                    if (const auto child = border.Child())
                    {
                        _setButtonsEnabledInElement(child, enabled);
                    }
                    return;
                }
                if (const auto panel = element.try_as<Panel>())
                {
                    for (const auto& child : panel.Children())
                    {
                        _setButtonsEnabledInElement(child, enabled);
                    }
                }
            }

            void _setRowsEnabled(const bool enabled)
            {
                _rows.IsHitTestVisible(enabled);
                _recommendButton.IsEnabled(enabled);
                _setButtonsEnabledInElement(_rows, enabled);
            }

            void _setWaiting(std::wstring flow)
            {
                _flow = std::move(flow);
                const bool waiting = !_flow.empty();
                if (waiting)
                {
                    _pendingRemoveId.clear();
                }
                _add.Visibility(waiting ? Visibility::Collapsed : Visibility::Visible);
                _cancel.Visibility(waiting ? Visibility::Visible : Visibility::Collapsed);
                _refresh.IsEnabled(!waiting);
                _setRowsEnabled(!waiting);
                _signInTimer.Stop();
                if (waiting)
                {
                    _signInTimer.Interval(std::chrono::seconds{ 1 });
                    _signInTimer.Tick([weak = get_weak()](const auto&, const auto&) {
                        if (const auto page = weak.get(); page && !page->_closed && !page->_polling && !page->_busy)
                        {
                            page->_pollSignInOnce();
                        }
                    });
                    _signInTimer.Start();
                }
            }

            safe_void_coroutine _pollSignInOnce()
            {
                _polling = true;
                const auto weak = get_weak();
                const auto dispatcher = _root.Dispatcher();
                const auto provider = _provider;
                const auto flow = _flow;
                std::optional<AccountList> latest;
                auto status = LoginStatus::Waiting;
                bool failed = false;
                co_await winrt::resume_background();
                try
                {
                    status = provider->PollLogin(flow);
                    if (status != LoginStatus::Waiting)
                    {
                        latest = provider->List();
                    }
                }
                catch (...)
                {
                    failed = true;
                    try
                    {
                        latest = provider->List();
                    }
                    catch (...)
                    {
                    }
                }
                co_await wil::resume_foreground(dispatcher);
                if (const auto page = weak.get(); page && !page->_closed)
                {
                    page->_polling = false;
                    if (page->_flow != flow || page->_busy)
                    {
                        co_return;
                    }
                    if (status != LoginStatus::Waiting)
                    {
                        page->_setWaiting({});
                    }
                    if (latest)
                    {
                        page->_render(*latest);
                    }
                    if (failed)
                    {
                        page->_setStatus(RS_(L"AgyAccounts_Failed"), StatusTone::Error);
                    }
                    else if (status != LoginStatus::Waiting)
                    {
                        const auto tone = status == LoginStatus::Added ? StatusTone::Success : StatusTone::Warning;
                        const auto text = status == LoginStatus::Added ? RS_(L"AgyAccounts_Added") :
                                          status == LoginStatus::WrongAccount ? RS_(L"AgyAccounts_WrongAccount") : RS_(L"AgyAccounts_AddTimeout");
                        page->_setStatus(text, tone);
                    }
                }
            }

            safe_void_coroutine _run(Action action, std::wstring id)
            {
                if (_busy || _closed || (!_flow.empty() && action != Action::Cancel))
                {
                    co_return;
                }
                _busy = true;
                _pendingRemoveId.clear();
                _commands.IsHitTestVisible(false);
                _rows.IsHitTestVisible(false);
                _recommendButton.IsEnabled(false);
                const auto weak = get_weak();
                const auto dispatcher = _root.Dispatcher();
                const auto provider = _provider;
                std::optional<AccountList> latest;
                auto result = SwitchResult::AlreadyCurrent;
                bool actionFailed = false;
                bool listFailed = false;
                auto quota = QuotaStatus::Updated;
                const auto activeFlow = _flow;
                bool launchFailed = false;
                if (action == Action::Quota)
                {
                    _setStatus(RS_(L"AgyAccounts_Querying"), StatusTone::Neutral);
                }
                else if (action == Action::Select)
                {
                    _setStatus(RS_(L"AgyAccounts_Switching"), StatusTone::Neutral);
                }
                co_await winrt::resume_background();
                try
                {
                    switch (action)
                    {
                    case Action::Select:
                    {
                        auto transaction = provider->BeginSwitch();
                        if (!transaction)
                        {
                            throw std::runtime_error{ "Account provider unavailable" };
                        }
                        result = SwitchTo(*transaction, id);
                        break;
                    }
                    case Action::Add:
                    {
                        auto flow = provider->StartLogin(id);
                        co_await wil::resume_foreground(dispatcher);
                        {
                            const auto page = weak.get();
                            if (page && !page->_closed && page->_openTerminal())
                            {
                                page->_setWaiting(flow);
                            }
                            else
                            {
                                launchFailed = true;
                            }
                        }
                        co_await winrt::resume_background();
                        if (launchFailed)
                        {
                            provider->CancelLogin(flow);
                        }
                        break;
                    }
                    case Action::Cancel:
                        provider->CancelLogin(activeFlow);
                        break;
                    case Action::Quota:
                        quota = provider->RefreshQuota(id);
                        break;
                    case Action::Remove:
                        provider->RemoveAccount(id);
                        break;
                    default:
                        break;
                    }
                }
                catch (...)
                {
                    actionFailed = true;
                }
                try
                {
                    latest = provider->List();
                }
                catch (...)
                {
                    listFailed = true;
                }
                co_await wil::resume_foreground(dispatcher);
                if (const auto page = weak.get(); page && !page->_closed)
                {
                    const bool failed = actionFailed || listFailed;
                    page->_busy = false;
                    page->_commands.IsHitTestVisible(true);
                    if (action == Action::Cancel && !actionFailed)
                    {
                        page->_setWaiting({});
                    }
                    page->_rows.IsHitTestVisible(page->_flow.empty());
                    page->_recommendButton.IsEnabled(page->_flow.empty());
                    if (latest)
                    {
                        page->_render(*latest);
                    }
                    else if (action != Action::Add || actionFailed || launchFailed)
                    {
                        page->_rows.Children().Clear();
                        page->_recommendBanner.Visibility(Visibility::Collapsed);
                    }

                    hstring feedback = RS_(L"AgyAccounts_Scope");
                    auto tone = StatusTone::Neutral;
                    if (result == SwitchResult::Unverified)
                    {
                        feedback = RS_(L"AgyAccounts_Unverified");
                        tone = StatusTone::Warning;
                    }
                    else if (failed)
                    {
                        feedback = RS_(L"AgyAccounts_Failed");
                        tone = StatusTone::Error;
                    }
                    else if (result == SwitchResult::AccountMissing)
                    {
                        feedback = RS_(L"AgyAccounts_Missing");
                        tone = StatusTone::Warning;
                    }
                    else if (result == SwitchResult::NeedsSignIn)
                    {
                        feedback = RS_(L"AgyAccounts_NeedsSignIn");
                        tone = StatusTone::Warning;
                    }
                    else if (latest && latest->Accounts.empty())
                    {
                        feedback = RS_(L"AgyAccounts_Empty");
                        tone = StatusTone::Neutral;
                    }

                    if (!actionFailed)
                    {
                        if (action == Action::Add)
                        {
                            feedback = launchFailed ? RS_(L"AgyAccounts_LaunchFailed") : RS_(L"AgyAccounts_AddWaiting");
                            tone = launchFailed ? StatusTone::Error : StatusTone::Neutral;
                        }
                        else if (!listFailed && action == Action::Quota)
                        {
                            feedback = quota == QuotaStatus::Updated ? RS_(L"AgyAccounts_QuotaUpdated") :
                                       quota == QuotaStatus::SnapshotOnly ? RS_(L"AgyAccounts_SnapshotOnly") : RS_(L"AgyAccounts_QuotaFailed");
                            tone = quota == QuotaStatus::Updated ? StatusTone::Success :
                                   quota == QuotaStatus::SnapshotOnly ? StatusTone::Warning : StatusTone::Error;
                        }
                        else if (!listFailed && action == Action::Select && result == SwitchResult::Switched)
                        {
                            std::wstring label = id;
                            if (latest)
                            {
                                for (const auto& item : latest->Accounts)
                                {
                                    if (item.Id == id && !item.Label.empty())
                                    {
                                        label = item.Label;
                                        break;
                                    }
                                }
                            }
                            feedback = RS_fmt(L"AgyAccounts_Switched", label);
                            tone = StatusTone::Success;
                        }
                    }
                    page->_setStatus(feedback, tone);
                }
            }

            std::function<bool()> _openAgy;
            std::shared_ptr<AccountProvider> _provider;
            AccountProvider::ChangeSubscription _subscription;
            std::optional<AccountList> _lastList;
            ElementTheme _theme{ ElementTheme::Default };
            StatusTone _statusTone{ StatusTone::Neutral };
            bool _busy = false;
            bool _closed = false;
            bool _polling = false;
            uint64_t _externalSyncGeneration = 0;
            std::wstring _flow;
            std::wstring _pendingRemoveId;
            std::wstring _recommendedAccountId;
            SafeDispatcherTimer _signInTimer;
            ScrollViewer _root;
            TextBlock _subtitle;
            Border _statusBanner;
            TextBlock _status;
            Border _recommendBanner;
            TextBlock _recommendText;
            Button _recommendButton;
            Button _open;
            Button _add;
            Button _cancel;
            Button _refresh;
            StackPanel _commands;
            StackPanel _rows;
        };
    }

    IPaneContent MakeAgyAccountsPane(std::function<bool()> openAgy, std::shared_ptr<AccountProvider> provider)
    {
        const auto page = winrt::make_self<AgyAccountsPane>(std::move(openAgy), std::move(provider));
        page->LoadAccounts();
        return page.as<IPaneContent>();
    }
}
