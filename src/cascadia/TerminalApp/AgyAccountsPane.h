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
    struct QuotaTier
    {
        std::wstring Id;
        double RemainingFraction{};
        std::wstring ResetTime;
    };

    struct QuotaSnapshot
    {
        int64_t QueriedAt{}; // Unix milliseconds
        std::vector<QuotaTier> Tiers;
    };

    struct Account
    {
        std::wstring Id;
        std::wstring Label;
        bool NeedsSignIn = false;
        std::optional<QuotaSnapshot> LastQuota;
        std::wstring SecondaryLabel;
    };

    struct AccountList
    {
        std::vector<Account> Accounts;
        std::optional<std::wstring> Current;
        bool SwitchIncomplete = false;
    };

    enum class LoginStatus { Waiting, Added, WrongAccount, Ended };
    enum class QuotaStatus { Updated, SnapshotOnly, Failed };

    // Public account metadata and user-initiated operations only. Implementations own
    // their sign-in UI and serialize changes across all windows sharing the provider.
    class AccountProvider
    {
    public:
        using ChangeCallback = std::function<void()>;

        struct ChangeSubscription
        {
            std::shared_ptr<void> Token;
        };

        virtual ~AccountProvider() = default;
        virtual AccountList List() = 0;
        virtual std::wstring StartLogin(std::wstring_view expectedAccount = {}) = 0;
        virtual LoginStatus PollLogin(std::wstring_view flow) = 0;
        virtual void CancelLogin(std::wstring_view flow) = 0;
        virtual QuotaStatus RefreshQuota(std::wstring_view id) = 0;
        virtual void RemoveAccount(std::wstring_view id) = 0;
        virtual std::unique_ptr<SwitchTransaction> BeginSwitch() = 0;
        virtual ChangeSubscription Subscribe(ChangeCallback /*callback*/) { return {}; }
    };
}

namespace winrt::TerminalApp::implementation
{
    IPaneContent MakeAgyAccountsPane(std::function<bool()> openAgy,
                                    std::shared_ptr<::TerminalApp::AgyAccounts::AccountProvider> provider = {});
}
