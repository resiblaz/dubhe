// Licensed under the MIT license.
#include "pch.h"
#include "AgyAccountsPane.h"
#include "BasicPaneEvents.h"
#include <Utils.h>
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
                Remove
            };

            AgyAccountsPane(std::function<bool()> openAgy, std::shared_ptr<AccountProvider> provider) :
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
                _open.Click([open = std::move(openAgy), status = _status](const auto&, const auto&) {
                    if (!open())
                    {
                        status.Text(RS_(L"AgyAccounts_LaunchFailed"));
                    }
                });
                if (_provider)
                {
                    _commands.Orientation(Orientation::Horizontal);
                    _commands.Spacing(8);
                    _commands.Children().Append(_button(RS_(L"AgyAccounts_Add"), Action::Add));
                    _commands.Children().Append(_button(RS_(L"AgyAccounts_Refresh"), Action::Refresh));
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
            void Close() { _closed = true; }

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
                    const auto label = current ? RS_(L"AgyAccounts_Current") :
                                       account.NeedsSignIn ? RS_(L"AgyAccounts_NeedsSignIn") : RS_(L"AgyAccounts_Switch");
                    auto select = _button(label, Action::Select, account.Id);
                    select.IsEnabled(!current && !account.NeedsSignIn);
                    Automation::AutomationProperties::SetName(select, fmt::format(L"{} · {}", name.Text(), label));
                    actions.Children().Append(select);
                    const auto remove = _button(RS_(L"AgyAccounts_Remove"), Action::Remove, account.Id);
                    Automation::AutomationProperties::SetName(remove, fmt::format(L"{} · {}", name.Text(), RS_(L"AgyAccounts_Remove")));
                    actions.Children().Append(remove);
                    row.Children().Append(actions);
                    _rows.Children().Append(row);
                }
            }

            safe_void_coroutine _run(Action action, std::wstring id)
            {
                if (_busy || _closed)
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
                bool failed = false;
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
                        provider->AddAccount();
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
                if (const auto page = weak.get(); page && !page->_closed)
                {
                    page->_busy = false;
                    page->_commands.IsHitTestVisible(true);
                    page->_rows.IsHitTestVisible(true);
                    if (latest)
                    {
                        page->_render(*latest);
                    }
                    else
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
                    page->_status.Text(feedback);
                }
            }

            std::shared_ptr<AccountProvider> _provider;
            bool _busy = false;
            bool _closed = false;
            ScrollViewer _root;
            Button _open;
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
