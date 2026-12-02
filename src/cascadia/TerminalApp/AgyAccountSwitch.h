// Account-switch sequence adapted from CC Switch, Copyright (c) 2025 Jason Young.
// Licensed under the MIT license. See LICENSE in the repository root.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace TerminalApp::AgyAccounts
{
    enum class Availability
    {
        Available,
        Missing,
        NeedsSignIn
    };

    enum class SwitchResult
    {
        Switched,
        AlreadyCurrent,
        AccountMissing,
        NeedsSignIn,
        Unverified
    };

    // The provider owns the sign-in and its storage. The caller sees only account IDs.
    // Hold the provider's switch lock for the whole operation, including verification.
    class SwitchTransaction
    {
    public:
        virtual ~SwitchTransaction() = default;
        virtual Availability FindTarget(std::wstring_view id) = 0;
        virtual std::optional<std::wstring> PreserveCurrent() = 0;
        virtual void Activate(std::wstring_view id) = 0;
        // Checks this activation, including its sign-in revision. A failed read is inconclusive.
        virtual bool ConfirmActivation() noexcept = 0;
        // Complete any outstanding desktop synchronization without rewriting the login.
        virtual void FinishActivation(std::wstring_view) {}
    };

    // AgyAccountManager::switch_to in CC Switch v4.0.45, be8dddcd32499b55.
    // A failed preservation or activation propagates to the caller before the next step.
    inline SwitchResult SwitchTo(SwitchTransaction& transaction, const std::wstring_view target)
    {
        switch (transaction.FindTarget(target))
        {
        case Availability::Missing:
            return SwitchResult::AccountMissing;
        case Availability::NeedsSignIn:
            return SwitchResult::NeedsSignIn;
        default:
            break;
        }

        if (const auto current = transaction.PreserveCurrent(); current && *current == target)
        {
            transaction.FinishActivation(target);
            return SwitchResult::AlreadyCurrent;
        }

        transaction.Activate(target);
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (transaction.ConfirmActivation())
            {
                transaction.FinishActivation(target);
                return SwitchResult::Switched;
            }
        }
        return SwitchResult::Unverified;
    }
}
