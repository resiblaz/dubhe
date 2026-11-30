// Licensed under the MIT license.
#pragma once

#include "AgyAccountSwitch.h"
#include "winrt/TerminalApp.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace TerminalApp::AgyAccounts
{
    struct Account
    {
        std::wstring Id;
        std::wstring Label;
        bool NeedsSignIn = false;
    };

    struct AccountList
    {
        std::vector<Account> Accounts;
        std::optional<std::wstring> Current;
        // Changes whenever the saved copies change. The page watches it while an
        // add-account sign-in is in progress.
        uint64_t Revision = 0;
    };

    // Public account metadata and user-initiated operations only. Implementations own
    // their sign-in UI and serialize changes across all windows sharing the provider.
    class AccountProvider
    {
    public:
        virtual ~AccountProvider() = default;
        virtual AccountList List() = 0;
        // Saves what agy is currently signed in with and returns the revision to
        // compare against later polls. The caller then opens agy for the sign-in.
        virtual uint64_t AddAccount() = 0;
        virtual void RemoveAccount(std::wstring_view id) = 0;
        virtual std::unique_ptr<SwitchTransaction> BeginSwitch() = 0;
    };
}

namespace winrt::TerminalApp::implementation
{
    IPaneContent MakeAgyAccountsPane(std::function<bool()> openAgy,
                                    std::shared_ptr<::TerminalApp::AgyAccounts::AccountProvider> provider = {});
}
