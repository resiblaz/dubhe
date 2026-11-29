// Licensed under the MIT license.
#include "pch.h"

#include "../TerminalApp/AgyAccountSwitch.h"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <vector>

using namespace TerminalApp::AgyAccounts;

namespace TerminalAppLocalTests
{
    namespace
    {
        enum class Operation
        {
            Lookup,
            Preserve,
            Activate,
            Confirm
        };

        // Model the provider by account IDs and revision numbers. No system account is involved.
        struct TestTransaction final : SwitchTransaction
        {
            Availability TargetAvailability = Availability::Available;
            std::wstring Current = L"A";
            int CurrentRevision = 2;
            std::map<std::wstring, int> Revisions{ { L"A", 1 }, { L"B", 3 } };
            std::vector<Operation> Trace;
            int FailedReadsAfterActivation = 0;
            bool FailPreservation = false;
            bool FailActivation = false;
            bool ReplaceAfterActivation = false;
            std::wstring ExpectedAccount;
            int ExpectedRevision = 0;

            Availability FindTarget(const std::wstring_view target) override
            {
                Trace.push_back(Operation::Lookup);
                return Revisions.contains(std::wstring{ target }) ? TargetAvailability : Availability::Missing;
            }

            std::optional<std::wstring> PreserveCurrent() override
            {
                Trace.push_back(Operation::Preserve);
                if (FailPreservation)
                {
                    throw std::runtime_error("preservation failed");
                }
                if (Current.empty())
                {
                    return std::nullopt;
                }
                Revisions[Current] = CurrentRevision;
                return Current;
            }

            void Activate(const std::wstring_view target) override
            {
                Trace.push_back(Operation::Activate);
                if (FailActivation)
                {
                    throw std::runtime_error("selection failed");
                }
                ExpectedAccount = target;
                ExpectedRevision = Revisions.at(ExpectedAccount);
                Current = ExpectedAccount;
                CurrentRevision = ExpectedRevision;
                if (ReplaceAfterActivation)
                {
                    ++CurrentRevision;
                }
            }

            bool ConfirmActivation() noexcept override
            {
                Trace.push_back(Operation::Confirm);
                if (FailedReadsAfterActivation > 0)
                {
                    --FailedReadsAfterActivation;
                    return false;
                }
                return Current == ExpectedAccount && CurrentRevision == ExpectedRevision;
            }

            bool Saw(const std::initializer_list<Operation> expected) const
            {
                return std::ranges::equal(Trace, expected);
            }
        };
    }

    class AgyAccountSwitchTests
    {
        TEST_CLASS(AgyAccountSwitchTests);

        TEST_METHOD(RoundTripPreservesNewRevisionsBeforeActivation)
        {
            using enum Operation;
            TestTransaction tx;
            VERIFY_IS_TRUE(SwitchTo(tx, L"B") == SwitchResult::Switched);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve, Activate, Confirm }));
            VERIFY_ARE_EQUAL(2, tx.Revisions.at(L"A"));
            tx.CurrentRevision = 4;
            tx.Trace.clear();
            VERIFY_IS_TRUE(SwitchTo(tx, L"A") == SwitchResult::Switched);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve, Activate, Confirm }));
            VERIFY_ARE_EQUAL(4, tx.Revisions.at(L"B"));
            VERIFY_ARE_EQUAL(2, tx.CurrentRevision);
        }

        TEST_METHOD(CurrentAccountIsPreservedWithoutActivatingAgain)
        {
            using enum Operation;
            TestTransaction tx;
            VERIFY_IS_TRUE(SwitchTo(tx, L"A") == SwitchResult::AlreadyCurrent);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve }));
            VERIFY_ARE_EQUAL(2, tx.Revisions.at(L"A"));
        }

        TEST_METHOD(MissingOrExpiredTargetDoesNotTouchTheCurrentSession)
        {
            using enum Operation;
            TestTransaction tx;
            VERIFY_IS_TRUE(SwitchTo(tx, L"absent") == SwitchResult::AccountMissing);
            VERIFY_IS_TRUE(tx.Saw({ Lookup }));
            tx.Trace.clear();
            tx.TargetAvailability = Availability::NeedsSignIn;
            VERIFY_IS_TRUE(SwitchTo(tx, L"B") == SwitchResult::NeedsSignIn);
            VERIFY_IS_TRUE(tx.Saw({ Lookup }));
        }

        TEST_METHOD(PreservationAndActivationErrorsStopTheTransaction)
        {
            using enum Operation;
            TestTransaction tx;
            tx.FailPreservation = true;
            VERIFY_THROWS(SwitchTo(tx, L"B"), std::runtime_error);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve }));
            tx.Trace.clear();
            tx.FailPreservation = false;
            tx.FailActivation = true;
            VERIFY_THROWS(SwitchTo(tx, L"B"), std::runtime_error);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve, Activate }));
            VERIFY_IS_TRUE(tx.Current == L"A");
        }

        TEST_METHOD(TransientReadbackRepeatsOnlyTheRead)
        {
            using enum Operation;
            TestTransaction tx;
            tx.FailedReadsAfterActivation = 1;
            VERIFY_IS_TRUE(SwitchTo(tx, L"B") == SwitchResult::Switched);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve, Activate, Confirm, Confirm }));
        }

        TEST_METHOD(UnverifiableSelectionDoesNotOverwriteALaterChange)
        {
            using enum Operation;
            TestTransaction tx;
            tx.FailedReadsAfterActivation = 2;
            VERIFY_IS_TRUE(SwitchTo(tx, L"B") == SwitchResult::Unverified);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve, Activate, Confirm, Confirm }));
            VERIFY_IS_TRUE(tx.Current == L"B");
        }

        TEST_METHOD(SameAccountWithADifferentRevisionIsNotConfirmed)
        {
            using enum Operation;
            TestTransaction tx;
            tx.ReplaceAfterActivation = true;
            VERIFY_IS_TRUE(SwitchTo(tx, L"B") == SwitchResult::Unverified);
            VERIFY_IS_TRUE(tx.Saw({ Lookup, Preserve, Activate, Confirm, Confirm }));
            VERIFY_ARE_EQUAL(4, tx.CurrentRevision);
        }

        TEST_METHOD(SwitchingFromAnUnlistedOrSignedOutSession)
        {
            TestTransaction tx;
            tx.Current = L"C";
            VERIFY_IS_TRUE(SwitchTo(tx, L"B") == SwitchResult::Switched);
            VERIFY_ARE_EQUAL(2, tx.Revisions.at(L"C"));
            tx.Current.clear();
            VERIFY_IS_TRUE(SwitchTo(tx, L"C") == SwitchResult::Switched);
            VERIFY_ARE_EQUAL(2, tx.CurrentRevision);
        }
    };
}
