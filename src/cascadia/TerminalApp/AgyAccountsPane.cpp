// Licensed under the MIT license.
#include "pch.h"
#include "AgyAccountsPane.h"
#include "AgyQuota.h"
#include <winrt/Windows.Globalization.DateTimeFormatting.h>
#include "BasicPaneEvents.h"
#include <Utils.h>
#include <chrono>
#include <stdexcept>

using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace ::TerminalApp::AgyAccounts;

namespace winrt::TerminalApp::implementation
{
    namespace
    {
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

            AgyAccountsPane(std::function<bool()> openAgy, std::shared_ptr<AccountProvider> provider) :
                _openAgy{ std::move(openAgy) },
                _provider{ std::move(provider) }
            {
                StackPanel panel;
                panel.Padding({ 28, 24, 28, 24 });
                panel.Spacing(12);
                panel.MaxWidth(680);
                panel.HorizontalAlignment(HorizontalAlignment::Left);

                TextBlock title;
                title.Text(Title());
                title.FontSize(28);
                title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                panel.Children().Append(title);

                TextBlock providerName;
                providerName.Text(L"Antigravity CLI");
                providerName.FontSize(18);
                panel.Children().Append(providerName);

                _status.Text(_provider ? RS_(L"AgyAccounts_Scope") : RS_(L"AgyAccounts_NoConnection"));
                _status.TextWrapping(TextWrapping::Wrap);
                Automation::AutomationProperties::SetLiveSetting(_status, Automation::Peers::AutomationLiveSetting::Polite);
                panel.Children().Append(_status);

                _open.Content(box_value(RS_(L"AgyAccounts_OpenTerminal")));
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
                    _rows.Spacing(8);
                    panel.Children().Append(_rows);
                }
                panel.Children().Append(_open);
                _root.Content(panel);
                _root.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
                _root.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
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
                const auto theme = settings.GlobalSettings().CurrentTheme(window).RequestedTheme();
                _root.RequestedTheme(theme);
                _root.Background(ThemeLookup(Application::Current().Resources(), theme, box_value(L"SettingsUiTabBrush")).try_as<Media::Brush>());
            }
            void Close()
            {
                _closed = true;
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
            Button _button(const hstring& label, Action action, std::wstring id = {})
            {
                Button button;
                button.Content(box_value(label));
                button.Click([weak = get_weak(), action, id = std::move(id)](const auto&, const auto&) {
                    if (const auto page = weak.get())
                    {
                        page->_run(action, id);
                    }
                });
                return button;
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
                _status.Text(RS_(L"AgyAccounts_LaunchFailed"));
                return false;
            }

            void _render(const AccountList& list)
            {
                _rows.Children().Clear();
                for (const auto& account : list.Accounts)
                {
                    StackPanel row;
                    row.Spacing(4);
                    TextBlock name;
                    name.Text(account.Label.empty() ? hstring{ account.Id } : hstring{ account.Label });
                    name.TextWrapping(TextWrapping::Wrap);
                    row.Children().Append(name);
                    StackPanel actions;
                    actions.Orientation(Orientation::Horizontal);
                    actions.Spacing(8);
                    const bool current = list.Current && *list.Current == account.Id;
                    const bool enabled = _flow.empty();
                    const auto label = account.NeedsSignIn ? RS_(L"AgyAccounts_NeedsSignIn") :
                                       current && list.SwitchIncomplete ? RS_(L"AgyAccounts_RetrySwitch") :
                                       current ? RS_(L"AgyAccounts_Current") : RS_(L"AgyAccounts_Switch");
                    const bool selectEnabled = !current || account.NeedsSignIn || list.SwitchIncomplete;
                    auto select = _button(label, account.NeedsSignIn ? Action::Add : Action::Select, account.Id);
                    select.Tag(box_value(selectEnabled));
                    select.IsEnabled(selectEnabled && enabled);
                    Automation::AutomationProperties::SetName(select, fmt::format(L"{} · {}", name.Text(), label));
                    actions.Children().Append(select);
                    const auto remove = _button(RS_(L"AgyAccounts_Remove"), Action::Remove, account.Id);
                    remove.IsEnabled(enabled);
                    Automation::AutomationProperties::SetName(remove, fmt::format(L"{} · {}", name.Text(), RS_(L"AgyAccounts_Remove")));
                    actions.Children().Append(remove);
                    if (current && !account.NeedsSignIn)
                    {
                        const auto quota = _button(RS_(L"AgyAccounts_QueryQuota"), Action::Quota, account.Id);
                        quota.IsEnabled(enabled);
                        Automation::AutomationProperties::SetName(quota, fmt::format(L"{} · {}", name.Text(), RS_(L"AgyAccounts_QueryQuota")));
                        actions.Children().Append(quota);
                    }
                    row.Children().Append(actions);
                    if (account.LastQuota)
                    {
                        _showQuota(row, *account.LastQuota);
                    }
                    _rows.Children().Append(row);
                }
            }

            static void _showQuota(const StackPanel& row, const QuotaSnapshot& quota)
            {
                using Windows::Globalization::DateTimeFormatting::DateTimeFormatter;
                std::wstring text;
                if (quota.QueriedAt > 0)
                {
                    try
                    {
                        const auto timestamp = winrt::clock::from_time_t(static_cast<time_t>(quota.QueriedAt / 1000));
                        text = RS_fmt(L"AgyAccounts_QuotaAsOf", DateTimeFormatter::ShortDate().Format(timestamp),
                                      DateTimeFormatter::ShortTime().Format(timestamp));
                    }
                    catch (...)
                    {
                    }
                }
                const std::array names{ RS_(L"AgyAccounts_Gemini5h"), RS_(L"AgyAccounts_GeminiWeek"), RS_(L"AgyAccounts_ArgonWeek"),
                                        RS_(L"AgyAccounts_Third5h"), RS_(L"AgyAccounts_ThirdWeek") };
                for (const auto& tier : quota.Tiers)
                {
                    const auto pos = std::ranges::find(QuotaTierIds, tier.Id);
                    if (pos != QuotaTierIds.end())
                    {
                        if (!text.empty())
                        {
                            text += L"\n";
                        }
                        text += RS_fmt(L"AgyAccounts_QuotaRemaining", names[static_cast<size_t>(pos - QuotaTierIds.begin())],
                                       static_cast<int>(std::lround(tier.RemainingFraction * 100)));
                        if (!tier.ResetTime.empty())
                        {
                            text += L" · " + RS_fmt(L"AgyAccounts_QuotaResets", tier.ResetTime);
                        }
                    }
                }
                if (text.empty())
                {
                    return;
                }
                TextBlock details;
                details.Text(text);
                details.TextWrapping(TextWrapping::Wrap);
                row.Children().Append(details);
            }

            void _setRowsEnabled(const bool enabled)
            {
                _rows.IsHitTestVisible(enabled);
                for (const auto& rowElement : _rows.Children())
                {
                    if (const auto row = rowElement.try_as<StackPanel>())
                    {
                        for (const auto& child : row.Children())
                        {
                            if (const auto actions = child.try_as<StackPanel>())
                            {
                                for (const auto& controlElement : actions.Children())
                                {
                                    if (const auto button = controlElement.try_as<Button>())
                                    {
                                        const bool baseEnabled = button.Tag() ? unbox_value<bool>(button.Tag()) : true;
                                        button.IsEnabled(enabled && baseEnabled);
                                    }
                                }
                            }
                        }
                    }
                }
            }

            void _setWaiting(std::wstring flow)
            {
                _flow = std::move(flow);
                const bool waiting = !_flow.empty();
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
                        page->_status.Text(RS_(L"AgyAccounts_Failed"));
                    }
                    else if (status != LoginStatus::Waiting)
                    {
                        page->_status.Text(status == LoginStatus::Added ? RS_(L"AgyAccounts_Added") :
                                           status == LoginStatus::WrongAccount ? RS_(L"AgyAccounts_WrongAccount") : RS_(L"AgyAccounts_AddTimeout"));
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
                _commands.IsHitTestVisible(false);
                _rows.IsHitTestVisible(false);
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
                    _status.Text(RS_(L"AgyAccounts_Querying"));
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
                    if (latest)
                    {
                        page->_render(*latest);
                    }
                    else if (action != Action::Add || actionFailed || launchFailed)
                    {
                        page->_rows.Children().Clear();
                    }
                    hstring feedback = RS_(L"AgyAccounts_Scope");
                    if (result == SwitchResult::Unverified)
                    {
                        feedback = RS_(L"AgyAccounts_Unverified");
                    }
                    else if (failed)
                    {
                        feedback = RS_(L"AgyAccounts_Failed");
                    }
                    else if (result == SwitchResult::AccountMissing)
                    {
                        feedback = RS_(L"AgyAccounts_Missing");
                    }
                    else if (result == SwitchResult::NeedsSignIn)
                    {
                        feedback = RS_(L"AgyAccounts_NeedsSignIn");
                    }
                    else if (latest && latest->Accounts.empty())
                    {
                        feedback = RS_(L"AgyAccounts_Empty");
                    }

                    if (!actionFailed)
                    {
                        if (action == Action::Add)
                        {
                            feedback = launchFailed ? RS_(L"AgyAccounts_LaunchFailed") : RS_(L"AgyAccounts_AddWaiting");
                        }
                        else if (!listFailed && action == Action::Quota)
                        {
                            feedback = quota == QuotaStatus::Updated ? RS_(L"AgyAccounts_QuotaUpdated") :
                                       quota == QuotaStatus::SnapshotOnly ? RS_(L"AgyAccounts_SnapshotOnly") : RS_(L"AgyAccounts_QuotaFailed");
                        }
                    }
                    page->_status.Text(feedback);
                }
            }

            std::function<bool()> _openAgy;
            std::shared_ptr<AccountProvider> _provider;
            bool _busy = false;
            bool _closed = false;
            bool _polling = false;
            std::wstring _flow;
            SafeDispatcherTimer _signInTimer;
            ScrollViewer _root;
            Button _open;
            Button _add;
            Button _cancel;
            Button _refresh;
            TextBlock _status;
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
