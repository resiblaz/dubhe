// Licensed under the MIT license.
#include "pch.h"

#include "../TerminalApp/AgyAccountStore.h"
#include "../TerminalApp/AgyAccountSwitch.h"

#include <wincred.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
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

        std::wstring Widen(const std::string_view text)
        {
            return std::wstring{ text.begin(), text.end() };
        }

        std::string Base64Encode(const std::string_view bytes, const bool urlSafe = false)
        {
            static constexpr char standard[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            static constexpr char url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
            const auto* alphabet = urlSafe ? url : standard;
            std::string result;
            result.reserve(((bytes.size() + 2) / 3) * 4);
            size_t index = 0;
            for (; index + 3 <= bytes.size(); index += 3)
            {
                const unsigned int value = (static_cast<unsigned char>(bytes[index]) << 16) |
                                           (static_cast<unsigned char>(bytes[index + 1]) << 8) |
                                           static_cast<unsigned char>(bytes[index + 2]);
                result.push_back(alphabet[(value >> 18) & 0x3F]);
                result.push_back(alphabet[(value >> 12) & 0x3F]);
                result.push_back(alphabet[(value >> 6) & 0x3F]);
                result.push_back(alphabet[value & 0x3F]);
            }
            if (index + 1 == bytes.size())
            {
                const unsigned int value = static_cast<unsigned char>(bytes[index]) << 16;
                result.push_back(alphabet[(value >> 18) & 0x3F]);
                result.push_back(alphabet[(value >> 12) & 0x3F]);
                result.append("==");
            }
            else if (index + 2 == bytes.size())
            {
                const unsigned int value = (static_cast<unsigned char>(bytes[index]) << 16) |
                                           (static_cast<unsigned char>(bytes[index + 1]) << 8);
                result.push_back(alphabet[(value >> 18) & 0x3F]);
                result.push_back(alphabet[(value >> 12) & 0x3F]);
                result.push_back(alphabet[(value >> 6) & 0x3F]);
                result.push_back('=');
            }
            return result;
        }

        std::wstring MakeIdToken(const std::string_view subject, const std::string_view email, const size_t padding = 0)
        {
            const auto claims = fmt::format(R"({{"sub":"{}","email":"{}","name":"{}","pad":"{}"}})",
                                            subject,
                                            email,
                                            subject,
                                            std::string(padding, 'p'));
            auto encoded = Base64Encode(claims, true);
            while (!encoded.empty() && encoded.back() == '=')
            {
                encoded.pop_back();
            }
            return Widen("e30." + encoded + ".sig");
        }

        std::wstring MakeCredential(const std::string_view subject,
                                    const std::string_view access,
                                    const std::string_view refresh,
                                    const size_t idTokenPadding = 0)
        {
            return fmt::format(LR"({{"token":{{"access_token":"{}","token_type":"Bearer","refresh_token":"{}","expiry":"2026-10-21T13:41:43.657824+08:00","expires_in":3599}},"auth_method":"consumer","id_token":"{}"}})",
                               Widen(access),
                               Widen(refresh),
                               MakeIdToken(subject, fmt::format("{}@example.com", subject), idTokenPadding));
        }

        std::wstring MakeEmailCredential(const std::string_view email,
                                         const std::string_view access,
                                         const std::string_view refresh)
        {
            return fmt::format(LR"({{"token":{{"access_token":"{}","token_type":"Bearer","refresh_token":"{}","expiry":"2026-10-21T13:41:43.657824+08:00","expires_in":3599}},"auth_method":"consumer","id_token_email":"{}"}})",
                               Widen(access),
                               Widen(refresh),
                               Widen(email));
        }

        struct MemoryLogin final : LoginStore
        {
            std::optional<std::wstring> Value;
            int Writes = 0;
            int FailedReadsAfterWrite = 0;

            std::optional<std::wstring> Read() override
            {
                if (Writes > 0 && FailedReadsAfterWrite > 0)
                {
                    --FailedReadsAfterWrite;
                    throw std::runtime_error("readback failed");
                }
                return Value;
            }

            void Write(const std::wstring_view value) override
            {
                Value = std::wstring{ value };
                ++Writes;
            }
        };

        struct TestDirectory
        {
            TestDirectory() :
                Path{ std::filesystem::temp_directory_path() /
                      fmt::format(L"dubhe-agy-test-{}-{}", GetCurrentProcessId(), GetTickCount64()) }
            {
                std::filesystem::create_directories(Path);
            }

            ~TestDirectory()
            {
                std::error_code ec;
                std::filesystem::remove_all(Path, ec);
            }

            std::filesystem::path Path;
        };

        struct ManagerFixture
        {
            TestDirectory Directory;
            std::shared_ptr<MemoryLogin> Login = std::make_shared<MemoryLogin>();
            AccountManager Manager{ Directory.Path / L"agy-accounts.json", Login };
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

        TEST_METHOD(IdentityComesFromTheLocalIdToken)
        {
            const auto claims = ParseIdToken(MakeIdToken("alice", "alice@example.com"));
            VERIFY_IS_TRUE(claims.has_value());
            VERIFY_IS_TRUE(claims->Subject == L"alice");
            VERIFY_IS_TRUE(claims->Email == L"alice@example.com");
            VERIFY_IS_FALSE(ParseIdToken(L"garbage").has_value());
            VERIFY_IS_TRUE(EmailAccountId(L" Alice@Example.com ") == L"email:alice@example.com");
        }

        TEST_METHOD(CredentialFormatsDecodeWithoutVerification)
        {
            const auto json = MakeCredential("alice", "a", "refresh-alice");
            const auto bare = ParseCredential(json);
            VERIFY_IS_TRUE(bare.has_value());
            VERIFY_IS_TRUE(bare->RefreshToken == L"refresh-alice");
            VERIFY_IS_TRUE(bare->Claims && bare->Claims->Subject == L"alice");

            const auto wrapped = std::wstring{ L"go-keyring-base64:" } + Widen(Base64Encode(winrt::to_string(winrt::hstring{ json })));
            const auto decoded = ParseCredential(wrapped);
            VERIFY_IS_TRUE(decoded.has_value());
            VERIFY_IS_TRUE(decoded->RefreshToken == L"refresh-alice");
            VERIFY_IS_TRUE(decoded->Claims && decoded->Claims->Subject == L"alice");
            VERIFY_IS_FALSE(ParseCredential(L"not json").has_value());
        }

        TEST_METHOD(SwitchingPreservesALoginRenewedByAgy)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("alice", "a1", "refresh-alice");
            auto list = env.Manager.List();
            VERIFY_ARE_EQUAL(1u, list.Accounts.size());
            VERIFY_IS_TRUE(list.Current.has_value() && *list.Current == L"alice");

            env.Login->Value = MakeCredential("bob", "b1", "refresh-bob");
            env.Manager.AddAccount();
            VERIFY_ARE_EQUAL(2u, env.Manager.List().Accounts.size());

            {
                auto transaction = env.Manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*transaction, L"alice") == SwitchResult::Switched);
            }
            VERIFY_IS_TRUE(ParseCredential(*env.Login->Value)->RefreshToken == L"refresh-alice");

            // agy renewed alice's access token while it was the active account.
            env.Login->Value = MakeCredential("alice", "a2", "refresh-alice-2");
            list = env.Manager.List();
            VERIFY_IS_TRUE(list.Current.has_value() && *list.Current == L"alice");

            {
                auto transaction = env.Manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*transaction, L"bob") == SwitchResult::Switched);
            }
            {
                auto transaction = env.Manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*transaction, L"alice") == SwitchResult::Switched);
            }
            const auto restored = ParseCredential(*env.Login->Value);
            VERIFY_IS_TRUE(restored.has_value());
            VERIFY_IS_TRUE(restored->RefreshToken == L"refresh-alice-2");
        }

        TEST_METHOD(CurrentAccountIsNotWrittenAgain)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("alice", "a1", "refresh-alice");
            env.Manager.List();
            const auto writes = env.Login->Writes;
            {
                auto transaction = env.Manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*transaction, L"alice") == SwitchResult::AlreadyCurrent);
            }
            VERIFY_ARE_EQUAL(writes, env.Login->Writes);
        }

        TEST_METHOD(UnrecognizedLoginIsStashedBeforeTheWrite)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("bob", "b1", "refresh-bob");
            env.Manager.AddAccount();
            env.Login->Value = L"opaque-login-data";
            {
                auto transaction = env.Manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*transaction, L"bob") == SwitchResult::Switched);
            }
            VERIFY_IS_TRUE(std::filesystem::exists(env.Directory.Path / L"agy-login-stash.json"));
            VERIFY_IS_TRUE(env.Login->Value.has_value());
        }

        TEST_METHOD(RemovedAccountIsReabsorbedOnlyWhenSwitching)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("alice", "a1", "refresh-alice");
            env.Manager.List();
            env.Login->Value = MakeCredential("bob", "b1", "refresh-bob");
            env.Manager.AddAccount();

            env.Manager.RemoveAccount(L"bob");
            VERIFY_ARE_EQUAL(1u, env.Manager.List().Accounts.size());
            const auto writes = env.Login->Writes;
            VERIFY_ARE_EQUAL(writes, env.Login->Writes);

            {
                auto transaction = env.Manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*transaction, L"alice") == SwitchResult::Switched);
            }
            VERIFY_ARE_EQUAL(2u, env.Manager.List().Accounts.size());
        }

        TEST_METHOD(VerificationFailureDoesNotWriteASecondTime)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("alice", "a1", "refresh-alice");
            env.Manager.List();
            env.Login->Value = MakeCredential("bob", "b1", "refresh-bob");
            env.Manager.AddAccount();

            env.Login->FailedReadsAfterWrite = 2;
            {
                auto transaction = env.Manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*transaction, L"alice") == SwitchResult::Unverified);
            }
            VERIFY_ARE_EQUAL(1, env.Login->Writes);
        }

        TEST_METHOD(OversizedIdTokenIsReplacedByItsEmail)
        {
            const auto json = MakeCredential("alice", "a", "refresh-alice", 3000);
            const auto encoded = EncodeLoginForWindows(json);
            VERIFY_IS_TRUE(winrt::to_string(winrt::hstring{ encoded.Json }).size() <= 2560);
            VERIFY_IS_TRUE(encoded.Json.find(L"\"id_token\"") == std::wstring::npos);
            VERIFY_IS_TRUE(encoded.Json.find(L"\"id_token_email\"") != std::wstring::npos);
            VERIFY_IS_TRUE(encoded.RefreshToken == L"refresh-alice");
            const auto parsed = ParseCredential(encoded.Json);
            VERIFY_IS_TRUE(parsed && parsed->RefreshToken == L"refresh-alice");
        }

        TEST_METHOD(LoginTooLargeEvenWithoutItsIdTokenIsRejected)
        {
            const auto json = fmt::format(LR"({{"token":{{"refresh_token":"{}"}},"auth_method":"consumer"}})", std::wstring(3000, L'r'));
            VERIFY_THROWS(EncodeLoginForWindows(json), std::runtime_error);
        }

        TEST_METHOD(EmailedAgy15LoginUsesTheEmailAsItsId)
        {
            ManagerFixture env;
            env.Login->Value = MakeEmailCredential("alice@example.com", "a1", "refresh-alice");
            const auto list = env.Manager.List();
            VERIFY_ARE_EQUAL(1u, list.Accounts.size());
            VERIFY_IS_TRUE(list.Current.has_value() && *list.Current == L"email:alice@example.com");
            VERIFY_IS_TRUE(list.Accounts.front().Label == L"alice@example.com");
        }

        TEST_METHOD(SavedCopiesSurviveAManagerRestart)
        {
            TestDirectory directory;
            auto login = std::make_shared<MemoryLogin>();
            login->Value = MakeCredential("alice", "a1", "refresh-alice");
            {
                AccountManager manager{ directory.Path / L"agy-accounts.json", login };
                manager.List();
            }
            {
                AccountManager manager{ directory.Path / L"agy-accounts.json", login };
                const auto list = manager.List();
                VERIFY_ARE_EQUAL(1u, list.Accounts.size());
                VERIFY_IS_TRUE(list.Current.has_value() && *list.Current == L"alice");
            }
        }

        TEST_METHOD(WindowsCredentialStoreRoundTrips)
        {
            const auto service = fmt::format(L"dubhe-agy-test-{}-{}", GetCurrentProcessId(), GetTickCount64());
            const auto target = service + L":antigravity";
            const auto cleanup = wil::scope_exit([&]() noexcept {
                CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0);
            });
            auto store = MakeWindowsCredentialStore(service, L"antigravity");
            VERIFY_IS_FALSE(store->Read().has_value());
            const std::wstring value = LR"({"token":{"refresh_token":"test-refresh"},"auth_method":"consumer"})";
            store->Write(value);
            const auto read = store->Read();
            VERIFY_IS_TRUE(read.has_value());
            VERIFY_IS_TRUE(*read == value);
        }
    };
}
